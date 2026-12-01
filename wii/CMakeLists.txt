# Marvel vs. Capcom 2 (Dreamcast version) on the Wii, from the decompilation in ../upstream.
# Same recipe as upstream/ports/CMakeLists.txt (which has no Wii branch and is not edited), for the Dreamcast
# program alone. AGPL-3.0, like the rest of the project.
#
#   Wii (devkitPro installed):
#     cmake -S wii -B build-wii -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake && cmake --build build-wii
#   Pipeline check without devkitPro (clang cross-compiling for PowerPC; builds the two relocatables only):
#     cmake -S wii -B /tmp/wiibuild -DCMAKE_TOOLCHAIN_FILE=wii/cmake/clang-ppc-check.cmake -DWII_PIPELINE_ONLY=ON
cmake_minimum_required(VERSION 3.21)
project(mvc2_wii C)

option(WII_PIPELINE_ONLY "build dc.o and host.o only, no executable" OFF)
option(WII_AUDIO "build the sound chip emulation (the RAM it reads is little-endian: snd_le.h and patch 0030)" ON)
set(WII_SOUND ${WII_AUDIO})
option(WII_CLANG_CHECK "clang instead of devkitPPC's gcc: leaves out gcc-only flags and the division rewrite" OFF)
set(MVC2_RAM_BASE 0x0C000000 CACHE STRING "where the game's RAM is mapped (a BAT maps MEM2 there)")
set(MVC2_RAM_SIZE 0x02000000 CACHE STRING "32 MB: something in the Dreamcast program reads past 16 MB, so the board's full size")

get_filename_component(GAME ${CMAKE_CURRENT_LIST_DIR}/../upstream ABSOLUTE)
# our edits to upstream (it stays pinned; they are applied here, once): model files are little-endian on the disc
file(GLOB WII_PATCHES ${CMAKE_CURRENT_LIST_DIR}/patches/*.patch)
foreach(patch ${WII_PATCHES})
    execute_process(COMMAND git -C ${GAME} apply --check -R ${patch} RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
    if(NOT applied EQUAL 0)
        execute_process(COMMAND git -C ${GAME} apply ${patch} RESULT_VARIABLE ok)
        if(NOT ok EQUAL 0)
            message(FATAL_ERROR "cannot apply ${patch} to upstream: run git -C upstream checkout . and retry")
        endif()
    endif()
endforeach()
if(NOT WII_CLANG_CHECK)
    add_compile_definitions(WII_BE)
endif()
set(PORT ${GAME}/ports/port)
set(WIIPORT ${CMAKE_CURRENT_LIST_DIR}/port)
set(POINTERS ${GAME})
find_package(Python3 COMPONENTS Interpreter REQUIRED)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "the game stores addresses in 32 bits: build for the Wii (32-bit PowerPC)")
endif()

# devkitPro's libogc: its headers and libraries, and the Wii's machine flags (Wii.cmake may add some; twice is harmless)
if(NOT WII_CLANG_CHECK)
    if(NOT DEFINED ENV{DEVKITPRO})
        set(ENV{DEVKITPRO} /opt/devkitpro)
    endif()
    set(LIBOGC $ENV{DEVKITPRO}/libogc)
    include_directories(SYSTEM ${LIBOGC}/include)
    link_directories(${LIBOGC}/lib/wii)
    add_compile_options(-DGEKKO -mrvl -mcpu=750 -meabi -mhard-float)
    add_link_options(-mrvl -mcpu=750 -meabi -mhard-float)
endif()
add_compile_definitions(MVC2_RAM_BASE=${MVC2_RAM_BASE} MVC2_RAM_SIZE=${MVC2_RAM_SIZE} MVC2_WII HW_RVL)
# PowerPC has fused multiply-add: off, for the same results as the SH-4's; chars signed, enums int-sized, as SHC's
set(HOST_ABI -fno-short-enums)
set(COMMON -ffp-contract=off -fsigned-char ${HOST_ABI})
set(GAME_OPTIONS -std=gnu89 -fwrapv -fno-strict-aliasing -w -O2 -fno-delete-null-pointer-checks
    -include ${PORT}/include/port_prefix.h -fno-zero-initialized-in-bss ${COMMON})
# the game's C at -O3 (-DWII_GAME_O3=OFF for -O2, if a build misbehaves)
option(WII_GAME_O3 "build Capcom's code at -O3" ON)
if(WII_GAME_O3)
    list(REMOVE_ITEM GAME_OPTIONS -O2)
    list(APPEND GAME_OPTIONS -O3 -fno-tree-loop-distribute-patterns)
endif()
if(NOT WII_CLANG_CHECK)
    list(APPEND GAME_OPTIONS -fno-toplevel-reorder)
    # the watchdog in main_wii.c reads the game's call chain when a frame never ends: two extra calls in every function
    # of the game, so off unless asked for (-DWII_CALLCHAIN=ON) to chase a freeze
    option(WII_CALLCHAIN "instrument the game's functions for the watchdog's call chain (slower)" OFF)
    option(WII_PROFILE "sample the game's functions each ms (instruments them, so a little slower)" OFF)
    if(WII_CALLCHAIN OR WII_PROFILE)
        list(APPEND GAME_OPTIONS -finstrument-functions)
    endif()
    # each divw/divwu by 0 gives 0 (wii/port/divzero_as.py runs as gcc's assembler)
    execute_process(COMMAND ${CMAKE_C_COMPILER} -print-prog-name=as OUTPUT_VARIABLE WII_AS OUTPUT_STRIP_TRAILING_WHITESPACE)
    file(WRITE ${CMAKE_BINARY_DIR}/wii_as/as
         "#!/bin/sh\nexec \"${Python3_EXECUTABLE}\" \"${WIIPORT}/divzero_as.py\" \"${WII_AS}\" \"$@\"\n")
    file(CHMOD ${CMAKE_BINARY_DIR}/wii_as/as PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
         WORLD_READ WORLD_EXECUTE)
    add_compile_options(-B${CMAKE_BINARY_DIR}/wii_as/)
    # the rewrite above uses cr7 as its scratch: the compiler must never keep a compare's result there across a division
    # (it did: w > h came out false, w != h true, around a divide in the texture code)
    add_compile_options(-ffixed-cr7)
else()
    add_compile_options(-Wno-incompatible-function-pointer-types -Wno-return-type -Wno-implicit-function-declaration
                        -Wno-int-conversion)
endif()
# the render lists on one thread, as on the 3DS and PSP: rd_sys.h becomes this file's (its guard defined first)
set(WII_FORCE -include ${WIIPORT}/rd_sys_wii.h)
set(HOST_OPTS -O2 -std=gnu17 -fwrapv -fno-strict-aliasing -w ${COMMON} ${WII_FORCE})

# Capcom's modules: the Dreamcast's, with src/dc's in place of their namesakes
file(GLOB ARC_SOURCES ${GAME}/src/*.c)
list(REMOVE_ITEM ARC_SOURCES ${GAME}/src/shl23_00.c ${GAME}/src/at02_scene.c ${GAME}/src/pl_char.c)
list(APPEND ARC_SOURCES ${PORT}/game/shl23_00_host.c ${PORT}/game/at02_scene_host.c ${PORT}/game/pl_char_host.c)
set_source_files_properties(${PORT}/game/shl23_00_host.c ${PORT}/game/at02_scene_host.c ${PORT}/game/pl_char_host.c
                            PROPERTIES INCLUDE_DIRECTORIES ${GAME}/src)
set_source_files_properties(${GAME}/src/main.c PROPERTIES COMPILE_DEFINITIONS main=naomi_main)
file(GLOB DC_ONLY_SOURCES ${GAME}/src/dc/*.c)
list(REMOVE_ITEM DC_ONLY_SOURCES ${GAME}/src/dc/strt2.c)
set(DC_SOURCES ${ARC_SOURCES})
foreach(f ${DC_ONLY_SOURCES})
    get_filename_component(n ${f} NAME)
    list(REMOVE_ITEM DC_SOURCES ${GAME}/src/${n})
endforeach()
list(APPEND DC_SOURCES ${DC_ONLY_SOURCES})

add_library(mvc2_lib OBJECT ${GAME}/src/lib/libnaomi/nlmath.c ${GAME}/src/lib/libnaomi/nlproj.c ${PORT}/nl/nl_work.c
            ${PORT}/nl/nl_matha.c)
target_include_directories(mvc2_lib PRIVATE ${GAME}/src/lib/libnaomi ${GAME}/include ${PORT}/include)
target_compile_options(mvc2_lib PRIVATE ${GAME_OPTIONS})

set(NAOMI_SOURCES
    ${PORT}/naomi/naomi_board.c ${PORT}/sys/fmac_int.c ${PORT}/naomi/naomi_rom.c ${PORT}/naomi/naomi_zip.c
    ${PORT}/naomi/naomi_m1.c ${PORT}/naomi/nl_am.c ${PORT}/nl/nl_xmtr.c ${PORT}/nl/nl_tex.c ${PORT}/nl/nl_lz.c
    ${PORT}/nl/nl_sprite.c ${PORT}/nl/nl_strip.c ${PORT}/nl/nl_fog.c ${PORT}/nl/nl_sys.c ${PORT}/nl/nl_obj.c
    ${PORT}/render/rd.c ${PORT}/render/rd_soft.c)
if(WII_SOUND)
    list(APPEND NAOMI_SOURCES ${PORT}/snd/arm7.c ${PORT}/snd/aica.c ${PORT}/snd/aica_dsp_jit.c ${PORT}/snd/snd_drv.c
         ${PORT}/snd/snd_nl.c ${PORT}/snd/s3l.c)
    set_source_files_properties(${PORT}/snd/arm7.c ${PORT}/snd/aica.c ${PORT}/snd/aica_dsp_jit.c ${PORT}/snd/snd_drv.c
                                ${PORT}/snd/snd_nl.c ${PORT}/snd/s3l.c
                                PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/port/snd_le.h")
else()
    # silent: the game's sound calls are stubbed by gen_host.py, the host's by wii/port/snd_silent.c
    list(APPEND NAOMI_SOURCES ${WIIPORT}/snd_silent.c)
endif()
add_library(mvc2_port OBJECT ${NAOMI_SOURCES})
target_include_directories(mvc2_port PRIVATE ${PORT}/include ${PORT}/sys ${PORT}/render ${PORT}/nl ${PORT}/snd)
set_source_files_properties(${PORT}/naomi/nl_am.c PROPERTIES INCLUDE_DIRECTORIES ${GAME}/include)
# upstream's naomi_map_ram has no Wii branch (it returns 0) and its host_log writes to stderr: both renamed away, the
# Wii's are in start_wii.c and main_wii.c
set_source_files_properties(${PORT}/naomi/naomi_board.c PROPERTIES COMPILE_DEFINITIONS "naomi_map_ram=naomi_map_ram_unused;host_log=host_log_unused")
target_compile_options(mvc2_port PRIVATE ${HOST_OPTS})

add_library(mvc2_dc OBJECT ${PORT}/dc/dc_board.c ${PORT}/dc/dc_gd.c ${PORT}/dc/dc_shinobi.c ${PORT}/dc/dc_adx.c
            ${PORT}/dc/dc_vmu.c ${PORT}/dc/dc_image.c)
target_include_directories(mvc2_dc PRIVATE ${PORT}/include ${GAME}/include ${PORT}/snd)
target_compile_options(mvc2_dc PRIVATE ${HOST_OPTS})

# libchdr (upstream's copy), for a disc image in a CHD
set(CHDR ${PORT}/ext/libchdr)
file(GLOB CHDR_SOURCES ${CHDR}/src/*.c)
add_library(mvc2_chdr STATIC ${CHDR_SOURCES} ${CHDR}/deps/lzma-26.02/src/LzmaDec.c ${CHDR}/deps/miniz-3.1.2/miniz.c
            ${CHDR}/deps/zstd-1.5.7/zstddeclib.c)
target_compile_definitions(mvc2_chdr PRIVATE MINIZ_NO_ARCHIVE_APIS MINIZ_NO_DEFLATE_APIS MINIZ_NO_STDIO MINIZ_NO_TIME
                           WANT_RAW_DATA_SECTOR=0 WANT_SUBCODE=0 VERIFY_BLOCK_CRC=0 LOWRAM_TARGET=0)
target_compile_options(mvc2_chdr PRIVATE -O2 -w ${COMMON})

add_library(mvc2_sys OBJECT ${WIIPORT}/coro_ppc.c ${WIIPORT}/divzero_ppc.c)
target_include_directories(mvc2_sys PRIVATE ${PORT}/include ${PORT}/sys)
target_compile_options(mvc2_sys PRIVATE -O2 -std=gnu17 -w ${COMMON})
add_library(mvc2_span_begin OBJECT ${PORT}/game/span_begin.c)
add_library(mvc2_span_end OBJECT ${PORT}/game/span_end.c)

# the program: as upstream's mvc2_program (fmac.py rewrite, gen_host.py, ld -r, objcopy), for NAME dc
set(GEN ${CMAKE_BINARY_DIR}/gen)
set(OUT ${GEN}/dc)
set(SITES ${PORT}/data/fmac_dc.tsv)
set(EDITS ${PORT}/data/arg_order.tsv ${PORT}/data/board_reads.tsv)
file(STRINGS ${SITES} ROWS)
foreach(e ${EDITS})
    file(STRINGS ${e} MORE)
    list(APPEND ROWS ${MORE})
endforeach()
list(TRANSFORM ROWS REPLACE "	.*" "")
set(SOURCES)
foreach(s ${DC_SOURCES})
    get_filename_component(stem ${s} NAME_WE)
    get_filename_component(dir ${s} DIRECTORY)
    string(REGEX REPLACE "_host$" "" module ${stem})
    if(module IN_LIST ROWS)
        set(from ${s})
        if(NOT module STREQUAL stem)
            set(from ${GAME}/src/${module}.c)
        endif()
        add_custom_command(OUTPUT ${OUT}/fmac/${module}.c
            COMMAND Python3::Interpreter ${PORT}/tools/fmac.py rewrite ${SITES} ${from} ${OUT}/fmac/${module}.c ${EDITS}
            DEPENDS ${from} ${SITES} ${EDITS} ${PORT}/tools/fmac.py)
        if(NOT module STREQUAL stem)
            add_custom_command(OUTPUT ${OUT}/fmac/${stem}.c
                COMMAND ${CMAKE_COMMAND} -E copy ${s} ${OUT}/fmac/${stem}.c
                DEPENDS ${s} ${OUT}/fmac/${module}.c)
        endif()
        set_source_files_properties(${OUT}/fmac/${stem}.c PROPERTIES INCLUDE_DIRECTORIES "${dir};${GAME}/src")
        set(s ${OUT}/fmac/${stem}.c)
    endif()
    list(APPEND SOURCES ${s})
endforeach()
add_library(dc_game OBJECT ${SOURCES})
target_include_directories(dc_game PRIVATE ${GAME}/include ${PORT}/include)
target_compile_options(dc_game PRIVATE ${GAME_OPTIONS})
target_compile_definitions(dc_game PRIVATE TARGET_DC BUILD_DATE=20000529)

set(HOST_DIRS ${CMAKE_BINARY_DIR}/CMakeFiles/mvc2_port.dir ${CMAKE_BINARY_DIR}/CMakeFiles/mvc2_lib.dir
              ${CMAKE_BINARY_DIR}/CMakeFiles/mvc2_dc.dir)
add_custom_command(OUTPUT ${OUT}/host_data.c ${OUT}/host_stubs.c ${OUT}/host_defsyms.rsp ${OUT}/host_rename.txt
    COMMAND Python3::Interpreter ${PORT}/tools/gen_host.py ${GAME} ${CMAKE_NM} ${OUT}
            ${CMAKE_BINARY_DIR}/CMakeFiles/dc_game.dir ${HOST_DIRS} --program=dc --prefix=dc
            --ram-base=${MVC2_RAM_BASE}
    DEPENDS dc_game mvc2_port mvc2_lib mvc2_dc $<TARGET_OBJECTS:dc_game> $<TARGET_OBJECTS:mvc2_port>
            $<TARGET_OBJECTS:mvc2_lib> $<TARGET_OBJECTS:mvc2_dc> ${PORT}/tools/gen_host.py ${PORT}/data/stub_values.tsv
            ${GAME}/symbols.txt ${GAME}/symbols_dc.txt ${GAME}/mvc2.sub ${GAME}/mvc2dc.sub ${GAME}/pointers.tsv
            ${GAME}/pointers_dc.tsv
    COMMENT "Finding what the Dreamcast program uses that nothing defines")
add_library(dc_gen OBJECT ${OUT}/host_data.c ${OUT}/host_stubs.c ${PORT}/game/program.c)
target_include_directories(dc_gen PRIVATE ${PORT}/include)
target_compile_options(dc_gen PRIVATE -w ${COMMON})
target_compile_definitions(dc_gen PRIVATE PROGRAM=dc_program)
file(GENERATE OUTPUT ${OUT}/objects.rsp
     CONTENT "$<TARGET_OBJECTS:mvc2_span_begin>\n$<JOIN:$<TARGET_OBJECTS:dc_game>,\n>\n$<JOIN:$<TARGET_OBJECTS:dc_gen>,\n>\n$<TARGET_OBJECTS:mvc2_span_end>\n")
# ld -r -d: gcc's driver for devkitPPC, ld.lld itself for the clang check
set(RELOC_LINK ${CMAKE_C_COMPILER} -r -nostdlib)
set(RELOC_D -Wl,-d)
if(WII_CLANG_CHECK)
    set(RELOC_LINK ld.lld -m elf32ppc -r)
    set(RELOC_D -d)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/dc.o
    COMMAND ${RELOC_LINK} ${RELOC_D} @${OUT}/objects.rsp -o ${OUT}/all.o
    COMMAND ${CMAKE_OBJCOPY} --redefine-syms=${OUT}/host_rename.txt -G dc_program ${OUT}/all.o ${CMAKE_BINARY_DIR}/dc.o
    DEPENDS dc_game dc_gen $<TARGET_OBJECTS:dc_game> $<TARGET_OBJECTS:dc_gen> mvc2_span_begin mvc2_span_end
            $<TARGET_OBJECTS:mvc2_span_begin> $<TARGET_OBJECTS:mvc2_span_end> ${OUT}/host_rename.txt ${OUT}/objects.rsp
    COMMENT "Making the Dreamcast program one relocatable")

# the host's layers as one relocatable too (as upstream's mvc2_executable), spans renamed host_span_*
set(HOST_RSP ${GEN}/mvc2dc_host.rsp)
file(GENERATE OUTPUT ${HOST_RSP} CONTENT
     "$<TARGET_OBJECTS:mvc2_span_begin>\n$<JOIN:$<TARGET_OBJECTS:mvc2_port>,\n>\n$<JOIN:$<TARGET_OBJECTS:mvc2_lib>,\n>\n$<JOIN:$<TARGET_OBJECTS:mvc2_dc>,\n>\n$<TARGET_OBJECTS:mvc2_span_end>\n")
set(RENAME)
foreach(s data_begin data_end bss_begin bss_end)
    list(APPEND RENAME --redefine-sym span_${s}=host_span_${s})
endforeach()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/mvc2dc_host.o
    COMMAND ${RELOC_LINK} @${HOST_RSP} -o ${GEN}/mvc2dc_host_all.o
    COMMAND ${CMAKE_OBJCOPY} ${RENAME} ${GEN}/mvc2dc_host_all.o ${CMAKE_BINARY_DIR}/mvc2dc_host.o
    DEPENDS mvc2_port mvc2_lib mvc2_dc mvc2_span_begin mvc2_span_end $<TARGET_OBJECTS:mvc2_port>
            $<TARGET_OBJECTS:mvc2_lib> $<TARGET_OBJECTS:mvc2_dc> ${HOST_RSP}
    COMMENT "Making the host's layers one relocatable")
add_custom_target(pipeline ALL DEPENDS ${CMAKE_BINARY_DIR}/dc.o ${CMAKE_BINARY_DIR}/mvc2dc_host.o mvc2_chdr)

execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/gen_swap.py ${GAME} ${OUT}/host_swap.c
                RESULT_VARIABLE swap_ok ERROR_VARIABLE swap_msg)
if(NOT swap_ok EQUAL 0)
    message(FATAL_ERROR "gen_swap.py failed: ${swap_msg}")
endif()
message(STATUS "program image tables: ${swap_msg}")
if(NOT WII_PIPELINE_ONLY AND EXISTS ${WIIPORT}/main_wii.c)
    set_source_files_properties(${CMAKE_BINARY_DIR}/dc.o ${CMAKE_BINARY_DIR}/mvc2dc_host.o
                                PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    add_executable(mvc2wii ${CMAKE_BINARY_DIR}/dc.o ${CMAKE_BINARY_DIR}/mvc2dc_host.o $<TARGET_OBJECTS:mvc2_sys>
                   ${PORT}/sys/restart.c ${WIIPORT}/main_wii.c ${WIIPORT}/start_wii.c ${WIIPORT}/swap_wii.c ${OUT}/host_swap.c)
    option(WII_GX "draw with the GPU (GX) instead of the software renderer" ON)
    if(WII_GX)
        target_sources(mvc2wii PRIVATE ${WIIPORT}/rd_gx.c ${WIIPORT}/rd_order.c)
        target_compile_definitions(mvc2wii PRIVATE WII_GX)
    endif()
    if(WII_SOUND)
        target_sources(mvc2wii PRIVATE ${WIIPORT}/wii_audio.c)
        target_compile_definitions(mvc2wii PRIVATE WII_SOUND)
    endif()
    target_sources(mvc2wii PRIVATE ${WIIPORT}/wii_reader.c)
    target_include_directories(mvc2wii PRIVATE ${PORT}/include ${PORT}/render ${PORT}/snd ${WIIPORT})
    execute_process(COMMAND git -C ${CMAKE_CURRENT_LIST_DIR} rev-parse --short HEAD OUTPUT_VARIABLE MVC2_BUILD_ID OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(MVC2_BUILD_ID)
        set_source_files_properties(${WIIPORT}/main_wii.c PROPERTIES COMPILE_DEFINITIONS "MVC2_BUILD_ID=\"${MVC2_BUILD_ID}\"")
    endif()
    if(WII_PROFILE)
        target_compile_definitions(mvc2wii PRIVATE WII_PROFILE)
    endif()
    target_compile_definitions(mvc2wii PRIVATE MVC2_DC)
    target_compile_options(mvc2wii PRIVATE ${HOST_OPTS})
    target_link_options(mvc2wii PRIVATE @${OUT}/host_defsyms.rsp -Wl,--wrap=memcpy -Wl,--wrap=free)
    set_property(TARGET mvc2wii APPEND PROPERTY LINK_DEPENDS ${OUT}/host_defsyms.rsp)
    target_link_libraries(mvc2wii PRIVATE mvc2_chdr wiiuse bte fat ogc m)
    if(COMMAND ogc_create_dol)
        ogc_create_dol(mvc2wii)
    else()
        find_program(ELF2DOL elf2dol HINTS $ENV{DEVKITPRO}/tools/bin REQUIRED)
        add_custom_command(TARGET mvc2wii POST_BUILD COMMAND ${ELF2DOL} $<TARGET_FILE:mvc2wii> ${CMAKE_BINARY_DIR}/mvc2wii.dol)
    endif()
endif()
