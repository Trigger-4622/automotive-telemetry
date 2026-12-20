#pragma once
/**
 * @file Vehicle.h
 * @brief Which car this firmware is for: the car-type tree (vehicles/ at the
 *        top of the repository) and the make read from the VIN.
 *
 * The master is one generic core - any car with CAN OBD-II - and forks of it,
 * each its parent with its own adaptations:
 *
 *     generic                     any car with CAN OBD-II (ISO 15765-4)
 *     └── subaru                  + SSM2, 500 kbit/s, 11-bit OBD-II
 *         └── subaru/legacy-bm-2010   + the BM Legacy's body computers
 *                                       (the owner's 2010 Legacy B4)
 *
 * One fork is compiled into each firmware: VEHICLE_PROFILE, set by the
 * platformio.ini environment (master-bridge, the default, is the owner's car;
 * `generic` and `subaru` the others). A build that names none is the owner's
 * car, so nothing that builds the master without a flag - the simulator
 * included - can change what his car does. The simulator picks a fork per
 * scenario with vehicleSelect().
 *
 * A fork only adds or narrows; what it does not say it takes from its parent.
 * A new fork: a row in Vehicle.cpp's table, an environment in platformio.ini
 * and a directory under vehicles/ (check_sync.py holds the three together).
 */
#include <stdint.h>

enum VehicleId : uint8_t {
    VEH_GENERIC          = 0,   /**< vehicles/generic                       */
    VEH_SUBARU           = 1,   /**< vehicles/subaru                        */
    VEH_SUBARU_LEGACY_BM = 2,   /**< vehicles/subaru/legacy-bm-2010         */
    VEH_COUNT
};

struct VehicleProfile {
    VehicleId   id;
    VehicleId   parent;        /**< Itself for the root.                    */
    const char *key;           /**< Its directory under vehicles/.          */
    const char *name;          /**< For the portal and the boot log.        */
    /** @name A new master's settings (loadDefaults / loadBusDefaults); a
     *  settings file that has the key keeps its own.
     *  @{ */
    uint16_t bitrateKbps;      /**< bitrate_kbps: 0 = find it by listening. */
    uint8_t  obdIdBits;        /**< obd_id_bits: 0 = 11, then 29 if silent. */
    /** @} */
    /** A Subaru by what it is: SSM2 in Auto without waiting for a VIN that
     *  says so, and never given up on (the master as it always was). */
    bool     subaru;
    /** The 5th-generation (BM) Legacy's body and chassis computers are read
     *  for trouble codes at their known addresses (DiagCodes' table). */
    bool     bmBodyComputers;
    /** The learner's rules from other cars' traffic (Learner.cpp: refineField,
     *  preferCarSpeed) - a field taken at its full width, the car's own speed
     *  over one wheel's, speed and engine speed zero when their field is. Off
     *  for the owner's car, which learns as it always has. */
    bool     learnRefined;
};

/** This build's fork. */
const VehicleProfile &vehicle();
/** This build's fork is @p id or a fork of it. */
bool vehicleIs(VehicleId id);
/** A profile by id (nullptr if none), for walking the tree. */
const VehicleProfile *vehicleProfile(VehicleId id);
/** "subaru/legacy-bm-2010 < subaru < generic": this fork and its ancestors. */
void vehicleChain(char *out, unsigned cap);
/** Test only (the simulator, before boot): run as another fork. The firmware
 *  never calls it - a build is the fork it was built as. */
void vehicleSelect(VehicleId id);

/** @name The car on the bus, from the VIN the code reader reads (09 02)
 *  @{ */
/** The make its manufacturer code (WMI, the VIN's first characters) names;
 *  without a VIN, the fork's make ("Subaru") or "" (generic). */
const char *vehicleMake();
/** A Subaru: by the fork, by its VIN, or by an SSM2 ROM ID once read off it. */
bool vehicleIsSubaru();
/** @} */
