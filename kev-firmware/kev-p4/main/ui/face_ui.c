/* Face / motion reaction for the robot eyes (see face_ui.h). */

#include "face_ui.h"

#include <stdint.h>

#include "esp_timer.h"
#include "lvgl.h"

#include "app.h"
#include "face_track.h"
#include "motion.h"
#include "screens/camera.h"
#include "screens/eyes.h"
#include "screens/sleep.h"

/* How long the surprised expression is held when a face locks on. */
#define SURPRISE_MS 700
#define TICK_MS     16

typedef enum {
    FX_IDLE,
    FX_MOTION,
    FX_SURPRISE,
    FX_LOCK,
} fx_t;

static fx_t s_state;
static uint32_t s_state_ms;
static int s_expr = UI_EYES_NEUTRAL;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void set_expr(int expr)
{
    if (expr != s_expr) {
        s_expr = expr;
        ui_eyes_set(expr);
    }
}

/* Normalised box centre (0..1000) -> gaze in [-1..1], in the frame the
 * user sees: the preview transform (mirror/flip) also flips the eyes. */
static void gaze_at(int nx, int ny, int nw, int nh)
{
    bool mirror = false, flip = false;
    ui_camera_view_transform(&mirror, &flip);
    float gx = (((float)nx + (float)nw * 0.5f) / 1000.0f) * 2.0f - 1.0f;
    float gy = (((float)ny + (float)nh * 0.5f) / 1000.0f) * 2.0f - 1.0f;
    if (mirror) {
        gx = -gx;
    }
    if (flip) {
        gy = -gy;
    }
    ui_eyes_look(true, gx, gy);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    const uint32_t now = now_ms();

    if (!ui_screen_is_home() || !ui_sleep_active()) {
        return; /* sleep or another screen owns the eyes */
    }

    face_state_t fs;
    face_track_state(now, &fs);
    const motion_status_t ms = motion_status();

    if (fs.locked && fs.face) {
        if (s_state != FX_LOCK && s_state != FX_SURPRISE) {
            s_state = FX_SURPRISE;
            s_state_ms = now;
            set_expr(UI_EYES_SURPRISED);
        } else if (s_state == FX_SURPRISE && now - s_state_ms >= SURPRISE_MS) {
            s_state = FX_LOCK;
            set_expr(UI_EYES_NEUTRAL);
        }
        gaze_at(fs.nx, fs.ny, fs.nw, fs.nh);
        return;
    }

    if (ms.enabled && ms.active && ms.bbox_w > 0 && ms.bbox_h > 0) {
        if (s_state != FX_MOTION) {
            s_state = FX_MOTION;
            set_expr(UI_EYES_SUSPICIOUS);
        }
        gaze_at(ms.bbox_nx, ms.bbox_ny, ms.bbox_nw, ms.bbox_nh);
        return;
    }

    if (s_state != FX_IDLE) {
        s_state = FX_IDLE;
        set_expr(UI_EYES_NEUTRAL);
    }
    ui_eyes_look(false, 0.0f, 0.0f);
}

void ui_face_ui_init(void)
{
    lv_timer_create(tick, TICK_MS, NULL);
}
