/* Emulator settings backend: a file under the user's config directory
 * (see settings.c).
 *
 * Path: $KEV_SETTINGS, else $XDG_CONFIG_HOME/kev-p4/settings.bin, else
 * $HOME/.config/kev-p4/settings.bin. Scripted runs can point KEV_SETTINGS
 * at a throwaway file to keep the developer's real settings untouched.
 *
 * Writes go to a temporary file and are renamed into place, so a crash (or
 * Ctrl-C) mid-write cannot leave a truncated blob behind.
 */
#define _POSIX_C_SOURCE 200809L /* fileno, fsync, rename */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "settings.h"

#define SETTINGS_DIR  "kev-p4"
#define SETTINGS_FILE "settings.bin"

static bool settings_path(char *out, size_t n)
{
    const char *over = getenv("KEV_SETTINGS");
    if (over != NULL && over[0] != '\0') {
        return snprintf(out, n, "%s", over) > 0;
    }

    const char *base = getenv("XDG_CONFIG_HOME");
    if (base != NULL && base[0] != '\0') {
        return snprintf(out, n, "%s/%s/%s", base, SETTINGS_DIR,
                        SETTINGS_FILE) > 0;
    }

    const char *home = getenv("HOME");
    if (home == NULL || home[0] == '\0') {
        return false;
    }
    return snprintf(out, n, "%s/.config/%s/%s", home, SETTINGS_DIR,
                    SETTINGS_FILE) > 0;
}

/* mkdir -p for the directory part of `path`. */
static void make_parents(const char *path)
{
    char dir[1024];
    const int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(dir)) {
        return;
    }

    for (char *p = dir + 1; *p != '\0'; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
            break;
        }
        *p = '/';
    }
}

int settings_platform_init(void)
{
    return 0;
}

int settings_platform_load(void *buf, int max)
{
    char path[1024];
    if (buf == NULL || max <= 0 || !settings_path(path, sizeof(path))) {
        return 0;
    }

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    const size_t n = fread(buf, 1, (size_t)max, f);
    fclose(f);
    return (int)n;
}

int settings_platform_save(const void *buf, int len)
{
    char path[1024];
    char tmp[1024];
    if (buf == NULL || len <= 0 || !settings_path(path, sizeof(path))) {
        return -1;
    }

    make_parents(path);
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        return -1;
    }

    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        return -1;
    }
    bool ok = fwrite(buf, 1, (size_t)len, f) == (size_t)len;
    if (ok) {
        ok = fflush(f) == 0;
    }
    if (ok) {
        ok = fsync(fileno(f)) == 0;
    }
    fclose(f);

    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return len;
}
