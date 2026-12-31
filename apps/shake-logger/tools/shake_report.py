#!/usr/bin/env python3
"""Opens what the Shake Logger app exported and works its main results out again.

    pip install numpy matplotlib
    python shake_report.py 2027-01-02_0930_part1of2.zip            # finds the other parts beside it
    python shake_report.py folder/ -o pictures/                    # a folder with the parts of one session
    python shake_report.py part1of1.zip --check                    # only compare with the app; no pictures

From the raw files alone (accel.csv, car.bin, sync.csv, segments.csv) and the
settings in manifest.json; none of the app's code. So where the numbers here and
in summary.json agree, two separate programs found the same thing - the last
table says how far apart they are. The pictures: the gears at idle, the shake
over engine speed, the map of frequency over engine speed, the whole session,
and the seconds before each marker.

How it is worked out is in the README.txt of every part. It measures and
compares; it says nothing about what is good, bad or broken.
"""
import argparse
import csv
import glob
import hashlib
import io
import json
import os
import re
import struct
import sys
import zipfile

import numpy as np

COLOURS = ["#2A78D6", "#1B8F64", "#B87800", "#6A4CE2"]       # the app's, light: told apart by every eye
INK, SOFT, LINE = "#14202A", "#50626F", "#D5DEE4"
TWO_PI = 2 * np.pi


class Bad(Exception):
    pass


# ───────────────────────── the parts ─────────────────────────

def find_parts(where):
    if os.path.isdir(where):
        found = sorted(glob.glob(os.path.join(where, "*_part*of*.zip")))
        names = {re.sub(r"(_photos|_sound)?_part\d+of\d+\.zip$", "", os.path.basename(f)) for f in found}
        if len(names) != 1:
            raise Bad("no exported session there" if not names else "several sessions there: " + ", ".join(sorted(names)))
        return found
    m = re.match(r"(.*?)(_photos|_sound)?_part\d+of(\d+)\.zip$", os.path.basename(where))
    if not m:
        return [where]
    return sorted(glob.glob(os.path.join(os.path.dirname(where), glob.escape(m[1]) + "*_part*of" + m[3] + ".zip")))


def number(path):
    m = re.search(r"_part(\d+)of", path)
    return int(m[1]) if m else 1


def table(text):
    """A csv of numbers; an empty field is nan."""
    head, _, rest = text.partition(b"\n")
    names = head.decode().strip().split(",")
    if not rest.strip():
        return names, np.zeros((0, len(names)))
    if b",," not in rest and b",\n" not in rest:
        return names, np.loadtxt(io.BytesIO(rest), delimiter=",", ndmin=2)
    return names, np.genfromtxt(io.BytesIO(rest), delimiter=",", ndmin=2)


def times(text):
    """The first column to the nanosecond: a double would round it."""
    return np.array([int(r[:r.index(b",")]) for r in text.split(b"\n")[1:] if r], dtype=np.int64)


class Session:
    def __init__(self, files):
        files = sorted(files, key=number)
        self.manifest = None
        accel_t, accel_v, self.car = [], [], {}
        self.segments, self.markers, self.sync, self.summary = [], [], [], None
        seen = set()
        for f in files:
            with zipfile.ZipFile(f) as z:
                m = json.loads(z.read("manifest.json"))
                if self.manifest is None:
                    self.manifest = m
                elif m["session"] != self.manifest["session"]:
                    raise Bad(f"{f} is of another session")
                seen.add(m["part"])
                for name, about in m["files"].items():
                    if hashlib.sha256(z.read(name)).hexdigest() != about["sha256"]:
                        raise Bad(f"{name} in {os.path.basename(f)} is damaged")
                names = z.namelist()
                if "accel.csv" in names:
                    raw = z.read("accel.csv")
                    accel_t.append(times(raw))
                    accel_v.append(table(raw)[1][:, 1:4])
                for n in names:
                    if re.fullmatch(r"car(_\d+)?\.bin", n):
                        self.car.setdefault(n, []).append(z.read(n))
                if not self.sync:
                    self.sync = list(csv.DictReader(io.StringIO(z.read("sync.csv").decode())))
                    self.segments = list(csv.DictReader(io.StringIO(z.read("segments.csv").decode())))
                    self.markers = list(csv.DictReader(io.StringIO(z.read("markers.csv").decode())))
                if "summary.json" in names:
                    self.summary = json.loads(z.read("summary.json"))
        missing = set(range(1, self.manifest["parts"] + 1)) - seen
        if missing:
            print("missing: part", ", ".join(map(str, sorted(missing))), "- worked out without it")
        self.t = np.concatenate(accel_t) if accel_t else np.zeros(0, np.int64)
        self.a = np.concatenate(accel_v) if accel_v else np.zeros((0, 3))
        self.settings = self.manifest["settings"]


# ───────────────────────── the car's recording ─────────────────────────

def frames(raw, after, take):
    """CANREC1 version 3 (master/src/RawRec.h): take(time us, id, 8 bytes, length) for each frame the
    car sent past @p after. @return the last time."""
    if raw[:8] != b"CANREC1\0" or struct.unpack_from("<H", raw, 8)[0] != 3:
        raise Bad("car.bin is no CANREC1 version 3")
    page, pos, t, refs = 256, 4096, 0, []
    known, end = True, len(raw)

    def uleb(p):
        v = s = 0
        while True:
            c = raw[p]
            p += 1
            v |= (c & 127) << s
            s += 7
            if c < 128:
                return v, p

    while pos + page <= end and raw[pos] != 0xFF:
        stop = pos + page
        while pos < stop and raw[pos] != 0xFF:
            tag = raw[pos]
            pos += 1
            if tag == 0xE1:
                t = struct.unpack_from("<Q", raw, pos)[0]
                pos += 15
                refs, known = [], True
                continue
            if tag == 0xE2:
                t = struct.unpack_from("<Q", raw, pos)[0]
                pos += 11
                refs, known = [], True
                continue
            if not known:                               # taken apart in the middle: from the next sync
                break
            dt, pos = uleb(pos)
            t += dt * 10
            if tag < 0xE0:
                if tag >= len(refs):
                    known = False
                    break
                fid, flags, dlc, data = refs[tag]
                mask = raw[pos]
                pos += 1
                if mask:
                    for i in range(8):
                        if mask >> i & 1:
                            data[i] = raw[pos]
                            pos += 1
                if not flags and t > after:
                    take(t, fid, data, dlc)
            elif tag == 0xE0:
                flags = raw[pos]
                pos += 1
                idx = None
                if flags & 8:
                    idx = raw[pos]
                    pos += 1
                if flags & 1:
                    fid = struct.unpack_from("<I", raw, pos)[0]
                    pos += 4
                else:
                    fid = struct.unpack_from("<H", raw, pos)[0]
                    pos += 2
                dlc = min(raw[pos], 8)
                pos += 1
                data = bytearray(8)
                if not flags & 2:
                    data[:dlc] = raw[pos:pos + dlc]
                    pos += dlc
                if idx is not None:
                    row = (fid, flags & 7, dlc, data)
                    if idx == len(refs):
                        refs.append(row)
                    else:
                        refs[idx] = row
                if not flags & 7 and t > after:
                    take(t, fid, data, dlc)
            else:
                pos += {0xE3: 3, 0xE4: 5, 0xE5: 0, 0xE6: 6, 0xE7: 2}[tag]
        pos = stop
    return max(t, after)


def signals(parts, defs):
    """Each signal of the settings: its times and values. The parts overlap by some seconds."""
    want = {d["id"] for d in defs}
    got = {i: ([], bytearray(), []) for i in want}

    def take(t, fid, data, n):
        if fid in want:
            g = got[fid]
            g[0].append(t)
            g[1].extend(data)
            g[2].append(n)
    last = -1
    for raw in parts:
        last = frames(raw, last, take)
    out = {}
    for d in defs:
        t, data, n = got[d["id"]]
        if not t:
            continue
        b = np.frombuffer(bytes(data), dtype=np.uint8).reshape(-1, 8)
        bits, start = d["bits"], d["start"]
        if d["bigEndian"]:
            word = b.copy().view(">u8")[:, 0].astype(np.uint64)
            top = start // 8 * 8 + 7 - start % 8
            shift, last_byte = 64 - top - bits, (top + bits - 1) // 8
        else:
            word = b.copy().view("<u8")[:, 0].astype(np.uint64)
            shift, last_byte = start, (start + bits - 1) // 8
        v = ((word >> np.uint64(shift)) & np.uint64((1 << bits) - 1)).astype(np.float64)
        if d["signed"]:
            v[v >= 1 << (bits - 1)] -= 1 << bits
        ok = np.array(n) > last_byte
        out[d["key"]] = (np.array(t, dtype=np.float64)[ok], v[ok] * d["scale"] + d["offset"])
    return out


# ───────────────────────── the clocks, the crank, the shake ─────────────────────────

class Clock:
    """The box's clock from the phone's: a line through the exchanges the app used."""

    def __init__(self, rows, boot):
        x = [(int(r["t1_ns"]), int(r["t2_us"]), int(r["t3_us"]), int(r["t4_ns"])) for r in rows if r["used"] == "1" and int(r["boot_id"]) == boot]
        self.ok = bool(x)
        if not x:
            return
        self.at = min(r[0] for r in x)
        t = np.array([(r[0] - self.at) / 1000 for r in x])
        off = np.array([((r[1] - r[0] / 1000) + (r[2] - r[3] / 1000)) / 2 for r in x])
        self.drift, self.a = np.polyfit(t, off, 1) if len(x) >= 4 and np.ptp(t) > 20e6 else (0.0, float(np.median(off)))
        trip = min((r[3] - r[0]) / 1000 - (r[2] - r[1]) for r in x)
        self.worst_ms = (trip / 2 + float(np.sqrt(np.mean((off - self.a - self.drift * t) ** 2)))) / 1000

    def phone(self, us):
        """The box's microseconds on the phone's clock, whole ones, as the app has them."""
        if not self.ok:
            return us
        return np.floor(np.rint((us - self.a + self.drift * (self.at / 1000)) / (1 + self.drift) * 1000) / 1000)


def held(track, grid, hold):
    """The last value on the grid, nan once it is older than @p hold us."""
    if track is None:
        return np.full(len(grid), np.nan)
    t, v = track
    i = np.searchsorted(t, grid, side="right") - 1
    out = np.where(i >= 0, v[np.maximum(i, 0)], np.nan)
    out[(i < 0) | (grid - t[np.maximum(i, 0)] > hold)] = np.nan
    return out


def less_cycle(theta, v):
    """Less the mean over one engine cycle: two turns, centred."""
    total = np.vstack([np.zeros((1, v.shape[1])), np.cumsum(v, axis=0)])
    lo = np.searchsorted(theta, theta - TWO_PI, side="left")
    hi = np.searchsorted(theta, theta + TWO_PI, side="right")
    return v - (total[hi] - total[lo]) / (hi - lo)[:, None]


def size(theta, x, order):
    """|2/N sum x exp(-j order angle)|, the columns together as the root of the sum of squares."""
    return float(np.sqrt(np.sum(np.abs(2 / len(theta) * np.exp(-1j * order * theta) @ x) ** 2)))


def windows(ok, length, fraction, step):
    total = np.concatenate([[0], np.cumsum(ok)])
    out, k = [], 0
    while k + length <= len(ok):
        if total[k + length] - total[k] >= fraction * length:
            out.append(k)
            k += length
        else:
            k += step
    return out


def spread(v, percent, times_, rng=np.random.default_rng(1)):
    if len(v) < 2:
        return v[0], v[0]
    m = np.median(rng.choice(v, (times_, len(v))), axis=1)
    return np.percentile(m, 50 - percent / 2), np.percentile(m, 50 + percent / 2)


class Work:
    def __init__(self, s):
        self.s, self.c, self.car = s, s.settings["analysis"], s.settings["car"]
        self.windows, self.rpm = [], None
        if not s.car:
            raise Bad("this session has no recording of the car: its engine speed was estimated by the app, which this script does not do")
        name, parts = max(s.car.items(), key=lambda kv: sum(map(len, kv[1])))
        about = next((r for r in s.manifest["recordings"] if r["file"] == name), {"boot_id": 0})
        self.clock = Clock(s.sync, about["boot_id"])
        # Everything on the phone's clock from here on, in microseconds; without one, on the box's.
        self.sig = {k: (self.clock.phone(t), v) for k, (t, v) in signals(parts, self.car["signals"]).items()}
        if "rpm" not in self.sig:
            raise Bad("no engine speed in the recording")
        c = self.c
        self.step = c["gridMs"] * 1000
        t, _ = self.sig["rpm"]
        self.grid = t[0] + np.floor(np.arange(int((t[-1] - t[0]) / self.step)) * self.step)
        self.rpm = held(self.sig["rpm"], self.grid, np.inf)
        self.known = ~np.isnan(held(self.sig["rpm"], self.grid, c["holdMs"] * 1000))
        self.theta = np.concatenate([[0], np.cumsum(self.rpm[:-1] * TWO_PI / 60 * self.step / 1e6)])
        self.ripple = less_cycle(self.theta, self.rpm[:, None])
        self.values = {}
        self.shake = None
        if self.clock.ok and len(s.t) > 50:
            at = s.t / 1000
            ok = (at >= self.grid[0]) & (at < self.grid[-1])
            self.at = at[ok]
            self.raw = s.a[ok]
            self.angle = np.interp(self.at, self.grid, self.theta)
            self.shake = less_cycle(self.angle, self.raw)
            self.rate = (len(s.t) - 1) * 1e9 / float(s.t[-1] - s.t[0])
        self.find()

    def value(self, key):
        if key not in self.values:
            ratio = next((r for r in self.car["ratios"] if r["key"] == key), None)
            if key == "rpm":
                v = np.where(self.known, self.rpm, np.nan)
            elif ratio:
                a, b = self.value(ratio["over"]), self.value(ratio["under"])
                v = np.divide(a, b, out=np.full(len(a), np.nan), where=b > 0)
            else:
                v = held(self.sig.get(key), self.grid, self.c["holdMs"] * 1000)
            self.values[key] = v
        return self.values[key]

    def add(self, kind, ok, seconds, gear):
        c = self.c
        n = round(seconds * 1e6 / self.step)
        for k in windows(ok, n, c["windowFraction"], max(1, round(c["windowStepS"] * 1e6 / self.step))):
            w = dict(kind=kind, gear=gear, k=k, n=n, t=self.grid[k], rpm=float(np.mean(self.rpm[k:k + n])), seconds=n * self.step / 1e6,
                     ac=int(np.sum(self.value("ac")[k:k + n] > 0)) > n // 2, shake=None)
            a, x = self.theta[k:k + n], self.ripple[k:k + n]
            w["ripple"] = size(a, x, 0.5)
            w["ripple_floor"] = float(np.mean([size(a, x, 0.5 + o) for o in c["floorOffsets"]]))
            if self.shake is not None:
                i, j = np.searchsorted(self.at, [self.grid[k], self.grid[k] + n * self.step])
                if j - i > max(40, 0.8 * w["seconds"] * self.rate):
                    a, x = self.angle[i:j], self.shake[i:j]
                    w["shake"] = [size(a, x, o) for o in c["orders"]]
                    w["floor"] = [float(np.mean([size(a, x, o + d) for d in c["floorOffsets"]])) for o in c["orders"]]
            self.windows.append(w)

    def find(self):
        c, v = self.c, self.value
        with np.errstate(invalid="ignore"):
            idle = (v("speed") < c["idleSpeedMax"]) & (v("coolant") >= c["warmC"]) & (v("rpm") >= c["idleRpmLo"]) & (v("rpm") <= c["idleRpmHi"]) & (v("fuel") > c["fuelMin"])
            for g in "PRND":
                self.add("idle", idle & (v("lever") == self.car["lever" + g]), c["idleWindowS"], g)
            locked = (v("lock") == self.car["lockLocked"]) & (v("rpm") >= 900) & (v("rpm") <= 6000)
            self.add("pull", locked & (v("load") >= c["pullLoadLo"]) & (v("load") <= c["pullLoadHi"]), c["driveWindowS"], "D")
            self.add("light", locked & (v("load") >= c["lightLoadLo"]) & (v("load") <= c["lightLoadHi"]) & (v("fuel") > c["fuelMin"]), c["driveWindowS"], "D")
        tests = {t["id"]: t for t in self.s.settings["tests"]}
        for s in self.s.segments:
            t = tests.get(s["test"])
            if t and t["analysis"] == "sweep" and t["group"] == "parked" and self.clock.ok:
                a, b = int(s["start_ns"]) / 1000, int(s["end_ns"]) / 1000
                self.add("sweep", self.known & (self.grid >= a) & (self.grid <= b), c["driveWindowS"], "P")

    def middle(self, w, key, order=None):
        """Median, range and floor over some windows."""
        w = [x for x in w if x["shake"]] if key == "shake" else w
        if not w:
            return None
        v = np.array([x[key][order] if key == "shake" else x[key] for x in w])
        f = np.array([x["floor"][order] if key == "shake" else x["ripple_floor"] for x in w])
        lo, hi = spread(v, self.c["rangePercent"], self.c["resamples"])
        return float(np.median(v)), float(lo), float(hi), float(np.median(f))

    def gears(self, ac=False):
        return {g: w for g in "PRND" if (w := [x for x in self.windows if x["kind"] == "idle" and x["gear"] == g and x["ac"] == ac])}

    def curve(self, kind):
        """As the app has it: by steps of engine speed, a half up."""
        out = {}
        for w in self.windows:
            if w["kind"] == kind:
                out.setdefault(int(np.floor(w["rpm"] / self.c["rpmStep"] + 0.5)) * self.c["rpmStep"], []).append(w)
        return dict(sorted(out.items()))


# ───────────────────────── against the app ─────────────────────────

def compare(w):
    """(what, here, the app's) for each result both have."""
    r = (w.s.summary or {}).get("results")
    if not r:
        return []
    out = []
    half = w.c["orders"].index(0.5)
    placed = {g["place"] for g in r["gears"]}
    for g in r["gears"]:
        if len(placed) > 1:
            continue                                   # the app keeps two places on the car apart; here they are one
        mine = w.gears(g["ac"]).get(g["gear"], [])
        name = f"idle {g['gear']}" + (", A/C on" if g["ac"] else "")
        out.append((name + ", windows", len(mine), g["windows"]))
        for o in g["shake"]:
            if (m := w.middle(mine, "shake", w.c["orders"].index(o["order"]))):
                out.append((f"{name}, body, order {o['order']:g}", m[0], o["size"]))
        if g["engine"] and mine:
            out.append((name + ", engine ripple", w.middle(mine, "ripple")[0], g["engine"]["size"]))
    for c in r["curves"]:
        mine = w.curve(c["kind"])
        for p in c["points"]:
            got = mine.get(p["rpm"], [])
            name = f"{c['kind']} {p['rpm']:.0f} rpm"
            out.append((name + ", windows", len(got), p["windows"]))
            if p["shake"] and (m := w.middle(got, "shake", half)):
                out.append((name + ", body, order 0.5", m[0], p["shake"][half]["size"]))
            if p["engine"] and got:
                out.append((name + ", engine ripple", w.middle(got, "ripple")[0], p["engine"]["size"]))
    return out


def far(rows):
    """How far apart, in %, at worst; and the windows that are not as many."""
    worst, counts = 0.0, 0
    for what, a, b in rows:
        if what.endswith("windows"):
            counts += a != b
        elif b:
            worst = max(worst, abs(a - b) / abs(b) * 100)
    return worst, counts


# ───────────────────────── the pictures ─────────────────────────

def pictures(w, out):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.colors import LinearSegmentedColormap
    plt.rcParams.update({"font.size": 10, "text.color": INK, "axes.labelcolor": SOFT, "xtick.color": SOFT, "ytick.color": SOFT, "axes.edgecolor": LINE, "axes.grid": True,
                         "grid.color": LINE, "grid.linewidth": 0.7, "axes.axisbelow": True, "axes.spines.top": False, "axes.spines.right": False, "axes.titleweight": "bold",
                         "axes.titlelocation": "left", "figure.dpi": 100, "savefig.dpi": 160, "legend.frameon": False})
    c, orders, made = w.c, w.c["orders"], []
    title = w.s.manifest["session"] + (" - MADE UP, not a car" if w.s.manifest["made_up"] else "")

    def save(fig, name):
        fig.suptitle(title, x=0.01, ha="left", fontsize=9, color=SOFT)
        fig.tight_layout()
        path = os.path.join(out, name)
        fig.savefig(path)
        plt.close(fig)
        made.append(path)

    gears = w.gears()
    if gears:
        fig, (a, b) = plt.subplots(1, 2, figsize=(11, 4.4), width_ratios=[2.2, 1])
        names, wide = list(gears), 0.8 / len(orders)
        if w.shake is not None:
            for i, o in enumerate(orders):
                m = [w.middle(gears[g], "shake", i) for g in names]
                x = np.array([k for k, q in enumerate(m) if q]) + (i - (len(orders) - 1) / 2) * wide
                m = np.array([q for q in m if q]).reshape(-1, 4)
                a.bar(x, m[:, 0], wide * 0.88, color=COLOURS[i % 4], label=f"order {o:g}")
                a.errorbar(x, m[:, 0], [m[:, 0] - m[:, 1], m[:, 2] - m[:, 0]], fmt="none", ecolor=INK, elinewidth=1.2, capsize=2.5)
            a.legend(ncols=len(orders), loc="upper left", bbox_to_anchor=(0, -0.14))
        a.set_xticks(range(len(names)), [f"{g}\n{np.median([x['rpm'] for x in gears[g]]):.0f} rpm, {len(gears[g])} windows" for g in names])
        a.set_title("The body at idle, by gear")
        a.set_ylabel("m/s², all three axes")
        a.grid(axis="x", visible=False)
        m = np.array([w.middle(gears[g], "ripple") for g in names])
        b.bar(range(len(names)), m[:, 0], 0.55, color=COLOURS[0])
        b.errorbar(range(len(names)), m[:, 0], [m[:, 0] - m[:, 1], m[:, 2] - m[:, 0]], fmt="none", ecolor=INK, elinewidth=1.2, capsize=2.5)
        b.set_xticks(range(len(names)), names)
        b.set_title("The engine's own unevenness")
        b.set_ylabel("rpm, order 0.5")
        b.grid(axis="x", visible=False)
        save(fig, "1_gears.png")

    curves = [(k, w.curve(k)) for k in ("pull", "light", "sweep")]
    curves = [(k, v) for k, v in curves if v]
    if curves:
        fig, axes = plt.subplots(1, 2, figsize=(11, 4.4))
        label = {"pull": "pulling, converter locked", "light": "light load, converter locked", "sweep": "parked, revved slowly"}
        for ax, key, name, unit in ((axes[0], "shake", "The body", "m/s², order 0.5"), (axes[1], "ripple", "The engine's own unevenness", "rpm, order 0.5")):
            for i, (kind, pts) in enumerate(curves):
                got = [(r, m) for r, ws in pts.items() if (m := w.middle(ws, key, orders.index(0.5) if key == "shake" else None))]
                if got:
                    x, m = np.array([g[0] for g in got]), np.array([g[1] for g in got])
                    ax.fill_between(x, m[:, 1], m[:, 2], color=COLOURS[i], alpha=0.18, linewidth=0)
                    ax.plot(x, m[:, 0], color=COLOURS[i], linewidth=2, marker="o", markersize=4, label=label[kind])
            ax.set_title(name + " over engine speed")
            ax.set_xlabel("engine speed, rpm")
            ax.set_ylabel(unit)
            ax.set_ylim(bottom=0)
            ax.legend()
        save(fig, "2_over_speed.png")

    if w.shake is not None:
        n = int(2 ** np.floor(np.log2(max(16, c["heatWindowS"] * w.rate))))
        hz = np.fft.rfftfreq(n, 1 / w.rate)
        keep = hz <= c["heatHzMax"]
        hann = np.hanning(n)
        k = np.clip(((w.at - w.grid[0]) / w.step).astype(int), 0, len(w.rpm) - 1)
        rows = {}
        for i in range(0, len(w.at) - n, n // 2):
            a, b = k[i], k[i + n - 1]
            if w.known[a] and w.known[b] and w.rpm[a] > 400 and abs(w.rpm[a] - w.rpm[b]) < 2 * c["rpmStep"] and w.at[i + n - 1] - w.at[i] < 1.1e6 * n / w.rate:
                x = w.raw[i:i + n]
                p = np.abs(np.fft.rfft((x - x.mean(axis=0)) * hann[:, None], axis=0)) * 2 / hann.sum()
                rows.setdefault(round(float(np.mean(w.rpm[a:b + 1])) / c["rpmStep"]), []).append(np.sum(p[keep] ** 2, axis=1))
        if rows:
            r0, r1 = min(rows), max(rows)
            z = np.full((r1 - r0 + 1, int(keep.sum())), np.nan)
            for r, v in rows.items():
                z[r - r0] = np.sqrt(np.mean(v, axis=0))
            fig, ax = plt.subplots(figsize=(11, 5.4))
            ramp = LinearSegmentedColormap.from_list("one", ["#F4F7F9", "#9CC4EE", "#2A78D6", "#0B2E5C"])
            ramp.set_bad("#FFFFFF")
            x = np.arange(r0, r1 + 2) * c["rpmStep"] - c["rpmStep"] / 2
            mesh = ax.pcolormesh(x, np.append(hz[keep], hz[keep][-1] + hz[1]), z.T, cmap=ramp, vmin=0, vmax=np.nanpercentile(z, 99.5), rasterized=True)
            fig.colorbar(mesh, ax=ax, label="m/s², all three axes", pad=0.045)
            for o in orders:
                ax.plot(x, o * x / 60, color=INK, linewidth=0.9, linestyle=(0, (5, 4)))
                ax.annotate(f"{o:g}", (x[-1], o * x[-1] / 60), xytext=(3, 0), textcoords="offset points", fontsize=9, va="center", annotation_clip=False)
            ax.set_ylim(0, c["heatHzMax"])
            ax.set_xlim(x[0], x[-1])
            ax.grid(False)
            ax.set_title("What the body did, by frequency and engine speed; the lines are the orders")
            ax.set_xlabel("engine speed, rpm")
            ax.set_ylabel("Hz")
            save(fig, "3_map.png")

    minutes = lambda us: (us - w.grid[0]) / 6e7
    fig, axes = plt.subplots(3, 1, figsize=(11, 6.4), sharex=True)
    axes[0].plot(minutes(w.grid), np.where(w.known, w.rpm, np.nan), color=COLOURS[0], linewidth=0.9)
    axes[0].set_title("Engine speed, rpm")
    axes[1].plot(minutes(w.grid), w.value("speed"), color=COLOURS[0], linewidth=0.9)
    axes[1].set_title("Road speed, km/h")
    if w.shake is not None:
        per = max(1, int(w.rate / 2))
        n = len(w.at) // per
        rms = np.sqrt(np.mean(np.sum(w.shake[:n * per] ** 2, axis=1).reshape(n, per), axis=1))
        axes[2].plot(minutes(w.at[:n * per:per]), rms, color=COLOURS[0], linewidth=0.9)
    axes[2].set_title("The body's shake, m/s², each half second")
    axes[2].set_xlabel("minutes")
    if w.clock.ok:
        for m in w.s.markers:
            for ax in axes:
                ax.axvline(minutes(int(m["t_ns"]) / 1000), color=COLOURS[2], linewidth=1)
    save(fig, "4_session.png")

    if w.shake is not None:
        for i, m in enumerate(w.s.markers[:20]):
            at = int(m["t_ns"]) / 1000
            a, b = np.searchsorted(w.at, [at - c["markerBeforeS"] * 1e6, at + c["markerAfterS"] * 1e6])
            if b - a < 100:
                continue
            fig, (p, q) = plt.subplots(2, 1, figsize=(11, 4.6), sharex=True, height_ratios=[2, 1])
            t = (w.at[a:b] - at) / 1e6
            # The phone's axes; the car's are matrix x phone (manifest.json, axes).
            for k in range(3):
                p.plot(t, w.shake[a:b, k], color=COLOURS[k], linewidth=0.7, label="phone's " + "xyz"[k])
            p.axvline(0, color=INK, linewidth=1, linestyle=(0, (5, 4)))
            p.legend(ncols=3, loc="upper left")
            p.set_title(f"Marker {i + 1}, {m['source']}: what was felt came before the line" + (f" - {m['note']}" if m["note"] else ""))
            p.set_ylabel("m/s²")
            g = (w.grid >= w.at[a]) & (w.grid <= w.at[b - 1])
            q.plot((w.grid[g] - at) / 1e6, w.rpm[g], color=COLOURS[0], linewidth=1.2)
            q.set_ylabel("rpm")
            q.set_xlabel("seconds from pressing")
            save(fig, f"5_marker_{i + 1}.png")
    return made


# ───────────────────────── the page ─────────────────────────

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("export", help="one part of a session, or a folder with its parts")
    ap.add_argument("-o", "--out", help="where the pictures go (default: beside the export)")
    ap.add_argument("--check", action="store_true", help="no pictures; ends with 1 when a result is over 2 %% from the app's")
    o = ap.parse_args()
    try:
        files = find_parts(o.export)
        if not files:
            raise Bad("nothing there")
        s = Session(files)
        m = s.manifest
        print(f"{m['session']}  {m['title'] or m['kind']}" + ("  MADE UP: from the app's demonstration, not a car" if m["made_up"] else ""))
        print(f"  {len(files)} parts, {len(s.t)} readings of the phone, {len(s.segments)} stretches of tests, {len(s.markers)} markers")
        w = Work(s)
    except (Bad, OSError, zipfile.BadZipFile, KeyError) as e:
        sys.exit(f"{type(e).__name__}: {e}" if isinstance(e, KeyError) else str(e))
    print(f"  clocks: {'measured, at worst %.1f ms' % w.clock.worst_ms if w.clock.ok else 'not measured: the body is left out, the engine is not'}")
    print("\nIdle by gear               windows   rpm   body: " + "  ".join(f"order {x:g}".rjust(9) for x in w.c["orders"]) + "   engine 0.5, rpm")
    for ac in (False, True):
        for g, ws in w.gears(ac).items():
            body = [w.middle(ws, "shake", i) for i in range(len(w.c["orders"]))]
            e = w.middle(ws, "ripple")
            print(f"  {g + (', A/C on' if ac else ''):24} {len(ws):7} {np.median([x['rpm'] for x in ws]):6.0f}         " +
                  "  ".join((f"{b[0]:9.4f}" if b else "        -") for b in body) + f"   {e[0]:.2f} ({e[1]:.2f} to {e[2]:.2f})")
    for kind, name in (("pull", "Pulling, converter locked"), ("light", "Light load, converter locked"), ("sweep", "Parked, revved slowly")):
        c = w.curve(kind)
        if c:
            print(f"\n{name}\n     rpm  windows   body 0.5   engine 0.5")
            for r, ws in c.items():
                b, e = w.middle(ws, "shake", w.c["orders"].index(0.5)), w.middle(ws, "ripple")
                print(f"  {r:6.0f}  {len(ws):7}  {b[0] if b else float('nan'):9.4f}   {e[0]:10.2f}")
    rows = compare(w)
    worst = counts = 0
    if rows:
        worst, counts = far(rows)
        print(f"\nAgainst the app: {len(rows)} results, at worst {worst:.2f} % apart; windows not as many in {counts}")
        for what, a, b in rows:
            if a != b and (what.endswith("windows") or b and abs(a - b) / abs(b) > 0.02):
                print(f"  {what}: {a:.4g} here, {b:.4g} in the app")
    if o.check:
        sys.exit(1 if not rows or worst > 2 or counts else 0)
    out = o.out or (o.export if os.path.isdir(o.export) else os.path.dirname(os.path.abspath(o.export)))
    os.makedirs(out, exist_ok=True)
    print()
    for p in pictures(w, out):
        print(p)


if __name__ == "__main__":
    main()
