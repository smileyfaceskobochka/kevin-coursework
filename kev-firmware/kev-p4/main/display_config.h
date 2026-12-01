/*
 * Panel geometry and MIPI-DSI timing, shared by all display modules.
 *
 * Values are the RPi reference mode for the Waveshare 4.3inch DSI LCD
 * (raspberrypi/linux#6414 / PR #6417 overlay vc4-kms-dsi-waveshare-800x480).
 * RGB888 end to end; frame buffers live in PSRAM.
 */
#pragma once

#define DISPLAY_H_RES            800
#define DISPLAY_V_RES            480
#define DISPLAY_DPI_CLK_MHZ      27.777f /* requires lane byte clock >= 83.33 MHz */

#define DISPLAY_HSYNC_PW         2
#define DISPLAY_HBP              59   /* Waveshare 4.3" validated timing (kernel hfront-porch) */
#define DISPLAY_HFP              45   /* (kernel hback-porch) */

#define DISPLAY_VSYNC_PW         2
#define DISPLAY_VBP              7    /* kernel vfront-porch */
#define DISPLAY_VFP              22   /* kernel vback-porch */

#define DISPLAY_DSI_LANES        1    /* the bridge uses 1 data lane + clock */
#define DISPLAY_DSI_LANE_MBPS    700  /* >= dpi_clk * 24 bpp / lanes = 666.7; byte clk 87.5 MHz */
#define DISPLAY_NUM_FB           2    /* DPI frame buffers (in PSRAM) */

#define DISPLAY_FB_BYTES         ((size_t)DISPLAY_H_RES * DISPLAY_V_RES * 3)
