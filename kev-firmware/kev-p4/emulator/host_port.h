/* Shared host-port state between main.c (SDL loop) and host_port.c
 * (IDF API stubs). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Mouse state published as the touch point (single reader, like the
 * target's touch task). Coordinates are screen pixels. */
void host_touch_set(bool down, int x, int y);

/* True while lvgl_suspend(true) is in effect (sleep stage DARK): the
 * SDL loop stops calling lv_timer_handler but keeps presenting the last
 * scanned framebuffer so the simulated backlight fade is visible. */
bool host_lvgl_suspended(void);

/* Show a committed RGB888 framebuffer (no-op headless). */
void host_present(const uint8_t *fb);
