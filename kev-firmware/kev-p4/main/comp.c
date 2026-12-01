/* PPA texture compositor for the robot UI (see comp.h).
 *
 * Design notes:
 *  - LVGL renders the static scene once; the committed framebuffer is
 *    captured as the pristine snapshot (RGB888). Objects are ARGB8888
 *    textures placed at fixed screen positions.
 *  - Content updates bump the object's generation counter. A buffer is
 *    repainted when the object generation painted into it is older.
 *    Translucent textures go through PPA blend with bg = pristine
 *    snapshot at the draw rect, so the static scene always shows
 *    through transparent pixels and no per-frame restore is needed
 *    while the rect is unchanged.
 *  - The FB is never READ by the compositor: every op reads the
 *    pristine snapshot or a texture, writes the FB. The PPA driver
 *    maintains CPU cache per op (C2M input rows, M2C invalidate output
 *    rows). CPU per frame is a few dozen microseconds of op submission.
 *  - Objects must not overlap static UI content that changes (the
 *    static scene under them is frozen in the pristine snapshot). */

#include "comp.h"

#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "display_config.h"

#ifndef COMP_HOST
#include "driver/ppa.h"
#else
/* Host (PC emulator) build: the two PPA ops are replaced by software
 * implementations with identical semantics further down, so the
 * compositing logic above/below is the SAME code as on the target.
 * Channel order matches PPA/LVGL little-endian ARGB8888 (B,G,R,A) and
 * the output is RGB888. */
#define PPA_SRM_COLOR_MODE_RGB888   0
#define PPA_SRM_COLOR_MODE_ARGB8888 1
#endif

#define COMP_OBJ_MAX 12

typedef struct {
    const uint8_t *data;     /* ARGB8888 (stride == w*4) or A8 (w bytes) */
    int32_t w, h;
    int32_t x, y;
    bool translucent;        /* blend (per-pixel alpha); else SRM */
    bool a8;                 /* alpha-only texture + fixed color */
    bool visible;            /* belongs to the active scene            */
    uint8_t cr, cg, cb;      /* fixed color for a8 objects */

    uint32_t gen;            /* content version, bumped on update */
    uint32_t painted[2];     /* gen painted into each framebuffer */

    /* sub-rect of the texture that carries content (the rest is
     * transparent margin and must not be blended - blending it would
     * erase whatever other objects painted underneath). Effective
     * paint rect = (x + reg_x, y + reg_y, reg_w, reg_h). */
    int16_t reg_x, reg_y, reg_w, reg_h;

    /* last rect painted into each framebuffer (for restores) */
    struct { int16_t x, y, w, h; bool valid; } last[2];
} comp_obj_t;

static const char *TAG = "comp";

#ifndef COMP_HOST
static ppa_client_handle_t s_srm;
static ppa_client_handle_t s_blend;
#endif
static uint8_t *s_pristine;            /* RGB888 full-screen static scene */
static bool s_scene;
static bool s_pristine_ok;
static bool s_full_restore[2];         /* buffer needs a pristine wipe */
static comp_obj_t s_obj[COMP_OBJ_MAX];

/* ------------------------------------------------------------ helpers --- */

#ifdef COMP_HOST
/* ------------------------------------------------- host software ops --- */
/* srm_blit: opaque blit of a src sub-rect to fb (PPA SRM equivalent).
 * in_cm selects RGB888 (3-byte) or ARGB8888 (4-byte, alpha ignored)
 * source pixels; the destination is always RGB888. */
static bool srm_blit(const uint8_t *src, int src_pic_w, int src_pic_h,
                     int sx, int sy, int sw, int sh,
                     uint8_t *dst, int dst_size, int dx, int dy, float scale,
                     int in_cm)
{
    (void)dst_size;
    (void)scale;
    const int sbpp = in_cm == PPA_SRM_COLOR_MODE_ARGB8888 ? 4 : 3;
    for (int y = 0; y < sh; y++) {
        const int dyi = dy + y;
        const int syi = sy + y;
        if (dyi < 0 || dyi >= DISPLAY_V_RES ||
            syi < 0 || syi >= src_pic_h) {
            continue;
        }
        int x0 = 0, x1 = sw;
        if (dx + x0 < 0) {
            x0 = -dx;
        }
        if (dx + x1 > DISPLAY_H_RES) {
            x1 = DISPLAY_H_RES - dx;
        }
        if (x1 <= x0) {
            continue;
        }
        const uint8_t *s = src +
            ((size_t)syi * src_pic_w + (size_t)(sx + x0)) * sbpp;
        uint8_t *d = dst +
            ((size_t)dyi * DISPLAY_H_RES + (size_t)(dx + x0)) * 3;
        if (sbpp == 3) {
            memcpy(d, s, (size_t)(x1 - x0) * 3);
        } else {
            for (int x = 0; x < x1 - x0; x++) {
                d[x * 3 + 0] = s[x * 4 + 0];
                d[x * 3 + 1] = s[x * 4 + 1];
                d[x * 3 + 2] = s[x * 4 + 2];
            }
        }
    }
    return true;
}

/* blend_tex: PPA BLEND equivalent - fg (ARGB8888 or A8 in a fixed
 * color) is composited with straight alpha over the PRISTINE snapshot
 * at the same rect, and the result written to fb. Every pixel of the
 * rect is written (alpha 0 => pristine), exactly like the PPA op. */
static bool blend_tex(uint8_t *fb, int dx, int dy, int dw, int dh,
                      const uint8_t *fg, int fw, int fh,
                      int fox, int foy,
                      bool a8, uint8_t cr, uint8_t cg, uint8_t cb)
{
    (void)fh;
    const int sbpp = a8 ? 1 : 4;
    for (int y = 0; y < dh; y++) {
        const int dyi = dy + y;
        const int syi = foy + y;
        if (dyi < 0 || dyi >= DISPLAY_V_RES ||
            syi < 0 || syi >= fh) {
            continue;
        }
        const uint8_t *s = fg +
            ((size_t)syi * fw + (size_t)fox) * sbpp;
        const uint8_t *bg = s_pristine +
            ((size_t)dyi * DISPLAY_H_RES + (size_t)dx) * 3;
        uint8_t *d = fb +
            ((size_t)dyi * DISPLAY_H_RES + (size_t)dx) * 3;
        for (int x = 0; x < dw; x++) {
            const uint32_t a = a8 ? s[x] : s[x * 4 + 3];
            const uint8_t fr = a8 ? cr : s[x * 4 + 2];
            const uint8_t fg_ = a8 ? cg : s[x * 4 + 1];
            const uint8_t fb_ = a8 ? cb : s[x * 4 + 0];
            const uint32_t ia = 255u - a;
            d[x * 3 + 0] = (uint8_t)((fb_ * a + bg[x * 3 + 0] * ia + 127u) / 255u);
            d[x * 3 + 1] = (uint8_t)((fg_ * a + bg[x * 3 + 1] * ia + 127u) / 255u);
            d[x * 3 + 2] = (uint8_t)((fr  * a + bg[x * 3 + 2] * ia + 127u) / 255u);
        }
    }
    return true;
}
#else
static bool srm_blit(const uint8_t *src, int src_pic_w, int src_pic_h,
                     int sx, int sy, int sw, int sh,
                     uint8_t *dst, int dst_size, int dx, int dy, float scale,
                     ppa_srm_color_mode_t in_cm)
{
    ppa_srm_oper_config_t c = { 0 };
    c.in.buffer = (void *)src;
    c.in.pic_w = src_pic_w;
    c.in.pic_h = src_pic_h;
    c.in.block_w = sw;
    c.in.block_h = sh;
    c.in.block_offset_x = sx;
    c.in.block_offset_y = sy;
    c.in.srm_cm = in_cm;
    c.out.buffer = dst;
    c.out.buffer_size = dst_size;
    c.out.pic_w = DISPLAY_H_RES;
    c.out.pic_h = DISPLAY_V_RES;
    c.out.block_offset_x = dx;
    c.out.block_offset_y = dy;
    c.out.srm_cm = PPA_SRM_COLOR_MODE_RGB888;
    c.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    c.scale_x = scale;
    c.scale_y = scale;
    c.alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    c.mode = PPA_TRANS_MODE_BLOCKING;
    esp_err_t err = ppa_do_scale_rotate_mirror(s_srm, &c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "srm %dx%d@%d,%d failed: %s",
                 sw, sh, sx, sy, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/* Blend one texture sub-rect over the pristine snapshot at (dx,dy).
 * fg is ARGB8888, or an A8 alpha plane painted in (cr,cg,cb). */
static bool blend_tex(uint8_t *fb, int dx, int dy, int dw, int dh,
                      const uint8_t *fg, int fw, int fh,
                      int fox, int foy,
                      bool a8, uint8_t cr, uint8_t cg, uint8_t cb)
{
    ppa_blend_oper_config_t c = { 0 };
    /* bg: the pristine snapshot at the draw rect */
    c.in_bg.buffer = s_pristine;
    c.in_bg.pic_w = DISPLAY_H_RES;
    c.in_bg.pic_h = DISPLAY_V_RES;
    c.in_bg.block_w = dw;
    c.in_bg.block_h = dh;
    c.in_bg.block_offset_x = dx;
    c.in_bg.block_offset_y = dy;
    c.in_bg.blend_cm = PPA_BLEND_COLOR_MODE_RGB888;
    c.bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE;
    c.bg_alpha_fix_val = 0xFF;
    /* fg: the object texture, per-pixel alpha (kept as-is at full opa) */
    c.in_fg.buffer = (void *)fg;
    c.in_fg.pic_w = fw;
    c.in_fg.pic_h = fh;
    c.in_fg.block_w = dw;
    c.in_fg.block_h = dh;
    c.in_fg.block_offset_x = fox;
    c.in_fg.block_offset_y = foy;
    c.in_fg.blend_cm = a8 ? PPA_BLEND_COLOR_MODE_A8
                          : PPA_BLEND_COLOR_MODE_ARGB8888;
    if (a8) {
        c.fg_fix_rgb_val.r = cr;
        c.fg_fix_rgb_val.g = cg;
        c.fg_fix_rgb_val.b = cb;
    }
    c.fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    c.out.buffer = fb;
    c.out.buffer_size = DISPLAY_FB_BYTES;
    c.out.pic_w = DISPLAY_H_RES;
    c.out.pic_h = DISPLAY_V_RES;
    c.out.block_offset_x = dx;
    c.out.block_offset_y = dy;
    c.out.blend_cm = PPA_BLEND_COLOR_MODE_RGB888;
    c.mode = PPA_TRANS_MODE_BLOCKING;
    esp_err_t err = ppa_do_blend(s_blend, &c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "blend %dx%d@%d,%d failed: %s",
                 dw, dh, dx, dy, esp_err_to_name(err));
    }
    return err == ESP_OK;
}
#endif /* !COMP_HOST */

/* ------------------------------------------------------------- render --- */

static void obj_paint(comp_obj_t *o, int bidx, uint8_t *fb)
{
    if (!o->visible || o->painted[bidx] == o->gen) {
        return; /* hidden, or this buffer already shows the content */
    }
    /* effective paint rect: the content sub-rect of the texture */
    const int32_t ex = o->x + o->reg_x;
    const int32_t ey = o->y + o->reg_y;
    const int32_t ew = o->reg_w;
    const int32_t eh = o->reg_h;
    if (ex < 0 || ey < 0 || ex + ew > DISPLAY_H_RES ||
        ey + eh > DISPLAY_V_RES) {
        return; /* safety: objects stay on screen */
    }

    if (o->last[bidx].valid &&
        (o->last[bidx].x != ex || o->last[bidx].y != ey ||
         o->last[bidx].w != ew || o->last[bidx].h != eh)) {
        /* the rect changed: the blend below only covers the new rect,
         * so restore the old+new bounding rect from the pristine
         * snapshot first */
        int x1 = o->last[bidx].x < ex ? o->last[bidx].x : ex;
        int y1 = o->last[bidx].y < ey ? o->last[bidx].y : ey;
        int x2 = o->last[bidx].x + o->last[bidx].w;
        int y2 = o->last[bidx].y + o->last[bidx].h;
        if (ex + ew > x2) x2 = ex + ew;
        if (ey + eh > y2) y2 = ey + eh;
        srm_blit(s_pristine, DISPLAY_H_RES, DISPLAY_V_RES,
                 x1, y1, x2 - x1, y2 - y1,
                 fb, DISPLAY_FB_BYTES, x1, y1, 1.0f,
                 PPA_SRM_COLOR_MODE_RGB888);
    }

    if (o->translucent) {
        blend_tex(fb, ex, ey, ew, eh, o->data, o->w, o->h,
                  o->reg_x, o->reg_y,
                  o->a8, o->cr, o->cg, o->cb);
    } else {
        srm_blit(o->data, o->w, o->h,
                 o->reg_x, o->reg_y, ew, eh,
                 fb, DISPLAY_FB_BYTES, ex, ey, 1.0f,
                 PPA_SRM_COLOR_MODE_ARGB8888);
    }

    o->last[bidx].x = ex;
    o->last[bidx].y = ey;
    o->last[bidx].w = ew;
    o->last[bidx].h = eh;
    o->last[bidx].valid = true;
    o->painted[bidx] = o->gen;
}

/* ---------------------------------------------------------- registry --- */

int comp_obj_add(const void *data, int w, int h, int x, int y,
                 bool translucent)
{
    int id = comp_obj_add_a8(data, w, h, x, y, 0, 0, 0);
    if (id >= 0) {
        s_obj[id].a8 = false;
        s_obj[id].translucent = translucent;
    }
    return id;
}

int comp_obj_add_a8(const void *data, int w, int h, int x, int y,
                    uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < COMP_OBJ_MAX; i++) {
        comp_obj_t *o = &s_obj[i];
        if (o->data != NULL) {
            continue;
        }
        memset(o, 0, sizeof(*o));
        o->data = data;
        o->w = w;
        o->h = h;
        o->x = x;
        o->y = y;
        o->visible = true;
        o->reg_x = 0;
        o->reg_y = 0;
        o->reg_w = w; /* default region: the whole texture */
        o->reg_h = h;
        o->translucent = true;
        o->a8 = true;
        o->cr = r;
        o->cg = g;
        o->cb = b;
        o->gen = 1; /* pending for both buffers */
        return i;
    }
    ESP_LOGE(TAG, "object registry full");
    return -1;
}

void comp_obj_set_tex(int id, const void *data, int w, int h)
{
    if (id < 0 || id >= COMP_OBJ_MAX || s_obj[id].data == NULL) {
        return;
    }
    comp_obj_t *o = &s_obj[id];
    o->data = data;
    o->w = w;
    o->h = h;
    o->gen++; /* repaint into every buffer on its next flip */
}

/* Force an object to repaint its CURRENT content on its next flip -
 * used after a scene switch, whose full restore wipes the framebuffers
 * to the pristine snapshot (which contains no object content). */
void comp_obj_reshow(int id)
{
    if (id < 0 || id >= COMP_OBJ_MAX || s_obj[id].data == NULL) {
        return;
    }
    s_obj[id].gen++;
}

void comp_obj_set_visible(int id, bool visible)
{
    if (id < 0 || id >= COMP_OBJ_MAX || s_obj[id].data == NULL) {
        return;
    }
    comp_obj_t *o = &s_obj[id];
    if (o->visible == visible) {
        return;
    }
    o->visible = visible;
    if (visible) {
        o->gen++; /* the scene wipe erased it: repaint on both buffers */
    }
}

void comp_obj_move(int id, int x, int y)
{
    if (id < 0 || id >= COMP_OBJ_MAX || s_obj[id].data == NULL) {
        return;
    }
    comp_obj_t *o = &s_obj[id];
    if (o->x == x && o->y == y) {
        return;
    }
    o->x = x;
    o->y = y;
    o->gen++; /* the rect restore in obj_paint covers the old position */
}

void comp_obj_set_region(int id, int rx, int ry, int rw, int rh)
{
    if (id < 0 || id >= COMP_OBJ_MAX || s_obj[id].data == NULL) {
        return;
    }
    comp_obj_t *o = &s_obj[id];
    if (o->reg_x == rx && o->reg_y == ry &&
        o->reg_w == rw && o->reg_h == rh) {
        return;
    }
    o->reg_x = rx;
    o->reg_y = ry;
    o->reg_w = rw;
    o->reg_h = rh;
    o->gen++;
}

bool comp_pending(void)
{
    for (int i = 0; i < COMP_OBJ_MAX; i++) {
        const comp_obj_t *o = &s_obj[i];
        if (o->data != NULL && o->visible && o->gen != o->painted[0] &&
            o->gen != o->painted[1]) {
            return true; /* newest content is on neither buffer */
        }
    }
    return false;
}

/* ------------------------------------------------------------- scene --- */

void comp_init(void)
{
#ifndef COMP_HOST
    ppa_client_config_t cfg = {
        .oper_type = PPA_OPERATION_SRM,
    };
    ESP_ERROR_CHECK(ppa_register_client(&cfg, &s_srm));
    cfg.oper_type = PPA_OPERATION_BLEND;
    ESP_ERROR_CHECK(ppa_register_client(&cfg, &s_blend));
#endif

    s_pristine = heap_caps_aligned_alloc(64, DISPLAY_FB_BYTES, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(s_pristine == NULL ? ESP_ERR_NO_MEM : ESP_OK);
    memset(s_pristine, 0, DISPLAY_FB_BYTES);

    ESP_LOGI(TAG, "PPA clients registered, pristine buffer ready");
}

void comp_scene_switch(bool on)
{
    s_scene = on;
    if (on) {
        s_pristine_ok = false;
        for (int i = 0; i < COMP_OBJ_MAX; i++) {
            comp_obj_t *o = &s_obj[i];
            if (o->data == NULL) {
                continue;
            }
            o->painted[0] = 0;
            o->painted[1] = 0;
            if (o->gen == 0) {
                o->gen = 1;
            }
        }
        s_full_restore[0] = true;
        s_full_restore[1] = true;
    }
}

bool comp_active(void)
{
    return s_scene;
}

bool comp_pristine_ready(void)
{
    return s_pristine_ok;
}

bool comp_wants_composite(void)
{
    return s_scene && s_pristine_ok;
}

void comp_pristine_capture(const uint8_t *scanned_fb)
{
    /* one blocking SRM copy: the committed buffer holds the fully
     * rendered static scene */
    bool ok = srm_blit(scanned_fb, DISPLAY_H_RES, DISPLAY_V_RES,
                       0, 0, DISPLAY_H_RES, DISPLAY_V_RES,
                       s_pristine, DISPLAY_FB_BYTES, 0, 0, 1.0f,
                       PPA_SRM_COLOR_MODE_RGB888);
    if (ok) {
        s_pristine_ok = true;
        ESP_LOGI(TAG, "pristine snapshot captured");
    } else {
        ESP_LOGE(TAG, "pristine snapshot SRM failed");
    }
}

/* -------------------------------------------------------- composite --- */

void comp_composite(uint8_t *fb, int bidx)
{
    /* scene switch: wipe the whole buffer to the pristine snapshot
     * before anything else - stale content from the previous screen
     * must not survive (the per-object restores only cover their own
     * rects). This runs even when NO object is pending: without it a
     * quiet screen (no animations) would keep flipping the stale
     * buffer every time LVGL redraws any small area in it. */
    if (s_full_restore[bidx] && s_pristine_ok) {
        srm_blit(s_pristine, DISPLAY_H_RES, DISPLAY_V_RES,
                 0, 0, DISPLAY_H_RES, DISPLAY_V_RES,
                 fb, DISPLAY_FB_BYTES, 0, 0, 1.0f,
                 PPA_SRM_COLOR_MODE_RGB888);
        s_full_restore[bidx] = false;
    }

    /* pass 1: paint every object whose content is pending, in registry
     * order. touched[i] records the full rect object i touched (its new
     * effective rect plus, on a rect change, the restored old rect) -
     * everything under those rects was erased by the pristine
     * background of the blend/restore. */
    struct { int16_t x, y, w, h; bool valid; } touched[COMP_OBJ_MAX];
    bool repainted[COMP_OBJ_MAX];
    for (int i = 0; i < COMP_OBJ_MAX; i++) {
        comp_obj_t *o = &s_obj[i];
        touched[i].valid = false;
        repainted[i] = false;
        if (o->data == NULL || !o->visible || o->painted[bidx] == o->gen) {
            continue;
        }
        int x1 = o->x + o->reg_x;
        int y1 = o->y + o->reg_y;
        int x2 = x1 + o->reg_w;
        int y2 = y1 + o->reg_h;
        if (o->last[bidx].valid) {
            if (o->last[bidx].x < x1) x1 = o->last[bidx].x;
            if (o->last[bidx].y < y1) y1 = o->last[bidx].y;
            if (o->last[bidx].x + o->last[bidx].w > x2) {
                x2 = o->last[bidx].x + o->last[bidx].w;
            }
            if (o->last[bidx].y + o->last[bidx].h > y2) {
                y2 = o->last[bidx].y + o->last[bidx].h;
            }
        }
        touched[i].x = x1;
        touched[i].y = y1;
        touched[i].w = x2 - x1;
        touched[i].h = y2 - y1;
        touched[i].valid = true;
        repainted[i] = true;
        obj_paint(o, bidx, fb);
    }

    /* pass 2: a repaint above erased the content of LATER-registered
     * objects that was already current in this buffer (their pixels
     * lived under the erased rect and they were skipped this pass).
     * Re-blend them on top - painter's algorithm repair. Objects that
     * repainted themselves are already in order (later = on top);
     * earlier ones are correctly covered. */
    for (int i = 0; i < COMP_OBJ_MAX; i++) {
        if (!touched[i].valid) {
            continue;
        }
        for (int j = i + 1; j < COMP_OBJ_MAX; j++) {
            comp_obj_t *o = &s_obj[j];
            if (o->data == NULL || !o->visible || repainted[j]) {
                continue;
            }
            const int ex = o->x + o->reg_x;
            const int ey = o->y + o->reg_y;
            const int ew = o->reg_w;
            const int eh = o->reg_h;
            if (ex >= touched[i].x + touched[i].w ||
                ey >= touched[i].y + touched[i].h ||
                touched[i].x >= ex + ew ||
                touched[i].y >= ey + eh) {
                continue; /* no overlap with the erased rect */
            }
            if (o->translucent) {
                blend_tex(fb, ex, ey, ew, eh, o->data, o->w, o->h,
                          o->reg_x, o->reg_y, o->a8, o->cr, o->cg, o->cb);
            } else {
                srm_blit(o->data, o->w, o->h,
                         o->reg_x, o->reg_y, ew, eh,
                         fb, DISPLAY_FB_BYTES, ex, ey, 1.0f,
                         PPA_SRM_COLOR_MODE_ARGB8888);
            }
        }
    }
}
