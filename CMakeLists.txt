cmake_minimum_required(VERSION 3.16)
project(ps2ios_core CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(ps2core STATIC core/src/bus.cpp core/src/ee.cpp core/src/system.cpp core/src/disc.cpp core/src/packed.cpp core/src/mods.cpp core/src/ee_mmi.cpp core/src/ee_fast.cpp core/src/kernel.cpp core/src/boot.cpp core/src/timers.cpp core/src/vu0.cpp core/src/threads.cpp core/src/gs.cpp core/src/dmac.cpp
  core/src/vuthread.cpp core/src/gs_gpu_null.cpp core/src/gfxrec.cpp core/src/vu.cpp core/src/vu_fast.cpp core/src/ipu.cpp core/src/iop.cpp
    core/src/iop_kernel.cpp
    core/src/iop_libs.cpp
    core/src/spu2.cpp
    core/src/iop_libsd.cpp
    core/src/memcard.cpp core/src/sio2.cpp core/src/savestate.cpp)
target_include_directories(ps2core PUBLIC core/include)
target_compile_options(ps2core PRIVATE -Wall -Wextra)
# As in the app: no fused multiply-add, whose last digit differs from the PS2 maths done in steps.
target_compile_options(ps2core PUBLIC -ffp-contract=off)

add_executable(ps2run tools/ps2run.cpp)
target_link_libraries(ps2run ps2core)

add_executable(r5900_unit tests/r5900_unit.cpp)
target_link_libraries(r5900_unit ps2core)
add_executable(ipu_unit tests/ipu_unit.cpp)
add_executable(iop_unit tests/iop_unit.cpp)
target_link_libraries(iop_unit ps2core)
target_link_libraries(ipu_unit ps2core)
add_executable(ipu_stream_check tests/ipu_stream_check.cpp)
target_link_libraries(ipu_stream_check ps2core)
add_executable(iop_modules tools/iop_modules.cpp)
target_link_libraries(iop_modules ps2core)
add_executable(autotest tools/autotest.cpp)
target_link_libraries(autotest ps2core)
add_executable(spu2_unit tests/spu2_unit.cpp)
target_link_libraries(spu2_unit ps2core)
add_executable(memcard_unit tests/memcard_unit.cpp)
target_link_libraries(memcard_unit ps2core)
add_executable(hle_unit tests/hle_unit.cpp)
target_link_libraries(hle_unit ps2core)
add_executable(ee_block_unit tests/ee_block_unit.cpp)
target_link_libraries(ee_block_unit ps2core)
add_executable(iop_libs_unit tests/iop_libs_unit.cpp)
target_link_libraries(iop_libs_unit ps2core)
add_executable(packed_unit tests/packed_unit.cpp)
target_link_libraries(packed_unit ps2core)
add_executable(mods_unit tests/mods_unit.cpp)
target_link_libraries(mods_unit ps2core)
add_executable(state_unit tests/state_unit.cpp)
target_link_libraries(state_unit ps2core)
