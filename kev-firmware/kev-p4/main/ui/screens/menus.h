/* Standard tab screens: Apps / Sound / Settings / System.
 *
 * Camera has its own screen (camera.h/c) because it carries real
 * content. The rest are thin shells around the shared tab bar
 * (tabs.c) plus an empty-state block; their content lands in these
 * functions later. Screens are built once and cached - navigating
 * back and forth must not leak screens. */
#pragma once

void ui_apps_load(void);
void ui_sound_load(void);
void ui_settings_load(void);
void ui_system_load(void);
