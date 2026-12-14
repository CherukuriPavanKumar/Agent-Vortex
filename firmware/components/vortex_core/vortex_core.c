/*
 * =============================================================================
 * Agent Vortex Handheld — Vortex Core Visual Identity & Genesis Boot Sequencer
 *
 * Implements the 4-second procedural "VORTEX GENESIS" boot experience using
 * native LVGL 8.3 objects (arcs, reusable particle circles, custom-drawn
 * asymmetrical logarithmic spiral arms, and lv_anim choreography) with localized
 * invalidation at ~25 FPS.
 *
 * Architecture also preserves state profiles for future live core states:
 * IDLE, LISTENING, PLANNING, EXECUTING, APPROVAL, RESPONDING, ERROR.
 * =============================================================================
 */

#include "vortex_core.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"

static const char *TAG = "VORTEX_CORE";

/* ── Palette ("Vortex Midnight") ─────────────────────────────────────────── */
#define COL_VM_BG          0x080F1C
#define COL_VM_SURFACE     0x111B2B
#define COL_VM_BORDER      0x1E2F49
#define COL_VM_CYAN        0x24D6E7
#define COL_VM_BLUE        0x397BFF
#define COL_VM_VIOLET      0x8B7CFF
#define COL_VM_WHITE       0xF0F6FC
#define COL_VM_SUCCESS     0x39D6A3
#define COL_VM_AMBER       0xF59E0B
#define COL_VM_ERROR       0xEF4444
#define COL_VM_MUTED       0x7A8CA8

/* ── Screen & Choreography Timing ────────────────────────────────────────── */
#define VM_SCREEN_W        320
#define VM_SCREEN_H        240
#define VM_CENTER_X        (VM_SCREEN_W / 2)
#define VM_START_CENTER_Y  112
#define VM_FINAL_CENTER_Y  56

#define VM_FIELD_SZ        148
#define VM_TIMER_MS        40      /* ~25 FPS */
#define VM_BOOT_FADE_MS    4000u   /* Phase 6 completes ~4.0 s */
#define VM_FADE_DUR_MS     380u

#define VM_PARTICLE_COUNT  12
#define VM_ARM_COUNT       3
#define VM_ARM_SEGMENTS    14

#define VM_PI              3.14159265f
#define VM_TWO_PI          6.283185307f

/* ── Future State Profile Table (Architecture Preservation) ──────────────── */
static const vortex_core_state_profile_t s_state_profiles[VORTEX_CORE_STATE_COUNT] = {
    [VORTEX_CORE_STATE_BOOTING] = {
        .primary_color    = COL_VM_CYAN,
        .secondary_color  = COL_VM_BLUE,
        .accent_color     = COL_VM_VIOLET,
        .spin_speed_deg_s = 140,
        .breath_period_ms = 2200,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_IDLE] = {
        .primary_color    = COL_VM_CYAN,
        .secondary_color  = COL_VM_BLUE,
        .accent_color     = COL_VM_VIOLET,
        .spin_speed_deg_s = 42,
        .breath_period_ms = 2800,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_LISTENING] = {
        .primary_color    = COL_VM_CYAN,
        .secondary_color  = COL_VM_WHITE,
        .accent_color     = COL_VM_BLUE,
        .spin_speed_deg_s = 110,
        .breath_period_ms = 900,
        .orbit_particles  = true,
        .audio_reactive   = true,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_PLANNING] = {
        .primary_color    = COL_VM_VIOLET,
        .secondary_color  = COL_VM_CYAN,
        .accent_color     = COL_VM_BLUE,
        .spin_speed_deg_s = 135,
        .breath_period_ms = 1400,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_EXECUTING] = {
        .primary_color    = COL_VM_CYAN,
        .secondary_color  = COL_VM_BLUE,
        .accent_color     = COL_VM_WHITE,
        .spin_speed_deg_s = 260,
        .breath_period_ms = 800,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_APPROVAL] = {
        .primary_color    = COL_VM_AMBER,
        .secondary_color  = COL_VM_WHITE,
        .accent_color     = COL_VM_AMBER,
        .spin_speed_deg_s = 75,
        .breath_period_ms = 1600,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_RESPONDING] = {
        .primary_color    = COL_VM_CYAN,
        .secondary_color  = COL_VM_SUCCESS,
        .accent_color     = COL_VM_BLUE,
        .spin_speed_deg_s = 70,
        .breath_period_ms = 1800,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_ERROR] = {
        .primary_color    = COL_VM_ERROR,
        .secondary_color  = COL_VM_VIOLET,
        .accent_color     = COL_VM_ERROR,
        .spin_speed_deg_s = 24,
        .breath_period_ms = 1100,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = true,
    },
};

/* ── Particle Definition ─────────────────────────────────────────────────── */
typedef struct {
    lv_obj_t *obj;
    float     base_angle;
    float     start_r;
    float     spin_gain;
    uint32_t  start_ms;
    uint32_t  travel_ms;
    uint8_t   size;
    uint8_t   max_opa;
    uint8_t   cycles_done;
} vortex_particle_t;

/* ── Core Module State ───────────────────────────────────────────────────── */
static vortex_core_state_t       s_core_state   = VORTEX_CORE_STATE_IDLE;
static vortex_core_boot_status_t s_boot_status  = {
    .display_ready    = false,
    .core_initialized = false,
    .net_state        = VORTEX_BOOT_NET_CONNECTING,
    .agent_state      = VORTEX_BOOT_AGENT_PENDING,
};
static uint16_t                  s_audio_level  = 0;
static bool                      s_boot_played  = false;
static bool                      s_boot_active  = false;
static bool                      s_boot_fading  = false;
static vortex_core_boot_done_cb_t s_done_cb     = NULL;
static void                      *s_done_ctx    = NULL;

/* Boot Animation Widgets (all cleaned up cleanly on exit) */
static lv_obj_t   *s_genesis_layer = NULL;
static lv_obj_t   *s_ring_pulse    = NULL;
static lv_obj_t   *s_ring_outer    = NULL;
static lv_obj_t   *s_ring_inner    = NULL;
static lv_obj_t   *s_vortex_field  = NULL;
static lv_obj_t   *s_core_halo     = NULL;
static lv_obj_t   *s_singularity   = NULL;
static lv_obj_t   *s_core_spark    = NULL;
static lv_obj_t   *s_flash_disc    = NULL;

static lv_obj_t   *s_id_title      = NULL;
static lv_obj_t   *s_id_rule       = NULL;
static lv_obj_t   *s_id_sub        = NULL;

static lv_obj_t   *s_status_card   = NULL;
static lv_obj_t   *s_dot_dsp       = NULL;
static lv_obj_t   *s_lbl_dsp       = NULL;
static lv_obj_t   *s_dot_core      = NULL;
static lv_obj_t   *s_lbl_core      = NULL;
static lv_obj_t   *s_dot_net       = NULL;
static lv_obj_t   *s_lbl_net       = NULL;
static lv_obj_t   *s_dot_agent     = NULL;
static lv_obj_t   *s_lbl_agent     = NULL;

static vortex_particle_t s_particles[VM_PARTICLE_COUNT];
static lv_timer_t       *s_genesis_timer = NULL;

/* Live Kinematic Parameters */
static int64_t  s_boot_start_us     = 0;
static int64_t  s_last_tick_us      = 0;
static int16_t  s_center_y          = VM_START_CENTER_Y;
static float    s_arm_angle[VM_ARM_COUNT] = { 0.0f, 0.0f, 0.0f };
static float    s_arm_bloom         = 0.0f;
static float    s_arm_scale         = 1.0f;
static uint8_t  s_arm_opa           = 0;
static float    s_ring_outer_deg    = 25.0f;
static float    s_ring_inner_deg    = 200.0f;
static bool     s_phase1_pulse_done = false;
static bool     s_phase4_ignited    = false;
static bool     s_phase5_moved      = false;

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static float clampf_01(float v)
{
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float ease_out_cubic(float t)
{
    float inv = 1.0f - clampf_01(t);
    return 1.0f - inv * inv * inv;
}

static float ease_in_quad(float t)
{
    float x = clampf_01(t);
    return x * x;
}

static void place_centered(lv_obj_t *obj, int16_t cx, int16_t cy, lv_coord_t w, lv_coord_t h)
{
    if (!obj) return;
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, (lv_coord_t)(cx - w / 2), (lv_coord_t)(cy - h / 2));
}

static void sync_vortex_positions(lv_coord_t outer_sz,
                                  lv_coord_t inner_sz,
                                  lv_coord_t halo_sz,
                                  lv_coord_t core_sz,
                                  lv_coord_t spark_sz)
{
    place_centered(s_vortex_field, VM_CENTER_X, s_center_y, VM_FIELD_SZ, VM_FIELD_SZ);
    place_centered(s_ring_outer,   VM_CENTER_X, s_center_y, outer_sz, outer_sz);
    place_centered(s_ring_inner,   VM_CENTER_X, s_center_y, inner_sz, inner_sz);
    place_centered(s_core_halo,    VM_CENTER_X, s_center_y, halo_sz,  halo_sz);
    place_centered(s_singularity,  VM_CENTER_X, s_center_y, core_sz,  core_sz);
    place_centered(s_core_spark,   VM_CENTER_X, s_center_y, spark_sz, spark_sz);
}

static void refresh_status_widgets(void)
{
    if (!s_status_card) return;

    if (s_dot_dsp && s_lbl_dsp) {
        uint32_t c = s_boot_status.display_ready ? COL_VM_SUCCESS : COL_VM_CYAN;
        lv_obj_set_style_bg_color(s_dot_dsp, lv_color_hex(c), 0);
        lv_label_set_text(s_lbl_dsp, s_boot_status.display_ready ? "Display Ready" : "Display Init");
        lv_obj_set_style_text_color(s_lbl_dsp,
            lv_color_hex(s_boot_status.display_ready ? COL_VM_WHITE : COL_VM_MUTED), 0);
    }

    if (s_dot_core && s_lbl_core) {
        uint32_t c = s_boot_status.core_initialized ? COL_VM_SUCCESS : COL_VM_CYAN;
        lv_obj_set_style_bg_color(s_dot_core, lv_color_hex(c), 0);
        lv_label_set_text(s_lbl_core, s_boot_status.core_initialized ? "Core Initialized" : "Core Starting");
        lv_obj_set_style_text_color(s_lbl_core,
            lv_color_hex(s_boot_status.core_initialized ? COL_VM_WHITE : COL_VM_MUTED), 0);
    }

    if (s_dot_net && s_lbl_net) {
        uint32_t c = COL_VM_CYAN;
        const char *txt = "Net Connecting";
        if (s_boot_status.net_state == VORTEX_BOOT_NET_CONNECTED) {
            c = COL_VM_SUCCESS;
            txt = "Net Connected";
        } else if (s_boot_status.net_state == VORTEX_BOOT_NET_OFFLINE) {
            c = COL_VM_ERROR;
            txt = "Net Offline";
        }
        lv_obj_set_style_bg_color(s_dot_net, lv_color_hex(c), 0);
        lv_label_set_text(s_lbl_net, txt);
        lv_obj_set_style_text_color(s_lbl_net,
            lv_color_hex(s_boot_status.net_state == VORTEX_BOOT_NET_OFFLINE ? COL_VM_ERROR : COL_VM_WHITE), 0);
    }

    if (s_dot_agent && s_lbl_agent) {
        uint32_t c = COL_VM_VIOLET;
        const char *txt = "Agent Standby";
        if (s_boot_status.agent_state == VORTEX_BOOT_AGENT_CONNECTING) {
            c = COL_VM_CYAN;
            txt = "Agent Syncing";
        } else if (s_boot_status.agent_state == VORTEX_BOOT_AGENT_ONLINE) {
            c = COL_VM_SUCCESS;
            txt = "Agent Online";
        } else if (s_boot_status.agent_state == VORTEX_BOOT_AGENT_OFFLINE) {
            c = COL_VM_ERROR;
            txt = "Agent Offline";
        }
        lv_obj_set_style_bg_color(s_dot_agent, lv_color_hex(c), 0);
        lv_label_set_text(s_lbl_agent, txt);
        lv_obj_set_style_text_color(s_lbl_agent,
            lv_color_hex(s_boot_status.agent_state == VORTEX_BOOT_AGENT_OFFLINE ? COL_VM_ERROR : COL_VM_WHITE), 0);
    }
}

/* ── Custom LVGL Draw Handler: 3 Asymmetrical Logarithmic Spiral Arms ────── */

static void vortex_field_draw_cb(lv_event_t *e)
{
    if (s_arm_opa == 0 || s_arm_bloom <= 0.02f) return;

    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *draw_ctx = lv_event_get_draw_ctx(e);
    if (!obj || !draw_ctx) return;

    lv_opa_t parent_opa = lv_obj_get_style_opa_recursive(obj, LV_PART_MAIN);
    if (parent_opa <= 2) return;

    float cx = 0.5f * (float)(obj->coords.x1 + obj->coords.x2);
    float cy = 0.5f * (float)(obj->coords.y1 + obj->coords.y2);

    /* Three asymmetrical logarithmic spiral arms: cyan, electric blue, violet */
    static const struct {
        float    base_theta;
        float    sweep_rad;
        float    reach_px;
        uint32_t col_wake;
        uint32_t col_core;
    } arm_cfg[VM_ARM_COUNT] = {
        { 0.00f, 3.98f, 60.0f, COL_VM_CYAN,   COL_VM_WHITE },
        { 1.92f, 3.55f, 52.0f, COL_VM_BLUE,   COL_VM_CYAN  },
        { 4.08f, 4.38f, 65.0f, COL_VM_VIOLET, COL_VM_BLUE  },
    };

    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.round_start = 1;
    dsc.round_end   = 1;

    float r_inner = 6.5f * s_arm_scale;
    if (r_inner < 3.5f) r_inner = 3.5f;

    for (int a = 0; a < VM_ARM_COUNT; a++) {
        float r_max = arm_cfg[a].reach_px * s_arm_scale;
        if (r_max <= r_inner + 2.0f) r_max = r_inner + 2.0f;
        float log_span = logf(r_max / r_inner);

        lv_point_t pts[VM_ARM_SEGMENTS + 1];
        for (int k = 0; k <= VM_ARM_SEGMENTS; k++) {
            float u = ((float)k / (float)VM_ARM_SEGMENTS) * s_arm_bloom;
            float r = r_inner * expf(log_span * u);
            float th = arm_cfg[a].base_theta + s_arm_angle[a] + arm_cfg[a].sweep_rad * u;
            pts[k].x = (lv_coord_t)(cx + cosf(th) * r + 0.5f);
            pts[k].y = (lv_coord_t)(cy + sinf(th) * r + 0.5f);
        }

        lv_color_t c_wake = lv_color_hex(arm_cfg[a].col_wake);
        lv_color_t c_core = lv_color_hex(arm_cfg[a].col_core);

        for (int s = 0; s < VM_ARM_SEGMENTS; s++) {
            float t = (float)s / (float)(VM_ARM_SEGMENTS - 1);
            float inv = 1.0f - t;

            /* Pass 1: Soft energy wake */
            uint16_t wake_opa = (uint16_t)((18.0f + 86.0f * inv * inv) * ((float)s_arm_opa / 255.0f));
            wake_opa = (uint16_t)((wake_opa * parent_opa) >> 8);
            if (wake_opa > 6u) {
                dsc.color = c_wake;
                dsc.width = (lv_coord_t)(2 + (int)(4.0f * inv * s_arm_scale + 0.5f));
                if (dsc.width < 2) dsc.width = 2;
                dsc.opa = (lv_opa_t)(wake_opa > 255u ? 255u : wake_opa);
                lv_draw_line(draw_ctx, &dsc, &pts[s], &pts[s + 1]);
            }

            /* Pass 2: Bright inner filament transitioning wake -> core near singularity */
            uint16_t core_opa = (uint16_t)((36.0f + 205.0f * inv) * ((float)s_arm_opa / 255.0f));
            core_opa = (uint16_t)((core_opa * parent_opa) >> 8);
            if (core_opa > 8u) {
                uint8_t mix_amt = (uint8_t)(inv * inv * 210.0f);
                dsc.color = lv_color_mix(c_core, c_wake, mix_amt);
                dsc.width = (lv_coord_t)(1 + (int)(2.2f * inv * s_arm_scale + 0.4f));
                if (dsc.width < 1) dsc.width = 1;
                dsc.opa = (lv_opa_t)(core_opa > 255u ? 255u : core_opa);
                lv_draw_line(draw_ctx, &dsc, &pts[s], &pts[s + 1]);
            }
        }
    }
}

/* ── lv_anim Callbacks ───────────────────────────────────────────────────── */

static void anim_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void anim_y_cb(void *obj, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)obj, (lv_coord_t)v);
}

static void anim_rule_w_cb(void *obj, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)obj, (lv_coord_t)v);
    lv_obj_set_x((lv_obj_t *)obj, (lv_coord_t)((VM_SCREEN_W - v) / 2));
}

static void anim_pulse_sz_cb(void *obj, int32_t v)
{
    place_centered((lv_obj_t *)obj, VM_CENTER_X, s_center_y, (lv_coord_t)v, (lv_coord_t)v);
}

static void anim_pulse_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_arc_opa((lv_obj_t *)obj, (lv_opa_t)v, LV_PART_INDICATOR);
}

static void anim_disc_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    lv_obj_set_style_border_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void anim_center_y_cb(void *var, int32_t v)
{
    (void)var;
    s_center_y = (int16_t)v;
}

static void start_simple_anim(void *var,
                              lv_anim_exec_xcb_t exec_cb,
                              int32_t start,
                              int32_t end,
                              uint32_t delay_ms,
                              uint32_t dur_ms,
                              lv_anim_path_cb_t path_cb)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, exec_cb);
    lv_anim_set_values(&a, start, end);
    lv_anim_set_delay(&a, delay_ms);
    lv_anim_set_time(&a, dur_ms);
    lv_anim_set_path_cb(&a, path_cb);
    lv_anim_start(&a);
}

static void genesis_fade_ready_cb(lv_anim_t *a)
{
    (void)a;
    ESP_LOGI(TAG, "VORTEX GENESIS boot sequence complete -> entering home screen");
    vortex_core_destroy(false);
    s_core_state = VORTEX_CORE_STATE_IDLE;
    if (s_done_cb) {
        s_done_cb(s_done_ctx);
    }
}

/* ── Particle Kinematics (Phase 2 Attraction -> Phase 4 Absorption) ──────── */

static void update_particles(uint32_t t_ms)
{
    if (t_ms < 400u || t_ms > 2240u) {
        for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
            if (s_particles[i].obj) {
                lv_obj_set_style_bg_opa(s_particles[i].obj, LV_OPA_TRANSP, 0);
            }
        }
        return;
    }

    float ign_fade = 1.0f;
    float ign_pull = 1.0f;
    if (t_ms >= 1900u) {
        float k = clampf_01((float)(t_ms - 1900u) / 300.0f);
        ign_fade = 1.0f - k;
        ign_pull = 1.0f - 0.72f * k;
    }

    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        vortex_particle_t *pt = &s_particles[i];
        if (!pt->obj) continue;

        if (t_ms < pt->start_ms) {
            lv_obj_set_style_bg_opa(pt->obj, LV_OPA_TRANSP, 0);
            continue;
        }

        uint32_t age = t_ms - pt->start_ms;
        if (age >= pt->travel_ms) {
            /* Respawn once before 1450 ms so Phase 3 keeps streaming matter */
            if (pt->cycles_done == 0 && t_ms < 1450u) {
                pt->cycles_done = 1;
                pt->start_ms = t_ms;
                pt->base_angle += 1.45f;
                age = 0;
            } else {
                lv_obj_set_style_bg_opa(pt->obj, LV_OPA_TRANSP, 0);
                continue;
            }
        }

        float u = (float)age / (float)pt->travel_ms;
        float r = (pt->start_r * (1.0f - powf(u, 1.38f)) + 5.0f) * ign_pull;
        float th = pt->base_angle + pt->spin_gain * (2.3f * u + 2.5f * u * u);

        float alpha_env = 1.0f;
        if (u < 0.14f) {
            alpha_env = u / 0.14f;
        } else if (u > 0.80f) {
            alpha_env = (1.0f - u) / 0.20f;
        }
        alpha_env *= ign_fade;

        int opa_i = (int)((float)pt->max_opa * clampf_01(alpha_env));
        int px = VM_CENTER_X + (int)(cosf(th) * r + 0.5f) - (pt->size / 2);
        int py = s_center_y  + (int)(sinf(th) * r + 0.5f) - (pt->size / 2);

        lv_obj_set_pos(pt->obj, (lv_coord_t)px, (lv_coord_t)py);
        lv_obj_set_style_bg_opa(pt->obj, (lv_opa_t)opa_i, 0);
    }
}

/* ── Main 25 FPS Sequencer (6 Phases across 0..4000 ms) ──────────────────── */

static void genesis_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_genesis_layer || !s_boot_active) return;

    int64_t now_us = esp_timer_get_time();
    uint32_t t_ms  = (uint32_t)((now_us - s_boot_start_us) / 1000LL);
    float dt_s     = (float)(now_us - s_last_tick_us) / 1000000.0f;
    if (dt_s <= 0.0f || dt_s > 0.15f) dt_s = 0.04f;
    s_last_tick_us = now_us;

    /* ── Phase 1 trigger: Subtle expanding pulse (60..420 ms) ── */
    if (!s_phase1_pulse_done && t_ms >= 50u && s_ring_pulse) {
        s_phase1_pulse_done = true;
        lv_obj_set_style_arc_color(s_ring_pulse, lv_color_hex(COL_VM_CYAN), LV_PART_INDICATOR);
        lv_obj_set_style_arc_width(s_ring_pulse, 2, LV_PART_INDICATOR);
        start_simple_anim(s_ring_pulse, anim_pulse_sz_cb,  10, 96,  0, 380, lv_anim_path_ease_out);
        start_simple_anim(s_ring_pulse, anim_pulse_opa_cb, 210, 0,  0, 380, lv_anim_path_ease_out);
    }

    /* ── Phase 4 trigger: Cyan-white ignition flash & shockwave ring (~2160 ms) ── */
    if (!s_phase4_ignited && t_ms >= 2150u) {
        s_phase4_ignited = true;
        if (s_flash_disc) {
            place_centered(s_flash_disc, VM_CENTER_X, s_center_y, 8, 8);
            start_simple_anim(s_flash_disc, anim_pulse_sz_cb, 8,  64,  0,  220, lv_anim_path_ease_out);
            start_simple_anim(s_flash_disc, anim_disc_opa_cb, 245, 0, 20,  240, lv_anim_path_ease_in);
        }
        if (s_ring_pulse) {
            lv_obj_set_style_arc_color(s_ring_pulse, lv_color_hex(COL_VM_WHITE), LV_PART_INDICATOR);
            lv_obj_set_style_arc_width(s_ring_pulse, 3, LV_PART_INDICATOR);
            start_simple_anim(s_ring_pulse, anim_pulse_sz_cb,  14, 188, 0, 420, lv_anim_path_ease_out);
            start_simple_anim(s_ring_pulse, anim_pulse_opa_cb, 255, 0,  0, 420, lv_anim_path_ease_out);
        }
    }

    /* ── Phase 5 trigger: Settle emblem upward + reveal Identity (2500 ms) ── */
    if (!s_phase5_moved && t_ms >= 2500u) {
        s_phase5_moved = true;
        start_simple_anim(s_vortex_field, anim_center_y_cb, VM_START_CENTER_Y, VM_FINAL_CENTER_Y,
                          0, 420, lv_anim_path_ease_in_out);
    }

    /* ── Compute angular velocity & arm/ring kinematics by phase ── */
    float omega = 1.0f;
    if (t_ms < 950u) {
        omega = 1.5f;
        s_arm_bloom = 0.0f;
        s_arm_scale = 1.0f;
        s_arm_opa   = 0;
    } else if (t_ms < 1900u) {
        /* Phase 3: Vortex Formation */
        float form_u = clampf_01((float)(t_ms - 950u) / 520.0f);
        s_arm_bloom = ease_out_cubic(form_u);
        s_arm_scale = 1.0f;
        s_arm_opa   = (uint8_t)(240.0f * clampf_01((float)(t_ms - 950u) / 220.0f));
        omega       = 2.6f;
    } else if (t_ms < 2220u) {
        /* Phase 4a: Contraction + Acceleration */
        float c_u = clampf_01((float)(t_ms - 1900u) / 320.0f);
        s_arm_bloom = 1.0f;
        s_arm_scale = 1.0f - 0.64f * ease_in_quad(c_u); /* 1.0 -> 0.36 */
        s_arm_opa   = 250;
        omega       = 2.6f + 6.4f * c_u;                /* Up to 9.0 rad/s */
    } else if (t_ms < 2540u) {
        /* Phase 4b: Ignition Rebound into Emblem */
        float r_u = ease_out_cubic((float)(t_ms - 2220u) / 320.0f);
        s_arm_bloom = 1.0f;
        s_arm_scale = 0.36f + 0.09f * r_u;              /* Settles to 0.45x emblem */
        s_arm_opa   = (uint8_t)(250 - (int)(25.0f * r_u));
        omega       = 9.0f - 7.7f * r_u;
    } else {
        /* Phase 5 & 6: Stable emblem + gentle calm breathing */
        float breath = sinf((float)(t_ms - 2540u) * 0.0032f);
        s_arm_bloom = 1.0f;
        s_arm_scale = 0.45f * (1.0f + 0.045f * breath);
        s_arm_opa   = (uint8_t)(218 + (int)(26.0f * breath));
        omega       = (t_ms < 3200u) ? 1.25f : 0.92f;
    }

    /* Asymmetrical spiral arm velocities */
    static const float arm_rel[VM_ARM_COUNT] = { 1.00f, 1.26f, 0.82f };
    for (int a = 0; a < VM_ARM_COUNT; a++) {
        s_arm_angle[a] += omega * arm_rel[a] * dt_s;
        if (s_arm_angle[a] > VM_TWO_PI) {
            s_arm_angle[a] -= VM_TWO_PI;
        }
    }

    /* Orbiting energy arcs sizing & opacity */
    lv_coord_t outer_sz = 114;
    lv_coord_t inner_sz = 82;
    lv_coord_t halo_sz  = 18;
    lv_coord_t core_sz  = 14;
    lv_coord_t spark_sz = 6;
    uint8_t outer_opa = 0;
    uint8_t inner_opa = 0;
    uint8_t halo_opa  = 0;
    uint8_t core_opa  = 0;
    uint8_t spark_opa = 0;

    if (t_ms < 400u) {
        /* Phase 1: Awakening light */
        float k = ease_out_cubic((float)t_ms / 240.0f);
        spark_sz  = (lv_coord_t)(4 + (int)(4.0f * k));
        spark_opa = (uint8_t)(245.0f * k);
        halo_sz   = (lv_coord_t)(12 + (int)(12.0f * k));
        halo_opa  = (uint8_t)(110.0f * k);
    } else if (t_ms < 1000u) {
        /* Phase 2: Attraction + inner ring emerging */
        float k = clampf_01((float)(t_ms - 400u) / 600.0f);
        spark_sz  = 7;
        spark_opa = (uint8_t)(240.0f * (1.0f - 0.55f * k));
        core_sz   = (lv_coord_t)(8 + (int)(6.0f * k));
        core_opa  = (uint8_t)(230.0f * k);
        halo_sz   = 24;
        halo_opa  = (uint8_t)(105.0f + 35.0f * sinf(k * VM_PI));
        inner_sz  = (lv_coord_t)(64 + (int)(18.0f * k));
        inner_opa = (uint8_t)(195.0f * clampf_01((float)(t_ms - 550u) / 400.0f));
    } else if (t_ms < 1900u) {
        /* Phase 3: Vortex Formation */
        float k = clampf_01((float)(t_ms - 1000u) / 450.0f);
        core_sz   = 15;
        core_opa  = 255;
        halo_sz   = 26;
        halo_opa  = 115;
        outer_sz  = 114;
        outer_opa = (uint8_t)(195.0f * k);
        inner_sz  = 82;
        inner_opa = 210;
    } else if (t_ms < 2220u) {
        /* Phase 4a: Contraction */
        float k = ease_in_quad((float)(t_ms - 1900u) / 320.0f);
        core_sz   = (lv_coord_t)(15 - (int)(6.0f * k));
        core_opa  = 255;
        halo_sz   = (lv_coord_t)(26 - (int)(8.0f * k));
        halo_opa  = (uint8_t)(130 + (int)(110.0f * k));
        outer_sz  = (lv_coord_t)(114 - (int)(62.0f * k));
        outer_opa = 225;
        inner_sz  = (lv_coord_t)(82 - (int)(44.0f * k));
        inner_opa = 230;
    } else {
        /* Phase 4b, 5 & 6: Emblem + gentle breathing */
        float settle = ease_out_cubic(clampf_01((float)(t_ms - 2220u) / 320.0f));
        float breath = (t_ms > 2800u) ? sinf((float)(t_ms - 2800u) * 0.0032f) : 0.0f;
        core_sz   = 10;
        core_opa  = 255;
        halo_sz   = (lv_coord_t)(18 + (int)(4.0f * breath));
        halo_opa  = (uint8_t)(88 + (int)(26.0f * breath));
        outer_sz  = (lv_coord_t)(52 + (int)(16.0f * settle) + (int)(2.0f * breath));
        outer_opa = (uint8_t)(185 + (int)(25.0f * breath));
        inner_sz  = (lv_coord_t)(38 + (int)(12.0f * settle));
        inner_opa = (uint8_t)(195 + (int)(25.0f * breath));
    }

    s_ring_outer_deg += omega * 42.0f * dt_s;
    s_ring_inner_deg -= omega * 58.0f * dt_s;
    while (s_ring_outer_deg >= 360.0f) s_ring_outer_deg -= 360.0f;
    while (s_ring_inner_deg < 0.0f)    s_ring_inner_deg += 360.0f;

    sync_vortex_positions(outer_sz, inner_sz, halo_sz, core_sz, spark_sz);

    if (s_ring_outer) {
        lv_arc_set_rotation(s_ring_outer, (uint16_t)s_ring_outer_deg);
        lv_obj_set_style_arc_opa(s_ring_outer, outer_opa, LV_PART_INDICATOR);
    }
    if (s_ring_inner) {
        lv_arc_set_rotation(s_ring_inner, (uint16_t)s_ring_inner_deg);
        lv_obj_set_style_arc_opa(s_ring_inner, inner_opa, LV_PART_INDICATOR);
    }
    if (s_core_halo) {
        lv_obj_set_style_bg_opa(s_core_halo, halo_opa, 0);
    }
    if (s_singularity) {
        lv_obj_set_style_bg_opa(s_singularity, core_opa, 0);
        lv_obj_set_style_border_opa(s_singularity, core_opa, 0);
    }
    if (s_core_spark) {
        lv_obj_set_style_bg_opa(s_core_spark, spark_opa, 0);
    }

    update_particles(t_ms);
    if (s_vortex_field) {
        lv_obj_invalidate(s_vortex_field);
    }

    /* ── Transition smoothly to home screen at ~4.0 s ── */
    if (!s_boot_fading && t_ms >= VM_BOOT_FADE_MS) {
        s_boot_fading = true;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_genesis_layer);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_time(&a, VM_FADE_DUR_MS);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, anim_opa_cb);
        lv_anim_set_ready_cb(&a, genesis_fade_ready_cb);
        lv_anim_start(&a);
    }
}

/* ── Helper to build one status indicator item in Phase 6 telemetry card ── */

static void create_status_cell(lv_obj_t *parent,
                               lv_coord_t x,
                               lv_coord_t y,
                               lv_obj_t **out_dot,
                               lv_obj_t **out_lbl)
{
    lv_obj_t *dot = lv_obj_create(parent);
    lv_obj_set_size(dot, 6, 6);
    lv_obj_set_pos(dot, x, y + 4);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_VM_WHITE), 0);
    lv_obj_set_pos(lbl, x + 11, y);

    *out_dot = dot;
    *out_lbl = lbl;
}

/* ── Public API ──────────────────────────────────────────────────────────── */

esp_err_t vortex_core_start_boot(lv_obj_t *parent,
                                 const vortex_core_boot_status_t *initial_status,
                                 vortex_core_boot_done_cb_t on_done,
                                 void *user_ctx,
                                 bool lock_lvgl)
{
    if (!parent) return ESP_ERR_INVALID_ARG;

    /* Never replay boot sequence after initial startup */
    if (s_boot_played) {
        ESP_LOGD(TAG, "Boot already played — skipping replay");
        return ESP_OK;
    }

    if (lock_lvgl && !lvgl_port_lock(100)) {
        return ESP_ERR_TIMEOUT;
    }

    s_boot_played = true;
    s_boot_active = true;
    s_boot_fading = false;
    s_core_state  = VORTEX_CORE_STATE_BOOTING;
    s_done_cb     = on_done;
    s_done_ctx    = user_ctx;

    if (initial_status) {
        s_boot_status = *initial_status;
    }

    s_center_y          = VM_START_CENTER_Y;
    s_arm_angle[0]      = 0.0f;
    s_arm_angle[1]      = 0.0f;
    s_arm_angle[2]      = 0.0f;
    s_arm_bloom         = 0.0f;
    s_arm_scale         = 1.0f;
    s_arm_opa           = 0;
    s_ring_outer_deg    = 25.0f;
    s_ring_inner_deg    = 200.0f;
    s_phase1_pulse_done = false;
    s_phase4_ignited    = false;
    s_phase5_moved      = false;

    /* Full-screen Vortex Midnight overlay */
    s_genesis_layer = lv_obj_create(parent);
    lv_obj_set_size(s_genesis_layer, VM_SCREEN_W, VM_SCREEN_H);
    lv_obj_set_pos(s_genesis_layer, 0, 0);
    lv_obj_set_style_bg_color(s_genesis_layer, lv_color_hex(COL_VM_BG), 0);
    lv_obj_set_style_bg_opa(s_genesis_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_genesis_layer, 0, 0);
    lv_obj_set_style_radius(s_genesis_layer, 0, 0);
    lv_obj_set_style_pad_all(s_genesis_layer, 0, 0);
    lv_obj_clear_flag(s_genesis_layer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    /* Energy pulse & shockwave ring (LVGL arc) */
    s_ring_pulse = lv_arc_create(s_genesis_layer);
    lv_arc_set_bg_angles(s_ring_pulse, 0, 360);
    lv_arc_set_angles(s_ring_pulse, 0, 360);
    lv_obj_remove_style(s_ring_pulse, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_pulse, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_opa(s_ring_pulse, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_pulse, lv_color_hex(COL_VM_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring_pulse, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ring_pulse, 2, LV_PART_INDICATOR);

    /* Outer & Inner orbital energy arcs */
    s_ring_outer = lv_arc_create(s_genesis_layer);
    lv_arc_set_bg_angles(s_ring_outer, 0, 360);
    lv_arc_set_angles(s_ring_outer, 0, 220);
    lv_obj_remove_style(s_ring_outer, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_outer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_opa(s_ring_outer, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_outer, lv_color_hex(COL_VM_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring_outer, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ring_outer, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring_outer, true, LV_PART_INDICATOR);

    s_ring_inner = lv_arc_create(s_genesis_layer);
    lv_arc_set_bg_angles(s_ring_inner, 0, 360);
    lv_arc_set_angles(s_ring_inner, 0, 165);
    lv_obj_remove_style(s_ring_inner, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_inner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_opa(s_ring_inner, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_inner, lv_color_hex(COL_VM_VIOLET), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring_inner, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ring_inner, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring_inner, true, LV_PART_INDICATOR);

    /* Localized custom draw container for the 3 asymmetrical logarithmic spirals */
    s_vortex_field = lv_obj_create(s_genesis_layer);
    lv_obj_set_style_bg_opa(s_vortex_field, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_vortex_field, 0, 0);
    lv_obj_set_style_pad_all(s_vortex_field, 0, 0);
    lv_obj_clear_flag(s_vortex_field, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_vortex_field, vortex_field_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    /* Core cyan aura + black-hole singularity + Phase 1 spark + Phase 4 flash */
    s_core_halo = lv_obj_create(s_genesis_layer);
    lv_obj_set_style_radius(s_core_halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_core_halo, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_bg_opa(s_core_halo, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_core_halo, 0, 0);
    lv_obj_clear_flag(s_core_halo, LV_OBJ_FLAG_CLICKABLE);

    s_singularity = lv_obj_create(s_genesis_layer);
    lv_obj_set_style_radius(s_singularity, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_singularity, lv_color_hex(0x040812), 0);
    lv_obj_set_style_bg_opa(s_singularity, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(s_singularity, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_border_width(s_singularity, 1, 0);
    lv_obj_set_style_border_opa(s_singularity, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_singularity, LV_OBJ_FLAG_CLICKABLE);

    s_core_spark = lv_obj_create(s_genesis_layer);
    lv_obj_set_style_radius(s_core_spark, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_core_spark, lv_color_hex(COL_VM_WHITE), 0);
    lv_obj_set_style_bg_opa(s_core_spark, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_core_spark, 0, 0);
    lv_obj_clear_flag(s_core_spark, LV_OBJ_FLAG_CLICKABLE);

    s_flash_disc = lv_obj_create(s_genesis_layer);
    lv_obj_set_style_radius(s_flash_disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_flash_disc, lv_color_hex(COL_VM_WHITE), 0);
    lv_obj_set_style_bg_opa(s_flash_disc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(s_flash_disc, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_border_width(s_flash_disc, 2, 0);
    lv_obj_set_style_border_opa(s_flash_disc, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_flash_disc, LV_OBJ_FLAG_CLICKABLE);

    sync_vortex_positions(114, 72, 12, 10, 4);

    /* Reusable particle pool (12 cyan / blue / violet / white circular particles) */
    static const uint8_t  p_sizes[VM_PARTICLE_COUNT]   = { 3, 4, 2, 5, 3, 4, 3, 2, 4, 5, 3, 4 };
    static const uint8_t  p_opas[VM_PARTICLE_COUNT]    = { 245, 220, 195, 255, 210, 235, 190, 230, 240, 215, 250, 200 };
    static const uint32_t p_colors[VM_PARTICLE_COUNT]  = {
        COL_VM_CYAN, COL_VM_VIOLET, COL_VM_BLUE,   COL_VM_WHITE,
        COL_VM_CYAN, COL_VM_BLUE,   COL_VM_VIOLET, COL_VM_CYAN,
        COL_VM_VIOLET, COL_VM_CYAN, COL_VM_WHITE,  COL_VM_BLUE
    };
    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        vortex_particle_t *pt = &s_particles[i];
        pt->size        = p_sizes[i];
        pt->max_opa     = p_opas[i];
        pt->base_angle  = ((float)i / (float)VM_PARTICLE_COUNT) * VM_TWO_PI + 0.18f * (float)(i % 3);
        pt->start_r     = 76.0f + (float)((i * 11) % 38);
        pt->spin_gain   = 0.85f + 0.12f * (float)(i % 4);
        pt->start_ms    = 400u + (uint32_t)((i % 6) * 48u);
        pt->travel_ms   = 560u + (uint32_t)((i * 53u) % 260u);
        pt->cycles_done = 0;

        pt->obj = lv_obj_create(s_genesis_layer);
        lv_obj_set_size(pt->obj, pt->size, pt->size);
        lv_obj_set_style_radius(pt->obj, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(pt->obj, lv_color_hex(p_colors[i]), 0);
        lv_obj_set_style_bg_opa(pt->obj, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(pt->obj, 0, 0);
        lv_obj_clear_flag(pt->obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }

    /* Phase 5 Identity Typography */
    s_id_title = lv_label_create(s_genesis_layer);
    lv_label_set_text(s_id_title, "AGENT VORTEX");
    lv_obj_set_style_text_font(s_id_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_id_title, lv_color_hex(COL_VM_WHITE), 0);
    lv_obj_set_style_text_letter_space(s_id_title, 2, 0);
    lv_obj_set_style_opa(s_id_title, LV_OPA_TRANSP, 0);
    lv_obj_set_width(s_id_title, VM_SCREEN_W);
    lv_obj_set_style_text_align(s_id_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_id_title, 0, 108);

    s_id_rule = lv_obj_create(s_genesis_layer);
    lv_obj_set_size(s_id_rule, 0, 2);
    lv_obj_set_style_bg_color(s_id_rule, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_border_width(s_id_rule, 0, 0);
    lv_obj_set_style_radius(s_id_rule, 1, 0);
    lv_obj_set_pos(s_id_rule, VM_CENTER_X, 123);

    s_id_sub = lv_label_create(s_genesis_layer);
    lv_label_set_text(s_id_sub, "INTELLIGENCE IN MOTION");
    lv_obj_set_style_text_font(s_id_sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_id_sub, lv_color_hex(COL_VM_VIOLET), 0);
    lv_obj_set_style_text_letter_space(s_id_sub, 1, 0);
    lv_obj_set_style_opa(s_id_sub, LV_OPA_TRANSP, 0);
    lv_obj_set_width(s_id_sub, VM_SCREEN_W);
    lv_obj_set_style_text_align(s_id_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_id_sub, 0, 131);

    /* Phase 6 System Telemetry Panel */
    s_status_card = lv_obj_create(s_genesis_layer);
    lv_obj_set_size(s_status_card, 296, 52);
    lv_obj_set_pos(s_status_card, 12, 160);
    lv_obj_set_style_bg_color(s_status_card, lv_color_hex(COL_VM_SURFACE), 0);
    lv_obj_set_style_border_color(s_status_card, lv_color_hex(COL_VM_BORDER), 0);
    lv_obj_set_style_border_width(s_status_card, 1, 0);
    lv_obj_set_style_radius(s_status_card, 9, 0);
    lv_obj_set_style_pad_all(s_status_card, 0, 0);
    lv_obj_set_style_opa(s_status_card, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_status_card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    create_status_cell(s_status_card, 10,  7, &s_dot_dsp,   &s_lbl_dsp);
    create_status_cell(s_status_card, 152, 7, &s_dot_core,  &s_lbl_core);
    create_status_cell(s_status_card, 10,  28, &s_dot_net,  &s_lbl_net);
    create_status_cell(s_status_card, 152, 28, &s_dot_agent,&s_lbl_agent);
    refresh_status_widgets();

    /* Schedule Phase 5 & Phase 6 lv_anim choreography */
    start_simple_anim(s_id_title,    anim_opa_cb,    0,   255, 2580, 440, lv_anim_path_ease_out);
    start_simple_anim(s_id_title,    anim_y_cb,      108, 96,  2580, 440, lv_anim_path_ease_out);
    start_simple_anim(s_id_rule,     anim_rule_w_cb, 0,   148, 2720, 380, lv_anim_path_ease_out);
    start_simple_anim(s_id_sub,      anim_opa_cb,    0,   255, 2860, 360, lv_anim_path_ease_out);
    start_simple_anim(s_status_card, anim_opa_cb,    0,   255, 3180, 340, lv_anim_path_ease_out);

    s_boot_start_us = esp_timer_get_time();
    s_last_tick_us  = s_boot_start_us;
    s_genesis_timer = lv_timer_create(genesis_timer_cb, VM_TIMER_MS, NULL);

    if (lock_lvgl) {
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "VORTEX GENESIS boot animation started");
    return ESP_OK;
}

void vortex_core_set_boot_status(const vortex_core_boot_status_t *status)
{
    if (!status) return;
    if (!lvgl_port_lock(50)) return;
    s_boot_status = *status;
    refresh_status_widgets();
    lvgl_port_unlock();
}

void vortex_core_set_state(vortex_core_state_t state)
{
    if (state >= VORTEX_CORE_STATE_COUNT) return;
    s_core_state = state;
}

vortex_core_state_t vortex_core_get_state(void)
{
    return s_core_state;
}

const vortex_core_state_profile_t *vortex_core_get_profile(vortex_core_state_t state)
{
    if (state >= VORTEX_CORE_STATE_COUNT) {
        state = VORTEX_CORE_STATE_IDLE;
    }
    return &s_state_profiles[state];
}

void vortex_core_set_audio_level(uint16_t level_0_1000)
{
    s_audio_level = (level_0_1000 > 1000u) ? 1000u : level_0_1000;
}

uint16_t vortex_core_get_audio_level(void)
{
    return s_audio_level;
}

bool vortex_core_is_boot_active(void)
{
    return s_boot_active;
}

void vortex_core_destroy(bool lock_lvgl)
{
    if (lock_lvgl && !lvgl_port_lock(100)) return;

    s_boot_active = false;
    s_boot_fading = false;

    if (s_genesis_timer) {
        lv_timer_del(s_genesis_timer);
        s_genesis_timer = NULL;
    }

    if (s_genesis_layer) {
        lv_obj_del(s_genesis_layer);
        s_genesis_layer = NULL;
    }

    s_ring_pulse   = NULL;
    s_ring_outer   = NULL;
    s_ring_inner   = NULL;
    s_vortex_field = NULL;
    s_core_halo    = NULL;
    s_singularity  = NULL;
    s_core_spark   = NULL;
    s_flash_disc   = NULL;
    s_id_title     = NULL;
    s_id_rule      = NULL;
    s_id_sub       = NULL;
    s_status_card  = NULL;
    s_dot_dsp      = NULL;
    s_lbl_dsp      = NULL;
    s_dot_core     = NULL;
    s_lbl_core     = NULL;
    s_dot_net      = NULL;
    s_lbl_net      = NULL;
    s_dot_agent    = NULL;
    s_lbl_agent    = NULL;

    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        s_particles[i].obj = NULL;
    }

    if (lock_lvgl) {
        lvgl_port_unlock();
    }
}
