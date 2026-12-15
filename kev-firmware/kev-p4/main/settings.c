/* Persistent user settings (see settings.h).
 *
 * The live values live in one struct. A small versioned/checksummed blob is
 * what the platform backend stores, so a partial write, an unknown version
 * or a corrupt blob falls back to the defaults instead of loading garbage.
 * The previous v3 layout is migrated field-by-field on load.
 *
 * The platforms provide the storage through three weak hooks (strong
 * definitions in settings_nvs.c / emulator/settings_file.c):
 *   init  -> prepare the storage (NVS flash / config directory)
 *   load  -> read at most `max` bytes, return the byte count or <= 0
 *   save  -> write exactly `len` bytes, return `len` or < 0
 */
#include "settings.h"

#include <string.h>

#include "screens/camera.h"

#define SETTINGS_MAGIC  0x5356504bu /* "KPVS" */
#define SETTINGS_NS     50          /* default motion sensitivity */

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t checksum;
    settings_t values;
} settings_blob_t;

/* Exact on-disk v3 layout (SETTINGS_VERSION == 3). Keep this frozen: only
 * migrate from it, never edit it to match the live settings_t. */
typedef struct {
    uint8_t auto_exposure;
    uint8_t mirror;
    uint8_t flip;
    uint8_t test_pattern;
    uint8_t motion_enabled;

    int16_t exposure;
    int16_t brightness;
    int16_t contrast;
    int16_t saturation;
    int16_t zoom;
    int16_t motion_sensitivity;
    int16_t sound_volume;
    uint8_t sound_muted;
    uint8_t display_brightness;

    char wifi_ssid[33];
    char wifi_password[65];

    int16_t reserved[4];
} settings_v3_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t checksum;
    settings_v3_t values;
} settings_blob_v3_t;

_Static_assert(sizeof(settings_v3_t) == 128, "v3 settings layout changed");
_Static_assert(sizeof(settings_blob_v3_t) == sizeof(settings_blob_t),
               "v3 blob size disagrees with the load buffer");

static settings_t s_live;
static bool s_ready;
static bool s_dirty;

/* ---- weak platform hooks ---------------------------------------------- */

__attribute__((weak)) int settings_platform_init(void)
{
    return 0;
}

__attribute__((weak)) int settings_platform_load(void *buf, int max)
{
    (void)buf;
    (void)max;
    return 0;
}

__attribute__((weak)) int settings_platform_save(const void *buf, int len)
{
    (void)buf;
    (void)len;
    return len;
}

/* ---- helpers ---------------------------------------------------------- */

static int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* FNV-1a over the blob with the checksum field zeroed. */
static uint32_t checksum_bytes(const void *blob, size_t len)
{
    const uint8_t *p = (const uint8_t *)blob;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t checksum_of(const settings_blob_t *b)
{
    return checksum_bytes(b, sizeof(*b));
}

static uint32_t checksum_of_v3(const settings_blob_v3_t *b)
{
    return checksum_bytes(b, sizeof(*b));
}

static void set_defaults(settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->auto_exposure = 1;
    s->mirror = 1; /* the preview is mirrored by default */
    s->motion_enabled = 1;
    s->exposure = UI_CAMERA_EXPOSURE_DEFAULT;
    s->brightness = UI_CAMERA_BRIGHTNESS_DEFAULT;
    s->contrast = UI_CAMERA_CONTRAST_DEFAULT;
    s->saturation = UI_CAMERA_SATURATION_DEFAULT;
    s->zoom = UI_CAMERA_ZOOM_DEFAULT;
    s->motion_sensitivity = SETTINGS_NS;
    s->sound_volume = 60;
    s->sound_muted = 0;
    s->display_brightness = 100;
    s->mic_gain = 60;
    s->mic_threshold_db = -50;
    s->mic_threshold_mode = 0;
}

/* Copy every persisted v3 field into a default v4 struct. The old reserved
 * slots are intentionally ignored: v4 repurposes that space for mic fields. */
static void migrate_v3(const settings_blob_v3_t *old, settings_t *out)
{
    const settings_v3_t *v = &old->values;

    set_defaults(out);
    out->auto_exposure = v->auto_exposure;
    out->mirror = v->mirror;
    out->flip = v->flip;
    out->test_pattern = v->test_pattern;
    out->motion_enabled = v->motion_enabled;
    out->exposure = v->exposure;
    out->brightness = v->brightness;
    out->contrast = v->contrast;
    out->saturation = v->saturation;
    out->zoom = v->zoom;
    out->motion_sensitivity = v->motion_sensitivity;
    out->sound_volume = v->sound_volume;
    out->sound_muted = v->sound_muted;
    out->display_brightness = v->display_brightness;
    memcpy(out->wifi_ssid, v->wifi_ssid, sizeof(out->wifi_ssid));
    memcpy(out->wifi_password, v->wifi_password, sizeof(out->wifi_password));
}

/* Keep a hand-edited / future-version blob inside the UI ranges: the slider
 * widgets and the camera controls would otherwise get impossible values. */
static void sanitize(settings_t *s)
{
    s->auto_exposure = s->auto_exposure ? 1 : 0;
    s->mirror = s->mirror ? 1 : 0;
    s->flip = s->flip ? 1 : 0;
    s->test_pattern = s->test_pattern ? 1 : 0;
    s->motion_enabled = s->motion_enabled ? 1 : 0;

    s->exposure = (int16_t)clamp_int(s->exposure, UI_CAMERA_EXPOSURE_MIN,
                                     UI_CAMERA_EXPOSURE_MAX);
    s->brightness = (int16_t)clamp_int(s->brightness,
                                       UI_CAMERA_BRIGHTNESS_MIN,
                                       UI_CAMERA_BRIGHTNESS_MAX);
    s->contrast = (int16_t)clamp_int(s->contrast, UI_CAMERA_CONTRAST_MIN,
                                     UI_CAMERA_CONTRAST_MAX);
    s->saturation = (int16_t)clamp_int(s->saturation,
                                       UI_CAMERA_SATURATION_MIN,
                                       UI_CAMERA_SATURATION_MAX);
    s->zoom = (int16_t)clamp_int(s->zoom, UI_CAMERA_ZOOM_MIN,
                                 UI_CAMERA_ZOOM_MAX);
    s->motion_sensitivity = (int16_t)clamp_int(s->motion_sensitivity, 0, 100);
    s->sound_volume = (int16_t)clamp_int(s->sound_volume, 0, 100);
    s->sound_muted = s->sound_muted ? 1 : 0;
    s->display_brightness = (uint8_t)clamp_int(s->display_brightness, 10, 100);
    s->mic_gain = (int16_t)clamp_int(s->mic_gain, 0, 100);
    s->mic_threshold_db = (int16_t)clamp_int(s->mic_threshold_db, -70, -20);
    s->mic_threshold_mode = s->mic_threshold_mode ? 1 : 0;
    s->wifi_ssid[sizeof(s->wifi_ssid) - 1] = '\0';
    s->wifi_password[sizeof(s->wifi_password) - 1] = '\0';
}

/* ---- public API ------------------------------------------------------- */

void settings_init(void)
{
    if (s_ready) {
        return;
    }

    set_defaults(&s_live);
    (void)settings_platform_init();

    settings_blob_t b;
    const int n = settings_platform_load(&b, (int)sizeof(b));
    if (n == (int)sizeof(b) && b.magic == SETTINGS_MAGIC) {
        if (b.version == SETTINGS_VERSION && b.size == sizeof(settings_t)) {
            const uint32_t want = b.checksum;
            b.checksum = 0;
            if (checksum_of(&b) == want) {
                s_live = b.values;
                sanitize(&s_live);
            }
        } else if (b.version == 3 && b.size == sizeof(settings_v3_t)) {
            settings_blob_v3_t old;
            memcpy(&old, &b, sizeof(old));
            const uint32_t want = old.checksum;
            old.checksum = 0;
            if (checksum_of_v3(&old) == want) {
                migrate_v3(&old, &s_live);
                sanitize(&s_live);
                s_dirty = true;
            }
        }
    }
    s_ready = true;
}

const settings_t *settings_get(void)
{
    settings_init();
    return &s_live;
}

settings_t *settings_mut(void)
{
    settings_init();
    return &s_live;
}

void settings_touch(void)
{
    settings_init();
    s_dirty = true;
}

void settings_flush(void)
{
    if (!s_ready || !s_dirty) {
        return;
    }

    settings_blob_t b;
    memset(&b, 0, sizeof(b));
    b.magic = SETTINGS_MAGIC;
    b.version = SETTINGS_VERSION;
    b.size = sizeof(settings_t);
    b.values = s_live;
    b.checksum = 0;
    b.checksum = checksum_of(&b);

    if (settings_platform_save(&b, (int)sizeof(b)) == (int)sizeof(b)) {
        s_dirty = false;
    }
}

void settings_reset(void)
{
    settings_init();
    set_defaults(&s_live);
    s_dirty = true;
}
