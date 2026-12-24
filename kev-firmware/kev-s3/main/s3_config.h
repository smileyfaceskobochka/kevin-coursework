/* S3 body-controller configuration: pins, signs and tuning.
 *
 * S3 is the always-on body controller. This file is the single place for the
 * wiring table and the calibration macros that need tuning on the real robot.
 */
#pragma once

/* ---- P4 <-> S3 link (UART1) ---- */
#define PIN_UART_TX   17
#define PIN_UART_RX   18
#define LINK_BAUD     921600
/* A valid P4 frame must arrive within this window to keep the link "up". */
#define LINK_TIMEOUT_MS 500

/* ---- Motor / encoder wiring (see docs/DESIGN.md) ---- */
/* Head motors: one contiguous row, GPIO6 down to GPIO3. */
#define M1_IN1        6
#define M1_IN2        5
#define M2_IN1        4
#define M2_IN2        3
/* Head encoders: one contiguous row, GPIO40 down to GPIO37. */
#define E1_A          40
#define E1_B          39
#define E2_A          38
#define E2_B          37

/* Wheel driver: two H-bridge inputs per wheel motor, left 11/12 and right
 * 13/14. Wheel encoders are not allocated yet, so the wheels run open-loop
 * (see motor.h / motion.c TODO). */
#define WHEEL_L_IN1   11
#define WHEEL_L_IN2   12
#define WHEEL_R_IN1   13
#define WHEEL_R_IN2   14

/* Flip a sign if a motor or its encoder runs the wrong way physically. */
#define M1_SIGN       (+1)
#define M2_SIGN       (+1)
#define E1_SIGN       (+1)
#define E2_SIGN       (+1)
#define WHEEL_L_SIGN  (+1)
#define WHEEL_R_SIGN  (+1)

/* ---- Motor driver tuning (from the bring-up test sketch) ---- */
#define PWM_FREQ      10000   /* try 20000 if the motors whine */
#define RAMP_STEP     10      /* PWM counts per 20 ms control tick */
#define DT_MS         20      /* control tick period */
#define MIN_PWM       60      /* stall check only above this PWM */
#define MIN_COUNTS    2       /* counts per tick that count as "moving" */
#define STALL_MS      250     /* no movement this long = stall */
#define GRACE_MS      200     /* ignore stalls right after a start */

/* ---- Head differential calibration / control ---- */
/* PLACEHOLDER: hardware calibration required. HEAD_COUNTS_PER_DEG is the
 * number of averaged axis counts per degree of physical head motion, and
 * HEAD_AXIS_A_IS_PAN selects whether axis A = (c1+c2)/2 is pan (1) or tilt (0).
 * Signs and these constants must be tuned on the real mechanism. */
#define HEAD_COUNTS_PER_DEG  10.0f
#define HEAD_AXIS_A_IS_PAN   1
#define HEAD_KP_PWM_PER_DEG  8.0f
#define HEAD_SETTLE_TOL_DEG  1.0f

/* Head convention: pan positive looks right, tilt positive looks down. */
#define HEAD_PAN_LIMIT       35.0f
#define HEAD_TILT_LIMIT      20.0f
#define HEAD_DEADBAND        1.5f    /* degrees */
#define HEAD_LPF_MS          120.0f  /* target low-pass time constant */
#define HEAD_MAX_RATE        90.0f   /* degrees per second */
#define HEAD_SETTLE_MS       300     /* settle window before busy clears */

/* ---- Wheel differential tuning (open-loop placeholders) ---- */
#define WHEEL_MAX_LINEAR_MPS 0.5f
#define WHEEL_TRACK_M        0.20f

/* ---- Failsafe ---- */
#define TARGET_TIMEOUT_MS    300     /* no fresh target -> ramp all to zero */
