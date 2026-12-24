/* Automotive Telemetry — static docs interactivity (vanilla JS). */

const GH_REPO = 'Trigger-4622/automotive-telemetry';

/* 1. Day / Night theme (mirrors the displays' own day/night switch) */
function initTheme() {
  const btn = document.getElementById('themeToggleBtn');
  if (!btn) return;
  const apply = (mode) => {
    if (mode === 'night') {
      document.documentElement.setAttribute('data-theme', 'night');
      btn.textContent = 'Day';
    } else {
      document.documentElement.removeAttribute('data-theme');
      btn.textContent = 'Night';
    }
  };
  apply(document.documentElement.getAttribute('data-theme') === 'night' ? 'night' : 'day');
  btn.addEventListener('click', () => {
    const next = document.documentElement.getAttribute('data-theme') === 'night' ? 'day' : 'night';
    apply(next);
    try { localStorage.setItem('at_theme', next); } catch (_) {}
  });
}

/* 2. Mobile navigation */
function initNav() {
  const btn = document.getElementById('menuBtn');
  const nav = document.getElementById('siteNav');
  if (!btn || !nav) return;
  btn.addEventListener('click', () => {
    const open = nav.classList.toggle('open');
    btn.setAttribute('aria-expanded', String(open));
  });
  nav.querySelectorAll('a').forEach((a) => {
    a.addEventListener('click', () => {
      nav.classList.remove('open');
      btn.setAttribute('aria-expanded', 'false');
    });
  });
}

/* 3. Live GitHub stats in the single metadata bar */
const LANG_COLORS = {
  C: '#4a6f8a',
  'C++': '#00758a',
  HTML: '#b7791f',
  Python: '#2f855a',
  JavaScript: '#9c4221',
  OpenSCAD: '#6b7280',
  Shell: '#4c51bf'
};

function esc(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

function relTime(iso) {
  if (!iso) return '';
  const sec = Math.max(0, Math.floor((Date.now() - new Date(iso).getTime()) / 1000));
  if (sec < 60) return 'just now';
  if (sec < 3600) return `${Math.floor(sec / 60)}m ago`;
  if (sec < 86400) return `${Math.floor(sec / 3600)}h ago`;
  const days = Math.floor(sec / 86400);
  return days < 30 ? `${days}d ago` : new Date(iso).toISOString().slice(0, 10);
}

function renderLangs(langs) {
  const bar = document.getElementById('ghLangBar');
  const txt = document.getElementById('ghLangText');
  if (!bar || !txt || !langs) return;
  const entries = Object.entries(langs).filter(([, b]) => b > 0);
  const total = entries.reduce((sum, [, b]) => sum + b, 0);
  if (!total) return;
  bar.innerHTML = entries.slice(0, 5).map(([name, bytes]) => {
    const pct = Math.max(2, (bytes / total) * 100);
    return `<span style="width:${pct.toFixed(1)}%;background:${LANG_COLORS[name] || '#6b7280'}" title="${esc(name)} ${((bytes / total) * 100).toFixed(1)}%"></span>`;
  }).join('');
  txt.textContent = entries.slice(0, 3).map(([n, b]) => `${n} ${Math.round((b / total) * 100)}%`).join(' · ');
}

async function initGitHubMeta() {
  renderLangs({ C: 5196652, 'C++': 3197509, HTML: 504928, Python: 180094, JavaScript: 89793 });

  const key = 'at_gh_meta_v2';
  let data = null;
  try {
    const raw = sessionStorage.getItem(key);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (Date.now() - parsed.ts < 10 * 60 * 1000) data = parsed.data;
    }
  } catch (_) {}

  if (!data) {
    try {
      const [repoR, comR, langR, runR, prR] = await Promise.all([
        fetch(`https://api.github.com/repos/${GH_REPO}`),
        fetch(`https://api.github.com/repos/${GH_REPO}/commits?per_page=1&sha=main`),
        fetch(`https://api.github.com/repos/${GH_REPO}/languages`),
        fetch(`https://api.github.com/repos/${GH_REPO}/actions/workflows/ci.yml/runs?branch=main&per_page=1`),
        fetch(`https://api.github.com/search/issues?q=repo:${GH_REPO}+is:pr+is:merged&per_page=1`)
      ]);
      if (repoR.ok) {
        const repo = await repoR.json();
        const coms = comR.ok ? await comR.json() : [];
        const langs = langR.ok ? await langR.json() : null;
        const runs = runR.ok ? await runR.json() : null;
        const prs = prR.ok ? await prR.json() : null;

        let commitCount = null;
        const link = comR.headers.get('Link') || '';
        const m = link.match(/[?&]page=(\d+)>;\s*rel="last"/);
        if (m) commitCount = parseInt(m[1], 10);

        data = {
          stars: repo.stargazers_count,
          forks: repo.forks_count,
          commitCount,
          prCount: prs && typeof prs.total_count === 'number' ? prs.total_count : null,
          latest: coms[0] ? {
            sha: coms[0].sha.slice(0, 7),
            url: coms[0].html_url,
            msg: (coms[0].commit?.message || '').split('\n')[0].slice(0, 72),
            date: coms[0].commit?.committer?.date || repo.pushed_at
          } : null,
          langs,
          ci: runs?.workflow_runs?.[0] ? {
            status: runs.workflow_runs[0].status,
            conclusion: runs.workflow_runs[0].conclusion,
            url: runs.workflow_runs[0].html_url
          } : null
        };
        try { sessionStorage.setItem(key, JSON.stringify({ ts: Date.now(), data })); } catch (_) {}
      }
    } catch (_) {
      // Keep static fallback values when offline or rate-limited.
    }
  }

  if (!data) return;
  if (data.commitCount) document.getElementById('ghCommitsText').textContent = `${data.commitCount} commits`;
  if (data.prCount) document.getElementById('ghPrsText').textContent = `${data.prCount} merged PRs`;
  const socialSep = document.getElementById('ghSocialSep');
  const socialLink = document.getElementById('ghSocialLink');
  if (data.stars > 0 || data.forks > 0) {
    document.getElementById('ghSocialText').textContent = `${data.stars} ${data.stars === 1 ? 'star' : 'stars'} · ${data.forks} ${data.forks === 1 ? 'fork' : 'forks'}`;
    if (socialSep) socialSep.hidden = false;
    if (socialLink) socialLink.hidden = false;
  } else {
    if (socialSep) socialSep.hidden = true;
    if (socialLink) socialLink.hidden = true;
  }

  if (data.ci) {
    const ciEl = document.getElementById('ghCiText');
    const ciLink = document.getElementById('ghCiLink');
    if (data.ci.status !== 'completed') {
      ciEl.textContent = 'CI: running';
      ciLink.style.color = 'var(--warn)';
    } else if (data.ci.conclusion === 'success') {
      ciEl.textContent = 'CI: passing';
      ciLink.style.color = 'var(--ok)';
    } else {
      ciEl.textContent = `CI: ${data.ci.conclusion || 'check'}`;
      ciLink.style.color = 'var(--crit)';
    }
    if (data.ci.url) ciLink.href = data.ci.url;
  }

  if (data.latest) {
    document.getElementById('ghLatestCommit').innerHTML =
      `<a href="${data.latest.url}" target="_blank" rel="noopener">${data.latest.sha}</a> ${esc(data.latest.msg)} <span style="color:var(--ink-3)">(${relTime(data.latest.date)})</span>`;
  }
  if (data.langs) renderLangs(data.langs);
}

/* 4. Hero 3-display trio switcher */
const TRIO_SCENES = [
  {
    id: 'cruise',
    label: 'Cruising',
    cluster: 'assets/sim/cluster/track_dash.png',
    clusterTag: 'race.json · track dash',
    daily: 'assets/sim/round/dash.png',
    dailyTag: 'daily.json · home',
    race: 'assets/sim/round/tachometer.png',
    raceTag: 'race.json · tach',
    caption: 'Normal driving: console shows temps, knock, torque, and CVT step; regular round shows speed/fuel/coolant; race round holds the tach.'
  },
  {
    id: 'track',
    label: 'Track & shift',
    cluster: 'assets/sim/cluster/hero_cluster.png',
    clusterTag: 'cluster · needle + speed',
    daily: 'assets/sim/round/gmeter.png',
    dailyTag: 'G-meter',
    race: 'assets/sim/round/race_overrev.png',
    raceTag: 'SHIFT / OVER-REV',
    caption: 'Hard driving: the race round switches to the G-meter or timers on its own, and flashes SHIFT at 6200 rpm and OVER-REV at 6500 rpm.'
  },
  {
    id: 'cvt',
    label: 'CVT & slope',
    cluster: 'assets/sim/cluster/cvt.png',
    clusterTag: 'cvt · manual M4',
    daily: 'assets/sim/round/cvt.png',
    dailyTag: 'cvt · ratio & slip',
    race: 'assets/sim/round/attitude.png',
    raceTag: 'horizon · experimental',
    caption: 'CVT ratio, torque-converter lock-up/slip, and fluid temp on both screen sizes, alongside the experimental road slope and bank horizon.'
  },
  {
    id: 'park',
    label: 'Parking & doors',
    cluster: 'assets/sim/cluster/car_info.png',
    clusterTag: 'car info (in P)',
    daily: 'assets/sim/round/car_overview.png',
    dailyTag: 'doors & path',
    race: 'assets/sim/round/parking_wheel.png',
    raceTag: 'steering lock',
    caption: 'In P the console shows trip economy, odometer, oil-due km, and DTC count. The round displays show open doors, wheel angle, and projected corner path.'
  },
  {
    id: 'alerts',
    label: 'Alerts & DTCs',
    cluster: 'assets/sim/cluster/watchdog_overheat.png',
    clusterTag: 'watchdog · 116 °C',
    daily: 'assets/sim/round/coolant_hot.png',
    dailyTag: 'limit 103 °C',
    race: 'assets/sim/round/dtc_card.png',
    raceTag: 'P0700 card',
    caption: 'Raw-value watchdog limits run in the background regardless of which screen is up. Tap a warning card to mute it for 30 s; escalations re-arm immediately.'
  }
];

function initTrio() {
  const tabs = document.getElementById('trioSceneTabs');
  const cImg = document.getElementById('trioClusterImg');
  const dImg = document.getElementById('trioDailyImg');
  const rImg = document.getElementById('trioRaceImg');
  const cTag = document.getElementById('trioClusterTag');
  const dTag = document.getElementById('trioDailyTag');
  const rTag = document.getElementById('trioRaceTag');
  const cap = document.getElementById('trioSceneCaption');
  if (!tabs) return;

  function show(idx) {
    const s = TRIO_SCENES[idx];
    cImg.src = s.cluster;
    dImg.src = s.daily;
    rImg.src = s.race;
    cTag.textContent = s.clusterTag;
    dTag.textContent = s.dailyTag;
    rTag.textContent = s.raceTag;
    cap.textContent = s.caption;
    tabs.querySelectorAll('.scene-tab').forEach((b, i) => {
      b.classList.toggle('active', i === idx);
      b.setAttribute('aria-selected', String(i === idx));
    });
  }

  TRIO_SCENES.forEach((s, i) => {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.role = 'tab';
    btn.id = `trio-tab-${s.id}`;
    btn.className = 'scene-tab';
    btn.textContent = s.label;
    btn.addEventListener('click', () => show(i));
    tabs.appendChild(btn);
  });
  show(0);
}

/* 5. Platform tabbed code / packet layout panel */
const PLAT_TABS = {
  listener: {
    code:
`<span class="c">// Copy MasterPacket.h into any Arduino or ESP-IDF sketch.</span>
<span class="c">#include</span> <span class="k">"MasterPacket.h"</span>

void onDataRecv(const uint8_t *mac, const uint8_t *buf, int len) {
  if (!telemetry_packet_valid(buf, len)) return;
  const auto *pkt = (const MasterTelemetryPacket *)buf;

  for (uint8_t i = 0; i &lt; pkt-&gt;metric_count; ++i) {
    const MetricEntry &amp;m = pkt-&gt;metrics[i];
    if (!(m.flags &amp; METRIC_FLAG_VALID)) continue;

    if (m.metric_id == METRIC_ID_DTC_TOTAL &amp;&amp; m.value &gt; 0)
      mqttPublish("car/alerts/dtc_count", m.value);
    if (m.metric_id == METRIC_ID_SERVICE_KM &amp;&amp; m.value &lt; 500)
      mqttPublish("car/alerts/oil_due_km", m.value);
    if (m.metric_id == METRIC_ID_FUEL_LEVEL)
      mqttPublish("car/state/fuel_pct", m.value);
  }
}`,
    plain:
`#include "MasterPacket.h"

void onDataRecv(const uint8_t *mac, const uint8_t *buf, int len) {
  if (!telemetry_packet_valid(buf, len)) return;
  const auto *pkt = (const MasterTelemetryPacket *)buf;

  for (uint8_t i = 0; i < pkt->metric_count; ++i) {
    const MetricEntry &m = pkt->metrics[i];
    if (!(m.flags & METRIC_FLAG_VALID)) continue;

    if (m.metric_id == METRIC_ID_DTC_TOTAL && m.value > 0)
      mqttPublish("car/alerts/dtc_count", m.value);
    if (m.metric_id == METRIC_ID_SERVICE_KM && m.value < 500)
      mqttPublish("car/alerts/oil_due_km", m.value);
    if (m.metric_id == METRIC_ID_FUEL_LEVEL)
      mqttPublish("car/state/fuel_pct", m.value);
  }
}`,
    foot: '270 named metric IDs in master/tools/known_catalogue.py, byte-identical MasterPacket.h across all nodes.'
  },
  packet: {
    code:
`<span class="c">MasterTelemetryPacket (packed, little-endian, ESP-NOW v1 safe)</span>
+--------------+--------------+--------------+---------------------------+
| sequence_id  | timestamp_ms | metric_count | metrics[0..metric_count-1]|
| uint32 (4 B) | uint32 (4 B) | uint8  (1 B) | N x 7 B (max 28 = 205 B)  |
+--------------+--------------+--------------+---------------------------+

<span class="c">MetricEntry (7 bytes each)</span>
  uint16_t metric_id   <span class="c">// e.g. 0x010C RPM, 0x1011 ATF, 0x1F10 oil km</span>
  float    value       <span class="c">// engineering units, already scaled</span>
  uint8_t  flags       <span class="c">// bit0 VALID, bit1 WARN, bit2 CRIT, bit3 NIGHT</span>

<span class="c">Metric namespaces</span>
  0x01xx / 0x03xx   OBD-II Mode 01 PIDs
  0x04xx            ECM / TCM trouble codes (DTC_TOTAL, DTC_1..8)
  0x10xx            Powertrain, chassis, CVT, attitude, power, slip
  0x11xx            12 V battery &amp; charging
  0x12xx            Doors, turn lamps, handbrake, TC lock-up
  0x1Fxx            Service countdown (SERVICE_KM) &amp; night flag
  0x20xx / 0x21xx   Subaru SSM2 measurements &amp; ECU switches
  0x30xx            Custom channels (CUSTOM_1..16)`,
    plain:
`MasterTelemetryPacket (packed, little-endian, <= 205 B):
  uint32_t sequence_id
  uint32_t timestamp_ms
  uint8_t  metric_count (max 28 per frame; multi-frame bursts for more)
  MetricEntry metrics[metric_count]  // 7 B each: uint16 id, float value, uint8 flags`,
    foot: 'Change-driven broadcasts with 300 ms keep-alive (screens expire stale values after 1.5 s). Switch and gear changes ride in 3 bursts.'
  }
};

function initPlatformTabs() {
  const body = document.getElementById('platCodeBody');
  const foot = document.getElementById('platCodeFoot');
  const copyBtn = document.getElementById('platCopyBtn');
  if (!body) return;
  let current = 'listener';

  function select(key) {
    current = key;
    body.innerHTML = PLAT_TABS[key].code;
    foot.textContent = PLAT_TABS[key].foot;
    document.querySelectorAll('[data-plat-tab]').forEach((b) => {
      const on = b.getAttribute('data-plat-tab') === key;
      b.classList.toggle('active', on);
      b.setAttribute('aria-selected', String(on));
    });
  }

  document.querySelectorAll('[data-plat-tab]').forEach((b) => {
    b.addEventListener('click', () => select(b.getAttribute('data-plat-tab')));
  });
  copyBtn?.addEventListener('click', () => copyText(PLAT_TABS[current].plain, copyBtn));
  select('listener');
}

/* 6. Gallery contact sheet + lightbox */
const SHOTS = [
  { cat: 'cluster', shape: 'wide', id: 'race_dash', title: 'Track dash', src: 'assets/sim/cluster/track_dash.png', desc: 'Console home screen (race.json): 15-LED shift bar, RPM strip, CVT step, temps, knock, torque.' },
  { cat: 'cluster', shape: 'wide', id: 'cluster', title: 'Needle cluster', src: 'assets/sim/cluster/hero_cluster.png', desc: 'Analog tach dial beside speed and four secondary readouts.' },
  { cat: 'cluster', shape: 'wide', id: 'cvt', title: 'CVT (manual M4)', src: 'assets/sim/cluster/cvt.png', desc: 'Gear/step, pulley ratio bar, converter state (OPEN/SLIP/LOCK), CVTF temp, and slip RPM.' },
  { cat: 'cluster', shape: 'wide', id: 'horizon', title: 'Road slope & bank', src: 'assets/sim/cluster/attitude.png', desc: 'Experimental artificial horizon driven by taught VDC accelerometers.' },
  { cat: 'cluster', shape: 'wide', id: 'car_info', title: 'Car info (in P)', src: 'assets/sim/cluster/car_info.png', desc: 'This/last km consumption, fuel flow, tank %, odometer, oil due, outside temp, DTC count.' },
  { cat: 'cluster', shape: 'wide', id: 'dash', title: 'Sport dash', src: 'assets/sim/cluster/dash.png', desc: 'Dial with gear readout, fuel/coolant bars, and four side values.' },
  { cat: 'cluster', shape: 'wide', id: 'bars', title: '6-channel bars', src: 'assets/sim/cluster/system_bars.png', desc: 'Horizontal bar gauges aligned for quick side-by-side reading.' },
  { cat: 'cluster', shape: 'wide', id: 'quad', title: '8-cell grid', src: 'assets/sim/cluster/powertrain_grid.png', desc: 'Auto-sized 4×2 readout matrix on the 480×272 panel.' },
  { cat: 'cluster', shape: 'wide', id: 'gmeter', title: 'G-meter', src: 'assets/sim/cluster/gmeter.png', desc: 'Friction circle with lateral/longitudinal readouts and session peak.' },
  { cat: 'cluster', shape: 'wide', id: 'perf', title: 'Performance timers', src: 'assets/sim/cluster/perf_timers.png', desc: '0–100 km/h, 80–120 km/h, and 1/4-mile runs on the master clock.' },
  { cat: 'cluster', shape: 'wide', id: 'park', title: 'Steering wheel lock', src: 'assets/sim/cluster/parking_wheel.png', desc: 'Auto-opens in reverse; shows wheel angle relative to full lock.' },
  { cat: 'cluster', shape: 'wide', id: 'car', title: 'Car from above', src: 'assets/sim/cluster/car_overview.png', desc: 'Open doors, boot, bonnet, lights, and curved corner trajectory.' },
  { cat: 'cluster', shape: 'wide', id: 'engine_map', title: 'Engine map', src: 'assets/sim/cluster/engine_map.png', desc: 'Fuel correction, timing pulled and misfires, each where in the revs and the load it happened.' },
  { cat: 'cluster', shape: 'wide', id: 'battery', title: 'Battery', src: 'assets/sim/cluster/battery.png', desc: 'Current in or out since the start, and what the last stop cost.' },
  { cat: 'cluster', shape: 'wide', id: 'fuel_test', title: 'Fuel test', src: 'assets/sim/cluster/fuel_test.png', desc: 'This tank against the ones before: timing pulled, misfires, consumption, correction.' },
  { cat: 'cluster', shape: 'wide', id: 'inspection', title: 'Inspection check', src: 'assets/sim/cluster/inspection.png', desc: 'The engine computer\'s own tests, done and still open, as an inspection reads them out.' },
  { cat: 'cluster', shape: 'wide', id: 'computers', title: 'Silent computer', src: 'assets/sim/cluster/computers.png', desc: 'Which of the car\'s computers talk, and the one that has stopped.' },
  { cat: 'cluster', shape: 'wide', id: 'watchdog', title: 'Watchdog alert', src: 'assets/sim/cluster/watchdog_overheat.png', desc: 'Critical raw-value limit banner; tap to mute for 30 s.' },
  { cat: 'cluster', shape: 'wide', id: 'dtc', title: 'Trouble code card', src: 'assets/sim/cluster/dtc_card.png', desc: 'ECM/TCM code number with description from shared DtcText.h.' },
  { cat: 'cluster', shape: 'wide', id: 'diag', title: 'Diagnostics', src: 'assets/sim/cluster/diagnostics.png', desc: 'ESP-NOW rate, drops, heap, PSRAM, touch state, and GPIO scanner.' },

  { cat: 'round', shape: 'round', id: 'daily', title: 'Regular dash', src: 'assets/sim/round/dash.png', desc: 'Arc tach, gear badge, speed, fuel %, coolant temp, page dots.' },
  { cat: 'round', shape: 'round', id: 'rpm', title: 'Race tach', src: 'assets/sim/round/tachometer.png', desc: 'Full-face carbon dial to 7000 rpm for the race round display.' },
  { cat: 'round', shape: 'round', id: 'manual', title: 'Manual gate arrows', src: 'assets/sim/round/race_manual.png', desc: 'Shows M gear with up/down shift arrows when the ECU sends them.' },
  { cat: 'round', shape: 'round', id: 'overrev', title: 'OVER-REV state', src: 'assets/sim/round/race_overrev.png', desc: 'Triggers under any race screen at 6500 rpm without covering the needle.' },
  { cat: 'round', shape: 'round', id: 'cvt_r', title: 'CVT (drive D2)', src: 'assets/sim/round/cvt.png', desc: 'Virtual step, pulley ratio, OPEN/SLIP/LOCK pill, and slip RPM.' },
  { cat: 'round', shape: 'round', id: 'hor_r', title: 'Slope & bank', src: 'assets/sim/round/attitude.png', desc: 'Experimental round horizon showing road grade % and bank angle.' },
  { cat: 'round', shape: 'round', id: 'engine_map_r', title: 'Engine map', src: 'assets/sim/round/engine_map.png', desc: 'Fuel correction, timing pulled and misfires, each where in the revs and the load it happened.' },
  { cat: 'round', shape: 'round', id: 'battery_r', title: 'Battery', src: 'assets/sim/round/battery.png', desc: 'Current in or out since the start, and what the last stop cost.' },
  { cat: 'round', shape: 'round', id: 'fuel_test_r', title: 'Fuel test', src: 'assets/sim/round/fuel_test.png', desc: 'This tank against the ones before: timing pulled, misfires, consumption, correction.' },
  { cat: 'round', shape: 'round', id: 'inspection_r', title: 'Inspection check', src: 'assets/sim/round/inspection.png', desc: 'The engine computer\'s own tests, done and still open, as an inspection reads them out.' },
  { cat: 'round', shape: 'round', id: 'computers_r', title: 'Silent computer', src: 'assets/sim/round/computers.png', desc: 'Which of the car\'s computers talk, and the one that has stopped.' },
  { cat: 'round', shape: 'round', id: 'arc', title: 'Coolant arc', src: 'assets/sim/round/coolant_arc.png', desc: 'Single-metric arc gauge with threshold color and lamp strip.' },
  { cat: 'round', shape: 'round', id: 'hot', title: 'Coolant warning', src: 'assets/sim/round/coolant_hot.png', desc: 'Daily round warning card triggered at 103 °C (held 3 s).' },
  { cat: 'round', shape: 'round', id: 'quad_r', title: '4-way split', src: 'assets/sim/round/powertrain_quad.png', desc: 'Compact four-metric view with persistent warning strip.' },
  { cat: 'round', shape: 'round', id: 'g_r', title: 'G-meter (round)', src: 'assets/sim/round/gmeter.png', desc: 'Auto-triggered by cornering or braking past 0.45 g on race.json.' },
  { cat: 'round', shape: 'round', id: 'perf_r', title: 'Timers (round)', src: 'assets/sim/round/perf_timers.png', desc: 'Self-arming acceleration and quarter-mile timer card.' },
  { cat: 'round', shape: 'round', id: 'park_r', title: 'Parking (round)', src: 'assets/sim/round/parking_wheel.png', desc: 'Steering wheel rotation and lock arc in reverse.' },
  { cat: 'round', shape: 'round', id: 'car_r', title: 'Car overview (round)', src: 'assets/sim/round/car_overview.png', desc: 'Doors, boot, lights, front wheel angle, and projected path.' },
  { cat: 'round', shape: 'round', id: 'svc', title: 'Service spanner', src: 'assets/sim/round/service_lamp.png', desc: 'Amber oil-change reminder within 500 km of the SSM2 odometer target.' },
  { cat: 'round', shape: 'round', id: 'dtc_r', title: 'DTC card (round)', src: 'assets/sim/round/dtc_card.png', desc: 'Cycles stored/pending codes one at a time with descriptions.' },
  { cat: 'round', shape: 'round', id: 'diag_r', title: 'Diagnostics (round)', src: 'assets/sim/round/diagnostics.png', desc: 'Packet rate, drops, heap, uptime, and live button GPIO scan.' },

  { cat: 'enclosure', shape: 'cad', id: 'assembly', title: 'Dash pod assembly', src: 'assets/enclosure/assembly.png', desc: '48.5 mm OpenSCAD puck on a 12-degree dash stalk. Print in PETG or ASA, not PLA.' },
  { cat: 'enclosure', shape: 'cad', id: 'exploded', title: 'Exploded parts', src: 'assets/enclosure/exploded.png', desc: 'Cup, rear cover with M2 self-tappers and magnet pockets, and dock boss.' },
  { cat: 'enclosure', shape: 'cad', id: 'wedge', title: '20-degree wedge', src: 'assets/enclosure/wedge.png', desc: 'Low-profile wedge base option using the same magnetic dock.' }
];

let lbList = [];
let lbIdx = 0;

function openLightbox(list, idx) {
  lbList = list;
  lbIdx = idx;
  const item = lbList[lbIdx];
  if (!item) return;
  const lb = document.getElementById('lightbox');
  const stage = document.getElementById('lbStage');
  const img = document.getElementById('lbImg');
  img.src = item.src;
  img.alt = item.title;
  img.className = item.shape === 'round' ? 'round' : '';
  stage.className = 'lb-stage' + (item.shape === 'cad' ? ' is-cad' : '');
  document.getElementById('lbTitle').textContent = item.title;
  document.getElementById('lbDesc').textContent = item.desc;
  document.getElementById('lbPrev').style.display = lbList.length > 1 ? '' : 'none';
  document.getElementById('lbNext').style.display = lbList.length > 1 ? '' : 'none';
  lb.hidden = false;
  document.body.style.overflow = 'hidden';
}

function closeLightbox() {
  document.getElementById('lightbox').hidden = true;
  document.body.style.overflow = '';
}

function stepLightbox(delta) {
  if (lbList.length < 2) return;
  openLightbox(lbList, (lbIdx + delta + lbList.length) % lbList.length);
}

function initGallery() {
  const grid = document.getElementById('galleryGrid');
  if (!grid) return;

  function render(filter) {
    const items = filter === 'all' ? SHOTS : SHOTS.filter((s) => s.cat === filter);
    grid.innerHTML = '';
    items.forEach((s, i) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'shot-card';
      const frameCls = s.shape === 'round' ? 'is-round' : s.shape === 'cad' ? 'is-cad' : 'is-wide';
      btn.innerHTML = `
        <div class="shot-frame ${frameCls}">
          <img src="${s.src}" alt="${esc(s.title)}" loading="lazy">
        </div>
        <div class="shot-meta">
          <div class="shot-title-row">
            <strong>${esc(s.title)}</strong>
            <span class="shot-id">${esc(s.id)}</span>
          </div>
          <p>${esc(s.desc)}</p>
        </div>
      `;
      btn.addEventListener('click', () => openLightbox(items, i));
      grid.appendChild(btn);
    });
  }

  document.querySelectorAll('[data-gal]').forEach((btn) => {
    btn.addEventListener('click', () => {
      document.querySelectorAll('[data-gal]').forEach((b) => b.classList.remove('active'));
      btn.classList.add('active');
      render(btn.getAttribute('data-gal'));
    });
  });

  document.querySelectorAll('[data-portal-src]').forEach((btn) => {
    btn.addEventListener('click', () => {
      openLightbox([{
        src: btn.getAttribute('data-portal-src'),
        title: btn.getAttribute('data-portal-title'),
        desc: btn.getAttribute('data-portal-desc'),
        shape: 'wide'
      }], 0);
    });
  });

  document.getElementById('lbClose')?.addEventListener('click', closeLightbox);
  document.getElementById('lbPrev')?.addEventListener('click', () => stepLightbox(-1));
  document.getElementById('lbNext')?.addEventListener('click', () => stepLightbox(1));
  document.getElementById('lightbox')?.addEventListener('click', (e) => {
    if (e.target.id === 'lightbox') closeLightbox();
  });
  document.addEventListener('keydown', (e) => {
    if (document.getElementById('lightbox').hidden) return;
    if (e.key === 'Escape') closeLightbox();
    if (e.key === 'ArrowLeft') stepLightbox(-1);
    if (e.key === 'ArrowRight') stepLightbox(1);
  });

  render('all');
}

/* 7. Feature status table (on-car vs. experimental) */
const STATUS_ROWS = [
  { name: 'ESP-NOW broadcast', area: 'Platform', status: 'oncar', detail: 'Packed MasterPacket.h frames (<= 205 B, multi-frame bursts), ~100 m line-of-sight range, 3× repeat for switches and gears.', ref: 'MasterPacket.h' },
  { name: 'Passive CAN decoding', area: 'Master', status: 'oncar', detail: 'Listen-first decoding at 500 kbps (50–100 Hz) with zero diagnostic frames sent for mapped signals.', ref: 'main.cpp' },
  { name: 'Subaru SSM2 over CAN', area: 'Master', status: 'oncar', detail: '0xAA init reads ROM/SYS ID and capability bitmap; adaptive 0xA8 batch reads for knock, A/F trims, AVCS, switches, and odometer.', ref: 'Ssm2.cpp' },
  { name: 'OBD-II poller & bus arbiter', area: 'Master', status: 'oncar', detail: 'Overdue-first PID order, multi-ECU 0x7DF flow control, P2CAN waiting, single-flight lock shared across pollers.', ref: 'main.cpp' },
  { name: 'Autonomous signal learner', area: 'Master', status: 'oncar', detail: 'Linear-fits passive CAN fields against ECU truth, rejects coarse or false matches, rechecks every 30 s in use.', ref: 'Learner.cpp' },
  { name: 'Teach-by-Doing wizard', area: 'Master', status: 'oncar', detail: 'Browser-guided discovery for switches, turn/hazard flashers, gear lever truth tables, and G/yaw sensors.', ref: 'portal_page.html' },
  { name: 'Master Web Portal (5 tabs)', area: 'Master', status: 'oncar', detail: 'Redesigned UI served gzipped from flash at 192.168.4.1; settings survive updates.', ref: 'WebPortal.cpp.in' },
  { name: 'Derived power & converter slip', area: 'Master', status: 'oncar', detail: 'Calculates POWER_KW (torque × rpm / 9549) and TC_SLIP (engine rpm minus turbine rpm) when both inputs are fresh.', ref: 'main.cpp' },
  { name: 'Error-passive TX & erratum fix', area: 'Safety & logs', status: 'oncar', detail: 'Holds TEC >= 128 so the node sends no active error flags; pins registers in listen-only; wraps esp_restart_noos to hold TX high.', ref: 'main.cpp' },
  { name: 'Quiet-bus abort & deep sleep', area: 'Safety & logs', status: 'oncar', detail: 'Stops TX after 250 ms silent bus, 10 s settle wait on key-on, deep sleep after 90 s parked with CAN RX wake on GPIO 4.', ref: 'main.cpp' },
  { name: '8 MB drive logger (.tlg -> CSV)', area: 'Safety & logs', status: 'oncar', detail: 'Dedicated 8 MB LittleFS partition, up to 24 channels at 1–20 Hz, oldest drive deleted first, CSV export in browser.', ref: 'DriveLog.cpp' },
  { name: 'Raw CAN recorder (v3)', area: 'Safety & logs', status: 'oncar', detail: 'Delta-compressed capture of every frame, error-code capture, and flash blind window; canrec.py converts to candump.', ref: 'RawRec.cpp' },
  { name: 'DTC reader, clearer & VIN', area: 'Safety & logs', status: 'oncar', detail: 'Reads stored/pending/permanent ECM & TCM codes (03/07/0A), DtcText.h names, stationary clear (04), VIN/Cal-ID (09).', ref: 'DiagCodes.cpp' },
  { name: 'Oil-change countdown', area: 'Safety & logs', status: 'oncar', detail: 'Counts down from SSM2 odometer (0x10E); lights amber spanner on displays within 500 km.', ref: 'DiagCodes.cpp' },
  { name: 'Master Wi-Fi OTA + rollback', area: 'Safety & logs', status: 'oncar', detail: 'Dual app0/app1 slots with FW_MARK check, stationary-only guard, 30 s live trial, bootloader rollback on crash.', ref: 'FwUpdate.cpp' },
  { name: '1.28" round display & pod', area: 'Displays', status: 'oncar', detail: 'ESP32-C3 + 240×240 GC9A01 + CST816S, side button discovery, OpenSCAD magnetic stalk/wedge pod.', ref: 'screen1-round/' },
  { name: '4.3" cluster display', area: 'Displays', status: 'oncar', detail: 'Guition JC4827W543 (ESP32-S3, NV3041A QSPI, GT911, 2 MB LVGL pool in PSRAM), track dash, bars, 8-cell grids, themes.', ref: 'screen2-cluster/' },
  { name: 'Three-display car layouts', area: 'Displays', status: 'oncar', detail: 'Regular round (alerts), race round (tach/road), and console 4.3" (extra info), thresholds tuned from real Legacy drives.', ref: 'scripts/make_layouts.py' },
  { name: 'Driving views & AutoScreen', area: 'Displays', status: 'oncar', detail: 'G-meter, 0–100 / 80–120 / 1/4-mi timers, parking wheel, car-from-above path, CVT screen, show_when rules, global watchdog.', ref: 'DriveViews.cpp' },
  { name: 'Gauge Studio & backlight', area: 'Displays', status: 'oncar', detail: 'Compiled-in web editor, live day/night sliders, streamed ~1.5 KB layout saves preserving touch calibration.', ref: 'data/www/index.html' },

  { name: 'Any car with CAN OBD-II', area: 'Master', status: 'exp', detail: 'Finds the bitrate (500/250/125/1000 kbps, listen-only until frames come in clean) and 11/29-bit OBD-II IDs, names the make from the VIN, and asks SSM2 only of Subarus.', ref: 'main.cpp' },
  { name: 'Car-type forks', area: 'Platform', status: 'exp', detail: 'generic -> subaru -> the owner\'s Legacy, each its own firmware build (vehicles/); the owner\'s car checked frame for frame against main.', ref: 'Vehicle.cpp' },
  { name: 'Gateway and K-line/J1850 cars', area: 'Master', status: 'exp', detail: 'obd_wake asks a silent OBD port while the supply says the engine runs; an ELM327-type chip on UART2 reads K-line and J1850 cars.', ref: 'ObdChip.cpp' },
  { name: 'Smart Bluetooth ELM327 bridge', area: 'Bluetooth ELM327', status: 'exp', detail: 'Dual-profile BLE (0xFFF0/0xFFE0) plus HC-05 Classic on UART1. Synthesizes OBD-II Mode 01 and SSM2 from RAM with zero CAN TX. Off by default.', ref: 'Elm327.cpp' },
  { name: 'PSRAM black box', area: 'Safety & logs', status: 'exp', detail: 'Continuous ~10 min ring in PSRAM (~5.3 MB on N16R8); saves to /bb/blackbox.rec on MIL, new DTC, or manual Keep.', ref: 'RawRec.cpp' },
  { name: 'Computer discovery & reads', area: 'Master', status: 'exp', detail: 'Scans 0x700–0x7F7 (skipping heard IDs) and 29-bit, queries 21 blocks, 22 hh00 DID bitmaps, and 30 outputs. Nothing hardcoded.', ref: 'Computers.cpp' },
  { name: 'Talk to one computer & console', area: 'Master', status: 'exp', detail: 'Probe any discovered/manual ID pair, diff 21 block bytes, bounded KOEO 30 output test, and raw ISO-TP hex console.', ref: 'Biu.cpp' },
  { name: 'Road slope & bank (horizon)', area: 'Displays', status: 'exp', detail: 'ROAD_PITCH, ROAD_ROLL, ROAD_GRADE from taught VDC accelerometers plus Car tab "Level here" offset and horizon gauge.', ref: 'DriveViews.cpp' },
  { name: 'Adafruit CAN Pal & CAN pins', area: 'Master', status: 'exp', detail: 'TJA1051T/3 support with SLNT silent pin following TX pad, plus runtime-configurable can_tx / can_rx GPIOs.', ref: 'MasterConfig.cpp' },
  { name: 'Other Subaru CAN profiles', area: 'Master', status: 'exp', detail: 'Tested via QEMU candump replays of 2012 Impreza and 2017 Forester logs; presets and RPM width fix pending Phase 1.', ref: 'test_qemu/' },
  { name: 'The car\'s health in five pages', area: 'Displays', status: 'exp', detail: 'Engine map, battery, fuel test, inspection check and silent computers, worked out and remembered on the display from what the master passes on.', ref: 'CarBook.cpp' },
  { name: 'Home Assistant node', area: 'Platform', status: 'exp', detail: 'At home by a window: every value of the car as an entity over MQTT, its recorded drives fetched over ESP-NOW, with fuel, times, a route picture and events.', ref: 'nodes/home-assistant/' },
  { name: 'Relay controller node', area: 'Platform', status: 'exp', detail: 'Relays and PWM outputs from the car\'s values, in a safe state when they stop.', ref: 'nodes/relay-controller/' }
];

function initStatusTable() {
  const tbody = document.getElementById('statusTableBody');
  const count = document.getElementById('statusCount');
  const areaSel = document.getElementById('statusAreaSelect');
  const search = document.getElementById('statusSearch');
  if (!tbody) return;
  let stFilter = 'all';

  function render() {
    const area = areaSel.value;
    const q = search.value.trim().toLowerCase();
    const rows = STATUS_ROWS.filter((r) => {
      if (stFilter !== 'all' && r.status !== stFilter) return false;
      if (area !== 'all' && r.area !== area) return false;
      if (q && !(r.name + ' ' + r.area + ' ' + r.detail + ' ' + r.ref).toLowerCase().includes(q)) return false;
      return true;
    });
    const oncar = rows.filter((r) => r.status === 'oncar').length;
    const exp = rows.filter((r) => r.status === 'exp').length;
    count.textContent = `Showing ${rows.length} of ${STATUS_ROWS.length} (${oncar} on-car, ${exp} experimental)`;
    tbody.innerHTML = rows.map((r) => `
      <tr>
        <td class="feat-name">${esc(r.name)}</td>
        <td class="area-cell">${esc(r.area)}</td>
        <td class="status-cell"><span class="badge ${r.status === 'oncar' ? 'badge-ok' : 'badge-exp'}">${r.status === 'oncar' ? 'On-car' : 'Experimental'}</span></td>
        <td class="detail-cell">${esc(r.detail)}</td>
        <td class="ref-cell">${esc(r.ref)}</td>
      </tr>
    `).join('') || `<tr><td colspan="5" style="color:var(--ink-3)">No matching entries.</td></tr>`;
  }

  document.querySelectorAll('[data-st]').forEach((b) => {
    b.addEventListener('click', () => {
      document.querySelectorAll('[data-st]').forEach((x) => x.classList.remove('active'));
      b.classList.add('active');
      stFilter = b.getAttribute('data-st');
      render();
    });
  });
  areaSel.addEventListener('change', render);
  search.addEventListener('input', render);
  render();
}

/* 8. Hardware spec tabs */
const HW_SPECS = {
  master: {
    title: 'Master Node (master/)',
    desc: 'ESP32-S3 DevKitC-1 (16 MB flash) paired with a 3.3 V CAN transceiver. Uses dual OTA app slots, a 1.5 MB settings partition that stays untouched across updates, and an 8 MB logs partition.',
    bom: [
      ['MCU', 'ESP32-S3 DevKit (16 MB, N16R8 recommended for black box)'],
      ['CAN transceiver', 'SN65HVD230 (RS -> GND) or Adafruit CAN Pal (TJA1051T/3)'],
      ['Power supply', 'Automotive 12 V -> 5 V buck, 500 mA fused tap'],
      ['Optional Classic BT', 'ZS-040 HC-05 module (Android OBD apps)'],
      ['Phase 3 K-Line (planned)', 'L9637D or MC33660 + 510 ohm pull-up + ADC divider']
    ],
    note: 'Remove or switch off any 120 ohm terminator on the transceiver board. Fit a 10 kOhm pull-up from CAN TXD to 3V3 so a brownout reset cannot hold the bus dominant.',
    pins: [
      ['GPIO 5', 'CAN_TX (default)', 'Transceiver TXD (configurable via can_tx)'],
      ['GPIO 4', 'CAN_RX / wake', 'Transceiver RXD, RTC wake from sleep (can_rx)'],
      ['GPIO 0', 'BOOT button', 'Hold 3 s while running to re-enable Wi-Fi AP'],
      ['GPIO 6', 'NIGHT_LDR (opt.)', 'ADC1 divider if not using car light switch'],
      ['GPIO 17 / 18', 'UART1 TX / RX', 'Optional HC-05 (or planned K-Line in Phase 3)'],
      ['GPIO 7 / 8', 'HC-05 KEY / STATE', 'Optional AT setup & phone-detect pins'],
      ['OBD 6 / 14', 'CANH / CANL', 'Twisted stub under ~30 cm'],
      ['OBD 16 / 4,5', '+12 V / GND', 'Permanent battery live into fused buck']
    ]
  },
  round: {
    title: '1.28" Round Pod (screens/screen1-round/)',
    desc: 'YourCee / Shenzhen Jingcai ESP32-2424S012 all-in-one board. Single-core ESP32-C3 with 4 MB flash, 240×240 GC9A01 IPS panel over 80 MHz SPI, CST816S capacitive touch, and a 56 KB LVGL heap.',
    bom: [
      ['Board', 'ESP32-2424S012 (ESP32-C3, 4 MB)'],
      ['Display', '1.28" GC9A01 IPS, 240×240, SPI 80 MHz'],
      ['Touch', 'CST816S I2C (400 kHz, addr 0x15)'],
      ['Housing', 'enclosure/round_display_housing.scad + 4x 10x2 mm magnets'],
      ['Filament', 'PETG, ASA, or ABS (matte black/grey)']
    ],
    note: 'Do not print the dash pod in PLA; a parked dashboard passes 70 °C. Never run uploadfs on a configured screen. Uploads use before_reset = usb_reset on native USB.',
    pins: [
      ['GPIO 6 / 7', 'LCD SCLK / MOSI', 'Write-only SPI (no MISO routed)'],
      ['GPIO 10 / 2', 'LCD CS / DC', 'Panel RST tied to EN (-1)'],
      ['GPIO 3', 'LCD backlight', 'PWM 12 kHz, active high'],
      ['GPIO 4 / 5', 'Touch SDA / SCL', 'CST816S I2C bus'],
      ['GPIO 0 / 1', 'Touch INT / RST', 'INT falling edge; RST active low'],
      ['GPIO 9', 'Side button', 'BOOT strap, runtime-overridable via DIAG screen']
    ]
  },
  cluster: {
    title: '4.3" Dash Cluster (screens/screen2-cluster/)',
    desc: 'Guition JC4827W543C landscape board. ESP32-S3-WROOM-1-N4R8 (4 MB flash, 8 MB octal PSRAM), 480×272 NV3041A IPS on Quad-SPI, GT911 touch, and a 2 MB LVGL pool in PSRAM.',
    bom: [
      ['Board', 'Guition JC4827W543C (ESP32-S3 N4R8)'],
      ['Display', '4.3" NV3041A IPS, 480×272, QSPI 26.67 MHz'],
      ['Touch', 'GT911 I2C (measured-axis TouchCal)'],
      ['Flash / RAM', '4 MB flash (qio_opi) + 8 MB OPI PSRAM'],
      ['Optional button', 'External active-low GPIO configured in Studio']
    ],
    note: 'Keep board_build.arduino.memory_type = qio_opi and board_upload.flash_size = 4MB in platformio.ini or the board will boot-loop. GT911 axes are calibrated on-screen rather than remapped in code.',
    pins: [
      ['GPIO 47', 'QSPI SCLK', '26.67 MHz default (step of 80 MHz)'],
      ['GPIO 21 / 48 / 40 / 39', 'QSPI D0–D3', '4-bit Quad-SPI bus'],
      ['GPIO 45', 'LCD CS', 'Active low; RST not routed'],
      ['GPIO 1', 'LCD backlight', 'PWM 12 kHz, active high'],
      ['GPIO 8 / 4', 'Touch SDA / SCL', 'GT911 I2C bus (0x5D / 0x14)'],
      ['GPIO 3 / 38', 'Touch INT / RST', 'INT level selects I2C address at reset'],
      ['GPIO 0', 'BOOT button', 'Active low']
    ]
  }
};

function initHardwareTabs() {
  const panel = document.getElementById('hwPanel');
  if (!panel) return;

  function render(key) {
    const h = HW_SPECS[key];
    panel.innerHTML = `
      <div class="hw-grid">
        <div class="hw-summary">
          <h3>${esc(h.title)}</h3>
          <p>${esc(h.desc)}</p>
          <ul class="hw-bom">
            ${h.bom.map(([k, v]) => `<li><span>${esc(k)}</span><span>${esc(v)}</span></li>`).join('')}
          </ul>
          <div class="hw-note">${esc(h.note)}</div>
        </div>
        <div class="table-wrap">
          <table class="data-table">
            <thead><tr><th>Pin</th><th>Signal</th><th>Notes</th></tr></thead>
            <tbody>
              ${h.pins.map(([p, s, n]) => `<tr><td class="mono" style="color:var(--ink);white-space:nowrap">${esc(p)}</td><td class="mono">${esc(s)}</td><td>${esc(n)}</td></tr>`).join('')}
            </tbody>
          </table>
        </div>
      </div>
    `;
    document.querySelectorAll('[data-hw]').forEach((b) => {
      const on = b.getAttribute('data-hw') === key;
      b.classList.toggle('active', on);
      b.setAttribute('aria-selected', String(on));
    });
  }

  document.querySelectorAll('[data-hw]').forEach((b) => {
    b.addEventListener('click', () => render(b.getAttribute('data-hw')));
  });
  render('master');
}

/* 9. Copy-to-clipboard helper */
function copyText(text, btn) {
  const orig = btn.textContent;
  const done = () => {
    btn.textContent = 'Copied';
    setTimeout(() => { btn.textContent = orig; }, 1400);
  };
  if (navigator.clipboard && navigator.clipboard.writeText) {
    navigator.clipboard.writeText(text).then(done).catch(() => fallbackCopy(text, done));
  } else {
    fallbackCopy(text, done);
  }
}

function fallbackCopy(text, done) {
  const ta = document.createElement('textarea');
  ta.value = text;
  ta.style.position = 'fixed';
  ta.style.opacity = '0';
  document.body.appendChild(ta);
  ta.select();
  try { document.execCommand('copy'); } catch (_) {}
  document.body.removeChild(ta);
  done();
}

function initCopyButtons() {
  document.querySelectorAll('[data-copy-target]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const el = document.getElementById(btn.getAttribute('data-copy-target'));
      if (el) copyText(el.textContent, btn);
    });
  });
}

document.addEventListener('DOMContentLoaded', () => {
  initTheme();
  initNav();
  initGitHubMeta();
  initTrio();
  initPlatformTabs();
  initGallery();
  initStatusTable();
  initHardwareTabs();
  initCopyButtons();
});
