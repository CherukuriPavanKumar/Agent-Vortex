idf_component_register(
    SRCS "vortex_core.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__esp_lvgl_port lvgl__lvgl esp_timer
    PRIV_REQUIRES log
)
