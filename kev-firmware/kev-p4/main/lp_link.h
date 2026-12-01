/*
 * HP side of the LP peripheral-controller mailbox (see lp_periph.h).
 *
 * One poster for every HP->LP command: the ATtiny power/backlight path
 * (panel.c) and the camera sensor controls (cam.c) both go through here.
 * Commands are queued in the LP ring and consumed at the LP's next 10 ms
 * tick, so UI callbacks never stall a frame; result commands (register
 * reads, power-on) wait for the ack.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lp_periph.h" /* LP_CMD_* ids + the shared mailbox layout */

/* Set once panel_lp_start() has the LP image running; until then the
 * panel bus is still owned by the HP core and the ring must not be used. */
void lp_link_set_running(bool on);
bool lp_link_running(void);

/* Post one command to the LP controller. With need_result, block until
 * the command has been executed and return its result (0 on timeout). */
uint32_t lp_link_cmd(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                     bool need_result);
