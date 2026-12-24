/* Host-only test for the P4 wheel command policy (see wheel_cmd.c).
 *
 * Pure C, no ESP-IDF: wheel_cmd.c is compiled straight into the host test.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "wheel_cmd.h"

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);             \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static bool cmd_eq(wheel_cmd_t cmd, float linear, float yaw)
{
    return cmd.linear_mps == linear && cmd.yaw_rate_radps == yaw;
}

#define CHECK_CMD(cmd, exp_linear, exp_yaw, ...)                               \
    do {                                                                       \
        if (!cmd_eq((cmd), (exp_linear), (exp_yaw))) {                         \
            fprintf(stderr, "  FAIL %s:%d: got {%.3f, %.3f}, expected "        \
                            "{%.3f, %.3f}: ",                                  \
                    __FILE__, __LINE__, (double)(cmd).linear_mps,              \
                    (double)(cmd).yaw_rate_radps, (double)(exp_linear),        \
                    (double)(exp_yaw));                                        \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static void init_state(wheel_cmd_state_t *st)
{
    wheel_cmd_init(st);
    st->face_since_ms = 999u;
    st->face_dir = 7;
    st->timed_out = true;
}

/* movement off blocks both action spin and far-face forward. */
static int test_movement_off_blocks_motion(void)
{
    wheel_cmd_state_t st;
    init_state(&st);

    for (uint32_t t = 0; t < 5000; t += 20) {
        wheel_cmd_t cmd =
            wheel_cmd_update(&st, t, false, true, true, 170);
        CHECK_CMD(cmd, 0.0f, 0.0f, "movement off + action at t=%u", t);
        cmd = wheel_cmd_update(&st, t, false, false, true, 170);
        CHECK_CMD(cmd, 0.0f, 0.0f, "movement off + far face at t=%u", t);
    }
    return 0;
}

/* movement on + action active + far face -> spin in place. */
static int test_action_spins_in_place(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_t cmd = wheel_cmd_update(&st, 0, true, true, true, 170);
    CHECK_CMD(cmd, 0.0f, WHEEL_CMD_SPIN_YAW_RADPS, "action spin far face");
    CHECK(cmd.yaw_rate_radps == 2.5f, "spin yaw is 2.5");
    CHECK(cmd.linear_mps == 0.0f, "spin has no linear motion");

    cmd = wheel_cmd_update(&st, 20, true, true, true, 360);
    CHECK_CMD(cmd, 0.0f, WHEEL_CMD_SPIN_YAW_RADPS, "action spin close face");

    cmd = wheel_cmd_update(&st, 40, true, true, false, 0);
    CHECK_CMD(cmd, 0.0f, WHEEL_CMD_SPIN_YAW_RADPS, "action spin no face");
    return 0;
}

/* Far locked face moves forward, close locked face moves backward. */
static int test_locked_face_directions(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_t cmd = wheel_cmd_update(&st, 0, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far locked face");
    CHECK(cmd.linear_mps == 0.25f, "forward speed is 0.25");

    wheel_cmd_update(&st, 20, true, false, true, 250);
    cmd = wheel_cmd_update(&st, 40, true, false, true, 360);
    CHECK_CMD(cmd, -WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "close locked face");
    CHECK(cmd.linear_mps == -0.25f, "backward speed is -0.25");
    return 0;
}

/* In-range, absent, or unlocked faces produce no motion. */
static int test_stop_conditions(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    const int in_range[] = {180, 250, 350};
    for (size_t i = 0; i < sizeof(in_range) / sizeof(in_range[0]); i++) {
        wheel_cmd_t cmd =
            wheel_cmd_update(&st, 0, true, false, true, in_range[i]);
        CHECK_CMD(cmd, 0.0f, 0.0f, "in-range nw=%d", in_range[i]);
    }

    wheel_cmd_t cmd = wheel_cmd_update(&st, 20, true, false, false, 0);
    CHECK_CMD(cmd, 0.0f, 0.0f, "no face, nw=0");

    cmd = wheel_cmd_update(&st, 40, true, false, false, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "unlocked far face");

    cmd = wheel_cmd_update(&st, 60, true, false, true, 0);
    CHECK_CMD(cmd, 0.0f, 0.0f, "locked nw=0");

    cmd = wheel_cmd_update(&st, 80, true, false, true, -50);
    CHECK_CMD(cmd, 0.0f, 0.0f, "locked nw=-50");
    return 0;
}

/* Threshold edges: 179 forward, 180 stop, 350 stop, 351 backward. */
static int test_threshold_edges(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_t cmd = wheel_cmd_update(&st, 0, true, false, true, 179);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "nw=179 forward");

    cmd = wheel_cmd_update(&st, 20, true, false, true, 180);
    CHECK_CMD(cmd, 0.0f, 0.0f, "nw=180 stop");

    cmd = wheel_cmd_update(&st, 40, true, false, true, 350);
    CHECK_CMD(cmd, 0.0f, 0.0f, "nw=350 stop");

    cmd = wheel_cmd_update(&st, 60, true, false, true, 351);
    CHECK_CMD(cmd, -WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "nw=351 backward");
    return 0;
}

/* Face forward motion stops after 3 seconds. */
static int test_three_second_limit(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_t cmd = wheel_cmd_update(&st, 0, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far face at t=0");

    cmd = wheel_cmd_update(&st, 2999, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far face at t=2999");

    cmd = wheel_cmd_update(&st, 3000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "far face at t=3000");

    cmd = wheel_cmd_update(&st, 5000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "far face at t=5000");
    return 0;
}

/* Clearing the condition resets the timer for a fresh 3 s move. */
static int test_clear_condition_resets_timer(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_update(&st, 0, true, false, true, 170);
    wheel_cmd_t cmd = wheel_cmd_update(&st, 3000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "timed out far face");

    cmd = wheel_cmd_update(&st, 4000, true, false, true, 250);
    CHECK_CMD(cmd, 0.0f, 0.0f, "in-range clears timer");

    cmd = wheel_cmd_update(&st, 5000, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "fresh far face");
    cmd = wheel_cmd_update(&st, 7999, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "fresh far t=7999");
    cmd = wheel_cmd_update(&st, 8000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "fresh far timed out t=8000");

    /* Also reset by absence / unlocking of the face. */
    cmd = wheel_cmd_update(&st, 9000, true, false, false, 0);
    CHECK_CMD(cmd, 0.0f, 0.0f, "no locked face clears timer");

    cmd = wheel_cmd_update(&st, 10000, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "fresh far after unlock");
    cmd = wheel_cmd_update(&st, 12999, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "after unlock t=12999");
    cmd = wheel_cmd_update(&st, 13000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "after unlock timed out t=13000");
    return 0;
}

/* Changing direction resets the timer and gives a fresh 3 s. */
static int test_direction_change_resets_timer(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_update(&st, 0, true, false, true, 170);
    wheel_cmd_t cmd = wheel_cmd_update(&st, 2500, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far face t=2500");

    cmd = wheel_cmd_update(&st, 2500, true, false, true, 360);
    CHECK_CMD(cmd, -WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f,
              "close face switches direction");
    cmd = wheel_cmd_update(&st, 5499, true, false, true, 360);
    CHECK_CMD(cmd, -WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "backward t=5499");
    cmd = wheel_cmd_update(&st, 5500, true, false, true, 360);
    CHECK_CMD(cmd, 0.0f, 0.0f, "backward timed out t=5500");
    return 0;
}

/* Higher-priority spin / movement-off interrupts reset the face timer. */
static int test_priority_interrupts_reset_timer(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_update(&st, 0, true, false, true, 170);
    wheel_cmd_t cmd = wheel_cmd_update(&st, 2000, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far face before spin");

    cmd = wheel_cmd_update(&st, 2000, true, true, true, 170);
    CHECK_CMD(cmd, 0.0f, WHEEL_CMD_SPIN_YAW_RADPS, "spin interrupts face");

    cmd = wheel_cmd_update(&st, 3000, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f,
              "far face after spin gets fresh timer");
    cmd = wheel_cmd_update(&st, 5999, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "post-spin t=5999");
    cmd = wheel_cmd_update(&st, 6000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "post-spin timed out t=6000");

    cmd = wheel_cmd_update(&st, 7000, false, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "movement off interrupts face");
    cmd = wheel_cmd_update(&st, 8000, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f,
              "far face after movement off gets fresh timer");
    cmd = wheel_cmd_update(&st, 10999, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f,
              "post-movement-off t=10999");
    cmd = wheel_cmd_update(&st, 11000, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "post-movement-off timed out t=11000");
    return 0;
}

/* Timer arithmetic wraps safely across the 32-bit millisecond counter. */
static int test_wrap_safe_timer(void)
{
    wheel_cmd_state_t st;
    wheel_cmd_init(&st);

    wheel_cmd_update(&st, UINT32_MAX - 499u, true, false, true, 170);
    wheel_cmd_t cmd = wheel_cmd_update(&st, 500u, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "far face across wrap");
    cmd = wheel_cmd_update(&st, 2499u, true, false, true, 170);
    CHECK_CMD(cmd, WHEEL_CMD_MOVE_LINEAR_MPS, 0.0f, "wrap t=2499");
    cmd = wheel_cmd_update(&st, 2500u, true, false, true, 170);
    CHECK_CMD(cmd, 0.0f, 0.0f, "wrap timed out t=2500");
    return 0;
}

int main(void)
{
    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"movement off blocks motion", test_movement_off_blocks_motion},
        {"action spins in place", test_action_spins_in_place},
        {"locked face directions", test_locked_face_directions},
        {"stop conditions", test_stop_conditions},
        {"threshold edges", test_threshold_edges},
        {"three second limit", test_three_second_limit},
        {"clear condition resets timer", test_clear_condition_resets_timer},
        {"direction change resets timer", test_direction_change_resets_timer},
        {"priority interrupts reset timer", test_priority_interrupts_reset_timer},
        {"wrap safe timer", test_wrap_safe_timer},
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int rc = tests[i].fn();
        if (rc == 0) {
            printf("PASS %s\n", tests[i].name);
        } else {
            printf("FAIL %s\n", tests[i].name);
            failed++;
        }
    }
    if (failed != 0) {
        fprintf(stderr, "%d test(s) failed\n", failed);
        return 1;
    }
    printf("All wheel_cmd tests passed\n");
    return 0;
}
