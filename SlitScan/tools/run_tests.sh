#!/bin/sh
# Builds and runs P6 Overlay Slit's tests: SlitMath, and the real plugin class
# with its real shaders rendered offscreen in a CGL context -- no Resolume, no
# window. PNG snapshots land in build/tests/. Usage: tools/run_tests.sh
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
# Errors are shown; only the OpenGL deprecation noise is
# silenced, with -Wno-deprecated-declarations.
clang++ -std=c++17 -g -O1 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
	-fsanitize=undefined -fno-sanitize-recover=undefined \
	-I"$HERE/src" -I"$FFGL" \
	-DSLITSCAN_PASS_TIMING -DSLITSCAN_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_slitscan.cpp" "$HERE/src/SlitScanPlugin.cpp" "$HERE/src/SlitMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/test_slitscan"
"$OUT/test_slitscan"
