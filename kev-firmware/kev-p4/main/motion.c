/* Motion detection (see motion.h). */

#include "motion.h"

#include <stddef.h>
#include <string.h>

/* Analyse at most ~10 times per second even if the sensor runs faster. */
#define ANALYSIS_PERIOD_MS  90

/* Sub-sample inside each cell when the scalar path feeds a full frame:
 * each cell is ~16x16 source pixels on the board. */
#define SAMPLE_STRIDE       4

/* A cell must have at least this many changed neighbours (8-neighbourhood)
 * before it counts: sensor noise is spatially independent, real objects
 * always span several cells. This is what keeps a dark, high-gain image
 * from latching the detector. */
#define MIN_NEIGHBOURS      2

/* Ignore leftovers: require this many changed cells of the 1400. */
#define MIN_CELLS           10

static volatile bool s_enabled = true;
static volatile int s_sensitivity = 50;

static uint8_t s_cur[MOTION_GRID_CELLS];
static int16_t s_cur_n[MOTION_GRID_CELLS];  /* mean-normalised current */
static int16_t s_prev_n[MOTION_GRID_CELLS]; /* last mean-normalised grid */
static int16_t s_diff[MOTION_GRID_CELLS];   /* |current - previous| */
static uint8_t s_cand[MOTION_GRID_CELLS];   /* over the threshold */
static int s_threshold;                     /* last adaptive threshold */
static int s_noise;                         /* last measured noise floor */
static volatile bool s_have_prev;
static volatile bool s_paused;
static uint32_t s_pause_ms;
static uint32_t s_last_ms;
static uint32_t s_hold_until;
static int s_frame_w;
static int s_frame_h;

/* Published result. Single writer (feed), many readers (UI, future PC
 * consumer). A seqlock keeps the status, the mask and the mask's frame
 * dimensions coherent without a mutex: the sequence is odd while a write
 * is in progress. */
static volatile uint32_t s_seq;
static motion_status_t s_status;
static uint8_t s_mask[MOTION_GRID_CELLS];
static int s_mask_w;
static int s_mask_h;
static uint8_t s_changed[MOTION_GRID_CELLS];
static const uint8_t s_zero[MOTION_GRID_CELLS];

static void publish(const motion_status_t *st, const uint8_t *mask,
                    int mask_w, int mask_h)
{
    s_seq++;
    __sync_synchronize();
    s_status = *st;
    if (mask != NULL) {
        memcpy(s_mask, mask, sizeof(s_mask));
        s_mask_w = mask_w;
        s_mask_h = mask_h;
    }
    __sync_synchronize();
    s_seq++;
}

void motion_copy_mask(uint8_t *mask)
{
    if (mask == NULL) {
        return;
    }
    for (;;) {
        const uint32_t s1 = s_seq;
        if (s1 & 1u) {
            continue;
        }
        memcpy(mask, s_mask, sizeof(s_mask));
        __sync_synchronize();
        if (s_seq == s1) {
            break;
        }
    }
}

void motion_set_enabled(bool on)
{
    s_enabled = on;
    if (!on) {
        s_have_prev = false;
        motion_status_t st = { 0 };
        st.enabled = false;
        st.sensitivity = s_sensitivity;
        st.grid_w = MOTION_GRID_W;
        st.grid_h = MOTION_GRID_H;
        publish(&st, s_zero, 0, 0);
    }
}

bool motion_get_enabled(void)
{
    return s_enabled;
}

void motion_set_sensitivity(int sensitivity)
{
    if (sensitivity < 0) {
        sensitivity = 0;
    } else if (sensitivity > 100) {
        sensitivity = 100;
    }
    s_sensitivity = sensitivity;
}

int motion_get_sensitivity(void)
{
    return s_sensitivity;
}

void motion_reset(void)
{
    s_have_prev = false;
    s_hold_until = 0;
    motion_status_t st = { 0 };
    st.sensitivity = s_sensitivity;
    st.grid_w = MOTION_GRID_W;
    st.grid_h = MOTION_GRID_H;
    publish(&st, s_zero, 0, 0);
}

void motion_pause(uint32_t now_ms)
{
    if (!s_paused) {
        s_paused = true;
        s_pause_ms = now_ms;
    }
}

void motion_resume(uint32_t now_ms)
{
    if (!s_paused) {
        return;
    }
    s_paused = false;
    /* Shift the hold across the pause so "motion" does not time out just
     * because the detector was not allowed to run, then forget the stale
     * reference frame. */
    if ((int32_t)(s_hold_until - s_pause_ms) > 0) {
        s_hold_until += now_ms - s_pause_ms;
    }
    s_have_prev = false;
}

bool motion_paused(void)
{
    return s_paused;
}

bool motion_wants(uint32_t now_ms)
{
    if (!s_enabled || s_paused) {
        return false;
    }
    return !s_have_prev ||
           (uint32_t)(now_ms - s_last_ms) >= ANALYSIS_PERIOD_MS;
}

/* Average luma of one grid cell of an RGB888 frame (B,G,R byte order). */
static uint8_t cell_luma(const uint8_t *rgb, int w, int h, int gx, int gy)
{
    const int x0 = gx * w / MOTION_GRID_W;
    const int x1 = (gx + 1) * w / MOTION_GRID_W;
    const int y0 = gy * h / MOTION_GRID_H;
    const int y1 = (gy + 1) * h / MOTION_GRID_H;

    uint32_t sum = 0;
    uint32_t n = 0;
    for (int y = y0; y < y1; y += SAMPLE_STRIDE) {
        const uint8_t *row = rgb + (size_t)y * (size_t)w * 3u;
        for (int x = x0; x < x1; x += SAMPLE_STRIDE) {
            const uint8_t *p = row + (size_t)x * 3u;
            sum += (uint32_t)p[2] * 77u + (uint32_t)p[1] * 150u +
                   (uint32_t)p[0] * 29u;
            n++;
        }
    }
    return n ? (uint8_t)((sum / n) >> 8) : 0;
}

/* Resample an arbitrary GRAY8 grid into the fixed analysis grid. */
static void grid_from_gray(const uint8_t *g, int gw, int gh)
{
    if (gw == MOTION_GRID_W && gh == MOTION_GRID_H) {
        memcpy(s_cur, g, MOTION_GRID_CELLS);
        return;
    }

    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        const int y0 = gy * gh / MOTION_GRID_H;
        const int y1 = (gy + 1) * gh / MOTION_GRID_H;
        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            const int x0 = gx * gw / MOTION_GRID_W;
            const int x1 = (gx + 1) * gw / MOTION_GRID_W;
            uint32_t sum = 0;
            uint32_t n = 0;
            for (int y = y0; y < y1; y++) {
                const uint8_t *row = g + (size_t)y * (size_t)gw;
                for (int x = x0; x < x1; x++) {
                    sum += row[x];
                    n++;
                }
            }
            s_cur[gy * MOTION_GRID_W + gx] = n ? (uint8_t)(sum / n) : 0;
        }
    }
}

/* Compare s_cur against the previous frame, update the hold and publish.
 *
 * Motion is frame-to-frame change, not "differs from a background", so the
 * rectangles disappear as soon as things stop moving instead of holding a
 * scene change for seconds. Three filters make that usable on a dark,
 * high-gain sensor:
 *
 *   1. both grids are mean-normalised, so a uniform brightness step
 *      (AEC/AEC gain change, flicker) cancels out of the difference;
 *   2. the threshold never drops below a noise floor taken from the 60th
 *      percentile of the cell deltas: most cells are static, so that
 *      tracks the sensor's current noise;
 *   3. a changed cell needs MIN_NEIGHBOURS changed neighbours. Sensor noise
 *      is spatially independent, real moving objects are not.
 *
 * MIN_CELLS then rejects whatever is left. */
static bool analyze(uint32_t now_ms)
{
    int32_t sum = 0;
    for (int i = 0; i < MOTION_GRID_CELLS; i++) {
        sum += s_cur[i];
    }
    const int mean = (int)(sum / MOTION_GRID_CELLS);

    for (int i = 0; i < MOTION_GRID_CELLS; i++) {
        s_cur_n[i] = (int16_t)((int)s_cur[i] - mean);
    }

    if (!s_have_prev) {
        memcpy(s_prev_n, s_cur_n, sizeof(s_prev_n));
        s_have_prev = true;
        motion_status_t st = { 0 };
        st.sensitivity = s_sensitivity;
        st.grid_w = MOTION_GRID_W;
        st.grid_h = MOTION_GRID_H;
        st.frame_w = s_frame_w;
        st.frame_h = s_frame_h;
        /* Re-priming after a head pause must not erase the box the face
         * tracker is still searching in. */
        if (s_status.active) {
            st.active = true;
            st.cells = s_status.cells;
            st.bbox_x = s_status.bbox_x;
            st.bbox_y = s_status.bbox_y;
            st.bbox_w = s_status.bbox_w;
            st.bbox_h = s_status.bbox_h;
            st.bbox_nx = s_status.bbox_nx;
            st.bbox_ny = s_status.bbox_ny;
            st.bbox_nw = s_status.bbox_nw;
            st.bbox_nh = s_status.bbox_nh;
        }
        publish(&st, s_zero, s_frame_w, s_frame_h);
        return true;
    }

    int max_delta = 0;
    for (int i = 0; i < MOTION_GRID_CELLS; i++) {
        int d = (int)s_cur_n[i] - (int)s_prev_n[i];
        if (d < 0) {
            d = -d;
        }
        if (d > 255) {
            d = 255;
        }
        s_diff[i] = (int16_t)d;
        if (d > max_delta) {
            max_delta = d;
        }
    }
    memcpy(s_prev_n, s_cur_n, sizeof(s_prev_n));

    uint16_t hist[64] = { 0 };
    for (int i = 0; i < MOTION_GRID_CELLS; i++) {
        const int v = s_diff[i] > 63 ? 63 : s_diff[i];
        hist[v]++;
    }
    int noise = 0;
    int acc = 0;
    const int target = MOTION_GRID_CELLS * 60 / 100;
    for (int v = 0; v < 64; v++) {
        acc += hist[v];
        if (acc >= target) {
            noise = v;
            break;
        }
    }

    /* Higher sensitivity -> smaller per-cell luma step, but never below
     * the measured noise. */
    int threshold = 4 + (100 - s_sensitivity) * 20 / 100;
    if (threshold < noise + 4) {
        threshold = noise + 4;
    }
    if (threshold > 63) {
        threshold = 63;
    }
    s_threshold = threshold;
    s_noise = noise;

    for (int i = 0; i < MOTION_GRID_CELLS; i++) {
        s_cand[i] = s_diff[i] >= threshold ? 1 : 0;
    }

    int changed = 0;
    int min_x = MOTION_GRID_W, min_y = MOTION_GRID_H;
    int max_x = -1, max_y = -1;
    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++) {
                const int yy = gy + dy;
                if (yy < 0 || yy >= MOTION_GRID_H) {
                    continue;
                }
                for (int dx = -1; dx <= 1; dx++) {
                    const int xx = gx + dx;
                    if ((dx == 0 && dy == 0) ||
                        xx < 0 || xx >= MOTION_GRID_W) {
                        continue;
                    }
                    n += s_cand[yy * MOTION_GRID_W + xx];
                }
            }

            const int i = gy * MOTION_GRID_W + gx;
            const bool hit = s_cand[i] && n >= MIN_NEIGHBOURS;
            s_changed[i] = hit ? 1 : 0;
            if (hit) {
                changed++;
                if (gx < min_x) min_x = gx;
                if (gx > max_x) max_x = gx;
                if (gy < min_y) min_y = gy;
                if (gy > max_y) max_y = gy;
            }
        }
    }

    const bool fresh = changed >= MIN_CELLS;
    if (fresh) {
        s_hold_until = now_ms + MOTION_HOLD_MS;
    }
    const bool active = fresh ||
                        ((int32_t)(s_hold_until - now_ms) > 0);

    motion_status_t st = { 0 };
    st.active = active;
    st.cells = changed;
    st.sensitivity = s_sensitivity;
    st.threshold = threshold;
    st.noise = noise;
    st.max_delta = max_delta;
    st.grid_w = MOTION_GRID_W;
    st.grid_h = MOTION_GRID_H;
    st.frame_w = s_frame_w;
    st.frame_h = s_frame_h;

    /* A fresh detection updates the box; during the hold the previous
     * box is kept (s_status still holds it). */
    if (fresh && s_frame_w > 0 && s_frame_h > 0) {
        st.bbox_x = min_x * s_frame_w / MOTION_GRID_W;
        st.bbox_y = min_y * s_frame_h / MOTION_GRID_H;
        st.bbox_w = (max_x - min_x + 1) * s_frame_w / MOTION_GRID_W;
        st.bbox_h = (max_y - min_y + 1) * s_frame_h / MOTION_GRID_H;
        st.bbox_nx = min_x * MOTION_NORM_MAX / MOTION_GRID_W;
        st.bbox_ny = min_y * MOTION_NORM_MAX / MOTION_GRID_H;
        st.bbox_nw = (max_x - min_x + 1) * MOTION_NORM_MAX / MOTION_GRID_W;
        st.bbox_nh = (max_y - min_y + 1) * MOTION_NORM_MAX / MOTION_GRID_H;
    } else if (active) {
        st.bbox_x = s_status.bbox_x;
        st.bbox_y = s_status.bbox_y;
        st.bbox_w = s_status.bbox_w;
        st.bbox_h = s_status.bbox_h;
        st.bbox_nx = s_status.bbox_nx;
        st.bbox_ny = s_status.bbox_ny;
        st.bbox_nw = s_status.bbox_nw;
        st.bbox_nh = s_status.bbox_nh;
    }
    publish(&st, fresh ? s_changed : NULL,
            fresh ? s_frame_w : 0, fresh ? s_frame_h : 0);
    return true;
}

bool motion_feed(const uint8_t *rgb888, int w, int h, uint32_t now_ms)
{
    if (!s_enabled || rgb888 == NULL || w <= 0 || h <= 0) {
        s_have_prev = false;
        return false;
    }
    if (!motion_wants(now_ms)) {
        return false;
    }
    s_last_ms = now_ms;
    s_frame_w = w;
    s_frame_h = h;

    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            s_cur[gy * MOTION_GRID_W + gx] = cell_luma(rgb888, w, h, gx, gy);
        }
    }
    return analyze(now_ms);
}

bool motion_feed_gray(const uint8_t *gray8, int gw, int gh,
                      int frame_w, int frame_h, uint32_t now_ms)
{
    if (!s_enabled || gray8 == NULL || gw <= 0 || gh <= 0) {
        s_have_prev = false;
        return false;
    }
    if (!motion_wants(now_ms)) {
        return false;
    }
    s_last_ms = now_ms;
    s_frame_w = frame_w > 0 ? frame_w : gw;
    s_frame_h = frame_h > 0 ? frame_h : gh;

    grid_from_gray(gray8, gw, gh);
    return analyze(now_ms);
}

motion_status_t motion_status(void)
{
    motion_status_t st;
    for (;;) {
        const uint32_t s1 = s_seq;
        if (s1 & 1u) {
            continue; /* writer in progress */
        }
        st = s_status;
        __sync_synchronize();
        if (s_seq == s1) {
            break;
        }
    }
    st.enabled = s_enabled;
    st.sensitivity = s_sensitivity;
    return st;
}

void motion_snapshot(motion_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    for (;;) {
        const uint32_t s1 = s_seq;
        if (s1 & 1u) {
            continue;
        }
        out->status = s_status;
        memcpy(out->mask, s_mask, sizeof(out->mask));
        __sync_synchronize();
        if (s_seq == s1) {
            out->seq = s1 / 2;
            break;
        }
    }
    out->status.enabled = s_enabled;
    out->status.sensitivity = s_sensitivity;
}

bool motion_active(void)
{
    const motion_status_t st = motion_status();
    return st.enabled && st.active;
}

int motion_grid_cells(void)
{
    return MOTION_GRID_CELLS;
}

void motion_get_grid(int *w, int *h)
{
    if (w != NULL) {
        *w = MOTION_GRID_W;
    }
    if (h != NULL) {
        *h = MOTION_GRID_H;
    }
}

int motion_regions(motion_region_t *out, int max)
{
    static uint8_t scan[MOTION_GRID_CELLS];
    static uint8_t used[MOTION_GRID_CELLS];
    int fw, fh;

    for (;;) {
        const uint32_t s1 = s_seq;
        if (s1 & 1u) {
            continue;
        }
        memcpy(scan, s_mask, sizeof(scan));
        fw = s_mask_w;
        fh = s_mask_h;
        __sync_synchronize();
        if (s_seq == s1) {
            break;
        }
    }

    memset(used, 0, sizeof(used));
    int n = 0;
    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            const int i = gy * MOTION_GRID_W + gx;
            if (!scan[i] || used[i]) {
                continue;
            }

            int x1 = gx;
            while (x1 + 1 < MOTION_GRID_W &&
                   scan[gy * MOTION_GRID_W + x1 + 1]) {
                x1++;
            }

            int y1 = gy;
            while (y1 + 1 < MOTION_GRID_H) {
                int x = gx;
                for (; x <= x1; x++) {
                    if (!scan[(y1 + 1) * MOTION_GRID_W + x]) {
                        break;
                    }
                }
                if (x <= x1) {
                    break;
                }
                y1++;
            }

            for (int y = gy; y <= y1; y++) {
                for (int x = gx; x <= x1; x++) {
                    used[y * MOTION_GRID_W + x] = 1;
                }
            }

            if (out != NULL && n < max) {
                motion_region_t *r = &out[n];
                r->gx0 = gx;
                r->gy0 = gy;
                r->gx1 = x1;
                r->gy1 = y1;
                r->cells = (x1 - gx + 1) * (y1 - gy + 1);
                r->nx = gx * MOTION_NORM_MAX / MOTION_GRID_W;
                r->ny = gy * MOTION_NORM_MAX / MOTION_GRID_H;
                r->nw = (x1 - gx + 1) * MOTION_NORM_MAX / MOTION_GRID_W;
                r->nh = (y1 - gy + 1) * MOTION_NORM_MAX / MOTION_GRID_H;
                if (fw > 0 && fh > 0) {
                    r->x = gx * fw / MOTION_GRID_W;
                    r->y = gy * fh / MOTION_GRID_H;
                    r->w = (x1 - gx + 1) * fw / MOTION_GRID_W;
                    r->h = (y1 - gy + 1) * fh / MOTION_GRID_H;
                } else {
                    r->x = r->y = r->w = r->h = 0;
                }
            }
            n++;
        }
    }
    return n;
}

void motion_map_to_view(int nx, int ny, int nw, int nh,
                        int zoom_pct, bool mirror, bool flip,
                        int view_w, int view_h, motion_view_rect_t *out)
{
    if (out == NULL) {
        return;
    }
    if (zoom_pct < 100) {
        zoom_pct = 100;
    }
    if (nw < 0) {
        nw = 0;
    }
    if (nh < 0) {
        nh = 0;
    }

    /* view_frac = (norm * zoom - 500 * (zoom - 100)) / 100000 */
    const int64_t off = 500LL * (zoom_pct - 100);
    int64_t x = ((int64_t)nx * zoom_pct - off) * view_w / 100000;
    int64_t y = ((int64_t)ny * zoom_pct - off) * view_h / 100000;
    int64_t w = (int64_t)nw * zoom_pct * view_w / 100000;
    int64_t h = (int64_t)nh * zoom_pct * view_h / 100000;

    if (mirror) {
        x = view_w - x - w;
    }
    if (flip) {
        y = view_h - y - h;
    }

    /* clip to the viewport */
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > view_w) {
        w = view_w - x;
    }
    if (y + h > view_h) {
        h = view_h - y;
    }
    if (w < 2) {
        w = 2;
    }
    if (h < 2) {
        h = 2;
    }

    out->x = (int)x;
    out->y = (int)y;
    out->w = (int)w;
    out->h = (int)h;
}
