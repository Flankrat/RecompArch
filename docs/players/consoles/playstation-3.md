# PlayStation 3

The PlayStation 3 is new here and experimental. **It plays homebrew, not commercial games.** Homebrew
means free programs that people wrote for the console themselves.

## What you need

- A homebrew program as a readable program file that ends in `.elf`. Many are only offered as `.pkg` or
  `.self`; those can't be installed.
- Nothing from a console: no firmware, no key file. RecompArch has its own version of the console's system.
- A graphics card with Vulkan. Without one the PC's processor draws, which is very slow.

Install the file like any other game, press **Build the game's code**, then **Play**. Building takes less
than a minute for most programs.

## What works

- Picture, sound, and up to four controllers with rumble.
- Pause and Stop. A program that knows the console's "leave the game" message gets the chance to save
  first.
- Saves. They're kept in the game's own folder and survive building the code again.

## What doesn't

- **Commercial games.** None has been tried, and none is expected to run.
  Copies of your own discs and downloads don't start either, also when they are unpacked into a folder: their
  program (`EBOOT.BIN`) is still locked. RecompArch tells you so when you add one.
- Programs that need the console's seven helper processors (SPUs). Many use them for sound, so those stay
  silent, or don't start.
- Some ways of drawing: lines and points, smoothed edges, and mixing two pictures in 2D.
- The network, and discs.
- Android.

## Speed

Simple games run at full speed. A program that calculates a lot is much slower than the same program made
for the PC, and you notice it most while it loads: in our tests one large race track took a minute and a
half. A picture that stands still for a while at the start isn't always a crash.

## What we tried

ClassiCube, a block building game with its own PlayStation 3 version, plays, but without sound: its
PlayStation 3 version has none. Anarch, Wake to Hell and Licar play with sound, but none of them comes as a
PlayStation 3 program. We added the small part that connects them to the console ourselves, so you won't
find them as a download.

If a program doesn't start, the game's log says what it asked for that isn't there yet. That line helps
most in a report.
