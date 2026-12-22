#include "app_power.h"

#include "app_logic.h"
#include "app_gateway.h"
#include "app_settings.h"
#include "app_ota.h"
#include "bmi270.h"
#include "mini_encoder_c.h"
#include "xiaomi_atvv_client.h"
#include "stick_s3_board.h"
#include "esp_sleep.h"
#include "esp_pm.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "ui_status.h"
#include "voice_ble.h"
#include "voice_net.h"

static const char *TAG = "voice_stick";

#define BATTERY_REFRESH_FALLBACK_MS (10 * 1000)
#define SENSOR_POLL_POWER_LOG_BIT (1u << 5)
#define DISPLAY_DIM_TIMEOUT_MS (10 * 1000)
#define DISPLAY_OFF_TIMEOUT_MS (20 * 1000)
#define POWEROFF_TIMEOUT_MS (5 * 60 * 1000)
#define DISC_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)
#define USB_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)
#define DISPLAY_DIM_BRIGHTNESS 4
#define DISPLAY_ACTIVE_BRIGHTNESS 20
#define HOST_RESPONSE_TIMEOUT_MS (30 * 1000)
#define PICKUP_POLL_INTERVAL_US (500 * 1000ULL)
#define ENCODER_POLL_INTERVAL_US (10 * 1000ULL)
#define ENCODER_POLL_S2_INTERVAL_US (50 * 1000ULL)
#define IMU_POLL_INTERVAL_US (200 * 1000ULL)
#define IMU_POLL_S2_INTERVAL_US (500 * 1000ULL)
#define PICKUP_POLL_S2_INTERVAL_US (1000 * 1000ULL)
#define LVGL_TICK_NORMAL_PERIOD_MS 10
#define LVGL_TICK_S2_PERIOD_MS 50
#define DISPLAY_DIM_TIMEOUT_US (DISPLAY_DIM_TIMEOUT_MS * 1000ULL)
#define DISPLAY_OFF_TIMEOUT_US (DISPLAY_OFF_TIMEOUT_MS * 1000ULL)
#define POWEROFF_TIMEOUT_US (POWEROFF_TIMEOUT_MS * 1000ULL)
#define DISC_POWEROFF_TIMEOUT_US (DISC_POWEROFF_TIMEOUT_MS * 1000ULL)
#define USB_POWEROFF_TIMEOUT_US (USB_POWEROFF_TIMEOUT_MS * 1000ULL)
#define BATTERY_REFRESH_FALLBACK_US (BATTERY_REFRESH_FALLBACK_MS * 1000ULL)

void restart_display_dim_timer(void)
{
    if (!s_display_dim_timer) {
        return;
    }
    (void)esp_timer_stop(s_display_dim_timer);
    if (display_keep_awake()) {
        return;  // 供电态常亮：不进入 S1 dim 降级（空闲时也无操作可省）
    }
    if (!s_recording && !s_ota_updating) {
        esp_err_t err = esp_timer_start_once(s_display_dim_timer, DISPLAY_DIM_TIMEOUT_US);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "start dim timer failed: %s", esp_err_to_name(err));
        }
    }
}

// S1→S2 计时器：仅当已进入 Resting（dimmed）且无录音/OTA 时才推进。
void restart_display_off_timer(void)
{
    if (!s_display_off_timer) {
        return;
    }
    (void)esp_timer_stop(s_display_off_timer);
    if (s_display_dimmed && !s_screen_off && !display_keep_awake() &&
        !s_recording && !s_ota_updating) {
        esp_err_t err = esp_timer_start_once(s_display_off_timer, DISPLAY_OFF_TIMEOUT_US);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "start display-off timer failed: %s", esp_err_to_name(err));
        }
    }
}

// S2→S3 关机计时器（原 deep_sleep_timer 改造，T_pwr=5min；USB 供电且开关开启时 T_usb=10min）。
// 允许 BLE 连接态关机；录音/OTA 时暂停；USB 供电仅在 usb_auto_off 开启时计时。
void restart_poweroff_timer(void)
{
    if (!s_poweroff_timer) {
        return;
    }
    (void)esp_timer_stop(s_poweroff_timer);
    if (poweroff_allowed_now()) {
        const uint64_t timeout_us = is_external_powered() ? USB_POWEROFF_TIMEOUT_US
                                                          : POWEROFF_TIMEOUT_US;
        esp_err_t err = esp_timer_start_once(s_poweroff_timer, timeout_us);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "start poweroff timer failed: %s", esp_err_to_name(err));
        }
    } else if (is_external_powered()) {
        ESP_LOGD(TAG, "poweroff timer paused while external power is present");
    } else if (s_recording || s_ota_updating || voice_ble_ota_is_active() ||
               voice_net_ota_is_active()) {
        ESP_LOGD(TAG, "poweroff timer paused while recording or OTA is active");
    }
}


static void display_dim_timer_cb(void *arg)
{
    (void)arg;

    if (!s_display_dimmed && !s_recording && !s_ota_updating) {
        esp_err_t err = ui_status_set_brightness(DISPLAY_DIM_BRIGHTNESS);
        if (err == ESP_OK) {
            s_display_dimmed = true;
            ui_status_set_idle_dimmed(true);
            // 进入 S1 Resting：启动拿起轮询 + S1→S2 与 S2→S3 计时器。
            set_pickup_polling_enabled(true);
            restart_display_off_timer();
            restart_poweroff_timer();
            s_power_screen_mode = POWER_MODE_S1_RESTING;
            power_log_refresh_mode();
            ESP_LOGI(TAG, "display dimmed after inactivity (S1)");
        } else {
            ESP_LOGW(TAG, "dim display failed: %s", esp_err_to_name(err));
        }
    }
}

esp_err_t init_display_dim_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = display_dim_timer_cb,
        .name = "display_dim",
    };
    return esp_timer_create(&timer_args, &s_display_dim_timer);
}

static void poweroff_timer_cb(void *arg)
{
    (void)arg;
    queue_app_event(APP_EVENT_ENTER_POWER_OFF);
}

static void display_off_timer_cb(void *arg)
{
    (void)arg;
    // 仅在 S1(Resting) 态推进到 S2。S2 只把背光 PWM 设为 0，不关 L3B 层电源。
    // 关 L3B 会让 LCD panel 也掉电，唤醒后 panel 状态丢失需要重新 init 才能显示
    // （PWM 即使恢复 duty=32 也只是背光通电、panel 仍黑屏）。
    // 背光 PWM duty=0 时 LED 不通电，省电等价于关 L3B 的背光部分；MIC/SPK 在 S2 不工作
    // 时本就不耗电，因此 L3B 实际省电收益有限。BLE 与 panel 持续供电换取唤醒即亮屏。
    if (s_display_dimmed && !s_screen_off && !s_recording && !s_ota_updating) {
        (void)ui_status_set_brightness(0);
        s_screen_off = true;
        s_power_screen_mode = POWER_MODE_S2_SCREEN_OFF;
        power_log_refresh_mode();
        // 电池供电时切 SAVE 档（40MHz DFS + light sleep）并把轮询定时器降频（§4.3）；
        // USB 供电保持 PERF 不变，COM 口调试行为不回归。
        enter_s2_pm_save();
        ESP_LOGI(TAG, "display off after inactivity (S2), BLE & panel kept");
    }
}

static void host_response_timer_cb(void *arg)
{
    (void)arg;
    queue_app_event(APP_EVENT_HOST_RESPONSE_TIMEOUT);
}

// 双击/按住阈值共用定时器回调。
// 阶段一（s_hold_threshold_pending）：按住 300ms 确认 → 启动录音，发送 button_down。
// 阶段二（s_double_click_pending）：双击窗口 500ms 超时 → 单次短击，发送 button_click。
static void double_click_timer_cb(void *arg)
{
    (void)arg;

    // A9：双击回调原在此内联启动录音（I2S/ES8311/Opus 初始化，毫秒~百毫秒级）
    // 并发 BLE 帧，全部挤在 esp_timer 共享任务里 → 手势窗口/空闲计时/OTA 看门狗
    // 抖动。现只派发事件，重活移交 app_event_task（同 disc_poweroff 范式）；
    // 处理器以**标志复核**领取（派发延迟窗口内被新按键周期消费则安全空操作）。
    // click_to_talk 首击延迟确认：双击窗口超时无第二次 click -> 确认启动录音。
    if (s_click_to_talk_pending_start) {
        queue_app_event(APP_EVENT_CLICK_TO_TALK_CONFIRM);
        return;
    }

    if (s_recording_retry_pending) {
        // A9：重活（start_recording + BLE 帧 + 重试续臂）移交 app_event_task。
        queue_app_event(APP_EVENT_RECORDING_RETRY_TICK);
        return;
    }

    if (s_hold_threshold_pending) {
        // A9：重活（start_recording + button_down + 可能的重试续臂）移交 app_event_task。
        queue_app_event(APP_EVENT_HOLD_THRESHOLD_CONFIRM);
        return;
    }

    if (s_double_click_pending) {
        // A9：BLE 帧发送（mbuf 分配 + 协议编码）也移交 app_event_task。
        queue_app_event(APP_EVENT_DOUBLE_CLICK_TIMEOUT);
    }
}

esp_err_t init_double_click_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = double_click_timer_cb,
        .name = "double_click",
    };
    return esp_timer_create(&timer_args, &s_double_click_timer);
}

esp_err_t init_poweroff_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = poweroff_timer_cb,
        .name = "poweroff",
    };
    return esp_timer_create(&timer_args, &s_poweroff_timer);
}

// BLE 断连关机：断连后 T_disc 内若未重连则关机。USB 供电且 usb_auto_off 关闭时不启动。
static void disc_poweroff_timer_cb(void *arg)
{
    (void)arg;
    // 二次确认：重连后取消，或 USB 供电且未开启供电态关机则放弃。
    if (voice_ble_is_connected() || (is_external_powered() && !g_app_settings.usb_auto_off)) {
        return;
    }
    queue_app_event(APP_EVENT_ENTER_POWER_OFF);
}

esp_err_t init_disc_poweroff_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = disc_poweroff_timer_cb,
        .name = "disc_poweroff",
    };
    return esp_timer_create(&timer_args, &s_disc_poweroff_timer);
}

// BLE 断连时启动 T_disc 倒计时（USB 供电仅在 usb_auto_off 开启时也计时，充电常亮默认关闭）。
void start_disc_poweroff_timer(void)
{
    if (!s_disc_poweroff_timer) {
        return;
    }
    (void)esp_timer_stop(s_disc_poweroff_timer);
    if (!is_external_powered() || g_app_settings.usb_auto_off) {
        esp_err_t err = esp_timer_start_once(s_disc_poweroff_timer, DISC_POWEROFF_TIMEOUT_US);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "start disc poweroff timer failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "BLE disconnected, will power off in %d min if not reconnected",
                     DISC_POWEROFF_TIMEOUT_MS / 60000);
        }
    } else {
        ESP_LOGD(TAG, "disc poweroff timer skipped while external power present");
    }
}

void cancel_disc_poweroff_timer(void)
{
    if (s_disc_poweroff_timer && esp_timer_is_active(s_disc_poweroff_timer)) {
        (void)esp_timer_stop(s_disc_poweroff_timer);
        ESP_LOGI(TAG, "BLE reconnected, disc poweroff timer cancelled");
    }
}

esp_err_t init_display_off_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = display_off_timer_cb,
        .name = "display_off",
    };
    return esp_timer_create(&timer_args, &s_display_off_timer);
}

esp_err_t init_host_response_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = host_response_timer_cb,
        .name = "host_response",
    };
    return esp_timer_create(&timer_args, &s_host_response_timer);
}

static void battery_refresh_timer_cb(void *arg)
{
    (void)arg;
    queue_app_event(APP_EVENT_BATTERY_REFRESH);
}

esp_err_t init_battery_refresh_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = battery_refresh_timer_cb,
        .name = "battery_refresh",
        .skip_unhandled_events = true,
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_battery_refresh_timer);
    if (err != ESP_OK) {
        return err;
    }
    return esp_timer_start_periodic(s_battery_refresh_timer, BATTERY_REFRESH_FALLBACK_US);
}


bool is_external_powered(void)
{
    return s_battery_charging || s_usb_powered;
}

// 供电态屏幕常亮：外部供电（充电/USB）且用户未开启 usb_auto_off 时跳过 dim/off
// 空闲降级。网关模式下灭屏/深睡会让小米遥控器链路「像失联」（深睡只能按主键
// 唤醒）；插电即常驻是桌面网关的预期形态，拔电回到电池空闲策略。
bool display_keep_awake(void)
{
    return is_external_powered() && !g_app_settings.usb_auto_off;
}

// 由当前状态推导上报模式并去重记录。各转移点只更新 s_power_screen_mode 或
// 直接调用本函数；模式未变化时不产生日志条目。
void power_log_refresh_mode(void)
{
    power_mode_t mode;
    if (s_ota_updating || voice_ble_ota_is_active() || voice_net_ota_is_active()) {
        mode = POWER_MODE_OTA;
    } else if (s_recording) {
        mode = POWER_MODE_RECORDING;
    } else if (!voice_ble_is_connected()) {
        mode = POWER_MODE_ADVERTISING;
    } else {
        mode = s_power_screen_mode;
    }
    if (mode != s_power_reported_mode) {
        s_power_reported_mode = mode;
        // A9b 二期：记条目（含 2 笔 I2C 读）入环异步执行；本函数保持纯状态推导，
        // 调用方（display 定时器/app_event/note_activity 等）不再内联阻塞在 I2C 上。
        bool pushed = false;
        portENTER_CRITICAL(&s_sensor_poll_mux);
        uint8_t next = (uint8_t)((s_power_note_head + 1) % 4);
        if (next != s_power_note_tail) {
            s_power_note_ring[s_power_note_head] = mode;
            s_power_note_head = next;
            pushed = true;
        }
        portEXIT_CRITICAL(&s_sensor_poll_mux);
        if (pushed) {
            sensor_poll_kick(SENSOR_POLL_POWER_LOG_BIT);
        } else {
            ESP_LOGW(TAG, "power note ring full, dropped mode=%d", (int)mode);
        }
    }
}

// S3 关机准入：允许 BLE 连接态关机（关机即断连），但录音/OTA 时禁止。
// USB 供电默认禁止；g_app_settings.usb_auto_off 开启时放行（空闲 T_usb 后关机）。
// 阶段 2 走 deep sleep 路径 B，阶段 3 升级为 M5PM1 真关机（路径 A）。
bool poweroff_allowed_now(void)
{
    if (s_recording || s_ota_updating || voice_ble_ota_is_active() ||
        voice_net_ota_is_active()) {
        return false;
    }
    if (is_external_powered()) {
        return g_app_settings.usb_auto_off;
    }
    return true;
}

void enter_power_off(void)
{
    if (s_recording || s_ota_updating || voice_ble_ota_is_active() ||
        voice_net_ota_is_active()) {
        restart_poweroff_timer();
        return;
    }

    if (is_external_powered()) {
        ESP_LOGI(TAG, "skip power off while charging or USB powered");
        restart_poweroff_timer();
        return;
    }

    bool charging = false;
    bool usb_powered = false;
    esp_err_t power_err = stick_s3_board_battery_charging(&charging);
    if (power_err == ESP_OK) {
        power_err = stick_s3_board_usb_powered(&usb_powered);
    }
    if (power_err == ESP_OK && (charging || usb_powered)) {
        s_battery_charging = charging;
        s_usb_powered = usb_powered;
        ESP_LOGI(TAG, "skip power off after fresh power check charging=%d usb=%d",
                 charging, usb_powered);
        restart_poweroff_timer();
        return;
    }

    const gpio_num_t wake_gpio = STICK_S3_PIN_BUTTON_FRONT;

    // 关机前收尾：关背光、停录音 PM 锁。
    release_recording_pm_locks();
    ESP_ERROR_CHECK_WITHOUT_ABORT(ui_status_set_brightness(0));

    // 路径 A（M5PM1 真关机 + BMI270 拿起唤醒）暂禁用：关机位 0x0C=0xA1 与 PYG4 WAKE 配置
    // 在无法获取串口日志的情况下难以验证，且若关机未真正执行会污染后续 deep sleep 唤醒源。
    // 待串口日志恢复后单独调试启用。当前 S3 走路径 B（deep sleep），前键 ext1 唤醒。
#if 0
    if (bmi270_present()) {
        esp_err_t wake_err = bmi270_enable_pickup_wake();
        if (wake_err == ESP_OK) {
            ESP_LOGI(TAG, "power off via M5PM1 shutdown (path A), IMU pickup wake armed");
            stick_s3_board_power_off();
            ESP_LOGW(TAG, "M5PM1 shutdown did not power off, fallback to deep sleep");
        } else {
            ESP_LOGW(TAG, "pickup wake setup failed, fallback to deep sleep: %s",
                     esp_err_to_name(wake_err));
        }
    } else {
        ESP_LOGI(TAG, "BMI270 absent, power off via deep sleep (path B)");
    }
#endif

    // 路径 B：ESP32 deep sleep，前键 ext1 唤醒。
    ESP_LOGI(TAG, "entering power off (deep sleep path B), wake on front button GPIO%d",
             wake_gpio);

    /* 关机前优雅断开 BLE：直接 deep sleep 会让链路无声消失，对端只能靠
       supervision timeout 发现（WinRT 对静默消失的空闲连接甚至可能不投递
       断连事件，主机侧留存"已连接"僵尸会话，设备唤醒重播后无法回连，
       卡 pairing 屏）。先 terminate 让主机立刻收到断连事件再睡。超时也
       继续睡，不阻塞关机。 */
    if (voice_ble_is_connected()) {
        (void)voice_ble_disconnect(1000);
    }

    /* 关机准备（关背光/面板、断 L3B 麦克风供电）必须放在所有可能中止的分支之后：
       旧顺序在 ext1 配置失败或主键仍按住而中止时已执行不可逆准备，导致设备仍在运行
       但屏幕永久黑、麦克风断电。见 Doc/Plan/architecture-review-... P1-A5。 */

    /* Clear any stale wakeup source bits left over from light sleep / esp_pm
       configuration (e.g. gpio_wakeup_enable on the PMIC IRQ line). Without
       this the chip can wake immediately from an unrelated trigger. */
    (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);

    /* Keep RTC peripherals powered so the internal pull-up on the wake pin
       remains effective in deep sleep; combined with the explicit RTC pull-up
       below this prevents GPIO%d from floating low and self-waking. */
    (void)esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    (void)rtc_gpio_pulldown_dis(wake_gpio);
    (void)rtc_gpio_pullup_en(wake_gpio);

    esp_err_t err = esp_sleep_enable_ext1_wakeup_io(1ULL << wake_gpio,
                                                    ESP_EXT1_WAKEUP_ANY_LOW);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "enable deep sleep wake failed: %s", esp_err_to_name(err));
        restart_poweroff_timer();
        return;
    }

    /* Wait for the wake pin to settle high (button release bounce, parasitic
       capacitance, etc.). If it stays low we would just wake up immediately
       after esp_deep_sleep_start(), so abort and retry later. */
    int wait_ms = 0;
    while (primary_button_held() && wait_ms < 200) {
        vTaskDelay(pdMS_TO_TICKS(10));
        wait_ms += 10;
    }
    if (primary_button_held()) {
        ESP_LOGW(TAG, "front button still low after %d ms, abort power off", wait_ms);
        restart_poweroff_timer();
        return;
    }

    ESP_LOGI(TAG, "power off go (wait_ms=%d level=%d)", wait_ms,
             gpio_get_level(wake_gpio));
    // 进 S3 前记录关机段起点；RTC RAM 锚点与 flush 由 power_log 组件内部处理。
    // 放在所有中止检查之后，确保只在真正 commit 深睡时落一条 S3 记录。
    s_power_reported_mode = POWER_MODE_S3_POWER_OFF;
    power_log_note_mode(POWER_MODE_S3_POWER_OFF);
    // 到这里已不可能中止：执行不可逆的关机准备，然后立刻深睡。
    ui_status_prepare_deep_sleep();
    stick_s3_board_prepare_deep_sleep();
    esp_deep_sleep_start();
}

void note_activity(void)
{
    // 任何用户活动（拿起/按键/编码器）都先把连接拉到快档并推迟空闲降档——
    // 移植自 2.4.10 fb09bec（五连修 #3）：central 应用参数更新有 ~5s 延迟，
    // 由「拿起到开口」的自然间隔吸收（幂等，已是快档时不发请求）。
    cancel_idle_slow_interval();
    (void)voice_ble_request_fast_interval();
    if (s_screen_off || s_display_dimmed) {
        // S2 → S0：先回 PERF 档并恢复轮询周期，再恢复背光。S2 因没关 L3B、panel
        // 一直供电，PWM 恢复即亮屏；S1 从未进 SAVE 档，exit_s2_pm_save 为空操作。
        exit_s2_pm_save();
        esp_err_t err = ui_status_set_brightness(DISPLAY_ACTIVE_BRIGHTNESS);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "restore brightness failed: %s", esp_err_to_name(err));
        }
        s_screen_off = false;
        s_display_dimmed = false;
        ui_status_set_idle_dimmed(false);
    }
    // 回到 Active 态：停止拿起轮询，重启三级空闲计时器。
    set_pickup_polling_enabled(false);
    restart_display_dim_timer();
    restart_display_off_timer();
    restart_poweroff_timer();
    // 任何活动均回到 S0 屏幕态；录音/OTA/广播期间 refresh 仍会上报叠加态。
    s_power_screen_mode = POWER_MODE_S0_ACTIVE;
    power_log_refresh_mode();
}

void set_pickup_polling_enabled(bool enabled)
{
    if (!s_pickup_poll_timer) {
        return;
    }
    if (enabled) {
        if (!esp_timer_is_active(s_pickup_poll_timer)) {
            esp_err_t err = esp_timer_start_periodic(s_pickup_poll_timer, PICKUP_POLL_INTERVAL_US);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "start pickup poll failed: %s", esp_err_to_name(err));
            }
        }
    } else {
        (void)esp_timer_stop(s_pickup_poll_timer);
    }
}

// ===== S2 息屏省电：两档 PM 配置运行期切换（方案 Doc/Plan/s2-cpu-dvfs-light-sleep.md）=====
// PERF（默认）：min=max=240MHz、关 light sleep——S0/S1、USB 供电任意态、录音/OTA 期间。
// SAVE：min=40MHz(XTAL)、max=240MHz、开 light sleep——仅 S2 息屏且电池供电。
// 锁 240MHz 只为 USB-Serial-JTAG 调试，电池态本无 COM 口可挂，SAVE 档代价为零；
// esp_pm_configure 支持运行期重复调用，切换点全在既有状态机转移点。
bool s_pm_save_active;

void apply_pm_config_perf(void)
{
    if (!s_pm_save_active) {
        return;
    }
    s_pm_save_active = false;
    esp_pm_configure(&(esp_pm_config_t){
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = false,
    });
    ESP_LOGI(TAG, "pm config -> PERF (240MHz lock)");
}

void apply_pm_config_save(void)
{
    if (s_pm_save_active) {
        return;
    }
    s_pm_save_active = true;
    esp_pm_configure(&(esp_pm_config_t){
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_XTAL_FREQ,
        .light_sleep_enable = true,
    });
    ESP_LOGI(TAG, "pm config -> SAVE (40-240MHz DFS + light sleep)");
}

// 周期轮询定时器切档：仅在定时器已运行时 stop+重启周期（未运行的不启动，保持现状语义）。
static void set_poll_timer_period(esp_timer_handle_t timer, uint64_t normal_us,
                                  uint64_t s2_us, bool in_s2)
{
    if (!timer || !esp_timer_is_active(timer)) {
        return;
    }
    (void)esp_timer_stop(timer);
    esp_err_t err = esp_timer_start_periodic(timer, in_s2 ? s2_us : normal_us);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "switch poll timer period failed: %s", esp_err_to_name(err));
    }
}

// S2 进入（display_off_timer_cb 与供电态兜底路径）：切 SAVE 档并把周期轮询定时器降频（§4.3）。
// 拿起轮询退出 S2 后即由 note_activity 停止，无需在 exit 侧恢复周期。
void enter_s2_pm_save(void)
{
    if (s_pm_save_active || !s_screen_off || s_recording || s_ota_updating ||
        voice_ble_ota_is_active() || voice_net_ota_is_active() || is_external_powered()) {
        return;
    }
    apply_pm_config_save();
    set_poll_timer_period(s_encoder_poll_timer, ENCODER_POLL_INTERVAL_US,
                          ENCODER_POLL_S2_INTERVAL_US, true);
    set_poll_timer_period(s_imu_poll_timer, IMU_POLL_INTERVAL_US,
                          IMU_POLL_S2_INTERVAL_US, true);
    set_poll_timer_period(s_pickup_poll_timer, PICKUP_POLL_INTERVAL_US,
                          PICKUP_POLL_S2_INTERVAL_US, true);
    (void)ui_status_set_lvgl_tick_period_ms(LVGL_TICK_S2_PERIOD_MS);
}

// S2 退出（note_activity）：先恢复各定时器原周期与 LVGL tick，再回 PERF 档。
void exit_s2_pm_save(void)
{
    if (!s_pm_save_active) {
        return;
    }
    set_poll_timer_period(s_encoder_poll_timer, ENCODER_POLL_INTERVAL_US,
                          ENCODER_POLL_S2_INTERVAL_US, false);
    set_poll_timer_period(s_imu_poll_timer, IMU_POLL_INTERVAL_US,
                          IMU_POLL_S2_INTERVAL_US, false);
    (void)ui_status_set_lvgl_tick_period_ms(LVGL_TICK_NORMAL_PERIOD_MS);
    apply_pm_config_perf();
}


// 活动复位钩子：按键/拿起/BLE事件/UI变化时调用，回到 S0 Active 态并重启全部空闲计时器。

esp_err_t init_power_management(void)
{
    const esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_XTAL_FREQ,
        .light_sleep_enable = false,
    };
    esp_err_t err = esp_pm_configure(&pm_config);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "recording_cpu", &s_cpu_freq_lock);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "no_ls", &s_no_light_sleep_lock);
    if (err != ESP_OK) {
        return err;
    }
    return ESP_OK;
}

esp_err_t acquire_recording_pm_locks(void)
{
    if (s_recording_pm_locked) {
        return ESP_OK;
    }

    esp_err_t err = esp_pm_lock_acquire(s_cpu_freq_lock);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_acquire(s_no_light_sleep_lock);
    if (err != ESP_OK) {
        (void)esp_pm_lock_release(s_cpu_freq_lock);
        return err;
    }

    s_recording_pm_locked = true;
    return ESP_OK;
}

void release_recording_pm_locks(void)
{
    if (!s_recording_pm_locked) {
        return;
    }

    (void)esp_pm_lock_release(s_no_light_sleep_lock);
    (void)esp_pm_lock_release(s_cpu_freq_lock);
    s_recording_pm_locked = false;
}

esp_err_t acquire_ota_pm_locks(void)
{
    if (s_ota_pm_locked) {
        return ESP_OK;
    }

    esp_err_t err = esp_pm_lock_acquire(s_cpu_freq_lock);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_acquire(s_no_light_sleep_lock);
    if (err != ESP_OK) {
        (void)esp_pm_lock_release(s_cpu_freq_lock);
        return err;
    }

    s_ota_pm_locked = true;
    return ESP_OK;
}

void release_ota_pm_locks(void)
{
    if (!s_ota_pm_locked) {
        return;
    }

    (void)esp_pm_lock_release(s_no_light_sleep_lock);
    (void)esp_pm_lock_release(s_cpu_freq_lock);
    s_ota_pm_locked = false;
}

void stop_host_response_timer(void)
{
    if (s_host_response_timer) {
        (void)esp_timer_stop(s_host_response_timer);
    }
}

// A17：原 timer 只创建/只停止、全仓从不 start（死代码）——主机不回 ui_state 时
// 设备永远停在 recording/thinking。进入非 ready 态即武装，超时由
// host_response_timer_cb → APP_EVENT_HOST_RESPONSE_TIMEOUT 收尾。
void start_host_response_timer(void)
{
    if (!s_host_response_timer) {
        return;
    }
    (void)esp_timer_stop(s_host_response_timer);
    esp_err_t err = esp_timer_start_once(s_host_response_timer,
                                         HOST_RESPONSE_TIMEOUT_MS * 1000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "start host response timer failed: %s", esp_err_to_name(err));
    }
}

// S3 关机。阶段 2 走路径 B（deep sleep），阶段 3 升级为路径 A（M5PM1 真关机 + IMU 唤醒）。
// 允许 BLE 连接态关机（关机即断连）；USB 供电/录音/OTA 时跳过并重启计时器。

bool primary_button_held(void)
{
    if (gpio_get_level(STICK_S3_PIN_BUTTON_FRONT) == 0) {
        return true;
    }
    if (mini_encoder_c_present()) {
        bool pressed = false;
        if (mini_encoder_c_read_button(&pressed) == ESP_OK && pressed) {
            return true;
        }
    }
    return xiaomi_atvv_client_voice_pressed();
}

// esp_timer 上下文专用：编码器按钮态复用轮询缓存（同一任务，无竞态），
// 避免再做一次带超时的 I2C 活读——瞬时 I2C 失败会误判"已松开"。
// 小米语音键同样用缓存态（s_xiaomi_voice_pressed，NimBLE 任务写/app 任务读，
// 与 s_encoder_button_pressed 同模式的可接受竞态）。
bool primary_button_held_from_timer(void)
{
    return gpio_get_level(STICK_S3_PIN_BUTTON_FRONT) == 0 || s_encoder_button_pressed ||
           s_xiaomi_voice_pressed;
}

static void IRAM_ATTR pmic_irq_isr(void *arg)
{
    (void)arg;
    gpio_intr_disable(STICK_S3_PIN_PMIC_IRQ);

    BaseType_t high_task_woken = pdFALSE;
    if (!queue_app_event_from_isr(APP_EVENT_POWER_IRQ, &high_task_woken)) {
        // A19：队列满 → 事件丢失且线已 disable，原实现无补救 → 中断线永久失效
        //（只剩 10s 电池兜底）。置位交给周期电池刷新：**先清源再 enable**。
        // 刻意不在 ISR 内直接 enable：源未清时 line 仍为低电平会无限自激。
        s_pmic_irq_dropped = true;
    }
    if (high_task_woken) {
        portYIELD_FROM_ISR();
    }
}

esp_err_t init_pmic_irq(void)
{
    gpio_config_t irq_config = {
        .pin_bit_mask = 1ULL << STICK_S3_PIN_PMIC_IRQ,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&irq_config);
    if (err != ESP_OK) {
        return err;
    }

    err = gpio_wakeup_enable(STICK_S3_PIN_PMIC_IRQ, GPIO_INTR_LOW_LEVEL);
    if (err != ESP_OK) {
        return err;
    }

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    err = gpio_isr_handler_add(STICK_S3_PIN_PMIC_IRQ, pmic_irq_isr, NULL);
    if (err != ESP_OK) {
        return err;
    }

    err = gpio_set_intr_type(STICK_S3_PIN_PMIC_IRQ, GPIO_INTR_LOW_LEVEL);
    if (err != ESP_OK) {
        return err;
    }
    err = gpio_intr_enable(STICK_S3_PIN_PMIC_IRQ);
    if (err != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

void update_battery_status(void)
{
    uint8_t sys_status = 0;
    esp_err_t irq_err = stick_s3_board_clear_power_irqs(&sys_status);
    if (irq_err == ESP_OK && sys_status) {
        ESP_LOGI(TAG, "PMIC sys irq=0x%02x", sys_status);
    }

    int level = 0;
    bool charging = false;
    bool usb_powered = false;
    esp_err_t err = stick_s3_board_battery_level(&level);
    if (err == ESP_OK) {
        err = stick_s3_board_battery_charging(&charging);
    }
    if (err == ESP_OK) {
        err = stick_s3_board_usb_powered(&usb_powered);
    }
    if (err == ESP_OK) {
        const bool external_power_changed = (charging != s_battery_charging) ||
                                            (usb_powered != s_usb_powered);
        const bool level_changed = (level != s_battery_level);
        s_battery_charging = charging;
        s_usb_powered = usb_powered;
        s_battery_level = level;
        ui_status_set_battery(level, charging, usb_powered);
        if (voice_ble_is_connected() && (external_power_changed || level_changed)) {
            voice_ble_send_battery_status(level, charging, usb_powered);
        }
        if (external_power_changed) {
            ESP_LOGI(TAG, "power source changed charging=%d usb=%d",
                     charging, usb_powered);
            // 插电瞬间若已 dim/screen-off 立即恢复常亮；拔电瞬间回到电池空闲策略
            // （note_activity 按新供电状态重启三级空闲计时器并覆盖关机计时）。
            note_activity();
        }
    } else {
        ESP_LOGW(TAG, "battery read failed: %s", esp_err_to_name(err));
    }
}

void send_current_battery_status(void)
{
    if (!voice_ble_is_connected()) {
        return;
    }
    voice_ble_send_battery_status(s_battery_level, s_battery_charging, s_usb_powered);
}

bool app_ui_allows_recording_start(void)
{
    return s_app_ui_state != APP_UI_STATE_PENDING_CONFIRMATION;
}

// 录音期间快连接间隔周期重申（2026-10-11）：录音开始时的 fast 请求可能丢失或被
// central 静默忽略（实测音频通知塌到 ~2.4fps、3.4s 语音拖 28s 才送完）。每 1.5s
// 重申一次；request_fast_interval 已幂等（已是快档不发请求），此调用开销可忽略。
static esp_timer_handle_t s_fast_interval_reassert_timer;

static void fast_interval_reassert_cb(void *arg)
{
    (void)arg;
    (void)voice_ble_request_fast_interval();
}

void start_fast_interval_reassert_timer(void)
{
    if (!s_fast_interval_reassert_timer) {
        const esp_timer_create_args_t args = {
            .callback = &fast_interval_reassert_cb,
            .name = "fast_itvl_re",
        };
        if (esp_timer_create(&args, &s_fast_interval_reassert_timer) != ESP_OK) {
            return;
        }
    }
    (void)esp_timer_stop(s_fast_interval_reassert_timer);
    (void)esp_timer_start_periodic(s_fast_interval_reassert_timer, 1500 * 1000ULL);
}

void stop_fast_interval_reassert_timer(void)
{
    if (s_fast_interval_reassert_timer) {
        (void)esp_timer_stop(s_fast_interval_reassert_timer);
    }
}

// 空闲降档延迟化（2026-10-11）：ready 即切 400ms 省电档会让下一次录音的头几秒
// 音频在慢档里爬行——macOS 应用连接参数更新要 ~5s，短句（3-4s）整段都在慢档，
// 实测松键后 2.8s 才收到尾帧。改为「活动后 5 分钟内保持当前档位，纯空闲才降档」；
// 拿起/按键等 note_activity 路径同时拉快档（幂等）。电池代价量化：快档比慢档多
// ~0.5mA，5 分钟窗口每次活动只多 0.04mAh，可忽略；长时静置仍回省电档不变。
#define IDLE_SLOW_DELAY_US (300ULL * 1000 * 1000)
static esp_timer_handle_t s_idle_slow_timer;

static void idle_slow_timer_cb(void *arg)
{
    (void)arg;
    if (!s_recording && s_app_ui_state == APP_UI_STATE_READY) {
        ESP_LOGI(TAG, "idle 5min, dropping to power-save conn interval");
        (void)voice_ble_request_slow_interval();
    }
}

void schedule_idle_slow_interval(void)
{
    if (!s_idle_slow_timer) {
        const esp_timer_create_args_t args = {
            .callback = &idle_slow_timer_cb,
            .name = "idle_slow",
        };
        if (esp_timer_create(&args, &s_idle_slow_timer) != ESP_OK) {
            return;
        }
    }
    (void)esp_timer_stop(s_idle_slow_timer);
    (void)esp_timer_start_once(s_idle_slow_timer, IDLE_SLOW_DELAY_US);
}

void cancel_idle_slow_interval(void)
{
    if (s_idle_slow_timer) {
        (void)esp_timer_stop(s_idle_slow_timer);
    }
}

uint32_t elapsed_button_ms(int64_t down_us)
{
    if (down_us <= 0) {
        return 0;
    }
    int64_t elapsed_us = esp_timer_get_time() - down_us;
    if (elapsed_us < 0) {
        elapsed_us = 0;
    }
    return (uint32_t)(elapsed_us / 1000);
}

// 主键事件的 source 标签：编码器返回 "encoder"，小米语音键返回 "xiaomi"，
// 其它来源返回 NULL（省略字段）。
const char *primary_button_source_tag(void)
{
    return s_primary_press_source == APP_INPUT_SOURCE_ENCODER ? "encoder" :
           s_primary_press_source == APP_INPUT_SOURCE_XIAOMI  ? "xiaomi" : NULL;
}

// 侧键双击窗口超时：确认为单次点击，补发 button_click secondary（原单击语义）。
