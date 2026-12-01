/* Minimal FreeRTOS surface for the host build. The two UI tasks
 * (LVGL is driven from the SDL loop, sleep monitor) map onto pthreads;
 * only the sleep monitor uses xTaskCreatePinnedToCore. */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef int UBaseType_t;

#define pdTRUE   1
#define pdFALSE  0
#define pdPASS   1
#define pdFAIL   0

#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portTICK_PERIOD_MS 1
