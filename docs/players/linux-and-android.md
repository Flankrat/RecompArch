# Linux and Android

The other guides apply here too. This page has only what is different.

## What works where

| Console | Windows | Linux, Steam Deck | Android |
|---|---|---|---|
| GameCube, Wii | yes | yes | yes, experimental |
| Xbox 360 | yes | yes | not in the Android app yet |
| Xbox | yes | yes, early | not yet |
| Game Boy, Game Boy Color, Game Boy Advance, NES, SNES, Genesis, Master System, Game Gear, SG-1000, Virtual Boy, WonderSwan, TurboGrafx-16, Nintendo DS | yes, experimental | yes, experimental | not yet |
| PlayStation | experimental, homebrew works | experimental, homebrew works | not yet |
| Dreamcast | experimental, homebrew only | experimental, homebrew only | not yet |
| Sega Saturn | yes, experimental | yes, experimental | not yet |
| PlayStation 2 | experimental, homebrew only | experimental, homebrew only | not yet |
| PlayStation 3 | experimental, homebrew only | experimental, homebrew only | not yet |
| Wii U | experimental | experimental, hardly tried | not yet |
| Nintendo 3DS | experimental, homebrew only | experimental, homebrew only; needs a graphics card with Vulkan | not yet |
| PSP | experimental, homebrew only | experimental, homebrew only | not yet |
| PlayStation Vita | experimental, homebrew only | experimental, homebrew only; needs a graphics card with Vulkan | not yet |

"Yes" means that the console works, not that every game does.

## Linux and the Steam Deck

* Extract the download into a folder you can write to, such as `~/Games/`, and start `RecompArch` in it.
* You need a 64-bit PC with a Vulkan graphics driver. [The Linux page](../linux.md#playing) lists the
  exact requirements.
* Games play in a window of their own, and the hub stays open beside it.
* Building **Xbox** and **Xbox 360** games needs three packages from your system. The hub shows the command for Debian
  and Ubuntu.
* Games, saves and settings are in the program's folder. If that folder can't be written to, they are in
  `~/.local/share/RecompArch`.

**Steam Deck:** set everything up once in Desktop Mode, then use **Game > Add to Steam** and start your
games from Game Mode. [Step by step](../linux.md#steam-deck).

## Android

You need Android 13 or newer on a 64-bit ARM phone or tablet with Vulkan. The app is experimental.

**Install the app.** Open the `.apk` from the
[Releases page](https://github.com/Flankrat/RecompArch/releases). Android asks you to allow it, because
it doesn't come from the Play Store.

**Add games.** Tap **Install a game from a disc image**, or open the menu and choose **Game folders** for
GameCube and Wii games. Installing copies the game into the app, so you need space for the copy.

**Build.** Tap **Build game code** on the game. You can leave the app: a notification shows how far it
is. If the build stops, start it again. The Xbox 360 isn't in the Android app yet: the app may list such a
game, but it can't build it.

**Play.** A controller works, and so do the buttons on the screen. The game menu has **Pause**,
**Settings**, **Reset** and **Quit**, and lets you move and resize the screen buttons.

**Saves.** They are inside the app. **Uninstalling the app deletes your games and saves.** Before that, or
before you change phones, open the menu and choose **Save Manager**. It exports your saves to a
folder you pick.

**Settings.** Open the menu and choose **Settings**. It has the same groups as on a PC: what all consoles share,
your key files (under **Program**) and, at the end, a page for each console.

**Problems.** After a crash the app asks whether to send a report. For anything else, open the game's
**Settings** and choose **Report a problem with this game** from the menu there. See
[what is in a report](problems.md#what-is-in-a-report). The log is in the main menu, under **Help**, **Share log**.
