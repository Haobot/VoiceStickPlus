#include "app_ota.h"

#include "app_gateway.h"  // queue_app_event (main.c 定义)
#include "voice_ble.h"
#include "voice_net.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"

static const char *TAG = "voice_stick";

// A6：rollback 签到延后窗口——新固件稳定运行这么久后才 mark_app_valid。
#define ROLLBACK_SIGNOFF_DELAY_MS (15 * 1000)

// BLE OTA 事件 → app_event（与 Wi-Fi OTA 共用同一套 UI/电源锁）。
void app_ota_ble_callback(voice_ble_ota_event_t event, uint32_t written, uint32_t size)
{
    switch (event) {
    case VOICE_BLE_OTA_EVENT_BEGIN:
        queue_app_event_with_ota(APP_EVENT_OTA_BEGIN, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_PROGRESS:
        queue_app_event_with_ota(APP_EVENT_OTA_PROGRESS, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_DONE:
        queue_app_event_with_ota(APP_EVENT_OTA_DONE, written, size);
        break;
    case VOICE_BLE_OTA_EVENT_ERROR:
    case VOICE_BLE_OTA_EVENT_ABORT:
        queue_app_event(APP_EVENT_OTA_END);
        break;
    }
}

// Wi-Fi OTA（voice_net）复用同一套 OTA UI/电源锁 app_event，桌面端看到的屏显一致。
void app_ota_wifi_callback(voice_net_ota_event_t event, uint32_t written, uint32_t size)
{
    switch (event) {
    case VOICE_NET_OTA_EVENT_BEGIN:
        queue_app_event_with_ota(APP_EVENT_OTA_BEGIN, written, size);
        break;
    case VOICE_NET_OTA_EVENT_PROGRESS:
        queue_app_event_with_ota(APP_EVENT_OTA_PROGRESS, written, size);
        break;
    case VOICE_NET_OTA_EVENT_DONE:
        queue_app_event_with_ota(APP_EVENT_OTA_DONE, written, size);
        break;
    case VOICE_NET_OTA_EVENT_FAILED:
        queue_app_event(APP_EVENT_OTA_END);
        break;
    }
}

// Park gate：录音 / BLE OTA / 主页图标传输期间拒绝启动 Wi-Fi OTA。
// 注意不能把 voice_net_ota_is_active() 放进来——它在 wifi_ota 被接受后就为 true，
// 自查会把本轮 OTA 自己挡掉。
bool wifi_ota_park_query(void)
{
    return !s_recording && !s_ota_updating && !voice_ble_ota_is_active() &&
           !voice_ble_home_icon_is_active();
}

// state_tx 订阅成功且初始突发发完后由 voice_ble 回调：让 voice_net 补推 wifi_status
// （连接那一刻 state_sub 还没置位，BleConnected 事件里发会因未订阅而丢）。
void on_ble_state_subscribed(void)
{
    voice_net_publish_status();
}

static void rollback_signoff_timer_cb(void *arg)
{
    (void)arg;
    // boot 无条件 mark 会让「能启动但不健康」的新固件立即被背书，坏固件永不回滚
    //（评审 A6）。延后窗口内任何复位 → 仍处 PENDING_VERIFY → bootloader 回滚到上一版。
    // 手动 ota_commit（control_rx）仍可立即签到，作为逃生门。
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "rollback signoff after %d ms stable uptime (A6)",
                 ROLLBACK_SIGNOFF_DELAY_MS);
    } else if (err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_INVALID_STATE) {
        ESP_LOGD(TAG, "rollback signoff no-op: %s", esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "rollback signoff failed: %s", esp_err_to_name(err));
    }
}

void app_ota_schedule_rollback_signoff(void)
{
    // A6：rollback 签到**延后**——原 boot 无条件 mark 让「能启动但不健康」的
    // 新固件立即被背书，坏固件永不回滚（评审 A6）。改为一次性定时器：稳定运行
    // ROLLBACK_SIGNOFF_DELAY_MS 后签到；窗口内复位则保持 PENDING_VERIFY →
    // bootloader 回滚。BLE OTA 与 COM 口烧录同样受益；手动 ota_commit 仍即时签到。
    // 定时器创建/启动任一失败 → 回退旧行为（立即签到）并大声报错：宁可退回
    //「坏固件不回滚」也不能让健康固件因超时被误回滚。
    const esp_timer_create_args_t rollback_args = {
        .callback = rollback_signoff_timer_cb,
        .name = "rollback_signoff",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t rollback_timer = NULL;
    esp_err_t rollback_err = esp_timer_create(&rollback_args, &rollback_timer);
    if (rollback_err == ESP_OK) {
        rollback_err = esp_timer_start_once(rollback_timer,
                                            ROLLBACK_SIGNOFF_DELAY_MS * 1000);
    }
    if (rollback_err == ESP_OK) {
        ESP_LOGI(TAG, "rollback signoff scheduled in %d ms (A6)",
                 ROLLBACK_SIGNOFF_DELAY_MS);
    } else {
        ESP_LOGE(TAG, "rollback signoff timer failed (%s); falling back to immediate mark",
                 esp_err_to_name(rollback_err));
        esp_err_t mark_err = esp_ota_mark_app_valid_cancel_rollback();
        if (mark_err != ESP_OK && mark_err != ESP_ERR_NOT_SUPPORTED &&
            mark_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "mark_valid failed: %s", esp_err_to_name(mark_err));
        }
    }
}
