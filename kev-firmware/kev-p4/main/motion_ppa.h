/* Hardware motion feed (see motion_ppa.c).
 *
 * Board-only: uses the PPA SRM engine to reduce an RGB888 capture frame
 * to the shared motion luma grid. The emulator feeds motion_feed_gray()
 * from its webcam instead. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Register the PPA client and allocate the luma grid. Safe to call twice. */
esp_err_t motion_ppa_init(void);

/* Downscale the centred 16:9 block of one RGB888 frame to a 200x112 GRAY8
 * intermediate and feed the motion module (which box-averages it into the
 * 50x28 grid). Returns true when a new analysis ran. */
bool motion_ppa_feed(const uint8_t *rgb888, int w, int h, uint32_t now_ms);

/* False once a transaction failed or timed out: the caller should fall back
 * to the scalar path for good. */
bool motion_ppa_ok(void);
