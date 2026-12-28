# Nintendo 3DS

The Nintendo 3DS is new here and experimental. **It plays homebrew, not commercial games.** Homebrew
means free programs that people wrote for the console themselves.

## What you need

- A homebrew program that ends in `.3dsx`. Many projects also offer a `.cia`, which is for installing on a real 3DS:
  take the `.3dsx`.
- Nothing from a console: no system files, and for homebrew no key file. RecompArch has its own version of the console's
  font and of the other files a program expects.
- A graphics card with Vulkan 1.1. Without one the PC's processor draws, which is far too slow for most programs.

Install the file like any other game, press **Build the game's code**, then **Play**. Building takes less
than a minute for most programs. A very large one, such as a video player, can take half an hour or more.

## Controls

| Nintendo 3DS | Your controller |
|---|---|
| D-pad | Cross |
| Circle Pad | Left stick |
| C-Stick | Right stick |
| A, B, X, Y | The button in the same place: B, A, Y, X |
| L and R, ZL and ZR | LB and RB, LT and RT |
| Start, Select | Start, Back |
| Touch screen | The mouse: hold its left button down on the lower picture |

## What works

- Both screens, one above the other, sound, and the touch screen.
- Pause, Stop and playing again.
- Saves. They're kept in the game's own `saves` folder and survive building the code again. If a program is
  stopped or crashes in the middle of a save, the save from before stays.

## What doesn't

- **Commercial games.** Don't expect them to run yet. With your own key file you can install your own games
  ([how](../setup.md#nintendo-3ds)), but that only decrypts them.
- Typing text with the console's own keyboard: a program that asks for it gets a fixed answer. Keyboards that a
  program draws itself work.
- The network. Programs are told that there is no connection.
- The cameras, the microphone, amiibo, and the 3D effect.
- Parts of the console that RecompArch doesn't have, such as the internet browser. A program that opens one ends
  with a message.
- Android.

## Speed

On our Windows PC with a GeForce RTX 4070 everything we tried ran at the console's full speed, 60 pictures a second. We
haven't tried it with graphics cards of other makers.

**Picture size** in the console's settings draws finer than the 3DS did.

## What we tried

Among others, all of them free: Pixel Dungeon 3DS, Shattered Pixel Dungeon 3DS, BeatRush, PieceDuel, 3DStris, Craftus
Reloaded, 3DEins, the Descry music tracker, CalculaThreeDS, GraphCalc3DS and Whittle. One of 26 didn't run: spelunkr
stays black.

If a program doesn't start or something looks wrong, please [send a report](../problems.md) with the program's name and
where you got it.

[All guides](../README.md)
