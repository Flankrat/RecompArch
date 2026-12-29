# SPDX-License-Identifier: GPL-3.0-or-later
# retro_sega: the Genesis / Mega Drive, BlastEm's chips with RecompArch's 68000 and Z80 (see
# runtime/retro_sega/sega_console.h). BlastEm's sources (GPL-3.0-or-later, Copyright Michael Pavone
# and contributors) aren't in this repository: only the files listed below are downloaded, unchanged,
# from one commit of its libretro mirror, and each has to have the checksum it had when it was looked
# through. BlastEm's own processors, its Sega CD, 32X, Pico and Copera parts and its program around
# them aren't used (some of their headers are: the console's own header names them).
#
# Gives the libraries retro_sega (the console) and recomp_genesis (the hub's family on top of it).
# -DRECOMP_BLASTEM_DIR=<folder> takes the files from a copy instead.
set(BLASTEM_COMMIT b910633a2564a167939891c1c66b8b8de0c6f22f)
set(BLASTEM_FILES
    467655f0c03a491994a7919a45a3fe0a0265dcd841b14db147d82d36754faf14  32x.h
    b4b856dd00d0c4c4961ea1638b4769d4fbd05414d279dfb833f06475eed247ae  32x_video.h
    317df3da11b23524aad3cbaa207eac0b317bd8534720132d92913cdbfacd1f57  arena.h
    afa756c413f6eb075f0eff3bb8d983fac6dac915c82d1ad78527345902912465  backend.c
    c4377a3610772708341f4e2bd119fa5a881732ad52d187e53030ccf4a1e4d486  backend.h
    43cf14308a3d7f03ba2ef25b84e2808e62e8835023e13f6cf82f4974e55895e9  bindings.h
    4446c615ccc697f9127dcd45eed8c20d2a3b4361020cf1cbebd7a02d3bd711d0  blastem.h
    1d46db8ff919e481e85c6e39d00579d883ffcb140abf0f894ea1523ad6d639e6  cdd_fader.h
    8afce7e0e75084e7a9dcf139f95481f38a49ebbb031b6c8529068917fd49613f  cdd_mcu.h
    ee7160f8c10a333575676c93aaece6c352e44392e8f3adc1e7023975c4c5901c  config.h
    0479bfdbbee266e3b096980cc4b09589fd818b15bbdb4c2537858cf90c2d75ea  controller_info.h
    f9fd6d25c52bfc36ddad90019010f365632b815a0578010f4e6565bb614d6047  debug.h
    96ebb359c36634479a54331891e14c7312b7e2bebb3c4442e77aee96cd1d13e0  disasm.h
    34913e0f3ac425333d46eb117caaa0c33f84f7d3af9a8b7b3e2c11ad41125b13  event_log.h
    9dd5a8e83d8e6d841e3390f6f6189141b859bad92098265b4dcfaad07d54d2b8  flac.h
    54e4a30c02bc26b2717cd9b671a9b7140c3ad094e09e077c8c585e99c20410d1  gdb_remote.h
    2366678ea88e35d137cfda6baa7c5cb496dbeaad45f5da49e29457edf13409fd  gen.h
    b612a55972790182b8d1417e1ca1d58dd86432a87cf390f085b4894c51843a64  genesis.c
    c1a4016c18d1a5b191b594e8569b5fa1e72854e3a8cd0a0562818e6f93c721d9  genesis.h
    09fc3829097e6bf9b1bf6784fc4f958792708087d1a2e8d957986f472342c62e  gst.h
    f1aa0aef176d1b33a13fe90018eed6d6de5bc3eedf3becb43afa8e0972ef0496  hash.c
    4db1cd417687bef5f8fd8f0255549dee1a99ab7077ef11abf215f99e8545976a  hash.h
    d7ab0234b45a8b2342128b567fd4cd1b72b1f0a51b2aeb82c29f214175e95bb3  i2c.c
    5ffa0b7269a5a833c54d30a9cd2e158b626d43dfee36d3a80c435f0cfe0a71cc  i2c.h
    cf3521f983a3aca9f786147f1be724fdb1ad48f7633020535341011661895e4d  i8255.h
    5be88a09e7d1d928465050241a65bf01af0947bcb09ddcf17875ca70493befb9  io.c
    3746226866ec2bb4b45cb834e414b3dce6b4c63d6dc252e395fcd509c33ed0b2  io.h
    eb667b93dbd00da6329ba7e93ef84449f9bfe00ce25de03b02fdfa29003b03a5  jcart.c
    e945126bcc8906eb5602967a9fc49b61f1d6f6e78e8ab1db34bbc972c8db0553  jcart.h
    e4720be1fd0d1636970154e0e8176de192e1a5241bf6abed8cf5fd75cc224574  korean_sms_multi.h
    79689b724d4d66d95f9e2f523285ef14a2e6d648b3aeab152f5f163f5436235d  lc8951.h
    b9e5bea0ea6557bb266b698a64ed572d35f7f3c04e05d7a31f2c50ef1b3af7ff  media_file.h
    809a3333098d4b2b4bf5055226bc4f93f75422d061cd30f2e99cb7afc81547ae  megawifi.h
    5a7e1d92c7e0e2e9522fc45b698767b4901adb4b5ddb80cbfcce44fd43b9ec12  memmap.h
    1b176e7a7eb1680325483e81e9a076bd06559102f2ecb01a84823186f4ed2aa3  menu.h
    a9ddaf3e5713105ae10be5c3a53b0048699d7aa2b8ea30382ce81afff9e6e751  multi_game.c
    afa8bbb4caecc44c63d1998a174c5c34dfbf7166d13d7fc7087421b40df79d39  multi_game.h
    df6336ad58b7932f5a44a60aba8df2b92f60b84b8384d53097ab340e8fdb1d63  nor.c
    9ac2250afe15f9a1cbfe51301564d75af53d85a7306fbab968b38efea07dee46  nor.h
    6da75534974ae101e6dd832cad4af643d68836633c82af531f86b77fc1ce8062  oscilloscope.h
    917ff61e41cd5a989b82e4d3c16bcb30de1e45580b83af04e230a712ef5edc72  paths.h
    8c52bb624ccaafd6458a14d0b0240668a3659f0d22f8b87e313ec96915f35239  pico_pcm.h
    f37fb74140371b5cb2b27c0db7c04b20231525fb7440652c4e9de67707084baa  pixel.h
    6cf1c92472b03d38694a818d4f47df22b792fb64bf7587b344e30df43d273d72  psg.c
    bd1773b826f67743d44e6719bdfb6e624054ba7f04964d17557fce587cfc6626  psg.h
    56a5692ecee6cae6aae8a410d67c077c21b9528ed7c91a3c5db03ecdb849d415  radica.c
    6e278bb6b25396187133ba3f0168ac9a575b050931a265199af28a3d341cdcd6  radica.h
    c2de8f3d24ffc558e0cb91c4c4c294d34fdda0a44e7934b7ffaebdf4f1af84bc  realtec.c
    cc977fd1ed37ed8af218921c99727a494d9071d88c58bf8f386ae11d052c0d35  realtec.h
    32556d60065b1a896047da8be8d405c6bc9672388400f51e097cd146716eddc1  render.h
    cfa540500bf151eb130f2bb14d1463cf6faf3b47d85ad153e4bbb53a8bc1e874  render_audio.c
    75edaf7f33d333963631d88dd36eba9eac90c6d705753049cd13536049e2c36f  render_audio.h
    1a5a6d1d7c569b17a7426488863814375302dfb8862c4155a0b5aece4de0f6c6  rf5c164.h
    3c53534bd561ec77903cecb881502f899bde5164cec37baeaea595701f55f491  rom.db
    6ac6d5f5abd1dafbe1afae489425776e48c6be4ea8cbf558667bd4c614254526  romdb.c
    7bbd1dd689f4d8307a0fc86cd46c902738f680b06be2342873a702e424132a00  romdb.h
    046c047dfde3ced4ed79d86ca4f5cc8c430b0a20618a52a2cb941d1be97c804a  saves.h
    6d043f042d317d1433a9e8f56a616aff3040448be1c35ac7a8f0c3661f25544c  sega_mapper.c
    054db4141324bf887bfb884f2ef51bd910d3ee0ccfaa3b5ffc71a1b8c2735c6b  sega_mapper.h
    938d1de3cd767c45b7f7fd7f6a61c6df1072350bd23bea07f389ece50b3d6d3c  segacd.h
    61f5ed9924947e5ca990eaa62b27de3958c44c31f4583d1f9c05d064ab9b367b  serialize.c
    f627372ddedad455c2ab811d69f559123f35389b5b7253f0bda6d507a4ab5cc0  serialize.h
    1980e408f4d204755abbb94a0ff73abc8aaec5e830e2d86db3fedb8c61fe78ba  sft_mapper.c
    9258a733b5b4df636cfc579c224f8364d07e4c9bdc5bb175ecbe173c4307f0eb  sft_mapper.h
    296282233ea921299519dc9af42e53d4ab492972d8ed6ca0f83914e8083fed2f  sms.h
    a5637bd800e887a2a206e24ef886763869e160c4ca8de1498d83012c1b820c15  system.h
    4184a032e723b9cfdbf933d2cfd403d309cb57f26f0e6f36b8c26bcf108c830f  systems.cfg
    c9d4946e36228cd8b2e50ddf580d3af97a9a2cd3f68dca456159c52050b5602d  terminal.h
    0a0d6468bdace7d907cc9c11ae6bb7007363d5c5fe30f23f2a18afc859427056  tern.c
    229ce4e6312c4b5d7c42ccf27f76ab029d048126b74f17f18db2e178cac53568  tern.h
    4d385149a97cecfd4953448caeb9682476c8f9ab9278a58998ab5cb6a4bf9081  util.h
    a4b5ac4ffbf4e63668ea5135319b186dbe31465005f7863980b273fd1c49d406  vdp.c
    3f16125610f91bb7cfe4c59d8482ebb5c1debc70bbe54cc4b5a020db23009c2b  vdp.h
    dacc733290915dc5032b583aec9cf48aeee9712cf4c4499ec17edf6e1d8ca497  vfs_file.h
    45335f6c04608319f45e45e6d4eac6cbc9447e452aebafbcc2c0ca5bc3470db8  vgm.h
    b0c6c5372c15b0420f2ef63f2cfa6b4dc327623e9f0572006b9dc4755fd1c9dc  wave.h
    fa22e80f1af8b107b5ad70186c0f3a0c722c4eed953d18c5339b60d8612ac8e5  xband.h
    dadea9aa389407bef26ef5203a4c227d1d07c5a1c198c9966f391dbf4be19e8e  ym2612.c
    2fcaa19ec84ccdb2f530856a8729f7035b783cb4bb362ae0124e1327e399f968  ym2612.h
    a1bfd6569b21c58ff8c20e124861764003c5d7fd810e09c49d0213b33e89dfec  ym_common.c
    16af1d88f4391a2e0778aa69dcb67610b7abbda30c79a13203de134a64822346  ym_common.h
    06e6fa342917bedd89831027b45955cda9474ace9b15610c1486ba6872caefb2  ymf262.h
    143674dd539894304d979c92d436c8f70064113b1f066a0f7df6f7dc770fd6af  ymz263b.h
    8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903  COPYING
    1677b4bbf0d692acb0c5343c0ccf0cbecb5865abf7e1a070b2d86875bf90e20c  zip.h
)

set(RECOMP_BLASTEM_DIR "" CACHE PATH "BlastEm's sources (commit ${BLASTEM_COMMIT}) instead of downloading them")
set(BLASTEM_DIR ${CMAKE_BINARY_DIR}/blastem-${BLASTEM_COMMIT})
set(blastem_c "")
list(LENGTH BLASTEM_FILES blastem_last)
math(EXPR blastem_last "${blastem_last} - 1")
# (those that aren't there yet in one go; the loop checks each, and fetches by itself what is missing)
if(NOT RECOMP_BLASTEM_DIR)
    include(${CMAKE_CURRENT_LIST_DIR}/fetch_together.cmake)
    set(blastem_missing ${BLASTEM_FILES})
    list(FILTER blastem_missing EXCLUDE REGEX "^[0-9a-f]+$")
    foreach(name IN LISTS blastem_missing)
        if(EXISTS ${BLASTEM_DIR}/${name})
            list(REMOVE_ITEM blastem_missing ${name})
        endif()
    endforeach()
    recomp_fetch_together(https://github.com/libretro/blastem.git ${BLASTEM_COMMIT} ${BLASTEM_DIR} ${blastem_missing})
endif()
foreach(i RANGE 0 ${blastem_last} 2)
    math(EXPR j "${i} + 1")
    list(GET BLASTEM_FILES ${i} sum)
    list(GET BLASTEM_FILES ${j} name)
    set(have "")
    if(EXISTS ${BLASTEM_DIR}/${name})
        file(SHA256 ${BLASTEM_DIR}/${name} have)
    endif()
    if(NOT have STREQUAL sum)
        if(RECOMP_BLASTEM_DIR)
            file(COPY ${RECOMP_BLASTEM_DIR}/${name} DESTINATION ${BLASTEM_DIR})
        else()
            foreach(try RANGE 1 3)
                file(DOWNLOAD https://raw.githubusercontent.com/libretro/blastem/${BLASTEM_COMMIT}/${name}
                     ${BLASTEM_DIR}/${name} INACTIVITY_TIMEOUT 20 STATUS status)
                list(GET status 0 failed)
                if(NOT failed)
                    break()
                endif()
            endforeach()
        endif()
        file(SHA256 ${BLASTEM_DIR}/${name} have)
        if(NOT have STREQUAL sum)
            file(REMOVE ${BLASTEM_DIR}/${name})
            message(FATAL_ERROR "BlastEm's ${name} couldn't be fetched, or isn't the expected one (${status})")
        endif()
    endif()
    if(name MATCHES "\\.c$")
        list(APPEND blastem_c ${BLASTEM_DIR}/${name})
    endif()
endforeach()

enable_language(C)
# BlastEm reads its list of cartridges with unusual hardware and its list of consoles as text files;
# here they are part of the program.
set(blastem_text "")
foreach(pair "rom.db=sega_rom_db" "systems.cfg=sega_systems_cfg")
    string(REPLACE "=" ";" pair ${pair})
    list(GET pair 0 name)
    list(GET pair 1 symbol)
    file(READ ${BLASTEM_DIR}/${name} hex HEX)
    string(REGEX REPLACE "(..)" "0x\\1," hex "${hex}")
    string(REGEX REPLACE "(................................................................................)" "\\1\n" hex "${hex}")
    file(CONFIGURE OUTPUT ${BLASTEM_DIR}/${symbol}.c CONTENT "const char ${symbol}[] = {\n${hex}0};\n" @ONLY)
    list(APPEND blastem_text ${BLASTEM_DIR}/${symbol}.c)
endforeach()

set(sega ${CMAKE_SOURCE_DIR}/runtime/retro_sega)
add_library(retro_sega STATIC EXCLUDE_FROM_ALL ${sega}/sega_console.c ${sega}/sega_left_out.c ${sega}/sega_m68k.c
                              ${sega}/sega_z80.c ${blastem_c} ${blastem_text}
                              ${M68K_GEN}/m68k_interp.inc ${Z80_GEN}/z80_interp.inc)
target_include_directories(retro_sega PUBLIC ${sega} ${CMAKE_SOURCE_DIR}/runtime
                           PRIVATE ${M68K_GEN} ${Z80_GEN} ${sega}/left_out)
# BlastEm's folder first and for "quoted" names only: runtime has a config.h too, and Windows an <io.h>.
# sega_names.h: BlastEm's names get a prefix
if(MSVC_FRONTEND)
    target_compile_options(retro_sega PRIVATE "SHELL:/clang:-include /clang:${sega}/sega_names.h"
                                              "SHELL:/clang:-iquote /clang:${sega}"
                                              "SHELL:/clang:-iquote /clang:${BLASTEM_DIR}")
else()
    target_compile_options(retro_sega PRIVATE "SHELL:-include ${sega}/sega_names.h" "SHELL:-iquote ${sega}" "SHELL:-iquote ${BLASTEM_DIR}")
endif()
target_compile_definitions(retro_sega PRIVATE IS_LIB DISABLE_NUKLEAR NEW_CORE NEW_Z80)
set_target_properties(retro_sega PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
if(MSVC_FRONTEND)
    # (Windows' math.h gives M_PI only when asked to)
    target_compile_definitions(retro_sega PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _USE_MATH_DEFINES)
endif()
# BlastEm's text is taken as it is, warnings included; ours isn't
set_source_files_properties(${sega}/sega_left_out.c PROPERTIES COMPILE_OPTIONS "-w")
if(MSVC_FRONTEND)
    set_source_files_properties(${blastem_c} PROPERTIES COMPILE_OPTIONS "-w;/FI${sega}/sega_quiet.h")
else()
    set_source_files_properties(${blastem_c} PROPERTIES COMPILE_OPTIONS "-w;-include;${sega}/sega_quiet.h")
endif()

# The Genesis family of the hub with the kit it shares (cmake/retro.cmake), a library of its own like
# the Game Boy's
include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
add_library(recomp_genesis STATIC EXCLUDE_FROM_ALL ${sega}/md_family.cpp)
target_link_libraries(recomp_genesis PRIVATE retro_sega PUBLIC recomp_retro)
recomp_retro_options(recomp_genesis)
set(RECOMP_BLASTEM_LICENSE ${BLASTEM_DIR}/COPYING)
