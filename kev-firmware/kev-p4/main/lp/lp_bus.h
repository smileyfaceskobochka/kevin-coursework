/*
 * LP-core I2C helpers (see lp_bus.c).
 *
 * The bus itself is initialized by the HP core (lp_core_i2c_master_init)
 * before the LP image runs; the LP core only uses the controller left
 * configured. After boot the LP core has exclusive access - HP never
 * talks on GPIO7/8 again - so no locking is needed.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Write len bytes to a 7-bit addressed device. */
bool lp_bus_write(uint8_t addr7, const uint8_t *buf, size_t len);

/* Write wrlen bytes, then read rdlen bytes (repeated start). */
bool lp_bus_write_read(uint8_t addr7, const uint8_t *wr, size_t wrlen,
                       uint8_t *rd, size_t rdlen);
