/**
 * @file PsramSupport.cpp
 * @ingroup hal
 * @brief Octal PSRAM pool + zero-copy LittleFS image cache for LVGL 8.
 */
#include "PsramSupport.h"

#if defined(ARDUINO) && defined(BOARD_HAS_PSRAM)

#include <Arduino.h>
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <lvgl.h>
#include <vector>

extern "C" void *psramLvglPoolAlloc(size_t bytes) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        log_i("LVGL TLSF pool allocated in Octal PSRAM (%u KB)",
              (unsigned)(bytes / 1024));
        return p;
    }
    log_w("PSRAM unavailable for LVGL pool (%u B) — falling back to internal RAM",
          (unsigned)bytes);
    return malloc(bytes);
}

void *psramAlloc(size_t bytes) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(bytes);
}

void psramFree(void *ptr) {
    if (ptr) heap_caps_free(ptr);
}

size_t psramTotalBytes() {
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
}

size_t psramFreeBytes() {
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

/* ───────────── PSRAM full-frame cache for LittleFS "L:/*.bin" ──────────── */

namespace {

/** Cap PSRAM image cache at 3.5 MB (fits ~13 full-screen 480x272 backgrounds). */
static constexpr size_t MAX_ASSET_CACHE_BYTES = 3584U * 1024U;

struct CachedBin {
    String         src;     /**< Full LVGL src string, e.g. "L:/assets/bg.bin" */
    lv_img_header_t hdr{};
    uint8_t       *pixels = nullptr;
    size_t         bytes  = 0;
};

static std::vector<CachedBin> s_cache;
static size_t                 s_cacheBytes = 0;

static bool supportedCf(uint8_t cf) {
    return cf == LV_IMG_CF_TRUE_COLOR ||
           cf == LV_IMG_CF_TRUE_COLOR_ALPHA ||
           cf == LV_IMG_CF_TRUE_COLOR_CHROMA_KEYED ||
           cf == LV_IMG_CF_RGB565A8 ||
           cf == LV_IMG_CF_ALPHA_8BIT;
}

static const CachedBin *loadOrGet(const char *lvSrc) {
    if (!lvSrc || lvSrc[0] != 'L' || lvSrc[1] != ':') return nullptr;
    for (const auto &c : s_cache) {
        if (c.src == lvSrc) return &c;
    }
    String fsPath = String("/") + (lvSrc + 2);
    fsPath.replace("//", "/");
    if (!fsPath.endsWith(".bin")) return nullptr;

    File f = LittleFS.open(fsPath, "r");
    if (!f) return nullptr;
    const size_t total = f.size();
    if (total <= sizeof(lv_img_header_t) || total > 1024U * 1024U) {
        f.close();
        return nullptr;
    }

    lv_img_header_t hdr{};
    if (f.read(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr)) != sizeof(hdr) ||
        !supportedCf(hdr.cf)) {
        f.close();
        return nullptr;
    }

    const size_t pixBytes = total - sizeof(lv_img_header_t);
    while (!s_cache.empty() && s_cacheBytes + pixBytes > MAX_ASSET_CACHE_BYTES) {
        s_cacheBytes -= s_cache.front().bytes;
        heap_caps_free(s_cache.front().pixels);
        s_cache.erase(s_cache.begin());
    }

    uint8_t *buf = static_cast<uint8_t *>(
        heap_caps_malloc(pixBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) {
        f.close();
        return nullptr;
    }
    const size_t got = f.read(buf, pixBytes);
    f.close();
    if (got != pixBytes) {
        heap_caps_free(buf);
        return nullptr;
    }

    CachedBin entry;
    entry.src    = lvSrc;
    entry.hdr    = hdr;
    entry.pixels = buf;
    entry.bytes  = pixBytes;
    s_cache.push_back(entry);
    s_cacheBytes += pixBytes;
    log_i("PSRAM cached '%s' (%ux%u, %u KB)", lvSrc, (unsigned)hdr.w,
          (unsigned)hdr.h, (unsigned)(pixBytes / 1024));
    return &s_cache.back();
}

static lv_res_t decoderInfo(lv_img_decoder_t *, const void *src,
                            lv_img_header_t *header) {
    if (lv_img_src_get_type(src) != LV_IMG_SRC_FILE) return LV_RES_INV;
    const CachedBin *c = loadOrGet(static_cast<const char *>(src));
    if (!c) return LV_RES_INV;
    *header = c->hdr;
    return LV_RES_OK;
}

static lv_res_t decoderOpen(lv_img_decoder_t *, lv_img_decoder_dsc_t *dsc) {
    if (dsc->src_type != LV_IMG_SRC_FILE) return LV_RES_INV;
    const CachedBin *c = loadOrGet(static_cast<const char *>(dsc->src));
    if (!c) return LV_RES_INV;
    dsc->img_data = c->pixels;
    return LV_RES_OK;
}

static void decoderClose(lv_img_decoder_t *, lv_img_decoder_dsc_t *dsc) {
    // Buffer stays pinned in s_cache for instant subsequent repaints.
    dsc->img_data = nullptr;
}

}  // namespace

size_t psramAssetCacheBytes() {
    return s_cacheBytes;
}

void psramInvalidateAssets() {
    lv_img_cache_invalidate_src(nullptr);
    for (auto &c : s_cache) heap_caps_free(c.pixels);
    s_cache.clear();
    s_cacheBytes = 0;
}

void psramRegisterImgDecoder() {
    lv_img_decoder_t *dec = lv_img_decoder_create();
    lv_img_decoder_set_info_cb(dec, decoderInfo);
    lv_img_decoder_set_open_cb(dec, decoderOpen);
    lv_img_decoder_set_close_cb(dec, decoderClose);
}

#else

#include <stdlib.h>

extern "C" void *psramLvglPoolAlloc(size_t bytes) {
    return malloc(bytes);
}

#endif
