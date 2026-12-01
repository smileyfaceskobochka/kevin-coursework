#include "display.h"

#include "display_config.h"
#include "esp_log.h"
#include "esp_cache.h"
#include "esp_lcd_panel_ops.h"
#include "esp_idf_version.h"
#include <string.h>

static const char *TAG = "display";

esp_lcd_panel_handle_t display_create(void)
{
    /* 1 lane, continuous clock: the same shape of stream the RPi host sends */
    esp_lcd_dsi_bus_handle_t dsi_bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = DISPLAY_DSI_LANES,
        /* rev>=3 silicon: PHY PLL ref clock must be XTAL/APLL/CPLL/SPLL/MPLL.
         * MIPI_DSI_PHY_CLK_SRC_DEFAULT is a legacy macro (= PLL_F20M) that
         * aborts on this chip revision. */
        .phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_XTAL,
        .lane_bit_rate_mbps = DISPLAY_DSI_LANE_MBPS,
        .flags = {
            .clock_lane_force_hs = 1, /* continuous clock, like the RPi host */
        },
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus));
    ESP_LOGI(TAG, "MIPI DSI bus initialized (%d lane @ %d Mbps/lane)",
             DISPLAY_DSI_LANES, (int)bus_cfg.lane_bit_rate_mbps);

    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = DISPLAY_DPI_CLK_MHZ,
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
#else
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB888,
#endif
        .num_fbs = DISPLAY_NUM_FB,
        .video_timing = {
            .h_size = DISPLAY_H_RES,
            .v_size = DISPLAY_V_RES,
            .hsync_pulse_width = DISPLAY_HSYNC_PW,
            .hsync_back_porch = DISPLAY_HBP,
            .hsync_front_porch = DISPLAY_HFP,
            .vsync_pulse_width = DISPLAY_VSYNC_PW,
            .vsync_back_porch = DISPLAY_VBP,
            .vsync_front_porch = DISPLAY_VFP,
        },
    };

    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_dpi(dsi_bus, &dpi_cfg, &panel));
    return panel;
}

void display_start(esp_lcd_panel_handle_t panel)
{
    /* disp_on_off is unsupported for DPI panels; the panel runs as soon as
     * init() streams video */
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_LOGI(TAG, "DPI panel started");
}

void display_fill_gradient(esp_lcd_panel_handle_t panel)
{
    void *fbs[DISPLAY_NUM_FB];
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel, DISPLAY_NUM_FB, &fbs[0], &fbs[1]));
    const size_t fb_bytes = DISPLAY_FB_BYTES;

    /* LUTs keep the inner loop division-free */
    static uint8_t r_lut[DISPLAY_H_RES], b_lut_x[DISPLAY_H_RES], b_lut_y[DISPLAY_V_RES];
    for (int x = 0; x < DISPLAY_H_RES; x++) {
        r_lut[x] = (uint8_t)((uint32_t)x * 255 / (DISPLAY_H_RES - 1));
        b_lut_x[x] = r_lut[x] / 2;
    }
    for (int y = 0; y < DISPLAY_V_RES; y++) {
        b_lut_y[y] = (uint8_t)(((uint32_t)y * 255 / (DISPLAY_V_RES - 1)) / 2);
    }

    uint8_t *row = (uint8_t *)fbs[0];
    for (int y = 0; y < DISPLAY_V_RES; y++) {
        uint8_t g = (uint8_t)(b_lut_y[y] * 2); /* == y*255/479 */
        uint8_t b_y = b_lut_y[y];
        for (int x = 0; x < DISPLAY_H_RES; x++) {
            /* memory byte order: B, G, R */
            row[(size_t)y * DISPLAY_H_RES * 3 + x * 3 + 0] = b_lut_x[x] + b_y;
            row[(size_t)y * DISPLAY_H_RES * 3 + x * 3 + 1] = g;
            row[(size_t)y * DISPLAY_H_RES * 3 + x * 3 + 2] = r_lut[x];
        }
    }
    memcpy(fbs[1], fbs[0], fb_bytes);

    /* CPU wrote the buffers: write back to PSRAM so DSI DMA sees them */
    for (int i = 0; i < DISPLAY_NUM_FB; i++) {
        ESP_ERROR_CHECK(esp_cache_msync(fbs[i], fb_bytes,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                                        ESP_CACHE_MSYNC_FLAG_UNALIGNED));
    }
    ESP_LOGI(TAG, "smooth gradient drawn");
}
