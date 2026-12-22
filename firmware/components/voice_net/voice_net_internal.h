#pragma once

// voice_net 内部共享头（仅 voice_net.c / voice_net_ota.c / voice_net_nvs.c 使用）。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "voice_net.h"

typedef enum {
    VOICE_NET_OTA_IDLE = 0,
    VOICE_NET_OTA_MANIFEST,
    VOICE_NET_OTA_DOWNLOADING,
    VOICE_NET_OTA_VERIFYING,
    VOICE_NET_OTA_SUCCESS,
    VOICE_NET_OTA_FAILED,
} voice_net_ota_state_t;

typedef struct {
    voice_net_ota_state_t state;
    int pct;
    char version[VOICE_NET_VERSION_MAX + 1];
    char last_error[VOICE_NET_OTA_ERROR_MAX + 1];
} voice_net_ota_snapshot_t;

// NVS 凭据（命名空间 voicestick：sta_ssid / sta_pass / sta_en）。
esp_err_t voice_net_nvs_load(char *ssid, size_t ssid_size,
                             char *password, size_t password_size,
                             bool *out_enabled);
esp_err_t voice_net_nvs_save(const char *ssid, const char *password);
esp_err_t voice_net_nvs_clear(void);

// 把 wifi_ota_status 快照变化排进 voice_net worker 队列（跨任务安全）。
void voice_net_internal_publish_ota_status(void);

// OTA 子模块 API（voice_net_ota.c）。
void voice_net_ota_snapshot(voice_net_ota_snapshot_t *out);
bool voice_net_ota_active(void);
void voice_net_ota_start(const char *manifest_url,
                         voice_net_park_query_fn park,
                         voice_net_ota_cb_t cb);
void voice_net_ota_set_failed(const char *code);
const char *voice_net_ota_state_string(voice_net_ota_state_t state);
// 创建 OTA 快照互斥锁（voice_net_init 早调，避免 BLE 早到请求时锁未建）。
esp_err_t voice_net_ota_init(void);
// wifi_ota 已被接受、尚未真正进入下载：先把 wifi_ota_status 置为 manifest 并发布。
void voice_net_ota_mark_queued(void);
// 失败后通知 voice_net worker 启动 OTA 失败后的空闲倒计时（30s 关射频）。
void voice_net_internal_ota_finished(void);

