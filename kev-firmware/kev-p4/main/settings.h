/* Persistent user settings (see settings.c).
 *
 * One versioned struct covers every tweakable control, so adding a setting
 * later is a field + its default. The UI owns the live values through
 * settings_mut() and marks them dirty; a slow timer flushes them (one NVS
 * write per burst, not per slider pixel).
 *
 * The platforms provide the storage backend through two weak hooks:
 *   board    settings_nvs.c  -> NVS blob
 *   emulator settings_file.c -> file under $XDG_CONFIG_HOME/kev-p4
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bump if the meaning/layout changes. Known older versions are migrated
 * on load; unknown/corrupt blobs fall back to the defaults. */
#define SETTINGS_VERSION 4

typedef struct {
    uint8_t auto_exposure;
    uint8_t mirror;
    uint8_t flip;
    uint8_t test_pattern;
    uint8_t motion_enabled;

    int16_t exposure;      /* UI_CAMERA_EXPOSURE_*     */
    int16_t brightness;    /* UI_CAMERA_BRIGHTNESS_*   */
    int16_t contrast;      /* UI_CAMERA_CONTRAST_*     */
    int16_t saturation;    /* UI_CAMERA_SATURATION_*   */
    int16_t zoom;          /* UI_CAMERA_ZOOM_*         */
    int16_t motion_sensitivity;
    int16_t sound_volume;  /* 0..100                   */
    uint8_t sound_muted;
    uint8_t display_brightness; /* 10..100 percent      */

    /* Empty SSID keeps the build-time network from menuconfig. An empty
     * password means an open network. */
    char wifi_ssid[33];
    char wifi_password[65];

    int16_t mic_gain;          /* 0..100 percent */
    int16_t mic_threshold_db;  /* -70..-20 dBFS */
    uint8_t mic_threshold_mode; /* 0 = auto, 1 = manual */
    uint8_t reserved[3];       /* future fields without a version bump */
} settings_t;

/* Load the saved values (or defaults) once. Safe to call repeatedly. */
void settings_init(void);

const settings_t *settings_get(void);

/* Mutable copy for a UI handler: change fields, then settings_touch(). */
settings_t *settings_mut(void);

/* Mark the live values as changed; the flush timer writes them soon. */
void settings_touch(void);

/* Write now if dirty (the UI timer calls this once a second). */
void settings_flush(void);

/* Restore every field to its factory default (persisted on the next
 * flush). */
void settings_reset(void);

#ifdef __cplusplus
}
#endif
