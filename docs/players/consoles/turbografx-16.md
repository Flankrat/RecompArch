# TurboGrafx-16 / PC Engine and SuperGrafx

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | A game on a card (HuCard): one file, `.pce`. A CD game: `.cue` with its `.bin` files, `.chd` or `.iso` |
| **Key or system file** | Cards: none. CD games: your own System Card file |
| **Building** | Usually under a minute, once |
| **New games** | Any game can be tried |

This console is new in RecompArch and still experimental, and we tested it mostly with homebrew. If a game does something odd,
please [send a report](../problems.md).

**CD games** need the System Card, the card that sat in the console's slot while a CD was played. RecompArch doesn't come with it:
use the file from your own (256 KB, `.pce`). The first time you play a CD game, RecompArch asks for it; you can also add it in
**Settings** on the TurboGrafx-16's page. Version 3 (Super CD-ROM²) plays the most games. The memory of the Super CD-ROM² and of
the Arcade Card is built in. CDs are new and so far tested only with homebrew, so please tell us how yours do.

**Controls.** Up to four players.

| TurboGrafx-16 | Your controller |
|---|---|
| Direction pad | Cross or left stick |
| I | B |
| II | A |
| Run | Start |
| Select | Back |
| III, IV, V and VI (a controller with six buttons) | X, Y, LB and RB |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Many games on cards give you a password instead. Choose the game, then
**Game > Open save folder**: the save is one ordinary `.sav` file. Each game has its own, so games don't share the console's small
backup memory. Before a game first changes it in a session, RecompArch puts a copy into `save_backups` in the game's folder and
keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **TurboGrafx-16 only**.
* A `.cue` is only a list, so keep all its `.bin` files beside it.
* A CD game's code is read from the disc into the console's memory, so it can't be built ahead: it runs interpreted, at full speed.
* The few CDs that need another card than the System Card (Games Express) don't start. Graphics on music discs (CD+G) aren't shown.
* Files with 512 extra bytes in front work, and so do games from Japan and from the US.
* **Controllers with six buttons** is off at first. Switch it on only for games made for it: most others read it wrongly.
* If a game for one player doesn't react while two or more controllers are connected, set **Several players** to **One controller**.
* The five games made for the SuperGrafx get that console by themselves; **Console** chooses it by hand.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for TurboGrafx-16 games.

[All guides](../README.md)
