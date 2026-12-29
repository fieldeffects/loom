/**
 * @file tests/test_mesh.c
 * @brief Data-level tests for the mesh slice: sparse SDF volume (editor/sfield.h),
 *        both iso-extractors — Naive Surface Nets (editor/snets.h) and Dual
 *        Contouring with QEF (editor/dcon.h) — chunk-border watertightness,
 *        determinism, and PLANE save/load round-trips.
 *
 * Deliberately a SMALL translation unit (it does not include editor/editor.h)
 * so it compiles in seconds — the fast iteration loop for the core. The
 * visual/software-raster checks live in `loom --headless` instead.
 *
 * Every check prints "ok:" / "FAIL:"; the process exit code is the failure count
 * (capped at 100). Run via the `loom-tests` CMake target.
 */
#include "editor/sfield.h"
#include "editor/snets.h"
#include "editor/dcon.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
    #include <direct.h>   /* _mkdir */
#else
    #include <sys/stat.h> /* mkdir */
#endif

static int g_fail = 0;
#define CHECK(cond, ...) do { \
    if (cond) { printf("  ok: " __VA_ARGS__); printf("\n"); } \
    else { ++g_fail; printf("  FAIL: " __VA_ARGS__); printf("\n"); } \
} while (0)

/* --- helpers ------------------------------------------------------------------ */

/** @brief The two switchable extractors (mirrors editor/editor.h EXT_*). */
enum { EXT_SNETS = 0, EXT_DCON = 1 };

/** @brief One mesh per chunk, parallel to f->chunks (indices are stable),
 *         plus scratch for both extractors; remesh_dirty dispatches on mode. */
typedef struct {
    SNMesh*   m;
    uint32_t  cap;
    int       mode;
    SNetsCtx  sn;
    DConCtx   dc;
} MeshStore;

static void mstore_init(MeshStore* s, uint32_t n, int mode) {
    memset(s, 0, sizeof(*s));
    s->mode = mode;
    if (!snets_ctx_init(&s->sn, n)) { fprintf(stderr, "snets ctx init failed\n"); exit(2); }
    if (!dcon_ctx_init(&s->dc, n)) { fprintf(stderr, "dcon ctx init failed\n"); exit(2); }
}

static void mstore_free(MeshStore* s) {
    for (uint32_t i = 0; i < s->cap; ++i) free(s->m[i].v);
    free(s->m);
    snets_ctx_free(&s->sn);
    dcon_ctx_free(&s->dc);
}

/** @brief Extract every dirty chunk once (the host's per-frame remesh). */
static void remesh_dirty(SField* f, MeshStore* s) {
    if (s->cap < f->chunk_count) {
        s->m = realloc(s->m, f->chunk_count * sizeof(SNMesh));
        memset(s->m + s->cap, 0, (f->chunk_count - s->cap) * sizeof(SNMesh));
        s->cap = f->chunk_count;
    }
    for (uint32_t i = 0; i < f->chunk_count; ++i)
        if (f->chunks[i].dirty) {
            if (s->mode == EXT_DCON)
                dcon_extract(f, i, &s->dc, &s->m[i]);
            else
                snets_extract(f, i, &s->sn, &s->m[i]);
        }
}

/** @brief Extract everything (fresh scene). */
static void remesh_all(SField* f, MeshStore* s) {
    for (uint32_t i = 0; i < f->chunk_count; ++i) f->chunks[i].dirty = true;
    remesh_dirty(f, s);
}

static uint64_t total_tris(const SField* f, const MeshStore* s) {
    uint64_t t = 0;
    for (uint32_t i = 0; i < f->chunk_count && i < s->cap; ++i) t += s->m[i].tri_count;
    return t;
}

/* quantized position key for edge/vertex matching across chunk duplicates */
static int64_t qkey(float v) {
    return (int64_t)lroundf(v * 8192.0f);   /* 1/8192 cell units */
}

/* --- tests -------------------------------------------------------------------- */

static void test_volume_basic(void) {
    printf("[volume] basic storage, lazy alloc, signs, materials\n");
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    CHECK(f.chunk_count == 0, "no chunks before edits");
    sfield_brush_sphere(&f, (SFCoord){ 3, 3, 10 }, 4.0f, 2, SFIELD_UNION);
    CHECK(f.chunk_count >= 1, "brush allocated chunks (%u)", f.chunk_count);
    CHECK(sfield_get_sdf(&f, 3, 3, 10) < 0.0f, "centre is solid (%f)", sfield_get_sdf(&f, 3, 3, 10));
    CHECK(sfield_get_sdf(&f, 30, 30, 30) == SFIELD_SDF_FAR, "untouched cell reads +FAR");
    CHECK(sfield_get_mat(&f, 3, 3, 10) == 2, "claimed cells carry the brush material");
    CHECK(sfield_get_sdf(&f, -12, -12, 10) == SFIELD_SDF_FAR, "negative coords untouched");
    /* negative-coordinate edit */
    sfield_brush_sphere(&f, (SFCoord){ -3, -3, 10 }, 2.0f, 1, SFIELD_UNION);
    CHECK(sfield_get_sdf(&f, -3, -3, 10) < 0.0f, "negative-coordinate edit is solid");
    CHECK(sfield_find_chunk(&f, (SFCoord){ -1, -1, 0 }) >= 0, "negative chunk allocated");
    sfield_free(&f);
}

static void test_sdf_analytic(void) {
    printf("[volume] SDF matches the analytic sphere near the surface\n");
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    const SFCoord c = { 10, 10, 10 };
    const float r = 4.0f;
    sfield_brush_sphere(&f, c, r, 1, SFIELD_UNION);
    /* analytic |cell centre - brush centre| - r vs stored samples along axes
     * (the brush centre is at the integer coordinate c, cell samples at +0.5) */
    float max_err = 0.0f;
    for (int i = -8; i <= 8; ++i) {
        const int32_t xs[3] = { c.x + i, c.x, c.x };
        const int32_t ys[3] = { c.y, c.y + i, c.y };
        const int32_t zs[3] = { c.z, c.z, c.z + i };
        for (int a = 0; a < 3; ++a) {
            const float dx = (float)xs[a] + 0.5f - (float)c.x;
            const float dy = (float)ys[a] + 0.5f - (float)c.y;
            const float dz = (float)zs[a] + 0.5f - (float)c.z;
            const float exact = sqrtf(dx * dx + dy * dy + dz * dz) - r;
            const float s = sfield_get_sdf(&f, xs[a], ys[a], zs[a]);
            if (fabsf(exact) < 2.0f) {   /* near-surface exactness is the contract */
                const float err = fabsf(s - exact);
                if (err > max_err) {
                    max_err = err;
                    if (err > 1.0f)
                        printf("    dbg: cell (%d,%d,%d) stored=%.3f exact=%.3f\n",
                               xs[a], ys[a], zs[a], s, exact);
                }
            }
            CHECK((s < 0.0f) == (exact < 0.0f), "sign matches analytic at offset %d axis %d", i, a);
        }
    }
    CHECK(max_err < 0.6f, "near-surface |sdf - analytic| < 0.6 (got %.3f)", max_err);
    /* gradient points outward at a surface point */
    float nx, ny, nz;
    sfield_gradient(&f, (float)c.x + 0.5f + r, (float)c.y + 0.5f, (float)c.z + 0.5f, &nx, &ny, &nz);
    CHECK(nx > 0.9f && fabsf(ny) < 0.2f && fabsf(nz) < 0.2f, "gradient is radial (+x at +x point: %.2f %.2f %.2f)", nx, ny, nz);
    /* subtract carves; composition keeps signs exact */
    sfield_brush_sphere(&f, (SFCoord){ c.x + 3, c.y, c.z }, 2.5f, 0, SFIELD_SUBTRACT);
    CHECK(sfield_get_sdf(&f, c.x + 3, c.y, c.z) > 0.0f, "carved cell is now empty");
    CHECK(sfield_get_sdf(&f, c.x - 3, c.y, c.z) < 0.0f, "uncarved side stays solid");
    sfield_free(&f);
}

static void test_single_chunk_extraction(int mode, const char* tag) {
    printf("[%s] single-chunk sphere: smooth, outward-oriented, materials\n", tag);
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    const SFCoord c = { 10, 10, 10 };
    const float r = 5.0f;
    sfield_brush_sphere(&f, c, r, 2, SFIELD_UNION);
    MeshStore s;
    mstore_init(&s, f.chunk, mode);
    remesh_all(&f, &s);
    const uint64_t tris = total_tris(&f, &s);
    CHECK(tris > 200, "sphere mesh has triangles (%llu)", (unsigned long long)tris);
    CHECK(tris < 20000, "and not a degenerate explosion (%llu)", (unsigned long long)tris);

    /* gather the sphere chunk's mesh */
    const int32_t ci = sfield_find_chunk(&f, (SFCoord){ 0, 0, 0 });
    CHECK(ci >= 0, "sphere chunk found");
    const SNMesh* m = &s.m[ci];
    CHECK(m->vert_count == m->tri_count * 3, "non-indexed soup: verts == 3*tris");
    bool in_bounds = true, outward = true, mats_ok = true, smooth = true;
    uint32_t coarse = 0;
    for (uint32_t i = 0; i < m->vert_count; i += 3) {
        for (int k = 0; k < 3; ++k) {
            const SNVertex* v = &m->v[i + k];
            const float dx = v->px - ((float)c.x + 0.5f);
            const float dy = v->py - ((float)c.y + 0.5f);
            const float dz = v->pz - ((float)c.z + 0.5f);
            const float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d > r + 1.5f || d < r - 1.5f) in_bounds = false;
            /* vertex normal vs radial direction (cells are coarse; most
             * vertices should agree, allow a small minority of outliers) */
            if (v->nx * dx + v->ny * dy + v->nz * dz < 0.0f) ++coarse;
            if (v->mat != 2) mats_ok = false;
        }
        /* face normal from winding vs centroid direction */
        const SNVertex* a = &m->v[i];
        const SNVertex* b = &m->v[i + 1];
        const SNVertex* cc = &m->v[i + 2];
        const float ux = b->px - a->px, uy = b->py - a->py, uz = b->pz - a->pz;
        const float wx = cc->px - a->px, wy = cc->py - a->py, wz = cc->pz - a->pz;
        const float fx = uy * wz - uz * wy, fy = uz * wx - ux * wz, fz = ux * wy - uy * wx;
        const float mx = (a->px + b->px + cc->px) / 3.0f - ((float)c.x + 0.5f);
        const float my = (a->py + b->py + cc->py) / 3.0f - ((float)c.y + 0.5f);
        const float mz = (a->pz + b->pz + cc->pz) / 3.0f - ((float)c.z + 0.5f);
        if (fx * mx + fy * my + fz * mz <= 0.0f) outward = false;
    }
    CHECK(in_bounds, "all vertices within +-1.5 cells of the analytic radius");
    CHECK(outward, "winding: every triangle faces away from the centre");
    CHECK(mats_ok, "all vertices carry the sphere material (2)");
    CHECK(coarse * 10 < m->vert_count, "gradient normals point outward (outliers %u/%u)", coarse, m->vert_count);

    /* smooth-silhouette metric: raster the mesh's x-y projection at 8x cell
     * resolution (filled triangles, edge-function test), then measure the
     * silhouette boundary length against the ideal circle. Stair-stepped
     * cubes inflate it toward 4/pi ~ 1.27; the smooth extraction must stay
     * well below. */
    {
        enum { R = 64, G = 2 * R };
        static bool cov[G][G];
        memset(cov, 0, sizeof cov);
        const float cx8 = ((float)c.x + 0.5f) * 8.0f, cy8 = ((float)c.y + 0.5f) * 8.0f;
        for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
            const float x0 = m->v[i].px * 8.0f - cx8, y0 = m->v[i].py * 8.0f - cy8;
            const float x1 = m->v[i + 1].px * 8.0f - cx8, y1 = m->v[i + 1].py * 8.0f - cy8;
            const float x2 = m->v[i + 2].px * 8.0f - cx8, y2 = m->v[i + 2].py * 8.0f - cy8;
            int minx = (int)floorf(fminf(x0, fminf(x1, x2))) - 1;
            int maxx = (int)ceilf(fmaxf(x0, fmaxf(x1, x2))) + 1;
            int miny = (int)floorf(fminf(y0, fminf(y1, y2))) - 1;
            int maxy = (int)ceilf(fmaxf(y0, fmaxf(y1, y2))) + 1;
            if (minx < -R) minx = -R;
            if (miny < -R) miny = -R;
            if (maxx > R - 1) maxx = R - 1;
            if (maxy > R - 1) maxy = R - 1;
            for (int py = miny; py <= maxy; ++py)
                for (int px = minx; px <= maxx; ++px) {
                    const float fx = (float)px + 0.5f, fy = (float)py + 0.5f;
                    /* edge functions; consistent winding -> same sign inside */
                    const float e0 = (x1 - x0) * (fy - y0) - (y1 - y0) * (fx - x0);
                    const float e1 = (x2 - x1) * (fy - y1) - (y2 - y1) * (fx - x1);
                    const float e2 = (x0 - x2) * (fy - y2) - (y0 - y2) * (fx - x2);
                    if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0))
                        cov[py + R][px + R] = true;
                }
        }
        /* count covered pixels ~ area; boundary pixels ~ perimeter */
        uint32_t area = 0, per = 0;
        for (int y = 0; y < 2 * R; ++y)
            for (int x = 0; x < 2 * R; ++x) {
                if (!cov[y][x]) continue;
                ++area;
                if (!cov[y][x + 1 < 2 * R ? x + 1 : x] || !cov[y][x ? x - 1 : x] ||
                    !cov[y + 1 < 2 * R ? y + 1 : y][x] || !cov[y ? y - 1 : y][x]) ++per;
            }
        const float rr = sqrtf((float)area / 3.14159265f);
        const float ideal = 2.0f * 3.14159265f * rr;
        const float ratio = ideal > 0 ? (float)per / ideal : 99.0f;
        CHECK(area > 1000, "silhouette coverage visible (%u px at 8x)", area);
        CHECK(ratio > 0.75f && ratio < 1.06f,
              "smooth silhouette: perimeter/ideal = %.3f (cube stairs would be ~1.27)", ratio);
        smooth = ratio < 1.06f;
    }
    CHECK(smooth, "perimeter metric recorded");
    mstore_free(&s);
    sfield_free(&f);
}

/* watertight cross-chunk test: hash every triangle edge by quantised
 * positions; a closed surface has exactly 2 triangles per edge everywhere.
 * Cracks -> an edge with 1; duplicates -> an edge with > 2. */
#define EDGE_HASH_BITS 20
#define EDGE_HASH_SIZE (1u << EDGE_HASH_BITS)

static uint64_t edge_hash(int64_t x0, int64_t y0, int64_t z0, int64_t x1, int64_t y1, int64_t z1) {
    /* order-independent */
    if (x0 > x1 || (x0 == x1 && (y0 > y1 || (y0 == y1 && z0 > z1)))) {
        int64_t t;
        t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        t = z0; z0 = z1; z1 = t;
    }
    uint64_t h = (uint64_t)x0 * 0x9E3779B97F4A7C15ull;
    h ^= (uint64_t)y0 * 0xC2B2AE3D27D4EB4Full + (uint64_t)z0 * 0x165667B19E3779F9ull;
    h ^= (uint64_t)x1 * 0x27D4EB2F165667C5ull + (uint64_t)y1 * 0x9E3779B97F4A7C15ull;
    h ^= (uint64_t)z1 * 0xC2B2AE3D27D4EB4Full;
    return h;
}

static void test_multichunk_borders(int mode, const char* tag) {
    printf("[%s] multi-chunk sphere at a chunk corner: watertight, no duplicates\n", tag);
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    /* centre the sphere exactly at a chunk corner (32,32,32) so it crosses
     * all 8 touching chunks */
    const SFCoord c = { 32, 32, 32 };
    const float r = 9.0f;
    sfield_brush_sphere(&f, c, r, 1, SFIELD_UNION);
    MeshStore s;
    mstore_init(&s, f.chunk, mode);
    remesh_all(&f, &s);
    CHECK(total_tris(&f, &s) > 400, "8-chunk sphere has geometry (%llu tris)",
          (unsigned long long)total_tris(&f, &s));

    uint32_t* counts = calloc(EDGE_HASH_SIZE, sizeof(uint32_t));
    uint64_t* keys = malloc((size_t)EDGE_HASH_SIZE * sizeof(uint64_t));
    uint32_t edges = 0, bad1 = 0, bad3 = 0, stored = 0;
    for (uint32_t ci = 0; ci < f.chunk_count; ++ci) {
        const SNMesh* m = &s.m[ci];
        for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
            for (int e = 0; e < 3; ++e) {
                const SNVertex* a = &m->v[i + e];
                const SNVertex* b = &m->v[i + (e + 1) % 3];
                const uint64_t h = edge_hash(qkey(a->px), qkey(a->py), qkey(a->pz),
                                              qkey(b->px), qkey(b->py), qkey(b->pz));
                const uint32_t slot = (uint32_t)(h & (EDGE_HASH_SIZE - 1));
                /* linear probe with the key stored for real matching */
                uint32_t j = slot;
                for (;;) {
                    if (counts[j] == 0) { counts[j] = 1; keys[j] = h; ++stored; break; }
                    if (keys[j] == h) { ++counts[j]; break; }
                    j = (j + 1) & (EDGE_HASH_SIZE - 1);
                }
                ++edges;
            }
        }
    }
    for (uint32_t j = 0; j < EDGE_HASH_SIZE; ++j) {
        if (counts[j] == 0) continue;
        if (counts[j] == 1) ++bad1;      /* crack: open boundary */
        else if (counts[j] > 2) ++bad3;  /* duplicate geometry */
    }
    CHECK(bad1 == 0, "no open edges: watertight across all 8 chunks (%u cracks)", bad1);
    CHECK(bad3 == 0, "no duplicated triangles across chunk ownership (%u)", bad3);
    CHECK(stored > 1000, "edge census meaningful (%u unique edges, %u total)", stored, edges);
    (void)edges;
    free(counts);
    free(keys);
    mstore_free(&s);
    sfield_free(&f);
}

static void test_determinism_and_dirty(void) {
    printf("[volume/snets] determinism + dirty-region remeshing\n");
    SField a, b;
    const SFCoord bmin = { -64, -64, 0 }, bmax = { 64, 64, 64 };
    sfield_init(&a, 32, bmin, bmax);
    sfield_init(&b, 32, bmin, bmax);
    sfield_scene_demo(&a, 20260101u);
    sfield_scene_demo(&b, 20260101u);
    MeshStore ma, mb;
    mstore_init(&ma, a.chunk, EXT_SNETS);
    mstore_init(&mb, b.chunk, EXT_SNETS);
    remesh_all(&a, &ma);
    remesh_all(&b, &mb);
    CHECK(a.chunk_count == b.chunk_count, "same chunk layout (%u)", a.chunk_count);
    bool identical = a.chunk_count == b.chunk_count;
    uint64_t tris = 0;
    for (uint32_t i = 0; identical && i < a.chunk_count; ++i) {
        if (ma.m[i].vert_count != mb.m[i].vert_count ||
            memcmp(ma.m[i].v, mb.m[i].v, (size_t)ma.m[i].vert_count * sizeof(SNVertex)) != 0)
            identical = false;
        tris += ma.m[i].tri_count;
    }
    CHECK(identical, "same seed -> byte-identical meshes (%llu tris)", (unsigned long long)tris);
    CHECK(tris > 2000, "demo scene has real geometry (%llu tris)", (unsigned long long)tris);

    /* dirty: after the full remesh nothing is dirty */
    uint32_t dirty = 0;
    for (uint32_t i = 0; i < a.chunk_count; ++i) dirty += a.chunks[i].dirty;
    CHECK(dirty == 0, "full remesh clears all dirty flags");
    /* one small edit well inside a single chunk dirties exactly that chunk
     * (brush AABB + the 1-cell halo stays within the chunk) */
    const int32_t target_ci = sfield_find_chunk(&a, sfield_chunk_coord(&a, 20, 20, 14));
    sfield_brush_sphere(&a, (SFCoord){ 20, 20, 14 }, 1.5f, 1, SFIELD_UNION);
    dirty = 0;
    for (uint32_t i = 0; i < a.chunk_count; ++i) dirty += a.chunks[i].dirty;
    CHECK(dirty == 1 && a.chunks[target_ci].dirty,
          "edit inside one chunk dirties exactly that chunk (%u)", dirty);
    const uint64_t before = total_tris(&a, &ma);
    remesh_dirty(&a, &ma);
    dirty = 0;
    for (uint32_t i = 0; i < a.chunk_count; ++i) dirty += a.chunks[i].dirty;
    CHECK(dirty == 0, "remesh consumes the dirty set (<= 1 extract per chunk)");
    /* a carve on the hill top must change the geometry */
    sfield_brush_sphere(&a, (SFCoord){ 0, 0, 17 }, 2.5f, 0, SFIELD_SUBTRACT);
    remesh_dirty(&a, &ma);
    CHECK(total_tris(&a, &ma) != before || before == 0, "carve changed the geometry (%llu -> %llu)",
          (unsigned long long)before, (unsigned long long)total_tris(&a, &ma));

    /* overhang + cavity exist in the demo scene */
    CHECK(sfield_get_sdf(&a, 22, 11, 24) < 0.0f && sfield_get_sdf(&a, 22, 11, 20) > 0.0f,
          "arch deck is an overhang (solid at z=24, empty below)");
    /* the carved cave: empty under a solid hill roof, with the ventilation
     * shaft punched through (enclosed-but-reachable cavity) */
    CHECK(sfield_get_sdf(&a, 0, 0, 8) > 0.0f, "cave interior is carved empty");
    CHECK(sfield_get_sdf(&a, 0, 0, 12) < 0.0f, "solid roof remains above the cave");
    CHECK(sfield_get_sdf(&a, 12, 0, 12) > 0.0f, "ventilation shaft is carved through the roof");
    mstore_free(&ma);
    mstore_free(&mb);
    sfield_free(&a);
    sfield_free(&b);
}

static void test_plane_roundtrip(void) {
    printf("[plane] save/load round-trip via .plane stacks\n");
#if defined(_WIN32)
    _mkdir("test-save");
#else
    mkdir("test-save", 0755);
#endif
    SField a, b;
    const SFCoord bmin = { -16, -16, 0 }, bmax = { 16, 16, 32 };
    sfield_init(&a, 32, bmin, bmax);
    sfield_init(&b, 32, bmin, bmax);
    sfield_scene_demo(&a, 7u);
    CHECK(sfield_save(&a, "test-save"), "save wrote .plane stacks (test-save/)");

    MeshStore ma, mb;
    mstore_init(&ma, a.chunk, EXT_SNETS);
    mstore_init(&mb, b.chunk, EXT_SNETS);
    remesh_all(&a, &ma);
    CHECK(sfield_load(&b, "test-save"), "load read the stacks back");
    remesh_all(&b, &mb);

    /* SDF + materials identical over the workspace */
    bool same = true;
    for (int32_t z = bmin.z; z < bmax.z; ++z)
        for (int32_t y = bmin.y; y < bmax.y; ++y)
            for (int32_t x = bmin.x; x < bmax.x; ++x) {
                if (sfield_get_sdf(&a, x, y, z) != sfield_get_sdf(&b, x, y, z) ||
                    sfield_get_mat(&a, x, y, z) != sfield_get_mat(&b, x, y, z)) {
                    same = false;
                    goto done;
                }
            }
done:
    CHECK(same, "loaded volume matches cell-for-cell (sdf + material)");
    bool meshes_same = a.chunk_count == b.chunk_count;
    for (uint32_t i = 0; meshes_same && i < a.chunk_count; ++i)
        if (ma.m[i].vert_count != mb.m[i].vert_count ||
            memcmp(ma.m[i].v, mb.m[i].v, (size_t)ma.m[i].vert_count * sizeof(SNVertex)) != 0)
            meshes_same = false;
    CHECK(meshes_same, "re-extracted meshes are byte-identical after reload");
    mstore_free(&ma);
    mstore_free(&mb);
    sfield_free(&a);
    sfield_free(&b);
}

static void test_terrain(void) {
    printf("[terrain] procedural terrain: determinism, coverage, clear\n");
    SField a, b, c, d;
    const SFCoord bmin = { -64, -64, 0 }, bmax = { 64, 64, 48 };
    const SFTerrainParams tp  = { 12345u, 25.0f, 18.0f, 20u, 2 };
    const SFTerrainParams tp2 = { 999u,   25.0f, 18.0f, 20u, 2 };
    sfield_init(&a, 32, bmin, bmax);
    sfield_init(&b, 32, bmin, bmax);
    sfield_init(&c, 32, bmin, bmax);
    sfield_init(&d, 32, bmin, bmax);
    sfield_scene_terrain(&a, tp);
    sfield_scene_terrain(&b, tp);
    sfield_scene_terrain(&c, tp2);
    sfield_scene_terrain(&d, (SFTerrainParams){ 777u, 8.0f, 18.0f, 0u, 2 });

    /* same seed -> cell-identical volume */
    bool same = a.chunk_count == b.chunk_count;
    for (int32_t z = bmin.z; z < bmax.z && same; ++z)
        for (int32_t y = bmin.y; y < bmax.y && same; ++y)
            for (int32_t x = bmin.x; x < bmax.x && same; ++x)
                if (sfield_get_sdf(&a, x, y, z) != sfield_get_sdf(&b, x, y, z) ||
                    sfield_get_mat(&a, x, y, z) != sfield_get_mat(&b, x, y, z))
                    same = false;
    CHECK(same, "same seed -> cell-identical terrain");

    /* same seed -> byte-identical meshes */
    MeshStore ma, mb;
    mstore_init(&ma, a.chunk, EXT_SNETS);
    mstore_init(&mb, b.chunk, EXT_SNETS);
    remesh_all(&a, &ma);
    remesh_all(&b, &mb);
    bool meshes_same = a.chunk_count == b.chunk_count;
    for (uint32_t i = 0; meshes_same && i < a.chunk_count; ++i)
        if (ma.m[i].vert_count != mb.m[i].vert_count ||
            memcmp(ma.m[i].v, mb.m[i].v, (size_t)ma.m[i].vert_count * sizeof(SNVertex)) != 0)
            meshes_same = false;
    CHECK(meshes_same && total_tris(&a, &ma) > 2000,
          "same seed -> byte-identical meshes (%llu tris)",
          (unsigned long long)total_tris(&a, &ma));

    /* different seed -> different terrain */
    bool diff = false;
    for (int32_t z = bmin.z; z < bmax.z && !diff; ++z)
        for (int32_t y = bmin.y; y < bmax.y && !diff; ++y)
            for (int32_t x = bmin.x; x < bmax.x && !diff; ++x)
                if (sfield_get_sdf(&a, x, y, z) != sfield_get_sdf(&c, x, y, z)) diff = true;
    CHECK(diff, "different seed -> different terrain");

    /* coverage: terrain spans the full grid xy — floor solid everywhere
     * (same xy size as the ground grid, no border margin), top slice empty */
    bool floor_solid = true;
    for (int32_t y = bmin.y; y < bmax.y && floor_solid; ++y)
        for (int32_t x = bmin.x; x < bmax.x && floor_solid; ++x)
            if (sfield_get_sdf(&a, x, y, bmin.z) >= 0.0f) floor_solid = false;
    CHECK(floor_solid, "terrain covers the whole workspace floor (grid xy size)");
    bool top_empty = true;
    for (int32_t y = bmin.y; y < bmax.y && top_empty; ++y)
        for (int32_t x = bmin.x; x < bmax.x && top_empty; ++x)
            if (sfield_get_sdf(&a, x, y, bmax.z - 1) <= 0.0f) top_empty = false;
    CHECK(top_empty, "top slice is empty (height clamped below bmax)");

    /* parameter: max_height=8 keeps everything above z=12 empty */
    bool high_empty = true;
    for (int32_t y = bmin.y; y < bmax.y && high_empty; ++y)
        for (int32_t x = bmin.x; x < bmax.x && high_empty; ++x)
            if (sfield_get_sdf(&d, x, y, 12) <= 0.0f) high_empty = false;
    CHECK(high_empty, "max_height=8 keeps z >= 12 empty");
    bool d_floor = true;
    for (int32_t y = bmin.y; y < bmax.y && d_floor; ++y)
        for (int32_t x = bmin.x; x < bmax.x && d_floor; ++x)
            if (sfield_get_sdf(&d, x, y, bmin.z) >= 0.0f) d_floor = false;
    CHECK(d_floor, "max_height=8 still covers the floor");

    /* the outermost column (dist 0 from the grid edge) keeps the full noise
     * height — no border margin. Checked on d (rocks=0) so no boulder can
     * perturb the column. */
    {
        const int32_t z0 = bmin.z;
        const int32_t ix = bmin.x, iy = bmin.y;
        int32_t top_border = -1;
        for (int32_t z = bmax.z - 1; z >= z0; --z)
            if (sfield_get_sdf(&d, ix, iy, z) < 0.0f) { top_border = z; break; }
        const float h = sfield_terrain_h(777u, (float)ix + 0.5f, (float)iy + 0.5f, 18.0f, 8.0f);
        const int32_t want = (int32_t)floorf(h) > bmax.z - 2 ? bmax.z - 2 : (int32_t)floorf(h);
        CHECK(top_border == want, "border column keeps the full noise height, no margin (top z=%d want %d)",
              top_border, want);
    }

    /* uniform material: every solid cell of the terrain carries tp.material */
    bool uniform = true;
    for (int32_t z = bmin.z; z < bmax.z && uniform; ++z)
        for (int32_t y = bmin.y; y < bmax.y && uniform; ++y)
            for (int32_t x = bmin.x; x < bmax.x && uniform; ++x)
                if (sfield_get_sdf(&a, x, y, z) < 0.0f &&
                    sfield_get_mat(&a, x, y, z) != tp.material)
                    uniform = false;
    CHECK(uniform, "terrain is one uniform material (mat %u)", tp.material);

    /* clear: chunk indices stable, every cell +FAR, all dirty, no geometry */
    const uint32_t nchunks = a.chunk_count;
    sfield_clear(&a);
    CHECK(a.chunk_count == nchunks, "clear keeps chunk indices stable (%u)", nchunks);
    bool all_empty = true;
    for (int32_t z = bmin.z; z < bmax.z && all_empty; ++z)
        for (int32_t y = bmin.y; y < bmax.y && all_empty; ++y)
            for (int32_t x = bmin.x; x < bmax.x && all_empty; ++x)
                if (sfield_get_sdf(&a, x, y, z) != SFIELD_SDF_FAR) all_empty = false;
    CHECK(all_empty, "clear resets every cell to +FAR");
    uint32_t dirty = 0;
    for (uint32_t i = 0; i < a.chunk_count; ++i) dirty += a.chunks[i].dirty;
    CHECK(dirty == a.chunk_count, "clear marks every chunk dirty for remesh");
    remesh_dirty(&a, &ma);
    CHECK(total_tris(&a, &ma) == 0, "remesh after clear produces no geometry");

    mstore_free(&ma);
    mstore_free(&mb);
    sfield_free(&a);
    sfield_free(&b);
    sfield_free(&c);
    sfield_free(&d);
}

/* Edge census over ALL chunk meshes (also after partial remeshes): a closed
 * surface has exactly 2 triangles per edge everywhere. Cracks -> 1; dups -> >2.
 * Returns the crack count; *dups gets the duplicate-edge count. */
static uint32_t census_open_edges(const SField* f, const MeshStore* s, uint32_t* dups) {
    uint32_t* counts = calloc(EDGE_HASH_SIZE, sizeof(uint32_t));
    uint64_t* keys = malloc((size_t)EDGE_HASH_SIZE * sizeof(uint64_t));
    float (*mid)[3] = malloc((size_t)EDGE_HASH_SIZE * sizeof(*mid));
    uint32_t bad1 = 0, bad3 = 0;
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) {
        const SNMesh* m = &s->m[ci];
        for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
            for (int e = 0; e < 3; ++e) {
                const SNVertex* a = &m->v[i + e];
                const SNVertex* b = &m->v[i + (e + 1) % 3];
                const uint64_t h = edge_hash(qkey(a->px), qkey(a->py), qkey(a->pz),
                                              qkey(b->px), qkey(b->py), qkey(b->pz));
                uint32_t j = (uint32_t)(h & (EDGE_HASH_SIZE - 1));
                for (;;) {
                    if (counts[j] == 0) {
                        counts[j] = 1; keys[j] = h;
                        mid[j][0] = (a->px + b->px) * 0.5f;
                        mid[j][1] = (a->py + b->py) * 0.5f;
                        mid[j][2] = (a->pz + b->pz) * 0.5f;
                        break;
                    }
                    if (keys[j] == h) { ++counts[j]; break; }
                    j = (j + 1) & (EDGE_HASH_SIZE - 1);
                }
            }
        }
    }
    for (uint32_t j = 0; j < EDGE_HASH_SIZE; ++j) {
        if (counts[j] == 0) continue;
        if (counts[j] == 1) {
            ++bad1;
            if (bad1 <= 8)   /* print first few crack edges for diagnosis */
                printf("    crack #%u edge midpoint (%.3f %.3f %.3f)\n",
                       bad1, mid[j][0], mid[j][1], mid[j][2]);
        } else if (counts[j] > 2) ++bad3;
    }
    free(mid);
    free(counts);
    free(keys);
    *dups = bad3;
    return bad1;
}

/* The reported glitch: after drawing (edit + partial dirty remesh), holes
 * appear at the border of the remeshed region. Reproduce at data level:
 * watertight census must stay at zero cracks after every partial remesh. */
static void test_edit_border_cracks(int mode, const char* tag) {
    printf("[%s] edits crossing chunk borders + partial remesh stay watertight\n", tag);
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    sfield_brush_sphere(&f, (SFCoord){ 32, 32, 32 }, 9.0f, 1, SFIELD_UNION);  /* corner sphere */
    /* slab kept clear of the workspace bounds (an open boundary at bmin/bmax
     * is legitimately not watertight — edges there have no owner chunk) */
    sfield_brush_box(&f, (SFCoord){ 0, 0, 6 }, 40.0f, 40.0f, 4.0f, 1.0f, 2, SFIELD_UNION);
    MeshStore s;
    mstore_init(&s, f.chunk, mode);
    remesh_all(&f, &s);
    uint32_t dups = 0;
    uint32_t cracks = census_open_edges(&f, &s, &dups);
    /* dups baseline: the slab's flat faces make distinct dual vertices coincide,
     * which the quantised census counts as >2; that is not a crack and must not
     * change when edits happen — only open edges (cracks) are the bug signal */
    const uint32_t dups0 = dups;
    CHECK(cracks == 0, "fresh scene watertight (%u cracks, %u flat-face dups)", cracks, dups);

    /* stamps at increasing distance from the x=32 border, UNION then SUBTRACT */
    static const int32_t cx[5] = { 32, 33, 34, 36, 40 };   /* AABBs cross/touch/near the border */
    for (int k = 0; k < 5; ++k) {
        sfield_brush_sphere(&f, (SFCoord){ cx[k], 8, 12 }, 4.0f, 1, SFIELD_UNION);
        remesh_dirty(&f, &s);
        cracks = census_open_edges(&f, &s, &dups);
        CHECK(cracks == 0 && dups == dups0,
              "UNION at x=%d + partial remesh: no new cracks (%u cracks, %u dups vs %u)",
              cx[k], cracks, dups, dups0);
        sfield_brush_sphere(&f, (SFCoord){ cx[k], 8, 12 }, 2.5f, 0, SFIELD_SUBTRACT);
        remesh_dirty(&f, &s);
        cracks = census_open_edges(&f, &s, &dups);
        CHECK(cracks == 0 && dups == dups0,
              "SUBTRACT at x=%d + partial remesh: no new cracks (%u cracks, %u dups vs %u)",
              cx[k], cracks, dups, dups0);
    }

    mstore_free(&s);
    sfield_free(&f);
}

/* --- Dual Contouring / QEF specifics ------------------------------------------ */

/** @brief Distance from point p to the segment [a,b]. */
static float seg_dist(float px, float py, float pz,
                      float ax, float ay, float az,
                      float bx, float by, float bz) {
    const float ex = bx - ax, ey = by - ay, ez = bz - az;
    const float l2 = ex * ex + ey * ey + ez * ez;
    float t = l2 > 0.0f ? ((px - ax) * ex + (py - ay) * ey + (pz - az) * ez) / l2 : 0.0f;
    t = fminf(fmaxf(t, 0.0f), 1.0f);
    const float dx = px - (ax + t * ex), dy = py - (ay + t * ey), dz = pz - (az + t * ez);
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

/** @brief Min distance from any mesh vertex to the 12 edges of box [lo,hi]^3. */
static float min_edge_dist(const SNMesh* m, float lo, float hi) {
    float best = 1e30f;
    /* the 12 edges: 4 per axis direction */
    for (int a = 0; a < 3; ++a) {
        const int u = (a + 1) % 3, v = (a + 2) % 3;
        for (int cu = 0; cu < 2; ++cu)
            for (int cv = 0; cv < 2; ++cv) {
                float p0[3] = { 0, 0, 0 }, p1[3] = { 0, 0, 0 };
                p0[a] = p1[a] = 0.0f;   /* swept below */
                const float cuv = cu ? hi : lo, cvv = cv ? hi : lo;
                p0[u] = p1[u] = cuv;
                p0[v] = p1[v] = cvv;
                p0[a] = lo; p1[a] = hi;
                for (uint32_t i = 0; i < m->vert_count; ++i) {
                    const float d = seg_dist(m->v[i].px, m->v[i].py, m->v[i].pz,
                                             p0[0], p0[1], p0[2], p1[0], p1[1], p1[2]);
                    if (d < best) best = d;
                }
            }
    }
    return best;
}

/** @brief Analytic distance from a point to the surface of box [lo,hi]^3. */
static float box_surface_dist(float px, float py, float pz, float lo, float hi) {
    const float qx = fmaxf(fmaxf(lo - px, px - hi), 0.0f);
    const float qy = fmaxf(fmaxf(lo - py, py - hi), 0.0f);
    const float qz = fmaxf(fmaxf(lo - pz, pz - hi), 0.0f);
    const float outside = sqrtf(qx * qx + qy * qy + qz * qz);
    const float inside = fmaxf(fmaxf(fmaxf(lo - px, px - hi), fmaxf(lo - py, py - hi)), fmaxf(lo - pz, pz - hi));
    return outside > 0.0f ? outside : inside;   /* negative inside */
}

static void test_dcon_qef_sharp_edges(void) {
    printf("[dcon] QEF: sharp box edges, clamping, lambda=0 robustness\n");
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    /* sharp (round=0) box spanning [12,20]^3 — QEF must reproduce the edges */
    const SFCoord c = { 16, 16, 16 };
    sfield_brush_box(&f, c, 4.0f, 4.0f, 4.0f, 0.0f, 3, SFIELD_UNION);
    const float lo = 12.0f, hi = 20.0f;

    MeshStore sd, ss;
    mstore_init(&sd, f.chunk, EXT_DCON);
    mstore_init(&ss, f.chunk, EXT_SNETS);
    remesh_all(&f, &sd);
    remesh_all(&f, &ss);

    const int32_t ci = sfield_find_chunk(&f, (SFCoord){ 0, 0, 0 });
    CHECK(ci >= 0, "box chunk found");
    const SNMesh* md = &sd.m[ci];
    const SNMesh* ms = &ss.m[ci];
    CHECK(md->tri_count > 100 && md->tri_count < 20000,
          "dcon box mesh sane (%u tris; snets %u)", md->tri_count, ms->tri_count);

    /* all dcon vertices finite and clamped near the surface (each vertex
     * lives in a dual cell straddling the surface -> within ~1 cell of it) */
    bool finite = true, near_surf = true;   /* near: reserved macro on Windows (minwindef.h) */
    for (uint32_t i = 0; i < md->vert_count; ++i) {
        const SNVertex* v = &md->v[i];
        if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
            !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz)) finite = false;
        if (fabsf(box_surface_dist(v->px, v->py, v->pz, lo, hi)) > 1.0f) near_surf = false;
    }
    CHECK(finite, "all dcon vertices/normals finite");
    CHECK(near_surf, "all dcon vertices within 1 cell of the box surface (clamp holds)");

    /* the QEF discriminator: a dual cell straddling a sharp EDGE has crossing
     * normals from both faces, so the QEF vertex lands ON the edge line,
     * while the snets crossing-average sits ~0.2 cells inside the corner */
    const float d_dcon = min_edge_dist(md, lo, hi);
    const float d_snets = min_edge_dist(ms, lo, hi);
    CHECK(d_dcon < 0.2f, "dcon reproduces a sharp edge (min vertex-edge dist %.4f)", d_dcon);
    CHECK(d_snets > d_dcon + 0.1f,
          "snets rounds the edge (min dist %.4f vs dcon %.4f)", d_snets, d_dcon);

    /* lambda=0 (raw QEF, centroid fallback on singular systems) must stay finite */
    sd.dc.lambda = 0.0f;
    for (uint32_t i = 0; i < f.chunk_count; ++i) f.chunks[i].dirty = true;
    remesh_dirty(&f, &sd);
    bool finite0 = true;
    for (uint32_t i = 0; i < sd.cap; ++i)
        for (uint32_t v = 0; v < sd.m[i].vert_count; ++v) {
            const SNVertex* sv = &sd.m[i].v[v];
            if (!isfinite(sv->px) || !isfinite(sv->py) || !isfinite(sv->pz)) finite0 = false;
        }
    CHECK(finite0, "lambda=0 raw QEF still finite (fallback path works)");

    mstore_free(&sd);
    mstore_free(&ss);
    sfield_free(&f);
}

/* Trilinear sample of the cell-centred SDF at a world point, reading the
 * authoritative field directly (mirrors sn_sample_world's math) — used to
 * measure how far a vertex sits from the interpolated zero set. */
static float test_trilinear(const SField* f, float wx, float wy, float wz) {
    const float ux = wx - 0.5f, uy = wy - 0.5f, uz = wz - 0.5f;
    const int32_t x0 = (int32_t)floorf(ux), y0 = (int32_t)floorf(uy), z0 = (int32_t)floorf(uz);
    const float tx = ux - (float)x0, ty = uy - (float)y0, tz = uz - (float)z0;
    const float c000 = sfield_get_sdf(f, x0, y0, z0),         c100 = sfield_get_sdf(f, x0 + 1, y0, z0);
    const float c010 = sfield_get_sdf(f, x0, y0 + 1, z0),     c110 = sfield_get_sdf(f, x0 + 1, y0 + 1, z0);
    const float c001 = sfield_get_sdf(f, x0, y0, z0 + 1),     c101 = sfield_get_sdf(f, x0 + 1, y0, z0 + 1);
    const float c011 = sfield_get_sdf(f, x0, y0 + 1, z0 + 1), c111 = sfield_get_sdf(f, x0 + 1, y0 + 1, z0 + 1);
    const float cx00 = c000 + (c100 - c000) * tx, cx10 = c010 + (c110 - c010) * tx;
    const float cx01 = c001 + (c101 - c001) * tx, cx11 = c011 + (c111 - c011) * tx;
    const float cxy0 = cx00 + (cx10 - cx00) * ty, cxy1 = cx01 + (cx11 - cx01) * ty;
    return cxy0 + (cxy1 - cxy0) * tz;
}

/* Max |f(v)| over all mesh vertices, f = the trilinear field the extractor
 * sees — how far the vertices sit from the interpolated iso-zero. */
static float max_abs_field_at_verts(const SField* f, const MeshStore* s) {
    float best = 0.0f;
    for (uint32_t ci = 0; ci < s->cap; ++ci)
        for (uint32_t i = 0; i < s->m[ci].vert_count; ++i) {
            const SNVertex* v = &s->m[ci].v[i];
            const float a = fabsf(test_trilinear(f, v->px, v->py, v->pz));
            if (a > best) best = a;
        }
    return best;
}

/* SNETS PROJ (Newton/gradient projection, ctx->proj): proj=0 is the plain
 * crossing average (default, bitwise); proj=2 must land the vertices ON the
 * trilinear zero set (max |f(v)| strictly smaller), stay watertight across the
 * 8-chunk borders, finite, deterministic, and actually differ from proj=0. */
static void test_snets_proj(void) {
    printf("[snets] PROJ: Newton projection lands vertices on the iso-zero\n");
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    /* sphere at a chunk corner (32,32,32) crossing all 8 touching chunks */
    sfield_brush_sphere(&f, (SFCoord){ 32, 32, 32 }, 9.0f, 1, SFIELD_UNION);

    MeshStore s0, s2, s2b;
    mstore_init(&s0, f.chunk, EXT_SNETS);
    mstore_init(&s2, f.chunk, EXT_SNETS);
    mstore_init(&s2b, f.chunk, EXT_SNETS);
    s0.sn.proj = 0;
    s2.sn.proj = 2;
    s2b.sn.proj = 2;
    remesh_all(&f, &s0);
    remesh_all(&f, &s2);
    remesh_all(&f, &s2b);

    uint32_t dups0 = 0, dups2 = 0;
    CHECK(census_open_edges(&f, &s0, &dups0) == 0, "proj=0 watertight (%u dups)", dups0);
    CHECK(census_open_edges(&f, &s2, &dups2) == 0, "proj=2 watertight across chunk borders (%u dups)", dups2);

    bool finite = true;
    for (uint32_t ci = 0; ci < s2.cap && finite; ++ci)
        for (uint32_t i = 0; i < s2.m[ci].vert_count; ++i) {
            const SNVertex* v = &s2.m[ci].v[i];
            if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
                !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz)) { finite = false; break; }
        }
    CHECK(finite, "all proj=2 vertices/normals finite");

    /* determinism at proj=2: a second store must be byte-identical */
    bool identical = s2.cap == s2b.cap;
    for (uint32_t ci = 0; identical && ci < s2.cap; ++ci)
        if (s2.m[ci].vert_count != s2b.m[ci].vert_count ||
            memcmp(s2.m[ci].v, s2b.m[ci].v, (size_t)s2.m[ci].vert_count * sizeof(SNVertex)) != 0)
            identical = false;
    CHECK(identical, "proj=2 remesh byte-identical across stores");

    /* proj=2 actually moves the vertices onto the zero set */
    const float e0 = max_abs_field_at_verts(&f, &s0);
    const float e2 = max_abs_field_at_verts(&f, &s2);
    CHECK(e2 < e0, "proj=2 vertices closer to the iso-zero (max |f| %.4f -> %.4f)", e0, e2);
    bool same = s0.cap == s2.cap;
    for (uint32_t ci = 0; same && ci < s0.cap; ++ci)
        if (s0.m[ci].vert_count != s2.m[ci].vert_count ||
            (s0.m[ci].vert_count != 0 &&
             memcmp(s0.m[ci].v, s2.m[ci].v, (size_t)s0.m[ci].vert_count * sizeof(SNVertex)) != 0))
            same = false;
    CHECK(!same, "proj=2 changes the mesh vs proj=0");

    mstore_free(&s0);
    mstore_free(&s2);
    mstore_free(&s2b);
    sfield_free(&f);
}

/* DCON WPOW (per-edge sharpness weights |n.e|^p in the QEF, ctx->wpow):
 * wpow=0 is the uniform QEF (default, bitwise); wpow=4 must stay watertight
 * across the 8-chunk borders, finite, deterministic, and differ from wpow=0. */
static void test_dcon_wpow(void) {
    printf("[dcon ] WPOW: per-edge QEF weights stay watertight + deterministic\n");
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
    sfield_brush_box(&f, (SFCoord){ 16, 16, 16 }, 4.0f, 4.0f, 4.0f, 0.0f, 3, SFIELD_UNION);
    sfield_brush_sphere(&f, (SFCoord){ 32, 32, 32 }, 9.0f, 1, SFIELD_UNION);

    MeshStore d0, d4, d4b;
    mstore_init(&d0, f.chunk, EXT_DCON);
    mstore_init(&d4, f.chunk, EXT_DCON);
    mstore_init(&d4b, f.chunk, EXT_DCON);
    d0.dc.wpow = 0.0f;
    d4.dc.wpow = 4.0f;
    d4b.dc.wpow = 4.0f;
    remesh_all(&f, &d0);
    remesh_all(&f, &d4);
    remesh_all(&f, &d4b);

    uint32_t dups0 = 0, dups4 = 0;
    CHECK(census_open_edges(&f, &d0, &dups0) == 0, "wpow=0 watertight (%u dups)", dups0);
    CHECK(census_open_edges(&f, &d4, &dups4) == 0, "wpow=4 watertight across chunk borders (%u dups)", dups4);

    bool finite = true;
    for (uint32_t ci = 0; ci < d4.cap && finite; ++ci)
        for (uint32_t i = 0; i < d4.m[ci].vert_count; ++i) {
            const SNVertex* v = &d4.m[ci].v[i];
            if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
                !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz)) { finite = false; break; }
        }
    CHECK(finite, "all wpow=4 vertices/normals finite");

    bool identical = d4.cap == d4b.cap;
    for (uint32_t ci = 0; identical && ci < d4.cap; ++ci)
        if (d4.m[ci].vert_count != d4b.m[ci].vert_count ||
            memcmp(d4.m[ci].v, d4b.m[ci].v, (size_t)d4.m[ci].vert_count * sizeof(SNVertex)) != 0)
            identical = false;
    CHECK(identical, "wpow=4 remesh byte-identical across stores");

    bool same = d0.cap == d4.cap;
    for (uint32_t ci = 0; same && ci < d0.cap; ++ci)
        if (d0.m[ci].vert_count != d4.m[ci].vert_count ||
            (d0.m[ci].vert_count != 0 &&
             memcmp(d0.m[ci].v, d4.m[ci].v, (size_t)d0.m[ci].vert_count * sizeof(SNVertex)) != 0))
            same = false;
    CHECK(!same, "wpow=4 changes the mesh vs wpow=0");

    mstore_free(&d0);
    mstore_free(&d4);
    mstore_free(&d4b);
    sfield_free(&f);
}

/* Wall-tri count for the full-grid slab scene (same classification as
 * test_boundary_no_side_faces): triangles below the top band lying IN a
 * workspace boundary plane, plus the top-face count. */
static void slab_wall_census(const SField* f, const MeshStore* s,
                             uint32_t* wall_tris, uint32_t* top_tris) {
    *wall_tris = 0;
    *top_tris = 0;
    const float topz = 10.0f;
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) {
        const SNMesh* m = &s->m[ci];
        for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
            const SNVertex* a = &m->v[i];
            const SNVertex* b = &m->v[i + 1];
            const SNVertex* c = &m->v[i + 2];
            const float cz = (a->pz + b->pz + c->pz) / 3.0f;
            const float mnx = fminf(a->px, fminf(b->px, c->px));
            const float mny = fminf(a->py, fminf(b->py, c->py));
            const float mxx = fmaxf(a->px, fmaxf(b->px, c->px));
            const float mxy = fmaxf(a->py, fmaxf(b->py, c->py));
            if (cz > topz - 1.5f) { ++*top_tris; continue; }
            if ((mxx > f->bmax.x - 0.75f && mnx > f->bmax.x - 1.75f) ||
                (mnx < f->bmin.x + 0.75f && mxx < f->bmin.x + 1.75f) ||
                (mxy > f->bmax.y - 0.75f && mny > f->bmax.y - 1.75f) ||
                (mny < f->bmin.y + 0.75f && mxy < f->bmin.y + 1.75f))
                ++*wall_tris;
        }
    }
}

static void style_set(MeshStore* s, int style) {
    if (s->mode == EXT_DCON) s->dc.style = style;
    else                     s->sn.style = style;
}

/* STYLE strict/crystal (SN_STYLE_STRICT / SN_STYLE_CRYSTAL) on top of either
 * extractor: the 8-chunk corner sphere must stay watertight (0 cracks/0 dups)
 * and byte-identical across stores (determinism — styles are pure functions
 * of world samples), stay finite, differ from SMOOTH, and the full-grid slab
 * must keep 0 boundary wall triangles. */
static void test_styles(int mode, const char* tag) {
    printf("[%s] STYLE strict/crystal: watertight + deterministic + slab-clean\n", tag);
    for (int style = SN_STYLE_STRICT; style <= SN_STYLE_CRYSTAL; ++style) {
        SField f;
        sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 64 });
        sfield_brush_sphere(&f, (SFCoord){ 32, 32, 32 }, 9.0f, 1, SFIELD_UNION);
        MeshStore a, b, sm;
        mstore_init(&a, f.chunk, mode);
        mstore_init(&b, f.chunk, mode);
        mstore_init(&sm, f.chunk, mode);
        style_set(&a, style);
        style_set(&b, style);
        remesh_all(&f, &a);
        remesh_all(&f, &b);
        remesh_all(&f, &sm);

        uint32_t dups = 0;
        CHECK(census_open_edges(&f, &a, &dups) == 0,
              "style=%d watertight across 8 chunks (%u dups)", style, dups);

        bool finite = true;
        for (uint32_t ci = 0; ci < a.cap && finite; ++ci)
            for (uint32_t i = 0; i < a.m[ci].vert_count; ++i) {
                const SNVertex* v = &a.m[ci].v[i];
                if (!isfinite(v->px) || !isfinite(v->py) || !isfinite(v->pz) ||
                    !isfinite(v->nx) || !isfinite(v->ny) || !isfinite(v->nz)) { finite = false; break; }
            }
        CHECK(finite, "style=%d all vertices/normals finite", style);

        bool identical = a.cap == b.cap;
        for (uint32_t ci = 0; identical && ci < a.cap; ++ci)
            if (a.m[ci].vert_count != b.m[ci].vert_count ||
                memcmp(a.m[ci].v, b.m[ci].v, (size_t)a.m[ci].vert_count * sizeof(SNVertex)) != 0)
                identical = false;
        CHECK(identical, "style=%d byte-identical across stores (determinism)", style);

        bool same = a.cap == sm.cap;
        for (uint32_t ci = 0; same && ci < a.cap; ++ci)
            if (a.m[ci].vert_count != sm.m[ci].vert_count ||
                (a.m[ci].vert_count != 0 &&
                 memcmp(a.m[ci].v, sm.m[ci].v, (size_t)a.m[ci].vert_count * sizeof(SNVertex)) != 0))
                same = false;
        CHECK(!same, "style=%d differs from SMOOTH", style);

        /* full-grid slab: boundary cull still holds under the style */
        SField g;
        sfield_init(&g, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 48 });
        sfield_brush_box(&g, (SFCoord){ 0, 0, 5 }, 64.0f, 64.0f, 5.0f, 0.0f, 2, SFIELD_UNION);
        MeshStore sl;
        mstore_init(&sl, g.chunk, mode);
        style_set(&sl, style);
        remesh_all(&g, &sl);
        uint32_t walls = 0, tops = 0;
        slab_wall_census(&g, &sl, &walls, &tops);
        CHECK(tops > 100 && walls == 0,
              "style=%d slab: top present (%u), no boundary walls (%u)", style, tops, walls);

        mstore_free(&sl);
        sfield_free(&g);
        mstore_free(&a);
        mstore_free(&b);
        mstore_free(&sm);
        sfield_free(&f);
    }
}

/* A slab filling the WHOLE workspace xy (grid-sized terrain footprint) must
 * mesh with NO vertical side faces at the workspace boundary planes — the
 * camera-facing "walls". (The far-side boundary edges are unowned, so they
 * never produced faces; the near-side ones are now culled in extraction.) */
static void test_boundary_no_side_faces(int mode, const char* tag) {
    printf("[%s] full-grid slab: no vertical faces at the workspace boundary\n", tag);
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 48 });
    /* box spanning the entire workspace xy: cells [-64,63] in x/y, z [0,10] */
    sfield_brush_box(&f, (SFCoord){ 0, 0, 5 }, 64.0f, 64.0f, 5.0f, 0.0f, 2, SFIELD_UNION);
    MeshStore s;
    mstore_init(&s, f.chunk, mode);
    remesh_all(&f, &s);
    CHECK(total_tris(&f, &s) > 1000, "full-grid slab has a mesh (%llu tris)",
          (unsigned long long)total_tris(&f, &s));

    uint32_t wall_tris = 0, top_tris = 0;
    const float topz = 10.0f;   /* the slab's top face plane */
    for (uint32_t ci = 0; ci < f.chunk_count; ++ci) {
        const SNMesh* m = &s.m[ci];
        for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
            const SNVertex* a = &m->v[i];
            const SNVertex* b = &m->v[i + 1];
            const SNVertex* c = &m->v[i + 2];
            const float cx = (a->px + b->px + c->px) / 3.0f;
            const float cy = (a->py + b->py + c->py) / 3.0f;
            const float cz = (a->pz + b->pz + c->pz) / 3.0f;
            /* a boundary wall quad lies IN the boundary plane: all vertices
             * within 0.75 of it. Top-face border quads also touch the plane
             * but sit at the top (cz ~ topz) — exclude them by requiring the
             * triangle below the top band (dcon QEF quads are non-planar, so
             * classifying by normal alone would misfire there). */
            const float mnx = fminf(a->px, fminf(b->px, c->px));
            const float mny = fminf(a->py, fminf(b->py, c->py));
            const float mxx = fmaxf(a->px, fmaxf(b->px, c->px));
            const float mxy = fmaxf(a->py, fmaxf(b->py, c->py));
            if (cz > topz - 1.5f) { ++top_tris; continue; }
            if ((mxx > f.bmax.x - 0.75f && mnx > f.bmax.x - 1.75f) ||
                (mnx < f.bmin.x + 0.75f && mxx < f.bmin.x + 1.75f) ||
                (mxy > f.bmax.y - 0.75f && mny > f.bmax.y - 1.75f) ||
                (mny < f.bmin.y + 0.75f && mxy < f.bmin.y + 1.75f))
                ++wall_tris;
        }
    }
    CHECK(top_tris > 100, "top surface present (%u tris)", top_tris);
    CHECK(wall_tris == 0, "no vertical side faces at the grid boundary (%u wall tris)", wall_tris);
    mstore_free(&s);
    sfield_free(&f);
}

/* Regression: at NORM h=2 the extractor's gradient reads reach ~2+ceil(h)=4
 * cells beyond a chunk, past the 2-cell halo. Two things must hold:
 *  1. border sampling stays chunk-independent (out-of-halo cells read the
 *     authoritative field) -> full remesh at h=2 is still watertight;
 *  2. sfield_mark_dirty's halo covers the read range -> an edit whose AABB
 *     reaches only the extended read range still re-extracts the neighbour
 *     chunk, so no stale-border gaps appear after partial remeshes. */
static void test_border_cracks_high_h(int mode, const char* tag) {
    printf("[%s] high-NORM (h=2): dirty halo covers the gradient read range\n", tag);
    SField f;
    sfield_init(&f, 32, (SFCoord){ -64, -64, 0 }, (SFCoord){ 64, 64, 48 });
    f.dirty_halo = 4;   /* 2 + ceil(2) */
    sfield_brush_sphere(&f, (SFCoord){ 32, 32, 32 }, 9.0f, 1, SFIELD_UNION);
    sfield_brush_box(&f, (SFCoord){ 0, 0, 6 }, 40.0f, 40.0f, 4.0f, 1.0f, 2, SFIELD_UNION);
    MeshStore s;
    mstore_init(&s, f.chunk, mode);
    if (mode == EXT_DCON) s.dc.h = 2.0f; else s.sn.h = 2.0f;
    remesh_all(&f, &s);
    uint32_t dups = 0;
    uint32_t cracks = census_open_edges(&f, &s, &dups);
    CHECK(cracks == 0, "full remesh at h=2 watertight (%u cracks, %u dups)", cracks, dups);

    /* stamp just past the x=32 border: its AABB [34,46] does NOT touch chunk
     * A's +-1 halo, but at h=2 chunk A's border vertices read cells up to ~35 */
    const int32_t ca = sfield_find_chunk(&f, (SFCoord){ 0, 0, 0 });
    CHECK(ca >= 0, "border chunk A allocated");
    sfield_brush_sphere(&f, (SFCoord){ 40, 8, 12 }, 4.0f, 1, SFIELD_UNION);
    CHECK(f.chunks[ca].dirty,
          "edit beyond the border marks neighbour chunk A (dirty_halo=%d)", f.dirty_halo);
    remesh_dirty(&f, &s);
    cracks = census_open_edges(&f, &s, &dups);
    CHECK(cracks == 0, "UNION past border at h=2 + partial remesh: no cracks (%u)", cracks);
    sfield_brush_sphere(&f, (SFCoord){ 40, 8, 12 }, 2.5f, 0, SFIELD_SUBTRACT);
    remesh_dirty(&f, &s);
    cracks = census_open_edges(&f, &s, &dups);
    CHECK(cracks == 0, "SUBTRACT past border at h=2 + partial remesh: no cracks (%u)", cracks);
    mstore_free(&s);
    sfield_free(&f);
}

int main(void) {
    setvbuf(stdout, nullptr, _IONBF, 0);   /* crash bisect: never lose output */
    test_volume_basic();
    test_sdf_analytic();
    test_single_chunk_extraction(EXT_SNETS, "snets");
    test_single_chunk_extraction(EXT_DCON,  "dcon ");
    test_multichunk_borders(EXT_SNETS, "snets");
    test_multichunk_borders(EXT_DCON,  "dcon ");
    test_dcon_qef_sharp_edges();
    test_dcon_wpow();
    test_snets_proj();
    test_styles(EXT_SNETS, "snets");
    test_styles(EXT_DCON,  "dcon ");
    test_determinism_and_dirty();
    test_plane_roundtrip();
    test_terrain();
    test_edit_border_cracks(EXT_SNETS, "snets");
    test_edit_border_cracks(EXT_DCON,  "dcon ");
    test_boundary_no_side_faces(EXT_SNETS, "snets");
    test_boundary_no_side_faces(EXT_DCON,  "dcon ");
    test_border_cracks_high_h(EXT_SNETS, "snets");
    test_border_cracks_high_h(EXT_DCON,  "dcon ");
    printf("[loom-tests] %s (%d failures)\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail > 100 ? 100 : g_fail;
}
