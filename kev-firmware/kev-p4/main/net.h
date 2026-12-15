/* Network bring-up for the ESP32-P4 (see net.c).
 *
 * The ESP32-P4 has no on-chip Wi-Fi. The Waveshare ESP32-P4-WIFI6-DEV-KIT
 * carries an ESP32-C6 wired to the P4 over SDIO; with the esp_wifi_remote
 * component the ordinary esp_wifi_* API is transparently forwarded to that
 * co-processor, so this file is plain ESP-IDF station code.
 *
 * The UI reads the station state through net_get_status() and can apply a
 * changed Wi-Fi network (saved in settings) with net_apply_settings().
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NET_STATE_OFF = 0,   /* no SSID configured, or radio stopped */
    NET_STATE_CONNECTING,
    NET_STATE_ONLINE,
} net_state_t;

typedef struct {
    net_state_t state;
    char ssid[33];       /* effective SSID (settings or build-time) */
    char ip[16];         /* dotted IPv4 address while online        */
    int8_t rssi;         /* dBm while online, 0 otherwise           */
} net_status_t;

/* Start the Wi-Fi station in the background and connect using the credentials
 * saved in settings (empty -> the P4_WIFI_SSID/PASSWORD build config). Returns
 * immediately; the task logs the assigned IP once it is up and reconnects on
 * drops. Safe to call once from app_main after NVS is initialised
 * (settings_init()).
 */
void net_start(void);

/* Re-read the Wi-Fi credentials from settings and reconnect. Safe to call
 * from the UI task; the station work happens on the network task. */
void net_apply_settings(void);

/* Snapshot the current station state. Safe from any task. */
void net_get_status(net_status_t *out);

#ifdef __cplusplus
}
#endif
