#!/usr/bin/env python3
"""Build the master firmware for the PC and run the end-to-end scenarios.

    python test_host/run.py              # build, run every scenario
    python test_host/run.py auto guard   # just these
    python test_host/run.py auto -v      # one scenario, full firmware log
    python test_host/run.py --psram      # every scenario on a module with 8 MB of PSRAM
    python test_host/run.py --asan       # ...with the memory-error detector (and --psram; g++ on Linux)

The firmware sources in src/ are compiled unmodified against the mocks in
test_host/mocks (Arduino, FreeRTOS, TWAI, LittleFS, Wi-Fi) and linked with
the simulated car in test_host/sim. Undefined behaviour traps (UBSan, trap
mode) and the standard library checks its bounds (_GLIBCXX_ASSERTIONS).
Needs g++ on the PATH (WinLibs GCC: winget install BrechtSanders.WinLibs.POSIX.UCRT).
"""
import concurrent.futures as cf
import glob
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
# --asan: AddressSanitizer in a build of its own - a write past a buffer, a use
# after free. It found the raw recorder's header a byte longer than its buffer,
# in there for a month (2026-12-23). About three times slower.
ASAN = "--asan" in sys.argv
BUILD = os.path.join(HERE, "build", "asan") if ASAN else os.path.join(HERE, "build")
EXE = os.path.join(BUILD, "sim.exe" if os.name == "nt" else "sim")

SOURCES = [os.path.join(ROOT, "src", f) for f in ("main.cpp", "Ssm2.cpp", "Learner.cpp", "MasterConfig.cpp", "DiagCodes.cpp", "DriveLog.cpp",
                                                   "FwUpdate.cpp", "RawRec.cpp", "PhoneLink.cpp", "Computers.cpp", "AirApi.cpp", "Biu.cpp", "Mem.cpp", "Elm327.cpp",
                                                   "Vehicle.cpp", "ObdChip.cpp", "WebPortal.cpp")]
SOURCES += sorted(glob.glob(os.path.join(HERE, "sim", "*.cpp")))
SOURCES += sorted(glob.glob(os.path.join(HERE, "tests", "*.cpp")))
# The Home Assistant node (nodes/home-assistant), which asks the master's API by
# radio: its own code, with its own headers (air_home; the air_* scenarios).
NODES = os.path.join(os.path.dirname(ROOT), "nodes")
NODE_SOURCES = [os.path.join(NODES, "home-assistant", "src", f + ".cpp") for f in
                ("AirClient", "Catalogue", "Entities", "Fetcher", "HomeNode", "LogBook", "MasterApi", "Own", "Picture", "Publisher",
                 "RadioPlan", "Settings")] + [os.path.join(NODES, "lib", "TelemetryListener", "TelemetryListener.cpp")]
NODE_SOURCES = [f for f in NODE_SOURCES if os.path.exists(f)]
SOURCES += NODE_SOURCES
NODE_INCLUDES = ["-I" + os.path.join(NODES, "lib", "TelemetryListener"), "-I" + os.path.join(NODES, "home-assistant", "src"),
                 "-isystem" + os.path.join(NODES, "home-assistant", "include")]

AJSON = glob.glob(os.path.join(ROOT, ".pio", "libdeps", "*", "ArduinoJson", "src"))
FLAGS = [
    "-std=gnu++20", "-O1", "-g", "-fno-omit-frame-pointer",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-Wno-volatile",
    "-Wshadow=local", "-Wformat=2", "-Wnull-dereference", "-Wduplicated-cond", "-Wlogical-op",
    "-fsanitize=undefined", "-fsanitize-trap=undefined",
    "-DARDUINOJSON_ENABLE_ARDUINO_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_PRINT=1",
    "-D_GLIBCXX_ASSERTIONS", "-D__USE_MINGW_ANSI_STDIO=1", '-DFIRMWARE_VERSION="host"', "-DCORE_DEBUG_LEVEL=3",
    "-I" + os.path.join(HERE, "mocks"), "-I" + os.path.join(HERE, "sim"),
    "-I" + os.path.join(ROOT, "include"), "-I" + os.path.join(ROOT, "src"),
] + ["-I" + p for p in AJSON[:1]] + (["-fsanitize=address"] if ASAN else [])


def find_gxx():
    g = shutil.which("g++")
    if g:
        return g
    # winget adds it to the PATH of new shells only; look where it installs.
    base = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages")
    for p in glob.glob(os.path.join(base, "BrechtSanders.WinLibs*", "mingw64", "bin", "g++.exe")):
        return p
    sys.exit("g++ not found - install WinLibs GCC (see the top of this file)")


def up_to_date(obj):
    """Whether every file the compiler read for this object (its .d, from -MMD)
    is older than it."""
    dep = obj[:-2] + ".d"
    if not os.path.exists(obj) or not os.path.exists(dep):
        return False
    with open(dep) as f:
        files = f.read().replace("\\\n", " ").replace("\\ ", "\0").split(":", 1)[-1].split()
    made = os.path.getmtime(obj)
    try:
        return all(os.path.getmtime(n.replace("\0", " ")) < made for n in files)
    except OSError:
        return False


def build():
    if not AJSON:
        sys.exit("ArduinoJson not found in .pio/libdeps - run `pio run` once first")
    gxx = find_gxx()
    os.makedirs(BUILD, exist_ok=True)
    env = dict(os.environ, PATH=os.path.dirname(gxx) + os.pathsep + os.environ.get("PATH", ""))
    env.setdefault("ASAN_OPTIONS", "exitcode=66:detect_leaks=0:detect_stack_use_after_return=1:"
                                   "strict_string_checks=1")
    objs, jobs = [], []
    # Only what has changed since the last build: an object is as good as new
    # when the compiler, its flags and every file it was made from are.
    how = " ".join([gxx, str(os.path.getmtime(gxx)), *FLAGS, *NODE_INCLUDES])
    note = os.path.join(BUILD, "flags.txt")
    same = os.path.exists(note) and open(note).read() == how
    if not same:
        for f in glob.glob(os.path.join(BUILD, "*.o")):
            os.remove(f)
        with open(note, "w") as f:
            f.write(how)
    with cf.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        for src in SOURCES:
            obj = os.path.join(BUILD, os.path.splitext(os.path.basename(src))[0] + ".o")
            objs.append(obj)
            if up_to_date(obj):
                continue
            node = src in NODE_SOURCES or os.path.basename(src) == "air_home.cpp"
            flags = NODE_INCLUDES + [f for f in FLAGS if not f.startswith("-I")] if node else FLAGS
            jobs.append((src, ex.submit(subprocess.run, [gxx, *flags, "-MMD", "-c", src, "-o", obj],
                                        capture_output=True, text=True, env=env)))
        warnings = 0
        for src, j in jobs:
            r = j.result()
            out = (r.stdout + r.stderr).strip()
            if out:
                print(out)
                warnings += out.count("warning:")
            if r.returncode:
                if os.path.exists(os.path.join(BUILD, os.path.splitext(os.path.basename(src))[0] + ".o")):
                    os.remove(os.path.join(BUILD, os.path.splitext(os.path.basename(src))[0] + ".o"))
                sys.exit("compile failed: " + os.path.basename(src))
    # Static: no runtime DLLs, so another MinGW on the PATH (Git has one)
    # cannot slip in an older libstdc++ or winpthread. (AddressSanitizer cannot
    # be linked in that way.)
    r = subprocess.run([gxx, *FLAGS, *objs, "-o", EXE, *([] if ASAN else ["-static"]), "-lpthread"],
                       capture_output=True, text=True, env=env)
    if r.returncode:
        print(r.stdout + r.stderr)
        sys.exit("link failed")
    print(f"built {os.path.relpath(EXE, ROOT)} - {warnings} warning(s)")
    return env


def scenarios(env):
    r = subprocess.run([EXE], capture_output=True, text=True, env=env)
    return [l.strip() for l in r.stdout.splitlines()[1:] if l.strip()]


CANREC = os.path.join(ROOT, "tools", "canrec.py")
# The scenarios that leave their recording (build/<name>.bin) and the candump
# log the firmware's own reading made of it.
RAWREC_SCENARIOS = ("rawrec_roundtrip", "rawrec_everything")


def canrec_check(base):
    """master/tools/canrec.py, the tool the owner runs on a download, must turn
    the recording into the same log as the scenario's own decoder."""
    out = base + "_tool.log"
    r = subprocess.run([sys.executable, CANREC, base + ".bin", "-o", out, "-q"],
                       capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        return False, "canrec.py failed: " + (r.stderr or r.stdout).strip()
    with open(out) as f:
        got = f.read().splitlines()
    with open(base + "_expected.log") as f:
        want = f.read().splitlines()
    for i, (g, w) in enumerate(zip(got, want)):
        if g != w:
            return False, "line %d: %r, expected %r" % (i + 1, g, w)
    if len(got) != len(want):
        return False, "%d lines, expected %d" % (len(got), len(want))
    return True, "%d lines alike" % len(got)


DBC_TOOL = os.path.join(ROOT, "tools", "dbc_to_config.py")
DRIVE_STATS = os.path.join(ROOT, "tools", "drive_stats.py")
DBC_DIR = os.path.join(HERE, "dbc")


def scenario_env(name, env, base):
    """What a scenario needs from outside the simulator, in its environment
    (scripts/owner_car_unchanged.py asks too): dbc_preset's signals are
    master/tools/dbc_to_config.py's output for the simulated car's own frames
    written as a DBC (test_host/dbc/sim_car.dbc) - so the tool's bit numbering
    is checked against the firmware's own reading of the bus."""
    if name == "dbc_preset":
        out = base + ".signals.json"
        r = subprocess.run([sys.executable, DBC_TOOL, os.path.join(DBC_DIR, "sim_car.dbc"), "-o", out, "-q"],
                           capture_output=True, text=True, timeout=120)
        env = dict(env, DBC_SIGNALS=out if r.returncode == 0 else "")
    return env


def run_one(name, env, verbose, config=None):
    """Run one scenario; @p config, when given, is the DEVICE_CONFIG for it and
    part of its label."""
    t = time.time()
    args = [EXE, name] + (["-v"] if verbose else [])
    if config:
        env = dict(env, DEVICE_CONFIG=config)
        name = "%s[%s]" % (name, os.path.splitext(os.path.basename(config))[0])
    base = os.path.join(BUILD, name)
    env = scenario_env(name, env, base)
    if name in RAWREC_SCENARIOS:
        env = dict(env, RAWREC_OUT=base)
        for f in (base + ".bin", base + "_expected.log"):
            if os.path.exists(f):
                os.remove(f)
    try:
        r = subprocess.run(args, capture_output=not verbose, text=True, env=env, timeout=600)
    except subprocess.TimeoutExpired:
        return name, 99, "TIMEOUT (hung)", 600
    out = (r.stdout or "") + (r.stderr or "")
    code = r.returncode
    if code not in (0, 1):
        why = {3: "deadlock", 4: "livelock (watchdog)", 5: "ESP.restart",
               66: "a memory error (AddressSanitizer: the report above)"}.get(code)
        if why is None and code & 0xFFFFFFFF == 0xC000001D:
            why = "undefined behaviour trapped (UBSan) - rerun under gdb"
        if why is None and code & 0xFFFFFFFF == 0xC0000005:
            why = "access violation (crash)"
        out += f"\n*** exited with {code:#x}: {why or 'abnormal exit'}"
    if name in RAWREC_SCENARIOS and code == 0:
        ok, what = canrec_check(base)
        out += "\n  %s canrec.py reads the recording as the firmware wrote it   %s" % ("ok  " if ok else "FAIL", what)
        code = 0 if ok else 1
    return name, code, out, time.time() - t


PORTAL_TESTS = os.path.join(HERE, "portal_tests.js")


def run_portal():
    """The portal page's teach-by-doing analysis, in Node (portal_tests.js):
    reported like a scenario, as "portal_teach". Node.js is part of the test
    setup, like g++ - a missing one fails the run rather than skipping it."""
    t = time.time()
    node = shutil.which("node") or shutil.which("nodejs")
    if not node:
        return "portal_teach", 1, "node not found - the portal's teach tests need Node.js on the PATH", 0.0
    r = subprocess.run([node, PORTAL_TESTS], capture_output=True, text=True, timeout=300)
    return "portal_teach", r.returncode, (r.stdout or "") + (r.stderr or ""), time.time() - t


def run_canrec_unit():
    """Verify canrec.py ECC 0x00 label, SJA1000 ECC decode, and per-session
    Bus-Off / engine-running vs KOEO summary."""
    import importlib.util
    import struct
    t = time.time()
    spec = importlib.util.spec_from_file_location("canrec_mod", CANREC)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    lines = []
    fails = 0

    def chk(cond, msg, detail=""):
        nonlocal fails
        lines.append("  %s %s%s" % ("ok  " if cond else "FAIL", msg, "   " + detail if detail else ""))
        if not cond:
            fails += 1

    e0 = mod.err_name(0x00)
    chk(e0 == "cleared/unavailable (0x00)", "ECC 0x00 prints cleared/unavailable (0x00)", e0)
    chk("BIT/TX/SOF" in mod.err_name(0x03), "ECC 0x03 decodes BIT/TX/SOF", mod.err_name(0x03))
    chk("FORM/TX/tolerate_dominant" in mod.err_name(0x53), "ECC 0x53 decodes FORM/TX/tolerate_dominant", mod.err_name(0x53))
    chk("BIT/TX/ID28-21" in mod.err_name(0x02), "ECC 0x02 decodes BIT/TX/ID28-21", mod.err_name(0x02))
    chk("BIT/TX/SRTR" in mod.err_name(0x04), "ECC 0x04 decodes BIT/TX/SRTR", mod.err_name(0x04))
    chk("BIT/TX/DATA" in mod.err_name(0x0A), "ECC 0x0A decodes BIT/TX/DATA", mod.err_name(0x0A))

    # Build synthetic records with 2 sessions: S1 KOEO (0 bus-offs, 5 errors),
    # S2 running + KOEO (2 bus-offs: 1 running, 1 KOEO; 10 errors: 7 running, 3 KOEO)
    recs = [
        ("session", 1, 1000000, 3),
        ("frame", 1, 1010000, 0x231, False, False, False, 8, struct.pack("<H6B", 0, 0, 0, 0, 0, 0, 0)),
        ("errors", 1, 1020000, 5, 0x00, 0x02, 200, 0),
        ("session", 2, 1000000, 1),
        ("frame", 2, 1010000, 0x231, False, False, False, 8, struct.pack("<H6B", 1800, 0, 0, 0, 0, 0, 0)),
        ("errors", 2, 1020000, 7, 0x03, 0x00, 128, 0),
        ("event", 2, 1025000, 5, 128, 0),
        ("frame", 2, 2000000, 0x231, False, False, False, 8, struct.pack("<H6B", 0, 0, 0, 0, 0, 0, 0)),
        ("errors", 2, 2010000, 3, 0x53, 0x00, 128, 0),
        ("event", 2, 2015000, 5, 128, 2),
    ]
    st = mod.session_stats(recs)
    chk(st[1]["bus_offs"] == 0 and st[1]["err_total"] == 5 and st[1]["err_koeo"] == 5,
        "S1 KOEO stats exact", str(st[1]))
    chk(st[2]["bus_offs"] == 2 and st[2]["bo_run"] == 1 and st[2]["bo_koeo"] == 1,
        "S2 bus-offs split 1 running / 1 KOEO", str(st[2]))
    chk(st[2]["err_total"] == 10 and st[2]["err_run"] == 7 and st[2]["err_koeo"] == 3,
        "S2 errors split 7 running / 3 KOEO", str(st[2]))
    lines.append("canrec_tool: %d/%d checks passed" % (len(lines) - fails, len(lines)))
    return "canrec_tool", 1 if fails else 0, "\n".join(lines), time.time() - t


def run_dbc_unit():
    """master/tools/dbc_to_config.py on test_host/dbc/units.dbc: every kind of
    signal it is meant to take, convert, merge or leave out."""
    import importlib.util
    import json
    import math
    import tempfile
    t = time.time()
    spec = importlib.util.spec_from_file_location("dbc_mod", DBC_TOOL)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    lines = []
    fails = 0

    def chk(cond, msg, detail=""):
        nonlocal fails
        lines.append("  %s %s%s" % ("ok  " if cond else "FAIL", msg, "   " + str(detail) if detail else ""))
        if not cond:
            fails += 1

    ids = mod.metric_ids()
    units = os.path.join(DBC_DIR, "units.dbc")
    with open(units) as f:
        sigs, vals = mod.parse_dbc(f.read())
    out, report, left = mod.convert(sigs, vals, ids, {"SPEEDS.WEIRD": "FUEL_LEVEL"}, custom=True)
    by = {s["name"]: s for s in out}
    bym = {s["metric"]: s for s in out}
    g = lambda n: by.get(n, {})
    bv = g("BATTERY_VOLTAGE")
    chk(bv.get("ext") is True and bv.get("can_id") == 0x18F01000 and bv.get("metric") == ids["BATT_VOLTAGE"],
        "a 29-bit identifier (bit 31 of the DBC's id) is ext", bv)
    vs = g("VEHICLE_SPEED")
    chk(vs.get("be") is True and vs.get("start") == 7 and abs(vs.get("scale", 0) - 0.01609344) < 1e-9,
        "Motorola kept as it is, mph to km/h", vs)
    chk(vs.get("mode") == 2 and vs.get("ref") == ids["SPEED"], "...speed checked against the ECU (mode 2, ref)", vs)
    ot = g("OUTSIDE_TEMP")
    chk(abs(ot.get("scale", 0) - 5 / 9) < 1e-6 and abs(ot.get("offset", 0) + 40) < 1e-6,
        "Fahrenheit to Celsius (-40 F is -40 C)", ot)
    sb = bym.get(ids["SEATBELT"], {})
    chk(sb.get("scale") == -1 and sb.get("offset") == 1 and sb.get("name") == "SEATBELT_DRIVER",
        "a latched belt turned round (the master's is unfastened), its name cut to 15", sb)
    wh = [g(n).get("metric") for n in ("FL", "FR", "RL", "RR")]
    chk(wh == [ids["WHEEL_FL"], ids["WHEEL_FR"], ids["WHEEL_RL"], ids["WHEEL_RR"]],
        "Wheel_Speeds.FL .. RR: the four wheels, by their message", wh)
    gr = g("GEAR")
    chk(gr.get("metric") == ids["GEAR_LEVER"] and gr.get("map") == [[32, 80], [16, 82], [8, 78], [0, 68], [1, 83]],
        "a gear whose texts are P R N D S is the lever, with a table of letters", gr)
    st = g("STEER_ANGLE")
    chk(st.get("signed") is True and abs(st.get("scale", 0) - 0.0174533 * 180 / math.pi) < 1e-6,
        "radians to degrees, signed", st)
    chk(g("WEIRD").get("metric") == ids["FUEL_LEVEL"], "--map by message and signal", g("WEIRD"))
    chk(g("FOO_BAR").get("metric") == ids["CUSTOM_1"], "--custom: what is left on Custom 1", g("FOO_BAR"))
    chk(g("ENGINE_RPM").get("mode") == 2 and g("BATTERY_VOLTAGE").get("mode") == 1,
        "engine speed checked, the rest published")
    chk(any("HUGE" in l and "32" in l for l in left), "a 40-bit field left out")
    chk(any("ENGINE_B.RPM" in l and "taken" in l for l in left), "a second engine speed left out: each value once")
    chk(sum("multiplexed" in l for l in left) == 2, "multiplexed signals left out", left)
    base = {"cfg_ver": 30, "signals": [
        {"can_id": 0x231, "start": 16, "len": 16, "metric": ids["RPM"], "mode": 3, "name": "learned 010C"},
        {"can_id": 0x190, "start": 40, "len": 1, "metric": ids["DOOR_FL"], "mode": 1, "name": "door"}]}
    merged, notes = mod.merge(base, out)
    chk(base["signals"][0] in merged and not any(s.get("name") == "ENGINE_RPM" for s in merged),
        "--base keeps an engine speed the master learned", notes)
    chk(not any(s.get("metric") == ids["SEATBELT"] for s in merged) and any("door" in n for n in notes),
        "...and leaves out a signal on bits one of its own holds", notes)
    merged2, _ = mod.merge(base, out, replace=True)
    chk(any(s.get("name") == "ENGINE_RPM" for s in merged2) and
        not any(s.get("name") == "learned 010C" for s in merged2), "--replace takes the DBC's")
    with tempfile.TemporaryDirectory() as d:
        o = os.path.join(d, "o.json")
        r = subprocess.run([sys.executable, DBC_TOOL, units, "-o", o, "-q"], capture_output=True, text=True)
        try:
            with open(o) as f:
                doc = json.load(f)
        except (OSError, ValueError):
            doc = {}
        chk(r.returncode == 0 and list(doc) == ["signals"] and len(doc["signals"]) == 11,
            'the command line writes {"signals": [...]}: what the portal\'s Upload takes',
            (r.stderr or "").strip() or len(doc.get("signals", [])))
    lines.append("dbc_tool: %d/%d checks passed" % (len(lines) - fails, len(lines)))
    return "dbc_tool", 1 if fails else 0, "\n".join(lines), time.time() - t


def run_drive_stats_unit():
    """master/tools/drive_stats.py --layout: a rule sees a reading for as long as
    the master repeats it, and stays, goes and comes back as AutoScreen.cpp has it."""
    import contextlib
    import importlib.util
    import io
    import tempfile
    t = time.time()
    spec = importlib.util.spec_from_file_location("drive_stats_mod", DRIVE_STATS)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    lines = []
    fails = 0

    def chk(cond, msg, detail=""):
        nonlocal fails
        lines.append("  %s %s%s" % ("ok  " if cond else "FAIL", msg, "   " + str(detail) if detail else ""))
        if not cond:
            fails += 1

    # Engine speed on 0x231, the lever's two bits on 0x253, fine knock asked by SSM2.
    mod.setup({"metric_ttl_ms": 10000,
               "signals": [{"can_id": 0x231, "start": 0, "len": 16, "metric": 0x010C, "mode": 3},
                           {"can_id": 0x253, "start": 28, "len": 2, "bits": [28, 29], "metric": 0x100F, "mode": 1,
                            "map": [[3, 80], [2, 82], [1, 78], [0, 68]]}],
               "ssm": [{"addr": 0x199, "metric": 0x2002, "scale": 0.25, "offset": -32, "enabled": True}]})

    def drive(knocks, lever=lambda t: 0, rpm=lambda t: 1500, seconds=60):
        """a candump log: [(when, degrees)] the knock readings"""
        f = []
        for k in range(seconds * 10):
            at = k / 10
            f.append((at, "231#" + rpm(at).to_bytes(2, "little").hex().upper() + "0" * 12))
            f.append((at + 0.001, "253#%016X" % int.from_bytes((lever(at) << 28).to_bytes(8, "little"), "big")))
        for at, deg in knocks:
            f.append((at, "7E0#05A8000001990000"))
            f.append((at + 0.02, "7E8#02E8%02X0000000000" % round((deg + 32) * 4)))
        return "".join("(%.6f) can0 %s\n" % x for x in sorted(f))

    def play(layout, log):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "drive.log")
            with open(p, "w") as h:
                h.write(log)
            with contextlib.redirect_stdout(io.StringIO()):
                return mod.play(layout, p)

    knock = {"metric_id": "0x2002", "op": "<=", "value": -4}
    rule = lambda **k: {"screens": [{"id": "dash", "type": "dash"}, dict({"id": "engine", "type": "quad",
                        "show_when": [knock], "hold_ms": 500, "back_after_s": 2}, **k)]}
    slow = [(k * 4.3, -5 if k == 3 else 0) for k in range(14)]          # one low reading, 4.3 s apart
    n, sec = play(rule(), drive(slow))["engine"]
    chk(n == 1 and 5.5 < sec < 6.1, "one reading 4.3 s from the next holds a 500 ms rule: the screen up 5.8 s",
        "%d times, %.1f s" % (n, sec))
    fast = lambda low: [(k * 1.2, -5 if 10 <= k < 10 + low else 0) for k in range(45)]
    n, _ = play(rule(hold_ms=3200), drive(fast(2)))["engine"]
    chk(n == 0, "two readings 1.2 s apart do not hold one of 3200 ms", n)
    n, sec = play(rule(hold_ms=3200), drive(fast(3)))["engine"]
    chk(n == 1 and 2.1 < sec < 2.8, "three do", "%d times, %.1f s" % (n, sec))
    n, _ = play(rule(show_when=[knock, {"metric_id": "0x010C", "op": ">=", "value": 1000}]),
                drive(slow, rpm=lambda t: 650))["engine"]
    chk(n == 0, "every condition must hold: not at idle", n)
    n, sec = play(rule(max_s=3), drive([(k * 1.2, -5) for k in range(45)]))["engine"]
    chk(n == 1 and 2.8 < sec < 3.3, "max_s takes it down, and it does not come back while the condition lasts",
        "%d times, %.1f s" % (n, sec))
    gear = {"screens": [{"id": "dash", "type": "dash"}, {"id": "park", "type": "park", "show_when": [{"gear": "R"}],
            "hold_ms": 300, "back_after_s": 5, "back_now_when": [{"gear": "P"}]}]}
    n, sec = play(gear, drive([], lever=lambda t: 2 if 10 <= t < 20 else 3 if t >= 20 else 0))["park"]
    chk(n == 1 and 9.4 < sec < 10.1, "a gear from the lever's table; back_now_when ends it at once",
        "%d times, %.1f s" % (n, sec))
    lamp = {"screens": [{"id": "dash", "type": "dash"}], "warnings": {"lamps": {"knock": {
            "metric_id": "0x2002", "threshold": -4.0, "hysteresis": 0.5, "debounce_ms": 3200, "hold_ms": 5000}}}}
    a, b = play(lamp, drive(fast(2)))["knock"][0], play(lamp, drive(fast(4)))["knock"]
    chk(a == 0 and b[0] == 1 and 6.0 < b[1] < 7.2, "a lamp waits its debounce and stays lit its hold", (a, b))
    lines.append("drive_stats_tool: %d/%d checks passed" % (len(lines) - fails, len(lines)))
    return "drive_stats_tool", 1 if fails else 0, "\n".join(lines), time.time() - t


def main():
    args = [a for a in sys.argv[1:] if a not in ("-v", "--psram", "--asan")]
    verbose = "-v" in sys.argv
    # --psram: every scenario on a module with 8 MB of PSRAM (Mem.h; the sim's
    # default is none). The psram_* scenarios set their own either way.
    if "--psram" in sys.argv:
        os.environ["SIM_PSRAM_KB"] = "8192"
    if args == ["portal_teach"]:                 # just the page's tests: no build needed
        name, code, out, dt = run_portal()
        print(f"\n=== {name} ({dt:.1f} s) ===\n{out.rstrip()}")
        print("\n" + ("ALL SCENARIOS PASSED" if code == 0 else "FAILED: " + name))
        sys.exit(1 if code else 0)
    if args == ["dbc_tool"]:
        name, code, out, dt = run_dbc_unit()
        print(f"\n=== {name} ({dt:.1f} s) ===\n{out.rstrip()}")
        print("\n" + ("ALL SCENARIOS PASSED" if code == 0 else "FAILED: " + name))
        sys.exit(1 if code else 0)
    if args == ["drive_stats_tool"]:
        name, code, out, dt = run_drive_stats_unit()
        print(f"\n=== {name} ({dt:.1f} s) ===\n{out.rstrip()}")
        print("\n" + ("ALL SCENARIOS PASSED" if code == 0 else "FAILED: " + name))
        sys.exit(1 if code else 0)
    if args == ["canrec_tool"]:
        name, code, out, dt = run_canrec_unit()
        print(f"\n=== {name} ({dt:.1f} s) ===\n{out.rstrip()}")
        print("\n" + ("ALL SCENARIOS PASSED" if code == 0 else "FAILED: " + name))
        sys.exit(1 if code else 0)
    env = build()
    # device_config replays a settings file read from the car's master (no
    # passwords in it) - every one in fixtures/, unless DEVICE_CONFIG=path
    # names another. The scenarios that drive with the car's settings (the
    # P1718 ones) use the first.
    fixtures = sorted(glob.glob(os.path.join(HERE, "fixtures", "*.json")))
    mine = os.environ.get("DEVICE_CONFIG")
    env.setdefault("DEVICE_CONFIG", os.path.join(HERE, "fixtures", "car_config_2026-09-25.json"))
    runs = []
    portal = not args or "portal_teach" in args
    canrec_u = not args or "canrec_tool" in args
    dbc_u = not args or "dbc_tool" in args
    stats_u = not args or "drive_stats_tool" in args
    args = [a for a in args if a not in ("portal_teach", "canrec_tool", "dbc_tool", "drive_stats_tool")]
    for n in args or scenarios(env):               # (portal_teach alone was handled above)
        if n == "device_config" and not mine and fixtures:
            runs += [(n, f) for f in fixtures]
        else:
            runs.append((n, None))
    failed = []
    with cf.ThreadPoolExecutor(max_workers=1 if verbose else (os.cpu_count() or 4)) as ex:
        for name, code, out, dt in ex.map(lambda r: run_one(r[0], env, verbose, r[1]), runs):
            print(f"\n=== {name} ({dt:.1f} s) ===")
            if out:
                print(out.rstrip())
            if code != 0:
                failed.append(name)
    if portal:
        name, code, out, dt = run_portal()
        print(f"\n=== {name} ({dt:.1f} s) ===")
        if out:
            print(out.rstrip())
        if code != 0:
            failed.append(name)
    for wanted, unit in ((canrec_u, run_canrec_unit), (dbc_u, run_dbc_unit), (stats_u, run_drive_stats_unit)):
        if not wanted:
            continue
        name, code, out, dt = unit()
        print(f"\n=== {name} ({dt:.1f} s) ===")
        if out:
            print(out.rstrip())
        if code != 0:
            failed.append(name)
    print("\n" + ("ALL SCENARIOS PASSED" if not failed else "FAILED: " + ", ".join(failed)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
