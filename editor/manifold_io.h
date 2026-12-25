/**
 * @file editor/manifold_io.h
 * @brief Save/load the volume as a `.manifold` voxel asset (manifold/ submodule,
 *        consumed read-only) instead of an ad-hoc .plane stack.
 *
 * SAVE writes the canonical FOLDER form (SPEC.md §2): `dir/manifest.scm` +
 * cropped RGBA8 palette PLANE layers under `dir/layers/` + the exact float
 * SDF slices under `dir/sdf/` (referenced from `(meta (sdf-dir "sdf"))` —
 * unknown keys are ignored by conforming readers, SPEC §4). Occupancy is
 * the alpha byte; the R byte is the palette index = material id.
 *
 * LOAD accepts the folder form AND the packed single-file form, parsed and
 * validated with the manifold library's own reader (manifoldscm_parse_file /
 * manifold_open_packed + manifold_validate + manifold_image_decode).
 * If the asset carries our `sdf/` slices the round-trip is cell-exact;
 * foreign assets (occupancy only) get a ±0.5 cell band and are re-meshed.
 *
 * Header-only, single-TU style like the rest of editor/. Needs meshsw.h
 * (MaterialParams) and sfield.h (SField + plane.h) included before it.
 */
#pragma once

#include "sfield.h"       /* SField, SFCoord, ../plane/plane.h */
#include "meshsw.h"       /* MaterialParams */
#include "manifold.h"     /* manifoldscm parser, packed reader, validator */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
    #include <direct.h>     /* _mkdir */
    #include <sys/stat.h>   /* stat */
#else
    #include <sys/stat.h>   /* mkdir, stat */
#endif

/* --- small path helpers ------------------------------------------------------- */

static inline void mf_mkdir(const char* path) {
#if defined(_WIN32)
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

static inline bool mf_is_dir(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return (st.st_mode & S_IFMT) == S_IFDIR;
}

/* --- numeric accessors (the library exposes get_int/get_str only) --------- */

/** @brief Numeric value of a node: MANIFOLD_REAL -> d, MANIFOLD_INT -> i. */
static inline bool mf_node_num(const ManifoldNode* restrict n, double* restrict out) {
    if (!n) return false;
    if (n->kind == MANIFOLD_REAL) { *out = n->d; return true; }
    if (n->kind == MANIFOLD_INT)  { *out = (double)n->i; return true; }
    return false;
}

/** @brief Read a (key number) pair as a double. */
static inline bool mf_get_num(const ManifoldNode* restrict list, const char* restrict key,
                             double* restrict out) {
    const ManifoldNode* k = manifold_key(list, key);
    return k && k->count >= 2 && mf_node_num(k->items[1], out);
}

/* --- SAVE: folder form ---------------------------------------------------------- */

/**
 * @brief Write the volume as a `.manifold` folder asset at @p dir
 *        (e.g. "loom-save.manifold"): manifest.scm + layers/*.plane (RGBA8
 *        occupancy+palette, cropped per-slice rects, empty slices omitted) +
 *        sdf/*.plane (exact float SDF, same rects, meta-referenced).
 *        The scene light(s) ride along as a top-level (light ...) key —
 *        SPEC §4: unknown keys are ignored by conforming readers. Point
 *        lights are written as indexed entries ((0 (...)) (1 (...))) so the
 *        validator's duplicate-key rule (which only inspects symbol-headed
 *        children) stays quiet.
 */
static bool sfield_save_manifold(const SField* restrict f,
                                const MaterialParams mats[8],
                                const EditorLight* restrict light,
                                const EditorPointLight* restrict points, uint32_t npoints,
                                const char* restrict dir) {
    const int32_t W = f->bmax.x - f->bmin.x;
    const int32_t H = f->bmax.y - f->bmin.y;
    const int32_t D = f->bmax.z - f->bmin.z;
    if (W <= 0 || H <= 0 || D <= 0) return false;

    char sub[1024];
    mf_mkdir(dir);
    snprintf(sub, sizeof sub, "%s/layers", dir);  mf_mkdir(sub);
    snprintf(sub, sizeof sub, "%s/sdf", dir);     mf_mkdir(sub);

    FILE* mf = NULL;
    snprintf(sub, sizeof sub, "%s/manifest.scm", dir);
    mf = fopen(sub, "wb");
    if (!mf) return false;

    /* header */
    fprintf(mf, "(manifold\n  (version 1)\n  (name \"loom-save\")\n");
    fprintf(mf, "  (dims %d %d %d)\n  (axis z)\n  (encoding palette)\n", W, H, D);
    fprintf(mf, "  (palette\n");
    for (int i = 0; i < 8; ++i)
        fprintf(mf, "    (%d (color %u %u %u))\n", i,
                (unsigned)roundf(mats[i].r * 255.0f),
                (unsigned)roundf(mats[i].g * 255.0f),
                (unsigned)roundf(mats[i].b * 255.0f));
    fprintf(mf, "  )\n  (meta (sdf-dir \"sdf\"))\n");
    /* the scene light(s) — plain decimal floats (the manifoldscm grammar has
     * no exponents, so %.9g is out; %.9f always round-trips a float here) */
    if (light) {
        fprintf(mf, "  (light (sun (dir %.9f %.9f %.9f) (ambient %.9f) (intensity %.9f))",
                (double)light->dx, (double)light->dy, (double)light->dz,
                (double)light->ambient, (double)light->intensity);
        if (points && npoints > 0) {
            fprintf(mf, "\n         (points");
            for (uint32_t i = 0; i < npoints && i < EDITOR_MAX_POINT_LIGHTS; ++i) {
                const EditorPointLight* p = &points[i];
                fprintf(mf, "\n           (%u (x %.9f) (y %.9f) (z %.9f) (r %.9f) (g %.9f) (b %.9f) (intensity %.9f))",
                        i, (double)p->x, (double)p->y, (double)p->z,
                        (double)p->r, (double)p->g, (double)p->b, (double)p->intensity);
            }
            fprintf(mf, ")");
        }
        fprintf(mf, ")\n");
    }
    fprintf(mf, "  (layers\n");

    /* per-slice cropped layers + matching exact-SDF slices */
    unsigned lidx = 0;
    for (int32_t z = 0; z < D; ++z) {
        int32_t minx = W, miny = H, maxx = -1, maxy = -1;
        for (int32_t y = 0; y < H; ++y)
            for (int32_t x = 0; x < W; ++x)
                if (sfield_get_sdf(f, f->bmin.x + x, f->bmin.y + y, f->bmin.z + z) < 0.0f) {
                    if (x < minx) minx = x;
                    if (x > maxx) maxx = x;
                    if (y < miny) miny = y;
                    if (y > maxy) maxy = y;
                }
        if (maxx < 0) continue;   /* empty slice: absent from the manifest */

        const uint32_t w = (uint32_t)(maxx - minx + 1);
        const uint32_t h = (uint32_t)(maxy - miny + 1);
        Plane pl, ps;
        if (!plane_alloc(&pl, w, h, 5)) { fclose(mf); return false; }
        if (!plane_alloc(&ps, w, h, 5)) { plane_free(&pl); fclose(mf); return false; }
        for (uint32_t py = 0; py < h; ++py)
            for (uint32_t px = 0; px < w; ++px) {
                const int32_t wx = f->bmin.x + minx + (int32_t)px;
                const int32_t wy = f->bmin.y + miny + (int32_t)py;
                const int32_t wz = f->bmin.z + z;
                const float s = sfield_get_sdf(f, wx, wy, wz);
                const uint8_t m = sfield_get_mat(f, wx, wy, wz);
                /* RGBA8 in memory order R,G,B,A: A = occupancy, R = palette idx */
                const uint32_t pix = (s < 0.0f) ? (0xFF000000u | m) : 0u;
                plane_set(&pl, px, py, pix);
                uint32_t bits;
                memcpy(&bits, &s, sizeof bits);
                plane_set(&ps, px, py, bits);
            }
        char path[1024];
        snprintf(path, sizeof path, "%s/layers/%03u.plane", dir, lidx);
        const bool ok1 = plane_save(&pl, path);
        snprintf(path, sizeof path, "%s/sdf/%03u.plane", dir, lidx);
        const bool ok2 = plane_save(&ps, path);
        plane_free(&pl);
        plane_free(&ps);
        if (!ok1 || !ok2) { fclose(mf); return false; }
        fprintf(mf, "    (layer (z %d) (x %d) (y %d) (w %u) (h %u) (file \"layers/%03u.plane\"))\n",
                z, minx, miny, w, h, lidx);
        ++lidx;
    }
    fprintf(mf, "  ))\n");
    fclose(mf);
    return true;
}

/* --- LOAD: folder or packed, via the manifold library ---------------------------- */

typedef struct {
    const char* dir;          /* folder-form root (NULL for packed) */
    ManifoldPacked* packed;   /* packed form (NULL for folder) */
    void** allocs;            /* buffers handed out via load_layer (freed after) */
    size_t nallocs, acap;
} MFSource;

static void mf_track(MFSource* restrict c, void* p) {
    if (c->nallocs == c->acap) {
        c->acap = c->acap ? c->acap * 2 : 16;
        c->allocs = realloc(c->allocs, c->acap * sizeof(void*));
    }
    c->allocs[c->nallocs++] = p;
}

/** ManifoldSource::load_layer — fetch one layer's PLANE bytes (SPEC §13-safe). */
static ManifoldStatus mf_load_layer(void* vctx, const ManifoldNode* layer,
                                   const unsigned char** data, size_t* len,
                                   char* err, size_t errlen) {
    MFSource* c = (MFSource*)vctx;
    if (c->packed) {
        for (size_t i = 0; i < c->packed->nlayers; ++i)
            if (c->packed->layers[i] == layer) {
                *data = c->packed->data + c->packed->off[i];
                *len  = c->packed->len[i];
                return MANIFOLD_OK;
            }
        if (err) snprintf(err, errlen, "layer missing from packed stream");
        return MANIFOLD_EIO;
    }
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
    mf_track(c, buf);
    *data = buf;
    *len = (size_t)n;
    return MANIFOLD_OK;
}

/**
 * @brief Load a `.manifold` asset into the volume (full replace: every
 *        existing cell is reset to empty first). @p path is either a folder
 *        (containing manifest.scm) or a packed single-file .manifold.
 *
 * Exact float SDF is restored when the asset has our meta sdf-dir slices;
 * otherwise cells get a ±0.5 band (surface at cell boundaries) and the whole
 * volume is re-meshed. All chunks are marked dirty either way.
 *
 * If the asset carries our top-level (light ...) key, the scene light is
 * written to the optional out-params (out_points is capped at
 * EDITOR_MAX_POINT_LIGHTS entries; *out_npoints receives the count).
 */
static bool sfield_load_manifold(SField* restrict f,
                                 const MaterialParams mats[8],
                                 const char* restrict path,
                                 EditorLight* restrict out_light,
                                 EditorPointLight* restrict out_points,
                                 uint32_t* restrict out_npoints) {
    char err[256] = { 0 };
    ManifoldDoc doc = { 0 };
    ManifoldPacked packed;
    memset(&packed, 0, sizeof packed);
    bool is_packed = false;
    if (!mf_is_dir(path)) {
        is_packed = true;
        if (manifold_open_packed(path, &packed, err, sizeof err) != MANIFOLD_OK) {
            fprintf(stderr, "[manifold] open %s: %s\n", path, err);
            return false;
        }
    } else {
        char mpath[1024];
        snprintf(mpath, sizeof mpath, "%s/manifest.scm", path);
        doc = manifoldscm_parse_file(mpath);
        if (!doc.root) {
            fprintf(stderr, "[manifold] parse %s: %s (line %zu)\n",
                    mpath, doc.error ? doc.error : "?", doc.err_line);
            free(doc.error);
            return false;
        }
    }
    const ManifoldNode* root = is_packed ? packed.doc.root : doc.root;

    /* validate with the library (SPEC §10) */
    MFSource src = { 0 };
    src.dir = is_packed ? NULL : path;
    src.packed = is_packed ? &packed : NULL;
    ManifoldSource msrc = { .load_layer = mf_load_layer, .load_scm = NULL, .ctx = &src };
    ManifoldIssue issues[16];
    const size_t ni = manifold_validate(root, &msrc, issues, 16);
    size_t fatal = 0;
    for (size_t i = 0; i < ni && i < 16; ++i) {
        /* SPEC §4: duplicate keys are a manifold-check error; readers must
         * tolerate them (first occurrence wins for key lookup). The
         * validator flags repeated (layer ...) entries in one (layers ...)
         * list, but §3.1/§4.2 define exactly that shape and
         * manifold_collect_layers reads every entry — so duplicate-key
         * reports are not fatal for a reader, everything else is. */
        if (strncmp(issues[i].msg, "duplicate key", 13) == 0) continue;
        fprintf(stderr, "[manifold] validation: %s (line %zu)\n", issues[i].msg, issues[i].line);
        ++fatal;
    }
    if (fatal > 0) {
        for (size_t i = 0; i < src.nallocs; ++i) free(src.allocs[i]);
        free(src.allocs);
        if (is_packed) manifold_packed_free(&packed); else manifold_doc_free(doc);
        return false;
    }

    /* dims must match the volume workspace */
    const ManifoldNode* dims = manifold_key(root, "dims");   /* (dims x y z): items[1..3] */
    const int64_t W = dims && dims->count >= 4 ? dims->items[1]->i : 0;
    const int64_t H = dims && dims->count >= 4 ? dims->items[2]->i : 0;
    const int64_t D = dims && dims->count >= 4 ? dims->items[3]->i : 0;
    if (W != f->bmax.x - f->bmin.x || H != f->bmax.y - f->bmin.y || D != f->bmax.z - f->bmin.z) {
        fprintf(stderr, "[manifold] dims %lldx%lldx%lld != workspace %dx%dx%d\n",
                (long long)W, (long long)H, (long long)D,
                (int)(f->bmax.x - f->bmin.x), (int)(f->bmax.y - f->bmin.y),
                (int)(f->bmax.z - f->bmin.z));
        for (size_t i = 0; i < src.nallocs; ++i) free(src.allocs[i]);
        free(src.allocs);
        if (is_packed) manifold_packed_free(&packed); else manifold_doc_free(doc);
        return false;
    }
    /* scene light(s) from our optional top-level (light ...) key */
    if (out_light || (out_points && out_npoints)) {
        const ManifoldNode* ln = manifold_key(root, "light");
        if (ln) {
            double v;
            if (out_light) {
                const ManifoldNode* sun = manifold_key(ln, "sun");
                if (sun) {
                    const ManifoldNode* dir = manifold_key(sun, "dir");
                    if (dir && dir->count >= 4) {
                        if (mf_node_num(dir->items[1], &v)) out_light->dx = (float)v;
                        if (mf_node_num(dir->items[2], &v)) out_light->dy = (float)v;
                        if (mf_node_num(dir->items[3], &v)) out_light->dz = (float)v;
                    }
                    if (mf_get_num(sun, "ambient", &v))   out_light->ambient = (float)v;
                    if (mf_get_num(sun, "intensity", &v)) out_light->intensity = (float)v;
                }
            }
            if (out_points && out_npoints) {
                uint32_t n = 0;
                const ManifoldNode* pts = manifold_key(ln, "points");
                if (pts) {
                    /* entries are (i (x ..) (y ..) ...) — the key lists are the
                     * entry's direct children (index head is an INT, not a key) */
                    for (size_t i = 1; i < pts->count && n < EDITOR_MAX_POINT_LIGHTS; ++i) {
                        const ManifoldNode* e = pts->items[i];
                        if (!e || e->kind != MANIFOLD_LIST || e->count < 2) continue;
                        EditorPointLight p = { 0 };
                        if (mf_get_num(e, "x", &v))         p.x = (float)v;
                        if (mf_get_num(e, "y", &v))         p.y = (float)v;
                        if (mf_get_num(e, "z", &v))         p.z = (float)v;
                        if (mf_get_num(e, "r", &v))         p.r = (float)v;
                        if (mf_get_num(e, "g", &v))         p.g = (float)v;
                        if (mf_get_num(e, "b", &v))         p.b = (float)v;
                        if (mf_get_num(e, "intensity", &v)) p.intensity = (float)v;
                        out_points[n++] = p;
                    }
                }
                *out_npoints = n;
            }
        }
    }

    const char* axis = manifold_get_str(root, "axis");
    if (!axis) axis = "z";
    const char* encoding = manifold_get_str(root, "encoding");
    if (!encoding) encoding = "rgba";
    const char* sdf_dir = NULL;
    const ManifoldNode* meta = manifold_key(root, "meta");
    if (meta) sdf_dir = manifold_get_str(meta, "sdf-dir");

    /* full replace: reset every existing cell to empty + dirty */
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) {
        SFieldChunk* ch = &f->chunks[ci];
        for (uint32_t i = 0; i < SFIELD_CHUNK_VOL; ++i) {
            ch->sdf[i] = SFIELD_SDF_FAR;
            ch->mat[i] = 0;
            ch->flags[i] = 0;
        }
        ch->dirty = true;
    }

    /* collect layers in document order and apply each */
    const ManifoldNode** layers = NULL;
    size_t nlayers = 0;
    if (is_packed) {
        layers = packed.layers;
        nlayers = packed.nlayers;
    } else {
        nlayers = manifold_collect_layers(root, &layers);
    }

    const char ax = axis[0];
    /* rect keys per SPEC §5: the two axes other than the slice axis, x,y,z order */
    char u = 'x', v = 'y';
    if (ax == 'x')      { u = 'y'; v = 'z'; }
    else if (ax == 'y') { u = 'x'; v = 'z'; }

    bool ok = true;
    for (size_t li = 0; li < nlayers && ok; ++li) {
        const ManifoldNode* layer = layers[li];
        int64_t s = 0, a = 0, b = 0, w = 0, h = 0;
        char ukey[2] = { u, 0 }, vkey[2] = { v, 0 }, skey[2] = { ax, 0 };
        manifold_get_int(layer, skey, &s);
        manifold_get_int(layer, ukey, &a);
        manifold_get_int(layer, vkey, &b);
        manifold_get_int(layer, "w", &w);
        manifold_get_int(layer, "h", &h);
        if (w <= 0 || h <= 0) { ok = false; break; }

        const unsigned char* data = NULL;
        size_t len = 0;
        if (mf_load_layer(&src, layer, &data, &len, err, sizeof err) != MANIFOLD_OK) {
            fprintf(stderr, "[manifold] layer %zu: %s\n", li, err);
            ok = false;
            break;
        }
        ManifoldImage img;
        memset(&img, 0, sizeof img);
        size_t consumed = 0;
        if (manifold_image_decode(data, len, &img, &consumed, err, sizeof err) != MANIFOLD_OK) {
            fprintf(stderr, "[manifold] layer %zu decode: %s\n", li, err);
            ok = false;
            break;
        }
        (void)consumed;   /* whole PLANE file is one layer image */
        if (img.width != (uint32_t)w || img.height != (uint32_t)h) {
            fprintf(stderr, "[manifold] layer %zu: plane %ux%u != entry %lldx%lld\n",
                    li, img.width, img.height, (long long)w, (long long)h);
            manifold_image_free(&img);
            ok = false;
            break;
        }

        /* optional exact-SDF slice (our own folder-form saves): sdf/<same NNN>.plane.
         * plane_load is zero-copy, so the buffer is tracked in src.allocs and
         * stays alive until the allocs are freed after the layer loop. */
        Plane sp;
        memset(&sp, 0, sizeof sp);
        bool have_sdf = false;
        if (!is_packed && sdf_dir) {
            const char* file = manifold_get_str(layer, "file");
            if (file) {
                const char* base = strrchr(file, '/');
                base = base ? base + 1 : file;
                char spath[1024];
                snprintf(spath, sizeof spath, "%s/%s/%s", path, sdf_dir, base);
                FILE* fp = fopen(spath, "rb");
                if (fp) {
                    fseek(fp, 0, SEEK_END);
                    const long n = ftell(fp);
                    fseek(fp, 0, SEEK_SET);
                    uint8_t* buf = malloc((size_t)n);
                    if (buf && fread(buf, 1, (size_t)n, fp) == (size_t)n &&
                        plane_load(&sp, buf, (size_t)n) && sp.width == (uint32_t)w &&
                        sp.height == (uint32_t)h && sp.shift == 5) {
                        have_sdf = true;
                        mf_track(&src, buf);   /* keeps sp.data alive until the end */
                    } else {
                        free(buf);
                    }
                    fclose(fp);
                }
            }
        }

        for (int64_t py = 0; py < h && ok; ++py)
            for (int64_t px = 0; px < w && ok; ++px) {
                const unsigned char* px4 = img.pixels + ((size_t)py * img.width + (size_t)px) * 4;
                const uint8_t R = px4[0], A = px4[3];
                if (A != 0 && A != 255) continue;   /* validator flagged it; skip */
                /* SPEC §5 coordinate mapping (volume coords, 0-based) */
                int64_t vx, vy, vz;
                if (ax == 'z')      { vx = a + px; vy = b + py; vz = s; }
                else if (ax == 'y') { vx = a + px; vy = s;      vz = b + py; }
                else                { vx = s;      vy = a + px; vz = b + py; }
                const int32_t wx = f->bmin.x + (int32_t)vx;
                const int32_t wy = f->bmin.y + (int32_t)vy;
                const int32_t wz = f->bmin.z + (int32_t)vz;
                const int32_t ci = sfield_ensure_chunk(f, wx, wy, wz);
                if (ci < 0) { ok = false; break; }
                SFieldChunk* ch = &f->chunks[ci];
                const SFCoord cc = f->ccoord[ci];
                const uint32_t idx = sfield_local_index(f, wx - cc.x, wy - cc.y, wz - cc.z);
                float sdf;
                if (have_sdf) {
                    const uint64_t raw = plane_get(&sp, (uint32_t)px, (uint32_t)py);
                    memcpy(&sdf, &raw, sizeof sdf);
                } else {
                    sdf = (A == 255) ? -0.5f : 0.5f;   /* foreign asset: cell-boundary band */
                }
                ch->sdf[idx] = sdf;
                if (A == 255) {
                    uint8_t m;
                    if (strcmp(encoding, "palette") == 0) {
                        m = R < 8 ? R : 7;
                    } else {
                        /* rgba: nearest material colour */
                        float best = 1e30f;
                        m = 1;
                        for (int i = 0; i < 8; ++i) {
                            const float dr = (float)px4[0] - mats[i].r * 255.0f;
                            const float dg = (float)px4[1] - mats[i].g * 255.0f;
                            const float db = (float)px4[2] - mats[i].b * 255.0f;
                            const float d2 = dr * dr + dg * dg + db * db;
                            if (d2 < best) { best = d2; m = (uint8_t)i; }
                        }
                    }
                    ch->mat[idx] = m;
                }
            }
        manifold_image_free(&img);
    }

    for (size_t i = 0; i < src.nallocs; ++i) free(src.allocs[i]);
    free(src.allocs);
    if (!is_packed) {
        free((void*)layers);
        manifold_doc_free(doc);
    } else {
        manifold_packed_free(&packed);
    }
    if (!ok) return false;

    /* whole volume is dirty: remesh everything, bump the revision */
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) f->chunks[ci].dirty = true;
    ++f->revision;
    return true;
}
