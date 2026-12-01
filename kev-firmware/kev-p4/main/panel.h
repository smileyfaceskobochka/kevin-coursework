/*
 * Panel-side power hardware: MIPI-DSI PHY rail, the panel's ATtiny88 MCU
 * and the I2C bus they share with the touch controller.
 *
 * Panel facts (see README):
 *  - The bridge is an ICN6211, not a TC358762 (raspberrypi/linux#6414):
 *    the ATtiny88 firmware configures it at power-up; the host only streams
 *    video. DSI register access is impossible (no bus turn-around answer).
 *  - Powering the panel off drops the bridge config and clears whatever
 *    the glass was showing; POWERON=0 at boot is what keeps old session
 *    content (ghost frames) off the screen.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"

/* LDO3 @ 2.5 V feeds VDD_MIPI_DPHY on this board (rev>=3 silicon) */
void panel_phy_power_on(void);

/* Bring up the panel I2C bus and the ATtiny88; cuts panel power at boot */
void panel_power_mcu_init(void);

/* Hand the panel I2C bus to the LP core (touch_en + 7-bit touch address
 * are passed to the LP firmware). After this the HP I2C controller is
 * released and all panel power/backlight calls go through the LP mailbox.
 * Call only in the FT5x06 / no-touch-controller case, after touch_probe(). */
void panel_lp_start(bool touch_en, uint8_t touch_addr);

/* Power the panel up; its MCU configures the ICN6211 at power-on */
void panel_power_on(void);

void panel_backlight_on(void);

/* Set backlight PWM directly (0-255), e.g. from a touch gesture */
void panel_backlight_set(uint8_t pwm);

/* Move backlight PWM to target, `step` units per 10 ms tick (non-blocking,
 * runs in the backlight task). E.g. step 16 = ~160 ms full fade. */
void panel_backlight_fade(uint8_t target, uint8_t step);

/* Current PWM value the backlight is at (target of an in-flight fade) */
uint8_t panel_backlight_get(void);

/* Shared I2C bus (GPIO7=SDA, GPIO8=SCL) - also used by the touch driver */
i2c_master_bus_handle_t panel_i2c_bus(void);
