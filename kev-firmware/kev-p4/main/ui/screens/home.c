/* Home screen: the entry point of the robot UI.
 *
 * Background: halftone dots around a pill, plus a pulsing inside stroke
 * on the pill edge. FOUR corner tiles (pill_r x pill_r, A8 alpha) are
 * rendered directly into PSRAM every strobe tick: inside each tile
 * balls grow radially from the pill's corner arc (smallest at the pill
 * edge) toward the screen corner (largest at 0,0); the area inside the
 * pill arc stays dot-free, and a quarter annulus just inside the arc
 * carries the pill stroke for that corner. Every corner is the same
 * pattern rotated 90/180/270 degrees - instead of rotate-copying one
 * master (which cost ~10 ms/frame in strided PSRAM traffic), each
 * corner is drawn in place with rotated dot centers and arc center;
 * the rasterizers are pure distance functions, so this is pixel-exact
 * with the old rotate. The ring's straight segments along the screen
 * edges (between the corner arcs) go into small strip textures.
 * Everything is an A8 alpha plane (1 byte/px) painted in the theme
 * accent color at blend time; LVGL renders only the static scene
 * (theme background), the compositor blends over the pristine snapshot
 * in hardware. The tiles are re-rendered every strobe tick (ball radius
 * pulses; the stroke stays a static 24px); each re-render bumps the
 * compositor generation and the next flip carries it.
 * All colors come from the theme (ui_theme.h). */

#include "home.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "sdkconfig.h"

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "comp.h"
#include "app.h"

#include <stdio.h>

#include "display_config.h"

/* Background definition. pill_r doubles as the corner tile size and is
 * the pill's corner radius (200 < half-height 240: true rounded rect,
 * so all four screen edges carry straight stroke segments). */
static const ui_home_halftone_t BG_DEF = {
    .ball_max = 20,
    .spacing = 12,
    .ofs_x = 0,
    .ofs_y = 0,
    .pill_r = 240,
    .r_scale = 1.0f,
};

/* strobe: re-render the tile every frame, pulsing the ball radius.
 * 60 Hz target: gen (~3 ms) + 6 blocking PPA blends (~7 ms, the wait
 * sleeps) < the 16.6 ms frame budget. */
#define STROBE_PERIOD_MS  16   /* ~60 Hz re-render */
#define STROBE_RATE_HZ    0.8f /* pulse frequency */
#define STROBE_K_MIN      0.1f /* radius scale range */
#define STROBE_K_MAX      1.0f

/* Pill inside stroke: static 24px (does not pulse with the dots). */
#define RING_BASE      24
#define RING_TEX_BAND  (RING_BASE + 2) /* strip thickness incl. AA ramp */

static lv_obj_t *s_scr;
static int s_cobj[4] = {-1, -1, -1, -1}; /* compositor ids: TL TR BR BL */
static int s_ring_id[4] = {-1, -1, -1, -1}; /* strips: top bottom L R */
static uint8_t *s_tile_buf[4];           /* A8 corner tiles: TL TR BR BL */
static uint8_t *s_ring_tex[4];           /* ring strip textures */
static int32_t *s_span_lo[4];            /* per-corner drawable span start */
static int32_t *s_span_len[4];           /* per-corner drawable span length */
static int s_buf_tile;                   /* tile size the buffers hold */

#if CONFIG_P4_DEBUG_DIAG
/* gen phase profiler (1 Hz, removed after tuning) */
static uint32_t s_gen_clear_us, s_gen_dots_us, s_gen_ring_us;
static int s_gen_frames;
#endif

static float clamp01f(float v)
{
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

/* One antialiased ball into an A8 alpha-plane buffer (1 byte/px). */
static void halftone_ball(uint8_t *buf, int w, int h, int gx, int gy, float r)
{
    int ri = (int)(r + 1.0f);
    int x0 = gx - ri;
    int y0 = gy - ri;
    int x1 = gx + ri;
    int y1 = gy + ri;
    if (x0 >= w || y0 >= h || x1 < 0 || y1 < 0) {
        return;
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= w ? w - 1 : x1;
    y1 = y1 >= h ? h - 1 : y1;

    const float rcx = (float)gx + 0.5f;
    const float rcy = (float)gy + 0.5f;
    for (int y = y0; y <= y1; y++) {
        uint8_t *row = buf + (size_t)y * w;
        const float dy = (float)y + 0.5f - rcy;
        for (int x = x0; x <= x1; x++) {
            const float dx = (float)x + 0.5f - rcx;
            float cov = r + 0.5f - sqrtf(dx * dx + dy * dy);
            cov = cov < 0 ? 0 : (cov > 1 ? 1 : cov);
            row[x] = (uint8_t)(cov * 255.0f); /* alpha only; PPA paints
                                                 the theme color */
        }
    }
}

/* Per-corner drawable span tables: for corner q, the pixel range
 * [lo, lo+len) of each row lying outside the pill disk (radius t,
 * centered on the tile edge). Dots and the ring band live only there,
 * so clearing those spans each re-render erases all stale content
 * without a full-tile memset. sx/sy: +1 = arc center on the high edge
 * (t), -1 = low edge (0); q: 0=TL 1=TR 2=BR 3=BL. */
static void span_table(int q, int t, int32_t *lo, int32_t *len)
{
    const int sx = (q == 0 || q == 3) ? 1 : -1;
    const int sy = (q < 2) ? 1 : -1;
    for (int y = 0; y < t; y++) {
        const float cy = (float)y + 0.5f - (sy > 0 ? (float)t : 0.0f);
        const float s_out = sqrtf((float)t * (float)t - cy * cy);
        int l, n;
        if (sx > 0) { /* center on the right edge: span [0, lim) */
            l = 0;
            n = (int)ceilf((float)t - 0.5f - s_out);
        } else {      /* center on the left edge: span [lo, t) */
            l = (int)ceilf(s_out - 0.5f);
            n = t - l;
        }
        if (l < 0) {
            n += l;
            l = 0;
        }
        if (n < 0) {
            n = 0;
        }
        if (l + n > t) {
            n = t - l;
        }
        lo[y] = l;
        len[y] = n;
    }
}

/* Quarter annulus of the pill inside stroke for one corner tile. The
 * arc center sits on the tile edge at (sx>0 ? t : 0, sy>0 ? t : 0);
 * the stroke hugs the pill edge from the inside (distance in [t-w, t]),
 * 1px AA ramps on both ends. sx/sy: +1 = center on the high edge,
 * -1 = low edge. Pixel-exact mirror of the old master-only version. */
static void ring_draw_corner(uint8_t *buf, int t, float w, int sx, int sy)
{
    const float rin = (float)t - w;
    const float cx = sx > 0 ? (float)t : 0.0f;
    const float cy0 = sy > 0 ? (float)t : 0.0f;
    for (int y = 0; y < t; y++) {
        const float dy = (float)y + 0.5f - cy0;
        const float dy2 = dy * dy;
        if (dy2 >= (float)t * (float)t) {
            continue;
        }
        uint8_t *row = buf + (size_t)y * t;
        const float s_out = sqrtf((float)t * (float)t - dy2);
        const bool inner = rin * rin > dy2;
        const float s_in = inner ? sqrtf(rin * rin - dy2) : 0.0f;

        /* continuous band bounds on this row */
        float lo_f, hi_f;
        if (sx > 0) { /* center on the right edge: band on the left */
            lo_f = cx - 0.5f - s_out;
            hi_f = inner ? cx - 0.5f - s_in : (float)t;
        } else {      /* center on the left edge: band on the right */
            lo_f = inner ? cx + 0.5f + s_in : 0.0f;
            hi_f = cx + 0.5f + s_out;
        }
        int x0 = (int)ceilf(lo_f);
        int x1 = (int)floorf(hi_f);
        if (x0 < 0) {
            x0 = 0;
        }
        if (x1 > t - 1) {
            x1 = t - 1;
        }

        /* outer AA pixel (d just above the pill edge) */
        const int xo = sx > 0 ? x0 - 1 : x1 + 1;
        if (xo >= 0 && xo < t) {
            const float dx = (float)xo + 0.5f - cx;
            const float d = sqrtf(dx * dx + dy2);
            row[xo] = (uint8_t)(255.0f * clamp01f((float)t + 0.5f - d));
        }
        /* inner AA pixel (d just inside the inner stroke edge) */
        if (inner) {
            const int xi = sx > 0 ? x1 + 1 : x0 - 1;
            if (xi >= 0 && xi < t) {
                const float dx = (float)xi + 0.5f - cx;
                const float d = sqrtf(dx * dx + dy2);
                row[xi] = (uint8_t)(255.0f * clamp01f(d - rin + 0.5f));
            }
        }
        /* solid band */
        for (int x = x0; x <= x1; x++) {
            row[x] = 255;
        }
    }
}

/* Ring straight segment: the stroke along a screen edge between the
 * corner arcs. axis 0 = horizontal edge (top/bottom: stroke-normal is
 * vertical, alpha uniform per row); axis 1 = vertical edge (left/right:
 * alpha uniform per column). Half-coverage at the screen edge, AA at
 * the inner edge. from_lo: stroke starts at the low-coordinate edge. */
static void ring_strip_fill(uint8_t *tex, int wt, int ht, int axis,
                            bool from_lo, float w)
{
    memset(tex, 0, (size_t)wt * ht);
    if (axis == 0) {
        for (int i = 0; i < ht; i++) {
            const float d_in = from_lo ? (float)i + 0.5f
                                       : (float)ht - 0.5f - (float)i;
            const float cov = fminf(clamp01f(d_in + 0.5f),
                                    clamp01f(w - d_in + 0.5f));
            if (cov <= 0) {
                continue;
            }
            memset(tex + (size_t)i * wt, (uint8_t)(255.0f * cov),
                   (size_t)wt);
        }
    } else {
        for (int j = 0; j < wt; j++) {
            const float d_in = from_lo ? (float)j + 0.5f
                                       : (float)wt - 0.5f - (float)j;
            const float cov = fminf(clamp01f(d_in + 0.5f),
                                    clamp01f(w - d_in + 0.5f));
            if (cov <= 0) {
                continue;
            }
            const uint8_t a = (uint8_t)(255.0f * cov);
            for (int i = 0; i < ht; i++) {
                tex[(size_t)i * wt + j] = a;
            }
        }
    }
}

/* Render the master tile, rotate-copy it and hand the four oriented
 * tiles plus the two ring strips to the PPA compositor (LVGL draws
 * nothing here: the screen is static from its point of view, the
 * compositor blends the tiles). */
static void halftone_apply(const ui_home_halftone_t *cfg)
{
    if (cfg->ball_max == 0 || cfg->ball_max / 2.0f * cfg->r_scale <= 0) {
        return;
    }
    const int tile = (int)cfg->pill_r;
    const size_t n = (size_t)tile * tile; /* A8: 1 byte/px */
    if (tile <= 0 || tile > DISPLAY_H_RES / 2) {
        return;
    }

    const float ring_w = (float)RING_BASE;
    const int strip_w = DISPLAY_H_RES - 2 * tile; /* between corner arcs */
    const int strip_h = DISPLAY_V_RES - 2 * tile; /* between corner arcs */
    /* at r = half-height (stadium pill) the vertical edges lose their
     * straight segments entirely - only allocate/register what exists */
    const bool hstrip = strip_w > 0;
    const bool vstrip = strip_h > 0;
    const size_t hstrip_n = (size_t)strip_w * RING_TEX_BAND;
    const size_t vstrip_n = (size_t)RING_TEX_BAND * strip_h;

    /* (re)allocate all buffers + precompute the row limits */
    bool realloced = false;
    if (!s_tile_buf[0] || s_buf_tile != tile) {
        realloced = true;
        for (int i = 0; i < 4; i++) {
            free(s_tile_buf[i]);
            s_tile_buf[i] = NULL;
        }
        for (int i = 0; i < 4; i++) {
            free(s_ring_tex[i]);
            s_ring_tex[i] = NULL;
        }
        for (int i = 0; i < 4; i++) {
            free(s_span_lo[i]);
            free(s_span_len[i]);
            s_span_lo[i] = NULL;
            s_span_len[i] = NULL;
        }
        for (int i = 0; i < 4; i++) {
            s_tile_buf[i] = malloc(n);
        }
        /* strips: 0 = top, 1 = bottom (horizontal edges),
         *         2 = left, 3 = right (vertical edges) */
        if (hstrip) {
            s_ring_tex[0] = malloc(hstrip_n);
            s_ring_tex[1] = malloc(hstrip_n);
        }
        if (vstrip) {
            s_ring_tex[2] = malloc(vstrip_n);
            s_ring_tex[3] = malloc(vstrip_n);
        }
        for (int i = 0; i < 4; i++) {
            s_span_lo[i] = malloc(tile * sizeof(int32_t));
            s_span_len[i] = malloc(tile * sizeof(int32_t));
        }
        if (!s_tile_buf[0] || !s_tile_buf[1] || !s_tile_buf[2] ||
            !s_tile_buf[3] || !s_span_lo[0] || !s_span_lo[1] ||
            !s_span_lo[2] || !s_span_lo[3] || !s_span_len[0] ||
            !s_span_len[1] || !s_span_len[2] || !s_span_len[3] ||
            (hstrip && (!s_ring_tex[0] || !s_ring_tex[1])) ||
            (vstrip && (!s_ring_tex[2] || !s_ring_tex[3]))) {
            return;
        }
        /* fresh heap blocks carry stale data: zero everything once;
         * the per-frame span clears below maintain it from here on */
        for (int i = 0; i < 4; i++) {
            memset(s_tile_buf[i], 0, n);
            span_table(i, tile, s_span_lo[i], s_span_len[i]);
        }
        s_buf_tile = tile;
    }

    uint8_t **const tiles = s_tile_buf;
#if CONFIG_P4_DEBUG_DIAG
    const int64_t t_clear = esp_timer_get_time();
#endif

    /* clear the drawable span of every row in every corner (dots + ring
     * band live only there; everything else stayed zero from the
     * previous render) */
    for (int q = 0; q < 4; q++) {
        for (int y = 0; y < tile; y++) {
            memset(tiles[q] + (size_t)y * tile + s_span_lo[q][y], 0,
                   (size_t)s_span_len[q][y]);
        }
    }
#if CONFIG_P4_DEBUG_DIAG
    const int64_t t_dots = esp_timer_get_time();
#endif

    const int cell = (int)(cfg->ball_max + cfg->spacing);
    const float dmin = (float)tile;      /* arc - dot-free inside     */
    const float dmax = 1.4142f * (float)tile; /* screen corner 0,0    */
    const float rmax = (float)cfg->ball_max / 2.0f * cfg->r_scale;

    /* grid points: ball centers, phase-shifted by the alignment offset;
     * iterate one cell beyond each edge so straddling dots are drawn.
     * Each ball goes into all four tiles at its rotated center (the
     * same 90/180/270 mapping the old rotate-copy produced). */
    for (int gy = (int)cfg->ofs_y + cell / 2 - cell;
         gy < tile + cell; gy += cell) {
        if (gy < 0) {
            continue;
        }
        for (int gx = (int)cfg->ofs_x + cell / 2 - cell;
             gx < tile + cell; gx += cell) {
            if (gx < 0) {
                continue;
            }
            /* radial falloff from the pill arc to the screen corner */
            const float d = sqrtf((float)(gx - tile) * (gx - tile) +
                                  (float)(gy - tile) * (gy - tile));
            if (d <= dmin) {
                continue; /* inside the pill: dot-free */
            }
            const float ts = (d - dmin) / (dmax - dmin);
            const float r = rmax * (0.15f + 0.85f * ts);
            if (r < 0.75f) {
                continue; /* subpixel: the ring AA covers this zone */
            }
            halftone_ball(tiles[0], tile, tile, gx, gy, r);            /* TL  */
            halftone_ball(tiles[1], tile, tile, tile - 1 - gy, gx, r); /* TR  */
            halftone_ball(tiles[2], tile, tile,
                          tile - 1 - gx, tile - 1 - gy, r);            /* BR  */
            halftone_ball(tiles[3], tile, tile, gy, tile - 1 - gx, r); /* BL  */
        }
    }
#if CONFIG_P4_DEBUG_DIAG
    const int64_t t_ring = esp_timer_get_time();
#endif

    /* quarter annulus per corner (arc center on the pill corner edge) */
    ring_draw_corner(tiles[0], tile, ring_w, 1, 1);  /* TL: (t, t) */
    ring_draw_corner(tiles[1], tile, ring_w, -1, 1); /* TR: (0, t) */
    ring_draw_corner(tiles[2], tile, ring_w, -1, -1);/* BR: (0, 0) */
    ring_draw_corner(tiles[3], tile, ring_w, 1, -1); /* BL: (t, 0) */
#if CONFIG_P4_DEBUG_DIAG
    const int64_t t_end = esp_timer_get_time();
    s_gen_clear_us += t_dots - t_clear;
    s_gen_dots_us += t_ring - t_dots;
    s_gen_ring_us += t_end - t_ring;
    if (++s_gen_frames >= 60) {
        printf("gen: clear %ldus, dots %ldus, ring %ldus\n",
               (long)(s_gen_clear_us / s_gen_frames),
               (long)(s_gen_dots_us / s_gen_frames),
               (long)(s_gen_ring_us / s_gen_frames));
        s_gen_clear_us = s_gen_dots_us = s_gen_ring_us = 0;
        s_gen_frames = 0;
    }
#endif

    /* ring strips: straight segments along the screen edges that have
     * them (r < half-height: all four edges; r = half-height: only
     * top/bottom - the corner half-circles cover the vertical edges).
     * The stroke is static: fill only at registration / realloc. */
    if (realloced) {
        if (hstrip) {
            ring_strip_fill(s_ring_tex[0], strip_w, RING_TEX_BAND, 0, true,
                            ring_w);
            ring_strip_fill(s_ring_tex[1], strip_w, RING_TEX_BAND, 0, false,
                            ring_w);
        }
        if (vstrip) {
            ring_strip_fill(s_ring_tex[2], RING_TEX_BAND, strip_h, 1, true,
                            ring_w);
            ring_strip_fill(s_ring_tex[3], RING_TEX_BAND, strip_h, 1, false,
                            ring_w);
        }
    }

    /* hand everything to the compositor */
    for (int i = 0; i < 4; i++) {
        if (s_cobj[i] < 0) {
            s_cobj[i] = comp_obj_add_a8(s_tile_buf[i], tile, tile,
                                        i == 1 || i == 2 ?
                                            DISPLAY_H_RES - tile : 0,
                                        i >= 2 ? DISPLAY_V_RES - tile : 0,
                                        (UI_COL_ACCENT >> 16) & 0xFF,
                                        (UI_COL_ACCENT >> 8) & 0xFF,
                                        UI_COL_ACCENT & 0xFF);
        } else {
            comp_obj_set_tex(s_cobj[i], s_tile_buf[i], tile, tile);
        }
    }
    for (int i = 0; i < 4; i++) {
        if (i < 2 && !hstrip) {
            continue;
        }
        if (i >= 2 && !vstrip) {
            continue;
        }
        int x, y, w, h;
        if (i < 2) { /* top / bottom */
            x = tile;
            y = i == 0 ? 0 : DISPLAY_V_RES - RING_TEX_BAND;
            w = strip_w;
            h = RING_TEX_BAND;
        } else {     /* left / right */
            x = i == 2 ? 0 : DISPLAY_H_RES - RING_TEX_BAND;
            y = tile;
            w = RING_TEX_BAND;
            h = strip_h;
        }
        if (s_ring_id[i] < 0) {
            s_ring_id[i] = comp_obj_add_a8(s_ring_tex[i], w, h, x, y,
                                           (UI_COL_ACCENT >> 16) & 0xFF,
                                           (UI_COL_ACCENT >> 8) & 0xFF,
                                           UI_COL_ACCENT & 0xFF);
        } else if (realloced) {
            comp_obj_set_tex(s_ring_id[i], s_ring_tex[i], w, h);
        }
    }
}

/* ---------------------------------------------------------- strobe --- */

static lv_timer_t *s_strobe;

/* TEMPORARY home->apps test entry (see the button in ui_home_load) */
static void open_apps_cb(lv_event_t *e)
{
    (void)e;
    ui_app_open_index(0);
}

static void strobe_tick(lv_timer_t *timer)
{
    const uint32_t ms = lv_tick_get();
    /* full sine pulse: 0 at minimum, 1 at the top */
    const float ph = (float)(ms % (uint32_t)(1000.0f / STROBE_RATE_HZ)) /
                     (1000.0f / STROBE_RATE_HZ);
    const float k = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * ph);
    ui_home_halftone_t cfg = BG_DEF;
    cfg.r_scale = STROBE_K_MIN +
                  (STROBE_K_MAX - STROBE_K_MIN) * k;
    halftone_apply(&cfg);
}

void ui_home_strobe(bool on)
{
    if (on && !s_strobe) {
        s_strobe = lv_timer_create(strobe_tick, STROBE_PERIOD_MS, NULL);
    } else if (!on && s_strobe) {
        lv_timer_delete(s_strobe);
        s_strobe = NULL;
    }
}

/* ------------------------------------------------------------ load --- */

/* Scene visibility + return-to-home: the compositor only paints objects
 * that are visible, so leaving home must hide the corner tiles and the
 * ring strips (otherwise the scene switch's forced repaint would draw
 * them over the next screen). Showing them again marks them for repaint,
 * because the scene switch wiped both framebuffers to the pristine
 * snapshot (which contains no object content). */
void ui_home_show(bool on)
{
    for (int i = 0; i < 4; i++) {
        if (s_cobj[i] >= 0) {
            comp_obj_set_visible(s_cobj[i], on);
        }
        if (s_ring_id[i] >= 0) {
            comp_obj_set_visible(s_ring_id[i], on);
        }
    }
}

void ui_home_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        /* full-screen fixed: no scrolling, no scrollbars */
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);

        /* TEMPORARY: test entry into the tab screens (bottom-right
         * circle); replaced by real home navigation later */
        lv_obj_t *open = lv_button_create(s_scr);
        lv_obj_remove_style_all(open);
        lv_obj_set_size(open, 32, 32);
        lv_obj_set_pos(open, DISPLAY_H_RES - 36, DISPLAY_V_RES - 36);
        lv_obj_set_style_radius(open, UI_SHAPE_FULL, 0);
        lv_obj_set_style_bg_opa(open, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(open, 0, 0);
        lv_obj_set_style_shadow_width(open, 0, 0);
        lv_obj_set_style_bg_color(open,
            lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
        lv_obj_set_style_bg_color(open,
            lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
        lv_obj_add_event_cb(open, open_apps_cb, LV_EVENT_CLICKED, NULL);
        ui_icon_create(open, UI_ICON_APPS, UI_ICON_FONT,
                       UI_COL_ON_SURFACE_VARIANT);
    }
    lv_screen_load(s_scr);

    halftone_apply(&BG_DEF);
    ui_home_strobe(true);
}
