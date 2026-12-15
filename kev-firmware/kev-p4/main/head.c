/* Head target generation + S3 telemetry cache (see head.h). */

#include "head.h"

#include <stddef.h>

static volatile float s_target_pan, s_target_tilt;
static volatile uint32_t s_target_seq;

static volatile float s_meas_pan, s_meas_tilt;
static volatile bool s_meas_busy, s_meas_fault;
static volatile uint32_t s_meas_seq;

static volatile bool s_link_ok;

/* ---- seqlock-style snapshot helpers (single 32-bit aligned fields) ---- */

static void target_publish(float pan, float tilt)
{
    s_target_seq++;
    __sync_synchronize();
    s_target_pan = pan;
    s_target_tilt = tilt;
    __sync_synchronize();
    s_target_seq++;
}

static void target_snapshot(float *pan, float *tilt)
{
    for (;;) {
        const uint32_t a = s_target_seq;
        __sync_synchronize();
        const float p = s_target_pan;
        const float t = s_target_tilt;
        __sync_synchronize();
        if ((a & 1u) == 0 && s_target_seq == a) {
            *pan = p;
            *tilt = t;
            return;
        }
    }
}

static void telemetry_publish(float pan, float tilt, bool busy, bool fault)
{
    s_meas_seq++;
    __sync_synchronize();
    s_meas_pan = pan;
    s_meas_tilt = tilt;
    s_meas_busy = busy;
    s_meas_fault = fault;
    __sync_synchronize();
    s_meas_seq++;
}

static void telemetry_snapshot(float *pan, float *tilt, bool *busy,
                               bool *fault)
{
    for (;;) {
        const uint32_t a = s_meas_seq;
        __sync_synchronize();
        const float p = s_meas_pan;
        const float t = s_meas_tilt;
        const bool b = s_meas_busy;
        const bool f = s_meas_fault;
        __sync_synchronize();
        if ((a & 1u) == 0 && s_meas_seq == a) {
            *pan = p;
            *tilt = t;
            *busy = b;
            *fault = f;
            return;
        }
    }
}

/* ---- public API ------------------------------------------------------- */

void head_init(void)
{
    s_target_seq = 0;
    s_target_pan = 0.0f;
    s_target_tilt = 0.0f;
    s_meas_seq = 0;
    s_meas_pan = 0.0f;
    s_meas_tilt = 0.0f;
    s_meas_busy = false;
    s_meas_fault = false;
    s_link_ok = false;
    __sync_synchronize();
}

void head_look_at(float nx, float ny)
{
    if (nx < 0.0f) {
        nx = 0.0f;
    } else if (nx > 1.0f) {
        nx = 1.0f;
    }
    if (ny < 0.0f) {
        ny = 0.0f;
    } else if (ny > 1.0f) {
        ny = 1.0f;
    }
    target_publish((nx - 0.5f) * 2.0f * HEAD_PAN_LIMIT,
                   (ny - 0.5f) * 2.0f * HEAD_TILT_LIMIT);
}

void head_release(void)
{
    float p = 0.0f, t = 0.0f;
    if (s_link_ok) {
        bool b, f;
        telemetry_snapshot(&p, &t, &b, &f);
    }
    target_publish(p, t);
}

void head_target_get(float *pan_deg, float *tilt_deg)
{
    if (pan_deg == NULL || tilt_deg == NULL) {
        return;
    }
    target_snapshot(pan_deg, tilt_deg);
}

void head_telemetry(float pan_deg, float tilt_deg, bool busy, bool fault)
{
    telemetry_publish(pan_deg, tilt_deg, busy, fault);
}

void head_link_set(bool ok)
{
    s_link_ok = ok;
}

bool head_busy(void)
{
    if (!s_link_ok) {
        return false;
    }
    float p, t;
    bool busy, fault;
    telemetry_snapshot(&p, &t, &busy, &fault);
    return busy;
}

void head_state(head_state_t *out)
{
    if (out == NULL) {
        return;
    }
    const bool link = s_link_ok;
    float mp, mt;
    bool busy, fault;
    telemetry_snapshot(&mp, &mt, &busy, &fault);
    float tp, tt;
    target_snapshot(&tp, &tt);
    out->pan = mp;
    out->tilt = mt;
    out->target_pan = tp;
    out->target_tilt = tt;
    out->busy = link && busy;
    out->fault = fault;
    out->link_ok = link;
}
