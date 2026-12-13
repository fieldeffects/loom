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

/** @brief Pick-buffer value meaning "no voxel at this pixel". */
#define FIELD_VIEWPORT_PICK_NONE 0xFFFFFFFFu

/** @brief Face ids recorded in the pick buffer (add-offset direction). */
typedef enum {
    VP_FACE_TOP = 0,   ///< +Z face (top) — add offset (0, 0, +1)
    VP_FACE_X   = 1,   ///< +X face        — add offset (+1, 0, 0)
    VP_FACE_Y   = 2,   ///< +Y face        — add offset (0, +1, 0)
    VP_FACE_LIMIT
} ViewportFace;

/** @brief Isometric projection scales (pixels per world unit). HS/VS/ES chosen
 *         so the view-ray depth key  x + y + (2*VS/ES)*z  is exactly x+y+z. */
#define VP_HS 12.0f
#define VP_VS 6.0f
#define VP_ES 12.0f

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

    /* Edit bounds (inclusive min, exclusive max) — the editor clips edits. */
    int32_t bx0, by0, bz0, bx1, by1, bz1;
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

/** @brief Material palette: colour per material id (0 = empty, unused). */
[[nodiscard]] static inline uint32_t field_viewport_palette(uint8_t mat) {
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
[[nodiscard]] static inline uint32_t field_viewport_shade(uint32_t c, float f) {
    uint32_t r = (uint32_t)(((c >> 24) & 0xFF) * f) & 0xFF;
    uint32_t g = (uint32_t)(((c >> 16) & 0xFF) * f) & 0xFF;
    uint32_t b = (uint32_t)(((c >>  8) & 0xFF) * f) & 0xFF;
    return (r << 24) | (g << 16) | (b << 8) | (c & 0xFF);
}

/** @brief Project a world cell corner to viewport-local float pixels. */
static inline void field_viewport_project(const Entity* restrict e,
                                                       float wx, float wy, float wz,
                                                       float* restrict sx, float* restrict sy) {
    const float ox = (float)e->bounds.l + (float)e->width * 0.5f;
    const float oy = (float)e->bounds.t + (float)e->height * 0.55f;
    *sx = (wx - wy) * VP_HS + ox;
    *sy = (wx + wy) * VP_VS - wz * VP_ES + oy;
}

/* --- sector handlers ------------------------------------------------------- */

static void* field_viewport_create(Entity* restrict entity, const SectorDescriptor* d) {
    (void)d;
    auto ext = (Viewport*)calloc(1, sizeof(Viewport));
    ext->bx0 = -24; ext->by0 = -24; ext->bz0 = 0;
    ext->bx1 =  24; ext->by1 =  24; ext->bz1 = 32;
    ext->hover_valid = false;
    ext->hover_face = -1;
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
        for (int x = x0; x <= x1; ++x) {
            field_frame_set(frame, (uint32_t)x, (uint32_t)y, colour);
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

    /* Opaque viewport background over the BG grid. */
    field_draw_ltrb_f(layer, b, VP_BACKGROUND);

    /* Clear pick buffer. */
    if (ext->pick)
        for (uint32_t i = 0; i < ext->pick_cap; ++i) ext->pick[i] = FIELD_VIEWPORT_PICK_NONE;

    /* Ground grid on the z = 0 plane (no picking). */
    if (ext->bx1 > ext->bx0 && ext->by1 > ext->by0) {
        for (int32_t gx = ext->bx0; gx <= ext->bx1; ++gx) {
            float x0, y0, x1, y1;
            field_viewport_project(entity, (float)gx, (float)ext->by0, 0.0f, &x0, &y0);
            field_viewport_project(entity, (float)gx, (float)ext->by1, 0.0f, &x1, &y1);
            field_draw_segment_aa(layer, x0, y0, x1, y1, 1.0f, VP_GRID);
        }
        for (int32_t gy = ext->by0; gy <= ext->by1; ++gy) {
            float x0, y0, x1, y1;
            field_viewport_project(entity, (float)ext->bx0, (float)gy, 0.0f, &x0, &y0);
            field_viewport_project(entity, (float)ext->bx1, (float)gy, 0.0f, &x1, &y1);
            field_draw_segment_aa(layer, x0, y0, x1, y1, 1.0f, VP_GRID);
        }
    }

    /* Collect occupied cells inside the edit bounds. */
    VoxelWorld* w = field_viewport_world;
    ext->cell_count = 0;
    if (w) {
        for (int32_t z = ext->bz0; z < ext->bz1; ++z)
            for (int32_t y = ext->by0; y < ext->by1; ++y)
                for (int32_t x = ext->bx0; x < ext->bx1; ++x) {
                    if (!voxel_occupied(w, x, y, z)) continue;
                    if (ext->cell_count == ext->cell_cap) {
                        ext->cell_cap *= 2;
                        ext->cell = realloc(ext->cell, (size_t)ext->cell_cap * sizeof(VoxelCoord));
                        ext->key  = realloc(ext->key, (size_t)ext->cell_cap * sizeof(double));
                    }
                    const uint32_t i = ext->cell_count++;
                    ext->cell[i] = (VoxelCoord){ x, y, z };
                    /* Depth along the view ray (1, 1, 2*VS/ES); larger = nearer. */
                    ext->key[i] = (double)x + (double)y + (double)z * (2.0 * VP_VS / VP_ES);
                }
    }

    /* Painter's algorithm: far cells first. */
    if (ext->cell_count > 0) {
        uint32_t* order = malloc((size_t)ext->cell_count * sizeof(uint32_t));
        for (uint32_t i = 0; i < ext->cell_count; ++i) order[i] = i;
        field_viewport_sort_keys = ext->key;
        qsort(order, ext->cell_count, sizeof(uint32_t), field_viewport_idx_cmp);

        for (uint32_t oi = 0; oi < ext->cell_count; ++oi) {
            const uint32_t i = order[oi];
            const VoxelCoord c = ext->cell[i];
            const uint8_t mat = voxel_get(w, c.x, c.y, c.z);
            const uint32_t base = field_viewport_palette(mat);

            /* Visible faces: the +X/+Y/+Z faces whose neighbour cell is empty. */
            for (int face = 0; face < VP_FACE_LIMIT; ++face) {
                bool visible = false;
                switch (face) {
                    case VP_FACE_TOP: visible = !voxel_occupied(w, c.x, c.y, c.z + 1); break;
                    case VP_FACE_X:   visible = !voxel_occupied(w, c.x + 1, c.y, c.z); break;
                    case VP_FACE_Y:   visible = !voxel_occupied(w, c.x, c.y + 1, c.z); break;
                }
                if (!visible) continue;

                float p[4][2];
                switch (face) {
                    case VP_FACE_TOP:
                        field_viewport_project(entity, c.x,     c.y,     c.z + 1, &p[0][0], &p[0][1]);
                        field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[1][0], &p[1][1]);
                        field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                        field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
                        break;
                    case VP_FACE_X:
                        field_viewport_project(entity, c.x + 1, c.y,     c.z,     &p[0][0], &p[0][1]);
                        field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
                        field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                        field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[3][0], &p[3][1]);
                        break;
                    case VP_FACE_Y:
                        field_viewport_project(entity, c.x,     c.y + 1, c.z,     &p[0][0], &p[0][1]);
                        field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
                        field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                        field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
                        break;
                }
                const float shade = face == VP_FACE_TOP ? 1.0f : face == VP_FACE_X ? 0.78f : 0.58f;
                field_viewport_fill_quad(layer, ext, b, p, field_viewport_shade(base, shade), i, face);
            }
        }
        free(order);
    }

    /* Hover highlight: outline the hovered cell's three faces. */
    if (ext->hover_valid) {
        const VoxelCoord c = ext->hover;
        for (int face = 0; face < VP_FACE_LIMIT; ++face) {
            float p[4][2];
            switch (face) {
                case VP_FACE_TOP:
                    field_viewport_project(entity, c.x,     c.y,     c.z + 1, &p[0][0], &p[0][1]);
                    field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[1][0], &p[1][1]);
                    field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                    field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
                    break;
                case VP_FACE_X:
                    field_viewport_project(entity, c.x + 1, c.y,     c.z,     &p[0][0], &p[0][1]);
                    field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
                    field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                    field_viewport_project(entity, c.x + 1, c.y,     c.z + 1, &p[3][0], &p[3][1]);
                    break;
                case VP_FACE_Y:
                    field_viewport_project(entity, c.x,     c.y + 1, c.z,     &p[0][0], &p[0][1]);
                    field_viewport_project(entity, c.x + 1, c.y + 1, c.z,     &p[1][0], &p[1][1]);
                    field_viewport_project(entity, c.x + 1, c.y + 1, c.z + 1, &p[2][0], &p[2][1]);
                    field_viewport_project(entity, c.x,     c.y + 1, c.z + 1, &p[3][0], &p[3][1]);
                    break;
            }
            for (int e = 0; e < 4; ++e)
                field_draw_segment_aa(layer, p[e][0], p[e][1], p[(e + 1) & 3][0], p[(e + 1) & 3][1],
                                      0.75f, VP_HIGHLIGHT);
        }
    }

    /* This entity fills all of NG; re-flag every other entity so panels and
     * widgets drawn after it (higher node indices) are repainted on top in
     * the same field_draw_scene pass. */
    for (uint32_t n = 0; n < field->nodes; ++n) {
        if (!field->node[n].visible) continue;
        for (uint32_t i = 0; i < field->node[n].entities; ++i) {
            auto e = &field->node[n].at[i];
            if (e != entity) e->repaint = true;
        }
    }
    /* Keep this entity dirty. The viewport node's ST_NODE frame paints an
     * opaque grey panel over the whole NG layer whenever it repaints
     * (resize, FPS text tick, hit tests...), and this entity — drawn after the
     * frame within the same node — must redraw on top in the same pass or the
     * screen goes grey. field_draw_scene only runs when field->repaint is
     * set, so staying dirty costs nothing on unchanged frames. */
    entity->repaint = true;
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
    *out = ext->cell[ext->pick[li]];
    if (face) *face = ext->pick_face[li];
    return true;
}

/**
 * @brief Project a screen point onto the z = 0 ground plane (for placing a
 *        voxel where the cursor hits no existing voxel).
 * @return the ground cell (floored), regardless of occupancy.
 */
[[nodiscard]] static inline VoxelCoord field_viewport_pick_ground(const Entity* restrict entity,
                                                                 int sx, int sy) {
    const float ox = (float)entity->bounds.l + (float)entity->width * 0.5f;
    const float oy = (float)entity->bounds.t + (float)entity->height * 0.55f;
    const float u = ((float)sx - ox) / VP_HS;          /* = x - y          */
    const float s = ((float)sy - oy) / VP_VS;         /* = x + y  (z = 0) */
    const float x = (u + s) * 0.5f;
    const float y = (s - u) * 0.5f;
    return (VoxelCoord){ (int32_t)floorf(x), (int32_t)floorf(y), 0 };
}

/** @brief Add-offset for a picked face: the empty neighbouring cell. */
[[nodiscard]] static inline VoxelCoord field_viewport_face_offset(int face) {
    switch (face) {
        case VP_FACE_TOP: return (VoxelCoord){ 0, 0, 1 };
        case VP_FACE_X:   return (VoxelCoord){ 1, 0, 0 };
        case VP_FACE_Y:   return (VoxelCoord){ 0, 1, 0 };
        default:          return (VoxelCoord){ 0, 0, 0 };
    }
}

/** @brief Update the hover cell (host calls on cursor move over the viewport). */
static inline void field_viewport_hover(Entity* restrict entity, int sx, int sy) {
    auto ext = (Viewport*)entity->extension;
    VoxelCoord c;
    int face = -1;
    if (field_viewport_pick(entity, sx, sy, &c, &face)) {
        if (!ext->hover_valid || ext->hover.x != c.x || ext->hover.y != c.y ||
            ext->hover.z != c.z || ext->hover_face != face) {
            ext->hover = c;
            ext->hover_face = face;
            ext->hover_valid = true;
            entity->repaint = true;
        }
    } else if (ext->hover_valid) {
        ext->hover_valid = false;
        ext->hover_face = -1;
        entity->repaint = true;
    }
}
