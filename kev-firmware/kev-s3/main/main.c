/*
 * kev-s3 body controller firmware orchestration.
 *
 * S3 is the always-on body controller (docs/DESIGN.md):
 *   - Core 0: s3_link task (UART1 P4 protocol, heartbeats, telemetry).
 *             Future work on this core: presence sensing, power/wake state
 *             machine, battery monitoring, S3 OTA-over-link handling.
 *   - Core 1: motion task (4-motor real-time loop: head differential,
 *             wheel differential, encoder feedback, ramp, stall/safety,
 *             target timeout failsafe).
 *
 * Head motor drive: M1 IN1/IN2=GPIO6/5, M2 IN1/IN2=GPIO4/3, encoders
 * E1 A/B=GPIO40/39, E2 A/B=GPIO38/37. Wheel driver: GPIO11-14. Wheel encoders
 * are not allocated yet; wheels run open-loop with S3_WHEEL_FLAG_ENC_VALID
 * clear. The UART1 link uses TX=GPIO17, RX=GPIO18 at 921600 8N1.
 */

#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "motion.h"
#include "s3_config.h"
#include "s3_link.h"

void app_main(void)
{
    if (esp_reset_reason() == ESP_RST_BROWNOUT) {
        printf("*** previous reset was a BROWNOUT: supply dipped ***\n");
    }

    printf("kev-s3 body controller: link UART1 TX=%d RX=%d @%d, "
           "head M1=%d/%d M2=%d/%d ENC=%d/%d %d/%d, "
           "wheels L=%d/%d R=%d/%d (open-loop, encoders unallocated)\n",
           PIN_UART_TX, PIN_UART_RX, LINK_BAUD,
           M1_IN1, M1_IN2, M2_IN1, M2_IN2,
           E1_A, E1_B, E2_A, E2_B,
           WHEEL_L_IN1, WHEEL_L_IN2, WHEEL_R_IN1, WHEEL_R_IN2);
    fflush(stdout);

    /* Motion init runs before the link task can deliver targets. */
    motion_start();
    s3_link_start();

    /* Future presence/power/battery hooks stay on core 0. */
}
