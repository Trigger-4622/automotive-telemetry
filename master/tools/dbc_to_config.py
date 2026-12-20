#!/usr/bin/env python3
"""Turn a DBC file - a car's CAN map - into signals for the master's settings.

opendbc (github.com/commaai/opendbc) and others publish DBC files for
hundreds of cars: which identifier carries what, at which bits, at what
scale. The master can read any of it without learning it first:

    python master/tools/dbc_to_config.py car.dbc
        # lists what it maps; writes car.signals.json - {"signals": [...]}
    python master/tools/dbc_to_config.py car.dbc --base settings.json -o merged.json
        # into your master's own settings (portal: Settings > Advanced >
        # Configuration JSON > Download), keeping what it has learned
    python master/tools/dbc_to_config.py car.dbc --map "ENGINE_DATA.RPM=RPM" --custom
        # map a signal by hand; put what is left on Custom 1-16
    python master/tools/dbc_to_config.py car.dbc --list
        # the signals and what each would become, nothing written

Upload the result with the portal's Settings > Advanced > Configuration JSON
> Upload, then Save. The page takes the file's keys into the settings it has:
a file of signals alone replaces the master's whole signal list (what it has
learned included), which is what --base is for.

What a DBC signal becomes:
- Matched by its name (and its message's, for "Wheel_Speeds.FL"-style maps)
  to one of the master's values (MasterPacket.h); --map NAME=METRIC first.
  Each value is taken once: the first match in the file.
- Its unit converted to the master's: mph and m/s to km/h, Fahrenheit to
  Celsius, m/s2 to g, radians to degrees, miles to km. A seat belt that says
  "latched" is turned round (the master's is "unfastened").
- Engine speed, road speed and coolant - which every OBD-II car reports - go
  in as candidates (mode 2) that the master checks against the engine
  computer's own answers before using them, as it does what it learns: a DBC
  for another model year cannot slip a wrong field in. --trust makes them
  published at once (mode 1), like everything else.
- A lever or gear with a value table (VAL_) whose texts are P R N D S L M B
  gets a table of letters (the lever's value is its letter); a numbered gear
  the numbers.
- Left out, and listed: multiplexed signals (the master has no multiplexer),
  fields wider than 32 bits, values the master has no place for (unless
  --custom), more than the master's 96 signals, and - with --base - any that
  would take a value or bits a signal already holds there.

Bit numbering is the master's own: Intel (@1) start = the least significant
bit, Motorola (@0) start = the most significant, both as byte * 8 + bit -
the same as DBC's. 29-bit identifiers (bit 31 of a DBC id) are "ext".
"""
import argparse
import json
import math
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACKET_H = os.path.join(ROOT, "master", "include", "MasterPacket.h")
CONFIG_H = os.path.join(ROOT, "master", "src", "MasterConfig.h")

SIG_ON, SIG_AUTO = 1, 2
NAME_LEN = 15                          # RtSignal::name is 16 bytes
# Values every OBD-II car answers: their signals are checked against the ECU.
VERIFIABLE = ("RPM", "SPEED", "COOLANT_TEMP")

# Signal name patterns (lower case, matched against "message.signal") and the
# master's value each one is. Order matters: the first rule that matches wins.
WHEEL = r"(wheel_?speeds?|whl_?spd|wheelspeed)"
RULES = [
    (r"(^|\.)(engine_?rpm|eng_?rpm|rpm|engine_?speed|enginespeed)$", "RPM"),
    (WHEEL + r"[^.]*\.(wheel_?speed_?|whl_?spd_?|ws_?)?fl$", "WHEEL_FL"),
    (WHEEL + r"[^.]*\.(wheel_?speed_?|whl_?spd_?|ws_?)?fr$", "WHEEL_FR"),
    (WHEEL + r"[^.]*\.(wheel_?speed_?|whl_?spd_?|ws_?)?rl$", "WHEEL_RL"),
    (WHEEL + r"[^.]*\.(wheel_?speed_?|whl_?spd_?|ws_?)?rr$", "WHEEL_RR"),
    (r"(^|\.)(wheel_?speed|whl_?spd)_?fl$", "WHEEL_FL"),
    (r"(^|\.)(wheel_?speed|whl_?spd)_?fr$", "WHEEL_FR"),
    (r"(^|\.)(wheel_?speed|whl_?spd)_?rl$", "WHEEL_RL"),
    (r"(^|\.)(wheel_?speed|whl_?spd)_?rr$", "WHEEL_RR"),
    (r"(^|\.)(vehicle_?speed|veh_?spd|vehiclespeed|car_?speed|xmission_?speed|speed)$", "SPEED"),
    (r"(^|\.)(steer(ing)?_?angle|str_?ang(le)?|steeringangle)$", "STEERING_ANGLE"),
    (r"(^|\.)(yaw_?rate|yawrate)$", "YAW_RATE"),
    (r"(^|\.)(lat(eral)?_?(accel(eration)?|acc|g))$", "LAT_ACCEL"),
    (r"(^|\.)(long(itudinal)?_?(accel(eration)?|acc|g)|lon_?accel)$", "LON_ACCEL"),
    (r"(^|\.)(coolant_?temp(erature)?|engine_?temp(erature)?|ect)$", "COOLANT_TEMP"),
    (r"(^|\.)(oil_?temp(erature)?)$", "OIL_TEMP"),
    (r"(^|\.)(intake_?air_?temp(erature)?|iat)$", "IAT"),
    (r"(^|\.)(fuel_?level|fuellevel)$", "FUEL_LEVEL"),
    (r"(^|\.)(outside_?temp(erature)?|ambient_?temp(erature)?|out_?temp)$", "AMBIENT_TEMP"),
    (r"(^|\.)(odometer|odo)$", "ODOMETER"),
    (r"(^|\.)(battery_?voltage|batt_?volt(age)?)$", "BATT_VOLTAGE"),
    (r"(^|\.)(gas_?pedal|accel_?pedal|pedal_?gas|throttle_?pedal|accelerator_?pedal|pedal_?pos(ition)?)$",
     "ACCEL_PEDAL_D"),
    (r"(^|\.)(throttle_?pos(ition)?|throttle|tps)$", "THROTTLE"),
    (r"(^|\.)(brake_?pressure|brake_?press)$", "BRAKE_PRESSURE"),
    (r"(^|\.)(brake_?pressed|brake_?pedal|brake_?switch|brake_?on|brake_?sw)$", "SW_BRAKE"),
    (r"(^|\.)(brake_?lights?|stop_?lamp|stop_?light)$", "SW_STOP_LIGHT"),
    (r"(^|\.)(left_?blinker|turn_?left|left_?turn(_?signal)?|blinker_?left|turn_?signal_?left|turn_?lamp_?l)$",
     "TURN_LEFT"),
    (r"(^|\.)(right_?blinker|turn_?right|right_?turn(_?signal)?|blinker_?right|turn_?signal_?right|turn_?lamp_?r)$",
     "TURN_RIGHT"),
    (r"(^|\.)(hazard(_?lights?|_?switch)?)$", "HAZARD"),
    (r"(^|\.)(high_?beam|hi_?beam)(_?on)?$", "HIGH_BEAM"),
    (r"(^|\.)(head_?lights?|low_?beam|lights?_?on|lamps?_?on|headlamps?)(_?on)?$", "SW_LIGHTS"),
    (r"(^|\.)door_?(open_?)?(fl|front_?left|driver)(_?open)?$", "DOOR_FL"),
    (r"(^|\.)door_?(open_?)?(fr|front_?right|passenger)(_?open)?$", "DOOR_FR"),
    (r"(^|\.)door_?(open_?)?(rl|rear_?left)(_?open)?$", "DOOR_RL"),
    (r"(^|\.)door_?(open_?)?(rr|rear_?right)(_?open)?$", "DOOR_RR"),
    (r"(^|\.)(any_?door_?open|door_?open|doors_?open)$", "DOOR_OPEN"),
    (r"(^|\.)(trunk|boot|tailgate|hatch|liftgate)(_?open)?$", "TRUNK"),
    (r"(^|\.)(hood|bonnet)(_?open)?$", "HOOD"),
    (r"(^|\.)(seatbelt_?driver_?unlatched|driver_?belt_?unbuckled|seatbelt_?unlatched|belt_?unfastened)$",
     "SEATBELT"),
    (r"(^|\.)(seatbelt_?driver_?latched|driver_?belt_?(latched|buckled)|seatbelt_?driver)$", "SEATBELT!"),
    (r"(^|\.)(parking_?brake|park_?brake|handbrake|hand_?brake|epb(_?state|_?on)?)$", "HANDBRAKE"),
    (r"(^|\.)(cruise_?set_?speed|set_?speed|acc_?set_?speed)$", "CRUISE_SET"),
    (r"(^|\.)(cruise_?active|cruise_?engaged|cruise_?on|acc_?active)$", "CRUISE_ON"),
    (r"(^|\.)(cruise_?main|main_?on|acc_?main(_?on)?)$", "CRUISE_MAIN"),
    (r"(^|\.)(gear_?shifter|gear_?lever|prndl|shifter|gear_?position|gear_?selector|shift_?lever)$",
     "GEAR_LEVER"),
    (r"(^|\.)(gear|current_?gear|gear_?actual|actual_?gear)$", "GEAR"),
    (r"(^|\.)(reverse(_?light|_?gear|_?switch)?)$", "REVERSE"),
    (r"(^|\.)(engine_?torque|torque_?actual|eng_?torque|actual_?torque)$", "TORQUE_NM"),
    (r"(^|\.)(fog_?(light|lamp)s?_?front|front_?fog)$", "FOG_FRONT"),
    (r"(^|\.)(fog_?(light|lamp)s?_?rear|rear_?fog)$", "FOG_REAR"),
]

LEVER_LETTERS = set("PRNDSLMB")
# Never worth a Custom channel: what keeps a frame honest, not what it says.
HOUSEKEEPING = re.compile(r"(counter|checksum|chksum|cksum|crc|alive|parity|rolling)", re.I)


def metric_ids():
    """METRIC_ID_* -> id, from MasterPacket.h (the tool follows the protocol)."""
    with open(PACKET_H, encoding="utf-8") as f:
        text = f.read()
    return {m.group(1): int(m.group(2), 16)
            for m in re.finditer(r"#define\s+METRIC_ID_(\w+)\s+0x([0-9A-Fa-f]+)", text)}


def max_signals():
    try:
        with open(CONFIG_H, encoding="utf-8") as f:
            m = re.search(r"MAX_RT_SIGNALS\s*=\s*(\d+)", f.read())
        return int(m.group(1)) if m else 96
    except OSError:
        return 96


# ─────────────────────────────── the DBC ────────────────────────────────

SG = re.compile(r'^\s*SG_\s+(\w+)\s*(M|m\d+M?)?\s*:\s*(\d+)\|(\d+)@([01])([+-])\s*'
                r'\(\s*([^,\s]+)\s*,\s*([^)\s]+)\s*\)\s*\[\s*([^|\]]*)\|([^\]]*)\]\s*"([^"]*)"')
BO = re.compile(r'^\s*BO_\s+(\d+)\s+(\w+)\s*:\s*(\d+)')
VAL = re.compile(r'^\s*VAL_\s+(\d+)\s+(\w+)\s+(.*?);\s*$')


def parse_dbc(text):
    """Messages and their signals, and the value tables: a list of dicts."""
    sigs, vals, msg = [], {}, None
    for line in text.splitlines():
        m = BO.match(line)
        if m:
            raw = int(m.group(1))
            msg = {"raw": raw, "id": raw & 0x1FFFFFFF, "ext": bool(raw & 0x80000000),
                   "name": m.group(2), "dlc": int(m.group(3))}
            continue
        m = SG.match(line)
        if m and msg is not None:
            sigs.append({"msg": msg, "name": m.group(1), "mux": m.group(2) or "",
                         "start": int(m.group(3)), "len": int(m.group(4)),
                         "be": m.group(5) == "0", "signed": m.group(6) == "-",
                         "scale": float(m.group(7)), "offset": float(m.group(8)),
                         "unit": m.group(11).strip()})
            continue
        m = VAL.match(line)
        if m:
            pairs = re.findall(r'(-?\d+)\s+"([^"]*)"', m.group(3))
            vals[(int(m.group(1)), m.group(2))] = [(int(r), t) for r, t in pairs]
        elif line.strip() and not line.startswith((" ", "\t")):
            msg = None if not line.startswith("BO_") else msg   # a new section ends the message
    return sigs, vals


# ─────────────────────────────── the mapping ─────────────────────────────

def convert_units(metric, unit, scale, offset):
    """The master's units: (scale, offset, note) - note is None when unchanged."""
    u = unit.lower().replace(" ", "").replace("°", "deg")
    k = {"SPEED", "WHEEL_FL", "WHEEL_FR", "WHEEL_RL", "WHEEL_RR", "CRUISE_SET"}
    if metric in k:
        if u in ("mph", "mi/h"):
            return scale * 1.609344, offset * 1.609344, "mph -> km/h"
        if u in ("m/s", "mps"):
            return scale * 3.6, offset * 3.6, "m/s -> km/h"
    if metric in ("COOLANT_TEMP", "OIL_TEMP", "IAT", "AMBIENT_TEMP", "ATF_TEMP"):
        if u in ("f", "degf", "fahrenheit"):
            return scale * 5 / 9, (offset - 32) * 5 / 9, "F -> C"
    if metric in ("LAT_ACCEL", "LON_ACCEL") and u in ("m/s^2", "m/s2", "mps2", "m/s/s"):
        return scale / 9.80665, offset / 9.80665, "m/s2 -> g"
    if metric in ("STEERING_ANGLE",) and u in ("rad", "radian", "radians"):
        return scale * 180 / math.pi, offset * 180 / math.pi, "rad -> deg"
    if metric == "YAW_RATE" and u in ("rad/s", "rads"):
        return scale * 180 / math.pi, offset * 180 / math.pi, "rad/s -> deg/s"
    if metric == "ODOMETER" and u in ("mi", "mile", "miles"):
        return scale * 1.609344, offset * 1.609344, "miles -> km"
    return scale, offset, None


def value_table(metric, table):
    """A VAL_ table the master can use: [[raw, value]] or None."""
    if not table:
        return None
    out = []
    for raw, text in table:
        t = text.strip().upper()
        if metric == "GEAR_LEVER":
            if len(t) == 1 and t in LEVER_LETTERS:
                out.append([raw, ord(t)])
        elif metric == "GEAR":
            m = re.fullmatch(r"(GEAR_?)?(\d)", t)
            if m:
                out.append([raw, int(m.group(2))])
    return out or None


def match(sig, by_hand):
    key = "%s.%s" % (sig["msg"]["name"], sig["name"])
    if key in by_hand:
        return by_hand[key]
    if sig["name"] in by_hand:
        return by_hand[sig["name"]]
    k = key.lower()
    for pattern, metric in RULES:
        if re.search(pattern, k):
            return metric
    return None


def convert(sigs, vals, ids, by_hand=None, custom=False, trust=False):
    """DBC signals -> (master signals, report lines, left-out lines)."""
    by_hand = by_hand or {}
    taken, out, report, left = set(), [], [], []
    customs = sorted(v for n, v in ids.items() if re.fullmatch(r"CUSTOM_\d+", n))
    for sig in sigs:
        label = "0x%X %s.%s" % (sig["msg"]["id"], sig["msg"]["name"], sig["name"])
        if sig["mux"]:
            left.append("%s: multiplexed (%s) - the master has no multiplexer" % (label, sig["mux"]))
            continue
        if sig["len"] > 32 or sig["len"] < 1:
            left.append("%s: %d bits - at most 32" % (label, sig["len"]))
            continue
        want = match(sig, by_hand)
        table_raw = vals.get((sig["msg"]["raw"], sig["name"]))
        letters = {t.strip().upper() for _, t in table_raw or []} & LEVER_LETTERS
        if len(letters) >= 3 and want in (None, "GEAR") and "%s.%s" % (sig["msg"]["name"], sig["name"]) not in by_hand:
            want = "GEAR_LEVER"              # its texts are P R N D: a lever, whatever its name
        invert = False
        if want and want.endswith("!"):
            want, invert = want[:-1], True
        if want and want not in ids:
            left.append("%s: --map names %s, which MasterPacket.h does not have" % (label, want))
            continue
        if want and want in taken:
            left.append("%s: %s is taken already (by an earlier signal)" % (label, want))
            continue
        if not want and custom and customs and not HOUSEKEEPING.search(sig["name"]):
            cid = customs.pop(0)
            want = next(n for n, v in ids.items() if v == cid)
        if not want:
            why = ("a counter or checksum" if custom and HOUSEKEEPING.search(sig["name"]) else
                   "Custom 1-16 are all used" if custom else "no value of the master's matches (--map, or --custom)")
            left.append("%s: %s" % (label, why))
            continue
        metric = ids[want]
        scale, offset, note = convert_units(want, sig["unit"], sig["scale"], sig["offset"])
        if invert:                                   # "latched" -> the master's "unfastened"
            scale, offset, note = -scale, 1.0 - offset, "inverted (latched -> unfastened)"
        table = value_table(want, table_raw)
        mode = SIG_AUTO if (want in VERIFIABLE and not trust) else SIG_ON
        s = {"can_id": sig["msg"]["id"], "ext": sig["msg"]["ext"], "start": sig["start"],
             "len": sig["len"], "be": sig["be"], "signed": sig["signed"],
             "scale": round(scale, 9), "offset": round(offset, 9), "metric": metric,
             "mode": mode, "ref": metric if mode == SIG_AUTO else 0, "learned": False,
             "name": sig["name"][:NAME_LEN]}
        if table:
            s["map"] = table[:8]
        if want == "GEAR_LEVER" and not table:
            note = (note + ", " if note else "") + "no P R N D table: its raw number"
        taken.add(want)
        out.append(s)
        report.append("%-40s -> %-16s %s%s%s" % (
            label, want, "checked against the ECU" if mode == SIG_AUTO else "published",
            ", " + note if note else "", ", %d positions" % len(table) if table else ""))
    return out, report, left


def field_mask(s):
    """The payload bits a signal covers, as the master numbers them."""
    if s.get("bits"):
        return sum(1 << b for b in s["bits"] if b < 64)
    start, ln = s["start"], s["len"]
    if not s.get("be"):
        return ((1 << ln) - 1) << start
    m = 0
    msb = (start // 8) * 8 + (7 - start % 8)
    for i in range(ln):
        o = msb + i
        if o < 64:
            m |= 1 << ((o // 8) * 8 + 7 - o % 8)
    return m


def merge(base, new, replace=False):
    """New signals into a settings file's own: (merged list, lines on what was left)."""
    have = list(base.get("signals", []))
    notes = []
    if replace:
        metrics = {s["metric"] for s in new}
        dropped = [s for s in have if s.get("metric") in metrics]
        have = [s for s in have if s.get("metric") not in metrics]
        for s in dropped:
            notes.append("replaced your %s (0x%X)" % (s.get("name") or "signal", s.get("can_id", 0)))
    out = list(have)
    for s in new:
        mine = [h for h in have if h.get("metric") == s["metric"] and h.get("mode", 0) in (1, 2, 3)]
        if mine:
            notes.append("kept your signal for 0x%04X (%s) - --replace to take the DBC's" % (
                s["metric"], mine[0].get("name") or "unnamed"))
            continue
        clash = [h for h in out if h.get("can_id") == s["can_id"] and bool(h.get("ext")) == s["ext"]
                 and h.get("metric") != s["metric"] and h.get("mode", 0) in (1, 2, 3)
                 and field_mask(h) & field_mask(s)]
        if clash:
            notes.append("left out %s: its bits are your %s's" % (s["name"], clash[0].get("name") or "signal"))
            continue
        out.append(s)
    return out, notes


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n\n", 1)[1])
    ap.add_argument("dbc")
    ap.add_argument("-o", "--out", help="where to write (default: <dbc>.signals.json)")
    ap.add_argument("--base", help="your master's settings file: the signals go into it")
    ap.add_argument("--replace", action="store_true", help="with --base: the DBC's signal over yours")
    ap.add_argument("--map", action="append", default=[], metavar="SIGNAL=METRIC",
                    help='by hand: "Message.Signal=RPM" or "Signal=CUSTOM_3" (MasterPacket.h names)')
    ap.add_argument("--custom", action="store_true", help="the rest on Custom 1-16")
    ap.add_argument("--trust", action="store_true", help="publish engine speed, speed and coolant at once")
    ap.add_argument("--list", action="store_true", help="show the mapping, write nothing")
    ap.add_argument("-q", "--quiet", action="store_true")
    a = ap.parse_args(argv)

    ids = metric_ids()
    by_hand = {}
    for m in a.map:
        if "=" not in m:
            ap.error("--map wants SIGNAL=METRIC, got %r" % m)
        k, v = m.split("=", 1)
        v = v.strip().upper()
        by_hand[k.strip()] = v[len("METRIC_ID_"):] if v.startswith("METRIC_ID_") else v
    with open(a.dbc, encoding="utf-8", errors="replace") as f:
        sigs, vals = parse_dbc(f.read())
    if not sigs:
        sys.exit("%s: no signals (SG_ lines) found - is it a DBC file?" % a.dbc)
    new, report, left = convert(sigs, vals, ids, by_hand, a.custom, a.trust)
    limit = max_signals()

    notes = []
    if a.base:
        with open(a.base, encoding="utf-8") as f:
            base = json.load(f)
        if not isinstance(base, dict) or "signals" not in base and "cfg_ver" not in base:
            sys.exit("%s is not the master's settings file" % a.base)
        merged, notes = merge(base, new, a.replace)
    else:
        base, merged = None, new
    if len(merged) > limit:
        notes.append("%d signals - the master holds %d: the last %d left out" % (
            len(merged), limit, len(merged) - limit))
        merged = merged[:limit]

    if not a.quiet:
        print("%s: %d signals in %d messages" % (os.path.basename(a.dbc), len(sigs),
                                                 len({s["msg"]["raw"] for s in sigs})))
        print("\nmapped (%d):" % len(report))
        for line in report:
            print("  " + line)
        if left:
            print("\nleft out (%d):" % len(left))
            for line in left:
                print("  " + line)
        for line in notes:
            print("  " + line)
    if a.list:
        return 0
    out = a.out or os.path.splitext(a.dbc)[0] + (".settings.json" if a.base else ".signals.json")
    doc = dict(base, signals=merged) if base is not None else {"signals": merged}
    with open(out, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")
    if not a.quiet:
        print("\nwrote %s (%d signals)" % (out, len(merged)))
        if base is None:
            print("Uploaded on its own it replaces the master's signal list - what it learned "
                  "included. --base <your settings> keeps it.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
