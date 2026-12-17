/* Voice-activity detector for the local microphone (see mic.c).
 *
 * Pure C with no ESP-IDF dependency so the host test compiles it straight
 * into a test binary. The capture task feeds one RMS level per 20 ms frame;
 * the detector answers "is someone speaking right now" with a short hold so
 * gaps between words do not close the gate.
 *
 * Rules:
 *  - effective threshold = clamp(noise_floor + 12 dB, -70, -20) in auto mode,
 *    or the clamp of manual_threshold_db in manual mode;
 *  - enter listening when the level is at or above effective + 3 dB;
 *  - release after the level has stayed below effective - 3 dB for the
 *    600 ms hold (levels inside the +/-3 dB band neither trigger nor start
 *    the hold);
 *  - auto mode tracks the noise floor while the gate is closed (and lets it
 *    creep up slowly while open so steady ambient noise cannot latch the
 *    gate); the floor is clamped to -80..-30 dBFS.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool auto_threshold;
    float manual_threshold_db; /* -70..-20 */
} mic_vad_cfg_t;

typedef struct {
    bool listening;
    float noise_dbfs;
    float threshold_dbfs;
    int64_t quiet_since_us;
} mic_vad_state_t;

void mic_vad_init(mic_vad_state_t *s, const mic_vad_cfg_t *cfg, int64_t now_us);

bool mic_vad_process(mic_vad_state_t *s, const mic_vad_cfg_t *cfg,
                     float level_dbfs, int64_t now_us);

#ifdef __cplusplus
}
#endif
