Sonic Free Riders' own code for its program (C++ files here are compiled in; see
cores/x360/game.cmake). Planned: gamepad controls in place of Kinect, by replacing the game's
functions that turn the player's pose into lean, crouch, jump and boost. Found once the game
is dumped (no symbols: traced from the Kinect/NUI calls).

Licence: MIT, like all of recipes/x360/ and cores/x360/ (their LICENSE files). While they
stay MIT, nothing from RecompArch's GPL code (runtime/, tools/; GPL-3.0-or-later) may be
copied into these files.
