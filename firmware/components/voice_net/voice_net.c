// voice_net：Wi-Fi STA 配网状态机（Doc/Ref/protocol.md「Wi-Fi Provisioning & COS OTA」）。
//
// - 全部 esp_wifi 调用与状态机迁移都跑在专用 worker task 上；esp_event 回调只把事件
//   投进队列。BLE 控制回调（NimBLE task）也只排队，避免两个任务抢同一份状态。
// - 射频按需启动：boot 不启动 Wi-Fi；wifi_provision / wifi_ota 触发首次启动；连上后
//   空闲 60s 自动关闭（凭据保留）。录音开始时立即关闭，避免 2.4GHz 干扰 BLE 音频。
// - 连接失败不清凭据：ERROR 后 15s 关射频回到 configured，下一次 wifi_provision /
//   wifi_ota / BLE 重连都会重新连接。

#include "voice_net_internal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_ota_ops.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "lwip/ip_addr.h"

static const char *TAG = "voice_net";

#define WIFI_CONNECT_TIMEOUT_MS        30000
#define WIFI_IDLE_AFTER_CONNECT_MS     60000   // 配网验证窗口
#define WIFI_IDLE_AFTER_ERROR_MS       15000
#define WIFI_IDLE_AFTER_OTA_FAIL_MS    30000
#define WIFI_RETRY_DELAY_MS            1000
#define WIFI_MAX_CONNECT_ATTEMPTS      3
#define VOICE_NET_TASK_STACK_SIZE      6144
#define VOICE_NET_TASK_PRIORITY        5
#define VOICE_NET_QUEUE_LENGTH         12

typedef enum {
    NET_STATE_DISABLED = 0,
    NET_STATE_CONFIGURED,
    NET_STATE_CONNECTING,
    NET_STATE_CONNECTED,
    NET_STATE_DISCONNECTED,
    NET_STATE_ERROR,
} net_state_t;

static const char *state_to_string(net_state_t s)
{
    switch (s) {
    case NET_STATE_DISABLED:     return "disabled";
    case NET_STATE_CONFIGURED:   return "configured";
    case NET_STATE_CONNECTING:   return "connecting";
    case NET_STATE_CONNECTED:    return "connected";
    case NET_STATE_DISCONNECTED: return "disconnected";
    case NET_STATE_ERROR:        return "error";
    default:                     return "disabled";
    }
}

typedef struct {
    net_state_t state;
    char ssid[33];
    char ip[16];
    int rssi;
    bool has_rssi;
    char last_error[VOICE_NET_WIFI_ERROR_MAX + 1];
} wifi_snapshot_t;

static wifi_snapshot_t s_status;
static SemaphoreHandle_t s_mutex;
static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static TimerHandle_t s_connect_timeout_timer;
static TimerHandle_t s_idle_timer;
static TimerHandle_t s_retry_timer;
static voice_net_publish_fn s_publish;
static voice_net_park_query_fn s_park_query;
static voice_net_ota_cb_t s_ota_cb;
static atomic_bool s_inited = ATOMIC_VAR_INIT(false);
// true = 自 wifi_ota 被接受起到 OTA 子模块接手前（等待 Wi-Fi 连接的窗口）。
// voice_net_ota_is_active() = 它 || voice_net_ota_active()，主状态机用它统一门控。
static atomic_bool s_ota_pending = ATOMIC_VAR_INIT(false);

// 待应用的凭据（s_mutex 保护）。wifi_ota 等待连接时也用这一份。
static char s_pending_ssid[33];
static char s_pending_password[64];
static bool s_pending_valid;

// 仅 worker task 读写的变量。
static bool s_radio_on;
static int s_attempts;
static bool s_ota_waiting;
static char s_ota_waiting_url[VOICE_NET_MANIFEST_URL_MAX + 1];
static bool s_sntp_started;

typedef enum {
    VN_CMD_APPLY_CREDENTIALS = 1,
    VN_CMD_CLEAR_CREDENTIALS,
    VN_CMD_PUBLISH_WIFI,
    VN_CMD_PUBLISH_OTA,
    VN_CMD_RESUME,
    VN_CMD_START_OTA,
    VN_CMD_CONNECT_TIMEOUT,
    VN_CMD_IDLE_TIMEOUT,
    VN_CMD_RETRY_CONNECT,
    VN_CMD_WIFI_DISCONNECTED,
    VN_CMD_GOT_IP,
    VN_CMD_STOP_RADIO,
    VN_CMD_OTA_FINISHED,
} vn_cmd_type_t;

typedef struct {
    uint8_t type;
    int32_t value;   // 断连 reason
    uint32_t ip;     // GOT_IP（网络字节序）
    char text[VOICE_NET_MANIFEST_URL_MAX + 1];
} vn_cmd_t;

// ---------------------------------------------------------------------------
// 快照读写（可能在 event / BLE / worker 间共享，统一走 s_mutex）
// ---------------------------------------------------------------------------

static net_state_t status_get_state(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const net_state_t st = s_status.state;
    xSemaphoreGive(s_mutex);
    return st;
}

static void status_set_state(net_state_t new_state, bool clear_error)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.state = new_state;
    if (clear_error) s_status.last_error[0] = '\0';
    if (new_state != NET_STATE_CONNECTED) {
        s_status.ip[0] = '\0';
        s_status.has_rssi = false;
    }
    xSemaphoreGive(s_mutex);
}

static void status_set_error(const char *code)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snprintf(s_status.last_error, sizeof(s_status.last_error), "%s", code ? code : "");
    xSemaphoreGive(s_mutex);
}

static void status_set_ssid(const char *ssid)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snprintf(s_status.ssid, sizeof(s_status.ssid), "%s", ssid ? ssid : "");
    xSemaphoreGive(s_mutex);
}

static bool pending_valid_get(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const bool v = s_pending_valid;
    xSemaphoreGive(s_mutex);
    return v;
}

static bool rollback_pending_verify(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    return running != NULL &&
           esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void publish_wifi_now(void)
{
    if (!s_publish) return;
    wifi_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snap = s_status;
    xSemaphoreGive(s_mutex);

    char ssid_esc[2 * sizeof(snap.ssid) + 1] = {0};
    char err_esc[2 * sizeof(snap.last_error) + 1] = {0};
    voice_net_json_escape(ssid_esc, sizeof(ssid_esc), snap.ssid);
    voice_net_json_escape(err_esc, sizeof(err_esc), snap.last_error);
    char rssi_part[32] = "";
    if (snap.has_rssi) {
        snprintf(rssi_part, sizeof(rssi_part), ",\"rssi\":%d", snap.rssi);
    }
    char json[320];
    const int n = snprintf(json, sizeof(json),
        "{\"event\":\"wifi_status\",\"state\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\"%s,"
        "\"last_error\":\"%s\",\"radio_on\":%s,\"pending\":%s}",
        state_to_string(snap.state), ssid_esc, snap.ip, rssi_part, err_esc,
        s_radio_on ? "true" : "false", rollback_pending_verify() ? "true" : "false");
    if (n < 0 || (size_t)n >= sizeof(json)) {
        ESP_LOGW(TAG, "wifi_status JSON overflow (%d)", n);
        return;
    }
    // 协议预算：4B 帧头 + JSON <= ATT MTU - 3。常见 MTU 247 ⇒ JSON 上限 240B。
    if ((size_t)n > 240) {
        ESP_LOGW(TAG, "wifi_status JSON %dB exceeds 240B budget", n);
    }
    esp_err_t err = s_publish(json);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGD(TAG, "publish wifi_status failed: %s", esp_err_to_name(err));
    }
}

static void publish_ota_now(void)
{
    if (!s_publish) return;
    voice_net_ota_snapshot_t snap;
    voice_net_ota_snapshot(&snap);
    char ver_esc[2 * sizeof(snap.version) + 1] = {0};
    char err_esc[2 * sizeof(snap.last_error) + 1] = {0};
    voice_net_json_escape(ver_esc, sizeof(ver_esc), snap.version);
    voice_net_json_escape(err_esc, sizeof(err_esc), snap.last_error);
    char json[320];
    const int n = snprintf(json, sizeof(json),
        "{\"event\":\"wifi_ota_status\",\"ota_state\":\"%s\",\"pct\":%d,"
        "\"version\":\"%s\",\"error\":\"%s\"}",
        voice_net_ota_state_string(snap.state), snap.pct, ver_esc, err_esc);
    if (n < 0 || (size_t)n >= sizeof(json)) {
        ESP_LOGW(TAG, "wifi_ota_status JSON overflow (%d)", n);
        return;
    }
    esp_err_t err = s_publish(json);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGD(TAG, "publish wifi_ota_status failed: %s", esp_err_to_name(err));
    }
}

// ---------------------------------------------------------------------------
// 队列投递
// ---------------------------------------------------------------------------

static bool post_cmd(vn_cmd_type_t type, int32_t value, uint32_t ip, const char *text)
{
    if (!s_queue) return false;
    vn_cmd_t cmd = {0};
    cmd.type = (uint8_t)type;
    cmd.value = value;
    cmd.ip = ip;
    if (text) {
        strncpy(cmd.text, text, sizeof(cmd.text) - 1);
    }
    const BaseType_t ok = xQueueSend(s_queue, &cmd, pdMS_TO_TICKS(100));
    if (ok != pdTRUE) {
        ESP_LOGW(TAG, "cmd queue full, dropped type=%d", (int)type);
        return false;
    }
    return true;
}

void voice_net_internal_publish_ota_status(void)
{
    if (!atomic_load(&s_inited)) return;
    (void)post_cmd(VN_CMD_PUBLISH_OTA, 0, 0, NULL);
}

void voice_net_internal_ota_finished(void)
{
    if (!atomic_load(&s_inited)) return;
    (void)post_cmd(VN_CMD_OTA_FINISHED, 0, 0, NULL);
}

// ---------------------------------------------------------------------------
// 计时器回调：只投递命令，不在 Tmr Svc 栈上调用 esp_wifi 重活
// ---------------------------------------------------------------------------

static void timer_post(TimerHandle_t timer, vn_cmd_type_t type)
{
    (void)timer;
    (void)post_cmd(type, 0, 0, NULL);
}

static void connect_timeout_timer_cb(TimerHandle_t timer)
{ timer_post(timer, VN_CMD_CONNECT_TIMEOUT); }

static void idle_timer_cb(TimerHandle_t timer)
{ timer_post(timer, VN_CMD_IDLE_TIMEOUT); }

static void retry_timer_cb(TimerHandle_t timer)
{ timer_post(timer, VN_CMD_RETRY_CONNECT); }

static void arm_timer(TimerHandle_t timer, uint32_t ms)
{
    if (!timer) return;
    xTimerStop(timer, 0);
    xTimerChangePeriod(timer, pdMS_TO_TICKS(ms), 0);
    xTimerStart(timer, 0);
}

static void arm_idle(uint32_t ms)
{
    arm_timer(s_idle_timer, ms);
}

// ---------------------------------------------------------------------------
// Wi-Fi 驱动 / 连接
// ---------------------------------------------------------------------------

static const char *reason_to_error_code(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "no_ssid";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return "auth_failed";
    default:
        return NULL;
    }
}

static void sntp_start_once(void)
{
    if (s_sntp_started) return;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    cfg.start = true;
    // wait_for_sync=true 只创建 sync 信号量，不阻塞 init；OTA task 的
    // esp_netif_sntp_sync_wait() 依赖这个信号量存在（false 会直接 INVALID_STATE）。
    cfg.wait_for_sync = true;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        s_sntp_started = true;
        ESP_LOGI(TAG, "SNTP started (ntp.aliyun.com) for TLS certificate time check");
    } else {
        ESP_LOGW(TAG, "SNTP init failed: %s", esp_err_to_name(err));
    }
}

static bool radio_start(void)
{
    if (s_radio_on) return true;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return false;
    }
    s_radio_on = true;
    ESP_LOGI(TAG, "Wi-Fi STA radio started");
    return true;
}

static void ota_fail_waiting(const char *code)
{
    if (!s_ota_waiting) return;
    s_ota_waiting = false;
    atomic_store(&s_ota_pending, false);
    voice_net_ota_set_failed(code);
}

static void fail_connect(const char *code)
{
    ESP_LOGW(TAG, "Wi-Fi connect failed: %s", code);
    status_set_error(code);
    status_set_state(NET_STATE_ERROR, false);
    xTimerStop(s_connect_timeout_timer, 0);
    xTimerStop(s_retry_timer, 0);
    s_attempts = 0;
    ota_fail_waiting("wifi_connect_failed");
    arm_idle(WIFI_IDLE_AFTER_ERROR_MS);
    publish_wifi_now();
}

static void stop_radio(bool clear_error)
{
    xTimerStop(s_connect_timeout_timer, 0);
    xTimerStop(s_retry_timer, 0);
    xTimerStop(s_idle_timer, 0);
    if (s_radio_on) {
        (void)esp_wifi_disconnect();
        esp_err_t err = esp_wifi_stop();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_wifi_stop failed: %s", esp_err_to_name(err));
        }
        s_radio_on = false;
        ESP_LOGI(TAG, "Wi-Fi STA radio stopped");
    }
    s_attempts = 0;
    status_set_state(pending_valid_get() ? NET_STATE_CONFIGURED : NET_STATE_DISABLED,
                     clear_error);
    publish_wifi_now();
}

// 以 s_pending_* 的凭据发起一次连接。save_nvs=true 时先落盘（配网路径）。
static void begin_connect(bool save_nvs)
{
    char ssid[33] = {0};
    char password[64] = {0};
    bool valid = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    valid = s_pending_valid;
    if (valid) {
        snprintf(ssid, sizeof(ssid), "%s", s_pending_ssid);
        snprintf(password, sizeof(password), "%s", s_pending_password);
    }
    xSemaphoreGive(s_mutex);
    if (!valid || ssid[0] == '\0') {
        status_set_error("invalid_ssid");
        status_set_state(NET_STATE_ERROR, false);
        publish_wifi_now();
        return;
    }
    if (save_nvs) {
        esp_err_t nvs_err = voice_net_nvs_save(ssid, password);
        if (nvs_err != ESP_OK) {
            fail_connect("nvs_failed");
            return;
        }
    }
    if (!radio_start()) {
        fail_connect("wifi_start_failed");
        return;
    }
    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, password, sizeof(wifi_cfg.sta.password) - 1);
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wifi_cfg.sta.pmf_cfg.capable = true;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed: %s", esp_err_to_name(err));
        fail_connect("wifi_config_failed");
        return;
    }
    status_set_ssid(ssid);
    status_set_state(NET_STATE_CONNECTING, true);
    xTimerStop(s_idle_timer, 0);
    (void)esp_wifi_disconnect();
    s_attempts = 1;
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect failed: %s", esp_err_to_name(err));
        fail_connect("wifi_connect_failed");
        return;
    }
    xTimerStop(s_retry_timer, 0);
    arm_timer(s_connect_timeout_timer, WIFI_CONNECT_TIMEOUT_MS);
    ESP_LOGI(TAG, "connecting to ssid=%s", ssid);
    publish_wifi_now();
}

static void handle_got_ip(uint32_t ip_be)
{
    if (!s_radio_on) return;
    xTimerStop(s_connect_timeout_timer, 0);
    xTimerStop(s_retry_timer, 0);
    s_attempts = 0;

    wifi_ap_record_t ap = {0};
    const bool have_rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.state = NET_STATE_CONNECTED;
    s_status.last_error[0] = '\0';
    snprintf(s_status.ip, sizeof(s_status.ip), IPSTR, IP2STR((const esp_ip4_addr_t *)&ip_be));
    if (have_rssi) {
        s_status.rssi = ap.rssi;
        s_status.has_rssi = true;
    } else {
        s_status.has_rssi = false;
    }
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "got IP " IPSTR " rssi=%d", IP2STR((const esp_ip4_addr_t *)&ip_be),
             have_rssi ? ap.rssi : 0);

    sntp_start_once();
    arm_idle(WIFI_IDLE_AFTER_CONNECT_MS);
    publish_wifi_now();

    if (s_ota_waiting) {
        s_ota_waiting = false;
        char url[VOICE_NET_MANIFEST_URL_MAX + 1] = {0};
        strncpy(url, s_ota_waiting_url, sizeof(url) - 1);
        xTimerStop(s_idle_timer, 0);
        voice_net_ota_start(url, s_park_query, s_ota_cb);
        atomic_store(&s_ota_pending, false);
    }
}

static void handle_disconnected(uint8_t reason)
{
    if (!s_radio_on) return;
    const net_state_t st = status_get_state();
    ESP_LOGW(TAG, "STA_DISCONNECTED reason=%u state=%d", reason, (int)st);
    if (st == NET_STATE_CONNECTED) {
        // 已连上后被踢：旧固件继续跑，凭据保留。15s 后自动关射频回 configured，
        // 用户可再次 wifi_ota（自动重连）或 wifi_provision。
        status_set_error("link_lost");
        status_set_state(NET_STATE_DISCONNECTED, false);
        xTimerStop(s_connect_timeout_timer, 0);
        xTimerStop(s_retry_timer, 0);
        s_attempts = 0;
        ota_fail_waiting("wifi_connect_failed");
        arm_idle(WIFI_IDLE_AFTER_ERROR_MS);
        publish_wifi_now();
        return;
    }
    if (st != NET_STATE_CONNECTING) return;

    const char *code = reason_to_error_code(reason);
    // 认证失败是确定性错误（密码错/OEM 拒绝），立即停；no_ssid / 其它断连按
    // WIFI_MAX_CONNECT_ATTEMPTS 重试（刚 disconnect 后立刻 reconnect 偶尔会先报一次
    // no_ssid ——2026-12-22 真机重配网实测；重试 1s 后通常恢复）。
    if (code != NULL && strcmp(code, "auth_failed") == 0) {
        fail_connect(code);
        return;
    }
    if (reason == WIFI_REASON_ASSOC_LEAVE) {
        // 我们自己在 begin_connect 里先 disconnect 再 connect：忽略这一次回声。
        return;
    }
    if (s_attempts >= WIFI_MAX_CONNECT_ATTEMPTS) {
        fail_connect(code != NULL ? code : "timeout");
        return;
    }
    if (code != NULL) status_set_error(code);
    s_attempts++;
    arm_timer(s_retry_timer, WIFI_RETRY_DELAY_MS);
}

static void handle_retry_connect(void)
{
    if (!s_radio_on || status_get_state() != NET_STATE_CONNECTING) return;
    ESP_LOGI(TAG, "retry connect attempt %d/%d", s_attempts, WIFI_MAX_CONNECT_ATTEMPTS);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "retry esp_wifi_connect failed: %s", esp_err_to_name(err));
    }
}

static void handle_start_ota(const char *url)
{
    if (voice_net_ota_active() || s_ota_waiting) {
        atomic_store(&s_ota_pending, false);
        return;
    }
    if (s_park_query && !s_park_query()) {
        atomic_store(&s_ota_pending, false);
        voice_net_ota_set_failed("ota_park_required");
        return;
    }
    if (!pending_valid_get()) {
        atomic_store(&s_ota_pending, false);
        voice_net_ota_set_failed("wifi_not_provisioned");
        return;
    }
    voice_net_ota_mark_queued();
    if (status_get_state() == NET_STATE_CONNECTED) {
        xTimerStop(s_idle_timer, 0);
        voice_net_ota_start(url, s_park_query, s_ota_cb);
        atomic_store(&s_ota_pending, false);
        return;
    }
    // 未连接：先重连，最多等一次连接超时（30s）；GOT_IP 后自动接手 OTA。
    s_ota_waiting = true;
    strncpy(s_ota_waiting_url, url, sizeof(s_ota_waiting_url) - 1);
    s_ota_waiting_url[sizeof(s_ota_waiting_url) - 1] = '\0';
    if (status_get_state() != NET_STATE_CONNECTING) {
        begin_connect(false);
    } else {
        xTimerStop(s_idle_timer, 0);
    }
}

static void handle_idle_timeout(void)
{
    if (!s_radio_on) return;
    if (voice_net_ota_is_active()) return;   // 包括等待连接窗口
    if (s_park_query && !s_park_query()) {
        arm_idle(10000);
        return;
    }
    ESP_LOGI(TAG, "idle timeout: stopping Wi-Fi radio (credentials kept)");
    if (s_ota_waiting) ota_fail_waiting("wifi_connect_failed");
    stop_radio(true);
}

static void handle_clear_credentials(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_pending_ssid[0] = '\0';
    s_pending_password[0] = '\0';
    s_pending_valid = false;
    s_status.ssid[0] = '\0';
    s_status.ip[0] = '\0';
    s_status.has_rssi = false;
    s_status.last_error[0] = '\0';
    xSemaphoreGive(s_mutex);
    (void)voice_net_nvs_clear();
    if (s_ota_waiting) ota_fail_waiting("wifi_reconfigured");
    stop_radio(true);
}

static void handle_resume(void)
{
    if (!pending_valid_get()) return;
    const net_state_t st = status_get_state();
    if (st == NET_STATE_CONNECTING || st == NET_STATE_CONNECTED) return;
    if (voice_net_ota_is_active()) return;
    ESP_LOGI(TAG, "resume Wi-Fi from persisted credentials");
    if (st != NET_STATE_CONNECTING) begin_connect(false);
}

static void voice_net_task(void *arg)
{
    (void)arg;
    vn_cmd_t cmd;
    while (xQueueReceive(s_queue, &cmd, portMAX_DELAY) == pdTRUE) {
        switch ((vn_cmd_type_t)cmd.type) {
        case VN_CMD_APPLY_CREDENTIALS:
            if (s_ota_waiting) ota_fail_waiting("wifi_reconfigured");
            if (status_get_state() == NET_STATE_CONNECTING && s_radio_on) {
                // esp_wifi_set_config returns ESP_ERR_WIFI_STATE ("sta is connecting")
                // if another wifi_provision arrives mid-connection attempt. Tear the
                // radio down synchronously, then reconnect with the new credentials.
                ESP_LOGI(TAG, "wifi_provision while connecting: restart radio with new credentials");
                stop_radio(true);
            }
            begin_connect(true);
            break;
        case VN_CMD_RESUME:
            handle_resume();
            break;
        case VN_CMD_CLEAR_CREDENTIALS:
            handle_clear_credentials();
            break;
        case VN_CMD_PUBLISH_WIFI:
            publish_wifi_now();
            break;
        case VN_CMD_PUBLISH_OTA:
            publish_ota_now();
            break;
        case VN_CMD_START_OTA:
            handle_start_ota(cmd.text);
            break;
        case VN_CMD_CONNECT_TIMEOUT:
            if (status_get_state() == NET_STATE_CONNECTING) fail_connect("timeout");
            break;
        case VN_CMD_IDLE_TIMEOUT:
            handle_idle_timeout();
            break;
        case VN_CMD_RETRY_CONNECT:
            handle_retry_connect();
            break;
        case VN_CMD_WIFI_DISCONNECTED:
            handle_disconnected((uint8_t)cmd.value);
            break;
        case VN_CMD_GOT_IP:
            handle_got_ip(cmd.ip);
            break;
        case VN_CMD_STOP_RADIO:
            if (voice_net_ota_is_active()) {
                ESP_LOGI(TAG, "recording start: keep Wi-Fi for active OTA");
                break;
            }
            if (s_ota_waiting) ota_fail_waiting("wifi_connect_failed");
            stop_radio(true);
            break;
        case VN_CMD_OTA_FINISHED:
            // OTA 失败后留 30s 给桌面端读错误/重试，然后空闲定时器关射频。
            if (s_radio_on && !voice_net_ota_is_active()) {
                arm_idle(WIFI_IDLE_AFTER_OTA_FAIL_MS);
            }
            break;
        default:
            ESP_LOGW(TAG, "unknown voice_net cmd %u", cmd.type);
            break;
        }
    }
    vTaskDelete(NULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e =
            (const wifi_event_sta_disconnected_t *)data;
        (void)post_cmd(VN_CMD_WIFI_DISCONNECTED, e ? (int32_t)e->reason : 0, 0, NULL);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        (void)post_cmd(VN_CMD_GOT_IP, 0, e ? e->ip_info.ip.addr : 0, NULL);
    }
}

// ---------------------------------------------------------------------------
// 初始化 / 对外 API
// ---------------------------------------------------------------------------

esp_err_t voice_net_init(voice_net_publish_fn publish)
{
    if (!publish) return ESP_ERR_INVALID_ARG;
    if (atomic_exchange(&s_inited, true)) {
        ESP_LOGW(TAG, "already inited");
        return ESP_OK;
    }
    s_publish = publish;
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) { atomic_store(&s_inited, false); return ESP_ERR_NO_MEM; }
    esp_err_t err = voice_net_ota_init();
    if (err != ESP_OK) { atomic_store(&s_inited, false); return err; }
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = NET_STATE_DISABLED;

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        atomic_store(&s_inited, false);
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop create failed: %s", esp_err_to_name(err));
        atomic_store(&s_inited, false);
        return err;
    }
    if (!esp_netif_create_default_wifi_sta()) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_sta failed");
        atomic_store(&s_inited, false);
        return ESP_FAIL;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        atomic_store(&s_inited, false);
        return err;
    }
    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              &wifi_event_handler, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register WIFI_EVENT failed: %s", esp_err_to_name(err));
        atomic_store(&s_inited, false);
        return err;
    }
    err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              &wifi_event_handler, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register IP_EVENT failed: %s", esp_err_to_name(err));
        atomic_store(&s_inited, false);
        return err;
    }

    s_queue = xQueueCreate(VOICE_NET_QUEUE_LENGTH, sizeof(vn_cmd_t));
    s_connect_timeout_timer = xTimerCreate("vn_conn_to",
        pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS), pdFALSE, NULL, connect_timeout_timer_cb);
    s_idle_timer = xTimerCreate("vn_idle", pdMS_TO_TICKS(WIFI_IDLE_AFTER_CONNECT_MS),
                                pdFALSE, NULL, idle_timer_cb);
    s_retry_timer = xTimerCreate("vn_retry", pdMS_TO_TICKS(WIFI_RETRY_DELAY_MS),
                                 pdFALSE, NULL, retry_timer_cb);
    if (!s_queue || !s_connect_timeout_timer || !s_idle_timer || !s_retry_timer) {
        atomic_store(&s_inited, false);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(voice_net_task, "voice_net", VOICE_NET_TASK_STACK_SIZE, NULL,
                    VOICE_NET_TASK_PRIORITY, &s_task) != pdPASS) {
        atomic_store(&s_inited, false);
        return ESP_ERR_NO_MEM;
    }

    char ssid[33] = {0};
    char password[64] = {0};
    bool enabled = false;
    if (voice_net_nvs_load(ssid, sizeof(ssid), password, sizeof(password), &enabled) == ESP_OK &&
        enabled && ssid[0] != '\0') {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
        snprintf(s_pending_password, sizeof(s_pending_password), "%s", password);
        s_pending_valid = true;
        snprintf(s_status.ssid, sizeof(s_status.ssid), "%s", ssid);
        s_status.state = NET_STATE_CONFIGURED;
        xSemaphoreGive(s_mutex);
        ESP_LOGI(TAG, "loaded credentials ssid=%s (radio off until needed)", ssid);
    } else {
        ESP_LOGI(TAG, "no Wi-Fi credentials provisioned");
    }
    ESP_LOGI(TAG, "voice_net init ok");
    return ESP_OK;
}

void voice_net_apply_credentials(const char *ssid, const char *password)
{
    if (!atomic_load(&s_inited)) return;
    const char *code = NULL;
    if (!voice_net_credentials_lengths_ok(ssid, password, &code)) {
        voice_net_report_error(code);
        return;
    }
    if (voice_net_ota_is_active()) {
        ESP_LOGW(TAG, "wifi_provision rejected: OTA active");
        voice_net_report_error("ota_active");
        return;
    }
    if (password == NULL) password = "";
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snprintf(s_pending_ssid, sizeof(s_pending_ssid), "%s", ssid);
    snprintf(s_pending_password, sizeof(s_pending_password), "%s", password);
    s_pending_valid = true;
    snprintf(s_status.ssid, sizeof(s_status.ssid), "%s", ssid);
    s_status.state = NET_STATE_CONNECTING;
    s_status.last_error[0] = '\0';
    s_status.ip[0] = '\0';
    s_status.has_rssi = false;
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "wifi_provision ssid=%s password=<redacted>", ssid);
    (void)post_cmd(VN_CMD_PUBLISH_WIFI, 0, 0, NULL);
    (void)post_cmd(VN_CMD_APPLY_CREDENTIALS, 0, 0, NULL);
}

void voice_net_clear_credentials(void)
{
    if (!atomic_load(&s_inited)) return;
    if (voice_net_ota_is_active()) {
        ESP_LOGW(TAG, "wifi_clear rejected: OTA active");
        return;
    }
    (void)post_cmd(VN_CMD_CLEAR_CREDENTIALS, 0, 0, NULL);
}

void voice_net_publish_status(void)
{
    if (!atomic_load(&s_inited)) return;
    (void)post_cmd(VN_CMD_PUBLISH_WIFI, 0, 0, NULL);
}

void voice_net_resume_if_configured(void)
{
    if (!atomic_load(&s_inited)) return;
    (void)post_cmd(VN_CMD_RESUME, 0, 0, NULL);
}

void voice_net_start_ota(const char *manifest_url)
{
    if (!atomic_load(&s_inited)) return;
    const char *url = (manifest_url != NULL && manifest_url[0] != '\0')
                      ? manifest_url : VOICE_NET_DEFAULT_MANIFEST_URL;
    if (!voice_net_https_url_valid(url)) {
        ESP_LOGW(TAG, "wifi_ota rejected: invalid manifest_url");
        voice_net_ota_set_failed("invalid_manifest_url");
        return;
    }
    if (atomic_load(&s_ota_pending) || voice_net_ota_active()) {
        ESP_LOGW(TAG, "wifi_ota ignored: OTA already active");
        return;
    }
    atomic_store(&s_ota_pending, true);
    if (!post_cmd(VN_CMD_START_OTA, 0, 0, url)) {
        atomic_store(&s_ota_pending, false);
        voice_net_ota_set_failed("queue_full");
    }
}

bool voice_net_ota_is_active(void)
{
    return atomic_load(&s_ota_pending) || voice_net_ota_active();
}

void voice_net_set_park_query(voice_net_park_query_fn cb)
{
    s_park_query = cb;
}

void voice_net_set_ota_callback(voice_net_ota_cb_t cb)
{
    s_ota_cb = cb;
}

void voice_net_on_recording_started(void)
{
    if (!atomic_load(&s_inited)) return;
    (void)post_cmd(VN_CMD_STOP_RADIO, 0, 0, NULL);
}

void voice_net_report_error(const char *code)
{
    if (!atomic_load(&s_inited) || !code) return;
    status_set_error(code);
    (void)post_cmd(VN_CMD_PUBLISH_WIFI, 0, 0, NULL);
}

void voice_net_report_ota_error(const char *code)
{
    if (!atomic_load(&s_inited) || !code) return;
    if (voice_net_ota_is_active()) return;
    voice_net_ota_set_failed(code);
}

void voice_net_get_status(char *ssid, size_t ssid_size,
                          char *ip, size_t ip_size,
                          const char **state)
{
    if (ssid && ssid_size > 0) ssid[0] = '\0';
    if (ip && ip_size > 0) ip[0] = '\0';
    if (state) *state = state_to_string(NET_STATE_DISABLED);
    if (!atomic_load(&s_inited) || !s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (ssid && ssid_size > 0) snprintf(ssid, ssid_size, "%s", s_status.ssid);
    if (ip && ip_size > 0) snprintf(ip, ip_size, "%s", s_status.ip);
    if (state) *state = state_to_string(s_status.state);
    xSemaphoreGive(s_mutex);
}
