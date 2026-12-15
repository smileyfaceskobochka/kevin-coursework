/* Host-only test for settings v4 and v3 migration (see settings.c).
 *
 * Provides strong settings_platform_* hooks to feed crafted blobs and
 * capture the saved blob. settings.c keeps one-shot process-global state
 * (s_ready/s_dirty), so each scenario runs in its own forked child.
 */
#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "settings.h"
#include "screens/camera.h"

#define SETTINGS_MAGIC 0x5356504bu /* "KPVS" */

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t checksum;
} blob_header_t;

/* Exact current on-disk v3 layout (SETTINGS_VERSION == 3). */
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
} test_settings_v3_t;

typedef struct {
    blob_header_t h;
    test_settings_v3_t values;
} test_blob_v3_t;

/* Expected v4 layout from the settings schema decision. */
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

    int16_t mic_gain;
    int16_t mic_threshold_db;
    uint8_t mic_threshold_mode;
    uint8_t reserved[3];
} test_settings_v4_t;

typedef struct {
    blob_header_t h;
    test_settings_v4_t values;
} test_blob_v4_t;

_Static_assert(sizeof(test_settings_v3_t) == 128, "v3 settings size");
_Static_assert(sizeof(test_blob_v3_t) == 140, "v3 blob size");
_Static_assert(sizeof(test_settings_v4_t) == 128, "v4 settings size");
_Static_assert(sizeof(test_blob_v4_t) == 140, "v4 blob size");
_Static_assert(offsetof(blob_header_t, checksum) == 8, "checksum offset");
_Static_assert(offsetof(test_blob_v4_t, values) == 12, "values offset");

/* ---- strong host platform hooks --------------------------------------- */

static uint8_t g_load_buf[512];
static int g_load_len;
static uint8_t g_save_buf[512];
static int g_save_len;

int settings_platform_init(void)
{
    return 0;
}

int settings_platform_load(void *buf, int max)
{
    int n = g_load_len;
    if (n > max) {
        n = max;
    }
    if (n > 0) {
        memcpy(buf, g_load_buf, (size_t)n);
    }
    return n;
}

int settings_platform_save(const void *buf, int len)
{
    if (buf == NULL || len < 0 || len > (int)sizeof(g_save_buf)) {
        return -1;
    }
    memcpy(g_save_buf, buf, (size_t)len);
    g_save_len = len;
    return len;
}

/* ---- helpers ----------------------------------------------------------- */

static uint32_t fnv1a(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t checksum_zeroed(const void *blob, size_t len)
{
    uint8_t tmp[512];
    if (len > sizeof(tmp)) {
        return 0;
    }
    memcpy(tmp, blob, len);
    memset(tmp + offsetof(blob_header_t, checksum), 0,
           sizeof(uint32_t));
    return fnv1a(tmp, len);
}

static void load_blob(const void *blob, size_t len)
{
    memcpy(g_load_buf, blob, len);
    g_load_len = (int)len;
}

static void fill_custom_v3(test_blob_v3_t *b)
{
    memset(b, 0, sizeof(*b));
    b->h.magic = SETTINGS_MAGIC;
    b->h.version = 3;
    b->h.size = sizeof(test_settings_v3_t);

    b->values.auto_exposure = 0;
    b->values.mirror = 0;
    b->values.flip = 1;
    b->values.test_pattern = 1;
    b->values.motion_enabled = 0;
    b->values.exposure = 145;
    b->values.brightness = -33;
    b->values.contrast = 125;
    b->values.saturation = 65;
    b->values.zoom = 275;
    b->values.motion_sensitivity = 73;
    b->values.sound_volume = 38;
    b->values.sound_muted = 1;
    b->values.display_brightness = 42;
    snprintf(b->values.wifi_ssid, sizeof(b->values.wifi_ssid), "%s",
             "LabNet-5G");
    snprintf(b->values.wifi_password, sizeof(b->values.wifi_password), "%s",
             "s3cr3t-passphrase");
    /* Old reserved slots must not leak into the new microphone fields. */
    b->values.reserved[0] = -1;
    b->values.reserved[1] = 100;
    b->values.reserved[2] = 1;
    b->values.reserved[3] = 0;

    b->h.checksum = 0;
    b->h.checksum = fnv1a(b, sizeof(*b));
}

static void fill_v4_defaults(test_blob_v4_t *b)
{
    memset(b, 0, sizeof(*b));
    b->h.magic = SETTINGS_MAGIC;
    b->h.version = 4;
    b->h.size = sizeof(test_settings_v4_t);

    b->values.auto_exposure = 1;
    b->values.mirror = 1;
    b->values.flip = 0;
    b->values.test_pattern = 0;
    b->values.motion_enabled = 1;
    b->values.exposure = UI_CAMERA_EXPOSURE_DEFAULT;
    b->values.brightness = UI_CAMERA_BRIGHTNESS_DEFAULT;
    b->values.contrast = UI_CAMERA_CONTRAST_DEFAULT;
    b->values.saturation = UI_CAMERA_SATURATION_DEFAULT;
    b->values.zoom = UI_CAMERA_ZOOM_DEFAULT;
    b->values.motion_sensitivity = 50;
    b->values.sound_volume = 60;
    b->values.sound_muted = 0;
    b->values.display_brightness = 100;
    b->values.mic_gain = 60;
    b->values.mic_threshold_db = -50;
    b->values.mic_threshold_mode = 0;
}

static void finalize_v4(test_blob_v4_t *b)
{
    b->h.checksum = 0;
    b->h.checksum = fnv1a(b, sizeof(*b));
}

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);             \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

/* ---- scenarios --------------------------------------------------------- */

/* Valid v3 blob migrates field-by-field, adds mic defaults, and dirty flush
 * emits a valid v4 blob with the preserved values. */
static int test_v3_migration_and_v4_save(void)
{
    test_blob_v3_t old;
    fill_custom_v3(&old);
    load_blob(&old, sizeof(old));
    g_save_len = 0;

    settings_init();
    const settings_t *st = settings_get();

    CHECK(st->auto_exposure == 0, "auto_exposure=%u", st->auto_exposure);
    CHECK(st->mirror == 0, "mirror=%u", st->mirror);
    CHECK(st->flip == 1, "flip=%u", st->flip);
    CHECK(st->test_pattern == 1, "test_pattern=%u", st->test_pattern);
    CHECK(st->motion_enabled == 0, "motion_enabled=%u", st->motion_enabled);
    CHECK(st->exposure == 145, "exposure=%d", st->exposure);
    CHECK(st->brightness == -33, "brightness=%d", st->brightness);
    CHECK(st->contrast == 125, "contrast=%d", st->contrast);
    CHECK(st->saturation == 65, "saturation=%d", st->saturation);
    CHECK(st->zoom == 275, "zoom=%d", st->zoom);
    CHECK(st->motion_sensitivity == 73, "motion_sensitivity=%d",
          st->motion_sensitivity);
    CHECK(st->sound_volume == 38, "sound_volume=%d", st->sound_volume);
    CHECK(st->sound_muted == 1, "sound_muted=%u", st->sound_muted);
    CHECK(st->display_brightness == 42, "display_brightness=%u",
          st->display_brightness);
    CHECK(strcmp(st->wifi_ssid, "LabNet-5G") == 0, "wifi_ssid=%s",
          st->wifi_ssid);
    CHECK(strcmp(st->wifi_password, "s3cr3t-passphrase") == 0,
          "wifi_password=%s", st->wifi_password);
    CHECK(st->mic_gain == 60, "mic_gain=%d", st->mic_gain);
    CHECK(st->mic_threshold_db == -50, "mic_threshold_db=%d",
          st->mic_threshold_db);
    CHECK(st->mic_threshold_mode == 0, "mic_threshold_mode=%u",
          st->mic_threshold_mode);

    settings_flush();

    CHECK(g_save_len == (int)sizeof(test_blob_v4_t),
          "saved len=%d expected=%zu", g_save_len,
          sizeof(test_blob_v4_t));

    test_blob_v4_t saved;
    memcpy(&saved, g_save_buf, sizeof(saved));
    CHECK(saved.h.magic == SETTINGS_MAGIC, "saved magic=0x%x",
          saved.h.magic);
    CHECK(saved.h.version == 4, "saved version=%u", saved.h.version);
    CHECK(saved.h.size == sizeof(settings_t), "saved size=%u expected=%zu",
          saved.h.size, sizeof(settings_t));
    CHECK(saved.h.checksum == checksum_zeroed(g_save_buf, sizeof(saved)),
          "saved checksum=0x%x expected=0x%x", saved.h.checksum,
          checksum_zeroed(g_save_buf, sizeof(saved)));

    CHECK(saved.values.auto_exposure == 0, "saved auto_exposure=%u",
          saved.values.auto_exposure);
    CHECK(saved.values.mirror == 0, "saved mirror=%u", saved.values.mirror);
    CHECK(saved.values.flip == 1, "saved flip=%u", saved.values.flip);
    CHECK(saved.values.test_pattern == 1, "saved test_pattern=%u",
          saved.values.test_pattern);
    CHECK(saved.values.motion_enabled == 0, "saved motion_enabled=%u",
          saved.values.motion_enabled);
    CHECK(saved.values.exposure == 145, "saved exposure=%d",
          saved.values.exposure);
    CHECK(saved.values.brightness == -33, "saved brightness=%d",
          saved.values.brightness);
    CHECK(saved.values.contrast == 125, "saved contrast=%d",
          saved.values.contrast);
    CHECK(saved.values.saturation == 65, "saved saturation=%d",
          saved.values.saturation);
    CHECK(saved.values.zoom == 275, "saved zoom=%d", saved.values.zoom);
    CHECK(saved.values.motion_sensitivity == 73,
          "saved motion_sensitivity=%d", saved.values.motion_sensitivity);
    CHECK(saved.values.sound_volume == 38, "saved sound_volume=%d",
          saved.values.sound_volume);
    CHECK(saved.values.sound_muted == 1, "saved sound_muted=%u",
          saved.values.sound_muted);
    CHECK(saved.values.display_brightness == 42,
          "saved display_brightness=%u", saved.values.display_brightness);
    CHECK(strcmp(saved.values.wifi_ssid, "LabNet-5G") == 0,
          "saved wifi_ssid=%s", saved.values.wifi_ssid);
    CHECK(strcmp(saved.values.wifi_password, "s3cr3t-passphrase") == 0,
          "saved wifi_password=%s", saved.values.wifi_password);
    CHECK(saved.values.mic_gain == 60, "saved mic_gain=%d",
          saved.values.mic_gain);
    CHECK(saved.values.mic_threshold_db == -50,
          "saved mic_threshold_db=%d", saved.values.mic_threshold_db);
    CHECK(saved.values.mic_threshold_mode == 0,
          "saved mic_threshold_mode=%u", saved.values.mic_threshold_mode);

    /* The migration dirty flag is cleared by a successful flush. */
    g_save_len = 0;
    settings_flush();
    CHECK(g_save_len == 0, "second flush wrote %d bytes", g_save_len);
    return 0;
}

/* v4 blob with too-high mic values is clamped. */
static int test_v4_sanitize_high(void)
{
    test_blob_v4_t b;
    fill_v4_defaults(&b);
    b.values.sound_volume = 77;
    b.values.mic_gain = 999;
    b.values.mic_threshold_db = -999;
    b.values.mic_threshold_mode = 7;
    finalize_v4(&b);
    load_blob(&b, sizeof(b));

    settings_init();
    const settings_t *st = settings_get();
    CHECK(st->mic_gain == 100, "mic_gain=%d", st->mic_gain);
    CHECK(st->mic_threshold_db == -70, "mic_threshold_db=%d",
          st->mic_threshold_db);
    CHECK(st->mic_threshold_mode == 1, "mic_threshold_mode=%u",
          st->mic_threshold_mode);
    CHECK(st->sound_volume == 77, "sound_volume=%d", st->sound_volume);
    return 0;
}

/* v4 blob with too-low mic values is clamped. */
static int test_v4_sanitize_low(void)
{
    test_blob_v4_t b;
    fill_v4_defaults(&b);
    b.values.mic_gain = -5;
    b.values.mic_threshold_db = -5;
    b.values.mic_threshold_mode = 0;
    finalize_v4(&b);
    load_blob(&b, sizeof(b));

    settings_init();
    const settings_t *st = settings_get();
    CHECK(st->mic_gain == 0, "mic_gain=%d", st->mic_gain);
    CHECK(st->mic_threshold_db == -20, "mic_threshold_db=%d",
          st->mic_threshold_db);
    CHECK(st->mic_threshold_mode == 0, "mic_threshold_mode=%u",
          st->mic_threshold_mode);
    return 0;
}

static int check_defaults(void)
{
    const settings_t *st = settings_get();
    CHECK(st->auto_exposure == 1, "default auto_exposure=%u",
          st->auto_exposure);
    CHECK(st->mirror == 1, "default mirror=%u", st->mirror);
    CHECK(st->flip == 0, "default flip=%u", st->flip);
    CHECK(st->test_pattern == 0, "default test_pattern=%u",
          st->test_pattern);
    CHECK(st->motion_enabled == 1, "default motion_enabled=%u",
          st->motion_enabled);
    CHECK(st->exposure == UI_CAMERA_EXPOSURE_DEFAULT,
          "default exposure=%d", st->exposure);
    CHECK(st->brightness == UI_CAMERA_BRIGHTNESS_DEFAULT,
          "default brightness=%d", st->brightness);
    CHECK(st->contrast == UI_CAMERA_CONTRAST_DEFAULT,
          "default contrast=%d", st->contrast);
    CHECK(st->saturation == UI_CAMERA_SATURATION_DEFAULT,
          "default saturation=%d", st->saturation);
    CHECK(st->zoom == UI_CAMERA_ZOOM_DEFAULT, "default zoom=%d", st->zoom);
    CHECK(st->motion_sensitivity == 50, "default motion_sensitivity=%d",
          st->motion_sensitivity);
    CHECK(st->sound_volume == 60, "default sound_volume=%d",
          st->sound_volume);
    CHECK(st->sound_muted == 0, "default sound_muted=%u", st->sound_muted);
    CHECK(st->display_brightness == 100, "default display_brightness=%u",
          st->display_brightness);
    CHECK(st->wifi_ssid[0] == '\0', "default wifi_ssid=%s", st->wifi_ssid);
    CHECK(st->wifi_password[0] == '\0', "default wifi_password=%s",
          st->wifi_password);
    CHECK(st->mic_gain == 60, "default mic_gain=%d", st->mic_gain);
    CHECK(st->mic_threshold_db == -50, "default mic_threshold_db=%d",
          st->mic_threshold_db);
    CHECK(st->mic_threshold_mode == 0, "default mic_threshold_mode=%u",
          st->mic_threshold_mode);
    return 0;
}

/* Corrupt v3 checksum falls back to defaults. */
static int test_v3_corrupt_checksum(void)
{
    test_blob_v3_t old;
    fill_custom_v3(&old);
    old.h.checksum ^= 1u;
    load_blob(&old, sizeof(old));

    settings_init();
    return check_defaults();
}

/* Corrupt v4 checksum falls back to defaults. */
static int test_v4_corrupt_checksum(void)
{
    test_blob_v4_t b;
    fill_v4_defaults(&b);
    b.values.mic_gain = 12;
    finalize_v4(&b);
    b.h.checksum ^= 0x80000000u;
    load_blob(&b, sizeof(b));

    settings_init();
    return check_defaults();
}

/* Unknown version falls back to defaults. */
static int test_unknown_version(void)
{
    test_blob_v3_t old;
    fill_custom_v3(&old);
    old.h.version = 5;
    old.h.checksum = 0;
    old.h.checksum = fnv1a(&old, sizeof(old));
    load_blob(&old, sizeof(old));

    settings_init();
    return check_defaults();
}

/* Wrong declared v3 size falls back to defaults. */
static int test_v3_wrong_size(void)
{
    test_blob_v3_t old;
    fill_custom_v3(&old);
    old.h.size = sizeof(test_settings_v3_t) - 8;
    old.h.checksum = 0;
    old.h.checksum = fnv1a(&old, sizeof(old));
    load_blob(&old, sizeof(old));

    settings_init();
    return check_defaults();
}

/* ---- runner ------------------------------------------------------------ */

typedef struct {
    const char *name;
    int (*fn)(void);
} scenario_t;

int main(void)
{
    static const scenario_t scenarios[] = {
        {"v3 migration and v4 save", test_v3_migration_and_v4_save},
        {"v4 sanitize high mic values", test_v4_sanitize_high},
        {"v4 sanitize low mic values", test_v4_sanitize_low},
        {"v3 corrupt checksum falls back", test_v3_corrupt_checksum},
        {"v4 corrupt checksum falls back", test_v4_corrupt_checksum},
        {"unknown version falls back", test_unknown_version},
        {"v3 wrong size falls back", test_v3_wrong_size},
    };

    int failures = 0;
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
        fflush(NULL);
        const pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return 1;
        }
        if (pid == 0) {
            const int rc = scenarios[i].fn();
            _exit(rc == 0 ? 0 : 1);
        }

        int status = 0;
        if (waitpid(pid, &status, 0) < 0) {
            perror("waitpid");
            return 1;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            printf("PASS %s\n", scenarios[i].name);
        } else {
            printf("FAIL %s\n", scenarios[i].name);
            failures++;
        }
    }

    if (failures == 0) {
        printf("All settings migration tests passed.\n");
    }
    return failures == 0 ? 0 : 1;
}
