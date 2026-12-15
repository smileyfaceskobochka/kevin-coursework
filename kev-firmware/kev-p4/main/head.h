/* Head target generation + S3 telemetry cache (see head.c).
 *
 * P4 computes WHERE the head should look (normalised camera point ->
 * pan/tilt targets in degrees) and sends those targets to the S3 over the
 * link. S3 computes HOW (deadband, LPF, rate limit, differential
 * kinematics, encoder loops, settle/busy) and reports measured state back;
 * this module caches that telemetry for the motion detector and UI.
 *
 * Convention: pan positive looks right, tilt positive looks down, both in
 * degrees. The camera image centre is (0.5, 0.5).
 *
 * The shared state is published with sequence counters (seqlock style) so
 * core 1 (face task) and core 0 (S3 link task) never observe torn floats.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HEAD_PAN_LIMIT  35.0f /* degrees from centre */
#define HEAD_TILT_LIMIT 20.0f

typedef struct {
    float pan, tilt;              /* measured angles from S3 telemetry */
    float target_pan, target_tilt;/* last requested target */
    bool busy;                    /* S3 reports moving or settling */
    bool fault;                   /* S3 reported a head fault/stall */
    bool link_ok;                 /* fresh S3 link/telemetry available */
} head_state_t;

void head_init(void);

/* Set a target from a normalised point of the camera view (0..1, 0.5 = centre). */
void head_look_at(float nx, float ny);

/* Hold the current measured angle: target becomes actual telemetry. */
void head_release(void);

/* Current target snapshot for the S3 link task. */
void head_target_get(float *pan_deg, float *tilt_deg);

/* Publish the latest state received from S3. */
void head_telemetry(float pan_deg, float tilt_deg, bool busy, bool fault);

/* Link online state; a stale link clears busy so the motion detector resumes. */
void head_link_set(bool ok);

/* True while S3 reports moving or within the settle window and the link is up. */
bool head_busy(void);

void head_state(head_state_t *out);

#ifdef __cplusplus
}
#endif
