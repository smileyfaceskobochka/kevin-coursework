/* Voice-activity detector for the local microphone (see mic_vad.h).
 *
 * Enters at effective_threshold + 3 dB and releases after staying below
 * effective_threshold - 3 dB for 600 ms. The auto noise floor is clamped
 * to -80..-30 dBFS and feeds effective_threshold = clamp(noise + 12, -70,
 * -20). */
#include "mic_vad.h"

#include <stddef.h>

#define VAD_HOLD_US          600000  /* keep listening after the last word   */
#define VAD_ENTER_DB         3.0f    /* enter at effective threshold + 3 dB  */
#define VAD_EXIT_DB          3.0f    /* release below effective threshold -3 */
#define VAD_AUTO_MARGIN_DB   12.0f   /* auto threshold above noise floor     */
#define VAD_NOISE_ALPHA_DOWN 0.20f   /* fast fall: ~100 ms at 20 ms frames   */
#define VAD_NOISE_ALPHA_UP   0.02f   /* slow rise: ~1 s at 20 ms frames      */
#define VAD_NOISE_ALPHA_LISTEN 0.005f /* very slow rise while open, so a    */
                                      /* room louder than the initial gate  */
                                      /* cannot latch listening forever     */
#define VAD_THRESHOLD_MIN    (-70.0f)
#define VAD_THRESHOLD_MAX    (-20.0f)
#define VAD_NOISE_MIN        (-80.0f)
#define VAD_NOISE_MAX        (-30.0f)
#define VAD_LEVEL_MIN        (-96.0f)
#define VAD_LEVEL_MAX        0.0f
#define VAD_NOISE_INIT       (-70.0f)

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float effective_threshold(const mic_vad_cfg_t *cfg, float noise)
{
    if (cfg->auto_threshold) {
        return clampf(noise + VAD_AUTO_MARGIN_DB, VAD_THRESHOLD_MIN,
                      VAD_THRESHOLD_MAX);
    }
    return clampf(cfg->manual_threshold_db, VAD_THRESHOLD_MIN,
                  VAD_THRESHOLD_MAX);
}

void mic_vad_init(mic_vad_state_t *s, const mic_vad_cfg_t *cfg, int64_t now_us)
{
    if (s == NULL) {
        return;
    }

    (void)now_us;
    s->listening = false;
    s->noise_dbfs = clampf(VAD_NOISE_INIT, VAD_NOISE_MIN, VAD_NOISE_MAX);
    s->quiet_since_us = 0;
    s->threshold_dbfs = cfg != NULL ? effective_threshold(cfg, s->noise_dbfs)
                                    : VAD_THRESHOLD_MIN;
}

bool mic_vad_process(mic_vad_state_t *s, const mic_vad_cfg_t *cfg,
                     float level_dbfs, int64_t now_us)
{
    if (s == NULL || cfg == NULL) {
        return false;
    }

    const float level = clampf(level_dbfs, VAD_LEVEL_MIN, VAD_LEVEL_MAX);

    /* While the gate is closed, a level below the threshold is room noise:
     * follow it slowly. While listening, auto mode still lets the floor
     * creep up very slowly so steady ambient noise above the initial gate
     * cannot latch the detector open; it never adapts downwards while open
     * (gaps between words are not a quieter room). Manual mode keeps the
     * noise estimate frozen while open. The floor stays within -80..-30. */
    if (!s->listening) {
        if (level < s->threshold_dbfs) {
            const float alpha = level < s->noise_dbfs
                                    ? VAD_NOISE_ALPHA_DOWN
                                    : VAD_NOISE_ALPHA_UP;
            s->noise_dbfs += alpha * (level - s->noise_dbfs);
        }
    } else if (cfg->auto_threshold && level > s->noise_dbfs) {
        s->noise_dbfs += VAD_NOISE_ALPHA_LISTEN * (level - s->noise_dbfs);
    }
    s->noise_dbfs = clampf(s->noise_dbfs, VAD_NOISE_MIN, VAD_NOISE_MAX);
    s->threshold_dbfs = effective_threshold(cfg, s->noise_dbfs);

    const float enter = s->threshold_dbfs + VAD_ENTER_DB;
    const float exit = s->threshold_dbfs - VAD_EXIT_DB;

    if (!s->listening) {
        if (level >= enter) {
            s->listening = true;
            s->quiet_since_us = 0;
        }
    } else if (level < exit) {
        if (s->quiet_since_us == 0) {
            s->quiet_since_us = now_us;
        } else if (now_us - s->quiet_since_us >= VAD_HOLD_US) {
            s->listening = false;
            s->quiet_since_us = 0;
        }
    } else {
        /* inside the hysteresis band: still part of the utterance */
        s->quiet_since_us = 0;
    }

    return s->listening;
}
