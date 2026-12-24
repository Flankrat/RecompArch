# Game Boy and Game Boy Color

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | One file, `.gb` or `.gbc` |
| **Key or system file** | None |
| **Building** | Usually under a minute, once |
| **New games** | Any game can be tried |

Both consoles are new in RecompArch and still experimental. If a game does something odd, please [send a report](../problems.md).

**Controls.** One player, with the PC controller in port 1.

| Game Boy | Your controller |
|---|---|
| Cross | Cross or left stick |
| A | A or B |
| B | X or Y |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** Save inside the game, if it can save. Choose the game, then **Game > Open save folder**: the
save is one ordinary `.sav` file. Before a game first changes it in a session, RecompArch puts a copy
into `save_backups` in the game's folder and keeps the newest five.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **Game Boy only**.
* **Colours of original Game Boy games** picks the four shades: grey, a green screen
  and a few more.
* **Colours like the real screen** gives Game Boy Color games the softer colours of the real console.
  Turn it off for stronger ones.
* **Console** chooses which Game Boy runs the game. Automatic is right for nearly all.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* The link cable doesn't work yet.
* Mods and RetroAchievements aren't available for Game Boy games.

[All guides](../README.md)
