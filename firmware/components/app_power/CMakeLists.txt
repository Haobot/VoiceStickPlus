idf_component_register(
    SRCS "app_power.c"
    INCLUDE_DIRS "include"
    REQUIRES app_logic app_gateway app_settings app_ota power_log voice_ble voice_net ui_status esp_timer esp_pm bmi270 stick_s3_board mini_encoder_c gateway
)
