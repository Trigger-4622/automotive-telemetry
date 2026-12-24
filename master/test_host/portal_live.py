#!/usr/bin/env python3
"""The master's portal in a browser, on a simulated car.

    python master/test_host/portal_live.py                     # then open http://localhost:8080
    python master/test_host/portal_live.py --port 9000 --settings my-settings.json

The page, its server code and every handler are the firmware's own, running in
the simulator (build it first: python master/test_host/run.py auto) with the
car's settings of 2026-12-23, or yours; the car drives in real time. Nothing is
kept: what you save is gone when you stop it (Ctrl-C), and a button that
restarts the master starts it anew with the settings it began with.
"""
import argparse
import os
import socketserver
import subprocess
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(HERE, "build", "sim.exe" if os.name == "nt" else "sim")


class Master:
    """The simulator, asked one thing at a time - as the master takes them."""

    def __init__(self, settings, psram, node=False):
        self.env = dict(os.environ, PROJECT_DIR=os.path.dirname(HERE),
                        DEVICE_CONFIG=os.path.join(HERE, "fixtures", "car_config_2026-12-23.json"),
                        SIM_PSRAM_KB=str(psram))
        if settings:
            self.env["PORTAL_CFG"] = os.path.abspath(settings)
        if node:
            self.env["PORTAL_NODE"] = "1"
        self.lock = threading.Lock()
        self.p = None

    def ask(self, request):
        with self.lock:
            if self.p is None or self.p.poll() is not None:
                print("master: starting", flush=True)
                self.p = subprocess.Popen([EXE, "_portal_serve"], stdin=subprocess.PIPE,
                                          stdout=subprocess.PIPE, env=self.env)
            self.p.stdin.write(b"%d\n" % len(request) + request)
            self.p.stdin.flush()
            line = self.p.stdout.readline()
            if not line.strip().isdigit():          # it restarted: no answer, as on the car
                self.p.kill()
                self.p.wait()
                return b""
            return self.p.stdout.read(int(line))


class Browser(socketserver.StreamRequestHandler):
    def handle(self):
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            line = self.rfile.readline(65536)
            if not line:
                return                              # connected ahead of need, or gone
            head += line
        length = 0
        for line in head.split(b"\r\n"):
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":", 1)[1])
        answer = self.server.master.ask(head + self.rfile.read(length))
        if answer:
            self.wfile.write(answer)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--port", type=int, default=8080)
    a.add_argument("--settings", help="a settings file (the portal's Download)")
    a.add_argument("--no-psram", action="store_true", help="a module without PSRAM")
    a.add_argument("--node", action="store_true", help="a node at home asks to read the master (AirApi.h)")
    a = a.parse_args()
    if not os.path.exists(EXE):
        sys.exit("build the simulator first: python master/test_host/run.py auto")
    with Server(("127.0.0.1", a.port), Browser) as s:
        s.master = Master(a.settings, 0 if a.no_psram else 8192, a.node)
        print(f"the portal: http://localhost:{a.port}  (Ctrl-C stops it)", flush=True)
        try:
            s.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
