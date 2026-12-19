# SPDX-License-Identifier: GPL-3.0-or-later
# Dolphin's post-processing shaders (data/shaders/postprocess/*.glsl), built into the program:
# postprocess_shaders.inc holds each one's name and text as bytes, for runtime/gx/postprocess.cpp
# ({ "name", bytes, size }, ...). Made at configure time, and again when a shader changes.
# (and Dolphin's stereoscopic 3D ones in Anaglyph/ and Passive/, named "Anaglyph/dubois" ...)
file(GLOB RECOMP_PP_SHADERS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/data/shaders/postprocess/*.glsl
     ${CMAKE_SOURCE_DIR}/data/shaders/postprocess/Anaglyph/*.glsl ${CMAKE_SOURCE_DIR}/data/shaders/postprocess/Passive/*.glsl)
list(SORT RECOMP_PP_SHADERS)
set(RECOMP_PP_INC "")
set(RECOMP_PP_TABLE "")
set(i 0)
foreach(f ${RECOMP_PP_SHADERS})
    file(RELATIVE_PATH name ${CMAKE_SOURCE_DIR}/data/shaders/postprocess ${f})
    string(REGEX REPLACE "\\.glsl$" "" name "${name}")
    file(READ ${f} hex HEX)
    string(LENGTH "${hex}" n)
    math(EXPR size "${n} / 2")
    # every byte as 0xNN, and a line break every 32 bytes
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(REGEX REPLACE "((0x..,){32})" "\\1\n" bytes "${bytes}")
    string(APPEND RECOMP_PP_INC "static const unsigned char kPPShader${i}[] = {\n${bytes}0 };\n")
    string(APPEND RECOMP_PP_TABLE "    { \"${name}\", kPPShader${i}, ${size} },\n")
    math(EXPR i "${i} + 1")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/gx/postprocess_shaders.inc
     CONTENT "// made by cmake/postprocess_shaders.cmake from data/shaders/postprocess\n${RECOMP_PP_INC}\nstatic const BuiltInShader kBuiltInShaders[] = {\n${RECOMP_PP_TABLE}};\n"
     @ONLY)
