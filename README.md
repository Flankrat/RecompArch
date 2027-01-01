# RecompArch

RecompArch turns console games into native PC programs. It doesn't emulate the console's
processor while you play. It reads the game's machine code once, translates it into C/C++ and
compiles that for your PC. That's **static recompilation**, the idea behind
[UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp), except that RecompArch wants to
do it for a lot of consoles from one program. Think of it as a RetroArch for recompiled games.
We're not there yet, and this page says how far each console is.

The CPU code is only the start. The game's own sound programs are recompiled too where we can,
and the rest of the console's hardware is being replaced with native code one library at a time
([docs/fully-native.md](docs/fully-native.md)). The aim is a game that runs as close to a real
PC port as your disc allows.

RecompArch started as a fork of
[yunophilia's BlackKnightRecomp](https://github.com/yunophilia/BlackKnightRecomp) and is
now its own project; see [CREDITS.md](CREDITS.md) and the
[licence history](docs/licence-history.md).

## You bring the games

RecompArch comes with no games, no BIOS or firmware and no console keys, and it never downloads
any of them. You use your own copy: your disc image or game file, and for the consoles that encrypt
their games, a key file that you supply (see [Key files](#key-files)). The game's code is built on your PC
from that copy. That also means the RecompArch folder ends up holding files from your games, so
keep it to yourself.

RecompArch is not affiliated with, endorsed by or sponsored by any console or game maker. The names
of consoles, games and companies here only say what works with what; they are trademarks of their
owners.

## Where each console is

For single games, look in the hub: it shows each game's status from our own testing. This is
where the consoles themselves stand on `main`.

These are in the hub and can be played:

| Console | How far | Runs on |
|---|---|---|
| GameCube, Wii | The furthest along. Sonic and the Black Knight plays from start to end, many other games start and run, and any GameCube or Wii disc can be tried. | Windows, Linux, Android (experimental) |
| Xbox 360 | Early. One game so far, Sonic Free Riders, which plays with controllers. | Windows, Linux. The Xbox 360 isn't in the Android app yet |
| Xbox (the original) | Early. Only games that have been added, Sonic Riders so far. | Windows, Linux |
| Game Boy, Game Boy Color | Experimental. Any `.gb` or `.gbc` file, no recipe needed. | Windows, Linux |
| Game Boy Advance | New and experimental, tested mostly with homebrew. Any `.gba` file, no recipe and no BIOS file needed. | Windows, Linux |
| Genesis / Mega Drive | New and experimental. | Windows, Linux |
| Master System, Game Gear, SG-1000 | New and experimental, tested mostly with homebrew. Any `.sms`, `.gg` or `.sg` file, no recipe needed. | Windows, Linux |
| NES | New and experimental, tested mostly with homebrew. Any `.nes` file whose cartridge board is known, no recipe needed. | Windows, Linux |
| SNES | New and experimental, tested mostly with homebrew. Any `.sfc` or `.smc` file of a plain cartridge or one with the Super FX or SA-1 chip, no recipe needed. | Windows, Linux |
| Virtual Boy | New and experimental, tested mostly with homebrew. Any `.vb` file, no recipe needed. In red or grey, for one eye, side by side, or for red and cyan glasses. | Windows, Linux |
| WonderSwan, WonderSwan Color | New and experimental, tested mostly with homebrew. Any `.ws` or `.wsc` file, no recipe needed. The picture turns for games that are held upright. | Windows, Linux |
| TurboGrafx-16 / PC Engine, SuperGrafx | New and experimental, tested mostly with homebrew. Games on cards (HuCards), any `.pce` file, and CD games (`.cue`, `.chd`, `.iso`) with your own System Card file. No recipe needed. | Windows, Linux |
| Nintendo DS | New and experimental, tested mostly with homebrew. Any `.nds` file that isn't encrypted, no recipe needed. The mouse is the finger on the lower screen. | Windows, Linux |
| PlayStation | New and experimental: homebrew works, from discs (`.cue`/`.bin`, `.chd`, `.iso`) and as programs (`.psexe`, `.ps-exe`), no recipe needed. One bought game has been tried so far, and races in it run; most need a PlayStation BIOS file. | Windows, Linux |
| Dreamcast | New and experimental, **homebrew only**: discs (`.gdi`, `.cdi`, `.chd`, `.cue`, `.iso`) and programs (`.elf`). No recipe and no BIOS file needed. Your own discs can be installed, but don't expect them to run yet. [What works and what doesn't](docs/players/consoles/dreamcast.md) | Windows, Linux |
| Sega Saturn | New and experimental: discs (`.cue`, `.chd`, `.iso`) and homebrew programs (`.elf`). No recipe and no BIOS file needed. One bought game tried so far, and it plays. [What works and what doesn't](docs/players/consoles/sega-saturn.md) | Windows, Linux |
| PlayStation 2 | New and experimental, **homebrew only**: programs (`.elf`) and discs (`.iso`, `.cue`, `.chd`). No recipe and no BIOS file needed. Your own discs can be installed, but don't expect them to run yet. [What works and what doesn't](docs/players/consoles/playstation-2.md) | Windows, Linux |
| PlayStation 3 | New and experimental, **homebrew only**: readable program files (`.elf`). Your own discs and downloads can be installed with your key file, but don't expect them to run yet. [What works and what doesn't](docs/players/consoles/playstation-3.md) | Windows, Linux |
| Wii U | New and experimental. Homebrew that is one `.rpx` file, and your own, legally dumped games as decrypted folders (`code`, `content`, `meta`). No recipe needed, and no key file for these. Twelve games have been tried so far, on Windows and only for their first minutes. Eleven play; the twelfth needs Nintendo's online service. Expect faults. Encrypted games can be installed with your key file; none has been played that way yet. [How to install one](docs/players/setup.md#wii-u) | Windows, Linux |
| Nintendo 3DS | New and experimental, **homebrew only**: programs that are one `.3dsx` file. No recipe and no system files needed. The mouse is the finger on the lower screen. Your own games can be installed, encrypted ones with your key file, but don't expect them to run yet. [What works and what doesn't](docs/players/consoles/nintendo-3ds.md) | Windows, Linux |
| PSP | New and experimental, **homebrew only**: programs (`EBOOT.PBP` with the files beside it, `.prx`, `.elf`) and discs (`.iso`, `.cso`, `.chd`) that aren't encrypted. No recipe and no system files needed. Bought games are encrypted and can't be installed. [What works and what doesn't](docs/players/consoles/psp.md) | Windows, Linux |
| PlayStation Vita | New and experimental, **homebrew only**: programs that are one `.vpk` file. No recipe and no system files needed. The mouse is the finger on the screen. Your own games can be installed with your key file and the game's licence file, but don't expect them to run yet. [What works and what doesn't](docs/players/consoles/ps-vita.md) | Windows, Linux |

Other consoles are still being worked on. The hub doesn't show them, and their games can't be installed.

## Platforms

Windows 10 and 11 (x64) run every console in the table above.

Linux (x86-64) and the Steam Deck get the same hub as a native program, with every console in the
table. The Windows build also runs under Proton or Wine. Details in [docs/linux.md](docs/linux.md).

Android 13 or newer, on a 64-bit ARM phone with Vulkan, has the hub as an app. It's experimental:
GameCube and Wii games work. The Xbox 360 isn't in the Android app yet, and neither are the other
consoles. See [Android](#android-experimental).

macOS on Apple silicon is being worked on but isn't in the releases yet.

## Getting started

If you just want to play, the [setup guide](docs/players/setup.md) and the other
[player guides](docs/players/README.md) walk through all of this step by step, with a page per
console. The short version:

1. Download the newest release from the
   [Releases page](https://github.com/Flankrat/RecompArch/releases) (pre-releases for now):
   `RecompArch-<version>-windows-x64.zip` for Windows, `RecompArch-<version>-linux-x86_64.tar.xz`
   for Linux and the Steam Deck, or `RecompArch-<version>-android-arm64.apk` for Android.
2. Extract it anywhere. The folder is the whole program, and it's portable.
3. Start `RecompArch.exe`. On the first start it asks for the key files of the consoles that
   need one. Skip that if you don't have those games; you can add keys later in Settings.
4. Add a game: **Install a game...** picks one disc image or game file. Or point the hub at a
   folder of them, click a game in the list and press **Install**.
5. Open the game's **Properties** and press **Build the game's code** (for a GameCube or Wii game
   nobody has added, **Try building it**). Your PC turns the game into a program it can run. That
   takes from under a minute (Game Boy) to half an hour (Xbox 360), once per game. (A Nintendo DS
   game needs no build: go on with **Play**.) On Windows
   everything it needs comes with RecompArch; on Linux, Xbox 360 games also want three packages
   from your system, and the hub tells you which.
6. Press **Play**.

Later versions come through the hub itself (**Help > Check for updates**); how an update is
checked is in [docs/signed-updates.md](docs/signed-updates.md). If an update was cut off and RecompArch
no longer starts, start RecompArch-Updater in its folder.

## Key files

Some consoles encrypt their games. Of the ones in the hub today that's the Wii, the Xbox 360, the
PlayStation 3, the Wii U, the Nintendo 3DS and the PlayStation Vita, and an encrypted PSP program needs one too; games for the others need no key, and neither does a game that is already
decrypted. For those that need one, RecompArch asks for a key file that you supply, by name. It checks the file's form (and, for the Wii and Xbox 360, that it is the right key) and keeps it in its `keys` folder. Which file each console needs, where it goes and how
the first-start page and Settings > Program > **Key files...** work is in the
[setup guide](docs/players/setup.md).

The current packages contain no console keys that we know of. Before a release they are searched for the known
Wii and Xbox 360 keys (`tools/check_packages.py`, which knows them only by their hashes). There is no such search
yet for the keys of the PlayStation 3, PSP, PlayStation Vita, Nintendo 3DS and Wii U. Yours is only used to decrypt a game, normally once while it installs. It never leaves your
PC or ends up in a log or crash report. We can't help you find one.

## Trying a GameCube or Wii game nobody has added

Each game we've added is a **recipe**, `recipes/<console>/<game>/` (see
[docs/adding-a-game.md](docs/adding-a-game.md)). Any other GameCube or Wii disc can still be
installed. It gets its own folder (`games/<its title>/`) and is listed as *experimental*.
**Try building it** works out a recipe for it on your PC from the installed disc
(`games/<title>/recipe/`, `tools/new_game.py --local`), then builds its code like any game's. Then
it runs the game for about 20 seconds, minimized and muted, to find code the game loads while it
runs, and if it finds some it builds again with that code. If more turns up later while you play,
the hub offers **Build it again** to add it.

Nobody has checked that recipe, so the game may not build, may not start, or may crash. If it
does, the hub offers to send the [crash report](#crash-reports), with the recipe in it, so the
game can be added properly. Every game you've built helps it find what the next one needs.
[docs/tested-games.md](docs/tested-games.md) lists every disc we've tried and what we saw.

Games of the other consoles (all in the table above but GameCube, Wii and the two Xboxes) need no
recipe at all. Pick the file, install it and build its
code (usually under a minute; a big Game Boy Advance game can take a quarter of an hour). A Nintendo DS game plays right after
you install it, interpreted. **Use the game's compiled code** in its settings builds its code first, but for a big game that
takes long, up to half an hour, and it isn't faster yet. Code the build didn't find is interpreted and noted while you
play, and the hub then offers to build it in. Saves are in the game's `saves/` folder, with backups in
`save_backups/`.

## Playing

This part has the details behind [Getting started](#getting-started). Most of it is about
GameCube and Wii games, because that's where most of the features are so far.

Players get **one program, RecompArch**, for every game (made by
`tools/package_all.ps1 -Publish -Hub`, see [Building](#building)). Each game you install gets
a folder of its own inside it:

```
RecompArch/
  RecompArch.exe            the launcher and the games
  tools/ python/ runtime/ recipes/ licenses/    what builds each game's code on your PC
  shadercache/
  config.ini                the settings for every game
  consoles/                 a console's own settings (Options > Settings), once some are set
  games/
    Brawl/                  game/RSBE01/ (the install; game/RSBEPP/ for Project+),
                            game_code/ (its built code), nand/ (saves), mods/, gecko/,
                            textures/, config.ini (this game's settings)
    BlackKnight/
    ...
```

The whole folder is portable: the installed games, saves, settings and mods all stay inside
it, so it can be copied or moved. It holds files from your own copy of the games, so keep it
for yourself. (Developers can still build one game as its own program, which keeps the same
things directly next to its exe.) Xbox and Xbox 360 games keep their saves in their game's
`games/<Name>/saves/` like every other game; saves an Xbox 360 game's older separate program
kept next to it are moved there the first time it plays from the hub.

GameCube saves are kept the way Dolphin's "GCI Folder" memory card keeps them: one `.gci`
file per save in `nand/memcard/USA/Card A/` (`EUR` or `JAP` for those releases). Copy a
save from Dolphin's `GC/USA/Card A/` folder (or one exported from its Memory Card Manager)
into it to continue there, and copy ours to Dolphin the same way, or let **Tools > Save
Manager** do it: **Export...** writes a game's saves laid out as Dolphin's user folder (`.gci`
files in `GC/<region>/Card A/`, Wii saves in `Wii/title/00010000/<ID in hex>/data`, or `00010004` for a disc with a channel, such as Mario Kart Wii), **Export
all to a folder...** adds a memory card file per region holding every game's saves
(`GC/MemoryCardA.<region>.raw`, Dolphin's default 2043-block card), and **To Dolphin** puts a
game's saves straight into Dolphin's user folder on this computer (onto its memory card file
and into its GCI folder if it has one; close Dolphin first). What would be replaced (a file, or a
Wii save's whole `data` folder) is kept next to it as `.before-export`. On Android, Dolphin's folder belongs to Dolphin, so the
Save Manager exports to a folder you pick. A memory card file from an
earlier version (`nand/memcard/<game ID>_A.raw`) has its saves moved into the folder on the
next start and is renamed to `<game ID>_A.raw.converted` (if another program has the file open, a small
`<game ID>_A.raw.moved` beside it says that it isn't to be read again, until it can be renamed).

Before a play session first changes a game's saves, they are backed up: the memory card
folder (or a Wii game's `data` folder) is copied to the game's `save_backups/` folder, one
copy per session, named by date and time, and the newest five are kept. If a save gets
corrupted or a crash cuts one off, close the game and copy a backup back over the folder it
came from (`save_backups/memcard_USA_Card A/<date>/` holds what `nand/memcard/USA/Card A/`
held).

Xbox and Xbox 360 games' saves are backed up the same way, to `save_backups/saves/<date>/`: when
the game starts, if the last session changed them. To go back to one, close the game and copy what
is in it over the game's `saves/` folder. The Xbox's hard disk images (`Partition*.img`) and
caches, and an Xbox 360 game's downloaded packages, are no saves and are left out. A backup is
only kept once it has been read back and compared, so a full disk or a crash leaves none that is
cut short.

1. Start `RecompArch.exe`. On the first start it asks where your games are: a folder of them, or
   one game. Nothing needs copying (to add another game later: **Install a game...**):
   * GameCube and Wii: ISO, RVZ, WIA, WBFS, CISO or GCZ. Wii discs are encrypted, so the first
     Wii game you install needs the Wii common key (a key file, or the key typed as 32 hex
     digits; see [Key files](#key-files)). GameCube discs need no key.
   * Xbox and Xbox 360: an ISO of the disc (a full dump or an XISO), or the `default.xbe` /
     `default.xex` of an already extracted game folder. The program on an Xbox 360 disc is
     encrypted, so installing it needs the Xbox 360 executable key, asked for once in the same
     way. A game whose `default.xex` isn't encrypted, and Xbox games, need no key.
   * Every other console: the game file itself. The [setup guide](docs/players/setup.md) lists
     which files each one takes.
2. The launcher installs the game into its folder, `games/<game>/game/<game ID>/` (a minute
   or two, a few GB). The image isn't needed afterwards.
3. GameCube and Wii games: press **Build the game's code**. The launcher makes the game's
   code from the installed disc and compiles it into `games/<game>/game_code/` (most games take a few
   minutes, the largest can take an hour; once, with a progress bar; nothing is downloaded or installed), then opens again. After
   an update of the program it may say the code was built by an older version and offer
   **Build it again**; the game still plays meanwhile.
   Xbox and Xbox 360 games (Windows): the same **Build the game's code** makes the game's
   library from the installed disc into `games/<game>/game_code/` (Xbox 360: 10 to 30 minutes;
   Xbox: a few). Nothing has to be installed for it either: the program brings what these games'
   C++ code is built with (its clang, the MinGW-w64 headers and libraries, LLVM's libc++, CMake and
   Ninja in `tools/`, ReXGlue's SDK in `cores/x360/sdk/`); see `licenses/README-build-kit.txt`.
   Xbox and Xbox 360 games on Linux: the same button, with
   your system's C++ library, CMake and Ninja (Debian / Ubuntu:
   `sudo apt install g++ cmake ninja-build`; the launcher says so if they are missing); the
   release brings ReXGlue's SDK in `cores/x360/sdk/` and xboxrecomp in `cores/xbox/`.
4. Press **Play**.

What the build uses comes with the program, in its folder: `tools/` (the build scripts),
`runtime/` and `recipes/` (what they read), `tools/llvm/` (the clang compiler and lld
linker) and `python/` (Python, to run the scripts), with their licences in `licenses/`; for
Xbox and Xbox 360 games also `cores/` (the cores' CMake projects, ReXGlue's SDK in
`cores/x360/sdk/` with the DLLs these games play with, xboxrecomp's source in
`cores/xbox/xboxrecomp/`) and capstone in `python/` (the Xbox pipeline's disassembler).
The build keeps its intermediate files (about 1 GB for Brawl) so that rebuilding, e.g. after
turning on a code mod, takes seconds; the launcher shows how much that is and can remove
them.

GameCube and Wii games run inside that exe. An Xbox or Xbox 360 game runs inside it too: its console's code is a library built for the game
from your disc (`games/<game>/game_code/`, with the console's runtime in the folder's `cores/`),
which the game's process loads. On Windows it's drawn inside the hub's window; on Linux it gets its
own. It plays its sound through the hub's output and is paused, reset and stopped from the hub like
any other game. Its settings are on the hub's settings pages like any game's (for every game of the
console in Options > Settings, for one game in its Properties), kept under `[x360]` / `[xbox]`. Each player's PC controller is that player's
Xbox controller, and Options > Controllers > Xbox Controllers maps a port to any controller or
the keyboard, with profiles per game. Its log is `games/<Name>/RecompArch.log`.

Original Xbox games are drawn by the graphics card, which needs Vulkan 1.3. If yours can't do it,
the software renderer takes over by itself, and the game's log says why. It also steps in if the
graphics driver fails in the middle of a game. It draws on the processor and is slow in busy
scenes. You can pick it yourself too: **Renderer** in the console's settings.

(Developers: a build from source puts the same hub in `out/` and builds games' code next to
it, see [Building](#building).)

### Project+ (Brawl)

[Project+](https://projectplusgame.com) runs as a release of its own, `RSBEPP`, made from
the installed USA Brawl disc and Project+'s Wii download (its SD card files). With the USA
disc installed, its **Properties > Info** has a **Project+** section:

1. **Get Project+ (its site)...** opens projectplusgame.com; download the Wii version (a .zip).
2. **Choose the Project+ .zip...** and pick that file. The launcher sets it up in
   `games/Brawl/game/RSBEPP/`, next to the USA install, sharing the disc's files (hard links, no
   second copy), with Project+'s files in its `sd/`, the emulated SD card. Then it shows
   Project+ with its **Build the game's code** button.
3. Build its code and play. With Project+ picked, **Choose a newer Project+ .zip...** updates it
   (the previous SD card files are kept in `sd.old/`).

The program downloads nothing itself. The same setup is one command (in a Command Prompt in
the program's folder; from a source checkout `RECOMP_GAME=brawl python tools/mod_release.py
RSBEPP <zip>`):

```
set RECOMP_GAME=brawl
python\python.exe tools\mod_release.py RSBEPP <the Project+ Wii .zip you downloaded>
```

### The Steam Deck and Linux

The Linux release (`RecompArch-<version>-linux-x86_64.tar.xz`) is the same hub as a native
Linux program (SDL3; Direct3D 11 through dxvk-native, Vulkan or OpenGL), with its own build
kit: **Build the game's code** makes the game's `.so` library on Linux itself. Installed
games, saves and settings stay in its folder, as on Windows. The Windows build also runs
under Proton or Wine. Requirements, the Steam Deck setup and troubleshooting are in
[docs/linux.md](docs/linux.md). Xbox and Xbox 360 games play on Linux too (the release has the
cores; the games' library is built from your disc, see "Build the game's code" above), in a window
of their own drawn with Vulkan.

**Game > Add to Steam** (Windows and Linux) puts the chosen game in your Steam library as a
non-Steam game, with its box art: starting it from Steam (Big Picture, the Steam Deck's Game
Mode) plays it at once, and the hub closes with it. Exit Steam before using it. The same works
from a shortcut of your own: `RecompArch --data <the game's install folder> --play`.

### Android (experimental)

The same hub as an Android app (64-bit ARM, Android 13+, Vulkan; tested on a Snapdragon
phone so far): install `RecompArch-<version>-android-arm64.apk` (Android asks to allow
installing an app from outside the Play Store), install a game from your disc image, then
**Build game code**: the phone makes the game's code itself, with the Python and compiler
inside the app (longer than on a PC). It plays with a gamepad or the on-screen controls, and has
the game list, per-game settings, mods, controller mapping, RetroAchievements and crash
reports. A newer APK installs over the old one; the app checks the Releases page for one.

## Controls

Xbox controllers, PlayStation (DualSense, DualShock 4), Switch Pro and most other
controllers work over USB or Bluetooth and can be plugged in while the game runs; buttons
count by position. The keyboard and mouse work too. Bindings are in the settings (launcher
or in game) and in `config.ini`.

Real GameCube controllers work through Nintendo's GameCube Controller Adapter for Wii U (or
Mayflash's, in Wii U mode): Options > Controllers, a port on Auto or "GameCube Adapter for
Wii U". It needs no driver: Windows' own works. An adapter already set up for Dolphin with
Zadig's WinUSB driver works as it is. Steam's GameCube controller support and a running
Dolphin hold the adapter for themselves, so turn that off or close Dolphin first.

**Easier presses**: in a controller's mapping window (Options > Controllers > Configure),
right-click a button to have holding it press it again and again, or to have one press hold it
until the next. **Rumble strength** is in the settings, under **Controllers and hotkeys**.

In GameCube and Wii games:

* The hub stays open while you play: what you change in its settings reaches the game at once, or
  says that the game has to be restarted. **View + Start** (or H) is the Wii HOME button. F11 or
  Alt+Enter toggles fullscreen, F9 saves a screenshot (`games/<Name>/screenshots/`), as the hub's
  **Screenshot** button does.
* Each player can be set to **auto**, a **GameCube controller**, a **Wii Remote + Nunchuk
  emulated from a controller**, a **real Wii Remote** (Bluetooth or a DolphinBar;
  untested on hardware so far) or **none**. Emulated Wii Remotes turn the controller
  into motion: sword swings become accelerometer pulses, the pointer follows the mouse or
  the right stick, and the remote speaker plays through the PC.
* The settings name each button by what it does in the game being played.

Sonic and the Black Knight's defaults, as an example:

| Gamepad | Keys | Effect |
|---|---|---|
| Left stick | WASD | Movement |
| A | Space | Jump and homing attack |
| X (repeats while held) | J or left mouse button | Sword slash |
| Right stick flick | | Slash toward the flicked direction |
| B followed by X | K | Soul Surge |
| RB | Left Shift or right mouse button | Guard and talk |
| LB | Q | Nunchuk C button |
| Y | L | Nunchuk shake |
| RT / LT | U / - | Remote thrust forward or pull back |
| Start button | Enter | Pause (the Wii + button) |
| View + Start buttons | H | Opens the HOME menu |
| Directional pad | Arrow keys | Wii D-pad |

Sonic Free Riders was Kinect-only on the Xbox 360. Here it takes one or two
controllers (`recipes/x360/freeriders/hooks/`). A real Kinect or a webcam works too; see
[docs/kinect.md](docs/kinect.md).

## Launcher and settings

In the hub, a game's **Properties** (right-click it) hold everything about it: **Info** (game data
status, install and file checks), **Settings** and, for GameCube and Wii games, **Mods** and
**Graphics Mods**. Options > Settings has the settings every game shares. A game built as a
program of its own opens with the same tabs; its first one is called **Play**. Each start checks that every installed file is
there with the right size; "Verify game files" compares the hash of every file
(`recomparch_install --verify <folder>` does the same from the command line). It asks for a
disc image only when nothing is installed or the files are damaged.

The launcher and settings show only what applies to the chosen game's
console: Wii Remotes, the HOME Menu and the speaker setting for Wii games, GameCube
controllers for GameCube games (and Wii games that read one), mods and Gecko codes for both,
the Xbox consoles' own settings for Xbox games. A game's own program is built without the
parts of consoles it isn't (they are left out of the build, not only hidden). Every game's
program has the game's own picture as its icon (the disc banner, the Wii Menu icon or the
Xbox title picture; made at build time from your installed game by `tools/game_icon.py`).

Settings lie in three layers, and the nearest one wins: what every game shares is on the first pages
of Options > Settings (`config.ini` next to the exe), what is for one console on its page there
(`consoles/<console>.ini`, such as `gc.ini`, `wii.ini` or `x360.ini`), what is for one game in its Properties
(`games/<game>/config.ini`). A value says when it is the game's or the console's own, with a
button that puts back the one below it. The last two files hold only what differs, and there is
none for a console until something is set for it.

The settings show only what applies to the chosen game and controller. Changes are saved
at once; most apply immediately (internal resolution and
texture packs too, between two frames), and the rest (frame rate, widescreen, language,
mods, the graphics thread) ask to restart the game. Xbox 360 and Xbox games have their
consoles' own rows on the same pages (graphics API, filtering, anti-aliasing, readback, the
console's language; texture filtering, widescreen, 3D sound), each saying whether it needs a
restart.

`config.ini` keys (it can be edited by hand):

* `frame_rate` (30 or 60, for games that have a 60 fps patch), `internal_scale` (GameCube/
  Wii resolution multiplier, 3 = about 1080p), `xbox_scale` (Xbox 360: 1 = 720p, 2 =
  1440p, 3 = 4K), `window_width`, `window_height`, `fullscreen`, `vsync`, `widescreen`,
  `anisotropy`.
* `texture_pack`, `texture_pack_dir`: Dolphin-format HD texture packs (PNG and DDS) in
  `textures/<game ID>/` next to the exe, `game/textures/`, or Dolphin's `Load/Textures`.
  `--dump-textures` writes the game's textures under Dolphin's names.
* `gpu_thread` ("GPU on its own thread" in the settings), `async_shaders`: graphics on a second core, background shader compiles.
* `language`, `pause_on_focus_loss`, `rumble`, `remote_speaker`, `emulation_speed`,
  `fast_forward_speed`.
* `recompiled_sound` (on): the game's own sound program (the DSP microcode), recompiled with
  the rest of its code, whenever its build has it; off: RecompArch's own versions of
  Nintendo's sound code.
* `fully_native` (experimental): the game's code only ever runs recompiled; its build
  checks that none is left out, and code it still reaches while playing is compiled then
  (the game waits for it, about a second), noted, and goes into the next build.
* `controller1` ... `controller4`: auto, gamecube, wiiremote, realwiiremote or none.
* `[Input]` and `[Keyboard]`: button, key and mouse bindings.
* `[Options]`: the game options, `<game ID>.<option> = on` or `off` (see below).
* `[Paths]` `data`, `iso`, `mods`: stored relative to the program's folder, so a program
  folder can be copied or moved.

**Game options.** A game's recipe can bring patches the player switches on and off while
playing, in its **Properties > Settings > Game options**. They are Gecko
codes compiled into the program both ways: each changed instruction is recompiled in its
original and its patched form, each inserted code (C2) inside an `if` on its switch, and
the codes' writes to data run every frame while the option is on (and main.dol's values are
put back when it is turned off). Most take effect at once; some at the next match or screen
that sets them up. Melee has 31 (Slippi's General Codes split into their parts, Slippi's
optional codes and Melee Unlocked's PAL stock icons; `recipes/gc/melee/options/README.md`);
its widescreen code follows the **Widescreen** setting. A recipe can also offer
**versions**: **Properties > Info** has a Version picker (Melee: **Original**,
the game as released, or **Slippi**, what Slippi turns on), and changing single options
makes it "Custom". The same program runs every version.

Any game, with a recipe or not, also gets as game options the codes Dolphin's own game
settings offer for it but leave off (16:9 widescreen for about 150 games, 60 FPS for about 35,
and the like; `tools/data/dolphin_options.json`, made by `tools/dolphin_flags.py`), off by
default as in Dolphin. A code the build can't switch while playing is left out.

## Crash reports

When the program or a game it plays ends abnormally it saves a crash report in
`crash_reports/<program>_<date>_<time>_<kind>/` next to it, and the error box says where.
Attach that folder to a bug report: it holds nothing from the game itself. It names the game by its title as it
stands in your library, its console and its ID; your account's name is taken out of the title. The logs in it do
show folders and the names of files; your own user folder is written as `~` there.

* **crash**: the program itself faulted. **fatal**: an error it can't go on from (including
  the game's own panic/fatal messages). **hang**: no new frame for about 6 seconds (the game
  keeps running). **unclean**: found at the next start: the last session ended without the
  program noticing (closed from the task manager, killed, power cut).
* In it: `report.txt` (what happened, program version, the game and release, Windows/Linux
  version, processor, memory, graphics card and driver, where the game code was with the
  game's call chain, the start and end of the log), the whole log, `config.ini` and what the game
  and its console set for themselves, and for a
  crash on Windows a small `minidump.dmp` (the program's threads with their stacks and
  registers, and the names of the loaded files; no other memory). In the text files your
  user folder is written as `~`, and your user name, your computer's name and the name of
  anybody else's user folder as `<user>`; inside a longer word such a name can remain. In the minidump, files are named without their folders
  (Windows' own excepted), and your user folder, user name and computer name are blanked
  wherever they are found. The stacks are copied as they were, so a cut-off piece of a name,
  a name inside a longer word, or a very short name on its own, can remain.
* Not in it: the game's memory. A hang also saves that to `hang_dump/` next to the program;
  it is game data, so keep it to yourself (it is for debugging on your own copy).
* Where the game's code was is named by function where the recipe has symbols (from a
  decompilation project, `tools/dtk_symbols.py`): `8002e618  process__15gfTaskSchedulerFb+0xa0`;
  code in a module shows as the module and the offset in it (`sora_melee+0x1e9534`), with
  the function's name when its symbols have one. The hang report lists where the game was
  stuck the same way.
* An experimental game's report also holds its `recipe/` (made on your PC: names and
  addresses worked out from the disc, no game data).
* `--test-crash` crashes the program right after boot, to see a report;
  `--test-crash-after <seconds>` crashes it that far into the game, so the report has the
  game's call chain.

**Sending a report.** Nothing is sent unless you say so. The next time the hub opens,
**Help > Reports...** shows the newest report you haven't sent or declined, the files in
it, and a box to say what you were doing. **Send** sends it to the project's crash
reporting (Sentry), **Don't send** keeps it on your PC and stops offering it. **Report a
problem with this game...** makes a report of the game picked (its log and settings, and an
experimental game's recipe) and sends it the same way. Once a report is sent, the hub shows its ID
(random letters and digits, the whole of it in the report folder's `sent.txt`), to name it by
in a GitHub issue. Every file shown is sent, the
minidump included; each is cleaned as described above once more before it goes, also in a report
an older version made, and stays on your PC if that fails. What you write in the box goes as you
wrote it. Nothing is added that says who you
are, but like any website the service sees the internet address a report comes from.
(`--send-report <folder> ["note"]` sends one from the command line, for testing.)

## Mods (GameCube and Wii)

* **GameBanana**: the Mods tab's "Get mods" lists the game's mods with screenshots, installs
  them (zip, 7z or RAR), shows updates and removes them. Mods that change the game's code
  are installed too, with a note that they take effect once the game is built with them
  (see code mods below). A mod shared as a patch for the whole disc image (an `.xdelta`,
  `.bps`, `.ups` or `.ips` made for the ISO) is applied to your own disc image (the one the
  game was installed from; the Mods tab asks for it once if it doesn't know it), and the game
  files it changes become the mod: an ordinary mod folder, plus a code mod when it changes
  `main.dol`. This works with any image format the installer reads (RVZ, WBFS, ...): the
  image is read as the plain ISO the patch was made for. In memory that takes about two copies
  of the image (3 GB for a GameCube game, 10 GB for a single-layer Wii disc). On a PC with less
  than 12 GB of RAM, or when the image wouldn't fit in three quarters of it, the image goes
  through temporary files on disk instead (a few hundred MB of memory; about one image's worth
  of free disk space next to the mods, two for a compressed image). That is slower, and the
  Mods tab says so while it works and afterwards. If memory runs out anyway, it switches to
  the files by itself.
* **By hand**: put each mod's folder in `mods/` next to the exe (or `game/mods/`). Its files
  mirror the disc's `files/` folder; an optional `mod.ini` gives its name, author, version
  and description, and `releases = <game IDs>` if it only fits some releases. Storybook Mod
  Manager mods work as they are.
* The installed files are never changed: the first enabled mod in the load order that has a
  file supplies it. The Mods tab turns mods on and off and orders them; the log lists what
  each mod replaces and any conflicts.
* **Patches** instead of whole files: a `.bps`, `.ups`, `.ips` or `.xdelta`/`.vcdiff` named
  after the file it changes (`rel/aaa.rel.bps` next to where `rel/aaa.rel` would go, or under
  the mod's `patches/`) is applied when the game loads, onto the installed file or another
  mod's replacement; every enabled mod's patches for a file apply in load order. BPS and UPS
  check that they fit the file; one that doesn't is left out and logged. The patched file is
  kept in `mod_cache/` next to the program until the file or the patch changes.
* **Gecko codes**: Mods > Gecko codes lists the game's codes with a checkbox each; **Download
  codes** gets every code the Gecko code database has for the game (codes.rc24.xyz, where
  Dolphin's "Download Codes" gets them), added turned off. Codes the database marks with
  values to fill in (e.g. `XXXX`) stay off until edited. The list is
  `gecko/<game ID>.ini` (a Dolphin game settings file works; the codes under
  `[Gecko_Enabled]` run); `.txt` or `.gct` files there run too. Codes run every frame like on a
  console; every Gecko code type works. Codes that change the
  game's instructions are applied when the game is built
  (`tools/build_generated.py --gecko <game ID>=<file>`): writes into its code are baked in,
  and "insert ASM" codes (C2/F2) are recompiled into the function they hook (one inside an
  if-block runs once the program reaches it with the if true, so keep that file next to the
  program too). "Insert ASM" at an address only known while playing (D2/F4 at the pointer)
  is put in memory like a console does; the code it hooks then runs in the interpreter until
  the game is built again. The log names every skipped code and why.
* **Code mods**: mods that change the game's code are built into the game's code library
  (`game_code/<game>.dll`). Put the mod's folder in `mods/` and press **Rebuild with code
  mods** in the launcher's Mods tab, or run `tools/build_game_code.py --game <recipe> --out
  <library> --mod <folder>` yourself (repeat `--mod` for several, in load order). The button
  builds the library again with the code mods that are on (usually a few minutes, with a progress
  bar; nothing to install: it uses the build tools shipped with the program), then the
  launcher opens again with the new code. Each set of code mods gets a library of its own
  (`game_code/<game>-<12 hex digits>.dll`, named after the mods that are on, their order and
  their code), and the game's own build stays: turning code mods off, or back to a set that
  was built before, needs no rebuild (when such a build is already there, the Mods tab offers
  **Restart with that build**, or **Restart with the plain game's build** when no code mod is
  on). The tab also says how much space the builds kept for other sets take, with a
  **Delete them** button to free it. A code mod can
  have a replacement `sys/main.dol` (or `main.dol`), patches for it (`main.dol.bps|ups|ips|xdelta`, or an unnamed `.bps`/`.ups`
  matched by its checksum, at the top or in `patches/`), replacements or patches for the
  code modules the game loads (`.rel`/`.rso` files, e.g. `rel/aaa.rel.xdelta`: the build
  recompiles the modded module next to the original, and the program uses whichever is
  loaded), Gecko codes (`gecko/*.gct|txt|ini`) and C++ hooks (`hooks/*.cpp`, for main.dol's
  functions or a module's, see [docs/adding-a-game.md](docs/adding-a-game.md#code-mods)); its
  other files are loaded like any asset mod. The Mods tab marks each one **built in**,
  **changed, rebuild** (its files changed since the build) or **needs a rebuild** (not built
  in yet). Until it is built in, a modded module still works, but runs in the interpreter
  (slower).

## Building

### Requirements

* A PC with Windows 10 or later (Linux builds: see [docs/linux.md](docs/linux.md)).
* The C++ tools of Visual Studio 2026 (any version from 2022 on works, and the free Build
  Tools suffice), with the "Desktop development with C++" workload: its C++ library and the
  Windows SDK, for the program itself. (The Xbox cores, `-DRECOMP_BUILD_CORES=ON`, don't use
  them: they build for x86_64-w64-mingw32 against the MinGW-w64 sysroot and LLVM's libc++ that
  `py -3 tools/fetch_toolchain.py --mingw` fetches, as players' PCs do; `-DRECOMP_CORES_MINGW=OFF`
  builds them against Visual Studio's C++ library instead, for comparison.)
* The compiler: the LLVM release pinned in `tools/fetch_toolchain.py` (`LLVM_VERSION`), the
  same one that builds the game code players make, on Linux and in CI. Fetch it once with
  `py -3 tools/fetch_toolchain.py --developer` (LLVM's official Windows x64 release, about
  280 MB to download; into `build/toolchain-cache/llvm-<version>-windows-dev/`, or
  `$env:RECOMP_TOOLCHAIN_CACHE` to share it between checkouts). `tools/dev_build.ps1` does
  that for you. The `windows-clang-system` preset uses a clang-cl of your own from the PATH
  instead (e.g. Visual Studio's): not supported, as only the pinned version is tested.
* Python 3.14+ (for the fetch: it reads LLVM's `.tar.zst`), plus CMake 3.21+ and Ninja, which
  Visual Studio installs along with itself.
* Network access the first time you configure, which fetches the libraries (nod, SDL3, ImGui
  and others).
* Optional: `libvkd3d-shader-1.dll`, needed for Vulkan and OpenGL rendering. MSVC cannot
  compile it, so build it with MinGW-w64 in WSL or on Linux
  (`bash tools/build_vkd3d_windows.sh <folder>`), then pass
  `-DRECOMP_VKD3D_DLL=<folder>/libvkd3d-shader-1.dll` when configuring; the build places it
  beside the program. If it is missing, drawing uses Direct3D 11 only.

Run the commands from a "Developer PowerShell for VS", or use `tools/dev_build.ps1`, which
sets that up from any PowerShell window.

### GameCube and Wii games (the launcher)

1. Configure and build the program (it holds no game code; that is a library per game,
   built from your own disc):

   ```
   cmake --preset windows-clang
   cmake --build --preset windows-clang
   ```
2. Install each game you have (or use the launcher later):

   ```
   out/recomparch_install path/to/your-disc.iso game/<game ID>
   ```
3. Generate the recompiled code of every installed game into `generated/<game>/`:

   ```
   python tools/build_generated.py
   ```
   (`RECOMP_GAME=<game>` for one game.) Code the game loads at run time (.rel and .rso
   modules) is linked and recompiled here too, from the recipe.
4. Build again; CMake picks up `generated/` by itself:

   ```
   cmake --build --preset windows-clang
   ```
   Each game whose code was generated is compiled into its own library,
   `out/game_code/<game>.dll`, which the program loads (`tools/build_game_dll.py`, with the
   pinned LLVM's clang; only changed files are compiled again). Instead of steps 3 and 4,
   the launcher's **Build the game's code** button does the same for the selected game.
   Configure with `-DRECOMP_GAMES=<game>` for one game's standalone program (named from its
   recipe, e.g. `RecompArch_ZeroGravity.exe`). The other preset is `linux-clang`. RecompArch
   builds with clang only (clang-cl on Windows); Microsoft's `cl` is not supported.

### Adding a GameCube or Wii game

```
out/recomparch_install path/to/your-disc.iso game/<game ID>
python tools/new_game.py game/<game ID>            # writes recipes/<console>/<game>/
python tools/build_generated.py                    # with RECOMP_GAME=<game>
powershell -File tools\package_all.ps1 -Games <game>   # its program, in build/pkg-<game>/
python tools/new_game.py --probe <game>            # finds the code modules it loads
```

`new_game.py` makes the recipe from the disc: names and region settings from the header
and banner, and the SDK functions the runtime needs (thread switching, logging, the
controller libraries), found by comparing the game with the games that already have a
recipe (Dolphin's signature names, identical code, the same place among known neighbours).
Each address says how it was found; the few it isn't sure of are marked for a look. With
only the other three as references it reproduces the hand-written lists of Thousand-Year
Door, Super Paper Mario and Zero Gravity exactly, so each game added makes the next one
easier. `--probe` then runs the new program for 20 seconds, unseen and muted, and adds the
code modules the game loads to the recipe (rebuild and probe again until it finds nothing).
What stays by hand is game-specific: 60 FPS patches, motion controls, button names, and
the bugs a new game turns up. Details: [docs/adding-a-game.md](docs/adding-a-game.md).

### The game folders (`dist/`)

```
powershell -ExecutionPolicy Bypass -File tools\package_all.ps1 [-Games <game>,<game>]
```

builds every game that is ready (GameCube/Wii: its generated code; Xbox/Xbox 360: its
program, built as below) as its own program in `build/pkg-<game>/`, and makes its folder
`dist/<program>/` with `tools/package.ps1`: the exe, a precompiled shader cache, the
licences, the Xbox program for those games, and, on the developer's PC, the game data
linked from the repo's `game/<id>/` (an NTFS junction, no second copy) and the saves from
`out/nand`. `tools/package.ps1 -App <program>` packages one program.

### Xbox 360 and original Xbox games (`cores/x360`, `cores/xbox`)

The main build builds both cores with the same pinned LLVM, when asked to
(`cmake/cores.cmake`): the Xbox 360 core on the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk)
0.15.0, built from its source with RecompArch's patches (`cores/x360/patches/rexglue`), and the
original Xbox core on [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) 0.18.0 with its
patches (`cores/xbox/patches`). Both toolkits are fetched once from their official repositories
at pinned commits:

```
python tools/fetch_cores.py
cmake --preset windows-clang -DRECOMP_BUILD_CORES=ON
cmake --build --preset windows-clang
```

With a game installed in `game/<release id>/` its program is built too (an original Xbox game
also needs its recompiled code first: `python cores/xbox/generate.py <game> --toolkit <xboxrecomp
folder>`, Python with `capstone`); the programs land in `out/cores/x360/` and `out/cores/xbox/`,
where the launcher starts them. `-DRECOMP_CORE_GAMES=<game>` builds only that one. Without any
game the build makes the cores' self-tests (`recomparch_x360_check`, `recomparch_xbox_check` in
`build/<preset>/cores/`), which CI runs. On Linux the Xbox 360 core builds too
(`cmake --preset linux-clang -DRECOMP_BUILD_CORES=ON`): each game's console family library is
`out/cores/x360/<program>_family/recomparch_x360.so` next to ReXGlue's `.so` files, and the hub
plays it in its game process with the frames shown in a window of the game's own (Vulkan: frames
imported from ReXGlue when the graphics card can share them, else copied through memory, as on
Mesa's software lavapipe). The original Xbox core builds there as well (`out/cores/xbox/<program>_family/recomparch_xbox.so`,
a library for the hub; the game's own program is Windows only).
Details for every core, and how to add a game, are in
[docs/adding-a-game.md](docs/adding-a-game.md).

## One core per console family

| Core | Consoles | Built on | Folder |
|---|---|---|---|
| `core_gc_wii` | GameCube, Wii (PowerPC) | RecompArch's own recompiler and runtime | `tools/`, `runtime/` |
| `core_x360` | Xbox 360 (PowerPC) | [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) (derived from Xenia) | `cores/x360/` |
| `core_xbox` | original Xbox (x86) | [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) | `cores/xbox/` |
| `core_gb` | Game Boy, Game Boy Color (SM83) | RecompArch's own recompiler, on the hardware of [SameBoy](https://github.com/LIJI32/SameBoy) | `tools/gameboy/`, `runtime/gameboy/` |
| `core_gba` | Game Boy Advance (ARM7TDMI) | RecompArch's own recompiler, on the hardware of [mGBA](https://github.com/mgba-emu/mgba) | `tools/gameboy/`, `tools/arm/`, `runtime/gameboy/` |
| `core_md` | Genesis / Mega Drive (68000, Z80) | RecompArch's own recompilers, on the chips of [BlastEm](https://www.retrodev.com/blastem/) | `runtime/retro_sega/`, `runtime/m68k/`, `runtime/z80/` |
| `core_sms` | Master System, Game Gear, SG-1000 (Z80) | RecompArch's own recompiler, on the picture chip, sound chip and cartridge boards of [MesenCE](https://github.com/nesdev-org/MesenCE), runtime libraries `recomparch_sms`, `recomparch_gg` and `recomparch_sg` | `tools/sms/`, `tools/z80/`, `runtime/retro_mesen/sms_*` |
| `core_nes` | NES (6502) | RecompArch's own recompiler, on the picture chip, sound chip and cartridge boards of [MesenCE](https://github.com/nesdev-org/MesenCE) | `tools/nes/`, `tools/m6502/`, `runtime/retro_mesen/` |
| `core_snes` | SNES (65816) | RecompArch's own recompiler, on the picture chip, sound chip, Super FX and SA-1 of [MesenCE](https://github.com/nesdev-org/MesenCE) | `tools/snes/`, `tools/w65816/`, `runtime/retro_mesen/` |
| `core_vb` | Virtual Boy (V810) | RecompArch's own recompiler, on the picture, sound and timer chips of [Beetle VB](https://github.com/libretro/beetle-vb-libretro) (Mednafen) | `tools/vb/`, `tools/v810/`, `runtime/retro_vb/` |
| `core_nds` | Nintendo DS (ARM9, ARM7) | RecompArch's own recompiler, on the hardware of [melonDS](https://github.com/melonDS-emu/melonDS) | `tools/nds_recomp.py`, `tools/arm/`, `runtime/nds/` |
| `core_ps1` | PlayStation (R3000A), discs and programs | RecompArch's own recompiler, on the hardware of [Beetle PSX](https://github.com/libretro/beetle-psx-libretro) | `tools/ps1/`, `tools/mips/`, `runtime/ps1/` |
| `core_saturn` (new) | Saturn (two SH-2) | RecompArch's own recompiler, runtime library `recomparch_saturn` beside the program | `tools/saturn_sh2.py`, `runtime/saturn/` |
| `core_dc` (new, homebrew only) | Dreamcast (SH-4) | RecompArch's own recompiler, runtime library `recomparch_dreamcast` beside the program | `tools/dreamcast/`, `runtime/dreamcast/` |
| `core_ps2` (new, homebrew only) | PS2 (Emotion Engine, vector units) | RecompArch's own recompiler, runtime library `recomparch_ps2` beside the program | `tools/ps2/`, `runtime/ps2/` |
| `core_ws` | WonderSwan, WonderSwan Color (V30MZ) | RecompArch's own recompiler, on the picture and sound chips of [MesenCE](https://github.com/nesdev-org/MesenCE), runtime library `recomparch_ws` | `tools/ws/`, `tools/v30mz/`, `runtime/retro_mesen/ws_*` |
| `core_pce` | TurboGrafx-16 / PC Engine, SuperGrafx (HuC6280) | RecompArch's own recompiler, on the picture chips and sound chip of [MesenCE](https://github.com/nesdev-org/MesenCE), runtime library `recomparch_pce` | `tools/pce/`, `tools/huc6280/`, `runtime/retro_mesen/pce_*` |
| `core_psp` (new, homebrew only) | PSP (Allegrex) | RecompArch's own recompiler, on the system, picture and sound of [PPSSPP](https://github.com/hrydgard/ppsspp), runtime library `recomparch_psp` | `tools/psp/`, `tools/mips/`, `families/psp/`, `runtime/psp/` |
| `core_ps3` | PS3 (the main processor; the SPUs are interpreted) | RecompArch's own recompiler and its own version of the console's system, runtime library `recomparch_ps3` | `tools/ps3/`, `runtime/ps3/` |
| `core_vita` (new, homebrew only) | PS Vita (Cortex-A9) | RecompArch's own recompiler and its own version of the console's system, runtime library `recomparch_vita` | `tools/vita/`, `tools/arm/`, `runtime/vita/` |
| `core_wiiu` | Wii U (Espresso) | RecompArch's own recompiler, on the graphics and system parts of [Cemu](https://github.com/cemu-project/Cemu), runtime library `recomparch_wiiu` | `tools/cafe_library.py`, `runtime/cafe/` |
| `core_n3ds` (new, homebrew only) | Nintendo 3DS (ARM11) | RecompArch's own recompiler, on the system, graphics and sound of [Azahar](https://github.com/azahar-emu/azahar) ([our changed copy](https://github.com/Flankrat/recomparch-azahar)), runtime library `recomparch_n3ds` | `tools/n3ds/`, `tools/arm/`, `runtime/n3ds/` |

Every core talks to the hub through one small plain-C interface, `runtime/family/family.h`. The
consoles that are still in progress have their own folders under `runtime/` and `tools/`, and the
program leaves them out until they're ready.

## How it works (GameCube and Wii)

* **Recompiler** (`tools/`): decodes every Gekko/Broadway instruction (paired singles and
  quantized loads/stores included) and writes one C++ function per guest function. Guest
  RAM is one host reservation with MEM1/MEM2 mirrored at their cached and uncached
  addresses, so guest pointers map straight to host memory. Releases of a game share the
  functions they have in common, with the addresses that differ picked per release at start.
  Code modules the game links while it runs (.rel, .rso) are linked at build time and
  recompiled too, and checked by hash before use.
* **CPU and OS** (`runtime/cpu`, `runtime/kernel`): the game's own OS runs recompiled; only
  the CPU-level primitives are provided. Each guest thread is a host fiber, and exceptions
  are delivered at safe points.
* **Games that use the MMU**: a game that turns on address translation gets its page table
  walked (with a TLB) on its memory accesses, and a page fault goes to the game's own
  handler, as on the console; an access that crosses into the next page is split in two. A
  program kept inside `main.dol` (packed or not) that the game copies into virtual memory
  and runs there, as Factor 5's Rogue Squadron games do, is found and recompiled at its
  virtual address too.
* **Hardware** (`runtime/hw`): VI, PI, CP/PE, DSP/AI, DI, EXI (RTC, SRAM, memory cards), SI and
  the Wii's IPC, modelled on Dolphin's behaviour.
* **IOS** (`runtime/ios`): `/dev/di` served from the installed files, `/dev/fs` (NAND in
  `nand/`), `/dev/es` and `/dev/stm`.
* **Graphics** (`runtime/gx`): the GX commands are decoded on a thread of their own and drawn
  with Direct3D 11 (on Linux through dxvk-native, on Vulkan), Vulkan or OpenGL 4.5, chosen
  with **Graphics API** in the settings (Vulkan and OpenGL compile the shaders to SPIR-V with
  vkd3d-shader; inside the hub's window all three draw into the same shared Direct3D 11
  textures, Vulkan and OpenGL by importing them), with shaders generated per
  GX state (lighting, texgen, the TEV combiner, indirect textures, fog, z textures), EFB
  copies as render targets, the pixel engine's bounding box (games measure what they drew,
  e.g. Thousand-Year Door's paper effects), a disk shader cache and HD texture packs.
* **Input** (`runtime/input`): the Wii Remote (WPAD) and GameCube controller (PAD) libraries
  are replaced at the API level and fed by the PC's controllers, keyboard and mouse, or a
  real Wii Remote.
* **Audio** (`runtime/audio`): the game's own DSP microcode, found in its main.dol when it is
  built (or saved the first time the game uploads it), is recompiled into the game's code
  (`tools/dsp_recomp.py`, Dolphin's DSP instructions inlined with their operands as
  constants) and runs on the DSP's state exactly as Dolphin's interpreter would, which
  checks it (`docs/fully-native.md`). A microcode the build doesn't have yet runs in
  Dolphin's DSP interpreter and goes into the next build. On a host with 3 or more cores the
  DSP runs on a thread of its own (Dolphin's "DSP LLE on thread"). Sound programs with a native mixer
  (Nintendo's AX and JAudio's "Zelda" microcodes, nearly every game) are mixed by ports of Dolphin's
  high-level versions instead, called directly by the game's sound library (`docs/fully-native.md` 2b). Output through
  XAudio2 (SDL3 on Linux).
* **Toward a native port**: every build writes, per release, `coverage.txt` (is every piece
  of the game's code, its code modules included, recompiled?), `sdk_libs.txt` (its Nintendo
  SDK library functions, named by their code from eight decompiled reference games) and
  `native_layers.txt` (which SDK libraries - graphics, video, sound, disc, controllers,
  memory card, OS - could be made native for it: named, and no other code touching their
  hardware). While playing, the program writes `native_report.txt` next to the installed
  game: how often it still reached each part of the console's hardware, how much code ran in
  the interpreter and how its sound was made. The next build reads it back, as it does the
  code the interpreter ran (`recomp_discovered.txt`).
* **Platform** (`runtime/platform`): everything specific to Windows or Linux, one
  implementation per platform.

The Xbox 360 core uses ReXGlue's code generator and runtime (kernel, XAM, the Xenos GPU on
Direct3D 12 or Vulkan, XMA audio, input); the original Xbox core uses xboxrecomp's x86-to-C
pipeline and runtime (kernel, graphics chip, xemu's sound chip, input).

## Testing

* `out/recomparch_mods_test.exe`, `recomparch_pad_test`, `recomparch_config_test`,
  `recomparch_gecko_test`, `recomparch_wiimote_test`, `recomparch_ps2_test`: unit tests that need no game. They run
  on Windows and Linux before a pull request is merged, and in CI (started by hand), with stand-in game code.
* `python -m pytest tools/tests`: the build tools' tests.
* `tools/smoke_test.ps1`, `tools/tas_run.ps1` and `tools/gen_soak.py`: scripted-input runs
  with log, frame-rate and screenshot checks (see [docs/tas.md](docs/tas.md)).
* `--capture <frame>` (or Ctrl+F9) writes a per-draw log of one frame; `--profile <start>
  <seconds>` prints a sampling profile.
* `tools/new_game.py --probe <game>`: a short unseen run of a built game (modules, crash
  reports); `--test-crash` crashes the program after boot to check the
  [crash reports](#crash-reports).

## Licence

RecompArch is licensed under the GNU General Public License, version 3 or (at your option)
any later version (GPL-3.0-or-later); see [LICENSE](LICENSE). The project began from
yunophilia's BlackKnightRecomp (GPL-2.0-only); that code has since been replaced by
clean-room rewrites, which let RecompArch move to GPL-2.0-or-later on 18 December 2026 and
then to GPL-3.0-or-later, as the [licence history](docs/licence-history.md) describes.
The last commit under GPL-2.0-or-later is `a3b07d8c2cdc81e1ceabe6cf4939b2944eef6fbe`
(18 December 2026).

Why version 3: RecompArch is meant to become one program for several console families, and
the code it needs for that is not all compatible with version 2 of the GPL. Apache-2.0 code
is the main case: the Xbox 360 core's glslang and Vulkan-Headers, the Android app's AndroidX,
Material and Kotlin libraries, and the stack unwinder (libunwindstack) that sentry-native
builds into the Android program. Apache-2.0 is compatible with the GPL version 3, not with
version 2.

Some parts of the GameCube/Wii runtime are ported from the
[Dolphin emulator](https://github.com/dolphin-emu/dolphin) (GPL-2.0-or-later) or follow it
closely: the AX audio HLE, the formulas of the TEV, lighting and fog shaders, VI timing, and
the behaviour of the DSP and of IOS. Those files keep Dolphin's copyright notice and its
`GPL-2.0-or-later` licence line; Dolphin's "or later" is what lets them be part of this
GPL-3.0-or-later program. Our thanks go to the Dolphin team.

**`cores/x360/`, `recipes/x360/` and `cores/xbox/` are under the MIT licence** (their LICENSE
files; `cores/xbox/host/main.c` is based on xboxrecomp's MIT template). MIT code fits inside
a GPL-3.0-or-later program: the cores now run inside it as console families (until Dec 2026
they were separate programs the launcher started, with a "pad bridge" handing them their
controllers; that was retired). While those folders stay MIT, they don't take code from the
GPL parts.

**`runtime/family/family.h` is under the MIT licence too** (the text is in the file): it is
the plain-C interface between the program and each console's code (a "console family"), and
the MIT cores above include it (as do their settings rows, `cores/*/host/*_settings.h`, which
the program's settings pages include in turn), so it must not make them GPL-only. It holds
declarations only; the program's side of it (`runtime/family/*.cpp`) is GPL-3.0-or-later like
the rest of `runtime/`.

**`recipes/gc/melee/options/` is under the GPL-3.0** (its LICENSE file): Melee's game options
are Gecko codes from Slippi (built from slippi-ssbm-asm, GPL-3.0) and Melee Unlocked
(GPL-3.0-or-later), with their authors' credit. They are data the build compiles into Melee's
program. Slippi states no "or later", so a Melee build that includes its codes is under
GPL-3.0 only; like every game's program it also contains the game's own code, so it is for
your own use and is never shared.

The programs contain third-party code: [Dear ImGui](https://github.com/ocornut/imgui) (MIT),
[nod](https://github.com/encounter/nod) (MIT, with its Rust crates' licences),
[libarchive](https://libarchive.org) (BSD-2-Clause), [zlib](https://zlib.net), liblzma from
[XZ Utils](https://tukaani.org/xz/) (0BSD), [nlohmann/json](https://github.com/nlohmann/json)
(MIT), [rcheevos](https://github.com/RetroAchievements/rcheevos) (MIT),
[libchdr](https://github.com/rtissera/libchdr) (BSD-3-Clause, with parts of the LZMA SDK, miniz (MIT),
zstd (BSD-3-Clause) and dr_flac (public domain)),
[sentry-native](https://github.com/getsentry/sentry-native) (MIT, with mpack (MIT) and, on
Android, libunwindstack (Apache-2.0)), [mGBA](https://mgba.io) (MPL-2.0),
[xdelta3](https://github.com/jmacd/xdelta-gpl) (GPL-2.0-or-later),
[libusb](https://libusb.info) (LGPL-2.1-or-later),
[glslang](https://github.com/KhronosGroup/glslang) (BSD/MIT and others),
[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) (MIT),
[vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d) (LGPL-2.1-or-later),
[SDL3](https://libsdl.org) (zlib) and, on Linux, [DXVK](https://github.com/doitsujin/dxvk)
(zlib); the Android app also AndroidX, Material Components and the Kotlin standard library
(Apache-2.0). The Windows release also carries the Xbox cores' parts, from which each Xbox or
Xbox 360 game's library is built on your PC: the ReXGlue SDK (BSD-3-Clause; its glslang and
Vulkan-Headers include Apache-2.0 code; its own parts' licences are in `licenses/rexglue/`),
xboxrecomp's source (MIT, with an LGPL-2.1-or-later APU library from xemu) and
[capstone](https://www.capstone-engine.org) (BSD-3-Clause). The licences ship in `licenses/` next to the exe;
[CREDITS.md](CREDITS.md) lists everyone whose work RecompArch builds on.

No game code or data is included; you need your own copy of each game.
