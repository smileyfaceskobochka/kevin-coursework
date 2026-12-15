/*
 * OV5647 camera sensor runtime controls (LP side).
 *
 * The sensor's SCCB lines share the panel I2C bus, so after the LP
 * takeover this module is the only path to the sensor registers. It
 * implements the live settings the Camera screen exposes:
 *
 *   auto exposure   (0x3503: AEC/AGC manual bits)
 *   manual exposure (0x3500..02 exposure lines, 0x350a/b gain code)
 *   test pattern    (0x503d bit 7)
 *   stream off/on   (0x4800 MIPI lanes, 0x0100 stream enable)
 *
 * Mirror and flip are NOT sensor settings any more: the CPU preview
 * scaler does them, so the sensor keeps its native Bayer phase and the
 * ISP's GBRG order stays correct. Flipping the sensor changes the Bayer
 * order, which is what used to shift the colours.
 *
 * Once per second the module publishes exposure, gain, measured luma
 * average and the AEC mode into the shared mailbox for the HP log.
 */

#include <stdbool.h>
#include <stdint.h>

#include "lp/lp_bus.h"
#include "lp/lp_controller.h"
#include "lp_periph.h"

#define OV5647_ADDR             0x36
#define OV5647_REG_AEC_CTRL     0x3503 /* bit0 AEC manual, bit1 AGC manual  */
#define OV5647_REG_EXP_HI       0x3500
#define OV5647_REG_EXP_MID      0x3501
#define OV5647_REG_EXP_LO       0x3502
#define OV5647_REG_GAIN_HI      0x350A
#define OV5647_REG_GAIN_LO      0x350B
#define OV5647_REG_AVG          0x5693 /* measured image luma average       */
#define OV5647_REG_TESTPAT      0x503D /* bit 7: colour bar test pattern    */
#define OV5647_REG_MIPI_CTRL00  0x4800 /* MIPI clock lane / bus idle        */
#define OV5647_REG_STREAM       0x0100 /* bit 0: streaming                  */

/* 0x4800 fields, named as in the sensor driver's settings header. The
 * sensor always uses the non-continuous MIPI clock, so the clock lane is
 * gated during blanking and parked disabled while streaming is off. */
#define OV5647_MIPI_CTRL00_CLOCK_LANE_DISABLE  0x01
#define OV5647_MIPI_CTRL00_BUS_IDLE            0x04
#define OV5647_MIPI_CTRL00_CLOCK_LANE_GATE     0x20

/* Manual exposure curve. The slider is 2..235, like the old AE target
 * range. Up to 80 it spends the whole range on exposure time (31 lines
 * .. one 50 fps frame); above 80 exposure stays at one frame and gain
 * takes over (2x .. 15.5x). Default 80 is therefore one full frame at
 * 2x gain. */
#define EXP_LEVEL_MIN       2
#define EXP_LEVEL_MAX       235
#define EXP_LEVEL_KNEE      80
#define EXP_LINES_MIN       31
#define EXP_LINES_MAX       980
#define EXP_GAIN_MIN        32   /* code/16 = 2x  */
#define EXP_GAIN_MAX        248  /* code/16 = 15.5x */

#define TELEMETRY_TICKS     100  /* 10 ms tick -> ~1 Hz */

static bool s_manual;

static bool cam_write(uint16_t reg, uint8_t val)
{
    uint8_t buf[3] = { (uint8_t)(reg >> 8), (uint8_t)reg, val };
    return lp_bus_write(OV5647_ADDR, buf, sizeof(buf));
}

static bool cam_read_burst(uint16_t reg, uint8_t *buf, size_t len)
{
    uint8_t a[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };
    return lp_bus_write_read(OV5647_ADDR, a, sizeof(a), buf, len);
}

static uint8_t cam_read(uint16_t reg, bool *ok)
{
    uint8_t val = 0;
    *ok = cam_read_burst(reg, &val, 1);
    return val;
}

/* Single-bit register field, read-modify-write like the sensor driver. */
static void cam_rmw(uint16_t reg, uint8_t bit, bool on)
{
    bool ok;
    uint8_t val = cam_read(reg, &ok);
    if (!ok) {
        periph_shared.cam_ok = 0;
        return;
    }
    val = (uint8_t)((val & ~(1u << bit)) | ((on ? 1u : 0u) << bit));
    periph_shared.cam_ok = cam_write(reg, val);
}

/* Mirror of ov5647_set_stream(): program the MIPI lane state first, then
 * the stream enable bit, in the same order as the sensor driver. */
static void cam_stream(bool on)
{
    uint8_t val = OV5647_MIPI_CTRL00_BUS_IDLE |
                  OV5647_MIPI_CTRL00_CLOCK_LANE_GATE;
    if (!on) {
        val |= OV5647_MIPI_CTRL00_CLOCK_LANE_DISABLE;
    }

    bool ok = cam_write(OV5647_REG_MIPI_CTRL00, val);
    ok = cam_write(OV5647_REG_STREAM, on ? 0x01 : 0x00) && ok;
    periph_shared.cam_ok = ok;
}

/* The thresholds the sensor driver's ov5647_set_AE_target() programs.
 * Stable AE window is +-8%, fast thresholds double/halve it. */
static void cam_ae_target(int target)
{
    if (target < 2) {
        target = 2;
    } else if (target > 235) {
        target = 235;
    }

    const int ae_low = target * 23 / 25;
    const int ae_high = target * 27 / 25;
    int fast_high = ae_high << 1;
    if (fast_high > 255) {
        fast_high = 255;
    }
    const int fast_low = ae_low >> 1;

    static const uint16_t regs[6] = {
        0x3a0f, 0x3a10, 0x3a1b, 0x3a1e, 0x3a11, 0x3a1f,
    };
    const uint8_t vals[6] = {
        (uint8_t)ae_high, (uint8_t)ae_low,
        (uint8_t)ae_high, (uint8_t)ae_low,
        (uint8_t)fast_high, (uint8_t)fast_low,
    };

    bool ok = true;
    for (int i = 0; i < 6; i++) {
        ok = cam_write(regs[i], vals[i]) && ok;
    }
    periph_shared.cam_ok = ok;
}

static void cam_exposure_auto(bool on)
{
    if (on) {
        /* Back to the sensor's own AEC/AGC and a neutral target. */
        periph_shared.cam_ok = cam_write(OV5647_REG_AEC_CTRL, 0x00);
        cam_ae_target(80);
        s_manual = false;
        periph_shared.cam_manual = 0;
    } else {
        /* Take over both loops; the exposure command fills the values. */
        periph_shared.cam_ok = cam_write(OV5647_REG_AEC_CTRL, 0x03);
        s_manual = true;
        periph_shared.cam_manual = 1;
    }
}

/* Slider level -> exposure lines + gain code, then the three exposure
 * bytes and the two gain bytes. Writing 0x3503 first makes sure the AEC
 * and AGC loops are held before their outputs are overwritten. */
static void cam_exposure_manual(int level)
{
    if (level < EXP_LEVEL_MIN) {
        level = EXP_LEVEL_MIN;
    } else if (level > EXP_LEVEL_MAX) {
        level = EXP_LEVEL_MAX;
    }

    int lines;
    int gain;
    if (level <= EXP_LEVEL_KNEE) {
        lines = EXP_LINES_MIN +
                (level - EXP_LEVEL_MIN) * (EXP_LINES_MAX - EXP_LINES_MIN) /
                    (EXP_LEVEL_KNEE - EXP_LEVEL_MIN);
        gain = EXP_GAIN_MIN;
    } else {
        lines = EXP_LINES_MAX;
        gain = EXP_GAIN_MIN +
               (level - EXP_LEVEL_KNEE) * (EXP_GAIN_MAX - EXP_GAIN_MIN) /
                   (EXP_LEVEL_MAX - EXP_LEVEL_KNEE);
    }

    const uint32_t exp16 = (uint32_t)lines * 16u;

    bool ok = cam_write(OV5647_REG_AEC_CTRL, 0x03);
    ok = cam_write(OV5647_REG_EXP_HI, (uint8_t)((exp16 >> 16) & 0x0f)) && ok;
    ok = cam_write(OV5647_REG_EXP_MID, (uint8_t)((exp16 >> 8) & 0xff)) && ok;
    ok = cam_write(OV5647_REG_EXP_LO, (uint8_t)(exp16 & 0xff)) && ok;
    ok = cam_write(OV5647_REG_GAIN_HI, (uint8_t)((gain >> 8) & 0x03)) && ok;
    ok = cam_write(OV5647_REG_GAIN_LO, (uint8_t)(gain & 0xff)) && ok;

    periph_shared.cam_ok = ok;
    periph_shared.cam_exp = (uint16_t)exp16;
    periph_shared.cam_gain = (uint16_t)gain;
    s_manual = true;
    periph_shared.cam_manual = 1;
}

/* Exposure and gain are 16 bits; 0x3501/02 and 0x350a/b are the low
 * halves and are enough for every mode this sensor runs here. */
static void cam_telemetry(void)
{
    uint8_t b[2];
    bool ok = true;

    if (cam_read_burst(OV5647_REG_EXP_MID, b, 2)) {
        periph_shared.cam_exp = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
    } else {
        ok = false;
    }
    if (cam_read_burst(OV5647_REG_GAIN_HI, b, 2)) {
        periph_shared.cam_gain = (uint16_t)(((uint16_t)(b[0] & 0x03) << 8) |
                                            b[1]);
    } else {
        ok = false;
    }

    bool ok2;
    periph_shared.cam_avg = cam_read(OV5647_REG_AVG, &ok2);
    ok = ok2 && ok;
    periph_shared.cam_aec = cam_read(OV5647_REG_AEC_CTRL, &ok2);
    ok = ok2 && ok;

    /* Trust the hardware for the mode bits; keep the local flag in sync
     * in case a register write was lost. */
    s_manual = (periph_shared.cam_aec & 0x01u) != 0;
    periph_shared.cam_manual = s_manual ? 1 : 0;
    periph_shared.cam_telemetry_ok = ok ? 1 : 0;
}

static void camera_init(void)
{
    /* The mode table leaves the sensor in auto exposure; make the target
     * explicit and publish a clean initial state. */
    periph_shared.cam_ok = cam_write(OV5647_REG_AEC_CTRL, 0x00);
    cam_ae_target(80);
    s_manual = false;
    periph_shared.cam_manual = 0;
    periph_shared.cam_telemetry_ok = 0;
}

static void camera_tick(void)
{
    static uint32_t ticks;

    if (++ticks < TELEMETRY_TICKS) {
        return;
    }
    ticks = 0;
    cam_telemetry();
}

static bool camera_cmd(uint32_t cmd, uint32_t arg0, uint32_t arg1,
                       uint32_t *result)
{
    switch (cmd) {
    /* Raw SCCB access for the Settings-tab register lab. The write is
     * queued first so a following read (same ring, same order) reads
     * back what was just written; cam_ok reports the SCCB result. */
    case LP_CMD_CAM_REG_WR: {
        const bool ok = cam_write((uint16_t)arg0, (uint8_t)arg1);
        periph_shared.cam_ok = ok;
        *result = ok ? 1u : 0u;
        return true;
    }

    case LP_CMD_CAM_REG_RD: {
        bool ok = false;
        const uint8_t val = cam_read((uint16_t)arg0, &ok);
        periph_shared.cam_ok = ok;
        *result = (uint32_t)val | (ok ? 0x100u : 0u); /* bit8 = SCCB acked */
        return true;
    }

    case LP_CMD_CAM_EXP_AUTO:
        cam_exposure_auto(arg0 != 0);
        return true;

    case LP_CMD_CAM_EXPOSURE:
        cam_exposure_manual((int)arg0);
        return true;

    case LP_CMD_CAM_TESTPAT:
        cam_rmw(OV5647_REG_TESTPAT, 7, arg0 != 0);
        return true;

    case LP_CMD_CAM_STREAM:
        cam_stream(arg0 != 0);
        *result = periph_shared.cam_ok ? 1u : 0u;
        return true;

    default:
        return false;
    }
}

const lp_periph_t lp_periph_camera = {
    .name = "camera",
    .init = camera_init,
    .tick = camera_tick,
    .cmd = camera_cmd,
};
