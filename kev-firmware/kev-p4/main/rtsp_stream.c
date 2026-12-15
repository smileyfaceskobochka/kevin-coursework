/* H.264-over-RTSP server (see rtsp_stream.h).
 *
 * Structure mirrors the well-tested Micro-RTSP layout (RTSP session handling +
 * RTP packetisation), adapted to FreeRTOS/lwIP and to a frame source supplied
 * by cam.c. The encoder is the ESP32-P4 hardware H.264 block (espressif/esp_h264),
 * fed the camera's RGB888 (BGR24 in memory) capture buffer in place; no colour
 * conversion is needed. The bitstream is sent as RTP/H.264 per RFC 6184 (single
 * NAL units + FU-A fragmentation for oversized slices).
 */
#include "rtsp_stream.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include "esp_h264_alloc.h"
#include "esp_h264_enc_single.h"
#include "esp_h264_enc_single_hw.h"
#include "esp_h264_enc_param.h"
#include "esp_h264_enc_param_hw.h"

#include "cam.h"

static const char *TAG = "rtsp";

/* The camera pipeline is fixed at 800x640 RGB888 (see cam.c CAM_W/CAM_H).
 * Both are exact multiples of 16, so the H.264 encoder needs no padding and
 * the raw capture buffer can be fed straight in. */
#define RTSP_W           800
#define RTSP_H           640
#define RTSP_IN_LEN      ((size_t)RTSP_W * RTSP_H * 3)

/* Encoded frames in flight. Three buffers absorb the encode/send jitter; when
 * all are busy the encoder drops the frame (the stream keeps its frame rate). */
#define RTSP_NBUF        3

/* RTP constants. RTP_MAX_PACKET leaves headroom below a 1500-byte Ethernet
 * MTU for the IP (20) + UDP (8) headers so lwIP never fragments a datagram. */
#define RTP_HDR_SIZE     12
#define RTP_MAX_PACKET   1400
#define RTP_PAYLOAD_TYPE 96        /* dynamic PT for H.264 */
#define H264_CLOCK       90000     /* RFC 6184 uses the 90 kHz clock */

/* ---- shared encoder state ------------------------------------------------ */

static esp_h264_enc_handle_t s_enc;
static esp_h264_enc_param_hw_handle_t s_param;
static uint8_t *s_obuf[RTSP_NBUF];      /* DMA-reachable PSRAM output buffers */
static size_t s_olen[RTSP_NBUF];       /* buffer capacity (set once, never changed) */
static uint32_t s_actual[RTSP_NBUF];   /* encoded length of the frame in flight */
static volatile bool s_oready[RTSP_NBUF];
static SemaphoreHandle_t s_olock;      /* guards s_oready[]/s_actual[] */
static SemaphoreHandle_t s_oframe;     /* one token per ready encoded frame */
static SemaphoreHandle_t s_wlock;      /* serialises sends on the session socket */

/* Cached SPS/PPS NAL units (NAL header included, start code stripped), used to
 * build the SDP sprop-parameter-sets once the first IDR has been encoded. */
static uint8_t s_sps[128];
static uint8_t s_pps[128];
static int s_sps_len;
static int s_pps_len;

/* ---- single active RTSP session ----------------------------------------- */

typedef struct {
    volatile bool active;
    volatile bool streaming;
    volatile bool teardown;
    bool tcp;                 /* RTP interleaved over the RTSP TCP socket */
    int fd;
    struct sockaddr_in peer;
    uint16_t client_rtp;
    uint32_t session_id;
    uint32_t ssrc;
    uint32_t seq;
    uint32_t timestamp;
    int64_t prev_us;
} rtsp_sess_t;

static rtsp_sess_t s_sess;
static int s_udp_fd = -1;
static int s_rtcp_fd = -1;
static uint16_t s_udp_port;

/* Scratch RTP packet and the TCP-interleaved wrapper (4-byte framing + RTP).
 * Only touched from the rtsp_tx task. */
#define RTP_BUF_MAX RTP_MAX_PACKET
static uint8_t s_rtp[RTP_BUF_MAX];
static uint8_t s_tcp[4 + RTP_BUF_MAX];

/* ---- camera -> H.264 ----------------------------------------------------- */

static void on_cam_frame(const uint8_t *rgb, int w, int h, uint32_t ts_ms)
{
    if (s_enc == NULL || !s_sess.active || !s_sess.streaming || w <= 0 ||
        h <= 0) {
        return;
    }
    if (w != RTSP_W || h != RTSP_H) {
        ESP_LOGE(TAG, "unexpected frame size %dx%d (expected %dx%d)", w, h,
                 RTSP_W, RTSP_H);
        return;
    }

    int idx = -1;
    xSemaphoreTake(s_olock, portMAX_DELAY);
    for (int i = 0; i < RTSP_NBUF; i++) {
        if (!s_oready[i]) {
            idx = i;
            break;
        }
    }
    xSemaphoreGive(s_olock);
    if (idx < 0) {
        return; /* consumer is behind; drop this frame */
    }

    /* Feed the camera's BGR888 PSRAM buffer straight to the hardware encoder.
     * The encoder DMA-reads external RAM directly and does its own cache
     * writeback of the input, so no copy or conversion is needed. */
    esp_h264_enc_in_frame_t in_frame = {
        .raw_data = { .buffer = (uint8_t *)rgb, .len = RTSP_IN_LEN },
        .pts = ts_ms,
    };
    esp_h264_enc_out_frame_t out_frame = {
        .raw_data = { .buffer = s_obuf[idx], .len = s_olen[idx] },
    };

    esp_h264_err_t err = esp_h264_enc_process(s_enc, &in_frame, &out_frame);
    if (err != ESP_H264_ERR_OK) {
        ESP_LOGW(TAG, "h264 encode failed: %d", (int)err);
        return;
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    s_actual[idx] = out_frame.length;
    s_oready[idx] = true;
    xSemaphoreGive(s_olock);
    xSemaphoreGive(s_oframe);
}

/* ---- RFC 6184 packetisation --------------------------------------------- */

static void rtp_send(const uint8_t *pkt, int len)
{
    if (s_sess.tcp) {
        if (s_sess.fd < 0) {
            return;
        }
        /* RTP-over-RTSP: 0x24, channel 0, 16-bit length, then the RTP packet. */
        s_tcp[0] = 0x24;
        s_tcp[1] = 0x00;
        s_tcp[2] = (uint8_t)((len >> 8) & 0xff);
        s_tcp[3] = (uint8_t)(len & 0xff);
        memcpy(s_tcp + 4, pkt, (size_t)len);
        if (s_wlock != NULL) {
            xSemaphoreTake(s_wlock, portMAX_DELAY);
        }
        if (s_sess.fd >= 0) {
            send(s_sess.fd, s_tcp, (size_t)(len + 4), 0);
        }
        if (s_wlock != NULL) {
            xSemaphoreGive(s_wlock);
        }
    } else {
        struct sockaddr_in dst = s_sess.peer;
        dst.sin_port = htons(s_sess.client_rtp);
        sendto(s_udp_fd, pkt, (size_t)len, 0, (struct sockaddr *)&dst,
               sizeof(dst));
    }
}

/* Write the 12-byte RTP header and advance the sequence number. */
static void rtp_hdr(uint8_t *pkt, bool marker)
{
    pkt[0] = 0x80;
    pkt[1] = (marker ? 0x80 : 0x00) | RTP_PAYLOAD_TYPE;
    pkt[2] = (uint8_t)(s_sess.seq >> 8);
    pkt[3] = (uint8_t)(s_sess.seq & 0xff);
    pkt[4] = (uint8_t)(s_sess.timestamp >> 24);
    pkt[5] = (uint8_t)(s_sess.timestamp >> 16);
    pkt[6] = (uint8_t)(s_sess.timestamp >> 8);
    pkt[7] = (uint8_t)(s_sess.timestamp & 0xff);
    pkt[8] = (uint8_t)(s_sess.ssrc >> 24);
    pkt[9] = (uint8_t)(s_sess.ssrc >> 16);
    pkt[10] = (uint8_t)(s_sess.ssrc >> 8);
    pkt[11] = (uint8_t)(s_sess.ssrc & 0xff);
    s_sess.seq++;
}

/* Send one NAL unit (points at the NAL header byte; start code stripped).
 * Small NALs go as a single NAL unit packet (RFC 6184 5.6); oversized ones
 * are split into FU-A fragments (RFC 6184 5.8). */
static void send_nal(const uint8_t *nalu, int len, bool marker)
{
    if (len <= 0) {
        return;
    }

    if (len <= RTP_MAX_PACKET - RTP_HDR_SIZE) {
        uint8_t *pkt = s_rtp;
        rtp_hdr(pkt, marker);
        memcpy(pkt + RTP_HDR_SIZE, nalu, (size_t)len);
        rtp_send(pkt, RTP_HDR_SIZE + len);
        return;
    }

    const uint8_t nal_type = nalu[0] & 0x1f;
    const uint8_t nri = nalu[0] & 0x60;
    const uint8_t *payload = nalu + 1;
    const int remain = len - 1;
    const int max_fu = RTP_MAX_PACKET - RTP_HDR_SIZE - 2;
    int off = 0;
    while (off < remain) {
        int chunk = remain - off;
        if (chunk > max_fu) {
            chunk = max_fu;
        }
        bool first = (off == 0);
        bool last = (off + chunk == remain);

        uint8_t *pkt = s_rtp;
        rtp_hdr(pkt, marker && last);
        pkt[RTP_HDR_SIZE + 0] = (uint8_t)(nri | 28); /* FU-A indicator */
        pkt[RTP_HDR_SIZE + 1] = (uint8_t)(
            (first ? 0x80 : 0x00) | (last ? 0x40 : 0x00) | nal_type);
        memcpy(pkt + RTP_HDR_SIZE + 2, payload + off, (size_t)chunk);
        rtp_send(pkt, RTP_HDR_SIZE + 2 + chunk);
        off += chunk;
    }
}

/* Find the next 4-byte Annex-B start code (00 00 00 01). The encoder emits
 * only 4-byte start codes and applies emulation prevention, so the pattern
 * never occurs inside a NAL payload. */
static const uint8_t *find_start_code(const uint8_t *p, const uint8_t *end)
{
    for (; p + 4 <= end; p++) {
        if (p[0] == 0x00 && p[1] == 0x00 && p[2] == 0x00 && p[3] == 0x01) {
            return p;
        }
    }
    return NULL;
}

static void stream_h264(const uint8_t *es, uint32_t len, int64_t now_us)
{
    if (!s_sess.active || !s_sess.streaming) {
        return;
    }
    if (s_sess.tcp) {
        if (s_sess.fd < 0) {
            return;
        }
    } else if (s_udp_fd < 0 || s_sess.client_rtp == 0) {
        return;
    }

    if (s_sess.prev_us == 0) {
        s_sess.prev_us = now_us;
    }
    uint32_t dt_ms = (uint32_t)((now_us - s_sess.prev_us) / 1000);
    if (dt_ms == 0) {
        dt_ms = 100;
    }
    s_sess.prev_us = now_us;

    const uint8_t *end = es + len;
    const uint8_t *sc = find_start_code(es, end);
    if (sc == NULL) {
        return;
    }

    while (sc != NULL) {
        const uint8_t *nalu = sc + 4;
        if (nalu >= end) {
            break;
        }
        const uint8_t *next = find_start_code(nalu, end);
        const uint8_t *nal_end = (next != NULL) ? next : end;
        int nal_len = (int)(nal_end - nalu);
        if (nal_len > 0) {
            const uint8_t type = nalu[0] & 0x1f;
            if (type == 7 && nal_len <= (int)sizeof(s_sps)) {
                memcpy(s_sps, nalu, (size_t)nal_len);
                s_sps_len = nal_len;
            } else if (type == 8 && nal_len <= (int)sizeof(s_pps)) {
                memcpy(s_pps, nalu, (size_t)nal_len);
                s_pps_len = nal_len;
            }
            send_nal(nalu, nal_len, next == NULL);
        }
        sc = next;
    }

    /* 90 kHz clock per RFC 6184. */
    s_sess.timestamp += (uint32_t)((uint64_t)H264_CLOCK * dt_ms / 1000);
}

static void rtsp_tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_oframe, portMAX_DELAY);

        int idx = -1;
        xSemaphoreTake(s_olock, portMAX_DELAY);
        for (int i = 0; i < RTSP_NBUF; i++) {
            if (s_oready[i]) {
                idx = i;
                break;
            }
        }
        xSemaphoreGive(s_olock);
        if (idx < 0) {
            continue;
        }

        stream_h264(s_obuf[idx], s_actual[idx], esp_timer_get_time());

        xSemaphoreTake(s_olock, portMAX_DELAY);
        s_oready[idx] = false;
        xSemaphoreGive(s_olock);
    }
}

/* ---- RTSP request handling ---------------------------------------------- */

static void sess_send(const char *buf, int len)
{
    if (len <= 0) {
        return;
    }
    if (s_wlock != NULL) {
        xSemaphoreTake(s_wlock, portMAX_DELAY);
    }
    if (s_sess.fd >= 0) {
        send(s_sess.fd, buf, (size_t)len, 0);
    }
    if (s_wlock != NULL) {
        xSemaphoreGive(s_wlock);
    }
}

static bool ensure_udp(void)
{
    if (s_udp_fd >= 0) {
        return true;
    }

    /* Bind a consecutive even/odd RTP/RTCP pair: many RTSP clients (including
     * ffmpeg) expect an even RTP port with RTCP on the next one. */
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);

    for (uint16_t p = 40000; p < 65534; p += 2) {
        int r = socket(AF_INET, SOCK_DGRAM, 0);
        if (r < 0) {
            return false;
        }
        a.sin_port = htons(p);
        if (bind(r, (struct sockaddr *)&a, sizeof(a)) != 0) {
            close(r);
            continue;
        }
        int c = socket(AF_INET, SOCK_DGRAM, 0);
        if (c < 0) {
            close(r);
            return false;
        }
        a.sin_port = htons((uint16_t)(p + 1));
        if (bind(c, (struct sockaddr *)&a, sizeof(a)) != 0) {
            close(c);
            close(r);
            continue;
        }
        s_udp_fd = r;
        s_rtcp_fd = c;
        s_udp_port = p;
        return true;
    }
    return false;
}

static uint16_t parse_client_port(const char *req)
{
    const char *p = strstr(req, "client_port=");
    if (p == NULL) {
        return 0;
    }
    return (uint16_t)atoi(p + 12);
}

static void do_options(unsigned cseq)
{
    char r[256];
    int l = snprintf(r, sizeof(r),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Public: OPTIONS, DESCRIBE, SETUP, PLAY, PAUSE, TEARDOWN, "
        "GET_PARAMETER\r\n\r\n",
        cseq);
    sess_send(r, l);
}

/* RFC 4648 base64 (padded), into a caller-supplied buffer. */
static int base64_encode(const uint8_t *in, int in_len, char *out, int out_cap)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < in_len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < in_len) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (i + 2 < in_len) {
            v |= in[i + 2];
        }
        if (o + 4 >= out_cap) {
            break;
        }
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < in_len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < in_len) ? tbl[v & 63] : '=';
    }
    out[o] = '\0';
    return o;
}

static void do_describe(unsigned cseq)
{
    char sps_b64[192];
    char pps_b64[192];
    char fmtp[512];

    if (s_sps_len >= 4 && s_pps_len > 0) {
        base64_encode(s_sps, s_sps_len, sps_b64, sizeof(sps_b64));
        base64_encode(s_pps, s_pps_len, pps_b64, sizeof(pps_b64));
        /* profile-level-id = the three bytes after the SPS NAL header. */
        int pl = snprintf(fmtp, sizeof(fmtp),
            "a=fmtp:%d packetization-mode=1; profile-level-id=%02x%02x%02x; "
            "sprop-parameter-sets=%s,%s\r\n",
            RTP_PAYLOAD_TYPE, (unsigned)s_sps[1], (unsigned)s_sps[2],
            (unsigned)s_sps[3], sps_b64, pps_b64);
        if (pl < 0 || pl >= (int)sizeof(fmtp)) {
            fmtp[0] = '\0';
        }
    } else {
        /* No SPS/PPS cached yet (first stream before any frame): omit
         * sprop-parameter-sets and rely on the mandatory in-band SPS/PPS. */
        snprintf(fmtp, sizeof(fmtp),
                 "a=fmtp:%d packetization-mode=1\r\n", RTP_PAYLOAD_TYPE);
    }

    char sdp[1024];
    int sl = snprintf(sdp, sizeof(sdp),
        "v=0\r\n"
        "o=- %u 1 IN IP4 0.0.0.0\r\n"
        "s=kev-p4 H264\r\n"
        "t=0 0\r\n"
        "m=video 0 RTP/AVP %d\r\n"
        "a=rtpmap:%d H264/%d\r\n"
        "%s"
        "a=framerate:%d\r\n"
        "a=control:track1\r\n",
        (unsigned)esp_random(), RTP_PAYLOAD_TYPE, RTP_PAYLOAD_TYPE, H264_CLOCK,
        fmtp, CONFIG_P4_RTSP_FPS);

    char resp[1280];
    int rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Content-Type: application/sdp\r\n"
        "Content-Length: %d\r\n\r\n%s",
        cseq, sl, sdp);
    sess_send(resp, rl);
}

static void do_setup(unsigned cseq, const char *req)
{
    /* Prefer TCP interleaved when the client asks for it (cv2/ffmpeg often
     * default to it); otherwise use plain UDP. */
    bool tcp = (strstr(req, "RTP/AVP/TCP") != NULL) ||
               (strstr(req, "interleaved=") != NULL);
    s_sess.tcp = tcp;

    char resp[512];
    int rl;
    if (tcp) {
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %u\r\n"
            "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n"
            "Session: %u\r\n\r\n",
            cseq, (unsigned)s_sess.session_id);
        sess_send(resp, rl);
        ESP_LOGI(TAG, "SETUP: TCP interleaved");
        return;
    }

    uint16_t cport = parse_client_port(req);
    if (cport != 0) {
        s_sess.client_rtp = cport;
    }
    ensure_udp();

    rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Transport: RTP/AVP;unicast;client_port=%u-%u;server_port=%u-%u\r\n"
        "Session: %u\r\n\r\n",
        cseq, (unsigned)s_sess.client_rtp,
        (unsigned)(s_sess.client_rtp + 1), (unsigned)s_udp_port,
        (unsigned)(s_udp_port + 1), (unsigned)s_sess.session_id);
    sess_send(resp, rl);

    ESP_LOGI(TAG, "SETUP: client rtp port %u, server rtp port %u",
             (unsigned)s_sess.client_rtp, (unsigned)s_udp_port);
}

static void do_play(unsigned cseq)
{
    s_sess.streaming = true;
    s_sess.prev_us = 0;

    /* Start the stream on an IDR so a (re)connected client can decode from
     * the first frame even though the encoder keeps running between sessions. */
    if (s_param != NULL) {
        esp_h264_enc_force_idr(&s_param->base);
    }

    char resp[384];
    int rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Session: %u\r\n"
        "Range: npt=0.000-\r\n"
        "RTP-Info: seq=%u;rtptime=%u\r\n\r\n",
        cseq, (unsigned)s_sess.session_id, (unsigned)s_sess.seq,
        (unsigned)s_sess.timestamp);
    sess_send(resp, rl);

    ESP_LOGI(TAG, "PLAY: streaming H.264 %dx%d @ %d fps", RTSP_W, RTSP_H,
             CONFIG_P4_RTSP_FPS);
}

static void do_simple_ok(unsigned cseq, bool with_session)
{
    char resp[256];
    int rl;
    if (with_session) {
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %u\r\n"
            "Session: %u\r\n\r\n",
            cseq, (unsigned)s_sess.session_id);
    } else {
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\nCSeq: %u\r\n\r\n", cseq);
    }
    sess_send(resp, rl);
}

static void handle_request(char *req)
{
    while (*req == '\r' || *req == '\n') {
        req++;
    }

    unsigned cseq = 0;
    char *cs = strstr(req, "CSeq:");
    if (cs != NULL) {
        cseq = (unsigned)atoi(cs + 5);
    }

    if (strncmp(req, "OPTIONS", 7) == 0) {
        do_options(cseq);
    } else if (strncmp(req, "DESCRIBE", 8) == 0) {
        do_describe(cseq);
    } else if (strncmp(req, "SETUP", 5) == 0) {
        do_setup(cseq, req);
    } else if (strncmp(req, "PLAY", 4) == 0) {
        do_play(cseq);
    } else if (strncmp(req, "PAUSE", 5) == 0) {
        s_sess.streaming = false;
        do_simple_ok(cseq, true);
    } else if (strncmp(req, "TEARDOWN", 8) == 0) {
        s_sess.streaming = false;
        s_sess.teardown = true;
        do_simple_ok(cseq, true);
    } else if (strncmp(req, "GET_PARAMETER", 13) == 0) {
        do_simple_ok(cseq, true);
    } else {
        char r[128];
        int l = snprintf(r, sizeof(r),
            "RTSP/1.0 400 Bad Request\r\nCSeq: %u\r\n\r\n", cseq);
        sess_send(r, l);
    }
}

static void session_run(int fd, const struct sockaddr_in *peer)
{
    /* TCP_NODELAY disables Nagle's algorithm - critical for low-latency
     * video streaming where we send many small packets. */
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    /* Increase socket buffers for smoother streaming */
    int bufsize = 65536;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));

    memset(&s_sess, 0, sizeof(s_sess));
    s_sess.fd = fd;
    s_sess.peer = *peer;
    s_sess.session_id = esp_random();
    s_sess.ssrc = esp_random();
    s_sess.active = true;

    char *buf = malloc(2048);
    if (buf == NULL) {
        s_sess.active = false;
        return;
    }

    size_t used = 0;
    for (;;) {
        int n = recv(fd, buf + used, 2047 - used, 0);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        buf[used] = '\0';

        /* Consume as many complete messages as possible: RTSP requests
         * (\r\n\r\n terminated) and interleaved RTCP ($-framed) from the
         * client. Anything incomplete stays for the next recv. */
        size_t off = 0;
        while (off < used) {
            if (buf[off] == '$') {
                if (used - off < 4) {
                    break;
                }
                size_t plen = ((size_t)(uint8_t)buf[off + 2] << 8) |
                              (uint8_t)buf[off + 3];
                if (used - off < 4 + plen) {
                    break;
                }
                off += 4 + plen;   /* ignore interleaved RTCP keepalives */
                continue;
            }

            char *end = strstr(buf + off, "\r\n\r\n");
            if (end == NULL) {
                break;             /* incomplete request */
            }
            size_t reqlen = (size_t)(end - (buf + off)) + 4;
            char save = buf[off + reqlen];
            buf[off + reqlen] = '\0';
            handle_request(buf + off);
            buf[off + reqlen] = save;
            off += reqlen;

            if (s_sess.teardown) {
                break;
            }
        }
        if (s_sess.teardown) {
            break;
        }
        if (off > 0) {
            memmove(buf, buf + off, used - off);
            used -= off;
        }
        if (used >= 2046) {
            /* No request boundary in ~2 KB: not RTSP, drop the session. */
            break;
        }
    }

    s_sess.streaming = false;
    s_sess.active = false;
    free(buf);
}

static void rtsp_server_task(void *arg)
{
    (void)arg;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(CONFIG_P4_RTSP_PORT);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        ESP_LOGE(TAG, "socket() failed");
        vTaskDelete(NULL);
        return;
    }
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind port %d failed", CONFIG_P4_RTSP_PORT);
        close(lfd);
        vTaskDelete(NULL);
        return;
    }
    listen(lfd, 2);

    ESP_LOGI(TAG, "RTSP H.264 ready: rtsp://<p4-ip>:%d%s",
             CONFIG_P4_RTSP_PORT, CONFIG_P4_RTSP_PATH);

    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int fd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        ESP_LOGI(TAG, "client %s:%u", inet_ntoa(peer.sin_addr),
                 (unsigned)ntohs(peer.sin_port));
        session_run(fd, &peer);
        close(fd);
        ESP_LOGI(TAG, "client gone");
    }
}

void rtsp_stream_start(void)
{
    ESP_LOGI(TAG, "heap: internal free %u (largest %u), DMA free %u (largest %u), PSRAM free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    /* Output buffers: the encoder can (in the worst case) emit as many bytes
     * as the raw input, so size them to the full RGB frame. PSRAM is DMA
     * reachable by the H.264 block. */
    for (int i = 0; i < RTSP_NBUF; i++) {
        uint32_t got = 0;
        s_obuf[i] = esp_h264_aligned_calloc(16, 1, RTSP_IN_LEN, &got,
                                            ESP_H264_MEM_SPIRAM);
        if (s_obuf[i] == NULL) {
            ESP_LOGE(TAG, "no PSRAM for H.264 output buffer %d", i);
            return;
        }
        s_olen[i] = got;
    }

    esp_h264_enc_cfg_hw_t cfg = {
        .pic_type = ESP_H264_RAW_FMT_BGR888,
        .gop = (uint8_t)CONFIG_P4_RTSP_FPS,   /* one IDR per second */
        .fps = (uint8_t)CONFIG_P4_RTSP_FPS,
        .res = { .width = RTSP_W, .height = RTSP_H },
        .rc = {
            .bitrate = (uint32_t)CONFIG_P4_RTSP_BITRATE_KBPS * 1000,
            .qp_min = 22,
            .qp_max = 40,
        },
    };

    if (esp_h264_enc_hw_new(&cfg, &s_enc) != ESP_H264_ERR_OK || s_enc == NULL) {
        ESP_LOGE(TAG, "H.264 encoder create failed; RTSP disabled");
        return;
    }
    if (esp_h264_enc_hw_get_param_hd(s_enc, &s_param) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "H.264 encoder param handle failed; RTSP disabled");
        return;
    }
    if (esp_h264_enc_open(s_enc) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "H.264 encoder open failed; RTSP disabled");
        return;
    }

    s_olock = xSemaphoreCreateMutex();
    s_oframe = xSemaphoreCreateCounting(RTSP_NBUF, 0);
    s_wlock = xSemaphoreCreateMutex();
    if (s_olock == NULL || s_oframe == NULL || s_wlock == NULL) {
        ESP_LOGE(TAG, "no memory for RTSP sync objects");
        return;
    }

    /* Take full-resolution frames from the camera task (additive hook). */
    cam_set_stream_cb(on_cam_frame);

    if (xTaskCreatePinnedToCore(rtsp_tx_task, "rtsp_tx", 6144, NULL, 3, NULL, 1) !=
            pdPASS ||
        xTaskCreatePinnedToCore(rtsp_server_task, "rtsp_srv", 6144, NULL, 3, NULL,
                                1) != pdPASS) {
        ESP_LOGE(TAG, "failed to create RTSP tasks");
        return;
    }
}
