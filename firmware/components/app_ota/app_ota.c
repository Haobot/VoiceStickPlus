#include "app_ota.h"

#include "app_gateway.h"  // queue_app_event (main.c 定义)
#include "voice_ble.h"
#include "voice_net.h"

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
