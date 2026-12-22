// app_control.h — control_rx 命令执行域，从 main.c 拆出（2026-12-23）。
// 过渡期：以下 extern 状态与 main.c 的 helper 仍双向共享，后续再收窄。
#pragma once

#include <stdbool.h>
#include "driver/gpio.h"
#include "iot_button.h"
#include "button_gpio.h"
#include "esp_timer.h"
#include "esp_err.h"
#include <stdint.h>

#include "app_logic.h"
#include "control_cmd.h"

// 由 main.c 定义、control 域写 / main event 读的共享状态。
extern bool s_show_imu_debug;
extern volatile bool s_gw_keymap_report_pending;
extern volatile bool s_home_icon_end_pending;
extern volatile bool s_home_icon_reset_pending;
extern uint32_t s_home_icon_end_crc;

// main.c 执行动作（过渡期声明）。
void apply_interaction_mode(interaction_mode_t mode);
void note_activity(void);
void queue_ui_state_event(const char *state, const char *text);
void restart_poweroff_timer(void);
void set_air_mouse_enabled(bool enabled);
void set_tap_polling_enabled(bool enabled);

// control_rx JSON → 执行（原 main.c execute_control_cmd）与 BLE 回调入口。
void execute_control_cmd(const control_cmd_t *cmd);
void ble_control_cb(const char *json);

esp_err_t home_icon_apply_cb(const uint8_t *data, uint32_t size);
esp_err_t home_icon_reset_cb(void);

void apply_app_ui_state(const char *state, const char *text);
extern interaction_mode_t s_interaction_mode;

void front_button_down_cb(void *button_handle, void *usr_data);
void front_button_up_cb(void *button_handle, void *usr_data);
void side_button_down_cb(void *button_handle, void *usr_data);
void side_button_up_cb(void *button_handle, void *usr_data);
void ble_connection_cb(bool connected);

void side_double_click_timer_cb(void *arg);
void handle_side_up(void);
esp_err_t init_side_double_click_timer(void);
extern int64_t s_secondary_down_us;
extern bool s_side_click_pending;
extern esp_timer_handle_t s_side_double_click_timer;
extern uint32_t s_side_pending_duration_ms;

esp_err_t init_gpio_button(gpio_num_t gpio_num, button_handle_t *button);

#define ORIENTATION_THRESHOLD_G      0.5f
#define ORIENTATION_CONFIRM_COUNT    2
typedef enum {
    DISPLAY_ORIENTATION_NORMAL = 0,
    DISPLAY_ORIENTATION_UPSIDE_DOWN = 1,
} display_orientation_t;
extern display_orientation_t s_display_orientation;
extern int s_orientation_confirm_count;
void update_display_orientation(float x_g);
