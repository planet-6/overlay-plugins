#!/bin/sh
# Builds and runs P6 Overlay Blobs' tests: BlobMath / BlobFont, and the real
# plugin class with its real shaders rendered offscreen in a CGL context -- no
# Resolume, no window. The plugin's translation unit is compiled with
# tools/gl_spy.h force-included (test build only), so the test can count every
# GL call that could stall. PNG snapshots land in build/tests/. Ends with the
# Release-flag benchmark (tools/bench.sh). Usage: tools/run_tests.sh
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
FLAGS="-std=c++17 -g -O1 -Wall -Wextra -Wno-deprecated-declarations -Wno-unused-parameter -fsanitize=undefined -fno-sanitize-recover=undefined"
# The plugin, spied on.
clang++ $FLAGS -I"$HERE/src" -I"$HERE/tools" -I"$FFGL" \
	-include "$HERE/tools/gl_spy.h" \
	-DBLOBTRACK_SHADER_DIR="\"$HERE/shaders\"" \
	-c "$HERE/src/BlobTrackPlugin.cpp" -o "$OUT/BlobTrackPlugin_spy.o"
clang++ $FLAGS -I"$HERE/src" -I"$HERE/tools" -I"$FFGL" \
	-DBLOBTRACK_SHADER_DIR="\"$HERE/shaders\"" -DTEST_OUT_DIR="\"$OUT\"" \
	"$HERE/tools/test_blobtrack.cpp" "$HERE/src/BlobMath.cpp" "$HERE/src/BlobFont.cpp" "$OUT/BlobTrackPlugin_spy.o" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/test_blobtrack"
"$OUT/test_blobtrack"
"$HERE/tools/bench.sh"
