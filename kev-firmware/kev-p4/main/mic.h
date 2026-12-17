/* Local microphone capture (see mic.c).
 *
 * The ES8311 codec is configured by the LP core (it owns the panel I2C bus);
 * the HP core owns I2S0, the MCLK and the PA enable line. This module starts
 * the capture path after the LP takeover, runs the VAD and publishes a small
 * status block for the Sound tab. It is optional: a missing codec or a GT911
 * panel fallback leaves the microphone unavailable without blocking boot.
 *
 * PCM frames are 20 ms mono 16-bit little-endian (320 samples) and feed the
 * RTSP audio pump through mic_read_pcm(). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool active;          /* capture running (false in dark/unavailable) */
    bool listening;       /* VAD hold active */
    bool auto_threshold;
    float level_dbfs;
    float noise_dbfs;
    float threshold_dbfs;
} mic_status_t;

/* Bring up I2S0, the PA line and the codec, then start the capture task.
 * Non-fatal: on any failure the module reports itself unavailable. */
void mic_start(void);

/* Stop/start capture for sleep. Idempotent; capture starts enabled. */
void mic_set_capture_enabled(bool on);
bool mic_capture_enabled(void);

/* Snapshot gain/threshold settings; sends the new gain to the codec. */
void mic_apply_settings(void);

/* True while the VAD hold is active. */
bool mic_listening(void);

/* Copy the published status (zeroed idle status when unavailable). */
void mic_get_status(mic_status_t *out);

/* 20 ms mono 16-bit little-endian PCM frame (320 samples). Returns true
 * when a frame was popped; used by the RTSP audio pump while streaming. */
bool mic_read_pcm(int16_t *dst, size_t max_samples, size_t *out_samples,
                  uint32_t timeout_ms);
void mic_flush_pcm(void);

#ifdef __cplusplus
}
#endif
