# Per-game files and adding another game

Everything that belongs to one game lives in its recipe folder, `recipes/<console>/<game>/`
(`tools/recipes.py` lists them). `<game>` is the game's short name, used for `RECOMP_GAME`,
`RECOMP_GAMES`, `generated/<game>/` and the C++ namespaces, so it must be unique across
consoles; one recipe covers every release (region) of its game. The engine (recompiler, runtime,
launcher) is shared; the CMake cache variable `RECOMP_GAMES` decides what a build contains:

- **One game** (`-DRECOMP_GAMES=zerogravity`): that game's **standalone program**, the way it
  ships to players. The exe, log, data folder and launcher are named after the game
  (`app_name` / `app_title` in its recipe.json, e.g. `RecompArch_BlackKnight`), and the launcher has
  no game list and no "Install another game". `app_name` is `RecompArch_` + the game's name in
  CamelCase (letters, digits and `_`); the part after `RecompArch_` is the game's folder in the
  hub, `games/<folder>/`. Names a game's program had before go in `old_app_names` (until
  December 2026 the programs were named `<Game>Recomp`, e.g. `BlackKnightRecomp`): on its
  first start the renamed program takes over the data folder, log and crash markers the old
  name left (`runtime/app_rename.h`; only the old one there: renamed, both there: the old one
  is left alone). A recipe of the older kind still works: its folder is the name without
  `Recomp`.
- **Empty (all games)**: every recipe (`recipes/<console>/<game>/recipe.json`) goes into one exe,
  **RecompArch**, and the installed disc's game ID picks the game at run time. Useful for
  testing the engine against several games. With more than one game installed the launcher
  shows a **Game** list and "Install another game...", and remembers the last game played
  (`data =` in config.ini). (With only one recipe, "all" is that one game
  and builds its standalone program.)
- `RECOMP_APP_NAME` / `RECOMP_APP_TITLE` override the program name either way.

There is no default single game. Details:

- **Installs** go to `game/<game ID>/` (one folder per release); the older
  `game/extracted/DATA` layout is still found.
- **Generated code**: `tools/build_generated.py` (without `RECOMP_GAME`: once per game that
  has installed data) writes each game's code to `generated/<game>/`, in its own C++
  namespace `ppc_<game>`, with `sources.txt` (the files to compile, heaviest first).
  `tools/build_game_dll.py` compiles them into the game's code library,
  `game_code/<game>.dll` (`.so` on Linux), which the program loads; a development build does
  that for every game with generated code, and a player's launcher does it from their own
  disc (`tools/build_game_code.py`). Each library carries a stamp of what it was made from
  (`tools/code_stamp.py`: the build scripts, the game's recipe, the names the runtime
  overrides, and the two runtime files it is compiled against); the program's build makes
  the same stamps, and when the loaded library's differs the launcher says it was built by
  an older version and offers **Build it again** (it still plays). The program itself holds no game code; CMake writes
  `game_addr_names.inc` (the union of every recipe's address names) into the build folder. The other
  `tools/` scripts work on one game and need `RECOMP_GAME=<game>`.
- **Addresses**: the runtime's `GA` enum is the union of every recipe's names (also games
  not built in, so shared runtime code that names one game's functions compiles in every
  standalone build), `recipes/runtime_names.txt` and the SDK masters' names
  (`recipes/sdk_masters/`). On
  selection, `runtime/region.cpp` lines up the game's own list (carried in its generated
  code) with it; a name the game doesn't have stays 0.

| File | What it holds | Used by |
|---|---|---|
| `recipe.json` | Title, console (`gc` or `wii`; the recipe lives in `recipes/<console>/`), core (`core_gc_wii`; recipes for cores this checkout doesn't have are skipped by CMake), standalone program name and title (`app_name`, `app_title`; the program's earlier names in `old_app_names`), release names ("USA, Europe or Japan"), GameBanana id, motion profile (`sword` or empty), disc symbol file, HOME menu module, releases (game ID, name, generated-code namespace, and a `module` the release links at run time, or several `modules` that take turns at one place: see "Code modules"; and `executables`, the disc's other programs, see "Other programs on the disc"), optional `input_actions` (the game's names for the 12 Wii Remote button bindings, shown in the settings), optional `gecko` (Gecko code files per game ID, see below), optional `options` (the game options' JSON file, see "Game options") | CMake (the game table, `game_registry.cpp`), `tools/game_config.py`, `tools/regions.py` |
| `game_addrs.txt` | Game addresses by name, written down for the reference (first) release: the game's own; its SDK addresses are found by every build and kept once per SDK build in `recipes/sdk_masters/` ("SDK masters" below; `tools/recipe_guard.py`) | `tools/game_addrs.py` |
| `game_addrs.inc` | Every address in every release. A build writes its own copy into its generated folder (`generated/<game>/`), never here; this committed copy is where columns of releases without a disc are carried over from, and `RECOMP_GAME=<game> python tools/game_addrs.py --update-source` refreshes it after you add a release | runtime (`game_addrs.h`, `region.cpp`, `tas.cpp`), recompiler |
| `sdk_names.txt` | SDK function names matched against Dolphin's signature database (experimental games; a built-in recipe has none: the build matches against `tools/data/totaldb.dsy` itself, which gives the same names) | `tools/build_generated.py` -> `tools/sigdb.py` |
| `hooks.json` | Recompiler probes (TAS telemetry), instruction patches (e.g. the 60 FPS option) and `stack_jumps` (names of `blr`s that start a game's own task on a new stack: the runtime's `GameStackJump`, `runtime/kernel/threads.cpp`). A built-in recipe without any has no file | `tools/recomp.py` |
| `releases.inc` | The releases' console settings and file manifests (`Releases[]`, in the game's namespace) | `game_registry.cpp` |
| `files_<id>.inc` | Generated: path, size and SHA-1 of every installed file of one release | `releases.inc` (`tools/gen_file_manifest.py` writes them) |
| `mod_regions.inc` | Region names a mod may give instead of a game ID | `game_registry.cpp` -> `runtime/mods/mods.cpp` |
| `layout_<id>.txt` | Only in a recipe that writes down addresses of its own (Black Knight): the addresses, sizes and Dolphin-signature checksums of the functions those are in and a few around them, no code. For another revision of the disc, the experimental recipe made on a player's PC carries the addresses over wherever the code is the same. A recipe without any needs none: every build finds the SDK's functions by itself | `tools/variant_recipe.py` (`tools/layout_report.py <ID> --for-recipe` writes it) |

## Other programs on the disc

Some discs hold more than one program: Zelda: Collector's Edition's menu and the Ocarina of
Time multi-pack load a game's DOL out of a `.tgc` file over their own code (an exec loader)
and jump to it; Call of Duty 2: Big Red One keeps a `.dol` per level. Every `.dol`, `.tgc`
and `.elf` under `files/` that is a program is recompiled up front, without a recipe entry
(`tools/regions.py` `found_programs`): most of a game's code is there to be run. Copies are
left out: a file with main.dol's code (many discs carry a leftover `default.dol`,
`Speed.dol` or debug `.elf` of it) or with the code of one found before it
(`tools/tgc.py` `same_program`, 98% of each one's code at the same addresses). The answer is
cached in `out/<ID>/programs.json` while the files stay the same.

Each is recompiled like a release of its own, named `<game ID>~<name>`: the file name
without its extension, or its path under `files/` with `+` for `/` when two program files
share a name (`tools/regions.py` `Executable`; `tools/tgc.py` takes the DOL out of a `.tgc`
or makes one of an `.elf`), with its game addresses found by `tools/sdk_find.py`
(`tools/game_addrs.py`). A recipe release entry can still name one the search can't find,
`"executables": ["zlj_f"]` or `[{"name": "zlj_f", "file": "files/zlj_f.tgc"}]`. And a
program the game runs that no build has (kept under another file name) is found among the
disc files read last and written to `recomp_executables.txt` in the install; the next build
recompiles it too (until then it is interpreted). While playing, when the instruction cache is
invalidated and most of the running program's code in memory differs from its build, the
runtime looks for the program whose code is there (`runtime/cpu/cpu.cpp`): it switches to
that program's functions and game addresses (`Region_UseCode`) and retires the old
program's threads (`Threads_ProgramSwitched`). A program none of the builds matches is
interpreted.

A program in a `.tgc` has a disc of its own inside the file (its own file table): the `.rel`
modules on it are recompiled for any load address with the program (`tools/rel_modules.py`
`program_files`), Yaz0-compressed ones decompressed (`tools/yaz0.py`), and those in its
uncompressed RARC archives too (`tools/rarc.py`; The Wind Waker keeps most of its modules in
`RELS.arc`). The demo of The Wind Waker on Zelda: Collector's Edition has 415. When the runtime
switches to a program it also switches to that program's modules (`runtime/cpu/cpu.cpp`
`UseModules`).

## The install, the staged main.dol and Gecko codes

The installed disc (`game/<game ID>/`) is never changed by the tools; the runtime reads the
game's files from it. Before analysing a release, `tools/build_generated.py` runs
`tools/stage.py`, which copies `sys/main.dol` to `out/<game ID>/staging/main.dol` and bakes
the enabled Gecko codes into that copy; the recompiler reads the copy. With no codes it is
an exact copy, so the generated code is the same as before. A release is reanalysed when
its staged `main.dol` changes.

Code files (Dolphin game INI files, where only the codes under `[Gecko_Enabled]` count;
plain `$Name` lists; binary `.gct`) come from the recipe,
`"gecko": { "RS9E8P": ["gecko/widescreen.ini"] }` (paths relative to the recipe folder),
and from `--gecko RS9E8P=path/to/codes.ini` on the `build_generated.py` / `stage.py`
command line. Only writes into the game's code (`.text`: `00`/`02`/`04`/`06` writes and
`C6` branch writes outside if-blocks) are baked in. The others are listed in
`out/<game ID>/staging/staged.json` and printed, not baked in: writes into data memory,
conditionals and pointer codes have to run every frame, which the program does itself (see
"Gecko codes at run time" below), as do `C0` (execute assembly every frame) and insert
assembly at an address only known while playing (`D2`/`F4`, or `C2`/`F2` after a base
address change).

`C2` codes ("insert ASM") are recompiled with the function they hook. On a console the code
handler copies the code's PowerPC somewhere free, writes a branch to it over the instruction
at the code's address, and overwrites the code's last word with a branch back to the next
instruction. `stage.py` lists each C2 code in `staged.json` (`"inserted"`, with a made-up
"cave" address in the code handler's area 80001800-80003000 so its own branches have
targets), and `tools/recomp.py` emits the code's instructions in place of the hooked one,
its last word as a jump to the next instruction, and its internal branch targets as
`gk_<cave address>` labels. main.dol itself isn't changed. `F2` codes (insert ASM with a
16-bit XOR checksum) are the same, when the checksum matches main.dol's code there.

A C2/F2 code inside an if-block is installed by a real handler the first time the block runs
with its condition true. Such a code is compiled with a switch: the generated code checks
`Gecko_HookOn(<key>)` (the key: FNV-1a of the address and the code's words, the same in
`tools/gecko.py` and `runtime/gecko`), and runs the inserted code from then on, the game's
own instruction before. The program's code engine turns the switch on when it reaches the
code with the execution on, so the same code file must also be in `gecko/<game ID>.ini`
next to the program, where the if runs. Limits: the address must be in main.dol's code or a
module's (below) and known at build time (`D2`/`F4` at the pointer and codes after a base
address change are done at run time, below); a code hooking a function the runtime replaces
(`overrides.txt`) only runs when the runtime calls the original.
`python tools/gecko.py <codes> --dol main.dol` shows how a
code file would be sorted without building anything. Tests:
`python -m unittest discover -s tools/tests`.

### Gecko codes at run time

The program loads `gecko/<game ID>.ini` (Dolphin game INI: only `[Gecko_Enabled]` codes),
`.txt` (plain list) or `.gct` next to the exe and runs the codes at the start of every frame
(`runtime/gecko/gecko_engine.cpp`, called from the VI), like a console's code handler: the
enabled codes as one list, with the state a handler keeps between frames (16 Gecko
registers, 16 branch registers, counters and switches stored in their own lines). It runs
every Gecko 1.9 code type:
- writes `00`-`08` (base address or pointer), ifs `20`-`3E`, register ifs `A0`-`A6`,
  counter ifs `A8`-`AE`, address range checks `CE`/`DE`, the on/off switch `CC`, endif and
  else `E2`, the full terminator `E0`, the memory search `F6`;
- base address / pointer codes `40`-`5C` with all their options (add, + grN, + ba/po,
  store), `46`/`4E` (the address of a code line: the list is then copied into guest memory
  at 80002000-80003000, where a handler keeps it, and read from there);
- flow control `60`-`68` (repeat, return, goto, gosub; a loop that never ends turns its
  code off), Gecko registers `80`-`8C` (set, load, store, operations, memory copies);
- insert ASM `C2`/`F2`: these need the build (above); here they only turn on the
  compiled-in code when they are reached with the execution on;
- execute ASM `C0`: its PowerPC runs in the interpreter each frame, as a call from the
  list in guest memory (the list is copied into the code handler's area, after the inserted
  codes' words, when a code needs it there: `46`/`4E`, `C0`, `D2`/`F4`);
- insert ASM at an address only known while playing (`D2`/`F4` at the pointer, `C2`/`F2`
  after a base address change): done in memory as a console's handler does (a branch to
  the code's PowerPC in the list, its last word a branch back), then the CPU is told the
  code there changed (the handler's `icbi`, `cpu.cpp ppc_icbi`): that function or module
  runs in the interpreter, and the instruction is noted in `recomp_discovered.txt` so the
  next build checks it (a patch site, like a plugin loader's hook).
Writes into the game's own code are skipped (the recompiled code doesn't read its
instructions from memory: bake those in at build time); an unknown code type turns off
only that code. Everything skipped is logged once in the program's log. Tests:
`recomparch_gecko_test`.

### A code list built into the disc (Gecko-patched discs)

Some mods are shipped as a whole disc image whose `main.dol` carries its own Gecko code
handler (at 80001800) and code list (a `.gct` in a data section), hooked into the game by
replacing one of its `blr` with a branch to the handler. `tools/stage.py` finds that
(`gecko.find_embedded`), puts the `blr` back so the handler never runs (it would patch code
in memory, which recompiled code doesn't read), and treats the list as the release's first
code file: writes into `main.dol`'s code are baked, inserted assembly is compiled in (its
PowerPC runs from where the list is in memory, as on a console), and the list is built into
the program (`PPCRegionCode::builtinGct`), whose code engine runs the rest every frame.
Nothing to set up: such a disc only needs its release in the recipe.

Codes that write into or insert assembly into a **code module** (Project+'s codes
change `sora_melee`, Brawl's battle code) are compiled into the recompiled
module when the recipe says where the game's memory layout puts that module:
`"module_addresses": { "sora_melee": "8070AA14", ... }` (the address of its code, from the
program's log line "module sora_melee (id 27) is linked at 8070aa14"). The code engine skips
writes into a module that runs recompiled, like writes into `main.dol`'s code. Inserted
assembly into a module from a player's code file (not a list built into the disc) gets its
"cave" in the code handler's area after main.dol's inserted codes, whose words the program
writes there too.

Writes into code inside an if-block (the real handler makes them only once the condition is
true) are compiled both ways and switched on when the code engine first makes the write;
the engine still puts the word into memory, since codes also keep data in the game's code.

### A mod with a launcher and SD card files (Project+)

Some mods aren't a disc: they run on a retail disc, started by a launcher that loads their
code lists, and read most of their files from the SD card while playing (Project+ on the
USA Brawl disc). Such a release is listed in the recipe
with the disc it needs and what its launcher does:

```json
{ "game_id": "RSBEPP", "name": "Project+", "ns": "rsbepp", "base": "RSBE01",
  "site": "https://projectplusgame.com",
  "launcher": { "settings": "sd/Project+/gc.txt", "codes": "sd/Project+/RSBE01.GCT",
                "extra_lists": [ { "file": "sd/Project+/BOOST.GCT", "address": "80550010" } ],
                "memory": { "805664EC": "00000001" } } }
```

(plus its line in `releases.inc`, with the base disc's file list). A release with a `base`
gets a section in the launcher (on the base release's install) that links to its `site` and
sets it up from the zip the player picks (CMake lists these releases in `kModReleases`,
`runtime/install/releases.h`). The launcher runs the same script as the command
`RECOMP_GAME=brawl python tools/mod_release.py RSBEPP <the mod's .zip or folder>`, which makes
`game/RSBEPP/` (`games/Brawl/game/RSBEPP/` in the hub): the base disc's files as hard links, the mod's SD card files in `sd/`, and
`recomparch_release.txt` saying which release the folder is. The build then does what the
launcher would (`tools/stage.py launcher_codes`): the settings file's patches, the code lists
as data sections of the staged `main.dol` where the launcher (`codeliststart`) or the game
(`extra_lists`) puts them, the words the launcher leaves for the codes (`memory`), each list
run by its own code engine; a call to the Gecko handler's entry (80001800 + A8, Project+
calls it after loading modules) runs a pass of the codes. `tools/sd_image.py` makes the SD
card, `sd.raw` (FAT32, rebuilt when `sd/` changes), which the program serves through
`/dev/sdio/slot0` (`runtime/ios/dev_sdio.cpp`) to the game's own SD code, so the mod's file
loading works as on a console. Its `.rel` modules in `sd/` are recompiled like the disc's.

### Code patched while playing (plugin loaders: Syringe)

Project+ loads plugins with Syringe, which hooks the game as it runs: it writes a branch to a
hook's trampoline over an instruction of `main.dol` or of a module, then invalidates the
instruction cache (`icbi`). Recompiled code can't see such a write, so the recipe lists those
instructions as **patch sites** (`"patch_sites"`: `main.dol` addresses, or
`<module>:<stand-in address>`). At each one the recompiled code compares the word in memory
with the one it was built from; when they differ, the interpreter runs the patched
instruction and the hook until the code comes back to the next instruction
(`runtime/cpu/cpu.cpp ppc_patch_site`). A module's sites are left out of its hash, so the
hooked module still runs recompiled.

The program finds new ones itself: on `icbi` it compares `main.dol`'s code with what the
build had (a new branch there) and looks in a module for branches out of it that the linker
didn't put there (not its hash: Project+'s code lists keep data in module code too). Each is noted as a `patch` line in `recomp_discovered.txt`, with the
rebuild notice; the next build checks it (`tools/patch_sites.py` reads both). A site costs
one compare, and nothing changes while the game leaves it alone.

Hooks also do things ordinary code doesn't, which the recompiled code follows:
- a hook may replace the rest of a function and return for it: the patch ends when the
  code returns with that function's stack frame gone (`Interp_RunTo`'s `sp`);
- a plugin may jump into the middle of a module's function to run the rest of it (often
  with `bctrl`, whose "return" is really that function returning to its own caller): such
  places are recipe `"module_entries"` (or noted by the program as `entry` lines) and become
  function starts, and after a `bctrl` whose callee left lr elsewhere, the caller returns too.

Code lists may also keep data in a module's code (Project+ stores pointers in unused parts of
`sora_melee`). If that happens before the program first compares the module, the module
counts as different and runs interpreted, without its compiled-in Gecko codes. Run with
`RECOMP_DUMP_MISMATCH=1` to save the module as it was then, compare it with
`out/<id>/relmods/<module>/image.bin`, and list the words in the recipe's `"module_data"`
(`<module>:<stand-in address>`): they are left out of the comparison.

A module the game loads out of an archive instead of its own file (Project+'s Syringe loader
reads its core, module id 224, from entry 18 of `common2.pac`) is found when the recipe lists
the archive: `"module_archives": ["sd/Project+/pf/system/common2.pac"]` (Brawl `.pac` files,
compressed or not; `python tools/brawl_arc.py <file>` lists their entries and module ids).
Its modules are recompiled like loose ones, named `<archive>_<index>` (`common2_18`); one
that is the same file as a loose `.rel` is left out. A log line "linked module id N" with no
"(id N) is linked ... using its recompiled code" after it is a module the build doesn't have.

### Game options (Gecko codes switched while playing)

A recipe can make Gecko codes into options the player switches on and off while the game
runs (Settings > Game options, `config.ini` `[Options]`): recipe.json
`"options": "options/options.json"`, a JSON file in the recipe folder:

```json
{
    "codes": { "GALE01": ["slippi_GALE01.txt"] },
    "options": [
        { "id": "ucf", "name": "UCF 0.84", "group": "Gameplay", "about": "What it does.",
          "credit": "Who made it", "default": false, "codes": ["Required: General Codes: UCF 0.84"] }
    ]
}
```

`codes` lists the code files per game ID (paths relative to the JSON file; plain lists or
Dolphin INIs), and each option names its codes in them. `setting: "widescreen"` makes an
option follow Video > Widescreen instead of a switch of its own.

An optional `presets` list gives the versions the hub offers in the game's Properties > Info (and in
Settings > Game options, above the list):
`{ "id": "slippi", "name": "Slippi", "about": "...", "options": ["ucf", ...] }`. Picking one
turns its options on and every other option off (an option that follows a setting is left
alone); once single options are changed the picker shows "Custom". Melee has Original (no
patches) and Slippi (Slippi's General Codes and Lagless FoD, what Slippi turns on). One
program, built once, runs every version: the patches are compiled in both ways anyway.

`tools/stage.py` reads the
codes after the release's other Gecko codes (after a full terminator) and `tools/gecko.py`
sorts them like any code, except that nothing of an option is baked:

- a write into the game's code (`00`-`06`, `C6`) is compiled **both ways**: the recompiler
  emits `if (PPC_OPTION_ON(n)) { the option's instruction } else { the game's }` at that
  address (`FuncGen.plain`), and branch targets of both get labels;
- inserted assembly (`C2`) is compiled inside `if (PPC_OPTION_ON(n)) { ... }`, falling
  back to the game's instruction; codes of several options at one address are tried latest
  first;
- writes to data run in the program's code engine every frame while the option is on, and
  main.dol's values there are written back when it is turned off (`restores` in
  staged.json).

The generated code holds the options (`PPCRegionCode::options`: id, name, group, about,
credit, the codes as text, the bytes to put back) and the inserted codes' words, which the
program writes at their cave addresses (80001800-80003000, the code handler's area; the
build warns past it): some codes read data from their own PowerPC (`bl` to a `blrl` just
before the data). The recompiler also handles a code calling a routine of its own (`bl`
inside the code, `blr` back to it) and jumping back into the hooked function by address
(`lis`/`ori`/`mtctr`/`bctr` to a label instead of an indirect jump). At the start of each
frame the program applies the switches (`g_ppcOptions`), puts data back for options turned
off and runs the enabled options' data writes (`runtime/gecko/gecko.cpp`). A TAS script
switches an option with `option <id> on|off` (docs/tas.md).

An option that changes how something is set up (a HUD built at the start of a match) shows
from the next time the game sets that up; the option's `about` should say so.

## Code mods

A recompiled game never reads its instructions from memory, so a mod that changes the
game's code only works if the build includes it. `tools/build_generated.py --mod <folder>`
(repeat it for several mods, in load order; `tools/stage.py` takes the same option) builds
the mods' code parts into the program. `python tools/code_mods.py <folder>` shows what a mod
folder has without building anything. The rules for what counts as a code part are in
`tools/code_mods.py` and `runtime/mods/code_mods.cpp` (the same rules on both sides):

| Part | Where in the mod folder | What the build does |
|---|---|---|
| replacement main.dol | `sys/main.dol` or `main.dol` | the first one in load order replaces the release's main.dol |
| patches for main.dol | `main.dol.<bps\|ups\|ips\|xdelta\|vcdiff>`, or an unnamed `.bps`/`.ups`, top level or `patches/` | applied to main.dol in order (BPS and UPS check the file's CRC32, so an unnamed one only goes on the release it was made for) |
| code modules | a `.rel`/`.rso` file, or a patch named after one (`rel/aaa.rel.xdelta`) | the modded module is linked like the original and recompiled next to it (below) |
| Gecko codes | `gecko/*.gct\|txt\|ini` or a top-level `.gct` | added like `--gecko`; an `.ini` named for another game ID is skipped |
| C++ hooks | `hooks/*.cpp` | compiled into the program (below) |

A patch named after any other game file (`files/a.bin.ips`, `patches/b.tpl.bps`) isn't a
code part: the program applies it itself when it loads the file (`runtime/mods/mods.cpp`), no
build needed. An unnamed IPS or xdelta patch says nothing about its file and isn't used; a
`.ppf` is for disc images. The formats are read by `runtime/mods/patch_apply.cpp` (xdelta
with the xdelta3 library, every secondary compressor) and by `tools/patches.py` (BPS, UPS,
IPS, xdelta without or with LZMA secondary compression; the others through
`out/recomparch_patch`, the program's own code).

An optional `mod.json` can list them itself (`"code": {"dol", "patches", "gecko", "hooks",
"modules"}`, paths relative to the mod folder); then only what it names counts.

**Modded code modules.** For each module of the recipe (`"module"`, `"modules"`) whose file
a code mod replaces or patches (or the archive holding it, for `x.cvm:name`), `tools/stage.py`
makes the file as the program will load it (`modded_file`: the first replacement in load
order, then every mod's patches), links it at the same place and adds it to
`out/<game ID>/staging/staged.json` as `"<name>~<mod>"`. `Region.modules()` lists those after
the recipe's, so `tools/modules.py` and `tools/recomp.py` treat it like any module that takes
turns at one place: the program hashes the code in memory and runs the original's or the
modded one's recompiled code, whichever is loaded (also for a release's single `"module"`:
the modded one is tried when the code there isn't the original). A modded module whose code
is the same as the original's (only its data changed) needs nothing recompiled.

**Patched main.dol.** `tools/stage.py` applies the replacement and patches, then recompiles
the result like any main.dol. The data parts the patches changed are also needed at run
time (the game reads its data from the DOL loaded into memory), so the build writes the
changed byte runs into the generated code (`DolPatches` in `ppc_func_mapping.cpp`) and
`runtime/kernel/boot.cpp` applies them after loading the installed main.dol; the log says
"boot: patched main.dol in memory with N edits from the game build (code mods and Gecko
codes)". The install itself is never changed.

**Hooks.** A hook file includes `recomp_hooks.h` (`runtime/cpu/`) and names a function of
main.dol by its start address or by its name (from the function list or `game_addrs`):

```cpp
#include "recomp_hooks.h"

// runs before the game's function
RECOMP_HOOK_BEFORE(0x802A4D58, count_frames)
{
    st32(base, 0x80002F00, ld32(base, 0x80002F00) + 1);
}

// runs after it; ctx.r[3] is what it returned
RECOMP_HOOK_AFTER(VIGetRetraceCount, after_retrace) { /* ... */ }

// runs instead of it; RECOMP_CALL_ORIGINAL runs the game's own code
RECOMP_HOOK_REPLACE(0x8029D84C, my_time)
{
    RECOMP_CALL_ORIGINAL(my_time);
}

// a function of a code module: <module name>:<address or name>; it hooks the module's
// modded versions (<name>~<mod>) too, which sit at the same place
RECOMP_HOOK_BEFORE(dmo:0x805BC758, dmo_prolog) { /* ... */ }
```

The generator wraps a hooked function: the befores, then the replacement (or the
function, or the runtime's override of it), then the afters. The function's own code stays
available as `<hook name>_original` (`mod_originals.cpp`). Several mods can hook the same
function before and after; only the first replacement in load order is used, and the build
says so. Hook files are copied to `generated/<game>/mod_hooks/` (with `#line` so compiler
errors point at the mod's file).

**Telling the program.** The build records each code mod as `folder=fingerprint` (a SHA-1
over the mod's code parts) in the generated code. The Mods tab compares that with the mod
folder: **built in**, **changed, rebuild** (its code parts changed since the build) or
**needs a rebuild** (not in the build). The asset files of a code mod load like any mod.

**Rebuilding from the launcher.** The Mods tab's **Rebuild with code mods** (shown when the
code mods that are on differ from the ones built in) builds the game's code library again,
the same way as the launcher's **Build the game's code** (`runtime/cpu/game_build.cpp`): it
runs `tools/build_game_code.py --mod <folder>...` (mod folders in load order) with the build
kit next to the program, or, for a development build, the source folder it was made from
(`AppInfo::kSourceDir`). The Mods tab shows its progress bar; when it has worked the
launcher starts again and loads the new library. The button is greyed out, with the reason,
when neither the kit nor the source folder (with a Python) is there.

**Patches for a whole disc image.** The GameBanana installer (`runtime/mods/mod_install.cpp`)
installs code mods with a note that they need a build. A patch named after no game file and
not main.dol (for BPS/UPS: made for something larger than 64 MiB) is for the whole image:
`runtime/mods/image_patch.cpp` reads the user's image through nod as the plain ISO
(`Install_ReadIso`; the install records the image's path in `disc/source_image.txt`, and the
Mods tab asks for it when it is unknown), applies the patch in memory, opens the result with
`nod_disc_open_stream` and writes each file that differs from the install
(`Install_DiffIso`): `files/...`, and `sys/main.dol` when the program changed. Those files
are then sorted like any archive's. A patch that doesn't fit the image is tried on main.dol
(IPS, which has no checksums and reaches only 16 MB, the other way round). Several such
patches in one archive are variants: one mod folder each, and the ones that don't fit this
release are noted.

Memory: in memory this needs the image and the patched copy (2.25 images with xdelta's room).
On a PC with less than 12 GB of RAM (`ImagePatch_UseDisk`; a "12 GB" PC reports a little
less, so the line is 11.5 GiB), or when 2.25 images don't fit in three quarters of it, both
are files mapped into memory instead (`runtime/mods/file_map.h`: the system keeps only the
pages in use and writes the rest back to the file, not the page file): the image file itself
when it is a plain ISO, else a plain copy in a temporary file, and the patched copy in
another (deleted when closed). Every patch format writes through `PatchOutput`, a vector or
a mapped file. The progress line and the result say it was the slower way. An in-memory
pass that runs out of memory (other programs using it) is done again through files.
Measured on Black Knight's 4.4 GB image: 9.2 GB of private memory in memory, 0.42 GB
through files; under a 2-3 GB process cap (a Windows job object) both Thousand-Year Door and
Black Knight fall back and finish. `recomparch_mods_test --install ... --memory ram|disk`
forces one way. Tests: `python -m unittest discover -s tools/tests` (`test_patches.py`,
`test_code_mods.py`, `test_build_game_dll.py`), `recomparch_patch_test` (the C++ patch code) and
`recomparch_mods_test` (patches in the disc overlay, the installer with a stand-in for the
image reader; `--install <archive> --image <disc image> --data <install> --game <ID>` does
it with a real image).

## The program's icon

`tools/build_generated.py` makes the game's own picture into `generated/<game>/icon/`
(`tools/game_icon.py`; not committed, it is the game's). `tools/build_game_dll.py` copies it
next to the game's code library as `game_code/<game>.ico` and `.png`, and the launcher and
game windows load it from there (`GameDll_IconPath`), so the program itself holds no
picture from the game. The Xbox cores put it in at configure time (`cmake/game_icon.cmake`).
Where the picture comes from:

- GameCube: `opening.bnr`'s 96x32 banner. It is a 3:1 strip, so it ends up letterboxed in the
  square icon; a recipe can take a square of it instead: `"icon": [{"crop": [x, y, w, h]}]`
  (a part without `texture` is the game's own picture; `crop` works on any part).
  Thousand-Year Door takes Mario's face: `[{"crop": [4, 0, 32, 32]}]`.
- Wii: the Wii Menu icon's pictures (`opening.bnr` → `meta/icon.bin` → `arc/timg/*.tpl`): the
  one named `logo` for the release's region, else the most colourful. When that is wrong
  (Black Knight keeps its logo in one texture with the Japanese subtitle), the recipe names
  the pieces: `"icon": [{"texture": "x.tpl", "band": 0, "regions": "EP"}, ...]`, stacked top
  to bottom (`band`: the n-th picture of a texture holding several above each other;
  `regions`: the game ID 4th characters it is for). `python tools/game_icon.py game/<ID>
  --list` lists the pictures.
- Xbox 360: the title picture in the header of the disc's `nxeart` package (its dashboard
  artwork; the picture is a plain PNG there). A game without `nxeart`: the title picture in
  `default.xex` (the title's XDBF resource), when that executable isn't encrypted; a
  "normally" compressed one is LZX-decompressed by `tools/lzx.py` up to the resource
  (`python tools/lzx.py --cab <file>` checks the decoder against a CAB made with Windows'
  `makecab /D CompressionType=LZX`). Nothing is decrypted. With neither, a build keeps the
  picture an earlier build made, else shows a plain grey disc.
- Xbox: `default.xbe`'s `$$XTIMAGE` (an XPR0 texture, DXT1/3/5 or ARGB).

## Adding a game

1. Install the disc: `out/recomparch_install <image> game/<game ID>`.
2. `python tools/new_game.py game/<game ID>` writes the whole recipe,
   `recipes/<console>/<game>/` (options: `--name`, `--title`, `--app-name`; `--help`):
   - `recipe.json` from the disc header and banner (the banner's title can be short, e.g.
     "Paper Mario": give `--title`), with the disc's symbol table if it has one (`files/*.sel`);
   - `releases.inc` with the console settings of the game ID's region, and the file list
     (`files_<id>.inc`, `tools/gen_file_manifest.py`);
   - `sdk_names.txt`: the analysis (`tools/analyze.py`) and Dolphin's signature database
     (`tools/sigdb.py`; `tools/data/totaldb.dsy`, else `out/totaldb.dsy`, downloaded from
     Dolphin's repository the first time; `--dsy <file>` or `RECOMP_TOTALDB` to use another
     copy). A recipe that becomes built-in drops it: the build gets the same names from
     `tools/data/totaldb.dsy` (check with a build before and after: the generated code must
     not change);
   - optional, by hand: a decompilation's symbols. If the game has a decomp-toolkit project
     (`config/<ID>/symbols.txt` and `splits.txt`, e.g. doldecomp/brawl), check its licence
     allows copying addresses (CC0 does), then
     `python tools/dtk_symbols.py import <its config/<ID> folder> recipes/<console>/<game>/symbols <install>`
     and set `"symbols": "symbols"` in `recipe.json`. Its function starts become analysis
     roots (main.dol and every `.rel` module whose file matches) and its names go into crash
     reports and a comment above each function's generated code (`// strcpy` over
     `fn_803FA280`; the C++ names stay `fn_<address>`, so a renamed function recompiles one file). Only addresses and names are
     kept, never code; a file whose sections or hash don't match is skipped;
   - automatic: symbol maps (`tools/symbol_maps.py`). A `.map` on the disc (`files/**/*.map`;
     many retail discs shipped the linker's map), in the recipe's symbol folder (licence
     permitting), or put in `out/<game ID>/maps/` (never committed: e.g. a Dolphin "Save
     Symbol Map" file or a riptl/wii-symbols list) gives function starts and names the same
     way. A map for another version of the game is refused (its starts don't land after
     function ends); `python tools/symbol_maps.py check <map> <main.dol>` tells before a build;
   - automatic, after playing: code the program had to run in its interpreter is noted in
     `recomp_discovered.txt` in the install (a notice in the corner of the screen tells the
     player to rebuild); the next `tools/build_generated.py` recompiles the main.dol
     addresses in it. That file stays on the machine that played, so copy its `main` lines
     into the release's `"main_entries"` in the recipe (and its `entry` lines into
     `"module_entries"`) for a fresh checkout to build the same code;
   - `game_addrs.txt`: the SDK functions and the variable the runtime needs, found by
     `tools/sdk_find.py`, which compares the game with every game that has a recipe and is
     analysed here: Dolphin's signature names, functions with the same code (branch targets and
     address immediates masked), and the same position among neighbours both games have
     (tiny functions like `VIGetRetraceCount`, other SDK versions). `OSExceptionTable` is the
     small-data variable the same exception code reads. `KPADReadCore` (the runtime hands
     KPAD its Wii Remote samples there) is also found by what it calls: the last function
     that calls `WPADProbe` at or before the first one that calls `WPADSetSamplingCallback`
     (KPAD's reset); in the 2007 KPAD that is `KPADRead` itself, in the 2009 one `KPADReadEx`
     a few functions earlier. Kirby's Epic Yarn's KPAD matches no reference's code, and the
     position hint alone had named `SCGetWpadSpeakerVolume`, so the game never saw its remote.
     Each line says how it was found.
     Lines marked `(check)` are a position match without the same code; `????????` is a
     required one not found (`tools/game_addrs.py` stops until it is filled in); optional ones
     that are only likely are written as comments to look at. Libraries the game doesn't use
     (the GameCube pad on a Wii game that never reads it, WPAD on a GameCube game) are left out.
   - `hooks.json` (empty) and `mod_regions.inc`.
3. `RECOMP_GAME=<game> python tools/build_generated.py`, then build `-DRECOMP_GAMES=<game>` for
   its standalone program (or with all games).
4. `python tools/new_game.py --probe <game>`: runs the new program for 20 seconds
   (`--seconds`), minimized and muted, with an empty save folder of its own, pressing A now
   and then, and reads its log. Code modules the game links soon after it starts are added
   (see "Code modules" below: many at one place from a folder of `.rel` files are written
   into the recipe as with `--modules`; one module through the memory dump the program saves
   by itself), interpreted code and crash reports of the run are listed, and
   `build_generated.py` runs when something changed: rebuild and probe again until it finds
   nothing. Modules the game loads only later (a later area) are found the same way from any
   later run's log: `python tools/new_game.py --modules <game> <the program's log>`.
   Checked on Thousand-Year Door with the recipe's module list removed: one 45-second probe
   (it got to the opening demo, `dmo.rel`) wrote all 29 entries, the same as the hand-made
   ones; after the rebuild the next probe found nothing missing.
5. By hand, if wanted: game-specific addresses (frame-rate constant, probes for TAS scripts,
   player pointers) with their `hooks.json` patches, `motion_profile` and `input_actions`,
   and for a Wii game most people play with a GameCube controller (Brawl, Zero Gravity)
   `"controller": "gamecube"`, so a controller set to Auto is one. Without it Auto gives a
   Wii game a Wii Remote: every Wii game takes one, and linking the GameCube pad library
   (`PADRead`) doesn't mean a game plays with it (Metroid Prime 3 calls it but doesn't).

Checked Dec 1 2026 on the four games with recipes, each found with only the other three as
references: Thousand-Year Door, Super Paper Mario and Zero Gravity come out the same as their
hand-written `game_addrs.txt` (the two Wii games with one `(check)` each, WPADInit, which was
right). Black Knight gets every required name; of its optional ones, WPADDisconnect and
WPADControlDpd are written as "possible" comments with the right address among the
candidates, and WPADControlExtension, which no other game has, is missing. Super Paper Mario's
generated recipe built and booted (its own `motion_profile`, `input_actions` and module entry
are the parts written by hand or found at run time). Every game added makes the next one
easier to find: it becomes a reference too.

### Experimental games: a recipe made on a player's PC

The hub also plays a disc it has no recipe for (`runtime/install/local_games.h`). The
installer puts it in `games/<its title in CamelCase>/game/<ID>/`. The program makes its
`GameInfo` and release from the disc header: recipe name `x` + the game ID's first four
characters (`xggte`), the region's console settings from the game ID, and no file list. The
launcher's **Try building it** runs `tools/build_game_code.py --new-game <install>`. That
first runs `tools/new_game.py <install> --local`, which writes the recipe to
`games/<folder>/recipe/` (with `"short"` and `"experimental": true` in recipe.json;
`tools/recipes.py` finds it there, `RECOMP_HUB_GAMES` when the scripts aren't next to the
program). It then builds as usual and, on the first build (`--probe-exe`, the launcher passes
itself), runs `tools/new_game.py --probe` with the hub's program: about 20 seconds with its
own log (`--log`), save folder and a TAS that presses A. Code the game loads while running
that no module covers makes the program save a memory dump (the hub's `module_dump/<ID>/`,
which `tools/regions.py` reads). The probe reports "changed", and the build reads and compiles
again, which turns the dump into the module's entry. After any build, a dump turned into a
module has its `pending.txt` renamed to `included.txt`; one the build couldn't use goes to
`unused.txt`, and isn't saved again for the same code. The launcher offers **Build it again**
while a `pending.txt` is there, for code that only turns up later in play. In `--local` mode nothing is downloaded: the signature
database is the build kit's `tools/data/totaldb.dsy`. The references are the SDK masters
(below): from the reference pack `tools/data/sdk_refs.json` (`tools/ref_pack.py`; hashes, no
game code), or from the master's game itself when the player built it in the hub
(`games/<game>/build/out/<id>/functions.json`). After adding or changing a master, run
`python tools/ref_pack.py --check` so it becomes a reference for everyone.
Required addresses it can't find are commented out rather than stopping the build; an
address name no built-in game uses is left out at run time (`runtime/region.cpp`).
recipe.json records the search that made it (`"finder_version"`, `tools/sdk_find.py`
`VERSION`). When the search improves, raise `VERSION`: the next build of each experimental
game makes its recipe again (`tools/build_game_code.py` `recipe_outdated`), keeping what was
added to recipe.json since (the probe's `"modules"`). Recipes not marked experimental are never
remade.
The hub shows such a game as "Update available" (`runtime/cpu/game_build.cpp`
`GameBuild_RecipeOutdated`, whose `kSdkFinderVersion` is kept equal to `VERSION`).

Every build, of any game, also runs the search on the disc it builds and fills in what that
release's column of `game_addrs.inc` lacks (`tools/game_addrs.py` `release_addrs`): a release
whose files weren't here when the `.inc` was made (its column has 0), or a name the runtime
gained after the recipe was written. Only what the search is sure of and has evidence of its
own counts (a signature, the same code, a confirmed position, an anchor such as
WPADControlLed's place between WPADIsMotorEnabled and WPADSaveConfig), never agreeing position
hints alone, and what the recipe says always wins. The build log says what was filled in
("filled in from its own code"); the result is kept in `out/<id>/sdk_fill.json`. A name the
recipe leaves out stays out unless the search finds it on that evidence (Super Paper Mario's
OSPanic, which only agreeing hints point at, isn't filled in); if it ever fills one in wrongly,
write that name with its right address in `game_addrs.txt`.

### SDK masters: one set of SDK addresses per SDK build

The SDK functions the runtime replaces are the same code in every game linked with the same
SDK build; only their addresses differ. So their addresses are written down once per SDK
build, in `recipes/sdk_masters/<build>.txt`, for one game that stands for it: `@build` (the
OS library's build string in its main.dol, e.g. `OS Sep 7 2007 02:14:12 (0x4199_60831)`;
the toolbox's `recomp/sdk_builds.py` lists them per game), `@from <recipe> <game ID> <hub
folder>`, `@console`, then `game_addrs.txt`-style lines with how each was found. These are
the references `tools/sdk_find.py` compares a game with (`load_masters`), what the reference
pack is made from, and their names are part of the runtime's address names (CMakeLists.txt).

Two kinds of master, which vote differently (`sdk_find.py`, the note at `SAME_BUILD_EV`):
- the hand-checked ones, whose game is a recipe in `recipes/` (six: Melee, Thousand-Year Door,
  Super Paper Mario, Zero Gravity, Brawl, Black Knight), vote for every game as before;
- the ones made from hub games (Dec 9 2026: 18, one per SDK build with a build string the
  hand-checked ones don't cover; `@from <its experimental recipe's short name> <ID> <hub
  folder>`; only the names the search found in that game with the same code as a hand-checked
  master's) vote only for games of their own SDK build. Elsewhere their votes would only repeat
  the hand-checked ones, and many repeats out-voted a signature or the other console's masters.
For a game of the same SDK build as a master (the same `@build` string), that master's position
decides on its own (score 20): the same library, laid out the same. It fixed the old GameCube
games' `PADReset` (Teenage Mutant Ninja Turtles, Midway Arcade Treasures, whose "PADReset" was
its PADRecalibrate) and Collector's Edition's `PADRead` (on PADInit). An anchor (a function that
prints its own name, what `KPADReadCore` calls and compares with 3) still outweighs it.
Masters made from hub games are made with the toolbox's `recomp/hub_masters.py`; their games must
be installed in the hub (`RECOMP_HUB_GAMES`) for `tools/ref_pack.py` to remake their pack entry
(else the old entry is kept). Weighing every reference by console and build date instead was
tried and dropped: it lost results the hand-checked masters agree on.

A recipe's `game_addrs.txt` then holds only what is its own: game-specific addresses
(Black Knight's probes) and an SDK address only where the build's own search
can't be trusted with it. Every build finds the rest in the release itself (above).
`python tools/recipe_guard.py [game ...] [--hub build/dev-hub/out]` checks each built-in
recipe against the releases installed here: `LEAVE OUT` for a line the search gives the
same address for in every release (all of them installed), `WRONG`/`LOST` for an SDK name
the recipe leaves out that the search fills in differently from the game's master (mapped
to its other releases like a recipe line) or not at all, `MASTER` where the recipe and its
master disagree; exit 1 on any of them. A line with a release that isn't installed can't be
checked and stays (Black Knight's PAL and Japanese discs: all its SDK lines stay). Run it
after changing `tools/sdk_find.py`, a master or a recipe; a new built-in game: add a master
if its SDK build has none, run `tools/ref_pack.py --check`, then leave out what the guard
says. Done Dec 9 2026 for Brawl, Melee, Super Paper Mario, Thousand-Year Door and Zero
Gravity: their generated code was the same before and after (every function body, and the
same addresses in each release, only listed in another order).

Its crash reports carry `recipe/`, and the player can send them (README, crash reports). To
make such a game a real one, start from that recipe: put it in `recipes/<console>/<name>/`,
drop `"short"` and `"experimental"`, and continue as above (`releases.inc`, the file list,
`(check)` lines, the probe run).

## Code modules (code the game links at run time)

Some games load part of their code from a module file and link it with the SDK's `OSLink`
(Zero Gravity: `_MAIN.REL` inside `Image2.cvm`). That code isn't in `main.dol`, so it runs in
the interpreter (slow) until it is recompiled.

**`.rel` files in the install: nothing to do.** Every `.rel` file of the install that no
`"module"`/`"modules"` entry names is recompiled for any load address by
`tools/rel_modules.py`, which `tools/build_generated.py` runs (Brawl: its 126 fighter, stage
and menu modules, which the game puts wherever its memory allows). Each is linked at a
stand-in address; the instructions whose values the game's linker fills in when it loads
the module (addresses of the module's own data, calls into other modules) read those values
from memory while they run, and the module's own code addresses add where it really is. The
program finds each module in the OS's module list, checks its code (the hash leaves out the
words the linker fills in) and uses the recompiled code, or the interpreter if it differs.
No memory dump, no addresses to write down. `"relocatable_modules"` in `recipe.json` can
limit it to some install folders (`["files/module"]`) or turn it off (`false`).

**`.rso` files in the install: nothing to do either.** The Wii's RSO modules (linked by
symbol name; Metroid Prime Trilogy's game code is ~165 of them) are done the same way: each
program gets the `.rso` files whose static module (the `.sel` next to them) is its own, and
the program finds a linked one by its header in memory (there is no module list for them).
A `.rso` that `"home_menu_rso"` or a `"module"` entry names keeps its one place (below).

**Modules a game unpacks or decrypts itself: found on the first run.** The SDK's `Link()` gets
every module exactly as it was loaded, so the program saves one that no build recompiled there
(`modules_from_memory/` in the install) and the next build recompiles it like any `.rel` file. Each
build finds `Link()` by its code (`tools/code_patterns.py`), in any game.

The rest of this section is for modules inside archives (`.cvm`), compressed modules and a
HOME menu `.rso` named in the recipe, which are recompiled at the one place the game puts them. Where the game
places such a module depends on its memory use, so it is found once per release, then every
build links it from the install by itself:

1. Run the game once with `RECOMP_DUMPMEM1=1` (MEM1 is written to `mem1_dump.bin` next to the
   exe on the first call into code that isn't recompiled) and copy that to
   `out/<game ID>/mem1_dump.bin`.
2. `RECOMP_GAME=<game> python tools/rel_dump.py <game ID>` prints the release's `"module"`
   entry: `base` (where the module file is loaded), `bss` and `code_hash`. Add it to the
   release in `recipe.json` with `"file"`: the module's path in the install, or
   `"files/<archive>.cvm:<name>"` for a file inside a CRI archive (`tools/cvm.py` lists them).
3. From then on `tools/build_generated.py` links it with `tools/rel_link.py` (no dump) and
   stops if the result doesn't hash to `code_hash`. The memory dump can go.

`python tools/rel_link.py <module.rel> <base> <bss> --verify <mem1_dump.bin>` compares the
build-time link with the dump section by section.

`.rso` modules (Black Knight's HOME menu, `files/hbm_part.rso`) link by symbol name against
the disc's symbol table (`symbol_file`, a `.sel`), and live in MEM2: take the dump with
`RECOMP_DUMPMEM2=1` (written to `mem2_dump.bin`), copy it to `out/<game ID>/mem2_dump.bin` and
run `tools/rso.py <game ID>`, which prints the entry. It has one more value, `stubs`: calls
from MEM2 can't reach `main.dol` directly, so the game writes a 24-byte jump stub per
exported symbol into a block below the module (`tools/rso_link.py` explains the layout).
`python tools/rso_link.py <module.rso> <base> <bss> <stubs> <.sel> <main.dol> --verify
<mem2_dump.bin>` checks it.

A release without a `"module"` while another release of the same game has one gets a
warning from `tools/build_generated.py`: it surely links the same module, which would then
be interpreted.

**Without anyone taking a dump by hand:** when a release without a module entry runs such
code, the program saves the dump itself (`module_dump/<game ID>/mem1_dump.bin` or
`mem2_dump.bin` next to the program, with a `pending.txt`), and the launcher tells the
player that part of the game runs slower and that rebuilding fixes it. The next
`tools/build_generated.py` finds that dump, works out the entry (for a `.rel` it also finds
which file in the install it is, inside `.cvm` archives too, by linking each candidate and
comparing the hash), saves it as `out/<game ID>/module.json` and uses it like a recipe
entry from then on. That file holds addresses and a hash only, so it can be shared and
pasted into the recipe for everyone.

**Many modules taking turns at one place.** Thousand-Year Door links one `.rel` per area
(29 in `files/rel/`), each in turn at the same address. The release lists them as
`"modules"`: entries like `"module"`'s, each with a `"name"`. `tools/modules.py` links,
checks and analyses each on its own into `out/<game ID>/modules/<name>/`, and each is
recompiled with its own functions (`fn_<ns>_<name>_<address>`). The runtime knows which one
is linked by the code in memory: after the game's module list changes, the first call into
the modules' range hashes the candidates at that address and uses the one that matches
(none matching: the interpreter). One memory dump, or the log's `linked module id ... at
...` line (the program logs every module it sees linked), gives the load address and `.bss`
of one module; when the game puts all of them there,
`RECOMP_GAME=<game> python tools/modules.py --rel-entries <game ID> <base> <bss>` prints the
entries for every `.rel` in `files/rel`, and `python tools/new_game.py --modules <game>
<log>` reads `<base>` and `<bss>` from the log line (the `.bss` address is the section of the
`.bss`'s size) and writes the entries into `recipe.json`. A module that turns out to be
loaded elsewhere only runs in the interpreter (its hash doesn't match), so a wrong guess
costs speed, not correctness.

## GameCube games

A GameCube disc is told apart by its header, and the runtime then looks like a GameCube to
the game: the boot ROM's low-memory globals instead of IOS's, the DVD driven through the DI
registers (`runtime/hw/di.cpp`), 16 MiB of ARAM behind the DSP, the GameCube version of the
AX sound microcode (`runtime/audio/ax_gc.cpp`) and a memory card in slot A whose saves are
`.gci` files in `<nand folder>/memcard/<USA|EUR|JAP>/Card A/`, Dolphin's GCI folder layout
(`runtime/hw/gci_folder.cpp`). A GameCube game reads its
controllers through PAD (`PADRead` etc. in `game_addrs.txt`). Its main.dol starts at
0x80003100. The disc is installed like a Wii disc (`recomparch_install`).

## Xbox 360 games (`cores/x360`)

Built on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) (BSD-3-Clause, derived
from Xenia): its codegen turns a title's `default.xex` into C++ and its runtime supplies the
360 kernel, XAM, the Xenos GPU (D3D12/Vulkan), XMA audio and input. `cores/x360` is its own
CMake project (ReXGlue's packages use clang's GNU-style driver, C++23 and the DLL C runtime,
the launcher clang-cl and the static one), which the main build builds as an external
project with the same pinned LLVM (`cmake/cores.cmake`, `-DRECOMP_BUILD_CORES=ON`).

1. Get the SDK's source: `python tools/fetch_cores.py rexglue` clones ReXGlue 0.15.0 from its
   official repository at the pinned commit and applies `cores/x360/patches/rexglue/`; the
   main build then builds and installs the SDK into `build/<preset>/cores/rexglue-install`.
   (By hand, `cores/x360` also builds against any installed 0.15 SDK, `REXSDK_PREFIX`, or its
   source, `REXSDK_DIR`.)
2. Install the game from the launcher (Install from a disc image..., or Install a game... in the hub)
   or with `out/recomparch_install <image> game/<release id>`. Either takes an ISO of the
   disc (a full dump or an XISO) or the `default.xex` of an already extracted game folder,
   reads the title ID from `default.xex` and finds the recipe's release with that
   `title_id`; a release whose `title_id` is still empty takes any Xbox 360 disc, so the
   first dump can be installed before its title ID is known (then put the title ID, which
   the installer prints and writes into `game/<id>/recomparch_release.txt`, into the
   recipe). The release id is the install folder, `game/<release id>/`. (ReXGlue's own
   `rexglue vfs dump` also works and additionally reads STFS and SVOD packages; add a
   `recomparch_release.txt` holding the release id so the launcher sees the install.)
   ReXGlue as patched here reads only executables that aren't encrypted. A disc's
   `default.xex` normally is, so the installer stores it decrypted, with the Xbox 360
   executable key the player supplies (`runtime/install/player_key.h`, `xex_plain.h`: asked
   for once, checked by its hash, kept in `keys/` next to the program). Building and playing
   never need the key, and a `default.xex` that isn't encrypted never does. A game installed
   by an older version is changed over the same way the first time it is built or played.
3. The recipe, `recipes/x360/<game>/`: `recipe.json` (`"core": "core_x360"`, `app_name` is
   the program's name: letters, digits and `_`; `releases`: `id`, `name`, `title_id`),
   optional `manifest.toml` (what codegen needs beyond its defaults:
   `[entrypoint.functions]` for functions it can't find, jump tables; see ReXGlue's Project
   Manifest reference) and optional `hooks/*.cpp` (the game's own code).
4. `cmake --preset windows-clang -DRECOMP_BUILD_CORES=ON` (`linux-clang` on Linux), then
   build (`--target cores` builds only the cores). `cores/x360/game.cmake` writes a ReXGlue project for every installed game into the build
   folder and adds it; codegen runs as part of the build. The first run usually stops in
   codegen with unresolved calls: add those functions to the recipe's `manifest.toml` and
   build again. `recomparch_x360_check` is always built and shows the compiler and SDK work.
   The game's console family library is built into
   `out/cores/x360/<app_name>/recomparch_x360.dll` (`RECOMP_X360_OUT_DIR`), with ReXGlue's
   DLLs and the game's own program (`<app_name>.exe`) one folder up, next to the launcher's
   exe in `out/`.
5. Start it from the launcher (the main build, which lists every Xbox 360 recipe): Play loads
   the library into the game's hub child (`cores/x360/host/x360_family.cpp`, the "x360"
   family of `runtime/family/family.h`), so the game plays inside RecompArch's process, drawn
   by its compositor, heard through its sound output, with its controller mappings and its
   log. Its settings are the hub's: the shared ones (VSync, the Xbox 360 internal resolution
   `xbox_scale`, rumble...) and the Xbox 360's own rows (`cores/x360/host/x360_settings.h`,
   `[x360]` in config.ini), which the family writes into ReXGlue's settings registry before
   ReXGlue reads its own config file; the rows that can change while playing are applied again
   when the hub saves them. Its saves, content and profiles are in `games\<Name>\saves\`
   (ReXGlue's `app.user_root`), its shader caches in `games\<Name>\cache\`, ReXGlue's own log
   in `games\<Name>\logs\`; saves the game's own program kept in `<app_name>\user\` are moved
   there the first time. Reset restarts the title in the same process.
   The program itself is the core's standalone entry, a developer's tool:
   `<app_name> --title.game_root=game/<release id>` runs it with ReXGlue's own window,
   controllers and settings overlay (F4), and `RECOMP_DEV_OWN_PROGRAM=1` makes the launcher's
   Play start it instead of the library (runtime/external.h). Players never get it.

Linux (batch 11 of the Xbox cores plan): the same steps with the `linux-clang` preset. The
game's family library is `out/cores/x360/<app_name>_family/recomparch_x360.so` (`_family`
because the program is `out/cores/x360/<app_name>` there, with no `.exe`; it finds ReXGlue's
`.so` files one folder up through its run path). ReXGlue renders with Vulkan (the row
`x360.graphics_api` has no Direct3D 12 there), and the game is drawn in a window of its own
(Linux has no drawing inside the hub's window yet) by the compositor's Vulkan path
(`runtime/family/compositor_vulkan.cpp`): a graphics card that can share images and timeline
semaphores between two Vulkan devices (VK_KHR_external_memory_fd and _semaphore_fd) hands each
frame over as file descriptors (ReXGlue patch 0002), one that can't (Mesa's software lavapipe,
as in WSL) copies each frame through memory (patch 0030). The hub's game process loads the
library into the global symbol scope (one operator new / delete for every C++ library:
`runtime/family/family_host.cpp` says why) and plays it on a game thread while the main thread
keeps the window's events (`runtime/main.cpp`).

Android (work in progress, batch 12 of the Xbox cores plan): the same core builds for the
Android app (arm64-v8a) with the NDK's clang, as the app's own library does. Configure the app's
library as `tools/package_android.sh` does (the NDK's toolchain file, `ANDROID_ABI=arm64-v8a`,
`ANDROID_PLATFORM=android-33`) and add `-DRECOMP_BUILD_CORES=ON`: ReXGlue (with patch 0010,
`cores/x360/patches/rexglue/`, for Android's C library) and its libraries, the self-test and
the family code build; CI does this in its `android` job. A game's family library
(`out/cores/x360/<app_name>/recomparch_x360.so`; Android has no separate programs) also
needs codegen, which runs on the PC: pass `-DRECOMP_REXGLUE_HOST_TOOL=<rexglue>`, the codegen
tool of a Windows or Linux build of the same patched SDK (`build/<preset>/cores/rexglue-install/bin/`).
`tools/package_android.sh -x` builds an APK with ReXGlue's libraries (and the NDK's
`libc++_shared.so`) in it. In the app an installed Xbox 360 game shows "Import game code": pick
the game's `recomparch_x360.so` copied to the phone, and the app puts it where the game loads it
(`<app files>/cores/x360/<app_name>/recomparch_x360.so`, runtime/external.h). The app does not
build an Xbox 360 game's library itself (yet). Pictures reach the app's screen through the same
compositor as on Linux (`runtime/family/compositor_vulkan.cpp`), in AHardwareBuffer images the
compositor makes for ReXGlue (patch 0040), or as pixels in memory on a phone whose driver can't
share timeline semaphores. Not run on a phone yet (batch 12).

**Testing without a game or a key.** `python tools/x360_test/make_program.py <folder>` makes our own
test program, a `default.xex` that isn't encrypted (recipe `recipes/x360/owntest`). Choose it in the
hub's **Install a game...**, build it and play it like any game: it shows a moving picture and the four
controllers, plays a tone, saves with A and ends with Start, and says in the log what it does (lines
with `owntest:`). With `--auto` it saves and ends by itself; put in `game/OWNTEST_X360` before the build,
`out/cores/x360/RecompArch_X360Test` is made, and `tools/x360_test/check.py` runs it without a graphics card
and checks what it says (CI does this on Windows and Linux).

`cores/x360/` and `recipes/x360/` are under the MIT licence (their LICENSE files); while they
stay MIT they don't take code from `runtime/` or `tools/` (GPL).

## Original Xbox games (`cores/xbox`)

Built on [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) (MIT; its APU library from
xemu is LGPL-2.1-or-later): a Python pipeline (Python 3.10+ with `capstone`) turns a game's
`default.xbe` (x86) into C, and its runtime libraries supply the Xbox kernel, the graphics
chip, the APU and input (Direct3D and DirectSound are the game's own, recompiled with it).
Version 0.18.0 is the one this was set up with, and only the files the core needs of it are
fetched: `cores/xbox/toolkit-files.txt` lists them. A new patch in `cores/xbox/patches/` for a
file that isn't listed adds it there. `cores/xbox/toolkit/` holds the files RecompArch has
instead of the toolkit's: the reader of the XBE's header, and the kernel's function names, which
come from nxdk.

1. Install the game from the launcher or with `out/recomparch_install <image> game/<release id>`
   (an ISO of the disc or the extracted folder's `default.xbe`; the title ID comes from the
   XBE certificate and picks the release by its `title_id`).
2. The recipe, `recipes/xbox/<game>/recipe.json`: `"core": "core_xbox"`, `app_name`,
   `releases` (`id`, `name`, `title_id`) and `extra_sections`: the code sections besides
   `.text` that the pipeline must translate too. The XDK libraries a game links statically
   are sections of their own (`D3D`, `DSOUND`, `XGRPH`, `XPP`, ...); the pipeline's
   disassembler names the ones calls go into ("Add it with --extra-sections ..."). Optional
   `hooks/*.c`: the game's own replacement functions.
3. `python cores/xbox/generate.py <game> --toolkit <xboxrecomp clone>` runs the pipeline on
   the installed XBE (parser, disassembler, calling conventions, recompiler) and writes the C to `out/xbox/<game>/gen/`. It is the game's own code, so it
   never goes into the repo. Sonic Riders: 7,244 functions, 1.2 million lines, under two
   minutes.
4. Build it with the main build (clang-cl of the pinned LLVM, as the launcher; MSVC's cl
   ran for over 25 minutes on one generated file without finishing, clang-cl compiles it in
   seconds):

   ```
   python tools/fetch_cores.py xboxrecomp      (xboxrecomp 0.18.0 at its pinned commit + cores/xbox/patches)
   cmake --preset windows-clang -DRECOMP_BUILD_CORES=ON
   cmake --build --preset windows-clang --target cores
   ```
   (from a Developer PowerShell; `cmake/cores.cmake` builds `cores/xbox` as an external
   project). The generate step above takes the same folder as `--toolkit`
   (`python tools/fetch_cores.py --print-dir xboxrecomp`). The program, `out/cores/xbox/<app_name>.exe`, is the game's host
   (`cores/xbox/host/main.c`, xboxrecomp's template with the game folder from `--game
   <folder>`) linked with the generated code and the toolkit's libraries; it logs to
   `<app_name>.log` next to itself (`RECOMP_CONSOLE=1` shows a console instead). The same
   objects also make the game's console family library,
   `out/cores/xbox/<app_name>/recomparch_xbox.dll` (`cores/xbox/host/family.c`, the "xbox"
   family of `runtime/family/family.h`): the launcher's Play loads it into the game's hub
   child, so the game plays inside RecompArch's own process, drawn by its compositor, heard
   through its sound output (mute and level meter included), with its controller mappings and
   its log (the program's lines appear there with `xbox:` in front). Its settings are the
   hub's: the Xbox's own rows (`cores/xbox/host/xbox_settings.h`, `[xbox]` in config.ini:
   renderer (software, or the graphics card with Vulkan: `cores/xbox/gpu/`), texture filtering, widescreen, renderer threads, 3D sound) become xboxrecomp's switches
   before the boot (a switch already in the environment wins). The library keeps the game's
   saves in `games\<Name>\saves\` (copied once from `%LOCALAPPDATA%\xboxrecomp`, where the
   program keeps them; copied, not moved, because that folder holds every Xbox game's saves).
   The program is the core's standalone entry, a developer's tool (`RECOMP_DEV_OWN_PROGRAM=1`
   makes the launcher's Play start it instead of the library; it reads its controllers with
   XInput itself).
5. Start it from the launcher (Play), or the program directly (`--game <install>`). Bringing a
   game up is iterative from here: `docs/GETTING_STARTED.md` in xboxrecomp's repository (steps 7
   to 9; not fetched) describes reading the log and adding overrides.

What the host sets up by itself (`cores/xbox/host/boot.c`, shared by the program and the
library; xboxrecomp's switches are all opt-in, and a value already in the environment wins):

- One CPU, as on the Xbox: the title's threads run on one host core (`RECOMP_GUEST_CPUS`;
  core 2 when the PC has more than two). Titles rely on one processor's ordering: Sonic
  Riders parks worker threads with `NtSuspendThread` and wakes them with `NtResumeThread`,
  and on several cores a wake could come before the park and be lost. On that core the
  title's threads keep their own order but rank above the PC's ordinary threads (toolkit
  patch 0011; `RECOMP_GUEST_PRIORITY=host` for the old way): a worker below normal got next
  to no time on a busy PC, and loading never ended. A resume of a lower-priority thread
  takes effect when the resumer next waits, as on the console.
- From the XDK libraries the game linked into its XBE (its section names): `DSOUND` turns
  on the emulated APU (`RECOMP_AC97_READY`); `D3D` turns on the pushbuffer executor
  (`RECOMP_PB_EXEC`), paced vertical blanks (`RECOMP_VBLANK=paced`) and events the title
  builds itself (`RECOMP_TITLE_KEVENTS`, which D3D's vertical-blank wait uses).
- `D3D` also gets its GPU semaphore followed: D3D's fence wait spins on the word at
  `[device+0x30]` until the GPU catches up, and the pushbuffer executor writes that word
  only once it is named with `nv2a_pb_set_semaphore_target()` (xboxrecomp
  `docs/technical/d3d8ltcg-device-context.md`). The host finds D3D's global device pointer
  in the XBE (the absolute address the `D3D` section's code loads most; Sonic Riders:
  `0x001DCC78`, 134 loads, next 99) and a small thread follows `[device+0x30]`, logging
  `[D3D] device ... GPU semaphore at ...`. `RECOMP_D3D_DEVICE=<hex>` names the pointer by
  hand (`=0`: off); check a new game's log for that line.
- `XPP` (the game's own XInput, which drives the USB controller itself) turns on the USB
  controller model (`RECOMP_USB`), contiguous memory placed past the XBE image
  (`RECOMP_CONTIG_AVOID_IMAGE`: inside the image the controller read its descriptors from
  the image and the pad never enumerated) and the one-CPU dispatch gate
  (`RECOMP_DISPATCH_GATE`: without it each USB transfer waited out the interrupt hold-off,
  1/6 of the frame rate; with it the same frame rate as with USB off).
  `RECOMP_NO_XPP_DEFAULTS=1` leaves all three off.
- Indirect-call feedback: every run writes `icall_targets.dump` (and `icall_sites.dump`)
  into the game's folder, and the next `generate.py` merges them into
  `out/xbox/<game>/icall_targets.json` / `icall_sites.json` and seeds the function search
  with them, so calls into code the static sweep missed become recompiled functions.
- `RECOMP_MUTE=1` plays no sound (test runs). The hub passes its own `--mute` / `--hidden`
  on to the program it starts; the Xbox 360 programs then run with `apu.driver=none` (no audio
  device at all), the Xbox programs open no XAudio2 / waveOut device.
- `RECOMP_TEST_WINDOW=1` (Windows, test runs on a PC somebody is using) opens the hub's window,
  and a game's own, on the second monitor and never gives it the keyboard focus; with one
  monitor it opens beside the desktop. If it is activated all the same (its taskbar button, Alt+Tab,
  another program), it hands the focus back and the log says so.
- `RECOMP_TEST_CRASH=<kind>:<seconds>` (Windows) makes the game's own thread crash that long after the
  start, to see that a crash report comes of it: `fault` (a bad write), `overflow` (the stack runs
  out) or `frame` (a big stack frame nothing probed, then a bad write); any console
  (`runtime/platform/win32/crash.cpp`, `stack_reserve.h`).

### Original Xbox on Linux

So far (batch 11 of the Xbox cores plan) xboxrecomp's POSIX runtime builds on Linux with the
pinned clang (`cmake --preset linux-clang -DRECOMP_BUILD_CORES=ON`; packages: SDL2, OpenGL with
libepoxy, OpenSSL, as `.github/workflows/ci.yml` installs them), with RecompArch's
patches (0009 gives the POSIX platform layer `GetThreadId`, which 0002 uses), and
`recomparch_xbox_check` links it, kernel included; CI runs it. A game's console family library
is not built there yet (`cores/xbox/game.cmake` skips the games). What it still needs:

- `host/boot.c` on POSIX: xboxrecomp's platform layer instead of `<windows.h>` / dbghelp; a
  SIGSEGV/SIGBUS handler (SA_SIGINFO) in place of the vectored handler that hands trapped
  hardware-register accesses to `xbox_PosixMmioFault(ucontext, si_addr)` (APU, AC'97, USB)
  and passes every other fault on to the handler installed before it (RecompArch's crash
  handler); `setenv` for `_putenv_s`, `sysconf` for the processor count.
- `host/family.c` on POSIX (today all Win32): no stdout redirect (one C library for the
  host and the core: xboxrecomp's printed lines stay on standard output, or a line hook in
  xboxrecomp); pictures through `xbox_FramebufferSetPresentHook`, which the SDL window
  (`src/video/fb_present_sdl.c`) ignores today (patch 0006 is Win32 only there): the hook
  belongs in its `present_copy`, with the guest running on the calling thread instead of
  `xbox_HostWindowMain`'s window; controllers: POSIX `XInputGetState` / `XInputSetState`
  live in xboxrecomp's `win32_compat.c` (SDL game controllers), so the family can't define
  them as it does over `xinput.lib` on Windows: a pad hook there (a patch); pause: POSIX
  `SuspendThread` only counts (another thread can't be stopped at an arbitrary point), so
  a cooperative pause (a gate the guest threads pass at kernel calls / vertical blanks);
  saves: xboxrecomp's POSIX default folder copied once into `games/<Name>/saves`.
- One process with two SDLs: xboxrecomp uses SDL2, the hub SDL3, and both export
  `SDL_Init`, `SDL_PushEvent`... with different meanings. The Xbox 360 family is loaded
  into the global symbol scope (its C++ allocator); the Xbox family must not be, or its
  SDL2 calls bind to the hub's SDL3: load it `RTLD_LOCAL | RTLD_DEEPBIND`, or make sure the
  family never calls SDL2 (no window, no SDL audio, no SDL pads: the hooks above).
- `game.cmake`: the code object library position-independent, the library
  `<app_name>_family/recomparch_xbox.so` (the program is `<app_name>` there) linked with
  xboxrecomp's umbrella target; the guest registers stay thread-local in the one library
  (general-dynamic TLS in a dlopen'ed library: slower than in a program); the program itself
  needs a POSIX `main.c` (or is left out on Linux, as on Android for the Xbox 360).
- Generated code: `cores/xbox/generate.py` runs on Linux too (Python + capstone); the C it
  writes uses SSE intrinsics, fine on x86-64.


## Still Black Knight-specific (not yet per-game)

- `runtime/input/motion.cpp`: the sword swings only run for games whose `motion_profile` is
  `sword`; tilt and the pointer work for every game. A new profile means new code there.
- GameCube controllers: the PAD library is replaced (`runtime/input/pad_hle.cpp`) for games
  whose `game_addrs.txt` lists `PADInit`/`PADRead`/...; the SI ports themselves still
  report no controllers, so a game that talks to SI directly would see none.
- `tools/tas/missions/`: Black Knight's mission-start scripts go here; the folder is absent
  until they are written again (other games' TAS scripts live outside the repository).
- The README's detailed sections still describe Black Knight first. (The release
  workflow, which needed the upstream's private build-input repository, was removed.)
