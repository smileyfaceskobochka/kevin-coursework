/* Wi-Fi station bring-up over ESP-Hosted (see net.h).
 *
 * This is additive: it never touches the display/camera pipelines. It runs in
 * its own task so the UI stays responsive while the C6 associates.
 */
#include "net.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "robot_link.h"
#include "rtsp_stream.h"
#include "settings.h"

static const char *TAG = "net";

#define NET_GOT_IP BIT0

/* Hostname used for DHCP and mDNS: the robot answers as kevin.local. */
#define NET_HOSTNAME "kevin"

static EventGroupHandle_t s_events;

/* Published station state for the UI. Small strings under a spinlock is
 * cheaper than a mutex and the copies are short. */
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static net_state_t s_state;
static char s_ssid[33];
static char s_ip[16];
static int8_t s_rssi;

static bool s_has_config;
static bool s_wifi_ready;
static volatile bool s_reload;

static void publish_state(net_state_t state)
{
    taskENTER_CRITICAL(&s_status_lock);
    s_state = state;
    taskEXIT_CRITICAL(&s_status_lock);
}

static void publish_ssid(const char *ssid)
{
    taskENTER_CRITICAL(&s_status_lock);
    strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    taskEXIT_CRITICAL(&s_status_lock);
}

static void publish_ip(const char *ip)
{
    taskENTER_CRITICAL(&s_status_lock);
    strncpy(s_ip, ip, sizeof(s_ip) - 1);
    s_ip[sizeof(s_ip) - 1] = '\0';
    taskEXIT_CRITICAL(&s_status_lock);
}

static void publish_rssi(int8_t rssi)
{
    taskENTER_CRITICAL(&s_status_lock);
    s_rssi = rssi;
    taskEXIT_CRITICAL(&s_status_lock);
}

static void net_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_has_config) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(s_events, NET_GOT_IP);
        publish_ip("");
        publish_rssi(0);
        publish_state(s_has_config ? NET_STATE_CONNECTING : NET_STATE_OFF);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), reconnecting",
                 d != NULL ? d->reason : -1);
        if (s_has_config) {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "got IP %s", ip);
        publish_ip(ip);
        publish_state(NET_STATE_ONLINE);
        xEventGroupSetBits(s_events, NET_GOT_IP);
    }
}

/* Choose the saved credentials, falling back to the build-time network when
 * the user has not overridden anything. */
static void effective_credentials(const settings_t *st, const char **ssid,
                                  const char **password)
{
    if (st->wifi_ssid[0] != '\0') {
        *ssid = st->wifi_ssid;
        *password = st->wifi_password;
    } else {
        *ssid = CONFIG_P4_WIFI_SSID;
        *password = CONFIG_P4_WIFI_PASSWORD;
    }
}

/* Apply the saved credentials. `initial` runs before esp_wifi_start(); later
 * calls reconnect a running station. */
static void apply_config(bool initial)
{
    const settings_t *st = settings_get();
    const char *ssid = NULL;
    const char *password = NULL;
    effective_credentials(st, &ssid, &password);

    publish_ssid(ssid);

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    size_t slen = strlen(ssid);
    if (slen > sizeof(wc.sta.ssid)) {
        slen = sizeof(wc.sta.ssid);
    }
    memcpy(wc.sta.ssid, ssid, slen);
    size_t plen = strlen(password);
    if (plen > sizeof(wc.sta.password)) {
        plen = sizeof(wc.sta.password);
    }
    memcpy(wc.sta.password, password, plen);
    wc.sta.threshold.authmode = (password[0] != '\0') ? WIFI_AUTH_WPA2_PSK
                                                      : WIFI_AUTH_OPEN;

    s_has_config = ssid[0] != '\0';
    if (!s_has_config) {
        publish_ip("");
        publish_rssi(0);
        publish_state(NET_STATE_OFF);
        if (!initial) {
            esp_wifi_disconnect();
        }
        if (initial) {
            ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
            ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
            ESP_ERROR_CHECK(esp_wifi_start());
            s_wifi_ready = true;
        }
        ESP_LOGW(TAG, "no Wi-Fi SSID configured; set one on the Settings tab "
                      "or under 'P4 network + RTSP' in menuconfig");
        return;
    }

    publish_state(NET_STATE_CONNECTING);

    if (initial) {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_ready = true;
        ESP_LOGI(TAG, "connecting to '%s'", ssid);
    } else if (s_wifi_ready) {
        esp_wifi_disconnect();
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
        esp_wifi_connect();
        ESP_LOGI(TAG, "applying Wi-Fi settings, connecting to '%s'", ssid);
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

    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    if (sta != NULL) {
        /* DHCP option 12 and the mDNS host label both say "kevin". */
        (void)esp_netif_set_hostname(sta, NET_HOSTNAME);
    }

    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&icfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, net_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, net_event, NULL, NULL));

    /* Starts the station even with an empty SSID, so the Settings tab can
     * configure a network later without a reboot. */
    apply_config(true);

    bool services_started = false;
    bool mdns_started = false;

    /* Stay alive: the event handler reconnects after drops and the UI can
     * request a credential reload through net_apply_settings(). */
    for (;;) {
        if (s_reload) {
            s_reload = false;
            apply_config(false);
        }

        const EventBits_t bits = xEventGroupWaitBits(
            s_events, NET_GOT_IP, pdTRUE, pdTRUE, pdMS_TO_TICKS(1000));

        if ((bits & NET_GOT_IP) != 0) {
            publish_state(NET_STATE_ONLINE);

            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                publish_rssi(ap.rssi);
            }

            if (!mdns_started) {
                if (mdns_init() == ESP_OK &&
                    mdns_hostname_set(NET_HOSTNAME) == ESP_OK &&
                    mdns_instance_name_set("Kevin robot") == ESP_OK) {
                    (void)mdns_service_add(NULL, "_rtsp", "_tcp",
                                           CONFIG_P4_RTSP_PORT, NULL, 0);
                    (void)mdns_service_txt_item_set("_rtsp", "_tcp", "path",
                                                    CONFIG_P4_RTSP_PATH);
                    mdns_started = true;
                    ESP_LOGI(TAG, "mDNS ready: kevin.local, "
                                  "rtsp://kevin.local:%d%s",
                             CONFIG_P4_RTSP_PORT, CONFIG_P4_RTSP_PATH);
                } else {
                    ESP_LOGW(TAG, "mDNS init failed; kevin.local unavailable");
                }
            }

            /* lwIP is up and we have an address: now it is safe to create
             * sockets. Both services survive later reconnects themselves. */
            if (!services_started) {
                ESP_LOGI(TAG, "network ready");
                rtsp_stream_start();
                robot_link_start();
                services_started = true;
            }
        }
    }
}

void net_start(void)
{
    if (xTaskCreatePinnedToCore(net_task, "net", 6144, NULL, 2, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "failed to create net task");
    }
}

void net_apply_settings(void)
{
    s_reload = true;
}

void net_get_status(net_status_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_status_lock);
    out->state = s_state;
    memcpy(out->ssid, s_ssid, sizeof(out->ssid));
    memcpy(out->ip, s_ip, sizeof(out->ip));
    out->rssi = s_rssi;
    taskEXIT_CRITICAL(&s_status_lock);
}
