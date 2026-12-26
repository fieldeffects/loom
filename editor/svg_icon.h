/**
 * @file editor/svg_icon.h
 * @brief Header-only SVG icon rasterizer for sidebar toggle icons.
 *
 * The UI icons in assets/ui/icons/ are Tabler outline SVGs (24x24 viewBox,
 * stroke-based). Rasterizing the SVG at the exact sprite size avoids the
 * transparent padding baked into the exported PNGs (which made the icons
 * smaller than their buttons). Uses nanosvg (public domain, vendored in
 * third_party/nanosvg — single-header, implementation compiled here like
 * stb_image: loom is a single translation unit). When the header is not on
 * the include path the loader degrades to a stub returning nullptr and the
 * caller falls back to the PNG / procedural glyph.
 */

#if defined(__has_include)
    #if __has_include("nanosvg.h") && __has_include("nanosvgrast.h")
        #define LOOM_HAVE_NANOSVG 1
    #endif
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(LOOM_HAVE_NANOSVG)
    #if defined(_MSC_VER)
        #pragma warning(push, 0)
    #elif defined(__GNUC__) || defined(__clang__)
        #pragma GCC diagnostic push
        #pragma GCC diagnostic ignored "-Wpedantic"
        #pragma GCC diagnostic ignored "-Wunused-function"
        #pragma GCC diagnostic ignored "-Wsign-compare"
        #pragma GCC diagnostic ignored "-Wunused-parameter"
        #pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    #endif
    #define NANOSVG_IMPLEMENTATION
    #include "nanosvg.h"
    #define NANOSVGRAST_IMPLEMENTATION
    #include "nanosvgrast.h"
    #if defined(_MSC_VER)
        #pragma warning(pop)
    #elif defined(__GNUC__) || defined(__clang__)
        #pragma GCC diagnostic pop
    #endif
#endif

/** @brief Rasterize SVG source text to a tightly packed RGBA8 square.
 *  @details The icon is rendered at exactly size x size px (the SVG viewBox
 *           is scaled to fit), so the glyph fills the target with the icon's
 *           own proportions — no PNG canvas padding. Stroke/fill colour is
 *           irrelevant here: callers tint the RGB themselves and keep alpha.
 *  @param data  NUL-terminated SVG source (not modified; copied internally —
 *               nsvgParse wants a mutable buffer).
 *  @return malloc'd size*size*4 buffer (caller frees), or nullptr when the
 *          source cannot be parsed or nanosvg is unavailable. */
[[nodiscard]] static uint8_t* svg_icon_parse_rgba(const char* restrict data,
                                                   uint32_t size) {
#if defined(LOOM_HAVE_NANOSVG)
    if (!data) return nullptr;
    const size_t len = strlen(data);
    char* buf = (char*)malloc(len + 1);
    if (!buf) return nullptr;
    memcpy(buf, data, len + 1);

    NSVGimage* img = nsvgParse(buf, "px", 96.0f);
    free(buf);
    if (!img || img->width <= 0.0f || img->height <= 0.0f) {
        if (img) nsvgDelete(img);
        return nullptr;
    }
    const float scale = (float)size / img->width;
    uint8_t* out = (uint8_t*)malloc((size_t)size * size * 4);
    if (!out) { nsvgDelete(img); return nullptr; }
    NSVGrasterizer* rast = nsvgCreateRasterizer();
    if (!rast) { free(out); nsvgDelete(img); return nullptr; }
    nsvgRasterize(rast, img, 0.0f, 0.0f, scale, out, (int)size, (int)size, (int)size * 4);
    nsvgDeleteRasterizer(rast);
    nsvgDelete(img);
    return out;
#else
    (void)data; (void)size;
    return nullptr;
#endif
}

/** @brief Rasterize an SVG icon file (same as svg_icon_parse_rgba, but reads
 *         the source from a file first).
 *  @return malloc'd size*size*4 buffer (caller frees), or nullptr when the
 *          file cannot be read/parsed or nanosvg is unavailable. */
[[nodiscard]] static uint8_t* svg_icon_load_rgba(const char* restrict path,
                                                uint32_t size) {
#if defined(LOOM_HAVE_NANOSVG)
    FILE* f = fopen(path, "rb");
    if (!f) return nullptr;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) { fclose(f); return nullptr; }
    char* buf = (char*)malloc((size_t)len + 1);
    if (!buf) { fclose(f); return nullptr; }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) { free(buf); fclose(f); return nullptr; }
    fclose(f);
    buf[len] = '\0';
    uint8_t* out = svg_icon_parse_rgba(buf, size);
    free(buf);
    return out;
#else
    (void)path; (void)size;
    return nullptr;
#endif
}
