/**
 * @file esp_core_dump.h
 * @brief ESP-IDF's core dump in flash, for the host tests: what a crash left
 *        in the coredump partition is sim::coreDump.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

typedef struct {
    uint32_t bt[16];
    uint32_t depth;
    bool corrupted;
} esp_core_dump_bt_info_t;

typedef struct {
    uint32_t exc_cause;
    uint32_t exc_vaddr;
} esp_core_dump_summary_extra_info_t;

typedef struct {
    uint32_t exc_tcb;
    char exc_task[16];
    uint32_t exc_pc;
    esp_core_dump_bt_info_t exc_bt_info;
    uint32_t core_dump_version;
    uint8_t app_elf_sha256[17];
    esp_core_dump_summary_extra_info_t ex_info;
} esp_core_dump_summary_t;

esp_err_t esp_core_dump_image_get(size_t *out_addr, size_t *out_size);
esp_err_t esp_core_dump_get_summary(esp_core_dump_summary_t *summary);
esp_err_t esp_core_dump_image_erase(void);
