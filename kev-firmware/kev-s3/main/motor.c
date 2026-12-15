#include "motor.h"

#include <stdlib.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/pulse_cnt.h"
#include "esp_check.h"
#include "s3_config.h"

typedef struct {
    int in1;
    int in2;
    int sign;
} motor_hw_t;

static const motor_hw_t s_motors[MOTOR_COUNT] = {
    [MOTOR_M1] = { .in1 = M1_IN1, .in2 = M1_IN2, .sign = M1_SIGN },
    [MOTOR_M2] = { .in1 = M2_IN1, .in2 = M2_IN2, .sign = M2_SIGN },
    [MOTOR_WHEEL_L] = { .in1 = WHEEL_L_IN1, .in2 = WHEEL_L_IN2, .sign = WHEEL_L_SIGN },
    [MOTOR_WHEEL_R] = { .in1 = WHEEL_R_IN1, .in2 = WHEEL_R_IN2, .sign = WHEEL_R_SIGN },
};

/* Two head encoder counters and their sign. Wheel encoders are not fitted /
 * allocated yet (TODO: add wheel encoder PCNT units and pins here once the
 * hardware allocation is fixed; until then motion telemetry estimates wheel
 * speed open-loop and never sets S3_WHEEL_FLAG_ENC_VALID). */
static pcnt_unit_handle_t s_head_enc[2];
static const int s_head_enc_sign[2] = { E1_SIGN, E2_SIGN };

static void pwm_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = PWM_FREQ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    for (int i = 0; i < MOTOR_COUNT; i++) {
        const int pins[2] = { s_motors[i].in1, s_motors[i].in2 };
        for (int k = 0; k < 2; k++) {
            ledc_channel_config_t ch = {
                .gpio_num = pins[k],
                .speed_mode = LEDC_LOW_SPEED_MODE,
                .channel = (ledc_channel_t)(i * 2 + k),
                .timer_sel = LEDC_TIMER_0,
                .duty = 0,
                .hpoint = 0,
            };
            ESP_ERROR_CHECK(ledc_channel_config(&ch));
        }
    }
}

static pcnt_unit_handle_t encoder_init(int a, int b)
{
    ESP_ERROR_CHECK(gpio_set_pull_mode(a, GPIO_PULLUP_ONLY));
    ESP_ERROR_CHECK(gpio_set_pull_mode(b, GPIO_PULLUP_ONLY));

    /* accum_count: get_count() adds back wraps at the +/-32000 limits so the
     * counters stay monotonic over long runs. */
    pcnt_unit_config_t unit_cfg = {
        .high_limit = 32000,
        .low_limit = -32000,
        .flags.accum_count = 1,
    };
    pcnt_unit_handle_t unit = NULL;
    ESP_ERROR_CHECK(pcnt_new_unit(&unit_cfg, &unit));

    pcnt_glitch_filter_config_t filter = { .max_glitch_ns = 1000 };
    ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(unit, &filter));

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

void motor_init(void)
{
    pwm_init();
    s_head_enc[0] = encoder_init(E1_A, E1_B);
    s_head_enc[1] = encoder_init(E2_A, E2_B);
}

void motor_set_pwm(motor_id_t id, int pwm)
{
    if (id < 0 || id >= MOTOR_COUNT) {
        return;
    }
    if (pwm > 255) {
        pwm = 255;
    } else if (pwm < -255) {
        pwm = -255;
    }

    const int signed_pwm = pwm * s_motors[id].sign;
    const int duty = abs(signed_pwm);
    const ledc_channel_t c1 = (ledc_channel_t)(id * 2);
    const ledc_channel_t c2 = (ledc_channel_t)(id * 2 + 1);

    ledc_set_duty(LEDC_LOW_SPEED_MODE, c1, signed_pwm > 0 ? duty : 0);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, c2, signed_pwm < 0 ? duty : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, c1);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, c2);
}

int motor_get_head_count(int index)
{
    if (index < 0 || index >= 2) {
        return 0;
    }
    int count = 0;
    if (pcnt_unit_get_count(s_head_enc[index], &count) != ESP_OK) {
        return 0;
    }
    return count * s_head_enc_sign[index];
}

void motor_reset_head_counts(void)
{
    for (int i = 0; i < 2; i++) {
        pcnt_unit_clear_count(s_head_enc[i]);
    }
}
