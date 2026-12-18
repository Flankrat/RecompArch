# tools/data

Data files the scripts read. The build kit next to the published program includes them
(`tools/stage_build_kit.py`).

## sdk_refs.json

The reference pack (`tools/ref_pack.py` makes it from the recipes and their installed discs;
`tools/sdk_find.py` reads it). For each game with a recipe it holds what's needed to find the
runtime's SDK functions in another game: the place in the function list, size and signature
name of the functions around each SDK function, a hash of their instructions with what
differs between games masked out, the functions reading the exception table, r13, and the
recipe's SDK addresses. It holds no code of any game. With it, a player's experimental game
is compared with every game that has a recipe, without those games installed. Remake it
(`python tools/ref_pack.py --check`) when a recipe is added or its `game_addrs.txt` changes;
`--check` confirms the pack finds what the games themselves find.

## totaldb.dsy

Dolphin's signature database: hashes of the GameCube/Wii SDK's functions with their names.
`tools/sigdb.py` uses it to name a game's SDK functions. `tools/new_game.py` uses it to find
the addresses the runtime needs, including on a player's PC for an experimental game
(`--local`, which never downloads anything). It holds names and hashes only, no game code.

- Source: the Dolphin emulator, `Data/Sys/totaldb.dsy` at commit
  `b4b80e1be97781ceb5f7581abd854588252e867c` (unchanged there since November 2017):
  https://github.com/dolphin-emu/dolphin/blob/b4b80e1be97781ceb5f7581abd854588252e867c/Data/Sys/totaldb.dsy
- SHA-256: `09fb4a167946dbdfee5890c0f027e40b3eacbb6cc5ee9184adeb9d1a81c2c0aa`
- Licence: Dolphin is GPL-2.0-or-later, and this file is used here under GPL-2.0-or-later, this
  project's licence (`LICENSE`). Copyright the Dolphin Emulator Project.
