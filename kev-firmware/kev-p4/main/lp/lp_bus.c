/* LP-core I2C bus helpers (see lp_bus.h). */

#include "lp/lp_bus.h"

#include "ulp_lp_core_i2c.h"

/* LP I2C controller initialized by the HP core before this image runs. */
#define LP_BUS_PORT     LP_I2C_NUM_0

/* I2C timeout in LP cycles (~40 MHz): 100 kHz + a few bytes + margins */
#define LP_BUS_TIMEOUT  100000 /* ~2.5 ms */

bool lp_bus_write(uint8_t addr7, const uint8_t *buf, size_t len)
{
    return lp_core_i2c_master_write_to_device(LP_BUS_PORT, addr7,
                                              buf, len,
                                              LP_BUS_TIMEOUT) == 0;
}

bool lp_bus_write_read(uint8_t addr7, const uint8_t *wr, size_t wrlen,
                       uint8_t *rd, size_t rdlen)
{
    return lp_core_i2c_master_write_read_device(LP_BUS_PORT, addr7,
                                                wr, wrlen, rd, rdlen,
                                                LP_BUS_TIMEOUT) == 0;
}
