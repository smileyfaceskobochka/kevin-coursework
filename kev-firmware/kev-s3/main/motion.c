#include "motion.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "head_diff.h"
#include "motor.h"
#include "s3_config.h"
#include "s3_proto.h"
#include "wheel_diff.h"

static const char *TAG = "motion";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static motion_targets_t s_targets;
static motion_telemetry_t s_telemetry;

/* Ramped logical PWM applied to each motor. */
static int s_pwm[MOTOR_COUNT];
static bool s_was_stale = true;

static int ramp_toward(int current, int desired, int step)
{
    if (desired > 255) desired = 255;
    if (desired < -255) desired = -255;
    int d = desired - current;
    if (d > step) d = step;
    else if (d < -step) d = -step;
    return current + d;
}

void motion_set_targets(const motion_targets_t *t)
{
    if (t == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_mux);
    s_targets = *t;
    taskEXIT_CRITICAL(&s_mux);
}

void motion_get_telemetry(motion_telemetry_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_mux);
    *out = s_telemetry;
    taskEXIT_CRITICAL(&s_mux);
}

static void motion_tick(void)
{
    motion_targets_t t;
    taskENTER_CRITICAL(&s_mux);
    t = s_targets;
    taskEXIT_CRITICAL(&s_mux);

    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const bool fresh = t.valid &&
                       (uint32_t)(now_ms - t.rx_ms) <= TARGET_TIMEOUT_MS;
    const float dt_s = (float)DT_MS / 1000.0f;

    const int count1 = motor_get_head_count(0);
    const int count2 = motor_get_head_count(1);

    head_diff_output_t hout;
    wheel_diff_output_t wout;
    memset(&hout, 0, sizeof(hout));
    memset(&wout, 0, sizeof(wout));

    uint8_t head_flags = 0;
    uint8_t wheel_flags = 0;
    float pan_deg = 0.0f, tilt_deg = 0.0f;

    if (fresh) {
        if (s_was_stale) {
            ESP_LOGI(TAG, "targets fresh: failsafe cleared");
            s_was_stale = false;
        }

        head_diff_update(t.pan_deg, t.tilt_deg, count1, count2,
                         s_pwm[MOTOR_M1], s_pwm[MOTOR_M2], &hout);
        pan_deg = hout.pan_deg;
        tilt_deg = hout.tilt_deg;

        if (hout.fault) {
            /* Stall guard stops the head immediately and reports a fault. */
            s_pwm[MOTOR_M1] = 0;
            s_pwm[MOTOR_M2] = 0;
            motor_set_pwm(MOTOR_M1, 0);
            motor_set_pwm(MOTOR_M2, 0);
            head_flags |= S3_HEAD_FLAG_FAULT;
        } else {
            s_pwm[MOTOR_M1] = ramp_toward(s_pwm[MOTOR_M1], hout.pwm_m1, RAMP_STEP);
            s_pwm[MOTOR_M2] = ramp_toward(s_pwm[MOTOR_M2], hout.pwm_m2, RAMP_STEP);
            motor_set_pwm(MOTOR_M1, s_pwm[MOTOR_M1]);
            motor_set_pwm(MOTOR_M2, s_pwm[MOTOR_M2]);
            if (hout.busy) {
                head_flags |= S3_HEAD_FLAG_BUSY;
            }
        }

        wheel_diff_update(t.linear_mps, t.yaw_rate_radps,
                          s_pwm[MOTOR_WHEEL_L], s_pwm[MOTOR_WHEEL_R],
                          dt_s, &wout);
        s_pwm[MOTOR_WHEEL_L] = ramp_toward(s_pwm[MOTOR_WHEEL_L], wout.pwm_left, RAMP_STEP);
        s_pwm[MOTOR_WHEEL_R] = ramp_toward(s_pwm[MOTOR_WHEEL_R], wout.pwm_right, RAMP_STEP);
        motor_set_pwm(MOTOR_WHEEL_L, s_pwm[MOTOR_WHEEL_L]);
        motor_set_pwm(MOTOR_WHEEL_R, s_pwm[MOTOR_WHEEL_R]);
        /* Wheel encoders are not allocated yet: open-loop telemetry only,
         * S3_WHEEL_FLAG_ENC_VALID stays clear. */
    } else {
        if (!s_was_stale) {
            ESP_LOGW(TAG, "target timeout: ramping all motors to zero");
            s_was_stale = true;
        }

        head_diff_reset();
        head_diff_measure(count1, count2, &pan_deg, &tilt_deg);
        head_flags |= S3_HEAD_FLAG_FAULT;
        wheel_flags |= S3_WHEEL_FLAG_FAULT;

        wheel_diff_update(0.0f, 0.0f,
                          s_pwm[MOTOR_WHEEL_L], s_pwm[MOTOR_WHEEL_R],
                          dt_s, &wout);

        for (int i = 0; i < MOTOR_COUNT; i++) {
            s_pwm[i] = ramp_toward(s_pwm[i], 0, RAMP_STEP);
            motor_set_pwm((motor_id_t)i, s_pwm[i]);
        }
    }

    motion_telemetry_t tel;
    memset(&tel, 0, sizeof(tel));
    tel.pan_deg = pan_deg;
    tel.tilt_deg = tilt_deg;
    tel.head_flags = head_flags;
    tel.linear_mps = wout.linear_mps;
    tel.yaw_rate_radps = wout.yaw_rate_radps;
    tel.odom_left_m = wout.odom_left_m;
    tel.odom_right_m = wout.odom_right_m;
    tel.wheel_flags = wheel_flags;

    taskENTER_CRITICAL(&s_mux);
    s_telemetry = tel;
    taskEXIT_CRITICAL(&s_mux);
}

static void motion_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    while (1) {
        motion_tick();
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(DT_MS));
    }
}

void motion_start(void)
{
    motor_init();
    head_diff_init();
    wheel_diff_init();
    memset(s_pwm, 0, sizeof(s_pwm));

    BaseType_t ok = xTaskCreatePinnedToCore(motion_task, "motion", 4096, NULL,
                                            5, NULL, 1);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create motion task");
    }
}
