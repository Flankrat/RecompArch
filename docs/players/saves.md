# Saves and backups

Save inside the game, as on the console. **Stop**, **Reset** and closing the hub don't save for you.

## Where your saves are

Choose the game, then **Game > Open save folder**. Every game has a folder of its own in
RecompArch's `games` folder, and its saves are in there.

## Make a backup

* **Everything:** close RecompArch and copy its whole folder to another drive. Games, saves and
  settings are all inside (on Linux see [here](linux-and-android.md)).
* **One game's saves:** stop the game, open its save folder and copy what is in it.

### Automatic backups

RecompArch copies a game's saves to `save_backups` in the game's folder and keeps the newest five
copies. When it does so depends on the console:

* **GameCube and Wii:** right before the game first changes its saves in a session.
* **Xbox and Xbox 360:** when you start the game, if its saves have changed since the newest copy.

If an Xbox or Xbox 360 game ends in the middle of saving (you pressed **Stop**, it crashed, the power went
off), RecompArch first gives it up to 2 seconds to finish. If that isn't enough, you get the save from
before it back. What was there instead is in `save_backups/guard/cut_off`; only the last two such cases are
kept (the older one in `cut_off_before`). If the save before can't be put back, for example because another
program has the file open, your saves stay as they are, and that save is in `save_backups/last_whole_save`.

To go back to one of the five copies:

1. Stop the game.
2. Choose **Game > Open game folder**, then go up two folders. You see `save_backups` there.
3. Open the folder inside it, then the date you want.
4. Copy its contents into the game's save folder, over the files there. Keep a copy of those first.

## Move saves from or to Dolphin (GameCube and Wii)

**Tools > Save Manager...** has a tab for each of the two consoles. You can:

* bring in saves from Dolphin, or GameCube save and memory card files;
* **Export...** a game's saves to a folder;
* send them **To Dolphin** on the same computer. Close Dolphin first.

Stop the game before you bring saves in. A save that gets replaced is kept aside, not deleted.
Saves for a game you haven't installed yet are kept until you install and start it.

## Installing a game again

**Reinstall** replaces only the game's files. Your saves stay. If you delete a game's folder in
`games` by hand, its saves are deleted with it.

On a phone, uninstalling the app deletes the saves too: [export them first](linux-and-android.md#android).
