# SPDX-License-Identifier: GPL-3.0-or-later
# Writes VERSION_OUT, the build's version string: RECOMP_VERSION from the environment (whoever
# packages a release puts the tag there, e.g. v0.1.5), otherwise git describe, otherwise "dev".
# Called on every build, but the file is only rewritten when its content changes.
if(NOT "$ENV{RECOMP_VERSION}" STREQUAL "")
    set(version "$ENV{RECOMP_VERSION}")
else()
    execute_process(COMMAND git describe --tags --always --dirty
                    WORKING_DIRECTORY ${SOURCE_DIR}
                    OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE describe_result ERROR_QUIET)
    if(NOT describe_result EQUAL 0 OR version STREQUAL "")
        set(version "dev")
    endif()
endif()

# the commit it was built from (the updater tells a rebuilt release of the same version by it;
# empty without git)
execute_process(COMMAND git rev-parse HEAD
                WORKING_DIRECTORY ${SOURCE_DIR}
                OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE result ERROR_QUIET)
if(NOT result EQUAL 0)
    set(commit "")
endif()
set(text "// written by tools/version.cmake on every build: changes here are lost\n")
string(APPEND text "#include \"version.h\"\n")
string(APPEND text "const char g_version[] = \"${version}\";\n")
string(APPEND text "const char g_versionCommit[] = \"${commit}\";\n")
set(old "")
if(EXISTS ${VERSION_OUT})
    file(READ ${VERSION_OUT} old)
endif()
if(NOT old STREQUAL text)
    file(WRITE ${VERSION_OUT} "${text}")
endif()
