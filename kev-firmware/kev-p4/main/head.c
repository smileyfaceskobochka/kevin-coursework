/* Head pan/tilt controller (see head.h). */

#include "head.h"

#include <math.h>
#include <stddef.h>

static float s_pan, s_tilt;           /* actual angle */
static float s_pan_cmd, s_tilt_cmd;   /* low-passed command */
static float s_pan_tgt, s_tilt_tgt;   /* requested angle */
static uint32_t s_tick_ms;
static bool s_have_tick;
static uint32_t s_move_ms;            /* last tick the head actually moved */
static volatile bool s_busy;

static bool s_fb_valid;
static float s_fb_pan, s_fb_tilt;

static float approach(float from, float to, float step)
{
    if (to > from) {
        return (to - from <= step) ? to : from + step;
    }
    return (from - to <= step) ? to : from - step;
}

void head_init(void)
{
    s_pan = s_tilt = 0.0f;
    s_pan_cmd = s_tilt_cmd = 0.0f;
    s_pan_tgt = s_tilt_tgt = 0.0f;
    s_tick_ms = 0;
    s_have_tick = false;
    s_move_ms = 0;
    s_busy = false;
    s_fb_valid = false;
    s_fb_pan = s_fb_tilt = 0.0f;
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
    s_pan_tgt = (nx - 0.5f) * 2.0f * HEAD_PAN_LIMIT;
    s_tilt_tgt = (ny - 0.5f) * 2.0f * HEAD_TILT_LIMIT;
}

void head_release(void)
{
    s_pan_tgt = s_pan;
    s_tilt_tgt = s_tilt;
}

void head_tick(uint32_t now_ms)
{
    if (!s_have_tick) {
        s_have_tick = true;
        s_tick_ms = now_ms;
        return;
    }
    const uint32_t dt_ms = now_ms - s_tick_ms;
    if (dt_ms == 0) {
        return;
    }
    s_tick_ms = now_ms;

    /* low-pass the command, but only once the target moved past the
     * deadband - a face wobbling by a degree must not shake the head */
    const float alpha = 1.0f - expf(-(float)dt_ms / HEAD_LPF_MS);
    if (fabsf(s_pan_tgt - s_pan_cmd) > HEAD_DEADBAND) {
        s_pan_cmd += (s_pan_tgt - s_pan_cmd) * alpha;
    }
    if (fabsf(s_tilt_tgt - s_tilt_cmd) > HEAD_DEADBAND) {
        s_tilt_cmd += (s_tilt_tgt - s_tilt_cmd) * alpha;
    }

    /* Actual angle: real feedback when present, otherwise integrate the
     * command at the rate limit so busy/settle behave realistically. */
    if (s_fb_valid) {
        s_pan = s_fb_pan;
        s_tilt = s_fb_tilt;
    } else {
        const float step = HEAD_MAX_RATE * (float)dt_ms / 1000.0f;
        s_pan = approach(s_pan, s_pan_cmd, step);
        s_tilt = approach(s_tilt, s_tilt_cmd, step);
    }

    const bool moving = fabsf(s_pan - s_pan_cmd) > 0.75f ||
                        fabsf(s_tilt - s_tilt_cmd) > 0.75f;
    if (moving) {
        s_move_ms = now_ms;
    }
    s_busy = moving || (now_ms - s_move_ms) < HEAD_SETTLE_MS;
}

bool head_busy(void)
{
    return s_busy;
}

void head_state(head_state_t *out)
{
    if (out == NULL) {
        return;
    }
    out->pan = s_pan;
    out->tilt = s_tilt;
    out->target_pan = s_pan_tgt;
    out->target_tilt = s_tilt_tgt;
    out->busy = s_busy;
}

void head_feedback(float pan_deg, float tilt_deg)
{
    s_fb_pan = pan_deg;
    s_fb_tilt = tilt_deg;
    s_fb_valid = true;
}
