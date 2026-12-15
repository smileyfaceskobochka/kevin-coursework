/* Core-1 real-time motion task: 4-motor loop, ramp, stall and failsafe.
 *
 * Core 0 (s3_link) hands targets over with motion_set_targets() and reads
 * snapshots with motion_get_telemetry(). Both copies happen inside short
 * portMUX critical sections so no float field can tear across cores.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float pan_deg, tilt_deg;
    float linear_mps, yaw_rate_radps;
    uint32_t rx_ms;
    bool valid;
} motion_targets_t;

typedef struct {
    float pan_deg, tilt_deg;
    uint8_t head_flags;
    float linear_mps, yaw_rate_radps, odom_left_m, odom_right_m;
    uint8_t wheel_flags;
} motion_telemetry_t;

/* Initialize motor hardware and start the pinned core-1 motion task. */
void motion_start(void);

/* Thread-safe target snapshot write (called from core 0 link task). */
void motion_set_targets(const motion_targets_t *t);

/* Thread-safe telemetry snapshot read (called from core 0 link task). */
void motion_get_telemetry(motion_telemetry_t *out);
