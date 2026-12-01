/* Host implementations of the ESP-IDF APIs the shared UI sources use.
 * Everything here is deliberately small: monotonic time, a seeded
 * RNG, heap, one pthread per FreeRTOS task, the touch point published
 * by the SDL loop, and the simulated panel backlight. */

#include "host_port.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_timer.h"
#include "esp_random.h"
#include "panel.h"
#include "touch.h"

/* ------------------------------------------------------------- time --- */

int64_t esp_timer_get_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void vTaskDelay(TickType_t ticks)
{
    struct timespec ts = {
        .tv_sec = (time_t)(ticks / 1000),
        .tv_nsec = (long)(ticks % 1000) * 1000000L,
    };
    nanosleep(&ts, NULL);
}

typedef struct {
    TaskFunction_t fn;
    void *arg;
} task_start_t;

static void *task_trampoline(void *p)
{
    task_start_t t = *(task_start_t *)p;
    free(p);
    t.fn(t.arg);
    return NULL;
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name,
                                   uint32_t stack_depth, void *arg,
                                   UBaseType_t priority, void *handle,
                                   BaseType_t core)
{
    (void)name;
    (void)priority;
    (void)handle;
    (void)core;

    task_start_t *t = malloc(sizeof(*t));
    if (!t) {
        return pdFAIL;
    }
    t->fn = fn;
    t->arg = arg;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    /* IDF stacks are in bytes and quite small; host code needs more */
    size_t stack = (size_t)stack_depth * 16;
    if (stack < 512 * 1024) {
        stack = 512 * 1024;
    }
    pthread_attr_setstacksize(&attr, stack);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    pthread_t th;
    const int rc = pthread_create(&th, &attr, task_trampoline, t);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(t);
        return pdFAIL;
    }
    return pdPASS;
}

/* ------------------------------------------------------------- random --- */

uint32_t esp_random(void)
{
    static atomic_uint s_state = 2463534242u;
    uint32_t x = atomic_load(&s_state);
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    atomic_store(&s_state, x);
    return x;
}

/* ------------------------------------------------------------- touch --- */

static atomic_bool s_touch_down;
static atomic_int s_touch_x;
static atomic_int s_touch_y;

void host_touch_set(bool down, int x, int y)
{
    atomic_store(&s_touch_x, x);
    atomic_store(&s_touch_y, y);
    atomic_store(&s_touch_down, down);
}

bool touch_get_point(int16_t *x, int16_t *y)
{
    if (x) {
        *x = (int16_t)atomic_load(&s_touch_x);
    }
    if (y) {
        *y = (int16_t)atomic_load(&s_touch_y);
    }
    return atomic_load(&s_touch_down);
}

/* ------------------------------------------------------------- sleep --- */

static atomic_bool s_suspended;

void lvgl_suspend(bool on)
{
    atomic_store(&s_suspended, on);
}

bool host_lvgl_suspended(void)
{
    return atomic_load(&s_suspended);
}

/* ------------------------------------------------- backlight (fake) --- */
/* Same pacing contract as the panel task: `step` units every 10 ms.
 * Fades are advanced lazily whenever the level is read, so any caller
 * (main loop, sleep monitor) sees the PWM the panel would be at. */

static pthread_mutex_t s_bl_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_bl_pwm = 255;
static int s_bl_target = 255;
static int s_bl_step;
static int64_t s_bl_t0;

static void bl_advance_locked(void)
{
    if (s_bl_step <= 0 || s_bl_pwm == s_bl_target) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    int64_t steps = (now - s_bl_t0) / 10000;
    if (steps <= 0) {
        return;
    }
    s_bl_t0 += steps * 10000;
    if (steps > 255) {
        steps = 255; /* avoid int overflow on a long stall */
    }
    const int delta = (int)steps * s_bl_step;
    if (s_bl_pwm < s_bl_target) {
        s_bl_pwm += delta;
        if (s_bl_pwm > s_bl_target) {
            s_bl_pwm = s_bl_target;
        }
    } else {
        s_bl_pwm -= delta;
        if (s_bl_pwm < s_bl_target) {
            s_bl_pwm = s_bl_target;
        }
    }
    if (s_bl_pwm == s_bl_target) {
        s_bl_step = 0;
    }
}

void panel_backlight_fade(uint8_t target, uint8_t step)
{
    pthread_mutex_lock(&s_bl_lock);
    bl_advance_locked();
    s_bl_target = target;
    s_bl_step = step ? step : 1;
    s_bl_t0 = esp_timer_get_time();
    pthread_mutex_unlock(&s_bl_lock);
}

void panel_backlight_set(uint8_t pwm)
{
    pthread_mutex_lock(&s_bl_lock);
    s_bl_pwm = pwm;
    s_bl_target = pwm;
    s_bl_step = 0;
    pthread_mutex_unlock(&s_bl_lock);
}

uint8_t panel_backlight_get(void)
{
    pthread_mutex_lock(&s_bl_lock);
    bl_advance_locked();
    const int pwm = s_bl_pwm;
    pthread_mutex_unlock(&s_bl_lock);
    return (uint8_t)pwm;
}

void panel_backlight_on(void)
{
    panel_backlight_set(255);
}
