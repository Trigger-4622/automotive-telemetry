#!/usr/bin/env python3
"""The listener nodes' logic on a PC (nodes/README.md): the shared
TelemetryListener, the relay controller's rules and all the Home Assistant
node works out, compiled with g++ (address and undefined-behaviour
sanitizers) and run. The Arduino parts - the radio, Wi-Fi, MQTT, the pins -
are what `pio run -d nodes/<node>` builds; nothing here can run them.
nodes/test_ha runs the Home Assistant node's logic against a real one.

    python nodes/test_host/run.py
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


def newest_header():
    """The youngest header: an object older than it is compiled again."""
    dirs = INCLUDES + [HERE]
    return max(os.path.getmtime(os.path.join(d, f)) for d in dirs for f in os.listdir(d) if f.endswith(".h"))


def main():
    cxx = shutil.which("g++") or shutil.which("c++")
    if not cxx:
        print("  FAIL g++ found (the nodes' tests are compiled on the PC)")
        sys.exit(1)
    os.makedirs(BUILD, exist_ok=True)
    exe = os.path.join(BUILD, "nodes_tests")
    flags = ["-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-address-of-packed-member",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
             '-DMASTER_FIXTURE="%s"' % FIXTURE.replace("\\", "/")]
    # DtcText.h is the master's, byte for byte (check_sync.py): its warnings are its own.
    flags += [("-isystem" if i.endswith("include") else "-I") + i for i in INCLUDES]
    since = max(newest_header(), os.path.getmtime(__file__))

    def compiled(src):
        obj = os.path.join(BUILD, os.path.basename(src)[:-4] + ".o")
        if os.path.exists(obj) and os.path.getmtime(obj) > max(since, os.path.getmtime(src)):
            return obj, None
        return obj, subprocess.run([cxx, *flags, "-c", src, "-o", obj], capture_output=True, text=True)

    with cf.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        done = list(ex.map(compiled, SOURCES))
    said = "".join(r.stdout + r.stderr for _, r in done if r)
    if not any(r and r.returncode for _, r in done):
        r = subprocess.run([cxx, *flags, *[o for o, _ in done], "-o", exe], capture_output=True, text=True)
        said += r.stdout + r.stderr
    else:
        r = None
    if not r or r.returncode:
        print(said)
        print("  FAIL the nodes' logic compiles on the PC")
        sys.exit(1)
    if said:
        print(said)
    print("built %s - %d warning(s)" % (os.path.relpath(exe, os.path.dirname(NODES)), said.count("warning:")))
    r = subprocess.run([exe])
    sys.exit(r.returncode)


if __name__ == "__main__":
    main()
