/* Host replacement for main/panel.h: the emulator has no MIPI-DSI
 * panel or backlight PWM, so the backlight is simulated in software
 * (a fade engine in host_port.c drives a darkening overlay in the SDL
 * window) with the same fade pacing the real panel task uses. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Target 0..255, moving `step` units every 10 ms. */
void panel_backlight_fade(uint8_t target, uint8_t step);

/* Jump straight to a level. */
void panel_backlight_set(uint8_t pwm);

/* Current (fade-advanced) PWM level. */
uint8_t panel_backlight_get(void);

void panel_backlight_on(void);
