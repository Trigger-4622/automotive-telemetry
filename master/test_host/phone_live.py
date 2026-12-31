#!/usr/bin/env python3
"""The master's phone link for a real phone, on a simulated car.

    python master/test_host/phone_live.py                    # listens on this computer, port 4030
    python master/test_host/phone_live.py --anywhere         # ...for a phone on the same Wi-Fi too

The firmware's own code (PhoneLink.cpp, the recorder, everything behind it), in
the simulator (build it first: python master/test_host/run.py phone_off), the
car driving in real time. In the Shake Logger app, Settings, Box: the address
is this computer's (10.0.2.2 from an Android emulator on it), the key abcd2345
(or --key's). Linux and macOS.
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(HERE, "build", "sim.exe" if os.name == "nt" else "sim")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--key", default="abcd2345")
    a.add_argument("--anywhere", action="store_true", help="not only from this computer")
    o = a.parse_args()
    if not os.path.exists(EXE):
        sys.exit("build the simulator first: python master/test_host/run.py phone_off")
    env = dict(os.environ, PROJECT_DIR=os.path.dirname(HERE), PHONE_KEY=o.key,
               DEVICE_CONFIG=os.path.join(HERE, "fixtures", "car_config_2026-12-23.json"))
    if o.anywhere:
        env["PHONE_ANYWHERE"] = "1"
    try:
        sys.exit(subprocess.call([EXE, "_phone_serve"], env=env))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
