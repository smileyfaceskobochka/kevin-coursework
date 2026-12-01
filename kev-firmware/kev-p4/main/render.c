#include "render.h"

#include <assert.h>
#include <string.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/esp_cache_private.h"
#include "driver/ppa.h"
#include "esp_lcd_panel_ops.h"

#include "display_config.h"

static const char *TAG = "render";

static esp_lcd_panel_handle_t s_panel;
static void *s_fbs[DISPLAY_NUM_FB];
static void *s_grad_ref;      /* pristine gradient reference, never drawn on */
static volatile int s_scan_fb;   /* fb currently displayed by the DPI engine */
static int s_draw_fb = 1;        /* fb the render task draws into */
static TaskHandle_t s_render_task;
static volatile bool s_go = false; /* gate: benchmarks may run between start and go */
static ppa_client_handle_t s_ppa_fill;
static ppa_client_handle_t s_ppa_srm;
static SemaphoreHandle_t s_ppa_done; /* counting semaphore: one token per op */

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

/* ---------------------------------------------------------------------------
 * ISR hooks
 * ------------------------------------------------------------------------- */
static bool IRAM_ATTR on_frame_buf_complete(esp_lcd_panel_handle_t panel,
                                            esp_lcd_dpi_panel_event_data_t *edata,
                                            void *user_ctx)
{
    BaseType_t hpw = pdFALSE;
    vTaskNotifyGiveFromISR(s_render_task, &hpw);
    return hpw == pdTRUE;
}

static bool IRAM_ATTR ppa_op_done(ppa_client_handle_t client,
                                  ppa_event_data_t *event_data,
                                  void *user_data)
{
    BaseType_t hpw = pdFALSE;
    xSemaphoreGiveFromISR(s_ppa_done, &hpw);
    return hpw == pdTRUE;
}

/* ---------------------------------------------------------------------------
 * PPA primitives (async; each op produces one s_ppa_done token)
 * ------------------------------------------------------------------------- */
static void ppa_fill_rect(int fb_idx, int x0, int y0, int w, int h, const uint8_t bgr[3])
{
    ppa_fill_oper_config_t cfg = {
        .out = {
            .buffer = s_fbs[fb_idx],
            .buffer_size = DISPLAY_FB_BYTES,
            .pic_w = DISPLAY_H_RES,
            .pic_h = DISPLAY_V_RES,
            .block_offset_x = x0,
            .block_offset_y = y0,
            .fill_cm = PPA_FILL_COLOR_MODE_RGB888,
        },
        .fill_block_w = w,
        .fill_block_h = h,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    cfg.fill_argb_color.b = bgr[0];
    cfg.fill_argb_color.g = bgr[1];
    cfg.fill_argb_color.r = bgr[2];
    cfg.fill_argb_color.a = 0;
    ESP_ERROR_CHECK(ppa_do_fill(s_ppa_fill, &cfg));
}

/* 1:1 rect copy from a source picture into fb[fb_idx] */
static void ppa_copy_rect(const void *src, int fb_idx, int x0, int y0, int w, int h)
{
    ppa_srm_oper_config_t srm = {
        .in = {
            .buffer = src,
            .pic_w = DISPLAY_H_RES,
            .pic_h = DISPLAY_V_RES,
            .block_w = w,
            .block_h = h,
            .block_offset_x = x0,
            .block_offset_y = y0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .out = {
            .buffer = s_fbs[fb_idx],
            .buffer_size = DISPLAY_FB_BYTES,
            .pic_w = DISPLAY_H_RES,
            .pic_h = DISPLAY_V_RES,
            .block_offset_x = x0,
            .block_offset_y = y0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ESP_ERROR_CHECK(ppa_do_scale_rotate_mirror(s_ppa_srm, &srm));
}

/* ---------------------------------------------------------------------------
 * Initial content: smooth RGB888 sweep over the whole screen, computed once
 * into the pristine reference buffer, then copied into both frame buffers.
 *   R = f(x), G = f(y), B = f(x+y)  -> every color from (0,0) to (800,480)
 * Dirty-rect restores copy from this reference, so it must never be drawn on.
 * ------------------------------------------------------------------------- */
static void draw_gradient(void)
{
    const size_t fb_bytes = DISPLAY_FB_BYTES;
    if (s_grad_ref == NULL) {
        s_grad_ref = heap_caps_aligned_alloc(64, fb_bytes, MALLOC_CAP_SPIRAM);
        assert(s_grad_ref != NULL);
    }
    uint8_t *ref = (uint8_t *)s_grad_ref;

    /* LUTs keep the inner loop division-free */
    static uint8_t r_lut[DISPLAY_H_RES], b_lut_x[DISPLAY_H_RES], b_lut_y[DISPLAY_V_RES];
    for (int x = 0; x < DISPLAY_H_RES; x++) {
        r_lut[x] = (uint8_t)((uint32_t)x * 255 / (DISPLAY_H_RES - 1));
        b_lut_x[x] = r_lut[x] / 2;
    }
    for (int y = 0; y < DISPLAY_V_RES; y++) {
        b_lut_y[y] = (uint8_t)(((uint32_t)y * 255 / (DISPLAY_V_RES - 1)) / 2);
    }

    for (int y = 0; y < DISPLAY_V_RES; y++) {
        uint8_t *row = ref + (size_t)y * DISPLAY_H_RES * 3;
        uint8_t g = b_lut_y[y] * 2; /* == y*255/479 */
        uint8_t b_y = b_lut_y[y];
        for (int x = 0; x < DISPLAY_H_RES; x++) {
            /* memory byte order: B, G, R */
            row[x * 3 + 0] = b_lut_x[x] + b_y;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r_lut[x];
        }
    }

    for (int i = 0; i < DISPLAY_NUM_FB; i++) {
        memcpy(s_fbs[i], ref, fb_bytes);
        /* CPU wrote the buffer: write it back to PSRAM so DSI DMA sees it */
        ESP_ERROR_CHECK(esp_cache_msync(s_fbs[i], fb_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                                        ESP_CACHE_MSYNC_FLAG_UNALIGNED));
    }
    ESP_LOGI(TAG, "smooth gradient drawn");
}

/* ---------------------------------------------------------------------------
 * Demo animation: one white box bouncing over the gradient, drawn with
 * async PPA ops, flipped at the frame boundary.
 * ------------------------------------------------------------------------- */
#define BOX_W 48
#define BOX_H 48
#define STEP_X 3
#define STEP_Y 2

static void render_task(void *arg)
{
    /* per-fb last box position: each back buffer only saw its own history */
    typedef struct { int x, y; } pos_t;
    pos_t box[DISPLAY_NUM_FB] = {{80, 240}, {80, 240}};
    int dx = STEP_X, dy = STEP_Y;
    const size_t row_bytes = (size_t)DISPLAY_H_RES * 3;
    static const uint8_t white[3] = {0xFF, 0xFF, 0xFF};

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); /* first frame complete */
    while (!s_go) {
        vTaskDelay(pdMS_TO_TICKS(2)); /* gated: keep PPA free for benchmarks */
    }
    while (1) {
        int d = s_draw_fb;
        pos_t old = box[d];
        pos_t nb = {old.x + dx, old.y + dy};
        if (nb.x < 0 || nb.x + BOX_W > DISPLAY_H_RES) { dx = -dx; nb.x = old.x + dx; }
        if (nb.y < 0 || nb.y + BOX_H > DISPLAY_V_RES) { dy = -dy; nb.y = old.y + dy; }

        /* union dirty rect (old box ghost + new box) */
        int ux0 = MIN(old.x, nb.x);
        int uy0 = MIN(old.y, nb.y);
        int ux1 = MAX(old.x, nb.x) + BOX_W;
        int uy1 = MAX(old.y, nb.y) + BOX_H;

        /* restore the gradient under the union rect from the reference
         * (also erases the old box ghost) */
        ppa_copy_rect(s_grad_ref, d, ux0, uy0, ux1 - ux0, uy1 - uy0);
        /* SRM and FILL run on independent PPA engines; with overlapping
         * regions they would interleave at burst level and glitch the box.
         * The restore must land before the box is drawn. */
        xSemaphoreTake(s_ppa_done, portMAX_DELAY);
        ppa_fill_rect(d, nb.x, nb.y, BOX_W, BOX_H, white);
        xSemaphoreTake(s_ppa_done, portMAX_DELAY);

        /* PPA wrote behind L1: invalidate the dirty rows so the write-back
         * flush inside draw_bitmap can never push stale lines over them.
         * M2C requires cache-line-aligned address and size. */
        size_t align = 0;
        ESP_ERROR_CHECK(esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &align));
        uintptr_t inv_start = (uintptr_t)s_fbs[d] + (size_t)uy0 * row_bytes;
        uintptr_t inv_end = inv_start + (size_t)(uy1 - uy0) * row_bytes;
        inv_start &= ~(uintptr_t)(align - 1);
        inv_end = (inv_end + align - 1) & ~(uintptr_t)(align - 1);
        ESP_ERROR_CHECK(esp_cache_msync((void *)inv_start, inv_end - inv_start,
                                        ESP_CACHE_MSYNC_FLAG_DIR_M2C));

        /* flip: pointer inside fb[d] + dirty rect -> driver flushes the rect
         * and switches scanout to fb[d] at the next frame boundary */
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, ux0, uy0, ux1, uy1, s_fbs[d]));
        s_scan_fb = d;
        box[d] = nb;
        s_draw_fb = d ^ 1;

        ulTaskNotifyTake(pdTRUE, portMAX_DELAY); /* next frame complete */
    }
}

void render_start(esp_lcd_panel_handle_t panel)
{
    s_panel = panel;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(
        panel, DISPLAY_NUM_FB, &s_fbs[0], &s_fbs[1]));

    draw_gradient();

    /* counting semaphore + PPA clients (task needs to exist before the DPI
     * callback can fire, but the stream only starts at display_start()) */
    s_ppa_done = xSemaphoreCreateCounting(16, 0);
    ppa_client_config_t fill_cfg = {
        .oper_type = PPA_OPERATION_FILL,
        .max_pending_trans_num = 16, /* queue all ops of a frame at once */
    };
    ESP_ERROR_CHECK(ppa_register_client(&fill_cfg, &s_ppa_fill));
    ppa_event_callbacks_t ppa_cbs = { .on_trans_done = ppa_op_done };
    ESP_ERROR_CHECK(ppa_client_register_event_callbacks(s_ppa_fill, &ppa_cbs));
    ppa_client_config_t srm_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 16,
    };
    ESP_ERROR_CHECK(ppa_register_client(&srm_cfg, &s_ppa_srm));
    ESP_ERROR_CHECK(ppa_client_register_event_callbacks(s_ppa_srm, &ppa_cbs));

    xTaskCreatePinnedToCore(render_task, "render", 4096, NULL, 5, &s_render_task, 0);
    esp_lcd_dpi_panel_event_callbacks_t dpi_cbs = {
        .on_frame_buf_complete = on_frame_buf_complete,
    };
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_register_event_callbacks(panel, &dpi_cbs, NULL));
    ESP_LOGI(TAG, "render loop running (2 FB flip + PPA ops)");
}

void render_go(void)
{
    s_go = true;
}
