/* WebSocket slave implementation (see robot_link.h).
 *
 * esp_websocket_client runs in its own. Task context rules: send functions must
 * not be called from inside the event handler (that runs on the client task and
 * can deadlock), so replies are pushed through a queue to a dedicated sender
 * task.
 */
#include "robot_link.h"

#include <string.h>

#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "link";

/* Mirrored state: movement is the wheel-motion enable gate, action drives
 * spinny, volume/mode are stored for the UI/hand-off. */
static volatile uint8_t s_volume;
static volatile uint8_t s_movement;
static volatile uint8_t s_action;
static volatile uint8_t s_mode;

static esp_websocket_client_handle_t s_client;
static QueueHandle_t s_txq;

typedef struct {
    uint8_t b[3]; /* volume, movement, mode */
} tx_pkt_t;

static void apply_state(uint8_t volume, uint8_t movement, uint8_t action,
                        uint8_t mode)
{
    static uint8_t pv = 0xff, pm = 0xff, pa = 0xff, pmo = 0xff;
    bool changed = volume != pv || movement != pm || action != pa || mode != pmo;
    pv = volume;
    pm = movement;
    pa = action;
    pmo = mode;

    s_volume = volume;
    s_movement = movement;
    s_action = action;
    s_mode = mode;

    /* `movement` is the master wheel-motion enable gate, not a speed value:
     * the core-0 s3_link task feeds it and `action` to the wheel policy in
     * wheel_cmd.c. The PC pushes state continuously, so only log real
     * transitions to keep the console readable. */
    if (changed) {
        ESP_LOGI(TAG, "rx volume=%u movement=%u action=%u mode=%u",
                 volume, movement, action, mode);
    }
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;

    esp_websocket_event_data_t *e = data;

    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected to %s", CONFIG_P4_WS_URL);
        /* Push the current state so the PC is in sync immediately. */
        {
            tx_pkt_t p = { .b = { s_volume, s_movement, s_mode } };
            xQueueSend(s_txq, &p, 0);
        }
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "disconnected; client will reconnect");
        break;

    case WEBSOCKET_EVENT_DATA:
        if (e->op_code != 0x02) {             /* binary frames only */
            break;
        }
        if (e->payload_offset != 0 || e->data_len < 4) {
            break;
        }
        {
            const uint8_t *p = (const uint8_t *)e->data_ptr;
            apply_state(p[0], p[1], p[2], p[3]);
            /* Echo back volume, movement, mode (action is consumed here). */
            tx_pkt_t out = { .b = { p[0], p[1], p[3] } };
            xQueueSend(s_txq, &out, 0);
        }
        break;

    default:
        break;
    }
}

static void link_tx_task(void *arg)
{
    (void)arg;
    tx_pkt_t p;
    for (;;) {
        if (xQueueReceive(s_txq, &p, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (s_client != NULL && esp_websocket_client_is_connected(s_client)) {
            esp_websocket_client_send_bin(s_client, (const char *)p.b,
                                          sizeof(p.b), pdMS_TO_TICKS(1000));
        }
    }
}

void robot_link_start(void)
{
    s_txq = xQueueCreate(8, sizeof(tx_pkt_t));
    if (s_txq == NULL) {
        ESP_LOGE(TAG, "no memory for tx queue");
        return;
    }

    esp_websocket_client_config_t cfg = {
        .uri = CONFIG_P4_WS_URL,
        .reconnect_timeout_ms = 2000,
        .network_timeout_ms = 5000,
    };
    s_client = esp_websocket_client_init(&cfg);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "websocket client init failed");
        return;
    }

    esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, ws_event, NULL);

    if (xTaskCreatePinnedToCore(link_tx_task, "link_tx", 4096, NULL, 2, NULL, 1) !=
        pdPASS) {
        ESP_LOGE(TAG, "failed to create tx task");
        return;
    }

    esp_websocket_client_start(s_client);
    ESP_LOGI(TAG, "slave started -> %s", CONFIG_P4_WS_URL);
}

robot_link_state_t robot_link_state(void)
{
    if (s_client == NULL) {
        return ROBOT_LINK_OFF;
    }
    return esp_websocket_client_is_connected(s_client) ? ROBOT_LINK_ONLINE
                                                        : ROBOT_LINK_CONNECTING;
}

const char *robot_link_url(void)
{
    return CONFIG_P4_WS_URL;
}

uint8_t robot_link_volume(void)
{
    return s_volume;
}

uint8_t robot_link_movement(void)
{
    return s_movement;
}

uint8_t robot_link_action(void)
{
    return s_action;
}

uint8_t robot_link_mode(void)
{
    return s_mode;
}
