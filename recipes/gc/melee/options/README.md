# Melee's game options

Patches for Super Smash Bros. Melee (USA 1.02, `GALE01`) that the player switches on and
off while playing (Settings > Game options; `config.ini` `[Options]`). The recipe names this
folder's `options.json` (recipe.json `"options"`); `tools/stage.py` reads it and the build
compiles every option's codes into the program both ways (see the README's "Game options").

| File | What it is |
|---|---|
| `options.json` | The options: id (the `config.ini` key), name, group, what it does, credit, and the codes each one switches. `widescreen` has no switch of its own: it follows Video > Widescreen. Also the versions the launcher offers: **Original** (no patches) and **Slippi** (Slippi's General Codes and Lagless Fountain of Dreams, what Slippi turns on). |
| `slippi_GALE01.txt` | Slippi's Melee code list, one code per part (see below). |
| `melee_unlocked_GALE01.txt` | Melee Unlocked's PAL stock icon codes. |
| `LICENSE` | GPL-3.0, the licence of this folder. |

## Where the codes come from

**Slippi.** `Data/Sys/GameSettings/GALE01r2.ini` of
[Slippi Ishiiruka](https://github.com/project-slippi/Ishiiruka) (commit
`e0e798cb6c8dfa6e8a5565805b6709974284468e`, Nov 18 2026). Slippi bundles many parts into one
code ("Required: General Codes" holds UCF, the tournament rule defaults, Salty Runback and
about 30 more); each part starts on a line ending in `#<part>`, so the list was split there
into one code per part (the `.asm` files of one feature stay together), and each option here
switches one part or a few that belong together. Left out:

* Slippi Recording, Slippi Online and Apply Delay to all In-Game Scenes: replays and online
  play, which this program doesn't have.
* Normal Lag Reduction: on its own it makes `HSD_VICopyXFBAsync` copy into frame buffer -1,
  and the game stops on an assert (`video.c` line 722); it relies on the rest of Slippi's setup.

The assembly parts are built from [slippi-ssbm-asm](https://github.com/project-slippi/slippi-ssbm-asm)
(GPL-3.0); the others are older community codes by the people credited on each one.

**Melee Unlocked.** The PAL stock icon codes of
[Melee Unlocked](https://github.com/Hero88go/melee-unlocked) (`port/recomp/gecko.py`,
`PORT_CODES`, GPL-3.0-or-later). Its other port codes are covered by Slippi's parts here: its
unlock-all switch is "Unlock all characters and stages", its offline results screen is
"Salty Runback" turned off (the original's results screen), and its screen-shake switch is
"No screen shake".

## Credits

Every option's `credit` names the authors given in the code lists: Slippi's Fizzi, Achilles,
UnclePunch, Dan Salvato, tauKhan, Magus, Myougi, mirrorbender, Zauron, Datel, donny2112,
Jorgasms, strikebowler585, Ptomerty, Cilan and the other contributors to Slippi and
slippi-ssbm-asm; Hero88go and the Melee Unlocked contributors.

## Licence

This folder is under the GPL-3.0 (`LICENSE`), the licence of slippi-ssbm-asm and Melee
Unlocked; the rest of RecompArch is GPL-3.0-or-later. The build compiles these codes into
Melee's program, so that program combines both. Slippi states no "or later", so a Melee build
with these codes is under the GPL-3.0 only. Like every game's program it also contains the
game's own code, so it is built from your own disc for your own use and never shared.
