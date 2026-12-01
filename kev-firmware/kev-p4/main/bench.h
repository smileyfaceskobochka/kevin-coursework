/*
 * M1 benchmarks (design doc): decide the compositor architecture with
 * measured numbers, not assumptions.
 *
 * Measures, at the panel's real 800x480 RGB888 geometry:
 *  - CPU bandwidth to PSRAM (memset / memcpy) and cache-msync cost
 *  - PPA fill throughput by block size, serial and queued (peak)
 *  - PPA SRM rect-copy throughput (PSRAM->PSRAM, SRAM->PSRAM tile)
 *  - PPA blend throughput: ARGB8888 fg over RGB888 bg -> RGB888 out
 *    (the full-screen layer cost) and A8 fg (the glyph path)
 *  - Tiny-op scheduling overhead (many small ops vs one big op)
 *  - The PPA numbers again with DSI scanout running (bandwidth contention)
 *
 * Run twice from app_main: once before display_start() (no scanout) and
 * once after (scanout running, render loop gated). Screen content is
 * untouched: everything renders into private bench buffers.
 */
#pragma once

/* Run the benchmark suite. Pass true when DSI scanout is streaming. */
void bench_run(bool scanout_running);
