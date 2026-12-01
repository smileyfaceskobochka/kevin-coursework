/* FreeRTOS task API, host side (pthread-backed in host_port.c). */
#pragma once

#include "freertos/FreeRTOS.h"

typedef void (*TaskFunction_t)(void *);

/* Sleep for `ticks` milliseconds. */
void vTaskDelay(TickType_t ticks);

/* Run `fn(arg)` on a detached pthread. `core`/`handle` are ignored:
 * the host has no core affinity, which is fine for the UI (the sleep
 * monitor only polls timers and touch state). */
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name,
                                   uint32_t stack_depth, void *arg,
                                   UBaseType_t priority, void *handle,
                                   BaseType_t core);
