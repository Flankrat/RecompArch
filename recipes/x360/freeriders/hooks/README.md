Sonic Free Riders' own code for its program (C++ files here are compiled in; see
cores/x360/game.cmake): Kinect without a sensor (batch 9 of the Xbox cores plan).

- kinect.h: what the files share (guest memory helpers, the game's globals, the race actions
  per game frame).
- kinect_nui.cpp: the game's Kinect library answered from RecompArch's motion service
  (runtime/family/family.h, RaHost.motion_tick / motion_depth): skeleton frames posed from the
  controls (at most two players), identity, the depth camera, the sensor's status, the system
  panels; the menus' voice words (pad buttons stand in), the hand-only dialogs, ring menus.
- kinect_race.cpp: the race's gesture detectors answered from the controls (RECOMP_FR_RACE=pad,
  the default) or left to the game reading the posed body (RECOMP_FR_RACE=body); steering
  without the game's sensor smoothing, reach at any time, tag-race hold hands, the pre-race
  body measurements skipped.
- startup.cpp: a start-up race in the game's own code closed (a worker thread could read its slot
  in the worker manager before the main thread filled it: SIGSEGV at guest base + 8 in 8222CD98,
  about 1 start in 3 on Linux); the worker waits for its slot. Not a Kinect hook: it runs in the
  game's own program too. RECOMP_FR_STARTUP_WAIT=0 turns the wait off,
  RECOMP_FR_STARTUP_TRACE=1 logs each worker's slot.

Switches (environment): RECOMP_FR_KINECT=0 (every hook runs the game's original), RECOMP_FR_RACE,
RECOMP_FR_DEPTH=0 (no depth camera), RECOMP_FR_PLAYERS=1|2 (else a second skeleton while a
second controller is connected). No camera, sensor or microphone is used.

The hooks reach the host through cores/x360/host/game_host.h; in the game's own program (no host)
every hook runs the original function.

Licence: MIT, like all of recipes/x360/ and cores/x360/ (their LICENSE files). While they
stay MIT, nothing from RecompArch's GPL code (runtime/, tools/; GPL-3.0-or-later) may be
copied into these files. Facts about the game (addresses, offsets, bit values) learned from Free
Riders Recompiled's documentation are restated in our own words; no FRR code is used.
