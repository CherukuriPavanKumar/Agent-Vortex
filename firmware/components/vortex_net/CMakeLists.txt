idf_component_register(
    SRCS "vortex_net.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event esp_http_client espressif__cjson nvs_flash
    PRIV_REQUIRES esp_psram log
)
