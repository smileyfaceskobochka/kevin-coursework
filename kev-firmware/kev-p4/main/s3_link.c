/* P4 <-> S3 UART link task (see s3_link.h and docs/PROTOCOL.md).
 *
 * Core 0 owns the link. Core 1 owns the face/camera pipeline and only
 * exchanges targets/telemetry through head.c's snapshot API.
 */

#include "s3_link.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "head.h"
#include "robot_link.h"
#include "s3_proto.h"

static const char *TAG = "s3_link";

#define S3_UART          UART_NUM_1
#define S3_UART_TX_GPIO  52
#define S3_UART_RX_GPIO  51
#define S3_UART_BAUD     921600

#define S3_LINK_PERIOD_MS    20
#define S3_HEARTBEAT_MS      100
#define S3_LINK_TIMEOUT_MS   500
#define S3_RX_BUF_MAX        (S3_PROTO_FRAME_MAX + 8)
#define WHEEL_REMOTE_MAX_MPS 0.5f

static volatile bool s_online;
static volatile float s_local_linear, s_local_yaw;

static uint16_t s_tx_seq;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void send_frame(uint8_t type, const uint8_t *payload, uint8_t len)
{
    uint8_t wire[S3_PROTO_FRAME_MAX];
    const size_t n = s3_proto_encode(type, s_tx_seq++, payload, len, wire,
                                     sizeof(wire));
    if (n == 0) {
        ESP_LOGW(TAG, "encode failed type=0x%02x", type);
        return;
    }
    uart_write_bytes(S3_UART, (const char *)wire, n);
}

static void send_set_head(float pan_deg, float tilt_deg)
{
    uint8_t p[S3_PROTO_SET_HEAD_LEN];
    s3_proto_put_f32(p + 0, pan_deg);
    s3_proto_put_f32(p + 4, tilt_deg);
    send_frame(S3_PROTO_MSG_SET_HEAD, p, sizeof(p));
}

static void send_set_wheel(float linear_mps, float yaw_rate_radps)
{
    uint8_t p[S3_PROTO_SET_WHEEL_LEN];
    s3_proto_put_f32(p + 0, linear_mps);
    s3_proto_put_f32(p + 4, yaw_rate_radps);
    send_frame(S3_PROTO_MSG_SET_WHEEL, p, sizeof(p));
}

static void send_heartbeat(uint32_t uptime_ms)
{
    uint8_t p[S3_PROTO_HEARTBEAT_LEN];
    p[0] = (uint8_t)(uptime_ms & 0xFFu);
    p[1] = (uint8_t)((uptime_ms >> 8) & 0xFFu);
    p[2] = (uint8_t)((uptime_ms >> 16) & 0xFFu);
    p[3] = (uint8_t)((uptime_ms >> 24) & 0xFFu);
    send_frame(S3_PROTO_MSG_HEARTBEAT, p, sizeof(p));
}

static void handle_frame(const s3_frame_t *f, uint32_t now)
{
    switch (f->type) {
    case S3_PROTO_MSG_HEARTBEAT:
        if (f->payload_len != S3_PROTO_HEARTBEAT_LEN) {
            return;
        }
        break;

    case S3_PROTO_MSG_HEAD_STATE: {
        if (f->payload_len != S3_PROTO_HEAD_STATE_LEN) {
            return;
        }
        const float pan = s3_proto_get_f32(f->payload + 0);
        const float tilt = s3_proto_get_f32(f->payload + 4);
        const uint8_t flags = f->payload[8];
        head_telemetry(pan, tilt, (flags & S3_HEAD_FLAG_BUSY) != 0,
                       (flags & S3_HEAD_FLAG_FAULT) != 0);
        break;
    }

    case S3_PROTO_MSG_WHEEL_STATE: {
        if (f->payload_len != S3_PROTO_WHEEL_STATE_LEN) {
            return;
        }
        static bool was_fault = false;
        const bool fault =
            (f->payload[16] & (S3_WHEEL_FLAG_STALL | S3_WHEEL_FLAG_FAULT)) != 0;
        if (fault != was_fault) {
            was_fault = fault;
            if (fault) {
                ESP_LOGW(TAG, "S3 wheel fault/stall reported");
            }
        }
        break;
    }

    default:
        return;
    }

    (void)now;
    if (!s_online) {
        s_online = true;
        head_link_set(true);
        ESP_LOGI(TAG, "S3 link online");
    }
}

static void link_task(void *arg)
{
    (void)arg;
    uint8_t rx[S3_RX_BUF_MAX];
    size_t rx_len = 0;
    uint8_t chunk[32];

    uint32_t last_rx = now_ms();
    uint32_t last_tx = 0;
    uint32_t last_hb = 0;
    bool reported_lost = false;

    for (;;) {
        const uint32_t now = now_ms();

        int n = uart_read_bytes(S3_UART, chunk, sizeof(chunk), 0);
        while (n > 0) {
            for (int i = 0; i < n; i++) {
                const uint8_t b = chunk[i];
                if (b == 0x00) {
                    if (rx_len > 0) {
                        s3_frame_t f;
                        if (s3_proto_decode(rx, rx_len, &f) == 0) {
                            handle_frame(&f, now);
                            last_rx = now;
                            reported_lost = false;
                        }
                    }
                    rx_len = 0;
                } else if (rx_len < sizeof(rx)) {
                    rx[rx_len++] = b;
                } else {
                    rx_len = 0; /* overflow: resync at next delimiter */
                }
            }
            n = uart_read_bytes(S3_UART, chunk, sizeof(chunk), 0);
        }

        if (now - last_rx > S3_LINK_TIMEOUT_MS && s_online) {
            s_online = false;
            head_link_set(false);
            if (!reported_lost) {
                reported_lost = true;
                ESP_LOGW(TAG, "S3 link lost");
            }
        }

        if (now - last_tx >= S3_LINK_PERIOD_MS) {
            last_tx = now;
            float pan, tilt;
            head_target_get(&pan, &tilt);
            send_set_head(pan, tilt);

            float lin = s_local_linear;
            float yaw = s_local_yaw;
            if (lin == 0.0f && yaw == 0.0f) {
                const uint8_t mv = robot_link_movement();
                if (mv == 0) {
                    lin = 0.0f;
                } else {
                    lin = ((float)mv - 128.0f) / 128.0f *
                          WHEEL_REMOTE_MAX_MPS;
                }
                yaw = 0.0f;
            }
            send_set_wheel(lin, yaw);
        }

        if (now - last_hb >= S3_HEARTBEAT_MS) {
            last_hb = now;
            send_heartbeat(now);
        }

        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void s3_link_start(void)
{
    const uart_config_t cfg = {
        .baud_rate = S3_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(S3_UART, 2048, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(S3_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(S3_UART, S3_UART_TX_GPIO,
                                 S3_UART_RX_GPIO, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));
    if (xTaskCreatePinnedToCore(link_task, "s3_link", 4096, NULL, 3, NULL, 0) !=
        pdPASS) {
        ESP_LOGE(TAG, "failed to create s3_link task");
    }
}

bool s3_link_connected(void)
{
    return s_online;
}

void s3_link_set_wheel_target(float linear_mps, float yaw_rate_radps)
{
    s_local_linear = linear_mps;
    s_local_yaw = yaw_rate_radps;
}
