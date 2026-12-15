/* Sound tab: volume and mute controls (see menus.h).
 *
 * The board's ES8311 codec driver is not wired into the firmware yet; this
 * screen owns the user-facing volume/mute controls and persists them in the
 * settings store so the output stage can pick them up once it exists. All
 * controls use the shared theme roles, fixed layout and no scrolling.
 *
 * Layout (800x480, shared tab bar on top):
 *
 *   +--------------------------------+  +----------------------+
 *   | Output volume          [Live]  |  | Audio output         |
 *   |                                |  | Codec        ES8311  |
 *   | 60%                            |  | Bus       I2C 0x18   |
 *   | [------------o----------]      |  | Playback  pending    |
 *   | [25] [50] [75] [100]           |  |                      |
 *   | Mute                    [ o]   |  | note                 |
 *   +--------------------------------+  +----------------------+ */

#include "sound.h"

#include <stdio.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"
#include "settings.h"

#include "display_config.h"

#define MARGIN_X      8
#define MARGIN_TOP    6
#define MARGIN_BOTTOM 8
#define GAP           8
#define CONTENT_Y     (UI_TABS_BAR_H + MARGIN_TOP)
#define CONTENT_H     (DISPLAY_V_RES - CONTENT_Y - MARGIN_BOTTOM)
#define LEFT_W        480
#define RIGHT_X       (MARGIN_X + LEFT_W + GAP)
#define RIGHT_W       (DISPLAY_H_RES - RIGHT_X - MARGIN_X)

#define CARD_PAD      12
#define ROW_GAP       10
#define HEADER_H      24
#define SWITCH_ROW_H  26
#define BTN_H         36

static lv_obj_t *s_scr;
static lv_obj_t *s_val_lb;
static lv_obj_t *s_slider;
static lv_obj_t *s_mute_sw;
static lv_obj_t *s_state_pill;
static lv_obj_t *s_state_lb;

/* ------------------------------------------------------------ helpers -- */

static lv_obj_t *card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, UI_SHAPE_LG, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
    lv_obj_set_style_pad_all(p, CARD_PAD, 0);
    lv_obj_set_style_pad_row(p, ROW_GAP, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(p, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    return p;
}

static lv_obj_t *row(lv_obj_t *parent, int h)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), h);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 8, 0);
    return r;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text,
                       const lv_font_t *font, uint32_t color)
{
    lv_obj_t *lb = lv_label_create(parent);
    lv_label_set_text(lb, text);
    lv_obj_set_style_text_font(lb, font, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(color), 0);
    return lb;
}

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
    lv_obj_t *lb = label(p, text, UI_FONT_LABEL, fg);
    (void)lb;
    return p;
}

static lv_obj_t *card_header(lv_obj_t *c, uint32_t icon, const char *title,
                             const char *tag)
{
    lv_obj_t *r = row(c, HEADER_H);
    ui_icon_create(r, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *lb = label(r, title, UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(lb, 1);
    if (tag == NULL) {
        return NULL;
    }
    return pill(r, UI_COL_SURFACE_CONTAINER_HIGH, tag,
                UI_COL_ON_SURFACE_VARIANT);
}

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

static lv_obj_t *action(lv_obj_t *parent, int w, int h, const char *text,
                        lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, UI_SHAPE_MD, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
    lv_obj_set_style_bg_color(btn,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lb = lv_label_create(btn);
    lv_label_set_text(lb, text);
    lv_obj_set_style_text_font(lb, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_center(lb);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    return btn;
}

/* ------------------------------------------------------------ actions -- */

static void update_volume_widgets(void)
{
    const settings_t *st = settings_get();
    const bool muted = st->sound_muted != 0;
    if (s_val_lb != NULL) {
        lv_label_set_text_fmt(s_val_lb, "%d%%", (int)st->sound_volume);
        lv_obj_set_style_text_color(s_val_lb,
            lv_color_hex(muted ? UI_COL_OUTLINE : UI_COL_ON_SURFACE), 0);
    }
    if (s_slider != NULL && lv_slider_get_value(s_slider) !=
                               st->sound_volume) {
        lv_slider_set_value(s_slider, st->sound_volume, LV_ANIM_OFF);
    }
    if (s_mute_sw != NULL) {
        if (muted) {
            lv_obj_add_state(s_mute_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_mute_sw, LV_STATE_CHECKED);
        }
    }
    if (s_state_lb != NULL) {
        lv_label_set_text(s_state_lb, muted ? "Muted" : "Live");
    }
    if (s_state_pill != NULL) {
        lv_obj_set_style_bg_color(s_state_pill,
            lv_color_hex(muted ? UI_COL_SURFACE_CONTAINER_HIGH
                               : UI_COL_PRIMARY_CONTAINER), 0);
        lv_obj_set_style_text_color(s_state_lb,
            lv_color_hex(muted ? UI_COL_ON_SURFACE_VARIANT
                               : UI_COL_ON_PRIMARY_CONTAINER), 0);
    }
}

static void volume_event(lv_event_t *e)
{
    const int v = (int)lv_slider_get_value(lv_event_get_target(e));
    settings_mut()->sound_volume = (int16_t)v;
    settings_touch();
    update_volume_widgets();
}

static void preset_event(lv_event_t *e)
{
    const int v = (int)(intptr_t)lv_event_get_user_data(e);
    settings_mut()->sound_volume = (int16_t)v;
    settings_touch();
    update_volume_widgets();
}

static void mute_event(lv_event_t *e)
{
    const bool muted = lv_obj_has_state(lv_event_get_target(e),
                                        LV_STATE_CHECKED);
    settings_mut()->sound_muted = muted ? 1 : 0;
    settings_touch();
    update_volume_widgets();
}

/* ------------------------------------------------------------- build -- */

static lv_obj_t *info_row(lv_obj_t *c, uint32_t icon, const char *name,
                          const char *value, uint32_t value_color)
{
    lv_obj_t *r = row(c, 32);
    ui_icon_create(r, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *n = label(r, name, UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(n, 1);
    label(r, value, UI_FONT_LABEL, value_color);
    return r;
}

static void build_volume(lv_obj_t *scr)
{
    const settings_t *st = settings_get();
    lv_obj_t *c = card(scr, MARGIN_X, CONTENT_Y, LEFT_W, CONTENT_H);

    s_state_pill = card_header(c, UI_ICON_VOLUME, "Output volume",
                               st->sound_muted ? "Muted" : "Live");
    s_state_lb = lv_obj_get_child(s_state_pill, 0);

    s_val_lb = label(c, "60%", UI_FONT_HEADLINE, UI_COL_ON_SURFACE);

    s_slider = lv_slider_create(c);
    lv_obj_set_width(s_slider, LV_PCT(100));
    lv_obj_set_height(s_slider, 32);
    lv_slider_set_range(s_slider, 0, 100);
    lv_slider_set_value(s_slider, st->sound_volume, LV_ANIM_OFF);
    lv_obj_set_style_bg_opa(s_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider,
        lv_color_hex(UI_COL_SECONDARY_CONTAINER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_slider, UI_SHAPE_FULL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(UI_COL_PRIMARY),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_slider, UI_SHAPE_FULL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(UI_COL_PRIMARY),
                              LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider, volume_event, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *presets = row(c, BTN_H);
    static const int PRESETS[] = { 25, 50, 75, 100 };
    for (unsigned i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        char txt[8];
        snprintf(txt, sizeof(txt), "%d%%", PRESETS[i]);
        lv_obj_t *b = action(presets, LV_SIZE_CONTENT, BTN_H, txt,
                             preset_event, (void *)(intptr_t)PRESETS[i]);
        lv_obj_set_flex_grow(b, 1);
    }

    lv_obj_t *mute = row(c, SWITCH_ROW_H);
    ui_icon_create(mute, UI_ICON_VOLUME, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *ml = label(mute, "Mute", UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(ml, 1);
    s_mute_sw = lv_switch_create(mute);
    style_switch(s_mute_sw);
    lv_obj_add_event_cb(s_mute_sw, mute_event, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *cap = label(c,
        "Volume and mute are saved with your settings.", UI_FONT_LABEL,
        UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(cap, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(cap, LV_PCT(100));

    update_volume_widgets();
}

static void build_output(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, CONTENT_Y, RIGHT_W, CONTENT_H);
    (void)card_header(c, UI_ICON_EQUALIZER, "Audio output", NULL);

    info_row(c, UI_ICON_SOUND, "Codec", "ES8311",
             UI_COL_ON_SURFACE_VARIANT);
    info_row(c, UI_ICON_SETTINGS, "Bus", "I2C 0x18",
             UI_COL_ON_SURFACE_VARIANT);
    info_row(c, UI_ICON_CHECK, "Playback", "Pending",
             UI_COL_ON_SURFACE_VARIANT);

    lv_obj_t *note = label(c,
        "Playback follows once the codec output stage is wired; the controls "
        "on the left already store the chosen level.",
        UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(note, LV_PCT(100));
}

void ui_sound_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);
        ui_tabs_build(s_scr, 2);
        build_volume(s_scr);
        build_output(s_scr);
    }
    lv_screen_load(s_scr);
}
