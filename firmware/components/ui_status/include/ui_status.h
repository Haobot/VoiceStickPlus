#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t ui_status_init(void);
// 动态调整 LVGL tick 周期（ms）：S2 息屏降频用（如 50ms），退出 S2 恢复 10ms。
esp_err_t ui_status_set_lvgl_tick_period_ms(int period_ms);
esp_err_t ui_status_set_brightness(uint8_t brightness);
void ui_status_prepare_deep_sleep(void);
void ui_status_set_device_name(const char *device_name);
void ui_status_set_advertising(void);
void ui_status_set_pairing(const char *device_name);
void ui_status_set_idle_hint(const char *hint);
// 网关模式调试：设备号下方单行显示小米遥控器链路状态（"RC: ok/lost/..."），
// NULL/空串清除（普通模式不显示）。
void ui_status_set_gateway_link(const char *text);
// 侧键切换器：目标预览浮窗（半透明衬底 + 居中目标名，更像 OSD）。show 显示并置顶，
// hide 隐藏。text 为 ASCII 显示名（内嵌字体无 CJK）。
void ui_status_show_switch_preview(const char *text);
void ui_status_hide_switch_preview(void);
// P1 切换器：目标选择菜单（覆盖层）。items 为 UTF-8 显示名数组，selected 为高亮下标。
// 菜单在 LVGL 任务外调用（内部加锁）；hide 后回到常规画面。
#define UI_STATUS_MENU_MAX_ITEMS 4
void ui_status_menu_show(const char *const *items, int count, int selected);
void ui_status_menu_set_selection(int selected);
void ui_status_menu_hide(void);
bool ui_status_menu_visible(void);

void ui_status_set_idle(void);
void ui_status_set_idle_dimmed(bool dimmed);
void ui_status_set_recording(uint32_t session_id);
void ui_status_set_battery(int level_percent, bool charging, bool usb_powered);
void ui_status_set_partial_text(const char *text);
// 刷新屏幕顶部常驻 IMU 行（实时显示 X 轴加速度等调试数值）。
void ui_status_set_imu_text(const char *text);
// 根据设备方向设置屏幕旋转：false 为正常方向（0°），true 为倒置（180°）。
void ui_status_set_orientation(bool upside_down);
void ui_status_set_ota_progress(uint32_t written, uint32_t size);
void ui_status_set_ota_rebooting(void);
void ui_status_set_error(const char *message);
void ui_status_set_air_mouse(void);

// ---- 运行时主页图标替换（Windows 托盘「更换设备图标」，2026-11-14）----
// blob = VSI1 头（16B，见 Doc/Ref/protocol.md home_icon_* 章节）+ 112×112
// ARGB8888 像素。apply 校验头部、持久化到 /spiffs/home_icon.bin（.tmp+rename
// 断电一致）并立即生效（图标 + 非息屏背景色随头部 bg_rgb 变化，息屏深色保留），
// 重启时自动恢复。reset 删除持久化文件并恢复内嵌默认（幂等，恒返 ESP_OK）。
esp_err_t ui_status_home_icon_apply(const uint8_t *blob, uint32_t size);
esp_err_t ui_status_home_icon_reset(void);
