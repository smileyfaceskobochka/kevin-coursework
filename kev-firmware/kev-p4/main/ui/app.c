/* Robot UI: entrypoint and orchestration of screens.
 *
 * Every screen lives in ui/screens/ and exposes a ui_<name>_load()
 * function that builds the screen (lazily, cached) and then just loads
 * it. This file is the only place that knows the set of screens and
 * the transition rules between them - screens never load each other.
 * The tab bar (ui/screens/tabs.c) calls ui_app_open_index(); the
 * circle button in it calls ui_go_home().
 *
 * Scene switching: every transition calls comp_scene_switch(true),
 * which invalidates the pristine snapshot (re-captured from the new
 * screen's first committed full render) and marks both framebuffers
 * for a full pristine wipe - stale animated content from the previous
 * screen cannot ghost through. Home's animated objects additionally
 * need explicit lifecycle on leave/return:
 *   leave  -> strobe timer off + home/eye objects hidden (comp_obj_set_visible
 *             false: the compositor skips them, so the scene switch's
 *             forced repaint cannot draw them on the new screen)
 *   return -> objects shown again (comp_obj_set_visible true bumps their
 *             generation, so they repaint over the wiped framebuffers),
 *             strobe on (ui_home_load does that) */

#include "app.h"

#include <string.h>

#include "ui_theme.h"
#include "home.h"
#include "eyes.h"
#include "sleep.h"
#include "comp.h"
#include "face_ui.h"
#include "settings.h"

#include "screens/menus.h"
#include "screens/camera.h"
#include "screens/sound.h"
#include "screens/system.h"

/* screen registry, index-aligned with tabs.c's labels */
typedef struct {
    const char *name;
    void (*load)(void);
} screen_t;

static const screen_t SCREENS[] = {
    { "apps",     ui_apps_load },
    { "camera",   ui_camera_load },
    { "sound",    ui_sound_load },
    { "settings", ui_settings_load },
    { "system",   ui_system_load },
};
#define SCREEN_N (sizeof(SCREENS) / sizeof(SCREENS[0]))

static const char *s_screen = "home";

const char *ui_screen_current(void)
{
    return s_screen;
}

bool ui_screen_is_home(void)
{
    return s_screen[0] == 'h'; /* "home" */
}

void ui_app_open_index(int idx)
{
    if (idx < 0 || idx >= (int)SCREEN_N) {
        return;
    }
    if (strcmp(s_screen, SCREENS[idx].name) == 0) {
        return; /* already there */
    }
    if (s_screen[0] == 'h') {
        /* leaving home: freeze its animation and hide its compositor
         * objects (hidden objects are skipped by the compositor, so the
         * scene switch's forced repaint cannot draw them on the new
         * screen); the wipe erases their last frame */
        ui_home_strobe(false);
        ui_home_show(false);
        ui_eyes_show(false);
    }
    SCREENS[idx].load();
    comp_scene_switch(true);
    s_screen = SCREENS[idx].name;
}

void ui_go_home(void)
{
    if (s_screen[0] == 'h') {
        return; /* already there */
    }
    ui_home_load(); /* cached load; ui_home_load restarts the strobe */
    comp_scene_switch(true);
    ui_home_show(true);   /* ring/strips/tiles: show + repaint */
    ui_eyes_show(true);   /* eyes: show + repaint */
    s_screen = "home";
}

/* One write per burst of changes, not one per slider pixel. */
static void settings_flush_cb(lv_timer_t *timer)
{
    (void)timer;
    settings_flush();
}

void ui_start(void)
{
    settings_init();
    lv_timer_create(settings_flush_cb, 1000, NULL);

    ui_theme_init();
    ui_home_load();
    /* the compositor owns the animated elements from here on: the
     * pristine snapshot is captured from the first committed render of
     * the static scene */
    comp_scene_switch(true);
    /* eyes register after the home objects, so they composite on top
     * of the pill */
    ui_eyes_init();
    /* motion/face reaction: gaze + expression on top of the eyes */
    ui_face_ui_init();
    /* power state machine: 30 s idle -> home, 60 s -> sleep sequence */
    ui_sleep_start();
}
