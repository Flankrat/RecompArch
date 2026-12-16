# Scripted runs (TAS)

Scripted ("TAS") runs are for test automation. A script presses player 1's controller inputs
on the timeline of the guest clock, and the run records the game's state as telemetry.

What a run does not do:

* It never changes the game's code or data.
* Its inputs go in through the normal controller path, like a player's.
* Telemetry only reads guest memory.
* The recompiler's probes only copy one register into `g_tasProbe[]`; they do nothing else.
  The list of probes is `PROBES` in `tools/recomp.py`.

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

A script has one command per line, and `#` starts a comment. Commands run one after the
other; the ones that give input are timed in guest time.

| Command | What it does |
|---|---|
| `players N` | The number of controllers the game sees (1 or 2). Inputs marked `P2:` go to player 2. |
| `filemark` | `file` conditions count only the disc reads after this point (by default, from the start). |
| `wait S` | No input for S seconds. |
| `hold S INPUT` | Holds INPUT for S seconds. |
| `tap INPUT [S]` | Holds INPUT for S seconds (default 0.1), then releases it for 0.1 s. |
| `mash INPUT S [P]` | Presses INPUT again and again for S seconds, once every P seconds (default 0.2). |
| `set INPUT` / `set` | Adds INPUT to everything that follows (background input) / clears it. |
| `until COND [and COND] [mash INPUT] [timeout S]` | Waits until every condition holds. The default timeout is 60 s; a timeout ends the run as failed, with exit code 3. |
| `check COND [msg TEXT]` | Writes PASS or FAIL to the log, without waiting. |
| `repeat N` ... `end` | A loop. |
| `log TEXT` | Writes a log line, which is also a marker in the telemetry. |
| `shot NAME` | Takes a screenshot, `shots/NAME.bmp` (next to the program, or in the folder of `--tas-out`). |
| `dump NAME` | Writes MEM1 and MEM2 to `out/dumps/NAME.mem1` and `.mem2`. |
| `calls NAME` / `calls -` | Writes the call counts since the previous `calls` to `out/dumps/NAME.calls` / resets them. Only in a call-counting build. |
| `watch NAME TYPE EXPR` | Adds a telemetry column, sampled once per presented frame. |
| `include FILE` | Runs another script; its path is relative to this one. |
| `option ID on\|off` | Turns the recipe's game option ID on or off from the next frame, as the Game options tab does. It holds for this run only; `config.ini` is not changed. |
| `quit [CODE]` | Ends the game. |

**INPUT** is made of button names, `A B X Y LB RB START BACK UP DOWN LEFT RIGHT HOME LS RS`,
joined with `+`. Analog axes are `LX= LY= RX= RY= LT= RT=` with values from -1 to 1, and the
pointer is `PX= PY=`, a fraction of the screen from 0 to 1. Example: `hold 2 LY=1.0+A`. A
word that starts with `P2:` is player 2's input, as in `tap A P2:A`. The buttons follow the
game's default logical controls; in Black Knight, A jumps, X slashes, B is the Wii Remote's
B, RB guards, and so on.

**COND** is one of:

* `file TEXT`: since the last `filemark`, the game has read a disc file whose path contains
  TEXT.
* `TYPE EXPR OP VALUE`, where TYPE is one of `u8 s8 u16 s16 u32 s32 f32` and OP one of
  `== != < <= > >=`.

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

The European and Japanese addresses of every name are in
`recipes/wii/blackknight/game_addrs.inc`.

## Other releases

`tas_run.ps1 -Region RENP8P` (or `RENJ8P`, `RENE8P`) runs the release installed in `game/<Region>`
instead of `game/extracted/DATA`. `-Save none` starts with an empty save folder; the game
then goes through its own first-start steps (choosing a language, creating the save file).

`tools/tas/bk_first_start.tas` plays an empty save's first start (name, ADVENTURE, first
stage, HOME menu). It was checked on the USA release only; the European release asks for a
language first on an empty save, a step the script does not take.

Both test saves are from the USA release (title ID `52454e45`), so the European and
Japanese releases cannot see them.

## Call counting

`tools/build_game_dll.py --game <game> --out <library> --call-counts` builds the game's code
library with a counter in every main.dol function. The `calls` command reads these counters;
in a normal library there are none, and the command says so.

Compare the counts per second at 30 fps with those at 60 fps. Code that runs once per
game-logic step has the same rate at both; code that runs once per drawn frame runs twice as
often at 60 fps.
