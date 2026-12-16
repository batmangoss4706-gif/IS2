#!/bin/sh
# Builds a homebrew test ELF with stock clang (no PS2 toolchain needed).
#   sdk/build.sh out.elf source.c [more.c] [-mabi=n32]
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$1; shift
ABI=-mabi=32
srcs=""
DEFS=""
for a in "$@"; do case $a in -mabi=*) ABI=$a ;; -D*) DEFS="$DEFS $a" ;; *) srcs="$srcs $a" ;; esac; done
CFLAGS="--target=mipsel-unknown-none-elf -march=mips2 $ABI -mfp32 -O2 -ffreestanding -fno-builtin -nostdlib \
  -fno-pic -mno-abicalls -G0 -fno-stack-protector -mhard-float -I$here"
[ "$ABI" = "-mabi=n32" ] && CFLAGS="--target=mips64el-unknown-none-elf -march=mips3 $ABI -O2 -ffreestanding -fno-builtin -nostdlib -fno-pic -mno-abicalls -G0 -fno-stack-protector -msoft-float -I$here"
clang $CFLAGS -c "$here/crt0.S" -o /tmp/crt0.$$.o
clang $CFLAGS -c "$here/minilibc.c" -o /tmp/minilibc.$$.o
objs=""
for s in $srcs; do o=/tmp/$(basename "$s").$$.o; clang $CFLAGS $DEFS -c "$s" -o "$o"; objs="$objs $o"; done
ld.lld -T "$here/link.ld" -static /tmp/crt0.$$.o $objs /tmp/minilibc.$$.o -o "$out"
rm -f /tmp/*.$$.o
