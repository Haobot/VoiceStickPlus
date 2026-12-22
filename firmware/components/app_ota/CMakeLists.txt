idf_component_register(
    SRCS "app_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES app_logic app_gateway voice_ble voice_net
)
