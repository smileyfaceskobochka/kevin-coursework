/* Human face detector wrapper (see face_dl.h). */
#include "face_dl.h"

#include <exception>
#include <new>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "human_face_detect.hpp"

static const char *TAG = "face_dl";

static HumanFaceDetect *s_det;

/* Lazily load the MSR+MNP pair (in flash rodata, see Kconfig) on first
 * use; loading allocates the tensor arena and takes a while, so it runs
 * once in the face task's warm-up call, not per frame. */
static bool ensure_model(void)
{
    if (s_det != NULL) {
        return true;
    }
    ESP_LOGI(TAG, "loading: internal free %u B, psram free %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    const int64_t t0 = esp_timer_get_time();
    try {
        s_det = new HumanFaceDetect(HumanFaceDetect::MSRMNP_S8_V1, false);
    } catch (const std::bad_alloc &e) {
        ESP_LOGE(TAG, "model load out of memory: %s", e.what());
        s_det = NULL;
        return false;
    } catch (const std::exception &e) {
        ESP_LOGE(TAG, "model load failed: %s", e.what());
        s_det = NULL;
        return false;
    } catch (...) {
        ESP_LOGE(TAG, "model load failed (unknown exception)");
        s_det = NULL;
        return false;
    }
    ESP_LOGI(TAG, "loaded: internal free %u B, psram free %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (s_det == NULL) {
        ESP_LOGE(TAG, "no memory for the face detector");
        return false;
    }
    ESP_LOGI(TAG, "MSR+MNP loaded in %lld ms",
             (long long)((esp_timer_get_time() - t0) / 1000));
    return true;
}

int face_dl_load(void)
{
    return ensure_model() ? 0 : -1;
}

int face_dl_detect(const uint8_t *bgr888, face_det_t *out, int max)
{
    if (bgr888 == NULL || out == NULL || max <= 0) {
        return -1;
    }
    if (!ensure_model()) {
        return -1;
    }

    dl::image::img_t img = {
        .data = (void *)bgr888,
        .width = FACE_INPUT_W,
        .height = FACE_INPUT_H,
        .pix_type = dl::image::DL_IMAGE_PIX_TYPE_BGR888,
    };

    std::list<dl::detect::result_t> &res = s_det->run(img);
    int n = 0;
    for (auto &r : res) {
        if (n >= max) {
            break;
        }
        if (r.box.size() < 4) {
            continue;
        }
        face_det_t *d = &out[n++];
        d->x = r.box[0] < 0 ? 0 : r.box[0];
        d->y = r.box[1] < 0 ? 0 : r.box[1];
        d->w = r.box[2] - r.box[0];
        d->h = r.box[3] - r.box[1];
        if (d->x + d->w > FACE_INPUT_W) {
            d->w = FACE_INPUT_W - d->x;
        }
        if (d->y + d->h > FACE_INPUT_H) {
            d->h = FACE_INPUT_H - d->y;
        }
        if (d->w <= 0 || d->h <= 0) {
            n--;
            continue;
        }
        int score = (int)(r.score * 100.0f + 0.5f);
        d->score = score < 0 ? 0 : (score > 100 ? 100 : score);
    }
    return n;
}
