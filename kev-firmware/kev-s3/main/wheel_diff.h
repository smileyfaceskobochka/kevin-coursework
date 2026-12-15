/* Wheel differential-drive mixing and open-loop telemetry.
 *
 * Body-frame commands (linear m/s, yaw rad/s) are mixed into left/right wheel
 * speeds and scaled to PWM. No wheel encoders are allocated yet, so reported
 * wheel speeds and odometry are open-loop estimates derived from the applied
 * PWM; S3_WHEEL_FLAG_ENC_VALID is never set.
 */
#pragma once

typedef struct {
    int pwm_left, pwm_right;          /* desired logical PWM */
    float linear_mps, yaw_rate_radps; /* estimated from applied PWM */
    float odom_left_m, odom_right_m;
} wheel_diff_output_t;

void wheel_diff_init(void);
void wheel_diff_reset_odom(void);

/* Run one control tick. target_* are fresh body-frame commands; applied_* are
 * the currently ramped logical PWM values used for the open-loop estimate. */
void wheel_diff_update(float target_linear_mps, float target_yaw_rate_radps,
                       int applied_left, int applied_right, float dt_s,
                       wheel_diff_output_t *out);
