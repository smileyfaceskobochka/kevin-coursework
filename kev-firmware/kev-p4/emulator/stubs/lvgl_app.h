/* Host replacement for main/lvgl_app.h (that header pulls in the
 * esp_lcd panel types). The sleep state machine only needs the loop
 * gate; the SDL loop polls host_lvgl_suspended(). */
#pragma once

#include <stdbool.h>

void lvgl_suspend(bool on);
bool host_lvgl_suspended(void);
