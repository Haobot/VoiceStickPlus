#include "ui_status.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/lock.h>
#include <sys/param.h>
#include <unistd.h>

#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "stick_s3_board.h"
#include "ui_status_icons.h"

static const char *TAG = "ui_status";

#define LCD_HOST SPI2_HOST

#define LCD_H_RES 135
#define LCD_V_RES 240
#define LCD_X_GAP 52
#define LCD_Y_GAP 40

#define LCD_PIXEL_CLOCK_HZ (20 * 1000 * 1000)
#define LCD_CMD_BITS 8
#define LCD_PARAM_BITS 8
#define LCD_BACKLIGHT_PWM_HZ 5000
#define LCD_BACKLIGHT_PWM_MAX 255
#define LCD_BACKLIGHT_DEFAULT 128

#define LVGL_DRAW_BUF_LINES 24
#define LVGL_TICK_PERIOD_MS 10
#define LVGL_TASK_MAX_DELAY_MS 500
#define LVGL_TASK_MIN_DELAY_MS (1000 / CONFIG_FREERTOS_HZ)
#define LVGL_TASK_STACK_SIZE (5 * 1024)
#define LVGL_TASK_PRIORITY 2

#define LCD_BACKLIGHT_LEDC_MODE LEDC_LOW_SPEED_MODE
#define LCD_BACKLIGHT_LEDC_TIMER LEDC_TIMER_0
#define LCD_BACKLIGHT_LEDC_CHANNEL LEDC_CHANNEL_0
#define UI_STATUS_TEXT_MAX 32
#define UI_HINT_TEXT_MAX 96

static _lock_t s_lvgl_lock;
static bool s_ready;
static lv_display_t *s_display;
static esp_lcd_panel_handle_t s_panel;
static lv_obj_t *s_screen;
static lv_obj_t *s_top_label;
static lv_obj_t *s_gateway_label;

// ---- 运行时主页图标（BLE home_icon_*，见 ui_status.h）----
// 持久化到 storage SPIFFS（power_log 已挂载 /spiffs，直接 fopen 复用，不再注册）。
// s_custom_bg == 纯黑哨兵值表示「无自定义背景」——用户真选纯黑背景时文字配色按
// 深色背景处理（bg_is_dark 判定），仅丢失「恢复出厂浅蓝」这一可由 reset 达成的语义。
#define HOME_ICON_PATH "/spiffs/home_icon.bin"
#define HOME_ICON_TMP_PATH "/spiffs/home_icon.tmp"
#define HOME_ICON_MAX_BLOB (64 * 1024)

typedef struct __attribute__((packed)) {
    char magic[4];      // "VSI1"
    uint8_t version;    // 1
    uint8_t bg_rgb[3];  // 非息屏背景色（桌面端采样自图标边框）
    uint16_t width;
    uint16_t height;
    uint32_t data_size; // 像素字节数（当前客户端 112*112*4 = 50176）
} home_icon_header_t;   // 16B，总 blob = 16 + 50176 = 50192

static lv_color_t s_custom_bg;
static bool s_custom_bg_active;

static bool home_icon_custom_bg_active(void)
{
    return s_custom_bg_active;
}

static bool home_icon_bg_is_dark(void)
{
    const uint32_t lum = ((uint32_t)s_custom_bg.red * 299 +
                          (uint32_t)s_custom_bg.green * 587 +
                          (uint32_t)s_custom_bg.blue * 114) / 1000;
    return lum < 110;
}

// 校验 blob 头部与总长；通过则把像素交给 icons 组件并记录背景色（不触发重绘）。
static esp_err_t home_icon_load_state(const uint8_t *blob, uint32_t size)
{
    if (!blob || size <= sizeof(home_icon_header_t) || size > HOME_ICON_MAX_BLOB) {
        return ESP_ERR_INVALID_SIZE;
    }
    home_icon_header_t hdr;
    memcpy(&hdr, blob, sizeof(hdr));
    if (memcmp(hdr.magic, "VSI1", 4) != 0 || hdr.version != 1 ||
        hdr.width != 112 || hdr.height != 112 ||
        hdr.data_size != (uint32_t)(size - sizeof(hdr))) {
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_err_t err =
        ui_status_icons_set_custom(blob + sizeof(hdr), hdr.data_size);
    if (err != ESP_OK) {
        return err;
    }
    s_custom_bg = lv_color_hex(((uint32_t)hdr.bg_rgb[0] << 16) |
                               ((uint32_t)hdr.bg_rgb[1] << 8) | hdr.bg_rgb[2]);
    s_custom_bg_active = true;
    return ESP_OK;
}

// 启动恢复：ui_status_init 早期调用（power_log 已挂载 SPIFFS），仅装载状态，
// 不触发重绘（后续 create_status_ui/render 链路自然使用新图标与背景色）。
static void home_icon_load_persisted(void)
{
    FILE *f = fopen(HOME_ICON_PATH, "rb");
    if (!f) {
        return;  // 无自定义图标（默认路径，绝大多数启动）
    }
    uint8_t *blob = NULL;
    long len = 0;
    if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) > 0 &&
        len <= (long)HOME_ICON_MAX_BLOB && fseek(f, 0, SEEK_SET) == 0) {
        blob = malloc((size_t)len);
        if (blob && fread(blob, 1, (size_t)len, f) == (size_t)len) {
            const esp_err_t err = home_icon_load_state(blob, (uint32_t)len);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "home_icon restored from %s (%ld bytes)",
                         HOME_ICON_PATH, len);
            } else {
                ESP_LOGW(TAG, "home_icon file invalid (err=%d), using default",
                         (int)err);
            }
        } else {
            ESP_LOGW(TAG, "home_icon file read failed, using default");
        }
    }
    free(blob);
    fclose(f);
}

static lv_obj_t *s_ble_dot;
static lv_obj_t *s_imu_label;
static lv_obj_t *s_status_label;
static lv_obj_t *s_hint_label;
static lv_obj_t *s_battery_shell;
static lv_obj_t *s_battery_fill;
static lv_obj_t *s_battery_tip;
static lv_obj_t *s_battery_label;
static ui_status_icons_t s_icons;
static ui_status_icon_scene_t s_scene = UI_STATUS_ICON_BOOT;
static char s_status_text[UI_STATUS_TEXT_MAX] = "Booting";
static char s_hint_text[UI_HINT_TEXT_MAX] = "Starting up";
static char s_idle_hint_text[UI_HINT_TEXT_MAX] = "Hold to Talk";
static char s_device_name[16] = "BLE";
static bool s_dimmed;
static esp_timer_handle_t s_lvgl_tick_timer;
static int s_lvgl_tick_period_ms = LVGL_TICK_PERIOD_MS;

static bool notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                    esp_lcd_panel_io_event_data_t *edata,
                                    void *user_ctx)
{
    lv_display_t *display = (lv_display_t *)user_ctx;
    lv_display_flush_ready(display);
    return false;
}

static void lvgl_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel = lv_display_get_user_data(display);
    const int x1 = area->x1;
    const int x2 = area->x2;
    const int y1 = area->y1;
    const int y2 = area->y2;

    lv_draw_sw_rgb565_swap(px_map, (x2 - x1 + 1) * (y2 - y1 + 1));
    esp_lcd_panel_draw_bitmap(panel, x1, y1, x2 + 1, y2 + 1, px_map);
}

static void lvgl_tick_cb(void *arg)
{
    lv_tick_inc(s_lvgl_tick_period_ms);
}

static void lvgl_task(void *arg)
{
    while (true) {
        _lock_acquire(&s_lvgl_lock);
        uint32_t delay_ms = lv_timer_handler();
        _lock_release(&s_lvgl_lock);

        delay_ms = MAX(delay_ms, LVGL_TASK_MIN_DELAY_MS);
        delay_ms = MIN(delay_ms, LVGL_TASK_MAX_DELAY_MS);
        usleep(delay_ms * 1000);
    }
}

static lv_obj_t *create_blob(lv_obj_t *parent, int32_t w, int32_t h, lv_color_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, color, 0);
    return obj;
}

static void create_battery_ui(lv_obj_t *screen)
{
    s_battery_shell = lv_obj_create(screen);
    lv_obj_remove_style_all(s_battery_shell);
    lv_obj_set_size(s_battery_shell, 20, 10);
    lv_obj_set_style_radius(s_battery_shell, 3, 0);
    lv_obj_set_style_border_width(s_battery_shell, 1, 0);
    lv_obj_set_style_border_color(s_battery_shell, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_battery_shell, LV_OPA_TRANSP, 0);
    lv_obj_align(s_battery_shell, LV_ALIGN_TOP_RIGHT, -8, 4);

    s_battery_fill = lv_obj_create(s_battery_shell);
    lv_obj_remove_style_all(s_battery_fill);
    lv_obj_set_size(s_battery_fill, 12, 6);
    lv_obj_set_style_radius(s_battery_fill, 2, 0);
    lv_obj_set_style_bg_opa(s_battery_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_battery_fill, lv_color_hex(0x67c59b), 0);
    lv_obj_align(s_battery_fill, LV_ALIGN_LEFT_MID, 2, 0);

    s_battery_tip = lv_obj_create(screen);
    lv_obj_remove_style_all(s_battery_tip);
    lv_obj_set_size(s_battery_tip, 2, 5);
    lv_obj_set_style_radius(s_battery_tip, 2, 0);
    lv_obj_set_style_bg_opa(s_battery_tip, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_battery_tip, lv_color_hex(0x000000), 0);
    lv_obj_align_to(s_battery_tip, s_battery_shell, LV_ALIGN_OUT_RIGHT_MID, 1, 0);

    s_battery_label = lv_label_create(screen);
    lv_label_set_text(s_battery_label, "--%");
    lv_obj_set_style_text_color(s_battery_label, lv_color_hex(0x000000), 0);
    lv_obj_set_style_text_font(s_battery_label, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(s_battery_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_battery_label, 46);
    lv_obj_set_style_text_align(s_battery_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align_to(s_battery_label, s_battery_shell, LV_ALIGN_OUT_BOTTOM_RIGHT, 0, 6);
}

static void render_scene_locked(ui_status_icon_scene_t scene, const char *status, const char *hint)
{
    if (!s_ready) {
        return;
    }

    ui_status_icons_apply(&s_icons, scene);

    lv_label_set_text(s_status_label, status);
    lv_label_set_text(s_hint_label, hint ? hint : "");
    if (scene == UI_STATUS_ICON_ERROR) {
        lv_obj_set_height(s_hint_label, 42);
        lv_label_set_long_mode(s_hint_label, LV_LABEL_LONG_DOT);
        lv_obj_align(s_hint_label, LV_ALIGN_BOTTOM_MID, 0, -10);
    } else {
        lv_obj_set_height(s_hint_label, LV_SIZE_CONTENT);
        lv_label_set_long_mode(s_hint_label, LV_LABEL_LONG_WRAP);
        lv_obj_align(s_hint_label, LV_ALIGN_BOTTOM_MID, 0, -10);
    }

    const bool resting = scene == UI_STATUS_ICON_RESTING;
    const bool pairing = scene == UI_STATUS_ICON_PAIRING || scene == UI_STATUS_ICON_BOOT;
    const bool error = scene == UI_STATUS_ICON_ERROR;
    const bool dark_custom = !resting && home_icon_custom_bg_active() && home_icon_bg_is_dark();
    lv_color_t bg = resting ? lv_color_hex(0x1b2430)
                    : home_icon_custom_bg_active() ? s_custom_bg
                                                   : lv_color_hex(0xd8e6f0);
    // 深色自定义背景时文字切浅色系（沿用息屏配色），保证可读性；
    // 默认/浅色自定义背景下一律纯黑深色，避免浅灰字在更换图标或背景后看不清
    lv_color_t text = resting ? lv_color_hex(0xe8eef7)
                       : dark_custom ? lv_color_hex(0xe8eef7)
                                     : lv_color_hex(0x000000);
    lv_color_t muted = resting ? lv_color_hex(0xa8bad2)
                        : dark_custom ? lv_color_hex(0xa8bad2)
                                      : lv_color_hex(0x000000);
    lv_color_t hint_color = resting ? lv_color_hex(0xdfe9f8) : muted;
    lv_color_t ble = error ? lv_color_hex(0xf97373) :
                     pairing ? lv_color_hex(0x8fb8ff) :
                     lv_color_hex(0x55c98a);

    lv_obj_set_style_bg_color(s_screen, bg, 0);
    lv_obj_set_style_text_color(s_screen, text, 0);
    lv_obj_set_style_text_color(s_top_label, muted, 0);
    lv_obj_set_style_bg_color(s_ble_dot, ble, 0);
    lv_obj_set_style_text_color(s_status_label, text, 0);
    lv_obj_set_style_text_color(s_hint_label, hint_color, 0);
    lv_obj_set_style_text_color(s_battery_label, muted, 0);
    lv_obj_set_style_border_color(s_battery_shell, muted, 0);
    lv_obj_set_style_bg_color(s_battery_tip, muted, 0);
    lv_obj_set_style_text_color(s_imu_label, text, 0);
    lv_obj_set_style_text_color(s_gateway_label, muted, 0);

    ui_status_icons_start_anim(&s_icons, scene);
}

static void render_current_locked(void)
{
    if (s_dimmed) {
        render_scene_locked(UI_STATUS_ICON_RESTING, "Resting", "");
    } else {
        render_scene_locked(s_scene, s_status_text, s_hint_text);
    }
}

static void create_status_ui(void)
{
    s_screen = lv_display_get_screen_active(s_display);
    // 初始背景：自定义图标背景优先，否则出厂浅蓝（深色判定由 render 链路兜底）
    lv_obj_set_style_bg_color(s_screen,
                              home_icon_custom_bg_active() ? s_custom_bg
                                                           : lv_color_hex(0xd8e6f0),
                              0);
    lv_obj_set_style_text_color(s_screen,
                                home_icon_custom_bg_active() && home_icon_bg_is_dark()
                                    ? lv_color_hex(0xe8eef7)
                                    : lv_color_hex(0x000000),
                                0);
    lv_obj_set_style_pad_all(s_screen, 8, 0);

    s_top_label = lv_label_create(s_screen);
    lv_label_set_text(s_top_label, s_device_name);
    lv_obj_set_style_text_font(s_top_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_top_label, lv_color_hex(0x000000), 0);
    lv_label_set_long_mode(s_top_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_top_label, 72);
    lv_obj_align(s_top_label, LV_ALIGN_TOP_LEFT, 12, 2);

    s_ble_dot = create_blob(s_screen, 8, 8, lv_color_hex(0x8fb8ff));
    lv_obj_align(s_ble_dot, LV_ALIGN_TOP_LEFT, 0, 6);

    // 网关模式调试行：设备号正下方显示小米遥控器链路状态（RC: ok/lost/...）。
    // 小字号 + 左对齐窄宽度，避开右侧电量百分比与下方 IMU 行；普通模式为空串不显示。
    s_gateway_label = lv_label_create(s_screen);
    lv_label_set_text(s_gateway_label, "");
    lv_obj_set_style_text_font(s_gateway_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_gateway_label, lv_color_hex(0x000000), 0);
    lv_label_set_long_mode(s_gateway_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_gateway_label, 68);
    lv_obj_align(s_gateway_label, LV_ALIGN_TOP_LEFT, 12, 21);

    // 顶部 IMU 行：实时显示 XYZ 三轴加速度，多行大字。放在设备号/电池标题行下方，
    // 末尾经 lv_obj_move_foreground 提到最顶图层，确保不被状态图标遮挡。
    s_imu_label = lv_label_create(s_screen);
    lv_label_set_text(s_imu_label, "X: -- g\nY: -- g\nZ: -- g");
    lv_obj_set_style_text_font(s_imu_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_imu_label, lv_color_hex(0x000000), 0);
    lv_label_set_long_mode(s_imu_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_imu_label, LCD_H_RES - 16);
    lv_obj_set_style_text_align(s_imu_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_imu_label, LV_ALIGN_TOP_MID, 0, 38);

    create_battery_ui(s_screen);
    ui_status_icons_create(&s_icons, s_screen);

    s_status_label = lv_label_create(s_screen);
    lv_label_set_text(s_status_label, "Booting");
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(0x000000), 0);
    lv_obj_set_width(s_status_label, LCD_H_RES - 16);
    lv_obj_set_style_text_align(s_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_status_label, LV_ALIGN_TOP_MID, 0, 168);

    s_hint_label = lv_label_create(s_screen);
    lv_label_set_long_mode(s_hint_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint_label, LCD_H_RES - 16);
    lv_obj_set_style_text_align(s_hint_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_hint_label, lv_color_hex(0x000000), 0);
    lv_label_set_text(s_hint_label, "Starting up");
    lv_obj_align(s_hint_label, LV_ALIGN_BOTTOM_MID, 0, -10);

    // 提到最顶图层，确保 IMU 数值不被状态图标等后创建的元素遮挡。
    lv_obj_move_foreground(s_imu_label);

    s_ready = true;
    render_current_locked();
}

static void set_scene(ui_status_icon_scene_t scene, const char *status, const char *hint)
{
    _lock_acquire(&s_lvgl_lock);
    s_scene = scene;
    strlcpy(s_status_text, status ? status : "", sizeof(s_status_text));
    strlcpy(s_hint_text, hint ? hint : "", sizeof(s_hint_text));
    render_current_locked();
    _lock_release(&s_lvgl_lock);
}

esp_err_t ui_status_init(void)
{
    // 启动恢复持久化主页图标（power_log 已挂载 storage SPIFFS；无文件时静默用默认）
    home_icon_load_persisted();

    const ledc_timer_config_t backlight_timer = {
        .speed_mode = LCD_BACKLIGHT_LEDC_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LCD_BACKLIGHT_LEDC_TIMER,
        .freq_hz = LCD_BACKLIGHT_PWM_HZ,
        // RC_FAST clock remains active during light sleep, preventing backlight flicker
        .clk_cfg = LEDC_USE_RC_FAST_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&backlight_timer), TAG, "configure backlight timer");

    const ledc_channel_config_t backlight_channel = {
        .gpio_num = STICK_S3_PIN_LCD_BL,
        .speed_mode = LCD_BACKLIGHT_LEDC_MODE,
        .channel = LCD_BACKLIGHT_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LCD_BACKLIGHT_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
        .flags.output_invert = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&backlight_channel), TAG, "configure backlight channel");

    spi_bus_config_t bus_config = {
        .sclk_io_num = STICK_S3_PIN_LCD_SCK,
        .mosi_io_num = STICK_S3_PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LVGL_DRAW_BUF_LINES * sizeof(lv_color16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO),
                        TAG, "initialize lcd spi bus");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = STICK_S3_PIN_LCD_DC,
        .cs_gpio_num = STICK_S3_PIN_LCD_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = LCD_CMD_BITS,
        .lcd_param_bits = LCD_PARAM_BITS,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                                 &io_config, &io),
                        TAG, "create lcd panel io");

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = STICK_S3_PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_config, &s_panel),
                        TAG, "create st7789 panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "reset panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "init panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "invert panel colors");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, true, true), TAG, "mirror panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, LCD_X_GAP, LCD_Y_GAP), TAG, "set panel gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "turn display on");

    lv_init();
    s_display = lv_display_create(LCD_H_RES, LCD_V_RES);
    ESP_RETURN_ON_FALSE(s_display, ESP_ERR_NO_MEM, TAG, "create lvgl display");

    const size_t draw_buffer_size = LCD_H_RES * LVGL_DRAW_BUF_LINES * sizeof(lv_color16_t);
    void *buf1 = spi_bus_dma_memory_alloc(LCD_HOST, draw_buffer_size, 0);
    void *buf2 = spi_bus_dma_memory_alloc(LCD_HOST, draw_buffer_size, 0);
    ESP_RETURN_ON_FALSE(buf1 && buf2, ESP_ERR_NO_MEM, TAG, "allocate lvgl draw buffers");

    lv_display_set_buffers(s_display, buf1, buf2, draw_buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_user_data(s_display, s_panel);
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_display, lvgl_flush_cb);

    const esp_lcd_panel_io_callbacks_t callbacks = {
        .on_color_trans_done = notify_lvgl_flush_ready,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_register_event_callbacks(io, &callbacks, s_display),
                        TAG, "register lcd callbacks");

    const esp_timer_create_args_t tick_timer_args = {
        .callback = lvgl_tick_cb,
        .name = "lvgl_tick",
        .skip_unhandled_events = true,
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&tick_timer_args, &s_lvgl_tick_timer), TAG, "create lvgl tick");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(s_lvgl_tick_timer, LVGL_TICK_PERIOD_MS * 1000),
                        TAG, "start lvgl tick");

    _lock_acquire(&s_lvgl_lock);
    create_status_ui();
    _lock_release(&s_lvgl_lock);

    BaseType_t task_ok = xTaskCreate(lvgl_task, "lvgl", LVGL_TASK_STACK_SIZE,
                                     NULL, LVGL_TASK_PRIORITY, NULL);
    ESP_RETURN_ON_FALSE(task_ok == pdPASS, ESP_ERR_NO_MEM, TAG, "create lvgl task");

    ESP_RETURN_ON_ERROR(ui_status_set_brightness(LCD_BACKLIGHT_DEFAULT), TAG, "set backlight");
    ESP_LOGI(TAG, "display ready");
    return ESP_OK;
}

// 动态调整 LVGL tick 周期（ms）：S2 息屏降频（50ms）减少周期唤醒、让 light sleep 进得去；
// 退出 S2 恢复 10ms。仅在 S2 进出时调用，非高频路径。
esp_err_t ui_status_set_lvgl_tick_period_ms(int period_ms)
{
    if (!s_lvgl_tick_timer || period_ms <= 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_lvgl_tick_period_ms == period_ms) {
        return ESP_OK;
    }
    s_lvgl_tick_period_ms = period_ms;
    (void)esp_timer_stop(s_lvgl_tick_timer);
    return esp_timer_start_periodic(s_lvgl_tick_timer, (uint64_t)period_ms * 1000);
}

esp_err_t ui_status_set_brightness(uint8_t brightness)
{
    ESP_RETURN_ON_ERROR(ledc_set_duty(LCD_BACKLIGHT_LEDC_MODE,
                                      LCD_BACKLIGHT_LEDC_CHANNEL,
                                      brightness),
                        TAG, "set backlight duty");
    return ledc_update_duty(LCD_BACKLIGHT_LEDC_MODE, LCD_BACKLIGHT_LEDC_CHANNEL);
}

void ui_status_prepare_deep_sleep(void)
{
    (void)ui_status_set_brightness(0);

    _lock_acquire(&s_lvgl_lock);
    if (s_display) {
        esp_lcd_panel_handle_t panel = lv_display_get_user_data(s_display);
        if (panel) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_disp_on_off(panel, false));
        }
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_device_name(const char *device_name)
{
    strlcpy(s_device_name, device_name && device_name[0] ? device_name : "BLE",
            sizeof(s_device_name));

    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        lv_label_set_text(s_top_label, s_device_name);
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_advertising(void)
{
    ESP_LOGD(TAG, "advertising");
    set_scene(UI_STATUS_ICON_PAIRING, "Pairing", "Open the Mac app");
}

void ui_status_set_pairing(const char *device_name)
{
    ESP_LOGD(TAG, "pairing %s", device_name ? device_name : "");
    ui_status_set_device_name(device_name);
    set_scene(UI_STATUS_ICON_PAIRING, "Pairing", device_name ? device_name : "VS-0000");
}

void ui_status_set_idle_hint(const char *hint)
{
    _lock_acquire(&s_lvgl_lock);
    strlcpy(s_idle_hint_text, hint && hint[0] ? hint : "Hold to Talk", sizeof(s_idle_hint_text));
    if (s_scene == UI_STATUS_ICON_IDLE) {
        strlcpy(s_hint_text, s_idle_hint_text, sizeof(s_hint_text));
        render_current_locked();
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_gateway_link(const char *text)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        lv_label_set_text(s_gateway_label, text ? text : "");
    }
    _lock_release(&s_lvgl_lock);
}

// ---- 侧键切换器：目标预览浮窗（半透明衬底 + 居中目标名）----
// 懒创建（首次 show 时建），hide 只隐藏不销毁。
static lv_obj_t *s_switch_preview_box;
static lv_obj_t *s_switch_preview_label;

static void switch_preview_create_locked(void)
{
    if (s_switch_preview_box) {
        return;
    }
    s_switch_preview_box = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_switch_preview_box);
    lv_obj_set_size(s_switch_preview_box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_switch_preview_box, lv_color_hex(0x1b2430), 0);
    lv_obj_set_style_bg_opa(s_switch_preview_box, LV_OPA_70, 0);  // 半透明衬底
    lv_obj_set_style_radius(s_switch_preview_box, 10, 0);
    lv_obj_set_style_border_width(s_switch_preview_box, 1, 0);
    lv_obj_set_style_border_color(s_switch_preview_box, lv_color_hex(0x8fb8ff), 0);
    lv_obj_set_style_pad_all(s_switch_preview_box, 14, 0);
    lv_obj_align(s_switch_preview_box, LV_ALIGN_CENTER, 0, -34);
    lv_obj_add_flag(s_switch_preview_box, LV_OBJ_FLAG_HIDDEN);

    s_switch_preview_label = lv_label_create(s_switch_preview_box);
    lv_label_set_long_mode(s_switch_preview_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_switch_preview_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_switch_preview_label, lv_color_hex(0xffffff), 0);
    lv_obj_align(s_switch_preview_label, LV_ALIGN_CENTER, 0, 0);
}

void ui_status_show_switch_preview(const char *text)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        switch_preview_create_locked();
        lv_label_set_text(s_switch_preview_label, text ? text : "");
        lv_obj_clear_flag(s_switch_preview_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_switch_preview_box);
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_hide_switch_preview(void)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready && s_switch_preview_box) {
        lv_obj_add_flag(s_switch_preview_box, LV_OBJ_FLAG_HIDDEN);
    }
    _lock_release(&s_lvgl_lock);
}

// ---- P1 切换器：目标选择菜单（覆盖层）----
// 设计：一块半透明面板 + 标题 + 最多 4 行目标名；选中行用背景色高亮。
// 懒创建（首次 show 时建），hide 只隐藏不销毁，避免反复进出菜单产生碎片。
static lv_obj_t *s_menu_box;
static lv_obj_t *s_menu_title;
static lv_obj_t *s_menu_rows[UI_STATUS_MENU_MAX_ITEMS];
static int s_menu_count;
static int s_menu_selected;

static void menu_create_locked(void)
{
    if (s_menu_box) {
        return;
    }
    s_menu_box = lv_obj_create(s_screen);
    lv_obj_set_size(s_menu_box, LCD_H_RES - 16, 132);
    lv_obj_align(s_menu_box, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_menu_box, lv_color_hex(0xf7f2ec), 0);
    lv_obj_set_style_bg_opa(s_menu_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_menu_box, lv_color_hex(0x3f3440), 0);
    lv_obj_set_style_border_width(s_menu_box, 2, 0);
    lv_obj_set_style_radius(s_menu_box, 10, 0);
    lv_obj_set_style_pad_all(s_menu_box, 8, 0);
    lv_obj_clear_flag(s_menu_box, LV_OBJ_FLAG_SCROLLABLE);

    s_menu_title = lv_label_create(s_menu_box);
    lv_label_set_text(s_menu_title, "Select target");
    lv_obj_set_style_text_font(s_menu_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_menu_title, lv_color_hex(0x000000), 0);
    lv_obj_align(s_menu_title, LV_ALIGN_TOP_MID, 0, 0);

    for (int i = 0; i < UI_STATUS_MENU_MAX_ITEMS; i++) {
        s_menu_rows[i] = lv_label_create(s_menu_box);
        lv_label_set_text(s_menu_rows[i], "");
        lv_obj_set_style_text_font(s_menu_rows[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(s_menu_rows[i], lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(s_menu_rows[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_pad_hor(s_menu_rows[i], 6, 0);
        lv_obj_set_style_radius(s_menu_rows[i], 6, 0);
        lv_obj_set_width(s_menu_rows[i], LCD_H_RES - 48);
        lv_label_set_long_mode(s_menu_rows[i], LV_LABEL_LONG_CLIP);
        lv_obj_align(s_menu_rows[i], LV_ALIGN_TOP_MID, 0, 22 + i * 24);
        lv_obj_add_flag(s_menu_rows[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void menu_apply_selection_locked(void)
{
    for (int i = 0; i < UI_STATUS_MENU_MAX_ITEMS; i++) {
        if (!s_menu_rows[i]) continue;
        const bool active = i == s_menu_selected && i < s_menu_count;
        lv_obj_set_style_bg_opa(s_menu_rows[i], active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(s_menu_rows[i], lv_color_hex(0xd8c7b8), 0);
    }
}

void ui_status_menu_show(const char *const *items, int count, int selected)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        menu_create_locked();
        if (count > UI_STATUS_MENU_MAX_ITEMS) count = UI_STATUS_MENU_MAX_ITEMS;
        s_menu_count = count < 0 ? 0 : count;
        s_menu_selected = selected < 0 ? 0 : (selected >= s_menu_count ? s_menu_count - 1 : selected);
        for (int i = 0; i < UI_STATUS_MENU_MAX_ITEMS; i++) {
            if (!s_menu_rows[i]) continue;
            if (i < s_menu_count) {
                lv_label_set_text(s_menu_rows[i], items && items[i] ? items[i] : "?");
                lv_obj_clear_flag(s_menu_rows[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_menu_rows[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        menu_apply_selection_locked();
        lv_obj_clear_flag(s_menu_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_menu_box);
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_menu_set_selection(int selected)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready && s_menu_box) {
        s_menu_selected = selected < 0 ? 0 : (selected >= s_menu_count ? s_menu_count - 1 : selected);
        menu_apply_selection_locked();
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_menu_hide(void)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready && s_menu_box) {
        lv_obj_add_flag(s_menu_box, LV_OBJ_FLAG_HIDDEN);
    }
    _lock_release(&s_lvgl_lock);
}

bool ui_status_menu_visible(void)
{
    bool visible = false;
    _lock_acquire(&s_lvgl_lock);
    if (s_ready && s_menu_box) {
        visible = !lv_obj_has_flag(s_menu_box, LV_OBJ_FLAG_HIDDEN);
    }
    _lock_release(&s_lvgl_lock);
    return visible;
}

void ui_status_set_idle(void)
{
    ESP_LOGD(TAG, "idle");
    set_scene(UI_STATUS_ICON_IDLE, "Ready", s_idle_hint_text);
}

void ui_status_set_air_mouse(void)
{
    ESP_LOGD(TAG, "air mouse");
    set_scene(UI_STATUS_ICON_AIR_MOUSE, "Air Mouse", "Side key to exit");
}

void ui_status_set_idle_dimmed(bool dimmed)
{
    ESP_LOGD(TAG, "idle dimmed=%d", dimmed);
    _lock_acquire(&s_lvgl_lock);
    if (s_dimmed != dimmed) {
        s_dimmed = dimmed;
        render_current_locked();
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_recording(uint32_t session_id)
{
    ESP_LOGD(TAG, "recording session %" PRIu32, session_id);
    (void)session_id;

    _lock_acquire(&s_lvgl_lock);
    s_scene = UI_STATUS_ICON_RECORDING;
    strlcpy(s_status_text, "Listening", sizeof(s_status_text));
    strlcpy(s_hint_text, "Speak now", sizeof(s_hint_text));
    render_current_locked();
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_battery(int level_percent, bool charging, bool usb_powered)
{
    if (level_percent < 0) {
        level_percent = 0;
    } else if (level_percent > 100) {
        level_percent = 100;
    }

    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        const int fill_width = MAX(2, (level_percent * 14) / 100);
        lv_obj_set_width(s_battery_fill, fill_width);
        lv_obj_set_style_bg_color(s_battery_fill,
                                  level_percent <= 20 ? lv_color_hex(0xf97373) :
                                  charging || usb_powered ? lv_color_hex(0x5ec4ff) :
                                  lv_color_hex(0x67c59b),
                                  0);
        lv_label_set_text_fmt(s_battery_label, "%d%%", level_percent);
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_partial_text(const char *text)
{
    ESP_LOGD(TAG, "partial: %s", text ? text : "");
    set_scene(UI_STATUS_ICON_TRANSCRIBING, "Thinking", text ? text : "");
}

void ui_status_set_imu_text(const char *text)
{
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        lv_label_set_text(s_imu_label, text ? text : "");
    }
    _lock_release(&s_lvgl_lock);
}

void ui_status_set_orientation(bool upside_down)
{
    if (!s_display || !s_panel) {
        return;
    }

    _lock_acquire(&s_lvgl_lock);

    lv_display_rotation_t rotation = upside_down
        ? LV_DISPLAY_ROTATION_180
        : LV_DISPLAY_ROTATION_0;

    // 当前初始化使用 mirror(true,true)。LVGL 软件旋转 180° 会翻转坐标方向，
    // 因此把 mirror 取反，使物理扫描方向与渲染方向一致。
    bool mirror_x = !upside_down;
    bool mirror_y = !upside_down;

    lv_display_set_rotation(s_display, rotation);
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, mirror_x, mirror_y));

    _lock_release(&s_lvgl_lock);
}

// ---- 运行时主页图标公共入口（main.c home_icon_* 回调，app 任务内调用）----
esp_err_t ui_status_home_icon_apply(const uint8_t *blob, uint32_t size)
{
    const esp_err_t err = home_icon_load_state(blob, size);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "home_icon apply rejected: size=%" PRIu32 " err=%d", size,
                 (int)err);
        return err;
    }
    // 持久化（.tmp + rename 断电一致）；写失败不回滚已生效的运行时状态——
    // 重启后回落默认图标属于可接受的降级，status 回执为 "io"。
    FILE *f = fopen(HOME_ICON_TMP_PATH, "wb");
    if (!f) {
        ESP_LOGW(TAG, "home_icon persist: open %s failed", HOME_ICON_TMP_PATH);
        return ESP_FAIL;
    }
    const size_t written = fwrite(blob, 1, size, f);
    const bool flush_ok = (written == size) && (fflush(f) == 0);
    fclose(f);
    if (!flush_ok || rename(HOME_ICON_TMP_PATH, HOME_ICON_PATH) != 0) {
        remove(HOME_ICON_TMP_PATH);
        ESP_LOGW(TAG, "home_icon persist failed (written=%u/%" PRIu32 ")",
                 (unsigned)written, size);
        return ESP_FAIL;
    }
    // 立即重绘（图标 + 非息屏背景色 + 文字配色）
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        render_current_locked();
    }
    _lock_release(&s_lvgl_lock);
    ESP_LOGI(TAG, "home_icon applied (%" PRIu32 " bytes, bg #%02X%02X%02X)", size,
             s_custom_bg.red, s_custom_bg.green, s_custom_bg.blue);
    return ESP_OK;
}

esp_err_t ui_status_home_icon_reset(void)
{
    remove(HOME_ICON_PATH);
    ui_status_icons_clear_custom();
    s_custom_bg_active = false;
    s_custom_bg = lv_color_hex(0);
    _lock_acquire(&s_lvgl_lock);
    if (s_ready) {
        render_current_locked();
    }
    _lock_release(&s_lvgl_lock);
    ESP_LOGI(TAG, "home_icon reset to default");
    return ESP_OK;
}

void ui_status_set_ota_progress(uint32_t written, uint32_t size)
{
    char hint[32];
    uint32_t percent = 0;
    if (size > 0) {
        percent = MIN(100, (written * 100) / size);
    }
    snprintf(hint, sizeof(hint), "%" PRIu32 "%%", percent);
    set_scene(UI_STATUS_ICON_TRANSCRIBING, "Updating", hint);
}

void ui_status_set_ota_rebooting(void)
{
    set_scene(UI_STATUS_ICON_TRANSCRIBING, "Rebooting", "Firmware updated");
}

void ui_status_set_error(const char *message)
{
    ESP_LOGE(TAG, "%s", message ? message : "unknown error");
    set_scene(UI_STATUS_ICON_ERROR, "", message ? message : "Unknown error");
}
