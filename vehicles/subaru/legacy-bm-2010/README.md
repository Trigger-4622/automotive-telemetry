# 2010 Subaru Legacy B4 (BM) - the owner's car

A fork of [`subaru`](../): the master's default firmware,
`pio run -d master` (environment `master-bridge`, `VEH_SUBARU_LEGACY_BM` in
`master/src/Vehicle.cpp`). Fifth-generation Legacy, EJ204 with the TR690
Lineartronic CVT, 500 kbit/s CAN on OBD pins 6/14.

This is the reference car: every other fork is checked against it, and it must
behave exactly as it always has (`scripts/owner_car_unchanged.py`,
`vehicles/README.md`).

## What it adds to Subaru

- **The BM Legacy's body and chassis computers** (`BASE_ECUS` in
  `master/src/DiagCodes.cpp`): when every computer is read for trouble codes,
  the BIU (0x750), ABS/VDC (0x7B0), steering (0x746), airbag (0x780), the
  cluster (0x7C0) and the A/C (0x7C4) are asked at their known addresses.
  The other forks ask only the computers the scan finds.

## Its files

- **Screens:** the three displays in the car -
  [`screens/screen1-round/layouts/daily.json`](../../../screens/screen1-round/layouts/daily.json)
  (the regular round),
  [`screens/screen1-round/layouts/race.json`](../../../screens/screen1-round/layouts/race.json)
  (the race round) and
  [`screens/screen2-cluster/layouts/race.json`](../../../screens/screen2-cluster/layouts/race.json)
  (the console), built by `scripts/make_layouts.py` from the car's own drives
  (each board's `layouts/README.md`).
- **Master settings:**
  [`master/configs/subaru_2009_legacy_b4_ej204.json`](../../../master/configs/subaru_2009_legacy_b4_ej204.json),
  a cleaned preset for this generation, and the car's own settings files
  (`master/test_host/fixtures/`, the VIN's serial masked), which the
  `device_config` scenario replays. The newest, `car_config_2026-12-23.json`,
  asks for the values the alerts rest on - fine knock, the cylinders' roughness,
  the A/F correction - about every 1.2 s, and is what the screens' knock rule is
  set for (this ECU takes one SSM2 address a request: `ssm_alert_pace`).
- **Its bus:** the map of its broadcast frames, its computers and what they
  answered - the root `CLAUDE.md`, "The car".

These stay where they were before the forks existed, so nothing the owner
uses moved.
