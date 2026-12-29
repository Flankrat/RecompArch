# SPDX-License-Identifier: GPL-3.0-or-later
# retro_mesen: the SNES, MesenCE's picture chip, memory transfers, timers and sound chip with RecompArch's 65816
# and SPC700 (see runtime/retro_mesen/snes_machine.h), and MesenCE's Super FX, SA-1, S-DD1, SPC7110 (with its clock) and OBC1 for
# cartridges with one. None of these chips has a program of its own inside, so their files hold no data out of a console. (The unpackers of
# the S-DD1, by Andreas Naive, public domain, and of the SPC7110, after bsnes, neviksti and talarubi, are descriptions of how the chips
# count; their short tables are the steps of that count.) Of the SA-1,
# MesenCE's Sa1 (registers, memory wiring, its DMA, arithmetic and character conversion) is taken; its processor (Sa1Cpu,
# which is MesenCE's 65816 again) is not: RecompArch's 65816 runs in its place (runtime/retro_mesen/mesen_rest.h). MesenCE's sources (GPL-3.0-or-later, Copyright (C) 2014-2026
# Sour, 2026 contributors) aren't in this repository: only the files listed below are downloaded, unchanged, from one commit,
# and each has to have the checksum it had when it was looked through.
#
# Two of MesenCE's files hold data out of the console and must never be added to the list: Core/SNES/Spc.h (the
# sound processor's start-up program) and Core/SNES/DSP/DspInterpolation.h (the sound chip's smoothing table).
# runtime/retro_mesen has its own code in their places.
#
# Gives the library retro_mesen. -DRECOMP_MESEN_DIR=<folder> takes the files from a copy instead.
# Only a test uses it so far: when a file can't be fetched (no network), the configure goes on with a warning and without
# retro_mesen (the caller checks if(TARGET retro_mesen)); a file that arrives with the wrong checksum still stops it.
set(MESEN_COMMIT b21adf2fa0f4ad3169b134634dfb8ee5719c3c4c)
set(MESEN_FILES
    89c8093617adfcf9616c7ebe6d67c00a3cecf4455df97178ecca51d17fd46924  Core/Debugger/AddressInfo.h
    297aeb9c5ecaea1e49d33f9b22b28989db8abd9b5a7efb38d0a31e4862e0bc23  Core/SNES/AluMulDiv.cpp
    c817f4bba34abacf5f8b7a06f4482ed4f1ed053f28ac8dd0e205059b3d3ef018  Core/SNES/AluMulDiv.h
    3e53fbaf175530104f950273b3788ed41e200a13bef6a2c33bd78ca2d1a4e5e6  Core/SNES/Coprocessors/BaseCoprocessor.h
    53d970e082eced744073663fabe2cd5de57a43c66162806f0e8d01a57272528d  Core/SNES/Coprocessors/GSU/Gsu.Instructions.cpp
    51b63cf37b773c83d5df6f98c9d3a7970003676b783cc3b807d8bea508a01baf  Core/SNES/Coprocessors/GSU/Gsu.cpp
    65c67ccd17c959c5bd387af6de0db033d987ff45163b4d51911198e22bea43b2  Core/SNES/Coprocessors/GSU/Gsu.h
    b398160f7d53b1d280ebd180ca8095338c012398ce2a1605017720e69ae90805  Core/SNES/Coprocessors/GSU/GsuRamHandler.h
    0f95a030de50bbac9c479a4123597b914465b420f7d1f7f6c03d74574b89de42  Core/SNES/Coprocessors/GSU/GsuRomHandler.h
    7da6daa9b0d51c3c585fb41a833b2eb4dc2458b61643fb2bfa0b6bd0c6ed4fe0  Core/SNES/Coprocessors/GSU/GsuTypes.h
    5d1f40d80b5ad5ac8dafb378e96f11712671249f1493004f1354912251da6e22  Core/SNES/Coprocessors/OBC1/Obc1.cpp
    f6b2552e908ef0343c7f2ab20f4810e1f8e750de109edd02fe8260caeebbba01  Core/SNES/Coprocessors/OBC1/Obc1.h
    c180dc6dedf263461dad06d6cb0f522691a80256885e3588c39ece27632683f2  Core/SNES/Coprocessors/SA1/CpuBwRamHandler.h
    38c42f58d09f8d925021e988ffc8ab0d34de023b557469cc70d961928d93b8b0  Core/SNES/Coprocessors/SA1/Sa1.cpp
    6053eee4c396f9262059342909a465a7dd34d292870dd4b407a5cf28ac49be3f  Core/SNES/Coprocessors/SA1/Sa1.h
    b987273284fa1212231485b297255959e269886fb5cc89c75a9fd86b1f3409ec  Core/SNES/Coprocessors/SA1/Sa1BwRamHandler.h
    3753b59e29abd206bd2b8c10835c52e9bf6337d58a57c937f77cdaec927605eb  Core/SNES/Coprocessors/SA1/Sa1IRamHandler.h
    68ebef89afddcefc7512123ceeba2f2c635b651f4e043db4be53d74f10ec7821  Core/SNES/Coprocessors/SA1/Sa1Types.h
    c52ca4746c4abfa4e72d2686ac7985b96ae5703a8b464249dbaddf274a45db0a  Core/SNES/Coprocessors/SA1/Sa1VectorHandler.h
    1236b33f879b6700ff1a3d2c0bd4fd2c2b0760da2a43891b055fb003b21e818c  Core/SNES/Coprocessors/SDD1/Sdd1.cpp
    e5896d44e18952501c99250c9efd13918555883ca4e4d39bd47ab6a7145763b9  Core/SNES/Coprocessors/SDD1/Sdd1.h
    a2216c2dd3af7abf0a9dc247d3302fd0e8cad5c66fa7b87349fdb42eabb9326e  Core/SNES/Coprocessors/SDD1/Sdd1Decomp.cpp
    7fee7a246155085110be1da08f7eb464ee5eecddb45ee4c4366a77cb04c76ccd  Core/SNES/Coprocessors/SDD1/Sdd1Decomp.h
    8d0258180a4a9f87142e90671084cf7114cb0f46bc5d40d794d5127f4b1e2695  Core/SNES/Coprocessors/SDD1/Sdd1Mmc.cpp
    83ff633d3dd8b9154766669191f669e719d27897b09f1e1a9e9b74c93fc0962b  Core/SNES/Coprocessors/SDD1/Sdd1Mmc.h
    1d5d0725dabac528a2ba9b56463aacd32732088f358fee3c3cc93d7818d63d88  Core/SNES/Coprocessors/SDD1/Sdd1Types.h
    2914fb545c6014605c1a2614dfd3f72ed8ed70b84b9d3f9f22247283d4aa10ef  Core/SNES/Coprocessors/SPC7110/Rtc4513.cpp
    c39d8148965aa43431c14fa2cf2d1112a67e4e3dcff2017a4feb21a280b68448  Core/SNES/Coprocessors/SPC7110/Rtc4513.h
    1015f1e544fffb576af82de962edf5234160b0431f48a43a5462c63484577185  Core/SNES/Coprocessors/SPC7110/Spc7110.cpp
    df7c9ec2bf68b484011551b2e4bc2057168bac118dc3994760c06a4f8ddebb4a  Core/SNES/Coprocessors/SPC7110/Spc7110.h
    b532b85e372360fe61d7c25a5db4f83cc0694fa8c0e6cd16b0b9335b237c65a4  Core/SNES/Coprocessors/SPC7110/Spc7110Decomp.cpp
    140e82bdd37a7469281db08aef37d5f2918cc824e86113920bc8f728414c82ac  Core/SNES/Coprocessors/SPC7110/Spc7110Decomp.h
    ea8279b713183704f9ba724c980d2c30274b57b217ebf87aca2bdba30c4392ed  Core/SNES/DSP/Dsp.cpp
    80c7bff7368f78a68f54d69db2b6ba1711771869fd7427cca4970805149d219c  Core/SNES/DSP/Dsp.h
    95ec4fe1402ba9f1bfb2c171e701e9c67ea358420284217eec085806a32602c8  Core/SNES/DSP/DspTypes.h
    3e6916143abf990b62b0c0a7f68c5ea9da08a8f0868b42523cefa56d970289ca  Core/SNES/DSP/DspVoice.cpp
    13dfef9693c650141400866a9fd6b7d3f98acd725df59a0d344e00fd23096f5d  Core/SNES/DSP/DspVoice.h
    0b52806d4641178a24cbf76ed6b621a553228cb4cf39c08b03f39ca392f3e6d2  Core/SNES/DmaControllerTypes.h
    48408b5467bdfaa931e219731c21f85d13b9c4b505f2e6111ca6dae3fdba5ccf  Core/SNES/IMemoryHandler.h
    4813491e579eda91d6954153cfa4dceabe36f7feaf22e0c5616cad4936b4fbe3  Core/SNES/InternalRegisterTypes.h
    90d97badc58606103fda5bafc1788ab63dea9680230066dbb18a91a0feed9e14  Core/SNES/InternalRegisters.cpp
    6b809d8be1b2b68dcbffdb6778cc95bdc2f7d34e5fe798d24c7a1026288523ca  Core/SNES/InternalRegisters.h
    4c38c433cd0ad0f0e5a5c02444b5dcac45634dd644ac1c2dfc7591b22e30fcfa  Core/SNES/MemoryMappings.cpp
    fd4b7c52815fcc9744e041f97e345bdefb39c81da6acf5311340222f36e3e75d  Core/SNES/MemoryMappings.h
    5ae5728242ce5ec977b2e1b534416829850cf9c55e5cdf09d345a1b461792409  Core/SNES/RamHandler.h
    7a5cef6779a2964ca32f5ca2015244166bc80659ade569eed8795542c16f8fa6  Core/SNES/RegisterHandlerA.h
    5e97e1ff37b0f6397ef432a5bb0f6fc3308d68fd99224e263cbebd3a8b986d43  Core/SNES/RegisterHandlerB.cpp
    421bc7e55e62178c713c76c2d7d7a9efea3a5059b7c8a4b87d4fc357449f87f9  Core/SNES/RegisterHandlerB.h
    f984f47fb831c119555adb931822cbc758884863abaefb7acf2fa38942c35dca  Core/SNES/RomHandler.h
    73371eda1b5efd7f22d24247c274b699b3dd6d08385db681e5aaeb8ccca69eec  Core/SNES/SnesCpuTypes.h
    82adb1b4905374b8d92faf6eed9d7add33a2185749ad5055c5affe42e99d4115  Core/SNES/SnesDmaController.cpp
    4fedd560372c988df6fb6b1a7124790178c364c7c13a224084ecf6917e8640bd  Core/SNES/SnesDmaController.h
    92634007bb773287a8cdafa06c019965aee99f2c8409884d25a2426d8e9ed0c9  Core/SNES/SnesMemoryManager.cpp
    d966143466a49057c1bdbe6ef7ea1470b742bc16117ac1f75e2d02c6ec14945c  Core/SNES/SnesMemoryManager.h
    617c4e92ab78ae8a4f806a76387d6c9dec8027290cd0339ca2f52a38078738cc  Core/SNES/SnesPpu.cpp
    85d8f89958b7b94e1f150ab63771525343099dd760f57eae0f2171b0608662b5  Core/SNES/SnesPpu.h
    87e970c8712a19dc7008a588823be31874f000e1366f765cb121aa07cf691cba  Core/SNES/SnesPpuTypes.h
    3f07c5576adb1a2370725dfceb9529d0b9775ba1bab3171fb132f0ddd7a3f800  Core/SNES/SpcTimer.h
    580e3340550f2f239206a437b12220145feb5630752799aafe0ba44d93dfa666  Core/Shared/BaseState.h
    7fbda3f95537e4d2af590121e7830a67f9f19237a5f62bcf293200bca049bd41  Core/Shared/ControlDeviceState.h
    2bfd330c33354c4e1b5b2206bb3fbc8c0617b5e8c9ec63c47daddce276e1a005  Core/Shared/CpuType.h
    5ad6a676ed0a5a882a7aff9044fcc8155a1a725e3cb813436a798e6f7a1c1a8a  Core/Shared/EventType.h
    bc83397293b3f353223a56b92f70db17fb17cbfcc12a8c9e42d3e6a0de89547d  Core/Shared/MemoryOperationType.h
    2adeb7c0bc6cf98d01605df2379859fe9d46228a11b318c8da139247493cc6a3  Core/Shared/MemoryType.h
    6ff4f9235737495009e6a4883dec7bb1bf717c6fdb47acddd313f70720c56c68  Core/Shared/RenderedFrame.h
    30d691d7f106cf3672d8d2fbe8684e3fc7f203a3d839819d18d47881edc3059e  Core/Shared/SettingTypes.h
    0153c46ba38901c5ee80e5fb3ebc82e8d32d6ef346a81d8615567a08fc7a86e0  Core/pch.h
    823ccc8a4ffee3ebb5fa12d73707a5c2281cf4b5203ffef48b7d4221b475e5d6  Utilities/HexUtilities.cpp
    2bef2cc4ce3161ee184c005b1e2a1f1cc5fad5307611e198e7f189caa858022f  Utilities/HexUtilities.h
    f7ff2bdc8a03ec4a8d7cdfd45e4a892b015229ee11e593288312f339f705c4cf  Utilities/ISerializable.h
    725235c80953130da2977ebef8bd0a49be5944d09328b17900638caa03daec1e  Utilities/Serializer.cpp
    9e882570998c0c8229edf3a0fe4de1d966384d841355f7ae5f78d9060a384c82  Utilities/Serializer.h
    2222d417c6b36135550946a0dd9d27aafaff19aa764ba58c816f2a113bfbfc12  Utilities/SimpleLock.cpp
    8afa77cc8e1ecce7c50bf59be9b60abe824c8c321007c9dd17822e6c07bc0b38  Utilities/SimpleLock.h
    bbb78d9d0de7c462728a758ac50c1a1c9885473e47f71d78d29797263f8a7dac  Utilities/StringUtilities.h
    5e02cf26a0aab601a66f5cd4940c14942153c727903c833070c1766debc2267b  Utilities/TimeUtilities.h
    2d85c940bcdfa8a8217750dccb3a9d0e88ee85bcf7a330b6b39c340dbfb8ae9a  Utilities/Timer.cpp
    31a03e71a9fdbc205d8930db729e914ffae329412329d87db11aa53aac6ac095  Utilities/Timer.h
    e64e69b9607edf99570b05cf17d48b65ffd506ddb5dc91d4e29c871d8685d096  Utilities/UTF8Util.cpp
    f50818d280dcee67656684052b6bac6882f2e8a7b7846966c7f13102d15ac7aa  Utilities/UTF8Util.h
    5cdf8a51c230800b639bbd3f12c6bfbccaa893e0a27d8cb7238b4e058b854901  Utilities/magic_enum.hpp
    66c28caa8ba67827b8618039f21841b2317d4d5804c1c7ecff38b0c773a29872  Utilities/miniz.cpp
    7d6323ced968b206cc4b0fb024a9bb58d139af398728cabdd085a26f8c0b6cec  Utilities/miniz.h
    bcee684e5b2180e385ed164774225d59c0d5c4525dd193846ffbdf1f292cee7d  Utilities/safe_ptr.h
)
# These names lead to runtime/retro_mesen/mesen_rest.h: what the chips ask of the rest of MesenCE
set(MESEN_OURS
    Debugger/Debugger.h Debugger/DebugTypes.h SNES/SnesConsole.h SNES/BaseCartridge.h SNES/SnesCpu.h SNES/Spc.h
    SNES/SnesControlManager.h SNES/Debugger/SnesPpuTools.h SNES/Coprocessors/SA1/Sa1Cpu.h SNES/Coprocessors/MSU1/Msu1.h
    Shared/Emulator.h Shared/EmuSettings.h Shared/CheatManager.h Shared/NotificationManager.h Shared/RewindManager.h
    Shared/MessageManager.h Shared/BatteryManager.h Shared/Video/VideoDecoder.h Shared/Video/VideoRenderer.h)

set(RECOMP_MESEN_DIR "" CACHE PATH "MesenCE's sources (commit ${MESEN_COMMIT}) instead of downloading them")
set(MESEN_DIR ${CMAKE_BINARY_DIR}/mesen-${MESEN_COMMIT})
set(mesen_cpp "")
list(LENGTH MESEN_FILES mesen_last)
math(EXPR mesen_last "${mesen_last} - 1")
# (those that aren't there yet in one go; the loop checks each, and fetches by itself what is missing)
if(NOT RECOMP_MESEN_DIR)
    include(${CMAKE_CURRENT_LIST_DIR}/fetch_together.cmake)
    set(mesen_missing ${MESEN_FILES})
    list(FILTER mesen_missing EXCLUDE REGEX "^[0-9a-f]+$|SNES/Spc\\.h$|DspInterpolation")
    foreach(name IN LISTS mesen_missing)
        if(EXISTS ${MESEN_DIR}/${name})
            list(REMOVE_ITEM mesen_missing ${name})
        endif()
    endforeach()
    recomp_fetch_together(https://github.com/nesdev-org/MesenCE.git ${MESEN_COMMIT} ${MESEN_DIR} ${mesen_missing})
endif()
foreach(i RANGE 0 ${mesen_last} 2)
    math(EXPR j "${i} + 1")
    list(GET MESEN_FILES ${i} sum)
    list(GET MESEN_FILES ${j} name)
    if(name MATCHES "SNES/Spc\\.h$|DspInterpolation")
        message(FATAL_ERROR "${name} holds data out of the console: it mustn't be downloaded")
    endif()
    set(have "")
    if(EXISTS ${MESEN_DIR}/${name})
        file(SHA256 ${MESEN_DIR}/${name} have)
    endif()
    if(NOT have STREQUAL sum)
        if(RECOMP_MESEN_DIR)
            get_filename_component(folder ${MESEN_DIR}/${name} DIRECTORY)
            file(COPY ${RECOMP_MESEN_DIR}/${name} DESTINATION ${folder})
        else()
            foreach(try RANGE 1 3)
                file(DOWNLOAD https://raw.githubusercontent.com/nesdev-org/MesenCE/${MESEN_COMMIT}/${name}
                     ${MESEN_DIR}/${name} INACTIVITY_TIMEOUT 20 STATUS status)
                list(GET status 0 failed)
                if(NOT failed)
                    break()
                endif()
            endforeach()
        endif()
        set(have "")
        if(EXISTS ${MESEN_DIR}/${name})
            file(SHA256 ${MESEN_DIR}/${name} have)
        endif()
        if(NOT have STREQUAL sum)
            file(REMOVE ${MESEN_DIR}/${name})
            if(NOT RECOMP_MESEN_DIR AND failed)
                # not fetched at all (no network, server away): leave the SNES machine and its test out of this configure
                message(WARNING "MesenCE's ${name} couldn't be fetched (${status}): retro_mesen and recomparch_snes_machine_test are left out. "
                                "Configure again with a network, or with -DRECOMP_MESEN_DIR=<a copy of commit ${MESEN_COMMIT}>.")
                return()
            endif()
            message(FATAL_ERROR "MesenCE's ${name} isn't the expected one (checksum ${have}, expected ${sum})")
        endif()
    endif()
    if(name MATCHES "\\.cpp$")
        list(APPEND mesen_cpp ${MESEN_DIR}/${name})
    endif()
endforeach()
# One file is used with a change of RecompArch's (runtime/retro_mesen/patches/snes says why)
include(${CMAKE_CURRENT_LIST_DIR}/mesen_change.cmake)
mesen_change(mesen_cpp mesen_snes_own snes-changed ${CMAKE_SOURCE_DIR}/runtime/retro_mesen/patches/snes
    Core/SNES/Coprocessors/SPC7110/Rtc4513.cpp)
foreach(name IN LISTS MESEN_OURS)
    file(CONFIGURE OUTPUT ${MESEN_DIR}/ours/${name} CONTENT "#include \"mesen_rest.h\"\n" @ONLY)
endforeach()
# Sa1.h led here too before MesenCE's own Sa1 was taken: a build folder from then still has that header, which would hide the real one
file(REMOVE ${MESEN_DIR}/ours/SNES/Coprocessors/SA1/Sa1.h)
file(CONFIGURE OUTPUT ${MESEN_DIR}/ours/SNES/DSP/DspInterpolation.h CONTENT "#include \"snes_interpolation.h\"\n" @ONLY)
# The helpers the NES uses too are built once, in retro_mesen_common
include(${CMAKE_CURRENT_LIST_DIR}/mesen_common.cmake)
list(FILTER mesen_cpp EXCLUDE REGEX "${MESEN_COMMON_REGEX}")

set(mesen_ours ${CMAKE_SOURCE_DIR}/runtime/retro_mesen)
set(mesen_gen "")
foreach(cpu spc700 w65816)
    set(out ${CMAKE_BINARY_DIR}/retro_mesen/${cpu}_interp.inc)
    file(GLOB parts CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/${cpu}/*.py ${CMAKE_SOURCE_DIR}/tools/cpu8/*.py)
    add_custom_command(OUTPUT ${out}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/${cpu}/gen_interp.py ${out} DEPENDS ${parts} VERBATIM)
    list(APPEND mesen_gen ${out})
endforeach()
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/retro_mesen)
add_library(retro_mesen STATIC EXCLUDE_FROM_ALL ${mesen_ours}/snes_machine.cpp ${mesen_cpp} ${mesen_gen}
            ${CMAKE_SOURCE_DIR}/runtime/snes/snes_boot.c ${CMAKE_SOURCE_DIR}/runtime/snes/snes_cartridge.c
            ${CMAKE_SOURCE_DIR}/runtime/snes/snes_smooth.c ${CMAKE_SOURCE_DIR}/runtime/snes/smooth4.c)
target_include_directories(retro_mesen PUBLIC ${mesen_ours}
    PRIVATE ${MESEN_DIR}/ours ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities ${CMAKE_SOURCE_DIR}/runtime ${CMAKE_BINARY_DIR}/retro_mesen)
set_target_properties(retro_mesen PROPERTIES CXX_STANDARD 20)
target_link_libraries(retro_mesen PRIVATE retro_mesen_common)
# MesenCE's text is taken as it is, warnings included
set_source_files_properties(${mesen_cpp} PROPERTIES COMPILE_OPTIONS "-w")
if(MSVC_FRONTEND)
    target_compile_options(retro_mesen PRIVATE /EHsc /utf-8)
    target_compile_definitions(retro_mesen PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
