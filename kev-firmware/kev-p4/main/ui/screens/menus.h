/* Standard tab screens: Apps is the build-once placeholder in menus.c;
 * Camera, Sound, Settings and System own their screen modules
 * (camera.c, sound.c, settings.c, system.c). Screens are built once and
 * cached - navigating back and forth must not leak screens. */
#pragma once

void ui_apps_load(void);
void ui_sound_load(void);
void ui_settings_load(void);
void ui_system_load(void);
