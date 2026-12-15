/* Head differential kinematics and controller.
 *
 * The two head motors drive a mechanical differential:
 *   axis A = (count1 + count2) / 2   (motors turn the same way)
 *   axis B = (count1 - count2) / 2   (motors turn opposite ways)
 * Depending on the calibration macro HEAD_AXIS_A_IS_PAN, those axes map to the
 * pan/tilt head angles. Target pan/tilt degrees are clamped to the head limits,
 * then pass through the S3-owned deadband, low-pass and rate limit before a
 * simple proportional controller produces per-motor PWM commands.
 */
#pragma once

#include <stdbool.h>

typedef struct {
    float pan_deg, tilt_deg; /* measured head angles */
    bool busy, fault;
    int pwm_m1, pwm_m2;      /* desired logical PWM before ramping */
} head_diff_output_t;

void head_diff_init(void);

/* Clear controller filters, settle timer and latched stall fault. */
void head_diff_reset(void);

/* Convert raw signed encoder counts to measured pan/tilt degrees. */
void head_diff_measure(int count1, int count2, float *pan_deg, float *tilt_deg);

/* Run one 20 ms control tick.
 * count1/count2 are signed encoder counts, applied_m1/applied_m2 are the
 * currently applied (ramped) logical PWM values used by the stall guard. */
void head_diff_update(float target_pan_deg, float target_tilt_deg,
                      int count1, int count2,
                      int applied_m1, int applied_m2,
                      head_diff_output_t *out);
