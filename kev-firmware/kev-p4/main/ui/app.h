/* Robot UI entrypoint and screen orchestration (see app.c). */
#pragma once

#include <stdbool.h>

/* Declare the theme and load the entry screen. Call once after lv_init()
 * and display creation, from the thread that owns the LVGL context
 * (before the LVGL task is released). */
void ui_start(void);

/* Current screen (name string; only "home" exists so far). */
const char *ui_screen_current(void);

/* True when the home screen is active (sleep monitor's idle rule). */
bool ui_screen_is_home(void);

/* Revert to the home screen (used by the sleep monitor's 30 s idle
 * rule; more screens will register their own exits here). */
void ui_go_home(void);

/* Open the tab screen at the registry index (called by the shared tab
 * bar; see app.c for the registry). */
void ui_app_open_index(int idx);
