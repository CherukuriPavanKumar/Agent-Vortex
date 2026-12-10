/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Polished LVGL 8.3 Landscape UI (320x240)
 *
 * Aesthetics: "Obsidian & Ember"
 *   - 320x240 landscape (rotated 90 deg CCW from 180 deg portrait)
 *   - Minimalist ~2.4 s geometric boot animation
 *   - Live INMP441 14-bar equalizer & elapsed timer during voice capture
 *   - Side-by-side dual counter-rotating orbital loader during STT/LLM/Tool run
 *   - Rich Markdown renderer (headings, bright highlights, inline code, bullets)
 *     + UTF-8 emoji/unsupported-glyph sanitizer (zero tofu boxes)
 *   - Non-overlapping scrollable card + contextual 3-button dock
 * =============================================================================
 */

#include "vortex_ui.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "vortex_audio.h"

/* ── Geometry (320x240 landscape) ────────────────────────────────────────── */
#define UI_W              320
#define UI_H              240
#define WAVE_BAR_COUNT    14
#define ANIM_PERIOD_MS    40
#define SAN_BUF_CAP       4096
#define FMT_BUF_CAP       6144

/* ── Palette ─────────────────────────────────────────────────────────────── */
#define COL_BG_CANVAS     0x090B10
#define COL_BG_TOPBAR     0x0D1119
#define COL_BG_CARD       0x121620
#define COL_BORDER_DIM    0x20293A
#define COL_TEXT_PRIMARY  0xF1F5F9
#define COL_TEXT_BODY     0xCBD5E1
#define COL_TEXT_MUTED    0x64748B

#define COL_EMBER         0xF97316
#define COL_CYAN          0x38BDF8
#define COL_CYAN_DEEP     0x0284C7
#define COL_EMERALD       0x10B981
#define COL_AMBER         0xF59E0B
#define COL_CORAL         0xEF4444

/* ── Widget handles ──────────────────────────────────────────────────────── */
static lv_obj_t *s_status_dot    = NULL;
static lv_obj_t *s_net_pill      = NULL;
static lv_obj_t *s_net_lbl       = NULL;

static lv_obj_t *s_prompt_card   = NULL;
static lv_obj_t *s_prompt_layer  = NULL;
static lv_obj_t *s_prompt_accent = NULL;
static lv_obj_t *s_prompt_lbl    = NULL;

static lv_obj_t *s_wave_layer    = NULL;
static lv_obj_t *s_wave_time_lbl = NULL;
static lv_obj_t *s_wave_bars[WAVE_BAR_COUNT] = { NULL };
static lv_obj_t *s_wave_prog     = NULL;

static lv_obj_t *s_stage_card    = NULL;
static lv_obj_t *s_stage_icon    = NULL;
static lv_obj_t *s_stage_lbl     = NULL;
static lv_obj_t *s_badge_pill    = NULL;
static lv_obj_t *s_badge_lbl     = NULL;

static lv_obj_t *s_loader_layer  = NULL;
static lv_obj_t *s_arc_outer     = NULL;
static lv_obj_t *s_arc_inner     = NULL;
static lv_obj_t *s_loader_glyph  = NULL;
static lv_obj_t *s_loader_title  = NULL;
static lv_obj_t *s_loader_sub    = NULL;

static lv_obj_t *s_reply_box     = NULL;
static lv_obj_t *s_detail_lbl    = NULL;
static lv_obj_t *s_hint_lbl      = NULL;
static lv_obj_t *s_hitl_bar      = NULL;

static lv_obj_t *s_dock_btn[VORTEX_BTN_COUNT] = { NULL };
static lv_obj_t *s_dock_lbl[VORTEX_BTN_COUNT] = { NULL };
static bool      s_btn_pressed[VORTEX_BTN_COUNT] = { false };

static lv_obj_t *s_splash_layer  = NULL;
static lv_obj_t *s_splash_arc1   = NULL;
static lv_obj_t *s_splash_arc2   = NULL;
static lv_obj_t *s_splash_dot    = NULL;
static lv_obj_t *s_splash_title  = NULL;
static lv_obj_t *s_splash_line   = NULL;
static lv_obj_t *s_splash_sub    = NULL;
static lv_obj_t *s_splash_bar    = NULL;

static lv_timer_t *s_anim_timer  = NULL;

/* Scratch formatting buffers in PSRAM */
static char *s_san_buf = NULL;
static char *s_fmt_buf = NULL;

/* Animation & layout state */
static vortex_ui_stage_t s_stage          = VORTEX_UI_STAGE_OFFLINE;
static bool              s_overflows      = false;
static lv_coord_t        s_scroll_target  = 0;
static int16_t           s_anim_tick      = 0;
static int64_t           s_boot_start_us  = 0;
static bool              s_splash_fading  = false;
static uint8_t           s_wave_smooth[WAVE_BAR_COUNT] = { 0 };

static void update_dock_keys(void);
static void update_page_badge(lv_coord_t target_y);

/* ── UTF-8 Sanitizer & Rich Markdown -> LVGL Formatter ───────────────────── */

static uint32_t next_utf8_cp(const char **pp)
{
    const unsigned char *s = (const unsigned char *)(*pp);
    uint32_t cp = s[0];
    if (cp < 0x80u) {
        *pp += 1;
        return cp;
    }
    if ((cp & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        cp = ((cp & 0x1Fu) << 6) | (s[1] & 0x3Fu);
        *pp += 2;
        return cp;
    }
    if ((cp & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        cp = ((cp & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
        *pp += 3;
        return cp;
    }
    if ((cp & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        cp = ((cp & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
             ((uint32_t)(s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
        *pp += 4;
        return cp;
    }
    *pp += 1;
    return 0;
}

/* Strip emojis/unsupported glyphs so Montserrat 12 never draws tofu rectangles */
static void sanitize_utf8_for_font(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0) return;

    const char *p = src;
    size_t out = 0;

    while (*p && out + 4 < cap) {
        uint32_t cp = next_utf8_cp(&p);
        if (cp == '\r' || cp == 0) continue;

        if (cp == '\t') cp = ' ';
        if (cp == 0x00A0u) cp = ' ';

        /* Normalize common typographic punctuation to ASCII */
        if (cp == 0x2018u || cp == 0x2019u) { dst[out++] = '\''; continue; }
        if (cp == 0x201Cu || cp == 0x201Du) { dst[out++] = '"';  continue; }
        if (cp == 0x2013u || cp == 0x2014u || cp == 0x2212u) { dst[out++] = '-'; continue; }
        if (cp == 0x2026u) {
            memcpy(dst + out, "...", 3); out += 3; continue;
        }
        if (cp == 0x2192u) { memcpy(dst + out, "->", 2); out += 2; continue; }
        if (cp == 0x2190u) { memcpy(dst + out, "<-", 2); out += 2; continue; }
        if (cp == 0x00D7u) { dst[out++] = 'x'; continue; }

        /* Supported directly in Montserrat 12: printable ASCII, newline, deg, bullet */
        if (cp == '\n' || (cp >= 0x20u && cp <= 0x7Eu)) {
            /* Collapse double spaces left behind when an emoji between spaces is stripped */
            if (cp == ' ' && out > 0 && dst[out - 1] == ' ') {
                /* Preserve indentation at line start only */
                bool at_indent = true;
                for (size_t k = out; k > 0 && dst[k - 1] != '\n'; k--) {
                    if (dst[k - 1] != ' ') { at_indent = false; break; }
                }
                if (!at_indent) continue;
            }
            dst[out++] = (char)cp;
            continue;
        }
        if (cp == 0x00B0u) { dst[out++] = '\xC2'; dst[out++] = '\xB0'; continue; }
        if (cp == 0x2022u) { dst[out++] = '\xE2'; dst[out++] = '\x80'; dst[out++] = '\xA2'; continue; }
        /* All other multi-byte glyphs / emojis (4-byte U+1Fxxx, dingbats, etc.) dropped cleanly */
    }

    while (out > 0 && (dst[out - 1] == ' ' || dst[out - 1] == '\n')) {
        out--;
    }
    dst[out] = '\0';
}

static size_t fmt_append_char(char *dst, size_t pos, size_t cap, char c, bool escape_hash)
{
    if (c == '#' && escape_hash) {
        if (pos + 2 < cap) { dst[pos++] = '#'; dst[pos++] = '#'; }
        return pos;
    }
    if (pos + 1 < cap) dst[pos++] = c;
    return pos;
}

static size_t fmt_append_str(char *dst, size_t pos, size_t cap, const char *s)
{
    while (*s && pos + 1 < cap) {
        dst[pos++] = *s++;
    }
    return pos;
}

/* Format inline Markdown (**bold**, `code`, [label](url), *em*) using LVGL #RRGGBB ...# */
static size_t emit_inline_md(const char *line,
                             size_t len,
                             char *dst,
                             size_t pos,
                             size_t cap,
                             bool allow_color_tags)
{
    size_t i = 0;
    while (i < len && pos + 16 < cap) {
        /* **bold** or __bold__ */
        if ((i + 1 < len) &&
            ((line[i] == '*' && line[i + 1] == '*') ||
             (line[i] == '_' && line[i + 1] == '_'))) {
            char mark = line[i];
            size_t end = i + 2;
            while (end + 1 < len && !(line[end] == mark && line[end + 1] == mark)) {
                end++;
            }
            if (end + 1 < len && end > i + 2) {
                if (allow_color_tags) pos = fmt_append_str(dst, pos, cap, "#FFFFFF ");
                for (size_t k = i + 2; k < end; k++) {
                    pos = fmt_append_char(dst, pos, cap, line[k], allow_color_tags);
                }
                if (allow_color_tags) pos = fmt_append_char(dst, pos, cap, '#', false);
                i = end + 2;
                continue;
            }
            i += 2;
            continue;
        }

        /* `inline code` */
        if (line[i] == '`') {
            size_t end = i + 1;
            while (end < len && line[end] != '`') end++;
            if (end < len && end > i + 1) {
                if (allow_color_tags) pos = fmt_append_str(dst, pos, cap, "#F97316 ");
                for (size_t k = i + 1; k < end; k++) {
                    pos = fmt_append_char(dst, pos, cap, line[k], allow_color_tags);
                }
                if (allow_color_tags) pos = fmt_append_char(dst, pos, cap, '#', false);
                i = end + 1;
                continue;
            }
        }

        /* [label](url) -> keep clean label */
        if (line[i] == '[') {
            size_t rb = i + 1;
            while (rb < len && line[rb] != ']') rb++;
            if (rb + 2 < len && line[rb] == ']' && line[rb + 1] == '(') {
                size_t rp = rb + 2;
                while (rp < len && line[rp] != ')') rp++;
                if (rp < len) {
                    if (allow_color_tags) pos = fmt_append_str(dst, pos, cap, "#38BDF8 ");
                    for (size_t k = i + 1; k < rb; k++) {
                        pos = fmt_append_char(dst, pos, cap, line[k], allow_color_tags);
                    }
                    if (allow_color_tags) pos = fmt_append_char(dst, pos, cap, '#', false);
                    i = rp + 1;
                    continue;
                }
            }
        }

        /* Single *italic* -> strip outer asterisks cleanly */
        if (line[i] == '*' && (i + 1 < len) && line[i + 1] != ' ') {
            size_t end = i + 1;
            while (end < len && line[end] != '*') end++;
            if (end < len && end > i + 1 && line[end - 1] != ' ') {
                for (size_t k = i + 1; k < end; k++) {
                    pos = fmt_append_char(dst, pos, cap, line[k], allow_color_tags);
                }
                i = end + 1;
                continue;
            }
        }

        pos = fmt_append_char(dst, pos, cap, line[i], allow_color_tags);
        i++;
    }
    return pos;
}

static bool is_hr_line(const char *s, size_t len)
{
    if (len < 3) return false;
    char ch = s[0];
    if (ch != '-' && ch != '*' && ch != '_' && ch != '=') return false;
    for (size_t i = 0; i < len; i++) {
        if (s[i] != ch && s[i] != ' ') return false;
    }
    return true;
}

static const char *format_markdown_for_lvgl(const char *src)
{
    if (!src) return "";
    if (!s_san_buf || !s_fmt_buf) return src;

    sanitize_utf8_for_font(src, s_san_buf, SAN_BUF_CAP);

    const char *p   = s_san_buf;
    size_t      pos = 0;
    bool        in_code_block = false;
    int         blank_run     = 0;

    while (*p && pos + 32 < FMT_BUF_CAP) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        /* Trim trailing spaces on line */
        while (len > 0 && p[len - 1] == ' ') len--;

        /* Trim leading spaces for structural checks, remembering indent */
        size_t indent = 0;
        while (indent < len && p[indent] == ' ') indent++;
        const char *t    = p + indent;
        size_t      tlen = len - indent;

        /* Skip code fence markers ```lang */
        if (tlen >= 3 && strncmp(t, "```", 3) == 0) {
            in_code_block = !in_code_block;
            p = eol ? (eol + 1) : (p + strlen(p));
            continue;
        }

        /* Skip horizontal rules */
        if (!in_code_block && is_hr_line(t, tlen)) {
            p = eol ? (eol + 1) : (p + strlen(p));
            continue;
        }

        /* Collapse consecutive blank lines */
        if (tlen == 0) {
            if (pos > 0 && blank_run == 0) {
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '\n', false);
                blank_run = 1;
            }
            p = eol ? (eol + 1) : (p + strlen(p));
            continue;
        }
        blank_run = 0;

        if (in_code_block) {
            pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "#F97316 ");
            for (size_t k = 0; k < len; k++) {
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, p[k], true);
            }
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '#', false);
        } else if (t[0] == '#') {
            /* Headings (# / ## / ###) -> clean sky-blue section title */
            size_t h = 0;
            while (h < tlen && h < 6 && t[h] == '#') h++;
            if (h < tlen && t[h] == ' ') {
                while (h < tlen && t[h] == ' ') h++;
                pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "#38BDF8 ");
                pos = emit_inline_md(t + h, tlen - h, s_fmt_buf, pos, FMT_BUF_CAP, false);
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '#', false);
            } else {
                pos = emit_inline_md(t, tlen, s_fmt_buf, pos, FMT_BUF_CAP, true);
            }
        } else if (tlen >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
            /* Markdown bullet -> real LVGL bullet dot */
            if (indent >= 2) pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "  ");
            pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, LV_SYMBOL_BULLET " ");
            pos = emit_inline_md(t + 2, tlen - 2, s_fmt_buf, pos, FMT_BUF_CAP, true);
        } else if (tlen >= 2 && t[0] == '>' && t[1] == ' ') {
            pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "#94A3B8 ");
            pos = emit_inline_md(t + 2, tlen - 2, s_fmt_buf, pos, FMT_BUF_CAP, false);
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '#', false);
        } else {
            pos = emit_inline_md(t, tlen, s_fmt_buf, pos, FMT_BUF_CAP, true);
        }

        if (eol) {
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '\n', false);
            p = eol + 1;
        } else {
            break;
        }
    }

    while (pos > 0 && s_fmt_buf[pos - 1] == '\n') pos--;
    s_fmt_buf[pos] = '\0';
    return s_fmt_buf;
}

/* ── Stage & Animation Helpers ───────────────────────────────────────────── */

static uint32_t stage_accent_color(vortex_ui_stage_t st)
{
    switch (st) {
    case VORTEX_UI_STAGE_READY:
    case VORTEX_UI_STAGE_REPLY:        return COL_EMERALD;
    case VORTEX_UI_STAGE_LISTENING:
    case VORTEX_UI_STAGE_TRANSCRIBING: return COL_CYAN;
    case VORTEX_UI_STAGE_THINKING:
    case VORTEX_UI_STAGE_STREAMING:
    case VORTEX_UI_STAGE_EXECUTING:    return COL_EMBER;
    case VORTEX_UI_STAGE_HITL:         return COL_AMBER;
    case VORTEX_UI_STAGE_ERROR:
    case VORTEX_UI_STAGE_OFFLINE:      return COL_CORAL;
    }
    return COL_CYAN;
}

static const char *stage_icon_glyph(vortex_ui_stage_t st)
{
    switch (st) {
    case VORTEX_UI_STAGE_READY:
    case VORTEX_UI_STAGE_REPLY:        return LV_SYMBOL_OK;
    case VORTEX_UI_STAGE_LISTENING:    return LV_SYMBOL_BULLET;
    case VORTEX_UI_STAGE_TRANSCRIBING: return LV_SYMBOL_UPLOAD;
    case VORTEX_UI_STAGE_THINKING:
    case VORTEX_UI_STAGE_STREAMING:    return LV_SYMBOL_CHARGE;
    case VORTEX_UI_STAGE_HITL:         return LV_SYMBOL_WARNING;
    case VORTEX_UI_STAGE_EXECUTING:    return LV_SYMBOL_REFRESH;
    case VORTEX_UI_STAGE_ERROR:        return LV_SYMBOL_CLOSE;
    case VORTEX_UI_STAGE_OFFLINE:      return LV_SYMBOL_WIFI;
    }
    return LV_SYMBOL_BULLET;
}

static void splash_anim_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void splash_anim_y_cb(void *obj, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)obj, (lv_coord_t)v);
}

static void splash_anim_w_cb(void *obj, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)obj, (lv_coord_t)v);
    lv_obj_set_x((lv_obj_t *)obj, (UI_W - (lv_coord_t)v) / 2);
}

static void splash_anim_arc_end_cb(void *obj, int32_t v)
{
    lv_arc_set_end_angle((lv_obj_t *)obj, (uint16_t)v);
}

static void splash_anim_bar_cb(void *obj, int32_t v)
{
    lv_bar_set_value((lv_obj_t *)obj, v, LV_ANIM_OFF);
}

static void splash_anim_ready_cb(lv_anim_t *a)
{
    (void)a;
    if (s_splash_layer) {
        lv_obj_del(s_splash_layer);
        s_splash_layer = NULL;
        s_splash_arc1  = NULL;
        s_splash_arc2  = NULL;
        s_splash_dot   = NULL;
        s_splash_title = NULL;
        s_splash_line  = NULL;
        s_splash_sub   = NULL;
        s_splash_bar   = NULL;
    }
}

static void ui_anim_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_anim_tick++;

    /* 1. Minimalist boot reveal */
    if (s_splash_layer) {
        int16_t a1 = (int16_t)((270 + s_anim_tick * 4) % 360);
        int16_t a2 = (int16_t)((90 - ((s_anim_tick * 6) % 360) + 360) % 360);
        if (s_splash_arc1) lv_arc_set_rotation(s_splash_arc1, a1);
        if (s_splash_arc2) lv_arc_set_rotation(s_splash_arc2, a2);
        if (s_splash_dot) {
            int p = s_anim_tick % 30;
            int d = (p < 15) ? p : (30 - p);
            lv_obj_set_style_bg_opa(s_splash_dot, (lv_opa_t)(160 + (d * 95) / 15), 0);
        }

        if (!s_splash_fading && (esp_timer_get_time() - s_boot_start_us) > 2100000LL) {
            s_splash_fading = true;
            lv_anim_t anim;
            lv_anim_init(&anim);
            lv_anim_set_var(&anim, s_splash_layer);
            lv_anim_set_values(&anim, LV_OPA_COVER, LV_OPA_TRANSP);
            lv_anim_set_time(&anim, 380);
            lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
            lv_anim_set_exec_cb(&anim, splash_anim_opa_cb);
            lv_anim_set_ready_cb(&anim, splash_anim_ready_cb);
            lv_anim_start(&anim);
        }
        return;
    }

    /* 2. Breathing top-left status dot */
    if (s_status_dot) {
        int phase = s_anim_tick % 40;
        int dist  = (phase < 20) ? phase : (40 - phase);
        lv_opa_t opa = (lv_opa_t)(120 + (dist * 135) / 20);
        lv_obj_set_style_bg_opa(s_status_dot, opa, 0);
    }

    /* 3. Live 14-bar microphone spectrum while holding TALK */
    if (s_stage == VORTEX_UI_STAGE_LISTENING && s_wave_layer) {
        uint32_t elapsed_ms = 0;
        uint16_t lvl = vortex_audio_get_live_level(&elapsed_ms);

        static const uint8_t weights[WAVE_BAR_COUNT] = {
            28, 42, 58, 72, 86, 96, 100, 100, 96, 86, 72, 58, 42, 28
        };
        for (int i = 0; i < WAVE_BAR_COUNT; i++) {
            uint32_t phase_mod = (uint32_t)(((s_anim_tick + i * 3) % 7) * 8u);
            uint32_t target = (lvl * weights[i]) / 100u;
            if (lvl > 25) {
                target = (target * (82u + phase_mod)) / 110u;
            } else {
                target = 55u + (((s_anim_tick + i * 2) % 6) * 20u);
            }
            if (target > 1000u) target = 1000u;

            uint16_t sm = (uint16_t)((s_wave_smooth[i] * 5u + (uint16_t)(target / 10u) * 5u) / 10u);
            if (sm > 100u) sm = 100u;
            s_wave_smooth[i] = (uint8_t)sm;

            lv_coord_t h = (lv_coord_t)(4 + (sm * 20) / 100);
            if (s_wave_bars[i]) {
                lv_obj_set_height(s_wave_bars[i], h);
                lv_obj_set_style_bg_color(s_wave_bars[i],
                    lv_color_hex((sm > 62) ? COL_EMBER : COL_CYAN), 0);
            }
        }

        if (s_wave_time_lbl) {
            uint32_t secs   = elapsed_ms / 1000u;
            uint32_t tenths = (elapsed_ms % 1000u) / 100u;
            lv_label_set_text_fmt(s_wave_time_lbl, "%" PRIu32 ".%" PRIu32 "s", secs, tenths);
        }
        if (s_wave_prog) {
            int32_t pct = (int32_t)((elapsed_ms * 100u) / VORTEX_AUDIO_MAX_RECORD_MS);
            if (pct > 100) pct = 100;
            lv_bar_set_value(s_wave_prog, pct, LV_ANIM_OFF);
        }
    }

    /* 4. Dual counter-rotating orbital loader */
    if (s_loader_layer && !lv_obj_has_flag(s_loader_layer, LV_OBJ_FLAG_HIDDEN)) {
        int16_t r1 = (int16_t)((s_anim_tick * 11) % 360);
        int16_t r2 = (int16_t)((360 - ((s_anim_tick * 16) % 360)) % 360);
        if (s_arc_outer) lv_arc_set_rotation(s_arc_outer, r1);
        if (s_arc_inner) lv_arc_set_rotation(s_arc_inner, r2);
    }
}

/* ── Dock styling ────────────────────────────────────────────────────────── */

static void apply_dock_style(vortex_button_id_t id,
                             const char *text,
                             uint32_t bg,
                             uint32_t border,
                             uint32_t fg)
{
    if (!s_dock_btn[id] || !s_dock_lbl[id]) return;

    if (s_btn_pressed[id]) {
        lv_obj_set_y(s_dock_btn[id], 2);
        lv_obj_set_style_bg_color(s_dock_btn[id], lv_color_hex(border), 0);
        lv_obj_set_style_border_color(s_dock_btn[id], lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_color(s_dock_lbl[id], lv_color_hex(0xFFFFFF), 0);
    } else {
        lv_obj_set_y(s_dock_btn[id], 0);
        lv_obj_set_style_bg_color(s_dock_btn[id], lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(s_dock_btn[id], lv_color_hex(border), 0);
        lv_obj_set_style_text_color(s_dock_lbl[id], lv_color_hex(fg), 0);
    }
    if (text) {
        lv_label_set_text(s_dock_lbl[id], text);
    }
}

static void update_dock_keys(void)
{
    switch (s_stage) {
    case VORTEX_UI_STAGE_LISTENING:
        apply_dock_style(VORTEX_BTN_TALK,   LV_SYMBOL_BULLET " Live",    0x0E2A3F, COL_CYAN,    COL_CYAN);
        apply_dock_style(VORTEX_BTN_ACTION, LV_SYMBOL_MINUS,             0x121620, 0x1E2534,    0x334155);
        apply_dock_style(VORTEX_BTN_CANCEL, LV_SYMBOL_CLOSE " Abort",    0x2B1418, COL_CORAL,   COL_CORAL);
        break;

    case VORTEX_UI_STAGE_TRANSCRIBING:
    case VORTEX_UI_STAGE_THINKING:
    case VORTEX_UI_STAGE_STREAMING:
    case VORTEX_UI_STAGE_EXECUTING:
        apply_dock_style(VORTEX_BTN_TALK,   LV_SYMBOL_MINUS,             0x121620, 0x1E2534,    0x334155);
        apply_dock_style(VORTEX_BTN_ACTION, LV_SYMBOL_MINUS,             0x121620, 0x1E2534,    0x334155);
        apply_dock_style(VORTEX_BTN_CANCEL, LV_SYMBOL_CLOSE " Stop",     0x2B1418, COL_CORAL,   COL_CORAL);
        break;

    case VORTEX_UI_STAGE_HITL:
        apply_dock_style(VORTEX_BTN_TALK,   LV_SYMBOL_BULLET " Ask",     0x151B26, 0x273244,    0x94A3B8);
        apply_dock_style(VORTEX_BTN_ACTION, LV_SYMBOL_OK " Approve",     0x0F2D24, COL_EMERALD, COL_EMERALD);
        apply_dock_style(VORTEX_BTN_CANCEL, LV_SYMBOL_CLOSE " Deny",     0x2B1418, COL_CORAL,   COL_CORAL);
        break;

    case VORTEX_UI_STAGE_OFFLINE:
        apply_dock_style(VORTEX_BTN_TALK,   LV_SYMBOL_MINUS,             0x121620, 0x1E2534,    0x334155);
        apply_dock_style(VORTEX_BTN_ACTION, s_overflows ? (LV_SYMBOL_DOWN " Scroll") : LV_SYMBOL_MINUS,
                         0x121620, s_overflows ? COL_CYAN : 0x1E2534, s_overflows ? COL_CYAN : 0x334155);
        apply_dock_style(VORTEX_BTN_CANCEL, LV_SYMBOL_REFRESH " Retry",  0x1B2230, COL_AMBER,   COL_AMBER);
        break;

    case VORTEX_UI_STAGE_READY:
    case VORTEX_UI_STAGE_REPLY:
    case VORTEX_UI_STAGE_ERROR:
    default:
        apply_dock_style(VORTEX_BTN_TALK,   LV_SYMBOL_BULLET " Talk",    0x132033, COL_CYAN_DEEP, COL_CYAN);
        if (s_overflows) {
            bool at_end = (s_reply_box &&
                           s_scroll_target >= lv_obj_get_scroll_y(s_reply_box) + lv_obj_get_scroll_bottom(s_reply_box) - 2);
            apply_dock_style(VORTEX_BTN_ACTION,
                             at_end ? (LV_SYMBOL_UP " Top") : (LV_SYMBOL_DOWN " Scroll"),
                             0x112436, COL_CYAN, COL_CYAN);
        } else {
            apply_dock_style(VORTEX_BTN_ACTION, LV_SYMBOL_MINUS,         0x121620, 0x1E2534,    0x334155);
        }
        apply_dock_style(VORTEX_BTN_CANCEL, LV_SYMBOL_PLUS " New Chat",  0x151B26, 0x2A364B,    0xCBD5E1);
        break;
    }
}

static void update_page_badge(lv_coord_t target_y)
{
    if (!s_badge_pill || !s_badge_lbl || !s_reply_box) return;
    if (s_stage == VORTEX_UI_STAGE_HITL) return;

    lv_obj_update_layout(s_reply_box);
    lv_coord_t box_h = lv_obj_get_height(s_reply_box);
    lv_coord_t max_y = lv_obj_get_scroll_y(s_reply_box) + lv_obj_get_scroll_bottom(s_reply_box);
    lv_coord_t step  = (box_h > 20) ? (box_h - 18) : box_h;

    if (max_y <= 2 || step <= 0) {
        s_overflows = false;
        lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    s_overflows = true;
    int total_pages = (int)((max_y + step - 1) / step) + 1;
    int cur_page    = (int)((target_y + step / 2) / step) + 1;
    if (target_y >= max_y - 2) cur_page = total_pages;
    if (cur_page > total_pages) cur_page = total_pages;

    lv_label_set_text_fmt(s_badge_lbl, "%d/%d", cur_page, total_pages);
    lv_obj_set_style_bg_color(s_badge_pill, lv_color_hex(0x13263A), 0);
    lv_obj_set_style_border_color(s_badge_pill, lv_color_hex(COL_CYAN_DEEP), 0);
    lv_obj_set_style_text_color(s_badge_lbl, lv_color_hex(COL_CYAN), 0);
    lv_obj_clear_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
}

/* ── Construction ────────────────────────────────────────────────────────── */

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

static void create_boot_splash(lv_obj_t *scr)
{
    s_splash_layer = lv_obj_create(scr);
    lv_obj_set_size(s_splash_layer, UI_W, UI_H);
    lv_obj_set_pos(s_splash_layer, 0, 0);
    lv_obj_set_style_bg_color(s_splash_layer, lv_color_hex(COL_BG_CANVAS), 0);
    lv_obj_set_style_bg_opa(s_splash_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_splash_layer, 0, 0);
    lv_obj_set_style_radius(s_splash_layer, 0, 0);
    lv_obj_clear_flag(s_splash_layer, LV_OBJ_FLAG_SCROLLABLE);

    s_splash_arc1 = lv_arc_create(s_splash_layer);
    lv_obj_set_size(s_splash_arc1, 66, 66);
    lv_obj_align(s_splash_arc1, LV_ALIGN_CENTER, 0, -34);
    lv_arc_set_rotation(s_splash_arc1, 270);
    lv_arc_set_bg_angles(s_splash_arc1, 0, 360);
    lv_arc_set_angles(s_splash_arc1, 0, 0);
    lv_obj_remove_style(s_splash_arc1, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_splash_arc1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_splash_arc1, lv_color_hex(0x161B26), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_splash_arc1, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_splash_arc1, lv_color_hex(COL_TEXT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_splash_arc1, 3, LV_PART_INDICATOR);

    s_splash_arc2 = lv_arc_create(s_splash_layer);
    lv_obj_set_size(s_splash_arc2, 42, 42);
    lv_obj_align(s_splash_arc2, LV_ALIGN_CENTER, 0, -34);
    lv_arc_set_rotation(s_splash_arc2, 90);
    lv_arc_set_bg_angles(s_splash_arc2, 0, 360);
    lv_arc_set_angles(s_splash_arc2, 0, 0);
    lv_obj_remove_style(s_splash_arc2, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_splash_arc2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_splash_arc2, lv_color_hex(0x11151E), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_splash_arc2, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_splash_arc2, lv_color_hex(COL_EMBER), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_splash_arc2, 2, LV_PART_INDICATOR);

    s_splash_dot = lv_obj_create(s_splash_layer);
    lv_obj_set_size(s_splash_dot, 10, 10);
    lv_obj_align(s_splash_dot, LV_ALIGN_CENTER, 0, -34);
    lv_obj_set_style_radius(s_splash_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_splash_dot, lv_color_hex(COL_EMBER), 0);
    lv_obj_set_style_border_width(s_splash_dot, 0, 0);
    lv_obj_set_style_opa(s_splash_dot, LV_OPA_TRANSP, 0);

    s_splash_title = lv_label_create(s_splash_layer);
    lv_label_set_text(s_splash_title, "Vortex One");
    lv_obj_set_style_text_font(s_splash_title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_splash_title, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_style_opa(s_splash_title, LV_OPA_TRANSP, 0);
    lv_obj_align(s_splash_title, LV_ALIGN_CENTER, 0, 32);

    s_splash_line = lv_obj_create(s_splash_layer);
    lv_obj_set_size(s_splash_line, 0, 2);
    lv_obj_set_style_bg_color(s_splash_line, lv_color_hex(COL_EMBER), 0);
    lv_obj_set_style_border_width(s_splash_line, 0, 0);
    lv_obj_set_style_radius(s_splash_line, 1, 0);
    lv_obj_align(s_splash_line, LV_ALIGN_CENTER, 0, 40);

    s_splash_sub = lv_label_create(s_splash_layer);
    lv_label_set_text(s_splash_sub, "Personal Voice Agent");
    lv_obj_set_style_text_font(s_splash_sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_splash_sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_style_opa(s_splash_sub, LV_OPA_TRANSP, 0);
    lv_obj_align(s_splash_sub, LV_ALIGN_CENTER, 0, 56);

    s_splash_bar = lv_bar_create(s_splash_layer);
    lv_obj_set_size(s_splash_bar, 108, 2);
    lv_bar_set_range(s_splash_bar, 0, 100);
    lv_bar_set_value(s_splash_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_splash_bar, lv_color_hex(0x19202D), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_splash_bar, lv_color_hex(COL_TEXT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_opa(s_splash_bar, LV_OPA_TRANSP, 0);
    lv_obj_align(s_splash_bar, LV_ALIGN_CENTER, 0, 78);

    lv_obj_update_layout(s_splash_layer);
    lv_coord_t title_final_y = lv_obj_get_y(s_splash_title) - 16;

    start_anim(s_splash_dot,   splash_anim_opa_cb,     0,   255, 40,  320, lv_anim_path_ease_out);
    start_anim(s_splash_arc1,  splash_anim_arc_end_cb, 0,   300, 80,  620, lv_anim_path_ease_in_out);
    start_anim(s_splash_arc2,  splash_anim_arc_end_cb, 0,   210, 180, 560, lv_anim_path_ease_in_out);
    start_anim(s_splash_title, splash_anim_opa_cb,     0,   255, 320, 420, lv_anim_path_ease_out);
    start_anim(s_splash_title, splash_anim_y_cb,       title_final_y + 12, title_final_y, 320, 450, lv_anim_path_ease_out);
    start_anim(s_splash_line,  splash_anim_w_cb,       0,   64,  500, 380, lv_anim_path_ease_out);
    start_anim(s_splash_sub,   splash_anim_opa_cb,     0,   255, 680, 360, lv_anim_path_ease_out);
    start_anim(s_splash_bar,   splash_anim_opa_cb,     0,   255, 760, 260, lv_anim_path_ease_out);
    start_anim(s_splash_bar,   splash_anim_bar_cb,     0,   100, 820, 1180, lv_anim_path_ease_in_out);
}

void vortex_ui_init(void)
{
    if (!s_san_buf) {
        s_san_buf = heap_caps_calloc(1, SAN_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_fmt_buf) {
        s_fmt_buf = heap_caps_calloc(1, FMT_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    if (!lvgl_port_lock(0)) return;

    s_boot_start_us = esp_timer_get_time();

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG_CANVAS), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* ── 1. Top status bar (y=0..24) ─────────────────────────────────────── */
    lv_obj_t *topbar = lv_obj_create(scr);
    lv_obj_set_size(topbar, UI_W, 24);
    lv_obj_set_pos(topbar, 0, 0);
    lv_obj_set_style_bg_color(topbar, lv_color_hex(COL_BG_TOPBAR), 0);
    lv_obj_set_style_border_width(topbar, 0, 0);
    lv_obj_set_style_radius(topbar, 0, 0);
    lv_obj_set_style_pad_all(topbar, 0, 0);
    lv_obj_clear_flag(topbar, LV_OBJ_FLAG_SCROLLABLE);

    s_status_dot = lv_obj_create(topbar);
    lv_obj_set_size(s_status_dot, 8, 8);
    lv_obj_set_pos(s_status_dot, 12, 8);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(COL_EMBER), 0);
    lv_obj_set_style_border_width(s_status_dot, 0, 0);

    lv_obj_t *brand = lv_label_create(topbar);
    lv_label_set_text(brand, "Vortex One");
    lv_obj_set_style_text_font(brand, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(brand, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_pos(brand, 25, 4);

    s_net_pill = lv_obj_create(topbar);
    lv_obj_set_size(s_net_pill, 78, 18);
    lv_obj_align(s_net_pill, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_set_style_bg_color(s_net_pill, lv_color_hex(0x161E2E), 0);
    lv_obj_set_style_border_color(s_net_pill, lv_color_hex(COL_AMBER), 0);
    lv_obj_set_style_border_width(s_net_pill, 1, 0);
    lv_obj_set_style_radius(s_net_pill, 9, 0);
    lv_obj_set_style_pad_all(s_net_pill, 0, 0);
    lv_obj_clear_flag(s_net_pill, LV_OBJ_FLAG_SCROLLABLE);

    s_net_lbl = lv_label_create(s_net_pill);
    lv_label_set_text(s_net_lbl, LV_SYMBOL_WIFI " SYNC");
    lv_obj_set_style_text_font(s_net_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_net_lbl, lv_color_hex(COL_AMBER), 0);
    lv_obj_center(s_net_lbl);

    /* ── 2. Adaptive Prompt / Live Audio Header (y=27..61, w=300, h=34) ──── */
    s_prompt_card = lv_obj_create(scr);
    lv_obj_set_size(s_prompt_card, 300, 34);
    lv_obj_set_pos(s_prompt_card, 10, 27);
    lv_obj_set_style_bg_color(s_prompt_card, lv_color_hex(COL_BG_CARD), 0);
    lv_obj_set_style_border_color(s_prompt_card, lv_color_hex(COL_BORDER_DIM), 0);
    lv_obj_set_style_border_width(s_prompt_card, 1, 0);
    lv_obj_set_style_radius(s_prompt_card, 9, 0);
    lv_obj_set_style_pad_all(s_prompt_card, 0, 0);
    lv_obj_clear_flag(s_prompt_card, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt_layer = lv_obj_create(s_prompt_card);
    lv_obj_set_size(s_prompt_layer, 298, 32);
    lv_obj_set_pos(s_prompt_layer, 0, 0);
    lv_obj_set_style_bg_opa(s_prompt_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_prompt_layer, 0, 0);
    lv_obj_set_style_pad_all(s_prompt_layer, 0, 0);
    lv_obj_clear_flag(s_prompt_layer, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt_accent = lv_obj_create(s_prompt_layer);
    lv_obj_set_size(s_prompt_accent, 3, 18);
    lv_obj_set_pos(s_prompt_accent, 9, 7);
    lv_obj_set_style_bg_color(s_prompt_accent, lv_color_hex(COL_CYAN), 0);
    lv_obj_set_style_border_width(s_prompt_accent, 0, 0);
    lv_obj_set_style_radius(s_prompt_accent, 2, 0);

    s_prompt_lbl = lv_label_create(s_prompt_layer);
    lv_obj_set_size(s_prompt_lbl, 272, 24);
    lv_obj_set_pos(s_prompt_lbl, 18, 4);
    lv_label_set_long_mode(s_prompt_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_prompt_lbl, "Hold TALK on the left to ask anything");
    lv_obj_set_style_text_font(s_prompt_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_prompt_lbl, lv_color_hex(0x93C5FD), 0);

    s_wave_layer = lv_obj_create(s_prompt_card);
    lv_obj_set_size(s_wave_layer, 298, 32);
    lv_obj_set_pos(s_wave_layer, 0, 0);
    lv_obj_set_style_bg_opa(s_wave_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_wave_layer, 0, 0);
    lv_obj_set_style_pad_all(s_wave_layer, 0, 0);
    lv_obj_clear_flag(s_wave_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_wave_layer, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *rec_lbl = lv_label_create(s_wave_layer);
    lv_label_set_text(rec_lbl, LV_SYMBOL_BULLET " REC");
    lv_obj_set_style_text_font(rec_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(rec_lbl, lv_color_hex(COL_CORAL), 0);
    lv_obj_set_pos(rec_lbl, 10, 7);

    s_wave_time_lbl = lv_label_create(s_wave_layer);
    lv_label_set_text(s_wave_time_lbl, "0.0s");
    lv_obj_set_style_text_font(s_wave_time_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_wave_time_lbl, lv_color_hex(COL_CYAN), 0);
    lv_obj_set_pos(s_wave_time_lbl, 58, 7);

    for (int i = 0; i < WAVE_BAR_COUNT; i++) {
        lv_obj_t *bar = lv_obj_create(s_wave_layer);
        lv_obj_set_size(bar, 8, 6);
        lv_obj_align(bar, LV_ALIGN_LEFT_MID, 100 + i * 14, -1);
        lv_obj_set_style_bg_color(bar, lv_color_hex(COL_CYAN), 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 3, 0);
        s_wave_bars[i] = bar;
    }

    s_wave_prog = lv_bar_create(s_wave_layer);
    lv_obj_set_size(s_wave_prog, 284, 2);
    lv_obj_align(s_wave_prog, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_bar_set_range(s_wave_prog, 0, 100);
    lv_bar_set_value(s_wave_prog, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_wave_prog, lv_color_hex(0x1C2536), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_wave_prog, lv_color_hex(COL_CYAN), LV_PART_INDICATOR);

    /* ── 3. Main Stage Card (y=65..204, w=300, h=139, inner=280x121) ─────── */
    s_stage_card = lv_obj_create(scr);
    lv_obj_set_size(s_stage_card, 300, 139);
    lv_obj_set_pos(s_stage_card, 10, 65);
    lv_obj_set_style_bg_color(s_stage_card, lv_color_hex(COL_BG_CARD), 0);
    lv_obj_set_style_border_color(s_stage_card, lv_color_hex(COL_BORDER_DIM), 0);
    lv_obj_set_style_border_width(s_stage_card, 1, 0);
    lv_obj_set_style_radius(s_stage_card, 12, 0);
    lv_obj_set_style_pad_all(s_stage_card, 9, 0);
    lv_obj_clear_flag(s_stage_card, LV_OBJ_FLAG_SCROLLABLE);

    s_stage_icon = lv_label_create(s_stage_card);
    lv_label_set_text(s_stage_icon, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_stage_icon, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_stage_icon, lv_color_hex(COL_AMBER), 0);
    lv_obj_set_pos(s_stage_icon, 0, 0);

    s_stage_lbl = lv_label_create(s_stage_card);
    lv_label_set_text(s_stage_lbl, "Connecting");
    lv_obj_set_style_text_font(s_stage_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_stage_lbl, lv_color_hex(COL_AMBER), 0);
    lv_obj_set_pos(s_stage_lbl, 20, -1);

    s_badge_pill = lv_obj_create(s_stage_card);
    lv_obj_set_size(s_badge_pill, 62, 18);
    lv_obj_align(s_badge_pill, LV_ALIGN_TOP_RIGHT, 0, -1);
    lv_obj_set_style_bg_color(s_badge_pill, lv_color_hex(0x13263A), 0);
    lv_obj_set_style_border_color(s_badge_pill, lv_color_hex(COL_CYAN_DEEP), 0);
    lv_obj_set_style_border_width(s_badge_pill, 1, 0);
    lv_obj_set_style_radius(s_badge_pill, 9, 0);
    lv_obj_set_style_pad_all(s_badge_pill, 0, 0);
    lv_obj_clear_flag(s_badge_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);

    s_badge_lbl = lv_label_create(s_badge_pill);
    lv_label_set_text(s_badge_lbl, "1/1");
    lv_obj_set_style_text_font(s_badge_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_badge_lbl, lv_color_hex(COL_CYAN), 0);
    lv_obj_center(s_badge_lbl);

    /* Side-by-side landscape orbital loader */
    s_loader_layer = lv_obj_create(s_stage_card);
    lv_obj_set_size(s_loader_layer, 280, 92);
    lv_obj_set_pos(s_loader_layer, 0, 22);
    lv_obj_set_style_bg_opa(s_loader_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_loader_layer, 0, 0);
    lv_obj_set_style_pad_all(s_loader_layer, 0, 0);
    lv_obj_clear_flag(s_loader_layer, LV_OBJ_FLAG_SCROLLABLE);

    s_arc_outer = lv_arc_create(s_loader_layer);
    lv_obj_set_size(s_arc_outer, 66, 66);
    lv_obj_align(s_arc_outer, LV_ALIGN_LEFT_MID, 14, 0);
    lv_arc_set_bg_angles(s_arc_outer, 0, 360);
    lv_arc_set_angles(s_arc_outer, 0, 250);
    lv_obj_remove_style(s_arc_outer, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc_outer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_arc_outer, lv_color_hex(0x1B2230), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc_outer, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc_outer, lv_color_hex(COL_EMBER), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_arc_outer, 4, LV_PART_INDICATOR);

    s_arc_inner = lv_arc_create(s_loader_layer);
    lv_obj_set_size(s_arc_inner, 44, 44);
    lv_obj_align(s_arc_inner, LV_ALIGN_LEFT_MID, 25, 0);
    lv_arc_set_bg_angles(s_arc_inner, 0, 360);
    lv_arc_set_angles(s_arc_inner, 0, 190);
    lv_obj_remove_style(s_arc_inner, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc_inner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_arc_inner, lv_color_hex(0x161B26), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc_inner, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc_inner, lv_color_hex(COL_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_arc_inner, 3, LV_PART_INDICATOR);

    s_loader_glyph = lv_label_create(s_loader_layer);
    lv_label_set_text(s_loader_glyph, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_loader_glyph, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_loader_glyph, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_align(s_loader_glyph, LV_ALIGN_LEFT_MID, 38, 0);

    s_loader_title = lv_label_create(s_loader_layer);
    lv_label_set_text(s_loader_title, "Connecting");
    lv_obj_set_style_text_font(s_loader_title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_loader_title, lv_color_hex(COL_TEXT_PRIMARY), 0);
    lv_obj_set_pos(s_loader_title, 96, 22);

    s_loader_sub = lv_label_create(s_loader_layer);
    lv_obj_set_width(s_loader_sub, 180);
    lv_label_set_long_mode(s_loader_sub, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_loader_sub, "Joining Wi-Fi & backend...");
    lv_obj_set_style_text_font(s_loader_sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_loader_sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(s_loader_sub, 96, 46);

    /* Scrollable reply / HITL viewport (full clean height 96 px; shrinks cleanly for HITL) */
    s_reply_box = lv_obj_create(s_stage_card);
    lv_obj_set_size(s_reply_box, 280, 96);
    lv_obj_set_pos(s_reply_box, 0, 22);
    lv_obj_set_style_bg_opa(s_reply_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_reply_box, 0, 0);
    lv_obj_set_style_pad_all(s_reply_box, 0, 0);
    lv_obj_set_scrollbar_mode(s_reply_box, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(s_reply_box, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(s_reply_box, lv_color_hex(COL_CYAN), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_reply_box, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_add_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);

    s_detail_lbl = lv_label_create(s_reply_box);
    lv_obj_set_width(s_detail_lbl, 272);
    lv_label_set_long_mode(s_detail_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_recolor(s_detail_lbl, true);
    lv_label_set_text(s_detail_lbl, "");
    lv_obj_set_style_text_font(s_detail_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_detail_lbl, lv_color_hex(COL_TEXT_BODY), 0);
    lv_obj_set_style_text_line_space(s_detail_lbl, 4, 0);

    s_hint_lbl = lv_label_create(s_stage_card);
    lv_label_set_text(s_hint_lbl, "");
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(COL_AMBER), 0);
    lv_obj_set_pos(s_hint_lbl, 0, 99);
    lv_obj_add_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);

    s_hitl_bar = lv_bar_create(s_stage_card);
    lv_obj_set_size(s_hitl_bar, 280, 3);
    lv_obj_set_pos(s_hitl_bar, 0, 116);
    lv_bar_set_range(s_hitl_bar, 0, 100);
    lv_bar_set_value(s_hitl_bar, 100, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_hitl_bar, lv_color_hex(0x251F14), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_hitl_bar, lv_color_hex(COL_AMBER), LV_PART_INDICATOR);
    lv_obj_add_flag(s_hitl_bar, LV_OBJ_FLAG_HIDDEN);

    /* ── 4. Wide Bottom Contextual Keycap Dock (y=208..236, w=300) ───────── */
    lv_obj_t *dock = lv_obj_create(scr);
    lv_obj_set_size(dock, 300, 28);
    lv_obj_set_pos(dock, 10, 208);
    lv_obj_set_style_bg_opa(dock, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(dock, 0, 0);
    lv_obj_set_style_pad_all(dock, 0, 0);
    lv_obj_clear_flag(dock, LV_OBJ_FLAG_SCROLLABLE);

    static const struct {
        vortex_button_id_t id;
        int                x;
    } dock_defs[3] = {
        { VORTEX_BTN_TALK,   0   },
        { VORTEX_BTN_ACTION, 103 },
        { VORTEX_BTN_CANCEL, 206 },
    };

    for (int i = 0; i < 3; i++) {
        vortex_button_id_t id = dock_defs[i].id;
        lv_obj_t *btn = lv_obj_create(dock);
        lv_obj_set_size(btn, 94, 26);
        lv_obj_set_pos(btn, dock_defs[i].x, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x151B26), 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(0x273244), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 8, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, "");
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xCBD5E1), 0);
        lv_obj_center(lbl);

        s_dock_btn[id] = btn;
        s_dock_lbl[id] = lbl;
    }

    update_dock_keys();
    create_boot_splash(scr);
    s_anim_timer = lv_timer_create(ui_anim_timer_cb, ANIM_PERIOD_MS, NULL);

    lvgl_port_unlock();
}

/* ── Public UI controls ──────────────────────────────────────────────────── */

void vortex_ui_set_net_state(bool online, const char *badge_text)
{
    if (!s_net_pill || !s_net_lbl || !lvgl_port_lock(50)) return;
    uint32_t col = online ? COL_EMERALD : COL_CORAL;
    lv_obj_set_style_border_color(s_net_pill, lv_color_hex(col), 0);
    lv_obj_set_style_text_color(s_net_lbl, lv_color_hex(col), 0);
    lv_label_set_text_fmt(s_net_lbl, LV_SYMBOL_WIFI " %s",
                          badge_text ? badge_text : (online ? "ON" : "OFF"));
    lvgl_port_unlock();
}

void vortex_ui_set_prompt(const char *prompt_text)
{
    if (!s_prompt_lbl || !prompt_text || !lvgl_port_lock(50)) return;
    if (s_san_buf) {
        sanitize_utf8_for_font(prompt_text, s_san_buf, SAN_BUF_CAP);
        lv_label_set_text(s_prompt_lbl, s_san_buf);
    } else {
        lv_label_set_text(s_prompt_lbl, prompt_text);
    }
    lvgl_port_unlock();
}

void vortex_ui_set_stage(vortex_ui_stage_t stage,
                         const char *title,
                         const char *body,
                         const char *badge,
                         const char *hint,
                         bool scroll_bottom)
{
    if (!s_stage_card || !lvgl_port_lock(50)) return;

    s_stage = stage;
    uint32_t accent = stage_accent_color(stage);

    if (s_status_dot) {
        lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(accent), 0);
    }
    lv_obj_set_style_border_color(s_stage_card,
        lv_color_hex((stage == VORTEX_UI_STAGE_HITL ||
                      stage == VORTEX_UI_STAGE_LISTENING ||
                      stage == VORTEX_UI_STAGE_ERROR) ? accent : COL_BORDER_DIM), 0);

    if (s_stage_icon) {
        lv_label_set_text(s_stage_icon, stage_icon_glyph(stage));
        lv_obj_set_style_text_color(s_stage_icon, lv_color_hex(accent), 0);
    }
    if (s_stage_lbl && title) {
        lv_label_set_text(s_stage_lbl, title);
        lv_obj_set_style_text_color(s_stage_lbl, lv_color_hex(accent), 0);
    }

    /* Toggle Top Prompt vs Live Audio Waveform */
    bool listening = (stage == VORTEX_UI_STAGE_LISTENING);
    if (s_prompt_card) {
        lv_obj_set_style_border_color(s_prompt_card,
            lv_color_hex(listening ? COL_CYAN : COL_BORDER_DIM), 0);
    }
    if (listening) {
        lv_obj_add_flag(s_prompt_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_wave_layer, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_wave_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_prompt_layer, LV_OBJ_FLAG_HIDDEN);
        if (s_prompt_accent) {
            lv_obj_set_style_bg_color(s_prompt_accent, lv_color_hex(accent), 0);
        }
    }

    /* Toggle Orbital Loader vs Scrollable Text */
    bool show_loader = (stage == VORTEX_UI_STAGE_TRANSCRIBING ||
                        stage == VORTEX_UI_STAGE_THINKING ||
                        stage == VORTEX_UI_STAGE_EXECUTING);
    bool is_hitl     = (stage == VORTEX_UI_STAGE_HITL);

    if (show_loader) {
        lv_obj_add_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_loader_layer, LV_OBJ_FLAG_HIDDEN);
        s_overflows = false;
        lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);

        if (s_loader_glyph) {
            lv_label_set_text(s_loader_glyph, stage_icon_glyph(stage));
            lv_obj_set_style_text_color(s_loader_glyph, lv_color_hex(accent), 0);
        }
        if (s_arc_outer) {
            lv_obj_set_style_arc_color(s_arc_outer, lv_color_hex(accent), LV_PART_INDICATOR);
        }
        if (s_loader_title && title) {
            lv_label_set_text(s_loader_title, title);
        }
        if (s_loader_sub && body) {
            lv_label_set_text(s_loader_sub, body);
        }
    } else {
        lv_obj_add_flag(s_loader_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(s_reply_box, is_hitl ? 74 : 96);

        if (body && s_detail_lbl) {
            const char *formatted = format_markdown_for_lvgl(body);
            lv_label_set_text(s_detail_lbl, formatted);
            lv_obj_update_layout(s_reply_box);
            if (scroll_bottom) {
                lv_obj_scroll_to_y(s_reply_box, LV_COORD_MAX, LV_ANIM_OFF);
                s_scroll_target = lv_obj_get_scroll_y(s_reply_box);
                s_overflows = false;
                lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
            } else {
                s_scroll_target = 0;
                lv_obj_scroll_to_y(s_reply_box, 0, LV_ANIM_OFF);
                update_page_badge(0);
            }
        }
    }

    if (badge && badge[0] && s_badge_pill && s_badge_lbl) {
        lv_label_set_text(s_badge_lbl, badge);
        lv_obj_set_style_bg_color(s_badge_pill, lv_color_hex(0x2B2110), 0);
        lv_obj_set_style_border_color(s_badge_pill, lv_color_hex(accent), 0);
        lv_obj_set_style_text_color(s_badge_lbl, lv_color_hex(accent), 0);
        lv_obj_clear_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* Only show hint & countdown bar during HITL (no text overlap in normal view) */
    if (s_hint_lbl) {
        if (is_hitl && hint && hint[0]) {
            lv_label_set_text(s_hint_lbl, hint);
            lv_obj_clear_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_hint_lbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_hitl_bar) {
        if (is_hitl) {
            lv_bar_set_value(s_hitl_bar, 100, LV_ANIM_OFF);
            lv_obj_clear_flag(s_hitl_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_hitl_bar, LV_OBJ_FLAG_HIDDEN);
        }
    }

    update_dock_keys();
    lvgl_port_unlock();
}

void vortex_ui_set_hitl_countdown(uint32_t total_ms, uint32_t remaining_ms)
{
    if (!s_hitl_bar || total_ms == 0 || !lvgl_port_lock(50)) return;
    if (s_stage == VORTEX_UI_STAGE_HITL) {
        int32_t pct = (int32_t)((remaining_ms * 100u) / total_ms);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        lv_bar_set_value(s_hitl_bar, pct, LV_ANIM_ON);
    }
    lvgl_port_unlock();
}

bool vortex_ui_scroll_next(void)
{
    if (!s_reply_box || !lvgl_port_lock(50)) return false;

    lv_obj_update_layout(s_reply_box);
    lv_coord_t cur_y  = lv_obj_get_scroll_y(s_reply_box);
    lv_coord_t bottom = lv_obj_get_scroll_bottom(s_reply_box);
    lv_coord_t max_y  = cur_y + bottom;
    lv_coord_t box_h  = lv_obj_get_height(s_reply_box);

    if (max_y <= 2) {
        lvgl_port_unlock();
        return false;
    }

    if (s_scroll_target >= max_y - 2) {
        s_scroll_target = 0;
    } else {
        lv_coord_t step = (box_h > 20) ? (box_h - 18) : box_h;
        s_scroll_target += step;
        if (s_scroll_target > max_y) {
            s_scroll_target = max_y;
        }
    }

    lv_obj_scroll_to_y(s_reply_box, s_scroll_target, LV_ANIM_ON);
    update_page_badge(s_scroll_target);
    update_dock_keys();

    lvgl_port_unlock();
    return true;
}

void vortex_ui_set_button_pressed(vortex_button_id_t id, bool pressed)
{
    if (id >= VORTEX_BTN_COUNT || !lvgl_port_lock(50)) return;
    s_btn_pressed[id] = pressed;
    update_dock_keys();
    lvgl_port_unlock();
}
