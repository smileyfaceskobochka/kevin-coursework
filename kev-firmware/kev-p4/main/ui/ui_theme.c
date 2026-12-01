/* Robot UI theme implementation.
 *
 * Strategy: lv_theme_default (dark variant) is the parent theme - it
 * styles all standard widgets; its primary/secondary colors are the
 * robot accents. Our apply callback runs after the parent's (the theme
 * chain applies base styles first, see lv_theme.c) and adds the
 * palette: root screens get the dark grey-green background and the
 * brightest accent as default text color. Extend apply_cb with more
 * widget classes as the UI grows. */

#include "lvgl.h"
#include "ui_theme.h"

static lv_theme_t *s_theme;

static void apply_cb(lv_theme_t *th, lv_obj_t *obj)
{
    (void)th;
    /* parent theme styles are already applied (base themes chain first);
     * only the robot palette overrides live here */

    /* root screens (and plain fullscreen layers) carry the background */
    if (lv_obj_get_parent(obj) == NULL) {
        lv_obj_set_style_bg_color(obj, lv_color_hex(UI_COL_BG), 0);
        lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(obj, lv_color_hex(UI_COL_ACCENT), 0);
        lv_obj_set_style_border_width(obj, 0, 0);
    }
}

void ui_theme_init(void)
{
    lv_display_t *disp = lv_display_get_default();
    if (!disp) {
        return;
    }

    /* dark variant matches UI_COL_BG; widget base colors come from the
     * robot accents */
    lv_theme_t *base = lv_theme_default_init(disp,
                                             lv_color_hex(UI_COL_ACCENT_2),
                                             lv_color_hex(UI_COL_ACCENT_3),
                                             true, LV_FONT_DEFAULT);

    s_theme = lv_theme_create();
    lv_theme_set_parent(s_theme, base);
    lv_theme_set_apply_cb(s_theme, apply_cb);
    lv_display_set_theme(disp, s_theme);
}
