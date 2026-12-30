# PlayStation 3

The PlayStation 3 is new here and experimental. **It plays homebrew, not commercial games.** Homebrew
means free programs that people wrote for the console themselves.

## What you need

- A homebrew program as a readable program file that ends in `.elf`, or one in a `.self` that isn't encrypted. Many are
  only offered as `.pkg`; those can't be installed.
- Or a homebrew game as a folder, the way it lies on the console: `PARAM.SFO`, and `USRDIR` with `EBOOT.BIN` in it. Choose
  `EBOOT.BIN`; the game finds its other files.
- Nothing from a console: no firmware, and for homebrew no key file. RecompArch has its own version of the console's system.
- A graphics card with Vulkan. Without one the PC's processor draws, which is very slow.

Install the file like any other game, press **Build the game's code**, then **Play**. Building takes less
than a minute for most programs.

## What works

- Picture, sound, and up to four controllers with rumble.
- Pause and Stop. A program that knows the console's "leave the game" message gets the chance to save
  first.
- Saves. They're kept in the game's own folder and survive building the code again.
- The console's six helper processors (SPUs), but slowly: see Speed.

## What doesn't

- **Commercial games.** None has been tried, and none is expected to run yet. With your own key file you can
  install copies of your discs and downloads ([how](../setup.md#playstation-3)), but that only decrypts them.
- Programs that use the helper processors without the console's system ("raw"), or through its SPURS library.
- Some ways of drawing: smoothed edges, and mixing two pictures in 2D. Drawing with extra bright colours (HDR) works, but
  the PC's processor does it, which is slow.
- The console's own dialogs. A question from the system ("Do you want to continue?") isn't shown: after a second it
  is answered with what the console suggests, which can be "yes" to writing over a save. A message over the game says so.
- The list of saves. **When a game asks which save to write over, the one it suggests is overwritten without asking you**,
  and a message says which it was. If the game offers a new save, that is taken instead, and nothing is lost.
- Trophies and the network.
- Android.

## Speed

Simple games run at full speed. A program that calculates a lot is much slower than the same program made
for the PC, and you notice it most while it loads: in our tests one large race track took a minute and a
half. The helper processors are followed instruction by instruction, about 20 times slower than on the console when all six
are busy. A picture that stands still for a while at the start isn't always a crash.

## What we tried

ClassiCube, a block building game with its own PlayStation 3 version, plays, but without sound: its
PlayStation 3 version has none. Anarch, Wake to Hell and Licar play with sound, but none of them comes as a
PlayStation 3 program. We added the small part that connects them to the console ourselves, so you won't
find them as a download.

If a program doesn't start, the game's log says what it asked for that isn't there yet. That line helps
most in a report.
