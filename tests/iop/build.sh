#!/bin/sh
# Rebuilds cputest.bin (needs llvm-mc and ld.lld).
set -e
cd "$(dirname "$0")"
llvm-mc -triple=mipsel -mcpu=mips1 -filetype=obj cputest.s -o /tmp/iop_cputest.o
ld.lld -m elf32ltsmip -Ttext=0x10000 -e _start /tmp/iop_cputest.o -o /tmp/iop_cputest.elf
llvm-objcopy -O binary --only-section=.text /tmp/iop_cputest.elf cputest.bin
