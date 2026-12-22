#include "voice_ble.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#include "cJSON.h"
#include "control_cmd.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "power_log.h"

#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/dis/ble_svc_dis.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "voice_ble_conn_table.h"
#include "voice_ble_ota_policy.h"

static const char *TAG = "voice_ble";

// 进度回传间隔，同时是**桌面端流控的粒度**（app 的"在途窗口"必须大于它，否则双方互等死锁）。
// 2026-09-20 真机：48KB 在途窗口下传输会在 230KB 左右被对端单方面断链（设备侧看门狗证实数据本身
// 没问题、flash 也不慢）。降到 8KB 后，桌面可把在途窗口压到 ~24KB，一次只灌 ~100 个无确认包，
// 显著降低把控制器缓冲打满 / 触发对端超时的概率（代价仅每 8KB 一条状态通知，~15KB/s 下每秒 2 条）。
#define OTA_PROGRESS_NOTIFY_BYTES (8 * 1024)

static bool s_connected;
static bool s_audio_subscribed;
static bool s_state_subscribed;
// 初始状态帧串（device_info/encoder_status/gateway_status）延迟标志：SUBSCRIBE 往往在我们
// 自己发起的 MTU 交换完成之前到达，此时 att_mtu 仍是 23，235B 的 device_info 会被截断成
// 20B，桌面端解析失败 → 它的"订阅存活证明"2.5s 超时 → 走 zombie-suspect 重连风暴。
// 真机实测（网关切换后）：目标机 app 要 14-26s 才恢复；根因即此（见 P4 device_info 截断项）。
static bool s_state_burst_pending;
static esp_timer_handle_t s_state_burst_timer;
static esp_timer_handle_t s_ota_watchdog_timer;
static uint32_t s_mbuf_fail_streak;   // 连续 mbuf alloc failed 次数（用于告警节流）
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_own_addr_type;
static uint16_t s_audio_attr_handle;
static uint16_t s_state_attr_handle;
static uint16_t s_ota_state_attr_handle;
static char s_device_id[5] = "0000";
static char s_device_name[8] = VOICE_BLE_DEVICE_NAME_PREFIX "-0000";
static voice_ble_connection_cb_t s_connection_cb;
static voice_ble_peer_cb_t s_peer_cb;
static voice_ble_control_cb_t s_control_cb;
static voice_ble_state_subscribed_cb_t s_state_subscribed_cb;
static voice_ble_ota_guard_cb_t s_ota_guard_cb;
static voice_ble_ota_cb_t s_ota_cb;
static uint32_t s_adv_started_ms;
static uint32_t s_connected_ms;   // 连接建立时间戳，断连时算连接时长（辅助判 supervision timeout）

// ---- A4 入站连接表（2026-10-08，9-22 评审 A4 深修）----
// conn_table 为多链路真相；上方 s_connected / s_conn_handle / s_*_subscribed 全部是
// 「应用链路视图」镜像（见 gap_event_cb 前的 sync_app_mirrors），所有既有发送/门控点
// 零改动。断开按 handle 只清本条：重连后旧 handle 的 stale DISCONNECT 迟到不再清掉
// 新连接的订阅态（gateway-p1-ota-session-2026-09-20 复盘事故的根因）。
// 静态零值即 init。广播维持策略不变（有任一入站即停播）——OS-HID+app 双入站并存
// 的广播放开属产品决策，见 backlog A4b。
static voice_ble_conn_table_t s_conns;

typedef enum {
    CONN_ITVL_NONE,
    CONN_ITVL_FAST,
    CONN_ITVL_SLOW,
} conn_itvl_target_t;

static conn_itvl_target_t s_itvl_target;
static bool s_itvl_update_pending;
// 快档被拒后的自愈重申预算（每连接重置，见 CONN_UPDATE 处理）。
// 移植自 2.4.10 fb09bec（语音延迟五连修 #3）。
static uint8_t s_fast_reassert_count;
// 最近一次生效的连接参数缓存（conn initial / CONN_UPDATE 时刷新），
// 断连时随 reason 一起写入 NVS 供桌面端诊断（见 ble_diag_save/report）。
static uint16_t s_last_conn_itvl;
static uint16_t s_last_conn_latency;
static uint16_t s_last_conn_timeout;

// 断连诊断持久化（移植 whisper_pen 手法，根记忆 esp32-usb-jtag-runtime-log-trap：
// USB 日志抓不到运行时事件，关键数据走 NVS 持久化 + 重连后 state_tx 上报）。
// 断连即写 ble_diag/dc，state_tx 订阅成功后上报并擦除——桌面端日志无需串口
// 即可读到每次断连的 reason 与当时连接参数。
static esp_err_t send_state_json(const char *json);

static void ble_diag_save_disconnect(int reason, uint32_t conn_dur_ms)
{
    nvs_handle_t h;
    if (nvs_open("ble_diag", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char buf[112];
    snprintf(buf, sizeof(buf),
             "{\"event\":\"last_disconnect\",\"reason\":%d,\"conn_ms\":%lu,"
             "\"itvl\":%u,\"latency\":%u,\"timeout\":%u}",
             reason, (unsigned long)conn_dur_ms,
             s_last_conn_itvl, s_last_conn_latency, s_last_conn_timeout);
    nvs_set_str(h, "dc", buf);
    nvs_commit(h);
    nvs_close(h);
}

static void ble_diag_report_pending(void)
{
    nvs_handle_t h;
    char buf[112];
    size_t len = sizeof(buf);
    if (nvs_open("ble_diag", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    esp_err_t rc = nvs_get_str(h, "dc", buf, &len);
    nvs_close(h);
    if (rc != ESP_OK) {
        return;
    }
    esp_err_t send_rc = send_state_json(buf);
    ESP_LOGI(TAG, "last_disconnect reported rc=%d: %s", send_rc, buf);
    if (nvs_open("ble_diag", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "dc");
        nvs_commit(h);
        nvs_close(h);
    }
}

typedef struct {
    bool active;
    uint32_t transfer_id;
    uint32_t image_size;
    uint32_t written;
    uint32_t next_progress;
    esp_ota_handle_t handle;
    const esp_partition_t *partition;
    // 吞吐诊断（2026-09-20）：实测 OTA 吞吐仅 ~9KB/s（MTU 247 + WriteWithoutResponse 本应
    // 50–150KB/s），且传输会中途完全停住。嫌疑是 esp_ota_write 在 NimBLE 回调里同步做 flash
    // 擦写（长时间关 cache）饿死协议栈。埋点记录单次写入耗时与两次回调之间的间隔，
    // 在每次 32KB 进度日志里一并打印，用来证实/证伪。
    int64_t last_cb_us;
    int64_t write_max_us;
    int64_t gap_max_us;
    int64_t begin_us;
    int64_t last_watchdog_log_us;
} voice_ble_ota_state_t;

static voice_ble_ota_state_t s_ota;

static const ble_uuid128_t s_service_uuid =
    BLE_UUID128_INIT(0x00, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);
static const ble_uuid128_t s_audio_uuid =
    BLE_UUID128_INIT(0x01, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);
static const ble_uuid128_t s_state_uuid =
    BLE_UUID128_INIT(0x02, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);
static const ble_uuid128_t s_control_uuid =
    BLE_UUID128_INIT(0x03, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);
static const ble_uuid128_t s_ota_rx_uuid =
    BLE_UUID128_INIT(0x04, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);
static const ble_uuid128_t s_ota_state_uuid =
    BLE_UUID128_INIT(0x05, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
                     0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f);

static void start_advertising(void);
static void start_advertising_with_mode(bool fast);
static void stop_advertising(void);
static void send_state_burst(void);
static esp_err_t send_state_json(const char *json);
static struct ble_npl_callout s_adv_retry_callout;
static struct ble_npl_callout s_adv_slow_callout;
#define ADV_RETRY_DELAY_MS 1000
#define ADV_FAST_WINDOW_MS 60000
#define ADV_FAST_ITVL_MIN_MS 20
#define ADV_FAST_ITVL_MAX_MS 30
#define ADV_SLOW_ITVL_MIN_MS 100
#define ADV_SLOW_ITVL_MAX_MS 200

static void adv_retry_callout_cb(struct ble_npl_event *ev)
{
    (void)ev;
    if (!s_connected && !ble_gap_adv_active()) {
        ESP_LOGI(TAG, "advertising not active while disconnected; restarting");
        start_advertising();
    }
    // 看门狗化：周期性自查并重新武装。NimBLE preempt（配对/隐私解析列表更新，
    // ble_hs_pvcy.c）会静默停广播且失败不上报应用层（真机实测：网关模式连小米后
    // HCI 0x212，广播再无恢复，Windows/桌面端无法连接）；一次性重试盖不住。
    ble_npl_callout_reset(&s_adv_retry_callout, pdMS_TO_TICKS(ADV_RETRY_DELAY_MS));
}

static void adv_slow_callout_cb(struct ble_npl_event *ev)
{
    (void)ev;
    if (s_connected || !ble_gap_adv_active()) {
        return;
    }
    ESP_LOGI(TAG, "fast advertising window elapsed; switching to slow advertising");
    stop_advertising();
    start_advertising_with_mode(false);
}

static uint16_t read_le16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

// OTA 停摆看门狗（2026-09-20）：真机上传输会中途停住，而**设备侧看不到任何异常**——
// 因为停摆时根本没有回调被触发（没有日志可打），只能靠"没有日志"反推。
// 这个每秒一次的定时器在有传输但超过 1s 没收到新分块时主动报出 written/耗时统计，
// 把"设备在忙"与"设备根本没收到数据"分开。
static void ota_watchdog_cb(void *arg)
{
    (void)arg;
    if (!s_ota.active) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    const int64_t idle_us = now - (s_ota.last_cb_us ? s_ota.last_cb_us : s_ota.begin_us);
    if (idle_us < 1000000) {
        return;
    }
    if (now - s_ota.last_watchdog_log_us < 1000000) {
        return;
    }
    s_ota.last_watchdog_log_us = now;
    ESP_LOGW(TAG, "OTA stalled %lldms without data: written=%" PRIu32 "/%" PRIu32
             " write_max=%lldms gap_max=%lldms",
             (long long)(idle_us / 1000), s_ota.written, s_ota.image_size,
             (long long)(s_ota.write_max_us / 1000), (long long)(s_ota.gap_max_us / 1000));
}

static void ota_clear_state(void)
{
    memset(&s_ota, 0, sizeof(s_ota));
    if (s_ota_watchdog_timer) {
        (void)esp_timer_stop(s_ota_watchdog_timer);
    }
}

static esp_err_t ota_send_state_json(const char *json)
{
    if (!s_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE ||
        s_ota_state_attr_handle == 0) {
        ESP_LOGW(TAG, "ota state notification gated: connected=%d conn=%u attr=%u",
                 (int)s_connected, (unsigned)s_conn_handle,
                 (unsigned)s_ota_state_attr_handle);
        return ESP_ERR_INVALID_STATE;
    }

    const uint16_t json_len = strlen(json);
    uint8_t header[4] = {
        1,
        VOICE_BLE_OTA_TYPE_STATE,
        json_len & 0xff,
        json_len >> 8,
    };

    struct os_mbuf *om = ble_hs_mbuf_from_flat(header, sizeof(header));
    if (!om) {
        return ESP_ERR_NO_MEM;
    }

    int rc = os_mbuf_append(om, json, json_len);
    if (rc != 0) {
        os_mbuf_free_chain(om);
        return ESP_FAIL;
    }

    rc = ble_gatts_notify_custom(s_conn_handle, s_ota_state_attr_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "ota state notification failed rc=%d attr=%u json=%s", rc,
                 (unsigned)s_ota_state_attr_handle, json);
        return ESP_FAIL;
    }
    ESP_LOGD(TAG, "ota state notification sent: %s", json);
    return ESP_OK;
}

static void ota_send_error(const char *code, esp_err_t err)
{
    char json[128];
    snprintf(json, sizeof(json),
             "{\"event\":\"error\",\"code\":\"%s\",\"esp_err\":%d}",
             code, (int)err);
    (void)ota_send_state_json(json);
    if (s_ota_cb) {
        s_ota_cb(VOICE_BLE_OTA_EVENT_ERROR, s_ota.written, s_ota.image_size);
    }
    voice_ble_request_slow_interval();
}

// A6：终局错误统一 abort + 清状态——原实现发完 error 后 s_ota.active 残留，
// voice_ble_ota_is_active() 恒真 → 录音/关机被永久拒绝（评审「一次 OTA 报错后
// 永久拒绝录音/关机」）。仅用于本传输已失步/不可续的错误；not_active 与
// transfer 不匹配（D7）不得走此路径——那可能属于另一条在飞传输。
static void ota_fail_terminal(const char *code, esp_err_t err)
{
    ota_send_error(code, err);
    if (s_ota.active) {
        (void)esp_ota_abort(s_ota.handle);
        ota_clear_state();
        ESP_LOGW(TAG, "OTA %s: transfer aborted, state cleared (A6)", code);
    }
}

// ---------------------------------------------------------------------------
// 运行时主页图标接收会话（Windows 托盘「更换设备图标」，协议见 protocol.md
// home_icon_* 章节）。数据面在 ota_rx：会话激活期间裸二进制分块直达 SPIRAM
// 缓冲（见 ota_access_cb 顶部的旁路路由）；控制面 begin/end/reset 走 control_rx
// JSON → main.c → voice_ble_home_icon_*。结果回执统一走 state_tx。
#define HOME_ICON_MAX_SIZE (64 * 1024)
#define HOME_ICON_TIMEOUT_MS 15000

typedef struct {
    bool active;
    uint8_t *buf;   // SPIRAM（heap_caps_malloc）
    uint32_t size;  // begin 声明的 blob 总长
    uint32_t written;
} home_icon_state_t;

static home_icon_state_t s_icon;
static esp_timer_handle_t s_icon_timeout_timer;
static voice_ble_icon_apply_cb_t s_icon_apply_cb;
static voice_ble_icon_reset_cb_t s_icon_reset_cb;

static void home_icon_send_status(const char *result)
{
    char json[64];
    snprintf(json, sizeof(json),
             "{\"event\":\"home_icon_status\",\"result\":\"%s\"}", result);
    (void)send_state_json(json);
}

static void home_icon_cleanup(void)
{
    if (s_icon.buf) {
        free(s_icon.buf);
    }
    memset(&s_icon, 0, sizeof(s_icon));
    if (s_icon_timeout_timer) {
        (void)esp_timer_stop(s_icon_timeout_timer);
    }
}

static void home_icon_timeout_cb(void *arg)
{
    (void)arg;
    if (!s_icon.active) {
        return;
    }
    ESP_LOGW(TAG, "home_icon transfer timeout: written=%" PRIu32 "/%" PRIu32,
             s_icon.written, s_icon.size);
    home_icon_cleanup();
    home_icon_send_status("timeout");
    voice_ble_request_slow_interval();
}

bool voice_ble_home_icon_is_active(void)
{
    return s_icon.active;
}

esp_err_t voice_ble_home_icon_begin(uint32_t size)
{
    if (size == 0 || size > HOME_ICON_MAX_SIZE) {
        ESP_LOGW(TAG, "home_icon begin rejected: size=%" PRIu32, size);
        home_icon_send_status("size");
        return ESP_ERR_INVALID_SIZE;
    }
    if (s_ota.active || s_icon.active || (s_ota_guard_cb && s_ota_guard_cb())) {
        home_icon_send_status("busy");
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t *buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!buf) {
        ESP_LOGW(TAG, "home_icon begin: SPIRAM alloc %" PRIu32 " failed", size);
        home_icon_send_status("io");
        return ESP_ERR_NO_MEM;
    }
    s_icon.active = true;
    s_icon.buf = buf;
    s_icon.size = size;
    s_icon.written = 0;
    if (s_icon_timeout_timer) {
        (void)esp_timer_start_once(s_icon_timeout_timer,
                                   HOME_ICON_TIMEOUT_MS * 1000);
    }
    ESP_LOGI(TAG, "home_icon begin size=%" PRIu32, size);
    return ESP_OK;
}

// icon 会话激活期间 ota_rx 写入的数据面路径（ota_access_cb 顶部旁路调用）。
static int home_icon_write_chunk(const uint8_t *data, uint16_t len)
{
    if ((uint64_t)s_icon.written + len > s_icon.size) {
        ESP_LOGW(TAG, "home_icon overflow: written=%" PRIu32 " + %u > %" PRIu32,
                 s_icon.written, (unsigned)len, s_icon.size);
        home_icon_cleanup();
        home_icon_send_status("size");
        voice_ble_request_slow_interval();
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    memcpy(s_icon.buf + s_icon.written, data, len);
    s_icon.written += (uint32_t)len;
    if (s_icon_timeout_timer) {
        (void)esp_timer_start_once(s_icon_timeout_timer,
                                   HOME_ICON_TIMEOUT_MS * 1000);
    }
    return 0;
}

esp_err_t voice_ble_home_icon_end(uint32_t crc32)
{
    if (!s_icon.active) {
        home_icon_send_status("busy");
        return ESP_ERR_INVALID_STATE;
    }
    // 先停超时定时器：end 与超时回调可能并发（不同任务），防止 apply 执行中
    // 缓冲被 timeout 侧释放。
    if (s_icon_timeout_timer) {
        (void)esp_timer_stop(s_icon_timeout_timer);
    }
    if (s_icon.written != s_icon.size) {
        ESP_LOGW(TAG, "home_icon short transfer: written=%" PRIu32 "/%" PRIu32,
                 s_icon.written, s_icon.size);
        home_icon_cleanup();
        home_icon_send_status("size");
        voice_ble_request_slow_interval();
        return ESP_ERR_INVALID_SIZE;
    }
    const uint32_t crc_actual = esp_rom_crc32_le(0, s_icon.buf, s_icon.size);
    if (crc_actual != crc32) {
        ESP_LOGW(TAG, "home_icon crc mismatch: expect=%" PRIu32 " actual=%" PRIu32,
                 crc32, crc_actual);
        home_icon_cleanup();
        home_icon_send_status("crc");
        voice_ble_request_slow_interval();
        return ESP_ERR_INVALID_CRC;
    }
    // 应用回调（SPIFFS 写 + LVGL 换图）在 host 任务内同步执行，完成前保持会话
    // 占用防止并发 begin；返回后统一清理并回执。
    const esp_err_t apply_err =
        s_icon_apply_cb ? s_icon_apply_cb(s_icon.buf, s_icon.size) : ESP_FAIL;
    const uint32_t applied_size = s_icon.size;
    home_icon_cleanup();
    home_icon_send_status(apply_err == ESP_OK ? "ok" : "io");
    ESP_LOGI(TAG, "home_icon applied: size=%" PRIu32 " err=%d", applied_size,
             (int)apply_err);
    voice_ble_request_slow_interval();
    return apply_err;
}

esp_err_t voice_ble_home_icon_reset(void)
{
    if (s_icon.active) {
        ESP_LOGI(TAG, "home_icon reset during transfer: dropping session");
        home_icon_cleanup();
    }
    const esp_err_t err =
        s_icon_reset_cb ? s_icon_reset_cb() : ESP_FAIL;
    home_icon_send_status(err == ESP_OK ? "ok" : "io");
    return err;
}

void voice_ble_set_icon_callbacks(voice_ble_icon_apply_cb_t apply,
                                  voice_ble_icon_reset_cb_t reset)
{
    s_icon_apply_cb = apply;
    s_icon_reset_cb = reset;
}

static int ota_begin(uint32_t transfer_id, uint32_t image_size)
{
    if (s_icon.active) {
        // icon 会话独占 ota_rx 数据面，此时拒绝 OTA 开账（互斥语义与 protocol.md 一致）
        ESP_LOGW(TAG, "OTA begin rejected: home_icon transfer active");
        ota_send_error("busy", ESP_ERR_INVALID_STATE);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (s_ota_guard_cb && s_ota_guard_cb()) {
        ESP_LOGW(TAG, "OTA begin rejected: another OTA is active");
        ota_send_error("busy", ESP_ERR_INVALID_STATE);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (s_ota.active) {
        (void)esp_ota_abort(s_ota.handle);
        ota_clear_state();
    }

    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    if (!partition) {
        ota_send_error("no_partition", ESP_ERR_NOT_FOUND);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (image_size == 0 || image_size > partition->size) {
        ota_send_error("bad_size", ESP_ERR_INVALID_SIZE);
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(partition, image_size, &handle);
    if (err != ESP_OK) {
        ota_send_error("begin_failed", err);
        return BLE_ATT_ERR_UNLIKELY;
    }

    s_ota.active = true;
    s_ota.transfer_id = transfer_id;
    s_ota.image_size = image_size;
    s_ota.written = 0;
    s_ota.next_progress = OTA_PROGRESS_NOTIFY_BYTES;
    s_ota.last_cb_us = 0;
    s_ota.write_max_us = 0;
    s_ota.gap_max_us = 0;
    s_ota.begin_us = esp_timer_get_time();
    s_ota.last_watchdog_log_us = 0;
    if (s_ota_watchdog_timer) {
        (void)esp_timer_start_periodic(s_ota_watchdog_timer, 1000 * 1000);
    }
    s_ota.handle = handle;
    s_ota.partition = partition;

    voice_ble_request_fast_interval();

    char json[160];
    snprintf(json, sizeof(json),
             "{\"event\":\"ready\",\"transfer_id\":%" PRIu32
             ",\"size\":%" PRIu32 ",\"partition\":\"%s\"}",
             transfer_id, image_size, partition->label);
    (void)ota_send_state_json(json);
    if (s_ota_cb) {
        s_ota_cb(VOICE_BLE_OTA_EVENT_BEGIN, 0, image_size);
    }
    ESP_LOGI(TAG, "OTA begin transfer=%" PRIu32 " size=%" PRIu32 " partition=%s",
             transfer_id, image_size, partition->label);
    return 0;
}

static int ota_write_data(uint32_t transfer_id, uint32_t offset,
                          const uint8_t *payload, uint16_t payload_len)
{
    if (!s_ota.active || transfer_id != s_ota.transfer_id) {
        ota_send_error("not_active", ESP_ERR_INVALID_STATE);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (offset != s_ota.written ||
        payload_len == 0 ||
        s_ota.written + payload_len > s_ota.image_size) {
        // A6：偏移失步即终局（桌面端不会回退重排），清状态避免 active 残留。
        ota_fail_terminal("bad_offset", ESP_ERR_INVALID_ARG);
        return BLE_ATT_ERR_INVALID_OFFSET;
    }

    const int64_t cb_enter_us = esp_timer_get_time();
    if (s_ota.last_cb_us != 0) {
        const int64_t gap = cb_enter_us - s_ota.last_cb_us;
        if (gap > s_ota.gap_max_us) s_ota.gap_max_us = gap;
    }
    s_ota.last_cb_us = cb_enter_us;

    esp_err_t err = esp_ota_write(s_ota.handle, payload, payload_len);
    const int64_t write_us = esp_timer_get_time() - cb_enter_us;
    if (write_us > s_ota.write_max_us) s_ota.write_max_us = write_us;
    if (err != ESP_OK) {
        // A6：闪存写失败不可续传，终局清理（否则 active 残留永久锁死录音/关机）。
        ota_fail_terminal("write_failed", err);
        return BLE_ATT_ERR_UNLIKELY;
    }

    s_ota.written += payload_len;
    ESP_LOGD(TAG, "OTA write offset=%" PRIu32 " len=%u total=%" PRIu32 "/%" PRIu32,
             offset, payload_len, s_ota.written, s_ota.image_size);
    if (s_ota.written >= s_ota.next_progress || s_ota.written == s_ota.image_size) {
        char json[128];
        snprintf(json, sizeof(json),
                 "{\"event\":\"progress\",\"transfer_id\":%" PRIu32
                 ",\"written\":%" PRIu32 ",\"size\":%" PRIu32 "}",
                 s_ota.transfer_id, s_ota.written, s_ota.image_size);
        (void)ota_send_state_json(json);
        if (s_ota_cb) {
            s_ota_cb(VOICE_BLE_OTA_EVENT_PROGRESS, s_ota.written, s_ota.image_size);
        }
        ESP_LOGI(TAG, "OTA progress %" PRIu32 "/%" PRIu32 " (%d%%) write_max=%lldms gap_max=%lldms",
                 s_ota.written, s_ota.image_size,
                 (int)(s_ota.written * 100 / s_ota.image_size),
                 (long long)(s_ota.write_max_us / 1000), (long long)(s_ota.gap_max_us / 1000));
        while (s_ota.written >= s_ota.next_progress) {
            s_ota.next_progress += OTA_PROGRESS_NOTIFY_BYTES;
        }
    }

    return 0;
}

static int ota_finish(uint32_t transfer_id, uint32_t image_size)
{
    if (!s_ota.active || transfer_id != s_ota.transfer_id) {
        ota_send_error("not_active", ESP_ERR_INVALID_STATE);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (image_size != s_ota.image_size || s_ota.written != s_ota.image_size) {
        // A6：END 已到且长度不符 = 终局（桌面端不会再补数据），清状态。
        ota_fail_terminal("incomplete", ESP_ERR_INVALID_SIZE);
        return BLE_ATT_ERR_UNLIKELY;
    }

    esp_err_t err = esp_ota_end(s_ota.handle);
    if (err != ESP_OK) {
        ota_clear_state();
        ota_send_error("end_failed", err);
        return BLE_ATT_ERR_UNLIKELY;
    }

    err = esp_ota_set_boot_partition(s_ota.partition);
    if (err != ESP_OK) {
        ota_clear_state();
        ota_send_error("set_boot_failed", err);
        return BLE_ATT_ERR_UNLIKELY;
    }

    char json[128];
    snprintf(json, sizeof(json),
             "{\"event\":\"done\",\"transfer_id\":%" PRIu32 ",\"reboot_ms\":500}",
             transfer_id);
    (void)ota_send_state_json(json);
    if (s_ota_cb) {
        s_ota_cb(VOICE_BLE_OTA_EVENT_DONE, s_ota.written, s_ota.image_size);
    }
    ESP_LOGI(TAG, "OTA complete transfer=%" PRIu32 ", rebooting", transfer_id);
    ota_clear_state();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return 0;
}

static int ota_abort(uint32_t transfer_id)
{
    // D7：id 不匹配且有活动传输 → **拒绝**（返回错误、不清理、不发帧）。原实现跳过
    // esp_ota_abort 却照旧 ota_clear_state() + 发 aborted + ABORT 回调：进行中的
    // 传输被悄悄废掉而 esp_ota_handle 泄漏，桌面端还拿到假 aborted 帧误判已中止。
    if (!voice_ble_ota_abort_allowed(s_ota.active, transfer_id, s_ota.transfer_id)) {
        ESP_LOGW(TAG,
                 "OTA abort rejected (transfer mismatch): incoming=%" PRIu32
                 " active=%" PRIu32 " -- keeping in-flight transfer",
                 transfer_id, s_ota.transfer_id);
        ota_send_error("transfer_mismatch", ESP_ERR_INVALID_STATE);
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (s_ota.active) {
        (void)esp_ota_abort(s_ota.handle);
        ESP_LOGI(TAG, "OTA aborted transfer=%" PRIu32, transfer_id);
    }
    ota_clear_state();
    (void)ota_send_state_json("{\"event\":\"aborted\"}");
    if (s_ota_cb) {
        s_ota_cb(VOICE_BLE_OTA_EVENT_ABORT, 0, 0);
    }
    voice_ble_request_slow_interval();
    return 0;
}

static int ota_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    // 运行时主页图标会话激活期间，ota_rx 被 icon 数据面独占：写入整包旁路进
    // SPIRAM 缓冲，不做 OTA 帧解析（桌面端不会在换图标时并发启动 OTA）。
    if (s_icon.active) {
        const uint16_t raw_len = OS_MBUF_PKTLEN(ctxt->om);
        uint8_t chunk[512];
        if (raw_len == 0 || raw_len > sizeof(chunk)) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        if (ble_hs_mbuf_to_flat(ctxt->om, chunk, raw_len, NULL) != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        return home_icon_write_chunk(chunk, raw_len);
    }

    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len < 4) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    uint8_t *buffer = malloc(len);
    if (!buffer) {
        ota_send_error("no_mem", ESP_ERR_NO_MEM);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    int rc = ble_hs_mbuf_to_flat(ctxt->om, buffer, len, NULL);
    if (rc != 0) {
        free(buffer);
        return BLE_ATT_ERR_UNLIKELY;
    }

    const uint8_t version = buffer[0];
    const uint8_t type = buffer[1];
    const uint16_t header_len = read_le16(&buffer[2]);
    if (version != 1 || header_len > len) {
        free(buffer);
        return BLE_ATT_ERR_UNLIKELY;
    }

    switch (type) {
    case VOICE_BLE_OTA_TYPE_BEGIN:
        if (header_len != 12) {
            rc = BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            break;
        }
        rc = ota_begin(read_le32(&buffer[8]), read_le32(&buffer[4]));
        break;
    case VOICE_BLE_OTA_TYPE_DATA:
        if (header_len != 12) {
            rc = BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            break;
        }
        rc = ota_write_data(read_le32(&buffer[4]), read_le32(&buffer[8]),
                            &buffer[header_len], len - header_len);
        break;
    case VOICE_BLE_OTA_TYPE_END:
        if (header_len != 12) {
            rc = BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            break;
        }
        rc = ota_finish(read_le32(&buffer[4]), read_le32(&buffer[8]));
        break;
    case VOICE_BLE_OTA_TYPE_ABORT:
        if (header_len != 8) {
            rc = BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            break;
        }
        rc = ota_abort(read_le32(&buffer[4]));
        break;
    default:
        rc = BLE_ATT_ERR_UNLIKELY;
        break;
    }

    free(buffer);
    return rc;
}

// ---------------------------------------------------------------------------
// power_log 导出命令族（control_rx -> state_tx 分片，协议见 Doc/Ref/protocol.md）
//
// 请求：{"power_log":{"cmd":"dump","offset":N,"max":M}} /
//       {"power_log":{"cmd":"clear"}} /
//       {"power_log":{"cmd":"time_anchor","epoch":S}}
// 响应（state_tx 分片）：{"power_log":{"seq":n,"offset":o,"total":T,
//       "eof":0|1,"data":"<base64>"}}，单片原始数据 <=160 字节。
//
// dump 是一次性流式会话：从 offset 开始按固定间隔逐片自动上报到 EOF，
// total 为会话开始时 power_log_size() 快照。断连/clear/新 dump 命令都会
// 终止当前会话。全部状态只在 NimBLE host 任务上下文访问（control 回调与
// callout 都跑在默认事件队列），无需加锁。
// ---------------------------------------------------------------------------

#define POWER_LOG_CHUNK_RAW_MAX 160      // 单片原始数据上限（协议约束）
#define POWER_LOG_DUMP_INTERVAL_MS 30    // 片间固定间隔（流控）
#define POWER_LOG_DUMP_FAIL_STREAK_MAX 100  // 连续发送失败 ~3s 后放弃会话

typedef struct {
    bool active;
    uint32_t offset;       // 下一片起始偏移
    uint32_t total;        // 会话开始时 power_log_size() 快照
    uint32_t seq;
    uint16_t chunk_raw;    // 每片原始字节数（<=160，按 ATT MTU 钳制）
    uint32_t fail_streak;
} power_log_dump_state_t;

static power_log_dump_state_t s_plog_dump;
static struct ble_npl_callout s_plog_dump_callout;

static const char s_b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// 标准 base64 编码。返回编码后长度（不含 NUL），输出缓冲不足时返回 0。
static size_t base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_size)
{
    const size_t needed = ((in_len + 2) / 3) * 4;
    if (out_size < needed + 1) {
        return 0;
    }
    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 3) {
        const size_t remain = in_len - i;
        uint32_t v = (uint32_t)in[i] << 16;
        if (remain > 1) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (remain > 2) {
            v |= in[i + 2];
        }
        out[o++] = s_b64_alphabet[(v >> 18) & 0x3f];
        out[o++] = s_b64_alphabet[(v >> 12) & 0x3f];
        out[o++] = remain > 1 ? s_b64_alphabet[(v >> 6) & 0x3f] : '=';
        out[o++] = remain > 2 ? s_b64_alphabet[v & 0x3f] : '=';
    }
    out[o] = '\0';
    return o;
}

static void power_log_dump_abort(const char *reason)
{
    if (!s_plog_dump.active) {
        return;
    }
    s_plog_dump.active = false;
    ble_npl_callout_stop(&s_plog_dump_callout);
    ESP_LOGW(TAG, "power_log dump aborted: %s (sent=%" PRIu32 "/%" PRIu32 ")",
             reason, s_plog_dump.offset, s_plog_dump.total);
    if (s_connected && !s_ota.active) {
        (void)voice_ble_request_slow_interval();
    }
}

static void power_log_dump_send_next(void)
{
    if (!s_plog_dump.active) {
        return;
    }
    if (!s_connected || !s_state_subscribed ||
        s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        power_log_dump_abort("link down");
        return;
    }

    uint8_t raw[POWER_LOG_CHUNK_RAW_MAX];
    const size_t remaining = s_plog_dump.total - s_plog_dump.offset;  // offset<=total 不变式
    const size_t want = MIN(remaining, (size_t)s_plog_dump.chunk_raw);
    size_t got = want > 0 ? power_log_read(s_plog_dump.offset, raw, want) : 0;
    if (got > want) {
        got = want;  // 防御性截断
    }
    // 读到比请求少说明日志在会话期间被收缩（如并发 clear），按 EOF 收尾，
    // 避免 got==0 时空片死循环。
    const int eof = (got < want ||
                     s_plog_dump.offset + got >= s_plog_dump.total) ? 1 : 0;
    if (got < want) {
        // A20：短读收尾是有意的（并发 clear），但 FS 读故障同样表现为短读——
        // 原先零日志、两种原因不可分辨，导出静默截断不可观测。
        ESP_LOGW(TAG, "power_log dump short read got=%u want=%u offset=%" PRIu32
                 " total=%" PRIu32 " (treated as EOF)",
                 (unsigned)got, (unsigned)want, s_plog_dump.offset, s_plog_dump.total);
    }

    char b64[((POWER_LOG_CHUNK_RAW_MAX + 2) / 3) * 4 + 1];
    (void)base64_encode(raw, got, b64, sizeof(b64));

    char json[384];
    snprintf(json, sizeof(json),
             "{\"power_log\":{\"seq\":%" PRIu32 ",\"offset\":%" PRIu32
             ",\"total\":%" PRIu32 ",\"eof\":%d,\"data\":\"%s\"}}",
             s_plog_dump.seq, s_plog_dump.offset, s_plog_dump.total, eof, b64);

    esp_err_t err = send_state_json(json);
    if (err != ESP_OK) {
        // mbuf 瞬时耗尽等失败：保持 offset/seq，下一 tick 重发本片。
        s_plog_dump.fail_streak++;
        if (s_plog_dump.fail_streak > POWER_LOG_DUMP_FAIL_STREAK_MAX) {
            power_log_dump_abort("tx stalled");
            return;
        }
    } else {
        if (s_plog_dump.fail_streak > 0) {
            ESP_LOGI(TAG, "power_log dump tx recovered after %" PRIu32 " failures",
                     s_plog_dump.fail_streak);
            s_plog_dump.fail_streak = 0;
        }
        s_plog_dump.seq++;
        s_plog_dump.offset += (uint32_t)got;
        if (eof) {
            s_plog_dump.active = false;
            ESP_LOGI(TAG, "power_log dump done total=%" PRIu32, s_plog_dump.total);
            if (!s_ota.active) {
                (void)voice_ble_request_slow_interval();
            }
            return;
        }
    }
    ble_npl_callout_reset(&s_plog_dump_callout, pdMS_TO_TICKS(POWER_LOG_DUMP_INTERVAL_MS));
}

static void power_log_dump_callout_cb(struct ble_npl_event *ev)
{
    (void)ev;
    power_log_dump_send_next();
}

static void power_log_dump_start(uint32_t offset, uint32_t max_bytes)
{
    if (!s_connected || !s_state_subscribed ||
        s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGW(TAG, "power_log dump rejected: connected=%d state_sub=%d",
                 s_connected, s_state_subscribed);
        return;
    }
    power_log_dump_abort("restarted by new dump request");

    const uint32_t total = (uint32_t)power_log_size();
    if (offset > total) {
        offset = total;  // 越界 offset：直接回单片 eof 空 data
    }
    size_t chunk = max_bytes > 0 ? MIN((size_t)max_bytes, (size_t)POWER_LOG_CHUNK_RAW_MAX)
                                 : (size_t)POWER_LOG_CHUNK_RAW_MAX;
    // 按当前 ATT MTU 钳制片长：JSON 固定开销 ~100B + 4B state 帧头 + 3B ATT 头 + 余量，
    // 避免 MTU 较小的 central 下整片被 BLE_HS_EMSGSIZE 静默丢弃。
    const uint16_t mtu = ble_att_mtu(s_conn_handle);
    int b64_budget = (int)mtu - 3 - 4 - 100 - 16;
    if (b64_budget < 16) {
        b64_budget = 16;
    }
    size_t raw_cap = ((size_t)b64_budget / 4) * 3;
    if (raw_cap < 12) {
        raw_cap = 12;
    }
    chunk = MIN(chunk, raw_cap);

    s_plog_dump.active = true;
    s_plog_dump.offset = offset;
    s_plog_dump.total = total;
    s_plog_dump.seq = 0;
    s_plog_dump.chunk_raw = (uint16_t)chunk;
    s_plog_dump.fail_streak = 0;

    // 与 OTA 相同惯例：批量传输期间请求快连接间隔，结束后恢复。
    (void)voice_ble_request_fast_interval();
    ESP_LOGI(TAG, "power_log dump start offset=%" PRIu32 " total=%" PRIu32
             " chunk=%u mtu=%u", offset, total, (unsigned)chunk, (unsigned)mtu);
    ble_npl_callout_reset(&s_plog_dump_callout, pdMS_TO_TICKS(1));
}

static void handle_power_log_control(const char *json)
{
    // 0.1 契约 reader：power_log 族解析与 main 共用 control_cmd（纯逻辑，宿主可测）。
    control_cmd_t cmd;
    if (!control_cmd_parse(json, &cmd)) {
        ESP_LOGW(TAG, "power_log control json parse failed");
        return;
    }
    switch (cmd.kind) {
    case CONTROL_CMD_POWER_LOG_DUMP:
        power_log_dump_start((uint32_t)cmd.value, cmd.uvalue);
        break;
    case CONTROL_CMD_POWER_LOG_CLEAR:
        power_log_dump_abort("cleared");
        power_log_clear();
        ESP_LOGI(TAG, "power_log cleared");
        (void)send_state_json("{\"power_log\":{\"cmd\":\"clear\",\"ok\":true}}");
        break;
    case CONTROL_CMD_POWER_LOG_TIME_ANCHOR:
        if (cmd.has_number && cmd.value > 0) {
            power_log_set_time_anchor((uint32_t)cmd.value);
            ESP_LOGI(TAG, "power_log time anchor epoch=%" PRIu32, (uint32_t)cmd.value);
        } else {
            ESP_LOGW(TAG, "power_log time_anchor missing epoch field");
        }
        break;
    case CONTROL_CMD_POWER_LOG_UNKNOWN:
        ESP_LOGW(TAG, "unknown power_log cmd: %s", cmd.str1);
        break;
    default:
        // power_log 键存在但缺 cmd：原实现静默 return，此处等价静默。
        break;
    }
}

static int control_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                             struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    char buffer[512] = {0};
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    // A14：超缓冲的控制写**拒绝**而非静默截断——截断出的半截 JSON 必 parse 失败，
    // 只会无信号整帧丢（原实现）。桌面端已按 244B 预算发送（protocol.md ui_state），
    // 正常帧永不到此；到此即为异常，给 ATT 错误让发送端可见。
    if (len >= sizeof(buffer)) {
        ESP_LOGW(TAG, "control write %uB exceeds buffer %u, rejected",
                 (unsigned)len, (unsigned)sizeof(buffer));
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    int rc = ble_hs_mbuf_to_flat(ctxt->om, buffer, len, NULL);
    if (rc != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    ESP_LOGD(TAG, "control %s", buffer);
    // power_log 命令族由 voice_ble 内部处理（日志导出不经过应用层状态机）；
    // 之后仍按原路径转发给应用层，main 的控制解析不含 "power_log" 键会忽略它。
    if (strstr(buffer, "\"power_log\"") != NULL) {
        handle_power_log_control(buffer);
    }
    if (s_control_cb) {
        s_control_cb(buffer);
    }
    return 0;
}

static int notify_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)ctxt;
    (void)arg;
    return 0;
}

// 额外 GATT 服务注入（gateway HOGP 等，见 voice_ble.h 注释）
static voice_ble_extra_svcs_fn_t s_extra_svcs;
void voice_ble_set_extra_svcs(voice_ble_extra_svcs_fn_t fn) { s_extra_svcs = fn; }

static const struct ble_gatt_svc_def s_gatt_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_service_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_audio_uuid.u,
                .access_cb = notify_access_cb,
                .val_handle = &s_audio_attr_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {
                .uuid = &s_state_uuid.u,
                .access_cb = notify_access_cb,
                .val_handle = &s_state_attr_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {
                .uuid = &s_control_uuid.u,
                .access_cb = control_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = &s_ota_rx_uuid.u,
                .access_cb = ota_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = &s_ota_state_uuid.u,
                .access_cb = notify_access_cb,
                .val_handle = &s_ota_state_attr_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {0},
};

// 应用链路 = 已订阅 state/audio 特征的入站连接（OS-HID 中央只订 HID 服务，不入选）。
static uint16_t derive_app_handle(void)
{
    return voice_ble_conn_table_app_handle(&s_conns);
}

// 表 → 镜像同步：send/门控仍读旧单值，语义收敛为「应用链路」。
static void sync_app_mirrors(void)
{
    const uint16_t app = derive_app_handle();
    s_conn_handle = app;
    if (app == BLE_HS_CONN_HANDLE_NONE) {
        s_audio_subscribed = false;
        s_state_subscribed = false;
        return;
    }
    const voice_ble_conn_t *e = voice_ble_conn_table_find(&s_conns, app);
    s_audio_subscribed = e && e->audio_sub;
    s_state_subscribed = e && e->state_sub;
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            const uint16_t conn = event->connect.conn_handle;
            if (!voice_ble_conn_table_add(&s_conns, conn, esp_log_timestamp(), NULL)) {
                ESP_LOGW(TAG, "conn table full; handle=%u left untracked", conn);
            }
            s_connected = voice_ble_conn_table_count(&s_conns) > 0;
            // 不再无条件清订阅镜像：旧链路尚未断连时其订阅态仍有效（stale 断连场景）。
            sync_app_mirrors();
            uint32_t connected_ms = esp_log_timestamp();
            s_connected_ms = connected_ms;
            ESP_LOGI(TAG, "connected handle=%u ts=%" PRIu32 " since_adv=%" PRIu32 "ms links=%d",
                     conn, connected_ms, connected_ms - s_adv_started_ms,
                     voice_ble_conn_table_count(&s_conns));
            stop_advertising();
            // Some BLE centrals (notably WinRT on Windows) do not always
            // initiate the ATT MTU exchange themselves. Without it the MTU
            // stays at the BLE default of 23 bytes, which means our state
            // notifications (~170+ bytes including device_info) get dropped
            // by NimBLE with BLE_HS_EMSGSIZE before they ever reach the
            // peer. Initiate the exchange from our side as a defensive
            // measure so the link is usable for both audio and state.
            {
                struct ble_gap_conn_desc desc;
                int desc_rc = ble_gap_conn_find(conn, &desc);
                if (desc_rc == 0) {
                    ESP_LOGI(TAG, "conn initial: interval=%u latency=%u timeout=%u",
                             desc.conn_itvl, desc.conn_latency, desc.supervision_timeout);
                    s_last_conn_itvl = desc.conn_itvl;
                    s_last_conn_latency = desc.conn_latency;
                    s_last_conn_timeout = desc.supervision_timeout;
                    // 对端身份上报（网关目标表用）：identity address 在 bond 生命周期内稳定，
                    // 即便 Windows 用 RPA 轮换地址也能命中同一目标。
                    if (s_peer_cb) {
                        s_peer_cb(true, desc.peer_id_addr.val, desc.peer_id_addr.type);
                    }
                }
                int mtu_rc = ble_gattc_exchange_mtu(conn, NULL, NULL);
                if (mtu_rc != 0 && mtu_rc != BLE_HS_EALREADY) {
                    ESP_LOGW(TAG, "mtu exchange request failed rc=%d", mtu_rc);
                }
                // 音频帧（~116 字节）以 25fps 上报，1M PHY 下每 connection event
                // 可发数据量有限，链路吞吐不足会导致 host mbuf 队列堆积、丢帧。
                // LL 层 2M PHY 已启用（CONFIG_BT_NIMBLE_LL_CFG_FEAT_LE_2M_PHY），
                // 这里在连接建立时请求 2M PHY 把链路吞吐翻倍。mask 同时含 1M，
                // central 不支持 2M 时自动回退，零兼容风险。PHY 更新异步完成，
                // 结果由 BLE_GAP_EVENT_PHY_UPDATE_COMPLETE 回报。
                int phy_rc = ble_gap_set_prefered_le_phy(
                    conn,
                    BLE_GAP_LE_PHY_2M_MASK | BLE_GAP_LE_PHY_1M_MASK,
                    BLE_GAP_LE_PHY_2M_MASK | BLE_GAP_LE_PHY_1M_MASK,
                    0);
                if (phy_rc != 0 && phy_rc != BLE_HS_EALREADY) {
                    ESP_LOGW(TAG, "request 2M phy failed rc=%d", phy_rc);
                }
                s_fast_reassert_count = 0;
                (void)voice_ble_request_fast_interval();
            }
            if (s_connection_cb) {
                s_connection_cb(true);
            }
        } else {
            ESP_LOGW(TAG, "connect failed status=%d", event->connect.status);
            start_advertising();
            if (s_connection_cb) {
                s_connection_cb(false);
            }
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT: {
        // IDF v5.5.1 的 BLE_GAP_EVENT_DISCONNECT 不携带 conn_handle（编译实测：
        // 'struct <anonymous> has no member conn_handle'）。反查法：事件时点 NimBLE
        // 已把断开的连接从 GAP 连接集移除，表内已 find 不到的条目即本次断开的链路；
        // 其他存活 handle 仍可 find。stale 断连（重连后旧 handle 迟到）因此只清它自己。
        uint16_t dead[VOICE_BLE_CONN_MAX];
        int dead_count = 0;
        for (int i = 0; i < VOICE_BLE_CONN_MAX; ++i) {
            const voice_ble_conn_t *e = &s_conns.entries[i];
            struct ble_gap_conn_desc probe;
            if (e->used && ble_gap_conn_find(e->handle, &probe) != 0) {
                dead[dead_count++] = e->handle;
            }
        }
        if (dead_count == 0) {
            // 表内全部仍可 find（事件与查询竞态 / 未知 handle）：不动状态，绝不误清。
            ESP_LOGW(TAG, "disconnect event but no tracked handle gone; state untouched");
            return 0;
        }
        bool was_app = false;
        bool last = false;
        for (int d = 0; d < dead_count; ++d) {
            const uint16_t conn = dead[d];
            const bool conn_was_app = (conn == s_conn_handle);
            was_app = was_app || conn_was_app;
            voice_ble_conn_t *found = voice_ble_conn_table_find(&s_conns, conn);
            voice_ble_conn_t removed = {0};
            if (found) {
                removed = *found;
            }
            voice_ble_conn_table_remove(&s_conns, conn, &last);
            ESP_LOGI(TAG,
                     "disconnected handle=%u reason=%d dur=%" PRIu32 "ms was_app=%d links=%d",
                     conn, event->disconnect.reason,
                     esp_log_timestamp() - removed.connected_ms,
                     conn_was_app ? 1 : 0, voice_ble_conn_table_count(&s_conns));
            if (conn_was_app) {
                // 断连诊断（本地）：应用链路断开即持久化 reason 与当时连接参数，
                // state_tx 订阅成功后上报并擦除，桌面端免串口可读。
                ble_diag_save_disconnect(event->disconnect.reason,
                                         esp_log_timestamp() - removed.connected_ms);
            }
        }
        s_connected = voice_ble_conn_table_count(&s_conns) > 0;
        if (was_app) {
            // 只有应用链路断开才中止与它绑定的会话资源（OTA/状态突发/间隔/功耗日志）。
            if (s_ota.active) {
                (void)esp_ota_abort(s_ota.handle);
                ota_clear_state();
                if (s_ota_cb) {
                    s_ota_cb(VOICE_BLE_OTA_EVENT_ABORT, 0, 0);
                }
                ESP_LOGI(TAG, "OTA aborted after app link disconnect");
            }
            if (s_icon.active) {
                home_icon_cleanup();
                ESP_LOGI(TAG, "home_icon transfer dropped after app link disconnect");
            }
            s_mbuf_fail_streak = 0;
            s_state_burst_pending = false;
            if (s_state_burst_timer) {
                (void)esp_timer_stop(s_state_burst_timer);
            }
            s_itvl_target = CONN_ITVL_NONE;
            s_itvl_update_pending = false;
            power_log_dump_abort("disconnect");
        }
        sync_app_mirrors();
        if (last) {
            // 归零才发 false：单值消费方（main / gateway_targets current_peer、显示层）
            // 的语义是「还有没有对端」，多链路下中途一条断开不再误清（A4 事故根因）。
            start_advertising();
            if (s_peer_cb) {
                s_peer_cb(false, NULL, 0);
            }
            if (s_connection_cb) {
                s_connection_cb(false);
            }
        }
        return 0;
    }

    case BLE_GAP_EVENT_SUBSCRIBE: {
        const uint16_t conn = event->subscribe.conn_handle;
        // 每个订阅都记一行：OTA 的 CCCD 订阅此前完全不可观测，桌面端卡在
        // "subscribing OTA state notifications" 时无法判断写是否到了设备（2026-09-20 排查）。
        ESP_LOGI(TAG, "subscribe conn=%u attr=%u notify=%d indicate=%d (audio=%u state=%u ota_state=%u)",
                 conn, event->subscribe.attr_handle, event->subscribe.cur_notify,
                 event->subscribe.cur_indicate, s_audio_attr_handle, s_state_attr_handle,
                 s_ota_state_attr_handle);
        // A4：防御性补录进表（替代原「resync 覆盖单值」）——SUBSCRIBE 隐含连接存在，
        // 记录缺失说明 CONNECT 事件乱序，补一条即可，不再覆盖任何既有链路状态。
        const bool known = voice_ble_conn_table_find(&s_conns, conn) != NULL;
        voice_ble_conn_t *entry = voice_ble_conn_table_touch(&s_conns, conn,
                                                             esp_log_timestamp());
        if (entry == NULL) {
            ESP_LOGW(TAG, "conn table full; subscribe from conn=%u dropped", conn);
            return 0;
        }
        if (!known) {
            ESP_LOGW(TAG, "subscribe without connect record; added conn=%u", conn);
            s_connected = voice_ble_conn_table_count(&s_conns) > 0;
        }
        bool became_state_app = false;
        if (event->subscribe.attr_handle == s_audio_attr_handle) {
            entry->audio_sub = event->subscribe.cur_notify;
        } else if (event->subscribe.attr_handle == s_state_attr_handle) {
            entry->state_sub = event->subscribe.cur_notify;
            became_state_app = entry->state_sub && (conn == derive_app_handle());
        }
        sync_app_mirrors();
        if (became_state_app) {
                // MTU 未协商完就推 235B 的 device_info 会被截断（att_mtu=23 ⇒ 20B 负载），
                // 桌面端解析失败会把这次连接判成僵尸（订阅存活证明超时）。等我们自己在
                // 连接时发起的 MTU 交换完成后再推；兜底定时器防对端不响应交换。
                const uint16_t mtu_now = ble_att_mtu(event->subscribe.conn_handle);
                if (mtu_now <= 23) {
                    s_state_burst_pending = true;
                    if (s_state_burst_timer) {
                        (void)esp_timer_stop(s_state_burst_timer);
                        (void)esp_timer_start_once(s_state_burst_timer, 1200 * 1000);
                    }
                    ESP_LOGI(TAG,
                             "state burst deferred until MTU exchange completes (att_mtu=%u)",
                             mtu_now);
                } else {
                    send_state_burst();
                }
                // 上报上次断连诊断（NVS 持久化，见 ble_diag_save_disconnect）
                ble_diag_report_pending();
            }
        }
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc desc;
        int find_rc = ble_gap_conn_find(event->conn_update.conn_handle, &desc);
        if (find_rc == 0) {
            ESP_LOGI(TAG, "conn updated: status=%d interval=%u latency=%u timeout=%u",
                     event->conn_update.status,
                     desc.conn_itvl, desc.conn_latency, desc.supervision_timeout);
            s_last_conn_itvl = desc.conn_itvl;
            s_last_conn_latency = desc.conn_latency;
            s_last_conn_timeout = desc.supervision_timeout;
        } else {
            ESP_LOGI(TAG, "conn updated: status=%d (desc unavailable)",
                     event->conn_update.status);
        }
        // A4：间隔重请求只对应用链路（镜像句柄）的 CONN_UPDATE 生效，
        // OS-HID/第三方链路的参数协商不牵动应用链路。
        if (s_itvl_update_pending && event->conn_update.conn_handle == s_conn_handle) {
            s_itvl_update_pending = false;
            if (s_itvl_target == CONN_ITVL_FAST) {
                voice_ble_request_fast_interval();
            } else if (s_itvl_target == CONN_ITVL_SLOW) {
                voice_ble_request_slow_interval();
            }
        }
        // 快档目标下被授予慢参数即自愈重申（移植自 2.4.10 fb09bec，2026-10-11
        // 实证：录音全程落回 interval=320/latency=4 或 latency=22 时音频通知
        // ~2.4fps（正常 25fps），3.4s 语音拖成 28s 才送完——音频吞吐塌陷的直接
        // 来源）。上限 5 次防止与顽固 central 来回拉锯；录音中另有 1.5s 周期
        // 重申兜底（见 main.c fast_interval_reassert_timer）。
        if (event->conn_update.conn_handle == s_conn_handle &&
            s_itvl_target == CONN_ITVL_FAST &&
            find_rc == 0 && (desc.conn_itvl > 24 || desc.conn_latency > 0) &&
            s_fast_reassert_count < 5) {
            s_fast_reassert_count++;
            ESP_LOGW(TAG, "fast interval denied (itvl=%u latency=%u), re-request %u/5",
                     desc.conn_itvl, desc.conn_latency, s_fast_reassert_count);
            voice_ble_request_fast_interval();
        }
        return 0;
    }

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu=%u", event->mtu.value);
        // A4：只有应用链路自身的 MTU 真正协商成功（>23）才冲状态突发——用实测值
        // 而非事件句柄（v5.5.1 的 MTU 事件同样不带 conn_handle），其他链路的 MTU
        // 完成不会触发；对端不响应时由 1.2s fallback 定时器兜底。
        if (s_state_burst_pending && s_conn_handle != BLE_HS_CONN_HANDLE_NONE &&
            ble_att_mtu(s_conn_handle) > 23) {
            s_state_burst_pending = false;
            if (s_state_burst_timer) {
                (void)esp_timer_stop(s_state_burst_timer);
            }
            ESP_LOGI(TAG, "state burst flushed after MTU exchange (att_mtu=%u)", event->mtu.value);
            send_state_burst();
        }
        return 0;

    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        ESP_LOGI(TAG, "phy updated: status=%d tx_phy=%u rx_phy=%u",
                 event->phy_updated.status,
                 event->phy_updated.tx_phy, event->phy_updated.rx_phy);
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        // auth_mode: 0=open,1=unauth,2=auth(Just Works),3=auth+SC
        // status=0 表示加密建立成功（配对/bond 完成或已有 bond 被复用）。
        // 将此信息写入日志有助于诊断 bond 相关的重连问题。
        ESP_LOGI(TAG, "encryption changed conn=%u status=%d",
                 event->enc_change.conn_handle,
                 event->enc_change.status);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // 双方 bond 不一致（Windows 删过设备/历史配对残留）时 NimBLE 发此事件，
        // 要求应用先删旧 bond。返回 0 会被当作 FAIL 直接中止配对——真机日志即此
        // 症状：事件到达后无 SMP 活动、Windows 30 秒超时断开（0x213）。
        // 按 bleprph 例程：删除对端 bond 并 RETRY，让 SMP 重新完整走一遍。
        struct ble_gap_conn_desc desc;
        int find_rc = ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc);
        ESP_LOGW(TAG, "repeat pairing conn=%u cur(sc=%u auth=%u): delete stale bond, retry",
                 event->repeat_pairing.conn_handle,
                 event->repeat_pairing.cur_sc, event->repeat_pairing.cur_authenticated);
        if (find_rc == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_PARING_COMPLETE:
        ESP_LOGI(TAG, "pairing complete conn=%u status=%d",
                 event->pairing_complete.conn_handle, event->pairing_complete.status);
        return 0;

    default:
        // 未处理的 GAP 事件（事件号见 ble_gap.h BLE_GAP_EVENT_*）：debug 级留痕，
        // 排查 SMP/连接类问题时可临时抬到 INFO。
        ESP_LOGD(TAG, "gap event type=%d (unhandled)", event->type);
        return 0;
    }
}

static void start_advertising(void)
{
    start_advertising_with_mode(true);
}

static void start_advertising_with_mode(bool fast)
{
    if (s_connected) {
        ESP_LOGD(TAG, "skip advertising while connected");
        return;
    }

    if (ble_gap_adv_active()) {
        ESP_LOGD(TAG, "advertising already active");
        return;
    }

    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_service_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "set adv fields failed rc=%d", rc);
        return;
    }

    struct ble_hs_adv_fields rsp_fields;
    memset(&rsp_fields, 0, sizeof(rsp_fields));
    rsp_fields.name = (const uint8_t *)s_device_name;
    rsp_fields.name_len = strlen(s_device_name);
    rsp_fields.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "set scan response failed rc=%d", rc);
        return;
    }

    const int itvl_min_ms = fast ? ADV_FAST_ITVL_MIN_MS : ADV_SLOW_ITVL_MIN_MS;
    const int itvl_max_ms = fast ? ADV_FAST_ITVL_MAX_MS : ADV_SLOW_ITVL_MAX_MS;
    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(itvl_min_ms);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(itvl_max_ms);

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "start advertising failed rc=%d, will retry in %d ms",
                 rc, ADV_RETRY_DELAY_MS);
        ble_npl_callout_reset(&s_adv_retry_callout,
                              pdMS_TO_TICKS(ADV_RETRY_DELAY_MS));
        return;
    }

    s_adv_started_ms = esp_log_timestamp();
    ESP_LOGI(TAG, "advertising as %s mode=%s itvl=%d-%dms ts=%" PRIu32,
             s_device_name, fast ? "fast" : "slow", itvl_min_ms, itvl_max_ms,
             s_adv_started_ms);
    if (fast) {
        ble_npl_callout_reset(&s_adv_slow_callout,
                              pdMS_TO_TICKS(ADV_FAST_WINDOW_MS));
    }
}

// 订阅成功后的初始状态帧串：device_info（能力/版本）+ encoder_status + gateway_status。
// 桌面端靠这几帧完成能力登记与网关模式判定；正常在 MTU 协商完成后调用（见 SUBSCRIBE/MTU 分支）。
// D9：协议版本小帧（独立发送以规避 device_info 的 MTU 预算，同 encoder_status
// /gateway_status 先例）。桌面端解析 proto/min_proto 后记日志、出界即告警——
// 消除「未来协议升级即静默不兼容」。
esp_err_t voice_ble_send_proto_info(void)
{
    char json[96];
    snprintf(json, sizeof(json),
             "{\"event\":\"proto_info\",\"proto\":%d,\"min_proto\":%d}",
             VOICE_BLE_PROTO_VERSION, VOICE_BLE_PROTO_MIN_VERSION);
    return send_state_json(json);
}

static void send_state_burst(void)
{
    esp_err_t rc = voice_ble_send_device_info();
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "device_info send failed err=0x%x", rc);
    }
    rc = voice_ble_send_proto_info();
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "proto_info send failed err=0x%x", rc);
    }
    rc = voice_ble_send_encoder_status();
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "encoder_status send failed err=0x%x", rc);
    }
    // 网关模式随订阅成功一起补发：桌面端据此判断是否抑制直连遥控器 ATVV
    // （见 Doc/Plan/xiaomi-gateway-direct-atvv-suppression.md）。
    rc = voice_ble_send_gateway_status();
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "gateway_status send failed err=0x%x", rc);
    }
    // 订阅就绪回调：main 在这里让 voice_net 补推 wifi_status（若已配置 Wi-Fi），
    // 桌面端首次订阅即可看到网络状态，不必单独发 wifi_status_request。
    if (s_state_subscribed_cb) {
        s_state_subscribed_cb();
    }
}

// 兜底：对端不接受 MTU 交换（事件不来）时，仍按旧行为在短延迟后推送（会被截断，但不至于静默）。
static void state_burst_timer_cb(void *arg)
{
    (void)arg;
    if (!s_state_burst_pending) {
        return;
    }
    s_state_burst_pending = false;
    ESP_LOGW(TAG, "state burst fallback: MTU exchange not completed, sending at att_mtu=%u",
             ble_att_mtu(s_conn_handle));
    send_state_burst();
}

static void stop_advertising(void)
{
    ble_npl_callout_stop(&s_adv_slow_callout);
    if (!ble_gap_adv_active()) {
        return;
    }

    int rc = ble_gap_adv_stop();
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "stop advertising failed rc=%d", rc);
        return;
    }

    ESP_LOGI(TAG, "advertising stopped");
}

static void on_sync(void)
{
    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "infer own addr type failed rc=%d", rc);
        return;
    }

    start_advertising();
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "reset reason=%d", reason);
}

static void nimble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static esp_err_t init_device_identity(void)
{
    uint8_t mac[6] = {0};
    esp_err_t err = esp_efuse_mac_get_default(mac);
    ESP_RETURN_ON_ERROR(err, TAG, "read base mac failed");

    snprintf(s_device_id, sizeof(s_device_id), "%02X%02X", mac[4], mac[5]);
    snprintf(s_device_name, sizeof(s_device_name), "%s-%s",
             VOICE_BLE_DEVICE_NAME_PREFIX, s_device_id);
    return ESP_OK;
}

esp_err_t voice_ble_init(void)
{
    ESP_RETURN_ON_ERROR(init_device_identity(), TAG, "device identity init failed");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs init failed");

    ESP_RETURN_ON_ERROR(nimble_port_init(), TAG, "nimble init failed");

    ble_svc_gap_init();
    ble_svc_gatt_init();
    // Windows HOGP 枚举 HID 设备依赖 DIS PnP ID；缺失时配对 30 秒后断开
    // （reason=0x213，真机排查结论）。appearance=961 声明为键盘。
    ble_svc_dis_init();
    ble_svc_dis_manufacturer_name_set("VoiceStick");
    static const char s_pnp_id[7] = {0x02, 0x3A, 0x30, 0x53, 0x56, 0x00, 0x01};
    ble_svc_dis_pnp_id_set(s_pnp_id);

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    // LE Secure Connections + 完整密钥分发：与网关 spike（配对成功基线）一致，
    // 仅 ENC 分发时小米遥控器拒配（Phase 1 真机排查）
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID |
                                 BLE_SM_PAIR_KEY_DIST_SIGN;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID |
                                   BLE_SM_PAIR_KEY_DIST_SIGN;

    // bond 存储初始化（官方 blecent 例程同款前置声明）：ESP-IDF 不会自动调用，
    // 缺失时 store_read_cb 为 NULL，任何配对发起都会同步返回 ENOTSUP(8)
    // （网关模式小米 central 链路真机排查教训，Phase 1）
    void ble_store_config_init(void);
    ble_store_config_init();

    // 初始状态帧串的兜底定时器（见 send_state_burst：MTU 协商完成前不推大帧）。
    if (!s_state_burst_timer) {
        const esp_timer_create_args_t burst_timer_args = {
            .callback = state_burst_timer_cb,
            .name = "state_burst",
            .skip_unhandled_events = true,
        };
        esp_err_t timer_err = esp_timer_create(&burst_timer_args, &s_state_burst_timer);
        if (timer_err != ESP_OK) {
            ESP_LOGW(TAG, "state burst timer create failed err=0x%x", timer_err);
            s_state_burst_timer = NULL;
        }
    }

    // OTA 停摆看门狗（周期 1s，回调内自行判断是否真的有传输）。
    if (!s_ota_watchdog_timer) {
        const esp_timer_create_args_t ota_wd_args = {
            .callback = ota_watchdog_cb,
            .name = "ota_watchdog",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&ota_wd_args, &s_ota_watchdog_timer) != ESP_OK) {
            ESP_LOGW(TAG, "ota watchdog timer create failed");
            s_ota_watchdog_timer = NULL;
        }
    }

    // 主页图标传输超时定时器（one-shot，每 chunk/begin 重排）。
    if (!s_icon_timeout_timer) {
        const esp_timer_create_args_t icon_timer_args = {
            .callback = home_icon_timeout_cb,
            .name = "home_icon_to",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&icon_timer_args, &s_icon_timeout_timer) != ESP_OK) {
            ESP_LOGW(TAG, "home_icon timeout timer create failed");
            s_icon_timeout_timer = NULL;
        }
    }

    int rc = ble_svc_gap_device_name_set(s_device_name);
    ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "set device name failed rc=%d", rc);

    rc = ble_gatts_count_cfg(s_gatt_services);
    ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "count gatt failed rc=%d", rc);
    rc = ble_gatts_add_svcs(s_gatt_services);
    ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "add gatt failed rc=%d", rc);

    // 额外服务注入（gateway HOGP 等）：与主服务同一注册窗口，多次 count/add 为
    // NimBLE 支持的合法用法，需在 host 任务启动（下方 freertos_init）前完成
    if (s_extra_svcs != NULL) {
        size_t extra_count = 0;
        const struct ble_gatt_svc_def *extra = s_extra_svcs(&extra_count);
        if (extra != NULL && extra_count > 0) {
            rc = ble_gatts_count_cfg(extra);
            ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "count extra gatt failed rc=%d", rc);
            rc = ble_gatts_add_svcs(extra);
            ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "add extra gatt failed rc=%d", rc);
            // 声明数据库变更：extra 服务在编译期就参与注册（两种模式都在），但固件
            // 升级会改变句柄排布，已 bond 对端的 GATT 缓存随之失效。注册后声明一次，
            // 让订阅了 Service Changed 的对端重新发现，避免按旧句柄访问失败。
            ble_svc_gatt_changed(1, 0xFFFF);
        }
    }

    ble_npl_callout_init(&s_adv_retry_callout, nimble_port_get_dflt_eventq(),
                         adv_retry_callout_cb, NULL);
    ble_npl_callout_init(&s_adv_slow_callout, nimble_port_get_dflt_eventq(),
                         adv_slow_callout_cb, NULL);
    ble_npl_callout_init(&s_plog_dump_callout, nimble_port_get_dflt_eventq(),
                         power_log_dump_callout_cb, NULL);

    // 广播看门狗启动（回调内自续期，见 adv_retry_callout_cb 注释）
    ble_npl_callout_reset(&s_adv_retry_callout, pdMS_TO_TICKS(ADV_RETRY_DELAY_MS));

    nimble_port_freertos_init(nimble_host_task);
    ESP_LOGI(TAG, "BLE initialized as %s", s_device_name);
    return ESP_OK;
}

const char *voice_ble_device_id(void)
{
    return s_device_id;
}

const char *voice_ble_device_name(void)
{
    return s_device_name;
}

void voice_ble_set_connection_callback(voice_ble_connection_cb_t callback)
{
    s_connection_cb = callback;
}

void voice_ble_set_peer_callback(voice_ble_peer_cb_t callback)
{
    s_peer_cb = callback;
}

void voice_ble_set_control_callback(voice_ble_control_cb_t callback)
{
    s_control_cb = callback;
}

void voice_ble_set_state_subscribed_callback(voice_ble_state_subscribed_cb_t callback)
{
    s_state_subscribed_cb = callback;
}

void voice_ble_set_ota_guard_callback(voice_ble_ota_guard_cb_t callback)
{
    s_ota_guard_cb = callback;
}

esp_err_t voice_ble_send_wifi_status_json(const char *json)
{
    if (json == NULL) return ESP_ERR_INVALID_ARG;
    return send_state_json(json);
}

void voice_ble_set_ota_callback(voice_ble_ota_cb_t callback)
{
    s_ota_cb = callback;
}

bool voice_ble_is_connected(void)
{
    return s_connected;
}

bool voice_ble_is_ready(void)
{
    return s_connected && s_audio_subscribed && s_state_subscribed;
}

esp_err_t voice_ble_disconnect(uint32_t timeout_ms)
{
    if (!s_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_OK;
    }
    ESP_LOGI(TAG, "terminating connection handle=%u", s_conn_handle);
    int rc = ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gap_terminate failed rc=%d", rc);
        return ESP_FAIL;
    }
    /* DISCONNECT 事件由 NimBLE host 任务回调并清 s_connected，这里同步等
       它完成再返回，保证对端收到 LL_TERMINATE 之后调用方才继续（如进
       deep sleep）。轮询间隔 10ms，超时上限由调用方给。 */
    uint32_t waited_ms = 0;
    while (s_connected && waited_ms < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waited_ms += 10;
    }
    if (s_connected) {
        ESP_LOGW(TAG, "disconnect wait timed out after %" PRIu32 " ms", waited_ms);
        return ESP_ERR_TIMEOUT;
    }
    ESP_LOGI(TAG, "connection terminated in %" PRIu32 " ms", waited_ms);
    return ESP_OK;
}

bool voice_ble_ota_is_active(void)
{
    return s_ota.active;
}

esp_err_t voice_ble_send_audio(uint32_t session_id, uint32_t seq, uint8_t flags,
                               const uint8_t *opus_payload, size_t len)
{
    if (!voice_ble_is_ready() || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (len > UINT16_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t header[16] = {
        1,
        0x01,
        16,
        0,
        session_id & 0xff,
        (session_id >> 8) & 0xff,
        (session_id >> 16) & 0xff,
        (session_id >> 24) & 0xff,
        seq & 0xff,
        (seq >> 8) & 0xff,
        (seq >> 16) & 0xff,
        (seq >> 24) & 0xff,
        flags,
        0,
        len & 0xff,
        (len >> 8) & 0xff,
    };

    struct os_mbuf *om = ble_hs_mbuf_from_flat(header, sizeof(header));
    if (!om) {
        // mbuf 池瞬时耗尽（central 处理慢 / interval 偏大时 host 队列堆积）。
        // 上层 tx_task 会重试，这里按 10 次节流打印，避免 10ms 间隔重试刷屏；
        // 成功发送时在下方打印恢复计数。
        if (s_mbuf_fail_streak == 0 || (s_mbuf_fail_streak % 10) == 0) {
            ESP_LOGW(TAG, "tx seq=%" PRIu32 " mbuf alloc failed (streak=%" PRIu32 ")",
                     seq, s_mbuf_fail_streak + 1);
        }
        s_mbuf_fail_streak++;
        return ESP_ERR_NO_MEM;
    }

    if (len > 0) {
        int rc = os_mbuf_append(om, opus_payload, len);
        if (rc != 0) {
            os_mbuf_free_chain(om);
            ESP_LOGW(TAG, "tx seq=%" PRIu32 " mbuf append failed rc=%d", seq, rc);
            return ESP_FAIL;
        }
    }

    int rc = ble_gatts_notify_custom(s_conn_handle, s_audio_attr_handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "tx seq=%" PRIu32 " notify failed rc=%d", seq, rc);
        return ESP_FAIL;
    }

    if (s_mbuf_fail_streak > 0) {
        ESP_LOGI(TAG, "tx recovered after %" PRIu32 " mbuf failures", s_mbuf_fail_streak);
        s_mbuf_fail_streak = 0;
    }

    // Per-frame success logging used to run at INFO (25 Hz) and called
    // esp_get_free_internal_heap_size() for every audio frame. With the default
    // CONFIG_LOG_MAXIMUM_LEVEL=INFO this ESP_LOGD is compiled out (zero cost);
    // raise the maximum log level in menuconfig when tracing a session.
    ESP_LOGD(TAG, "tx seq=%" PRIu32 " %u bytes, sram: %" PRIu32 " bytes",
             seq, (unsigned)(sizeof(header) + len), esp_get_free_internal_heap_size());
    return ESP_OK;
}

esp_err_t voice_ble_request_fast_interval(void)
{
    if (!s_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_ERR_INVALID_STATE;
    }
    s_itvl_target = CONN_ITVL_FAST;
    // 幂等化（移植自 2.4.10 fb09bec，2026-10-11）：已是目标快档就不再发起协商。
    // 录音期间周期性重申（防请求丢失/central 静默忽略）因此可以安全高频调用；
    // 同时避免 update→EALREADY→CONN_UPDATE→重请求 的无谓往返循环。
    {
        struct ble_gap_conn_desc cur;
        if (ble_gap_conn_find(s_conn_handle, &cur) == 0 &&
            cur.conn_itvl <= 24 && cur.conn_latency == 0) {
            return ESP_OK;
        }
    }
    struct ble_gap_upd_params params = {
        // 范围请求而非固定值（移植自 2.4.10 c5aa2e8 + fb09bec 修订）：macOS
        // central 对「固定 7.5ms」的参数请求直接拒绝并单方面落回省电档（实测
        // interval=320 即 400ms，OTA/音频吞吐被钉死在 ~1KB/s）。
        // 2026-10-11 修订：下限 6→12（7.5ms→15ms）。实证（rc=530 = HCI 0x12
        // Unsupported Remote Feature）：macOS 27 的 Apple 栈把含 <15ms 间隔的请求
        // **整体拒绝**，录音全程锁死在 400ms 慢档，音频通知塌到 ~2.4fps（3.4s 语音
        // 拖 34s 才送达）。下限 15ms 后请求能被接受；15-30ms 对 25fps 音频（每事件
        // 可多包）与 Windows（取 min）都绰绰有余。CE 长度提示一并归零，排除其作为
        // 拒绝因素（Apple 对 ce_len 无契约，此前 8/8 未带来可见收益）。
        .itvl_min = 12,   // 15ms
        .itvl_max = 24,   // 30ms
        .latency = 0,
        .supervision_timeout = 200,  // 2s
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(s_conn_handle, &params);
    if (rc == BLE_HS_EALREADY) {
        s_itvl_update_pending = true;
        ESP_LOGD(TAG, "fast interval deferred (update in progress)");
        return ESP_OK;
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "fast interval request failed rc=%d", rc);
        return ESP_FAIL;
    }
    s_itvl_update_pending = false;
    ESP_LOGI(TAG, "requested fast conn interval 7.5ms (fixed)");
    return ESP_OK;
}

esp_err_t voice_ble_request_slow_interval(void)
{
    if (!s_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_ERR_INVALID_STATE;
    }
    s_itvl_target = CONN_ITVL_SLOW;
    struct ble_gap_upd_params params = {
        .itvl_min = 80,   // 100ms
        .itvl_max = 320,  // 400ms
        // latency 必须为 0：modem sleep（CONFIG_BT_CTRL_MODEM_SLEEP）下 latency>0
        // 时控制器会漏掉 connection event（设备侧先表现为 notify 发不出去，
        // ~24s 后 central 判链路失活发 LL_TERMINATE_IND）。实测 slow 参数生效后
        // 恒定 ~60s 断链（2026-09-05 串口证据 reason=0x13，与 Doc/Expe 蒸馏条目
        // 「whisper_pen slow interval latency=4 偶发断连」同源）。latency=0 后
        // 每个 connection event 都唤醒，省电仍靠 100-400ms 大间隔。
        .latency = 0,
        .supervision_timeout = 1000, // 10s（原 5s 偏短，链路抖动>5s 即触发断连；延长到 10s 扩大容忍窗，真断连靠桌面端广告检测+心跳兜底）
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(s_conn_handle, &params);
    if (rc == BLE_HS_EALREADY) {
        s_itvl_update_pending = true;
        ESP_LOGD(TAG, "slow interval deferred (update in progress)");
        return ESP_OK;
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "slow interval request failed rc=%d", rc);
        return ESP_FAIL;
    }
    s_itvl_update_pending = false;
    ESP_LOGI(TAG, "requested slow conn interval 50-200ms");
    return ESP_OK;
}

static esp_err_t send_state_json(const char *json)
{
    if (!s_connected || !s_state_subscribed || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGW(TAG, "send_state_json gated: connected=%d state_sub=%d conn=%u",
                 s_connected, s_state_subscribed, s_conn_handle);
        return ESP_ERR_INVALID_STATE;
    }

    const uint16_t json_len = strlen(json);
    // 通知可用负载 = ATT MTU - 3，再减去 4 字节帧头才是 JSON 预算；超限的帧会被
    // 截断，对端按帧头长度校验 parse failed（device_info 曾因此超限，已精简修复）。
    // 不拦截发送（避免行为变化），但必须告警让后续扩字段第一时间暴露。
    const uint16_t att_mtu = ble_att_mtu(s_conn_handle);
    if ((uint32_t)json_len + 4 + 3 > att_mtu) {
        ESP_LOGW(TAG, "state json %uB + 4B header exceeds notify budget (att_mtu=%u), peer will truncate",
                 json_len, att_mtu);
    }
    uint8_t header[4] = {
        VOICE_BLE_PROTO_VERSION,  // 帧首字节 version == 协议版本（D9）
        0x10,
        json_len & 0xff,
        json_len >> 8,
    };

    struct os_mbuf *om = ble_hs_mbuf_from_flat(header, sizeof(header));
    if (!om) {
        return ESP_ERR_NO_MEM;
    }

    int rc = os_mbuf_append(om, json, json_len);
    if (rc != 0) {
        os_mbuf_free_chain(om);
        return ESP_FAIL;
    }

    rc = ble_gatts_notify_custom(s_conn_handle, s_state_attr_handle, om);
    if (rc != 0) {
        return ESP_FAIL;
    }

    ESP_LOGD(TAG, "state %s", json);
    return ESP_OK;
}

// MiniEncoderC 编码器在线标志：由 main 在编码器探测后设置，经 encoder_status 帧上报。
static bool s_encoder_present;

void voice_ble_set_encoder_present(bool present)
{
    s_encoder_present = present;
}

esp_err_t voice_ble_send_encoder_status(void)
{
    char json[64];
    snprintf(json, sizeof(json),
             "{\"event\":\"encoder_status\",\"present\":%s}",
             s_encoder_present ? "true" : "false");
    return send_state_json(json);
}

esp_err_t voice_ble_send_power_mgmt_status(bool usb_auto_off)
{
    char json[64];
    snprintf(json, sizeof(json),
             "{\"event\":\"power_mgmt\",\"usb_auto_off\":%s}",
             usb_auto_off ? "true" : "false");
    return send_state_json(json);
}

// 网关模式标志：由 main 在模式应用/翻转后设置。桌面端据此抑制「直连遥控器 ATVV」——
// 网关模式下遥控器 bond 在本机，桌面端直连必然失败（订阅超时），白白刷连接与日志。
// 注意：不复用 device_info 承载（该帧已到 BLE 通知长度预算，见其注释），走独立小帧。
static bool s_gateway_mode;

void voice_ble_set_gateway_mode(bool gateway)
{
    s_gateway_mode = gateway;
}

esp_err_t voice_ble_send_gateway_status(void)
{
    // 未连接/未订阅时静默返回：模式在开机时就已确定，此时桌面端多半还没连上，
    // 真正需要送达的时机是 state 订阅成功后的补发（见 BLE_GAP_EVENT_SUBSCRIBE）。
    if (!s_connected || !s_state_subscribed) {
        return ESP_ERR_INVALID_STATE;
    }
    char json[64];
    snprintf(json, sizeof(json),
             "{\"event\":\"gateway_status\",\"mode\":\"%s\"}",
             s_gateway_mode ? "gateway" : "normal");
    return send_state_json(json);
}

esp_err_t voice_ble_send_device_info(void)
{
    // 注意：本帧长度已逼近 BLE 通知预算（ATT MTU-3-4B 帧头，MTU 247 时仅 240B），
    // 曾因超长被截断致桌面端 parse failed；新增能力请走独立小帧（如 encoder_status），
    // 不要向本 JSON 加字段。send_state_json 内有超预算告警。
    const esp_app_desc_t *app_desc = esp_app_get_description();
    const char *version = app_desc ? app_desc->version : "unknown";
    char json[320];
    snprintf(json, sizeof(json),
             "{\"event\":\"device_info\",\"hardware\":\"stick_s3\","
             "\"firmware_version\":\"%s\","
             "\"buttons\":[\"primary\",\"secondary\"],"
             "\"interaction_modes\":[\"hold_to_talk\",\"click_to_talk\"],"
             "\"ui_states\":[\"ready\",\"recording\",\"thinking\","
             "\"pending_confirmation\",\"error\"]}",
             version);
    return send_state_json(json);
}

esp_err_t voice_ble_send_button_down(const char *button, uint32_t session_id,
                                     const char *source)
{
    char json[128];
    char source_field[40] = "";
    if (source) {
        snprintf(source_field, sizeof(source_field), ",\"source\":\"%s\"", source);
    }
    if (session_id > 0) {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_down\",\"button\":\"%s\",\"session_id\":%" PRIu32 "%s}",
                 button, session_id, source_field);
    } else {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_down\",\"button\":\"%s\"%s}", button, source_field);
    }
    return send_state_json(json);
}

esp_err_t voice_ble_send_button_up(const char *button, uint32_t duration_ms,
                                   uint32_t session_id, const char *source)
{
    char json[160];
    char source_field[40] = "";
    if (source) {
        snprintf(source_field, sizeof(source_field), ",\"source\":\"%s\"", source);
    }
    if (session_id > 0) {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_up\",\"button\":\"%s\","
                 "\"duration_ms\":%" PRIu32 ",\"session_id\":%" PRIu32 "%s}",
                 button, duration_ms, session_id, source_field);
    } else {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_up\",\"button\":\"%s\",\"duration_ms\":%" PRIu32 "%s}",
                 button, duration_ms, source_field);
    }
    return send_state_json(json);
}

esp_err_t voice_ble_send_button_click(const char *button, uint32_t duration_ms,
                                      uint32_t session_id, const char *source)
{
    char json[160];
    char source_field[40] = "";
    if (source) {
        snprintf(source_field, sizeof(source_field), ",\"source\":\"%s\"", source);
    }
    if (session_id > 0) {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_click\",\"button\":\"%s\","
                 "\"duration_ms\":%" PRIu32 ",\"session_id\":%" PRIu32 "%s}",
                 button, duration_ms, session_id, source_field);
    } else if (duration_ms > 0) {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_click\",\"button\":\"%s\",\"duration_ms\":%" PRIu32 "%s}",
                 button, duration_ms, source_field);
    } else {
        snprintf(json, sizeof(json),
                 "{\"event\":\"button_click\",\"button\":\"%s\"%s}", button, source_field);
    }
    ESP_LOGI(TAG, "button click button=%s session=%" PRIu32 " duration_ms=%" PRIu32 " source=%s",
             button, session_id, duration_ms, source ? source : "-");
    return send_state_json(json);
}

esp_err_t voice_ble_send_button_double_click(const char *button, const char *source)
{
    char json[96];
    char source_field[40] = "";
    if (source) {
        snprintf(source_field, sizeof(source_field), ",\"source\":\"%s\"", source);
    }
    snprintf(json, sizeof(json),
             "{\"event\":\"button_double_click\",\"button\":\"%s\"%s}", button, source_field);
    ESP_LOGI(TAG, "button double_click button=%s source=%s", button, source ? source : "-");
    return send_state_json(json);
}

esp_err_t voice_ble_send_tap(const char *kind)
{
    char json[64];
    snprintf(json, sizeof(json),
             "{\"event\":\"tap\",\"button\":\"%s\"}", kind ? kind : "double");
    ESP_LOGI(TAG, "tap kind=%s", kind ? kind : "double");
    return send_state_json(json);
}

esp_err_t voice_ble_send_encoder_rotate(const char *direction, uint8_t steps)
{
    if (steps == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char json[96];
    snprintf(json, sizeof(json),
             "{\"event\":\"encoder_rotate\",\"direction\":\"%s\",\"steps\":%u}",
             direction ? direction : "cw", (unsigned)steps);
    // 与 send_motion 静默先例一致：旋转帧可能 100 帧/秒，成功路径不打日志。
    return send_state_json(json);
}

esp_err_t voice_ble_send_gateway_key(const char *key, bool pressed)
{
    if (key == NULL || key[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    char json[96];
    snprintf(json, sizeof(json),
             "{\"event\":\"gateway_key\",\"key\":\"%s\",\"pressed\":%s}",
             key, pressed ? "true" : "false");
    ESP_LOGI(TAG, "gateway key=%s %s", key, pressed ? "down" : "up");
    return send_state_json(json);
}

esp_err_t voice_ble_send_gateway_keymap(const char *routes_json, unsigned seq, bool more)
{
    // A15：分片回执（seq/more，见 protocol.md）——单帧只装得下 13 键表的一部分，
    // 超预算帧会被 ATT 层截断、对端 JSON 解析失败（send_state_json 有预算告警）。
    // 2026-10-12：分片体是 {"key":...},{...} 条目序列，必须包成 JSON 数组再嵌入——
    // A15 分片重写漏了方括号，产出 "routes":{...},{...} 非法 JSON，桌面端 JSON
    // 解码失败静默丢弃全部回执（键位映射对话框永远拿不到表）；空表兜底本就是
    // "[]"，掩盖了非空路径的缺陷。串口+app 侧 DIAG payload 实证后修复。
    char wrapped[200];
    if (routes_json && routes_json[0]) {
        snprintf(wrapped, sizeof(wrapped), "[%s]", routes_json);
    } else {
        snprintf(wrapped, sizeof(wrapped), "[]");
    }
    char json[512];
    snprintf(json, sizeof(json),
             "{\"event\":\"gateway_keymap\",\"seq\":%u,\"more\":%s,\"routes\":%s}",
             seq, more ? "true" : "false", wrapped);
    ESP_LOGI(TAG, "gateway keymap report seq=%u more=%d", seq, more ? 1 : 0);
    return send_state_json(json);
}

esp_err_t voice_ble_send_motion(int16_t dx, int16_t dy)
{
    if (!s_connected || !s_state_subscribed || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return ESP_ERR_INVALID_STATE;
    }

    // 6 字节二进制 motion 帧：version(1) + type(0x11) + int16 dx + int16 dy（小端）。
    uint8_t frame[6] = {
        1,
        0x11,
        (uint8_t)(dx & 0xff),
        (uint8_t)((dx >> 8) & 0xff),
        (uint8_t)(dy & 0xff),
        (uint8_t)((dy >> 8) & 0xff),
    };

    struct os_mbuf *om = ble_hs_mbuf_from_flat(frame, sizeof(frame));
    if (!om) {
        return ESP_ERR_NO_MEM;
    }

    int rc = ble_gatts_notify_custom(s_conn_handle, s_state_attr_handle, om);
    if (rc != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t voice_ble_send_battery_status(int level_percent, bool charging, bool usb_powered)
{
    char json[128];
    snprintf(json, sizeof(json),
             "{\"event\":\"battery_status\",\"level\":%d,\"charging\":%s,\"usb_powered\":%s}",
             level_percent,
             charging ? "true" : "false",
             usb_powered ? "true" : "false");
    ESP_LOGI(TAG, "battery status level=%d charging=%d usb=%d", level_percent, charging, usb_powered);
    return send_state_json(json);
}
