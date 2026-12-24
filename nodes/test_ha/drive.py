"""A made-up day for run.py, as values over time: a short drive to the petrol
station, a fill-up, ten minutes in town and on a main road with a misfire and
its trouble code, and home again. The node at home hears the car until it is
round the corner (AWAY) and from when it turns into the street (HOME). Nothing
here was recorded in a real car."""
import math

RX, UP, IDS = 0x1F03, 0x1F02, 0x1F04
WARM_UP = 120                                                 # seconds of idling at home before the rest
AWAY, HOME = 45 + WARM_UP, 812 + WARM_UP


def values():
    """(ms, id, value or None) in order."""
    out, last = [], {}

    def put(t, i, v):
        if last.get(i, "") != v:
            last[i] = v
            out.append((int(t * 1000), i, v))

    speed, odo, coolant = 0.0, 123456.0, 38.0
    plan = [(0, 0), (20, 0), (30, 45), (160, 45), (170, 0), (360, 0), (372, 50), (450, 50), (465, 85), (630, 88),
            (650, 50), (690, 48), (700, 0), (720, 0), (730, 40), (810, 38), (825, 0), (900, 0)]
    for k in range(9700 + 10 * WARM_UP):
        t = k / 10.0
        real = t
        t = t if t < 10 else max(10, t - WARM_UP)                    # the plan's own clock stands meanwhile
        on = 4 <= t < 180 or 330 <= t < 862                   # ignition: 150 s at the pump
        run = 8 <= t < 175 or 334 <= t < 850                  # engine
        put(real, UP, float(int(real)))
        put(real, RX, 1180.0 + (k * 7) % 60 if on else 0.0)
        put(real, IDS, 25.0 if t >= 4 else 0.0)
        if not on:
            for i in list(last):
                if i not in (UP, RX, IDS) and last[i] is not None and (190 < t < 330 or t > 872):   # the master repeats them for 10 s
                    put(real, i, None)
            continue
        want = 0.0
        for (a, va), (b, vb) in zip(plan, plan[1:]):
            if a <= t < b:
                want = va + (vb - va) * (t - a) / (b - a)
        before = speed
        speed = max(0.0, want + (0.8 * math.sin(t / 3.1) if want > 5 else 0))
        accel = (speed - before) / 3.6 / 0.1 / 9.81
        odo += speed / 36000.0
        yaw = 14.0 if 60 < t < 66 or 372 < t < 378 or 740 < t < 746 else -14.0 if 100 < t < 106 or 650 < t < 656 else 1.2 * math.sin(t / 17.0)
        yaw = yaw if speed > 5 else 0.0
        coolant += (88 - coolant) * 0.00045 if run else 0
        rpm = 0.0 if not run else 760 + 8 * math.sin(t) if speed < 3 else 900 + speed * 17 + max(0, accel) * 5000
        burn = 0.0 if not run else 0.8 if speed < 3 else max(0.0, 2.0 + speed * 0.06 + accel * 60)
        put(real, 0x010C, round(rpm))
        put(real, 0x010D, round(speed, 1))
        put(real, 0x0105, float(int(coolant)))
        put(real, 0x0142, 12.4 if not run else 14.2 + 0.05 * math.sin(t / 9))
        put(real, 0x012F, round(24 + 1.5 * math.sin(t / 40), 1) if t < 336 else round(min(82, 24 + (t - 336) * 6) + 2 * math.sin(t / 40), 1))
        put(real, 0x01A6, math.floor(odo * 10) / 10)
        put(real, 0x015E, round(burn, 2))
        put(real, 0x0146, 14.0)
        put(real, 0x100F, float(ord("P" if t < 18 or 172 < t < 345 or t > 832 else "D")))
        put(real, 0x1005, 0.0 if speed < 1 else float(min(6, 1 + int(speed / 16))))
        put(real, 0x100D, round(accel, 2))
        put(real, 0x100C, round(speed / 3.6 * math.radians(yaw) / 9.81, 2))
        put(real, 0x100E, round(yaw, 1))
        put(real, 0x0111, round(min(80, 12 + max(0, accel) * 160 + speed * 0.2), 0))
        put(real, 0x1210, 1.0 if t < 6 else 0.0)
        for door in (0x1211, 0x1212, 0x1213, 0x1214):
            put(real, door, 0.0)
        put(real, 0x1205, 1.0 if t < 18 or 172 < t < 345 or t > 832 else 0.0)
        put(real, 0x1206, 1.0 if t < 15 else 0.0)
        put(real, 0x2108, 1.0 if t > 60 else 0.0)
        put(real, 0x2003, -10.2)
        put(real, 0x2004, round(2 * math.sin(t / 5), 1))
        put(real, 0x2002, -2.5 if 625 < t < 630 else 0.0)
        put(real, 0x2030, 3.0 if 380 < t < 384 else 0.0)
        put(real, 0x101A, 2.0 if speed > 20 else 0.0)
        put(real, 0x0101, 1.0 if t > 500 else 0.0)
        put(real, 0x0501, float(0x07E921 if t < 700 else 0x07E901))                # the oxygen sensor's test finishes on the way
        put(real, 0x0400, 1.0 if t > 500 else 0.0)
        put(real, 0x0401, float(0x0304) if t > 500 else None)
        put(real, 0x1F10, 1250.0)
        put(real, 0x3013, 1.0 if run else 0.0)
    return out


def write(path):
    marks = [(AWAY * 1000, "away"), (HOME * 1000, "home")]
    with open(path, "w") as fh:
        for ms, i, v in values():
            while marks and marks[0][0] <= ms:
                fh.write("%d > %s\n" % marks.pop(0))
            fh.write("%d %04x %s\n" % (ms, i, "-" if v is None else repr(float(v))))


if __name__ == "__main__":
    import sys
    write(sys.argv[1])
