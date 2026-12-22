// app_power.h — 电源/显示空闲定时器域，从 main.c 拆出（2026-12-23 第六批）。
// 过渡期：状态定义仍在 main.c，app_power 以 extern 访问；另在 main 提供若干 helper。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_pm.h"
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include "power_log.h"
#include "app_logic.h"

extern bool s_display_dimmed;
extern bool s_screen_off;
extern esp_timer_handle_t s_display_dim_timer;
extern esp_timer_handle_t s_display_off_timer;
extern esp_timer_handle_t s_poweroff_timer;
extern esp_timer_handle_t s_disc_poweroff_timer;
extern esp_timer_handle_t s_host_response_timer;
extern esp_timer_handle_t s_battery_refresh_timer;
extern esp_timer_handle_t s_double_click_timer;
extern bool s_double_click_pending;
extern bool s_hold_threshold_pending;
extern bool s_click_to_talk_pending_start;
extern bool s_recording_retry_pending;
extern power_mode_t s_power_screen_mode;
extern esp_timer_handle_t s_pickup_poll_timer;
extern esp_timer_handle_t s_encoder_poll_timer;
extern esp_timer_handle_t s_imu_poll_timer;
extern bool s_pm_save_active;
extern esp_pm_lock_handle_t s_cpu_freq_lock;
extern bool s_encoder_button_pressed;
extern app_ui_state_t s_app_ui_state;
extern app_input_source_t s_primary_press_source;
extern esp_pm_lock_handle_t s_no_light_sleep_lock;
extern bool s_recording_pm_locked;
extern bool s_ota_pm_locked;
extern bool s_battery_charging;
extern int s_battery_level;
extern volatile bool s_pmic_irq_dropped;
extern bool s_usb_powered;
extern portMUX_TYPE s_sensor_poll_mux;
extern power_mode_t s_power_note_ring[4];
extern uint8_t s_power_note_head;
extern uint8_t s_power_note_tail;
extern power_mode_t s_power_reported_mode;

// 电源/显示定时器与状态推导入口（原 main.c）。
bool display_keep_awake(void);
bool primary_button_held(void);
bool primary_button_held_from_timer(void);
void release_recording_pm_locks(void);
esp_err_t init_power_management(void);
esp_err_t acquire_recording_pm_locks(void);
esp_err_t acquire_ota_pm_locks(void);
void release_ota_pm_locks(void);
esp_err_t init_pmic_irq(void);
void update_battery_status(void);
void send_current_battery_status(void);
bool queue_app_event_from_isr(app_event_type_t type, BaseType_t *high_task_woken);
void stop_host_response_timer(void);
void start_host_response_timer(void);
bool app_ui_allows_recording_start(void);
void start_fast_interval_reassert_timer(void);
void stop_fast_interval_reassert_timer(void);
void schedule_idle_slow_interval(void);
bool poweroff_allowed_now(void);
bool is_external_powered(void);
void power_log_refresh_mode(void);
void sensor_poll_kick(uint32_t bit);
void enter_power_off(void);
void note_activity(void);
void exit_s2_pm_save(void);
void apply_pm_config_perf(void);
void apply_pm_config_save(void);
void cancel_idle_slow_interval(void);
void restart_display_dim_timer(void);
void restart_display_off_timer(void);
void restart_poweroff_timer(void);
void start_disc_poweroff_timer(void);
void cancel_disc_poweroff_timer(void);
esp_err_t init_display_dim_timer(void);
esp_err_t init_display_off_timer(void);
esp_err_t init_poweroff_timer(void);
esp_err_t init_disc_poweroff_timer(void);
esp_err_t init_host_response_timer(void);
esp_err_t init_double_click_timer(void);
esp_err_t init_battery_refresh_timer(void);

// main.c 提供（过渡期；待后续迁走）。
void enter_s2_pm_save(void);
void set_pickup_polling_enabled(bool enabled);
uint32_t elapsed_button_ms(int64_t down_us);
const char *primary_button_source_tag(void);
