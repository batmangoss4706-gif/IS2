#!/bin/sh
# Builds ps2run with the Metal kernel run on the CPU (for checking the GPU path without
# a Mac): tools/gpu_emu/build.sh OUT_DIR  ->  OUT_DIR/ps2run_gpuemu  (run with PS2_GPU=1)
set -e
here=$(cd "$(dirname "$0")/../.." && pwd); out=${1:-/tmp/gpuemu}; mkdir -p "$out"
python3 "$here/tools/gpu_emu/make_emu.py" "$here/core/src/gs_metal_shader.h" "$out/gs_kernel_emu.h"
g++ -std=c++17 -O2 -ffp-contract=off -fno-fast-math -pthread -I"$here/core/include" -I"$out" \
    "$here"/core/src/*.cpp "$here/tools/gpu_emu/gpu_emu.cpp" "$here/tools/ps2run.cpp" -o "$out/ps2run_gpuemu"
g++ -std=c++17 -O2 -ffp-contract=off -fno-fast-math -pthread -w -I"$here/core/include" -I"$out" \
    "$here"/core/src/*.cpp "$here/tools/gpu_emu/gpu_emu.cpp" "$here/tools/gpu_emu/scene.cpp" -o "$out/scene"
