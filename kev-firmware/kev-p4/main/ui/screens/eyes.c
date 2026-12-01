/* Robot eye expressions + gaze + idle life (port of
 * robot_eye_expressions_gaze.html).
 *
 * Geometry is 1:1 with the HTML prototype: the panel is 800x480 like
 * the SVG viewBox, eye home positions at cx=280/520, cy=240. Each eye
 * is a capsule (w x h, rx = min(w,h)/2) filled with the light accent;
 * a dark lid slab slides down from the top (height lid*h, edge tilted
 * by la degrees around the lid line) and a dark cheek circle
 * (r = CHEEK_R) rises from the bottom (center at y0 + h + r - ch*h);
 * both are clipped to the capsule, exactly like the SVG clipPath.
 *
 * GAZE: the prototype's look() applied on top of every expression:
 *   dx += gx*60, dy += gy*38, w *= 1 - 0.1*|gx|
 * where (gx,gy) in [-1,1] comes from the touch point (normalized screen
 * position), exponentially smoothed with the prototype's 0.18 factor.
 * Sleeping scales the gaze by 0.12. The touch poll lives here so later
 * sources (movement detection) only need to replace touch_get_point().
 *
 * IDLE LIFE: the eyes are ALWAYS dynamic while awake - semi-random
 * blinks (2.5..6 s apart) and small random gaze saccades (1.2..3 s
 * apart) keep them feeling alive; a finger on the screen overrides the
 * saccade wander while it is down. They only come to a full rest in
 * sleep mode: ui_eyes_sleep(true) tweens them to the dead-center
 * closed pose (Blink shape, gaze-free) and stops all idle life; a Zzz
 * overlay floats next to them (screen dim/off and lvgl suspend live in
 * ui/screens/sleep.c).
 *
 * Each eye is ONE ARGB8888 compositor texture (256x352 canvas, straight
 * per-pixel alpha - the PPA blend premultiplies itself) rendered by the
 * CPU only while something moves. The eye is drawn at the CANVAS CENTER
 * and the compositor object position follows the eye (dx/gaze shift the
 * object, never the content), so nothing can ever clip and the two
 * eye canvases can never overlap each other (gaze is common-mode, the
 * widest built-in dx difference is 34px < 240px half-canvas). The
 * compositor blends only the capsule's content region, so transparent
 * margins never erase the ring/halftone underneath. Registered after
 * the home objects, so the eyes composite on top of the pill.
 * Dark color = theme bg, light color = theme accent (never inline).
 * Tween + blink follow the HTML: 380ms ease-in-out, blink closes to
 * h=16 in 90ms and reopens in 140ms. */

#include "eyes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"

#include "lvgl.h"
#include "ui_theme.h"
#include "comp.h"
#include "touch.h"

#include "display_config.h"

#define EYE_CX_L     280
#define EYE_CX_R     520
#define EYE_CY       240
#define EYE_TEX_W    256
#define EYE_TEX_H    352
#define CHEEK_R      100.0f

#define TWEEN_MS     380
#define SLEEP_MS     450
#define BLINK_CLOSE_MS 90
#define BLINK_OPEN_MS  140
#define BLINK_H      16.0f

/* gaze model constants (robot_eye_expressions_gaze.html) */
#define GAZE_DX       60.0f   /* max horizontal eye offset at |gx| = 1  */
#define GAZE_DY       38.0f   /* max vertical eye offset at |gy| = 1    */
#define GAZE_NARROW   0.1f    /* capsule narrows 10% at |gx| = 1        */
#define GAZE_EASE     0.18f   /* exponential smoothing per 16ms tick    */
#define GAZE_EPS      0.002f  /* snap threshold (prototype's resting)   */

/* idle life */
#define BLINK_MIN_US  2500000  /* blink every 2.5..6 s                   */
#define BLINK_MAX_US  6000000
#define SAC_MIN_US    1200000  /* saccade every 1.2..3 s                 */
#define SAC_MAX_US    3000000
#define SAC_X_MAX     0.35f    /* saccade wander range (normalized)      */
#define SAC_Y_MAX     0.25f

/* Zzz overlay (Sleeping stage): three staggered Z glyphs, each a Z of
 * three thick rounded strokes rising, drifting right, shrinking and
 * fading on a loop. Canvas sits just above the closed-eye line, right
 * of the right eye; its content can never overlap the eye content
 * regions (the overlay repaint would erase eye pixels: the compositor
 * only repairs objects registered AFTER the repainted one, and the
 * eyes come first). While asleep the eyes render gaze-free dead
 * center (region x <= 574), so the Zs (x >= 589) never meet them. The
 * overlay paints only once the sleep tween is done - while it runs,
 * the eyes' tall regions sweep around. */
#define ZZZ_X        566      /* fixed canvas position on screen        */
#define ZZZ_Y        56
#define ZZZ_W        120
#define ZZZ_H        184
#define ZZZ_N        3        /* staggered Z glyphs                     */
#define ZZZ_DUR_US   2400000  /* one rise/fade cycle                    */
#define ZZZ_ZW       52.0f    /* glyph size                             */
#define ZZZ_ZH       62.0f
#define ZZZ_THICK    12.0f    /* stroke thickness                       */
#define ZZZ_RISE     78.0f    /* rise over one cycle                    */
#define ZZZ_DRIFT    20.0f    /* rightward drift over one cycle         */
#define ZZZ_X0       30.0f    /* glyph anchor in canvas coords          */
#define ZZZ_Y0       168.0f   /* (bottom-left of the Z at phase 0)      */

/* per-eye capsule parameters (rot stayed 0 for every expression in the
 * prototype, so it is dropped) */
typedef struct {
    float dx, dy;
    float w, h;
    float lid; /* 0..1: lid slab depth as a fraction of h */
    float la;  /* lid edge tilt, degrees */
    float ch;  /* 0..1: cheek circle rise as a fraction of h */
} eye_p_t;

static const eye_p_t D = { 0, 0, 88, 160, 0, 0, 0 };

/* [expression][eye]: 0 = left, 1 = right (right = mirrored la) */
static const eye_p_t EX[][2] = {
    /* Neutral   */ { D, D },
    /* Blink     */ { { 0, 0, 88, 16, 0, 0, 0 }, { 0, 0, 88, 16, 0, 0, 0 } },
    /* Happy     */ { { 0, -10, 88, 120, 0, 0, 0.5f },
                     { 0, -10, 88, 120, 0, 0, 0.5f } },
    /* Sad       */ { { 0, 10, 88, 150, 0.3f, -16, 0 },
                     { 0, 10, 88, 150, 0.3f, 16, 0 } },
    /* Angry     */ { { 0, 0, 88, 150, 0.3f, 18, 0 },
                     { 0, 0, 88, 150, 0.3f, -18, 0 } },
    /* Surprised */ { { 0, -8, 132, 178, 0, 0, 0 },
                     { 0, -8, 132, 178, 0, 0, 0 } },
    /* Sleepy    */ { { 0, 12, 88, 150, 0.55f, 0, 0 },
                     { 0, 12, 88, 150, 0.55f, 0, 0 } },
    /* Thinking  */ { { 34, -24, 88, 130, 0, 0, 0 },
                     { 0, 0, 88, 170, 0, 0, 0 } },
    /* Wink      */ { { 0, -10, 88, 120, 0, 0, 0.5f }, D },
    /* Listening */ { { 0, -4, 84, 180, 0, 0, 0 },
                     { 0, -4, 84, 180, 0, 0, 0 } },
    /* Look left */ { { -46, 0, 88, 160, 0, 0, 0 },
                     { -46, 0, 88, 160, 0, 0, 0 } },
    /* Suspicious*/ { D, { 0, 0, 88, 150, 0.4f, -4, 0 } },
    /* Sleeping  */ { { 0, 26, 104, 14, 0, 0, 0 },
                     { 0, 26, 104, 14, 0, 0, 0 } },
};

#define EX_N (sizeof(EX) / sizeof(EX[0]))
#define EX_BLINK    1
#define EX_SLEEPY   6

static lv_timer_t *s_tick;
static int s_cobj[2] = { -1, -1 };
static uint8_t *s_tex[2];              /* ARGB8888 canvases */
static eye_p_t s_cur[2];               /* live tween state (no gaze) */
static eye_p_t s_eff[2];               /* s_cur + gaze, what gets rendered */
static eye_p_t s_tgt[2];               /* expression we tween towards */
static eye_p_t s_saved[2];             /* target hidden by the blink */
static eye_p_t s_last[2];              /* last rendered params */
static int s_expr;                     /* current expression index */
static int64_t s_tween_t0;
static int s_tween_ms;
static bool s_tweening;
static int s_blink_stage;              /* 0 none, 1 closing, 2 opening */
static int64_t s_next_blink;
static int64_t s_next_sac;
static float s_sac_x, s_sac_y;         /* saccade wander target */
static bool s_sleeping;
static bool s_visible = true;          /* eyes shown (home screen)    */
static float s_goal_x, s_goal_y;       /* gaze target, [-1..1] */
static float s_gz_x, s_gz_y;           /* smoothed gaze */
static bool s_look_on;                 /* external gaze (tracking)    */
static float s_look_x, s_look_y;
static bool s_tired;                   /* sleep step 1: tired pose    */

/* Zzz overlay */
static uint8_t *s_ztex;
static int s_zobj = -1;
static bool s_zzz;                     /* overlay active (asleep)     */
static int64_t s_zzz_t0;
static bool s_zzz_bvalid;              /* last painted union bbox     */
static int s_zzz_bx0, s_zzz_by0, s_zzz_bx1, s_zzz_by1;

static float clamp01f(float v)
{
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

static bool same_p(const eye_p_t *a, const eye_p_t *b)
{
    return memcmp(a, b, sizeof(eye_p_t)) == 0;
}

/* Render one eye into its ARGB8888 canvas (straight alpha, BGRA byte
 * order like LV_COLOR_FORMAT_ARGB8888). The eye is drawn at the canvas
 * center; only pixels inside the capsule are touched. `prev` is the
 * previously rendered parameter set (NULL / w<=0 on the very first
 * render): only the union of the old and new capsule spans is cleared,
 * since a full-canvas memset over PSRAM (360 KB per eye per frame) was
 * the main cost of animating. Everything outside those spans was never
 * written (induction over renders: the union always covers the
 * previous capsule, the previous covers the one before, ...). */
static void eye_render(const eye_p_t *p, const eye_p_t *prev, uint8_t *tex)
{
    const float w = p->w;
    const float h = p->h;
    const float ex = EYE_TEX_W / 2.0f;
    const float ey = EYE_TEX_H / 2.0f;
    const bool horiz = w >= h;
    const float r = horiz ? h / 2.0f : w / 2.0f;
    const float ax = horiz ? (w - h) / 2.0f : (h - w) / 2.0f;
    const float y0 = ey - h / 2.0f;                    /* capsule top */
    const float py = y0 + p->lid * h;                  /* lid line     */
    const float chc = y0 + h + CHEEK_R - p->ch * h;    /* cheek center */
    const float sla = sinf(p->la * 3.14159265f / 180.0f);
    const float cla = cosf(p->la * 3.14159265f / 180.0f);
    const bool has_lid = p->lid > 0.0f || p->la != 0.0f;
    const bool has_cheek = p->ch > 0.0f;

    /* theme colors: dark parts = bg, eye = accent */
    const uint8_t dr = (UI_COL_BG >> 16) & 0xFF;
    const uint8_t dg = (UI_COL_BG >> 8) & 0xFF;
    const uint8_t db = UI_COL_BG & 0xFF;
    const uint8_t lr = (UI_COL_ACCENT >> 16) & 0xFF;
    const uint8_t lg = (UI_COL_ACCENT >> 8) & 0xFF;
    const uint8_t lb = UI_COL_ACCENT & 0xFF;

    /* clear span: union of the new capsule and the previous one (the
     * x half-extent of any capsule is w/2 + the AA ramp) */
    float cr0 = ey - h / 2.0f - 1.0f;
    float cr1 = ey + h / 2.0f + 1.0f;
    float chw = w / 2.0f + 1.0f;
    if (prev != NULL && prev->w > 0.0f) {
        cr0 = fminf(cr0, ey - prev->h / 2.0f - 1.0f);
        cr1 = fmaxf(cr1, ey + prev->h / 2.0f + 1.0f);
        chw = fmaxf(chw, prev->w / 2.0f + 1.0f);
    }
    int cy0 = (int)floorf(cr0);
    int cy1 = (int)ceilf(cr1);
    if (cy0 < 0) {
        cy0 = 0;
    }
    if (cy1 > EYE_TEX_H - 1) {
        cy1 = EYE_TEX_H - 1;
    }
    int cx0 = (int)floorf(ex - chw);
    int cx1 = (int)ceilf(ex + chw);
    if (cx0 < 0) {
        cx0 = 0;
    }
    if (cx1 > EYE_TEX_W - 1) {
        cx1 = EYE_TEX_W - 1;
    }
    const size_t clear_n = (size_t)(cx1 - cx0 + 1) * 4;
    for (int yy = cy0; yy <= cy1; yy++) {
        memset(tex + (size_t)yy * EYE_TEX_W * 4 + (size_t)cx0 * 4,
               0, clear_n);
    }

    int ry0 = (int)floorf(ey - h / 2.0f - 1.0f);
    int ry1 = (int)ceilf(ey + h / 2.0f + 1.0f);
    if (ry0 < cy0) {
        ry0 = cy0;
    }
    if (ry1 > cy1) {
        ry1 = cy1;
    }

    for (int yy = ry0; yy <= ry1; yy++) {
        const float fy = (float)yy + 0.5f;
        const float dy = fy - ey;
        /* capsule: off = distance from the end-cap center line */
        const float off = horiz ? dy : fabsf(dy) - ax;
        if (off >= r + 0.5f) {
            continue;
        }
        const float chord = sqrtf((r + 0.5f) * (r + 0.5f) - off * off);
        /* x half-extent: horizontal capsules always add the straight
         * section; vertical ones are full-width inside the straight
         * section (off < 0 there) and chord-limited only in the caps */
        const float half = horiz ? ax + chord
                                 : (off > 0.0f ? chord : r + 0.5f);
        int x0 = (int)ceilf(ex - half - 0.5f);
        int x1 = (int)floorf(ex + half + 0.5f);
        if (x0 < 0) {
            x0 = 0;
        }
        if (x1 > EYE_TEX_W - 1) {
            x1 = EYE_TEX_W - 1;
        }

        uint8_t *row = tex + (size_t)yy * EYE_TEX_W * 4;
        for (int xx = x0; xx <= x1; xx++) {
            const float fx = (float)xx + 0.5f;
            /* capsule SDF: the straight-section component clamps to 0
             * (an unclamped value folds the section into a hole, which
             * is what turned blink into two circles per eye) */
            const float cdx = horiz ? fmaxf(fabsf(fx - ex) - ax, 0.0f)
                                    : fx - ex;
            const float cdy = horiz ? dy
                                    : fmaxf(fabsf(dy) - ax, 0.0f);
            const float dist = sqrtf(cdx * cdx + cdy * cdy);
            const float cov = clamp01f(r + 0.5f - dist);
            if (cov <= 0.0f) {
                continue;
            }

            /* dark coverage = union of lid slab and cheek circle */
            float dc = 0.0f;
            if (has_lid) {
                /* signed distance to the lid line through (ex,py) at
                 * angle la; dark on the upper side */
                const float sd = -(fx - ex) * sla +
                                 (fy - py) * cla;
                const float d = clamp01f(0.5f - sd);
                if (d > dc) {
                    dc = d;
                }
            }
            if (has_cheek) {
                const float ddx = fx - ex;
                const float ddy = fy - chc;
                const float d = clamp01f(CHEEK_R + 0.5f -
                                         sqrtf(ddx * ddx + ddy * ddy));
                if (d > dc) {
                    dc = d;
                }
            }

            /* mix light<-dark by dc, STRAIGHT alpha (the PPA blend
             * premultiplies the fg itself) */
            const float mix_r = (float)lr + ((float)dr - (float)lr) * dc;
            const float mix_g = (float)lg + ((float)dg - (float)lg) * dc;
            const float mix_b = (float)lb + ((float)db - (float)lb) * dc;
            uint8_t *px = row + (size_t)xx * 4;
            px[0] = (uint8_t)(mix_b + 0.5f);
            px[1] = (uint8_t)(mix_g + 0.5f);
            px[2] = (uint8_t)(mix_r + 0.5f);
            px[3] = (uint8_t)(cov * 255.0f + 0.5f);
        }
    }
}

/* prototype's look(): gaze offsets on top of the expression params */
static void look(eye_p_t *p, float gx, float gy)
{
    p->dx += gx * GAZE_DX;
    p->dy += gy * GAZE_DY;
    p->w *= 1.0f - GAZE_NARROW * fabsf(gx);
}

/* render both eyes at their effective (expression + gaze) params and
 * publish content + position + content region; the object position
 * follows the eye center and the region hugs the capsule, so nothing
 * can clip and no transparent margin is ever blended (blending the
 * margins would erase the ring/halftone painted underneath) */
static void render_all(void)
{
    for (int i = 0; i < 2; i++) {
        const eye_p_t *p = &s_eff[i];
        eye_render(p, &s_last[i], s_tex[i]);
        s_last[i] = *p; /* becomes the "previous render" for the clear */
        comp_obj_set_tex(s_cobj[i], s_tex[i], EYE_TEX_W, EYE_TEX_H);
        /* content region: the capsule + AA ramps on both ends, even
         * snapped (PPA blend works on even block sizes), centered in
         * the canvas */
        int rw = ((int)ceilf(p->w) + 4) & ~1;
        int rh = ((int)ceilf(p->h) + 4) & ~1;
        const int rx = EYE_TEX_W / 2 - rw / 2;
        const int ry = EYE_TEX_H / 2 - rh / 2;
        comp_obj_set_region(s_cobj[i], rx, ry, rw, rh);
        const int cx = i == 0 ? EYE_CX_L : EYE_CX_R;
        int x = (int)roundf((float)cx + p->dx) - EYE_TEX_W / 2;
        int y = (int)roundf(EYE_CY + p->dy) - EYE_TEX_H / 2;
        comp_obj_move(s_cobj[i], x, y);
    }
}

static void start_tween(const eye_p_t to[2], int ms)
{
    s_tgt[0] = to[0];
    s_tgt[1] = to[1];
    s_tween_t0 = esp_timer_get_time();
    s_tween_ms = ms;
    s_tweening = true;
}

/* 16 ms tick: idle life (semi-random blinks + gaze saccades) keeps the
 * eyes dynamic while awake; gaze follows the touch point or wanders;
 * tween and re-render run only while something actually moves */
/* point-to-segment distance (for the Z strokes) */
static float seg_dist(float px, float py,
                      float ax, float ay, float bx, float by)
{
    const float dx = bx - ax;
    const float dy = by - ay;
    const float l2 = dx * dx + dy * dy;
    float t = l2 > 0.0f ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0.0f;
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    const float qx = ax + t * dx - px;
    const float qy = ay + t * dy - py;
    return sqrtf(qx * qx + qy * qy);
}

/* Hide the overlay. Erasing is done in two steps: (1) zero the canvas
 * span of the last painted bbox and force one final repaint WHILE the
 * region still covers it - an empty blend over the pristine background
 * restores whatever was under the Zs in both framebuffers; (2) a few
 * ticks later park the region on a 2x2 transparent corner ((0,0,0,0)
 * is an invalid region). Relying on the region-shrink restore alone
 * proved unreliable in practice - the explicit empty repaint is not. */
static int s_zzz_hide_t;               /* ticks left before parking   */

static void zzz_hide(void)
{
    s_zzz = false;
    if (s_zobj < 0) {
        return;
    }
    if (s_zzz_bvalid && s_zzz_hide_t == 0) {
        const size_t clear_n = (size_t)(s_zzz_bx1 - s_zzz_bx0 + 1) * 4;
        for (int yy = s_zzz_by0; yy <= s_zzz_by1; yy++) {
            memset(s_ztex + (size_t)yy * ZZZ_W * 4 +
                   (size_t)s_zzz_bx0 * 4, 0, clear_n);
        }
        comp_obj_set_tex(s_zobj, s_ztex, ZZZ_W, ZZZ_H); /* repaint empty */
        s_zzz_hide_t = 4; /* ~64 ms: both buffers flip with empty content */
    } else if (!s_zzz_bvalid) {
        /* nothing was ever painted: park straight away */
        comp_obj_set_region(s_zobj, 0, 0, 2, 2);
    }
    /* else: a hide countdown is already running */
}

/* Animate + publish the Zzz overlay (called per 16ms tick while the
 * pose rests). */
static void zzz_render(int64_t now)
{
    struct { float x, y, w, h, a; } z[ZZZ_N];
    float fb0 = 1e9f, fb1 = -1e9f, fb2 = 1e9f, fb3 = -1e9f;
    const float m = ZZZ_THICK * 0.5f + 1.0f;   /* AA margin */

    for (int i = 0; i < ZZZ_N; i++) {
        /* phase staggered by 1/3 cycle per glyph */
        float p = (float)(int64_t)((now - s_zzz_t0) % ZZZ_DUR_US) /
                  (float)ZZZ_DUR_US + (float)i / (float)ZZZ_N;
        p -= floorf(p);
        const float s = 1.0f - 0.3f * p;           /* shrink as it rises */
        z[i].w = ZZZ_ZW * s;
        z[i].h = ZZZ_ZH * s;
        z[i].x = ZZZ_X0 + ZZZ_DRIFT * p;
        z[i].y = ZZZ_Y0 - ZZZ_RISE * p - z[i].h;   /* top edge */
        z[i].a = p < 0.12f ? p / 0.12f
               : p > 0.65f ? (1.0f - p) / 0.35f : 1.0f;
        if (z[i].x - m < fb0) {
            fb0 = z[i].x - m;
        }
        if (z[i].y - m < fb2) {
            fb2 = z[i].y - m;
        }
        if (z[i].x + z[i].w + m > fb1) {
            fb1 = z[i].x + z[i].w + m;
        }
        if (z[i].y + z[i].h + m > fb3) {
            fb3 = z[i].y + z[i].h + m;
        }
    }

    /* clear span: union of the new and the previous frame's bbox (a
     * full-canvas PSRAM memset per tick would be the same trap the
     * eye render fell into) */
    int nx0 = (int)floorf(fb0);
    int nx1 = (int)ceilf(fb1);
    int ny0 = (int)floorf(fb2);
    int ny1 = (int)ceilf(fb3);
    if (nx0 < 0) {
        nx0 = 0;
    }
    if (ny0 < 0) {
        ny0 = 0;
    }
    if (nx1 > ZZZ_W - 1) {
        nx1 = ZZZ_W - 1;
    }
    if (ny1 > ZZZ_H - 1) {
        ny1 = ZZZ_H - 1;
    }
    int cx0 = nx0, cx1 = nx1, cy0 = ny0, cy1 = ny1;
    if (s_zzz_bvalid) {
        if (s_zzz_bx0 < cx0) {
            cx0 = s_zzz_bx0;
        }
        if (s_zzz_by0 < cy0) {
            cy0 = s_zzz_by0;
        }
        if (s_zzz_bx1 > cx1) {
            cx1 = s_zzz_bx1;
        }
        if (s_zzz_by1 > cy1) {
            cy1 = s_zzz_by1;
        }
    }
    s_zzz_bx0 = nx0;
    s_zzz_by0 = ny0;
    s_zzz_bx1 = nx1;
    s_zzz_by1 = ny1;
    s_zzz_bvalid = true;
    const size_t clear_n = (size_t)(cx1 - cx0 + 1) * 4;
    for (int yy = cy0; yy <= cy1; yy++) {
        memset(s_ztex + (size_t)yy * ZZZ_W * 4 + (size_t)cx0 * 4,
               0, clear_n);
    }

    /* draw: each Z = top bar, diagonal, bottom bar */
    const uint8_t lr = (UI_COL_ACCENT >> 16) & 0xFF;
    const uint8_t lg = (UI_COL_ACCENT >> 8) & 0xFF;
    const uint8_t lb = UI_COL_ACCENT & 0xFF;
    for (int i = 0; i < ZZZ_N; i++) {
        if (z[i].a <= 0.0f) {
            continue;
        }
        int zx0 = (int)floorf(z[i].x - m);
        int zy0 = (int)floorf(z[i].y - m);
        int zx1 = (int)ceilf(z[i].x + z[i].w + m);
        int zy1 = (int)ceilf(z[i].y + z[i].h + m);
        if (zx0 < 0) {
            zx0 = 0;
        }
        if (zy0 < 0) {
            zy0 = 0;
        }
        if (zx1 > ZZZ_W - 1) {
            zx1 = ZZZ_W - 1;
        }
        if (zy1 > ZZZ_H - 1) {
            zy1 = ZZZ_H - 1;
        }
        const float x0s = z[i].x;
        const float x1s = z[i].x + z[i].w;
        const float top = z[i].y;
        const float bot = z[i].y + z[i].h;
        for (int yy = zy0; yy <= zy1; yy++) {
            const float fy = (float)yy + 0.5f;
            uint8_t *row = s_ztex + (size_t)yy * ZZZ_W * 4;
            for (int xx = zx0; xx <= zx1; xx++) {
                const float fx = (float)xx + 0.5f;
                float d = seg_dist(fx, fy, x0s, top, x1s, top);
                float d2 = seg_dist(fx, fy, x1s, top, x0s, bot);
                if (d2 < d) {
                    d = d2;
                }
                float d3 = seg_dist(fx, fy, x0s, bot, x1s, bot);
                if (d3 < d) {
                    d = d3;
                }
                const float cov = clamp01f(ZZZ_THICK * 0.5f + 0.5f - d);
                if (cov <= 0.0f) {
                    continue;
                }
                uint8_t *px = row + (size_t)xx * 4;
                px[0] = lb;
                px[1] = lg;
                px[2] = lr;
                px[3] = (uint8_t)(cov * z[i].a * 255.0f + 0.5f);
            }
        }
    }

    /* publish: even-snapped union bbox as the content region (PPA
     * blends even blocks only) */
    int rx = cx0 & ~1;
    int ry = cy0 & ~1;
    int rw = cx1 - rx + 1;
    int rh = cy1 - ry + 1;
    rw += rw & 1;
    rh += rh & 1;
    if (rx + rw > ZZZ_W) {
        rw = (ZZZ_W - rx) & ~1;
    }
    if (ry + rh > ZZZ_H) {
        rh = (ZZZ_H - ry) & ~1;
    }
    comp_obj_set_tex(s_zobj, s_ztex, ZZZ_W, ZZZ_H);
    comp_obj_set_region(s_zobj, rx, ry, rw, rh);
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    const int64_t now = esp_timer_get_time();

    /* not the home screen: the scene switch already wiped the last
     * frame; no renders, no idle life until shown again */
    if (!s_visible) {
        return;
    }

    /* Zzz overlay hide countdown: once both buffers have flipped with
     * the erased (empty) content, park the region on the 2x2 corner */
    if (s_zzz_hide_t > 0 && --s_zzz_hide_t == 0 && s_zobj >= 0) {
        comp_obj_set_region(s_zobj, 0, 0, 2, 2);
    }

    /* advance the tween / blink machinery (also while falling asleep:
     * the closing tween IS the transition into the closed pose) */
    if (s_tweening) {
        float k = (float)(now - s_tween_t0) / (float)(s_tween_ms * 1000);
        if (k >= 1.0f) {
            k = 1.0f;
        }
        /* the prototype's easeInOutQuad */
        const float e = k < 0.5f
            ? 2.0f * k * k
            : 1.0f - (-2.0f * k + 2.0f) * (-2.0f * k + 2.0f) / 2.0f;

        for (int i = 0; i < 2; i++) {
            const float *f = (const float *)&s_cur[i];
            const float *t = (const float *)&s_tgt[i];
            float *o = (float *)&s_cur[i];
            for (unsigned j = 0; j < sizeof(eye_p_t) / sizeof(float); j++) {
                o[j] = f[j] + (t[j] - f[j]) * e;
            }
        }

        if (k >= 1.0f) {
            s_tweening = false;
            for (int i = 0; i < 2; i++) {
                s_cur[i] = s_tgt[i]; /* snap: no sub-ULP residue */
            }
            if (s_blink_stage == 1) {
                /* closed: reopen to the saved expression */
                s_blink_stage = 2;
                start_tween(s_saved, BLINK_OPEN_MS);
            } else if (s_blink_stage == 2) {
                /* reopened: arm the scheduler for the next blink */
                s_blink_stage = 0;
            }
        }
    }

    if (s_sleeping) {
        /* the closing tween IS rendered here (the pose transition
         * must be visible) - but gaze-free: the pose renders dead
         * center, which pins the eye content regions to x <= 574 /
         * y = 230..250, away from the Zzz overlay's x range (Zs at
         * x >= 589), so the two can never erase each other */
        bool dirty = false;
        for (int i = 0; i < 2; i++) {
            s_eff[i] = s_cur[i];
            if (!same_p(&s_eff[i], &s_last[i])) {
                dirty = true;
            }
        }
        if (dirty) {
            render_all();
        }
        /* Zzz overlay: paints only once the closing tween is done -
         * while it runs, the eyes' tall regions sweep around and an
         * overlay repaint would erase eye pixels (the compositor only
         * repairs objects registered AFTER the repainted one; the
         * eyes come first). */
        if (s_zzz && !s_tweening && s_zobj >= 0) {
            zzz_render(now);
        }
        return; /* asleep: pose frozen closed, no idle life */
    }

    /* idle life: scheduled blinks (never inside another tween) */
    if (s_blink_stage == 0 && !s_tweening && now >= s_next_blink) {
        s_next_blink = now + BLINK_MIN_US +
                       (int64_t)(esp_random() %
                                 (BLINK_MAX_US - BLINK_MIN_US));
        ui_eyes_blink();
    }
    /* idle life: the gaze wanders on small random saccades */
    if (now >= s_next_sac) {
        s_next_sac = now + SAC_MIN_US +
                     (int64_t)(esp_random() % (SAC_MAX_US - SAC_MIN_US));
        s_sac_x = ((int32_t)(esp_random() % 71) - 35) / 35.0f * SAC_X_MAX;
        s_sac_y = ((int32_t)(esp_random() % 51) - 25) / 25.0f * SAC_Y_MAX;
    }

    /* gaze goal: external tracking target > touch point > saccade */
    if (s_look_on) {
        s_goal_x = s_look_x;
        s_goal_y = s_look_y;
    } else {
        int16_t tx, ty;
        if (touch_get_point(&tx, &ty)) {
            float nx = ((float)tx / (float)DISPLAY_H_RES - 0.5f) * 2.0f;
            float ny = ((float)ty / (float)DISPLAY_V_RES - 0.5f) * 2.0f;
            s_goal_x = nx < -1 ? -1 : (nx > 1 ? 1 : nx);
            s_goal_y = ny < -1 ? -1 : (ny > 1 ? 1 : ny);
        } else {
            s_goal_x = s_sac_x;
            s_goal_y = s_sac_y;
        }
    }
    s_gz_x += (s_goal_x - s_gz_x) * GAZE_EASE;
    s_gz_y += (s_goal_y - s_gz_y) * GAZE_EASE;
    if (fabsf(s_goal_x - s_gz_x) < GAZE_EPS) {
        s_gz_x = s_goal_x;
    }
    if (fabsf(s_goal_y - s_gz_y) < GAZE_EPS) {
        s_gz_y = s_goal_y;
    }

    /* effective params = expression state + gaze */
    bool dirty = false;
    for (int i = 0; i < 2; i++) {
        eye_p_t eff = s_cur[i];
        look(&eff, s_gz_x, s_gz_y);
        if (!same_p(&eff, &s_last[i])) {
            dirty = true;
        }
        s_eff[i] = eff;
        /* s_cur stays the pure expression state - gaze is applied at
         * render time only, exactly like the prototype's draw().
         * s_last is updated inside render_all (it doubles as the
         * previous-render state for the dirty clear). */
    }
    if (dirty) {
        render_all();
    }
}

/* Screen visibility (owned by app.c): on=false when leaving home -
 * the tick stops rendering and the compositor hides both eye objects
 * (and the Zzz overlay) so the scene switch cannot repaint them on the
 * next screen; on=true when returning - show + repaint them. */
void ui_eyes_show(bool on)
{
    if (on == s_visible) {
        return;
    }
    s_visible = on;
    if (s_cobj[0] >= 0) {
        comp_obj_set_visible(s_cobj[0], on);
    }
    if (s_cobj[1] >= 0) {
        comp_obj_set_visible(s_cobj[1], on);
    }
    if (s_zobj >= 0) {
        comp_obj_set_visible(s_zobj, on);
    }
}

void ui_eyes_init(void)
{
    /* 256x352x4 x2 ≈ 706 KB: PSRAM (internal heap cannot hold it) */
    const size_t tex_n = (size_t)EYE_TEX_W * EYE_TEX_H * 4;
    for (int i = 0; i < 2; i++) {
        s_tex[i] = heap_caps_malloc(tex_n, MALLOC_CAP_SPIRAM);
    }
    if (!s_tex[0] || !s_tex[1]) {
        return;
    }
    memset(s_tex[0], 0, tex_n);
    memset(s_tex[1], 0, tex_n);

    /* registered AFTER the home objects -> composited last -> on top */
    s_cobj[0] = comp_obj_add(s_tex[0], EYE_TEX_W, EYE_TEX_H,
                             EYE_CX_L - EYE_TEX_W / 2,
                             EYE_CY - EYE_TEX_H / 2, true);
    s_cobj[1] = comp_obj_add(s_tex[1], EYE_TEX_W, EYE_TEX_H,
                             EYE_CX_R - EYE_TEX_W / 2,
                             EYE_CY - EYE_TEX_H / 2, true);
    if (s_cobj[0] < 0 || s_cobj[1] < 0) {
        return;
    }

    /* Zzz overlay object: registered AFTER the eyes (on top), hidden on
     * a 2x2 transparent corner until the sleeping stage shows it */
    s_ztex = heap_caps_malloc((size_t)ZZZ_W * ZZZ_H * 4,
                              MALLOC_CAP_SPIRAM);
    if (s_ztex != NULL) {
        memset(s_ztex, 0, (size_t)ZZZ_W * ZZZ_H * 4);
        s_zobj = comp_obj_add(s_ztex, ZZZ_W, ZZZ_H, ZZZ_X, ZZZ_Y, true);
        if (s_zobj >= 0) {
            comp_obj_set_region(s_zobj, 0, 0, 2, 2);
        } else {
            heap_caps_free(s_ztex);
            s_ztex = NULL;
        }
    }

    s_cur[0] = EX[0][0];
    s_cur[1] = EX[0][1];
    s_tgt[0] = EX[0][0];
    s_tgt[1] = EX[0][1];
    s_eff[0] = EX[0][0];
    s_eff[1] = EX[0][1];
    s_last[0].w = -1.0f; /* force the first render */
    s_last[1].w = -1.0f;
    render_all();

    s_next_blink = esp_timer_get_time() + 2500000;
    s_next_sac = esp_timer_get_time() + 800000;
    s_tick = lv_timer_create(tick, 16, NULL);
}

void ui_eyes_look(bool on, float gx, float gy)
{
    if (gx < -1.0f) {
        gx = -1.0f;
    } else if (gx > 1.0f) {
        gx = 1.0f;
    }
    if (gy < -1.0f) {
        gy = -1.0f;
    } else if (gy > 1.0f) {
        gy = 1.0f;
    }
    s_look_on = on;
    s_look_x = gx;
    s_look_y = gy;
}

void ui_eyes_set(int expr)
{
    if (expr < 0 || expr >= (int)EX_N) {
        return;
    }
    s_expr = expr;
    s_blink_stage = 0;
    start_tween(EX[expr], TWEEN_MS);
}

int ui_eyes_expr_count(void)
{
    return (int)EX_N;
}

void ui_eyes_blink(void)
{
    if (s_blink_stage != 0) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        s_saved[i] = s_tgt[i];
        eye_p_t c = s_tgt[i];
        c.h = BLINK_H;
        c.lid = 0;
        c.ch = 0;
        s_tgt[i] = c;
    }
    s_blink_stage = 1;
    start_tween(s_tgt, BLINK_CLOSE_MS);
}

/* Sleep step 1 - tired: tween to the Sleepy pose (half-closed lids)
 * WITHOUT changing the active expression, so a touch during the tired
 * stage simply tweens back to EX[s_expr]. on=false restores. Idle life
 * (blinks/saccades) keeps running either way. */
void ui_eyes_tired(bool on)
{
    if (on == s_tired) {
        return;
    }
    s_tired = on;
    if (on) {
        start_tween(EX[EX_SLEEPY], TWEEN_MS);
    } else {
        start_tween(EX[s_expr], TWEEN_MS);
    }
}

/* Sleep transition for the eyes: on=true tweens to the CLOSED pose
 * (the Blink shape - a thin line, not the Sleepy pose, which stage 1
 * already uses) and stops ALL idle life (blinks/saccades/gaze) - the
 * eyes rest dead center, gaze-free; the Zzz overlay floats next to
 * them. Screen dim/off and lvgl suspend live in sleep.c. on=false
 * resumes idle life and tweens back to the active expression. */
void ui_eyes_sleep(bool on)
{
    if (on == s_sleeping) {
        return;
    }
    s_sleeping = on;
    s_blink_stage = 0;
    s_tired = false; /* no longer merely tired */
    if (on) {
        /* show the Zzz overlay (it paints only once this tween is
         * done - see the tick hook); canvas is zeroed so no stale Zs
         * from the previous sleep leak through the new region */
        if (s_zobj >= 0) {
            s_zzz_hide_t = 0; /* cancel any pending region parking */
            memset(s_ztex, 0, (size_t)ZZZ_W * ZZZ_H * 4);
            s_zzz_bvalid = false;
            s_zzz_t0 = esp_timer_get_time();
            s_zzz = true;
        }
        start_tween(EX[EX_BLINK], SLEEP_MS);
    } else {
        zzz_hide();
        s_next_blink = esp_timer_get_time() + 1500000;
        s_next_sac = esp_timer_get_time() + 400000;
        s_goal_x = s_gz_x = 0.0f; /* wake looking forward */
        s_goal_y = s_gz_y = 0.0f;
        s_sac_x = s_sac_y = 0.0f;
        start_tween(EX[s_expr], SLEEP_MS);
    }
}
