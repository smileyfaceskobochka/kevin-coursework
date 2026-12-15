/* Standard tab screens (see menus.h).
 *
 * Settings is not in here any more: it carries the camera register lab
 * and lives in its own file (settings.c), like Camera does. */

#include "menus.h"

#include <stddef.h>

#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icons.h"
#include "tabs.h"

#include "display_config.h"

static const struct {
    const char *title;
    uint32_t icon;
    int tab;
} MENUS[] = {
    { "Apps",   UI_ICON_APPS,   0 },
    { "Sound",  UI_ICON_SOUND,  2 },
    { "System", UI_ICON_SYSTEM, 4 },
};
#define MENU_N (sizeof(MENUS) / sizeof(MENUS[0]))

static lv_obj_t *s_scr[MENU_N];

/* build-once screen shell: fixed full-screen, tab bar, empty-state block */
static void menu_load(int idx)
{
    if (s_scr[idx] == NULL) {
        s_scr[idx] = lv_obj_create(NULL);
        lv_obj_set_size(s_scr[idx], DISPLAY_H_RES, DISPLAY_V_RES);
        lv_obj_clear_flag(s_scr[idx], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_scr[idx], LV_SCROLLBAR_MODE_OFF);

        ui_tabs_build(s_scr[idx], MENUS[idx].tab);

        /* MD3 empty state: tonal badge, title, caption. Centred in the
         * content area below the tab bar. */
        lv_obj_t *col = lv_obj_create(s_scr[idx]);
        lv_obj_remove_style_all(col);
        lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, 12, 0);
        lv_obj_align(col, LV_ALIGN_CENTER, 0, UI_TABS_BAR_H / 2);

        lv_obj_t *badge = lv_obj_create(col);
        lv_obj_remove_style_all(badge);
        lv_obj_set_size(badge, 64, 64);
        lv_obj_set_style_radius(badge, UI_SHAPE_FULL, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(badge,
            lv_color_hex(UI_COL_SURFACE_CONTAINER), 0);
        lv_obj_clear_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *ic = ui_icon_create(badge, MENUS[idx].icon, UI_ICON_FONT,
                                      UI_COL_ON_SURFACE_VARIANT);
        lv_obj_center(ic);

        lv_obj_t *lb = lv_label_create(col);
        lv_label_set_text(lb, MENUS[idx].title);
        lv_obj_set_style_text_font(lb, UI_FONT_TITLE, 0);
        lv_obj_set_style_text_color(lb, lv_color_hex(UI_COL_ON_SURFACE), 0);

        lv_obj_t *cap = lv_label_create(col);
        lv_label_set_text(cap, "Coming soon");
        lv_obj_set_style_text_font(cap, UI_FONT_LABEL, 0);
        lv_obj_set_style_text_color(cap,
            lv_color_hex(UI_COL_ON_SURFACE_VARIANT), 0);
    }
    lv_screen_load(s_scr[idx]);
}

void ui_apps_load(void)   { menu_load(0); }
void ui_sound_load(void)  { menu_load(1); }
void ui_system_load(void) { menu_load(2); }
