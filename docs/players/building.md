# What "building" a game means

A console game is written for the console's processor, which your computer can't run directly.
RecompArch translates the game's code into code for your own computer. That is **building**. It
happens on your computer, from the game you installed. Nothing is downloaded, and the tools it needs
come with the program (on Linux, Xbox and Xbox 360 games need [a few more](linux-and-android.md)).

You build a game once. After that you only press **Play**.

## How long it takes

| Games | On a PC | On an Android phone |
|---|---|---|
| GameCube, Wii | most a few minutes, the largest up to an hour | longer than on a PC |
| Game Boy, NES and the other small consoles | often under a minute; a big Game Boy Advance game takes longer | not possible yet |
| Xbox | a few minutes | not possible yet |
| Xbox 360 | 10 to 30 minutes | not in the Android app yet |

Nintendo DS games need no build: they play right after you install them.

Large games and slower computers take longer. Your computer will be busy and may get louder: that is
normal. Leave RecompArch open until the build is done. **Cancel** stops it, and you can start again
later.

## How to build

* **One game:** open its **Properties** and press **Build the game's code**. For a GameCube or Wii game
  nobody has tried yet the button says **Try building it (experimental)**.
* **Many games:** choose **Tools > Build all games...**, tick what you want and press **Build
  them**. The games are built one after another. One that fails doesn't stop the others.

## When it asks you to build again

* **After an update of RecompArch.** The new version may translate some games better. GameCube and
  Wii games marked **Update available** still play until you build them again. A game marked
  **Rebuild needed** has to be built first.
* **When some code was missing.** Some games load more code while you play. RecompArch remembers it
  and offers **Build it again**, which can make the game run faster.
* **After turning on a mod that changes the game's code.**

Building doesn't change your saves.

## Disk space

RecompArch keeps some build files so that the next build of a game is quicker. For a large game they
can take about 1 GB. **Properties** shows the size, with a **Remove them** button. Removing them is
safe; the next build just takes longer.

If a build fails, see [When something goes wrong](problems.md#the-build-fails).
