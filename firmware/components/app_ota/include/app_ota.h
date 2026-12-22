// app_ota.h — OTA 回调桥接域，从 main.c 拆出（2026-12-23 第五批）。
// 过渡期：main.c 提供 s_recording / s_ota_updating / queue_app_event_with_ota 入口。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_logic.h"
#include "voice_ble.h"
#include "voice_net.h"

// main.c 定义（任务上下文写，回调同任务读）。
extern bool s_recording;
extern bool s_ota_updating;

// main.c 的 app_event 队列入口（见 main.c）。
void queue_app_event_with_ota(app_event_type_t type, uint32_t written, uint32_t size);
void app_ota_ble_callback(voice_ble_ota_event_t event, uint32_t written, uint32_t size);
void app_ota_wifi_callback(voice_net_ota_event_t event, uint32_t written, uint32_t size);
bool wifi_ota_park_query(void);
void on_ble_state_subscribed(void);

// A6: 延后 15s rollback 签到（启动后稳定运行窗口；失败回退立即 mark）。
void app_ota_schedule_rollback_signoff(void);
