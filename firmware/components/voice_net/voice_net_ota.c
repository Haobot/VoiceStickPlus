// voice_net_ota：从 COS 清单开始，经 HTTPS 下载 app 镜像并写入下一个 OTA 槽。
//
// 设计（见 Doc/Plan/wifi-provisioning-cos-ota.md）：
// 1. 先取 manifest（默认 https://dl.davenger.cloud/firmware/latest/manifest.json，
//    可由 wifi_ota.manifest_url 指定），解析硬件/版本/ota_url/ota_sha256/ota_size。
// 2. 只允许 https:// 下载；SNTP 校时后再做 TLS 证书校验（证书包为 IDF 默认全量）。
// 3. 边收边写下一个 OTA 槽，同时累计 SHA-256；字节数或 SHA-256 不符 → 丢弃本轮，
//    不调用 esp_ota_set_boot_partition，旧固件继续启动。
// 4. 主 URL 失败时尝试 ota_url_fallback（若有）；都失败 → failed + last_error，
//    可再次 wifi_ota 重试。成功后等 2s 让状态帧送出，再 esp_restart()。
// 5. 全程不擦凭据；失败不清 Wi-Fi，30s 后空闲定时器关射频回 configured。

#include "voice_net_internal.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

static const char *TAG = "voice_net_ota";

#define OTA_TASK_STACK_SIZE        10240
#define OTA_TASK_PRIORITY          4
#define OTA_READ_BUF_SIZE          4096
#define OTA_MANIFEST_MAX_BYTES     8192
#define OTA_PROGRESS_STEP_PCT      5
#define OTA_NO_PROGRESS_TIMEOUT_MS 30000
#define OTA_HTTP_TIMEOUT_MS        20000
#define OTA_REBOOT_DELAY_MS        2000

static SemaphoreHandle_t s_ota_lock;
static voice_net_ota_snapshot_t s_ota_snap;
static atomic_bool s_ota_active = ATOMIC_VAR_INIT(false);

esp_err_t voice_net_ota_init(void)
{
    if (s_ota_lock == NULL) {
        s_ota_lock = xSemaphoreCreateMutex();
        if (s_ota_lock == NULL) return ESP_ERR_NO_MEM;
    }
    s_ota_snap.state = VOICE_NET_OTA_IDLE;
    s_ota_snap.pct = 0;
    s_ota_snap.version[0] = '\0';
    s_ota_snap.last_error[0] = '\0';
    return ESP_OK;
}

const char *voice_net_ota_state_string(voice_net_ota_state_t state)
{
    switch (state) {
    case VOICE_NET_OTA_IDLE:        return "idle";
    case VOICE_NET_OTA_MANIFEST:    return "manifest";
    case VOICE_NET_OTA_DOWNLOADING: return "downloading";
    case VOICE_NET_OTA_VERIFYING:   return "verifying";
    case VOICE_NET_OTA_SUCCESS:     return "success";
    case VOICE_NET_OTA_FAILED:      return "failed";
    default:                        return "idle";
    }
}

bool voice_net_ota_active(void)
{
    return atomic_load(&s_ota_active);
}

void voice_net_ota_snapshot(voice_net_ota_snapshot_t *out)
{
    if (!out) return;
    if (s_ota_lock) xSemaphoreTake(s_ota_lock, portMAX_DELAY);
    *out = s_ota_snap;
    if (s_ota_lock) xSemaphoreGive(s_ota_lock);
}

static void snapshot_update(voice_net_ota_state_t state, int pct,
                            const char *version, const char *last_error)
{
    if (!s_ota_lock) return;
    xSemaphoreTake(s_ota_lock, portMAX_DELAY);
    s_ota_snap.state = state;
    s_ota_snap.pct = pct;
    if (version != NULL) {
        snprintf(s_ota_snap.version, sizeof(s_ota_snap.version), "%s", version);
    }
    if (last_error != NULL) {
        snprintf(s_ota_snap.last_error, sizeof(s_ota_snap.last_error), "%s", last_error);
    }
    xSemaphoreGive(s_ota_lock);
}

void voice_net_ota_mark_queued(void)
{
    snapshot_update(VOICE_NET_OTA_MANIFEST, 0, "", "");
    voice_net_internal_publish_ota_status();
}

void voice_net_ota_set_failed(const char *code)
{
    if (!s_ota_lock) return;
    xSemaphoreTake(s_ota_lock, portMAX_DELAY);
    s_ota_snap.state = VOICE_NET_OTA_FAILED;
    s_ota_snap.pct = 0;
    s_ota_snap.last_error[0] = '\0';
    snprintf(s_ota_snap.last_error, sizeof(s_ota_snap.last_error), "%s",
             code ? code : "ota_failed");
    xSemaphoreGive(s_ota_lock);
    atomic_store(&s_ota_active, false);
    voice_net_internal_publish_ota_status();
}

static void digest_to_hex(const uint8_t digest[32], char out[65])
{
    static const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    out[64] = '\0';
}

static bool wait_for_valid_time(void)
{
    if (time(NULL) > 1700000000) return true;
    esp_err_t err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(15000));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SNTP time sync failed: %s", esp_err_to_name(err));
        return false;
    }
    return time(NULL) > 1700000000;
}

// 读取一个 HTTPS JSON 文本（限 OTA_MANIFEST_MAX_BYTES+1）。成功返回 NULL，失败返回错误码；
// *out_len 为有效字节数（不含结尾 NUL），buf 已 NUL 结尾。
static const char *http_get_text(const char *url, char *buf, size_t cap, size_t *out_len)
{
    esp_http_client_config_t cfg = {0};
    cfg.url = url;
    cfg.timeout_ms = OTA_HTTP_TIMEOUT_MS;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.max_redirection_count = 5;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return "manifest_http_failed";
    const char *error = NULL;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "manifest open failed: %s", esp_err_to_name(err));
        error = "manifest_http_failed";
        goto out;
    }
    (void)esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "manifest http status=%d", status);
        error = "manifest_http_failed";
        goto out;
    }
    size_t total = 0;
    int64_t last_progress_us = esp_timer_get_time();
    while (true) {
        if (total >= cap - 1) {
            error = "manifest_too_large";
            goto out;
        }
        int read = esp_http_client_read(client, buf + total, (int)(cap - 1 - total));
        if (read < 0) {
            error = "manifest_http_failed";
            goto out;
        }
        if (read == 0) {
            if (esp_http_client_is_complete_data_received(client)) break;
            if ((esp_timer_get_time() - last_progress_us) / 1000 > OTA_NO_PROGRESS_TIMEOUT_MS) {
                error = "manifest_http_failed";
                goto out;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        total += (size_t)read;
        last_progress_us = esp_timer_get_time();
    }
    buf[total] = '\0';
    *out_len = total;
out:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return error;
}

// 下载并校验一次 ota_url。成功：返回 NULL（已 esp_ota_end 且 out_written 为字节数，
// 调用方还需 set_boot_partition）；失败：返回错误码（已 abort，旧固件不受影响）。
static const char *download_attempt(const char *url, const voice_net_manifest_t *manifest,
                                    const esp_partition_t *target,
                                    voice_net_ota_cb_t cb, uint32_t *out_written)
{
    ESP_LOGI(TAG, "ota download start: %s (expect %u bytes)", url,
             (unsigned)manifest->ota_size);
    snapshot_update(VOICE_NET_OTA_DOWNLOADING, 0, manifest->version, "");
    voice_net_internal_publish_ota_status();

    esp_http_client_config_t cfg = {0};
    cfg.url = url;
    cfg.timeout_ms = OTA_HTTP_TIMEOUT_MS;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.max_redirection_count = 5;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return "ota_http_failed";
    // Allocate the OTA write buffer only AFTER the TLS handshake + response headers:
    // during the earlier low-heap OTA runs these were the peak points (holding this 4KB
    // buffer throughout caused intermittent mbedTLS read errors -0x0001). Keeping the
    // allocation late is harmless now that heap headroom is restored via NimBLE PSRAM.
    uint8_t *buf = NULL;
    const char *error = NULL;
    esp_ota_handle_t handle = 0;
    bool ota_begun = false;
    mbedtls_sha256_context sha;
    bool sha_init = false;
    uint32_t written = 0;

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ota open failed: %s", esp_err_to_name(err));
        error = "ota_http_failed";
        goto cleanup;
    }
    const int content_length = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "ota fetch_headers ret=%d status=%d heap int=%u largest=%u psram=%u",
             content_length, status,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "ota http status=%d", status);
        error = "ota_http_failed";
        goto cleanup;
    }
    if (content_length > 0 && (uint32_t)content_length != manifest->ota_size) {
        ESP_LOGW(TAG, "ota content-length %d != manifest ota_size %u",
                 content_length, (unsigned)manifest->ota_size);
        error = "ota_size_mismatch";
        goto cleanup;
    }
    buf = (uint8_t *)heap_caps_malloc(OTA_READ_BUF_SIZE,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        error = "ota_no_mem";
        goto cleanup;
    }
    err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        error = "ota_validate_failed";
        goto cleanup;
    }
    ota_begun = true;
    mbedtls_sha256_init(&sha);
    sha_init = true;
    mbedtls_sha256_starts(&sha, 0);

    int last_pct = -1;
    int64_t last_progress_us = esp_timer_get_time();
    while (true) {
        const int read = esp_http_client_read(client, (char *)buf, OTA_READ_BUF_SIZE);
        if (read < 0) {
            ESP_LOGW(TAG, "ota read failed: %d", read);
            error = "ota_http_failed";
            goto cleanup;
        }
        if (read == 0) {
            if (esp_http_client_is_complete_data_received(client)) break;
            if ((esp_timer_get_time() - last_progress_us) / 1000 > OTA_NO_PROGRESS_TIMEOUT_MS) {
                ESP_LOGW(TAG, "ota download stalled at %u/%u", (unsigned)written,
                         (unsigned)manifest->ota_size);
                error = "ota_timeout";
                goto cleanup;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (written + (uint32_t)read > manifest->ota_size) {
            ESP_LOGW(TAG, "ota body exceeds manifest ota_size (%u)", (unsigned)manifest->ota_size);
            error = "ota_size_mismatch";
            goto cleanup;
        }
        err = esp_ota_write(handle, buf, (size_t)read);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            error = "ota_validate_failed";
            goto cleanup;
        }
        mbedtls_sha256_update(&sha, buf, (size_t)read);
        written += (uint32_t)read;
        last_progress_us = esp_timer_get_time();
        const int pct = (int)((uint64_t)written * 100u / manifest->ota_size);
        if (pct > 100) {
            // kept stable: written <= ota_size ensures pct <= 100
        }
        if (last_pct < 0 || pct >= last_pct + OTA_PROGRESS_STEP_PCT || pct == 100) {
            last_pct = pct;
            snapshot_update(VOICE_NET_OTA_DOWNLOADING, pct, manifest->version, "");
            voice_net_internal_publish_ota_status();
            if (cb) cb(VOICE_NET_OTA_EVENT_PROGRESS, written, manifest->ota_size);
        }
    }

    snapshot_update(VOICE_NET_OTA_VERIFYING,
                    (int)((uint64_t)written * 100u / manifest->ota_size),
                    manifest->version, "");
    voice_net_internal_publish_ota_status();
    ESP_LOGI(TAG, "ota download complete: %u bytes, verifying", (unsigned)written);
    if (written != manifest->ota_size) {
        ESP_LOGW(TAG, "ota size mismatch: got %u expect %u", (unsigned)written,
                 (unsigned)manifest->ota_size);
        error = "ota_size_mismatch";
        goto cleanup;
    }
    uint8_t digest[32];
    char digest_hex[65];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    sha_init = false;
    digest_to_hex(digest, digest_hex);
    if (!voice_net_sha256_hex_equal(digest_hex, manifest->ota_sha256)) {
        ESP_LOGE(TAG, "ota sha256 mismatch: expect %s got %s",
                 manifest->ota_sha256, digest_hex);
        error = "ota_sha256_mismatch";
        goto cleanup;
    }
    ESP_LOGI(TAG, "ota sha256 verified: %s", digest_hex);
    err = esp_ota_end(handle);
    // esp_ota_end frees the handle regardless of its result — never call
    // esp_ota_abort() on it afterwards (double-free/invalid handle risk).
    ota_begun = false;
    handle = 0;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        error = "ota_validate_failed";
        goto cleanup;
    }
    *out_written = written;
    error = NULL;

cleanup:
    if (sha_init) mbedtls_sha256_free(&sha);
    if (ota_begun) esp_ota_abort(handle);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (buf) heap_caps_free(buf);
    return error;
}

typedef struct {
    char manifest_url[VOICE_NET_MANIFEST_URL_MAX + 1];
    voice_net_park_query_fn park;
    voice_net_ota_cb_t cb;
} ota_task_arg_t;

static void ota_task(void *arg)
{
    ota_task_arg_t *p = (ota_task_arg_t *)arg;
    voice_net_ota_cb_t cb = p->cb;
    uint32_t written = 0;
    uint32_t size = 0;
    const char *error = NULL;
    char *manifest_buf = NULL;
    const char *chosen_url = NULL;
    voice_net_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    wifi_ps_type_t orig_ps = WIFI_PS_NONE;
    bool ps_changed = false;
    wifi_bandwidth_t orig_bw = WIFI_BW_HT20;
    bool bw_changed = false;

    snapshot_update(VOICE_NET_OTA_MANIFEST, 0, "", "");
    voice_net_internal_publish_ota_status();
    if (cb) cb(VOICE_NET_OTA_EVENT_BEGIN, 0, 0);
    ESP_LOGI(TAG, "ota start heap: int=%u largest=%u psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    // OTA 期间关闭 Wi-Fi Modem-sleep（Wi-Fi OTA 旧版优化 f4fb07e1 的经验：默认 MIN_MODEM
    // 的 DTIM 节拍会限制 TCP 吞吐）。失败时恢复原设置。
    if (esp_wifi_get_ps(&orig_ps) == ESP_OK) {
        if (orig_ps != WIFI_PS_NONE && esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK) {
            ps_changed = true;
            ESP_LOGI(TAG, "WiFi power-save disabled for OTA (was %d)", (int)orig_ps);
        }
    }
    // AP 支持时用 HT40 提升空口速率；只设 20MHz 的 AP 会失败/无效果，失败不影响 OTA。
    if (esp_wifi_get_bandwidth(WIFI_IF_STA, &orig_bw) == ESP_OK) {
        if (orig_bw != WIFI_BW_HT40 &&
            esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT40) == ESP_OK) {
            bw_changed = true;
            ESP_LOGI(TAG, "WiFi bandwidth set to HT40 for OTA (was %d)", (int)orig_bw);
        }
    }

    if (!wait_for_valid_time()) { error = "time_sync_failed"; goto fail; }

    manifest_buf = (char *)malloc(OTA_MANIFEST_MAX_BYTES);
    if (!manifest_buf) { error = "ota_no_mem"; goto fail; }
    size_t manifest_len = 0;
    error = http_get_text(p->manifest_url, manifest_buf, OTA_MANIFEST_MAX_BYTES, &manifest_len);
    if (error) goto fail;
    voice_net_manifest_result_t parse_rc =
        voice_net_manifest_parse(manifest_buf, manifest_len, &manifest);
    if (parse_rc != VOICE_NET_MANIFEST_OK) {
        ESP_LOGW(TAG, "manifest invalid rc=%d url=%s", (int)parse_rc, p->manifest_url);
        error = "manifest_invalid";
        goto fail;
    }
    ESP_LOGI(TAG, "manifest: version=%s size=%u sha256=%s", manifest.version,
             (unsigned)manifest.ota_size, manifest.ota_sha256);
    // The manifest text (8KB internal buffer) is no longer needed after parsing; free it
    // BEFORE opening the image HTTPS connection — the second TLS handshake needs the
    // internal heap (measured 2026-12-22 on-device; retaining it contributed to mbedTLS
    // read errors during the OTA image connection).
    free(manifest_buf);
    manifest_buf = NULL;
    ESP_LOGI(TAG, "ota after manifest heap: int=%u largest=%u psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target) { error = "ota_validate_failed"; goto fail; }
    if (manifest.ota_size > target->size) {
        ESP_LOGE(TAG, "ota_size %u > target partition %u", (unsigned)manifest.ota_size,
                 (unsigned)target->size);
        error = "ota_partition_too_small";
        goto fail;
    }
    size = manifest.ota_size;
    snapshot_update(VOICE_NET_OTA_DOWNLOADING, 0, manifest.version, "");
    voice_net_internal_publish_ota_status();
    if (cb) cb(VOICE_NET_OTA_EVENT_PROGRESS, 0, size);

    const int64_t download_start_us = esp_timer_get_time();
    error = download_attempt(manifest.ota_url, &manifest, target, cb, &written);
    chosen_url = manifest.ota_url;
    if (error != NULL && manifest.has_fallback) {
        ESP_LOGW(TAG, "primary ota_url failed (%s), trying fallback", error);
        error = download_attempt(manifest.ota_url_fallback, &manifest, target, cb, &written);
        chosen_url = manifest.ota_url_fallback;
    }
    if (error != NULL) goto fail;
    {
        const int64_t elapsed_us = esp_timer_get_time() - download_start_us;
        const uint32_t elapsed_ms = elapsed_us > 0 ? (uint32_t)(elapsed_us / 1000) : 0;
        const uint32_t kbps = elapsed_ms > 0
            ? (uint32_t)(((uint64_t)written * 1000u) / elapsed_ms / 1024u) : 0;
        ESP_LOGI(TAG, "ota download done: bytes=%u time=%u ms throughput=%u kB/s",
                 (unsigned)written, (unsigned)elapsed_ms, (unsigned)kbps);
    }

    snapshot_update(VOICE_NET_OTA_VERIFYING, 100, manifest.version, "");
    voice_net_internal_publish_ota_status();
    esp_err_t boot_err = esp_ota_set_boot_partition(target);
    if (boot_err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(boot_err));
        error = "ota_validate_failed";
        goto fail;
    }
    ESP_LOGI(TAG, "Wi-Fi OTA success: %s version=%s %u bytes from %s, rebooting in %d ms",
             target->label, manifest.version, (unsigned)written, chosen_url, OTA_REBOOT_DELAY_MS);
    snapshot_update(VOICE_NET_OTA_SUCCESS, 100, manifest.version, "");
    voice_net_internal_publish_ota_status();
    if (cb) cb(VOICE_NET_OTA_EVENT_DONE, written, size);
    free(manifest_buf);
    vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_DELAY_MS));
    esp_restart();
    // esp_restart 不返回；保持下面代码只为避免编译器警告。
    free(p);
    vTaskDelete(NULL);
    return;

fail:
    ESP_LOGE(TAG, "Wi-Fi OTA failed: %s", error ? error : "unknown");
    if (bw_changed) {
        esp_wifi_set_bandwidth(WIFI_IF_STA, orig_bw);
        ESP_LOGI(TAG, "WiFi bandwidth restored to %d", (int)orig_bw);
    }
    if (ps_changed) {
        esp_wifi_set_ps(orig_ps);
        ESP_LOGI(TAG, "WiFi power-save restored to %d", (int)orig_ps);
    }
    if (s_ota_lock) {
        xSemaphoreTake(s_ota_lock, portMAX_DELAY);
        s_ota_snap.state = VOICE_NET_OTA_FAILED;
        snprintf(s_ota_snap.last_error, sizeof(s_ota_snap.last_error), "%s",
                 error ? error : "ota_failed");
        xSemaphoreGive(s_ota_lock);
    }
    atomic_store(&s_ota_active, false);
    voice_net_internal_publish_ota_status();
    if (cb) cb(VOICE_NET_OTA_EVENT_FAILED, written, size);
    free(manifest_buf);
    free(p);
    vTaskDelay(pdMS_TO_TICKS(50));   // 让 callback 队列投递完成后再回收任务
    voice_net_internal_ota_finished();
    vTaskDelete(NULL);
}

void voice_net_ota_start(const char *manifest_url,
                         voice_net_park_query_fn park,
                         voice_net_ota_cb_t cb)
{
    if (manifest_url == NULL || manifest_url[0] == '\0') {
        voice_net_ota_set_failed("invalid_manifest_url");
        return;
    }
    if (atomic_exchange(&s_ota_active, true)) {
        ESP_LOGW(TAG, "voice_net_ota_start: already active");
        return;
    }
    ota_task_arg_t *arg = (ota_task_arg_t *)calloc(1, sizeof(*arg));
    if (!arg) {
        voice_net_ota_set_failed("ota_no_mem");
        return;
    }
    strncpy(arg->manifest_url, manifest_url, sizeof(arg->manifest_url) - 1);
    arg->park = park;
    arg->cb = cb;
    // 注意：栈必须分配在内部 RAM（esptables/flash cache 被 OTA 写 flash 时临时关闭，
    // PSRAM 栈会崩）——xTaskCreate 默认即内部 RAM。
    if (xTaskCreate(ota_task, "voice_net_ota", OTA_TASK_STACK_SIZE, arg,
                    OTA_TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "create ota task failed (free internal=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        free(arg);
        voice_net_ota_set_failed("ota_no_mem");
        return;
    }
}
