/* Host-only test for the microphone voice-activity detector (see mic_vad.c).
 *
 * Pure C, no ESP-IDF: mic_vad.c is compiled straight into the host test.
 * Times are microseconds, frames arrive every 20 ms like the capture task.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#include "mic_vad.h"

#define FRAME_US 20000

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: ", __FILE__, __LINE__);             \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static mic_vad_cfg_t manual_cfg(float threshold_db)
{
    mic_vad_cfg_t cfg = {
        .auto_threshold = false,
        .manual_threshold_db = threshold_db,
    };
    return cfg;
}

static mic_vad_cfg_t auto_cfg(void)
{
    mic_vad_cfg_t cfg = {
        .auto_threshold = true,
        .manual_threshold_db = -50.0f,
    };
    return cfg;
}

/* Silence stays idle, and the auto threshold settles towards the noise. */
static int test_silence_stays_idle(void)
{
    mic_vad_cfg_t cfg = auto_cfg();
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    const float threshold0 = s.threshold_dbfs;
    const float noise0 = s.noise_dbfs;

    for (int i = 0; i < 150; i++) {
        const bool listening =
            mic_vad_process(&s, &cfg, -90.0f, (int64_t)i * FRAME_US);
        CHECK(!listening, "silence triggered listening at frame %d", i);
    }

    CHECK(s.noise_dbfs < noise0 - 1.0f,
          "auto noise floor did not adapt: %.2f -> %.2f", noise0,
          s.noise_dbfs);
    CHECK(s.threshold_dbfs <= threshold0,
          "auto threshold rose on silence: %.2f -> %.2f", threshold0,
          s.threshold_dbfs);
    CHECK(!s.listening, "state listening after silence");
    return 0;
}

/* A single loud frame starts listening immediately. */
static int test_loud_frame_triggers(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-50.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    CHECK(!mic_vad_process(&s, &cfg, -80.0f, 0), "quiet frame triggered");
    CHECK(mic_vad_process(&s, &cfg, -30.0f, FRAME_US),
          "loud frame did not trigger");
    CHECK(s.listening, "state not listening after trigger");
    return 0;
}

/* Below the release threshold, listening is held for ~600 ms. */
static int test_hold_expires(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-50.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    CHECK(mic_vad_process(&s, &cfg, -40.0f, 0), "loud frame did not trigger");

    const int64_t quiet_t0 = FRAME_US;
    CHECK(mic_vad_process(&s, &cfg, -90.0f, quiet_t0),
          "first quiet frame dropped the hold early");
    CHECK(mic_vad_process(&s, &cfg, -90.0f, quiet_t0 + 590000),
          "hold expired before 600 ms");
    CHECK(!mic_vad_process(&s, &cfg, -90.0f, quiet_t0 + 610000),
          "hold did not expire after 600 ms");
    return 0;
}

/* Hysteresis: a level between threshold and release threshold neither
 * re-triggers nor starts the hold, so the state cannot chatter. */
static int test_hysteresis_prevents_chatter(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-50.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    CHECK(mic_vad_process(&s, &cfg, -40.0f, 0), "loud frame did not trigger");

    int64_t t = FRAME_US;
    for (int i = 0; i < 100; i++, t += FRAME_US) {
        CHECK(mic_vad_process(&s, &cfg, -52.0f, t),
              "hysteresis band dropped listening at frame %d", i);
    }

    /* Well below the release threshold the hold starts and then expires. */
    CHECK(mic_vad_process(&s, &cfg, -60.0f, t), "hold started too early");
    CHECK(mic_vad_process(&s, &cfg, -60.0f, t + 590000),
          "hold expired before 600 ms");
    CHECK(!mic_vad_process(&s, &cfg, -60.0f, t + 610000),
          "hold did not expire");
    return 0;
}

/* Auto mode tracks the noise floor in both directions and derives the
 * threshold from it. */
static int test_auto_adapts_noise_floor(void)
{
    mic_vad_cfg_t cfg = auto_cfg();
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    int64_t t = 0;
    for (int i = 0; i < 300; i++, t += FRAME_US) {
        CHECK(!mic_vad_process(&s, &cfg, -75.0f, t),
              "quiet noise triggered listening");
    }
    CHECK(fabsf(s.noise_dbfs - (-75.0f)) < 1.5f,
          "noise floor did not settle at -75: %.2f", s.noise_dbfs);
    const float low_threshold = s.threshold_dbfs;
    CHECK(low_threshold > s.noise_dbfs + 5.0f,
          "auto threshold %.2f not above noise %.2f", low_threshold,
          s.noise_dbfs);

    /* Louder steady room noise (still below the current threshold) moves
     * the floor up, and the threshold follows. */
    for (int i = 0; i < 400; i++, t += FRAME_US) {
        CHECK(!mic_vad_process(&s, &cfg, -70.0f, t),
              "rising noise triggered listening");
    }
    CHECK(s.noise_dbfs > -72.0f, "noise floor did not rise: %.2f",
          s.noise_dbfs);
    CHECK(s.threshold_dbfs > low_threshold + 1.0f,
          "auto threshold did not follow the floor: %.2f -> %.2f",
          low_threshold, s.threshold_dbfs);
    return 0;
}

/* Manual mode keeps its threshold regardless of the noise floor. */
static int test_manual_ignores_noise_floor(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-45.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    CHECK(fabsf(s.threshold_dbfs - (-45.0f)) < 0.01f,
          "manual threshold not used at init: %.2f", s.threshold_dbfs);

    int64_t t = 0;
    for (int i = 0; i < 300; i++, t += FRAME_US) {
        CHECK(!mic_vad_process(&s, &cfg, -75.0f, t),
              "quiet noise triggered listening");
    }

    CHECK(fabsf(s.threshold_dbfs - (-45.0f)) < 0.01f,
          "manual threshold moved with the noise floor: %.2f",
          s.threshold_dbfs);

    /* A level in the hysteresis band must not trigger either. */
    CHECK(!mic_vad_process(&s, &cfg, -50.0f, t),
          "manual mode triggered below its threshold");
    return 0;
}

/* Out-of-range manual thresholds are clamped to -70..-20 dBFS. */
static int test_manual_threshold_clamps(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-100.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);
    CHECK(fabsf(s.threshold_dbfs - (-70.0f)) < 0.01f,
          "low manual threshold not clamped: %.2f", s.threshold_dbfs);

    cfg.manual_threshold_db = -5.0f;
    CHECK(!mic_vad_process(&s, &cfg, -80.0f, FRAME_US),
          "clamped threshold triggered on silence");
    CHECK(fabsf(s.threshold_dbfs - (-20.0f)) < 0.01f,
          "high manual threshold not clamped: %.2f", s.threshold_dbfs);

    cfg.manual_threshold_db = -55.0f;
    CHECK(!mic_vad_process(&s, &cfg, -80.0f, 2 * FRAME_US),
          "in-range threshold triggered on silence");
    CHECK(fabsf(s.threshold_dbfs - (-55.0f)) < 0.01f,
          "in-range threshold changed: %.2f", s.threshold_dbfs);
    return 0;
}

/* Auto thresholds also stay inside -70..-20 dBFS. */
static int test_auto_threshold_clamps(void)
{
    mic_vad_cfg_t cfg = auto_cfg();
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    for (int i = 0; i < 300; i++) {
        (void)mic_vad_process(&s, &cfg, -95.0f, (int64_t)i * FRAME_US);
        CHECK(s.threshold_dbfs >= -70.0f,
              "auto threshold below -70: %.2f", s.threshold_dbfs);
    }
    return 0;
}

/* Auto mode must not latch when the room noise starts above the initial
 * threshold: the floor keeps adapting until the threshold clears it. */
static int test_auto_recovers_from_ambient_latch(void)
{
    mic_vad_cfg_t cfg = auto_cfg();
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    bool listening = true;
    int64_t t = 0;
    for (int i = 0; i < 500; i++, t += FRAME_US) {
        listening = mic_vad_process(&s, &cfg, -45.0f, t);
    }
    CHECK(!listening, "auto VAD stayed latched on steady ambient noise");
    CHECK(s.noise_dbfs > -52.0f, "noise floor did not climb to the room: %.2f",
          s.noise_dbfs);
    CHECK(s.threshold_dbfs > s.noise_dbfs, "threshold below noise: %.2f",
          s.threshold_dbfs);
    return 0;
}

/* Enter threshold is eff + 3 dB, release threshold is eff - 3 dB:
 * 2 dB around the threshold stays in the hysteresis band. */
static int test_enter_release_boundaries(void)
{
    mic_vad_cfg_t cfg = manual_cfg(-50.0f);
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);

    /* eff + 2 dB (-48) must stay idle. */
    int64_t t = 0;
    for (int i = 0; i < 100; i++, t += FRAME_US) {
        CHECK(!mic_vad_process(&s, &cfg, -48.0f, t),
              "level at eff + 2 dB triggered at frame %d", i);
    }

    /* eff + 3 dB (-47) enters listening. */
    CHECK(mic_vad_process(&s, &cfg, -47.0f, t), "eff + 3 dB did not enter");

    /* eff - 2 dB (-52) is inside the release band: listening holds and the
     * quiet timer is not started. */
    for (int i = 0; i < 100; i++, t += FRAME_US) {
        CHECK(mic_vad_process(&s, &cfg, -52.0f, t),
              "eff - 2 dB dropped listening at frame %d", i);
    }

    /* eff - 4 dB (-54) starts the hold; it expires after ~600 ms. */
    CHECK(mic_vad_process(&s, &cfg, -54.0f, t),
          "eff - 4 dB dropped listening immediately");
    CHECK(mic_vad_process(&s, &cfg, -54.0f, t + 590000),
          "hold expired before 600 ms");
    CHECK(!mic_vad_process(&s, &cfg, -54.0f, t + 610000),
          "hold did not expire after 600 ms");
    return 0;
}

/* Auto noise floor is clamped to -80..-30 dBFS at both ends. */
static int test_noise_floor_bounds(void)
{
    mic_vad_cfg_t cfg = auto_cfg();
    mic_vad_state_t s;
    mic_vad_init(&s, &cfg, 0);
    CHECK(s.noise_dbfs >= -80.0f && s.noise_dbfs <= -30.0f,
          "initial noise floor out of bounds: %.2f", s.noise_dbfs);

    int64_t t = 0;
    for (int i = 0; i < 200; i++, t += FRAME_US) {
        CHECK(!mic_vad_process(&s, &cfg, -95.0f, t),
              "silence triggered listening");
        CHECK(s.noise_dbfs >= -80.0f, "noise floor fell below -80: %.2f",
              s.noise_dbfs);
    }
    CHECK(fabsf(s.noise_dbfs - (-80.0f)) < 0.01f,
          "noise floor did not clamp at -80: %.2f", s.noise_dbfs);
    CHECK(fabsf(s.threshold_dbfs - (-68.0f)) < 0.01f,
          "threshold at -80 noise should be -68: %.2f", s.threshold_dbfs);

    /* Drive the floor up with a loud sustained level; it must stop at -30
     * (threshold clamp -20), not drift above. */
    for (int i = 0; i < 600; i++, t += FRAME_US) {
        (void)mic_vad_process(&s, &cfg, -10.0f, t);
        CHECK(s.noise_dbfs <= -30.0f, "noise floor rose above -30: %.2f",
              s.noise_dbfs);
    }
    CHECK(fabsf(s.noise_dbfs - (-30.0f)) < 0.01f,
          "noise floor did not clamp at -30: %.2f", s.noise_dbfs);
    CHECK(fabsf(s.threshold_dbfs - (-20.0f)) < 0.01f,
          "threshold at -30 noise should clamp to -20: %.2f",
          s.threshold_dbfs);
    return 0;
}

typedef struct {
    const char *name;
    int (*fn)(void);
} scenario_t;

int main(void)
{
    static const scenario_t scenarios[] = {
        {"silence stays idle", test_silence_stays_idle},
        {"loud frame triggers", test_loud_frame_triggers},
        {"hold expires after 600 ms", test_hold_expires},
        {"hysteresis prevents chatter", test_hysteresis_prevents_chatter},
        {"auto adapts noise floor", test_auto_adapts_noise_floor},
        {"manual ignores noise floor", test_manual_ignores_noise_floor},
        {"manual threshold clamps", test_manual_threshold_clamps},
        {"auto threshold clamps", test_auto_threshold_clamps},
        {"auto recovers from ambient latch", test_auto_recovers_from_ambient_latch},
        {"enter/release boundaries", test_enter_release_boundaries},
        {"noise floor bounds", test_noise_floor_bounds},
    };

    int failures = 0;
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
        if (scenarios[i].fn() == 0) {
            printf("PASS %s\n", scenarios[i].name);
        } else {
            printf("FAIL %s\n", scenarios[i].name);
            failures++;
        }
    }

    if (failures == 0) {
        printf("All mic VAD tests passed.\n");
    }
    return failures == 0 ? 0 : 1;
}
