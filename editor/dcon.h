/**
 * @file editor/dcon.h
 * @brief CPU Dual Contouring with QEF — alternative iso-surface extractor,
 *        drop-in switchable with editor/snets.h (Naive Surface Nets).
 *
 * Same contract as snets_extract: one SNMesh per chunk, derived RENDER-ONLY
 * data over editor/sfield.h, same crack-free ownership rule (a chunk emits
 * exactly the primal edges whose FIRST sample cell it owns), same 2-cell
 * halo, same non-indexed SNVertex triangle soup — so the whole downstream
 * (GPU upload, software raster, picking, shaders, dirty scheduling) is
 * shared unchanged. The host picks the extractor per frame in
 * editor_remesh_dirty (editor/editor.h); switching marks every chunk dirty.
 *
 * ALGORITHM (dual contouring over per-cell SDF samples at cell centres):
 *
 *  - Same sampling/ownership skeleton as Surface Nets: SDF samples live at
 *    cell centres (cell (x,y,z) -> point (+0.5,+0.5,+0.5)); a "dual cell" is
 *    a 2x2x2 block of samples d..d+1 per axis; a "primal edge" is a pair of
 *    adjacent samples along one axis.
 *
 *  - DIFFERENCE — the dual vertex: instead of the average of the edge
 *    zero-crossings (snets), each straddling dual cell gets one vertex from
 *    a QEF (quadric error function): minimize
 *        E(x) = sum_i ( n_i . (x - p_i) )^2
 *    over the cell's edge crossings (p_i, with n_i the field gradient at
 *    p_i), i.e. solve (sum n n^T) x = sum n (n.p). The system is
 *    regularized toward the crossing centroid (Tikhonov: A + wI, w =
 *    lambda * crossings), solved by Gaussian elimination with partial
 *    pivoting; on a singular/ill-conditioned system the weight is raised
 *    and finally the centroid is used. The vertex is then CLAMPED into its
 *    dual cell (the standard DC spike guard), so sharp features (box edges,
 *    corners) are reproduced exactly where snets rounds them off.
 *
 *  - QUADS, WINDING, MATERIALS, OWNERSHIP: identical to snets — a straddling
 *    primal edge emits one quad joining the 4 dual vertices around it,
 *    winding flipped by the sign of the first sample (front faces point out
 *    of the solid), material = the solid cell of the bracketing pair. Border
 *    vertices are pure functions of the same world samples on both sides of
 *    a chunk border (the QEF solve is deterministic), so they are bitwise
 *    identical in both chunks: no cracks, no normal seams.
 *
 *  - NORMALS come from the SDF gradient at the (QEF) vertex (normalised
 *    central differences of the trilinearly interpolated field; +grad points
 *    out of the solid), never from triangle faces.
 *
 *  - Chunks whose halo is uniformly solid or uniformly empty produce no
 *    geometry at all (skip test in the copy pass).
 *
 * TUNABLES (host-driven, same meaning as SNetsCtx): iso (default 0) and h
 * (default 0.5) are shared with the NORM/ISO controls; lambda (QEF
 * regularization weight, default 0.01, 0 = raw QEF with centroid fallback),
 * clamp (default true) and wpow (per-edge sharpness weight exponent, default
 * 0 = uniform weights) are DC-specific. wpow > 0 weights each crossing row of
 * the QEF by w = |n.e|^wpow (edge alignment with its own gradient), which
 * is what makes DC reproduce sharp edges; wpow = 0 keeps every weight at 1,
 * bitwise the classic uniform QEF. style (SN_STYLE_*, default SMOOTH) quantizes
 * the QEF row normals / vertex normal (STRICT: dominant axis + vertex snapped
 * to cell-boundary planes; CRYSTAL: nearest of the 26 crystal directions +
 * flat per-quad facet normals) — see snets.h for the shared helpers.
 *
 * Header-only, single-translation-unit style like the rest of editor/.
 */
#pragma once

#include "snets.h"   /* SField + the shared per-chunk mesh format (SNVertex/SNMesh) */

#include <math.h>
#include <stdlib.h>
#include <string.h>

/** @brief Reusable extraction scratch (per thread). Same halo geometry as
 *         SNetsCtx plus the QEF tunables. */
typedef struct {
    uint32_t  n;            ///< chunk edge this scratch was sized for
    float*    sdf;           ///< (n+4)^3 halo samples
    uint8_t*  mat;           ///< (n+4)^3 halo materials
    int32_t*  vmap;          ///< (n+3)^3 dual-cell -> vertex index (-1 = none)
    /* tunables (host-driven; defaults = classic DC) */
    float     iso;           ///< iso level: solid = sdf < iso (default 0.0)
    float     h;             ///< gradient central-difference step (default 0.5)
    float     lambda;        ///< QEF Tikhonov weight relative to the (weighted) crossing count (default 0.01; 0 = raw)
    bool      clamp;         ///< clamp the QEF vertex into its dual cell (default true)
    float     wpow;          ///< per-edge sharpness exponent: each QEF crossing row is weighted
                             ///< w = |n.e|^wpow (edge/gradient alignment; default 0 = uniform 1)
    int       style;         ///< geometry style SN_STYLE_* (default SMOOTH = bitwise classic; shared helpers in snets.h)
    float     tex_blend;     ///< texture-border blend radius in cells (0 = hard border; same as SNetsCtx)
} DConCtx;

static inline bool dcon_ctx_init(DConCtx* restrict c, uint32_t n) {
    memset(c, 0, sizeof(*c));
    c->n = n;
    c->iso = 0.0f;
    c->h = 0.5f;
    c->lambda = 0.01f;
    c->clamp = true;
    c->wpow = 0.0f;
    c->style = SN_STYLE_SMOOTH;
    const uint32_t g = n + 4;
    c->sdf  = malloc((size_t)g * g * g * sizeof(float));
    c->mat  = malloc((size_t)g * g * g);
    c->vmap = malloc((size_t)(n + 3) * (n + 3) * (n + 3) * sizeof(int32_t));
    return c->sdf && c->mat && c->vmap;
}

static inline void dcon_ctx_free(DConCtx* restrict c) {
    free(c->sdf);
    free(c->mat);
    free(c->vmap);
    memset(c, 0, sizeof(*c));
}

/* --- local helpers ------------------------------------------------------------ */

/** @brief Local sample-grid index. Sample li sits at world cell c0 - 2 + li. */
static inline uint32_t dc_grid_index(uint32_t n, int32_t lx, int32_t ly, int32_t lz) {
    const uint32_t g = n + 4;
    return (uint32_t)lx + g * ((uint32_t)lz + g * (uint32_t)ly);
}

/** @brief One trilinear corner cell: from the halo copy when the local index
 *         is fully inside it, otherwise from the authoritative field via the
 *         world cell — so the result is chunk-independent (bitwise identical
 *         for the same world point in any chunk) for ANY gradient step h,
 *         even past the 2-cell halo. */
static inline float dc_halo_cell(const SField* restrict f, const DConCtx* restrict c,
                                 int32_t lx, int32_t ly, int32_t lz,
                                 int32_t wx, int32_t wy, int32_t wz) {
    const int32_t lmax = (int32_t)c->n + 2;   /* lx+1 must stay < n+4 */
    if (lx >= 0 && lx <= lmax && ly >= 0 && ly <= lmax && lz >= 0 && lz <= lmax)
        return c->sdf[dc_grid_index(c->n, lx, ly, lz)];
    return sfield_get_sdf(f, wx, wy, wz);
}

/** @brief Trilinear sample at a WORLD point. The cell and fraction are derived
 *         from the world coordinates with integer-exact arithmetic (sample li
 *         sits at world cell c0-2+li, centre +0.5), and cells outside the halo
 *         fall back to the authoritative field — so the result is BITWISE
 *         identical for the same world point no matter which chunk's scratch
 *         grid evaluates it. That is the property that keeps QEF border
 *         vertices (and therefore the whole mesh) crack-free for any h.
 *         (A chunk-local float coordinate loses the fraction's low bits to
 *         rounding at |coord| ~ chunk edge, which shifts QEF vertices by
 *         ~1e-5 and opens quantised cracks; clamping at the halo edge instead
 *         reads different world cells per chunk and cracks at h > 1.) */
static inline float dc_sample_world(const SField* restrict f, const DConCtx* restrict c, const SFCoord c0,
                                    float wx, float wy, float wz) {
    const float ux = wx - 0.5f, uy = wy - 0.5f, uz = wz - 0.5f;
    const int32_t x0 = (int32_t)floorf(ux), y0 = (int32_t)floorf(uy), z0 = (int32_t)floorf(uz);
    const float tx = ux - (float)x0, ty = uy - (float)y0, tz = uz - (float)z0;
    const int32_t lx0 = x0 - (c0.x - 2), ly0 = y0 - (c0.y - 2), lz0 = z0 - (c0.z - 2);
    const float c000 = dc_halo_cell(f, c, lx0,     ly0,     lz0,     x0,     y0,     z0    );
    const float c100 = dc_halo_cell(f, c, lx0 + 1, ly0,     lz0,     x0 + 1, y0,     z0    );
    const float c010 = dc_halo_cell(f, c, lx0,     ly0 + 1, lz0,     x0,     y0 + 1, z0    );
    const float c110 = dc_halo_cell(f, c, lx0 + 1, ly0 + 1, lz0,     x0 + 1, y0 + 1, z0    );
    const float c001 = dc_halo_cell(f, c, lx0,     ly0,     lz0 + 1, x0,     y0,     z0 + 1);
    const float c101 = dc_halo_cell(f, c, lx0 + 1, ly0,     lz0 + 1, x0 + 1, y0,     z0 + 1);
    const float c011 = dc_halo_cell(f, c, lx0,     ly0 + 1, lz0 + 1, x0,     y0 + 1, z0 + 1);
    const float c111 = dc_halo_cell(f, c, lx0 + 1, ly0 + 1, lz0 + 1, x0 + 1, y0 + 1, z0 + 1);
    const float cx00 = c000 + (c100 - c000) * tx;
    const float cx10 = c010 + (c110 - c010) * tx;
    const float cx01 = c001 + (c101 - c001) * tx;
    const float cx11 = c011 + (c111 - c011) * tx;
    const float cxy0 = cx00 + (cx10 - cx00) * ty;
    const float cxy1 = cx01 + (cx11 - cx01) * ty;
    return cxy0 + (cxy1 - cxy0) * tz;
}

/** @brief Outward normal at a WORLD point: normalised central-difference
 *         gradient of the trilinear field (step h in world units).
 *         Bitwise chunk-independent (see dc_sample_world).
 *         Returns false when the gradient is degenerate. */
static inline bool dc_gradient(const SField* restrict f, const DConCtx* restrict c, const SFCoord c0,
                               float wx, float wy, float wz,
                               float* restrict nx, float* restrict ny, float* restrict nz) {
    const float h = c->h;
    const float gx = dc_sample_world(f, c, c0, wx + h, wy, wz) - dc_sample_world(f, c, c0, wx - h, wy, wz);
    const float gy = dc_sample_world(f, c, c0, wx, wy + h, wz) - dc_sample_world(f, c, c0, wx, wy - h, wz);
    const float gz = dc_sample_world(f, c, c0, wx, wy, wz + h) - dc_sample_world(f, c, c0, wx, wy, wz - h);
    const float l = sqrtf(gx * gx + gy * gy + gz * gz);
    if (l < 1e-6f) return false;
    *nx = gx / l; *ny = gy / l; *nz = gz / l;
    return true;
}

/** @brief Solve the 3x3 system A x = b by Gaussian elimination with partial
 *         pivoting. @return false when (numerically) singular. */
static inline bool dc_solve3(const float A[3][3], const float b[3], float x[3]) {
    float m[3][4];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) m[r][c] = A[r][c];
        m[r][3] = b[r];
    }
    for (int col = 0; col < 3; ++col) {
        int piv = col;
        for (int r = col + 1; r < 3; ++r)
            if (fabsf(m[r][col]) > fabsf(m[piv][col])) piv = r;
        if (fabsf(m[piv][col]) < 1e-12f) return false;
        if (piv != col)
            for (int c = col; c < 4; ++c) { const float t = m[col][c]; m[col][c] = m[piv][c]; m[piv][c] = t; }
        for (int r = col + 1; r < 3; ++r) {
            const float f = m[r][col] / m[col][col];
            for (int c = col; c < 4; ++c) m[r][c] -= f * m[col][c];
        }
    }
    for (int r = 2; r >= 0; --r) {
        float s = m[r][3];
        for (int c = r + 1; c < 3; ++c) s -= m[r][c] * x[c];
        x[r] = s / m[r][r];
    }
    return isfinite(x[0]) && isfinite(x[1]) && isfinite(x[2]);
}

/**
 * @brief Extract one chunk's mesh (dual contouring + QEF).
 *
 * @param f        the authoritative volume
 * @param ci       chunk index (f->chunks order; stable)
 * @param ctx      reusable scratch (sized for f->chunk)
 * @param mesh     output mesh (kept by the host per chunk index)
 * @return         true when the mesh changed (vertices added/removed).
 */
static bool dcon_extract(SField* restrict f, uint32_t ci,
                         DConCtx* restrict ctx, SNMesh* restrict mesh) {
    const uint32_t prev_count = mesh->vert_count;
    { LOOM_ZONE("dcon:extract");
    const uint32_t n = f->chunk;
    const float iso = ctx->iso;   /* solid = sdf < iso (tunable, default 0) */
    const SFCoord c0 = f->ccoord[ci];
    SFieldChunk* ch = &f->chunks[ci];
    const uint32_t g = n + 4;

    /* --- pass 1: halo copy (own cells direct, halo cells through the map).
     * Skip fully-uniform chunks (all solid / all empty) outright. */
    bool has_neg = false, has_pos = false;
    {
        LOOM_ZONE("dcon:halo");
        for (int32_t lz = 0; lz < (int32_t)g; ++lz)
            for (int32_t ly = 0; ly < (int32_t)g; ++ly) {
                const int32_t wz = c0.z - 2 + lz;
                const int32_t wy = c0.y - 2 + ly;
                float* restrict row = ctx->sdf + dc_grid_index(n, 0, ly, lz);
                uint8_t* restrict mrow = ctx->mat + dc_grid_index(n, 0, ly, lz);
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
        /* --- pass 2: one QEF dual vertex per straddling dual cell in
         * [1, n+1]^3 (the dual cells owned-edge quads can touch).
         * Position = QEF minimiser over the block's edge zero-crossings
         * (clamped into the block); normal = gradient at that point.
         * Both are pure functions of world samples -> identical on both
         * sides of a border. */
        { LOOM_ZONE("dcon:qef");
        memset(ctx->vmap, 0xFF, (size_t)(n + 3) * (n + 3) * (n + 3) * sizeof(int32_t));
        for (int32_t dz = 1; dz <= (int32_t)n + 1; ++dz)
            for (int32_t dy = 1; dy <= (int32_t)n + 1; ++dy)
                for (int32_t dx = 1; dx <= (int32_t)n + 1; ++dx) {
                    const float s000 = ctx->sdf[dc_grid_index(n, dx, dy, dz)];
                    const float s100 = ctx->sdf[dc_grid_index(n, dx + 1, dy,     dz    )];
                    const float s010 = ctx->sdf[dc_grid_index(n, dx,     dy + 1, dz    )];
                    const float s110 = ctx->sdf[dc_grid_index(n, dx + 1, dy + 1, dz    )];
                    const float s001 = ctx->sdf[dc_grid_index(n, dx,     dy,     dz + 1)];
                    const float s101 = ctx->sdf[dc_grid_index(n, dx + 1, dy,     dz + 1)];
                    const float s011 = ctx->sdf[dc_grid_index(n, dx,     dy + 1, dz + 1)];
                    const float s111 = ctx->sdf[dc_grid_index(n, dx + 1, dy + 1, dz + 1)];
                    const bool neg = s000 < iso || s100 < iso || s010 < iso || s110 < iso ||
                                    s001 < iso || s101 < iso || s011 < iso || s111 < iso;
                    const bool pos = s000 >= iso || s100 >= iso || s010 >= iso || s110 >= iso ||
                                    s001 >= iso || s101 >= iso || s011 >= iso || s111 >= iso;
                    if (!(neg && pos)) continue;

                    /* world position of sample (dx,dy,dz); the 8 corners are
                     * the samples (bit0=+x, bit1=+y, bit2=+z), the 12 edges
                     * are the unit cube's. */
                    const float bx = (float)(c0.x - 2 + dx) + 0.5f;
                    const float by = (float)(c0.y - 2 + dy) + 0.5f;
                    const float bz = (float)(c0.z - 2 + dz) + 0.5f;
                    const float s8[8] = { s000, s100, s010, s110, s001, s101, s011, s111 };
                    static const int32_t DC_EDGES[12][2] = {
                        {0,1},{0,2},{0,4},{1,3},{1,5},{2,3},{2,6},{3,7},{4,5},{4,6},{5,7},{6,7},
                    };

                    /* QEF accumulation: A = sum w_e n n^T, b = sum w_e n (n.p),
                     * centroid c = weighted mean(p) as the regularization
                     * anchor. Each crossing row is weighted by
                     * w_e = |n.e|^wpow (ctx->wpow): the edge's alignment with
                     * its own gradient — the classic sharp-feature weighting
                     * that makes DC reproduce edges/corners. wpow = 0 leaves
                     * every w_e at exactly 1.0f, bitwise the classic uniform
                     * QEF. n is sampled world-exact (dc_gradient), so the
                     * weights — and hence border vertices — stay bitwise
                     * identical across chunks for any wpow. */
                    const float wpow = ctx->wpow;
                    float A[3][3] = { {0,0,0},{0,0,0},{0,0,0} };
                    float b[3] = { 0, 0, 0 };
                    float cx = 0.0f, cy = 0.0f, cz = 0.0f;
                    float wsum = 0.0f;
                    uint32_t crossings = 0;
                    for (int e = 0; e < 12; ++e) {
                        const float sa = s8[DC_EDGES[e][0]];
                        const float sb = s8[DC_EDGES[e][1]];
                        if ((sa < iso) == (sb < iso)) continue;
                        const float t = (sa - iso) / (sa - sb);
                        const int32_t oa = DC_EDGES[e][0];
                        const int32_t ob = DC_EDGES[e][1];
                        const float ax = (float)(oa & 1), ay = (float)((oa >> 1) & 1), az = (float)((oa >> 2) & 1);
                        const float ex = (float)(ob & 1) - ax;
                        const float ey = (float)((ob >> 1) & 1) - ay;
                        const float ez = (float)((ob >> 2) & 1) - az;
                        const float px = bx + ax + t * ex;
                        const float py = by + ay + t * ey;
                        const float pz = bz + az + t * ez;
                        /* field gradient at the crossing = the QEF normal;
                         * degenerate gradient falls back to the edge axis */
                        float nx, ny, nz;
                        if (!dc_gradient(f, ctx, c0, px, py, pz, &nx, &ny, &nz)) {
                            nx = ex; ny = ey; nz = ez;
                        }
                        /* STYLE: STRICT/CRYSTAL quantize the QEF row normal
                         * (dominant axis / nearest crystal direction), so the
                         * solve itself leans toward axis/crystal planes;
                         * SMOOTH is a bitwise no-op. World-exact gradient ->
                         * border vertices stay bitwise identical. */
                        sn_quantize_normal(ctx->style, &nx, &ny, &nz);
                        /* per-edge sharpness weight (1.0f exactly when
                         * wpow == 0); a real crossing always has n.e != 0, but
                         * floor the weight so a degenerate case can never NaN */
                        float we = wpow != 0.0f ? powf(fabsf(nx * ex + ny * ey + nz * ez), wpow) : 1.0f;
                        if (we <= 0.0f) we = 1e-6f;
                        A[0][0] += we * nx * nx; A[0][1] += we * nx * ny; A[0][2] += we * nx * nz;
                        A[1][0] += we * ny * nx; A[1][1] += we * ny * ny; A[1][2] += we * ny * nz;
                        A[2][0] += we * nz * nx; A[2][1] += we * nz * ny; A[2][2] += we * nz * nz;
                        const float nd = nx * px + ny * py + nz * pz;
                        b[0] += we * nx * nd; b[1] += we * ny * nd; b[2] += we * nz * nd;
                        cx += we * px; cy += we * py; cz += we * pz;
                        wsum += we;
                        ++crossings;
                    }
                    if (!crossings) continue;
                    cx /= wsum;
                    cy /= wsum;
                    cz /= wsum;

                    /* Tikhonov toward the centroid: (A + wI) x = b + w*c,
                     * w = lambda * wsum (scale-invariant). lambda == 0
                     * tries the raw QEF first; any failure escalates w. */
                    float vx = cx, vy = cy, vz = cz;
                    float w = ctx->lambda * wsum;
                    for (int attempt = 0; attempt < 4; ++attempt) {
                        float A2[3][3];
                        for (int r = 0; r < 3; ++r)
                            for (int c = 0; c < 3; ++c) A2[r][c] = A[r][c];
                        A2[0][0] += w; A2[1][1] += w; A2[2][2] += w;
                        const float b2[3] = { b[0] + w * cx, b[1] + w * cy, b[2] + w * cz };
                        float x[3];
                        if (dc_solve3(A2, b2, x)) { vx = x[0]; vy = x[1]; vz = x[2]; break; }
                        if (attempt == 3) break;   /* keep the centroid */
                        w = w > 0.0f ? w * 100.0f : 1e-3f;
                    }
                    /* standard DC spike guard: keep the vertex inside its
                     * dual cell (the block spans [b, b+1] per axis) */
                    if (ctx->clamp) {
                        vx = fminf(fmaxf(vx, bx),     bx + 1.0f);
                        vy = fminf(fmaxf(vy, by),     by + 1.0f);
                        vz = fminf(fmaxf(vz, bz),     bz + 1.0f);
                    }

                    /* vertex normal: gradient at the QEF vertex (not the QEF
                     * normal sum) so lighting matches the snets path */
                    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
                    if (!dc_gradient(f, ctx, c0, vx, vy, vz, &nx, &ny, &nz)) {
                        nx = 0.0f; ny = 0.0f; nz = 1.0f;
                    }
                    /* STYLE: quantize the vertex normal per style; STRICT also
                     * snaps the dominant-axis coordinate to the nearest
                     * cell-boundary plane. SMOOTH = bitwise classic. */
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
                     * relative to the quad's material (shared helper; the dcon
                     * halo grid uses the same sn_grid_index layout) */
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
         * own; local sample index li in [2, n+1] per axis). Identical to
         * snets pass 3 — same ownership, winding and material rules, so the
         * two extractors are border-compatible with each other.
         *
         * For an edge along axis A at first sample E, the quad joins the 4
         * dual cells around that edge: with perpendicular axes (p1, p2)
         * chosen so p1 x p2 = +A,
         *   A-quad corners: A = E - p1 - p2, B = E - p2, C = E, D = E - p1
         * (verified: B-A = +p1, C-B = +p2, cross = +A).
         * Winding: E's sample solid -> ABCD (faces +A); E's sample empty
         * -> ADCB (faces -A). Either way front faces point out of the solid,
         * identically on both sides of any chunk border. */
        { LOOM_ZONE("dcon:quads");
        for (int32_t axis = 0; axis < 3; ++axis) {
            const int32_t ex = axis == 0, ey = axis == 1, ez = axis == 2;
            const int32_t p1x = (axis + 1) % 3 == 0, p1y = (axis + 1) % 3 == 1, p1z = (axis + 1) % 3 == 2;
            const int32_t p2x = (axis + 2) % 3 == 0, p2y = (axis + 2) % 3 == 1, p2z = (axis + 2) % 3 == 2;
            for (int32_t lz = 2; lz <= (int32_t)n + 1; ++lz)
                for (int32_t ly = 2; ly <= (int32_t)n + 1; ++ly)
                    for (int32_t lx = 2; lx <= (int32_t)n + 1; ++lx) {
                        const uint32_t ia = dc_grid_index(n, lx, ly, lz);
                        const uint32_t ib = dc_grid_index(n, lx + ex, ly + ey, lz + ez);
                        const float s0 = ctx->sdf[ia];
                        const float s1 = ctx->sdf[ib];
                        if ((s0 < iso) == (s1 < iso)) continue;
                        /* workspace-boundary cull: same rule as snets pass 3 —
                         * a straddling edge whose FAR sample cell lies outside
                         * [bmin, bmax) would emit the slab's vertical side face
                         * at the grid edge (the visible "walls" on the
                         * camera-facing sides). The volume still spans the full
                         * grid; only the boundary face is not meshed. */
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

                        /* texture blend data per quad corner, relative to m
                         * (same rule as snets pass 3, shared sn_tex_blend) */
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
                         * vertex copy — same rule as snets pass 3 */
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
