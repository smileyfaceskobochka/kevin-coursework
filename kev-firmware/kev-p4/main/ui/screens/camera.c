/* Camera screen (see camera.h).
 *
 * Layout (800x480, shared tab bar on top):
 *
 *   +--------------------------------+  +----------------------+
 *   | preview 480x270                |  | Camera settings      |
 *   |                                |  | (full content height)|
 *   +--------------------------------+  | Auto exposure        |
 *   | Motion detection       [Idle]  |  | Exposure             |
 *   | Enable                 [switch]|  | Brightness           |
 *   | Sensitivity         [slider]   |  | Contrast             |
 *   | 12 cells, box 120x80           |  | Saturation / Zoom    |
 *   +--------------------------------+  | Mirror/Flip/Test     |
 *                                       +----------------------+
 *
 * Everything is fixed-size: non-home screens never scroll. The preview
 * card is a dark "well" so a real frame can be placed in it without
 * restyling the screen. Motion detection lives under the preview; the
 * camera settings card gets the whole right column. Its sliders use a
 * compact MD3 variant (22 px handle, 8 px track) so all entries fit
 * without scrolling. */

#include "camera.h"

#include <string.h>

#include "esp_timer.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"
#include "motion.h"
#include "face_track.h"
#include "settings.h"

#include "display_config.h"

/* 8px spacing everywhere, with a 6px gap right under the tab bar. */
#define MARGIN_X      8
#define MARGIN_TOP    6
#define MARGIN_BOTTOM 8
#define GAP           8
#define CONTENT_Y     (UI_TABS_BAR_H + MARGIN_TOP)
#define CONTENT_H     (DISPLAY_V_RES - CONTENT_Y - MARGIN_BOTTOM)

#define LEFT_W     UI_CAMERA_PREVIEW_W
#define RIGHT_X    (MARGIN_X + LEFT_W + GAP)
#define RIGHT_W    (DISPLAY_H_RES - RIGHT_X - MARGIN_X)

#define PREVIEW_H  UI_CAMERA_PREVIEW_H
#define MOTION_Y   (CONTENT_Y + PREVIEW_H + GAP)
#define MOTION_H   (CONTENT_H - PREVIEW_H - GAP)

#define CARD_PAD      8
#define ROW_GAP       2
#define HEADER_H      24
#define SWITCH_ROW_H  26
#define SLIDER_TOP_H  24

static lv_obj_t *s_scr;

/* live-preview state (see ui_camera_frame) */
static lv_obj_t *s_img;
static lv_obj_t *s_empty;
static const void *s_buf;
static int s_fw;
static int s_fh;
static bool s_live;

/* transform / option switches, so ui_camera_apply_settings() can reflect
 * the stored state (the screen is built lazily, long after settings load) */
static lv_obj_t *s_mirror_sw;
static lv_obj_t *s_flip_sw;
static lv_obj_t *s_auto_sw;
static lv_obj_t *s_testpat_sw;
static lv_obj_t *s_motion_sw;

/* camera settings state */
static lv_obj_t *s_exp_box;
static int s_exp_val = UI_CAMERA_EXPOSURE_DEFAULT;
/* true while ui_camera_apply_settings() drives the widgets: the widget
 * events must apply the values but must not mark the store dirty again */
static bool s_applying;

/* preview transform state (mirrors the scaler in cam.c); the default is the
 * same as the stored default (mirrored) so the very first frame matches
 * the Camera screen even before settings are applied */
static int s_zoom = UI_CAMERA_ZOOM_DEFAULT;
static volatile bool s_mirror = true;
static volatile bool s_flip;

/* motion card state */
static lv_obj_t *s_motion_pill;
static lv_obj_t *s_motion_lb;
static lv_obj_t *s_motion_info;
static lv_obj_t *s_motion_box;
static lv_obj_t *s_face_box;
static lv_timer_t *s_motion_timer;

/* rectangles painted over the moving grid cells */
#define MOTION_RECT_MAX 24
static lv_obj_t *s_motion_rect[MOTION_RECT_MAX];

/* ------------------------------------------------------------ helpers -- */

/* Flat tonal card: no theme border/shadow/padding, no scrolling. */
static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h,
                       uint32_t bg)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, UI_SHAPE_LG, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(bg), 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    return p;
}

/* Card body: vertical stack with even padding. */
static void stack(lv_obj_t *obj, int pad)
{
    lv_obj_set_style_pad_all(obj, pad, 0);
    lv_obj_set_style_pad_row(obj, ROW_GAP, 0);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
}

/* Rounded label pill (status chips, tags). */
static lv_obj_t *pill(lv_obj_t *parent, uint32_t bg, const char *text,
                      uint32_t fg)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, LV_SIZE_CONTENT, 22);
    lv_obj_set_style_radius(p, UI_SHAPE_FULL, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(bg), 0);
    lv_obj_set_style_pad_hor(p, 8, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lb = lv_label_create(p);
    lv_label_set_text(lb, text);
    lv_obj_set_style_text_font(lb, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(fg), 0);
    return p;
}

/* Card title row: icon + title, optional trailing tag pill. Returns the
 * pill so callers can update it live. */
static lv_obj_t *card_header(lv_obj_t *card, uint32_t icon,
                             const char *title, const char *tag)
{
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), HEADER_H);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);

    ui_icon_create(row, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);

    lv_obj_t *lb = lv_label_create(row);
    lv_label_set_text(lb, title);
    lv_obj_set_style_text_font(lb, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_set_flex_grow(lb, 1);

    if (tag == NULL) {
        return NULL;
    }
    return pill(row, UI_COL_SURFACE_CONTAINER_HIGH, tag,
                UI_COL_ON_SURFACE_VARIANT);
}

/* One control row: icon, name, then the control pushed to the right. */
static lv_obj_t *ctl_row(lv_obj_t *card, uint32_t icon, const char *name,
                         int h)
{
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), h);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);

    ui_icon_create(row, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);

    lv_obj_t *lb = lv_label_create(row);
    lv_label_set_text(lb, name);
    lv_obj_set_style_text_font(lb, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_set_flex_grow(lb, 1);
    return row;
}

/* ------------------------------------------------------------ preview -- */

static void build_preview(lv_obj_t *scr)
{
    lv_obj_t *p = panel(scr, MARGIN_X, CONTENT_Y, LEFT_W, PREVIEW_H,
                        UI_COL_CAMERA_VIEWPORT);
    /* keep the motion overlay inside the rounded viewport */
    lv_obj_set_style_clip_corner(p, true, 0);

    /* frame canvas, hidden until the first frame; created first so the
     * empty-state block stays on top of it */
    lv_obj_t *img = lv_canvas_create(p);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, LEFT_W, PREVIEW_H);
    lv_obj_set_style_radius(img, UI_SHAPE_LG, 0);
    lv_obj_set_style_clip_corner(img, true, 0);
    lv_obj_set_hidden(img, true);
    s_img = img;

    /* centred "no signal" block */
    lv_obj_t *col = lv_obj_create(p);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    s_empty = col;
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_center(col);

    lv_obj_t *badge = lv_obj_create(col);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 64, 64);
    lv_obj_set_style_radius(badge, UI_SHAPE_FULL, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
    lv_obj_clear_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *ic = ui_icon_create(badge, UI_ICON_CAMERA, UI_ICON_FONT,
                                  UI_COL_ON_SURFACE_VARIANT);
    lv_obj_center(ic);

    lv_obj_t *title = lv_label_create(col);
    lv_label_set_text(title, "No camera signal");
    lv_obj_set_style_text_font(title, UI_FONT_TITLE, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(UI_COL_ON_SURFACE), 0);

    lv_obj_t *cap = lv_label_create(col);
    lv_label_set_text(cap, "OV5647 / CSI");
    lv_obj_set_style_text_font(cap, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(cap, lv_color_hex(UI_COL_OUTLINE), 0);

    /* motion rectangles, drawn over the live frame; one pool of small
     * filled blocks for the moving regions plus a thin overall box */
    for (int i = 0; i < MOTION_RECT_MAX; i++) {
        lv_obj_t *r = lv_obj_create(p);
        lv_obj_remove_style_all(r);
        lv_obj_set_pos(r, 0, 0);
        lv_obj_set_size(r, 0, 0);
        lv_obj_set_style_bg_opa(r, 48, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(UI_COL_PRIMARY), 0);
        lv_obj_set_style_radius(r, 3, 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(r, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_set_hidden(r, true);
        s_motion_rect[i] = r;
    }

    lv_obj_t *box = lv_obj_create(p);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, 0, 0);
    lv_obj_set_size(box, 0, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(UI_COL_PRIMARY), 0);
    lv_obj_set_style_radius(box, 4, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_hidden(box, true);
    s_motion_box = box;

    /* tracked face: a second, brighter box; it only appears in FACE_LOCK */
    lv_obj_t *fb = lv_obj_create(p);
    lv_obj_remove_style_all(fb);
    lv_obj_set_pos(fb, 0, 0);
    lv_obj_set_size(fb, 0, 0);
    lv_obj_set_style_border_width(fb, 2, 0);
    lv_obj_set_style_border_color(fb, lv_color_hex(UI_COL_ACCENT_3), 0);
    lv_obj_set_style_radius(fb, 4, 0);
    lv_obj_set_style_bg_opa(fb, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(fb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(fb, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_hidden(fb, true);
    s_face_box = fb;
}

/* ------------------------------------------------------------- slider -- */
/* Compact Material 3 slider: thick track, thin tall handle and a gap of
 * background around the handle. LVGL's knob is always square and sized
 * from the object height, so the handle cannot be a built-in part: the
 * widget stays a normal lv_slider for value/drag, its built-in track and
 * knob are transparent, and the visuals are painted here. MAIN padding
 * is half the handle width so LVGL's drag mapping lines up with the
 * handle position computed below. */

typedef struct {
    int track_h;
    int handle_w;
    int handle_h;
    int gap;

    lv_obj_t *slider;
    lv_obj_t *value_lb;
    const char *fmt;
    void (*apply)(int);
} slider_t;

/* One track segment: rounded at the outer end, flat at the end facing the
 * handle (Material's small inside corner). */
static void md3_seg(lv_layer_t *layer, int32_t x1, int32_t x2, int32_t y1,
                    int32_t y2, int h, uint32_t color, bool round_l,
                    bool round_r)
{
    if (x2 <= x1) {
        return;
    }
    int32_t r = (y2 - y1 + 1) / 2;

    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.base.layer = layer;
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = lv_color_hex(color);
    d.radius = r;

    lv_area_t a = { x1, y1, x2, y2 };
    lv_draw_rect(layer, &d, &a);

    /* square off the end that meets the handle */
    if (!round_l && (x2 - x1) >= r) {
        d.radius = 0;
        a.x1 = x1;
        a.x2 = x1 + r;
        lv_draw_rect(layer, &d, &a);
    }
    if (!round_r && (x2 - x1) >= r) {
        d.radius = 0;
        a.x1 = x2 - r;
        a.x2 = x2;
        lv_draw_rect(layer, &d, &a);
    }
}

static void md3_slider_draw(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    slider_t *cfg = lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);

    lv_area_t c;
    lv_obj_get_coords(sl, &c);
    int32_t w = lv_area_get_width(&c);
    int32_t cy = c.y1 + lv_area_get_height(&c) / 2;

    int32_t vmin = lv_slider_get_min_value(sl);
    int32_t vmax = lv_slider_get_max_value(sl);
    int32_t span = vmax - vmin;
    int32_t val = lv_slider_get_value(sl);
    int32_t frac_q = span > 0
                         ? (int32_t)(((int64_t)(val - vmin) << 12) / span)
                         : 0;

    const int32_t half = cfg->handle_w / 2;
    int32_t cx = c.x1 + half +
                 (int32_t)(((int64_t)(w - cfg->handle_w) * frac_q) >> 12);

    int32_t y1 = cy - cfg->track_h / 2;
    int32_t y2 = y1 + cfg->track_h - 1;

    /* inactive: right of the handle */
    md3_seg(layer, cx + half + cfg->gap, c.x2, y1, y2, cfg->track_h,
            UI_COL_SECONDARY_CONTAINER, false, true);

    /* active: left of the handle */
    md3_seg(layer, c.x1, cx - half - cfg->gap, y1, y2, cfg->track_h,
            UI_COL_PRIMARY, true, false);

    /* handle: tall thin pill */
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.base.layer = layer;
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = lv_color_hex(UI_COL_PRIMARY);
    d.radius = half;

    lv_area_t a = {
        cx - half,
        cy - cfg->handle_h / 2,
        cx - half + cfg->handle_w - 1,
        cy - cfg->handle_h / 2 + cfg->handle_h - 1,
    };
    lv_draw_rect(layer, &d, &a);
}

static void slider_event(lv_event_t *e)
{
    slider_t *cfg = lv_event_get_user_data(e);
    int v = (int)lv_slider_get_value(lv_event_get_target(e));

    if (cfg->value_lb != NULL) {
        lv_label_set_text_fmt(cfg->value_lb, cfg->fmt, v);
    }
    if (cfg->apply != NULL) {
        cfg->apply(v);
    }
}

static void md3_slider_create(lv_obj_t *parent, slider_t *cfg, int min,
                              int max, int value)
{
    lv_obj_t *sl = lv_slider_create(parent);
    cfg->slider = sl;
    /* The MD3 visuals are painted by md3_slider_draw(); the built-in parts
     * only provide value handling and the drag hit area. */
    lv_obj_set_size(sl, LV_PCT(100), cfg->handle_h);
    lv_slider_set_range(sl, min, max);
    lv_slider_set_value(sl, value, LV_ANIM_OFF);

    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_KNOB);

    /* half the handle width: LVGL's drag mapping then tracks the handle */
    lv_obj_set_style_pad_left(sl, cfg->handle_w / 2, LV_PART_MAIN);
    lv_obj_set_style_pad_right(sl, cfg->handle_w / 2, LV_PART_MAIN);

    lv_obj_add_event_cb(sl, md3_slider_draw, LV_EVENT_DRAW_MAIN, cfg);
    lv_obj_add_event_cb(sl, slider_event, LV_EVENT_VALUE_CHANGED, cfg);
}

/* Slider block: name + live value on top, compact MD3 slider underneath. */
static lv_obj_t *slider_block(lv_obj_t *card, uint32_t icon,
                              const char *name, slider_t *cfg, int min,
                              int max, int value)
{
    lv_obj_t *box = lv_obj_create(card);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, LV_PCT(100), SLIDER_TOP_H + 2 + cfg->handle_h);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(box, 2, 0);

    lv_obj_t *top = ctl_row(box, icon, name, SLIDER_TOP_H);
    cfg->value_lb = lv_label_create(top);
    lv_label_set_text_fmt(cfg->value_lb, cfg->fmt, value);
    lv_obj_set_style_text_font(cfg->value_lb, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(cfg->value_lb,
                                lv_color_hex(UI_COL_ON_SURFACE_VARIANT), 0);

    md3_slider_create(box, cfg, min, max, value);
    return box;
}

/* ------------------------------------------------------- camera card -- */

/* MD3 switch: container-high track + light knob when off, primary track +
 * dark knob when on. */
static void style_switch(lv_obj_t *sw)
{
    lv_obj_set_size(sw, 40, 22);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH),
                              0);
    lv_obj_set_style_radius(sw, UI_SHAPE_FULL, 0);
    lv_obj_set_style_pad_all(sw, 3, 0);

    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER,
                            LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COL_PRIMARY),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_radius(sw, UI_SHAPE_FULL,
                            LV_PART_INDICATOR | LV_STATE_CHECKED);

    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COL_ON_SURFACE_VARIANT),
                              LV_PART_KNOB);
    lv_obj_set_style_radius(sw, UI_SHAPE_FULL, LV_PART_KNOB);
    lv_obj_set_style_bg_color(sw, lv_color_hex(UI_COL_ON_PRIMARY),
                              LV_PART_KNOB | LV_STATE_CHECKED);
}

void ui_camera_view_transform(bool *mirror, bool *flip)
{
    if (mirror != NULL) {
        *mirror = s_mirror;
    }
    if (flip != NULL) {
        *flip = s_flip;
    }
}

void ui_camera_view_set(bool mirror, bool flip)
{
    s_mirror = mirror;
    s_flip = flip;
    ui_camera_ctl_mirror(mirror);
    ui_camera_ctl_vflip(flip);
    if (s_mirror_sw != NULL) {
        if (mirror) {
            lv_obj_add_state(s_mirror_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_mirror_sw, LV_STATE_CHECKED);
        }
    }
    if (s_flip_sw != NULL) {
        if (flip) {
            lv_obj_add_state(s_flip_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_flip_sw, LV_STATE_CHECKED);
        }
    }
}

static bool switch_on(lv_event_t *e)
{
    return lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
}

static lv_obj_t *switch_row(lv_obj_t *card, uint32_t icon, const char *name,
                            bool on, lv_event_cb_t cb)
{
    lv_obj_t *row = ctl_row(card, icon, name, SWITCH_ROW_H);
    lv_obj_t *sw = lv_switch_create(row);
    style_switch(sw);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

/* Every control writes the live value into the settings store; the flush
 * timer batches the NVS/file writes (a slider drag would otherwise hit the
 * flash on every pixel). */
static void settings_save(void)
{
    if (!s_applying) {
        settings_touch();
    }
}

static void mirror_event(lv_event_t *e)
{
    s_mirror = switch_on(e);
    ui_camera_ctl_mirror(s_mirror);
    settings_mut()->mirror = s_mirror ? 1 : 0;
    settings_save();
}

static void flip_event(lv_event_t *e)
{
    s_flip = switch_on(e);
    ui_camera_ctl_vflip(s_flip);
    settings_mut()->flip = s_flip ? 1 : 0;
    settings_save();
}

static void testpat_event(lv_event_t *e)
{
    const bool on = switch_on(e);
    ui_camera_ctl_test_pattern(on);
    settings_mut()->test_pattern = on ? 1 : 0;
    settings_save();
}

static void zoom_apply(int v)
{
    s_zoom = v;
    ui_camera_ctl_zoom(v);
    settings_mut()->zoom = (int16_t)v;
    settings_save();
}

static void exposure_apply(int v)
{
    s_exp_val = v;
    ui_camera_ctl_exposure(v);
    settings_mut()->exposure = (int16_t)v;
    settings_save();
}

static void brightness_apply(int v)
{
    ui_camera_ctl_brightness(v);
    settings_mut()->brightness = (int16_t)v;
    settings_save();
}

static void contrast_apply(int v)
{
    ui_camera_ctl_contrast(v);
    settings_mut()->contrast = (int16_t)v;
    settings_save();
}

static void saturation_apply(int v)
{
    ui_camera_ctl_saturation(v);
    settings_mut()->saturation = (int16_t)v;
    settings_save();
}

static void auto_exposure_event(lv_event_t *e)
{
    const bool on = switch_on(e);
    lv_obj_set_hidden(s_exp_box, on);
    ui_camera_ctl_exposure_auto(on);
    if (!on) {
        ui_camera_ctl_exposure(s_exp_val);
    }
    settings_mut()->auto_exposure = on ? 1 : 0;
    settings_save();
}

static slider_t s_exp_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d",
    .apply = exposure_apply,
};

static slider_t s_bright_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d",
    .apply = brightness_apply,
};

static slider_t s_contrast_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d%%",
    .apply = contrast_apply,
};

static slider_t s_sat_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d%%",
    .apply = saturation_apply,
};

static slider_t s_zoom_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d%%",
    .apply = zoom_apply,
};

static void switch_set(lv_obj_t *sw, bool on)
{
    if (sw == NULL) {
        return;
    }
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
    }
}

static void slider_set(slider_t *cfg, int value)
{
    if (cfg->slider != NULL) {
        lv_slider_set_value(cfg->slider, value, LV_ANIM_OFF);
    }
    if (cfg->value_lb != NULL) {
        lv_label_set_text_fmt(cfg->value_lb, cfg->fmt, value);
    }
}

static void build_camera_settings(lv_obj_t *scr)
{
    const settings_t *st = settings_get();

    lv_obj_t *card = panel(scr, RIGHT_X, CONTENT_Y, RIGHT_W, CONTENT_H,
                           UI_COL_SURFACE_CONTAINER);
    stack(card, CARD_PAD);

    (void)card_header(card, UI_ICON_CAMERA, "Camera settings", NULL);

    s_auto_sw = switch_row(card, UI_ICON_SUNNY, "Auto exposure",
                           st->auto_exposure != 0, auto_exposure_event);

    /* Manual exposure level is only useful when auto is off. Hidden in a
     * flex column, it takes no space until the switch flips. */
    s_exp_val = st->exposure;
    s_exp_box = slider_block(card, UI_ICON_BRIGHTNESS, "Exposure",
                             &s_exp_slider,
                             UI_CAMERA_EXPOSURE_MIN, UI_CAMERA_EXPOSURE_MAX,
                             st->exposure);
    lv_obj_set_hidden(s_exp_box, st->auto_exposure != 0);

    (void)slider_block(card, UI_ICON_LIGHT_MODE, "Brightness",
                       &s_bright_slider,
                       UI_CAMERA_BRIGHTNESS_MIN, UI_CAMERA_BRIGHTNESS_MAX,
                       st->brightness);

    (void)slider_block(card, UI_ICON_TUNE, "Contrast", &s_contrast_slider,
                       UI_CAMERA_CONTRAST_MIN, UI_CAMERA_CONTRAST_MAX,
                       st->contrast);

    (void)slider_block(card, UI_ICON_EQUALIZER, "Saturation", &s_sat_slider,
                       UI_CAMERA_SATURATION_MIN, UI_CAMERA_SATURATION_MAX,
                       st->saturation);

    (void)slider_block(card, UI_ICON_SEARCH, "Zoom", &s_zoom_slider,
                       UI_CAMERA_ZOOM_MIN, UI_CAMERA_ZOOM_MAX, st->zoom);

    s_zoom = st->zoom;
    s_mirror = st->mirror != 0;
    s_flip = st->flip != 0;
    s_mirror_sw = switch_row(card, UI_ICON_VISIBLE, "Mirror", s_mirror,
                             mirror_event);
    s_flip_sw = switch_row(card, UI_ICON_REFRESH, "Flip", s_flip, flip_event);
    s_testpat_sw = switch_row(card, UI_ICON_GRID, "Test pattern",
                              st->test_pattern != 0, testpat_event);
}

/* ------------------------------------------------------- motion card -- */

static void motion_enable_event(lv_event_t *e)
{
    const bool on = switch_on(e);
    motion_set_enabled(on);
    settings_mut()->motion_enabled = on ? 1 : 0;
    settings_save();
    if (s_motion_info != NULL) {
        lv_label_set_text(s_motion_info,
                          on ? "No motion" : "Motion detection is off");
    }
}

static void motion_sens_apply(int v)
{
    motion_set_sensitivity(v);
    settings_mut()->motion_sensitivity = (int16_t)v;
    settings_save();
}

static slider_t s_sens_slider = {
    .track_h = 8,
    .handle_w = 4,
    .handle_h = 22,
    .gap = 4,
    .fmt = "%d%%",
    .apply = motion_sens_apply,
};

/* Apply the stored values to the running camera and to the (possibly not
 * yet built) controls. Startup calls this after the LP core is up so the
 * sensor settings are actually delivered; the screen itself is built on
 * first visit and reads the same store. */
void ui_camera_apply_settings(void)
{
    const settings_t *st = settings_get();

    s_applying = true;

    motion_set_enabled(st->motion_enabled != 0);
    motion_set_sensitivity(st->motion_sensitivity);

    s_exp_val = st->exposure;
    s_zoom = st->zoom;

    ui_camera_view_set(st->mirror != 0, st->flip != 0);
    ui_camera_ctl_zoom(st->zoom);
    ui_camera_ctl_exposure_auto(st->auto_exposure != 0);
    if (!st->auto_exposure) {
        ui_camera_ctl_exposure(st->exposure);
    }
    ui_camera_ctl_brightness(st->brightness);
    ui_camera_ctl_contrast(st->contrast);
    ui_camera_ctl_saturation(st->saturation);
    ui_camera_ctl_test_pattern(st->test_pattern != 0);

    switch_set(s_auto_sw, st->auto_exposure != 0);
    switch_set(s_testpat_sw, st->test_pattern != 0);
    if (s_exp_box != NULL) {
        lv_obj_set_hidden(s_exp_box, st->auto_exposure != 0);
    }
    switch_set(s_motion_sw, st->motion_enabled != 0);

    slider_set(&s_exp_slider, st->exposure);
    slider_set(&s_bright_slider, st->brightness);
    slider_set(&s_contrast_slider, st->contrast);
    slider_set(&s_sat_slider, st->saturation);
    slider_set(&s_zoom_slider, st->zoom);
    slider_set(&s_sens_slider, st->motion_sensitivity);

    s_applying = false;
}

static void show_rect(lv_obj_t *r, bool show, int x, int y, int w, int h)
{
    if (!show) {
        lv_obj_set_hidden(r, true);
        return;
    }
    lv_obj_set_pos(r, x, y);
    lv_obj_set_size(r, w, h);
    lv_obj_set_hidden(r, false);
}

static void motion_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_motion_pill == NULL || s_motion_lb == NULL) {
        return;
    }

    motion_status_t st = motion_status();
    const bool active = st.enabled && st.active;

    lv_obj_set_style_bg_color(
        s_motion_pill,
        lv_color_hex(active ? UI_COL_PRIMARY
                            : UI_COL_SURFACE_CONTAINER_HIGH), 0);
    lv_obj_set_style_text_color(
        s_motion_lb,
        lv_color_hex(active ? UI_COL_ON_PRIMARY
                            : UI_COL_ON_SURFACE_VARIANT), 0);

    if (!st.enabled) {
        lv_label_set_text(s_motion_lb, "Off");
        if (s_motion_info != NULL) {
            lv_label_set_text(s_motion_info, "Motion detection is off");
        }
    } else if (active) {
        lv_label_set_text(s_motion_lb, "Motion");
        if (s_motion_info != NULL) {
            if (st.bbox_w > 0 && st.bbox_h > 0) {
                lv_label_set_text_fmt(
                    s_motion_info, "x %d y %d  %dx%d  %d cells",
                    st.bbox_x, st.bbox_y, st.bbox_w, st.bbox_h, st.cells);
            } else {
                lv_label_set_text_fmt(s_motion_info, "%d cells changed",
                                      st.cells);
            }
        }
    } else {
        lv_label_set_text(s_motion_lb, "Idle");
        if (s_motion_info != NULL) {
            lv_label_set_text(s_motion_info, "No motion");
        }
    }

    /* paint the moving regions and the overall box over the preview */
    int shown = 0;
    if (active) {
        motion_region_t regions[MOTION_RECT_MAX];
        const int n = motion_regions(regions, MOTION_RECT_MAX);

        for (int i = 0; i < n && i < MOTION_RECT_MAX; i++) {
            motion_view_rect_t vr;
            motion_map_to_view(regions[i].nx, regions[i].ny,
                               regions[i].nw, regions[i].nh,
                               s_zoom, s_mirror, s_flip,
                               UI_CAMERA_PREVIEW_W, UI_CAMERA_PREVIEW_H,
                               &vr);
            show_rect(s_motion_rect[i], true, vr.x, vr.y, vr.w, vr.h);
            shown++;
        }
    }
    for (int i = shown; i < MOTION_RECT_MAX; i++) {
        show_rect(s_motion_rect[i], false, 0, 0, 0, 0);
    }

    if (s_motion_box != NULL) {
        if (active && st.bbox_w > 0 && st.bbox_h > 0) {
            motion_view_rect_t vr;
            motion_map_to_view(st.bbox_nx, st.bbox_ny, st.bbox_nw,
                               st.bbox_nh, s_zoom, s_mirror, s_flip,
                               UI_CAMERA_PREVIEW_W, UI_CAMERA_PREVIEW_H,
                               &vr);
            show_rect(s_motion_box, true, vr.x, vr.y, vr.w, vr.h);
        } else {
            show_rect(s_motion_box, false, 0, 0, 0, 0);
        }
    }

    /* face lock box (already predicted to now by face_track_state) */
    if (s_face_box != NULL) {
        face_state_t fs;
        face_track_state((uint32_t)(esp_timer_get_time() / 1000), &fs);
        if (fs.face && fs.locked && fs.nw > 0 && fs.nh > 0) {
            motion_view_rect_t vr;
            motion_map_to_view(fs.nx, fs.ny, fs.nw, fs.nh,
                               s_zoom, s_mirror, s_flip,
                               UI_CAMERA_PREVIEW_W, UI_CAMERA_PREVIEW_H,
                               &vr);
            show_rect(s_face_box, true, vr.x, vr.y, vr.w, vr.h);
        } else {
            show_rect(s_face_box, false, 0, 0, 0, 0);
        }
    }
}

static void build_motion(lv_obj_t *scr)
{
    lv_obj_t *card = panel(scr, MARGIN_X, MOTION_Y, LEFT_W, MOTION_H,
                           UI_COL_SURFACE_CONTAINER);
    stack(card, CARD_PAD);

    s_motion_pill = card_header(card, UI_ICON_SENSORS, "Motion detection",
                                "Idle");
    s_motion_lb = lv_obj_get_child(s_motion_pill, 0);

    s_motion_sw = switch_row(card, UI_ICON_CHECK, "Enable",
                             motion_get_enabled(), motion_enable_event);

    (void)slider_block(card, UI_ICON_SPEED, "Sensitivity", &s_sens_slider,
                       0, 100, motion_get_sensitivity());

    s_motion_info = lv_label_create(card);
    lv_label_set_text(s_motion_info, "No motion");
    lv_obj_set_width(s_motion_info, LV_PCT(100));
    lv_label_set_long_mode(s_motion_info, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_motion_info, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(s_motion_info,
                                lv_color_hex(UI_COL_OUTLINE), 0);
}

/* ------------------------------------------------------- live frames -- */

void ui_camera_frame(const void *rgb888, int w, int h)
{
    if (s_img == NULL || rgb888 == NULL || w <= 0 || h <= 0) {
        return;
    }

    /* The source buffer is referenced, not copied: the platform must
     * keep it stable until the next call. Frames arrive double-buffered,
     * so re-point the canvas whenever the buffer changes. */
    if (rgb888 != s_buf || w != s_fw || h != s_fh) {
        s_buf = rgb888;
        s_fw = w;
        s_fh = h;
        lv_canvas_set_buffer(s_img, (void *)rgb888, w, h,
                             LV_COLOR_FORMAT_RGB888);
        lv_image_set_scale_x(s_img,
                             (uint32_t)UI_CAMERA_PREVIEW_W * 256u / (uint32_t)w);
        lv_image_set_scale_y(s_img,
                             (uint32_t)UI_CAMERA_PREVIEW_H * 256u / (uint32_t)h);
    }

    if (!s_live) {
        s_live = true;
        lv_obj_set_hidden(s_img, false);
        lv_obj_set_hidden(s_empty, true);
    }
    lv_obj_invalidate(s_img);
}

/* -------------------------------------------------------------- entry -- */

void ui_camera_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);

        ui_tabs_build(s_scr, 1);

        build_preview(s_scr);
        build_motion(s_scr);
        build_camera_settings(s_scr);

        s_motion_timer = lv_timer_create(motion_timer_cb, 200, NULL);
    }
    lv_screen_load(s_scr);
}
