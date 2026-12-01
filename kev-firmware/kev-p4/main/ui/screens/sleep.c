/* Sleep/wake lifecycle for the robot UI.
 *
 * One low-frequency monitor task owns the whole power state machine:
 *
 *   AWAKE, non-home screen, 30 s without activity
 *       -> revert to the home screen (ui_go_home) and restart the
 *          idle counter there
 *   AWAKE, home screen, 60 s without activity
 *       -> TIRED: eyes tween to the Sleepy pose (idle life keeps
 *          running) and the screen dims
 *   30 s later
 *       -> SLEEPING: eyes tween to the closed pose (Blink shape,
 *          dead center, gaze-free), idle life stops (no blinking, no
 *          eye movement) and the Zzz overlay floats next to them for
 *          30 s (the strobe keeps animating)
 *   30 s later
 *       -> DARK: animations stop (strobe off), the backlight fades to
 *          zero and the LVGL loop is suspended - both animation timers
 *          are lv_timers, so freezing the loop freezes everything; the
 *          DPI panel keeps scanning the last frame into a dark panel
 *   ASLEEP, any touch
 *       -> wake, the stages in reverse order: loop resumes, backlight
 *          ramps back to the pre-sleep level, the eyes tween back to
 *          the active expression, the strobe restarts
 *
 * A touch at ANY stage fully restores the awake state (backlight +
 * expression), so poking the robot during the tired/sleeping ramps
 * just wakes it up. Touch is read straight from the touch module
 * (thread-safe published point), so the monitor works while the LVGL
 * loop is suspended. Activity = a finger down; the counter source will
 * widen later (movement detection etc.). */

#include "sleep.h"

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#include "touch.h"
#include "panel.h"
#include "lvgl_app.h"
#include "app.h"
#include "eyes.h"
#include "home.h"

#define HOME_AFTER_MS   30000  /* idle on a non-home screen -> go home */
#define SLEEP_AFTER_MS  60000  /* idle on home -> tired + dim          */
#define TIRED_AFTER_MS  30000  /* tired -> sleeping expression         */
#define DARK_AFTER_MS   30000  /* sleeping (Zzz) -> animations + dark  */
#define SLEEP_TICK_MS   50     /* monitor polling period               */

/* fade / hold pacing */
#define DIM_STEP        4      /* fade steps: ~540 ms to DIM_PWM       */
#define DIM_PWM         40     /* "dimmed" brightness                  */
#define OFF_STEP        2      /* fade steps: ~200 ms to 0             */
#define WAKE_STEP       8      /* fade steps: ~320 ms back up          */
#define WAKE_SETTLE_MS  350    /* loop re-arms before content resumes  */

/* power stages */
typedef enum {
    ST_AWAKE,      /* fully alive                                          */
    ST_TIRED,      /* Sleepy pose + dimmed, idle life still running        */
    ST_SLEEP_EXPR, /* Sleeping pose, strobe still animating                */
    ST_ASLEEP,     /* dark, animations stopped, lvgl loop suspended        */
} stage_t;

static stage_t s_stage = ST_AWAKE;
static int64_t s_stage_t0;   /* when the current stage was entered      */
static uint8_t s_saved_pwm = 255; /* backlight level to wake to         */

bool ui_sleep_active(void)
{
    return s_stage == ST_AWAKE;
}

/* Restore the fully awake state from any later stage (a touch during
 * the tired/sleeping ramps, or a wake from the dark state). */
static void wake_all(void)
{
    const stage_t was = s_stage;
    s_stage = ST_AWAKE;
    if (was == ST_ASLEEP) {
        lvgl_suspend(false);
    }
    panel_backlight_fade(s_saved_pwm ? s_saved_pwm : 255, WAKE_STEP);
    if (was == ST_TIRED) {
        ui_eyes_tired(false);
    } else {
        /* sleeping-expression and asleep stages: ui_eyes_sleep(false)
         * tweens back to the active expression and resumes idle life;
         * the strobe never stopped in the sleeping-expression stage */
        if (was == ST_ASLEEP) {
            vTaskDelay(pdMS_TO_TICKS(WAKE_SETTLE_MS));
        }
        ui_eyes_sleep(false);
        ui_home_strobe(true);
    }
}

static void sleep_task(void *arg)
{
    (void)arg;
    int64_t last_touch = esp_timer_get_time();

    for (;;) {
        int16_t x, y;
        const bool down = touch_get_point(&x, &y);
        const int64_t now = esp_timer_get_time();

        if (down) {
            last_touch = now;
            if (s_stage != ST_AWAKE) {
                wake_all();
            }
        } else if (s_stage == ST_AWAKE) {
            const bool on_home = ui_screen_is_home();
            if (!on_home && now - last_touch > HOME_AFTER_MS * 1000) {
                /* 30 s idle on another screen: home + restart the
                 * idle counter so the sleep sequence counts from the
                 * revert */
                ui_go_home();
                last_touch = now;
            } else if (on_home &&
                       now - last_touch > SLEEP_AFTER_MS * 1000) {
                s_saved_pwm = panel_backlight_get();
                ui_eyes_tired(true);
                panel_backlight_fade(DIM_PWM, DIM_STEP);
                s_stage = ST_TIRED;
                s_stage_t0 = now;
            }
        } else if (s_stage == ST_TIRED &&
                   now - s_stage_t0 > TIRED_AFTER_MS * 1000) {
            /* eyes close (Blink shape, gaze-free; idle life stops,
             * Zzz overlay on), strobe keeps animating */
            ui_eyes_sleep(true);
            s_stage = ST_SLEEP_EXPR;
            s_stage_t0 = now;
        } else if (s_stage == ST_SLEEP_EXPR &&
                   now - s_stage_t0 > DARK_AFTER_MS * 1000) {
            /* animations off -> dark -> freeze the loop */
            ui_home_strobe(false);
            panel_backlight_fade(0, OFF_STEP);
            lvgl_suspend(true);
            s_stage = ST_ASLEEP;
        }
        vTaskDelay(pdMS_TO_TICKS(SLEEP_TICK_MS));
    }
}

void ui_sleep_start(void)
{
    xTaskCreatePinnedToCore(sleep_task, "sleep", 4096, NULL, 3, NULL, 0);
}
