/* Synthetic face feed for the PC emulator (see face_sim.h).
 *
 * A virtual face drifts across the 480x270 motion view. Every tick:
 *   - the head pause is applied to the shared motion detector,
 *   - a luma grid with the face blob is fed as the camera would,
 *   - the tracker is asked for a ROI and a detection is returned for it,
 *   - the head looks at the face (or at the moving blob).
 * The pattern repeats: 11 s of face, 5 s without, so the FACE_LOCK grace
 * timeout and the way back to MOTION are exercised too.
 */
#include "face_sim.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "camera.h"
#include "face_track.h"
#include "head.h"
#include "motion.h"

#define VIEW_W      480
#define VIEW_H      270
#define CYCLE_MS    16000
#define VISIBLE_MS  11000

/* Virtual face: 52x64 px, drifting +-115 px horizontally. */
#define FACE_W      52
#define FACE_H      64

static uint32_t s_last_feed_ms;
static uint32_t s_last_report_ms;
static unsigned s_phase;
static bool s_was_busy;

/* Synthetic S3 head telemetry: the emulator has no board link, so we run a
 * tiny rate-limited follower toward the P4-generated target and publish it
 * through the same head.h cache the firmware's S3 link task fills. */
static bool s_head_started;
static uint32_t s_head_last_ms;
static uint32_t s_head_settle_until;
static float s_head_pan;
static float s_head_tilt;

static void head_sim_tick(uint32_t now_ms)
{
    float tp, tt;
    head_target_get(&tp, &tt);

    uint32_t dt_ms = now_ms - s_head_last_ms;
    if (dt_ms > 100) {
        dt_ms = 100;
    }
    s_head_last_ms = now_ms;
    const float max_step = 90.0f * (float)dt_ms / 1000.0f;

    bool moved = false;
    const float dp = tp - s_head_pan;
    if (fabsf(dp) > 1.5f) {
        if (dp > max_step) {
            s_head_pan += max_step;
        } else if (dp < -max_step) {
            s_head_pan -= max_step;
        } else {
            s_head_pan += dp;
        }
        moved = true;
    } else {
        s_head_pan = tp;
    }

    const float dt = tt - s_head_tilt;
    if (fabsf(dt) > 1.5f) {
        if (dt > max_step) {
            s_head_tilt += max_step;
        } else if (dt < -max_step) {
            s_head_tilt -= max_step;
        } else {
            s_head_tilt += dt;
        }
        moved = true;
    } else {
        s_head_tilt = tt;
    }

    if (moved) {
        s_head_settle_until = now_ms + 300;
    }
    const bool busy = moved || (int32_t)(s_head_settle_until - now_ms) > 0;
    head_telemetry(s_head_pan, s_head_tilt, busy, false);
}

static void face_at(uint32_t now_ms, int *cx, int *cy)
{
    const double t = (double)now_ms;
    *cx = VIEW_W / 2 + (int)(sin(t * 0.00060) * VIEW_W * 0.24);
    *cy = VIEW_H / 2 + (int)(sin(t * 0.00037 + 1.0) * VIEW_H * 0.10);
}

static void build_grid(uint8_t *grid, int cx, int cy, bool visible)
{
    memset(grid, 40, MOTION_GRID_CELLS);
    if (!visible) {
        return;
    }

    /* the blob's luma alternates, like a live face changing between
     * frames: every cell inside it moves, so the shared detector reports
     * a solid region instead of a one-cell edge band */
    const uint8_t luma = (s_phase & 1u) ? 200 : 130;
    const int rx = (FACE_W * MOTION_GRID_W / VIEW_W + 1) / 2;
    const int ry = (FACE_H * MOTION_GRID_H / VIEW_H + 1) / 2;
    const int gx = cx * MOTION_GRID_W / VIEW_W;
    const int gy = cy * MOTION_GRID_H / VIEW_H;

    for (int y = -ry; y <= ry; y++) {
        const int yy = gy + y;
        if (yy < 0 || yy >= MOTION_GRID_H) {
            continue;
        }
        for (int x = -rx; x <= rx; x++) {
            const int xx = gx + x;
            if (xx < 0 || xx >= MOTION_GRID_W) {
                continue;
            }
            if ((x * x * 100) / (rx * rx) + (y * y * 100) / (ry * ry) > 100) {
                continue;
            }
            grid[yy * MOTION_GRID_W + xx] = luma;
        }
    }
}

/* Map the virtual face into the detector input of `req`'s ROI. Returns 0
 * when the face is outside it (as the real detector would). */
static int detect(const face_request_t *req, int cx, int cy, face_det_t *out)
{
    const int x0 = cx - FACE_W / 2;
    const int y0 = cy - FACE_H / 2;

    /* require the face centre to sit inside the ROI with a margin */
    if (cx < req->roi.x + req->roi.w / 8 ||
        cx > req->roi.x + req->roi.w * 7 / 8 ||
        cy < req->roi.y + req->roi.h / 8 ||
        cy > req->roi.y + req->roi.h * 7 / 8) {
        return 0;
    }

    out->x = (x0 - req->roi.x) * FACE_INPUT_W / req->roi.w;
    out->y = (y0 - req->roi.y) * FACE_INPUT_H / req->roi.h;
    out->w = FACE_W * FACE_INPUT_W / req->roi.w;
    out->h = FACE_H * FACE_INPUT_H / req->roi.h;
    if (out->x < 0) {
        out->w += out->x;
        out->x = 0;
    }
    if (out->y < 0) {
        out->h += out->y;
        out->y = 0;
    }
    if (out->w <= 0 || out->h <= 0) {
        return 0;
    }
    if (out->x + out->w > FACE_INPUT_W) {
        out->w = FACE_INPUT_W - out->x;
    }
    if (out->y + out->h > FACE_INPUT_H) {
        out->h = FACE_INPUT_H - out->y;
    }
    out->score = 96;
    return 1;
}

void face_sim_tick(uint32_t now_ms)
{
    if (!s_head_started) {
        s_head_started = true;
        s_head_last_ms = now_ms;
        head_link_set(true);
    }

    int cx, cy;
    face_at(now_ms, &cx, &cy);
    const bool visible = (now_ms % CYCLE_MS) < VISIBLE_MS;

    /* Head pause: freeze motion while the head moves and just after it
     * stops, exactly like the board camera task does. */
    const bool busy = head_busy();
    if (busy && !s_was_busy) {
        motion_pause(now_ms);
    } else if (!busy && s_was_busy) {
        motion_resume(now_ms);
    }
    s_was_busy = busy;

    /* Synthetic camera frame: ~10 Hz, one luma grid per feed. */
    if (!busy && motion_wants(now_ms) &&
        (uint32_t)(now_ms - s_last_feed_ms) >= 90) {
        uint8_t grid[MOTION_GRID_CELLS];
        s_last_feed_ms = now_ms;
        build_grid(grid, cx, cy, visible);
        s_phase++;
        motion_feed_gray(grid, MOTION_GRID_W, MOTION_GRID_H,
                         VIEW_W, VIEW_H, now_ms);
    }

    face_track_tick(now_ms);

    motion_status_t ms = motion_status();
    face_request_t req;
    if (face_track_request(now_ms, &ms, &req)) {
        face_det_t det;
        int n = visible ? detect(&req, cx, cy, &det) : 0;
        face_track_result(n ? &det : NULL, n, &req, now_ms);
    }

    /* The head looks at the face when there is one, otherwise at the
     * moving region; with neither it holds its angle. Same mirror/flip as
     * the preview (and the eyes), so the demo matches the camera screen. */
    face_state_t fs;
    face_track_state(now_ms, &fs);
    bool mirror = false, flip = false;
    ui_camera_view_transform(&mirror, &flip);
    if (fs.face) {
        float nx = ((float)fs.box.x + fs.box.w * 0.5f) / VIEW_W;
        float ny = ((float)fs.box.y + fs.box.h * 0.5f) / VIEW_H;
        head_look_at(mirror ? 1.0f - nx : nx, flip ? 1.0f - ny : ny);
    } else if (ms.active && ms.bbox_w > 0 && ms.bbox_h > 0) {
        float nx = ((float)ms.bbox_x + ms.bbox_w * 0.5f) / VIEW_W;
        float ny = ((float)ms.bbox_y + ms.bbox_h * 0.5f) / VIEW_H;
        head_look_at(mirror ? 1.0f - nx : nx, flip ? 1.0f - ny : ny);
    } else {
        head_release();
    }
    head_sim_tick(now_ms);

    if (now_ms - s_last_report_ms >= 1000) {
        head_state_t hs;
        s_last_report_ms = now_ms;
        head_state(&hs);
        fprintf(stderr,
                "face_sim: %s lock %d face (%d,%d %dx%d) misses %d | "
                "motion %s head %s pan %+.1f tilt %+.1f\n",
                visible ? "face" : "none", fs.locked ? 1 : 0, fs.box.x,
                fs.box.y, fs.box.w, fs.box.h, fs.misses,
                ms.active ? "on" : "idle", hs.busy ? "moving" : "still",
                (double)hs.pan, (double)hs.tilt);
    }
}
