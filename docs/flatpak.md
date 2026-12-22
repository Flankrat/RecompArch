# Flatpak (prototype)

RecompArch as a Flatpak, built so it could run on a Steam Deck from the software store one day.
**Nothing has been sent to Flathub.** The files are in `data/linux/flatpak/`.

## Flathub: read this first

Flathub's rules, read on December 22 2026. They can change; check the pages again before relying
on any of this.

**AI.** From [Requirements, Generative AI policy](https://docs.flathub.org/docs/for-app-authors/requirements#generative-ai-policy):

- "Flathub manifests must not contain AI-generated or AI-assisted content." Disclosing it does not
  lift this.
- AI-generated code, documentation, packaging or other material in the program or its packaging must
  be disclosed, naming the parts and roughly how much. It is then up to the reviewer, who may refuse
  it for how much was generated or how well it was reviewed.
- AI tools may not open the submission pull request or write its commit messages, description,
  review comments or replies.
- Research and debugging help that leaves nothing in the program or package needs no disclosure.
- Undisclosed material can get a submission refused, and repeated breaches a permanent ban.

What that means here:

- **The manifest and packaging files in `data/linux/flatpak/` cannot be submitted.** An AI (Claude)
  wrote them. A person would have to write the manifest themselves, and the pull request and every
  reply in it.
- **The program itself is largely AI-written** (its commits say so). That has to be disclosed, and
  Flathub may refuse the app for it whoever writes the manifest.

**Other rules that matter**, from the same page unless linked:

| Rule | Where RecompArch stands |
|---|---|
| Built entirely from source, with no network during the build | Met by this manifest: every download is a pinned source. nod, DXVK, SDL, vkd3d and the rest are compiled; clang and lld are the ones the SDK's LLVM extension builds. The Windows and Linux releases instead use prebuilt nod, DXVK and LLVM |
| No binaries in the submission pull request | Met |
| History: a project must have been developed and used for a while; very new ones are generally refused | **At risk.** The code starts October 10 2026, the GitHub repository December 1, and every release so far is marked pre-release |
| Stable releases only, submitted with standard tagged versions | Needs a release that isn't a pre-release |
| Static permissions as few as possible; a portal where one exists | No file system permissions. See Permissions below |
| App ID in reverse-DNS form; `io.github.` IDs need four parts and a reachable repository | `io.github.flankrat.RecompArch`. A domain of the owner's would also do; the ID can't be changed later without submitting again |
| `x86_64` only must be declared | `flathub.json` |
| Applications needing host components for core functions are refused | Why Xbox 360 games are left out (below) |
| [MetaInfo](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines): licence, developer, summary, description, content rating, releases, screenshots at a tag or commit | Written; the screenshot shows our own test program, never a commercial game |
| [Quality](https://docs.flathub.org/docs/for-app-authors/metainfo-guidelines/quality-guidelines): icon at least 256 px, summary under 35 characters | Met (512 px; 32 characters) |
| [Linter](https://docs.flathub.org/docs/for-app-authors/linter) and [submission](https://docs.flathub.org/docs/for-app-authors/submission): permissions explained in the pull request; no LLM help with linter exceptions | For the person who submits |

**Emulators** are not a refused category (Dolphin is on Flathub). The rule about emulation or
translation layers is about non-Linux software run through them; this is a native Linux program.

**A compiler inside the app, compiling and running the player's game.** The pages above have no
rule against it. The sandbox allows it: clang and lld run from `/app`, write the game's library into
the app's data folder, and the program loads it from there (tested, see below). The nearest rule is
the one about applications that are not fully usable inside the sandbox; a reviewer could still ask
about running code that was made after installation. Ask on Flathub's Matrix room before investing.

**Which variant: with or without reading encrypted games?** No written rule separates them. The
build with `-DRECOMP_PLAYER_KEYS=OFF` (stores and offers no key file; no decryption of our own)
is the safer one to put in front of a store reviewer: the rules refuse
submissions that break laws or copyrights, and leave the judgement to reviewers. Neither variant
ships a key. With the switch off, nod still holds its Wii decryption code but never gets a key.

## Ways to give it to players without Flathub

- A `.flatpak` bundle on the GitHub releases (`flatpak build-bundle`). Simple; it does not update
  itself unless a repository is behind it.
- The project's own Flatpak repository (a folder of static files, e.g. on GitHub Pages). Players add
  it once and get updates from their software store. Needs a signing key the owner keeps.

## Build and test

```
flatpak install --user flathub org.freedesktop.Platform//26.08 org.freedesktop.Sdk//26.08 \
    org.freedesktop.Sdk.Extension.llvm23//26.08 org.freedesktop.Sdk.Extension.rust-stable//26.08
flatpak-builder --user --install --force-clean build/flatpak-app \
    data/linux/flatpak/io.github.flankrat.RecompArch.yml
flatpak run io.github.flankrat.RecompArch
```

It needs a full clone (the build kit lists the files git tracks). Variant without reading encrypted
games: add `-DRECOMP_PLAYER_KEYS=OFF` after `build-app.sh` in the manifest.

The pins in the manifest repeat those of `CMakeLists.txt` and `cmake/`: **change both together.** If
one is missed, the build stops (CMake is told not to download). `cargo-sources.json` lists nod's
crates and is generated from the fork's `Cargo.lock`; make it again when nod moves. The LLVM version
(`23` in the paths) follows `tools/fetch_toolchain.py`.

## How it is laid out

`/app/recomparch` mirrors the portable Linux folder, so the program finds its build kit unchanged:
the hub and its libraries, `tools/`, `runtime/`, `recipes/`, clang and lld in `tools/llvm`, and the
runtime's Python. The data folder is `~/.var/app/io.github.flankrat.RecompArch/data/RecompArch`:
installed games, the code built for them, saves, settings, mods and the player's key files.

## Permissions

| Permission | Why |
|---|---|
| `--socket=wayland`, `--socket=fallback-x11`, `--share=ipc` | The window |
| `--socket=pulseaudio` | Sound |
| `--share=network` | Mod browser, achievements, online play, reports the player chooses to send |
| `--device=all` | GPU, controllers, real Wii Remotes over hidraw, USB adapters |
| `--allow=bluetooth` | Real Wii Remotes paired by the program |

No folder permissions. The folder of disc images is picked in the file dialog, and the document
portal gives the app that folder only. `--device=all` is the broad one; `--device=input` would not
cover real Wii Remotes or the GameCube adapter.

## Updates

Flatpak installs them. A Flatpak build (`-DRECOMP_FLATPAK=ON`) has no updater of its own: no check,
no download, no `RecompArch-Updater`, and Help says where updates come from. After an update the
games whose code changed ask to be built again, as usual.

## Bringing over an older folder

**Tools > Bring in an older RecompArch folder...** (also on the welcome window). The player picks the
portable folder or the AppImage's `~/.local/share/RecompArch` in the file dialog. Installed games,
their built code, saves, settings, controllers and mods are copied; the old folder is not changed.
Not while a game runs, and no game starts while the window is open. It can't see a game started from
another RecompArch window; it asks to close those first.

- **Saves** are taken one by one, each whole or not at all: a Wii game's save folder, a GameCube memory
  card (one per region, with an old card image beside it), an Xbox game's saves folder, a Game Boy
  Advance save, an SD card image, a figure. If the program already has one in that place, the old one
  is left out and named; two saves are never mixed. The same if the game's other save waits in
  `saves_waiting`, since that one replaces the game's own when the game starts. A save arrives under
  another name and is then renamed, so stopping never leaves half of one.
- **Settings files** of the old folder (`config.ini`, `library.txt`, `postprocess.ini`,
  `retroachievements.ini`) replace the new ones, which are kept beside them as `<name>.before-import`.
  That happens once; bringing a folder in again leaves them as they are and says so.
- **Other files** already there are kept. Compiled objects (`games/<game>/build`) are left behind.
- **Links** are followed: a game folder that is a link to another disk is copied from there. The sandbox
  often can't see that disk; such a link is named, as is anything that can't be read.
- Bringing the same folder in again copies what is missing; only that counts for the free space.

Folders of disc images outside the old folder have to be picked again. `recomparch_old_folder_test`
checks all this on made-up folders.

## Steam Deck

1. Desktop Mode: install, open, pick the disc image folder, install a game and build it.
2. In Steam: **Add a Non-Steam Game** and choose RecompArch. For one game as its own entry, add it
   again and append `--data <its install folder> --play` to the launch options.
3. Game Mode: start it from the library.

"Game > Add to Steam" is not in the Flatpak: the sandbox can't see Steam's library.

## Sizes

Measured December 22 2026 (version 0.1.54 plus this branch, x86_64):

| | Size |
|---|---|
| Download (the app as a `.flatpak` bundle) | 55 MB |
| Installed app | 272 MB, of it 193 MB `tools/` (mostly clang and LLVM) |
| Runtime `org.freedesktop.Platform//26.08` | 725 MB, shared with other apps |
| Its graphics drivers (`GL.default`) | 470 MB, shared with other apps |

## Tested

December 22 2026 in WSL (Debian, Flatpak 1.16.6), on a virtual X11 display, with the project's own
homebrew test program as the disc:

- The Flatpak builds with no network during the build and starts; the welcome window shows.
- The disc image folder, picked in the GTK file chooser, was granted through the document portal
  (no folder permission), listed, and the disc installed from it.
- **Build** compiled the program's code inside the sandbox with the bundled clang; **Play** ran it:
  34 recompiled functions, all 149 values it prints matched.
- Help shows "Updates come from Flatpak" and no update items; no "Add to Steam".
- Bringing in an older folder (a made-up one): files copied, settings replaced with the old ones
  kept as `.before-import`, `build/` and the program's files left behind, the program closed
  itself.

The game folders list shows the portal's path (`/run/user/<uid>/doc/...`), not the folder's usual
path.

## Not in the Flatpak yet

- **Xbox 360 and Xbox games.** The Linux build of the Xbox 360 library needs CMake, Ninja and a C++
  library from the system, and the build of ReXGlue fetches sources. Both can be packaged (the SDK
  has all three); it is a job of its own.
- **Webcam body tracking.** ONNX Runtime and the pose models are prebuilt downloads.
- **aarch64.** The program is x86-64.

## Not tested: WSL can't show it

Gamescope and the Deck's Game Mode, the Deck's controls and Steam Input, suspend and resume, a real
GPU (WSL ran lavapipe, on the CPU), Wayland, sound, KDE's file dialog (the one the Deck shows), real
Wii Remotes and USB adapters, the reading-encrypted-games-off variant at run time, and speed.

## How this serves RecompArch's goal

It is one more way to deliver the same program (points 4 and 8 are unaffected): games are still
compiled natively on the player's computer (1-3), nothing else has to be installed by hand (5,
except for Xbox games, which are missing), any disc still builds (6), it covers Linux and the Steam
Deck (7), it holds no game data or keys (9), and it changes no game behaviour (10).
