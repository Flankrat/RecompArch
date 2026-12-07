# Graphics mods (Dolphin's)

These are Dolphin's own graphics mods (Dolphin's `Data/Sys/Load/GraphicMods`, from Dolphin
commit 44f6a70, GPL-2.0-or-later, by the Dolphin Team and the authors each `metadata.json`
names). They are built into the program (`cmake/graphic_mods.cmake` makes
`graphic_mods.inc` from this folder) and work as in Dolphin (`runtime/gx/graphics_mods.h`):

- Each folder is one mod for the games its `<game ID>.txt` names (the ID or its first three
  characters; `all.txt`: every game), or a folder named with the game ID.
- `metadata.json`: `meta` (title, author, description), `groups` (named lists of targets:
  textures drawn, EFB copies, projections) and `features` (an action on a group: `skip`,
  `move`, `scale`, `print`).
- The "All Games" mods have no groups of their own: they act on the groups (Bloom, DOF, HUD)
  that the game's own mods name.

The four mods made of Dolphin's `custom_pipeline` action (All Games Blurred Bloom, All Games
Blurred DOF, De Blob / De Blob 2 Bloom Blurred) also have their assets here: the
`.rastershader` / `.rastermaterial` JSON files and the `.glsl` shaders, which run over the EFB
copies the mod picks (Dolphin's post-EFB materials). Everything else is each mod's
`metadata.json` and `.txt` files.

Players' own mods go in the game's folder, `graphic_mods/` (laid out as Dolphin's
`Load/GraphicMods`), and Dolphin's own user folder `Load/GraphicMods` is read too. Which ones
are on is kept in the game's folder, `graphic_mods.json` (Dolphin's
`Config/GraphicMods/<game ID>.json` format).
