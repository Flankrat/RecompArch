# First start and adding games

## Get the program

Download the newest version for your system from the
[Releases page](https://github.com/Flankrat/RecompArch/releases). The
[README](../../README.md#playing) says which file is for which system. For a phone, see
[Linux and Android](linux-and-android.md).

Extract the file into a folder of its own, somewhere you can save files, for example a folder in
your Documents. Don't start the program from inside the zip: it keeps its games, settings and
saves in its own folder. Games can take up several GB each, so choose a drive with space.

Then start **RecompArch**. There is nothing else to install on Windows.

## The first start

A welcome window asks where your games are:

* **Choose your disc image folder...** is for several games. Every game in that folder, and in the
  folders inside it, appears in the list.
* **Install one game...** is for a single game.
* **Not now** closes the window. You can do both later.

Your disc images are only read, never changed.

## Add more games later

* **Game folders...** adds or removes folders. The **Refresh** button (or F5) looks through them
  again.
* **Install a game...** picks one file.

Which files work depends on the console; its page has the list:
[GameCube](consoles/gamecube.md), [Wii](consoles/wii.md), [Xbox](consoles/xbox.md),
[Xbox 360](consoles/xbox-360.md), [Game Boy and Game Boy Color](consoles/game-boy.md),
[Game Boy Advance](consoles/game-boy-advance.md), [NES](consoles/nes.md), [SNES](consoles/snes.md),
[Genesis / Mega Drive](consoles/genesis.md),
[Master System, Game Gear and SG-1000](consoles/master-system.md), [Virtual Boy](consoles/virtual-boy.md), [WonderSwan](consoles/wonderswan.md),
[TurboGrafx-16 / PC Engine](consoles/turbografx-16.md),
[Nintendo DS](consoles/nintendo-ds.md), [PlayStation](consoles/playstation.md),
[Dreamcast](consoles/dreamcast.md), [Sega Saturn](consoles/sega-saturn.md),
[PlayStation 2](consoles/playstation-2.md), [PlayStation 3](consoles/playstation-3.md),
[PSP](consoles/psp.md), [PlayStation Vita](consoles/ps-vita.md), [Nintendo 3DS](consoles/nintendo-3ds.md),
[Wii U](setup.md#wii-u).

## From the list to playing

1. **Install.** Click the game, then **Install**. This usually takes a minute or two. Afterwards
   the disc image isn't needed for playing.
2. **Build.** Open the game's **Properties** and press the build button. You do this once per
   game. See [What "building" a game means](building.md). A Nintendo DS game needs no build.
3. **Play.** Click the game, then **Play**. Double-clicking works too.

While a game plays, the buttons at the top change to **Pause**, **Stop**, **Reset** and
**Fullscreen**. Closing the hub also stops the game, so save inside the game first.

<!-- Check when #76, #77 and #88 merge: names of the columns, and the "Games found" window. -->
The list also says how each game is doing. **Experimental** means that nobody has tried this disc
yet: it may work, look wrong or not start. Point at the word to see notes for games we have
tested.

## If it asks for a key

Wii discs are encrypted, and so are many games of some other consoles. RecompArch can ask for your key
files on the first start, before the welcome window, or you can skip that and it asks the first time you
install a game that needs one. It asks once per console and keeps the key in its `keys` folder. RecompArch comes with no
console keys. [Setting up](setup.md) has the file names, where they go, and what the red and green rows
in Settings mean.

Your RecompArch folder then holds your key and files from your games, so don't share the
folder with anyone.
