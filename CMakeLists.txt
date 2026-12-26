cmake_minimum_required(VERSION 3.21)

# Default to Clang unless the user explicitly overrides the compiler.
if(NOT DEFINED CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    find_program(CLANG_BIN clang)
    if(CLANG_BIN)
        set(CMAKE_C_COMPILER ${CLANG_BIN})
    endif()
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Choose the type of build." FORCE)
endif()

# CXX is required by the glslang submodule (shader compiler, built as a
# standalone tool). Engine code is C23 only — see AGENTS.md §2.
project(LOOM LANGUAGES C CXX)

# Repo root on the include path so both the library ("field/…") and the app
# ("editor/…") resolve uniformly from any directory.
include_directories(${CMAKE_SOURCE_DIR})

# The standalone field GUI library: header-only, backend-free (no Vulkan /
# OpenGL / GLFW), used by the editor for its whole UI (viewport + toolbar).
add_library(field INTERFACE)
target_include_directories(field INTERFACE ${CMAKE_SOURCE_DIR})

# manifold — the voxel asset exchange format (submodule, consumed read-only):
# manifoldscm manifest parser, packed .manifold container reader, validator,
# PLANE layer decoder. The editor's SAVE/LOAD goes through this format.
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/manifold/include/manifold.h")
    message(FATAL_ERROR
        "Submodule 'manifold' is not initialized. Run: git submodule update --init --recursive")
endif()
add_library(manifold STATIC
    manifold/src/manifoldscm.c
    manifold/src/plane.c
    manifold/src/manifold.c
    cmake/msvc_compat.c          # strndup shim for the MSVC CRT (see header)
)
target_include_directories(manifold PUBLIC ${CMAKE_SOURCE_DIR}/manifold/include)
set_target_properties(manifold PROPERTIES
    C_STANDARD 23
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)
# The submodule calls POSIX strndup, undeclared in the MSVC CRT — force-include
# the compat declaration on Windows (no-op elsewhere via the _MSC_VER guard).
if(WIN32)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(manifold PRIVATE -include ${CMAKE_SOURCE_DIR}/cmake/msvc_compat.h)
    elseif(MSVC)
        target_compile_options(manifold PRIVATE /FI"${CMAKE_SOURCE_DIR}/cmake/msvc_compat.h")
    endif()
endif()

# Rendering backend selection: vulkan (default) or opengl. Both implement the
# same renderer_* interface (see field/backend/*.h).
set(LOOM_RENDERER "vulkan" CACHE STRING "Rendering backend: vulkan or opengl")
set_property(CACHE LOOM_RENDERER PROPERTY STRINGS vulkan opengl)

# --- Third-party dependencies (git submodules under third_party/) -----------
# All deps are built from source — no system SDK required.
# Initialize with: git submodule update --init --recursive

function(loom_require_submodule path)
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/${path}/CMakeLists.txt")
        message(FATAL_ERROR
            "Submodule '${path}' is not initialized. Run: git submodule update --init --recursive")
    endif()
endfunction()

# SDL3 — windowing, input, GPU device abstraction (AGENTS.md §2).
loom_require_submodule("third_party/SDL3")
set(SDL_SHARED OFF CACHE BOOL "Build SDL3 as shared library" FORCE)
set(SDL_STATIC ON  CACHE BOOL "Build SDL3 as static library" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS      OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES   OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL    OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/SDL3)
# Provides: SDL3::SDL3 (alias for SDL3-static)

# s7 Scheme interpreter (drives the editor layout via field/field_s7.h).
# Submodule pinned at c0c59cb; compiled from a configure-time patched copy in
# the build dir (C23/MSVC-clang fixes) so the submodule stays pristine —
# see cmake/s7.cmake.
include(cmake/s7.cmake)
find_package(Threads REQUIRED)

if(LOOM_RENDERER STREQUAL "opengl")
    find_package(OpenGL REQUIRED)
    include_directories(${OPENGL_INCLUDE_DIRS})
    set(RENDERER_LIBS ${OPENGL_LIBRARIES})
    set(RENDERER_DEFS LOOM_RENDERER_OPENGL)
    message(STATUS "Renderer: OpenGL 3.3 Core")

elseif(LOOM_RENDERER STREQUAL "vulkan")
    # Vulkan-Headers — header-only, provides Vulkan::Headers target.
    loom_require_submodule("third_party/Vulkan-Headers")
    add_subdirectory(third_party/Vulkan-Headers)

    # Vulkan-Loader — provides the `vulkan` library (Vulkan::Loader alias).
    # SDL3 creates the window, but still creates the VkSurfaceKHR through the
    # loader, so on Linux the loader MUST build the platform WSI surface
    # extensions (VK_KHR_wayland_surface / VK_KHR_xcb_surface /
    # VK_KHR_xlib_surface) — without them SDL_CreateWindow fails with
    # "Installed Vulkan doesn't implement the VK_KHR_wayland_surface extension".
    loom_require_submodule("third_party/Vulkan-Loader")
    set(BUILD_TESTS                 OFF CACHE BOOL "" FORCE)
    set(LOADER_CODEGEN              OFF CACHE BOOL "" FORCE)
    set(VULKAN_HEADERS_INSTALL_DIR  "" CACHE PATH "" FORCE)
    set(BUILD_WSI_DIRECTFB_SUPPORT  OFF CACHE BOOL "" FORCE)
    if(WIN32)
        # The win32 surface stays enabled (loader default); the rest is unneeded.
        set(BUILD_WSI_XCB_SUPPORT       OFF CACHE BOOL "" FORCE)
        set(BUILD_WSI_XLIB_SUPPORT      OFF CACHE BOOL "" FORCE)
        set(BUILD_WSI_XLIB_XRANDR_SUPPORT OFF CACHE BOOL "" FORCE)
        set(BUILD_WSI_WAYLAND_SUPPORT    OFF CACHE BOOL "" FORCE)
    else()
        # Wayland WSI has no build-time dependency (vulkan_wayland.h only
        # forward-declares wl_* structs; the loader dlopens libwayland-client
        # at runtime), so always build it. XCB/Xlib WSI need their dev
        # packages at build time — enable only when pkg-config finds them.
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(LOOM_WSI_XCB QUIET xcb)
            pkg_check_modules(LOOM_WSI_X11 QUIET x11)
        endif()
        set(BUILD_WSI_WAYLAND_SUPPORT ON CACHE BOOL "" FORCE)
        if(LOOM_WSI_XCB_FOUND)
            set(BUILD_WSI_XCB_SUPPORT ON CACHE BOOL "" FORCE)
        else()
            set(BUILD_WSI_XCB_SUPPORT OFF CACHE BOOL "" FORCE)
        endif()
        if(LOOM_WSI_X11_FOUND)
            set(BUILD_WSI_XLIB_SUPPORT ON CACHE BOOL "" FORCE)
        else()
            set(BUILD_WSI_XLIB_SUPPORT OFF CACHE BOOL "" FORCE)
        endif()
        set(BUILD_WSI_XLIB_XRANDR_SUPPORT OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory(third_party/Vulkan-Loader)

    # glslang — provides the glslang-standalone executable (glslangValidator)
    # used at build time to compile GLSL → SPIR-V.
    loom_require_submodule("third_party/glslang")
    set(ENABLE_GLSLANG_BINARIES ON  CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_TESTS   OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING           OFF CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL          OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL             OFF CACHE BOOL "" FORCE)
    set(ENABLE_OPT              OFF CACHE BOOL "" FORCE)
    set(ENABLE_PCH              OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/glslang)

    set(RENDERER_LIBS Vulkan::Loader Vulkan::Headers)
    set(RENDERER_DEFS LOOM_RENDERER_VULKAN)
    include_directories(${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include)

    # Compile GLSL shaders to SPIR-V at build time using the glslang binary
    # built from the submodule. The backend #embeds the .spv files.
    set(SHADER_DIR ${CMAKE_SOURCE_DIR}/shaders)
    set(SHADER_SOURCES
        ${SHADER_DIR}/layer.vert
        ${SHADER_DIR}/layer.frag
        ${SHADER_DIR}/line.vert
        ${SHADER_DIR}/line.frag
        ${SHADER_DIR}/mesh.vert
        ${SHADER_DIR}/mesh.frag
        ${SHADER_DIR}/shadow.vert
        ${SHADER_DIR}/overlay.vert
        ${SHADER_DIR}/overlay.frag
    )
    set(SHADER_OUTPUTS "")
    foreach(SHADER ${SHADER_SOURCES})
        get_filename_component(SHADER_NAME ${SHADER} NAME)
        set(SPV_OUTPUT ${SHADER_DIR}/${SHADER_NAME}.spv)
        add_custom_command(
            OUTPUT ${SPV_OUTPUT}
            COMMAND $<TARGET_FILE:glslang-standalone> -V ${SHADER} -o ${SPV_OUTPUT}
            DEPENDS ${SHADER} glslang-standalone
            VERBATIM
            COMMENT "Compiling shader ${SHADER_NAME} to SPIR-V"
        )
        list(APPEND SHADER_OUTPUTS ${SPV_OUTPUT})
    endforeach()
    add_custom_target(shaders ALL DEPENDS ${SHADER_OUTPUTS})
    message(STATUS "Renderer: Vulkan (shaders via glslang submodule)")

else()
    message(FATAL_ERROR "Unknown LOOM_RENDERER: '${LOOM_RENDERER}'. Use 'vulkan' or 'opengl'.")
endif()

# Tracy profiler client (AGENTS.md §2 — "introduce when there is measurable
# work"; the editor's per-frame hot paths are now measurable). The root
# CMakeLists of the submodule builds only the TracyClient library; zones in
# editor/ compile to no-ops unless LOOM_TRACY is ON.
set(LOOM_TRACY ON CACHE BOOL "Build with TracyC profiler zones")
if(LOOM_TRACY)
    loom_require_submodule("third_party/tracy")
    set(TRACY_ENABLE   ON  CACHE BOOL "" FORCE)
    set(TRACY_ON_DEMAND OFF CACHE BOOL "" FORCE)
    # system tracing pulls in <atomic> copy-init that some toolchains reject; we
    # only need zones/plots/frame marks
    set(TRACY_NO_SYSTEM_TRACING ON CACHE BOOL "" FORCE)
    add_subdirectory(third_party/tracy)
endif()

# The loom editor: single translation unit (main.c includes editor/*.h),
# header-only style like the field library itself.
add_executable(loom main.c)

# editor/texture.h decodes PNGs (assets/1.png, assets/2.png for the mesh
# TEXTURE checkbox) with the vanilla stb_image copy vendored in the tracy submodule —
# the same copy utility/png2manifold uses. Add its dir when present.
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/tracy/profiler/src/stb_image.h")
    target_include_directories(loom PRIVATE "${CMAKE_SOURCE_DIR}/third_party/tracy/profiler/src")
endif()

# editor/svg_icon.h rasterizes the UI icons from their SVG sources at the
# exact sprite size with nanosvg (vendored, public domain, header-only —
# implementation compiled inside loom's single TU). Purpose: the exported
# PNGs carry transparent padding, so icons came out smaller than their
# buttons; the SVG viewBox maps 1:1 onto the sprite. Add its dir when present.
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/nanosvg/nanosvg.h")
    target_include_directories(loom PRIVATE "${CMAKE_SOURCE_DIR}/third_party/nanosvg")
endif()

# Core data-level tests (small TU — the fast iteration loop for the volume
# and meshing code; visual checks live in `loom --headless`). Tracy zones in
# the headers compile to no-ops here (no LOOM_TRACY), so no client is linked.
add_executable(loom-tests tests/test_mesh.c)
set_target_properties(loom-tests PROPERTIES
    C_STANDARD 23
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(loom-tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(MSVC)
    target_compile_options(loom-tests PRIVATE /W4)
endif()
if(WIN32)
    target_compile_definitions(loom-tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(NOT WIN32)
    target_link_libraries(loom-tests m)
endif()

if(LOOM_TRACY)
    target_compile_definitions(loom PRIVATE LOOM_TRACY)
    target_link_libraries(loom Tracy::TracyClient)
endif()

if(LOOM_RENDERER STREQUAL "vulkan" AND WIN32)
    # The loader target is SHARED: loom.exe imports vulkan-1.dll at load time.
    # Copy it next to the exe so the script-built binary also runs on machines
    # without a system-wide Vulkan runtime (System32 vulkan-1.dll).
    # (On Linux the loader links against the system library path instead.)
    add_custom_command(TARGET loom POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:vulkan> $<TARGET_FILE_DIR:loom>
        COMMENT "Copying vulkan-1.dll next to loom.exe")
endif()

# C23 for our code only — third-party submodules set their own C standard.
set_target_properties(loom PROPERTIES
    C_STANDARD 23
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)

if(LOOM_RENDERER STREQUAL "vulkan")
    add_dependencies(loom shaders)
endif()

target_compile_definitions(loom PRIVATE ${RENDERER_DEFS} FIELD_PLATFORM_SDL3)

# MSVC deprecates strncpy/sprintf etc.; the code uses them intentionally
# (bounded copies). Silence the CRT security warnings on Windows.
if(WIN32)
    target_compile_definitions(loom PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Platform system libraries: m (math) and dl (dynamic loading) are Unix-only;
# on Windows both are part of the CRT / kernel32.
if(WIN32)
    target_link_libraries(loom field manifold s7 ${RENDERER_LIBS} SDL3::SDL3 Threads::Threads)
else()
    target_link_libraries(loom field manifold s7 ${RENDERER_LIBS} SDL3::SDL3 m dl Threads::Threads)
endif()

# Warning flags are GCC/Clang-specific; MSVC uses /W4 etc.
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(loom PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        $<$<CONFIG:Debug>:-O0 -g>
        $<$<CONFIG:Release>:-O3>
    )
elseif(MSVC)
    target_compile_options(loom PRIVATE
        /W4
        $<$<CONFIG:Debug>:/Od /Zi>
        $<$<CONFIG:Release>:/O2>
    )
endif()

# --- Utilities ----------------------------------------------------------------
# png2manifold — standalone PNG → .manifold extrusion tool (utility/png2manifold.c).
# PNG decode uses the vanilla stb_image copy vendored in the tracy submodule
# (the SDL3 copy is patched against SDL internals); PLANE writing uses
# plane/plane.h; the manifold library validates the written asset before exit.
# The utility/ directory is not always present (local-only tooling) — only add
# the target when the source is there, so the build works without it.
if(EXISTS "${CMAKE_SOURCE_DIR}/utility/png2manifold.c")
set(LOOM_STB_IMAGE_DIR ${CMAKE_SOURCE_DIR}/third_party/tracy/profiler/src)
if(NOT EXISTS "${LOOM_STB_IMAGE_DIR}/stb_image.h")
    message(FATAL_ERROR
        "utility/png2manifold needs the vendored stb_image.h. Run: git submodule update --init --recursive")
endif()
add_executable(png2manifold utility/png2manifold.c)
set_target_properties(png2manifold PROPERTIES
    C_STANDARD 23
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)
target_include_directories(png2manifold PRIVATE ${LOOM_STB_IMAGE_DIR})
if(WIN32)
    target_compile_definitions(png2manifold PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(png2manifold manifold)
else()
    target_link_libraries(png2manifold manifold m)
endif()
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(png2manifold PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        $<$<CONFIG:Debug>:-O0 -g>
        $<$<CONFIG:Release>:-O3>
    )
elseif(MSVC)
    target_compile_options(png2manifold PRIVATE
        /W4
        $<$<CONFIG:Debug>:/Od /Zi>
        $<$<CONFIG:Release>:/O2>
    )
endif()
endif()

# LOOM_PERF=ON — verbose perf logging on stderr in the editor: per-frame totals
# (draw/remesh/dirty/tris), each budgeted remesh batch, and the GENERATE phase
# split (resize / terrain heightmap / fill). Compile-time switch, off by
# default; complements the runtime knobs LOOM_PROFILE=1 and LOOM_REMESH_MS=<ms>.
option(LOOM_PERF "Verbose perf logging (stderr) in loom" OFF)
if(LOOM_PERF)
    target_compile_definitions(loom PRIVATE LOOM_PERF)
endif()
