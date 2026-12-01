/*
 * Touch controller detection and polling (FT5x06 @ 0x38 on this panel,
 * GT911 kept as fallback for other RPi-style panels).
 *
 * Bus ownership: touch_probe() runs on the HP I2C bus BEFORE the LP-core
 * takeover. For FT5x06 panels the LP core then owns all touch I2C (see
 * lp_periph.h) and touch_start() only spawns a mailbox reader; for GT911
 * panels the legacy HP driver path is kept (no LP takeover at all).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    TOUCH_NONE = 0,
    TOUCH_FT5X06,
    TOUCH_GT911,
} touch_kind_t;

/* Probe the panel I2C bus for a touch controller (HP bus; call BEFORE
 * panel_lp_start()). Returns the detected controller kind and logs it. */
touch_kind_t touch_probe(void);

/* Start the reader path for the probed controller and register the LVGL
 * pointer device. */
void touch_start(void);

/* Return the latest touch point (screen coordinates). Returns true when
 * a finger is down. LVGL-safe: single reader task publishes state. */
bool touch_get_point(int16_t *x, int16_t *y);
