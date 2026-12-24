#!/usr/bin/env python3
"""The owner's car, unchanged.

Builds the master simulator twice - from this checkout and from a reference
(origin/main unless --ref says otherwise) - runs every scenario the reference
has on both, and compares what the master did that anything outside it could
see: every CAN frame it sent and every ESP-NOW packet it broadcast, in order
and on the simulator's clock (master/test_host/sim/sim_trace.cpp).

    python scripts/owner_car_unchanged.py                    # every scenario, against origin/main
    python scripts/owner_car_unchanged.py --psram            # ...on a module with 8 MB of PSRAM
    python scripts/owner_car_unchanged.py auto device_config # just these
    python scripts/owner_car_unchanged.py --ref <git ref>    # against another reference
    python scripts/owner_car_unchanged.py --show auto        # the first difference, frame by frame
    python scripts/owner_car_unchanged.py --new 0x0501       # this checkout passes on one value more, from an answer it already had

Why: the master in this checkout is meant to work on any car, but the owner's
2010 Legacy B4 must behave exactly as it did. A scenario runs the firmware as
the owner's fork (VEHICLE_PROFILE's default) unless it picks another one with
vehicleSelect() - the trace says which (fork=) - and every scenario the
reference ran as his car must match the reference's bus and radio traffic to
the frame. A difference there is a change to the owner's car. Scenarios the
reference ran as another fork (generic, subaru) drive other cars: they are
listed with their differences, which work for other cars is meant to make,
and not counted against his.

A scenario stops at the first turn of the master's own loop past its time. A
change that has the loop wait a few milliseconds somewhere has it stop that much
later, with a frame or two more at the end: when the totals differ both are run
again frame by frame, and one whose every frame up to there is the same, at the
same moment, is the same ("same~", and how much longer it ran).

A value more on the air (--new, its ID; read from an answer the master asked
for all along) moves every packet after it, and by its 56 us of air time what
the master does next. So then two builds of this checkout stand against the
reference: one with the value's row taken out of the PID table, which must do
the same to the frame and the packet, and the real one, which must ask the car
the same questions as often.

fuzz_portal has a phone load the portal's page at its own pace, so a longer page
moves what comes after by some milliseconds. Whether that is all there is to a
difference there: --keep, main's PORTAL_HTML_GZ into the copy's WebPortal.cpp
(and out with any new key of the settings file), and the same again.

The reference is checked out into a temporary git worktree (never the branch
itself) and gets two one-line hooks and sim_trace.cpp, test-harness files
only. Needs what master/test_host/run.py needs (g++, ArduinoJson from one
`pio run -d master`).
"""
import argparse
import collections
import concurrent.futures as cf
import importlib.util
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TRACE_SRC = os.path.join(ROOT, "master", "test_host", "sim", "sim_trace.cpp")
RADIO_HOOK_AFTER = "    if (!s_espInit) return ESP_FAIL;\n"
RADIO_HOOK = "    { extern void simTraceRadio(const uint8_t *, size_t); simTraceRadio(data, len); }\n"
EXIT_HOOK_OLD = "    std::fflush(stdout);\n    std::_Exit(s_fails ? 1 : 0);\n"
EXIT_HOOK_NEW = ("    std::fflush(stdout);\n"
                 "    { extern void simTraceWrite(const char *, int); simTraceWrite(s_sc->name, s_fails); }\n"
                 "    std::_Exit(s_fails ? 1 : 0);\n")


def git(*args, cwd=ROOT):
    return subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)


def prepare_reference(ref, where):
    """The reference in a detached worktree, with the trace hooks put in."""
    r = git("worktree", "add", "--detach", where, ref)
    if r.returncode:
        sys.exit("git worktree add %s failed: %s" % (ref, r.stderr.strip()))
    th = os.path.join(where, "master", "test_host")
    # This checkout's trace writer, whatever the reference has: the same line
    # (with the fork each scenario ran as) on both sides.
    shutil.copy(TRACE_SRC, os.path.join(th, "sim", "sim_trace.cpp"))
    p = os.path.join(th, "sim", "sim_platform.cpp")
    with open(p) as f:
        s = f.read()
    if "simTraceRadio" not in s:
        if s.count(RADIO_HOOK_AFTER) != 1:
            sys.exit("the reference's esp_now_send has no place for the radio hook")
        s = s.replace(RADIO_HOOK_AFTER, RADIO_HOOK_AFTER + RADIO_HOOK)
        with open(p, "w") as f:
            f.write(s)
    p = os.path.join(th, "tests", "scenarios.cpp")
    with open(p) as f:
        s = f.read()
    if "simTraceWrite" not in s:
        if s.count(EXIT_HOOK_OLD) != 1:
            sys.exit("the reference's mainTask has no place for the trace hook")
        s = s.replace(EXIT_HOOK_OLD, EXIT_HOOK_NEW)
        with open(p, "w") as f:
            f.write(s)
    # ArduinoJson for the harness: this checkout's (run.py looks in master/.pio).
    pio = os.path.join(ROOT, "master", ".pio")
    if os.path.isdir(pio) and not os.path.exists(os.path.join(where, "master", ".pio")):
        os.symlink(pio, os.path.join(where, "master", ".pio"))
    return th


def without_rows(ids, where):
    """This checkout as it stands, less the PID table's rows of @p ids."""
    r = git("worktree", "add", "--detach", where, "HEAD")
    if r.returncode:
        sys.exit("git worktree add failed: %s" % r.stderr.strip())
    for d in ("master", "nodes"):
        shutil.rmtree(os.path.join(where, d))
        shutil.copytree(os.path.join(ROOT, d), os.path.join(where, d),
                        ignore=shutil.ignore_patterns(".pio", "build", "build_*", "__pycache__"))
    with open(os.path.join(where, "master", "include", "MasterPacket.h"), encoding="utf-8") as f:
        names = {int(m.group(2), 16): m.group(1) for m in re.finditer(r"#define\s+(METRIC_ID_\w+)\s+(0x[0-9A-Fa-f]+)", f.read())}
    p = os.path.join(where, "master", "include", "CanDecoderConfig.h")
    with open(p, encoding="utf-8") as f:
        lines = f.read().splitlines(True)
    for i in ids:
        name = names.get(int(i, 16)) or sys.exit("no metric has the ID %s" % i)
        rows = [k for k, line in enumerate(lines) if re.search(r"^\s*PID\w*\(.*\b%s\b" % name, line)]
        if len(rows) != 1:
            sys.exit("%s is not one row of the PID table (%d)" % (name, len(rows)))
        del lines[rows[0]]
    with open(p, "w", encoding="utf-8") as f:
        f.writelines(lines)
    os.symlink(os.path.join(ROOT, "master", ".pio"), os.path.join(where, "master", ".pio"))
    return os.path.join(where, "master", "test_host")


def load_runner(test_host, tag):
    spec = importlib.util.spec_from_file_location("run_" + tag, os.path.join(test_host, "run.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def build(test_host, tag):
    """That tree's own run.py builds its own simulator, its own way."""
    mod = load_runner(test_host, tag)
    print("building %s ..." % tag, flush=True)
    env = mod.build()
    return mod, env


def run_list(mod, env):
    """The runs run.py would make: one per scenario, device_config once per fixture."""
    import glob
    fixtures = sorted(glob.glob(os.path.join(mod.HERE, "fixtures", "*.json")))
    runs = []
    for n in mod.scenarios(env):
        if n == "device_config":
            runs += [(n, f) for f in fixtures]
        else:
            runs.append((n, None))
    return runs


def run_traced(mod, env, name, config, out_dir, full=False):
    label = name if not config else "%s[%s]" % (name, os.path.splitext(os.path.basename(config))[0])
    trace = os.path.join(out_dir, label + ".trace")
    if os.path.exists(trace):
        os.remove(trace)
    e = dict(env, SIM_TRACE=trace, RAWREC_OUT=os.path.join(out_dir, label))
    if hasattr(mod, "scenario_env"):        # what that tree's run.py gives a scenario (dbc_preset's file)
        e = mod.scenario_env(name, e, os.path.join(out_dir, label))
    e.setdefault("DEVICE_CONFIG", os.path.join(mod.HERE, "fixtures", "car_config_2026-09-25.json"))
    if config:
        e["DEVICE_CONFIG"] = config
    if full:
        e["SIM_TRACE_FULL"] = "1"
    try:
        r = subprocess.run([mod.EXE, name], capture_output=True, text=True, env=e, timeout=900)
        code = r.returncode
    except subprocess.TimeoutExpired:
        code = 99
    head = None
    if os.path.exists(trace):
        with open(trace) as f:
            lines = f.read().splitlines()
        head = lines[0] if lines else None
        body = lines[1:]
    else:
        body = []
    return label, code, head, body


OWNER = "subaru/legacy-bm-2010"


def summary(head):
    """'name fails=n can=..:.. radio=..:.. fork=..' -> (can, radio)."""
    if not head:
        return None
    parts = dict(p.split("=", 1) for p in head.split()[1:])
    return parts.get("can"), parts.get("radio")


def fork_of(head):
    """The car type the scenario ran as; a trace without one is the owner's."""
    parts = dict(p.split("=", 1) for p in (head or "").split()[1:] if "=" in p)
    return parts.get("fork", OWNER)


def asked(lines):
    """What a full trace asked the car, and when [s]: by identifier and
    service, the PIDs of service 01 each on their own."""
    n = collections.defaultdict(list)
    for line in lines:
        if not line.startswith("T"):
            continue
        f = line.split()
        at, d = int(f[1]) / 1e6, [int(x, 16) for x in f[4:]]
        kind = d[0] >> 4 if d else 15
        if kind == 0 and len(d) > 1 and d[1] == 1:
            for pid in d[2:1 + (d[0] & 15)]:
                n["%s 01 %02X" % (f[2], pid)].append(at)
        elif kind == 0:
            n["%s %02X" % (f[2], d[1])].append(at)
        elif kind == 1:
            n["%s %02X" % (f[2], d[2])].append(at)
        else:
            n["%s %s" % (f[2], {2: "more of a request", 3: "go on"}.get(kind, "?"))].append(at)
    return n


def as_often(a, b):
    """The questions of one trace that the other did not ask, or asked more or
    less often: neither as many, nor with the usual time between two. (A value
    the learner finds on the bus is asked for no longer, and it finds one some
    seconds sooner or later with every little shift: another number, the same
    pace. And two values equally overdue may take turns in another rhythm.)"""
    x, y = asked(a), asked(b)
    gap = lambda t: statistics.median(q - p for p, q in zip(t, t[1:]))
    out = []
    for k in sorted(set(x) | set(y)):
        n, m = len(x[k]), len(y[k])
        if abs(n - m) <= max(6, 0.05 * max(n, m)):
            continue
        p, q = (gap(t[k]) if len(t[k]) >= 12 else 0 for t in (x, y))
        if not p or not q or abs(p - q) > max(0.02, 0.15 * max(p, q)):
            out.append("%s %d times, was %d" % (k, n, m))
    all_x, all_y = sum(map(len, x.values())), sum(map(len, y.values()))
    if abs(all_x - all_y) > max(20, 0.03 * max(all_x, all_y)):
        out.append("%d questions in all, was %d" % (all_x, all_y))
    return out


def runs_on(a, b):
    """How two full traces that differ go on after the last frame they share, if
    that is all there is to it: "this checkout 12 ms", or None."""
    says = []
    for kind in "TR":                                   # the bus, the radio
        x = [line for line in a if line.startswith(kind)]
        y = [line for line in b if line.startswith(kind)]
        n = min(len(x), len(y))
        if not n or x[:n] != y[:n]:
            return None
        if len(x) != len(y):
            who, more = ("this checkout", x) if len(x) > n else ("the reference", y)
            says.append("%s %.0f ms" % (who, (int(more[-1].split()[1]) - int(more[n - 1].split()[1])) / 1000))
    return ", ".join(sorted(set(says))) or None


def first_difference(a, b):
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i, x, y
    if len(a) != len(b):
        i = min(len(a), len(b))
        return i, a[i] if i < len(a) else "(end)", b[i] if i < len(b) else "(end)"
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("scenarios", nargs="*")
    ap.add_argument("--ref", default="origin/main")
    ap.add_argument("--psram", action="store_true")
    ap.add_argument("--show", metavar="SCENARIO")
    ap.add_argument("--keep", action="store_true", help="keep the reference worktree")
    ap.add_argument("--new", metavar="ID", action="append", default=[], help="a value this checkout passes on besides")
    a = ap.parse_args()
    if a.psram:
        os.environ["SIM_PSRAM_KB"] = "8192"

    tmp = tempfile.mkdtemp(prefix="owner_car_")
    ref_tree, less_tree = os.path.join(tmp, "reference"), os.path.join(tmp, "less")
    try:
        ref_th = prepare_reference(a.ref, ref_tree)
        here_th = os.path.join(ROOT, "master", "test_host")
        ref_mod, ref_env = build(ref_th, "reference")
        here_mod, here_env = build(here_th, "this checkout")
        real_mod, real_env = here_mod, here_env             # with its new values: judged by the bus alone
        if a.new:
            here_mod, here_env = build(without_rows(a.new, less_tree), "this checkout without " + ", ".join(a.new))
        ref_runs = run_list(ref_mod, ref_env)
        here_names = set(here_mod.scenarios(here_env))
        wanted = set(a.scenarios + ([a.show] if a.show else []))
        runs = [r for r in ref_runs if (not wanted or r[0] in wanted)]
        missing = sorted({n for n, _ in runs if n not in here_names})
        runs = [r for r in runs if r[0] in here_names]
        out_ref, out_here, out_real = (os.path.join(tmp, d) for d in ("ref", "here", "real"))
        for d in (out_ref, out_here, out_real):
            os.makedirs(d)
        full = bool(a.show)
        jobs = []
        with cf.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
            for n, cfg in runs:
                jobs.append((ex.submit(run_traced, ref_mod, ref_env, n, cfg, out_ref, full),
                             ex.submit(run_traced, here_mod, here_env, n, cfg, out_here, full),
                             ex.submit(run_traced, real_mod, real_env, n, cfg, out_real, full) if a.new else None))
            same, differ, broken, other, otherDiffer, bus = [], [], [], [], [], []
            for (n, cfg), (jr, jh, jn) in zip(runs, jobs):
                lr, cr, hr, br = jr.result()
                _, ch, hh, bh = jh.result()
                sr, sh = summary(hr), summary(hh)
                if sr is None or sh is None:
                    broken.append((lr, cr, ch))
                    print("  ??   %-44s no trace (exit %s here, %s on the reference)" % (lr, ch, cr))
                    continue
                fork = fork_of(hr)
                if jn and fork == OWNER:
                    _, cn, hn, bn = jn.result()
                    sn = summary(hn)
                    if not sn or sn[0] != sr[0]:
                        if not full:
                            br = run_traced(ref_mod, ref_env, n, cfg, out_ref, True)[3]
                            bn = run_traced(real_mod, real_env, n, cfg, out_real, True)[3]
                        other_often = as_often(bn, br) if sn else ["no trace"]
                        if other_often:
                            bus.append(lr)
                            print("  BUS  %-44s with the new value: %s" % (lr, "; ".join(other_often[:4])))
                if fork != OWNER:
                    # Another car: listed, not counted against the owner's.
                    other.append(lr)
                    if sr != sh:
                        otherDiffer.append(lr)
                    print("  %-4s %-44s another car (%s)" % ("same" if sr == sh else "diff", lr, fork))
                    continue
                if sr == sh:
                    same.append(lr)
                    print("  same %-44s can %s  radio %s" % (lr, sh[0].split(":")[0], sh[1].split(":")[0]))
                    continue
                if not full:                            # frame by frame: does one only run on?
                    fr = ex.submit(run_traced, ref_mod, ref_env, n, cfg, out_ref, True)
                    fh = ex.submit(run_traced, here_mod, here_env, n, cfg, out_here, True)
                    br, bh = fr.result()[3], fh.result()[3]
                on = runs_on(bh, br)
                for d in (() if a.keep else (out_ref, out_here)):       # a full trace is megabytes
                    os.remove(os.path.join(d, lr + ".trace"))
                if on:
                    same.append(lr)
                    print("  same~ %-43s every frame; %s longer" % (lr, on))
                else:
                    differ.append(lr)
                    print("  DIFF %-44s can %s vs %s, radio %s vs %s" % (
                        lr, sh[0], sr[0], sh[1], sr[1]))
                    if full:
                        d = first_difference(bh, br)
                        if d:
                            i, x, y = d
                            print("       first difference at line %d of the trace:" % (i + 1))
                            print("         this checkout: %s" % x)
                            print("         reference:     %s" % y)
        print()
        if missing:
            print("not in this checkout (left out): " + ", ".join(missing))
        if other:
            print("%d run as another car (not the owner's), %d of them changed%s" % (
                len(other), len(otherDiffer), ": " + ", ".join(otherDiffer) if otherDiffer else ""))
        print("%d the same, %d different, %d without a trace" % (len(same), len(differ), len(broken)))
        if a.new:
            print("with %s: the car asked the same as often, but in %d%s" % (", ".join(a.new), len(bus), ": " + ", ".join(bus) if bus else ""))
        if differ:
            print("different: " + ", ".join(differ))
            print("(--show <scenario> for the first frame that differs)")
        sys.exit(1 if differ or broken or bus else 0)
    finally:
        if not a.keep:
            for t in (ref_tree, less_tree):
                git("worktree", "remove", "--force", t)
            shutil.rmtree(tmp, ignore_errors=True)
        else:
            print("kept: " + tmp)


if __name__ == "__main__":
    main()
