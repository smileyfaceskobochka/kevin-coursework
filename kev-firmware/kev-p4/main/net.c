/* Wi-Fi station bring-up over ESP-Hosted (see net.h).
 *
 * This is additive: it never touches the display/camera pipelines. It runs in
 * its own task so the UI stays responsive while the C6 associates.
 */
#include "net.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "robot_link.h"
#include "rtsp_stream.h"

static const char *TAG = "net";

#define NET_GOT_IP BIT0

static EventGroupHandle_t s_events;

static void net_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(s_events, NET_GOT_IP);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), reconnecting",
                 d != NULL ? d->reason : -1);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_events, NET_GOT_IP);
    }
}

static void net_task(void *arg)
{
    (void)arg;

    s_events = xEventGroupCreate();
    if (s_events == NULL) {
        ESP_LOGE(TAG, "no memory for event group");
        vTaskDelete(NULL);
        return;
    }

    /* settings_init() already brought NVS up; a second init returns
     * ESP_ERR_INVALID_STATE, which is fine. Only erase on the usual
     * "needs a clean start" errors. */
    esp_err_t nerr = nvs_flash_init();
    if (nerr == ESP_ERR_NVS_NO_FREE_PAGES ||
        nerr == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t lerr = esp_event_loop_create_default();
    if (lerr != ESP_OK && lerr != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop init failed: %s", esp_err_to_name(lerr));
        vTaskDelete(NULL);
        return;
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&icfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, net_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, net_event, NULL, NULL));

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    strncpy((char *)wc.sta.ssid, CONFIG_P4_WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, CONFIG_P4_WIFI_PASSWORD,
            sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode =
        (CONFIG_P4_WIFI_PASSWORD[0] != '\0') ? WIFI_AUTH_WPA2_PSK
                                             : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (CONFIG_P4_WIFI_SSID[0] == '\0') {
        ESP_LOGW(TAG, "no Wi-Fi SSID configured; set it under "
                      "'P4 network + RTSP' in menuconfig");
    } else {
        ESP_LOGI(TAG, "connecting to '%s'", CONFIG_P4_WIFI_SSID);
    }

    /* Wait (and keep waiting) until an address is assigned. The event handler
     * keeps reconnecting on drops, so this only blocks until the first IP. */
    xEventGroupWaitBits(s_events, NET_GOT_IP, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "network ready");

    /* lwIP is up and we have an address: now it is safe to create sockets.
     * Both services use the camera/network stacks but never touch the UI. */
    rtsp_stream_start();
    robot_link_start();

    vTaskDelete(NULL);
}

void net_start(void)
{
    if (xTaskCreate(net_task, "net", 6144, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "failed to create net task");
    }
}
