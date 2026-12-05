# RetroAchievements

RecompArch can unlock achievements from [retroachievements.org](https://retroachievements.org)
in the GameCube and Wii games RetroAchievements has sets for, using RetroAchievements' own
library, [rcheevos](https://github.com/RetroAchievements/rcheevos).

## Turning it on

- **Desktop hub:** Tools > RetroAchievements. Tick *Enable RetroAchievements* and log in with
  your RetroAchievements account.
- **Android:** Settings > RetroAchievements.

Your password isn't stored. RetroAchievements sends back a token, which is kept in
`retroachievements.ini` next to the program (the app's own files on Android). *Log out*
forgets the token.

## Playing

When a game starts, it logs in in the background. A notice then shows how many of the game's
achievements you have unlocked, and each new unlock shows over the game. If RetroAchievements
doesn't know the version of the disc, a notice says so.

The game is identified by RetroAchievements' hash of the disc (the same one Dolphin uses). The
installer works it out from your disc image and keeps it with the install. A GameCube game
installed before this can also be identified from its installed files. A Wii game installed
before this needs its disc image to still be where it was installed from; otherwise, install it
again.

## Limits

- **Softcore only.** RetroAchievements' hardcore mode is for emulators it has approved. Unlocks
  from RecompArch count as softcore.
- **No mods or codes.** Achievements stay off while a game has enabled mods (Project+ and
  other code mods included), Gecko codes or game options (the recipe's codes, such as Melee's
  Slippi options) on. Options that only follow a display setting, such as widescreen, don't
  count. The game shows a notice listing what is on, and the hub's Mods and Game options tabs
  say so too.
- TAS script runs never log in.
- Leaderboards and rich presence aren't shown yet.
