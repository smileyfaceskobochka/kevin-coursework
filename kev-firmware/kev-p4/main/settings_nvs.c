/* Board settings backend: one NVS blob (see settings.c).
 *
 * NVS lives in the `nvs` partition of partitions.csv, so the user's camera
 * and motion tweaks survive power cycles and reflashes (a full flash erase
 * still clears them, as expected).
 */
#include <stddef.h>

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "settings.h"

static const char *TAG = "settings";

#define SETTINGS_NVS_NAMESPACE "kev"
#define SETTINGS_NVS_KEY       "settings"

int settings_platform_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs a clean start (%s), erasing",
                 esp_err_to_name(err));
        esp_err_t e2 = nvs_flash_erase();
        if (e2 != ESP_OK) {
            ESP_LOGE(TAG, "NVS erase failed (0x%x)", e2);
            return -1;
        }
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed (0x%x)", err);
        return -1;
    }
    return 0;
}

int settings_platform_load(void *buf, int max)
{
    nvs_handle_t h;
    if (buf == NULL || max <= 0 ||
        nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }

    size_t len = (size_t)max;
    esp_err_t err = nvs_get_blob(h, SETTINGS_NVS_KEY, buf, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        return 0;
    }
    return (int)len;
}

int settings_platform_save(const void *buf, int len)
{
    if (buf == NULL || len <= 0) {
        return -1;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS open failed (0x%x)", err);
        return -1;
    }

    err = nvs_set_blob(h, SETTINGS_NVS_KEY, buf, (size_t)len);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS write failed (0x%x)", err);
        return -1;
    }
    return len;
}
