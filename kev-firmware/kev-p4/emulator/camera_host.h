/* Host webcam capture for the emulator (Linux V4L2, YUYV).
 *
 * The board will feed the same UI through its CSI driver; this file
 * only exists so the camera screen shows a real picture while working
 * on a PC. Frames are delivered as tightly packed RGB888 in LVGL's
 * memory order (B,G,R), cropped to 16:9 and scaled to the preview well
 * (UI_CAMERA_PREVIEW_W x UI_CAMERA_PREVIEW_H). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Open the first usable /dev/videoN and start streaming. Returns false
 * when no V4L2 capture device supports YUYV; the UI keeps its offline
 * state in that case. */
bool camera_host_open(void);

/* Non-blocking. When convert is false the frame is recycled without
 * conversion (keeps the stream alive on other screens). On success
 * returns true and points rgb/w/h at the internal frame buffer, which
 * stays valid until the next call. */
bool camera_host_poll(bool convert, const uint8_t **rgb, int *w, int *h);

/* Base 16:9 luma grid for motion detection (MOTION_GRID_W x
 * MOTION_GRID_H), refreshed by camera_host_poll. It is taken before
 * zoom/mirror/flip so it matches the board's raw-frame feed. */
const uint8_t *camera_host_motion_grid(int *w, int *h);

void camera_host_close(void);

/* Live controls from the Camera screen. Mirror/flip/zoom and the image
 * adjustments are applied in the scaler; auto exposure leaves the webcam
 * to its own AEC, manual exposure simulates the OV5647 exposure/gain
 * curve, and the test pattern is generated locally. */
void camera_host_set_auto_exposure(bool on);
void camera_host_set_mirror(bool on);
void camera_host_set_flip(bool on);
void camera_host_set_exposure(int target);
void camera_host_set_brightness(int value);
void camera_host_set_contrast(int percent);
void camera_host_set_saturation(int percent);
void camera_host_set_zoom(int percent);
void camera_host_set_test_pattern(bool on);
