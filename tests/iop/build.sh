#!/bin/sh
# Rebuilds cputest.bin (needs llvm-mc and ld.lld).
set -e
cd "$(dirname "$0")"
llvm-mc -triple=mipsel -mcpu=mips1 -filetype=obj cputest.s -o /tmp/iop_cputest.o
ld.lld -m elf32ltsmip -Ttext=0x10000 -e _start /tmp/iop_cputest.o -o /tmp/iop_cputest.elf
llvm-objcopy -O binary --only-section=.text /tmp/iop_cputest.elf cputest.bin
clang --target=mipsel-unknown-none-elf -march=mips1 -mabi=32 -O1 -msoft-float -ffreestanding -fno-builtin -fno-pic -mno-abicalls -G0 -w -c libs.c -o /tmp/iop_libs.o
clang --target=mipsel-unknown-none-elf -march=mips1 -mabi=32 -msoft-float -mno-abicalls -c imports.s -o /tmp/iop_imports.o
ld.lld -m elf32ltsmip -Ttext=0 -n -z max-page-size=16 --emit-relocs -e _start /tmp/iop_libs.o /tmp/iop_imports.o -o /tmp/iop_libs.elf
python3 mkirx.py /tmp/iop_libs.elf libs.irx test_libs
