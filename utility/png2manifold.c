/**
 * @file utility/png2manifold.c
 * @brief png2manifold — standalone tool: extrude a PNG's colour data into a
 *        `.manifold` voxel asset (folder form, SPEC.md §2).
 *
 * Rule (for now): every pixel of the PNG becomes the same colour in ALL
 * plane layers along the z axis — the image is extruded into a slab of
 * `depth` layers. Volume dims are `(png_w, png_h, depth)`, axis `z`,
 * encoding `rgba` (SPEC §6: RGB = voxel colour, alpha = occupancy).
 *
 * Alpha rule: SPEC §6 allows only A ∈ {0, 255}, so the PNG alpha is
 * thresholded at 128 — A ≥ 128 → solid voxel (A=255, RGB kept), A < 128 →
 * empty voxel (all zero). A PNG without an alpha channel is fully solid.
 *
 * Output is the canonical FOLDER form (`out.manifold/manifest.scm` +
 * `out.manifold/layers/NNN.plane`, one identical PLANE per z slice, named
 * like `manifold-unpack` does) — directly loadable by the editor's
 * sfield_load_manifold. After writing, the tool re-parses and validates the
 * asset with the manifold library's own reader (duplicate-key reports on
 * repeated `(layer ...)` entries are ignored, exactly like the editor's
 * loader — see editor/manifold_io.h) and verifies every layer's pixels
 * against the source image.
 *
 * PNG decoding uses the stb_image copy vendored inside the SDL3 submodule —
 * no new dependency. PLANE writing uses the repo's plane/plane.h.
 *
 * usage: png2manifold <input.png> <output.manifold> <depth> [name]
 *   depth  number of z layers to extrude (≥ 1)
 *   name   optional display name (default: input basename w/o extension)
 *
 * exit:  0 ok · 1 io/validation failure · 2 usage error
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
    #include <direct.h>     /* _mkdir */
    #include <sys/stat.h>
#else
    #include <sys/stat.h>   /* mkdir, stat */
#endif

/* stb_image (public domain, v2.29) — we use the vanilla copy vendored in the
 * tracy submodule (the SDL3 copy is patched to call SDL internals and is not
 * usable standalone). Implementation lives in this TU only. Silence its
 * warnings: it's third-party C, not held to our -Wpedantic bar. */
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

#include "plane/plane.h"    /* repo root is on the include path (CMakeLists) */
#include "manifold.h"       /* manifold lib (linked), for post-write validation */

/* --- small helpers ------------------------------------------------------------ */

static void u_mkdir(const char* path) {
#if defined(_WIN32)
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

static bool u_is_dir(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return (st.st_mode & S_IFMT) == S_IFDIR;
}

static bool u_file_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/** malloc'd copy of @p s (strdup is POSIX, not C23 — keep the CRT portable). */
static char* u_strdup(const char* s) {
    const size_t n = strlen(s) + 1;
    char* out = malloc(n);
    if (out) memcpy(out, s, n);
    return out;
}

/** Basename of @p path without its extension, malloc'd (e.g. "a/b/tree.png" → "tree"). */
static char* u_base_name(const char* path) {
    const char* base = strrchr(path, '/');
#if defined(_WIN32)
    const char* base2 = strrchr(path, '\\');
    if (base2 && (!base || base2 > base)) base = base2;
#endif
    base = base ? base + 1 : path;
    const char* dot = strrchr(base, '.');
    const size_t n = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
    char* out = malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, base, n);
    out[n] = '\0';
    return out;
}

/** Write @p s as a manifoldscm string literal (only \\ and \" need escaping, §4). */
static void u_write_scm_string(FILE* f, const char* s) {
    fputc('"', f);
    for (const char* p = s; *p; ++p) {
        if (*p == '"' || *p == '\\') fputc('\\', f);
        fputc(*p, f);
    }
    fputc('"', f);
}

/* --- post-write validation (manifold library, same rules as the editor) ------ */

typedef struct {
    const char* dir;          /* folder-form root */
    void** allocs;            /* buffers handed out via load_layer */
    size_t nallocs, acap;
} UValCtx;

static void u_track(UValCtx* c, void* p) {
    if (c->nallocs == c->acap) {
        c->acap = c->acap ? c->acap * 2 : 16;
        c->allocs = realloc(c->allocs, c->acap * sizeof(void*));
    }
    c->allocs[c->nallocs++] = p;
}

/* ManifoldSource::load_layer — fetch one layer's PLANE bytes (SPEC §13-safe). */
static ManifoldStatus u_load_layer(void* vctx, const ManifoldNode* layer,
                                   const unsigned char** data, size_t* len,
                                   char* err, size_t errlen) {
    UValCtx* c = (UValCtx*)vctx;
    const char* rel = manifold_get_str(layer, "file");
    if (!rel || rel[0] == '/' || rel[0] == '\\' || strchr(rel, ':') || strstr(rel, "..")) {
        if (err) snprintf(err, errlen, "unsafe layer path");
        return MANIFOLD_EIO;
    }
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", c->dir, rel);
    FILE* fp = fopen(path, "rb");
    if (!fp) { if (err) snprintf(err, errlen, "cannot open %s", path); return MANIFOLD_EIO; }
    fseek(fp, 0, SEEK_END);
    const long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    unsigned char* buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf); fclose(fp);
        if (err) snprintf(err, errlen, "short read on %s", path);
        return MANIFOLD_EIO;
    }
    fclose(fp);
    u_track(c, buf);
    *data = buf;
    *len = (size_t)n;
    return MANIFOLD_OK;
}

/**
 * Re-parse <out>/manifest.scm, validate it with the library (SPEC §10) and
 * verify every layer decodes to exactly @p rgba. "duplicate key" reports on
 * the repeated (layer ...) entries are ignored — the editor's loader does
 * the same (editor/manifold_io.h); §3.1/§4.2 define that shape.
 */
static bool u_validate_output(const char* out, const char* manifest_path,
                              uint32_t w, uint32_t h, uint32_t depth,
                              const unsigned char* rgba) {
    ManifoldDoc doc = manifoldscm_parse_file(manifest_path);
    if (!doc.root) {
        fprintf(stderr, "png2manifold: re-parse %s: %s (line %zu)\n",
                manifest_path, doc.error ? doc.error : "?", doc.err_line);
        free(doc.error);
        return false;
    }
    UValCtx ctx = { .dir = out };
    ManifoldSource src = { .load_layer = u_load_layer, .load_scm = NULL, .ctx = &ctx };
    ManifoldIssue issues[64];
    const size_t ni = manifold_validate(doc.root, &src, issues, 64);
    bool ok = true;
    for (size_t i = 0; i < ni && i < 64; ++i) {
        if (strncmp(issues[i].msg, "duplicate key", 13) == 0) continue;
        fprintf(stderr, "png2manifold: validation: %s (line %zu)\n", issues[i].msg, issues[i].line);
        ok = false;
    }

    /* pixel-exact check: every z slice must equal the source image */
    for (uint32_t z = 0; z < depth && ok; ++z) {
        char path[1024];
        snprintf(path, sizeof path, "%s/layers/%03u.plane", out, z);
        FILE* fp = fopen(path, "rb");
        if (!fp) { fprintf(stderr, "png2manifold: cannot open %s\n", path); ok = false; break; }
        fseek(fp, 0, SEEK_END);
        const long n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        unsigned char* buf = malloc((size_t)n);
        if (!buf || fread(buf, 1, (size_t)n, fp) != (size_t)n) {
            free(buf); fclose(fp);
            fprintf(stderr, "png2manifold: short read on %s\n", path);
            ok = false;
            break;
        }
        fclose(fp);
        ManifoldImage img;
        memset(&img, 0, sizeof img);
        size_t consumed = 0;
        char err[256];
        if (manifold_image_decode(buf, (size_t)n, &img, &consumed, err, sizeof err) != MANIFOLD_OK) {
            fprintf(stderr, "png2manifold: layer %u decode: %s\n", z, err);
            ok = false;
        } else if (img.width != w || img.height != h ||
                   memcmp(img.pixels, rgba, (size_t)w * h * 4) != 0) {
            fprintf(stderr, "png2manifold: layer %u pixels differ from source PNG\n", z);
            ok = false;
        }
        manifold_image_free(&img);
        free(buf);
    }

    for (size_t i = 0; i < ctx.nallocs; ++i) free(ctx.allocs[i]);
    free(ctx.allocs);
    manifold_doc_free(doc);
    return ok;
}

/* --- main --------------------------------------------------------------------- */

static void usage(FILE* f, const char* argv0) {
    fprintf(f,
        "usage: %s <input.png> <output.manifold> <depth> [name]\n"
        "  Extrude a PNG into a folder-form .manifold voxel asset: every pixel\n"
        "  becomes the same colour in all <depth> layers along the z axis.\n"
        "  Pixel alpha < 128 -> empty voxel, otherwise solid (SPEC alpha is 0/255).\n"
        "  <output.manifold> is created as a directory (manifest.scm + layers/).\n"
        "  [name] is the asset's display name (default: input basename).\n",
        argv0);
}

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        usage(stderr, argv[0]);
        return 2;
    }
    const char* in_path = argv[1];
    const char* out = argv[2];
    char* end = NULL;
    const long depth_l = strtol(argv[3], &end, 10);
    if (!end || *end != '\0' || depth_l < 1) {
        fprintf(stderr, "png2manifold: <depth> must be a positive integer, got '%s'\n", argv[3]);
        return 2;
    }
    const uint32_t depth = (uint32_t)depth_l;
    char* name = (argc == 5) ? u_strdup(argv[4]) : u_base_name(in_path);
    if (!name) { fprintf(stderr, "png2manifold: out of memory\n"); return 1; }

    /* --- decode the PNG (always as RGBA8) --- */
    int w = 0, h = 0, n = 0;
    stbi_uc* png = stbi_load(in_path, &w, &h, &n, 4);
    if (!png) {
        fprintf(stderr, "png2manifold: cannot decode %s: %s\n", in_path, stbi_failure_reason());
        free(name);
        return 1;
    }
    const uint32_t W = (uint32_t)w, H = (uint32_t)h;

    /* --- SPEC §11 limits --- */
    if (W > MANIFOLD_MAX_DIM || H > MANIFOLD_MAX_DIM || depth > MANIFOLD_MAX_DIM) {
        fprintf(stderr, "png2manifold: dims %ux%ux%u exceed the per-axis limit %u\n",
                W, H, depth, MANIFOLD_MAX_DIM);
        stbi_image_free(png); free(name);
        return 1;
    }
    if ((uint64_t)W * H > MANIFOLD_MAX_LAYER_PX) {
        fprintf(stderr, "png2manifold: layer %ux%u exceeds the %u-pixel limit\n",
                W, H, MANIFOLD_MAX_LAYER_PX);
        stbi_image_free(png); free(name);
        return 1;
    }
    if ((uint64_t)W * H * depth > MANIFOLD_MAX_DIM_PROD || depth > MANIFOLD_MAX_LAYERS) {
        fprintf(stderr, "png2manifold: volume %ux%ux%u exceeds the SPEC §11 limits\n", W, H, depth);
        stbi_image_free(png); free(name);
        return 1;
    }

    /* --- RGBA8 layer pixels: alpha thresholded to {0,255} (SPEC §6) --- */
    const size_t npx = (size_t)W * H;
    unsigned char* rgba = malloc(npx * 4);
    if (!rgba) { fprintf(stderr, "png2manifold: out of memory\n"); stbi_image_free(png); free(name); return 1; }
    for (size_t i = 0; i < npx; ++i) {
        const stbi_uc* s = png + i * 4;
        unsigned char* d = rgba + i * 4;
        if (s[3] >= 128) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; }
        else             { d[0] = d[1] = d[2] = d[3] = 0; }
    }
    stbi_image_free(png);

    /* --- output folder --- */
    char manifest_path[1024];
    snprintf(manifest_path, sizeof manifest_path, "%s/manifest.scm", out);
    if (u_file_exists(manifest_path)) {
        fprintf(stderr, "png2manifold: %s already exists — refusing to overwrite\n", manifest_path);
        free(rgba); free(name);
        return 1;
    }
    if (u_file_exists(out) && !u_is_dir(out)) {
        fprintf(stderr, "png2manifold: %s exists and is not a directory\n", out);
        free(rgba); free(name);
        return 1;
    }
    char sub[1024];
    u_mkdir(out);
    snprintf(sub, sizeof sub, "%s/layers", out);
    u_mkdir(sub);

    /* --- one identical PLANE layer per z slice (shift=5 → stride = w*4 bytes) --- */
    Plane pl;
    if (!plane_alloc(&pl, W, H, 5) || plane_stride(W, 5) != (size_t)W * 4) {
        fprintf(stderr, "png2manifold: layer alloc failed\n");
        free(rgba); free(name);
        return 1;
    }
    memcpy(pl.data, rgba, npx * 4);
    for (uint32_t z = 0; z < depth; ++z) {
        snprintf(sub, sizeof sub, "%s/layers/%03u.plane", out, z);
        if (!plane_save(&pl, sub)) {
            fprintf(stderr, "png2manifold: cannot write %s: %s\n", sub, strerror(errno));
            plane_free(&pl); free(rgba); free(name);
            return 1;
        }
    }
    plane_free(&pl);

    /* --- manifest (folder form, same shape the editor's save writes) --- */
    FILE* mf = fopen(manifest_path, "wb");
    if (!mf) {
        fprintf(stderr, "png2manifold: cannot write %s: %s\n", manifest_path, strerror(errno));
        free(rgba); free(name);
        return 1;
    }
    fprintf(mf, "(manifold\n  (version 1)\n  (name ");
    u_write_scm_string(mf, name);
    fprintf(mf, ")\n  (dims %u %u %u)\n  (axis z)\n  (encoding rgba)\n  (layers\n", W, H, depth);
    for (uint32_t z = 0; z < depth; ++z)
        fprintf(mf, "    (layer (z %u) (x 0) (y 0) (w %u) (h %u) (file \"layers/%03u.plane\"))\n",
                z, W, H, z);
    fprintf(mf, "  ))\n");
    const bool wok = (ferror(mf) == 0);
    fclose(mf);
    free(name);
    if (!wok) {
        fprintf(stderr, "png2manifold: error writing %s\n", manifest_path);
        free(rgba);
        return 1;
    }

    /* --- self-check with the manifold library --- */
    if (!u_validate_output(out, manifest_path, W, H, depth, rgba)) {
        free(rgba);
        return 1;
    }
    free(rgba);

    printf("png2manifold: %s → %s  (%ux%ux%u voxels, %u identical z-layers, encoding rgba)\n",
           in_path, out, W, H, depth, depth);
    return 0;
}
