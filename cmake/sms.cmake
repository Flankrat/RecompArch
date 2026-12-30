# SPDX-License-Identifier: GPL-3.0-or-later
# The Master System, the Game Gear and the SG-1000 as console families, each a library beside the program (cmake/library_consoles.cmake
# names this file for all three): recomparch_sms, recomparch_gg and recomparch_sg. MesenCE's picture chip, sound chip, memory map and
# cartridge boards with RecompArch's Z80 (see runtime/retro_mesen/sms_machine.h). MesenCE's files aren't in this repository:
# cmake/mesen_fetch.cmake fetches the ones below, each with the checksum it had when it was looked through (lane sega8, Dec 28 2026: the
# list is what clang's dependency files name).
# Not among them, on purpose: MesenCE's processor and debugger, SmsConsole.cpp and SmsControlManager.cpp (ours: sms_rest.h), the start-up
# program's part, FirmwareHelper, and SmsFmAudio with its emu2413, which holds a table of sounds out of the chip.
#
# Everything a library needs is built into it and hidden, its own copies of runtime/retro and MesenCE's helpers too: so its
# classes with MesenCE's names never meet those of the consoles inside the program.
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/mesen_fetch.cmake)
mesen_fetch(mesen_sms_cpp
    89c8093617adfcf9616c7ebe6d67c00a3cecf4455df97178ecca51d17fd46924  Core/Debugger/AddressInfo.h
    3b2977db6717dfed765cd2fb964c38afccde1c7cd5789d5b3179236ba32c14d0  Core/SMS/Carts/SmsCart.cpp
    ffa05cd24f2c239918b8fd88e8362fdce1aeb71965972e8f861b1a7d201c65b5  Core/SMS/Carts/SmsCart.h
    d2ecf30c32333871b60c9380b3eb8d9323fd569b6fcc9d8050dd6f37cc4291f2  Core/SMS/Carts/SmsCodemasterCart.h
    cf362fecdb67a5626af9238aca5ef7d52318249eed5e8148c8f2bea0cb870f56  Core/SMS/Carts/SmsKoreanCart.h
    abd0543462a5f6364c15065805fac3d2cf65403f64e49d19ca7a7b7bcab2a723  Core/SMS/Carts/SmsMsxCart.h
    1cecf27e6658fae759fdb8bf48ce7150a77362535d251aad0fb966f6ed1e3a10  Core/SMS/Carts/SmsNemesisCart.h
    746715bb241ab143f19cee39cc5f1fcd81a2da645523b304540a36364cf86efc  Core/SMS/Carts/SmsSegaCart.h
    36193b276fe16b11c07a5ec34e75d9702f840b281545b472aecc6f52377ea584  Core/SMS/SmsMemoryManager.cpp
    ae7226e78b7770da961b87366577c95cf49608963cebfdaf4ffbefc30f00faf2  Core/SMS/SmsMemoryManager.h
    7a517ab471f15010afcb374f9b9e706868ba2f26c6a2ab923d441fa35b508210  Core/SMS/SmsPsg.cpp
    74e649fa1e3d30c24594f54fa0fff7d9fab4c8050934342a3efb1736e775e6cf  Core/SMS/SmsPsg.h
    703d68edcb0d25e54cc2feefb398479728df1d65401045ee96a3ecc204a5a22d  Core/SMS/SmsTypes.h
    71a23bc0f3804d2ad4f7ffc525eaf89c3a494224260138c667e4d21f6ab09d87  Core/SMS/SmsVdp.cpp
    322043bf6d884725a2f643dccd796585d9d1e73a882a317c1273f4a4f74f56c2  Core/SMS/SmsVdp.h
    580e3340550f2f239206a437b12220145feb5630752799aafe0ba44d93dfa666  Core/Shared/BaseState.h
    926827dfbdc5b6e5fb2b6bf7a490c85be7f119a9696483ab90b47a1623e8a2b4  Core/Shared/ColorUtilities.h
    7fbda3f95537e4d2af590121e7830a67f9f19237a5f62bcf293200bca049bd41  Core/Shared/ControlDeviceState.h
    2bfd330c33354c4e1b5b2206bb3fbc8c0617b5e8c9ec63c47daddce276e1a005  Core/Shared/CpuType.h
    5ad6a676ed0a5a882a7aff9044fcc8155a1a725e3cb813436a798e6f7a1c1a8a  Core/Shared/EventType.h
    bc83397293b3f353223a56b92f70db17fb17cbfcc12a8c9e42d3e6a0de89547d  Core/Shared/MemoryOperationType.h
    2adeb7c0bc6cf98d01605df2379859fe9d46228a11b318c8da139247493cc6a3  Core/Shared/MemoryType.h
    6ff4f9235737495009e6a4883dec7bb1bf717c6fdb47acddd313f70720c56c68  Core/Shared/RenderedFrame.h
    30d691d7f106cf3672d8d2fbe8684e3fc7f203a3d839819d18d47881edc3059e  Core/Shared/SettingTypes.h
    0153c46ba38901c5ee80e5fb3ebc82e8d32d6ef346a81d8615567a08fc7a86e0  Core/pch.h
    e3c1fdd5afb91428c917bb45d8a4182c4a2ce931fccc144fe11e19a5972994bd  Utilities/Audio/blip_buf.cpp
    0dbfcc11fc9366b87022329ca2980d1557c2548dc2a0260f9cb16fda47734600  Utilities/Audio/blip_buf.h
    823ccc8a4ffee3ebb5fa12d73707a5c2281cf4b5203ffef48b7d4221b475e5d6  Utilities/HexUtilities.cpp
    2bef2cc4ce3161ee184c005b1e2a1f1cc5fad5307611e198e7f189caa858022f  Utilities/HexUtilities.h
    f7ff2bdc8a03ec4a8d7cdfd45e4a892b015229ee11e593288312f339f705c4cf  Utilities/ISerializable.h
    725235c80953130da2977ebef8bd0a49be5944d09328b17900638caa03daec1e  Utilities/Serializer.cpp
    9e882570998c0c8229edf3a0fe4de1d966384d841355f7ae5f78d9060a384c82  Utilities/Serializer.h
    8afa77cc8e1ecce7c50bf59be9b60abe824c8c321007c9dd17822e6c07bc0b38  Utilities/SimpleLock.h
    bbb78d9d0de7c462728a758ac50c1a1c9885473e47f71d78d29797263f8a7dac  Utilities/StringUtilities.h
    e64e69b9607edf99570b05cf17d48b65ffd506ddb5dc91d4e29c871d8685d096  Utilities/UTF8Util.cpp
    f50818d280dcee67656684052b6bac6882f2e8a7b7846966c7f13102d15ac7aa  Utilities/UTF8Util.h
    5cdf8a51c230800b639bbd3f12c6bfbccaa893e0a27d8cb7238b4e058b854901  Utilities/magic_enum.hpp
    66c28caa8ba67827b8618039f21841b2317d4d5804c1c7ecff38b0c773a29872  Utilities/miniz.cpp
    7d6323ced968b206cc4b0fb024a9bb58d139af398728cabdd085a26f8c0b6cec  Utilities/miniz.h
    ec7fb5d581b4cf5541b2a15f40092a78243c5d90fa318f8cddf5adf794655482  Utilities/pch.h
    bcee684e5b2180e385ed164774225d59c0d5c4525dd193846ffbdf1f292cee7d  Utilities/safe_ptr.h
)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(SMS_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(SMS_OURS ${SMS_ROOT}/runtime/retro_mesen)
set(SMS_GEN ${CMAKE_BINARY_DIR}/sms)
file(MAKE_DIRECTORY ${SMS_GEN})

# SmsVdp.cpp is used with two changes, in a copy; the fetched one stays as it is:
# - the patch in runtime/retro_mesen/patches_sms, which says why;
# - the 32 colours that the console's start-up program leaves behind aren't filled in: the console starts with a black picture. (Its
#   registers' values, which some games rely on, stay.) Done here, since a patch would hold those colours.
set(sms_patch ${SMS_OURS}/patches_sms/0001-sprite-lists-end-at-64.patch)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${sms_patch})
file(SHA256 ${sms_patch} sms_key)
string(SUBSTRING ${sms_key} 0 10 sms_key)
set(SMS_CHANGED ${MESEN_DIR}/sms-changed-${sms_key})
set(SMS_VDP ${SMS_CHANGED}/Core/SMS/SmsVdp.cpp)
if(NOT EXISTS ${SMS_CHANGED}/done)
    find_program(MESEN_GIT git)
    mark_as_advanced(MESEN_GIT)
    if(NOT MESEN_GIT)
        message(FATAL_ERROR "git is needed: it puts RecompArch's changes into a file of the Master System")
    endif()
    file(REMOVE_RECURSE ${SMS_CHANGED})
    file(COPY ${MESEN_DIR}/Core/SMS/SmsVdp.cpp DESTINATION ${SMS_CHANGED}/Core/SMS)
    # (GIT_CEILING_DIRECTORIES: the build folder usually lies in RecompArch's own repository, where git would take the paths from)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env --unset=GIT_DIR --unset=GIT_WORK_TREE --unset=GIT_INDEX_FILE GIT_CEILING_DIRECTORIES=${MESEN_DIR}
                            ${MESEN_GIT} -c core.autocrlf=false apply --whitespace=nowarn ${sms_patch}
                    WORKING_DIRECTORY ${SMS_CHANGED} RESULT_VARIABLE failed ERROR_VARIABLE why)
    if(failed)
        message(FATAL_ERROR "${sms_patch} doesn't fit MesenCE's file: ${why}")
    endif()
    file(READ ${SMS_VDP} sms_vdp)
    string(REGEX REPLACE "\tconstexpr uint8_t biosPalRam\\[0x20\\] = {[^}]*};[\r\n\t ]*memcpy\\(_paletteRam, biosPalRam, 0x20\\);" "" sms_vdp_own "${sms_vdp}")
    if(sms_vdp_own STREQUAL sms_vdp OR sms_vdp_own MATCHES "biosPalRam")
        message(FATAL_ERROR "MesenCE's SmsVdp.cpp isn't as it was when RecompArch's change to it was written")
    endif()
    file(WRITE ${SMS_VDP} "${sms_vdp_own}")
    file(TOUCH ${SMS_CHANGED}/done)
endif()
list(REMOVE_ITEM mesen_sms_cpp ${MESEN_DIR}/Core/SMS/SmsVdp.cpp)
list(APPEND mesen_sms_cpp ${SMS_VDP})
set_source_files_properties(${SMS_VDP} PROPERTIES COMPILE_OPTIONS "-w")

# These names lead to a file of ours: what the chips ask of the rest of MesenCE
set(mesen_sms_names ${MESEN_DIR}/ours_sms)
foreach(name SMS/SmsConsole.h SMS/SmsCpu.h SMS/SmsControlManager.h SMS/SmsFmAudio.h SMS/SmsBiosMapper.h Debugger/SmsVdpTools.h Shared/Emulator.h
        Shared/EmuSettings.h Shared/CheatManager.h Shared/NotificationManager.h Shared/RewindManager.h Shared/MessageManager.h
        Shared/BaseControlManager.h Shared/BatteryManager.h Shared/Audio/SoundMixer.h Shared/Video/VideoDecoder.h
        Utilities/RandomHelper.h Utilities/CRC32.h)
    file(CONFIGURE OUTPUT ${mesen_sms_names}/${name} CONTENT "#include \"sms_rest.h\"\n" @ONLY)
endforeach()

file(GLOB SMS_CPU_TOOLS CONFIGURE_DEPENDS ${SMS_ROOT}/tools/z80/*.py)
file(GLOB SMS_TOOLS CONFIGURE_DEPENDS ${SMS_ROOT}/tools/sms/*.py ${SMS_ROOT}/tools/sms_test/*.py)
add_custom_command(OUTPUT ${SMS_GEN}/z80_interp.inc
    COMMAND ${Python3_EXECUTABLE} ${SMS_ROOT}/tools/z80/gen_interp.py ${SMS_GEN}/z80_interp.inc
    DEPENDS ${SMS_CPU_TOOLS} VERBATIM)

function(recomp_sms_options target)
    target_include_directories(${target} PRIVATE ${SMS_GEN} ${SMS_OURS} ${SMS_ROOT}/runtime)
    if(MSVC)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> /utf-8)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endfunction()

# The console by itself (sms_machine.h)
add_library(retro_mesen_sms STATIC EXCLUDE_FROM_ALL ${SMS_OURS}/sms_machine.cpp ${mesen_sms_cpp} ${SMS_GEN}/z80_interp.inc)
target_include_directories(retro_mesen_sms PRIVATE ${mesen_sms_names} ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities)
recomp_sms_options(retro_mesen_sms)

# The three families: the same files, told which console they are
foreach(console sms gg sg)
    add_library(recomparch_${console} SHARED EXCLUDE_FROM_ALL ${SMS_OURS}/sms_family.cpp ${SMS_ROOT}/runtime/retro/retro_family.cpp
                ${SMS_ROOT}/runtime/retro/retro_code.c)
    recomp_sms_options(recomparch_${console})
    target_compile_definitions(recomparch_${console} PRIVATE SMS_FAMILY_${console})
    target_link_libraries(recomparch_${console} PRIVATE retro_mesen_sms ${CMAKE_DL_LIBS})
    if(LINUX)
        target_link_libraries(recomparch_${console} PRIVATE pthread)
        # (the C++ library's templates would be seen outside otherwise, whatever the compiler is told)
        file(CONFIGURE OUTPUT ${SMS_GEN}/exports.map CONTENT "{ global: ra_family_get; ra_family_build; ra_family_saves; local: *; };\n" @ONLY)
        target_link_options(recomparch_${console} PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--version-script=${SMS_GEN}/exports.map)
    endif()
    set_target_properties(recomparch_${console} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
endforeach()

# ---- tests (tools/sms_test)
# recomparch_sms_machine_test: the consoles with programs of our own, interpreted and recompiled.
# recomparch_sms_family_test: the families' libraries driven by a made-up hub, with a game's library made as the hub makes it.
if(WIN32 OR LINUX)
    set(SMS_TEST_LIBRARY ${SMS_GEN}/game_000.c ${SMS_GEN}/game_002.c ${SMS_GEN}/game_003.c ${SMS_GEN}/game_index.c)
    add_custom_command(OUTPUT ${SMS_GEN}/sms_test_programs.inc ${SMS_TEST_LIBRARY}
        COMMAND ${Python3_EXECUTABLE} ${SMS_ROOT}/tools/sms_test/make_tests.py ${SMS_GEN}
        DEPENDS ${SMS_CPU_TOOLS} ${SMS_TOOLS} ${SMS_ROOT}/tools/cpu8/blocks.py VERBATIM)
    add_custom_target(recomparch_sms_test_programs DEPENDS ${SMS_GEN}/sms_test_programs.inc) # made once, for both
    add_library(sms_family_test_game MODULE EXCLUDE_FROM_ALL ${SMS_ROOT}/tools/sms_test/family_library.c ${SMS_TEST_LIBRARY})
    add_executable(recomparch_sms_machine_test ${SMS_ROOT}/tools/sms_test/machine_main.cpp ${SMS_GEN}/sms_test_programs.inc)
    add_executable(recomparch_sms_family_test ${SMS_ROOT}/tools/sms_test/family_main.cpp ${SMS_GEN}/sms_test_programs.inc)
    # (the family once more, inside the test: only so can the test tell the writing of saves that the disk is full)
    target_sources(recomparch_sms_family_test PRIVATE ${SMS_OURS}/sms_family.cpp ${SMS_ROOT}/runtime/retro/retro_family.cpp ${SMS_ROOT}/runtime/retro/retro_code.c)
    target_compile_definitions(recomparch_sms_family_test PRIVATE SMS_FAMILY_sms)
    foreach(target sms_family_test_game recomparch_sms_machine_test recomparch_sms_family_test)
        recomp_sms_options(${target})
        add_dependencies(${target} recomparch_sms_test_programs)
    endforeach()
    target_link_libraries(recomparch_sms_machine_test PRIVATE retro_mesen_sms)
    target_link_libraries(recomparch_sms_family_test PRIVATE retro_mesen_sms)
    # (the libraries are opened while it runs, as the program does it; their folder is written into the test)
    add_dependencies(recomparch_sms_family_test recomparch_sms recomparch_gg recomparch_sg sms_family_test_game)
    target_compile_definitions(recomparch_sms_family_test PRIVATE SMS_TEST_FAMILY="$<TARGET_FILE:recomparch_sms>" GG_TEST_FAMILY="$<TARGET_FILE:recomparch_gg>"
                               SG_TEST_FAMILY="$<TARGET_FILE:recomparch_sg>" SMS_TEST_GAME="$<TARGET_FILE:sms_family_test_game>")
    if(LINUX)
        target_link_libraries(recomparch_sms_family_test PRIVATE pthread ${CMAKE_DL_LIBS})
    endif()
    set_target_properties(recomparch_sms_machine_test recomparch_sms_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
