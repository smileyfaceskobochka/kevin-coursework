/*
 * ATtiny88 panel power MCU (LP side).
 *
 * Owns the power-on handshake and the backlight PWM. The fade engine used
 * to be an HP task; it is a few LP instructions per tick now. Single
 * source of truth for the PWM value: PWM_SET syncs both so direct writes
 * (touch drag) never fight the fade.
 */

#include <stdbool.h>
#include <stdint.h>

#include "ulp_lp_core_utils.h"

#include "lp/lp_bus.h"
#include "lp/lp_controller.h"
#include "lp_periph.h"

#define ATTINY_ADDR         0x45
#define ATTINY_REG_PORTA    0x81 /* BIT(2)=hflip, BIT(3)=vflip */
#define ATTINY_REG_PORTB    0x82 /* BIT(0): power-on done      */
#define ATTINY_REG_POWERON  0x85
#define ATTINY_REG_PWM      0x86

static volatile uint8_t s_pwm_cur;
static volatile uint8_t s_pwm_target;
static volatile uint8_t s_pwm_step;

static void attiny_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    periph_shared.attiny_ok = lp_bus_write(ATTINY_ADDR, buf, sizeof(buf));
}

static uint8_t attiny_read(uint8_t reg)
{
    uint8_t val = 0;
    periph_shared.attiny_ok = lp_bus_write_read(ATTINY_ADDR, &reg, 1, &val, 1);
    return val;
}

static void fade_step(void)
{
    uint8_t cur = s_pwm_cur;
    uint8_t target = s_pwm_target;

    if (cur == target) {
        return;
    }
    uint8_t step = s_pwm_step ? s_pwm_step : 1;
    if (cur < target) {
        cur = (target - cur > step) ? (uint8_t)(cur + step) : target;
    } else {
        cur = (cur - target > step) ? (uint8_t)(cur - step) : target;
    }
    attiny_write(ATTINY_REG_PWM, cur);
    s_pwm_cur = cur;
    periph_shared.pwm = cur;
}

static bool attiny_cmd(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                       uint32_t *result)
{
    switch (cmd) {
    case LP_CMD_ATTINY_WR:
        attiny_write((uint8_t)arg0, (uint8_t)arg1);
        return true;

    case LP_CMD_ATTINY_RD:
        *result = attiny_read((uint8_t)arg0);
        return true;

    case LP_CMD_POWERON:
        attiny_write(ATTINY_REG_POWERON, 1);
        /* wait for nPWRDWN to go low (PORTB BIT(0)) - typically a few ms */
        for (int i = 0; i < 100; i++) {
            if (attiny_read(ATTINY_REG_PORTB) & 1) {
                break;
            }
            ulp_lp_core_delay_us(1000);
        }
        *result = attiny_read(ATTINY_REG_PORTB);
        return true;

    case LP_CMD_PWM_SET:
        s_pwm_cur = s_pwm_target = (uint8_t)arg0;
        attiny_write(ATTINY_REG_PWM, s_pwm_cur);
        return true;

    case LP_CMD_PWM_FADE:
        s_pwm_target = (uint8_t)arg0;
        s_pwm_step = (uint8_t)(arg1 ? arg1 : 1);
        return true;

    default:
        return false;
    }
}

const lp_periph_t lp_periph_attiny = {
    .name = "attiny",
    .tick = fade_step,
    .cmd = attiny_cmd,
};
