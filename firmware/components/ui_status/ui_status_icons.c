#include "ui_status_icons.h"

#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"

#define SEA_LANTERN_SIZE 112
#define SEA_LANTERN_STRIDE (SEA_LANTERN_SIZE * 4)
#define SEA_LANTERN_DATA_SIZE (SEA_LANTERN_SIZE * SEA_LANTERN_STRIDE)
#define SEA_LANTERN_TOP_Y 42

extern const uint8_t sea_lantern_start[] asm("_binary_sea_lantern_argb8888_bin_start");

static const lv_image_dsc_t s_sea_lantern = {
    .header.magic = LV_IMAGE_HEADER_MAGIC,
    .header.cf = LV_COLOR_FORMAT_ARGB8888,
    .header.flags = 0,
    .header.w = SEA_LANTERN_SIZE,
    .header.h = SEA_LANTERN_SIZE,
    .header.stride = SEA_LANTERN_STRIDE,
    .data_size = SEA_LANTERN_DATA_SIZE,
    .data = sea_lantern_start,
};

// ---- 运行时自定义图标（BLE home_icon_* 下发，见 ui_status.h）----
// LVGL 渲染直接读 SPIRAM；缓冲由组件终身持有（set 复用/替换，clear 释放），
// 生命周期静态是 LVGL image dsc 的硬要求。
static lv_image_dsc_t s_custom;
static uint8_t *s_custom_data;
static bool s_custom_loaded;

static const lv_image_dsc_t *active_icon_dsc(void)
{
    return s_custom_loaded ? &s_custom : &s_sea_lantern;
}

esp_err_t ui_status_icons_set_custom(const uint8_t *pixels, uint32_t size)
{
    if (!pixels || size != SEA_LANTERN_DATA_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, pixels, size);
    if (s_custom_data) {
        free(s_custom_data);
    }
    s_custom_data = copy;
    s_custom.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_custom.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s_custom.header.flags = 0;
    s_custom.header.w = SEA_LANTERN_SIZE;
    s_custom.header.h = SEA_LANTERN_SIZE;
    s_custom.header.stride = SEA_LANTERN_STRIDE;
    s_custom.data_size = size;
    s_custom.data = s_custom_data;
    s_custom_loaded = true;
    return ESP_OK;
}

void ui_status_icons_clear_custom(void)
{
    s_custom_loaded = false;
    if (s_custom_data) {
        free(s_custom_data);
        s_custom_data = NULL;
    }
    memset(&s_custom, 0, sizeof(s_custom));
}

bool ui_status_icons_custom_active(void)
{
    return s_custom_loaded;
}

void ui_status_icons_create(ui_status_icons_t *icons, lv_obj_t *screen)
{
    memset(icons, 0, sizeof(*icons));

    icons->root = lv_image_create(screen);
    lv_obj_remove_style_all(icons->root);
    lv_image_set_src(icons->root, active_icon_dsc());
    lv_obj_align(icons->root, LV_ALIGN_TOP_MID, 0, SEA_LANTERN_TOP_Y);
}

void ui_status_icons_stop_anim(ui_status_icons_t *icons)
{
    lv_anim_delete(icons->root, NULL);
}

void ui_status_icons_apply(ui_status_icons_t *icons, ui_status_icon_scene_t scene)
{
    (void)scene;
    ui_status_icons_stop_anim(icons);
    lv_image_set_src(icons->root, active_icon_dsc());
    lv_obj_set_style_opa(icons->root, LV_OPA_COVER, 0);
    lv_obj_align(icons->root, LV_ALIGN_TOP_MID, 0, SEA_LANTERN_TOP_Y);
}

void ui_status_icons_start_anim(ui_status_icons_t *icons, ui_status_icon_scene_t scene)
{
    (void)icons;
    (void)scene;
}
