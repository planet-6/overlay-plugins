#!/bin/sh
# Builds tools/test_lumapoints.cpp with Release flags (-O3, no
# LUMAPOINTS_PROFILE, so the plugin has no query code at all, like the bundle)
# and runs only its GPU timing section. Za primerjavo prej/potem podaj drugo
# mapo s src/ in shaders/ (npr. starejso kopijo) in poljubne velikosti
# (privzeto 1920x1080 in 2048x768):
#   tools/bench.sh [druga-mapa] [WxH ...]
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
ROOT="$HERE"
if [ -n "$1" ] && [ -d "$1" ]; then
	ROOT=$(cd "$1" && pwd)
	shift
fi
NAME=bench_lumapoints
if [ "$ROOT" != "$HERE" ]; then
	NAME=bench_lumapoints_$(echo "$ROOT" | cksum | cut -d' ' -f1)
fi
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
FFGL="$HERE/../vendor/ffgl/source/lib"
mkdir -p "$OUT"
if [ ! -f "$SDK" ]; then
	cmake -S "$HERE" -B "$HERE/build" >/dev/null
	cmake --build "$HERE/build" >/dev/null 2>&1
fi
clang++ -std=c++17 -O3 -DNDEBUG -Wno-deprecated-declarations \
	-I"$ROOT/src" -I"$FFGL" \
	-DLUMAPOINTS_SHADER_DIR="\"$ROOT/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_lumapoints.cpp" "$ROOT/src/LumaPointsPlugin.cpp" "$ROOT/src/PointMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/$NAME"
"$OUT/$NAME" bench "$@"
