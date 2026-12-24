# Display test harness

Runs the display's **real UI code** — `src/ui` (UIBuilder, Telltales),
`src/telemetry/TelemetryStore.cpp` and `src/config/ConfigManager.cpp` — on the
PC, on the real LVGL from `.pio/libdeps`, drawing into a framebuffer, with a
simulated master broadcasting telemetry. Identical in both display projects.

```
python test_host/run.py                   # build + every scenario (a few seconds)
python test_host/run.py lamp_seatbelt     # just these
python test_host/run.py lamp_mil_once -v  # one scenario with the full firmware log
```

Needs `g++` (WinLibs GCC: `winget install BrechtSanders.WinLibs.POSIX.UCRT`) and
one `pio run` beforehand (for LVGL and ArduinoJson). Screenshots of every screen,
the dash, the lamp strip and the alert cards land in `test_host/shots/`.
Debug a crash with `gdb --args test_host/build/ui.exe <scenario>`.

| Part | What it is |
| --- | --- |
| `mocks/` | Arduino (String, millis), LittleFS in memory with short-write and no-overwrite-rename faults, WebServer (handlers called directly), Wi-Fi, the HAL singletons |
| `host/lvgl_host.cpp` | Framebuffer display, PNG writer, the simulated master, virtual time |
| `host/lv_budget.cpp` | What the LVGL heap would hold **on the ESP32** — see below |
| `tests/ui_tests.cpp` | The scenarios |
| `studio_tests.js` | The Gauge Studio page (`data/www/index.html`) against this firmware, in Node: every setting of the layout's global, network, watchdog and warnings blocks one row of the page's `SETTINGS`, with the firmware's default; every key the screen editor writes read by `UIBuilder.cpp` where that screen type is built, and its number defaults the firmware's; the page's shared script the same on both boards. Run with every scenario as `studio_page`, or alone: `python test_host/run.py studio_page` |

## Drawing: the same picture for less

`src/ui/FastDraw.*` leaves out of a frame what cannot show in it, and
`UIBuilder` and `DriveViews` set only what has changed. What must hold is that
every picture is the one a full redraw would have made. The harness checks it:

- `host::frame()` runs one frame, `host::drawn` counts the pixels it redrew,
  and with `host::compare` on, each frame is followed by a full redraw into a
  second buffer; `host::leftover` says where the two differ.
- `fast_draw_same_picture` does so for every kind of thing on the screens,
  `text_only_what_changes` for a figure's changed digits, `gauge_steps` for
  what counts as a step, `num_text` for the number formatting against printf.
- `frames_shipped`, `frames_daily` and `frames_race` play a made-up drive over
  every page of the shipped layouts, compared the same way, with the pixels a
  frame redraws at most.
- `slide_cut_short`: a page change on top of a page change.

Allowed: up to 64 of 255 on a pixel of a sloping line's edge and two columns
of a letter that hangs over its label - LVGL draws those differently itself
when only a part of them is redrawn.

## The pages about the car's health

`src/ui/CarBook.*` works them out and `src/ui/HealthViews.*` draws them; the
scenarios are `engine_map`, `battery_page`, `fuel_test_page`,
`inspection_page`, `silent_computer`, `silent_card`, `car_book_file` (its file
cut short at every byte, damaged, older, on a full flash) and `health_pages`
(all five, every text within its room: `healthSays`). `frames_health` plays
random values over them, every frame compared with a full redraw.

A recorded drive goes through the display with `replay_values`:

```
VALUES=drive.txt[,next.txt...] python test_host/run.py replay_values
```

A line is `<ms> <metric id in hex> <value>`, or `-` for the value once the
master stops sending it; the car is off between two files. It prints when a
computer was called silent and what the pages say at the end, and draws them.
In `test_all.py` it has no file and does nothing.

## LVGL heap on the device

LVGL's heap is a fixed pool (`LV_MEM_SIZE` in `include/lv_conf.h`), and running
out of it is not an error LVGL reports: the next widget comes back null and the
display reboots. The PC build has 8-byte pointers, so its own heap figures
overstate the device's by about half. The harness therefore walks every live
LVGL object and adds up the blocks it owns using the **32-bit** struct sizes
(`host/lv_sizes.c`, compiled with `-m32`), rounded the way LVGL's TLSF allocator
rounds on the ESP32. `boot_all_screens` prints the estimate per screen and fails
when less than 8 KB would be left. The firmware also logs the real figure at
boot, and the studio's Device tab shows it.

What it cannot show: real touch, real panel timing, and the radio. Those need
the car.
