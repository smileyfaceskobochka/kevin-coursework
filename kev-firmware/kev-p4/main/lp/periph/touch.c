/*
 * FT5x06 touch panel (LP side).
 *
 * Burst-reads GESTURE_ID(0x01)..TOUCH1_YL(0x06) in one transaction and
 * publishes one screen-space sample per tick. Raw coords are axis-inverted
 * on this panel (touch top-left reports ~799/479); mirror them exactly like
 * the esp_lcd_touch driver's mirror_x/mirror_y did.
 */

#include <stdbool.h>
#include <stdint.h>

#include "lp/lp_bus.h"
#include "lp/lp_controller.h"
#include "lp_periph.h"

/* FT5x06: burst GESTURE_ID(0x01) .. TOUCH1_YL(0x06) in one transaction */
#define FT_REG_BASE         0x01
#define FT_BURST_LEN        6

static void touch_poll(void)
{
    if (!periph_shared.touch_en) {
        return;
    }
    uint8_t reg = FT_REG_BASE;
    uint8_t d[FT_BURST_LEN];
    if (!lp_bus_write_read((uint8_t)periph_shared.touch_addr, &reg, 1,
                           d, sizeof(d))) {
        return; /* transient bus error: keep last state */
    }

    uint8_t points = d[1] & 0x0F;
    if (points == 0 || points > 5) {
        periph_shared.down = 0;
    } else {
        int16_t rx = (int16_t)(((d[2] & 0x0F) << 8) | d[3]);
        int16_t ry = (int16_t)(((d[4] & 0x0F) << 8) | d[5]);
        periph_shared.x = LP_TOUCH_RES_X - 1 - rx;
        periph_shared.y = LP_TOUCH_RES_Y - 1 - ry;
        periph_shared.down = 1;
    }
    periph_shared.gesture = d[0];
    periph_shared.touch_seq++; /* publish latch: fields first, seq last */
}

const lp_periph_t lp_periph_touch = {
    .name = "touch",
    .tick = touch_poll,
};
