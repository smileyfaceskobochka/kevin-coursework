/* P4 <-> S3 UART link task (core 0, see docs/PROTOCOL.md).
 *
 * Owns UART1 on GPIO52 (TX) / GPIO51 (RX) at 921600 baud. Sends head
 * targets, wheel targets and heartbeats; receives head/wheel telemetry and
 * heartbeat/status frames. The link task is pinned to core 0; the motion
 * detector consumes the cached head state through head.h.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Create the core-0 link task and start the UART. Call once from app_main. */
void s3_link_start(void);

/* True while valid S3 frames have arrived within the link timeout. */
bool s3_link_connected(void);

/* Local control-plane wheel target (m/s, rad/s). A non-zero local target
 * overrides the remote robot_link movement value. */
void s3_link_set_wheel_target(float linear_mps, float yaw_rate_radps);

#ifdef __cplusplus
}
#endif
