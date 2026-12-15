/*
 * kev-s3: differential head mechanism test.
 *
 * 2x JGA DC motors (with quadrature encoders) driven by one TC1508A dual
 * H-bridge module from an ESP32-S3. The two motors feed a mechanical
 * differential, so the head has two axes:
 *
 *   axis A = (cnt1 + cnt2) / 2   motors turn the SAME way
 *   axis B = (cnt1 - cnt2) / 2   motors turn OPPOSITE ways
 *
 * Keys (UART console, `idf.py monitor`):
 *   q/a  M1 fwd/rev        w/s  M2 fwd/rev
 *   z/c  both same dir     x/v  opposite dirs (and reversed)
 *   space stop             +/-  speed    r  reset counters
 *   e    stall guard on/off
 *
 * Signs at the top of this file exist because the physical mounting decides
 * them, not the code: flip M*_SIGN if a "+1" command turns that motor the
 * wrong way, flip E*_SIGN if its counter decreases while it turns "forward".
 * See README.md for the wiring table and the sign-tuning procedure.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/pulse_cnt.h"
#include "esp_system.h"
#include "esp_timer.h"

// ---- wiring ----
#define M1_IN1 4
#define M1_IN2 5
#define M2_IN1 6
#define M2_IN2 7
#define E1_A 12
#define E1_B 13
#define E2_A 14
#define E2_B 15

// flip a sign if a motor or its encoder runs the wrong way
#define M1_SIGN (+1)
#define M2_SIGN (+1)
#define E1_SIGN (+1)
#define E2_SIGN (+1)

// ---- tuning ----
#define PWM_FREQ   10000   // try 20000 if the motors whine
#define RAMP_STEP  10      // PWM counts per tick (0 to 255 in about 0.5 s)
#define DT_MS      20      // control tick
#define MIN_PWM    60      // stall check only above this PWM
#define MIN_COUNTS 2       // counts per tick that count as "moving"
#define STALL_MS   250     // no movement this long = stall
#define GRACE_MS   200     // ignore stalls right after a start

typedef struct {
    int in1, in2, sign, enc_sign;
    volatile int target, current;
    pcnt_unit_handle_t enc;
    int last_count, stalled_ms, grace_ms;
} motor_t;

static motor_t mot[2] = {
    { .in1 = M1_IN1, .in2 = M1_IN2, .sign = M1_SIGN, .enc_sign = E1_SIGN },
    { .in1 = M2_IN1, .in2 = M2_IN2, .sign = M2_SIGN, .enc_sign = E2_SIGN },
};

static volatile int spd = 140;
static volatile bool stall_guard = true;
static volatile bool stall_flag = false;
static volatile int stall_motor = 0;

// ---------- PWM ----------
static void pwm_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = PWM_FREQ, .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    for (int i = 0; i < 2; i++) {
        int pins[2] = { mot[i].in1, mot[i].in2 };
        for (int k = 0; k < 2; k++) {
            ledc_channel_config_t c = {
                .gpio_num = pins[k], .speed_mode = LEDC_LOW_SPEED_MODE,
                .channel = (ledc_channel_t)(i * 2 + k), .timer_sel = LEDC_TIMER_0,
                .duty = 0, .hpoint = 0,
            };
            ESP_ERROR_CHECK(ledc_channel_config(&c));
        }
    }
}

static void apply(int i, int v)
{
    int duty = abs(v) > 255 ? 255 : abs(v);
    ledc_channel_t c1 = (ledc_channel_t)(i * 2), c2 = (ledc_channel_t)(i * 2 + 1);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, c1, v > 0 ? duty : 0);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, c2, v < 0 ? duty : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, c1);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, c2);
}

static void stop_all(void)
{
    for (int i = 0; i < 2; i++) {
        mot[i].target = 0; mot[i].current = 0;
        mot[i].stalled_ms = 0; mot[i].grace_ms = GRACE_MS;
        apply(i, 0);
    }
}

// ---------- Encoders (hardware quadrature, x4) ----------
static pcnt_unit_handle_t encoder_init(int a, int b)
{
    gpio_set_pull_mode(a, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(b, GPIO_PULLUP_ONLY);
    // accum_count: pcnt_unit_get_count() adds back the wraps at the
    // +/-32000 limits, so the counters stay monotonic over a long test
    // instead of jumping by 64000 when a motor crosses a limit.
    pcnt_unit_config_t uc = { .high_limit = 32000, .low_limit = -32000,
                              .flags.accum_count = 1 };
    pcnt_unit_handle_t unit = NULL;
    ESP_ERROR_CHECK(pcnt_new_unit(&uc, &unit));
    pcnt_glitch_filter_config_t f = { .max_glitch_ns = 1000 };
    ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(unit, &f));
    pcnt_chan_config_t ca = { .edge_gpio_num = a, .level_gpio_num = b };
    pcnt_chan_config_t cb = { .edge_gpio_num = b, .level_gpio_num = a };
    pcnt_channel_handle_t cha = NULL, chb = NULL;
    ESP_ERROR_CHECK(pcnt_new_channel(unit, &ca, &cha));
    ESP_ERROR_CHECK(pcnt_new_channel(unit, &cb, &chb));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(cha,
        PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(cha,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE));
    ESP_ERROR_CHECK(pcnt_channel_set_edge_action(chb,
        PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE));
    ESP_ERROR_CHECK(pcnt_channel_set_level_action(chb,
        PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE));
    ESP_ERROR_CHECK(pcnt_unit_enable(unit));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(unit));
    ESP_ERROR_CHECK(pcnt_unit_start(unit));
    return unit;
}

static int count(int i)
{
    int c = 0;
    pcnt_unit_get_count(mot[i].enc, &c);
    return c * mot[i].enc_sign;
}

// ---------- control task: ramp + stall guard ----------
static void motor_task(void *arg)
{
    while (1) {
        for (int i = 0; i < 2; i++) {
            motor_t *m = &mot[i];

            int d = m->target - m->current;
            if (d > RAMP_STEP) d = RAMP_STEP;
            else if (d < -RAMP_STEP) d = -RAMP_STEP;
            m->current += d;
            apply(i, m->current);

            int c = count(i);
            int delta = c - m->last_count;
            m->last_count = c;

            if (abs(m->current) < MIN_PWM) {          // idle or ramping through zero
                m->stalled_ms = 0; m->grace_ms = GRACE_MS;
                continue;
            }
            if (m->grace_ms > 0) {                    // just started
                m->grace_ms -= DT_MS; m->stalled_ms = 0;
                continue;
            }
            if (abs(delta) < MIN_COUNTS) m->stalled_ms += DT_MS;
            else                         m->stalled_ms = 0;

            if (stall_guard && m->stalled_ms >= STALL_MS) {
                stall_motor = i + 1;
                stall_flag = true;
                stop_all();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(DT_MS));
    }
}

static void set_motor(int i, int dir) { mot[i].target = dir * spd * mot[i].sign; }

// ---------- console input ----------
// getchar() on the console BLOCKS until a key arrives, so polling it in
// the telemetry loop would freeze the live readout (and the stall message)
// between keypresses while the motors run. A reader task owns the blocking
// call and hands characters over a queue; the main loop stays non-blocking.
//
// The EOF guard matters: with nothing attached to the console input,
// getchar() can return EOF immediately instead of blocking. Spinning on
// that at task priority starves IDLE0 -> task watchdog fires every 5 s
// and the (lower-priority) main/telemetry loop never runs. Observed on
// hardware (backtrace: getc in input_task), hence the delay + low priority.
static QueueHandle_t key_queue;

static void input_task(void *arg)
{
    while (1) {
        int ch = getchar();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        xQueueSend(key_queue, &ch, 0);
    }
}

static void handle_key(int ch)
{
    switch (ch) {
    case 'q': set_motor(0, +1); break;
    case 'a': set_motor(0, -1); break;
    case 'w': set_motor(1, +1); break;
    case 's': set_motor(1, -1); break;
    case 'z': set_motor(0, +1); set_motor(1, +1); break;
    case 'c': set_motor(0, -1); set_motor(1, -1); break;
    case 'x': set_motor(0, +1); set_motor(1, -1); break;
    case 'v': set_motor(0, -1); set_motor(1, +1); break;
    case ' ': stop_all(); break;
    case '+': spd = spd + 15 > 255 ? 255 : spd + 15; break;
    case '-': spd = spd - 15 < 0 ? 0 : spd - 15; break;
    case 'r':
        pcnt_unit_clear_count(mot[0].enc);
        pcnt_unit_clear_count(mot[1].enc);
        break;
    case 'e':
        stall_guard = !stall_guard;
        printf("stall guard %s\n", stall_guard ? "ON" : "OFF");
        break;
    }
}

void app_main(void)
{
    if (esp_reset_reason() == ESP_RST_BROWNOUT)
        printf("*** previous reset was a BROWNOUT: supply dipped ***\n");

    pwm_init();
    mot[0].enc = encoder_init(E1_A, E1_B);
    mot[1].enc = encoder_init(E2_A, E2_B);
    xTaskCreate(motor_task, "motors", 3072, NULL, 5, NULL);

    key_queue = xQueueCreate(16, sizeof(int));
    xTaskCreate(input_task, "console", 2048, NULL, 2, NULL);

    printf("kev-s3 differential test: M1 IN1=%d IN2=%d ENC=%d/%d  M2 IN1=%d IN2=%d ENC=%d/%d\n",
           M1_IN1, M1_IN2, E1_A, E1_B, M2_IN1, M2_IN2, E2_A, E2_B);
    printf("q/a: M1 fwd/rev   w/s: M2 fwd/rev\n");
    printf("z/c: both same dir (axis A)   x/v: opposite dirs (axis B)\n");
    printf("space: stop   +/-: speed   r: reset counters   e: stall guard on/off\n");
    fflush(stdout);

    int64_t last = 0;
    while (1) {
        int ch;
        while (xQueueReceive(key_queue, &ch, 0) == pdTRUE) {
            handle_key(ch);
        }
        if (stall_flag) {
            stall_flag = false;
            printf("*** STALL on motor %d: motors stopped ***\n", stall_motor);
            fflush(stdout);
        }
        int64_t now = esp_timer_get_time();
        if (now - last > 200000) {
            last = now;
            int c1 = count(0), c2 = count(1);
            printf("spd=%d  m1 pwm=%d cnt=%d  m2 pwm=%d cnt=%d  | axisA=%d axisB=%d\n",
                   spd, mot[0].current, c1, mot[1].current, c2,
                   (c1 + c2) / 2, (c1 - c2) / 2);
            fflush(stdout);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
