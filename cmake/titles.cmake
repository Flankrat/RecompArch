# SPDX-License-Identifier: GPL-3.0-or-later
# GameTDB's game titles (data/titles/wiitdb-<language>.txt, as Dolphin ships them in Data/Sys),
# built into the program: titles.inc holds each file's text as a raw string, for
# runtime/install/title_db.cpp ({ "en", text }, ...). Made at configure time, and again when a
# file changes; written through configure_file so an unchanged file doesn't rebuild.
file(GLOB RECOMP_TITLE_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/data/titles/wiitdb-*.txt)
list(SORT RECOMP_TITLE_FILES)
set(RECOMP_TITLES_INC "// made by cmake/titles.cmake from data/titles\n")
set(RECOMP_TITLES_TABLE "")
set(i 0)
foreach(f ${RECOMP_TITLE_FILES})
    get_filename_component(name ${f} NAME_WE)
    string(REPLACE "wiitdb-" "" lang "${name}")
    file(READ ${f} text)
    # (a raw string: the titles have quotes and backslashes; none has the delimiter)
    string(APPEND RECOMP_TITLES_INC "static const char kTitles${i}[] = R\"TDB(${text})TDB\";\n")
    string(APPEND RECOMP_TITLES_TABLE "    { \"${lang}\", kTitles${i} },\n")
    math(EXPR i "${i} + 1")
endforeach()
string(APPEND RECOMP_TITLES_INC "\nstatic const BuiltInTitles kBuiltInTitles[] = {\n${RECOMP_TITLES_TABLE}};\n")
file(WRITE ${CMAKE_BINARY_DIR}/install/titles.inc.tmp "${RECOMP_TITLES_INC}")
configure_file(${CMAKE_BINARY_DIR}/install/titles.inc.tmp ${CMAKE_BINARY_DIR}/install/titles.inc COPYONLY)
