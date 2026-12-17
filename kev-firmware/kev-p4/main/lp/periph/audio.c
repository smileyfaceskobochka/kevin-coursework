/*
 * ES8311 voice-capture codec (LP side).
 *
 * The codec hangs off the panel I2C bus at 0x18, so after the LP takeover
 * this module is the only path to its registers. It is deliberately a
 * register-level driver: the LP core has no room for esp_codec_dev, and it
 * only needs the capture half of the chip.
 *
 * The HP core owns I2S0 (MCLK 6.144 MHz = 384 x 16 kHz, 16-bit) and the PA
 * enable line; it sends AUD_INIT once those clocks are running. Everything
 * here is slave-mode I2S, mono ADC, DAC muted and powered down. There is no
 * tick: init is a one-shot register walk on the command ring, the two
 * runtime commands touch a couple of registers or a short sequence.
 *
 * ASDOUT follows ADCDAT_SEL = 5 (0x44), i.e. I2S slot 0 carries the ADC and
 * slot 1 carries DACR (silent while the DAC is down): the HP side takes the
 * microphone from slot 0.
 *
 * Register sequence derived from the ES8311 datasheet (rev 10.0, section 8)
 * and the Espressif esp_codec_dev driver for the same MCLK/sample-rate pair.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lp/lp_bus.h"
#include "lp/lp_controller.h"
#include "lp_periph.h"

#define ES8311_ADDR         0x18

/* Register map (ES8311 datasheet section 8). */
#define ES8311_REG_RESET    0x00 /* bit7 CSM_ON, bit6 MSC (0 = slave)        */
#define ES8311_REG_CLK1     0x01 /* clock source: MCLK pin, not inverted     */
#define ES8311_REG_CLK2     0x02 /* MCLK pre-divider / pre-multiplier        */
#define ES8311_REG_CLK3     0x03 /* ADC speed mode + oversampling            */
#define ES8311_REG_CLK4     0x04 /* DAC oversampling                         */
#define ES8311_REG_CLK5     0x05 /* ADC/DAC clock divider                    */
#define ES8311_REG_CLK6     0x06 /* BCLK divider (master mode only)          */
#define ES8311_REG_CLK7     0x07 /* LRCK divider high                        */
#define ES8311_REG_CLK8     0x08 /* LRCK divider low                         */
#define ES8311_REG_SDP_IN   0x09 /* DAC port: bit6 mute, 4:2 word length     */
#define ES8311_REG_SDP_OUT  0x0A /* ADC port: bit6 mute, 4:2 word length     */
#define ES8311_REG_SYS0B    0x0B /* power-up timing                          */
#define ES8311_REG_SYS0C    0x0C /* power-up timing                          */
#define ES8311_REG_SYS0D    0x0D /* analog power state machine               */
#define ES8311_REG_SYS0E    0x0E /* ADC analog power                         */
#define ES8311_REG_SYS10    0x10 /* bias / reference                         */
#define ES8311_REG_SYS11    0x11 /* VMID select                              */
#define ES8311_REG_SYS12    0x12 /* bit1 DAC power down                      */
#define ES8311_REG_SYS13    0x13 /* output driver                            */
#define ES8311_REG_SYS14    0x14 /* ADC input select + mic PGA (3:0, 3 dB)   */
#define ES8311_REG_ADC_RAMP 0x15 /* ADC ramp rate                            */
#define ES8311_REG_ADC_GAIN 0x16 /* bit3 ADC_RAMCLR, 2:0 ADC digital gain    */
#define ES8311_REG_ADC_VOL  0x17 /* ADC volume                               */
#define ES8311_REG_ADC_HPF1 0x1B /* ADC high-pass filter 1                   */
#define ES8311_REG_ADC_HPF2 0x1C /* ADC high-pass filter 2                   */
#define ES8311_REG_DAC_MUTE 0x31 /* bits 6:5 DAC mute                        */
#define ES8311_REG_DAC_RAMP 0x37 /* DAC ramp rate                            */
#define ES8311_REG_GP44     0x44 /* data routing / reference pins            */
#define ES8311_REG_GP45     0x45 /* GP control                               */

/* Serial-port field values for 16-bit I2S. Word length 0b011 sits in bits
 * 4:2, the format field in 1:0 is 0 for I2S; bit6 mutes the port. */
#define ES8311_SDP_16BIT    0x0C
#define ES8311_SDP_MUTE     0x40

typedef struct {
    uint8_t reg;
    uint8_t val;
} es8311_reg_t;

/* Full init for 6.144 MHz MCLK / 16 kHz: pre-div 3, pre-mult 2 -> 4.096 MHz
 * internal clock, single speed, ADC/DAC dividers of 1 (256 x oversampling).
 * The block order is the one proven by the Espressif driver, and the DAC is
 * left muted and powered down throughout. */
static const es8311_reg_t INIT_SEQ[] = {
    /* I2C pad noise immunity; the first write after power-up is sometimes
     * lost, so the Espressif driver sends it twice. */
    { ES8311_REG_GP44,     0x08 },
    { ES8311_REG_GP44,     0x08 },

    { ES8311_REG_CLK1,     0x30 }, /* codec clock off while configuring  */
    { ES8311_REG_CLK2,     0x00 },
    { ES8311_REG_CLK3,     0x10 },
    { ES8311_REG_ADC_GAIN, 0x20 }, /* digital gain fixed at 0 dB         */
    { ES8311_REG_CLK4,     0x10 },
    { ES8311_REG_CLK5,     0x00 },
    { ES8311_REG_SYS0B,    0x00 },
    { ES8311_REG_SYS0C,    0x00 },
    { ES8311_REG_SYS10,    0x1F },
    { ES8311_REG_SYS11,    0x7F },
    { ES8311_REG_RESET,    0x80 }, /* chip on, slave (all clocks inputs) */
    { ES8311_REG_CLK1,     0x3F }, /* MCLK from the pin, not inverted    */
    { ES8311_REG_SYS13,    0x10 },
    { ES8311_REG_ADC_HPF1, 0x0A },
    { ES8311_REG_ADC_HPF2, 0x6A },
    { ES8311_REG_GP44,     0x58 }, /* internal reference                 */

    /* 6.144 MHz / 16 kHz clocking. */
    { ES8311_REG_CLK2,     0x48 },
    { ES8311_REG_CLK3,     0x10 },
    { ES8311_REG_CLK4,     0x20 },
    { ES8311_REG_CLK5,     0x00 },
    { ES8311_REG_CLK6,     0x03 },
    { ES8311_REG_CLK7,     0x00 },
    { ES8311_REG_CLK8,     0xFF },

    /* 16-bit I2S; DAC input muted (the DAC is unused), ADC output live. */
    { ES8311_REG_SDP_IN,   ES8311_SDP_16BIT | ES8311_SDP_MUTE },
    { ES8311_REG_SDP_OUT,  ES8311_SDP_16BIT },

    /* Analog: ADC + PGA up, DAC powered down. */
    { ES8311_REG_ADC_VOL,  0xBF }, /* 0 dB                              */
    { ES8311_REG_SYS0E,    0x02 }, /* ADC analog power                  */
    { ES8311_REG_SYS12,    0x02 }, /* bit1: DAC powered down            */
    { ES8311_REG_SYS14,    0x10 }, /* LINSEL=01 analog mic, PGA 0 dB     */
    { ES8311_REG_SYS0D,    0x01 }, /* analog blocks up                  */
    { ES8311_REG_ADC_RAMP, 0x40 },
    { ES8311_REG_DAC_RAMP, 0x08 },
    { ES8311_REG_GP45,     0x00 },
    { ES8311_REG_DAC_MUTE, 0x60 },
};

/* Capture standby: mute the ADC serial output, then drop the ADC and the
 * analog state machine. Mirrors the ADC part of the driver's suspend. */
static const es8311_reg_t STANDBY_SEQ[] = {
    { ES8311_REG_SDP_OUT,  ES8311_SDP_16BIT | ES8311_SDP_MUTE },
    { ES8311_REG_ADC_VOL,  0x00 },
    { ES8311_REG_SYS0E,    0xFF },
    { ES8311_REG_SYS0D,    0xFA },
    { ES8311_REG_ADC_RAMP, 0x00 },
};

/* Capture enable: undo STANDBY_SEQ without touching the clock dividers. */
static const es8311_reg_t ENABLE_SEQ[] = {
    { ES8311_REG_RESET,    0x80 },
    { ES8311_REG_CLK1,     0x3F },
    { ES8311_REG_SDP_OUT,  ES8311_SDP_16BIT },
    { ES8311_REG_ADC_VOL,  0xBF },
    { ES8311_REG_SYS0E,    0x02 },
    { ES8311_REG_SYS0D,    0x01 },
    { ES8311_REG_ADC_RAMP, 0x40 },
};

static bool es_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    periph_shared.aud_ok = lp_bus_write(ES8311_ADDR, buf, sizeof(buf));
    return periph_shared.aud_ok;
}

static bool es_read(uint8_t reg, uint8_t *val)
{
    periph_shared.aud_ok = lp_bus_write_read(ES8311_ADDR, &reg, 1, val, 1);
    return periph_shared.aud_ok;
}

/* Stop at the first NAK: a dead codec costs one timeout, not a whole
 * sequence of them, which keeps the LP loop's worst case short. */
static bool es_write_seq(const es8311_reg_t *seq, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!es_write(seq[i].reg, seq[i].val)) {
            return false;
        }
    }
    return true;
}

/* Slider 0..100 -> microphone PGA step. Register 0x14 bits 3:0 (PGAGAIN)
 * select 0..30 dB in 3 dB steps (values 0..10); bits 7:4 hold LINSEL/DMIC
 * and are preserved. The mapping rounds linearly across 0..100:
 * 0-4 -> 0 dB, 5-14 -> 3 dB, 15-24 -> 6 dB, 25-34 -> 9 dB, 35-44 -> 12 dB,
 * 45-54 -> 15 dB, 55-64 -> 18 dB, 65-74 -> 21 dB, 75-84 -> 24 dB,
 * 85-94 -> 27 dB, 95-100 -> 30 dB. ADC digital gain (0x16 bits 2:0) stays
 * fixed at 0 dB, so total mic gain is 0..30 dB and the default slider 60
 * lands on 18 dB rather than a hot +30 dB analog floor. */
static bool aud_gain_set(uint32_t gain)
{
    if (gain > 100u) {
        gain = 100u;
    }
    const uint8_t step = (uint8_t)((gain * 10u + 50u) / 100u);

    uint8_t regv;
    if (!es_read(ES8311_REG_SYS14, &regv)) {
        return false;
    }
    return es_write(ES8311_REG_SYS14, (uint8_t)((regv & ~0x0Fu) | step));
}

/* No codec access at LP boot: I2S0 and the MCLK are not running yet, and
 * the HP core sends AUD_INIT from the command ring once they are. */
static void audio_init(void)
{
    periph_shared.aud_ok = 0;
    periph_shared.aud_ready = 0;
}

static bool audio_cmd(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                      uint32_t *result)
{
    (void)arg1;

    bool ok;

    switch (cmd) {
    case LP_CMD_AUD_INIT:
        /* Reset the analog state machine first; the Espressif driver only
         * does that when 0x0D reads back dirty, but a blind write is one
         * transaction and always safe. */
        ok = es_write(ES8311_REG_SYS0D, 0xFA) &&
             es_write_seq(INIT_SEQ, sizeof(INIT_SEQ) / sizeof(INIT_SEQ[0])) &&
             aud_gain_set(arg0);
        periph_shared.aud_ready = ok ? 1 : 0;
        *result = ok ? 1u : 0u;
        return true;

    case LP_CMD_AUD_GAIN:
        ok = aud_gain_set(arg0);
        *result = ok ? 1u : 0u;
        return true;

    case LP_CMD_AUD_ENABLE:
        if (arg0) {
            ok = es_write_seq(ENABLE_SEQ,
                              sizeof(ENABLE_SEQ) / sizeof(ENABLE_SEQ[0]));
        } else {
            ok = es_write_seq(STANDBY_SEQ,
                              sizeof(STANDBY_SEQ) / sizeof(STANDBY_SEQ[0]));
        }
        *result = ok ? 1u : 0u;
        return true;

    default:
        return false;
    }
}

const lp_periph_t lp_periph_audio = {
    .name = "audio",
    .init = audio_init,
    .cmd = audio_cmd,
};
