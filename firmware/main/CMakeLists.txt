idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES app_logic app_settings app_control app_gateway app_ota app_power stick_s3_board voice_ble voice_net audio_pipeline ui_status button esp_pm esp_timer json bmi270 mini_encoder_c power_log gateway
)
