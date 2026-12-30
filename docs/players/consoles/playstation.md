# PlayStation

| | |
|---|---|
| **Works on** | Windows and Linux. Not on Android yet |
| **Your game as** | A disc image (`.cue` with its `.bin` files, `.chd`, `.iso`), or a program as one file (`.psexe`, `.ps-exe`) |
| **Key or system file** | Homebrew: none. Most bought games need a PlayStation BIOS file |
| **Building** | Usually under a minute, once |
| **New games** | Any disc or program can be tried. Homebrew works, bought games are hardly tested |

**Homebrew works**, from discs and as single programs: things people wrote for the console themselves.
**Bought games are hardly tested.** One has been tried so far, for a few minutes on Windows, and it can be
played. Others may not start, or may stop on the way. This console is new in RecompArch and still experimental. If a game does something odd,
please [send a report](../problems.md).

**Discs.** With a `.cue`, keep its `.bin` files beside it and pick the `.cue`. For a game of several discs, put them
beside each other with the number in brackets: `Game (Disc 1).cue`, `Game (Disc 2).cue`. They are installed together,
but **you can't change the disc while a game runs yet**, so such a game can't go past its first disc. RecompArch
has nothing that gets a PlayStation game past a check for its original disc, so such a game may stop. A homebrew disc without the
PlayStation's licence text starts, but can't read more files from the disc, just as in a real console.

**BIOS file.** Not strictly required, but most bought games need a PlayStation BIOS file to start. RecompArch asks for it when
you press **Play** on a disc and there is none yet. [More about it](../setup.md#playstation).

**Controls.** Up to two players, with PC controllers in ports 1 and 2. The four buttons lie where
they do on the console.

| PlayStation | Your controller |
|---|---|
| Cross | Cross or left stick |
| ✕, ○, □, △ | A, B, X, Y |
| L1, R1 | LB, RB |
| L2, R2 | LT, RT |
| Start, Select | Start, Back |

To change buttons, use **Options > Controllers...**, under **Xbox Controllers**.

**Saves.** The memory card is one `.sav` file in the game's save folder (**Game > Open save folder**).
Every game has a card of its own; the discs of one game share it. The second slot is empty at first. To put a card in, turn on
**Memory card in slot 2** and start the program again. Both cards are kept in the same file.
If you stop in the middle of a save, the game runs on unseen for up to two seconds to finish it.

**Good to know**

* The settings named here are this console's own: right-click the game, **Properties**, **Settings**, under
  **PlayStation only**.
* **Console** chooses between American/Japanese and European timing. Automatic follows
  the program. European consoles are slower.
* If RecompArch offers **Build it again** after you have played, it found more of the game's code. The
  game plays without it too.
* If something looks wrong, turn off **Use the compiled code** and try the same place
  again. Tell us in your report whether that helped.
* Mods and RetroAchievements aren't available for PlayStation games.

[All guides](../README.md)
