/* Compact Material 3 slider (see ui_slider.h).
 *
 * LVGL's knob is always square and sized from the object height, so the
 * MD3 handle cannot be a built-in part. MAIN padding is half the handle
 * width so LVGL's drag mapping lines up with the handle position computed
 * below. */
#include "ui_slider.h"

#include <stdbool.h>

#include "ui_icons.h"
#include "ui_theme.h"

#define SLIDER_TOP_H 24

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
    ui_slider_t *cfg = lv_event_get_user_data(e);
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

    /* Disabled sliders (e.g. a fixed manual control while auto is on) are
     * drawn with the outline roles instead of the interactive accents. */
    const bool disabled = lv_obj_has_state(sl, LV_STATE_DISABLED);
    const uint32_t active_col = disabled ? UI_COL_OUTLINE : UI_COL_PRIMARY;
    const uint32_t track_col = disabled ? UI_COL_OUTLINE_VARIANT
                                        : UI_COL_SECONDARY_CONTAINER;

    /* inactive: right of the handle */
    md3_seg(layer, cx + half + cfg->gap, c.x2, y1, y2, cfg->track_h,
            track_col, false, true);

    /* active: left of the handle */
    md3_seg(layer, c.x1, cx - half - cfg->gap, y1, y2, cfg->track_h,
            active_col, true, false);

    /* handle: tall thin pill */
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.base.layer = layer;
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = lv_color_hex(active_col);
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
    ui_slider_t *cfg = lv_event_get_user_data(e);
    int v = (int)lv_slider_get_value(lv_event_get_target(e));

    if (cfg->value_lb != NULL) {
        lv_label_set_text_fmt(cfg->value_lb, cfg->fmt != NULL ? cfg->fmt
                                                              : "%d", v);
    }
    if (cfg->apply != NULL) {
        cfg->apply(v);
    }
}

lv_obj_t *ui_slider_create(lv_obj_t *parent, ui_slider_t *cfg, int min,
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
    return sl;
}

void ui_slider_set(ui_slider_t *cfg, int value)
{
    if (cfg->slider != NULL) {
        lv_slider_set_value(cfg->slider, value, LV_ANIM_OFF);
    }
    if (cfg->value_lb != NULL) {
        lv_label_set_text_fmt(cfg->value_lb, cfg->fmt != NULL ? cfg->fmt
                                                              : "%d", value);
    }
}

static lv_obj_t *slider_top_row(lv_obj_t *parent, uint32_t icon,
                                const char *name, int h)
{
    lv_obj_t *row = lv_obj_create(parent);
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

lv_obj_t *ui_slider_block(lv_obj_t *parent, uint32_t icon, const char *name,
                          ui_slider_t *cfg, int min, int max, int value)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, LV_PCT(100), SLIDER_TOP_H + 2 + cfg->handle_h);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(box, 2, 0);

    lv_obj_t *top = slider_top_row(box, icon, name, SLIDER_TOP_H);
    cfg->value_lb = lv_label_create(top);
    lv_label_set_text_fmt(cfg->value_lb, cfg->fmt != NULL ? cfg->fmt : "%d",
                          value);
    lv_obj_set_style_text_font(cfg->value_lb, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(cfg->value_lb,
                                lv_color_hex(UI_COL_ON_SURFACE_VARIANT), 0);

    ui_slider_create(box, cfg, min, max, value);
    return box;
}
