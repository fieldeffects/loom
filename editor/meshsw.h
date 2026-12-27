/**
 * @file editor/meshsw.h
 * @brief Shared camera math, the software mesh rasteriser, and mesh picking.
 *
 * The camera is the editor's fixed orthographic isometric view (yaw around
 * the world origin, uniform zoom, screen pan — the same transform the old
 * software viewport used, AGENTS.md 5.1). This header derives its three
 * ORTHOGONAL view rows once and serves EVERY consumer from that one
 * definition, so they can never drift apart:
 *
 *   - editor_cam_project / editor_cam_ray  — CPU picking + hover
 *   - editor_cam_vp                        — the 4x4 for the GPU UBO
 *   - meshsw_raster                        — z-buffered software raster
 *                                            (the --headless visual capture
 *                                            and the OpenGL-backend fallback;
 *                                            the Vulkan path renders the
 *                                            same meshes on the GPU)
 *
 * Row derivation (c = cos(yaw), s = sin(yaw), z = zoom; HS/VS/ES are the
 * viewport's iso scales, with 2*VS == ES so the rows are orthogonal):
 *   row_u = z * ( HS*(c-s),  -HS*(c+s),   0  )
 *   row_v = z * ( VS*(c+s),   VS*(c-s), -ES  )
 *   row_w = z * (  c+s,        c-s,       1  )     (view depth; larger = nearer)
 *   screen = (dot(u,p) + ox, dot(v,p) + oy)
 *
 * Header-only, single-translation-unit style like the rest of editor/.
 */
#pragma once

#include "snets.h"
#include "viewport.h"   /* Viewport (rot/zoom/pan), VP_HS/VP_VS/VP_ES */

#include <math.h>
#include <stdlib.h>
#include <string.h>

/** @brief The derived ortho camera (one per frame; cheap to rebuild). */
typedef struct {
    float ux, uy, uz;        ///< screen-x row (pixels per world unit)
    float vx, vy, vz;        ///< screen-y row
    float wx, wy, wz;        ///< view-depth row (larger = nearer)
    float u2, v2, w2;        ///< squared row lengths (for unproject)
    float ox, oy;            ///< screen-space projection origin (pan applied)
    uint32_t fw, fh;         ///< frame size in pixels
    float zr;                ///< half the view-depth range (world units)
    float t0;                ///< view depth mapped to the projection centre
} EditorCam;

/** @brief Directional light (tunable from s7; defaults match the demo look). */
typedef struct {
    float dx, dy, dz;        ///< NORMALISED direction TOWARD the light
    float ambient;           ///< 0..1
    float intensity;         ///< >= 0 (1 = plain Lambert)
} EditorLight;

/** @brief Max simultaneous point lights (the LIGHTS panel's ADD POINT caps here). */
#define EDITOR_MAX_POINT_LIGHTS 4

/** @brief Albedo texture slots (TEXTURE checkbox). Slot n is assets/<n>.png and
 *         is applied to net-mesh parts whose cells carry material id n — the
 *         brush's TEX radio picks the index. Slots 1..6 are live; arrays are
 *         1-based (slot 0 unused) so slot == material id. */
#define EDITOR_TEX_MAX 6

/** @brief A point light: world position + colour + intensity. Unshadowed
 *         (the directional shadow map stays sun-only for now). Driven by the
 *         LIGHTS panel (editor/lights.scm) through editor/editor.h. */
typedef struct {
    float x, y, z;           ///< world position
    float r, g, b;           ///< colour, 0..1
    float intensity;         ///< >= 0
} EditorPointLight;

/** @brief Per-material shading parameters (s7 tuning table feeds this; the
 *         GPU uniform and the software palette both derive from it). */
typedef struct {
    float r, g, b;           ///< albedo 0..1
    float rough;             ///< 0 mirror .. 1 diffuse-only
    float metal;             ///< 0 dielectric .. 1 metal
} MaterialParams;

/** @brief Default material table (also the software palette fallback). */
static inline void editor_materials_default(MaterialParams mats[8]) {
    memset(mats, 0, 8 * sizeof(MaterialParams));
    static const MaterialParams def[8] = {
        { 0.0f,  0.0f,  0.0f,  1.0f, 0.0f },
        { 0.75f, 0.75f, 0.75f, 0.55f, 0.0f },   /* 1 grey (texture index 1) */
        { 0.75f, 0.75f, 0.75f, 0.70f, 0.0f },   /* 2 grey (texture index 2) */
        { 0.51f, 0.67f, 1.00f, 0.45f, 0.1f },   /* 3 wet stone    */
        { 1.00f, 0.80f, 0.42f, 0.60f, 0.0f },   /* 4 amber        */
        { 0.97f, 0.55f, 0.42f, 0.50f, 0.0f },   /* 5 coral        */
        { 0.51f, 1.00f, 0.85f, 0.35f, 0.6f },   /* 6 chrome mint  */
        { 0.85f, 0.71f, 1.00f, 0.50f, 0.0f },   /* 7 violet        */
    };
    memcpy(mats, def, sizeof def);
}

/**
 * @brief Directional-light ortho matrix for the shadow pass (column-major,
 *        clip = M * vec4(world,1), depth 0..1 — near = 0). The box is fit to
 *        the workspace bounds so the whole editable region shadows.
 */
static inline void editor_light_matrix(const EditorLight* restrict l,
                                       SFCoord bmin, SFCoord bmax,
                                       float out[16]) {
    /* look-at from the workspace centre toward -light */
    const float cx = ((float)bmin.x + (float)bmax.x) * 0.5f;
    const float cy = ((float)bmin.y + (float)bmax.y) * 0.5f;
    const float cz = ((float)bmin.z + (float)bmax.z) * 0.5f;
    float fx = -l->dx, fy = -l->dy, fz = -l->dz;    /* forward */
    /* up: world +z unless nearly parallel to the light */
    float ux = 0.0f, uy = 0.0f, uz = 1.0f;
    if (fabsf(fx) < 1e-3f && fabsf(fy) < 1e-3f && fabsf(fz) > 0.999f) {
        ux = 1.0f; uy = 0.0f; uz = 0.0f;
    }
    /* right = up x forward */
    const float rx = uy * fz - uz * fy;
    const float ry = uz * fx - ux * fz;
    const float rz = ux * fy - uy * fx;
    /* true up = forward x right */
    const float tx = fy * rz - fz * ry;
    const float ty = fz * rx - fx * rz;
    const float tz = fx * ry - fy * rx;
    const float r = fmaxf(fmaxf((float)(bmax.x - bmin.x), (float)(bmax.y - bmin.y)),
                          (float)(bmax.z - bmin.z)) * 0.75f + 4.0f;
    const float iw = 1.0f / r;
    const float id = 1.0f / (4.0f * r);   /* depth range: 4r centered on the box */
    /* rows of the view matrix are right/up/forward; ortho scale by 1/r and
     * depth mapped to [0,1] with the centre at 0.5 */
    out[0]  = rx * iw; out[1]  = tx * iw; out[2]  = fx * id; out[3]  = 0.0f;
    out[4]  = ry * iw; out[5]  = ty * iw; out[6]  = fy * id; out[7]  = 0.0f;
    out[8]  = rz * iw; out[9]  = tz * iw; out[10] = fz * id; out[11] = 0.0f;
    out[12] = -(rx * cx + ry * cy + rz * cz) * iw;
    out[13] = -(tx * cx + ty * cy + tz * cz) * iw;
    out[14] = -(fx * cx + fy * cy + fz * cz) * id + 0.5f;
    out[15] = 1.0f;
}

/** @brief Build the camera from a cached ViewTrig (the viewport's software
 *         overlay hook receives one; same math as editor_cam_build). */
static inline void editor_cam_from_trig(EditorCam* restrict cam, const ViewTrig* restrict t,
                                        uint32_t fw, uint32_t fh) {
    cam->ux = t->zoom * VP_HS * (t->c - t->s);
    cam->uy = -t->zoom * VP_HS * (t->c + t->s);
    cam->uz = 0.0f;
    cam->vx = t->zoom * VP_VS * (t->c + t->s);
    cam->vy = t->zoom * VP_VS * (t->c - t->s);
    cam->vz = -t->zoom * VP_ES;
    cam->wx = t->zoom * (t->c + t->s);
    cam->wy = t->zoom * (t->c - t->s);
    cam->wz = t->zoom;
    cam->u2 = cam->ux * cam->ux + cam->uy * cam->uy + cam->uz * cam->uz;
    cam->v2 = cam->vx * cam->vx + cam->vy * cam->vy + cam->vz * cam->vz;
    cam->w2 = cam->wx * cam->wx + cam->wy * cam->wy + cam->wz * cam->wz;
    cam->ox = t->ox;
    cam->oy = t->oy;
    cam->fw = fw;
    cam->fh = fh;
    cam->zr = 600.0f;
    cam->t0 = 0.0f;
}

/** @brief Build the camera from the viewport ENTITY + frame size.
 *
 *  The projection origin must match the viewport's own 2D transform exactly
 *  (bounds + centre + pan — field_viewport_trig), otherwise the meshes land
 *  at a different screen position than every other viewport layer. */
static inline void editor_cam_build(EditorCam* restrict cam, const Entity* restrict e,
                                    uint32_t fw, uint32_t fh) {
    ViewTrig t;
    field_viewport_trig(e, &t);
    editor_cam_from_trig(cam, &t, fw, fh);
}

/** @brief Project a world point: screen pixels + view depth (larger = nearer). */
static inline void editor_cam_project(const EditorCam* restrict cam,
                                      float px, float py, float pz,
                                      float* restrict sx, float* restrict sy, float* restrict t) {
    *sx = cam->ux * px + cam->uy * py + cam->uz * pz + cam->ox;
    *sy = cam->vx * px + cam->vy * py + cam->vz * pz + cam->oy;
    *t  = cam->wx * px + cam->wy * py + cam->wz * pz;
}

/** @brief Inverse: the world point with given screen coords and view depth. */
static inline void editor_cam_unproject(const EditorCam* restrict cam,
                                        float sx, float sy, float t,
                                        float* restrict px, float* restrict py, float* restrict pz) {
    const float u = sx - cam->ox, v = sy - cam->oy;
    *px = (u / cam->u2) * cam->ux + (v / cam->v2) * cam->vx + (t / cam->w2) * cam->wx;
    *py = (u / cam->u2) * cam->uy + (v / cam->v2) * cam->vy + (t / cam->w2) * cam->wy;
    *pz = (u / cam->u2) * cam->uz + (v / cam->v2) * cam->vz + (t / cam->w2) * cam->wz;
}

/**
 * @brief The 4x4 view-projection for the GPU uniform (column-major,
 *        clip = M * vec4(world, 1); Vulkan depth 0..1).
 */
static inline void editor_cam_vp(const EditorCam* restrict cam, float out[16]) {
    const float iw = 2.0f / (float)cam->fw;
    const float ih = 2.0f / (float)cam->fh;
    const float id = 1.0f / (2.0f * cam->zr);
    /* screen rows -> NDC x/y; depth: z = 0.5 + (t0 - t) / (2*zr) */
    out[0]  = cam->ux * iw;
    out[1]  = cam->vx * -ih;
    out[2]  = -cam->wx * id;
    out[3]  = 0.0f;
    out[4]  = cam->uy * iw;
    out[5]  = cam->vy * -ih;
    out[6]  = -cam->wy * id;
    out[7]  = 0.0f;
    out[8]  = cam->uz * iw;
    out[9]  = cam->vz * -ih;
    out[10] = -cam->wz * id;
    out[11] = 0.0f;
    out[12] = cam->ox * iw - 1.0f;
    out[13] = 1.0f - cam->oy * ih;
    out[14] = 0.5f + cam->t0 * id;
    out[15] = 1.0f;
}

/* --- picking --------------------------------------------------------------------- */

/** @brief A pick ray (orthographic): origin on the near plane, unit dir. */
typedef struct {
    float ox, oy, oz;
    float dx, dy, dz;
} SwRay;

static inline void editor_cam_ray(const EditorCam* restrict cam, float sx, float sy,
                                  SwRay* restrict r) {
    const float tn = cam->t0 + cam->zr, tf = cam->t0 - cam->zr;
    float ax, ay, az, bx, by, bz;
    editor_cam_unproject(cam, sx, sy, tn, &ax, &ay, &az);
    editor_cam_unproject(cam, sx, sy, tf, &bx, &by, &bz);
    r->ox = ax; r->oy = ay; r->oz = az;
    const float l = sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay) + (bz - az) * (bz - az));
    r->dx = (bx - ax) / l; r->dy = (by - ay) / l; r->dz = (bz - az) / l;
}

/** @brief A mesh-pick hit. */
typedef struct {
    float px, py, pz;        ///< world hit point
    float nx, ny, nz;        ///< triangle normal (outward, from winding)
    uint32_t mat;            ///< triangle material
    int32_t  chunk;          ///< owning volume chunk (-1 for extra meshes)
} SwHit;

/** @brief World-space AABB of one chunk mesh — the pick pre-filter. Cached per
 *         chunk by the host (computed once per remesh), so sw_pick never scans
 *         all triangles of all chunks per call. */
typedef struct {
    float lox, loy, loz, hix, hiy, hiz;
    bool  valid;
} SwAabb;

static inline void sw_mesh_aabb(const SNMesh* restrict m, SwAabb* restrict out) {
    if (!m || m->vert_count == 0 || !m->v) { out->valid = false; return; }
    float lox = 1e30f, loy = 1e30f, loz = 1e30f;
    float hix = -1e30f, hiy = -1e30f, hiz = -1e30f;
    for (uint32_t i = 0; i < m->vert_count; ++i) {
        const SNVertex* v = &m->v[i];
        if (v->px < lox) lox = v->px;  if (v->px > hix) hix = v->px;
        if (v->py < loy) loy = v->py;  if (v->py > hiy) hiy = v->py;
        if (v->pz < loz) loz = v->pz;  if (v->pz > hiz) hiz = v->pz;
    }
    out->lox = lox; out->loy = loy; out->loz = loz;
    out->hix = hix; out->hiy = hiy; out->hiz = hiz;
    out->valid = true;
}

/** @brief Ray vs AABB (slab test); true = the ray intersects the box at t >= 0. */
static inline bool sw_ray_aabb(const SwRay* restrict r, const SwAabb* restrict b) {
    if (!b->valid) return false;
    const float o[3] = { r->ox, r->oy, r->oz };
    const float d[3] = { r->dx, r->dy, r->dz };
    const float lo[3] = { b->lox, b->loy, b->loz };
    const float hi[3] = { b->hix, b->hiy, b->hiz };
    float tmin = 0.0f, tmax = 1e30f;
    for (int a = 0; a < 3; ++a) {
        if (fabsf(d[a]) < 1e-9f) {
            if (o[a] < lo[a] || o[a] > hi[a]) return false;
        } else {
            float t1 = (lo[a] - o[a]) / d[a], t2 = (hi[a] - o[a]) / d[a];
            if (t1 > t2) { const float tmp = t1; t1 = t2; t2 = tmp; }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax) return false;
        }
    }
    return true;
}

/**
 * @brief Nearest ray/mesh hit over an array of meshes (Moller-Trumbore).
 * @param chunks  per-chunk meshes of the volume (chunk index reported), or
 *                pass nullptr to treat all as "extra" (-1).
 * @param chunk_aabbs  optional per-chunk world AABBs (sw_mesh_aabb) used to
 *                pre-filter: chunks whose box the ray misses are skipped
 *                without scanning their triangles. Without them every call
 *                scans ALL triangles — at 1024^2 that is ~3.2M tests per
 *                mouse-motion event, which froze the event pump. Pass nullptr
 *                to disable the filter.
 * @param extra   additional regular meshes sharing the vertex layout (drawn
 *                by the GPU through the same pipeline); none in the editor
 *                for now — pass nullptr/0.
 * @return true on hit.
 */
static bool sw_pick(const SwRay* restrict r,
                    const SNMesh* restrict chunks, uint32_t chunk_count,
                    const SwAabb* restrict chunk_aabbs,
                    const SNMesh* restrict* restrict extra, const int32_t* restrict extra_ids,
                    uint32_t extra_count,
                    SwHit* restrict out) {
    bool found = false;
    float best_t = 1e30f;
    const float eps = 1e-6f;

    for (uint32_t pass = 0; pass < 2; ++pass) {
        const SNMesh* ms;
        uint32_t count;
        int32_t base_id;
        if (pass == 0) {
            if (!chunks) continue;
            ms = chunks;
            count = chunk_count;
            base_id = 0;      /* id == chunk index */
        } else {
            if (!extra) continue;
            /* pointer array -> iterate individually below */
            for (uint32_t e = 0; e < extra_count; ++e) {
                const SNMesh* m = extra[e];
                for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
                    const SNVertex* a = &m->v[i];
                    const SNVertex* b = &m->v[i + 1];
                    const SNVertex* c = &m->v[i + 2];
                    const float e1x = b->px - a->px, e1y = b->py - a->py, e1z = b->pz - a->pz;
                    const float e2x = c->px - a->px, e2y = c->py - a->py, e2z = c->pz - a->pz;
                    const float px = r->dy * e2z - r->dz * e2y;
                    const float py = r->dz * e2x - r->dx * e2z;
                    const float pz = r->dx * e2y - r->dy * e2x;
                    const float det = e1x * px + e1y * py + e1z * pz;
                    if (fabsf(det) < eps) continue;
                    const float inv = 1.0f / det;
                    const float tx = r->ox - a->px, ty = r->oy - a->py, tz = r->oz - a->pz;
                    const float u = (tx * px + ty * py + tz * pz) * inv;
                    if (u < 0.0f || u > 1.0f) continue;
                    const float qx = ty * e1z - tz * e1y;
                    const float qy = tz * e1x - tx * e1z;
                    const float qz = tx * e1y - ty * e1x;
                    const float v = (r->dx * qx + r->dy * qy + r->dz * qz) * inv;
                    if (v < 0.0f || u + v > 1.0f) continue;
                    const float t = (e2x * qx + e2y * qy + e2z * qz) * inv;
                    if (t < eps || t >= best_t) continue;
                    best_t = t;
                    found = true;
                    out->px = r->ox + r->dx * t;
                    out->py = r->oy + r->dy * t;
                    out->pz = r->oz + r->dz * t;
                    float nx = e1y * e2z - e1z * e2y;
                    float ny = e1z * e2x - e1x * e2z;
                    float nz = e1x * e2y - e1y * e2x;
                    const float nl = sqrtf(nx * nx + ny * ny + nz * nz);
                    if (det < 0.0f) { nx = -nx; ny = -ny; nz = -nz; }  /* keep outward */
                    (void)nl;
                    out->nx = nx; out->ny = ny; out->nz = nz;
                    out->mat = a->mat;
                    out->chunk = extra_ids ? extra_ids[e] : -1;
                }
            }
            continue;
        }
        (void)ms; (void)count; (void)base_id;
        for (uint32_t mi = 0; mi < count; ++mi) {
            const SNMesh* m = &ms[mi];
            /* AABB pre-filter for volume chunks: skip boxes the ray misses */
            if (pass == 0 && chunk_aabbs && !sw_ray_aabb(r, &chunk_aabbs[mi])) continue;
            for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
                const SNVertex* a = &m->v[i];
                const SNVertex* b = &m->v[i + 1];
                const SNVertex* c = &m->v[i + 2];
                const float e1x = b->px - a->px, e1y = b->py - a->py, e1z = b->pz - a->pz;
                const float e2x = c->px - a->px, e2y = c->py - a->py, e2z = c->pz - a->pz;
                const float px = r->dy * e2z - r->dz * e2y;
                const float py = r->dz * e2x - r->dx * e2z;
                const float pz = r->dx * e2y - r->dy * e2x;
                const float det = e1x * px + e1y * py + e1z * pz;
                if (fabsf(det) < eps) continue;
                const float inv = 1.0f / det;
                const float tx = r->ox - a->px, ty = r->oy - a->py, tz = r->oz - a->pz;
                const float u = (tx * px + ty * py + tz * pz) * inv;
                if (u < 0.0f || u > 1.0f) continue;
                const float qx = ty * e1z - tz * e1y;
                const float qy = tz * e1x - tx * e1z;
                const float qz = tx * e1y - ty * e1x;
                const float v = (r->dx * qx + r->dy * qy + r->dz * qz) * inv;
                if (v < 0.0f || u + v > 1.0f) continue;
                const float t = (e2x * qx + e2y * qy + e2z * qz) * inv;
                if (t < eps || t >= best_t) continue;
                best_t = t;
                found = true;
                out->px = r->ox + r->dx * t;
                out->py = r->oy + r->dy * t;
                out->pz = r->oz + r->dz * t;
                float nx = e1y * e2z - e1z * e2y;
                float ny = e1z * e2x - e1x * e2z;
                float nz = e1x * e2y - e1y * e2x;
                if (det < 0.0f) { nx = -nx; ny = -ny; nz = -nz; }
                out->nx = nx; out->ny = ny; out->nz = nz;
                out->mat = a->mat;
                out->chunk = (int32_t)mi;
            }
        }
    }
    return found;
}

/* --- software raster ---------------------------------------------------------------- */

/**
 * @brief Z-buffered software raster of the extracted meshes into a field
 *        Frame (0xRRGGBBAA), clamped to @p vb (the viewport entity's bounds,
 *        so panels drawn on top keep their pixels). The SAME camera rows and
 *        the same light + palette parameters feed the GPU pipeline, so the
 *        --headless PPM capture and the windowed render agree by construction
 *        (the GPU adds MSAA, shadows and the debug views; this path is plain
 *        Lambert + unshadowed point lights — documented in the README).
 *
 * @param zbuf  fw*fh floats (scratch, reused between frames).
 */
/** @brief Albedo textures + uv transform for the software raster: uv is
 *  normalized by the world bounds, so each image stretches ONCE across the
 *  terrain (world xy — z is the up axis; xz would draw contour lines).
 *  px[n]/w[n]/h[n] is texture slot n (assets/<n>.png); a net triangle whose
 *  material id is n samples slot n (slot 0/other ids fall back to slot 1). */
typedef struct {
    const uint8_t* px[EDITOR_TEX_MAX + 1];   ///< RGBA8 pixels per slot, null = none
    uint32_t w[EDITOR_TEX_MAX + 1], h[EDITOR_TEX_MAX + 1];   ///< slot dimensions
    float min_x, min_y;   ///< world bounds min (uv origin)
    float inv_w, inv_h;  ///< 1 / world extent (uv scale)
    float min_z, inv_z;   ///< world z bounds (triplanar XZ projection)
    int   mode;          ///< uv mapping: 0 planar XY, 1 triplanar
    int   blend;         ///< 1 = smooth the material border by (nmat, tw): mix slot(mat) with slot(nmat)
} SwTex;

/** @brief Texture slot for a material id: 1..EDITOR_TEX_MAX map straight
 *  through (slot == material id), anything else falls back to slot 1. */
static inline int sw_tex_slot(uint32_t mat) {
    return (mat >= 1 && mat <= EDITOR_TEX_MAX) ? (int)mat : 1;
}

/** @brief True when at least one texture slot has pixels (texturing active). */
static inline bool sw_tex_any(const SwTex* restrict t) {
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n)
        if (t->px[n]) return true;
    return false;
}

/** @brief Sample one albedo slot with wrap (REPEAT), uv in world-normalized
 *  [0,1]-across-the-world units. */
static inline const uint8_t* sw_tex_pick(const uint8_t* restrict px,
                                         uint32_t tw, uint32_t th,
                                         float u, float v) {
    int iu = (int)floorf(u * (float)tw);
    int iv = (int)floorf(v * (float)th);
    iu = ((iu % (int)tw) + (int)tw) % (int)tw;
    iv = ((iv % (int)th) + (int)th) % (int)th;
    return px + ((size_t)iv * tw + (size_t)iu) * 4;
}

/** @brief Sample slot @p slot of @p tex at the vertex's world uv (planar XY or
 *  triplanar per tex->mode), writing rgb 0..255 into out[3]. */
static inline void sw_tex_sample(const SwTex* restrict tex, int slot,
                                 const SNVertex* restrict nv,
                                 float ux, float uy, float uz,
                                 float out[3]) {
    const uint8_t* tpx = tex->px[slot];
    const uint32_t tw = tex->w[slot], th = tex->h[slot];
    float tr = 0.0f, tg = 0.0f, tb = 0.0f;
    if (tex->mode == 0) {
        const uint8_t* tp = sw_tex_pick(tpx, tw, th, ux, uy);
        tr = tp[0]; tg = tp[1]; tb = tp[2];
    } else {
        float ax = fabsf(nv->nx), ay = fabsf(nv->ny), az = fabsf(nv->nz);
        ax = ax * ax * ax * ax; ay = ay * ay * ay * ay; az = az * az * az * az;
        const float s = ax + ay + az > 1e-6f ? 1.0f / (ax + ay + az) : 1.0f;
        ax *= s; ay *= s; az *= s;
        const uint8_t* py_ = sw_tex_pick(tpx, tw, th, uy, uz);   /* YZ plane, weight x */
        const uint8_t* pz_ = sw_tex_pick(tpx, tw, th, ux, uz);   /* XZ plane, weight y */
        const uint8_t* pxy = sw_tex_pick(tpx, tw, th, ux, uy);   /* XY plane, weight z */
        tr = py_[0] * ax + pz_[0] * ay + pxy[0] * az;
        tg = py_[1] * ax + pz_[1] * ay + pxy[1] * az;
        tb = py_[2] * ax + pz_[2] * ay + pxy[2] * az;
    }
    out[0] = tr; out[1] = tg; out[2] = tb;
}

static void meshsw_raster(const EditorCam* restrict cam, const EditorLight* restrict light,
                          const EditorPointLight* restrict points, uint32_t point_count,
                          uint32_t (*palette)(uint8_t),
                          const SNMesh* restrict meshes, uint32_t mesh_count,
                          const SNMesh* restrict* restrict extra, uint32_t extra_count,
                          Frame* restrict layer, const ltrb32u* restrict vb,
                          float* restrict zbuf, const SwTex* restrict tex) {
    const uint32_t fw = layer->width, fh = layer->height;
    const int32_t cl = vb ? (int32_t)vb->l : 0;
    const int32_t cr = vb ? (int32_t)vb->r : (int32_t)fw - 1;
    const int32_t ct = vb ? (int32_t)vb->t : 0;
    const int32_t cb2 = vb ? (int32_t)vb->b : (int32_t)fh - 1;
    for (uint32_t i = 0; i < fw * fh; ++i) zbuf[i] = -1e30f;
    const float amb = light->ambient;
    const float lx = light->dx, ly = light->dy, lz = light->dz;

    for (uint32_t pass = 0; pass < 2; ++pass) {
        const uint32_t count = pass == 0 ? mesh_count : extra_count;
        for (uint32_t mi = 0; mi < count; ++mi) {
            const SNMesh* m = pass == 0 ? &meshes[mi] : extra[mi];
            for (uint32_t i = 0; i + 2 < m->vert_count; i += 3) {
                float sx[3], sy[3], t[3];
                editor_cam_project(cam, m->v[i].px,     m->v[i].py,     m->v[i].pz,     &sx[0], &sy[0], &t[0]);
                editor_cam_project(cam, m->v[i + 1].px, m->v[i + 1].py, m->v[i + 1].pz, &sx[1], &sy[1], &t[1]);
                editor_cam_project(cam, m->v[i + 2].px, m->v[i + 2].py, m->v[i + 2].pz, &sx[2], &sy[2], &t[2]);
                int x0 = (int)ceilf(fminf(sx[0], fminf(sx[1], sx[2])));
                int x1 = (int)floorf(fmaxf(sx[0], fmaxf(sx[1], sx[2])));
                int y0 = (int)ceilf(fminf(sy[0], fminf(sy[1], sy[2])));
                int y1 = (int)floorf(fmaxf(sy[0], fmaxf(sy[1], sy[2])));
                if (x0 < cl) x0 = cl;
                if (y0 < ct) y0 = ct;
                if (x1 > cr) x1 = cr;
                if (y1 > cb2) y1 = cb2;
                if (x1 >= (int)fw) x1 = (int)fw - 1;
                if (y1 >= (int)fh) y1 = (int)fh - 1;
                if (x0 > x1 || y0 > y1) continue;
                const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
                if (fabsf(area) < 1e-9f) continue;
                /* the w_i below are the negated sub-areas (cross((p-s1),(s2-s1))
                 * vs cross((s1-s0),(s2-s0))), so interior pixels come out with
                 * all b_i < 0 for area > 0 — negate to get the usual 0..1 weights */
                const float inv_area = -1.0f / area;
                /* flat shade from the first vertex normal (smooth enough at
                 * capture resolution; the GPU interpolates per pixel).
                 * Sun term is grayscale Lambert; point lights add their colour
                 * with quadratic-ish attenuation (unshadowed), matching the
                 * GPU fragment stage. */
                const SNVertex* nv = &m->v[i];
                const float ndl = fmaxf(0.0f, nv->nx * lx + nv->ny * ly + nv->nz * lz);
                const float sun = fminf(1.0f, amb + (1.0f - amb) * ndl * light->intensity);
                uint32_t base = palette((uint8_t)nv->mat);
                const int tslot = tex ? sw_tex_slot(nv->mat) : 0;
                if (tex && tex->px[tslot]) {
                    /* albedo texture (TEXTURE checkbox): the triangle's
                     * material id picks the texture slot (mat n -> n.png);
                     * uv from world position normalized by the world bounds,
                     * wrapped into the texture — same mapping as the GPU
                     * path; flat per triangle at the first vertex. mode: 0
                     * planar (XY), 1 triplanar (XY/XZ/YZ blended by the
                     * dominant normal axis). With blend on, the slot is
                     * mixed with the vertex's blend-neighbour slot nmat by
                     * its tw (fraction of nmat material around the vertex,
                     * baked in at extraction) — a smooth texture border
                     * between ANY two slots instead of a hard step. */
                    const float ux = (nv->px - tex->min_x) * tex->inv_w;
                    const float uy = (nv->py - tex->min_y) * tex->inv_h;
                    const float uz = (nv->pz - tex->min_z) * tex->inv_z;
                    float t1[3], t2[3];
                    sw_tex_sample(tex, tslot, nv, ux, uy, uz, t1);
                    float tr = t1[0], tg = t1[1], tb = t1[2];
                    const int oslot = sw_tex_slot(nv->nmat);
                    if (tex->blend && nv->nmat != nv->mat && tex->px[oslot]) {
                        sw_tex_sample(tex, oslot, nv, ux, uy, uz, t2);
                        float w = nv->tw;
                        if (w < 0.0f) w = 0.0f;
                        if (w > 1.0f) w = 1.0f;
                        tr = tr * (1.0f - w) + t2[0] * w;
                        tg = tg * (1.0f - w) + t2[1] * w;
                        tb = tb * (1.0f - w) + t2[2] * w;
                    }
                    const float br = ((base >> 24) & 0xFF) * (tr * (1.0f / 255.0f));
                    const float bg = ((base >> 16) & 0xFF) * (tg * (1.0f / 255.0f));
                    const float bb = ((base >>  8) & 0xFF) * (tb * (1.0f / 255.0f));
                    base = (base & 0xFFu) | ((uint32_t)br << 24) |
                           ((uint32_t)bg << 16) | ((uint32_t)bb << 8);
                }
                float r = ((base >> 24) & 0xFF) * sun;
                float g = ((base >> 16) & 0xFF) * sun;
                float b = ((base >>  8) & 0xFF) * sun;
                for (uint32_t pi = 0; pi < point_count && pi < EDITOR_MAX_POINT_LIGHTS; ++pi) {
                    const EditorPointLight* pl = &points[pi];
                    const float tx = pl->x - nv->px, ty = pl->y - nv->py, tz = pl->z - nv->pz;
                    const float d = sqrtf(tx * tx + ty * ty + tz * tz);
                    const float att = pl->intensity / (1.0f + 0.02f * d * d);
                    const float pd = fmaxf(0.0f, (nv->nx * tx + nv->ny * ty + nv->nz * tz) / fmaxf(d, 1e-4f));
                    r += ((base >> 24) & 0xFF) * pl->r * pd * att;
                    g += ((base >> 16) & 0xFF) * pl->g * pd * att;
                    b += ((base >>  8) & 0xFF) * pl->b * pd * att;
                }
                if (r > 255.0f) r = 255.0f;
                if (g > 255.0f) g = 255.0f;
                if (b > 255.0f) b = 255.0f;
                const uint32_t col = 0xFFu | ((uint32_t)b << 8) | ((uint32_t)g << 16) | ((uint32_t)r << 24);

                for (int32_t y = y0; y <= y1; ++y) {
                    float* restrict zrow = zbuf + (size_t)y * fw;
                    uint32_t* restrict prow = layer->data + (size_t)y * fw;
                    for (int32_t x = x0; x <= x1; ++x) {
                        const float w0 = ((float)x - sx[1]) * (sy[2] - sy[1]) - (sx[2] - sx[1]) * ((float)y - sy[1]);
                        const float w1 = ((float)x - sx[2]) * (sy[0] - sy[2]) - (sx[0] - sx[2]) * ((float)y - sy[2]);
                        const float w2 = ((float)x - sx[0]) * (sy[1] - sy[0]) - (sx[1] - sx[0]) * ((float)y - sy[0]);
                        const float b0 = w0 * inv_area, b1 = w1 * inv_area, b2 = w2 * inv_area;
                        if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                        const float depth = b0 * t[0] + b1 * t[1] + b2 * t[2];
                        if (depth <= zrow[x]) continue;
                        zrow[x] = depth;
                        prow[x] = col;
                    }
                }
            }
        }
    }
    field_frame_mark(layer, 0, 0, (int32_t)fw - 1, (int32_t)fh - 1);
}
