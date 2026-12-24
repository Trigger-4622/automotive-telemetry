#!/usr/bin/env python3
"""Usage: python nodes/tools/ha_catalogue.py

Writes nodes/home-assistant/src/Catalogue.cpp: how each value the master can
send appears in Home Assistant - its name, unit, device class, history, the
device it is grouped under and how often it goes out. Fails if MasterPacket.h
defines an ID with no row here (scripts/check_sync.py runs it).

A row:  id | group | object | name | unit | class | history | decimals | step | pace | flags | icon
  group    C the car itself, E engine, G gearbox, S chassis, B body, H health,
           L the link (the master's own figures)
  object   the entity's id: sensor.<node>_<object>
  unit     as Home Assistant spells it; a class only with a unit it takes
           (L/h has none: older versions refuse it)
  history  m measurement, i total_increasing, - none
  step     a change smaller than this is not worth a message
  pace     F as fast as set (2 s), M 10 s, S 60 s, at most; a binary or a text
           goes out when it changes
  flags    k its last value stays when the car is off; d diagnostic
A binary has "bin" as its unit, a text its table's name (TEXTS), the lever and
the gears "lever" and "gear"; "hide" is not an entity of its own.
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "nodes", "home-assistant", "src", "Catalogue.cpp")

TEXTS = {
    "fuel_sys": {1: "Open loop, cold", 2: "Closed loop", 4: "Open loop, load", 8: "Open loop, fault",
                 16: "Closed loop, fault"},
    "fuel_type": {1: "Petrol", 2: "Methanol", 3: "Ethanol", 4: "Diesel", 5: "LPG", 6: "CNG", 7: "Propane",
                  8: "Electric", 17: "Hybrid petrol", 18: "Hybrid ethanol", 19: "Hybrid diesel",
                  20: "Hybrid electric"},
    "cvt_mode": {0: "Automatic", 1: "Manual", 2: "Neutral idle", 3: "Engine off", 4: "Starting"},
    "tc_state": {0: "Open", 1: "Slipping", 2: "Locked"},
    "epb": {1: "Released", 2: "Applied", 3: "Applying", 4: "Releasing"},
    "charge": {0: "Off", 1: "Bulk", 2: "Float", 3: "Fault"},
    "alt_mode": {0: "High", 1: "Extra high", 2: "Low", 3: "Medium"},
    "si_drive": {1: "Sport", 2: "Sport Sharp", 3: "Intelligent"},
}

ROWS = """
0x0101|C|mil|Check engine light|bin|problem|-|0|0|S|k|engine
0x0103|H|fuel_loop|Fuel control|fuel_sys||-|0|0|S||
0x0104|E|load|Load|%||m|0|1|F||gauge
0x0105|C|coolant|Coolant|°C|temperature|m|0|1|M|k|coolant-temperature
0x0106|H|stft1|Short fuel trim 1|%||m|1|0.5|M||
0x0107|H|ltft1|Long fuel trim 1|%||m|1|0.5|M||
0x0108|H|stft2|Short fuel trim 2|%||m|1|0.5|M||
0x0109|H|ltft2|Long fuel trim 2|%||m|1|0.5|M||
0x010A|E|fuel_pressure|Fuel pressure|kPa|pressure|m|0|3|M||
0x010B|E|intake_pressure|Intake pressure|kPa|pressure|m|0|1|F||
0x010C|E|rpm|Revs|rpm||m|0|20|F||speedometer
0x010D|C|speed|Speed|km/h|speed|m|0|0.5|F||speedometer
0x010E|E|timing|Ignition timing|°||m|1|1|F||
0x010F|E|intake_temp|Intake air|°C|temperature|m|0|1|M|k|
0x0110|E|air_flow|Air flow|g/s||m|1|0.5|F||weather-windy
0x0111|E|throttle|Throttle|%||m|0|1|F||
0x0114|H|o2_b1s1|Oxygen sensor 1-1|V|voltage|m|2|0.05|M||
0x0115|H|o2_b1s2|Oxygen sensor 1-2|V|voltage|m|2|0.05|M||
0x0118|H|o2_b2s1|Oxygen sensor 2-1|V|voltage|m|2|0.05|M||
0x0119|H|o2_b2s2|Oxygen sensor 2-2|V|voltage|m|2|0.05|M||
0x011F|E|run_time|Run time, by the engine computer|s|duration|m|0|10|M||
0x0121|H|km_mil|Distance with the light on|km|distance|m|0|1|S|k|
0x0122|H|rail_vacuum|Fuel rail against intake|kPa|pressure|m|0|2|M||
0x0123|H|rail_gauge|Fuel rail pressure|kPa|pressure|m|0|10|M||
0x0124|H|wb1_lambda|Wideband 1 lambda|λ||m|2|0.01|M||
0x0128|H|wb2_lambda|Wideband 2 lambda|λ||m|2|0.01|M||
0x012C|E|egr|EGR|%||m|0|1|M||
0x012D|H|egr_error|EGR error|%||m|0|1|M||
0x012E|E|purge|Purge valve|%||m|0|2|M||
0x012F|C|fuel|Fuel level|%||m|0|0.5|S|k|gas-station
0x0130|H|warmups|Warm-ups since codes were cleared|||m|0|1|S|k|
0x0131|H|km_cleared|Distance since codes were cleared|km|distance|m|0|1|S|k|
0x0132|H|evap_vapour|Tank vapour pressure|Pa|pressure|m|0|10|M||
0x0133|E|air_pressure|Outside air pressure|kPa|pressure|m|0|1|S|k|
0x0134|H|wb1_lambda_i|Wideband 1 lambda, by current|λ||m|2|0.01|M||
0x0138|H|wb2_lambda_i|Wideband 2 lambda, by current|λ||m|2|0.01|M||
0x013C|E|cat1_temp|Catalyst 1-1|°C|temperature|m|0|5|M||
0x013D|E|cat2_temp|Catalyst 2-1|°C|temperature|m|0|5|M||
0x013E|E|cat3_temp|Catalyst 1-2|°C|temperature|m|0|5|M||
0x013F|E|cat4_temp|Catalyst 2-2|°C|temperature|m|0|5|M||
0x0142|C|battery|Battery|V|voltage|m|2|0.05|M|k|car-battery
0x0143|E|load_abs|Absolute load|%||m|0|1|F||
0x0144|E|lambda_target|Lambda asked for|λ||m|2|0.01|M||
0x0145|E|throttle_rel|Throttle, relative|%||m|0|1|F||
0x0146|C|outside|Outside|°C|temperature|m|1|0.5|S|k|thermometer
0x0147|E|throttle_b|Throttle, sensor B|%||m|0|1|F||
0x0148|E|throttle_c|Throttle, sensor C|%||m|0|1|F||
0x0149|E|pedal_d|Pedal, sensor D|%||m|0|1|F||
0x014A|E|pedal_e|Pedal, sensor E|%||m|0|1|F||
0x014B|E|pedal_f|Pedal, sensor F|%||m|0|1|F||
0x014C|E|throttle_target|Throttle asked for|%||m|0|1|F||
0x014D|H|min_mil|Time with the light on|min|duration|m|0|1|S|k|
0x014E|H|min_cleared|Time since codes were cleared|min|duration|m|0|1|S|k|
0x0151|H|fuel_type|Fuel type|fuel_type||-|0|0|S|k|
0x0152|H|ethanol|Ethanol in the fuel|%||m|0|1|S|k|
0x0153|H|evap_abs|Tank vapour pressure, absolute|kPa|pressure|m|1|0.2|M||
0x0159|H|rail_abs|Fuel rail pressure, absolute|kPa|pressure|m|0|10|M||
0x015A|E|pedal|Pedal|%||m|0|1|F||
0x015B|H|hybrid_soc|Hybrid battery|%|battery|m|0|1|S|k|
0x015C|E|oil_temp|Oil temperature|°C|temperature|m|0|1|M|k|oil-temperature
0x015D|E|injection_timing|Injection timing|°||m|1|1|F||
0x015E|E|fuel_rate|Fuel rate|L/h||m|1|0.2|F||fuel
0x0161|E|torque_asked_pct|Torque asked for, percent|%||m|0|1|F||
0x0162|E|torque_pct|Torque, percent|%||m|0|1|F||
0x0163|E|torque_ref|Reference torque|Nm||m|0|1|S||
0x01A6|C|odometer|Odometer|km|distance|i|1|0.1|S|k|counter
0x0301|H|codes_engine|Codes, by the engine computer|||m|0|1|S|k|
0x0314|H|o2_b1s1_trim|Oxygen sensor 1-1 trim|%||m|1|0.5|M||
0x0315|H|o2_b1s2_trim|Oxygen sensor 1-2 trim|%||m|1|0.5|M||
0x0318|H|o2_b2s1_trim|Oxygen sensor 2-1 trim|%||m|1|0.5|M||
0x0319|H|o2_b2s2_trim|Oxygen sensor 2-2 trim|%||m|1|0.5|M||
0x0324|H|wb1_volt|Wideband 1 voltage|V|voltage|m|2|0.05|M||
0x0328|H|wb2_volt|Wideband 2 voltage|V|voltage|m|2|0.05|M||
0x0334|H|wb1_current|Wideband 1 current|mA|current|m|2|0.05|M||
0x0338|H|wb2_current|Wideband 2 current|mA|current|m|2|0.05|M||
0x0400|C|codes|Trouble codes|||m|0|1|S|k|car-wrench
0x0501|C||||||0|0|S|hide|
0x0401|C||||||0|0|S|hide|
0x0402|C||||||0|0|S|hide|
0x0403|C||||||0|0|S|hide|
0x0404|C||||||0|0|S|hide|
0x0405|C||||||0|0|S|hide|
0x0406|C||||||0|0|S|hide|
0x0407|C||||||0|0|S|hide|
0x0408|C||||||0|0|S|hide|
0x1001|E|boost|Boost|bar|pressure|m|2|0.02|F||
0x1002|E|afr|Air/fuel ratio|||m|1|0.2|M||
0x1003|E|oil_pressure|Oil pressure|bar|pressure|m|1|0.1|M||oil
0x1004|E|exhaust_temp|Exhaust gas|°C|temperature|m|0|5|M||
0x1005|G|gear|Gear in use|gear||-|0|0|F||car-shift-pattern
0x1006|S|steering|Steering angle|°||m|0|3|F||steering
0x1007|S|brake_pressure|Brake pressure|bar|pressure|m|1|0.5|F||car-brake-hold
0x1008|S|wheel_fl|Wheel front left|km/h|speed|m|1|0.5|F||tire
0x1009|S|wheel_fr|Wheel front right|km/h|speed|m|1|0.5|F||tire
0x100A|S|wheel_rl|Wheel rear left|km/h|speed|m|1|0.5|F||tire
0x100B|S|wheel_rr|Wheel rear right|km/h|speed|m|1|0.5|F||tire
0x100C|S|g_side|Cornering|g||m|2|0.03|F||
0x100D|S|g_along|Braking and speeding up|g||m|2|0.03|F||
0x100E|S|yaw|Turn rate|°/s||m|1|1|F||
0x100F|C|lever|Gear lever|lever||-|0|0|S|k|car-shift-pattern
0x1010|C|cruise_set|Cruise set to|km/h|speed|m|0|1|M||
0x1011|G|gearbox_temp|Gearbox fluid|°C|temperature|m|0|1|M|k|thermometer
0x1012|G|turbine|Turbine speed|rpm||m|0|20|F||
0x1013|E|torque|Torque|Nm||m|0|4|F||engine
0x1014|E|torque_asked|Torque asked for|Nm||m|0|4|F||
0x1015|E|torque_indicated|Torque, indicated|Nm||m|0|4|F||
0x1016|G|gear_manual|Manual gear|||-|0|1|F||
0x1017|G|gear_target|Gear coming|gear||-|0|0|F||
0x1018|G|ratio|Pulley ratio|||m|2|0.05|F||
0x1019|G|cvt_mode|Gearbox mode|cvt_mode||-|0|0|S||
0x101A|G|converter|Torque converter|tc_state||-|0|0|F||
0x101B|G|reverse_clutch|Reverse clutch|%||m|0|2|F||
0x101C|S|parking_brake|Parking brake|epb||-|0|0|S|k|car-brake-parking
0x101D|H|fuel_main|Fuel, main sender|%||m|0|1|S|k|
0x101E|H|fuel_sub|Fuel, second sender|%||m|0|1|S|k|
0x101F|H|fuel_filtered|Fuel level, filtered|%||m|0|1|S|k|
0x1020|E|fuel_flow|Fuel flow, by the cluster|L/h||m|1|0.2|F||
0x1021|S|road_slope|Road slope, degrees|°||m|1|0.5|F||
0x1022|S|road_bank|Road bank|°||m|1|0.5|F||
0x1023|S|road_grade|Road slope|%||m|1|0.5|F||slope-uphill
0x1024|E|km_now|Consumption, this km|L/100km||m|1|0.2|M||
0x1025|E|km_last|Consumption, last km|L/100km||m|1|0.1|M||
0x1026|E|power|Power|kW|power|m|0|1|F||engine
0x1027|G|slip|Converter slip|rpm||m|0|15|F||
0x1101|H|battery_current|Battery current|A|current|m|0|1|M|k|current-dc
0x1102|H|battery_soc|Battery charge|%|battery|m|0|1|S|k|
0x1103|H|battery_soh|Battery health|%||m|0|1|S|k|
0x1104|H|battery_temp|Battery temperature|°C|temperature|m|0|1|S|k|
0x1105|H|alternator_volt|Alternator voltage|V|voltage|m|2|0.05|M||
0x1106|H|alternator_current|Alternator current|A|current|m|0|1|M||
0x1107|H|alternator_load|Alternator load|%||m|0|2|M||
0x1108|H|rail_12v|12 V rail|V|voltage|m|2|0.05|M||
0x1109|H|electric_load|Electrical load|W|power|m|0|10|M||
0x110A|H|charging|Charging|charge||-|0|0|S|k|
0x1201|B|turn_left|Left indicator|bin||-|0|0|F||arrow-left-bold
0x1202|B|turn_right|Right indicator|bin||-|0|0|F||arrow-right-bold
0x1203|B|high_beam|High beam|bin|light|-|0|0|F||car-light-high
0x1204|C|door|A door open|bin|door|-|0|0|F|k|car-door
0x1205|C|handbrake|Handbrake|bin||-|0|0|F|k|car-brake-parking
0x1206|B|belt|Driver's belt|bin|safety|-|0|0|F||seatbelt
0x1207|C|cruise|Cruise control|bin||-|0|0|F||car-cruise-control
0x1208|G|reverse|Reverse|bin||-|0|0|F||
0x1209|G|park|Lever in P|bin||-|0|0|F||
0x120A|G|neutral|Lever in N|bin||-|0|0|F||
0x120B|G|drive|Lever in D|bin||-|0|0|F||
0x120C|B|hazard|Hazard lights|bin||-|0|0|F||hazard-lights
0x120D|B|cruise_main|Cruise main switch|bin||-|0|0|F||
0x120E|B|fog_front|Front fog lights|bin|light|-|0|0|F||car-light-fog
0x120F|B|fog_rear|Rear fog light|bin|light|-|0|0|F||car-light-fog
0x1210|B|door_fl|Door front left|bin|door|-|0|0|F|k|
0x1211|B|door_fr|Door front right|bin|door|-|0|0|F|k|
0x1212|B|door_rl|Door rear left|bin|door|-|0|0|F|k|
0x1213|B|door_rr|Door rear right|bin|door|-|0|0|F|k|
0x1214|B|boot|Boot|bin|door|-|0|0|F|k|car-back
0x1215|B|bonnet|Bonnet|bin|door|-|0|0|F|k|
0x1216|S|vdc_off|Stability control off|bin||-|0|0|F||car-esp
0x1217|B|belt_passenger|Passenger's belt|bin|safety|-|0|0|F||seatbelt
0x1218|G|locked|Converter locked|bin||-|0|0|F||
0x1219|E|fuel_cut|Coasting, no fuel|bin||-|0|0|F||fuel
0x121A|G|shift_up_ok|Upshift allowed|bin||-|0|0|F||
0x121B|G|shift_down_ok|Downshift allowed|bin||-|0|0|F||
0x121C|G|neutral_idle|Neutral idle|bin||-|0|0|F||
0x121D|E|cold|Warming up|bin|cold|-|0|0|F||
0x121E|S|parking_brake_lamp|Parking brake lamp|bin||-|0|0|F|k|
0x121F|S|standing|Standing, by the stability unit|bin||-|0|0|F||
0x1220|B|defrost|Windscreen defrost|bin||-|0|0|F||car-defrost-front
0x1F01|B|night|Dark outside|bin||-|0|0|F||weather-night
0x1F02|L|master_uptime|Master running for|s|duration|m|0|60|S|d|
0x1F03|L|can_frames|Car bus frames|1/s||m|0|50|M|d|
0x1F04|L|can_ids|Car bus identifiers|||m|0|1|S|d|
0x1F05|L|obd_answers|OBD-II answers|1/s||m|0|3|M|d|
0x1F06|L|ssm_answers|SSM2 answers|1/s||m|0|3|M|d|
0x1F10|C|oil_due|Oil change due in|km|distance|m|0|1|S|k|oil
0x2001|H|knock_coarse|Knock correction, coarse|°||m|1|0.4|M||
0x2002|H|knock|Knock correction|°||m|2|0.2|M||
0x2003|H|fuel_learned|Fuel correction, learned|%||m|1|0.4|M|k|
0x2004|H|fuel_quick|Fuel correction, quick|%||m|1|0.8|M||
0x2005|E|injector_duty|Injector duty|%||m|0|1|M||
0x2006|E|boost_target|Boost asked for|bar|pressure|m|2|0.02|F||
0x2007|E|wastegate|Wastegate|%||m|0|1|F||
0x2008|H|fuel_quick2|Fuel correction 2, quick|%||m|1|0.8|M||
0x2009|H|fuel_learned2|Fuel correction 2, learned|%||m|1|0.4|M|k|
0x200A|H|o2_front1|Front oxygen sensor 1|V|voltage|m|2|0.05|M||
0x200B|H|o2_rear|Rear oxygen sensor|V|voltage|m|2|0.05|M||
0x200C|H|o2_front2|Front oxygen sensor 2|V|voltage|m|2|0.05|M||
0x200D|H|maf_volt|Air flow sensor|V|voltage|m|2|0.05|M||
0x200E|H|throttle_volt|Throttle sensor|V|voltage|m|2|0.05|M||
0x200F|E|atmosphere|Outside air pressure, engine computer|kPa|pressure|m|0|1|S||
0x2010|E|intake_rel|Intake against outside|kPa|pressure|m|0|1|F||
0x2011|H|tank_pressure|Tank pressure|kPa|pressure|m|1|0.2|M||
0x2012|H|timing_learned|Timing, learned|°||m|1|0.4|M||
0x2013|E|pedal_ssm|Pedal, by the engine computer|%||m|0|1|F||
0x2014|E|fuel_temp|Fuel temperature|°C|temperature|m|0|1|M||
0x2015|E|wastegate2|Wastegate 2|%||m|0|1|F||
0x2016|E|purge_duty|Purge valve duty|%||m|0|2|M||
0x2017|E|idle_duty|Idle valve|%||m|0|1|M||
0x2018|H|fuel_lean|Lean correction|%||m|1|0.4|M||
0x2019|H|af_heater|Oxygen sensor heater|%||m|0|2|M||
0x201A|E|idle_step|Idle valve step|||m|0|1|M||
0x201B|E|egr_step|EGR step|||m|0|1|M||
0x201C|H|alternator_duty|Alternator duty|%||m|0|2|M||
0x201D|E|fuel_pump_duty|Fuel pump|%||m|0|2|M||
0x201E|E|cam_in_right|Intake cam right|°||m|0|1|M||
0x201F|E|cam_in_left|Intake cam left|°||m|0|1|M||
0x2020|E|cam_valve_right|Intake cam valve right|%||m|0|1|M||
0x2021|E|cam_valve_left|Intake cam valve left|%||m|0|1|M||
0x2022|H|af_current|Oxygen sensor current|mA|current|m|2|0.05|M||
0x2023|E|lambda|Lambda|λ||m|2|0.01|M||
0x2024|E|lambda2|Lambda 2|λ||m|2|0.01|M||
0x2025|E|throttle_motor|Throttle motor|%||m|0|2|M||
0x2026|H|throttle_main_volt|Throttle main sensor|V|voltage|m|2|0.05|M||
0x2027|H|pedal_main_volt|Pedal main sensor|V|voltage|m|2|0.05|M||
0x2028|S|brake_booster|Brake booster|kPa|pressure|m|0|2|M||
0x2029|E|fuel_high_pressure|Fuel pressure, high side|MPa|pressure|m|1|0.2|M||
0x202B|E|cam_ex_right|Exhaust cam right|°||m|0|1|M||
0x202C|E|cam_ex_left|Exhaust cam left|°||m|0|1|M||
0x202D|H|misfire1|Misfire counter, cylinder 1|||m|0|1|F||
0x202E|H|misfire2|Misfire counter, cylinder 2|||m|0|1|F||
0x202F|H|misfire3|Misfire counter, cylinder 3|||m|0|1|F||
0x2030|H|misfire4|Misfire counter, cylinder 4|||m|0|1|F||
0x2031|E|injection2|Injection 2|ms|duration|m|2|0.1|M||
0x2032|E|cold_injection|Cold start injection|ms|duration|m|2|0.1|M||
0x2033|H|alternator_mode|Alternator mode|alt_mode||-|0|0|S||
0x2034|H|fuel_sender_volt|Fuel sender|V|voltage|m|2|0.05|S||
0x2035|E|radiator_fan|Radiator fan|%||m|0|5|M||fan
0x2036|H|ignition_learned|Ignition correction, learned|°||m|1|0.4|M||
0x2037|E|boost_feedback|Boost feedback|%||m|0|1|F||
0x2038|E|rpm_target|Revs asked for|rpm||m|0|20|F||
0x2039|E|si_drive|SI-Drive|si_drive||-|0|0|S|k|
0x203A|C|odometer|Odometer|km|distance|i|0|1|S|k|counter
0x203B|S|steering_current|Power steering current|A|current|m|0|1|M||
0x203C|E|fuel_pump_current|Fuel pump current|A|current|m|1|0.2|M||
0x203E|E|injection|Injection|ms|duration|m|2|0.1|M||
0x2101|S|brake|Brake pedal|bin||-|0|0|F||car-brake-hold
0x2102|G|clutch|Clutch pedal|bin||-|0|0|F||
0x2103|G|neutral_switch|Lever in P or N|bin||-|0|0|F||
0x2104|B|ac|A/C button|bin||-|0|0|F||air-conditioner
0x2105|E|idle|Pedal released|bin||-|0|0|F||
0x2106|H|knock_signal|Knock signal|bin||-|0|0|F||
0x2107|H|electric_load_on|Electrical load|bin||-|0|0|F||
0x2108|B|lights|Lights|bin|light|-|0|0|F|k|car-light-dimmed
0x2109|E|fan1|Radiator fan 1|bin|running|-|0|0|F||fan
0x210A|E|fan2|Radiator fan 2|bin|running|-|0|0|F||fan
0x210B|B|ac_compressor|A/C compressor|bin|running|-|0|0|F||snowflake
0x210C|E|fuel_pump|Fuel pump|bin|running|-|0|0|F||
0x210D|E|oil_switch|Oil pressure switch|bin||-|0|0|F||oil
0x210E|E|starter|Starter|bin|running|-|0|0|F||
0x210F|B|defogger|Rear defogger|bin||-|0|0|F||car-defrost-rear
0x2110|B|blower|Blower|bin||-|0|0|F||fan
0x2111|B|wiper|Wiper|bin||-|0|0|F||wiper
0x2112|C|ignition|Ignition|bin|power|-|0|0|F||key
0x2113|B|brake_lights|Brake lights|bin|light|-|0|0|F||car-brake-alert
0x2114|H|knock_signal2|Knock signal 2|bin||-|0|0|F||
0x2115|S|power_steering|Power steering working|bin||-|0|0|F||
0x3001|X|custom_1|Custom 1|||m|2|0.01|F||
0x3002|X|custom_2|Custom 2|||m|2|0.01|F||
0x3003|X|custom_3|Custom 3|||m|2|0.01|F||
0x3004|X|custom_4|Custom 4|||m|2|0.01|F||
0x3005|X|custom_5|Custom 5|||m|2|0.01|F||
0x3006|X|custom_6|Custom 6|||m|2|0.01|F||
0x3007|X|custom_7|Custom 7|||m|2|0.01|F||
0x3008|X|custom_8|Custom 8|||m|2|0.01|F||
0x3009|X|custom_9|Custom 9|||m|2|0.01|F||
0x300A|X|custom_10|Custom 10|||m|2|0.01|F||
0x300B|X|custom_11|Custom 11|||m|2|0.01|F||
0x300C|X|custom_12|Custom 12|||m|2|0.01|F||
0x300D|X|custom_13|Custom 13|||m|2|0.01|F||
0x300E|X|custom_14|Custom 14|||m|2|0.01|F||
0x300F|X|custom_15|Custom 15|||m|2|0.01|F||
0x3010|X|custom_16|Custom 16|||m|2|0.01|F||
"""

GROUP = {"C": "Car", "E": "Engine", "G": "Gearbox", "S": "Chassis", "B": "Body", "H": "Health", "L": "Link", "X": "Extra"}
PACE = {"F": "Fast", "M": "Mid", "S": "Slow"}


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    hdr = io.open(os.path.join(ROOT, "master", "include", "MasterPacket.h"), encoding="utf-8").read()
    ids = set(int(m, 16) for m in re.findall(r"#define\s+METRIC_ID_\w+\s+(0x[0-9A-Fa-f]{4})", hdr))
    rows, objects = [], {}
    for line in ROWS.strip().splitlines():
        f = line.split("|")
        if len(f) != 12:
            sys.exit("a row of %d fields, not 12: %s" % (len(f), line))
        mid, group, obj, name, unit, cls, hist, dec, step, pace, flags, icon = f
        mid = int(mid, 16)
        kind, texts = "Number", "nullptr"
        if flags == "hide":
            kind, flags = "Hidden", ""
        elif unit == "bin":
            kind, unit = "Binary", ""
        elif unit in ("lever", "gear"):
            kind, unit = unit.capitalize(), ""
        elif unit in TEXTS:
            kind, texts, unit = "Texts", "T_" + unit.upper(), ""
        if kind != "Hidden":
            if not re.match(r"^[a-z0-9_]+$", obj):
                sys.exit("not an object id: %r" % obj)
            if objects.setdefault(obj, mid) != mid and (objects[obj], mid) != (0x01A6, 0x203A):
                sys.exit("%s is both 0x%04X and 0x%04X" % (obj, objects[obj], mid))
        fl = " | ".join({"k": "ROW_KEPT", "d": "ROW_DIAG"}[c] for c in flags) or "0"
        rows.append((mid, "    {0x%04X, Kind::%s, Group::%s, Pace::%s, %s, %s, '%s', %sf, %s, %s, %s, %s, %s, %s}," % (
            mid, kind, GROUP[group], PACE[pace], dec, fl, "0" if hist in ("-", "") else hist,
            step if "." in step else step + ".0", cstr(obj), cstr(name), cstr(unit), cstr(cls),
            cstr("mdi:" + icon if icon else ""), texts)))
    rows.sort()
    have = [r[0] for r in rows]
    if len(set(have)) != len(have):
        sys.exit("an id twice: " + ", ".join("0x%04X" % i for i in have if have.count(i) > 1))
    missing = sorted(ids - set(have))
    if missing:
        sys.exit("no row for " + ", ".join("0x%04X" % i for i in missing) + " (nodes/tools/ha_catalogue.py)")
    unknown = sorted(set(have) - ids)
    if unknown:
        sys.exit("not in MasterPacket.h: " + ", ".join("0x%04X" % i for i in unknown))
    out = ["// Generated by nodes/tools/ha_catalogue.py - edit that, not this.",
           '#include "Catalogue.h"', ""]
    for name, table in TEXTS.items():
        out.append("static const ValueText T_%s[] = {%s, {0, nullptr}};" % (
            name.upper(), ", ".join("{%d, %s}" % (v, cstr(t)) for v, t in table.items())))
    out += ["", "// By id, for catalogueFind().", "const Row CATALOGUE[] = {"]
    out += [r[1].replace("'0'", "0") for r in rows]
    out += ["};", "const size_t CATALOGUE_N = sizeof(CATALOGUE) / sizeof(CATALOGUE[0]);", ""]
    io.open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(out))
    print("%s: %d values" % (os.path.relpath(OUT, ROOT), len(rows)))


if __name__ == "__main__":
    main()
