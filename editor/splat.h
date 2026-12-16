/**
 * @file editor/splat.h
 * @brief Gaussian-splat render cache over the voxel world — RENDER-ONLY.
 *
 * Implements the "soft 3D Gaussian cloud" render option for the voxel
 * viewport: instead of hard voxel-face quads, the iso-zero surface of the
 * field is rendered as a cloud of low-opacity elliptical Gaussians ("splats").
 *
 * Data flow (the volumetric field stays the sole source of truth for
 * physics/mutations — splats are a derived cache, never authoritative):
 *
 *   VoxelWorld (authoritative, editor/voxel.h)
 *     │  edits mark chunks dirty (voxel_set)
 *     ▼
 *   SplatCache — regenerated PER DIRTY REGION (splat_cache_sync):
 *     │  per chunk: bounded SDF over the 16³ cells + 1-cell halo (neighbour
 *     │  reads go through voxel_get, so cross-chunk boundaries are correct),
 *     │  then one splat per iso-zero crossing (occupied cell with an empty
 *     │  6-neighbour): centred on the exposed face, thin axis along the SDF
 *     │  gradient (the iso-surface normal), in-plane scale from the cell size,
 *     │  opacity from occupancy, colour from the palette.
 *     ▼
 *   per draw (splat_render_build): cheap affine projection from the fixed
 *     ortho isometric camera → screen-space 2-D Gaussians Σ' = JΣJᵀ with
 *     Mip-style filtering (eigenvalue clamp to the pixel footprint, sigma
 *     scaled down to conserve energy), single-axis depth sort (view depth
 *     rx+ry+rz — the camera is fixed, so depth is one linear functional),
 *     bucketing into 16×16 screen tiles.
 *     ▼
 *   raster: per tile, front-to-back compositing
 *        C = Σ Tᵢ αᵢ cᵢ,  αᵢ(p) = σᵢ · exp(-½ dᵀ Σ'⁻¹ d),  T ← T(1-αᵢ),
 *     with early-out at alpha saturation — either in software into the NG
 *     layer (headless / OpenGL backend) or uploaded for the SDL3-host GPU
 *     compute path (editor/splat_gpu.h, same 16×16 tiles + same math).
 *
 * The known failure mode — "spotty" one-disc-per-voxel rendering — is
 * rejected by construction: SPLAT_MAJOR exceeds the cell spacing and
 * SPLAT_SIGMA is low, so neighbouring splats MUST overlap and accumulate to
 * an opaque surface. The raymarched/face path stays as the reference render
 * until the splat look is certified at horde scale.
 *
 * Header-only, single-translation-unit style like the rest of editor/.
 */
#pragma once

#include "voxel.h"
#include "../field/field.h"
#include "prof.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* --- isometric projection scales (pixels per world unit) --------------------
 * Canonical home; editor/viewport.h aliases VP_HS/VS/ES to these so the
 * pick math and the splat projection can never drift apart. The view-ray
 * depth key x + y + z is exact because 2*VS/ES == 1. */
#define SPLAT_ISO_HS 12.0f
#define SPLAT_ISO_VS 6.0f
#define SPLAT_ISO_ES 12.0f

/** @brief Pick-buffer value meaning "no splat at this pixel". */
#define SPLAT_PICK_NONE 0xFFFFFFFFu

/** @brief Raster tile edge in pixels (GPU compute uses the same tiling). */
#define SPLAT_TILE 16

/** @brief Peak opacity per splat. Low on purpose: overlapping low-opacity
 *         splats are mandatory — one opaque disc per voxel is the rejected
 *         "spotty" failure mode. */
#define SPLAT_SIGMA 0.32f
/** @brief Gaussian semi-axis in the tangent plane, in world units (cell = 1).
 *         > 1/√2·cell so neighbouring face splats always overlap. */
#define SPLAT_MAJOR 1.00f
/** @brief Gaussian semi-axis along the surface normal (the thin axis). */
#define SPLAT_MINOR 0.35f
/** @brief Gaussian cutoff: q = dᵀΣ'⁻¹d beyond which α < σ·e⁻⁵ ≈ invisible. */
#define SPLAT_Q_MAX 10.0f
/** @brief Early-out: stop compositing when remaining transmittance < 2%. */
#define SPLAT_SAT_T 0.02f
/** @brief Mip-style filter: clamp the minor eigenvalue of Σ' to (0.7 px)² so
 *         sub-pixel splats widen instead of aliasing away. */
#define SPLAT_MIN_PX2 0.49f

/** @brief Exposed-face ids — same numeric values as viewport.h's ViewportFace. */
typedef enum {
    SPLAT_FACE_TOP = 0,   ///< +Z face
    SPLAT_FACE_PX  = 1,   ///< +X face
    SPLAT_FACE_PY  = 2,   ///< +Y face
    SPLAT_FACE_NX  = 3,   ///< -X face
    SPLAT_FACE_NY  = 4,   ///< -Y face (bottom -Z is never camera-facing)
    SPLAT_FACE_LIMIT
} SplatFace;

/** @brief One world-space Gaussian splat (cache-owned). */
typedef struct {
    float px, py, pz;       ///< centre (exposed-face centre, world units)
    float nx, ny, nz;       ///< outward unit normal (SDF gradient direction at iso-zero)
    float t1x, t1y, t1z;    ///< tangent axis 1 (in-plane)
    float t2x, t2y, t2z;    ///< tangent axis 2 (in-plane)
    float s_major, s_minor;///< semi-axes: in-plane / along the normal
    float sigma;            ///< peak opacity (from occupancy)
    uint32_t color;         ///< 0xRRGGBBAA palette colour
    int32_t cx, cy, cz;     ///< owning cell (pick buffer)
    int32_t face;           ///< SPLAT_FACE_* of the exposed face (pick)
} Splat;

/** @brief One screen-space splat, exactly 64 bytes — the GPU upload layout
 *         (shader reads it as 4 × vec4, i.e. 16-byte stride per vec4).
 *         Sorted front-to-back by a[3]. */
typedef struct {
    float a[4];      ///< screen centre (cx, cy), sigma, depth
    float b[4];      ///< inverse 2×2 covariance: i00, i01, i11, bbox radius
    float c[4];      ///< colour r, g, b, a
    uint32_t src;    ///< index into SplatCache.all (pick) — lives in the 4th vec4
    uint32_t pad[3]; ///< pad the 4th vec4 out to 16 bytes: sizeof == 64
} SplatProj;
static_assert(sizeof(SplatProj) == 64, "SplatProj must match the shader's 4 x vec4 layout");

/** @brief Per-chunk splat storage + the region SDF it was built from. */
typedef struct {
    Splat*   v;
    uint32_t n, cap;
    float*   sdf;   ///< SPLAT_REG³ signed distances (cell centres), or NULL
} SplatChunk;

/** @brief Region edge for the per-chunk SDF: chunk + 1-cell halo. */
#define SPLAT_REG (VOXEL_CHUNK_SIZE + 2)
#define SPLAT_REG_VOLUME (SPLAT_REG * SPLAT_REG * SPLAT_REG)

/** @brief View parameters for the affine projection (filled by the viewport).
 *         @c blur is part of the view: changing it (toolbar slider) makes the
 *         memcmp against SplatCache.last_view detect the change, so splats
 *         re-project without any chunk rebuild. */
typedef struct {
    float rot, zoom, pan_x, pan_y;
    float ox, oy;   ///< screen-space projection origin (viewport centre + pan)
    float blur;     ///< multiplier on the splat semi-axes (1 = authored size)
} SplatView;

/** @brief The render-only splat cache over a VoxelWorld. */
typedef struct {
    VoxelWorld* world;
    uint32_t (*palette)(uint8_t);   ///< palette lookup (set by the host)
    float       blur;              ///< splat semi-axis multiplier (host slider, default 1)

    SplatChunk* chunks;             ///< parallel to world->chunks
    uint32_t    chunk_cap;
    bool        structure_dirty;    ///< world chunks were rebuilt since last gather

    Splat*      all;                ///< gathered world-space splats (all chunks)
    uint32_t    all_count, all_cap;

    /* per-draw scratch (rebuilt by splat_render_build) */
    SplatProj*  proj;               ///< screen-space splats, front-to-back sorted
    uint32_t    proj_count, proj_cap;
    uint32_t*   tiles;              ///< 2 per tile: (offset, count) into tile_idx
    uint32_t    tiles_cap;          ///< allocated tile count
    uint32_t*   tile_idx;           ///< tile entries: indices into proj
    uint32_t    tile_entries, tile_idx_cap;
    uint32_t    tiles_x, tiles_y;
    bool        built;
    uint32_t    revision;    ///< bumped whenever proj/tiles were rebuilt
    SplatView   last_view;   ///< view params proj/tiles were built with
    uint32_t    last_fw, last_fh;
    bool        view_valid;

    /* SDF rebuild scratch (region-sized, reused per chunk) */
    float*      dist;
    uint8_t*    occ;
    int32_t*    queue;
} SplatCache;

/* --- palette / shading (canonical home; viewport.h delegates) -------------- */

/** @brief Material palette: colour per material id (0 = empty, unused). */
[[nodiscard]] static inline uint32_t splat_palette(uint8_t mat) {
    static const uint32_t palette[] = {
        0x00000000,   /* 0 = empty */
        0xE08BD0FF,   /* 1 = biolume pink */
        0xC3E88DFF,   /* 2 = green */
        0x82AAFFFF,   /* 3 = blue */
        0xFFCB6BFF,   /* 4 = amber */
    };
    return palette[mat < 5 ? mat : 1];
}

/** @brief Multiply the RGB channels of a 0xRRGGBBAA colour, keep alpha. */
[[nodiscard]] static inline uint32_t splat_shade(uint32_t c, float f) {
    uint32_t r = (uint32_t)(((c >> 24) & 0xFF) * f) & 0xFF;
    uint32_t g = (uint32_t)(((c >> 16) & 0xFF) * f) & 0xFF;
    uint32_t b = (uint32_t)(((c >>  8) & 0xFF) * f) & 0xFF;
    return (r << 24) | (g << 16) | (b << 8) | (c & 0xFF);
}

/* --- cache lifecycle ---------------------------------------------------------- */

static inline void splat_cache_init(SplatCache* c, VoxelWorld* w) {
    memset(c, 0, sizeof(*c));
    c->world = w;
    c->blur  = 1.0f;
    c->dist  = malloc(SPLAT_REG_VOLUME * sizeof(float));
    c->occ   = malloc(SPLAT_REG_VOLUME);
    c->queue = malloc(SPLAT_REG_VOLUME * sizeof(int32_t));
}

static inline void splat_cache_free(SplatCache* c) {
    for (uint32_t i = 0; i < c->chunk_cap; ++i) {
        free(c->chunks[i].v);
        free(c->chunks[i].sdf);
    }
    free(c->chunks);
    free(c->all);
    free(c->proj);
    free(c->tiles);
    free(c->tile_idx);
    free(c->dist);
    free(c->occ);
    free(c->queue);
    memset(c, 0, sizeof(*c));
}

/* --- per-dirty-chunk rebuild ---------------------------------------------------- */

static inline uint32_t splat_reg_index(int lx, int ly, int lz) {
    return (uint32_t)lx + SPLAT_REG * ((uint32_t)lz + SPLAT_REG * (uint32_t)ly);
}

/** @brief Face directions in SPLAT_FACE_* order. */
static const int32_t SPLAT_FACE_DIR[SPLAT_FACE_LIMIT][3] = {
    { 0, 0,  1},   /* TOP */
    { 1, 0,  0},   /* PX  */
    { 0, 1,  0},   /* PY  */
    {-1, 0,  0},   /* NX  */
    { 0,-1,  0},   /* NY  */
};

/**
 * @brief Rebuild one chunk's splats + region SDF.
 * @details The SDF is a bounded multi-source BFS (26-neighbourhood) from all
 *          frontier cells of the chunk+halo region: |sdf| = 0.5 + hops to the
 *          nearest occupancy change, signed positive inside. Neighbour reads
 *          go through voxel_get, so the halo reads across chunk boundaries are
 *          exact. Splats are emitted per exposed face of the chunk's own cells.
 */
static void splat_chunk_rebuild(SplatCache* c, uint32_t ci) {
    { LOOM_ZONE("splat:chunk_rebuild");
    VoxelWorld* w = c->world;
    const VoxelCoord cc = w->chunk_coords[ci];
    SplatChunk* sc = &c->chunks[ci];
    if (!sc->sdf) sc->sdf = malloc(SPLAT_REG_VOLUME * sizeof(float));
    const int32_t bx = cc.x * VOXEL_CHUNK_SIZE;
    const int32_t by = cc.y * VOXEL_CHUNK_SIZE;
    const int32_t bz = cc.z * VOXEL_CHUNK_SIZE;
    float* dist = c->dist;
    uint8_t* occ = c->occ;
    int32_t* queue = c->queue;

    int head = 0, tail = 0;
    for (int lz = 0; lz < SPLAT_REG; ++lz)
        for (int ly = 0; ly < SPLAT_REG; ++ly)
            for (int lx = 0; lx < SPLAT_REG; ++lx) {
                const int32_t wx = bx - 1 + lx, wy = by - 1 + ly, wz = bz - 1 + lz;
                const uint32_t idx = splat_reg_index(lx, ly, lz);
                const bool o = voxel_get(w, wx, wy, wz) != 0;
                occ[idx] = o ? 1 : 0;
                dist[idx] = 1e30f;
                bool frontier = false;
                for (int f = 0; f < 6 && !frontier; ++f) {
                    static const int32_t D6[6][3] = {
                        {0,0,1}, {1,0,0}, {0,1,0}, {-1,0,0}, {0,-1,0}, {0,0,-1}
                    };
                    if ((voxel_get(w, wx + D6[f][0], wy + D6[f][1], wz + D6[f][2]) != 0) != o)
                        frontier = true;
                }
                if (frontier) {
                    dist[idx] = 0.0f;
                    queue[tail++] = (int32_t)idx;
                }
            }
    while (head < tail) {
        const int32_t cur = queue[head++];
        const float d = dist[cur] + 1.0f;
        const int cx = cur % SPLAT_REG;
        const int cy = (cur / SPLAT_REG) % SPLAT_REG;
        const int cz = cur / (SPLAT_REG * SPLAT_REG);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!dx && !dy && !dz) continue;
                    const int nx = cx + dx, ny = cy + dy, nz = cz + dz;
                    if (nx < 0 || ny < 0 || nz < 0 ||
                        nx >= SPLAT_REG || ny >= SPLAT_REG || nz >= SPLAT_REG)
                        continue;
                    const uint32_t n = splat_reg_index(nx, ny, nz);
                    if (d < dist[n]) {
                        dist[n] = d;
                        queue[tail++] = (int32_t)n;
                    }
                }
    }
    for (uint32_t i = 0; i < SPLAT_REG_VOLUME; ++i)
        sc->sdf[i] = occ[i] ? (0.5f + dist[i]) : -(0.5f + dist[i]);

    /* Emit one splat per exposed face of the chunk's own cells (inner region). */
    sc->n = 0;
    for (int lz = 1; lz <= VOXEL_CHUNK_SIZE; ++lz)
        for (int ly = 1; ly <= VOXEL_CHUNK_SIZE; ++ly)
            for (int lx = 1; lx <= VOXEL_CHUNK_SIZE; ++lx) {
                const int32_t wx = bx + lx - 1, wy = by + ly - 1, wz = bz + lz - 1;
                const uint8_t mat = voxel_get(w, wx, wy, wz);
                if (!mat) continue;
                const uint32_t i0 = splat_reg_index(lx, ly, lz);
                /* SDF gradient at the cell (central differences over the halo);
                 * reg_index strides: x = 1, z = SPLAT_REG, y = SPLAT_REG^2 */
                const float gx = 0.5f * (sc->sdf[i0 + 1] - sc->sdf[i0 - 1]);
                const float gz = 0.5f * (sc->sdf[i0 + SPLAT_REG] - sc->sdf[i0 - SPLAT_REG]);
                const float gy = 0.5f * (sc->sdf[i0 + SPLAT_REG * SPLAT_REG]
                                         - sc->sdf[i0 - SPLAT_REG * SPLAT_REG]);
                for (int f = 0; f < SPLAT_FACE_LIMIT; ++f) {
                    const int32_t* d = SPLAT_FACE_DIR[f];
                    if (voxel_get(w, wx + d[0], wy + d[1], wz + d[2]) != 0)
                        continue;   /* face not exposed */
                    const float fx = (float)d[0], fy = (float)d[1], fz = (float)d[2];
                    /* Outward normal: face dir blended with the SDF gradient
                     * (n = normalize(f − ∇sdf)); degenerate gradient (isolated
                     * cell) falls back to the exact face normal. */
                    float nx = fx - gx, ny = fy - gy, nz = fz - gz;
                    const float nl = sqrtf(nx * nx + ny * ny + nz * nz);
                    if (nl < 1e-3f) { nx = fx; ny = fy; nz = fz; }
                    else { nx /= nl; ny /= nl; nz /= nl; }
                    /* Tangent frame: t1 = normalize(n × ref), t2 = n × t1. */
                    const float rx = fabsf(nz) < 0.9f ? 0.0f : 1.0f;
                    const float rz = fabsf(nz) < 0.9f ? 1.0f : 0.0f;
                    float t1x = ny * rz - nz * 0.0f;
                    float t1y = nz * rx - nx * rz;
                    float t1z = nx * 0.0f - ny * rx;
                    const float t1l = sqrtf(t1x * t1x + t1y * t1y + t1z * t1z);
                    if (t1l > 1e-6f) { t1x /= t1l; t1y /= t1l; t1z /= t1l; }
                    else { t1x = 1.0f; t1y = 0.0f; t1z = 0.0f; }
                    const float t2x = ny * t1z - nz * t1y;
                    const float t2y = nz * t1x - nx * t1z;
                    const float t2z = nx * t1y - ny * t1x;

                    if (sc->n == sc->cap) {
                        sc->cap = sc->cap ? sc->cap * 2 : 64;
                        sc->v = realloc(sc->v, (size_t)sc->cap * sizeof(Splat));
                    }
                    Splat* s = &sc->v[sc->n++];
                    s->px = (float)wx + 0.5f + 0.5f * fx;
                    s->py = (float)wy + 0.5f + 0.5f * fy;
                    s->pz = (float)wz + 0.5f + 0.5f * fz;
                    s->nx = nx; s->ny = ny; s->nz = nz;
                    s->t1x = t1x; s->t1y = t1y; s->t1z = t1z;
                    s->t2x = t2x; s->t2y = t2y; s->t2z = t2z;
                    s->s_major = SPLAT_MAJOR;
                    s->s_minor = SPLAT_MINOR;
                    s->sigma = SPLAT_SIGMA;              /* opacity from occupancy: occupied surface cell */
                    s->color = c->palette ? c->palette(mat) : splat_palette(mat);
                    s->cx = wx; s->cy = wy; s->cz = wz;
                    s->face = f;
                }
            }
    LOOM_ZONE_END(); }
}

/** @brief Rebuild every dirty world chunk. @return true if any was rebuilt. */
static bool splat_cache_sync(SplatCache* c) {
    VoxelWorld* w = c->world;
    if (!w) return false;
    if (c->chunk_cap < w->chunk_count) {
        const uint32_t old = c->chunk_cap;
        c->chunks = realloc(c->chunks, (size_t)w->chunk_count * sizeof(SplatChunk));
        memset(c->chunks + old, 0, (size_t)(w->chunk_count - old) * sizeof(SplatChunk));
        c->chunk_cap = w->chunk_count;
    }
    bool any = false;
    for (uint32_t ci = 0; ci < w->chunk_count; ++ci) {
        if (!w->chunks[ci].dirty) continue;
        splat_chunk_rebuild(c, ci);
        w->chunks[ci].dirty = false;
        any = true;
    }
    if (any) c->structure_dirty = true;
    return any;
}

/** @brief Gather all chunks' splats into the flat render array. */
static void splat_gather(SplatCache* c) {
    uint64_t total = 0;
    for (uint32_t ci = 0; ci < c->chunk_cap; ++ci)
        total += c->chunks[ci].n;
    if (total > UINT32_MAX) total = UINT32_MAX;
    if (c->all_cap < total) {
        c->all_cap = (uint32_t)total * 2 + 64;
        c->all = realloc(c->all, (size_t)c->all_cap * sizeof(Splat));
    }
    uint32_t n = 0;
    for (uint32_t ci = 0; ci < c->chunk_cap; ++ci) {
        const SplatChunk* sc = &c->chunks[ci];
        if (sc->n) {
            memcpy(c->all + n, sc->v, (size_t)sc->n * sizeof(Splat));
            n += sc->n;
        }
    }
    c->all_count = n;
    c->structure_dirty = false;
}

/* --- projection + sort + tile bucketing ------------------------------------------ */

/**
 * @brief LSD radix sort of packed 64-bit keys (8 passes × 8 bits, 256-bucket
 *        histogram on the stack). Stable, allocation-free besides @p tmp,
 *        and re-entrant — replaces the qsort + static-global-key hack.
 *        Sorts ascending by the full 64-bit value (quantized key << 32 | index),
 *        so ties fall back to ascending index.
 */
static void splat_radix_sort_u64(uint64_t* restrict keys, uint32_t n, uint64_t* restrict tmp) {
    if (n < 2) return;
    uint32_t count[256];
    for (int pass = 0; pass < 8; ++pass) {
        const unsigned shift = (unsigned)pass * 8u;
        memset(count, 0, sizeof(count));
        for (uint32_t i = 0; i < n; ++i)
            ++count[(keys[i] >> shift) & 0xFFu];
        uint32_t sum = 0;
        for (int b = 0; b < 256; ++b) {
            const uint32_t c = count[b];
            count[b] = sum;
            sum += c;
        }
        for (uint32_t i = 0; i < n; ++i)
            tmp[count[(keys[i] >> shift) & 0xFFu]++] = keys[i];
        memcpy(keys, tmp, (size_t)n * sizeof(uint64_t));
    }
}

/**
 * @brief Sync dirty chunks, project all splats to screen space, sort
 *        front-to-back (single view-depth axis), bucket into 16×16 tiles.
 *        Fills c->proj / c->tiles / c->tile_idx; sets c->built.
 */
static void splat_render_build(SplatCache* c, const SplatView* v, uint32_t fw, uint32_t fh) {
    { LOOM_ZONE("splat:sync");
    splat_cache_sync(c);
    LOOM_ZONE_END(); }
    const bool structure_changed = c->structure_dirty;
    if (structure_changed) splat_gather(c);
    /* Re-project only when the splats or the view actually changed; hover-
     * only repaints then cost a chunk-flag scan instead of a full rebuild.
     * c->revision tells the host (and the viewport) that proj/tiles moved. */
    const bool view_changed = !c->view_valid || c->last_fw != fw || c->last_fh != fh ||
                              memcmp(&c->last_view, v, sizeof(SplatView)) != 0;
    if (!c->built || structure_changed || view_changed) {
    if (c->proj_cap < c->all_count) {
        c->proj_cap = c->all_count * 2 + 64;
        c->proj = realloc(c->proj, (size_t)c->proj_cap * sizeof(SplatProj));
    }

    const float cr = cosf(v->rot), sr = sinf(v->rot);
    /* camera direction in world space: R^-1 (1,1,1) = (cr+sr, cr-sr, 1) */
    float vdx = cr + sr, vdy = cr - sr, vdz = 1.0f;
    const float vdl = sqrtf(vdx * vdx + vdy * vdy + vdz * vdz);
    vdx /= vdl; vdy /= vdl; vdz /= vdl;

    const float z = v->zoom;
    /* affine Jacobian of the world→screen map (yaw + uniform zoom + iso) */
    const float J[2][3] = {
        { z * SPLAT_ISO_HS * (cr - sr), -z * SPLAT_ISO_HS * (cr + sr), 0.0f },
        { z * SPLAT_ISO_VS * (cr + sr),  z * SPLAT_ISO_VS * (cr - sr), -z * SPLAT_ISO_ES },
    };

    uint32_t n = 0;
    { LOOM_ZONE("splat:project");
    for (uint32_t i = 0; i < c->all_count; ++i) {
        const Splat* s = &c->all[i];
        /* back-face cull in view space: the camera looks along (1,1,1) */
        const float nvx = s->nx * cr - s->ny * sr;
        const float nvy = s->nx * sr + s->ny * cr;
        if (nvx + nvy + s->nz <= 0.0f) continue;

        const float rx = (s->px * cr - s->py * sr) * z;
        const float ry = (s->px * sr + s->py * cr) * z;
        const float rz = s->pz * z;
        const float cx = (rx - ry) * SPLAT_ISO_HS + v->ox;
        const float cy = (rx + ry) * SPLAT_ISO_VS - rz * SPLAT_ISO_ES + v->oy;

        /* world covariance Σ = s_maj²(t1t1ᵀ + t2t2ᵀ) + s_min² nnᵀ, then Σ' = JΣJᵀ.
         * The semi-axes are scaled by the view's blur factor (toolbar slider). */
        const float t1[3] = { s->t1x, s->t1y, s->t1z };
        const float t2[3] = { s->t2x, s->t2y, s->t2z };
        const float nn[3] = { s->nx, s->ny, s->nz };
        const float bl = v->blur > 0.0f ? v->blur : 1.0f;   /* defensive: blur 0 would zero the covariance */
        const float bmaj = s->s_major * bl, bmin = s->s_minor * bl;
        const float sm = bmaj * bmaj, sn = bmin * bmin;
        float A = 0.0f, B = 0.0f, C = 0.0f;
        for (int k = 0; k < 3; ++k) {
            for (int m = 0; m < 3; ++m) {
                const float smm = sm * (t1[k] * t1[m] + t2[k] * t2[m]) + sn * nn[k] * nn[m];
                A += J[0][k] * smm * J[0][m];
                B += J[0][k] * smm * J[1][m];
                C += J[1][k] * smm * J[1][m];
            }
        }
        const float det = A * C - B * B;
        if (det <= 1e-9f) continue;
        /* eigenvalues of the symmetric 2×2 Σ' */
        const float tr = A + C;
        const float disc = sqrtf(fmaxf(0.0f, (A - C) * (A - C) * 0.25f + B * B));
        const float l1 = tr * 0.5f + disc;
        float l2 = tr * 0.5f - disc;
        /* Mip-style filtering: clamp the minor eigenvalue to the pixel
         * footprint and scale sigma down so ∫α dA = σ·2π√det is conserved
         * (wide, faint kernel instead of a sub-pixel point that aliases). */
        float k = 1.0f;
        if (l2 < SPLAT_MIN_PX2) {
            const float l2c = fmaxf(l2, 1e-6f);
            k = SPLAT_MIN_PX2 / l2c;
        }
        const float detc = det * k * k;
        const float sigma = s->sigma / k;
        const float i00 = (C * k) / detc, i01 = (-B * k) / detc, i11 = (A * k) / detc;
        const float rad = sqrtf(SPLAT_Q_MAX * l1 * k);   /* screen bbox radius */
        if (cx + rad < 0.0f || cy + rad < 0.0f ||
            cx - rad > (float)fw || cy - rad > (float)fh)
            continue;

        /* lambert shade from the SDF normal, palette base colour */
        float ndl = s->nx * vdx + s->ny * vdy + s->nz * vdz;
        if (ndl < 0.0f) ndl = 0.0f;
        const uint32_t col = splat_shade(s->color, 0.55f + 0.45f * ndl);

        SplatProj* p = &c->proj[n++];
        p->a[0] = cx; p->a[1] = cy; p->a[2] = sigma; p->a[3] = rx + ry + rz;
        p->b[0] = i00; p->b[1] = i01; p->b[2] = i11; p->b[3] = rad;
        p->c[0] = (float)((col >> 24) & 0xFF) / 255.0f;
        p->c[1] = (float)((col >> 16) & 0xFF) / 255.0f;
        p->c[2] = (float)((col >>  8) & 0xFF) / 255.0f;
        p->c[3] = 1.0f;
        p->src = i;
        p->pad[0] = p->pad[1] = p->pad[2] = 0;
    }
    c->proj_count = n;
    LOOM_ZONE_END(); }

    /* single-axis depth sort, front-to-back (larger view depth = nearer).
     * Radix sort on the quantized 32-bit depth packed with the source index
     * (descending key → front-to-back); the proj array itself is reordered
     * because the GPU path uploads it in this order. */
    { LOOM_ZONE("splat:sort");
    if (n > 1) {
        float kmin = c->proj[0].a[3], kmax = kmin;
        for (uint32_t i = 1; i < n; ++i) {
            const float d = c->proj[i].a[3];
            if (d < kmin) kmin = d;
            if (d > kmax) kmax = d;
        }
        const float krange = kmax - kmin;
        const float kscale = krange > 0.0f ? (float)UINT32_MAX / krange : 0.0f;
        uint64_t* packed = malloc((size_t)n * sizeof(uint64_t));
        uint64_t* tmp    = malloc((size_t)n * sizeof(uint64_t));
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t q = (uint32_t)((c->proj[i].a[3] - kmin) * kscale);
            packed[i] = ((uint64_t)(UINT32_MAX - q) << 32) | i;   /* descending */
        }
        splat_radix_sort_u64(packed, n, tmp);
        SplatProj* sorted = malloc((size_t)n * sizeof(SplatProj));
        for (uint32_t k = 0; k < n; ++k)
            sorted[k] = c->proj[packed[k] & 0xFFFFFFFFu];
        memcpy(c->proj, sorted, (size_t)n * sizeof(SplatProj));
        free(sorted);
        free(packed);
        free(tmp);
    }
    LOOM_ZONE_END(); }

    /* 16×16 tile bucketing (counting sort over the sorted splats) */
    { LOOM_ZONE("splat:bucket");
    c->tiles_x = (fw + SPLAT_TILE - 1) / SPLAT_TILE;
    c->tiles_y = (fh + SPLAT_TILE - 1) / SPLAT_TILE;
    const uint32_t ntiles = c->tiles_x * c->tiles_y;
    if (c->tiles_cap < ntiles) {
        c->tiles_cap = ntiles * 2 + 64;
        c->tiles = realloc(c->tiles, (size_t)c->tiles_cap * 2 * sizeof(uint32_t));
    }
    memset(c->tiles, 0, (size_t)ntiles * 2 * sizeof(uint32_t));

    /* pass 1: count entries per tile */
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const SplatProj* p = &c->proj[i];
        const float rad = p->b[3];
        int tx0 = (int)floorf((p->a[0] - rad) / SPLAT_TILE);
        int ty0 = (int)floorf((p->a[1] - rad) / SPLAT_TILE);
        int tx1 = (int)floorf((p->a[0] + rad) / SPLAT_TILE);
        int ty1 = (int)floorf((p->a[1] + rad) / SPLAT_TILE);
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if (tx1 >= (int)c->tiles_x) tx1 = (int)c->tiles_x - 1;
        if (ty1 >= (int)c->tiles_y) ty1 = (int)c->tiles_y - 1;
        for (int ty = ty0; ty <= ty1; ++ty)
            for (int tx = tx0; tx <= tx1; ++tx) {
                c->tiles[(ty * c->tiles_x + tx) * 2 + 1]++;
                ++total;
            }
    }
    if (c->tile_idx_cap < total) {
        c->tile_idx_cap = total * 2 + 64;
        c->tile_idx = realloc(c->tile_idx, (size_t)c->tile_idx_cap * sizeof(uint32_t));
    }
    /* prefix sums → offsets (counts stay in the +1 slot) */
    uint32_t run = 0;
    for (uint32_t t = 0; t < ntiles; ++t) {
        c->tiles[t * 2] = run;
        run += c->tiles[t * 2 + 1];
    }
    /* pass 2: fill (tiles[t*2] becomes the fill cursor; offsets recomputed after) */
    for (uint32_t i = 0; i < n; ++i) {
        const SplatProj* p = &c->proj[i];
        const float rad = p->b[3];
        int tx0 = (int)floorf((p->a[0] - rad) / SPLAT_TILE);
        int ty0 = (int)floorf((p->a[1] - rad) / SPLAT_TILE);
        int tx1 = (int)floorf((p->a[0] + rad) / SPLAT_TILE);
        int ty1 = (int)floorf((p->a[1] + rad) / SPLAT_TILE);
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if (tx1 >= (int)c->tiles_x) tx1 = (int)c->tiles_x - 1;
        if (ty1 >= (int)c->tiles_y) ty1 = (int)c->tiles_y - 1;
        for (int ty = ty0; ty <= ty1; ++ty)
            for (int tx = tx0; tx <= tx1; ++tx) {
                const uint32_t t = ty * c->tiles_x + tx;
                c->tile_idx[c->tiles[t * 2]++] = i;
            }
    }
    /* recompute offsets from the counts */
    run = 0;
    for (uint32_t t = 0; t < ntiles; ++t) {
        c->tiles[t * 2] = run;
        run += c->tiles[t * 2 + 1];
    }
    c->tile_entries = total;
    c->built = true;
    c->last_view = *v;
    c->last_fw = fw;
    c->last_fh = fh;
    c->view_valid = true;
    ++c->revision;
    LOOM_ZONE_END(); }
    }
}

/* --- software raster (headless / OpenGL backend) ----------------------------------- */

/**
 * @brief Rasterize the built splats into a layer (16×16 tiles, per-tile
 *        front-to-back alpha compositing, early-out at alpha saturation) and
 *        fill the pick buffer (front-most splat per pixel wins).
 *        C = Σ Tᵢ αᵢ cᵢ with αᵢ(p) = σᵢ·exp(-½ dᵀΣ'⁻¹d); the pixel is then
 *        composited over the existing layer content: out = C + T·bg.
 */
static void splat_raster_cpu(SplatCache* c, Frame* restrict layer, const ltrb32u* restrict b,
                             uint32_t* restrict pick, uint8_t* restrict pick_face,
                             uint32_t pick_cap) {
    const uint32_t fw = layer->width, fh = layer->height;
    const uint32_t bw = b->r - b->l + 1;
    for (uint32_t ty = 0; ty < c->tiles_y; ++ty)
        for (uint32_t tx = 0; tx < c->tiles_x; ++tx) {
            const uint32_t t = ty * c->tiles_x + tx;
            const uint32_t off = c->tiles[t * 2], cnt = c->tiles[t * 2 + 1];
            if (!cnt) continue;
            int x0 = (int)(tx * SPLAT_TILE), y0 = (int)(ty * SPLAT_TILE);
            int x1 = x0 + SPLAT_TILE - 1, y1 = y0 + SPLAT_TILE - 1;
            if (x0 < (int)b->l) x0 = (int)b->l;
            if (y0 < (int)b->t) y0 = (int)b->t;
            if (x1 > (int)b->r) x1 = (int)b->r;
            if (y1 > (int)b->b) y1 = (int)b->b;
            if (x1 >= (int)fw) x1 = (int)fw - 1;
            if (y1 >= (int)fh) y1 = (int)fh - 1;
            for (int y = y0; y <= y1; ++y) {
                uint32_t* restrict row = layer->data + (uint32_t)y * fw;
                for (int x = x0; x <= x1; ++x) {
                    const uint32_t li = (uint32_t)(y - (int)b->t) * bw + (uint32_t)(x - (int)b->l);
                    const bool do_pick = pick && li < pick_cap;
                    float cr = 0.0f, cg = 0.0f, cb = 0.0f, T = 1.0f;
                    float best_a = 0.0f;
                    uint32_t best_src = SPLAT_PICK_NONE;
                    for (uint32_t k = off; k < off + cnt; ++k) {
                        const SplatProj* s = &c->proj[c->tile_idx[k]];
                        const float dx = (float)x + 0.5f - s->a[0];
                        const float dy = (float)y + 0.5f - s->a[1];
                        const float q = s->b[0] * dx * dx + 2.0f * s->b[1] * dx * dy
                                      + s->b[2] * dy * dy;
                        if (q > SPLAT_Q_MAX) continue;
                        const float alpha = s->a[2] * expf(-0.5f * q);
                        if (alpha < 1.0f / 255.0f) continue;
                        /* pick: the dominant (max-alpha) splat at this pixel, not
                         * merely the first in depth order — big near discs can
                         * tail over pixels whose front surface is a farther cell */
                        if (do_pick && alpha > best_a) {
                            best_a = alpha;
                            best_src = s->src;
                        }
                        cr += T * alpha * s->c[0];
                        cg += T * alpha * s->c[1];
                        cb += T * alpha * s->c[2];
                        T *= 1.0f - alpha;
                        if (T < SPLAT_SAT_T) break;   /* alpha saturation early-out */
                    }
                    if (do_pick && best_src != SPLAT_PICK_NONE) {
                        pick[li] = best_src;
                        pick_face[li] = (uint8_t)c->all[best_src].face;
                    }
                    if (T < 1.0f) {
                        const uint32_t bg = row[x];
                        const float br = (float)((bg >> 24) & 0xFF);
                        const float bgc = (float)((bg >> 16) & 0xFF);
                        const float bb = (float)((bg >>  8) & 0xFF);
                        /* c[] channels are 0..1; scale to 0..255 before adding
                         * the existing (0..255) background for out = C + T·bg */
                        const uint32_t r = (uint32_t)fminf(255.0f, cr * 255.0f + T * br);
                        const uint32_t g = (uint32_t)fminf(255.0f, cg * 255.0f + T * bgc);
                        const uint32_t bl = (uint32_t)fminf(255.0f, cb * 255.0f + T * bb);
                        row[x] = (r << 24) | (g << 16) | (bl << 8) | 0xFFu;
                    }
                }
            }
        }
    field_frame_mark(layer, (int32_t)b->l, (int32_t)b->t, (int32_t)b->r, (int32_t)b->b);
}

/**
 * @brief Pick-buffer-only pass for the GPU splat path: stamps each splat's
 *        covered pixels (front-most wins) without shading. The GPU compute
 *        pass does the visible rasterization (editor/splat_gpu.h).
 */
static void splat_pick_stamp(SplatCache* c, const ltrb32u* restrict b,
                              uint32_t* restrict pick, uint8_t* restrict pick_face,
                              uint32_t pick_cap) {
    if (!pick) return;
    const uint32_t bw = b->r - b->l + 1;
    for (uint32_t ty = 0; ty < c->tiles_y; ++ty)
        for (uint32_t tx = 0; tx < c->tiles_x; ++tx) {
            const uint32_t t = ty * c->tiles_x + tx;
            const uint32_t off = c->tiles[t * 2], cnt = c->tiles[t * 2 + 1];
            if (!cnt) continue;
            int x0 = (int)(tx * SPLAT_TILE), y0 = (int)(ty * SPLAT_TILE);
            int x1 = x0 + SPLAT_TILE - 1, y1 = y0 + SPLAT_TILE - 1;
            if (x0 < (int)b->l) x0 = (int)b->l;
            if (y0 < (int)b->t) y0 = (int)b->t;
            if (x1 > (int)b->r) x1 = (int)b->r;
            if (y1 > (int)b->b) y1 = (int)b->b;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const uint32_t li = (uint32_t)(y - (int)b->t) * bw + (uint32_t)(x - (int)b->l);
                    if (li >= pick_cap || pick[li] != SPLAT_PICK_NONE) continue;
                    /* dominant (max-alpha) splat at this pixel wins the pick;
                     * alpha = sigma*exp(-q/2) is monotonic in q, so the
                     * winner is the smallest q — no expf in this hot loop */
                    float best_q = 1e30f;
                    uint32_t best_src = SPLAT_PICK_NONE;
                    for (uint32_t k = off; k < off + cnt; ++k) {
                        const SplatProj* s = &c->proj[c->tile_idx[k]];
                        const float dx = (float)x + 0.5f - s->a[0];
                        const float dy = (float)y + 0.5f - s->a[1];
                        const float q = s->b[0] * dx * dx + 2.0f * s->b[1] * dx * dy
                                      + s->b[2] * dy * dy;
                        if (q > SPLAT_Q_MAX) continue;
                        if (q < best_q) {
                            best_q = q;
                            best_src = s->src;
                        }
                    }
                    if (best_src != SPLAT_PICK_NONE) {
                        pick[li] = best_src;
                        pick_face[li] = (uint8_t)c->all[best_src].face;
                    }
                }
        }
}
