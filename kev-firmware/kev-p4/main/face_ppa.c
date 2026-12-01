/* Face detector input scaler (see face_ppa.h). */
#include "face_ppa.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "driver/ppa.h"

static const char *TAG = "face_ppa";

/* Temporary: 1 = build the detector input on the CPU instead of the PPA. */
#define FACE_ROI_CPU 1

#define SLOT_PIXELS (FACE_INPUT_W * FACE_INPUT_H * 3)
#define SLOT_ALLOC  ((SLOT_PIXELS + 127) & ~127)

static int s_cam_w, s_cam_h;
static int s_view_w, s_view_h;

static ppa_client_handle_t s_srm;
static uint8_t *s_img[FACE_PPA_SLOTS];
static bool s_busy[FACE_PPA_SLOTS];
static QueueHandle_t s_q;
static bool s_ready;

/* Pending request, written by the face task and taken by the camera task. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static face_request_t s_req;
static bool s_req_pending;

esp_err_t face_ppa_init(int cam_w, int cam_h, int view_w, int view_h)
{
    if (s_ready) {
        return ESP_OK;
    }
    if (cam_w <= 0 || cam_h <= 0 || view_w <= 0 || view_h <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cam_w = cam_w;
    s_cam_h = cam_h;
    s_view_w = view_w;
    s_view_h = view_h;

    for (int i = 0; i < FACE_PPA_SLOTS; i++) {
        s_img[i] = heap_caps_aligned_alloc(128, SLOT_ALLOC,
                                           MALLOC_CAP_SPIRAM |
                                               MALLOC_CAP_8BIT);
        if (s_img[i] == NULL) {
            ESP_LOGE(TAG, "no PSRAM for slot %d", i);
            for (int j = 0; j < i; j++) {
                heap_caps_free(s_img[j]);
                s_img[j] = NULL;
            }
            return ESP_ERR_NO_MEM;
        }
        memset(s_img[i], 0, SLOT_ALLOC);
        s_busy[i] = false;
    }

    s_q = xQueueCreate(FACE_PPA_SLOTS, sizeof(int));
    if (s_q == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ppa_client_config_t cfg = {
        .oper_type = PPA_OPERATION_SRM,
    };
    esp_err_t err = ppa_register_client(&cfg, &s_srm);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA SRM client failed (0x%x)", err);
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "PPA %dx%d crop -> %dx%d BGR888 (%d slots)", cam_w, cam_h,
             FACE_INPUT_W, FACE_INPUT_H, FACE_PPA_SLOTS);
    return ESP_OK;
}

bool face_ppa_submit(const face_request_t *req)
{
    if (!s_ready || req == NULL) {
        return false;
    }
    bool ok = false;
    portENTER_CRITICAL(&s_lock);
    if (!s_req_pending) {
        s_req = *req;
        s_req_pending = true;
        ok = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return ok;
}

int face_ppa_wait(uint32_t timeout_ms)
{
    if (!s_ready) {
        return -1;
    }
    int slot = -1;
    if (xQueueReceive(s_q, &slot, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return -1;
    }
    return slot;
}

const uint8_t *face_ppa_image(int slot)
{
    if (slot < 0 || slot >= FACE_PPA_SLOTS) {
        return NULL;
    }
    return s_img[slot];
}

void face_ppa_release(int slot)
{
    if (slot < 0 || slot >= FACE_PPA_SLOTS) {
        return;
    }
    __atomic_store_n(&s_busy[slot], false, __ATOMIC_RELEASE);
}

/* Nearest-neighbour fallback with the same crop/scale, used only when the
 * PPA refuses the operation (never on a healthy P4). */
static void scale_cpu(const uint8_t *src, uint8_t *dst, int x0, int y0,
                      int w, int h)
{
    for (int y = 0; y < FACE_INPUT_H; y++) {
        const int sy = y0 + y * h / FACE_INPUT_H;
        const uint8_t *srow = src + (size_t)sy * (size_t)s_cam_w * 3u;
        uint8_t *drow = dst + (size_t)y * FACE_INPUT_W * 3u;
        for (int x = 0; x < FACE_INPUT_W; x++) {
            const int sx = x0 + x * w / FACE_INPUT_W;
            const uint8_t *p = srow + (size_t)sx * 3u;
            drow[0] = p[0];
            drow[1] = p[1];
            drow[2] = p[2];
            drow += 3;
        }
    }
}

void face_ppa_service(const uint8_t *rgb888)
{
    if (!s_ready || rgb888 == NULL) {
        return;
    }

    face_request_t req;
    bool have = false;
    portENTER_CRITICAL(&s_lock);
    if (s_req_pending) {
        req = s_req;
        s_req_pending = false;
        have = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!have) {
        return;
    }

    int slot = -1;
    for (int i = 0; i < FACE_PPA_SLOTS; i++) {
        if (!__atomic_test_and_set(&s_busy[i], __ATOMIC_ACQ_REL)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return; /* detector still busy on every slot; drop this request */
    }

    /* View ROI -> capture pixels: the view is the centred 16:9-ish block
     * the motion detector reports in, spanning the full capture width. */
    const int scale_w = s_cam_w;
    const int scale_h = s_view_h * s_cam_w / s_view_w;
    const int off_y = (s_cam_h - scale_h) / 2;

    int x = req.roi.x * s_cam_w / s_view_w;
    int y = off_y + req.roi.y * s_cam_w / s_view_w;
    int w = req.roi.w * s_cam_w / s_view_w;
    int h = req.roi.h * s_cam_w / s_view_w;

    /* keep the PPA block even-aligned and inside the frame */
    x &= ~1;
    y &= ~1;
    w = (w + 1) & ~1;
    h = (h + 1) & ~1;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > s_cam_w) {
        w = (s_cam_w - x) & ~1;
    }
    if (y + h > s_cam_h) {
        h = (s_cam_h - y) & ~1;
    }
    if (w < 2 || h < 2) {
        face_ppa_release(slot);
        return;
    }

    ppa_srm_oper_config_t c = { 0 };
    c.in.buffer = rgb888;
    c.in.pic_w = (uint32_t)s_cam_w;
    c.in.pic_h = (uint32_t)s_cam_h;
    c.in.block_w = (uint32_t)w;
    c.in.block_h = (uint32_t)h;
    c.in.block_offset_x = (uint32_t)x;
    c.in.block_offset_y = (uint32_t)y;
    c.in.srm_cm = PPA_SRM_COLOR_MODE_RGB888;

    c.out.buffer = s_img[slot];
    c.out.buffer_size = SLOT_ALLOC;
    c.out.pic_w = FACE_INPUT_W;
    c.out.pic_h = FACE_INPUT_H;
    c.out.block_offset_x = 0;
    c.out.block_offset_y = 0;
    c.out.srm_cm = PPA_SRM_COLOR_MODE_RGB888;

    c.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    c.scale_x = (float)FACE_INPUT_W / (float)w;
    c.scale_y = (float)FACE_INPUT_H / (float)h;
    c.alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    c.mode = PPA_TRANS_MODE_BLOCKING;

    esp_err_t err = ppa_do_scale_rotate_mirror(s_srm, &c);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PPA crop failed (0x%x), CPU fallback", err);
        scale_cpu(rgb888, s_img[slot], x, y, w, h);
    }
#if FACE_ROI_CPU
    /* Temporary: bypass the PPA so the detector input can be compared
     * against the hardware crop. */
    scale_cpu(rgb888, s_img[slot], x, y, w, h);
#endif

    if (xQueueSend(s_q, &slot, 0) != pdTRUE) {
        face_ppa_release(slot);
    }
}
