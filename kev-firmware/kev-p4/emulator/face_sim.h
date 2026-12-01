/* Synthetic face feed for the PC emulator (see face_sim.c).
 *
 * The emulator has no esp-dl, so --face drives the real tracking pipeline
 * (motion -> face_track_request -> detector result -> FACE_LOCK) with a
 * virtual face instead: a synthetic luma grid feeds the shared motion
 * detector and a matching detection is returned for every requested ROI.
 * Nothing bypasses the state machine, the head controller or the eyes.
 */
#pragma once

#include <stdint.h>

/* Advance the virtual face, feed motion, run the tracker and the head.
 * Call once per emulator loop iteration. */
void face_sim_tick(uint32_t now_ms);
