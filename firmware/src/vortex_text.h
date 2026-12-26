/*
 * Agent Vortex Handheld (Vortex One) — wrapped, styled text view (LVGL 8.3)
 *
 * All functions must be called with the LVGL lock held.
 */

#pragma once

#include "lvgl.h"

/* Inline marks understood inside the text. Never part of visible content. */
#define VT_BODY     '\x01'  /* Following text: regular weight, body colour  */
#define VT_STRONG   '\x02'  /* Following text: strong weight, bright colour */
#define VT_DIM      '\x03'  /* Following text: regular weight, dim colour   */
#define VT_HANG     '\x04'  /* Wrapped lines of this paragraph start here   */

typedef struct {
    const lv_font_t *regular;
    const lv_font_t *strong;    /* Must share the regular font's baseline */
    lv_color_t       body, bright, dim;
    lv_coord_t       line_h;
} vortex_text_style_t;

/* Text view of fixed width; its height follows the content. NULL if out of memory. */
lv_obj_t *vortex_text_create(lv_obj_t *parent, lv_coord_t width, size_t cap,
                             const vortex_text_style_t *style);

void vortex_text_set(lv_obj_t *obj, const char *text);
