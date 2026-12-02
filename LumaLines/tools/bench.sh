#!/bin/sh
# Builds tools/bench_lumalines.cpp against the plugin's Release-flag sources
# (-O3, no LUMALINES_PROFILE) and runs it. For a before/after comparison pass
# another folder that holds src/ and shaders/ (e.g. an older copy):
#   tools/bench.sh [other-root] [WxH ...]
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
ROOT="$HERE"
if [ -n "$1" ] && [ -d "$1" ]; then
	ROOT=$(cd "$1" && pwd)
	shift
fi
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
FFGL="$HERE/../vendor/ffgl/source/lib"
mkdir -p "$OUT"
NAME=bench_$(echo "$ROOT" | cksum | cut -d' ' -f1)
clang++ -std=c++17 -O3 -DNDEBUG -Wno-deprecated-declarations \
	-I"$ROOT/src" -I"$FFGL" \
	-DLUMALINES_SHADER_DIR="\"$ROOT/shaders\"" \
	"$HERE/tools/bench_lumalines.cpp" "$ROOT/src/LumaLinesPlugin.cpp" "$ROOT/src/LineMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/$NAME"
"$OUT/$NAME" "$@"
