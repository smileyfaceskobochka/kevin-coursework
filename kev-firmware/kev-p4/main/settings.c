/* Persistent user settings (see settings.h).
 *
 * The live values live in one struct. A small versioned/checksummed blob is
 * what the platform backend stores, so a partial write, a layout change or
 * an older image falls back to the defaults instead of loading garbage.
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
static uint32_t checksum_of(const settings_blob_t *b)
{
    const uint8_t *p = (const uint8_t *)b;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(*b); i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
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
    if (n == (int)sizeof(b) && b.magic == SETTINGS_MAGIC &&
        b.version == SETTINGS_VERSION && b.size == sizeof(settings_t)) {
        const uint32_t want = b.checksum;
        b.checksum = 0;
        if (checksum_of(&b) == want) {
            s_live = b.values;
            sanitize(&s_live);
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
