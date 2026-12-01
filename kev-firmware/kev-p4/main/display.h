/*
 * MIPI-DSI host and DPI panel bring-up.
 *
 * Two-phase on purpose:
 *   display_create()  - DSI bus + DPI panel objects; frame buffers exist
 *                       (allocated by esp_lcd_new_panel_dpi) but the video
 *                       stream is NOT running yet, so initial content can
 *                       be written into the buffers first.
 *   display_start()   - esp_lcd_panel_init(): the stream starts. Panel power
 *                       comes up later (panel_power_on), so the ICN6211
 *                       locks onto an already-valid stream and the panel
 *                       never displays a garbage frame.
 */
#pragma once

#include "esp_lcd_mipi_dsi.h"

esp_lcd_panel_handle_t display_create(void);
void display_start(esp_lcd_panel_handle_t panel);

/* Fill both frame buffers with the smooth RGB888 gradient
 * (R = f(x), G = f(y), B = f(x+y)) BEFORE the stream starts. */
void display_fill_gradient(esp_lcd_panel_handle_t panel);
