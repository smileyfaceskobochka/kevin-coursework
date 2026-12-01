/*
 * Motion detection (see motion.c).
 *
 * Frame differencing on a coarse luma grid: the visible 16:9 view is split
 * into MOTION_GRID_W x MOTION_GRID_H cells, each cell is reduced to its
 * average luma, and cells whose luma moved past a sensitivity threshold are
 * counted. A short hold keeps the "motion" state alive between frames.
 *
 * Two feeds are available:
 *   - motion_feed()      scalar: RGB888 frame -> grid (emulator / fallback)
 *   - motion_feed_gray() already-reduced GRAY8 grid (PPA on the board)
 *
 * The module is platform agnostic (plain C, no LVGL/IDF): the board camera
 * task, the emulator webcam and any future consumer (e.g. the PC YOLO
 * harness) use the same public API below.
 *
 * Concurrency: one writer (the frame source) calls the feed functions; any
 * number of readers use the snapshot/region accessors. All published data
 * is guarded by a seqlock, so readers never see a torn status/mask.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* C ABI: the module is plain C so the same source can be linked into the
 * firmware, the emulator and a PC-side harness (C or C++). */
#ifdef __cplusplus
extern "C" {
#endif

/* Grid covering the visible 16:9 view. 50x28 = 1400 cells; the board gets
 * this from a 1/4 PPA RGB888->GRAY8 downscale of 800x448 (200x112) that the
 * grid resampler box-averages into cells. */
#define MOTION_GRID_W 50
#define MOTION_GRID_H 28
#define MOTION_GRID_CELLS (MOTION_GRID_W * MOTION_GRID_H)

/* How long a detection stays "active" after the last changed frame; long
 * enough to bridge a couple of missed analyses, short enough that the
 * rectangles clear right after the movement stops. */
#define MOTION_HOLD_MS 800

/* Normalised coordinates use this scale: 0..1000 of the fed frame. */
#define MOTION_NORM_MAX 1000

typedef struct {
    bool enabled;
    bool active;        /* motion currently detected (incl. hold)      */
    int sensitivity;    /* 0..100, higher = more sensitive             */

    /* Detector tuning actually used for the last analysis: the adaptive
     * threshold (luma counts per cell), the measured sensor noise floor it
     * was clamped to, and the largest single-cell delta seen. Handy for
     * diagnostics / a PC harness. */
    int threshold;
    int noise;
    int max_delta;

    int grid_w;         /* analysis grid (MOTION_GRID_W x MOTION_GRID_H) */
    int grid_h;
    int cells;          /* changed grid cells in the last analysis     */

    /* Bounding box of the changed cells, in pixels of the fed frame. */
    int frame_w;
    int frame_h;
    int bbox_x;
    int bbox_y;
    int bbox_w;
    int bbox_h;

    /* Same box normalised to 0..1000 of the fed frame, so the UI (and a
     * PC consumer) can map it onto any preview size. */
    int bbox_nx;
    int bbox_ny;
    int bbox_nw;
    int bbox_nh;
} motion_status_t;

/* One moving region: a rectangle decomposed from the changed-cell mask. */
typedef struct {
    int gx0, gy0, gx1, gy1; /* inclusive grid cells                     */
    int x, y, w, h;         /* same rect in fed-frame pixels            */
    int nx, ny, nw, nh;     /* same rect normalised 0..1000             */
    int cells;              /* changed cells covered by the rectangle   */
} motion_region_t;

/* A coherent copy of everything the module publishes. */
typedef struct {
    motion_status_t status;
    uint8_t mask[MOTION_GRID_CELLS]; /* 0 = unchanged, 1 = changed      */
    uint32_t seq;                    /* increments per new analysis     */
} motion_snapshot_t;

/* A rectangle in some view's pixel space (e.g. the 480x270 preview). */
typedef struct {
    int x, y, w, h;
} motion_view_rect_t;

/* ---- configuration ---------------------------------------------------- */

/* Defaults: enabled, sensitivity 50. */
void motion_set_enabled(bool on);
bool motion_get_enabled(void);

void motion_set_sensitivity(int sensitivity);
int motion_get_sensitivity(void);

/* ---- feeds (single writer) -------------------------------------------- */

/* True when a new analysis would run now (enabled and the ~10 Hz period
 * has elapsed). Lets a hardware feed skip the downscale work. */
bool motion_wants(uint32_t now_ms);

/* Analyse one tightly packed RGB888 frame (B,G,R byte order, as LVGL
 * uses on little-endian). `now_ms` is a monotonic millisecond clock;
 * analysis is throttled to ~10 Hz internally. Returns true when a new
 * analysis actually ran. The grid is taken from the full frame, so the
 * caller should pass an already 16:9-cropped frame. */
bool motion_feed(const uint8_t *rgb888, int w, int h, uint32_t now_ms);

/* Analyse a GRAY8 luma grid (gw x gh, row-major). `frame_w/frame_h` are
 * the source pixel dimensions the grid covers, used for the reported box.
 * The grid is resampled to MOTION_GRID_W x MOTION_GRID_H if needed. */
bool motion_feed_gray(const uint8_t *gray8, int gw, int gh,
                      int frame_w, int frame_h, uint32_t now_ms);

/* Forget the previous frame, the hold and the published mask. Useful when
 * the source switches (screen change, camera restart). */
void motion_reset(void);

/* Freeze the detector while the head moves: feeds are ignored, the hold
 * does not expire and the last status/box stays published (the face
 * search keeps using it). motion_resume() drops the stale reference frame
 * so the first new analysis only re-primes the baseline instead of
 * reporting self-induced motion. */
void motion_pause(uint32_t now_ms);
void motion_resume(uint32_t now_ms);
bool motion_paused(void);

/* ---- readers (any task) ----------------------------------------------- */

/* Copy the last published result (safe to call from another task). */
motion_status_t motion_status(void);

/* Coherent status + mask + sequence number in one copy. */
void motion_snapshot(motion_snapshot_t *out);

/* Copy the changed-cell mask of the last fresh detection, row-major
 * MOTION_GRID_W x MOTION_GRID_H, 0 = unchanged, 1 = changed. The UI uses
 * it to paint rectangles exactly over the moving regions. During the
 * hold the last fresh mask is kept. `mask` must hold GRID_CELLS bytes. */
void motion_copy_mask(uint8_t *mask);

/* Decompose the current mask into rectangles (greedy horizontal/vertical
 * growing). Fills up to `max` entries of `out` and returns the total count,
 * which may be larger than `max`; pass out = NULL to only count. Regions
 * are ordered top-to-bottom, left-to-right. */
int motion_regions(motion_region_t *out, int max);

/* Grid geometry. */
int motion_grid_cells(void);
void motion_get_grid(int *w, int *h);

/* True while motion is detected or held. */
bool motion_active(void);

/* ---- geometry helper -------------------------------------------------- */

/* Map a normalised rect (0..1000 of the unzoomed view) onto a `view_w` x
 * `view_h` viewport, applying a zoom percentage (100 = whole view) and
 * optional mirror/flip - the same transform the platform scaler uses for
 * the preview. The result is clipped to the viewport. */
void motion_map_to_view(int nx, int ny, int nw, int nh,
                        int zoom_pct, bool mirror, bool flip,
                        int view_w, int view_h, motion_view_rect_t *out);

#ifdef __cplusplus
}
#endif
