/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Polished LVGL 8.3 UI Module
 *
 * Designed for 320x240 landscape SPI ILI9341 (non-touch, 3-button dock).
 * =============================================================================
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "vortex_buttons.h"
#include "vortex_core.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VORTEX_UI_STAGE_READY = 0,
    VORTEX_UI_STAGE_LISTENING,
    VORTEX_UI_STAGE_TRANSCRIBING,
    VORTEX_UI_STAGE_THINKING,
    VORTEX_UI_STAGE_STREAMING,
    VORTEX_UI_STAGE_REPLY,
    VORTEX_UI_STAGE_HITL,
    VORTEX_UI_STAGE_EXECUTING,
    VORTEX_UI_STAGE_ERROR,
    VORTEX_UI_STAGE_OFFLINE,
} vortex_ui_stage_t;

void vortex_ui_init(void);

void vortex_ui_set_boot_status(const vortex_core_boot_status_t *status);
void vortex_ui_set_net_state(bool online, const char *badge_text);
void vortex_ui_set_prompt(const char *prompt_text);

void vortex_ui_set_stage(vortex_ui_stage_t stage,
                         const char *title,
                         const char *body,
                         const char *badge,
                         const char *hint,
                         bool scroll_bottom);

void vortex_ui_set_hitl_countdown(uint32_t total_ms, uint32_t remaining_ms);
bool vortex_ui_scroll_next(void);
void vortex_ui_set_button_pressed(vortex_button_id_t id, bool pressed);

#ifdef __cplusplus
}
#endif
