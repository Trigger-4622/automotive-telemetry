#pragma once
/* ESP-IDF's NVS, as much as the master uses: one-byte entries (sim_platform.cpp). */
#include <stdint.h>
#include "esp_err.h"

typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
#define ESP_ERR_NVS_NOT_FOUND 0x1102

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_get_i8(nvs_handle_t h, const char *key, int8_t *out);
esp_err_t nvs_set_i8(nvs_handle_t h, const char *key, int8_t value);
esp_err_t nvs_commit(nvs_handle_t h);
void      nvs_close(nvs_handle_t h);
