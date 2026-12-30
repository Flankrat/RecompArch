# SPDX-License-Identifier: GPL-3.0-or-later
# RECOMP_SHORT_PATHS=ON (what the packaging scripts build with): the programs don't hold the folders they were built in. A failed check
# names its source file (__FILE__), a Windows program names its .pdb, a Linux one the folders its libraries were linked from:
# with the whole path that says whose computer it was and is no use to anybody else.
#   __FILE__   the source folder becomes "RecompArch", the builder's own folder "home"
#   the .pdb   its name alone. Crash reports find the debug file by the ID in it, which stays (runtime/platform/modules.h)
#   Linux      only $ORIGIN is searched for libraries, as the package needs it
# The source folder a development build finds its scripts in isn't in a packaged program (cmake/app_info.h.in): that one has its kit.
# Debug information keeps the whole paths: it isn't in a package. Off for development: tools there find the .pdb by its path.
# tools/check_packages.py looks for such folders in the finished packages.
option(RECOMP_SHORT_PATHS "Leave the build's folders out of the programs (for packages)" OFF)
set(RECOMP_PATH_FLAGS "")   # the same for what is built by a build of its own (vkd3d-shader, cmake/cores.cmake), as clang and gcc take it
set(RECOMP_SOURCE_DIR_NAME "${CMAKE_SOURCE_DIR}")   # what the program knows of it (app_info.h.in)
if(RECOMP_SHORT_PATHS)
    set(RECOMP_SOURCE_DIR_NAME "(packaged)")
    if(CMAKE_HOST_WIN32)
        file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _home)
    else()
        set(_home "$ENV{HOME}")
    endif()
    # (either order gives a path without the name, so it doesn't matter which one the compiler takes when both fit)
    set(_maps "${CMAKE_SOURCE_DIR}=RecompArch")
    string(LENGTH "${_home}" _length)
    if(_length GREATER 3)
        list(APPEND _maps "${_home}=home")
    endif()
    foreach(_map IN LISTS _maps)
        if(MSVC)   # (clang-cl)
            add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/clang:-fmacro-prefix-map=${_map}>")
        else()
            add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${_map}>")
        endif()
        string(APPEND RECOMP_PATH_FLAGS " -fmacro-prefix-map=${_map}")
    endforeach()
    if("${_maps}" MATCHES " ")
        message(WARNING "RECOMP_SHORT_PATHS: a folder with a space in its name: vkd3d-shader and the Xbox cores keep their paths")
        set(RECOMP_PATH_FLAGS "")
    endif()
    if(MSVC)
        add_link_options("LINKER:/PDBALTPATH:%_PDB%")
    elseif(NOT APPLE)
        set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
    endif()
endif()
