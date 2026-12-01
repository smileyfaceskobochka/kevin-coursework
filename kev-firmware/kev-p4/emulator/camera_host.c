/* Host webcam capture for the emulator (see camera_host.h). */

#include "camera_host.h"

#ifdef __linux__

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <unistd.h>

#include "motion.h"

#define NBUF  4
#define OUT_W 480
#define OUT_H 270
#define REQ_W 640
#define REQ_H 480

struct vbuf {
    uint8_t *start;
    size_t len;
};

static int s_fd = -1;
static struct vbuf s_buf[NBUF];
static unsigned s_nbuf;
static int s_src_w, s_src_h;
static uint8_t *s_out;

/* Base 16:9 luma grid for motion detection (no zoom/mirror/flip). */
static uint8_t s_mgrid[MOTION_GRID_W * MOTION_GRID_H];

/* Camera-screen controls (see camera_host.h). */
static bool s_mirror;
static bool s_flip;
static bool s_auto_exp = true;
static int s_exposure = 80;
static int s_brightness;
static int s_contrast = 100;
static int s_saturation = 100;
static int s_zoom = 100;
static bool s_testpat;

void camera_host_set_auto_exposure(bool on)
{
    s_auto_exp = on;
}

void camera_host_set_mirror(bool on)
{
    s_mirror = on;
}

void camera_host_set_flip(bool on)
{
    s_flip = on;
}

void camera_host_set_exposure(int target)
{
    if (target < 2) {
        target = 2;
    } else if (target > 235) {
        target = 235;
    }
    s_exposure = target;
}

void camera_host_set_brightness(int value)
{
    if (value < -128) {
        value = -128;
    } else if (value > 127) {
        value = 127;
    }
    s_brightness = value;
}

void camera_host_set_contrast(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 200) {
        percent = 200;
    }
    s_contrast = percent;
}

void camera_host_set_saturation(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 200) {
        percent = 200;
    }
    s_saturation = percent;
}

void camera_host_set_zoom(int percent)
{
    if (percent < 100) {
        percent = 100;
    } else if (percent > 400) {
        percent = 400;
    }
    s_zoom = percent;
}

void camera_host_set_test_pattern(bool on)
{
    s_testpat = on;
}

/* Same manual exposure curve as the LP camera module: exposure time up to
 * level 80, gain above it. Returns a Q8 multiplier around the sensor's
 * default (level 80 = 256 = 1x). Auto exposure uses the webcam's own AEC. */
static int exposure_gain_q8(void)
{
    if (s_auto_exp) {
        return 256;
    }

    int level = s_exposure;
    int lines;
    int gain;
    if (level <= 80) {
        lines = 31 + (level - 2) * (980 - 31) / (80 - 2);
        gain = 32;
    } else {
        lines = 980;
        gain = 32 + (level - 80) * (248 - 32) / (235 - 80);
    }

    int q = lines * gain * 256 / (980 * 32);
    return q < 1 ? 1 : q;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static void unmap_all(int fd, unsigned n)
{
    for (unsigned i = 0; i < n && i < NBUF; i++) {
        if (s_buf[i].start) {
            munmap(s_buf[i].start, s_buf[i].len);
            s_buf[i].start = NULL;
        }
    }
    close(fd);
}

/* YUYV 4:2:2 -> tightly packed RGB888 (LVGL byte order: B,G,R).
 * Crops to 16:9, applies zoom/mirror/flip, then the image adjustments
 * and nearest-scales into the preview well. */
static void yuyv_to_rgb(const uint8_t *src, int sw, int sh, uint8_t *dst)
{
    int cw, ch, x0, y0;

    if ((long)sw * 9 > (long)sh * 16) {
        ch = sh;
        cw = sh * 16 / 9;
        x0 = (sw - cw) / 2;
        y0 = 0;
    } else {
        cw = sw;
        ch = sw * 9 / 16;
        x0 = 0;
        y0 = (sh - ch) / 2;
    }

    /* zoom: shrink the source crop around its centre */
    const int zw = cw * 100 / s_zoom;
    const int zh = ch * 100 / s_zoom;
    const int zx = x0 + (cw - zw) / 2;
    const int zy = y0 + (ch - zh) / 2;

    const int gain_q8 = exposure_gain_q8();      /* exposure / gain   */
    const int contrast_q8 = s_contrast * 256 / 100;
    const int sat_q8 = s_saturation * 256 / 100;

    for (int dy = 0; dy < OUT_H; dy++) {
        const int ddy = s_flip ? (OUT_H - 1 - dy) : dy;
        const int sy = zy + ddy * zh / OUT_H;
        const uint8_t *row = src + (size_t)sy * (size_t)sw * 2;
        uint8_t *out = dst + (size_t)dy * OUT_W * 3;

        for (int dx = 0; dx < OUT_W; dx++) {
            const int ddx = s_mirror ? (OUT_W - 1 - dx) : dx;
            const int sx = zx + ddx * zw / OUT_W;
            const uint8_t *p = row + (size_t)(sx & ~1) * 2;
            const int y = (sx & 1) ? p[2] : p[0];
            const int u = p[1] - 128;
            const int v = p[3] - 128;
            const int c = y - 16;

            int r = (298 * c + 409 * v + 128) >> 8;
            int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
            int b = (298 * c + 516 * u + 128) >> 8;

            /* sensor exposure/gain first */
            r = (r * gain_q8) >> 8;
            g = (g * gain_q8) >> 8;
            b = (b * gain_q8) >> 8;

            /* then the ISP-style brightness / contrast / saturation */
            r += s_brightness;
            g += s_brightness;
            b += s_brightness;

            r = (((r - 128) * contrast_q8) >> 8) + 128;
            g = (((g - 128) * contrast_q8) >> 8) + 128;
            b = (((b - 128) * contrast_q8) >> 8) + 128;

            const int luma = (77 * r + 150 * g + 29 * b) >> 8;
            r = luma + (((r - luma) * sat_q8) >> 8);
            g = luma + (((g - luma) * sat_q8) >> 8);
            b = luma + (((b - luma) * sat_q8) >> 8);

            *out++ = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
            *out++ = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            *out++ = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
        }
    }
}

/* Colour-bar test pattern, same idea as the OV5647 0x503d pattern. */
static void fill_testpat(uint8_t *dst)
{
    static const uint8_t bars[8][3] = {
        { 191, 191, 191 }, { 0, 191, 191 }, { 191, 191, 0 }, { 0, 191, 0 },
        { 191, 0, 191 },   { 0, 0, 191 },   { 191, 0, 0 },   { 0, 0, 0 },
    };

    for (int y = 0; y < OUT_H; y++) {
        uint8_t *out = dst + (size_t)y * OUT_W * 3;
        for (int x = 0; x < OUT_W; x++) {
            const uint8_t *c = bars[x * 8 / OUT_W];
            *out++ = c[0];
            *out++ = c[1];
            *out++ = c[2];
        }
    }
}

/* Base 16:9 luma grid straight from YUYV, before zoom/mirror/flip. */
static void grid_from_yuyv(const uint8_t *src, int sw, int sh)
{
    int cw, ch, x0, y0;

    if ((long)sw * 9 > (long)sh * 16) {
        ch = sh;
        cw = sh * 16 / 9;
        x0 = (sw - cw) / 2;
        y0 = 0;
    } else {
        cw = sw;
        ch = sw * 9 / 16;
        x0 = 0;
        y0 = (sh - ch) / 2;
    }

    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        const int sy0 = y0 + gy * ch / MOTION_GRID_H;
        const int sy1 = y0 + (gy + 1) * ch / MOTION_GRID_H;
        const int ystep = (sy1 - sy0) / 8 + 1;

        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            const int sx0 = x0 + gx * cw / MOTION_GRID_W;
            const int sx1 = x0 + (gx + 1) * cw / MOTION_GRID_W;
            const int xstep = (sx1 - sx0) / 8 + 1;

            uint32_t sum = 0;
            uint32_t n = 0;
            for (int y = sy0; y < sy1; y += ystep) {
                const uint8_t *row = src + (size_t)y * (size_t)sw * 2;
                for (int x = sx0; x < sx1; x += xstep) {
                    const uint8_t *p = row + (size_t)(x & ~1) * 2;
                    sum += (x & 1) ? p[2] : p[0];
                    n++;
                }
            }
            s_mgrid[gy * MOTION_GRID_W + gx] =
                n ? (uint8_t)(sum / n) : 0;
        }
    }
}

/* Luma grid for the generated colour bars (they fill the base crop). */
static void grid_from_bars(void)
{
    static const uint8_t bars[8][3] = {
        { 191, 191, 191 }, { 0, 191, 191 }, { 191, 191, 0 }, { 0, 191, 0 },
        { 191, 0, 191 },   { 0, 0, 191 },   { 191, 0, 0 },   { 0, 0, 0 },
    };

    for (int gy = 0; gy < MOTION_GRID_H; gy++) {
        for (int gx = 0; gx < MOTION_GRID_W; gx++) {
            const uint8_t *c = bars[gx * 8 / MOTION_GRID_W];
            s_mgrid[gy * MOTION_GRID_W + gx] =
                (uint8_t)((77 * c[2] + 150 * c[1] + 29 * c[0]) >> 8);
        }
    }
}

static bool open_one(const char *path)
{
    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0 ||
        !(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) ||
        !(cap.capabilities & V4L2_CAP_STREAMING)) {
        close(fd);
        return false;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = REQ_W;
    fmt.fmt.pix.height = REQ_H;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
        close(fd);
        return false;
    }
    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
        close(fd);
        return false;
    }

    s_src_w = (int)fmt.fmt.pix.width;
    s_src_h = (int)fmt.fmt.pix.height;
    if (s_src_w <= 0 || s_src_h <= 0) {
        close(fd);
        return false;
    }

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = NBUF;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        close(fd);
        return false;
    }
    s_nbuf = req.count > NBUF ? NBUF : req.count;

    for (unsigned i = 0; i < s_nbuf; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (xioctl(fd, VIDIOC_QUERYBUF, &b) < 0) {
            unmap_all(fd, i);
            return false;
        }
        s_buf[i].len = b.length;
        s_buf[i].start = mmap(NULL, b.length, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fd, b.m.offset);
        if (s_buf[i].start == MAP_FAILED) {
            s_buf[i].start = NULL;
            unmap_all(fd, i);
            return false;
        }
        if (xioctl(fd, VIDIOC_QBUF, &b) < 0) {
            unmap_all(fd, i + 1);
            return false;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        unmap_all(fd, s_nbuf);
        return false;
    }

    s_fd = fd;
    return true;
}

bool camera_host_open(void)
{
    if (s_fd >= 0) {
        return true;
    }
    if (!s_out) {
        s_out = malloc((size_t)OUT_W * OUT_H * 3);
        if (!s_out) {
            return false;
        }
    }

    for (int i = 0; i < 10; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/video%d", i);
        if (open_one(path)) {
            fprintf(stderr, "camera: %s %dx%d YUYV -> %dx%d RGB\n",
                    path, s_src_w, s_src_h, OUT_W, OUT_H);
            return true;
        }
    }

    fprintf(stderr, "camera: no usable V4L2 capture device (offline preview)\n");
    return false;
}

bool camera_host_poll(bool convert, const uint8_t **rgb, int *w, int *h)
{
    if (s_fd < 0) {
        return false;
    }

    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s_fd, &fds);
    struct timeval tv = { 0, 0 };
    if (select(s_fd + 1, &fds, NULL, NULL, &tv) <= 0) {
        return false;
    }

    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    if (xioctl(s_fd, VIDIOC_DQBUF, &b) < 0) {
        return false;
    }
    if (b.index >= s_nbuf) {
        xioctl(s_fd, VIDIOC_QBUF, &b);
        return false;
    }

    bool ok = false;
    if (convert) {
        if (s_testpat) {
            fill_testpat(s_out);
            grid_from_bars();
        } else {
            yuyv_to_rgb(s_buf[b.index].start, s_src_w, s_src_h, s_out);
            grid_from_yuyv(s_buf[b.index].start, s_src_w, s_src_h);
        }
        *rgb = s_out;
        *w = OUT_W;
        *h = OUT_H;
        ok = true;
    }
    xioctl(s_fd, VIDIOC_QBUF, &b);
    return ok;
}

const uint8_t *camera_host_motion_grid(int *w, int *h)
{
    if (w != NULL) {
        *w = MOTION_GRID_W;
    }
    if (h != NULL) {
        *h = MOTION_GRID_H;
    }
    return s_mgrid;
}

void camera_host_close(void)
{
    if (s_fd < 0) {
        return;
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(s_fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < s_nbuf; i++) {
        if (s_buf[i].start) {
            munmap(s_buf[i].start, s_buf[i].len);
            s_buf[i].start = NULL;
        }
    }
    close(s_fd);
    s_fd = -1;
    s_nbuf = 0;
    free(s_out);
    s_out = NULL;
}

#else /* !__linux__ */

bool camera_host_open(void) { return false; }

bool camera_host_poll(bool convert, const uint8_t **rgb, int *w, int *h)
{
    (void)convert;
    (void)rgb;
    (void)w;
    (void)h;
    return false;
}

const uint8_t *camera_host_motion_grid(int *w, int *h)
{
    (void)w;
    (void)h;
    return 0;
}

void camera_host_close(void) {}

void camera_host_set_auto_exposure(bool on) { (void)on; }
void camera_host_set_mirror(bool on) { (void)on; }
void camera_host_set_flip(bool on) { (void)on; }
void camera_host_set_exposure(int target) { (void)target; }
void camera_host_set_brightness(int value) { (void)value; }
void camera_host_set_contrast(int percent) { (void)percent; }
void camera_host_set_saturation(int percent) { (void)percent; }
void camera_host_set_zoom(int percent) { (void)percent; }
void camera_host_set_test_pattern(bool on) { (void)on; }

#endif /* __linux__ */
