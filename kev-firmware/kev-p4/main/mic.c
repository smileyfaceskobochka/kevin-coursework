/* Local microphone capture: I2S0 RX + ES8311 control via the LP mailbox.
 *
 * Wiring (ESP32-P4 <=> ES8311):
 *   MCLK GPIO13, BCLK GPIO12, WS/LRCK GPIO10, DIN GPIO11 (codec ASDOUT),
 *   DOUT GPIO9 (codec DSDIN, unused: playback is not implemented).
 *   PA enable GPIO53 is driven low; playback is not implemented.
 *   The codec sits on the panel I2C bus (0x18) owned by the LP core, so all
 *   register writes go through LP_CMD_AUD_* after the LP takeover. A GT911
 *   fallback leaves the bus on the HP core (no LP link): the mic is then
 *   reported unavailable instead of reaching for the LP-owned bus.
 *
 * Clocking: MCLK = 384 x 16 kHz = 6.144 MHz, 16-bit stereo I2S slots.
 * ES8311 ADCDAT_SEL=5 (0x44=0x58) places the mono ADC on slot 0 and DACR
 * (silent while the DAC is off) on slot 1, so the RX task takes slot 0.
 *
 * The capture task reads 20 ms stereo frames, extracts the mono mic lane,
 * computes its RMS dBFS, runs the VAD and pushes 20 ms mono little-endian
 * frames into an 8-frame message-buffer ring (oldest dropped on overflow)
 * for the RTSP audio pump. */
#include "mic.h"

#include <math.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "lp_link.h"
#include "lp_periph.h"
#include "mic_vad.h"
#include "settings.h"

#define MIC_I2S_PORT       I2S_NUM_0
#define MIC_PIN_MCLK       13
#define MIC_PIN_BCLK       12
#define MIC_PIN_WS         10
#define MIC_PIN_DIN        11
#define MIC_PIN_DOUT       9
#define MIC_PIN_PA         53

#define MIC_SAMPLE_RATE    16000
#define MIC_FRAME_SAMPLES  320                 /* 20 ms mono              */
#define MIC_FRAME_BYTES    (MIC_FRAME_SAMPLES * (int)sizeof(int16_t))
#define MIC_RING_FRAMES    8

#define MIC_TASK_NAME      "mic"
#define MIC_TASK_STACK     4096
#define MIC_TASK_PRIO      4
#define MIC_TASK_CORE      1
#define MIC_READ_TIMEOUT   pdMS_TO_TICKS(100)

#define MIC_DBFS_FLOOR     (-96.0f)

static const char *TAG = "mic";

static i2s_chan_handle_t s_rx;
static SemaphoreHandle_t s_lock;
static MessageBufferHandle_t s_ring;

static bool s_started;
static volatile bool s_available;
static volatile bool s_capture_enabled;
static int s_desired_gain = 60;
static int s_applied_gain = -1;

/* Protected by s_lock. The VAD state is only touched by the capture task
 * and the stop/start path, both under s_lock. */
static mic_vad_cfg_t s_cfg = {
    .auto_threshold = true,
    .manual_threshold_db = -50.0f,
};
static mic_vad_state_t s_vad;
static mic_status_t s_status = {
    .active = false,
    .listening = false,
    .auto_threshold = true,
    .level_dbfs = MIC_DBFS_FLOOR,
    .noise_dbfs = -70.0f,
    .threshold_dbfs = -58.0f,
};

/* Task-private frame buffers (single capture task), kept off the stack. */
static int16_t s_rx_buf[MIC_FRAME_SAMPLES * 2];
static int16_t s_mono_buf[MIC_FRAME_SAMPLES];

static int clamp_gain(int gain)
{
    return gain < 0 ? 0 : (gain > 100 ? 100 : gain);
}

static int clamp_threshold(int db)
{
    return db < -70 ? -70 : (db > -20 ? -20 : db);
}

static float frame_dbfs(const int16_t *mono)
{
    float sum = 0.0f;
    for (size_t i = 0; i < MIC_FRAME_SAMPLES; i++) {
        const float v = (float)mono[i] / 32768.0f;
        sum += v * v;
    }
    const float rms = sqrtf(sum / (float)MIC_FRAME_SAMPLES);
    /* log10f(0) is -inf; the floor keeps the status readable. */
    float db = 20.0f * log10f(rms + 1e-9f);
    if (!(db > MIC_DBFS_FLOOR)) {
        db = MIC_DBFS_FLOOR;
    } else if (db > 0.0f) {
        db = 0.0f;
    }
    return db;
}

static void push_frame(const int16_t *mono)
{
    if (s_ring == NULL) {
        return;
    }
    if (xMessageBufferSend(s_ring, mono, MIC_FRAME_BYTES, 0) ==
        MIC_FRAME_BYTES) {
        return;
    }
    /* Ring full: drop the oldest frame, then enqueue this one. */
    int16_t drop[MIC_FRAME_SAMPLES];
    (void)xMessageBufferReceive(s_ring, drop, sizeof(drop), 0);
    (void)xMessageBufferSend(s_ring, mono, MIC_FRAME_BYTES, 0);
}

static void mic_task(void *arg)
{
    (void)arg;
    size_t mono_len = 0;
    int read_errors = 0;

    for (;;) {
        if (!s_capture_enabled || !s_available) {
            mono_len = 0;
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        size_t got = 0;
        const esp_err_t err = i2s_channel_read(s_rx, s_rx_buf,
                                               sizeof(s_rx_buf), &got,
                                               MIC_READ_TIMEOUT);
        if (err != ESP_OK) {
            if (!s_capture_enabled) {
                continue;
            }
            if (read_errors < 3 && err != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "i2s read failed: %s", esp_err_to_name(err));
                read_errors++;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        read_errors = 0;

        const size_t stereo_frames = got / (2 * sizeof(int16_t));
        for (size_t i = 0;
             i < stereo_frames && mono_len < MIC_FRAME_SAMPLES; i++) {
            /* Slot 0 is the codec's mono ADC (0x44=0x58). */
            s_mono_buf[mono_len++] = s_rx_buf[2 * i];
        }
        if (mono_len < MIC_FRAME_SAMPLES) {
            continue;
        }
        mono_len = 0;

        const float db = frame_dbfs(s_mono_buf);
        const int64_t now_us = esp_timer_get_time();

        xSemaphoreTake(s_lock, portMAX_DELAY);
        const bool listening = mic_vad_process(&s_vad, &s_cfg, db, now_us);
        s_status.active = s_capture_enabled && s_available;
        s_status.listening = listening;
        s_status.auto_threshold = s_cfg.auto_threshold;
        s_status.level_dbfs = db;
        s_status.noise_dbfs = s_vad.noise_dbfs;
        s_status.threshold_dbfs = s_vad.threshold_dbfs;
        xSemaphoreGive(s_lock);

        push_frame(s_mono_buf);
    }
}

void mic_apply_settings(void)
{
    settings_init();
    const settings_t *st = settings_get();
    const int gain = clamp_gain((int)st->mic_gain);
    const int threshold = clamp_threshold((int)st->mic_threshold_db);
    const bool auto_threshold = st->mic_threshold_mode == 0;

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    s_cfg.auto_threshold = auto_threshold;
    s_cfg.manual_threshold_db = (float)threshold;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    s_desired_gain = gain;

    if (s_started && s_available && gain != s_applied_gain &&
        lp_link_running()) {
        /* Async post: a slider drag must not wait on the LP ack. */
        lp_link_cmd(LP_CMD_AUD_GAIN, (uint32_t)gain, 0, false);
        s_applied_gain = gain;
    }
}

void mic_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;

    s_lock = xSemaphoreCreateMutex();
    /* Each message carries a small length header inside the buffer. */
    s_ring = xMessageBufferCreate(MIC_RING_FRAMES *
                                  (MIC_FRAME_BYTES + sizeof(size_t)));
    if (s_lock == NULL || s_ring == NULL) {
        ESP_LOGW(TAG, "microphone allocation failed - unavailable");
        return;
    }
    mic_apply_settings();

    /* PA enable line: playback is not implemented, keep the amplifier off. */
    const gpio_config_t pa_cfg = {
        .pin_bit_mask = 1ULL << MIC_PIN_PA,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t pa_err = gpio_config(&pa_cfg);
    if (pa_err == ESP_OK) {
        gpio_set_level(MIC_PIN_PA, 0);
    } else {
        ESP_LOGW(TAG, "PA pin config failed: %s", esp_err_to_name(pa_err));
    }

    if (!lp_link_running()) {
        ESP_LOGW(TAG, "LP core not running (GT911 fallback?) - microphone "
                      "unavailable");
        return;
    }

    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(MIC_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = MIC_FRAME_SAMPLES;
    esp_err_t err = i2s_new_channel(&chan_cfg, NULL, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        s_rx = NULL;
        return;
    }

    const i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = MIC_SAMPLE_RATE,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_384,
        },
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = MIC_PIN_MCLK,
            .bclk = MIC_PIN_BCLK,
            .ws = MIC_PIN_WS,
            .dout = MIC_PIN_DOUT,
            .din = MIC_PIN_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    err = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2s std init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = NULL;
        return;
    }

    /* Start the clocks before the codec init: ES8311 needs MCLK. */
    err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2s enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = NULL;
        return;
    }

    const uint32_t init_result =
        lp_link_cmd(LP_CMD_AUD_INIT, (uint32_t)s_desired_gain, 0, true);
    volatile lp_periph_shared_t *sh = lp_periph_shared();
    if (init_result == 0 || !sh->aud_ok || !sh->aud_ready) {
        ESP_LOGW(TAG,
                 "ES8311 init failed (result %u aud_ok %u aud_ready %u) - "
                 "microphone unavailable",
                 (unsigned)init_result, (unsigned)sh->aud_ok,
                 (unsigned)sh->aud_ready);
        i2s_channel_disable(s_rx);
        return;
    }
    s_applied_gain = s_desired_gain;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    mic_vad_init(&s_vad, &s_cfg, esp_timer_get_time());
    s_status.active = true;
    s_status.listening = false;
    s_status.auto_threshold = s_cfg.auto_threshold;
    s_status.level_dbfs = MIC_DBFS_FLOOR;
    s_status.noise_dbfs = s_vad.noise_dbfs;
    s_status.threshold_dbfs = s_vad.threshold_dbfs;
    xSemaphoreGive(s_lock);

    s_available = true;
    s_capture_enabled = true;

    if (xTaskCreatePinnedToCore(mic_task, MIC_TASK_NAME, MIC_TASK_STACK, NULL,
                                MIC_TASK_PRIO, NULL, MIC_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to start capture task");
        s_available = false;
        s_capture_enabled = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_status.active = false;
        xSemaphoreGive(s_lock);
        i2s_channel_disable(s_rx);
        return;
    }

    ESP_LOGI(TAG, "microphone capture started (gain %d%%, 16 kHz mono)",
             s_desired_gain);
}

void mic_set_capture_enabled(bool on)
{
    if (!s_started) {
        s_capture_enabled = false;
        return;
    }

    if (!on) {
        if (!s_capture_enabled) {
            return;
        }
        s_capture_enabled = false;
        if (s_rx != NULL && s_available) {
            const esp_err_t err = i2s_channel_disable(s_rx);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "i2s disable failed: %s",
                         esp_err_to_name(err));
            }
        }
        mic_flush_pcm();
        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_status.active = false;
            s_status.listening = false;
            s_status.level_dbfs = MIC_DBFS_FLOOR;
            xSemaphoreGive(s_lock);
        }
        if (lp_link_running()) {
            lp_link_cmd(LP_CMD_AUD_ENABLE, 0, 0, false);
        }
        return;
    }

    if (!s_available || s_capture_enabled) {
        return;
    }

    mic_flush_pcm();
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        mic_vad_init(&s_vad, &s_cfg, esp_timer_get_time());
        s_status.active = true;
        s_status.listening = false;
        s_status.auto_threshold = s_cfg.auto_threshold;
        s_status.level_dbfs = MIC_DBFS_FLOOR;
        s_status.noise_dbfs = s_vad.noise_dbfs;
        s_status.threshold_dbfs = s_vad.threshold_dbfs;
        xSemaphoreGive(s_lock);
    }

    const esp_err_t err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2s re-enable failed: %s", esp_err_to_name(err));
        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_status.active = false;
            xSemaphoreGive(s_lock);
        }
        return;
    }
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_AUD_ENABLE, 1, 0, false);
    }
    s_capture_enabled = true;
}

bool mic_capture_enabled(void)
{
    return s_started && s_available && s_capture_enabled;
}

bool mic_listening(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool listening = s_status.listening;
    xSemaphoreGive(s_lock);
    return listening;
}

void mic_get_status(mic_status_t *out)
{
    if (out == NULL) {
        return;
    }
    if (s_lock == NULL) {
        *out = s_status;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

bool mic_read_pcm(int16_t *dst, size_t max_samples, size_t *out_samples,
                  uint32_t timeout_ms)
{
    if (out_samples != NULL) {
        *out_samples = 0;
    }
    if (dst == NULL || max_samples == 0 || out_samples == NULL ||
        s_ring == NULL || !s_available || !s_capture_enabled) {
        return false;
    }

    int16_t frame[MIC_FRAME_SAMPLES];
    const size_t got = xMessageBufferReceive(s_ring, frame, sizeof(frame),
                                             pdMS_TO_TICKS(timeout_ms));
    if (got != (size_t)MIC_FRAME_BYTES) {
        return false;
    }

    const size_t n = max_samples < MIC_FRAME_SAMPLES ? max_samples
                                                     : MIC_FRAME_SAMPLES;
    memcpy(dst, frame, n * sizeof(int16_t));
    *out_samples = n;
    return true;
}

void mic_flush_pcm(void)
{
    if (s_ring != NULL) {
        xMessageBufferReset(s_ring);
    }
}
