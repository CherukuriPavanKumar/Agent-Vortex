/*
 * =============================================================================
 * Agent Vortex Handheld — Vortex Core Visual Identity & Boot Animation
 *
 * Owns the boot layer: the visuals live in vortex_boot_fx.c, the live system
 * status lines and the hand-over to the home screen (~4.3 s) live here.
 * Preserves state profiles for future IDLE/LISTENING/PLANNING/EXECUTING/
 * APPROVAL/RESPONDING/ERROR states.
 * =============================================================================
 */

#include "vortex_core.h"
#include "vortex_boot_fx.h"

#include <string.h>

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "VORTEX_CORE";

/* ── Palette ("Vortex Ring") ─────────────────────────────────────────────── */
#define COL_BG             0x000000
#define COL_LINE           0x303030
#define COL_DIM            0x888888
#define COL_HI             0xF0F0F0
#define COL_AMBER          0xE89838
#define COL_RED            0xE04848

LV_FONT_DECLARE(vx_font_label_13)

/* ── Layout & Timing ─────────────────────────────────────────────────────── */
#define VM_SCREEN_W        320
#define VM_SCREEN_H        240
#define VM_FRAME_MS        33      /* 30 FPS */
#define VM_MAX_STEP_MS     50      /* A slow frame slows the motion down instead of skipping it */
#define VM_TASK_PRIO       4       /* Same as the LVGL task */
#define VM_TASK_STACK      8192
#define VM_CELLS           4
#define VM_CELL_IN_MS      260

/* ── Future State Profile Table (Architecture Preservation) ──────────────── */
static const vortex_core_state_profile_t s_state_profiles[VORTEX_CORE_STATE_COUNT] = {
    [VORTEX_CORE_STATE_BOOTING] = {
        .primary_color    = COL_HI,
        .secondary_color  = COL_DIM,
        .accent_color     = COL_DIM,
        .spin_speed_deg_s = 140,
        .breath_period_ms = 2200,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_IDLE] = {
        .primary_color    = COL_HI,
        .secondary_color  = COL_DIM,
        .accent_color     = COL_DIM,
        .spin_speed_deg_s = 42,
        .breath_period_ms = 2800,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_LISTENING] = {
        .primary_color    = COL_AMBER,
        .secondary_color  = COL_HI,
        .accent_color     = COL_DIM,
        .spin_speed_deg_s = 110,
        .breath_period_ms = 900,
        .orbit_particles  = true,
        .audio_reactive   = true,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_PLANNING] = {
        .primary_color    = COL_DIM,
        .secondary_color  = COL_HI,
        .accent_color     = COL_DIM,
        .spin_speed_deg_s = 135,
        .breath_period_ms = 1400,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_EXECUTING] = {
        .primary_color    = COL_HI,
        .secondary_color  = COL_DIM,
        .accent_color     = COL_HI,
        .spin_speed_deg_s = 260,
        .breath_period_ms = 800,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_APPROVAL] = {
        .primary_color    = COL_AMBER,
        .secondary_color  = COL_HI,
        .accent_color     = COL_AMBER,
        .spin_speed_deg_s = 75,
        .breath_period_ms = 1600,
        .orbit_particles  = true,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_RESPONDING] = {
        .primary_color    = COL_HI,
        .secondary_color  = COL_HI,
        .accent_color     = COL_DIM,
        .spin_speed_deg_s = 70,
        .breath_period_ms = 1800,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = false,
    },
    [VORTEX_CORE_STATE_ERROR] = {
        .primary_color    = COL_RED,
        .secondary_color  = COL_DIM,
        .accent_color     = COL_RED,
        .spin_speed_deg_s = 24,
        .breath_period_ms = 1100,
        .orbit_particles  = false,
        .audio_reactive   = false,
        .broken_ring      = true,
    },
};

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
static vortex_core_boot_done_cb_t s_done_cb     = NULL;
static void                      *s_done_ctx    = NULL;

/* Widgets */
static lv_obj_t   *s_boot_layer    = NULL;
static lv_obj_t   *s_boot_fx       = NULL;
static lv_obj_t   *s_status_card   = NULL;
static lv_obj_t   *s_dot_dsp       = NULL;
static lv_obj_t   *s_lbl_dsp       = NULL;
static lv_obj_t   *s_dot_core      = NULL;
static lv_obj_t   *s_lbl_core      = NULL;
static lv_obj_t   *s_dot_net       = NULL;
static lv_obj_t   *s_lbl_net       = NULL;
static lv_obj_t   *s_dot_agent     = NULL;
static lv_obj_t   *s_lbl_agent     = NULL;

static lv_obj_t   *s_status_line  = NULL;
static bool        s_status_dirty = false;
static lv_obj_t   *s_cells[VM_CELLS];
static int32_t     s_line_opa     = 0;
static int32_t     s_cell_opa[VM_CELLS];

/* ── Helpers ─────────────────────────────────────────────────────────────── */

/* Finished items are bright, pending ones dim, faults red */
static void set_status_cell(lv_obj_t *dot, lv_obj_t *lbl, const char *text, uint32_t col)
{
    if (!dot || !lbl || strcmp(lv_label_get_text(lbl), text) == 0) return;
    lv_obj_set_style_bg_color(dot, lv_color_hex(col), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(col), 0);
    lv_label_set_text(lbl, text);
}

static void refresh_status_widgets(void)
{
    if (!s_status_card) return;

    bool dsp = s_boot_status.display_ready, core = s_boot_status.core_initialized;
    set_status_cell(s_dot_dsp, s_lbl_dsp, dsp ? "Display Ready" : "Display Init", dsp ? COL_HI : COL_DIM);
    set_status_cell(s_dot_core, s_lbl_core, core ? "Core Initialized" : "Core Starting", core ? COL_HI : COL_DIM);

    switch (s_boot_status.net_state) {
    case VORTEX_BOOT_NET_CONNECTED: set_status_cell(s_dot_net, s_lbl_net, "Net Connected",  COL_HI);  break;
    case VORTEX_BOOT_NET_OFFLINE:   set_status_cell(s_dot_net, s_lbl_net, "Net Offline",    COL_RED); break;
    default:                        set_status_cell(s_dot_net, s_lbl_net, "Net Connecting", COL_DIM); break;
    }

    switch (s_boot_status.agent_state) {
    case VORTEX_BOOT_AGENT_CONNECTING: set_status_cell(s_dot_agent, s_lbl_agent, "Agent Syncing", COL_DIM); break;
    case VORTEX_BOOT_AGENT_ONLINE:     set_status_cell(s_dot_agent, s_lbl_agent, "Agent Online",  COL_HI);  break;
    case VORTEX_BOOT_AGENT_OFFLINE:    set_status_cell(s_dot_agent, s_lbl_agent, "Agent Offline", COL_RED); break;
    default:                           set_status_cell(s_dot_agent, s_lbl_agent, "Agent Standby", COL_DIM); break;
    }
}

/* ── Status line animation ───────────────────────────────────────────────── */

/* 0..256 -> 0..256, decelerating */
static int32_t progress(int32_t t, int32_t start, int32_t dur)
{
    int32_t k = LV_CLAMP(0, (t - start) * 256 / dur, 256);
    return 256 - (256 - k) * (256 - k) / 256;
}

static void set_opa(lv_obj_t *obj, int32_t *current, int32_t opa)
{
    if (*current == opa) return;    /* setting a style always redraws */
    *current = opa;
    lv_obj_set_style_opa(obj, (lv_opa_t)opa, 0);
}

/* Cells slide in one after the other and fade out together on exit */
static void animate_status(int32_t t)
{
    int32_t stay = 256 - progress(t, VORTEX_BOOT_END_MS, VORTEX_BOOT_EXIT_MS * 2 / 3);

    set_opa(s_status_line, &s_line_opa, progress(t, VORTEX_BOOT_STATUS_MS, VM_CELL_IN_MS) * stay * 255 / 65536);
    for (int i = 0; i < VM_CELLS; i++) {
        int32_t in = progress(t, VORTEX_BOOT_STATUS_MS + i * 90, VM_CELL_IN_MS);
        int32_t opa = in * stay * 255 / 65536;
        if (s_cell_opa[i] == opa) continue;
        lv_obj_set_style_translate_x(s_cells[i], (lv_coord_t)((256 - in) * 14 / 256), 0);
        set_opa(s_cells[i], &s_cell_opa[i], opa);
    }
}

/* ── Frame Sequencer (30 FPS target) ─────────────────────────────────────── */

/*
 * The boot animation runs while Wi-Fi connects. The WPA3 handshake alone keeps core 0
 * busy for ~0.5 s at a time, and the LVGL task gets tied to core 0 by its first use of
 * the FPU. So the boot draws from its own task on core 1, which ends with the boot.
 */
static void boot_task(void *arg)
{
    (void)arg;
    int64_t last_us = 0;
    int32_t t_ms = 0;

    for (bool running = true; running;) {
        int64_t frame_us = esp_timer_get_time();

        lvgl_port_lock(0);
        int64_t now_us = esp_timer_get_time();
        if (last_us) {
            lv_obj_update_layout(lv_scr_act());     /* settle the hidden home screen while redraws are off */
            lv_disp_enable_invalidation(NULL, true);
            t_ms += (int32_t)LV_MIN((now_us - last_us) / 1000, VM_MAX_STEP_MS);
        }
        last_us = now_us;

        if (!s_boot_active) {               /* destroyed from outside */
            running = false;
            lv_obj_invalidate(lv_scr_act());
        } else if (t_ms >= (int32_t)(VORTEX_BOOT_END_MS + VORTEX_BOOT_EXIT_MS)) {
            running = false;
            vortex_core_destroy(false);
            s_core_state = VORTEX_CORE_STATE_IDLE;
            ESP_LOGI(TAG, "Boot sequence complete -> home screen");
            if (s_done_cb) s_done_cb(s_done_ctx);
        } else {
            if (s_status_dirty) refresh_status_widgets();
            s_status_dirty = false;
            animate_status(t_ms);
            if (s_boot_fx) vortex_boot_fx_tick(s_boot_fx, (uint32_t)t_ms);
        }
        lv_refr_now(NULL);
        /* Between frames, ignore redraws of the home screen hidden below. It is drawn
         * in full when the boot layer goes away. */
        if (running) lv_disp_enable_invalidation(NULL, false);
        lvgl_port_unlock();

        /* Always leave a gap, so status updates can get the lock */
        int32_t spent_ms = (int32_t)((esp_timer_get_time() - frame_us) / 1000);
        vTaskDelay(pdMS_TO_TICKS(LV_MAX(VM_FRAME_MS - spent_ms, 3)));
    }
    vTaskDelete(NULL);
}

static void create_status_cell(lv_obj_t *parent,
                               lv_coord_t x,
                               lv_coord_t y,
                               lv_obj_t **out_cell,
                               lv_obj_t **out_dot,
                               lv_obj_t **out_lbl)
{
    lv_obj_t *cell = lv_obj_create(parent);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, 136, 18);
    lv_obj_set_pos(cell, x, y);
    lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(cell, LV_OPA_TRANSP, 0);
    *out_cell = cell;

    lv_obj_t *dot = lv_obj_create(cell);
    lv_obj_set_size(dot, 6, 6);
    lv_obj_set_pos(dot, 0, 5);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lbl = lv_label_create(cell);
    lv_label_set_text(lbl, "");
    lv_obj_set_style_text_font(lbl, &vx_font_label_13, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_DIM), 0);
    lv_obj_set_pos(lbl, 13, 0);
    lv_obj_set_size(lbl, 123, 18);      /* fixed: a text change must not trigger a new layout */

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
    s_core_state  = VORTEX_CORE_STATE_BOOTING;
    s_done_cb     = on_done;
    s_done_ctx    = user_ctx;

    if (initial_status) {
        s_boot_status = *initial_status;
    }

    /* Opaque from the first frame, so the home screen never shows through */
    s_boot_layer = lv_obj_create(parent);
    lv_obj_set_size(s_boot_layer, VM_SCREEN_W, VM_SCREEN_H);
    lv_obj_set_pos(s_boot_layer, 0, 0);
    lv_obj_set_style_bg_color(s_boot_layer, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(s_boot_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_boot_layer, 0, 0);
    lv_obj_set_style_radius(s_boot_layer, 0, 0);
    lv_obj_set_style_pad_all(s_boot_layer, 0, 0);
    lv_obj_clear_flag(s_boot_layer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    s_boot_fx = vortex_boot_fx_create(s_boot_layer);

    /* System status, under a hairline */
    s_status_card = lv_obj_create(s_boot_layer);
    lv_obj_set_size(s_status_card, 304, 60);
    lv_obj_set_pos(s_status_card, 8, 168);
    lv_obj_set_style_bg_opa(s_status_card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_status_card, 0, 0);
    lv_obj_set_style_radius(s_status_card, 0, 0);
    lv_obj_set_style_pad_all(s_status_card, 0, 0);
    lv_obj_clear_flag(s_status_card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *line = lv_obj_create(s_status_card);
    s_status_line = line;
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, 304, 1);
    lv_obj_set_style_bg_color(line, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(line, LV_OPA_TRANSP, 0);

    create_status_cell(s_status_card, 20,  10, &s_cells[0], &s_dot_dsp,   &s_lbl_dsp);
    create_status_cell(s_status_card, 168, 10, &s_cells[1], &s_dot_core,  &s_lbl_core);
    create_status_cell(s_status_card, 20,  34, &s_cells[2], &s_dot_net,   &s_lbl_net);
    create_status_cell(s_status_card, 168, 34, &s_cells[3], &s_dot_agent, &s_lbl_agent);
    refresh_status_widgets();

    /* Without the task the home screen simply shows at once */
    if (xTaskCreatePinnedToCore(boot_task, "vortex_boot", VM_TASK_STACK, NULL, VM_TASK_PRIO, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "No memory for the boot animation");
        vortex_core_destroy(false);
        s_core_state = VORTEX_CORE_STATE_IDLE;
    }

    if (lock_lvgl) {
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "Futuristic boot animation started");
    return ESP_OK;
}

void vortex_core_set_boot_status(const vortex_core_boot_status_t *status)
{
    if (!status) return;
    if (!lvgl_port_lock(500)) return;   /* longer than a full redraw (~75 ms) */
    s_boot_status  = *status;
    s_status_dirty = true;      /* the boot task shows it with its next frame */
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

    if (s_boot_layer) {
        lv_obj_del(s_boot_layer);
        s_boot_layer = NULL;
    }

    s_boot_fx     = NULL;
    s_status_card = NULL;
    s_status_line = NULL;
    s_dot_dsp     = NULL;
    s_lbl_dsp     = NULL;
    s_dot_core    = NULL;
    s_lbl_core    = NULL;
    s_dot_net     = NULL;
    s_lbl_net     = NULL;
    s_dot_agent   = NULL;
    s_lbl_agent   = NULL;

    if (lock_lvgl) {
        lvgl_port_unlock();
    }
}
