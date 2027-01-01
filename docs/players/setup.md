# Setting up: which file goes where

This page is for getting your games and files in place before you play. It goes console by console,
then explains the red and green key file rows in Settings.

The RecompArch download contains no console keys, BIOS files, firmware or games. You need your own copies of
your games. Some consoles also need a key file or BIOS file, which RecompArch doesn't provide. This guide can't
help with finding any of those.

## The short version

| Console | Your game | Extra file you may need |
|---|---|---|
| GameCube | A disc image (ISO, RVZ, WIA, CISO, GCZ) | None. Only the Integrated GBA needs a GBA BIOS file, see below |
| Wii | A disc image (ISO, WBFS, RVZ, WIA, CISO, GCZ) | The Wii common key |
| Xbox | An ISO, or an extracted disc folder (pick its `default.xbe`) | None |
| Xbox 360 | An ISO, or an extracted disc folder (pick its `default.xex`) | The Xbox 360 executable key, only if the game's program is encrypted |
| Game Boy, Game Boy Color | A ROM file (GB, GBC) | None |
| Game Boy Advance | A ROM file (GBA) | None |
| Genesis | A ROM file (MD, GEN, BIN) | None |
| Master System, Game Gear, SG-1000 | A ROM file (SMS, GG, SG) | None |
| NES | A ROM file (NES) | None |
| SNES | A ROM file (SFC, SMC) | None |
| Virtual Boy | A ROM file (VB) | None |
| WonderSwan, WonderSwan Color | A ROM file (WS, WSC) | None |
| TurboGrafx-16 / PC Engine, SuperGrafx | A card's ROM file (PCE), or a CD's image (CUE with its BIN files, CHD, ISO) | CD games: your own System Card file |
| Nintendo DS | A ROM file (NDS) that isn't encrypted | None |
| PlayStation | A disc image (CUE with its BIN files, CHD, ISO), or a program file (PSEXE, PS-EXE) | A PlayStation BIOS file: most bought games need it. Homebrew needs none |
| Dreamcast | A homebrew disc (GDI with its track files, CDI, CHD, CUE with its BIN files, ISO), or a homebrew program (ELF). Don't expect bought games to run yet | None |
| Sega Saturn | A disc image (CUE with its BIN files, CHD, ISO), or a homebrew program (ELF) | None |
| PlayStation 2 | A homebrew program (ELF, with its folder if it has files beside it), or a disc image (ISO, CUE with its BIN file, CHD) | None |
| PlayStation 3 | A homebrew program (ELF); or a game's `EBOOT.BIN` in its folder, or a disc's ISO. Don't expect bought games to run yet | The PlayStation 3 key file, only if the game is encrypted. A download also needs its licence file, an encrypted ISO its disc key |
| PSP | A homebrew program (EBOOT.PBP with its folder, PRX, ELF) or a homebrew disc (ISO, CSO, CHD). Bought games, which are encrypted, can't be installed | None. The PSP key file, only if the program is encrypted |
| Wii U | A homebrew program (RPX); a decrypted game's RPX in its `code` folder; or a disc image (WUD, WUX), or `title.tmd` in a game's folder | The Wii U key file, only if the game is encrypted. A disc image also needs its disc key |
| Nintendo 3DS | A homebrew program (3DSX); or a game file (CXI, 3DS, CCI, CIA). Don't expect bought games to run yet | The 3DS key file, only if the game is encrypted |
| PlayStation Vita | A homebrew program (VPK); or `eboot.bin` in a game's folder. Don't expect bought games to run yet | The Vita key file and the game's own licence file, only if the game is encrypted |

You only add a key file once per console. RecompArch checks its form (and, for the Wii and
Xbox 360, that it is the right key), keeps a copy, and uses it while it installs a game. After that, building and playing the game don't need the key at all.

## Where key files go

There are three ways, and they all end up in the same place.

1. On the first start, before the welcome window, a window called **Set up RecompArch - key files**
   lists the key files your version can use. Add them there, or press **Skip** and do it later.
2. Any time later: **Options > Settings...**, the **Program** page, **Key files...**. Same window.
3. When you install a game that needs a key you haven't added, RecompArch asks for it by name and then
   carries on with the install.

In that window, each row has a button. **Add key file...** lets you pick the file, or type the key as
hex digits for the Wii and Xbox 360 keys. The file's name doesn't matter. To swap a key you already
have, use **Replace...** on its row. RecompArch never searches your computer for key files; it only
uses the ones you add.

RecompArch keeps its copy in a `keys` folder inside its data folder. **Open keys folder** in the same
window opens it for you. On Windows that is the `keys` folder next to the program. On Linux it
is next to the program too, or in `~/.local/share/RecompArch/keys` when the program's folder can't be
written to (an AppImage, for example).

If you'd rather copy the file in by hand, these are the names it looks for:

| Key | File in `keys` |
|---|---|
| Wii common key | `wii_common.key` |
| Xbox 360 executable key | `xbox360_executable.key` |
| PlayStation 3 key file | `ps3.key` |
| Wii U key file | `wiiu.key` |
| 3DS key file | `3ds.key` |
| PSP key file | `psp.key` |
| Vita key file | `vita.key` |

The first two are either the 16-byte key file or a text file with the 32 hex digits. The others are text files with
several values, a line `name = hex digits` for each; if a game needs a value yours doesn't have, RecompArch names it. Using the window is
easier, because it tells you straight away if the file is wrong.

Because your key ends up in the RecompArch folder, don't share that folder with anyone.

On Android there's no first-start window for keys yet. The app asks for the key when you install a
game that needs it, with the same two choices: pick the file or type the digits. To add one yourself, open
the menu, **Settings**, then **Key files** under **Program**. Each key has a row that says **Has key file** or
**Missing key file**; tap it to add or replace the key. A console's page in the app's settings has the same row.
The **Xbox 360 executable key** is listed too, but you don't need that one there: the Xbox 360 isn't in the
Android app yet.

## Console by console

### GameCube

GameCube discs aren't encrypted, so any of the disc image types above works and nothing else is
needed.

The one exception is the Integrated GBA, for games that link to a Game Boy Advance (such as Four
Swords Adventures). It needs your own GBA BIOS file. In **Options > Controllers...**, set a port
to **GBA (Integrated)** and press **Browse...** in the **BIOS** row that appears. Or copy the file
into the `gba` folder inside RecompArch's data folder and name it `gba_bios.bin`. Without it, the
GBA in that controller port can't start when no cartridge is chosen.
Everything else about the game works without it. There's no red/green row for this file yet. More in
the [GameCube guide](consoles/gamecube.md).

### Wii

Wii discs are encrypted, so installing one needs the Wii common key. Add it once, in any of the
three ways above. RecompArch checks that it's the right key before it keeps it; if it isn't, it says
"That isn't the Wii common key." and keeps nothing. More in the [Wii guide](consoles/wii.md).

### Xbox

Nothing extra. Pick the ISO, or the `default.xbe` in an extracted disc folder. More in the
[Xbox guide](consoles/xbox.md).

### Xbox 360

Pick the ISO, or the `default.xex` in an extracted disc folder. If the game's program is encrypted,
RecompArch needs the Xbox 360 executable key once. If it isn't encrypted, no key is asked for at all.

When it installs the game, RecompArch stores the program already decrypted, so building and playing
never need the key. A game that an older version of RecompArch installed may ask for the key one
time, to store its program that way. More in the [Xbox 360 guide](consoles/xbox-360.md).

### A game that is a folder

Some games are a folder full of files instead of one file. You don't have to know which file in it is the right one: drag
the folder onto RecompArch's window, or use **File > Install a game's folder...** and pick it. Everything in it is
installed, and your own folder isn't changed. This works for:

- **Wii U**: a decrypted game (`code`, `content` and `meta`), or a downloaded title with its `title.tmd`
- **PlayStation 3**: a disc's folder (with `PS3_GAME` in it) or a download's (with `USRDIR` in it)
- **PlayStation Vita**: a folder with `eboot.bin` and `sce_sys`
- **Xbox and Xbox 360**: an unpacked game with `default.xbe` or `default.xex`
- **GameCube and Wii**: a disc that Dolphin has unpacked (**Extract Entire Disc...**, a folder with `sys` and `files`, for
  the Wii inside `DATA`)
- **PSP**: a homebrew program's folder with its `EBOOT.PBP`
- **PlayStation 2**: a homebrew program (`.elf`) with its files beside it, if the program names them or the folder is called
  like it. A program that you installed from its `.elf` alone gets its files when you install it again. Its saves stay

Keep each game in a folder of its own. RecompArch copies the whole folder, so it refuses one that holds other games too, or
the Downloads folder. Of a PlayStation 2 program in such a folder it installs only the program.

A folder with one game's file or disc image in it works as well, also with all its tracks or discs. So does a list of a
game's discs (`.m3u`) that you drop on the window. The game folders are
searched for all of these too, and such a game is in the list once, even if its folder holds several programs.

Unpacked files of a PlayStation, PlayStation 2, Saturn or Dreamcast disc can't be played: the game asks for the places
they had on the disc, and those are lost. Use the disc's image there, and for a PSP disc too.

### Game Boy, NES, Genesis and other cartridge consoles

Just the ROM file. No BIOS, no key.

That goes for the **Game Boy Advance** too: RecompArch brings its own stand-in for the BIOS. (The GBA BIOS
file under [GameCube](#gamecube) is only for the Integrated GBA in a GameCube controller port.) Link cable
play, the e-Reader, and the tilt and light sensors a few cartridges have don't work yet.

**NES** cartridges came with many different boards inside, and RecompArch knows the common ones and a good
number of rare ones. A game on a board it doesn't know installs, but says so when you press **Play**
and doesn't start. Famicom Disk System games, light gun games and arcade (VS. System) versions don't
work yet.

Many **SNES** cartridges have an extra chip inside. RecompArch has the Super FX, SA-1, S-DD1, SPC7110
and OBC1 so far. A game with another one (DSP, Cx4 and so on) isn't installed, and the hub says why. The mouse, the Super Scope and
adapters for more than two players don't work yet.

**Virtual Boy** games show the left eye's picture in red at first. Settings has a grey picture, both eyes side by
side, and one for red and cyan glasses. A Visual Basic file has the same ending; RecompArch leaves those out.

### Nintendo DS

The ROM file, as long as it isn't encrypted. No key, and no system files either: RecompArch brings free
replacements for the console's own. The game plays right after you install it: there is nothing to build.

The mouse is the finger: hold its left button down on the lower screen to touch it. A game that needs a
Nintendo DSi, or a file that looks encrypted, is turned down with a message when you install it. The microphone
hears silence, there is no wireless play, and cartridges with extra hardware inside (a motion sensor or
Bluetooth, for example) don't work yet.

### PlayStation

**Homebrew works. Of bought games only one has been tried so far**, for a few minutes, and it can be played; others
may not start, or may stop on the way. RecompArch takes disc images (`.cue` with its `.bin` files, `.chd`, `.iso`) and programs that come as one `.psexe` or `.ps-exe` file.
Homebrew needs no BIOS: RecompArch has its own version of the console's system. The memory card is kept in the game's `saves/`
folder. For a second one, turn on **Memory card in slot 2** in the PlayStation's settings; both cards are then in one
save file. More in the [PlayStation guide](consoles/playstation.md).

**BIOS file.** Not strictly required, but most bought games don't start without a PlayStation BIOS file (one file of exactly
512 KB). When you press **Play** on a disc and there is none yet, RecompArch asks for it: **Choose BIOS file...** checks and
keeps it and then starts the game, **Play without it** tries anyway, and **Don't ask again for this game** turns the
question off for that game. You can also add it in the **Key files...** window or on the PlayStation's page in Settings. One
for each region can be added. If the file isn't taken, the message says why: usually it doesn't have the right size.
RecompArch keeps its copy in the `keys` folder. **Use my BIOS file** in the PlayStation's settings, or in one game's,
turns it off (**Never**). Homebrew never uses it. This is new and still experimental.

For a game of several discs, put them beside each other with the number in brackets in their names: `Game (Disc 1).cue`,
`Game (Disc 2).cue`. They are installed together. Changing the disc while a game runs isn't possible yet.
A homebrew disc without the PlayStation's licence text starts, but can't read more files from the disc, just as in a real console.

### Dreamcast

Homebrew: a disc image (`.gdi`, `.cdi`, `.chd`, `.cue` or `.iso`), or a program file that ends in `.elf`. No BIOS file, no
key. A `.gdi` or `.cue` is only a list: its track files have to be beside it. A program that is a plain `.bin` can't be
installed, because nothing in it says what it is.

Your own discs can be installed too, but don't expect them to run yet. More in the [Dreamcast guide](consoles/dreamcast.md).

### PlayStation 3

Homebrew: a readable program file that ends in `.elf`. No firmware, no key.

Your own games can be installed too, but don't expect them to run yet. Pick the `EBOOT.BIN` in the game's
`USRDIR` folder, or the disc's ISO. If it is encrypted, RecompArch asks for your PlayStation 3 key file once. A
download also needs its own licence file (`.rap`, or `.rif` with `act.dat`), and an encrypted ISO its own disc key
(`.dkey`): RecompArch looks for them with the game, otherwise it asks, and it keeps neither. The installed copy is
decrypted, so nothing is asked again. Packages (`.pkg`) can't be installed. More in the
[PlayStation 3 guide](consoles/playstation-3.md).

### Wii U

Homebrew, as one `.rpx` file. Bundles (`.wuhb`) and archives (`.wua`) can't be installed yet.

Your own games can be installed too, from copies that you made of them yourself. If the game is already decrypted (a folder with
`code`, `content` and `meta`), pick the `.rpx` file in `code`: the whole folder is installed, and no key is needed. Keep the
folder complete: `cos.xml` in `code` tells the game how to start, and some games behave oddly without it.

This is still experimental. So far twelve games have been tried this way, on one fast Windows PC and only for their first minutes. Eleven
of them play; the twelfth starts, but needs Nintendo's online service to go on. None has been played to its end, so expect faults, and
expect games to be slow on a PC that is weak or busy with something else.

If the game is still encrypted, pick the disc image (`.wud`, `.wux`), or `title.tmd` in the folder of a downloaded game. RecompArch asks for your
Wii U key file once. A disc image also needs
its own disc key: RecompArch looks beside the image (the image's name with `.key`, or `game.key`, `disc.key` or
`keys.txt`), otherwise it asks, and it doesn't keep it. If the disc holds several games, you choose one. The installed copy is decrypted, so nothing is asked again. No bought game has been
played after being installed this way yet.

With two monitors the GamePad's screen gets a window of its own on the other one (a right click there makes it full screen); with one, it is shown beside the television's. A click on the GamePad's screen touches it. **Screens** in the Wii U's settings, or in one game's, has other ways: in a corner, one above the other, side by side, or only one of them.

What a game plays through the GamePad's own speakers comes out of the PC's too, mixed quietly into the television's sound. Most games send both the same sound: that isn't played twice. **GamePad's sound** in the Wii U's settings can have it always mixed in, or off.

Films are played by your system's own decoder. Windows and Android have one (an N edition of Windows needs the Media Feature Pack); on Linux [install FFmpeg](../linux.md#playing). Without it, films stay black and the game goes on.

### Nintendo 3DS

Homebrew: one `.3dsx` file. No system files, no key.

Your own games can be installed too, but don't expect them to run yet: `.3ds`, `.cci`, `.cxi` or `.cia`. If one is
encrypted, RecompArch asks for your 3DS key file once. The installed copy is decrypted, so nothing is asked again. More in
the [Nintendo 3DS guide](consoles/nintendo-3ds.md).

### PSP

Homebrew: an `EBOOT.PBP`, `.prx` or `.elf`, or a disc (`.iso`, `.cso`, `.chd`). Nothing from a console is needed, and no key.

Many programs come as a folder: the `EBOOT.PBP` with its data beside it. Unpack the whole folder, keep it together and
pick the `EBOOT.PBP` in it; the rest is installed with it.

If a program is encrypted, RecompArch asks for your PSP key file once; the installed copy is decrypted. Bought
disc games and games from the PlayStation Store are encrypted and can't be installed. More in the [PSP guide](consoles/psp.md).

### PlayStation Vita

Homebrew: one `.vpk` file. No system files, no key.

Your own games can be installed too, but don't expect them to run yet. Pick the `.vpk`, or `eboot.bin` in the game's folder.
If the game is encrypted, RecompArch asks for your Vita key file once. The game also needs its own licence file (`work.bin`
or `.rif`): RecompArch looks for it with the game, otherwise it asks, and it doesn't keep it. The installed copy is
decrypted, so nothing is asked again. Encrypted games over 64 MB and packages (`.pkg`) can't be installed yet. More in the
[PlayStation Vita guide](consoles/ps-vita.md).

## The red and green rows in Settings

You'll see key file rows in two places: the **Key files** window (first start, or **Options >
Settings...**, **Program**, **Key files...**), and on a console's own page in
**Options > Settings...**, for example **Wii**. Only consoles that use a key get a row. Consoles
that share a key share one row.

Green **Has key file** means RecompArch found the file in its `keys` folder and could read it. For the Wii and
Xbox 360 it also knows that the key is right; for the others, a wrong value shows when a game is installed.
Nothing to do. The button beside it says **Replace...** in case you ever need to swap it.

Red **Missing key file** means one of two things: there's no file, or RecompArch can't use the one there (it's
damaged, or, for the Wii and Xbox 360, it's a different key). Either way it reads the same.

Red doesn't stop anything else. You can play every game that doesn't need that key, and only
encrypted games of that console need it. So if you only play GameCube games, a red Wii row is fine.

To make it green:

1. Press **Add key file...** on the row and pick your file, or type the digits.
2. If it says "That isn't a key", the file isn't a key file at all, or you typed the wrong number of
   digits. If it says "That isn't the Wii common key." (or the Xbox 360 one), it is a key, but not
   that one, or it's damaged.
3. If it says it couldn't be saved, RecompArch's folder can't be written to. Move the program to a
   folder you can write to, such as one in your Documents.

The row is checked again every second, so if you copy a file into the `keys` folder by hand, it
turns green on its own.

Wii games in your game folders are listed before you have the key too, with **Needs your Wii key file**.
Once you add it, RecompArch looks through the folders again by itself. After copying the file in by
hand, press **Refresh**.

If you don't see any key rows at all, your version is one built without key support (for example a
store version). It plays games that aren't encrypted and turns down encrypted ones with a short
message.

[All guides](README.md)
