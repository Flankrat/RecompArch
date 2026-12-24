# SPDX-License-Identifier: GPL-3.0-or-later
# The made-up console's library: what a console's own .cmake file has to do (cmake/library_consoles.cmake)
add_library(recomparch_madeup SHARED ${CMAKE_SOURCE_DIR}/tools/library_console_test/madeup_family.cpp)
target_include_directories(recomparch_madeup PRIVATE ${CMAKE_SOURCE_DIR}/runtime)
target_link_libraries(recomparch_madeup PRIVATE ${CMAKE_DL_LIBS})
if(MSVC_FRONTEND)
    target_compile_options(recomparch_madeup PRIVATE /EHsc /utf-8 /std:c++latest)
    target_link_libraries(recomparch_madeup PRIVATE user32)
else()
    target_link_options(recomparch_madeup PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
set_target_properties(recomparch_madeup PROPERTIES CXX_VISIBILITY_PRESET hidden RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR}
    LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
