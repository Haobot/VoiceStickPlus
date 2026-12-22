#include "app_logic.h"

#include <string.h>

const char *app_ui_state_name(app_ui_state_t state)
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

bool app_event_is_critical(app_event_type_t type)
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

bool is_local_primary_source(app_input_source_t source)
{
    return source == APP_INPUT_SOURCE_PHYSICAL || source == APP_INPUT_SOURCE_ENCODER ||
           source == APP_INPUT_SOURCE_XIAOMI;
}

primary_owner_t primary_owner_from_source(app_input_source_t source)
{
    return source == APP_INPUT_SOURCE_PHYSICAL ? PRIMARY_OWNER_PHYSICAL :
           source == APP_INPUT_SOURCE_ENCODER  ? PRIMARY_OWNER_ENCODER :
           source == APP_INPUT_SOURCE_XIAOMI   ? PRIMARY_OWNER_XIAOMI :
                                                 PRIMARY_OWNER_REMOTE;
}

bool encoder_led_rgb_from_name(const char *name, uint32_t *rgb_out)
{
    if (name == NULL || rgb_out == NULL) {
        return false;
    }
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

int32_t app_clamp_i32(int32_t value, int32_t min, int32_t max)
{
    if (value < min) return min;
    if (value > max) return max;
    return value;
}

int32_t app_clamp_or_default_i32(int32_t value, int32_t min, int32_t max, int32_t fallback)
{
    if (value < min || value > max) return fallback;
    return value;
}

int32_t app_tap_sensitivity_from_legacy(int32_t legacy)
{
    switch (legacy) {
    case 0: return 2;  // low
    case 1: return 5;  // medium
    case 2: return 9;  // high
    default: return 5;
    }
}
