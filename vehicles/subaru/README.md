# Subaru

A fork of [`generic`](../generic/): firmware `pio run -d master -e subaru`
(`VEH_SUBARU` in `master/src/Vehicle.cpp`).

## What it adds

- **SSM2**, Subaru's own diagnostic protocol (`master/src/Ssm2.cpp`): the
  `0xAA` init (ROM ID and the list of values the engine computer offers) and
  `0xA8` reads of everything OBD-II does not give - knock correction, A/F
  learning, AVCS, injector pulse, the switches. In Auto it is asked whether or
  not the VIN has been read, and never given up on (a generic master asks it
  only of a car whose VIN says Subaru, and stops after three unanswered tries).
- **500 kbit/s** set for a new master (every Subaru with CAN), not found by
  listening.
- **11-bit OBD-II** (0x7E0 / 0x7E8) set for a new master: the master never
  tries the 29-bit form, which no Subaru uses.

A settings file that already says otherwise keeps its own values.

## On the bus

Subaru's CAN identifiers change with the platform: the 2010 Legacy (BM), the
2012 Impreza (GP/GJ) and the 2017 Forester (SJ) share only `0x002`, the
steering angle (bytes 0-1 big-endian signed, 0.1 degree, left positive, about
+-550 at full lock; byte 3 a rolling counter, byte 4 the sum of bytes 0-3).
Everything else is learned on the car (the Signals tab) or taught (teach by
doing) - see the root `CLAUDE.md` for what the replays of the Impreza's and the
Forester's traffic showed.

## Forks of it

- [`legacy-bm-2010/`](legacy-bm-2010/) - the owner's 2010 Legacy B4 (BM).
