#!/bin/sh
# Builds and runs P6 Overlay Sort's tests: SortMath, and the real plugin class
# with its real shaders rendered offscreen in a CGL context -- no Resolume, no
# window. PNG snapshots land in build/tests/, GPU timings are printed at the
# end. Usage: tools/run_tests.sh
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
FFGL="$HERE/../vendor/ffgl/source/lib"
mkdir -p "$OUT"
if [ ! -f "$SDK" ]; then
	echo "  (building the FFGL SDK once)"
	cmake -S "$HERE" -B "$HERE/build" >/dev/null
	cmake --build "$HERE/build" >/dev/null 2>&1
fi
# 2>/dev/null-free on purpose for errors; the OpenGL deprecation noise is
# silenced with -Wno-deprecated-declarations instead.
clang++ -std=c++17 -g -O1 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
	-fsanitize=undefined -fno-sanitize-recover=undefined \
	-I"$HERE/src" -I"$FFGL" \
	-DPIXELSORT_PROFILE -DPIXELSORT_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_pixelsort.cpp" "$HERE/src/PixelSortPlugin.cpp" "$HERE/src/SortMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation -framework ImageIO -framework CoreGraphics \
	-o "$OUT/test_pixelsort"
"$OUT/test_pixelsort"
