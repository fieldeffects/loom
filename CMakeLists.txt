cmake_minimum_required(VERSION 3.16)

# Default to Clang unless the user explicitly overrides the compiler.
if(NOT DEFINED CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    find_program(CLANG_BIN clang)
    if(CLANG_BIN)
        set(CMAKE_C_COMPILER ${CLANG_BIN})
    endif()
endif()

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Choose the type of build." FORCE)
endif()

project(LOOM LANGUAGES C)


# Repo root on the include path so both the library ("field/…") and the app
# ("editor/…") resolve uniformly from any directory.
include_directories(${CMAKE_SOURCE_DIR})

# The standalone field GUI library: header-only, backend-free (no Vulkan /
# OpenGL / GLFW), used by the editor for its whole UI (viewport + toolbar).
# Host programs attach it by linking this INTERFACE target and including
# field/field.h.
add_library(field INTERFACE)
target_include_directories(field INTERFACE ${CMAKE_SOURCE_DIR})

# Rendering backend selection: vulkan (default) or opengl. Both implement the
# same renderer_* interface (see field/backend/*.h).
set(LOOM_RENDERER "vulkan" CACHE STRING "Rendering backend: vulkan or opengl")
set_property(CACHE LOOM_RENDERER PROPERTY STRINGS vulkan opengl)

# Platform layer: SDL3 (AGENTS.md §2). The field renderer backends are
# platform-agnostic (field/backend/renderer_window.h) — FIELD_PLATFORM_SDL3
# selects the SDL3 path (SDL_Vulkan_CreateSurface / SDL_GL_*).
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)

# s7 Scheme interpreter (INTERFACE target compiling s7/s7.c into the host) —
# drives the editor layout (editor/init.scm) via field/field_s7.h.
add_subdirectory(s7 build/s7)
find_package(Threads REQUIRED)

if(LOOM_RENDERER STREQUAL "opengl")
    find_package(OpenGL REQUIRED)
    include_directories(${OPENGL_INCLUDE_DIRS})
    set(RENDERER_LIBS ${OPENGL_LIBRARIES})
    set(RENDERER_DEFS LOOM_RENDERER_OPENGL)
    set(RENDERER_SOURCES "")
    message(STATUS "Renderer: OpenGL 3.3 Core")
elseif(LOOM_RENDERER STREQUAL "vulkan")
    # Vulkan backend — headers vendored in third_party/vulkan, loader from system
    set(Vulkan_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/third_party/vulkan)
    find_package(Vulkan REQUIRED)
    include_directories(${Vulkan_INCLUDE_DIRS} ${CMAKE_SOURCE_DIR}/third_party/vulkan)
    set(RENDERER_LIBS ${Vulkan_LIBRARIES})
    set(RENDERER_DEFS LOOM_RENDERER_VULKAN)

    # Compile GLSL shaders to SPIR-V at build time; the backend #embeds the
    # .spv files next to the sources (field/backend/vulkan_backend.h).
    set(SHADER_DIR ${CMAKE_SOURCE_DIR}/shaders)
    set(SHADER_SOURCES
        ${SHADER_DIR}/layer.vert
        ${SHADER_DIR}/layer.frag
        ${SHADER_DIR}/line.vert
        ${SHADER_DIR}/line.frag
        ${SHADER_DIR}/splat.comp
        ${SHADER_DIR}/splat.vert
        ${SHADER_DIR}/splat.frag
    )
    set(SHADER_OUTPUTS "")
    foreach(SHADER ${SHADER_SOURCES})
        get_filename_component(SHADER_NAME ${SHADER} NAME)
        set(SPV_OUTPUT ${SHADER_DIR}/${SHADER_NAME}.spv)
        add_custom_command(
            OUTPUT ${SPV_OUTPUT}
            COMMAND glslangValidator -V ${SHADER} -o ${SPV_OUTPUT}
            DEPENDS ${SHADER}
            VERBATIM
            COMMENT "Compiling shader ${SHADER_NAME} to SPIR-V"
        )
        list(APPEND SHADER_OUTPUTS ${SPV_OUTPUT})
    endforeach()
    add_custom_target(shaders ALL DEPENDS ${SHADER_OUTPUTS})
    message(STATUS "Renderer: Vulkan")
else()
    message(FATAL_ERROR "Unknown LOOM_RENDERER: '${LOOM_RENDERER}'. Use 'vulkan' or 'opengl'.")
endif()

# The loom editor: single translation unit (main.c includes editor/*.h),
# header-only style like the field library itself.
add_executable(loom main.c)

if(LOOM_RENDERER STREQUAL "vulkan")
    add_dependencies(loom shaders)
endif()

target_compile_definitions(loom PRIVATE ${RENDERER_DEFS} FIELD_PLATFORM_SDL3)
target_link_libraries(loom field s7 ${RENDERER_LIBS} PkgConfig::SDL3 m dl Threads::Threads)

target_compile_options(loom PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    $<$<CONFIG:Debug>:-O0 -g>
    $<$<CONFIG:Release>:-O3>
)
