/* Host replacement for the hardware RNG (idle-life blink/saccade jitter). */
#pragma once

#include <stdint.h>

uint32_t esp_random(void);
