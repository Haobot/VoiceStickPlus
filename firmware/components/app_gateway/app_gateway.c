#include "app_gateway.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "app_logic.h"
#include "audio_pipeline.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gateway_hid_host.h"
#include "gateway_hogp.h"
#include "gateway_keymap.h"
#include "gateway_mode.h"
#include "gateway_switcher.h"
#include "gateway_targets.h"
#include "nvs.h"
#include "ui_status.h"
#include "voice_ble.h"
#include "xiaomi_atvv_client.h"

static const char *TAG = "voice_stick";

// 过渡期共享状态（定义见 app_gateway.h）。
bool s_xiaomi_voice_pressed;
bool s_xiaomi_stop_pending;
esp_timer_handle_t s_xiaomi_stop_delay_timer;
bool s_side_switch_preview;
uint32_t s_side_switch_preview_ms;

// ---- 网关（小米中转）接线 ----

// 按键路由表持久化：NVS blob（"gateway" 命名空间，13 字节与 keymap 可路由键表同序，
// 值为 gateway_route_t）。语音键不在表内（固定 ATVV 语义）。
void save_gateway_key_routes(void)
{
    nvs_handle_t h;
    if (nvs_open("gateway", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    uint8_t blob[GATEWAY_KEYMAP_ROUTABLE_COUNT];
    for (size_t i = 0; i < GATEWAY_KEYMAP_ROUTABLE_COUNT; i++) {
        blob[i] = (uint8_t)gateway_keymap_get_route(gateway_keymap_routable_usage_at(i));
    }
    (void)nvs_set_blob(h, "key_routes", blob, sizeof(blob));
    (void)nvs_commit(h);
    nvs_close(h);
}

void load_gateway_key_routes(void)
{
    gateway_keymap_reset_routes();
    nvs_handle_t h;
    if (nvs_open("gateway", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t blob[GATEWAY_KEYMAP_ROUTABLE_COUNT];
    size_t len = sizeof(blob);
    if (nvs_get_blob(h, "key_routes", blob, &len) == ESP_OK &&
        len == GATEWAY_KEYMAP_ROUTABLE_COUNT) {
        for (size_t i = 0; i < len; i++) {
            if (blob[i] == GATEWAY_ROUTE_SOFTWARE) {
                (void)gateway_keymap_set_route(gateway_keymap_routable_usage_at(i),
                                               GATEWAY_ROUTE_SOFTWARE);
            }
        }
    }
    nvs_close(h);
}

// gateway_keymap_get 命令回执：全键路由表（桌面端配置 UI 同步用）
void send_gateway_keymap_report(void)
{
    // A15：13 键全表 ≈470B 超 state_tx 单帧预算（ATT MTU 247 → JSON ≤240B）。原实现
    // routes[400] + snprintf 返回值累加会让 off 越过 sizeof，收尾 `off < sizeof` 恒假
    // → **整帧静默丢**（路由设置界面永远拿不到表）。改为按预算分片（seq/more，
    // protocol.md）：每片 = 57B 包络 + routes ≤179B + '}' ≤237B，预算由 send_state_json
    // 的既有告警复核；尾片 more=false（空表即 "[]"）。
    char routes[180];
    size_t off = 0;
    unsigned seq = 0;
    routes[0] = '\0';
    for (size_t i = 0; i < gateway_keymap_routable_key_count(); i++) {
        uint16_t usage = gateway_keymap_routable_usage_at(i);
        const char *name = gateway_keymap_key_name(usage);
        const char *route = gateway_keymap_get_route(usage) == GATEWAY_ROUTE_SOFTWARE
                                ? "software" : "passthrough";
        char entry[64];
        int written = snprintf(entry, sizeof(entry), "%s{\"key\":\"%s\",\"route\":\"%s\"}",
                               off ? "," : "", name ? name : "?", route);
        if (written <= 0 || (size_t)written >= sizeof(entry)) {
            break;  // 防御：键名为编译期常量（最长 volume_mute ≈42B），正常不可达
        }
        if (off + (size_t)written + 1 > sizeof(routes)) {
            // 当前片放不下 → 发出（more=true）后开新片重拼（去掉前导逗号）。
            (void)voice_ble_send_gateway_keymap(routes, seq, true);
            seq++;
            off = 0;
            written = snprintf(entry, sizeof(entry), "{\"key\":\"%s\",\"route\":\"%s\"}",
                               name ? name : "?", route);
            if (written <= 0 || (size_t)written >= sizeof(entry)) {
                break;
            }
        }
        memcpy(routes + off, entry, (size_t)written);
        off += (size_t)written;
        routes[off] = '\0';
    }
    (void)voice_ble_send_gateway_keymap(routes, seq, false);  // 尾片（含空表）
}

// 按键沿：小米 usage 经 keymap 翻译后按动作路由——键盘/Consumer 直通 HOGP 输出给
// 目标设备系统层；截留键（语音/电源/tv）中语音键会话沿由 ATVV 帧驱动
// （gateway_atvv_on_press），HID 0x003E 沿忽略防双触发，电源/tv 仅日志。
static void gateway_on_key(uint16_t usage, bool pressed)
{
    gateway_key_action_t action = gateway_keymap_translate(usage);
    // INFO（2026-10-12 提级）：按键到达是「遥控器→设备 HID 报告通道」的唯一观测点，
    // DEBUG 级在默认日志电平下不可见，曾让"语音键正常、其它键全死"的双通道问题
    // 无法分叉（到达?→发送?→门控?）。
    ESP_LOGI(TAG, "gw key usage=0x%04x %s kind=%d value=0x%lx", usage,
             pressed ? "down" : "up", (int)action.kind, (unsigned long)action.value);
    switch (action.kind) {
    case GATEWAY_KEY_KEYBOARD: {
        // A20：返回值不再丢——HOGP 发送失败（链路未就绪/mbuf 耗尽）必须可见。
        const int rc = gateway_hogp_send_keyboard((uint8_t)action.value, pressed);
        if (rc != 0) {
            ESP_LOGW(TAG, "hogp keyboard send 0x%02x %s rc=%d",
                     (unsigned)(action.value & 0xFF), pressed ? "down" : "up", rc);
        }
        break;
    }
    case GATEWAY_KEY_CONSUMER: {
        const int rc = gateway_hogp_send_consumer(action.value, pressed);
        if (rc != 0) {
            ESP_LOGW(TAG, "hogp consumer send usage=0x%lx %s rc=%d",
                     (unsigned long)action.value, pressed ? "down" : "up", rc);
        }
        break;
    }
    case GATEWAY_KEY_SOFTWARE:
        // P1 隧道融合：软件路由键经 state_tx 上报桌面端自定义（网关模式才有小米
        // 按键流，普通模式此分支不可达）
        (void)voice_ble_send_gateway_key(gateway_keymap_key_name(usage), pressed);
        break;
    case GATEWAY_KEY_INTERCEPT:
        ESP_LOGI(TAG, "小米键截留 usage=0x%04x %s", usage, pressed ? "按下" : "松开");
        break;
    }
}

// 小米语音键会话沿（ATVV control 帧驱动，NimBLE host 任务上下文）：
// 与物理主键同链（APP_INPUT_SOURCE_XIAOMI），交互状态机无感知切换。
static void gateway_atvv_on_press(bool pressed)
{
    s_xiaomi_voice_pressed = pressed;
    if (pressed) {
        // 清上一会话残留（含被拒会话溢出的样本），hold 阈值期间新语音重新暂存
        audio_pipeline_external_reset();
        queue_primary_down_event(APP_INPUT_SOURCE_XIAOMI, 0);
    } else {
        queue_primary_up_event(APP_INPUT_SOURCE_XIAOMI, 0);
    }
}

// ATVV 解码 PCM 帧 → audio_pipeline 外部源缓冲
static void gateway_atvv_on_pcm(const int16_t *pcm, size_t samples)
{
    (void)audio_pipeline_feed_pcm(pcm, samples);
}

// 尾包宽限到期：入队由 app_event_task 执行停录收尾（stop 同步等 drain，勿在
// esp_timer 任务上下文长阻塞——tap/encoder 轮询定时器在同任务）。
void xiaomi_stop_delay_timer_cb(void *arg)
{
    (void)arg;
    queue_app_event(APP_EVENT_XIAOMI_STOP_DUE);
}

static void gateway_on_link(bool connected)
{
    // 屏幕提示用英文：LVGL 内嵌字体无 CJK 字形（现有 UI 文案全英文），中文会渲染成方框。
    // 短文案适配 135px 宽屏顶部调试行（电量百分比左侧仅约 66px 可用）。
    ui_status_set_gateway_link(connected ? "RC: OK" : "RC: LOST");
    ESP_LOGI(TAG, "小米链路%s", connected ? "就绪" : "断开");
    if (connected) {
        // ATVV 发现串行在 HID 发现之后（NimBLE 每连接同时仅一个 GATT 过程）
        xiaomi_atvv_client_on_link_ready(gateway_hid_host_conn_handle());
    } else {
        xiaomi_atvv_client_on_link_down();
        // 链路断开释放悬挂按住态：否则语音键会话沿丢失，主键状态机永远等不到 up
        if (s_xiaomi_voice_pressed) {
            s_xiaomi_voice_pressed = false;
            queue_primary_up_event(APP_INPUT_SOURCE_XIAOMI, 0);
        }
        if (s_xiaomi_stop_pending) {
            // 宽限未到期链路先断：录音已无新尾包，立即收尾
            s_xiaomi_stop_pending = false;
            (void)esp_timer_stop(s_xiaomi_stop_delay_timer);
            queue_app_event(APP_EVENT_XIAOMI_STOP_DUE);
        }
    }
}

// ---- P1 切换器（目标选择）----
static gateway_switcher_t s_switcher;
static esp_timer_handle_t s_switcher_timer;

static gateway_switcher_peer_t switcher_peer_from(const uint8_t id_addr[6], uint8_t addr_type)
{
    gateway_switcher_peer_t peer;
    memcpy(peer.addr, id_addr, 6);
    peer.addr_type = addr_type;
    return peer;
}

// 屏幕上的目标提示：切换中显示"正在切换"，连上后显示目标名。
static void gateway_switcher_show_target(const char *prefix)
{
    uint8_t id_addr[6];
    uint8_t addr_type = 0;
    char display[40];
    if (gateway_targets_current_peer(id_addr, &addr_type)) {
        const int index =
            gateway_targets_core_find(gateway_targets_table(), id_addr, addr_type);
        if (index >= 0) {
            char name[32];
            gateway_targets_core_display_name(&gateway_targets_table()->items[index], name,
                                              sizeof(name));
            snprintf(display, sizeof(display), "%s%s", prefix, name);
            ui_status_set_gateway_link(display);
            return;
        }
    }
    ui_status_set_gateway_link(prefix[0] ? prefix : NULL);
}

// 执行切换器产出的动作（纯逻辑只给意图，这里落 NimBLE/屏幕）。
static void gateway_switcher_run(const gateway_switcher_actions_t *actions)
{
    for (int i = 0; i < actions->count; i++) {
        const gateway_switcher_action_t action = actions->items[i];
        ESP_LOGI(TAG, "切换器动作: %s (state=%s)", gateway_switcher_action_name(action),
                 gateway_switcher_state_name(s_switcher.state));
        switch (action) {
        case GATEWAY_SWITCHER_ACTION_DISCONNECT_CURRENT:
            if (voice_ble_is_connected()) {
                (void)voice_ble_disconnect(0);
            }
            break;
        case GATEWAY_SWITCHER_ACTION_START_ADV:
            // 广播由 voice_ble 的看门狗在断开后自动重开，这里只记日志（显式重开见
            // voice_ble_ensure_advertising，本阶段不需要）。
            break;
        case GATEWAY_SWITCHER_ACTION_REJECT_PEER:
            ESP_LOGW(TAG, "非目标桌面端连接，主动断开");
            (void)voice_ble_disconnect(0);
            break;
        case GATEWAY_SWITCHER_ACTION_ACCEPT_PEER:
            break;
        case GATEWAY_SWITCHER_ACTION_UI_SWITCHING:
            gateway_switcher_show_target("切换中: ");
            break;
        case GATEWAY_SWITCHER_ACTION_UI_CONNECTED:
            gateway_switcher_show_target("");
            break;
        case GATEWAY_SWITCHER_ACTION_UI_ERROR:
            ESP_LOGW(TAG, "切换超时，回退上一目标");
            ui_status_set_gateway_link("切换失败");
            break;
        case GATEWAY_SWITCHER_ACTION_UI_IDLE:
            ui_status_set_gateway_link(NULL);
            break;
        case GATEWAY_SWITCHER_ACTION_NONE:
        default:
            break;
        }
    }
}

// ─── 侧键切换器（网关模式）─────────────────────────────────────────────
// 短按一次：显示当前目标（3s 预览窗）；窗口内再短按一次：轮流切换到下一个目标。
// 录音进行中保留侧键的取消语义（转发桌面端）。普通模式侧键行为完全不变。
#define SIDE_SWITCH_PREVIEW_WINDOW_MS 5000u

// 显示当前目标到浮窗。优先已选目标 → 当前连接对端 → 表里最近一次连上的目标。
// 注意：voice_ble 的 s_current_peer 是**单值**，而网关模式下设备同时维持 OS-HID 链路与
// 桌面端 app 链路（CONFIG_BT_NIMBLE_MAX_CONNECTIONS=3），任一链路断连都会把单值 current_peer
// 清掉（app 仍在连时也如此）——所以这里不能只依赖 current_peer，必须落到目标表兜底。
void side_switch_show_current(void)
{
    char name[32] = {0};
    uint8_t id_addr[6];
    uint8_t addr_type = 0;
    const gateway_target_table_t *table = gateway_targets_table();

    if (s_switcher.selected_valid) {
        const int idx = gateway_targets_core_find(table, s_switcher.selected.addr,
                                                  s_switcher.selected.addr_type);
        if (idx >= 0) {
            gateway_targets_core_display_name(&table->items[idx], name, sizeof(name));
        }
    }
    if (name[0] == '\0' && gateway_targets_current_peer(id_addr, &addr_type)) {
        const int idx = gateway_targets_core_find(table, id_addr, addr_type);
        if (idx >= 0) {
            gateway_targets_core_display_name(&table->items[idx], name, sizeof(name));
        }
    }
    if (name[0] == '\0' && table->count > 0) {
        int best = 0;
        for (int i = 1; i < table->count; i++) {
            if (table->items[i].last_seen_s > table->items[best].last_seen_s) {
                best = i;
            }
        }
        gateway_targets_core_display_name(&table->items[best], name, sizeof(name));
    }

    const bool peer_ok = gateway_targets_current_peer(id_addr, &addr_type);
    ui_status_show_switch_preview(name[0] ? name : "No target");
    s_side_switch_preview = true;
    s_side_switch_preview_ms = (uint32_t)esp_log_timestamp();
    ESP_LOGI(TAG, "侧键预览目标: %s (peer=%d sel=%d count=%d)",
             name[0] ? name : "(none)", (int)peer_ok, (int)s_switcher.selected_valid, table->count);
}

// 轮流切换到下一个目标（到头回绕）；目标表只有 1 项时不动。
void side_switch_cycle(void)
{
    const gateway_target_table_t *table = gateway_targets_table();
    const int count = table->count;
    if (count <= 0) {
        ESP_LOGW(TAG, "侧键切换: 目标表为空");
        return;
    }
    int cur = 0;
    if (s_switcher.selected_valid) {
        const int f = gateway_targets_core_find(table, s_switcher.selected.addr,
                                                s_switcher.selected.addr_type);
        if (f >= 0) {
            cur = f;
        }
    }
    if (count == 1) {
        ESP_LOGI(TAG, "侧键切换: 仅一个目标，无需轮换");
        ui_status_show_switch_preview("1 target only");
        s_side_switch_preview_ms = (uint32_t)esp_log_timestamp();
        return;
    }
    const int next = (cur + 1) % count;
    s_side_switch_preview = false;
    ui_status_hide_switch_preview();
    ESP_LOGI(TAG, "侧键切换: #%d -> #%d (共 %d)", cur, next, count);
    gateway_select_target(next, false);
}

static void gateway_switcher_timer_cb(void *arg)
{
    (void)arg;
    if (gateway_mode_get() != GATEWAY_MODE_GATEWAY) {
        return;
    }
    // 侧键预览超时：恢复常规目标名显示（不切换）。
    if (s_side_switch_preview &&
        (uint32_t)(esp_log_timestamp() - s_side_switch_preview_ms) >=
            SIDE_SWITCH_PREVIEW_WINDOW_MS) {
        s_side_switch_preview = false;
        ui_status_hide_switch_preview();
        ESP_LOGI(TAG, "侧键预览超时关闭");
    }
    gateway_switcher_actions_t actions;
    gateway_switcher_tick(&s_switcher, (uint32_t)(esp_log_timestamp()), &actions);
    gateway_switcher_run(&actions);
}

// 把「当前连接的对端」设为网关目标（桌面端 --gateway-target self 用）。对端未连接时忽略。
void gateway_select_self(void)
{
    uint8_t id_addr[6];
    uint8_t addr_type = 0;
    if (!gateway_targets_current_peer(id_addr, &addr_type)) {
        ESP_LOGW(TAG, "gateway_select_target self: 当前无对端");
        return;
    }
    const int index = gateway_targets_core_find(gateway_targets_table(), id_addr, addr_type);
    if (index < 0) {
        ESP_LOGW(TAG, "gateway_select_target self: 对端不在目标表内");
        return;
    }
    ESP_LOGI(TAG, "gateway_select_target self -> #%d", index);
    gateway_select_target(index, false);
}

// 用户从菜单选定目标（P1 第 5 步的 LVGL 菜单调用）。
void gateway_select_target(int target_index, bool clear)
{
    gateway_switcher_actions_t actions;
    if (clear) {
        gateway_switcher_clear_selection(&s_switcher, &actions);
        gateway_switcher_run(&actions);
        return;
    }
    const gateway_target_table_t *table = gateway_targets_table();
    if (target_index < 0 || target_index >= table->count) {
        return;
    }
    const gateway_target_t *item = &table->items[target_index];
    const gateway_switcher_peer_t peer = switcher_peer_from(item->id_addr, item->addr_type);
    ESP_LOGI(TAG, "选择目标 #%d", target_index);
    gateway_switcher_select(&s_switcher, &peer, (uint32_t)esp_log_timestamp(), &actions);
    gateway_switcher_run(&actions);
}

// 目标侧（peripheral）对端身份：桌面端连上/断开时更新当前对端，并在连接建立时登记到
// 目标表（P1 切换器用它列目标）。切到别的模式不影响表内容，只影响是否继续登记。
static void gateway_on_peer(bool connected, const uint8_t id_addr[6], uint8_t addr_type)
{
    gateway_targets_set_current_peer(connected, id_addr, addr_type);
    if (gateway_mode_get() != GATEWAY_MODE_GATEWAY) {
        return;
    }
    const uint32_t now_ms = (uint32_t)esp_log_timestamp();
    gateway_switcher_actions_t actions;
    if (connected) {
        int index = gateway_targets_note_peer(id_addr, addr_type);
        if (index >= 0) {
            char display[32];
            gateway_targets_core_display_name(&gateway_targets_table()->items[index], display,
                                              sizeof(display));
            ESP_LOGI(TAG, "网关目标 #%d: %s", index, display);
        }
        const gateway_switcher_peer_t peer = switcher_peer_from(id_addr, addr_type);
        gateway_switcher_peer_connected(&s_switcher, &peer, now_ms, &actions);
    } else {
        gateway_switcher_peer_disconnected(&s_switcher, now_ms, &actions);
    }
    gateway_switcher_run(&actions);
}

// 按当前模式启动/停止小米链路并刷新屏幕提示；boot 翻转后与运行期复用同一入口
void gateway_apply_mode(void)
{
    ESP_LOGI(TAG, "boot 模式应用：%s", gateway_mode_name(gateway_mode_get()));
    // 桌面端据此抑制「直连遥控器 ATVV」；未连接时静默返回，订阅成功后会补发。
    voice_ble_set_gateway_mode(gateway_mode_get() == GATEWAY_MODE_GATEWAY);
    (void)voice_ble_send_gateway_status();
    // 目标表 + 切换器：网关模式才有意义（普通模式不登记，避免污染表内容）。
    if (gateway_mode_get() == GATEWAY_MODE_GATEWAY) {
        gateway_targets_init();
        gateway_switcher_init(&s_switcher);
        voice_ble_set_peer_callback(gateway_on_peer);
        if (!s_switcher_timer) {
            // 500ms 轮询：只用于切换超时判定（纯逻辑无内部定时器）。
            const esp_timer_create_args_t args = {
                .callback = gateway_switcher_timer_cb,
                .name = "gw_switcher",
            };
            if (esp_timer_create(&args, &s_switcher_timer) == ESP_OK) {
                (void)esp_timer_start_periodic(s_switcher_timer, 500 * 1000);
            }
        }
    } else {
        voice_ble_set_peer_callback(NULL);
        if (s_switcher_timer) {
            (void)esp_timer_stop(s_switcher_timer);
        }
    }
    if (gateway_mode_get() == GATEWAY_MODE_GATEWAY) {
        ui_status_set_gateway_link("RC: ...");
        // 外部源 PCM 缓冲在模式入口预创建：把 64KB PSRAM 分配移出「按下→首帧」
        // 关键路径；失败在此一次性暴露（语音键按下时 start_ext 仍会自行重试）。
        esp_err_t ext_err = audio_pipeline_external_prepare();
        if (ext_err != ESP_OK) {
            ESP_LOGE(TAG, "网关外部音频缓冲预创建失败: %s", esp_err_to_name(ext_err));
        }
        gateway_hid_host_set_notify_router(xiaomi_atvv_client_notify_router);
        ESP_ERROR_CHECK(xiaomi_atvv_client_start(gateway_atvv_on_press,
                                                 gateway_atvv_on_pcm));
        ESP_ERROR_CHECK(gateway_hid_host_start(gateway_on_key, gateway_on_link));
    } else {
        xiaomi_atvv_client_stop();
        gateway_hid_host_set_notify_router(NULL);
        gateway_hid_host_stop();
        ui_status_set_gateway_link(NULL);  // 普通模式不显示网关调试行
    }
}

