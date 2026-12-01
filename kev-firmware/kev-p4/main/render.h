/*
 * Render engine: double-buffer flip driven by the DPI frame-complete event,
 * rendering with async PPA operations (zero CPU pixel work).
 *
 *  - The DPI engine scans fb[s_scan_fb]; at every frame boundary it restarts
 *    from the driver's cur_fb_index, so a switch requested via
 *    esp_lcd_panel_draw_bitmap() (which detects the pointer is inside the
 *    other framebuffer, flushes just the dirty rows and switches the index)
 *    takes effect atomically at the next frame - no tearing.
 *  - Content is produced by queuing PPA fill / SRM ops (NON_BLOCKING) into
 *    the back buffer; the CPU never touches pixels.
 *  - SRM and FILL run on two independent PPA engines; with overlapping
 *    regions they interleave at burst level, so dependent ops are
 *    serialized on the completion semaphore.
 *  - PPA writes PSRAM behind the CPU L1 cache, so after the ops complete
 *    we invalidate (M2C) the dirty rows: the write-back flush inside
 *    draw_bitmap must never push stale L1 lines over PPA data.
 */
#pragma once

#include "esp_lcd_mipi_dsi.h"

/* Fills both frame buffers with the gradient and starts the flip loop.
 * Call BEFORE display_start() so the buffers are valid from frame 0.
 * The render task stays gated until render_go() - benchmarks can run
 * while the stream is up without the render loop competing for the PPA. */
void render_start(esp_lcd_panel_handle_t panel);

/* Release the render task (after any streaming-state benchmarks) */
void render_go(void);
