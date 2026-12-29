# SPDX-License-Identifier: GPL-3.0-or-later
# The PSP family's base: PPSSPP's parts as one library (recomp_psp_base), and a player without a window
# for tests (psp_play). Built with the program (cmake/psp.cmake), or on its own:
#   python tools/psp/fetch_ppsspp.py
#   cmake -S families/psp -B build/psp -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
# Which parts of PPSSPP are used, and why the others aren't: tools/psp/ppsspp_cuts.py.
cmake_minimum_required(VERSION 3.20)
project(recomp_psp C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(PSP_TOOL ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/psp)
if(NOT PPSSPP_DIR)
    execute_process(COMMAND ${Python3_EXECUTABLE} ${PSP_TOOL}/fetch_ppsspp.py --print-dir OUTPUT_VARIABLE PPSSPP_DIR
        OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
endif()
file(TO_CMAKE_PATH "${PPSSPP_DIR}" PPSSPP_DIR)
if(NOT EXISTS ${PPSSPP_DIR}/.recomparch-source)
    message(FATAL_ERROR "The PSP family needs PPSSPP's source, which isn't fetched (${PPSSPP_DIR}). Fetch it once:\n"
        "  python tools/psp/fetch_ppsspp.py")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PSP_TOOL}/ppsspp_cuts.py ${PSP_TOOL}/fetch_ppsspp.py)

# ---- PPSSPP's own files
file(GLOB_RECURSE PSP_SOURCES ${PPSSPP_DIR}/Common/*.cpp ${PPSSPP_DIR}/Core/*.cpp ${PPSSPP_DIR}/GPU/*.cpp)
set(PSP_NOT
    # code made while playing for other processors; tools for people who take games apart
    Core/MIPS/ARM/ Core/MIPS/ARM64/ Core/MIPS/RiscV/ Core/MIPS/LoongArch64/ Core/MIPS/MIPSAsm
    # (sine, roots and so on from the PC's C library: vector_math.cpp instead)
    Core/MIPS/MIPSVFPUFallbacks
    Core/Debugger/WebSocket
    Common/File/VFS/SevenZip "Common/(ArmEmitter|Arm64Emitter|LoongArch|RiscV|MipsEmitter|ArmCPU|FakeCPU|GhidraClient|DbgNew|Battery|LogReporting)"
    # other renderers, PPSSPP's own user interface and headsets (families/psp/gpu_choice.cpp takes GPU.cpp's place)
    "GPU/(GLES|Vulkan|D3D11|Metal)/" "GPU/GPU[.]cpp" "Common/GPU/(Vulkan|OpenGL|D3D11|D3D9|Metal)/" "Common/GPU/Shader(Translation)?[.]cpp" Common/Render/AtlasGen Core/FileSystems/CSOCompress
    "Common/(VR|UI|Audio)/" Common/Render/Text/draw_text_
    # network, films, camera, reports to PPSSPP's server, recording
    "Common/Net/[^U]" "Core/HLE/(AdhocTransport|proAdhoc|sceNet|SocketManager|NetInet|sceNp)" "Core/Util/(PortManager|GameDB|GameManager)"
    "Core/HW/Camera" "Core/(WaveFile|AVIDump|Reporting|WebServer)"
    # other systems
    "Common/MemArena(Android|Darwin|Horizon)" Common/MemoryUtilHorizon Common/File/AndroidStorage)
if(NOT WIN32)
    list(APPEND PSP_NOT Common/MemArenaWin32 Common/OSVersion)
else()
    list(APPEND PSP_NOT Common/MemArenaPosix)
endif()
foreach(pattern ${PSP_NOT})
    list(FILTER PSP_SOURCES EXCLUDE REGEX "^${PPSSPP_DIR}/${pattern}")
endforeach()

# ---- the libraries it brings along (licences: LGPL-2.1+ at3_standalone; Apache-2.0 basis_universal, jpge,
# cpu_features; zlib licence libpng, zlib; the rest BSD, MIT or public domain; GPL xbrz)
file(GLOB PSP_LIBRARIES
    ${PPSSPP_DIR}/ext/xxhash.c ${PPSSPP_DIR}/ext/at3_standalone/*.cpp ${PPSSPP_DIR}/ext/basis_universal/*.cpp ${PPSSPP_DIR}/ext/cityhash/*.cpp
    ${PPSSPP_DIR}/ext/gason/*.cpp ${PPSSPP_DIR}/ext/jpge/*.cpp ${PPSSPP_DIR}/ext/libpng17/*.c ${PPSSPP_DIR}/ext/libzip/*.c
    ${PPSSPP_DIR}/ext/minimp3/minimp3.cpp ${PPSSPP_DIR}/ext/sfmt19937/*.c ${PPSSPP_DIR}/ext/sha1/*.cpp ${PPSSPP_DIR}/ext/snappy/snappy*.cpp
    ${PPSSPP_DIR}/ext/udis86/*.c ${PPSSPP_DIR}/ext/xbrz/*.cpp ${PPSSPP_DIR}/ext/zlib/*.c
    ${PPSSPP_DIR}/ext/libchdr/src/libchdr_*.c ${PPSSPP_DIR}/ext/libchdr/deps/lzma-*/src/*.c
    ${PPSSPP_DIR}/ext/zstd/lib/common/*.c ${PPSSPP_DIR}/ext/zstd/lib/compress/*.c ${PPSSPP_DIR}/ext/zstd/lib/decompress/*.c)
list(FILTER PSP_LIBRARIES EXCLUDE REGEX "test|example|_uwp|snappy_unittest")
file(GLOB PSP_CPU_FEATURES ${PPSSPP_DIR}/ext/cpu_features/src/*.c)
list(APPEND PSP_LIBRARIES ${PSP_CPU_FEATURES})
# (compressed discs: libchdr brings its own LZMA, used without threads)
file(GLOB PSP_LZMA_DIR ${PPSSPP_DIR}/ext/libchdr/deps/lzma-*/include)
file(GLOB PSP_LZMA_USERS ${PPSSPP_DIR}/ext/libchdr/src/*.c ${PPSSPP_DIR}/ext/libchdr/deps/lzma-*/src/*.c)
set_source_files_properties(${PSP_LZMA_USERS} PROPERTIES INCLUDE_DIRECTORIES ${PSP_LZMA_DIR} COMPILE_DEFINITIONS Z7_ST)
if(WIN32)
    list(FILTER PSP_LIBRARIES EXCLUDE REGEX "zip_(mkstempm|random_unix|source_file_stdio_named|source_file_stdio)[.]c$|filesystem[.]c$|hwcaps[a-z_]*[.]c$")
else()
    list(FILTER PSP_LIBRARIES EXCLUDE REGEX "win32")
endif()

add_library(recomp_psp_base STATIC ${PSP_SOURCES} ${PSP_LIBRARIES} absent.cpp gpu_choice.cpp psp_base.cpp save_files.cpp open_files.cpp game_folder.cpp compiled.cpp
    vector_math.cpp ../../runtime/psp/vfpu_math.cpp audiocodec.cpp audiocodec_hle.cpp)
# sceAudiocodec's AAC frames (our audiocodec.cpp) need a decoder this family doesn't carry: with this option the system's
# libavcodec (FFmpeg, LGPL) is used if found. Off by default, so packages don't change; AAC is then refused politely.
option(RECOMP_PSP_SYSTEM_AAC "sceAudiocodec: decode AAC with the system's libavcodec" OFF)
if(RECOMP_PSP_SYSTEM_AAC)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PSP_LIBAVCODEC REQUIRED IMPORTED_TARGET libavcodec libavutil)
    set_source_files_properties(audiocodec.cpp PROPERTIES COMPILE_DEFINITIONS RECOMP_PSP_SYSTEM_AAC)
    target_link_libraries(recomp_psp_base PUBLIC PkgConfig::PSP_LIBAVCODEC)
endif()
# (float_unit.h is included by PPSSPP's interpreter, and through it runtime/psp/fpu_ops.h)
set_source_files_properties(vector_math.cpp compiled.cpp psp_base.cpp open_files.cpp save_files.cpp ../../runtime/psp/vfpu_math.cpp ${PPSSPP_DIR}/Core/MIPS/Interpreter.cpp
    PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime)
# (first our stand-ins, so that they are found before PPSSPP's folders)
target_include_directories(recomp_psp_base PRIVATE absent absent/Core/HLE ${PPSSPP_DIR} ${PPSSPP_DIR}/Common ${PPSSPP_DIR}/ext ${PPSSPP_DIR}/ext/native
    ${PPSSPP_DIR}/ext/zstd/lib ${PPSSPP_DIR}/ext/snappy ${PPSSPP_DIR}/ext/xbrz ${PPSSPP_DIR}/ext/udis86 ${PPSSPP_DIR}/ext/libchdr/include
    ${PPSSPP_DIR}/ext/zlib ${PPSSPP_DIR}/ext/libzip ${PPSSPP_DIR}/ext/libpng17 ${PPSSPP_DIR}/ext/rapidjson/include
    ${PPSSPP_DIR}/ext/cpu_features/include ${PPSSPP_DIR}/ext/cpu_features/include/internal)
target_include_directories(recomp_psp_base PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(recomp_psp_base PRIVATE NDEBUG NO_FFMPEG __STDC_CONSTANT_MACROS _LARGEFILE64_SOURCE _FILE_OFFSET_BITS=64
    STACK_LINE_READER_BUFFER_SIZE=1024 ZSTD_DISABLE_ASM ZIP_STATIC)
if(WIN32)
    target_compile_definitions(recomp_psp_base PRIVATE _WIN32_WINNT=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
        _CRT_NONSTDC_NO_DEPRECATE _CRT_SECURE_NO_DEPRECATE)
    target_link_libraries(recomp_psp_base PUBLIC ws2_32 winmm shell32 user32 advapi32 ole32 shlwapi bcrypt)
else()
    target_compile_definitions(recomp_psp_base PRIVATE HAVE_STRONG_GETAUXVAL HAVE_DLFCN_H)
    find_package(Threads REQUIRED)
    target_link_libraries(recomp_psp_base PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()
# (warnings in somebody else's code aren't ours to fix)
target_compile_options(recomp_psp_base PRIVATE -w -fno-strict-aliasing)
if(WIN32)
    # (libzip's C files count on Visual C++ being lenient with pointers to functions, and on its stdlib.h)
    target_compile_options(recomp_psp_base PRIVATE "$<$<COMPILE_LANGUAGE:C>:-Wno-incompatible-function-pointer-types;-FIstdlib.h>")
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_compile_options(recomp_psp_base PRIVATE -msse4.1)
endif()

# ---- encrypted saves with the player's key file (save_keys.h): RecompArch's own copy of PPSSPP's save cipher with every
# key removed (runtime/install/psp_save_crypt.h, cmake/psp_decrypt.cmake). Its own library, so that none of PPSSPP's
# include folders above can shadow the headers of that copy. With RECOMP_PLAYER_KEYS=OFF the glue is built without it
# and saves stay plain.
if(NOT DEFINED RECOMP_PLAYER_KEYS)
    option(RECOMP_PLAYER_KEYS "Read encrypted games and saves with key files the player supplies" ON)
endif()
set(PSP_RA ${CMAKE_CURRENT_SOURCE_DIR}/../..)
if(WIN32)
    set(PSP_SHA1 ${PSP_RA}/runtime/platform/win32/sha1.cpp)
else()
    set(PSP_SHA1 ${PSP_RA}/runtime/platform/linux/sha1.cpp)
endif()
add_library(recomp_psp_savekeys STATIC save_keys.cpp ${PSP_RA}/runtime/install/psp_save_crypt.cpp
    ${PSP_RA}/runtime/install/psp_plain.cpp ${PSP_RA}/runtime/install/player_key_named.cpp
    ${PSP_RA}/runtime/install/player_key.cpp)
target_include_directories(recomp_psp_savekeys PRIVATE ${PSP_RA}/runtime/install ${PSP_RA}/runtime)
if(RECOMP_PLAYER_KEYS)
    include(${PSP_RA}/cmake/psp_decrypt.cmake)
    # (the main CMakeLists.txt may have made it already, for programs; it goes into a library here)
    set_target_properties(recomp_psp_decrypt PROPERTIES POSITION_INDEPENDENT_CODE ON)
    # (the decryption's SHA-1 goes to the program's own, runtime/platform: its own library, linked after it)
    add_library(recomp_psp_sha1 STATIC ${PSP_SHA1})
    target_include_directories(recomp_psp_sha1 PRIVATE ${PSP_RA}/runtime)
    target_link_libraries(recomp_psp_savekeys PRIVATE recomp_psp_decrypt recomp_psp_sha1)
else()
    target_compile_definitions(recomp_psp_savekeys PRIVATE RECOMP_PLAYER_KEYS=0)
endif()
if(WIN32)
    target_compile_definitions(recomp_psp_savekeys PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomp_psp_savekeys PRIVATE bcrypt)
    if(TARGET recomp_psp_sha1)
        target_compile_definitions(recomp_psp_sha1 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomp_psp_sha1 PRIVATE bcrypt)
    endif()
endif()
target_link_libraries(recomp_psp_base PUBLIC recomp_psp_savekeys)

add_executable(psp_play psp_play.c)
target_link_libraries(psp_play PRIVATE recomp_psp_base)
set_target_properties(psp_play PROPERTIES LINKER_LANGUAGE CXX)

# The console family's library (runtime/family/family.h): psp_family.cpp behind the kit the small consoles share
set(PSP_RUNTIME ${CMAKE_CURRENT_SOURCE_DIR}/../../runtime)
add_library(recomparch_psp SHARED psp_family.cpp ${PSP_RUNTIME}/retro/retro_family.cpp ${PSP_RUNTIME}/retro/retro_code.c)
target_include_directories(recomparch_psp PRIVATE ${PSP_RUNTIME})
target_link_libraries(recomparch_psp PRIVATE recomp_psp_base)
set_target_properties(recomparch_psp PROPERTIES CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(WIN32)
    target_compile_definitions(recomparch_psp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
    # (its own C++ library built in, and no symbol but ra_family_get: two libraries never meet)
    target_link_options(recomparch_psp PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
# (the family through a made-up host, for tests)
add_executable(psp_family_play family_play.cpp)
target_include_directories(psp_family_play PRIVATE ${PSP_RUNTIME})
if(NOT WIN32)
    target_link_libraries(psp_family_play PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
if(RECOMP_OUT_DIR)      # (as a part of the program: the library lies beside it, with what it reads and PPSSPP's licence)
    set_target_properties(recomparch_psp PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
    add_custom_command(TARGET recomparch_psp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/console_files/psp ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PPSSPP_DIR}/assets/compat.ini ${RECOMP_OUT_DIR}/console_files/psp/compat.ini
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PPSSPP_DIR}/LICENSE.TXT ${RECOMP_OUT_DIR}/licenses/PPSSPP.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PSP_RA}/data/licenses/PPSSPP-SOURCE.txt ${RECOMP_OUT_DIR}/licenses/PPSSPP-SOURCE.txt
        # (the LGPL's text, for the ATRAC decoders; the same file as the other consoles')
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PSP_RA}/runtime/nds/melonds/blip-buf/license.txt ${RECOMP_OUT_DIR}/licenses/blip_buf-LICENSE.txt
        COMMAND ${Python3_EXECUTABLE} ${PSP_TOOL}/licences.py ${PPSSPP_DIR} ${RECOMP_OUT_DIR}/licenses/PPSSPP-libraries.txt VERBATIM)
endif()

# ATRAC music: PPSSPP's file parser and decoders on our own test files (tools/psp/atrac_compare.sh)
add_executable(psp_atrac_test atrac_test.cpp)
target_include_directories(psp_atrac_test PRIVATE absent absent/Core/HLE ${PPSSPP_DIR} ${PPSSPP_DIR}/Common ${PPSSPP_DIR}/ext)
target_link_libraries(psp_atrac_test PRIVATE recomp_psp_base)

# sceAudiocodec (our clean-room unit A) with a pretend console memory (tools/psp/audiocodec_check.sh)
add_executable(psp_audiocodec_test audiocodec_test.cpp)
target_include_directories(psp_audiocodec_test PRIVATE absent absent/Core/HLE ${PPSSPP_DIR} ${PPSSPP_DIR}/Common ${PPSSPP_DIR}/ext)
target_link_libraries(psp_audiocodec_test PRIVATE recomp_psp_base)

# The ATRAC bit rate (our own, atrac_bitrate.h): every frame size against a second calculation; FFmpeg comparison in
# tools/psp/atrac_bitrate_check.sh. Needs nothing of PPSSPP.
add_executable(psp_atrac_bitrate_test atrac_bitrate_test.cpp)
