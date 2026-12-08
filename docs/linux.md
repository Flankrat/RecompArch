# Linux

The native Linux build (desktop Linux and the Steam Deck without Proton).

Why it renders through DXVK: the Direct3D 11 renderer is kept and runs on Vulkan through
dxvk-native, with the generated HLSL compiled by vkd3d-shader (the compiler Wine and Proton
use). That reuses the one renderer for both platforms; the other routes (SDL3's GPU API or
plain Vulkan) would have meant rewriting the renderer and generating SPIR-V shaders, about
three times the work. Everything else that differs is in `runtime/platform/linux`.

## How it is put together

The runtime is the same as on Windows except for `runtime/platform/linux`:

| Area | Windows | Linux |
|---|---|---|
| Window, events | Win32 window thread | SDL3 window on the main thread (the game runs on a second thread with a 256 MiB stack) |
| Graphics | Direct3D 11 | chosen in Graphics > GameCube / Wii > Backend: the same D3D11 renderer on [dxvk-native](https://github.com/doitsujin/dxvk) (D3D11 on Vulkan; Auto's pick), the renderer's own Vulkan backend (`runtime/gx/gfx_vulkan.cpp`, Android's too) or OpenGL 4.5 (`runtime/gx/gfx_opengl.cpp`); only D3D11 has the in-game overlay yet |
| HLSL compiler | `d3dcompiler_47` | [vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d) (Wine's and Proton's compiler), linked in |
| Input | XInput, `GetAsyncKeyState` | SDL3 gamepads (Steam Input's too), keyboard and mouse; the same bindings and key names |
| Audio | XAudio2 | SDL3 audio streams (PipeWire, PulseAudio or ALSA) |
| Launcher, overlay | ImGui Win32 backend, COM dialogs | ImGui SDL3 backend, SDL file dialog (desktop portal or zenity), SDL message boxes |
| Mod browser | WinHTTP, WIC, Recycle Bin | the system's libcurl, libpng and libjpeg (loaded when needed), removed mods are deleted |
| Guest memory | `VirtualAlloc2` placeholders + `MapViewOfFile3` | `memfd_create` + `mmap(MAP_FIXED)` |
| Guest threads | Windows fibers | a small x86-64 context switch |
| Crash reports | vectored exception handler, dbghelp | `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE` handler with `backtrace()` |
| Writable data | next to the exe | next to the exe for a plain build; `$XDG_DATA_HOME/BlackKnightRecomp` (default `~/.local/share/BlackKnightRecomp`) for the AppImage or a read-only directory |

The Windows-only debugging aids `--watch`, `--profile`, `RECOMP_SLOW_SAMPLE` and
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
window manager or WSL), the hub shows a simple picker of its own.

The mod browser needs libcurl (`libcurl.so.4`, installed on practically every desktop
distribution and on SteamOS); without it the rest works and the browser says it cannot use
the network. Sending a crash report uses it too. Previews (PNG and JPEG, which is what
GameBanana serves) are decoded by the system's libpng16 and libjpeg (`libjpeg.so.8` or
`.62`); without them the browser shows no preview. Removing a mod deletes its folder
instead of moving it to the trash.

Requirements: x86-64, glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, current
SteamOS 3 or later) and a Vulkan driver (Mesa or NVIDIA).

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
   `RecompArch` in that folder. Either way, do not set a Proton version for it (it is a
   native program).
4. From then on it starts from Game Mode. The Deck's controls act as a controller (View =
   the button left of the screen, Start = the menu button right of it). A game that needs
   building again (after an update) opens the hub at it instead of playing.

## Building

Built and tested on Ubuntu 22.04 (clang 15 with libstdc++ 13 from the
`ppa:ubuntu-toolchain-r/test` PPA, as the release workflow does) and 26.04 (clang 21).
Packages (Debian/Ubuntu names):

```
sudo apt-get install clang ninja-build cmake python3 bison flex libjson-perl libvulkan-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev \
  libxfixes-dev libxinerama-dev libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev \
  libdrm-dev libgbm-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev \
  libibus-1.0-dev libusb-1.0-0-dev
```

The compiler needs C++20 with `<format>` (clang 15+ with libstdc++ 13+, or libc++ 17+).
The first configure downloads SDL3 3.4.18, dxvk-native 3.1.1, vkd3d 1.19, the Khronos
Vulkan and SPIR-V headers and nod, each pinned by URL and SHA-256 in
`CMakeLists.txt`, and the first build the mod browser's libarchive, zlib and xz
(`cmake/mod_deps.cmake`, as on Windows); SDL3 and vkd3d-shader are built from source (SDL3 needs the X11/Wayland/audio headers above,
vkd3d bison, flex, Perl's JSON module and libvulkan). The C++ runtime is linked statically.

The steps are those of the README's Building section with the `linux-clang` preset:

```
cmake --preset linux-clang
cmake --build --preset linux-clang
out/recomparch_install path/to/disc.iso game/RENE8P
python3 tools/build_generated.py
cmake --build --preset linux-clang
```

`out/` then has the program with `libSDL3.so.0` and the two dxvk libraries next to it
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
makes an AppImage of a one-game program.

## Testing without a GPU or display

Scripted runs work with Mesa's software Vulkan driver (lavapipe, package
`mesa-vulkan-drivers`) on a virtual X display:

```
Xvfb :97 -screen 0 1280x720x24 &
DISPLAY=:97 VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json SDL_AUDIODRIVER=dummy \
  tools/tas_run.sh -s tools/tas/missions/knights_clock.tas -S full
```

`tools/tas_run.sh` is the Linux version of `tools/tas_run.ps1` (docs/tas.md): the same
scripts, test saves (`out/tasnand/`) and outputs (`out/tas/<tag>.log`, `.csv`, `shots/`).
With lavapipe the game runs at full speed through menus and at about 10 fps in 3D stages;
TAS scripts follow guest time, so they reach the same places.

## Checklist for testers

The scripted tests (docs/tas.md) pass on a laptop with NVIDIA and Intel graphics under
GNOME on Wayland and X11, from the build directory and from the AppImage. On such a laptop,
dxvk picks the NVIDIA GPU by itself; `DXVK_FILTER_DEVICE_NAME=Intel` selects the other.
What a test on other hardware should cover, in about 20 minutes:

1. Start the AppImage from a terminal (`./BlackKnightRecomp-*.AppImage`) so its messages
   are visible. The launcher should open; install from your disc image (the file dialog
   should appear; if not, note the desktop environment).
2. Play: the window opens, the intro plays with sound. Check that the log says
   `D3D11 adapter: <your GPU>` and not `llvmpipe`.
3. Controller: menus with the stick and A, View opens the settings overlay, View + Start
   opens the HOME menu, rumble works when you take damage (Settings > Input > Rumble).
4. Keyboard and mouse: WASD/Space/J, the mouse moves the Wii Remote pointer in menus, F1
   opens the settings, F11 toggles fullscreen.
5. Play one mission to its end; note the frame rate (the log prints a `status:` line every
   3 seconds) and any stutter, wrong colours or missing objects.
6. Mods: in Settings > Mods, browse GameBanana (previews load), install a mod, check that it
   is used after the restart, then remove it; "Open mods folder" should open the file manager.
7. Settings: change the internal resolution (the game restarts by itself) and the window
   size; quit with the overlay's "Quit game" and with the window's close button.
8. Steam Deck only: add the AppImage to Steam (see above), start it from Game Mode, check
   the controls, the sound, sleep/resume, and that the frame rate holds 30 (or 60 with
   the 60 fps setting).

Please report: distribution or SteamOS version, GPU and driver, X11 or Wayland (Desktop or
Game Mode on the Deck), what worked and what didn't, and `BlackKnightRecomp.log`.

## Reporting problems

Attach `BlackKnightRecomp.log` (in `~/.local/share/BlackKnightRecomp/` for the AppImage). It
names the distribution, the SDL video driver (x11 or wayland) and the Vulkan device dxvk
uses. dxvk's own messages go to the terminal; `DXVK_LOG_LEVEL=info` shows more.
