#!/bin/sh
# Builds tools/bench_blobtrack.cpp against the plugin sources with Release
# flags (-O3 -DNDEBUG, no test spy) and runs it: GPU (GL_TIME_ELAPSED, p10 and
# median) and CPU time of ProcessOpenGL, next to a plain copy pass measured in
# the same run. Usage: tools/bench.sh [WxH ...]
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT="$HERE/build/tests"
SDK="$HERE/build/vendor-ffgl/libffgl-sdk.a"
FFGL="$HERE/../vendor/ffgl/source/lib"
mkdir -p "$OUT"
clang++ -std=c++17 -O3 -DNDEBUG -Wno-deprecated-declarations \
	-I"$HERE/src" -I"$FFGL" \
	-DBLOBTRACK_SHADER_DIR="\"$HERE/shaders\"" \
	"$HERE/tools/bench_blobtrack.cpp" "$HERE/src/BlobTrackPlugin.cpp" "$HERE/src/BlobMath.cpp" "$HERE/src/BlobFont.cpp" "$SDK" \
	-framework OpenGL -framework CoreFoundation \
	-o "$OUT/bench_blobtrack"
"$OUT/bench_blobtrack" "$@"
