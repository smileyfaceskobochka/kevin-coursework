/*
 * kev-p4: MIPI-DSI display bring-up for the Waveshare ESP32-P4-WIFI6-DEV-KIT
 *         with a generic 4.3" 800x480 "Raspberry Pi compatible" DSI panel
 *         (22-pin -> 15-pin DSI cable, same family as the official RPi 7" panel).
 *
 * Orchestration only - the details live in their modules:
 *   panel.c          PHY rail, I2C bus, ATtiny88 power MCU (see panel.h)
 *   display.c        DSI bus + DPI panel, two-phase create/start
 *   render.c         double-buffer flip + async PPA render loop
 *   touch.c          FT5x06/GT911 detect + polling
 *
 * Boot order (fixed by the ghost-frame analysis, see README):
 *   fill buffers -> start stream -> camera -> touch probe -> LP takeover ->
 *   power panel -> backlight -> touch reader.
 * The panel therefore never displays a garbage frame, and after the
 * takeover the HP cores never touch the panel I2C bus again.
 */

#include <stdio.h>

#include "esp_log.h"

#include "display_config.h"
#include "panel.h"
#include "display.h"
#include "lvgl_app.h"
#include "bench.h"
#include "touch.h"
#include "cam.h"
#include "mic.h"
#include "head.h"
#include "s3_link.h"
#include "settings.h"
#include "screens/camera.h"
#include "net.h"

static const char *TAG = "kev-p4";

void app_main(void)
{
    ESP_LOGI(TAG, "kev-p4: %dx%d DSI panel bring-up", DISPLAY_H_RES, DISPLAY_V_RES);

    /* 1. PHY power + panel I2C. panel_power_mcu_init() cuts panel power at
     *    boot, so garbage from a previous session is gone before it can be
     *    displayed. */
    panel_phy_power_on();
    panel_power_mcu_init();

    /* 1b. Persisted user settings (NVS): loaded before the camera and the
     *     UI start, so both run with the user's last tweaks from frame one. */
    settings_init();

    /* Head target/telemetry cache shared by core 1 (face/motion) and the
     * core-0 S3 link task; init before any camera/face task starts. */
    head_init();

    /* 2. DSI bus + DPI panel: buffers exist, stream not running yet */
    esp_lcd_panel_handle_t panel = display_create();

    /* 3. Fill both frame buffers BEFORE the stream starts: the panel never
     *    sees a single frame of uninitialized data */
    display_fill_gradient(panel);

    /* 4. LVGL: init + display (DIRECT, the 2 DPI FBs) + gated task */
    lvgl_start(panel);

    /* 5. M1 benchmarks, pass 1: idle bus (no scanout, no UI) */
    bench_run(false);

    /* 6. Start streaming valid content, then power the panel up (its MCU
     *    configures the ICN6211, which locks onto the already-running stream) */
    display_start(panel);

    /* 7. M1 benchmarks, pass 2: scanout streaming */
    bench_run(true);

    /* 8. Camera: sensor + CSI + ISP start while the HP I2C bus is still
     *    ours. cam_start() releases its SCCB device before returning, so
     *    the LP takeover below can delete the bus. Failure is non-fatal:
     *    the camera screen keeps its "No camera signal" state. */
    if (cam_start() != ESP_OK) {
        ESP_LOGW(TAG, "camera unavailable");
    }

    /* Start the core-0 P4 <-> S3 UART link once camera/face exist; the link
     * carries head/wheel targets and receives telemetry/heartbeats. */
    s3_link_start();

    /* 9. Probe touch on the HP bus, then hand the bus to the LP core:
     * FT5x06 panel -> LP core owns touch I2C + ATtiny88 (mailbox); GT911
     * fallback -> everything stays on the HP bus (legacy path). */
    touch_kind_t kind = touch_probe();
    if (kind != TOUCH_GT911) {
        panel_lp_start(kind == TOUCH_FT5X06, kind == TOUCH_FT5X06 ? 0x38 : 0);
    }
    cam_isp_probe("after lp start");
    cam_heap_check("after lp start");

    /* 9b. Now that the LP core owns the sensor bus, deliver the saved
     *     exposure / test-pattern / transform / motion settings. */
    ui_camera_apply_settings();

    /* 9c. Local microphone: ES8311 init through the LP mailbox, then I2S0
     *     capture + VAD. Without the LP link (GT911 fallback) or a missing
     *     codec the microphone stays unavailable; boot is not blocked. */
    mic_apply_settings();
    mic_start();

    /* 10. Release the LVGL loop, then panel power + backlight (via the LP
     *    mailbox when the takeover happened) */
    lvgl_go();

    panel_power_on();
    panel_backlight_on();
    /* Restore the saved screen brightness; the default 100% keeps the full
     * boot fade-in target. */
    const uint8_t brightness = settings_get()->display_brightness;
    if (brightness < 100) {
        panel_backlight_fade((uint8_t)((brightness * 255u + 50u) / 100u), 16);
    }

    /* 11. Touch reader (LP-core mailbox consumer; gestures + LVGL indev) */
    touch_start();

    /* 12. Networking + streaming (additive; the UI/camera pipes above are
     *     untouched). Wi-Fi comes up in the background over the on-board
     *     ESP32-C6; once it has an IP, net.c starts the WebSocket slave and
     *     the RTSP H.264 server (both need lwIP initialised). */
    net_start();
}
