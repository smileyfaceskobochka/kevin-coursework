/* Camera screen: live preview card + camera / motion settings.
 *
 * The preview card is the drop-in point for the OV5647 (CSI) frame
 * feed; until a frame arrives it renders the "no signal" state. The
 * left column holds the preview and, underneath it, motion detection.
 * The right column is the camera settings card. */
#pragma once

#include <stdbool.h>

/* Preview well geometry (16:9). A frame is scaled to fit this box. */
#define UI_CAMERA_PREVIEW_W 480
#define UI_CAMERA_PREVIEW_H 270

/* Push one RGB888 frame into the preview well. The bytes are in LVGL's
 * RGB888 memory order (B,G,R on little-endian) and tightly packed. The
 * buffer is referenced, not copied: it must stay valid until the next
 * call. Called by the platform camera source (emulator: host webcam;
 * board: CSI driver). Frames arriving before the screen is built are
 * ignored. */
void ui_camera_frame(const void *rgb888, int w, int h);

/* ---- live camera controls (Camera settings card) --------------------
 * The UI calls these when the user moves a control; the platform applies
 * them to the running camera (cam.c on the board, host webcam in the
 * emulator). No-ops when no camera is running.
 *
 * Exposure is a manual level: 2..235 maps to sensor exposure time and
 * then gain. Auto exposure hands the image back to the sensor's own AEC.
 * The other values are display-space controls: brightness is an offset,
 * contrast/saturation/zoom are percentages. */
#define UI_CAMERA_EXPOSURE_MIN     2
#define UI_CAMERA_EXPOSURE_MAX     235
#define UI_CAMERA_EXPOSURE_DEFAULT 80

#define UI_CAMERA_BRIGHTNESS_MIN     (-128)
#define UI_CAMERA_BRIGHTNESS_MAX     127
#define UI_CAMERA_BRIGHTNESS_DEFAULT 0

#define UI_CAMERA_CONTRAST_MIN     0
#define UI_CAMERA_CONTRAST_MAX     200
#define UI_CAMERA_CONTRAST_DEFAULT 100

#define UI_CAMERA_SATURATION_MIN     0
#define UI_CAMERA_SATURATION_MAX     200
#define UI_CAMERA_SATURATION_DEFAULT 100

#define UI_CAMERA_ZOOM_MIN     100
#define UI_CAMERA_ZOOM_MAX     400
#define UI_CAMERA_ZOOM_DEFAULT 100

void ui_camera_ctl_exposure_auto(bool on);
void ui_camera_ctl_exposure(int target);
void ui_camera_ctl_brightness(int value);
void ui_camera_ctl_contrast(int percent);
void ui_camera_ctl_saturation(int percent);
void ui_camera_ctl_zoom(int percent);
void ui_camera_ctl_mirror(bool on);
void ui_camera_ctl_vflip(bool on);
void ui_camera_ctl_test_pattern(bool on);

/* Current preview transform, for consumers that must aim in the frame the
 * user sees (the eyes and the head): gaze/pan flip with mirror, tilt with
 * flip. The camera screen paints its boxes with the same transform. */
void ui_camera_view_transform(bool *mirror, bool *flip);

/* Programmatically set the transform (scripted emulator runs, restored
 * settings): updates the switches, the preview and the tracking frame. */
void ui_camera_view_set(bool mirror, bool flip);

/* Apply the persistent settings to the running camera and motion detector,
 * and to the controls if the screen has been built already. Call once the
 * platform can deliver them (board: after the LP core owns the sensor bus;
 * emulator: after camera_host_open()). */
void ui_camera_apply_settings(void);

void ui_camera_load(void);
