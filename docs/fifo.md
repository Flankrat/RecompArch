# FIFO recordings

Like Dolphin's FIFO Player: a few seconds of what a game sent to the graphics chip, saved to
a file and played back later without the game. A graphics bug caught this way can be looked
at again and again, sent with a bug report, and used to check a renderer change, without
playing to the spot where it shows.

## Recording

- **Desktop hub:** Tools > Start/Stop FIFO Recording while a game plays.
- **Hotkey:** Start/Stop FIFO Recording in the hotkey settings (no key by default).
- **Android:** the game menu's Start/stop FIFO recording.
- **Command line (test runs):** `--fifo-record <file> <start frame> <frames>` starts by
  itself at that frame (frames counted from the game's start) and stops after that many.

Recordings started from the hub, the hotkey or the game menu stop when asked again and go to
`<game folder>/fifo/<game ID>_<date>_<time>.rafifo`. They are big: the first frame holds all
of the console's RAM (compressed), and every frame after it the RAM that changed and its
commands. Four seconds of Melee's menus came to about 30 MB.

## Playing back

```
RecompArch --fifo-play <file> [--fifo-loops <n>] [--fifo-fast] [--shots <n>]
```

Opens the game window and plays the recording at 60 frames a second, over and over until the
window is closed. `--fifo-loops <n>` stops after n times through, `--fifo-fast` plays as fast
as the renderer can, and `--shots <n>` saves every nth frame as `shot_*.bmp`. The renderer
settings (backend, internal resolution, shader compilation mode) are the program's own, so a
recording made with one setting can be played with another.

To check a renderer change against recordings automatically, `tools/regress.py fifo --exe
<program> --rec <file or folder>` plays each one and compares every 30th frame with the
pictures the last good build made (see [tas.md](tas.md#regression-runs)).

## What a recording holds

The graphics chip's state when the recording started (its registers and palette memory),
all of RAM, then per frame the RAM pages that changed during it and the commands it sent.
Playback puts the registers back through the graphics chip as commands, the RAM in place,
and runs the commands. Not recorded, as in Dolphin: what was on screen and in the EFB before
the recording started, so the first frames can be wrong where a game reuses a picture it
copied out of the EFB earlier; and RAM the CPU changed in the middle of a frame is seen as it
was at the frame's end.
