/*
 * Agent Vortex Handheld (Vortex One) — wrapped, styled text view
 *
 * Lines are broken once, when the text changes, into a small PSRAM table.
 * Drawing then touches only the lines inside the area being refreshed.
 * This replaces lv_label recolouring, which drops words when a coloured
 * run wraps in the middle.
 */

#include "vortex_text.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

/* LVGL coordinates end at 8191 px, so a view can never be taller than this */
#define MAX_LINES   400

typedef struct {
    uint16_t start, end;    /* Byte range in the text */
    uint8_t  mark;          /* Style active at start  */
    uint8_t  indent;        /* px */
} line_t;

typedef struct {
    vortex_text_style_t st;
    lv_coord_t          width;
    size_t              cap;
    char               *text;
    line_t             *lines;
    uint16_t            line_cnt;
} view_t;

static const lv_font_t *font_for(const view_t *v, uint8_t mark)
{
    return mark == VT_STRONG ? v->st.strong : v->st.regular;
}

/* Glyph advance incl. kerning; marks and line ends never take part in kerning */
static lv_coord_t advance(const view_t *v, uint8_t mark, uint32_t c, uint32_t next)
{
    return (lv_coord_t)lv_font_get_glyph_width(font_for(v, mark), c, next < ' ' ? 0 : next);
}

static void add_line(view_t *v, uint32_t start, uint32_t end, uint8_t mark, lv_coord_t indent)
{
    if (v->line_cnt < MAX_LINES) {
        v->lines[v->line_cnt++] = (line_t){ (uint16_t)start, (uint16_t)end, mark, (uint8_t)indent };
    }
}

/* Lines before `keep` stay as they are; line `keep` must start a paragraph */
static void break_lines(view_t *v, uint16_t keep)
{
    const char *t = v->text;
    bool       resume = keep < v->line_cnt;
    uint8_t    mark = resume ? v->lines[keep].mark : VT_BODY;
    uint8_t    line_mark = mark, brk_mark = mark;
    uint32_t   start = resume ? v->lines[keep].start : 0;
    uint32_t   i = start, brk = 0;              /* brk = index just after a space; 0 = none */
    lv_coord_t x = 0, indent = 0, hang = 0;
    bool       has_glyph = false;

    v->line_cnt = resume ? keep : 0;
    while (t[i]) {
        uint32_t at = i;
        uint32_t c  = _lv_txt_encoded_next(t, &i);

        if (c == '\n') {
            add_line(v, start, at, line_mark, indent);
            start = i; line_mark = mark;
            x = indent = hang = 0; brk = 0; has_glyph = false;
            continue;
        }
        if (c < ' ') {
            /* A hang deeper than half the width would leave no room for text */
            if (c == VT_HANG) hang = x <= v->width / 2 ? x : 0;
            else              mark = (uint8_t)c;
            continue;
        }

        lv_coord_t w = advance(v, mark, c, _lv_txt_encoded_next(&t[i], NULL));
        if (c == ' ') {
            x += w;
            if (has_glyph) { brk = i; brk_mark = mark; }
            continue;
        }
        if (x + w > v->width && has_glyph) {
            uint32_t cut = brk ? brk : at;      /* no space on this line: split the word */
            add_line(v, start, cut, line_mark, indent);
            if (brk) mark = brk_mark;
            start = i = cut; line_mark = mark;
            x = indent = hang; brk = 0; has_glyph = false;
            continue;
        }
        x += w;
        has_glyph = true;
    }
    if (i > start) add_line(v, start, i, line_mark, indent);
}

static void draw(const view_t *v, const lv_area_t *box, lv_draw_ctx_t *d)
{
    if (d->clip_area->y2 < box->y1) return;
    int32_t first = LV_MAX(0, (d->clip_area->y1 - box->y1) / v->st.line_h);
    int32_t last  = LV_MIN(v->line_cnt - 1, (d->clip_area->y2 - box->y1) / v->st.line_h);

    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);

    for (int32_t n = first; n <= last; n++) {
        const line_t *l = &v->lines[n];
        lv_point_t pos  = { box->x1 + l->indent, box->y1 + n * v->st.line_h };
        uint8_t    mark = l->mark;
        uint32_t   i    = l->start;
        while (i < l->end) {
            uint32_t c = _lv_txt_encoded_next(v->text, &i);
            if (c < ' ') {
                if (c != VT_HANG) mark = (uint8_t)c;
                continue;
            }
            if (c != ' ') {
                dsc.font  = font_for(v, mark);
                dsc.color = mark == VT_STRONG ? v->st.bright : mark == VT_DIM ? v->st.dim : v->st.body;
                lv_draw_letter(d, &dsc, &pos, c);
            }
            pos.x += advance(v, mark, c, _lv_txt_encoded_next(&v->text[i], NULL));
        }
    }
}

static void text_event(lv_event_t *e)
{
    view_t *v = lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE) {
        heap_caps_free(v->lines);
        heap_caps_free(v->text);
        free(v);
        return;
    }
    draw(v, &lv_event_get_target(e)->coords, lv_event_get_draw_ctx(e));
}

void vortex_text_set(lv_obj_t *obj, const char *text)
{
    view_t *v = lv_obj_get_user_data(obj);
    size_t  n = strlen(text);
    if (n >= v->cap) {
        n = v->cap - 1;
        while (n > 0 && ((uint8_t)text[n] & 0xC0u) == 0x80u) n--;   /* never cut a UTF-8 sequence */
    }

    /* Streaming only appends, so re-wrap from the last paragraph that is unchanged */
    size_t same = 0;
    while (same < n && v->text[same] == text[same]) same++;
    uint16_t keep = v->line_cnt;
    while (keep > 0) {
        keep--;
        uint32_t s = v->lines[keep].start;
        if (s <= same && (s == 0 || v->text[s - 1] == '\n')) break;
    }

    memcpy(v->text + same, text + same, n - same);
    v->text[n] = '\0';
    break_lines(v, keep);
    lv_obj_set_height(obj, v->line_cnt * v->st.line_h);

    lv_area_t changed = obj->coords;
    changed.y1 += keep * v->st.line_h;
    lv_obj_invalidate_area(obj, &changed);
}

lv_obj_t *vortex_text_create(lv_obj_t *parent, lv_coord_t width, size_t cap,
                             const vortex_text_style_t *style)
{
    view_t *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->st    = *style;
    v->width = width;
    v->cap   = cap;
    v->text  = heap_caps_calloc(1, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    v->lines = heap_caps_calloc(MAX_LINES, sizeof(line_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v->text || !v->lines) {
        heap_caps_free(v->text);
        heap_caps_free(v->lines);
        free(v);
        return NULL;
    }

    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, width, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(obj, v);
    lv_obj_add_event_cb(obj, text_event, LV_EVENT_DRAW_MAIN, v);
    lv_obj_add_event_cb(obj, text_event, LV_EVENT_DELETE, v);
    return obj;
}
