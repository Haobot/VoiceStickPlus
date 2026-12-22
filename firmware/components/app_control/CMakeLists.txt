idf_component_register(
    SRCS "app_control.c"
    INCLUDE_DIRS "include"
    REQUIRES button app_logic app_gateway app_settings app_ota app_power audio_pipeline gateway ui_status voice_ble voice_net bmi270 esp_timer nvs_flash
)
