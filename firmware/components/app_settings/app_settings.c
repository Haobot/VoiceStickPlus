#include "app_settings.h"

#include <inttypes.h>
#include <stdint.h>

#include "app_logic.h"
#include "bmi270.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "app_settings";

app_settings_state_t g_app_settings = {
    .usb_auto_off = false,
    .tap_enabled = false,
    .encoder_led_rgb = 0xFF0000u,
    .encoder_recording_gate = true,
};

void app_settings_load_pickup_threshold(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t threshold = (int32_t)BMI270_PICKUP_THRESHOLD_DEFAULT_LSB;
    if (err == ESP_OK) {
        err = nvs_get_i32(handle, "pickup_thr", &threshold);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load pickup threshold failed: %s", esp_err_to_name(err));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }

    threshold = app_clamp_i32(threshold,
                              (int32_t)BMI270_PICKUP_THRESHOLD_MIN_LSB,
                              (int32_t)BMI270_PICKUP_THRESHOLD_MAX_LSB);

    bmi270_set_pickup_threshold((float)threshold);
    ESP_LOGI(TAG, "pickup threshold loaded from nvs: %" PRId32, threshold);
}

void app_settings_save_pickup_threshold(int32_t threshold)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }

    err = nvs_set_i32(handle, "pickup_thr", threshold);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save pickup threshold failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit pickup threshold failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "pickup threshold saved to nvs: %" PRId32, threshold);
    }
    nvs_close(handle);
}

void app_settings_load_usb_auto_off(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        }
        return;
    }
    int32_t enabled = 0;
    err = nvs_get_i32(handle, "usb_auto_off", &enabled);
    if (err == ESP_OK) {
        g_app_settings.usb_auto_off = enabled != 0;
        ESP_LOGI(TAG, "usb_auto_off loaded from nvs: %d", g_app_settings.usb_auto_off);
    }
    nvs_close(handle);
}

void app_settings_save_usb_auto_off(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_i32(handle, "usb_auto_off", g_app_settings.usb_auto_off ? 1 : 0);
    if (err != ESP_OK) {
        nvs_close(handle);
        ESP_LOGW(TAG, "set usb_auto_off failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit usb_auto_off failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "usb_auto_off saved to nvs: %d", g_app_settings.usb_auto_off);
    }
    nvs_close(handle);
}

void app_settings_load_tap(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t enabled = 0;  // 默认关闭（A12：对齐 protocol.md Default false；仅 NVS
                          // 缺 key 时生效，用户已存值不受影响）
    int32_t sensitivity = 5;  // 默认档 5（对应原 medium 体验）
    bool migrated = false;
    if (err == ESP_OK) {
        esp_err_t e = nvs_get_i32(handle, "tap_en", &enabled);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load tap enabled failed: %s", esp_err_to_name(e));
        }
        // 优先读新 key tap_lvl2（用户面向 1..10）
        e = nvs_get_i32(handle, "tap_lvl2", &sensitivity);
        if (e == ESP_ERR_NVS_NOT_FOUND) {
            // 旧 key tap_lvl 存的是 0/1/2 索引（low/medium/high），一次性迁移到 1..10 尺度
            int32_t legacy = 0;
            e = nvs_get_i32(handle, "tap_lvl", &legacy);
            if (e == ESP_OK) {
                sensitivity = app_tap_sensitivity_from_legacy(legacy);
                migrated = true;
                ESP_LOGI(TAG, "tap sensitivity migrated from legacy %" PRId32 " to %" PRId32,
                         legacy, sensitivity);
            }
        } else if (e != ESP_OK) {
            ESP_LOGW(TAG, "load tap sensitivity failed: %s", esp_err_to_name(e));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }

    sensitivity = app_clamp_or_default_i32(sensitivity, 1, 10, 5);

    g_app_settings.tap_enabled = (enabled != 0);
    bmi270_set_tap_enabled(g_app_settings.tap_enabled);
    bmi270_set_tap_sensitivity((int)sensitivity);
    ESP_LOGI(TAG, "tap settings loaded from nvs: enabled=%d sensitivity=%" PRId32,
             g_app_settings.tap_enabled, sensitivity);

    // 迁移后持久化到新 key 并删除旧 key，避免重复迁移。
    if (migrated) {
        app_settings_save_tap(sensitivity);
        if (nvs_open("voicestick", NVS_READWRITE, &handle) == ESP_OK) {
            nvs_erase_key(handle, "tap_lvl");
            nvs_commit(handle);
            nvs_close(handle);
        }
    }
}

void app_settings_save_tap(int32_t sensitivity)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }

    if (g_app_settings.tap_enabled) {
        err = nvs_set_i32(handle, "tap_en", 1);
    } else {
        err = nvs_set_i32(handle, "tap_en", 0);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save tap enabled failed: %s", esp_err_to_name(err));
    }
    if (sensitivity >= 1 && sensitivity <= 10) {
        err = nvs_set_i32(handle, "tap_lvl2", sensitivity);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "save tap sensitivity failed: %s", esp_err_to_name(err));
        }
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit tap settings failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "tap settings saved to nvs: enabled=%d sensitivity=%" PRId32,
                 g_app_settings.tap_enabled ? 1 : 0, sensitivity);
    }
    nvs_close(handle);
}

void app_settings_load_encoder(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READONLY, &handle);
    int32_t led = (int32_t)0xFF0000;
    int32_t gate = 1;  // 默认开（录音语义）
    if (err == ESP_OK) {
        esp_err_t e = nvs_get_i32(handle, "enc_led", &led);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load encoder led failed: %s", esp_err_to_name(e));
        }
        e = nvs_get_i32(handle, "enc_rec_gate", &gate);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load encoder recording gate failed: %s", esp_err_to_name(e));
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
    }
    g_app_settings.encoder_led_rgb = ((uint32_t)led) & 0xFFFFFFu;
    g_app_settings.encoder_recording_gate = (gate != 0);
    ESP_LOGI(TAG, "encoder settings loaded from nvs: led=0x%06" PRIX32 " gate=%d",
             g_app_settings.encoder_led_rgb, g_app_settings.encoder_recording_gate ? 1 : 0);
}

void app_settings_save_encoder(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("voicestick", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "open nvs namespace failed: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_i32(handle, "enc_led", (int32_t)g_app_settings.encoder_led_rgb);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save encoder led failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }
    err = nvs_set_i32(handle, "enc_rec_gate", g_app_settings.encoder_recording_gate ? 1 : 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save encoder recording gate failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }
    err = nvs_commit(handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "commit encoder settings failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "encoder settings saved to nvs: led=0x%06" PRIX32 " gate=%d",
                 g_app_settings.encoder_led_rgb, g_app_settings.encoder_recording_gate ? 1 : 0);
    }
    nvs_close(handle);
}