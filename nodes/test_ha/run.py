#!/usr/bin/env python3
"""The Home Assistant node against a real Home Assistant and a real MQTT broker.

    python nodes/test_ha/run.py                      # a made-up day (drive.py), checked
    python nodes/test_ha/run.py --screens out/       # ...and pictures of the dashboard (Playwright)
    python nodes/test_ha/run.py --values v.txt --start 1796374500 --speed 20 --screens out/

What runs is the node's own code - all but the board's part - built for the PC
(replay.cpp) with a master played beside it: the car leaves, comes back, and
its drives are fetched by radio. It checks that Home Assistant takes every
announcement (a wrong unit or class is refused in its log), that the states
arrive, that settings and buttons work, that the messages for the phone come,
and what it says when the node is gone.

Needs `mosquitto` and Home Assistant itself, neither installed by this repo:
    apt install mosquitto
    uv venv --python 3.13 hass && uv pip install --python hass/bin/python homeassistant paho-mqtt
    HASS=hass/bin/hass python nodes/test_ha/run.py
For --screens Home Assistant wants some packages more, or its page never loads:
    uv pip install --python hass/bin/python -c hass/lib/python3.13/site-packages/homeassistant/package_constraints.txt \
        hassil home-assistant-intents mutagen PyTurboJPEG ha-ffmpeg pymicro-vad pyspeex-noise webrtc-models
Not part of test_all.py: nodes/test_host checks the same code without it.
"""
import argparse
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
NODES = os.path.dirname(HERE)
HA_SRC = os.path.join(NODES, "home-assistant", "src")
fails = 0


def check(ok, what, detail=""):
    global fails
    fails += not ok
    print("  %s %s%s" % ("ok  " if ok else "FAIL", what, "   " + str(detail) if detail != "" and (not ok or len(str(detail)) < 90) else ""), flush=True)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Hass:
    """A Home Assistant of its own, set up the way a person would: a user, MQTT."""

    def __init__(self, hass, folder, mqtt_port):
        self.port = free_port()
        self.url = "http://127.0.0.1:%d" % self.port
        self.log = os.path.join(folder, "home-assistant.log")
        dash = os.path.join(NODES, "home-assistant", "for-home-assistant")
        self.phone = os.path.join(folder, "phone.txt")        # what a phone would have been told
        with open(os.path.join(folder, "configuration.yaml"), "w") as fh:
            fh.write("""
homeassistant:
  name: Home
  latitude: 48.0
  longitude: 11.0
  elevation: 500
  unit_system: metric
  time_zone: Europe/Berlin
  packages: !include_dir_named packages
http:
  server_host: 127.0.0.1
  server_port: %d
api:
history:
logbook:
recorder:
  commit_interval: 1
frontend:
config:
lovelace:
  mode: storage
  dashboards:
    the-car:
      mode: yaml
      title: Car
      icon: mdi:car
      show_in_sidebar: true
      filename: dashboard.yaml
command_line:
  - notify:
      name: notify
      command: "(cat; echo) >> %s"
logger:
  default: warning
""" % (self.port, self.phone))
        os.makedirs(os.path.join(folder, "packages"))
        for src, dst in (("dashboard.yaml", "dashboard.yaml"), ("car_alerts.yaml", "packages/car_alerts.yaml")):
            if os.path.exists(os.path.join(dash, src)):
                shutil.copy(os.path.join(dash, src), os.path.join(folder, dst))
        self.out = open(os.path.join(folder, "hass.out"), "w")
        self.proc = subprocess.Popen([hass, "-c", folder], stdout=self.out, stderr=subprocess.STDOUT)
        self.mqtt_port = mqtt_port
        self.token = None

    def call(self, method, path, body=None, form=False):
        head = {}
        data = None
        if body is not None:
            data = (urllib.parse.urlencode(body) if form else json.dumps(body)).encode()
            head["Content-Type"] = "application/x-www-form-urlencoded" if form else "application/json"
        if self.token:
            head["Authorization"] = "Bearer " + self.token
        req = urllib.request.Request(self.url + path, data=data, headers=head, method=method)
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read()
        try:
            return json.loads(raw)
        except ValueError:
            return raw

    def set_up(self, seconds=240):
        t0 = time.time()
        while time.time() - t0 < seconds:
            if self.proc.poll() is not None:
                sys.exit("Home Assistant stopped: see " + self.out.name)
            try:
                steps = self.call("GET", "/api/onboarding")
                break
            except (OSError, urllib.error.URLError):
                time.sleep(0.5)
        else:
            sys.exit("Home Assistant did not come up in %d s" % seconds)
        client = self.url + "/"
        got = self.call("POST", "/api/onboarding/users", {"client_id": client, "name": "Test", "username": "test",
                                                          "password": "test-only", "language": "en"})
        tok = self.call("POST", "/auth/token", {"client_id": client, "grant_type": "authorization_code",
                                                "code": got["auth_code"]}, form=True)
        self.token = tok["access_token"]
        self.refresh = tok["refresh_token"]
        for step in ("core_config", "analytics"):
            if any(s["step"] == step and not s["done"] for s in steps):
                self.call("POST", "/api/onboarding/" + step, {})
        self.call("POST", "/api/onboarding/integration", {"client_id": client, "redirect_uri": client})
        flow = self.call("POST", "/api/config/config_entries/flow", {"handler": "mqtt", "show_advanced_options": False})
        done = self.call("POST", "/api/config/config_entries/flow/" + flow["flow_id"],
                         {"broker": "127.0.0.1", "port": self.mqtt_port})
        if done.get("type") != "create_entry":
            sys.exit("the MQTT integration was not set up: %s" % done)
        return time.time() - t0

    def states(self):
        return {s["entity_id"]: s for s in self.call("GET", "/api/states")}

    def service(self, domain, name, **data):
        return self.call("POST", "/api/services/%s/%s" % (domain, name), data)

    def complaints(self):
        """What it logged about us."""
        text = ""
        for p in (self.log, self.out.name):
            if os.path.exists(p):
                text += open(p, encoding="utf-8", errors="replace").read()
        return sorted(set(l for l in re.sub(r"\x1b\[[0-9;]*m", "", text).splitlines()
                          if re.search(r"WARNING|ERROR", l) and re.search(r"mqtt|cartelem|template|automation|lovelace|sensor\.car", l, re.I)))


class Node:
    """The node's code on the PC, and an MQTT client that carries its messages."""

    def __init__(self, exe, values, speed, start, mqtt_port):
        import paho.mqtt.client as mqtt
        self.proc = subprocess.Popen([exe, values, str(speed), str(start)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.t0 = time.time()
        self.sent, self.topics = 0, {}
        self.mq = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="cartelem-car")
        _, _, topic, n = self.proc.stdout.readline().split()   # its last will comes first
        self.mq.will_set(topic.decode(), self.proc.stdout.read(int(n) + 1)[:-1], 0, True)
        self.mq.on_message = self.heard
        self.mq.on_connect = lambda c, *_: c.subscribe([("cartelem/car/set/#", 0), ("homeassistant/status", 0)])
        self.mq.connect("127.0.0.1", mqtt_port, keepalive=5)
        self.mq.loop_start()
        threading.Thread(target=self.carry, daemon=True).start()

    def tell(self, line):
        self.proc.stdin.write((line + "\n").encode())
        self.proc.stdin.flush()

    def heard(self, _c, _u, m):
        text = m.payload.decode()
        if m.topic == "homeassistant/status":
            if text == "online":
                self.tell("B")
        else:
            self.tell("S %s %s" % (m.topic, text))

    def carry(self):
        while True:
            head = self.proc.stdout.readline().split()
            if len(head) != 4:
                return
            text = self.proc.stdout.read(int(head[3]) + 1)[:-1]
            self.mq.publish(head[2].decode(), text, 0, head[1] == b"1")
            self.topics[head[2].decode()] = text.decode()
            self.sent += 1

    def lose(self):
        """The supply cut: no goodbye."""
        self.mq._sock_close() if hasattr(self.mq, "_sock_close") else self.mq.socket().close()
        self.mq.loop_stop()


def build(folder):
    exe = os.path.join(folder, "replay")
    src = [os.path.join(HERE, "replay.cpp"), os.path.join(NODES, "lib", "TelemetryListener", "TelemetryListener.cpp")]
    src += [os.path.join(HA_SRC, f + ".cpp") for f in ("AirClient", "Catalogue", "Entities", "Fetcher", "HomeNode", "LogBook", "MasterApi",
                                                       "Own", "Picture", "Publisher", "RadioPlan", "Settings")]
    subprocess.run(["g++", "-std=c++17", "-O1", "-Wno-address-of-packed-member", "-I" + os.path.join(NODES, "lib", "TelemetryListener"),
                    "-isystem", os.path.join(NODES, "home-assistant", "include"), "-I" + HA_SRC, "-I" + os.path.join(NODES, "test_host")] +
                   src + ["-o", exe], check=True)
    return exe


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--values", help="a drive as values over time (replay.cpp); without it, drive.py's")
    ap.add_argument("--start", type=int, default=0, help="when it began, unix time (default: so that it ends now)")
    ap.add_argument("--speed", type=float, default=40)
    ap.add_argument("--screens", help="keep pictures of the dashboard in this folder")
    ap.add_argument("--keep", action="store_true", help="leave Home Assistant running (Ctrl-C ends it)")
    a = ap.parse_args()
    hass = os.environ.get("HASS") or shutil.which("hass")
    if not hass or not shutil.which("mosquitto"):
        sys.exit("needs mosquitto and Home Assistant - see the top of this file")
    try:
        import paho.mqtt.client  # noqa: F401
    except ImportError:                                        # Home Assistant's own Python has it
        py = os.path.join(os.path.dirname(os.path.abspath(hass)), "python")
        if os.path.exists(py) and not os.environ.get("TEST_HA_AGAIN"):
            os.environ["TEST_HA_AGAIN"] = "1"
            os.execv(py, [py, os.path.abspath(__file__)] + sys.argv[1:])
        sys.exit("needs paho-mqtt")

    folder = tempfile.mkdtemp(prefix="test_ha_")
    procs = []
    try:
        port = free_port()
        with open(os.path.join(folder, "mosquitto.conf"), "w") as fh:
            fh.write("listener %d 127.0.0.1\nallow_anonymous true\n" % port)
        procs.append(subprocess.Popen(["mosquitto", "-c", os.path.join(folder, "mosquitto.conf")],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        conf = os.path.join(folder, "config")
        os.makedirs(conf)
        h = Hass(hass, conf, port)
        procs.append(h.proc)
        exe = build(folder)
        values, length = a.values, 0
        if not values:
            sys.path.insert(0, HERE)
            import drive
            values = os.path.join(folder, "drive.txt")
            drive.write(values)
        with open(values) as fh:
            length = max(int(l.split()[0]) for l in fh) / 1000.0
        print("Home Assistant up after %.0f s" % h.set_up(), flush=True)
        node = Node(exe, values, a.speed, a.start or int(time.time() - length - 100), port)
        procs.append(node.proc)
        if a.values:
            time.sleep((length + 100) / a.speed + 3)
        else:
            made_up(h, node, a.speed)
        print("%d messages, %d topics" % (node.sent, len(node.topics)))
        bad = h.complaints()
        check(not bad, "nothing in Home Assistant's log about us", "\n       ".join(bad[:12]))
        if a.screens:
            screens(h, a.screens)
        if not a.values:
            node.lose()
            t1 = time.time()
            while time.time() - t1 < 15 and h.states()["binary_sensor.car_node"]["state"] != "off":
                time.sleep(0.3)
            s = h.states()
            check(s["device_tracker.car_location"]["state"] == "unknown" and s["sensor.car_fuel"]["state"] not in ("unavailable", "unknown") and
                  s["sensor.car_signal"]["state"] == "unavailable" and s["binary_sensor.car_node"]["state"] == "off",
                  "the node gone without a word: nobody knows where the car is, its last figures still there", s["device_tracker.car_location"]["state"])
        if a.keep:
            print("Home Assistant: %s  (user test, password test-only)" % h.url, flush=True)
            signal.pause()
    except KeyboardInterrupt:
        pass
    finally:
        for p in reversed(procs):
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(20)
            except subprocess.TimeoutExpired:
                p.kill()
        shutil.rmtree(folder, ignore_errors=True)
    print("\nHome Assistant: %s" % ("%d FAILED" % fails if fails else "all passed"))
    sys.exit(1 if fails else 0)


def made_up(h, node, speed):
    """drive.py's day, looked at while it goes on. Times are the day's own."""
    def at(second):
        time.sleep(max(0, node.t0 + second / speed + 0.8 - time.time()))

    def value(states, entity):
        return states[entity]["state"] if entity in states else "missing"

    def number(states, entity):
        try:
            return float(value(states, entity))
        except ValueError:
            return float("nan")

    at(90)                                                     # at home, the engine running
    s = h.states()
    ours = [e for e in s if ".car_" in e]
    lost = [e for e in ours if s[e]["state"] == "unavailable"]
    check(len(ours) > 100, "over a hundred entities", len(ours))
    check(not lost, "the engine running at home: none greyed out", " ".join(lost))
    check(value(s, "sensor.car_status") == "Engine on" and value(s, "sensor.car_lever") == "P" and value(s, "binary_sensor.car_engine") == "on" and
          600 < number(s, "sensor.car_rpm") < 900, "...in P, idling", value(s, "sensor.car_rpm"))
    check(value(s, "device_tracker.car_location") == "home", "...at home")
    h.service("number", "set_value", entity_id="number.car_fuel_price", value=1.75)
    at(420)                                                    # at the pump, out of hearing
    s = h.states()
    check(value(s, "device_tracker.car_location") == "not_home" and value(s, "sensor.car_status") == "Away" and
          value(s, "sensor.car_left_home") not in ("unknown", "missing"), "out of hearing: away, and since when", value(s, "sensor.car_left_home"))
    check(value(s, "sensor.car_rpm") == "unavailable" and number(s, "sensor.car_fuel") > 20, "...live values greyed out, the fuel gauge kept")
    check(value(s, "number.car_fuel_price") == "1.75", "the price set in Home Assistant")
    check(value(s, "sensor.car_drives") == "0", "no drive in the book yet", value(s, "sensor.car_drives"))
    at(1070)                                                   # home, off, and its recordings fetched
    time.sleep(1.5)
    s = h.states()
    check(value(s, "device_tracker.car_location") == "home" and value(s, "sensor.car_status") == "Parked" and
          value(s, "sensor.car_arrived_home") not in ("unknown", "missing"), "back home and parked", value(s, "sensor.car_status"))
    check(s["event.car_event"]["attributes"].get("event_type") == "drive_finished" and
          s["event.car_event"]["attributes"].get("km", 0) > 7, "the event of the drive finished", s["event.car_event"]["attributes"].get("km"))
    drives = s["sensor.car_drives"]
    check(drives["state"] == "2" and len(drives["attributes"]["drives"]) == 2, "two drives, by the car's own recordings of them", drives["state"])
    if drives["state"] == "2":
        d = drives["attributes"]["drives"]
        check(1.4 < d[1]["km"] < 2.2 and 7 < d[0]["km"] < 10 and d[0]["start"] > d[1]["end"] and d[0]["cost"] > 0.5, "...how far, when, what they cost", d[0])
    check(s["sensor.car_codes"]["state"] == "1" and s["sensor.car_codes"]["attributes"]["codes"][0]["code"] == "P0304" and
          value(s, "sensor.car_codes_list") == "P0304" and value(s, "binary_sensor.car_mil") == "on", "the trouble code with its name",
          s["sensor.car_codes"]["attributes"]["codes"][0]["name"])
    check(value(s, "sensor.car_self_tests") == "7 of 8 done, open: Catalyst" and value(s, "sensor.car_self_tests_left") == "1",
          "the car's self-tests in words", value(s, "sensor.car_self_tests"))
    check(25 < number(s, "sensor.car_filled_litres") < 42 and value(s, "sensor.car_filled_at") != "unknown", "the fill-up on the way",
          value(s, "sensor.car_filled_litres"))
    check(value(s, "sensor.car_drive_misfires") == "3" and value(s, "sensor.car_drive_knock") == "2.5", "misfires and knock of the drive")
    pic = h.call("GET", s["image.car_drive_picture"]["attributes"]["entity_picture"])
    check(isinstance(pic, bytes) and pic.startswith(b"<svg") and pic.endswith(b"</svg>") and pic.count(b"<path") > 5, "the drive's picture", len(pic))
    check(s["sensor.car_extra_3013"]["attributes"]["friendly_name"].endswith("Engine running"), "the car's own value by its own name",
          s["sensor.car_extra_3013"]["attributes"]["friendly_name"])
    unknown = sorted(e for e in s if ".car_" in e and s[e]["state"] == "unknown" and not e.startswith("button."))
    # What a node just set up cannot know yet, and a car without that sensor never.
    fine = {"sensor.car_trip_since", "sensor.car_drive_hottest_gearbox", "sensor.car_last_tank_average"}
    check(set(unknown) <= fine, "nothing else unknown", " ".join(set(unknown) - fine))
    h.service("button", "press", entity_id="button.car_trip_reset")
    time.sleep(0.8)
    s = h.states()
    check(number(s, "sensor.car_trip_distance") == 0 and value(s, "sensor.car_trip_since") != "unknown", "the trip meter's button")
    before = node.sent
    h.service("button", "press", entity_id="button.car_send_all")
    time.sleep(1.5)
    check(node.sent - before > 180, "send everything again", node.sent - before)
    told = open(h.phone).read() if os.path.exists(h.phone) else ""
    check("L/100 km" in told and "Cylinder 4 misfire" in told, "the phone was told of the drive and of the code", told.replace("\n", " | ")[:300])


def screens(h, folder):
    os.makedirs(folder, exist_ok=True)
    js = os.path.join(HERE, "screens.js")
    env = dict(os.environ, NODE_PATH=subprocess.run(["npm", "root", "-g"], capture_output=True, text=True).stdout.strip())
    subprocess.run(["node", js, h.url, h.token, h.refresh, os.path.abspath(folder)], check=True, env=env)


if __name__ == "__main__":
    main()
