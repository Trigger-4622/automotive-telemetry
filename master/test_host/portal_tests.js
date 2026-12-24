#!/usr/bin/env node
/*
 * The portal's teach-by-doing analysis, run in Node on made-up bus traffic.
 *
 *     node master/test_host/portal_tests.js
 *
 * run.py runs it after the simulator scenarios (as "portal_teach"). The code
 * under test is the page's own: every block of tools/portal_page.html marked
 * teach-core is pure - payloads in, candidates out - and is evaluated here
 * unchanged, so what passes here is what the phone runs.
 *
 * The traffic is made the way the page sees it: a frame every few
 * milliseconds on the car's clock, and the phone asking /api/bus?e=1 over and
 * over - each answer a snapshot of the last payload of each identifier and the
 * master's per-bit flip counters, taken while the master serves it - and
 * filing each answer with the page's own teachSlot.
 */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const page = fs.readFileSync(path.join(__dirname, '..', 'tools', 'portal_page.html'), 'utf8');
const core = [...page.matchAll(/\/\*<teach-core>\*\/([\s\S]*?)\/\*<\/teach-core>\*\//g)].map(m => m[1]).join('\n');
if (!core) { console.log('FAIL: no teach-core block in portal_page.html'); process.exit(1); }
const T = {};
vm.createContext(T);
vm.runInContext(core + '\n;globalThis.__x={teachFind,teachBits,teachPositions,teachTurns,teachSlot,teachPlan,posValue,posLabel,extract,hb,TEACH_MIN_READS,' +
    'motionRef,teachFindMotion,dtcName,testsText,tlgToCsv,settingsFrom};', T);
const { teachFind, teachSlot, teachPlan, posValue, posLabel, TEACH_MIN_READS, motionRef, teachFindMotion, dtcName, testsText, tlgToCsv,
        settingsFrom, hb } = T.__x;

let failures = 0;
function check(ok, what, info) {
    console.log(`${ok ? '  ok  ' : '  FAIL'} ${what}${info ? ' - ' + info : ''}`);
    if (!ok) failures++;
}

/** A tiny deterministic random source, so every run sees the same traffic. */
function rng(seed) {
    let s = seed >>> 0;
    return () => { s = (s * 1664525 + 1013904223) >>> 0; return s / 4294967296; };
}

/**
 * One teach session. @p steps: [{key, ms}] in order. @p frame(tMs, n, key)
 * returns {id: payload bytes} for the frames on the bus at that moment (called
 * every @p frameMs), @p key being the step the driver is acting on - @p react
 * ms behind the page's. The phone asks as teachStart does: a request, its
 * answer @p latency(k) ms later (a snapshot taken half-way, while the master
 * serves it; past @p deadline ms the page gives up on it), the next one no sooner
 * than @p pollMs after the last, from @p start on. Each answer is filed with
 * the page's teachSlot, which drops the first @p skipMs of every step and
 * anything answered after its step ended. @p edges false = a master without
 * flip counters.
 */
function session(steps, frame, { frameMs = 20, pollMs = 150, skipMs = 1500, edges = true,
                                 latency = () => 40, react = 0, start = 0, deadline = 1500 } = {}) {
    const durs = steps.map(s => s.ms), total = durs.reduce((a, b) => a + b, 0);
    const keyAt = t => { let s = 0; for (const st of steps) { s += st.ms; if (t < s) return st.key; } return steps[steps.length - 1].key; };
    const S = {};
    steps.forEach(s => S[s.key] = []);
    const last = {}, flips = {};
    let n = 0, k = 0, tq = start, lat = latency(0), snap = null;
    for (let t = 0; t < total; t++) {
        if (t % frameMs === 0) {
            const f = frame(t, n++, keyAt(Math.max(0, t - react)));
            for (const [id, bytes] of Object.entries(f)) {
                const prev = last[id];
                const fl = flips[id] || (flips[id] = new Array(64).fill(0));
                if (prev)
                    for (let b = 0; b < 8; b++) {
                        const x = (prev[b] || 0) ^ (bytes[b] || 0);
                        for (let q = 0; q < 8; q++) if ((x >> q) & 1) fl[8 * b + q] = (fl[8 * b + q] + 1) & 255;
                    }
                last[id] = bytes.slice();
            }
        }
        if (t < tq) continue;
        if (lat <= deadline && snap === null && t >= tq + lat / 2)
            snap = new Map(Object.keys(last).map(id => [+id, { b: last[id].slice(), e: edges ? flips[id].slice() : null }]));
        const done = tq + Math.min(lat, deadline);
        if (t >= done) {
            if (lat <= deadline && snap) {
                const i = teachSlot(durs, skipMs, tq, done);
                if (i >= 0) S[steps[i].key].push(snap);
            }
            tq = Math.max(tq + pollMs, done);
            lat = latency(++k);
            snap = null;
        }
    }
    return S;
}
const setBit = (b, bit, v) => { if (v) b[bit >> 3] |= 1 << (bit & 7); else b[bit >> 3] &= ~(1 << (bit & 7)); };
/* The page's steps for On / off. */
const OFF_ON_OFF = [{ key: 'A', ms: 5000 }, { key: 'B', ms: 6000 }, { key: 'C', ms: 5000 }];
const ABC = ['A', 'B', 'C'];

console.log('--- which step a reading counts for');
{
    const d = [5000, 6000, 5000];
    check(teachSlot(d, 1500, 1400, 1450) === -1, 'asked in the first 1.5 s of a step: not read');
    check(teachSlot(d, 1500, 1500, 1600) === 0, 'asked and answered inside the step: that step');
    check(teachSlot(d, 1500, 4900, 5100) === -1, 'answered after the step ended: dropped, not filed under the next');
    check(teachSlot(d, 1500, 6600, 6700) === 1, 'the next step once its first 1.5 s have gone');
    check(teachSlot(d, 1500, 7000, 11000) === 1 && teachSlot(d, 1500, 7000, 11001) === -1, 'up to the last millisecond of it');
    check(teachSlot(d, 1500, 16000, 16010) === -1, 'after the last step: nothing');
}

/*
 * The car's body frame 0x351: light switch (bit 43), high beam (bit 42), and
 * a rolling counter in the low nibble of byte 7 that ticks every frame - the
 * kind of bit that must never be taken for a switch. The left turn signal is
 * the flasher's own output on bit 40: on about 0.35 s, off 0.35 s, only while
 * the lever is on (step B).
 */
function bodyFrame(flashMs = 714) {
    return (t, n, step) => {
        const b = [0x10, 0, 0, 0, 0, 0x08, 0, n & 0x0F];
        const lampOn = step === 'B' && (t % flashMs) < flashMs / 2;
        setBit(b, 40, lampOn);
        return { 0x351: b, 0x231: [n & 0xFF, 0x03, 0, 0, 0, 0, 0, 0] };
    };
}

console.log('--- turn signal that flashes');
{
    const r = teachFind('bit', session(OFF_ON_OFF, bodyFrame()), ABC);
    const hit = r.find(x => x.id === 0x351 && x.s === 40);
    check(!!hit, 'the flashing bit is found', JSON.stringify(r.map(x => [x.id.toString(16), x.s, +x.score.toFixed(2)])));
    check(hit && r[0] === hit, 'and ranked first');
    check(hit && hit.blink >= 3, 'as flashing, with its flashes counted', hit && `flashed ${hit.blink}`);
    check(hit && !hit.inv, 'not inverted');
    check(!r.some(x => x.id === 0x351 && x.s >= 56), 'the rolling counter is not taken for it');
    check(!r.some(x => x.id === 0x231), 'nor anything in the engine frame');
}

console.log('--- flashing, a driver who is slow to switch it on and off');
{
    // 2 s late with each change: the lamp still flashes into the first half
    // second of the OFF step's reading window.
    const r = teachFind('bit', session(OFF_ON_OFF, bodyFrame(), { react: 2000 }), ABC);
    check(r.some(x => x.id === 0x351 && x.s === 40 && x.blink), 'still found', JSON.stringify(r.map(x => [x.id.toString(16), x.s])));
}

console.log('--- flashing, a master that answers slowly and unevenly');
{
    // 60 ms to 1.2 s per answer: fewer readings, still enough.
    let found = 0, thin = 0;
    for (let seed = 1; seed <= 10; seed++) {
        const rnd = rng(seed);
        const S = session(OFF_ON_OFF, bodyFrame(), { latency: () => 60 + Math.floor(rnd() * 1140) });
        if (ABC.some(k => S[k].length < TEACH_MIN_READS)) { thin++; continue; }
        const r = teachFind('bit', S, ABC);
        if (r[0] && r[0].id === 0x351 && r[0].s === 40) found++;
    }
    check(thin === 0 && found === 10, 'the lamp\'s bit is found first, every time', `${found} of 10, ${thin} too thin`);
}

console.log('--- a master slower still: never a wrong answer without a warning');
{
    // Up to 2 s per answer, a quarter of them given up on: most runs end with
    // a step under TEACH_MIN_READS readings, which the page reports as too
    // slow. Two readings in a step can make a slow counter bit look like a
    // switch - which is why it says so rather than trusting the answer.
    let wrong = 0, warned = 0, right = 0;
    for (let seed = 1; seed <= 30; seed++) {
        const rnd = rng(seed);
        const S = session(OFF_ON_OFF, bodyFrame(), { latency: () => 60 + Math.floor(rnd() * 1940) });
        if (ABC.some(k => S[k].length < TEACH_MIN_READS)) { warned++; continue; }
        const r = teachFind('bit', S, ABC);
        if (r[0] && r[0].id === 0x351 && r[0].s === 40) right++; else wrong++;
    }
    check(wrong === 0, 'every run is either right or reported as too slow', `${right} right, ${warned} reported, ${wrong} wrong`);
}

console.log('--- flashing, polled exactly once a flash (every payload the phone sees is dark)');
{
    // One request per flash, each answer taken in the dark half: the payloads
    // show the lamp off throughout, and only the master's counters see it.
    const S = session(OFF_ON_OFF, bodyFrame(714), { pollMs: 714, frameMs: 7, start: 400 });
    const B = S.B.map(p => p.get(0x351).b);
    check(B.length >= 3 && B.every(b => ((b[5] >> 0) & 1) === 0), 'the snapshots never catch the lamp lit', `${B.length} snapshots`);
    const r = teachFind('bit', S, ABC);
    check(r.some(x => x.id === 0x351 && x.s === 40 && x.blink), 'the flip counters still find it');
}

console.log('--- flashing, from a master without flip counters');
{
    const r = teachFind('bit', session(OFF_ON_OFF, bodyFrame(), { edges: false }), ABC);
    check(r.some(x => x.id === 0x351 && x.s === 40 && x.blink), 'found from the payloads alone');
}

console.log('--- the lever itself: a steady bit, as before');
{
    const S = session(OFF_ON_OFF, (t, n, step) => {
        const b = [0, 0, 0, 0, 0, 0x08, 0, n & 0x0F];
        setBit(b, 44, step === 'B');
        return { 0x351: b };
    });
    const r = teachFind('bit', S, ABC);
    const hit = r.find(x => x.id === 0x351 && x.s === 44);
    check(hit && !hit.blink && hit.score >= 0.99, 'a steady switch is found as a switch', JSON.stringify(hit));
    check(r.length === 1, 'and nothing else', `${r.length} results`);
}

console.log('--- a bit that flips all the time is not a switch');
{
    const S = session(OFF_ON_OFF, (t, n) => {
        const b = [0, 0, 0, 0, 0, 0, 0, 0];
        setBit(b, 3, (t % 500) < 250);          // a 2 Hz status bit, on and off in every step
        return { 0x4B1: b };
    });
    check(teachFind('bit', S, ABC).length === 0, 'nothing reported');
}

/*
 * The indicators in one run, as the page asks: off, left, off, right, off,
 * hazard lights, off. Frame 0x282 carries the left lamp (bit 12) and the right
 * lamp (bit 13) - the flasher's outputs, lit 0.35 s in every 0.7 s - and bit
 * 20, which flashes for either side (the tick-tock relay). Frame 0x3B1 has the
 * stalk, held left (bit 1) or right (bit 2) while it is, and the hazard
 * switch (bit 8). Byte 7 of 0x282 is a rolling counter, bit 30 a 2 Hz status
 * bit that never stops.
 */
const TURN_STEPS = [{ key: 'A', ms: 5000 }, { key: 'L', ms: 6000 }, { key: 'B', ms: 5000 }, { key: 'R', ms: 6000 },
                    { key: 'C', ms: 5000 }, { key: 'H', ms: 6000 }, { key: 'D', ms: 5000 }];
function indicatorFrames({ lamps = true, flashMs = 700 } = {}) {
    return (t, n, step) => {
        const lit = (t % flashMs) < flashMs / 2;
        const left = step === 'L' || step === 'H', right = step === 'R' || step === 'H';
        const a = [0, 0, 0, 0, 0, 0, 0, n & 0xFF], s = [0, 0, 0, 0, 0, 0, 0, 0];
        if (lamps) { setBit(a, 12, left && lit); setBit(a, 13, right && lit); }
        setBit(a, 20, (left || right) && lit);
        setBit(a, 30, (t % 500) < 250);
        setBit(s, 1, step === 'L');
        setBit(s, 2, step === 'R');
        setBit(s, 8, step === 'H');
        return { 0x282: a, 0x3B1: s };
    };
}
const role = (r, k) => r.filter(x => x.role === k);

console.log('--- left, right and hazard lights in one run');
{
    const r = teachFind('turn', session(TURN_STEPS, indicatorFrames()));
    const L = role(r, 'L'), R = role(r, 'R'), H = role(r, 'H'), both = role(r, 'both');
    check(L[0] && L[0].id === 0x282 && L[0].s === 12 && L[0].how === 'flash' && L[0].metric === 0x1201,
          'left: the left lamp, flashing, as the left turn signal', JSON.stringify(L[0]));
    check(R[0] && R[0].id === 0x282 && R[0].s === 13 && R[0].how === 'flash' && R[0].metric === 0x1202,
          'right: the right lamp, as the right turn signal', JSON.stringify(R[0]));
    check(H[0] && H[0].id === 0x3B1 && H[0].s === 8 && H[0].how === 'held' && H[0].metric === 0x120C,
          'hazard lights: their switch', JSON.stringify(H[0]));
    check(L.some(x => x.id === 0x3B1 && x.s === 1 && x.how === 'held'), 'the stalk held left comes second for the left');
    check(R.some(x => x.id === 0x3B1 && x.s === 2 && x.how === 'held'), '...and held right for the right');
    check(both.length === 1 && both[0].s === 20 && both[0].metric === undefined,
          'the bit that flashes for either side is reported, and not offered for either', JSON.stringify(both));
    check(!r.some(x => x.id === 0x282 && (x.s === 30 || x.s >= 56)), 'no counter, no status bit');
    const order = r.map(x => x.role).join('');
    check(/^L+R+H+(both)*$/.test(order), 'grouped left, right, hazard, then either', order);
}

console.log('--- the same run with a slow driver and a slow, uneven master');
{
    const rnd = rng(11);
    const S = session(TURN_STEPS, indicatorFrames(), { react: 1300, latency: () => 60 + Math.floor(rnd() * 1300) });
    const r = teachFind('turn', S);
    check(role(r, 'L')[0] && role(r, 'L')[0].s === 12, 'left still the left lamp', JSON.stringify(role(r, 'L')[0]));
    check(role(r, 'R')[0] && role(r, 'R')[0].s === 13, 'right still the right lamp', JSON.stringify(role(r, 'R')[0]));
    check(role(r, 'H')[0] && role(r, 'H')[0].s === 8, 'hazard still its switch', JSON.stringify(role(r, 'H')[0]));
}

console.log('--- a car that reports only the stalk, the switch and one flasher for both sides');
{
    const r = teachFind('turn', session(TURN_STEPS, indicatorFrames({ lamps: false })));
    check(role(r, 'L')[0] && role(r, 'L')[0].id === 0x3B1 && role(r, 'L')[0].s === 1, 'left: the stalk (the displays flash it)',
          JSON.stringify(role(r, 'L')[0]));
    check(role(r, 'R')[0] && role(r, 'R')[0].s === 2, 'right: the stalk');
    check(role(r, 'both').length === 1 && !role(r, 'L').some(x => x.s === 20), 'the shared flasher is never taken for a side');
}

console.log('--- the indicators from a master without flip counters');
{
    const r = teachFind('turn', session(TURN_STEPS, indicatorFrames(), { edges: false }));
    check(role(r, 'L')[0] && role(r, 'L')[0].s === 12 && role(r, 'R')[0] && role(r, 'R')[0].s === 13,
          'left and right lamps from the payloads alone');
}

/*
 * The indicators on real Subaru traffic: two 2012 Imprezas' "Indicator"
 * captures (CANdid, CC BY 4.0 - traffic/candid_impreza_indicators.json says
 * what was kept). Their left lamp is 0x282 bit 44, the right bit 45; 0x361
 * byte 6 is a number each flash of either side moves (bits 50-52 with it);
 * the hand on the lever nudges the steering angle (0x002 bits 11-12, 0x0D0
 * bits 3-5), and one car's engine frame has a bit (0x140 bit 48) that flips
 * as fast as a lamp for a while. A run is spliced from the capture's own
 * periods in the order they happened - an off stretch from the off period
 * that really followed - with the driver acting late or early by @p lagOn /
 * @p lagOff ms. The captures have no hazard lights: the hazard stretch is a
 * left one with the right lamp lit with it and a stand-in switch (bit 46).
 * The master's census and the phone's polling are modelled as session() does.
 */
const CANDID = JSON.parse(fs.readFileSync(path.join(__dirname, 'traffic', 'candid_impreza_indicators.json'), 'utf8'));
const RUN_STEPS = ['A', 'L', 'B', 'R', 'C', 'H', 'D'];
const RUN_DURS = [7000, 8000, 7000, 8000, 7000, 8000, 7000];   // as teachStart asks
function candidRun(car, { lagOn = 0, lagOff = 0, latency = () => 40, pollMs = 150, skipMs = 1500, deadline = 1500 } = {}) {
    const per = CANDID.cars[car], starts = [];
    let s = 0; for (const d of RUN_DURS) { starts.push(s); s += d; }
    const total = s, frames = [];
    const acts = [[0, 'off0'], [starts[1] + lagOn, 'L'], [starts[2] + lagOff, 'offL'], [starts[3] + lagOn, 'R'],
                  [starts[4] + lagOff, 'offR'], [starts[5] + lagOn, 'H'], [starts[6] + lagOff, 'offH']];
    acts.forEach(([t, what], k) => {
        const end = k + 1 < acts.length ? acts[k + 1][0] : total;
        for (const [ms, id, hx] of per[what]) {
            if (ms >= end - t) break;
            const b = [...Buffer.from(hx, 'hex')];
            if (what === 'H' && id === 0x282) { setBit(b, 45, (b[5] >> 4) & 1); setBit(b, 46, 1); }
            frames.push([t + ms, id, b]);
        }
        if (what === 'offH' || what === 'offL' || what === 'offR' || what === 'off0') {
            // the stand-in hazard switch goes back to rest with the hazard stretch
        }
    });
    frames.sort((a, b) => a[0] - b[0]);
    const S = {}; RUN_STEPS.forEach(k => S[k] = []);
    const last = new Map(), flips = new Map();
    let fi = 0, k = 0, tq = 0, lat = latency(0);
    const feed = upto => {
        for (; fi < frames.length && frames[fi][0] <= upto; fi++) {
            const [, id, d] = frames[fi], p = last.get(id);
            let f = flips.get(id); if (!f) flips.set(id, f = new Array(64).fill(0));
            if (p) for (let b = 0; b < 8; b++) { let x = (p[b] || 0) ^ (d[b] || 0); for (let q = 0; x; q++, x >>= 1) if (x & 1) f[8 * b + q] = (f[8 * b + q] + 1) & 255; }
            last.set(id, d.slice());
        }
    };
    while (tq < total) {
        const done = tq + Math.min(lat, deadline);
        feed(tq + Math.min(lat, deadline) / 2);
        if (lat <= deadline) {
            const i = teachSlot(RUN_DURS, skipMs, tq, done);
            if (i >= 0) S[RUN_STEPS[i]].push(new Map([...last].map(([id, d]) => [id, { b: d.slice(), e: flips.get(id).slice() }])));
        }
        tq = Math.max(tq + pollMs, done); lat = latency(++k);
    }
    return S;
}
const isAt = (r, id, bit) => r && r.id === id && r.s === bit;

console.log('--- the indicators on real Subaru traffic (two 2012 Imprezas)');
for (const car of Object.keys(CANDID.cars)) {
    const r = teachFind('turn', candidRun(car));
    const L = role(r, 'L'), R = role(r, 'R'), H = role(r, 'H');
    check(isAt(L[0], 0x282, 44) && L[0].how === 'flash' && L[0].metric === 0x1201, `car ${car}: left is the left lamp`, JSON.stringify(L[0]));
    check(isAt(R[0], 0x282, 45) && R[0].how === 'flash' && R[0].metric === 0x1202, `car ${car}: right is the right lamp`, JSON.stringify(R[0]));
    check(isAt(H[0], 0x282, 46), `car ${car}: the hazard switch`, JSON.stringify(H[0]));
    // 0x361 byte 6 is a number - 0x75 or 0x76 at rest, down to 0x6E with each
    // flash of either side, a voltage under the lamps' load, it seems. Its
    // bit 50 used to be reported as a flasher for either side.
    check(!r.some(x => x.id === 0x361) && (r.numbers || []).some(x => isAt(x, 0x361, 50)),
          `car ${car}: 0x361 bit 50, part of a number the flashes move, kept apart - not offered for anything`,
          JSON.stringify(r.filter(x => x.id === 0x361)));
    check(!L.concat(R).some(x => x.id === 0x361 || x.id === 0x002 || x.id === 0x0D0 || x.id === 0x140),
          `car ${car}: never the either-side bits, the steering or the engine for a side`,
          L.concat(R).map(x => `${x.role}:${x.id.toString(16)}/${x.s}`).join(' '));
}

console.log('--- real traffic, a driver seconds late or early, a slow and uneven master');
{
    // Before: a driver 2 s late switching off left a few flashes in the OFF
    // step, which threw the lamps out - nothing found, or an either-side bit
    // that pulsed on some flashes offered as one side.
    let ok = 0, wrong = 0, runs = 0;
    for (const car of Object.keys(CANDID.cars))
        for (const [lagOn, lagOff] of [[2000, 2000], [3000, 3000], [3000, 1500], [-2000, -1500], [1500, 3000]])
            for (let seed = 1; seed <= 4; seed++) {
                const rnd = rng(seed * 7 + lagOn);
                const r = teachFind('turn', candidRun(car, { lagOn, lagOff, latency: () => 60 + Math.floor(rnd() * 540) }));
                const L = role(r, 'L')[0], R = role(r, 'R')[0];
                runs++;
                if (isAt(L, 0x282, 44) && isAt(R, 0x282, 45)) ok++;
                else if ((L && !isAt(L, 0x282, 44)) || (R && !isAt(R, 0x282, 45))) wrong++;
            }
    check(ok === runs, 'both lamps found in every run', `${ok} of ${runs}, ${wrong} with a wrong bit first`);
}

/*
 * Other ways a car can send the indicators (the owner's Legacy is not known
 * to send separate lamps): frames built for the page's steps A L B R C H D.
 */
function turnFrames(kind) {
    return (t, n, step) => {
        const lit = (t % 690) < 345, left = step === 'L' || step === 'H', right = step === 'R' || step === 'H';
        const b = [0, 0, 0, 0, 0, 0, 0, n & 0xFF], c = [0, 0, 0, 0, 0, 0, 0, 0];
        if (kind === 'gated') {
            // One flasher for both sides (bit 20) and the side as a bit of its own
            // (bit 22: set for the right), in the same frame.
            setBit(b, 20, (left || right) && lit);
            setBit(b, 22, step === 'R');
        } else if (kind === 'stalkH') {
            // Stalk bits that the hazard lights set as well, and one shared flasher.
            setBit(b, 20, (left || right) && lit);
            setBit(c, 9, left); setBit(c, 10, right);
            return { 0x282: b, 0x3B1: c };
        } else if (kind === 'state') {
            // A 2-bit state: 01 left, 10 right, 11 hazard lights - held, not flashing.
            setBit(c, 16, left); setBit(c, 17, right);
            return { 0x3B1: c, 0x282: b };
        } else if (kind === 'slow') {
            // Separate lamps, but in a frame sent twice a second.
            if (n % 25) return {};
            setBit(c, 4, left && lit); setBit(c, 5, right && lit);
            return { 0x4B1: c };
        } else if (kind === 'counterNibble') {
            // The lamps in the high nibble of byte 1, a rolling counter in its low one.
            b[1] = n & 0x0F;
            setBit(b, 12, left && lit); setBit(b, 13, right && lit);
        } else if (kind === 'loadValue') {
            // The lamps, and in another frame a value that jitters between 61 and
            // 64 at rest and reaches 63 and 66 with each flash of either side (the
            // lamps' load) - the owner's 0x432 byte 5.
            setBit(b, 12, left && lit); setBit(b, 13, right && lit);
            const h = (Math.imul(n, 2654435761) >>> 0) % 7, v = h === 0 ? 61 : 64;
            return { 0x282: b, 0x432: [0x81, 0x09, 0xFA, 0, 0x1F, v + ((left || right) && lit && h % 2 ? 2 : 0), 0xFF, 0x3F] };
        } else if (kind === 'nudge') {
            // The lamps, and the steering angle's low bits moved by the hand on
            // the lever while it is on (left: 0x002 rises by 3, right: by 5).
            setBit(b, 12, left && lit); setBit(b, 13, right && lit);
            const st = step === 'L' ? 3 : step === 'R' ? 5 : 0;
            return { 0x282: b, 0x002: [0x10, st, 0, 0, 0, 0, 0, 0] };
        }
        return { 0x282: b, 0x3B1: c };
    };
}
const TURN_RUN = RUN_STEPS.map((key, i) => ({ key, ms: RUN_DURS[i] }));

console.log('--- one flasher for both sides and the side as a bit beside it');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('gated')));
    const L = role(r, 'L')[0], R = role(r, 'R')[0];
    check(L && L.how === 'gated' && L.id === 0x282 && String(L.bits) === '20,22' && JSON.stringify(L.map) === '[[0,0],[1,1],[2,0],[3,0]]',
          'left: the flasher while the side bit is clear', JSON.stringify(L));
    check(R && R.how === 'gated' && String(R.bits) === '20,22' && JSON.stringify(R.map) === '[[0,0],[1,0],[2,0],[3,1]]',
          'right: the flasher while it is set (it flashes with the car, ahead of the bit held)', JSON.stringify(R));
    check(role(r, 'R').some(x => x.how === 'held' && x.s === 22), 'the side bit itself still offered for the right, after it');
}

console.log('--- side bits the hazard lights set too');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('stalkH')));
    check(isAt(role(r, 'L')[0], 0x3B1, 9) && role(r, 'L')[0].heldH, 'left: its bit, held, with the hazard lights as well', JSON.stringify(role(r, 'L')[0]));
    check(isAt(role(r, 'R')[0], 0x3B1, 10), 'right: its bit', JSON.stringify(role(r, 'R')[0]));
}

console.log('--- a 2-bit state: left, right, both for the hazard lights');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('state')));
    check(isAt(role(r, 'L')[0], 0x3B1, 16) && isAt(role(r, 'R')[0], 0x3B1, 17), 'its two bits, one for each side',
          JSON.stringify([role(r, 'L')[0], role(r, 'R')[0]]));
}

console.log('--- separate lamps in a frame sent twice a second');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('slow')));
    check(isAt(role(r, 'L')[0], 0x4B1, 4) && isAt(role(r, 'R')[0], 0x4B1, 5), 'both lamps', JSON.stringify(r.map(x => [x.role, x.id.toString(16), x.s, x.how])));
}

console.log('--- the steering nudged by the hand on the lever is not a switch');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('nudge')));
    check(isAt(role(r, 'L')[0], 0x282, 12) && isAt(role(r, 'R')[0], 0x282, 13), 'the lamps', JSON.stringify(r.map(x => [x.role, x.id.toString(16), x.s, x.how])));
    check(!r.some(x => x.id === 0x002), 'nothing from the steering angle');
}

console.log('--- lamps beside a rolling counter in their byte');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('counterNibble')));
    check(isAt(role(r, 'L')[0], 0x282, 12) && isAt(role(r, 'R')[0], 0x282, 13), 'both lamps', JSON.stringify(r.map(x => [x.role, x.id.toString(16), x.s, x.how])));
    check(!(r.numbers || []).length, 'the counter does not make their byte a number', JSON.stringify(r.numbers));
}

console.log('--- a value the lamps\' load moves is not a lamp');
{
    const r = teachFind('turn', session(TURN_RUN, turnFrames('loadValue')));
    check(isAt(role(r, 'L')[0], 0x282, 12) && isAt(role(r, 'R')[0], 0x282, 13), 'the lamps', JSON.stringify(r.map(x => [x.role, x.id.toString(16), x.s, x.how])));
    check(!r.some(x => x.id === 0x432), 'nothing from the value', JSON.stringify(r.filter(x => x.id === 0x432)));
}

/*
 * The owner's 2010 Legacy, its indicator run of 2026-11-19 (traffic/
 * legacy_2010_teach_turn.json, three of its identifiers). No frame on the
 * OBD port's bus follows the lamps; 0x432 byte 5 is a value at 61 or 64 that
 * reaches 63 and 66 with the right indicator's and the hazard lights'
 * flashes, and its bit 41 - quiet through the left step - was offered as the
 * right lamp, which then flashed with either side.
 */
console.log("--- the owner's 2010 Legacy: only a number moved with the indicators");
{
    const run = JSON.parse(fs.readFileSync(path.join(__dirname, 'traffic', 'legacy_2010_teach_turn.json'), 'utf8'));
    const keys = run.steps.map(x => x[0]), S = {};
    keys.forEach(k => S[k] = []);
    for (const x of run.reads)
        S[keys[x.step]].push(new Map(x.c.map(([id, d, e]) => [id, { b: hb(d), e: hb(e.padEnd(128, '0')) }])));
    const r = teachFind('turn', S, keys);
    check(!r.length, 'nothing offered', JSON.stringify(r.map(x => [x.role, x.id.toString(16), x.s, x.how])));
    check((r.numbers || []).some(x => x.id === 0x432 && x.s === 41), '0x432 bit 41 kept apart as part of a number', JSON.stringify(r.numbers));
}

/*
 * The gear lever. The transmission's frame 0x252 carries the position in bits
 * 52-54 (byte 6): P 0, R 1, N 2, D 4 - bit 55 beside it is a constant, and
 * byte 7 a rolling counter. Five seconds per position, the first 1.5 s not
 * read (the lever is moving).
 */
const PRND = ['P', 'R', 'N', 'D'];
const posSteps = toks => toks.map((t, i) => ({ key: 'p' + i, ms: 5000 }));
const posKeys = toks => toks.map((t, i) => 'p' + i);
function leverFrame(code) {
    return (t, n, step) => {
        const j = +step.slice(1);
        const b = [0x40, 0x80, 0, 0, 0, 0, 0x80, n & 0xFF];
        b[6] |= code[j] << 4;
        return { 0x252: b, 0x351: [0, 0, 0, 0, 0, 0x08, 0, n & 0x0F] };
    };
}

console.log('--- gear lever positions in one field');
{
    const S = session(posSteps(PRND), leverFrame([0, 1, 2, 4]));
    const r = teachFind('pos', S, posKeys(PRND), PRND);
    const f = r[0];
    check(f && f.id === 0x252 && f.codes, 'the combination is found first', JSON.stringify(r[0]));
    check(f && JSON.stringify(f.bits) === '[52,53,54]', 'bits 52-54: every bit that moved, and no more', f && JSON.stringify(f.bits));
    check(f && JSON.stringify(f.codes) === '[0,1,2,4]', 'with each position\'s code', f && JSON.stringify(f.codes));
    const map = f ? f.codes.map((c, g) => [c, posValue(0x100F, f.names[g], g)]) : [];
    check(JSON.stringify(map) === '[[0,80],[1,82],[2,78],[4,68]]', 'the table it saves: code to the letter\'s code', JSON.stringify(map));
    check(map.map(p => posLabel(0x100F, p[1])).join('') === 'PRND', 'which reads back as P R N D');
    check(r.length === 1, 'and it is the only answer: nothing per position, nothing from the body frame', `${r.length} results`);
}

console.log('--- all in one byte, scattered, beside bits that do other things');
{
    // Byte 6: P bit 48, R bit 50, N bit 53, D bit 55. Bit 49 is always set,
    // bit 51 flickers (2 Hz) - neither is part of the lever.
    const S = session(posSteps(PRND), (t, n, step) => {
        const j = +step.slice(1);
        const b = [0, 0, 0, 0, 0, 0, 0x02, n & 0xFF];
        setBit(b, [48, 50, 53, 55][j], 1);
        setBit(b, 51, (t % 500) < 250);
        return { 0x252: b };
    });
    const r = teachFind('pos', S, posKeys(PRND), PRND);
    const f = r[0];
    check(f && JSON.stringify(f.bits) === '[48,50,53,55]', 'the combination is those four bits, not the byte',
          f && JSON.stringify(f.bits));
    check(f && JSON.stringify(f.codes) === '[1,2,4,8]', 'one bit each', f && JSON.stringify(f.codes));
}

console.log('--- the positions spread over several bytes: still one value');
{
    // P on bit 8, R on bit 54, N as bit 15 held LOW only in N, D on bit 33.
    const spread = (t, n, step) => {
        const j = +step.slice(1);
        const b = [0, 0x80, 0, 0, 0, 0, 0, n & 0xFF];
        setBit(b, 8, j === 0);
        setBit(b, 54, j === 1);
        setBit(b, 15, j !== 2);
        setBit(b, 33, j === 3);
        return { 0x252: b };
    };
    const r = teachFind('pos', session(posSteps(PRND), spread), posKeys(PRND), PRND);
    check(r.length === 1 && r[0].codes, 'one combination, not one switch per position', `${r.length} results`);
    const f = r[0];
    check(f && JSON.stringify(f.bits) === '[8,15,33,54]', 'bits 8, 15, 33 and 54', f && JSON.stringify(f.bits));
    // code bit i = bits[i]: P 8+15 = 0b0011, R 15+54 = 0b1010, N none, D 15+33 = 0b0110
    check(f && JSON.stringify(f.codes) === '[3,10,0,6]', 'each position its own pattern', f && JSON.stringify(f.codes));
}

console.log('--- the lever\'s own field, beside other bits that change with it');
{
    /*
     * What the car showed on 2026-09-30 (frame 0x253): a two-bit field in bits
     * 28-29 - P 3, R 2, N 1, D 0 - and, changing with the lever too, bit 9 (set
     * in P and N: the park/neutral switch) and byte 6 (0x1B in P, N and D, 0x40
     * in R). Taught as all eight, one of the others changing while driving
     * leaves a code in no table. The field alone is the lever.
     */
    const PRNDP = ['P', 'R', 'N', 'D', 'P'];
    const S = session(posSteps(PRNDP), (t, n, step) => {
        const lv = PRNDP[+step.slice(1)];
        const b = [0x20, 0, 0x5A, 0, 0, 0, 0, n & 0xFF];
        setBit(b, 9, lv === 'P' || lv === 'N');
        b[3] |= { P: 3, R: 2, N: 1, D: 0 }[lv] << 4;
        b[6] = lv === 'R' ? 0x40 : 0x1B;
        return { 0x253: b };
    });
    const r = teachFind('pos', S, posKeys(PRNDP), PRNDP);
    const f = r[0];
    check(f && f.id === 0x253 && JSON.stringify(f.bits) === '[28,29]', 'bits 28-29 alone', f && JSON.stringify(f.bits));
    check(f && JSON.stringify(f.codes) === '[3,2,1,0]', 'P 3, R 2, N 1, D 0', f && JSON.stringify(f.codes));
    check(r.length === 1, 'one answer', `${r.length} results`);
}

console.log('--- back in P at the end: a bit that only happened to change is dropped');
{
    // Bit 60 flips once, 12 s in (a slow timer): between the first positions it
    // looks like part of the lever. The second visit to P reads it the other
    // way, so it is not.
    const PRNDP = ['P', 'R', 'N', 'D', 'P'];
    const S = session(posSteps(PRNDP), (t, n, step) => {
        const f = leverFrame([0, 1, 2, 4, 0])(t, n, step);
        setBit(f[0x252], 60, t > 12000);
        return f;
    });
    const r = teachFind('pos', S, posKeys(PRNDP), PRNDP);
    const f = r[0];
    check(f && JSON.stringify(f.bits) === '[52,53,54]', 'the timer bit is left out', f && JSON.stringify(f.bits));
    check(f && JSON.stringify(f.names) === '["P","R","N","D"]' && JSON.stringify(f.codes) === '[0,1,2,4]',
          'four positions, P once in the table', f && JSON.stringify([f.names, f.codes]));
    // One pass alone cannot tell the timer bit from the lever's - but the
    // lever's own field (bits 52-54) tells every position apart without it.
    const S4 = session(posSteps(PRND), (t, n, step) => {
        const f2 = leverFrame([0, 1, 2, 4])(t, n, step);
        setBit(f2[0x252], 60, t > 12000);
        return f2;
    });
    const r4 = teachFind('pos', S4, posKeys(PRND), PRND);
    check(r4[0] && JSON.stringify(r4[0].bits) === '[52,53,54]', 'one pass: the field, still without it', r4[0] && JSON.stringify(r4[0].bits));
}

console.log('--- the lever with a master that takes 2.5 s to answer (engine running, bus busy)');
{
    // What the car did on 2026-11-07: every answer slower than the 1.5 s the
    // page used to wait, so every reading was dropped - "nothing followed".
    // The page now times the master first and plans the run around it.
    const PRNDP = ['P', 'R', 'N', 'D', 'P'];
    const frame = (t, n, step) => leverFrame([0, 1, 2, 4, 0])(t, n, step);
    const rnd = rng(5), slow = () => 2300 + Math.floor(rnd() * 400);
    const old = session(posSteps(PRNDP), frame, { latency: slow });
    check(PRNDP.every((t, i) => old['p' + i].length === 0), 'a 1.5 s deadline and 5 s steps: not one reading kept');
    const plan = teachPlan(posSteps(PRNDP).map(s => s.ms), 1500, 2700);
    check(plan.deadline >= 2700 && plan.durs.every(d => d > 5000), 'the plan: a later deadline, longer steps',
          `deadline ${plan.deadline} ms, steps ${plan.durs.join('/')} ms`);
    const S = session(PRNDP.map((t, i) => ({ key: 'p' + i, ms: plan.durs[i] })), frame,
                      { latency: slow, deadline: plan.deadline });
    check(PRNDP.every((t, i) => S['p' + i].length >= TEACH_MIN_READS), 'every step gets enough readings',
          PRNDP.map((t, i) => S['p' + i].length).join('/'));
    const r = teachFind('pos', S, posKeys(PRNDP), PRNDP);
    check(r[0] && JSON.stringify(r[0].bits) === '[52,53,54]', 'and the lever is found', r[0] && JSON.stringify(r[0].bits));
    const fast = teachPlan([5000, 6000], 1500, 120);
    check(fast.deadline === 1500 && fast.durs.join() === '5000,6000', 'a fast master keeps the usual run', JSON.stringify(fast));
}

console.log('--- positions in different frames: one switch per position');
{
    // Park only in 0x252 (bit 8), reverse only in 0x3D1 (bit 3): no one frame
    // tells every position apart.
    const S = session(posSteps(PRND), (t, n, step) => {
        const j = +step.slice(1);
        const a = [0, 0, 0, 0, 0, 0, 0, n & 0xFF], c = [0, 0, 0, 0, 0, 0, 0, n & 0xFF];
        setBit(a, 8, j === 0);
        setBit(c, 3, j === 1);
        return { 0x252: a, 0x3D1: c };
    });
    const r = teachFind('pos', S, posKeys(PRND), PRND);
    const as = m => r.find(x => x.metric === m);
    check(!r.some(x => x.codes), 'no combination');
    check(as(0x1209) && as(0x1209).id === 0x252 && as(0x1209).s === 8, 'P: 0x252 bit 8, as Lever in P');
    check(as(0x1208) && as(0x1208).id === 0x3D1 && as(0x1208).s === 3, 'R: 0x3D1 bit 3, as Reverse');
}

console.log('--- position values');
{
    check(['P', 'R', 'N', 'D', 'M', '3'].map((t, i) => posValue(0x100F, t, i)).join() === '80,82,78,68,77,51', 'the lever: letter codes');
    check(['I', 'S', 'S#'].map((t, i) => posValue(0x2039, t, i)).join() === '3,1,2', 'SI-Drive: the ECU\'s numbers');
    check(['N', '1', '2', 'R'].map((t, i) => posValue(0x1005, t, i)).join() === '0,1,2,-1', 'the gear: N 0, R -1');
    check([3, 1, 2].map(v => posLabel(0x2039, v)).join(' ') === 'I S S#', 'and back');
}

console.log('--- a moving value, as before');
{
    const S = session([{ key: 'A', ms: 3000 }, { key: 'B', ms: 9000 }], (t, n, step) => {
        const v = step === 'B' ? Math.round(2000 + 1800 * Math.sin((t - 3000) / 900)) : 2000;
        return { 0x331: [v & 0xFF, v >> 8, 0, 0, 0, 0, 0, n & 0x0F] };
    }, { skipMs: 800 });
    const r = teachFind('val', S, ['A', 'B']);
    check(r[0] && r[0].id === 0x331 && r[0].s === 0 && r[0].l === 16 && !r[0].be, 'bytes 0-1, Intel, found first',
          JSON.stringify(r[0]));
}

/*
 * G-meter teaching. The stability unit's frame 0x0D4 carries yaw rate (bytes
 * 0-1, 0.01 °/s), lateral G (2-3, 0.001 g) and longitudinal G (4-5, 0.001 g),
 * signed, Intel; beside it a counter and a byte of noise. The phone polls
 * every 150 ms and gets the speed (OBD-II, whole km/h, a reply every 100 ms)
 * and the steering with each poll, as /api/bus?m= gives them.
 */
function motionSession(kind) {
    const steps = [{ key: 'A', ms: 4000 }, { key: 'B', ms: 10000 }];
    const S = {}, P = {};
    let t = 0, n = 0, lastObd = -1e9, obdV = 0, obdT = 0, brakeV = 80;
    for (const st of steps) {
        S[st.key] = []; P[st.key] = [];
        const end = t + st.ms;
        let nextPoll = t + 150, frame = null;
        for (; t < end; t += 10, n++) {
            const tb = t - 4000;                               // into step B
            // Braking from 80 km/h at 0.6 g, or a corner at 60 km/h whose yaw rate builds and eases.
            let v, yaw = 0, steer = 0, lon = 0;
            if (kind === 'stop') {
                // The brake comes on over half a second and holds near 0.6 g,
                // as an accelerometer reads it: a little road noise on top.
                const ramp = Math.min(1, Math.max(0, (tb - 2000) / 500));
                lon = brakeV > 0 ? -0.6 * ramp + 0.02 * Math.sin(n * 1.7) * Math.sin(n * 0.31) : 0;
                brakeV = Math.max(0, brakeV + lon * 9.80665 * 3.6 / 100);   // 10 ms steps
                v = brakeV;
            } else {
                v = 60;
                yaw = tb > 0 ? 25 * Math.sin(Math.PI * tb / 5000) : 0;      // °/s
                steer = yaw * Math.PI / 180 * 2.67 / (v / 3.6) * 15 * 180 / Math.PI;   // the steering that makes it
            }
            const lat = v / 3.6 * yaw * Math.PI / 180 / 9.80665;
            const i16 = x => { const r = Math.round(x) & 0xFFFF; return [r & 0xFF, r >> 8]; };
            frame = [...i16(yaw * 100), ...i16(lat * 1000), ...i16(lon * 1000), n & 0xFF, (n * 37) & 0xFF];
            if (t - lastObd >= 100) { lastObd = t; obdV = Math.round(v); obdT = t; }
            if (t >= nextPoll) {
                nextPoll += 150;
                S[st.key].push(new Map([[0x0D4, { b: frame.slice() }], [0x231, { b: [n & 0xFF, 3, 0, 0, 0, 0, 0, 0] }]]));
                P[st.key].push({ t: obdT, v: obdV, st: steer, yaw: null, lat: null });
            }
        }
    }
    return { S, P };
}

console.log('--- G-meter: a hard stop finds longitudinal G, with its scale');
{
    const { S, P } = motionSession('stop');
    const R = { A: motionRef(0x100D, P.A), B: motionRef(0x100D, P.B) };
    const r = teachFindMotion(S, R, ['A', 'B']);
    const hit = r[0];
    check(hit && hit.id === 0x0D4 && hit.s === 32 && hit.l === 16 && hit.sg && !hit.be, 'bytes 4-5, signed, Intel, first',
          JSON.stringify(r.map(x => [x.id.toString(16), x.s, x.l, x.sg, +x.score.toFixed(3)])));
    check(hit && Math.abs(hit.k - 0.001) < 0.0002, 'scale 0.001 g a count', hit && String(hit.k));
    check(hit && Math.abs(hit.o) < 0.05, 'no offset', hit && String(hit.o));
}

console.log('--- G-meter: a corner finds yaw rate and lateral G (from the steering)');
{
    const { S, P } = motionSession('corner');
    const RY = { A: motionRef(0x100E, P.A), B: motionRef(0x100E, P.B) };
    const y = teachFindMotion(S, RY, ['A', 'B']).find(x => x.id === 0x0D4 && x.s === 0);
    check(y && y.l === 16 && y.sg && Math.abs(y.k - 0.01) < 0.002, 'yaw rate: bytes 0-1, about 0.01 °/s a count',
          y && `${y.k} r ${y.score.toFixed(3)}`);
    const RL = { A: motionRef(0x100C, P.A), B: motionRef(0x100C, P.B) };
    const l = teachFindMotion(S, RL, ['A', 'B']).find(x => x.id === 0x0D4 && x.s === 16);
    check(l && l.l === 16 && l.sg && Math.abs(l.k - 0.001) < 0.0003, 'lateral G: bytes 2-3, about 0.001 g a count',
          l && `${l.k} r ${l.score.toFixed(3)}`);
    check(!teachFindMotion(S, RL, ['A', 'B']).some(x => x.id === 0x231), 'not the counter in 0x231');
}

console.log('--- trouble code channels and drive logs');
{
    const pack = (raw, kind, mod) => raw | kind << 16 | mod << 18;
    // The owner's car on Dec 4: eight tests, the catalyst's not finished; and cleared codes.
    check(testsText(0x07E901) === '7 of 8 done' && testsText(0x77E9E9) === '0 of 8 done' && testsText(0) === '0 of 0 done',
          'the self-tests in words', [0x07E901, 0x77E9E9, 0].map(testsText).join(', '));
    check(dtcName(pack(0x1718, 0, 1)) === 'P1718' && dtcName(pack(0x0700, 1, 0)) === 'P0700' &&
          dtcName(pack(0xC100, 0, 0)) === 'U0100' && dtcName(pack(0x0A80, 2, 0)) === 'P0A80', 'codes named as printed',
          [dtcName(pack(0x1718, 0, 1)), dtcName(pack(0xC100, 0, 0))].join(' '));
    // A file as DriveLog.cpp writes it: header, two columns, three rows (one value not fresh).
    const ids = [0x010C, 0x010D], rows = [[0, 800, 0], [100, 812.5, NaN], [200, 1500, 12]];
    const b = new Uint8Array(16 + 4 + rows.length * 12), dv = new DataView(b.buffer);
    b.set([84, 76, 71, 49, 1, 10, 2, 0]);
    ids.forEach((id, i) => dv.setUint16(16 + 2 * i, id, true));
    rows.forEach((r, k) => { const p = 20 + 12 * k; dv.setUint32(p, r[0], true); dv.setFloat32(p + 4, r[1], true); dv.setFloat32(p + 8, r[2], true); });
    const csv = tlgToCsv(b, id => ({ 0x010C: 'RPM', 0x010D: 'Speed (km/h)' })[id]);
    check(csv === 'time_s,"RPM","Speed (km/h)"\r\n0.000,800,0\r\n0.100,812.5,\r\n0.200,1500,12\r\n', 'a log as CSV',
          JSON.stringify(csv));
    check(tlgToCsv(new Uint8Array([1, 2, 3]), () => '') === '', 'not a log: nothing');
}

/*
 * The page's layout: five tabs, and every setting the master has in exactly
 * one row - the Settings tab, its Advanced section or the Car tab - from the
 * page's own settings block, against the keys MasterConfig::toJson writes. A
 * setting shown twice once had two controls disagreeing about it (the
 * Settings tab's OBD-II and SSM2 boxes and Advanced's "Mode"); one shown
 * nowhere can only be changed through the JSON.
 */
console.log('--- the page: tabs, and every setting in one place');
{
    const block = page.match(/\/\*<settings>\*\/([\s\S]*?)\/\*<\/settings>\*\//);
    check(!!block, 'the page has a settings block');
    const S = {};
    vm.createContext(S);
    vm.runInContext((block ? block[1] : 'const REBOOT_KEYS=[],SET_MAIN=[],SET_ADV=[],SET_CAR=[];') +
                    '\n;globalThis.__s={REBOOT_KEYS,SET_MAIN,SET_ADV,SET_CAR};', S);
    const { REBOOT_KEYS, SET_MAIN, SET_ADV, SET_CAR } = S.__s;
    const rows = [...SET_MAIN, ...SET_ADV, ...SET_CAR].flatMap(([, r]) => r);

    const cfgSrc = fs.readFileSync(path.join(__dirname, '..', 'src', 'MasterConfig.cpp'), 'utf8');
    const body = cfgSrc.slice(cfgSrc.indexOf('void MasterConfig::toJson'));
    const toJson = body.slice(0, body.search(/\n}\n/));
    const keys = [...new Set([...toJson.matchAll(/doc\["([a-z0-9_]+)"\]/g)].map(m => m[1]))];
    // Not settings: read-only identity, and the tables, which have their own
    // editors (Signals tab; log_ids and reads on the Car tab).
    const NOT = ['cfg_ver', 'ecu_id', 'ecu_sys_id', 'ecu_flags', 'ecu_cal_id', 'vin', 'learn_excl', 'log_ids', 'reads',
                 'pids', 'signals', 'ssm', 'ssm_removed'];
    const settings = keys.filter(k => !NOT.includes(k));
    check(keys.length > 50 && NOT.every(k => keys.includes(k)), 'toJson read', `${keys.length} keys, ${settings.length} settings`);
    const count = k => rows.filter(r => r[0] === k).length;
    const twice = settings.filter(k => count(k) > 1), none = settings.filter(k => count(k) === 0);
    const unknown = rows.map(r => r[0]).filter(k => !settings.includes(k));
    check(!twice.length, 'no setting in two places', twice.join(' '));
    check(!none.length, 'every setting has a row', none.join(' '));
    check(!unknown.length, 'every row is a setting the master has', unknown.join(' '));
    check(REBOOT_KEYS.every(k => count(k) === 1), 'the settings that need a reboot are all there');
    const bad = rows.filter(([k, l, t, a]) => !(typeof l === 'string' && l &&
        (t === 'bool' || (t === 'sel' && Array.isArray(a) && a.length > 1) || (t === 'str' && a > 0) ||
         (t === 'num' && Array.isArray(a) && a[0] < a[1])))).map(r => r[0]);
    check(!bad.length, 'every row well formed', bad.join(' '));
    check(SET_MAIN.every(([, r]) => r.length) && SET_ADV.every(([, r]) => r.length), 'no empty group');

    // The car's own settings files, read off it: every value within its row's
    // range, every choice among its row's options (else the page would show a
    // stored setting as invalid, or as another option).
    const fx = path.join(__dirname, 'fixtures');
    for (const f of fs.readdirSync(fx).filter(n => n.endsWith('.json'))) {
        const c = JSON.parse(fs.readFileSync(path.join(fx, f), 'utf8'));
        const off = rows.filter(([k, , t, a]) => k in c &&
            (t === 'num' ? !(c[k] >= a[0] && c[k] <= a[1]) : t === 'sel' ? !a.some(o => o[0] === c[k]) : false))
            .map(([k]) => `${k}=${c[k]}`);
        check(!off.length, `${f}: every value fits its row`, off.join(' '));
    }

    // Five tabs, each with its section; no input bound outside the settings
    // block (it would be a second row for its key); every element the script
    // looks up exists.
    const tabs = [...page.matchAll(/<button data-t="([a-z]+)"/g)].map(m => m[1]);
    check(tabs.join() === 'home,sig,bus,car,set', 'the tabs: Home, Signals, Bus, Car, Settings', tabs.join());
    check(tabs.every(t => page.includes(`<section id="t-${t}"`)) && (page.match(/<section /g) || []).length === tabs.length,
          'one section a tab');
    const script = page.slice(page.indexOf('<script>'));
    const markup = page.slice(0, page.indexOf('<script>'));
    check(!/data-k="/.test(markup), 'no setting bound in the markup itself');
    const ids = new Set([...page.matchAll(/\bid="([A-Za-z0-9_-]+)"/g)].map(m => m[1]));
    const missing = [...new Set([...script.matchAll(/\$\('#([A-Za-z0-9_-]+)/g)].map(m => m[1]))]
        .filter(i => !i.endsWith('-') && !ids.has(i));                // '#t-'+tab is put together at run time
    check(!missing.length, 'every element the script uses exists', missing.join(' '));
}

/*
 * Uploads and restarts. The settings Upload (and the JSON editor) take only
 * the master's own keys: a display's layout used to be "saved" as nothing,
 * the page saying Saved. Every restart the page asks for answers it first
 * (masterPlannedRestart): with a black box held the save before a restart
 * takes a minute, and the page's 8 s wait said "Failed".
 */
{
    const have = { cfg_ver: 6, diag_mode: 0, signals: [], log_on: false, bb_on: true };
    const layout = { version: 6, screens: [{ type: 'dash' }], global: {}, network: { channel: 1 } };
    const lr = settingsFrom(layout, have);
    check(!!lr.err && /layout/.test(lr.err), "a display's layout is refused, saying what it is", lr.err);
    check(!!settingsFrom([1, 2], have).err && !!settingsFrom(null, have).err && !!settingsFrom(5, have).err,
          'an array, null or a number is refused');
    check(!!settingsFrom({}, have).err && !!settingsFrom({ foo: 1 }, have).err, 'an object with none of its keys is refused');
    const r = settingsFrom({ log_on: true, bb_on: false, future_key: 1, toString: 2 }, have);
    check(!r.err && r.take.log_on === true && r.take.bb_on === false && !('future_key' in r.take) &&
          r.skip.join() === 'future_key,toString', "its own keys taken, the others named and left out", JSON.stringify(r));
    const src = fs.readFileSync(path.join(__dirname, '..', 'tools', 'WebPortal.cpp.in'), 'utf8');
    check(!/masterBeforeRestart\s*\(/.test(src) && (src.match(/masterPlannedRestart\(sendOk\)/g) || []).length === 4,
          'Reboot, Factory reset, Safe bus settings and the firmware update answer the page before the restart');
}

console.log(failures ? `FAILED: ${failures} check(s)` : 'all portal checks passed');
process.exit(failures ? 1 : 0);
