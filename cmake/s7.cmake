# s7 Scheme interpreter — git submodule (fieldeffects/s7), pinned at
# c0c59cbd35d7c5f92a23b3df33509c268bf15aa8, the commit the former vendored copy
# was taken from. Upstream at that pin predates C23-on-MSVC-clang, so the raw
# submodule does not compile with this project's toolchain
# (clang --target=x86_64-pc-windows-msvc -std=gnu23):
#   * s7.h redefines `bool` as unsigned char under _MSC_VER; in C23 bool is a
#     keyword and pointer-to-bool assignments become hard -Wint-conversion
#     errors in s7.c.
#   * s7.c enables WITH_C_LOADER under _MSC_VER, which #includes <dlfcn.h> —
#     not available on the MSVC CRT.
# Instead of dirtying the submodule worktree, generate a configure-time patched
# copy into the build dir and compile that (same philosophy as the manifold
# strndup shim, cmake/msvc_compat.c). If the submodule pin is ever bumped, the
# anchors below may stop matching — the FATAL_ERRORs make that loud at configure
# time instead of producing a confusing compile failure.
set(LOOM_S7_PIN "c0c59cbd35d7c5f92a23b3df33509c268bf15aa8")
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/s7/s7.c")
    message(FATAL_ERROR
        "Submodule 's7' is not initialized. Run: git submodule update --init --recursive")
endif()

set(LOOM_S7_PATCH_DIR "${CMAKE_BINARY_DIR}/s7-patched")

file(READ "${CMAKE_SOURCE_DIR}/s7/s7.h" LOOM_S7_H)
string(REPLACE
    "#ifndef _MSC_VER"
    "#if !defined(_MSC_VER) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)\n  /* loom patch: under _MSC_VER + C23 (clang windows-msvc target) bool is a keyword; do not redefine it. */"
    LOOM_S7_H_PATCHED "${LOOM_S7_H}")
if(LOOM_S7_H_PATCHED STREQUAL LOOM_S7_H)
    message(FATAL_ERROR
        "s7 pin changed (expected ${LOOM_S7_PIN}): s7.h anchor not found; update cmake/s7.cmake")
endif()

file(READ "${CMAKE_SOURCE_DIR}/s7/s7.c" LOOM_S7_C)
string(REPLACE
    "#if (WITH_GCC && (!__MINGW32__) && (!__CYGWIN__)) || defined(__TINYC__)"
    "#if (WITH_GCC && (!__MINGW32__) && (!__CYGWIN__) && (!_MSC_VER)) || defined(__TINYC__) /* loom patch: no dlfcn.h on the MSVC CRT */"
    LOOM_S7_C_PATCHED "${LOOM_S7_C}")
if(LOOM_S7_C_PATCHED STREQUAL LOOM_S7_C)
    message(FATAL_ERROR
        "s7 pin changed (expected ${LOOM_S7_PIN}): s7.c anchor not found; update cmake/s7.cmake")
endif()

file(WRITE "${LOOM_S7_PATCH_DIR}/s7/s7.h" "${LOOM_S7_H_PATCHED}")
file(WRITE "${LOOM_S7_PATCH_DIR}/s7/s7.c" "${LOOM_S7_C_PATCHED}")

add_library(s7 INTERFACE)
target_sources(s7 INTERFACE "${LOOM_S7_PATCH_DIR}/s7/s7.c")
# field/field_s7.h does #include "s7/s7.h", which under clang's MSVC include
# rules resolves against the repo root (the include stack) before any -I path,
# so an include-dir overlay cannot win. Instead force-include the patched
# header in every TU that links s7: s7.h has a classic S7_H include guard, so
# the later "s7/s7.h" include becomes a no-op and all TUs see the patched copy.
target_compile_options(s7 INTERFACE "-include" "${LOOM_S7_PATCH_DIR}/s7/s7.h")

# On glibc, the force-included patched s7.h pulls in <stdint.h> (and thus
# features.h) before s7.c's own `#define _GNU_SOURCE` at line ~367 takes
# effect, so <stdlib.h> never declares qsort_r and s7.c fails with "use of
# undeclared identifier 'qsort_r'". Define it on the command line instead —
# before any header is included in any TU that links s7. No-op on Windows.
if(NOT WIN32)
    target_compile_definitions(s7 INTERFACE _GNU_SOURCE)
endif()
