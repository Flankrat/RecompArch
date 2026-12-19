# SPDX-License-Identifier: GPL-3.0-or-later
# Dolphin's graphics mods (data/graphic_mods: each mod's metadata.json and <game ID>.txt files,
# and the custom_pipeline mods' assets: .rastershader / .rastermaterial JSON and .glsl shaders),
# built into the program: graphic_mods.inc holds each file's path (relative to data/graphic_mods,
# with "/") and bytes, for runtime/gx/graphics_mods.cpp ({ "path", bytes, size }, ...). Made at
# configure time, and again when a file changes.
file(GLOB_RECURSE RECOMP_GM_FILES CONFIGURE_DEPENDS
     ${CMAKE_SOURCE_DIR}/data/graphic_mods/*.json ${CMAKE_SOURCE_DIR}/data/graphic_mods/*.txt
     ${CMAKE_SOURCE_DIR}/data/graphic_mods/*.glsl ${CMAKE_SOURCE_DIR}/data/graphic_mods/*.rastershader
     ${CMAKE_SOURCE_DIR}/data/graphic_mods/*.rastermaterial)
list(SORT RECOMP_GM_FILES)
set(RECOMP_GM_INC "")
set(RECOMP_GM_TABLE "")
set(i 0)
foreach(f ${RECOMP_GM_FILES})
    file(RELATIVE_PATH rel ${CMAKE_SOURCE_DIR}/data/graphic_mods ${f})
    # (a C string: the names have spaces and apostrophes, no quotes or backslashes)
    string(REPLACE "\\" "\\\\" rel "${rel}")
    string(REPLACE "\"" "\\\"" rel "${rel}")
    file(READ ${f} hex HEX)
    string(LENGTH "${hex}" n)
    math(EXPR size "${n} / 2")
    # every byte as 0xNN, and a line break every 32 bytes
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(REGEX REPLACE "((0x..,){32})" "\\1\n" bytes "${bytes}")
    string(APPEND RECOMP_GM_INC "static const unsigned char kGMFile${i}[] = {\n${bytes}0 };\n")
    string(APPEND RECOMP_GM_TABLE "    { \"${rel}\", kGMFile${i}, ${size} },\n")
    math(EXPR i "${i} + 1")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/gx/graphic_mods.inc
     CONTENT "// made by cmake/graphic_mods.cmake from data/graphic_mods\n${RECOMP_GM_INC}\nstatic const BuiltInModFile kBuiltInModFiles[] = {\n${RECOMP_GM_TABLE}};\n"
     @ONLY)
