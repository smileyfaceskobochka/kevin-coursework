/* Face detection task (see face_task.h). */
#include "face_task.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "sdkconfig.h"

#include "cam.h"
#include "face_dl.h"
#include "face_ppa.h"
#include "face_track.h"
#include "head.h"
#include "motion.h"
#include "screens/camera.h"

static const char *TAG = "face";

/* The detector needs ~15 ms and the camera task delivers a ROI within a
 * couple of frames; wait this long before giving up on one request. */
#define FACE_WAIT_MS 120
#define FACE_TICK_MS 20

static int s_cam_w, s_cam_h;
static int s_view_w, s_view_h;

static inline uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Normalised camera position (0..1) of a box given in view pixels. The
 * view spans the full capture width and is vertically centred, so the
 * head points at the real sensor FOV, not at the cropped motion view. */
static void look_at_box(const face_box_t *b)
{
    const int off_y = (s_cam_h - s_view_h * s_cam_w / s_view_w) / 2;
    float nx = (((float)b->x + (float)b->w * 0.5f) * s_cam_w /
                (float)s_view_w) / (float)s_cam_w;
    float ny = ((float)off_y + ((float)b->y + (float)b->h * 0.5f) *
                                   s_cam_w / (float)s_view_w) /
               (float)s_cam_h;

    /* aim in the same frame the user sees (camera preview mirror/flip) */
    bool mirror = false, flip = false;
    ui_camera_view_transform(&mirror, &flip);
    if (mirror) {
        nx = 1.0f - nx;
    }
    if (flip) {
        ny = 1.0f - ny;
    }
    head_look_at(nx, ny);
}

/* Optional detection trace (count, ROI, best box, channel means) plus a
 * coarse luma map of the detector input, so the serial log shows what the
 * detector actually sees. Disabled unless CONFIG_P4_DEBUG_DIAG is set. */
#if CONFIG_P4_DEBUG_DIAG
#define TRACE_W 40
#define TRACE_H 15

static void face_trace(const uint8_t *img, const face_request_t *req, int n,
                       const face_det_t *dets)
{
    unsigned b = 0, g = 0, r = 0;
    for (int i = 0; i < FACE_INPUT_W * FACE_INPUT_H; i += 97) {
        b += img[i * 3 + 0];
        g += img[i * 3 + 1];
        r += img[i * 3 + 2];
    }
    const unsigned cnt = (unsigned)(FACE_INPUT_W * FACE_INPUT_H / 97 + 1);
    ESP_LOGW(TAG, "det n=%d roi %d,%d %dx%d score=%d box %d,%d %dx%d bgr %u/%u/%u",
             n, req->roi.x, req->roi.y, req->roi.w, req->roi.h,
             n > 0 ? dets[0].score : 0, n > 0 ? dets[0].x : 0,
             n > 0 ? dets[0].y : 0, n > 0 ? dets[0].w : 0,
             n > 0 ? dets[0].h : 0, b / cnt, g / cnt, r / cnt);

    char line[TRACE_W + 1];
    for (int y = 0; y < TRACE_H; y++) {
        for (int x = 0; x < TRACE_W; x++) {
            const int sx = x * FACE_INPUT_W / TRACE_W;
            const int sy = y * FACE_INPUT_H / TRACE_H;
            const uint8_t *p = img + ((size_t)sy * FACE_INPUT_W + sx) * 3;
            const unsigned l = (p[0] + p[1] + p[2]) / 3;
            line[x] = " .:-=+*#%@"[l * 10 / 256];
        }
        line[TRACE_W] = '\0';
        ESP_LOGW(TAG, "|%s|", line);
    }
}
#endif /* CONFIG_P4_DEBUG_DIAG */

static void face_task(void *arg)
{
    (void)arg;
    face_det_t dets[FACE_MAX_DETS];

    /* Load the model and run one inference on a blank slot: the first
     * call maps the models and allocates the tensor arena, which must not
     * happen inside a 200 ms tracking deadline. */
    const int64_t t0 = esp_timer_get_time();
    const int warm = face_dl_detect(face_ppa_image(0), dets, FACE_MAX_DETS);
    ESP_LOGI(TAG, "warm-up %s (%d faces) in %lld ms",
             warm >= 0 ? "ok" : "FAILED", warm,
             (long long)((esp_timer_get_time() - t0) / 1000));
    ESP_LOGI(TAG, "stack high-water %u B free (32 KB task)",
             (unsigned)uxTaskGetStackHighWaterMark2(NULL));
    cam_isp_probe("after face warm-up");
    cam_heap_check("after face warm-up");

    for (;;) {
        const uint32_t now = now_ms();
        head_tick(now);
        face_track_tick(now);

        motion_status_t ms = motion_status();
        face_request_t req;
        if (face_track_request(now, &ms, &req) && face_ppa_submit(&req)) {
            const int slot = face_ppa_wait(FACE_WAIT_MS);
            if (slot >= 0) {
                const uint8_t *img = face_ppa_image(slot);
                const int n = face_dl_detect(img, dets, FACE_MAX_DETS);
#if CONFIG_P4_DEBUG_DIAG
                if (n >= 0) {
                    face_trace(img, &req, n, dets);
                }
#endif
                face_ppa_release(slot);
                if (n >= 0) {
                    face_track_result(dets, n, &req, now_ms());
                }
            }
        }

        /* Head: face first, then the moving region, otherwise hold. */
        face_state_t fs;
        const uint32_t t = now_ms();
        face_track_state(t, &fs);
        if (fs.face && fs.locked) {
            look_at_box(&fs.box);
        } else if (ms.enabled && ms.active && ms.bbox_w > 0 &&
                   ms.bbox_h > 0) {
            const face_box_t mb = { ms.bbox_x, ms.bbox_y, ms.bbox_w,
                                    ms.bbox_h };
            look_at_box(&mb);
        } else {
            head_release();
        }

        vTaskDelay(pdMS_TO_TICKS(FACE_TICK_MS));
    }
}

esp_err_t face_task_start(int cam_w, int cam_h, int view_w, int view_h)
{
    s_cam_w = cam_w > 0 ? cam_w : 800;
    s_cam_h = cam_h > 0 ? cam_h : 640;
    s_view_w = view_w > 0 ? view_w : s_cam_w;
    s_view_h = view_h > 0 ? view_h : s_view_w * 9 / 16;

    esp_err_t err = face_ppa_init(s_cam_w, s_cam_h, s_view_w, s_view_h);
    if (err != ESP_OK) {
        return err;
    }

    face_track_init(s_view_w, s_view_h);
    head_init();

    /* The esp-dl model loader builds the whole tensor graph on the stack
     * (std containers + flatbuffer parsing); 10 KB was not enough. Put the
     * stack in PSRAM: internal SRAM is needed for the camera/ISP and H.264
     * hardware DMA buffers. Face work follows the camera pipeline on core
     * 1, not the UI core. */
    if (xTaskCreatePinnedToCoreWithCaps(face_task, "face", 32768, NULL, 2,
                                        NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) !=
        pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "tracker up: view %dx%d, detector %dx%d", s_view_w,
             s_view_h, FACE_INPUT_W, FACE_INPUT_H);
    return ESP_OK;
}
