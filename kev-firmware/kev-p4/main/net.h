/* Network bring-up for the ESP32-P4.
 *
 * The ESP32-P4 has no on-chip Wi-Fi. The Waveshare ESP32-P4-WIFI6-DEV-KIT
 * carries an ESP32-C6 wired to the P4 over SDIO; with the esp_wifi_remote
 * component the ordinary esp_wifi_* API is transparently forwarded to that
 * co-processor, so this file is plain ESP-IDF station code.
 */
#pragma once

/* Start the Wi-Fi station in the background and connect using the credentials
 * from menuconfig (P4_WIFI_SSID / P4_WIFI_PASSWORD). Returns immediately; the
 * task logs the assigned IP once it is up and reconnects on drops. Safe to call
 * once from app_main after NVS is initialised (settings_init()).
 */
void net_start(void);
