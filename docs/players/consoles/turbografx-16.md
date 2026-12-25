# TurboGrafx-16 / PC Engine and SuperGrafx

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.pce`: a game on a card (HuCard). CD games don't work |
| **Key or system file** | None |
| **Building** | Usually under a minute, once. A large game takes longer |
| **New games** | Any game on a card can be tried |

This console is new in RecompArch and still experimental, and we tested it mostly with homebrew. If a game does something odd,
please [send a report](../problems.md).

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
* CD games (TurboGrafx-CD, CD-ROM²) can't be played, and a system card doesn't change that.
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
