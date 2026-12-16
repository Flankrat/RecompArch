# Linux

The native Linux build (desktop Linux and the Steam Deck without Proton).

Why it renders through DXVK: the Direct3D 11 renderer is kept and runs on Vulkan through
dxvk-native, with the generated HLSL compiled by vkd3d-shader (the compiler Wine and Proton
use). That reuses the one renderer for both platforms; the other routes (SDL3's GPU API or
plain Vulkan) would have meant rewriting the renderer and generating SPIR-V shaders, about
three times as much work. Everything that differs from Windows is in
`runtime/platform/linux`.

## How the Linux build is made up

Apart from `runtime/platform/linux`, the runtime is the same as on Windows.

| Area | Windows | Linux |
|---|---|---|
| Window and events | A Win32 window thread | An SDL3 window on the main thread; the game runs on a second thread with a 256 MiB stack |
| Graphics | Direct3D 11 | Chosen in Graphics > GameCube / Wii > Backend: the same D3D11 renderer on [dxvk-native](https://github.com/doitsujin/dxvk) (D3D11 over Vulkan; what Auto picks), the renderer's own Vulkan backend (`runtime/gx/gfx_vulkan.cpp`, shared with Android) or OpenGL 4.5 (`runtime/gx/gfx_opengl.cpp`). Only D3D11 has the in-game overlay so far |
| HLSL compiler | `d3dcompiler_47` | [vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d) (the compiler of Wine and Proton), linked into the program |
| Input | XInput and `GetAsyncKeyState` | SDL3 gamepads (Steam Input included), keyboard and mouse, with the same bindings and key names |
| Audio | XAudio2 | SDL3 audio streams (PipeWire, PulseAudio or ALSA) |
| Launcher and overlay | The ImGui Win32 backend and COM dialogs | The ImGui SDL3 backend, SDL's file dialog (desktop portal or zenity) and SDL message boxes |
| Mod browser | WinHTTP, WIC and the Recycle Bin | The system's libcurl, libpng and libjpeg, loaded when needed; removed mods are deleted |
| Guest memory | `VirtualAlloc2` placeholders with `MapViewOfFile3` | `memfd_create` with `mmap(MAP_FIXED)` |
| Guest threads | Windows fibers | A small x86-64 context switch |
| Crash reports | A vectored exception handler and dbghelp | A handler for `SIGSEGV`, `SIGBUS`, `SIGILL` and `SIGFPE` that uses `backtrace()` |
| Writable data | Next to the exe | Next to the exe for a plain build; for the AppImage, or when the program's folder is read-only, `$XDG_DATA_HOME/BlackKnightRecomp` (by default `~/.local/share/BlackKnightRecomp`) |

Some debugging aids exist only on Windows: `--watch`, `--profile`, `RECOMP_SLOW_SAMPLE` and
`RECOMP_IRQ_STALLS` are not available on Linux.

## Playing

Download `RecompArch-<version>-linux-x86_64.tar.xz` from the releases and extract it
anywhere you can write to (for example `~/Games/`); it makes a `RecompArch/` folder. Start
`RecompArch` in it. On the first start the hub asks for the folder your disc images are in
(ISO, RVZ, WIA, WBFS, CISO or GCZ): every game in it shows in the list, and picking one
installs it into `games/<game>/`. The first time you play a game, the hub builds its code
from your disc, with the clang, lld and Python that come in the folder (nothing to
install). Saves, settings, mods and texture packs stay in the folder too, so it is
portable like the Windows one. It is a folder and not an AppImage because the hub writes
next to itself (an AppImage is read-only).

If the desktop has no file dialog (no xdg-desktop-portal or zenity, for example a bare
window manager, or WSL), the hub offers a simple picker of its own instead.

The mod browser loads the system's libcurl (`libcurl.so.4`). SteamOS and nearly every
desktop distribution come with it. Without it everything else still works, and the browser
says it has no network access; sending a crash report needs it too. GameBanana's mod
previews are PNG or JPEG pictures, which the program decodes with the system's libraries
(libpng16, and libjpeg as `.so.8` or `.so.62`); if those are missing, it shows no previews.
Removing a mod deletes its folder; it does not go to the trash.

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

Known to work: Ubuntu 26.04 with clang 21, and Ubuntu 22.04 with clang 15 and libstdc++ 13
from the `ppa:ubuntu-toolchain-r/test` PPA (the release workflow uses the latter).

The packages, with their Debian/Ubuntu names:

```
sudo apt-get install bison clang cmake flex libjson-perl ninja-build python3 \
    libasound2-dev libdbus-1-dev libdecor-0-dev libdrm-dev libegl-dev libgbm-dev \
    libgl-dev libibus-1.0-dev libpipewire-0.3-dev libpulse-dev libudev-dev \
    libusb-1.0-0-dev libvulkan-dev libwayland-dev libx11-dev libxcursor-dev libxext-dev \
    libxfixes-dev libxi-dev libxinerama-dev libxkbcommon-dev libxrandr-dev libxss-dev \
    libxtst-dev wayland-protocols
```

The compiler needs C++20 with `<format>`: clang 15 or newer with libstdc++ 13 or newer, or
with libc++ 17 or newer.

`CMakeLists.txt` pins nod, vkd3d 2.1, dxvk-native 3.1.1, SDL3 3.4.18 and the Khronos
headers for Vulkan and SPIR-V by URL and SHA-256; they are downloaded at the first
configure. At the first build, `cmake/mod_deps.cmake` fetches xz, zlib and libarchive for
the mod browser, as on Windows. SDL3 and vkd3d-shader are built from source: SDL3 needs the
X11, Wayland and audio headers from the package list, and vkd3d needs bison, flex, Perl's
JSON module and libvulkan. The C++ runtime is linked statically.

The steps are those of the README's [Building](../README.md#building) section, with the
`linux-clang` preset:

```
cmake --preset linux-clang
cmake --build --preset linux-clang
out/recomparch_install path/to/disc.iso game/RENE8P
python3 tools/build_generated.py
cmake --build --preset linux-clang
```

After the build, the two dxvk libraries and `libSDL3.so.0` are in `out/` next to the program
(found through `$ORIGIN`). The program has all three game renderers; pick one in Graphics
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

## Testing without a GPU or a display

For scripted runs, a virtual X server (Xvfb) and lavapipe, Mesa's Vulkan driver that runs on
the CPU (Debian/Ubuntu package `mesa-vulkan-drivers`), are enough:

```
Xvfb :97 -screen 0 1280x720x24 &
DISPLAY=:97 VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json SDL_AUDIODRIVER=dummy \
    tools/tas_run.sh -s tools/tas/<script>.tas -S full
```

`tools/tas_run.sh` works like `tools/tas_run.ps1` ([tas.md](tas.md)): the same
scripts, the same test saves (`out/tasnand/`) and the same results (the log, the CSV and
`shots/` under `out/tas/`). With lavapipe, menus run at full speed and 3D stages at about
10 fps. Scripts are timed in guest time, so a slow run still reaches the same places.

## Checklist for testers

Current state: one laptop with both an NVIDIA and an Intel GPU, running GNOME on X11 and on
Wayland, passes the scripted tests of [tas.md](tas.md), both from the build folder and from
the AppImage. On it dxvk picks the NVIDIA GPU by itself, and `DXVK_FILTER_DEVICE_NAME=Intel`
makes it use the Intel one.

A test on other hardware takes about 20 minutes:

1. Start the AppImage from a terminal (`./BlackKnightRecomp-*.AppImage`), so you can see what
   it prints.
   The launcher opens. Install a game from a disc image: the file dialog must appear (if it
   does not, note your desktop environment).
2. Play: the window opens and the intro plays with sound. The log shows
   `D3D11 adapter: <your GPU>`, not `llvmpipe`.
3. Controller: the menus work with the stick and A; View opens the settings overlay; View +
   Start opens the HOME menu; taking damage makes it rumble (Settings > Input > Rumble).
4. Keyboard and mouse: WASD, Space and J work; in menus the mouse moves the Wii Remote's
   pointer; F1 opens the settings; F11 switches fullscreen on and off.
5. Play one mission to its end. Note the frame rate (the log has a `status:` line every 3
   seconds), and any stutter, wrong colours or missing objects.
6. Mods: in Settings > Mods, browse GameBanana (previews appear), install a mod, check that
   it is in use after the restart, then remove it. "Open mods folder" opens the file manager.
7. Settings: change the window size; change the internal resolution (the game then restarts
   by itself); quit the game once with the overlay's "Quit game" entry and once by closing
   the window.
8. Steam Deck owners: add the AppImage to Steam as described above and start it in Game
   Mode. Check the controls, the sound, suspend and resume, and a steady 30 fps (or 60 with
   the 60 fps option on).

In the report, give the distribution (or the SteamOS release), the GPU and its driver,
whether you used X11 or Wayland (on the Deck: Desktop or Game Mode), the results, and the
log file `BlackKnightRecomp.log`.

## Reporting problems

Attach `BlackKnightRecomp.log` to the report (for the AppImage it is in
`~/.local/share/BlackKnightRecomp/`).
It shows the distribution, whether SDL runs on x11 or wayland, and which Vulkan device dxvk
chose. dxvk prints its own messages to the terminal instead; set `DXVK_LOG_LEVEL=info` to
see more of them.
