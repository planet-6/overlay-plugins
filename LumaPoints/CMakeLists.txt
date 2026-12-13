cmake_minimum_required(VERSION 3.21)
project(LumaPoints CXX)

# Default to an optimised build. With no CMAKE_BUILD_TYPE a single-config
# generator compiles with no -O flag at all (-O0). Only a default:
# -DCMAKE_BUILD_TYPE=Debug still wins.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

if(NOT APPLE)
    message(FATAL_ERROR "LumaPoints currently only targets macOS (FFGL .bundle build).")
endif()

# Različica v Info.plist. scripts/make_release.sh jo ob izdaji poda z
# -DP6_OVERLAY_VERSION=..., da imajo vsi bundli izdaje isto številko.
set(P6_OVERLAY_VERSION "1.0.0" CACHE STRING "Version written into Info.plist")
# Izdajni bundle (scripts/make_release.sh) nosi shaderje v
# Contents/Resources/shaders in jih bere od tam, zato deluje na vsakem Macu.
# Razvojna gradnja (OFF) jih bere iz izvorne mape, kot doslej.
option(P6_RELEASE_BUNDLE "Copy shaders into the bundle and load them from there" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# LumaPoints is a standalone project (its own CMAKE_SOURCE_DIR), sharing only
# the repo-root FFGL SDK and tooling with the other P6 Overlay plugins -- not
# each other's plugin code. REPO_ROOT is the one indirection needed to reach them.
set(REPO_ROOT "${CMAKE_SOURCE_DIR}/..")

# The SDK's example plugins are not built: FFGL_BUILD_EXAMPLE_PLUGINS defaults
# to OFF when the SDK is a subdirectory of another project.
add_subdirectory("${REPO_ROOT}/vendor/ffgl" "${CMAKE_BINARY_DIR}/vendor-ffgl")

add_library(LumaPoints MODULE
    src/LumaPointsPlugin.h
    src/LumaPointsPlugin.cpp
    src/PointMath.h
    src/PointMath.cpp
)

target_link_libraries(LumaPoints PRIVATE
    ffgl::sdk
    "-framework OpenGL"
    "-framework CoreFoundation"
)

target_include_directories(LumaPoints PRIVATE "${CMAKE_SOURCE_DIR}/src")

# Shaders are read from disk at InitGL, so an edit needs no rebuild -- only the
# effect removed and re-added in Arena.
target_compile_definitions(LumaPoints PRIVATE
    LUMAPOINTS_SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders"
)

if(P6_RELEASE_BUNDLE)
    file(GLOB LUMAPOINTS_SHADER_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/shaders/*.vert"
        "${CMAKE_SOURCE_DIR}/shaders/*.frag"
        "${CMAKE_SOURCE_DIR}/shaders/*.glsl"
    )
    target_sources(LumaPoints PRIVATE ${LUMAPOINTS_SHADER_FILES})
    set_source_files_properties(${LUMAPOINTS_SHADER_FILES} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/shaders")
    target_compile_definitions(LumaPoints PRIVATE P6_SHADERS_IN_BUNDLE=1)
endif()

set_target_properties(LumaPoints PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "bundle"
    OUTPUT_NAME "LumaPoints"
    PREFIX ""
    MACOSX_BUNDLE_INFO_PLIST "${REPO_ROOT}/cmake/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.planet6.lumapoints"
    MACOSX_BUNDLE_BUNDLE_NAME "LumaPoints"
    MACOSX_BUNDLE_BUNDLE_VERSION "${P6_OVERLAY_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${P6_OVERLAY_VERSION}"
)

# Linker podpiše samo izvršljivo datoteko, podpis bundla pa ostane neveljaven
# in Arena tak bundle zavrne ("Not Opened"). Zato po vsaki gradnji ad-hoc
# podpis celega bundla (z viri vred).
add_custom_command(TARGET LumaPoints POST_BUILD
    COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:LumaPoints>"
    VERBATIM
)

# Symlinks the built .bundle into ~/Documents/Resolume/Extra Effects.
add_custom_target(install_dev
    COMMAND "${REPO_ROOT}/scripts/install_dev.sh" "$<TARGET_BUNDLE_DIR:LumaPoints>"
    DEPENDS LumaPoints
    COMMENT "Symlinking LumaPoints.bundle into ~/Documents/Resolume/Extra Effects"
)
