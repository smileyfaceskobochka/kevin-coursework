/* Settings tab: Wi-Fi, display and robot link settings (see menus.h).
 *
 * Layout (800x480, shared tab bar on top, no scrolling):
 *
 *   +--------------------------------+  +----------------------+
 *   | Wi-Fi                 [Online]|  | Display              |
 *   | Network  ...                   |  | Brightness  60%      |
 *   | Address  ...                   |  | [------o-----------] |
 *   | Signal   ...                   |  |                      |
 *   | [Network settings] [Reconnect] |  |                      |
 *   +--------------------------------+  +----------------------+
 *   | Robot link            [Online]|  | Advanced             |
 *   | Server / Volume / Movement     |  | [Reset settings]     |
 *   |                                |  |                      |
 *   +--------------------------------+  +----------------------+
 *
 * Wi-Fi credentials and display brightness persist in settings.c. The
 * Wi-Fi dialog opens as a full-screen overlay with the on-screen keyboard. */

#include "menus.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"
#include "display_config.h"
#include "panel.h"
#include "settings.h"
#include "net.h"
#include "robot_link.h"
#include "screens/camera.h"

/* 8px spacing everywhere, with a 6px gap right under the tab bar. */
#define MARGIN_X      8
#define MARGIN_TOP    6
#define MARGIN_BOTTOM 8
#define GAP           8
#define CONTENT_Y     (UI_TABS_BAR_H + MARGIN_TOP)
#define CONTENT_H     (DISPLAY_V_RES - CONTENT_Y - MARGIN_BOTTOM)

#define LEFT_W  480
#define RIGHT_X (MARGIN_X + LEFT_W + GAP)
#define RIGHT_W (DISPLAY_H_RES - RIGHT_X - MARGIN_X)

#define CARD_PAD 10
#define ROW_GAP  8
#define HEADER_H 24
#define BTN_H    34

#define WIFI_H    216
#define LINK_Y    (CONTENT_Y + WIFI_H + GAP)
#define LINK_H    (CONTENT_H - WIFI_H - GAP)
#define DISPLAY_H 190
#define ADV_Y     (CONTENT_Y + DISPLAY_H + GAP)
#define ADV_H     (CONTENT_H - DISPLAY_H - GAP)

/* ------------------------------------------------------------- state -- */

static lv_obj_t *s_scr;

/* Wi-Fi + robot link live labels */
static lv_obj_t *s_wifi_pill;
static lv_obj_t *s_wifi_pill_lb;
static lv_obj_t *s_ssid_lb;
static lv_obj_t *s_ip_lb;
static lv_obj_t *s_rssi_lb;
static lv_obj_t *s_link_pill;
static lv_obj_t *s_link_pill_lb;
static lv_obj_t *s_url_lb;
static lv_obj_t *s_volume_lb;
static lv_obj_t *s_movement_lb;

/* Display brightness */
static lv_obj_t *s_bright_lb;
static lv_obj_t *s_bright_slider;

/* Advanced message */
static lv_obj_t *s_adv_msg;

/* Wi-Fi editor overlay */
static lv_obj_t *s_wifi_modal;
static lv_obj_t *s_wifi_ssid_ta;
static lv_obj_t *s_wifi_pass_ta;
static lv_obj_t *s_wifi_kb;

/* ---------------------------------------------------------- helpers --- */

/* Flat tonal card: no theme border/shadow/padding, no scrolling. */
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

/* Fixed-height row inside a card, children vertically centred. */
static lv_obj_t *row(lv_obj_t *parent, int h)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), h);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 6, 0);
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

static lv_obj_t *info_row(lv_obj_t *c, uint32_t icon, const char *name,
                          const char *value, int value_w)
{
    lv_obj_t *r = row(c, 26);
    ui_icon_create(r, icon, UI_ICON_FONT, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *n = label(r, name, UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(n, 1);
    lv_obj_t *v = label(r, value, UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_width(v, value_w);
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    return v;
}

static void small_line(lv_obj_t *c, const char *text)
{
    lv_obj_t *lb = label(c, text, UI_FONT_LABEL, UI_COL_OUTLINE);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lb, LV_PCT(100));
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

static void pill_set(lv_obj_t *p, lv_obj_t *lb, bool active, const char *text)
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

/* ----------------------------------------------------------- actions --- */

static void apply_brightness(int percent)
{
    if (percent < 10) {
        percent = 10;
    }
    if (percent > 100) {
        percent = 100;
    }
    const uint8_t pwm = (uint8_t)((percent * 255 + 50) / 100);
    panel_backlight_fade(pwm, 8);
}

static void update_brightness_widgets(void)
{
    const int v = settings_get()->display_brightness;
    if (s_bright_lb != NULL) {
        lv_label_set_text_fmt(s_bright_lb, "%d%%", v);
    }
    if (s_bright_slider != NULL && lv_slider_get_value(s_bright_slider) != v) {
        lv_slider_set_value(s_bright_slider, v, LV_ANIM_OFF);
    }
}

static void brightness_event(lv_event_t *e)
{
    const int v = (int)lv_slider_get_value(lv_event_get_target(e));
    settings_mut()->display_brightness = (uint8_t)v;
    settings_touch();
    if (s_bright_lb != NULL) {
        lv_label_set_text_fmt(s_bright_lb, "%d%%", v);
    }
    apply_brightness(v);
}

static void reconnect_event(lv_event_t *e)
{
    (void)e;
    net_apply_settings();
}

static void reset_event(lv_event_t *e)
{
    (void)e;
    settings_reset();
    settings_flush();
    ui_camera_apply_settings();
    update_brightness_widgets();
    apply_brightness(settings_get()->display_brightness);
    net_apply_settings();
    if (s_adv_msg != NULL) {
        lv_label_set_text(s_adv_msg,
            "All settings restored to defaults (including Wi-Fi).");
        lv_obj_set_style_text_color(s_adv_msg,
            lv_color_hex(UI_COL_ACCENT_2), 0);
    }
}

/* ---------------------------------------------------- Wi-Fi editor ----- */

static void wifi_modal_close(void)
{
    if (s_wifi_modal != NULL) {
        lv_obj_delete(s_wifi_modal);
        s_wifi_modal = NULL;
    }
    s_wifi_ssid_ta = NULL;
    s_wifi_pass_ta = NULL;
    s_wifi_kb = NULL;
}

static void wifi_cancel_event(lv_event_t *e)
{
    (void)e;
    wifi_modal_close();
}

static void wifi_ta_event(lv_event_t *e)
{
    if (s_wifi_kb != NULL) {
        lv_keyboard_set_textarea(s_wifi_kb, lv_event_get_target(e));
    }
}

static void wifi_save_event(lv_event_t *e)
{
    (void)e;
    if (s_wifi_ssid_ta == NULL || s_wifi_pass_ta == NULL) {
        wifi_modal_close();
        return;
    }

    settings_t *st = settings_mut();
    strncpy(st->wifi_ssid, lv_textarea_get_text(s_wifi_ssid_ta),
            sizeof(st->wifi_ssid) - 1);
    st->wifi_ssid[sizeof(st->wifi_ssid) - 1] = '\0';
    strncpy(st->wifi_password, lv_textarea_get_text(s_wifi_pass_ta),
            sizeof(st->wifi_password) - 1);
    st->wifi_password[sizeof(st->wifi_password) - 1] = '\0';
    settings_touch();
    net_apply_settings();
    wifi_modal_close();
}

static void wifi_open_event(lv_event_t *e)
{
    (void)e;
    if (s_wifi_modal != NULL) {
        return;
    }

    net_status_t ns;
    net_get_status(&ns);

    s_wifi_modal = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_wifi_modal);
    lv_obj_set_pos(s_wifi_modal, 0, 0);
    lv_obj_set_size(s_wifi_modal, DISPLAY_H_RES, DISPLAY_V_RES);
    lv_obj_set_style_bg_opa(s_wifi_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_wifi_modal, lv_color_hex(UI_COL_BG), 0);
    lv_obj_clear_flag(s_wifi_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_wifi_modal, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_wifi_modal, LV_OBJ_FLAG_CLICKABLE);

    /* top bar */
    lv_obj_t *bar = lv_obj_create(s_wifi_modal);
    lv_obj_remove_style_all(bar);
    lv_obj_set_pos(bar, 8, 6);
    lv_obj_set_size(bar, DISPLAY_H_RES - 16, 44);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 8, 0);
    lv_obj_t *title = label(bar, "Wi-Fi network", UI_FONT_BODY,
                            UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(title, 1);
    action(bar, 92, BTN_H, "Cancel", wifi_cancel_event, NULL);

    lv_obj_t *sl = label(s_wifi_modal, "SSID", UI_FONT_LABEL,
                         UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_pos(sl, 12, 62);

    s_wifi_ssid_ta = lv_textarea_create(s_wifi_modal);
    lv_obj_set_pos(s_wifi_ssid_ta, 76, 54);
    lv_obj_set_size(s_wifi_ssid_ta, DISPLAY_H_RES - 76 - 12, 36);
    lv_textarea_set_one_line(s_wifi_ssid_ta, true);
    lv_textarea_set_max_length(s_wifi_ssid_ta, 32);
    lv_textarea_set_text(s_wifi_ssid_ta, ns.ssid);
    lv_textarea_set_placeholder_text(s_wifi_ssid_ta, "build-time network");
    lv_obj_set_style_bg_color(s_wifi_ssid_ta,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
    lv_obj_set_style_text_color(s_wifi_ssid_ta,
        lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_set_style_radius(s_wifi_ssid_ta, UI_SHAPE_MD, 0);

    lv_obj_t *pl = label(s_wifi_modal, "Password", UI_FONT_LABEL,
                         UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_pos(pl, 12, 106);

    s_wifi_pass_ta = lv_textarea_create(s_wifi_modal);
    lv_obj_set_pos(s_wifi_pass_ta, 76, 98);
    lv_obj_set_size(s_wifi_pass_ta, DISPLAY_H_RES - 76 - 12, 36);
    lv_textarea_set_one_line(s_wifi_pass_ta, true);
    lv_textarea_set_max_length(s_wifi_pass_ta, 64);
    lv_textarea_set_password_mode(s_wifi_pass_ta, true);
    lv_textarea_set_text(s_wifi_pass_ta, settings_get()->wifi_password);
    lv_textarea_set_placeholder_text(s_wifi_pass_ta, "open / unchanged");
    lv_obj_set_style_bg_color(s_wifi_pass_ta,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
    lv_obj_set_style_text_color(s_wifi_pass_ta,
        lv_color_hex(UI_COL_ON_SURFACE), 0);
    lv_obj_set_style_radius(s_wifi_pass_ta, UI_SHAPE_MD, 0);

    lv_obj_t *note = label(s_wifi_modal,
        "Clear the SSID to use the build-time network from menuconfig; an "
        "empty password means an open network. The robot is reachable at "
        "kevin.local once online.",
        UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_obj_set_pos(note, 12, 140);
    lv_obj_set_size(note, DISPLAY_H_RES - 24, 34);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);

    lv_obj_t *btns = lv_obj_create(s_wifi_modal);
    lv_obj_remove_style_all(btns);
    lv_obj_set_pos(btns, 12, 180);
    lv_obj_set_size(btns, DISPLAY_H_RES - 24, BTN_H);
    lv_obj_clear_flag(btns, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btns, 8, 0);
    action(btns, 150, BTN_H, "Save & connect", wifi_save_event, NULL);

    s_wifi_kb = lv_keyboard_create(s_wifi_modal);
    lv_obj_set_pos(s_wifi_kb, 0, 236);
    lv_obj_set_size(s_wifi_kb, DISPLAY_H_RES, DISPLAY_V_RES - 236);
    lv_keyboard_set_mode(s_wifi_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(s_wifi_kb, s_wifi_ssid_ta);
    lv_obj_add_event_cb(s_wifi_ssid_ta, wifi_ta_event, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(s_wifi_pass_ta, wifi_ta_event, LV_EVENT_CLICKED, NULL);
}

/* ------------------------------------------------------------- live ---- */

static void settings_tick(lv_timer_t *timer)
{
    (void)timer;

    net_status_t ns;
    net_get_status(&ns);
    const bool wifi_online = ns.state == NET_STATE_ONLINE;
    const char *wifi_tag = wifi_online ? "Online"
                            : (ns.state == NET_STATE_CONNECTING ? "Connecting"
                                                                : "Off");
    pill_set(s_wifi_pill, s_wifi_pill_lb, wifi_online, wifi_tag);

    if (s_ssid_lb != NULL) {
        lv_label_set_text(s_ssid_lb, ns.ssid[0] != '\0' ? ns.ssid
                                                          : "Not configured");
    }
    if (s_ip_lb != NULL) {
        lv_label_set_text(s_ip_lb, wifi_online && ns.ip[0] != '\0' ? ns.ip
                                                                    : "-");
    }
    if (s_rssi_lb != NULL) {
        if (wifi_online) {
            lv_label_set_text_fmt(s_rssi_lb, "%d dBm", (int)ns.rssi);
        } else {
            lv_label_set_text(s_rssi_lb, "-");
        }
    }

    const robot_link_state_t rs = robot_link_state();
    const bool pc_online = rs == ROBOT_LINK_ONLINE;
    const char *link_tag = pc_online ? "Online"
                            : (rs == ROBOT_LINK_CONNECTING ? "Connecting"
                                                           : "Off");
    pill_set(s_link_pill, s_link_pill_lb, pc_online, link_tag);
    if (s_url_lb != NULL) {
        lv_label_set_text(s_url_lb, robot_link_url());
    }
    if (s_volume_lb != NULL) {
        lv_label_set_text_fmt(s_volume_lb, "%u", (unsigned)robot_link_volume());
    }
    if (s_movement_lb != NULL) {
        lv_label_set_text_fmt(s_movement_lb, "%u",
                              (unsigned)robot_link_movement());
    }
}

/* ------------------------------------------------------------- build --- */

static void build_wifi(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, CONTENT_Y, LEFT_W, WIFI_H);

    s_wifi_pill = card_header(c, UI_ICON_WIFI, "Wi-Fi", "Off");
    s_wifi_pill_lb = lv_obj_get_child(s_wifi_pill, 0);

    s_ssid_lb = info_row(c, UI_ICON_WIFI, "Network", "Not configured", 210);
    s_ip_lb = info_row(c, UI_ICON_SYSTEM, "Address", "-", 210);
    s_rssi_lb = info_row(c, UI_ICON_SPEED, "Signal", "-", 210);

    lv_obj_t *btns = row(c, BTN_H);
    lv_obj_t *b1 = action(btns, LV_SIZE_CONTENT, BTN_H, "Network settings",
                          wifi_open_event, NULL);
    lv_obj_set_flex_grow(b1, 1);
    lv_obj_t *b2 = action(btns, LV_SIZE_CONTENT, BTN_H, "Reconnect",
                          reconnect_event, NULL);
    lv_obj_set_flex_grow(b2, 1);
}

static void build_link(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, LINK_Y, LEFT_W, LINK_H);

    s_link_pill = card_header(c, UI_ICON_CLOUD, "Robot link", "Off");
    s_link_pill_lb = lv_obj_get_child(s_link_pill, 0);

    s_url_lb = info_row(c, UI_ICON_CLOUD, "Server", robot_link_url(), 210);
    s_volume_lb = info_row(c, UI_ICON_VOLUME, "Volume", "0", 80);
    s_movement_lb = info_row(c, UI_ICON_SPEED, "Movement", "0", 80);
    small_line(c, "WebSocket slave to the PC; follows the Wi-Fi connection.");
}

static void build_display(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, CONTENT_Y, RIGHT_W, DISPLAY_H);
    const settings_t *st = settings_get();

    (void)card_header(c, UI_ICON_BRIGHTNESS, "Display", NULL);

    lv_obj_t *br = row(c, 22);
    ui_icon_create(br, UI_ICON_BRIGHTNESS, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    lv_obj_t *bl = label(br, "Brightness", UI_FONT_BODY, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(bl, 1);
    s_bright_lb = label(br, "100%", UI_FONT_LABEL, UI_COL_PRIMARY);

    s_bright_slider = lv_slider_create(c);
    lv_obj_set_width(s_bright_slider, LV_PCT(100));
    lv_obj_set_height(s_bright_slider, 28);
    lv_slider_set_range(s_bright_slider, 10, 100);
    lv_slider_set_value(s_bright_slider, st->display_brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_opa(s_bright_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bright_slider,
        lv_color_hex(UI_COL_SECONDARY_CONTAINER), LV_PART_MAIN);
    lv_obj_set_style_radius(s_bright_slider, UI_SHAPE_FULL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bright_slider, lv_color_hex(UI_COL_PRIMARY),
                              LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bright_slider, UI_SHAPE_FULL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bright_slider, lv_color_hex(UI_COL_PRIMARY),
                              LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_bright_slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(s_bright_slider, brightness_event,
                        LV_EVENT_VALUE_CHANGED, NULL);

    small_line(c, "Panel backlight; saved with your settings.");
    (void)info_row(c, UI_ICON_BEDTIME, "Idle", "30 s home, 60 s sleep", 120);
    update_brightness_widgets();
}

static void build_advanced(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, RIGHT_X, ADV_Y, RIGHT_W, ADV_H);
    const int btn_w = RIGHT_W - 2 * CARD_PAD;

    (void)card_header(c, UI_ICON_TUNE, "Advanced", NULL);

    action(c, btn_w, 38, "Reset settings", reset_event, NULL);

    s_adv_msg = label(c, "Reset restores camera, motion, sound, brightness "
                         "and Wi-Fi defaults.",
                      UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(s_adv_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_adv_msg, LV_PCT(100));
}

void ui_settings_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);

        ui_tabs_build(s_scr, 3);

        build_wifi(s_scr);
        build_link(s_scr);
        build_display(s_scr);
        build_advanced(s_scr);

        (void)lv_timer_create(settings_tick, 500, NULL);
        settings_tick(NULL);
    }
    lv_screen_load(s_scr);
}
