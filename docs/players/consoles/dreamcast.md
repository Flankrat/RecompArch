# Dreamcast

The Dreamcast is new here and experimental. **It plays homebrew, not commercial games.** Homebrew
means free programs that people wrote for the console themselves.

## What you need

- A homebrew disc image: `.gdi`, `.cdi`, `.chd`, `.cue` or `.iso`. A `.gdi` or `.cue` is only a list, so keep its
  track files beside it.
- Or a homebrew program as a file that ends in `.elf`. A plain `.bin` program can't be installed, because nothing
  in it says what it is.
- Nothing from a console: no BIOS file and no key. RecompArch has its own start-up program, system calls and font.

Install the file like any other game, press **Build the game's code**, then **Play**.

## What works

- Picture, with shadows, and sound, with music from the disc.
- Up to four controllers.
- Saves on the console's memory units (VMU). They're kept in the game's own folder and survive building the code again.
- Pause, reset and Stop. Each waits a moment until a save that has begun is through.

## What doesn't

- **Commercial games.** You can install copies of your own discs, but don't expect them to run yet.
- Programs made with Windows CE. RecompArch says so when you pick one.
- Changing discs. A program on several discs starts from the first.
- Keyboard, mouse and light gun, the memory unit's own small screen, and the network. A program that needs a
  keyboard starts, but you can't type.
- Some ways of drawing, such as bump maps, and some of the sound: noise, filters and effects like echo.
- Android.

## Speed

The PC's processor draws the picture, so a program that draws a lot can run below full speed.
On our test PC (a Core i7-14700K) all the programs we tried ran at full speed; an older PC may not manage that.

## What we tried

Ten complete free homebrew games, with buttons pressed by a script and the pictures looked at:

| Game | How far |
|---|---|
| Totally Bazaar | a whole match: three rounds, the winner, back to the title |
| Gravity Wave | a whole flight to "Flight lost" |
| Curse of the Herder | a whole day, to the end. It has no sound of its own that we heard |
| Overbearing Burgers | to game over, without sound |
| Kaiju Lunch Break | the whole lunch break and into overtime |
| Tux Racer | the whole first course, Bunny Hill. Loading takes about two minutes. **Frozen River stops with "Out of memory"** |
| DreamKarts | two laps of a race |
| Ridgeline | a few minutes of driving |
| Rockbot | the start of the first stage |
| Flyboy | a few minutes of play |

And before that: example programs of KallistiOS, the free toolkit that most Dreamcast homebrew is made with, and small test
programs of our own: moving pictures, shadows, sound, saves, and discs with music.

If a program doesn't start, the game's log says what it asked for that isn't there yet. That line helps
most in a report.
