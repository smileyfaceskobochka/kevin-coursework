/* OV5647 camera pipeline: MIPI-CSI -> ISP -> RGB888 preview frames.
 *
 * The camera sits on the 15-pin MIPI-CSI FPC of the Waveshare kit: 2 data
 * lanes, SCCB on the shared panel I2C bus (GPIO7=SDA, GPIO8=SCL), no
 * reset/PWDN/xclk pins (the module carries its own 24 MHz oscillator).
 *
 * cam_start() has to run BEFORE panel_lp_start(): the sensor is configured
 * through the HP I2C bus, which the LP core takes over afterwards. Once the
 * register tables are programmed the sensor streams autonomously, so the
 * SCCB handle is released and the panel bus can be handed to the LP core.
 *
 * Frames are captured into PSRAM by the CSI DMA/ISP, scaled on the CPU into
 * 480x270 RGB888 preview buffers and handed to the UI from the LVGL task
 * (cam_pump). Startup failure is non-fatal: the camera screen keeps its
 * "No camera signal" state. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* One published preview frame. The pointer refers to one of the internal
 * double buffers and stays valid until two further frames are published,
 * so a consumer must copy or finish using it promptly. */
typedef struct {
    const uint8_t *data;   /* RGB888, B,G,R byte order (LVGL order)     */
    int w;
    int h;
    uint32_t seq;          /* increments for every published frame      */
    uint32_t timestamp_ms; /* capture time, monotonic milliseconds      */
} cam_frame_t;

/* Snapshot of the running camera configuration and counters. This is the
 * board-side equivalent of what the Camera screen controls; useful for a
 * streamer, telemetry or a PC harness handshake. */
typedef struct {
    bool running;
    bool auto_exposure;
    int exposure;          /* manual level 2..235                       */
    int brightness;        /* -128..127                                 */
    int contrast;          /* percent 0..200                            */
    int saturation;        /* percent 0..200                            */
    int zoom;              /* percent 100..400                          */
    bool mirror;
    bool flip;
    bool test_pattern;

    uint32_t capture_fps;  /* sensor frames delivered to the task       */
    uint32_t preview_fps;  /* scaled preview frames published           */
    uint32_t csi_errors;

    /* Live sensor telemetry from the LP camera module (0 when unavailable). */
    uint32_t sensor_exposure;
    uint32_t sensor_gain;
    uint32_t sensor_luma;
    uint32_t sensor_aec;
    bool manual_sensor;
} cam_state_t;

/* Power up + configure the sensor, start CSI/ISP capture and the frame
 * task. Call from app_main after the MIPI PHY rail is on and before the
 * panel I2C bus is handed to the LP core. */
esp_err_t cam_start(void);

/* Push the newest preview frame into the UI. Must be called from the LVGL
 * task (it touches LVGL objects); cheap when no new frame is pending. */
void cam_pump(void);

/* Copy the newest preview frame descriptor (coherent, any task). Returns
 * false until the first preview has been published. */
bool cam_latest_frame(cam_frame_t *out);

/* Copy the current camera configuration and counters (any task). */
void cam_get_state(cam_state_t *out);

/* Optional consumer of full-resolution capture frames (used by the RTSP
 * H.264 streamer). Called from the camera task while the capture buffer is
 * still owned by us, so the data is valid for the duration of the call. The
 * pixels are RGB888 in B,G,R byte order (the H.264 encoder's BGR888 input).
 * Calls are throttled to CONFIG_P4_RTSP_FPS. Pass NULL to detach. */
typedef void (*cam_stream_cb_t)(const uint8_t *rgb888, int w, int h,
                                uint32_t timestamp_ms);
void cam_set_stream_cb(cam_stream_cb_t cb);

/* Raw OV5647 register access for the Settings-tab register lab. The
 * sensor's SCCB pins sit on the panel I2C bus, which the LP core owns
 * after boot, so both go through the LP camera module's mailbox command
 * and return false when the link is down or SCCB did not answer.
 * Reads are safe; an arbitrary write can blank or hang the stream until
 * the board is rebooted. */
bool ui_camera_ctl_reg_read(uint16_t reg, uint8_t *val);
bool ui_camera_ctl_reg_write(uint16_t reg, uint8_t val);

/* Temporary: log the ISP handle and its hardware pointer. */
void cam_isp_probe(const char *where);
void cam_heap_check(const char *where);
