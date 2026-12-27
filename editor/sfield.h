/**
 * @file editor/sfield.h
 * @brief Sparse chunked signed-distance field volume — the AUTHORITATIVE world.
 *
 * The volume is the single source of truth for rendering, picking and
 * physics. It stores, per cell:
 *
 *   - a float signed distance to the iso-zero surface (in cell units,
 *     NEGATIVE inside solid), clamped to +-SFIELD_SDF_FAR,
 *   - a uint8 material id (never interpolated),
 *   - a uint8 flag bitfield (user state).
 *
 * Storage is a sparse map of SFIELD_CHUNK^3 chunks (default 32^3, a
 * compile-time constant, configurable at init). Chunks allocate lazily on
 * the first edit that touches them; unallocated space reads as
 * +SFIELD_SDF_FAR (pure empty). Edits are analytic brush stamps:
 *
 *   - union      sdf = min(sdf, d)          (growth / addition)
 *   - subtract   sdf = max(sdf, -d)         (damage / carving)
 *   - paint      material of solid cells inside the brush
 *
 * min/max composition keeps the field sign-exact and exact within one cell
 * of the new surface (the region Surface Nets interpolates over); deep
 * interior/exterior magnitudes can stay stale until the next stamp reaches
 * them — they saturate at the clamp anyway and never affect the iso-zero
 * surface or near-surface normals. Documented tolerance, tested in
 * tests/test_mesh.c.
 *
 * Every edit marks the affected chunks mesh-dirty, including every
 * neighbour chunk whose extraction read range (halo copy + gradient step,
 * see SField.dirty_halo) overlaps the edit. The host consumes the dirty set
 * at most once per frame (editor/editor.h); extraction itself is
 * editor/snets.h / editor/dcon.h.
 *
 * Interchange: sfield_save/sfield_load write the workspace as stacks of
 * .plane files (plane/plane.h — the PLANE container, AGENTS.md §9): one
 * pair of slices per z row, `sdf_z%04u.plane` (float32, shift=5) and
 * `mat_z%04u.plane` (uint8, shift=3). The slice index is kept in the
 * PLANE header's user flags field. Flags are not persisted (they are
 * runtime state).
 *
 * Header-only, single-translation-unit style like the rest of editor/.
 */
#pragma once

#include "../plane/plane.h"
#include "prof.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(LOOM_PERF)
    #include <time.h>   /* clock() for the terrain phase-timing logs */
#endif

/** @brief Chunk edge in cells. 32 is the spec default; power of two. */
#ifndef SFIELD_CHUNK
#define SFIELD_CHUNK 32
#endif
#define SFIELD_CHUNK_VOL (SFIELD_CHUNK * SFIELD_CHUNK * SFIELD_CHUNK)

/** @brief |sdf| clamp and the value unallocated space reads as. A valid
 *         (truncated) SDF: exact near the surface, saturated far away. */
#define SFIELD_SDF_FAR 64.0f

/** @brief Cell flag bits (runtime state, not persisted). */
enum {
    SFIELD_CELL_EDITED = 0x01,   ///< touched by a brush (debug views)
};

/** @brief Cell coordinate (integer lattice; the cell spans [x, x+1) etc.,
 *         its sample point / centre is at (x+0.5, y+0.5, z+0.5)). */
typedef struct SFCoord {
    int32_t x, y, z;
} SFCoord;

/** @brief Brush operations. */
typedef enum {
    SFIELD_UNION = 0,     ///< add material: sdf = min(sdf, d)
    SFIELD_SUBTRACT,      ///< remove material: sdf = max(sdf, -d)
    SFIELD_PAINT,         ///< recolour solid cells inside the brush
} SFieldOp;

/** @brief One allocated chunk: per-cell SDF + material + flags. */
typedef struct {
    float*    sdf;        ///< SFIELD_CHUNK^3, negative inside solid
    uint8_t*  mat;         ///< SFIELD_CHUNK^3 material ids
    uint8_t*  flags;       ///< SFIELD_CHUNK^3 flag bits
    bool      dirty;       ///< extraction halo changed -> remesh needed
    bool      touched;     ///< ever written (never-touched chunks stay empty)
} SFieldChunk;

/** @brief The sparse volume. Chunk indices are stable (chunks are never
 *         removed, the arrays only grow), so derived per-chunk data (meshes,
 *         GPU buffers) can live in parallel arrays owned by the host. */
typedef struct {
    uint32_t chunk;               ///< cells per chunk edge (power of two)
    int      chunk_shift;         ///< log2(chunk)
    SFCoord  bmin, bmax;          ///< workspace bounds, cells, [min, max)

    /* sparse chunk map: open addressing, linear probe, no deletions */
    SFCoord* slot_key;             ///< slot_cap entries; key.x == INT32_MIN = empty
    int32_t* slot_val;             ///< slot -> chunk index, -1 = empty
    uint32_t slot_cap;             ///< power of two
    uint32_t slot_count;

    /* chunk storage (index-stable) */
    SFCoord*      ccoord;          ///< chunk origin cell, per index
    SFieldChunk*  chunks;
    uint32_t      chunk_count;
    uint32_t      chunk_cap;

    uint64_t revision;             ///< bumped by every edit (view signature)

    /** @brief Cells beyond a chunk's own range that extraction may read
     *         (halo copy + gradient step); sfield_mark_dirty marks every
     *         chunk whose [c0-dirty_halo, c1+dirty_halo] touches an edit.
     *         Host sets it to 2 + ceil(h) per frame (h = NORM slider);
     *         default 3 covers the 2-cell halo at h = 0.5. */
    int      dirty_halo;
} SField;

/* --- coordinates ------------------------------------------------------------ */

/** @brief Floor division (negative coordinates round toward -inf). */
[[nodiscard]] static inline int32_t sfield_floor_div(int32_t a, int32_t b) {
    return (a >= 0) ? a / b : (a - b + 1) / b;
}

/** @brief Chunk origin cell for a world cell. */
[[nodiscard]] static inline SFCoord sfield_chunk_coord(const SField* restrict f, int32_t x, int32_t y, int32_t z) {
    const int32_t s = (int32_t)f->chunk;
    return (SFCoord){ sfield_floor_div(x, s), sfield_floor_div(y, s), sfield_floor_div(z, s) };
}

/** @brief Cell index within a chunk (local coords in [0, chunk)). */
[[nodiscard]] static inline uint32_t sfield_local_index(const SField* restrict f, int32_t lx, int32_t ly, int32_t lz) {
    const uint32_t n = f->chunk;
    return (uint32_t)lx + n * ((uint32_t)lz + n * (uint32_t)ly);
}

/* --- chunk map -------------------------------------------------------------- */

[[nodiscard]] static inline uint32_t sfield_hash(SFCoord c) {
    uint32_t h = (uint32_t)c.x * 0x9E3779B1u ^ (uint32_t)c.y * 0x85EBCA77u ^ (uint32_t)c.z * 0xC2B2AE3Du;
    return h * 0x27D4EB2Fu;
}

/** @brief Find a chunk's storage index, or -1. */
[[nodiscard]] static inline int32_t sfield_find_chunk(const SField* restrict f, SFCoord cc) {
    if (f->slot_cap == 0) return -1;
    uint32_t i = sfield_hash(cc) & (f->slot_cap - 1);
    for (;;) {
        const SFCoord k = f->slot_key[i];
        if (k.x == INT32_MIN) return -1;
        if (k.x == cc.x && k.y == cc.y && k.z == cc.z) return f->slot_val[i];
        i = (i + 1) & (f->slot_cap - 1);
    }
}

/** @brief Grow the slot map (rehash all entries). */
static bool sfield_grow_slots(SField* restrict f) {
    const uint32_t new_cap = f->slot_cap ? f->slot_cap * 2 : 256;
    SFCoord* nk = malloc((size_t)new_cap * sizeof(SFCoord));
    int32_t* nv = malloc((size_t)new_cap * sizeof(int32_t));
    if (!nk || !nv) { free(nk); free(nv); return false; }
    for (uint32_t i = 0; i < new_cap; ++i) nk[i] = (SFCoord){ INT32_MIN, 0, 0 };
    for (uint32_t i = 0; i < f->slot_cap; ++i) {
        const SFCoord k = f->slot_key[i];
        if (k.x == INT32_MIN) continue;
        uint32_t j = sfield_hash(k) & (new_cap - 1);
        while (nk[j].x != INT32_MIN) j = (j + 1) & (new_cap - 1);
        nk[j] = k;
        nv[j] = f->slot_val[i];
    }
    free(f->slot_key);
    free(f->slot_val);
    f->slot_key = nk;
    f->slot_val = nv;
    f->slot_cap = new_cap;
    return true;
}

/** @brief Allocate a chunk (lazily) and return its storage index.
 *         New chunks start pure empty (sdf = +FAR, material 0). */
static int32_t sfield_alloc_chunk(SField* restrict f, SFCoord cc) {
    if (f->slot_count * 10 >= f->slot_cap * 7)
        if (!sfield_grow_slots(f)) return -1;
    if (f->chunk_count == f->chunk_cap) {
        const uint32_t nc = f->chunk_cap ? f->chunk_cap * 2 : 64;
        SFCoord*      ncc = realloc(f->ccoord, (size_t)nc * sizeof(SFCoord));
        if (!ncc) return -1;
        f->ccoord = ncc;
        SFieldChunk* nch = realloc(f->chunks, (size_t)nc * sizeof(SFieldChunk));
        if (!nch) return -1;
        f->chunks = nch;
        memset(f->chunks + f->chunk_cap, 0, (size_t)(nc - f->chunk_cap) * sizeof(SFieldChunk));
        f->chunk_cap = nc;
    }
    const uint32_t ci = f->chunk_count++;
    /* ccoord stores the chunk's ORIGIN CELL (cc * chunk), not the chunk-grid
     * coordinate — consumers (brush stamps, extraction halo, PLANE load)
     * compute local indices as (cell - origin). The slot map above stays
     * keyed on the chunk-grid coordinate. */
    f->ccoord[ci] = (SFCoord){ cc.x * (int32_t)f->chunk, cc.y * (int32_t)f->chunk,
                               cc.z * (int32_t)f->chunk };
    SFieldChunk* c = &f->chunks[ci];
    c->sdf   = malloc(SFIELD_CHUNK_VOL * sizeof(float));
    c->mat   = calloc(SFIELD_CHUNK_VOL, 1);
    c->flags = calloc(SFIELD_CHUNK_VOL, 1);
    if (!c->sdf || !c->mat || !c->flags) return -1;
    for (uint32_t i = 0; i < SFIELD_CHUNK_VOL; ++i) c->sdf[i] = SFIELD_SDF_FAR;
    c->dirty = true;
    c->touched = false;

    uint32_t i = sfield_hash(cc) & (f->slot_cap - 1);
    while (f->slot_key[i].x != INT32_MIN) i = (i + 1) & (f->slot_cap - 1);
    f->slot_key[i] = cc;
    f->slot_val[i] = (int32_t)ci;
    ++f->slot_count;
    return (int32_t)ci;
}

/** @brief Find-or-allocate the chunk containing a world cell. */
static int32_t sfield_ensure_chunk(SField* restrict f, int32_t x, int32_t y, int32_t z) {
    const SFCoord cc = sfield_chunk_coord(f, x, y, z);
    int32_t ci = sfield_find_chunk(f, cc);
    if (ci < 0) ci = sfield_alloc_chunk(f, cc);
    return ci;
}

/* --- sampling ----------------------------------------------------------------- */

/** @brief SDF at a cell (any world coordinate; unallocated space = +FAR). */
[[nodiscard]] static inline float sfield_get_sdf(const SField* restrict f, int32_t x, int32_t y, int32_t z) {
    const int32_t ci = sfield_find_chunk(f, sfield_chunk_coord(f, x, y, z));
    if (ci < 0) return SFIELD_SDF_FAR;
    const SFieldChunk* c = &f->chunks[ci];
    const uint32_t n = f->chunk;
    const int32_t lx = x - ((x >= 0) ? x / (int32_t)n : ((x - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    const int32_t ly = y - ((y >= 0) ? y / (int32_t)n : ((y - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    const int32_t lz = z - ((z >= 0) ? z / (int32_t)n : ((z - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    return c->sdf[sfield_local_index(f, lx, ly, lz)];
}

/** @brief Material id at a cell (0 where unallocated). */
[[nodiscard]] static inline uint8_t sfield_get_mat(const SField* restrict f, int32_t x, int32_t y, int32_t z) {
    const int32_t ci = sfield_find_chunk(f, sfield_chunk_coord(f, x, y, z));
    if (ci < 0) return 0;
    const SFieldChunk* c = &f->chunks[ci];
    const uint32_t n = f->chunk;
    const int32_t lx = x - ((x >= 0) ? x / (int32_t)n : ((x - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    const int32_t ly = y - ((y >= 0) ? y / (int32_t)n : ((y - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    const int32_t lz = z - ((z >= 0) ? z / (int32_t)n : ((z - (int32_t)n + 1) / (int32_t)n)) * (int32_t)n;
    return c->mat[sfield_local_index(f, lx, ly, lz)];
}

/** @brief Is a world point inside solid (sdf < 0 at its cell)? */
[[nodiscard]] static inline bool sfield_solid(const SField* restrict f, float wx, float wy, float wz) {
    return sfield_get_sdf(f, (int32_t)floorf(wx), (int32_t)floorf(wy), (int32_t)floorf(wz)) < 0.0f;
}

/**
 * @brief Trilinear SDF sample at a world point (cells are unit cubes,
 *        samples at cell centres +0.5). Reads up to 8 cells across chunk
 *        boundaries through the sparse map.
 */
[[nodiscard]] static inline float sfield_sample(const SField* restrict f, float wx, float wy, float wz) {
    const float ux = wx - 0.5f, uy = wy - 0.5f, uz = wz - 0.5f;
    const int32_t x0 = (int32_t)floorf(ux), y0 = (int32_t)floorf(uy), z0 = (int32_t)floorf(uz);
    const float tx = ux - (float)x0, ty = uy - (float)y0, tz = uz - (float)z0;
    const float c000 = sfield_get_sdf(f, x0,     y0,     z0    );
    const float c100 = sfield_get_sdf(f, x0 + 1, y0,     z0    );
    const float c010 = sfield_get_sdf(f, x0,     y0 + 1, z0    );
    const float c110 = sfield_get_sdf(f, x0 + 1, y0 + 1, z0    );
    const float c001 = sfield_get_sdf(f, x0,     y0,     z0 + 1);
    const float c101 = sfield_get_sdf(f, x0 + 1, y0,     z0 + 1);
    const float c011 = sfield_get_sdf(f, x0,     y0 + 1, z0 + 1);
    const float c111 = sfield_get_sdf(f, x0 + 1, y0 + 1, z0 + 1);
    const float cx00 = c000 + (c100 - c000) * tx;
    const float cx10 = c010 + (c110 - c010) * tx;
    const float cx01 = c001 + (c101 - c001) * tx;
    const float cx11 = c011 + (c111 - c011) * tx;
    const float cxy0 = cx00 + (cx10 - cx00) * ty;
    const float cxy1 = cx01 + (cx11 - cx01) * ty;
    return cxy0 + (cxy1 - cxy0) * tz;
}

/**
 * @brief Outward surface normal at a world point: the NORMALISED GRADIENT of
 *        the trilinear field (central differences, h in world units). The SDF
 *        grows away from solid, so +grad points out of the surface.
 *        Physics and picking use this; extraction computes its own
 *        per-vertex normals over its local halo grid (editor/snets.h).
 */
static inline void sfield_gradient(const SField* restrict f, float wx, float wy, float wz,
                                   float* restrict nx, float* restrict ny, float* restrict nz) {
    const float h = 0.5f;
    float gx = sfield_sample(f, wx + h, wy, wz) - sfield_sample(f, wx - h, wy, wz);
    float gy = sfield_sample(f, wx, wy + h, wz) - sfield_sample(f, wx, wy - h, wz);
    float gz = sfield_sample(f, wx, wy, wz + h) - sfield_sample(f, wx, wy, wz - h);
    const float l = sqrtf(gx * gx + gy * gy + gz * gz);
    if (l < 1e-6f) { *nx = 0.0f; *ny = 0.0f; *nz = 1.0f; return; }
    *nx = gx / l; *ny = gy / l; *nz = gz / l;
}

/* --- lifecycle ------------------------------------------------------------------ */

/**
 * @brief Create the volume.
 * @param chunk  cells per chunk edge (power of two, e.g. 32).
 * @param bmin/bmax  workspace bounds in cells; edits outside are clipped.
 */
static void sfield_init(SField* restrict f, uint32_t chunk, SFCoord bmin, SFCoord bmax) {
    memset(f, 0, sizeof(*f));
    f->chunk = chunk ? chunk : SFIELD_CHUNK;
    f->chunk_shift = 0;
    while ((1u << f->chunk_shift) < f->chunk) ++f->chunk_shift;
    f->bmin = bmin;
    f->bmax = bmax;
    f->dirty_halo = 3;   /* 2-cell extraction halo + ceil(0.5) gradient step */
}

static void sfield_free(SField* restrict f) {
    for (uint32_t i = 0; i < f->chunk_count; ++i) {
        free(f->chunks[i].sdf);
        free(f->chunks[i].mat);
        free(f->chunks[i].flags);
    }
    free(f->chunks);
    free(f->ccoord);
    free(f->slot_key);
    free(f->slot_val);
    memset(f, 0, sizeof(*f));
}

/* --- dirty tracking ---------------------------------------------------------------- */

/** @brief Mark mesh-dirty every chunk whose extraction read range
 *         ([c0 - dirty_halo, c1 + dirty_halo]) intersects the cell AABB
 *         [lo, hi] (inclusive). Returns how many chunks were newly marked.
 *
 *         dirty_halo must cover everything extraction reads beyond the
 *         chunk's own cells: the 2-cell halo copy PLUS the normal-gradient
 *         step h (dual vertices/normals sample up to ~2+ceil(h) cells out).
 *         The host sets f->dirty_halo = 2 + ceil(h) per frame; sfield_init
 *         defaults it to 3 (h = 0.5). Too small a halo leaves stale border
 *         vertices in un-remeshed neighbours -> gaps at dirty-region
 *         borders. */
static uint32_t sfield_mark_dirty(SField* restrict f, SFCoord lo, SFCoord hi) {
    uint32_t n = 0;
    { LOOM_ZONE("sfield:mark_dirty");
    /* chunk-aligned bounds of every possibly-affected chunk, +-dirty_halo */
    const int32_t H = f->dirty_halo > 0 ? f->dirty_halo : 1;
    const SFCoord clo = sfield_chunk_coord(f, lo.x - H, lo.y - H, lo.z - H);
    const SFCoord chi = sfield_chunk_coord(f, hi.x + H, hi.y + H, hi.z + H);
    for (int32_t cz = clo.z; cz <= chi.z; ++cz)
        for (int32_t cy = clo.y; cy <= chi.y; ++cy)
            for (int32_t cx = clo.x; cx <= chi.x; ++cx) {
                const int32_t ci = sfield_find_chunk(f, (SFCoord){ cx, cy, cz });
                if (ci < 0) continue;          /* never-touched: nothing to remesh */
                if (!f->chunks[ci].dirty) { f->chunks[ci].dirty = true; ++n; }
            }
    LOOM_ZONE_END(); }
    return n;
}

/* --- edits --------------------------------------------------------------------------- */

/**
 * @brief Stamp an axis-aligned rounded-box brush at a float centre.
 *
 * The brush shape is the SDF of a box with float half-extents @p hx/@p hy/@p hz
 * and corner radius @p round (round == half makes it an exact sphere). The
 * stamped cell AABB is ceil(half) + 2, so every cell within ~2.5 cells of
 * the new surface receives an exact distance — the region Surface Nets
 * interpolates in. Cells farther out keep their previous value
 * (sign-correct; see the file comment). Use a half-extent strictly greater
 * than 0.5 to make a column of cells solid: samples sit at cell centres
 * (x+0.5), so half == 0.5 at an integer centre puts them exactly ON the box
 * face (d = 0).
 *
 * @param op    SFIELD_UNION / SFIELD_SUBTRACT / SFIELD_PAINT
 * @param mat   material id for UNION (claimed cells) and PAINT.
 * @return      number of cells whose value changed (0 = no-op).
 */
static uint32_t sfield_brush_box_f(SField* restrict f, float cx, float cy, float cz,
                                   float hx, float hy, float hz, float round,
                                   uint8_t mat, SFieldOp op) {
    if (round < 0.0f) round = 0.0f;
    if (hx < 0.0f || hy < 0.0f || hz < 0.0f) return 0;
    /* interior half-extents for the rounded box SDF */
    const float ix = hx - round, iy = hy - round, iz = hz - round;
    /* AABB margin: half-extent + 2 cells, so every cell within ~2.5 cells of
     * the new surface receives an exact stamped distance (the band Surface
     * Nets interpolates in and the gradient normals read). */
    const int32_t ax = (int32_t)ceilf(hx) + 2, ay = (int32_t)ceilf(hy) + 2, az = (int32_t)ceilf(hz) + 2;
    const SFCoord lo = { (int32_t)floorf(cx) - ax, (int32_t)floorf(cy) - ay, (int32_t)floorf(cz) - az };
    const SFCoord hi = { (int32_t)floorf(cx) + ax, (int32_t)floorf(cy) + ay, (int32_t)floorf(cz) + az };
    /* clip to the workspace */
    SFCoord a = lo, b = hi;
    if (a.x < f->bmin.x) a.x = f->bmin.x;
    if (a.y < f->bmin.y) a.y = f->bmin.y;
    if (a.z < f->bmin.z) a.z = f->bmin.z;
    if (b.x > f->bmax.x - 1) b.x = f->bmax.x - 1;
    if (b.y > f->bmax.y - 1) b.y = f->bmax.y - 1;
    if (b.z > f->bmax.z - 1) b.z = f->bmax.z - 1;
    if (a.x > b.x || a.y > b.y || a.z > b.z) return 0;

    uint32_t changed = 0;
    { LOOM_ZONE("sfield:brush");
    for (int32_t z = a.z; z <= b.z; ++z)
        for (int32_t y = a.y; y <= b.y; ++y) {
            int32_t ci_row = -1;   /* chunk of the current run of x cells */
            for (int32_t x = a.x; x <= b.x; ++x) {
                /* rounded box SDF: q = |p - c| - (half - round);
                 * d = length(max(q,0)) + min(max(q),0) - round.
                 * (half == round degenerates to an exact sphere.) */
                const float qx = fabsf((float)x + 0.5f - cx) - ix;
                const float qy = fabsf((float)y + 0.5f - cy) - iy;
                const float qz = fabsf((float)z + 0.5f - cz) - iz;
                const float ox = fmaxf(qx, 0.0f), oy = fmaxf(qy, 0.0f), oz = fmaxf(qz, 0.0f);
                float d = sqrtf(ox * ox + oy * oy + oz * oz)
                        + fminf(fmaxf(qx, fmaxf(qy, qz)), 0.0f) - round;
                if (d > SFIELD_SDF_FAR) d = SFIELD_SDF_FAR;

                const int32_t ci = (ci_row >= 0 &&
                                    (uint32_t)(x - f->ccoord[ci_row].x) < f->chunk) ? ci_row
                                   : sfield_ensure_chunk(f, x, y, z);
                if (ci < 0) continue;
                ci_row = ci;
                SFieldChunk* ch = &f->chunks[ci];
                const SFCoord cc = f->ccoord[ci];
                const uint32_t li = sfield_local_index(f, x - cc.x, y - cc.y, z - cc.z);
                float* sd = &ch->sdf[li];
                switch (op) {
                    case SFIELD_UNION: {
                        if (d < *sd) {
                            *sd = d;
                            if (d < 0.0f) ch->mat[li] = mat;   /* claimed by the brush */
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                    case SFIELD_SUBTRACT: {
                        const float nd = -d;
                        if (nd > *sd) {
                            *sd = nd;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                    case SFIELD_PAINT: {
                        if (d < 0.0f && *sd < 0.0f && ch->mat[li] != mat) {
                            ch->mat[li] = mat;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                }
            }
        }
    if (changed) {
        sfield_mark_dirty(f, a, b);
        ++f->revision;
    }
    LOOM_ZONE_END(); }
    return changed;
}

/** @brief Integer-centre variant (the usual brush API). */
static inline uint32_t sfield_brush_box(SField* restrict f, SFCoord c,
                                         float hx, float hy, float hz, float round,
                                         uint8_t mat, SFieldOp op) {
    return sfield_brush_box_f(f, (float)c.x, (float)c.y, (float)c.z,
                              hx, hy, hz, round, mat, op);
}

/** @brief Sphere brush: a rounded box with half == round (exact sphere SDF). */
static inline uint32_t sfield_brush_sphere(SField* restrict f, SFCoord c, float radius,
                                           uint8_t mat, SFieldOp op) {
    return sfield_brush_box(f, c, radius, radius, radius, radius, mat, op);
}

/**
 * @brief Flat disc brush (FREEZE + circle shape): a z-axis cylinder of radius
 * @p r and half-height 0.5, centred at float @p cz — claims exactly ONE
 * z-layer per column (cell centres are 1.0 apart in z, both can't be within
 * 0.5 of the centre plane) with a CIRCULAR xy footprint. Same AABB margin,
 * op semantics, dirty marking and revision bump as sfield_brush_box_f.
 * @return number of cells whose value changed (0 = no-op).
 */
static uint32_t sfield_brush_disc_f(SField* restrict f, float cx, float cy, float cz,
                                    float r, uint8_t mat, SFieldOp op) {
    if (r <= 0.0f) return 0;
    const int32_t ax = (int32_t)ceilf(r) + 2, az = (int32_t)ceilf(0.5f) + 2;
    const SFCoord lo = { (int32_t)floorf(cx) - ax, (int32_t)floorf(cy) - ax, (int32_t)floorf(cz) - az };
    const SFCoord hi = { (int32_t)floorf(cx) + ax, (int32_t)floorf(cy) + ax, (int32_t)floorf(cz) + az };
    SFCoord a = lo, b = hi;
    if (a.x < f->bmin.x) a.x = f->bmin.x;
    if (a.y < f->bmin.y) a.y = f->bmin.y;
    if (a.z < f->bmin.z) a.z = f->bmin.z;
    if (b.x > f->bmax.x - 1) b.x = f->bmax.x - 1;
    if (b.y > f->bmax.y - 1) b.y = f->bmax.y - 1;
    if (b.z > f->bmax.z - 1) b.z = f->bmax.z - 1;
    if (a.x > b.x || a.y > b.y || a.z > b.z) return 0;

    uint32_t changed = 0;
    { LOOM_ZONE("sfield:brush_disc");
    for (int32_t z = a.z; z <= b.z; ++z)
        for (int32_t y = a.y; y <= b.y; ++y) {
            int32_t ci_row = -1;
            for (int32_t x = a.x; x <= b.x; ++x) {
                /* cylinder SDF: true circle in xy (not a rounded box), flat in z */
                const float ax = fabsf((float)x + 0.5f - cx);
                const float ay = fabsf((float)y + 0.5f - cy);
                const float dxy = sqrtf(ax * ax + ay * ay) - r;
                const float qz = fabsf((float)z + 0.5f - cz) - 0.5f;
                float d = fmaxf(dxy, qz);
                if (d > SFIELD_SDF_FAR) d = SFIELD_SDF_FAR;

                const int32_t ci = (ci_row >= 0 &&
                                    (uint32_t)(x - f->ccoord[ci_row].x) < f->chunk) ? ci_row
                                   : sfield_ensure_chunk(f, x, y, z);
                if (ci < 0) continue;
                ci_row = ci;
                SFieldChunk* ch = &f->chunks[ci];
                const SFCoord cc = f->ccoord[ci];
                const uint32_t li = sfield_local_index(f, x - cc.x, y - cc.y, z - cc.z);
                float* sd = &ch->sdf[li];
                switch (op) {
                    case SFIELD_UNION: {
                        if (d < *sd) {
                            *sd = d;
                            if (d < 0.0f) ch->mat[li] = mat;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                    case SFIELD_SUBTRACT: {
                        const float nd = -d;
                        if (nd > *sd) {
                            *sd = nd;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                    case SFIELD_PAINT: {
                        if (d < 0.0f && *sd < 0.0f && ch->mat[li] != mat) {
                            ch->mat[li] = mat;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                            ++changed;
                        }
                        break;
                    }
                }
            }
        }
    if (changed) {
        sfield_mark_dirty(f, a, b);
        ++f->revision;
    }
    LOOM_ZONE_END(); }
    return changed;
}

/* --- deterministic scene ------------------------------------------------------------ */

/** @brief splitmix32 — tiny deterministic PRNG (explicit seed, no global state). */
static inline uint32_t sfield_splitmix32(uint32_t* restrict s) {
    uint32_t z = (*s += 0x9E3779B9u);
    z = (z ^ (z >> 16)) * 0x21F0AAADu;
    z = (z ^ (z >> 15)) * 0x735A2D97u;
    return z ^ (z >> 15);
}
static inline float sfield_rand01(uint32_t* restrict s) {
    return (float)(sfield_splitmix32(s) >> 8) * (1.0f / 16777216.0f);
}

/**
 * @brief Seed a deterministic demo scene: a ground slab, hills, an arch
 *        (overhang), a carved cave (enclosed cavity) and painted stripes.
 *        Exercises addition, subtraction and paint so the vertical slice
 *        has overhangs and enclosed cavities from the start.
 */
static void sfield_scene_demo(SField* restrict f, uint32_t seed) {
    { LOOM_ZONE("sfield:scene");
    /* ground slab */
    sfield_brush_box(f, (SFCoord){ 0, 0, 7 }, 56.0f, 56.0f, 7.0f, 2.0f, 1, SFIELD_UNION);
    /* deterministic hills (solid spheres on the slab) */
    uint32_t rng = seed ? seed : 1u;
    for (int i = 0; i < 6; ++i) {
        const float fx = sfield_rand01(&rng) * 80.0f - 40.0f;
        const float fy = sfield_rand01(&rng) * 80.0f - 40.0f;
        const float fr = 4.0f + sfield_rand01(&rng) * 5.0f;
        const SFCoord c = { (int32_t)(fx), (int32_t)(fy), 13 };
        sfield_brush_sphere(f, c, fr, 2, SFIELD_UNION);
    }
    /* a hill centred at the origin (stable target for tests/eyeballing) */
    sfield_brush_sphere(f, (SFCoord){ 0, 0, 13 }, 6.0f, 2, SFIELD_UNION);
    /* arch: two pillars + a deck (overhang) */
    sfield_brush_box(f, (SFCoord){ 22, 0, 12 }, 2.0f, 2.0f, 12.0f, 1.0f, 3, SFIELD_UNION);
    sfield_brush_box(f, (SFCoord){ 22, 22, 12 }, 2.0f, 2.0f, 12.0f, 1.0f, 3, SFIELD_UNION);
    sfield_brush_box(f, (SFCoord){ 22, 11, 25 }, 5.0f, 13.0f, 2.0f, 1.0f, 3, SFIELD_UNION);
    /* cave: carve a sphere chain into the slab under the origin hill */
    for (int i = -2; i <= 2; ++i)
        sfield_brush_sphere(f, (SFCoord){ i * 6, 0, 6 }, 4.5f, 0, SFIELD_SUBTRACT);
    /* ventilation shaft so the cavity is visibly enclosed-but-reachable */
    sfield_brush_sphere(f, (SFCoord){ 12, 0, 12 }, 2.0f, 0, SFIELD_SUBTRACT);
    /* painted stripes on the origin hill */
    for (int i = 0; i < 4; ++i)
        sfield_brush_sphere(f, (SFCoord){ -4 + i * 3, 6, 14 + i }, 3.0f, 4, SFIELD_PAINT);
    ++f->revision;
    LOOM_ZONE_END(); }
}

/* --- procedural terrain ------------------------------------------------------------- */

/** @brief Deterministic 2D lattice hash (explicit seed, no global state). */
static inline uint32_t sfield_hash2d(int32_t x, int32_t y, uint32_t seed) {
    uint32_t h = (uint32_t)x * 0x9E3779B1u ^ (uint32_t)y * 0x85EBCA77u ^ seed * 0xC2B2AE3Du;
    h ^= h >> 16; h *= 0x7FEB352Du;
    h ^= h >> 15; h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

/** @brief Smooth value noise in [0,1] on an integer lattice (seeded). */
static inline float sfield_vnoise01(uint32_t seed, float x, float y) {
    const int32_t xi = (int32_t)floorf(x), yi = (int32_t)floorf(y);
    const float fx = x - (float)xi, fy = y - (float)yi;
    const float u = fx * fx * (3.0f - 2.0f * fx);
    const float v = fy * fy * (3.0f - 2.0f * fy);
    const float a = (float)(sfield_hash2d(xi,     yi,     seed) >> 8) * (1.0f / 16777216.0f);
    const float b = (float)(sfield_hash2d(xi + 1, yi,     seed) >> 8) * (1.0f / 16777216.0f);
    const float c = (float)(sfield_hash2d(xi,     yi + 1, seed) >> 8) * (1.0f / 16777216.0f);
    const float d = (float)(sfield_hash2d(xi + 1, yi + 1, seed) >> 8) * (1.0f / 16777216.0f);
    return a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v;
}

/** @brief Fractal (fBm) value noise in [0,1]. */
static inline float sfield_fbm(uint32_t seed, float x, float y, int octaves) {
    float amp = 1.0f, freq = 1.0f, sum = 0.0f, norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum  += amp * sfield_vnoise01(seed + (uint32_t)i * 0x9E3779B9u, x * freq, y * freq);
        norm += amp;
        amp  *= 0.5f;
        freq *= 2.0f;
    }
    return sum / norm;
}

/** @brief Parameters for sfield_scene_terrain — the TERRAIN GEN node's sliders
 *         (editor/terragen.scm) read back by the host into Editor.terragen. */
typedef struct {
    uint32_t seed;        ///< deterministic PRNG seed
    float    max_height;  ///< highest elevation in cells (terrain spans ~2..max_height)
    float    feature;     ///< noise feature size in cells (bigger = broader hills)
    uint32_t rocks;       ///< boulders scattered on the surface
    uint8_t  material;    ///< single uniform material for the whole terrain
    uint32_t size_x;      ///< workspace x extent in cells — applied by the host on
                          ///< GENERATE (world resize); 2048 max for now
    uint32_t size_y;      ///< workspace y extent in cells
} SFTerrainParams;

/** @brief Terrain height (continuous) at a world (x, y); deterministic per seed. */
static inline float sfield_terrain_h(uint32_t seed, float x, float y,
                                     float feature, float max_h) {
    if (feature < 1.0f) feature = 1.0f;
    if (max_h < 3.0f) max_h = 3.0f;
    const float n     = sfield_fbm(seed,               x / feature,            y / feature,            4);
    const float swell = sfield_fbm(seed ^ 0x5BF03635u, x / (feature * 2.6f),   y / (feature * 2.6f),   2);
    const float t = n * 0.7f + swell * swell * 0.3f;   /* ~0..1 */
    return 2.0f + t * (max_h - 2.0f);
}

/**
 * @brief Reset the volume to pure empty WITHOUT removing chunks: chunk indices
 *        stay stable (the host's mesh/GPU arrays are parallel to them), so
 *        every chunk is re-filled with +FAR and marked dirty — the next remesh
 *        extracts empty meshes. Used before (re)generating terrain.
 */
static void sfield_clear(SField* restrict f) {
    { LOOM_ZONE("sfield:clear");
    for (uint32_t i = 0; i < f->chunk_count; ++i) {
        SFieldChunk* c = &f->chunks[i];
        for (uint32_t j = 0; j < SFIELD_CHUNK_VOL; ++j) c->sdf[j] = SFIELD_SDF_FAR;
        memset(c->mat, 0, SFIELD_CHUNK_VOL);
        memset(c->flags, 0, SFIELD_CHUNK_VOL);
        c->dirty = true;
        c->touched = false;
    }
    ++f->revision;
    LOOM_ZONE_END(); }
}

/**
 * @brief Procedurally generate random heightmap terrain over the whole
 *        workspace: every (x, y) column is filled from the workspace floor up
 *        to a fractal-noise height (deterministic per @p p.seed, scaled by
 *        @p p.max_height / @p p.feature), all in ONE uniform material
 *        (@p p.material), plus @p p.rocks seeded boulders on the surface.
 *        The terrain spans the full workspace x/y extent — the same xy size
 *        as the ground grid. Each column is one exact-box UNION stamp, so
 *        the composed SDF is exact at every step edge and top face (min of
 *        exact box SDFs).
 */
static void sfield_scene_terrain(SField* restrict f, SFTerrainParams p) {
    { LOOM_ZONE("sfield:terrain");
    const int32_t z0 = f->bmin.z;
    const int32_t W = f->bmax.x - f->bmin.x;
    const int32_t H = f->bmax.y - f->bmin.y;
    const uint8_t mat = p.material;
    const int32_t n = (int32_t)f->chunk;

    /* Pass 1: per-column top solid cell — the same height function, so the
     * generated surface is identical to the per-column brush-stamp version. */
    int32_t* top = malloc((size_t)W * (size_t)H * sizeof(int32_t));
    if (!top) {
        /* out of memory for the heightmap: fall back to one brush stamp per
         * column (slow, but correct) */
        for (int32_t y = f->bmin.y; y < f->bmax.y; ++y)
            for (int32_t x = f->bmin.x; x < f->bmax.x; ++x) {
                const float h = sfield_terrain_h(p.seed, (float)x + 0.5f, (float)y + 0.5f,
                                                p.feature, p.max_height);
                int32_t t = (int32_t)floorf(h);
                if (t < z0) t = z0;
                if (t > f->bmax.z - 2) t = f->bmax.z - 2;
                const float span = (float)(t + 1 - z0);
                sfield_brush_box_f(f, (float)x + 0.5f, (float)y + 0.5f,
                                   (float)z0 + span * 0.5f,
                                   0.5f, 0.5f, span * 0.5f, 0.0f, mat, SFIELD_UNION);
            }
        goto boulders;
    }
    int32_t max_top = z0;
#if defined(LOOM_PERF)
    const clock_t perf_c0 = clock();
#endif
    for (int32_t y = f->bmin.y; y < f->bmax.y; ++y)
        for (int32_t x = f->bmin.x; x < f->bmax.x; ++x) {
            const float h = sfield_terrain_h(p.seed, (float)x + 0.5f, (float)y + 0.5f,
                                            p.feature, p.max_height);
            int32_t t = (int32_t)floorf(h);                /* top solid cell */
            if (t < z0) t = z0;
            if (t > f->bmax.z - 2) t = f->bmax.z - 2;
            top[(size_t)(y - f->bmin.y) * (size_t)W + (size_t)(x - f->bmin.x)] = t;
            if (t > max_top) max_top = t;
        }
#if defined(LOOM_PERF)
    LOOM_LOG("[perf] terrain heightmap %dx%d: %.1f ms\n", W, H,
             (double)(clock() - perf_c0) / CLOCKS_PER_SEC * 1e3);
#endif

    /* Ensure every chunk the fill can touch and build a dense chunk-grid ->
     * chunk-index map, so the fill loop never hash-looks-up per cell (at
     * 1024x1024 the old per-column stamps spent most of their time in
     * ensure_chunk/mark_dirty, not in the SDF math). Only z-chunks up to the
     * highest surface band are allocated — sky stays unallocated. */
    const SFCoord c0 = sfield_chunk_coord(f, f->bmin.x, f->bmin.y, f->bmin.z);
    const SFCoord c1 = sfield_chunk_coord(f, f->bmax.x - 1, f->bmax.y - 1, f->bmax.z - 1);
    const int32_t zhi_g = (max_top + 3 < f->bmax.z - 1) ? max_top + 3 : f->bmax.z - 1;
    const int32_t cz1 = sfield_floor_div(zhi_g, n);
    const int32_t gw = c1.x - c0.x + 1, gh = c1.y - c0.y + 1, gz = cz1 - c0.z + 1;
    int32_t* cmap = malloc((size_t)gw * (size_t)gh * (size_t)gz * sizeof(int32_t));
    if (cmap) {
        for (int32_t cz = c0.z; cz <= cz1; ++cz)
            for (int32_t cy = c0.y; cy <= c1.y; ++cy)
                for (int32_t cx = c0.x; cx <= c1.x; ++cx)
                    sfield_ensure_chunk(f, cx * n, cy * n, cz * n);
        for (int32_t cz = c0.z; cz <= cz1; ++cz)
            for (int32_t cy = c0.y; cy <= c1.y; ++cy)
                for (int32_t cx = c0.x; cx <= c1.x; ++cx)
                    cmap[((cz - c0.z) * gh + (cy - c0.y)) * gw + (cx - c0.x)] =
                        sfield_find_chunk(f, (SFCoord){ cx, cy, cz });
    }

    /* Pass 2: one vertical box per column, spanning exactly [x,x+1] x [y,y+1]
     * x [z0, top+1] in continuous coords (an integer centre with half 0.5
     * would put each sample exactly ON the box face, d = 0, never solid).
     * Written directly instead of via sfield_brush_box_f, with the SAME box
     * SDF, so the resulting field is bitwise identical to stamping:
     *  - the column's own interior samples all sit strictly inside the box,
     *    where the box SDF is exactly -0.5 — a plain store, no SDF eval;
     *  - the 7x7-column stamp band around it gets the exact box SDF, but
     *    cells covered exactly by the TARGET column's own interior are
     *    skipped (every side-box distance there is >= 0.5 > -0.5, so the
     *    min is unchanged). */
    if (cmap) {
        const int32_t sh = f->chunk_shift;
        const int32_t gxy = gh * gw;   /* cmap z-stride */
        for (int32_t y = f->bmin.y; y < f->bmax.y; ++y)
            for (int32_t x = f->bmin.x; x < f->bmax.x; ++x) {
                const int32_t t = top[(size_t)(y - f->bmin.y) * (size_t)W + (size_t)(x - f->bmin.x)];
                const float span = (float)(t + 1 - z0);
                const float cz = (float)z0 + span * 0.5f;
                const float hz = span * 0.5f;
                const int32_t az = (int32_t)ceilf(hz) + 2;
                const int32_t zlo = (int32_t)floorf(cz) - az;
                const int32_t zhi = (int32_t)floorf(cz) + az;
                const int32_t za = zlo < z0 ? z0 : zlo;
                const int32_t zb = zhi > f->bmax.z - 1 ? f->bmax.z - 1 : zhi;

                /* own-column interior: exact -0.5 (chunk/column indices hoisted) */
                {
                    const int32_t ccx0 = sfield_floor_div(x, n), ccy0 = sfield_floor_div(y, n);
                    const int32_t base0 = (ccy0 - c0.y) * gw + (ccx0 - c0.x);
                    const uint32_t lx0 = (uint32_t)(x - ccx0 * n);
                    const uint32_t ly0 = (uint32_t)(y - ccy0 * n);
                    const int32_t ztop = t < zb ? t : zb;
                    for (int32_t z = za; z <= ztop; ++z) {
                        const int32_t ccz = (z >= 0) ? (z >> sh) : sfield_floor_div(z, n);
                        const int32_t ci = cmap[(ccz - c0.z) * gxy + base0];
                        if (ci < 0) continue;
                        SFieldChunk* ch = &f->chunks[ci];
                        const uint32_t li = lx0 + (uint32_t)n * ((uint32_t)(z - ccz * n) + (uint32_t)n * ly0);
                        float* sd = &ch->sdf[li];
                        if (-0.5f < *sd) {
                            *sd = -0.5f;
                            ch->mat[li] = mat;
                            ch->flags[li] |= SFIELD_CELL_EDITED;
                        }
                    }
                }
                /* stamp band: exact box SDF min-write. Per target offset the
                 * eval range tightens to z > min(t, tcell) (below that, the
                 * target column's own interior -0.5 or top band already wins),
                 * and for z <= t the side distance is exactly the constant lb
                 * (oz = 0) — no sqrt needed there. */
                for (int32_t dy = -3; dy <= 3; ++dy)
                    for (int32_t dx = -3; dx <= 3; ++dx) {
                        const int32_t X = x + dx, Y = y + dy;
                        if (X < f->bmin.x || X >= f->bmax.x ||
                            Y < f->bmin.y || Y >= f->bmax.y) continue;
                        const int32_t tcell = top[(size_t)(Y - f->bmin.y) * (size_t)W + (size_t)(X - f->bmin.x)];
                        const float qx = fabsf((float)dx) - 0.5f;   /* == |X+.5 - (x+.5)| - (0.5 - 0) */
                        const float qy = fabsf((float)dy) - 0.5f;
                        const float ox = qx > 0.0f ? qx : 0.0f;
                        const float oy = qy > 0.0f ? qy : 0.0f;
                        const float lb = sqrtf(ox * ox + oy * oy);  /* d for z <= t (side boxes) */
                        const int32_t ccx = sfield_floor_div(X, n), ccy = sfield_floor_div(Y, n);
                        const int32_t base = (ccy - c0.y) * gw + (ccx - c0.x);
                        const uint32_t lx = (uint32_t)(X - ccx * n);
                        const uint32_t ly = (uint32_t)(Y - ccy * n);
                        int32_t zs = (dx == 0 && dy == 0) ? t + 1 : (tcell < t ? tcell : t) + 1;
                        if (zs < za) zs = za;
                        for (int32_t z = zs; z <= zb; ++z) {
                            const int32_t ccz = (z >= 0) ? (z >> sh) : sfield_floor_div(z, n);
                            const int32_t ci = cmap[(ccz - c0.z) * gxy + base];
                            if (ci < 0) continue;
                            SFieldChunk* ch = &f->chunks[ci];
                            const uint32_t li = lx + (uint32_t)n * ((uint32_t)(z - ccz * n) + (uint32_t)n * ly);
                            float* sd = &ch->sdf[li];
                            float d;
                            if (z <= t && !(dx == 0 && dy == 0)) {
                                d = lb;                    /* side box, inside its z-span */
                            } else {
                                if (lb >= *sd) continue;   /* this box can't win here */
                                const float qz = fabsf((float)z + 0.5f - cz) - hz;
                                const float oz = qz > 0.0f ? qz : 0.0f;
                                d = sqrtf(ox * ox + oy * oy + oz * oz)
                                  + fminf(fmaxf(qx, fmaxf(qy, qz)), 0.0f);
                                if (d > SFIELD_SDF_FAR) d = SFIELD_SDF_FAR;
                            }
                            if (d < *sd) {
                                *sd = d;
                                if (d < 0.0f) ch->mat[li] = mat;
                                ch->flags[li] |= SFIELD_CELL_EDITED;
                            }
                        }
                    }
            }
        free(cmap);
    } else {
        /* no cmap (alloc failed): per-column brush stamps, as the fallback above */
        for (int32_t y = f->bmin.y; y < f->bmax.y; ++y)
            for (int32_t x = f->bmin.x; x < f->bmax.x; ++x) {
                const int32_t t = top[(size_t)(y - f->bmin.y) * (size_t)W + (size_t)(x - f->bmin.x)];
                const float span = (float)(t + 1 - z0);
                sfield_brush_box_f(f, (float)x + 0.5f, (float)y + 0.5f,
                                   (float)z0 + span * 0.5f,
                                   0.5f, 0.5f, span * 0.5f, 0.0f, mat, SFIELD_UNION);
            }
    }
    free(top);

    /* one dirty-marking sweep for the whole fill (fresh chunks also start
     * dirty in sfield_alloc_chunk) */
    sfield_mark_dirty(f, f->bmin, (SFCoord){ f->bmax.x - 1, f->bmax.y - 1, f->bmax.z - 1 });
#if defined(LOOM_PERF)
    LOOM_LOG("[perf] terrain fill %dx%d: %.1f ms  (%u chunks)\n", W, H,
             (double)(clock() - perf_c0) / CLOCKS_PER_SEC * 1e3, f->chunk_count);
#endif

boulders:
    /* seeded boulders resting on the surface for silhouette variety */
    uint32_t rng = p.seed ? p.seed : 1u;
    for (uint32_t i = 0; i < p.rocks; ++i) {
        const float fx = f->bmin.x + 4.0f + sfield_rand01(&rng) * (float)(f->bmax.x - f->bmin.x - 8);
        const float fy = f->bmin.y + 4.0f + sfield_rand01(&rng) * (float)(f->bmax.y - f->bmin.y - 8);
        const float fr = 2.0f + sfield_rand01(&rng) * 2.5f;
        const float fh = sfield_terrain_h(p.seed, fx, fy, p.feature, p.max_height);
        const SFCoord c = { (int32_t)fx, (int32_t)fy, (int32_t)(fh - fr * 0.5f) };
        sfield_brush_sphere(f, c, fr, mat, SFIELD_UNION);
    }
    ++f->revision;
    LOOM_ZONE_END(); }
}

/* --- PLANE save/load ------------------------------------------------------------------ */

/** @brief Save the workspace as a .plane stack: per z row, a float32 SDF
 *         slice and a uint8 material slice. Slice z is stored in the PLANE
 *         header flags. @return true on success. */
static bool sfield_save(const SField* restrict f, const char* dir) {
    const int32_t w = f->bmax.x - f->bmin.x;
    const int32_t h = f->bmax.y - f->bmin.y;
    const int32_t d = f->bmax.z - f->bmin.z;
    Plane ps, pm;
    if (!plane_alloc(&ps, (uint32_t)w, (uint32_t)h, 5)) return false;
    if (!plane_alloc(&pm, (uint32_t)w, (uint32_t)h, 3)) { plane_free(&ps); return false; }

    bool ok = true;
    for (int32_t z = 0; ok && z < d; ++z) {
        for (int32_t y = 0; y < h; ++y)
            for (int32_t x = 0; x < w; ++x) {
                const SFCoord c = { f->bmin.x + x, f->bmin.y + y, f->bmin.z + z };
                const float s = sfield_get_sdf(f, c.x, c.y, c.z);
                uint32_t bits;
                memcpy(&bits, &s, sizeof bits);   /* float -> raw bits (PLANE payload) */
                plane_set(&ps, (uint32_t)x, (uint32_t)y, bits);
                plane_set(&pm, (uint32_t)x, (uint32_t)y, sfield_get_mat(f, c.x, c.y, c.z));
            }
        char path[512];
        ps.flags = pm.flags = (uint32_t)z;
        snprintf(path, sizeof path, "%s/sdf_z%04u.plane", dir, (unsigned)z);
        ok = plane_save(&ps, path);
        if (ok) {
            snprintf(path, sizeof path, "%s/mat_z%04u.plane", dir, (unsigned)z);
            ok = plane_save(&pm, path);
        }
    }
    plane_free(&ps);
    plane_free(&pm);
    return ok;
}

/**
 * @brief Load a .plane stack written by sfield_save into a volume whose
 *        workspace bounds were already set by sfield_init. Chunks allocate
 *        lazily for slices that contain anything but pure +FAR. Materials
 *        load alongside; every loaded chunk is marked dirty for remesh.
 * @return true on success (missing/short files fail loudly).
 */
static bool sfield_load(SField* restrict f, const char* dir) {
    const int32_t w = f->bmax.x - f->bmin.x;
    const int32_t h = f->bmax.y - f->bmin.y;
    const int32_t d = f->bmax.z - f->bmin.z;
    bool ok = true;
    for (int32_t z = 0; ok && z < d; ++z) {
        char path[512];
        snprintf(path, sizeof path, "%s/sdf_z%04u.plane", dir, (unsigned)z);
        FILE* fp = fopen(path, "rb");
        if (!fp) return false;
        fseek(fp, 0, SEEK_END);
        const long len = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        uint8_t* buf = malloc((size_t)len);
        if (!buf || fread(buf, 1, (size_t)len, fp) != (size_t)len) { free(buf); fclose(fp); return false; }
        fclose(fp);
        Plane ps;
        if (!plane_load(&ps, buf, (size_t)len) || ps.width != (uint32_t)w || ps.height != (uint32_t)h || ps.shift != 5) {
            free(buf);
            return false;
        }
        snprintf(path, sizeof path, "%s/mat_z%04u.plane", dir, (unsigned)z);
        fp = fopen(path, "rb");
        if (!fp) { free(buf); return false; }
        fseek(fp, 0, SEEK_END);
        const long mlen = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        uint8_t* mbuf = malloc((size_t)mlen);
        if (!mbuf || fread(mbuf, 1, (size_t)mlen, fp) != (size_t)mlen) { free(mbuf); free(buf); fclose(fp); return false; }
        fclose(fp);
        Plane pm;
        if (!plane_load(&pm, mbuf, (size_t)mlen) || pm.width != (uint32_t)w || pm.height != (uint32_t)h || pm.shift != 3) {
            free(mbuf); free(buf);
            return false;
        }

        for (int32_t y = 0; y < h; ++y)
            for (int32_t x = 0; x < w; ++x) {
                const uint64_t raw = plane_get(&ps, (uint32_t)x, (uint32_t)y);
                float s;
                memcpy(&s, &raw, sizeof s);       /* raw bits -> float */
                if (s >= SFIELD_SDF_FAR) continue;   /* pure empty: stays unallocated */
                const SFCoord c = { f->bmin.x + x, f->bmin.y + y, f->bmin.z + z };
                const int32_t ci = sfield_ensure_chunk(f, c.x, c.y, c.z);
                if (ci < 0) { ok = false; break; }
                SFieldChunk* ch = &f->chunks[ci];
                const SFCoord cc = f->ccoord[ci];
                const uint32_t li = sfield_local_index(f, c.x - cc.x, c.y - cc.y, c.z - cc.z);
                ch->sdf[li] = s;
                ch->mat[li] = (uint8_t)plane_get(&pm, (uint32_t)x, (uint32_t)y);
            }
        free(mbuf);
        free(buf);
    }
    if (ok) {
        for (uint32_t i = 0; i < f->chunk_count; ++i) f->chunks[i].dirty = true;
        ++f->revision;
    }
    return ok;
}
