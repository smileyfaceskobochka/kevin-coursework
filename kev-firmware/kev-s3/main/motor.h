/* Hardware layer: four motor PWM channels and two head quadrature encoders.
 *
 * The wheel motors have no encoders allocated yet; this layer only provides
 * their PWM outputs. All hardware access is performed from the motion task
 * (or during init before the tasks start).
 */
#pragma once

typedef enum {
    MOTOR_M1 = 0,
    MOTOR_M2,
    MOTOR_WHEEL_L,
    MOTOR_WHEEL_R,
    MOTOR_COUNT
} motor_id_t;

/* Configure LEDC PWM channels for all four motors and the two head PCNT
 * quadrature encoder units. */
void motor_init(void);

/* Set a signed motor PWM in the range [-255, 255]. The configured motor sign
 * (M*_SIGN / WHEEL_*_SIGN) is applied here, so callers work in a logical
 * positive direction. */
void motor_set_pwm(motor_id_t id, int pwm);

/* Signed head encoder count (0 = E1, 1 = E2), with E*_SIGN applied. */
int motor_get_head_count(int index);

/* Clear both head encoder counters to zero. */
void motor_reset_head_counts(void);
