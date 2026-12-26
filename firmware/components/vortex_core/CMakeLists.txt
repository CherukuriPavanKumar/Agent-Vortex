idf_component_register(
    SRCS "vortex_core.c" "vortex_boot_fx.c" "vortex_ring.c"
         "fonts/vx_font_mono_12.c" "fonts/vx_font_label_13.c"
         "fonts/vx_font_text_15.c" "fonts/vx_font_strong_15.c"
         "fonts/vx_font_timer_20.c" "fonts/vx_font_title_22.c"
         "fonts/vx_font_display_28.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__esp_lvgl_port lvgl__lvgl esp_timer
    PRIV_REQUIRES log
)
