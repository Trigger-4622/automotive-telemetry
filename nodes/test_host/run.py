#!/usr/bin/env python3
"""The listener nodes' logic on a PC (nodes/README.md): the shared
TelemetryListener, the relay controller's rules and the home station's
publishing, compiled with g++ (address and undefined-behaviour sanitizers)
and run. The Arduino parts - the radio, Wi-Fi, MQTT, the pins - are what
`pio run -d nodes/<node>` builds; nothing here can run them.

    python nodes/test_host/run.py
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
NODES = os.path.dirname(HERE)
BUILD = os.path.join(HERE, "build")
SOURCES = [
    os.path.join(HERE, "tests.cpp"),
    os.path.join(NODES, "lib", "TelemetryListener", "TelemetryListener.cpp"),
    os.path.join(NODES, "home-station", "src", "HomePublish.cpp"),
    os.path.join(NODES, "relay-controller", "src", "RelayRules.cpp"),
]
INCLUDES = [
    os.path.join(NODES, "lib", "TelemetryListener"),
    os.path.join(NODES, "home-station", "include"),
    os.path.join(NODES, "home-station", "src"),
    os.path.join(NODES, "relay-controller", "src"),
]


def main():
    cxx = shutil.which("g++") or shutil.which("c++")
    if not cxx:
        print("  FAIL g++ found (the nodes' tests are compiled on the PC)")
        sys.exit(1)
    os.makedirs(BUILD, exist_ok=True)
    exe = os.path.join(BUILD, "nodes_tests")
    cmd = [cxx, "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-address-of-packed-member",
           "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    # DtcText.h is the master's, byte for byte (check_sync.py): its warnings are its own.
    cmd += [("-isystem" if i.endswith("include") else "-I") + i for i in INCLUDES] + SOURCES + ["-o", exe]
    r = subprocess.run(cmd, capture_output=True, text=True)
    warnings = (r.stderr or "").count("warning:")
    if r.returncode:
        print(r.stdout + r.stderr)
        print("  FAIL the nodes' logic compiles on the PC")
        sys.exit(1)
    if warnings:
        print(r.stderr)
    print("built %s - %d warning(s)" % (os.path.relpath(exe, os.path.dirname(NODES)), warnings))
    r = subprocess.run([exe])
    sys.exit(r.returncode)


if __name__ == "__main__":
    main()
