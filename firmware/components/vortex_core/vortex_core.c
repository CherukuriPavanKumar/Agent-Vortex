/*
 * =============================================================================
 * Agent Vortex Handheld — Vortex Core Visual Identity & Boot Animation
 *
 * Clean, lightweight LVGL 8.3 sci-fi boot sequence (~3.9 s):
 *   1. Dark navy (#080F1C) fade-in & luminous central energy core awakening
 *   2. Flowing cyan, electric blue, and violet orbital energy trails + glowing particles
 *   3. Expanding energy pulse & smooth glide into compact breathing emblem
 *   4. "AGENT VORTEX" / "INTELLIGENCE IN MOTION" cinematic reveal
 *   5. Live system telemetry card + smooth transition into home screen
 *
 * Zero large bitmaps, zero offscreen framebuffers, ~25 FPS localized LVGL redraws.
 * Preserves state profiles for future IDLE/LISTENING/PLANNING/EXECUTING/
 * APPROVAL/RESPONDING/ERROR states.
 * =============================================================================
 */

#include "vortex_core.h"

#include <math.h>
#include <stdio.h>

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

/* ── Layout & Timing ─────────────────────────────────────────────────────── */
#define VM_SCREEN_W        320
#define VM_SCREEN_H        240
#define VM_CENTER_X        (VM_SCREEN_W / 2)
#define VM_START_CENTER_Y  114
#define VM_FINAL_CENTER_Y  54

#define VM_TIMER_MS        40      /* 25 FPS */
#define VM_BOOT_END_MS     3900u
#define VM_FADE_DUR_MS     380u
#define VM_PARTICLE_COUNT  10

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
    float     angle0;
    float     orbit_r;
    float     ang_vel;
    uint32_t  delay_ms;
    uint8_t   size;
    uint8_t   max_opa;
} energy_particle_t;

/* ── Module State ────────────────────────────────────────────────────────── */
static vortex_core_state_t       s_core_state  = VORTEX_CORE_STATE_IDLE;
static vortex_core_boot_status_t s_boot_status = {
    .display_ready    = false,
    .core_initialized = false,
    .net_state        = VORTEX_BOOT_NET_CONNECTING,
    .agent_state      = VORTEX_BOOT_AGENT_PENDING,
};
static uint16_t                   s_audio_level = 0;
static bool                       s_boot_played = false;
static bool                       s_boot_active = false;
static bool                       s_boot_fading = false;
static vortex_core_boot_done_cb_t s_done_cb     = NULL;
static void                      *s_done_ctx    = NULL;

/* Widgets */
static lv_obj_t   *s_boot_layer    = NULL;
static lv_obj_t   *s_glow_outer    = NULL;
static lv_obj_t   *s_glow_mid      = NULL;
static lv_obj_t   *s_core_orb      = NULL;
static lv_obj_t   *s_core_center   = NULL;
static lv_obj_t   *s_arc_violet    = NULL;
static lv_obj_t   *s_arc_blue      = NULL;
static lv_obj_t   *s_arc_cyan      = NULL;
static lv_obj_t   *s_pulse_ring    = NULL;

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

static energy_particle_t s_particles[VM_PARTICLE_COUNT];
static lv_timer_t       *s_anim_timer = NULL;

static int64_t  s_boot_start_us  = 0;
static int64_t  s_last_tick_us   = 0;
static int16_t  s_center_y       = VM_START_CENTER_Y;
static float    s_rot_violet     = 20.0f;
static float    s_rot_blue       = 140.0f;
static float    s_rot_cyan       = 260.0f;
static bool     s_pulse_fired    = false;
static bool     s_reveal_started = false;

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static float clamp01(float v)
{
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float ease_out_cubic(float t)
{
    float inv = 1.0f - clamp01(t);
    return 1.0f - inv * inv * inv;
}

static void place_centered(lv_obj_t *obj, int16_t cx, int16_t cy, lv_coord_t sz)
{
    if (!obj) return;
    lv_obj_set_size(obj, sz, sz);
    lv_obj_set_pos(obj, (lv_coord_t)(cx - sz / 2), (lv_coord_t)(cy - sz / 2));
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
    place_centered((lv_obj_t *)obj, VM_CENTER_X, s_center_y, (lv_coord_t)v);
}

static void anim_pulse_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_arc_opa((lv_obj_t *)obj, (lv_opa_t)v, LV_PART_INDICATOR);
}

static void anim_arc_end_cb(void *obj, int32_t v)
{
    lv_arc_set_end_angle((lv_obj_t *)obj, (uint16_t)v);
}

static void anim_center_y_cb(void *var, int32_t v)
{
    (void)var;
    s_center_y = (int16_t)v;
}

static void start_anim(void *var,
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

static void fade_ready_cb(lv_anim_t *a)
{
    (void)a;
    ESP_LOGI(TAG, "Boot sequence complete -> home screen");
    vortex_core_destroy(false);
    s_core_state = VORTEX_CORE_STATE_IDLE;
    if (s_done_cb) {
        s_done_cb(s_done_ctx);
    }
}

/* ── Frame Sequencer (~25 FPS) ───────────────────────────────────────────── */

static void boot_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_boot_layer || !s_boot_active) return;

    int64_t  now_us = esp_timer_get_time();
    uint32_t t_ms   = (uint32_t)((now_us - s_boot_start_us) / 1000LL);
    float    dt_s   = (float)(now_us - s_last_tick_us) / 1000000.0f;
    if (dt_s <= 0.0f || dt_s > 0.15f) dt_s = 0.04f;
    s_last_tick_us = now_us;

    /* 1. Trigger expanding cyan-white energy pulse at 1.75 s */
    if (!s_pulse_fired && t_ms >= 1750u && s_pulse_ring) {
        s_pulse_fired = true;
        start_anim(s_pulse_ring, anim_pulse_sz_cb,  24, 196, 0, 480, lv_anim_path_ease_out);
        start_anim(s_pulse_ring, anim_pulse_opa_cb, 220, 0,  0, 480, lv_anim_path_ease_out);
    }

    /* 2. Smoothly glide core up into emblem position at 2.10 s */
    if (!s_reveal_started && t_ms >= 2100u) {
        s_reveal_started = true;
        start_anim(s_boot_layer, anim_center_y_cb, VM_START_CENTER_Y, VM_FINAL_CENTER_Y,
                   0, 460, lv_anim_path_ease_in_out);
    }

    /* 3. Scale & breathing envelope across boot phases */
    float scale = 1.0f;
    float spin_mul = 1.0f;
    if (t_ms < 450u) {
        scale = 0.45f + 0.55f * ease_out_cubic((float)t_ms / 450.0f);
        spin_mul = 1.15f;
    } else if (t_ms < 2100u) {
        float breath = sinf((float)(t_ms - 450u) * 0.0042f);
        scale = 1.0f + 0.05f * breath;
        spin_mul = (t_ms > 1700u) ? 1.85f : 1.15f;
    } else if (t_ms < 2560u) {
        float k = ease_out_cubic((float)(t_ms - 2100u) / 460.0f);
        scale = 1.0f - 0.36f * k;  /* Contract smoothly to 0.64x emblem */
        spin_mul = 1.85f - 1.15f * k;
    } else {
        float breath = sinf((float)(t_ms - 2560u) * 0.0032f);
        scale = 0.64f * (1.0f + 0.045f * breath);
        spin_mul = 0.62f;
    }

    float intro_opa = ease_out_cubic((float)t_ms / 380.0f);
    float breath_w  = sinf((float)t_ms * 0.0040f);

    /* Position & breath central luminous orb layers */
    place_centered(s_glow_outer,  VM_CENTER_X, s_center_y, (lv_coord_t)(98.0f * scale));
    place_centered(s_glow_mid,    VM_CENTER_X, s_center_y, (lv_coord_t)(60.0f * scale));
    place_centered(s_core_orb,    VM_CENTER_X, s_center_y, (lv_coord_t)(28.0f * scale));
    place_centered(s_core_center, VM_CENTER_X, s_center_y, (lv_coord_t)(12.0f * scale));

    lv_obj_set_style_bg_opa(s_glow_outer,  (lv_opa_t)((28.0f + 10.0f * breath_w) * intro_opa), 0);
    lv_obj_set_style_bg_opa(s_glow_mid,    (lv_opa_t)((62.0f + 18.0f * breath_w) * intro_opa), 0);
    lv_obj_set_style_bg_opa(s_core_orb,    (lv_opa_t)((185.0f + 30.0f * breath_w) * intro_opa), 0);
    lv_obj_set_style_bg_opa(s_core_center, (lv_opa_t)(250.0f * intro_opa), 0);

    /* Counter-rotating Cyan / Electric Blue / Violet orbital energy trails */
    s_rot_violet += 82.0f  * spin_mul * dt_s;
    s_rot_blue   -= 118.0f * spin_mul * dt_s;
    s_rot_cyan   += 156.0f * spin_mul * dt_s;
    if (s_rot_violet >= 360.0f) s_rot_violet -= 360.0f;
    if (s_rot_blue   < 0.0f)    s_rot_blue   += 360.0f;
    if (s_rot_cyan   >= 360.0f) s_rot_cyan   -= 360.0f;

    place_centered(s_arc_violet, VM_CENTER_X, s_center_y, (lv_coord_t)(106.0f * scale));
    place_centered(s_arc_blue,   VM_CENTER_X, s_center_y, (lv_coord_t)(80.0f  * scale));
    place_centered(s_arc_cyan,   VM_CENTER_X, s_center_y, (lv_coord_t)(54.0f  * scale));

    lv_arc_set_rotation(s_arc_violet, (uint16_t)s_rot_violet);
    lv_arc_set_rotation(s_arc_blue,   (uint16_t)s_rot_blue);
    lv_arc_set_rotation(s_arc_cyan,   (uint16_t)s_rot_cyan);

    lv_opa_t arc_opa = (t_ms >= 180u)
                           ? (lv_opa_t)(220.0f * clamp01((float)(t_ms - 180u) / 360.0f))
                           : 0;
    lv_obj_set_style_arc_opa(s_arc_violet, arc_opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_arc_blue,   arc_opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_arc_cyan,   arc_opa, LV_PART_INDICATOR);

    /* Update 10 drifting glowing energy particles (subtle orbital flow, fade on settle) */
    float p_env = 1.0f;
    if (t_ms < 320u) {
        p_env = 0.0f;
    } else if (t_ms < 720u) {
        p_env = (float)(t_ms - 320u) / 400.0f;
    } else if (t_ms > 2100u) {
        p_env = 1.0f - clamp01((float)(t_ms - 2100u) / 550.0f);
    }

    float t_sec = (float)t_ms * 0.001f;
    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        energy_particle_t *pt = &s_particles[i];
        if (!pt->obj) continue;

        if (p_env <= 0.02f || t_ms < pt->delay_ms) {
            lv_obj_set_style_bg_opa(pt->obj, LV_OPA_TRANSP, 0);
            continue;
        }

        float local_t = (float)(t_ms - pt->delay_ms) * 0.001f;
        float th = pt->angle0 + pt->ang_vel * t_sec;
        float r  = pt->orbit_r * scale * (0.90f + 0.10f * sinf(local_t * 2.1f + (float)i));

        int px = VM_CENTER_X + (int)(cosf(th) * r + 0.5f) - (pt->size / 2);
        int py = s_center_y  + (int)(sinf(th) * r + 0.5f) - (pt->size / 2);
        float twinkle = 0.65f + 0.35f * sinf(local_t * 4.2f + (float)(i * 2));

        lv_obj_set_pos(pt->obj, (lv_coord_t)px, (lv_coord_t)py);
        lv_obj_set_style_bg_opa(pt->obj, (lv_opa_t)((float)pt->max_opa * p_env * twinkle), 0);
    }

    /* Smooth transition into home screen */
    if (!s_boot_fading && t_ms >= VM_BOOT_END_MS) {
        s_boot_fading = true;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_boot_layer);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_time(&a, VM_FADE_DUR_MS);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, anim_opa_cb);
        lv_anim_set_ready_cb(&a, fade_ready_cb);
        lv_anim_start(&a);
    }
}

static lv_obj_t *create_glow_disc(lv_obj_t *parent, uint32_t hex_col)
{
    lv_obj_t *d = lv_obj_create(parent);
    lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(d, lv_color_hex(hex_col), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d, 0, 0);
    lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return d;
}

static lv_obj_t *create_energy_arc(lv_obj_t *parent, uint32_t hex_col, lv_coord_t width, uint16_t sweep_deg)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_arc_set_bg_angles(a, 0, 360);
    lv_arc_set_angles(a, 0, 0);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(a, lv_color_hex(0x111B2B), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(a, 75, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 1, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(hex_col), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(a, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    start_anim(a, anim_arc_end_cb, 0, sweep_deg, 240, 700, lv_anim_path_ease_out);
    return a;
}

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

    s_center_y       = VM_START_CENTER_Y;
    s_rot_violet     = 20.0f;
    s_rot_blue       = 140.0f;
    s_rot_cyan       = 260.0f;
    s_pulse_fired    = false;
    s_reveal_started = false;

    /* Full-screen dark navy layer fading in smoothly */
    s_boot_layer = lv_obj_create(parent);
    lv_obj_set_size(s_boot_layer, VM_SCREEN_W, VM_SCREEN_H);
    lv_obj_set_pos(s_boot_layer, 0, 0);
    lv_obj_set_style_bg_color(s_boot_layer, lv_color_hex(COL_VM_BG), 0);
    lv_obj_set_style_bg_opa(s_boot_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_boot_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_boot_layer, 0, 0);
    lv_obj_set_style_radius(s_boot_layer, 0, 0);
    lv_obj_set_style_pad_all(s_boot_layer, 0, 0);
    lv_obj_clear_flag(s_boot_layer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    start_anim(s_boot_layer, anim_opa_cb, 0, 255, 0, 320, lv_anim_path_ease_out);

    /* Luminous layered central energy core */
    s_glow_outer  = create_glow_disc(s_boot_layer, COL_VM_BLUE);
    s_glow_mid    = create_glow_disc(s_boot_layer, COL_VM_CYAN);
    s_core_orb    = create_glow_disc(s_boot_layer, COL_VM_CYAN);
    s_core_center = create_glow_disc(s_boot_layer, COL_VM_WHITE);

    /* Expanding energy pulse ring */
    s_pulse_ring = lv_arc_create(s_boot_layer);
    lv_arc_set_bg_angles(s_pulse_ring, 0, 360);
    lv_arc_set_angles(s_pulse_ring, 0, 360);
    lv_obj_remove_style(s_pulse_ring, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_pulse_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_opa(s_pulse_ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_pulse_ring, lv_color_hex(COL_VM_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_pulse_ring, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_pulse_ring, 2, LV_PART_INDICATOR);
    place_centered(s_pulse_ring, VM_CENTER_X, VM_START_CENTER_Y, 24);

    /* Flowing cyan, electric blue & violet energy trails */
    s_arc_violet = create_energy_arc(s_boot_layer, COL_VM_VIOLET, 2, 130);
    s_arc_blue   = create_energy_arc(s_boot_layer, COL_VM_BLUE,   3, 175);
    s_arc_cyan   = create_energy_arc(s_boot_layer, COL_VM_CYAN,   3, 215);

    /* 10 drifting glowing energy particles */
    static const uint8_t  p_sizes[VM_PARTICLE_COUNT]  = { 3, 4, 2, 4, 3, 2, 4, 3, 3, 2 };
    static const uint8_t  p_opas[VM_PARTICLE_COUNT]   = { 240, 210, 195, 245, 220, 200, 235, 215, 230, 190 };
    static const float    p_radii[VM_PARTICLE_COUNT]  = { 68, 86, 58, 96, 74, 64, 90, 52, 78, 94 };
    static const float    p_vels[VM_PARTICLE_COUNT]   = { 1.4f, -1.1f, 1.8f, 0.9f, -1.5f, 1.6f, -1.0f, 2.0f, 1.2f, -1.3f };
    static const uint32_t p_colors[VM_PARTICLE_COUNT] = {
        COL_VM_CYAN, COL_VM_VIOLET, COL_VM_WHITE, COL_VM_BLUE, COL_VM_CYAN,
        COL_VM_VIOLET, COL_VM_CYAN, COL_VM_WHITE, COL_VM_BLUE, COL_VM_VIOLET
    };
    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        energy_particle_t *pt = &s_particles[i];
        pt->size     = p_sizes[i];
        pt->max_opa  = p_opas[i];
        pt->orbit_r  = p_radii[i];
        pt->ang_vel  = p_vels[i];
        pt->angle0   = ((float)i / (float)VM_PARTICLE_COUNT) * VM_TWO_PI;
        pt->delay_ms = 320u + (uint32_t)(i * 35u);

        pt->obj = create_glow_disc(s_boot_layer, p_colors[i]);
        lv_obj_set_size(pt->obj, pt->size, pt->size);
    }

    /* Identity typography */
    s_id_title = lv_label_create(s_boot_layer);
    lv_label_set_text(s_id_title, "AGENT VORTEX");
    lv_obj_set_style_text_font(s_id_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_id_title, lv_color_hex(COL_VM_WHITE), 0);
    lv_obj_set_style_text_letter_space(s_id_title, 2, 0);
    lv_obj_set_style_opa(s_id_title, LV_OPA_TRANSP, 0);
    lv_obj_set_width(s_id_title, VM_SCREEN_W);
    lv_obj_set_style_text_align(s_id_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_id_title, 0, 108);

    s_id_rule = lv_obj_create(s_boot_layer);
    lv_obj_set_size(s_id_rule, 0, 2);
    lv_obj_set_style_bg_color(s_id_rule, lv_color_hex(COL_VM_CYAN), 0);
    lv_obj_set_style_border_width(s_id_rule, 0, 0);
    lv_obj_set_style_radius(s_id_rule, 1, 0);
    lv_obj_set_pos(s_id_rule, VM_CENTER_X, 123);

    s_id_sub = lv_label_create(s_boot_layer);
    lv_label_set_text(s_id_sub, "INTELLIGENCE IN MOTION");
    lv_obj_set_style_text_font(s_id_sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_id_sub, lv_color_hex(COL_VM_VIOLET), 0);
    lv_obj_set_style_text_letter_space(s_id_sub, 1, 0);
    lv_obj_set_style_opa(s_id_sub, LV_OPA_TRANSP, 0);
    lv_obj_set_width(s_id_sub, VM_SCREEN_W);
    lv_obj_set_style_text_align(s_id_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_id_sub, 0, 131);

    /* System status telemetry card */
    s_status_card = lv_obj_create(s_boot_layer);
    lv_obj_set_size(s_status_card, 296, 52);
    lv_obj_set_pos(s_status_card, 12, 160);
    lv_obj_set_style_bg_color(s_status_card, lv_color_hex(COL_VM_SURFACE), 0);
    lv_obj_set_style_border_color(s_status_card, lv_color_hex(COL_VM_BORDER), 0);
    lv_obj_set_style_border_width(s_status_card, 1, 0);
    lv_obj_set_style_radius(s_status_card, 9, 0);
    lv_obj_set_style_pad_all(s_status_card, 0, 0);
    lv_obj_set_style_opa(s_status_card, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(s_status_card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    create_status_cell(s_status_card, 10,  7,  &s_dot_dsp,   &s_lbl_dsp);
    create_status_cell(s_status_card, 152, 7,  &s_dot_core,  &s_lbl_core);
    create_status_cell(s_status_card, 10,  28, &s_dot_net,   &s_lbl_net);
    create_status_cell(s_status_card, 152, 28, &s_dot_agent, &s_lbl_agent);
    refresh_status_widgets();

    /* Schedule identity & telemetry reveal */
    start_anim(s_id_title,    anim_opa_cb,    0,   255, 2280, 420, lv_anim_path_ease_out);
    start_anim(s_id_title,    anim_y_cb,      108, 96,  2280, 420, lv_anim_path_ease_out);
    start_anim(s_id_rule,     anim_rule_w_cb, 0,   148, 2420, 360, lv_anim_path_ease_out);
    start_anim(s_id_sub,      anim_opa_cb,    0,   255, 2560, 360, lv_anim_path_ease_out);
    start_anim(s_status_card, anim_opa_cb,    0,   255, 2900, 360, lv_anim_path_ease_out);

    s_boot_start_us = esp_timer_get_time();
    s_last_tick_us  = s_boot_start_us;
    s_anim_timer    = lv_timer_create(boot_timer_cb, VM_TIMER_MS, NULL);

    if (lock_lvgl) {
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "Futuristic boot animation started");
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

    if (s_anim_timer) {
        lv_timer_del(s_anim_timer);
        s_anim_timer = NULL;
    }

    if (s_boot_layer) {
        lv_obj_del(s_boot_layer);
        s_boot_layer = NULL;
    }

    s_glow_outer  = NULL;
    s_glow_mid    = NULL;
    s_core_orb    = NULL;
    s_core_center = NULL;
    s_arc_violet  = NULL;
    s_arc_blue    = NULL;
    s_arc_cyan    = NULL;
    s_pulse_ring  = NULL;
    s_id_title    = NULL;
    s_id_rule     = NULL;
    s_id_sub      = NULL;
    s_status_card = NULL;
    s_dot_dsp     = NULL;
    s_lbl_dsp     = NULL;
    s_dot_core    = NULL;
    s_lbl_core    = NULL;
    s_dot_net     = NULL;
    s_lbl_net     = NULL;
    s_dot_agent   = NULL;
    s_lbl_agent   = NULL;

    for (int i = 0; i < VM_PARTICLE_COUNT; i++) {
        s_particles[i].obj = NULL;
    }

    if (lock_lvgl) {
        lvgl_port_unlock();
    }
}
