idf_component_register(
    SRCS "ui_status.c" "ui_status_icons.c"
    INCLUDE_DIRS "include" "."
    EMBED_FILES
        "assets/sea_lantern_argb8888.bin"
    REQUIRES driver esp_driver_ledc esp_lcd esp_timer stick_s3_board lvgl esp_app_format
)
