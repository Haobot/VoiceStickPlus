// app_settings.h — NVS 持久化的用户设置（从 main.c 的 NVS settings 域拆出）。
//
// 单一持有者 = g_app_settings。NVS namespace/key 与旧实现逐字一致：
//   voicestick / pickup_thr, usb_auto_off, tap_en, tap_lvl2, tap_lvl(legacy),
//   enc_led, enc_rec_gate
// 纯数值收敛（夹取/旧值迁移）在 app_logic 组件里，host 单测覆盖。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // 供电态（USB）自动关机开关：默认关闭（保持 USB 充电常亮行为）。
    bool usb_auto_off;
    // 敲击上/下/左/右映射：默认关闭（A12，protocol.md Default false）。
    bool tap_enabled;
    // 编码器录音灯颜色（0xRRGGBB，0=off）：默认红。
    uint32_t encoder_led_rgb;
    // 编码器录音门控：false 时编码器按下只发按键事件不启动录音。
    bool encoder_recording_gate;
} app_settings_state_t;

// 全局唯一设置状态（默认值与拆分前 main.c 的 static 初值一致）。
extern app_settings_state_t g_app_settings;

void app_settings_load_pickup_threshold(void);
void app_settings_save_pickup_threshold(int32_t threshold);
void app_settings_load_usb_auto_off(void);
void app_settings_save_usb_auto_off(void);
void app_settings_load_tap(void);
void app_settings_save_tap(int32_t sensitivity);
void app_settings_load_encoder(void);
void app_settings_save_encoder(void);

#ifdef __cplusplus
}
#endif