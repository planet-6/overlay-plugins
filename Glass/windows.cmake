# Gradnja Glass.dll za Windows (x64). Vključi jo CMakeLists.txt; za razliko od Maca so shaderji v .dll.
#
#   cmake -S Glass -B build -A x64 && cmake --build build --config Release
#
# -DP6_BUILD_TESTS=ON doda glass_tool.exe in dll_smoke.exe (isti testi kot na Macu).
# -DP6_GLEW_SOURCE=pot/do/glew.c prevede GLEW iz izvorne kode (MinGW: priloženi glew32s.lib je za MSVC).
option(P6_BUILD_TESTS "Build the test tools" OFF)
set(P6_GLEW_SOURCE "" CACHE FILEPATH "glew.c, only for compilers other than MSVC")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Brez zunanjih knjižnic: uporabniku ni treba nameščati paketa Visual C++
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(FFGL_DIR "${CMAKE_SOURCE_DIR}/../vendor/ffgl")
set(GLEW_DIR "${FFGL_DIR}/deps/glew-2.1.0")

add_library(ffgl-win STATIC "${FFGL_DIR}/source/lib/FFGLSDK.cpp")
target_include_directories(ffgl-win SYSTEM PUBLIC "${FFGL_DIR}/source/lib" "${GLEW_DIR}/include")
target_compile_definitions(ffgl-win PUBLIC GLEW_STATIC NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
if(P6_GLEW_SOURCE)
    enable_language(C)
    target_sources(ffgl-win PRIVATE "${P6_GLEW_SOURCE}")
    target_link_libraries(ffgl-win PUBLIC opengl32)
else()
    target_link_libraries(ffgl-win PUBLIC "${GLEW_DIR}/lib/Release/x64/glew32s.lib" opengl32)
endif()
if(MSVC)
    # Komentarji so v UTF-8 brez oznake
    add_compile_options(/utf-8 /W4 /wd4100 /wd4244 /wd4267 /wd4305 /wd4456 /wd4457 /wd4458 /external:W0)
    target_compile_options(ffgl-win PRIVATE /W0)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter)
    target_compile_options(ffgl-win PRIVATE -w)
    add_link_options(-static)
endif()

# Shaderji kot tabele bajtov. Znaki zunaj ASCII so samo v komentarjih, vendar jih nekateri gonilniki
# zavrnejo tudi tam, zato jih zamenja vprašaj.
file(GLOB GLASS_SHADERS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/shaders/*.vert" "${CMAKE_SOURCE_DIR}/shaders/*.frag" "${CMAKE_SOURCE_DIR}/shaders/*.glsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${GLASS_SHADERS})
set(ARRAYS "")
set(TABLE "")
foreach(SHADER ${GLASS_SHADERS})
    get_filename_component(NAME "${SHADER}" NAME)
    string(MAKE_C_IDENTIFIER "k_${NAME}" ID)
    file(READ "${SHADER}" BYTES HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${BYTES}")
    string(REGEX REPLACE "0x[89a-f][0-9a-f]," "0x3f," BYTES "${BYTES}")
    string(REPLACE "0x0a," "0x0a,\n" BYTES "${BYTES}")
    string(APPEND ARRAYS "static const unsigned char ${ID}[] = {\n${BYTES}};\n")
    string(APPEND TABLE "\t{ \"${NAME}\", ${ID}, sizeof( ${ID} ) },\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/ShaderData.h" CONTENT "#pragma once
#include <cstddef>
struct EmbeddedShader
{
	const char*          name;
	const unsigned char* data;
	std::size_t          size;
};
${ARRAYS}static const EmbeddedShader kEmbeddedShaders[] = {
${TABLE}};
" @ONLY)

# Vse razen vstopne točke, da testi preverijo isto kodo kot je v .dll
add_library(glass-core OBJECT
    src/GlassPlugin.h src/GlassPlugin.cpp
    src/Chase.h src/Chase.cpp
    src/ShapeFile.h src/ShapeFile.cpp
    src/Platform.h src/PlatformWin.cpp
)
target_include_directories(glass-core PUBLIC "${CMAKE_SOURCE_DIR}/src" PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_include_directories(glass-core SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/vendor/nanosvg")
target_compile_definitions(glass-core PRIVATE P6_SHADERS_EMBEDDED=1)
target_link_libraries(glass-core PUBLIC ffgl-win ole32 windowscodecs uuid)

string(REPLACE "." "," P6_VERSION_COMMAS "${P6_OVERLAY_VERSION}")
configure_file("${CMAKE_SOURCE_DIR}/Glass.rc.in" "${CMAKE_BINARY_DIR}/generated/Glass.rc" @ONLY)
enable_language(RC)
add_library(Glass MODULE "${CMAKE_BINARY_DIR}/generated/Glass.rc")
target_link_libraries(Glass PRIVATE glass-core)
set_target_properties(Glass PROPERTIES PREFIX "" OUTPUT_NAME "Glass" LINKER_LANGUAGE CXX)

if(P6_BUILD_TESTS)
    file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}" TEST_OUT)
    add_executable(glass_tool tools/glass_tool.cpp tools/gl_context_win.cpp)
    target_link_libraries(glass_tool PRIVATE glass-core gdi32 user32)
    target_compile_definitions(glass_tool PRIVATE TEST_OUT_DIR="${TEST_OUT}")
    # Preizkus same .dll, brez izvorne kode efekta
    add_executable(dll_smoke ../scripts/bundle_smoke.cpp tools/gl_context_win.cpp)
    target_include_directories(dll_smoke PRIVATE tools)
    target_link_libraries(dll_smoke PRIVATE ffgl-win gdi32 user32)
endif()
