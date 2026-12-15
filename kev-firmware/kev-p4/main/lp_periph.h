/*
 * LP-core peripheral controller: shared state and HP<->LP command mailbox.
 *
 * After boot the LP core (40 MHz RISC-V) is the SOLE owner of the panel
 * I2C bus (GPIO7=SDA, GPIO8=SCL). Every device on that bus is driven by
 * an LP-side module (see lp/lp_controller.c):
 *
 *   lp/periph/attiny.c   ATtiny88 power MCU: power-on + backlight PWM/fade
 *   lp/periph/touch.c    FT5x06 touch polling
 *   lp/periph/camera.c   OV5647 runtime register controls (SCCB)
 *   lp/periph/audio.c    ES8311 capture codec (register-level, I2C 0x18)
 *
 * The HP cores never issue I2C on that bus again - they talk to this
 * controller through the mailbox below, which lives in LP RAM.
 *
 * HP accesses the shared struct through the non-cacheable alias the ULP
 * build generates (mapgen adds 0x40000000 to LP VMAs on P4), so HP reads
 * never hit the HP data cache and cannot return stale lines - no msync
 * needed on either side.
 *
 * Commands: an 8-deep ring. HP fills queue[cmd_seq % 8], fences, then
 * bumps cmd_seq - never blocking (it only waits when the ring is full,
 * i.e. the LP core missed 8 ticks). The LP core consumes every pending
 * entry each 10 ms tick and bumps cmd_acked. Result commands (RD /
 * POWERON) additionally wait for their ack and read rd_result. This
 * keeps PWM_SET/PWM_FADE/ATTINY_WR calls O(0) on the HP side so events
 * inside LVGL (button click) and the drag path never stall a frame.
 *
 * Touch samples are published lock-free: fields first, touch_seq++ last
 * (an odd touch_seq means "mid-publish", readers retry).
 */
#pragma once

#include <stdint.h>

/* Panel geometry the LP firmware needs to mirror raw touch coords into
 * screen space (keep in sync with display_config.h) */
#define LP_TOUCH_RES_X  800
#define LP_TOUCH_RES_Y  480

/* HP -> LP commands (lp_periph_cmd_t.cmd field) */
#define LP_CMD_NONE        0u
#define LP_CMD_ATTINY_WR   1u  /* arg0 = reg, arg1 = val                    */
#define LP_CMD_ATTINY_RD   2u  /* arg0 = reg -> result in rd_result         */
#define LP_CMD_POWERON     3u  /* POWERON=1, poll PORTB ready -> rd_result  */
#define LP_CMD_PWM_SET     4u  /* arg0 = pwm (immediate)                    */
#define LP_CMD_PWM_FADE    5u  /* arg0 = target, arg1 = units per tick      */

/* OV5647 runtime controls (the sensor shares the panel bus, so only the
 * LP core can still reach it after the takeover). Mirror / flip are done
 * in the preview scaler, so the sensor keeps its native Bayer phase and
 * the ISP bayer order never has to change. */
#define LP_CMD_CAM_EXP_AUTO 6u  /* arg0 = 0 manual, 1 auto                    */
#define LP_CMD_CAM_EXPOSURE 7u  /* arg0 = manual exposure level, 2..235      */
#define LP_CMD_CAM_TESTPAT  8u  /* arg0 = 0/1                                */
#define LP_CMD_CAM_REG_WR   9u  /* arg0 = reg16, arg1 = val (raw SCCB write)  */
#define LP_CMD_CAM_REG_RD  10u  /* arg0 = reg16 -> rd_result = val            */

/* ES8311 capture codec, also on the panel bus (address 0x18). The HP side
 * programs I2S0 and the MCLK, so the LP core only walks codec registers;
 * the init sequence runs from the command ring once the clocks are live. */
#define LP_CMD_AUD_INIT    11u  /* arg0 = gain 0..100: full ES8311 init, ADC on */
#define LP_CMD_AUD_GAIN    12u  /* arg0 = gain 0..100                         */
#define LP_CMD_AUD_ENABLE  13u  /* arg0 = 0/1 codec capture enable/standby    */

/* Streaming is parked off while the preview path is idle, so the sensor
 * stops driving the CSI lanes instead of running free. */
#define LP_CMD_CAM_STREAM  14u  /* arg0 = 0/1 OV5647 stream off/on            */

#define LP_CMD_MAX          LP_CMD_CAM_STREAM

#define LP_CMD_QUEUE_LEN    8u  /* power of two */

typedef struct {
    volatile uint32_t cmd;
    volatile uint32_t arg0;
    volatile uint32_t arg1;
} lp_periph_cmd_t;

typedef struct {
    /* --- HP -> LP command ring --- */
    volatile uint32_t cmd_seq;      /* HP bumps after filling a slot       */
    volatile uint32_t cmd_acked;    /* LP bumps after executing a slot     */
    volatile uint32_t rd_result;    /* result of the last RD-type command  */
    lp_periph_cmd_t queue[LP_CMD_QUEUE_LEN];

    /* --- config, written by HP after load / before run --- */
    volatile uint32_t touch_en;     /* 1 = LP polls the FT5x06             */
    volatile uint32_t touch_addr;   /* 7-bit FT5x06 I2C address            */

    /* --- LP -> HP status --- */
    volatile uint32_t lp_ready;     /* LP main loop running                */
    volatile uint32_t touch_seq;    /* bumped after every touch publish    */
    volatile int16_t  x;            /* screen coords (already mirrored)    */
    volatile int16_t  y;
    volatile uint8_t  down;
    volatile uint8_t  gesture;      /* GESTURE_ID reg 0x01, latched on rel */
    volatile uint8_t  pwm;          /* current backlight PWM value         */
    volatile uint8_t  attiny_ok;    /* last ATtiny88 transaction ACKed     */
    volatile uint8_t  cam_ok;       /* last camera SCCB transaction ACKed  */
    volatile uint8_t  aud_ok;       /* last ES8311 I2C transaction ACKed   */
    volatile uint8_t  aud_ready;    /* ES8311 init sequence completed OK   */

    /* --- LP -> HP camera telemetry (~1 Hz) --- */
    volatile uint16_t cam_exp;      /* 0x3501/02, 1/16 line units          */
    volatile uint16_t cam_gain;     /* 0x350a/b, 1/16x gain units          */
    volatile uint8_t  cam_avg;      /* 0x5693 measured luma average        */
    volatile uint8_t  cam_aec;      /* 0x3503 (bit0 AEC manual, bit1 AGC)  */
    volatile uint8_t  cam_manual;   /* 1 = manual exposure mode            */
    volatile uint8_t  cam_telemetry_ok; /* last telemetry read ACKed       */
} lp_periph_shared_t;

#ifdef IS_ULP_COCPU
/* LP-side build: the shared object is just a global in LP RAM */
extern lp_periph_shared_t periph_shared;
#else
/* HP-side build: map through the generated ULP header. The linker script
 * (ulp_periph.ld) binds ulp_periph_shared to the non-cacheable HP alias of
 * the LP RAM address, so dereferences are uncached by construction. */
#include "ulp_periph.h"

static inline volatile lp_periph_shared_t *lp_periph_shared(void)
{
    extern uint32_t ulp_periph_shared[];
    return (volatile lp_periph_shared_t *)ulp_periph_shared;
}
#endif
