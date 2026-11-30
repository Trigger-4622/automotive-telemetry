/**
 * @file Units.h
 * @ingroup ui
 * @brief Automatic display-side unit conversion based on user preferences:
 *        - Speed / distance: km/h & km  <->  mph & mi
 *        - Temperature:      °C         <->  °F
 *        - Pressure:         bar        <->  psi  <->  kPa
 */
#pragma once

#include <Arduino.h>
#include <stdint.h>

enum class SpeedUnit : uint8_t { Kmh = 0, Mph = 1 };
enum class TempUnit  : uint8_t { Celsius = 0, Fahrenheit = 1 };
enum class PressUnit : uint8_t { Bar = 0, Psi = 1, Kpa = 2 };

struct UnitXform {
    float   scale     = 1.0f;
    float   offset    = 0.0f;
    String  units;
    uint8_t decimals  = 0;
    bool    converted = false;

    float apply(float v) const { return v * scale + offset; }
};

class UnitManager {
public:
    void configure(const char *speed, const char *temp, const char *pressure);

    SpeedUnit speedUnit() const { return _speed; }
    TempUnit  tempUnit()  const { return _temp;  }
    PressUnit pressUnit() const { return _press; }

    /** Resolve affine transform and display unit label for a metric binding. */
    UnitXform resolve(uint16_t metricId, const String &cfgUnits,
                      uint8_t cfgDecimals, bool lockUnits = false) const;

private:
    SpeedUnit _speed = SpeedUnit::Kmh;
    TempUnit  _temp  = TempUnit::Celsius;
    PressUnit _press = PressUnit::Bar;
};

extern UnitManager Units;
