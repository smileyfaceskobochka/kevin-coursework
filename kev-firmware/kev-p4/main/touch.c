#include "touch.h"

#include <stdint.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/i2c_master.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_gt911.h"

#include "panel.h"
#include "display_config.h"
#include "lvgl_app.h"
#include "lp_periph.h"

static const char *TAG = "touch";

#define TOUCH_I2C_SPEED_HZ       (100 * 1000) /* 400 kHz reads mis-sample on this wiring */

/* FT5x06 gesture IDs (GESTURE_ID register 0x01, latched on release) */
#define FT_GEST_NONE         0x00
#define FT_GEST_MOVE_UP      0x01
#define FT_GEST_MOVE_DOWN    0x02
#define FT_GEST_MOVE_LEFT    0x03
#define FT_GEST_MOVE_RIGHT   0x04
#define FT_GEST_CLICK        0x05
#define FT_GEST_DOUBLE_CLICK 0x0B
#define FT_GEST_LONG_PRESS   0x0C

static touch_kind_t s_kind = TOUCH_NONE;
static uint8_t s_gt_addr; /* chosen GT911 address for the legacy path */

/* raw device handle + controller kind for register-level access (probe
 * phase only - after the LP takeover the HP bus is gone) */
static i2c_master_dev_handle_t s_ft_raw;
static bool s_is_ft5x06;

/* latest touch point, published by the reader task for LVGL's indev */
static portMUX_TYPE s_point_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int16_t s_pt_x, s_pt_y;
static volatile bool s_pt_down = false;

static uint8_t ft_read_reg(uint8_t reg)
{
    uint8_t val = 0;
    ESP_ERROR_CHECK(i2c_master_transmit_receive(s_ft_raw, &reg, 1, &val, 1, 100));
    return val;
}

/* Backlight drag gesture: 1 px of vertical drag = 1 PWM step, so the
 * full range is a bit more than half the screen height.
 * Disabled for the robot UI: vertical drags belong to the touch UI;
 * brightness control will come back through the settings menu. */
#define BACKLIGHT_DRAG_DEADZONE  10   /* px before a drag starts adjusting */
#define BACKLIGHT_DRAG_ENABLED   0

/* Gesture actions: double-tap toggles the backlight (faded, not hard-cut) */
static void gesture_handle(uint8_t g)
{
    static const char *names[] = {
        [FT_GEST_NONE] = "none",
        [FT_GEST_MOVE_UP] = "up",
        [FT_GEST_MOVE_DOWN] = "down",
        [FT_GEST_MOVE_LEFT] = "left",
        [FT_GEST_MOVE_RIGHT] = "right",
        [FT_GEST_CLICK] = "click",
        [FT_GEST_DOUBLE_CLICK] = "double-click",
        [FT_GEST_LONG_PRESS] = "long-press",
    };
    const char *name = (g < sizeof(names) / sizeof(names[0]) && names[g])
                           ? names[g] : "unknown";

    if (g == FT_GEST_DOUBLE_CLICK) {
        static uint8_t saved = 255;
        uint8_t cur = panel_backlight_get();
        if (cur > 0) {
            saved = cur;
            panel_backlight_fade(0, 8);
            ESP_LOGI(TAG, "double-tap: backlight off (fade)");
        } else {
            panel_backlight_fade(saved ? saved : 255, 8);
            ESP_LOGI(TAG, "double-tap: backlight on (PWM=%d)", saved ? saved : 255);
        }
    } else if (g != FT_GEST_NONE) {
        ESP_LOGI(TAG, "gesture: %s (0x%02X)", name, g);
    }
}

/* Vertical drag (first touch point): up = brighter, down = dimmer.
 * Touch coordinates are already mirrored to screen space (0,0 top-left). */
static void backlight_drag(int y, bool touch_begin)
{
    if (!BACKLIGHT_DRAG_ENABLED) {
        return; /* robot UI: drags go to the UI; brightness via settings later */
    }
    static int level = 255;      /* current PWM value */
    static int last_y = 0;
    static int drag_dist = 0;    /* accumulated px since touch-down */
    static bool dragging = false;
    static int64_t last_log = 0;

    if (touch_begin) {
        last_y = y;
        drag_dist = 0;
        dragging = false;
        return;
    }

    int dy = last_y - y; /* up (y decreasing) is positive */
    last_y = y;
    drag_dist += dy;

    if (!dragging) {
        if (drag_dist > BACKLIGHT_DRAG_DEADZONE || drag_dist < -BACKLIGHT_DRAG_DEADZONE) {
            dragging = true;
        } else {
            return;
        }
    }

    if (dy == 0) {
        return;
    }
    int new_level = level + dy;
    if (new_level > 255) {
        new_level = 255;
    }
    if (new_level < 0) {
        new_level = 0;
    }
    if (new_level != level) {
        level = new_level;
        panel_backlight_set((uint8_t)level);
        int64_t now = esp_timer_get_time();
        if (now - last_log > 500000) {
            ESP_LOGI(TAG, "Backlight PWM=%d", level);
            last_log = now;
        }
    }
}

static void publish_point(int16_t x, int16_t y, bool down)
{
    portENTER_CRITICAL(&s_point_mux);
    s_pt_x = x;
    s_pt_y = y;
    s_pt_down = down;
    portEXIT_CRITICAL(&s_point_mux);
}

/* ---------------------------------------------------------------------------
 * LP-core reader: the I2C polling lives in the LP firmware; this task only
 * consumes published samples from the shared mailbox (uncached reads) and
 * keeps the gesture/drag/LVGL behavior identical to the old HP poller.
 * ------------------------------------------------------------------------- */
static void touch_task_lp(void *arg)
{
    volatile lp_periph_shared_t *sh = lp_periph_shared();
    ESP_LOGI(TAG, "Touch the screen - LP core polls, coordinates are printed here");
    bool was_touched = false;
    uint32_t last_seq = sh->touch_seq;
    for (;;) {
        uint32_t seq = sh->touch_seq;
        if (seq != last_seq) {
            last_seq = seq;
            bool touched = sh->down != 0;
            int16_t x = sh->x;
            int16_t y = sh->y;
            if (touched) {
                backlight_drag(y, !was_touched);
                publish_point(x, y, true);
                /* throttle repeat logs while a finger stays down */
                static int64_t last_log = 0;
                int64_t now = esp_timer_get_time();
                if (!was_touched || now - last_log > 500000) {
                    ESP_LOGI(TAG, "Touch: (%" PRId16 ", %" PRId16 ")", x, y);
                    last_log = now;
                }
            } else {
                if (was_touched) {
                    /* release: the FT5x06 latches GESTURE_ID (0x01) here */
                    gesture_handle(sh->gesture);
                }
                publish_point(0, 0, false);
            }
            was_touched = touched;
        }
        /* The LP core publishes at 10 ms; polling the mailbox at the same
         * cadence keeps wakeups/s low without adding noticeable latency. */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---------------------------------------------------------------------------
 * Legacy HP path (GT911 fallback panels): the esp_lcd_touch driver reads
 * the controller from the HP bus, exactly as before the LP takeover.
 * ------------------------------------------------------------------------- */
static esp_lcd_touch_handle_t s_tp;

/* Polling task: read points, log (throttled) coordinates. */
static void touch_task_legacy(void *arg)
{
    ESP_LOGI(TAG, "Touch the screen - coordinates are printed here");
    bool was_touched = false;
    while (1) {
        esp_err_t err = esp_lcd_touch_read_data(s_tp);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "touch read failed: %s", esp_err_to_name(err));
        }

        uint8_t points = 0;
        esp_lcd_touch_point_data_t data[CONFIG_ESP_LCD_TOUCH_MAX_POINTS] = {0};
        esp_lcd_touch_get_data(s_tp, data, &points,
                               CONFIG_ESP_LCD_TOUCH_MAX_POINTS);
        bool touched = points > 0;
        if (touched) {
            if (!was_touched) {
                backlight_drag(data[0].y, true);
            } else {
                backlight_drag(data[0].y, false);
            }
            publish_point((int16_t)data[0].x, (int16_t)data[0].y, true);
            /* throttle repeat logs while a finger stays down */
            static int64_t last_log = 0;
            int64_t now = esp_timer_get_time();
            if (!was_touched || now - last_log > 500000) {
                ESP_LOGI(TAG, "Touch: %u point(s), first = (%" PRIu16 ", %" PRIu16 ")",
                         (unsigned)points, data[0].x, data[0].y);
                last_log = now;
            }
        } else {
            publish_point(0, 0, false);
            if (was_touched && s_is_ft5x06 && s_ft_raw) {
                /* release: the FT5x06 latches GESTURE_ID (0x01) here */
                gesture_handle(ft_read_reg(0x01));
            }
        }
        was_touched = touched;
        /* 10 ms poll matches the tuned controller report period */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---------------------------------------------------------------------------
 * Probe (HP bus, runs BEFORE the LP takeover)
 * ------------------------------------------------------------------------- */
static bool touch_probe_addr(i2c_master_bus_handle_t bus, uint8_t addr)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        if (i2c_master_probe(bus, addr, 100) == ESP_OK) {
            return true;
        }
        i2c_master_bus_reset(bus);
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

touch_kind_t touch_probe(void)
{
    i2c_master_bus_handle_t bus = panel_i2c_bus();

    if (touch_probe_addr(bus, 0x38)) {
        s_kind = TOUCH_FT5X06;
        ESP_LOGI(TAG, "FocalTech FT5x06 touch found at 0x38");
    } else if (touch_probe_addr(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS)) {
        s_kind = TOUCH_GT911;
        s_gt_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
        ESP_LOGI(TAG, "GT911 touch found at 0x5D");
    } else if (touch_probe_addr(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP)) {
        s_kind = TOUCH_GT911;
        s_gt_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
        ESP_LOGI(TAG, "GT911 touch found at 0x14");
    } else {
        ESP_LOGE(TAG, "No touch controller found on I2C");
        /* Diagnostic: list every device that ACKs on the bus */
        ESP_LOGI(TAG, "I2C bus scan (0x03-0x77):");
        for (uint8_t a = 0x03; a <= 0x77; a++) {
            if (i2c_master_probe(bus, a, 20) == ESP_OK) {
                ESP_LOGI(TAG, "  device at 0x%02X", a);
            }
        }
        return s_kind;
    }

    if (s_kind == TOUCH_FT5X06) {
        /* register-level boot diagnostics (still on the HP bus) */
        i2c_device_config_t raw_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = 0x38,
            .scl_speed_hz = TOUCH_I2C_SPEED_HZ,
        };
        ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &raw_cfg, &s_ft_raw));
        uint8_t mode = ft_read_reg(0x00), firm = ft_read_reg(0xA6);
        uint8_t ven = ft_read_reg(0xA8), status = ft_read_reg(0x02);
        ESP_LOGI(TAG, "FT5x06 raw: mode=0x%02X firm=0x%02X vendor=0x%02X status=0x%02X",
                 mode, firm, ven, status);
        /* Note: this panel's controller ignores ID_G_* config writes (0x88
         * PERIODACTIVE / 0x89 PERIODMONITOR read back 0xFF; threshold stays
         * at its panel default 45) even via the datasheet test-mode path.
         * Its default 60 fps scan + the 10 ms LP poll already sample every
         * report, so the drag feel is report-limited, not poll-limited. */
        /* diagnostics done: free the bus for panel_lp_start()'s cleanup */
        i2c_master_bus_rm_device(s_ft_raw);
        s_ft_raw = NULL;
    }
    s_is_ft5x06 = (s_kind == TOUCH_FT5X06);
    return s_kind;
}

/* Start the reader path matching the probe result. Call after the LP
 * takeover decision (panel_lp_start already ran when s_kind == FT5x06). */
void touch_start(void)
{
    if (s_kind == TOUCH_FT5X06) {
        xTaskCreatePinnedToCore(touch_task_lp, "touch", 3072, NULL, 4, NULL, 0);
    } else if (s_kind == TOUCH_GT911) {
        i2c_master_bus_handle_t bus = panel_i2c_bus();

        esp_lcd_panel_io_i2c_config_t io_cfg =
            (esp_lcd_panel_io_i2c_config_t)ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        io_cfg.dev_addr = s_gt_addr ? s_gt_addr : ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
        io_cfg.scl_speed_hz = TOUCH_I2C_SPEED_HZ;

        esp_lcd_panel_io_handle_t tp_io = NULL;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(bus, &io_cfg, &tp_io));

        const esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_H_RES,
            .y_max = DISPLAY_V_RES,
            .rst_gpio_num = GPIO_NUM_NC,
            .int_gpio_num = GPIO_NUM_NC,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            .flags = {
                /* panel reports inverted axes: touching top-left gives (799,477) */
                .swap_xy = false,
                .mirror_x = true,
                .mirror_y = true,
            },
        };
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, &s_tp));

        xTaskCreatePinnedToCore(touch_task_legacy, "touch", 4096, NULL, 4, NULL, 0);
    } else {
        ESP_LOGW(TAG, "no touch controller: LVGL pointer input disabled");
    }

    /* hand the controller to LVGL as a pointer device (LVGL polls shared
     * state; the reader task is the only source) */
    lvgl_input_attach();
}

bool touch_get_point(int16_t *x, int16_t *y)
{
    portENTER_CRITICAL(&s_point_mux);
    *x = s_pt_x;
    *y = s_pt_y;
    bool down = s_pt_down;
    portEXIT_CRITICAL(&s_point_mux);
    return down;
}
