// app_logic.h — main.c 的纯决策函数（无 ESP-IDF 依赖，可 host 单测）。
//
// 这里只放不触达外设/任务/队列的枚举与判定：UI 状态名、事件关键级、输入源归属。
// 有副作用的执行仍留在 main.c；后续把可独立的决策继续往这里搬（见
// Doc/Plan/firmware-optimization-2026-12-23.md）。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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

typedef enum {
    INTERACTION_MODE_HOLD_TO_TALK,
    INTERACTION_MODE_HOLD_TO_TALK_INSTANT,  // wechat 模式：按下即录音，跳过 300ms hold 阈值
    INTERACTION_MODE_CLICK_TO_TALK,
} interaction_mode_t;

typedef enum {
    APP_UI_STATE_READY,
    APP_UI_STATE_RECORDING,
    APP_UI_STATE_THINKING,
    APP_UI_STATE_PENDING_CONFIRMATION,
    APP_UI_STATE_ERROR,
    APP_UI_STATE_AIR_MOUSE,
} app_ui_state_t;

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

// UI 状态 → 协议 state 名字（"ready" / "recording" / ...；未知状态 → "unknown"）。
const char *app_ui_state_name(app_ui_state_t state);

// 事件丢失是否会让状态机失步 → 入队失败时要走 20ms 等待 + 单槽回灌（A7 关键事件）。
// 关键事件集合的改动必须同步 host 测试 test_app_logic.c。
bool app_event_is_critical(app_event_type_t type);

// 本地物理源：物理键 / 编码器按钮 / 小米语音键，手势语义一致（仅 source 标签/owner 不同）。
bool is_local_primary_source(app_input_source_t source);

// 输入源 → owner 映射：各来源各自独立仲裁（本地 vs 远程互相不截断）。
primary_owner_t primary_owner_from_source(app_input_source_t source);

// 录音灯颜色名 → 0xRRGGBB；不认识的名字返回 false 且不写 *rgb_out。
bool encoder_led_rgb_from_name(const char *name, uint32_t *rgb_out);

// 纯数值收敛（NVS 设置加载用）：越界时夹到 [min, max]。
int32_t app_clamp_i32(int32_t value, int32_t min, int32_t max);

// 越界时回退 fallback（与 clamp 不同：tap 灵敏度旧语义是回退 5，不是夹边界）。
int32_t app_clamp_or_default_i32(int32_t value, int32_t min, int32_t max, int32_t fallback);

// 旧 key tap_lvl 的 0/1/2 → 新 1..10 档（low/medium/high），未知 → 5。
int32_t app_tap_sensitivity_from_legacy(int32_t legacy);

#ifdef __cplusplus
}
#endif