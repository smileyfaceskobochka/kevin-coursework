/* Settings tab: OV5647 SCCB register lab (see menus.h).
 *
 * The Settings tab is a test polygon right now: it gives the touchscreen
 * direct access to the camera sensor's raw registers, so a register that
 * drives something visible on the module (the red LED, the strobe pin,
 * the pad drive) can be found without a PC attached.
 *
 * The sensor's SCCB pins sit on the panel I2C bus, which the LP core owns
 * after boot, so every access goes through ui_camera_ctl_reg_read/write()
 * (see cam.h) and never touches the bus directly.
 *
 * Layout (800x480, shared tab bar on top):
 *
 *   +----------------------------------+  +-------------------+
 *   | register  [0x3B00]               |  | Presets           |
 *   | [-0x10] [-1] [+1] [+0x10]        |  | ID high   0x300A  |
 *   | bits  7 6 5 4 3 2 1 0            |  | ...               |
 *   | value [0x00]     [-] [+] [W] [R] |  |                   |
 *   | status / sensor PID / warning    |  |                   |
 *   +----------------------------------+  +-------------------+
 *
 * Tapping a bit writes the new byte immediately - that is the discovery
 * loop: step the address, flip bit 7, watch the module. */

#include "menus.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"
#include "cam.h"

#include "display_config.h"

/* 8px spacing everywhere, with a 6px gap right under the tab bar. */
#define MARGIN_X      8
#define MARGIN_TOP    6
#define MARGIN_BOTTOM 8
#define GAP           8
#define CONTENT_Y     (UI_TABS_BAR_H + MARGIN_TOP)
#define CONTENT_H     (DISPLAY_V_RES - CONTENT_Y - MARGIN_BOTTOM)

#define LAB_W  470
#define SIDE_X (MARGIN_X + LAB_W + GAP)
#define SIDE_W (DISPLAY_H_RES - SIDE_X - MARGIN_X)

#define CARD_PAD 10
#define ROW_GAP  8
#define HEADER_H 24
#define BTN_H    34
#define BIT_H    48

/* Interesting registers to jump to. Names are what the datasheet calls
 * the block; the address is what gets read. */
static const struct {
    uint16_t reg;
    const char *name;
} PRESETS[] = {
    { 0x300A, "ID high"     },
    { 0x300B, "ID low"      },
    { 0x3000, "System"      },
    { 0x3010, "Pad drive"   },
    { 0x3B00, "Strobe"      },
    { 0x3B08, "Flash / FREX"},
    { 0x3503, "AEC / AGC"   },
    { 0x503D, "Test pattern"},
};
#define PRESET_N (sizeof(PRESETS) / sizeof(PRESETS[0]))

static lv_obj_t *s_scr;
static lv_obj_t *s_reg_lb;      /* "0x3B00"                       */
static lv_obj_t *s_val_lb;      /* "0x00"                         */
static lv_obj_t *s_stat_lb;     /* last operation result          */
static lv_obj_t *s_sensor_lb;   /* sensor PID from 0x300A/B       */
static lv_obj_t *s_bit_btn[8];  /* one per bit, index = bit       */
static lv_obj_t *s_bit_on_lb[8];

static uint16_t s_reg = 0x3B00;
static uint8_t s_val;

/* ------------------------------------------------------------ helpers -- */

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

/* Tonal action button: flat fill, no border, label centred. */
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

static void paint(void)
{
    lv_label_set_text_fmt(s_reg_lb, "0x%04X", (unsigned)s_reg);
    lv_label_set_text_fmt(s_val_lb, "0x%02X", (unsigned)s_val);
    for (int b = 0; b < 8; b++) {
        const bool on = (s_val >> b) & 1;
        lv_obj_set_style_bg_color(s_bit_btn[b],
            lv_color_hex(on ? UI_COL_PRIMARY_CONTAINER
                            : UI_COL_SURFACE_CONTAINER_HIGH), 0);
        lv_obj_set_style_text_color(s_bit_on_lb[b],
            lv_color_hex(on ? UI_COL_ON_PRIMARY_CONTAINER
                            : UI_COL_ON_SURFACE_VARIANT), 0);
        lv_label_set_text(s_bit_on_lb[b], on ? "1" : "0");
    }
}

static void status(bool ok, const char *fmt, ...)
{
    char buf[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    lv_label_set_text(s_stat_lb, buf);
    lv_obj_set_style_text_color(s_stat_lb,
        lv_color_hex(ok ? UI_COL_ACCENT_2 : UI_COL_ERROR), 0);
}

static void do_read(void)
{
    uint8_t v = 0;
    if (!ui_camera_ctl_reg_read(s_reg, &v)) {
        status(false, "0x%04X: no SCCB answer", (unsigned)s_reg);
        return;
    }
    s_val = v;
    paint();
    status(true, "0x%04X read 0x%02X", (unsigned)s_reg, (unsigned)s_val);
}

static void do_write(void)
{
    if (!ui_camera_ctl_reg_write(s_reg, s_val)) {
        status(false, "0x%04X <- 0x%02X: NAK", (unsigned)s_reg,
               (unsigned)s_val);
        return;
    }
    status(true, "0x%04X <- 0x%02X", (unsigned)s_reg, (unsigned)s_val);
    do_read(); /* show what the sensor really kept */
}

static void read_event(lv_event_t *e)
{
    (void)e;
    do_read();
}

static void write_event(lv_event_t *e)
{
    (void)e;
    do_write();
}

/* Address and value steppers share one handler: the delta is the user
 * data, sign included. */
static void step_event(lv_event_t *e)
{
    const int d = (int)(intptr_t)lv_event_get_user_data(e);
    const int v = (int)s_reg + d;
    s_reg = (uint16_t)(v < 0 ? 0 : (v > 0xFFFF ? 0xFFFF : v));
    paint();
    do_read();
}

static void value_step_event(lv_event_t *e)
{
    const int d = (int)(intptr_t)lv_event_get_user_data(e);
    const int v = (int)s_val + d;
    s_val = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    paint();
}

static void bit_event(lv_event_t *e)
{
    const int b = (int)(intptr_t)lv_event_get_user_data(e);
    s_val ^= (uint8_t)(1u << b);
    paint();
    do_write();
}

static void preset_event(lv_event_t *e)
{
    s_reg = (uint16_t)(uintptr_t)lv_event_get_user_data(e);
    paint();
    do_read();
}

/* Reading the sensor ID (0x300A/0x300B) proves the whole SCCB path end
 * to end before the user pokes anything. */
static void sensor_id_show(void)
{
    uint8_t hi = 0;
    uint8_t lo = 0;
    if (!ui_camera_ctl_reg_read(0x300A, &hi) ||
        !ui_camera_ctl_reg_read(0x300B, &lo)) {
        lv_label_set_text(s_sensor_lb, "sensor: SCCB not answering");
        lv_obj_set_style_text_color(s_sensor_lb,
            lv_color_hex(UI_COL_ERROR), 0);
        return;
    }
    lv_label_set_text_fmt(s_sensor_lb, "sensor PID 0x%02X%02X",
                          (unsigned)hi, (unsigned)lo);
    lv_obj_set_style_text_color(s_sensor_lb,
        lv_color_hex(UI_COL_ACCENT_2), 0);
}

/* ------------------------------------------------------------- build -- */

static void build_lab(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, MARGIN_X, CONTENT_Y, LAB_W, CONTENT_H);

    lv_obj_t *head = row(c, HEADER_H);
    ui_icon_create(head, UI_ICON_TUNE, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    label(head, "OV5647 register lab", UI_FONT_BODY, UI_COL_ON_SURFACE);

    /* address */
    lv_obj_t *addr = row(c, 44);
    label(addr, "REG", UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    s_reg_lb = label(addr, "0x3B00", UI_FONT_HEADLINE, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(s_reg_lb, 1);

    lv_obj_t *steps = row(c, BTN_H);
    static const struct { const char *text; int d; } ADDR_STEPS[] = {
        { "-0x10", -16 }, { "-1", -1 }, { "+1", 1 }, { "+0x10", 16 },
    };
    for (unsigned i = 0; i < sizeof(ADDR_STEPS) / sizeof(ADDR_STEPS[0]); i++) {
        lv_obj_t *b = action(steps, LV_SIZE_CONTENT, BTN_H, ADDR_STEPS[i].text,
                             step_event, (void *)(intptr_t)ADDR_STEPS[i].d);
        lv_obj_set_flex_grow(b, 1);
    }

    /* bits: tap toggles the bit and writes the byte */
    lv_obj_t *bits = row(c, BIT_H);
    for (int b = 7; b >= 0; b--) {
        lv_obj_t *btn = lv_button_create(bits);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, 48, BIT_H);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, UI_SHAPE_MD, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(btn, 0, 0);
        lv_obj_add_event_cb(btn, bit_event, LV_EVENT_CLICKED,
                            (void *)(intptr_t)b);

        char idx[2] = { (char)('0' + b), 0 };
        label(btn, idx, UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
        s_bit_on_lb[b] = label(btn, "0", UI_FONT_TITLE,
                               UI_COL_ON_SURFACE_VARIANT);
        s_bit_btn[b] = btn;
    }

    /* value + write/read */
    lv_obj_t *val = row(c, 44);
    label(val, "VAL", UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    s_val_lb = label(val, "0x00", UI_FONT_HEADLINE, UI_COL_ON_SURFACE);
    lv_obj_set_flex_grow(s_val_lb, 1);
    action(val, 44, BTN_H, "-", value_step_event, (void *)(intptr_t)-1);
    action(val, 44, BTN_H, "+", value_step_event, (void *)(intptr_t)1);
    action(val, 76, BTN_H, "Write", write_event, NULL);
    action(val, 76, BTN_H, "Read", read_event, NULL);

    s_stat_lb = label(c, "step to a register, then Read", UI_FONT_LABEL,
                      UI_COL_ON_SURFACE_VARIANT);
    s_sensor_lb = label(c, "sensor: ...", UI_FONT_LABEL,
                        UI_COL_ON_SURFACE_VARIANT);

    lv_obj_t *warn = label(c,
        "Writes go straight to the sensor: a bad one can blank the preview "
        "or hang the stream until reboot.", UI_FONT_LABEL,
        UI_COL_ON_SURFACE_VARIANT);
    lv_label_set_long_mode(warn, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(warn, LV_PCT(100));
}

static void build_presets(lv_obj_t *scr)
{
    lv_obj_t *c = card(scr, SIDE_X, CONTENT_Y, SIDE_W, CONTENT_H);

    lv_obj_t *head = row(c, HEADER_H);
    ui_icon_create(head, UI_ICON_SENSORS, UI_ICON_FONT,
                   UI_COL_ON_SURFACE_VARIANT);
    label(head, "Presets", UI_FONT_BODY, UI_COL_ON_SURFACE);

    for (unsigned i = 0; i < PRESET_N; i++) {
        lv_obj_t *b = lv_button_create(c);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, LV_PCT(100), 36);
        lv_obj_set_style_radius(b, UI_SHAPE_MD, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b,
            lv_color_hex(UI_COL_SURFACE_CONTAINER_HIGH), 0);
        lv_obj_set_style_bg_color(b,
            lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
        lv_obj_set_style_pad_hor(b, 10, 0);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(b, preset_event, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)PRESETS[i].reg);

        label(b, PRESETS[i].name, UI_FONT_BODY, UI_COL_ON_SURFACE);
        char hex[8];
        snprintf(hex, sizeof(hex), "%04X", (unsigned)PRESETS[i].reg);
        label(b, hex, UI_FONT_LABEL, UI_COL_ON_SURFACE_VARIANT);
    }
}

void ui_settings_load(void)
{
    if (s_scr == NULL) {
        s_scr = lv_obj_create(NULL);
        lv_obj_set_size(s_scr, DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr, LV_SCROLLBAR_MODE_OFF);

        ui_tabs_build(s_scr, 3);

        build_lab(s_scr);
        build_presets(s_scr);
        paint();

        /* first read once the screen exists, so the value shown is real */
        sensor_id_show();
        do_read();
    }
    lv_screen_load(s_scr);
}
