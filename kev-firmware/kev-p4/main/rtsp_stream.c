/* H.264 + L16-over-RTSP server (see rtsp_stream.h).
 *
 * Structure mirrors the well-tested Micro-RTSP layout (RTSP session handling +
 * RTP packetisation), adapted to FreeRTOS/lwIP and to a frame source supplied
 * by cam.c. The encoder is the ESP32-P4 hardware H.264 block (espressif/esp_h264),
 * fed the camera's RGB888 (BGR24 in memory) capture buffer in place; no colour
 * conversion is needed. The bitstream is sent as RTP/H.264 per RFC 6184 (single
 * NAL units + FU-A fragmentation for oversized slices).
 *
 * The encoder and its three PSRAM output buffers are created lazily on the
 * first PLAY and released on PAUSE/TEARDOWN/disconnect/timeout/send failure.
 * The microphone is exposed as a second track (L16/16000/1, mono 16-bit
 * big-endian, 320 samples per 20 ms RTP packet).
 */
#include "rtsp_stream.h"

#include <errno.h>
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
#include "mic.h"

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

#define RTSP_AUDIO_PT        97
#define RTSP_AUDIO_CLOCK     16000
#define RTSP_AUDIO_SAMPLES   320   /* 20 ms mono 16-bit at 16 kHz */
#define RTSP_AUDIO_BYTES     (RTSP_AUDIO_SAMPLES * 2)
#define RTSP_AUDIO_MAX_PKTS  4     /* max packets drained per tx wakeup */
#define RTSP_TCP_CH_VIDEO    0     /* interleaved channels 0-1 */
#define RTSP_TCP_CH_AUDIO    2     /* interleaved channels 2-3 */

/* Session/keepalive and socket bounds. */
#define RTSP_SESSION_TIMEOUT_S    30
#define RTSP_SESSION_TIMEOUT_US   ((int64_t)RTSP_SESSION_TIMEOUT_S * 1000000)
#define RTSP_POLL_MS              250
#define RTSP_SEND_TIMEOUT_MS      1500
#define RTSP_TX_WAIT_MS           3000

/* ---- shared encoder state ------------------------------------------------ */

/* Guards s_enc_live/s_enc/s_param/s_obuf/s_olen/s_actual/s_oready and the
 * in-flight user count s_buf_users. Never held across a blocking send, but
 * held across the camera encode so destroy waits for it. */
static SemaphoreHandle_t s_olock;
static volatile bool s_enc_live;
static int s_buf_users;                /* cam encode + tx send users */
static esp_h264_enc_handle_t s_enc;
static esp_h264_enc_param_hw_handle_t s_param;
static uint8_t *s_obuf[RTSP_NBUF];      /* DMA-reachable PSRAM output buffers */
static size_t s_olen[RTSP_NBUF];       /* buffer capacity */
static uint32_t s_actual[RTSP_NBUF];   /* encoded length of the frame in flight */
static bool s_oready[RTSP_NBUF];
static SemaphoreHandle_t s_oframe;     /* one token per ready encoded frame */
static SemaphoreHandle_t s_wlock;      /* serialises sends on the session socket */

/* Cached SPS/PPS NAL units (NAL header included, start code stripped), used to
 * build the SDP sprop-parameter-sets. Kept across encoder destroy so a fresh
 * DESCRIBE can still advertise them. */
static uint8_t s_sps[128];
static uint8_t s_pps[128];
static int s_sps_len;
static int s_pps_len;

/* ---- single active RTSP session ----------------------------------------- */

typedef struct {
    volatile bool active;
    volatile bool streaming;
    volatile bool teardown;
    volatile bool dead;        /* send failure/timeout: drop the session */
    bool video_setup;
    bool audio_setup;
    bool video_tcp;            /* per-track transport: true = TCP interleaved */
    bool audio_tcp;
    int fd;
    struct sockaddr_in peer;
    uint16_t client_rtp;       /* video client RTP port (UDP) */
    uint16_t audio_client_rtp; /* audio client RTP port (UDP) */
    uint32_t session_id;
    uint32_t ssrc;             /* video SSRC */
    uint32_t seq;              /* video RTP seq */
    uint32_t timestamp;        /* video RTP timestamp (90 kHz) */
    int64_t prev_us;           /* video frame timing */
    uint32_t audio_ssrc;
    uint32_t audio_seq;
    uint32_t audio_timestamp;  /* audio RTP timestamp (16 kHz) */
    bool audio_marker;         /* set marker bit on next audio packet */
    volatile int64_t last_activity_us;
} rtsp_sess_t;

static rtsp_sess_t s_sess;

/* UDP socket pairs: video track and (separately allocated) audio track. */
static int s_udp_fd = -1;
static int s_rtcp_fd = -1;
static uint16_t s_udp_port;
static int s_audio_udp_fd = -1;
static int s_audio_rtcp_fd = -1;
static uint16_t s_audio_udp_port;

static bool s_audio_warned;

/* Scratch buffers. Only touched from the rtsp_tx task. */
#define RTP_BUF_MAX RTP_MAX_PACKET
static uint8_t s_rtp[RTP_BUF_MAX];
static uint8_t s_tcp[4 + RTP_BUF_MAX];
static uint8_t s_audio_pkt[RTP_HDR_SIZE + RTSP_AUDIO_BYTES];
static int16_t s_audio_pcm[RTSP_AUDIO_SAMPLES];

/* ---- session state helpers --------------------------------------------- */

static void session_set_streaming(bool on)
{
    if (s_olock != NULL) {
        xSemaphoreTake(s_olock, portMAX_DELAY);
    }
    s_sess.streaming = on;
    if (s_olock != NULL) {
        xSemaphoreGive(s_olock);
    }
}

/* Mark the session dead and wake the session loop out of recv()/poll(). */
static void session_fail(const char *why)
{
    if (!s_sess.dead) {
        ESP_LOGW(TAG, "%s: closing session", why);
    }
    s_sess.dead = true;
    session_set_streaming(false);
    if (s_sess.fd >= 0) {
        shutdown(s_sess.fd, SHUT_RDWR);
    }
}

/* Wait until neither the camera encode nor the tx task is using a buffer. */
static bool tx_wait_idle(int timeout_ms)
{
    const int64_t deadline =
        esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(s_olock, portMAX_DELAY);
        const int users = s_buf_users;
        xSemaphoreGive(s_olock);
        if (users <= 0) {
            return true;
        }
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

/* ---- camera -> H.264 ----------------------------------------------------- */

/* Lazy encoder lifecycle: allocate the three output buffers and create/open
 * the hardware encoder. Only called from the session task on PLAY. */
static esp_err_t encoder_create(void)
{
    if (s_olock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    if (s_enc_live) {
        xSemaphoreGive(s_olock);
        return ESP_OK;
    }
    if (s_enc != NULL) {
        /* A previous destroy could not free (tx busy); reuse it. */
        s_enc_live = true;
        xSemaphoreGive(s_olock);
        return ESP_OK;
    }
    xSemaphoreGive(s_olock);

    uint8_t *bufs[RTSP_NBUF] = { 0 };
    size_t lens[RTSP_NBUF] = { 0 };
    esp_h264_enc_handle_t enc = NULL;
    esp_h264_enc_param_hw_handle_t param = NULL;
    bool opened = false;
    esp_err_t ret = ESP_ERR_NO_MEM;

    /* Output buffers: the encoder can (in the worst case) emit as many bytes
     * as the raw input, so size them to the full RGB frame. PSRAM is DMA
     * reachable by the H.264 block. */
    for (int i = 0; i < RTSP_NBUF; i++) {
        uint32_t got = 0;
        bufs[i] = esp_h264_aligned_calloc(16, 1, RTSP_IN_LEN, &got,
                                          ESP_H264_MEM_SPIRAM);
        if (bufs[i] == NULL) {
            ESP_LOGE(TAG, "no PSRAM for H.264 output buffer %d", i);
            goto fail;
        }
        lens[i] = got;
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

    if (esp_h264_enc_hw_new(&cfg, &enc) != ESP_H264_ERR_OK || enc == NULL) {
        ESP_LOGE(TAG, "H.264 encoder create failed");
        ret = ESP_FAIL;
        enc = NULL;
        goto fail;
    }
    if (esp_h264_enc_hw_get_param_hd(enc, &param) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "H.264 encoder param handle failed");
        ret = ESP_FAIL;
        goto fail;
    }
    if (esp_h264_enc_open(enc) != ESP_H264_ERR_OK) {
        ESP_LOGE(TAG, "H.264 encoder open failed");
        ret = ESP_FAIL;
        goto fail;
    }
    opened = true;

    xSemaphoreTake(s_olock, portMAX_DELAY);
    for (int i = 0; i < RTSP_NBUF; i++) {
        s_obuf[i] = bufs[i];
        s_olen[i] = lens[i];
        s_actual[i] = 0;
        s_oready[i] = false;
    }
    s_enc = enc;
    s_param = param;
    s_enc_live = true;
    xSemaphoreGive(s_olock);
    ESP_LOGI(TAG, "H.264 encoder created on PLAY");
    return ESP_OK;

fail:
    if (enc != NULL) {
        if (opened) {
            esp_h264_enc_close(enc);
        }
        esp_h264_enc_del(enc);
    }
    for (int i = 0; i < RTSP_NBUF; i++) {
        if (bufs[i] != NULL) {
            esp_h264_free(bufs[i]);
        }
    }
    return ret;
}

/* Release the encoder and its buffers. Waits for the capture callback and the
 * tx task to leave the buffers before freeing. Safe to call when not live. */
static void encoder_destroy(const char *why)
{
    if (s_olock == NULL) {
        return;
    }
    session_set_streaming(false);

    xSemaphoreTake(s_olock, portMAX_DELAY);
    const bool was_live = s_enc_live;
    s_enc_live = false;
    xSemaphoreGive(s_olock);

    if (!was_live && s_enc == NULL) {
        while (xSemaphoreTake(s_oframe, 0) == pdTRUE) {
        }
        return;
    }

    if (!tx_wait_idle(RTSP_TX_WAIT_MS)) {
        ESP_LOGE(TAG, "encoder destroy (%s): tx still busy; not freeing", why);
        return;
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    esp_h264_enc_handle_t enc = s_enc;
    s_enc = NULL;
    s_param = NULL;
    uint8_t *bufs[RTSP_NBUF];
    for (int i = 0; i < RTSP_NBUF; i++) {
        bufs[i] = s_obuf[i];
        s_obuf[i] = NULL;
        s_olen[i] = 0;
        s_actual[i] = 0;
        s_oready[i] = false;
    }
    xSemaphoreGive(s_olock);

    while (xSemaphoreTake(s_oframe, 0) == pdTRUE) {
    }

    if (enc != NULL) {
        esp_h264_enc_close(enc);
        esp_h264_enc_del(enc);
    }
    for (int i = 0; i < RTSP_NBUF; i++) {
        if (bufs[i] != NULL) {
            esp_h264_free(bufs[i]);
        }
    }
    ESP_LOGI(TAG, "H.264 encoder released (%s)", why);
}

static void on_cam_frame(const uint8_t *rgb, int w, int h, uint32_t ts_ms)
{
    if (s_olock == NULL) {
        return;
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    if (!s_enc_live || s_enc == NULL || !s_sess.active ||
        !s_sess.streaming || !s_sess.video_setup) {
        xSemaphoreGive(s_olock);
        return;
    }
    if (w != RTSP_W || h != RTSP_H) {
        xSemaphoreGive(s_olock);
        ESP_LOGE(TAG, "unexpected frame size %dx%d (expected %dx%d)", w, h,
                 RTSP_W, RTSP_H);
        return;
    }

    int idx = -1;
    for (int i = 0; i < RTSP_NBUF; i++) {
        if (!s_oready[i]) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        xSemaphoreGive(s_olock);
        return; /* consumer is behind; drop this frame */
    }
    s_buf_users++;
    esp_h264_enc_handle_t enc = s_enc;
    uint8_t *obuf = s_obuf[idx];
    const size_t olen = s_olen[idx];
    xSemaphoreGive(s_olock);

    /* Feed the camera's BGR888 PSRAM buffer straight to the hardware encoder.
     * The encoder DMA-reads external RAM directly and does its own cache
     * writeback of the input, so no copy or conversion is needed. */
    esp_h264_enc_in_frame_t in_frame = {
        .raw_data = { .buffer = (uint8_t *)rgb, .len = RTSP_IN_LEN },
        .pts = ts_ms,
    };
    esp_h264_enc_out_frame_t out_frame = {
        .raw_data = { .buffer = obuf, .len = olen },
    };

    esp_h264_err_t err = esp_h264_enc_process(enc, &in_frame, &out_frame);
    if (err != ESP_H264_ERR_OK) {
        ESP_LOGW(TAG, "h264 encode failed: %d", (int)err);
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    bool ready = false;
    if (err == ESP_H264_ERR_OK) {
        s_actual[idx] = out_frame.length;
        s_oready[idx] = true;
        ready = true;
    }
    s_buf_users--;
    xSemaphoreGive(s_olock);
    if (ready) {
        xSemaphoreGive(s_oframe);
    }
}

/* ---- bounded socket sends ----------------------------------------------- */

/* Send all len bytes, waiting at most timeout_ms in total for writability.
 * Returns false on error or deadline (the caller drops the session). */
static bool send_all_timeout(int fd, const void *buf, size_t len,
                             int timeout_ms)
{
    if (fd < 0) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)buf;
    const int64_t deadline =
        esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (len > 0) {
        int n = send(fd, p, len, MSG_DONTWAIT);
        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const int64_t left = deadline - esp_timer_get_time();
            if (left <= 0) {
                return false;
            }
            struct pollfd pfd = { .fd = fd, .events = POLLOUT };
            const int pr = poll(&pfd, 1, (int)(left / 1000) + 1);
            if (pr < 0 && errno != EINTR) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

/* ---- RFC 6184 packetisation --------------------------------------------- */

/* Write a 12-byte RTP header with the supplied fields. */
static void rtp_hdr(uint8_t *pkt, uint8_t pt, uint16_t seq, uint32_t ts,
                    uint32_t ssrc, bool marker)
{
    pkt[0] = 0x80;
    pkt[1] = (uint8_t)((marker ? 0x80 : 0x00) | (pt & 0x7f));
    pkt[2] = (uint8_t)(seq >> 8);
    pkt[3] = (uint8_t)(seq & 0xff);
    pkt[4] = (uint8_t)(ts >> 24);
    pkt[5] = (uint8_t)(ts >> 16);
    pkt[6] = (uint8_t)(ts >> 8);
    pkt[7] = (uint8_t)(ts & 0xff);
    pkt[8] = (uint8_t)(ssrc >> 24);
    pkt[9] = (uint8_t)(ssrc >> 16);
    pkt[10] = (uint8_t)(ssrc >> 8);
    pkt[11] = (uint8_t)(ssrc & 0xff);
}

/* Send one RTP packet either interleaved on the RTSP TCP socket or as UDP.
 * Returns false if the packet could not be sent (TCP failure marks the
 * session dead; UDP failures are logged and throttled). */
static bool rtp_send(bool audio, const uint8_t *pkt, int len)
{
    if (!s_sess.active || s_sess.dead || len <= 0) {
        return false;
    }
    const bool tcp = audio ? s_sess.audio_tcp : s_sess.video_tcp;
    if (tcp) {
        if (s_sess.fd < 0) {
            return false;
        }
        /* RTP-over-RTSP: 0x24, channel, 16-bit length, then the RTP packet. */
        s_tcp[0] = 0x24;
        s_tcp[1] = (uint8_t)(audio ? RTSP_TCP_CH_AUDIO : RTSP_TCP_CH_VIDEO);
        s_tcp[2] = (uint8_t)((len >> 8) & 0xff);
        s_tcp[3] = (uint8_t)(len & 0xff);
        memcpy(s_tcp + 4, pkt, (size_t)len);
        if (s_wlock != NULL) {
            xSemaphoreTake(s_wlock, portMAX_DELAY);
        }
        const bool ok =
            s_sess.fd >= 0 &&
            send_all_timeout(s_sess.fd, s_tcp, (size_t)(len + 4),
                             RTSP_SEND_TIMEOUT_MS);
        if (s_wlock != NULL) {
            xSemaphoreGive(s_wlock);
        }
        if (!ok) {
            session_fail("rtp tcp send failed");
        }
        return ok;
    }

    const int fd = audio ? s_audio_udp_fd : s_udp_fd;
    const uint16_t port = audio ? s_sess.audio_client_rtp : s_sess.client_rtp;
    if (fd < 0 || port == 0) {
        return false;
    }
    struct sockaddr_in dst = s_sess.peer;
    dst.sin_port = htons(port);
    if (sendto(fd, pkt, (size_t)len, MSG_DONTWAIT, (struct sockaddr *)&dst,
               sizeof(dst)) < 0) {
        static int64_t last_log_us;
        const int64_t now = esp_timer_get_time();
        if (now - last_log_us > 5000000) {
            last_log_us = now;
            ESP_LOGW(TAG, "udp sendto (%s) failed: errno %d",
                     audio ? "audio" : "video", errno);
        }
        /* UDP loss must never block or kill the session. */
        return true;
    }
    return true;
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
        rtp_hdr(pkt, RTP_PAYLOAD_TYPE, (uint16_t)s_sess.seq,
                s_sess.timestamp, s_sess.ssrc, marker);
        s_sess.seq++;
        memcpy(pkt + RTP_HDR_SIZE, nalu, (size_t)len);
        rtp_send(false, pkt, RTP_HDR_SIZE + len);
        return;
    }

    const uint8_t nal_type = nalu[0] & 0x1f;
    const uint8_t nri = nalu[0] & 0x60;
    const uint8_t *payload = nalu + 1;
    const int remain = len - 1;
    const int max_fu = RTP_MAX_PACKET - RTP_HDR_SIZE - 2;
    int off = 0;
    while (off < remain) {
        if (!s_sess.streaming || s_sess.dead) {
            return;   /* PAUSE/teardown/send failure: stop this frame early */
        }
        int chunk = remain - off;
        if (chunk > max_fu) {
            chunk = max_fu;
        }
        bool first = (off == 0);
        bool last = (off + chunk == remain);

        uint8_t *pkt = s_rtp;
        rtp_hdr(pkt, RTP_PAYLOAD_TYPE, (uint16_t)s_sess.seq, s_sess.timestamp,
                s_sess.ssrc, marker && last);
        s_sess.seq++;
        pkt[RTP_HDR_SIZE + 0] = (uint8_t)(nri | 28); /* FU-A indicator */
        pkt[RTP_HDR_SIZE + 1] = (uint8_t)(
            (first ? 0x80 : 0x00) | (last ? 0x40 : 0x00) | nal_type);
        memcpy(pkt + RTP_HDR_SIZE + 2, payload + off, (size_t)chunk);
        rtp_send(false, pkt, RTP_HDR_SIZE + 2 + chunk);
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
    if (!s_sess.active || !s_sess.streaming || s_sess.dead) {
        return;
    }
    if (s_sess.video_tcp) {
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
            if (!s_sess.streaming || s_sess.dead) {
                return;   /* stop sending the rest of this frame */
            }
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

/* ---- microphone -> L16 RTP ---------------------------------------------- */

static void audio_pump(void)
{
    if (!s_sess.active || !s_sess.streaming || !s_sess.audio_setup ||
        s_sess.dead) {
        return;
    }
    if (!mic_capture_enabled()) {
        if (!s_audio_warned) {
            s_audio_warned = true;
            ESP_LOGW(TAG, "microphone unavailable; audio track idle");
        }
        return;
    }

    /* Hold a tx reference across the sends so session cleanup (which waits
     * for s_buf_users == 0 before closing the socket) cannot race us. */
    xSemaphoreTake(s_olock, portMAX_DELAY);
    const bool live = s_sess.active && s_sess.streaming &&
                      s_sess.audio_setup && !s_sess.dead;
    if (live) {
        s_buf_users++;
    }
    xSemaphoreGive(s_olock);
    if (!live) {
        return;
    }

    for (int k = 0; k < RTSP_AUDIO_MAX_PKTS; k++) {
        size_t got = 0;
        if (!mic_read_pcm(s_audio_pcm, RTSP_AUDIO_SAMPLES, &got, 0) ||
            got == 0) {
            break;
        }
        uint8_t *p = s_audio_pkt + RTP_HDR_SIZE;
        for (size_t i = 0; i < got; i++) {
            const uint16_t v = (uint16_t)s_audio_pcm[i];
            p[2 * i] = (uint8_t)(v >> 8);       /* big-endian L16 */
            p[2 * i + 1] = (uint8_t)(v & 0xff);
        }
        rtp_hdr(s_audio_pkt, RTSP_AUDIO_PT, (uint16_t)s_sess.audio_seq,
                s_sess.audio_timestamp, s_sess.audio_ssrc, s_sess.audio_marker);
        s_sess.audio_seq++;
        s_sess.audio_timestamp += (uint32_t)got;
        s_sess.audio_marker = false;

        if (!rtp_send(true, s_audio_pkt, RTP_HDR_SIZE + (int)(got * 2))) {
            break;
        }
        if (!s_sess.streaming || s_sess.dead) {
            break;
        }
    }

    xSemaphoreTake(s_olock, portMAX_DELAY);
    s_buf_users--;
    xSemaphoreGive(s_olock);
}

static void send_ready_video(void)
{
    int idx = -1;
    xSemaphoreTake(s_olock, portMAX_DELAY);
    if (s_enc_live && s_enc != NULL && s_sess.active && s_sess.streaming &&
        s_sess.video_setup && !s_sess.dead) {
        for (int i = 0; i < RTSP_NBUF; i++) {
            if (s_oready[i]) {
                idx = i;
                break;
            }
        }
        if (idx >= 0) {
            s_buf_users++;
        }
    }
    xSemaphoreGive(s_olock);
    if (idx < 0) {
        return;
    }

    stream_h264(s_obuf[idx], s_actual[idx], esp_timer_get_time());

    xSemaphoreTake(s_olock, portMAX_DELAY);
    s_oready[idx] = false;
    s_buf_users--;
    xSemaphoreGive(s_olock);
}

static void rtsp_tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        const bool signaled =
            xSemaphoreTake(s_oframe, pdMS_TO_TICKS(20)) == pdTRUE;
        if (signaled) {
            send_ready_video();
        }
        audio_pump();
    }
}

/* ---- RTSP request handling ---------------------------------------------- */

static void sess_send(const char *buf, int len)
{
    if (len <= 0 || s_sess.dead) {
        return;
    }
    /* snprintf truncation reports the wanted length; never send past the
     * buffer we actually have. */
    len = (int)strnlen(buf, (size_t)len);
    if (len <= 0) {
        return;
    }
    if (s_wlock != NULL) {
        xSemaphoreTake(s_wlock, portMAX_DELAY);
    }
    const bool ok =
        s_sess.fd >= 0 &&
        send_all_timeout(s_sess.fd, buf, (size_t)len, RTSP_SEND_TIMEOUT_MS);
    if (s_wlock != NULL) {
        xSemaphoreGive(s_wlock);
    }
    if (!ok) {
        session_fail("rtsp response send failed");
    }
}

static void drain_udp(int fd)
{
    uint8_t tmp[256];
    while (recv(fd, tmp, sizeof(tmp), MSG_DONTWAIT) > 0) {
    }
}

static bool open_udp_pair(uint16_t *port_out, int *rtp_fd, int *rtcp_fd)
{
    if (*rtp_fd >= 0) {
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
        *rtp_fd = r;
        *rtcp_fd = c;
        *port_out = p;
        return true;
    }
    return false;
}

static void close_udp_pair(int *rtp_fd, int *rtcp_fd)
{
    if (*rtp_fd >= 0) {
        close(*rtp_fd);
        *rtp_fd = -1;
    }
    if (*rtcp_fd >= 0) {
        close(*rtcp_fd);
        *rtcp_fd = -1;
    }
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
    /* Session task only, one session at a time: keep the large SDP buffers
     * off the 6 KB session task stack. */
    static char sdp[1536];
    static char resp[1792];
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

    int sl = snprintf(sdp, sizeof(sdp),
        "v=0\r\n"
        "o=- %u 1 IN IP4 0.0.0.0\r\n"
        "s=kev-p4 H264+L16\r\n"
        "t=0 0\r\n"
        "m=video 0 RTP/AVP %d\r\n"
        "a=rtpmap:%d H264/%d\r\n"
        "%s"
        "a=framerate:%d\r\n"
        "a=control:track1\r\n"
        "m=audio 0 RTP/AVP %d\r\n"
        "a=rtpmap:%d L16/%d/1\r\n"
        "a=control:track2\r\n",
        (unsigned)esp_random(), RTP_PAYLOAD_TYPE, RTP_PAYLOAD_TYPE, H264_CLOCK,
        fmtp, CONFIG_P4_RTSP_FPS, RTSP_AUDIO_PT, RTSP_AUDIO_PT,
        RTSP_AUDIO_CLOCK);
    if (sl < 0 || sl >= (int)sizeof(sdp)) {
        ESP_LOGE(TAG, "DESCRIBE SDP truncated");
        return;
    }

    int rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Content-Type: application/sdp\r\n"
        "Content-Length: %d\r\n\r\n%s",
        cseq, sl, sdp);
    if (rl < 0 || rl >= (int)sizeof(resp)) {
        ESP_LOGE(TAG, "DESCRIBE response truncated");
        return;
    }
    sess_send(resp, rl);
}

static void do_setup(unsigned cseq, const char *req)
{
    /* Prefer TCP interleaved when the client asks for it (cv2/ffmpeg often
     * default to it); otherwise use plain UDP. */
    const bool tcp = (strstr(req, "RTP/AVP/TCP") != NULL) ||
                     (strstr(req, "interleaved=") != NULL);

    /* Track selection from the SETUP URL. Clients that omit a track suffix
     * get the next unconfigured track (video first). */
    bool audio;
    if (strstr(req, "track2") != NULL) {
        audio = true;
    } else if (strstr(req, "track1") != NULL) {
        audio = false;
    } else {
        audio = s_sess.video_setup && !s_sess.audio_setup;
    }

    char resp[512];
    int rl;
    const unsigned sid = (unsigned)s_sess.session_id;

    if (tcp) {
        const int ch = audio ? RTSP_TCP_CH_AUDIO : RTSP_TCP_CH_VIDEO;
        if (audio) {
            s_sess.audio_tcp = true;
            s_sess.audio_setup = true;
        } else {
            s_sess.video_tcp = true;
            s_sess.video_setup = true;
        }
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %u\r\n"
            "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d\r\n"
            "Session: %u;timeout=%d\r\n\r\n",
            cseq, ch, ch + 1, sid, RTSP_SESSION_TIMEOUT_S);
        sess_send(resp, rl);
        ESP_LOGI(TAG, "SETUP %s: TCP interleaved %d-%d",
                 audio ? "audio" : "video", ch, ch + 1);
        return;
    }

    const uint16_t cport = parse_client_port(req);
    int *rtp_fd = audio ? &s_audio_udp_fd : &s_udp_fd;
    int *rtcp_fd = audio ? &s_audio_rtcp_fd : &s_rtcp_fd;
    uint16_t *sport = audio ? &s_audio_udp_port : &s_udp_port;
    uint16_t *client = audio ? &s_sess.audio_client_rtp : &s_sess.client_rtp;

    if (cport != 0) {
        *client = cport;
    }
    if (!open_udp_pair(sport, rtp_fd, rtcp_fd)) {
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 500 Internal Server Error\r\n"
            "CSeq: %u\r\n"
            "Session: %u;timeout=%d\r\n\r\n",
            cseq, sid, RTSP_SESSION_TIMEOUT_S);
        sess_send(resp, rl);
        ESP_LOGE(TAG, "SETUP %s: no UDP port pair", audio ? "audio" : "video");
        return;
    }
    if (audio) {
        s_sess.audio_tcp = false;
        s_sess.audio_setup = true;
    } else {
        s_sess.video_tcp = false;
        s_sess.video_setup = true;
    }

    rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Transport: RTP/AVP;unicast;client_port=%u-%u;server_port=%u-%u\r\n"
        "Session: %u;timeout=%d\r\n\r\n",
        cseq, (unsigned)*client, (unsigned)(*client + 1), (unsigned)*sport,
        (unsigned)(*sport + 1), sid, RTSP_SESSION_TIMEOUT_S);
    sess_send(resp, rl);

    ESP_LOGI(TAG, "SETUP %s: client rtp port %u, server rtp port %u",
             audio ? "audio" : "video", (unsigned)*client, (unsigned)*sport);
}

static void do_play(unsigned cseq)
{
    if (!s_sess.video_setup && !s_sess.audio_setup) {
        char resp[192];
        int rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 455 Method Not Valid in This State\r\n"
            "CSeq: %u\r\n\r\n", cseq);
        sess_send(resp, rl);
        return;
    }

    if (s_sess.video_setup && !s_enc_live) {
        if (encoder_create() != ESP_OK) {
            char resp[224];
            int rl = snprintf(resp, sizeof(resp),
                "RTSP/1.0 503 Service Unavailable\r\n"
                "CSeq: %u\r\n"
                "Session: %u;timeout=%d\r\n\r\n",
                cseq, (unsigned)s_sess.session_id, RTSP_SESSION_TIMEOUT_S);
            sess_send(resp, rl);
            return;
        }
    }

    /* Reset per-PLAY RTP state; force an IDR so the client can decode from
     * the first frame even if it resumed after PAUSE. */
    s_sess.seq = (uint32_t)(esp_random() & 0xffff);
    s_sess.timestamp = esp_random();
    s_sess.prev_us = 0;
    s_sess.audio_seq = (uint32_t)(esp_random() & 0xffff);
    s_sess.audio_timestamp = esp_random();
    s_sess.audio_marker = true;
    if (s_sess.audio_setup) {
        mic_flush_pcm();
    }
    if (s_enc_live && s_param != NULL) {
        esp_h264_enc_force_idr(&s_param->base);
    }

    s_sess.last_activity_us = esp_timer_get_time();
    session_set_streaming(true);

    char rtp_info[256];
    rtp_info[0] = '\0';
    int off = 0;
    if (s_sess.video_setup && off < (int)sizeof(rtp_info)) {
        int n = snprintf(rtp_info + off, sizeof(rtp_info) - (size_t)off,
                         "%surl=%s/track1;seq=%u;rtptime=%u",
                         off ? "," : "RTP-Info: ", CONFIG_P4_RTSP_PATH,
                         (unsigned)s_sess.seq, (unsigned)s_sess.timestamp);
        if (n > 0 && off + n < (int)sizeof(rtp_info)) {
            off += n;
        }
    }
    if (s_sess.audio_setup && off < (int)sizeof(rtp_info)) {
        int n = snprintf(rtp_info + off, sizeof(rtp_info) - (size_t)off,
                         "%surl=%s/track2;seq=%u;rtptime=%u",
                         off ? "," : "RTP-Info: ", CONFIG_P4_RTSP_PATH,
                         (unsigned)s_sess.audio_seq,
                         (unsigned)s_sess.audio_timestamp);
        if (n > 0 && off + n < (int)sizeof(rtp_info)) {
            off += n;
        }
    }
    if (off > 0 && off + 2 < (int)sizeof(rtp_info)) {
        rtp_info[off++] = '\r';
        rtp_info[off++] = '\n';
        rtp_info[off] = '\0';
    }

    char resp[512];
    int rl = snprintf(resp, sizeof(resp),
        "RTSP/1.0 200 OK\r\n"
        "CSeq: %u\r\n"
        "Session: %u;timeout=%d\r\n"
        "%s"
        "Range: npt=0.000-\r\n\r\n",
        cseq, (unsigned)s_sess.session_id, RTSP_SESSION_TIMEOUT_S, rtp_info);
    sess_send(resp, rl);

    ESP_LOGI(TAG, "PLAY: streaming H.264 %dx%d @ %d fps%s",
             RTSP_W, RTSP_H, CONFIG_P4_RTSP_FPS,
             s_sess.audio_setup ? " + L16 16 kHz mono" : "");
}

static void do_simple_ok(unsigned cseq, bool with_session)
{
    char resp[256];
    int rl;
    if (with_session) {
        rl = snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %u\r\n"
            "Session: %u;timeout=%d\r\n\r\n",
            cseq, (unsigned)s_sess.session_id, RTSP_SESSION_TIMEOUT_S);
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

    bool valid = true;
    if (strncmp(req, "OPTIONS", 7) == 0) {
        do_options(cseq);
    } else if (strncmp(req, "DESCRIBE", 8) == 0) {
        do_describe(cseq);
    } else if (strncmp(req, "SETUP", 5) == 0) {
        do_setup(cseq, req);
    } else if (strncmp(req, "PLAY", 4) == 0) {
        do_play(cseq);
    } else if (strncmp(req, "PAUSE", 5) == 0) {
        session_set_streaming(false);
        s_sess.audio_marker = true;
        (void)tx_wait_idle(RTSP_TX_WAIT_MS);
        encoder_destroy("PAUSE");
        do_simple_ok(cseq, true);
    } else if (strncmp(req, "TEARDOWN", 8) == 0) {
        session_set_streaming(false);
        s_sess.teardown = true;
        do_simple_ok(cseq, true);
    } else if (strncmp(req, "GET_PARAMETER", 13) == 0) {
        do_simple_ok(cseq, true);
    } else {
        valid = false;
        char r[128];
        int l = snprintf(r, sizeof(r),
            "RTSP/1.0 400 Bad Request\r\nCSeq: %u\r\n\r\n", cseq);
        sess_send(r, l);
    }
    if (valid) {
        s_sess.last_activity_us = esp_timer_get_time();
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
    s_sess.audio_ssrc = esp_random();
    s_sess.audio_marker = true;
    s_sess.last_activity_us = esp_timer_get_time();
    s_sess.active = true;
    s_audio_warned = false;

    char *buf = malloc(2048);
    if (buf == NULL) {
        s_sess.active = false;
        return;
    }

    size_t used = 0;
    int rc = 0;
    const char *why = NULL;
    for (;;) {
        if (s_sess.teardown) {
            why = "TEARDOWN";
            break;
        }
        if (s_sess.dead) {
            why = "send failure";
            break;
        }
        const int64_t now = esp_timer_get_time();
        if (now - s_sess.last_activity_us > RTSP_SESSION_TIMEOUT_US) {
            ESP_LOGW(TAG, "session timeout after %d s idle",
                     RTSP_SESSION_TIMEOUT_S);
            why = "timeout";
            break;
        }

        struct pollfd pfds[3];
        nfds_t nfds = 0;
        const nfds_t tcp_i = nfds;
        pfds[nfds++] = (struct pollfd){ .fd = fd, .events = POLLIN };
        nfds_t vrtcp_i = (nfds_t)-1;
        nfds_t artcp_i = (nfds_t)-1;
        if (s_rtcp_fd >= 0) {
            vrtcp_i = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = s_rtcp_fd, .events = POLLIN };
        }
        if (s_audio_rtcp_fd >= 0) {
            artcp_i = nfds;
            pfds[nfds++] =
                (struct pollfd){ .fd = s_audio_rtcp_fd, .events = POLLIN };
        }

        rc = poll(pfds, nfds, RTSP_POLL_MS);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            why = "poll error";
            break;
        }
        if (rc == 0) {
            continue;
        }

        bool activity = false;
        if (vrtcp_i != (nfds_t)-1 && (pfds[vrtcp_i].revents & POLLIN)) {
            drain_udp(s_rtcp_fd);
            activity = true;
        }
        if (artcp_i != (nfds_t)-1 && (pfds[artcp_i].revents & POLLIN)) {
            drain_udp(s_audio_rtcp_fd);
            activity = true;
        }
        if (activity) {
            s_sess.last_activity_us = esp_timer_get_time();
            activity = false;
        }

        if (pfds[tcp_i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (!(pfds[tcp_i].revents & POLLIN)) {
                why = "peer closed";
                break;
            }
        }
        if (!(pfds[tcp_i].revents & POLLIN)) {
            continue;
        }

        const int n = recv(fd, buf + used, 2047 - used, 0);
        if (n <= 0) {
            why = "client disconnected";
            break;
        }
        used += (size_t)n;
        buf[used] = '\0';
        s_sess.last_activity_us = esp_timer_get_time();

        /* Consume as many complete messages as possible: RTSP requests
         * (\r\n\r\n terminated) and interleaved RTCP ($-framed) from the
         * client. Anything incomplete stays for the next recv. */
        size_t off = 0;
        while (off < used) {
            if (buf[off] == '$') {
                if (used - off < 4) {
                    break;
                }
                const size_t plen = ((size_t)(uint8_t)buf[off + 2] << 8) |
                                    (uint8_t)buf[off + 3];
                if (used - off < 4 + plen) {
                    break;
                }
                off += 4 + plen;   /* ignore interleaved RTCP keepalives */
                s_sess.last_activity_us = esp_timer_get_time();
                continue;
            }

            char *end = strstr(buf + off, "\r\n\r\n");
            if (end == NULL) {
                break;             /* incomplete request */
            }
            const size_t reqlen = (size_t)(end - (buf + off)) + 4;
            char save = buf[off + reqlen];
            buf[off + reqlen] = '\0';
            handle_request(buf + off);
            buf[off + reqlen] = save;
            off += reqlen;

            if (s_sess.teardown || s_sess.dead) {
                break;
            }
        }
        if (s_sess.teardown || s_sess.dead) {
            continue;              /* loop head sets why and breaks */
        }
        if (off > 0) {
            memmove(buf, buf + off, used - off);
            used -= off;
        }
        if (used >= 2046) {
            /* No request boundary in ~2 KB: not RTSP, drop the session. */
            why = "oversized request";
            break;
        }
    }

    (void)rc;
    session_set_streaming(false);
    tx_wait_idle(RTSP_TX_WAIT_MS);
    encoder_destroy(why != NULL ? why : "session end");
    s_sess.active = false;
    s_sess.streaming = false;
    close_udp_pair(&s_udp_fd, &s_rtcp_fd);
    s_udp_port = 0;
    close_udp_pair(&s_audio_udp_fd, &s_audio_rtcp_fd);
    s_audio_udp_port = 0;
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

    ESP_LOGI(TAG, "RTSP H.264+L16 ready: rtsp://<p4-ip>:%d%s%s",
             CONFIG_P4_RTSP_PORT, CONFIG_P4_RTSP_PATH, "/track1");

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

bool rtsp_stream_active(void)
{
    return s_sess.active && s_sess.streaming;
}

void rtsp_stream_start(void)
{
    ESP_LOGI(TAG, "heap: internal free %u (largest %u), DMA free %u (largest %u), PSRAM free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    s_olock = xSemaphoreCreateMutex();
    s_oframe = xSemaphoreCreateCounting(RTSP_NBUF, 0);
    s_wlock = xSemaphoreCreateMutex();
    if (s_olock == NULL || s_oframe == NULL || s_wlock == NULL) {
        ESP_LOGE(TAG, "no memory for RTSP sync objects");
        return;
    }

    /* Take full-resolution frames from the camera task (additive hook).
     * The encoder and its PSRAM buffers are created lazily on PLAY. */
    cam_set_stream_cb(on_cam_frame);

    if (xTaskCreatePinnedToCore(rtsp_tx_task, "rtsp_tx", 6144, NULL, 3, NULL, 1) !=
            pdPASS ||
        xTaskCreatePinnedToCore(rtsp_server_task, "rtsp_srv", 6144, NULL, 3, NULL,
                                1) != pdPASS) {
        ESP_LOGE(TAG, "failed to create RTSP tasks");
        return;
    }
}
