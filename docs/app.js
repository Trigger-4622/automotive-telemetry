/* ==========================================================================
   Automotive Telemetry — Open-Source Community & Platform Docs (Vanilla JS)
   ========================================================================== */

const GH_REPO = 'Trigger-4622/automotive-telemetry';

const HERO_SCENES = [
  {
    id: 'cruise',
    label: 'Daily Drive',
    title: 'One Master Broadcast -> Any Number of Listeners',
    desc: 'The Master reads 500 kbps CAN + SSM2 + OBD-II and broadcasts engineering units over ESP-NOW. Screens and automation nodes just listen.',
    clusterImg: 'assets/sim/cluster/hero_cluster.png',
    clusterAlt: '4.3-inch cluster showing 2400 RPM, 62 km/h, coolant 92C, battery 14.1V, boost 0.35 bar',
    roundImg: 'assets/sim/round/dash.png',
    roundAlt: '1.28-inch round display showing 62 km/h, gear 4, fuel 41%, coolant 92C'
  },
  {
    id: 'trajectory',
    label: 'Car & Path',
    title: 'Top-Down Vehicle State & Steering Path',
    desc: 'Shows open doors, trunk/hood, headlights, steering wheel angle, and single-track corner trajectory lines forward or in reverse.',
    clusterImg: 'assets/sim/cluster/car_overview.png',
    clusterAlt: '4.3-inch vehicle overview showing open front-left door, open boot, and curved steering path',
    roundImg: 'assets/sim/round/car_overview.png',
    roundAlt: '1.28-inch circular car overview showing DOOR FL + BOOT and steering trajectory'
  },
  {
    id: 'dynamics',
    label: 'G-Meter',
    title: 'Lateral & Longitudinal G Friction Circle',
    desc: 'Taught from the car stability-control CAN frame or derived automatically from speed slope and yaw kinematics.',
    clusterImg: 'assets/sim/cluster/gmeter.png',
    clusterAlt: '4.3-inch G-meter showing R 0.50g lateral, BRK 0.30g longitudinal, session peak 0.58g',
    roundImg: 'assets/sim/round/gmeter.png',
    roundAlt: '1.28-inch circular G-meter friction circle'
  },
  {
    id: 'timers',
    label: 'Perf Timers',
    title: 'Self-Arming Acceleration & Quarter-Mile Timers',
    desc: '0–100 km/h, 80–120 km/h, and 1/4-mile runs timed on the Master Node monotonic clock.',
    clusterImg: 'assets/sim/cluster/perf_timers.png',
    clusterAlt: '4.3-inch performance timers screen showing 0-100 in 9.30s, 80-120 in 3.75s, 1/4 mi in 16.87s',
    roundImg: 'assets/sim/round/perf_timers.png',
    roundAlt: '1.28-inch performance timers screen'
  },
  {
    id: 'safety',
    label: 'Watchdog & DTCs',
    title: 'Background Watchdog & Decoded Trouble Codes',
    desc: 'Polices raw sensor values across every screen and displays ECM/TCM trouble codes with plain-English meanings.',
    clusterImg: 'assets/sim/cluster/watchdog_overheat.png',
    clusterAlt: '4.3-inch cluster showing critical red 116C ENGINE OVERHEAT watchdog banner',
    roundImg: 'assets/sim/round/dtc_card.png',
    roundAlt: '1.28-inch round display showing P0700 check-engine trouble code card'
  }
];

const GALLERY_ITEMS = [
  {
    title: '4.3" Instrument Cluster',
    category: 'cluster',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · cluster · 480×272',
    src: 'assets/sim/cluster/hero_cluster.png',
    desc: 'Needle tachometer on carbon dial face, center speed readout, four secondary channels, and top telltale strip.'
  },
  {
    title: '1.28" Round Dash',
    category: 'round',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · dash · 240×240',
    src: 'assets/sim/round/dash.png',
    desc: 'Reference cyan arc tachometer with redline zone, gear indicator, speed, fuel, coolant, and active warning lamps.'
  },
  {
    title: '4.3" Dash Layout',
    category: 'cluster',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · dash · 480×272',
    src: 'assets/sim/cluster/dash.png',
    desc: 'Gear readout inside the tach dial with fuel/coolant bars and four auxiliary powertrain cells.'
  },
  {
    title: '1.28" Needle Tachometer',
    category: 'round',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · meter_gauge · 240×240',
    src: 'assets/sim/round/tachometer.png',
    desc: 'Compiled-in carbon dial texture with 12-o-clock red index, amber/red zone bands, and 50 fps smoothed needle.'
  },
  {
    title: 'Top-Down Car & Trajectory (Round)',
    category: 'driving',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · car · AutoScreen',
    src: 'assets/sim/round/car_overview.png',
    desc: 'Individual open doors, trunk/hood, headlights, wheel lock angle, and predicted front/rear corner path.'
  },
  {
    title: 'Top-Down Vehicle Overview (4.3")',
    category: 'driving',
    shape: 'wide',
    status: 'experimental',
    meta: 'screen2 · car · Studio opt-in',
    src: 'assets/sim/cluster/car_overview.png',
    desc: 'Landscape split pairing kinematic trajectory silhouette with DOORS, BOOT, BONNET, LIGHTS, and HANDBRAKE rows.'
  },
  {
    title: 'Auto-Reverse Parking Wheel (4.3")',
    category: 'driving',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · park · gear == R',
    src: 'assets/sim/cluster/parking_wheel.png',
    desc: 'Automatically switches in Reverse; displays live steering wheel rotation and lock-to-lock arc.'
  },
  {
    title: 'G-Meter Friction Circle (4.3")',
    category: 'driving',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · gmeter · ISO 8855',
    src: 'assets/sim/cluster/gmeter.png',
    desc: 'Real-time lateral and longitudinal acceleration with peak G tracking; auto-triggered under hard braking in race.json.'
  },
  {
    title: 'Acceleration & 1/4-Mile Timers',
    category: 'driving',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · perf · monotonic',
    src: 'assets/sim/round/perf_timers.png',
    desc: 'Self-arming 0–100 km/h, rolling 80–120 km/h, and standing quarter-mile elapsed time and trap speed.'
  },
  {
    title: '8-Cell Powertrain Grid (4.3")',
    category: 'cluster',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · quad · 4×2 grid',
    src: 'assets/sim/cluster/powertrain_grid.png',
    desc: 'Multi-column readout grid monitoring speed, RPM, boost, MAP, coolant, oil temp, IAT, and throttle.'
  },
  {
    title: '6-Channel Horizontal Bars (4.3")',
    category: 'cluster',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · bars · 480×272',
    src: 'assets/sim/cluster/system_bars.png',
    desc: 'Stacked horizontal bar gauges for quick visual comparison of load, throttle, fuel, and temperatures.'
  },
  {
    title: '1.28" Coolant Arc Gauge',
    category: 'round',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · arc_gauge',
    src: 'assets/sim/round/coolant_arc.png',
    desc: 'Single-channel arc gauge with threshold recoloring and persistent bottom telltale strip.'
  },
  {
    title: 'Race Layout Over-Rev Auto-Focus',
    category: 'driving',
    shape: 'round',
    status: 'verified',
    meta: 'screen1 · race.json · 6598 rpm',
    src: 'assets/sim/round/race_overrev.png',
    desc: 'Track layout brings up the full-face tachometer above 6500 rpm without blocking the dial with pop-up cards.'
  },
  {
    title: 'Global Watchdog Overheat Alert',
    category: 'driving',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · watchdog · raw value',
    src: 'assets/sim/cluster/watchdog_overheat.png',
    desc: 'Evaluates raw unsmoothed values in the background across all screens; tap to mute for 30 s, re-arms on escalation.'
  },
  {
    title: 'Trouble Code Card (ECM / TCM)',
    category: 'driving',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · DtcText.h · ECM/TCM',
    src: 'assets/sim/cluster/dtc_card.png',
    desc: 'Displays stored and pending trouble codes read by the Master Node with module tag and human-readable text.'
  },
  {
    title: 'On-Screen Link & GPIO Diagnostics',
    category: 'cluster',
    shape: 'wide',
    status: 'verified',
    meta: 'screen2 · diag · live GPIO',
    src: 'assets/sim/cluster/diagnostics.png',
    desc: 'Hardware health readout: ESP-NOW packet rate, sequence drops, heap/PSRAM, touch state, and live GPIO button scanner.'
  },
  {
    title: 'CAN Master Web Portal',
    category: 'portals',
    shape: 'wide',
    status: 'verified',
    meta: 'master · http://192.168.4.1',
    src: 'assets/portals/master_portal.png',
    desc: 'Onboard web UI: live bus/OBD/SSM2 values, autonomous learner status, Teach-by-Doing wizard, bus health, DTCs & CSV logs.'
  },
  {
    title: 'Embedded Gauge Studio',
    category: 'portals',
    shape: 'wide',
    status: 'verified',
    meta: 'screens · http://192.168.4.1',
    src: 'assets/portals/gauge_studio.png',
    desc: 'Compiled straight into display firmware: screen editor, live canvas preview, AutoScreen rules, watchdog, and ~1.5 KB streamed saves.'
  },
  {
    title: '3D-Printable Magnetic Dash Pod',
    category: 'enclosure',
    shape: 'wide',
    status: 'verified',
    meta: 'enclosure · OpenSCAD · PETG/ASA',
    src: 'assets/enclosure/assembly.png',
    desc: 'Parametric OpenSCAD 48.5 mm floating dash-stalk housing for the 1.28" round board, printed with zero supports.'
  },
  {
    title: 'Dash Pod Exploded View',
    category: 'enclosure',
    shape: 'wide',
    status: 'verified',
    meta: 'enclosure · cup + cover + stand',
    src: 'assets/enclosure/exploded.png',
    desc: 'Front-lip glass seat, PCB standoff posts, keyed M2 back cover, and interchangeable stalk or 20-degree wedge.'
  }
];

const FEATURES = [
  {
    title: 'Connectionless 100m ESP-NOW Broadcast Platform',
    category: 'platform',
    catLabel: 'Platform · Wireless Bus',
    status: 'verified',
    desc: 'Broadcasts packed engineering units to FF:FF:FF:FF:FF:FF at up to ~100 m line-of-sight. Add unlimited gauges, car relays, or a home garage base station with zero pairing or Master config changes.',
    footLeft: 'MasterPacket.h (1 header)',
    footRight: '0 airtime cost per listener'
  },
  {
    title: 'Listen-First Hybrid CAN Decoding',
    category: 'master',
    catLabel: 'Master · Acquisition',
    status: 'verified',
    desc: 'Reads native broadcast CAN frames at 50–100 Hz with zero bus load, polling OBD-II and Subaru SSM2 only for channels not already heard passively.',
    footLeft: '500 kbps HS-CAN',
    footRight: 'DIAG_MODE_AUTO'
  },
  {
    title: 'Subaru SSM2 over ISO-TP CAN',
    category: 'master',
    catLabel: 'Master · Subaru Protocol',
    status: 'verified',
    desc: 'Reads ECU 0xAA capability bitmap and RomRaider Calibration ID on init, then polls knock correction, fine knock learn, A/F trims, injector duty, VVT, and switches via 0xA8.',
    footLeft: '0x7E0 -> 0x7E8',
    footRight: 'Adaptive batch size'
  },
  {
    title: 'Autonomous Signal Learner & ECU Verifier',
    category: 'master',
    catLabel: 'Master · Signal Learning',
    status: 'verified',
    desc: 'Finds 8/16-bit passive CAN fields via linear fit against ECU OBD-II/SSM2 readings, promotes only after range-verified agreement, and re-checks against the ECU every 30 s.',
    footLeft: 'master/src/Learner.cpp',
    footRight: 'Survives every update'
  },
  {
    title: 'Interactive "Teach by Doing" Wizard',
    category: 'master',
    catLabel: 'Master · Signal Discovery',
    status: 'verified',
    desc: 'Guided portal workflow that isolates switches, left/right/hazard flashers, multi-bit gear lever patterns (P/R/N/D), and lateral/longitudinal G sensors.',
    footLeft: 'Bit-edge + slot timing',
    footRight: 'portal_tests.js'
  },
  {
    title: 'Error-Passive TX & Listen-Only Erratum Guard',
    category: 'safety',
    catLabel: 'Bus Safety · Electrical',
    status: 'verified',
    desc: 'Keeps ESP32-S3 TWAI error-passive (TEC >= 128) so it can never emit dominant active error flags, pins registers in listen-only, and latches TX recessive across panics and resets.',
    footLeft: 'Zero active error flags',
    footRight: 'P1718-hardened'
  },
  {
    title: 'Quiet-Bus Abort, Settle Wait & Deep Sleep',
    category: 'safety',
    catLabel: 'Bus Safety · Power',
    status: 'verified',
    desc: 'Stops TX after 250 ms of bus silence, listens silently for 10 s at key-on while vehicle ECUs boot, deep-sleeps after 90 s parked, and wakes on the first CAN frame.',
    footLeft: 'RTC GPIO 4 wake',
    footRight: 'Battery-safe'
  },
  {
    title: '8 MB On-Board Drive Logger (.tlg -> CSV)',
    category: 'master',
    catLabel: 'Master · Data Logging',
    status: 'verified',
    desc: 'Records up to 24 selected channels at 1–20 Hz to a dedicated 8 MB LittleFS partition with oldest-file rotation and in-browser CSV export.',
    footLeft: 'partitions_16mb.csv',
    footRight: 'Up to 20 Hz'
  },
  {
    title: 'Wire-Level Raw CAN Recorder + candump Tool',
    category: 'master',
    catLabel: 'Master · Bus Analysis',
    status: 'verified',
    desc: 'Delta-compressed full-bus recording of every 11/29-bit frame, DLC, TWAI error-code-capture event, and flash blind window (~20 min at 1,250 fps); converts to candump logs.',
    footLeft: 'RawRec v2 + canrec.py',
    footRight: '~6.2 B / frame'
  },
  {
    title: 'Trouble Codes (DTC), Clear & Oil Service',
    category: 'master',
    catLabel: 'Master + Screens · Diagnostics',
    status: 'verified',
    desc: 'Reads stored, pending, and permanent ECM/TCM trouble codes with plain-English DtcText.h descriptions, stationary clear, VIN/Cal-ID readout, and SSM2 odometer oil-change countdown.',
    footLeft: 'Modes 03 / 04 / 07 / 09 / 0A',
    footRight: '500 km service alert'
  },
  {
    title: 'Dual-Slot Wi-Fi OTA with Bootloader Rollback',
    category: 'safety',
    catLabel: 'Master · Firmware Update',
    status: 'verified',
    desc: 'Stationary-only Wi-Fi firmware updates into app0/app1 with FW_MARK check and a 30-second live portal trial before keeping; automatically rolls back if a new build crashes.',
    footLeft: 'Settings preserved',
    footRight: 'Hardware + QEMU tested'
  },
  {
    title: 'Open Display Nodes (1.28" Round & 4.3" Cluster)',
    category: 'displays',
    catLabel: 'Displays · Reference Hardware',
    status: 'verified',
    desc: 'Two off-the-shelf ESP32 display builds sharing identical UI logic: compact ESP32-C3 240×240 round pod (with OpenSCAD housing) and ESP32-S3 480×272 Quad-SPI widescreen cluster.',
    footLeft: 'LVGL 8 @ 50 fps',
    footRight: 'Zero vehicle logic'
  },
  {
    title: 'Driving Views & Rule-Driven AutoScreen',
    category: 'displays',
    catLabel: 'Displays · UX & Rules',
    status: 'verified',
    desc: 'Includes G-meter, 0–100 / 80–120 / 1/4-mi timers, steering wheel lock arc, top-down car path view, and show_when rules (auto-reverse, park/door overview, race shift/launch).',
    footLeft: 'daily.json + race.json',
    footRight: 'Glove button + touch'
  },
  {
    title: 'Embedded Gauge Studio & Streamed Saves',
    category: 'displays',
    catLabel: 'Displays · Web Studio',
    status: 'verified',
    desc: 'Self-hosted browser editor compiled into display firmware with live canvas preview, global raw-value watchdog, Day/Night backlight sliders, and ~1.5 KB RAM streamed saves.',
    footLeft: 'Preserves touch_cal',
    footRight: 'No cloud / no app'
  },
  {
    title: 'Generic Multi-ECU Discovery & Block Scanner',
    category: 'master',
    catLabel: 'Master · Body & Chassis',
    status: 'experimental',
    desc: 'Scans 0x700–0x7F7 (skipping active broadcast IDs) and 29-bit ISO-TP to find body/chassis computers, search KWP2000 21 <lid> blocks, and feed polled blocks into the Learner.',
    footLeft: 'master/src/Computers.*',
    footRight: 'Sim-tested · Needs car test'
  },
  {
    title: '5th-Gen Subaru BIU (0x750) Gateway & Customizer',
    category: 'master',
    catLabel: 'Master · Subaru BIU / CVT',
    status: 'experimental',
    desc: 'Decodes BM/BR Legacy BIU switch/voltage/gateway blocks (21 40–54), CVT fluid temp (UDS 22 10 17), KOEO 3B comfort writes, bounded 30 output tests, and raw ISO-TP console.',
    footLeft: 'master/src/Biu.*',
    footRight: 'KOEO safety interlocked'
  },
  {
    title: 'Impreza / Forester / SGP Passive CAN Profiles',
    category: 'master',
    catLabel: 'Master · Multi-Subaru Fleet',
    status: 'experimental',
    desc: 'Tested in dual-core ESP32-S3 QEMU against 40-minute 2012 Impreza and 2017 Forester candump drives; hardware sign-off and 12-vs-14-bit RPM learner fix scheduled in Phase 1.',
    footLeft: 'QEMU candump replay',
    footRight: 'Roadmap Phase 1'
  },
  {
    title: 'Top-Down Car Screen on 4.3" Cluster',
    category: 'displays',
    catLabel: 'Displays · Screen 2',
    status: 'experimental',
    desc: 'Available in Gauge Studio and tested in the host LVGL simulator, left opt-in on the 4.3" board to keep internal LVGL heap margin comfortable on 11-screen layouts.',
    footLeft: '~6 KB LVGL heap',
    footRight: 'Opt-in via Studio'
  }
];

const ROADMAP_PHASES = [
  {
    phase: 'Phase 1',
    shortTitle: 'Broader Subaru CAN Fleet',
    subtitle: '2005–2024+ EJ / EZ / FA / FB / SGP Presets',
    title: 'Phase 1 — Multi-Generation Subaru CAN Support',
    lead: 'Expand from the verified 2010 Legacy B4 (BM) to cover all four generations of 500 kbps Subaru CAN buses, fix learner edge cases found in QEMU drive replays, and finish BIU hardware testing.',
    milestones: [
      '<strong>Subaru CAN Preset Pack (master/configs/):</strong> Ready-to-upload profiles for Gen 1 (2005–2009 BL/BP Legacy, 2008–2014 GR/GV WRX/STI, SH Forester), Gen 2 (BM/BR reference), Gen 3 (2012–2021 GP/GJ Impreza, SJ Forester, VA WRX/STI, ZC6 BRZ), and Gen 4 (SGP gatewayed platforms).',
      '<strong>Learner Bit-Width & Wheel-Speed Fixes:</strong> Fix the 12-bit vs. 14-bit RPM slice ambiguity below 4,095 rpm (0x140) and prefer composite vehicle speed (0x0D1/0x333) over single-wheel speed (0x0D4/0x334).',
      '<strong>Zero-Stop Regression Anchoring:</strong> Anchor unsigned linear fits (RPM = 0, Speed = 0) when stationary so integer OBD-II references never leave a small non-zero idle offset.',
      '<strong>Auto-Detect & Suggest Preset:</strong> Match VIN WMI, SSM ROM ID, and active CAN IDs on first plug-in to suggest the right chassis config in the Master Portal.',
      '<strong>Graduate Experimental BIU & Multi-ECU Scanner:</strong> Verify 0x750 BIU blocks and Lineartronic CVTF temp on real BM/BR hardware.'
    ],
    vehicles: ['Legacy / Outback (BL/BP, BM/BR, BS/BT)', 'WRX / STI (GR/GV, VA, VB)', 'Forester (SH, SJ, SK)', 'Impreza / Crosstrek / BRZ'],
    protocols: '500 kbps HS-CAN passive + ISO 15765-4 + SSM2-CAN',
    hardware: 'Current ESP32-S3 Master Node (no hardware changes)'
  },
  {
    phase: 'Phase 2',
    shortTitle: 'More SSM Protocol Versions',
    subtitle: 'Transport-agnostic SSM2 + TCM + SSM-III UDS + SSM1',
    title: 'Phase 2 — Multi-Version Subaru Select Monitor (SSM) Suite',
    lead: 'Separate SSM2 packet encoding from ISO-TP CAN so it works over both CAN and K-Line, add transmission SSM2 polling, and support modern UDS-based Subaru ECUs.',
    milestones: [
      '<strong>Transport-Independent Ssm2Codec:</strong> Split Ssm2.cpp into pure SSM2 packet framing (0xAA init, 0xA8 single/continuous reads, capability bitmaps, scaling) over pluggable IsoTpCanTransport and KLineSsmTransport.',
      '<strong>TCM / CVT SSM2 Polling (0x7E1 -> 0x7E9):</strong> Poll 4EAT, 5EAT, and Lineartronic TR580/TR690 transmission ECUs for ATF/CVTF temp, turbine/pulley speeds, lock-up duty, and line pressure.',
      '<strong>FA20/FA24 DIT & Diesel Extended Catalogue:</strong> Add 16-bit DAM/IAM, per-cylinder roughness, intake/exhaust AVCS, TGV angle, high-pressure fuel rail, oil temp, and DPF state.',
      '<strong>SSM-III / SSM4 over UDS (ISO 14229 0x22 & 0x2A):</strong> Add a UDS ReadDataByIdentifier poll table for newer FA/FB and SGP ECUs that replaced 0xA8 memory reads.',
      '<strong>Optional SSM1 Legacy Support (Pre-1999):</strong> Scoped 1953-baud (8E1) 0x78 read loop for classic GC8 WRX/STI and BD/BG Legacy Select Monitor ports.'
    ],
    vehicles: ['FA20DIT / FA24DIT WRX, XT & Ascent', '5EAT & Lineartronic CVT Subarus', '2019+ UDS SGP Models', '1993–1998 GC8 / BG (SSM1 opt.)'],
    protocols: 'SSM2 (0xA8 / 0xAA), UDS ISO 14229 (0x22 / 0x2A), KWP2000, SSM1',
    hardware: 'Current ESP32-S3 Master Node (TTL adapter for optional pre-1999 SSM1)'
  },
  {
    phase: 'Phase 3',
    shortTitle: 'K-Line Hardware & Stack',
    subtitle: '1999–2008 SSM2 K-Line + ISO 9141-2 & KWP2000',
    title: 'Phase 3 — Unified CAN + K-Line Master Node',
    lead: 'Add a UART K-Line transceiver alongside CAN on the ESP32-S3 Master Node so one board covers 1999–2008 pre-CAN Subarus plus ISO 9141-2 and KWP2000 vehicles.',
    milestones: [
      '<strong>Master Rev 2 Hardware (CAN + K-Line on One Board):</strong> Keep SN65HVD230 (OBD Pins 6/14) and add an L9637D or MC33660 3.3 V K-Line transceiver on UART1 (GPIO 17/18 -> OBD Pin 7, 510 ohm pull-up) plus an ADC1 battery voltage divider for reliable parked sleep/wake.',
      '<strong>Native SSM2-over-K-Line (4800 bps 8N1):</strong> Run Ssm2Codec over 0x80-header serial packets to ECM (0x10) and TCM (0x18) with local-echo stripping — unlocking knock, IAM, and boost on GD/GG WRX/STI & SG Forester.',
      '<strong>ISO 14230-4 Fast Init (10.4 kbps):</strong> Hardware-timed 25 ms low / 25 ms high wake pulse on UART1 TX followed by StartCommunication (0x81).',
      '<strong>5-Baud Slow Init (ISO 9141-2 & KWP2000):</strong> Bit-banged 0x33 address at 5 bps, 0x55 sync check, KB1/KB2 handshake, and automatic P3 keep-alive.',
      '<strong>Host K-Line Simulator:</strong> Extend master/test_host with virtual single-wire echo, P1–P4 timing checks, and simulated EJ205/EJ257 K-Line ECUs.'
    ],
    vehicles: ['1999–2007 GD/GG Impreza WRX & STI', '1999–2008 SG/SF Forester & BE/BH Legacy', 'Early 2004–2006 BL/BP Legacy', '1996–2007 ISO 9141 / KWP2000 Cars'],
    protocols: 'SSM2 Serial (4800 bps), ISO 14230-4 KWP2000 (10.4 kbps), ISO 9141-2',
    hardware: 'ESP32-S3 + SN65HVD230 (CAN) + L9637D / MC33660 (K-Line Pin 7) + 12 V ADC sense'
  },
  {
    phase: 'Phase 4',
    shortTitle: 'Generic OBD-II & Ecosystem',
    subtitle: 'Any 1996+/2001+ Make + OpenDBC + Home/Relay Nodes',
    title: 'Phase 4 — Universal Generic OBD-II & Wireless Listener Ecosystem',
    lead: 'Plug into any OBD-II vehicle across CAN or K-Line, and expand the open ESP-NOW slave ecosystem with ready-to-flash Home Assistant garage stations and wireless relay/automation nodes.',
    milestones: [
      '<strong>Non-Intrusive AutoProtocolArbiter:</strong> Listen-first auto-detection across 500k / 250k CAN (11-bit 0x7DF and 29-bit 0x18DB33F1), manufacturer UDS/SSM extensions, and K-Line Fast/5-Baud init.',
      '<strong>Multi-PID Packed CAN Queries:</strong> Request up to 6 Mode 01 PIDs per ISO 15765-4 frame on supporting ECUs — 3× to 5× faster refresh on pure OBD-II cars.',
      '<strong>Full J1979 PID Discovery & OpenDBC Importer:</strong> Walk 0x00..0xC0 bitmaps, compute boost from MAP - BARO (0x33), and convert comma.ai opendbc .dbc files via dbc_to_config.py.',
      '<strong>Home / Garage Station & Automation Slave Nodes (nodes/):</strong> Reference ESP32 firmwares that listen up to ~100 m away — pushing arrival triggers, DTC warnings, oil-service reminders, battery voltage, and fuel level into Home Assistant / MQTT, or driving wireless relays around the car.',
      '<strong>Community Config Library & Browser Web-Flasher:</strong> Shared vehicle JSON presets and ESP Web Tools USB flashing directly from GitHub Pages.'
    ],
    vehicles: ['Any 1996+ US / 2001+ EU & JDM Petrol / 2004+ Diesel Car', 'Home Assistant / MQTT Garage Receivers & Track Pit-Wall Nodes'],
    protocols: 'ISO 15765-4 (11/29-bit, 250/500k), ISO 14230-4, ISO 9141-2, ESP-NOW -> MQTT',
    hardware: 'Unified Master Rev 2 + Any ESP32 Display, Relay, or Home Station Node'
  }
];

/* --------------------------------------------------------------------------
   0. Live GitHub Repository Statistics & Language Breakdown
   -------------------------------------------------------------------------- */
const LANG_COLORS = {
  'C++': '#00e5ff',
  'C': '#38bdf8',
  'HTML': '#f59e0b',
  'JavaScript': '#34d399',
  'Python': '#60a5fa',
  'OpenSCAD': '#94a3b8',
  'Shell': '#a3e635'
};

function timeAgo(isoStr) {
  if (!isoStr) return 'recently';
  const diffSec = Math.max(0, Math.floor((Date.now() - new Date(isoStr).getTime()) / 1000));
  if (diffSec < 60) return 'just now';
  if (diffSec < 3600) return `${Math.floor(diffSec / 60)}m ago`;
  if (diffSec < 86400) return `${Math.floor(diffSec / 3600)}h ago`;
  const days = Math.floor(diffSec / 86400);
  return days < 30 ? `${days}d ago` : new Date(isoStr).toISOString().slice(0, 10);
}

function renderLangBar(langs) {
  const bar = document.getElementById('ghLangBar');
  const legend = document.getElementById('ghLangLegend');
  if (!bar || !legend) return;
  const entries = Object.entries(langs).filter(([, bytes]) => bytes > 0);
  const total = entries.reduce((acc, [, b]) => acc + b, 0);
  if (!total) return;

  bar.innerHTML = entries.slice(0, 6).map(([name, bytes]) => {
    const pct = Math.max(1.5, (bytes / total) * 100);
    const col = LANG_COLORS[name] || '#64748b';
    return `<span style="width:${pct.toFixed(1)}%;background:${col}" title="${name}: ${((bytes / total) * 100).toFixed(1)}%"></span>`;
  }).join('');

  legend.innerHTML = entries.slice(0, 5).map(([name, bytes]) => {
    const col = LANG_COLORS[name] || '#64748b';
    const pct = ((bytes / total) * 100).toFixed(1);
    return `<span><i class="gh-lang-dot" style="background:${col}"></i>${name} ${pct}%</span>`;
  }).join('');
}

async function initGitHubStats() {
  // Render solid baseline language breakdown immediately so there is zero layout shift
  renderLangBar({ 'C++': 540000, 'HTML': 403000, 'C': 185000, 'Python': 68000, 'JavaScript': 45000, 'OpenSCAD': 18000 });

  const cacheKey = 'at_gh_stats_v1';
  let cached = null;
  try {
    const raw = sessionStorage.getItem(cacheKey);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (Date.now() - parsed.ts < 10 * 60 * 1000) cached = parsed.data;
    }
  } catch (_) {}

  let data = cached;
  if (!data) {
    try {
      const [repoRes, commitsRes, langsRes, runsRes] = await Promise.all([
        fetch(`https://api.github.com/repos/${GH_REPO}`),
        fetch(`https://api.github.com/repos/${GH_REPO}/commits?per_page=1`),
        fetch(`https://api.github.com/repos/${GH_REPO}/languages`),
        fetch(`https://api.github.com/repos/${GH_REPO}/actions/workflows/ci.yml/runs?per_page=1`)
      ]);
      if (repoRes.ok) {
        const repo = await repoRes.json();
        const commits = commitsRes.ok ? await commitsRes.json() : [];
        const langs = langsRes.ok ? await langsRes.json() : null;
        const runs = runsRes.ok ? await runsRes.json() : null;

        let commitCount = null;
        const linkHdr = commitsRes.headers.get('Link') || '';
        const m = linkHdr.match(/[?&]page=(\d+)>;\s*rel="last"/);
        if (m) commitCount = parseInt(m[1], 10);

        data = {
          stars: repo.stargazers_count,
          forks: repo.forks_count,
          issues: repo.open_issues_count,
          pushedAt: repo.pushed_at,
          commitCount,
          latestCommit: commits[0] ? {
            sha: commits[0].sha.slice(0, 7),
            url: commits[0].html_url,
            msg: (commits[0].commit?.message || '').split('\n')[0].slice(0, 68),
            date: commits[0].commit?.committer?.date || repo.pushed_at
          } : null,
          langs,
          ci: runs?.workflow_runs?.[0] ? {
            status: runs.workflow_runs[0].status,
            conclusion: runs.workflow_runs[0].conclusion,
            url: runs.workflow_runs[0].html_url
          } : null
        };
        try { sessionStorage.setItem(cacheKey, JSON.stringify({ ts: Date.now(), data })); } catch (_) {}
      }
    } catch (_) {
      // Offline or rate-limited: fallback figures remain displayed cleanly
    }
  }

  if (!data) return;

  const setTxt = (id, val) => { const el = document.getElementById(id); if (el && val !== undefined && val !== null) el.textContent = String(val); };
  setTxt('ghStarsVal', data.stars);
  setTxt('ghForksVal', data.forks);
  setTxt('ghIssuesVal', data.issues);
  if (data.commitCount) setTxt('ghCommitsVal', data.commitCount);

  if (data.ci) {
    const ciEl = document.getElementById('ghCiVal');
    const ciCard = document.getElementById('ghCiLink');
    if (ciEl) {
      if (data.ci.status !== 'completed') {
        ciEl.textContent = 'Running';
        ciEl.style.color = 'var(--status-exp)';
      } else if (data.ci.conclusion === 'success') {
        ciEl.textContent = 'Passing';
        ciEl.style.color = 'var(--status-verified)';
      } else {
        ciEl.textContent = data.ci.conclusion || 'Checked';
      }
    }
    if (ciCard && data.ci.url) ciCard.href = data.ci.url;
  }

  if (data.latestCommit) {
    const line = document.getElementById('ghLatestCommit');
    if (line) {
      line.innerHTML = `Latest commit: <a href="${data.latestCommit.url}" target="_blank" rel="noopener">${data.latestCommit.sha}</a> · ${escapeHtml(data.latestCommit.msg)} <span>(${timeAgo(data.latestCommit.date)})</span>`;
    }
  }

  if (data.langs && Object.keys(data.langs).length) {
    renderLangBar(data.langs);
  }
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

/* --------------------------------------------------------------------------
   1. Hero Scene Switcher
   -------------------------------------------------------------------------- */
function initHeroStage() {
  const wrap = document.getElementById('heroSceneButtons');
  const clusterImg = document.getElementById('heroClusterImg');
  const roundImg = document.getElementById('heroRoundImg');
  const titleEl = document.getElementById('heroSceneTitle');
  const descEl = document.getElementById('heroSceneDesc');
  if (!wrap) return;

  function selectScene(index) {
    const s = HERO_SCENES[index];
    clusterImg.src = s.clusterImg;
    clusterImg.alt = s.clusterAlt;
    roundImg.src = s.roundImg;
    roundImg.alt = s.roundAlt;
    titleEl.textContent = s.title;
    descEl.textContent = s.desc;
    wrap.querySelectorAll('.preset-chip').forEach((btn, idx) => {
      btn.classList.toggle('active', idx === index);
    });
  }

  HERO_SCENES.forEach((s, idx) => {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.id = `hero-scene-${s.id}`;
    btn.className = 'preset-chip' + (idx === 0 ? ' active' : '');
    btn.textContent = s.label;
    btn.addEventListener('click', () => selectScene(idx));
    wrap.appendChild(btn);
  });
}

/* --------------------------------------------------------------------------
   2. Simulator Gallery & Lightbox
   -------------------------------------------------------------------------- */
let activeGalleryList = [...GALLERY_ITEMS];
let currentLightboxIdx = 0;

function openLightbox(index) {
  const item = activeGalleryList[index];
  if (!item) return;
  currentLightboxIdx = index;
  const lb = document.getElementById('galleryLightbox');
  const img = document.getElementById('lightboxImg');
  img.src = item.src;
  img.alt = item.title;
  img.className = item.shape === 'round' ? 'round-img' : '';
  document.getElementById('lightboxTitle').textContent = item.title;
  document.getElementById('lightboxDesc').textContent = item.desc;
  lb.hidden = false;
  document.body.style.overflow = 'hidden';
}

function closeLightbox() {
  const lb = document.getElementById('galleryLightbox');
  if (!lb || lb.hidden) return;
  lb.hidden = true;
  document.body.style.overflow = '';
}

function stepLightbox(delta) {
  if (!activeGalleryList.length) return;
  const next = (currentLightboxIdx + delta + activeGalleryList.length) % activeGalleryList.length;
  openLightbox(next);
}

function renderGallery(filter) {
  const grid = document.getElementById('simulatorGalleryGrid');
  if (!grid) return;
  activeGalleryList = filter === 'all'
    ? [...GALLERY_ITEMS]
    : GALLERY_ITEMS.filter(item => item.category === filter);

  grid.innerHTML = '';
  activeGalleryList.forEach((item, idx) => {
    const card = document.createElement('article');
    card.className = 'gallery-card';
    card.tabIndex = 0;
    card.id = `gallery-card-${idx}`;
    const badgeClass = item.status === 'verified' ? 'status-verified' : 'status-experimental';
    const badgeText = item.status === 'verified' ? 'Verified' : 'Experimental';
    card.innerHTML = `
      <div class="gallery-thumb ${item.shape === 'round' ? 'is-round' : 'is-wide'}">
        <img src="${item.src}" alt="${item.title}" loading="lazy">
      </div>
      <div class="gallery-body">
        <div class="gallery-meta">
          <span>${item.meta}</span>
          <span class="status-badge ${badgeClass}">${badgeText}</span>
        </div>
        <h3>${item.title}</h3>
        <p>${item.desc}</p>
      </div>
    `;
    card.addEventListener('click', () => openLightbox(idx));
    card.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault();
        openLightbox(idx);
      }
    });
    grid.appendChild(card);
  });
}

function initGallery() {
  document.querySelectorAll('[data-gallery-filter]').forEach(btn => {
    btn.addEventListener('click', () => {
      document.querySelectorAll('[data-gallery-filter]').forEach(b => b.classList.remove('active'));
      btn.classList.add('active');
      renderGallery(btn.getAttribute('data-gallery-filter'));
    });
  });

  renderGallery('all');

  document.querySelectorAll('[data-portal-preview]').forEach(img => {
    img.addEventListener('click', () => {
      const src = img.getAttribute('src');
      activeGalleryList = [...GALLERY_ITEMS];
      const idx = activeGalleryList.findIndex(x => x.src === src);
      if (idx >= 0) openLightbox(idx);
    });
  });

  document.getElementById('lightboxCloseBtn')?.addEventListener('click', closeLightbox);
  document.getElementById('lightboxPrevBtn')?.addEventListener('click', () => stepLightbox(-1));
  document.getElementById('lightboxNextBtn')?.addEventListener('click', () => stepLightbox(1));
  document.getElementById('galleryLightbox')?.addEventListener('click', (e) => {
    if (e.target.id === 'galleryLightbox') closeLightbox();
  });

  document.addEventListener('keydown', (e) => {
    const lb = document.getElementById('galleryLightbox');
    if (!lb || lb.hidden) return;
    if (e.key === 'Escape') closeLightbox();
    if (e.key === 'ArrowLeft') stepLightbox(-1);
    if (e.key === 'ArrowRight') stepLightbox(1);
  });
}

/* --------------------------------------------------------------------------
   3. Feature Catalogue (Verified vs. Experimental + Search)
   -------------------------------------------------------------------------- */
let activeFeatureFilter = 'all';

function renderFeatures() {
  const grid = document.getElementById('featureCatalogueGrid');
  const search = (document.getElementById('featureSearchInput')?.value || '').trim().toLowerCase();
  const countEl = document.getElementById('featureCountLabel');
  if (!grid) return;

  const filtered = FEATURES.filter(f => {
    const matchFilter =
      activeFeatureFilter === 'all' ||
      (activeFeatureFilter === 'verified' && f.status === 'verified') ||
      (activeFeatureFilter === 'experimental' && f.status === 'experimental') ||
      f.category === activeFeatureFilter;
    const matchQuery = !search ||
      f.title.toLowerCase().includes(search) ||
      f.desc.toLowerCase().includes(search) ||
      f.catLabel.toLowerCase().includes(search);
    return matchFilter && matchQuery;
  });

  if (countEl) {
    const vCount = filtered.filter(f => f.status === 'verified').length;
    const eCount = filtered.filter(f => f.status === 'experimental').length;
    countEl.textContent = `Showing ${filtered.length} features (${vCount} Verified on car · ${eCount} Experimental / simulator-tested)`;
  }

  grid.innerHTML = filtered.map(f => {
    const badgeClass = f.status === 'verified' ? 'status-verified' : 'status-experimental';
    const badgeLabel = f.status === 'verified' ? 'Verified' : 'Experimental';
    return `
      <article class="feature-item">
        <div class="feature-item-top">
          <div>
            <span class="feature-cat">${f.catLabel}</span>
            <h3>${f.title}</h3>
          </div>
          <span class="status-badge ${badgeClass}">${badgeLabel}</span>
        </div>
        <p>${f.desc}</p>
        <div class="feature-foot">
          <span>${f.footLeft}</span>
          <span>${f.footRight}</span>
        </div>
      </article>
    `;
  }).join('');
}

function initFeatures() {
  document.querySelectorAll('[data-feature-filter]').forEach(btn => {
    btn.addEventListener('click', () => {
      document.querySelectorAll('[data-feature-filter]').forEach(b => b.classList.remove('active'));
      btn.classList.add('active');
      activeFeatureFilter = btn.getAttribute('data-feature-filter');
      renderFeatures();
    });
  });

  document.getElementById('featureSearchInput')?.addEventListener('input', renderFeatures);
  renderFeatures();
}

/* --------------------------------------------------------------------------
   4. Interactive Multi-Vehicle Roadmap
   -------------------------------------------------------------------------- */
function renderRoadmapPhase(index) {
  const p = ROADMAP_PHASES[index];
  const detail = document.getElementById('roadmapPhaseDetail');
  if (!p || !detail) return;

  document.querySelectorAll('.phase-selector').forEach((btn, idx) => {
    btn.classList.toggle('active', idx === index);
  });

  detail.innerHTML = `
    <div class="phase-detail-grid">
      <div>
        <span class="eyebrow">${p.phase} Engineering Scope</span>
        <h3>${p.title}</h3>
        <p class="lead">${p.lead}</p>
        <ul class="milestone-list">
          ${p.milestones.map(m => `<li>${m}</li>`).join('')}
        </ul>
      </div>
      <div class="phase-meta-box">
        <div>
          <h4>Target Vehicles &amp; Nodes</h4>
          <div class="tag-cloud">
            ${p.vehicles.map(v => `<span class="tag-chip">${v}</span>`).join('')}
          </div>
        </div>
        <div>
          <h4>Protocols &amp; Transport</h4>
          <p class="mono">${p.protocols}</p>
        </div>
        <div>
          <h4>Hardware Target</h4>
          <p>${p.hardware}</p>
        </div>
      </div>
    </div>
  `;
}

function initRoadmap() {
  const track = document.getElementById('roadmapSelectorTrack');
  if (!track) return;

  ROADMAP_PHASES.forEach((p, idx) => {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.id = `roadmap-phase-btn-${idx + 1}`;
    btn.className = 'phase-selector' + (idx === 0 ? ' active' : '');
    btn.innerHTML = `
      <span class="phase-num">${p.phase}</span>
      <h3>${p.shortTitle}</h3>
      <p>${p.subtitle}</p>
    `;
    btn.addEventListener('click', () => renderRoadmapPhase(idx));
    track.appendChild(btn);
  });

  renderRoadmapPhase(0);
}

/* --------------------------------------------------------------------------
   5. Navigation & Mobile Menu
   -------------------------------------------------------------------------- */
function initNav() {
  const menuBtn = document.getElementById('mobileMenuBtn');
  const nav = document.getElementById('siteNav');
  if (menuBtn && nav) {
    menuBtn.addEventListener('click', () => {
      const open = nav.classList.toggle('open');
      menuBtn.setAttribute('aria-expanded', String(open));
    });
    nav.querySelectorAll('a').forEach(link => {
      link.addEventListener('click', () => {
        nav.classList.remove('open');
        menuBtn.setAttribute('aria-expanded', 'false');
      });
    });
  }
}

document.addEventListener('DOMContentLoaded', () => {
  initNav();
  initGitHubStats();
  initHeroStage();
  initGallery();
  initFeatures();
  initRoadmap();
});
