/*
 * =============================================================================
 * Agent Vortex Handheld — Vortex Core Visual Identity & Boot Animation Component
 *
 * Implements the "VORTEX GENESIS" 4-second cinematic boot animation, defines the
 * state architecture for all future Agent Vortex core states, and holds the
 * shared visual identity: the Vortex Ring (vortex_ring.h) and the Geist fonts.
 *
 * Palette ("Vortex Ring"):
 *   Background   : #000000
 *   Lines        : #303030
 *   Secondary    : #888888
 *   Primary      : #F0F0F0
 *   Accent       : #E89838   (mic live / approval)
 *   Fault        : #E04848
 * =============================================================================
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VORTEX_CORE_STATE_BOOTING = 0,
    VORTEX_CORE_STATE_IDLE,
    VORTEX_CORE_STATE_LISTENING,
    VORTEX_CORE_STATE_PLANNING,
    VORTEX_CORE_STATE_EXECUTING,
    VORTEX_CORE_STATE_APPROVAL,
    VORTEX_CORE_STATE_RESPONDING,
    VORTEX_CORE_STATE_ERROR,
    VORTEX_CORE_STATE_COUNT
} vortex_core_state_t;

typedef enum {
    VORTEX_BOOT_NET_CONNECTING = 0,
    VORTEX_BOOT_NET_CONNECTED,
    VORTEX_BOOT_NET_OFFLINE,
} vortex_boot_net_state_t;

typedef enum {
    VORTEX_BOOT_AGENT_PENDING = 0,
    VORTEX_BOOT_AGENT_CONNECTING,
    VORTEX_BOOT_AGENT_ONLINE,
    VORTEX_BOOT_AGENT_OFFLINE,
} vortex_boot_agent_state_t;

typedef struct {
    bool display_ready;
    bool core_initialized;
    vortex_boot_net_state_t   net_state;
    vortex_boot_agent_state_t agent_state;
} vortex_core_boot_status_t;

typedef struct {
    uint32_t primary_color;
    uint32_t secondary_color;
    uint32_t accent_color;
    uint16_t spin_speed_deg_s;
    uint16_t breath_period_ms;
    bool     orbit_particles;
    bool     audio_reactive;
    bool     broken_ring;
} vortex_core_state_profile_t;

typedef void (*vortex_core_boot_done_cb_t)(void *user_ctx);

/**
 * Start the non-blocking VORTEX GENESIS boot animation overlay on `parent`.
 * Runs once per boot (replays are ignored automatically once completed).
 * Caller must hold the LVGL lock or let the function acquire it (`lock_lvgl=false`
 * when called inside an already locked UI init block).
 */
esp_err_t vortex_core_start_boot(lv_obj_t *parent,
                                 const vortex_core_boot_status_t *initial_status,
                                 vortex_core_boot_done_cb_t on_done,
                                 void *user_ctx,
                                 bool lock_lvgl);

/**
 * Update live hardware / network / agent boot statuses asynchronously from any task.
 */
void vortex_core_set_boot_status(const vortex_core_boot_status_t *status);

/**
 * Transition Vortex Core state / inspect future state profile parameters.
 */
void vortex_core_set_state(vortex_core_state_t state);
vortex_core_state_t vortex_core_get_state(void);
const vortex_core_state_profile_t *vortex_core_get_profile(vortex_core_state_t state);

/**
 * Feed or read live audio energy [0..1000] for future LISTENING reactivity.
 */
void     vortex_core_set_audio_level(uint16_t level_0_1000);
uint16_t vortex_core_get_audio_level(void);

bool vortex_core_is_boot_active(void);
void vortex_core_destroy(bool lock_lvgl);

#ifdef __cplusplus
}
#endif
