/* Sound tab: output volume/mute and local microphone controls (menus.h).
 *
 * Output: the ES8311 codec driver is wired on the LP core for capture
 * (LP I2C 0x18, see lp/periph/audio.c); playback is not implemented yet, so
 * the volume and mute controls persist the user's choice for the future
 * output stage without claiming it is live. Microphone capture runs on the
 * HP core over I2S0 and is controlled through mic.h.
 *
 * All controls use the shared theme roles, a fixed layout and no scrolling.
 *
 * Layout (800x480, shared tab bar on top):
 *
 *   +-------------------------------+  +--------------------+
 *   | Output volume          [Live] |  | Audio codec        |
 *   | 60%                           |  | Codec        ES8311|
 *   | [------------o----------]     |  | Bus     LP I2C 0x18|
 *   | [25] [50] [75] [100]          |  | Input I2S0 16 kHz  |
 *   | Mute                    [ o]  |  | Capture       Active|
 *   +-------------------------------+  +--------------------+
 *   | Microphone             [Idle] |  | Listening          |
 *   | Input level     -62 dBFS      |  | Level      -62 dBFS|
 *   | Gain                   60%    |  | Noise floor -68 dB |
 *   | [------------o----------]     |  | Threshold  -56 dB  |
 *   | Auto threshold          [o ]  |  | State          Idle|
 *   | Threshold          -50 dB     |  |                    |
 *   | [--------o---------------]    |  |                    |
 *   | Mic capture pauses in dark    |  |                    |
 *   | sleep; saved with settings.   |  |                    |
 *   +-------------------------------+  +--------------------+ */
#include "sound.h"

#include <stdio.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "ui_slider.h"
#include "tabs.h"
#include "settings.h"
#include "mic.h"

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

#define VOLUME_H      160
#define MIC_Y         (CONTENT_Y + VOLUME_H + GAP)
#define MIC_H         (CONTENT_H - VOLUME_H - GAP)
#define CODEC_H       204
#define LISTEN_Y      (CONTENT_Y + CODEC_H + GAP)
#define LISTEN_H      (CONTENT_H - CODEC_H - GAP)

#define HEADER_H      24
#define INFO_ROW_H    26
#define PRESET_H      28
#define SWITCH_ROW_H  24
#define SLIDER_TOP_H  18

static lv_obj_t *s_scr;
static lv_obj_t *s_val_lb;
static void volume_apply(int v);
static ui_slider_t s_volume_slider = {
    .track_h = 7,
    .handle_w = 4,
    .handle_h = 20,
    .gap = 4,
    .fmt = "%d%%",
    .apply = volume_apply,
};
static lv_obj_t *s_mute_sw;
static lv_obj_t *s_state_pill;
static lv_obj_t *s_state_lb;

/* Microphone controls + live status labels. */
static lv_obj_t *s_mic_pill;
static lv_obj_t *s_mic_pill_lb;
static lv_obj_t *s_mic_level_lb;
static lv_obj_t *s_level_lb;
static lv_obj_t *s_noise_lb;
static lv_obj_t *s_thresh_lb;
static lv_obj_t *s_listen_lb;
static lv_obj_t *s_capture_lb;
static lv_obj_t *s_auto_sw;
static lv_obj_t *s_thr_box;
static void gain_apply(int v);
static void threshold_apply(int v);
static ui_slider_t s_gain_slider = {
    .track_h = 7,
    .handle_w = 4,
    .handle_h = 20,
    .gap = 4,
    .fmt = "%d%%",
    .apply = gain_apply,
};
static ui_slider_t s_threshold_slider = {
    .track_h = 7,
    .handle_w = 4,
    .handle_h = 20,
    .gap = 4,
    .fmt = "%d dB",
    .apply = threshold_apply,
};

/* ------------------------------------------------------------ helpers -- */

static lv_obj_t *card(lv_obj_t *parent, int x, int y, int w, int h,
                      int pad, int gap)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, UI_SHAPE_LG, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
    lv_obj_set_style_pad_all(p, pad, 0);
    lv_obj_set_style_pad_row(p, gap, 0);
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

/* Compact slider block: name + value on one line, shared ui_slider below. */
static lv_obj_t *compact_slider(lv_obj_t *parent, const char *name,
                                ui_slider_t *cfg, int min, int max,
                                int value)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, LV_PCT(100), SLIDER_TOP_H + 2 + cfg->handle_h);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(box, 2, 0);

    lv_obj_t *top = row(box, SLIDER_TOP_H);
    lv_obj_t *lb = label(top, name, UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_flex_grow(lb, 1);
    cfg->value_lb = lv_label_create(top);
    lv_label_set_text_fmt(cfg->value_lb, cfg->fmt != NULL ? cfg->fmt : "%d",
                          value);
    lv_obj_set_style_text_font(cfg->value_lb, UI_FONT_LABEL, 0);
    lv_obj_set_style_text_color(cfg->value_lb,
                                lv_color_hex(UI_COL_ON_SURFACE), 0);

    ui_slider_create(box, cfg, min, max, value);
    return box;
}

static lv_obj_t *info_row(lv_obj_t *c, uint32_t icon, const char *name,
                          const char *value, uint32_t value_color,
                          lv_obj_t **value_out)
{
    lv_obj_t *r = row(c, INFO_ROW_H);
    ui_icon_create(r, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *n = label(r, name, UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(n, 1);
    lv_obj_t *v = label(r, value, UI_FONT_LABEL, value_color);
    if (value_out != NULL) {
        *value_out = v;
    }
    return r;
}

static int round_db(float db)
{
    return db >= 0.0f ? (int)(db + 0.5f) : (int)(db - 0.5f);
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
    if (s_volume_slider.slider != NULL &&
        lv_slider_get_value(s_volume_slider.slider) != st->sound_volume) {
        ui_slider_set(&s_volume_slider, st->sound_volume);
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

static void update_mic_status(void)
{
    mic_status_t ms;
    mic_get_status(&ms);

    if (s_mic_level_lb != NULL) {
        lv_label_set_text_fmt(s_mic_level_lb, "%d dBFS",
                              round_db(ms.level_dbfs));
    }
    if (s_level_lb != NULL) {
        lv_label_set_text_fmt(s_level_lb, "%d dBFS",
                              round_db(ms.level_dbfs));
    }
    if (s_noise_lb != NULL) {
        lv_label_set_text_fmt(s_noise_lb, "%d dBFS",
                              round_db(ms.noise_dbfs));
    }
    if (s_thresh_lb != NULL) {
        lv_label_set_text_fmt(s_thresh_lb, "%d dBFS",
                              round_db(ms.threshold_dbfs));
    }
    if (s_listen_lb != NULL) {
        lv_label_set_text(s_listen_lb,
                          !ms.active ? "Offline"
                                     : (ms.listening ? "Listening" : "Idle"));
    }
    if (s_capture_lb != NULL) {
        lv_label_set_text(s_capture_lb, ms.active ? "Active" : "Offline");
        lv_obj_set_style_text_color(s_capture_lb,
            lv_color_hex(ms.active ? UI_COL_ON_SURFACE_VARIANT
                                   : UI_COL_OUTLINE), 0);
    }
    if (s_mic_pill_lb != NULL) {
        const char *text;
        uint32_t bg;
        uint32_t fg;
        if (!ms.active) {
            text = "Offline";
            bg = UI_COL_SURFACE_CONTAINER_HIGH;
            fg = UI_COL_ON_SURFACE_VARIANT;
        } else if (ms.listening) {
            text = "Listening";
            bg = UI_COL_PRIMARY_CONTAINER;
            fg = UI_COL_ON_PRIMARY_CONTAINER;
        } else {
            text = "Idle";
            bg = UI_COL_SURFACE_CONTAINER_HIGH;
            fg = UI_COL_ON_SURFACE_VARIANT;
        }
        lv_label_set_text(s_mic_pill_lb, text);
        lv_obj_set_style_text_color(s_mic_pill_lb, lv_color_hex(fg), 0);
        if (s_mic_pill != NULL) {
            lv_obj_set_style_bg_color(s_mic_pill, lv_color_hex(bg), 0);
        }
    }
}

static void update_mic_widgets(void)
{
    const settings_t *st = settings_get();
    const bool auto_threshold = st->mic_threshold_mode == 0;

    if (s_gain_slider.slider != NULL &&
        lv_slider_get_value(s_gain_slider.slider) != st->mic_gain) {
        ui_slider_set(&s_gain_slider, st->mic_gain);
    }
    if (s_threshold_slider.slider != NULL &&
        lv_slider_get_value(s_threshold_slider.slider) !=
            st->mic_threshold_db) {
        ui_slider_set(&s_threshold_slider, st->mic_threshold_db);
    }
    if (s_auto_sw != NULL) {
        if (auto_threshold) {
            lv_obj_add_state(s_auto_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(s_auto_sw, LV_STATE_CHECKED);
        }
    }
    if (s_thr_box != NULL) {
        lv_obj_set_style_opa(s_thr_box,
            auto_threshold ? LV_OPA_50 : LV_OPA_COVER, 0);
    }
    if (s_threshold_slider.slider != NULL) {
        if (auto_threshold) {
            lv_obj_add_state(s_threshold_slider.slider, LV_STATE_DISABLED);
            lv_obj_clear_flag(s_threshold_slider.slider,
                              LV_OBJ_FLAG_CLICKABLE);
        } else {
            lv_obj_remove_state(s_threshold_slider.slider,
                                LV_STATE_DISABLED);
            lv_obj_add_flag(s_threshold_slider.slider,
                            LV_OBJ_FLAG_CLICKABLE);
        }
    }
    update_mic_status();
}

static void sound_tick(lv_timer_t *timer)
{
    (void)timer;
    update_mic_status();
}

static void volume_apply(int v)
{
    settings_mut()->sound_volume = (int16_t)v;
    settings_touch();
    update_volume_widgets();
}

static void gain_apply(int v)
{
    settings_mut()->mic_gain = (int16_t)v;
    settings_touch();
    mic_apply_settings();
    update_mic_widgets();
}

static void threshold_apply(int v)
{
    settings_mut()->mic_threshold_db = (int16_t)v;
    settings_touch();
    mic_apply_settings();
    update_mic_widgets();
}

static void auto_event(lv_event_t *e)
{
    const bool auto_on =
        lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    settings_mut()->mic_threshold_mode = auto_on ? 0 : 1;
    settings_touch();
    mic_apply_settings();
    update_mic_widgets();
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

static void build_volume(lv_obj_t *scr)
{
    const settings_t *st = settings_get();
    lv_obj_t *c = card(scr, MARGIN_X, CONTENT_Y, LEFT_W, VOLUME_H, 8, 4);

    s_state_pill = card_header(c, UI_ICON_VOLUME, "Output volume",
                               st->sound_muted ? "Muted" : "Live");
    s_state_lb = lv_obj_get_child(s_state_pill, 0);

    s_val_lb = label(c, "60%", UI_FONT_TITLE, UI_COL_ON_SURFACE);

    (void)ui_slider_create(c, &s_volume_slider, 0, 100, st->sound_volume);

    lv_obj_t *presets = row(c, PRESET_H);
    static const int PRESETS[] = { 25, 50, 75, 100 };
    for (unsigned i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        char txt[8];
        snprintf(txt, sizeof(txt), "%d%%", PRESETS[i]);
        lv_obj_t *b = action(presets, LV_SIZE_CONTENT, PRESET_H, txt,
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

    update_volume_widgets();
}

static void build_microphone(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, MIC_Y, LEFT_W, MIC_H, 10, 8);

    s_mic_pill = card_header(c, UI_ICON_MIC, "Microphone", "Idle");
    s_mic_pill_lb = lv_obj_get_child(s_mic_pill, 0);

    lv_obj_t *lv_row = row(c, 18);
    lv_obj_t *lv_name = label(lv_row, "Input level", UI_FONT_LABEL,
                              UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_flex_grow(lv_name, 1);
    s_mic_level_lb = label(lv_row, "-96 dBFS", UI_FONT_LABEL,
                           UI_COL_ON_SURFACE);

    (void)compact_slider(c, "Gain", &s_gain_slider, 0, 100,
                         settings_get()->mic_gain);

    lv_obj_t *auto_row = row(c, SWITCH_ROW_H);
    ui_icon_create(auto_row, UI_ICON_TUNE, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *al = label(auto_row, "Auto threshold", UI_FONT_BODY,
                         UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(al, 1);
    s_auto_sw = lv_switch_create(auto_row);
    style_switch(s_auto_sw);
    lv_obj_add_event_cb(s_auto_sw, auto_event, LV_EVENT_VALUE_CHANGED, NULL);

    s_thr_box = compact_slider(c, "Threshold", &s_threshold_slider, -70, -20,
                               settings_get()->mic_threshold_db);

    lv_obj_t *cap = label(c,
        "Mic capture pauses in dark sleep; gain and threshold are saved with "
        "your settings.",
        UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(cap, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(cap, LV_PCT(100));

    update_mic_widgets();
}

static void build_codec(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, CONTENT_Y, RIGHT_W, CODEC_H, 10, 6);
    (void)card_header(c, UI_ICON_EQUALIZER, "Audio codec", NULL);

    info_row(c, UI_ICON_SOUND, "Codec", "ES8311",
             UI_COL_ON_SURFACE_VARIANT, NULL);
    info_row(c, UI_ICON_SETTINGS, "Bus", "LP I2C 0x18",
             UI_COL_ON_SURFACE_VARIANT, NULL);
    info_row(c, UI_ICON_MIC, "Input", "I2S0 16 kHz mono",
             UI_COL_ON_SURFACE_VARIANT, NULL);
    info_row(c, UI_ICON_CHECK, "Capture", "Active",
             UI_COL_ON_SURFACE_VARIANT, &s_capture_lb);

    lv_obj_t *note = label(c,
        "Playback is not wired yet; volume and mute are saved for later.",
        UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(note, LV_PCT(100));
}

static void build_listening(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, LISTEN_Y, RIGHT_W, LISTEN_H, 10, 6);
    (void)card_header(c, UI_ICON_MIC, "Listening", NULL);

    info_row(c, UI_ICON_SOUND, "Level", "-96 dBFS",
             UI_COL_ON_SURFACE_VARIANT, &s_level_lb);
    info_row(c, UI_ICON_TUNE, "Noise floor", "-70 dBFS",
             UI_COL_ON_SURFACE_VARIANT, &s_noise_lb);
    info_row(c, UI_ICON_TUNE, "Threshold", "-58 dBFS",
             UI_COL_ON_SURFACE_VARIANT, &s_thresh_lb);
    info_row(c, UI_ICON_CHECK, "State", "Idle",
             UI_COL_ON_SURFACE_VARIANT, &s_listen_lb);

    lv_obj_t *note = label(c,
        "Auto follows the room noise; manual uses the threshold slider.",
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
        build_microphone(s_scr);
        build_codec(s_scr);
        build_listening(s_scr);
        /* Live labels/pill refresh; the screen lives for the whole session
         * like the other cached tab screens, so the timer lives with it. */
        (void)lv_timer_create(sound_tick, 100, NULL);
        update_mic_status();
    }
    lv_screen_load(s_scr);
}
