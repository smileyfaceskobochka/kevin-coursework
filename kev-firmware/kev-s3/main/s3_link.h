/* Core-0 S3 link task: UART1 protocol to P4, heartbeat and telemetry.
 *
 * This task never touches motor hardware or encoders. It decodes P4 commands,
 * pushes target snapshots to the core-1 motion task and publishes motion
 * telemetry snapshots back to P4 over UART1.
 */
#pragma once

void s3_link_start(void);
