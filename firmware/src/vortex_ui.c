/*
 * =============================================================================
 * Agent Vortex Handheld (Vortex One) — Polished LVGL 8.3 Landscape UI (320x240)
 *
 * Aesthetics: "Vortex Ring" — monochrome, hairlines, Geist type.
 *   Amber = the mic is live or the user must decide. Red = fault.
 *   - 320x240 landscape (rotated 90 deg CCW from 180 deg portrait)
 *   - VORTEX GENESIS 4 s cinematic boot animation via vortex_core component
 *   - Vortex Ring status screens; while listening, blade length follows the
 *     INMP441 level and the lit arc shows recording time used
 *   - Rich Markdown renderer (headings, bright highlights, inline code, bullets)
 *     + UTF-8 emoji/unsupported-glyph sanitizer (zero tofu boxes)
 *   - Scrollable reading area + contextual 3-button key row
 * =============================================================================
 */

#include "vortex_ui.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "vortex_audio.h"
#include "vortex_core.h"
#include "vortex_ring.h"
#include "vortex_text.h"

/* ── Geometry (320x240 landscape) ────────────────────────────────────────── */
#define UI_W              320
#define UI_H              240
#define ANIM_PERIOD_MS    40
#define SAN_BUF_CAP       4096
#define FMT_BUF_CAP       6144

/* ── Palette (channels are multiples of 8 so greys stay neutral in RGB565) ─ */
#define COL_BG            0x000000
#define COL_LINE          0x303030
#define COL_DIM           0x888888
#define COL_BODY          0xB8B8B8
#define COL_HI            0xF0F0F0
#define COL_AMBER         0xE89838
#define COL_RED           0xE04848

/* ── Type (Geist / Geist Mono, SIL OFL — see fonts/OFL.txt) ──────────────── */
LV_FONT_DECLARE(vx_font_mono_12)
LV_FONT_DECLARE(vx_font_label_13)
LV_FONT_DECLARE(vx_font_text_15)
LV_FONT_DECLARE(vx_font_strong_15)
LV_FONT_DECLARE(vx_font_timer_20)
LV_FONT_DECLARE(vx_font_title_22)

#define TEXT_LINE_H       20
#define READ_H            (7 * TEXT_LINE_H)
#define READ_H_HITL       (6 * TEXT_LINE_H)

/* Status screens: ring on the left, title and text on the right */
#define MAIN_H            162
#define RING_SIZE         VORTEX_HOME_RING_SIZE
#define STATUS_X          132
#define STATUS_W          172

/* A full redraw holds the LVGL lock for ~75 ms; a shorter wait would drop updates */
#define UI_LOCK_MS        500

/* Plans longer than the screen scroll by themselves, one line at a time */
#define PLAN_HOLD_MS      4000
#define PLAN_LINE_MS      1800

/* main.c builds the plan in a 512-byte buffer and stops adding steps at 480 */
#define PLAN_MAY_BE_CUT   480

/* Approval countdown ruler: one mark per second of the 60 s limit */
#define RULER_MARKS       60

/* ── Widget handles ──────────────────────────────────────────────────────── */
static lv_obj_t *s_status_dot    = NULL;
static lv_obj_t *s_net_icon      = NULL;
static lv_obj_t *s_net_lbl       = NULL;

static lv_obj_t *s_prompt_layer  = NULL;
static lv_obj_t *s_prompt_accent = NULL;
static lv_obj_t *s_prompt_lbl    = NULL;

static lv_obj_t *s_stage_card    = NULL;
static lv_obj_t *s_stage_icon    = NULL;
static lv_obj_t *s_stage_lbl     = NULL;
static lv_obj_t *s_badge_pill    = NULL;
static lv_obj_t *s_badge_lbl     = NULL;

static lv_obj_t *s_status_layer  = NULL;
static lv_obj_t *s_ring          = NULL;
static lv_obj_t *s_ring_time     = NULL;
static lv_obj_t *s_status_title  = NULL;
static lv_obj_t *s_status_body   = NULL;

static lv_obj_t *s_reply_box     = NULL;
static lv_obj_t *s_detail_txt    = NULL;
static lv_obj_t *s_hitl_ruler    = NULL;
static uint8_t   s_hitl_left     = RULER_MARKS;

static lv_obj_t *s_dock_btn[VORTEX_BTN_COUNT] = { NULL };
static lv_obj_t *s_dock_lbl[VORTEX_BTN_COUNT] = { NULL };
static bool      s_btn_pressed[VORTEX_BTN_COUNT] = { false };

static lv_timer_t *s_anim_timer  = NULL;

/* Scratch formatting buffers in PSRAM */
static char *s_san_buf = NULL;
static char *s_fmt_buf = NULL;

/* Animation & layout state */
static vortex_ui_stage_t s_stage          = VORTEX_UI_STAGE_OFFLINE;
static bool              s_overflows      = false;
static lv_coord_t        s_scroll_target  = 0;
static int16_t           s_anim_tick      = 0;
static uint32_t          s_plan_next_ms   = 0;
static uint16_t          s_voice_level    = 0;

static void update_dock_keys(void);
static void update_page_badge(lv_coord_t target_y);

/* ── UTF-8 Sanitizer & Markdown -> vortex_text Formatter ───────────────────── */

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

/* Strip emojis/unsupported glyphs so the text font never draws tofu rectangles */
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

        /* Printable ASCII and newline */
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
        if (cp == 0x2022u || cp == 0x20B9u) {   /* bullet, rupee */
            dst[out++] = (char)(0xE0u | (cp >> 12));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
            continue;
        }
        if (cp >= 0x00A1u && cp <= 0x00FFu && cp != 0x00ADu) {   /* Latin-1: accents, degree... */
            dst[out++] = (char)(0xC0u | (cp >> 6));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
            continue;
        }
        /* All other multi-byte glyphs / emojis (4-byte U+1Fxxx, dingbats, etc.) dropped cleanly */
    }

    while (out > 0 && (dst[out - 1] == ' ' || dst[out - 1] == '\n')) {
        out--;
    }
    dst[out] = '\0';
}

static size_t fmt_append_char(char *dst, size_t pos, size_t cap, char c)
{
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

/* Format inline Markdown (**bold**, `code`, [label](url), *em*) as strong runs; base = style to return to */
static size_t emit_inline_md(const char *line,
                             size_t len,
                             char *dst,
                             size_t pos,
                             size_t cap,
                             char base)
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
                pos = fmt_append_char(dst, pos, cap, VT_STRONG);
                for (size_t k = i + 2; k < end; k++) {
                    pos = fmt_append_char(dst, pos, cap, line[k]);
                }
                pos = fmt_append_char(dst, pos, cap, base);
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
                pos = fmt_append_char(dst, pos, cap, VT_STRONG);
                for (size_t k = i + 1; k < end; k++) {
                    pos = fmt_append_char(dst, pos, cap, line[k]);
                }
                pos = fmt_append_char(dst, pos, cap, base);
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
                    pos = fmt_append_char(dst, pos, cap, VT_STRONG);
                    for (size_t k = i + 1; k < rb; k++) {
                        pos = fmt_append_char(dst, pos, cap, line[k]);
                    }
                    pos = fmt_append_char(dst, pos, cap, base);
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
                    pos = fmt_append_char(dst, pos, cap, line[k]);
                }
                i = end + 1;
                continue;
            }
        }

        pos = fmt_append_char(dst, pos, cap, line[i]);
        i++;
    }
    return pos;
}

/* Length of a leading "1. " / "12) " list number, or 0 */
static size_t list_number_len(const char *s, size_t len)
{
    size_t d = 0;
    while (d < len && d < 3 && s[d] >= '0' && s[d] <= '9') d++;
    if (d == 0 || d + 1 >= len || (s[d] != '.' && s[d] != ')') || s[d + 1] != ' ') return 0;
    return d + 2;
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

static const char *format_markdown(const char *src)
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
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '\n');
                blank_run = 1;
            }
            p = eol ? (eol + 1) : (p + strlen(p));
            continue;
        }
        blank_run = 0;

        size_t num = list_number_len(t, tlen);
        size_t h   = 0;
        while (h < tlen && h < 6 && t[h] == '#') h++;

        if (in_code_block) {
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_STRONG);
            for (size_t k = 0; k < len; k++) {
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, p[k]);
            }
        } else if (h > 0 && h < tlen && t[h] == ' ') {
            /* Headings (# / ## / ###) -> strong section title */
            while (h < tlen && t[h] == ' ') h++;
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_STRONG);
            pos = emit_inline_md(t + h, tlen - h, s_fmt_buf, pos, FMT_BUF_CAP, VT_STRONG);
        } else if (tlen >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
            /* Bullets: wrapped lines align with the text, not the dot */
            if (indent >= 2) pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "  ");
            pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, LV_SYMBOL_BULLET " ");
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_HANG);
            pos = emit_inline_md(t + 2, tlen - 2, s_fmt_buf, pos, FMT_BUF_CAP, VT_BODY);
        } else if (num > 0) {
            if (indent >= 2) pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "  ");
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_DIM);
            for (size_t k = 0; k < num; k++) {
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, t[k]);
            }
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_HANG);
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_BODY);
            pos = emit_inline_md(t + num, tlen - num, s_fmt_buf, pos, FMT_BUF_CAP, VT_BODY);
        } else if (s_stage == VORTEX_UI_STAGE_HITL && tlen > 6 && strncmp(t, "Tool: ", 6) == 0) {
            /* Tool names are identifiers: shown bright and never parsed as Markdown */
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_DIM);
            pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "Tool: ");
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_HANG);
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_STRONG);
            for (size_t k = 6; k < tlen; k++) {
                pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, t[k]);
            }
        } else if (tlen >= 2 && t[0] == '>' && t[1] == ' ') {
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_DIM);
            pos = emit_inline_md(t + 2, tlen - 2, s_fmt_buf, pos, FMT_BUF_CAP, VT_DIM);
        } else {
            pos = emit_inline_md(t, tlen, s_fmt_buf, pos, FMT_BUF_CAP, VT_BODY);
        }
        pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, VT_BODY);

        if (eol) {
            pos = fmt_append_char(s_fmt_buf, pos, FMT_BUF_CAP, '\n');
            p = eol + 1;
        } else {
            break;
        }
    }

    if (s_stage == VORTEX_UI_STAGE_HITL && strlen(src) >= PLAN_MAY_BE_CUT) {
        pos = fmt_append_str(s_fmt_buf, pos, FMT_BUF_CAP, "\n\x03(The plan may be longer than shown here)");
    }

    while (pos > 0 && (s_fmt_buf[pos - 1] == '\n' || s_fmt_buf[pos - 1] == VT_BODY)) pos--;
    s_fmt_buf[pos] = '\0';
    return s_fmt_buf;
}

/* ── Stage & Animation Helpers ───────────────────────────────────────────── */

static uint32_t stage_accent_color(vortex_ui_stage_t st)
{
    switch (st) {
    case VORTEX_UI_STAGE_LISTENING:
    case VORTEX_UI_STAGE_HITL:         return COL_AMBER;
    case VORTEX_UI_STAGE_ERROR:
    case VORTEX_UI_STAGE_OFFLINE:      return COL_RED;
    default:                           return COL_HI;
    }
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

static vortex_core_state_t map_stage_to_core_state(vortex_ui_stage_t st)
{
    switch (st) {
    case VORTEX_UI_STAGE_LISTENING:    return VORTEX_CORE_STATE_LISTENING;
    case VORTEX_UI_STAGE_TRANSCRIBING:
    case VORTEX_UI_STAGE_THINKING:     return VORTEX_CORE_STATE_PLANNING;
    case VORTEX_UI_STAGE_EXECUTING:    return VORTEX_CORE_STATE_EXECUTING;
    case VORTEX_UI_STAGE_HITL:         return VORTEX_CORE_STATE_APPROVAL;
    case VORTEX_UI_STAGE_STREAMING:
    case VORTEX_UI_STAGE_REPLY:        return VORTEX_CORE_STATE_RESPONDING;
    case VORTEX_UI_STAGE_ERROR:
    case VORTEX_UI_STAGE_OFFLINE:      return VORTEX_CORE_STATE_ERROR;
    case VORTEX_UI_STAGE_READY:
    default:                           return VORTEX_CORE_STATE_IDLE;
    }
}

static void set_ring_time(uint32_t ms)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%" PRIu32 ".%" PRIu32 "s", ms / 1000u, (ms % 1000u) / 100u);
    if (strcmp(lv_label_get_text(s_ring_time), buf) != 0) lv_label_set_text(s_ring_time, buf);
}

static void ui_anim_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_anim_tick++;

    /* Keep home screen idle animations quiet until Genesis boot finishes */
    if (vortex_core_is_boot_active()) {
        return;
    }

    /* 2. Breathing top-left status dot */
    if (s_status_dot) {
        int phase = s_anim_tick % 40;
        int dist  = (phase < 20) ? phase : (40 - phase);
        lv_opa_t opa = (lv_opa_t)(120 + (dist * 135) / 20);
        lv_obj_set_style_bg_opa(s_status_dot, opa, 0);
    }

    /* 3. Live microphone level and recording time while holding TALK */
    if (s_stage == VORTEX_UI_STAGE_LISTENING && s_ring) {
        uint32_t elapsed_ms = 0;
        uint16_t lvl = vortex_audio_get_live_level(&elapsed_ms);
        vortex_core_set_audio_level(lvl);

        s_voice_level = (uint16_t)((s_voice_level + LV_MIN(lvl, 1000)) / 2);
        uint32_t fill = LV_MIN(elapsed_ms * 1000u / VORTEX_AUDIO_MAX_RECORD_MS, 1000u);
        vortex_ring_set_voice(s_ring, s_voice_level, (uint16_t)fill);
        set_ring_time(elapsed_ms);
    }

    /* 4. Long plan: the ACT button means Approve here, so it scrolls by itself */
    if (s_stage == VORTEX_UI_STAGE_HITL && s_reply_box &&
        (int32_t)(lv_tick_get() - s_plan_next_ms) >= 0) {
        lv_coord_t max_y = lv_obj_get_scroll_y(s_reply_box) + lv_obj_get_scroll_bottom(s_reply_box);
        if (max_y > 2) {
            bool at_end = (s_scroll_target >= max_y - 2);
            s_scroll_target = at_end ? 0 : LV_MIN(s_scroll_target + TEXT_LINE_H, max_y);
            lv_obj_scroll_to_y(s_reply_box, s_scroll_target, LV_ANIM_ON);
            bool hold = at_end || s_scroll_target >= max_y - 2;
            s_plan_next_ms = lv_tick_get() + (hold ? PLAN_HOLD_MS : PLAN_LINE_MS);
        }
    }

    /* 5. Vortex Ring */
    if (s_ring && !lv_obj_has_flag(s_status_layer, LV_OBJ_FLAG_HIDDEN)) {
        vortex_ring_tick(s_ring, lv_tick_get());
    }
}

/* ── Key row styling ─────────────────────────────────────────────────────── */

typedef enum {
    KEY_OFF = 0,    /* Button does nothing here: blank */
    KEY_QUIET,      /* Available, secondary            */
    KEY_MAIN,       /* Available, the expected action  */
    KEY_FILLED,     /* Commits something: solid amber  */
} key_kind_t;

static void apply_key(vortex_button_id_t id, const char *text, key_kind_t kind)
{
    if (!s_dock_btn[id] || !s_dock_lbl[id]) return;

    uint32_t bg = COL_BG;
    uint32_t fg = (kind == KEY_QUIET) ? COL_BODY : COL_HI;
    if (kind == KEY_FILLED) {
        bg = COL_AMBER;
        fg = COL_BG;
    }
    if (s_btn_pressed[id] && kind != KEY_OFF) {
        bg = (kind == KEY_FILLED) ? COL_HI : (id == VORTEX_BTN_TALK) ? COL_AMBER : COL_HI;
        fg = COL_BG;
    }
    lv_obj_set_style_bg_color(s_dock_btn[id], lv_color_hex(bg), 0);
    lv_obj_set_style_text_color(s_dock_lbl[id], lv_color_hex(fg), 0);
    lv_label_set_text(s_dock_lbl[id], (kind == KEY_OFF) ? "" : text);
}

static void update_dock_keys(void)
{
    switch (s_stage) {
    case VORTEX_UI_STAGE_LISTENING:
        apply_key(VORTEX_BTN_TALK,   "Live",                    KEY_MAIN);
        apply_key(VORTEX_BTN_ACTION, "",                        KEY_OFF);
        apply_key(VORTEX_BTN_CANCEL, "\u00D7 Abort",            KEY_QUIET);
        break;

    case VORTEX_UI_STAGE_TRANSCRIBING:
    case VORTEX_UI_STAGE_THINKING:
    case VORTEX_UI_STAGE_STREAMING:
    case VORTEX_UI_STAGE_EXECUTING:
        apply_key(VORTEX_BTN_TALK,   "",                        KEY_OFF);
        apply_key(VORTEX_BTN_ACTION, "",                        KEY_OFF);
        apply_key(VORTEX_BTN_CANCEL, "\u00D7 Stop",             KEY_MAIN);
        break;

    case VORTEX_UI_STAGE_HITL:
        apply_key(VORTEX_BTN_TALK,   "Ask",                     KEY_QUIET);
        apply_key(VORTEX_BTN_ACTION, "Approve",                 KEY_FILLED);
        apply_key(VORTEX_BTN_CANCEL, "\u00D7 Deny",             KEY_MAIN);
        break;

    case VORTEX_UI_STAGE_OFFLINE:
        apply_key(VORTEX_BTN_TALK,   "",                        KEY_OFF);
        apply_key(VORTEX_BTN_ACTION, "\u2193 Scroll",           s_overflows ? KEY_QUIET : KEY_OFF);
        apply_key(VORTEX_BTN_CANCEL, "Retry",                   KEY_MAIN);
        break;

    case VORTEX_UI_STAGE_READY:
    case VORTEX_UI_STAGE_REPLY:
    case VORTEX_UI_STAGE_ERROR:
    default: {
        bool at_end = (s_overflows && s_reply_box &&
                       s_scroll_target >= lv_obj_get_scroll_y(s_reply_box) + lv_obj_get_scroll_bottom(s_reply_box) - 2);
        apply_key(VORTEX_BTN_TALK,   "Talk",                    KEY_MAIN);
        apply_key(VORTEX_BTN_ACTION, at_end ? "\u2191 Top" : "\u2193 Scroll",
                  s_overflows ? KEY_QUIET : KEY_OFF);
        apply_key(VORTEX_BTN_CANCEL, "+ New Chat",              KEY_QUIET);
        break;
    }
    }
}

/* Page count is quiet text; a risk level is a solid amber tag */
static void style_badge(bool tag)
{
    lv_obj_set_style_bg_opa(s_badge_pill, tag ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(s_badge_pill, tag ? 6 : 0, 0);
    lv_obj_set_style_text_color(s_badge_lbl, lv_color_hex(tag ? COL_BG : COL_DIM), 0);
}

static void update_page_badge(lv_coord_t target_y)
{
    if (!s_badge_pill || !s_badge_lbl || !s_reply_box) return;
    if (s_stage == VORTEX_UI_STAGE_HITL) return;

    lv_obj_update_layout(s_reply_box);
    lv_coord_t box_h = lv_obj_get_height(s_reply_box);
    lv_coord_t max_y = lv_obj_get_scroll_y(s_reply_box) + lv_obj_get_scroll_bottom(s_reply_box);
    lv_coord_t step  = (box_h > TEXT_LINE_H) ? (box_h - TEXT_LINE_H) : box_h;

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
    style_badge(false);
    lv_obj_clear_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
}

/* ── Construction ────────────────────────────────────────────────────────── */

/* Bare container: no theme padding, border, background or scrolling */
static lv_obj_t *make_box(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *make_rect(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t h, uint32_t col)
{
    lv_obj_t *o = make_box(parent, x, y, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t col, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_label_set_text(l, text);
    return l;
}

/* Seconds left to approve, as a ruler that empties from the right */
static void ruler_draw_cb(lv_event_t *e)
{
    const lv_area_t *box = &lv_event_get_target(e)->coords;
    lv_draw_ctx_t   *d   = lv_event_get_draw_ctx(e);
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    for (int i = 0; i < RULER_MARKS; i++) {
        lv_coord_t x = box->x1 + 3 + i * 5;
        lv_area_t  m = { x, (i % 15 == 0) ? box->y1 : box->y1 + 3, x + 1, box->y2 };
        rd.bg_color = lv_color_hex(i < s_hitl_left ? COL_AMBER : COL_LINE);
        lv_draw_rect(d, &rd, &m);
    }
}

static void set_ruler(uint8_t left)
{
    if (left == s_hitl_left) return;
    s_hitl_left = left;
    lv_obj_invalidate(s_hitl_ruler);
}

static bool is_ring_stage(vortex_ui_stage_t st)
{
    return st != VORTEX_UI_STAGE_STREAMING && st != VORTEX_UI_STAGE_REPLY && st != VORTEX_UI_STAGE_HITL;
}

static vortex_ring_mode_t ring_mode_for(vortex_ui_stage_t st)
{
    switch (st) {
    case VORTEX_UI_STAGE_READY:        return VORTEX_RING_IDLE;
    case VORTEX_UI_STAGE_LISTENING:    return VORTEX_RING_VOICE;
    case VORTEX_UI_STAGE_TRANSCRIBING: return VORTEX_RING_RIPPLE;
    case VORTEX_UI_STAGE_EXECUTING:    return VORTEX_RING_RUN;
    case VORTEX_UI_STAGE_ERROR:        return VORTEX_RING_ERROR;
    case VORTEX_UI_STAGE_OFFLINE:      return VORTEX_RING_OFFLINE;
    default:                           return VORTEX_RING_SWEEP;
    }
}

/*
 * Title and text beside the ring, centred as one group. Returns false when the
 * text does not fit (long backend errors); the caller then uses the reading view.
 */
static bool set_status_text(const char *title, const char *body)
{
    sanitize_utf8_for_font(body, s_san_buf, SAN_BUF_CAP);

    /* One-glyph ellipsis, so "..." can never be split across two lines */
    size_t n = strlen(s_san_buf);
    if (n > 3 && strcmp(s_san_buf + n - 3, "...") == 0) strcpy(s_san_buf + n - 3, "\u2026");

    const lv_coord_t space = TEXT_LINE_H - lv_font_get_line_height(&vx_font_text_15);
    lv_point_t ts, bs;
    lv_txt_get_size(&ts, title, &vx_font_title_22, 0, 0, STATUS_W, LV_TEXT_FLAG_NONE);
    lv_txt_get_size(&bs, s_san_buf, &vx_font_text_15, 0, space, STATUS_W, LV_TEXT_FLAG_NONE);
    lv_coord_t total = ts.y + 6 + bs.y;
    if (total > MAIN_H) return false;

    lv_label_set_text(s_status_title, title);
    lv_label_set_text(s_status_body, s_san_buf);
    lv_obj_set_y(s_status_title, (MAIN_H - total) / 2);
    lv_obj_set_y(s_status_body, (MAIN_H - total) / 2 + ts.y + 6);
    return true;
}

static void place_net_status(void)
{
    lv_obj_align(s_net_lbl, LV_ALIGN_TOP_RIGHT, -8, 3);
    lv_obj_update_layout(s_net_lbl);
    lv_obj_align_to(s_net_icon, s_net_lbl, LV_ALIGN_OUT_LEFT_MID, -6, 0);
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

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* ── 1. Top status bar (y=0..22) ─────────────────────────────────────── */
    s_status_dot = make_rect(scr, 8, 8, 6, 6, COL_HI);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);

    lv_obj_t *brand = make_label(scr, &vx_font_label_13, COL_HI, "Vortex One");
    lv_obj_set_pos(brand, 20, 3);

    s_net_icon = make_label(scr, &lv_font_montserrat_12, COL_DIM, LV_SYMBOL_WIFI);
    s_net_lbl  = make_label(scr, &vx_font_mono_12, COL_DIM, "SYNC");
    place_net_status();

    make_rect(scr, 0, 22, UI_W, 1, COL_LINE);

    /* ── 2. Prompt line (y=23..47) ───────────────────────────────────────── */
    s_prompt_layer = make_box(scr, 0, 23, UI_W, 24);

    s_prompt_accent = make_rect(s_prompt_layer, 8, 6, 2, 12, COL_HI);

    s_prompt_lbl = make_label(s_prompt_layer, &vx_font_label_13, COL_DIM,
                              "Hold TALK on the left to ask anything");
    lv_obj_set_size(s_prompt_lbl, 294, lv_font_get_line_height(&vx_font_label_13));
    lv_obj_set_pos(s_prompt_lbl, 18, 4);
    lv_label_set_long_mode(s_prompt_lbl, LV_LABEL_LONG_DOT);

    /* ── 3. Main area (y=48..210, header 20 + reading area 140) ──────────── */
    s_stage_card = make_box(scr, 8, 48, 304, MAIN_H);

    s_stage_icon = make_label(s_stage_card, &lv_font_montserrat_12, COL_HI, LV_SYMBOL_WIFI);
    lv_obj_set_pos(s_stage_icon, 0, 2);

    s_stage_lbl = make_label(s_stage_card, &vx_font_text_15, COL_HI, "Connecting");
    lv_obj_set_pos(s_stage_lbl, 20, 1);

    s_badge_pill = make_rect(s_stage_card, 0, 0, LV_SIZE_CONTENT, 17, COL_AMBER);
    lv_obj_align(s_badge_pill, LV_ALIGN_TOP_RIGHT, 0, 1);
    lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);

    s_badge_lbl = make_label(s_badge_pill, &vx_font_mono_12, COL_DIM, "1/1");
    lv_obj_align(s_badge_lbl, LV_ALIGN_LEFT_MID, 0, 0);

    /* Status screens: ring + title + text */
    s_status_layer = make_box(s_stage_card, 0, 0, 304, MAIN_H);

    s_ring = vortex_ring_create(s_status_layer, RING_SIZE);
    if (s_ring) {
        lv_obj_set_pos(s_ring, -2, (MAIN_H - RING_SIZE) / 2);
        s_ring_time = make_label(s_ring, &vx_font_timer_20, COL_HI, "0.0s");
        lv_obj_center(s_ring_time);
        lv_obj_add_flag(s_ring_time, LV_OBJ_FLAG_HIDDEN);
    }

    s_status_title = make_label(s_status_layer, &vx_font_title_22, COL_HI, "");
    lv_obj_set_width(s_status_title, STATUS_W);
    lv_label_set_long_mode(s_status_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_x(s_status_title, STATUS_X);

    s_status_body = make_label(s_status_layer, &vx_font_text_15, COL_BODY, "");
    lv_obj_set_width(s_status_body, STATUS_W);
    lv_label_set_long_mode(s_status_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_status_body,
        TEXT_LINE_H - lv_font_get_line_height(&vx_font_text_15), 0);
    lv_obj_set_x(s_status_body, STATUS_X);
    if (s_ring && s_san_buf) {
        set_status_text("Connecting", "Joining Wi-Fi & backend...");
        vortex_ring_set_mode(s_ring, VORTEX_RING_SWEEP);
        lv_obj_add_flag(s_stage_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_stage_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    /* Scrollable reply / HITL viewport: whole text lines only */
    s_reply_box = make_box(s_stage_card, 0, 22, 304, READ_H);
    lv_obj_add_flag(s_reply_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_reply_box, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(s_reply_box, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(s_reply_box, lv_color_hex(COL_DIM), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_reply_box, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_add_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);

    const vortex_text_style_t text_style = {
        .regular = &vx_font_text_15,
        .strong  = &vx_font_strong_15,
        .body    = lv_color_hex(COL_BODY),
        .bright  = lv_color_hex(COL_HI),
        .dim     = lv_color_hex(COL_DIM),
        .line_h  = TEXT_LINE_H,
    };
    s_detail_txt = vortex_text_create(s_reply_box, 298, FMT_BUF_CAP, &text_style);

    s_hitl_ruler = make_box(s_stage_card, 0, 147, 304, 9);
    lv_obj_add_event_cb(s_hitl_ruler, ruler_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_flag(s_hitl_ruler, LV_OBJ_FLAG_HIDDEN);

    /* ── 4. Key row (y=211..239), one cell above each physical button ────── */
    make_rect(scr, 0, 211, UI_W, 1, COL_LINE);

    static const vortex_button_id_t key_order[VORTEX_BTN_COUNT] = {
        VORTEX_BTN_TALK, VORTEX_BTN_ACTION, VORTEX_BTN_CANCEL,
    };
    for (int i = 0; i < VORTEX_BTN_COUNT; i++) {
        vortex_button_id_t id = key_order[i];
        s_dock_btn[id] = make_rect(scr, i * 107, 212, 106, 28, COL_BG);
        s_dock_lbl[id] = make_label(s_dock_btn[id], &vx_font_label_13, COL_HI, "");
        lv_obj_center(s_dock_lbl[id]);
        if (i > 0) {
            make_rect(scr, i * 107 - 1, 212, 1, 28, COL_LINE);
        }
    }

    update_dock_keys();

    vortex_core_boot_status_t init_st = {
        .display_ready    = true,
        .core_initialized = false,
        .net_state        = VORTEX_BOOT_NET_CONNECTING,
        .agent_state      = VORTEX_BOOT_AGENT_PENDING,
    };
    vortex_core_start_boot(scr, &init_st, NULL, NULL, false);
    s_anim_timer = lv_timer_create(ui_anim_timer_cb, ANIM_PERIOD_MS, NULL);

    lvgl_port_unlock();
}

/* ── Public UI controls ──────────────────────────────────────────────────── */

void vortex_ui_set_boot_status(const vortex_core_boot_status_t *status)
{
    vortex_core_set_boot_status(status);
}

void vortex_ui_set_net_state(bool online, const char *badge_text)
{
    if (!s_net_icon || !s_net_lbl || !lvgl_port_lock(UI_LOCK_MS)) return;
    const char *text = badge_text ? badge_text : (online ? "ON" : "OFF");
    /* SYNC / AUTH are normal start-up steps, so only OFF is shown as a fault */
    uint32_t col = online ? COL_HI : (strcmp(text, "OFF") == 0) ? COL_RED : COL_DIM;
    lv_obj_set_style_text_color(s_net_icon, lv_color_hex(col), 0);
    lv_obj_set_style_text_color(s_net_lbl, lv_color_hex(col), 0);
    lv_label_set_text(s_net_lbl, text);
    place_net_status();
    lvgl_port_unlock();
}

void vortex_ui_set_prompt(const char *prompt_text)
{
    if (!s_prompt_lbl || !prompt_text || !lvgl_port_lock(UI_LOCK_MS)) return;
    if (s_san_buf) {
        sanitize_utf8_for_font(prompt_text, s_san_buf, SAN_BUF_CAP);
        lv_label_set_text(s_prompt_lbl, s_san_buf);
    } else {
        lv_label_set_text(s_prompt_lbl, prompt_text);
    }
    lv_obj_set_style_text_color(s_prompt_lbl, lv_color_hex(COL_BODY), 0);
    lvgl_port_unlock();
}

void vortex_ui_set_stage(vortex_ui_stage_t stage,
                         const char *title,
                         const char *body,
                         const char *badge,
                         const char *hint,
                         bool scroll_bottom)
{
    if (!s_stage_card || !lvgl_port_lock(UI_LOCK_MS)) return;

    s_stage = stage;
    if (!vortex_core_is_boot_active()) {
        vortex_core_set_state(map_stage_to_core_state(stage));
    }
    uint32_t accent = stage_accent_color(stage);

    if (s_status_dot) {
        lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(accent), 0);
    }
    if (s_stage_icon) {
        lv_label_set_text(s_stage_icon, stage_icon_glyph(stage));
        lv_obj_set_style_text_color(s_stage_icon, lv_color_hex(accent), 0);
    }
    if (s_stage_lbl && title) {
        lv_label_set_text(s_stage_lbl, title);
        lv_obj_set_style_text_color(s_stage_lbl, lv_color_hex(accent), 0);
    }

    /* The last question is not shown while a new one is being recorded */
    bool listening = (stage == VORTEX_UI_STAGE_LISTENING);
    if (listening) {
        lv_obj_add_flag(s_prompt_layer, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(s_prompt_layer, LV_OBJ_FLAG_HIDDEN);
        if (s_prompt_accent) {
            lv_obj_set_style_bg_color(s_prompt_accent, lv_color_hex(accent), 0);
        }
    }

    /* Ring status screen, or header + reading area */
    bool is_hitl   = (stage == VORTEX_UI_STAGE_HITL);
    bool show_ring = is_ring_stage(stage) && s_ring && s_san_buf && title && body &&
                     set_status_text(title, body);

    if (show_ring) {
        lv_obj_add_flag(s_stage_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_stage_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_status_layer, LV_OBJ_FLAG_HIDDEN);
        s_overflows = false;
        lv_obj_add_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);

        /* Nothing to scroll behind the ring, so ACT stays inactive here */
        if (s_detail_txt) vortex_text_set(s_detail_txt, "");
        lv_obj_scroll_to_y(s_reply_box, 0, LV_ANIM_OFF);
        s_scroll_target = 0;

        vortex_ring_set_mode(s_ring, ring_mode_for(stage));
        lv_obj_set_style_text_color(s_status_title, lv_color_hex(accent), 0);
        if (listening) {
            s_voice_level = 0;
            set_ring_time(0);
            lv_obj_clear_flag(s_ring_time, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ring_time, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_add_flag(s_status_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_stage_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_stage_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_reply_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(s_reply_box, is_hitl ? READ_H_HITL : READ_H);

        if (body && s_detail_txt) {
            vortex_text_set(s_detail_txt, format_markdown(body));
            s_plan_next_ms = lv_tick_get() + PLAN_HOLD_MS;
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
        style_badge(true);
        lv_obj_clear_flag(s_badge_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* The key row already names every action, so the hint text is not repeated */
    (void)hint;

    if (s_hitl_ruler) {
        if (is_hitl) {
            set_ruler(RULER_MARKS);
            lv_obj_clear_flag(s_hitl_ruler, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_hitl_ruler, LV_OBJ_FLAG_HIDDEN);
        }
    }

    update_dock_keys();
    lvgl_port_unlock();
}

void vortex_ui_set_hitl_countdown(uint32_t total_ms, uint32_t remaining_ms)
{
    if (!s_hitl_ruler || total_ms == 0 || !lvgl_port_lock(UI_LOCK_MS)) return;
    if (s_stage == VORTEX_UI_STAGE_HITL) {
        uint32_t left = (remaining_ms * RULER_MARKS + total_ms - 1) / total_ms;
        set_ruler((uint8_t)LV_MIN(left, RULER_MARKS));
    }
    lvgl_port_unlock();
}

bool vortex_ui_scroll_next(void)
{
    if (!s_reply_box || !lvgl_port_lock(UI_LOCK_MS)) return false;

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
        lv_coord_t step = (box_h > TEXT_LINE_H) ? (box_h - TEXT_LINE_H) : box_h;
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
    if (id >= VORTEX_BTN_COUNT || !lvgl_port_lock(UI_LOCK_MS)) return;
    s_btn_pressed[id] = pressed;
    update_dock_keys();
    lvgl_port_unlock();
}
