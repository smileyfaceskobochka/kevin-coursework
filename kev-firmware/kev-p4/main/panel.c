#include "panel.h"

#include <stdint.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_ldo_regulator.h"
#include "driver/i2c_master.h"

#include "ulp_lp_core.h"     /* HP-side LP-core load/run */
#include "lp_core_i2c.h"     /* HP-side LP-I2C controller init */
#include "lp_link.h"

static const char *TAG = "panel";

/* ---------------------------------------------------------------------------
 * Wiring / register map
 * ------------------------------------------------------------------------- */
#define PANEL_I2C_PORT           I2C_NUM_1
#define PANEL_I2C_SDA            GPIO_NUM_7
#define PANEL_I2C_SCL            GPIO_NUM_8
#define PANEL_I2C_SPEED_HZ       (100 * 1000)

/* Atmel ATTINY88 on the panel: power management + backlight PWM
 * (I2C register map from panel-raspberrypi-touchscreen.c) */
#define ATTINY_I2C_ADDR          0x45
#define ATTINY_REG_ID            0x80
#define ATTINY_REG_PORTA         0x81 /* BIT(2)=hflip, BIT(3)=vflip */
#define ATTINY_REG_PORTB         0x82 /* BIT(0): power-on done */
#define ATTINY_REG_POWERON       0x85
#define ATTINY_REG_PWM           0x86

static i2c_master_dev_handle_t s_attiny;
static TaskHandle_t s_bl_task; /* legacy HP fade engine, removed on takeover */

/* The panel bus occasionally NACKs the first transactions after boot (and
 * the ATtiny88 is known to be flaky); retry with a bus FSM reset instead of
 * silently skipping the boot panel power cut. */
#define PANEL_I2C_RETRIES       8
#define PANEL_I2C_RETRY_MS      5

/* embedded LP-core peripheral controller (ulp_embed_binary("ulp_periph", ...)) */
extern const uint8_t _binary_ulp_periph_bin_start[] asm("_binary_ulp_periph_bin_start");
extern const uint8_t _binary_ulp_periph_bin_end[]   asm("_binary_ulp_periph_bin_end");

static void backlight_task(void *arg);

/* ---------------------------------------------------------------------------
 * I2C master for the ATtiny88 + touch (GPIO7=SDA, GPIO8=SCL)
 *
 * HP-owned only until the LP-core takeover: after panel_lp_start() the pads
 * are routed to the LP I2C controller, this bus is deleted and every
 * attiny_* access goes through the LP mailbox instead.
 * ------------------------------------------------------------------------- */
i2c_master_bus_handle_t panel_i2c_bus(void)
{
    static i2c_master_bus_handle_t bus = NULL;
    if (bus) {
        return bus;
    }
    i2c_master_bus_config_t cfg = {
        .i2c_port = PANEL_I2C_PORT,
        .sda_io_num = PANEL_I2C_SDA,
        .scl_io_num = PANEL_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &bus));
    return bus;
}

/* ---------------------------------------------------------------------------
 * LP-core takeover: the 40 MHz LP core becomes the sole owner of the panel
 * bus - touch polling + ATtiny88 access. HP talks to it via the mailbox in
 * LP RAM (see lp_link.h / lp_periph.h); the HP I2C controller is released
 * because its pads now belong to the LP domain.
 * ------------------------------------------------------------------------- */

void panel_lp_start(bool touch_en, uint8_t touch_addr)
{
    /* configure + route the LP I2C controller to the panel pads. After
     * this the HP I2C controller is dead on GPIO7/8. */
    lp_core_i2c_cfg_t i2c_cfg = {
        .i2c_pin_cfg = {
            .sda_io_num = PANEL_I2C_SDA,
            .scl_io_num = PANEL_I2C_SCL,
            .sda_pullup_en = true,
            .scl_pullup_en = true,
        },
        .i2c_timing_cfg = { .clk_speed_hz = PANEL_I2C_SPEED_HZ },
        .i2c_src_clk = LP_I2C_SCLK_LP_FAST,
    };
    ESP_ERROR_CHECK(lp_core_i2c_master_init(LP_I2C_NUM_0, &i2c_cfg));

    ESP_ERROR_CHECK(ulp_lp_core_load_binary(_binary_ulp_periph_bin_start,
                                            _binary_ulp_periph_bin_end -
                                            _binary_ulp_periph_bin_start));

    /* config after load (load zeroes LP RAM), before run */
    volatile lp_periph_shared_t *sh = lp_periph_shared();
    sh->cmd_seq = 0;
    sh->cmd_acked = 0;
    sh->rd_result = 0;
    sh->touch_en = touch_en;
    sh->touch_addr = touch_addr;

    ulp_lp_core_cfg_t run_cfg = {
        .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU,
    };
    ESP_ERROR_CHECK(ulp_lp_core_run(&run_cfg));

    bool ready = false;
    for (int i = 0; i < 200; i++) {
        if (sh->lp_ready) {
            ready = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!ready) {
        ESP_LOGE(TAG, "LP core did not report ready - panel bus orphaned");
    }

    /* the HP fade task would fight the LP engine over the mailbox */
    if (s_bl_task) {
        vTaskDelete(s_bl_task);
        s_bl_task = NULL;
    }
    lp_link_set_running(true);
    ESP_LOGI(TAG, "LP core owns the panel bus (touch %s)",
             touch_en ? "on" : "off");

    /* release the dead HP bus so no HP code can ever issue a transaction:
     * probe-phase devices (ATtiny, touch raw) must be unregistered */
    if (s_attiny) {
        i2c_master_bus_rm_device(s_attiny);
        s_attiny = NULL;
    }
    ESP_ERROR_CHECK(i2c_del_master_bus(panel_i2c_bus()));
}

/* ---------------------------------------------------------------------------
 * ATtiny88 register access: HP I2C before the takeover, LP mailbox after.
 * ------------------------------------------------------------------------- */
static bool panel_i2c_retry_reset(void)
{
    esp_err_t err = i2c_master_bus_reset(panel_i2c_bus());
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "panel I2C bus reset failed: %s", esp_err_to_name(err));
    }
    vTaskDelay(pdMS_TO_TICKS(PANEL_I2C_RETRY_MS));
    return true;
}

static void attiny_write(uint8_t reg, uint8_t val)
{
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_ATTINY_WR, reg, val, false);
        return;
    }
    uint8_t buf[2] = { reg, val };
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < PANEL_I2C_RETRIES; attempt++) {
        err = i2c_master_transmit(s_attiny, buf, sizeof(buf), 100);
        if (err == ESP_OK) {
            return;
        }
        panel_i2c_retry_reset();
    }
    /* a failed write must not kill boot - log and continue */
    ESP_LOGW(TAG, "attiny_write(%u) failed after %d tries: %s",
             reg, PANEL_I2C_RETRIES, esp_err_to_name(err));
}

static uint8_t attiny_read(uint8_t reg)
{
    if (lp_link_running()) {
        return (uint8_t)lp_link_cmd(LP_CMD_ATTINY_RD, reg, 0, true);
    }
    uint8_t val = 0;
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < PANEL_I2C_RETRIES; attempt++) {
        err = i2c_master_transmit_receive(s_attiny, &reg, 1, &val, 1, 100);
        if (err == ESP_OK) {
            return val;
        }
        panel_i2c_retry_reset();
    }
    ESP_LOGW(TAG, "attiny_read(%u) failed after %d tries: %s",
             reg, PANEL_I2C_RETRIES, esp_err_to_name(err));
    return 0;
}

/* ---------------------------------------------------------------------------
 * DSI PHY power: LDO3 @ 2.5 V feeds VDD_MIPI_DPHY on this board
 * ------------------------------------------------------------------------- */
void panel_phy_power_on(void)
{
    static esp_ldo_channel_handle_t phy_pwr = NULL;
    if (phy_pwr) {
        return; /* already acquired */
    }
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = 3,
        .voltage_mv = 2500,
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &phy_pwr));
    ESP_LOGI(TAG, "MIPI DSI PHY powered on (LDO3, 2.5 V)");
}

/* ---------------------------------------------------------------------------
 * ATtiny88 power MCU (probe phase, still on the HP bus)
 * ------------------------------------------------------------------------- */
void panel_power_mcu_init(void)
{
    i2c_master_bus_handle_t bus = panel_i2c_bus();
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ATTINY_I2C_ADDR,
        .scl_speed_hz = PANEL_I2C_SPEED_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &s_attiny));

    uint8_t id = attiny_read(ATTINY_REG_ID);
    if (id == 0xDE || id == 0xC3) {
        ESP_LOGI(TAG, "Panel ATTINY88 MCU found, fw rev 0x%02X", id);
    } else {
        ESP_LOGW(TAG, "ATTINY88 ID read returned 0x%02X (expected 0xDE/0xC3)", id);
    }
    /* cut panel power at boot: the ICN6211 loses its config and the glass
     * drains, so garbage from a previous session can never be displayed */
    attiny_write(ATTINY_REG_POWERON, 0);
    attiny_write(ATTINY_REG_PWM, 0); /* known-dark backlight state */

    /* HP fade engine: only serves the legacy (no LP takeover) path, e.g.
     * a GT911 panel. Deleted again by panel_lp_start(). */
    xTaskCreatePinnedToCore(backlight_task, "blfade", 2048, NULL, 3, &s_bl_task, 0);
}

void panel_power_on(void)
{
    if (lp_link_running()) {
        /* Always do a clean off->on cycle here, after DSI streaming has
         * started, so the ICN6211 re-locks even if the boot-time HP cut
         * failed while the bus was busy. */
        lp_link_cmd(LP_CMD_ATTINY_WR, ATTINY_REG_POWERON, 0, false);
        vTaskDelay(pdMS_TO_TICKS(50));
        lp_link_cmd(LP_CMD_ATTINY_WR, ATTINY_REG_PWM, 0, false);
        vTaskDelay(pdMS_TO_TICKS(10));
        uint8_t portb = (uint8_t)lp_link_cmd(LP_CMD_POWERON, 0, 0, true);
        ESP_LOGI(TAG, "panel power-cycled via LP (PORTB=0x%02X, ICN6211 configured)", portb);
        return;
    }
    attiny_write(ATTINY_REG_POWERON, 1);
    /* wait for nPWRDWN to go low (PORTB BIT(0)) - typically a few ms */
    for (int i = 0; i < 100; i++) {
        if (attiny_read(ATTINY_REG_PORTB) & 1) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGI(TAG, "panel powered (ICN6211 configured by its MCU)");
}

/* ---------------------------------------------------------------------------
 * Backlight: fade engine lives with the bus owner (LP core after takeover,
 * a small HP task in legacy mode). set() syncs both variables so direct
 * writes (touch drag) never fight the fade.
 * ------------------------------------------------------------------------- */
static volatile uint8_t s_bl_cur = 0;    /* value last written to REG_PWM */
static volatile uint8_t s_bl_target = 0; /* fade destination */
static volatile uint8_t s_bl_step = 16;  /* units per tick while fading */

static void backlight_task(void *arg)
{
    for (;;) {
        uint8_t cur = s_bl_cur;
        uint8_t target = s_bl_target;
        if (cur != target) {
            uint8_t step = s_bl_step ? s_bl_step : 1;
            if (cur < target) {
                cur = (target - cur > step) ? (uint8_t)(cur + step) : target;
            } else {
                cur = (cur - target > step) ? (uint8_t)(cur - step) : target;
            }
            attiny_write(ATTINY_REG_PWM, cur);
            s_bl_cur = cur;
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

void panel_backlight_set(uint8_t pwm)
{
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_PWM_SET, pwm, 0, false);
        s_bl_cur = pwm; /* touch-drag throttle logs read this */
        return;
    }
    s_bl_target = pwm;
    s_bl_cur = pwm;
    attiny_write(ATTINY_REG_PWM, pwm);
}

void panel_backlight_fade(uint8_t target, uint8_t step)
{
    if (lp_link_running()) {
        lp_link_cmd(LP_CMD_PWM_FADE, target, step, false);
        s_bl_target = target;
        return;
    }
    s_bl_target = target;
    s_bl_step = step;
}

uint8_t panel_backlight_get(void)
{
    return s_bl_cur;
}

void panel_backlight_on(void)
{
    attiny_write(ATTINY_REG_PORTA, 0x04); /* same orientation as RPi firmware */
    panel_backlight_fade(255, 16);        /* non-blocking boot fade-in */
    ESP_LOGI(TAG, "Backlight fading in (ATTINY88 PWM 0->255)");
}
