/* WebSocket slave: the P4 dials the PC and exchanges the control packet.
 *
 * Wire format matches the PC side (src/ai/main.py):
 *
 *   PC -> P4 : volume, movement, action, mode   (4 bytes, little-endian)
 *   P4 -> PC : volume, movement, mode           (3 bytes, little-endian)
 *
 * ``movement``/``volume`` are placeholders for now: they are parsed, stored and
 * echoed, and will later be forwarded to the S3 motor/audio board together
 * with extra data. ``action`` and ``mode`` are informational here.
 */
#pragma once

#include <stdint.h>

/* Connect to CONFIG_P4_WS_URL as a client and keep the link alive. Call once
 * from app_main; it spawns its own tasks and returns immediately. */
void robot_link_start(void);

/* Last values received from the PC (0 until the first packet arrives). */
uint8_t robot_link_volume(void);
uint8_t robot_link_movement(void);
uint8_t robot_link_action(void);
uint8_t robot_link_mode(void);
