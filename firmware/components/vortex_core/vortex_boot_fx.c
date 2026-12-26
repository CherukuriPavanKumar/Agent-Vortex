/*
 * Agent Vortex Handheld (Vortex One) — boot sequence visuals
 *
 *   0.00 s  Light streaks spiral into a tilted 3D vortex around a glowing core
 *   1.25 s  Collapse to a single point
 *   1.65 s  Burst: flash, lens flare, shockwaves, sparks. The 60 ring blades fly
 *           out in the vortex plane, which swings upright to face the viewer
 *   2.15 s  The ring rises and floats like a gyroscope; a hot beam writes the name
 *   3.90 s  The ring flies to where the home screen draws its own ring
 *
 * Each tick turns the scene into a short list of light strokes. Drawing adds them
 * straight into LVGL's band buffer, so there is no framebuffer and no bitmap. Only
 * 8x10 px tiles that contain light are refreshed, because the 20 MHz SPI bus
 * (~0.8 us per pixel), not the CPU, is what limits the frame rate.
 */

/* Per-pixel work: the project's -Og costs visible frames here. PlatformIO ignores
 * per-file flags from CMake, hence the pragma. */
#pragma GCC optimize("O2")

#include "vortex_boot_fx.h"
#include "vortex_ring.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

LV_FONT_DECLARE(vx_font_label_13)
LV_FONT_DECLARE(vx_font_display_28)

/* ── Timeline (ms) & layout ──────────────────────────────────────────────── */
#define T_COLLAPSE      1250.0f
#define T_BURST         1650.0f
#define T_RISE          2150.0f
#define T_RISE_DUR      520.0f
#define T_TITLE         2350.0f
#define T_TITLE_DUR     620.0f
#define T_GLINT         3380.0f
#define T_GLINT_DUR     420.0f

#define SCR_W           320
#define SCR_H           240
#define CX              160.0f
#define CY_VORTEX       116.0f
#define CY_EMBLEM       51.0f
#define SIZE_BURST      150.0f
#define SIZE_EMBLEM     100.0f

#define TITLE           "AGENT VORTEX"
#define TITLE_LEN       12
#define TITLE_SPACE     3
#define TITLE_Y         103
#define RULE_Y          138
#define SUB             "INTELLIGENCE IN MOTION"
#define SUB_Y           145

/* Same blade geometry as vortex_ring.c, so the hand-over is seamless */
#define BLADES          60
#define BLADE_IN        0.58f
#define BLADE_OUT       (0.58f + 0.38f * 150.0f / 255.0f)
#define BLADE_CANT      0.279f

#define STREAKS         130
#define STREAK_SEGS     3
#define SPARKS          46
#define LUT             128
#define SIN_N           256     /* Power of two */
#define BEAM_SPARKS     30
#define MAX_STROKES     900
#define MAX_GLOWS       6
#define TILE_W          8
#define TILE_H          10
#define COLS            (SCR_W / TILE_W)
#define ROWS            (SCR_H / TILE_H)
#define RUN_COST        5       /* Overhead of one more transfer, in tiles (~0.35 ms) */
#define SPLIT_COST      530     /* Above this cost in tiles (~34 ms), split the frame */
#define CORE_R          80      /* Half size of the centre that is always sent, in px */
#define BATCH           30      /* LVGL falls back to a full redraw above 32 areas    */

#define TAU             6.2831853f

typedef struct { uint8_t r, g, b; } rgb_t;
static const rgb_t WHITE = { 240, 240, 240 };
static const rgb_t HOT   = { 255, 232, 190 };
static const rgb_t AMBER = { 232, 152, 56 };
static const rgb_t BLADE = { 64, 64, 64 };

typedef struct { float x0, y0, x1, y1, hw; rgb_t c; int16_t bx0, by0, bx1, by1; } stroke_t;
typedef struct { float x, y, r; rgb_t c; bool solid; } glow_t;
typedef struct { float r0, a0, delay, dur, bright; bool amber; } streak_t;
typedef struct { float a, speed, lift, life; } spark_t;

/* View of the vortex plane: tilt 90 deg = facing the viewer */
typedef struct { float ct, st, cw, sw, cr, sr, cx, cy; } cam_t;

typedef struct {
    float    t;
    stroke_t strokes[MAX_STROKES];
    int      stroke_cnt;
    glow_t   glows[MAX_GLOWS];
    int      glow_cnt;
    uint64_t now[ROWS], dirty[ROWS];    /* One bit per tile: lit now / to be sent */
    bool     lower_half;                /* Which outer half is sent next, see refresh_tiles() */
    streak_t streaks[STREAKS];
    spark_t  sparks[SPARKS], beam[BEAM_SPARKS];
    int16_t  title_x[TITLE_LEN + 1];
    float    sine[SIN_N + 1];
    float    fall[LUT + 1], wind[LUT + 1];  /* Spiral radius and angle over a streak's life */
    float    exit;          /* 0 = on stage, 1 = handed over to the home screen */
} fx_t;

/* ── Math helpers ────────────────────────────────────────────────────────── */
static float clamp01(float v)      { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float ramp(float t, float t0, float dur) { return clamp01((t - t0) / dur); }
static float lerp(float a, float b, float k)    { return a + (b - a) * k; }
static float smooth(float k)       { return k * k * (3.0f - 2.0f * k); }
static float ease_out(float k)     { k = 1.0f - k; return 1.0f - k * k * k; }
static float ease_back(float k)    { k -= 1.0f; return 1.0f + k * k * (2.4f * k + 1.4f); }

static rgb_t scale_rgb(rgb_t c, float k)
{
    k = clamp01(k);
    return (rgb_t){ (uint8_t)(c.r * k), (uint8_t)(c.g * k), (uint8_t)(c.b * k) };
}

static rgb_t mix_rgb(rgb_t a, rgb_t b, float k)
{
    k = clamp01(k);
    return (rgb_t){ (uint8_t)lerp(a.r, b.r, k), (uint8_t)lerp(a.g, b.g, k), (uint8_t)lerp(a.b, b.b, k) };
}

/* Table lookup: newlib's sinf/cosf would take ~3 ms per frame here */
static const float *s_sin;

static float fast_sin(float a)
{
    a *= SIN_N / TAU;
    float base = floorf(a);
    int   i = (int)base & (SIN_N - 1);
    return s_sin[i] + (s_sin[i + 1] - s_sin[i]) * (a - base);
}

static float fast_cos(float a) { return fast_sin(a + TAU / 4.0f); }

static uint32_t s_seed;
static float rnd(float lo, float hi)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * (float)(s_seed >> 16) / 65535.0f;
}

/* ── Scene building ──────────────────────────────────────────────────────── */

static void touch(fx_t *f, float x0, float y0, float x1, float y1)
{
    int xa = LV_MAX((int)floorf(LV_MIN(x0, x1)) - 1, 0), xb = LV_MIN((int)ceilf(LV_MAX(x0, x1)) + 1, SCR_W - 1);
    int ya = LV_MAX((int)floorf(LV_MIN(y0, y1)) - 1, 0), yb = LV_MIN((int)ceilf(LV_MAX(y0, y1)) + 1, SCR_H - 1);
    if (xa > xb || ya > yb) return;
    uint64_t bits = (2ull << (xb / TILE_W)) - (1ull << (xa / TILE_W));
    for (int r = ya / TILE_H; r <= yb / TILE_H; r++) f->now[r] |= bits;
}

/* Next run of lit tiles in `m`, joined across gaps cheaper to send than to skip.
 * `lines` is the height of the run in tiles. Removes the run from `m`. */
static bool next_run(uint64_t *m, int lines, int *x0, int *x1)
{
    if (!*m) return false;
    *x0 = *x1 = __builtin_ctzll(*m);
    for (;;) {
        *m &= ~((2ull << *x1) - 1);
        if (!*m) return true;
        int next = __builtin_ctzll(*m);
        if ((next - *x1 - 1) * lines > RUN_COST) return true;
        *x1 = next;
    }
}

static int runs_cost(uint64_t m, int lines)
{
    int cost = 0, x0, x1;
    while (next_run(&m, lines, &x0, &x1)) cost += (x1 - x0 + 1) * lines + RUN_COST;
    return cost;
}

/* One strip for both rows of a band, or one per row? */
static bool join_rows(uint64_t upper, uint64_t lower)
{
    return runs_cost(upper | lower, 2) <= runs_cost(upper, 1) + runs_cost(lower, 1);
}

static void send_runs(lv_disp_t *disp, uint64_t m, int row, int lines, int *queued)
{
    int x0, x1;
    while (next_run(&m, lines, &x0, &x1)) {
        lv_area_t a = { x0 * TILE_W, row * TILE_H, (x1 + 1) * TILE_W - 1, (row + lines) * TILE_H - 1 };
        _lv_inv_area(disp, &a);
        if (++*queued % BATCH == 0) lv_refr_now(disp);
    }
}

/* Refresh the lit tiles of this and the previous frame, in strips of one or two tile
 * rows, whichever sends less. Strips never overlap, and being small they let the CPU
 * draw one while the previous one is still being sent.
 * lv_obj_invalidate_area() would pad every area by 5 px (~30 % more SPI traffic).
 *
 * The burst lights nearly the whole screen, ~50 ms of SPI per frame. While it does,
 * the centre with the ring is sent every frame, and the sparks and shockwaves around
 * it alternate between the upper and the lower half. */
static void refresh_tiles(fx_t *f, lv_obj_t *obj, float cx, float cy)
{
    lv_disp_t *disp = lv_obj_get_disp(obj);
    uint64_t send[ROWS];
    int queued = 0, cost = 0;

    for (int y = 0; y < ROWS; y++) f->dirty[y] |= f->now[y];
    for (int y = 0; y < ROWS; y += 2) {
        uint64_t upper = f->dirty[y], lower = f->dirty[y + 1];
        cost += join_rows(upper, lower) ? runs_cost(upper | lower, 2) : runs_cost(upper, 1) + runs_cost(lower, 1);
    }
    bool split = cost > SPLIT_COST;
    int  x0 = LV_CLAMP(0, (int)(cx - CORE_R) / TILE_W, COLS - 1), x1 = LV_CLAMP(0, (int)(cx + CORE_R) / TILE_W, COLS - 1);
    uint64_t core = (2ull << x1) - (1ull << x0);

    for (int y = 0; y < ROWS; y++) {
        float mid = y * TILE_H + TILE_H / 2;
        send[y] = f->dirty[y];
        if (split && (mid > cy) != f->lower_half) send[y] &= fabsf(mid - cy) < CORE_R ? core : 0;
        /* What was sent and is lit now must be cleared or redrawn next time */
        f->dirty[y] = (f->dirty[y] & ~send[y]) | f->now[y];
    }
    f->lower_half = !f->lower_half;

    lv_refr_now(disp);                          /* widget changes first: LVGL's list is short */
    for (int y = 0; y < ROWS; y += 2) {
        if (join_rows(send[y], send[y + 1])) {
            send_runs(disp, send[y] | send[y + 1], y, 2, &queued);
        } else {
            send_runs(disp, send[y], y, 1, &queued);
            send_runs(disp, send[y + 1], y + 1, 1, &queued);
        }
    }
    lv_refr_now(disp);
}

static void add_stroke(fx_t *f, float x0, float y0, float x1, float y1, float hw, rgb_t c)
{
    if (f->stroke_cnt >= MAX_STROKES || (c.r < 8 && c.g < 8)) return;
    float pad = hw + 1.0f;
    if (LV_MAX(x0, x1) < -pad || LV_MIN(x0, x1) > SCR_W + pad ||
        LV_MAX(y0, y1) < -pad || LV_MIN(y0, y1) > SCR_H + pad) return;
    f->strokes[f->stroke_cnt++] = (stroke_t){ x0, y0, x1, y1, hw, c,
        (int16_t)floorf(LV_MIN(x0, x1) - pad), (int16_t)floorf(LV_MIN(y0, y1) - pad),
        (int16_t)ceilf(LV_MAX(x0, x1) + pad),  (int16_t)ceilf(LV_MAX(y0, y1) + pad) };
    touch(f, LV_MIN(x0, x1) - pad, LV_MIN(y0, y1) - pad, LV_MAX(x0, x1) + pad, LV_MAX(y0, y1) + pad);
}

static void add_glow(fx_t *f, float x, float y, float r, rgb_t c, bool solid)
{
    if (f->glow_cnt >= MAX_GLOWS || r < 0.5f || (c.r < 4 && c.g < 4)) return;
    f->glows[f->glow_cnt++] = (glow_t){ x, y, r, c, solid };
    if (!solid) r *= sqrtf(1.0f - sqrtf(1.0f / LV_MAX(c.r, c.g)));     /* beyond this it adds nothing */
    for (int row = 0; row < ROWS; row++) {
        float dy = LV_MAX(fabsf(row * TILE_H + TILE_H / 2 - y) - TILE_H / 2 - 1.0f, 0.0f), w = (r + 1) * (r + 1) - dy * dy;
        if (w > 0.0f) touch(f, x - sqrtf(w), row * TILE_H + 1, x + sqrtf(w), row * TILE_H + TILE_H - 2);
    }
}

static cam_t make_cam(float tilt, float yaw, float roll, float cx, float cy)
{
    return (cam_t){ cosf(tilt), sinf(tilt), cosf(yaw), sinf(yaw), cosf(roll), sinf(roll), cx, cy };
}

/* Point at radius r / angle a in the vortex plane, h above it. Returns depth. */
static float project(const cam_t *c, float r, float a, float h, float *sx, float *sy)
{
    float x = fast_cos(a) * r, v = -fast_sin(a) * r;
    float y = v * c->st + h * c->ct, z = v * c->ct - h * c->st;
    float x2 = x * c->cw + z * c->sw;
    float z2 = z * c->cw - x * c->sw;
    float s  = 300.0f / LV_MAX(300.0f + z2, 60.0f);
    x2 *= s; y *= s;
    *sx = c->cx + x2 * c->cr - y * c->sr;
    *sy = c->cy - (x2 * c->sr + y * c->cr);
    return z2;
}

/* Position on a logarithmic spiral that falls faster the closer it gets */
static void streak_pos(const fx_t *f, const streak_t *p, float t, float *r, float *a)
{
    float u = clamp01((t - p->delay) / p->dur) * LUT;
    int   i = LV_MIN((int)u, LUT - 1);
    u -= i;
    *r = p->r0 * lerp(f->fall[i], f->fall[i + 1], u);
    *a = p->a0 + lerp(f->wind[i], f->wind[i + 1], u) + t * 0.0011f;
}

static void build_vortex(fx_t *f, const cam_t *cam)
{
    if (f->t >= T_BURST) return;
    float fade_in = ramp(f->t, 0, 260);
    for (int i = 0; i < STREAKS; i++) {
        const streak_t *p = &f->streaks[i];
        float u = (f->t - p->delay) / p->dur;
        if (u <= 0.0f || u >= 1.0f) continue;
        float glow = p->bright * fade_in * LV_MIN(u * 5.0f, 1.0f) * (0.45f + 0.75f * u);
        rgb_t col  = p->amber ? AMBER : mix_rgb(WHITE, HOT, u);
        float x0, y0, x1, y1, r, a;
        streak_pos(f, p, f->t, &r, &a);
        float depth = project(cam, r, a, 0, &x0, &y0);
        glow *= clamp01(1.0f - depth / 420.0f);         /* the far side is dimmer */
        for (int s = 1; s <= STREAK_SEGS; s++) {
            streak_pos(f, p, f->t - s * 26.0f, &r, &a);
            project(cam, r, a, 0, &x1, &y1);
            add_stroke(f, x0, y0, x1, y1, depth < 0 ? 0.8f : 0.5f,
                       scale_rgb(col, glow * (1.0f - (s - 1) / (float)STREAK_SEGS)));
            x0 = x1; y0 = y1;
        }
    }

    /* Core: grows while it feeds, then is crushed to a point */
    float grow = smooth(ramp(f->t, 0, T_COLLAPSE)), crush = smooth(ramp(f->t, T_COLLAPSE, 330));
    float flicker = 1.0f + 0.07f * sinf(f->t * 0.031f) + 0.05f * sinf(f->t * 0.073f);
    add_glow(f, cam->cx, cam->cy, lerp(12 + 34 * grow, 5, crush) * flicker,
             scale_rgb(AMBER, 0.25f + 0.55f * grow), false);
    add_glow(f, cam->cx, cam->cy, lerp(5 + 12 * grow, 3, crush) * flicker, HOT, false);
}

static void build_shockwave(fx_t *f, const cam_t *cam, float t0, float dur, float reach, float hw, rgb_t c)
{
    float k = (f->t - t0) / dur;
    if (k <= 0.0f || k >= 1.0f) return;
    float r = 10.0f + reach * ease_out(k), px, py, x, y;
    rgb_t col = scale_rgb(c, powf(1.0f - k, 1.4f));
    project(cam, r, 0, 0, &px, &py);
    for (int i = 1; i <= 56; i++) {
        project(cam, r, i * TAU / 56, 0, &x, &y);
        add_stroke(f, px, py, x, y, hw, col);
        px = x; py = y;
    }
}

static void build_burst(fx_t *f, const cam_t *cam)
{
    float dt = f->t - T_BURST;
    if (dt < 0.0f || dt > 1000.0f) return;

    float flash = 1.0f - ramp(dt, 0, 300);
    add_glow(f, cam->cx, cam->cy, 26 + 62 * ease_out(ramp(dt, 0, 140)), scale_rgb(AMBER, flash * flash), false);
    add_glow(f, cam->cx, cam->cy, 12 + 30 * ease_out(ramp(dt, 0, 110)), scale_rgb(HOT, flash), false);

    /* Anamorphic lens flare */
    float flare = 1.0f - ramp(dt, 0, 420), half = 60 + 100 * ease_out(ramp(dt, 0, 160));
    for (int s = -8; s < 8 && flare > 0.0f; s++) {
        float m = 1.0f - fabsf(s + 0.5f) / 8.0f;
        add_stroke(f, cam->cx + half * s / 8, CY_VORTEX, cam->cx + half * (s + 1) / 8, CY_VORTEX,
                   0.4f + 1.4f * m * flare, scale_rgb(mix_rgb(AMBER, HOT, m), flare * m * 1.3f));
    }

    build_shockwave(f, cam, T_BURST, 440, 165, 1.3f, HOT);
    build_shockwave(f, cam, T_BURST + 90, 430, 118, 0.7f, AMBER);

    for (int i = 0; i < SPARKS; i++) {
        const spark_t *p = &f->sparks[i];
        float k = dt / p->life;
        if (k >= 1.0f) continue;
        float d0 = p->speed * (1.0f - expf(-dt * 0.0036f));
        float d1 = p->speed * (1.0f - expf(-LV_MAX(dt - 45.0f, 0.0f) * 0.0036f));
        float x0, y0, x1, y1;
        project(cam, d0, p->a + dt * 0.0006f, p->lift * d0, &x0, &y0);
        project(cam, d1, p->a + dt * 0.0006f, p->lift * d1, &x1, &y1);
        add_stroke(f, x0, y0, x1, y1, 0.7f, scale_rgb(mix_rgb(HOT, AMBER, k * 2.0f), 1.0f - k * k));
    }
}

/* Same comet as the home screen's ring: bright head, 24-blade tail */
static float comet(int i, float head)
{
    float d = head - (float)i;
    d -= BLADES * floorf(d / BLADES);
    if (d > BLADES - 1.0f) return d - (BLADES - 1.0f);
    return d < 24.0f ? 1.0f - d / 24.0f : 0.0f;
}

static void build_ring(fx_t *f, const cam_t *cam, float size)
{
    float dt = f->t - T_BURST;
    if (dt < 0.0f) return;
    float R     = size / 2.0f;
    float out   = ease_back(ramp(dt, 0, 520));
    float inner = ease_back(ramp(dt, 70, 520));                 /* the tail follows: long streaks at first */
    float spin  = -3.4f * (1.0f - ease_out(ramp(dt, 0, 1150)));
    float heat  = 1.0f - ramp(dt, 180, 800);
    float hw    = size / 124.0f * 0.95f;
    float head  = f->t * BLADES / 1300.0f;

    for (int i = 0; i < BLADES; i++) {
        float a = i * TAU / BLADES - TAU / 4.0f + spin, x0, y0, x1, y1;
        project(cam, R * BLADE_IN * inner, a - BLADE_CANT, 0, &x0, &y0);
        float ox = 0, oy = 0;
        float z = project(cam, R * 0.96f * out, a, 0, &ox, &oy);
        float reach = (BLADE_OUT - BLADE_IN) / 0.38f;           /* resting tip along the full blade */
        reach = lerp(reach, 1.0f, heat);
        x1 = lerp(x0, ox, reach); y1 = lerp(y0, oy, reach);

        rgb_t c = mix_rgb(BLADE, WHITE, comet(i, head) * (1.0f - f->exit));
        c = mix_rgb(c, i % 3 ? HOT : AMBER, heat);
        add_stroke(f, x0, y0, x1, y1, hw, scale_rgb(c, 1.0f - z / 160.0f));
    }
    add_glow(f, cam->cx, cam->cy, LV_MAX(3, (int)size / 24), WHITE, true);
}

/* Amber spark circling the ring on its own tilted orbit */
static void build_orbiter(fx_t *f, float cx, float cy, float size)
{
    float k = ramp(f->t, T_RISE + 100, 350) * (1.0f - ramp(f->exit, 0, 0.6f));
    if (k <= 0.0f) return;
    cam_t cam = make_cam(0.46f, 0, 0.42f, cx, cy);
    float a = f->t * TAU / 1150.0f, x0, y0, x1, y1;
    float r = size * 0.60f;
    float z = project(&cam, r, a, 0, &x0, &y0);
    float near = clamp01(0.75f - z / 140.0f);
    add_glow(f, x0, y0, 5.5f, scale_rgb(HOT, k * near), false);
    for (int s = 1; s <= 14; s++) {
        project(&cam, r, a - s * 0.11f, 0, &x1, &y1);
        float m = 1.0f - (s - 1) / 14.0f;
        add_stroke(f, x0, y0, x1, y1, 0.4f + 0.7f * m, scale_rgb(AMBER, k * near * m * m));
        x0 = x1; y0 = y1;
    }
}

static float beam_x(const fx_t *f, float t)
{
    float k = (t - T_TITLE) / T_TITLE_DUR;
    return lerp(f->title_x[0] - 12.0f, f->title_x[TITLE_LEN] + 14.0f, k);
}

static void build_title(fx_t *f)
{
    if (f->t < T_TITLE) return;
    float bx = beam_x(f, f->t), end = (float)f->title_x[TITLE_LEN];
    float left = f->title_x[0] - 14.0f;

    /* Beam */
    float on = LV_MIN(ramp(f->t, T_TITLE, 60), 1.0f - ramp(f->t, T_TITLE + T_TITLE_DUR - 40, 120));
    if (on > 0.0f) {
        float x = LV_MIN(bx, end + 14.0f);
        for (int k = 0; k < 8; k++) {       /* hottest at the baseline, fading upwards */
            float y = RULE_Y + 1 - k * 5.5f, m = 1.0f - k / 8.0f;
            add_stroke(f, x, y, x, y - 5.5f, 0.3f + 0.7f * m, scale_rgb(HOT, on * m));
            add_stroke(f, x, y, x, y - 5.5f, 1.0f + 2.0f * m, scale_rgb(AMBER, on * m * 0.4f));
        }
        add_glow(f, x, RULE_Y, 11, scale_rgb(AMBER, on), false);
    }
    for (int i = 0; i < BEAM_SPARKS; i++) {
        const spark_t *p = &f->beam[i];
        float t0 = T_TITLE + T_TITLE_DUR * i / BEAM_SPARKS, dt = f->t - t0;
        if (dt < 0.0f || dt > p->life) continue;
        float x = beam_x(f, t0), s0 = dt * 0.001f, s1 = LV_MAX(dt - 28.0f, 0.0f) * 0.001f;
        add_stroke(f, x + p->a * s0, RULE_Y + p->speed * s0 + 190 * s0 * s0,
                      x + p->a * s1, RULE_Y + p->speed * s1 + 190 * s1 * s1,
                   0.6f, scale_rgb(mix_rgb(HOT, AMBER, dt / p->life * 2), 1.0f - dt / p->life));
    }

    /* Lettering changes while it cools, during the glint, and while leaving */
    if (f->t < T_TITLE + T_TITLE_DUR + 420.0f) {
        touch(f, LV_MAX(left, bx - 200.0f), TITLE_Y, LV_MIN(bx, end + 14), RULE_Y + 3);
    }
    if (f->t >= T_GLINT && f->t < T_GLINT + T_GLINT_DUR + 60.0f) touch(f, left, TITLE_Y, end + 14, RULE_Y + 3);
    if (f->t >= T_TITLE + 300.0f && f->t < T_TITLE + 960.0f) touch(f, 8, SUB_Y, 311, SUB_Y + 17);
    if (f->exit > 0.0f && f->exit < 0.75f) {
        touch(f, left, TITLE_Y, end + 14, RULE_Y + 3);
        touch(f, 48, SUB_Y, 271, SUB_Y + 17);
    }
}

void vortex_boot_fx_tick(lv_obj_t *obj, uint32_t t_ms)
{
    fx_t *f = lv_obj_get_user_data(obj);
    f->t = (float)t_ms;
    f->stroke_cnt = f->glow_cnt = 0;
    memset(f->now, 0, sizeof(f->now));

    f->exit = smooth(ramp(f->t, VORTEX_BOOT_END_MS, VORTEX_BOOT_EXIT_MS - 40.0f));
    float rise = smooth(ramp(f->t, T_RISE, T_RISE_DUR));
    float face = smooth(ramp(f->t, T_BURST + 60, 620));                    /* plane swings upright */
    float sway = smooth(ramp(f->t, T_RISE + 250, 500)) * (1.0f - f->exit); /* gyroscope float      */
    float w    = (f->t - T_RISE) * 0.0034f;

    float size = lerp(lerp(SIZE_BURST, SIZE_EMBLEM, rise), VORTEX_HOME_RING_SIZE, f->exit);
    float cx   = lerp(CX, VORTEX_HOME_RING_CX, f->exit);
    float cy   = lerp(lerp(CY_VORTEX, CY_EMBLEM, rise), VORTEX_HOME_RING_CY, f->exit);
    cam_t cam  = make_cam(lerp(0.42f, TAU / 4.0f, face) + 0.42f * sway * sinf(w),
                          0.62f * sway * cosf(w * 0.83f),
                          lerp(0.20f, 0.0f, face), cx, cy);

    build_vortex(f, &cam);
    build_burst(f, &cam);
    build_ring(f, &cam, size);
    build_orbiter(f, cx, cy, size);
    build_title(f);

    refresh_tiles(f, obj, cx, cy);
}

/* ── Drawing: light is added to what is already there ────────────────────── */

static inline void add_px(lv_color_t *px, uint32_t r, uint32_t g, uint32_t b)
{
#if LV_COLOR_16_SWAP
    uint32_t v = __builtin_bswap16(px->full);
#else
    uint32_t v = px->full;
#endif
    r = LV_MIN((v >> 11) + (r >> 3), 31u);
    g = LV_MIN(((v >> 5) & 63u) + (g >> 2), 63u);
    b = LV_MIN((v & 31u) + (b >> 3), 31u);
    v = (r << 11) | (g << 5) | b;
#if LV_COLOR_16_SWAP
    v = __builtin_bswap16((uint16_t)v);
#endif
    px->full = (uint16_t)v;
}

typedef struct { lv_color_t *buf; lv_coord_t stride; const lv_area_t *origin, *clip; } target_t;

static inline lv_color_t *px_at(const target_t *d, int x, int y)
{
    return d->buf + (y - d->origin->y1) * d->stride + (x - d->origin->x1);
}

/* Anti-aliased line: walk the longer axis, spread coverage over the shorter one */
static void draw_stroke(const target_t *d, const stroke_t *s)
{
    bool  steep = fabsf(s->y1 - s->y0) > fabsf(s->x1 - s->x0);
    float a0 = steep ? s->y0 : s->x0, b0 = steep ? s->x0 : s->y0;
    float a1 = steep ? s->y1 : s->x1, b1 = steep ? s->x1 : s->y1;
    if (a0 > a1) { float q = a0; a0 = a1; a1 = q; q = b0; b0 = b1; b1 = q; }
    if (a1 - a0 < 1.2f) { a0 -= 0.6f; a1 += 0.6f; }     /* never thinner than a dot */

    int amin = steep ? d->clip->y1 : d->clip->x1, amax = steep ? d->clip->y2 : d->clip->x2;
    int bmin = steep ? d->clip->x1 : d->clip->y1, bmax = steep ? d->clip->x2 : d->clip->y2;
    float slope = (b1 - b0) / (a1 - a0);
    float norm  = 1.0f / sqrtf(1.0f + slope * slope);
    float half  = (s->hw + 0.5f) / norm;

    int from = LV_MAX((int)floorf(a0), amin), to = LV_MIN((int)floorf(a1), amax);
    for (int a = from; a <= to; a++) {
        float ends = LV_MIN(1.0f, a + 1 - a0) * LV_MIN(1.0f, a1 - a);
        if (ends <= 0.0f) continue;
        float bc = b0 + (LV_CLAMP(a0, a + 0.5f, a1) - a0) * slope;
        int   lo = LV_MAX((int)floorf(bc - half), bmin), hi = LV_MIN((int)floorf(bc + half), bmax);
        for (int b = lo; b <= hi; b++) {
            float cov = s->hw + 0.5f - fabsf(b + 0.5f - bc) * norm;
            if (cov <= 0.0f) continue;
            uint32_t m = (uint32_t)(LV_MIN(cov, 1.0f) * ends * 256.0f);
            add_px(steep ? px_at(d, b, a) : px_at(d, a, b), (s->c.r * m) >> 8, (s->c.g * m) >> 8, (s->c.b * m) >> 8);
        }
    }
}

static void draw_glow(const target_t *d, const glow_t *g)
{
    /* Ordered dither hides RGB565 banding in the soft falloff */
    static const uint8_t bayer[4][4] = { { 0, 4, 1, 5 }, { 6, 2, 7, 3 }, { 1, 5, 0, 4 }, { 7, 3, 6, 2 } };
    int y0 = LV_MAX((int)floorf(g->y - g->r), d->clip->y1), y1 = LV_MIN((int)ceilf(g->y + g->r), d->clip->y2);
    int32_t cr = g->c.r, cg = g->c.g, cb = g->c.b;
    float   inv = 32768.0f / (g->r * g->r);
    for (int y = y0; y <= y1; y++) {
        float dy = y + 0.5f - g->y, w2 = g->r * g->r - dy * dy;
        if (w2 <= 0.0f) continue;
        float w  = sqrtf(w2);
        int   x0 = LV_MAX((int)floorf(g->x - w), d->clip->x1), x1 = LV_MIN((int)ceilf(g->x + w), d->clip->x2);
        if (x0 > x1) continue;
        lv_color_t *px = px_at(d, x0, y);
        if (g->solid) {
            for (int x = x0; x <= x1; x++, px++) {
                float dx = x + 0.5f - g->x;
                int32_t m = (int32_t)(clamp01(g->r + 0.5f - sqrtf(dx * dx + dy * dy)) * 256.0f);
                if (m) add_px(px, (cr * m) >> 8, (cg * m) >> 8, (cb * m) >> 8);
            }
            continue;
        }
        /* Falloff (1 - d^2/r^2)^2 in fixed point, stepped along the row */
        float   dx = x0 + 0.5f - g->x;
        int32_t q  = (int32_t)((w2 - dx * dx) * inv * 128.0f);      /* Q22 */
        int32_t dq = (int32_t)(-(2.0f * dx + 1.0f) * inv * 128.0f), ddq = (int32_t)(-2.0f * inv * 128.0f);
        const uint8_t *dither = bayer[y & 3];
        for (int x = x0; x <= x1; x++, px++, q += dq, dq += ddq) {
            if (q <= 0) continue;
            int32_t k = q >> 7, m = (k * k) >> 22;                  /* 0..256 */
            if (m) add_px(px, ((cr * m) >> 8) + dither[x & 3], ((cg * m) >> 8) + dither[x & 3] / 2, ((cb * m) >> 8) + dither[x & 3]);
        }
    }
}

/* The name is drawn in 4 px slices, so heat and glint move smoothly through letters */
static void draw_title(const fx_t *f, lv_draw_ctx_t *d, const target_t *tg)
{
    if (f->t < T_TITLE) return;
    const lv_area_t *clip = d->clip_area;
    float bx = beam_x(f, f->t), gone = ramp(f->exit, 0, 0.6f);
    float glint = f->t >= T_GLINT ? lerp(f->title_x[0] - 60.0f, f->title_x[TITLE_LEN] + 60.0f, (f->t - T_GLINT) / T_GLINT_DUR)
                                  : -1000.0f;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = &vx_font_display_28;
    dsc.opa  = (lv_opa_t)(255.0f * (1.0f - gone));

    if (clip->y1 <= RULE_Y && clip->y2 >= TITLE_Y && dsc.opa > LV_OPA_MIN) {
        int  n = 0;
        bool settled = f->t > T_TITLE + T_TITLE_DUR + 420.0f && (f->t < T_GLINT || f->t > T_GLINT + T_GLINT_DUR);
        dsc.color = lv_color_make(WHITE.r, WHITE.g, WHITE.b);
        for (int i = 0; settled && i < TITLE_LEN; i++) {
            lv_point_t pos = { f->title_x[i], TITLE_Y };
            if (TITLE[i] != ' ') lv_draw_letter(d, &dsc, &pos, (uint32_t)TITLE[i]);
        }
        for (int x = f->title_x[0]; !settled && x < f->title_x[TITLE_LEN] && x < bx; x += 4) {
            lv_area_t slice = { x, clip->y1, x + 3, clip->y2 };
            if (!_lv_area_intersect(&slice, &slice, clip)) continue;
            float age  = f->t - (T_TITLE + T_TITLE_DUR * (x - beam_x(f, T_TITLE)) / (beam_x(f, T_TITLE + T_TITLE_DUR) - beam_x(f, T_TITLE)));
            float heat = expf(-age / 130.0f), g = fabsf(x - glint) / 26.0f;
            rgb_t c = mix_rgb(WHITE, AMBER, LV_MAX(heat, clamp01(1.0f - g)));
            if (g < 0.35f) c = (rgb_t){ 255, 255, 255 };
            dsc.color = lv_color_make(c.r, c.g, c.b);
            d->clip_area = &slice;
            while (n > 0 && f->title_x[n] > x) n--;
            while (n + 1 < TITLE_LEN && f->title_x[n + 1] <= x) n++;
            for (int i = LV_MAX(n - 1, 0); i <= LV_MIN(n + 1, TITLE_LEN - 1); i++) {
                lv_point_t pos = { f->title_x[i], TITLE_Y };
                if (TITLE[i] != ' ') lv_draw_letter(d, &dsc, &pos, (uint32_t)TITLE[i]);
            }
        }
        d->clip_area = clip;
    }

    /* Underline: amber, fading towards both ends */
    float w = (f->title_x[TITLE_LEN] - f->title_x[0]) / 2.0f + 6.0f;
    for (int y = LV_MAX(RULE_Y, clip->y1); y <= LV_MIN(RULE_Y + 1, clip->y2); y++) {
        for (int x = LV_MAX((int)(CX - w), clip->x1); x <= LV_MIN((int)LV_MIN(CX + w, bx), clip->x2); x++) {
            float m = fabsf(x - CX) / w;
            rgb_t c = scale_rgb(AMBER, (1.0f - m * m) * (1.0f - gone));
            add_px(px_at(tg, x, y), c.r, c.g, c.b);
        }
    }

    /* Tagline: fades in while its letters close up */
    float k = ease_out(ramp(f->t, T_TITLE + 330, 560));
    if (k > 0.0f && clip->y1 <= SUB_Y + 17 && clip->y2 >= SUB_Y) {
        const lv_font_t *font = &vx_font_label_13;
        float space = 1.5f + 4.0f * (1.0f - k), total = -space;
        for (const char *p = SUB; *p; p++) total += lv_font_get_glyph_width(font, (uint32_t)*p, 0) + space;
        float x = CX - total / 2.0f;
        dsc.font  = font;
        dsc.color = lv_color_make(152, 152, 152);
        dsc.opa   = (lv_opa_t)(255.0f * k * (1.0f - gone));
        for (const char *p = SUB; *p && dsc.opa > LV_OPA_MIN; p++) {
            lv_point_t pos = { (lv_coord_t)lroundf(x), SUB_Y };
            if (*p != ' ') lv_draw_letter(d, &dsc, &pos, (uint32_t)*p);
            x += lv_font_get_glyph_width(font, (uint32_t)*p, 0) + space;
        }
    }
}

static void fx_event(lv_event_t *e)
{
    fx_t *f = lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE) {
        heap_caps_free(f);
        return;
    }
    if (lv_event_get_code(e) == LV_EVENT_COVER_CHECK) {
        /* Opaque: LVGL need not draw what is below, nor its slow background fill */
        ((lv_cover_check_info_t *)lv_event_get_param(e))->res = LV_COVER_RES_COVER;
        return;
    }
    lv_draw_ctx_t *d = lv_event_get_draw_ctx(e);
    target_t tg = { d->buf, lv_area_get_width(d->buf_area), d->buf_area, d->clip_area };

    for (int y = tg.clip->y1; y <= tg.clip->y2; y++) {
        memset(px_at(&tg, tg.clip->x1, y), 0, lv_area_get_width(tg.clip) * sizeof(lv_color_t));
    }

    for (int i = 0; i < f->glow_cnt; i++) {
        if (!f->glows[i].solid) draw_glow(&tg, &f->glows[i]);
    }
    for (int i = 0; i < f->stroke_cnt; i++) {
        const stroke_t *s = &f->strokes[i];
        if (s->by1 < tg.clip->y1 || s->by0 > tg.clip->y2 || s->bx1 < tg.clip->x1 || s->bx0 > tg.clip->x2) continue;
        draw_stroke(&tg, s);
    }
    for (int i = 0; i < f->glow_cnt; i++) {
        if (f->glows[i].solid) draw_glow(&tg, &f->glows[i]);
    }
    draw_title(f, d, &tg);
}

/* ── Set-up ──────────────────────────────────────────────────────────────── */

lv_obj_t *vortex_boot_fx_create(lv_obj_t *parent)
{
    fx_t *f = heap_caps_calloc_prefer(1, sizeof(*f), 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!f) return NULL;

    for (int i = 0; i <= SIN_N; i++) f->sine[i] = sinf(i * TAU / SIN_N);
    s_sin = f->sine;
    for (int i = 0; i <= LUT; i++) {
        f->fall[i] = powf(1.0f - (float)i / LUT, 0.62f) + 0.012f;
        f->wind[i] = -1.9f * logf(f->fall[i]);
    }

    s_seed = 20u;
    for (int i = 0; i < STREAKS; i++) {
        streak_t *p = &f->streaks[i];
        p->r0     = rnd(75, 172);
        p->a0     = (i % 3) * TAU / 3.0f + rnd(-0.55f, 0.55f);  /* three spiral arms */
        p->dur    = rnd(780, 980);
        p->delay  = lerp(-520.0f, T_BURST - 60.0f - p->dur, (float)i / STREAKS);
        p->bright = rnd(0.45f, 1.0f);
        p->amber  = i % 4 == 0;
    }
    for (int i = 0; i < SPARKS; i++) {
        f->sparks[i] = (spark_t){ rnd(0, TAU), rnd(70, 215), rnd(-0.15f, 0.55f), rnd(380, 720) };
    }
    for (int i = 0; i < BEAM_SPARKS; i++) {
        f->beam[i] = (spark_t){ rnd(-75, 35), rnd(-85, -10), 0, rnd(260, 480) };
    }
    int x = 0;
    for (int i = 0; i < TITLE_LEN; i++) {
        f->title_x[i] = (int16_t)x;
        x += (TITLE[i] == ' ' ? 9 : lv_font_get_glyph_width(&vx_font_display_28, (uint32_t)TITLE[i], 0)) + TITLE_SPACE;
    }
    f->title_x[TITLE_LEN] = (int16_t)(x - TITLE_SPACE);
    int left = (SCR_W - f->title_x[TITLE_LEN]) / 2;
    for (int i = 0; i <= TITLE_LEN; i++) f->title_x[i] += (int16_t)left;

    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, SCR_W, SCR_H);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(obj, f);
    lv_obj_add_event_cb(obj, fx_event, LV_EVENT_DRAW_MAIN, f);
    lv_obj_add_event_cb(obj, fx_event, LV_EVENT_COVER_CHECK, f);
    lv_obj_add_event_cb(obj, fx_event, LV_EVENT_DELETE, f);
    return obj;
}
