/* Human face detector wrapper (see face_dl.cpp).
 *
 * Thin C ABI around esp-dl's human_face_detect component so the rest of the
 * firmware stays plain C. Model: MSR_S8_V1 + MNP_S8_V1 (two-stage, 160x120
 * input, the model Espressif supports on the ESP32-P4).
 */
#pragma once

#include <stdint.h>

#include "face_track.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FACE_MAX_DETS 8

/* Load the models. Safe to call more than once and from any task; returns 0
 * on success. The camera pipeline calls this before it starts streaming so
 * the one-off model load does not compete with the CSI/ISP/PPA path for
 * internal RAM and CPU. */
int face_dl_load(void);

/* Run one detection on a FACE_INPUT_W x FACE_INPUT_H BGR888 image (B,G,R
 * in memory, the ISP/LVGL order). Loads the model on the first call.
 * Returns the number of faces written to `out` (0..max), or -1 when the
 * model could not be loaded/run. */
int face_dl_detect(const uint8_t *bgr888, face_det_t *out, int max);

#ifdef __cplusplus
}
#endif
