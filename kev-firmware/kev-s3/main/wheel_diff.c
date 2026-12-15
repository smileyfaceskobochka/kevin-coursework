#include "wheel_diff.h"

#include <string.h>

#include "s3_config.h"

static float s_odom_left_m;
static float s_odom_right_m;

static int clamp_pwm(float v)
{
    if (v > 255.0f) return 255;
    if (v < -255.0f) return -255;
    return (int)v;
}

void wheel_diff_init(void)
{
    s_odom_left_m = 0.0f;
    s_odom_right_m = 0.0f;
}

void wheel_diff_reset_odom(void)
{
    s_odom_left_m = 0.0f;
    s_odom_right_m = 0.0f;
}

void wheel_diff_update(float target_linear_mps, float target_yaw_rate_radps,
                       int applied_left, int applied_right, float dt_s,
                       wheel_diff_output_t *out)
{
    memset(out, 0, sizeof(*out));

    /* Differential drive mixing: yaw positive turns left (right faster). */
    const float half_track = WHEEL_TRACK_M * 0.5f;
    float v_left = target_linear_mps - target_yaw_rate_radps * half_track;
    float v_right = target_linear_mps + target_yaw_rate_radps * half_track;

    /* Avoid division by zero if the calibration macro is misconfigured. */
    const float max_linear = WHEEL_MAX_LINEAR_MPS > 0.01f
                                 ? WHEEL_MAX_LINEAR_MPS
                                 : 0.01f;
    out->pwm_left = clamp_pwm(v_left / max_linear * 255.0f);
    out->pwm_right = clamp_pwm(v_right / max_linear * 255.0f);

    /* Open-loop estimate from the applied PWM (wheel encoders not fitted). */
    const float est_left = ((float)applied_left / 255.0f) * max_linear;
    const float est_right = ((float)applied_right / 255.0f) * max_linear;

    out->linear_mps = (est_left + est_right) * 0.5f;
    out->yaw_rate_radps = (WHEEL_TRACK_M > 0.01f)
                              ? (est_right - est_left) / WHEEL_TRACK_M
                              : 0.0f;

    s_odom_left_m += est_left * dt_s;
    s_odom_right_m += est_right * dt_s;
    out->odom_left_m = s_odom_left_m;
    out->odom_right_m = s_odom_right_m;
}
