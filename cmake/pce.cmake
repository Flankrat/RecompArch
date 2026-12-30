# SPDX-License-Identifier: GPL-3.0-or-later
# recomparch_pce: the TurboGrafx-16 / PC Engine (HuCards) and the SuperGrafx as a console family in a library beside the program
# (cmake/library_consoles.cmake): MesenCE's picture chips, sound, timer and memory map with RecompArch's HuC6280 (see
# runtime/retro_mesen/pce_machine.h). MesenCE's files aren't in this repository: cmake/mesen_fetch.cmake fetches the ones below, each
# with the checksum it had when it was looked through (lane pce, Dec 23 2026: the list is what clang's dependency files name).
# Dec 25: the CD unit's drive, sound chip, fader and the Arcade Card (Core/PCE/CdRom), with the sound's resampler.
# Not among them, on purpose: PceCdRom.cpp and CdReader.cpp (ours: pce_rest.h), music files, MesenCE's processor and its debugger, and FirmwareHelper.
#
# Everything the library needs is built into it and hidden, its own copies of runtime/retro and MesenCE's helpers too: so its
# classes with MesenCE's names never meet those of the consoles inside the program.
include(${CMAKE_CURRENT_LIST_DIR}/mesen_fetch.cmake)
mesen_fetch(mesen_pce_cpp
    89c8093617adfcf9616c7ebe6d67c00a3cecf4455df97178ecca51d17fd46924  Core/Debugger/AddressInfo.h
    ca88f651f2c8017186263271a57bdb2f12aac522af3b6a92ecc7dc7ae7ec4d51  Core/PCE/IPceMapper.h
    ab742bea005a43ce2aa9994c08881ea5fe2fce25fb2ac7007be1e115f94dfe03  Core/PCE/PceConstants.h
    ddaffd89ecff62f42dd27ec6b24a02d79ad52e14d56e278906c5c1d187eeca20  Core/PCE/PceMemoryManager.cpp
    24e9b97d58cc89ddeb85c0a522aa6b8d467ccc6d80e3b95a276fb5c2f7426a66  Core/PCE/PceMemoryManager.h
    b3ecf1d9f34f9c85a192805cca5de9992632174c24071b3e6b9821c5a34595f8  Core/PCE/PcePsg.cpp
    263f5d0c6dde41ed1cd9b7fd6557ade0a26bf3198315c5c85255a982821a49d9  Core/PCE/PcePsg.h
    7cafcb0a5b0cae321d94345d0c4c97f9a2b59cc45aaa02782af0cc055154e432  Core/PCE/PcePsgChannel.cpp
    8941322606e5b34e39698f152ffea81de2f214e9755bf92500630f05f5375a85  Core/PCE/PcePsgChannel.h
    821de9f569b25a11a178421c8afe873d368409ed73df7becfc112237efbd7018  Core/PCE/PceSf2RomMapper.cpp
    83bf2bd5a4067a3f292de26d4d3a8141576862cb9f3206f30bead4d17be7837a  Core/PCE/PceSf2RomMapper.h
    b9430c4f5f7ebd060a14ca9be87a7158ba4b3dd77a059b87ecd944a773ca7dcd  Core/PCE/PceTimer.cpp
    484a592abbf5a1bd193a98aa2adce7dd6c4087fe715f8eaf767a763817806231  Core/PCE/PceTimer.h
    f797397dfec21991a5905e930c8b3cf69eb4487cdf6e04bcb4bfbf72512ad843  Core/PCE/PceTypes.h
    176b34b9816c5e294b66f1ebf82a83a95100d56578e935ca715ca08d99e8875c  Core/PCE/PceVce.cpp
    5d1431d727e8b3f201514c8a7a7d95a10937a88a70d92405224b927dfd5a25d6  Core/PCE/PceVce.h
    b19dbf873d5d4e2c3abdb013065f90e3b54c5dc76a05722dc14a9f02f3b4d17e  Core/PCE/PceVdc.cpp
    c8fee09a3030f2622d7acbab02a2402f918d446634562f9062bd6380b0bcf1a8  Core/PCE/PceVdc.h
    c21fbd35b6f0b6fc846f042423cda17c724cd65b4b0d8d193c3d667ea931e63d  Core/PCE/PceVpc.cpp
    ebcca9bea022228ffd39255075c30866d97b4bbc2ca76851a26ebee12cac7bf5  Core/PCE/PceVpc.h
    0153c46ba38901c5ee80e5fb3ebc82e8d32d6ef346a81d8615567a08fc7a86e0  Core/pch.h
    580e3340550f2f239206a437b12220145feb5630752799aafe0ba44d93dfa666  Core/Shared/BaseState.h
    7fbda3f95537e4d2af590121e7830a67f9f19237a5f62bcf293200bca049bd41  Core/Shared/ControlDeviceState.h
    2bfd330c33354c4e1b5b2206bb3fbc8c0617b5e8c9ec63c47daddce276e1a005  Core/Shared/CpuType.h
    5ad6a676ed0a5a882a7aff9044fcc8155a1a725e3cb813436a798e6f7a1c1a8a  Core/Shared/EventType.h
    bc83397293b3f353223a56b92f70db17fb17cbfcc12a8c9e42d3e6a0de89547d  Core/Shared/MemoryOperationType.h
    2adeb7c0bc6cf98d01605df2379859fe9d46228a11b318c8da139247493cc6a3  Core/Shared/MemoryType.h
    6ff4f9235737495009e6a4883dec7bb1bf717c6fdb47acddd313f70720c56c68  Core/Shared/RenderedFrame.h
    30d691d7f106cf3672d8d2fbe8684e3fc7f203a3d839819d18d47881edc3059e  Core/Shared/SettingTypes.h
    e3c1fdd5afb91428c917bb45d8a4182c4a2ce931fccc144fe11e19a5972994bd  Utilities/Audio/blip_buf.cpp
    0dbfcc11fc9366b87022329ca2980d1557c2548dc2a0260f9cb16fda47734600  Utilities/Audio/blip_buf.h
    823ccc8a4ffee3ebb5fa12d73707a5c2281cf4b5203ffef48b7d4221b475e5d6  Utilities/HexUtilities.cpp
    2bef2cc4ce3161ee184c005b1e2a1f1cc5fad5307611e198e7f189caa858022f  Utilities/HexUtilities.h
    f7ff2bdc8a03ec4a8d7cdfd45e4a892b015229ee11e593288312f339f705c4cf  Utilities/ISerializable.h
    5cdf8a51c230800b639bbd3f12c6bfbccaa893e0a27d8cb7238b4e058b854901  Utilities/magic_enum.hpp
    66c28caa8ba67827b8618039f21841b2317d4d5804c1c7ecff38b0c773a29872  Utilities/miniz.cpp
    7d6323ced968b206cc4b0fb024a9bb58d139af398728cabdd085a26f8c0b6cec  Utilities/miniz.h
    ec7fb5d581b4cf5541b2a15f40092a78243c5d90fa318f8cddf5adf794655482  Utilities/pch.h
    bcee684e5b2180e385ed164774225d59c0d5c4525dd193846ffbdf1f292cee7d  Utilities/safe_ptr.h
    725235c80953130da2977ebef8bd0a49be5944d09328b17900638caa03daec1e  Utilities/Serializer.cpp
    9e882570998c0c8229edf3a0fe4de1d966384d841355f7ae5f78d9060a384c82  Utilities/Serializer.h
    8afa77cc8e1ecce7c50bf59be9b60abe824c8c321007c9dd17822e6c07bc0b38  Utilities/SimpleLock.h
    bbb78d9d0de7c462728a758ac50c1a1c9885473e47f71d78d29797263f8a7dac  Utilities/StringUtilities.h
    e64e69b9607edf99570b05cf17d48b65ffd506ddb5dc91d4e29c871d8685d096  Utilities/UTF8Util.cpp
    f50818d280dcee67656684052b6bac6882f2e8a7b7846966c7f13102d15ac7aa  Utilities/UTF8Util.h
    1580e1abbc00acffad83523ae5a8cb6c9968d7340a9c1c2442b6b849fd027bc0  Core/PCE/CdRom/PceAdpcm.cpp
    853ed2e905c612e9b60341184c916875995df393223b0f165afcc6c8f766e79c  Core/PCE/CdRom/PceAdpcm.h
    36aa0c199b445eeeedb9e8b22598dc882cbb2102c16b2f9f07305167f32336dc  Core/PCE/CdRom/PceArcadeCard.cpp
    bfa01e559df90e7b65524df2831d6c541801b4936673f9324e00a1536f4dfd0d  Core/PCE/CdRom/PceArcadeCard.h
    ad6690531138676b5a82e73ba9a73825b0fb8e1ba6ecec36119eebd253632431  Core/PCE/CdRom/PceAudioFader.cpp
    e05ab4c9139b6c049300643b5cee5ab63aa691223ed8dc4780147d01a74e8bab  Core/PCE/CdRom/PceAudioFader.h
    4a084fafce075e64609962cac620c5016210e57ecb33532c30cf79c9162cea97  Core/PCE/CdRom/PceCdAudioPlayer.cpp
    986e1c725c3e71c55a32c781b4df5bb21d85dcc1eed34e500e2ec38a6c33ee4f  Core/PCE/CdRom/PceCdAudioPlayer.h
    04490545fe3547808e075f52038c447c1ab1039101ebca75c9edde01a2cc39ad  Core/PCE/CdRom/PceCdSeekDelay.h
    030823448498a7da71a9a4970ae7d04f62fba3f1eb415bce06c954f016026c4e  Core/PCE/CdRom/PceScsiBus.cpp
    6d8ad908509d71fd052c71d821d33c4914535f045042a7d3a25de0ec3a3a4fb3  Core/PCE/CdRom/PceScsiBus.h
    38c45f435e6e09b9eae150d746bd30362f58fd7c94d77c399d588965462ce89e  Core/Shared/Interfaces/IAudioProvider.h
    6669ca5000fa757cc3bee4e21f1ec02103e6d853310bf268b1243952cd3e5943  Utilities/Audio/BiquadCascadeFilter.cpp
    169ec72230f5cf398db65bfb70b7dcf87f02be7d7b3048a6cb3f78336dd9eaf6  Utilities/Audio/BiquadCascadeFilter.h
    653840dc7cbc3ecd576561e29cafad46441bd7667c8a8797829a4ca0d4cc33c5  Utilities/Audio/BiquadFilter.cpp
    65dded47067189ba75c7ec664d4d0a71fe2284ecce1ba55a79bacc08cda2eb38  Utilities/Audio/BiquadFilter.h
    3b9437d5f79f2327b26f97831a967241221800ac40bc493649f6753b27ca1274  Utilities/Audio/HermiteResampler.cpp
    2cdfd891fbaaa2b5778d4be6c3ce653dfc340e08c5298ec0371abc345313c729  Utilities/Audio/HermiteResampler.h
)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(PCE_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(PCE_OURS ${PCE_ROOT}/runtime/retro_mesen)
set(PCE_GEN ${CMAKE_BINARY_DIR}/pce)
file(MAKE_DIRECTORY ${PCE_GEN})

# These names lead to a file of ours: what the chips ask of the rest of MesenCE
set(mesen_pce_names ${MESEN_DIR}/ours_pce)
foreach(name PCE/PceConsole.h PCE/PceCpu.h PCE/PceControlManager.h PCE/CdRom/PceCdRom.h Shared/CdReader.h Shared/Emulator.h Shared/EmuSettings.h Shared/CheatManager.h
        Shared/NotificationManager.h Shared/RewindManager.h Shared/MessageManager.h Shared/Audio/SoundMixer.h Shared/Video/VideoDecoder.h
        Shared/Video/VideoRenderer.h Utilities/RandomHelper.h)
    file(CONFIGURE OUTPUT ${mesen_pce_names}/${name} CONTENT "#include \"pce_rest.h\"\n" @ONLY)
endforeach()

file(GLOB PCE_CPU_TOOLS CONFIGURE_DEPENDS ${PCE_ROOT}/tools/huc6280/*.py)
file(GLOB PCE_TOOLS CONFIGURE_DEPENDS ${PCE_ROOT}/tools/pce/*.py ${PCE_ROOT}/tools/pce_test/*.py)
add_custom_command(OUTPUT ${PCE_GEN}/huc6280_interp.inc
    COMMAND ${Python3_EXECUTABLE} ${PCE_ROOT}/tools/huc6280/gen_interp.py ${PCE_GEN}/huc6280_interp.inc
    DEPENDS ${PCE_CPU_TOOLS} VERBATIM)

function(recomp_pce_options target)
    target_include_directories(${target} PRIVATE ${PCE_GEN} ${PCE_OURS} ${PCE_ROOT}/runtime)
    if(MSVC)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> /utf-8)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endfunction()

# The console by itself (pce_machine.h)
add_library(retro_mesen_pce STATIC EXCLUDE_FROM_ALL ${PCE_OURS}/pce_machine.cpp ${mesen_pce_cpp} ${PCE_GEN}/huc6280_interp.inc)
target_include_directories(retro_mesen_pce PRIVATE ${mesen_pce_names} ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities)
recomp_pce_options(retro_mesen_pce)

# The family
add_library(recomparch_pce SHARED EXCLUDE_FROM_ALL ${PCE_OURS}/pce_family.cpp ${PCE_ROOT}/runtime/retro/retro_family.cpp
            ${PCE_ROOT}/runtime/retro/retro_code.c)
recomp_pce_options(recomparch_pce)
target_link_libraries(recomparch_pce PRIVATE retro_mesen_pce recomp_disc ${CMAKE_DL_LIBS}) # (the disc images: cmake/disc.cmake)
if(LINUX)
    target_link_libraries(recomparch_pce PRIVATE pthread)
    # (the C++ library's templates would be seen outside otherwise, whatever the compiler is told)
    file(CONFIGURE OUTPUT ${PCE_GEN}/exports.map CONTENT "{ global: ra_family_get; ra_family_build; ra_family_saves; local: *; };\n" @ONLY)
    target_link_options(recomparch_pce PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--version-script=${PCE_GEN}/exports.map)
endif()
set_target_properties(recomparch_pce PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})

# ---- tests (tools/pce_test)
# recomparch_pce_machine_test: the console with programs of our own, interpreted and recompiled.
# recomparch_pce_family_test: the family's library driven by a made-up hub, with a game's library made as the hub makes it.
if(WIN32 OR LINUX)
    set(PCE_TEST_LIBRARY ${PCE_GEN}/game_000.c ${PCE_GEN}/game_001.c ${PCE_GEN}/game_002.c ${PCE_GEN}/game_index.c)
    add_custom_command(OUTPUT ${PCE_GEN}/pce_test_programs.inc ${PCE_TEST_LIBRARY}
        COMMAND ${Python3_EXECUTABLE} ${PCE_ROOT}/tools/pce_test/make_tests.py ${PCE_GEN}
        DEPENDS ${PCE_CPU_TOOLS} ${PCE_TOOLS} ${PCE_ROOT}/tools/cpu8/blocks.py VERBATIM)
    add_custom_target(recomparch_pce_test_programs DEPENDS ${PCE_GEN}/pce_test_programs.inc) # made once, for both
    add_library(pce_family_test_game MODULE EXCLUDE_FROM_ALL ${PCE_ROOT}/tools/pce_test/family_library.c ${PCE_TEST_LIBRARY})
    add_executable(recomparch_pce_machine_test ${PCE_ROOT}/tools/pce_test/machine_main.cpp ${PCE_GEN}/pce_test_programs.inc)
    add_executable(recomparch_pce_family_test ${PCE_ROOT}/tools/pce_test/family_main.cpp ${PCE_GEN}/pce_test_programs.inc)
    # (the family once more, inside the test: only so can the test tell the writing of saves that the disk is full)
    target_sources(recomparch_pce_family_test PRIVATE ${PCE_OURS}/pce_family.cpp ${PCE_ROOT}/runtime/retro/retro_family.cpp ${PCE_ROOT}/runtime/retro/retro_code.c)
    target_link_libraries(recomparch_pce_family_test PRIVATE retro_mesen_pce recomp_disc)
    foreach(target pce_family_test_game recomparch_pce_machine_test recomparch_pce_family_test)
        recomp_pce_options(${target})
        add_dependencies(${target} recomparch_pce_test_programs)
    endforeach()
    target_link_libraries(recomparch_pce_machine_test PRIVATE retro_mesen_pce)
    # (both libraries are opened while it runs, as the program does it; their folder is written into the test)
    add_dependencies(recomparch_pce_family_test recomparch_pce pce_family_test_game)
    target_compile_definitions(recomparch_pce_family_test PRIVATE PCE_TEST_FAMILY="$<TARGET_FILE:recomparch_pce>"
                               PCE_TEST_GAME="$<TARGET_FILE:pce_family_test_game>")
    if(LINUX)
        target_link_libraries(recomparch_pce_family_test PRIVATE pthread ${CMAKE_DL_LIBS})
    endif()
    set_target_properties(recomparch_pce_machine_test recomparch_pce_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
