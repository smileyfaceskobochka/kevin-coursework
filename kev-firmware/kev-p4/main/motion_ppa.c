/* Hardware motion feed (see motion_ppa.h).
 *
 * The PPA's SRM engine can downscale and colour-convert in one pass. On
 * ESP32-P4 rev >= 3.0 it converts RGB888 -> GRAY8 with a programmable
 * luma formula, so the CPU never touches the 800x640 capture frame: the
 * PPA reduces the visible 16:9 crop to the MOTION_GRID_W x MOTION_GRID_H
 * luma grid, and the shared motion module only differences 1400 bytes.
 *
 * The SRM downscale picks source pixels rather than box-averaging, so a
 * 1/16 pass would hand the detector single-pixel sensor noise. Instead the
 * PPA does a 1/4 pass into a 200x112 GRAY8 buffer and grid_from_gray()
 * averages each 4x4 block into one cell - 16 samples per cell, which is
 * what makes the noise floor low enough to detect anything at high gain. */
#include "motion_ppa.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "driver/ppa.h"
#include "motion.h"

static const char *TAG = "motion_ppa";

/* Intermediate luma frame: exactly 4 source pixels per grid cell side. */
#define GRAY_W       (MOTION_GRID_W * 4)
#define GRAY_H       (MOTION_GRID_H * 4)

/* PPA wants the output address AND size aligned to the cache line (128 B
 * for PSRAM on the P4). The buffer lives in PSRAM so internal SRAM stays
 * available for DMA-critical allocations such as the H.264 reference
 * frame. */
#define GRAY_BYTES   (GRAY_W * GRAY_H)
#define GRAY_ALLOC   ((GRAY_BYTES + 127) & ~127)

/* 16:9 source block covering the whole grid. */
#define SRC_W        (MOTION_GRID_W * 16)
#define SRC_H        (MOTION_GRID_H * 16)

/* How long one SRM pass may take before the hardware path is written off. */
#define PPA_WAIT_MS  100

static ppa_client_handle_t s_srm;
static uint8_t *s_gray;
static SemaphoreHandle_t s_done;
static bool s_ready;
static bool s_ok = true;

/* Completion of the SRM transaction, from the DMA2D interrupt. */
static bool IRAM_ATTR srm_done(ppa_client_handle_t client,
                               ppa_event_data_t *event_data, void *user_data)
{
    BaseType_t hpw = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &hpw);
    return hpw == pdTRUE;
}

esp_err_t motion_ppa_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    s_gray = heap_caps_aligned_alloc(128, GRAY_ALLOC,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_gray == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the luma grid");
        return ESP_ERR_NO_MEM;
    }
    memset(s_gray, 0, GRAY_ALLOC);

    ppa_client_config_t cfg = {
        .oper_type = PPA_OPERATION_SRM,
    };
    esp_err_t err = ppa_register_client(&cfg, &s_srm);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA SRM client failed (0x%x)", err);
        heap_caps_free(s_gray);
        s_gray = NULL;
        return err;
    }

    /* BT.601 luma, weights sum to 256 as the hardware requires. */
    err = ppa_set_rgb2gray_formula(77, 150, 29);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RGB->GRAY formula failed (0x%x)", err);
        ppa_unregister_client(s_srm);
        s_srm = NULL;
        heap_caps_free(s_gray);
        s_gray = NULL;
        return err;
    }

    s_done = xSemaphoreCreateBinary();
    if (s_done == NULL) {
        ESP_LOGE(TAG, "no memory for the completion semaphore");
        ppa_unregister_client(s_srm);
        s_srm = NULL;
        heap_caps_free(s_gray);
        s_gray = NULL;
        return ESP_ERR_NO_MEM;
    }
    ppa_event_callbacks_t cbs = { .on_trans_done = srm_done };
    err = ppa_client_register_event_callbacks(s_srm, &cbs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA callback registration failed (0x%x)", err);
        vSemaphoreDelete(s_done);
        s_done = NULL;
        ppa_unregister_client(s_srm);
        s_srm = NULL;
        heap_caps_free(s_gray);
        s_gray = NULL;
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "PPA %dx%d RGB888 -> %dx%d GRAY8 (1/4, %dx%d grid)",
             SRC_W, SRC_H, GRAY_W, GRAY_H, MOTION_GRID_W, MOTION_GRID_H);
    return ESP_OK;
}

bool motion_ppa_feed(const uint8_t *rgb888, int w, int h, uint32_t now_ms)
{
    if (!s_ready || rgb888 == NULL || w < SRC_W || h < SRC_H) {
        return false;
    }
    if (!motion_wants(now_ms)) {
        return false;
    }

    /* Centre the 16:9 block in the 5:4 sensor frame. */
    const int sx = (w - SRC_W) / 2;
    const int sy = (h - SRC_H) / 2;

    ppa_srm_oper_config_t c = { 0 };
    c.in.buffer = rgb888;
    c.in.pic_w = (uint32_t)w;
    c.in.pic_h = (uint32_t)h;
    c.in.block_w = SRC_W;
    c.in.block_h = SRC_H;
    c.in.block_offset_x = (uint32_t)sx;
    c.in.block_offset_y = (uint32_t)sy;
    c.in.srm_cm = PPA_SRM_COLOR_MODE_RGB888;

    c.out.buffer = s_gray;
    c.out.buffer_size = GRAY_ALLOC;
    c.out.pic_w = GRAY_W;
    c.out.pic_h = GRAY_H;
    c.out.block_offset_x = 0;
    c.out.block_offset_y = 0;
    c.out.srm_cm = PPA_SRM_COLOR_MODE_GRAY8;

    c.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
    c.scale_x = (float)GRAY_W / (float)SRC_W;
    c.scale_y = (float)GRAY_H / (float)SRC_H;
    c.alpha_update_mode = PPA_ALPHA_NO_CHANGE;
    /* Non-blocking: the done callback gives s_done. A bounded wait keeps a
     * wedged DMA2D transaction from parking the camera task for good. */
    c.mode = PPA_TRANS_MODE_NON_BLOCKING;

    xSemaphoreTake(s_done, 0);
    esp_err_t err = ppa_do_scale_rotate_mirror(s_srm, &c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA downscale rejected (0x%x), disabling", err);
        s_ok = false;
        return false;
    }
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(PPA_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "PPA downscale did not complete in %d ms, disabling",
                 PPA_WAIT_MS);
        s_ok = false;
        return false;
    }

    return motion_feed_gray(s_gray, GRAY_W, GRAY_H, SRC_W, SRC_H, now_ms);
}

bool motion_ppa_ok(void)
{
    return s_ok;
}
