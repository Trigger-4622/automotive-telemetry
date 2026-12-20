/**
 * @file Vehicle.cpp
 * @brief The car-type tree and the make from the VIN - see Vehicle.h.
 */
#include "Vehicle.h"

#include <stdio.h>
#include <string.h>

#include "MasterConfig.h"

/*
 * The forks. Each row says everything about its car type: a child repeats
 * what it keeps of its parent (the table is small, and a row read on its own
 * must say what that firmware does). check_sync.py: every key here is a
 * directory under vehicles/, and every environment in master/platformio.ini
 * names one of these.
 */
static const VehicleProfile PROFILES[VEH_COUNT] = {
    /* id                    parent        key                       name */
    { VEH_GENERIC,          VEH_GENERIC, "generic",               "Any car with CAN OBD-II",
      /* bitrate */ 0, /* obd_id_bits */ 0, /* subaru */ false, /* BM computers */ false,
      /* learner's refinements */ true },
    { VEH_SUBARU,           VEH_GENERIC, "subaru",                "Subaru",
      500, 11, true, false, true },
    { VEH_SUBARU_LEGACY_BM, VEH_SUBARU,  "subaru/legacy-bm-2010", "2010 Subaru Legacy B4 (BM)",
      500, 11, true, true, false },
};

#ifndef VEHICLE_PROFILE
/* No fork named: the owner's car. Every build that does not say otherwise -
 * an old platformio.ini, the simulator - behaves as his master always has. */
#define VEHICLE_PROFILE VEH_SUBARU_LEGACY_BM
#endif
static VehicleId s_vehicle = VEHICLE_PROFILE;

const VehicleProfile &vehicle() { return PROFILES[s_vehicle < VEH_COUNT ? s_vehicle : VEH_SUBARU_LEGACY_BM]; }

const VehicleProfile *vehicleProfile(VehicleId id) { return id < VEH_COUNT ? &PROFILES[id] : nullptr; }

bool vehicleIs(VehicleId id) {
    for (const VehicleProfile *p = &vehicle();; p = &PROFILES[p->parent]) {
        if (p->id == id) return true;
        if (p->parent == p->id) return false;
    }
}

void vehicleChain(char *out, unsigned cap) {
    if (!cap) return;
    out[0] = '\0';
    unsigned at = 0;
    for (const VehicleProfile *p = &vehicle();; p = &PROFILES[p->parent]) {
        const int n = snprintf(out + at, cap - at, "%s%s", at ? " < " : "", p->key);
        if (n < 0 || (unsigned)n >= cap - at) break;   // cut, still terminated
        at += (unsigned)n;
        if (p->parent == p->id) break;
    }
}

void vehicleSelect(VehicleId id) { if (id < VEH_COUNT) s_vehicle = id; }

/*
 * The make, from the VIN the code reader reads (service 09 02) and keeps in
 * the settings: its first characters, the manufacturer's code (WMI). Two
 * letters where the maker uses every third for its plants ("JF" Subaru, "JT"
 * Toyota, "1G" GM), else three.
 */
static const struct { const char *wmi; const char *make; } WMI_MAKES[] = {
    {"JF", "Subaru"}, {"4S3", "Subaru"}, {"4S4", "Subaru"}, {"4S6", "Subaru"},
    {"JT", "Toyota"}, {"2T", "Toyota"}, {"4T", "Toyota"}, {"5T", "Toyota"}, {"SB1", "Toyota"},
    {"NMT", "Toyota"}, {"MR0", "Toyota"}, {"JN", "Nissan"}, {"1N", "Nissan"}, {"3N", "Nissan"},
    {"SJN", "Nissan"}, {"VNV", "Nissan"}, {"JH", "Honda"}, {"1H", "Honda"}, {"2H", "Honda"},
    {"5J", "Honda"}, {"SHH", "Honda"}, {"SHS", "Honda"}, {"JM", "Mazda"}, {"JA", "Mitsubishi"},
    {"MMB", "Mitsubishi"}, {"JS", "Suzuki"}, {"TSM", "Suzuki"}, {"MA3", "Suzuki"},
    {"KMH", "Hyundai"}, {"KM8", "Hyundai"}, {"5NP", "Hyundai"}, {"NLH", "Hyundai"}, {"TMA", "Hyundai"},
    {"KN", "Kia"}, {"U5Y", "Kia"}, {"5XY", "Kia"}, {"WVW", "Volkswagen"}, {"WV1", "Volkswagen"},
    {"WV2", "Volkswagen"}, {"3VW", "Volkswagen"}, {"1VW", "Volkswagen"}, {"WAU", "Audi"},
    {"WA1", "Audi"}, {"TRU", "Audi"}, {"WBA", "BMW"}, {"WBS", "BMW"}, {"WBY", "BMW"}, {"5UX", "BMW"},
    {"WMW", "MINI"}, {"WDB", "Mercedes-Benz"}, {"WDD", "Mercedes-Benz"}, {"WDC", "Mercedes-Benz"},
    {"W1K", "Mercedes-Benz"}, {"W1N", "Mercedes-Benz"}, {"WP0", "Porsche"}, {"WP1", "Porsche"},
    {"TMB", "Skoda"}, {"VSS", "SEAT"}, {"VF1", "Renault"}, {"VF3", "Peugeot"}, {"VR3", "Peugeot"},
    {"VF7", "Citroen"}, {"UU1", "Dacia"}, {"ZFA", "Fiat"}, {"ZAR", "Alfa Romeo"}, {"YV1", "Volvo"},
    {"YV4", "Volvo"}, {"YS3", "Saab"}, {"SAL", "Land Rover"}, {"SAJ", "Jaguar"}, {"WF0", "Ford"},
    {"1F", "Ford"}, {"2F", "Ford"}, {"3F", "Ford"}, {"NM0", "Ford"}, {"W0L", "Opel"}, {"W0V", "Opel"},
    {"KL", "Chevrolet"}, {"1G", "General Motors"}, {"2G", "General Motors"}, {"3G", "General Motors"},
    {"1C", "Chrysler"}, {"2C", "Chrysler"}, {"3C", "Chrysler"}, {"1J", "Jeep"}, {"ZAC", "Jeep"},
    {"5YJ", "Tesla"}, {"LRW", "Tesla"},
};

const char *vehicleMake() {
    const char *v = Cfg.vin;
    if (strlen(v) < 3) return vehicle().subaru ? "Subaru" : "";
    for (const auto &w : WMI_MAKES)
        if (!strncmp(v, w.wmi, strlen(w.wmi))) return w.make;
    return "another make";
}

bool vehicleIsSubaru() {
    if (vehicle().subaru) return true;  // a Subaru fork: the car it was built for
    if (strlen(Cfg.vin) >= 3) return !strcmp(vehicleMake(), "Subaru");
    return Cfg.ecuId[0] != 0;           // an SSM2 ROM ID read off this car before
}
