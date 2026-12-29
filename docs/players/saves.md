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
* **Game Boy, Game Boy Advance, NES, SNES, Genesis, Master System, Game Gear, Virtual Boy, WonderSwan, TurboGrafx-16 and
  PlayStation:** the same, but each copy is a single file. See below.
* **Xbox, Xbox 360, Nintendo DS, Nintendo 3DS, Dreamcast, Sega Saturn, PlayStation 2, PlayStation 3, PSP, PlayStation
  Vita and Wii U:** when you start the game, if its saves have changed since the newest copy.

If you stop one of the consoles with single files, or a Nintendo DS game, in the middle of a save, RecompArch lets
it finish first, for up to two seconds. If that isn't enough, the save from before stays, and what there was of the
new one is kept in `save_backups` as a file whose name begins with `unfinished_`.

If an Xbox or Xbox 360 game is still saving when you press **Stop**, close the window or press **Reset**,
RecompArch gives it up to 2 seconds to finish. While you play, it also keeps a copy of your last whole
save. If a session ended in the middle of a save all the same (a crash, the power went off), RecompArch
tells you so the next time you start the game. It never changes your saves by itself. If the game says
your save is damaged:

1. Stop the game.
2. Choose **Game > Open game folder**, then go up two folders.
3. Open `save_backups`, then `last_whole_save`, then `before_cut_off`.
4. Copy what is in it into the `saves` folder and replace the files there.

That copy stays until the next time a save is cut off. `newest` and `older`, beside it, are the last two
copies made while you played.

To go back to one of the five copies:

1. Stop the game.
2. Choose **Game > Open game folder**, then go up two folders. You see `save_backups` there.
3. Open the folder inside it, then the date you want.
4. Copy its contents into the game's save folder, over the files there. Keep a copy of those first.

For the consoles whose copies are single files, `save_backups` holds files such as
`<game>_20261223_201500.sav`, with the date and time in the name:

1. Stop the game, and look at the `.sav` file in its save folder. Note its name, then move it somewhere safe.
2. Copy the backup you want into the save folder.
3. Give it the name the old file had.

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
