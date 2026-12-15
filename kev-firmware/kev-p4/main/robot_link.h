/* WebSocket slave: the P4 dials the PC and exchanges the control packet.
 *
 * Wire format matches the PC side (src/ai/main.py):
 *
 *   PC -> P4 : volume, movement, action, mode   (4 bytes, little-endian)
 *   P4 -> PC : volume, movement, mode           (3 bytes, little-endian)
 *
 * ``movement``/``volume`` are parsed and stored here; head/wheel targets go to
 * the S3 over the shared UART link (s3_link.c).
 */
#pragma once

#include <stdint.h>

typedef enum {
    ROBOT_LINK_OFF = 0,  /* not started or no Wi-Fi yet */
    ROBOT_LINK_CONNECTING,
    ROBOT_LINK_ONLINE,
} robot_link_state_t;

/* Connect to CONFIG_P4_WS_URL as a client and keep the link alive. Call once
 * after lwIP is up; it spawns its own tasks and returns immediately. */
void robot_link_start(void);

/* Current client state and configured server URL (CONFIG_P4_WS_URL). */
robot_link_state_t robot_link_state(void);
const char *robot_link_url(void);

/* Last values received from the PC (0 until the first packet arrives). */
uint8_t robot_link_volume(void);
uint8_t robot_link_movement(void);
uint8_t robot_link_action(void);
uint8_t robot_link_mode(void);
