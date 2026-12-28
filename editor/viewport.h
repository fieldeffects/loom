/**
 * @file editor/viewport.h
 * @brief Editor viewport — a field plugin sector (NOT part of the field core).
 *
 * Owns the fixed orthographic isometric VIEW (yaw, zoom, pan) and paints the
 * viewport's non-mesh chrome into the field layers: the background, the
 * z = 0 ground grid, the SDF-slice debug overlay and the hover marker.
 *
 * The WORLD ITSELF is no longer drawn here: the authoritative volume
 * (editor/sfield.h) is extracted to triangle meshes (editor/snets.h or
 * editor/dcon.h, switchable) and rendered either on the GPU
 * (editor/mesh_gpu.h, Vulkan) or, as a fallback, by the software rasteriser
 * (editor/meshsw.h) into this node's NG layer.
 * Both paths share the camera rows derived in meshsw.h.
 *
 * Isometric projection (AGENTS.md 5.1; scales aliased from the canonical
 * values below so picking and rendering can never drift apart):
 *
 *     screen_x = (world_x - world_y) * HS + ox
 *     screen_y = (world_x + world_y) * VS - world_z * ES + oy
 *
 * Usage:
 *     uint32_t t = field_viewport_register(field);
 *     SectorDescriptor d = { .id = UID, .type = t, .core_type = F_CT_STATIC,
 *                            .bounds = {0, 0, w, h} };
 *     fieldCreateEntity(viewport_node, &d);
 */
#pragma once

#include "../field/field.h"
#include "sfield.h"
#include "prof.h"

#include <math.h>
#include <string.h>

/** @brief Isometric projection scales (pixels per world unit). HS/VS/ES are
 *         chosen so the view-ray depth key x + y + (2*VS/ES)*z is exactly
 *         x+y+z. Pick math and projection share these definitions. */
#define VP_HS 12.0f
#define VP_VS 6.0f
#define VP_ES 12.0f

/* UI palette colours — sourced from editor/palette.scm (the dedicated s7
 * palette file) and applied at startup via field_viewport_set_palette().
 * The initialisers mirror palette.scm so a missing script still looks right.
 * Never hardcode a UI hex here — extend palette.scm instead. */
static uint32_t vp_col_background   = 0x141A1FFF;  /* pal-editor-bg */
static uint32_t vp_col_grid         = 0x2E3C43FF;  /* pal-grid (major grid lines) */
static uint32_t vp_col_grid_minor   = 0x232935FF;  /* pal-minor (unit grid lines) */
static uint32_t vp_col_highlight    = 0xC3E88DFF;  /* pal-green (hover marker) */
static uint32_t vp_col_slice_solid  = 0xF07178FF;  /* pal-red (SDF slice, solid = warm) */
static uint32_t vp_col_slice_empty  = 0x89DDFFFF;  /* pal-cyan (SDF slice, empty) */
static uint32_t vp_col_selection_fg = 0xFFFFFFFF;  /* pal-selection-foreground */
static uint32_t vp_col_marker       = 0x009688FF;  /* pal-accent (non-selected light markers) */
static uint32_t vp_col_axis_x       = 0xF07178FF;  /* pal-axis-x (X coordinate-axis marker) */
static uint32_t vp_col_axis_y       = 0xC3E88DFF;  /* pal-axis-y (Y coordinate-axis marker) */
static uint32_t vp_col_axis_z       = 0x82AAFFFF;  /* pal-axis-z (Z coordinate-axis marker) */

/** @brief Apply the palette (values read from editor/palette.scm). */
static inline void field_viewport_set_palette(uint32_t background, uint32_t grid,
                                               uint32_t grid_minor, uint32_t highlight,
                                               uint32_t slice_solid, uint32_t slice_empty,
                                               uint32_t selection_fg, uint32_t marker) {
    vp_col_background   = background;
    vp_col_grid         = grid;
    vp_col_grid_minor   = grid_minor;
    vp_col_highlight    = highlight;
    vp_col_slice_solid  = slice_solid;
    vp_col_slice_empty  = slice_empty;
    vp_col_selection_fg = selection_fg;
    vp_col_marker       = marker;
}

/** @brief Multiply the RGB channels of a 0xRRGGBBAA colour, keep alpha. */
[[nodiscard]] static inline uint32_t field_viewport_shade(uint32_t c, float f) {
    uint32_t r = (uint32_t)(((c >> 24) & 0xFF) * f) & 0xFF;
    uint32_t g = (uint32_t)(((c >> 16) & 0xFF) * f) & 0xFF;
    uint32_t b = (uint32_t)(((c >>  8) & 0xFF) * f) & 0xFF;
    return (r << 24) | (g << 16) | (b << 8) | (c & 0xFF);
}

/** @brief Voxel-wireframe overlay opacity (VOX OPACITY slider, 0..255).
 *  Default 0x80 = 50%. Part of the full-redraw signature (Viewport.sig_voxa),
 *  so changing it restamps FG. 0 = overlay hidden (not drawn at all). */
static uint8_t field_viewport_voxw_alpha = 0x80;

/** @brief HSV -> 0xRRGGBBAA (h in degrees, s/v in 0..1, alpha 0xFF). Used for
 *  the computed voxel-wireframe z-gradient — not a palette constant. */
[[nodiscard]] static inline uint32_t field_viewport_hsv(float h, float s, float v) {
    h = fmodf(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    const float c = v * s;
    const float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    const float m = v - c;
    float r, g, b;
    if      (h <  60.0f) { r = c; g = x; b = 0.0f; }
    else if (h < 120.0f) { r = x; g = c; b = 0.0f; }
    else if (h < 180.0f) { r = 0.0f; g = c; b = x; }
    else if (h < 240.0f) { r = 0.0f; g = x; b = c; }
    else if (h < 300.0f) { r = x; g = 0.0f; b = c; }
    else                 { r = c; g = 0.0f; b = x; }
    const uint32_t R = (uint32_t)(fminf(fmaxf(r + m, 0.0f), 1.0f) * 255.0f + 0.5f);
    const uint32_t G = (uint32_t)(fminf(fmaxf(g + m, 0.0f), 1.0f) * 255.0f + 0.5f);
    const uint32_t B = (uint32_t)(fminf(fmaxf(b + m, 0.0f), 1.0f) * 255.0f + 0.5f);
    return (R << 24) | (G << 16) | (B << 8) | 0xFFu;
}

/** @brief Voxel-wireframe colour for world layer z: a hue ramp over the whole
 *  workspace height (red at the floor -> magenta at the ceiling, 300 deg
 *  sweep), so each z layer reads as its own colour. Alpha comes from
 *  field_viewport_voxw_alpha (the VOX OPACITY slider; default 0x80 = 50%). */
[[nodiscard]] static inline uint32_t field_viewport_z_color(const SField* restrict f, int32_t z) {
    const int32_t hgt = f->bmax.z - f->bmin.z;
    const float t = hgt > 1 ? (float)(z - f->bmin.z) / (float)(hgt - 1) : 0.0f;
    return (field_viewport_hsv(300.0f * t, 0.85f, 1.0f) & 0xFFFFFF00u) | field_viewport_voxw_alpha;
}

/** @brief Debug render modes for the mesh paths (toolbar VIEW cycles these). */
typedef enum {
    VP_MODE_LIT = 0,      ///< lit + shadowed (default)
    VP_MODE_WIREFRAME,    ///< mesh edges only
    VP_MODE_NORMALS,      ///< RGB normals
    VP_MODE_MATERIAL,     ///< flat material ids
    VP_MODE_SDF,          ///< SDF slice overlay (software, this file)
    VP_MODE_DIRTY,        ///< flash remeshed chunks
    VP_MODE_LIMIT
} VpDebugMode;

/** @brief Extension data for viewport entities. */
typedef struct Viewport {
    /* View transform (editor camera): yaw rotation around the world origin,
     * uniform zoom, screen-space pan. Applied by field_viewport_project;
     * the mesh renderers derive their camera from the same values
     * (editor/meshsw.h). */
    float rot;             ///< Yaw angle (radians).
    float zoom;            ///< Uniform scale (> 0).
    float pan_x, pan_y;    ///< Screen-space pan offset (pixels).
    float reserved_left;   ///< Width of the left panel column (px): fit/centering
                           ///< skip it, so the scene centres in the VISIBLE area
                           ///< right of the panels (host sets it once at startup).

    /* Workspace bounds (inclusive min, exclusive max) — grid extent; the
     * volume clips edits to these. */
    int32_t bx0, by0, bz0, bx1, by1, bz1;

    /* Hover marker: a small world-space cross at the picked surface point. */
    float    hover_x, hover_y, hover_z;
    bool     hover_valid;
    uint32_t hover_px_l, hover_px_t, hover_px_r, hover_px_b;  ///< last FG stamp
    bool     hover_px_valid;

    /* Debug mode (VP_MODE_*): SDF-slice overlay is drawn by this plugin;
     * the mesh renderers read the same value. The slice height follows the
     * last hover/edit z. */
    int32_t mode;
    float   slice_z;

    /* Voxel-wireframe overlay (mesh widget's hexagon-3d toggle): when on,
     * every occupied cell's camera-facing edges are drawn as WIREFRAME into
     * FG — on top of the mesh, in EVERY view mode (not a mode of its own). */
    bool voxel_wire;

    /* Scene signature of the last FULL NG draw (background + grid + slice).
     * Unchanged view + unchanged mode + unchanged volume => skip the NG
     * rebuild entirely (the volume revision is part of the signature so a
     * brush edit forces the software mesh overlay to redraw). */
    bool     sig_valid;
    uint32_t sig_w, sig_h;
    float    sig_rot, sig_zoom, sig_pan_x, sig_pan_y;
    int32_t  sig_mode;
    float    sig_slice_z;
    bool     sig_voxw;
    uint8_t  sig_voxa;   ///< voxel-wire alpha seen at last full redraw
    uint64_t sig_rev;
    uint64_t sig_tex;    ///< albedo-texture generation seen at last full redraw
} Viewport;

/** @brief The registered sector type id. */
static uint32_t field_viewport_type = FIELD_SECTOR_INVALID;

/** @brief Wheel handler (defined below; registered in field_viewport_register). */
static inline void field_viewport_scroll(Entity* restrict, int, int);

/** @brief The single viewport entity (set at create). */
static Entity* field_viewport_entity = nullptr;
/** @brief The bound volume (SDF-slice debug view reads it; set by the host). */
static SField* field_viewport_volume = nullptr;

/** @brief Bind the volume this viewport displays (slice debug view). */
static inline void field_viewport_bind_volume(SField* v) { field_viewport_volume = v; }

/** @brief The registered viewport entity, or nullptr. */
[[nodiscard]] static inline Entity* field_viewport_get(void) { return field_viewport_entity; }

/** @brief Cached view transform: cosf/sinf(rot) and the projection origin,
 *         computed ONCE per draw instead of per projected point. */
typedef struct {
    float c, s;       ///< cos/sin of ext->rot
    float zoom;      ///< ext->zoom
    float ox, oy;     ///< projection origin: viewport centre + pan
} ViewTrig;

/**
 * @brief Software mesh-overlay hook (host-set). When non-null it is called
 *        at the end of the viewport's full NG rebuild — the software raster
 *        (editor/meshsw.h) draws the extracted meshes here, clamped to the
 *        viewport bounds, so panels drawn later in NG keep their pixels.
 *        The GPU mesh path leaves this null and composites on-device.
 */
static void (*field_viewport_mesh_sw)(Frame* restrict layer, const ltrb32u* restrict bounds,
                                      const ViewTrig* restrict vt);

/** @brief Albedo-texture generation counter: the host bumps it whenever the
 *  mesh texture changes (TEXTURE checkbox), so the viewport's full-redraw
 *  signature notices and the software mesh overlay is re-rasterized. */
static uint64_t field_viewport_tex_gen;

/** @brief Host hook: material id -> 0xRRGGBBAA colour (used by the software
 *         mesh raster). Null = fall back to vp_col_highlight. */
static uint32_t (*field_viewport_mat_color)(uint8_t mat);

static inline void field_viewport_trig(const Entity* restrict e, ViewTrig* restrict t) {
    const auto ext = (const Viewport*)e->extension;
    t->c    = cosf(ext->rot);
    t->s    = sinf(ext->rot);
    t->zoom = ext->zoom;
    t->ox   = (float)e->bounds.l + (float)e->width * 0.5f + ext->pan_x;
    t->oy   = (float)e->bounds.t + (float)e->height * 0.55f + ext->pan_y;
}

/** @brief Project with a cached ViewTrig (hot path). */
static inline void field_viewport_project_t(const ViewTrig* restrict t,
                                            float wx, float wy, float wz,
                                            float* restrict sx, float* restrict sy) {
    const float rx = (wx * t->c - wy * t->s) * t->zoom;
    const float ry = (wx * t->s + wy * t->c) * t->zoom;
    const float rz = wz * t->zoom;
    *sx = (rx - ry) * VP_HS + t->ox;
    *sy = (rx + ry) * VP_VS - rz * VP_ES + t->oy;
}

/** @brief Project a world point to viewport float pixels (cold path). */
static inline void field_viewport_project(const Entity* restrict e,
                                          float wx, float wy, float wz,
                                          float* restrict sx, float* restrict sy) {
    ViewTrig t;
    field_viewport_trig(e, &t);
    field_viewport_project_t(&t, wx, wy, wz, sx, sy);
}

/** @brief Fraction of the viewport kept as border when fit-to-grid zooming. */
#define VP_FIT_MARGIN 0.9f

/**
 * @brief Set ext->zoom so the whole workspace grid (the z = 0 plane over
 *        bx0..bx1 x by0..by1) fits inside the viewport bounds, with
 *        VP_FIT_MARGIN of border. Computed from the projected AABB of the four
 *        workspace corners at the current yaw (zoom 1). Never zooms in past
 *        1 (pixel-crisp); only shrinks. Call once at startup. Returns zoom.
 */
static inline float field_viewport_fit_grid(Entity* restrict e) {
    auto ext = (Viewport*)e->extension;
    const float c = cosf(ext->rot), s = sinf(ext->rot);
    const float xs[2] = { (float)ext->bx0, (float)ext->bx1 };
    const float ys[2] = { (float)ext->by0, (float)ext->by1 };
    float minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) {
            const float rx = xs[i] * c - ys[j] * s;      /* zoom 1 */
            const float ry = xs[i] * s + ys[j] * c;
            const float sx = (rx - ry) * VP_HS;
            const float sy = (rx + ry) * VP_VS;         /* z = 0 */
            if (sx < minx) minx = sx;
            if (sx > maxx) maxx = sx;
            if (sy < miny) miny = sy;
            if (sy > maxy) maxy = sy;
        }
    const float gw = maxx - minx, gh = maxy - miny;
    /* fit into the VISIBLE viewport: full height, width minus the reserved
     * left panel column (reserved_left, set by the host) */
    const float vis_w = e->width  > (uint32_t)ext->reserved_left ? (float)e->width  - ext->reserved_left : 1.0f;
    const float vis_h = e->height > 0 ? (float)e->height : 1.0f;
    float z = 1.0f;
    if (gw > 1e-6f && gh > 1e-6f)
        z = fminf(vis_w / gw, vis_h / gh) * VP_FIT_MARGIN;
    if (z > 1.0f) z = 1.0f;
    if (z < 0.01f) z = 0.01f;
    ext->zoom = z;
    return z;
}

/* --- sector handlers ------------------------------------------------------- */

static void* field_viewport_create(Entity* restrict entity, const SectorDescriptor* d) {
    (void)d;
    auto ext = (Viewport*)calloc(1, sizeof(Viewport));
    ext->bx0 = -64; ext->by0 = -64; ext->bz0 = 0;
    ext->bx1 =  64; ext->by1 =  64; ext->bz1 = 48;
    ext->hover_valid = false;
    ext->rot = 0.0f;
    ext->zoom = 1.0f;
    ext->pan_x = 0.0f;
    ext->pan_y = 0.0f;
    ext->reserved_left = 0.0f;
    ext->mode = VP_MODE_LIT;
    ext->slice_z = 8.0f;
    field_viewport_entity = entity;
    return ext;
}

static void field_viewport_free(Entity* restrict entity) {
    (void)entity;
    if (field_viewport_entity == entity) field_viewport_entity = nullptr;
}

/** @brief Resize the viewport entity (window resize). */
static inline void field_viewport_set_size(Entity* restrict entity, uint32_t w, uint32_t h) {
    entity->width = w;
    entity->height = h;
    entity->bounds.r = entity->bounds.l + w - 1;   /* ltrb r/b are inclusive */
    entity->bounds.b = entity->bounds.t + h - 1;
    entity->repaint = true;
}

static void field_viewport_init(Entity* restrict entity) {
    field_viewport_set_size(entity, entity->width, entity->height);
}

/** @brief Fast filled rect: one dirty-mark + direct row writes. */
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

/** @brief Fast 1px line (DDA over the segment length, direct writes). */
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
    const int32_t l = (int32_t)floorf(fminf(x0, x1)) - 1;
    const int32_t t = (int32_t)floorf(fminf(y0, y1)) - 1;
    const int32_t r = (int32_t)ceilf(fmaxf(x0, x1)) + 1;
    const int32_t bb = (int32_t)ceilf(fmaxf(y0, y1)) + 1;
    field_frame_mark(frame, l, t, r, bb);
}

/** @brief Like field_viewport_draw_line, but skips pixels whose SN stencil
 *  value differs from @p sn_id — used for viewport-scene overlays (voxel
 *  wireframe) that must stay OUT of panel rects: the SN layer holds the
 *  topmost node's index per pixel, so clipping to the viewport node's id
 *  keeps the overlay inside the scene area even though the viewport entity
 *  spans the whole window. */
static void field_viewport_draw_line_sn(Frame* restrict frame, const ltrb32u* restrict b,
                                        const Frame* restrict sn, uint32_t sn_id,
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
        if ((uint32_t)px < frame->width && (uint32_t)py < frame->height &&
            (uint32_t)px < sn->width && (uint32_t)py < sn->height &&
            field_frame_get(sn, (uint32_t)px, (uint32_t)py) == sn_id)
            frame->data[(uint32_t)py * w + (uint32_t)px] = colour;
    }
    const int32_t l = (int32_t)floorf(fminf(x0, x1)) - 1;
    const int32_t t = (int32_t)floorf(fminf(y0, y1)) - 1;
    const int32_t r = (int32_t)ceilf(fmaxf(x0, x1)) + 1;
    const int32_t bb = (int32_t)ceilf(fmaxf(y0, y1)) + 1;
    field_frame_mark(frame, l, t, r, bb);
}

/** @brief Fill one convex quad (4 screen points) with a flat colour — the
 *         SDF-slice overlay's cell squares and the voxel-view cube faces.
 *         Scanline and x ranges are rounded OUTWARD (floor/ceil): adjacent
 *         quads sharing an edge then overlap by a pixel instead of leaving
 *         the edge pixels uncovered — with inward rounding, the corner
 *         where four voxel faces meet stayed background (a black dot).
 *         The 1 px overdraw is harmless: callers paint far-to-near, so the
 *         nearer quad wins. */
static void field_viewport_fill_quad(Frame* restrict frame, const ltrb32u* restrict bounds,
                                    const float p[4][2], uint32_t colour) {
    float miny = p[0][1], maxy = p[0][1];
    for (int i = 1; i < 4; ++i) {
        if (p[i][1] < miny) miny = p[i][1];
        if (p[i][1] > maxy) maxy = p[i][1];
    }
    int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (y0 < (int)bounds->t) y0 = (int)bounds->t;
    if (y1 > (int)bounds->b) y1 = (int)bounds->b;

    for (int y = y0; y <= y1; ++y) {
        const float yc = (float)y + 0.5f;
        float xmin = 1e30f, xmax = -1e30f;
        for (int i = 0; i < 4; ++i) {
            const float* a = p[i];
            const float* bb2 = p[(i + 1) & 3];
            const float dy = bb2[1] - a[1];
            if (dy == 0.0f) continue;
            const float t = (yc - a[1]) / dy;
            if (t < 0.0f || t > 1.0f) continue;
            const float x = a[0] + t * (bb2[0] - a[0]);
            if (x < xmin) xmin = x;
            if (x > xmax) xmax = x;
        }
        if (xmax < xmin) continue;
        int x0i = (int)floorf(xmin), x1i = (int)ceilf(xmax);
        if (x0i < (int)bounds->l) x0i = (int)bounds->l;
        if (x1i > (int)bounds->r) x1i = (int)bounds->r;
        if (x0i > x1i) continue;
        uint32_t* restrict row = frame->data + (uint32_t)y * frame->width;
        for (int x = x0i; x <= x1i; ++x) row[x] = colour;
    }
}

/**
 * @brief SDF-slice debug overlay: coloured cell squares on the z plane at
 *        ext->slice_z, tinted by the signed distance (solid side warm,
 *        empty side cool, saturated near the iso-zero). Drawn from the
 *        bound volume directly (derived view, never authoritative).
 */
static void field_viewport_draw_slice(Viewport* restrict ext, Frame* restrict layer,
                                     const ltrb32u* restrict b, const ViewTrig* restrict vt) {
    SField* f = field_viewport_volume;
    if (!f || !f->chunk_count) return;
    const int32_t slice_z = (int32_t)floorf(ext->slice_z);
    const float band = 6.0f;
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) {
        const SFCoord cc = f->ccoord[ci];
        const int32_t lz = slice_z - cc.z;
        if (lz < 0 || lz >= (int32_t)f->chunk) continue;
        const SFieldChunk* ch = &f->chunks[ci];
        for (int32_t ly = 0; ly < (int32_t)f->chunk; ++ly)
            for (int32_t lx = 0; lx < (int32_t)f->chunk; ++lx) {
                const float s = ch->sdf[sfield_local_index(f, lx, ly, lz)];
                if (s < -band || s > band) continue;
                const float t = 1.0f - fabsf(s) / band;   /* 1 at iso-zero */
                uint32_t col;
                if (s < 0.0f) col = field_viewport_shade(vp_col_slice_solid, 0.35f + 0.65f * t);
                else           col = field_viewport_shade(vp_col_slice_empty, 0.35f + 0.65f * t);
                const float wx = (float)(cc.x + lx), wy = (float)(cc.y + ly), wz = ext->slice_z;
                float p[4][2];
                field_viewport_project_t(vt, wx,     wy,     wz, &p[0][0], &p[0][1]);
                field_viewport_project_t(vt, wx + 1, wy,     wz, &p[1][0], &p[1][1]);
                field_viewport_project_t(vt, wx + 1, wy + 1, wz, &p[2][0], &p[2][1]);
                field_viewport_project_t(vt, wx,     wy + 1, wz, &p[3][0], &p[3][1]);
                field_viewport_fill_quad(layer, b, p, col);
            }
    }
}

/** @brief One occupied cell queued for the voxel view: world cell + the
 *         view-depth key used to sort far-to-near. */
typedef struct { float d; int32_t x, y, z; uint8_t mat; } VxCell;

static int vxcell_cmp(const void* a, const void* b) {
    const float da = ((const VxCell*)a)->d, db = ((const VxCell*)b)->d;
    return da < db ? -1 : (da > db ? 1 : 0);
}

/**
 * @brief Voxel-WIREFRAME overlay (Viewport.voxel_wire, the mesh widget's
 *        hexagon-3d toggle): every occupied cell (sdf < 0) is drawn as the
 *        EDGES of its three CAMERA-FACING faces (picked from the view axis
 *        for the current yaw), and only where the neighbour across the face
 *        is empty (hidden-line culling, so interior cells draw nothing).
 *        Unlike the old VP_MODE_VOXELS view this is an OVERLAY: it draws into
 *        FG, on top of the mesh, in EVERY view mode — the main view keeps
 *        rendering underneath. Cells are gathered and sorted by the
 *        view-depth key
 *            d = wx*(c+s) + wy*(c-s) + wz        (c/s = cos/sin of ext->rot)
 *        which is the projection's null direction rotated back to world
 *        space — correct for ANY yaw. Edges are drawn with a per-LAYER colour
 *        gradient along z (field_viewport_z_color: hue ramp over the workspace
 *        height), dimmed per face axis for depth, so each z layer is visually
 *        distinct. Derived view over the bound volume.
 *
 *        The edges are SN-CLIPPED to the viewport node (@p sn / @p sn_id):
 *        the viewport entity spans the whole window, but the wire must stay
 *        inside the scene area — over panel rects the SN holds the panel's
 *        node id, so those pixels are skipped and the overlay never paints
 *        over the GUI widgets/panel backgrounds. */
static void field_viewport_draw_voxel_wire(Viewport* restrict ext, Frame* restrict layer,
                                           const ltrb32u* restrict b, const ViewTrig* restrict vt,
                                           const Frame* restrict sn, uint32_t sn_id) {
    SField* f = field_viewport_volume;
    if (!f || !f->chunk_count) return;
    (void)ext;
    /* all six cube faces: corner offsets + outward normal */
    static const int faces[6][4][3] = {
        { {0,0,1},{1,0,1},{1,1,1},{0,1,1} },   /* +Z */
        { {0,0,0},{1,0,0},{1,1,0},{0,1,0} },   /* -Z */
        { {1,0,0},{1,1,0},{1,1,1},{1,0,1} },   /* +X */
        { {0,0,0},{0,1,0},{0,1,1},{0,0,1} },   /* -X */
        { {0,1,0},{1,1,0},{1,1,1},{0,1,1} },   /* +Y */
        { {0,0,0},{1,0,0},{1,0,1},{0,0,1} },   /* -Y */
    };
    static const int fnorm[6][3] = {
        {0,0,1},{0,0,-1},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0}
    };
    static const float shade_axis[3] = { 0.78f, 0.60f, 1.0f };   /* x, y, z faces */

    /* view axis in world space: null direction (1,1,1) in rotated space,
     * rotated back by -rot; the three faces with the largest dot are the
     * camera-facing ones */
    const float fx = vt->c + vt->s, fy = vt->c - vt->s, fz = 1.0f;
    float dot[6];
    for (int i = 0; i < 6; ++i)
        dot[i] = (float)fnorm[i][0] * fx + (float)fnorm[i][1] * fy + (float)fnorm[i][2] * fz;
    int vis[3];
    for (int k = 0; k < 3; ++k) {
        int bi = 0;
        for (int i = 1; i < 6; ++i) if (dot[i] > dot[bi]) bi = i;
        vis[k] = bi;
        dot[bi] = -1e30f;
    }

    /* gather occupied cells with their depth key */
    static VxCell* cells = nullptr;
    static uint32_t cap = 0;
    uint32_t n = 0;
    for (uint32_t ci = 0; ci < f->chunk_count; ++ci) {
        const SFCoord cc = f->ccoord[ci];
        const SFieldChunk* ch = &f->chunks[ci];
        for (int32_t lz = 0; lz < (int32_t)f->chunk; ++lz)
            for (int32_t ly = 0; ly < (int32_t)f->chunk; ++ly)
                for (int32_t lx = 0; lx < (int32_t)f->chunk; ++lx) {
                    const uint32_t idx = sfield_local_index(f, lx, ly, lz);
                    if (ch->sdf[idx] >= 0.0f) continue;
                    if (n == cap) {
                        const uint32_t nc = cap ? cap * 2 : 4096;
                        VxCell* nb = realloc(cells, (size_t)nc * sizeof(VxCell));
                        if (!nb) return;   /* OOM: draw nothing rather than crash */
                        cells = nb;
                        cap = nc;
                    }
                    const int32_t wx = cc.x + lx, wy = cc.y + ly, wz = cc.z + lz;
                    cells[n++] = (VxCell){ (float)wx * fx + (float)wy * fy + (float)wz * fz,
                                           wx, wy, wz, ch->mat[idx] };
                }
    }
    /* far-to-near so nearer cells overdraw correctly at any yaw */
    qsort(cells, n, sizeof(VxCell), vxcell_cmp);

    for (uint32_t i = 0; i < n; ++i) {
        const VxCell* c = &cells[i];
        const float wx = (float)c->x, wy = (float)c->y, wz = (float)c->z;
        const uint32_t base = field_viewport_z_color(f, c->z);   /* z-layer gradient */
        for (int k = 0; k < 3; ++k) {
            const int fi = vis[k];
            /* hidden-line cull: neighbour across this face occupied? */
            if (sfield_get_sdf(f, c->x + fnorm[fi][0], c->y + fnorm[fi][1],
                               c->z + fnorm[fi][2]) < 0.0f)
                continue;
            const int ax = fnorm[fi][0] != 0 ? 0 : (fnorm[fi][1] != 0 ? 1 : 2);
            float p[4][2];
            for (int j = 0; j < 4; ++j)
                field_viewport_project_t(vt,
                    wx + (float)faces[fi][j][0],
                    wy + (float)faces[fi][j][1],
                    wz + (float)faces[fi][j][2],
                    &p[j][0], &p[j][1]);
            /* wireframe: the face's four edges (shared edges just overdraw) */
            const uint32_t col = field_viewport_shade(base, shade_axis[ax]);
            for (int j = 0; j < 4; ++j) {
                const int j2 = (j + 1) & 3;
                field_viewport_draw_line_sn(layer, b, sn, sn_id,
                                            p[j][0], p[j][1], p[j2][0], p[j2][1], col);
            }
        }
    }
}

/**
 * @brief Sector draw: background + ground grid into NG, the SDF-slice debug
 *        overlay when the mode is active, the mesh overlay in every mode,
 *        then FG (rebuilt on full draws): the voxel-wireframe overlay when
 *        enabled + the hover marker (tracked dirty rect — hover-only repaints
 *        stay cheap). The mesh renderers composite the world itself over NG.
 *
 *         A repaint whose scene signature matches the last full draw skips
 *         the NG rebuild — plain mouse movement must not cost a fullscreen
 *         redraw + upload.
 */
static void field_viewport_draw(Entity* restrict entity) {
    auto field = entity->parent->parent;
    auto ext = (Viewport*)entity->extension;
    Frame* restrict layer = field->layer[NG];
    const ltrb32u* restrict b = &entity->bounds;

    ViewTrig vt;
    field_viewport_trig(entity, &vt);

    const uint64_t vol_rev = field_viewport_volume ? field_viewport_volume->revision : 0;
    const bool full = !ext->sig_valid ||
                      ext->sig_w != entity->width || ext->sig_h != entity->height ||
                      ext->sig_rot != ext->rot || ext->sig_zoom != ext->zoom ||
                      ext->sig_pan_x != ext->pan_x || ext->sig_pan_y != ext->pan_y ||
                      ext->sig_mode != ext->mode || ext->sig_slice_z != ext->slice_z ||
                      ext->sig_voxw != ext->voxel_wire ||
                      ext->sig_voxa != field_viewport_voxw_alpha ||
                      ext->sig_rev != vol_rev ||
                      ext->sig_tex != field_viewport_tex_gen;

    if (full) {
        ext->sig_valid  = true;
        ext->sig_w      = entity->width;
        ext->sig_h      = entity->height;
        ext->sig_rot    = ext->rot;
        ext->sig_zoom   = ext->zoom;
        ext->sig_pan_x  = ext->pan_x;
        ext->sig_pan_y  = ext->pan_y;
        ext->sig_mode   = ext->mode;
        ext->sig_slice_z = ext->slice_z;
        ext->sig_voxw   = ext->voxel_wire;
        ext->sig_voxa   = field_viewport_voxw_alpha;
        ext->sig_rev    = vol_rev;
        ext->sig_tex    = field_viewport_tex_gen;

        { LOOM_ZONE("vp:bg_grid");
        field_viewport_fill_rect(layer, b, vp_col_background);

        /* Ground grid on the z = 0 plane (no picking). MAJOR lines only —
         * every 4th cell edge in the stronger grid colour; the minor unit
         * lines are gone (the voxel wireframe overlay already shows the
         * per-cell structure when enabled). */
        if (ext->bx1 > ext->bx0 && ext->by1 > ext->by0) {
            for (int32_t gx = ext->bx0; gx <= ext->bx1; ++gx) {
                if (gx % 4 != 0) continue;   /* major every 4th, no minor lines */
                float x0, y0, x1, y1;
                field_viewport_project_t(&vt, (float)gx, (float)ext->by0, 0.0f, &x0, &y0);
                field_viewport_project_t(&vt, (float)gx, (float)ext->by1, 0.0f, &x1, &y1);
                field_viewport_draw_line(layer, b, x0, y0, x1, y1, vp_col_grid);
            }
            for (int32_t gy = ext->by0; gy <= ext->by1; ++gy) {
                if (gy % 4 != 0) continue;
                float x0, y0, x1, y1;
                field_viewport_project_t(&vt, (float)ext->bx0, (float)gy, 0.0f, &x0, &y0);
                field_viewport_project_t(&vt, (float)ext->bx1, (float)gy, 0.0f, &x1, &y1);
                field_viewport_draw_line(layer, b, x0, y0, x1, y1, vp_col_grid);
            }
        }
        LOOM_ZONE_END(); }

        /* SDF-slice debug overlay (only in that mode). */
        if (ext->mode == VP_MODE_SDF)
            field_viewport_draw_slice(ext, layer, b, &vt);

        /* Software mesh overlay (host hook; null on the GPU path). Drawn in
         * EVERY mode — the voxel wireframe is an FG overlay, not a mode. */
        if (field_viewport_mesh_sw)
            field_viewport_mesh_sw(layer, b, &vt);

        /* FG is rebuilt on every full draw: clear the viewport's rect, then
         * stamp the voxel-wireframe overlay on top of everything (all modes;
         * skipped entirely at opacity 0). The overlay is SN-clipped to the
         * viewport node so it never covers panel widgets/backgrounds. */
        {
            Frame* hlayer = field->layer[FG];
            field_draw_ltrb_f(hlayer, b, 0);
            if (ext->voxel_wire && field_viewport_voxw_alpha > 0)
                field_viewport_draw_voxel_wire(ext, hlayer, b, &vt,
                                               field->layer[SN],
                                               (uint32_t)entity->parent->index);
        }
    }

    /* Hover marker (world-space cross at the picked surface point). Drawn into
     * TL — ABOVE FG — so its erase/redraw cycle on every mouse move never
     * punches holes into the FG voxel-wire overlay (layers are persistent;
     * an FG erase would only be repaired by the next full viewport redraw). */
    { LOOM_ZONE("vp:hover");
    Frame* hlayer = field->layer[TL];
    if (ext->hover_px_valid) {
        const ltrb32u old = { ext->hover_px_l, ext->hover_px_t, ext->hover_px_r, ext->hover_px_b };
        field_draw_ltrb_f(hlayer, &old, 0);
        ext->hover_px_valid = false;
    }
    if (ext->hover_valid) {
        const float hx = ext->hover_x, hy = ext->hover_y, hz = ext->hover_z;
        const float r = 0.8f;   /* marker arm length, world units */
        float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
        for (int axis = 0; axis < 3; ++axis) {
            float ax0 = hx, ay0 = hy, az0 = hz;
            float ax1 = hx, ay1 = hy, az1 = hz;
            if (axis == 0) { ax0 -= r; ax1 += r; }
            if (axis == 1) { ay0 -= r; ay1 += r; }
            if (axis == 2) { az0 -= r; az1 += r; }
            float sx0, sy0, sx1, sy1;
            field_viewport_project_t(&vt, ax0, ay0, az0, &sx0, &sy0);
            field_viewport_project_t(&vt, ax1, ay1, az1, &sx1, &sy1);
            field_viewport_draw_line(hlayer, b, sx0, sy0, sx1, sy1, vp_col_highlight);
            if (fminf(sx0, sx1) < minx) minx = fminf(sx0, sx1);
            if (fminf(sy0, sy1) < miny) miny = fminf(sy0, sy1);
            if (fmaxf(sx0, sx1) > maxx) maxx = fmaxf(sx0, sx1);
            if (fmaxf(sy0, sy1) > maxy) maxy = fmaxf(sy0, sy1);
        }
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
    LOOM_ZONE_END(); }

    /* Re-flag nodes drawn after this one (panels/widgets on top) only when
     * NG was actually rebuilt (same reasoning as the old face renderer). */
    if (full) {
        const uint32_t self_n = (uint32_t)(entity->parent - field->node);
        for (uint32_t n = self_n + 1; n < field->nodes; ++n) {
            if (!field->node[n].visible) continue;
            for (uint32_t i = 0; i < field->node[n].entities; ++i)
                field->node[n].at[i].repaint = true;
        }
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
        .set    = nullptr,
        .draw   = field_viewport_draw,
        .scroll = field_viewport_scroll,
    };
    field_viewport_type = field_register_sector(&h);
    return field_viewport_type;
}

/* --- hover marker (called by the host after a mesh pick) -------------------- */

/** @brief Wheel over the viewport: in SDF-slice mode, move the slice plane
 *         (wheel up = higher z), clamped to the bound volume. No-op in other
 *         modes. */
static inline void field_viewport_scroll(Entity* restrict entity, int dx, int dy) {
    (void)dx;
    auto ext = (Viewport*)entity->extension;
    if (ext->mode != VP_MODE_SDF) return;
    float nz = ext->slice_z + (float)dy;
    if (field_viewport_volume) {
        const float zlo = (float)field_viewport_volume->bmin.z;
        const float zhi = (float)(field_viewport_volume->bmax.z - 1);
        if (nz < zlo) nz = zlo;
        if (nz > zhi) nz = zhi;
    }
    if (nz == ext->slice_z) return;
    ext->slice_z = nz;
    entity->repaint = true;
    entity->parent->parent->repaint = true;
}

/** @brief Set the hover cross to a world point (or hide it). */
static inline void field_viewport_set_hover(Entity* restrict entity, bool valid,
                                            float x, float y, float z) {
    auto ext = (Viewport*)entity->extension;
    const bool changed = valid != ext->hover_valid ||
                         (valid && (ext->hover_x != x || ext->hover_y != y || ext->hover_z != z));
    if (!changed) return;
    ext->hover_valid = valid;
    if (valid) {
        ext->hover_x = x;
        ext->hover_y = y;
        ext->hover_z = z;
    }
    entity->repaint = true;
    entity->parent->parent->repaint = true;
}

/** @brief Hide the hover cross. */
static inline void field_viewport_hover_clear(Entity* restrict entity) {
    auto ext = (Viewport*)entity->extension;
    if (ext->hover_valid)
        field_viewport_set_hover(entity, false, 0.0f, 0.0f, 0.0f);
}

/**
 * @brief Project a screen point onto the horizontal plane at world height
 *        @p z (inverse of field_viewport_project for a fixed z). Used for
 *        grid-hover when no mesh is hit.
 */
[[nodiscard]] static inline void field_viewport_pick_plane(const Entity* restrict entity,
                                                           int sx, int sy, int32_t z,
                                                           float* restrict wx, float* restrict wy) {
    const auto ext = (const Viewport*)entity->extension;
    const float ox = (float)entity->bounds.l + (float)entity->width * 0.5f + ext->pan_x;
    const float oy = (float)entity->bounds.t + (float)entity->height * 0.55f + ext->pan_y;
    const float rz = (float)z * ext->zoom;
    const float u = ((float)sx - ox) / VP_HS;                 /* = rx - ry         */
    const float s = (((float)sy - oy) + rz * VP_ES) / VP_VS;  /* = rx + ry at z    */
    const float rx = (u + s) * 0.5f;
    const float ry = (s - u) * 0.5f;
    const float c = cosf(ext->rot), sn = sinf(ext->rot);
    *wx = (rx * c + ry * sn) / ext->zoom;
    *wy = (-rx * sn + ry * c) / ext->zoom;
}
