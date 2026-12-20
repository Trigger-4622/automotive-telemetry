#pragma once
/**
 * @file rules.h
 * @brief The relay controller's outputs - an example to edit for your car
 *        (RelayRules.h explains each field). Pins are an ESP32 DevKit's free
 *        outputs; a relay board's input usually wants activeLow.
 *
 * Metric ids are MasterPacket.h's. What the master does not send (a car
 * without the value, a signal not learned yet) keeps the output in its safe
 * state - check the portal's Signals tab for what your car gives.
 */
#include "MasterPacket.h"
#include "RelayRules.h"

/** How often the outputs are worked out [ms]. */
#define RELAY_PERIOD_MS 50
/** The radio's channel and the master to listen to ("" = any). */
#define CAR_CHANNEL     1
#define MASTER_MAC      ""

static const RelayRule RULES[] = {
    // An intercooler sprayer: hot intake air at full throttle, 2 s at least.
    { "intercooler spray", 25, true, RELAY_SWITCH,
      { { METRIC_ID_IAT, true, 55, 50 }, { METRIC_ID_THROTTLE, true, 80, 70 } }, 2,
      2000, 0, 0, 0, 0, 0, 0, false },
    // An extra radiator fan: from 30 % at 95 C to full at 105 C, off below 92 C.
    { "aux fan", 26, false, RELAY_PWM,
      { { METRIC_ID_COOLANT_TEMP, true, 95, 92 } }, 1,
      0, 0, METRIC_ID_COOLANT_TEMP, 95, 105, 30, 100, false },
    // An exhaust valve: open above 4,000 rpm, closed again below 3,500.
    { "exhaust valve", 27, true, RELAY_SWITCH,
      { { METRIC_ID_RPM, true, 4000, 3500 } }, 1,
      1000, 0, 0, 0, 0, 0, 0, false },
    // A reversing camera's power while in reverse.
    { "reverse camera", 32, true, RELAY_SWITCH,
      { { METRIC_ID_REVERSE, true, 0.5f, 0.5f } }, 1,
      0, 0, 0, 0, 0, 0, 0, false },
    // A dash camera's event button: one 500 ms press on a hard stop (-0.6 g).
    { "dashcam event", 33, true, RELAY_PULSE,
      { { METRIC_ID_LON_ACCEL, false, -0.6f, -0.3f } }, 1,
      0, 500, 0, 0, 0, 0, 0, false },
};
