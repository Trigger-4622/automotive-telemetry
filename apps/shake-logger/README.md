# Shake Logger

An Android app for finding out how a car shakes and when: the phone, fixed to
the body, records every reading its sensors give; the master (the box on the
OBD port, `master/`) hands it what the car's own computers say on the CAN bus;
the app lays the two over each other on one clock and works out the vibration
order by order of the engine's turning.

It measures and compares. It never says that a figure is good or bad, and never
names a part.

## Installing

The APK is built by CI (the `shake-logger` artifact of a run, signed with a
throw-away key) or on a computer (below). Android 10 or later. On the phone:
open the file, allow this source once, Install. An APK signed with another key
does not install over this one: uninstall first, and export the sessions before.

On a Samsung, **Auto Blocker** refuses every app that is not from the Play Store or the
Galaxy Store: Settings > Security and privacy > Auto Blocker, off, install, and on again.

If the app stops by itself, a page says so and why (the version, the phone, the place in the
code); Share sends that text. Nothing is sent by itself, and what was recorded is kept.

## The box

The app works without it - then the engine's speed is estimated from the shake
and says so - but everything about gears, load and the engine's own unevenness
needs it. The box needs the firmware with the phone link (`shake-box` branch):

1. Its portal, Settings, **Phone link**: on, Save, Reboot. The pairing key that
   then stands there is for the app.
2. App, Settings, Box: the box's Wi-Fi name, its password, that key.

With an older firmware the app fetches the black box (its last 15 minutes) when
the recording ends: keep the ignition on until it says it has it.

Nothing is ever sent to the car: no request, no command. The app talks to the box.

## A session

1. The phone lies flat on bare metal - the driver's seat rail - with its top to
   the front, fixed so that nothing gives. The app checks that by five knocks
   beside it.
2. *Start a guided session* and choose what to record. The parked tests take
   about 15 minutes with a warm engine: noise floor, mount, three blips, a minute
   in each gear, the same with the air conditioning, a slow rise of the revs. The
   driving tests count by themselves whenever the road gives what they need.
   Nothing has to be touched while driving; the screen is dark and the voice says
   what counts.
3. *Free recording* takes a whole drive. A volume key, a headset's button or the
   box's marks what was felt; the app asks what it was once the car stands.
4. *Results*: idle by gear, over engine speed, the map of frequencies, each marker,
   the wheels, a drive report (warm-up, idle, corrections, starts, coasting), sound
   and the extra tests, each with how sure it is. *Compare* takes two sessions,
   before and after a repair.
5. *Export*: zip files of a size to choose, with everything raw in them.

*Open questions* keeps what is known so far and what to record next; the *diary*
the plugs, repairs, fuel and garage results with photos; *Sensors and
instruments* shows the sensors live. The demonstration (Sessions, bottom) is a
made-up car to look around with.

Every test, limit, window, signal and tyre size is in the settings and can be
changed; new tests can be added there. They are in each session as they were.

## What the figures are

`Orders.kt` has the rules, the export's README.txt the same in words. In short:
engine speed on a 10 ms grid is summed up to the crank's angle; each signal, less
its mean over two turns, is taken in windows in which the state held (3 s at idle,
1.5 s driving); the size of an order is `|2/N sum x exp(-j n angle)|`, the three
axes together; medians over the windows, with the range that holds 90 % of 1,000
redraws; "real" is at least three times the floor beside it.

## An export

Every zip opens on its own; README.txt in it explains each file. The car's
number is blanked in the export's copy of the recording, and every part is
searched for it again before it is handed over: an export that still held one is
refused. No position unless switched on, no Wi-Fi name, no key.

    pip install numpy matplotlib
    python tools/shake_report.py shake_20270102-0930_part1of3.zip      # the other parts lie beside it

works the main results out again from the raw files alone - none of the app's
code - says how far it is from what the app found, and draws them.

## Building it

JDK 21, Gradle 8.14 and the Android SDK (platform 36), no other
downloads than the libraries in `*/build.gradle.kts`:

    export ANDROID_HOME=...
    gradle :core:test                      # reading, clocks, orders, sessions, export
    gradle :app:testDebugUnitTest          # every screen drawn: both languages, ordinary and largest text
    SHAKE_SHOTS=/tmp/shots gradle :app:testDebugUnitTest      # ...and kept as pictures
    python tools/shake_report.py core/build/sample-export --check     # the test's export, worked out twice
    gradle :app:assembleRelease            # app/build/outputs/apk/release

`SHAKE_KEY=<keystore> SHAKE_KEY_PASS=<password>` (alias `shake`) signs it with a
key of one's own. Keep it: only the same key updates an installed app.
`SHAKE_REC=<folder>` has the core's tests also read real recordings of the
master (never in this repository: they hold the car's number) and compare them
with the figures known for them.

`core/` is plain Kotlin and knows nothing of Android: the format
(`CanRec.kt`), the clocks (`Sync.kt`), orders (`Orders.kt`), windows and results
(`Analyzer.kt`), the tests and settings (`TestList.kt`, `Config.kt`), sessions on
the flash (`Store.kt`), the export (`Export.kt`, `VinGuard.kt`), the box's
protocol (`Link.kt`; the other end is `master/src/PhoneLink.*`). `app/` is the
rest: the recording service, the box, the screens.

Against a box without a car: `python master/test_host/phone_live.py` on the
`shake-box` branch runs the firmware's own code on a computer; from an Android
emulator on it the address is 10.0.2.2, the key abcd2345.

## Not in it

Voice commands, measuring in a video (film it and measure on a computer), a
second phone at the same time, readings of an extra sensor on the box.
