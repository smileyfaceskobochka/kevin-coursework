/* Host (PC emulator) replacement for main/mic.h.
 * The emulator has no I2S/ES8311 hardware: capture controls are no-ops and
 * the status is a plausible idle snapshot so the shared Sound screen renders
 * and sleep code compiles unchanged. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool active;
    bool listening;
    bool auto_threshold;
    float level_dbfs;
    float noise_dbfs;
    float threshold_dbfs;
} mic_status_t;

static inline void mic_start(void) {}

static inline void mic_set_capture_enabled(bool on)
{
    (void)on;
}

static inline bool mic_capture_enabled(void)
{
    return true;
}

static inline void mic_apply_settings(void) {}

static inline bool mic_listening(void)
{
    return false;
}

static inline void mic_get_status(mic_status_t *out)
{
    if (out == NULL) {
        return;
    }
    out->active = true;
    out->listening = false;
    out->auto_threshold = true;
    out->level_dbfs = -62.0f;
    out->noise_dbfs = -68.0f;
    out->threshold_dbfs = -56.0f;
}

static inline bool mic_read_pcm(int16_t *dst, size_t max_samples,
                                size_t *out_samples, uint32_t timeout_ms)
{
    (void)dst;
    (void)max_samples;
    (void)timeout_ms;
    if (out_samples != NULL) {
        *out_samples = 0;
    }
    return false;
}

static inline void mic_flush_pcm(void) {}
