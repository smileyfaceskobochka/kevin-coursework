/* Shared tab bar for every screen other than home (see TabsMock.png).
 *
 * Spec: 50px-high bar at the screen top, paddings 4 left / 4 top /
 * 4 right / 2 bottom, flex row with a 4px gap. First child is a fixed
 * 44x44px circle button that returns to the home screen. Every tab is
 * a 44px-high squircle with 22px radius, labels
 * centered; the tabs share the remaining width equally (flex grow -
 * "dynamic grid alignment"). The active tab is pale with dark text,
 * inactive tabs are muted sage with light text; all colors come from
 * the theme (ui_theme.h). Tabs navigate through app.c's screen
 * registry (ui_app_open_index) - screens never load each other. */
#pragma once

#include "lvgl.h"

/* bar height (content = 50 - 4 top - 2 bottom = 44px rows) */
#define UI_TABS_BAR_H 50

/* Build the bar on a screen. tab_index selects the highlighted tab
 * (index into the app screen registry, matching the label order
 * Apps/Camera/Sound/Settings/System). Returns the bar object. */
lv_obj_t *ui_tabs_build(lv_obj_t *parent, int tab_index);
