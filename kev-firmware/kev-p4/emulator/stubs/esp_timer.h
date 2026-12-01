/* Host replacement for the esp_timer API (monotonic microseconds).
 * Backed by CLOCK_MONOTONIC in host_port.c. */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
