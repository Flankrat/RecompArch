Sonic Free Riders' own code for its program (C++ files here are compiled in; see
cores/x360/game.cmake): Kinect without a sensor (batch 9 of the Xbox cores plan).

- kinect.h: what the files share (guest memory helpers, the game's globals, the race actions
  per game frame).
- kinect_nui.cpp: the game's Kinect library answered from RecompArch's motion service
  (runtime/family/family.h, RaHost.motion_tick / motion_depth): skeleton frames posed from the
  controls (at most two players), identity (the first player is the signed-in profile's owner, so
  the game saves; others are guests), the depth camera, the sensor's status, the system panels;
  the menus' voice words (pad buttons stand in; on a page both players use each ring hears its
  own player's A), the hand-only dialogs, ring menus, START held in a story scene (SKIP), the
  relay race's change of racers (A or BACK).
- kinect_race.cpp: the race's gesture detectors answered from the controls (RECOMP_FR_RACE=pad,
  the default) or left to the game reading the posed body (RECOMP_FR_RACE=body); steering
  without the game's sensor smoothing, reach at any time, tag-race hold hands, the pre-race
  body measurements skipped.
- frame_pace.cpp: at most one picture for each vertical blank, as on the console: the game steps
  1/60 s per picture, so more made everything faster. The game asks Direct3D for "at once" when a
  picture seems late; it gets "at the next blank, or at once if the blank has passed". Not a Kinect
  hook: it runs in the game's own program too. RECOMP_FR_PACE=0 turns it off,
  RECOMP_FR_PACE_LOG=1 logs the rates every ten seconds.
- startup.cpp: a start-up race in the game's own code closed (a worker thread could read its slot
  in the worker manager before the main thread filled it: SIGSEGV at guest base + 8 in 8222CD98,
  about 1 start in 3 on Linux); the worker waits for its slot. Not a Kinect hook: it runs in the
  game's own program too. RECOMP_FR_STARTUP_WAIT=0 turns the wait off,
  RECOMP_FR_STARTUP_TRACE=1 logs each worker's slot.

Which controller is which player is the same rule as for every Xbox 360 game
(cores/x360/host/pad_players.h, through game_host.h): "controller 1" and "controller 2" here are the
players' controllers, not always the hub's ports 1 and 2.

Switches (environment): RECOMP_FR_KINECT=0 (every hook runs the game's original), RECOMP_FR_RACE,
RECOMP_FR_DEPTH=0 (no depth camera), RECOMP_FR_PROFILE=0 (the first player is a guest too: nothing
is saved), RECOMP_FR_PLAYERS=1|2 (else a second skeleton while a
second controller is connected). No camera, sensor or microphone is used.

Who is who (found in the game's code, checked in races):
- The Kinect manager ([83E52F88]) has the body records of the game's players at +120 (four words,
  in the order the players were noticed); a record's +768 leads to its skeleton, whose +4 is the
  tracking id. The host gives controller 1 the id 1 and controller 2 the id 2. Of two people the
  first player is the one further to -x in the sensor's space (the records hold x mirrored). The
  second skeleton comes only once the first is the game's first player.
- A rider's racer is [rider+1680]: +108 its kind (0 or 3: a player on this console), +2460 the
  player's screen, +3220 the detector group, whose +324 is the source the detectors are asked
  with (-> body record -> skeleton -> controller).
- The bike's trick hand (rider +1613): 1 is the right hand, 2 the left.

The hooks reach the host through cores/x360/host/game_host.h; in the game's own program (no host)
every hook runs the original function.

Licence: MIT, like all of recipes/x360/ and cores/x360/ (their LICENSE files). While they
stay MIT, nothing from RecompArch's GPL code (runtime/, tools/; GPL-3.0-or-later) may be
copied into these files. Facts about the game (addresses, offsets, bit values) learned from Free
Riders Recompiled's documentation are restated in our own words; no FRR code is used.
