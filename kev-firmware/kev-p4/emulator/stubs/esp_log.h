/* Host (PC emulator) replacement for the ESP-IDF log API.
 * Same macro surface used by the shared modules (comp.c); messages go
 * to stderr so they never mix into the SDL window. */
#pragma once

#include <stdio.h>

#include "esp_err.h"

#define ESP_LOGE(tag, fmt, ...) \
    fprintf(stderr, "E (%s) %s: " fmt "\n", (tag), __func__, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) \
    fprintf(stderr, "W (%s) %s: " fmt "\n", (tag), __func__, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) \
    fprintf(stderr, "I (%s) " fmt "\n", (tag), ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) \
    fprintf(stderr, "D (%s) %s: " fmt "\n", (tag), __func__, ##__VA_ARGS__)

/* comp.c uses this only in the PPA (target) branch; keep it harmless. */
#define ESP_ERROR_CHECK(cond) do { (void)(cond); } while (0)
