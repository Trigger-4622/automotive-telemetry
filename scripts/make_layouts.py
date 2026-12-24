"""The shipped layouts for the owner's 2010 Legacy BM (EJ204 2.0 NA, TR690 CVT), third
pass (2026-12-19). Three displays in the car at once:

  regular round  (screen1-round/layouts/daily.json)  in sight - the car's own health
  race round     (screen1-round/layouts/race.json)   in sight - the road and the driving
  rectangle      (screen2-cluster/layouts/race.json) on the console, out of sight - the rest

and the rectangle's own daily.json for a rectangle on its own.

Every metric is one the car's master publishes (config29); every rule threshold is set
from the car's own drives (master/tools/drive_stats.py on Dec 2 08:55, Dec 2 09:34 and Dec 4):
normal driving peaked at 0.44 g across, 0.25 g braking, 0.30 g accelerating, a 9.6 %
grade held 3 s, coolant 96 C, CVT fluid 62 C, 14.0-14.5 V charging (12.9-13.4 V for the
first minute at idle), roughness 7 once; the pedal reading stops at 44 % and the
throttle at 78 % (wide open), so launches are judged on the throttle. Fine knock is what
the ECU has learned, not knock as it happens: at the lights on Dec 2 it went on showing
-3.0 deg for 73 s; the one real pull was -5 to -6.75 at 1500 rpm under load. And a value
the master asks for is repeated until its next reading (every 1.2 s for knock and the
roughness with the settings of 2026-12-23, 4 to 8 s before), so a hold_ms counts repeats.

Thresholds from new drives: master/tools/drive_stats.py on their candump logs, and the
layouts written here played over a drive with its --layout.

usage: python scripts/make_layouts.py [repo root]
"""
import copy, json, os, sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ── what this car's master publishes ───────────────────────────────────────────
RPM, SPEED, COOLANT, IAT, THROTTLE = "0x010C", "0x010D", "0x0105", "0x010F", "0x0111"
LOAD, MAP, TIMING, MAF, BATT = "0x0104", "0x010B", "0x010E", "0x0110", "0x0142"
OUTSIDE, FUEL, ODO, PEDAL, DTC = "0x0146", "0x012F", "0x01A6", "0x015A", "0x0400"
KNOCK, AF_LEARN, AF_CORR, O2_REAR, LEARNED_IGN = "0x2002", "0x2003", "0x2004", "0x200B", "0x2012"
CPC, VVT_R, VVT_L, OCV_R, OCV_L, LAMBDA, INJ = ("0x2016", "0x201E", "0x201F", "0x2020", "0x2021",
                                                "0x2023", "0x203E")
ROUGH = ("0x202D", "0x202E", "0x202F", "0x2030")          # the ECU's misfire counters, by cylinder
GEAR, STEER, BRAKE = "0x1005", "0x1006", "0x1007"
WFL, WFR, WRL, WRR, LATG, LONG, YAW = "0x1008", "0x1009", "0x100A", "0x100B", "0x100C", "0x100D", "0x100E"
ATF, TURBINE, TORQUE, TORQUE_REQ, CVT_RATIO = "0x1011", "0x1012", "0x1013", "0x1014", "0x1018"
FLOW, GRADE, ECON, ECON_LAST, POWER, TC_SLIP = "0x1020", "0x1023", "0x1024", "0x1025", "0x1026", "0x1027"
DOOR_OPEN, TRUNK, HOOD, OIL_DUE = "0x1204", "0x1214", "0x1215", "0x1F10"
SILENT = "0xE001"                    # the display's own: car computers silent now (CarBook.h)

# The car's computers, each by values that only its own frames carry (0x231 and 0x232; 0x253
# and 0x252; 0x334 and 0x331; 0x4B1; 0x705 and 0x491; 0x432; 0x002) and that the master
# neither asks for nor works out itself. "ignition": those that stop the moment it is switched
# off (all three within 60 ms); the others talk on for half a minute and more (Dec 2).
COMPUTERS = [
    {"label": "Engine", "metric_id": TORQUE, "metric_id_2": TORQUE_REQ, "metric_id_3": "0x1219", "ignition": True},
    {"label": "Gearbox", "metric_id": TURBINE, "metric_id_2": CVT_RATIO, "metric_id_3": ATF, "ignition": True},
    {"label": "Brakes", "metric_id": WFL, "metric_id_2": WRR, "metric_id_3": YAW},
    {"label": "Handbrake", "metric_id": "0x101C", "metric_id_2": "0x1205"},
    {"label": "Dash", "metric_id": FLOW, "metric_id_2": ODO},
    {"label": "Body", "metric_id": "0x1210", "metric_id_2": "0x1211", "metric_id_3": TRUNK},
    {"label": "Steering", "metric_id": "0x3027", "ignition": True},      # his own channel for the angle sensor
]

# ── limits for this engine and gearbox ─────────────────────────────────────────
COOL_WARN, COOL_CRIT = 103, 108      # normal 83-96 C, the fans at ~96
ATF_WARN, ATF_CRIT = 110, 120        # the CVT screen's own amber and red
SHIFT_RPM, REDLINE, TACH_MAX = 6200, 6500, 7000


def th(warn=None, crit=None, below=False, hyst=None, crit_text=None, color=False):
    t = {}
    for key, v in (("warning", warn), ("critical", crit)):
        if v is None: continue
        x = {"value": v, "hysteresis": hyst if hyst is not None else 3}
        if below: x["direction"] = "below"
        if color: x["color"] = "#FF9E00" if key == "warning" else "#FF2D16"
        if key == "critical" and crit_text: x["overlay_text"] = crit_text
        t[key] = x
    return t


def cell(mid, label, units, dec, mn, mx, thresholds=None, **kw):
    c = {"metric_id": mid, "label": label, "units": units, "decimals": dec, "min": mn, "max": mx}
    if thresholds: c["thresholds"] = thresholds
    c.update(kw)
    return copy.deepcopy(c)


C = {
    "coolant": cell(COOLANT, "COOLANT", "°C", 0, 40, 120, th(COOL_WARN, COOL_CRIT, crit_text="OVERHEAT")),
    "atf": cell(ATF, "CVTF", "°C", 0, 20, 130, th(ATF_WARN, ATF_CRIT)),
    "iat": cell(IAT, "IAT", "°C", 0, -20, 80, th(55, 65)),
    "batt": cell(BATT, "BATT", "V", 1, 10, 16, th(12.4, 11.8, below=True, hyst=0.2)),
    "outside": cell(OUTSIDE, "OUTSIDE", "°C", 0, -20, 50, th(3, None, below=True, hyst=1)),
    "fuel": cell(FUEL, "FUEL", "%", 0, 0, 100, th(15, 10, below=True)),
    "econ": cell(ECON, "THIS KM", "L/100", 1, 0, 30),
    "econ_last": cell(ECON_LAST, "LAST KM", "L/100", 1, 0, 30),
    "flow": cell(FLOW, "FLOW", "L/h", 1, 0, 30),
    "odo": cell(ODO, "ODOMETER", "km", 0, 0, 999999),
    "oil_due": cell(OIL_DUE, "OIL DUE", "km", 0, -1000, 15000, th(500, 0, below=True, hyst=50)),
    "codes": cell(DTC, "CODES", "", 0, 0, 8, th(1, None, hyst=0)),
    "knock": cell(KNOCK, "KNOCK", "°", 1, -8, 1, th(-2.0, -4.0, below=True, hyst=0.5)),
    "timing": cell(TIMING, "TIMING", "°", 0, -10, 50),
    "learned": cell(LEARNED_IGN, "LEARN IGN", "°", 1, -10, 10),
    "af_learn": cell(AF_LEARN, "A/F LEARN", "%", 1, -25, 25, th(-15, -20, below=True, hyst=1)),
    "af_corr": cell(AF_CORR, "A/F CORR", "%", 1, -25, 25),
    "lambda": cell(LAMBDA, "LAMBDA", "", 2, 0.7, 1.5),
    "load": cell(LOAD, "LOAD", "%", 0, 0, 100),
    "map": cell(MAP, "MAP", "kPa", 0, 0, 105),
    "maf": cell(MAF, "MAF", "g/s", 1, 0, 120),
    "vvt_r": cell(VVT_R, "AVCS R", "°", 0, -10, 60),
    "vvt_l": cell(VVT_L, "AVCS L", "°", 0, -10, 60),
    "ocv_r": cell(OCV_R, "OCV R", "%", 0, 0, 100),
    "ocv_l": cell(OCV_L, "OCV L", "%", 0, 0, 100),
    "inj": cell(INJ, "INJ PW", "ms", 2, 0, 20),
    "cpc": cell(CPC, "PURGE", "%", 0, 0, 100),
    "o2r": cell(O2_REAR, "REAR O2", "V", 2, 0, 1.1),
    "torque": cell(TORQUE, "TORQUE", "Nm", 0, -20, 220),
    "torque_req": cell(TORQUE_REQ, "REQUEST", "Nm", 0, -20, 240),
    "power": cell(POWER, "POWER", "kW", 0, -10, 120),
    "throttle": cell(THROTTLE, "THROTTLE", "%", 0, 0, 80),
    "pedal": cell(PEDAL, "PEDAL", "%", 0, 0, 45),
    "turbine": cell(TURBINE, "TURBINE", "rpm", 0, 0, 7000),
    "slip": cell(TC_SLIP, "TC SLIP", "rpm", 0, -500, 3000),
    "ratio": cell(CVT_RATIO, "RATIO", "", 2, 0.5, 3.6),
    "brake": cell(BRAKE, "BRAKE", "", 0, 0, 60),
    "latg": cell(LATG, "LAT G", "g", 2, -1.0, 1.0),
    "long": cell(LONG, "LON G", "g", 2, -1.0, 1.0),
    "steer": cell(STEER, "STEER", "°", 0, -540, 540),
    "yaw": cell(YAW, "YAW", "°/s", 0, -60, 60),
    "wheels": [cell(m, n, "km/h", 0, 0, 200) for m, n in ((WFL, "FL"), (WFR, "FR"), (WRL, "RL"), (WRR, "RR"))],
    # the display adds the ECU's counter up ("count"): the drive's misfires
    "misfire": [cell(m, "MISFIRE %d" % (i + 1), "", 0, 0, 30, th(1, 20, hyst=0.5), count=True) for i, m in enumerate(ROUGH)],
}


def cells(*names):
    out = []
    for n in names:
        v = C[n]
        out += copy.deepcopy(v if isinstance(v, list) else [v])
    return out


# ── rules (AutoScreen), each tuned on the car's drives ────────────────────────
RULE_KEYS = ("hold_ms", "show_when", "back_after_s", "back_now_when", "match", "max_s", "swipe")

# the car's own condition: the regular round
R_COOLANT_HOT = {"hold_ms": 3000, "max_s": 20, "back_after_s": 10,
                 "show_when": [{"metric_id": COOLANT, "op": ">=", "value": COOL_WARN}],
                 "back_now_when": [{"metric_id": COOLANT, "op": "<=", "value": 98}]}
R_CVT_HOT = {"hold_ms": 5000, "max_s": 20, "back_after_s": 10,
             "show_when": [{"metric_id": ATF, "op": ">=", "value": ATF_WARN}],
             "back_now_when": [{"metric_id": ATF, "op": "<=", "value": ATF_WARN - 6}]}
# A single misfire (the owner, 2026-12-23), at once: the ECU's counter off 0, which it is
# back at some seconds later. The screen shows the drive's total, so the cylinder still
# stands there then. One that misfires all the time has the display for 20 s, not for ever.
R_MISFIRE = {"match": "any", "hold_ms": 0, "max_s": 20, "back_after_s": 10,
             "show_when": [{"metric_id": m, "op": ">=", "value": 1} for m in ROUGH]}
KNOCK_HOLD_MS = 3200                 # three readings, 1.2 s apart
R_KNOCK = {"hold_ms": KNOCK_HOLD_MS, "max_s": 12, "back_after_s": 6,     # driving: not what idle repeats
           "show_when": [{"metric_id": KNOCK, "op": "<=", "value": -4.0},
                         {"metric_id": RPM, "op": ">=", "value": 1000}]}
R_FUEL_LOW = {"hold_ms": 10000, "max_s": 10, "back_after_s": 2,
              "show_when": [{"metric_id": FUEL, "op": "<=", "value": 12}]}
# One of the car's computers has stopped talking (P1718 is the gearbox's): half a minute of it,
# and a quarter after it talks again. The page says it all: its lamp's card stays away.
R_SILENT = {"hold_ms": 0, "max_s": 30, "back_after_s": 15,
            "show_when": [{"metric_id": SILENT, "op": ">=", "value": 1}]}
R_CHARGING = {"hold_ms": 10000, "max_s": 15, "back_after_s": 5,     # driving, not the first idle
              "show_when": [{"metric_id": BATT, "op": "<=", "value": 12.8},
                            {"metric_id": RPM, "op": ">=", "value": 1500}]}
R_REVERSE = {"hold_ms": 300, "back_after_s": 5, "swipe": False, "show_when": [{"gear": "R"}],
             "back_now_when": [{"gear": "P"}, {"metric_id": SPEED, "op": ">", "value": 10}]}
R_PARKED = {"match": "any", "hold_ms": 300, "max_s": 8, "back_after_s": 2, "swipe": False,
            "show_when": [{"gear": "P"}, {"metric_id": DOOR_OPEN, "op": "==", "value": 1},
                          {"metric_id": TRUNK, "op": "==", "value": 1}, {"metric_id": HOOD, "op": "==", "value": 1}],
            "back_now_when": [{"gear": "D"}, {"gear": "R"}, {"metric_id": SPEED, "op": ">", "value": 5}]}

# the road and the driving: the race round
R_SHARP_G = {"match": "any", "hold_ms": 250, "back_after_s": 5,     # cornering and braking: speeding up
             "show_when": [{"metric_id": LATG, "op": ">=", "value": 0.45},   # is the launch's (timers)
                           {"metric_id": LATG, "op": "<=", "value": -0.45},
                           {"metric_id": LONG, "op": "<=", "value": -0.45}]}
R_LAUNCH = {"hold_ms": 150, "back_after_s": 25,
            "show_when": [{"metric_id": SPEED, "op": "<", "value": 10},
                          {"metric_id": THROTTLE, "op": ">=", "value": 60}],
            "back_now_when": [{"gear": "P"}, {"gear": "R"}]}
R_STEEP = {"match": "any", "hold_ms": 3000, "max_s": 20, "back_after_s": 5,
           "show_when": [{"metric_id": GRADE, "op": ">=", "value": 10},
                         {"metric_id": GRADE, "op": "<=", "value": -10}]}
R_MANUAL = {"hold_ms": 300, "back_after_s": 3, "show_when": [{"gear": "M"}],
            "back_now_when": [{"gear": "P"}, {"gear": "R"}]}

# the rectangle on the console: worth a look only when standing in P
R_PARKED_INFO = {"hold_ms": 1000, "back_after_s": 1, "show_when": [{"gear": "P"}],
                 "back_now_when": [{"gear": "D"}, {"gear": "R"}, {"gear": "M"},
                                   {"metric_id": SPEED, "op": ">", "value": 3}]}


def screen(sid, typ, label=None, rule=None, **kw):
    s = {"id": sid, "type": typ}
    if label: s["label"] = label
    s.update(copy.deepcopy(kw))
    if rule: s.update(copy.deepcopy(rule))
    return s


def quad(sid, label, cs, rule=None, **kw):
    return screen(sid, "quad", label, rule, cells=copy.deepcopy(cs), **kw)


# ── lamps and the watchdog ────────────────────────────────────────────────────
KNOCK_LAMP = {"metric_id": KNOCK, "threshold": -4.0, "hysteresis": 0.5, "engine": True,
              "debounce_ms": KNOCK_HOLD_MS, "hold_ms": 5000}
L_ICE = {"enabled": True, "metric_id": OUTSIDE, "rule": "below", "threshold": 3, "hysteresis": 1,
         "tone": "blue", "icon": "warn", "title": "ICE RISK", "detail": "ROADS MAY BE ICY", "units": "°C",
         "popup": "once", "popup_secs": 6, "debounce_ms": 10000}
L_CVT_HOT = {"enabled": True, "metric_id": ATF, "rule": "above", "threshold": 115, "hysteresis": 5,
             "tone": "red", "icon": "warn", "title": "CVT HOT", "detail": "EASE OFF, LET IT COOL", "units": "°C",
             "debounce_ms": 3000}
L_VOLT_HIGH = {"enabled": True, "metric_id": BATT, "rule": "above", "threshold": 15.2, "hysteresis": 0.3,
               "engine": True, "tone": "red", "icon": "battery", "title": "VOLTAGE HIGH",
               "detail": "CHARGING SYSTEM FAULT", "units": "V", "decimals": 1, "popup": "once",
               "debounce_ms": 5000}
L_SHIFT = {"enabled": True, "metric_id": RPM, "rule": "above", "threshold": SHIFT_RPM, "hysteresis": 150,
           "engine": True, "tone": "amber", "icon": "warn", "title": "SHIFT", "units": "rpm", "popup": "off"}
L_OVERREV = {"enabled": True, "metric_id": RPM, "rule": "above", "threshold": REDLINE, "hysteresis": 150,
             "engine": True, "tone": "red", "icon": "warn", "title": "OVER-REV", "units": "rpm", "popup": "off",
             "critical": True}
CHARGING = {"threshold": 12.6, "hysteresis": 0.3, "debounce_ms": 20000}   # not the first minute's 12.9 V
COOLANT_HOT = {"threshold": COOL_CRIT, "hysteresis": 3}
NO_SOURCE = {"oil": False, "cruise": False}       # no oil pressure or cruise signal on this car
ALL_BUILTIN = ("mil", "codes", "silent", "service", "oil", "charging", "coolant_hot", "coolant_cold", "seatbelt",
               "door", "parking_brake", "low_fuel", "knock", "high_beam", "lights", "cruise",
               "turn_left", "turn_right")

W_COOLANT = {"metric_id": COOLANT, "label": "COOLANT", "units": "°C", "decimals": 0,
             "warning": {"value": COOL_WARN, "hysteresis": 3, "color": "#FF9E00"},
             "critical": {"value": COOL_CRIT, "hysteresis": 3, "color": "#FF2D16", "overlay_text": "OVERHEAT"}}
W_ATF = {"metric_id": ATF, "label": "CVTF", "units": "°C", "decimals": 0,
         "warning": {"value": ATF_WARN, "hysteresis": 3, "color": "#FF9E00"},
         "critical": {"value": ATF_CRIT, "hysteresis": 3, "color": "#FF2D16", "overlay_text": "CVT HOT"}}


def write(path, doc):
    with open(os.path.join(ROOT, path), "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, indent=1, ensure_ascii=False)
        f.write("\n")
    print(path, len(doc["screens"]), "screens")


def keep(path):
    return json.load(open(os.path.join(ROOT, path), encoding="utf-8"))


def found(doc, typ):
    return copy.deepcopy(next(s for s in doc["screens"] if s["type"] == typ))


def bare(s):
    for k in RULE_KEYS: s.pop(k, None)
    return s


def round_dash(label, shift=None, lamps=True, ghost=True, rule=None):
    d = {"id": "dash", "type": "dash", "label": label,
         "tach": {"metric_id": RPM, "label": "RPM", "max": TACH_MAX, "redline": REDLINE},
         "speed": {"metric_id": SPEED, "units": "km/h", "max": 240},
         "gear": {"metric_id": GEAR},
         "fuel": {"metric_id": FUEL, "units": "%",
                  "thresholds": {"warning": {"value": 12, "hysteresis": 3, "direction": "below"}}},
         "temp": {"metric_id": COOLANT, "min": 40, "max": 120,
                  "thresholds": {"warning": {"value": COOL_WARN, "hysteresis": 3},
                                 "critical": {"value": COOL_CRIT, "hysteresis": 3}}},
         "lamps": lamps, "ghost_lamps": ghost}
    d["shift_light"] = shift if shift else False      # the regular round leaves the shifting to the race one
    if rule: d.update(copy.deepcopy(rule))
    return d


def arc(sid, label, c, rule=None, value_font=48):
    s = screen(sid, "arc_gauge", label, rule, dial_face=False, texture="gt_dial", metric_id=c["metric_id"],
               units=c["units"], decimals=c["decimals"], min=c["min"], max=c["max"], value_font=value_font,
               arc={"start_angle": 135, "end_angle": 45, "width": 14, "color": "#00E5FF", "bg_color": "#15171B",
                    "rounded": False})
    if "thresholds" in c:
        s["thresholds"] = copy.deepcopy(c["thresholds"])
        for k, col in (("warning", "#FF9E00"), ("critical", "#FF2D16")):
            if k in s["thresholds"]: s["thresholds"][k]["color"] = col
    return s


def tach(sid="rpm", rule=None):
    return screen(sid, "meter_gauge", "RPM", rule, dial_face=False, texture="gt_dial", metric_id=RPM,
                  units="rpm", decimals=0, min=0, max=TACH_MAX, major_tick_every=1000, tick_label_div=1000,
                  value_font=40, arc={"start_angle": 135, "end_angle": 45, "color": "#FF2D16"},
                  thresholds={"warning": {"value": SHIFT_RPM, "hysteresis": 150, "color": "#FF9E00"},
                              "critical": {"value": REDLINE, "hysteresis": 150, "color": "#FF2D16",
                                           "overlay_text": "OVER-REV"}})


GT = {"dial_face": False, "texture": "gt"}


def health(*types):
    """The pages about the car's health (HealthViews.h), in the owner's car."""
    kinds = {
        "engine_map": screen("map", "engine_map", "ENGINE MAP", load_metric=TORQUE, load_step=30),
        "battery": screen("battery", "battery", "BATTERY"),
        "fuel_test": screen("tanks", "fuel_test", "FUEL TEST", fill_pct=12),
        "inspection": screen("inspection", "inspection", "INSPECTION CHECK"),
        "computers": screen("computers", "computers", "COMPUTERS", computers=COMPUTERS),
    }
    return [kinds[t] for t in types]


# ══════════════════════════════ regular round ══════════════════════════════════
old = keep("screens/screen1-round/layouts/daily.json")
rev = bare(found(old, "park")); rev.update(copy.deepcopy(R_REVERSE))
parked = bare(found(old, "car")); parked.update(copy.deepcopy(R_PARKED))
regular = {
    "_doc": "REGULAR round for the 2010 Legacy BM 2.0 CVT - in the driver's sight beside the race round; "
            "the car's own health. Home: the dash (speed, gear, RPM, fuel, coolant). Swipe: coolant (big), "
            "vitals (coolant, CVT fluid, battery, intake air), fuel (this km, last km, level, flow), the CVT, "
            "engine (knock, timing, A/F learning, load), trip (odometer, oil change due, outside, trouble "
            "codes), diagnostics. By itself, only for the car's own condition: coolant at 103 C (held 3 s), "
            "the CVT with its fluid at 110 C (held 5 s), the drive's misfires by cylinder on a single one "
            "(and 10 s after it), the engine figures when the ECU has pulled 4 deg of timing for three readings above 1000 rpm, "
            "the fuel at 12 % (10 s, once), the vitals when the battery reads 12.8 V or less above 1500 rpm "
            "for 10 s, the car's computers when one stops talking (which one, and for how long; 30 s of it, and "
            "15 s after it talks again); and the car with its path in R, the car from above in P or with a door open. The "
            "only one of the three that pops a card: the car's lamps, the watchdog's coolant (103 / 108) and "
            "CVT fluid (110 / 120), ICE RISK, VOLTAGE HIGH. No network block.",
    "version": 7,
    "global": old["global"],
    "screens": [
        round_dash("DASH", ghost=False),
        arc("coolant", "COOLANT", C["coolant"], R_COOLANT_HOT),
        quad("vitals", "VITALS", cells("coolant", "atf", "batt", "iat"), R_CHARGING, **GT),
        quad("fuel", "FUEL", cells("econ", "econ_last", "fuel", "flow"), R_FUEL_LOW, **GT),
        screen("cvt", "cvt", "CVT", R_CVT_HOT),
        quad("engine", "ENGINE", cells("knock", "timing", "af_learn", "load"), R_KNOCK, **GT),
        screen("trip", "text_list", "TRIP", rows=[dict(C["odo"], label="ODO")] + cells("oil_due", "outside", "codes"),
               **GT),
        quad("rough", "MISFIRES", cells("misfire"), dict(R_MISFIRE, swipe=False), **GT),
        dict(health("computers")[0], show_telltales=False, swipe=False, **copy.deepcopy(R_SILENT)),
        rev, parked,
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "peek",
                 "peek_secs": 6, "popups": True,
                 "lamps": dict(NO_SOURCE, **{
                     "seatbelt": {"popup": "repeat", "popup_speed": 10, "blink_speed": 10},
                     "charging": CHARGING, "coolant_hot": COOLANT_HOT,
                     "knock": dict(KNOCK_LAMP, popup="off"),
                     "custom_1": L_ICE, "custom_2": dict(L_CVT_HOT, popup="off"), "custom_3": L_VOLT_HIGH})},
    "watchdog": {"enabled": True, "show_popup": True, "items": [W_COOLANT, W_ATF]},
}
write("screens/screen1-round/layouts/daily.json", regular)

# ══════════════════════════════ race round ═════════════════════════════════════
old = keep("screens/screen1-round/layouts/race.json")
race_round = {
    "_doc": "RACE round for the 2010 Legacy BM 2.0 CVT - in the driver's sight beside the regular round; the "
            "road and the driving. Home: the RPM tach (to 7000, amber at 6200, OVER-REV at 6500). Swipe: the "
            "G-meter, the timers, the race dash (speed, gear with the manual gate's arrows, shift light "
            "4700-6200), power (torque, power, throttle, brake), the four wheels, attitude, the CVT, "
            "diagnostics. By itself, only for the road and the driving: the G-meter on sharp G (0.45 g "
            "across or braking, held 0.25 s - this car's everyday driving stays under 0.45 and 0.25), the "
            "timers at a launch (the throttle 60 % open under 10 km/h), the attitude indicator on a steep "
            "road (10 % held 3 s), the race dash in the manual gate (stays while M is used). SHIFT and OVER-REV light under whatever screen is up; the car's "
            "lamps and cards are the regular round's. Its AP: Telemetry-Gauge-Race.",
    "version": 7,
    "global": old["global"],
    "network": old.get("network", {"ap_ssid": "Telemetry-Gauge-Race"}),
    "screens": [
        tach(),
        screen("gmeter", "gmeter", "G", R_SHARP_G, max_g=0.8),
        screen("perf", "perf", "TIMERS", R_LAUNCH),
        round_dash("RACE", shift={"rpm": SHIFT_RPM, "start": 4700}, ghost=False, rule=R_MANUAL),
        quad("power", "POWER", cells("torque", "power", "throttle", "brake"), **GT),
        quad("wheels", "WHEELS", cells("wheels"), **GT),
        screen("horizon", "horizon", "ATTITUDE", R_STEEP, range=20),
        screen("cvt", "cvt", "CVT"),
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "always",
                 "popups": False,
                 "lamps": dict({k: False for k in ALL_BUILTIN}, custom_1=L_SHIFT, custom_2=L_OVERREV)},
    "watchdog": {"enabled": False},
}
write("screens/screen1-round/layouts/race.json", race_round)

# ══════════════════════════════ rectangle: race (the console) ══════════════════
old = keep("screens/screen2-cluster/layouts/race.json")
rd = copy.deepcopy(old["screens"][0])
rd["left"] = cells("coolant", "atf", "iat", "batt")
rd["right"] = cells("knock", "torque") + [dict(cells("throttle")[0], bar=True), dict(cells("brake")[0], bar=True)]
rd["shift_bar"].update({"start": 4200, "rpm": SHIFT_RPM, "redline": REDLINE})
rd["rpm_strip"].update({"max": TACH_MAX, "redline": REDLINE})
info = quad("info", "CAR INFO", cells("econ", "econ_last", "flow", "fuel", "odo", "oil_due", "outside", "codes"),
            R_PARKED_INFO)
race_rect = {
    "_doc": "RACE rectangle (480x272) for the 2010 Legacy BM 2.0 CVT - on the centre console, out of the "
            "driver's sight beside the two round screens, which carry every alert: the rest of the "
            "information, to swipe through when stopped or for a passenger. The track dash (speed, RPM, gear; "
            "coolant, CVT fluid, IAT, battery; knock, torque, throttle, brake), car info (consumption this km "
            "and last, flow, fuel, odometer, oil change due, outside, trouble codes), the engine map (fuel "
            "correction by revs and torque; a tap turns to the timing pulled for knock and to the misfires), the "
            "battery (current in and out since the start, what the last stop cost), the fuel test (this tank "
            "against the ones before), the inspection check (the car's self-tests), the car's computers (which "
            "talk, and which have been silent), vitals as bars, engine "
            "(knock, timing, learned timing, A/F learning and correction, lambda, load, MAP), AVCS and fuel "
            "(both intake cams and their valves, injector pulse, purge, rear O2, MAF), powertrain (torque made "
            "and asked, power, throttle, pedal, turbine speed, converter slip, ratio), chassis (the four wheels, "
            "G both ways, steering, yaw), the drive's misfires by cylinder, driver inputs over 30 s, the CVT, attitude, "
            "G-meter, timers, diagnostics. Its one rule: car info while the car stands in P (it is safe to look "
            "then), the track dash back on driving off. Never a card; the lamps light on its strip.",
    "version": 7,
    "global": old["global"],
    "network": old.get("network", {"ap_ssid": "Telemetry-Dash-Race"}),
    "screens": [
        rd,
        info,
    ] + health("engine_map", "battery", "fuel_test", "inspection", "computers") + [
        screen("vitals", "bars", "VITALS", rows=cells("coolant", "atf", "iat", "batt", "fuel", "outside")),
        quad("engine", "ENGINE", cells("knock", "timing", "learned", "af_learn", "af_corr", "lambda", "load", "map")),
        quad("avcs", "AVCS & FUEL", cells("vvt_r", "vvt_l", "ocv_r", "ocv_l", "inj", "cpc", "o2r", "maf")),
        quad("powertrain", "POWERTRAIN",
             cells("torque", "torque_req", "power", "throttle", "pedal", "turbine", "slip", "ratio")),
        quad("chassis", "CHASSIS", cells("wheels", "latg", "long", "steer", "yaw")),
        screen("rough", "bars", "MISFIRES THIS DRIVE, BY CYLINDER", rows=cells("misfire")),
        screen("inputs", "chart", "DRIVER INPUTS", min=0, max=80, points=120, sample_ms=250,
               series=[{"metric_id": THROTTLE, "label": "THROTTLE", "units": "%", "decimals": 0, "color": "#69F0AE"},
                       {"metric_id": PEDAL, "label": "PEDAL", "units": "%", "decimals": 0, "color": "#00E5FF"},
                       {"metric_id": BRAKE, "label": "BRAKE", "units": "", "decimals": 0, "color": "#FF2D16"}]),
        screen("cvt", "cvt", "CVT"),
        screen("horizon", "horizon", "ATTITUDE", range=20),
        screen("gmeter", "gmeter", "G-METER", max_g=0.8),
        screen("perf", "perf", "TIMERS"),
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "always",
                 "popups": False,
                 "lamps": dict(NO_SOURCE, **{"charging": CHARGING, "coolant_hot": COOLANT_HOT,
                                             "knock": KNOCK_LAMP, "custom_1": L_CVT_HOT,
                                             "custom_2": dict(L_VOLT_HIGH, popup="off")})},
    "watchdog": {"enabled": False},
}
write("screens/screen2-cluster/layouts/race.json", race_rect)

# ══════════════════════════════ rectangle: daily (on its own) ══════════════════
old = keep("screens/screen2-cluster/layouts/daily.json")
rd = copy.deepcopy(old["screens"][0])
rd["left"] = cells("coolant", "atf", "outside", "batt")
rd["right"] = cells("econ", "econ_last", "knock") + [dict(cells("fuel")[0], bar=True)]
rd["shift_bar"].update({"rpm": SHIFT_RPM, "redline": REDLINE})
rd["rpm_strip"].update({"max": TACH_MAX, "redline": REDLINE})
dash = bare(found(old, "dash"))
dash["tach"].update({"max": TACH_MAX, "redline": REDLINE})
dash["temp"] = round_dash("x")["temp"]
dash["info"] = cells("batt", "atf", "outside", "econ")
for c in dash["info"]: c.pop("thresholds", None)
rev = bare(found(old, "park")); rev.update(copy.deepcopy(R_REVERSE))
parked = bare(found(old, "car")); parked.update(copy.deepcopy(R_PARKED))
daily_rect = {
    "_doc": "DAILY (480x272) for the 2010 Legacy BM 2.0 CVT, for a rectangle on its own (in the owner's car "
            "the rectangle runs race.json beside two round screens). Swipe: the BM's digital dash (coolant, "
            "CVT fluid, outside, battery; this km and the last, knock, fuel), the analog dash, economy and "
            "trip, engine, the CVT, attitude, G-meter, timers, the engine map, the battery, the fuel test, the "
            "inspection check, the car's computers, diagnostics. By themselves: the car's computers when one "
            "stops talking, the CVT screen in "
            "the manual gate or with its fluid at 110 C, the engine figures on knock, the drive's misfires by "
            "cylinder on a single one (not in the swipe order), the attitude on a 10 % road, the car with its path in R, "
            "the car from above in P or with a door open. Cards: the car's lamps, ICE RISK, CVT HOT, VOLTAGE "
            "HIGH, the watchdog's coolant and CVT fluid.",
    "version": 7,
    "global": old["global"],
    "screens": [
        rd,
        dash,
        quad("economy", "ECONOMY & TRIP", cells("econ", "econ_last", "flow", "fuel", "odo", "oil_due",
                                                "outside", "codes")),
        quad("engine", "ENGINE", cells("knock", "timing", "learned", "af_learn", "af_corr", "lambda", "load",
                                       "iat"), R_KNOCK),
        screen("cvt", "cvt", "CVT", dict(R_MANUAL, match="any", back_after_s=5,
                                         show_when=[{"gear": "M"},
                                                    {"metric_id": ATF, "op": ">=", "value": ATF_WARN}])),
        screen("horizon", "horizon", "ATTITUDE", R_STEEP, range=20),
        screen("gmeter", "gmeter", "G-METER", max_g=0.8),
        screen("perf", "perf", "TIMERS"),
    ] + health("engine_map", "battery", "fuel_test", "inspection") + [
        dict(health("computers")[0], show_telltales=False, **copy.deepcopy(R_SILENT)),
        screen("rough", "bars", "MISFIRES THIS DRIVE, BY CYLINDER", dict(R_MISFIRE, swipe=False), rows=cells("misfire", "knock", "lambda")),
        rev, parked,
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "always",
                 "popups": True,
                 "lamps": dict(NO_SOURCE, **{
                     "seatbelt": {"popup": "repeat", "popup_speed": 10, "blink_speed": 10},
                     "charging": CHARGING, "coolant_hot": COOLANT_HOT, "knock": dict(KNOCK_LAMP, popup="off"),
                     "custom_1": L_ICE, "custom_2": dict(L_CVT_HOT, popup="once", popup_secs=10),
                     "custom_3": L_VOLT_HIGH})},
    "watchdog": {"enabled": True, "show_popup": True, "items": [W_COOLANT, W_ATF]},
}
write("screens/screen2-cluster/layouts/daily.json", daily_rect)


# ══════════════════════════════ the generic fork ═══════════════════════════════
# vehicles/generic/layouts/: one display of each board for any car with CAN OBD-II.
# Only what every such car's master can publish - standard OBD-II PIDs (those the
# car supports) and what the master derives from them - and no limit a car type
# would set: no redline or shift light (a diesel's is half a petrol's), coolant
# hot at 105 C. Nothing here reads the owner's layouts above: its own globals.
OIL_TEMP, FUEL_RATE, BARO, STFT1, LTFT1 = "0x015C", "0x015E", "0x0133", "0x0106", "0x0107"
CMD_LAMBDA, CAT1, BOOST, MIL = "0x0144", "0x013C", "0x1001", "0x0101"
G_COOL_WARN, G_COOL_CRIT = 105, 112
G = {
    "coolant": cell(COOLANT, "COOLANT", "°C", 0, 40, 130, th(G_COOL_WARN, G_COOL_CRIT, crit_text="OVERHEAT")),
    "oil": cell(OIL_TEMP, "OIL", "°C", 0, 40, 150, th(130, 140)),
    "iat": cell(IAT, "IAT", "°C", 0, -20, 80, th(60, 70)),
    "batt": cell(BATT, "BATT", "V", 1, 10, 16, th(12.0, 11.5, below=True, hyst=0.2)),
    "load": cell(LOAD, "LOAD", "%", 0, 0, 100),
    "timing": cell(TIMING, "TIMING", "°", 0, -10, 50),
    "stft": cell(STFT1, "STFT", "%", 1, -25, 25),
    "ltft": cell(LTFT1, "LTFT", "%", 1, -25, 25, th(-15, -20, below=True, hyst=1)),
    "maf": cell(MAF, "MAF", "g/s", 1, 0, 300),
    "map": cell(MAP, "MAP", "kPa", 0, 0, 255),
    "boost": cell(BOOST, "BOOST", "bar", 2, -1.0, 2.0),
    "lambda": cell(CMD_LAMBDA, "LAMBDA", "", 2, 0.7, 1.5),
    "throttle": cell(THROTTLE, "THROTTLE", "%", 0, 0, 100),
    "fuel": cell(FUEL, "FUEL", "%", 0, 0, 100, th(15, 10, below=True)),
    "rate": cell(FUEL_RATE, "FUEL RATE", "L/h", 1, 0, 40),
    "outside": cell(OUTSIDE, "OUTSIDE", "°C", 0, -20, 50, th(3, None, below=True, hyst=1)),
    "baro": cell(BARO, "BARO", "kPa", 0, 60, 110),
    "odo": cell(ODO, "ODO", "km", 0, 0, 999999),
    "oil_due": cell(OIL_DUE, "OIL DUE", "km", 0, -1000, 30000, th(500, 0, below=True, hyst=50)),
    "codes": cell(DTC, "CODES", "", 0, 0, 8, th(1, None, hyst=0)),
    "cat": cell(CAT1, "CAT", "°C", 0, 0, 1000, th(850, 950)),
}


def gcells(*names):
    return [copy.deepcopy(G[n]) for n in names]


GR_COOLANT_HOT = {"hold_ms": 3000, "max_s": 20, "back_after_s": 10,
                  "show_when": [{"metric_id": COOLANT, "op": ">=", "value": G_COOL_WARN}],
                  "back_now_when": [{"metric_id": COOLANT, "op": "<=", "value": G_COOL_WARN - 6}]}
GR_FUEL_LOW = {"hold_ms": 10000, "max_s": 10, "back_after_s": 2,
               "show_when": [{"metric_id": FUEL, "op": "<=", "value": 10}]}
GR_CHARGING = {"hold_ms": 10000, "max_s": 15, "back_after_s": 5,
               "show_when": [{"metric_id": BATT, "op": "<=", "value": 12.8},
                             {"metric_id": RPM, "op": ">=", "value": 1500}]}
G_NO_SOURCE = {"oil": False, "cruise": False, "knock": False}   # no OBD-II PID for these
G_WATCH = {"metric_id": COOLANT, "label": "COOLANT", "units": "°C", "decimals": 0,
           "warning": {"value": G_COOL_WARN, "hysteresis": 3, "color": "#FF9E00"},
           "critical": {"value": G_COOL_CRIT, "hysteresis": 3, "color": "#FF2D16", "overlay_text": "OVERHEAT"}}
G_ROUND_GLOBAL = {"smoothing_alpha": 0.35, "lerp_speed": 0.18, "stale_timeout_ms": 1500, "swipe_anim": "over",
                  "swipe_easing": "ease_out", "swipe_anim_ms": 240, "gauge_alarm_colors": True,
                  "alert_ack_ms": 30000, "button_gpio": 9, "button_discovery": True,
                  "day_bg": "#101418", "night_bg": "#000000"}
G_CLUSTER_GLOBAL = {"smoothing_alpha": 0.5, "lerp_speed": 0.3, "stale_timeout_ms": 1500, "swipe_anim": "over",
                    "swipe_easing": "ease_out", "swipe_anim_ms": 180, "alert_ack_ms": 30000,
                    "gauge_alarm_colors": True, "color_gain_r": 1.0, "color_gain_g": 1.0, "color_gain_b": 1.0,
                    "bgr_order": False, "button_gpio": 0, "button_discovery": True, "day_bg": "#101418",
                    "night_bg": "#000000", "theme_day": "motec", "theme_night": "night", "units_speed": "kmh",
                    "units_temp": "c", "units_pressure": "bar"}
G_TACH = 8000


def generic_dash(label):
    return {"id": "dash", "type": "dash", "label": label,
            "tach": {"metric_id": RPM, "label": "RPM", "max": G_TACH, "redline": G_TACH},
            "speed": {"metric_id": SPEED, "units": "km/h", "max": 260},
            "gear": {"metric_id": GEAR},
            "fuel": {"metric_id": FUEL, "units": "%",
                     "thresholds": {"warning": {"value": 10, "hysteresis": 3, "direction": "below"}}},
            "temp": {"metric_id": COOLANT, "min": 40, "max": 130,
                     "thresholds": {"warning": {"value": G_COOL_WARN, "hysteresis": 3},
                                    "critical": {"value": G_COOL_CRIT, "hysteresis": 3}}},
            "lamps": True, "ghost_lamps": False, "shift_light": False}


os.makedirs(os.path.join(ROOT, "vehicles", "generic", "layouts"), exist_ok=True)
generic_round = {
    "_doc": "GENERIC round (240x240) for any car with CAN OBD-II (vehicles/generic): one display that shows "
            "what every such car's master can give - standard OBD-II PIDs, where the car supports them. Home: "
            "the dash (speed, RPM, fuel, coolant). Swipe: coolant (big), vitals (coolant, oil, battery, intake "
            "air), engine (load, timing, the bank 1 fuel trims), air (throttle, MAP, MAF, boost), fuel (level, "
            "rate, outside, trouble codes), the timers, trip (odometer, oil change due, outside, codes), the "
            "inspection check (the car's self-tests), diagnostics. By itself: the coolant gauge at 105 C (held 3 s), the vitals when the battery reads "
            "12.8 V or less above 1500 rpm for 10 s, the fuel at 10 % (10 s, once). No redline or shift light - "
            "set them in the Gauge Studio for the car.",
    "version": 7,
    "global": G_ROUND_GLOBAL,
    "screens": [
        generic_dash("DASH"),
        arc("coolant", "COOLANT", G["coolant"], GR_COOLANT_HOT),
        quad("vitals", "VITALS", gcells("coolant", "oil", "batt", "iat"), GR_CHARGING, **GT),
        quad("engine", "ENGINE", gcells("load", "timing", "stft", "ltft"), **GT),
        quad("air", "AIR", gcells("throttle", "map", "maf", "boost"), **GT),
        quad("fuel", "FUEL", gcells("fuel", "rate", "outside", "codes"), GR_FUEL_LOW, **GT),
        screen("perf", "perf", "TIMERS"),
        screen("trip", "text_list", "TRIP", rows=gcells("odo", "oil_due", "outside", "codes"), **GT),
        screen("inspection", "inspection", "INSPECTION"),
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "peek",
                 "peek_secs": 6, "popups": True,
                 "lamps": dict(G_NO_SOURCE, **{"charging": CHARGING, "custom_1": L_ICE,
                                               "custom_2": L_VOLT_HIGH})},
    "watchdog": {"enabled": True, "show_popup": True, "items": [G_WATCH]},
}
write("vehicles/generic/layouts/round.json", generic_round)

grd = {"id": "race_dash", "type": "race_dash", "label": "DASH",
       "shift_bar": {"enabled": False, "metric_id": RPM, "segments": 15, "start": 5000, "rpm": 6000,
                     "redline": G_TACH, "flash_hz": 10, "style": "mirror"},
       "rpm_strip": {"enabled": True, "metric_id": RPM, "min": 0, "max": G_TACH, "redline": G_TACH,
                     "tick_label_div": 1000, "units": "(x1000)"},
       "hero": {"metric_id": SPEED, "units": "km/h", "decimals": 0, "min": 0, "max": 260, "value_font": 96},
       "gear": {"enabled": True, "metric_id": GEAR, "label": "GEAR"},
       "sub_hero": {"enabled": True, "metric_id": RPM, "units": "RPM", "decimals": 0},
       "left": gcells("coolant", "oil", "iat", "batt"),
       "right": gcells("load", "timing") + [dict(gcells("throttle")[0], bar=True), dict(gcells("fuel")[0], bar=True)]}
generic_cluster = {
    "_doc": "GENERIC rectangle (480x272) for any car with CAN OBD-II (vehicles/generic): standard OBD-II PIDs "
            "only, where the car supports them. Swipe: the dash (speed, RPM; coolant, oil, intake air, battery; "
            "load, timing, throttle, fuel), engine (load, timing, fuel trims, MAF, MAP, boost, lambda), vitals as "
            "bars, trip (fuel level and rate, outside, barometer, odometer, oil change due, codes, catalyst), "
            "inputs over 30 s, the timers, the engine map (the long-term fuel trim by revs and load), the fuel "
            "test (this tank against the ones before), the inspection check (the car's self-tests), "
            "diagnostics. By itself: the vitals at 105 C coolant (held 3 s), the "
            "trip at 10 % fuel; a battery not charging lights the strip's lamp. No redline or shift light - set them in the "
            "Gauge Studio for the car.",
    "version": 7,
    "global": G_CLUSTER_GLOBAL,
    "screens": [
        grd,
        quad("engine", "ENGINE", gcells("load", "timing", "stft", "ltft", "maf", "map", "boost", "lambda")),
        screen("vitals", "bars", "VITALS", GR_COOLANT_HOT, rows=gcells("coolant", "oil", "iat", "batt", "fuel",
                                                                        "outside")),
        quad("trip", "TRIP", gcells("fuel", "rate", "outside", "baro", "odo", "oil_due", "codes", "cat"),
             GR_FUEL_LOW),
        screen("inputs", "chart", "INPUTS", min=0, max=100, points=120, sample_ms=250,
               series=[{"metric_id": THROTTLE, "label": "THROTTLE", "units": "%", "decimals": 0, "color": "#69F0AE"},
                       {"metric_id": LOAD, "label": "LOAD", "units": "%", "decimals": 0, "color": "#00E5FF"}]),
        screen("perf", "perf", "TIMERS"),
        screen("map", "engine_map", "ENGINE MAP", load_metric=LOAD, load_step=15),      # no torque in OBD-II's Nm
        screen("tanks", "fuel_test", "FUEL TEST", fill_pct=12),
        screen("inspection", "inspection", "INSPECTION CHECK"),
        screen("diag", "diag"),
    ],
    "warnings": {"enabled": True, "strip": True, "strip_position": "bottom", "strip_mode": "always",
                 "popups": True,
                 "lamps": dict(G_NO_SOURCE, **{"charging": CHARGING, "custom_1": L_ICE,
                                               "custom_2": L_VOLT_HIGH})},
    "watchdog": {"enabled": True, "show_popup": True, "items": [G_WATCH]},
}
write("vehicles/generic/layouts/cluster.json", generic_cluster)
