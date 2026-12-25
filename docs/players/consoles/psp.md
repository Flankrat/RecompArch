# PSP

The PSP is new here and experimental. **It plays homebrew, not commercial games.** Homebrew means free
programs that people wrote for the console themselves.

## What you need

- A homebrew program that is one file: an `EBOOT.PBP`, or a program file that ends in `.prx` or `.elf`.
- Nothing from a console: no system files, and for homebrew no key file. RecompArch brings its own replacement
  for the PSP's system.

Install the file like any other game, press **Build the game's code**, then **Play**.

## What works

- Picture and sound.
- Buttons and the stick. A is Cross, B is Circle, X is Square and Y is Triangle; Back is Select.
- Saves, both the ones made in the PSP's own save window and files a program writes by itself. They're kept in
  the game's own folder, on a memory stick that belongs to that game alone.
- Pause, reset and Stop. Stop and reset wait a moment until a save that has begun is through.

## What doesn't

- **Commercial games.** Disc games (`.iso`, `.cso`) and games from the PlayStation Store can't be installed. With
  your own key file a single encrypted program can be, but don't expect it to run.
- Programs that come as a folder with more files beside the `EBOOT.PBP`. Only the one file is installed, so
  they start without the rest.
- Music in MP3 or AAC, which stays silent, and films, the camera and the network.
- Programs that change the console's own system.
- A log that a program begins empty and never closes can be lost when you stop it.
- Android.

## Speed

The PC's processor draws the picture, on one thread, so a program that draws a lot can run below full speed.

## What we tried

Example programs of PSPSDK, the free toolkit that most PSP homebrew is made with, and a few small free games.

If a program doesn't start, the game's log says why. That line helps most in a report.
