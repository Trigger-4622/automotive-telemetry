#!/usr/bin/env python3
"""The listener nodes on a PC (nodes/README.md), compiled with g++ (address and
undefined-behaviour sanitizers) and run: the shared TelemetryListener, the
relay controller's rules, all the Home Assistant node works out (tests.cpp,
ha_tests.cpp) - and its firmware whole, main.cpp and page and flash, on a
stand-in board with a car, a home network and a broker (board_tests.cpp,
board/). nodes/test_ha runs it against a real Home Assistant.

    python nodes/test_host/run.py            # everything
    python nodes/test_host/run.py visits     # one of the board's tests, with its log
"""
import concurrent.futures as cf
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
NODES = os.path.dirname(HERE)
BUILD = os.path.join(HERE, "build")
HA = os.path.join(NODES, "home-assistant", "src")
HA_LOGIC = [os.path.join(HA, f + ".cpp") for f in
            ("AirClient", "Catalogue", "Entities", "Fetcher", "HomeNode", "LogBook", "MasterApi", "Own", "Picture", "Publisher",
             "RadioPlan", "Settings")]
SOURCES = [
    os.path.join(HERE, "tests.cpp"),
    os.path.join(HERE, "ha_tests.cpp"),
    os.path.join(NODES, "lib", "TelemetryListener", "TelemetryListener.cpp"),
    os.path.join(NODES, "relay-controller", "src", "RelayRules.cpp"),
] + HA_LOGIC
INCLUDES = [
    os.path.join(NODES, "lib", "TelemetryListener"),
    os.path.join(NODES, "home-assistant", "include"),
    HA,
    os.path.join(NODES, "relay-controller", "src"),
]
# A settings file read off a master, for the custom values' names.
FIXTURE = os.path.join(os.path.dirname(NODES), "master", "test_host", "fixtures", "car_config_2026-12-23.json")


def compile_all(cxx, sources, includes, extra, out):
    """Objects of what has changed, and the program. @return what the compiler said, or None when it failed."""
    os.makedirs(os.path.dirname(out), exist_ok=True)
    folder = out + ".o"
    os.makedirs(folder, exist_ok=True)
    flags = ["-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-address-of-packed-member",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
             '-DMASTER_FIXTURE="%s"' % FIXTURE.replace("\\", "/")] + extra
    # DtcText.h is the master's, byte for byte (check_sync.py): its warnings are its own.
    flags += [("-isystem" if i.endswith("include") else "-I") + i for i in includes]
    headers = [os.path.join(d, f) for d in includes + [HERE] for f in os.listdir(d) if f.endswith(".h")]
    since = max([os.path.getmtime(f) for f in headers] + [os.path.getmtime(__file__)])

    def compiled(src):
        obj = os.path.join(folder, os.path.basename(src)[:-4] + ".o")
        if os.path.exists(obj) and os.path.getmtime(obj) > max(since, os.path.getmtime(src)):
            return obj, None
        return obj, subprocess.run([cxx, *flags, "-c", src, "-o", obj], capture_output=True, text=True)

    with cf.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        done = list(ex.map(compiled, sources))
    said = "".join(r.stdout + r.stderr for _, r in done if r)
    ok = not any(r and r.returncode for _, r in done)
    if ok:
        r = subprocess.run([cxx, *flags, *[o for o, _ in done], "-o", out], capture_output=True, text=True)
        said += r.stdout + r.stderr
        ok = r.returncode == 0
    if said:
        print(said)
    if ok:
        print("built %s - %d warning(s)" % (os.path.relpath(out, os.path.dirname(NODES)), said.count("warning:")))
    return ok


def board(cxx, only):
    """The Home Assistant node's firmware on the stand-in board: each test one
    boot in a process of its own, side by side. @return (checks, failed)."""
    subprocess.run([sys.executable, os.path.join(NODES, "home-assistant", "tools", "embed_page.py")], check=True)
    exe = os.path.join(BUILD, "board_tests")
    src = [os.path.join(HERE, "board_tests.cpp"), os.path.join(HERE, "board", "board.cpp"),
           os.path.join(NODES, "lib", "TelemetryListener", "TelemetryListener.cpp")]
    src += HA_LOGIC + [os.path.join(HA, f + ".cpp") for f in ("main", "NodePage", "Store")]
    if not compile_all(cxx, src, [os.path.join(HERE, "board")] + INCLUDES[:3], ["-DARDUINO=10819", "-Wl,--wrap=time"], exe):
        print("  FAIL the Home Assistant node's firmware compiles on the PC")
        return 1, 1
    names = subprocess.run([exe], capture_output=True, text=True).stdout.split()
    env = dict(os.environ, BOARD_FILES=os.path.join(BUILD, "book.bin"))

    def one(name):
        r = subprocess.run([exe, name], capture_output=True, text=True, errors="replace", env=env, timeout=300)
        return name, r.returncode, r.stdout + r.stderr

    # These two start with the flash the first one leaves.
    after = [n for n in names if n in ("restarted_again", "damaged")]
    first = [n for n in names if n not in after]
    if only:
        first, after = [n for n in first if n in only or n == "restarted" and set(only) & set(after)], [n for n in after if n in only]
    checks = failed = 0
    with cf.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        for name, code, out in list(ex.map(one, first)) + list(ex.map(one, after)):
            lines = out.rstrip().splitlines()
            print("Board: " + name.replace("_", " "))
            print("\n".join(l for l in lines[:-1] if l != "  files:"))
            try:
                c, f = map(int, lines[-1].split())
            except (ValueError, IndexError):
                print("  FAIL it ran to its end   exit %d %s" % (code, lines[-1] if lines else ""))
                c, f = 1, 1
            checks, failed = checks + c, failed + f
    return checks, failed


def main():
    cxx = shutil.which("g++") or shutil.which("c++")
    if not cxx:
        print("  FAIL g++ found (the nodes' tests are compiled on the PC)")
        sys.exit(1)
    only = sys.argv[1:]
    code = 0
    if not only:
        exe = os.path.join(BUILD, "nodes_tests")
        if not compile_all(cxx, SOURCES, INCLUDES, [], exe):
            print("  FAIL the nodes' logic compiles on the PC")
            sys.exit(1)
        code = subprocess.run([exe]).returncode
    checks, failed = board(cxx, only)
    print("\nnode on its board: %d/%d checks passed" % (checks - failed, checks))
    sys.exit(1 if code or failed else 0)


if __name__ == "__main__":
    main()
