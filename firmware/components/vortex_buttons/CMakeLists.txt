idf_component_register(
    SRCS "vortex_buttons.c"
    INCLUDE_DIRS "include" "../../include"
    REQUIRES esp_driver_gpio freertos
    PRIV_REQUIRES esp_timer log
)

