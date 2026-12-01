/* Face detector input scaler (see face_ppa.c).
 *
 * Board-only: turns the motion ROI of one RGB888 capture frame into the
 * detector's 160x120 RGB888 input with a single PPA SRM pass. Three slot
 * buffers let the camera task scale the next ROI while the face task runs
 * inference on the previous one.
 *
 * Handshake (two tasks, no priority inversion):
 *   face task   face_ppa_submit(req)  -> one pending request
 *   camera task face_ppa_service(frame) -> scale into a free slot, queue it
 *   face task   face_ppa_wait() -> slot, detect, face_ppa_release(slot)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "face_track.h"

#define FACE_PPA_SLOTS 3

/* `view_w x view_h` is the motion view the face boxes live in (the
 * centred 16:9 crop of the `cam_w x cam_h` RGB888 capture). Allocate the
 * three PSRAM slots and register the second PPA SRM client. */
esp_err_t face_ppa_init(int cam_w, int cam_h, int view_w, int view_h);

/* Face task: ask for a scaled ROI. False when a previous request is still
 * pending or the pool/queue is not ready. */
bool face_ppa_submit(const face_request_t *req);

/* Face task: block until a scaled ROI is available; returns the slot or
 * -1 on timeout. */
int face_ppa_wait(uint32_t timeout_ms);

/* Image of a slot: tightly packed BGR888 (LVGL/ISP byte order). */
const uint8_t *face_ppa_image(int slot);

/* Face task: the detector is done with the slot. */
void face_ppa_release(int slot);

/* Camera task: scale the pending request from `rgb888` (cam_w x cam_h) and
 * hand the slot to the face task. Cheap when nothing is pending. */
void face_ppa_service(const uint8_t *rgb888);
