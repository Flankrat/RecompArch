# Setting up: which file goes where

This page is for getting your games and files in place before you play. It goes console by console,
then explains the red and green key file rows in Settings.

RecompArch never includes keys, BIOS files, firmware or games, and never will. Everything here is
about your own copies of your own games, and files from your own console. This guide can't help with
finding any of those.

## The short version

| Console | Your game | Extra file you may need |
|---|---|---|
| GameCube | A disc image (ISO, RVZ, WIA, CISO, GCZ) | None. Only the Integrated GBA needs a GBA BIOS file, see below |
| Wii | A disc image (ISO, WBFS, RVZ, WIA, CISO, GCZ) | The Wii common key |
| Xbox | An ISO, or an extracted disc folder (pick its `default.xbe`) | None |
| Xbox 360 | An ISO, or an extracted disc folder (pick its `default.xex`) | The Xbox 360 executable key, only if the game's program is encrypted |
| Game Boy, Game Boy Color | A ROM file (GB, GBC) | None |
| Genesis | A ROM file (MD, GEN, BIN) | None |
| NES | A ROM file (NES) | None |

You only add a key file once per console. RecompArch checks it, keeps a copy, and uses it while it
installs a game. After that, building and playing the game don't need the key at all.

## Where key files go

There are three ways, and they all end up in the same place.

1. On the first start, before the welcome window, a window called **Set up RecompArch - key files**
   lists the key files your version can use. Add them there, or press **Skip** and do it later.
2. Any time later: **Options > Settings...**, the **Program** page, **Key files...**. Same window.
3. When you install a game that needs a key you haven't added, RecompArch asks for it by name and then
   carries on with the install.

In that window, each row has a button. **Add key file...** lets you pick the file, or type the key as
hex digits for the Wii and Xbox 360 keys. **Add from a folder...** looks through a folder you pick
(and a few folders inside it) and adds the keys you're still missing. It goes by what's in the
files, so the names don't matter. To swap a key you already have, use **Replace...** on its row.

RecompArch keeps its copy in a `keys` folder inside its data folder. **Open keys folder** in the same
window opens it for you. On Windows that is the `keys` folder next to the program. On Linux it
is next to the program too, or in `~/.local/share/RecompArch/keys` when the program's folder can't be
written to (an AppImage, for example).

If you'd rather copy the file in by hand, these are the names it looks for:

| Key | File in `keys` |
|---|---|
| Wii common key | `wii_common.key` |
| Xbox 360 executable key | `xbox360_executable.key` |

Each is either the 16-byte key file or a text file with the 32 hex digits. Using the window is
easier, because it tells you straight away if the file is wrong.

Because your key ends up in the RecompArch folder, don't share that folder with anyone.

On Android there's no first-start window for keys yet. The app asks for the key when you install a
game that needs it, with the same two choices: pick the file or type the digits. A console's page
in the app's settings shows its key as **In place** or **Not given**; tap it to add or replace the key.
The app's menu also has **Wii common key** and **Xbox 360 executable key**, which is quicker.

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

### Game Boy, Game Boy Color, NES and Genesis

Just the ROM file. No BIOS, no key.

NES cartridges came with many different boards inside, and RecompArch knows the common ones and a good
number of rare ones. A game on a board it doesn't know installs, but says so when you press **Play**
and doesn't start. Famicom Disk System games, light gun games and arcade (VS. System) versions don't
work yet.

### Coming later

These consoles aren't in the released program yet, or their key support is still being reviewed.
Each will work the same way as above: a copy that's already decrypted works with no key file, and
an encrypted one is decrypted once, while it installs, with your own file.

| Console | Plan |
|---|---|
| PSP | Already decrypted copies work without anything. Encrypted ones take a PSP key file, `psp.key`: a text file with one `name = hex digits` line per value. Downloaded games will also need that game's own licence file |
| PS Vita | A Vita key file, plus the game's own licence file, which RecompArch looks for next to the game |
| PS3 | A PS3 key file, plus the game's licence for downloads, or the disc's own key for locked disc images |
| Nintendo 3DS | Decrypted copies with no key; encrypted ones with your own key file |
| Wii U | Decrypted dumps with no key; encrypted disc images and downloaded titles with your own key file |
| Saturn | Being built to run without a BIOS file |

When one of these arrives, its key file gets a row in the same **Key files** window, and this page
gets its own section.

## The red and green rows in Settings

You'll see key file rows in two places: the **Key files** window (first start, or **Options >
Settings...**, **Program**, **Key files...**), and on a console's own page in
**Options > Settings...**, for example **Wii**. Only consoles that use a key get a row. Consoles
that share a key share one row.

Green **Has key file** means RecompArch found the file in its `keys` folder and it's the right key.
Nothing to do. The button beside it says **Replace...** in case you ever need to swap it.

Red **Missing key file** means one of two things: there's no file, or the file there isn't the right
key (it's damaged, or it's a different key). Either way it reads the same.

Red doesn't stop anything else. You can play every game that doesn't need that key, and only
encrypted games of that console need it. So if you only play GameCube games, a red Wii row is fine.

To make it green:

1. Press **Add key file...** on the row and pick your file, or type the digits.
2. Or press **Add from a folder...** and pick the folder where your key files are.
3. If it says "That isn't a key", the file isn't a key file at all, or you typed the wrong number of
   digits. If it says "That isn't the Wii common key." (or the Xbox 360 one), it is a key, but not
   that one, or it's damaged.
4. If it says "No key files found in that folder.", none of the files in it is a key you're still
   missing. Check that you picked the right folder.
5. If it says it couldn't be saved, RecompArch's folder can't be written to. Move the program to a
   folder you can write to, such as one in your Documents.

The row is checked again every second, so if you copy a file into the `keys` folder by hand, it
turns green on its own.

For the PSP's key file (once the PSP arrives), green means the file is in place and looks right.
Whether it opens a game is only known when you install one, because there is nothing to check it
against before that.

If you don't see any key rows at all, your version is one built without key support (for example a
store version). It plays games that aren't encrypted and turns down encrypted ones with a short
message.

[All guides](README.md)
