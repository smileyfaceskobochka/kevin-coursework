/* Robot eye expressions + gaze.
 *
 * Port of robot_eye_expressions_gaze.html: two capsule eyes on the pill,
 * 13 expressions as per-eye parameters (position, size, lid, tilt,
 * cheek), tweened with the same 380 ms ease-in-out. On top of every
 * expression the eyes GAZE toward the touch point (dx += gx*60,
 * dy += gy*38, w narrows 10% at |gx|=1, smoothed 0.18/tick, damped for
 * Sleeping); without a finger they wander on small saccades and idle
 * blinks (semi-random, 2.5..6 s) keep them alive - the eyes are always
 * dynamic. In sleep mode (ui_eyes_sleep) they tween to the Sleeping
 * pose and all idle life stops. Each eye is ONE ARGB8888 compositor
 * texture (transparent outside the capsule) re-rendered by the CPU only
 * while animating; the PPA blends it over the composited scene
 * (registered after the home objects, so it draws on top of the pill).
 *
 * Expressions (indexes into ui_eyes_set):
 *   0 Neutral     1 Blink      2 Happy      3 Sad
 *   4 Angry       5 Surprised  6 Sleepy     7 Thinking
 *   8 Wink        9 Listening 10 Look left 11 Suspicious
 *  12 Sleeping
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Expression indexes (ui_eyes_set). */
enum {
    UI_EYES_NEUTRAL = 0,
    UI_EYES_BLINK = 1,
    UI_EYES_HAPPY = 2,
    UI_EYES_SAD = 3,
    UI_EYES_ANGRY = 4,
    UI_EYES_SURPRISED = 5,
    UI_EYES_SLEEPY = 6,
    UI_EYES_THINKING = 7,
    UI_EYES_WINK = 8,
    UI_EYES_LISTENING = 9,
    UI_EYES_LOOK_LEFT = 10,
    UI_EYES_SUSPICIOUS = 11,
    UI_EYES_SLEEPING = 12,
};

void ui_eyes_init(void);
void ui_eyes_set(int expr);

/* External gaze source (motion/face tracking): on=true looks at (gx,gy)
 * in [-1..1] instead of the touch point and idle saccades; on=false hands
 * the gaze back to touch + idle life. Smoothed exactly like touch gaze. */
void ui_eyes_look(bool on, float gx, float gy);
int ui_eyes_expr_count(void);
void ui_eyes_blink(void);
/* sleep step 1 - tired: on=true tweens to the Sleepy pose WITHOUT
 * changing the active expression (idle life keeps running); on=false
 * tweens back to the active expression. */
void ui_eyes_tired(bool on);

/* sleep transition: on=true -> tween to the dead-center closed pose
 * (Blink shape, gaze-free, Zzz overlay on) and stop all idle life;
 * on=false -> hide the overlay, resume idle life and tween back to the
 * active expression. Screen dim/off/loop-suspend live in sleep.c. */
void ui_eyes_sleep(bool on);

/* Screen visibility: false when leaving home (freeze + let the scene
 * switch's wipe erase the eyes), true when returning (force repaint). */
void ui_eyes_show(bool on);
