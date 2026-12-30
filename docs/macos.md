# macOS (Apple silicon)

Experimental: for developers. There is no macOS download. GitHub's Macs build and test it
(`.github/workflows/macos.yml`, started by hand), nobody has played a game on it yet.

It is the Linux build's desktop side with the Android build's ARM64 rules:

| Component | On macOS |
|---|---|
| Window, controllers, sound, dialogs | SDL3, the files of `runtime/platform/linux`; what only macOS needs is in their `__APPLE__` parts and in `runtime/platform/macos` |
| Games' graphics | the Vulkan backend (`runtime/gx/gfx_vulkan.cpp`) on [MoltenVK](https://github.com/KhronosGroup/MoltenVK), which turns Vulkan into Apple's Metal. `libMoltenVK.dylib` lies beside the program; `SDL_VULKAN_LIBRARY=<file>` tries another driver |
| The hub's window | ImGui on SDL's 2D renderer, which uses Metal (`runtime/ui/ui_gfx.h`). Not Direct3D as elsewhere: dxvk needs geometry shaders, which Metal doesn't have |
| Guest memory | `shm_open` with `mmap(MAP_FIXED)`; every view fits Apple silicon's 16 KB pages |
| Game code | `<game>.dylib`, made by the same scripts with LLVM's clang and `ld64.lld` alone. It uses nothing of Apple's SDK, so a player needs no Xcode. The linker signs it "ad hoc" (without an identity), which macOS asks of all code on Apple silicon |

Not there: Xbox and Xbox 360 games; the consoles whose part of the program is a library of its
own (`cmake/library_consoles.cmake`: Wii U, 3DS, Dreamcast, Saturn, PS2, PS3, PSP, Vita, WonderSwan,
TurboGrafx-16, Master System, Game Gear, SG-1000, Nintendo 64); compiled code for Nintendo DS games, which play interpreted; the webcam, the Kinect,
connecting Wii Remotes over Bluetooth, noticing a real Skylanders portal or Infinity base, the overlay's OpenGL and Direct3D paths, updates.

## Building

A Mac with Apple silicon, macOS 14 or later, Xcode or its command line tools (only for
building the program), CMake, Ninja, Python 3.14 or later, Rust, and Homebrew's `make` and
`bison` (Apple's are too old for vkd3d).

```
python3 tools/fetch_toolchain.py --developer
git clone --branch v2.0.0-alpha.12.userkeys.1 https://github.com/Flankrat/nod
cmake -S nod -B nod/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build nod/build
cmake --install nod/build --prefix nod/install
cmake --preset macos-clang -DRECOMP_NOD_MACOS=$PWD/nod/install
cmake --build --preset macos-clang
```

nod, the disc reader, comes from the project's fork: upstream's ready-made package for macOS has
the console's keys built in, and RecompArch includes none.

LLVM's project has published no macOS build of the release the other systems use, so macOS has a
pin of its own (`LLVM_VERSION_MACOS` in `tools/fetch_toolchain.py`), of the same series.

## The app

`python3 tools/package_macos.py --zip` makes `dist/publish-macos/RecompArch.app` of a finished build and
packs it. It carries everything that builds the games' code, so a player installs nothing else. An app for others is
made of a build with `-DRECOMP_SHORT_PATHS=ON`: the script stops when a file names a user's folder or a licence text is missing.

- **Games, saves and settings** are in `~/Library/Application Support/RecompArch`, never inside the
  app: its signature covers every file in it, and an update replaces the whole app. (A program that
  is not in an `.app`, such as `out/RecompArch`, keeps them beside itself, as on the other systems.)
- **The signature is "ad hoc"**, checksums without a name. Apple silicon runs nothing without one, but
  Apple hasn't looked at the app: macOS warns about a downloaded copy, and the player has to allow it
  once under System Settings > Privacy & Security.
- `python3 tools/package_macos.py --verify <app>` says whether every file is still as it was signed.

## Testing without a game

`python3 tools/console_test/run_test.py --exe out/RecompArch` compiles a small GameCube program
written for this project, takes it the way a player's game takes (recipe, analysis, C++, library)
and plays it: its answers must be the ones the same C code gives on the computer, and its
picture must show the triangle it draws. It works on Linux and Windows too.
