/**
 * @file editor/snets.h
 * @brief CPU Naive Surface Nets — iso-zero surface extraction, one mesh per
 *        chunk, derived RENDER-ONLY data over editor/sfield.h.
 *
 * The volume stays authoritative; this header only converts dirty chunks
 * into triangle soups for the mesh renderer (editor/mesh_gpu.h on Vulkan,
 * the software rasteriser in the viewport otherwise).
 *
 * ALGORITHM (naive surface nets over per-cell SDF samples at cell centres):
 *
 *  - SDF samples live at cell centres (cell (x,y,z) -> point (+0.5,+0.5,
 *    +0.5)). A "dual cell" d is a 2x2x2 block of samples d..d+1 per axis.
 *    If its 8 samples straddle iso-zero, the block gets ONE dual vertex at
 *    the average of its edge zero-crossings (linear interpolation along
 *    each crossing edge — smooth silhouettes, no stair steps).
 *
 *  - A "primal edge" is a pair of adjacent samples along one axis. When
 *    its two samples straddle iso-zero, the surface crosses it and a QUAD
 *    is emitted joining the 4 dual vertices around that edge. Winding is
 *    flipped by the sign of the first sample, so front faces point out of
 *    the solid everywhere (consistent lighting, no chunk seams).
 *
 *  - OWNERSHIP (crack-free + duplicate-free): a chunk emits exactly the
 *    primal edges whose FIRST sample cell it owns. Every edge has exactly
 *    one owner chunk, and the 4 dual vertices it joins are recomputed
 *    from the SAME world samples on both sides of a chunk border, by the
 *    same code — so border vertices (and their gradient normals) are
 *    bitwise identical in both chunks: no cracks, no normal seams.
 *
 *  - HALO: extraction reads a (chunk + 2)-cell halo. One cell feeds
 *    geometry (dual cells of owned edges reach 1 cell out); the second
 *    feeds per-vertex normal gradients, so central differences at border
 *    vertices never clamp against the sample-grid edge on either side of
 *    a chunk border.
 *
 *  - MATERIALS are never interpolated: a quad carries the material of the
 *    SOLID cell of its bracketing pair (deterministic). Vertices are
 *    non-indexed (6 per quad) so per-quad materials need no provoking-
 *    vertex support. The ONE interpolated texturing attribute is the blend
 *    weight SNVertex.tw (fraction of the blend-neighbour material nmat around
 *    the vertex, see sn_tex_blend) — it smooths the texture-slot border
 *    between ANY two slots when BLEND is on, without interpolating material
 *    ids. Triplanar coordinates are derived in the shader from world position
 *    (no UV attribute).
 *
 *  - Chunks whose halo is uniformly solid or uniformly empty produce no
 *    geometry at all (skip test in the copy pass).
 *
 * Normals come from the SDF gradient (normalised central differences of the
 * trilinearly interpolated field at the vertex; +grad points out of the
 * solid), never from triangle faces — smooth on smooth fields, exact at
 * sharp field discontinuities.
 *
 * TUNABLES: the iso level (solid = sdf < ctx->iso, default 0), the gradient
 * step ctx->h (default 0.5), the projection step count ctx->proj (default
 * 0) and the geometry style ctx->style (SN_STYLE_*, default SMOOTH) live in
 * SNetsCtx so the host can drive them (editor mesh panel NORM / PROJ / STYLE);
 * snets_ctx_init sets the classic defaults, so existing callers are
 * unaffected. proj > 0 Newton-refines the crossing-average vertex onto the
 * true iso-surface of the trilinear field (proj = 0 keeps the plain average
 * bitwise). style = STRICT quantizes normals to the dominant axis and snaps
 * vertices to cell-boundary planes; CRYSTAL snaps normals to the 26 crystal
 * directions and bakes flat per-quad facet normals; SMOOTH keeps the plain
 * gradient normals bitwise. All styles are pure functions of world samples,
 * so border vertices stay bitwise identical across chunks.
 *
 * Header-only, single-translation-unit style like the rest of editor/.
 */
#pragma once

#include "sfield.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/** @brief One mesh vertex: position + gradient normal + material id +
 *         texture blend data. 40 bytes; meshes are non-indexed triangle
 *         soups. @p mat is the quad's material (FLAT per quad — never
 *         interpolated). @p nmat is the dominant OTHER material in the
 *         vertex's blend neighbourhood and @p tw the fraction of solid
 *         neighbourhood cells carrying it (see sn_tex_blend): renderers mix
 *         texture slot @p mat with slot @p nmat by @p tw when BLEND is on,
 *         which smooths the border between ANY two texture slots, not just
 *         1/2. nmat == mat means no blend. */
typedef struct {
    float    px, py, pz;
    float    nx, ny, nz;
    uint32_t mat;
    uint32_t nmat;   ///< blend-neighbour material (== mat when not blending)
    float    tw;     ///< fraction of solid neighbourhood cells with material nmat
    uint32_t _pad;   ///< keep the stride at 40 bytes
} SNVertex;

/** @brief One chunk's extracted mesh (derived cache, rebuildable). */
typedef struct {
    SNVertex* v;
    uint32_t  vert_count;   ///< 6 per emitted quad
    uint32_t  vert_cap;
    uint32_t  tri_count;   ///< 2 per quad
    uint32_t  revision;    ///< bumped by every extraction (upload check)
    bool      empty;       ///< last extraction produced nothing
} SNMesh;

/* --- geometry styles (STRICT / CRYSTAL) ---------------------------------------
 * Applied per dual vertex / per quad as PURE functions of world samples, so
 * border vertices stay bitwise identical across chunks (crack-free) for any
 * style. SN_STYLE_SMOOTH (0) is the default and leaves everything bitwise
 * untouched. Shared with dcon.h (which includes this file). */
enum { SN_STYLE_SMOOTH = 0, SN_STYLE_STRICT = 1, SN_STYLE_CRYSTAL = 2 };

/** 26 crystallographic directions: 6 face {100}, 8 corner {111}, 12 edge
 *  {110}, unit length (r = 1/sqrt(3), s = 1/sqrt(2)). */
static const float SN_CRYSTAL_DIRS[26][3] = {
    { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
    { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
    { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f },
    { 0.57735027f,  0.57735027f,  0.57735027f }, { -0.57735027f,  0.57735027f,  0.57735027f },
    { 0.57735027f, -0.57735027f,  0.57735027f }, { -0.57735027f, -0.57735027f,  0.57735027f },
    { 0.57735027f,  0.57735027f, -0.57735027f }, { -0.57735027f,  0.57735027f, -0.57735027f },
    { 0.57735027f, -0.57735027f, -0.57735027f }, { -0.57735027f, -0.57735027f, -0.57735027f },
    { 0.70710678f,  0.70710678f, 0.0f }, {  0.70710678f, -0.70710678f, 0.0f },
    { -0.70710678f,  0.70710678f, 0.0f }, { -0.70710678f, -0.70710678f, 0.0f },
    { 0.70710678f, 0.0f,  0.70710678f }, {  0.70710678f, 0.0f, -0.70710678f },
    { -0.70710678f, 0.0f,  0.70710678f }, { -0.70710678f, 0.0f, -0.70710678f },
    { 0.0f,  0.70710678f,  0.70710678f }, { 0.0f,  0.70710678f, -0.70710678f },
    { 0.0f, -0.70710678f,  0.70710678f }, { 0.0f, -0.70710678f, -0.70710678f },
};

/** @brief Quantize a unit normal per style: STRICT -> its dominant axis
 *         (±x/±y/±z, ties broken toward the lowest axis — deterministic);
 *         CRYSTAL -> the nearest of the 26 crystal directions (ties -> lowest
 *         index). SMOOTH is a no-op (bitwise untouched). */
static inline void sn_quantize_normal(int style, float* nx, float* ny, float* nz) {
    if (style == SN_STYLE_SMOOTH) return;
    if (style == SN_STYLE_STRICT) {
        const float ax = fabsf(*nx), ay = fabsf(*ny), az = fabsf(*nz);
        if (ax >= ay && ax >= az)      { *nx = *nx >= 0.0f ? 1.0f : -1.0f; *ny = 0.0f; *nz = 0.0f; }
        else if (ay >= az)             { *nx = 0.0f; *ny = *ny >= 0.0f ? 1.0f : -1.0f; *nz = 0.0f; }
        else                           { *nx = 0.0f; *ny = 0.0f; *nz = *nz >= 0.0f ? 1.0f : -1.0f; }
        return;
    }
    /* SN_STYLE_CRYSTAL */
    int best = 0;
    float bd = -2.0f;
    for (int i = 0; i < 26; ++i) {
        const float d = *nx * SN_CRYSTAL_DIRS[i][0] + *ny * SN_CRYSTAL_DIRS[i][1] + *nz * SN_CRYSTAL_DIRS[i][2];
        if (d > bd) { bd = d; best = i; }
    }
    *nx = SN_CRYSTAL_DIRS[best][0];
    *ny = SN_CRYSTAL_DIRS[best][1];
    *nz = SN_CRYSTAL_DIRS[best][2];
}

/** @brief Apply the style to one dual VERTEX (position + normal): quantize the
 *         normal; STRICT additionally snaps the dominant-axis coordinate to
 *         the nearest cell-boundary plane (integer world coord), giving flat
 *         axis-aligned faces. */
static inline void sn_style_vertex(int style, float* vx, float* vy, float* vz,
                                   float* nx, float* ny, float* nz) {
    if (style == SN_STYLE_SMOOTH) return;
    sn_quantize_normal(style, nx, ny, nz);
    if (style == SN_STYLE_STRICT) {
        if (fabsf(*nx) > 0.5f)      *vx = roundf(*vx);
        else if (fabsf(*ny) > 0.5f) *vy = roundf(*vy);
        else                        *vz = roundf(*vz);
    }
}

/** @brief Per-quad FLAT normal for STRICT/CRYSTAL (baked into every emitted
 *         vertex copy in pass 3): face normal from the quad's diagonals
 *         (winding-independent), oriented outward along the primal edge axis
 *         (solid first sample -> +axis), then quantized per style. Pure
 *         function of the corner positions (world-sample-derived) -> bitwise
 *         identical across chunk borders. */
static inline void sn_style_quad_normal(int style, const float p[4][3],
                                        float ex, float ey, float ez, bool solid_first,
                                        float* nx, float* ny, float* nz) {
    const float d1x = p[2][0] - p[0][0], d1y = p[2][1] - p[0][1], d1z = p[2][2] - p[0][2];
    const float d2x = p[3][0] - p[1][0], d2y = p[3][1] - p[1][1], d2z = p[3][2] - p[1][2];
    float fx = d1y * d2z - d1z * d2y;
    float fy = d1z * d2x - d1x * d2z;
    float fz = d1x * d2y - d1y * d2x;
    const float l = sqrtf(fx * fx + fy * fy + fz * fz);
    if (l < 1e-12f) { fx = ex; fy = ey; fz = ez; }   /* degenerate quad: edge axis */
    else { fx /= l; fy /= l; fz /= l; }
    const float s = solid_first ? 1.0f : -1.0f;
    if ((fx * ex + fy * ey + fz * ez) * s < 0.0f) { fx = -fx; fy = -fy; fz = -fz; }
    *nx = fx; *ny = fy; *nz = fz;
    sn_quantize_normal(style, nx, ny, nz);
}

/** @brief Reusable extraction scratch (per thread). */
typedef struct {
    uint32_t  n;            ///< chunk edge this scratch was sized for
    float*    sdf;           ///< (n+4)^3 halo samples
    uint8_t*  mat;           ///< (n+4)^3 halo materials
    int32_t*  vmap;          ///< (n+3)^3 dual-cell -> vertex index (-1 = none)
    /* tunables (host-driven, e.g. toolbar sliders; defaults = classic snets) */
    float     iso;           ///< iso level: solid = sdf < iso (default 0.0)
    float     h;             ///< normal gradient central-difference step (default 0.5)
    int       proj;          ///< Newton/gradient-projection refinement steps applied to the
                             ///< crossing-average vertex (0..2; default 0 = plain average, bitwise)
    int       style;         ///< geometry style SN_STYLE_* (default SMOOTH = bitwise classic)
    float     tex_blend;     ///< texture-border blend radius in cells (0 = hard
                             ///< border; the BLEND width slider in texture.scm)
} SNetsCtx;

static inline bool snets_ctx_init(SNetsCtx* restrict c, uint32_t n) {
    memset(c, 0, sizeof(*c));
    c->n = n;
    c->iso = 0.0f;
    c->h = 0.5f;
    c->proj = 0;
    c->style = SN_STYLE_SMOOTH;
    c->tex_blend = 0.0f;
    const uint32_t g = n + 4;
    c->sdf  = malloc((size_t)g * g * g * sizeof(float));
    c->mat  = malloc((size_t)g * g * g);
    c->vmap = malloc((size_t)(n + 3) * (n + 3) * (n + 3) * sizeof(int32_t));
    return c->sdf && c->mat && c->vmap;
}

static inline void snets_ctx_free(SNetsCtx* restrict c) {
    free(c->sdf);
    free(c->mat);
    free(c->vmap);
    memset(c, 0, sizeof(*c));
}

/* --- local helpers ------------------------------------------------------------ */

/** @brief Local sample-grid index. Sample li sits at world cell c0 - 2 + li. */
static inline uint32_t sn_grid_index(uint32_t n, int32_t lx, int32_t ly, int32_t lz) {
    const uint32_t g = n + 4;
    return (uint32_t)lx + g * ((uint32_t)lz + g * (uint32_t)ly);
}

/** @brief Texture blend data for the dual cell at local sample (dx,dy,dz),
 *  relative to the quad's material @p own: over the SURFACE cells of the
 *  (2R+1)^3 neighbourhood (R = ceil(radius), clamped to the halo grid) — a
 *  solid cell counts only if one of its 6 neighbours is empty, so buried
 *  material changes (e.g. the terrain under a 1-cell FILL layer) do NOT
 *  bleed into the weight — only real surface borders do. @p nmat_out gets
 *  the dominant such material != own and the return value is its fraction of
 *  the counted cells. Renderers mix slot(own) with slot(nmat) by the returned
 *  weight, so the border between ANY two texture slots smooths — not just
 *  1/2. radius <= 0 means no blending (weight 0, nmat = own — a hard border).
 *  Shared by both extractors (dcon's halo grid uses the same sn_grid_index
 *  layout). */
static inline float sn_tex_blend(const uint8_t* restrict mat, const float* restrict sdf,
                                 uint32_t n, float iso,
                                 int32_t dx, int32_t dy, int32_t dz, uint32_t own,
                                 float radius, uint32_t* restrict nmat_out) {
    *nmat_out = own;
    if (radius <= 0.0f) return 0.0f;   /* hard border */
    const uint32_t g = n + 4;
    const int32_t r = (int32_t)ceilf(radius);
    const int32_t x0 = dx - r < 0 ? 0 : dx - r;
    const int32_t y0 = dy - r < 0 ? 0 : dy - r;
    const int32_t z0 = dz - r < 0 ? 0 : dz - r;
    const int32_t x1 = dx + r > (int32_t)g - 1 ? (int32_t)g - 1 : dx + r;
    const int32_t y1 = dy + r > (int32_t)g - 1 ? (int32_t)g - 1 : dy + r;
    const int32_t z1 = dz + r > (int32_t)g - 1 ? (int32_t)g - 1 : dz + r;
    uint8_t cnt[256] = { 0 };   /* surface-cell count per material (<= 125 cells fit) */
    uint32_t solid = 0;
    for (int32_t z = z0; z <= z1; ++z)
        for (int32_t y = y0; y <= y1; ++y)
            for (int32_t x = x0; x <= x1; ++x) {
                const uint32_t i = sn_grid_index(n, x, y, z);
                if (sdf[i] >= iso) continue;   /* empty: not counted */
                /* surface cell only: at least one 6-neighbour is empty */
                const int32_t xa = x > 0 ? x - 1 : 0,   xb = x < (int32_t)g - 1 ? x + 1 : (int32_t)g - 1;
                const int32_t ya = y > 0 ? y - 1 : 0,   yb = y < (int32_t)g - 1 ? y + 1 : (int32_t)g - 1;
                const int32_t za = z > 0 ? z - 1 : 0,   zb = z < (int32_t)g - 1 ? z + 1 : (int32_t)g - 1;
                if (sdf[sn_grid_index(n, xa, y, z)] >= iso ||
                    sdf[sn_grid_index(n, xb, y, z)] >= iso ||
                    sdf[sn_grid_index(n, x, ya, z)] >= iso ||
                    sdf[sn_grid_index(n, x, yb, z)] >= iso ||
                    sdf[sn_grid_index(n, x, y, za)] >= iso ||
                    sdf[sn_grid_index(n, x, y, zb)] >= iso) {
                    ++solid;
                    ++cnt[mat[i]];
                }
            }
    if (!solid) return 0.0f;
    /* dominant surface material != own */
    uint32_t other = own;
    int best = 0;
    for (int m = 0; m < 256; ++m)
        if (m != (int)own && cnt[m] > best) { best = cnt[m]; other = (uint32_t)m; }
    *nmat_out = other;
    return best > 0 ? (float)best / (float)solid : 0.0f;
}

/** @brief Trilinear sample of the local halo grid at LOCAL float coordinates
 *         (grid units: sample li is at li; clamp at the grid edge — never
 *         reached for owned-edge vertices by construction). */
static inline float sn_grid_sample(const SNetsCtx* restrict c, float gx, float gy, float gz) {
    const uint32_t n = c->n;
    const uint32_t gmax = n + 3;
    gx = fminf(fmaxf(gx, 0.0f), (float)gmax - 0.001f);
    gy = fminf(fmaxf(gy, 0.0f), (float)gmax - 0.001f);
    gz = fminf(fmaxf(gz, 0.0f), (float)gmax - 0.001f);
    const int32_t x0 = (int32_t)gx, y0 = (int32_t)gy, z0 = (int32_t)gz;
    const float tx = gx - (float)x0, ty = gy - (float)y0, tz = gz - (float)z0;
    const float c000 = c->sdf[sn_grid_index(n, x0,         y0,         z0        )];
    const float c100 = c->sdf[sn_grid_index(n, x0 + 1,     y0,         z0        )];
    const float c010 = c->sdf[sn_grid_index(n, x0,         y0 + 1,     z0        )];
    const float c110 = c->sdf[sn_grid_index(n, x0 + 1,     y0 + 1,     z0        )];
    const float c001 = c->sdf[sn_grid_index(n, x0,         y0,         z0 + 1    )];
    const float c101 = c->sdf[sn_grid_index(n, x0 + 1,     y0,         z0 + 1    )];
    const float c011 = c->sdf[sn_grid_index(n, x0,         y0 + 1,     z0 + 1    )];
    const float c111 = c->sdf[sn_grid_index(n, x0 + 1,     y0 + 1,     z0 + 1    )];
    const float cx00 = c000 + (c100 - c000) * tx;
    const float cx10 = c010 + (c110 - c010) * tx;
    const float cx01 = c001 + (c101 - c001) * tx;
    const float cx11 = c011 + (c111 - c011) * tx;
    const float cxy0 = cx00 + (cx10 - cx00) * ty;
    const float cxy1 = cx01 + (cx11 - cx01) * ty;
    return cxy0 + (cxy1 - cxy0) * tz;
}

/** @brief One trilinear corner cell of a world-space sample: from the halo
 *         copy when the local index is fully inside it, otherwise from the
 *         authoritative field via the world cell — chunk-independent for any
 *         gradient step h. */
static inline float sn_halo_cell(const SField* restrict f, const SNetsCtx* restrict c,
                                 int32_t lx, int32_t ly, int32_t lz,
                                 int32_t wx, int32_t wy, int32_t wz) {
    const int32_t lmax = (int32_t)c->n + 2;   /* lx+1 must stay < n+4 */
    if (lx >= 0 && lx <= lmax && ly >= 0 && ly <= lmax && lz >= 0 && lz <= lmax)
        return c->sdf[sn_grid_index(c->n, lx, ly, lz)];
    return sfield_get_sdf(f, wx, wy, wz);
}

/** @brief Trilinear sample at a WORLD point, chunk-independent (world-exact
 *         integer cell + fraction; out-of-halo cells read the field). Used
 *         for gradient normals so they match bitwise across chunk borders. */
static inline float sn_sample_world(const SField* restrict f, const SNetsCtx* restrict c, const SFCoord c0,
                                    float wx, float wy, float wz) {
    const float ux = wx - 0.5f, uy = wy - 0.5f, uz = wz - 0.5f;
    const int32_t x0 = (int32_t)floorf(ux), y0 = (int32_t)floorf(uy), z0 = (int32_t)floorf(uz);
    const float tx = ux - (float)x0, ty = uy - (float)y0, tz = uz - (float)z0;
    const int32_t lx0 = x0 - (c0.x - 2), ly0 = y0 - (c0.y - 2), lz0 = z0 - (c0.z - 2);
    const float c000 = sn_halo_cell(f, c, lx0,     ly0,     lz0,     x0,     y0,     z0    );
    const float c100 = sn_halo_cell(f, c, lx0 + 1, ly0,     lz0,     x0 + 1, y0,     z0    );
    const float c010 = sn_halo_cell(f, c, lx0,     ly0 + 1, lz0,     x0,     y0 + 1, z0    );
    const float c110 = sn_halo_cell(f, c, lx0 + 1, ly0 + 1, lz0,     x0 + 1, y0 + 1, z0    );
    const float c001 = sn_halo_cell(f, c, lx0,     ly0,     lz0 + 1, x0,     y0,     z0 + 1);
    const float c101 = sn_halo_cell(f, c, lx0 + 1, ly0,     lz0 + 1, x0 + 1, y0,     z0 + 1);
    const float c011 = sn_halo_cell(f, c, lx0,     ly0 + 1, lz0 + 1, x0,     y0 + 1, z0 + 1);
    const float c111 = sn_halo_cell(f, c, lx0 + 1, ly0 + 1, lz0 + 1, x0 + 1, y0 + 1, z0 + 1);
    const float cx00 = c000 + (c100 - c000) * tx;
    const float cx10 = c010 + (c110 - c010) * tx;
    const float cx01 = c001 + (c101 - c001) * tx;
    const float cx11 = c011 + (c111 - c011) * tx;
    const float cxy0 = cx00 + (cx10 - cx00) * ty;
    const float cxy1 = cx01 + (cx11 - cx01) * ty;
    return cxy0 + (cxy1 - cxy0) * tz;
}

/**
 * @brief Extract one chunk's mesh.
 *
 * @param f        the authoritative volume
 * @param ci       chunk index (f->chunks order; stable)
 * @param ctx      reusable scratch (sized for f->chunk)
 * @param mesh     output mesh (kept by the host per chunk index)
 * @return         true when the mesh changed (vertices added/removed).
 */
static bool snets_extract(SField* restrict f, uint32_t ci,
                          SNetsCtx* restrict ctx, SNMesh* restrict mesh) {
    const uint32_t prev_count = mesh->vert_count;
    { LOOM_ZONE("snets:extract");
    const uint32_t n = f->chunk;
    const float iso = ctx->iso;   /* solid = sdf < iso (tunable, default 0) */
    const SFCoord c0 = f->ccoord[ci];
    SFieldChunk* ch = &f->chunks[ci];
    const uint32_t g = n + 4;

    /* --- pass 1: halo copy (own cells direct, halo cells through the map).
     * Skip fully-uniform chunks (all solid / all empty) outright. */
    bool has_neg = false, has_pos = false;
    {
        LOOM_ZONE("snets:halo");
        for (int32_t lz = 0; lz < (int32_t)g; ++lz)
            for (int32_t ly = 0; ly < (int32_t)g; ++ly) {
                const int32_t wz = c0.z - 2 + lz;
                const int32_t wy = c0.y - 2 + ly;
                float* restrict row = ctx->sdf + sn_grid_index(n, 0, ly, lz);
                uint8_t* restrict mrow = ctx->mat + sn_grid_index(n, 0, ly, lz);
                /* interior x-run: direct chunk reads */
                const int32_t wx0 = c0.x - 2;
                for (int32_t lx = 0; lx < (int32_t)g; ++lx) {
                    const int32_t wx = wx0 + lx;
                    if (wx >= c0.x && wx < c0.x + (int32_t)n &&
                        wy >= c0.y && wy < c0.y + (int32_t)n &&
                        wz >= c0.z && wz < c0.z + (int32_t)n) {
                        const uint32_t li =
                            sfield_local_index(f, wx - c0.x, wy - c0.y, wz - c0.z);
                        row[lx] = ch->sdf[li];
                        mrow[lx] = ch->mat[li];
                    } else {
                        row[lx] = sfield_get_sdf(f, wx, wy, wz);
                        mrow[lx] = sfield_get_mat(f, wx, wy, wz);
                    }
                    if (row[lx] < iso) has_neg = true; else has_pos = true;
                }
            }
        LOOM_ZONE_END();
    }

    mesh->vert_count = 0;
    mesh->tri_count = 0;
    mesh->empty = !(has_neg && has_pos);
    if (!mesh->empty) {
        /* --- pass 2: dual vertices for the dual cells owned-edge quads can
         * touch: d in [1, n+1]^3 (samples d..d+1). Position = average of the
         * block's edge zero-crossings; normal = negated central-difference
         * gradient of the trilinear field at the vertex. Both are pure
         * functions of world samples -> identical on both sides of a border. */
        { LOOM_ZONE("snets:vertices");
        memset(ctx->vmap, 0xFF, (size_t)(n + 3) * (n + 3) * (n + 3) * sizeof(int32_t));
        for (int32_t dz = 1; dz <= (int32_t)n + 1; ++dz)
            for (int32_t dy = 1; dy <= (int32_t)n + 1; ++dy)
                for (int32_t dx = 1; dx <= (int32_t)n + 1; ++dx) {
                    /* world position of sample (dx,dy,dz): cell + 0.5 */
                    const float s000 = ctx->sdf[sn_grid_index(n, dx, dy, dz)];
                    const float s100 = ctx->sdf[sn_grid_index(n, dx + 1, dy,     dz    )];
                    const float s010 = ctx->sdf[sn_grid_index(n, dx,     dy + 1, dz    )];
                    const float s110 = ctx->sdf[sn_grid_index(n, dx + 1, dy + 1, dz    )];
                    const float s001 = ctx->sdf[sn_grid_index(n, dx,     dy,     dz + 1)];
                    const float s101 = ctx->sdf[sn_grid_index(n, dx + 1, dy,     dz + 1)];
                    const float s011 = ctx->sdf[sn_grid_index(n, dx,     dy + 1, dz + 1)];
                    const float s111 = ctx->sdf[sn_grid_index(n, dx + 1, dy + 1, dz + 1)];
                    const bool neg = s000 < iso || s100 < iso || s010 < iso || s110 < iso ||
                                    s001 < iso || s101 < iso || s011 < iso || s111 < iso;
                    const bool pos = s000 >= iso || s100 >= iso || s010 >= iso || s110 >= iso ||
                                     s001 >= iso || s101 >= iso || s011 >= iso || s111 >= iso;
                    if (!(neg && pos)) continue;

                    /* average of the edge crossings inside this block.
                     * base = world position of sample (dx,dy,dz); the 8
                     * corners are the samples (bit0=+x, bit1=+y, bit2=+z),
                     * the 12 edges are the unit cube's. */
                    const float bx = (float)(c0.x - 2 + dx) + 0.5f;
                    const float by = (float)(c0.y - 2 + dy) + 0.5f;
                    const float bz = (float)(c0.z - 2 + dz) + 0.5f;
                    const float s8[8] = { s000, s100, s010, s110, s001, s101, s011, s111 };
                    static const int32_t SN_EDGES[12][2] = {
                        {0,1},{0,2},{0,4},{1,3},{1,5},{2,3},{2,6},{3,7},{4,5},{4,6},{5,7},{6,7},
                    };
                    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
                    uint32_t crossings = 0;
                    for (int e = 0; e < 12; ++e) {
                        const float sa = s8[SN_EDGES[e][0]];
                        const float sb = s8[SN_EDGES[e][1]];
                        if ((sa < iso) == (sb < iso)) continue;
                        const float t = (sa - iso) / (sa - sb);   /* iso cancels in the denominator */
                        const int32_t oa = SN_EDGES[e][0];
                        const int32_t ob = SN_EDGES[e][1];
                        const float cx = (float)(oa & 1), cy = (float)((oa >> 1) & 1), cz = (float)((oa >> 2) & 1);
                        const float ex = (float)(ob & 1) - cx;
                        const float ey = (float)((ob >> 1) & 1) - cy;
                        const float ez = (float)((ob >> 2) & 1) - cz;
                        vx += bx + cx + t * ex;
                        vy += by + cy + t * ey;
                        vz += bz + cz + t * ez;
                        ++crossings;
                    }
                    if (!crossings) continue;
                    vx /= (float)crossings;
                    vy /= (float)crossings;
                    vz /= (float)crossings;

                    /* optional Newton/gradient-projection refinement
                     * (ctx->proj steps): pull the crossing-average vertex
                     * onto the true iso-surface of the trilinear field with
                     *   x <- x - f(x) * grad f(x) / |grad f(x)|^2
                     * sampled WORLD-exact (sn_sample_world), so border
                     * vertices stay bitwise identical across chunks for any
                     * proj. proj = 0 skips the loop entirely (bitwise the
                     * classic snets average). */
                    {
                        const int proj = ctx->proj;
                        const float ph = ctx->h;
                        for (int it = 0; it < proj; ++it) {
                            const float f0 = sn_sample_world(f, ctx, c0, vx, vy, vz);
                            const float qx = sn_sample_world(f, ctx, c0, vx + ph, vy, vz) - sn_sample_world(f, ctx, c0, vx - ph, vy, vz);
                            const float qy = sn_sample_world(f, ctx, c0, vx, vy + ph, vz) - sn_sample_world(f, ctx, c0, vx, vy - ph, vz);
                            const float qz = sn_sample_world(f, ctx, c0, vx, vy, vz + ph) - sn_sample_world(f, ctx, c0, vx, vy, vz - ph);
                            const float gl2 = qx * qx + qy * qy + qz * qz;
                            if (gl2 < 1e-12f) break;   /* degenerate gradient: stop */
                            const float s = f0 / gl2;
                            vx -= s * qx;
                            vy -= s * qy;
                            vz -= s * qz;
                        }
                    }

                    /* gradient normal at the vertex, sampled in WORLD-exact
                     * coordinates (cells outside the halo fall back to the
                     * authoritative field) so border normals stay bitwise
                     * identical across chunks for any gradient step h */
                    const float h = ctx->h;   /* tunable gradient step (default 0.5) */
                    float gx = sn_sample_world(f, ctx, c0, vx + h, vy, vz) - sn_sample_world(f, ctx, c0, vx - h, vy, vz);
                    float gy = sn_sample_world(f, ctx, c0, vx, vy + h, vz) - sn_sample_world(f, ctx, c0, vx, vy - h, vz);
                    float gz = sn_sample_world(f, ctx, c0, vx, vy, vz + h) - sn_sample_world(f, ctx, c0, vx, vy, vz - h);
                    const float gl = sqrtf(gx * gx + gy * gy + gz * gz);
                    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
                    /* SDF grows away from solid -> +grad is the outward normal */
                    if (gl > 1e-6f) { nx = gx / gl; ny = gy / gl; nz = gz / gl; }

                    /* STYLE (ctx->style): SMOOTH = bitwise classic; STRICT =
                     * dominant-axis normal + position snapped to the nearest
                     * cell-boundary plane; CRYSTAL = normal snapped to the
                     * nearest crystal direction. Pure functions of world
                     * samples -> border vertices stay bitwise identical. */
                    sn_style_vertex(ctx->style, &vx, &vy, &vz, &nx, &ny, &nz);

                    if (mesh->vert_count == mesh->vert_cap) {
                        mesh->vert_cap = mesh->vert_cap ? mesh->vert_cap * 2 : 4096;
                        mesh->v = realloc(mesh->v, (size_t)mesh->vert_cap * sizeof(SNVertex));
                    }
                    SNVertex* sv = &mesh->v[mesh->vert_count];
                    sv->px = vx; sv->py = vy; sv->pz = vz;
                    sv->nx = nx; sv->ny = ny; sv->nz = nz;
                    sv->mat = 0;   /* set per quad below (non-indexed soup) */
                    /* tw/nmat are computed per quad corner in pass 3,
                     * relative to the quad's material (they differ per quad) */
                    sv->tw = 0.0f; sv->nmat = 0; sv->_pad = 0;
                    ctx->vmap[(size_t)(dx) + (n + 3) * ((size_t)dz + (n + 3) * (size_t)dy)] =
                        (int32_t)mesh->vert_count;
                    ++mesh->vert_count;
                }
        LOOM_ZONE_END(); }

        /* The dual vertices above were only a lookup scratch for the quads:
         * the emitted triangle soup is self-contained (each triangle vertex
         * is a full copy carrying its quad's material). Strip the dual
         * prefix so the mesh is exactly 6 vertices per quad. */
        const uint32_t dual_count = mesh->vert_count;

        /* --- pass 3: quads over the OWNED primal edges (first sample cell
         * own; local sample index li in [2, n+1] per axis).
         *
         * For an edge along axis A at first sample E, the quad joins the 4
         * dual cells around that edge: with perpendicular axes (p1, p2)
         * chosen so p1 x p2 = +A,
         *   A-quad corners: A = E - p1 - p2, B = E - p2, C = E, D = E - p1
         * (verified: B-A = +p1, C-B = +p2, cross = +A).
         * Winding: E's sample solid -> ABCD (faces +A); E's sample empty
         * -> ADCB (faces -A). Either way front faces point out of the solid,
         * identically on both sides of any chunk border. */
        { LOOM_ZONE("snets:quads");
        for (int32_t axis = 0; axis < 3; ++axis) {
            /* edge direction + perpendicular pair (p1 x p2 = +axis):
             * p1 = axis (A+1)%3, p2 = axis (A+2)%3  (x: y,z  y: z,x  z: x,y) */
            const int32_t ex = axis == 0, ey = axis == 1, ez = axis == 2;
            const int32_t p1x = (axis + 1) % 3 == 0, p1y = (axis + 1) % 3 == 1, p1z = (axis + 1) % 3 == 2;
            const int32_t p2x = (axis + 2) % 3 == 0, p2y = (axis + 2) % 3 == 1, p2z = (axis + 2) % 3 == 2;
            for (int32_t lz = 2; lz <= (int32_t)n + 1; ++lz)
                for (int32_t ly = 2; ly <= (int32_t)n + 1; ++ly)
                    for (int32_t lx = 2; lx <= (int32_t)n + 1; ++lx) {
                        const uint32_t ia = sn_grid_index(n, lx, ly, lz);
                        const uint32_t ib = sn_grid_index(n, lx + ex, ly + ey, lz + ez);
                        const float s0 = ctx->sdf[ia];
                        const float s1 = ctx->sdf[ib];
                        if ((s0 < iso) == (s1 < iso)) continue;
                        /* workspace-boundary cull: a straddling edge whose FAR
                         * sample cell lies outside [bmin, bmax) would emit the
                         * slab's vertical side face AT the grid edge — the
                         * "walls" visible on the camera-facing sides (the far
                         * sides have no owner chunk, so they never had any).
                         * The volume still spans the full grid; only the
                         * boundary face is not meshed. */
                        {
                            const int32_t fx = c0.x - 2 + lx + ex;
                            const int32_t fy = c0.y - 2 + ly + ey;
                            const int32_t fz = c0.z - 2 + lz + ez;
                            if (fx < f->bmin.x || fx >= f->bmax.x ||
                                fy < f->bmin.y || fy >= f->bmax.y ||
                                fz < f->bmin.z || fz >= f->bmax.z)
                                continue;
                        }

                        const int32_t qx[4] = { lx - p1x - p2x, lx - p2x, lx,             lx - p1x };
                        const int32_t qy[4] = { ly - p1y - p2y, ly - p2y, ly,             ly - p1y };
                        const int32_t qz[4] = { lz - p1z - p2z, lz - p2z, lz,             lz - p1z };
                        int32_t vid[4];
                        bool all = true;
                        for (int k = 0; k < 4; ++k) {
                            vid[k] = ctx->vmap[(size_t)qx[k] + (n + 3) * ((size_t)qz[k] + (n + 3) * (size_t)qy[k])];
                            if (vid[k] < 0) all = false;
                        }
                        if (!all) continue;   /* degenerate guard (cannot happen) */

                        /* material: the SOLID cell of the bracketing pair */
                        const uint32_t m = (s0 < iso) ? ctx->mat[ia] : ctx->mat[ib];

                        /* texture blend data per quad corner, relative to m:
                         * tw = fraction of solid neighbourhood cells carrying
                         * the dominant OTHER material nmat — smooths the border
                         * between any two texture slots when BLEND is on */
                        float ctw[4];
                        uint32_t cnmat[4];
                        for (int k = 0; k < 4; ++k)
                            ctw[k] = sn_tex_blend(ctx->mat, ctx->sdf, n, iso,
                                                  qx[k], qy[k], qz[k], m,
                                                  ctx->tex_blend, &cnmat[k]);

                        /* winding by the sign of the first sample */
                        const int32_t* o = s0 < iso
                            ? (const int32_t*)&(const int32_t[4]){ 0, 1, 2, 3 }
                            : (const int32_t*)&(const int32_t[4]){ 0, 3, 2, 1 };

                        /* STRICT/CRYSTAL: flat per-quad normal (quantized face
                         * normal of the 4 corners) baked into every emitted
                         * vertex copy — pure function of the corners, so
                         * border quads stay bitwise identical */
                        float qnx = 0.0f, qny = 0.0f, qnz = 1.0f;
                        if (ctx->style != SN_STYLE_SMOOTH) {
                            float p[4][3];
                            for (int k = 0; k < 4; ++k) {
                                p[k][0] = mesh->v[vid[k]].px;
                                p[k][1] = mesh->v[vid[k]].py;
                                p[k][2] = mesh->v[vid[k]].pz;
                            }
                            sn_style_quad_normal(ctx->style, p, (float)ex, (float)ey, (float)ez,
                                                 s0 < iso, &qnx, &qny, &qnz);
                        }

                        /* append 2 triangles (6 vertices), each carrying m */
                        static const int32_t TRI[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
                        for (int t = 0; t < 2; ++t)
                            for (int k = 0; k < 3; ++k) {
                                if (mesh->vert_count == mesh->vert_cap) {
                                    mesh->vert_cap *= 2;
                                    mesh->v = realloc(mesh->v, (size_t)mesh->vert_cap * sizeof(SNVertex));
                                }
                                const int c = o[TRI[t][k]];
                                SNVertex* sv = &mesh->v[mesh->vert_count++];
                                *sv = mesh->v[vid[c]];
                                sv->mat = m;
                                sv->nmat = cnmat[c];
                                sv->tw = ctw[c];
                                if (ctx->style != SN_STYLE_SMOOTH) {
                                    sv->nx = qnx; sv->ny = qny; sv->nz = qnz;
                                }
                            }
                        mesh->tri_count += 2;
                    }
        }
        LOOM_ZONE_END(); }

        if (mesh->vert_count > dual_count)
            memmove(mesh->v, mesh->v + dual_count,
                    (size_t)(mesh->vert_count - dual_count) * sizeof(SNVertex));
        mesh->vert_count -= dual_count;
    }

    ch->dirty = false;
    ++mesh->revision;
    LOOM_ZONE_END(); }
    return mesh->vert_count != prev_count;
}
