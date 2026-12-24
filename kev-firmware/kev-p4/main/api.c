

#include <stdio.h>
#include <string.h>

#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "esp_audio_dec_default.h"
#include "esp_audio_enc_default.h"
#include "esp_video_dec_default.h"
#include "esp_video_enc_default.h"
#include "media_lib_adapter.h"

#include "esp_config_storage.h"
#include "esp_service.h"
#include "esp_wifi_service.h"
#include "esp_wifi_service_profile_mgr.h"

#include "rtsp_cli.h"
#include "rtsp_example.h"
#include "rtsp_settings.h"

#define RTSP_LCD_FRAME_BUFFER_NUM  (2)

/* esp_wifi_service performs one direct attempt per request and does not retry.
   Retry so ESP32-P4 can recover when the first attempt starts before the
   esp_hosted slave is ready. */
#define RTSP_WIFI_ATTEMPTS          3
#define RTSP_WIFI_ATTEMPT_WAIT_SEC  10

static const char *TAG = "RTSP_EXAMPLE";

static esp_config_storage_t s_wifi_store;
static esp_wifi_service_profile_mgr_t s_wifi_profiles;
static esp_wifi_service_t *s_wifi_service;

static esp_err_t init_wifi(void)
{
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Init netif");

    static esp_config_storage_nvs_t nvs_cfg = {
        .nvs_namespace = "rtsp_wifi",
        .key_primary = "prof_p",
        .key_backup = "prof_b",
    };
    ESP_RETURN_ON_ERROR(esp_config_storage_init_nvs(&nvs_cfg, &s_wifi_store), TAG, "Init Wi-Fi store");

    esp_wifi_service_profile_mgr_cfg_t profile_cfg = {
        .max_profiles = 4,
        .storage = s_wifi_store,
    };
    ESP_RETURN_ON_ERROR(esp_wifi_service_profile_mgr_init(&profile_cfg, &s_wifi_profiles), TAG, "Init profiles");

    esp_wifi_service_config_t wifi_cfg = {
        .name = "rtsp_wifi",
        .profile_manager = s_wifi_profiles,
    };
    ESP_RETURN_ON_ERROR(esp_wifi_service_create(&wifi_cfg, &s_wifi_service), TAG, "Create Wi-Fi service");
    return esp_service_start(ESP_SERVICE_BASE(s_wifi_service));
}

esp_err_t rtsp_example_wifi_connect(const char *ssid, const char *password)
{
    if (s_wifi_service == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    char ssid_buf[ESP_WIFI_SERVICE_PROFILE_SSID_MAX_LEN + 1];
    char pass_buf[ESP_WIFI_SERVICE_PROFILE_PASS_MAX_LEN + 1];
    snprintf(ssid_buf, sizeof(ssid_buf), "%s", ssid != NULL ? ssid : "");
    snprintf(pass_buf, sizeof(pass_buf), "%s", password != NULL ? password : "");
    if (ssid_buf[0] == '\0') {
        ESP_LOGW(TAG, "Wi-Fi SSID is empty; set it in menuconfig or run 'wifi <ssid> <password>'");
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = ESP_FAIL;
    for (int attempt = 1; attempt <= RTSP_WIFI_ATTEMPTS; attempt++) {
        ESP_LOGI(TAG, "Connecting to Wi-Fi SSID:%s (attempt %d/%d)", ssid_buf, attempt, RTSP_WIFI_ATTEMPTS);
        ret = esp_wifi_service_request_connect(s_wifi_service, ssid_buf, pass_buf, 10, RTSP_WIFI_ATTEMPT_WAIT_SEC);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Wi-Fi connected");
            return ESP_OK;
        }
        ESP_LOGW(TAG, "Wi-Fi attempt %d/%d failed: %s", attempt, RTSP_WIFI_ATTEMPTS, esp_err_to_name(ret));
    }

    ESP_LOGW(TAG, "Wi-Fi connect failed (%s); RTSP sessions will not reach the network. "
                  "Reconnect at any time with 'wifi <ssid> <password>'", esp_err_to_name(ret));
    return ret;
}

void rtsp_example_fill_ip(char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0) {
        return;
    }
    snprintf(buf, buf_len, "DEVICE_IP");

    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == NULL) {
        return;
    }
    esp_netif_ip_info_t ip = {0};
    if (esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0) {
        snprintf(buf, buf_len, IPSTR, IP2STR(&ip.ip));
    }
}

void app_main(void)
{
    esp_log_level_set("ESP_GMF_TASK", ESP_LOG_WARN);
    esp_log_level_set("ESP_GMF_PORT", ESP_LOG_WARN);

    ESP_LOGI(TAG, "=== RTSP Example ===");

    ESP_LOGI(TAG, "[ 1 ] Initialize NVS and the media adapter");
    ESP_ERROR_CHECK(init_nvs());
    media_lib_add_default_adapter();

    ESP_LOGI(TAG, "[ 2 ] Initialize board devices (camera / LCD / audio)");
    init_board();

    ESP_LOGI(TAG, "[ 3 ] Register audio and video codecs");
    ESP_ERROR_CHECK(register_codecs());

    ESP_LOGI(TAG, "[ 4 ] Connect to WiFi");
    ESP_ERROR_CHECK(init_wifi());
    (void)rtsp_example_wifi_connect(RTSP_WIFI_SSID, RTSP_WIFI_PASSWORD);

    ESP_LOGI(TAG, "[ 5 ] Start CLI");
    ESP_ERROR_CHECK(rtsp_cli_start());

    ESP_LOGI(TAG, "CLI ready");
    ESP_LOGI(TAG, "Type 'help' to list all commands");
}