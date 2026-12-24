/**
 * @file Mem.h
 * @brief PSRAM for the master's big, slow-moving memory users, when the
 *        module has it; the internal heap as before when it does not.
 *
 * The build sets up octal PSRAM at boot (`memory_type = qio_opi`, as the
 * cluster) and carries on without it on a module that has none
 * (CONFIG_SPIRAM_IGNORE_NOTFOUND). Arduino's psramFound() says true in that
 * mode whether or not PSRAM was found, so it is not used here: PSRAM counts as
 * present only when the heap holds some. With it, ESP-IDF already puts any
 * allocation above 4 KB there (CONFIG_SPIRAM_USE_MALLOC) and Wi-Fi's buffers
 * too; what this adds is for the users that would otherwise stay inside:
 *
 *  - the learner's tables, sized to their own maximum in PSRAM instead of to
 *    the internal heap less its 95 KB reserve (Learner.cpp);
 *  - the big JSON documents - the settings save, load and upload, the
 *    portal's pages - whose many small blocks (strings, the slot pools) sit
 *    under the 4 KB line and would all be internal (memJson()).
 *
 * Nothing that an interrupt, the CAN driver or a task's stack uses goes to
 * PSRAM (the cache is off during flash writes): the TWAI ISR's capture ring is
 * static, the driver's queues and every stack stay internal.
 */
#pragma once
#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

/** @return true when PSRAM is part of the heap (found and set up at boot). */
bool memPsram();

/** @brief Zeroed memory for @p n items of @p size bytes in PSRAM, or nullptr
 *  (no PSRAM, or not enough of it) - never the internal heap: a caller sized
 *  for PSRAM must not take that much from inside. Free with memFree(). */
void *memPsCalloc(size_t n, size_t size);

/** @brief As memPsCalloc() for @p size bytes, not zeroed (a ring that is
 *  written before it is read: the black box). */
void *memPsMalloc(size_t size);

/** @brief Internal RAM only, never PSRAM, whatever its size (with PSRAM,
 *  ESP-IDF puts a plain malloc() above 4 KB there): for what must be fast
 *  and readable while the flash is written - the recorder's first ring. */
void *memIntMalloc(size_t size);

/** PSRAM the drive log keeps its rows in (DriveLog.cpp). */
static constexpr size_t MEM_PS_LOG = 128 * 1024;
/** PSRAM taken after the black box has sized itself and before the learner
 *  does: the drive log's rows, the phone-app bridge's tables (13 KB), odds
 *  and ends. The black box leaves it free, so that the learner still finds
 *  room for its tables at their maximum. */
static constexpr size_t MEM_PS_SMALL = MEM_PS_LOG + 64 * 1024;

/** @brief Free what memPsCalloc() or memJson() gave (any heap). */
void memFree(void *p);

/** @brief An ArduinoJson allocator: PSRAM first, the internal heap when there
 *  is none (or it is full) - without PSRAM a document is exactly what it was. */
ArduinoJson::Allocator *memJson();

/** @brief The heaps now: internal (free, lowest since boot, largest block) and
 *  PSRAM (size, free, lowest since boot, largest block; 0 without). */
struct MemStats {
    uint32_t intFree = 0, intMin = 0, intBlock = 0;
    uint32_t psTotal = 0, psFree = 0, psMin = 0, psBlock = 0;
};
void memStats(MemStats &out);
