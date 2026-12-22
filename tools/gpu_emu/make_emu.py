#!/usr/bin/env python3
"""Turns the Metal GS kernel (core/src/gs_metal_shader.h) into plain C++ so the exact
shader code can be run and checked on a machine without Metal (see gpu_emu.cpp)."""
import re, sys
src = open(sys.argv[1]).read()
msl = src[src.index('R"MSL(') + 6: src.index(')MSL"')]
msl = msl.replace('#include <metal_stdlib>', '').replace('using namespace metal;', '')
msl = re.sub(r'#if __METAL_VERSION__.*?#endif', '', msl, flags=re.S)
msl = msl.replace('constant uint kFeatures [[function_constant(0)]];', 'static uint kFeatures = ~0u;')
msl = re.sub(r'^constant ', 'static const ', msl, flags=re.M)
msl = msl[:msl.index('// KERNELS')]                    # gpu_emu.cpp has its own version of those loops
msl = re.sub(r'\[\[[^\]]*\]\]', '', msl)
msl = msl.replace('device atomic_uint*', 'atomic_uint*').replace('device const ', 'const ').replace('device ', '')
msl = msl.replace('thread Pix&', 'Pix&')
prelude = r'''
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
namespace gpuemu {
typedef uint32_t uint; typedef uint8_t uchar; typedef uint64_t ulong;
typedef uint32_t atomic_uint;
enum { memory_order_relaxed };
inline void atomic_fetch_and_explicit(atomic_uint* p, uint v, int) { *p &= v; }
inline void atomic_fetch_or_explicit(atomic_uint* p, uint v, int) { *p |= v; }
using std::floor; using std::min; using std::max;
struct uint4 {
    uint x, y, z, w;
    uint4(uint a = 0, uint b = 0, uint c = 0, uint d = 0) : x(a), y(b), z(c), w(d) {}
    friend uint4 operator*(uint4 a, uint s) { return {a.x * s, a.y * s, a.z * s, a.w * s}; }
    friend uint4 operator+(uint4 a, uint4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
    friend uint4 operator+(uint4 a, uint s) { return {a.x + s, a.y + s, a.z + s, a.w + s}; }
    friend uint4 operator>>(uint4 a, int s) { return {a.x >> s, a.y >> s, a.z >> s, a.w >> s}; }
};
struct uchar4 { uchar x, y, z, w; operator uint4() const { return {x, y, z, w}; } };
template <typename T> inline T as_type(uint v) { T t; std::memcpy(&t, &v, 4); return t; }
struct uint2 { uint x, y; };
namespace precise { inline float divide(float a, float b) { return a / b; } }
'''
open(sys.argv[2], 'w').write(prelude + msl + '\n} // namespace gpuemu\n')
