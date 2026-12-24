# Screen 1 — ESP32-C3 Round Telemetry Display (1.28")

Part of the [automotive-telemetry](../../README.md) system:

- **This screen** — an all-in-one ESP32-C3 board with an integrated
  1.28" circular GC9A01 IPS display and CST816S touch. Listens to an ESP-NOW
  broadcast firehose and renders fully configurable gauges (LVGL 8). No vehicle
  logic on board — 100 % driven by `layout.json` and a web-based Gauge Studio.
- **Master Node ([`master/`](../../master/), blueprint in
  [`MASTER_NODE_BLUEPRINT.md`](../../master/MASTER_NODE_BLUEPRINT.md))** — a classic ESP32 +
  CAN transceiver that parses the vehicle bus (OBD-II polling + raw DBC-style
  sniffing, incl. the electrical system) and broadcasts engineering units over
  ESP-NOW in multi-frame bursts (unlimited metric count, ≤250 B per frame).

The only shared coupling is the packed contract in
[`include/MasterPacket.h`](include/MasterPacket.h) — keep the copies in
`master/include/` and `screens/screen2-cluster/include/` byte-identical.

## Build & flash (Slave)

```bash
pio run -t upload
```

No filesystem upload: the Gauge Studio page is compiled into the firmware,
and a first boot writes a built-in layout by itself. For the full example,
open `data/layout.json` in the studio's **Device** tab (Layout file, "Open a
file…") and Save.

> **Never run `pio run -t uploadfs` on a display in use.** It replaces the
> whole LittleFS partition - the layout, the uploaded backgrounds and (on the
> cluster) the touch calibration with it. Upload backgrounds from the studio's
> **Device** tab instead.

Serial console runs on the board's native USB-C (115200).

> Uploads use `board_upload.before_reset = usb_reset`. This board talks over the
> C3's native USB-serial-JTAG, where the classic DTR/RTS auto-reset does not
> reliably enter download mode — without that setting, uploads fail with
> *"Wrong boot mode detected (0xc)"*.

> **Before first flash:** verify the pin map in
> [`include/HardwareConfig.h`](include/HardwareConfig.h) against your board —
> it is the single source of truth for every GPIO.

## Using the display

| Control | Action |
|---|---|
| Swipe left / right | Next / previous screen |
| Swipe up | Cycle day-night source: auto → forced day → forced night |
| Swipe down | Reset all peak values |
| Tap | Toggle peak-value display |
| Hold 5 s | Start config AP **Telemetry-Gauge-Config** → open `http://192.168.4.1` (Gauge Studio) |
| Hold 5 s (in config mode) | Reboot & apply |
| Side button, tap | Next screen (works with gloves) |
| Side button, 2.5 s | Same as the 5 s touch hold |

**If the side button does nothing**, it is on a different GPIO than assumed.
Swipe to the **DIAGNOSTICS** screen and watch the `GPIO` row while holding the
button — it lists the candidate pins live, e.g. `9H 8H 20H 21H`. The one that
flips to `L` is your button. Put that number in the studio's Settings tab
(Side button GPIO), save and restart; no rebuild needed.

The default is GPIO9, the ESP32-C3 download strap. The strap is only read while
the chip resets, so it is free as a runtime input, and holding it while plugging
in USB still enters the ROM bootloader.

Gauge Studio has five tabs. **Screens**: add, order and edit screens (the dash,
arc gauges, needle tachometers, 2/4-way splits, text lists, trend charts, the
G-meter, the performance timers, the parking screen, the car from above, the
five about the car's health, diagnostics) with a live circular preview -
each type offers only what it draws, and its background (texture, gradient,
image, bezel). **Lamps**: the warning lamps and their strip. **Watchdog**:
values guarded on every screen. **Settings**: display (with the backlight by
day and at night, shown on the display as its slider moves), alerts, the
master and network, the side button - each setting in one place. **Device**: the
display's figures, live telemetry, what it remembers of the car, background
images (LVGL `.bin`) and the layout file, to keep a copy, open one, or upload one straight to the display
as it is (as the master's settings Upload does; the display keeps its touch
calibration and any network setting the file leaves out). Save sends the
layout as a file, which the display writes to flash as it arrives and only
then reads. Ready-made layouts are in `layouts/` (a daily one and a race one;
see its README).

**Driving screens.** `gmeter` draws the car's acceleration as a dot in a
friction circle (up speeding up, down braking, left in a left-hand bend; rim
`max_g`). `perf` times 0-100 km/h, 80-120 km/h and the quarter mile here on the
display, from the master's speed on the master's clock: stand still for half a
second to arm a standing start; 80-120 times itself whenever the speed passes
80 on the way up. Layout version 3 adds both to an existing layout once.
`park` shows the steering wheel as it is turned, an arc from straight ahead to
full lock (`steer_max`) and STRAIGHT in green within `straight_deg` of the
centre; with `view` "path" it shows the car from above instead, with the lines
its corners will take. Layout version 4 adds it once.
`car` shows the car from above, front up: the doors swung out in amber when
open, boot and bonnet, the indicators at its corners, the headlights, the front
wheels turned by the steering, and the path its corners will take - ahead, or
back from the rear bumper in reverse - with what is open in words above it
("ALL SHUT", "DOOR FL + BOOT"). The path is a single-track model: the road
wheels turned by the steering angle over `steer_ratio` (15), about a centre on
the rear axle's line `wheelbase_mm` (2750, the Legacy BM's) behind the front
one. A door the master does not know is drawn faint, never as shut. Layout
version 6 adds it once.
`horizon` is an aircraft's attitude indicator for the road: the horizon turns
with the bank and moves with the slope (uphill the sky grows), with the slope
in % and degrees and the bank in degrees with the side that is low, from the
master's road pitch, bank and slope (0x1021-0x1023; the master works them out
from the stability unit's accelerometers - level it once on the master's Car
tab, *Level here*). `range` (20) is the slope at the dial's edge. Layout
version 7 adds it once.

`cvt` is the Lineartronic CVT at a glance: the lever's letter with the step
beside it (the virtual 1-4 in D, M1-M6 in the manual gate with the shifts the
gearbox will take), the mode, the pulley ratio on a bar from LOW to OD, the
torque converter as OPEN / SLIP / LOCK with its slip, and the CVT fluid
(amber from 110 °C, red from 120).

**The CVT's manual gate.** With the lever in M the dash's gear box shows the
manual gear (M1-M6, 0x1016) and, beside the digit, the shifts the gearbox will
take (0x121A up, 0x121B down), as the car's cluster does.

**Screens that come up by themselves.** Any screen can have conditions of its
own (studio: *Show this screen by itself*): the gear, the speed or any metric,
all of which must hold. The display then changes to it, and goes back to the
screen before once they stop holding - after a wait you set, or at once when
one of its "go back at once" conditions holds. A swipe keeps the screen you
chose. The parking screen ships with one: in reverse, back 10 s after it or at
once above 15 km/h (`src/ui/AutoScreen.h` has the details). *Only by itself*
(`"swipe": false`) leaves a screen out of the swipe order and the page dots,
so only its rule brings it up.

**Counters that start again.** Some of the car's counters fall back to 0 by
themselves: the engine computer's misfires of a cylinder, seconds after the
last one. A gauge ticked *A counter: show its total this drive* (`"count":
true`) shows what its value has gone up by, added up here on the display - the
master passes on what the car says and nothing of its own. The regular round's
misfire screen has one for each cylinder, and comes up on a single misfire.

**The car's health, in five pages.** What they show takes more than the reading
of the moment: the display works it out and remembers it (`src/ui/CarBook.h`),
the master goes on passing on what the car says. The map, the tanks and the
silent computers outlive the ignition in a file of their own (`/carbook.bin`,
written while the car stands); the studio's Device tab shows them, keeps a
copy and clears them.

- `engine_map` - where in its range the engine is corrected, pulls its timing
  and misfires: engine speed across, load up (`load_metric`, torque in Nm by
  default, `load_step` a band). A tap goes from the fuel correction to the
  timing pulled to the misfires; a red dot in a cell is a misfire there,
  whatever is shown, with the cylinder named under the map. The white frame is
  where the engine is now. `layer` is what it starts with.
- `battery` - the current in or out, with voltage and temperature, the
  alternator's mode and a bar for every moment since the start; once charging
  has died away, what the stop and the start had cost in Ah. Without a current
  (SSM2 0x271) the bars are the voltage.
- `fuel_test` - this tank against the ones before: the most timing pulled,
  misfires, consumption and the fuel correction. A fill-up starts the next
  column by itself: the level settled `fill_pct` (12) higher after a stop.
- `inspection` - the engine computer's self-tests, done and still open, with
  the trouble codes and how far the car has driven since they were cleared:
  what an inspection reads out. Clearing codes starts all of them over.
- `computers` - which of the car's computers talk, each known by values only it
  sends (`computers`: up to eight, `label` and up to three values;
  `ignition` for those that go off with it). One that stops while the others
  talk on is silent: its name goes red, with how often and how long it has
  been before. The `silent` lamp says it on any page ("GEARBOX SILENT", once),
  some five seconds after its values stop coming; the master repeats a last
  value for a while (`metric_ttl_ms`), so with 10 s there it is some 15 s after
  its last word.

Two values of the display's own go with them, for rules, gauges and lamps:
0xE001, the computers silent now, and 0xE002, the self-tests left. They are
never on the air.

**Trouble codes and the oil change.** The check-engine card names the codes the
master read (`P1718 TCM 2/2`, then what it means), one every 3 s; with the
car's lamp off, a `codes` card shows pending or remaining codes once. The
`service` lamp (a spanner) comes on amber 500 km before the oil change the
master's portal is set for, and reads `OVERDUE` after it.

## The watchdog (guard)

Two separate alarm paths, and it matters which one you edit:

| | Per-gauge `thresholds` | **Watchdog** (`watchdog.items`) |
|---|---|---|
| Where | On one screen | Global — its own **Watchdog** tab in the studio |
| Needs the metric on a screen | Yes | **No** |
| What happens | That widget recolors and pulses | A **warning triangle pops up over whatever screen is showing** |

The watchdog is the safety guard: give it a list of metrics with limits, and it
polices them all the time regardless of what you are looking at. The card names
the metric, its live value and the limit it broke. Critical pulses its border,
warning is steady. **Tap the display to acknowledge** and mute that one fault
for `global.alert_ack_ms` (default 30 s) — an escalation to critical, or a
second fault, re-arms it immediately, so muting can never hide something new.

Alarms are evaluated on the **raw** value rather than the smoothed display
value, with hysteresis so a reading sitting on a limit does not flicker.

**The pop-up is optional per metric.** Untick *Show pop-up alert* (or set
`"popup": false`) to police a metric silently. That is the right choice when
the metric already has a gauge whose red zone makes the fault obvious — a card
on top would only cover the reading you are trying to read. RPM ships this way,
since the tachometer already goes red at the redline. A silent item is still
evaluated and still counts toward the card's "+N more" badge.

## If transitions feel rough

`global.swipe_anim` picks the transition: `over` (default, cheapest — only the
incoming screen moves), `move`, `fade`, or `none` (instant, always perfectly
smooth). Shorten `swipe_anim_ms` too. The single most expensive thing you can
put on a screen is `background_asset` — LVGL re-reads file-backed images from
LittleFS on *every* repaint, so prefer `bg_grad` (free) or `texture`
(`carbon`/`mesh`, compiled into the firmware).

## Repository map

| Path | What it is |
|---|---|
| `platformio.ini`, `partitions_custom.csv` | Slave build config, 2 MB LittleFS partition |
| `include/HardwareConfig.h` | **All** pins & board constants (single source of truth) |
| `include/MasterPacket.h` | ESP-NOW data contract (metric registry, flags, packing) |
| `include/lv_conf.h` | LVGL v8 configuration |
| `src/` | `main` + `DisplayManager` `TouchManager` `NetworkManager` `ConfigManager` `UIBuilder` `TelemetryStore` |
| `data/layout.json` | Annotated example layout (dash, tach, coolant, electrical, powertrain, overview, G-meter, timers, diag) |
| `data/www/index.html` | Gauge Studio single-page app (compiled into the firmware by `tools/embed_studio.py`) |
| `data/assets/*.bin` | Uploadable backgrounds: carbon weave, brushed metal, HUD rings |
| `src/ui/Textures.h` | **Generated** — compiled-in textures and the GT dial face |
| `tools/make_assets.py` | Regenerates both (`python tools/make_assets.py`) |

## Look and feel

The default screens are styled as a GT / sports cluster: a near-black carbon
dial with a deep vignette, one red index at twelve o'clock, and white numerals
with a single warm and a single cool accent. Nothing else is bright, because
the needle and the numbers are what you actually read at a glance.

Two knobs control it, both per screen:

- **`dial_face`** — the drawn-on bezel rings and rim pips. Default on; the GT
  screens set it `false`, since concentric rings against black read as grid
  lines and fight the widget's own ticks.
- **`texture`** — `gt_dial` (full-screen carbon face), `gt` / `carbon` /
  `mesh` (32 px tiles), or `none`. All are **compiled into the firmware**, so
  drawing one is a blit with no filesystem in the path.

Contrast that with `background_asset`, which points at a LittleFS file: LVGL
re-reads file-backed images line by line on *every* repaint, so a 240×240
background costs ~115 KB of flash reads per full repaint. That mechanism still
exists for your own uploads, but nothing in the default layout uses it.

Regenerate or restyle the artwork by editing `tools/make_assets.py` and
running it — it emits both the compiled header and the uploadable `.bin`s.
| `../../master/MASTER_NODE_BLUEPRINT.md` | Full master-node engineering blueprint |
| `../../master/` | Standalone PlatformIO project: the master firmware |
