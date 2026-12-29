#!/bin/bash
# Compiles the core for the phone's kind of chip with Linux' clang, without linking: finds mistakes in the parts that
# only exist there (NEON) before a Mac is asked for. Not checked: Swift, Objective-C, achievements.cpp (needs rcheevos).
cd "$(dirname "$0")/.." || exit 1
v=$(ls /usr/include/c++ | sort -n | tail -1); h=/usr/include/x86_64-linux-gnu
s=$(mktemp -d); mkdir -p $s/gnu $s/bits; : > $s/gnu/stubs.h
printf '#define __WORDSIZE 64\n#define __WORDSIZE_TIME64_COMPAT32 0\n#define __SYSCALL_WORDSIZE 64\n' > $s/bits/wordsize.h
bad=0; n=0
for f in core/src/*.cpp; do
  [ $f = core/src/achievements.cpp ] && continue
  n=$((n+1))
  clang++ --target=aarch64-linux-gnu -std=c++17 -O1 -isystem $s -isystem /usr/include/c++/$v -isystem $h/c++/$v -isystem $h \
    -Icore/include -Icore/src -S -o /dev/null $f 2> $s/log || { echo "FAIL $f"; grep error $s/log | head -5; bad=1; }
done
[ $bad = 0 ] && echo "$n files compile for arm64"
exit $bad
