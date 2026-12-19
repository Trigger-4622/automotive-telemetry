"""What the rules would see on the car: every value the master publishes, decoded
from candump logs with the car's own settings (config26), and the distributions
and episodes the screens' rules are tuned on.

A drive log is canrec.py's output (a raw recording or a black box from the portal's
Bus tab); the settings file is the master's own (portal Settings > Device > Download).
What the shipped layouts' thresholds rest on (scripts/make_layouts.py): G across, braking
and speeding up, the road grade the master would work out, coolant, CVT fluid, the
charging voltage, fine knock episodes, the roughness, the pedal and the throttle.

usage: python master/tools/drive_stats.py settings.json drive.log [more.log ...]
"""
import bisect, json, math, sys
from collections import defaultdict

cfg = json.load(open(sys.argv[1]))


def sx(v, n):
    return v - (1 << n) if v >> (n - 1) & 1 else v


def can_decoder(s):
    start, n, signed = s['start'], s['len'], s.get('signed', False)
    scale, off = s.get('scale', 1), s.get('offset', 0)
    na = s.get('na')
    na = set(na) if isinstance(na, list) else ({na} if na is not None else set())
    if s.get('be'):
        return None
    def f(d):
        if len(d) < 8: return None
        w = int.from_bytes(d, 'little')
        raw = (w >> start) & ((1 << n) - 1)
        if raw in na: return None
        if signed: raw = sx(raw, n)
        return raw * scale + off
    return f


SIG = defaultdict(list)           # can id -> [(metric, decoder)]
for s in cfg['signals']:
    if s.get('mode', 0) == 0 or s.get('bits') or s.get('map'): continue
    dec = can_decoder(s)
    if dec: SIG[s['can_id']].append((s['metric'], dec))
SSM = {}
for s in cfg['ssm']:
    if s.get('enabled') and s.get('bytes', 1) == 1:
        SSM[s['addr']] = (s['metric'], s.get('scale', 1), s.get('offset', 0))


def isotp_feed(state, d):
    k = d[0] >> 4
    if k == 0:
        n = d[0] & 15
        state['cur'] = None
        return bytes(d[1:1 + n]) if 0 < n <= 7 else None
    if k == 1 and len(d) >= 2:
        state['need'] = (d[0] & 15) << 8 | d[1]; state['cur'] = bytearray(d[2:8])
    elif k == 2 and state.get('cur') is not None:
        state['cur'] += d[1:8]
        if len(state['cur']) >= state['need']:
            p = bytes(state['cur'][:state['need']]); state['cur'] = None
            return p
    return None


def load(path):
    """{metric: [(t, v)]} for CAN signals and SSM2 answers"""
    ser = defaultdict(list)
    req_st, ans_st, pend = {}, {}, None
    for line in open(path):
        p = line.split()
        if len(p) < 3 or '#' not in p[2]: continue
        i, d = p[2].split('#')
        if len(i) > 3: continue
        try:
            cid = int(i, 16); data = bytes.fromhex(d)
        except ValueError:
            continue
        t = float(p[0].strip('()'))
        if cid in SIG:
            for m, f in SIG[cid]:
                v = f(data)
                if v is not None: ser[m].append((t, v))
        elif cid == 0x7E0 and data:
            r = isotp_feed(req_st, data)
            if r: pend = r
        elif cid == 0x7E8 and data:
            a = isotp_feed(ans_st, data)
            if a and pend and a[0] == 0xE8 and pend[:1] == b'\xA8':
                addrs = [pend[i] << 16 | pend[i + 1] << 8 | pend[i + 2] for i in range(2, len(pend) - 2, 3)]
                for ad, v in zip(addrs, a[1:]):
                    if ad in SSM:
                        m, sc, of = SSM[ad]
                        ser[m].append((t, v * sc + of))
                pend = None
    return ser


def at(s, t):
    i = bisect.bisect_right(s, (t, float('inf'))) - 1
    return s[i][1] if i >= 0 else None


def pct(vals, q):
    if not vals: return float('nan')
    v = sorted(vals)
    return v[min(len(v) - 1, max(0, int(q / 100 * len(v))))]


def episodes(s, test, hold=0.0, gap=1.0):
    """distinct stretches where test(v) holds for at least `hold` s (merged across gaps < gap)"""
    out, start, last = [], None, None
    for t, v in s:
        if test(v):
            if start is None or (last is not None and t - last > gap):
                if start is not None and last - start >= hold: out.append((start, last))
                start = t
            last = t
        elif start is not None and last is not None and t - last > gap:
            if last - start >= hold: out.append((start, last))
            start = None
    if start is not None and last - start >= hold: out.append((start, last))
    return out


RPM, SPD, ECT, ATF, BATT, KN, LAT, LON = 0x010C, 0x010D, 0x0105, 0x1011, 0x0142, 0x2002, 0x100C, 0x100D
PEDAL, BRAKE, FUEL, AMB, IAT, LTFT, STFT, LAM = 0x015A, 0x1007, 0x012F, 0x0146, 0x010F, 0x2003, 0x2004, 0x2023
ROUGH = (0x202D, 0x202E, 0x202F, 0x2030)
NAMES = {RPM: 'rpm', SPD: 'speed', ECT: 'coolant', ATF: 'CVT fluid', BATT: 'battery', KN: 'fine knock',
         LAT: 'lateral G', LON: 'longitudinal G', PEDAL: 'pedal', BRAKE: 'brake', FUEL: 'fuel',
         AMB: 'outside', IAT: 'IAT', LTFT: 'A/F learn', STFT: 'A/F corr', LAM: 'lambda',
         0x1013: 'torque', 0x0111: 'throttle', 0x1018: 'CVT ratio', 0x1006: 'steering',
         0x010E: 'timing', 0x0104: 'load', 0x010B: 'MAP', 0x2012: 'learned ign', 0x1024: 'econ km',
         0x1020: 'fuel flow', 0x201E: 'VVT R', 0x201F: 'VVT L'}


def grade_series(ser):
    """the master's road grade: the longitudinal sensor's 1 s mean less the speed's slope"""
    spd, lon = ser[SPD], ser[LON]
    if not spd or not lon: return []
    out, t, t1 = [], spd[0][0] + 1.0, spd[-1][0]
    ts = [x for x, _ in lon]
    while t < t1:
        i0, i1 = bisect.bisect_left(ts, t - 1.0), bisect.bisect_right(ts, t)
        if i1 - i0 >= 5:
            g = sum(v for _, v in lon[i0:i1]) / (i1 - i0)
            v0, v1 = at(spd, t - 1.0), at(spd, t)
            if v0 is not None and v1 is not None:
                a = (v1 - v0) / 3.6 / 9.81              # g, over the same second
                x = max(-0.9, min(0.9, g - a))
                out.append((t, math.tan(math.asin(x)) * 100))
        t += 0.25
    # the master smooths 0.8 s (2.5 s while the car pulls hard): a plain 0.8 s mean here
    sm, buf = [], []
    for t, v in out:
        buf.append((t, v)); buf = [(a, b) for a, b in buf if t - a <= 0.8]
        sm.append((t, sum(b for _, b in buf) / len(buf)))
    return sm


def report(path):
    ser = load(path)
    rpm = ser[RPM]
    if not rpm:
        print('no rpm in', path); return
    t0, t1 = rpm[0][0], rpm[-1][0]
    run = [(t, v) for t, v in rpm if v > 400]
    run_s = sum(1 for _ in run) and (run[-1][0] - run[0][0])
    spd = ser[SPD]
    moving = lambda t: (at(spd, t) or 0) > 5
    print(f'\n=== {path.split("/")[-1]}: {t1 - t0:.0f} s logged, engine running ~{run_s:.0f} s')
    for m in sorted(NAMES):
        s = ser.get(m)
        if not s: print(f'  {NAMES[m]:15s} --'); continue
        v = [x for _, x in s]
        print(f'  {NAMES[m]:15s} n={len(v):6d} min {min(v):8.2f}  p1 {pct(v,1):8.2f}  p50 {pct(v,50):8.2f}  '
              f'p99 {pct(v,99):8.2f}  p99.9 {pct(v,99.9):8.2f}  max {max(v):8.2f}')
    for i, m in enumerate(ROUGH):
        s = ser.get(m, [])
        if s:
            v = [x for _, x in s]
            print(f'  rough C{i+1}       max {max(v):.0f}  >=5: {sum(1 for x in v if x >= 5)}  >=10: {sum(1 for x in v if x >= 10)}  of {len(v)}')
    # lateral / longitudinal while moving
    lat = [(t, v) for t, v in ser[LAT] if moving(t)]
    lon = [(t, v) for t, v in ser[LON] if moving(t)]
    for name, s, tests in (('lateral |g|', lat, [0.3, 0.4, 0.5, 0.6, 0.7]),):
        a = [abs(v) for _, v in s]
        print(f'  {name}: p95 {pct(a,95):.2f} p99 {pct(a,99):.2f} p99.5 {pct(a,99.5):.2f} p99.9 {pct(a,99.9):.2f} max {max(a):.2f}')
        for th in tests:
            ep = episodes(s, lambda x, th=th: abs(x) >= th, hold=0.2)
            print(f'     |lat| >= {th}: {len(ep)} episodes held 0.2 s')
    br = [-v for _, v in lon if v < 0]; ac = [v for _, v in lon if v > 0]
    print(f'  braking g: p99 {pct(br,99):.2f} p99.5 {pct(br,99.5):.2f} p99.9 {pct(br,99.9):.2f} max {max(br):.2f}')
    print(f'  accel g:   p99 {pct(ac,99):.2f} p99.5 {pct(ac,99.5):.2f} p99.9 {pct(ac,99.9):.2f} max {max(ac):.2f}')
    for th in (0.3, 0.4, 0.5, 0.6, 0.7):
        ep = episodes(lon, lambda x, th=th: x <= -th, hold=0.2)
        print(f'     braking >= {th}: {len(ep)} episodes')
    for th in (0.15, 0.2, 0.25, 0.3, 0.35, 0.4):
        ep = episodes(lon, lambda x, th=th: x >= th, hold=0.2)
        print(f'     accel >= {th}: {len(ep)} episodes')
    # grade
    gr = grade_series(ser)
    if gr:
        a = [abs(v) for _, v in gr]
        print(f'  |grade| %: p50 {pct(a,50):.1f} p95 {pct(a,95):.1f} p99 {pct(a,99):.1f} max {max(a):.1f}  (up max {max(v for _,v in gr):.1f}, down min {min(v for _,v in gr):.1f})')
        for th in (6, 8, 10, 12, 15):
            ep = episodes(gr, lambda x, th=th: abs(x) >= th, hold=3.0, gap=0.6)
            print(f'     |grade| >= {th}% held 3 s: {len(ep)} episodes')
    # launch-like: pedal >= x at speed < 20
    ped = ser[PEDAL]
    if ped:
        for th in (50, 60, 70, 80):
            ep = episodes([(t, v) for t, v in ped if (at(spd, t) or 0) < 20], lambda x, th=th: x >= th, hold=0.2)
            print(f'     pedal >= {th} under 20 km/h: {len(ep)} episodes')
        print(f'  pedal max {max(v for _, v in ped):.0f}')
    st = [(t, v) for t, v in rpm if (at(spd, t) or 0) < 3]
    if st:
        print(f'  rpm standing still: p99 {pct([v for _,v in st],99):.0f} max {max(v for _,v in st):.0f}')
    # battery while running above 1000 rpm
    bt = [(t, v) for t, v in ser[BATT] if (at(rpm, t) or 0) > 1000]
    if bt:
        b = [v for _, v in bt]
        print(f'  battery >1000rpm: min {min(b):.2f} p1 {pct(b,1):.2f} p50 {pct(b,50):.2f} max {max(b):.2f}')
        for th in (13.0, 13.3, 13.6):
            ep = episodes(bt, lambda x, th=th: x <= th, hold=5.0)
            print(f'     battery <= {th} held 5 s: {len(ep)} episodes')
    kn = ser[KN]
    if kn:
        for th in (-1.0, -1.5, -2.0, -2.5, -3.0, -4.0):
            ep = episodes(kn, lambda x, th=th: x <= th, hold=0.0, gap=1.0)
            ep3 = episodes(kn, lambda x, th=th: x <= th, hold=0.3, gap=1.0)
            print(f'     fine knock <= {th}: {len(ep)} episodes ({len(ep3)} held 0.3 s)')
    print(f'  coolant time >= 95: {sum(1 for _,v in ser[ECT] if v>=95)} samples of {len(ser[ECT])}')


for p in sys.argv[2:]:
    report(p)
