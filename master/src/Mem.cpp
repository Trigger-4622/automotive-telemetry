/**
 * @file Mem.cpp
 * @brief PSRAM when the module has it - see Mem.h.
 */
#include "Mem.h"

#include <esp_heap_caps.h>
#include <stdlib.h>

static constexpr uint32_t PS_CAPS  = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
static constexpr uint32_t INT_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

bool memPsram() {
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
}

void *memPsCalloc(size_t n, size_t size) {
    if (!memPsram() || !n || !size) return nullptr;
    return heap_caps_calloc(n, size, PS_CAPS);
}

void *memPsMalloc(size_t size) {
    if (!memPsram() || !size) return nullptr;
    return heap_caps_malloc(size, PS_CAPS);
}

void *memIntMalloc(size_t size) {
    return size ? heap_caps_malloc(size, INT_CAPS) : nullptr;
}

void memFree(void *p) {
    heap_caps_free(p);
}

namespace {

/** PSRAM first, then the internal heap. A block keeps the heap it was given
 *  in when it grows (heap_caps_realloc copies only when it must move). */
class PsFirstAllocator : public ArduinoJson::Allocator {
public:
    void *allocate(size_t size) override {
        void *p = memPsram() ? heap_caps_malloc(size, PS_CAPS) : nullptr;
        return p ? p : heap_caps_malloc(size, INT_CAPS);
    }
    void deallocate(void *p) override { heap_caps_free(p); }
    void *reallocate(void *p, size_t size) override {
        if (!p) return allocate(size);
        void *q = memPsram() ? heap_caps_realloc(p, size, PS_CAPS) : nullptr;
        // PSRAM full (or none): the internal heap. A failed realloc leaves p
        // as it was, so either way nothing is lost.
        return q ? q : heap_caps_realloc(p, size, INT_CAPS);
    }
};

PsFirstAllocator s_json;

}  // namespace

ArduinoJson::Allocator *memJson() {
    return &s_json;
}

void memStats(MemStats &out) {
    out = MemStats();
    out.intFree  = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    out.intMin   = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    out.intBlock = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (!memPsram()) return;
    out.psTotal = (uint32_t)heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    out.psFree  = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    out.psMin   = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    out.psBlock = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
}
