#!/bin/sh
# Zgradi tools/glass_tool in požene teste brez Arene. Uporaba: tools/run_tests.sh [bench]
set -e
# SANITIZE="-g -fsanitize=undefined" ali "-g -fsanitize=thread" za iskanje napak. ASan na macOS 26 obtiči pred
# main; za pomnilnik poženi build/tests/glass_tool z DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
mkdir -p "$OUT"
if [ ! -f "$SDK" ]; then
	# Izpis gradnje pokažemo samo, če spodleti
	if ! { cmake -S "$HERE" -B "$HERE/build" && cmake --build "$HERE/build"; } >"$OUT/build.log" 2>&1; then
		cat "$OUT/build.log"
		exit 1
	fi
fi
clang++ -std=c++17 -O2 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
	-I"$HERE/src" -isystem "$HERE/vendor/nanosvg" -I"$HERE/../vendor/ffgl/source/lib" -DGLASS_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" $SANITIZE \
	"$HERE/tools/glass_tool.cpp" "$HERE/src/GlassPlugin.cpp" "$HERE/src/ShapeFile.cpp" "$HERE/src/PlatformMac.cpp" "$HERE/tools/gl_context_mac.cpp" "$HERE/src/Chase.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation -framework CoreGraphics -framework ImageIO -o "$OUT/glass_tool"
"$OUT/glass_tool" "${1:-test}"
