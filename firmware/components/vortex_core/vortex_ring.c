/*
 * Agent Vortex Handheld (Vortex One) — Vortex Ring status indicator
 *
 * Blade geometry never changes, so it is rasterised once into a small PSRAM
 * map (blade index, coverage, position along the blade). Each frame only
 * looks up a colour and a length per blade. On the ESP32-S3 this draws a
 * 124 px ring in ~3.7 ms, versus ~9.9 ms with 60 lv_draw_line() calls.
 */

#include "vortex_ring.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#define BLADES      60
#define TWO_PI_F    6.2831853f
#define TWIST_RAD   0.279f  /* Blade cant: 16 degrees */
#define COL_BLADE   0x404040
#define COL_HOT     0xF0F0F0
#define COL_LIVE    0xE89838
#define COL_FAULT   0xE04848
#define NO_BLADE    0xFF
#define LEN_REST    150     /* resting blade length, 0..255 */

typedef struct {
    uint8_t blade;   /* Owning blade, or NO_BLADE */
    uint8_t cover;   /* Anti-aliased coverage 0..255 */
    uint8_t along;   /* Position from root (0) to longest tip (255) */
} ring_px_t;

typedef struct {
    vortex_ring_mode_t mode;
    lv_coord_t         size;
    uint16_t           level, fill;
    uint8_t            lum[BLADES];   /* 0 = unlit, 255 = fully lit */
    uint8_t            len[BLADES];   /* 0 = hidden, 255 = longest */
    ring_px_t         *map;
} ring_t;

static void blade_ends(const ring_t *r, int i, float *x0, float *y0, float *dx, float *dy)
{
    float R = r->size / 2.0f, a = (float)i * TWO_PI_F / BLADES - TWO_PI_F / 4.0f;
    float r0 = R * 0.58f, r1 = R * 0.96f;
    *x0 = cosf(a - TWIST_RAD) * r0; *y0 = sinf(a - TWIST_RAD) * r0;
    *dx = cosf(a) * r1 - *x0;       *dy = sinf(a) * r1 - *y0;
}

/* Pixels a blade can touch, relative to the ring */
static lv_area_t blade_box(const ring_t *r, int i)
{
    const float c = (r->size - 1) / 2.0f;
    float x0, y0, dx, dy;
    blade_ends(r, i, &x0, &y0, &dx, &dy);
    return (lv_area_t){
        (lv_coord_t)LV_MAX(floorf(c + LV_MIN(x0, x0 + dx) - 2), 0),
        (lv_coord_t)LV_MAX(floorf(c + LV_MIN(y0, y0 + dy) - 2), 0),
        (lv_coord_t)LV_MIN(ceilf(c + LV_MAX(x0, x0 + dx) + 2), r->size - 1),
        (lv_coord_t)LV_MIN(ceilf(c + LV_MAX(y0, y0 + dy) + 2), r->size - 1),
    };
}

static void build_map(ring_t *r)
{
    const float half_w = r->size / 124.0f * 0.95f;
    const float c = (r->size - 1) / 2.0f;
    for (int i = 0; i < r->size * r->size; i++) r->map[i].blade = NO_BLADE;
    for (int i = 0; i < BLADES; i++) {
        float x0, y0, dx, dy;
        blade_ends(r, i, &x0, &y0, &dx, &dy);
        float l2 = dx * dx + dy * dy;
        lv_area_t box = blade_box(r, i);
        for (int y = box.y1; y <= box.y2; y++) {
            for (int x = box.x1; x <= box.x2; x++) {
                float px = x - c - x0, py = y - c - y0;
                float t = LV_CLAMP(0.0f, (px * dx + py * dy) / l2, 1.0f);
                float ex = px - t * dx, ey = py - t * dy;
                float cov = half_w + 0.5f - sqrtf(ex * ex + ey * ey);
                if (cov <= 0.0f) continue;
                uint8_t cv = (uint8_t)(LV_MIN(cov, 1.0f) * 255.0f);
                ring_px_t *p = &r->map[y * r->size + x];
                if (p->blade == NO_BLADE || cv > p->cover) {
                    p->blade = (uint8_t)i; p->cover = cv; p->along = (uint8_t)(t * 255.0f);
                }
            }
        }
    }
}

static lv_color_t hot_color(vortex_ring_mode_t m)
{
    if (m == VORTEX_RING_VOICE) return lv_color_hex(COL_LIVE);
    if (m == VORTEX_RING_ERROR || m == VORTEX_RING_OFFLINE) return lv_color_hex(COL_FAULT);
    return lv_color_hex(COL_HOT);
}

static void draw_map(const ring_t *r, const lv_area_t *c, lv_draw_ctx_t *d, const lv_color_t *col)
{
    lv_area_t a;
    if (!_lv_area_intersect(&a, c, d->clip_area)) return;
    lv_coord_t bw = lv_area_get_width(d->buf_area);
    for (lv_coord_t y = a.y1; y <= a.y2; y++) {
        lv_color_t *dst = (lv_color_t *)d->buf + (y - d->buf_area->y1) * bw + (a.x1 - d->buf_area->x1);
        const ring_px_t *p = &r->map[(y - c->y1) * r->size + (a.x1 - c->x1)];
        for (lv_coord_t x = a.x1; x <= a.x2; x++, p++, dst++) {
            if (p->blade == NO_BLADE || !r->len[p->blade] || p->along > r->len[p->blade]) continue;
            *dst = p->cover == 255 ? col[p->blade] : lv_color_mix(col[p->blade], *dst, p->cover);
        }
    }
}

static void ring_event(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    ring_t *r = lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE) {
        heap_caps_free(r->map);
        free(r);
        return;
    }

    lv_draw_ctx_t *d = lv_event_get_draw_ctx(e);
    lv_color_t col[BLADES], hot = hot_color(r->mode), base = lv_color_hex(COL_BLADE);
    for (int i = 0; i < BLADES; i++) col[i] = lv_color_mix(hot, base, r->lum[i]);
    draw_map(r, &obj->coords, d, col);

    if (r->mode != VORTEX_RING_VOICE) {
        bool fault = r->mode == VORTEX_RING_ERROR || r->mode == VORTEX_RING_OFFLINE;
        lv_coord_t q = LV_MAX(3, r->size / 24), cx = obj->coords.x1 + r->size / 2, cy = obj->coords.y1 + r->size / 2;
        lv_area_t dot = { cx - q, cy - q, cx + q - 1, cy + q - 1 };
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.radius = LV_RADIUS_CIRCLE;
        rd.bg_color = lv_color_hex(fault ? COL_FAULT : COL_HOT);
        lv_draw_rect(d, &rd, &dot);
    }
}

/* Brightness of blade i behind a comet head at (fractional) blade position */
static uint8_t comet(int i, float head, float len)
{
    float d = head - (float)i;
    d -= BLADES * floorf(d / BLADES);
    if (d > BLADES - 1.0f) return (uint8_t)((d - (BLADES - 1.0f)) * 255.0f);   /* soft leading edge */
    return d < len ? (uint8_t)(255.0f * (1.0f - d / len)) : 0;
}

void vortex_ring_tick(lv_obj_t *obj, uint32_t now)
{
    ring_t *r = lv_obj_get_user_data(obj);
    uint8_t lum[BLADES], len[BLADES];
    float head;
    memset(lum, 0, sizeof(lum));
    memset(len, LEN_REST, sizeof(len));

    switch (r->mode) {
    case VORTEX_RING_IDLE: {
        uint8_t g = (uint8_t)(150.0f + 80.0f * sinf((now % 3200) * TWO_PI_F / 3200.0f));
        for (int i = 0; i < BLADES; i += BLADES / 4) lum[i] = g;
        break;
    }
    case VORTEX_RING_SWEEP:
        head = (now % 2000) * BLADES / 2000.0f;
        for (int i = 0; i < BLADES; i++) lum[i] = comet(i, head, 24.0f);
        break;
    case VORTEX_RING_RUN:
        head = (now % 1400) * BLADES / 1400.0f;
        for (int i = 0; i < BLADES; i++) lum[i] = LV_MAX(comet(i, head, 14.0f), comet(i, head + BLADES / 2, 14.0f));
        break;
    case VORTEX_RING_RIPPLE: {
        float ph = (now % 900) * TWO_PI_F / 900.0f;
        for (int i = 0; i < BLADES; i++) {
            float v = 0.5f + 0.5f * sinf(i * TWO_PI_F * 5.0f / BLADES - ph);
            lum[i] = (uint8_t)(v * 255.0f);
            len[i] = (uint8_t)(LEN_REST - 40 + v * 60.0f);
        }
        break;
    }
    case VORTEX_RING_VOICE: {
        float t = (now % 62832) * 0.001f, lv = r->level / 1000.0f;
        for (int i = 0; i < BLADES; i++) {
            float w = fabsf(sinf(i * 0.9f + t * 9.0f) * cosf(i * 0.37f - t * 5.0f));
            len[i] = (uint8_t)(70.0f + 185.0f * lv * (0.45f + 0.55f * w));
            lum[i] = ((uint32_t)i * 1000u < (uint32_t)r->fill * BLADES) ? 255 : 0;
        }
        break;
    }
    case VORTEX_RING_ERROR:
        memset(&len[5], 0, 9);
        memset(&lum[2], 255, 3);
        memset(&lum[14], 255, 3);
        break;
    case VORTEX_RING_OFFLINE:
        for (int i = 0; i < BLADES; i++) if (i % 3) len[i] = 0;
        break;
    }

    if (memcmp(lum, r->lum, sizeof(lum)) || memcmp(len, r->len, sizeof(len))) {
        /* A few changed blades (idle breathing) are redrawn one by one */
        int changed = 0;
        for (int i = 0; i < BLADES; i++) changed += (lum[i] != r->lum[i] || len[i] != r->len[i]);
        for (int i = 0; i < BLADES && changed <= 8; i++) {
            if (lum[i] == r->lum[i] && len[i] == r->len[i]) continue;
            lv_area_t a = blade_box(r, i);
            lv_area_move(&a, obj->coords.x1, obj->coords.y1);
            lv_obj_invalidate_area(obj, &a);
        }
        if (changed > 8) lv_obj_invalidate(obj);
        memcpy(r->lum, lum, sizeof(lum));
        memcpy(r->len, len, sizeof(len));
    }
}

void vortex_ring_set_mode(lv_obj_t *obj, vortex_ring_mode_t mode)
{
    ring_t *r = lv_obj_get_user_data(obj);
    if (r->mode == mode) return;
    r->mode = mode;
    lv_obj_invalidate(obj);
}

void vortex_ring_set_voice(lv_obj_t *obj, uint16_t level, uint16_t fill)
{
    ring_t *r = lv_obj_get_user_data(obj);
    r->level = LV_MIN(level, 1000);
    r->fill  = LV_MIN(fill, 1000);
}

lv_obj_t *vortex_ring_create(lv_obj_t *parent, lv_coord_t size)
{
    ring_t *r = calloc(1, sizeof(*r));
    ring_px_t *map = heap_caps_calloc((size_t)size * size, sizeof(ring_px_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r || !map) {
        free(r);
        heap_caps_free(map);
        return NULL;
    }
    r->size = size;
    r->map  = map;
    memset(r->len, LEN_REST, sizeof(r->len));
    build_map(r);

    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, size, size);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(obj, r);
    lv_obj_add_event_cb(obj, ring_event, LV_EVENT_DRAW_MAIN, r);
    lv_obj_add_event_cb(obj, ring_event, LV_EVENT_DELETE, r);
    return obj;
}
