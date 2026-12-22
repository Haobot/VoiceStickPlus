#include "app_control.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "app_logic.h"
#include "app_gateway.h"
#include "app_settings.h"
#include "app_ota.h"
#include "app_power.h"
#include "audio_pipeline.h"
#include "bmi270.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "iot_button.h"
#include "gateway_keymap.h"
#include "gateway_mode.h"
#include "gateway_targets.h"
#include "nvs.h"
#include "voice_ble.h"
#include "voice_net.h"
#include "ui_status.h"

static const char *TAG = "voice_stick";

#define DOUBLE_CLICK_WINDOW_MS 500

// 过渡期共享状态（声明见 app_control.h）。
bool s_show_imu_debug = false;
volatile bool s_gw_keymap_report_pending;
volatile bool s_home_icon_end_pending;
volatile bool s_home_icon_reset_pending;
uint32_t s_home_icon_end_crc;

void execute_control_cmd(const control_cmd_t *cmd)
{
    switch (cmd->kind) {
    case CONTROL_CMD_UI_STATE:
        queue_ui_state_event(cmd->str1, cmd->text);
        break;
    case CONTROL_CMD_INTERACTION_MODE:
        if (strcmp(cmd->str1, "click_to_talk") == 0) {
            apply_interaction_mode(INTERACTION_MODE_CLICK_TO_TALK);
        } else if (strcmp(cmd->str1, "hold_to_talk") == 0) {
            apply_interaction_mode(INTERACTION_MODE_HOLD_TO_TALK);
        } else if (strcmp(cmd->str1, "hold_to_talk_instant") == 0) {
            apply_interaction_mode(INTERACTION_MODE_HOLD_TO_TALK_INSTANT);
        } else {
            ESP_LOGW(TAG, "unknown interaction_mode %s", cmd->str1);
        }
        break;
    case CONTROL_CMD_SHOW_IMU_DEBUG:
        s_show_imu_debug = cmd->enabled;
        ESP_LOGI(TAG, "show_imu_debug %s", s_show_imu_debug ? "enabled" : "disabled");
        break;
    case CONTROL_CMD_BATTERY_STATUS_REQUEST:
        queue_app_event(APP_EVENT_BATTERY_STATUS_REQUEST);
        break;
    case CONTROL_CMD_USB_AUTO_OFF: {
        // 供电态（USB）10min 自动关机开关：电池监测窗口勾选框控制，NVS 持久化。
        g_app_settings.usb_auto_off = cmd->enabled;
        app_settings_save_usb_auto_off();
        // 开关切换即时改变供电态屏幕常亮与关机准入，按新状态刷新空闲计时器
        //（LEDC 亮度与 esp_timer 启停均可跨任务调用，BLE 回调上下文安全）。
        note_activity();
        restart_poweroff_timer();
        (void)voice_ble_send_power_mgmt_status(g_app_settings.usb_auto_off);
        ESP_LOGI(TAG, "usb_auto_off %s", g_app_settings.usb_auto_off ? "enabled" : "disabled");
        break;
    }
    case CONTROL_CMD_GATEWAY_SELECT_TARGET:
        // P1 切换器：由桌面端/自动化选择目标（设备菜单是主入口，本命令供桌面端选择与 E2E
        // 驱动；index 超范围或非网关模式时静默忽略）。clear=true 回到"不限制"。
        if (cmd->flag_clear) {
            ESP_LOGI(TAG, "gateway_select_target clear");
            gateway_select_target(-1, true);
        } else if (cmd->flag_self) {
            // 桌面端口语化入口："把本机设为网关目标" —— 目标是当前连接对端，无需知道表下标。
            ESP_LOGI(TAG, "gateway_select_target self");
            gateway_select_self();
        } else if (cmd->has_number) {
            ESP_LOGI(TAG, "gateway_select_target index=%d", (int)cmd->value);
            gateway_select_target(cmd->value, false);
        } else {
            ESP_LOGW(TAG, "gateway_select_target 缺少 index/clear");
        }
        break;
    case CONTROL_CMD_GATEWAY_SIDE_SWITCH:
        // 调试/自动化：驱动侧键切换器（预览当前目标 / 轮流切换），无需手按侧键。
        // 走与侧键短按完全相同的内核（handle_side_up 的网关分支只多一层"录音中转发取消"）。
        if (cmd->has_str1) {
            ESP_LOGI(TAG, "gateway_side_switch action=%s", cmd->str1);
            if (strcmp(cmd->str1, "preview") == 0) {
                side_switch_show_current();
            } else if (strcmp(cmd->str1, "cycle") == 0) {
                side_switch_cycle();
            } else {
                ESP_LOGW(TAG, "gateway_side_switch 未知 action=%s", cmd->str1);
            }
        } else {
            ESP_LOGW(TAG, "gateway_side_switch 缺少 action");
        }
        break;
    case CONTROL_CMD_GATEWAY_TARGET_INFO: {
        // P1 目标表：桌面端连上后上报自己的显示名（主机名）。命名对象是「当前连接对端」
        // 的 identity address —— 桌面端无从得知自己的 RPA/identity 地址，由固件侧绑定。
        uint8_t id_addr[6];
        uint8_t addr_type = 0;
        if (cmd->has_str1 && gateway_targets_current_peer(id_addr, &addr_type)) {
            if (gateway_targets_set_name(id_addr, addr_type, cmd->str1) >= 0) {
                ESP_LOGI(TAG, "网关目标命名: %s", cmd->str1);
            } else {
                ESP_LOGW(TAG, "网关目标命名失败（表内无该对端）");
            }
        } else {
            ESP_LOGW(TAG, "gateway_target_info 缺少 name 或无当前对端");
        }
        break;
    }
    case CONTROL_CMD_USB_AUTO_OFF_GET:
        (void)voice_ble_send_power_mgmt_status(g_app_settings.usb_auto_off);
        break;
    case CONTROL_CMD_REMOTE_BUTTON_DOWN:
        ESP_LOGI(TAG, "remote primary down request_id=%" PRIu32, (uint32_t)cmd->value);
        queue_primary_down_event(APP_INPUT_SOURCE_REMOTE, (uint32_t)cmd->value);
        break;
    case CONTROL_CMD_REMOTE_BUTTON_UP:
        ESP_LOGI(TAG, "remote primary up request_id=%" PRIu32, (uint32_t)cmd->value);
        queue_primary_up_event(APP_INPUT_SOURCE_REMOTE, (uint32_t)cmd->value);
        break;
    case CONTROL_CMD_OTA_COMMIT: {
        // 桌面端手动确认新固件健康：直接签到 mark_app_valid_cancel_rollback。
        // 正常情况下 boot 时已无条件自动签到，此命令作为手动兜底。
        ESP_LOGI(TAG, "ota_commit");
        esp_err_t mark_err = esp_ota_mark_app_valid_cancel_rollback();
        if (mark_err != ESP_OK && mark_err != ESP_ERR_NOT_SUPPORTED &&
            mark_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "ota_commit mark_valid failed: %s", esp_err_to_name(mark_err));
        }
        break;
    }
    case CONTROL_CMD_IMU_WAKE_SENSITIVITY: {
        int32_t threshold = cmd->value;
        if (threshold < BMI270_PICKUP_THRESHOLD_MIN_LSB) {
            threshold = BMI270_PICKUP_THRESHOLD_MIN_LSB;
        } else if (threshold > BMI270_PICKUP_THRESHOLD_MAX_LSB) {
            threshold = BMI270_PICKUP_THRESHOLD_MAX_LSB;
        }
        bmi270_set_pickup_threshold((float)threshold);
        app_settings_save_pickup_threshold(threshold);
        ESP_LOGI(TAG, "imu_wake_sensitivity threshold=%" PRId32, threshold);
        break;
    }
    case CONTROL_CMD_TAP_ENABLED:
        g_app_settings.tap_enabled = cmd->enabled;
        bmi270_set_tap_enabled(g_app_settings.tap_enabled);
        set_tap_polling_enabled(g_app_settings.tap_enabled);
        app_settings_save_tap((int32_t)-1);
        ESP_LOGI(TAG, "tap_enabled %s", g_app_settings.tap_enabled ? "true" : "false");
        break;
    case CONTROL_CMD_ENCODER_LED_COLOR: {
        uint32_t rgb = 0;
        if (cmd->has_str1 && encoder_led_rgb_from_name(cmd->str1, &rgb)) {
            g_app_settings.encoder_led_rgb = rgb;
            app_settings_save_encoder();
            ESP_LOGI(TAG, "encoder_led_color %s -> 0x%06" PRIX32,
                     cmd->str1, g_app_settings.encoder_led_rgb);
        } else {
            ESP_LOGW(TAG, "unknown encoder_led_color ignored: %s",
                     cmd->has_str1 ? cmd->str1 : "<missing>");
        }
        break;
    }
    case CONTROL_CMD_ENCODER_RECORDING_GATE:
        g_app_settings.encoder_recording_gate = cmd->enabled;
        app_settings_save_encoder();
        ESP_LOGI(TAG, "encoder_recording_gate %s",
                 g_app_settings.encoder_recording_gate ? "enabled" : "disabled");
        break;
    case CONTROL_CMD_TAP_SENSITIVITY: {
        // 灵敏度 1..10（用户面向）：1=最不灵敏，10=最灵敏，默认 5。
        // 兼容 legacy 字符串 low/medium/high -> 2/5/9。
        // A13：缺字段/未知字符串 → 告警后**显式 break**（原实现静默按默认 5 落盘，
        // 会把用户 NVS 里的既有设置覆盖掉）；数值一律夹取到协议契约 1..10 再下发+落盘。
        if (!cmd->has_number && !cmd->has_str1) {
            ESP_LOGW(TAG, "tap_sensitivity missing level field; keeping current value");
            break;
        }
        int32_t sensitivity = 5;
        if (cmd->has_number) {
            sensitivity = cmd->value;
        } else if (strcmp(cmd->str1, "low") == 0) {
            sensitivity = 2;
        } else if (strcmp(cmd->str1, "medium") == 0) {
            sensitivity = 5;
        } else if (strcmp(cmd->str1, "high") == 0) {
            sensitivity = 9;
        } else {
            ESP_LOGW(TAG, "unknown tap_sensitivity %s; keeping current value", cmd->str1);
            break;
        }
        if (sensitivity < 1) {
            sensitivity = 1;
        } else if (sensitivity > 10) {
            sensitivity = 10;
        }
        bmi270_set_tap_sensitivity((int)sensitivity);
        app_settings_save_tap(sensitivity);
        ESP_LOGI(TAG, "tap_sensitivity=%" PRId32, sensitivity);
        break;
    }
    case CONTROL_CMD_AIR_MOUSE_ENABLED:
        // 体感鼠标开关：由桌面端状态机权威控制。开启时校准零偏并启动 20ms 轮询上报 motion。
        set_air_mouse_enabled(cmd->enabled);
        ESP_LOGI(TAG, "air_mouse_enabled %s", cmd->enabled ? "true" : "false");
        break;
    case CONTROL_CMD_TEST_PLAYBACK:
        // 测试回放（L3 端到端测试）：设置预存 PCM 文件名，audio_task 从该文件读 PCM 替代采集。
        // file 为空或缺失则关闭回放恢复 ES8311 采集。仅端到端测试用，正常使用不触发。
        if (cmd->has_str1 && cmd->str1[0] != '\0') {
            // 安全：test_playback 只服务 L3 回放，文件名必须是 SPIFFS 根下的裸名字。
            // 拒绝路径分隔符与 ".."，避免已连接 peer 把它当作任意路径读取原语。
            if (strchr(cmd->str1, '/') != NULL || strchr(cmd->str1, '\\') != NULL ||
                strstr(cmd->str1, "..") != NULL) {
                ESP_LOGW(TAG, "test_playback rejected: path separators/.. not allowed");
            } else {
                esp_err_t pb_err = audio_pipeline_set_playback_file(cmd->str1);
                ESP_LOGI(TAG, "test_playback file=%s -> %s", cmd->str1,
                         esp_err_to_name(pb_err));
            }
        } else {
            audio_pipeline_set_playback_file(NULL);
            ESP_LOGI(TAG, "test_playback cleared (restore capture)");
        }
        break;
    case CONTROL_CMD_GATEWAY_KEYMAP_SET:
        // P1 按键自定义：设置单键路由（key=协议键名，route=passthrough|software），
        // 成功即持久化并回执全表。语音键不在可路由表内（返回 usage=0 静默忽略）。
        if (cmd->has_str1 && cmd->has_str2) {
            uint16_t usage = 0;
            for (size_t i = 0; i < gateway_keymap_routable_key_count(); i++) {
                uint16_t candidate = gateway_keymap_routable_usage_at(i);
                const char *name = gateway_keymap_key_name(candidate);
                if (name != NULL && strcmp(name, cmd->str1) == 0) {
                    usage = candidate;
                    break;
                }
            }
            if (usage != 0) {
                gateway_route_t route =
                    strcmp(cmd->str2, "software") == 0
                        ? GATEWAY_ROUTE_SOFTWARE : GATEWAY_ROUTE_PASSTHROUGH;
                if (gateway_keymap_set_route(usage, route) == 0) {
                    save_gateway_key_routes();
                    ESP_LOGI(TAG, "gateway_keymap_set %s -> %s", cmd->str1,
                             route == GATEWAY_ROUTE_SOFTWARE ? "software" : "passthrough");
                    // 回执延迟到 app_event_task 发送（2026-10-12 串口实证修复）：
                    // 本回调跑在 nimble host 任务（栈仅 4096B）的 ATT 写处理深处，
                    // 内联发回执（分片拼装 routes/entry + json[512] + ble_att_mtu 加锁）
                    // 把栈压穿、砸毁堆上 FreeRTOS 队列对象 → xQueueSemaphoreTake
                    // (uxItemSize==0) assert → 设备 4-5s 崩溃重启循环。批量 13 键
                    // 经标志合并为 app 任务一次全表回执。
                    s_gw_keymap_report_pending = true;
                    queue_app_event(APP_EVENT_GW_KEYMAP_REPORT);
                }
            } else {
                ESP_LOGW(TAG, "gateway_keymap_set unknown key: %s", cmd->str1);
            }
        }
        break;
    case CONTROL_CMD_GATEWAY_KEYMAP_GET:
        // 同 SET：回执移交 app 任务（host 任务栈上发回执会压穿，见 SET 处注释）。
        s_gw_keymap_report_pending = true;
        queue_app_event(APP_EVENT_GW_KEYMAP_REPORT);
        break;
    case CONTROL_CMD_WIFI_PROVISION:
        if (cmd->invalid) {
            ESP_LOGW(TAG, "wifi_provision invalid/oversize fields");
            voice_net_report_error(cmd->has_str1 ? "payload_too_large" : "invalid_ssid");
            break;
        }
        ESP_LOGI(TAG, "wifi_provision ssid=%s password=<redacted>", cmd->str1);
        voice_net_apply_credentials(cmd->str1, cmd->has_str2 ? cmd->str2 : "");
        break;
    case CONTROL_CMD_WIFI_CLEAR:
        ESP_LOGI(TAG, "wifi_clear");
        voice_net_clear_credentials();
        break;
    case CONTROL_CMD_WIFI_STATUS_REQUEST:
        ESP_LOGD(TAG, "wifi_status_request");
        voice_net_publish_status();
        break;
    case CONTROL_CMD_WIFI_OTA:
        if (cmd->invalid) {
            ESP_LOGW(TAG, "wifi_ota invalid/oversize manifest_url");
            voice_net_report_ota_error("payload_too_large");
            break;
        }
        ESP_LOGI(TAG, "wifi_ota manifest_url=%s",
                 cmd->has_str1 ? cmd->str1 : VOICE_NET_DEFAULT_MANIFEST_URL);
        voice_net_start_ota(cmd->has_str1 ? cmd->str1 : NULL);
        break;
    case CONTROL_CMD_PROTO_NEGOTIATE:
        // D9：桌面端协议版本上报——无论是否出界都回发 proto_info（对端据此对齐，
        // 出界仅多一条 WARN）。双方版本从此可见，静默不兼容被消除。
        if (cmd->has_number && cmd->value >= VOICE_BLE_PROTO_MIN_VERSION &&
            cmd->value <= VOICE_BLE_PROTO_VERSION) {
            ESP_LOGI(TAG, "desktop proto=%d within [%d,%d]",
                     cmd->value, VOICE_BLE_PROTO_MIN_VERSION, VOICE_BLE_PROTO_VERSION);
        } else {
            ESP_LOGW(TAG, "desktop proto=%d OUT OF RANGE [%d,%d]; replying proto_info",
                     cmd->value, VOICE_BLE_PROTO_MIN_VERSION, VOICE_BLE_PROTO_VERSION);
        }
        (void)voice_ble_send_proto_info();
        break;
    case CONTROL_CMD_HOME_ICON_BEGIN:
        // 轻量路径（SPIRAM 分配 + 定时器），host 任务内联安全；size 缺失传 0
        // 由 voice_ble 统一回 "size"。status 回执也在 voice_ble 内完成。
        (void)voice_ble_home_icon_begin(cmd->has_number ? cmd->uvalue : 0);
        break;
    case CONTROL_CMD_HOME_ICON_END:
        // CRC 校验后的 SPIFFS 写 + LVGL 换图是重活，移交 app 任务（host 栈
        // 4096B 压穿教训，见 gateway_keymap_set 处注释）。
        if (!cmd->has_number) {
            ESP_LOGW(TAG, "home_icon_end missing crc32");
            break;
        }
        s_home_icon_end_crc = cmd->uvalue;
        s_home_icon_end_pending = true;
        queue_app_event(APP_EVENT_HOME_ICON_APPLY);
        break;
    case CONTROL_CMD_HOME_ICON_RESET:
        s_home_icon_reset_pending = true;
        queue_app_event(APP_EVENT_HOME_ICON_APPLY);
        break;
    case CONTROL_CMD_POWER_LOG_DUMP:
    case CONTROL_CMD_POWER_LOG_CLEAR:
    case CONTROL_CMD_POWER_LOG_TIME_ANCHOR:
    case CONTROL_CMD_POWER_LOG_UNKNOWN:
        // power_log 命令族由 voice_ble 内部执行（control_access_cb 分流），
        // main 侧保持原行为：静默忽略。
        break;
    case CONTROL_CMD_NONE:
    default:
        // 未知/不完整事件静默忽略（等价原 if-else 链 fallthrough）。
        break;
    }
}

void ble_control_cb(const char *json)
{
    control_cmd_t cmd;
    if (!control_cmd_parse(json, &cmd)) {
        ESP_LOGW(TAG, "ignore invalid control json");
        return;
    }
    execute_control_cmd(&cmd);
}

esp_err_t home_icon_apply_cb(const uint8_t *data, uint32_t size)
{
    return ui_status_home_icon_apply(data, size);
}

esp_err_t home_icon_reset_cb(void)
{
    return ui_status_home_icon_reset();
}

void apply_app_ui_state(const char *state, const char *text)
{
    ESP_LOGI(TAG, "apply ui_state state=%s text_len=%u current=%s recording=%d",
             state ? state : "nil",
             (unsigned)(text ? strlen(text) : 0),
             app_ui_state_name(s_app_ui_state),
             s_recording);
    stop_host_response_timer();
    // A17：进入非 ready 态即武装主机无响应看门狗（下一次 ui_state 到达会重新
    // stop+按需 start，故每次状态迁移都会刷新窗口）。
    if (state != NULL && strcmp(state, "ready") != 0) {
        start_host_response_timer();
    }
    if (strcmp(state, "ready") == 0) {
        if (s_recording) {
            ESP_LOGI(TAG, "ignore ready ui_state while recording");
            return;
        }
        s_app_ui_state = APP_UI_STATE_READY;
        ui_status_set_idle();
        note_activity();
        // 延迟降档（原为立即 request_slow_interval）：ready 即切 400ms 省电档会让
        // 下一次录音的头几秒音频在慢档里爬行（central 应用参数更新 ~5s），见
        // IDLE_SLOW_DELAY_US 注释。移植自 2.4.10 fb09bec（五连修 #3）。
        schedule_idle_slow_interval();
    } else if (strcmp(state, "recording") == 0) {
        // host click-to-talk 不经过 note_activity，显式回 PERF 档（§3 保险路径）；
        // 按键路径在 note_activity 已回 PERF，此处去重为空操作。
        apply_pm_config_perf();
        s_app_ui_state = APP_UI_STATE_RECORDING;
        if (!s_recording) {
            ui_status_set_recording(0);
        }
    } else if (strcmp(state, "thinking") == 0) {
        s_app_ui_state = APP_UI_STATE_THINKING;
        ui_status_set_partial_text("");
    } else if (strcmp(state, "pending_confirmation") == 0) {
        s_app_ui_state = APP_UI_STATE_PENDING_CONFIRMATION;
        ui_status_set_partial_text("Confirm or cancel");
    } else if (strcmp(state, "error") == 0) {
        s_app_ui_state = APP_UI_STATE_ERROR;
        ui_status_set_error(text && text[0] ? text : "Unknown error");
    } else if (strcmp(state, "air_mouse") == 0) {
        s_app_ui_state = APP_UI_STATE_AIR_MOUSE;
        ui_status_set_air_mouse();
    } else {
        ESP_LOGW(TAG, "unknown ui_state %s", state);
    }
    ESP_LOGI(TAG, "applied ui_state current=%s recording=%d",
             app_ui_state_name(s_app_ui_state),
             s_recording);
}

void apply_interaction_mode(interaction_mode_t mode)
{
    s_interaction_mode = mode;
    const char *hint = "Hold to Talk";
    const char *name = "hold_to_talk";
    if (mode == INTERACTION_MODE_CLICK_TO_TALK) {
        hint = "Click to Talk";
        name = "click_to_talk";
    } else if (mode == INTERACTION_MODE_HOLD_TO_TALK_INSTANT) {
        hint = "Hold to Talk";
        name = "hold_to_talk_instant";
    }
    ui_status_set_idle_hint(hint);
    if (s_app_ui_state == APP_UI_STATE_READY && !s_recording) {
        ui_status_set_idle();
    }
    ESP_LOGI(TAG, "interaction mode %s", name);
}

void front_button_down_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_primary_down_event(APP_INPUT_SOURCE_PHYSICAL, 0);
}

void front_button_up_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_primary_up_event(APP_INPUT_SOURCE_PHYSICAL, 0);
}

void side_button_down_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_app_event(APP_EVENT_SIDE_DOWN);
}

void side_button_up_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_app_event(APP_EVENT_SIDE_UP);
}

void ble_connection_cb(bool connected)
{
    queue_app_event(connected ? APP_EVENT_BLE_CONNECTED : APP_EVENT_BLE_DISCONNECTED);
}

void side_double_click_timer_cb(void *arg)
{
    (void)arg;
    if (!s_side_click_pending) {
        return;
    }
    s_side_click_pending = false;
    ESP_LOGI(TAG, "button side single-click (double-click window timeout)");
    (void)voice_ble_send_button_click("secondary", s_side_pending_duration_ms, 0, NULL);
}

// 侧键释放：单击延迟到双击窗口超时后确认；窗口内第二击直接发 button_double_click。
// 桌面端据此把侧键单击/双击映射到不同语义（单击进体感、双击恢复上次输入）。
// 网关模式下侧键改为「设备切换器」（本地处理，不进双击窗口）：短按一次预览当前目标，
// 3s 内再短按一次轮流切换；录音进行中保留取消语义（转发桌面端）。
void handle_side_up(void)
{
    const uint32_t duration_ms = elapsed_button_ms(s_secondary_down_us);
    s_secondary_down_us = 0;
    ESP_LOGI(TAG, "side_up: gateway=%d rec=%d preview=%d dur=%" PRIu32,
             gateway_mode_get() == GATEWAY_MODE_GATEWAY, (int)s_recording,
             (int)s_side_switch_preview, duration_ms);

    if (gateway_mode_get() == GATEWAY_MODE_GATEWAY) {
        if (s_recording) {
            ESP_LOGI(TAG, "侧键: 录音中，转发取消语义");
            (void)voice_ble_send_button_click("secondary", duration_ms, 0, NULL);
            return;
        }
        if (s_side_switch_preview) {
            side_switch_cycle();
        } else {
            side_switch_show_current();
        }
        return;
    }

    // 双击窗口内第二次释放：确认双击。
    if (s_side_click_pending) {
        s_side_click_pending = false;
        (void)esp_timer_stop(s_side_double_click_timer);
        ESP_LOGI(TAG, "button side double-click");
        (void)voice_ble_send_button_double_click("secondary", NULL);
        return;
    }

    // 第一次释放：进入双击窗口，暂缓单击语义。
    s_side_click_pending = true;
    s_side_pending_duration_ms = duration_ms;
    (void)esp_timer_start_once(s_side_double_click_timer,
                               DOUBLE_CLICK_WINDOW_MS * 1000ULL);
}

esp_err_t init_side_double_click_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = side_double_click_timer_cb,
        .name = "side_double_click",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_side_double_click_timer);
}

esp_err_t init_gpio_button(gpio_num_t gpio_num, button_handle_t *button)
{
    const button_config_t button_config = {0};
    const button_gpio_config_t gpio_config = {
        .gpio_num = gpio_num,
        .active_level = 0,
        .enable_power_save = true
    };

    return iot_button_new_gpio_device(&button_config, &gpio_config, button);
}

display_orientation_t s_display_orientation = DISPLAY_ORIENTATION_NORMAL;
int s_orientation_confirm_count = 0;

void update_display_orientation(float x_g)
{
    display_orientation_t desired = s_display_orientation;

    if (s_display_orientation == DISPLAY_ORIENTATION_NORMAL) {
        if (x_g < -ORIENTATION_THRESHOLD_G) {
            desired = DISPLAY_ORIENTATION_UPSIDE_DOWN;
        }
    } else {
        if (x_g > ORIENTATION_THRESHOLD_G) {
            desired = DISPLAY_ORIENTATION_NORMAL;
        }
    }

    if (desired == s_display_orientation) {
        s_orientation_confirm_count = 0;
        return;
    }

    s_orientation_confirm_count++;
    if (s_orientation_confirm_count >= ORIENTATION_CONFIRM_COUNT) {
        s_display_orientation = desired;
        s_orientation_confirm_count = 0;
        ui_status_set_orientation(s_display_orientation == DISPLAY_ORIENTATION_UPSIDE_DOWN);
    }
}
