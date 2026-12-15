/*
 * LP-core peripheral controller: driver registry.
 *
 * The controller runs a wait-free 10 ms loop:
 *   1. execute every pending HP command from the mailbox
 *   2. tick every registered peripheral (backlight fade, touch poll)
 *
 * Each peripheral is a module under lp/periph/ and only talks to its own
 * hardware; the controller owns the mailbox protocol and the loop timing.
 * The driver table lives in lp_controller.c so the LP image stays
 * deterministic (no constructors / init arrays on the LP core).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const char *name;

    /* Optional: one-time setup, before the first tick. */
    void (*init)(void);

    /* Optional: called once per 10 ms controller tick. */
    void (*tick)(void);

    /* Optional: handle a mailbox command. Return true when this
     * peripheral owns the command; the controller publishes *result as
     * the command result (0 when the peripheral does not set it). */
    bool (*cmd)(uint32_t cmd, uint32_t arg0, uint32_t arg1, uint32_t *result);
} lp_periph_t;

/* Peripherals on the panel bus, in tick/dispatch order. */
extern const lp_periph_t lp_periph_attiny;
extern const lp_periph_t lp_periph_touch;
extern const lp_periph_t lp_periph_camera;
extern const lp_periph_t lp_periph_audio;
