/* OV5647 camera pipeline (see cam.h). */

#include "cam.h"

#include <string.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "sdkconfig.h"

#include "driver/isp.h"
#include "driver/isp_color.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_csi.h"
#include "esp_cam_sensor.h"
#include "esp_sccb_intf.h"
#include "esp_sccb_i2c.h"
#include "ov5647.h"

#include "panel.h"
#include "lp_link.h"
#include "lp_periph.h"
#include "motion.h"
#include "motion_ppa.h"
#include "face_dl.h"
#include "face_ppa.h"
#include "face_task.h"
#include "head.h"
#include "settings.h"
#include "app.h"
#include "screens/camera.h"

static const char *TAG = "cam";

#if CONFIG_P4_DEBUG_DIAG
/* Temporary diagnostics (definition further down). */
static void cam_diag_tick(void *arg);
#endif

/* Sensor mode: 800x640 RAW8 @50 fps, 2 lanes, 24 MHz module clock. */
#define CAM_FORMAT_NAME  "MIPI_2lane_24Minput_RAW8_800x640_50fps"
#define CAM_W            800
#define CAM_H            640
#define CAM_BYTES        ((size_t)CAM_W * CAM_H * 3)
#define CAM_LANE_MBPS    200

/* 100 kHz SCCB, same bus the panel/touch use. */
#define CAM_SCCB_HZ      (100 * 1000)

#define CAM_NBUF         3
#define CAM_ALIGN        64

/* Temporary: slack after every PSRAM frame buffer so a DMA overrun lands in
 * our own padding instead of the neighbouring heap block. */
#define CAM_GUARD        ((size_t)64 * 1024)

/* Preview: 800x640 is 5:4, the well is 16:9 - centre-crop to 800x450
 * (exact 5:3 ratio to 480x270) and sample nearest-neighbour. */
#define PREVIEW_W        UI_CAMERA_PREVIEW_W
#define PREVIEW_H        UI_CAMERA_PREVIEW_H
#define PREVIEW_BYTES    ((size_t)PREVIEW_W * PREVIEW_H * 3)

/* Cap the CPU scaling/UI refresh at ~15 fps; the sensor keeps streaming at
 * its own rate, extra frames are dropped without touching the CPU. */
#define CAM_PUSH_MIN_US  66000

static esp_cam_ctlr_handle_t s_cam;
static isp_proc_handle_t s_isp;

static uint8_t *s_cap[CAM_NBUF];
static esp_cam_ctlr_trans_t s_trans[CAM_NBUF];
static QueueHandle_t s_done_q;
static volatile uint32_t s_csi_errors;

static uint8_t *s_prev[2];
static int s_wr;
static const uint8_t *s_shown;

/* Published preview descriptor (seqlock; see cam_latest_frame). */
static cam_frame_t s_frame;
static volatile uint32_t s_frame_seq;

/* Counters for cam_get_state(). */
static volatile uint32_t s_capture_fps;
static volatile uint32_t s_preview_fps;

static uint16_t s_xmap[PREVIEW_W];
static uint16_t s_ymap[PREVIEW_H];

/* PPA GRAY8 motion feed; false when it could not be initialised. */
static bool s_motion_hw;

/* Optional full-resolution frame consumer (RTSP H.264). Throttled so the
 * capture task is not slowed to the streamer's rate. */
static cam_stream_cb_t s_stream_cb;
static int64_t s_stream_last_us;
#define CAM_STREAM_MIN_US (1000000 / CONFIG_P4_RTSP_FPS)

/* Preview transform requests, written by the UI task and picked up by the
 * camera task between frames (the maps are only touched there). Mirror /
 * flip live in this CPU scaler so the sensor keeps its native Bayer phase
 * and the ISP GBRG order stays correct. Zoom is a percentage: 100 shows
 * the whole 16:9 centre crop, 400 shows a quarter-width crop. */
static volatile int s_mirror_req;
static volatile int s_flip_req;
static volatile int s_zoom_req = UI_CAMERA_ZOOM_DEFAULT;
static volatile uint32_t s_view_ver;
static uint32_t s_view_seen;
static int s_mirror;
static int s_flip;

/* ISP colour state, applied by the UI task. Neutral values leave the
 * image untouched; the module is enabled on the first change. */
static volatile int s_brightness = UI_CAMERA_BRIGHTNESS_DEFAULT;
static volatile int s_contrast = UI_CAMERA_CONTRAST_DEFAULT;
static volatile int s_saturation = UI_CAMERA_SATURATION_DEFAULT;
static bool s_color_enabled;

/* Requested sensor state, mirrored for cam_get_state(). */
static volatile bool s_auto_exp = true;
static volatile int s_exposure = UI_CAMERA_EXPOSURE_DEFAULT;
static volatile bool s_testpat;

/* ------------------------------------------------------------ callbacks -- */

static int IRAM_ATTR buf_index(const void *p)
{
    for (int i = 0; i < CAM_NBUF; i++) {
        if (p == s_cap[i]) {
            return i;
        }
    }
    return -1;
}

/* DMA finished a frame (cache was invalidated by the driver already).
 * Queue the index for the frame task; DMA is already running on the next
 * queued buffer, so this never stalls the stream. */
static bool IRAM_ATTR cb_trans_finished(esp_cam_ctlr_handle_t handle,
                                        esp_cam_ctlr_trans_t *trans,
                                        void *user_data)
{
    (void)handle;
    (void)user_data;
    BaseType_t woken = pdFALSE;
    int idx = buf_index(trans->buffer);
    if (idx >= 0) {
        uint8_t v = (uint8_t)idx;
        xQueueSendFromISR(s_done_q, &v, &woken);
    }
    return woken == pdTRUE;
}

static bool IRAM_ATTR cb_error(esp_cam_ctlr_handle_t handle,
                               const esp_cam_ctlr_error_event_data_t *edata,
                               void *user_data)
{
    (void)handle;
    (void)edata;
    (void)user_data;
    s_csi_errors++;
    return false;
}

/* -------------------------------------------------------------- scaling -- */

static void build_maps(void)
{
    const int zoom = s_zoom_req;
    int crop_w = (CAM_W * 100 + zoom / 2) / zoom;
    if (crop_w > CAM_W) {
        crop_w = CAM_W;
    } else if (crop_w < 32) {
        crop_w = 32;
    }

    /* Keep the preview aspect ratio: 800x640 is 5:4, the well is 16:9. */
    int crop_h = (crop_w * PREVIEW_H + PREVIEW_W / 2) / PREVIEW_W;
    if (crop_h > CAM_H) {
        crop_h = CAM_H;
    } else if (crop_h < 18) {
        crop_h = 18;
    }

    const int x0 = (CAM_W - crop_w) / 2;
    const int y0 = (CAM_H - crop_h) / 2;

    for (int x = 0; x < PREVIEW_W; x++) {
        s_xmap[x] = (uint16_t)(x0 + (int32_t)x * crop_w / PREVIEW_W);
    }
    for (int y = 0; y < PREVIEW_H; y++) {
        s_ymap[y] = (uint16_t)(y0 + (int32_t)y * crop_h / PREVIEW_H);
    }
}

/* Centre crop (zoom) + optional mirror/flip, RGB888 (B,G,R in memory)
 * -> 480x270, nearest neighbour. */
static void scale_frame(const uint8_t *src, uint8_t *dst)
{
    for (int y = 0; y < PREVIEW_H; y++) {
        const int my = s_flip ? PREVIEW_H - 1 - y : y;
        const uint8_t *srow = src + (size_t)s_ymap[my] * CAM_W * 3;
        uint8_t *drow = dst + (size_t)y * PREVIEW_W * 3;

        for (int x = 0; x < PREVIEW_W; x++) {
            const int mx = s_mirror ? PREVIEW_W - 1 - x : x;
            const uint8_t *p = srow + (size_t)s_xmap[mx] * 3;
            drow[0] = p[0];
            drow[1] = p[1];
            drow[2] = p[2];
            drow += 3;
        }
    }
}

/* ----------------------------------------------------------- frame task -- */

static void cam_task(void *arg)
{
    (void)arg;
    uint32_t frames = 0;
    uint32_t pushed = 0;
    int64_t last_push = 0;
    int64_t last_report = esp_timer_get_time();
#if CONFIG_P4_DEBUG_DIAG
    bool motion_was = false;
#endif

    for (;;) {
        uint8_t idx;
        if (xQueueReceive(s_done_q, &idx, pdMS_TO_TICKS(1000)) != pdTRUE) {
            ESP_LOGW(TAG, "no frame for 1 s (csi errors: %u)",
                     (unsigned)s_csi_errors);
            last_report = esp_timer_get_time();
            frames = pushed = 0;
            continue;
        }

        frames++;
        static bool first_frame = true;
        if (first_frame) {
            first_frame = false;
            ESP_LOGI(TAG, "first capture frame, %dx%d RGB888", CAM_W, CAM_H);
            cam_heap_check("first frame");
        }
        const int64_t now = esp_timer_get_time();

        /* Motion detection runs on every capture frame, even when the
         * Camera screen is not visible; the module throttles itself to
         * ~10 Hz. The PPA reduces the visible 16:9 block straight to a
         * GRAY8 grid, so the CPU only differences 1400 bytes. If the PPA
         * path is unavailable it falls back to the scalar RGB grid.
         *
         * While the head moves, the whole view shifts: pause the detector
         * (the face search keeps the frozen box) and skip the downscale,
         * then re-prime on the first frame after the settle window. */
        const uint32_t now_ms = (uint32_t)(now / 1000);
        if (head_busy()) {
            if (!motion_paused()) {
                motion_pause(now_ms);
            }
        } else {
            if (motion_paused()) {
                motion_resume(now_ms);
            }
            if (s_motion_hw) {
                if (!motion_ppa_feed(s_cap[idx], CAM_W, CAM_H, now_ms) &&
                    !motion_ppa_ok()) {
                    ESP_LOGW(TAG, "motion: falling back to the CPU path");
                    s_motion_hw = false;
                }
            } else {
                motion_feed(s_cap[idx], CAM_W, CAM_H, now_ms);
            }
        }

        /* Pick up a preview transform change between two frames so the
         * maps are never rewritten while scale_frame() walks them. */
        const uint32_t ver = s_view_ver;
        if (ver != s_view_seen) {
            s_view_seen = ver;
            s_mirror = s_mirror_req;
            s_flip = s_flip_req;
            build_maps();
        }

        if (strcmp(ui_screen_current(), "camera") == 0 &&
            now - last_push >= CAM_PUSH_MIN_US) {
            const int out = s_wr;
            scale_frame(s_cap[idx], s_prev[out]);
            s_wr ^= 1;

            /* publish the descriptor for cam_pump() and cam_latest_frame() */
            s_frame_seq++;
            __sync_synchronize();
            s_frame.data = s_prev[out];
            s_frame.w = PREVIEW_W;
            s_frame.h = PREVIEW_H;
            s_frame.timestamp_ms = (uint32_t)(now / 1000);
            __sync_synchronize();
            s_frame_seq++;

            last_push = now;
            pushed++;
        }

        /* Face detector ROI: crop/scale the pending request from this
         * capture while the buffer is still ours. Cheap when idle. */
        face_ppa_service(s_cap[idx]);

        /* Optional full-resolution consumer (RTSP H.264): still inside the
         * capture window, throttled to CONFIG_P4_RTSP_FPS. */
        if (s_stream_cb != NULL && now - s_stream_last_us >= CAM_STREAM_MIN_US) {
            s_stream_last_us = now;
            s_stream_cb(s_cap[idx], CAM_W, CAM_H, now_ms);
        }

        /* Hand the buffer back to the CSI driver. */
        esp_cam_ctlr_receive(s_cam, &s_trans[idx], portMAX_DELAY);

        if (now - last_report >= 1000000) {
            s_capture_fps = frames;
            s_preview_fps = pushed;

#if CONFIG_P4_DEBUG_DIAG
            /* Report motion transitions (with coordinates) so the serial
             * console doubles as a detection monitor. */
            motion_status_t ms = motion_status();
            if (ms.active != motion_was) {
                motion_was = ms.active;
                if (ms.active) {
                    ESP_LOGI(TAG,
                             "motion: %d cells, box %d,%d %dx%d "
                             "(grid %dx%d)",
                             ms.cells, ms.bbox_x, ms.bbox_y,
                             ms.bbox_w, ms.bbox_h,
                             ms.grid_w, ms.grid_h);
                } else {
                    ESP_LOGI(TAG, "motion: idle");
                }
            }

            /* Face/head state doubles as the tracking monitor: motion ->
             * search -> lock, with the head angles the controller holds. */
            face_state_t fs;
            face_track_state(now_ms, &fs);
            head_state_t hs;
            head_state(&hs);
            ESP_LOGI(TAG,
                     "face %s box %d,%d %dx%d score %d misses %d | "
                     "head %s pan %.1f tilt %.1f",
                     fs.locked ? "lock" : (fs.face ? "track" : "idle"),
                     fs.box.x, fs.box.y, fs.box.w, fs.box.h, fs.score,
                     fs.misses, hs.busy ? "busy" : "still", hs.pan,
                     hs.tilt);

            if (lp_link_running()) {
                volatile lp_periph_shared_t *sh = lp_periph_shared();
                ESP_LOGI(TAG,
                         "capture %u fps, preview %u fps, csi err %u, "
                         "exp %u/16 gain %u/16 avg %u aec %02x%s, "
                         "motion %s %d cells (thr %d noise %d max %d)",
                         (unsigned)frames, (unsigned)pushed,
                         (unsigned)s_csi_errors,
                         (unsigned)sh->cam_exp, (unsigned)sh->cam_gain,
                         (unsigned)sh->cam_avg, (unsigned)sh->cam_aec,
                         sh->cam_manual ? " manual" : " auto",
                         ms.active ? "on" : "idle", ms.cells,
                         ms.threshold, ms.noise, ms.max_delta);
            } else {
                ESP_LOGI(TAG,
                         "capture %u fps, preview %u fps, csi err %u, "
                         "motion %s %d cells",
                         (unsigned)frames, (unsigned)pushed,
                         (unsigned)s_csi_errors,
                         ms.active ? "on" : "idle", ms.cells);
            }
#endif /* CONFIG_P4_DEBUG_DIAG */
            frames = pushed = 0;
            last_report = now;
        }
    }
}

/* ---------------------------------------------------------------- entry -- */

static bool select_format(esp_cam_sensor_device_t *dev,
                          const esp_cam_sensor_format_t **out)
{
    esp_cam_sensor_format_array_t arr = { 0 };
    esp_err_t err = esp_cam_sensor_query_format(dev, &arr);
    if (err != ESP_OK || arr.count == 0) {
        ESP_LOGE(TAG, "query formats failed (0x%x)", err);
        return false;
    }

    for (int i = 0; i < arr.count; i++) {
        ESP_LOGI(TAG, "fmt[%d] %s %ux%u", i, arr.format_array[i].name,
                 arr.format_array[i].width, arr.format_array[i].height);
        if (strcmp(arr.format_array[i].name, CAM_FORMAT_NAME) == 0) {
            *out = &arr.format_array[i];
        }
    }
    if (*out == NULL) {
        ESP_LOGE(TAG, "format %s not available", CAM_FORMAT_NAME);
        return false;
    }
    return true;
}

esp_err_t cam_start(void)
{
    esp_err_t err;

    cam_heap_check("cam_start begin");
    /* Load the face models before the sensor streams: the one-off load is
     * heavy (allocates the tensor arena, builds the graph) and must not run
     * while CSI/ISP/PPA are already pushing frames through the same PSRAM.
     * Non-fatal: the camera pipeline keeps working without the detector. */
    if (face_dl_load() != 0) {
        ESP_LOGW(TAG, "face detector unavailable, tracking disabled");
    }
    cam_heap_check("after face load");

    /* Start from the persisted camera state. The UI re-sends the values
     * through the LP mailbox once it owns the sensor bus; the preview
     * transform and the first scaled frame must already match, so mirror
     * (on by default), flip and zoom are taken here as well. */
    const settings_t *set = settings_get();
    s_auto_exp = set->auto_exposure != 0;
    s_exposure = set->exposure;
    s_brightness = set->brightness;
    s_contrast = set->contrast;
    s_saturation = set->saturation;
    s_zoom_req = set->zoom;
    s_mirror_req = set->mirror ? 1 : 0;
    s_flip_req = set->flip ? 1 : 0;
    s_mirror = s_mirror_req;
    s_flip = s_flip_req;
    s_testpat = set->test_pattern != 0;

    /* ---- sensor: detect + configure + start streaming over HP I2C ---- */
    sccb_i2c_config_t sccb_cfg = {
        .scl_speed_hz = CAM_SCCB_HZ,
        .device_address = OV5647_SCCB_ADDR,
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    };
    esp_sccb_io_handle_t sccb = NULL;
    err = sccb_new_i2c_io(panel_i2c_bus(), &sccb_cfg, &sccb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sccb init failed (0x%x)", err);
        return err;
    }

    esp_cam_sensor_config_t cfg = {
        .sccb_handle = sccb,
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .sensor_port = ESP_CAM_SENSOR_MIPI_CSI,
    };
    esp_cam_sensor_device_t *dev = ov5647_detect(&cfg);
    if (dev == NULL) {
        ESP_LOGE(TAG, "no OV5647 on the CSI connector");
        esp_sccb_del_i2c_io(sccb);
        return ESP_ERR_NOT_FOUND;
    }

    const esp_cam_sensor_format_t *fmt = NULL;
    if (!select_format(dev, &fmt)) {
        esp_sccb_del_i2c_io(sccb);
        return ESP_ERR_NOT_SUPPORTED;
    }
    err = esp_cam_sensor_set_format(dev, fmt);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set format failed (0x%x)", err);
        esp_sccb_del_i2c_io(sccb);
        return err;
    }
    int enable = 1;
    err = esp_cam_sensor_ioctl(dev, ESP_CAM_SENSOR_IOC_S_STREAM, &enable);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "stream on failed (0x%x)", err);
        esp_sccb_del_i2c_io(sccb);
        return err;
    }
    ESP_LOGI(TAG, "OV5647 streaming %s", fmt->name);

    /* The register tables are programmed and the sensor runs on its own;
     * release the SCCB device so panel_lp_start() can delete the HP bus. */
    esp_sccb_del_i2c_io(sccb);

    /* ---- buffers ---- */
    s_done_q = xQueueCreate(CAM_NBUF, sizeof(uint8_t));
    if (s_done_q == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < CAM_NBUF; i++) {
        s_cap[i] = heap_caps_aligned_calloc(CAM_ALIGN, 1, CAM_BYTES + CAM_GUARD,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_cap[i] == NULL) {
            ESP_LOGE(TAG, "no PSRAM for capture buffer %d", i);
            return ESP_ERR_NO_MEM;
        }
    }
    for (int i = 0; i < 2; i++) {
        s_prev[i] = heap_caps_aligned_calloc(CAM_ALIGN, 1,
                                             PREVIEW_BYTES + CAM_GUARD,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_prev[i] == NULL) {
            ESP_LOGE(TAG, "no PSRAM for preview buffer %d", i);
            return ESP_ERR_NO_MEM;
        }
    }
#if CONFIG_P4_DEBUG_DIAG
    ESP_LOGW(TAG, "diag: cap %p %p %p prev %p %p", (void *)s_cap[0],
             (void *)s_cap[1], (void *)s_cap[2], (void *)s_prev[0],
             (void *)s_prev[1]);
#endif
    cam_heap_check("after buffers");

    /* ---- CSI receiver ---- */
    esp_cam_ctlr_csi_config_t csi_cfg = {
        .ctlr_id = 0,
        .h_res = CAM_W,
        .v_res = CAM_H,
        .lane_bit_rate_mbps = CAM_LANE_MBPS,
        .input_data_color_type = CAM_CTLR_COLOR_RAW8,
        .output_data_color_type = CAM_CTLR_COLOR_RAW8,
        /* The bridge cannot convert RAW8, it just forwards what the ISP
         * produces, and the driver sizes the frame, the DMA transfer and
         * the backup buffer from the bit depth. Tell it 24 bpp (RGB888 in
         * memory) or it only moves a third of each frame and the ISP data
         * runs past the end of the buffer. */
        .data_type = {
            .bits_per_pixel = 24,
            .data_type_min = 0x12, /* embedded data .. RAW12, as the driver */
            .data_type_max = 0x2f, /* does for the color-type path */
        },
        .data_lane_num = 2,
        .byte_swap_en = false,
        .queue_items = CAM_NBUF,
    };
    err = esp_cam_new_csi_ctlr(&csi_cfg, &s_cam);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "csi init failed (0x%x)", err);
        return err;
    }

    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_trans_finished = cb_trans_finished,
        .on_error = cb_error,
    };
    err = esp_cam_ctlr_register_event_callbacks(s_cam, &cbs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "csi callbacks failed (0x%x)", err);
        return err;
    }
    err = esp_cam_ctlr_enable(s_cam);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "csi enable failed (0x%x)", err);
        return err;
    }

    /* ---- ISP: RAW8 Bayer -> RGB888 (B,G,R in memory, matches LVGL) ---- */
    esp_isp_processor_cfg_t isp_cfg = {
        .clk_hz = 80 * 1000 * 1000,
        .input_data_source = ISP_INPUT_DATA_SOURCE_CSI,
        .input_data_color_type = ISP_COLOR_RAW8,
        .output_data_color_type = ISP_COLOR_RGB888,
        .has_line_start_packet = false,
        .has_line_end_packet = false,
        .h_res = CAM_W,
        .v_res = CAM_H,
        .bayer_order = COLOR_RAW_ELEMENT_ORDER_GBRG,
    };
    err = esp_isp_new_processor(&isp_cfg, &s_isp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "isp init failed (0x%x)", err);
        return err;
    }
    err = esp_isp_enable(s_isp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "isp enable failed (0x%x)", err);
        return err;
    }

    /* ---- start: first frame goes to the driver's backup buffer, then
     * the three queued capture buffers rotate through the DMA ---- */
    err = esp_cam_ctlr_start(s_cam);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "csi start failed (0x%x)", err);
        return err;
    }
    for (int i = 0; i < CAM_NBUF; i++) {
        memset(&s_trans[i], 0, sizeof(s_trans[i]));
        s_trans[i].buffer = s_cap[i];
        s_trans[i].buflen = CAM_BYTES;
        err = esp_cam_ctlr_receive(s_cam, &s_trans[i], portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "csi receive %d failed (0x%x)", i, err);
            return err;
        }
    }

    build_maps();

    /* PPA motion feed: if it fails, the task falls back to the scalar
     * RGB grid automatically. */
    s_motion_hw = (motion_ppa_init() == ESP_OK);
    cam_heap_check("after motion ppa");

    /* Camera pipeline (capture -> motion -> face) lives on core 1; core 0
     * stays for display/LVGL so frame work never fights the refresh. Vision
     * outranks streaming/network inside core 1. */
    if (xTaskCreatePinnedToCore(cam_task, "cam", 4096, NULL, 5, NULL, 1) !=
        pdPASS) {
        ESP_LOGE(TAG, "camera task create failed");
        return ESP_ERR_NO_MEM;
    }
    cam_heap_check("after cam task");

    /* Face tracking: own task, PPA ROI scaler, esp-dl model. Non-fatal:
     * the preview and the motion detector keep working without it. */
    const int view_w = MOTION_GRID_W * 16; /* 800: the motion view */
    const int view_h = MOTION_GRID_H * 16; /* 448 */
    esp_err_t ferr = face_task_start(CAM_W, CAM_H, view_w, view_h);
    if (ferr != ESP_OK) {
        ESP_LOGW(TAG, "face tracking unavailable (0x%x)", ferr);
    }

    ESP_LOGI(TAG, "pipeline up: %dx%d RAW8 -> %dx%d RGB888, view %dx%d",
             CAM_W, CAM_H, PREVIEW_W, PREVIEW_H, view_w, view_h);
    cam_heap_check("end of cam_start");
    cam_isp_probe("end of cam_start");

#if CONFIG_P4_DEBUG_DIAG
    /* Temporary diagnostics. */
    const esp_timer_create_args_t diag_args = {
        .callback = cam_diag_tick,
        .name = "camdiag",
    };
    esp_timer_handle_t diag = NULL;
    if (esp_timer_create(&diag_args, &diag) == ESP_OK) {
        esp_timer_start_periodic(diag, 2000000);
    }
#endif
    return ESP_OK;
}

/* Temporary diagnostics for the ISP handle corruption. */
void cam_isp_probe(const char *where)
{
#if CONFIG_P4_DEBUG_DIAG
    uint32_t hw = 0;
    if (s_isp != NULL) {
        memcpy(&hw, (const uint8_t *)s_isp + 8, sizeof(hw));
    }
    ESP_LOGW(TAG, "ISP probe %s: handle %p hw %08x", where, (void *)s_isp,
             (unsigned)hw);
#else
    (void)where;
#endif
}

void cam_heap_check(const char *where)
{
#if CONFIG_P4_DEBUG_DIAG
    const bool ok = heap_caps_check_integrity_all(true);
    ESP_LOGW(TAG, "heap %s: %s", where, ok ? "ok" : "CORRUPT");
#else
    (void)where;
#endif
}

#if CONFIG_P4_DEBUG_DIAG
/* Temporary: periodic task-state heartbeat for the camera/UI stall. */
static void cam_diag_tick(void *arg)
{
    static const char *const names[] = { "cam", "lvgl", "render", "touch",
                                         "face" };
    char line[96];
    int n = 0;
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        TaskHandle_t h = xTaskGetHandle(names[i]);
        n += snprintf(line + n, sizeof(line) - (size_t)n, "%s=%d ", names[i],
                      h != NULL ? (int)eTaskGetState(h) : -1);
    }
    ESP_LOGW(TAG, "diag: %s", line);
}
#endif

void cam_pump(void)
{
    cam_frame_t f;
    if (strcmp(ui_screen_current(), "camera") != 0) {
        /* Force a re-push when the screen comes back, even if the same
         * double-buffer slot is still the newest one. */
        s_shown = NULL;
        return;
    }
    if (!cam_latest_frame(&f)) {
        return;
    }
    if (f.data == s_shown) {
        return;
    }
    s_shown = f.data;
    ui_camera_frame(f.data, f.w, f.h);
}

bool cam_latest_frame(cam_frame_t *out)
{
    if (out == NULL) {
        return false;
    }

    cam_frame_t f;
    uint32_t s1;
    for (;;) {
        s1 = s_frame_seq;
        if (s1 & 1u) {
            continue; /* publisher in progress */
        }
        f = s_frame;
        __sync_synchronize();
        if (s_frame_seq == s1) {
            break;
        }
    }
    f.seq = s1 / 2;
    if (f.data == NULL) {
        return false;
    }
    *out = f;
    return true;
}

void cam_set_stream_cb(cam_stream_cb_t cb)
{
    s_stream_cb = cb;
    s_stream_last_us = 0;
}

void cam_get_state(cam_state_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->running = (s_cam != NULL);
    out->auto_exposure = s_auto_exp;
    out->exposure = s_exposure;
    out->brightness = s_brightness;
    out->contrast = s_contrast;
    out->saturation = s_saturation;
    out->zoom = s_zoom_req;
    out->mirror = s_mirror_req != 0;
    out->flip = s_flip_req != 0;
    out->test_pattern = s_testpat;
    out->capture_fps = s_capture_fps;
    out->preview_fps = s_preview_fps;
    out->csi_errors = s_csi_errors;

    if (lp_link_running()) {
        volatile lp_periph_shared_t *sh = lp_periph_shared();
        out->sensor_exposure = sh->cam_exp;
        out->sensor_gain = sh->cam_gain;
        out->sensor_luma = sh->cam_avg;
        out->sensor_aec = sh->cam_aec;
        out->manual_sensor = sh->cam_manual;
    }
}

/* ------------------------------------------------------- live controls -- */
/* The sensor's SCCB pins are on the panel I2C bus, which the LP core owns
 * after boot; the LP camera module does the register writes. These hooks
 * are called from the UI (LVGL task) and only enqueue one mailbox command
 * each, so a slider drag never blocks the frame loop. Mirror, flip and
 * zoom are handled by the CPU preview scaler above. */

bool ui_camera_ctl_reg_read(uint16_t reg, uint8_t *val)
{
    if (!lp_link_running()) {
        return false;
    }
    const uint32_t r = lp_link_cmd(LP_CMD_CAM_REG_RD, reg, 0, true);
    *val = (uint8_t)(r & 0xff);
    return (r & 0x100u) != 0;
}

bool ui_camera_ctl_reg_write(uint16_t reg, uint8_t val)
{
    if (!lp_link_running()) {
        return false;
    }
    return lp_link_cmd(LP_CMD_CAM_REG_WR, reg, val, true) != 0;
}

void ui_camera_ctl_exposure_auto(bool on)
{
    s_auto_exp = on;
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_CAM_EXP_AUTO, on ? 1 : 0, 0, false);
    }
}

void ui_camera_ctl_exposure(int target)
{
    if (target < UI_CAMERA_EXPOSURE_MIN) {
        target = UI_CAMERA_EXPOSURE_MIN;
    } else if (target > UI_CAMERA_EXPOSURE_MAX) {
        target = UI_CAMERA_EXPOSURE_MAX;
    }
    s_exposure = target;
    if (!lp_link_running()) {
        return;
    }
    lp_link_cmd(LP_CMD_CAM_EXPOSURE, (uint32_t)target, 0, false);
}

/* 100% -> 1.0 in the ISP's 1.7 fixed point (0..255). */
static int pct_to_fixed(int percent)
{
    int v = 128 + (percent - 100) * 127 / 100;
    if (v < 0) {
        v = 0;
    } else if (v > 255) {
        v = 255;
    }
    return v;
}

static void apply_color(void)
{
    if (s_isp == NULL) {
        return;
    }
    cam_isp_probe("apply_color");
    esp_isp_color_config_t cfg = {
        .color_contrast = { .val = (uint32_t)pct_to_fixed(s_contrast) },
        .color_saturation = { .val = (uint32_t)pct_to_fixed(s_saturation) },
        .color_hue = 0,
        .color_brightness = s_brightness,
        .flags.update_once_configured = 1,
    };
    esp_err_t err = esp_isp_color_configure(s_isp, &cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "color configure failed (0x%x)", err);
        return;
    }
    if (!s_color_enabled) {
        err = esp_isp_color_enable(s_isp);
        if (err == ESP_OK) {
            s_color_enabled = true;
        } else {
            ESP_LOGW(TAG, "color enable failed (0x%x)", err);
        }
    }
}

void ui_camera_ctl_brightness(int value)
{
    if (value < UI_CAMERA_BRIGHTNESS_MIN) {
        value = UI_CAMERA_BRIGHTNESS_MIN;
    } else if (value > UI_CAMERA_BRIGHTNESS_MAX) {
        value = UI_CAMERA_BRIGHTNESS_MAX;
    }
    s_brightness = value;
    apply_color();
}

void ui_camera_ctl_contrast(int percent)
{
    if (percent < UI_CAMERA_CONTRAST_MIN) {
        percent = UI_CAMERA_CONTRAST_MIN;
    } else if (percent > UI_CAMERA_CONTRAST_MAX) {
        percent = UI_CAMERA_CONTRAST_MAX;
    }
    s_contrast = percent;
    apply_color();
}

void ui_camera_ctl_saturation(int percent)
{
    if (percent < UI_CAMERA_SATURATION_MIN) {
        percent = UI_CAMERA_SATURATION_MIN;
    } else if (percent > UI_CAMERA_SATURATION_MAX) {
        percent = UI_CAMERA_SATURATION_MAX;
    }
    s_saturation = percent;
    apply_color();
}

void ui_camera_ctl_zoom(int percent)
{
    if (percent < UI_CAMERA_ZOOM_MIN) {
        percent = UI_CAMERA_ZOOM_MIN;
    } else if (percent > UI_CAMERA_ZOOM_MAX) {
        percent = UI_CAMERA_ZOOM_MAX;
    }
    s_zoom_req = percent;
    s_view_ver++;
}

void ui_camera_ctl_vflip(bool on)
{
    s_flip_req = on ? 1 : 0;
    s_view_ver++;
}

void ui_camera_ctl_mirror(bool on)
{
    s_mirror_req = on ? 1 : 0;
    s_view_ver++;
}

void ui_camera_ctl_test_pattern(bool on)
{
    s_testpat = on;
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_CAM_TESTPAT, on ? 1 : 0, 0, false);
    }
}
