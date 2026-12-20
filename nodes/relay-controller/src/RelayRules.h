#pragma once
/**
 * @file RelayRules.h
 * @brief Outputs driven by the car's values - plain C++, tested on a PC
 *        (nodes/test_host). The table itself is rules.h.
 *
 * A rule is up to three conditions, all of which must hold, each with its own
 * hysteresis (on above 100, off again below 95), and what the output does
 * then: switch on (and stay on at least minOnMs), give one pulse of pulseMs
 * when they come to hold (a camera's trigger), or a PWM duty from a value
 * (a fan from the coolant). A value the rule needs that has not been heard
 * for 1.5 s puts the output in its safe state (staleOn: off, unless said) and
 * the conditions start again from scratch: an output never acts on a value
 * that is not known.
 */
#include <stddef.h>
#include <stdint.h>

#include "TelemetryListener.h"

/** On when the value is above @p on (below, with !above) and off again only
 *  once it is back below @p off (above): @p off is the hysteresis' far end. */
struct RelayCond {
    uint16_t metric;
    bool     above;
    float    on, off;
};

enum RelayKind : uint8_t { RELAY_SWITCH, RELAY_PULSE, RELAY_PWM };

struct RelayRule {
    const char *name;
    int8_t      pin;           ///< Output GPIO.
    bool        activeLow;     ///< A relay board that switches on a low input.
    RelayKind   kind;
    RelayCond   cond[3];
    uint8_t     nCond;         ///< 0..3; none: a PWM output always follows its value.
    uint32_t    minOnMs;       ///< RELAY_SWITCH: once on, at least this long.
    uint32_t    pulseMs;       ///< RELAY_PULSE: how long the pulse is.
    uint16_t    pwmMetric;     ///< RELAY_PWM: the value the duty follows...
    float       pwmFrom, pwmTo;    ///< ...from here (dutyMin) to here (dutyMax),
    uint8_t     dutyMin, dutyMax;  ///< ...in per cent.
    bool        staleOn;       ///< Its state while a value it needs is not known.
};

/** One rule's memory. */
struct RelayState {
    bool     latched[3] = {false, false, false};
    bool     on = false;
    uint32_t onAt = 0;         ///< When it last switched on.
    bool     wasTrue = false;  ///< The conditions held last time (a pulse's edge).
    bool     pulsing = false;
    uint32_t pulseAt = 0;
    bool     stale = true;     ///< A value it needs is not known now.
};

/** The output now, 0-100 % (a switch or a pulse: 0 or 100). */
uint8_t relayEvaluate(const RelayRule &r, RelayState &s, const TelemetryListener &car, uint32_t nowMs);
