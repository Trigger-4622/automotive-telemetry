# Any car with CAN OBD-II

The root of the tree: firmware `pio run -d master -e generic` (`VEH_GENERIC`
in `master/src/Vehicle.cpp`). For any car whose OBD-II port speaks CAN (ISO
15765-4) - every car sold in the US from 2008 and in the EU from about 2004
(petrol) / 2007 (diesel), many earlier - and, with an ELM327-type chip added,
the K-line and J1850 cars before them (below).

## Wiring

The master (ESP32-S3) and a CAN transceiver (SN65HVD230, or an Adafruit CAN
Pal) on the OBD port: CAN-H to pin 6, CAN-L to pin 14, ground to pin 5 (signal
ground) and the supply from pin 16 (+12 V, always live) through a 12 V to 5 V
converter. The transceiver's own 120 ohm terminator must be off: the car's bus
is already terminated. `master/BRINGUP.md` has the rest.

## What it finds by itself

Nothing about the car is built in. On the first drive the master:

- **finds the bus's bitrate** by listening - 500, 250, 125 or 1000 kbit/s,
  with its transmitter off until frames come in clean - and remembers it
  (`bitrate_kbps` 0 = Auto);
- **finds how the car answers OBD-II**: 11-bit identifiers (0x7DF, 0x7E0 ->
  0x7E8) or 29-bit ones (0x18DB33F1, 0x18DA10F1 -> 0x18DAF110)
  (`obd_id_bits` 0 = Auto);
- **reads the VIN** (service 09) and names the make from it (the portal's
  header); a Subaru by its VIN is also asked SSM2 (see `../subaru/`);
- **reads which PIDs the engine computer supports** and polls them, the
  most overdue for its own period first - speed, RPM, coolant, intake air,
  load, throttle, MAF/MAP, timing, fuel trims, O2 and wideband sensors, fuel
  level and rate, oil temperature, the module voltage, the odometer (PID A6)
  where the car has them;
- **learns** which of the car's own broadcast frames carry the same values
  (Signals tab), and from then on reads them off the bus instead of asking -
  a field at its full width (a 14-bit engine speed is not taken as its 12
  lowest bits because the drive stayed under 4,096 rpm), the car's own speed
  over one wheel's, speed and engine speed 0 when their field is (the rules
  from the newer Subarus' recorded drives, `learnRefined`);
- **reads trouble codes** (services 03/07/0A) from the engine and gearbox,
  and from every other computer its scan finds ("The car's computers").

Teach by doing (Signals tab) maps what OBD-II does not give - the lever, the
doors, the indicators, the steering, the G sensors - from the car's own
frames. Where someone has mapped the car already (opendbc and others publish
DBC files for hundreds of cars), `master/tools/dbc_to_config.py` turns the
map into the master's signals - see `../README.md`, "A car whose CAN map is
published".

## Its screens

[`layouts/round.json`](layouts/round.json) (the 1.28" round board) and
[`layouts/cluster.json`](layouts/cluster.json) (the 4.3" rectangle), built by
`scripts/make_layouts.py`: standard OBD-II values only - the dash, coolant,
vitals (coolant, oil, battery, intake air), engine (load, timing, fuel trims),
air (throttle, MAP, MAF, boost), fuel and trip (level, rate, odometer, oil
change due, codes), the timers, the inspection check (the car's self-tests),
and on the rectangle the engine map (by load in %) and the fuel test. By
themselves: the coolant at 105 C (held 3 s), the fuel at 10 %, the battery not
charging (round). No redline or shift
light: a car type's fork, or the Gauge Studio, sets those. Upload with the
studio's Device tab, "Upload to the display". The screens' tests
(`layout_generic`, `layout_tour_generic`) boot them on both boards and draw
every screen (`tour_generic_*.png`).

## A car whose OBD port says nothing until asked

Many newer cars (much of the VW group, BMW, Mercedes, Stellantis) have a
gateway between the OBD port and the car's own buses: the port carries
nothing until a scan tool asks. The master never transmits on a quiet bus,
so on such a car it needs another way to know the car is on - Settings >
Advanced > Requests, "Ask an OBD port that says nothing":

- **While the supply says the engine runs** (`obd_wake` 1): wire OBD pin 16
  (+12 V) through a divider - 47k over 10k, ratio 5.7 - to a free ADC1 GPIO
  (1, 2, 7-10) and set it as "Supply voltage on GPIO". At 13.2 V or more for
  2 s (the alternator charging) the master asks; 10 s after the supply falls
  it stops, sleeps, and looks at the supply again every 30 s.
- **Whenever the master is on** (`obd_wake` 2): only with the master on an
  ignition-switched supply, never pin 16 (live with the car off).

Set the bitrate too (500 kbit/s for nearly every such car): a quiet port has
nothing to listen to. Compare the Bus tab's supply reading with a meter and
trim the ratio.

## A car without CAN on its OBD port

Most cars before 2008 speak the K-line (ISO 9141-2, ISO 14230 KWP2000: OBD
pin 7, sometimes 15) or SAE J1850 (pins 2 and 10: older Fords and GMs), which
the master's CAN controller cannot. An ELM327-compatible chip does - the board
inside an ELM327 dongle, or an STN1110/OBDLink board - and the master asks it
(Settings > Advanced > Requests, "A car without CAN"):

- wire the chip's OBD side to the port (its pins 4/5 ground, 16 +12 V, 7/15
  K/L-line, 2/10 J1850), and its serial line to the master: its TX to GPIO 16
  (`chip_rx`), its RX to GPIO 15 (`chip_tx`), the grounds together. Most
  ELM327 boards' serial line is 5 V: put a level shifter between it and the
  ESP32, whose pins take 3.3 V only;
- `chip_baud`: 38400 for an ELM327, 9600 for an STN1110 out of the box;
- the car's CAN pins are silent, so to the master the car always looks off:
  set "Ask an OBD port that says nothing" too (the supply on a GPIO, or a
  switched supply - above).

The master waits 15 s for CAN, then finds the car's protocol (the K-line
ones, then J1850 - never CAN), reads its PIDs at their periods, its VIN and
its stored codes; the Bus tab says what the chip is doing.

**A K-line car without the chip.** A K-line transceiver - an L9637D or
MC33660 board, a few dollars - does the same for a K-line car (ISO 9141-2,
KWP2000), the master doing the protocol itself (`chip_kind` 1, "On UART2: a
K-line transceiver"): its K pin to OBD pin 7, its supply from pin 16 and
ground from 5, its RX to GPIO 16 and TX to GPIO 15 (`chip_rx`, `chip_tx`;
3.3 V logic, or a level shifter). The master tries KWP's fast init, then the
5-baud init, and reads the car as through the chip; with no echo on the line
it says the transceiver is missing or unpowered. J1850 cars still need the
chip.

## Forks of it

- [`../subaru/`](../subaru/) - Subaru: SSM2, 500 kbit/s, 11-bit OBD-II.
