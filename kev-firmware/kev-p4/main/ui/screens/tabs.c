/* Shared tab bar component (see tabs.h for the spec).
 *
 * MD3 navigation bar: a fixed home destination, then five equal-width
 * destinations. The selected destination gets a filled icon on a
 * primary-container pill; idle destinations are outlined icons on the
 * surface. Icons come from ui_icons.h (Material Symbols Rounded), never
 * from text glyphs or per-screen fonts. */

#include "tabs.h"

#include <stdint.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "app.h"

#include "display_config.h"

#define BAR_H     UI_TABS_BAR_H
#define PAD_LR    4
#define PAD_T     4
#define PAD_B     2
#define BTN_SIZE  44   /* 50 - 4 top - 2 bottom */
#define RADIUS_IDLE   22   /* idle tab: full pill                  */
#define RADIUS_ACTIVE 11   /* selected tab: rounded rect, not pill */
#define GAP       4

/* icon order matches app.c's screen registry */
static const struct {
    uint32_t icon;
    const char *label;
} TABS[] = {
    { UI_ICON_APPS,     "Apps"     },
    { UI_ICON_CAMERA,   "Camera"   },
    { UI_ICON_SOUND,    "Sound"    },
    { UI_ICON_SETTINGS, "Settings" },
    { UI_ICON_SYSTEM,   "System"   },
};
#define TAB_N (sizeof(TABS) / sizeof(TABS[0]))

static void tab_cb(lv_event_t *e)
{
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ui_app_open_index(idx);
}

static void home_cb(lv_event_t *e)
{
    (void)e;
    ui_go_home();
}

/* clean slate: no theme borders/shadows/paddings, my styles only */
static void pill_style(lv_obj_t *btn)
{
    lv_obj_remove_style_all(btn);
    lv_obj_set_style_radius(btn, RADIUS_IDLE, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_pad_row(btn, 1, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    /* MD3 destination: icon over label, both centred */
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
}

lv_obj_t *ui_tabs_build(lv_obj_t *parent, int tab_index)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, DISPLAY_H_RES, BAR_H);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_left(bar, PAD_LR, 0);
    lv_obj_set_style_pad_right(bar, PAD_LR, 0);
    lv_obj_set_style_pad_top(bar, PAD_T, 0);
    lv_obj_set_style_pad_bottom(bar, PAD_B, 0);
    lv_obj_set_style_pad_column(bar, GAP, 0);

    /* fixed 44x44 column: the return-to-home destination */
    lv_obj_t *home = lv_button_create(bar);
    pill_style(home);
    lv_obj_set_size(home, BTN_SIZE, BTN_SIZE);
    lv_obj_set_style_radius(home, UI_SHAPE_FULL, 0);
    lv_obj_set_style_bg_opa(home, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(home, lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
    lv_obj_set_style_bg_color(home,
        lv_color_hex(UI_COL_SURFACE_CONTAINER_PRESSED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(home, home_cb, LV_EVENT_CLICKED, NULL);
    ui_icon_create(home, UI_ICON_HOME, UI_ICON_FONT_FILLED,
                   UI_COL_ON_SURFACE_VARIANT);

    /* tabs share the remaining width equally */
    for (unsigned i = 0; i < TAB_N; i++) {
        const bool active = (int)i == tab_index;
        const uint32_t fg = active ? UI_COL_ON_PRIMARY_CONTAINER
                                   : UI_COL_ON_SECONDARY_CONTAINER;

        lv_obj_t *btn = lv_button_create(bar);
        pill_style(btn);
        lv_obj_set_size(btn, LV_SIZE_CONTENT, BTN_SIZE);
        lv_obj_set_flex_grow(btn, 1);
        /* selected destination: tonal primary-container pill with the
         * MD3 "active indicator" shape (11 px, half of the 22 px idle
         * pill); idle destinations keep the sage pill */
        lv_obj_set_style_radius(btn, active ? RADIUS_ACTIVE : RADIUS_IDLE, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(active ? UI_COL_PRIMARY_CONTAINER
                                : UI_COL_SECONDARY_CONTAINER), 0);
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(active ? UI_COL_PRIMARY_CONTAINER_PRESSED
                                : UI_COL_SECONDARY_CONTAINER_PRESSED),
            LV_STATE_PRESSED);
        lv_obj_add_event_cb(btn, tab_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        ui_icon_create(btn, TABS[i].icon,
                       active ? UI_ICON_FONT_FILLED : UI_ICON_FONT, fg);

        lv_obj_t *lb = lv_label_create(btn);
        lv_label_set_text(lb, TABS[i].label);
        lv_obj_set_style_text_font(lb, UI_FONT_LABEL, 0);
        lv_obj_set_style_text_color(lb, lv_color_hex(fg), 0);
    }
    return bar;
}
