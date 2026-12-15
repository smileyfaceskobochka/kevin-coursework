/* System tab: live link/vision status and runtime info (see system.h).
 *
 * Fixed 800x480 layout below the shared tab bar, no scrolling:
 *
 *   +--------------------------------+  +----------------------+
 *   | P4 - S3 link          [Offline]|  | System               |
 *   | UART1 TX 52, RX 51, 921600 baud|  | UPTIME               |
 *   | COBS + CRC-16, 500 ms timeout  |  | 00:00:00             |
 *   +--------------------------------+  | Display  800x480     |
 *   | Vision & motion          [Idle]|  | P4 cores 0 ctl / 1 m |
 *   | Motion  Idle                   |  | LP core  Board I/O   |
 *   | cells 0                        |  |                      |
 *   | Face lock  Searching           |  | [Reset settings]     |
 *   | No face                        |  |                      |
 *   +--------------------------------+  +----------------------+ */

#include "system.h"

#include "esp_timer.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"
#include "s3_link.h"
#include "motion.h"
#include "face_track.h"
#include "settings.h"
#include "screens/camera.h"
#include "panel.h"
#include "net.h"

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
#define LINK_H        160
#define VISION_Y      (CONTENT_Y + LINK_H + GAP)
#define VISION_H      (CONTENT_H - LINK_H - GAP)

#define CARD_PAD      12
#define ROW_GAP       8
#define HEADER_H      24

static lv_obj_t *s_scr;
static lv_obj_t *s_link_pill;
static lv_obj_t *s_link_lb;
static lv_obj_t *s_vis_pill;
static lv_obj_t *s_vis_lb;
static lv_obj_t *s_motion_lb;
static lv_obj_t *s_motion_info;
static lv_obj_t *s_face_lb;
static lv_obj_t *s_face_info;
static lv_obj_t *s_uptime_lb;
static lv_obj_t *s_reset_msg;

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
    (void)label(p, text, UI_FONT_LABEL, fg);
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

static void info_row(lv_obj_t *c, uint32_t icon, const char *name,
                     const char *value)
{
    lv_obj_t *r = row(c, 28);
    ui_icon_create(r, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *n = label(r, name, UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(n, 1);
    label(r, value, UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
}

static void small_line(lv_obj_t *c, const char *text)
{
    lv_obj_t *lb = label(c, text, UI_FONT_LABEL, UI_COL_OUTLINE);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lb, LV_PCT(100));
}

static void pill_set(lv_obj_t *p, lv_obj_t *lb, bool active,
                     const char *text)
{
    if (lb != NULL) {
        lv_label_set_text(lb, text);
    }
    if (p != NULL) {
        lv_obj_set_style_bg_color(p,
            lv_color_hex(active ? UI_COL_PRIMARY_CONTAINER
                                : UI_COL_SURFACE_CONTAINER_HIGH), 0);
    }
    if (lb != NULL) {
        lv_obj_set_style_text_color(lb,
            lv_color_hex(active ? UI_COL_ON_PRIMARY_CONTAINER
                                : UI_COL_ON_SURFACE_VARIANT), 0);
    }
}

/* -------------------------------------------------------------- live -- */

static void system_tick(lv_timer_t *timer)
{
    (void)timer;

    const int64_t us = esp_timer_get_time();
    const uint32_t now_ms = (uint32_t)(us / 1000);

    /* Uptime */
    if (s_uptime_lb != NULL) {
        const uint32_t sec = (uint32_t)(us / 1000000);
        lv_label_set_text_fmt(s_uptime_lb, "%02u:%02u:%02u",
                              (unsigned)(sec / 3600),
                              (unsigned)((sec / 60) % 60),
                              (unsigned)(sec % 60));
    }

    /* P4 <-> S3 link */
    const bool link = s3_link_connected();
    pill_set(s_link_pill, s_link_lb, link, link ? "Online" : "Offline");

    /* Motion + face lock */
    const motion_status_t ms = motion_status();
    const bool motion_on = ms.enabled && ms.active;

    face_state_t fs;
    face_track_state(now_ms, &fs);
    const bool locked = fs.locked && fs.face;
    const bool face_seen = fs.face;

    if (s_motion_lb != NULL) {
        lv_label_set_text(s_motion_lb,
                          !ms.enabled ? "Off" : (motion_on ? "Motion" : "Idle"));
        lv_obj_set_style_text_color(s_motion_lb,
            lv_color_hex(motion_on ? UI_COL_PRIMARY
                                   : UI_COL_ON_SURFACE_VARIANT), 0);
    }
    if (s_motion_info != NULL) {
        if (!ms.enabled) {
            lv_label_set_text(s_motion_info, "Detector disabled");
        } else if (motion_on) {
            lv_label_set_text_fmt(s_motion_info, "cells %d, box %dx%d",
                                  ms.cells, ms.bbox_w, ms.bbox_h);
        } else {
            lv_label_set_text(s_motion_info, "No movement");
        }
    }

    if (s_face_lb != NULL) {
        lv_label_set_text(s_face_lb,
                          locked ? "Locked" : (face_seen ? "Tracking"
                                                        : "Searching"));
        lv_obj_set_style_text_color(s_face_lb,
            lv_color_hex(locked ? UI_COL_PRIMARY
                                : UI_COL_ON_SURFACE_VARIANT), 0);
    }
    if (s_face_info != NULL) {
        if (locked) {
            lv_label_set_text_fmt(s_face_info, "score %d, box %dx%d",
                                  fs.score, fs.box.w, fs.box.h);
        } else if (face_seen) {
            lv_label_set_text(s_face_info, "Face detected");
        } else {
            lv_label_set_text(s_face_info, "No face");
        }
    }

    if (s_vis_lb != NULL) {
        const char *tag = locked ? "Face" : (motion_on ? "Motion" : "Idle");
        pill_set(s_vis_pill, s_vis_lb, locked || motion_on, tag);
    }
}

static void reset_event(lv_event_t *e)
{
    (void)e;
    settings_reset();
    settings_flush();
    ui_camera_apply_settings();
    const uint8_t b = settings_get()->display_brightness;
    panel_backlight_fade((uint8_t)((b * 255u + 50u) / 100u), 8);
    net_apply_settings();
    if (s_reset_msg != NULL) {
        lv_label_set_text(s_reset_msg,
                          "Settings restored to defaults.");
        lv_obj_set_style_text_color(s_reset_msg,
            lv_color_hex(UI_COL_ACCENT_2), 0);
    }
}

/* ------------------------------------------------------------- build -- */

static void build_link(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, CONTENT_Y, LEFT_W, LINK_H);

    s_link_pill = card_header(c, UI_ICON_USB, "P4 - S3 link", "Offline");
    s_link_lb = lv_obj_get_child(s_link_pill, 0);

    info_row(c, UI_ICON_SYSTEM, "UART1", "TX 52, RX 51, 921600 baud");
    info_row(c, UI_ICON_CHECK, "Framing", "COBS + CRC-16");
    small_line(c, "S3 timeout 500 ms; target failsafe 300 ms on S3 core 1.");
}

static void build_vision(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, VISION_Y, LEFT_W, VISION_H);

    s_vis_pill = card_header(c, UI_ICON_SENSORS, "Vision & motion", "Idle");
    s_vis_lb = lv_obj_get_child(s_vis_pill, 0);

    lv_obj_t *mr = row(c, 26);
    ui_icon_create(mr, UI_ICON_SPEED, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *mn = label(mr, "Motion", UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(mn, 1);
    s_motion_lb = label(mr, "Idle", UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);

    s_motion_info = label(c, "No movement", UI_FONT_LABEL, UI_COL_OUTLINE);

    lv_obj_t *fr = row(c, 26);
    ui_icon_create(fr, UI_ICON_PERSON, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *fn = label(fr, "Face lock", UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(fn, 1);
    s_face_lb = label(fr, "Searching", UI_FONT_LABEL,
                      UI_COL_ON_SURFACE_VARIANT);

    s_face_info = label(c, "No face", UI_FONT_LABEL, UI_COL_OUTLINE);

    small_line(c,
        "Face lock and motion come from P4 core 1; the S3 head busy flag "
        "pauses motion while the head moves.");
}

static void build_system(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, CONTENT_Y, RIGHT_W, CONTENT_H);
    (void)card_header(c, UI_ICON_SYSTEM, "System", NULL);

    label(c, "UPTIME", UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    s_uptime_lb = label(c, "00:00:00", UI_FONT_TITLE, UI_COL_ON_SURFACE);

    info_row(c, UI_ICON_APPS, "Display", "800x480 RGB888");
    info_row(c, UI_ICON_SYSTEM, "P4 cores", "0 control, 1 media");
    info_row(c, UI_ICON_TUNE, "LP core", "Board I/O");

    s_reset_msg = label(c, "Reset camera, motion and sound settings.",
                        UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(s_reset_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_reset_msg, LV_PCT(100));

    /* spacer pushes the reset action to the bottom of the card */
    lv_obj_t *spacer = lv_obj_create(c);
    lv_obj_remove_style_all(spacer);
    lv_obj_set_width(spacer, LV_PCT(100));
    lv_obj_set_flex_grow(spacer, 1);
    lv_obj_clear_flag(spacer, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *btn = lv_button_create(c);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, LV_PCT(100), 40);
    lv_obj_set_style_radius(btn, UI_SHAPE_MD, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
    lv_obj_set_style_bg_color(btn,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *bl = lv_label_create(btn);
    lv_label_set_text(bl, "Reset settings");
    lv_obj_set_style_text_font(bl, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_center(bl);
    lv_obj_add_event_cb(btn, reset_event, LV_EVENT_CLICKED, NULL);
}

void ui_system_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);
        ui_tabs_build(s_scr, 4);
        build_link(s_scr);
        build_vision(s_scr);
        build_system(s_scr);
        (void)lv_timer_create(system_tick, 250, NULL);
        system_tick(NULL);
    }
    lv_screen_load(s_scr);
}
