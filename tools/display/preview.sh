#!/bin/sh
# Runs the display shader (ios/PS2Mobile/DisplayShader.h) on the CPU:
#   tools/display/preview.sh IN.ppm OUT.ppm WIDTH HEIGHT [SHARP 0..1] [MODE full|nosmooth|blocky|retro1..6 [AMOUNT [TIME]]]
set -e
here=$(cd "$(dirname "$0")/../.." && pwd); exe=/tmp/ps2_display_preview
if [ ! -x $exe ] || [ "$here/ios/PS2Mobile/DisplayShader.h" -nt $exe ] || [ "$here/tools/display/preview.cpp" -nt $exe ]; then
  python3 - "$here/ios/PS2Mobile/DisplayShader.h" > /tmp/ps2_display_msl.h <<'P'
import sys
s = open(sys.argv[1]).read()
print(s[s.index('// PICTURE'):s.index('// ENTRY POINTS')])
P
  clang++ -std=c++17 -O2 -w -I/tmp "$here/tools/display/preview.cpp" -o $exe
fi
exec $exe "$@"
