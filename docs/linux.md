# Linux

The native Linux build (desktop Linux and the Steam Deck without Proton).

Why it renders through DXVK: the Direct3D 11 renderer is kept and runs on Vulkan through
dxvk-native, with the generated HLSL compiled by vkd3d-shader (the compiler Wine and Proton
use). That reuses the one renderer for both platforms; the other routes (SDL3's GPU API or
plain Vulkan) would have meant rewriting the renderer and generating SPIR-V shaders, about
three times as much work. Everything that differs from Windows is in
`runtime/platform/linux`.

## How the Linux build is made up

The runtime matches the Windows one in everything outside `runtime/platform/linux`.

| Component | Windows | Linux |
|---|---|---|
| Window and events | A Win32 window thread | An SDL3 window on the main thread; the game runs on a second thread with a 256 MiB stack |
| Graphics | Direct3D 11 | Chosen with **Graphics API** in the settings: the same D3D11 renderer on [dxvk-native](https://github.com/doitsujin/dxvk) (D3D11 over Vulkan; what Auto picks), the renderer's own Vulkan backend (`runtime/gx/gfx_vulkan.cpp`, shared with Android) or OpenGL 4.5 (`runtime/gx/gfx_opengl.cpp`). Only D3D11 has the in-game overlay so far |
| HLSL compiler | `d3dcompiler_47` | [vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d) (the compiler of Wine and Proton), linked into the program |
| Input | XInput and `GetAsyncKeyState` | SDL3 gamepads (Steam Input included), keyboard and mouse, with the same bindings and key names |
| Audio | XAudio2 | SDL3 audio streams on top of PipeWire, PulseAudio or ALSA |
| Launcher and overlay | The ImGui Win32 backend and COM dialogs | The ImGui SDL3 backend, SDL's file dialog (desktop portal or zenity) and SDL message boxes |
| Mod browser | WinHTTP, WIC and the Recycle Bin | The system's libcurl, libpng and libjpeg, loaded when needed; removed mods are deleted |
| Films (H.264) | Media Foundation | The system's FFmpeg (`libavcodec`), loaded when the first film plays |
| Guest memory | `VirtualAlloc2` placeholders with `MapViewOfFile3` | `memfd_create` with `mmap(MAP_FIXED)` |
| Guest threads | Windows fibers | A small x86-64 context switch |
| Crash reports | A vectored exception handler and dbghelp | A handler for `SIGSEGV`, `SIGBUS`, `SIGILL` and `SIGFPE` that uses `backtrace()` |
| Writable data | Next to the exe | Next to the exe for a plain build; for the AppImage, or when the program's folder is read-only, `$XDG_DATA_HOME/<program>` (by default `~/.local/share/RecompArch`; a game's standalone program uses its own name, e.g. `~/.local/share/RecompArch_BlackKnight`, and on its first start takes over the folder of its name before December 2026, e.g. `BlackKnightRecomp`) |

Linux lacks a few debugging aids that Windows has: `RECOMP_IRQ_STALLS`,
`RECOMP_SLOW_SAMPLE`, `--profile` and `--watch`.

## Playing

Download `RecompArch-<version>-linux-x86_64.tar.xz` from the releases and extract it
anywhere you can write to (for example `~/Games/`); it makes a `RecompArch/` folder. Start
`RecompArch` in it. On the first start the hub asks for the folder your disc images are in
(ISO, RVZ, WIA, WBFS, CISO or GCZ): every game in it shows in the list, and picking one
installs it into `games/<game>/`. The first time you play a game, the hub builds its code
from your disc, with the clang, lld and Python that come in the folder (nothing to
install for GameCube and Wii games; an Xbox 360 game such as Sonic Free Riders is built with the
same clang and ReXGlue's SDK from the folder's `cores/x360/`, plus your system's C++ library,
CMake and Ninja: on Debian / Ubuntu `sudo apt install g++ cmake ninja-build`, and the hub says
so if they are missing; 10 to 30 minutes the first time). Saves, settings, mods and texture packs stay in the folder too, so it is
portable like the Windows one. It is a folder and not an AppImage because the hub writes
next to itself (an AppImage is read-only).

If the desktop has no file dialog (no xdg-desktop-portal or zenity, for example a bare
window manager, or WSL), the hub offers a simple picker of its own instead.

Nearly all desktop distributions, SteamOS included, ship libcurl (`libcurl.so.4`), which the
mod browser opens from the system. If it is absent, the browser reports that it cannot reach
the network and crash reports cannot be sent, but the rest of the program is unaffected.
GameBanana's previews are PNG or JPEG pictures. To decode them the program loads libpng16 and
libjpeg (`.so.8` or `.so.62`) as installed by the distribution; where they are not installed,
the previews remain blank. A removed mod's folder is deleted outright rather than moved to the
trash.

Films in Wii U games need FFmpeg (version 4 to 8) from your distribution. Most desktops and SteamOS have it. If
yours doesn't, the picture stays black while a film plays, and the program says what to install:

| Distribution | Command |
|---|---|
| Debian, Ubuntu, Mint | `sudo apt install ffmpeg` |
| Arch, Manjaro | `sudo pacman -S ffmpeg` |
| Fedora | Turn on [RPM Fusion](https://rpmfusion.org/Configuration), then `sudo dnf install ffmpeg --allowerasing` (Fedora's own `ffmpeg-free` has H.264 only with Cisco's OpenH264 installed) |

RecompArch doesn't bring a decoder of its own because H.264 is patented; Windows and Android have a licensed one built in.

Requirements: a 64-bit x86 processor, a Vulkan driver (NVIDIA's or Mesa's) and glibc 2.35 or
newer, for example Fedora 36, Debian 12, Ubuntu 22.04 or a current SteamOS 3.

### Steam Deck

1. In Desktop Mode, extract the `.tar.xz` into your home folder (for example
   `~/Games/RecompArch/`).
2. Start `RecompArch` once in Desktop Mode: choose your disc image folder, install a game
   and let it build the game's code.
3. Either each game on its own: still in Desktop Mode, exit Steam (Steam > Exit; Steam
   writes its own copy of the library back when it exits, so a change made while it runs is
   lost), then in the hub choose the game and **Game > Add to Steam**. Each game is then a
   game in your library with its name and box art (when the hub has its cover), and starting
   it plays it at once; the hub closes with it.
   Or the hub as one entry: in Steam, *Games > Add a Non-Steam Game to My Library*, choose
   `RecompArch` in that folder. Either way, do not set a Proton version: the program is
   native.
4. From then on it starts from Game Mode. The Deck's controls work as a controller (View is
   the button to the left of the screen, Start the menu button to its right). A game whose
   code must be built again, for example after an update, opens the hub at that game instead
   of starting.

## Building

The compiler is the LLVM release pinned in `tools/fetch_toolchain.py` (`LLVM_VERSION`, by
version and SHA-256): the same clang builds the program, the Windows program, CI, the releases
and the game code players build. Fetch it once (LLVM's official Linux x86-64 release, about
1.2 GB to download, unpacked to a few hundred MB; LLVM's `.tar.zst` is read by Python 3.14 or
newer, or with an older Python by the `zstd` command, package `zstd`):

```
python3 tools/fetch_toolchain.py --developer
```

It goes into `build/toolchain-cache/llvm-<version>-linux-dev/` (or `$RECOMP_TOOLCHAIN_CACHE`,
to share one copy between checkouts), where the `linux-clang` preset
(`cmake/llvm-toolchain.cmake`) and `tools/build_game_dll.py` find it. When the pin moves to
a new version, fetch again and configure into a new build folder (the configure says so).

The rest comes from your distribution: the C++ library is the system's libstdc++, which needs
C++20 with `<format>`: libstdc++ 13 or newer (Debian 13 and Ubuntu 24.04 have 14 and 13;
Ubuntu 22.04 gets 13 from the `ppa:ubuntu-toolchain-r/test` PPA, `g++-13`, as CI does).

To use a clang of your own instead, use the `linux-clang-system` preset (clang and clang++ on
the PATH, or `-DCMAKE_C_COMPILER=... -DCMAKE_CXX_COMPILER=...`). It is not supported: only the
pinned version is built and tested, and the configure warns when yours is older.

The other packages, with their Debian/Ubuntu names (`g++` brings libstdc++ and the system
linker that clang uses):

```
sudo apt-get install bison cmake flex g++ libjson-perl ninja-build python3 \
    libasound2-dev libdbus-1-dev libdecor-0-dev libdrm-dev libegl-dev libgbm-dev \
    libgl-dev libibus-1.0-dev libpipewire-0.3-dev libpulse-dev libudev-dev \
    libusb-1.0-0-dev libvulkan-dev libwayland-dev libx11-dev libxcursor-dev libxext-dev \
    libxfixes-dev libxi-dev libxinerama-dev libxkbcommon-dev libxrandr-dev libxss-dev \
    libxtst-dev wayland-protocols
```

`CMakeLists.txt` fixes a download URL and a SHA-256 hash for everything the first configure
fetches: the Vulkan and SPIR-V headers from Khronos, nod, vkd3d 2.1, dxvk-native 3.1.1 and
SDL3 3.4.18. The mod browser reads archives through libarchive; `cmake/mod_deps.cmake` pulls
it in on the first build, together with the xz and zlib it depends on (the Windows build
does the same). SDL3 and vkd3d-shader get built from source: vkd3d needs bison, flex,
libvulkan and the JSON module for Perl, and SDL3 needs the headers for audio, X11 and Wayland
from the package list. The program links the C++ runtime statically.

Follow the [Building](../README.md#building) section of the README, using the
`linux-clang` preset:

```
cmake --preset linux-clang
cmake --build --preset linux-clang
out/recomparch_install path/to/disc.iso game/RENE8P
python3 tools/build_generated.py
cmake --build --preset linux-clang
```

After the build, the two dxvk libraries and `libSDL3.so.0` are in `out/` next to the program
(found through `$ORIGIN`). The program has all three game renderers; pick one with **Graphics API** in the
settings, or for one run with `RECOMP_GFX_BACKEND=d3d11|vulkan|opengl` (Vulkan needs 1.3 with
push descriptors, `RECOMP_VK_VALIDATION=1` turns on Khronos's validation layer when it is
installed; OpenGL needs 4.6 or 4.5 with ARB_gl_spirv, `RECOMP_GL_DEBUG=1` logs the driver's
messages). One this computer can't use is skipped for the next one that it can. The release folder of the hub is made by
`tools/package_linux_hub.sh` (`-h` for its options): it builds the hub with every
GameCube/Wii recipe and no game code, adds the build kit
(`tools/stage_build_kit.py --platform linux`: LLVM's Linux release and
python-build-standalone's CPython), the shader cache (`-c`: the Windows package's), and
packs `dist/publish-linux/RecompArch-<version>-linux-x86_64.tar.xz`. Staging the kit needs
Python 3.14 or newer (`-p`), as it reads LLVM's `.tar.zst`. `tools/package_linux.sh` still
builds an AppImage of a program for a single game.

## Tests on a machine with no display or GPU

For scripted runs, a virtual X server (Xvfb) and lavapipe, Mesa's Vulkan driver that runs on
the CPU (Debian/Ubuntu package `mesa-vulkan-drivers`), are enough:

```
Xvfb :97 -screen 0 1280x720x24 &
DISPLAY=:97 VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json SDL_AUDIODRIVER=dummy \
    tools/tas_run.sh -s tools/tas/<script>.tas -S full
```

The shell twin of `tools/tas_run.ps1` ([tas.md](tas.md)) is `tools/tas_run.sh`: it takes
identical scripts and test saves (`out/tasnand/`) and leaves identical results under
`out/tas/` (`shots/`, the CSV and the log). On lavapipe, 3D stages crawl at roughly 10 fps
while menus keep full speed. Because scripts follow guest time, a slow run still ends up at
the same spots.

## Checklist for testers

So far [tas.md](tas.md)'s scripted tests pass on one laptop, from the AppImage as well
as from the build folder, under GNOME on both Wayland and X11; that laptop has an Intel and an
NVIDIA GPU. There dxvk chooses the NVIDIA one on its own, and
`DXVK_FILTER_DEVICE_NAME=Intel` switches it to the Intel GPU.

Checking other hardware this way needs roughly 20 minutes:

1. Run the AppImage (`./RecompArch-*.AppImage`) in a terminal, to watch its output.
   Once the launcher is up, pick a disc image and install a game from it; a file dialog has
   to show up (when none does, write down which desktop environment you use).
2. Play: with sound, the intro runs in its window. The log must name your GPU in
   `D3D11 adapter: <your GPU>`, rather than `llvmpipe`.
3. Controller: the stick and A drive the menus; the HOME menu comes up with View + Start; the
   controller rumbles when you take damage (the Rumble
   option under Settings > Controllers and hotkeys).
4. Mouse and keyboard: WASD, Space and J respond; F11 toggles fullscreen and F9 saves a
   screenshot; in menus the mouse steers the Wii Remote's pointer.
5. Finish a whole mission. Write down the frame rate (every 3 seconds the log gets a
   `status:` line) and anything odd: stutter, missing objects, colours that are wrong.
6. Mods: browse GameBanana from the game's Properties > Mods and see that previews show up; install a mod,
   confirm the game uses it once restarted, and remove it again. The "Open mods folder"
   button should bring up a file manager window.
7. Settings, in the hub while the game plays: pick another internal resolution (the picture changes
   without a restart). Resize the game's window. End the game once with the hub's Stop button and
   once by closing the game's window.
8. On a Steam Deck: put the AppImage in Steam the way the section above explains, then
   launch it in Game Mode. Look at the sound, the controls, suspend and resume, and whether
   30 fps holds steady (or 60 once the 60 fps option is on).

In the report, give the distribution (or the SteamOS release), the GPU and its driver,
whether you used X11 or Wayland (on the Deck: Desktop or Game Mode), the results, and the
log file (`RecompArch.log`, or `RecompArch-hub.log` for a run that stayed in the launcher).

## Reporting problems

Attach the log to the report: `RecompArch.log` (for the AppImage it is in
`~/.local/share/RecompArch/`; a game's standalone program writes `<its name>.log`, e.g.
`RecompArch_BlackKnight.log`).
It shows the distribution, whether SDL runs on x11 or wayland, and which Vulkan device dxvk
chose. dxvk prints its own messages to the terminal instead; set `DXVK_LOG_LEVEL=info` to
see more of them.
