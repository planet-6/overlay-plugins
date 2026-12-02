#!/bin/sh
# Builds and runs P6 Overlay Mosh's tests: MoshMath, and the real plugin class
# with its real shaders rendered offscreen in a CGL context -- no Resolume, no
# window -- then a GL_TIME_ELAPSED bench at 1920x1080 and 2048x768. PNG
# snapshots land in build/tests/. Usage: tools/run_tests.sh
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
# real errors still print.
clang++ -std=c++17 -g -O1 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter \
	-fsanitize=undefined -fno-sanitize-recover=undefined \
	-I"$HERE/src" -I"$FFGL" \
	-DDATAMOSH_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" -DDATAMOSH_PROFILE \
	"$HERE/tools/test_datamosh.cpp" "$HERE/src/DatamoshPlugin.cpp" "$HERE/src/MoshMath.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/test_datamosh"
"$OUT/test_datamosh"
