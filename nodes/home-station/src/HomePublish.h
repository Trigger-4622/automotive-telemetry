#pragma once
/**
 * @file HomePublish.h
 * @brief What the home station tells Home Assistant, and when - plain C++,
 *        tested on a PC (nodes/test_host).
 *
 * Every sensor is announced once a boot by MQTT discovery
 * (homeassistant/<component>/<node>/<object>/config) and its state goes to
 * cartelem/<node>/<object>, retained, so Home Assistant shows a parked car's
 * last values after its own restart. The trouble codes are a count with the
 * codes as attributes (code, name, computer, kind).
 */
#include <stddef.h>
#include <stdint.h>

#include "TelemetryListener.h"

struct HomeSensor {
    uint16_t    metric;       ///< MasterPacket.h id (0 = the station's own).
    uint16_t    alt;          ///< Another id for the same thing (SSM2's odometer), 0 = none.
    const char *object;       ///< Topic and unique id part.
    const char *name;
    const char *unit;         ///< "" = none.
    const char *deviceClass;  ///< "" = none.
    const char *stateClass;   ///< "" = none.
    uint8_t     decimals;
    bool        binary;       ///< A binary_sensor: ON when the value is not 0.
};

extern const HomeSensor HOME_SENSORS[];
extern const size_t     HOME_SENSOR_COUNT;

/** One sensor's discovery topic and payload. */
void homeDiscovery(const HomeSensor &s, const char *node, const char *device,
                   char *topic, size_t tlen, char *payload, size_t plen);
/** Its state topic and value as text, from the last reading however old.
 *  @return false when the car never sent it. */
bool homeState(const HomeSensor &s, const TelemetryListener &car, const char *node,
               char *topic, size_t tlen, char *value, size_t vlen);
/** The trouble codes the master reported last, as JSON attributes:
 *  {"codes":[{"code":"P0420","name":"...","computer":"engine","kind":"stored"}]}. */
size_t homeCodes(const TelemetryListener &car, char *out, size_t len);

/** Why to publish now. */
enum HomeWhy : uint8_t { HOME_NOT_NOW, HOME_PARKED, HOME_PERIODIC, HOME_ALERT };

struct HomeTiming {
    uint32_t sameChannelMs, quietMs, drivingMs, alertMs;
    float    fuelLowPct;
};

/** The schedule's memory (one per station). */
struct HomePlan {
    bool     everPublished = false;
    uint32_t lastPublishMs = 0;
    bool     parkedDone    = false;   ///< This stop's values went out already.
    uint32_t alertSig      = 0;       ///< The alerts as last published.
    bool     sameChannel   = false;   ///< The home network is on the car's channel.
};

/** A small signature of the alerts: the check-engine light, the codes, low fuel. */
uint32_t homeAlertSig(const TelemetryListener &car, float fuelLowPct);
/** Whether to publish now; call homePublished() once it went out. */
HomeWhy homeDue(HomePlan &p, const TelemetryListener &car, uint32_t nowMs, const HomeTiming &t);
void homePublished(HomePlan &p, const TelemetryListener &car, uint32_t nowMs, const HomeTiming &t);
