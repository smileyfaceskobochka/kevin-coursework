#include "lvgl_app.h"

#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cache.h"
#include "esp_attr.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"

#include "sdkconfig.h"

#include "display_config.h"
#include "panel.h"
#include "touch.h"
#include "comp.h"
#include "cam.h"
#include "app.h"

/* LVGL itself */
#include "lvgl.h"
#include "display/lv_display_private.h" /* flushing_last: last-area-of-pass flag */

static const char *TAG = "lvgl";

static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static lv_obj_t *s_coord_label;
static volatile bool s_go = false;
static volatile bool s_suspended = false;
static uint8_t *s_fbs[DISPLAY_NUM_FB];
static uint8_t *s_scanned_fb;  /* FB the DPI is currently scanning out */

/* Vsync handshake with the DPI ISR. The ISR fires when a frame's DMA read
 * completes - the point where the scanout switch queued by draw_bitmap
 * commits. s_frame_cnt counts those boundaries; a queued flush waits for
 * the boundary at (or after) which its flip commits. */
static volatile uint32_t s_frame_cnt;
static volatile uint32_t s_flush_frame; /* commit target of the pending flush */
static volatile bool s_flush_pending;
static volatile uint32_t s_flip_in_call; /* flips (draw_bitmap commits) per handler call */

#if CONFIG_P4_DEBUG_DIAG
/* compositor flip rate / cost report (1 Hz, lvgl_task) */
static uint32_t s_rep_flips;
static uint32_t s_rep_iters;
static uint32_t s_rep_wait_us;
static uint32_t s_rep_handler_us;
static uint32_t s_rep_ms_sum;
static int64_t s_next_report;
static int64_t t_iter0;
#endif

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data);

/* ------------------------------------------------------------------ tick --- */
static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/* ----------------------------------------------------------------- flush --- */
/* px_map is the base of one of the DPI frame buffers (DIRECT mode). Flush
 * is ASYNC: draw_bitmap on a frame buffer write-backs the given area's
 * full-width rows and re-targets the DPI DMA at that buffer - the switch
 * commits when the DMA ISR re-arms at the next frame boundary, where we
 * signal lv_display_flush_ready.
 *
 * COALESCING: LVGL 9 direct mode issues ONE flush_cb PER INVALIDATED
 * AREA (6-7 per pass with several animated widgets) and blocks on the
 * previous flush before rendering each new one - queueing a flip per
 * area serialized one frame per area (83-100 ms handler calls). So the
 * intermediate flushes only signal ready (nothing to wait for between
 * areas), and the LAST flush of the pass (disp->flushing_last) write-
 * backs the WHOLE buffer - covering LVGL's direct-mode auto-sync lines,
 * which are not part of any flushed area - and queues ONE flip. The
 * flip is queued only after every area is rendered, so even an
 * over-budget pass can never flip a half-rendered buffer (tearing) - it
 * just commits at the next boundary after the pass ends.
 *
 * Pass gate: the last flush does NOT signal ready; the ISR does that at
 * the commit boundary, and the next refr pass - including an extra one
 * in the same handler call - blocks on it, so a pass can never start
 * rendering into the buffer that is still being scanned out. */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (!disp->flushing_last) {
        /* intermediate area of the pass: nothing to write back yet (the
         * last flush covers the whole buffer); let LVGL render on */
        lv_display_flush_ready(disp);
        return;
    }

    /* last flush of the pass: all areas rendered - write back the whole
     * buffer and queue the single flip of this frame */
    s_flip_in_call++;
    esp_cache_msync(px_map, DISPLAY_FB_BYTES,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    /* compositor objects go on top of the pass render, before the flip.
     * The PPA driver maintains the FB cache per op (C2M in rows / M2C
     * invalidate out rows), so this stays coherent with the render above. */
    if (comp_wants_composite()) {
        comp_composite(px_map, px_map == s_fbs[0] ? 0 : 1);
    }
    esp_lcd_panel_draw_bitmap(s_panel,
                              area->x1, area->y1, area->x2 + 1, area->y2 + 1,
                              px_map);
    /* the flip commits at the NEXT boundary; publish the target AFTER
     * the switch is queued so the ISR can never signal ready too early */
    s_flush_frame = s_frame_cnt + 1;
    s_flush_pending = true;
    /* no ready here: the ISR readies at the commit boundary and gates
     * the next pass (see comment above) */
}

/* LVGL calls this (from wait_for_flushing) while a flush is pending: sleep
 * until the ISR has marked the frame boundary where the flip committed. */
static void flush_wait_cb(lv_display_t *disp)
{
    while ((int32_t)(s_frame_cnt - s_flush_frame) < 0) {
        vTaskDelay(1);
    }
}

/* DPI ISR: one per frame boundary. */
static bool IRAM_ATTR dpi_vsync_cb(esp_lcd_panel_handle_t panel,
                                   esp_lcd_dpi_panel_event_data_t *edata,
                                   void *user_ctx)
{
    s_frame_cnt++;
    if (s_flush_pending) {
        s_flush_pending = false;
        lv_display_flush_ready(s_disp);
    }
    return false;
}


/* ----------------------------------------------------------------- input --- */
/* LVGL polls this; the data comes from the touch module's polling task
 * (single I2C reader - the LVGL task never touches the chip directly). */
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    int16_t x, y;
    bool down = touch_get_point(&x, &y);
    static bool was_down;
    static int16_t lx = -1, ly = -1;
    static uint32_t last_label;

    if (down) {
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
        /* The label must NOT invalidate on every read: each extra
         * invalidation after the refr timer ran in this handler call
         * costs a whole extra refr pass + a full frame of flush
         * latency (the second flip waits for the next boundary),
         * which is what visibly dropped the FPS while touching.
         * Update only on down, or while moving at most every 500 ms. */
        if (s_coord_label && (!was_down || ((x != lx || y != ly) &&
                (uint32_t)lv_tick_get() - last_label > 500))) {
            lv_label_set_text_fmt(s_coord_label, "touch: %" PRId16 ",%" PRId16, x, y);
            lx = x;
            ly = y;
            last_label = (uint32_t)lv_tick_get();
        }
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    was_down = down;
}

/* ------------------------------------------------------------------ task --- */
static void lvgl_task(void *arg)
{
    while (!s_go) {
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    ESP_LOGI(TAG, "LVGL loop running");
    for (;;) {
        if (s_suspended) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        /* Pace lv_task_handler to just after a DPI frame boundary: the
         * previous flush commits while this task sleeps, so the refresh
         * pass never blocks on vsync (refr time = real render work) and
         * rendering never targets the buffer being scanned out. */
#if CONFIG_P4_DEBUG_DIAG
        t_iter0 = esp_timer_get_time();
#endif
        uint32_t f0 = s_frame_cnt;
        while (s_frame_cnt == f0) {
            vTaskDelay(1);
        }
        vTaskDelay(1); /* settle margin past the boundary */
#if CONFIG_P4_DEBUG_DIAG
        s_rep_wait_us += (esp_timer_get_time() - t_iter0);
        t_iter0 = esp_timer_get_time();
#endif
        s_flip_in_call = 0;
        /* newest camera preview frame, if the camera screen is up and a
         * new one arrived since the last pass (cheap pointer compare) */
        cam_pump();
        lv_task_handler();
#if CONFIG_P4_DEBUG_DIAG
        s_rep_handler_us += (esp_timer_get_time() - t_iter0);
        /* 1 Hz compositor report: real flip rate + composite cost */
        int64_t now_us = esp_timer_get_time();
        if (now_us >= s_next_report) {
            if (s_rep_flips) {
                ESP_LOGI(TAG, "comp: %u flips/s, %u iters/s, avg wait %u ms, handler %u ms, composite %u ms",
                         (unsigned)s_rep_flips, (unsigned)s_rep_iters,
                         (unsigned)(s_rep_wait_us / s_rep_iters / 1000),
                         (unsigned)(s_rep_handler_us / s_rep_iters / 1000),
                         (unsigned)(s_rep_ms_sum / s_rep_flips));
            }
            s_next_report = now_us + 1000000;
            s_rep_flips = 0;
            s_rep_iters = 0;
            s_rep_wait_us = 0;
            s_rep_handler_us = 0;
            s_rep_ms_sum = 0;
        }
        s_rep_iters++;
#endif
        /* 1 flip/call is the invariant; 2 is the legit extra pass (perf
         * label once per second, button click); >2 means coalescing broke */
        if (s_flip_in_call > 2) {
            ESP_LOGW(TAG, "multi-flip call: %u flips", (unsigned)s_flip_in_call);
        }
        if (!s_flip_in_call && comp_active()) {
            /* no LVGL pass ran: the compositor owns this frame */
            if (!comp_pristine_ready()) {
                comp_pristine_capture(s_scanned_fb);
            } else if (comp_pending()) {
                /* some object's newest content is on neither buffer:
                 * composite it into the back buffer and flip. The other
                 * buffer stays stale on purpose - it gets the fresh
                 * content on the flip after the next content update. */
                uint8_t *back = s_scanned_fb == s_fbs[0] ? s_fbs[1] : s_fbs[0];
                int bidx = back == s_fbs[0] ? 0 : 1;
#if CONFIG_P4_DEBUG_DIAG
                int64_t t0 = esp_timer_get_time();
#endif
                comp_composite(back, bidx);
#if CONFIG_P4_DEBUG_DIAG
                s_rep_flips++;
                s_rep_ms_sum += (uint32_t)((esp_timer_get_time() - t0) / 1000);
#endif
                /* PPA wrote the composite straight to PSRAM (cache handled
                 * per-op by the driver); queue the flip like flush_cb does */
                esp_lcd_panel_draw_bitmap(s_panel,
                                          0, 0, DISPLAY_H_RES, DISPLAY_V_RES,
                                          back);
                s_scanned_fb = back;
                s_flush_frame = s_frame_cnt + 1;
                s_flush_pending = true;
                s_flip_in_call++;
            }
        }
    }
}

/* ------------------------------------------------------------------ init --- */
void lvgl_start(esp_lcd_panel_handle_t panel)
{
    s_panel = panel;
    lv_init();

    lv_tick_set_cb(tick_cb);

    /* the DPI frame buffers are the LVGL buffers (DIRECT, double buffered) */
    void *fbs[DISPLAY_NUM_FB];
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel, DISPLAY_NUM_FB, &fbs[0], &fbs[1]));
    s_disp = lv_display_create(DISPLAY_H_RES, DISPLAY_V_RES);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(s_disp, fbs[0], fbs[1], DISPLAY_FB_BYTES,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_set_flush_wait_cb(s_disp, flush_wait_cb);
    s_fbs[0] = fbs[0];
    s_fbs[1] = fbs[1];
    s_scanned_fb = fbs[0]; /* DPI starts scanning out of the first FB */
    comp_init();

    /* frame-boundary notifications for the vsync-true flush */
    esp_lcd_dpi_panel_event_callbacks_t cbs = {
        .on_frame_buf_complete = dpi_vsync_cb,
    };
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, NULL));

    ESP_LOGI(TAG, "display created (DIRECT, %d FBs, RGB888, vsync-true)", DISPLAY_NUM_FB);

    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8192, NULL, 4, NULL, 0);
}

/* ------------------------------------------------------------------ init --- */
void lvgl_go(void)
{
    ui_start(); /* theme + entry screen (ui/app.c) */
    s_go = true;
}

void lvgl_input_attach(void)
{
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
}

/* Suspend/resume the LVGL loop (sleep mode). Both animation timers
 * (halftone strobe, eyes tick) are lv_timers, so suspending the loop
 * freezes all animation and all flips; the DPI panel keeps scanning
 * the last frame into a dark panel. */
void lvgl_suspend(bool on)
{
    s_suspended = on;
}
