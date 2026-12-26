/*
 * Agent Vortex Handheld (Vortex One) — Vortex Ring status indicator (LVGL 8.3)
 *
 * 60 canted blades around a solid core. All functions must be called with the
 * LVGL lock held (or from an LVGL timer/event callback).
 */

#pragma once

#include <stdint.h>
#include "lvgl.h"

/* Where the home screen shows its ring. The boot sequence hands over to it. */
#define VORTEX_HOME_RING_SIZE   124
#define VORTEX_HOME_RING_CX     67.5f
#define VORTEX_HOME_RING_CY     128.5f

typedef enum {
    VORTEX_RING_IDLE = 0,   /* Dim ring, four slowly breathing blades  */
    VORTEX_RING_SWEEP,      /* One comet: connecting / thinking        */
    VORTEX_RING_VOICE,      /* Blade length = mic level, fill = time   */
    VORTEX_RING_RIPPLE,     /* Five-lobed ripple: transcribing         */
    VORTEX_RING_RUN,        /* Two opposing, faster comets: executing  */
    VORTEX_RING_ERROR,      /* Static ring with a red-edged gap        */
    VORTEX_RING_OFFLINE,    /* Static sparse ring, red core            */
} vortex_ring_mode_t;

/* Create a size x size ring. Returns NULL if out of memory. */
lv_obj_t *vortex_ring_create(lv_obj_t *parent, lv_coord_t size);

void vortex_ring_set_mode(lv_obj_t *ring, vortex_ring_mode_t mode);

/* Live input for VORTEX_RING_VOICE: level 0..1000, time fill 0..1000. */
void vortex_ring_set_voice(lv_obj_t *ring, uint16_t level, uint16_t fill);

/* Advance the animation. Redraws only when a blade actually changed. */
void vortex_ring_tick(lv_obj_t *ring, uint32_t now_ms);
