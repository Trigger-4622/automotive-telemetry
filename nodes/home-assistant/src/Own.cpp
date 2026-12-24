/** @file Own.cpp  See Own.h. */
#include "Own.h"

#define NUM(id, grp, pace, dec, hist, step, obj, name, unit, cls, icon) \
    { id, Kind::Number, Group::grp, Pace::pace, dec, ROW_KEPT, hist, step, obj, name, unit, cls, icon, nullptr }
#define TIME(id, grp, obj, name, icon) \
    { id, Kind::Time, Group::grp, Pace::Fast, 0, ROW_KEPT, 0, 0, obj, name, "", "timestamp", icon, nullptr }

const Row OWN[] = {
    /* The car: where it is, what it does, since when. */
    {OWN_PLACE,   Kind::Tracker, Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "location", "Location", "", "", "mdi:car", nullptr},
    {OWN_STATUS,  Kind::Text,    Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "status", "Status", "", "enum", "mdi:car-info", nullptr},
    {OWN_AWAKE,   Kind::Binary,  Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "on", "Switched on", "", "power", "", nullptr},
    {OWN_ENGINE,  Kind::Binary,  Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "engine", "Engine", "", "running", "mdi:engine", nullptr},
    {OWN_MOVING,  Kind::Binary,  Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "moving", "Moving", "", "moving", "", nullptr},
    TIME(OWN_ENGINE_SINCE, Car, "engine_started", "Engine started", "mdi:engine"),
    NUM(OWN_ENGINE_MIN, Car, Slow, 0, 'm', 1, "engine_minutes", "Engine running for", "min", "duration", "mdi:timer-outline"),
    TIME(OWN_PARKED_SINCE, Car, "parked_since", "Parked since", "mdi:parking"),
    TIME(OWN_LEFT,         Car, "left_home", "Left home", "mdi:home-export-outline"),
    TIME(OWN_ARRIVED,      Car, "arrived_home", "Arrived home", "mdi:home-import-outline"),
    TIME(OWN_HEARD,        Car, "last_heard", "Last heard", "mdi:access-point"),
    {OWN_CODES_TEXT, Kind::Text, Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "codes_list", "Trouble code list", "", "", "mdi:car-wrench", nullptr},
    {OWN_TESTS_TEXT, Kind::Text, Group::Car, Pace::Fast, 0, ROW_KEPT, 0, 0, "self_tests", "Self-tests", "", "", "mdi:clipboard-check-outline", nullptr},
    NUM(OWN_TESTS_LEFT, Car, Fast, 0, 'm', 1, "self_tests_left", "Self-tests left", "", "", "mdi:clipboard-text-clock-outline"),
    {OWN_EVENT,   Kind::Event,   Group::Car, Pace::Fast, 0, 0, 0, 0, "event", "Event", "", "", "mdi:car-clock", nullptr},

    /* This drive, or the last one. */
    TIME(OWN_DRIVE_START, Drives, "drive_started", "Drive started", "mdi:flag-outline"),
    TIME(OWN_DRIVE_END,   Drives, "drive_ended", "Drive ended", "mdi:flag-checkered"),
    NUM(OWN_DRIVE_KM,       Drives, Mid,  1, 'm', 0.1f,  "drive_distance", "Drive distance", "km", "distance", "mdi:map-marker-distance"),
    NUM(OWN_DRIVE_MIN,      Drives, Mid,  0, 'm', 1,     "drive_time", "Drive time", "min", "duration", "mdi:timer-outline"),
    NUM(OWN_DRIVE_MOVING,   Drives, Mid,  0, 'm', 1,     "drive_moving", "Drive, moving", "min", "duration", ""),
    NUM(OWN_DRIVE_STANDING, Drives, Mid,  0, 'm', 1,     "drive_standing", "Drive, standing with the engine on", "min", "duration", "mdi:traffic-light"),
    NUM(OWN_DRIVE_L,        Drives, Mid,  2, 'm', 0.01f, "drive_fuel", "Drive fuel", "L", "", "mdi:fuel"),
    NUM(OWN_DRIVE_AVG,      Drives, Mid,  1, 'm', 0.1f,  "drive_average", "Drive average", "L/100km", "", "mdi:gas-station"),
    NUM(OWN_DRIVE_COST,     Drives, Mid,  2, 'm', 0.01f, "drive_cost", "Drive cost", "*", "", "mdi:cash"),
    NUM(OWN_DRIVE_KMH,      Drives, Mid,  0, 'm', 1,     "drive_speed", "Drive average speed", "km/h", "speed", ""),
    NUM(OWN_DRIVE_TOP,      Drives, Mid,  0, 'm', 1,     "drive_top_speed", "Drive top speed", "km/h", "speed", "mdi:speedometer"),
    NUM(OWN_DRIVE_RPM,      Drives, Mid,  0, 'm', 1,     "drive_top_revs", "Drive top revs", "rpm", "", "mdi:speedometer"),
    NUM(OWN_DRIVE_COOLANT,  Drives, Mid,  0, 'm', 1,     "drive_hottest_coolant", "Drive hottest coolant", "°C", "temperature", ""),
    NUM(OWN_DRIVE_GEARBOX,  Drives, Mid,  0, 'm', 1,     "drive_hottest_gearbox", "Drive hottest gearbox fluid", "°C", "temperature", ""),
    NUM(OWN_DRIVE_VOLT,     Drives, Mid,  2, 'm', 0.01f, "drive_lowest_voltage", "Drive lowest voltage", "V", "voltage", ""),
    NUM(OWN_DRIVE_BRAKES,   Drives, Mid,  0, 'm', 1,     "drive_hard_braking", "Drive hard braking", "", "", "mdi:car-brake-alert"),
    NUM(OWN_DRIVE_STARTS,   Drives, Mid,  0, 'm', 1,     "drive_hard_starts", "Drive hard starts", "", "", "mdi:rocket-launch-outline"),
    NUM(OWN_DRIVE_CORNERS,  Drives, Mid,  0, 'm', 1,     "drive_hard_corners", "Drive hard corners", "", "", "mdi:arrow-right-top"),
    NUM(OWN_DRIVE_G,        Drives, Mid,  2, 'm', 0.01f, "drive_top_g", "Drive highest g", "g", "", ""),
    NUM(OWN_DRIVE_MISFIRES, Drives, Mid,  0, 'm', 1,     "drive_misfires", "Drive misfires", "", "", "mdi:engine-off-outline"),
    NUM(OWN_DRIVE_KNOCK,    Drives, Mid,  1, 'm', 0.1f,  "drive_knock", "Drive most timing pulled", "°", "", "mdi:hammer"),
    NUM(OWN_DRIVE_COAST,    Drives, Mid,  0, 'm', 1,     "drive_coasting", "Drive coasting without fuel", "%", "", "mdi:leaf"),
    NUM(OWN_DRIVE_WARMUP,   Drives, Mid,  0, 'm', 1,     "drive_warmup", "Drive warm-up", "min", "duration", "mdi:thermometer-chevron-up"),
    {OWN_DRIVE_PICTURE, Kind::Picture, Group::Drives, Pace::Slow, 0, ROW_KEPT, 0, 0, "drive_picture", "Drive picture", "", "", "mdi:map-marker-path", nullptr},

    /* Since the node was set up: Home Assistant draws days and months from them. */
    NUM(OWN_DRIVES,   Drives, Fast, 0, 'i', 1,     "drives", "Drives", "", "", "mdi:counter"),
    NUM(OWN_KM,       Drives, Slow, 1, 'i', 0.1f,  "total_distance", "Distance driven", "km", "distance", "mdi:road-variant"),
    NUM(OWN_LITRES,   Drives, Slow, 2, 'i', 0.01f, "total_fuel", "Fuel burned", "L", "volume", "mdi:fuel"),
    NUM(OWN_COST,     Drives, Slow, 2, 't', 0.01f, "total_cost", "Fuel cost", "*", "monetary", "mdi:cash"),
    NUM(OWN_ENGINE_H, Drives, Slow, 2, 'i', 0.02f, "engine_hours", "Engine hours", "h", "duration", "mdi:engine"),
    NUM(OWN_IDLE_H,   Drives, Slow, 2, 'i', 0.02f, "idle_hours", "Hours standing with the engine on", "h", "duration", "mdi:traffic-light"),
    NUM(OWN_STARTS,   Drives, Fast, 0, 'i', 1,     "engine_starts", "Engine starts", "", "", "mdi:key"),
    NUM(OWN_CO2,      Drives, Slow, 1, 'i', 0.1f,  "total_co2", "CO2 from the fuel", "kg", "weight", "mdi:molecule-co2"),

    /* The tank. */
    NUM(OWN_TANK_LEFT,       Drives, Mid,  0, 'm', 0.5f,  "tank_left", "Fuel left", "L", "", "mdi:gas-station"),
    NUM(OWN_RANGE,           Drives, Mid,  0, 'm', 2,     "range", "Range left", "km", "distance", "mdi:map-marker-radius"),
    NUM(OWN_TANK_KM,         Drives, Mid,  1, 'm', 0.1f,  "tank_distance", "This tank, distance", "km", "distance", ""),
    NUM(OWN_TANK_USED,       Drives, Mid,  2, 'm', 0.02f, "tank_fuel", "This tank, burned", "L", "", ""),
    NUM(OWN_TANK_AVG,        Drives, Mid,  1, 'm', 0.1f,  "tank_average", "This tank, average", "L/100km", "", "mdi:gas-station"),
    NUM(OWN_TANK_COST,       Drives, Mid,  2, 'm', 0.02f, "tank_cost", "This tank, burned for", "*", "", "mdi:cash"),
    TIME(OWN_FILLED_AT,      Drives, "filled_at", "Last filled", "mdi:gas-station-in-use"),
    NUM(OWN_FILLED_L,        Drives, Fast, 0, 'm', 1,     "filled_litres", "Last fill-up, about", "L", "", "mdi:gas-station-in-use"),
    NUM(OWN_LAST_TANK_KM,    Drives, Fast, 0, 'm', 1,     "last_tank_distance", "Tank before, distance", "km", "distance", ""),
    NUM(OWN_LAST_TANK_AVG,   Drives, Fast, 1, 'm', 0.1f,  "last_tank_average", "Tank before, average", "L/100km", "", ""),
    NUM(OWN_LAST_TANK_KNOCK, Drives, Fast, 1, 'm', 0.1f,  "last_tank_knock", "Tank before, most timing pulled", "°", "", ""),

    /* A trip meter Home Assistant can reset. */
    NUM(OWN_TRIP_KM,  Drives, Mid, 1, 'm', 0.1f,  "trip_distance", "Trip meter", "km", "distance", "mdi:map-marker-path"),
    NUM(OWN_TRIP_L,   Drives, Mid, 2, 'm', 0.02f, "trip_fuel", "Trip meter, fuel", "L", "", ""),
    NUM(OWN_TRIP_AVG, Drives, Mid, 1, 'm', 0.1f,  "trip_average", "Trip meter, average", "L/100km", "", ""),
    NUM(OWN_TRIP_MIN, Drives, Mid, 0, 'm', 1,     "trip_time", "Trip meter, engine on", "min", "duration", ""),
    TIME(OWN_TRIP_SINCE, Drives, "trip_since", "Trip meter since", "mdi:restore"),

    /* The link and the node. */
    {OWN_NODE,         Kind::Binary, Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "node", "Node", "", "connectivity", "", nullptr},
    {OWN_SAME_CHANNEL, Kind::Binary, Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "live", "Live link", "", "", "mdi:broadcast", nullptr},
    {OWN_SIGNAL,  Kind::Number, Group::Link, Pace::Mid,  0, ROW_DIAG, 'm', 3, "signal", "Car's radio", "dBm", "signal_strength", "", nullptr},
    {OWN_FRAMES,  Kind::Number, Group::Link, Pace::Mid,  0, ROW_DIAG, 'm', 3, "frames", "Messages from the car", "1/s", "", "mdi:message-processing-outline", nullptr},
    {OWN_LOST,    Kind::Number, Group::Link, Pace::Slow, 1, ROW_DIAG, 'm', 0.2f, "lost", "Messages lost", "%", "", "mdi:message-off-outline", nullptr},
    {OWN_VALUES,  Kind::Number, Group::Link, Pace::Mid,  0, ROW_DIAG, 'm', 1, "values", "Values from the car", "", "", "mdi:format-list-numbered", nullptr},
    {OWN_WIFI,    Kind::Number, Group::Link, Pace::Slow, 0, ROW_DIAG, 'm', 3, "wifi", "Home Wi-Fi", "dBm", "signal_strength", "", nullptr},
    {OWN_STARTED, Kind::Time,   Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "node_started", "Node started", "", "timestamp", "", nullptr},
    {OWN_UPDATED, Kind::Time,   Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "updated", "Last update", "", "timestamp", "mdi:clock-check-outline", nullptr},
    {OWN_IP,      Kind::Text,   Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "ip", "Address", "", "", "mdi:ip-network", nullptr},
    {OWN_HEAP,    Kind::Number, Group::Link, Pace::Slow, 0, ROW_DIAG, 'm', 4, "free_memory", "Free memory", "kB", "", "mdi:memory", nullptr},
    {OWN_VERSION, Kind::Text,   Group::Link, Pace::Slow, 0, ROW_DIAG, 0, 0, "version", "Firmware", "", "", "mdi:chip", nullptr},
    {OWN_WAITING, Kind::Number, Group::Link, Pace::Slow, 0, ROW_DIAG, 'm', 1, "waiting", "Events waiting to be sent", "", "", "mdi:tray-full", nullptr},

    /* What Home Assistant sets: on the node, never in the car. */
    {OWN_SET_PRICE,  Kind::SetNumber, Group::Drives, Pace::Slow, 3, ROW_KEPT | ROW_CONFIG, 0, 0, "fuel_price", "Fuel price per litre", "*", "", "mdi:cash", nullptr},
    {OWN_SET_TANK,   Kind::SetNumber, Group::Drives, Pace::Slow, 0, ROW_KEPT | ROW_CONFIG, 0, 0, "tank_size", "Tank size", "L", "", "mdi:gas-station", nullptr},
    {OWN_SET_PACE,   Kind::SetNumber, Group::Link,   Pace::Slow, 0, ROW_KEPT | ROW_CONFIG, 0, 0, "update_every", "Fast values every", "s", "", "mdi:timer-cog-outline", nullptr},
    {OWN_DO_TRIP,    Kind::Button,    Group::Drives, Pace::Slow, 0, 0, 0, 0, "trip_reset", "Reset the trip meter", "", "", "mdi:restore", nullptr},
    {OWN_DO_SEND,    Kind::Button,    Group::Link,   Pace::Slow, 0, ROW_CONFIG, 0, 0, "send_all", "Send everything again", "", "", "mdi:send", nullptr},
    {OWN_DO_RESTART, Kind::Button,    Group::Link,   Pace::Slow, 0, ROW_CONFIG, 0, 0, "restart", "Restart the node", "", "restart", "", nullptr},
};
const size_t OWN_N = sizeof(OWN) / sizeof(OWN[0]);
