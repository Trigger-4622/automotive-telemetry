# The master in Espressif's QEMU

The host harness (`../test_host`) runs the firmware's logic on the PC, one task
at a time, with a heap that never runs out. This runs the **real compiled
firmware** on an emulated ESP32-S3 instead: the real instruction set, both
cores, FreeRTOS, the real allocator and the real stacks. It is the only thing
here, short of the board, that can show a stack running low, a heap figure, or
two tasks on two cores sharing a table.

**It is a test build. Never flash it** - it has no radio and no CAN bus.

## What is real and what is not

| Real | Stood in for (`shim/qemu_shim.cpp`, put in by the linker) | Not there at all |
|---|---|---|
| Every source file in `../src`, same compiler flags | The frames the CAN controller would receive: a car of 25 identifiers (more with `--extra-ids`), four of them carrying values that step between levels, or a recorded drive (`--replay`) | The controller's error counters (its registers read 0: the listen-only pin and "errors let pass" report that they did not take) |
| All ten tasks, their stacks, the heap | An engine computer answering OBD-II service 01 for five PIDs with the same values | Wi-Fi, ESP-NOW on the air, the portal (QEMU has no radio; the portal's page handlers are not even linked) |
| The learner, the verifier, the census, the broadcaster's packing | ESP-NOW: a packet is counted and reported as sent | The radio's share of the heap, flash timing (QEMU's flash writes take no time) |
| The flash: LittleFS on the settings and logs partitions, every save, the drive log; with `--ota` the board's own partition table, the bootloader, otadata and its rollback | The clock: each boot's starts at 0, as the board's does (QEMU's runs on through a restart) | |

So the heap figures are **without Wi-Fi's share** (some 50-60 KB on the board,
plus 20 KB of its static RAM), and nothing about the bus's electrics or the
radio is shown.

Two things about QEMU (Espressif's 9.2.2) itself, found on 2026-11-17:

- **It reads flash two bytes off in quad (QIO) mode** - the firmware's own
  reads, not the boot loader's - so no file system could ever be read and
  every save failed. Dual (DIO) reads are right: the test build uses
  `board_build.flash_mode = dio` (the master's own build stays QIO).
- **QEMU itself now and then dies of a segmentation fault** in the first
  second or two of a boot: inside its generated code, on one of the two
  cores' threads (gdb), not in the firmware. In `--replay` runs it happened in
  three boots of a dozen; in boots of the `--ota` image, in one of six and
  three of eight (the same with the settle wait off - not the listen-only
  counter pinning), and in whole `--ota` runs in fourteen attempts of fifteen.
  `run.py` tries up to three times (five with `--ota`) and says so each time. With both cores on one
  thread (`-accel tcg,thread=single`) it did not happen, but the second core
  never came back after a software restart and the firmware waited for it
  for ever - so `--ota` cannot use that.

## Running it

QEMU is Espressif's fork (upstream QEMU has no ESP32). The release used here:
`qemu-xtensa-softmmu-esp_develop_9.2.2_20250817-x86_64-linux-gnu.tar.xz` from
Espressif's download server (`dl.espressif.com/github_assets/espressif/qemu/releases/download/esp-develop-9.2.2-20250817/`);
on Ubuntu it also needs `libslirp0`.

```bash
export QEMU_ESP32S3=/path/to/qemu/bin/qemu-system-xtensa
python master/test_qemu/run.py                       # 120 s, this car's 25 identifiers
python master/test_qemu/run.py --extra-ids 45        # a busier bus: 70 (census rows from the heap)
python master/test_qemu/run.py --seconds 600         # a soak
python master/test_qemu/run.py --readers             # + a task on the other core reading every table
                                                     #   as the portal's pages do, 50 times a second
python master/test_qemu/run.py --src ../other-checkout/master   # the same test on another version
python master/test_qemu/run.py --ota                 # the firmware update over Wi-Fi, twice, and a rollback
python master/test_qemu/run.py --psram               # the PSRAM build on a machine with 8 MB of octal PSRAM
python master/test_qemu/run.py --psram --blackbox    # + the black box kept at 60 s, the car standing from
                                                     #   150 s: held, then saved to the logs partition
```

It builds (`platformio.ini` here: the sources of `../src`, the shim beside
them), makes a 16 MB flash image, runs it and reads the serial log: booted
once with no panic or restart, every identifier in the census, frames still
arriving, values learned from the bus and verified against the ECU, the heap's
lowest point, each task's least stack left.

Not part of `scripts/test_all.py` or CI: it needs the QEMU download.

### A recorded car instead of the made-up one

```bash
python master/test_qemu/run.py --replay /path/to/candump.log [--settings settings.json] [--readers] [--seconds 450]
```

`--replay` takes a candump log (`(1672868911.675546) can0 140#04042803000411A0`),
puts it in the firmware image (`shim/replay.bin`, not committed: about 4 bytes
a frame - only the bytes that changed since that identifier's last frame - so
a 40-minute drive is 11.4 MB; the test build has a 12.5 MB app partition for
it) and plays it at its own pace, again from the top at its end.

`--settings` puts a settings file in the image (`shim/settings.json`, not
committed) and applies it right after the master has loaded its own, as the
portal's "Everything, as JSON" upload does: `fromJson(.., true)` and a save.

`--once` plays the drive once and then leaves the bus quiet, as with the car
switched off (on default settings the master then sleeps after 90 s, which
QEMU cannot do: end the run within a minute of the drive). `--flash IMAGE`
keeps the flash image in that file: a later run on it boots with the
settings, learned signals and drive logs the earlier one left - only its
bootloader and app are new - so two drives longer than one image holds run
one after the other, with a power cycle between them:

```bash
python master/test_qemu/run.py --replay drive1.log --once --readers --flash two.bin --seconds 1565
python master/test_qemu/run.py --replay drive2.log --once --readers --flash two.bin --seconds 2434
```

Once a minute the serial log shows the drive log's status (`[dlog ]`) and
every fresh value in the metric store, with how often each indicator changed
(`[mets ]`) - what the displays would be sent. The simulated ECU answers coolant, engine speed,
road speed and the accelerator pedal **from the frames just played**, read with
the layout of Subaru's 2005-2019 cars (engine speed and pedal in 0x140, road
speed in 0x0D1, coolant in 0x360), so the learner has to find real fields in
real traffic. A log of another make plays too, but its ECU answers nothing true.

**A black box of this car's holds its engine computer too** (`canrec.py`'s log
of one: the master's own requests on `tx0`, the answers on 0x7E8). Then the ECU
answers as it did in the drive: an OBD-II value or an SSM2 address with what it
last said to that question before this moment, the opening question with its own
identification, block reads and several PIDs a request as this ECU does
(refused, unanswered). With the settings of that day (`--settings`) the test is
the car's own drive, both ways.

Recordings used (not in this repository): Brooke Lampe and Weizhi Meng's
*can-log* / *can-train-and-test* dataset, CC BY 4.0, 2017 Subaru Forester,
`attack-free-1..4.log` - bitbucket.org/brooke-lampe/can-log, also at
data.dtu.dk (articles 24805509 and 24805533). And *CANdid* (University of
Adelaide, CC BY 4.0, doi.org/10.25909/29068553): vehicle 6, a 2012 Subaru
Impreza (automatic), `6_driving_CAN.log` - 40 minutes (2,374 s, 2,695,619
frames, 26 identifiers), town first and then a faster road up to 91 km/h -
and vehicle 3, another 2012 Impreza, `3_driving_CAN.log` - 25 minutes (1,506
s, 1,707,875 frames, 25 identifiers), in town, the engine off at four stops.
No recorded drive of a 2010-2014 Legacy or Outback (BM/BR, the owner's
generation) was found in public (2026-11-18): the one BR source, the SIMPLE
dataset's 2011 Outback, is oscilloscope samples of the bus, not a drive.

### Where the time goes

```bash
python master/test_qemu/run.py --psram --replay d.log --settings cfg.json --profile
python master/test_qemu/trace.py --replay d.log --settings cfg.json --task twai_rx --task broadcast
python master/test_qemu/trace.py ... --function decodeSignals --keep now.trace     # by source line
python master/test_qemu/trace.py --trace now.trace --function publishLocked        # the same run again
```

Two views, both of the PSRAM build:

- `--profile` looks 5,000 times a second at what each core is doing, for the
  whole run, and prints each task's share and the functions it was found in. It
  is QEMU's time, not the chip's: a lock, a register, a call into the ROM costs
  the emulator a hundred times what an addition does. Good for finding a task
  that never rests, or one that got ten times busier.
- `trace.py` writes down every instruction for 0.4 s and counts them, with the
  fetches from the flash a 16 KB code cache like the chip's would need, by
  task, function and source line. That is what the chip pays: 1.3 cycles an
  instruction, some 240 a fetch. It slows the clock QEMU sees meanwhile, so the
  firmware keeps up. Two runs of the same firmware differ by a few per cent -
  another moment of the drive, the learner's share by half - so compare what a
  CAN frame or a pass costs (`--task twai_rx` prints it a frame), or average the
  totals over several moments (`--at`).

Neither has Wi-Fi in it, nor what the data cache costs the learner's tables in
PSRAM.

### The settings upload

`--upload` (with `--settings FILE`) uploads that file from the loop task, where
the portal's handler runs, 45 s in (the learner sized, the car running), again
and again with less of the heap free each time - taken in 4 KB blocks first,
as the Wi-Fi's and the portal's are on the board: the way the portal takes it
now (written to the flash in the server's 1436-byte pieces, then
`MasterConfig::applyFile`) and the way it took it before (the body in memory:
the server's buffer and its String, the copy `arg("plain")` returns for the
parse, the parsed document, the save's). It also prints what the parsed file
and the save's document hold of the heap.

### The firmware update over Wi-Fi

`--ota` builds the test firmware with the board's own partition table
(`../partitions_16mb.csv`: app0, app1, the settings where they are on the
board, 8 MB of drive logs) and, from the loop task where the portal's upload
handler runs, hands this firmware's own image to `fwUpdateBegin / Write / End`
in the 1436-byte pieces Arduino's WebServer delivers, then restarts as
`/api/update` does. The rest is the real bootloader's: it boots the update on
trial; the update is kept after 30 s; a second update is made and crashes on
purpose 15 s in, before it is kept; the bootloader goes back to the kept one,
which reports the rollback. The settings and learned values must load the
same at every boot. The portal is not started (no radio) but marked as up, so
a firmware on trial can be kept.

## 2026-11-16: the RAM change (PR #11), before and after

Same simulated car, 150 s each.

| | Before (main 4e99beb) | After |
|---|---|---|
| Boots, panics, restarts | 1, 0, 0 | 1, 0, 0 |
| Identifiers in the census | 26 of 26 | 26 of 26 |
| Frames a second | 1007 | 1007 |
| Learned and verified | RPM, speed, throttle, load | the same four |
| Learner's tables | 170 fields, 213 bits | 197 fields, 246 bits |
| Heap left after them | 87 KB | 87 KB |
| Heap's lowest point (a save's document) | 52 KB | 56 KB |

With 70 identifiers: all in the census, two blocks of 16 rows taken from the
heap, 1908 frames a second, the same four values learned.

A 10 minute soak (about 600,000 frames): one boot, no panic, five values
learned and verified (the coolant once it had warmed far enough), heap's
lowest point 52 KB.

`--readers` on the 70-identifier bus, 240 s: 10,643 passes over the census
(in identifier order, with the flip counters), the metric store, the learner's
rows, the stacks and the event log from core 0 while the receive task filled
them on core 1 - no inconsistency.

Least stack left after the 150 s (bytes of size): twai_rx 3844/6144,
obd_poll 2392/4096, broadcast 3284/6144, housekeep 3288/4096,
busguard 2248/4096, loopTask 8828/12288, ssm2 3992/6144, codes 3320/6144,
learner 3364/6144, drivelog 5300/6144. Without the portal, saves that reach
the flash, SSM2 answers or trouble codes - the car's own `[stack]` line is the
figure to cut a stack by, not this one.

## 2026-11-17: a real Subaru's traffic

`attack-free-4.log`: a 2017 Forester, 208 s of driving, 336,011 frames
(1,614 a second), **54 identifiers**, frames of 1, 2, 4, 5, 7 and 8 bytes.
450 s of it (twice round), before and after the RAM change:

| | Before (main 4e99beb) | After |
|---|---|---|
| Boots, panics, restarts | 1, 0, 0 | 1, 0, 0 |
| Identifiers in the census | 55 of 55 | 55 of 55 (one block of 16 rows from the heap) |
| Frames a second | 1624 | 1623 |
| Engine speed | 0x140 bit 16, 12 bits - verified | the same |
| Road speed | 0x0D4 bit 48, 16 bits - verified | the same |
| Coolant | 0x360 byte 3 - verified | the same |
| Rejected by the verifier | 0 | 0 |
| Learner's tables | 170 fields, 213 bits | 197 fields, 247 bits |

With `--readers` (240 s): 10,740 passes over the tables from the other core,
no inconsistency.

What the real traffic showed that the made-up car did not:

- **The learner's field table is full two seconds after the bus comes up**
  ("field table full, evicting as it goes"): 54 identifiers make far more
  candidate fields than 170 or 197 slots. Every slot the RAM change frees is
  used.
- **A car of this generation has more than 48 identifiers** - the census takes
  one block from the heap (2 KB), as designed.
- **Engine speed was learned 12 bits wide; the car's field is 14** (the
  dataset's own table, from opendbc: `Engine_RPM : 16|14@1+`). The drive never
  goes above 2,541 rpm in any of the four recordings, so bits 12 and 13 never
  move and the 12- and 14-bit fields read the same; with the table full, which
  of the two is in it is chance. Above 4,095 rpm the 12-bit one starts again
  from 0. The re-check against the ECU (`learn_recheck_s`) would turn it down
  after four disagreements in a row - two minutes above 4,095 rpm, or never if
  the engine is only up there for moments. Older than the RAM change (both
  versions do it); not fixed here. The owner's car is not affected today: its
  engine speed is learned 16 bits wide.
- Road speed was taken from one wheel's speed (0x0D4), not the car's own
  figure (0x0D1): the two fit the ECU's whole km/h equally well. Right in a
  straight line, a little off in a corner.
- Both fixed on 2026-12-20 for the generic and the Subaru fork
  (`VehicleProfile::learnRefined`, the host harness's `learn_full_width` and
  `learn_car_speed` on a simulated car laid out like this one); the owner's
  fork learns as before. Not replayed in QEMU since.

## 2026-11-17: a 40-minute drive, and the firmware update

CANdid's 2012 Impreza drive (`6_driving_CAN.log`, above), 2,520 s of it - the
whole drive and the first minutes again - with `--readers`, side by side:

- **A**: PR #12 (drive logs on their own partition, the update over Wi-Fi)
  with the car's own settings (`--settings`, the file of 2026-11-17: sleep
  off, drive log on at 10 Hz with 15 values, `log_max_kb` 8000);
- **C**: main before it (16575b8), the same settings;
- **B**: PR #12 on default settings (sleep on, nothing learned yet).

| | C: before (main 16575b8) | A: PR #12 |
|---|---|---|
| Boots, panics, restarts | 1, 0, 0 | 1, 0, 0 |
| Identifiers in the census | 27 of 27 | 27 of 27 |
| Frames a second | 1157 | 1157 |
| OBD-II answers | 63,822 | 64,096 |
| Settings: applied as uploaded, saves | saved, 2 of 2 reached the flash | the same |
| **Drive log** | **stopped 33.6 minutes in: "log space full (log_max_kb 1200)"** - on the settings partition | recorded to the end, on its own partition |
| Learner's tables | 178 fields (142 KB) | 172 fields (137 KB): the logs partition's LittleFS keeps about 5 KB of buffers |
| Heap's lowest point | 48 KB | 48 KB |
| Least stack left | busguard 2064/4096 | busguard 2004/4096 |
| Tables read from the other core | 113,424 passes, no inconsistency | 114,187 passes, no inconsistency |

The car's learned signals sit on identifiers this Impreza does not have, so
with its settings nothing new was learned, as it should be: they cover the
values the ECU offers.

**B found a bug.** 17.5 minutes in, at 1,100 frames a second: "bus quiet for
90 s - sleeping". The sleep check read the clock first and the last frame's
time second; the receive task stamps frames on the other core, and a frame
stamped in between is newer than "now" - the difference wraps to 49 days.
Fixed (the frame's time first, as everything else reads it), and shown in
the host harness by `sleep_busy_bus_race`. The car's settings have sleep off.
In QEMU the sleep then crashed in `esp_now_deinit` (no Wi-Fi here) and the
master restarted, which is how it showed. On default settings again, with the
fix (B2): one boot for the whole 2,520 s, no sleep, 27 of 27 identifiers,
1,146 frames a second, the heap's lowest point 49 KB, least stack left
busguard 1980/4096, 117,641 passes over the tables from the other core with
no inconsistency.

What B2 learned from the Impreza on default settings: engine speed (0x140
from bit 16, all 14 bits) and the accelerator pedal, found and verified in
the first 34 s; the coolant (0x360 byte 3) found 13 minutes in, once it had
warmed far enough, and verified only 39.6 minutes in (1,390 agreeing, over
82-95 degrees). Nothing rejected. **Road speed was never learned** in the
whole drive, although 0x0D1 carries it (0-91 km/h, the faster road from
minute 26): the learner's field table was full 12 s in ("evicting as it
goes"), as on the Forester's bus, before speed's high byte had moved (at
14.4 km/h, 23.7 s in), and a field that followed nothing was the only kind
ever let go. Fixed since (`swapIn`, `learn_late_field`): fields that start
moving late take turns with candidates that match nothing. The same drive
with the fix, on default settings: engine speed and pedal verified by 35 s
as before, "take turns" from 136 s, road speed found at 188 s and verified
at 195 s (56 agreeing, 0 disagreeing, 26-47 km/h) - from 0x0D4's first
wheel's 16 bits, not 0x0D1, the one-wheel case above.

**The firmware update** (`--ota`) passed - in one attempt of fifteen with
this shim; the others ended in QEMU's own crash, most of them in the first
second of the boot right after the first update (from app1), several after
it had been booted on trial. So `--ota` shows the update working when QEMU
lasts, and is not a test to repeat often:

| Boot | Slot | What happened |
|---|---|---|
| 1 | app0 | refused while the car moved; at a stop, 621,520 bytes in 433 pieces, 3.5 s, checked, restart |
| 2 | app1 | "new, on trial"; kept after 30 s; a second update, checked, restart |
| 3 | app0 | "new, on trial"; crashes on purpose 15 s in, before it is kept |
| 4 | app1 | the bootloader went back: "the last update did not run properly - back on this firmware" |

The settings and the 4 learned (verified) signals loaded alike at boots 2-4,
and the drive logs mounted their own 8 MB partition every time. Not shown
here: how long the flash writes take on the board (QEMU's take no time),
the upload over the air, and what the writes cost the CAN receiver.

Two things this run showed about QEMU, not the firmware: its clock ran on
through a restart, so the first try kept a firmware on trial at once (the
trial is now timed from the boot - `fw_trial_late_clock` - and the shim
restarts the clock at every boot, as the board's does); and the
segmentation faults above.

## 2026-11-18: two drives, 65 minutes, a power cycle between them

The two 2012 Imprezas' drives one after the other on one flash image
(`--once --readers --flash`): vehicle 3's 25 minutes, the image kept, then
vehicle 6's 40 minutes - the same model, so what the first drive learned
must hold for the second. Twice: on default settings (D) and on the owner's
config7 (E: their settings of 2026-11-17 with the 2012 Impreza's signals
added where they had none, applied at the first boot).

| | D: default settings | E: the owner's config7 |
|---|---|---|
| Drive 1 (25 min) | engine speed (0x140, 14 bits), pedal, road speed (0x0D1, the car's own speed frame) and coolant (0x360) learned and verified: 264 / 37 / 166 / 68 comparisons, not one disagreeing; nothing rejected | config7 applied and saved (45 of 45 signals); its four Impreza wheel speeds (0x0D4) verified against the ECU's speed (145-147 agreeing, 0 disagreeing); the Impreza indicators (0x282 bits 44/45) changed 314 / 296 times with the car's; steering (0x002) and G (0x0D0) read sensibly |
| Drive 2 (40 min) | booted with drive 1's signals and kept them: nothing new needed, none re-checked away, nothing rejected | booted with what drive 1 saved (40 signals: config7's five rejected rows became exclusions, as designed); wheel speeds 48.8 / 48.7 / 47.7 / 48.6 km/h at a road speed of 48; indicators 606 / 656 changes |
| Boots, panics | one boot each drive, none | one boot each drive, none |
| Heap, lowest | 47 KB, then 80 KB | 36 KB (config7 applied and saved four times), then 78 KB |
| Least stack left | busguard 1980 of 4096 | busguard 2012 of 4096 |
| Drive log | - | 908 KB, then 1372 KB: the first drive deleted to make room on the test's 1.9 MB partition, oldest first, as it should |

One FAIL in each second drive was the test's, not the master's: the reader
task checked the evidence log's entries in order of uptime, and a log kept
across a restart holds two boots, each starting at 0 - fixed (a boot entry
starts the order again).

What it showed about the master: at the four stops where the recorded car
stood with its engine off, the learned engine speed read 8.5 rpm and the
learned road speed -0.85 km/h. A learned field is a straight-line fit to the
ECU's answers, and its intercept is the fit's, not a real offset: OBD-II
speed comes in whole km/h, so the fit leans on it. A display would show
about -1 km/h standing still (the owner's car's learned speed had -0.5).
Not fixed here.

## 2026-11-18: the settings upload, and a save that wrote what it had not measured

The owner's settings file of 2026-11-17 (45 signals, 36 KB as the page
downloads it, 25 KB as the master writes it) would not save from the portal:
"Save failed". `--settings can-master-config7.json --upload` (the file is the
owner's, not in the repository), 200 s:

| Free heap (largest block) | Now: to the flash, `applyFile` | Before: the body in memory |
|---|---|---|
| 80 KB (69) | saved | NOT saved: the body's String did not fit |
| 72 KB (44) | saved | NOT saved: the body's String did not fit |
| 64 KB (44) | saved | NOT saved: the body's String did not fit |
| 56 KB (44) | saved | NOT saved: the body's String did not fit |
| 48 KB (37) | saved | NOT saved: the body's String did not fit |
| 40 KB (30) | NOT saved: out of memory reading it - nothing changed | NOT saved: no block of 36 KB for the body |
| 32 to 16 KB | NOT saved, the same, nothing changed | NOT saved, the same |

Before, the file could not be saved at any heap the master has: the server
needs two blocks of 36 KB at once just to keep the request's body (its
buffer, and the String made from it), before the 38 KB the parsed file takes.
QEMU has no Wi-Fi, so 83 KB was free here; on the board the AP and the
phone's connection take their share of that. Now the parsed file (38 KB) is
the peak, and it is let go before the save builds its document (35 KB): from
48 KB free, in pieces of any size the heap has.

The first runs also showed two saves failing with "wrote 25632 of 25647
bytes - keeping the previous settings", one of them an ordinary save with no
upload near it, each just after the learner had turned some of the file's
signals into exclusions. ArduinoJson 7 takes a `const char` array for a
string literal and keeps only its address, and in `MasterConfig::toJson()`
(a const method) every name, the Wi-Fi name and password, the VIN and the
ECU's IDs are const arrays: the document went on reading the signal table
after the lock was let go, and the learner had renamed and moved it by the
time the save measured and wrote it. The length check caught these two; a
change of the same length would have been written. Every string now goes in
as `const char *`, which ArduinoJson copies (`config_doc_snapshot` in the
harness; the save's document is 2.8 KB larger for it). After the fix: no
short write, 15 saves, all reached the flash. (The test's first version ran
the uploads in a task of its own, beside the master's own saves, which never
happens on the board - both run in the loop task - and its figures were
lower; it runs from the loop task now.)

## 2026-11-29: PSRAM (PR #29)

`--psram` builds the master for octal PSRAM, as the board's build now is
(`memory_type = qio_opi`; the test build's is `dio_opi`, for QEMU's flash
reads), and gives the machine 8 MB of it (`-m 8M -global
ssi_psram.is_octal=true`). With `-m 8M` alone the S3 finds no octal PSRAM -
"PSRAM ID read error ... Bailing out" - and the master runs on without it,
which is what a module without PSRAM does.

300 s, this car's 25 identifiers:

| | With PSRAM | Without |
|---|---|---|
| Boots, panics, restarts | 1, 0, 0 | 1, 0, 0 |
| PSRAM at boot | 8191 KB | none |
| Learner's tables | 400 fields, 400 bits: 319 KB in PSRAM | 169 fields, 222 bits: 141 KB internal |
| Learned and verified | engine speed, road speed, throttle, load, coolant | the same five |
| Agreements, disagreements | 30 to 447 each, 0 | 30 to 449 each, 0 |
| Rejected by the verifier | 0 | 0 |
| Internal heap at the end, lowest | 225 KB, 217 KB | 80 KB, 44 KB |
| Least stack left | busguard 2216 of 4096 | busguard 1908 of 4096 |

Every verification spanned 30 s or more (`VERIFY_SPAN_MS`; the coolant 31).
The lowest point without PSRAM is a save's document, now with five learned
signals in it. An earlier 600 s run, before this PR's learner fixes: internal
heap at the end 228 KB (lowest 223) with PSRAM, 83 (lowest 51) without.

**The test's car had stopped teaching anything.** Since 2026-11-28 the
learner proposes a field for a value only once the field has shown twelve
different raw values (`MIN_DISTINCT_RAW`). This car's engine speed, road
speed and pedal stepped between eight levels each, so the check "values
learned from the bus" found nothing, with PSRAM or without, and on main.
Only the coolant, which warms a degree every 3 s, still got through (0x451,
verified over 31 s). The car steps through sixteen levels now.

## 2026-11-30: every value at once, and the black box (PR #29)

With PSRAM the learner looks for 128 values and 48 switches at a time (20
and 12 without), and the black box keeps the bus's last minutes in PSRAM.
`--blackbox` (with `--psram`) presses "Keep" at 60 s and brings the car to a
stop at 150 s, so the held black box is saved through the real LittleFS
onto the logs partition.

| | 8 MB PSRAM, 300 s | No PSRAM, 300 s | `--psram --blackbox`, 240 s |
|---|---|---|---|
| Boots, panics, restarts | 1, 0, 0 | 1, 0, 0 | 1, 0, 0 |
| Learner's tables | 400 fields x 128 values, 400 bits x 48 switches: 1830 KB in PSRAM | 172 fields, 226 bits (x 20, 12): 147 KB internal | as with PSRAM |
| Black box | 5328 KB in PSRAM | none | kept at 60 s, held at 120 s with 597 KB, saved (601 KB) at 162 s |
| Frames a second | 1015 | 1014 | 1018 |
| Learned and verified | engine speed, road speed, throttle, load, coolant | the same five | the first four: the coolant was found at 220 s and needs 30 s more |
| Disagreements, rejections | 0, 0 | 0, 0 | 0, 0 |
| Internal heap at the end, lowest | 210 KB, 202 KB | 77 KB, 41 KB | 210 KB, 202 KB |
| Least stack left | busguard 2216 of 4096 | busguard 1988 of 4096 | busguard 2208 of 4096 |
| The recorder's stack left | 3816 of 6144 | 3240 of 4096 | 3328 of 6144, after the save |

The recorder's task saves the black box through LittleFS, which took
another 480 bytes of its stack (3808 left before the save, 3328 after): with
the 4 KB it had, that would have been about 1.3 KB. It has 6 KB now when
there is a black box, and is in the `[stack]` list (it never was).

The test car's 0x232 carries the pedal in byte 0 (x 2.55) and byte 1
(x 2.0), so the 8-bit field and the 16-bit big-endian one over both bytes
fit it equally well: one run learned load from one, another from the other,
each verified with no disagreement.
