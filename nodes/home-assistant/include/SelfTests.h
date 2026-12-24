/**
 * @file SelfTests.h
 * @brief The car's self-tests: METRIC_ID_SELF_TESTS in words.
 *
 * Identical in both displays and in the Home Assistant node
 * (scripts/check_sync.py), as DtcText.h is.
 *
 * The engine computer tests its own emission control. Three tests it runs all
 * the time, up to eight more once a drive when the conditions are right, and
 * clearing the codes starts all of them over. An inspection that reads them
 * out turns a car away while too many are open; and a repair has proved
 * itself only once the test that failed has run again.
 *
 * The master passes on the bits as the car sends them (PID 01's bytes B, C and
 * D as one number); which test each one is, SAE J1979 says.
 */
#pragma once

#include <stdint.h>

/** @brief One test: its two bits, and its name. */
struct SelfTest {
    uint32_t    there;   /**< Set: the car has this test.                    */
    uint32_t    open;    /**< Set: not finished since the codes were cleared. */
    const char *name;    /**< "Oxygen sensor".                               */
    const char *brief;   /**< The same for a small screen: "O2 sensor".      */
};

static constexpr int      SELF_TESTS       = 11;
/** Set on a diesel, whose once-a-drive tests are others. */
static constexpr uint32_t SELF_TEST_DIESEL = 1UL << 19;

/** @param i 0 to SELF_TESTS - 1. @param value METRIC_ID_SELF_TESTS (for the diesel's names). */
inline const SelfTest &selfTest(int i, uint32_t value = 0) {
    static const SelfTest PETROL[SELF_TESTS] = {
        {1UL << 16, 1UL << 20, "Misfire watch",   "Misfire"},
        {1UL << 17, 1UL << 21, "Fuel system",     "Fuel"},
        {1UL << 18, 1UL << 22, "Sensors",         "Sensors"},
        {1UL << 13, 1UL << 5,  "Oxygen sensor",   "O2 sensor"},
        {1UL << 14, 1UL << 6,  "Oxygen heater",   "O2 heater"},
        {1UL << 15, 1UL << 7,  "Exhaust recirc.", "Recirc."},
        {1UL << 11, 1UL << 3,  "Secondary air",   "Air pump"},
        {1UL << 10, 1UL << 2,  "Fuel vapour",     "Vapour"},
        {1UL << 12, 1UL << 4,  "A/C refrigerant", "A/C gas"},
        {1UL << 9,  1UL << 1,  "Heated catalyst", "Heated cat"},
        {1UL << 8,  1UL << 0,  "Catalyst",        "Catalyst"},
    };
    static const SelfTest DIESEL[SELF_TESTS] = {
        {1UL << 16, 1UL << 20, "Misfire watch",   "Misfire"},
        {1UL << 17, 1UL << 21, "Fuel system",     "Fuel"},
        {1UL << 18, 1UL << 22, "Sensors",         "Sensors"},
        {1UL << 13, 1UL << 5,  "Exhaust sensor",  "Exhaust"},
        {1UL << 14, 1UL << 6,  "Soot filter",     "Soot filter"},
        {1UL << 15, 1UL << 7,  "Exhaust recirc.", "Recirc."},
        {1UL << 11, 1UL << 3,  "Boost pressure",  "Boost"},
        {1UL << 10, 1UL << 2,  "Reserved 1",      "Reserved"},
        {1UL << 12, 1UL << 4,  "Reserved 2",      "Reserved"},
        {1UL << 9,  1UL << 1,  "NOx treatment",   "NOx"},
        {1UL << 8,  1UL << 0,  "Catalyst",        "Catalyst"},
    };
    return value & SELF_TEST_DIESEL ? DIESEL[i] : PETROL[i];
}

/** @brief The tests the car has. */
inline int selfTestsThere(uint32_t value) {
    int n = 0;
    for (int i = 0; i < SELF_TESTS; i++) n += (value & selfTest(i).there) != 0;
    return n;
}

/** @brief Whether the car has test @p i and has not finished it. */
inline bool selfTestOpen(int i, uint32_t value) {
    const SelfTest &t = selfTest(i);
    return (value & t.there) && (value & t.open);
}

/** @brief The ones it has and has not finished. */
inline int selfTestsOpen(uint32_t value) {
    int n = 0;
    for (int i = 0; i < SELF_TESTS; i++) n += selfTestOpen(i, value);
    return n;
}
