#pragma once
/**
 * @file config.h
 * @brief The home station's settings. Put yours in config_local.h beside this
 *        file (git ignores it), as #defines of the same names - nothing here
 *        needs editing, and no password ends up in the repository.
 */
#if __has_include("config_local.h")
#include "config_local.h"
#endif

/* ── Your home network and MQTT broker (Home Assistant's Mosquitto add-on) ── */
#ifndef WIFI_SSID
#define WIFI_SSID      "your-wifi"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS      ""
#endif
#ifndef MQTT_HOST
#define MQTT_HOST      "homeassistant.local"
#endif
#ifndef MQTT_PORT
#define MQTT_PORT      1883
#endif
#ifndef MQTT_USER
#define MQTT_USER      ""
#endif
#ifndef MQTT_PASS
#define MQTT_PASS      ""
#endif

/* ── The car ──────────────────────────────────────────────────────────────── */
/** The master's ESP-NOW channel (its portal: Settings, the radio's channel). */
#ifndef CAR_CHANNEL
#define CAR_CHANNEL    1
#endif
/** Only this master's frames ("AA:BB:CC:DD:EE:FF", its portal shows it), or ""
 *  for any - a neighbour's car with one would be heard too. */
#ifndef MASTER_MAC
#define MASTER_MAC     ""
#endif
/** Topics are cartelem/<NODE_ID>/...; Home Assistant names the device so. */
#ifndef NODE_ID
#define NODE_ID        "car"
#endif
#ifndef DEVICE_NAME
#define DEVICE_NAME    "Car"
#endif

/* ── When to publish ──────────────────────────────────────────────────────── *
 * The radio sits on one channel at a time. With the home network on the
 * car's channel the station stays on it and publishes every SAME_CHANNEL_S;
 * otherwise it listens to the car and goes over to the home network only to
 * publish: once the car has been quiet QUIET_S (parked), every DRIVING_S
 * while the car is heard (it misses a few seconds of it each time), and
 * within ALERT_S of the check-engine light, a new code or low fuel. */
#ifndef SAME_CHANNEL_S
#define SAME_CHANNEL_S 30
#endif
#ifndef QUIET_S
#define QUIET_S        20
#endif
#ifndef DRIVING_S
#define DRIVING_S      300
#endif
#ifndef ALERT_S
#define ALERT_S        60
#endif
/** Fuel below this [%] is an alert. */
#ifndef FUEL_LOW_PCT
#define FUEL_LOW_PCT   12
#endif
