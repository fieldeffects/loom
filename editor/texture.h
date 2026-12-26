#pragma once
/**
 * @file editor/texture.h
 * @brief Header-only PNG loader for mesh textures (the TEXTURE checkbox loads
 *        assets/1.png and assets/2.png — one per texture index — onto the
 *        extracted mesh; a net part whose material id is n uses n.png.
 *        Textures live on the net mesh, never on the field's plane layers).
 *
 * Decoding uses the vanilla stb_image copy vendored in the tracy submodule
 * (third_party/tracy/profiler/src/stb_image.h) — the same copy
 * utility/png2manifold uses, no new dependency. The implementation macro is
 * defined here; loom is a single translation unit (main.c includes
 * editor.h), and loom-tests does not include editor.h, so this is the only
 * STB_IMAGE_IMPLEMENTATION in the loom target. When the header is not on
 * the include path the loader degrades to a stub returning nullptr.
 */

#if defined(__has_include)
    #if __has_include("stb_image.h")
        #define LOOM_HAVE_STB_IMAGE 1
    #endif
#endif

#include <stddef.h>
#include <stdint.h>
#if !defined(_WIN32)
    #include <sys/types.h>
    #include <unistd.h>   /* readlink */
#endif

#if defined(LOOM_HAVE_STB_IMAGE)
    #if defined(_MSC_VER)
        #pragma warning(push, 0)
    #elif defined(__GNUC__) || defined(__clang__)
        #pragma GCC diagnostic push
        #pragma GCC diagnostic ignored "-Wpedantic"
        #pragma GCC diagnostic ignored "-Wunused-function"
        #pragma GCC diagnostic ignored "-Wsign-compare"
    #endif
    #define STB_IMAGE_IMPLEMENTATION
    #include "stb_image.h"
    #if defined(_MSC_VER)
        #pragma warning(pop)
    #elif defined(__GNUC__) || defined(__clang__)
        #pragma GCC diagnostic pop
    #endif
#endif

/** @brief Load a PNG file as tightly packed RGBA8 (row-major, top-left
 *  origin — directly uploadable to VK_FORMAT_R8G8B8A8_UNORM).
 *  @return malloc'd pixel buffer (caller frees with free()), or nullptr when
 *          the file cannot be decoded (or stb_image is unavailable). */
[[nodiscard]] static uint8_t* texture_load_png(const char* restrict path,
                                                int* restrict out_w, int* restrict out_h) {
#if defined(LOOM_HAVE_STB_IMAGE)
    int comp = 0;
    return stbi_load(path, out_w, out_h, &comp, 4);   /* force RGBA8 */
#else
    (void)path; (void)out_w; (void)out_h;
    return nullptr;
#endif
}

/** @brief Directory of the running executable (trailing slash kept), so asset
 *  paths can be resolved independent of the process CWD. Empty string when
 *  it cannot be determined. */
static void texture_exe_dir(char* restrict buf, size_t cap) {
    buf[0] = '\0';
    if (cap < 2) return;
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(nullptr, buf, (DWORD)cap);
    size_t len = (n > 0 && n < cap) ? (size_t)n : 0;
    while (len > 0 && buf[len - 1] != '\\' && buf[len - 1] != '/') --len;
    buf[len] = '\0';
#else
    const ssize_t r = readlink("/proc/self/exe", buf, cap - 1);
    if (r > 0) {
        buf[r] = '\0';
        size_t len = (size_t)r;
        while (len > 0 && buf[len - 1] != '/') --len;
        buf[len] = '\0';
    }
#endif
}
