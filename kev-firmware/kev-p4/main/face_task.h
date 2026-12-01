/* Face detection task (see face_task.c).
 *
 * One task owns the tracker's writable side: it ticks the state machine,
 * asks for a ROI, has the camera task scale it (face_ppa), runs esp-dl and
 * feeds the result back. It also drives the head from the face/motion
 * position, so the camera task only ever has to pause motion while the
 * head is busy.
 */
#pragma once

#include "esp_err.h"

/* Initialise the porter/state and spawn the task. `view` is the centred
 * block of the capture the motion boxes live in (board: 800x448). */
esp_err_t face_task_start(int cam_w, int cam_h, int view_w, int view_h);
