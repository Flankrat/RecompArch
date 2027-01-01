# PlayStation 2

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | A homebrew program, `.elf` (with the files beside it), or a disc image: `.iso`, `.cue` with its `.bin` file, or `.chd` |
| **Key or system file** | None. RecompArch has its own stand-in for the console's system software |
| **Building** | Homebrew: usually under a minute, once. A bought game takes a few minutes when you build it again after playing (see below) |
| **New games** | Homebrew. **Bought games only begin to work** |

This console is new in RecompArch and still experimental. **Don't expect to play a bought game at full speed yet.** You can
install your own disc. We have tried only one game: its first screens, its opening film with sound and its menus work, and a
fight begins and looks right, but it is far too slow to play. Others may stop earlier.

**A bought game is very slow the first time.** Most games unpack their code while they run, so the first build can't see it.
RecompArch writes down what it found. Close the game after a while, and build it again when RecompArch offers to: then it runs
much faster. That can take more than one round, as a game may unpack other parts later.

**Controls.** Up to two players.

| PlayStation 2 | Your controller |
|---|---|
| Direction pad, both sticks | The same |
| Cross, Circle, Square, Triangle | A, B, X, Y |
| L1, R1 | LB, RB |
| L2, R2 | LT, RT |
| L3, R3 | Press the sticks |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Each game has a memory card of its own. Choose the game, then **Game > Open save folder**: `memory_card_1.ps2` is the
card, in the form the PCSX2 emulator uses too. RecompArch keeps older copies in `save_backups` in the game's folder.

**Good to know**

* A `.cue` is only a list, so keep its `.bin` file beside it.
* A program that needs other files beside it gets them if it lies in a folder of its own with them, and if it names them or
  the folder is called like it. Otherwise only the `.elf` is installed. It can't write into that folder, only to the memory card.
* The second memory card, changing discs while you play, USB devices and the network aren't there yet.
* The sound chip's echo isn't there yet, so some games sound drier than on the console.
* Mods and RetroAchievements aren't available for PlayStation 2 games.
* If a program does something odd, please [send a report](../problems.md).

[All guides](../README.md)
