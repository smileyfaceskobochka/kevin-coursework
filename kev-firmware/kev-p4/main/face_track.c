/* Face tracking state machine (see face_track.h). */

#include "face_track.h"

#include <limits.h>
#include <string.h>

/* Motion ROI gets 40% padding so a face near the movement has context;
 * the lock ROI keeps the face at ~1/3 of the detector input. */
#define ROI_PAD_MOTION   40
#define ROI_PAD_LOCK     160

/* Writer-owned state (face task / emulator loop only). */
static int s_view_w = 800;
static int s_view_h = 448;
static bool s_inited;

static bool s_locked;
static bool s_have;
static face_box_t s_cur;
static face_box_t s_prev;
static uint32_t s_cur_t;
static uint32_t s_prev_t;
static int s_score;
static int s_faces;
static int s_misses;
static uint32_t s_last_seen;
static uint32_t s_last_det_ms;
static uint32_t s_last_req_ms;

/* Published copy, guarded by a seqlock (one writer, many readers). */
typedef struct {
    bool face;
    bool locked;
    face_box_t box;
    face_box_t prev;
    uint32_t prev_t;
    uint32_t cur_t;
    uint32_t last_seen;
    int score;
    int faces;
    int misses;
    uint32_t seq;
} pub_t;

static volatile uint32_t s_seq;
static pub_t s_pub;

static void publish(void)
{
    s_seq++;
    __sync_synchronize();
    s_pub.face = s_have;
    s_pub.locked = s_locked;
    s_pub.box = s_cur;
    s_pub.prev = s_prev;
    s_pub.prev_t = s_prev_t;
    s_pub.cur_t = s_cur_t;
    s_pub.last_seen = s_last_seen;
    s_pub.score = s_score;
    s_pub.faces = s_faces;
    s_pub.misses = s_misses;
    __sync_synchronize();
    s_pub.seq = s_seq / 2;
    s_seq++;
}

static void read_pub(pub_t *out)
{
    for (;;) {
        const uint32_t s1 = s_seq;
        if (s1 & 1u) {
            continue;
        }
        *out = s_pub;
        __sync_synchronize();
        if (s_seq == s1) {
            return;
        }
    }
}

/* ---- geometry --------------------------------------------------------- */

static int box_cx(const face_box_t *b)
{
    return b->x + b->w / 2;
}

static int box_cy(const face_box_t *b)
{
    return b->y + b->h / 2;
}

static int i64_box_area(const face_box_t *b)
{
    return b->w * b->h;
}

/* IoU as a 0..1000 integer (avoids floats in the hot path). */
static int box_iou_permille(const face_box_t *a, const face_box_t *b)
{
    const int x0 = a->x > b->x ? a->x : b->x;
    const int y0 = a->y > b->y ? a->y : b->y;
    const int x1 = (a->x + a->w) < (b->x + b->w) ? (a->x + a->w)
                                                 : (b->x + b->w);
    const int y1 = (a->y + a->h) < (b->y + b->h) ? (a->y + a->h)
                                                 : (b->y + b->h);
    if (x1 <= x0 || y1 <= y0) {
        return 0;
    }
    const int64_t inter = (int64_t)(x1 - x0) * (y1 - y0);
    const int64_t uni = (int64_t)i64_box_area(a) + i64_box_area(b) - inter;
    if (uni <= 0) {
        return 0;
    }
    return (int)(inter * 1000 / uni);
}

static face_box_t clamp_box(face_box_t b)
{
    if (b.w < 4) {
        b.w = 4;
    }
    if (b.h < 4) {
        b.h = 4;
    }
    if (b.w > s_view_w) {
        b.w = s_view_w;
    }
    if (b.h > s_view_h) {
        b.h = s_view_h;
    }
    if (b.x < 0) {
        b.x = 0;
    }
    if (b.y < 0) {
        b.y = 0;
    }
    if (b.x > s_view_w - b.w) {
        b.x = s_view_w - b.w;
    }
    if (b.y > s_view_h - b.h) {
        b.y = s_view_h - b.h;
    }
    return b;
}

/* 4:3 ROI around `b`, matching the detector input exactly (w is a
 * multiple of 4, h = w*3/4) so the PPA scales without aspect error. */
static face_box_t roi_from_box(face_box_t b, int pad_pct)
{
    const int cx = box_cx(&b);
    const int cy = box_cy(&b);
    int w = b.w + b.w * pad_pct / 100;
    int h = b.h + b.h * pad_pct / 100;

    if (w < 4) {
        w = 4;
    }
    if (h < 4) {
        h = 4;
    }
    if (w * 3 < h * 4) {
        w = (h * 4 + 3) / 4;
    }
    w = (w + 3) & ~3;
    h = w * 3 / 4;

    /* never upscale into the detector, never leave the view */
    if (w < FACE_INPUT_W) {
        w = FACE_INPUT_W;
    }
    if (w > s_view_w) {
        w = s_view_w & ~3;
    }
    if (w * 3 / 4 > s_view_h) {
        w = (s_view_h * 4 / 3) & ~3;
    }
    h = w * 3 / 4;

    b.x = cx - w / 2;
    b.y = cy - h / 2;
    b.w = w;
    b.h = h;
    return clamp_box(b);
}

/* Linear forward prediction of the box centre, capped at FACE_PREDICT_MS. */
static face_box_t predict_box(const pub_t *p, uint32_t now_ms)
{
    face_box_t b = p->box;
    if (!p->face || p->cur_t <= p->prev_t) {
        return b;
    }
    uint32_t dt = p->cur_t - p->prev_t;
    if (dt > 2000) {
        return b;
    }
    uint32_t ahead = now_ms - p->cur_t;
    if ((int32_t)ahead < 0) {
        ahead = 0;
    }
    if (ahead > FACE_PREDICT_MS) {
        ahead = FACE_PREDICT_MS;
    }
    if (ahead == 0) {
        return b;
    }

    const int64_t vx = ((int64_t)box_cx(&p->box) - box_cx(&p->prev)) *
                       (int64_t)ahead / (int64_t)dt;
    const int64_t vy = ((int64_t)box_cy(&p->box) - box_cy(&p->prev)) *
                       (int64_t)ahead / (int64_t)dt;
    b.x = (int)(box_cx(&p->box) + vx - b.w / 2);
    b.y = (int)(box_cy(&p->box) + vy - b.h / 2);
    return clamp_box(b);
}

/* ---- configuration ---------------------------------------------------- */

void face_track_init(int view_w, int view_h)
{
    s_view_w = view_w > 0 ? view_w : 800;
    s_view_h = view_h > 0 ? view_h : 448;
    s_inited = true;
    face_track_reset();
}

void face_track_reset(void)
{
    s_locked = false;
    s_have = false;
    memset(&s_cur, 0, sizeof(s_cur));
    memset(&s_prev, 0, sizeof(s_prev));
    s_cur_t = s_prev_t = 0;
    s_score = 0;
    s_faces = 0;
    s_misses = 0;
    s_last_seen = 0;
    s_last_det_ms = 0;
    s_last_req_ms = 0;
    publish();
}

/* ---- writer side ------------------------------------------------------ */

bool face_track_request(uint32_t now_ms, const motion_status_t *motion,
                        face_request_t *out)
{
    if (!s_inited || out == NULL) {
        return false;
    }

    pub_t p;
    read_pub(&p);
    /* Rate limit on the later of "last result" and "last request": a
     * request whose result is still in flight must not be repeated. */
    const uint32_t since_det = now_ms - s_last_det_ms;
    const uint32_t since_req = now_ms - s_last_req_ms;
    const uint32_t since = since_det < since_req ? since_det : since_req;

    if (p.locked) {
        if (since < FACE_REDETECT_MS) {
            return false;
        }
        out->roi = roi_from_box(p.box, ROI_PAD_LOCK);
        out->lock = true;
        s_last_req_ms = now_ms;
        return true;
    }

    if (motion == NULL || !motion->enabled || !motion->active ||
        motion->bbox_w <= 0 || motion->bbox_h <= 0) {
        return false;
    }
    if (since < FACE_SEARCH_MS) {
        return false;
    }

    face_box_t mb = { motion->bbox_x, motion->bbox_y, motion->bbox_w,
                      motion->bbox_h };
    out->roi = roi_from_box(mb, ROI_PAD_MOTION);
    out->lock = false;
    s_last_req_ms = now_ms;
    return true;
}

void face_track_result(const face_det_t *dets, int n,
                       const face_request_t *req, uint32_t now_ms)
{
    if (!s_inited || req == NULL) {
        return;
    }

    s_last_det_ms = now_ms;
    s_faces = n;

    int best = -1;
    face_box_t mapped;
    if (n > 0 && dets != NULL) {
        if (s_locked) {
            /* Keep the identity: only the box overlapping the prediction
             * may continue the lock. */
            pub_t p;
            read_pub(&p);
            const face_box_t pred = predict_box(&p, now_ms);
            int best_iou = 0;
            for (int i = 0; i < n; i++) {
                const face_det_t *d = &dets[i];
                face_box_t b = {
                    req->roi.x + d->x * req->roi.w / FACE_INPUT_W,
                    req->roi.y + d->y * req->roi.h / FACE_INPUT_H,
                    d->w * req->roi.w / FACE_INPUT_W,
                    d->h * req->roi.h / FACE_INPUT_H,
                };
                b = clamp_box(b);
                const int iou = box_iou_permille(&b, &pred);
                if (iou > best_iou) {
                    best_iou = iou;
                    best = i;
                }
            }
            if (best_iou < (int)(FACE_LOCK_IOU * 1000.0f)) {
                best = -1;
            }
        } else {
            /* First lock: the largest face wins. */
            int best_area = 0;
            for (int i = 0; i < n; i++) {
                const int area = dets[i].w * dets[i].h;
                if (area > best_area) {
                    best_area = area;
                    best = i;
                }
            }
        }
    }

    if (best >= 0) {
        const face_det_t *d = &dets[best];
        mapped.x = req->roi.x + d->x * req->roi.w / FACE_INPUT_W;
        mapped.y = req->roi.y + d->y * req->roi.h / FACE_INPUT_H;
        mapped.w = d->w * req->roi.w / FACE_INPUT_W;
        mapped.h = d->h * req->roi.h / FACE_INPUT_H;
        mapped = clamp_box(mapped);

        if (s_have) {
            s_prev = s_cur;
            s_prev_t = s_cur_t;
        } else {
            s_prev = mapped;
            s_prev_t = now_ms;
        }
        s_cur = mapped;
        s_cur_t = now_ms;
        s_have = true;
        s_locked = true;
        s_misses = 0;
        s_last_seen = now_ms;
        s_score = d->score;
    } else if (s_locked) {
        s_misses++;
    }

    publish();
}

void face_track_tick(uint32_t now_ms)
{
    if (!s_inited) {
        return;
    }
    if (s_locked) {
        const uint32_t age = now_ms - s_last_seen;
        if (s_misses >= FACE_MAX_MISSES || age > FACE_LOST_MS) {
            s_locked = false;
            s_have = false;
            s_misses = 0;
            s_faces = 0;
            publish();
        }
    }
}

/* ---- readers ---------------------------------------------------------- */

void face_track_state(uint32_t now_ms, face_state_t *out)
{
    if (out == NULL) {
        return;
    }
    pub_t p;
    read_pub(&p);

    out->face = p.face;
    out->locked = p.locked;
    out->box = predict_box(&p, now_ms);
    out->nx = out->box.x * 1000 / s_view_w;
    out->ny = out->box.y * 1000 / s_view_h;
    out->nw = out->box.w * 1000 / s_view_w;
    out->nh = out->box.h * 1000 / s_view_h;
    out->score = p.score;
    out->faces = p.faces;
    out->misses = p.misses;
    out->seq = p.seq;
}

bool face_track_locked(void)
{
    pub_t p;
    read_pub(&p);
    return p.locked;
}

bool face_track_has_face(void)
{
    pub_t p;
    read_pub(&p);
    return p.face && (p.last_seen != 0);
}

uint32_t face_track_age_ms(uint32_t now_ms)
{
    pub_t p;
    read_pub(&p);
    if (p.last_seen == 0) {
        return UINT32_MAX;
    }
    return now_ms - p.last_seen;
}
