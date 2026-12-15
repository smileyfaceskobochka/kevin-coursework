/* Emulator stub for net.h: the host has no Wi-Fi, so report a synthetic
 * online station with a plausible SSID and address. */
#pragma once

#include <stdint.h>
#include <string.h>

typedef enum {
    NET_STATE_OFF = 0,
    NET_STATE_CONNECTING,
    NET_STATE_ONLINE,
} net_state_t;

typedef struct {
    net_state_t state;
    char ssid[33];
    char ip[16];
    int8_t rssi;
} net_status_t;

static inline void net_start(void) {}

static inline void net_apply_settings(void) {}

static inline void net_get_status(net_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->state = NET_STATE_ONLINE;
    strcpy(out->ssid, "kevin-lab");
    strcpy(out->ip, "192.168.1.42");
    out->rssi = -54;
}
