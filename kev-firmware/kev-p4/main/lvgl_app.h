/*
 * LVGL 9 integration on the DPI flip path.
 *
 * Design (per compositor doc, section 17 route 2 + M2):
 *  - The two DPI frame buffers ARE the LVGL buffers (DIRECT render mode,
 *    double buffered). LVGL renders changed areas by CPU/SIMD + the PPA
 *    draw unit (LV_USE_PPA) into the back FB; the flush callback hands
 *    the dirty rect to esp_lcd_panel_draw_bitmap, which write-backs the
 *    cache, switches scanout to that FB and takes effect at the next
 *    frame boundary - the same zero-copy flip the render demo uses.
 *  - No extra port layer: tick from esp_timer, one gated FreeRTOS task
 *    runs lv_task_handler. Input comes from the touch module's polling
 *    task through shared state (single I2C reader, gestures intact).
 */
#pragma once

#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"

/* lv_init + display create + gated LVGL task. Call BEFORE display_start()
 * so the first full render lands in the buffers before the stream starts. */
void lvgl_start(esp_lcd_panel_handle_t panel);

/* Release the LVGL task (after display_start / benchmarks) */
void lvgl_go(void);

/* Register the touch controller as an LVGL pointer device. Call after
 * touch_start() created the driver (single I2C reader stays the touch task). */
void lvgl_input_attach(void);

/* Suspend/resume the LVGL loop (sleep mode): freezes all animation and
 * flips; the DPI panel keeps scanning the last frame. */
void lvgl_suspend(bool on);
