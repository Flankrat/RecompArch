# Scripted runs (TAS)

Scripted ("TAS") runs are for test automation. A script presses player 1's controller inputs
on the timeline of the guest clock, and the run records the game's state as telemetry.

What a run does not do:

* Game code and game data are left exactly as they were.
* Like a player's presses, its inputs travel the regular controller route.
* Guest memory is read by telemetry, never written.
* Each probe the recompiler inserts does one single thing: it stores a register in
  `g_tasProbe[]`. `PROBES` in `tools/recomp.py` lists them all.

While a run is going, physical controllers are ignored and rumble is off. The keyboard is
read only while the game's window has focus.

## Running

```
powershell -ExecutionPolicy Bypass -File tools/tas_run.ps1 -Script tools/tas/x.tas [-Fps60] [-Save base|full] [-Full] [-Scale N]
powershell -ExecutionPolicy Bypass -File tools/tas_batch.ps1 [-Filter name*]
```

For each run, `tas_run.ps1` copies the chosen test save (`out/tasnand/<Save>`) afresh and
uses the copy as the run's save folder, so a player's real saves in `nand/` are never touched.
The game starts minimised. The run writes a log and a telemetry CSV to `out/tas/`, named
`<tag>.log` and `<tag>.csv`.

A run is kept cheap: audio is muted, the internal resolution is 1x and the process runs below
normal priority. With `-Full` none of that applies and the normal settings are used.

The game's own command-line options for scripted runs are `--tas <script>`,
`--telemetry <csv>`, `--nand <dir>`, `--mute` and `--scale <n>`. Two more help here:
`--mods <dir>` loads mods from another folder, and `--tas-out <dir>` puts the files of `shot`
and `dump` in `<dir>/shots` and `<dir>/dumps` instead of next to the program.

There are two test saves, both in `out/tasnand/`:

* `base`: a save with little progress.
* `full`: every mission unlocked. It is a PAL save shared by the community, 99 % complete.

## Regression runs

`tools/regress.py` plays TAS scripts, and FIFO recordings (see [fifo.md](fifo.md)), with a
given build and compares the pictures of their `shot` commands with the ones a build known to
be good made. It is like Dolphin's FifoCI, but local: the pictures stay on your computer.

```
python tools/regress.py tas --exe build/dev-hub/out/RecompArch.exe \
    --data build/dev-hub/out/games/Melee/game/GALE01 --script my_menus.tas
python tools/regress.py suite my_suite.json
```

The second form runs several tests in one go, for example after a rebuild.

The first run of a test records its baseline; `--update` records a new one. Each later run
reports, for every picture, how many pixels changed and where. The report is
`<work>/<test>/report.html`: the baseline, the new picture and the differing pixels in red,
side by side.

Exit codes:

* 0: every test passed.
* 1: a test changed more than `--tolerance` allows. The tolerance is a percentage of pixels;
  the default is 0.5 for TAS scripts and 0 for FIFO recordings.
* 2: a test could not run.

A FIFO recording plays back the same way every time, so it is the best test of the renderer.
A scripted game is not frame-exact from one run to the next, so take its pictures where the
image holds still, such as a menu that does not move or a paused game. In Melee, for
example, the title screen's background moves and the attract-mode demo picks a random stage.
Put `wait 1` between the last `shot` and `quit`.

`python tools/regress.py -h` describes the suite file format and every option.

## Script language

Comments begin with `#`, and every line of a script holds a single command. They execute in
sequence, and the input-giving commands are timed against the guest clock.

| Command | Effect |
|---|---|
| `players N` | Player 2 gets the inputs prefixed with `P2:`. Sets how many controllers (1 or 2) the game detects. |
| `filemark` | From here on, only new disc reads can satisfy `file` conditions (without a mark, every read since the start counts). |
| `wait S` | Pauses S seconds with every input released. |
| `hold S INPUT` | Keeps INPUT pressed for S seconds. |
| `tap INPUT [S]` | Lets INPUT go for 0.1 s after pressing it for S seconds (S is 0.1 when left out). |
| `mash INPUT S [P]` | Every P seconds (0.2 if omitted), INPUT is pressed anew, for a total of S seconds. |
| `set INPUT` / `set` | Keeps INPUT held as background input under all later commands / a bare `set` removes it. |
| `until COND [and COND] [mash INPUT] [timeout S]` | Blocks until all the conditions are true. Running out of time (60 s unless set) fails the run, and the exit code is 3. |
| `check COND [msg TEXT]` | Without waiting, notes the outcome in the log as PASS or FAIL. |
| `repeat N` ... `end` | Plays the enclosed lines N times over. |
| `log TEXT` | Puts TEXT in the log and marks that moment in the telemetry too. |
| `shot NAME` | Saves the picture on screen as `shots/NAME.bmp`, under the `--tas-out` folder when one is given and beside the program otherwise. |
| `dump NAME` | Stores guest memory in `out/dumps/NAME.mem1` (MEM1) and `.mem2` (MEM2). |
| `calls NAME` / `calls -` | Call-counting builds only: saves how often each function was called since the last `calls` as `out/dumps/NAME.calls` / sets the counts back to zero. |
| `watch NAME TYPE EXPR` | Samples EXPR on every presented frame into an extra telemetry column. |
| `include FILE` | Plays FILE, a script located relative to the current one, at this point. |
| `option ID on\|off` | Like the Game options tab, switches game option ID of the recipe on or off, starting with the next frame. The change lasts for this run alone and leaves `config.ini` untouched. |
| `quit [CODE]` | Closes the game. |

**INPUT** is made of button names, `A B X Y LB RB START BACK UP DOWN LEFT RIGHT HOME LS RS`,
joined with `+`. Analog axes are `LX= LY= RX= RY= LT= RT=` with values from -1 to 1, and the
pointer is `PX= PY=`, a fraction of the screen from 0 to 1. Example: `hold 2 LY=1.0+A`. A
word that starts with `P2:` is player 2's input, as in `tap A P2:A`. The buttons follow the
game's default logical controls; in Black Knight, A jumps, X slashes, B is the Wii Remote's
B, RB guards, and so on.

**COND** is one of:

* `file TEXT`: true once a disc file with TEXT somewhere in its path has been read by the
  game after the latest `filemark`.
* `TYPE EXPR OP VALUE`, with OP taken from `== != < <= > >=` and TYPE from
  `u8 s8 u16 s16 u32 s32 f32`.

**EXPR** is a hex address, a game address name or a probe `p0`..`p15`, with offsets added
by `+` or `-`; `[expr]` follows a pointer, as in `[PlayerObjPtr]+2050`. An address that is
not mapped gives a missing value. The names are those in
`recipes/wii/blackknight/game_addrs.txt`. Each name resolves to its address in the installed
release, so a script that uses names works on every release.

## Known addresses

| What | Expression |
|---|---|
| Time scale per step (normally 1.0) | `f32 TimeScale` (USA release: 807FEEE4, r13 = 0x808066C0) |
| Stage timer | probe `p0`: `u8 +1` minutes, `+2` seconds, `+3` sixtieths, and `f32 +4` |
| Rings | `s32 p1` |
| Score | `s32 p2+4` |
| Soul gauge | `f32 p3`, its maximum at `+4` |
| Sonic's position | `f32 [PlayerPtr]+380/+384/+388` (y is up; normal stages) |
| Buttons the game reads | `u16 KPADState+2` (0x0800 is A) |

For each name, `recipes/wii/blackknight/game_addrs.inc` gives the Japanese and European
addresses.

## Other releases

To play the release that sits in `game/<Region>` rather than `game/extracted/DATA`, pass
`tas_run.ps1 -Region RENP8P` (or `RENJ8P`, `RENE8P`). With `-Save none` the save folder begins
empty, so the game takes its own first-start steps (creating the save file, picking a language).

`tools/tas/bk_first_start.tas` plays an empty save's first start (name, ADVENTURE, first
stage, HOME menu). It was checked on the USA release only; the European release asks for a
language first on an empty save, a step the script does not take.

Both test saves are from the USA release (title ID `52454e45`), so the European and
Japanese releases cannot see them.

## Call counting

`tools/build_game_dll.py --game <game> --out <library> --call-counts` builds the game's code
library with a counter in every main.dol function. The `calls` command reads these counters;
in a normal library there are none, and the command says so.

Put the per-second counts of a 60 fps run next to those of a 30 fps run. At 60 fps, code
called for every drawn frame is called twice as often, while code called once per
game-logic step keeps an equal rate at both.
