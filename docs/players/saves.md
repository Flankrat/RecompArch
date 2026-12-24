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
* **Game Boy, Game Boy Advance, NES, SNES, Genesis, Virtual Boy and PlayStation:** right before the game's
  save file is first changed in a session. Here the copies are files, not folders.

If you stop one of these games, or a Nintendo DS game, in the middle of a save, RecompArch lets it finish first, for
up to two seconds. If that isn't enough, the save from before stays, and what there was of the new one is
kept in `save_backups` as a file whose name begins with `unfinished_`.

To go back to one:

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
