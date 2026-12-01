/* Face tracking state machine (see face_track.c).
 *
 * Platform agnostic and thread aware in the same style as motion.h: exactly
 * one writer task drives the tracker (face task on the board, the emulator
 * loop on the host) while any task may read the published state through a
 * seqlock. Nothing here touches cameras, PPA or esp-dl - the platform:
 *
 *   1. asks face_track_request() whether a detection is due and where,
 *   2. scales that ROI (PPA on the board) to FACE_INPUT_W x FACE_INPUT_H,
 *   3. runs the detector and calls face_track_result(),
 *   4. calls face_track_tick() at least every ~20 ms for the timeouts.
 *
 * Two modes:
 *   MOTION - no face yet; the ROI comes from the motion detector's box and
 *            the first face found locks the tracker (largest face wins);
 *   LOCK   - only the locked face is tracked. It is re-detected every
 *            FACE_REDETECT_MS and interpolated in between. Losing it for
 *            FACE_LOST_MS or FACE_MAX_MISSES re-detections drops back to
 *            MOTION.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "motion.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Detector input (MSR_S8_V1 is 160x120x3). */
#define FACE_INPUT_W 160
#define FACE_INPUT_H 120

/* Detector cadence and loss tolerance. */
#define FACE_REDETECT_MS   200 /* re-confirm the locked face this often */
#define FACE_SEARCH_MS     250 /* motion-mode search cadence           */
#define FACE_LOST_MS       700 /* grace before FACE_LOCK is dropped    */
#define FACE_MAX_MISSES    3   /* failed re-detections before dropping */
#define FACE_PREDICT_MS    220 /* forward extrapolation cap            */

/* Lock association: minimum IoU for a detection to count as the tracked
 * face. Below that it is a miss, so a different face cannot steal a lock. */
#define FACE_LOCK_IOU      0.10f

typedef struct {
    int x, y, w, h; /* view pixels */
} face_box_t;

/* What the platform has to do next. */
typedef struct {
    face_box_t roi;  /* padded 4:3 ROI in view pixels */
    bool lock;       /* true when re-confirming the locked face */
} face_request_t;

/* One detector result, in detector-input pixels. */
typedef struct {
    int x, y, w, h;
    int score; /* 0..100 */
} face_det_t;

/* Published state. `box` is interpolated to the reader's `now`. */
typedef struct {
    bool face;      /* a face is currently tracked */
    bool locked;    /* FACE_LOCK mode */
    face_box_t box; /* view pixels, predicted to the reader's time */
    int nx, ny, nw, nh; /* same box normalised to 0..1000 of the view */
    int score;      /* 0..100 of the tracked face */
    int faces;      /* faces returned by the last detection */
    int misses;     /* consecutive failed re-detections */
    uint32_t seq;   /* increments per published change */
} face_state_t;

/* ---- writer side (one task) ------------------------------------------ */

/* Configure the view the boxes live in (board: 800x448, the motion view). */
void face_track_init(int view_w, int view_h);

/* Forget the lock, the boxes and the counters. */
void face_track_reset(void);

/* Decide whether a detection is due now (writer side, same task as
 * face_track_result). Detection is NOT paused while the head moves: only
 * motion is, so a moving subject can still be found and locked. */
bool face_track_request(uint32_t now_ms, const motion_status_t *motion,
                        face_request_t *out);

/* Feed one detector run: `dets` are boxed in detector-input pixels of the
 * request's ROI. Called by the face task right after inference. */
void face_track_result(const face_det_t *dets, int n,
                       const face_request_t *req, uint32_t now_ms);

/* Timeouts (grace, misses) and housekeeping. Call every ~20 ms. */
void face_track_tick(uint32_t now_ms);

/* ---- readers (any task) ---------------------------------------------- */

/* Copy the state with the box predicted to `now_ms`. */
void face_track_state(uint32_t now_ms, face_state_t *out);

/* Cheap check for the camera/UI hot paths. */
bool face_track_locked(void);

/* True when the tracker has a confirmed face (locked and recently seen). */
bool face_track_has_face(void);

/* Milliseconds since the last successful detection (UINT32_MAX before the
 * first one). */
uint32_t face_track_age_ms(uint32_t now_ms);

#ifdef __cplusplus
}
#endif
