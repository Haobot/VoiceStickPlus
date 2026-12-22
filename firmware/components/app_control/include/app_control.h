// app_control.h — control_rx 命令执行域，从 main.c 拆出（2026-12-23）。
// 过渡期：以下 extern 状态与 main.c 的 helper 仍双向共享，后续再收窄。
#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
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


extern QueueHandle_t s_app_event_queue;
extern app_event_t s_critical_retry_pending;
extern volatile bool s_critical_retry_valid;
extern portMUX_TYPE s_crit_retry_mux;
extern volatile uint32_t s_app_event_dropped_total;
extern volatile uint32_t s_app_event_critical_dropped;
void queue_encoder_rotate_event(int32_t delta);

void app_event_task(void *arg);
extern bool s_air_mouse_enabled;
extern int64_t s_click_to_talk_first_click_us;
extern bool s_double_click_second_press;
extern uint32_t s_pending_button_up_duration_ms;
extern int64_t s_primary_down_us;
extern primary_owner_t s_primary_owner;
extern uint32_t s_primary_session_id;
extern int64_t s_recording_retry_deadline_us;

uint32_t start_recording(void);
uint32_t stop_recording(void);
void handle_primary_down(app_input_source_t source, uint32_t request_id);
void handle_primary_up(app_input_source_t source, uint32_t request_id);
void finish_primary_release(app_input_source_t source);

esp_err_t init_buttons(void);
void sensor_poll_task(void *arg);
extern button_handle_t s_front_button;
extern button_handle_t s_side_button;
extern TaskHandle_t s_sensor_task_handle;

void sensor_poll_kick(uint32_t bit);
void sensor_poll_task(void *arg);
void sensor_poll_power_log(void);
void set_tap_polling_enabled(bool enabled);
void set_air_mouse_enabled(bool enabled);
esp_err_t init_pickup_poll_timer(void);
esp_err_t init_tap_poll_timer(void);
esp_err_t init_encoder_poll_timer(void);
esp_err_t init_air_mouse_poll_timer(void);
esp_err_t init_imu_poll_timer(void);
extern esp_timer_handle_t s_air_mouse_poll_timer;
extern int32_t s_encoder_count_rem;
extern volatile uint32_t s_sensor_poll_pending;
extern esp_timer_handle_t s_tap_poll_timer;
extern int64_t s_tap_suppress_until_us;

void sensor_poll_pickup(void);
void sensor_poll_tap(void);
void sensor_poll_encoder(void);
void sensor_poll_air_mouse(void);
void sensor_poll_imu(void);

extern uint32_t s_session_id;
