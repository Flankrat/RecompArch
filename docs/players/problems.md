# When something goes wrong

## The game isn't in the list

* Press **Refresh**, and check under **Game folders...** that the folder is there and **Search
  subfolders too** is ticked.
* Check that the file type is one RecompArch reads (see your console's page). A game inside a zip or 7z
  file isn't found: extract it first.
* If the bottom of the window says that disc images were **skipped**, point at it to see which. Reading
  them crashed the program before.

## The game can't be installed or played

<!-- Check when #76 merges: which of these words are in the Status column and which in Compatibility. -->

| The hub says | What to do |
|---|---|
| **Not built yet**, **Rebuild needed** | Open Properties and [build it](building.md) |
| **Damaged** | **Game > Reinstall from a disc image...** |
| **Unsupported version** | Your disc is another version of the game. Properties offers **Send the details of my version...**, which helps to add it |
| **Not supported** | An Xbox or Xbox 360 game that RecompArch doesn't know yet. It can't be tried |
| **Can't play** | Open Properties: it says why |

## The build fails

1. Check that the drive has a few GB free.
2. Try once more.
3. Choose **Game > Verify game files**. If files are damaged, reinstall the game.
4. Send the report that the hub offers. It holds the build's log.

## The game doesn't start, stops or looks wrong

Try these in order, and start the game after each one:

1. Look at what is known about the game: point at the word for it in the list, or see
   [the tested games](../tested-games.md). It may be a known problem.
2. [Update RecompArch](updating.md), and build the game again if the hub offers it.
3. Turn off its mods, Gecko codes and game options, if you use any.
4. Put its [settings back to normal](settings.md#back-to-normal).
5. Choose **Game > Verify game files**.
6. Update your graphics card's driver.
7. If the picture is black or wrong, try another **Graphics API** (GameCube, Wii, Xbox 360) under
   **Picture**.
8. Send a report.

If the picture stands still and the hub says the game **hasn't drawn anything for a while**, wait a
moment. If nothing happens, press **Stop**.

**Too slow?** Lower **Internal resolution**, close other programs, and build the game again if the hub
says that some of its code isn't built yet.

## Sending a report

A report is only sent when you press **Send**.

* **After a crash:** the bottom of the hub says that there was a problem. Open **Help > Reports...**.
* **Any other problem:** choose the game, open **Help > Reports...** and press **Report a problem with
  this game...**. Play the game first, so that the report holds the log of what happened.

Write what you were doing, for example "black screen after the first menu". That often helps more
than anything else. You see the list of files before you decide. **Don't send** keeps the report on your
computer and stops asking, and **Open the folder** lets you read it.

### What is in a report

* what happened and when, the RecompArch version and the game;
* your system, processor, memory and graphics card;
* your RecompArch settings and the log of the last session;
* which version of the disc you have: sizes and checksums, no game files;
* after a failed build, the build's log;
* for a game nobody had tried, the facts RecompArch worked out about its code;
* after a crash, where in the program it happened. On Windows that includes a small memory snapshot of
  RecompArch itself.

### What is not in it

* No game files, no saves and no keys.
* RecompArch takes out your name where it finds it: your user folder is written as `~`, and in the memory
  snapshot your user name is blanked. A cut-off piece of it could remain there. Of a Wii Remote's Bluetooth
  address only the last two characters stay in the texts.

Reports go to Sentry, the service the project uses for them. Like any website, it sees the internet
address the report comes from. The [README](../../README.md#crash-reports) has every detail.
