#!/bin/sh
# Builds and runs P6 Overlay Heat's tests: HeatMath, and the real plugin class
# with its real shaders rendered offscreen in a CGL context -- no Resolume, no
# window -- plus a GPU timing at 1920x1080. PNG snapshots land in build/tests/.
# Usage: tools/run_tests.sh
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
# The OpenGL deprecation noise is silenced with -Wno-deprecated-declarations;
# everything else is shown. -O1 + UBSan: fast enough for the 1080p timing, and
# the timing is GPU time, which the CPU optimisation level does not change.
clang++ -std=c++17 -g -O1 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
	-fsanitize=undefined -fno-sanitize-recover=undefined \
	-I"$HERE/src" -I"$FFGL" \
	-DLUMAHEAT_PROFILE -DLUMAHEAT_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_lumaheat.cpp" "$HERE/src/LumaHeatPlugin.cpp" "$HERE/src/HeatMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/test_lumaheat"
"$OUT/test_lumaheat"
