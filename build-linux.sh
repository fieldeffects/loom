#!/usr/bin/env bash
# Build Loom as C23 on Linux using Clang and Ninja (does not run it).
#
# All dependencies (SDL3, Vulkan-Headers, Vulkan-Loader, glslang, Tracy) are
# git submodules built from source — no external SDK installation is required
# beyond a C/C++ toolchain, CMake, Ninja and Python 3 (glslang needs it at
# build time for the Vulkan renderer).
#
# First time only:
#     git submodule update --init --recursive
#
# Examples:
#     ./build-linux.sh
#     ./build-linux.sh --configuration Debug
#     ./build-linux.sh --renderer opengl     # needs system OpenGL dev libs
#     ./build-linux.sh --no-tracy
set -euo pipefail

CONFIGURATION=Release
RENDERER=vulkan
TRACY=ON
BUILD_DIR=""
JOBS="$(nproc 2>/dev/null || echo 4)"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --configuration|-c) CONFIGURATION="$2"; shift 2 ;;
        --renderer|-r)      RENDERER="$2"; shift 2 ;;
        --build-dir|-b)     BUILD_DIR="$2"; shift 2 ;;
        --jobs|-j)          JOBS="$2"; shift 2 ;;
        --no-tracy)         TRACY=OFF; shift ;;
        -h|--help)
            sed -n '2,16p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

case "$CONFIGURATION" in Debug|Release|RelWithDebInfo|MinSizeRel) ;; *)
    echo "invalid configuration: $CONFIGURATION" >&2; exit 2 ;; esac
case "$RENDERER" in vulkan|opengl) ;; *)
    echo "invalid renderer: $RENDERER (vulkan|opengl)" >&2; exit 2 ;; esac

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

for tool in cmake ninja clang python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Cannot find '$tool'. Install it or add it to PATH." >&2
        exit 1
    fi
done
CLANGXX="$(dirname "$(command -v clang)")/clang++"
command -v "$CLANGXX" >/dev/null 2>&1 || CLANGXX=clang++

# All third-party deps are submodules — verify they are initialized.
# field is header-only and has no CMakeLists.txt, so check its main header instead.
required_files=(field/field.h glfw/CMakeLists.txt s7/s7.c manifold/include/manifold.h third_party/SDL3/CMakeLists.txt)
if [[ "$RENDERER" == vulkan ]]; then
    required_files+=(third_party/Vulkan-Headers/CMakeLists.txt third_party/Vulkan-Loader/CMakeLists.txt third_party/glslang/CMakeLists.txt third_party/tracy/CMakeLists.txt)
fi
for f in "${required_files[@]}"; do
    if [[ ! -e "$REPO/$f" ]]; then
        echo "Submodule file '$f' is missing. Run: git submodule update --init --recursive" >&2
        exit 1
    fi
done

if [[ -z "$BUILD_DIR" ]]; then
    BUILD_DIR="$REPO/build/linux-$CONFIGURATION"
fi

echo "Building $CONFIGURATION with clang ($RENDERER renderer) into $BUILD_DIR"
cmake -S "$REPO" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_C_COMPILER="$(command -v clang)" \
    -DCMAKE_CXX_COMPILER="$CLANGXX" \
    -DCMAKE_BUILD_TYPE="$CONFIGURATION" \
    -DLOOM_RENDERER="$RENDERER" \
    -DLOOM_TRACY="$TRACY" \
    -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build "$BUILD_DIR" --parallel "$JOBS"

echo "Built: $BUILD_DIR/loom"
echo "Run:   $BUILD_DIR/loom            # interactive editor (needs a display + Vulkan)"
echo "       $BUILD_DIR/loom-tests      # data-level tests"
echo "       $BUILD_DIR/loom --headless # host-integration checks + PPM capture"
