# CLAUDE.md

CAN-bus telemetry for the owner's 2010 Subaru Legacy B4: a master that reads
the car's bus and broadcasts over ESP-NOW, and two screens that draw it. The
master works on any car with CAN OBD-II (ISO 15765-4) - see "Other cars"
below - as a tree of car-type forks (`vehicles/README.md`): generic, then
subaru, then the owner's car under it. His car is the reference and must
behave exactly as before. See README.md for the layout. Three standalone
PlatformIO projects:

- `master/` - ESP32-S3 DevKit (16 MB, CH343 USB bridge) + SN65HVD230 on the OBD port
- `screens/screen1-round/` - ESP32-C3, 1.28" round GC9A01 + CST816S touch, LovyanGFX
- `screens/screen2-cluster/` - Guition JC4827W543 (ESP32-S3, 4 MB flash, 8 MB PSRAM), 4.3" 480x272 NV3041A QSPI + GT911, Arduino_GFX

and two listener boards (`nodes/README.md`, any ESP32; neither in the owner's
car): `nodes/home-assistant/` (at his home, by a window: the car, its drives
and trips to Home Assistant over MQTT) and `nodes/relay-controller/` (relays
and PWM outputs from the car's values), sharing `nodes/lib/TelemetryListener/`.

## Commands

```bash
python scripts/test_all.py                    # everything: sync checks + the harnesses
python scripts/test_all.py sync master        # or any of: sync master master-psram master-asan screen1 screen2 nodes
python nodes/test_host/run.py                 # the listener nodes: their logic, and the Home Assistant node's firmware whole on a stand-in board
python nodes/test_host/run.py visits          # one of the board's tests, with its log
HASS=.../hass python nodes/test_ha/run.py [--screens out/]   # the Home Assistant node against a real Home Assistant and broker (its docstring says how to get them; not in test_all)
python3 -m platformio run -d nodes/home-assistant [-e esp32c3|esp32s3]   # a listener node's firmware (also nodes/relay-controller)
python nodes/tools/ha_catalogue.py            # after adding metric IDs: how each value appears in Home Assistant
python scripts/check_sync.py                  # just the copies-and-generated-files rules below
python master/test_host/run.py [scenario] [-v]                 # master in a simulated car (device_config: every fixture)
python master/test_host/run.py --psram                         # ...every scenario on a module with 8 MB of PSRAM
python master/test_host/run.py --asan                          # ...with the memory-error detector (a write past a buffer; own build directory)
FUZZ_SEED=7 python master/test_host/run.py --asan fuzz_day fuzz_portal   # another random run (also fuzz_bus _settings _stored _elm); without it the suite's own, always the same
python master/test_host/portal_live.py                         # the master's portal in a browser, on the simulated car (http://localhost:8080; build it with run.py first)
python master/test_host/phone_live.py                          # the phone link for a real phone or an emulator, on the simulated car (port 4030; its docstring)
python master/test_host/run.py portal_teach                    # the portal's teach-by-doing analysis, in Node
python screens/screen1-round/test_host/run.py [scenario]       # screen renders -> test_host/shots/*.png
python screens/screen1-round/test_host/run.py studio_page      # the studio page against the firmware, in Node
VALUES=d1.txt,d2.txt python screens/screen1-round/test_host/run.py replay_values   # recorded drives, as the displays receive them, through the pages about the car's health (test_host/README.md)
python3 -m platformio run -d master           # firmware build (also screens/screen1-round, screens/screen2-cluster); `pio run -d ...` on the owner's PC
python3 -m platformio run -d master -e generic # another car-type fork's master (-e subaru); the default env, master-bridge, is the owner's car
python scripts/owner_car_unchanged.py [--psram] [scenario ...]   # every scenario of main, on main and here: CAN + ESP-NOW traffic must be identical
python scripts/owner_car_unchanged.py --new 0x0501   # ...where this checkout passes on one value more: all the same without its row, and with it the car asked the same as often
python master/test_qemu/run.py [--readers] [--extra-ids 45] [--seconds 600]   # the real master firmware in Espressif's QEMU (needs $QEMU_ESP32S3; not in test_all)
python master/test_qemu/run.py --replay drive.log [--settings cfg.json]   # ...fed a recorded candump log (a real Subaru's: test_qemu/README.md)
python master/test_qemu/run.py --replay d1.log --once --flash two.bin     # ...one drive, the car off; run d2.log on two.bin after: a power cycle between drives
python master/test_qemu/run.py --ota                # ...a Wi-Fi firmware update, kept, a second one crashing, rolled back
python master/test_qemu/run.py --settings cfg.json --upload   # ...the portal's settings upload at falling free heap, now and as it was
python master/test_qemu/run.py --psram              # ...the PSRAM build on a machine with 8 MB of octal PSRAM
python master/test_qemu/run.py --psram --blackbox   # ...the black box kept, the car stopping, saved through LittleFS
python master/test_qemu/run.py --psram --replay d.log --settings cfg.json --profile   # ...what each core is doing, 5,000 looks a second
python master/test_qemu/trace.py --replay d.log --settings cfg.json --task twai_rx   # every instruction the chip executes for 0.4 s, counted, with its code cache
python master/tools/build_portal.py           # after editing master/tools/portal_page.html or WebPortal.cpp.in
python master/tools/known_catalogue.py        # after adding metric IDs to MasterPacket.h
python master/tools/canrec.py canrec.bin [--events]   # a raw bus recording or a black box (portal Bus tab) -> candump log
python master/tools/drive_stats.py settings.json drive.log   # what the screens' rules would see in a recorded drive
python master/tools/drive_stats.py settings.json --layout layout.json drive.log   # ...a layout's rules and lamps played over it: how often, when, how long
python master/tools/dbc_to_config.py car.dbc [--base settings.json]   # a car's DBC (opendbc) -> the master's signals
python scripts/make_layouts.py                # the shipped screen layouts (screens/*/layouts/ and vehicles/generic/layouts/), from one script
```

The harnesses are the only way to exercise the firmware's logic without
hardware. `master/test_qemu` (its README) runs the real compiled master on an
emulated ESP32-S3 - real stacks, heap and both cores, which the harness cannot
show - against a simulated car; it has no radio and no CAN error counters (the
settings file and the drive log work: its flash is read in DIO mode, QEMU
misreads QIO), and is a test build that must never be flashed. QEMU itself now
and then segfaults early in a boot; run.py tries again (3 times, 5 with --ota).
In a cloud session `scripts/cloud-setup.sh` (session-start hook) has installed
what they need; if it printed "NOT set up", say so rather than skipping the
tests. Firmware builds need `*.platformio.org` on the environment's network
allowlist; if the build cannot download, say so - CI builds all three anyway.

## How to deliver a change

1. Work on a branch. Add or extend a harness scenario for what you change
   (`master/test_host/tests/scenarios.cpp`, `screens/*/test_host/tests/ui_tests.cpp`
   - the latter is shared, so the same file goes in both screens).
2. `python scripts/test_all.py` must pass before you finish.
3. Open a pull request and explain what changed and how it was tested. CI
   (`.github/workflows/ci.yml`) runs `Tests - sync/master/master-psram/master-asan/screen1/screen2` and
   `Build - <project>`; all must be green. Screen renders are attached to the
   run as artifacts - look at them after any UI change.
4. Say plainly what still needs the hardware: nothing here can flash a board.

## Rules from the owner - always

- **Nothing done for other cars may change the owner's Subaru** ("do not under
  any circumstances hurt my code of the subaru", 2026-12-19). Work for other
  cars is done on the `general` branch and goes into `main` only when he asks
  (he did on 2026-12-20: pull request #40, the forks and the generic core).
  His car is the `subaru/legacy-bm-2010` fork, the master's default build
  (`master-bridge`, and every build that names no fork). Before pushing
  anything on `general`: `python scripts/owner_car_unchanged.py` (and
  `--psram`) must report every scenario of `main` that runs as his car the
  same - every CAN frame and ESP-NOW packet his master sends, at the same
  moment (CI runs it on the `general` pull request; `same~`: every one of them,
  the run only stops some milliseconds later). A scenario run as
  another fork (`vehicleSelect`; the trace's `fork=`) drives another car: it
  is listed, its differences are what work for other cars is meant to make,
  and it does not count. A difference in his is a change to his car: find it
  (`--show <scenario>`) and put it behind a fork, never accept it.
- **The master passes on what the car says and nothing of its own** ("the master
  never sends a special signal, other than the signals the ecu gives, it just
  passes that and stream it on esp now ... All of this kind of logic to find out
  the counter should be in the screens! That's a law!!", 2026-12-23, when the
  master had been made to count misfires). No new value worked out by the master
  - no count, event, total or "just now": what a reading means is for the
  displays to find out (a counter's rise: `MetricSample::counted` in the
  screens, a gauge's `"count"`). The values the master
  already derived by then (power, converter slip, boost, AFR, the road's slope
  and bank, G until it is taught, the lever and "a door open" from single bits,
  the oil change, the trouble codes) stay as they are until he decides; none are
  added.
- **Never disable or reduce what the master does on the active bus.** New
  safety behaviour must add to it (the bus guard, the power-on settle wait,
  listen-only are all opt-out-able extras), never remove requests or learning.
- **The master's saved settings and learned signals must survive every
  firmware update.** Config is `/config.json` on LittleFS (`MasterConfig`;
  mounted three times before it is ever formatted - `config_mount_glitch`).
  New keys get defaults when absent; do not bump `CFG_VERSION` without a
  migration that touches only what changed, and never re-seed tables for a
  newer version (that once erased every learned signal). The harness scenario
  `device_config` replays every settings file read off the car
  (`master/test_host/fixtures/`) and must show 0 differences for each. The
  settings before the last save stay beside them (`/config.bak`), a file that
  will not read is set aside (`/config.bad`), and a boot takes the first of
  config.json, config.tmp and config.bak that reads (`config_unreadable`); one
  that did not read for want of memory is never written over by a save of the
  master's own, whatever stands in for it that boot (`_keepStored`).
- **Colours: the round screen's cyan scheme is the reference.**
  `include/Palette.h` is identical in both screens; an amber re-theme was
  rejected outright. Match the round board, don't redesign it.
- **Never `uploadfs` a screen** - it wipes the layout and touch calibration.
  The Gauge Studio page is compiled into the firmware (`tools/embed_studio.py`).
- Cloud sessions cannot flash hardware. Flashing happens on the owner's PC:
  full `esptool read_flash` backup and `verify_flash` first, check the
  partition table matches the build, plain `pio run -t upload`, then read back
  the settings partition. The master's table gained the `logs` partition on
  2026-11-17 (the first upload after it writes the new table; the settings
  partition, 0x670000 + 0x180000, must read back identical to the backup).
  From that firmware on, the master also updates over Wi-Fi (below); the
  screens have one app slot each and are USB only.

## Things that must stay in sync (`scripts/check_sync.py` enforces them)

- `include/MasterPacket.h` and `include/DtcText.h` (trouble-code names)
  byte-identical in master and both screens - and in the listener nodes
  (`nodes/lib/TelemetryListener/MasterPacket.h`,
  `nodes/home-assistant/include/DtcText.h`); `include/AirPacket.h` in master
  and `nodes/lib/TelemetryListener/`; `include/SelfTests.h` (the car's
  self-tests by name) in both screens and the Home Assistant node. Metric store sizes move together
  on all three nodes. DtcText.h's table is `static`: one source file per
  project includes it (DiagCodes.cpp, Telltales.cpp, Entities.cpp).
- Shared by the two screens, change both: `include/Palette.h`,
  `include/TelltaleIcons.h`, `src/ui/Telltales.*`, `src/ui/PerfTimer.*`,
  `src/ui/DriveViews.*`, `src/ui/AutoScreen.*`, `src/ui/FastDraw.*`, `src/ui/NumText.h`,
  `src/ui/CarBook.*`, `src/ui/HealthViews.*`,
  `src/telemetry/TelemetryStore.*`, `tools/embed_studio.py`, `tools/make_icons.py`,
  `tools/telltale_icons.json` and all of `test_host/`.
- Generated, never edit by hand: `master/src/WebPortal.cpp` (from
  `master/tools/portal_page.html` + `WebPortal.cpp.in` via build_portal.py),
  the studio metric catalogue in `screens/*/data/www/index.html` (from
  MasterPacket.h via known_catalogue.py), `screens/*/src/config/StudioPage.h`
  (from `data/www/index.html`; every firmware build regenerates it) and
  `nodes/home-assistant/src/Catalogue.cpp` (nodes/tools/ha_catalogue.py; it fails
  on a metric ID without a row there). The node's `src/Page.h` is made by every
  build from `page/index.html` and `for-home-assistant/`, and not in git.
- Copied into the studio page by hand: the lamp symbols (`ICONS` in
  `data/www/index.html` = `tools/telltale_icons.json`), and its preview's
  colours (`PV`, `TONES`) must all be `Palette.h` colours.
- The studio page (`test_host/studio_tests.js`, the `studio_page` scenario,
  not check_sync): its script between `@shared-begin` and `@shared-end` is the
  same on both screens - BOARD decides what differs, and only the preview
  drawing after it is each board's own. Every setting the firmware reads from
  the layout's global, network, watchdog and warnings blocks is one row of the
  page's `SETTINGS`, once, with the firmware's default (the old page had the
  watchdog's pop-up switch on two tabs, the cluster's button on GPIO 9 and
  defaults the firmware never used). The screen editor (`TYPES`,
  `DASH_PARTS`, `BG`) offers per board and type only what that screen draws:
  every key it writes must be read where UIBuilder.cpp builds that type, and
  its number defaults are the firmware's. A new layout key gets a row or a
  field there and nowhere else.

## Platform traps

- Pinned `espressif32@6.9.0` (Arduino core 2.0.17) and exact library versions
  in every platformio.ini. Do not upgrade: the ESP-NOW callback signature
  changes in core 3, and the cluster's `GFX Library for Arduino` must stay at
  1.4.9 (later versions need core 3).
- **All three are compiled for size**, the core's own `-Os`: it comes after
  `build_flags` on the compiler's line and the last one counts, so the `-O2` there
  never did anything. With `-Os` in `build_unflags` it does, and buys next to
  nothing (2026-12-24, `test_qemu/trace.py` and the screens' pages traced alike):
  5-10 % fewer instructions, and as much again lost to the code cache - 16 KB,
  a microsecond a miss. The master and the cluster are no faster, the round
  screen's drawing 6 %, for 73 to 107 KB of flash each (the round's would be 98.6 %
  full); and at `-O2` the S3's compiler dies on the cluster's `loadScreen()`. What
  is worth having: fewer things done, and less code touched to do them.
- LVGL heap is the real limit on the screens. The PC build is 64-bit, so the
  harness estimates device use from `-m32` struct sizes (`boot_all_screens`
  prints it). Check it after any UI addition; the cluster once overflowed.
  A layout too big for it (`layout_too_big`, 2026-11-30): LVGL does not report
  running out - the next widget comes back null and the display reboots into
  the same layout for ever (a plain upload keeps it; only a USB erase got out).
  `UIBuilder::begin` builds a screen only with room for its kind at its biggest
  (`UIBuilder::screenRoom`, each board's own table: every kind at its most
  cells, rows, traces, points and ticks plus a quarter, measured by
  `screen_room`), the lamp strip and alert card after (`UI_AFTER_SCREENS`) and
  2 KB (`UI_HEAP_MARGIN`); else it and the rest of the layout are left out - a
  toast, the log, `/api/info` `screens_left_out` and the studio's device info
  say so. The harness answers the guard (`uiLvglFreeFn`) with its device
  estimate. A new kind of screen, or an option that makes one bigger: into
  `addHeavyScreens` and its row of `screenRoom`.
- LVGL 8 cannot zoom `ALPHA_8BIT` images (draws nothing); U+00B7 is not in the
  fonts (use U+2022).
- **Drawing on the screens: only what can be seen** (2026-12-24; `src/ui/FastDraw.*`,
  `NumText.h`, both shared; the harness's README, "the same picture for less").
  LVGL draws everything whose rectangle touches the area being redrawn, and a
  dial's ring, arc and ticks have the whole dial for theirs: nine tenths of the
  race rev counter's work came to nothing. Now they are asked first
  (`fastDrawInstall()` on the display driver before it is registered,
  `fastDrawMeter()`; the linker's `--wrap=_lv_draw_mask_cleanup` is part of it,
  in `platformio.ini` and `test_host/run.py`); a figure redraws its changed
  digits (`fastDrawText()`, never `lv_label_set_text()` for a value); an arc, a
  bar or a needle is set only when it would stand elsewhere
  (`fastDrawArcMoves/BarMoves/NeedleDeg`, `numReadsSame()`); numbers are
  formatted in integers (`numText()`: `%.1f` is 10,000 instructions on a chip
  without doubles, and gives "-0"); of a page sliding away only what is still
  in sight is drawn (`coverOutgoing()`); a tick takes each value from the store
  once (`sampleOnce()`). Whatever is added must draw the picture a
  full redraw would: `frames_shipped/_daily/_race` compare every frame.
- **A page change on top of a page change** (`slide_cut_short`): LVGL ignores
  `lv_scr_load_anim()` back to a page while the change away from it has not
  begun (its `scr_to_load`), and the page then on show was one nobody updated -
  frozen until the next swipe. `loadScreen()` starts the pending one first
  (`lv_anim_refr_now()`).
- ArduinoJson 7 takes a `const char[N]` for a string literal and keeps only
  its address. In a const method every member array is one: put it in as
  `(const char *)`, which is copied, or the document reads the live table
  after its lock is let go - the save measured one thing and wrote another
  while the learner moved the signals (`config_doc_snapshot`, 2026-11-18).
- Cluster: `board_build.arduino.memory_type = qio_opi` and
  `board_upload.flash_size = 4MB` are required (wrong ones boot-loop); the
  GT911 is mounted 90 degrees out and gestures run on measured axes
  (`TouchCal`), not a coordinate mapping. The layout's `touch_swap_xy`,
  `touch_invert_x/y` and `touch_native_w/h` are no longer read (they only
  moved the point LVGL is given, which no widget uses, and the diagnostics
  readout); the studio drops them from a layout it loads.
- **A screen's layout save** ("the screens won't save settings", 2026-11-27):
  the studio's Save is a form's file, POST `/api/layout`, written to the flash
  as it arrives (`/layout.up`) and parsed from there into the place of the
  layout in memory, which is let go first (`ConfigManager::applyLayoutFile`,
  `studio_save_streamed`); then renamed over `/layout.json`. Held in memory
  the body was there three times (the server's buffer, its String, the
  handler's copy) beside a probe document and a by-value copy of it: about
  70 KB above the stored layout for the example one (32-bit model), more than
  the C3 has left with its AP up and tight in the cluster's internal RAM -
  now about 1.5 KB. A layout that will not parse or has no screens, or a
  flash that will not take it, changes nothing and puts the stored layout
  back; the page shows the display's reason. The device's `touch_cal` stands
  over the upload's, and so does every `network` key the upload leaves out
  (the master's channel, the AP name and password: a file from another
  display must not move this one off the channel - `layout_upload_keeps_network`).
  A bare JSON body (curl) streams the same way. The studio's Device tab also
  has "Upload to the display": a file sent as it is, as the master's
  settings Upload works, then the editor reloads what the display took.
- Master bus rules: only the TWAI RX task may reinstall or uninstall the
  driver; everything that transmits goes through `diagGuardOk()` /
  `diagBusLock()` and hands its frame over with `masterTransmit()` (under
  `s_twaiReg`: only to a controller running in normal mode with its pad
  attached, never into reset mode or a reinstall); in normal mode the
  controller also ACKs and error-flags.
- **Off means off** (`car_off_tx*`, `ecu_gone_quiet`, `restart_off_bus`):
  nothing is sent once nothing has been heard for 250 ms (`TX_LIVE_MS`), and
  `busGuardTask` aborts a frame of ours left unacknowledged on a quiet bus - a
  controller retransmits one back to back for ever (an error-passive sender's
  ACK errors never make it bus-off). Ten requests in a row unanswered and the
  OBD-II poller drops back to the PID 0x00 probe (every 10 s) instead of
  asking every PID while the ECU is off. `masterBeforeRestart()` takes the
  controller off the bus and latches the TX pad recessive (RTC hold) across
  every portal restart; `txRecessiveBoot()` drives the pin before releasing it.
- **A stamp written by another task: read it, then the clock**
  (`sleep_busy_bus_race`). `s_lastCanMs` is written by the receive task on
  core 1; `millis() - s_lastCanMs` evaluated the other way round wraps to 49
  days when a frame is stamped in between, and the sleep check put the master
  to sleep on a busy bus (QEMU, a real 40-minute drive, 2026-11-17).
  `settleLeft()`, `heardWithin()` and `diagBusAlive()` already read it first.
  The harness shows such races only through `simrtos::g_afterMillis` (other
  tasks run right after a clock reading, as a preemption or the other core).
  Where one clock reading serves many stamps (a broadcast, the derived values,
  a drive-log row), compare with `ageAt(now, stamp)`: newer than `now` is an
  age of 0. As plain differences a value just heard gave way to a derived one -
  the car's own G to the one from the speed's slope - or was left out of a
  broadcast (`stamp_races`, 2026-12-23).
- **A flash write stops everything** (`FlashWrite` in MasterTelemetry.h,
  `drive_log_no_holes`, 2026-12-23): an erase is 30 to 46 ms a 4 KB block on the
  car, in which neither core runs and the CAN interrupt with them: the
  controller's FIFO keeps five frames, some 45 are lost, and so is an answer to
  a question of ours. In its black box of Dec 4, 406 of them in 892 s (the
  drive log's, two a write). So what writes the flash in a drive does it in the
  scope of a `FlashWrite` - `masterBusStall()`, and the diagnostic bus held, so
  that no question is out meanwhile - and writes little: whole LittleFS blocks,
  to the block's end (an append to a part-full block erases another to copy it
  to). A save the master asks for itself (a learned signal, the VIN) waits for
  the car to stand still, two minutes at most (`autoSaveDue()`,
  `autosave_standstill`); one from the portal, before a restart or a sleep does
  not. Nor count what a directory holds or a partition has free at every write:
  LittleFS opens every file and walks every used block for it (`usedBytes()`
  and `totalBytes()` alike). The simulator charges for all of it with
  `simfs::timed` (off by default; `erases`, `walks`, `entries` count always).
- **Asking the car** (`pacing_p2can*`, `obd_two_ecus`, `obd_pending`,
  `dtc_functional_fc`, `dtc_tcm_silent`): one request on the bus at a time,
  whoever sends it - the OBD-II poller, SSM2, the code reader and the
  computers' scan, search and reads all take `diagBusLock()` - and the lock
  is kept until that request is settled:
  answered by every computer known to answer it, refused, or P2CAN since it
  went out (`obdAsk()`: the longer of `obd_to` and `obd_p2can`; "still
  working", 0x78, is waited on for up to 2 s). `obd_to` alone used to end the
  wait and free the bus: with the car's 25 ms, an ECU answering in 35 ms was
  counted silent (its PIDs backed off to a trickle) and in Auto SSM2 put a
  15-frame request into the answer. Anything new that asks must hold the lock
  the same way. `s_pidResponders` is who answers each PID: a 0x7DF request
  waits for each of them, and where the engine ECU answers a PID another
  computer's reading of it is not published (the TCM's "lamp off" used to
  alternate with the ECM's). A 0x7DF request through `isoExchange()` gives
  every computer's first frame its flow control and keeps the bus until the
  long answers have passed (`otherAnswer`, `othersFinish`). `ISO_BUSY` means
  never sent, and whoever gets it asks again; a request longer than a frame
  whose first one got no go-ahead is `ISO_NO_REPLY` - as "busy" the portal's
  console repeated it for ever to a computer that is not there, with four
  fifths of the channel (`long_request_nobody`, 2026-12-24). The code reader
  waits 150 ms a request, and a transmission computer silent for three reads
  is asked at every tenth (at once on "Read now" and when the car comes on).
  Several PIDs a request (`obd_multi`): given up on only after three tries,
  2 s apart, that nobody answered - one answer lost at the start used to cost
  the whole drive (`obd_multi_first_lost`); "busy" (0x21, 0x22) is no refusal,
  and an ECU that answers only the first few is asked for so many
  (`s_multiPidMax`, `obd_multi_few`); the Signals tab's OBD-II line and
  `/api/live` `obd.multi` say how many (0: not known yet).
  The Signals tab shows how long the ECU takes ("answers in", `/api/live`
  `obd.lat`, `lat_max`) and answers that came after their wait (`late`): if
  that is not 0 on the car, raise `obd_p2can`.
- **An SSM2 answer that never comes** (`ssm_lost_answers`, `ssm_slow_answer*`,
  2026-12-23): held the bus for `ssm_to`, a second, OBD-II's questions with it -
  257 of the 892 s of the car's drive of Dec 4, though of 14,000 answers
  recorded there none took more than 55 ms. Once twenty answers have shown the
  ECU's pace a read waits eight times their average, 150 ms at the least and
  `ssm_to` at the most (`readWaitMs()` in Ssm2.cpp). "E8 xx" does not say which
  address it answers, so an answer that is merely late must not meet the next
  read: that one waits until the engine computer has answered an OBD-II request
  put to it since (`masterEngineAnswers()` - it answers one question at a time,
  so nothing is still to come), or for the rest of `ssm_to`. Never shorten that
  wait without the proof: two-byte values are the ones that got mixed up. And
  with nothing else heard on the bus either (100 ms) the car is going off: the
  channel is kept for the whole of `ssm_to`, as ever, so that no last question
  goes into a bus falling silent.
- **OBD-II poll order** (`obd_order`, `obd_poll_order`, `obd_poll_all`): the
  table wants about 200 requests a second and the bus carries about 40, so
  which PID goes first matters. The one most overdue for its own period does
  (`obdPickNext`); one a second past its time (`OBD_LATE_MAX_MS`), or about to
  age out of the broadcast (`metric_ttl_ms`), goes ahead of those. The same
  requests at the same pace in another order: with the simulated ECU's 32
  PIDs, engine speed went from every 504 ms to every 165, road speed to 315,
  a 1 s value to every 2 s. `obd_order` 1 is each in turn, as before. Poll
  times are kept as "scheduled at" and "wait" and compared as time elapsed -
  never zero a timestamp or compare a signed distance to a deadline: powered
  for 24.8 days, the old poller's zeroed deadlines read as in the future and
  not one PID was asked after the next key-on (`obd_resume_old_clock`).
- **SSM2 one address at a time, and what a display makes of it**
  (`ssm_alert_pace`, `ssm_alert_upload`, 2026-12-23): the owner's ECU refuses a read of more than
  one address (7F A8 12), so each of his 21 SSM2 values and the switch bytes is
  a request of its own (19 ms to answer, then `ssm_gap`), most overdue first.
  With one period for all they came round every 5.2 to 6.3 s (5.7 s in his
  drives of December): of 3 s bursts of misfires, as cylinder 4 had on Dec 2,
  five in nine were seen (in the simulator; now all nine). So a row's `period` is what the value is worth: fine
  knock, the four roughness counters and the A/F correction 1000 ms, lambda,
  timing, VVT and MAP 2000, load and battery 3000, the rest 5000, with
  `ssm_gap` 60 - the alerts' values every 1.15 s, none of the others later than
  before, OBD-II as before; settings only (`car_config_2026-12-23.json`). A new
  SSM2 value takes its share of those 12 requests a second: give it a period.
  The switch bytes nothing else delivers (fans, fuel pump, starter: on none of
  his displays) give way to engine values that are waiting, by a second at most
  (`SW_YIELD_MS`): every second where there is room (`ssm_switch_room`), every
  2 s on this car, where they had taken a quarter of the requests.
  **Six addresses at a time all the same** (`ssm_block_*`, 2026-12-23): SSM2 has
  a block read too, `A0 00 <address> <n - 1>`, and the master finds out by
  itself whether an ECU that refuses more than one address an `A8` takes it
  (`blockTrial()`: once a boot, standing, after twenty answers - two blocks of
  values it has just read singly, which must come out the same; three tries).
  Then values within six bytes of each other are read together (`BLK_SPAN`: one
  frame each way; this ECU sends a long answer's frames 10 ms apart, 10 to 20
  after our flow control, so a longer block costs what it saves). In the
  simulator with his settings: the alerts' values every 0.67 s, none of the 21
  later than 1.7 s (5.2), OBD-II as before. A range it refuses (`s_blkNo`) or
  leaves unanswered is read singly, one that answers wrongly ends blocks for
  the drive. The Signals tab's SSM2 line says "blocks of 6 addresses" or "one
  address each" (`/api/live` `ssm.block`); not known yet for his ECU.
  An address left unanswered three times lets the others go first, and is
  dropped for the drive if they are answered and it never was, or at the third
  such time (`quietNote()`, `ssm_silent_*`): each cost its whole wait every
  round. An init answer with less in it than the list kept for the same ROM ID
  takes nothing from it (`ssm_short_init`): at its word, values were switched
  off for good.
  The master repeats a reading to the displays until the next one (for
  `metric_ttl_ms`), so a rule's `hold_ms` and a lamp's `debounce_ms` count
  repeats, not readings: 500 ms was one reading, not three.
- **Learned signals: proposing and confirming** (`verify_slow_value`,
  `candidate_judged`, `candidate_second_look`, `learn_not_coarse`,
  `learn_needs_steps`). The learner (Learner.cpp) proposes a field as
  `SIG_AUTO`; the verifier (`verifySample` in main.cpp) compares it with the
  ECU's figure - one comparison per reading, settled by the next - and
  promotes or rejects it. The car's settings of 2026-11-14 held an intake
  temperature read from the coolant byte, a MAP in 10 kPa steps, a timing
  advance from a gearbox byte in 1.66 degree steps and two candidates
  "confirming" for ever. What let them in, and the rules now: a reading stands
  for `REF_CHAIN_MS` (4 s, was 600 ms - nothing asked for once a second or
  slower was ever compared, so slow values could only be had with "Listen
  now", which takes the best match unchecked); the range that verifies is the
  range the candidate AGREED over (one disagreeing sample elsewhere used to
  supply it); a learned signal's own tolerance (`vtol`) is not widened to 3 %
  of the value's size (0.42 V for a battery); six times `verify_n` comparisons
  with more than one disagreement in eleven is a rejection; a field worth more
  a step than a quarter of the movement asked and three of the value's own
  steps is not proposed, nor taken by "Listen now" (`tooCoarse`); a value with
  no figure of its own in `NEEDS` must cover eight of its own steps; a field
  is proposed for a value only once it has shown twelve different raw values
  (`MIN_DISTINCT_RAW`; not for a gear, the lever, an SSM mode, a switch or a
  position), never on bits another value's signal holds (`fieldClaimedByOther`),
  and not for MAF, RPM, MAP or the battery where it read 0 above 1000 rpm (the
  QEMU test's car steps through sixteen levels for the first: with eight it
  learned nothing); readings of one quantity - the throttle and pedal
  channels (OBD-II's and SSM2's accelerator opening), MAP absolute and
  relative, the barometer both ways - are ranked (`ALIASES`: the throttle,
  then the pedal, first): one waits, at most 60 s, while a higher one is still
  being looked for and has no good field of its own elsewhere
  (`aliasDefers`; with every value looked for at once SSM2's accelerator
  opening took 0x232 from the throttle, which went on being requested -
  `learn_alias_order`; on this car the throttle, 0x232 byte 5, and the pedal,
  bytes 0-1, have fields of their own); and a
  rejected field may be proposed once more with a different scale
  (`Excl::strikes`) - "Request instead" still excludes it for good, and so do
  two rejections and a learned row switched off by hand, for every field that
  shares a bit with it (`fieldMask`; the top byte of a 16-bit field turned down
  was learned in its place - `learn_off_respected`). Rejections are saved
  (`learn_excl`, at most 32, written by the learner only; "Restart learning"
  keeps them, "Forget learned values" clears them - `learn_excl_kept`). A
  learned signal in use is checked against the ECU every `learn_recheck_s`
  (30 s; 0 = off, at most 3600; portal Settings > Advanced > Learning, applied without a
  restart - `learn_recheck_setting`): the pollers ask its covered value once
  (`masterRecheckWanted`), the answer is kept beside the metric whatever the
  source priority (`MasterMetric::reqValue`, also what candidates are verified
  against), and it is compared with the frame only after the frame held still
  300 ms before the answer; four disagreements in a row reject it
  (`recheckSample`, `learn_recheck`: the car's intake temperature on the
  coolant byte). Hand-made signals are never re-checked. A reading is paired
  only with a frame that arrived after the value settled at its level - a
  once-a-second frame (the car's 0x705) was paired with readings up to a second
  newer and the MAF never fitted there (`learn_slow_frame`). The field table
  fills in the first seconds from the bytes that have changed by then, and a
  16-bit field needs both its bytes to have changed: on a real 2012 Impreza's
  drive (QEMU) speed's high byte moved at 14.4 km/h, 23.7 s in, the table was
  full at 10.2 s, and speed was never learned in 40 minutes (with the fix:
  learned and verified 195 s in, from a wheel's speed). Fields that find
  the table full now take turns (`swapIn`, `learn_late_field`) with
  candidates that have been in it 20 s, have 150 samples against every value
  that moved, match none and are no value's best field - swapped out, not
  marked dead, so they come back later; discovery starts a row further on
  each pass so no frame is always last in line. A candidate is verified only
  when its agreements span `VERIFY_SPAN_MS` (30 s, the re-check's interval),
  not just `verify_n` of them: a value asked fifteen times a second used to be
  verified in two seconds, and with PSRAM's 400 fields engine speed was
  verified on a look-alike (engine speed plus a 600 rpm wobble over 38 s, 43
  agreements in 3 s - on the car, turbine speed equals engine speed while the
  converter is locked; `psram_look_alikes`). `evict()` (a field that matches
  none of the values that have moved, after 150 samples: dead until learning
  starts over) runs only when the table is at least 90 % full - decided once a
  pass, so a full table still sheds every failed field: with room to spare it
  killed fields whose own value had not moved yet (after Forget, engine
  speed's 0x231 for not following the throttle; `portal_actions`,
  `clock_wrap`). The generic and the Subaru fork add three rules from the
  Forester's and the Imprezas' replays (`VehicleProfile::learnRefined`;
  `refineField`, `preferCarSpeed`; off for the owner's car, which learns as
  it always has): a match whose top cannot reach the value's ceiling (engine
  speed 10,000 rpm, speed 300 km/h) takes the more significant bits next to
  it that have never moved and read 0 - the Forester's 14-bit engine speed
  was learned as its 12 lowest bits below 4,096 rpm (`learn_full_width`); a
  speed found in a frame with two more fields that fit it at its scale (a
  wheel-speed frame) goes to a field that fits about as well alone in its
  frame, the car's own figure (`learn_car_speed`); and speed and engine
  speed read 0 when their field does, an offset within 5 % of their movement
  being the ECU's whole km/h (-0.5 km/h fitted against a cut-down figure).
  The simulator's other car (`sim::otherCar`: 0x140, 0x0D1, 0x0D4) shows all
  three; with the flag off it learns the 12 bits and a wheel.
- **A signal's "not known" values, a value the learner leaves alone**
  (`signal_na`, `learn_flag_off`, `ssm_switch_removed`): a signal's `"na"` (a
  raw value, or a list of two) is what its sender sends for "not known" - the
  outside temperature's 254, the reverse clutch's 0 and 255 at key-off - and
  publishes nothing (it read as -40 °C). A PID or SSM2 value with
  `"learn": false` is still asked for and published, but the learner neither
  looks for it on the bus nor checks a learned signal against it
  (`Cfg.noLearnHas()`; written only when false, so older files load as
  before): the car's MAF (PID 0x10), which no frame carries - the learner only
  ever found look-alikes. `ssm_removed` also takes a switch byte (by its
  address) off the SSM2 switch poll (`s_swRemoved`) as it did a value: the
  car's 0x121 (brake and stop lamp, both broadcast; no clutch on a CVT).
- **Listen-only is NOT silent on this chip by itself.** Espressif erratum
  (ESP32/S2/S3/C3): a listen-only TWAI controller still sends ACTIVE error
  flags, and listen-only freezes its error counters, so one started with REC 0
  never goes error-passive and drives the sender bus-off instead (it made the
  car's MIL worse on 2026-09-26). ESP-IDF's fix
  (`CONFIG_TWAI_ERRATA_FIX_LISTEN_ONLY_DOM`) is off in the Arduino core, so
  `listenOnlyErratumFix()` in main.cpp sets TEC to `TEC_LISTEN` (200) and REC
  to 128 after `twai_start()`, and `setupTwai()` takes the TX pad from the
  controller while it listens. Every listen-only install must keep both. REC
  alone drifted back to 0 on the car, and the S3 read a TEC of 128 back as
  127 (2026-09-27) - error-active again, and then every misread became rounds
  of its own unheard error flags, each counted (7.8 errors per misread in
  `lom_tec_hold` without the fix). So TEC is written well clear of 128 and
  `busGuardTask` pins it again below `TEC_LISTEN_LOW`; the sim models the
  drop (`faults.tecExitDrop`, on by default). The 2026-09-30 bench boot
  (TEC 200 read back as 200, then TEC and REC "0 within milliseconds", the
  pin applied 75 times in 4 s) was NOT the chip: ESP-IDF v4.4.7's
  `twai_get_status_info()` reports TEC = REC = 0 for any driver installed
  listen-only, whatever the controller holds ("frozen ... meaningless",
  twai.c), and the guard, the portal and the serial log all read them through
  it - so the guard re-pinned every 50 ms, each time a moment in reset mode,
  deaf to the bus. The counters are read from the registers now
  (`twaiCounters()`; `lom_counters_real`), and the sim's driver mock reports
  0 in listen-only as the real one does (that is why the harness never showed
  it). Espressif documents the counters as frozen in listen-only. On the car,
  `[ctrl ]`'s "pinned again" should now stay 0 - if it does not, that is real
  evidence of a chip that loses its counters; the proposal of silent periods
  in normal mode rested on the old reading and waits on that evidence. Never
  read TEC/REC through `twai_get_status_info()` for a decision.
- **TX pad through restarts and installs** (TX/RX sweep, 2026-11-07, against
  the v4.4.7 driver source and Espressif's errata - the S3 has no TWAI
  errata of its own beyond the listen-only one). `esp_restart_noos()`
  resets only the CPUs and start-up keeps peripheral clocks after a CPU
  reset, so the CAN controller runs on through a restart, attached to the
  pad, until `setup()`. Every software restart - a panic, abort, stack
  overflow, interrupt watchdog, and `esp_restart()` - goes through
  `__wrap_esp_restart_noos` (`-Wl,--wrap=esp_restart_noos`, verified in the
  ELF: `esp_restart` and `panic_restart` call it, IRAM, register writes and
  ROM `gpio_matrix_out` only): pad to the GPIO latch, high, RTC-held with
  `tx_hold`. A brownout is a hardware reset on the S3 and cannot be hooked:
  only a pull-up on the transceiver's TXD covers it. `setupTwai()` holds the
  pad through `twai_driver_install()` (which routes it to the controller
  before resetting the peripheral); `twaiGoLive()` releases it
  (`install_pad_latched`). `tecWrite()` reads TEC back and retries before the
  pad is given to a passive controller (`passive_tec_verified`). No mode
  switch while bus-off/recovering (the driver refuses the uninstall), and a
  recovered controller that should listen is replaced, not restarted in
  normal mode (`busoff_latch_after_settle`). Received DLC is clamped to 8 and
  remote frames are activity only (`rx_odd_frames`). Stack headroom of the
  CAN tasks: `[ctrl ]` and `/api/live` (`stack`, `stack_task`); busguard has
  4 KB.
- **Heap** (a save failed and the master restarted, 2026-11-08): the learner
  sizes its tables at the END of `setup()` to the free heap minus 95 KB kept
  for Wi-Fi, the portal and its saves. Anything started after it eats that
  reserve - the trouble-code and drive-log tasks did (13 KB) - so start new
  tasks before `learnerBegin()` (`learner_sizes_last`). A save builds the whole
  car config (~20 KB of JSON, ~30 KB in ArduinoJson; 35 KB for the car's
  45 signals); out of memory it used to write the truncated document as a
  valid file (learned signals gone), now it writes nothing
  (`config_save_out_of_memory`). The raw recorder takes 16 KB while it
  records: carried on at boot, before the learner sizes its tables; armed
  from the portal, out of that reserve. A settings upload (the page's Save and
  Upload, POST `/api/config`, sent as a form's file) goes to the flash as it
  arrives (`/cfg_upload.json`) and is parsed from there, its document freed
  before the save's (`MasterConfig::applyFile`, `config_upload_file`): held
  in memory the body was there three times, and the owner's 36 KB file could
  not be saved at any heap the master has (QEMU `--upload`, 2026-11-18; now
  from 48 KB free). The page shows the master's reason when a save fails. The loop task (portal and
  saves) has 12 KB (`SET_LOOP_TASK_STACK_SIZE`). Heap now, lowest and largest
  block: serial `[stats]` and `/api/live` (`heap`, `heap_min`, `heap_block`);
  the loop task's stack is in the `[ctrl ]` headroom figure. The sim's heap is
  a constant 180 KB, so it cannot show exhaustion itself. Its LittleFS refuses
  a write that does not fit the partition (`simfs::noSpace`, LFS_ERR_NOSPC)
  and, as esp_littlefs does, a rename onto or from a file held open
  (`simfs::held`) - the real file system's two ways of refusing a save.
- **PSRAM** (`master/src/Mem.*`, 2026-11-29): the master builds with
  `board_build.arduino.memory_type = qio_opi` (quad flash, octal PSRAM - the
  N16R8 module, the cluster's setting). ESP-IDF sets the PSRAM up at boot and,
  on a module without it, carries on (CONFIG_SPIRAM_IGNORE_NOTFOUND: the QEMU
  run without PSRAM logs "PSRAM ID read error ... Bailing out" and runs on); a
  module with QUAD PSRAM (N8R2, N16R2) runs without it here and wants
  qio_qspi. The bootloader is byte-identical either way. Arduino's
  `psramFound()` says true in this mode whether or not PSRAM was found: use
  `memPsram()` (the heap holds some). With PSRAM, ESP-IDF puts every
  allocation above 4 KB and Wi-Fi's buffers there by itself; on top of that
  the learner's tables go there at their maximum (400 fields, 400 bits, each
  with a slot for every value the pollers offer - 128 values, 48 switches -
  1.9 MB, `learnerInPsram()`, `learnerPsramNeed()`; without, 20 values and 12
  switches as before, sized to the internal heap less HEAP_RESERVE), the
  black box takes the rest but 1 MB and `MEM_PS_SMALL` (about 5.1 MB on an
  N16R8 - see Codes, ... below; what is taken after it - the drive log's rows,
  the bridge's tables - goes into `MEM_PS_SMALL`, or the learner is a few KB
  short of its maximum: it was, and had 354 fields for 400 until 2026-12-23),
  and the big JSON documents - settings save, load
  and upload (`Cfg.jsonAlloc` still overrides, for tests), the evidence log,
  every portal page but the one-line errors - use `memJson()`, PSRAM first and
  the internal heap when it is full or absent (`psram_json`,
  `psram_too_small`). Nothing an interrupt, the TWAI driver or a stack uses
  is there, nor the raw recorder's first ring (`memIntMalloc()`: a plain
  malloc above 4 KB would go to PSRAM). The boot log says which ("boot: PSRAM 8191 KB" / "boot: no PSRAM
  on this module"), serial `[stats]` adds "PSRAM: ... KB free of ...",
  `/api/live` `psram` {size, free, min, block, learner}, the portal's Device
  card shows both. QEMU `--psram` (2026-11-30, 300 s): PSRAM found, the
  learner's 1830 KB and the 5328 KB black box in it, internal heap at the end
  210 KB (lowest 202) against 77 (lowest 41) without; no panic, stacks as
  before; the five values the test's car offers learned and verified with
  PSRAM and without (`test_qemu/README.md`). The sim models
  it (`sim::psramBytes`, SIM_PSRAM_KB, `run.py --psram`); every scenario
  passes both ways - run both after touching the learner (`psram_*`). Not
  tried on the board: which module it has (the boot line), the learner's CPU
  with 400 fields.
- **The learner must give core 0 back** (`learner_rests`, 2026-12-02): the
  car's master restarted with a task watchdog (reset reason 6, about 08:47,
  the engine running) on its first drives with PSRAM. Core 0's idle task must
  run at least every 5 s (CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0, panic on);
  the learner (prio 2, core 0) waited only when no reading was queued, so one
  that cannot keep up - every value against up to 400 fields through PSRAM -
  never waited. Now a pass that leaves readings waiting is followed by a
  tick's rest; what the queue (96) cannot hold is dropped and counted. A
  learner that keeps up never rests. Its cost: `/api/live` `learn_load`
  {busy: % of the last 10 s spent in a pass - preemption included, an upper bound; dropped; rests}, serial `[stats]`, the
  Signals tab's learning line. The simulator has no CPU time: "behind" there
  is a task above the learner handing over more than a pass takes, as the
  pollers do from the other core. On the car: `busy` and `dropped` say
  whether 400 fields are too many - not measured yet. Nothing else on core 0
  may run for seconds without blocking either.
- **A write past a buffer shows nowhere by itself**: the raw recorder's header
  was a byte longer than its buffer on the stack for a month, in every test and
  on the car (2026-12-23). `run.py --asan` runs every scenario with the
  detector (the suite's `master-asan`); the `fuzz_*` scenarios feed it what
  nobody would send - garbled answers, damaged settings and files, an app's and
  a phone's nonsense, a day of key-offs, dropouts and bus errors after each of
  which all must be as on the first drive. After touching a parser or a state
  machine, run them with a few other `FUZZ_SEED`s.
- **Static RAM is the learner's heap too** (2026-11-16: data + bss 84 KB, was
  123 KB; 105 KB with the BLE library linked, 2026-12-04, of which Bluetooth's
  ~9 KB go back to the heap at boot with the bridge off; 119,124 bytes on
  2026-12-23; `pio run` prints it - check it after adding a table). Never keep a
  `static` copy of a table for a portal page or a task: read it a row at a
  time (`masterCensusRow` / `masterCensusOrder`, `masterMetricAt`,
  `learnerStatusRow`; the learner's `Census` holds one row), or take it from
  the heap for the length of the request (`/api/logs`). The census is 48 rows
  that are always there and blocks of 16 the receive task takes when a bus
  has more identifiers (128 at most, as before; 2 KB a block out of the
  reserve, never given back - none on this car, `census_rows`). The verifier's
  counters follow their signals in place when the table changes
  (`verifyCarry`, `verify_carry`: no second copy of the table). Stacks are
  61 KB of the heap and nothing here can measure them: each task's least
  headroom is in the serial log (`[stack]`, once a minute) and `/api/live`
  (`stacks`: [least left, size]) - a task started outside main.cpp reports in
  with `masterWatchStack()` and needs its row in main.cpp's `s_tasks` (the
  raw recorder had none until 2026-11-30; `stack_watch`). Cut a stack only
  from the car's figures.
- **The hot paths** (2026-12-04 by callgrind; 2026-12-24 by `test_qemu/trace.py`,
  which counts what the chip itself executes, over four moments of the car's drive:
  5,080 instructions a CAN frame then, 3,180 now; 55,000 a broadcast, 16,000 now; all
  tasks 10.9 % of a core, 7.2 now; what is sent the same). What costs on this chip is not what costs on a PC: a lock is 100
  instructions, a clock reading as long again, a double or a 64-bit division a
  call into the ROM (50 to 600), a line of code not in the 16 KB cache a
  microsecond. So:
  - *A frame*: one reading of the clock (`twaiRxTask()`; `MsClock` for its
    `millis()`) goes to the recorder, the census and the values; its payload is
    loaded once, as two words (`Payload`, FrameBits.h: `fieldOf()`, the
    learner's too); its values go into the store under one lock
    (`storeDecoded()`), each slot remembered (`s_sigSlots`, `slotLocked()`), the
    re-check's reference fetched in the same one. Frames no signal reads are
    left at once (`s_sigIds`); the computers' queue is looked at, not asked.
  - *A broadcast*: the store is gone through once, claimed slots only
    (`s_metricsUsed`); what a value is (an on/off one, its limits) was worked
    out when its slot was claimed (`MasterMetric::meta`). The derived values are
    worked out there alone (`deriveValues()`; the pollers' `masterUpdateDerived()`
    only counts with packets more than 200 ms apart) and stored together
    (`DerivedBatch`). The slope of the speed and the G sensors' means are sums
    kept as samples come and go, in integers (`LastSecond.h`): no doubles, and a
    steady speed's G is 0 and not 1e-16, sent anew each time.
  - *The learner* looks up a frame once for all its fields (`RowRun`), skips the
    claims scan for identifiers no signal holds (`s_claimIds`), and tests its
    cheap filters before the exclusion and claim scans; what is in PSRAM is
    written only when it changes.
  - *Nothing that waits looks*: the HC-05's task sleeps in the UART's driver
    until a byte comes (it looked every 5 ms).
  - JSON goes to and from LittleFS 128 bytes at a time (`JsonFile.h`: the
    settings save was 18,000 one-byte writes through the VFS).
  A per-reading census cache was tried and dropped: copying rows cost more than
  it saved. After a change to one of these: `trace.py` before and after (compare
  a frame's or a pass's cost, not the totals), and `owner_car_unchanged.py --ref
  <before>`: the traffic must not change.
- **Let errors pass** (`tx_passive`, default on; "passive transmit mode" in
  the code): the master never sends an error frame. A controller cannot stop
  signalling errors, or acknowledging, while it transmits (only listen-only
  does that), but kept error-passive (TEC >= 128) its error flags are recessive
  and cannot destroy another module's frame. `twai_start()` clears the
  counters, so `twaiGoLive()` starts the controller with the TX pad off it and
  gives the pad back only once TEC is 184 (`TEC_PASSIVE`; 220 before
  2026-11-28: nine transmit errors to bus-off, not four) - every start goes through it: boot,
  a mode switch, the bus-off restart (`error_frames_never` proves no start
  leaves a window). `diagBusLock()` tops TEC up (under `s_twaiReg`, never
  `s_twaiCtl`, which the guard task holds while it waits) before a request
  whenever our own frames have wound it below 152. The receive-error guard
  stands down while TEC >= 128. Bus-off storm breaker (`busoff_storm`): three
  bus-offs in 30 s latch listen-only until Resume, and every bus-off pauses
  requests 0.5, 2, then 5 s - but only while `guard` or `rx_guard` is on. With
  both off (the car's settings) the master never stops or slows its requests
  by itself, and switching both off ends a latch at once (`busoff_guards_off`;
  the owner's rule above). The car's bus-offs of 2026-11-28 (245 in the two
  recordings, nearly all with the engine running, none with it off; the
  captured kinds a dominant start-of-frame read back recessive and form errors
  in our own frames) are the transmit path's, not the firmware's - see the
  open item on it.
- **Reset mode is closed to the interrupt** (`reset_window_no_junk`,
  2026-12-03): `tecWrite()` enters reset mode for its register writes (every
  top-up, the listen-only pin, `twaiGoLive()`), and in reset mode the receive
  window's addresses are the acceptance filter. The driver's interrupt,
  running in between, read it as a frame - all zero for accept-all: ID 0x000,
  no data - and handed it over as received: five on the car once a 26-address
  SSM2 read made top-ups several a second. The window is inside a critical
  section (`s_resetMux`) on core 1, where the driver's interrupt and every
  caller of `tecWrite()` run. The simulator's register model hands such a
  frame over, and logs a SIM-BUG, whenever reset mode is entered with
  interrupts on - so every scenario that tops TEC up checks it.
- **The receive task waits on nothing** (`rx_never_waits_on_settings`,
  2026-12-03: 27,740 frames, 3 %, dropped at a full driver queue on the
  car): `refreshSignals()` takes the settings with `Cfg.tryLock()` and keeps
  the old table until they are free - a save holds them while it builds its
  document, and the learner and the verifier change the table, and save, far
  more often with many SSM2 values a second. The driver's queue holds 256
  frames (`rx_queue_len`; 64 was 54 ms of this car's bus, 256 is about
  215 ms, under 4 KB so internal RAM). Anything new in the receive task must
  not wait on a lock another task can hold for long (the verifier's rare
  `setSignalMode()` still does, within the queue's room).
- **The CAN transceiver board** (`can_xcvr`, `can_slnt`; portal Settings >
  CAN connection, both reboot settings; `/api/live` `bus.xcvr`, `bus.slnt`;
  BRINGUP.md): 0, the default, the SN65HVD230 - no pin of its own, nothing
  changes. 1, the Adafruit CAN Pal (TJA1051T/3): its SLNT (high: the
  transmitter off, the bus recessive, still receiving) on a free GPIO 1, 2,
  7-18 or 21 (`MasterConfig::slntPinFree`: the RTC pad hold covers 0-21; never
  an HC-05 pin, and the HC-05 never takes it). SLNT follows the TX pad:
  `txPadRecessive()` drives it high, `txPadAttach()` low - so high from
  `slntBoot()` (right after the settings load) through the settle wait,
  listen-only, every TEC write, and latched with the pad before a restart
  (`masterBeforeRestart()`, the `__wrap_esp_restart_noos` hook) and a sleep
  (with `tx_hold`). Safe bus settings keep it (it is wiring, not behaviour);
  a factory reset does not. The simulator models the transceiver
  (`sim::xcvrSlntPin`: a frame handed over while SLNT is high is a SIM-BUG
  and a bit error; `slntLowOffBus` counts SLNT low with the pad off the
  controller) - `xcvr_can_pal`, `xcvr_can_pal_sleep`, `xcvr_default_and_pins`.
  The board's Termination switch must be OFF on the car (a third 120 ohm
  load, as the old board's fitted one was). Not tried on the board.
- **The CAN pins** (`can_tx`, `can_rx`; portal Settings > CAN connection,
  reboot settings; `/api/live` `bus.tx_pin`, `bus.rx_pin`): GPIO 5 and 4
  (`CAN_TX_GPIO`/`CAN_RX_GPIO`) unless moved, to two different GPIOs of 1,
  2, 4, 5, 7-18 or 21 (`MasterConfig::canPinOk`: RTC pins for the TX latch
  and the ext0 wake-up on RX; not the HC-05's or SLNT's, and those cannot
  take them). TX is driven before the settings load, so its pin is also in
  NVS ("can"/"tx", `canTxPinAtBoot()`): written by `canPinsFromConfig()` only
  when it differs, an absent entry meaning GPIO 5 - a master that never moved
  it boots as before and never writes NVS. A boot whose settings moved TX
  drives the new pin recessive, then lets the old one go (`gpio_reset_pin`).
  Everything that held GPIO 5 holds `s_txPin` (the restart hook, sleep,
  installs). The simulator wires its transceiver to `sim::canTxPin`/`canRxPin`
  (installing TWAI on other pins is a SIM-BUG) - `can_pins_moved`,
  `can_pins_next_boot`, `can_pins_rules`. Not tried on the board.
- **Safe bus settings** (portal Settings > Device, `/api/bus_defaults`,
  `MasterConfig::loadBusDefaults()`, which `loadDefaults()` starts from): the
  bus behaviour alone back to the defaults that transmit, receive and cannot
  break the bus. Keeps the bitrate, pacing, displays, Wi-Fi and everything
  learned - Factory reset does not (`bus_defaults`).
- **Car-type forks** (`vehicles/README.md`, `master/src/Vehicle.*`;
  `fork_owner_defaults`, `fork_subaru`, `fork_generic_on_subaru`): one fork is
  compiled into each master firmware (`-D VEHICLE_PROFILE`, one
  platformio.ini environment each - `master-bridge` the owner's and the
  default, `subaru`, `generic`; a build that names none is the owner's). A
  fork is a row of `PROFILES` in Vehicle.cpp - its parent, a new master's
  `bitrate_kbps` and `obd_id_bits`, whether it is a Subaru (SSM2 in Auto
  without a VIN, never given up on), whether it knows the BM Legacy's body
  computers (DiagCodes' `BASE_ECUS`) and whether its learner uses the rules
  from other cars' traffic (`learnRefined`) - and a directory under `vehicles/`
  with what its car needs besides the firmware (layouts, presets, notes).
  `check_sync.py` holds the three together, and that `pio run` builds the
  owner's car only (`default_envs`: with several environments and none,
  `-t upload` would flash every one in turn). The simulator runs as the
  owner's fork unless a scenario calls `vehicleSelect()` before `boot()`.
  `/api/live` `vehicle` {key, name, chain}, boot log "boot: firmware for".
  The generic fork's screens are `vehicles/generic/layouts/{round,cluster}.json`
  (the end of `scripts/make_layouts.py`: standard OBD-II values only, its own
  globals - nothing read from the owner's layouts, which it leaves
  byte-identical; `layout_generic`, `layout_tour_generic` in the shared
  ui_tests.cpp).
- **Other cars** (2026-12-19; `obd_29bit_*`, `obd_11bit_no_29`,
  `other_make_ssm_refused`, `no_vin_ssm_silent`, `subaru_ssm_keeps_trying`,
  `bitrate_*`): nothing in the generic core may assume the car is a Subaru,
  or that the bus is 500 kbit/s with 11-bit identifiers - and nothing may
  change for the owner's car (his fork pins 500, 11-bit and SSM2). Three
  things find the car:
  - *Identifiers* (`obd_id_bits`: 0 Auto, 11, 29; Settings > Advanced >
    Requests; `/api/live` `obd.ids29`): ISO 15765-4's 29-bit form - 0x18DB33F1
    to all, 0x18DAxxF1 to one computer, answers on 0x18DAF1xx (the engine
    0x10, the gearbox 0x18 by convention) - is asked once the 11-bit form
    went unanswered both ways (four physical probes, then 0x7DF; `obdTry29()`,
    with its own flag `s_obd29Probe` - everything else sees the car as 11-bit
    until it answers), never once 11-bit physical answered, and never in a
    Subaru fork (`obd_id_bits` 11 there). Everything that asks the car goes
    through main.cpp's addressing layer - `obdFunctionalId()`,
    `obdRequestId(n)`, `obdResponseId(n)`, `obdEcuOf()` (an answer's computer;
    a 29-bit car's other computers take free slots as they answer),
    `obdIsDiagId()` - never a literal 0x7DF/0x7E0/0x7E8: the poller, the
    code reader (DiagCodes), the ELM327 bridge (an app's 11-bit IDs mapped
    with `obdCarId()`). `isoExchange()` takes IDs above 0x7FF as 29-bit.
  - *The make* (`vehicleMake()`, `vehicleIsSubaru()`; the portal's header):
    from the VIN's manufacturer code (`WMI_MAKES` in Vehicle.cpp: "JF", "4S3",
    "4S4", "4S6" Subaru, about 90 others). SSM2 is Subaru's: in Auto it is
    not asked of a car whose VIN names another make, and on one not known
    to be a Subaru (no VIN, no SSM2 ROM ID ever read) it stops for the drive
    after a refusal (7F AA) or three unanswered inits (`diagSsmInitFailed()`).
    A Subaru fork - the owner's - is a Subaru whatever the VIN says and
    keeps trying as before. DiagCodes' built-in body computers are the BM
    Legacy's and are asked only by its fork; the ones a scan finds are asked
    on any car (and the engine/gearbox slots take the 29-bit addresses only
    once the car is found to answer so).
  - *The bitrate* (`bitrate_kbps` 0 = Auto, a new generic master's default; Settings >
    CAN connection; `/api/live` `bus.bitrate`, `bus.rate_found`): listen-only
    with the TX pad off (and the CAN Pal's SLNT high) until three frames have
    come in clean, more than the errors at that rate; errors more than four
    to a clean frame, after 400 ms, try the next of 500, 250, 125, 1000
    (`RATE_TRY`). The rate found goes to NVS ("can"/"rate", its place in
    RATE_TRY) and is tried first next boot; a silent bus proves nothing and
    changes nothing. A settings file without `bitrate_kbps` - every older
    master's - loads as 500, set, so the owner's master never searches. Only
    the RX task reinstalls (`s_twaiReinstall`), and the guard keeps the
    controller listen-only while `!s_rateProven`. The simulator's bus has a
    rate (`sim::busKbps`): a controller at another one hears only errors and
    is acknowledged by nobody, and `wrongRateFlags`/`wrongRateTx` count what
    it would have done to the car's frames (0, or the test fails).
  OBD-II that is not CAN (ISO 9141 / KWP2000 on the K-line, pin 7; SAE
  J1850, pins 2 and 10 - most cars before 2008) goes through a chip (below).
  The learner, the teach, the computers' scan, the codes and the odometer
  (SSM2's, else PID A6) need nothing car-specific.
  - *A car's DBC* (`master/tools/dbc_to_config.py`; `dbc_tool`,
    `dbc_preset`): opendbc and others publish CAN maps of hundreds of cars.
    The tool maps a DBC's signals to the master's values by name (and by
    message, "Wheel_Speeds.FL"), converts units (mph, m/s, Fahrenheit, m/s2,
    radians, miles), turns a "latched" belt round, gives a lever with P R N D
    texts its table of letters, leaves out multiplexed and wider than 32 bits,
    and writes `{"signals": [...]}` - or, with `--base`, the owner's own
    settings file with them merged in, his learned signals kept (a file of
    signals alone replaces the whole list through the portal's Upload). Engine
    speed, speed and coolant go in as candidates (mode 2) the verifier checks
    against the ECU; `--trust` publishes them at once. Bit numbering is the
    master's and DBC's alike; `dbc_preset` loads the tool's output for the
    simulator's own frames (`test_host/dbc/sim_car.dbc`) and reads them off
    the bus.
- **A car without CAN: an ELM327-type chip** (`master/src/ObdChip.*`;
  `chip_on`, `chip_kind` 0, `chip_rx` 16, `chip_tx` 15, `chip_baud` 38400, `chip_proto` 0;
  Settings > Advanced > Requests; `/api/live` `chip`; `chip_*` scenarios):
  an ELM327 or STN chip wired to the OBD port speaks the K-line or J1850, the
  master asks it over UART2 in its AT language - ATZ, ATE0 ATL0 ATS0 ATH0
  ATAT1, a protocol (`chip_proto`, or the search 3, 4, 5, 1, 2: the K-line
  first, then J1850 - never a CAN protocol 6-9, which the master reads itself
  and which a wrong bitrate would disturb), the PID bitmaps, then `Cfg.pids`'
  rows the car has (not faster than 250 ms), each answer decoded by the CAN
  poller's own `decodeObdPidData()` (`masterObdDecode()`), the VIN (09 02)
  into the settings, the stored codes (03) every minute
  (`codesFromChip()` in DiagCodes.cpp, the one file with DtcText.h). Its task
  (5 KB, its answer buffer and rows from the heap) starts only with `chip_on`,
  before `learnerBegin()`, and reads a car only while `obd_wake` says it is
  on and the master's CAN controller has heard nothing for 15 s
  (`chip_can_car`: on a CAN car the chip is never even reset); while it reads,
  `diagObdWanted()` is false - the CAN poller stands down (`chip_kline_car`:
  not one CAN frame). Its pins count as taken only with `chip_on`, so the
  owner's pin choices are as before. The simulator's chip (sim_chip.cpp) is an
  ELM327 v1.5 with a car on `sim::chip.carProto` behind it, answering with the
  CAN car's own PIDs (`sim::ecmPidAnswer`). Not tried on a car or a chip:
  clones' AT dialects, the K-line's real pace. An ELM327 board's UART is
  usually 5 V: a level shifter to the ESP32 (3.3 V only).
  **Or no chip** (`chip_kind` 1, a reboot setting; `kline_*` scenarios): a
  K-line transceiver (L9637D, MC33660) on the same pins and OBD pin 7, the
  master speaking ISO 9141-2 and ISO 14230-4 KWP2000 at 10400 baud itself -
  fast init (25 ms low after 300 ms idle, StartCommunication C1 33 F1 81 66),
  else the address 0x33 at 5 baud from the TX pin as a GPIO (`chipTxDrive`:
  the UART let go of it; the keywords 08 08 / 94 94 say ISO, xx 8F KWP; the
  tester's inverted second keyword, the computer's inverted address); every
  byte's echo checked (none: no transceiver, said); requests 5 ms a byte
  (P4), 55 ms after the line went quiet (P3), a keep-alive within 4 s; each
  computer's answer (48 6B / 80+n F1, checksummed) written as the ELM chip
  writes it, so the readers above take both alike. J1850 needs the chip.
  The sim's computer (`sim::chip.kline`) reads the wake-ups off the TX pin's
  levels on the virtual clock and counts requests inside P3
  (`klBadTiming`, 0) and lapsed sessions. Both kinds now pick the row most
  overdue for its own period (as the CAN poller does) and keep each reading
  in the broadcast for 4 s (`HOLD_MS`, `masterObdHold`: not counted as an
  answer) - a slow line asks some 30 values at 5-10 a second, and
  metric_ttl_ms (1 s) dropped them between readings. Not tried on a car:
  real K-line timing, a transceiver's echo, SSM2 over the K-line (4800 baud,
  not implemented: it needs the SSM2 code split from its CAN transport).
- **A quiet OBD port** (`obd_wake`, `vbat_pin`, `vbat_div`, `vbat_run_v`;
  Settings > Advanced > Requests; `/api/live` `vbat` {v, running, quiet,
  wake}; `gateway_*`, `quiet_port_rules`): a car with a gateway (many newer
  VW group, BMW, Mercedes, Stellantis cars) carries nothing on its OBD port
  until a tester asks, so to the master it is always off and "Off means off"
  sends nothing (`gateway_off_means_off`). `obd_wake` 0 - the default, the
  owner's - is exactly that, and every check below is a no-op then
  (`s_quietUpMs` stays 0). 1: asked while the supply on `vbat_pin` (OBD pin
  16 through a divider, ratio `vbat_div`, to an ADC1 GPIO 1, 2, 7-10 -
  `MasterConfig::vbatPinFree`; ADC2 cannot be read with Wi-Fi on) has held
  `vbat_run_v` (13.2 V, the alternator charging) 2 s, until it has been
  0.4 V under it for 10 s (`quietPortTick()`, housekeeping task, every
  250 ms; flags, not zero stamps - a stamp of `now | 1` read back as 49 days
  in the first version). 2: whenever the master is on - only on a switched
  (ignition) supply. While it is on: `diagGuardOk()` and the OBD-II poller do
  not wait for traffic; the settle wait counts from when it came on
  (`txSettleLeft()`, which every transmit decision uses - counted from the
  first answer it would stop the asking that keeps the answers coming;
  `gateway_settle_wait`); the master does not sleep; busGuardTask still
  aborts a frame of ours nobody acknowledges; an Auto bitrate is the one
  found before, else 500 (nothing to listen to). With 1 the master also
  wakes from deep sleep every 30 s (`VBAT_WAKE_S`, timer wake beside ext0)
  and goes straight back from `setup()` - before the radio or the CAN
  controller start, the TX pad and SLNT latched - while the engine is off
  (`gateway_timer_wake_off`). The simulator's gateway (`ecu.gateway`) passes
  only answers (scheduled replies), its supply is `sim::supplyV` on
  `sim::vbatPin`, `sim::wakeCause` and `sleepTimerUs` the sleep. Not tried
  on a car: which gateways answer at 70 requests a second, the divider's
  reading against a meter (trim `vbat_div`), the current the 30 s wakes cost.
- **CAN bit timing** (`can_timing`, default 2): 87.5 % sample point, SJW 2 and
  triple sampling - the Arduino-CAN profile vehicle buses want; the ESP-IDF
  preset (80 %, single sample) is 0. The portal Bus tab's "What the errors
  are" (the controller's error-code-capture register, `masterErrorKinds`) says
  what a bus error was - check it before guessing. Change the TX pin only with
  `txPadRecessive()` (latch high first, then output - `pinMode` first glitches
  the bus dominant). The simulator models the erratum and CAN fault
  confinement (`lom_erratum_*`, `normal_confinement`).
- Where bus errors come from (Bus tab, "Where they come from"; serial
  `[link ]`): missed frames per periodic ID and mode (`missAccount`), and
  errors against the radio's air time (`radioNoteErrors`, ESP-NOW send
  callback). Anything that makes the master deaf for a moment must call
  `masterBusBlind()` - flash writes, reset-mode register writes, reinstalls -
  or those gaps count as misreads (`link_misses`, `link_radio`). The
  simulator's car sends on its own clock, 0.5 % off the master's; keep it, or
  the radio and learner statistics lock to one shared clock.
- ESP-NOW broadcasts are change-driven with a 300 ms keep-alive (screens drop
  a value after 1.5 s); frames/s is not a health metric, metrics/s is.
  Broadcasts are not acknowledged, so a change to an on/off value or a
  position (0x12xx, 0x21xx, the lever: `isStateMetric`) rides in the next two
  bursts too - one lost packet used to cost a whole indicator flash
  (`lamp_radio_loss`: a third of packets lost, 50 of 52 changes on time).
- The master's portal: Arduino's `WebServer` serves one connection at a time
  and waits up to 5 s on one that has sent nothing yet - which browsers open
  ahead of need. `PortalServer` (WebPortal.cpp.in) drops such a connection as
  soon as another is waiting. The page gives every request a deadline, polls
  one at a time, nothing else while a teach runs, and nothing at all while it is
  not on screen (`POLLS`). It is in the flash once, gzipped, and sent so to every
  browser (a plain copy beside it took 205 KB). Five tabs, each
  polling only what it shows: Home, Signals (learning, teach by doing, the
  sources), Bus (its health, the frames, the evidence log), Car (codes, oil
  change, drive logs, the car's computers) and Settings (the everyday ones, Device, then an
  Advanced section). Every setting is in exactly one row of the page's
  settings block (`SET_MAIN`, `SET_ADV`, `SET_CAR`): a new config key gets a
  row there and nowhere else - `portal_tests.js` checks the block against
  `MasterConfig::toJson`.
- **A phone that goes away** (`PortalServer`, `portal_phone_gone`, `fuzz_portal`,
  2026-12-23, from the core's source): the library waits for it in the loop
  task. Out of range it still looks connected until TCP's keep-alive asks, two
  hours by lwIP's default: an upload cut off there held the loop task that long
  (no portal, no saves, no sleep - the update's own stall limit runs in the same
  task), an answer cost 10 s for every 1.4 KB left of it, a drive log's download
  went on through the file. Keep-alive now asks after 5 s and gives up at 13;
  `ClientBuffer` and `sendDownload()` stop at the first piece not taken (never
  the library's `streamFile()`). A request of which only a part has come is read
  by `Stream::timedRead()`, which spins, up to 5 s a line: 5 s of that and core
  0's watchdog restarts the master. So the library is handed a request only once
  its head and the first 512 bytes of its body are there (`requestArrived()`,
  MSG_PEEK), and waits 0.8 s for a byte. An upload's handler takes its pieces
  from `PortalServer::piece()`, never `upload()` or `raw()`: the library keeps
  one or the other, and the one it has not is a null reference (a firmware sent
  as a bare body, curl's `--data-binary`, restarted the master). An answer that
  ran out of memory is a 503, never the half of it that fitted: the page's Save
  merges its changes into what it has just read, and would drop the signals
  missing. The simulator has the library, byte by byte, with its waits and the
  watchdog (`sim_http.cpp`); `portal_answers` asks every GET route (a new one
  goes on its list), `portal_restarts` presses the buttons that restart. On the
  page every action goes through `post()` (a deadline, the master's own reason
  when it refuses) and every file through `getBin()`.
- **The portals are the only way into the settings** (no serial console, and
  the settings survive a reflash), so nothing may keep an AP from starting.
  Master: a Wi-Fi name of 1-32 bytes and a password of at most 63 are enforced
  when saved (a longer password used to be cut to 31 - not the one typed), a
  softAP that still fails comes up as `Telemetry-Master-Config`, open, and with
  `portal_on` false the BOOT button held 3 s switches the portal back on and
  restarts (`portal_ap_safe`, `portal_rescue`). Every restart the page asks
  for (Reboot, Factory reset, Safe bus settings, a firmware update) goes
  through `masterPlannedRestart()`: the page answered first, then
  `masterBeforeRestart()` - a held black box saved, up to a minute - then the
  restart; answered after, the page's 8 s wait said "Failed" for a restart that
  still came (`restart_answers_first`; portal_tests.js checks no handler calls
  `masterBeforeRestart()` itself). The page's settings Upload and its JSON
  editor take only the master's own keys (`settingsFrom` in teach-core): a
  display's layout used to be "saved" as nothing. The master sends ESP-NOW from
  its AP MAC with the portal up and from its station MAC without - a display's
  `master_mac` filter must follow. Screens: a channel, name or password the AP
  cannot take falls back to the built-in one (`config_ap_always_starts`).

## The car

2010 Legacy B4 (fifth generation, BM5: EJ204 with the TR690 Lineartronic CVT, six
steps in the manual gate), 500 kbit/s CAN on OBD pins 6/14. The ECU answers SSM2 (SYS
A11009, ROM 5B443C4107) and OBD-II on 0x7E0/0x7E8. About 25 broadcast IDs.
The car's saved config (`master/test_host/fixtures/`, the VIN's serial masked:
read back 2026-09-25 with diag mode 2 = OBD-II only - the file the P1718
scenarios drive with - and 2026-09-26 with diag mode 0 = Auto; 2026-11-14, 32
signals; 2026-12-23, the newest, 83 signals, a CAN Pal on moved pins and the
SSM2 periods above) holds 18 signals in the first two: learned RPM 0x231,
pedal/throttle 0x232, coolant 0x451, MAF and fuel level 0x705, intake temp
0x706; mapped by hand handbrake 0x4B1, lights 0x351, seatbelt 0x432, steering 0x331, reverse 0x451, neutral
0x252. Not yet taught: door, high beam, cruise; oil pressure has no known
source. Turn signals: the indicator run of 2026-11-19 (`master/test_host/
traffic/legacy_2010_teach_turn.json`) found no frame on this bus that follows
the lamps - with the right indicator and the hazard lights the only thing that
moved was 0x432 byte 5, a value (61 or 64 at rest, 63 and 66 with each flash),
whose bit 41 the page then offered as the right lamp; it flashed with either
side. Extended identifiers are not in the teach's readings (but for the
computers' rows, below) - not yet checked whether this bus has any.

The bus map from the 2026-11-28 17:05 drive (9 minutes, to 48 km/h, every
bit and byte checked against the ECU's OBD-II and SSM2 answers; the owner's
config12): wheel speeds 0x334 four LE words × 0.05625 (FL FR RL RR, outer
wheel faster in turns), yaw 0x331 bytes 2-3 signed × 0.27 °/s (r² 0.95 against
the rear wheels' difference), lateral G 0x331 byte 6 signed, longitudinal G 0x333
byte 3 signed (× 0.0113 and × −0.0083 g by this drive's fit; × 0.0200 and × −0.0119
against the wheel speeds since 2026-12-18, below), gear in use 0x252 byte 1 high nibble (8 P, 7 R,
0 N, 1-4 in D, matching turbine ÷ road speed), turbine RPM 0x253 bytes 0-1,
lock-up 0x253 bit 38 (slip 0 when set), ATF temperature (likely) 0x253 byte 5
(rises slowly; −40 assumed), fuel rate 0x451 bytes 0-1 × 0.00308 L/h (MAF ÷ 14.7
with trims, r² 0.978; 0x705 bytes 3-4 is 5× it). Switches matched to the ECU's
own bits: A/C request 0x291 bit 0 (it cycles with the evaporator thermostat),
compressor 0x231 bit 56 (cut at full throttle), idle 0x235 bit 50 (inverted),
power steering pressure 0x451 bit 49 (SSM2 0x62 bit 3, now `SW_PWR_STEER`),
neutral 0x253 bit 28, brake 0x235 bit 51, stop lamp 0x333 bit 53, rear defogger
0x351 bit 55, wiper 0x351 bit 47, blower 0x235 bit 56. Not on this bus: the
indicators (no bit or byte flashes at a flasher's rhythm), radiator fan 2, and
the body computer's live data - its block 21 30 did not change once in the
drive (doors, lights, gears); the doors, lamps and indicators are on the
125 kbit/s body bus behind it. 0x332, 0x352 and 0x452 never changed.

The owner's chart of 2026-12-18 (a spreadsheet of this car's frames with the
CVT's; config25, built from config24) was checked against the Dec 2 and Dec 4
recordings before anything was mapped. Confirmed: odometer 0x491 bytes 5-7 ×
0.1 km (242,832.7 to 242,905.7 between the drives), outside temperature 0x491
byte 0 × 0.5 − 40 (254: not known), fuel 0x705 byte 0 (damped) and 0x706 byte 0
(filtered), the cluster's fuel flow 0x705 bytes 3-5 × 0.0006129 L/h (r 0.997 to
0.999 against 0x451), fuel cut 0x232 bit 60 (99.6 % of samples), the torques
12-bit, (raw − 1600) × 0.1 Nm - actual 0x231 bits 40-51, requested 0x232 bits
0-11, indicated 0x232 bits 16-27; the CVT on 0x253: byte 2 its mode (0x31 auto,
0x34 manual, 0x3D neutral idle control, 0x01 off, 0x11 key on - the lever's
table reads 'M' from it), byte 3's low nibble the manual gear (9 = M6), bits 35
and 34 the cluster's up and down shift arrows, bits 36-38 the converter (open,
slipping, locked), byte 6 the reverse clutch's engagement ((raw − 63) / 0.37 %;
0 and 255 at key-off); 0x252 byte 0 the pulley ratio (rpm per km/h = 0.862 ×
byte − 0.31, r 0.9994) and byte 6's high nibble the target gear; the parking
brake 0x4B1 byte 0 (its state) and bit 11 (its lamp); the stability unit's
"stopped" 0x333 bit 39 and its own steering angle 0x331 bytes 0-1 (the
sensor's 0x002 plus 5.7°: about 0 straight ahead). Calibrated against the
wheel speeds on three drives: lateral G 0.0200 g a count, longitudinal
−0.0119 (a real accelerometer - parked on a slope it reads up to 4 counts,
which is what the attitude indicator uses), the yaw's 0.27 °/s within 3-11 %.
Turned down, with the evidence: 0x451 bit 49 is the power steering switch (99 %
of its time under 15 km/h, 79 % with the wheel past 90°), not "low speed or
reverse"; SSM2 0x62 bit 8 is the neutral switch, not a fan (the fans are 0x65's
relays, already read); the chart's 0x432 night lights are partial and overlap
the passenger belt (bit 13) and a mirror (bit 3); the stability unit's
"engine running" byte reads 0x76 with the engine running; the idle flag (0x451
bit 52) and "not in park" (0x431 bit 46) repeat signals the car already has;
the chart's own watchlist bytes stay unmapped.

The owner's second catalog of 2026-12-18 ("complete CAN catalog v2", every
byte of the 24 broadcast IDs, from the Dec 9-17 drives) was checked against
the Dec 2 and Dec 4 drives, the ECU's own answers in them included (config26,
`verify_catalog.py` in the session's notes): confirmed - the pedal 0x231
byte 2 (= byte 4; r 0.984 with PID 49), the idle bit 0x231 bit 57 (99.3 %),
brake pressure 0x333 byte 2 (above 0 only with the brake switch on, 99.9 %;
0 to ~50 counts, about 0.012 g a count), the neutral idle control (0x253 byte 2
0x3D exactly when the virtual gear reads 6), the target gear leading the gear
in use by ~60 ms, the EPB state and lamp, and the cluster's consumption over
each kilometre - 0x706 byte 7 this km, byte 6 the last (L/100 km = 0.177 x
byte, r 0.9998 per km against fuel integrated two ways; the catalog's 0.181 is
2 % high; 0 is fuel cut, 254 standing). Contradicted: the G scales (the
catalog's 0.0165 and -0.0083 x 1.236 are least-squares slopes diluted by the
sensor's noise; the big events either side give 0.0204 and -0.0117), SSM2
0x62's 0x80 as the radiator fan (on in 23 of 23 polls with the lever in P or
N and never otherwise: the P/N switch, as RomRaider has it), dropping 0x065
(it carries the fan relays and the fuel pump; only its compressor bit repeats
0x231 bit 56), dropping 0x018 (the high byte of the 2-byte rear O2 read at
0x18-0x19), 0x432 bit 1 and bit 11 as the EPB's (they changed 0.9 s after the
EPB at the end of two drives - when the driver unbuckles - and not at all
when the EPB held 72 s with the driver buckled: the driver's belt and its
lamp, as the owner taught them), 0x333 byte 7 as "running" (0x4E through a
whole drive with the engine running), 0x3B1 byte 4's EPS states, and 0x232
byte 6's engine states. 0x705 byte 0 is the cluster's needle, not a %: 62.7 %
where the ECU said 52.5; 0x706 byte 0 matches the ECU within a point on both
days and is now the fuel level. Not verifiable here (left out of config26):
the individual doors (no door opened in a recording), the manual gate's bytes
(kept from the first chart - no recording has the lever in M), 0x251's flags,
0x333 bit 39 (set for only a third of the time the car stood still), the
front defrost bit, the "night lights" (the catalogs disagree: v2 calls 0x432
bits 2-3 doors). This engine's cylinder roughness reads 0 (7 at most, for a
moment), its fine knock correction pulled -6.75° once (Dec 2).

Teach by doing (portal Signals tab; its analysis is the `teach-core` JS in
`portal_page.html`, tested by `master/test_host/portal_tests.js`) finds a
flashing turn signal from the census's per-bit flip counters (`/api/bus?e=1`,
`masterCensusEdges`), and the gear lever with its Positions mode: the
combination of every bit that moves with the lever, anywhere in one frame
(`"bits":[..]` on a signal, `RtSignal::bitList` - bit i of the code is the
i-th listed bit), saved with a value table (`"map":[[code,value]]`,
`RtSignal::nMap`; the lever publishes its letter's character code,
`METRIC_ID_GEAR_LEVER`). A position visited twice ("P R N D P") must read the
same both times, which drops bits that only happened to change. Only when no
frame tells every position apart does it fall back to one bit per position
(`METRIC_ID_PARK`/`REVERSE`/`NEUTRAL`/`DRIVE`), which `masterUpdateDerived()`
combines into the lever; single doors likewise make `DOOR_OPEN`. A taught
field always outranks the derived value.

A teach runs on the clock: the countdown is redrawn whatever the Wi-Fi does,
and a reading counts only for the step it was both asked for and answered in
(`teachSlot`); a step with fewer than `TEACH_MIN_READS` (3) readings makes the
page say the master answered too slowly (two can make a slow counter bit look
like a switch). The indicators are taught in one run - off, left, off, right,
off, hazard, off, 7 and 8 s a step (`teachTurns`): a bit that flashes for one
side, with the other side's step silent (not one flip), is that side; one
that flashes for both is reported and never offered; the hazard switch is the
bit held, or flashing, in the hazard step alone; a bit held for one side - in
the hazard step too, if it likes - is the fallback (the screens flash those
themselves); and a car that sends one flasher for both sides and the side as
a bit of its own in the same frame gets each side as that flasher while the
side bit says so (a two-bit combination with a table, `turn_gated`). The OFF
steps rest but for the driver's hand at their ends (`restsIn`: flashes at a
step's start where the step before had the bit going, at its end where the
next has, around a still middle of 40 %), a side's lamp that also flashed
with the hazard lights beats one that did not (and drops it), and a bit with
another bit of its byte changing level in the same step is a value's, not a
switch (the steering angle nudged by the hand on the lever). A bit of a
number is never offered (`numberBit`, the result's `.numbers`, named on the
page): another bit of its byte busy with nothing on, other than a rolling
counter's run (each bit about half as fast as the one below), or flipping out
of step with it where it flashes - lamps flash in step with each other. A
number the lamps' load moves follows the indicators: this car's 0x432 byte 5,
and both Imprezas' 0x361 byte 6 (0x75/0x76 at rest, down to 0x6E with each
flash), which the run reported as a flasher for either side and, quiet
through one step by chance, offered as a side. On two real 2012 Imprezas'
indicator traffic (`master/test_host/traffic/`, CANdid) the run used to lose
both lamps with a driver 2 s late switching off - an OFF step with more than
two flips was not at rest; now both lamps come first with the driver up to
3 s late or 2 s early and the master answering in 40 ms to 1.3 s. The lever's
own field is preferred - the shortest run of neighbouring moving bits that
tells every position apart - over the combination of every bit that moved,
and a combination's code within a quarter of its width of exactly one entry
reads as that entry (`nearestCode`, `lever_tolerant`); numeric tables still
need an exact match. A combination saved before that preference is read by
the master from its own field too, where it has one (`leverOwnMask`, worked
out when the receive task copies the table; the saved bits are not rewritten):
the car's eight bits of 0x253 held five that say what the gearbox is doing,
and at speed in D they read as in reverse - one bit from the R entry, which
the tolerant reading took for R (`lever_own_field`). A lever read from a
table entry it matches also outranks a separate "reverse" bit: while it reads
another position, `METRIC_ID_REVERSE` is published as off (the displays put
Reverse before the lever's letter). Using a taught signal replaces whatever fed that value
before, once confirmed. The screens flash both arrows while `METRIC_ID_HAZARD`
is on - following each side's own bit when it flashes, in step by themselves
when it does not (`lamp_hazard_switch`).

## Codes, oil change, G-meter, attitude, drive log, raw recording, black box, body computer, timers, parking, car view, backlight

- **Trouble codes** (`master/src/DiagCodes.*`): services 03/07/0A from the
  ECM (0x7E0) and TCM (0x7E1, through 0x7DF with flow control to 0x7E1 if it
  never answers its own address), read 8 s after the bus comes up, every
  `dtc_poll_s` (60; 0 = only when asked) and when the MIL or PID 01's count
  changes (a list left unanswered keeps its codes for two reads); never
  with the bus quiet, listen-only or the guard up (they go
  through `isoExchange()` in Ssm2.cpp - the SSM2 ISO-TP transport, lent out
  under the same lock). Published as `DTC_TOTAL` and `DTC_1..8` (packed:
  raw | kind << 16 | module << 18). Clear (service 04) only from the portal,
  refused while moving. Service 09 gives VIN, calibration ID and CVN
  (remembered in `vin`/`ecu_cal_id`). The screens' check-engine card names the
  codes one at a time; a card-only `codes` lamp covers them with the MIL off.
- **Oil change**: `oil_every_km`, `oil_at_km` (-1 = off); `SERVICE_KM` from the
  SSM2 odometer (address 0x10E); portal "Oil changed now"; a `service` lamp
  (spanner, amber under 500 km).
- **G-meter**: `LAT_ACCEL`/`LON_ACCEL`/`YAW_RATE`, taught from the stability
  unit's frame with the Signals tab's "A corner or a hard stop" (`motionRef`,
  `teachMotion` in teach-core: correlation with the speed's slope, or with
  speed x yaw / the steering, and a fitted scale). Until then the master
  derives longitudinal G from the speed's slope and lateral G from speed x yaw
  (`gDerive`, SRC_DERIVED: a taught field outranks it). ISO 8855 signs.
- **Road slope and bank** (master: `attitudeDerive()` in main.cpp, called from
  `gDerive()`; screens: `horizon`): the stability unit's accelerometers read
  gravity's share as well, so with them taught (SRC_RAW `LON_ACCEL`,
  `LAT_ACCEL`) the master publishes `ROAD_PITCH` = asin(the longitudinal
  sensor's mean over 1 s less the speed's slope), `ROAD_GRADE` (its tangent,
  in %) and `ROAD_ROLL` = asin(the lateral sensor's mean less speed x yaw) -
  nose up and the right side low positive - smoothed over 0.8 s, and 2.5 s
  while the car itself pulls more than 0.15 g along or 0.20 g across (a lag in
  the speed's slope would read as a hill). Derived G gives none: it has no
  gravity in it. A sensor mounted out of level reads as a constant slope:
  `att_pitch0`/`att_roll0` (degrees, ±20; Settings > Advanced, kept by Safe
  bus settings) are taken off, set by the Car tab's "Level here" (POST
  `/api/attitude/level`, refused unless standing; `/api/codes` `att`). The
  simulator's stability unit adds sin(pitch) and sin(roll) to its G bytes
  (`sim::Vdc`; `road_attitude`). Not tried on the car: the figures on a hill
  of known slope.
- **Power and converter slip** (master, `masterUpdateDerived()`): `POWER_KW`
  from the engine's own torque figure (0x231: kW = Nm x rpm / 9549, negative
  on the overrun) and `TC_SLIP` = engine speed less the CVT's turbine speed,
  each only while both inputs are fresh (`derived_power_slip`).
- **Drive log** (`master/src/DriveLog.*`): `log_on`, `log_hz`, `log_ids`,
  `log_max_kb` (64-8000, default 8000); `/log/NNNNN.tlg` on the logs' own
  LittleFS partition `logs` - the upper 8 MB of the 16 MB flash, which the
  stock 8 MB layout left blank (`master/partitions_16mb.csv`: its first six
  entries byte-identical to the stock table, so the settings partition never
  moves). Formatted once when found blank, after three failed mounts; drives
  the older firmware left on the settings partition are moved across once,
  each checked before its original goes (`log_move_old`, `log_move_cut`,
  `log_move_fails`). Without the partition (an older table) they stay on the
  settings partition as before: at most 1200 KB, 128 KB always left for
  settings saves (`log_old_table`, `drive_log_full`). Oldest deleted first
  (one open for a download will not delete and is passed over); the portal
  converts to CSV (`tlgToCsv`). Rows come at `log_hz` on a clock of their own
  whatever is being written, and are written a LittleFS block at a time (one
  erase each): with PSRAM they wait in `MEM_PS_LOG` of it for the car to stand
  still, a minute at most; without, a block goes as soon as it is full. The
  space is counted at a drive's start and near the limits and moved on in
  between (`countSpace`, `fitsByCount`). Every 4 KB used to list every drive
  twice and walk the partition four times: 0.4 to 1.6 s without a row, 185 of
  the 962 s of the car's drive of Dec 2 (`drive_log_no_holes`,
  `drive_log_restart`). A crash loses the rows waiting; a restart from the
  portal, a sleep and a download write them first.
  The QEMU test has a 1.9 MB `logs` partition (8 MB with `--ota`). Off while
  a raw recording has the partition (below).
- **Raw bus recording** (master, `master/src/RawRec.*`; portal Bus tab, Raw
  recording; `/api/rawrec`, `/arm`, `/stop`, `/release`, `/file`): every frame
  received and every one the master sends (`masterTransmit`) to the `logs`
  partition, for analysis off the car; `master/tools/canrec.py` turns the
  download into a candump log (the master's frames on `tx0`) and lists the
  identifiers, losses and events. Arming erases the whole 8 MB - the drive
  logs with it - and is refused while moving (each 64 KB erase holds the CAN
  interrupt off; `masterBusStall()` before each); drive logging is off while
  the recorder has the partition (`driveLogRelease`/`driveLogReclaim`; a boot
  then never mounts or formats it). Recording only programs 256-byte pages,
  from a 12 KB ring in internal RAM, in its own task (started before
  `learnerBegin()`; ring and the 224-entry index from the internal heap,
  16 KB, only while it records - for good with a black box): records never
  cross a page, a sync record starts every 4 KB sector and forgets the index
  table (format version 3: each sector reads on its own), a frame is stored
  as the bytes that changed since its identifier's last in that sector (the
  master's own too: 6.55 bytes a frame in the simulator, 6.2 before the
  sectors stood alone; about 20 minutes of this car's ~1,250 frames/s), the
  controller's drops and the ring's are
  recorded where they happened, and so are the evidence log's events.
  Everything that comes over the line is in it, recognised or not (format
  version 2, `rawrec_everything`): every frame as the controller hands it
  over - remote frames, 29-bit ones, a DLC of 9-15 as it was on the wire
  (candump's `_<DLC>`; version 1 cut it to 8) - the bus errors, i.e. the
  error frames (E6: how many, the error-code capture's kind, direction and
  place, listen-only or not, during the master's own frame or not, TEC and
  REC), and every moment the master could not hear the bus (E7, from
  `masterBusBlind()`: a flash write, reset mode for a TEC write, a
  reinstall), so a gap in it says why. It
  goes on across sleeps and restarts, each a new session after the last
  page, until stopped (a byte in the header), full, or given back. Meanwhile
  what the master saves by itself (`Cfg.serviceSave()`, `evService()`) waits
  - a sector erase would cost frames - until the recording ends or the next
  sleep or restart; a Save from the portal is made at once. The format is at
  the top of RawRec.h. Scenarios `rawrec_*`; run.py checks canrec.py against
  the firmware's own reading of `rawrec_roundtrip`'s and `rawrec_everything`'s
  recordings, frame for frame; it reads versions 1 to 3. Not tried on the board: the frames a page program costs (the
  simulator has no flash timing), the erase's minute, the download over the
  AP.
- **Black box** (master, PSRAM; RawRec.*; portal Bus tab, Black box;
  `/api/rawrec` `bb`, `/api/rawrec/bb`, `/bb/keep`, `/bb/resume`,
  `/bb/saved`, `/bb/delete`; `bb_on`, `bb_events`): the raw recorder's
  stream, always, kept in a ring in PSRAM - every record still lands first in
  the 12 KB ring in internal RAM (written by the receive task in
  microseconds, usable while the flash is written), and the recorder's task
  moves each full page on into PSRAM (`movePages`). Sized at boot to the PSRAM
  free less the learner's maximum, `MEM_PS_SMALL` and 1 MB, at most 6 MB (about
  5.1 MB on an N16R8, some 10 minutes of this car).
  The oldest goes a sector at a time; a reader starts at a sync clear of the
  page being overwritten (`bbLoLocked`). While nothing happens the logs
  partition is left alone (`blackbox_rolls`: not a byte written). An event -
  `bb_events` 1 the check-engine light coming on (the codes task sees PID
  01's lamp go 0 -> 1), 2 a trouble code the drive has not seen (not those of
  its first read), 4 a bus-off (off by default: this car has them every
  drive), each once a drive, or Keep on the portal - holds the ring and the
  minute after (`BB_POST_MS`), then freezes it (nothing more placed) until
  saved to /bb/blackbox.rec on the drive logs' own file system beside them
  (`driveLogAux*`: room made oldest drive first, not counted in log_max_kb;
  the previous one replaced; written as .tmp and renamed, a cut save kept):
  when the car has stood still 5 s (`standing()`: the road speed), a sector a
  step, or before a sleep or restart all at once (`rawRecBeforeSleep()` -
  PSRAM does not outlast either); then it rolls again behind a session
  record (`blackbox_event_saved`, `blackbox_sleep_saves`). With a raw
  recording on the partition it cannot be saved there: held, said, and
  downloadable until "Let it roll on" (`blackbox_no_room`). A recording armed
  with `history` (the portal's tick box, on by default) starts at the black
  box's oldest sync - written to the flash first, then the live stream, so a
  power cut loses only what is not on the flash yet (`blackbox_record_history`);
  without, at the sync of the sector in hand (up to 4 KB before the arming -
  the partition's sectors stay the stream's). When the partition is full the
  recording goes on in the black box (`RR_FULL`, "the recording goes on in
  the black box") and `/api/rawrec/file` joins the two into one stream until
  the stop (`blackbox_flash_full`). Frames are lost only where the flash is
  erased (arming, a save while standing, the drive log, the settings): each
  such moment is an E7 in the stream. The download from PSRAM is the
  recording's format (`canrec.py` reads it); its oldest may go during a slow
  download (it then ends early). `bb_on` off: no ring (`blackbox_off`). A save
  owes the drive log its room (`driveLogAuxOwe`): a drive logged meanwhile
  deletes its own oldest drives instead of taking it - it used to, and the
  save's last sectors did not fit and the whole save was thrown away
  (`blackbox_beside_drive_log`). esp_littlefs neither unlinks nor renames onto
  or from an open file, so a save that finishes while the portal downloads the
  previous one takes its place once the download lets go
  (`blackbox_saved_while_downloading`), and a boot that finds blackbox.tmp
  keeps it when it is whole (`blackbox_tidy_at_boot`; both used to lose the
  newer one). The recorder's task has 6 KB of stack with a black box (it
  saves through LittleFS), 4 KB without. QEMU `--psram --blackbox` (2026-11-30, 240 s): kept
  at 60 s, held at 120 s with 597 KB (the test's car, about 1,000 frames a
  second), saved - 601 KB - at 162 s, 7 s after the car stopped; the recorder
  had 3,328 bytes of stack left after the save (about 1.3 KB with 4 KB). Not
  tried on the board: the minutes this car's bus fills, the frames a save
  while standing costs, the download over the AP.
- **The car's computers** (master, `master/src/Computers.*`; portal Car
  tab, "The car's computers"; `/api/computers`, `/scan`, `/search?i=`).
  Nothing in it knows a computer, an address or a data layout in advance:
  no public source gives this car's computers their CAN addresses (searched
  2026-11-28, English, Japanese and Russian, and Subaru's own documents).
  Subaru's Technician Reference Booklet "Electrical Systems Operation &
  Diagnosis" (module 602, June 2013) says the BIU is the gateway between the
  500 kbit/s high-speed CAN (ECM, TCM, ABS/VDC, steering angle sensor, and on
  later cars EPS, EPB, keyless, EyeSight) and the 125 kbit/s low-speed one
  (meter, auto A/C), that later cars put all of them on the high-speed bus at
  the data link connector, and that the BIU sets U1221-U122B when it hears
  nothing from the ECM, TCM, VDC, EPB, meter or A/C; its SSM-III data list
  has the door, lock and light switches, ambient temperature and fuel level -
  no IDs. A community tool for the 2020+ (SGP) cars lists 7E0 ECM, 7E1 TCM,
  7B0 VDC, 780 SRS, 7C0 meter, 7C4 A/C, 740 BIU, 746 EPS, 750 keyless, 787
  EyeSight, each answering on +8 - a newer platform; not used here. Find
  (standing, the bus up, not listen-only, settled): "3E 00" to every 11-bit
  ID 0x700-0x7F7 but 0x7DF, 0x7E8-0x7EF and any ID the master has heard on
  the bus (another module sends there - the car's 0x705/0x706: a frame of
  ours could meet one of its own in arbitration; the old body-computer scan
  did send there, `comp_scan` catches it), the answer taken from whatever ID
  it comes on by what it says (`isoProbe()` in Ssm2.cpp: "7E ..." or "7F 3E
  ..."), then "3E 00" once to every 29-bit computer (0x18DB33F1; answers on
  0x18DAF1xx are computers at 0x18DAxxF1 - `isoExchange()` takes IDs above
  0x7FF as 29-bit), then each one asked who it is: "01 00" (OBD-II), "AA"
  (SSM IDs), "1A 80" (KWP2000 identification), "22 F1 97" and "22 F1 87"
  (UDS name, part number), "1A A0" (its name, as the scan tool asked the A/C
  unit; the page shows JIS X 0201 katakana). A computer silent to "3E" is
  asked the scan tool's own hello "22 F1 00" (a refusal counts:
  `comp_tool_hello`, the car's 0x7DE). "Learn everything"
  (`/api/computers/learn`, `comp_learn_all`): the scan, then every computer
  but the emissions ones (answered "01 00", or 0x7E0-0x7E7: the pollers cover
  them, and the TCM once set P1718) searched for blocks (21) and identifiers
  (22) in turn; the page then reads all it found (blocks every 1 s,
  identifiers every 2 s; the reads table holds 48, MAX_READS, the reader one
  request each 100 ms, picking a row at a time - no copy on the codes task's
  stack). "Find its identifiers" (`/api/computers/dids?i=`,
  `comp_dids`): "22 hh00" for every hh, each four-byte answer a list of
  hh01-hh20 whose last bit says "ask hh20" (OBD-II's PID 00 scheme), then each
  identifier listed read once for its length - only 22 is sent. "Add this
  computer" (`/api/computers/add?tx=&rx=`, `comp_add`): one that never answers
  "3E" (the car's 0x7DE -> 0x764), asked who it is and searchable like the
  rest, kept through the next scan; refused for 0x7DF, 0x7E8-0x7EF, a mixed
  11/29-bit pair, an ID another module sends on, while moving. A reads row
  may be an identifier (`"did"`, 11-bit computers only - `comp_did_read`):
  "22 hhll", its first eight bytes the frame-table row COMP_DID_BASE
  0x1F000000 | request ID & 0xFF << 16 | hhll ("0x750 22 4101"). About 22 s on the simulator, with the OBD-II
  poller keeping its turns. Search (one computer): "21 01" to "21 FE", each
  block that answers kept with its length; a refusal 11 or silence to the
  first three ends it (`comp_search`). Reads (`reads`: [{tx, rx, lid, ms}],
  at most 16, empty by default - `comp_off`; a table, edited on the Car tab):
  each block every `ms` (10 s after five failures in a row), from the codes
  task, its answer into the frame table as extended IDs `COMP_PSEUDO_BASE`
  0x1E000000 | address << 12 | block << 4 | eight-byte part (the address an
  11-bit request ID, or 0x800 | a 29-bit one's target; "0x750 21 50 · 0-7"
  on the portal) through a queue the RX task drains: a signal mapped there
  publishes like a broadcast one, teach by doing takes the rows in, they
  are never missed frames (`idOnRequest`) or in the raw recording
  (`comp_reader`). The learner learns from these rows as from any frame
  (`learnable()` in Learner.cpp: 11-bit IDs and the computers' rows, no
  other extended ID; `comp_learn`: the body computer's battery voltage found
  and confirmed against SSM2 0x1C) - a value the ECU also reports can be
  learned in a computer's block. "Find its outputs" (`/api/computers/outputs`,
  `comp_outputs`): "30 <id> 01" to every id 0x01-0xFE, KWP2000
  InputOutputControlByLocalIdentifier with reportCurrentState - the one
  control parameter that only reads; each output that exists is listed with
  its state, or with the refusal that says what it needs (0x12 not this way,
  0x22 conditions, 0x33 security access, 0x7F/0x80 another session; the same
  refusal for the first eight ids is the question's, not the outputs').
  Only reading services are sent (3E, 01, AA, 1A, 21, 22, 30 with 01 only,
  and flow control). The scan's
  tables come from the heap at the first scan (about 6 KB with the outputs) and the reads'
  state at the first read (1 KB). The simulator has three other computers:
  a KWP2000 body computer at 0x750, a meter at 0x7C0 answering on 0x7D0 and
  a 29-bit UDS one at 0x18DA30F1 (`sim::others`). Not tried on the car: which
  of its computers answer on this bus at all, and what they speak. If the
  body computer does not answer, a raw recording while the owner's scan
  tool reads it (master's requests off) holds the tool's requests. Nothing
  is ever written to a computer and no output is switched (no 2E, 2F, 31,
  3B, and 30 only with reportCurrentState - locking and unlocking are not
  implemented). Switching an output is the next step and the owner's call:
  the output list says which exist; what each does and the values it takes
  come from a raw recording while a dealer tool runs the body computer's
  "Function check" (Subaru's name for its active tests; the factory manual
  lists them as images only, no bytes - searched 2026-11-28).
- **What the car's computers said to a scan tool** (raw recording
  2026-11-28 21:07, the master listening only, KOEO): 0x750 -> 0x758 names
  itself the air conditioner ("1A A0": ｴｱｺﾝ in half-width katakana), not the
  body computer - the old BIU card's built-in blocks (0x30-0x61), settings
  writes (3B 8A/8C) and output names were another car's: the unit answers
  only 21 30 (static) and refused the rest with 0x12. That card is now "Talk
  to one computer" (Biu.cpp, `biu_bm_legacy`): a computer the scan found or
  typed IDs, who it is and 21 01-FE, Refresh with the changed bytes, the
  output test (30 id 07 value, KOEO, given back) for an output it listed or
  one typed, the console; no address, block, output or write built in (and
  its extended session is never 10 02/10 85, the programming ones: the console
  refuses those, 11, 27, 28, 31, 34-38, 3D and 85, and lets what else changes a
  computer - SSM2's B0/B8 as well - through only with the engine off). The A/C
  unit's live data is identifiers: "22 4100" to "22 41A0"
  list 4101 4102 4110-4116 4118 4121-4123 4126 4131 4132 4134 4135 4150-4152
  4161 4162 4164-4166 4170 4182 4192 4193 (the tool read only the lists);
  "19 02" gave 96 02 / 96 08. 0x7DE -> 0x764 answers SSM "AA" (EA B2 04 FF 0B
  24 88 00 07) and KWP "18 00 FF 00" (one code, C1 10 status F4), refuses 22
  with 0x12 and answers every 0x7DF request "not supported" - the likeliest
  body computer, not proven. 0x745 -> 0x746 refuses 22 with 0x11. No other
  address answered (763 787 7B0 752 753 755 756 777 780 782 783 7D0 7D5 7E3
  7E6 7E7 733 742 743 747 7A2, nor 0x750 with a Toyota-style address byte).
  The tool's live body values came over another line (nothing on this bus
  after 216 s): most likely the K-line, OBD pin 7, which the master cannot
  hear. ECM and TCM: no codes, MIL off; the TCM answers OBD-II on 0x7E9.
- **Smart Bluetooth LE ELM327 bridge** (master only, `master/src/Elm327.*`,
  `master/ELM327_SMART_BRIDGE.md`; portal Home + Settings `elm_on`, `elm_name`,
  `elm_fast_ms`, `elm_slow_ms`): dual-profile BLE GATT server (`0xFFF0`
  FFF1/FFF2 + `0xFFE0` FFE1, default `"OBDII"`) with `WIFI_PS_MIN_MODEM` for
  2.4 GHz Wi-Fi/ESP-NOW coexistence. **Off by default** (`elm_on` false,
  2026-12-04): it answers anyone in Bluetooth range (an ELM327 has no pairing),
  shares the radio with ESP-NOW and takes heap. Off, it starts no task, takes no
  memory (its 13 KB of tables come from the heap, PSRAM first, only when on -
  they were static RAM on every master) and gives Bluetooth's reserved memory
  back (`esp_bt_mem_release`: linking BLE makes Arduino's `btInUse()` say yes,
  and the core then kept it on every master); started before `learnerBegin()`
  either way (`elm_off_by_default`). `elm_name` is taken only as 1-15 plain
  characters. Synthesizes SAE J1979 Mode 01 single/multi-PID replies
  (including ELM327 v1.3+ trailing frame-count digits like `010C1`),
  `0100`..`01E0` bitmaps, and Subaru SSM2 `0xAA` init + `0xA8` memory/switch
  batch reads from `MasterTelemetry` / `MasterConfig` + passive `0x7E8..0x7EF`
  frame taps with 0 CAN TX (`elm_zero_spam`, `elm_app_quirks_and_ssm`), caches
  Mode 09/03/07/0A and 16 raw ISO-TP exchanges under `diagBusLock()` +
  `diagGuardOk()` with 2 s negative-miss coalescing
  (`elm_passthrough_coalesce`), blocks `ATSH` onto active vehicle broadcast IDs
  (`CAN ERROR`), answers `ATCRA` + `ATMA` from the passive census
  (`elm_safety_gates`). What an app may send (`elmGate`, `elm_service_gate`):
  reads at any speed; what changes a computer (04, 14, 08, 11, 27, 28, 2C, 2E,
  2F, 30 other than xx 01, 31, 32, 3B, 83-87, SSM2 B0/B8) only with the speed
  heard within 3 s at 2 km/h or less (`7F xx 22`; unknown is not standing);
  what reprograms one (34-38, 3D, sessions 10 02 / 10 85) never (`7F xx 11`).
  Every exchange it sends waits the longer of the app's ATST and `obd_p2can`
  (`elm_wait_floor`: an answer after an ATST of 40 ms used to land in the next
  request's wait). After a question the car left unanswered the next one waits
  as long as it held the channel (`channelTurn()`, `elm_fair_share`,
  `long_request_nobody`): an app
  that asks for what the car has not (with ATSTFF, a second each) leaves the
  master half of it. `ATRV` is the voltage heard within a minute, or `?` (it
  made up 12.6 V). Holds deep sleep while a BLE client is connected (within
  the 5-minute parked cap). The Home tab says what it is doing whenever it is
  switched on - advertising (to be chosen in the OBD app's Bluetooth LE list:
  a phone's own Bluetooth settings do not list it, an iPhone's never), not
  started and why (`ElmStatus::why`, `/api/live` `elm.why`: Bluetooth's own
  controller and host status, checked after `BLEDevice::init()`, which says
  nothing), or saved on and waiting for a reboot (`elm_on` is read at boot);
  it used to appear only once an app had talked to it ("I don't see it on
  Bluetooth", 2026-12-04; `elm_start_fails`). Bluetooth is started before the
  bridge takes its tables, so a bridge that did not start holds none and has
  no task. **On an HC-05** (`elm_link` 1; `elm_rx` 18, `elm_tx` 17,
  `elm_key` -1, `elm_baud` 9600; 2026-12-04, "advertise as a regular OBD-II
  adapter"): the ESP32-S3 has no Bluetooth Classic, and a phone's Bluetooth
  settings list only Classic adapters - so a ~$3 HC-05 on UART1 is the
  adapter (Android; iPhones use no Classic OBD adapter), the ESP32's own
  Bluetooth stays off and its memory goes to the heap. Pins are taken only
  where free (`MasterConfig::elmPinFree`: not the CAN pair, BOOT, the light
  sensor, flash, octal PSRAM, USB or a strapping pin). Settings > Device "Set
  up the HC-05" (POST `/api/elm/hc05`, `hc05Setup()` in the elm task, which
  owns the UART; progress in `/api/live` `elm.hc05`): AT mode through KEY
  (high: mini AT at the data rate; `AT+RESET` still high: full AT at 38400)
  or the module's button held at power-up, then name (`elm_name`), PIN 1234
  (both PSWD forms), slave, 38400 - `elm_baud` follows and is saved. The
  module's STATE pin (`elm_state`, -1 = not wired, pulled down; its PIO9)
  is high while a phone is connected: held high a whole second (a clone's
  LED blinks on it) it is a phone, low at once it is gone and a half-typed
  line goes with it; Set up is refused while a phone is on (`s_phone`,
  `/api/live` `elm.phone`; `elm_hc05_state`). Without it, an app counts as
  connected while it has sent something within 30 s (`s_heardMs`); either
  holds sleep off. The
  simulator has an HC-05 model (data/mini/full AT, the wrong rate loses the
  bytes; `elm_hc05_link`, `elm_hc05_setup_key`, `elm_hc05_setup_button`).
  Not tried on the car: an app connecting (either link), what BLE's share of
  the radio costs ESP-NOW, and a real HC-05 clone's AT dialect.
- **Firmware update over Wi-Fi** (master only, `master/src/FwUpdate.*`;
  portal Settings > Device, `/api/update`): the upload goes into the spare
  app slot (app0/app1; a USB upload always writes app0 and resets otadata to
  it), is checked (0xE9 image, `FW_MARK` - a display's ESP32-S3 image would
  pass every other check - then the core's checksum, hash and chip check) and
  the master restarts into it through `masterBeforeRestart()`. Refused while
  moving (speed > 2 km/h); every write announced with `masterBusStall()`; an
  upload that stops for `FW_STALL_MS` is dropped, and sleep waits for one in
  progress. Rollback is the bootloader's (`CONFIG_BOOTLOADER_APP_ROLLBACK_
  ENABLE`; `verifyRollbackLater()` overrides Arduino's confirm-at-once): a new
  firmware is on trial until it has run `FW_CONFIRM_MS` (30 s) with the portal
  up, or reaches a clean deep sleep with it up; any reset before that boots
  the previous one. A firmware older than this one has no `FW_MARK` and is
  refused (going back to it is a USB job). CI keeps the master's `firmware.bin`
  as the `master-firmware` artifact. Scenarios `fw_update*`, `fw_trial*`,
  `fw_rolled_back`, `fw_trial_late_clock`. In QEMU (`run.py --ota`, the
  board's partition table, the real bootloader): written in the portal's
  pieces, checked, booted on trial, kept after 30 s; a second update crashing
  before it is kept was rolled back and reported; settings and learned values
  loaded alike at every boot (one run of fifteen: QEMU itself crashed in the
  rest, test_qemu/README.md). Not tried on the board: the upload's speed over
  the AP, the frames each flash write costs.
- **The last crash** (master, `fwCrashRead()` in FwUpdate.*; portal Settings
  > Device, the firmware box; `/api/update` `crash`, POST `/api/crash/forget`):
  a panic, a watchdog or a stack overflow makes ESP-IDF write a core dump to
  the `coredump` partition (0x7F0000, 64 KB; CONFIG_ESP_COREDUMP_ENABLE_TO_
  FLASH, ELF, on in the Arduino core) before the restart. It stays through
  restarts, sleeps, Wi-Fi and USB updates until the next crash replaces it or
  Forget erases it (refused while moving: the erase holds the CAN interrupt
  off; `masterBusStall()`). Its summary is read once at boot, before the TWAI
  starts: the task running when it happened - for a task watchdog the one
  that kept the idle task off core 0 - its program counter and backtrace, and
  the crashed firmware's build (the ELF SHA-256's first 16 digits, as the
  firmware box shows this one's), in the serial log and on the page
  (`crash_report`, `crash_report_none`). The addresses mean something only
  with that build's `firmware.elf` (`xtensa-esp32s3-elf-addr2line -pfiaC -e
  firmware.elf 0x...`); the whole dump: `esptool.py read_flash 0x7F0000
  0x10000 core.bin`, then `esp-coredump info_corefile -c core.bin -t raw
  firmware.elf`.
- **The portal's API by radio** (master, `master/src/AirApi.*`, `include/AirPacket.h`;
  portal Settings, "The node at home"; `air_node`, `/api/live` `air`; `air_api`,
  `air_api_lossy`, `air_home`): the owner's Wi-Fi does not reach the car, so his
  node at home asks the page's own questions over ESP-NOW ("I want everything
  done via api no special requests remember the law, master just parses ... add
  an api just like the web interface using espnow", 2026-12-24). The very
  handlers the page asks answer it (`WebPortal::answer()`; every GET that is a
  JSON document is registered with `readable()`, and `sendJson()` hands what it
  would send to the radio instead), plus the recorded drives (`/api/log`, as
  bytes or, `&rows=1`, as rows packed against the one before: `AirRows`, bit for
  bit the same, 24 values at 10 Hz in some 30 bytes a row). Reading only: nothing
  that is POSTed exists for it, nothing is worked out for it. Only the one address
  in `air_node` gets an answer, nobody out of the box; who else asks is shown on
  the Home tab with an Allow button. Left out, since ESP-NOW is not encrypted:
  `ap_pass` and the VIN. Recordings only while the car stands (503 above
  2 km/h). It runs in `loop()` beside the web server and never at the same time;
  four messages with the radio at once; three running that the node did not take
  and it stops until asked again; its heap goes 10 s after the last question,
  and until then the master does not sleep. A new GET route for the page: use
  `readable()`. Not tried on the board: the range, the pace.
- **The phone link** (master, `master/src/PhoneLink.*`, 2026-12-31; portal Settings,
  Phone link: `phone_link`, `phone_key`, `marker_pin`, all three applied at a
  restart; `/api/live` `phone`; `phone_*`, `fuzz_phone`; for `apps/shake-logger`, on
  the `shake-app` branch): hands a phone the black box's pages as they fill - the
  same bytes the portal's download has - and answers what the recorder's clock
  reads. The law: nothing is asked of the car for it, nothing is worked out for it.
  The protocol is at the top of PhoneLink.h; TCP and UDP port 4030 on the
  master's own Wi-Fi. **Off by default**: no task, no memory, no port. On: a task
  (4 KB, core 0, prio 6, started before `learnerBegin()`), its 1.7 KB of tables from
  the heap; two connections at most, at most 64 KB/s, a phone that takes nothing for
  15 s is hung up on. Only a phone that knows the key gets a page or the time (HMAC
  of 16 random bytes; ten letters are made up when it is switched on without a key):
  the frames can hold the VIN. A dropped phone comes back and goes on from its place;
  what the ring lost meanwhile is said (message G). While a phone records, an event
  of the black box is held but not yet written to the flash (`rawRecLive()`,
  `phoneLinkRecording()` in the recorder's task) - the stream would stop for it; a
  sleep or restart saves it as ever. `marker_pin`: a button to ground, noted in the
  recording (E4 0x41; the phone's own marks 0x40, its recording's ends 0x42). It
  needs the black box, so PSRAM: without, the status says so. The test's sockets are
  `sim/sim_net.cpp`; `phone_live.py` uses this computer's real ones. Way back:
  switch `phone_link` off, or the firmware before it - the settings file stays
  readable to it. Not tried on the board: the pace over the real AP with the
  displays' radio beside it, what the task costs core 0 next to the learner.
- **The Home Assistant node** (`nodes/home-assistant/`, its README; 2026-12-24):
  at the owner's home by a window, not in the car (he has no good Wi-Fi where he
  parks). All it works out is in plain C++ (`HomeNode` and below), so three tests
  run the same code: `nodes/test_host` (the logic; and main.cpp, page and flash on
  a stand-in board, `board/`), `nodes/test_ha` (a real Home Assistant) and
  `master/test_host` (the master's own code). What the master must not work out
  (drives, counts, events: the law above) is worked out here; the car's
  self-tests in words too (0x0501; the event `self_tests_done`).
  Drives come from the master's recordings, fetched 15 s after the car was
  switched off, the oldest first, each run through a log book of its own
  (`LogBook::replay()`, `adopt()`); live, only what is seen at home. With
  recordings the odometer's gaps are not counted as well (they would be there
  twice). The master knows no time of day: when a drive was follows from its
  uptime, which every message carries (`MasterClock.h`). One radio: the home
  network on the car's channel is a live link, on another it visits (every 30 s,
  parked every 5 minutes); while it is away or joining, silence says nothing
  about the car (`LogBook::deaf()`). Every state is retained: Home Assistant
  listens to a new value only a moment after its announcement, and one that then
  stands still stayed unknown. `now | 1` as "a time, never 0" was wrong again
  (the button and the restart fired at once): use a flag (`When` in main.cpp).
  The master's `log_ids` decide what a drive can tell: it wants yaw, both G,
  gearbox temperature, battery and fuel level beside engine speed, speed, fuel
  rate, coolant, knock and the misfire counters.
- **Timers** (screens, `PerfTimer`): 0-100, 80-120, quarter mile on the
  display from the master's speed, on the master's clock (`TelemetryStore::
  stamped()`). Layout version 3 adds the `gmeter` and `perf` screens once,
  version 4 the `park` screen, version 5 the rules below, version 6 the `car`
  screen (round board only), version 7 the `horizon` screen (`migrate_v6_layout`;
  version 5's step now runs only below 5 - it used to put back a parking rule
  taken off in the studio).
- **Parking screen** (screens, `park`; `parkBuild`/`parkUpdate` in the shared
  DriveViews): the steering wheel turned as the driver has it (`metric_id`,
  default the steering angle 0x1006, ISO 8855: positive to the left), an arc
  from straight ahead to full lock either way (`steer_max`, 540), the angle
  and LEFT or RIGHT, STRAIGHT in green within `straight_deg` (10)
  (`park_screen`). It comes up in reverse by the rule below that it ships
  with. Layout version 4 adds it once, before `diag` (`migrate_v3_layout`);
  version 5 turns that version's `auto_reverse` switch into the rule, or into
  nothing where it was off (`migrate_v4_layout`). LVGL heap: 2.3 KB on the
  round board, 2.8 KB on the cluster. `view` "path" shows the car from above
  (below) in place of the wheel, its path drawn from the same angle
  (`park_path_view`).
- **The car from above** (screens, `car`; `carBuild`/`carUpdate` and
  `carScreenBuild` in the shared DriveViews; studio type "Car from above"):
  front up, the doors swung out in amber when open (FL FR RL RR, or "a door
  open" when only that is known; faint when not known at all - never drawn
  shut), boot and bonnet, the indicators at its corners (each side's lamp as
  the display's `turn_left`/`turn_right` lamps have it), the headlights and
  the front wheels turned by the steering, and what is open in words
  ("ALL SHUT", "DOOR FL + BOOT"). The path its corners will take - ahead,
  or back from the rear bumper in reverse (the switch or the lever's R) - is
  the single-track model: road wheels at the steering angle over
  `steer_ratio` (15), about a centre on the rear axle's line `wheelbase_mm`
  (2750, the Legacy BM's) behind the front; `path` false leaves it out
  (`car_screen`). Lines are `lv_line`s with their points on the heap (LVGL
  keeps the pointer), each object moved to its line's bounding box. Layout
  version 6 adds it once, before `diag`, on the round board only: on the
  cluster it costs about 6 KB of LVGL heap and its layout would leave less
  than the 8 KB kept spare - the studio offers it there, and a cluster layout
  is migrated to version 6 without it (`migrate_v5_layout`).
- **The attitude indicator** (screens, `horizon`; `horizonBuild`/`horizonUpdate`
  and `horizonDrawCb` in the shared DriveViews; studio type "Attitude - road
  slope and bank"): an aircraft's artificial horizon for the road - the sky
  (`UI_SKY`) over the whole dial, the ground (`UI_GROUND`) under the horizon,
  which turns with the bank (the right side low: anticlockwise) and drops as
  the nose rises; the pitch ladder every 5° (tens numbered), the fixed bank
  scale (10 20 30 45 60) with a pointer that turns, the car's symbol fixed in
  the middle; SLOPE in % with UP/DOWN and degrees, BANK in degrees with the
  side that is low ("--" while unknown; the dial dims). `range` (20) is the
  slope at the dial's edge. Drawn in one draw callback into a state block
  from `lv_mem_alloc` (the views live in a vector that moves): about 2.3 KB of
  LVGL heap on the round board, `screenRoom` 3 KB on both. Readouts over the
  ground on the round board, in side columns on the cluster
  (`horizon_screen`).
- **The CVT's manual gate** (screens; `manualGear()`, `shiftArrows()` in each
  UIBuilder): with the lever reading 'M', a gear readout shows
  `GEAR_MANUAL` (M1-M6) where the bus has it, else the gear in use as before;
  the dash's gear box (round: chevrons inside it, the digit moved aside;
  cluster: beside the hero figure) shows the shifts the gearbox will take
  (`SHIFT_UP_OK`, `SHIFT_DOWN_OK`), and the cluster's CVT and gear cards show
  them in their corner badge ("M" when the arrows are not on the bus; in D
  the virtual step 1-4 alone - it read "M4" in D until 2026-12-19). The
  reverse switch still wins; a screen rule's gear reads the manual gear too
  (`gear_manual_gate`).
- **The CVT screen** (screens, `cvt`; `cvtBuild`/`cvtUpdate` in the shared
  DriveViews, `cvtState()` in each UIBuilder; studio type "CVT - gear, ratio
  and converter"): the lever's letter with the step beside it (the virtual
  1-4 in D - 6 is the neutral idle control, never a step - M1-M6 in the
  manual gate with the shifts allowed), the mode (AUTO, MANUAL, NEUTRAL IDLE),
  the pulley ratio on a bar from LOW (3.6) to OD (0.55), the torque converter
  as OPEN / SLIP / LOCK with its slip (`TC_SLIP`), the CVT fluid amber from 110
  and red from 120 °C. Labels and a bar; on the round board kept above y 182,
  clear of a lamp strip held up. `screenRoom` 4 KB (`cvt_screen`).
- **Screens that come up by themselves** (screens, shared `AutoScreen.*`;
  studio: "Show this screen by itself" on every screen): `show_when`, a list
  of conditions that must all hold - `{"gear":"R"}` (`"op":"!="` for "is
  not"; the reverse switch, the lever's letter and the gear number all count)
  or `{"metric_id","op","value"}` (> < >= <= == !=, == on whole numbers); a
  value the display has not got, or has gone stale, holds nothing. Only
  conditions coming to hold change the screen; when they stop, back to the
  screen before after `back_after_s` (10), or at once when one of
  `back_now_when` holds. A swipe keeps the driver's screen; a screen chosen by
  hand is never taken away; a rule coming to hold takes over from another, and
  when its wait ends a rule still holding gets its screen back before the
  driver's. A rule with a condition that will not read is left out whole,
  with a warning. The shipped parking screen: gear R, back 10 s after or at
  once above 15 km/h (`auto_screen_reverse`, `auto_screen_conditions`,
  `auto_screen_none`). studio_tests.js checks the editor's keys, default,
  operators and gears against AutoScreen.cpp. `"swipe": false` (studio:
  "Only by itself") leaves a screen out of the swipe order and the page
  dots: only its rule brings it up; the display starts on the first screen
  of the order; one with no rule that reads stays in it, with a warning
  (`rule_only_screens`).
- **The shipped layouts** (`screens/*/layouts/`, uploaded with the studio's
  "Upload to the display"; built by one script, `scripts/make_layouts.py`;
  each board's `layouts/README.md`): for this car only -
  no boost, oil temperature or oil pressure; the knock lamp on the fine knock
  correction (0x2002: the ECU does not answer the coarse 0x2001 the lamp
  watches by default, so it never lit). The owner's car has three displays at
  once (2026-12-18/19): the two round ones in the driver's sight carry every
  alert, the rectangle on the centre console is out of it. Regular round
  (`daily.json`), the car's own health: the dash at home; coolant (the big
  gauge), vitals, fuel, the CVT, engine, trip to swipe; by itself only for the
  car's condition - the coolant gauge at 103 °C (3 s), the CVT at 110 (5 s),
  misfires by cylinder on a single one, at once (the ECU's counter off 0; "the
  missfires screen should pip on even a singular event", 2026-12-23; the display
  adds the counter's rises up, `"count"`: the drive's total; 20 s at most,
  `"max_s"`), the engine figures on knock, fuel at 12 %, the
  vitals at 12.8 V above 1500 rpm, the computers when one goes silent - and the
  car in R, P or with a door open; the only cards. Race round (`race.json`), the road and the driving: the RPM
  tach at home; by itself the G-meter on 0.45 g across or braking, the timers
  at a launch (throttle 60 % under 10 km/h), the attitude on a 10 % slope
  (3 s), the race dash in the manual gate; only SHIFT and OVER-REV light,
  never a card. Rectangle (`race.json`, 19 pages: `MAX_DOTS` 24): the rest of
  the information, the five about the car's health after the car info, which
  comes by itself in P, never a card; its `daily.json` (a rectangle on its
  own) has the regular round's rules and the attitude and manual gate. Every
  threshold is from the car's drives (Dec 2 and Dec 4,
  `master/tools/drive_stats.py`): everyday driving stays under 0.45 g across, 0.25 g
  braking, 0.30 g speeding up and a 10 % slope held 3 s; coolant tops at 96,
  the charging voltage at 14.0-14.5 V but 12.9-13.4 V in the first minute's
  idle (CHARGING waits for 12.6 V, 20 s); the pedal reading stops at 44 % (a
  launch is judged on the throttle, 78 % wide open); fine knock is what the
  ECU has learned - on Dec 2 it went on showing -3.0° for 73 s at the lights,
  the one real pull was -5 to -6.75° at 1500 rpm under load - so the knock
  rule and lamp want 4° for 3.2 s (three readings: "SSM2 one address at a
  time" above), the screen above 1000 rpm only (`knockAlert` in ui_tests.cpp;
  at 500 ms and -3° it came up 7 times on that drive, now once, by
  `drive_stats.py --layout`). `layout_daily` and `layout_race`
  drive every rule on both boards, the everyday cases that must bring up
  nothing included; `layout_tour_daily` and `layout_tour_race` draw every
  screen of each while cruising (`tour_*.png` in the run's renders). LVGL
  heap, round: regular 47.8, race 39.7 of 56 KB (the regular round's dash
  has no shift light: `"shift_light": false` saves 0.8 KB).
- **The car's health, in five pages** (screens, shared `CarBook.*` and
  `HealthViews.*`, 2026-12-24; types `engine_map`, `battery`, `fuel_test`,
  `inspection`, `computers`; scenarios `engine_map`, `battery_page`,
  `fuel_test_page`, `inspection_page`, `silent_computer`, `silent_card`,
  `car_book_file`, `health_pages`, `frames_health`): what takes more than the
  reading of the moment, worked out and remembered on the display - the law
  above. `Book` works out only what the layout has a page for (`want()`), four
  times a second; the map, the tanks and the silent computers are kept in
  `/carbook.bin` (a check sum, written beside and renamed; at a stop, or after
  5 minutes without one: a write holds the picture 0.1 s). A new field goes to
  the end of `Kept`: a shorter file is an older one. `/api/book`, POST
  `/api/book/clear`; the studio's Device tab.
  A page is one LVGL object (680 bytes) with a draw callback. `paint()`
  describes it as parts, and the same description draws them and says which
  would look different now; what it shows is taken in `look()` alone - a tap's
  change of layer too, or half a frame shows the old one.
  - *Engine map*: the ECU's learned fuel correction (`SSM_AF_LEARN`), the most
    timing pulled and the misfires (counters' rises), 5 bands of revs by 6 of
    torque, each event where the engine was half a second before it was read.
  - *Fuel test*: a fill-up is the level settled 90 s and 12 % up in a start's
    first ten minutes (his swings by 8 % with the road). A tank's correction is
    the mean of idling, light load and pulling (his: -11.5 to -6 %), so that one
    in traffic compares with one on the motorway.
  - *Battery*: SSM2 0x271 (current), 0x273 (temperature), 0x272 (the
    alternator's mode); the voltage where no current is read.
  - *Inspection*: PID 01's bytes B, C and D as one number, `SELF_TESTS`
    0x0501, as the car sends them; `SelfTests.h` names the bits. His car has
    eight tests: 0x07E921 on Dec 2, 0x07E901 on Dec 4 - the catalyst's open.
  - *Computers*: each known by values only it broadcasts, never by one the
    master asks for - the ECU answers 3 s longer than it broadcasts. At key-off
    the engine's, the gearbox's and the steering sensor's frames stop within
    60 ms of each other, those of the brakes, the dash, the body and the
    handbrake 26 to 42 s later: so `"ignition"` on the first three, and all of
    those stopping together are the ignition, not silence. The master repeats a
    last value for `metric_ttl_ms` (his: 10 s): named 13 s after its last word.
    Nobody named in 35 minutes of recordings with two key-offs.
  - The display's own values for rules, lamps and gauges, never on the air:
    0xE001 (computers silent now), 0xE002 (self-tests left); in the studio's
    lists only (`LOCAL` in known_catalogue.py). The `silent` lamp's card names
    the computer, and what was silent once it talks again.
- **Backlight** (screens): `global.brightness_day` and `brightness_night`, in
  percent, held to 2-100 (never quite off: the screen is how its settings are
  reached); defaults 100 and 27 (round) / 31 (cluster), the old fixed 70 and
  80 of 255 (`BRIGHTNESS_*_PCT` in HardwareConfig.h,
  `ConfigManager::backlightLevel`). The studio's sliders show a level on the
  display as they move (POST `/api/backlight`, not stored; `backlight_levels`).

## Open items

- The car's health in five pages and the Home Assistant node (2026-12-24):
  harness, builds, a real Home Assistant, and the pages with his recorded drives
  (`replay_values`). On the car: the battery's three SSM2 values (never read
  yet: do they answer, and is charging positive?), that a write of the book at
  a stop shows nowhere, a fill-up; at home: the range, the radio on two
  networks, how long a drive takes to come over.
- Master audit (2026-12-23: the drive log, lost SSM2 answers, `FlashWrite`,
  `ageAt`, 400 fields again, "Scan all ECUs" crashing with a computer
  added by hand below 0x700): harness, builds and QEMU with the car's drive of
  Dec 4 replayed. On the car: a drive's log should have ten rows a second and no
  hole; the Bus tab's missed frames (a black box of the first drive says how many
  erases are left and what they cost: 27,339 frames in 892 s on Dec 4, some
  20,000 of them the drive log's); SSM2 answers unanswered (257 of 2,918 then).
  The second round of the same day (block reads, the settings' backup, the
  portal's server, several PIDs after a lost answer): harness, --asan, random
  runs and QEMU. On the car, after a minute standing with the engine running:
  does the Signals tab's SSM2 line say "blocks of 6 addresses", and the OBD-II
  one "6 PIDs a request"? His ECU's answer to either is in no recording.
- The code itself, faster (2026-12-24, master and both screens: "The hot paths",
  "Drawing on the screens"): harness, builds, QEMU with the car's drive, and every
  page of every layout compared with a full redraw. Emulated chips: on the car,
  `/api/live` `learn_load`, and whether the round screens' pages slide smoothly.
- Master power-on settle wait (`start_delay_s`, 10 s default): flashed
  2026-09-26.
- The check-engine-light work (`master/P1718_DIAGNOSIS.md`): receive-error
  guard (`rx_guard`, `rx_guard_rec`, `rx_guard_errs`; also latches on bus-off
  when `guard` is off), P2CAN wait (`obd_p2can`), request budget
  (`req_max_hz`, off by default), TX recessive hold (`tx_hold`),
  physical-addressing latch and the evidence log (portal Bus tab) are
  built and tested in the harness (`tcm_p1718` and the scenarios after it)
  and was flashed 2026-09-26 - which made the MIL come sooner, because of the
  listen-only erratum above (fixed since, with the P2CAN pacing now counted
  from the real send time; see the top of P1718_DIAGNOSIS.md; not yet
  flashed). The simulator has a TCM that sets P1718 and an ECM that goes
  bus-off. The switch to listen-only is never throttled; only the switch back
  to normal is.
- Master flashed 2026-09-30 with main 0e3d754 (gear lever teaching, #4 and
  #5, and the listen-only TEC pin). The evidence log of the drive before it,
  with `tx_passive` on, had 47 bus-offs in 155 s while polling: the master's
  own frames fail (TEC 220 is bus-off after five transmit errors), with no
  MIL. Suspect the master's transmit path - the transceiver board's own 120
  ohm terminator (CANH-CANL ~40 ohm instead of ~60), its RS pin, its ground
  to OBD pin 5, the supply - and confirm with the portal's "What the errors
  are" before changing firmware for it. Measured in the simulator 2026-11-13,
  nothing changed: with TEC held at 220 and topped up below 170, 5 % of our
  own frames failing is 1 bus-off in 10 minutes, 10 % is 113 (the car's rate)
  and 20 % is 1132; held at 184 / 168 it is 0, 43 and 931, still never
  error-active. The figures and the choices are at the top of
  P1718_DIAGNOSIS.md - the owner's decision.
- Master flashed again 2026-09-30 evening (branch portal-teach-turns-hazard:
  the portal's time-limited requests and idle-connection fix, the indicators'
  teach run, the lever field and tolerant lever reading, lamp repeats). The
  car's lever is saved as 8 bits of 0x253 ([9,28,29,48,49,51,52,54], taught
  that morning); its own field is bits 28-29 (P 3, R 2, N 1, D 0). It showed
  R instead of D above a certain speed (2026-11-14): the master now reads it
  from those two bits by itself (`lever_own_field`), not yet flashed.
- Round screen flashed 2026-09-30 evening from the same branch (lamps, dash,
  lever letters, hazard arrows): layout and file area byte-identical after,
  boot log clean. Its esptool needs `--before usb_reset` (native USB), and a
  plain upload writes boot_app0 at 0xE000, inside its nvs range - harmless,
  that sector already holds boot_app0.
- Cluster flashed 2026-09-30 evening from the same branch (lamps, dash,
  redesign, lever letters, hazard arrows): file area byte-identical after,
  colour and touch calibration loaded, boot log clean. Same `usb_reset` and
  boot_app0-at-0xE000 notes as the round screen. Not yet seen on the car:
  the lamps, the dash screen, and whether the Arduino_GFX driver cured the
  panel speckle.
- Communication review (2026-11-13: "Asking the car" and the poll order
  above): harness only. On the car: the Signals tab's "answers in ... ms" and
  "came late" (not 0: raise `obd_p2can`); whether the gauges fed by OBD-II -
  road speed above all, and the timers and G-meter that use it - are livelier
  (`obd_order` 1 puts the old order back); and what the code reader says about
  the transmission computer.
- Settings review (2026-11-14, the newest fixture): the owner has a corrected
  file (lever as bits 28-29, the wrong learned matches rejected, the values
  they stood for read with the SSM2 request, the two logged SSM2 values this
  ECU does not offer - Front O2 #1, Knock correction - replaced by A/F 1
  lambda and Knock corr fine). Left for the owner: both front doors on one bit
  (0x431 bit 40), SSM2 at 5 Hz against a 10 Hz log. A file of 2026-11-17
  (config5, upload pending) also moves "Brake" to 0x333 byte 2 (it overlapped
  the speed's high byte) and sets the speed to Subaru's 0.05625 km/h per bit
  (the learned -0.5 offset was OBD's whole km/h): this car's 0x333 is laid out
  like the 2017 Forester's 0x0D1 (speed bytes 0-1, brake byte 2, a flag in
  byte 3). Of this car's signal IDs only 0x002 (steering, same layout) also
  exists on the Forester - its other addresses do not carry over. The same
  for a 2012 Impreza (CANdid, 2026-11-17): its 26 identifiers are the
  newer set (0x0D0-0x0D4, 0x140-0x15A, 0x280-0x282, 0x360-0x378, 0x660) and
  only 0x002 is shared. Its annotated lock-to-lock capture confirms this
  car's mapping of 0x002: bytes 0-1 big-endian signed, 0.1 degree, left
  positive (about +-550 at full lock); byte 2 constant, byte 3 a rolling
  counter, byte 4 the sum of bytes 0-3 - nothing else in the frame. No public
  data for the 2010-2014 Legacy/Outback was found (open-can-db has the
  2005-2009 one only). The learner rules above are harness only; on the
  car, the serial log's "no longer agrees with the ECU" lines say what a
  re-check turned down.
- RAM (2026-11-16): harness, build and QEMU (`master/test_qemu/README.md`:
  before and after side by side, a 70-identifier bus, a 10 minute soak, the
  tables read from the other core - no crash, no inconsistency). On the car: the boot line
  `learner started: N fields x 20 values ... (X KB, Y KB left)` (N should be
  higher than before), `/api/live` `heap_min` after a drive with the portal
  used and settings saved (how much of the 95 KB reserve is never touched),
  and `stacks` - the figures a smaller `HEAP_RESERVE` or smaller stacks would
  have to rest on. Not done, for want of those: the stacks, the reserve, the
  live page's JSON document (estimated at 20-30 KB for a moment, every second
  the portal is open - not measured).
- Learner, found by replaying a real 2017 Forester's traffic in QEMU
  (2026-11-17, `master/test_qemu/README.md`): engine speed learned as 12 bits
  of a 14-bit field because the drive stayed under 4,096 rpm, and road speed
  taken from one wheel. Fixed (2026-12-20) for the generic and the Subaru
  fork (`learnRefined` above: `learn_full_width`, `learn_car_speed`); the
  owner's car learns as before - its engine speed is 16 bits wide and was
  never affected. (The field table filling within seconds is fixed for every
  fork: `learn_late_field`.) Not run on the Forester's replay again: QEMU.
- Codes, oil change, G-meter, drive log and timers (above): harness only. On
  the car: whether the TCM answers 0x7E1 (or only 0x7DF) and lists P1718 under
  service 03 at all; that the SSM2 odometer matches the cluster; which frame
  carries the VDC unit's G and yaw (teach it); and how many CAN frames each
  4 KB log write costs (Bus tab misses while logging).

More detail: `master/BRINGUP.md`, `master/MASTER_NODE_BLUEPRINT.md`, each
screen's README, and each `test_host/README.md`.
