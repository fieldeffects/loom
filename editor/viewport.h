/**
 * @file editor/viewport.h
 * @brief Voxel viewport — a field plugin sector (NOT part of the field core).
 *
 * Renders the chunked voxel world (editor/voxel.h) isometrically, in
 * software, into the field's NG layer inside its entity bounds — the same
 * plugin pattern as field/plugins/oscillograph.h. The fixed orthographic
 * isometric projection follows AGENTS.md 5.1:
 *
 *     screen_x = (world_x - world_y) * HS + ox
 *     screen_y = (world_x + world_y) * VS - world_z * ES + oy
 *
 * While rendering, the plugin also fills a per-pixel pick buffer (cell index
 * + face id per pixel), so screen→voxel picking is exact: LMB adds a voxel
 * on the picked face, RMB deletes the picked voxel (editing happens in the
 * host, editor/editor.h — this plugin only renders and picks).
 *
 * Usage:
 *     uint32_t t = field_viewport_register(field);   // sector type id
 *     field_viewport_bind_world(&world);            // world to display
 *     SectorDescriptor d = { .id = UID_VIEWPORT, .type = t, .core_type = F_CT_STATIC,
 *                            .bounds = {0, 0, w, h} };
 *     fieldCreateEntity(viewport_node, &d);
 */
#pragma once

#include "../field/field.h"
#include "voxel.h"
#include "splat.h"

#include <math.h>
#include <string.h>

/** @brief Pick-buffer value meaning "no voxel at this pixel". */
#define FIELD_VIEWPORT_PICK_NONE SPLAT_PICK_NONE

/** @brief Face ids recorded in the pick buffer (add-offset direction).
 *         Which side faces are drawn depends on the view yaw — see
 *         field_viewport_draw. */
typedef enum {
    VP_FACE_TOP = 0,   ///< +Z face (top) — add offset (0, 0, +1)
    VP_FACE_PX  = 1,   ///< +X face        — add offset (+1, 0, 0)
    VP_FACE_PY  = 2,   ///< +Y face        — add offset (0, +1, 0)
    VP_FACE_NX  = 3,   ///< -X face        — add offset (-1, 0, 0)
    VP_FACE_NY  = 4,   ///< -Y face        — add offset (0, -1, 0)
    VP_FACE_LIMIT
} ViewportFace;

/** @brief Isometric projection scales (pixels per world unit). Aliased to the
 *         canonical values in splat.h so face picking and the splat projection
 *         share one definition. HS/VS/ES chosen so the view-ray depth key
 *         x + y + (2*VS/ES)*z is exactly x+y+z. */
#define VP_HS SPLAT_ISO_HS
#define VP_VS SPLAT_ISO_VS
#define VP_ES SPLAT_ISO_ES

/** @brief Viewport background (opaque, drawn over the BG grid). */
#define VP_BACKGROUND 0x11161CFF
/** @brief Ground grid line colour (z = 0 plane). */
#define VP_GRID       0x232B33FF
/** @brief Hover highlight colour. */
#define VP_HIGHLIGHT  0xC3E88DFF

/** @brief Extension data for viewport entities. */
typedef struct Viewport {
    uint32_t* pick;        ///< Per-pixel index into the draw list (PICK_NONE = empty).
    uint8_t*  pick_face;   ///< Per-pixel face id.
    uint32_t  pick_cap;    ///< Allocated pick buffer pixels.

    VoxelCoord* cell;      ///< Draw list: visible occupied cells, sorted far-to-near.
    double*     key;       ///< Draw list: depth sort key per cell.
    uint32_t    cell_count;
    uint32_t    cell_cap;

    VoxelCoord hover;      ///< Cell under the cursor.
    int       hover_face;  ///< Face under the cursor, or -1.
    bool      hover_valid;

    /* View transform (editor camera): yaw rotation around the world origin,
     * uniform zoom, and screen-space pan. Applied in field_viewport_project;
     * field_viewport_pick_ground inverts it. The pick buffer is built with the
     * same projection, so face picking stays exact under any view. */
    float rot;             ///< Yaw angle (radians).
    float zoom;            ///< Uniform scale (> 0).
    float pan_x, pan_y;    ///< Screen-space pan offset (pixels).

    /* Edit bounds (inclusive min, exclusive max) — the editor clips edits. */
    int32_t bx0, by0, bz0, bx1, by1, bz1;

    /* Gaussian-splat render option (editor/splat.h): splats are a render-only
     * cache over the voxel world, rebuilt per dirty chunk. splat_gpu=true
     * means the host composites the splats on the GPU compute path, so this
     * draw only fills the pick buffer (the visible raster happens in the host). */
    SplatCache* splats;
    bool        splat_mode;
    bool        splat_gpu;
    uint32_t    splat_rev;  ///< splat cache revision already stamped into pick
    uint32_t    hover_px_l, hover_px_t, hover_px_r, hover_px_b;  ///< last hover stamp in FG
    bool        hover_px_valid;
} Viewport;

/** @brief The world bound to viewport entities (set once before creation). */
static VoxelWorld* field_viewport_world = nullptr;
/** @brief The registered sector type id. */
static uint32_t field_viewport_type = FIELD_SECTOR_INVALID;
/** @brief The single viewport entity (set at create). */
static Entity* field_viewport_entity = nullptr;

/** @brief Bind the world all viewport entities display. */
static inline void field_viewport_bind_world(VoxelWorld* w) { field_viewport_world = w; }

/** @brief The registered viewport entity, or nullptr. */
[[nodiscard]] static inline Entity* field_viewport_get(void) { return field_viewport_entity; }

/** @brief Attach the render-only splat cache and set the render mode.
 *         @p gpu=true when the host composites splats on the GPU compute
 *         path (editor/splat_gpu.h); the viewport then only pick-stamps. */
static inline void field_viewport_set_splat(Entity* restrict entity, SplatCache* cache,
                                            bool mode, bool gpu) {
    auto ext = (Viewport*)entity->extension;
    ext->splats = cache;
    ext->splat_mode = mode;
    ext->splat_gpu = gpu;
    ext->splat_rev = UINT32_MAX;   /* force a pick re-stamp on the next draw */
    entity->repaint = true;
    entity->parent->parent->repaint = true;
}

/** @brief Material palette: colour per material id (0 = empty, unused).
 *         Canonical table lives in splat.h (shared with the splat cache). */
[[nodiscard]] static inline uint32_t field_viewport_palette(uint8_t mat) {
    return splat_palette(mat);
}

/** @brief Multiply the RGB channels of a 0xRRGGBBAA colour, keep alpha. */
[[nodiscard]] static inline uint32_t field_viewport_shade(uint32_t c, float f) {
    return splat_shade(c, f);
}

/** @brief Project a world point to viewport float pixels, applying the view
 *         transform (yaw around the world origin, uniform zoom, then pan):
 *             rotate (wx, wy) by ext->rot, scale all axes by ext->zoom,
 *             orthographic-iso project, add (ox + pan_x, oy + pan_y). */
static inline void field_viewport_project(const Entity* restrict e,
                                                       float wx, float wy, float wz,
                                                       float* restrict sx, float* restrict sy) {
    const auto ext = (const Viewport*)e->extension;
    const float ox = (float)e->bounds.l + (float)e->width * 0.5f + ext->pan_x;
    const float oy = (float)e->bounds.t + (float)e->height * 0.55f + ext->pan_y;
    const float c = cosf(ext->rot), s = sinf(ext->rot);
    const float rx = (wx * c - wy * s) * ext->zoom;
    const float ry = (wx * s + wy * c) * ext->zoom;
    const float rz = wz * ext->zoom;
    *sx = (rx - ry) * VP_HS + ox;
    *sy = (rx + ry) * VP_VS - rz * VP_ES + oy;
}

/* --- sector handlers ------------------------------------------------------- */

static void* field_viewport_create(Entity* restrict entity, const SectorDescriptor* d) {
    (void)d;
    auto ext = (Viewport*)calloc(1, sizeof(Viewport));
    ext->bx0 = -24; ext->by0 = -24; ext->bz0 = 0;
    ext->bx1 =  24; ext->by1 =  24; ext->bz1 = 32;
    ext->hover_valid = false;
    ext->hover_face = -1;
    ext->rot = 0.0f;
    ext->zoom = 1.0f;
    ext->pan_x = 0.0f;
    ext->pan_y = 0.0f;
    ext->splats = nullptr;
    ext->splat_mode = false;
    ext->splat_gpu = false;
    ext->splat_rev = 0;
    ext->hover_px_valid = false;
    field_viewport_entity = entity;
    return ext;
}

static void field_viewport_free(Entity* restrict entity) {
    auto ext = (Viewport*)entity->extension;
    free(ext->pick);
    free(ext->pick_face);
    free(ext->cell);
    free(ext->key);
    if (field_viewport_entity == entity) field_viewport_entity = nullptr;
}

/** @brief Resize the viewport entity (window resize): update bounds and the
 *         pick buffers. The host calls this after field_resize_field(). */
static inline void field_viewport_set_size(Entity* restrict entity, uint32_t w, uint32_t h) {
    auto ext = (Viewport*)entity->extension;
    entity->width = w;
    entity->height = h;
    entity->bounds.r = entity->bounds.l + w - 1;   /* ltrb r/b are inclusive */
    entity->bounds.b = entity->bounds.t + h - 1;
    const uint32_t cap = w * h;
    if (cap > ext->pick_cap || !ext->pick) {
        ext->pick_cap  = cap;
        ext->pick      = realloc(ext->pick, (size_t)cap * sizeof(uint32_t));
        ext->pick_face = realloc(ext->pick_face, cap);
    }
    entity->repaint = true;
}

static void field_viewport_init(Entity* restrict entity) {
    auto ext = (Viewport*)entity->extension;
    ext->cell_cap = 1024;
    ext->cell     = malloc((size_t)ext->cell_cap * sizeof(VoxelCoord));
    ext->key      = malloc((size_t)ext->cell_cap * sizeof(double));
    field_viewport_set_size(entity, entity->width, entity->height);
}

/** @brief Fill one convex quad (4 points, screen space) into a layer and,
 *         when pick_idx != PICK_NONE, record the owning cell+face per pixel. */
static void field_viewport_fill_quad(Frame* restrict frame, const Viewport* restrict ext,
                                     const ltrb32u* restrict bounds,
                                     const float p[4][2], uint32_t colour,
                                     uint32_t pick_idx, int face) {
    float miny = p[0][1], maxy = p[0][1];
    for (int i = 1; i < 4; ++i) {
        if (p[i][1] < miny) miny = p[i][1];
        if (p[i][1] > maxy) maxy = p[i][1];
    }
    int y0 = (int)ceilf(miny), y1 = (int)floorf(maxy);
    if (y0 < (int)bounds->t) y0 = (int)bounds->t;
    if (y1 > (int)bounds->b) y1 = (int)bounds->b;

    for (int y = y0; y <= y1; ++y) {
        const float yc = (float)y + 0.5f;
        float xmin = 1e30f, xmax = -1e30f;
        for (int i = 0; i < 4; ++i) {
            const float* a = p[i];
            const float* b = p[(i + 1) & 3];
            const float dy = b[1] - a[1];
            if (dy == 0.0f) continue;
            const float t = (yc - a[1]) / dy;
            if (t < 0.0f || t > 1.0f) continue;
            const float x = a[0] + t * (b[0] - a[0]);
            if (x < xmin) xmin = x;
            if (x > xmax) xmax = x;
        }
        if (xmax < xmin) continue;
        int x0 = (int)ceilf(xmin), x1 = (int)floorf(xmax);
        if (x0 < (int)bounds->l) x0 = (int)bounds->l;
        if (x1 > (int)bounds->r) x1 = (int)bounds->r;
        if (x0 > x1) continue;
        /* rows/columns are pre-clamped to the (in-frame) bounds — direct writes */
        uint32_t* restrict row = frame->data + (uint32_t)y * frame->width;
        for (int x = x0; x <= x1; ++x) {
            row[x] = colour;
            if (pick_idx != FIELD_VIEWPORT_PICK_NONE && ext->pick) {
                const uint32_t li = (uint32_t)(y - bounds->t) * (bounds->r - bounds->l + 1)
                                  + (uint32_t)(x - bounds->l);
                if (li < ext->pick_cap) {
                    ext->pick[li] = pick_idx;
                    ext->pick_face[li] = (uint8_t)face;
                }
            }
        }
    }
}

/** @brief Fast filled rect: one dirty-mark + direct row writes.
 *  @details field_draw_ltrb_f does a bounds-checked field_frame_set per pixel;
 *          at fullscreen sizes that per-pixel overhead dominates. Here the
 *          rect is clamped once and rows are written through a hoisted pointer. */
static void field_viewport_fill_rect(Frame* restrict frame, const ltrb32u* restrict b,
                                     uint32_t colour) {
    int32_t l = (int32_t)b->l, t = (int32_t)b->t, r = (int32_t)b->r, bb = (int32_t)b->b;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r >= (int32_t)frame->width)  r  = (int32_t)frame->width - 1;
    if (bb >= (int32_t)frame->height) bb = (int32_t)frame->height - 1;
    if (l > r || t > bb) return;
    field_frame_mark(frame, l, t, r, bb);
    const uint32_t w = frame->width;
    for (int32_t y = t; y <= bb; ++y) {
        uint32_t* restrict row = frame->data + (uint32_t)y * w;
        for (int32_t x = l; x <= r; ++x) row[x] = colour;
    }
}

/** @brief Fast 1px line (DDA over the segment length, direct writes).
 *  @details field_draw_segment_aa iterates the segment's whole bounding box
 *          with a sqrtf per pixel — for long diagonal grid lines across a
 *          fullscreen viewport that is millions of pixels per line. This
 *          walks only the ~length pixels of the segment itself. */
static void field_viewport_draw_line(Frame* restrict frame, const ltrb32u* restrict b,
                                     float x0, float y0, float x1, float y1, uint32_t colour) {
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    const int steps = (int)ceilf(len) + 1;
    if (steps <= 0) return;
    const uint32_t w = frame->width;
    for (int i = 0; i <= steps; ++i) {
        const float fi = (float)i / (float)steps;
        const int32_t px = (int32_t)floorf(x0 + dx * fi);
        const int32_t py = (int32_t)floorf(y0 + dy * fi);
        if (px < (int32_t)b->l || px > (int32_t)b->r || py < (int32_t)b->t || py > (int32_t)b->b)
            continue;
        if ((uint32_t)px < frame->width && (uint32_t)py < frame->height)
            frame->data[(uint32_t)py * w + (uint32_t)px] = colour;
    }
    /* one dirty-mark for the whole line (field_frame_mark clamps to the frame) */
    const int32_t l = (int32_t)floorf(fminf(x0, x1)) - 1;
    const int32_t t = (int32_t)floorf(fminf(y0, y1)) - 1;
    const int32_t r = (int32_t)ceilf(fmaxf(x0, x1)) + 1;
    const int32_t bb = (int32_t)ceilf(fmaxf(y0, y1)) + 1;
    field_frame_mark(frame, l, t, r, bb);
}

/** @brief Compute the 4 screen-space corners of a voxel face. */
static void field_viewport_face_quad(const Entity* restrict entity, VoxelCoord c, int face,
                                     float p[4][2]) {
    switch (face) {
        case VP_FACE_TOP:
            field_viewport_project(entity, c.x,     c.y,     c.z + 1, &p[0][0], &p[0][1]);
            field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[1][0], &p[1][1]);
            field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
            field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
            break;
        case VP_FACE_PX:
            field_viewport_project(entity, c.x + 1, c.y,     c.z,     &p[0][0], &p[0][1]);
            field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
            field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
            field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[3][0], &p[3][1]);
            break;
        case VP_FACE_NX:
            field_viewport_project(entity, c.x, c.y,     c.z,     &p[0][0], &p[0][1]);
            field_viewport_project(entity, c.x, c.y + 1, c.z,     &p[1][0], &p[1][1]);
            field_viewport_project(entity, c.x, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
            field_viewport_project(entity, c.x, c.y,     c.z + 1, &p[3][0], &p[3][1]);
            break;
        case VP_FACE_PY:
            field_viewport_project(entity, c.x,     c.y + 1, c.z,     &p[0][0], &p[0][1]);
            field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
            field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
            field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
            break;
        case VP_FACE_NY:
            field_viewport_project(entity, c.x,     c.y, c.z,     &p[0][0], &p[0][1]);
            field_viewport_project(entity, c.x + 1, c.y, c.z,     &p[1][0], &p[1][1]);
            field_viewport_project(entity, c.x + 1, c.y, c.z + 1, &p[2][0], &p[2][1]);
            field_viewport_project(entity, c.x,     c.y, c.z + 1, &p[3][0], &p[3][1]);
            break;
    }
}

/** @brief Per-face shade (top brightest; negative sides darker). */
[[nodiscard]] static inline float field_viewport_face_shade(int face) {
    switch (face) {
        case VP_FACE_TOP: return 1.00f;
        case VP_FACE_PX:  return 0.78f;
        case VP_FACE_NX:  return 0.66f;
        case VP_FACE_PY:  return 0.58f;
        case VP_FACE_NY:  return 0.50f;
        default:         return 1.0f;
    }
}

/* qsort_r is not portable; sort an index permutation with a static key ptr. */
static const double* field_viewport_sort_keys;
static int field_viewport_idx_cmp(const void* a, const void* b) {
    const uint32_t ia = *(const uint32_t*)a, ib = *(const uint32_t*)b;
    const double ka = field_viewport_sort_keys[ia], kb = field_viewport_sort_keys[ib];
    return ka < kb ? -1 : ka > kb ? 1 : (ia < ib ? -1 : ia > ib ? 1 : 0);
}

/** @brief Sector draw: paint background, ground grid, sorted voxel faces into
 *         the NG layer, filling the pick buffer; then re-flag every other
 *         entity so panels drawn after this node stay on top in NG. */
static void field_viewport_draw(Entity* restrict entity) {
    auto field = entity->parent->parent;
    auto ext = (Viewport*)entity->extension;
    Frame* restrict layer = field->layer[NG];
    const ltrb32u* restrict b = &entity->bounds;

    /* Opaque viewport background over the BG grid (fast direct fill). */
    field_viewport_fill_rect(layer, b, VP_BACKGROUND);

    /* Clear pick buffer. In GPU-splat mode the pick stamp below clears it
     * itself — and only when the splat cache was rebuilt, so hover-only
     * repaints don't wipe picking. */
    const bool splat_gpu_mode = ext->splat_mode && ext->splats && ext->splat_gpu;
    if (ext->pick && !splat_gpu_mode)
        memset(ext->pick, 0xFF, (size_t)ext->pick_cap * sizeof(uint32_t));

    /* Ground grid on the z = 0 plane (no picking) — fast 1px lines; the
     * field_draw_segment_aa bbox walk is far too slow for fullscreen diagonals. */
    if (ext->bx1 > ext->bx0 && ext->by1 > ext->by0) {
        for (int32_t gx = ext->bx0; gx <= ext->bx1; ++gx) {
            float x0, y0, x1, y1;
            field_viewport_project(entity, (float)gx, (float)ext->by0, 0.0f, &x0, &y0);
            field_viewport_project(entity, (float)gx, (float)ext->by1, 0.0f, &x1, &y1);
            field_viewport_draw_line(layer, b, x0, y0, x1, y1, VP_GRID);
        }
        for (int32_t gy = ext->by0; gy <= ext->by1; ++gy) {
            float x0, y0, x1, y1;
            field_viewport_project(entity, (float)ext->bx0, (float)gy, 0.0f, &x0, &y0);
            field_viewport_project(entity, (float)ext->bx1, (float)gy, 0.0f, &x1, &y1);
            field_viewport_draw_line(layer, b, x0, y0, x1, y1, VP_GRID);
        }
    }

    if (ext->splat_mode && ext->splats) {
        /* Gaussian-splat render path (editor/splat.h): the splat cache is
         * regenerated per dirty chunk, projected with the same affine iso
         * transform, sorted front-to-back on the single view-depth axis and
         * bucketed into 16×16 tiles. With no GPU splat path the CPU raster
         * composites the soft Gaussians straight into NG; with one, the host
         * dispatches them on the compute path and this draw only pick-stamps. */
        SplatView v = {
            .rot = ext->rot, .zoom = ext->zoom,
            .pan_x = ext->pan_x, .pan_y = ext->pan_y,
            .ox = (float)b->l + (float)entity->width * 0.5f + ext->pan_x,
            .oy = (float)b->t + (float)entity->height * 0.55f + ext->pan_y,
        };
        splat_render_build(ext->splats, &v, field->width, field->height);
        if (ext->splat_gpu) {
            /* GPU path: the compute shader does the visible raster; here we
             * only re-stamp the pick buffer when the splat cache actually
             * changed (edit or view change). Hover-only repaints keep the
             * previous pick — re-stamping costs ~6 ms at horde scale. */
            if (ext->splats->revision != ext->splat_rev) {
                ext->splat_rev = ext->splats->revision;
                if (ext->pick)
                    memset(ext->pick, 0xFF, (size_t)ext->pick_cap * sizeof(uint32_t));
                splat_pick_stamp(ext->splats, b, ext->pick, ext->pick_face, ext->pick_cap);
            }
        } else {
            /* CPU raster path: NG was cleared above, so re-composite every draw. */
            splat_raster_cpu(ext->splats, layer, b, ext->pick, ext->pick_face, ext->pick_cap);
        }
    } else {
    /* Collect occupied cells inside the edit bounds. Iterate only the world's
     * allocated chunks overlapping the bounds (direct array reads) instead of
     * probing the chunk hash for every cell in the bounds volume. */
    VoxelWorld* w = field_viewport_world;
    ext->cell_count = 0;
    if (w) {
        for (uint32_t ci = 0; ci < w->chunk_count; ++ci) {
            const VoxelCoord cc = w->chunk_coords[ci];
            const int32_t cx0 = cc.x * VOXEL_CHUNK_SIZE;
            const int32_t cy0 = cc.y * VOXEL_CHUNK_SIZE;
            const int32_t cz0 = cc.z * VOXEL_CHUNK_SIZE;
            const int32_t ox0 = cx0 > ext->bx0 ? cx0 : ext->bx0;
            const int32_t oy0 = cy0 > ext->by0 ? cy0 : ext->by0;
            const int32_t oz0 = cz0 > ext->bz0 ? cz0 : ext->bz0;
            const int32_t ox1 = cx0 + VOXEL_CHUNK_SIZE < ext->bx1 ? cx0 + VOXEL_CHUNK_SIZE : ext->bx1;
            const int32_t oy1 = cy0 + VOXEL_CHUNK_SIZE < ext->by1 ? cy0 + VOXEL_CHUNK_SIZE : ext->by1;
            const int32_t oz1 = cz0 + VOXEL_CHUNK_SIZE < ext->bz1 ? cz0 + VOXEL_CHUNK_SIZE : ext->bz1;
            if (ox0 >= ox1 || oy0 >= oy1 || oz0 >= oz1) continue;
            const uint8_t* mat = w->chunks[ci].material;
            for (int32_t z = oz0; z < oz1; ++z)
                for (int32_t y = oy0; y < oy1; ++y)
                    for (int32_t x = ox0; x < ox1; ++x) {
                        const uint32_t li = voxel_chunk_index(x - cx0, y - cy0, z - cz0);
                        if (!mat[li]) continue;
                        if (ext->cell_count == ext->cell_cap) {
                            ext->cell_cap *= 2;
                            ext->cell = realloc(ext->cell, (size_t)ext->cell_cap * sizeof(VoxelCoord));
                            ext->key  = realloc(ext->key, (size_t)ext->cell_cap * sizeof(double));
                        }
                        const uint32_t i = ext->cell_count++;
                        ext->cell[i] = (VoxelCoord){ x, y, z };
                    }
        }
    }

    /* Painter's algorithm: far cells first. Depth key is computed in VIEW
     * space (rotated x/y), so it stays correct at any yaw: larger = nearer.
     * The camera direction in world space is R^-1(1,1,1) = (c+s, c-s, 1) —
     * its x/y signs select which side faces (+X/-X, +Y/-Y) are visible. */
    if (ext->cell_count > 0) {
        const float c = cosf(ext->rot), sn = sinf(ext->rot);
        const float vx = c + sn;    /* world-space view dir, x component */
        const float vy = c - sn;    /* world-space view dir, y component */
        for (uint32_t i = 0; i < ext->cell_count; ++i) {
            const VoxelCoord cc = ext->cell[i];
            ext->key[i] = (double)((cc.x * c - cc.y * sn) + (cc.x * sn + cc.y * c) + cc.z);
        }
        uint32_t* order = malloc((size_t)ext->cell_count * sizeof(uint32_t));
        for (uint32_t i = 0; i < ext->cell_count; ++i) order[i] = i;
        field_viewport_sort_keys = ext->key;
        qsort(order, ext->cell_count, sizeof(uint32_t), field_viewport_idx_cmp);

        for (uint32_t oi = 0; oi < ext->cell_count; ++oi) {
            const uint32_t i = order[oi];
            const VoxelCoord c = ext->cell[i];
            const uint8_t mat = voxel_get(w, c.x, c.y, c.z);
            const uint32_t base = field_viewport_palette(mat);

            /* Visible faces: top always (camera is above); the X/Y side
             * facing the camera, and only when the neighbour cell is empty. */
            for (int face = 0; face < VP_FACE_LIMIT; ++face) {
                bool visible = false;
                switch (face) {
                    case VP_FACE_TOP: visible = !voxel_occupied(w, c.x, c.y, c.z + 1); break;
                    case VP_FACE_PX:  visible = vx > 0.0f && !voxel_occupied(w, c.x + 1, c.y, c.z); break;
                    case VP_FACE_NX:  visible = vx < 0.0f && !voxel_occupied(w, c.x - 1, c.y, c.z); break;
                    case VP_FACE_PY:  visible = vy > 0.0f && !voxel_occupied(w, c.x, c.y + 1, c.z); break;
                    case VP_FACE_NY:  visible = vy < 0.0f && !voxel_occupied(w, c.x, c.y - 1, c.z); break;
                }
                if (!visible) continue;

                float p[4][2];
                field_viewport_face_quad(entity, c, face, p);
                field_viewport_fill_quad(layer, ext, b, p, field_viewport_shade(base, field_viewport_face_shade(face)), i, face);
            }
        }
        free(order);
    }
    } /* splat_mode ? splats : face quads */

    /* Hover highlight (selection cursor): a picked voxel gets its
     * camera-facing faces outlined (cube cursor); otherwise the cell on the
     * hover plane (ground z = 0, or the locked paint plane during a drag)
     * gets a flat square at that height (grid cursor). In splat mode the
     * highlight goes to FG so the GPU splat overlay (composited between NG
     * and FG by the host) stays underneath it; the previous FG stamp is
     * cleared first. */
    Frame* hlayer = layer;
    if (ext->splat_mode && ext->splats) hlayer = field->layer[FG];
    if (ext->hover_px_valid) {
        const ltrb32u old = { ext->hover_px_l, ext->hover_px_t, ext->hover_px_r, ext->hover_px_b };
        field_draw_ltrb_f(field->layer[FG], &old, 0);
        ext->hover_px_valid = false;
    }
    if (ext->hover_valid) {
        const VoxelCoord c = ext->hover;
        float quads[3][4][2];
        int nq = 0;
        if (ext->hover_face < 0) {
            field_viewport_project(entity, (float)c.x,     (float)c.y,     (float)c.z, &quads[0][0][0], &quads[0][0][1]);
            field_viewport_project(entity, (float)c.x + 1, (float)c.y,     (float)c.z, &quads[0][1][0], &quads[0][1][1]);
            field_viewport_project(entity, (float)c.x + 1, (float)c.y + 1, (float)c.z, &quads[0][2][0], &quads[0][2][1]);
            field_viewport_project(entity, (float)c.x,     (float)c.y + 1, (float)c.z, &quads[0][3][0], &quads[0][3][1]);
            nq = 1;
        } else {
            const float c0 = cosf(ext->rot), s0 = sinf(ext->rot);
            const float vx = c0 + s0, vy = c0 - s0;
            for (int face = 0; face < VP_FACE_LIMIT && nq < 3; ++face) {
                bool visible = false;
                switch (face) {
                    case VP_FACE_TOP: visible = true; break;   /* camera is always above */
                    case VP_FACE_PX:  visible = vx > 0.0f; break;
                    case VP_FACE_NX:  visible = vx < 0.0f; break;
                    case VP_FACE_PY:  visible = vy > 0.0f; break;
                    case VP_FACE_NY:  visible = vy < 0.0f; break;
                }
                if (!visible) continue;
                field_viewport_face_quad(entity, c, face, quads[nq]);
                ++nq;
            }
        }
        float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
        for (int q = 0; q < nq; ++q)
            for (int e = 0; e < 4; ++e) {
                field_viewport_draw_line(hlayer, b, quads[q][e][0], quads[q][e][1],
                                         quads[q][(e + 1) & 3][0], quads[q][(e + 1) & 3][1],
                                         VP_HIGHLIGHT);
                if (quads[q][e][0] < minx) minx = quads[q][e][0];
                if (quads[q][e][1] < miny) miny = quads[q][e][1];
                if (quads[q][e][0] > maxx) maxx = quads[q][e][0];
                if (quads[q][e][1] > maxy) maxy = quads[q][e][1];
            }
        if (ext->splat_mode && ext->splats && nq > 0) {
            int hl = (int)floorf(minx) - 1, ht = (int)floorf(miny) - 1;
            int hr = (int)ceilf(maxx) + 1, hb = (int)ceilf(maxy) + 1;
            if (hl < 0) hl = 0;
            if (ht < 0) ht = 0;
            if (hr >= (int)field->width)  hr = (int)field->width - 1;
            if (hb >= (int)field->height) hb = (int)field->height - 1;
            ext->hover_px_l = (uint32_t)hl;
            ext->hover_px_t = (uint32_t)ht;
            ext->hover_px_r = (uint32_t)hr;
            ext->hover_px_b = (uint32_t)hb;
            ext->hover_px_valid = true;
        }
    }

    /* This entity fills all of NG opaquely, so anything drawn BEFORE it in
     * field_draw_scene (lower node indices — the root canvas and this node's
     * own ST_NODE frame) is covered anyway; do not re-flag them (that would
     * repaint a fullscreen grey panel + the whole BG grid under the viewport
     * on every scene). Re-flag only nodes drawn AFTER this one so panels and
     * widgets on top repaint in the same pass. The frame still repaints
     * together with the viewport whenever it is flagged externally (resize
     * flags all entities) — this entity sits later in the same node, so it
     * always draws on top in that pass and the screen cannot go grey. */
    const uint32_t self_n = (uint32_t)(entity->parent - field->node);
    for (uint32_t n = self_n + 1; n < field->nodes; ++n) {
        if (!field->node[n].visible) continue;
        for (uint32_t i = 0; i < field->node[n].entities; ++i)
            field->node[n].at[i].repaint = true;
    }
    entity->repaint = false;
}

/**
 * @brief Register the viewport plugin sector type.
 * @return the new type id (use as SectorDescriptor.type), or FIELD_SECTOR_INVALID.
 */
static inline uint32_t field_viewport_register(Field* field) {
    (void)field;
    if (field_viewport_type != FIELD_SECTOR_INVALID) return field_viewport_type;
    const SectorHandlers h = {
        .create = field_viewport_create,
        .free   = field_viewport_free,
        .init   = field_viewport_init,
        .set    = nullptr,   /* presses are handled by the host (needs the button bitmask) */
        .draw   = field_viewport_draw,
    };
    field_viewport_type = field_register_sector(&h);
    return field_viewport_type;
}

/* --- picking (called by the host) ------------------------------------------ */

/**
 * @brief Screen→voxel pick via the pick buffer (exact: matches what is drawn).
 * @param entity  Viewport entity.
 * @param sx, sy  Screen (field) coordinates.
 * @param out     Picked cell (valid when true).
 * @param face    Picked face id (VP_FACE_*), or -1.
 * @return true if the pixel covers a voxel face.
 */
[[nodiscard]] static inline bool field_viewport_pick(const Entity* restrict entity,
                                                    int sx, int sy,
                                                    VoxelCoord* restrict out, int* restrict face) {
    auto ext = (const Viewport*)entity->extension;
    if (!ext || !ext->pick) return false;
    if (sx < (int)entity->bounds.l || sy < (int)entity->bounds.t ||
        sx > (int)entity->bounds.r || sy > (int)entity->bounds.b) return false;
    const uint32_t li = (uint32_t)(sy - entity->bounds.t) * (entity->bounds.r - entity->bounds.l + 1)
                      + (uint32_t)(sx - entity->bounds.l);
    if (li >= ext->pick_cap || ext->pick[li] == FIELD_VIEWPORT_PICK_NONE) return false;
    if (ext->splat_mode && ext->splats && ext->pick[li] < ext->splats->all_count) {
        const Splat* s = &ext->splats->all[ext->pick[li]];
        *out = (VoxelCoord){ s->cx, s->cy, s->cz };
    } else {
        *out = ext->cell[ext->pick[li]];
    }
    if (face) *face = ext->pick_face[li];
    return true;
}

/**
 * @brief Project a screen point onto the horizontal plane at world height
 *        @p z (inverse of field_viewport_project for a fixed z): the z = 0
 *        ground plane for placing a voxel where the cursor hits no existing
 *        voxel, or the z plane locked at button press during a drag.
 * @return the cell on that plane (floored), regardless of occupancy.
 */
[[nodiscard]] static inline VoxelCoord field_viewport_pick_plane(const Entity* restrict entity,
                                                                 int sx, int sy, int32_t z) {
    const auto ext = (const Viewport*)entity->extension;
    const float ox = (float)entity->bounds.l + (float)entity->width * 0.5f + ext->pan_x;
    const float oy = (float)entity->bounds.t + (float)entity->height * 0.55f + ext->pan_y;
    const float rz = (float)z * ext->zoom;
    const float u = ((float)sx - ox) / VP_HS;               /* = rx - ry         */
    const float s = (((float)sy - oy) + rz * VP_ES) / VP_VS; /* = rx + ry at z    */
    const float rx = (u + s) * 0.5f;
    const float ry = (s - u) * 0.5f;
    /* invert zoom + yaw (rotation by -rot) */
    const float c = cosf(ext->rot), sn = sinf(ext->rot);
    const float x = (rx * c + ry * sn) / ext->zoom;
    const float y = (-rx * sn + ry * c) / ext->zoom;
    return (VoxelCoord){ (int32_t)floorf(x), (int32_t)floorf(y), z };
}

/**
 * @brief Project a screen point onto the z = 0 ground plane (for placing a
 *        voxel where the cursor hits no existing voxel).
 * @return the ground cell (floored), regardless of occupancy.
 */
[[nodiscard]] static inline VoxelCoord field_viewport_pick_ground(const Entity* restrict entity,
                                                                 int sx, int sy) {
    return field_viewport_pick_plane(entity, sx, sy, 0);
}

/** @brief Add-offset for a picked face: the empty neighbouring cell. */
[[nodiscard]] static inline VoxelCoord field_viewport_face_offset(int face) {
    switch (face) {
        case VP_FACE_TOP: return (VoxelCoord){ 0, 0, 1 };
        case VP_FACE_PX:  return (VoxelCoord){ 1, 0, 0 };
        case VP_FACE_NX:  return (VoxelCoord){ -1, 0, 0 };
        case VP_FACE_PY:  return (VoxelCoord){ 0, 1, 0 };
        case VP_FACE_NY:  return (VoxelCoord){ 0, -1, 0 };
        default:          return (VoxelCoord){ 0, 0, 0 };
    }
}

/** @brief Set/clear the selection cursor and request an immediate redraw
 *         (field-level repaint, so the highlight shows on the next frame). */
static inline void field_viewport_set_hover(Entity* restrict entity, bool valid,
                                            VoxelCoord c, int face) {
    auto ext = (Viewport*)entity->extension;
    const bool changed = valid != ext->hover_valid ||
                         (valid && (ext->hover.x != c.x || ext->hover.y != c.y ||
                                    ext->hover.z != c.z || ext->hover_face != face));
    if (!changed) return;
    ext->hover_valid = valid;
    if (valid) {
        ext->hover = c;
        ext->hover_face = face;
    } else {
        ext->hover_face = -1;
    }
    entity->repaint = true;
    entity->parent->parent->repaint = true;
}

/** @brief Update the selection cursor on a cursor move over the viewport.
 *         A voxel under the cursor gets the cube cursor (picked cell + face);
 *         empty space gets the grid cursor: the cell on the z = 0 ground
 *         plane (hover_face = -1, drawn as a flat square on the grid). */
static inline void field_viewport_hover(Entity* restrict entity, int sx, int sy) {
    VoxelCoord c;
    int face = -1;
    if (field_viewport_pick(entity, sx, sy, &c, &face))
        field_viewport_set_hover(entity, true, c, face);
    else
        field_viewport_set_hover(entity, true, field_viewport_pick_plane(entity, sx, sy, 0), -1);
}

/** @brief Selection cursor for a paint drag: always the cell on the locked
 *         plane @p z where the next edit lands (hover_face = -1). */
static inline void field_viewport_hover_plane(Entity* restrict entity, int sx, int sy, int32_t z) {
    field_viewport_set_hover(entity, true, field_viewport_pick_plane(entity, sx, sy, z), -1);
}

/** @brief Hide the selection cursor (cursor off the viewport, or mid
 *         rotate/scale/pan where the pick buffer is stale until redraw). */
static inline void field_viewport_hover_clear(Entity* restrict entity) {
    auto ext = (Viewport*)entity->extension;
    if (ext->hover_valid)
        field_viewport_set_hover(entity, false, (VoxelCoord){ 0, 0, 0 }, -1);
}
