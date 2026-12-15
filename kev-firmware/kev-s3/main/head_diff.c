#include "head_diff.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "s3_config.h"

static float s_cmd_pan, s_cmd_tilt;
static float s_filt_a, s_filt_b;
static float s_ref_a, s_ref_b;
static int s_settle_ms;
static int s_last_c1, s_last_c2;
static bool s_sync_counts;
static int s_stall_ms[2];
static int s_grace_ms[2];
static bool s_fault;

static float clampf(float v, float lo, float hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static void axis_to_angles(float a, float b, float *pan, float *tilt)
{
    if (HEAD_AXIS_A_IS_PAN) {
        *pan = a;
        *tilt = b;
    } else {
        *tilt = a;
        *pan = b;
    }
}

void head_diff_reset(void)
{
    s_cmd_pan = 0.0f;
    s_cmd_tilt = 0.0f;
    s_filt_a = 0.0f;
    s_filt_b = 0.0f;
    s_ref_a = 0.0f;
    s_ref_b = 0.0f;
    s_settle_ms = HEAD_SETTLE_MS;
    s_last_c1 = 0;
    s_last_c2 = 0;
    s_sync_counts = true;
    for (int i = 0; i < 2; i++) {
        s_stall_ms[i] = 0;
        s_grace_ms[i] = GRACE_MS;
    }
    s_fault = false;
}

void head_diff_init(void)
{
    head_diff_reset();
}

void head_diff_measure(int count1, int count2, float *pan_deg, float *tilt_deg)
{
    const float a = ((float)(count1 + count2) * 0.5f) / HEAD_COUNTS_PER_DEG;
    const float b = ((float)(count1 - count2) * 0.5f) / HEAD_COUNTS_PER_DEG;
    axis_to_angles(a, b, pan_deg, tilt_deg);
}

static void stall_check_one(int idx, int applied_pwm, int delta_counts)
{
    if (abs(applied_pwm) < MIN_PWM) {
        s_stall_ms[idx] = 0;
        s_grace_ms[idx] = GRACE_MS;
        return;
    }
    if (s_grace_ms[idx] > 0) {
        s_grace_ms[idx] -= DT_MS;
        s_stall_ms[idx] = 0;
        return;
    }
    if (abs(delta_counts) < MIN_COUNTS) {
        s_stall_ms[idx] += DT_MS;
    } else {
        s_stall_ms[idx] = 0;
    }
    if (s_stall_ms[idx] >= STALL_MS) {
        s_fault = true;
        s_stall_ms[idx] = 0;
    }
}

void head_diff_update(float target_pan_deg, float target_tilt_deg,
                      int count1, int count2,
                      int applied_m1, int applied_m2,
                      head_diff_output_t *out)
{
    memset(out, 0, sizeof(*out));

    float meas_a = ((float)(count1 + count2) * 0.5f) / HEAD_COUNTS_PER_DEG;
    float meas_b = ((float)(count1 - count2) * 0.5f) / HEAD_COUNTS_PER_DEG;
    axis_to_angles(meas_a, meas_b, &out->pan_deg, &out->tilt_deg);

    /* Clamp incoming targets to the safety limits owned by S3. */
    target_pan_deg = clampf(target_pan_deg, -HEAD_PAN_LIMIT, HEAD_PAN_LIMIT);
    target_tilt_deg = clampf(target_tilt_deg, -HEAD_TILT_LIMIT, HEAD_TILT_LIMIT);

    /* Explicit stop (targets zero) clears a latched stall fault. */
    if (s_fault && fabsf(target_pan_deg) < 0.01f &&
        fabsf(target_tilt_deg) < 0.01f) {
        head_diff_reset();
    }

    if (s_sync_counts) {
        s_last_c1 = count1;
        s_last_c2 = count2;
        s_sync_counts = false;
    }

    if (s_fault) {
        out->fault = true;
        out->busy = false;
        out->pwm_m1 = 0;
        out->pwm_m2 = 0;
        return;
    }

    /* Deadband on requested angles. */
    if (fabsf(target_pan_deg - s_cmd_pan) > HEAD_DEADBAND) {
        s_cmd_pan = target_pan_deg;
    }
    if (fabsf(target_tilt_deg - s_cmd_tilt) > HEAD_DEADBAND) {
        s_cmd_tilt = target_tilt_deg;
    }

    float tgt_a, tgt_b;
    axis_to_angles(s_cmd_pan, s_cmd_tilt, &tgt_a, &tgt_b);

    /* Low-pass filter on the accepted target. */
    const float alpha = (float)DT_MS / (HEAD_LPF_MS + (float)DT_MS);
    s_filt_a += alpha * (tgt_a - s_filt_a);
    s_filt_b += alpha * (tgt_b - s_filt_b);

    /* Rate limit the reference trajectory. */
    const float dt_s = (float)DT_MS / 1000.0f;
    const float max_step = HEAD_MAX_RATE * dt_s;
    const float da = clampf(s_filt_a - s_ref_a, -max_step, max_step);
    const float db = clampf(s_filt_b - s_ref_b, -max_step, max_step);
    s_ref_a += da;
    s_ref_b += db;

    const float err_a = s_ref_a - meas_a;
    const float err_b = s_ref_b - meas_b;
    const float cmd_a = clampf(HEAD_KP_PWM_PER_DEG * err_a, -255.0f, 255.0f);
    const float cmd_b = clampf(HEAD_KP_PWM_PER_DEG * err_b, -255.0f, 255.0f);

    /* Differential mixing: m1 = axisA + axisB, m2 = axisA - axisB. */
    int m1 = (int)(cmd_a + cmd_b);
    int m2 = (int)(cmd_a - cmd_b);
    if (m1 > 255) m1 = 255; else if (m1 < -255) m1 = -255;
    if (m2 > 255) m2 = 255; else if (m2 < -255) m2 = -255;

    /* Busy/settle window: settle completes only after remaining within
     * tolerance with the reference stopped for HEAD_SETTLE_MS. */
    const bool at_rest =
        fabsf(err_a) <= HEAD_SETTLE_TOL_DEG &&
        fabsf(err_b) <= HEAD_SETTLE_TOL_DEG &&
        fabsf(s_filt_a - s_ref_a) < 0.01f &&
        fabsf(s_filt_b - s_ref_b) < 0.01f;
    if (at_rest) {
        if (s_settle_ms < HEAD_SETTLE_MS) {
            s_settle_ms += DT_MS;
        }
    } else {
        s_settle_ms = 0;
    }

    /* Stall guard on actual encoder movement vs applied PWM. */
    const int d1 = count1 - s_last_c1;
    const int d2 = count2 - s_last_c2;
    s_last_c1 = count1;
    s_last_c2 = count2;
    stall_check_one(0, applied_m1, d1);
    stall_check_one(1, applied_m2, d2);

    if (s_fault) {
        out->fault = true;
        out->busy = false;
        out->pwm_m1 = 0;
        out->pwm_m2 = 0;
        return;
    }

    out->pwm_m1 = m1;
    out->pwm_m2 = m2;
    out->busy = s_settle_ms < HEAD_SETTLE_MS;
}
