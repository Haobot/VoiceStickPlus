idf_component_register(
    SRCS "voice_net.c" "voice_net_nvs.c" "voice_net_ota.c" "voice_net_ota_policy.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_netif esp_event app_update json mbedtls esp_http_client esp-tls esp_app_format esp_timer lwip
)
