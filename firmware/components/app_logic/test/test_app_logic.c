// app_logic host 单测（零 ESP-IDF 依赖）。
// 关键事件集合 / 输入源→owner / UI 状态名 / 编码器 LED 色名的纯逻辑回归。
#include "app_logic.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    assert(strcmp(app_ui_state_name(APP_UI_STATE_READY), "ready") == 0);
    assert(strcmp(app_ui_state_name(APP_UI_STATE_RECORDING), "recording") == 0);
    assert(strcmp(app_ui_state_name(APP_UI_STATE_THINKING), "thinking") == 0);
    assert(strcmp(app_ui_state_name(APP_UI_STATE_PENDING_CONFIRMATION), "pending_confirmation") == 0);
    assert(strcmp(app_ui_state_name(APP_UI_STATE_ERROR), "error") == 0);
    assert(strcmp(app_ui_state_name(APP_UI_STATE_AIR_MOUSE), "air_mouse") == 0);
    assert(strcmp(app_ui_state_name((app_ui_state_t)99), "unknown") == 0);

    // 关键事件恰好 14 个：任何一个丢失都可能让状态机失步（A7）。
    int critical = 0;
    for (int i = 0; i <= APP_EVENT_HOME_ICON_APPLY; ++i) {
        critical += app_event_is_critical((app_event_type_t)i) ? 1 : 0;
    }
    assert(critical == 14);
    assert(app_event_is_critical(APP_EVENT_FRONT_UP));
    assert(app_event_is_critical(APP_EVENT_BLE_DISCONNECTED));
    assert(app_event_is_critical(APP_EVENT_CLICK_TO_TALK_CONFIRM));
    assert(app_event_is_critical(APP_EVENT_HOLD_THRESHOLD_CONFIRM));
    assert(!app_event_is_critical(APP_EVENT_UI_STATE));
    assert(!app_event_is_critical(APP_EVENT_ENCODER_ROTATE));
    assert(!app_event_is_critical(APP_EVENT_OTA_PROGRESS));
    assert(!app_event_is_critical(APP_EVENT_HOME_ICON_APPLY));

    assert(is_local_primary_source(APP_INPUT_SOURCE_PHYSICAL));
    assert(is_local_primary_source(APP_INPUT_SOURCE_ENCODER));
    assert(is_local_primary_source(APP_INPUT_SOURCE_XIAOMI));
    assert(!is_local_primary_source(APP_INPUT_SOURCE_REMOTE));

    assert(primary_owner_from_source(APP_INPUT_SOURCE_PHYSICAL) == PRIMARY_OWNER_PHYSICAL);
    assert(primary_owner_from_source(APP_INPUT_SOURCE_ENCODER) == PRIMARY_OWNER_ENCODER);
    assert(primary_owner_from_source(APP_INPUT_SOURCE_XIAOMI) == PRIMARY_OWNER_XIAOMI);
    assert(primary_owner_from_source(APP_INPUT_SOURCE_REMOTE) == PRIMARY_OWNER_REMOTE);

    uint32_t rgb = 0;
    assert(encoder_led_rgb_from_name("red", &rgb) && rgb == 0xFF0000u);
    assert(encoder_led_rgb_from_name("green", &rgb) && rgb == 0x00FF00u);
    assert(encoder_led_rgb_from_name("off", &rgb) && rgb == 0x000000u);
    uint32_t keep = 0x123456u;
    assert(!encoder_led_rgb_from_name("mauve", &keep) && keep == 0x123456u);
    assert(!encoder_led_rgb_from_name(NULL, &rgb));

    assert(app_clamp_i32(49, 50, 2000) == 50);
    assert(app_clamp_i32(2001, 50, 2000) == 2000);
    assert(app_clamp_i32(800, 50, 2000) == 800);
    assert(app_clamp_or_default_i32(0, 1, 10, 5) == 5);
    assert(app_clamp_or_default_i32(11, 1, 10, 5) == 5);
    assert(app_clamp_or_default_i32(1, 1, 10, 5) == 1);
    assert(app_clamp_or_default_i32(10, 1, 10, 5) == 10);
    assert(app_tap_sensitivity_from_legacy(0) == 2);
    assert(app_tap_sensitivity_from_legacy(1) == 5);
    assert(app_tap_sensitivity_from_legacy(2) == 9);
    assert(app_tap_sensitivity_from_legacy(3) == 5);
    assert(app_tap_sensitivity_from_legacy(-1) == 5);

    printf("app_logic_test: ALL PASS\n");
    return 0;
}