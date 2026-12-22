// app_gateway.h — 网关（小米遥控器中转）域，从 main.c 拆出（2026-12-23）。
//
// 过渡期约定：下面 5 个 extern 状态 + 3 个 queue_* 入口仍被 main.c 的按键/事件逻辑共享，
// 待这些调用点也迁走后再收窄为 accessor。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_logic.h"
#include "esp_timer.h"

// 延迟量 = 尾包宽限 150ms + 余量 20ms（audio_task 40ms 帧粒度）。
#define XIAOMI_STOP_DELAY_MS 170

// 小米语音键按住态缓存（NimBLE 任务写/app_event 与 timer 读，可接受竞态）。
extern bool s_xiaomi_voice_pressed;
// 小米源延迟停录挂起：ATVV STOP 后尾包宽限期内不立即 stop_recording。
extern bool s_xiaomi_stop_pending;
extern esp_timer_handle_t s_xiaomi_stop_delay_timer;
// 侧键切换器（网关模式）：预览窗开启中 / 起始时刻（esp_log_timestamp）。
extern bool s_side_switch_preview;
extern uint32_t s_side_switch_preview_ms;

// 由 main.c 的 app_event 队列定义（过渡期，见 main.c）。
void queue_app_event(app_event_type_t type);
void queue_primary_down_event(app_input_source_t source, uint32_t request_id);
void queue_primary_up_event(app_input_source_t source, uint32_t request_id);

// 网关域对外入口。
void gateway_apply_mode(void);
void gateway_select_self(void);
void gateway_select_target(int target_index, bool clear);
void load_gateway_key_routes(void);
void save_gateway_key_routes(void);
void send_gateway_keymap_report(void);
void side_switch_show_current(void);
void side_switch_cycle(void);
void xiaomi_stop_delay_timer_cb(void *arg);
