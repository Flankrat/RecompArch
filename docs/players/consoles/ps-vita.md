# PlayStation Vita

The PlayStation Vita is new here and experimental. **It plays homebrew, not commercial games.** Homebrew
means free programs that people wrote for the console themselves.

## What you need

- A homebrew program that is one `.vpk` file.
- Nothing from a console: no system files, and for homebrew no key file. RecompArch has its own replacement for
  the console's system.
- A graphics card with Vulkan.

Install the file like any other game, press **Build the game's code**, then **Play**.

## Controls

| PlayStation Vita | Your controller |
|---|---|
| D-pad, both sticks | The same |
| Cross, Circle, Square, Triangle | The button in the same place: A, B, X, Y |
| L and R | LB and RB |
| Start, Select | Start, Back |
| Touch screen | The mouse: hold its left button down on the picture |
| Touch surface on the back | LT touches its left half, RT its right half |

## What works

- Picture and sound, buttons, sticks and touch.
- Pause, Stop and playing again.
- Text in the console's own fonts. RecompArch writes it with a free font, so the letters look a little different, and the console's
  button symbols are missing.
- Saves. They're kept in the game's own `saves` folder. If a program is stopped or crashes in the middle of a
  save, the save from before stays.

## What doesn't

- **Commercial games.** Don't expect them to run yet. With your own key file and the game's licence file you can install
  your own games ([how](../setup.md#playstation-vita)), but that only decrypts them.
- Programs that bring graphics programs (shaders) of their own: most of those can't be drawn yet. What is made with
  vita2d or SDL, as much of the homebrew is, can be.
- The network, the cameras and the microphone.
- A program that keeps its save file open all the time can lose the last few seconds before you press Stop. A log that a
  program begins empty and never closes can be lost.
- Android.

## Speed

Everything that ran in our tests did so at the full 60 pictures a second, on a Windows PC with a Core i7-14700K and a GeForce
RTX 4070. These are small programs; we don't know yet how a large one does.

## What we tried

28 free programs, and all of them start. The games Leftseat, Trogdor: Reburninated, Dungeon Rush, Abuse, Atomiks, Connect Four, MaDn
(Ludo), Glitch Blocks, Ball Hunter, MSweep, Card Quest, vitaSnake, SuDokuL, Quantimmum Chess and three small ones (Breakout, Snake and
Space Invaders) can be played, and the text tester and most of the example programs of VitaSDK, the free toolkit that Vita homebrew
is made with, run too. BLASTbeat shows its title, which is all there is of it so far. Trogdor is silent: its sounds are separate files, not in
its package.

Programs built with VitaSDK as it was in December 2026 can show boxes instead of letters, or no text at all, if they bring a font of their
own. That comes from the toolkit's FreeType package, which doesn't fit its new C library, not from RecompArch. A package the program's author
made earlier is fine.

If a program doesn't start or something looks wrong, please [send a report](../problems.md) with the program's name and
where you got it.

[All guides](../README.md)
