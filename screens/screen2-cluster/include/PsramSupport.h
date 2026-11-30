/**
 * @file PsramSupport.h
 * @brief Octal PSRAM integration for LVGL 8 on the Guition JC4827W543 (N4R8):
 *        1. 2 MB LVGL TLSF object/style/snapshot pool in PSRAM (frees 80 KB
 *           of scarce internal SRAM for DMA bounce buffers + Wi-Fi/ESP-NOW).
 *        2. Zero-copy PSRAM image cache for LittleFS "L:/assets/<name>.bin"
 *           files so custom 480x272 backgrounds (~261 KB each) read flash once
 *           and render at full frame rate with zero flash I/O per frame.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Allocate the LVGL TLSF pool in PSRAM (called once from lv_mem_init). */
void *psramLvglPoolAlloc(size_t bytes);

#ifdef __cplusplus
}

#if defined(ARDUINO) && defined(BOARD_HAS_PSRAM)
void  *psramAlloc(size_t bytes);
void   psramFree(void *ptr);
size_t psramTotalBytes();
size_t psramFreeBytes();
size_t psramAssetCacheBytes();
void   psramInvalidateAssets();
void   psramRegisterImgDecoder();
#else
#include <stdlib.h>
inline void  *psramAlloc(size_t bytes)  { return malloc(bytes); }
inline void   psramFree(void *ptr)      { free(ptr); }
inline size_t psramTotalBytes()         { return 8U * 1024U * 1024U; }
inline size_t psramFreeBytes()          { return 6U * 1024U * 1024U; }
inline size_t psramAssetCacheBytes()    { return 0; }
inline void   psramInvalidateAssets()   {}
inline void   psramRegisterImgDecoder() {}
#endif

#endif /* __cplusplus */
