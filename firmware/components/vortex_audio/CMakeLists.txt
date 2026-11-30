idf_component_register(
    SRCS "vortex_audio.c"
    INCLUDE_DIRS "include" "../../include"
    REQUIRES esp_driver_i2s esp_driver_gpio
    PRIV_REQUIRES esp_psram esp_rom log
)

