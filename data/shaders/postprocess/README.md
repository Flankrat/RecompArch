# Post-processing shaders

Dolphin's post-processing shaders, unchanged, from Dolphin's `Data/Sys/Shaders`
(https://github.com/dolphin-emu/dolphin). Dolphin is GPL-2.0-or-later, and so are these
shaders unless a file says otherwise: `crt_lottes_fast.glsl`, `integer_scaling.glsl` and
`default_pre_post_process.glsl` are public domain, `FXAA.glsl` is under the WTFPL and
`crt_pi.glsl` is GPL-2.0-or-later (their own headers say so).

They are built into the program (`cmake/postprocess_shaders.cmake` makes
`postprocess_shaders.inc` from this folder) and run by `runtime/gx/postprocess.cpp`, which
gives them the same header, built-in values and options Dolphin does, so any shader written
for Dolphin works too. More shaders can go in the `shaders` folder next to `config.ini`
(the app's files folder on Android); one there with the same name as one here is used instead.

`default_pre_post_process.glsl` is the colour correction pass (Graphics > Advanced > Color
Correction in Dolphin), not a shader to pick. Dolphin's `Anaglyph` and `Passive` shaders are
not here: they need stereoscopic 3D, which RecompArch doesn't have yet.
