"""What the rules would see on the car: every value the master publishes, decoded
from candump logs with the car's own settings, and the distributions and
episodes the screens' rules are tuned on - or, with --layout, a layout's own
rules and lamps played over the drive.

A drive log is canrec.py's output (a raw recording or a black box from the portal's
Bus tab); the settings file is the master's own (portal Settings > Device > Download).
What the shipped layouts' thresholds rest on (scripts/make_layouts.py): G across, braking
and speeding up, the road grade the master would work out, coolant, CVT fluid, the
charging voltage, fine knock, the roughness, the pedal and the throttle.

A value the master asks for is repeated to the displays until its next reading, so
one reading "holds" for as long as that takes - 4 to 8 s for this car's SSM2 values
until 2026-12-23. A rule's hold_ms and a lamp's debounce_ms count that time: judge
them with --layout, which holds each reading as the displays do.

usage: python master/tools/drive_stats.py settings.json drive.log [more.log ...]
       python master/tools/drive_stats.py settings.json --layout layout.json drive.log [more.log ...]
"""
import bisect, json, math, sys
from collections import defaultdict

SIG = defaultdict(list)           # can id -> [(metric, decoder)]
SSM = {}                          # address -> (metric, scale, offset)
TTL = 10.0                        # how long the master repeats a value (metric_ttl_ms)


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


def table_decoder(s):
    """a signal with a value table: its code from the listed bits (bit i the i-th), else its field"""
    bits = s.get('bits') or range(s['start'], s['start'] + s['len'])
    table = {a: b for a, b in s['map']}
    def f(d):
        if len(d) < 8: return None
        w = int.from_bytes(d, 'little')
        return table.get(sum((w >> b & 1) << i for i, b in enumerate(bits)))
    return f


def setup(cfg):
    global TTL
    SIG.clear(); SSM.clear()
    TTL = cfg.get('metric_ttl_ms', 1000) / 1000
    for s in cfg['signals']:
        if s.get('mode', 0) == 0: continue
        dec = table_decoder(s) if s.get('map') else None if s.get('bits') else can_decoder(s)
        if dec: SIG[s['can_id']].append((s['metric'], dec))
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


def shown(s, test, hold=0.0):
    """[(from, to)]: when the displays showed a value test() passes, each reading held until the
    next (or for TTL), for at least `hold` s"""
    out = []
    for k, (t, v) in enumerate(s):
        if not test(v): continue
        end = min(s[k + 1][0], t + TTL) if k + 1 < len(s) else t
        if out and t <= out[-1][1] + 1e-6: out[-1][1] = end
        else: out.append([t, end])
    return [(a, b) for a, b in out if b - a >= hold]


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
            ep = shown(bt, lambda x, th=th: x <= th, hold=5.0)
            print(f'     battery <= {th} shown 5 s: {len(ep)} times')
    kn = ser[KN]
    if kn:
        for th in (-1.0, -1.5, -2.0, -2.5, -3.0, -4.0):
            ep = shown(kn, lambda x, th=th: x <= th)
            print(f'     fine knock <= {th}: {sum(1 for _, v in kn if v <= th)} of {len(kn)} readings, shown {len(ep)} times'
                  + (f', {sum(b - a for a, b in ep):.0f} s in all, {max(b - a for a, b in ep):.0f} s the longest' if ep else ''))
    print(f'  coolant time >= 95: {sum(1 for _,v in ser[ECT] if v>=95)} samples of {len(ser[ECT])}')


# ── a layout's rules and lamps, as the display runs them (AutoScreen.cpp, Telltales.cpp) ──
CLEAR_MS, ENGINE_RPM, ENGINE_SETTLE_MS = 1000, 400, 3000
LEVER, GEAR, GEAR_M, REVERSE, DOOR = 0x100F, 0x1005, 0x1016, 0x1208, 0x1204
DOORS = (0x1210, 0x1211, 0x1212, 0x1213)
CMP = {'>': lambda a, b: a > b, '<': lambda a, b: a < b, '>=': lambda a, b: a >= b, '<=': lambda a, b: a <= b,
       '==': lambda a, b: round(a) == round(b), '!=': lambda a, b: round(a) != round(b)}
# The lamps of Telltales::loadDefaults() that watch a figure: metric, rule, threshold, hysteresis,
# only with the engine running, debounce, hold.
LAMPS = {'charging': (BATT, 'below', 12.0, 0.5, True, 5000, 0), 'coolant_hot': (ECT, 'above', 110.0, 3.0, False, 2000, 0),
         'coolant_cold': (ECT, 'below', 45.0, 3.0, False, 0, 0), 'low_fuel': (FUEL, 'below', 12.0, 3.0, False, 10000, 0),
         'knock': (0x2001, 'below', -3.0, 0.5, False, 0, 3000)}


def num(x):
    return int(x, 0) if isinstance(x, str) else int(x)


class Held:
    """a metric as the display has it: the last reading, for TTL"""
    def __init__(self, s): self.s, self.i = s, -1
    def at(self, t):
        while self.i + 1 < len(self.s) and self.s[self.i + 1][0] <= t: self.i += 1
        return self.s[self.i][1] if self.i >= 0 and t - self.s[self.i][0] < TTL else None


class Rules:
    """AutoScreens::tick(), rule for rule"""
    def __init__(self, screens):
        self.rules, self.cur, self.back, self.shown_ms, self.off, self.off_ms = [], -1, 0, 0, False, 0
        for i, s in enumerate(screens):
            if s.get('show_when'):
                self.rules.append(dict(screen=i, when=s['show_when'], now=s.get('back_now_when', []), any=s.get('match') == 'any',
                                       hold=min(s.get('hold_ms', 250), 10000), max=s.get('max_s', 0) * 1000,
                                       back=s.get('back_after_s', 10) * 1000, on=False, was=False, pending=False, since=0,
                                       mask=0, acked=0, dismissed=False, clearing=False, clear_ms=0))

    def leave(self, active, now):
        nxt = next((i for i, r in enumerate(self.rules) if i != self.cur and r['on']), -1)
        self.off, self.cur = False, nxt
        if nxt < 0: return self.back
        self.shown_ms = now
        return self.rules[nxt]['screen']

    def tick(self, active, now, holds):
        for r in self.rules:
            hit = [holds(c) for c in r['when']]
            mask = r['mask'] = sum(1 << k for k, h in enumerate(hit) if h)
            if r['dismissed']:
                if not mask:
                    if not r['clearing']: r['clearing'], r['clear_ms'] = True, now
                    elif now - r['clear_ms'] >= CLEAR_MS: r['dismissed'], r['acked'], r['clearing'] = False, 0, False
                else:
                    r['clearing'] = False; r['acked'] &= mask
            want = (mask & ~r['acked'] if r['dismissed'] else mask) != 0 if r['any'] else not r['dismissed'] and all(hit)
            if not want: r['pending'] = r['on'] = False
            elif not r['on']:
                if not r['pending']: r['pending'], r['since'] = True, now
                if now - r['since'] >= r['hold']: r['on'] = True
        to = active
        if self.cur >= 0:
            c = self.rules[self.cur]
            if c['on']:
                self.off = False
                if c['max'] and now - self.shown_ms >= c['max']:
                    c.update(dismissed=True, acked=c['mask'], clearing=False, on=False, was=False, pending=False)
                    to = self.leave(active, now)
            else:
                if not self.off: self.off, self.off_ms = True, now
                if any(holds(b) for b in c['now']) or now - self.off_ms >= c['back']: to = self.leave(active, now)
        taken = False
        for i, r in enumerate(self.rules):
            rose, r['was'] = r['on'] and not r['was'], r['on']
            if not rose or taken or i == self.cur or (self.cur < 0 and r['screen'] == to): continue
            if self.cur < 0: self.back = to
            self.cur, self.shown_ms, self.off, to, taken = i, now, False, r['screen'], True
        return to


def play(layout, path):
    """how often, when and for how long each rule brings its screen up and each lamp lights"""
    ser = load(path)
    if not ser[RPM]:
        print('no rpm in', path); return {}
    ser[0x1023] = grade_series(ser)
    val = {m: Held(s) for m, s in ser.items() if s}
    now_s = [0.0]
    v = lambda m: val[m].at(now_s[0]) if m in val else None

    def holds(c):
        if 'gear' in c:
            a = b = None
            if (v(REVERSE) or 0) >= 0.5: a = 'R'
            else:
                a = chr(round(v(LEVER))) if v(LEVER) else None
                if a == 'M' and v(GEAR_M): b = str(round(v(GEAR_M)) & 7)
                elif v(GEAR) is not None: b = 'R' if v(GEAR) < 0 else 'N' if round(v(GEAR)) == 0 else str(round(v(GEAR)))
            if a is None and b is None: return False
            return (c['gear'] in (a, b)) != (c.get('op') == '!=')
        m = num(c['metric_id'])
        x = v(m)
        if m == DOOR and x is None:
            d = [v(k) for k in DOORS if v(k) is not None]
            x = max(d) if d else None
        return x is not None and CMP[c.get('op', '>')](x, c['value'])

    lamps = []
    for key, o in (layout.get('warnings', {}).get('lamps') or {}).items():
        d = LAMPS.get(key, (None, 'on', 0, 0, False, 0, 0))
        if not isinstance(o, dict) or not (o.get('metric_id') or d[0]): continue
        lamps.append(dict(name=o.get('title') or key, m=num(o.get('metric_id', d[0])), rule=o.get('rule', d[1]),
                          th=o.get('threshold', d[2]), hy=o.get('hysteresis', d[3]), engine=o.get('engine', d[4]),
                          deb=o.get('debounce_ms', d[5]), hold=o.get('hold_ms', d[6]), cond=False, since=None, last=None,
                          on=False, log=[]))
    names = [s.get('id') or s['type'] for s in layout['screens']]
    rules, active, log = Rules(layout['screens']), 0, defaultdict(list)
    t0, t1, engine = ser[RPM][0][0], ser[RPM][-1][0], None
    step = 0.05
    for k in range(int((t1 - t0) / step)):
        now_s[0] = t = t0 + k * step
        ms = round((t - t0) * 1000)
        to = rules.tick(active, ms, holds)
        if to != active:
            if log[active] and log[active][-1][1] is None: log[active][-1][1] = t
            if rules.cur >= 0: log[to].append([t, None])
            active = to
        rpm = v(RPM)
        engine = (engine if engine is not None else ms) if rpm is not None and rpm > ENGINE_RPM else None
        for l in lamps:
            x = v(l['m'])
            c = x is not None and {'below': lambda: x < l['th'] + l['hy'] if l['cond'] else x <= l['th'],
                                   'above': lambda: x > l['th'] - l['hy'] if l['cond'] else x >= l['th'],
                                   'on': lambda: x >= 0.5, 'off': lambda: x < 0.5}[l['rule']]()
            if l['engine'] and (engine is None or ms - engine < ENGINE_SETTLE_MS): c = False
            l['cond'] = c
            l['since'] = None if not c else ms if l['since'] is None else l['since']
            held = c and ms - l['since'] >= l['deb']
            if held: l['last'] = ms
            on = held or (l['on'] and ms - l['last'] < l['hold'])
            if on and not l['on']: l['log'].append([t, None])
            if l['on'] and not on: l['log'][-1][1] = t
            l['on'] = on
    out = {}
    print(f'\n=== {path.split("/")[-1]}: {t1 - t0:.0f} s')
    for kind, key, times in ([('screen', names[r['screen']], log[r['screen']]) for r in rules.rules] +
                             [('lamp', l['name'], l['log']) for l in lamps]):
        sec = sum((b if b is not None else t1) - a for a, b in times)
        out[key] = (len(times), sec)
        print(f'  {kind:6s} {key:14s} ' + (f'{len(times)} times, {sec:.0f} s ({100 * sec / (t1 - t0):.0f} %), at '
                                           + ', '.join(f'{a - t0:.0f}' for a, _ in times[:12]) + ' s' if times else '-'))
    return out


def main(argv):
    if len(argv) < 2: sys.exit(__doc__)
    setup(json.load(open(argv[0], encoding='utf-8')))
    if argv[1] == '--layout':
        layout = json.load(open(argv[2], encoding='utf-8'))
        for p in argv[3:]: play(layout, p)
    else:
        for p in argv[1:]: report(p)


if __name__ == '__main__':
    main(sys.argv[1:])
