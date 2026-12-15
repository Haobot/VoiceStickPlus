#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef enum {
    UI_STATUS_ICON_BOOT,
    UI_STATUS_ICON_PAIRING,
    UI_STATUS_ICON_IDLE,
    UI_STATUS_ICON_RESTING,
    UI_STATUS_ICON_RECORDING,
    UI_STATUS_ICON_TRANSCRIBING,
    UI_STATUS_ICON_ERROR,
    UI_STATUS_ICON_AIR_MOUSE,
} ui_status_icon_scene_t;

typedef struct {
    lv_obj_t *root;
} ui_status_icons_t;

void ui_status_icons_create(ui_status_icons_t *icons, lv_obj_t *screen);
void ui_status_icons_apply(ui_status_icons_t *icons, ui_status_icon_scene_t scene);
void ui_status_icons_start_anim(ui_status_icons_t *icons, ui_status_icon_scene_t scene);
void ui_status_icons_stop_anim(ui_status_icons_t *icons);

// ---- 运行时自定义主页图标（ui_status_home_icon_apply 底层，见 ui_status.h）----
// pixels 必须是 112×112 ARGB8888（50176B）；缓冲会被拷贝进组件终身持有的
// SPIRAM 块（LVGL 渲染直接读），再次 set 复用/替换。clear 恢复内嵌默认并释放。
esp_err_t ui_status_icons_set_custom(const uint8_t *pixels, uint32_t size);
void ui_status_icons_clear_custom(void);
bool ui_status_icons_custom_active(void);
