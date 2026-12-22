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
#include "esp_ota_ops.h"  // OTA rollback 签到：esp_ota_mark_app_valid_cancel_rollback

static const char *TAG = "voice_stick";

#define BATTERY_REFRESH_FALLBACK_MS (10 * 1000)
#define DISPLAY_DIM_TIMEOUT_MS (10 * 1000)
#define DISPLAY_OFF_TIMEOUT_MS (20 * 1000)      // T_off：S1 Resting → S2 ScreenOff
#define POWEROFF_TIMEOUT_MS (5 * 60 * 1000)    // T_pwr：S2 ScreenOff → S3 PowerOff（连接态）
#define DISC_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)  // T_disc：BLE 断连 → S3 PowerOff
#define USB_POWEROFF_TIMEOUT_MS (10 * 60 * 1000)   // T_usb：usb_auto_off 开启时的供电态关机时长
// A6：rollback 签到延后窗口——新固件稳定运行这么久后才 mark_app_valid。
#define ROLLBACK_SIGNOFF_DELAY_MS (15 * 1000)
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
#define ORIENTATION_THRESHOLD_G      0.5f
#define ORIENTATION_CONFIRM_COUNT    2

static bool s_recording;
static bool s_ota_updating;
static bool s_display_dimmed;   // S1 Resting：背光降到 8
static bool s_screen_off;       // S2 ScreenOff：背光 0 + L3B 关，BLE 保连
static bool s_recording_pm_locked;
static bool s_ota_pm_locked;
static bool s_battery_charging;
static bool s_usb_powered;
static int s_battery_level = 0;
static bool s_show_imu_debug = false;
// A12：默认 false——对齐 protocol.md「tap_enabled ... Default false」与桌面端
// InteractionSettings::tap_to_arrow 默认值；开箱（NVS 空 + 桌面未连接前）不注入
// Down 键。桌面连接后按设备逐台下发其有效值（连接变更与配置变更两处）。
static bool s_tap_enabled = false;
// 供电态（USB）自动关机开关：默认关闭（保持 USB 充电常亮行为）。开启后外部供电时
// 关机准入放行，空闲 T_usb=10min 关机。NVS 持久化，由电池监测窗口的勾选开关控制。
static bool s_usb_auto_off = false;
// 按键事件后的敲击检测抑制截止时间戳（us）。在此之前 tap_poll_timer_cb 直接 return。
// 仅在 handle_primary_down/up（app_event 任务）与 tap_poll_timer_cb（timer 任务）读写，
// 均为任务上下文非 ISR，单 64 位读写在 ESP32-S3 上可接受，无需锁。
static int64_t s_tap_suppress_until_us = 0;
static esp_pm_lock_handle_t s_cpu_freq_lock;
// 录音/OTA 期间禁止 light sleep：SAVE 档（S2 息屏）下 light sleep 若切入会扰动
// I2S/Opus 时序；两对 acquire/release 在现有 CPU_FREQ 锁之外对称追加（方案 §4.4）。
static esp_pm_lock_handle_t s_no_light_sleep_lock;
static esp_timer_handle_t s_display_dim_timer;
static esp_timer_handle_t s_display_off_timer;   // S1→S2
static esp_timer_handle_t s_poweroff_timer;      // S2→S3（原 deep_sleep_timer 改造）
static esp_timer_handle_t s_disc_poweroff_timer; // BLE 断连→S3
static esp_timer_handle_t s_battery_refresh_timer;
static esp_timer_handle_t s_host_response_timer;
// A19：PMIC IRQ ISR 队列满时置位，由周期电池刷新（清源后）补臂中断线。
static volatile bool s_pmic_irq_dropped;
static esp_timer_handle_t s_pickup_poll_timer;
static esp_timer_handle_t s_imu_poll_timer;
static esp_timer_handle_t s_tap_poll_timer;
static esp_timer_handle_t s_air_mouse_poll_timer;
static esp_timer_handle_t s_encoder_poll_timer;
// A9b：5 轮询位 + 专用传感任务（Doc/Plan/sensor-poll-task-2026-10-08.md）。
// timer 回调只守卫+踢任务；I2C 全部迁 sensor_poll_task（最坏 30-100ms 超时只卡本任务，
// 不再连坐共享 esp_timer 任务的双击窗/看门狗/息屏）。
#define SENSOR_POLL_PICKUP_BIT (1u << 0)
#define SENSOR_POLL_TAP_BIT (1u << 1)
#define SENSOR_POLL_ENCODER_BIT (1u << 2)
#define SENSOR_POLL_AIR_MOUSE_BIT (1u << 3)
#define SENSOR_POLL_IMU_BIT (1u << 4)
#define SENSOR_POLL_POWER_LOG_BIT (1u << 5)
static TaskHandle_t s_sensor_task_handle;
static volatile uint32_t s_sensor_poll_pending;
static portMUX_TYPE s_sensor_poll_mux = portMUX_INITIALIZER_UNLOCKED;
// A9b 二期（power_log 模式切换 I2C 2 笔 @power_log.c:94/104）：refresh 侧纯状态推导，
// 记条目改入本环由 sensor_poll_task 执行（电量/充电读不再卡 display 定时器与 app_event 任务）；
// S3 关机条目仍由 enter_power_off 直呼同步（组件内唯一同步 flush 点，勿走本环）。
static power_mode_t s_power_note_ring[4];
static uint8_t s_power_note_head;
static uint8_t s_power_note_tail;static bool s_encoder_button_pressed;
// 小米语音键按住态缓存（NimBLE 任务写/app_event 与 timer 读，可接受竞态，
// 与 s_encoder_button_pressed 同模式）：ATVV 会话 STREAMING 期间为 true。
static bool s_xiaomi_voice_pressed;
// 小米源延迟停录挂起：ATVV STOP 后 150ms 尾包宽限期内不立即 stop_recording，
// 宽限过后再走 drain→button_up 收尾（对齐物理键「drain 完才发 button_up」次序）。
static bool s_xiaomi_stop_pending;
// 延迟量 = 尾包宽限 150ms + 余量 20ms（audio_task 40ms 帧粒度）。
#define XIAOMI_STOP_DELAY_MS 170
static esp_timer_handle_t s_xiaomi_stop_delay_timer;
// MiniEncoderC 每格（detent）产生 2 个正交计数（真机验证）：跨轮询窗口累计计数，
// 每满 2 个同向计数上报 1 步；方向反转时丢弃反向余数。取值为 [-1,1] 的余数。
static int32_t s_encoder_count_rem;
static bool s_air_mouse_enabled = false;
static uint32_t s_session_id = 1;
static QueueHandle_t s_app_event_queue;
static button_handle_t s_front_button;
static button_handle_t s_side_button;
static int64_t s_primary_down_us;
static int64_t s_secondary_down_us;
static uint32_t s_primary_session_id;
static bool s_double_click_pending;          // 等待第二次按下（双击窗口内）
static bool s_double_click_second_press;     // 第二次按下进行中，忽略其释放
static bool s_hold_threshold_pending;        // 按住阈值计时中（300ms 后确认为长按）
static bool s_recording_retry_pending;       // ble_ready 未就绪，按住等待录音启动重试中
static int64_t s_recording_retry_deadline_us;  // 录音启动重试放弃时刻
static esp_timer_handle_t s_double_click_timer;
static uint32_t s_pending_button_up_duration_ms; // 暂存第一次短按的时长（窗口超时后补发 button_up）
static int64_t s_click_to_talk_first_click_us;  // click_to_talk 模式首次点击时刻（用于双击检测）
static bool s_click_to_talk_pending_start;      // click_to_talk 首击后等双击窗口确认启动
// 侧键双击检测：与主键独立。单击延迟到双击窗口超时后确认为 button_click；窗口内第二击发
// button_double_click。用于桌面端把侧键单击/双击映射到不同语义（进体感 vs 恢复上次输入）。
static bool s_side_click_pending;                // 侧键等待第二击（双击窗口内）
static uint32_t s_side_pending_duration_ms;      // 暂存第一次侧键短按时长（窗口超时后补发 button_click）
static bool s_side_switch_preview;               // 侧键切换器（网关模式）：预览窗开启中
static uint32_t s_side_switch_preview_ms;        // 预览窗起始时刻（esp_log_timestamp）
static esp_timer_handle_t s_side_double_click_timer;

// power_log 模式钩子状态：叠加优先级 录音/OTA > 广播 > 屏幕态（S0/S1/S2）。
// s_power_screen_mode 单独跟踪屏幕态，录音/广播/OTA 结束后据此恢复上报模式；
// s_power_reported_mode 记录已上报模式用于去重，避免 note_activity 等高频路径
// 对同一模式重复落日志。POWER_MODE_COUNT 表示尚未上报，首次刷新必产生一条记录。
static power_mode_t s_power_screen_mode = POWER_MODE_S0_ACTIVE;
static power_mode_t s_power_reported_mode = POWER_MODE_COUNT;

typedef enum {
    DISPLAY_ORIENTATION_NORMAL = 0,
    DISPLAY_ORIENTATION_UPSIDE_DOWN = 1,
} display_orientation_t;

static display_orientation_t s_display_orientation = DISPLAY_ORIENTATION_NORMAL;
static int s_orientation_confirm_count = 0;

typedef enum {
    APP_INPUT_SOURCE_PHYSICAL,
    APP_INPUT_SOURCE_REMOTE,
    // MiniEncoderC 编码器按钮：交互语义与 PHYSICAL 完全相同（双击、hold 阈值、
    // click_to_talk、体感映射），仅日志里用 source 值区分来源；owner 仲裁独立
    // （PRIMARY_OWNER_ENCODER），避免与物理键互相截断录音。
    APP_INPUT_SOURCE_ENCODER,
    // 小米遥控器语音键（网关模式 ATVV 会话沿）：手势语义同 PHYSICAL（走同一
    // 交互状态机），但音频源是 ATVV PCM 馈送而非 ES8311（start_recording 按
    // 本来源路由 start_ext）；owner 独立，与本地 mic 会话互斥。
    APP_INPUT_SOURCE_XIAOMI,
} app_input_source_t;

static void apply_app_ui_state(const char *state, const char *text);

typedef enum {
    PRIMARY_OWNER_NONE,
    PRIMARY_OWNER_PHYSICAL,
    PRIMARY_OWNER_REMOTE,
    // 编码器按钮：手势语义同 PHYSICAL（见 is_local_primary_source），
    // 但 owner 仲裁独立，避免两个本地源互相截断对方的录音。
    PRIMARY_OWNER_ENCODER,
    // 小米语音键：同上，owner 独立（本地 mic 录音中按语音键被拒，反之亦然）。
    PRIMARY_OWNER_XIAOMI,
} primary_owner_t;

static primary_owner_t s_primary_owner = PRIMARY_OWNER_NONE;

// 最近一次主键按下（任意来源）的输入源：button_up/click/double_click 发送时据此
// 补 source 标签（编码器事件带 "encoder"，其它来源省略）。
// timer（double_click_timer_cb）/app_event 双任务访问，与 s_primary_owner 同模式可接受。
static app_input_source_t s_primary_press_source = APP_INPUT_SOURCE_PHYSICAL;

// 编码器录音灯颜色（0xRRGGBB，0=off）：桌面端经 control_rx 下发颜色名，NVS 持久化。
static uint32_t s_encoder_led_rgb = 0xFF0000u;  // 默认红

// 编码器录音门控：false 时编码器按下只发按键事件不启动录音（桌面端单击=自定义按键）。
static bool s_encoder_recording_gate = true;

typedef enum {
    APP_UI_STATE_READY,
    APP_UI_STATE_RECORDING,
    APP_UI_STATE_THINKING,
    APP_UI_STATE_PENDING_CONFIRMATION,
    APP_UI_STATE_ERROR,
    APP_UI_STATE_AIR_MOUSE,
} app_ui_state_t;

static app_ui_state_t s_app_ui_state = APP_UI_STATE_READY;

typedef enum {
    INTERACTION_MODE_HOLD_TO_TALK,
    INTERACTION_MODE_HOLD_TO_TALK_INSTANT,  // wechat 模式：按下即录音，跳过 300ms hold 阈值
    INTERACTION_MODE_CLICK_TO_TALK,
} interaction_mode_t;

static interaction_mode_t s_interaction_mode = INTERACTION_MODE_HOLD_TO_TALK;

static const char *app_ui_state_name(app_ui_state_t state)
{
    switch (state) {
    case APP_UI_STATE_READY:
        return "ready";
    case APP_UI_STATE_RECORDING:
        return "recording";
    case APP_UI_STATE_THINKING:
        return "thinking";
    case APP_UI_STATE_PENDING_CONFIRMATION:
        return "pending_confirmation";
    case APP_UI_STATE_ERROR:
        return "error";
    case APP_UI_STATE_AIR_MOUSE:
        return "air_mouse";
    }
    return "unknown";
}

typedef enum {
    APP_EVENT_FRONT_DOWN,
    APP_EVENT_FRONT_UP,
    APP_EVENT_SIDE_DOWN,
    APP_EVENT_SIDE_UP,
    APP_EVENT_UI_STATE,
    APP_EVENT_BLE_CONNECTED,
    APP_EVENT_BLE_DISCONNECTED,
    APP_EVENT_POWER_IRQ,
    APP_EVENT_BATTERY_REFRESH,
    APP_EVENT_BATTERY_STATUS_REQUEST,
    APP_EVENT_OTA_BEGIN,
    APP_EVENT_OTA_PROGRESS,
    APP_EVENT_OTA_DONE,
    APP_EVENT_OTA_END,
    APP_EVENT_HOST_RESPONSE_TIMEOUT,
    // A9：double_click_timer_cb 的重活移交（原在 esp_timer 共享任务内联启动录音
    // 并发 BLE 帧）——处理器以标志复核方式领取执行。
    APP_EVENT_CLICK_TO_TALK_CONFIRM,
    APP_EVENT_RECORDING_RETRY_TICK,
    APP_EVENT_HOLD_THRESHOLD_CONFIRM,
    APP_EVENT_DOUBLE_CLICK_TIMEOUT,
    APP_EVENT_PICKUP,
    APP_EVENT_TAP,
    APP_EVENT_ENCODER_ROTATE,
    APP_EVENT_ENTER_POWER_OFF,
    // 小米语音键尾包宽限到期：执行延迟停录收尾（stop_recording + button_up）。
    APP_EVENT_XIAOMI_STOP_DUE,
    // gateway_keymap 回执延迟发送（2026-10-12 栈压穿修复，见生产者处注释）。
    APP_EVENT_GW_KEYMAP_REPORT,
    // 主页图标 end/reset 的应用落地（CRC 校验后的 SPIFFS 写 + LVGL 换图）——
    // host 任务栈仅 4096B，重活移交 app 任务（同 GW_KEYMAP_REPORT 教训）。
    APP_EVENT_HOME_ICON_APPLY,
} app_event_type_t;

typedef struct {
    app_event_type_t type;
    app_input_source_t source;
    uint32_t request_id;
    uint32_t written;
    uint32_t size;
    // 编码器旋转事件 payload：direction 0=cw / 1=ccw（原始物理方向）；
    // steps 为该轮询窗口内同向累计格数（>=1）。仅 APP_EVENT_ENCODER_ROTATE 使用。
    uint8_t encoder_direction;
    uint8_t encoder_steps;
    char state[32];
    char text[96];
} app_event_t;

static void update_battery_status(void);
static void send_current_battery_status(void);
static void queue_app_event(app_event_type_t type);
static void queue_app_event_with_ota(app_event_type_t type, uint32_t written, uint32_t size);
static void queue_ui_state_event(const char *state, const char *text);
static void apply_interaction_mode(interaction_mode_t mode);
static void queue_primary_down_event(app_input_source_t source, uint32_t request_id);
static void queue_primary_up_event(app_input_source_t source, uint32_t request_id);
static void queue_encoder_rotate_event(int32_t delta);
static void handle_primary_down(app_input_source_t source, uint32_t request_id);
static void handle_primary_up(app_input_source_t source, uint32_t request_id);
static void finish_primary_release(app_input_source_t source);
static uint32_t elapsed_button_ms(int64_t down_us);
static void schedule_idle_slow_interval(void);
static void cancel_idle_slow_interval(void);
static void save_gateway_key_routes(void);
static void load_gateway_key_routes(void);
static void send_gateway_keymap_report(void);
// gateway_keymap 回执待发标志：nimble host 任务（ATT 写回调）置位，app_event_task
// 消费。volatile：跨核（双核）单标志单向流，丢标仅致一次回执延迟，连接/热更会
// 重推全表自愈。
static volatile bool s_gw_keymap_report_pending;
// 主页图标 end/reset 落地待办：host 任务置位，app 任务消费（同上单向单标志）。
// end 携带的 crc32 先存后用（host 侧 cmd 栈随回调返回失效）。
static volatile bool s_home_icon_end_pending;
static volatile bool s_home_icon_reset_pending;
static uint32_t s_home_icon_end_crc;
static void load_pickup_threshold_from_nvs(void);
static void save_pickup_threshold_to_nvs(int32_t threshold);
static void load_usb_auto_off_from_nvs(void);
static void save_usb_auto_off_to_nvs(bool enabled);
static void load_tap_settings_from_nvs(void);
static void save_tap_settings_to_nvs(bool enabled, int32_t sensitivity);
static void load_encoder_settings_from_nvs(void);
static void save_encoder_settings_to_nvs(void);
static void set_tap_polling_enabled(bool enabled);
static void set_air_mouse_enabled(bool enabled);
static void sensor_poll_task(void *arg);
// A9b 二期：消费 power_log 记条目环（组件内去重兜底，逐条直呼同步原函数）。
static void sensor_poll_power_log(void)
{
    for (;;) {
        power_mode_t mode;
        bool have = false;
        portENTER_CRITICAL(&s_sensor_poll_mux);
        if (s_power_note_tail != s_power_note_head) {
            mode = s_power_note_ring[s_power_note_tail];
            s_power_note_tail = (uint8_t)((s_power_note_tail + 1) % 4);
            have = true;
        }
        portEXIT_CRITICAL(&s_sensor_poll_mux);
        if (!have) {
            break;
        }
        power_log_note_mode(mode);
    }
}

static void sensor_poll_kick(uint32_t bit);
static void sensor_poll_pickup(void);
static void sensor_poll_tap(void);
static void sensor_poll_encoder(void);
static void sensor_poll_air_mouse(void);
static void sensor_poll_power_log(void);
static void sensor_poll_imu(void);
static bool is_external_powered(void)
{
    return s_battery_charging || s_usb_powered;
}

// 供电态屏幕常亮：外部供电（充电/USB）且用户未开启 usb_auto_off 时跳过 dim/off
// 空闲降级。网关模式下灭屏/深睡会让小米遥控器链路「像失联」（深睡只能按主键
// 唤醒）；插电即常驻是桌面网关的预期形态，拔电回到电池空闲策略。
static bool display_keep_awake(void)
{
    return is_external_powered() && !s_usb_auto_off;
}

// 由当前状态推导上报模式并去重记录。各转移点只更新 s_power_screen_mode 或
// 直接调用本函数；模式未变化时不产生日志条目。
static void power_log_refresh_mode(void)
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
// USB 供电默认禁止；s_usb_auto_off 开启时放行（空闲 T_usb 后关机）。
// 阶段 2 走 deep sleep 路径 B，阶段 3 升级为 M5PM1 真关机（路径 A）。
static bool poweroff_allowed_now(void)
{
    if (s_recording || s_ota_updating || voice_ble_ota_is_active() ||
        voice_net_ota_is_active()) {
        return false;
    }
    if (is_external_powered()) {
        return s_usb_auto_off;
    }
    return true;
}

// 主键当前是否处于按住态：正面物理键（GPIO 低电平）或编码器按钮任一按下即视为按住。
// app 任务上下文（如关机前按住检查）用此活读判定；编码器 absent 时退化为纯 GPIO 判定。
// 小米语音键无本地 GPIO：以 ATVV 会话 STREAMING 态代替（MIC_OPEN 后未 STOP）。
// esp_timer 上下文（双击/hold 阈值定时器）改用 primary_button_held_from_timer()。
static bool primary_button_held(void)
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
static bool primary_button_held_from_timer(void)
{
    return gpio_get_level(STICK_S3_PIN_BUTTON_FRONT) == 0 || s_encoder_button_pressed ||
           s_xiaomi_voice_pressed;
}

static esp_err_t init_power_management(void)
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

static esp_err_t acquire_recording_pm_locks(void)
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

static void release_recording_pm_locks(void)
{
    if (!s_recording_pm_locked) {
        return;
    }

    (void)esp_pm_lock_release(s_no_light_sleep_lock);
    (void)esp_pm_lock_release(s_cpu_freq_lock);
    s_recording_pm_locked = false;
}

static esp_err_t acquire_ota_pm_locks(void)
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

static void release_ota_pm_locks(void)
{
    if (!s_ota_pm_locked) {
        return;
    }

    (void)esp_pm_lock_release(s_no_light_sleep_lock);
    (void)esp_pm_lock_release(s_cpu_freq_lock);
    s_ota_pm_locked = false;
}

// ===== S2 息屏省电：两档 PM 配置运行期切换（方案 Doc/Plan/s2-cpu-dvfs-light-sleep.md）=====
// PERF（默认）：min=max=240MHz、关 light sleep——S0/S1、USB 供电任意态、录音/OTA 期间。
// SAVE：min=40MHz(XTAL)、max=240MHz、开 light sleep——仅 S2 息屏且电池供电。
// 锁 240MHz 只为 USB-Serial-JTAG 调试，电池态本无 COM 口可挂，SAVE 档代价为零；
// esp_pm_configure 支持运行期重复调用，切换点全在既有状态机转移点。
static bool s_pm_save_active;

static void apply_pm_config_perf(void)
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

static void apply_pm_config_save(void)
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
static void enter_s2_pm_save(void)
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
static void exit_s2_pm_save(void)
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

static void restart_display_dim_timer(void)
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
static void restart_display_off_timer(void)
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
static void restart_poweroff_timer(void)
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

// 前向声明：拿起轮询定时器在 note_activity 之后定义，但 note_activity 需调用其启停接口。
static void set_pickup_polling_enabled(bool enabled);
// 前向声明：断连关机定时器在事件循环之后定义，但 BLE 连接/断连 case 需调用其启停接口。
static void start_disc_poweroff_timer(void);
static void cancel_disc_poweroff_timer(void);

// 活动复位钩子：按键/拿起/BLE事件/UI变化时调用，回到 S0 Active 态并重启全部空闲计时器。
static void note_activity(void)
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

static void stop_host_response_timer(void)
{
    if (s_host_response_timer) {
        (void)esp_timer_stop(s_host_response_timer);
    }
}

// A17：原 timer 只创建/只停止、全仓从不 start（死代码）——主机不回 ui_state 时
// 设备永远停在 recording/thinking。进入非 ready 态即武装，超时由
// host_response_timer_cb → APP_EVENT_HOST_RESPONSE_TIMEOUT 收尾。
static void start_host_response_timer(void)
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
static void enter_power_off(void)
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

static bool app_ui_allows_recording_start(void)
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

static void start_fast_interval_reassert_timer(void)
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

static void stop_fast_interval_reassert_timer(void)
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

static void schedule_idle_slow_interval(void)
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

static void cancel_idle_slow_interval(void)
{
    if (s_idle_slow_timer) {
        (void)esp_timer_stop(s_idle_slow_timer);
    }
}

static uint32_t start_recording(void)
{
    const bool ble_ready = voice_ble_is_ready();
    const bool ota_active = voice_ble_ota_is_active() || voice_net_ota_is_active();
    const bool icon_active = voice_ble_home_icon_is_active();
    const bool ui_allows_start = app_ui_allows_recording_start();
    if (s_recording || s_ota_updating || ota_active || icon_active || !ble_ready ||
        !ui_allows_start) {
        ESP_LOGW(TAG,
                 "start recording denied: recording=%d ota=%d ble_ota=%d icon=%d "
                 "ble_ready=%d ui_state=%d",
                 s_recording, s_ota_updating, ota_active, icon_active, ble_ready,
                 s_app_ui_state);
        return 0;
    }

    const uint32_t session_id = s_session_id++;
    // 提前请求 fast conn interval：conn update 是异步过程，需等 central 同意，
    // 耗时可达数百毫秒。若等到 audio_pipeline_start 内部才请求，录音前半段
    // 仍跑在 slow interval，链路吞吐不足导致 mbuf 堆积丢帧、ASR 流开头缺口、
    // 识别到输入卡顿。这里在提示音与 audio 初始化期间并行启动 conn update，
    // 等真正产帧时 interval 多半已切到 7.5ms。
    voice_ble_request_fast_interval();
    esp_err_t err = acquire_recording_pm_locks();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "acquire recording pm locks failed: %s", esp_err_to_name(err));
        ui_status_set_error("Power lock failed");
        return 0;
    }

    // 源路由：小米语音键走外部 PCM 馈送（ATVV 解码后的 16kHz PCM），其余
    // （物理/编码器/远程热键）走 ES8311 采集。s_primary_press_source 由本次
    // 按下沿设置，timer 确认路径（hold 阈值/重试）读取同一变量。
    if (s_primary_press_source == APP_INPUT_SOURCE_XIAOMI) {
        err = audio_pipeline_start_ext(session_id);
    } else {
        err = audio_pipeline_start(session_id);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio start failed: %s", esp_err_to_name(err));
        release_recording_pm_locks();
        char message[64];
        snprintf(message, sizeof(message), "Audio %s: %s",
                 audio_pipeline_last_error_step(), esp_err_to_name(err));
        ui_status_set_error(message);
        return 0;
    }

    s_recording = true;
    // 录音开始即关 Wi-Fi 射频（省电 + 规避 2.4GHz 干扰 BLE 音频）；OTA 进行中则保留。
    voice_net_on_recording_started();
    // 录音为最高优先级叠加态；停止时由 refresh 按 s_power_screen_mode 恢复屏幕态。
    power_log_refresh_mode();
    // 录音期间编码器 LED 亮灯（颜色 NVS 可配，0=off 不亮）；LED 写失败静默忽略。
    if (mini_encoder_c_present() && s_encoder_led_rgb != 0) {
        (void)mini_encoder_c_set_led((s_encoder_led_rgb >> 16) & 0xFF,
                                     (s_encoder_led_rgb >> 8) & 0xFF,
                                     s_encoder_led_rgb & 0xFF);
    }
    s_app_ui_state = APP_UI_STATE_RECORDING;
    restart_display_dim_timer();
    restart_poweroff_timer();
    ui_status_set_recording(session_id);
    start_fast_interval_reassert_timer();
    return session_id;
}

static uint32_t stop_recording(void)
{
    if (!s_recording) {
        return 0;
    }

    const uint32_t session_id = audio_pipeline_session_id();
    // 诊断锚点（移植自 2.4.10 fb09bec）：每次停录必打点，串口时间线
    // 可直接对齐「松开→drain→audio_end→button_up」各段耗时与调用来源。
    ESP_LOGI(TAG, "stop_recording session=%" PRIu32 " down_age_ms=%" PRIu32,
             session_id, elapsed_button_ms(s_primary_down_us));
    s_recording = false;
    stop_fast_interval_reassert_timer();
    audio_pipeline_stop();
    // 录音会话真正结束点：恢复到录音前的屏幕态/广播态（由 refresh 推导）。
    power_log_refresh_mode();
    // audio_pipeline_stop 同步等 drain 完成才返回，此处即录音会话真正结束点，灭灯。
    if (mini_encoder_c_present()) {
        (void)mini_encoder_c_set_led(0, 0, 0);
    }
    release_recording_pm_locks();
    restart_display_dim_timer();
    restart_poweroff_timer();
    return session_id;
}

static void queue_app_event(app_event_type_t type)
{
    queue_app_event_with_ota(type, 0, 0);
}

// 关键事件不允许静默丢弃：队列满时旧实现直接丢，曾让录音/OTA/断连状态机卡死
//（XIAOMI_STOP_DUE 丢失 = 永久录音；OTA_END 丢失 = 永久拒绝录音/关机）。
// A7：关键事件入队失败的重试槽与累计计数——槽=单件暂存（关键事件并发极低），
// app_event_task 每消费一件即回灌；计数=丢弃事件分类累计（上报通道另见 A7b）。
static app_event_t s_critical_retry_pending;
static volatile bool s_critical_retry_valid;
static portMUX_TYPE s_crit_retry_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_app_event_dropped_total;
static volatile uint32_t s_app_event_critical_dropped;

static bool app_event_is_critical(app_event_type_t type)
{
    switch (type) {
    case APP_EVENT_BLE_DISCONNECTED:
    case APP_EVENT_OTA_BEGIN:
    case APP_EVENT_OTA_DONE:
    case APP_EVENT_OTA_END:
    case APP_EVENT_XIAOMI_STOP_DUE:
    case APP_EVENT_ENTER_POWER_OFF:
    // A9：双击定时器派发的录音启动链——丢失即手势卡死（按住不录音/单击无回执），
    // 与 XIAOMI_STOP_DUE 同级关键。
    case APP_EVENT_CLICK_TO_TALK_CONFIRM:
    case APP_EVENT_RECORDING_RETRY_TICK:
    case APP_EVENT_HOLD_THRESHOLD_CONFIRM:
    case APP_EVENT_DOUBLE_CLICK_TIMEOUT:
    // 按键沿事件与录音开停直接成对（2026-10-11 实证：编码器旋转风暴挤满事件队列时
    // FRONT_UP 走非关键路径被静默丢弃，录音无人停——桌面端 33s 幽灵会话/收不到
    // button_up 的根因）。丢失即状态机失步，与 XIAOMI_STOP_DUE 同级关键。
    case APP_EVENT_FRONT_DOWN:
    case APP_EVENT_FRONT_UP:
    case APP_EVENT_SIDE_DOWN:
    case APP_EVENT_SIDE_UP:
        return true;
    default:
        return false;
    }
}

static void queue_app_event_with_ota(app_event_type_t type, uint32_t written, uint32_t size)
{
    if (s_app_event_queue) {
        app_event_t event = {
            .type = type,
            .source = APP_INPUT_SOURCE_PHYSICAL,
            .request_id = 0,
            .written = written,
            .size = size,
        };
        // 关键事件最多等 20ms 让消费者腾出槽位（任务上下文，最坏一次短阻塞），
        // 仍失败则一定留下告警日志，不再无声吞掉。
        const TickType_t wait = app_event_is_critical(type) ? pdMS_TO_TICKS(20) : 0;
        if (xQueueSend(s_app_event_queue, &event, wait) != pdTRUE) {
            // A7：关键事件不再一丢了之——20ms 后仍满则存单槽待 app_event_task 回灌；
            // 槽占用与丢弃分类累计入告警日志（计数保留在静态量，待 A7b 上报通道）。
            if (app_event_is_critical(type)) {
                bool stashed = false;
                portENTER_CRITICAL(&s_crit_retry_mux);
                if (!s_critical_retry_valid) {
                    s_critical_retry_pending = event;
                    s_critical_retry_valid = true;
                    stashed = true;
                }
                s_app_event_critical_dropped++;
                uint32_t critical_dropped = s_app_event_critical_dropped;
                portEXIT_CRITICAL(&s_crit_retry_mux);
                ESP_LOGW(TAG, "app event queue full: critical type=%d %s (critical_dropped=%u)",
                         (int)type, stashed ? "stashed for retry" : "STASH ALSO FULL",
                         (unsigned)critical_dropped);
            } else {
                portENTER_CRITICAL(&s_crit_retry_mux);
                s_app_event_dropped_total++;
                uint32_t dropped = s_app_event_dropped_total;
                portEXIT_CRITICAL(&s_crit_retry_mux);
                ESP_LOGW(TAG, "app event queue full: dropped type=%d (dropped_total=%u)",
                         (int)type, (unsigned)dropped);
            }
        }
    }
}

// A19：返回是否成功入队——调用方（PMIC IRQ ISR）据此补臂中断线；原 void 返回把
// xQueueSendFromISR 的失败静默丢掉，是「中断线永久失效」的根因之一。
static bool queue_app_event_from_isr(app_event_type_t type, BaseType_t *high_task_woken)
{
    if (s_app_event_queue) {
        app_event_t event = {
            .type = type,
            .source = APP_INPUT_SOURCE_PHYSICAL,
            .request_id = 0,
            .written = 0,
            .size = 0,
        };
        return xQueueSendFromISR(s_app_event_queue, &event, high_task_woken) == pdTRUE;
    }
    return pdTRUE;  // 队列尚未创建（启动早期）：不计「丢弃」，避免补臂告警刷屏
}

static void queue_primary_down_event(app_input_source_t source, uint32_t request_id)
{
    if (s_app_event_queue) {
        app_event_t event = {
            .type = APP_EVENT_FRONT_DOWN,
            .source = source,
            .request_id = request_id,
        };
        (void)xQueueSend(s_app_event_queue, &event, 0);
    }
}

static void queue_primary_up_event(app_input_source_t source, uint32_t request_id)
{
    if (s_app_event_queue) {
        app_event_t event = {
            .type = APP_EVENT_FRONT_UP,
            .source = source,
            .request_id = request_id,
        };
        (void)xQueueSend(s_app_event_queue, &event, 0);
    }
}

// 旋转步数入队：入参已按 2 计数=1 格折算为格数（见 encoder_poll_timer_cb）。
// 方向在窗口内反转的极端情况按净值方向处理（真机罕见，可接受）。
// steps 截断到 uint8_t 上限 255。
static void queue_encoder_rotate_event(int32_t delta)
{
    if (s_app_event_queue && delta != 0) {
        app_event_t event = {
            .type = APP_EVENT_ENCODER_ROTATE,
            .source = APP_INPUT_SOURCE_ENCODER,
            .encoder_direction = (delta > 0) ? 0 : 1,
            .encoder_steps = (delta > 0)
                ? (delta > 255 ? 255 : (uint8_t)delta)
                : (delta < -255 ? 255 : (uint8_t)(-delta)),
        };
        // 低频异常路径观测：队列满时告警（正常路径保持静默，见 case 处说明）。
        if (xQueueSend(s_app_event_queue, &event, 0) != pdTRUE) {
            ESP_LOGW(TAG, "encoder rotate event dropped, queue full");
        }
    }
}

static void queue_ui_state_event(const char *state, const char *text)
{
    if (!s_app_event_queue) {
        ESP_LOGW(TAG, "drop ui_state state=%s text_len=%u: app queue unavailable",
                 state ? state : "nil",
                 (unsigned)(text ? strlen(text) : 0));
        return;
    }

    app_event_t event = {
        .type = APP_EVENT_UI_STATE,
    };
    if (state) {
        strlcpy(event.state, state, sizeof(event.state));
    }
    if (text) {
        strlcpy(event.text, text, sizeof(event.text));
    }
    ESP_LOGI(TAG, "queue ui_state state=%s text_len=%u current=%s recording=%d",
             event.state[0] ? event.state : "nil",
             (unsigned)strlen(event.text),
             app_ui_state_name(s_app_ui_state),
             s_recording);
    if (xQueueSend(s_app_event_queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "drop ui_state state=%s: app queue full",
                 event.state[0] ? event.state : "nil");
    }
}

static void front_button_down_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_primary_down_event(APP_INPUT_SOURCE_PHYSICAL, 0);
}

static void front_button_up_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_primary_up_event(APP_INPUT_SOURCE_PHYSICAL, 0);
}

static void side_button_down_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_app_event(APP_EVENT_SIDE_DOWN);
}

static void side_button_up_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    queue_app_event(APP_EVENT_SIDE_UP);
}

static void ble_connection_cb(bool connected)
{
    queue_app_event(connected ? APP_EVENT_BLE_CONNECTED : APP_EVENT_BLE_DISCONNECTED);
}

// 颜色名 → 0xRRGGBB 预设表。未知名返回 false（调用方忽略并保持当前值）。
static bool encoder_led_rgb_from_name(const char *name, uint32_t *rgb_out)
{
    struct { const char *name; uint32_t rgb; } presets[] = {
        {"red", 0xFF0000u}, {"green", 0x00FF00u}, {"blue", 0x0000FFu},
        {"yellow", 0xFFFF00u}, {"purple", 0xFF00FFu}, {"cyan", 0x00FFFFu},
        {"white", 0xFFFFFFu}, {"off", 0x000000u},
    };
    for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); ++i) {
        if (strcmp(name, presets[i].name) == 0) {
            *rgb_out = presets[i].rgb;
            return true;
        }
    }
    return false;
}

// P1 切换器入口（定义在下方，控制命令回调需要前向声明）。
void gateway_select_target(int target_index, bool clear);
void gateway_select_self(void);
// 侧键切换器（网关模式）入口：定义在 gateway_switcher_timer_cb 之前，侧键释放处需要前向声明。
static void side_switch_show_current(void);
static void side_switch_cycle(void);

// 解析/执行分层（0.1 固件端契约 reader，2026-10-08）：control_rx JSON 的结构化解析
// 在 voice_ble/control_cmd.c（纯逻辑、宿主编译可测、消费 tests/contract 黄金样本）；
// 本函数只做副作用执行——每个 case 的分支体与原 if-else 链逐条等价（含告警文案）。
static void execute_control_cmd(const control_cmd_t *cmd)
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
        s_usb_auto_off = cmd->enabled;
        save_usb_auto_off_to_nvs(s_usb_auto_off);
        // 开关切换即时改变供电态屏幕常亮与关机准入，按新状态刷新空闲计时器
        //（LEDC 亮度与 esp_timer 启停均可跨任务调用，BLE 回调上下文安全）。
        note_activity();
        restart_poweroff_timer();
        (void)voice_ble_send_power_mgmt_status(s_usb_auto_off);
        ESP_LOGI(TAG, "usb_auto_off %s", s_usb_auto_off ? "enabled" : "disabled");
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
        (void)voice_ble_send_power_mgmt_status(s_usb_auto_off);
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
        save_pickup_threshold_to_nvs(threshold);
        ESP_LOGI(TAG, "imu_wake_sensitivity threshold=%" PRId32, threshold);
        break;
    }
    case CONTROL_CMD_TAP_ENABLED:
        s_tap_enabled = cmd->enabled;
        bmi270_set_tap_enabled(s_tap_enabled);
        set_tap_polling_enabled(s_tap_enabled);
        save_tap_settings_to_nvs(s_tap_enabled, (int32_t)-1);
        ESP_LOGI(TAG, "tap_enabled %s", s_tap_enabled ? "true" : "false");
        break;
    case CONTROL_CMD_ENCODER_LED_COLOR: {
        uint32_t rgb = 0;
        if (cmd->has_str1 && encoder_led_rgb_from_name(cmd->str1, &rgb)) {
            s_encoder_led_rgb = rgb;
            save_encoder_settings_to_nvs();
            ESP_LOGI(TAG, "encoder_led_color %s -> 0x%06" PRIX32,
                     cmd->str1, s_encoder_led_rgb);
        } else {
            ESP_LOGW(TAG, "unknown encoder_led_color ignored: %s",
                     cmd->has_str1 ? cmd->str1 : "<missing>");
        }
        break;
    }
    case CONTROL_CMD_ENCODER_RECORDING_GATE:
        s_encoder_recording_gate = cmd->enabled;
        save_encoder_settings_to_nvs();
        ESP_LOGI(TAG, "encoder_recording_gate %s",
                 s_encoder_recording_gate ? "enabled" : "disabled");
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
        save_tap_settings_to_nvs(s_tap_enabled, sensitivity);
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

static void ble_control_cb(const char *json)
{
    control_cmd_t cmd;
    if (!control_cmd_parse(json, &cmd)) {
        ESP_LOGW(TAG, "ignore invalid control json");
        return;
    }
    execute_control_cmd(&cmd);
}

// ---- 运行时主页图标（Windows 托盘「更换设备图标」）----
// voice_ble 校验 CRC 后在 app 任务内回调（APP_EVENT_HOME_ICON_APPLY 路径），
// SPIFFS 写 + LVGL 换图/恢复都封装在 ui_status（组件内聚，main 只接线）。
static esp_err_t home_icon_apply_cb(const uint8_t *data, uint32_t size)
{
    return ui_status_home_icon_apply(data, size);
}

static esp_err_t home_icon_reset_cb(void)
{
    return ui_status_home_icon_reset();
}

static uint32_t elapsed_button_ms(int64_t down_us)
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

// 编码器按钮与正面物理键在交互语义上完全等价：双击检测、hold 阈值、click_to_talk、
// 体感鼠标映射对两者一视同仁（见 app_input_source_t 注释）；owner 仲裁按来源独立
// （见 primary_owner_from_source），避免两个本地源互相截断录音。
// 小米语音键同样纳入本地源：双击检测归位固件（网关方案 §5.3）。
static bool is_local_primary_source(app_input_source_t source)
{
    return source == APP_INPUT_SOURCE_PHYSICAL || source == APP_INPUT_SOURCE_ENCODER ||
           source == APP_INPUT_SOURCE_XIAOMI;
}

// 输入源 → owner 映射：各来源各自独立仲裁，本地源（物理/编码器/小米）手势语义
// 相同但 owner 不同，互相按住时不截断对方录音（与本地 vs 远程同一互斥行为）。
static primary_owner_t primary_owner_from_source(app_input_source_t source)
{
    return source == APP_INPUT_SOURCE_PHYSICAL ? PRIMARY_OWNER_PHYSICAL :
           source == APP_INPUT_SOURCE_ENCODER  ? PRIMARY_OWNER_ENCODER :
           source == APP_INPUT_SOURCE_XIAOMI   ? PRIMARY_OWNER_XIAOMI :
                                                 PRIMARY_OWNER_REMOTE;
}

// 主键事件的 source 标签：编码器返回 "encoder"，小米语音键返回 "xiaomi"，
// 其它来源返回 NULL（省略字段）。
static const char *primary_button_source_tag(void)
{
    return s_primary_press_source == APP_INPUT_SOURCE_ENCODER ? "encoder" :
           s_primary_press_source == APP_INPUT_SOURCE_XIAOMI  ? "xiaomi" : NULL;
}

// 侧键双击窗口超时：确认为单次点击，补发 button_click secondary（原单击语义）。
static void side_double_click_timer_cb(void *arg)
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
static void handle_side_up(void)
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

static esp_err_t init_side_double_click_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = side_double_click_timer_cb,
        .name = "side_double_click",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_side_double_click_timer);
}

static void handle_primary_down(app_input_source_t source, uint32_t request_id)
{
    (void)request_id;
    ESP_LOGI(TAG, "button front down source=%d", source);
    const app_input_source_t prev_press_source = s_primary_press_source;
    s_primary_press_source = source;
    note_activity();
    // 按键按下抑制敲击检测，避免手指动作被 IMU 误判为双击（见 TAP_SUPPRESS_AFTER_BUTTON_MS）。
    __atomic_store_n(&s_tap_suppress_until_us,
                     esp_timer_get_time() + (TAP_SUPPRESS_AFTER_BUTTON_MS * 1000LL),
                     __ATOMIC_RELAXED);

    // 体感鼠标态：主键不启动本地录音（否则设备录音、屏幕卡 Recording，而桌面端在体感态
    // 会无视 button_down 不起 ASR，两端状态分裂）。仅记录按下时刻，松开时上报 button_click
    // 供桌面端映射为鼠标左键。
    if (s_air_mouse_enabled && is_local_primary_source(source)) {
        s_primary_down_us = esp_timer_get_time();
        s_primary_owner = primary_owner_from_source(source);
        return;
    }

    // 远程按键（热键）不走双击检测，直接走原有逻辑。
    if (is_local_primary_source(source)) {
        // 双击窗口内第二次按下：确认双击，发送 button_double_click。
        if (s_double_click_pending) {
            ESP_LOGI(TAG, "button front down as double-click second press");
            s_double_click_pending = false;
            (void)esp_timer_stop(s_double_click_timer);
            (void)voice_ble_send_button_double_click("primary", primary_button_source_tag());
            // 标记第二次按下，忽略其后续释放事件。
            s_double_click_second_press = true;
            s_primary_down_us = esp_timer_get_time();
            return;
        }

        // click_to_talk 模式已录音时：检测是否为双击的第二击。
        if (s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK && s_recording &&
            s_click_to_talk_first_click_us > 0) {
            int64_t elapsed_us = esp_timer_get_time() - s_click_to_talk_first_click_us;
            if (elapsed_us < DOUBLE_CLICK_WINDOW_MS * 1000LL) {
                ESP_LOGI(TAG, "button front down as double-click in click_to_talk mode");
                (void)stop_recording();
                (void)voice_ble_send_button_double_click("primary", primary_button_source_tag());
                s_click_to_talk_first_click_us = 0;
                s_primary_down_us = 0;
                s_primary_session_id = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                apply_app_ui_state("ready", "");
                return;
            }
            s_click_to_talk_first_click_us = 0;
        }
    }

    // 编码器录音门控关闭：按下只走按键事件链路（双击检测已在上方完成；
    // 松开时由 handle_primary_up 的门控分支进双击窗口补发 button_click），
    // 不启动任何音频会话。物理主键不受影响。
    // !s_recording 条件：门控运行中从开切关时若录音已在进行，放行正常停录路径。
    if (source == APP_INPUT_SOURCE_ENCODER && !s_encoder_recording_gate && !s_recording) {
        // 物理键/远程源活跃期间（owner 非 NONE）不记录按下时刻，避免覆盖其
        // s_primary_down_us；本次编码器点击被丢弃（up 分支同样会忽略，不成对不产事件）。
        if (s_primary_owner == PRIMARY_OWNER_NONE) {
            s_primary_down_us = esp_timer_get_time();
        } else {
            // 混源按下被丢弃时恢复来源标签（同下方仲裁拒绝分支），避免物理键
            // hold 阈值到期后发出的 button_down 被误标 "encoder"。
            s_primary_press_source = prev_press_source;
        }
        return;  // 无论是否记录都不走录音路径
    }

    if (s_interaction_mode == INTERACTION_MODE_HOLD_TO_TALK && s_recording) {
        const primary_owner_t owner_from_source = primary_owner_from_source(source);
        if (s_primary_owner != PRIMARY_OWNER_NONE && s_primary_owner != owner_from_source) {
            // 被拒按下不覆盖进行中按压的来源标签。
            s_primary_press_source = prev_press_source;
            ESP_LOGI(TAG, "ignore primary down from source=%d, owner is %d", source, s_primary_owner);
            return;
        }
    }

    if (s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK && s_recording) {
        const uint32_t primary_duration_ms = elapsed_button_ms(s_primary_down_us);
        s_primary_session_id = stop_recording();
        esp_err_t primary_up_err = voice_ble_send_button_click("primary", primary_duration_ms,
                                                               s_primary_session_id,
                                                               primary_button_source_tag());
        if (s_primary_session_id != 0 && primary_up_err != ESP_OK) {
            apply_app_ui_state("ready", "");
        }
        s_primary_down_us = 0;
        s_primary_session_id = 0;
        s_primary_owner = PRIMARY_OWNER_NONE;
    } else {
        s_primary_down_us = esp_timer_get_time();
        if (s_app_ui_state == APP_UI_STATE_PENDING_CONFIRMATION) {
            ESP_LOGI(TAG, "button front down as pending confirmation control");
            s_primary_session_id = 0;
            (void)voice_ble_send_button_click("primary", 0, 0, primary_button_source_tag());
            return;
        }

        // hold_to_talk_instant（wechat 模式）：按下即启动录音 + 发送 button_down，跳过 300ms
        // hold 阈值，最小化按下到桌面端弹框的延迟。button_up 短按仍进双击窗口（双击发 Enter
        // 保留），与 hold_to_talk 一致（见 handle_primary_up 的短按双击判定）。
        if (s_interaction_mode == INTERACTION_MODE_HOLD_TO_TALK_INSTANT &&
            is_local_primary_source(source)) {
            // 提前请求 fast conn interval：conn update 异步耗时可达数百毫秒，按下即请求，
            // 让 button_down notify 在 fast interval(7.5ms) 下发出，避免 slow interval 传输延迟。
            voice_ble_request_fast_interval();
            s_primary_owner = primary_owner_from_source(source);
            s_primary_session_id = start_recording();
            if (s_primary_session_id == 0) {
                s_primary_down_us = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                return;
            }
            esp_err_t primary_down_err = voice_ble_send_button_down("primary", s_primary_session_id, primary_button_source_tag());
            if (primary_down_err != ESP_OK) {
                (void)stop_recording();
                s_primary_session_id = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                apply_app_ui_state("ready", "");
            }
            return;
        }

        // hold_to_talk：启动 300ms 按住阈值定时器，超时后确认为长按 → 启动录音 + 发送
        // button_down。若在阈值内释放 → 进入双击检测窗口（不产生任何桌面端浮窗）。
        // 提前请求 fast conn interval：conn update 异步耗时可达数百毫秒，在阈值等待期间
        // 并行启动，到 button_down 发出时多半已切到 7.5ms，避免 slow interval 传输延迟。
        if (s_interaction_mode == INTERACTION_MODE_HOLD_TO_TALK &&
            is_local_primary_source(source)) {
            voice_ble_request_fast_interval();
            s_hold_threshold_pending = true;
            s_primary_owner = primary_owner_from_source(source);
            s_primary_down_us = esp_timer_get_time();
            (void)esp_timer_start_once(s_double_click_timer,
                                       DOUBLE_CLICK_MAX_PRESS_MS * 1000ULL);
            return;
        }

        // click_to_talk 物理首击延迟双击窗口确认启动（双击回车语义 c）：
        // 窗口内第二次 click 发 button_double_click（不启动录音，桌面端 wechat_active=false
        // 走 else 直接 SendEnter 干净回车）；超时确认启动 start_recording + button_click(start)。
        // 代价：单击启动延迟 CLICK_TO_TALK_START_DELAY_MS。远程热键不走双击，立即启动。
        if (s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK &&
            is_local_primary_source(source)) {
            if (s_click_to_talk_pending_start) {
                s_click_to_talk_pending_start = false;
                (void)esp_timer_stop(s_double_click_timer);
                ESP_LOGI(TAG, "click_to_talk double-click (send button_double_click, no recording)");
                (void)voice_ble_send_button_double_click("primary", primary_button_source_tag());
                s_primary_down_us = 0;
                s_primary_session_id = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                s_click_to_talk_first_click_us = 0;
                return;
            }
            s_click_to_talk_pending_start = true;
            s_click_to_talk_first_click_us = esp_timer_get_time();
            s_primary_owner = primary_owner_from_source(source);
            s_primary_down_us = esp_timer_get_time();
            (void)esp_timer_start_once(s_double_click_timer,
                                       CLICK_TO_TALK_START_DELAY_MS * 1000ULL);
            ESP_LOGI(TAG, "click_to_talk first click, pending start (window %dms)",
                     CLICK_TO_TALK_START_DELAY_MS);
            return;
        }

        s_primary_session_id = start_recording();
        if (s_primary_session_id == 0) {
            s_primary_down_us = 0;
            return;
        }
        // click_to_talk 模式记录首次点击时刻，用于后续双击检测。
        if (s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK &&
            is_local_primary_source(source)) {
            s_click_to_talk_first_click_us = esp_timer_get_time();
        }
        s_primary_owner = primary_owner_from_source(source);
        esp_err_t primary_down_err = s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK
            ? voice_ble_send_button_click("primary", 0, s_primary_session_id, primary_button_source_tag())
            : voice_ble_send_button_down("primary", s_primary_session_id, primary_button_source_tag());
        if (s_primary_session_id != 0 && primary_down_err != ESP_OK) {
            (void)stop_recording();
            s_primary_session_id = 0;
            s_primary_owner = PRIMARY_OWNER_NONE;
            apply_app_ui_state("ready", "");
        }
    }
}

static void handle_primary_up(app_input_source_t source, uint32_t request_id)
{
    (void)request_id;
    ESP_LOGI(TAG, "button front up source=%d", source);
    note_activity();
    // 按键松开同样抑制，覆盖松开瞬间手指余震。
    __atomic_store_n(&s_tap_suppress_until_us,
                     esp_timer_get_time() + (TAP_SUPPRESS_AFTER_BUTTON_MS * 1000LL),
                     __ATOMIC_RELAXED);

    // 体感鼠标态：主键松开上报 button_click，桌面端映射为鼠标左键单击。不涉及录音。
    if (s_air_mouse_enabled && is_local_primary_source(source)) {
        const uint32_t duration_ms = elapsed_button_ms(s_primary_down_us);
        (void)voice_ble_send_button_click("primary", duration_ms, 0, primary_button_source_tag());
        s_primary_down_us = 0;
        s_primary_owner = PRIMARY_OWNER_NONE;
        return;
    }

    // 双击第二击的释放：忽略，不触发任何事件。
    if (s_double_click_second_press) {
        ESP_LOGI(TAG, "button front up ignored (second press of double-click)");
        s_double_click_second_press = false;
        s_primary_down_us = 0;
        // A16：双击确认后 owner 必须清零——down#2 已停止双击窗定时器，原先那条
        // 定时器里的 owner 清理永远不会跑，owner 残留会让后续异源按键被仲裁拒绝
        //（编码器"自定义键"失效的根因）。session 同清（双击确认路径不存在录音会话）。
        s_primary_session_id = 0;
        s_primary_owner = PRIMARY_OWNER_NONE;
        return;
    }

    // 门控关闭时的编码器释放：统一按短按处理进双击窗口（窗口超时补发 button_click，
    // 窗口内再按发 button_double_click），不产生 button_up，不涉及录音。
    if (source == APP_INPUT_SOURCE_ENCODER && !s_encoder_recording_gate && !s_recording) {
        // 无配对按下（s_primary_down_us==0），或物理键/远程源活跃期间（owner 非 NONE，
        // 对应 down 分支未记录的丢弃点击），忽略；避免污染共享双击窗口/定时器状态。
        if (s_primary_down_us == 0 || s_primary_owner != PRIMARY_OWNER_NONE) {
            return;
        }
        const uint32_t duration_ms = elapsed_button_ms(s_primary_down_us);
        ESP_LOGI(TAG, "encoder button up (recording gate off), double-click window (%" PRIu32 " ms)",
                 duration_ms);
        s_double_click_pending = true;
        s_pending_button_up_duration_ms = duration_ms;
        (void)esp_timer_start_once(s_double_click_timer,
                                   DOUBLE_CLICK_WINDOW_MS * 1000ULL);
        return;
    }

    if (s_interaction_mode == INTERACTION_MODE_CLICK_TO_TALK) {
        // A16：远程热键按下即启动（远程不走双击窗，见 down 侧注释），**松手必须停录**
        // ——原实现无条件 return，远程 up 被忽略，录音无人停（直到下一次 down 才被
        // 1418 分支关掉）。本地源保持点按切换语义（停录在下一次 down）不变。
        // owner 门：只停本源启动的，防混源误停（等价 UP 侧既有仲裁）。
        if (source == APP_INPUT_SOURCE_REMOTE && s_recording &&
            s_primary_owner == PRIMARY_OWNER_REMOTE) {
            const uint32_t primary_duration_ms = elapsed_button_ms(s_primary_down_us);
            s_primary_session_id = stop_recording();
            esp_err_t primary_up_err =
                voice_ble_send_button_click("primary", primary_duration_ms,
                                            s_primary_session_id,
                                            primary_button_source_tag());
            if (s_primary_session_id != 0 && primary_up_err != ESP_OK) {
                apply_app_ui_state("ready", "");
            }
            s_primary_down_us = 0;
            s_primary_session_id = 0;
            s_primary_owner = PRIMARY_OWNER_NONE;
            ESP_LOGI(TAG, "click_to_talk remote up stopped recording (%" PRIu32 " ms)",
                     primary_duration_ms);
            return;
        }
        return;
    }

    // hold_to_talk：按住阈值计时中释放 → 短按，进入双击检测窗口。
    // 此时录音尚未启动，无 button_down 发送过，桌面端无感知。
    if (s_hold_threshold_pending) {
        s_hold_threshold_pending = false;
        (void)esp_timer_stop(s_double_click_timer);
        const uint32_t duration_ms = elapsed_button_ms(s_primary_down_us);
        ESP_LOGI(TAG, "button front up during hold threshold, entering double-click window (%" PRIu32 " ms)", duration_ms);
        s_double_click_pending = true;
        s_pending_button_up_duration_ms = duration_ms;
        (void)esp_timer_start_once(s_double_click_timer,
                                   DOUBLE_CLICK_WINDOW_MS * 1000ULL);
        return;
    }

    // 录音启动重试期间松开：从未发过 button_down、录音也未启动，干净退出，
    // 不走正常 button_up 路径（否则会发无对应 button_down 的 button_up）。
    if (s_recording_retry_pending) {
        s_recording_retry_pending = false;
        (void)esp_timer_stop(s_double_click_timer);
        ESP_LOGI(TAG, "button front up during recording start retry, aborting");
        s_primary_down_us = 0;
        s_primary_session_id = 0;
        s_primary_owner = PRIMARY_OWNER_NONE;
        return;
    }

    const primary_owner_t owner_from_source = primary_owner_from_source(source);
    if (s_primary_owner != PRIMARY_OWNER_NONE && s_primary_owner != owner_from_source) {
        ESP_LOGI(TAG, "ignore primary up from source=%d, owner is %d", source, s_primary_owner);
        return;
    }

    if (!s_recording && s_primary_session_id == 0 && s_primary_down_us == 0) {
        return;
    }

    // 小米源：ATVV STOP 后有 150ms 尾包宽限（Audio/Control 双特征异步），立即停录
    // 会丢尾音——延迟停录让 audio_task 在宽限期内实时发出尾包，到期再走
    // drain→button_up 收尾（对齐物理键「drain 完才发 button_up」次序）。
    if (source == APP_INPUT_SOURCE_XIAOMI && s_recording && !s_xiaomi_stop_pending) {
        s_xiaomi_stop_pending = true;
        (void)esp_timer_start_once(s_xiaomi_stop_delay_timer,
                                   XIAOMI_STOP_DELAY_MS * 1000ULL);
        ESP_LOGI(TAG, "xiaomi voice up, delaying stop by %dms for audio tail",
                 XIAOMI_STOP_DELAY_MS);
        return;
    }

    finish_primary_release(source);
}

// 主键松开收尾（handle_primary_up 与小米延迟停录共用）：停录 → 双击窗或 button_up。
static void finish_primary_release(app_input_source_t source)
{
    const uint32_t primary_duration_ms = elapsed_button_ms(s_primary_down_us);
    if (s_recording) {
        s_primary_session_id = stop_recording();
    }

    // 双击检测：短按（< 300ms）可能为双击的第一击，暂缓发送 button_up。
    // 若 500ms 内无第二次按下则补发（桌面端因 < 0.5s 自动丢弃录音）。
    if (is_local_primary_source(source) &&
        primary_duration_ms > 0 &&
        primary_duration_ms < DOUBLE_CLICK_MAX_PRESS_MS) {
        ESP_LOGI(TAG, "button front up short press, entering double-click window");
        s_double_click_pending = true;
        s_pending_button_up_duration_ms = primary_duration_ms;
        (void)esp_timer_start_once(s_double_click_timer,
                                   DOUBLE_CLICK_WINDOW_MS * 1000ULL);
        return;
    }

    esp_err_t primary_up_err = voice_ble_send_button_up("primary", primary_duration_ms,
                                                        s_primary_session_id,
                                                        primary_button_source_tag());
    if (s_primary_session_id != 0 && primary_up_err != ESP_OK) {
        apply_app_ui_state("ready", "");
    }
    s_primary_down_us = 0;
    s_primary_session_id = 0;
    s_primary_owner = PRIMARY_OWNER_NONE;
}

static void apply_app_ui_state(const char *state, const char *text)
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

static void apply_interaction_mode(interaction_mode_t mode)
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

static void ble_ota_cb(voice_ble_ota_event_t event, uint32_t written, uint32_t size)
{
    switch (event) {
    case VOICE_BLE_OTA_EVENT_BEGIN:
        queue_app_event_with_ota(APP_EVENT_OTA_BEGIN, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_PROGRESS:
        queue_app_event_with_ota(APP_EVENT_OTA_PROGRESS, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_DONE:
        queue_app_event_with_ota(APP_EVENT_OTA_DONE, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_ERROR:
    case VOICE_BLE_OTA_EVENT_ABORT:
        queue_app_event(APP_EVENT_OTA_END);
        break;
    }
}

// Wi-Fi OTA（voice_net）复用同一套 OTA UI/电源锁 app_event，桌面端看到的屏显一致。
static void wifi_ota_cb(voice_net_ota_event_t event, uint32_t written, uint32_t size)
{
    switch (event) {
    case VOICE_NET_OTA_EVENT_BEGIN:
        queue_app_event_with_ota(APP_EVENT_OTA_BEGIN, written, size);
        break;
    case VOICE_NET_OTA_EVENT_PROGRESS:
        queue_app_event_with_ota(APP_EVENT_OTA_PROGRESS, written, size);
        break;
    case VOICE_NET_OTA_EVENT_DONE:
        queue_app_event_with_ota(APP_EVENT_OTA_DONE, written, size);
        break;
    case VOICE_NET_OTA_EVENT_FAILED:
        queue_app_event(APP_EVENT_OTA_END);
        break;
    }
}

// Park gate：录音 / BLE OTA / 主页图标传输期间拒绝启动 Wi-Fi OTA。
// 注意不能把 voice_net_ota_is_active() 放进来——它在 wifi_ota 被接受后就为 true，
// 自查会把本轮 OTA 自己挡掉。
static bool wifi_ota_park_query(void)
{
    return !s_recording && !s_ota_updating && !voice_ble_ota_is_active() &&
           !voice_ble_home_icon_is_active();
}

// state_tx 订阅成功且初始突发发完后由 voice_ble 回调：让 voice_net 补推 wifi_status
// （连接那一刻 state_sub 还没置位，BleConnected 事件里发会因未订阅而丢）。
static void on_ble_state_subscribed(void)
{
    voice_net_publish_status();
}

static void app_event_task(void *arg)
{
    (void)arg;
    app_event_t event;
    while (true) {
        if (xQueueReceive(s_app_event_queue, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        // A7：回灌重试槽——刚取走一件，槽位在手即回灌；临界区内拷+清单一并完成
        // （防生产者在拷贝与清位之间覆盖）；发送失败（间隙被填满）原样回存。
        app_event_t retry_event;
        bool have_retry = false;
        portENTER_CRITICAL(&s_crit_retry_mux);
        if (s_critical_retry_valid) {
            retry_event = s_critical_retry_pending;
            s_critical_retry_valid = false;
            have_retry = true;
        }
        portEXIT_CRITICAL(&s_crit_retry_mux);
        if (have_retry && xQueueSend(s_app_event_queue, &retry_event, 0) != pdTRUE) {
            portENTER_CRITICAL(&s_crit_retry_mux);
            if (!s_critical_retry_valid) {
                s_critical_retry_pending = retry_event;
                s_critical_retry_valid = true;
            } else {
                s_app_event_critical_dropped++;
            }
            portEXIT_CRITICAL(&s_crit_retry_mux);
        }

        switch (event.type) {
        case APP_EVENT_FRONT_DOWN:
            handle_primary_down(event.source, event.request_id);
            break;
        case APP_EVENT_FRONT_UP:
            handle_primary_up(event.source, event.request_id);
            break;
        case APP_EVENT_SIDE_DOWN:
            ESP_LOGI(TAG, "button side down");
            note_activity();
            s_secondary_down_us = esp_timer_get_time();
            break;
        case APP_EVENT_SIDE_UP:
            ESP_LOGI(TAG, "button side up");
            note_activity();
            handle_side_up();
            break;
        case APP_EVENT_UI_STATE:
            apply_app_ui_state(event.state, event.text);
            break;
        case APP_EVENT_BLE_CONNECTED:
            s_app_ui_state = APP_UI_STATE_READY;
            ui_status_set_idle();
            cancel_disc_poweroff_timer();
            note_activity();
            send_current_battery_status();
            // 连接即上报供电态关机开关状态（与 battery_status 同批，供监测窗口初始化勾选框）。
            (void)voice_ble_send_power_mgmt_status(s_usb_auto_off);
            // Wi-Fi：有持久化凭据时恢复连接（射频按需启动，空闲自动关）；状态快照在
            // state_tx 订阅后的 on_ble_state_subscribed 里补推。
            voice_net_resume_if_configured();
            break;
        case APP_EVENT_BLE_DISCONNECTED: {
            // Wi-Fi OTA 不依赖 BLE 会话：断链时若它正在进行，必须保留 OTA UI/电源锁
            // （s_ota_updating / OTA PM locks），下载继续，成功或失败由 wifi_ota_cb 收尾。
            const bool wifi_ota_active = voice_net_ota_is_active();
            s_recording = false;
            s_ota_updating = wifi_ota_active;
            s_app_ui_state = APP_UI_STATE_READY;
            s_primary_owner = PRIMARY_OWNER_NONE;
            s_primary_down_us = 0;
            s_primary_session_id = 0;
            s_double_click_pending = false;
            s_double_click_second_press = false;
            s_hold_threshold_pending = false;
            s_recording_retry_pending = false;
            s_click_to_talk_first_click_us = 0;
            s_click_to_talk_pending_start = false;
            (void)esp_timer_stop(s_double_click_timer);
            stop_host_response_timer();
            audio_pipeline_stop();
            // 断连直接停 pipeline（不走 stop_recording），同样灭编码器 LED。
            if (mini_encoder_c_present()) {
                (void)mini_encoder_c_set_led(0, 0, 0);
            }
            release_recording_pm_locks();
            if (!wifi_ota_active) {
                release_ota_pm_locks();
                ui_status_set_pairing(voice_ble_device_name());
                // 断连后改用 T_disc 倒计时关机（替代连接态 T_pwr）；重连则取消。
                (void)esp_timer_stop(s_poweroff_timer);
                restart_display_dim_timer();
                start_disc_poweroff_timer();
            }
            // 断连进入广播态（录音已停；Wi-Fi OTA 进行中时保留 OTA 屏显与计时器）。
            power_log_refresh_mode();
            break;
        }
        case APP_EVENT_POWER_IRQ:
            // A19：**先清源再 enable**——原顺序 enable 在前，此时 PMIC 源未清、
            // 线仍为低电平（GPIO_INTR_LOW_LEVEL），ISR 立即重入（disable→队列→
            // enable→…），期间任一次队列满即永久失效。
            update_battery_status();
            gpio_intr_enable(STICK_S3_PIN_PMIC_IRQ);
            // 供电态双向兜底（§4.5）：SAVE 中插入 USB → 回 PERF（USB 态调试行为与现状一致）；
            // S2 息屏下拔出 USB → 补进 SAVE。进 SAVE 的录音/OTA 守卫在 enter_s2_pm_save 内。
            if (s_pm_save_active && is_external_powered()) {
                apply_pm_config_perf();
            } else if (!s_pm_save_active && s_screen_off && !is_external_powered()) {
                enter_s2_pm_save();
            }
            break;
        case APP_EVENT_BATTERY_REFRESH:
            update_battery_status();  // 同时清 PMIC IRQ 源
            if (s_pmic_irq_dropped) {
                // A19：ISR 队列满导致的丢失补臂（清源已在其上方完成，此刻 enable 安全）。
                s_pmic_irq_dropped = false;
                ESP_LOGW(TAG, "PMIC IRQ event dropped earlier (queue full); re-arming line");
                gpio_intr_enable(STICK_S3_PIN_PMIC_IRQ);
            }
            break;
        case APP_EVENT_BATTERY_STATUS_REQUEST:
            update_battery_status();
            send_current_battery_status();
            break;
        case APP_EVENT_ENTER_POWER_OFF:
            enter_power_off();
            break;
        case APP_EVENT_OTA_BEGIN:
            s_ota_updating = true;
            // OTA 为最高优先级叠加态；OTA_END 路径经 note_activity 恢复屏幕态。
            power_log_refresh_mode();
            if (s_recording) {
                const uint32_t session_id = stop_recording();
                voice_ble_send_button_up("primary", elapsed_button_ms(s_primary_down_us),
                                         session_id, primary_button_source_tag());
            }
            esp_err_t ota_pm_err = acquire_ota_pm_locks();
            if (ota_pm_err != ESP_OK) {
                ESP_LOGW(TAG, "acquire OTA pm lock failed: %s", esp_err_to_name(ota_pm_err));
            }
            note_activity();
            ui_status_set_ota_progress(event.written, event.size);
            break;
        case APP_EVENT_OTA_PROGRESS:
            s_ota_updating = true;
            ui_status_set_ota_progress(event.written, event.size);
            break;
        case APP_EVENT_OTA_DONE:
            ui_status_set_ota_rebooting();
            break;
        case APP_EVENT_OTA_END:
            s_ota_updating = false;
            release_ota_pm_locks();
            s_app_ui_state = APP_UI_STATE_READY;
            stop_host_response_timer();
            if (voice_ble_is_connected()) {
                ui_status_set_idle();
            } else {
                // Wi-Fi OTA 失败可能发生在 BLE 已断开之后：回广播配对屏而不是假装
                // 已连接；补上断连关机计时器（断连分支因 OTA 进行中跳过了它）。
                ui_status_set_pairing(voice_ble_device_name());
                start_disc_poweroff_timer();
            }
            note_activity();
            break;
        // A9：double_click_timer_cb 派发的重活在 app_event_task 上下文执行
        //（原回调内联 start_recording 的 I2S/ES8311/Opus 初始化与 BLE 帧发送，
        // 挤占 esp_timer 共享任务致手势窗口/空闲计时/OTA 看门狗抖动）。
        // 每案首行**复核标志**：派发与执行之间状态可能被新按键周期消费
        //（双击定时器与按键事件共用同一状态机），复核失败即安全空操作。
        case APP_EVENT_CLICK_TO_TALK_CONFIRM: {
            if (!s_click_to_talk_pending_start) break;
            s_click_to_talk_pending_start = false;
            ESP_LOGI(TAG, "click_to_talk pending start timeout, confirming recording");
            s_primary_session_id = start_recording();
            if (s_primary_session_id != 0) {
                esp_err_t err = voice_ble_send_button_click("primary", 0, s_primary_session_id, primary_button_source_tag());
                if (err != ESP_OK) {
                    (void)stop_recording();
                    s_primary_session_id = 0;
                    s_primary_owner = PRIMARY_OWNER_NONE;
                    apply_app_ui_state("ready", "");
                }
            } else {
                s_primary_down_us = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
            }
            break;
        }
        case APP_EVENT_RECORDING_RETRY_TICK: {
            if (!s_recording_retry_pending) break;
            // 录音启动重试：hold threshold 到点时 ble_ready 未就绪被拒，按住期间续重试。
            s_recording_retry_pending = false;
            // 用户已松开 → 干净放弃（未发过 button_down，无需补 button_up）。
            if (!primary_button_held_from_timer()) {
                ESP_LOGI(TAG, "recording start retry aborted: button released");
                s_primary_down_us = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                break;
            }
            if (esp_timer_get_time() >= s_recording_retry_deadline_us) {
                ESP_LOGW(TAG, "recording start retry timed out (ble not ready in window)");
                s_primary_down_us = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
                break;
            }
            if (!voice_ble_is_ready()) {
                // 仍未就绪，继续重试。
                s_recording_retry_pending = true;
                (void)esp_timer_start_once(s_double_click_timer,
                                           RECORDING_RETRY_INTERVAL_MS * 1000ULL);
                break;
            }
            // ble_ready 已就绪，启动录音（复用现有成功路径）。
            ESP_LOGI(TAG, "recording start retry: ble ready, starting");
            s_primary_session_id = start_recording();
            if (s_primary_session_id != 0) {
                esp_err_t err = voice_ble_send_button_down("primary", s_primary_session_id, primary_button_source_tag());
                if (err != ESP_OK) {
                    (void)stop_recording();
                    s_primary_session_id = 0;
                    s_primary_owner = PRIMARY_OWNER_NONE;
                    apply_app_ui_state("ready", "");
                }
            } else {
                // ble_ready=1 仍失败 → 不可恢复原因，放弃。
                s_primary_down_us = 0;
                s_primary_owner = PRIMARY_OWNER_NONE;
            }
            break;
        }
        case APP_EVENT_HOLD_THRESHOLD_CONFIRM: {
            if (!s_hold_threshold_pending) break;
            // 按住阈值达成：按钮仍按下则确认为长按，启动录音。
            s_hold_threshold_pending = false;
            if (primary_button_held_from_timer()) {
                ESP_LOGI(TAG, "hold threshold reached, starting recording");
                s_primary_session_id = start_recording();
                if (s_primary_session_id != 0) {
                    esp_err_t err = voice_ble_send_button_down("primary", s_primary_session_id, primary_button_source_tag());
                    if (err != ESP_OK) {
                        (void)stop_recording();
                        s_primary_session_id = 0;
                        s_primary_owner = PRIMARY_OWNER_NONE;
                        apply_app_ui_state("ready", "");
                    }
                } else if (!voice_ble_is_ready()) {
                    // ble_ready=0 可恢复：按住等待重试，覆盖 Windows 订阅完成的过渡期。
                    ESP_LOGI(TAG, "ble not ready, deferring recording start (retrying)");
                    s_recording_retry_pending = true;
                    s_recording_retry_deadline_us =
                        esp_timer_get_time() + RECORDING_RETRY_WINDOW_MS * 1000LL;
                    (void)esp_timer_start_once(s_double_click_timer,
                                               RECORDING_RETRY_INTERVAL_MS * 1000ULL);
                    // 保留 s_primary_owner / s_primary_down_us 不变。
                } else {
                    // 不可恢复原因，放弃。
                    s_primary_down_us = 0;
                }
            }
            break;
        }
        case APP_EVENT_DOUBLE_CLICK_TIMEOUT: {
            if (!s_double_click_pending) break;
            // 双击窗口超时：单次短击。
            s_double_click_pending = false;
            ESP_LOGI(TAG, "double-click window expired, sending button_click");
            voice_ble_send_button_click("primary", s_pending_button_up_duration_ms, 0,
                                        primary_button_source_tag());
            s_primary_down_us = 0;
            s_primary_session_id = 0;
            s_primary_owner = PRIMARY_OWNER_NONE;
            break;
        }
        case APP_EVENT_HOST_RESPONSE_TIMEOUT:
            if (!s_recording && (s_app_ui_state == APP_UI_STATE_RECORDING ||
                                 s_app_ui_state == APP_UI_STATE_THINKING)) {
                ESP_LOGW(TAG, "host response timeout, returning to ready");
                apply_app_ui_state("ready", "");
            }
            break;
        case APP_EVENT_PICKUP:
            // 拿起唤醒：仅在 Resting 态有意义，亮屏回 Active。
            // note_activity 会停止轮询并重置计时器。
            if (s_display_dimmed) {
                ESP_LOGI(TAG, "pickup detected, waking display");
                note_activity();
            }
            break;
        case APP_EVENT_TAP:
            // 敲击手势：仅在 BLE 已连接且未录音/识别时上报，避免干扰语音周期。
            if (voice_ble_is_connected() && !s_recording && !s_ota_updating &&
                (s_app_ui_state == APP_UI_STATE_READY ||
                 s_app_ui_state == APP_UI_STATE_PENDING_CONFIRMATION)) {
                ESP_LOGI(TAG, "tap detected, sending to host");
                voice_ble_send_tap("double");
                note_activity();
            }
            break;
        case APP_EVENT_ENCODER_ROTATE:
            // 编码器旋转：发送门控仿 APP_EVENT_TAP，仅空闲态上报，避免干扰语音周期。
            // 体感开关与 ui_state 下发是两条独立消息，存在 ui_state 仍为 READY 但体感
            // 已开的窗口，故显式检查 s_air_mouse_enabled。方向映射在桌面端完成，
            // 固件只报原始物理事实。连转时可达 100 帧/秒，成功路径用 LOGD 保持默认静默。
            if (voice_ble_is_connected() && !s_recording && !s_ota_updating &&
                !s_air_mouse_enabled &&
                (s_app_ui_state == APP_UI_STATE_READY ||
                 s_app_ui_state == APP_UI_STATE_PENDING_CONFIRMATION)) {
                const char *direction = (event.encoder_direction == 0) ? "cw" : "ccw";
                ESP_LOGD(TAG, "encoder rotate %s steps=%u, sending to host",
                         direction, (unsigned)event.encoder_steps);
                voice_ble_send_encoder_rotate(direction, event.encoder_steps);
                note_activity();
            }
            break;
        case APP_EVENT_XIAOMI_STOP_DUE:
            // 小米语音键尾包宽限到期：ATVV 尾包已在宽限期内实时发出，走正常
            // 停录收尾（stop drain → 双击窗/button_up）。非挂起态到达（如链路
            // 断开补发后定时器又到期）为重复事件，忽略。
            if (s_xiaomi_stop_pending) {
                s_xiaomi_stop_pending = false;
                ESP_LOGI(TAG, "xiaomi audio tail grace done, finishing release");
                finish_primary_release(APP_INPUT_SOURCE_XIAOMI);
            }
            break;
        case APP_EVENT_GW_KEYMAP_REPORT:
            // 清标先行：发送期间新到的 set 重新置标，其事件会再触发一轮（幂等
            // 全表回执）；清标与置标竞争最多漏发一次，连接/热更重推自愈。
            if (s_gw_keymap_report_pending) {
                s_gw_keymap_report_pending = false;
                send_gateway_keymap_report();
            }
            break;
        case APP_EVENT_HOME_ICON_APPLY: {
            // 主页图标 end/reset 落地（host 任务移交，见 ble_control_cb 生产者处
            // 注释）。voice_ble_home_icon_* 内部完成 CRC 校验、SPIFFS 写（经
            // ui_status 回调）与 status 回执。
            if (s_home_icon_end_pending) {
                s_home_icon_end_pending = false;
                (void)voice_ble_home_icon_end(s_home_icon_end_crc);
            } else if (s_home_icon_reset_pending) {
                s_home_icon_reset_pending = false;
                (void)voice_ble_home_icon_reset();
            }
            break;
        }
        }
    }
}

static esp_err_t init_gpio_button(gpio_num_t gpio_num, button_handle_t *button)
{
    const button_config_t button_config = {0};
    const button_gpio_config_t gpio_config = {
        .gpio_num = gpio_num,
        .active_level = 0,
        .enable_power_save = true
    };

    return iot_button_new_gpio_device(&button_config, &gpio_config, button);
}

static esp_err_t init_buttons(void)
{
    s_app_event_queue = xQueueCreate(12, sizeof(app_event_t));
    if (!s_app_event_queue) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = init_gpio_button(STICK_S3_PIN_BUTTON_FRONT, &s_front_button);
    if (err != ESP_OK) {
        return err;
    }
    err = init_gpio_button(STICK_S3_PIN_BUTTON_SIDE, &s_side_button);
    if (err != ESP_OK) {
        return err;
    }

    err = iot_button_register_cb(s_front_button, BUTTON_PRESS_DOWN, NULL,
                                 front_button_down_cb, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = iot_button_register_cb(s_front_button, BUTTON_PRESS_UP, NULL,
                                 front_button_up_cb, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = iot_button_register_cb(s_side_button, BUTTON_PRESS_DOWN, NULL,
                                 side_button_down_cb, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = iot_button_register_cb(s_side_button, BUTTON_PRESS_UP, NULL,
                                 side_button_up_cb, NULL);
    if (err != ESP_OK) {
        return err;
    }

    // 5120（2026-10-12 +1024）：承担原在 host 任务内联的 gateway_keymap 回执发送
    //（json[512]+分片拼装 ≈800B），留足基线余量。
    BaseType_t ok = xTaskCreate(app_event_task, "app_event_task", 5120,
                                NULL, 6, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ok = xTaskCreate(sensor_poll_task, "sensor_poll_task", 3072,
                      NULL, 6, &s_sensor_task_handle);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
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

static esp_err_t init_display_dim_timer(void)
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

static esp_err_t init_double_click_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = double_click_timer_cb,
        .name = "double_click",
    };
    return esp_timer_create(&timer_args, &s_double_click_timer);
}

static esp_err_t init_poweroff_timer(void)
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
    if (voice_ble_is_connected() || (is_external_powered() && !s_usb_auto_off)) {
        return;
    }
    queue_app_event(APP_EVENT_ENTER_POWER_OFF);
}

static esp_err_t init_disc_poweroff_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = disc_poweroff_timer_cb,
        .name = "disc_poweroff",
    };
    return esp_timer_create(&timer_args, &s_disc_poweroff_timer);
}

// BLE 断连时启动 T_disc 倒计时（USB 供电仅在 usb_auto_off 开启时也计时，充电常亮默认关闭）。
static void start_disc_poweroff_timer(void)
{
    if (!s_disc_poweroff_timer) {
        return;
    }
    (void)esp_timer_stop(s_disc_poweroff_timer);
    if (!is_external_powered() || s_usb_auto_off) {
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

static void cancel_disc_poweroff_timer(void)
{
    if (s_disc_poweroff_timer && esp_timer_is_active(s_disc_poweroff_timer)) {
        (void)esp_timer_stop(s_disc_poweroff_timer);
        ESP_LOGI(TAG, "BLE reconnected, disc poweroff timer cancelled");
    }
}

static esp_err_t init_display_off_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = display_off_timer_cb,
        .name = "display_off",
    };
    return esp_timer_create(&timer_args, &s_display_off_timer);
}

static esp_err_t init_host_response_timer(void)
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

static esp_err_t init_battery_refresh_timer(void)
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

// 拿起检测轮询：仅在 S1(Resting) 态启用。
// 进入 Resting 时启动，回到 Active 或进入录音/OTA 时停止，避免无谓的 I2C 读与功耗。
// IMU 不在线时定时器仍启动但 bmi270_pickup_detected 返回 false，轮询空转无开销。
static void set_pickup_polling_enabled(bool enabled)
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

static void sensor_poll_kick(uint32_t bit)
{
    portENTER_CRITICAL(&s_sensor_poll_mux);
    s_sensor_poll_pending |= bit;
    portEXIT_CRITICAL(&s_sensor_poll_mux);
    if (s_sensor_task_handle) {
        xTaskNotify(s_sensor_task_handle, bit, eSetBits);
    }
}

// A9b：传感轮询任务——合并唤醒、逐位执行原 I2C+出口体（函数体自各 timer 回调原样迁移）。
static void sensor_poll_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&s_sensor_poll_mux);
        uint32_t pending = s_sensor_poll_pending;
        s_sensor_poll_pending = 0;
        portEXIT_CRITICAL(&s_sensor_poll_mux);
        if (pending & SENSOR_POLL_PICKUP_BIT) {
            sensor_poll_pickup();
        }
        if (pending & SENSOR_POLL_TAP_BIT) {
            sensor_poll_tap();
        }
        if (pending & SENSOR_POLL_ENCODER_BIT) {
            sensor_poll_encoder();
        }
        if (pending & SENSOR_POLL_AIR_MOUSE_BIT) {
            sensor_poll_air_mouse();
        }
        if (pending & SENSOR_POLL_IMU_BIT) {
            sensor_poll_imu();
        }
        if (pending & SENSOR_POLL_POWER_LOG_BIT) {
            sensor_poll_power_log();
        }
    }
}

static void pickup_poll_timer_cb(void *arg)
{
    (void)arg;
    if (!s_display_dimmed || s_recording || s_ota_updating) {
        return;
    }
    sensor_poll_kick(SENSOR_POLL_PICKUP_BIT);
}

static void sensor_poll_pickup(void)
{
    // 仅在 Resting（dimmed 且非录音/OTA）态判定拿起，其余态直接忽略避免误触。
    if (!s_display_dimmed || s_recording || s_ota_updating) {
        return;
    }
    if (bmi270_pickup_detected()) {
        queue_app_event(APP_EVENT_PICKUP);
    }
}

static esp_err_t init_pickup_poll_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = pickup_poll_timer_cb,
        .name = "pickup_poll",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_pickup_poll_timer);
}

// 敲击检测轮询：10ms 周期，仅在启用、BMI270 在线、未录音/OTA、BLE 已连接时工作。
static void tap_poll_timer_cb(void *arg)
{
    (void)arg;
    if (!s_tap_enabled || !voice_ble_is_connected() || s_recording || s_ota_updating) {
        return;
    }
    if (esp_timer_get_time() < __atomic_load_n(&s_tap_suppress_until_us, __ATOMIC_RELAXED)) {
        return;
    }
    sensor_poll_kick(SENSOR_POLL_TAP_BIT);
}

static void sensor_poll_tap(void)
{
    if (!s_tap_enabled || !voice_ble_is_connected() || s_recording || s_ota_updating) {
        return;
    }
    // 按键事件抑制窗口内不检测，避免按语音键的手指动作误触发双击。
    if (esp_timer_get_time() < __atomic_load_n(&s_tap_suppress_until_us, __ATOMIC_RELAXED)) {
        return;
    }
    if (bmi270_tap_poll()) {
        queue_app_event(APP_EVENT_TAP);
    }
}

static esp_err_t init_tap_poll_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = tap_poll_timer_cb,
        .name = "tap_poll",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_tap_poll_timer);
}

static void set_tap_polling_enabled(bool enabled)
{
    if (!s_tap_poll_timer) {
        return;
    }
    if (enabled) {
        if (!esp_timer_is_active(s_tap_poll_timer)) {
            esp_err_t err = esp_timer_start_periodic(s_tap_poll_timer, TAP_POLL_INTERVAL_US);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "start tap poll failed: %s", esp_err_to_name(err));
            }
        }
    } else {
        (void)esp_timer_stop(s_tap_poll_timer);
    }
}

// ---- 网关（小米中转）接线 ----

// 按键路由表持久化：NVS blob（"gateway" 命名空间，13 字节与 keymap 可路由键表同序，
// 值为 gateway_route_t）。语音键不在表内（固定 ATVV 语义）。
static void save_gateway_key_routes(void)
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

static void load_gateway_key_routes(void)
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
static void send_gateway_keymap_report(void)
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
static void xiaomi_stop_delay_timer_cb(void *arg)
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
static void side_switch_show_current(void)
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
static void side_switch_cycle(void)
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
static void gateway_apply_mode(void)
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

// 编码器轮询：按钮边沿 → 主键 down/up 事件（APP_INPUT_SOURCE_ENCODER，语义等价物理键）；
// 旋转增量 → APP_EVENT_ENCODER_ROTATE（非零读数即入队，发送门控在 app_event_task）。
// 在 timer 任务上下文做 I2C 读，与 air_mouse_poll_timer_cb 同一先例（负载轻）。
// I2C 失败 streak 期间每次轮询最坏占 60ms（6 倍轮询周期，按钮+增量两次 I2C 交易），
// 与双击 500ms/hold 300ms 窗口相比可忽略；累计 10 次失败即停表降级。
// 组件连续 I2C 失败标记 absent 后停表，避免空转与日志刷屏。
// ---- P1 切换器：编码器菜单交互 ----
static void encoder_poll_timer_cb(void *arg)
{
    (void)arg;
    sensor_poll_kick(SENSOR_POLL_ENCODER_BIT);
}

static void sensor_poll_encoder(void)
{
    if (!mini_encoder_c_present()) {
        // 按住期间掉线（拔线/松线）：补发 up 事件释放悬挂按下态，否则录音无法结束。
        if (s_encoder_button_pressed) {
            s_encoder_button_pressed = false;
            queue_primary_up_event(APP_INPUT_SOURCE_ENCODER, 0);
        }
        // 同步离线标志并上报 encoder_status（未连接时发送静默失败，下次连接补报）。
        voice_ble_set_encoder_present(false);
        (void)voice_ble_send_encoder_status();
        (void)esp_timer_stop(s_encoder_poll_timer);
        return;
    }

    bool pressed = false;
    if (mini_encoder_c_read_button(&pressed) == ESP_OK &&
        pressed != s_encoder_button_pressed) {
        s_encoder_button_pressed = pressed;
        if (pressed) {
            queue_primary_down_event(APP_INPUT_SOURCE_ENCODER, 0);
        } else {
            queue_primary_up_event(APP_INPUT_SOURCE_ENCODER, 0);
        }
    }

    int32_t delta = 0;
    if (mini_encoder_c_read_delta(&delta) == ESP_OK && delta != 0) {
        // 2 计数 = 1 格：跨窗口累计，满 2 个同向计数上报 1 步；方向反转丢弃余数。
        if ((s_encoder_count_rem > 0) != (delta > 0)) {
            s_encoder_count_rem = 0;
        }
        s_encoder_count_rem += delta;
        const int32_t steps = s_encoder_count_rem / 2;  // 向零取整，保留符号
        if (steps != 0) {
            s_encoder_count_rem -= steps * 2;
            queue_encoder_rotate_event(steps);
        }
    }
}

static esp_err_t init_encoder_poll_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = encoder_poll_timer_cb,
        .name = "encoder_poll",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_encoder_poll_timer);
}

// 体感鼠标轮询：读陀螺仪→整型位移→直接发 motion 帧。参照 imu_poll_timer_cb 在 timer
// 任务里做 I²C + BLE notify（负载轻，非 Wi-Fi 重活，不违反 timer cb 栈约束）。
static void air_mouse_poll_timer_cb(void *arg)
{
    (void)arg;
    if (!s_air_mouse_enabled || !voice_ble_is_connected() || s_recording || s_ota_updating) {
            return;
        }
    sensor_poll_kick(SENSOR_POLL_AIR_MOUSE_BIT);
}

static void sensor_poll_air_mouse(void)
{
    if (!s_air_mouse_enabled || !voice_ble_is_connected() || s_recording || s_ota_updating) {
        return;
    }
    int16_t dx = 0;
    int16_t dy = 0;
    if (bmi270_air_mouse_poll(&dx, &dy)) {
        (void)voice_ble_send_motion(dx, dy);
    }
}

static esp_err_t init_air_mouse_poll_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = air_mouse_poll_timer_cb,
        .name = "air_mouse_poll",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_air_mouse_poll_timer);
}

static void set_air_mouse_enabled(bool enabled)
{
    s_air_mouse_enabled = enabled;
    if (!s_air_mouse_poll_timer) {
        return;
    }
    if (enabled) {
        bmi270_air_mouse_start();
        // 请求 7.5ms fast conn interval：50Hz motion 帧在 slow interval(100~400ms)下会被
        // 严重限流导致光标卡顿。conn update 异步，进入时立即请求，等真正发帧时多半已切换。
        (void)voice_ble_request_fast_interval();
        if (!esp_timer_is_active(s_air_mouse_poll_timer)) {
            esp_err_t err = esp_timer_start_periodic(s_air_mouse_poll_timer, AIR_MOUSE_POLL_INTERVAL_US);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "start air mouse poll failed: %s", esp_err_to_name(err));
            }
        }
    } else {
        (void)esp_timer_stop(s_air_mouse_poll_timer);
        bmi270_air_mouse_stop();
        // 退出体感恢复省电的 slow interval（若此时未在录音）。
        if (!s_recording) {
            (void)voice_ble_request_slow_interval();
        }
    }
}

static void update_display_orientation(float x_g)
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

// IMU 轮询：读三轴加速度、更新朝向自动旋转、按需上屏调试值。
// IMU 不在线时仅在首次刷一次 "IMU: n/a" 并停表，避免空转刷屏。
static void imu_poll_timer_cb(void *arg)
{
    (void)arg;
    sensor_poll_kick(SENSOR_POLL_IMU_BIT);
}

static void sensor_poll_imu(void)
{

    if (!bmi270_present()) {
        ui_status_set_imu_text("IMU: n/a");
        (void)esp_timer_stop(s_imu_poll_timer);
        return;
    }

    float x_g = 0.0f;
    float y_g = 0.0f;
    float z_g = 0.0f;
    if (bmi270_read_acc_g(&x_g, &y_g, &z_g) != ESP_OK) {
        return;
    }

    update_display_orientation(x_g);

    // 串口日志跟随 show_imu_debug 开关：未开启调试时不刷屏，避免每 200ms 淹没其他日志。
    if (!s_show_imu_debug) {
        ui_status_set_imu_text("");
        return;
    }

    ESP_LOGI(TAG, "IMU acc X=%+.2f Y=%+.2f Z=%+.2f g", x_g, y_g, z_g);

    float x_dps = 0.0f, y_dps = 0.0f, z_dps = 0.0f;
    (void)bmi270_read_gyr_dps(&x_dps, &y_dps, &z_dps);

    char buf[80];
    snprintf(buf, sizeof(buf),
             "A:%+.2f,%+.2f,%+.2f\nG:%+.1f,%+.1f,%+.1f\nT:%s",
             x_g, y_g, z_g, x_dps, y_dps, z_dps,
             s_tap_enabled ? "on" : "off");
    ui_status_set_imu_text(buf);
}

static esp_err_t init_imu_poll_timer(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = imu_poll_timer_cb,
        .name = "imu_poll",
        .skip_unhandled_events = true,
    };
    return esp_timer_create(&timer_args, &s_imu_poll_timer);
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

static esp_err_t init_pmic_irq(void)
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

static void update_battery_status(void)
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

static void send_current_battery_status(void)
{
    if (!voice_ble_is_connected()) {
        return;
    }
    voice_ble_send_battery_status(s_battery_level, s_battery_charging, s_usb_powered);
}

static void load_pickup_threshold_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t threshold = (int32_t)BMI270_PICKUP_THRESHOLD_DEFAULT_LSB;
    if (err == ESP_OK) {
        err = nvs_get_i32(handle, "pickup_thr", &threshold);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load pickup threshold failed: %s", esp_err_to_name(err));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }

    if (threshold < (int32_t)BMI270_PICKUP_THRESHOLD_MIN_LSB) {
        threshold = (int32_t)BMI270_PICKUP_THRESHOLD_MIN_LSB;
    } else if (threshold > (int32_t)BMI270_PICKUP_THRESHOLD_MAX_LSB) {
        threshold = (int32_t)BMI270_PICKUP_THRESHOLD_MAX_LSB;
    }

    bmi270_set_pickup_threshold((float)threshold);
    ESP_LOGI(TAG, "pickup threshold loaded from nvs: %" PRId32, threshold);
}

static void save_pickup_threshold_to_nvs(int32_t threshold)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }

    err = nvs_set_i32(handle, "pickup_thr", threshold);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save pickup threshold failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit pickup threshold failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "pickup threshold saved to nvs: %" PRId32, threshold);
    }
    nvs_close(handle);
}

// 供电态（USB）自动关机开关的 NVS 持久化：key "usb_auto_off"，缺省 0（关闭，充电常亮）。
static void load_usb_auto_off_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        }
        return;
    }
    int32_t enabled = 0;
    err = nvs_get_i32(handle, "usb_auto_off", &enabled);
    if (err == ESP_OK) {
        s_usb_auto_off = enabled != 0;
        ESP_LOGI(TAG, "usb_auto_off loaded from nvs: %d", s_usb_auto_off);
    }
    nvs_close(handle);
}

static void save_usb_auto_off_to_nvs(bool enabled)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_i32(handle, "usb_auto_off", enabled ? 1 : 0);
    if (err != ESP_OK) {
        nvs_close(handle);
        ESP_LOGW(TAG, "set usb_auto_off failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit usb_auto_off failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "usb_auto_off saved to nvs: %d", enabled);
    }
    nvs_close(handle);
}

static void load_tap_settings_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t enabled = 0;  // 默认关闭（A12：对齐 protocol.md Default false；仅 NVS
                          // 缺 key 时生效，用户已存值不受影响）
    int32_t sensitivity = 5;  // 默认档 5（对应原 medium 体验）
    bool migrated = false;
    if (err == ESP_OK) {
        esp_err_t e = nvs_get_i32(handle, "tap_en", &enabled);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load tap enabled failed: %s", esp_err_to_name(e));
        }
        // 优先读新 key tap_lvl2（用户面向 1..10）
        e = nvs_get_i32(handle, "tap_lvl2", &sensitivity);
        if (e == ESP_ERR_NVS_NOT_FOUND) {
            // 旧 key tap_lvl 存的是 0/1/2 索引（low/medium/high），一次性迁移到 1..10 尺度
            int32_t legacy = 0;
            e = nvs_get_i32(handle, "tap_lvl", &legacy);
            if (e == ESP_OK) {
                switch (legacy) {
                    case 0:  sensitivity = 2; break;  // low
                    case 1:  sensitivity = 5; break;  // medium
                    case 2:  sensitivity = 9; break;  // high
                    default: sensitivity = 5; break;
                }
                migrated = true;
                ESP_LOGI(TAG, "tap sensitivity migrated from legacy %" PRId32 " to %" PRId32, legacy, sensitivity);
            }
        } else if (e != ESP_OK) {
            ESP_LOGW(TAG, "load tap sensitivity failed: %s", esp_err_to_name(e));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }

    if (sensitivity < 1 || sensitivity > 10) {
        sensitivity = 5;
    }

    s_tap_enabled = (enabled != 0);
    bmi270_set_tap_enabled(s_tap_enabled);
    bmi270_set_tap_sensitivity((int)sensitivity);
    ESP_LOGI(TAG, "tap settings loaded from nvs: enabled=%d sensitivity=%" PRId32, s_tap_enabled, sensitivity);

    // 迁移后持久化到新 key 并删除旧 key，避免重复迁移。
    if (migrated) {
        save_tap_settings_to_nvs(s_tap_enabled, sensitivity);
        if (nvs_open("voicestick", NVS_READWRITE, &handle) == ESP_OK) {
            nvs_erase_key(handle, "tap_lvl");
            nvs_commit(handle);
            nvs_close(handle);
        }
    }
}

// 编码器设置：enc_led（i32，0xRRGGBB，默认红）、enc_rec_gate（i32，1=录音语义，默认开）。
static void load_encoder_settings_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t led = (int32_t)0xFF0000;
    int32_t gate = 1;  // 默认开（录音语义）
    if (err == ESP_OK) {
        esp_err_t e = nvs_get_i32(handle, "enc_led", &led);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load encoder led failed: %s", esp_err_to_name(e));
        }
        e = nvs_get_i32(handle, "enc_rec_gate", &gate);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load encoder recording gate failed: %s", esp_err_to_name(e));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }
    s_encoder_led_rgb = ((uint32_t)led) & 0xFFFFFFu;
    s_encoder_recording_gate = (gate != 0);
    ESP_LOGI(TAG, "encoder settings loaded from nvs: led=0x%06" PRIX32 " gate=%d",
             s_encoder_led_rgb, s_encoder_recording_gate ? 1 : 0);
}

static void save_encoder_settings_to_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_i32(handle, "enc_led", (int32_t)s_encoder_led_rgb);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save encoder led failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }
    err = nvs_set_i32(handle, "enc_rec_gate", s_encoder_recording_gate ? 1 : 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save encoder recording gate failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit encoder settings failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "encoder settings saved to nvs: led=0x%06" PRIX32 " gate=%d",
                 s_encoder_led_rgb, s_encoder_recording_gate ? 1 : 0);
    }
    nvs_close(handle);
}

static void save_tap_settings_to_nvs(bool enabled, int32_t sensitivity)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }

    if (enabled) {
        err = nvs_set_i32(handle, "tap_en", 1);
    } else {
        err = nvs_set_i32(handle, "tap_en", 0);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save tap enabled failed: %s", esp_err_to_name(err));
    }
    if (sensitivity >= 1 && sensitivity <= 10) {
        err = nvs_set_i32(handle, "tap_lvl2", sensitivity);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "save tap sensitivity failed: %s", esp_err_to_name(err));
        }
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit tap settings failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "tap settings saved to nvs: enabled=%d sensitivity=%" PRId32, enabled ? 1 : 0, sensitivity);
    }
    nvs_close(handle);
}

// A6：rollback 签到延后的一次性定时器（定义在 app_main 前）。
static esp_timer_handle_t s_rollback_signoff_timer;

static void rollback_signoff_timer_cb(void *arg)
{
    (void)arg;
    // boot 无条件 mark 会让「能启动但不健康」的新固件立即被背书，坏固件永不回滚
    //（评审 A6）。延后窗口内任何复位 → 仍处 PENDING_VERIFY → bootloader 回滚到上一版。
    // 手动 ota_commit（control_rx）仍可立即签到，作为逃生门。
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "rollback signoff after %d ms stable uptime (A6)",
                 ROLLBACK_SIGNOFF_DELAY_MS);
    } else if (err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_INVALID_STATE) {
        ESP_LOGD(TAG, "rollback signoff no-op: %s", esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "rollback signoff failed: %s", esp_err_to_name(err));
    }
}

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
    voice_ble_set_ota_callback(ble_ota_cb);
    voice_ble_set_icon_callbacks(home_icon_apply_cb, home_icon_reset_cb);
    voice_ble_set_state_subscribed_callback(on_ble_state_subscribed);
    voice_ble_set_ota_guard_callback(voice_net_ota_is_active);
    voice_net_set_park_query(wifi_ota_park_query);
    voice_net_set_ota_callback(wifi_ota_cb);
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
    load_pickup_threshold_from_nvs();
    load_usb_auto_off_from_nvs();
    load_tap_settings_from_nvs();
    load_encoder_settings_from_nvs();
    set_tap_polling_enabled(s_tap_enabled);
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

    // A6：rollback 签到**延后**——原 boot 无条件 mark 让「能启动但不健康」的
    // 新固件立即被背书，坏固件永不回滚（评审 A6）。改为一次性定时器：稳定运行
    // ROLLBACK_SIGNOFF_DELAY_MS 后签到；窗口内复位则保持 PENDING_VERIFY →
    // bootloader 回滚。BLE OTA 与 COM 口烧录同样受益；手动 ota_commit 仍即时签到。
    // 定时器创建/启动任一失败 → 回退旧行为（立即签到）并大声报错：宁可退回
    //「坏固件不回滚」也不能让健康固件因超时被误回滚。
    const esp_timer_create_args_t rollback_args = {
        .callback = rollback_signoff_timer_cb,
        .name = "rollback_signoff",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t rollback_timer = NULL;
    esp_err_t rollback_err = esp_timer_create(&rollback_args, &rollback_timer);
    if (rollback_err == ESP_OK) {
        rollback_err = esp_timer_start_once(rollback_timer,
                                            ROLLBACK_SIGNOFF_DELAY_MS * 1000);
    }
    if (rollback_err == ESP_OK) {
        ESP_LOGI(TAG, "rollback signoff scheduled in %d ms (A6)",
                 ROLLBACK_SIGNOFF_DELAY_MS);
    } else {
        ESP_LOGE(TAG, "rollback signoff timer failed (%s); falling back to immediate mark",
                 esp_err_to_name(rollback_err));
        esp_err_t mark_err = esp_ota_mark_app_valid_cancel_rollback();
        if (mark_err != ESP_OK && mark_err != ESP_ERR_NOT_SUPPORTED &&
            mark_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "mark_valid failed: %s", esp_err_to_name(mark_err));
        }
    }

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
