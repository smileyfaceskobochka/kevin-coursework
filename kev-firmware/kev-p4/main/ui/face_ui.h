/* Face / motion reaction for the robot eyes (see face_ui.c).
 *
 * Reads the shared tracking state (face_track.h + motion.h) on the LVGL
 * thread and turns it into what the user sees:
 *
 *   idle      eyes Neutral, gaze left to touch + idle life
 *   motion    eyes Suspicious, gaze towards the moving region
 *   surprise  face found: eyes Surprised for SURPRISE_MS, gaze on the face
 *   lock      eyes Neutral, gaze locked on the tracked face
 *
 * Only active on the Home screen and only while awake - sleep owns the
 * eyes otherwise.
 */
#pragma once

void ui_face_ui_init(void);
