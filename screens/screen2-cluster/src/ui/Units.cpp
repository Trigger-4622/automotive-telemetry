/**
 * @file Units.cpp
 * @ingroup ui
 * @brief Automatic unit conversion implementation.
 */
#include "Units.h"

#include <string.h>

#include "MasterPacket.h"

UnitManager Units;

void UnitManager::configure(const char *speed, const char *temp,
                            const char *pressure) {
    _speed = (speed && !strcasecmp(speed, "mph")) ? SpeedUnit::Mph : SpeedUnit::Kmh;
    _temp  = (temp  && !strcasecmp(temp, "f"))    ? TempUnit::Fahrenheit : TempUnit::Celsius;
    if (pressure && !strcasecmp(pressure, "psi"))      _press = PressUnit::Psi;
    else if (pressure && !strcasecmp(pressure, "kpa")) _press = PressUnit::Kpa;
    else                                               _press = PressUnit::Bar;
}

static bool isSpeedMetric(uint16_t id) {
    return id == METRIC_ID_SPEED || id == METRIC_ID_CRUISE_SET;
}

static bool isDistMetric(uint16_t id) {
    return id == METRIC_ID_DIST_MIL || id == METRIC_ID_DIST_CLEARED ||
           id == METRIC_ID_SERVICE_KM;
}

static bool isTempMetric(uint16_t id) {
    return id == METRIC_ID_COOLANT_TEMP || id == METRIC_ID_OIL_TEMP ||
           id == METRIC_ID_IAT || id == METRIC_ID_ATF_TEMP ||
           id == METRIC_ID_AMBIENT_TEMP || id == METRIC_ID_CAT_TEMP_B1S1 ||
           id == METRIC_ID_BATT_TEMP;
}

static bool isBarMetric(uint16_t id) {
    return id == METRIC_ID_BOOST || id == METRIC_ID_SSM_TGT_BOOST ||
           id == METRIC_ID_OIL_PRESSURE;
}

static bool isKpaMetric(uint16_t id) {
    return id == METRIC_ID_MAP || id == METRIC_ID_BARO ||
           id == METRIC_ID_FUEL_PRESSURE;
}

UnitXform UnitManager::resolve(uint16_t metricId, const String &cfgUnits,
                               uint8_t cfgDecimals, bool lockUnits) const {
    UnitXform xf;
    xf.units    = cfgUnits;
    xf.decimals = cfgDecimals;
    if (lockUnits) return xf;

    const char *u = cfgUnits.c_str();
    const bool uEmpty = (u[0] == '\0');

    // 1. Speed (canonical: km/h)
    if (!strcasecmp(u, "km/h") || !strcasecmp(u, "kmh") ||
        (uEmpty && isSpeedMetric(metricId))) {
        if (_speed == SpeedUnit::Mph) {
            xf.scale     = 0.6213712f;
            xf.units     = "mph";
            xf.converted = true;
        }
        return xf;
    }

    // 2. Distance (canonical: km)
    if (!strcasecmp(u, "km") || (uEmpty && isDistMetric(metricId))) {
        if (_speed == SpeedUnit::Mph) {
            xf.scale     = 0.6213712f;
            xf.units     = "mi";
            xf.converted = true;
        }
        return xf;
    }

    // 3. Temperature (canonical: °C)
    if (!strcmp(u, "\xC2\xB0" "C") || !strcasecmp(u, "C") || !strcasecmp(u, "degC") ||
        (uEmpty && isTempMetric(metricId))) {
        if (_temp == TempUnit::Fahrenheit) {
            xf.scale     = 1.8f;
            xf.offset    = 32.0f;
            xf.units     = "\xC2\xB0" "F";
            xf.converted = true;
        }
        return xf;
    }

    // 4. Pressure in bar (canonical on Boost / Oil pressure)
    if (!strcasecmp(u, "bar") || (uEmpty && isBarMetric(metricId))) {
        if (_press == PressUnit::Psi) {
            xf.scale     = 14.50377f;
            xf.units     = "psi";
            xf.decimals  = cfgDecimals > 0 ? (uint8_t)(cfgDecimals - 1) : 1;
            xf.converted = true;
        } else if (_press == PressUnit::Kpa) {
            xf.scale     = 100.0f;
            xf.units     = "kPa";
            xf.decimals  = 0;
            xf.converted = true;
        }
        return xf;
    }

    // 5. Pressure in kPa (canonical on MAP / Baro / Fuel pressure)
    if (!strcasecmp(u, "kpa") || (uEmpty && isKpaMetric(metricId))) {
        if (_press == PressUnit::Psi) {
            xf.scale     = 0.1450377f;
            xf.units     = "psi";
            xf.decimals  = 1;
            xf.converted = true;
        } else if (_press == PressUnit::Bar) {
            // Note: _press defaults to Bar, so explicit "kPa" stays "kPa" unless
            // the user left units blank or explicitly asked for psi.
        }
        return xf;
    }

    return xf;
}
