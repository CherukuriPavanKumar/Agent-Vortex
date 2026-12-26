/*
 * Agent Vortex Handheld (Vortex One) — boot sequence visuals (LVGL 8.3)
 *
 * Private to vortex_core. Call with the LVGL lock held.
 */

#pragma once

#include <stdint.h>
#include "lvgl.h"

#define VORTEX_BOOT_STATUS_MS   2950u   /* Status lines may start to appear       */
#define VORTEX_BOOT_END_MS      3900u   /* Exit starts: ring flies to home screen */
#define VORTEX_BOOT_EXIT_MS     380u

/* Full-screen effect layer. NULL if out of memory. */
lv_obj_t *vortex_boot_fx_create(lv_obj_t *parent);

/* Build the frame for `t_ms` since boot start and show it, with anything else pending. */
void vortex_boot_fx_tick(lv_obj_t *fx, uint32_t t_ms);
