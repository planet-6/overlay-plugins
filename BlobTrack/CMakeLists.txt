cmake_minimum_required(VERSION 3.21)
project(BlobTrack CXX)

# Default to an optimised build. With no CMAKE_BUILD_TYPE a single-config
# generator compiles with no -O flag at all (-O0). Only a default:
# -DCMAKE_BUILD_TYPE=Debug still wins.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

if(NOT APPLE)
    message(FATAL_ERROR "BlobTrack currently only targets macOS (FFGL .bundle build).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# BlobTrack is a standalone project (its own CMAKE_SOURCE_DIR), sharing only
# the repo-root FFGL SDK and tooling with the other P6 Overlay plugins -- not
# each other's plugin code. REPO_ROOT is the one indirection needed to reach them.
set(REPO_ROOT "${CMAKE_SOURCE_DIR}/..")

# The SDK's example plugins are not built: FFGL_BUILD_EXAMPLE_PLUGINS defaults
# to OFF when the SDK is a subdirectory of another project.
add_subdirectory("${REPO_ROOT}/vendor/ffgl" "${CMAKE_BINARY_DIR}/vendor-ffgl")

add_library(BlobTrack MODULE
    src/BlobTrackPlugin.h
    src/BlobTrackPlugin.cpp
    src/BlobMath.h
    src/BlobMath.cpp
    src/BlobFont.h
    src/BlobFont.cpp
)

target_link_libraries(BlobTrack PRIVATE
    ffgl::sdk
    "-framework OpenGL"
    "-framework CoreFoundation"
)

target_include_directories(BlobTrack PRIVATE "${CMAKE_SOURCE_DIR}/src")

# Shaders are read from disk at InitGL, so an edit needs no rebuild -- only the
# effect removed and re-added in Arena.
target_compile_definitions(BlobTrack PRIVATE
    BLOBTRACK_SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders"
)

set_target_properties(BlobTrack PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "bundle"
    OUTPUT_NAME "BlobTrack"
    PREFIX ""
    MACOSX_BUNDLE_INFO_PLIST "${REPO_ROOT}/cmake/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.planet6.blobtrack"
    MACOSX_BUNDLE_BUNDLE_NAME "BlobTrack"
    MACOSX_BUNDLE_BUNDLE_VERSION "1.0"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
)

# Symlinks the built .bundle into ~/Documents/Resolume/Extra Effects.
add_custom_target(install_dev
    COMMAND "${REPO_ROOT}/scripts/install_dev.sh" "$<TARGET_BUNDLE_DIR:BlobTrack>"
    DEPENDS BlobTrack
    COMMENT "Symlinking BlobTrack.bundle into ~/Documents/Resolume/Extra Effects"
)
