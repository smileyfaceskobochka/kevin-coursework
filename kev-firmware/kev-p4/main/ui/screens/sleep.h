/* Sleep/wake lifecycle for the robot UI (see sleep.h). */
#pragma once

#include <stdbool.h>

/* Spawn the sleep monitor task (call once from the UI thread). */
void ui_sleep_start(void);

/* True while the UI is awake (animating, backlight on). */
bool ui_sleep_active(void);
