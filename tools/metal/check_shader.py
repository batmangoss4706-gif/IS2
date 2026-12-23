#!/usr/bin/env python3
"""Compiles the GS shader with plain clang, address spaces included, so mistakes show up on
a machine without Metal's compiler. check_shader.py --extract OUT only writes the MSL out."""
import re, subprocess, sys, tempfile, os
here = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(here, '../../core/src/gs_metal_shader.h')).read()
msl = src[src.index('R"MSL(') + 6: src.index(')MSL"')]
if len(sys.argv) > 2 and sys.argv[1] == '--extract':
    open(sys.argv[2], 'w').write(msl); sys.exit()
msl = msl.replace('#include <metal_stdlib>', '').replace('using namespace metal;', '')
msl = re.sub(r'#if __METAL_VERSION__.*?#endif', '', msl, flags=re.S)
msl = msl.replace('constant uint kFeatures [[function_constant(0)]];', 'constant uint kFeatures = 0;')
msl = re.sub(r'\[\[[^\]]*\]\]', '', msl)
pre = '''
typedef unsigned uint; typedef unsigned char uchar; typedef unsigned long ulong;
#define device __attribute__((address_space(1)))
#define constant __attribute__((address_space(2))) const
#define threadgroup __attribute__((address_space(3)))
#define thread
#define kernel
#define vertex
#define fragment
typedef float float4 __attribute__((ext_vector_type(4)));
#define float4(a, b, c, d) (float4){a, b, c, d}
typedef uint uint2 __attribute__((ext_vector_type(2))); typedef uint uint4 __attribute__((ext_vector_type(4)));
typedef uchar uchar4 __attribute__((ext_vector_type(4)));
struct atomic_uint { uint v; };
enum memory_order { memory_order_relaxed }; enum class mem_flags { mem_threadgroup };
#define A(S) uint atomic_load_explicit(const S atomic_uint*, memory_order); void atomic_store_explicit(S atomic_uint*, uint, memory_order); \\
  uint atomic_fetch_or_explicit(S atomic_uint*, uint, memory_order); uint atomic_fetch_and_explicit(S atomic_uint*, uint, memory_order);
A(device) A(threadgroup)
void threadgroup_barrier(mem_flags);
float floor(float); uint ctz(uint); int min(int, int); uint min(uint, uint); int max(int, int); uint max(uint, uint);
namespace precise { float divide(float, float); }
template <class T> T as_type(uint);
template <class V> struct vecOf;
#define uint4(x) __builtin_convertvector(x, ::uint4)
'''
# const constant would be doubled by the macro
msl = msl.replace('constant RasterInfo&', '__attribute__((address_space(2))) const RasterInfo&')
msl = msl.replace('constant RunInfo&', '__attribute__((address_space(2))) const RunInfo&')
with tempfile.NamedTemporaryFile('w', suffix='.cpp', delete=False) as f: f.write(pre + msl)
r = subprocess.run(['clang++', '-std=c++17', '-fsyntax-only', '-Wall', '-Wno-unknown-attributes', '-Wno-ignored-attributes', '-Wno-unused', '-Wno-c++11-narrowing', f.name])
os.unlink(f.name); print('shader ok' if r.returncode == 0 else 'shader has errors'); sys.exit(r.returncode)
