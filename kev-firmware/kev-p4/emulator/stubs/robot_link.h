/* Emulator stub for robot_link.h: synthetic PC link status. */
#pragma once

#include <stdint.h>

typedef enum {
    ROBOT_LINK_OFF = 0,
    ROBOT_LINK_CONNECTING,
    ROBOT_LINK_ONLINE,
} robot_link_state_t;

static inline void robot_link_start(void) {}

static inline robot_link_state_t robot_link_state(void)
{
    return ROBOT_LINK_ONLINE;
}

static inline const char *robot_link_url(void)
{
    return "ws://192.168.1.100:8000/ws";
}

static inline uint8_t robot_link_volume(void) { return 0; }
static inline uint8_t robot_link_movement(void) { return 0; }
static inline uint8_t robot_link_action(void) { return 0; }
static inline uint8_t robot_link_mode(void) { return 0; }
