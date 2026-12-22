#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "button_gpio.h"
#include "cJSON.h"
#include "control_cmd.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "driver/rtc_io.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "hal/gpio_types.h"
#include "iot_button.h"

#include "app_logic.h"
#include "app_settings.h"
#include "app_gateway.h"
#include "app_control.h"
#include "app_ota.h"
#include "app_power.h"
#include "audio_pipeline.h"
#include "bmi270.h"
#include "gateway_hid_host.h"
#include "gateway_hogp.h"
#include "gateway_keymap.h"
#include "gateway_mode.h"
#include "gateway_switcher.h"
#include "gateway_targets.h"
#include "xiaomi_atvv_client.h"
#include "mini_encoder_c.h"
#include "power_log.h"
#include "stick_s3_board.h"
#include "ui_status.h"
#include "voice_ble.h"
#include "voice_net.h"
#include "nvs.h"

static const char *TAG = "voice_stick";

#define BATTERY_REFRESH_FALLBACK_MS (10 * 1000)
#define DISPLAY_DIM_TIMEOUT_MS (10 * 1000)
#define DISPLAY_OFF_TIMEOUT_MS (20 * 1000)      // T_off：S1 Resting → S2 ScreenOff
#define POWEROFF_TIMEOUT_MS (5 * 60 * 1000)    // T_pwr：S2 ScreenOff → S3 PowerOff（连接态）
#define DISC_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)  // T_disc：BLE 断连 → S3 PowerOff
#define USB_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)   // T_usb：usb_auto_off 开启时的供电态关机时长
// A17：主机 ui_state 无响应看门狗。桌面端自身 finalizing 看门狗
// kFinalizingWatchdogTimeout=15s 会先兜住正常收尾，故取 30s：只有主机真的
// 静默（超时后仍无 ui_state）才强制回 ready；cb 内 !s_recording 条件保证
// 录音中不误伤。
#define HOST_RESPONSE_TIMEOUT_MS (30 * 1000)
#define DISPLAY_ACTIVE_BRIGHTNESS 20
#define DISPLAY_DIM_BRIGHTNESS 4
#define DISPLAY_DIM_TIMEOUT_US (DISPLAY_DIM_TIMEOUT_MS * 1000ULL)
#define DISPLAY_OFF_TIMEOUT_US (DISPLAY_OFF_TIMEOUT_MS * 1000ULL)
#define POWEROFF_TIMEOUT_US (POWEROFF_TIMEOUT_MS * 1000ULL)
#define DISC_POWEROFF_TIMEOUT_US (DISC_POWEROFF_TIMEOUT_MS * 1000ULL)
#define USB_POWEROFF_TIMEOUT_US (USB_POWEROFF_TIMEOUT_MS * 1000ULL)
#define BATTERY_REFRESH_FALLBACK_US (BATTERY_REFRESH_FALLBACK_MS * 1000ULL)
// BMI270 拿起轮询周期。仅在 S1(Resting)/S2(ScreenOff) 态启用：用户放下设备后拿起即亮屏回 S0。
// 周期过长会丢快速拿起动作，过短增加功耗；500ms 兼顾两者。BMI270 不在线时轮询空转无开销。
#define PICKUP_POLL_INTERVAL_MS (500)
#define PICKUP_POLL_INTERVAL_US (PICKUP_POLL_INTERVAL_MS * 1000ULL)

// 主按键双击检测参数。按住超过 HOLD_THRESHOLD 视为正常录音（长按）；短于此时间的按压
// 可能为双击的第一击。释放后在 WINDOW 时间内再次按下，确认双击并发送 Enter。
#define DOUBLE_CLICK_MAX_PRESS_MS 300
#define DOUBLE_CLICK_WINDOW_MS 500
// click_to_talk 首击后等双击窗口确认启动（双击回车语义 c）。窗口内第二次 click 发
// button_double_click（不启动录音，桌面端直接回车）；超时确认启动。代价：单击启动延迟此时长。
#define CLICK_TO_TALK_START_DELAY_MS 300

// hold_to_talk 在 BLE 连接就绪过渡期被拒时的录音启动重试参数。
// 设备重连后 Windows 需重新做服务发现 + 特征值订阅才能让 ble_ready 置位（约 1.5–2s），
// 在此窗口内按住按钮触发 hold threshold，start_recording 会因 ble_ready=0 被拒。
// 按住期间按短间隔重试，覆盖订阅过渡期；超时或松开则干净放弃。
#define RECORDING_RETRY_INTERVAL_MS 100   // 重试间隔
#define RECORDING_RETRY_WINDOW_MS   2000  // 重试总窗口（覆盖订阅过渡期 ~1.5s + 余量）

// IMU X 轴加速度上屏轮询周期。200ms 人眼可读、I²C 负载低；IMU 走 I²C 与录音 I²S 不同总线，
// 故常驻运行不随状态机开关。BMI270 不在线时仅刷一次 "IMU: n/a"。
#define IMU_POLL_INTERVAL_US (200 * 1000ULL)
// 敲击检测轮询周期。10ms=100Hz，覆盖 ~10-50ms 宽的敲击脉冲；录音/识别态暂停以降功耗。
#define TAP_POLL_INTERVAL_US (10 * 1000ULL)
// 体感鼠标轮询周期。20ms=50Hz，光标移动足够流畅且 BLE/I²C 负载低。仅体感态运行。
#define AIR_MOUSE_POLL_INTERVAL_US (20 * 1000ULL)
// 编码器轮询周期。10ms=100Hz，与敲击轮询一致；按钮边沿与旋转增量都经此轮询采集。
// 仅 MiniEncoderC 在线时运行；连续 I2C 失败后组件标记 absent，回调内停表。
#define ENCODER_POLL_INTERVAL_US (10 * 1000ULL)
// S2 息屏档轮询周期（方案 Doc/Plan/s2-cpu-dvfs-light-sleep.md §4.3）：SAVE 档需连续
// 30ms 空闲才进 light sleep（IDLE_TIME_BEFORE_SLEEP=3），10ms 级周期定时器会切碎空闲
// 窗口。S2 进出时由 enter/exit_s2_pm_save 重设定时器周期，退出即恢复原值。
#define ENCODER_POLL_S2_INTERVAL_US (50 * 1000ULL)
#define IMU_POLL_S2_INTERVAL_US (500 * 1000ULL)
#define PICKUP_POLL_S2_INTERVAL_MS (1000)
#define PICKUP_POLL_S2_INTERVAL_US (PICKUP_POLL_S2_INTERVAL_MS * 1000ULL)
// LVGL tick 正常/S2 周期（ms），正常值须与 ui_status.c 的 LVGL_TICK_PERIOD_MS 一致。
#define LVGL_TICK_NORMAL_PERIOD_MS 10
#define LVGL_TICK_S2_PERIOD_MS 50
// 按键事件后抑制敲击检测的窗口：覆盖"按下→录音启动"（hold_to_talk 300ms hold + 80ms 提示音
// + codec 初始化）及松开后手指余震。该窗口内 tap 轮询直接 return，避免按语音键的手指动作
// 被 IMU 误判为双击。仅作用于非录音态（录音态本就门控关闭 tap）。
#define TAP_SUPPRESS_AFTER_BUTTON_MS 600

// 基于 IMU X 轴的显示方向自动旋转。
// 当前握持方向 X 为正时画面不变；旋转 180° 后 X 为负，画面也旋转 180°。

bool s_recording;
bool s_ota_updating;
bool s_display_dimmed;   // S1 Resting：背光降到 8
bool s_screen_off;       // S2 ScreenOff：背光 0 + L3B 关，BLE 保连
bool s_recording_pm_locked;
bool s_ota_pm_locked;
bool s_battery_charging;
bool s_usb_powered;
int s_battery_level = 0;
// 设置状态（tap / usb_auto_off / encoder）在 app_settings 组件：g_app_settings。
// 按键事件后的敲击检测抑制截止时间戳（us）。在此之前 tap_poll_timer_cb 直接 return。
// 仅在 handle_primary_down/up（app_event 任务）与 tap_poll_timer_cb（timer 任务）读写，
// 均为任务上下文非 ISR，单 64 位读写在 ESP32-S3 上可接受，无需锁。
int64_t s_tap_suppress_until_us = 0;
esp_pm_lock_handle_t s_cpu_freq_lock;
// 录音/OTA 期间禁止 light sleep：SAVE 档（S2 息屏）下 light sleep 若切入会扰动
// I2S/Opus 时序；两对 acquire/release 在现有 CPU_FREQ 锁之外对称追加（方案 §4.4）。
esp_pm_lock_handle_t s_no_light_sleep_lock;
esp_timer_handle_t s_display_dim_timer;
esp_timer_handle_t s_display_off_timer;   // S1→S2
esp_timer_handle_t s_poweroff_timer;      // S2→S3（原 deep_sleep_timer 改造）
esp_timer_handle_t s_disc_poweroff_timer; // BLE 断连→S3
esp_timer_handle_t s_battery_refresh_timer;
esp_timer_handle_t s_host_response_timer;
// A19：PMIC IRQ ISR 队列满时置位，由周期电池刷新（清源后）补臂中断线。
volatile bool s_pmic_irq_dropped;
esp_timer_handle_t s_pickup_poll_timer;
esp_timer_handle_t s_imu_poll_timer;
esp_timer_handle_t s_tap_poll_timer;
esp_timer_handle_t s_air_mouse_poll_timer;
esp_timer_handle_t s_encoder_poll_timer;
// A9b：5 轮询位 + 专用传感任务（Doc/Plan/sensor-poll-task-2026-10-08.md）。
// timer 回调只守卫+踢任务；I2C 全部迁 sensor_poll_task（最坏 30-100ms 超时只卡本任务，
// 不再连坐共享 esp_timer 任务的双击窗/看门狗/息屏）。
#define SENSOR_POLL_PICKUP_BIT (1u << 0)
#define SENSOR_POLL_TAP_BIT (1u << 1)
#define SENSOR_POLL_ENCODER_BIT (1u << 2)
#define SENSOR_POLL_AIR_MOUSE_BIT (1u << 3)
#define SENSOR_POLL_IMU_BIT (1u << 4)
#define SENSOR_POLL_POWER_LOG_BIT (1u << 5)
TaskHandle_t s_sensor_task_handle;
volatile uint32_t s_sensor_poll_pending;
portMUX_TYPE s_sensor_poll_mux = portMUX_INITIALIZER_UNLOCKED;
// A9b 二期（power_log 模式切换 I2C 2 笔 @power_log.c:94/104）：refresh 侧纯状态推导，
// 记条目改入本环由 sensor_poll_task 执行（电量/充电读不再卡 display 定时器与 app_event 任务）；
// S3 关机条目仍由 enter_power_off 直呼同步（组件内唯一同步 flush 点，勿走本环）。
power_mode_t s_power_note_ring[4];
uint8_t s_power_note_head;
uint8_t s_power_note_tail;bool s_encoder_button_pressed;
// 小米语音键状态 / XIAOMI_STOP_DELAY_MS 在 app_gateway 组件（app_gateway.h）。
// MiniEncoderC 每格（detent）产生 2 个正交计数（真机验证）：跨轮询窗口累计计数，
// 每满 2 个同向计数上报 1 步；方向反转时丢弃反向余数。取值为 [-1,1] 的余数。
int32_t s_encoder_count_rem;
bool s_air_mouse_enabled = false;
uint32_t s_session_id = 1;
QueueHandle_t s_app_event_queue;
button_handle_t s_front_button;
button_handle_t s_side_button;
int64_t s_primary_down_us;
int64_t s_secondary_down_us;
uint32_t s_primary_session_id;
bool s_double_click_pending;          // 等待第二次按下（双击窗口内）
bool s_double_click_second_press;     // 第二次按下进行中，忽略其释放
bool s_hold_threshold_pending;        // 按住阈值计时中（300ms 后确认为长按）
bool s_recording_retry_pending;       // ble_ready 未就绪，按住等待录音启动重试中
int64_t s_recording_retry_deadline_us;  // 录音启动重试放弃时刻
esp_timer_handle_t s_double_click_timer;
uint32_t s_pending_button_up_duration_ms; // 暂存第一次短按的时长（窗口超时后补发 button_up）
int64_t s_click_to_talk_first_click_us;  // click_to_talk 模式首次点击时刻（用于双击检测）
bool s_click_to_talk_pending_start;      // click_to_talk 首击后等双击窗口确认启动
// 侧键双击检测：与主键独立。单击延迟到双击窗口超时后确认为 button_click；窗口内第二击发
// button_double_click。用于桌面端把侧键单击/双击映射到不同语义（进体感 vs 恢复上次输入）。
bool s_side_click_pending;                // 侧键等待第二击（双击窗口内）
uint32_t s_side_pending_duration_ms;      // 暂存第一次侧键短按时长（窗口超时后补发 button_click）
esp_timer_handle_t s_side_double_click_timer;

// power_log 模式钩子状态：叠加优先级 录音/OTA > 广播 > 屏幕态（S0/S1/S2）。
// s_power_screen_mode 单独跟踪屏幕态，录音/广播/OTA 结束后据此恢复上报模式；
// s_power_reported_mode 记录已上报模式用于去重，避免 note_activity 等高频路径
// 对同一模式重复落日志。POWER_MODE_COUNT 表示尚未上报，首次刷新必产生一条记录。
power_mode_t s_power_screen_mode = POWER_MODE_S0_ACTIVE;
power_mode_t s_power_reported_mode = POWER_MODE_COUNT;

void apply_app_ui_state(const char *state, const char *text);

primary_owner_t s_primary_owner = PRIMARY_OWNER_NONE;

// 最近一次主键按下（任意来源）的输入源：button_up/click/double_click 发送时据此
// 补 source 标签（编码器事件带 "encoder"，其它来源省略）。
// timer（double_click_timer_cb）/app_event 双任务访问，与 s_primary_owner 同模式可接受。
app_input_source_t s_primary_press_source = APP_INPUT_SOURCE_PHYSICAL;

app_ui_state_t s_app_ui_state = APP_UI_STATE_READY;

interaction_mode_t s_interaction_mode = INTERACTION_MODE_HOLD_TO_TALK;

void update_battery_status(void);
void send_current_battery_status(void);
void queue_app_event_with_ota(app_event_type_t type, uint32_t written, uint32_t size);
void handle_primary_down(app_input_source_t source, uint32_t request_id);
void handle_primary_up(app_input_source_t source, uint32_t request_id);
void finish_primary_release(app_input_source_t source);
uint32_t elapsed_button_ms(int64_t down_us);
void schedule_idle_slow_interval(void);
void cancel_idle_slow_interval(void);
// gateway_keymap 回执 / 主页图标待办状态在 app_control.h（app_control.c 定义）。
void sensor_poll_task(void *arg);
// A9b 二期：消费 power_log 记条目环（组件内去重兜底，逐条直呼同步原函数）。
void app_main(void)
{
    ESP_LOGI(TAG, "boot reset_reason=%d wakeup_cause=%d ext1_status=0x%llx",
             esp_reset_reason(), esp_sleep_get_wakeup_cause(),
             (unsigned long long)esp_sleep_get_ext1_wakeup_status());

    ESP_ERROR_CHECK(init_power_management());
    ESP_ERROR_CHECK(stick_s3_board_init());
    // 功耗记账尽早初始化（SPIFFS 挂载、RTC RAM 关机段恢复、60s VBAT 采样）。
    // 失败时优雅降级为仅 RAM 记录，不影响主流程。
    esp_err_t power_log_err = power_log_init();
    if (power_log_err != ESP_OK) {
        ESP_LOGW(TAG, "power log init failed: %s", esp_err_to_name(power_log_err));
    }
    // BLE 初始化（含 NimBLE host 任务启动）提前到屏幕初始化之前：on_sync 回调里
    // 开始广播是异步的，提前调用让「NimBLE 同步→开始广播」与耗时的 ui_status_init
    // （ST7789/LVGL）并行，缩短深睡唤醒后到设备可被发现的启动时间。
    // voice_ble_init 内部自初始化 NVS，不依赖 ui_status。
    // 回调注册也随之前移：广播/连接可能在 ui_status_init 期间就发生，
    // 必须在此之前挂好 connection/control/OTA 回调。
    voice_ble_set_connection_callback(ble_connection_cb);
    voice_ble_set_control_callback(ble_control_cb);
    voice_ble_set_ota_callback(app_ota_ble_callback);
    voice_ble_set_icon_callbacks(home_icon_apply_cb, home_icon_reset_cb);
    voice_ble_set_state_subscribed_callback(on_ble_state_subscribed);
    voice_ble_set_ota_guard_callback(voice_net_ota_is_active);
    voice_net_set_park_query(wifi_ota_park_query);
    voice_net_set_ota_callback(app_ota_wifi_callback);
    // 网关：模式初始化与 HOGP 服务注入都必须在 voice_ble_init（NimBLE 注册窗口）之前。
    // 设备恒定工作在网关模式（向下兼容普通模式行为），历史上「冷启动按住主键翻转
    // 模式」的入口已随 gateway_mode_toggle 一并移除。
    ESP_ERROR_CHECK(gateway_mode_init());
    voice_ble_set_extra_svcs(gateway_hogp_services);

    esp_err_t err = voice_ble_init();
    ESP_ERROR_CHECK(ui_status_init());
    ESP_LOGI(TAG, "heap after ui_status_init: free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    // Wi-Fi STA 侧路初始化点：放在 ui_status_init 之后（已验证的顺序）。之前 WiFi
    // 初始化会先吃光内部 RAM 让 LVGL draw buffer 分配失败 → abort 重启循环；现在
    // LVGL 改用 CLIB malloc、WiFi/TLS 缓冲下调后内部堆已有余量（见 Doc/Plan 4.4）。
    // 改任何内存配置后都先看下面这两条 heap 日志与 Voice Stick booted 的空余量。
    esp_err_t net_err = voice_net_init(voice_ble_send_wifi_status_json);
    if (net_err != ESP_OK) {
        ESP_LOGE(TAG, "voice_net init failed: %s", esp_err_to_name(net_err));
    }
    ESP_LOGI(TAG, "heap after voice_net_init: free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    ESP_ERROR_CHECK(init_display_dim_timer());
    ESP_ERROR_CHECK(init_display_off_timer());
    ESP_ERROR_CHECK(init_poweroff_timer());
    ESP_ERROR_CHECK(init_disc_poweroff_timer());
    ESP_ERROR_CHECK(init_host_response_timer());
    ESP_ERROR_CHECK(init_double_click_timer());
    ESP_ERROR_CHECK(init_side_double_click_timer());
    ESP_ERROR_CHECK(init_pickup_poll_timer());
    ESP_ERROR_CHECK(init_tap_poll_timer());
    ESP_ERROR_CHECK(init_air_mouse_poll_timer());
    // BMI270 初始化在 I2C 总线就绪后；探测失败时优雅降级，不影响主流程。
    (void)bmi270_init();
    // 根据初始握持方向设置屏幕方向，避免启动后方向与实际相反。
    float initial_x_g = 0.0f;
    if (bmi270_present() && bmi270_read_acc_g(&initial_x_g, NULL, NULL) == ESP_OK) {
        s_display_orientation = (initial_x_g < 0.0f)
            ? DISPLAY_ORIENTATION_UPSIDE_DOWN
            : DISPLAY_ORIENTATION_NORMAL;
        ui_status_set_orientation(s_display_orientation == DISPLAY_ORIENTATION_UPSIDE_DOWN);
    }
    // IMU X 轴加速度常驻上屏：定时器在 ui_status 与 IMU 就绪后启动，常驻运行。
    ESP_ERROR_CHECK(init_imu_poll_timer());
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_imu_poll_timer, IMU_POLL_INTERVAL_US));
    note_activity();
    // MiniEncoderC 编码器：探测失败优雅降级（absent），不影响主流程。
    (void)mini_encoder_c_init();
    // 在线标志同步给 BLE 层，连接后随 device_info 经 encoder_status 帧上报主机
    //（桌面端据此显隐编码器设置）。
    voice_ble_set_encoder_present(mini_encoder_c_present());
    ESP_ERROR_CHECK(init_encoder_poll_timer());
    // 小米语音键延迟停录定时器（一次性，尾包宽限到期入队收尾事件）
    {
        const esp_timer_create_args_t timer_args = {
            .callback = xiaomi_stop_delay_timer_cb,
            .name = "xiaomi_stop_delay",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_xiaomi_stop_delay_timer));
    }
    ESP_ERROR_CHECK(init_buttons());
    // 仅在线时启动 10ms 轮询；必须在 init_buttons 之后（事件队列已创建）。
    if (mini_encoder_c_present()) {
        ESP_ERROR_CHECK(esp_timer_start_periodic(s_encoder_poll_timer,
                                                 ENCODER_POLL_INTERVAL_US));
    }

    // 网关模式：启动小米 central 链路（HOGP 服务已在 voice_ble 注册窗口注入）；
    // 先载入按键路由表（普通模式无小米链路，路由表加载无副作用）
    load_gateway_key_routes();
    gateway_apply_mode();

    // voice_ble_init 已提前到 ui_status_init 之前执行（见上方注释），此处仅处理其结果。
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BLE init failed: %s", esp_err_to_name(err));
        ui_status_set_error("BLE init failed");
    } else {
        ui_status_set_device_name(voice_ble_device_name());
    }

    // 从 NVS 恢复拿起检测阈值与敲击手势设置；voice_ble_init 已初始化 NVS flash。
    app_settings_load_pickup_threshold();
    app_settings_load_usb_auto_off();
    app_settings_load_tap();
    app_settings_load_encoder();
    set_tap_polling_enabled(g_app_settings.tap_enabled);
    // 主动读一次供电状态：s_battery_charging/s_usb_powered 的缓存初值是 false，
    // 只靠 60s 周期采样/PMIC IRQ 更新会让「插线开机」先按电池策略 dim/off，
    // 几十秒后供电变化事件才恢复常亮（先暗后亮的假性失联窗口）。
    update_battery_status();

    esp_err_t audio_err = audio_pipeline_init();
    if (audio_err != ESP_OK) {
        ESP_LOGE(TAG, "audio init failed: %s", esp_err_to_name(audio_err));
        ui_status_set_error("Audio init failed");
    }

    if (err == ESP_OK) {
        ui_status_set_pairing(voice_ble_device_name());
    }
    if (net_err == ESP_OK && voice_ble_is_connected()) {
        // 极少数情况下 BLE 在本轮初始化期间已连上：补恢复/补推状态。
        voice_net_resume_if_configured();
        voice_net_publish_status();
    }
    ESP_LOGI(TAG, "Voice Stick booted (internal heap free=%u largest=%u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    app_ota_schedule_rollback_signoff();

    update_battery_status();
    ESP_ERROR_CHECK(init_battery_refresh_timer());
    ESP_ERROR_CHECK(init_pmic_irq());

    ESP_LOGI(TAG, "configuring PMIC");
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        // 默认 PERF 档：锁 240MHz、关 light sleep。锁频是为 USB-Serial-JTAG 调试——
        // CPU 降到 40MHz (XTAL) 时 PLL 可能被关，USB 48MHz 失效（COM 口 PermissionError 13）；
        // 且 USB 控制台下 light sleep 会让 USB 挂起。
        // 电池供电 S2 息屏时由 enter_s2_pm_save 切 SAVE 档（40MHz DFS + light sleep；
        // CONFIG_PM_SLP_DISABLE_GPIO=n 保证 light sleep 期间按键 GPIO 唤醒可用），
        // 见 Doc/Plan/s2-cpu-dvfs-light-sleep.md。
        // S0/S1 省电靠：背光分级 + L3B 开关 + BLE modem sleep；S3 deep sleep 才是深度省电。
        .min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = false,
    };
    esp_pm_configure(&pm_config);
}
