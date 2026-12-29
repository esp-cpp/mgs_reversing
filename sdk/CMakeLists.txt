# Metal Gear Solid (this decompilation, on psyz) as an emulator-SDK core: one
# file, mgs.core, which runs on any firmware with the SDK (esp-cpp/emu-sdk 1.9:
# FreeRTOS's task calls, spinlocks and timers for the port, the board's 2D
# fills, the memory card in the firmware's saves folder). For the ESP32-P4
# (tab5-emu) and the ESP32-S3 (esp-box-emu), by the toolchain file.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/mgs.core
#
# psyz (esp-cpp/psyz) is looked for next to this repository: -DPSYZ_DIR=...
cmake_minimum_required(VERSION 3.20)
project(mgs-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

get_filename_component(MGS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(PSYZ_DIR "${MGS_ROOT}/../psyz" CACHE PATH "the esp-cpp/psyz checkout")
set(MGS_START_STAGE "title" CACHE STRING "the stage to begin in (a test: s00a is the dock)")
set(PSYZ ${PSYZ_DIR}/psyz)
set(PSYQ ${PSYZ_DIR}/decomp)
if(NOT EXISTS ${PSYZ}/src/psyz/libgpu.c)
  message(FATAL_ERROR "psyz is not in ${PSYZ_DIR}: git submodule update --init, or -DPSYZ_DIR=<the psyz checkout>")
endif()

file(GLOB_RECURSE SRC_GAME ${MGS_ROOT}/source/*.c)
list(FILTER SRC_GAME EXCLUDE REGEX "/overlays/")
list(FILTER SRC_GAME EXCLUDE REGEX "/contrib/")
list(FILTER SRC_GAME EXCLUDE REGEX "/stagevr/")
list(FILTER SRC_GAME EXCLUDE REGEX "/snake_vr/")
list(FILTER SRC_GAME EXCLUDE REGEX "/stage/")
list(APPEND SRC_GAME ${MGS_ROOT}/source/stage/_stage.c ${MGS_ROOT}/port/stage_union.c)
set(SRC_OVERLAYS)
foreach(ovl s07a s11e s11i d18ar s08br s19br)
  file(GLOB OVL_SRC ${MGS_ROOT}/source/overlays/${ovl}/*.c)
  list(APPEND SRC_OVERLAYS ${OVL_SRC})
endforeach()
file(GLOB SRC_PSYZ ${PSYZ}/src/psyz/*.c)
list(FILTER SRC_PSYZ EXCLUDE REGEX "libgte_hw_sqrt")
list(FILTER SRC_PSYZ EXCLUDE REGEX "libsn")
include(${CMAKE_CURRENT_LIST_DIR}/psyq_sources.cmake)
set(SRC_PSYQ ${GAME_SOURCE_FILES_PSYQ})
foreach(extra libspu/s_ini.c libspu/s_crwa.c libspu/s_gva.c libspu/s_i.c libspu/s_ih.c libspu/s_snv.c libpress/dec.c)
  if(EXISTS ${PSYQ}/src/${extra})
    list(APPEND SRC_PSYQ ${PSYQ}/src/${extra})
  endif()
endforeach()
list(REMOVE_DUPLICATES SRC_PSYQ)
# (port/stage_stubs.c stands in for these: an archive's link never pulls them
# in, a core's object link would see both)
list(FILTER SRC_PSYQ EXCLUDE REGEX "/libsnd/(ssinit|vm_init|vm_f)\\.c$")
set(SRC_PORT
  ${MGS_ROOT}/port/psyz_port.c ${MGS_ROOT}/port/psyq_compat.c ${MGS_ROOT}/port/soft_render.c
  ${MGS_ROOT}/port/platform_headless.c ${MGS_ROOT}/port/stage_stubs.c ${MGS_ROOT}/port/spu_compat.c
  ${MGS_ROOT}/port/esp32_threads.c ${MGS_ROOT}/port/esp32_context.c ${MGS_ROOT}/port/esp32_vblank.c ${MGS_ROOT}/port/esp32_text.c
  ${MGS_ROOT}/port/esp32_arena.c ${MGS_ROOT}/port/virtual_cd.c)
set(MGS_C_SRCS ${SRC_GAME} ${SRC_OVERLAYS} ${SRC_PORT} ${SRC_PSYZ} ${SRC_PSYQ})

set_source_files_properties(${MGS_C_SRCS} PROPERTIES
  COMPILE_OPTIONS
    "-std=gnu17;-w;-fno-strict-aliasing;-fjump-tables;-ftree-switch-conversion;-Wno-error;-Wno-incompatible-pointer-types;-Wno-int-conversion;-Wno-implicit-function-declaration;-Wno-builtin-declaration-mismatch;-Wno-return-mismatch;-include;string.h;-include;gtemac.h;-include;${MGS_ROOT}/port/mgs_printf.h"
  COMPILE_DEFINITIONS
    "INTEGRAL;__psyz;VERSION_PC;NON_MATCHING;PERMUTER;HARD_LINK;_internal_version_us;MGS_START_STAGE=\"${MGS_START_STAGE}\";MGS_THREAD_STACK_CAPS=MALLOC_CAP_SPIRAM;MGS_PORT_TASK_STACK_CAPS=MALLOC_CAP_SPIRAM;MGS_CODEC_SCREEN=1")
set_property(SOURCE ${SRC_PSYQ} APPEND PROPERTY COMPILE_OPTIONS "-include;${PSYZ}/include/common.h;-include;stdio.h")
set_property(SOURCE ${MGS_ROOT}/port/soft_render.c APPEND PROPERTY COMPILE_DEFINITIONS "SOFT_RASTER_IRAM=")
set_property(SOURCE ${MGS_ROOT}/port/soft_render.c APPEND PROPERTY COMPILE_OPTIONS "-O3;-fomit-frame-pointer")
set_property(SOURCE ${MGS_ROOT}/source/main/main.c APPEND PROPERTY COMPILE_DEFINITIONS "main=mgs_main")

set(CHIP_SOURCES)
set(FAST)
if(EMU_SDK_TARGET STREQUAL "esp32s3")
  # 8 MB of PSRAM, and internal RAM for some 43 KB of code (if there is not enough for
  # all that a core asks for, none of it goes there: the loader's log says so):
  # - textures as large as in VRAM (FRONT_PACKED), and their loops, in assembler,
  #   in internal RAM; smaller arenas for the drawing, whose stacks are internal RAM
  # - what the game and the sound do most is in internal RAM, too
  # - 128 KB read ahead of the disc files
  set_property(SOURCE ${MGS_ROOT}/port/soft_render.c ${PSYZ}/src/psyz/libgpu.c ${MGS_ROOT}/port/esp32_vblank.c
    APPEND PROPERTY COMPILE_DEFINITIONS
    "FRONT_PACKED=1;FRONT_FAST=EMU_SDK_FAST_CODE;FRONT_ARENA=0x6000u;HELPER_ARENA=0x3800u;PSYZ_NO_CENSUS=1;PSYZ_RASTER_STACK=(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)")
  set_property(SOURCE ${MGS_ROOT}/port/virtual_cd.c APPEND PROPERTY COMPILE_DEFINITIONS "PF_SECTORS=64")
  set(FAST FAST_CODE_SOURCES ${PSYZ}/src/psyz/libgte.c ${PSYZ}/src/psyz/psyz_spu.c)
  foreach(f trans bound shade divide sort screen)
    list(APPEND FAST ${MGS_ROOT}/source/libdg/${f}.c)
  endforeach()
else()
  list(APPEND CHIP_SOURCES "${CMAKE_CURRENT_LIST_DIR}/bgr555.S")
endif()

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(mgs
  VERSION "${version}"
  COMPAT
  ESPP logger task
  # (the game's statics between the markers: mgs_statics_*.c, first and last)
  SOURCES "${CMAKE_CURRENT_LIST_DIR}/mgs_statics_begin.c" ${MGS_C_SRCS}
          "${CMAKE_CURRENT_LIST_DIR}/mgs_statics_end.c"
          "${CMAKE_CURRENT_LIST_DIR}/mgs.cpp" "${CMAKE_CURRENT_LIST_DIR}/mgs_platform.cpp"
          "${CMAKE_CURRENT_LIST_DIR}/mgs_core.cpp" "${CMAKE_CURRENT_LIST_DIR}/bgr555.cpp" ${CHIP_SOURCES}
  ${FAST}
  INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include" "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/shim"
               ${MGS_ROOT}/source ${MGS_ROOT}/source/include ${PSYZ}/include ${PSYZ}/src
  DEFINITIONS CONFIG_MGS_ENGINE=1 CONFIG_MGS_PPA_FILL=1 PSYZ_SOFT_FRONT=1
              "CONFIG_MGS_START_STAGE=\"${MGS_START_STAGE}\"" "MGS_CORE_VERSION=\"${version}\""
  OPTIONS $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
