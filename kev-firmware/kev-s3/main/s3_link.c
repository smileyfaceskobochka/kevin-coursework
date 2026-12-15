#include "s3_link.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "motion.h"
#include "s3_config.h"
#include "s3_proto.h"

static const char *TAG = "s3_link";

#define LINK_UART              UART_NUM_1
#define LINK_TASK_PERIOD_MS    10
#define LINK_STATE_PERIOD_MS   20
#define LINK_HEARTBEAT_MS      100

static motion_targets_t s_pending;
static uint16_t s_tx_seq;
static uint32_t s_last_rx_ms;
static bool s_link_up;

/* COBS frame reassembly state (bytes between 0x00 delimiters). */
static uint8_t s_rx_frame[S3_PROTO_FRAME_MAX];
static size_t s_rx_len;
static bool s_rx_discard;

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void send_frame(uint8_t type, const uint8_t *payload, uint8_t len)
{
    uint8_t out[S3_PROTO_FRAME_MAX];
    size_t n = s3_proto_encode(type, s_tx_seq++, payload, len, out, sizeof(out));
    if (n == 0) {
        ESP_LOGW(TAG, "encode failed for msg 0x%02x", type);
        return;
    }
    int written = uart_write_bytes(LINK_UART, (const char *)out, n);
    if (written < 0 || (size_t)written != n) {
        ESP_LOGD(TAG, "uart write failed");
    }
}

static void update_link_status(uint32_t now_ms)
{
    s_last_rx_ms = now_ms;
    if (!s_link_up) {
        s_link_up = true;
        ESP_LOGI(TAG, "P4 link up");
    }
}

static void expire_link(uint32_t now_ms)
{
    if (s_link_up && (uint32_t)(now_ms - s_last_rx_ms) > LINK_TIMEOUT_MS) {
        s_link_up = false;
        ESP_LOGW(TAG, "P4 link down");
    }
}

static void handle_frame(const s3_frame_t *f, uint32_t now_ms)
{
    switch (f->type) {
    case S3_PROTO_MSG_SET_HEAD: {
        if (f->payload_len != S3_PROTO_SET_HEAD_LEN) {
            return;
        }
        float pan = s3_proto_get_f32(f->payload);
        float tilt = s3_proto_get_f32(f->payload + 4);
        if (!isfinite(pan) || !isfinite(tilt)) {
            return;
        }
        s_pending.pan_deg = clampf(pan, -HEAD_PAN_LIMIT, HEAD_PAN_LIMIT);
        s_pending.tilt_deg = clampf(tilt, -HEAD_TILT_LIMIT, HEAD_TILT_LIMIT);
        s_pending.rx_ms = now_ms;
        s_pending.valid = true;
        motion_set_targets(&s_pending);
        update_link_status(now_ms);
        break;
    }
    case S3_PROTO_MSG_SET_WHEEL: {
        if (f->payload_len != S3_PROTO_SET_WHEEL_LEN) {
            return;
        }
        float linear = s3_proto_get_f32(f->payload);
        float yaw = s3_proto_get_f32(f->payload + 4);
        if (!isfinite(linear) || !isfinite(yaw)) {
            return;
        }
        s_pending.linear_mps = clampf(linear, -WHEEL_MAX_LINEAR_MPS,
                                      WHEEL_MAX_LINEAR_MPS);
        s_pending.yaw_rate_radps = yaw;
        s_pending.rx_ms = now_ms;
        s_pending.valid = true;
        motion_set_targets(&s_pending);
        update_link_status(now_ms);
        break;
    }
    case S3_PROTO_MSG_HEARTBEAT:
        if (f->payload_len != S3_PROTO_HEARTBEAT_LEN) {
            return;
        }
        s_pending.rx_ms = now_ms;
        s_pending.valid = true;
        motion_set_targets(&s_pending);
        update_link_status(now_ms);
        break;
    case S3_PROTO_MSG_STOP:
        if (f->payload_len != S3_PROTO_STOP_LEN) {
            return;
        }
        s_pending.pan_deg = 0.0f;
        s_pending.tilt_deg = 0.0f;
        s_pending.linear_mps = 0.0f;
        s_pending.yaw_rate_radps = 0.0f;
        s_pending.rx_ms = now_ms;
        s_pending.valid = true;
        motion_set_targets(&s_pending);
        update_link_status(now_ms);
        break;
    default:
        /* Unknown message types are dropped without disturbing the parser. */
        break;
    }
}

static void feed_rx_byte(uint8_t b, uint32_t now_ms)
{
    if (b == 0x00) {
        if (!s_rx_discard && s_rx_len > 0) {
            s3_frame_t frame;
            if (s3_proto_decode(s_rx_frame, s_rx_len, &frame) == 0) {
                handle_frame(&frame, now_ms);
            }
            /* Invalid / corrupt frames are dropped. */
        }
        s_rx_len = 0;
        s_rx_discard = false;
        return;
    }
    if (s_rx_discard) {
        return;
    }
    if (s_rx_len < sizeof(s_rx_frame)) {
        s_rx_frame[s_rx_len++] = b;
    } else {
        /* Oversized frame: discard until the next delimiter. */
        s_rx_len = 0;
        s_rx_discard = true;
    }
}

static void poll_uart(uint32_t now_ms)
{
    uint8_t buf[64];
    int n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
    for (int i = 0; i < n; i++) {
        feed_rx_byte(buf[i], now_ms);
    }
}

static void send_heartbeat(void)
{
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000);
    uint8_t payload[S3_PROTO_HEARTBEAT_LEN];
    payload[0] = (uint8_t)(up & 0xFFu);
    payload[1] = (uint8_t)((up >> 8) & 0xFFu);
    payload[2] = (uint8_t)((up >> 16) & 0xFFu);
    payload[3] = (uint8_t)((up >> 24) & 0xFFu);
    send_frame(S3_PROTO_MSG_HEARTBEAT, payload, sizeof(payload));
}

static void send_telemetry(void)
{
    motion_telemetry_t tel;
    motion_get_telemetry(&tel);

    uint8_t head[S3_PROTO_HEAD_STATE_LEN];
    s3_proto_put_f32(head, tel.pan_deg);
    s3_proto_put_f32(head + 4, tel.tilt_deg);
    head[8] = tel.head_flags;
    send_frame(S3_PROTO_MSG_HEAD_STATE, head, sizeof(head));

    uint8_t wheel[S3_PROTO_WHEEL_STATE_LEN];
    s3_proto_put_f32(wheel, tel.linear_mps);
    s3_proto_put_f32(wheel + 4, tel.yaw_rate_radps);
    s3_proto_put_f32(wheel + 8, tel.odom_left_m);
    s3_proto_put_f32(wheel + 12, tel.odom_right_m);
    wheel[16] = tel.wheel_flags;
    send_frame(S3_PROTO_MSG_WHEEL_STATE, wheel, sizeof(wheel));
}

static void s3_link_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t elapsed_ms = 0;

    while (1) {
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        poll_uart(now_ms);
        expire_link(now_ms);

        if (elapsed_ms % LINK_STATE_PERIOD_MS == 0) {
            send_telemetry();
        }
        if (elapsed_ms % LINK_HEARTBEAT_MS == 0) {
            send_heartbeat();
        }

        elapsed_ms += LINK_TASK_PERIOD_MS;
        if (elapsed_ms >= LINK_HEARTBEAT_MS) {
            elapsed_ms = 0;
        }
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(LINK_TASK_PERIOD_MS));
    }
}

void s3_link_start(void)
{
    const uart_config_t cfg = {
        .baud_rate = LINK_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(LINK_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(LINK_UART, PIN_UART_TX, PIN_UART_RX,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(LINK_UART, 1024, 256, 0, NULL, 0));

    memset(&s_pending, 0, sizeof(s_pending));
    s_rx_len = 0;
    s_rx_discard = false;
    s_link_up = false;
    s_last_rx_ms = 0;
    s_tx_seq = 0;

    BaseType_t ok = xTaskCreatePinnedToCore(s3_link_task, "s3_link", 4096,
                                            NULL, 3, NULL, 0);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create s3_link task");
    }
}
