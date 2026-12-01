#include "bench.h"

#include <string.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "driver/ppa.h"

#include "display_config.h"

static const char *TAG = "bench";

#define W               DISPLAY_H_RES
#define H               DISPLAY_V_RES
#define RGB_BYTES       DISPLAY_FB_BYTES
#define ARGB_BYTES      ((size_t)W * H * 4)

#define TILE_W          256
#define TILE_H          256

static ppa_client_handle_t s_fill, s_srm, s_blend;
static SemaphoreHandle_t s_done;
static void *b_bg;      /* PSRAM RGB888 800x480 - PPA target / CPU bench src */
static void *b_out;     /* PSRAM RGB888 800x480 - PPA output / CPU bench dst */
static void *b_fg;      /* PSRAM ARGB8888 800x480 - blend foreground layer */
static void *a8_tile;   /* PSRAM A8 256x256 - glyph-atlas shape */
static void *sram_tile; /* internal SRAM ARGB8888 256x256 - SRM source tile */

/* --------------------------------------------------------------------------- */
static bool IRAM_ATTR ppa_done(ppa_client_handle_t client, ppa_event_data_t *e, void *u)
{
    BaseType_t hpw = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &hpw);
    return hpw == pdTRUE;
}

static void bench_init(void)
{
    size_t align = 0;
    ESP_ERROR_CHECK(esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &align));

    b_bg  = heap_caps_aligned_alloc(align, RGB_BYTES, MALLOC_CAP_SPIRAM);
    b_out = heap_caps_aligned_alloc(align, RGB_BYTES, MALLOC_CAP_SPIRAM);
    b_fg  = heap_caps_aligned_alloc(align, ARGB_BYTES, MALLOC_CAP_SPIRAM);
    a8_tile = heap_caps_aligned_alloc(align, (size_t)TILE_W * TILE_H, MALLOC_CAP_SPIRAM);
    sram_tile = heap_caps_aligned_alloc(align, (size_t)TILE_W * TILE_H * 4,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(b_bg && b_out && b_fg && a8_tile && sram_tile ? ESP_OK : ESP_ERR_NO_MEM);
    memset(b_fg, 0xFF, ARGB_BYTES); /* opaque fg */
    memset(a8_tile, 0x80, TILE_W * TILE_H);

    s_done = xSemaphoreCreateCounting(256, 0);
    ppa_client_config_t cfg = { .oper_type = PPA_OPERATION_FILL, .max_pending_trans_num = 64 };
    ESP_ERROR_CHECK(ppa_register_client(&cfg, &s_fill));
    cfg.oper_type = PPA_OPERATION_SRM;
    ESP_ERROR_CHECK(ppa_register_client(&cfg, &s_srm));
    cfg.oper_type = PPA_OPERATION_BLEND;
    ESP_ERROR_CHECK(ppa_register_client(&cfg, &s_blend));
    ppa_event_callbacks_t cbs = { .on_trans_done = ppa_done };
    ESP_ERROR_CHECK(ppa_client_register_event_callbacks(s_fill, &cbs));
    ESP_ERROR_CHECK(ppa_client_register_event_callbacks(s_srm, &cbs));
    ESP_ERROR_CHECK(ppa_client_register_event_callbacks(s_blend, &cbs));
}

/* report helper: n ops, bytes written per op, total traffic per op */
static void report(const char *name, int n, long wr_bytes, long all_bytes, int64_t us)
{
    ESP_LOGI(TAG, "%-36s %4d ops %8.2f ms/op | write %7.1f MB/s  bus %7.1f MB/s",
             name, n, (double)us / n / 1000.0,
             (double)n * wr_bytes / us, (double)n * all_bytes / us);
}

/* ------------------------------------------------------------------ ops ---- */
static void op_fill(int w, int h, int x, int y)
{
    ppa_fill_oper_config_t c = {
        .out = { .buffer = b_bg, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                 .block_offset_x = x, .block_offset_y = y,
                 .fill_cm = PPA_FILL_COLOR_MODE_RGB888 },
        .fill_block_w = w, .fill_block_h = h,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    c.fill_argb_color = (color_pixel_argb8888_data_t){ .a = 255, .r = 64, .g = 128, .b = 192 };
    ESP_ERROR_CHECK(ppa_do_fill(s_fill, &c));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

static void op_srm(const void *src, int w, int h, int x, int y)
{
    ppa_srm_oper_config_t c = {
        .in = { .buffer = src, .pic_w = w, .pic_h = h, .block_w = w, .block_h = h,
                .block_offset_x = 0, .block_offset_y = 0,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
        .out = { .buffer = b_out, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                 .block_offset_x = x, .block_offset_y = y,
                 .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
        .scale_x = 1.0f, .scale_y = 1.0f, .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ESP_ERROR_CHECK(ppa_do_scale_rotate_mirror(s_srm, &c));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

static void op_srm_sram(void)
{
    ppa_srm_oper_config_t c = {
        .in = { .buffer = sram_tile, .pic_w = TILE_W, .pic_h = TILE_H,
                .block_w = TILE_W, .block_h = TILE_H, .block_offset_x = 0, .block_offset_y = 0,
                .srm_cm = PPA_SRM_COLOR_MODE_ARGB8888 },
        .out = { .buffer = b_out, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                 .block_offset_x = 0, .block_offset_y = 0,
                 .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
        .scale_x = 1.0f, .scale_y = 1.0f, .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ESP_ERROR_CHECK(ppa_do_scale_rotate_mirror(s_srm, &c));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

static void op_blend(int w, int h, int x, int y)
{
    ppa_blend_oper_config_t c = {
        .in_bg = { .buffer = b_bg, .pic_w = W, .pic_h = H, .block_w = w, .block_h = h,
                   .block_offset_x = x, .block_offset_y = y,
                   .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .in_fg = { .buffer = b_fg, .pic_w = W, .pic_h = H, .block_w = w, .block_h = h,
                   .block_offset_x = x, .block_offset_y = y,
                   .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888 },
        .out = { .buffer = b_out, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                 .block_offset_x = x, .block_offset_y = y,
                 .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ESP_ERROR_CHECK(ppa_do_blend(s_blend, &c));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

static void op_blend_a8(int w, int h, int x, int y)
{
    ppa_blend_oper_config_t c = {
        .in_bg = { .buffer = b_bg, .pic_w = W, .pic_h = H, .block_w = w, .block_h = h,
                   .block_offset_x = x, .block_offset_y = y,
                   .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .in_fg = { .buffer = a8_tile, .pic_w = TILE_W, .pic_h = TILE_H,
                   .block_w = w, .block_h = h, .block_offset_x = 0, .block_offset_y = 0,
                   .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
        .fg_fix_rgb_val = { .r = 255, .g = 255, .b = 255 },
        .out = { .buffer = b_out, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                 .block_offset_x = x, .block_offset_y = y,
                 .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ESP_ERROR_CHECK(ppa_do_blend(s_blend, &c));
    xSemaphoreTake(s_done, portMAX_DELAY);
}

/* ------------------------------------------------------------- metrics ---- */
static const struct { int w, h; } sizes[] = {
    { 800, 480 }, { 400, 240 }, { 128, 128 }, { 64, 64 },
};

static void bench_fill(void)
{
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        long px = (long)sizes[s].w * sizes[s].h;
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 20; i++) {
            op_fill(sizes[s].w, sizes[s].h, 0, 0);
        }
        report("PPA fill (serial)", 20, px * 3, px * 3, esp_timer_get_time() - t0);
    }
    /* queued peak: no wait between submissions */
    long px = (long)W * H;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 32; i++) {
        ppa_fill_oper_config_t c = {
            .out = { .buffer = b_bg, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                     .fill_cm = PPA_FILL_COLOR_MODE_RGB888 },
            .fill_block_w = W, .fill_block_h = H,
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
        };
        c.fill_argb_color = (color_pixel_argb8888_data_t){ .a = 255, .r = 0, .g = 0, .b = 0 };
        ESP_ERROR_CHECK(ppa_do_fill(s_fill, &c));
    }
    for (int i = 0; i < 32; i++) {
        xSemaphoreTake(s_done, portMAX_DELAY);
    }
    report("PPA fill (queued, peak)", 32, px * 3, px * 3, esp_timer_get_time() - t0);

    /* tiny-op overhead: 16x16 fills, serial */
    int64_t t1 = esp_timer_get_time();
    for (int i = 0; i < 200; i++) {
        op_fill(16, 16, (i % 40) * 16, (i / 40) * 16);
    }
    report("PPA fill 16x16 (overhead)", 200, 256 * 3, 256 * 3, esp_timer_get_time() - t1);
}

static void bench_srm(void)
{
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        long px = (long)sizes[s].w * sizes[s].h;
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 20; i++) {
            op_srm(b_bg, sizes[s].w, sizes[s].h, 0, 0);
        }
        report("PPA SRM copy PSRAM->PSRAM", 20, px * 3, px * 6, esp_timer_get_time() - t0);
    }
    /* internal-SRAM tile (the design-doc texture path) */
    long tpx = (long)TILE_W * TILE_H;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 50; i++) {
        op_srm_sram();
    }
    report("PPA SRM ARGB SRAM->RGB888", 50, tpx * 3, tpx * 7, esp_timer_get_time() - t0);
}

static void bench_blend(void)
{
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        long px = (long)sizes[s].w * sizes[s].h;
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 20; i++) {
            op_blend(sizes[s].w, sizes[s].h, 0, 0);
        }
        report("PPA blend ARGB/RGB->RGB", 20, px * 3, px * 10, esp_timer_get_time() - t0);
    }
    /* A8 foreground = the text/glyph path (doc section 11) */
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        if (sizes[s].w > TILE_W) {
            continue;
        }
        long px = (long)sizes[s].w * sizes[s].h;
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 20; i++) {
            op_blend_a8(sizes[s].w, sizes[s].h, 0, 0);
        }
        report("PPA blend A8/RGB->RGB (glyph)", 20, px * 3, px * 7, esp_timer_get_time() - t0);
    }
    /* full-screen blend queued (peak) */
    long px = (long)W * H;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 16; i++) {
        ppa_blend_oper_config_t c = {
            .in_bg = { .buffer = b_bg, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .in_fg = { .buffer = b_fg, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888 },
            .out = { .buffer = b_out, .buffer_size = RGB_BYTES, .pic_w = W, .pic_h = H,
                     .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
        };
        ESP_ERROR_CHECK(ppa_do_blend(s_blend, &c));
    }
    for (int i = 0; i < 16; i++) {
        xSemaphoreTake(s_done, portMAX_DELAY);
    }
    report("PPA blend FS (queued, peak)", 16, px * 3, px * 10, esp_timer_get_time() - t0);
}

static void bench_cpu(void)
{
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 5; i++) {
        memset(b_out, (int)i, RGB_BYTES);
    }
    report("CPU memset PSRAM", 5, RGB_BYTES, RGB_BYTES, esp_timer_get_time() - t0);

    t0 = esp_timer_get_time();
    for (int i = 0; i < 5; i++) {
        memcpy(b_out, b_bg, RGB_BYTES);
    }
    report("CPU memcpy PSRAM->PSRAM", 5, RGB_BYTES, RGB_BYTES * 2, esp_timer_get_time() - t0);

    t0 = esp_timer_get_time();
    for (int i = 0; i < 5; i++) {
        ESP_ERROR_CHECK(esp_cache_msync(b_out, RGB_BYTES,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                                        ESP_CACHE_MSYNC_FLAG_UNALIGNED));
    }
    report("CPU msync C2M 1.15 MB", 5, 0, 0, esp_timer_get_time() - t0);
}

/* ---------------------------------------------------------------------- */
void bench_run(bool scanout_running)
{
    static bool inited = false;
    if (!inited) {
        bench_init();
        inited = true;
    }
    size_t align = 0;
    ESP_ERROR_CHECK(esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &align));

    ESP_LOGI(TAG, "=== bench: scanout %s ===",
             scanout_running ? "RUNNING (contention)" : "off (idle bus)");
    ESP_LOGI(TAG, "PSRAM total %u MB free %u KB | internal free %u KB | cacheline %u B",
             (unsigned)(heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >> 20),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
             (unsigned)align);

    bench_cpu();
    bench_fill();
    bench_srm();
    bench_blend();
}
