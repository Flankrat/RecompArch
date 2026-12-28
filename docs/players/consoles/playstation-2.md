# PlayStation 2

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | A homebrew program, `.elf`, or a disc image: `.iso`, `.cue` with its `.bin` file, or `.chd` |
| **Key or system file** | None. RecompArch has its own stand-in for the console's system software |
| **Building** | Usually under a minute, once |
| **New games** | **Homebrew only** for now |

This console is new in RecompArch and still experimental. **Bought games don't run yet.** You can install your own disc, but
don't expect it to play: most games bring parts of the console's system software along on their disc, and RecompArch can't use
those yet. The one we tried starts and then stands still.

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
* A program that needs other files beside it has to be on a disc image: only the `.elf` itself is installed.
* The second memory card, changing discs while you play, films, USB devices and the network aren't there yet.
* Mods and RetroAchievements aren't available for PlayStation 2 games.
* If a program does something odd, please [send a report](../problems.md).

[All guides](../README.md)
