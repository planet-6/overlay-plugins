#!/bin/sh
# Builds tools/test_lumapoints.cpp with Release flags (-O3, no
# LUMAPOINTS_PROFILE, so the plugin has no query code at all, like the bundle)
# and runs only its GPU timing section. Usage: tools/bench.sh
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
FFGL="$HERE/../vendor/ffgl/source/lib"
mkdir -p "$OUT"
if [ ! -f "$SDK" ]; then
	cmake -S "$HERE" -B "$HERE/build" >/dev/null
	cmake --build "$HERE/build" >/dev/null 2>&1
fi
clang++ -std=c++17 -O3 -DNDEBUG -Wno-deprecated-declarations \
	-I"$HERE/src" -I"$FFGL" \
	-DLUMAPOINTS_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_lumapoints.cpp" "$HERE/src/LumaPointsPlugin.cpp" "$HERE/src/PointMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/bench_lumapoints"
"$OUT/bench_lumapoints" bench
