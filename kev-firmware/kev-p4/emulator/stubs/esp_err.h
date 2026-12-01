/* Minimal esp_err_t for the host build (comp.c only uses it for the
 * PPA-branch error checks, but the allocation check is shared). */
#pragma once

typedef int esp_err_t;

#define ESP_OK          0
#define ESP_FAIL        (-1)
#define ESP_ERR_NO_MEM  0x101
#define ESP_ERR_INVALID_ARG 0x102
