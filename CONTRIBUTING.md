# Contributing to RecompArch

Thanks for wanting to help. Bug reports, game test results, fixes and features are all
welcome. This page says how to build, what to run before sending a pull request, and the
few rules the project keeps without exception.

## How this project is developed

Most of RecompArch's code is written with an AI assistant (Claude), directed and tested by
the maintainer; commits made that way say so. Hand-written pull requests are just as
welcome, and the comments and layout of the code are meant to make them practical: files
start by saying what they do, and comments explain why, not only what.

Because of that, review leans on tests more than on reading alone. A pull request that
comes with a test for what it fixes or adds is far easier to accept than one that asks to
be trusted.

## Ways to help

* **Report a crash or a broken game: from the program, not here.** In RecompArch, **Help >
  Reports...** shows the report of a crash or a failed build, and **Report a problem with this
  game...** makes one for a GameCube or Wii game that plays wrong. Press **Send**: it adds the
  details we need (README, "Crash reports").
* **Open an issue** for what that report can't cover: the program doesn't start or can't send, an
  Xbox or Xbox 360 game that plays wrong without crashing, questions about building the source,
  mistakes in the guides. There is a form for problems and one for
  suggestions; ideas are just as welcome.
* **Try a game.** Any GameCube or Wii disc can be tried as *experimental*. If it doesn't build,
  start or play right, send the report.
* **Fix or add something.** See the rest of this page.

Never attach or link to game files, disc images, memory dumps (`hang_dump/`), console keys or
console system files in an issue or pull request. A crash report folder (`crash_reports/`) holds
nothing from the game, but an issue is public: read its text files first and take out anything
personal, and leave `minidump.dmp` out (Help > Reports... sends that one privately).

## Rules

These apply to every change.

1. **No game code, game data or console keys in the repository**, ever, in any form:
   no disc files, no recompiled output (`generated/`), no assets, no keys. Recipes hold
   names, addresses and hashes only. The player supplies the game and the Wii common key.
2. **Only code you may contribute.** Don't copy from leaked SDKs or other proprietary
   sources, and don't copy from projects whose licence doesn't fit (see
   [Licence](#licence-of-contributions)). Decompilation projects' symbol names are used
   only where their licence allows it, and are credited.
3. **Credit Dolphin, and everyone else.**
   * A file ported or heavily adapted from Dolphin keeps Dolphin's copyright and SPDX
     header, with a "Modified for RecompArch" note beneath saying which Dolphin file it
     comes from (see `runtime/audio/ax.cpp` for the form).
   * Code that relies on a hardware or game quirk Dolphin found names the Dolphin file,
     commit or pull request in a comment.
   * Anything new that is derived from Dolphin gets a row in `CREDITS.md`'s table, and
     every new library gets a row in "Libraries in the program", with its licence text
     copied to `licenses/` by the build.
4. **Generic fixes before per-game ones.** If a game misbehaves, fix the runtime or the
   tools so every game benefits. A change in one game's recipe is for what really is
   specific to that game (a 60 fps patch, button names, a game's own bug).
5. **Clang only, one version.** RecompArch builds with clang (clang-cl on Windows): the LLVM
   release pinned in `tools/fetch_toolchain.py`, the same everywhere (Windows, Linux, CI,
   releases, players' game code; Android's app uses the NDK's clang). Microsoft's `cl` and
   GCC are not supported, so don't add workarounds for them. To move to a new LLVM, change
   the pin (version and SHA-256s) and fix what the new compiler reports.
6. **The Xbox cores stay MIT.** `cores/x360/`, `recipes/x360/` and `cores/xbox/` are
   MIT-licensed and run inside the main program as console families (libraries the hub child
   loads). While those folders stay MIT, they don't take code from the GPL parts (MIT code
   can go into the GPL parts, not the other way round). What both sides include is
   `runtime/family/family.h` (MIT, the console-family contract; the cores run inside the
   main program through it since the pad bridge was retired in Dec 2026) and the cores'
   settings rows (`cores/x360/host/x360_settings.h`, `cores/xbox/host/xbox_settings.h`, MIT,
   which the hub's settings pages draw). Keep them plain declarations and data; logic
   belongs on the GPL side.

## Building

The full steps are in the README's [Building](README.md#building) section and, for Linux,
in [docs/linux.md](docs/linux.md). In short:

```
python tools/fetch_toolchain.py --developer   # once: the pinned LLVM
cmake --preset windows-clang        # or linux-clang
cmake --build --preset windows-clang
```

On Windows, `tools/dev_build.ps1` fetches the pinned LLVM, sets up the Visual Studio
environment and builds from any PowerShell window. The first configure downloads the
libraries (each pinned by hash).

The program builds without any game. To run one, install your own disc and build its
code, either with the launcher's buttons or with `out/recomparch_install` and
`python tools/build_generated.py` (README, "GameCube and Wii games").

## Before you send a pull request

Run what CI runs; none of it needs a game:

```
python -m unittest discover -s tools/tests
out/recomparch_mods_test
out/recomparch_pad_test
out/recomparch_config_test
out/recomparch_gecko_test
out/recomparch_wiimote_test
out/recomparch_gci_test
out/recomparch_patch_test
```

CI builds on Windows and Linux, and on Linux also builds every game's standalone program,
so shared runtime code must not depend on one game's recipe.

If your change touches how a game runs (CPU, graphics, audio, input, a recipe), also say
in the pull request which games you ran and how far. The scripted-input tests in
[docs/tas.md](docs/tas.md) (`tools/smoke_test.ps1`, `tools/tas_run.ps1`) are the way to
show a game still boots and plays.

Add or extend a test when you can:

* Python tools: a `tools/tests/test_*.py` file (plain `unittest`, with made-up inputs,
  never game data).
* Runtime code that needs no game: the matching `tools/*_test/main.cpp` program.

## Code style

Follow the code around you. The main points:

* **C++20**, four spaces, braces on their own line, lines up to about 130 columns.
* **Comments say why.** Each file opens with a short description of what it is for;
  non-obvious code gets a comment explaining the reason, the hardware behaviour or the
  game that needs it. Keep them plain and short.
* **Licence line first.** New files start with `// SPDX-License-Identifier: GPL-3.0-or-later`
  (`MIT` inside the Xbox core folders; Dolphin's own header, with its `GPL-2.0-or-later`,
  for files ported from it).
* **Platform code goes in `runtime/platform/`**, one implementation per platform, behind
  the shared headers there. No `#ifdef _WIN32` blocks scattered through the runtime where
  a platform function would do.
* **Python tools** have a docstring with their usage at the top and support `--help`.
* **Names**: build options and environment variables use the `RECOMP_` / `RECOMPARCH_`
  prefixes.
* Don't add a dependency without a reason that is worth its size; if you do, pin it by
  hash like the others (`CMakeLists.txt`, `cmake/mod_deps.cmake`) and credit it.

## Adding a game

`python tools/new_game.py game/<game ID>` writes a recipe from your installed disc.
[docs/adding-a-game.md](docs/adding-a-game.md) explains every file of a recipe, code
modules, game options and code mods. A new recipe's pull request should say what was
tested (boots, menus, gameplay, how long) so the game gets the right status in the hub.

## Pull requests

* One topic per pull request, branched from `main`.
* Describe what changed and why, fully: what was wrong, what the fix does, and how you
  tested it. Commit messages do the same; a reader shouldn't need the diff to understand
  the change.
* Update the docs your change makes wrong (README, `docs/`, `CREDITS.md`).
* If an AI tool wrote part of it, say so. That is no mark against it here.
* Say in the description that your work in it is under GPL-3.0-or-later (see
  [Licence of contributions](#licence-of-contributions)), and name anything in it that
  comes from another project.
* A pull request that fails CI won't be merged; ask in the pull request if you can't tell
  why it fails.

## Licence of contributions

RecompArch is GPL-3.0-or-later, except the Xbox core folders (MIT),
`recipes/gc/melee/options/` (GPL-3.0) and the files ported from Dolphin, which keep Dolphin's
GPL-2.0-or-later notice; see the README's "Licence" and `CREDITS.md`.

**Your own work in the GPL parts is contributed under GPL-3.0-or-later**: version 3 of the
GNU General Public License or, at your option, any later version, the licence of the rest of
the project. By sending a pull request you agree to that for everything in it that you
wrote. New files carry the `GPL-3.0-or-later` SPDX line (see "Code style").

RecompArch was GPL-2.0-only until 18 December 2026, because the code it started from
(yunophilia's BlackKnightRecomp) is. That code was replaced by clean-room rewrites so the
project could move to GPL-2.0-or-later, as Dolphin is, and then, later the same day, to
GPL-3.0-or-later, so that one program can hold several console families and the Apache-2.0
code they need; the [licence history](docs/licence-history.md) describes both moves. This
section asked for contributions under GPL-2.0-or-later before the second move; the "or later"
in those contributions is what lets them be distributed under GPL-3.0-or-later now, so they
needed no second round of asking.

Contributions to the Xbox core folders are under MIT, and to
`recipes/gc/melee/options/` under GPL-3.0, like the rest of those folders.

Code you bring from elsewhere must be compatible with GPL-3.0-or-later, and keeps its own
licence and copyright notice. Fine for the GPL parts: GPL-3.0-or-later, GPL-2.0-or-later,
LGPL-2.1 and LGPL-3.0, MIT, BSD, zlib, Apache-2.0, MPL-2.0 (without the "Incompatible With
Secondary Licenses" notice) and similar. Not accepted: GPL-2.0-only code (it can't be combined
with version 3 at all), licences that forbid commercial use or changes, and proprietary SDKs
that are not part of the operating system. GPL-3.0-only code can be combined, but it would
make the whole program GPL-3.0-only (as Slippi's codes already do for a Melee build); ask in
the pull request first.
