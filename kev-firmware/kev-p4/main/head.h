/* Head pan/tilt controller (see head.c).
 *
 * Turns a normalised point of the camera view into a pan/tilt target and
 * drives the head towards it with the behaviour the face tracker needs:
 * a deadband (small face jitter does not move the head), a low-pass on the
 * command (no twitchy corrections), a rate limit (no slams) and a settle
 * window that the motion detector uses to ignore self-induced motion.
 *
 * There is no head hardware yet: the angles are simulated by integrating
 * the command at the rate limit. When the AS5600 arrives, head_feedback()
 * supplies the real angles and the simulation is bypassed - the rest of
 * the API (targets, busy, settle) stays the same.
 *
 * Convention: pan positive looks right, tilt positive looks down, both in
 * degrees. The camera image centre is (0.5, 0.5).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HEAD_PAN_LIMIT     35.0f /* degrees from centre */
#define HEAD_TILT_LIMIT    20.0f
#define HEAD_MAX_RATE      90.0f /* degrees per second */
#define HEAD_DEADBAND      1.5f  /* degrees */
#define HEAD_LPF_MS        120.0f
#define HEAD_SETTLE_MS     300

typedef struct {
    float pan, tilt;              /* actual (simulated or encoder) */
    float target_pan, target_tilt;
    bool busy;                    /* moving or still settling */
} head_state_t;

void head_init(void);

/* Look at a normalised point of the camera view (0..1, 0.5 = centre). */
void head_look_at(float nx, float ny);

/* Keep the current angle: the current target becomes the actual. */
void head_release(void);

/* Advance the control loop. Call every ~20 ms. */
void head_tick(uint32_t now_ms);

/* True while the head moves or within HEAD_SETTLE_MS after it stopped.
 * Motion detection is paused during this window. */
bool head_busy(void);

void head_state(head_state_t *out);

/* AS5600 hook: real angles in degrees; call every tick when available. */
void head_feedback(float pan_deg, float tilt_deg);

#ifdef __cplusplus
}
#endif
