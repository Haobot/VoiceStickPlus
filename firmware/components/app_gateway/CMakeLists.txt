idf_component_register(
    SRCS "app_gateway.c"
    INCLUDE_DIRS "include"
    REQUIRES app_logic gateway audio_pipeline ui_status voice_ble esp_timer nvs_flash
)
