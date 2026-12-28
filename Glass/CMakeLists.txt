cmake_minimum_required(VERSION 3.21)
project(Glass CXX)

# Default to an optimised build. With no CMAKE_BUILD_TYPE a single-config
# generator compiles with no -O flag at all (-O0). Only a default:
# -DCMAKE_BUILD_TYPE=Debug still wins.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

if(NOT APPLE AND NOT WIN32)
    message(FATAL_ERROR "Glass targets macOS (.bundle) and Windows (.dll).")
endif()

# Različica v Info.plist. scripts/make_release.sh jo ob izdaji poda z
# -DP6_OVERLAY_VERSION=..., da imajo vsi bundli izdaje isto številko.
set(P6_OVERLAY_VERSION "1.0.0" CACHE STRING "Version written into Info.plist")
if(WIN32)
    include("${CMAKE_SOURCE_DIR}/windows.cmake")
    return()
endif()

# Izdajni bundle (scripts/make_release.sh) nosi shaderje v
# Contents/Resources/shaders in jih bere od tam, zato deluje na vsakem Macu.
# Razvojna gradnja (OFF) jih bere iz izvorne mape, kot doslej.
option(P6_RELEASE_BUNDLE "Copy shaders into the bundle and load them from there" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Glass is a standalone project (its own CMAKE_SOURCE_DIR), sharing only
# the repo-root FFGL SDK and tooling with the other P6 Overlay plugins -- not
# each other's plugin code. REPO_ROOT is the one indirection needed to reach them.
set(REPO_ROOT "${CMAKE_SOURCE_DIR}/..")

# The SDK's example plugins are not built: FFGL_BUILD_EXAMPLE_PLUGINS defaults
# to OFF when the SDK is a subdirectory of another project.
add_subdirectory("${REPO_ROOT}/vendor/ffgl" "${CMAKE_BINARY_DIR}/vendor-ffgl")

add_library(Glass MODULE
    src/GlassPlugin.h
    src/GlassPlugin.cpp
    src/Chase.h
    src/Chase.cpp
    src/ShapeFile.h
    src/ShapeFile.cpp
    src/Platform.h
    src/PlatformMac.cpp
)

target_link_libraries(Glass PRIVATE
    ffgl::sdk
    "-framework OpenGL"
    "-framework CoreFoundation"
    "-framework CoreGraphics"
    "-framework ImageIO"
)

target_include_directories(Glass PRIVATE "${CMAKE_SOURCE_DIR}/src")
# nanosvg (zlib): branje in izris SVG za postavitev Shape File
target_include_directories(Glass SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/vendor/nanosvg")

# Shaders are read from disk at InitGL, so an edit needs no rebuild -- only the
# effect removed and re-added in Arena.
target_compile_definitions(Glass PRIVATE
    GLASS_SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders"
)

if(P6_RELEASE_BUNDLE)
    file(GLOB GLASS_SHADER_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/shaders/*.vert"
        "${CMAKE_SOURCE_DIR}/shaders/*.frag"
        "${CMAKE_SOURCE_DIR}/shaders/*.glsl"
    )
    target_sources(Glass PRIVATE ${GLASS_SHADER_FILES})
    set_source_files_properties(${GLASS_SHADER_FILES} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources/shaders")
    target_compile_definitions(Glass PRIVATE P6_SHADERS_IN_BUNDLE=1)
endif()

set_target_properties(Glass PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "bundle"
    OUTPUT_NAME "Glass"
    PREFIX ""
    MACOSX_BUNDLE_INFO_PLIST "${REPO_ROOT}/cmake/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.planet6.glass"
    MACOSX_BUNDLE_BUNDLE_NAME "Glass"
    MACOSX_BUNDLE_BUNDLE_VERSION "${P6_OVERLAY_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${P6_OVERLAY_VERSION}"
)

# Linker podpiše samo izvršljivo datoteko, podpis bundla pa ostane neveljaven
# in Arena tak bundle zavrne ("Not Opened"). Zato po vsaki gradnji ad-hoc
# podpis celega bundla (z viri vred).
add_custom_command(TARGET Glass POST_BUILD
    COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:Glass>"
    VERBATIM
)

# Symlinks the built .bundle into ~/Documents/Resolume/Extra Effects.
add_custom_target(install_dev
    COMMAND "${REPO_ROOT}/scripts/install_dev.sh" "$<TARGET_BUNDLE_DIR:Glass>"
    DEPENDS Glass
    COMMENT "Symlinking Glass.bundle into ~/Documents/Resolume/Extra Effects"
)
