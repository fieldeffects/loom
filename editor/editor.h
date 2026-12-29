/**
 * @file editor/editor.h
 * @brief loom mesh slice — application glue.
 *
 * The editor is a field-library application: the whole UI (a fullscreen
 * viewport node + a toolbar node) is declared in s7 — editor/common.scm
 * (helpers), editor/tuning.scm (engine tuning table: sun, materials, brush
 * defaults), one .scm per node type (viewport.scm, toolbar.scm) and the
 * entry point editor/init.scm — built through the field s7 bindings
 * (field/field_s7.h: load-module / place-node). See docs/gui.md.
 *
 * WORLD MODEL (the vertical slice):
 *   - The authoritative world is a sparse chunked SDF volume
 *     (editor/sfield.h): float SDF + material + flags per cell, 32^3
 *     chunks, lazily allocated, min/max brush composition. Save/load goes
 *     through the .manifold asset format (editor/manifold_io.h +
 *     manifold/ submodule): manifest.scm + cropped PLANE layers.
 *   - Editing is brush stamps driven by the toolbar (ADD/SUB radio,
 *     radius + material sliders) applied at the picked surface point.
 *   - Dirty chunks are re-extracted AT MOST ONCE PER FRAME per chunk by the
 *     active iso-extractor — CPU Naive Surface Nets (editor/snets.h,
 *     default) or CPU Dual Contouring with QEF (editor/dcon.h), switchable
 *     at runtime (toolbar MESH radio / LOOM_MESHER); only changed mesh
 *     buffers are uploaded.
 *   - Rendering: on Vulkan (editor/mesh_gpu.h) the meshes render through
 *     the mesh pipeline (MSAA + depth + shadow map + PBR-lite + debug
 *     views) and composite over the field GUI; the software rasteriser
 *     (editor/meshsw.h, same camera + light + palette) is the
 *     --headless capture path and the OpenGL-backend fallback.
 *   - Picking: orthographic ray vs the extracted triangles (meshsw.h), so
 *     edits land exactly on the visible surface.
 *
 * Run modes (main.c):
 *     loom                — interactive editor window
 *     loom --headless     — no window: self-tests + software render to PPM
 *     loom --bench        — extraction / remesh benchmarks
 */
#pragma once

/* Select the GPU backend (same interface in both, see field/backend/*.h). */
#if defined(LOOM_RENDERER_OPENGL)
    #include "../field/backend/opengl_backend.h"
    #define EDITOR_RENDERER_NAME "OpenGL 3.3 Core"
#elif defined(LOOM_RENDERER_VULKAN)
    #include "../field/backend/vulkan_backend.h"
    #define EDITOR_RENDERER_NAME "Vulkan"
#else
    #error "No renderer selected. Define LOOM_RENDERER_OPENGL or LOOM_RENDERER_VULKAN."
#endif

#include "../field/field.h"
#include "../field/field_s7.h"
#include "../field/plugins/listview.h"
#include "sfield.h"
#include "snets.h"
#include "dcon.h"
#include "viewport.h"
#include "meshsw.h"
#include "manifold_io.h"  /* .manifold save/load (manifold/ submodule format) */
#include "texture.h"      /* PNG loader (stb_image) for mesh textures (TEXTURE checkbox) */
#include "svg_icon.h"     /* SVG icon rasterizer (nanosvg) for sidebar toggle icons */
#if defined(LOOM_RENDERER_VULKAN)
    #include "mesh_gpu.h"   /* the mesh render path (no-op stub otherwise) */
#endif
#include "prof.h"           /* TracyC zones (no-op unless LOOM_TRACY) */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* LOOM_PERF (CMake option, default OFF): verbose timing on stderr — per-frame
 * totals, budgeted-remesh batches, and GENERATE phase breakdowns. Compile-time
 * switch so release builds stay silent; runtime env knobs below complement it. */
#if defined(LOOM_PERF)
    #define LOOM_PERF_LOG(...) do { LOOM_LOG("[perf] " __VA_ARGS__); \
        if (loom_log_fp) { fputc('\n', loom_log_fp); fflush(loom_log_fp); } } while (0)
#else
    #define LOOM_PERF_LOG(...) ((void)0)
#endif

#if defined(_WIN32)
    #include <direct.h>    /* _mkdir */
#else
    #include <sys/stat.h>  /* mkdir  */
#endif

#if defined(_WIN32)
    /* windows.h (pulled in via SDL) defines macros that collide with field.h's
     * SectorFlags enum names and with plain local variables: near/far
     * (minwindef.h) and TRANSPARENT/OPAQUE/ERROR (wingdi.h, e.g. TRANSPARENT=1).
     * field.h itself was parsed before windows.h in this TU, so undefining here
     * restores the enum constants (TRANSPARENT = 1<<3, ...) for the code below —
     * without this, `flags & TRANSPARENT` silently tests bit 0 (VERTICAL). */
    #undef near
    #undef far
    #undef TRANSPARENT
    #undef OPAQUE
    #undef ERROR
#endif

/** @brief Minimal usable brush radius: 1 cell. Smaller spheres never reach
 *         d < 0 at any cell centre (the brush centre sits on a cell corner,
 *         whose nearest cell centre is ~0.87 away), so they would stamp
 *         nothing. The BRUSH slider's min in toolbar.scm is this value. */
#define EDITOR_BRUSH_RADIUS_MIN 1.0f

/** @brief Iso-surface extractors. Both produce the same per-chunk SNMesh
 *         triangle soup over the same dirty-chunk schedule, so the whole
 *         downstream (upload, raster, picking, shaders) is shared. The
 *         active one is switchable at runtime (toolbar MESH radio,
 *         LOOM_MESHER=dcon); a switch marks every chunk dirty. */
enum {
    EXT_SNETS = 0,   ///< CPU Naive Surface Nets (editor/snets.h) — default
    EXT_DCON  = 1,   ///< CPU Dual Contouring with QEF (editor/dcon.h)
};

/* The editor layout, declared in s7 and evaluated by editor_build_ui:
 *   common.scm   — shared helpers (sector macro, …)
 *   tuning.scm   — engine tuning table (sun / materials / brush defaults)
 *   palette.scm  — THE UI palette (all UI colours; see editor_read_palette)
 *   viewport.scm, sidebar.scm, toolbar.scm, terragen.scm, lights.scm, placeholder.scm — one file per node
 *   init.scm     — entry point: load-module + place-node per node
 * See docs/gui.md. */
static const char editor_common_scm[] = {
    #embed "common.scm"
    , 0
};
static const char editor_tuning_scm[] = {
    #embed "tuning.scm"
    , 0
};
static const char editor_palette_scm[] = {
    #embed "palette.scm"
    , 0
};
static const char editor_viewport_scm[] = {
    #embed "viewport.scm"
    , 0
};
static const char editor_sidebar_scm[] = {
    #embed "sidebar.scm"
    , 0
};
static const char editor_stats_scm[] = {
    #embed "stats.scm"
    , 0
};
static const char editor_toolbar_scm[] = {
    #embed "toolbar.scm"
    , 0
};
static const char editor_terragen_scm[] = {
    #embed "terragen.scm"
    , 0
};
static const char editor_lights_scm[] = {
    #embed "lights.scm"
    , 0
};
static const char editor_placeholder_scm[] = {
    #embed "placeholder.scm"
    , 0
};
static const char editor_mesh_scm[] = {
    #embed "mesh.scm"
    , 0
};
static const char editor_texture_scm[] = {
    #embed "texture.scm"
    , 0
};
static const char editor_init_scm[] = {
    #embed "init.scm"
    , 0
};

/* Sidebar toggle icons: the SVG sources from assets/ui/icons are #embed'ed,
 * so the icons render even with no asset files on disk (the .svg files remain
 * the source of truth — re-exporting an icon is a recompile). The host looks
 * them up by basename ("pencil", "chart-candle", …); see editor_icons_svg. */
static const char editor_icon_pencil_svg[] = {
    #embed "../assets/ui/icons/pencil.svg"
    , 0
};
static const char editor_icon_chart_candle_svg[] = {
    #embed "../assets/ui/icons/chart-candle.svg"
    , 0
};
static const char editor_icon_background_svg[] = {
    #embed "../assets/ui/icons/background.svg"
    , 0
};
static const char editor_icon_graph_svg[] = {
    #embed "../assets/ui/icons/graph.svg"
    , 0
};
static const char editor_icon_droplet_svg[] = {
    #embed "../assets/ui/icons/droplet.svg"
    , 0
};
static const char editor_icon_stack_push_svg[] = {
    #embed "../assets/ui/icons/stack-push.svg"
    , 0
};
static const char editor_icon_circle_svg[] = {
    #embed "../assets/ui/icons/circle.svg"
    , 0
};
static const char editor_icon_square_svg[] = {
    #embed "../assets/ui/icons/square.svg"
    , 0
};
static const char editor_icon_congruent_to_svg[] = {
    #embed "../assets/ui/icons/congruent-to.svg"
    , 0
};
static const char editor_icon_hexagon_3d_svg[] = {
    #embed "../assets/ui/icons/hexagon-3d.svg"
    , 0
};
static const char editor_icon_gizmo_svg[] = {
    #embed "../assets/ui/icons/gizmo.svg"
    , 0
};
static const char editor_icon_lamp_2_svg[] = {
    #embed "../assets/ui/icons/lamp-2.svg"
    , 0
};
static const char editor_icon_mountain_svg[] = {
    #embed "../assets/ui/icons/mountain.svg"
    , 0
};
static const struct { const char* name; const char* data; } editor_icons_svg[] = {
    { "pencil",       editor_icon_pencil_svg       },
    { "chart-candle", editor_icon_chart_candle_svg },
    { "background",   editor_icon_background_svg   },
    { "graph",        editor_icon_graph_svg        },
    { "droplet",      editor_icon_droplet_svg      },
    { "stack-push",   editor_icon_stack_push_svg   },
    { "circle",       editor_icon_circle_svg       },
    { "square",       editor_icon_square_svg       },
    { "congruent-to", editor_icon_congruent_to_svg },
    { "hexagon-3d",   editor_icon_hexagon_3d_svg   },
    { "gizmo",        editor_icon_gizmo_svg        },
    { "lamp-2",       editor_icon_lamp_2_svg       },
    { "mountain",     editor_icon_mountain_svg     },
};

/* Renderer layer slots (compositing order) — map to the backend's textures. */
enum {
    R_LAYER_BG = 0,
    R_LAYER_NG = 1,
    R_LAYER_FG = 2,
    R_LAYER_TL = 3,
    R_LAYER_ST = 4,
    R_LAYER_SN = 5,   /* node stencil: the GPU mesh overlay clips to the
                         viewport node by sampling it */
};

/** @brief Default window size. */
#define EDITOR_WIDTH  1280
/* The left panel column (stats + brush + mesh + texture + lights + terragen)
 * needs ~790 px, so the default window is 800 tall to keep the whole stack
 * (terragen under lights) on screen. */
#define EDITOR_HEIGHT 800

/** @brief The editor application state. */
typedef struct {
    Field*      field;
    s7_scheme*  s7;               ///< Scheme interpreter that built the UI.
    Node*       viewport_node;     ///< Filled from init.scm's editor-viewport-node.
    Node*       sidebar_node;      ///< Left-edge strip (anchored LEFT|TOP|BOTTOM).
    Node*       toolbar_node;      ///< The brush widget (shown/hidden by the sidebar pencil toggle).
    Node*       mesh_node;         ///< The mesh/tools widget (sidebar chart-candle toggle).
    Node*       texture_node;      ///< The texture widget (sidebar background toggle).
    Node*       stats_node;        ///< The stats panel (FPS/stats readouts; sidebar graph toggle).
    Node*       lights_node;       ///< The lights panel (left column, after texture; sidebar lamp-2 toggle).
    Node*       terragen_node;     ///< The terragen panel (left column, under lights; sidebar mountain toggle).
    Node*       placeholder_node;  ///< Generic placeholder panel filling the rest of the left column (always visible).
    Entity*     viewport;         ///< Viewport entity (uid: editor-viewport-uid).
    Entity*     sidebar_tb;         ///< Sidebar brush-widget toggle (editor-sidebar-tb-uid).
    Entity*     sidebar_mesh;      ///< Sidebar mesh-widget toggle (editor-sidebar-mesh-uid).
    Entity*     sidebar_tex;       ///< Sidebar texture-widget toggle (editor-sidebar-tex-uid).
    Entity*     sidebar_stats;      ///< Sidebar stats toggle (editor-sidebar-stats-uid).
    Entity*     sidebar_lights;     ///< Sidebar lights-panel toggle (lamp-2 icon, editor-sidebar-lights-uid).
    Entity*     sidebar_terr;       ///< Sidebar terragen-panel toggle (mountain icon, editor-sidebar-terr-uid).

    /* toolbar controls (uids published by init.scm) */
    Entity*     fps_box;
    Entity*     stats_box;
    Entity*     add_box, *sub_box;
    Entity*     freeze_box;                ///< FREEZE toggle (brush widget, stack-push icon): 1-layer brush stamps
    bool        brush_freeze;              ///< FREEZE state: ADD/SUB stamp only a 1-voxel-thick layer (XY radius unchanged)
    Entity*     shape_circle_box, *shape_square_box;  ///< SHAPE radio group 5 (circle/square icons)
    bool        brush_round;               ///< SHAPE state: true = circular footprint (ball/disc), false = square (cube/slab)
    Entity*     cong_box;                  ///< CONG toggle (congruent-to icon, freeze-mode only)
    bool        brush_congruent;           ///< CONG state (FREEZE only): the 1-layer stamp follows the terrain height per column
    int32_t*    cong_snap;                 ///< CONG stroke snapshot: per-column top solid cell captured at brush PRESS (INT32_MIN = not yet captured); edits made during the same press..release drag are ignored, the next stroke re-snapshots. nullptr = no stroke in progress
    Entity*     snets_box, *dcon_box;       ///< MESH radio group 2: the extractor
    Entity*     style_smooth_box, *style_strict_box, *style_crystal_box;  ///< MESH radio group 5: STYLE (SMOOTH/STRICT/CRYSTAL)
    Entity*     texture_box;               ///< TEXTURE toggle checkbox
    Entity*     tex_planar_box;            ///< PLANAR mapping radio (texture widget)
    Entity*     tex_tri_box;               ///< TRIPLANAR mapping radio
    Entity*     blend_box;                 ///< BLEND toggle (texture widget): smooth 1/2 texture border
    Entity*     blend_slider;              ///< BLEND width slider: blend radius in cells
    Entity*     tex1_box, *tex2_box;      ///< TEX grid slots 1/2 (texture widget, radio group 4): texture index the brush stamps
    Entity*     tex_box[EDITOR_TEX_MAX + 1];  ///< TEX grid slots 1..EDITOR_TEX_MAX by index (tex_box[1] == tex1_box, …)
    Entity*     fill_btn;                 ///< FILL sprite button (droplet icon, texture widget): 1-cell layer of the selected TEX on top of the terrain
    bool        fill_btn_was;
    bool        textured;                  ///< TEXTURE checkbox state
    int         tex_mode;                   ///< uv mapping: 0 planar, 1 triplanar
    bool        tex_blend_on;              ///< BLEND toggle state
    float       tex_blend_r;               ///< BLEND width (cells, 0..2) — pushed into the extractors' tex_blend
    float       blend_r_applied;          ///< BLEND width last baked into the mesh (remesh on release)
    /** @brief Decoded albedo textures, one per texture index (owned; null =
     *  slot not loaded). 1-based: tex_px[n] is assets/<n>.png, applied to net
     *  parts whose material id is n (the brush's TEX radio picks n). */
    uint8_t*    tex_px[EDITOR_TEX_MAX + 1];
    uint32_t    tex_w[EDITOR_TEX_MAX + 1], tex_h[EDITOR_TEX_MAX + 1];
    Entity*     brush_slider;
    Entity*     norm_slider;                ///< NORM slider: gradient step h (shared by both extractors)
    Entity*     wpow_slider;               ///< WPOW slider (mesh widget): dcon QEF per-edge weight exponent 0..4
    Entity*     proj_slider;               ///< PROJ slider (mesh widget): snets Newton projection steps 0..2
    Entity*     voxo_slider;                ///< VOX OPACITY slider (mesh widget): voxel-wire overlay alpha 0..1
    float       voxw_opacity;               ///< wire overlay opacity 0..1 (default 0.5 = 50%)
    Entity*     view_btn, *save_btn, *load_btn;
    Entity*     mode_box;           ///< current-view label (editor-mode-uid)
    Entity*     voxw_box;           ///< VOXWIRE toggle (hexagon-3d icon, mesh widget): voxel-wireframe overlay in every view mode
    bool        view_btn_was, save_btn_was, load_btn_was;

    /* terrain generator node (editor/terragen.scm; sliders + GENERATE/CLEAR) */
    Entity*     tg_sizex, *tg_sizey;
    Entity*     tg_maxh, *tg_feature, *tg_seed, *tg_rocks, *tg_gen, *tg_clear;
    bool        tg_gen_was, tg_clear_was;
    SFTerrainParams terragen;       ///< live parameters read from the sliders

    /* lights node (editor/lights.scm): sun sliders + point-light editor */
    Entity*     lt_sunx, *lt_suny, *lt_sunz, *lt_amb, *lt_sunint;
    Entity*     lt_list, *lt_px, *lt_py, *lt_pz, *lt_pr, *lt_pg, *lt_pb, *lt_pint;  ///< lt_list = LIGHTS LIST (ListView plugin)
    int         lt_list_n;         ///< point_count the list items were last rebuilt for (-1 = never)
    int         lt_list_sel_last;  ///< last list row selection (edge-detect list vs scene changes)
    Entity*     lt_add, *lt_del;
    bool        lt_add_was, lt_del_was;
    Entity*     lt_gizmo_box;   ///< GIZMOS toggle (gizmo icon, lights widget): show/hide all light gizmos
    bool        show_gizmos;    ///< light gizmos (markers, sun arrow, axis triad) visible — default ON
    EditorPointLight points[EDITOR_MAX_POINT_LIGHTS];  ///< active point lights
    uint32_t    point_count;         ///< how many of points[] are active
    int         light_sel;           ///< scene-selected light: -1 = the sun (default), >=0 = point index

    /** @brief Blender-like transform of the selected light (G/S/R). */
    enum {
        XFORM_NONE = 0,
        XFORM_GRAB,      ///< G — move (free = xy plane at the light's z)
        XFORM_SCALE,     ///< S — scale intensity
        XFORM_ROTATE     ///< R — orbit the position around the origin
    };
    int         xform_mode;          ///< active XFORM_* (XFORM_NONE = idle)
    int         xform_axis;          ///< -1 = free, else 0/1/2 = constrain to X/Y/Z
    EditorPointLight xform_saved;   ///< pre-transform state (cancel restores)
    EditorPointLight xform_ref;     ///< motion reference, re-based to the actual current state on each X/Y/Z press
    int         xform_mx, xform_my; ///< mouse position at the last begin/axis press
    ltrb32u     marker_rects[EDITOR_MAX_POINT_LIGHTS + 2];  ///< FG marker stamps (slot MAX = sun gizmo, MAX+1 = axis triad)
    bool        marker_valid[EDITOR_MAX_POINT_LIGHTS + 2];

    /* the authoritative world + derived render caches */
    SField      world;
    SNetsCtx    snctx;             ///< snets extraction scratch (reused per chunk)
    DConCtx     dconctx;           ///< dual-contouring extraction scratch
    int         extractor;         ///< active extractor (EXT_*); a switch = full remesh
    SNMesh*     meshes;            ///< per-chunk extracted meshes (index-stable)
    uint32_t    mesh_cap;
    SwAabb*     mesh_aabb;         ///< per-chunk world AABBs, cached per remesh (sw_pick pre-filter)
    uint32_t    picks_this_pump;   ///< hover picks already done this event pump (cap: 1)
    bool        slider_grab;     ///< slider/encoder drag active: OS cursor hidden + unmovable
    float       grab_x, grab_y;    ///< window coords where the drag was pressed (warp-back target)
    float       virt_x, virt_y;   ///< virtual cursor while grabbed (accumulates motion deltas)

    /* tuning (editor/tuning.scm; read back at startup) */
    EditorLight light;
    MaterialParams materials[8];
    float       brush_radius;
    uint8_t     brush_material;
    SFieldOp    brush_op;
    float       snets_iso;      ///< iso level (solid = sdf < iso); shared by both extractors
    float       snets_h;        ///< normal gradient step h; shared by both extractors
    int         snets_proj;     ///< snets Newton projection steps 0..2 (0 = plain average); SNetsCtx.proj
    float       dcon_wpow;      ///< dcon QEF per-edge sharpness exponent |n.e|^p (0 = uniform); DConCtx.wpow
    int         mesh_style;     ///< geometry style SN_STYLE_* (default SMOOTH); SNetsCtx.style / DConCtx.style
    float       norm_applied;   ///< NORM value last baked into the mesh (remesh fires on change at rest)
    float       wpow_applied;  ///< WPOW value last baked into the mesh
    int         proj_applied;   ///< PROJ value last baked into the mesh

    /* per-frame metrics (toolbar stats line) */
    double      remesh_ms;         ///< EMA of dirty-chunk remesh time
    uint32_t    dirty_last;        ///< chunks remeshed last frame
    uint32_t    dirty_left;        ///< chunks still dirty (drives frame pacing)
    uint64_t    tri_count;
    uint32_t    uploads_last;

    SDL_Window*     window;
    bool            quit;
    RendererContext renderer;

    bool        painting;      ///< LMB held down on the viewport (brush mode).
    uint32_t    paint_button;  ///< Which button is painting (LMB only; RMB is selection-only).
    SFCoord     paint_cell;    ///< Last brush centre (cell), for drag spacing.
    float       paint_z;       ///< Z plane locked at button press; drags paint on it.

    /** @brief Drag modes — what a held mouse button does on the viewport. */
    enum {
        DRAG_NONE = 0,
        DRAG_PAINT,            ///< LMB — brush strokes (z locked at press)
        DRAG_ROTATE,           ///< ALT + LMB — rotate the scene
        DRAG_SCALE,            ///< SHIFT + LMB — scale the scene
        DRAG_PAN,              ///< MMB — move around
    };
    int      drag_mode;        ///< Active DRAG_* while a button is held.
    uint32_t drag_button;       ///< The button that started the drag.
    int      last_fx, last_fy; ///< Previous cursor position (field coords, for deltas).
    int      mouse_fx, mouse_fy; ///< Current cursor position (for xform begin).

    bool        input_dirty;  ///< An input callback fired since the last frame.

    uint32_t    pending_w;    ///< Pending framebuffer resize (0 = none).
    uint32_t    pending_h;

#if defined(LOOM_RENDERER_VULKAN)
    MeshGpu     mesh_gpu;     ///< the GPU mesh render path (init'ed in editor_run)
#endif
} Editor;

/* forward declarations (defined further down in this file) */
static double editor_now_dbg(void);
static void editor_lights_sync_panel(Editor* restrict ed);   /* defined after editor_lights_show_point */

/** @brief Software palette derived from the tuning materials (meshsw needs
 *         0xRRGGBBAA colours; the GPU uses the float table directly). */
static MaterialParams g_sw_mats[8];
static uint32_t editor_sw_palette(uint8_t mat) {
    const MaterialParams* m = &g_sw_mats[mat < 8 ? mat : 1];
    const uint32_t r = (uint32_t)(m->r * 255.0f) & 0xFF;
    const uint32_t g = (uint32_t)(m->g * 255.0f) & 0xFF;
    const uint32_t b = (uint32_t)(m->b * 255.0f) & 0xFF;
    return 0xFFu | (b << 8) | (g << 16) | (r << 24);
}

/** @brief All-white palette (tests only): a constant base colour, so any
 *  raster pixel difference isolates the texture-slot contribution. */
static uint32_t editor_white_palette(uint8_t mat) {
    (void)mat;
    return 0xFFFFFFFFu;
}

/** @brief The editor instance the software overlay hook renders (the windowed
 *         and headless paths both set it after their Editor is built). */
static Editor* g_sw_ed = nullptr;
static float*  g_sw_zbuf = nullptr;

/**
 * @brief The software mesh overlay: the viewport plugin calls this at the end
 *        of its NG rebuild (editor/viewport.h). This is the render path for
 *        --headless and the OpenGL backend; the Vulkan backend renders the
 *        same meshes on the GPU instead (editor/mesh_gpu.h).
 */
/** @brief The albedo textures + uv transform for the software raster, from
 *  the editor state (null slot px = that slot untextured). uv spans the world
 *  bounds once. Slot n carries assets/<n>.png; the raster picks the slot by
 *  the triangle's material id. */
static SwTex editor_sw_tex(const Editor* restrict ed) {
    SwTex t;
    memset(&t, 0, sizeof t);
    if (ed->textured) {
        for (int n = 1; n <= EDITOR_TEX_MAX; ++n) {
            t.px[n] = ed->tex_px[n];
            t.w[n] = ed->tex_w[n];
            t.h[n] = ed->tex_h[n];
        }
        t.min_x = (float)ed->world.bmin.x;
        t.min_y = (float)ed->world.bmin.y;
        t.min_z = (float)ed->world.bmin.z;
        const float ex = (float)(ed->world.bmax.x - ed->world.bmin.x);
        const float ey = (float)(ed->world.bmax.y - ed->world.bmin.y);
        const float ez = (float)(ed->world.bmax.z - ed->world.bmin.z);
        t.inv_w = ex > 0.5f ? 1.0f / ex : 0.05f;   /* degenerate world: tile */
        t.inv_h = ey > 0.5f ? 1.0f / ey : 0.05f;
        t.inv_z = ez > 0.5f ? 1.0f / ez : 0.05f;
        t.mode = ed->tex_mode;
        t.blend = ed->tex_blend_on ? 1 : 0;   /* smooth the material border: mix slot(mat) with slot(nmat) by vertex tw */
    }
    return t;
}

static void editor_sw_overlay(Frame* restrict layer, const ltrb32u* restrict bounds,
                              const ViewTrig* restrict vt) {
    Editor* ed = g_sw_ed;
    if (!ed) return;
    /* SDF debug mode: the viewport plugin draws its own slice into NG — the
     * mesh raster must not cover it (the voxel wireframe is an FG overlay and
     * keeps the mesh visible underneath) */
    const int vmode = ((Viewport*)ed->viewport->extension)->mode;
    if (vmode == VP_MODE_SDF) return;
    EditorCam cam;
    editor_cam_from_trig(&cam, vt, layer->width, layer->height);
    if (!g_sw_zbuf)
        g_sw_zbuf = malloc((size_t)layer->width * layer->height * sizeof(float));
    const SwTex t = editor_sw_tex(ed);
    meshsw_raster(&cam, &ed->light, ed->points, ed->point_count, editor_sw_palette,
                  ed->meshes, ed->world.chunk_count,
                  nullptr, 0,
                  layer, bounds, g_sw_zbuf, sw_tex_any(&t) ? &t : nullptr);
}

/* --- UI construction --------------------------------------------------------- */

/** @brief Read an integer variable published by the s7 scripts. */
[[nodiscard]] static uint32_t editor_s7_uid(const Editor* restrict ed, const char* name) {
    s7_pointer v = s7_name_to_value(ed->s7, name);
    return s7_is_integer(v) ? (uint32_t)s7_integer(v) : 0;
}

/** @brief Read a float variable published by the s7 scripts (0 when absent). */
[[nodiscard]] static float editor_s7_float(s7_scheme* s7, const char* name, float def) {
    s7_pointer v = s7_name_to_value(s7, name);
    return s7_is_real(v) ? (float)s7_real(v) : def;
}

/** @brief Read a 3-element list variable (e.g. loom-sun). */
static bool editor_s7_vec3(s7_scheme* s7, const char* name, float out[3]) {
    s7_pointer v = s7_name_to_value(s7, name);
    if (!s7_is_list(s7, v) || s7_list_length(s7, v) < 3) return false;
    for (int i = 0; i < 3; ++i) {
        s7_pointer e = s7_list_ref(s7, v, i);
        if (!s7_is_real(e)) return false;
        out[i] = (float)s7_real(e);
    }
    return true;
}

/** @brief Read an integer (0xRRGGBBAA colour) variable published by the s7 scripts. */
[[nodiscard]] static inline uint32_t editor_s7_color(s7_scheme* s7, const char* name, uint32_t def) {
    s7_pointer v = s7_name_to_value(s7, name);
    return s7_is_integer(v) ? (uint32_t)s7_integer(v) : def;
}

/**
 * @brief Read the UI palette (editor/palette.scm — the dedicated colour file)
 *        and apply the viewport colours from it. The field library's own
 *        palette enum (field/geometry.h) is pinned to the same values by the
 *        headless palette check, so ALL UI colours trace back to palette.scm.
 */
static void editor_read_palette(Editor* restrict ed) {
    field_viewport_set_palette(
        editor_s7_color(ed->s7, "pal-editor-bg",            vp_col_background),
        editor_s7_color(ed->s7, "pal-grid",                 vp_col_grid),   /* major grid lines: visible but muted on pal-editor-bg */
        editor_s7_color(ed->s7, "pal-minor",                vp_col_grid_minor), /* unit (1-cell) grid lines: subtler */
        editor_s7_color(ed->s7, "pal-green",                vp_col_highlight),
        editor_s7_color(ed->s7, "pal-red",                  vp_col_slice_solid),  /* solid side stays warm */
        editor_s7_color(ed->s7, "pal-cyan",                 vp_col_slice_empty),
        editor_s7_color(ed->s7, "pal-selection-foreground", vp_col_selection_fg),
        editor_s7_color(ed->s7, "pal-accent",               vp_col_marker));  /* non-selected light markers; selected = pal-green (vp_col_highlight) */
    /* coordinate-axis markers at the selected light (editor-side palette entries) */
    vp_col_axis_x = editor_s7_color(ed->s7, "pal-axis-x", vp_col_axis_x);
    vp_col_axis_y = editor_s7_color(ed->s7, "pal-axis-y", vp_col_axis_y);
    vp_col_axis_z = editor_s7_color(ed->s7, "pal-axis-z", vp_col_axis_z);
}

/**
 * @brief Read the tuning table: light, brush defaults, and the material
 *        parameters (id r g b roughness metallic) that drive BOTH the GPU
 *        material uniform and the software palette.
 */
static void editor_read_tuning(Editor* restrict ed) {
    editor_materials_default(ed->materials);
    float sun[3];
    if (editor_s7_vec3(ed->s7, "loom-sun", sun)) {
        float l = sqrtf(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
        if (l < 1e-6f) l = 1.0f;
        ed->light.dx = sun[0] / l;
        ed->light.dy = sun[1] / l;
        ed->light.dz = sun[2] / l;
    } else {
        ed->light.dx = 0.45f; ed->light.dy = -0.30f; ed->light.dz = 0.84f;
    }
    ed->light.ambient = editor_s7_float(ed->s7, "loom-ambient", 0.30f);
    ed->light.intensity = editor_s7_float(ed->s7, "loom-sun-intensity", 1.0f);
    ed->brush_radius = editor_s7_float(ed->s7, "loom-brush-radius", 2.5f);
    ed->brush_material = (uint8_t)editor_s7_float(ed->s7, "loom-brush-material", 1.0f);
    ed->brush_op = SFIELD_UNION;
    ed->voxw_opacity = 0.5f;   /* matches field_viewport_voxw_alpha 0x80 and the scm DefaultValue */

    s7_pointer mats = s7_name_to_value(ed->s7, "loom-materials");
    if (s7_is_list(ed->s7, mats)) {
        const s7_int n = s7_list_length(ed->s7, mats);
        for (s7_int i = 0; i < n; ++i) {
            s7_pointer row = s7_list_ref(ed->s7, mats, i);
            if (!s7_is_list(ed->s7, row) || s7_list_length(ed->s7, row) < 6) continue;
            s7_pointer idv = s7_list_ref(ed->s7, row, 0);
            if (!s7_is_integer(idv)) continue;
            const int id = (int)s7_integer(idv);
            if (id < 1 || id > 7) continue;
            for (int k = 0; k < 5; ++k) {
                s7_pointer e = s7_list_ref(ed->s7, row, k + 1);
                if (!s7_is_real(e)) break;
                const float f = (float)s7_real(e);
                switch (k) {
                    case 0: ed->materials[id].r = f; break;
                    case 1: ed->materials[id].g = f; break;
                    case 2: ed->materials[id].b = f; break;
                    case 3: ed->materials[id].rough = f; break;
                    case 4: ed->materials[id].metal = f; break;
                }
            }
        }
    }
}

/**
 * @brief Create the field, then build the whole editor UI from s7 and grab
 *        the handles the host drives directly.
 */
static void editor_sidebar_attach_sprite(Editor* restrict ed);   /* defined with the polls below */
static void editor_fill_attach_sprite(Editor* restrict ed);      /* droplet icon on the texture widget's FILL button */
static void editor_freeze_attach_sprite(Editor* restrict ed);    /* stack-push icon on the brush widget's FREEZE toggle */
static void editor_shape_attach_sprite(Editor* restrict ed);     /* circle/square icons on the SHAPE radios */
static void editor_cong_attach_sprite(Editor* restrict ed);       /* congruent-to icon on the CONG toggle */
static void editor_voxw_attach_sprite(Editor* restrict ed);       /* hexagon-3d icon on the VOXWIRE toggle */
static void editor_gizmo_attach_sprite(Editor* restrict ed);      /* gizmo icon on the lights GIZMOS toggle */
static void editor_cong_stroke_end(Editor* restrict ed);         /* drop the CONG per-stroke top snapshot */

static void editor_build_ui(Editor* restrict ed, uint32_t w, uint32_t h) {
    LOOM_ERR("[editor] build_ui: field\n");
    /* Node capacity 16 (=> 17 with the root): the s7 node handles published by
     * init.scm (editor-*-node) are raw Node* captured at load-module time, and
     * fieldCreateNode reallocs the node array when capacity is exceeded — a
     * realloc during UI construction would dangle every handle published so
     * far. Reserve enough upfront that the array never moves while building. */
    Field* f = fieldCreateField(0, 0, w, h, 16, ROOT);
    ed->field = f;
    const uint32_t vp_type = field_viewport_register(f);
    field_viewport_bind_volume(&ed->world);
    field_plugin_listview_register(f);   /* registers the ST_LISTVIEW sector type */

    LOOM_ERR("[editor] build_ui: s7\n");
    s7_scheme* s7 = s7_init();
    ed->s7 = s7;
    field_s7_bind(s7, f);   /* *field*, constants, create-node / place-node / load-module / … */
    field_plugin_listview_s7_bind(s7);   /* ST_LISTVIEW + (listview-… …) */
    s7_define_variable(s7, "ST_VIEWPORT",     s7_make_integer(s7, (s7_int)vp_type));
    s7_define_variable(s7, "*editor-width*",  s7_make_integer(s7, (s7_int)w));
    s7_define_variable(s7, "*editor-height*", s7_make_integer(s7, (s7_int)h));

    /* Load the scripts in dependency order: helpers, tuning, node types, entry. */
    static const struct { const char* name; const char* src; s7_int bytes; } scm_files[] = {
        { "editor/common.scm",   editor_common_scm,   (s7_int)(sizeof(editor_common_scm) - 1)   },
        { "editor/tuning.scm",   editor_tuning_scm,   (s7_int)(sizeof(editor_tuning_scm) - 1)   },
        { "editor/palette.scm",  editor_palette_scm,  (s7_int)(sizeof(editor_palette_scm) - 1)  },
        { "editor/viewport.scm", editor_viewport_scm, (s7_int)(sizeof(editor_viewport_scm) - 1) },
        { "editor/sidebar.scm",  editor_sidebar_scm,  (s7_int)(sizeof(editor_sidebar_scm) - 1)  },
        { "editor/stats.scm",    editor_stats_scm,    (s7_int)(sizeof(editor_stats_scm) - 1)  },
        { "editor/toolbar.scm",  editor_toolbar_scm,  (s7_int)(sizeof(editor_toolbar_scm) - 1)  },
        { "editor/mesh.scm",    editor_mesh_scm,    (s7_int)(sizeof(editor_mesh_scm) - 1)    },
        { "editor/texture.scm",  editor_texture_scm,  (s7_int)(sizeof(editor_texture_scm) - 1)  },
        { "editor/terragen.scm", editor_terragen_scm, (s7_int)(sizeof(editor_terragen_scm) - 1) },
        { "editor/lights.scm",   editor_lights_scm,   (s7_int)(sizeof(editor_lights_scm) - 1)   },
        { "editor/placeholder.scm", editor_placeholder_scm, (s7_int)(sizeof(editor_placeholder_scm) - 1) },
        { "editor/init.scm",     editor_init_scm,     (s7_int)(sizeof(editor_init_scm) - 1)     },
    };
    for (size_t i = 0; i < sizeof(scm_files) / sizeof(scm_files[0]); ++i) {
        LOOM_ERR("[editor] loading %s (%lld bytes)\n", scm_files[i].name, (long long)scm_files[i].bytes);
        s7_load_c_string(s7, scm_files[i].src, scm_files[i].bytes);
    }
    editor_read_tuning(ed);
    memcpy(g_sw_mats, ed->materials, sizeof g_sw_mats);
    editor_read_palette(ed);   /* apply editor/palette.scm to the viewport */

    /* Fetch the handles the host drives directly. */
    s7_pointer vn = s7_name_to_value(s7, "editor-viewport-node");
    ed->viewport_node = s7_is_c_pointer(vn) ? (Node*)s7_c_pointer(vn) : nullptr;
    s7_pointer sn = s7_name_to_value(s7, "editor-sidebar-node");
    ed->sidebar_node  = s7_is_c_pointer(sn) ? (Node*)s7_c_pointer(sn) : nullptr;
    s7_pointer tn = s7_name_to_value(s7, "editor-toolbar-node");
    ed->toolbar_node  = s7_is_c_pointer(tn) ? (Node*)s7_c_pointer(tn) : nullptr;
    s7_pointer stn = s7_name_to_value(s7, "editor-stats-node");
    ed->stats_node    = s7_is_c_pointer(stn) ? (Node*)s7_c_pointer(stn) : nullptr;
    s7_pointer mn = s7_name_to_value(s7, "editor-mesh-node");
    ed->mesh_node     = s7_is_c_pointer(mn) ? (Node*)s7_c_pointer(mn) : nullptr;
    s7_pointer xn = s7_name_to_value(s7, "editor-texture-node");
    ed->texture_node  = s7_is_c_pointer(xn) ? (Node*)s7_c_pointer(xn) : nullptr;
    s7_pointer ln = s7_name_to_value(s7, "editor-lights-node");
    ed->lights_node   = s7_is_c_pointer(ln) ? (Node*)s7_c_pointer(ln) : nullptr;
    s7_pointer gn = s7_name_to_value(s7, "editor-terragen-node");
    ed->terragen_node = s7_is_c_pointer(gn) ? (Node*)s7_c_pointer(gn) : nullptr;
    s7_pointer pn = s7_name_to_value(s7, "editor-placeholder-node");
    ed->placeholder_node = s7_is_c_pointer(pn) ? (Node*)s7_c_pointer(pn) : nullptr;
    ed->sidebar_tb    = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-tb-uid"));
    ed->sidebar_mesh  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-mesh-uid"));
    ed->sidebar_tex   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-tex-uid"));
    ed->sidebar_stats = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-stats-uid"));
    ed->sidebar_lights = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-lights-uid"));
    ed->sidebar_terr  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sidebar-terr-uid"));
    ed->viewport      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-viewport-uid"));
    ed->fps_box       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-fps-uid"));
    ed->stats_box     = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-stats-uid"));
    ed->add_box       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-add-uid"));
    ed->sub_box       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-sub-uid"));
    ed->tex1_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex1-uid"));
    ed->tex2_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex2-uid"));
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n) {
        char name[32];
        snprintf(name, sizeof name, "editor-tex%d-uid", n);
        ed->tex_box[n] = field_find_entity_by_id(f, editor_s7_uid(ed, name));
    }
    ed->tex_box[1] = ed->tex1_box;
    ed->tex_box[2] = ed->tex2_box;
    ed->fill_btn      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-fill-uid"));
    ed->snets_box     = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-snets-uid"));
    ed->dcon_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-dcon-uid"));
    ed->texture_box   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-texture-uid"));
    ed->tex_planar_box = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex-planar-uid"));
    ed->tex_tri_box    = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex-tri-uid"));
    ed->blend_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex-blend-uid"));
    ed->blend_slider   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tex-blendw-uid"));
    ed->brush_slider  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-brush-uid"));
    ed->freeze_box    = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-freeze-uid"));
    ed->shape_circle_box = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-shape-circle-uid"));
    ed->shape_square_box = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-shape-square-uid"));
    ed->cong_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-cong-uid"));
    ed->norm_slider   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-norm-uid"));
    ed->wpow_slider   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-wpow-uid"));
    ed->proj_slider   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-proj-uid"));
    ed->style_smooth_box  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-style-smooth-uid"));
    ed->style_strict_box  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-style-strict-uid"));
    ed->style_crystal_box = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-style-crystal-uid"));
    ed->view_btn      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-view-uid"));
    ed->voxw_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-voxw-uid"));
    ed->voxo_slider   = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-voxo-uid"));
    ed->mode_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-mode-uid"));
    ed->save_btn      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-save-uid"));
    ed->load_btn      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-load-uid"));
    ed->tg_sizex      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-sizex-uid"));
    ed->tg_sizey      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-sizey-uid"));
    ed->tg_maxh       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-maxh-uid"));
    ed->tg_feature    = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-feature-uid"));
    ed->tg_seed       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-seed-uid"));
    ed->tg_rocks      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-rocks-uid"));
    ed->tg_gen        = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-gen-uid"));
    ed->tg_clear      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-tg-clear-uid"));
    ed->lt_sunx       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-sunx-uid"));
    ed->lt_suny       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-suny-uid"));
    ed->lt_sunz       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-sunz-uid"));
    ed->lt_amb        = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-amb-uid"));
    ed->lt_sunint     = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-sunint-uid"));
    ed->lt_list       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-list-uid"));
    ed->lt_px         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-px-uid"));
    ed->lt_py         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-py-uid"));
    ed->lt_pz         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-pz-uid"));
    ed->lt_pr         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-pr-uid"));
    ed->lt_pg         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-pg-uid"));
    ed->lt_pb         = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-pb-uid"));
    ed->lt_pint       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-pint-uid"));
    ed->lt_add        = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-add-uid"));
    ed->lt_del        = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-del-uid"));
    ed->lt_gizmo_box  = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-lt-gizmo-uid"));
    /* the panel starts showing the tuning-table sun (loom-sun/loom-ambient/
     * loom-sun-intensity read from tuning.scm above) */
    if (ed->lt_sunx) { ed->lt_sunx->value[CP_COARSE] = ed->light.dx; ed->lt_sunx->value[CP_FINE] = 0.0f; }
    if (ed->lt_suny) { ed->lt_suny->value[CP_COARSE] = ed->light.dy; ed->lt_suny->value[CP_FINE] = 0.0f; }
    if (ed->lt_sunz) { ed->lt_sunz->value[CP_COARSE] = ed->light.dz; ed->lt_sunz->value[CP_FINE] = 0.0f; }
    if (ed->lt_amb)  { ed->lt_amb->value[CP_COARSE]  = ed->light.ambient; ed->lt_amb->value[CP_FINE] = 0.0f; }
    if (ed->lt_sunint){ ed->lt_sunint->value[CP_COARSE] = ed->light.intensity; ed->lt_sunint->value[CP_FINE] = 0.0f; }
    /* with no point lights yet, the sun is the selected light (light_sel = -1) */
    ed->light_sel = -1;
    ed->show_gizmos = true;      /* the GIZMOS toggle defaults to ON (scm DefaultValue: 1) */
    ed->lt_list_n = -1;          /* force the first list rebuild on the first poll */
    ed->lt_list_sel_last = 0;   /* row 0 = "Sun" */
    if (!ed->viewport_node || !ed->sidebar_node || !ed->stats_node ||
        !ed->mesh_node || !ed->texture_node || !ed->lights_node || !ed->terragen_node ||
        !ed->placeholder_node ||
        !ed->sidebar_tb || !ed->sidebar_mesh || !ed->sidebar_tex || !ed->sidebar_stats ||
        !ed->sidebar_lights || !ed->sidebar_terr ||
        !ed->viewport || !ed->fps_box || !ed->stats_box ||
        !ed->add_box || !ed->sub_box || !ed->tex1_box || !ed->tex2_box || !ed->fill_btn ||
        !ed->tex_box[3] || !ed->tex_box[4] || !ed->tex_box[5] || !ed->tex_box[6] ||
        !ed->snets_box || !ed->dcon_box ||
        !ed->texture_box || !ed->tex_planar_box || !ed->tex_tri_box ||
        !ed->blend_box || !ed->blend_slider ||
        !ed->brush_slider || !ed->norm_slider || !ed->wpow_slider || !ed->proj_slider ||
        !ed->style_smooth_box || !ed->style_strict_box || !ed->style_crystal_box ||
        !ed->freeze_box ||
        !ed->shape_circle_box || !ed->shape_square_box || !ed->cong_box ||
        !ed->view_btn || !ed->mode_box || !ed->voxw_box || !ed->voxo_slider ||
        !ed->save_btn || !ed->load_btn ||
        !ed->tg_sizex || !ed->tg_sizey ||
        !ed->tg_maxh || !ed->tg_feature || !ed->tg_seed || !ed->tg_rocks ||
        !ed->tg_gen || !ed->tg_clear ||
        !ed->lt_gizmo_box)
        LOOM_ERR("[editor] init.scm did not publish the expected handles\n");

    /* Initial scene centering respects the left panel column: reserve its
     * width for the fit-to-window zoom and shift the initial pan right by
     * half of it, so the world origin projects to the CENTRE of the visible
     * area (sidebar strip + panel column) right of the panels, not the centre
     * of the whole window. */
    if (ed->viewport) {
        const uint32_t colw = editor_s7_uid(ed, "sidebar-width") + editor_s7_uid(ed, "texture-width");
        auto* vext = (Viewport*)ed->viewport->extension;
        vext->reserved_left = (float)colw;
        vext->pan_x = (float)colw * 0.5f;
        LOOM_ERR("[editor] view: left panel column %u px — scene centres in the remaining %ux%u\n",
                 colw, w - colw, h);
    }

    /* attach the brush-glyph sprite to the sidebar's sprite checkbox */
    editor_sidebar_attach_sprite(ed);
    /* attach the droplet icon to the texture widget's FILL button */
    editor_fill_attach_sprite(ed);
    /* attach the stack-push icon to the brush widget's FREEZE toggle */
    editor_freeze_attach_sprite(ed);
    /* attach the circle/square icons to the SHAPE radios */
    editor_shape_attach_sprite(ed);
    /* attach the congruent-to icon to the CONG toggle */
    editor_cong_attach_sprite(ed);
    /* attach the hexagon-3d icon to the mesh widget's VOXWIRE toggle */
    editor_voxw_attach_sprite(ed);
    /* attach the gizmo icon to the lights widget's GIZMOS toggle */
    editor_gizmo_attach_sprite(ed);

    /* Fold each slider's fine fraction into the coarse value at startup:
     * fieldCreateEntity splits default_value into coarse=(int)dv + fine=frac,
     * but field_draw_slider positions the grip from the coarse value ONLY —
     * a fractional default with a non-zero minimum (NORM: dv 0.5, min 0.1)
     * draws the grip beyond the left border until the first drag. Drags
     * write the total into coarse (fine is never touched after creation),
     * so folding once here is sufficient. Clamp into the slider's range. */
    for (uint32_t n = 0; n < f->nodes; ++n) {
        Node* node = &f->node[n];
        for (uint32_t i = 0; i < node->entities; ++i) {
            Entity* e = &node->at[i];
            if (e->type != ST_SLIDER) continue;
            auto sl = (Slider*)e->extension;
            float v = e->value[CP_COARSE] + e->value[CP_FINE];
            if (sl) {
                if (v < sl->range[0]) v = sl->range[0];
                if (v > sl->range[1]) v = sl->range[1];
            }
            e->value[CP_COARSE] = v;
            e->value[CP_FINE] = 0.0f;
        }
    }

    /* Normalise the viewport entity's bounds r/b (inclusive) — see viewport.h. */
    if (ed->viewport) field_viewport_set_size(ed->viewport, w, h);
}

/* --- world lifecycle ----------------------------------------------------------- */

/**
 * @brief Init the volume + extraction scratch. With @p seed_demo the demo scene
 *        is generated (bench/headless); the interactive window starts on an
 *        EMPTY grid — terrain is generated on demand via the GEN button.
 */
/* --- mesh-baked control rule ---------------------------------------------------
 * RULE (AGENTS.md #22): any SLIDER whose value is baked into the extracted
 * mesh at remesh time (extraction tunables NORM/WPOW/PROJ, texture-border
 * blend width, any future one) queues its full remesh only when the grip is
 * RELEASED — or the value is set programmatically (headless/tests) — never
 * mid-drag; mid-drag only the live value may move. Discrete clicks (radios,
 * toggles, buttons, the extractor switch) stay edge-triggered/immediate. */

/** @brief Mark every chunk dirty + repaint: queue a full remesh. */
static void editor_queue_full_remesh(Editor* restrict ed) {
    for (uint32_t i = 0; i < ed->world.chunk_count; ++i)
        ed->world.chunks[i].dirty = true;
    ed->field->repaint = true;
}

/** @brief True when the slider's grip is not held (released / never grabbed /
 *         set programmatically). Gate mesh-baked remesh queues on this. */
[[nodiscard]] static inline bool editor_slider_at_rest(const Editor* restrict ed,
                                                       const Entity* restrict s) {
    return !s || ed->field->pressed != s;
}

/**
 * @brief Switch the active iso-extractor (EXT_SNETS / EXT_DCON). Marks every
 *        chunk dirty so the next per-frame remesh rebuilds all meshes with
 *        the new algorithm; the mesh array and the downstream render path
 *        are extractor-agnostic. Discrete click — remesh is immediate.
 */
static void editor_set_extractor(Editor* restrict ed, int mode) {
    if (mode == ed->extractor) return;
    ed->extractor = mode;
    editor_queue_full_remesh(ed);
    LOOM_ERR("[editor] extractor: %s (full remesh queued)\n",
            mode == EXT_DCON ? "DUAL CONTOURING (QEF)" : "NAIVE SURFACE NETS");
}

static void editor_world_init(Editor* restrict ed, bool seed_demo) {
    auto ext = (Viewport*)ed->viewport->extension;
    sfield_init(&ed->world, 32,
                (SFCoord){ ext->bx0, ext->by0, ext->bz0 },
                (SFCoord){ ext->bx1, ext->by1, ext->bz1 });
    if (!snets_ctx_init(&ed->snctx, ed->world.chunk)) {
        LOOM_ERR("[editor] extraction scratch alloc failed\n");
        exit(1);
    }
    if (!dcon_ctx_init(&ed->dconctx, ed->world.chunk)) {
        LOOM_ERR("[editor] dcon scratch alloc failed\n");
        exit(1);
    }
    /* extractor tunable defaults (match the toolbar sliders' dv) */
    ed->snets_iso = 0.0f;
    ed->snets_h   = 0.5f;
    ed->snets_proj = 0;        /* plain crossing average (bitwise classic) */
    ed->dcon_wpow  = 0.0f;     /* uniform QEF weights (bitwise classic) */
    ed->mesh_style = SN_STYLE_SMOOTH;   /* bitwise classic geometry */
    ed->norm_applied = 0.5f;      /* matches the NORM slider default */
    ed->wpow_applied = 0.0f;
    ed->proj_applied = 0;
    /* texture-border blend defaults (match texture.scm's BLEND toggle/slider dv) */
    ed->tex_blend_on = false;
    ed->tex_blend_r  = 1.0f;
    ed->blend_r_applied = 1.0f;   /* matches the BLEND width slider default */
    ed->extractor = EXT_SNETS;
    if (seed_demo) sfield_scene_demo(&ed->world, 20260101u);
    /* LOOM_MESHER=dcon starts on the dual-contouring extractor (headless/tests) */
    {
        const char* ms = getenv("LOOM_MESHER");
        if (ms && strcmp(ms, "dcon") == 0) editor_set_extractor(ed, EXT_DCON);
    }
    ed->field->repaint = true;   /* draw the freshly built scene without input */
}

/* terragen SIZE X/Y slider limits (cells; 2048 max for now — a 2048² world is
 * 8192 chunks ≈ 1.6 GB of cell storage once generated). */
#define EDITOR_TERRAIN_MIN_SIZE 32u
#define EDITOR_TERRAIN_MAX_SIZE 2048u

/** @brief Default terrain-generator parameters (match terragen.scm defaults). */
static void editor_terragen_defaults(Editor* restrict ed) {
    ed->terragen = (SFTerrainParams){
        .seed = 20260101u, .max_height = 24.0f, .feature = 18.0f,
        .rocks = 20u, .material = 1, .size_x = 128, .size_y = 128
    };
}

/**
 * @brief Resize the workspace to @p sx × @p sy × (unchanged z) cells, centred
 *        on the origin. The SField is re-initialised IN PLACE — the viewport's
 *        bound volume pointer stays valid — and every derived per-chunk cache
 *        (host meshes + GPU vertex buffers) is dropped, because chunk indices
 *        restart from 0 and old buffers/revisions must not be reused. The
 *        ground grid is redrawn (signature invalidated) and refit to window.
 *        No-op when the bounds are unchanged.
 */
static void editor_world_resize(Editor* restrict ed, uint32_t sx, uint32_t sy) {
    auto ext = (Viewport*)ed->viewport->extension;
    const int32_t hx = (int32_t)(sx / 2), hy = (int32_t)(sy / 2);
    const SFCoord bmin = { -hx, -hy, ext->bz0 };
    const SFCoord bmax = { bmin.x + (int32_t)sx, bmin.y + (int32_t)sy, ext->bz1 };
    if (bmin.x == ed->world.bmin.x && bmin.y == ed->world.bmin.y &&
        bmin.z == ed->world.bmin.z && bmax.x == ed->world.bmax.x &&
        bmax.y == ed->world.bmax.y && bmax.z == ed->world.bmax.z)
        return;   /* size unchanged — keep the world (and its caches) as is */
    const uint32_t chunk = ed->world.chunk;
    editor_cong_stroke_end(ed);   /* the snapshot indexes the old world bounds */
    for (uint32_t i = 0; i < ed->mesh_cap; ++i) free(ed->meshes[i].v);
    free(ed->meshes);
    free(ed->mesh_aabb);
    ed->meshes = nullptr;
    ed->mesh_aabb = nullptr;
    ed->mesh_cap = 0;
#if defined(LOOM_RENDERER_VULKAN)
    mesh_gpu_reset_chunks(&ed->mesh_gpu, &ed->renderer);
#endif
    sfield_free(&ed->world);
    sfield_init(&ed->world, chunk, bmin, bmax);
    ext->bx0 = bmin.x; ext->by0 = bmin.y; ext->bz0 = bmin.z;
    ext->bx1 = bmax.x; ext->by1 = bmax.y; ext->bz1 = bmax.z;
    ext->sig_valid = false;        /* force the ground grid to redraw at the new extent */
    ext->hover_valid = false;
    field_viewport_fit_grid(ed->viewport);
    ed->field->repaint = true;
    LOOM_ERR("[editor] workspace resized: [%d..%d) x [%d..%d) x [%d..%d) cells\n",
           bmin.x, bmax.x, bmin.y, bmax.y, bmin.z, bmax.z);
}

/**
 * @brief GENERATE button (terragen node): apply the SIZE X/Y sliders (resize
 *        the workspace when changed), clear the volume and procedurally
 *        generate random terrain from the current slider parameters
 *        (deterministic per seed; the parameters are logged). The next
 *        per-frame remesh picks up the dirty chunks.
 */
static void editor_generate_terrain(Editor* restrict ed) {
    const double t0 = editor_now_dbg();
    ed->terragen.material = ed->brush_material;   /* uniform: loom-brush-material tuning value (no MAT slider anymore) */
    if (ed->terragen.size_x < EDITOR_TERRAIN_MIN_SIZE) ed->terragen.size_x = EDITOR_TERRAIN_MIN_SIZE;
    if (ed->terragen.size_x > EDITOR_TERRAIN_MAX_SIZE) ed->terragen.size_x = EDITOR_TERRAIN_MAX_SIZE;
    if (ed->terragen.size_y < EDITOR_TERRAIN_MIN_SIZE) ed->terragen.size_y = EDITOR_TERRAIN_MIN_SIZE;
    if (ed->terragen.size_y > EDITOR_TERRAIN_MAX_SIZE) ed->terragen.size_y = EDITOR_TERRAIN_MAX_SIZE;
    editor_world_resize(ed, ed->terragen.size_x, ed->terragen.size_y);
#if defined(LOOM_PERF)
    const double t_resized = editor_now_dbg();
#endif
    sfield_clear(&ed->world);
    sfield_scene_terrain(&ed->world, ed->terragen);
    ed->field->repaint = true;
#if defined(LOOM_PERF)
    LOOM_PERF_LOG("generate phases: resize %.1fms  clear+fill %.1fms  total %.1fms",
                  (t_resized - t0) * 1e3, (editor_now_dbg() - t_resized) * 1e3,
                  (editor_now_dbg() - t0) * 1e3);
#endif
    LOOM_ERR("[editor] GENERATE terrain: size %ux%u, seed %u, max height %.1f, feature %.1f, rocks %u, mat %u"
           " — %u chunks, %.1f ms\n",
           ed->terragen.size_x, ed->terragen.size_y,
           ed->terragen.seed, ed->terragen.max_height, ed->terragen.feature,
           ed->terragen.rocks, ed->terragen.material,
           ed->world.chunk_count, (editor_now_dbg() - t0) * 1e3);
}

/** @brief CLEAR button (terragen node): empty the volume (back to the grid). */
static void editor_clear_world(Editor* restrict ed) {
    sfield_clear(&ed->world);
    ed->field->repaint = true;
    LOOM_ERR("[editor] CLEAR: volume empty\n");
}

/** @brief Sentinel in Editor.cong_snap: column not captured yet this stroke. */
#define EDITOR_CONG_SNAP_EMPTY INT32_MIN

/** @brief Begin a CONG stroke (brush PRESS): allocate the per-column top
 *  snapshot, all entries "not captured". The first CONG stamp that touches a
 *  column records its topmost solid cell AT THAT MOMENT — since the only
 *  edits during a stroke come from the brush itself, that equals the mesh
 *  state at press for every column the stroke reaches. Later stamps of the
 *  SAME stroke reuse the snapshot, so dragging back and forth over the same
 *  columns never piles layers up within one stroke. A new press re-snapshots,
 *  so edits from PREVIOUS strokes are respected again. No-op when a snapshot
 *  already exists; on alloc failure cong_snap stays nullptr and the brush
 *  falls back to live tops. */
static void editor_cong_stroke_begin(Editor* restrict ed) {
    if (ed->cong_snap) return;
    SField* f = &ed->world;
    const size_t n = (size_t)(f->bmax.x - f->bmin.x) * (size_t)(f->bmax.y - f->bmin.y);
    if (n == 0) return;
    ed->cong_snap = (int32_t*)malloc(n * sizeof(int32_t));
    if (ed->cong_snap)
        for (size_t i = 0; i < n; ++i) ed->cong_snap[i] = EDITOR_CONG_SNAP_EMPTY;
}

/** @brief End a CONG stroke (brush RELEASE): drop the snapshot. */
static void editor_cong_stroke_end(Editor* restrict ed) {
    free(ed->cong_snap);
    ed->cong_snap = nullptr;
}

/** @brief Live topmost solid cell of column (x,y), -1 when empty (test helper;
 *  also the no-snapshot fallback of editor_cong_stroke_top). */
static int32_t editor_col_top(const SField* restrict f, int32_t x, int32_t y) {
    for (int32_t z = f->bmax.z - 1; z >= f->bmin.z; --z)
        if (sfield_get_sdf(f, x, y, z) < 0.0f) return z;
    return -1;
}

/** @brief The reference top of column (x,y) for the CURRENT stroke: the
 *  snapshot value, capturing it from the live field on first touch. Falls
 *  back to the live topmost solid cell when no snapshot exists (no stroke /
 *  alloc failure). Returns -1 when the column has no solid cell. */
static int32_t editor_cong_stroke_top(Editor* restrict ed, const SField* restrict f,
                                      int32_t x, int32_t y) {
    if (!ed->cong_snap)
        return editor_col_top(f, x, y);
    const size_t idx = (size_t)(x - f->bmin.x) * (size_t)(f->bmax.y - f->bmin.y)
                     + (size_t)(y - f->bmin.y);
    int32_t top = ed->cong_snap[idx];
    if (top != EDITOR_CONG_SNAP_EMPTY) return top;
    top = editor_col_top(f, x, y);
    ed->cong_snap[idx] = top;
    return top;
}

/** @brief FILL button (texture widget, droplet icon): stamp a 1-cell-thick
 *  layer of the SELECTED texture index (the TEX radio's brush_material) on
 *  top of the existing terrain — one new solid cell directly above the
 *  topmost solid cell of every non-empty column. Empty columns and columns
 *  already touching the workspace ceiling are skipped. The brush box stamps
 *  exact SDF distances in its neighbourhood and marks the dirty region, so
 *  the surface between the new layer and the air/sides is real iso-zero,
 *  not a flag flip. */
static void editor_fill_layer(Editor* restrict ed) {
    SField* restrict f = &ed->world;
    const uint8_t mat = (uint8_t)ed->brush_material;
    uint64_t stamped = 0;
    uint32_t cols = 0;
    { LOOM_ZONE("editor:fill_layer");
    for (int32_t y = f->bmin.y; y < f->bmax.y; ++y)
        for (int32_t x = f->bmin.x; x < f->bmax.x; ++x) {
            int32_t top = -1;   /* topmost solid cell of the column */
            for (int32_t z = f->bmax.z - 1; z >= f->bmin.z; --z)
                if (sfield_get_sdf(f, x, y, z) < 0.0f) { top = z; break; }
            if (top < 0) continue;               /* empty column: no terrain */
            if (top + 1 >= f->bmax.z) continue;  /* no room above */
            /* box centred on the target cell's centre (x+0.5, y+0.5, top+1.5)
             * with half-extents just over 0.5 claims EXACTLY that one cell
             * (d < 0) and writes exact distances to its neighbours (d > 0),
             * leaving the existing top cell untouched */
            stamped += sfield_brush_box_f(f, (float)x + 0.5f, (float)y + 0.5f,
                                          (float)(top + 1) + 0.5f,
                                          0.51f, 0.51f, 0.51f, 0.0f, mat, SFIELD_UNION);
            ++cols;
        }
    LOOM_ZONE_END(); }
    ed->field->repaint = true;
    LOOM_ERR("[editor] FILL: 1-cell layer of texture %u above the terrain — %u columns, %llu cells changed\n",
             mat, cols, (unsigned long long)stamped);
}

/** @brief Ensure the per-chunk mesh array covers the volume's chunks. */
static void editor_meshes_sync(Editor* restrict ed) {
    if (ed->mesh_cap < ed->world.chunk_count) {
        const uint32_t old = ed->mesh_cap;
        ed->meshes = realloc(ed->meshes, ed->world.chunk_count * sizeof(SNMesh));
        memset(ed->meshes + old, 0,
               (ed->world.chunk_count - old) * sizeof(SNMesh));
        ed->mesh_aabb = realloc(ed->mesh_aabb, ed->world.chunk_count * sizeof(SwAabb));
        memset(ed->mesh_aabb + old, 0,
               (ed->world.chunk_count - old) * sizeof(SwAabb));   /* valid=false */
        ed->mesh_cap = ed->world.chunk_count;
    }
}

/**
 * @brief Remesh dirty chunks, each ONCE at most (the extractor clears the
 *        dirty flag — this is the only consumer of the flags). With
 *        @p budget_s > 0, stop once the budget is spent (always finishing at
 *        least one chunk) and leave the rest dirty for the next frame.
 *        The interactive loop calls this with a small per-frame budget so a
 *        GENERATE-sized remesh (hundreds of ms at 1024^2) drains over many
 *        frames instead of freezing the UI in one frame; tests and bench
 *        call the unlimited editor_remesh_dirty. Extraction reads the field,
 *        never neighbour meshes, so deferring chunks is crack-free — their
 *        border vertices are recomputed from identical world samples whenever
 *        they do remesh. Updates the host metrics.
 */
static void editor_remesh_dirty_impl(Editor* restrict ed, double budget_s) {
    editor_meshes_sync(ed);
    /* push the toolbar tunables into the extraction scratch (both extractors
     * share the iso level and the normal gradient step) */
    ed->snctx.iso   = ed->snets_iso;
    ed->snctx.h     = ed->snets_h;
    ed->snctx.proj  = ed->snets_proj;
    ed->snctx.style = ed->mesh_style;
    ed->dconctx.iso = ed->snets_iso;
    ed->dconctx.h   = ed->snets_h;
    ed->dconctx.wpow = ed->dcon_wpow;
    ed->dconctx.style = ed->mesh_style;
    /* the blend weight is baked into the vertices at extraction, so the
     * BLEND state goes to the scratch too (0 = off -> hard border) */
    ed->snctx.tex_blend  = ed->tex_blend_on ? ed->tex_blend_r : 0.0f;
    ed->dconctx.tex_blend = ed->snctx.tex_blend;
    ed->world.dirty_halo = 2 + (int)ceilf(ed->snets_h);   /* keep marking in sync with NORM */
    uint32_t dirty = 0;
    const double t0 = editor_now_dbg();
    double spent = 0.0;
    for (uint32_t i = 0; i < ed->world.chunk_count; ++i) {
        if (!ed->world.chunks[i].dirty) continue;
        if (dirty > 0 && budget_s > 0.0 && spent >= budget_s) break;
        if (ed->extractor == EXT_DCON)
            dcon_extract(&ed->world, i, &ed->dconctx, &ed->meshes[i]);
        else
            snets_extract(&ed->world, i, &ed->snctx, &ed->meshes[i]);
        sw_mesh_aabb(&ed->meshes[i], &ed->mesh_aabb[i]);   /* pick pre-filter cache */
        ++dirty;
        spent = editor_now_dbg() - t0;
    }
    if (dirty) {
        const double ms = spent * 1e3;
        ed->remesh_ms = ed->remesh_ms > 0.0 ? ed->remesh_ms * 0.8 + ms * 0.2 : ms;
    }
    ed->dirty_last = dirty;
    uint32_t left = 0;
    for (uint32_t i = 0; i < ed->world.chunk_count; ++i)
        if (ed->world.chunks[i].dirty) ++left;
    ed->dirty_left = left;
    uint64_t tris = 0;
    for (uint32_t i = 0; i < ed->world.chunk_count && i < ed->mesh_cap; ++i)
        tris += ed->meshes[i].tri_count;
    ed->tri_count = tris;
#if defined(LOOM_PERF)
    if (dirty)
        LOOM_PERF_LOG("remesh %.2fms  chunks %u  dirty-left %u/%u  tris %llu",
                      spent * 1e3, dirty, left, ed->world.chunk_count,
                      (unsigned long long)ed->tri_count);
#endif
}

/** @brief Remesh ALL dirty chunks now (tests, bench, headless capture). */
static void editor_remesh_dirty(Editor* restrict ed) {
    editor_remesh_dirty_impl(ed, -1.0);
}

/* Per-frame remesh budget: 6 ms of extraction per frame leaves the rest of the
 * frame to input + render, so the UI stays responsive while a large dirty
 * set (terrain GENERATE, big carve) drains over frames. */
#define EDITOR_REMESH_BUDGET_S 0.006

/** @brief The per-frame remesh step in the interactive loop (budgeted).
 *         @p busy = the frame already has input/redraw work — then keep the
 *         small budget so interaction stays smooth; on otherwise-idle frames
 *         (e.g. while a GENERATE dirty set drains) spend more per frame.
 *         Debug knob: LOOM_REMESH_MS=<ms> overrides both budgets (read once). */
static void editor_remesh_frame(Editor* restrict ed, bool busy) {
    static double budget_busy = -1.0, budget_idle = -1.0;
    if (budget_busy < 0.0) {
        const char* e = getenv("LOOM_REMESH_MS");
        budget_busy = e ? strtod(e, nullptr) * 1e-3 : EDITOR_REMESH_BUDGET_S;
        budget_idle = e ? budget_busy : 0.016;   /* idle frames: 16 ms */
    }
    editor_remesh_dirty_impl(ed, busy ? budget_busy : budget_idle);
}

/* --- editing --------------------------------------------------------------------- */

/** @brief FREEZE+CONG stamp: for every column inside the brush footprint
 *  (disc when SHAPE=circle, square otherwise; radius = BRUSH slider), find
 *  the column's reference top and stamp exactly one cell relative to it —
 *  UNION adds a cell at top+1 (skipped when the column is full), SUBTRACT
 *  removes the top cell. The reference is the per-stroke snapshot taken at
 *  brush PRESS (editor_cong_stroke_top): changes made by the tool DURING the
 *  same press..release drag are ignored, so dragging over the same columns
 *  repeatedly restamps the same layer instead of piling up; the next stroke
 *  re-snapshots and sees the terrain as it is then. Columns with no terrain
 *  are skipped (the brush does nothing there). */
static void editor_brush_congruent(Editor* restrict ed, float fx, float fy) {
    SField* restrict f = &ed->world;
    const float r = ed->brush_radius;
    const int32_t ri = (int32_t)ceilf(r);
    const int32_t cx = (int32_t)floorf(fx), cy = (int32_t)floorf(fy);
    uint64_t stamped = 0;
    { LOOM_ZONE("brush:congruent");
    for (int32_t y = cy - ri; y <= cy + ri; ++y)
        for (int32_t x = cx - ri; x <= cx + ri; ++x) {
            if (ed->brush_round) {
                const float dx = (float)x + 0.5f - fx, dy = (float)y + 0.5f - fy;
                if (sqrtf(dx * dx + dy * dy) > r) continue;   /* disc footprint */
            }
            if (x < f->bmin.x || x >= f->bmax.x || y < f->bmin.y || y >= f->bmax.y) continue;
            const int32_t top = editor_cong_stroke_top(ed, f, x, y);
            if (top < 0) continue;   /* no terrain here: do nothing */
            if (ed->brush_op == SFIELD_UNION) {
                if (top + 1 >= f->bmax.z) continue;   /* column full */
                stamped += sfield_brush_box_f(f, (float)x + 0.5f, (float)y + 0.5f,
                                              (float)(top + 1) + 0.5f,
                                              0.51f, 0.51f, 0.51f, 0.0f,
                                              ed->brush_material, SFIELD_UNION);
            } else {
                stamped += sfield_brush_box_f(f, (float)x + 0.5f, (float)y + 0.5f,
                                              (float)top + 0.5f,
                                              0.51f, 0.51f, 0.51f, 0.0f,
                                              ed->brush_material, SFIELD_SUBTRACT);
            }
        }
    LOOM_ZONE_END(); }
    if (stamped)
        LOOM_ERR("[editor] brush CONG (%s): %llu cells at terrain height\n",
                 ed->brush_op == SFIELD_UNION ? "ADD" : "SUB", (unsigned long long)stamped);
}

/** @brief Apply the current brush at a world point (press or drag step).
 *  FREEZE on: stamp a 1-voxel-thick layer instead of a ball — z snapped to
 *  the nearest cell centre, hz = 0.5 so exactly one z-layer is claimed per
 *  column (two adjacent cell centres are 1.0 apart, both can't be within
 *  0.5); the BRUSH slider still sets the XY radius. SHAPE: circle -> round
 *  footprint (sphere, or a true flat cylinder disc when frozen); square ->
 *  square -> box footprint (cube / 1-layer slab). FREEZE+CONG (congruent-to
 *  toggle): the 1-layer stamp follows the terrain height per column, referenced
 *  to the mesh state at brush PRESS — tool edits made during the same
 *  press..release drag are ignored; the next stroke re-snapshots. Does nothing
 *  over empty columns (editor_brush_congruent). */
static void editor_apply_brush_at(Editor* restrict ed, float x, float y, float z) {
    LOOM_ZONE("brush");
    const SFCoord c = { (int32_t)floorf(x), (int32_t)floorf(y), (int32_t)floorf(z) };
    if (ed->brush_freeze && ed->brush_congruent) {
        editor_cong_stroke_begin(ed);   /* no-op when the press already began it */
        editor_brush_congruent(ed, x, y);   /* 1 layer following the terrain per column */
    } else if (ed->brush_freeze) {
        const float cz = (float)c.z + 0.5f;   /* snap to the cell centre: exactly one z-layer */
        if (ed->brush_round)
            /* circle: true flat cylinder — 1 z-layer, circular xy footprint */
            sfield_brush_disc_f(&ed->world, x, y, cz, ed->brush_radius,
                                ed->brush_material, ed->brush_op);
        else
            /* square: 1-layer slab */
            sfield_brush_box_f(&ed->world, x, y, cz,
                               ed->brush_radius, ed->brush_radius, 0.5f, 0.0f,
                               ed->brush_material, ed->brush_op);
    } else if (ed->brush_round) {
        sfield_brush_sphere(&ed->world, c, ed->brush_radius,
                            ed->brush_material, ed->brush_op);
    } else {
        sfield_brush_box(&ed->world, c, ed->brush_radius, ed->brush_radius,
                         ed->brush_radius, 0.0f, ed->brush_material, ed->brush_op);
    }
    /* keep the SDF slice following the sculpt height for the debug view —
     * but ONLY while the SDF view is active; in other modes the slice stays
     * where the user left it (mouse wheel scrolls it in SDF mode) */
    auto ext = (Viewport*)ed->viewport->extension;
    if (ext->mode == VP_MODE_SDF) ext->slice_z = z;
    ed->field->repaint = true;
    LOOM_ZONE_END();
}

/** @brief Pick the mesh under a screen point (field coords). */
[[nodiscard]] static bool editor_pick(Editor* restrict ed, int fx, int fy, SwHit* restrict hit) {
    EditorCam cam;
    editor_cam_build(&cam, ed->viewport, ed->field->width, ed->field->height);
    SwRay ray;
    editor_cam_ray(&cam, (float)fx, (float)fy, &ray);
    editor_meshes_sync(ed);
#if defined(LOOM_PERF)
    const double pk0 = editor_now_dbg();
#endif
    const bool hit_ok = sw_pick(&ray, ed->meshes, ed->world.chunk_count, ed->mesh_aabb,
                                nullptr, nullptr, 0, hit);
#if defined(LOOM_PERF)
    LOOM_PERF_LOG("pick %.3fms at (%d,%d) hit=%d tris=%llu chunks=%u",
                  (editor_now_dbg() - pk0) * 1e3, fx, fy, (int)hit_ok,
                  (unsigned long long)ed->tri_count, ed->world.chunk_count);
#endif
    return hit_ok;
}

/** @brief LMB press: brush at the picked surface (or the ground plane). */
static void editor_brush_press(Editor* restrict ed, int x, int y) {
    if (ed->brush_freeze && ed->brush_congruent)
        editor_cong_stroke_begin(ed);   /* CONG references the mesh as of THIS press */
    SwHit hit;
    if (editor_pick(ed, x, y, &hit)) {
        /* nudge the brush centre out of the surface along the normal so ADD
         * grows outward and SUB carves inward from the visible point */
        float nl = sqrtf(hit.nx * hit.nx + hit.ny * hit.ny + hit.nz * hit.nz);
        if (nl < 1e-6f) { hit.nx = 0; hit.ny = 0; hit.nz = 1; nl = 1; }
        const float push = ed->brush_op == SFIELD_UNION ? 0.25f : -0.25f;
        const float bx = hit.px + hit.nx / nl * push;
        const float by = hit.py + hit.ny / nl * push;
        const float bz = hit.pz + hit.nz / nl * push;
        editor_apply_brush_at(ed, bx, by, bz);
        /* lock the drag plane at the stamped height (z-locked paint drags) */
        ed->paint_z = bz;
        ed->paint_cell = (SFCoord){ (int32_t)floorf(bx), (int32_t)floorf(by), (int32_t)floorf(bz) };
        field_viewport_set_hover(ed->viewport, true, hit.px, hit.py, hit.pz);
    } else {
        /* no mesh hit: stamp on the ground plane (old editor UX). Centre the
         * brush at z = radius so the blob RESTS on the z=0 plane — stamping
         * at z=0 would bury the lower half below the workspace floor and leave
         * a flat, z-less pancake at the minimum radius (1 cell thick). */
        float wx, wy;
        field_viewport_pick_plane(ed->viewport, x, y, 0, &wx, &wy);
        const float gz = ed->brush_radius;
        editor_apply_brush_at(ed, wx, wy, gz);
        ed->paint_z = gz;
        ed->paint_cell = (SFCoord){ (int32_t)floorf(wx), (int32_t)floorf(wy), (int32_t)floorf(gz) };
        field_viewport_set_hover(ed->viewport, true, wx, wy, gz);
    }
}

/* --- toolbar polling -------------------------------------------------------------- */

/** @brief Debug-view names, indexed by VP_MODE_* (toolbar label + logs). */
static const char* EDITOR_VIEW_NAMES[VP_MODE_LIMIT] = {
    "LIT", "WIREFRAME", "NORMALS", "MATERIAL", "SDF", "DIRTY"
};

/** @brief Set the debug view mode and update the toolbar's view label
 *         (tb-mode-uid) through the standard set-text binding. */
static void editor_set_view_mode(Editor* restrict ed, int32_t mode) {
    auto ext = (Viewport*)ed->viewport->extension;
    ext->mode = ((mode % VP_MODE_LIMIT) + VP_MODE_LIMIT) % VP_MODE_LIMIT;
    if (ed->mode_box) field_set_text_data(ed->mode_box, EDITOR_VIEW_NAMES[ext->mode]);
}

static void editor_sync_readouts(const Node* restrict node);   /* defined with the slider helpers below */

/** @brief Poll the toolbar controls: radio modes, sliders, buttons. */
/** @brief Resolve an asset path independent of the process CWD: tries the
 *  relative path from the CWD and its parent, then relative to the executable
 *  dir (and its parent / grandparent). Returns a malloc'd path of an existing
 *  file, or nullptr. */
static char* editor_find_asset(const char* restrict rel) {
    char cand[1200];
    static const char* cwd_pre[] = { "", "../" };
    for (int i = 0; i < 2; ++i) {
        snprintf(cand, sizeof cand, "%s%s", cwd_pre[i], rel);
        FILE* f = fopen(cand, "rb");
        if (f) { fclose(f); return strdup(cand); }
    }
    char exedir[1024];
    texture_exe_dir(exedir, sizeof exedir);
    if (exedir[0]) {
        static const char* exe_pre[] = { "", "../", "../../" };
        for (int i = 0; i < 3; ++i) {
            snprintf(cand, sizeof cand, "%s%s%s", exedir, exe_pre[i], rel);
            FILE* f = fopen(cand, "rb");
            if (f) { fclose(f); return strdup(cand); }
        }
    }
    return nullptr;
}

/** @brief TEXTURE checkbox handler: decode every albedo texture slot once
 *  (texture index n: the LOOM_TEXTURE<n> env path wins, else assets/<n>.png,
 *  resolved CWD- and exe-relative so the app may be launched from anywhere)
 *  and push the state to both mesh render paths — the Vulkan mesh (bindings
 *  2..2+EDITOR_TEX_MAX-1, one per slot) and the software raster (SwTex slots).
 *  A net part whose cells carry material id n is drawn with texture n.
 *  The decoded pixels are owned by the Editor; the GPU upload copies them. */
static void editor_set_texture(Editor* restrict ed, bool on) {
    if (on == ed->textured) return;
    ed->textured = on;
    ++field_viewport_tex_gen;   /* viewport full-redraw signature: re-raster the mesh overlay */
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n) {
        if (on && !ed->tex_px[n]) {
            char envname[32];
            snprintf(envname, sizeof envname, "LOOM_TEXTURE%d", n);
            const char* env = getenv(envname);
            char* path = nullptr;
            if (env && env[0]) {
                FILE* f = fopen(env, "rb");
                if (f) { fclose(f); path = strdup(env); }
            }
            if (!path) {
                char rel[64];
                snprintf(rel, sizeof rel, "assets/%d.png", n);
                path = editor_find_asset(rel);
            }
            if (path) {
                int w = 0, h = 0;
                uint8_t* px = texture_load_png(path, &w, &h);
                if (px && w >= 1 && h >= 1) {
                    ed->tex_px[n] = px;
                    ed->tex_w[n] = (uint32_t)w;
                    ed->tex_h[n] = (uint32_t)h;
                    LOOM_ERR("[editor] TEXTURE: decoded %s -> slot %d (%ux%u RGBA8)\n",
                             path, n, ed->tex_w[n], ed->tex_h[n]);
                } else {
                    free(px);
                    LOOM_ERR("[editor] TEXTURE: cannot decode %s\n", path);
                }
                free(path);
            }
        }
    }
    bool any = false;
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n)
        if (ed->tex_px[n]) { any = true; break; }
    if (on && !any)
        LOOM_ERR("[editor] TEXTURE ON but no assets/<n>.png found/decodable — plain materials stay\n");
    const bool eff = on && any;
#if defined(LOOM_RENDERER_VULKAN)
    {
        const uint8_t* px[EDITOR_TEX_MAX];
        uint32_t w[EDITOR_TEX_MAX], h[EDITOR_TEX_MAX];
        for (int s = 0; s < EDITOR_TEX_MAX; ++s) {
            px[s] = ed->tex_px[s + 1];
            w[s] = ed->tex_w[s + 1];
            h[s] = ed->tex_h[s + 1];
        }
        mesh_gpu_set_textures(&ed->mesh_gpu, &ed->renderer, px, w, h, EDITOR_TEX_MAX, eff);
    }
#endif
    /* force the viewport to re-raster (its full-redraw signature includes
     * the tex generation, so the software overlay picks the change up) */
    if (ed->viewport) ed->viewport->repaint = true;
    ed->field->repaint = true;
    LOOM_ERR("[editor] TEXTURE %s\n", eff ? "ON" : "OFF");
}

/* --- sidebar toggle icons ----------------------------------------------------
 * The sidebar's toggles are ST_SPRITE_CHECKBOXes: the host attaches a 2-frame
 * sprite (off/on) per toggle. Frames are (button − 2) px — the icon is 2 px
 * smaller than the button it belongs to — and the core draws the sprite
 * centred inside the widget bounds. Each frame carries widget bg + border
 * plus the icon SVG rasterized to fill the whole frame (PNG downscale as
 * fallback), tinted per
 * state from the palette: ON = pal-gray (#x546E7A), OFF = pal-icon-dim
 * (#x3A4E58, still brighter than the button bg #x2E3C43). copy_at skips
 * zero pixels, so the frame composites cleanly over the widget. */
static Sprite g_sidebar_spr[6];                 ///< toggle sprites: pencil/chart-candle/background/graph/lamp-2/mountain
static bool   g_sidebar_spr_ok[6];
static bool   g_sidebar_spr_icon[6];            ///< true when an icon glyph was used
static Sprite g_fill_spr;                       ///< FILL button sprite (droplet icon, texture widget)
static bool   g_fill_spr_ok;
static bool   g_fill_spr_icon;                  ///< true when the droplet glyph was used
static Sprite g_freeze_spr;                     ///< FREEZE toggle sprite (stack-push icon, brush widget)
static bool   g_freeze_spr_ok;
static bool   g_freeze_spr_icon;                ///< true when the stack-push glyph was used
static Sprite g_shape_spr[2];                   ///< SHAPE radio sprites (circle / square icons, brush widget)
static bool   g_shape_spr_ok[2];
static bool   g_shape_spr_icon[2];
static Sprite g_cong_spr;                       ///< CONG toggle sprite (congruent-to icon, brush widget)
static bool   g_cong_spr_ok;
static bool   g_cong_spr_icon;
static Sprite g_voxw_spr;                       ///< VOXWIRE toggle sprite (hexagon-3d icon, mesh widget)
static bool   g_voxw_spr_ok;
static bool   g_voxw_spr_icon;
static Sprite g_gizmo_spr;                      ///< GIZMOS toggle sprite (gizmo icon, lights widget)
static bool   g_gizmo_spr_ok;
static bool   g_gizmo_spr_icon;

/** @brief Build one 2-frame side×side sprite for a sidebar toggle: widget
 *  bg + border in both frames, plus the glyph. Glyph = the icon's SVG twin
 *  (icon_rel with .png -> .svg, e.g. assets/ui/icons/pencil.svg) rasterized at
 *  exactly side×side so it fills the WHOLE frame with the icon's own
 *  proportions (the icon is 2 px smaller than the button, and the sprite is
 *  what gets drawn centred in it); the PNG box-downscaled to side×side is the
 *  fallback. The glyph is tinted per frame — OFF with tint_off (a dimmer
 *  palette grey), ON with tint_on (pal-gray): the icons are single-colour on
 *  transparent, so RGB is replaced by the tint, alpha kept — blitted into BOTH
 *  frames. Last fallback: procedural filled circle in the on-frame. */
static void editor_sidebar_build_sprite(Sprite* restrict spr, bool* restrict icon_used,
                                        const char* restrict icon_rel, uint32_t side,
                                        uint32_t tint_off, uint32_t tint_on) {
    spr->data = (Frame*)calloc(2, sizeof(Frame));
    spr->width = side;
    spr->height = side;
    spr->nframes = 2;
    for (uint32_t f = 0; f < 2; ++f) {
        Frame* fr = &spr->data[f];
        field_frame_init(fr, side, side);
        field_draw_ltrb_f(fr, &(ltrb32u){ 0, 0, side, side }, BUTTONS);
        field_draw_ltrb_o(fr, &(ltrb32u){ 0, 0, side, side }, BORDER);
    }
    char* icon_path = editor_find_asset(icon_rel);
    /* 1) embedded SVG (#embed'ed at compile time — works with no assets on
     *    disk), looked up by basename of icon_rel without extension */
    uint8_t* glyph = nullptr;
    char used[256] = { 0 };
    {
        const char* base = strrchr(icon_rel, '/');
        base = base ? base + 1 : icon_rel;
        char stem[128];
        size_t bl = strlen(base), sl = bl;
        const char* dot = strrchr(base, '.');
        if (dot && dot != base) sl = (size_t)(dot - base);
        if (sl >= sizeof stem) sl = sizeof stem - 1;
        memcpy(stem, base, sl);
        stem[sl] = '\0';
        for (size_t i = 0; i < sizeof(editor_icons_svg) / sizeof(editor_icons_svg[0]); ++i)
            if (strcmp(editor_icons_svg[i].name, stem) == 0) {
                glyph = svg_icon_parse_rgba(editor_icons_svg[i].data, side);
                if (glyph) snprintf(used, sizeof used, "embedded:%s.svg", stem);
                break;
            }
    }
    /* 2) on-disk SVG twin of icon_rel: rasterized at exactly side x side, so
     *    the glyph fills the sprite with the icon's own proportions (the
     *    exported PNGs carry transparent padding). PNG box-downscale is the
     *    last file fallback. */
    if (!glyph && icon_path) {
        const size_t l = strlen(icon_path);
        if (l > 4 && strcmp(icon_path + l - 4, ".png") == 0) {
            char* svg_path = (char*)malloc(l + 1);
            memcpy(svg_path, icon_path, l - 4);
            memcpy(svg_path + l - 4, ".svg", 5);
            glyph = svg_icon_load_rgba(svg_path, side);
            if (glyph) snprintf(used, sizeof used, "%s", svg_path);
            free(svg_path);
        }
    }
    int iw = 0, ih = 0;
    uint8_t* ipx = (!glyph && icon_path) ? texture_load_png(icon_path, &iw, &ih) : nullptr;
    if (!glyph && ipx && iw >= (int)side && ih >= (int)side) {
        glyph = (uint8_t*)malloc((size_t)side * side * 4);
        for (uint32_t gy = 0; gy < side; ++gy)
            for (uint32_t gx = 0; gx < side; ++gx) {
                const uint32_t x0 = gx * (uint32_t)iw / side, x1 = (gx + 1) * (uint32_t)iw / side;
                const uint32_t y0 = gy * (uint32_t)ih / side, y1 = (gy + 1) * (uint32_t)ih / side;
                uint64_t sa = 0;
                for (uint32_t y = y0; y < y1; ++y)
                    for (uint32_t x = x0; x < x1; ++x)
                        sa += ipx[((size_t)y * (uint32_t)iw + x) * 4 + 3];
                uint8_t* o = glyph + ((size_t)gy * side + gx) * 4;
                const uint64_t n = (uint64_t)(x1 - x0) * (y1 - y0);
                o[3] = sa ? (uint8_t)(sa / n) : 0;   /* alpha only; rgb is tinted below */
                o[0] = o[1] = o[2] = 0;
            }
        snprintf(used, sizeof used, "%s", icon_path);
    }
    if (glyph) {
        for (uint32_t f = 0; f < 2; ++f) {
            const uint32_t tint = (f == 0 ? tint_off : tint_on) >> 8;   /* 0xRRGGBBAA -> rgb */
            const uint32_t tr = (tint >> 16) & 0xFF, tg = (tint >> 8) & 0xFF, tb = tint & 0xFF;
            for (uint32_t gy = 0; gy < side; ++gy)
                for (uint32_t gx = 0; gx < side; ++gx) {
                    const uint8_t* p = glyph + ((size_t)gy * side + gx) * 4;
                    if (p[3])   /* tint: replace the icon's black rgb, keep its alpha */
                        field_frame_set(&spr->data[f], gx, gy,
                            (uint32_t)p[3] |
                            ((uint32_t)tb << 8) |
                            ((uint32_t)tg << 16) |
                            ((uint32_t)tr << 24));
                }
        }
        *icon_used = true;
        LOOM_ERR("[editor] sidebar: icon %s -> %ux%u sprite, off tint %06x / on tint %06x\n",
                 used[0] ? used : "?", side, side, tint_off >> 8, tint_on >> 8);
        free(glyph);
    } else {
        const int32_t c = (int32_t)side / 2, r = (int32_t)side / 2 - 2;
        for (int32_t dy = -r; dy <= r; ++dy)
            for (int32_t dx = -r; dx <= r; ++dx)
                if (dx * dx + dy * dy <= r * r)
                    field_frame_set(&spr->data[1],
                                    (uint32_t)(c + dx), (uint32_t)(c + dy), ACCENT);
    }
    free(ipx);
    free(icon_path);
}

static void editor_sidebar_attach_sprite(Editor* restrict ed) {
    if (g_sidebar_spr_ok[0] || !ed->sidebar_tb) return;
    const uint32_t sbw = editor_s7_uid(ed, "sidebar-width");
    const uint32_t btn = sbw >= 4 ? sbw - 4 : 0;      /* the checkbox (button) side */
    const uint32_t side = btn >= 18 ? btn - 2 : btn;  /* icon = button - 2 px, centred on draw */
    if (side < 16) return;
    /* tints from the palette: ON = pal-gray (#x546E7A), OFF (dimmed) =
     * pal-icon-dim (#x3A4E58, between pal-second-background and pal-highlight,
     * still brighter than the button bg pal-buttons #x2E3C43). pal-icon-dim
     * is editor-side only, so read it back from palette.scm. */
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    const uint32_t tint_on = (uint32_t)GRAY;
    /* one sprite per toggle, icon by name: brush widget, mesh widget,
     * texture widget, stats panel */
    const struct { Entity* box; const char* icon; } icons[6] = {
        { ed->sidebar_tb,     "pencil"       },
        { ed->sidebar_mesh,   "chart-candle" },
        { ed->sidebar_tex,    "background"   },
        { ed->sidebar_stats,  "graph"        },
        { ed->sidebar_lights, "lamp-2"       },
        { ed->sidebar_terr,   "mountain"     },
    };
    for (int i = 0; i < 6; ++i) {
        if (!icons[i].box) continue;
        char rel[128];
        snprintf(rel, sizeof rel, "assets/ui/icons/%s.png", icons[i].icon);  /* basename drives the embedded SVG */
        editor_sidebar_build_sprite(&g_sidebar_spr[i], &g_sidebar_spr_icon[i],
                                    rel, side, tint_off, tint_on);
        ((Checkbox*)icons[i].box->extension)->sprite = &g_sidebar_spr[i];
        icons[i].box->repaint = true;
        g_sidebar_spr_ok[i] = true;
    }
}

static void editor_sidebar_free_sprite(void) {
    for (int i = 0; i < 6; ++i) {
        if (!g_sidebar_spr_ok[i]) continue;
        for (uint32_t f = 0; f < g_sidebar_spr[i].nframes; ++f)
            field_frame_flush(&g_sidebar_spr[i].data[f]);
        free(g_sidebar_spr[i].data);
        g_sidebar_spr[i].data = nullptr;
        g_sidebar_spr_ok[i] = false;
        g_sidebar_spr_icon[i] = false;
    }
    if (g_fill_spr_ok) {
        for (uint32_t f = 0; f < g_fill_spr.nframes; ++f)
            field_frame_flush(&g_fill_spr.data[f]);
        free(g_fill_spr.data);
        g_fill_spr.data = nullptr;
        g_fill_spr_ok = false;
        g_fill_spr_icon = false;
    }
    if (g_freeze_spr_ok) {
        for (uint32_t f = 0; f < g_freeze_spr.nframes; ++f)
            field_frame_flush(&g_freeze_spr.data[f]);
        free(g_freeze_spr.data);
        g_freeze_spr.data = nullptr;
        g_freeze_spr_ok = false;
        g_freeze_spr_icon = false;
    }
    for (int i = 0; i < 2; ++i) {
        if (!g_shape_spr_ok[i]) continue;
        for (uint32_t f = 0; f < g_shape_spr[i].nframes; ++f)
            field_frame_flush(&g_shape_spr[i].data[f]);
        free(g_shape_spr[i].data);
        g_shape_spr[i].data = nullptr;
        g_shape_spr_ok[i] = false;
        g_shape_spr_icon[i] = false;
    }
    if (g_cong_spr_ok) {
        for (uint32_t f = 0; f < g_cong_spr.nframes; ++f)
            field_frame_flush(&g_cong_spr.data[f]);
        free(g_cong_spr.data);
        g_cong_spr.data = nullptr;
        g_cong_spr_ok = false;
        g_cong_spr_icon = false;
    }
    if (g_voxw_spr_ok) {
        for (uint32_t f = 0; f < g_voxw_spr.nframes; ++f)
            field_frame_flush(&g_voxw_spr.data[f]);
        free(g_voxw_spr.data);
        g_voxw_spr.data = nullptr;
        g_voxw_spr_ok = false;
        g_voxw_spr_icon = false;
    }
    if (g_gizmo_spr_ok) {
        for (uint32_t f = 0; f < g_gizmo_spr.nframes; ++f)
            field_frame_flush(&g_gizmo_spr.data[f]);
        free(g_gizmo_spr.data);
        g_gizmo_spr.data = nullptr;
        g_gizmo_spr_ok = false;
        g_gizmo_spr_icon = false;
    }
}

/** @brief Attach the circle/square icon sprites to the brush widget's SHAPE
 *  radio pair (ST_SPRITE_CHECKBOX + RADIO, row 3) — same 2-frame sprite as the
 *  sidebar toggles: frame 0 = off (dim glyph), frame 1 = selected. */
static void editor_shape_attach_sprite(Editor* restrict ed) {
    if (g_shape_spr_ok[0] || !ed->shape_circle_box) return;
    const struct { Entity* box; const char* icon; } icons[2] = {
        { ed->shape_circle_box, "circle" },
        { ed->shape_square_box, "square" },
    };
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    for (int i = 0; i < 2; ++i) {
        if (!icons[i].box) continue;
        const uint32_t bw = icons[i].box->width, bh = icons[i].box->height;
        const uint32_t btn = bw < bh ? bw : bh;
        const uint32_t side = btn >= 2 ? btn - 2 : btn;   /* icon = button - 2 px, centred on draw */
        char rel[128];
        snprintf(rel, sizeof rel, "assets/ui/icons/%s.png", icons[i].icon);
        editor_sidebar_build_sprite(&g_shape_spr[i], &g_shape_spr_icon[i],
                                    rel, side, tint_off, (uint32_t)GRAY);
        ((Checkbox*)icons[i].box->extension)->sprite = &g_shape_spr[i];
        icons[i].box->repaint = true;
        g_shape_spr_ok[i] = true;
    }
}

/** @brief Attach the congruent-to icon sprite to the brush widget's CONG
 *  toggle (ST_SPRITE_CHECKBOX, between SHAPE and FREEZE) — same 2-frame
 *  sprite: frame 0 = off (dim), frame 1 = on. */
static void editor_cong_attach_sprite(Editor* restrict ed) {
    if (g_cong_spr_ok || !ed->cong_box) return;
    const uint32_t bw = ed->cong_box->width, bh = ed->cong_box->height;
    const uint32_t btn = bw < bh ? bw : bh;
    const uint32_t side = btn >= 2 ? btn - 2 : btn;
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    editor_sidebar_build_sprite(&g_cong_spr, &g_cong_spr_icon,
                                "assets/ui/icons/congruent-to.png", side, tint_off, (uint32_t)GRAY);
    ((Checkbox*)ed->cong_box->extension)->sprite = &g_cong_spr;
    ed->cong_box->repaint = true;
    g_cong_spr_ok = true;
}

/** @brief Attach the hexagon-3d icon sprite to the mesh widget's VOXWIRE
 *  toggle (ST_SPRITE_CHECKBOX, right end of the VIEW row) — same 2-frame
 *  sprite: frame 0 = off (dim), frame 1 = on. */
static void editor_voxw_attach_sprite(Editor* restrict ed) {
    if (g_voxw_spr_ok || !ed->voxw_box) return;
    const uint32_t bw = ed->voxw_box->width, bh = ed->voxw_box->height;
    const uint32_t btn = bw < bh ? bw : bh;
    const uint32_t side = btn >= 2 ? btn - 2 : btn;
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    editor_sidebar_build_sprite(&g_voxw_spr, &g_voxw_spr_icon,
                                "assets/ui/icons/hexagon-3d.png", side, tint_off, (uint32_t)GRAY);
    ((Checkbox*)ed->voxw_box->extension)->sprite = &g_voxw_spr;
    ed->voxw_box->repaint = true;
    g_voxw_spr_ok = true;
}

/** @brief Attach the gizmo-icon sprite to the lights widget's GIZMOS toggle
 *  (ST_SPRITE_CHECKBOX, row 18 of the LIGHTS panel) — same 2-frame sprite:
 *  frame 0 = off (dim), frame 1 = on. DefaultValue: 1, so gizmos start ON. */
static void editor_gizmo_attach_sprite(Editor* restrict ed) {
    if (g_gizmo_spr_ok || !ed->lt_gizmo_box) return;
    const uint32_t bw = ed->lt_gizmo_box->width, bh = ed->lt_gizmo_box->height;
    const uint32_t btn = bw < bh ? bw : bh;
    const uint32_t side = btn >= 2 ? btn - 2 : btn;
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    editor_sidebar_build_sprite(&g_gizmo_spr, &g_gizmo_spr_icon,
                                "assets/ui/icons/gizmo.png", side, tint_off, (uint32_t)GRAY);
    ((Checkbox*)ed->lt_gizmo_box->extension)->sprite = &g_gizmo_spr;
    ed->lt_gizmo_box->repaint = true;
    g_gizmo_spr_ok = true;
}

/** @brief Attach the stack-push-icon sprite to the brush widget's FREEZE toggle
 *  (ST_SPRITE_CHECKBOX, right end of the ADD/SUB rows) — same 2-frame sprite
 *  as the sidebar toggles: frame 0 = off (dim glyph), frame 1 = on. */
static void editor_freeze_attach_sprite(Editor* restrict ed) {
    if (g_freeze_spr_ok || !ed->freeze_box) return;
    const uint32_t bw = ed->freeze_box->width, bh = ed->freeze_box->height;
    const uint32_t btn = bw < bh ? bw : bh;
    const uint32_t side = btn >= 2 ? btn - 2 : btn;   /* icon = button - 2 px, centred on draw */
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    editor_sidebar_build_sprite(&g_freeze_spr, &g_freeze_spr_icon,
                                "assets/ui/icons/stack-push.png", side, tint_off, (uint32_t)GRAY);
    ((Checkbox*)ed->freeze_box->extension)->sprite = &g_freeze_spr;
    ed->freeze_box->repaint = true;
    g_freeze_spr_ok = true;
}

/** @brief Attach the droplet-icon sprite to the texture widget's FILL button
 *  (ST_SPRITE_BUTTON, right end of row 0). Same 2-frame button-face sprite as
 *  the sidebar toggles — frame 0 = unpressed (dim glyph), frame 1 = pressed —
 *  built by editor_sidebar_build_sprite from the embedded droplet.svg. The
 *  sprite is (button − 2) px and the core draws it centred in the widget. */
static void editor_fill_attach_sprite(Editor* restrict ed) {
    if (g_fill_spr_ok || !ed->fill_btn) return;
    /* icon = button - 2 px, centred on draw; the button is a square the side
     * of the TEX grid's height (tx-grid-side in texture.scm) */
    const uint32_t bw = ed->fill_btn->width, bh = ed->fill_btn->height;
    const uint32_t btn = bw < bh ? bw : bh;
    const uint32_t side = btn >= 2 ? btn - 2 : btn;
    s7_pointer dv = s7_name_to_value(ed->s7, "pal-icon-dim");
    const uint32_t tint_off = s7_is_integer(dv) ? (uint32_t)s7_integer(dv) : 0x3A4E58FFu;
    editor_sidebar_build_sprite(&g_fill_spr, &g_fill_spr_icon,
                                "assets/ui/icons/droplet.png", side, tint_off, (uint32_t)GRAY);
    ((SpriteButton*)ed->fill_btn->extension)->sprite = &g_fill_spr;
    ed->fill_btn->repaint = true;
    g_fill_spr_ok = true;
}

/** @brief Sidebar strip poll: each toggle checkbox shows/hides its docked
 *  panel node (brush / mesh / texture / stats / lights / terragen). */
static void editor_poll_sidebar(Editor* restrict ed) {
    const struct { Entity* box; Node* node; const char* name; } toggles[6] = {
        { ed->sidebar_tb,     ed->toolbar_node,  "brush"    },
        { ed->sidebar_mesh,   ed->mesh_node,     "mesh"     },
        { ed->sidebar_tex,    ed->texture_node,  "texture"  },
        { ed->sidebar_stats,  ed->stats_node,    "stats"    },
        { ed->sidebar_lights, ed->lights_node,   "lights"   },
        { ed->sidebar_terr,   ed->terragen_node, "terragen" },
    };
    for (int i = 0; i < 6; ++i) {
        if (!toggles[i].box || !toggles[i].node) continue;
        const bool show = toggles[i].box->value[CP_COARSE] > 0.5f;
        if (show == toggles[i].node->visible) continue;
        /* erases/restores the node's rect in all layers + stencils */
        field_set_node_visible(ed->field, toggles[i].node, show);
        /* force a FULL viewport rebuild so the freed/covered rect is repainted
         * (a plain repaint flag alone would skip the NG rebuild: signature
         * unchanged) */
        if (ed->viewport) {
            auto* vext = (Viewport*)ed->viewport->extension;
            vext->sig_valid = false;
            ed->viewport->repaint = true;
        }
        ed->field->repaint = true;
        LOOM_ERR("[editor] sidebar: %s panel %s\n", toggles[i].name, show ? "shown" : "hidden");
    }
}

/** @brief Poll the brush widget (toolbar.scm): ADD/SUB radio + BRUSH radius.
 *  (The TEX texture-index picker lives in the texture widget — editor_poll_texture.) */
static void editor_poll_toolbar(Editor* restrict ed) {
    if (ed->add_box && ed->add_box->value[CP_COARSE] > 0.5f) ed->brush_op = SFIELD_UNION;
    else if (ed->sub_box && ed->sub_box->value[CP_COARSE] > 0.5f) ed->brush_op = SFIELD_SUBTRACT;
    /* FREEZE toggle (stack-push icon): plain flip, no edge — when ON the
     * brush stamps only a 1-voxel-thick layer (editor_apply_brush_at) */
    if (ed->freeze_box)
        ed->brush_freeze = ed->freeze_box->value[CP_COARSE] > 0.5f;
    /* SHAPE radio group 5 (circle default / square): the brush footprint */
    ed->brush_round = !(ed->shape_square_box && ed->shape_square_box->value[CP_COARSE] > 0.5f);
    /* CONG toggle (congruent-to icon): only meaningful with FREEZE on — the
     * 1-layer stamp then follows the terrain height per column */
    if (ed->cong_box)
        ed->brush_congruent = ed->cong_box->value[CP_COARSE] > 0.5f;
    if (ed->brush_slider) {
        const float v = ed->brush_slider->value[CP_COARSE] + ed->brush_slider->value[CP_FINE];
        /* the slider's min is the minimal usable radius — clamp, never dead-zone */
        ed->brush_radius = v < EDITOR_BRUSH_RADIUS_MIN ? EDITOR_BRUSH_RADIUS_MIN : v;
    }
    editor_sync_readouts(ed->toolbar_node);
}

/** @brief Poll the texture widget (texture.scm): the TEXTURE toggle. ON
 *  decodes the PNG once and enables the albedo texture on the mesh renderer
 *  (textures live on the net mesh, not on the plane layers); OFF drops back
 *  to plain material colours. Edge-triggered. */
static void editor_poll_texture(Editor* restrict ed) {
    if (ed->texture_box) {
        const bool on = ed->texture_box->value[CP_COARSE] > 0.5f;
        if (on != ed->textured) editor_set_texture(ed, on);
    }
    /* TEX radio grid (group 4, rows 1..2): the texture index the brush
     * stamps as the cells' material id — net parts drawn with n render with
     * n.png (assets/<n>.png), n = 1..EDITOR_TEX_MAX. The other grid slots
     * are TRANSPARENT placeholders and cannot be set. */
    ed->brush_material = 1;
    for (int n = EDITOR_TEX_MAX; n >= 1; --n)
        if (ed->tex_box[n] && ed->tex_box[n]->value[CP_COARSE] > 0.5f) {
            ed->brush_material = n;
            break;
        }
    /* FILL button (droplet icon): rising edge stamps a 1-cell layer of the
     * selected TEX index above the existing terrain (the core's momentary
     * toggles on press AND back on release — fire once per click) */
    if (ed->fill_btn) {
        const bool down = ed->fill_btn->value[CP_COARSE] > 0.5f;
        if (down && !ed->fill_btn_was)
            editor_fill_layer(ed);
        ed->fill_btn_was = down;
    }
    /* mapping radio (group 3): PLANAR (default) / TRIPLANAR */
    const int want = (ed->tex_tri_box && ed->tex_tri_box->value[CP_COARSE] > 0.5f) ? 1 : 0;
    if (want != ed->tex_mode) {
        ed->tex_mode = want;
        ed->mesh_gpu.tex_mode = want;
        ++field_viewport_tex_gen;   /* software overlay must re-raster */
        LOOM_ERR("[editor] texture mapping: %s\n", want == 1 ? "triplanar" : "planar");
    }
    /* BLEND toggle: smooth the border between texture slot 1 and slot 2. The
     * blend weight is baked into the mesh vertices at extraction, so a change
     * queues a full remesh (like the extractor switch). Discrete click —
     * edge-triggered, immediate. */
    if (ed->blend_box) {
        const bool on = ed->blend_box->value[CP_COARSE] > 0.5f;
        if (on != ed->tex_blend_on) {
            ed->tex_blend_on = on;
            ed->mesh_gpu.tex_blend_on = on ? 1 : 0;
            ++field_viewport_tex_gen;   /* software overlay must re-raster */
            editor_queue_full_remesh(ed);
            LOOM_ERR("[editor] texture border BLEND %s (full remesh queued)\n",
                     on ? "ON" : "OFF");
        }
    }
    /* BLEND width slider: the material-neighbourhood radius (cells) the blend
     * weight is computed over at extraction; 0..2 (halo-limited). Mesh-baked
     * slider — per the rule (AGENTS.md #22) the full remesh queues on grip
     * RELEASE, not mid-drag; mid-drag only the live value moves. */
    if (ed->blend_slider) {
        const float v = ed->blend_slider->value[CP_COARSE] + ed->blend_slider->value[CP_FINE];
        const float c = v < 0.0f ? 0.0f : (v > 2.0f ? 2.0f : v);
        ed->tex_blend_r = c;
        if (c != ed->blend_r_applied && editor_slider_at_rest(ed, ed->blend_slider)) {
            ed->blend_r_applied = c;
            editor_queue_full_remesh(ed);
            LOOM_ERR("[editor] texture border blend width %.2f cells (full remesh queued on grip release)\n", c);
        }
    }
    editor_sync_readouts(ed->texture_node);   /* the BLEND slider's value readout */
}

/** @brief Poll the mesh/tools widget (mesh.scm): SNETS/DCON extractor radio,
 *  the STYLE radio (SMOOTH/STRICT/CRYSTAL), the extraction tunables (NORM h,
 *  WPOW, PROJ — a change at rest queues a full remesh), VIEW cycle, SAVE/LOAD.
 *  The extraction-baked sliders (NORM/WPOW/PROJ) only queue that remesh once the
 *  grip is RELEASED (field->pressed no longer on the slider) or when set
 *  programmatically; mid-drag just the live value moves. */
static void editor_poll_mesh(Editor* restrict ed) {
    /* MESH radio (group 2): SNETS (default) / DCON — a change queues a full
     * remesh with the new extractor via editor_set_extractor */
    if (ed->snets_box || ed->dcon_box) {
        const int want = (ed->dcon_box && ed->dcon_box->value[CP_COARSE] > 0.5f)
                         ? EXT_DCON : EXT_SNETS;
        if (want != ed->extractor) editor_set_extractor(ed, want);
    }
    if (ed->norm_slider) {
        const float v = ed->norm_slider->value[CP_COARSE] + ed->norm_slider->value[CP_FINE];
        ed->snets_h = v < 0.1f ? 0.1f : (v > 2.0f ? 2.0f : v);       /* cells */
        /* extraction reads up to 2+ceil(h) cells beyond a chunk (halo copy +
         * gradient step), so the dirty marking must reach that far or
         * un-remeshed neighbours keep stale border vertices (gaps) */
        ed->world.dirty_halo = 2 + (int)ceilf(ed->snets_h);
        /* h is baked into the vertex normals at extraction: while the grip is
         * held only the live value moves; on release a changed value queues the
         * full remesh, so the net updates without needing a field edit */
        if (ed->snets_h != ed->norm_applied && editor_slider_at_rest(ed, ed->norm_slider)) {
            ed->norm_applied = ed->snets_h;
            editor_queue_full_remesh(ed);
            LOOM_ERR("[editor] NORM h %.2f (full remesh queued on grip release)\n", ed->norm_applied);
        }
    }
    /* WPOW: dcon QEF per-edge sharpness exponent |n.e|^p — baked into the QEF
     * vertices at extraction; same grip-release remesh semantics as NORM */
    if (ed->wpow_slider) {
        const float v = ed->wpow_slider->value[CP_COARSE] + ed->wpow_slider->value[CP_FINE];
        const float c = v < 0.0f ? 0.0f : (v > 4.0f ? 4.0f : v);
        ed->dcon_wpow = c;
        if (c != ed->wpow_applied && editor_slider_at_rest(ed, ed->wpow_slider)) {
            ed->wpow_applied = c;
            editor_queue_full_remesh(ed);
            LOOM_ERR("[editor] dcon QEF wpow %.2f (full remesh queued on grip release)\n", c);
        }
    }
    /* PROJ: snets Newton projection steps (integer count 0..2) — likewise baked
     * into the vertices at extraction; same grip-release remesh semantics */
    if (ed->proj_slider) {
        const float v = ed->proj_slider->value[CP_COARSE] + ed->proj_slider->value[CP_FINE];
        int p = (int)floorf(v + 0.5f);
        if (p < 0) p = 0;
        if (p > 2) p = 2;
        ed->snets_proj = p;
        if (p != ed->proj_applied && editor_slider_at_rest(ed, ed->proj_slider)) {
            ed->proj_applied = p;
            editor_queue_full_remesh(ed);
            LOOM_ERR("[editor] snets proj steps %d (full remesh queued on grip release)\n", p);
        }
    }
    /* STYLE radio (group 5): SMOOTH (default) / STRICT / CRYSTAL — geometry
     * style of the active extractor; a change queues a full remesh */
    if (ed->style_smooth_box || ed->style_strict_box || ed->style_crystal_box) {
        const int want = (ed->style_strict_box && ed->style_strict_box->value[CP_COARSE] > 0.5f)
                         ? SN_STYLE_STRICT
                         : (ed->style_crystal_box && ed->style_crystal_box->value[CP_COARSE] > 0.5f)
                           ? SN_STYLE_CRYSTAL : SN_STYLE_SMOOTH;
        if (want != ed->mesh_style) {
            ed->mesh_style = want;
            editor_queue_full_remesh(ed);   /* discrete click — immediate */
            LOOM_ERR("[editor] mesh style %s (full remesh queued)\n",
                     want == SN_STYLE_STRICT ? "STRICT" : want == SN_STYLE_CRYSTAL ? "CRYSTAL" : "SMOOTH");
        }
    }
    if (ed->voxo_slider) {
        /* VOX OPACITY: wire-overlay alpha 0..1 -> 0..255; the viewport's scene
         * signature carries it (sig_voxa), so a change forces an FG restamp */
        float v = ed->voxo_slider->value[CP_COARSE] + ed->voxo_slider->value[CP_FINE];
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        ed->voxw_opacity = v;
        const uint8_t a = (uint8_t)(v * 255.0f + 0.5f);
        if (a != field_viewport_voxw_alpha) {
            field_viewport_voxw_alpha = a;
            ed->viewport->repaint = true;
            ed->field->repaint = true;
        }
    }
    auto ext = (Viewport*)ed->viewport->extension;
    if (ed->view_btn) {
        /* the core's momentary toggles on press AND toggles back on release
         * (field_set_button + field_release_button), so a full click = two
         * state changes — fire on the RISING EDGE only, once per click */
        const bool down = ed->view_btn->value[CP_COARSE] > 0.5f;
        if (down && !ed->view_btn_was) {
            editor_set_view_mode(ed, ext->mode + 1);
            LOOM_ERR("[editor] debug view: %d (%s)\n",
                    ext->mode, EDITOR_VIEW_NAMES[ext->mode]);
        }
        ed->view_btn_was = down;
    }
    if (ed->voxw_box) {
        /* VOXWIRE toggle (hexagon-3d): voxel-wireframe overlay ON TOP of the
         * current view mode — flips Viewport.voxel_wire; the viewport's scene
         * signature includes it, so the next draw restamps FG */
        const bool on = ed->voxw_box->value[CP_COARSE] > 0.5f;
        if (on != ext->voxel_wire) {
            ext->voxel_wire = on;
            ed->viewport->repaint = true;
            ed->field->repaint = true;
            LOOM_ERR("[editor] voxel wireframe overlay: %s\n", on ? "ON" : "OFF");
        }
    }
    if (ed->save_btn) {
        const bool down = ed->save_btn->value[CP_COARSE] > 0.5f;
        if (down && !ed->save_btn_was) {
            /* .manifold folder asset (manifest.scm + PLANE layers + exact SDF)
             * plus the scene light(s) as a top-level (light ...) key */
            LOOM_ERR("[editor] save: %s\n",
                   sfield_save_manifold(&ed->world, ed->materials, &ed->light,
                                        ed->points, ed->point_count, "loom-save.manifold")
                       ? "ok (loom-save.manifold/)" : "FAILED");
        }
        ed->save_btn_was = down;
    }
    if (ed->load_btn) {
        const bool down = ed->load_btn->value[CP_COARSE] > 0.5f;
        if (down && !ed->load_btn_was) {
            /* folder form or packed single file, both via the manifold reader;
             * a saved (light ...) key restores the scene light(s) as well */
            EditorLight nl = ed->light;
            EditorPointLight npts[EDITOR_MAX_POINT_LIGHTS];
            memcpy(npts, ed->points, sizeof npts);
            uint32_t nn = ed->point_count;
            if (sfield_load_manifold(&ed->world, ed->materials, "loom-save.manifold",
                                     &nl, npts, &nn)) {
                ed->light = nl;
                ed->point_count = nn > EDITOR_MAX_POINT_LIGHTS ? EDITOR_MAX_POINT_LIGHTS : nn;
                for (uint32_t i = 0; i < ed->point_count; ++i) ed->points[i] = npts[i];
                if (ed->point_count == 0) ed->light_sel = -1;
                else if (ed->light_sel < 0 || (uint32_t)ed->light_sel >= ed->point_count)
                    ed->light_sel = (int)ed->point_count - 1;
                editor_lights_sync_panel(ed);   /* panel sliders follow the load */
                ed->field->repaint = true;
                LOOM_ERR("[editor] load: ok (%u chunks, sun %.2f %.2f %.2f int %.2f, %u point lights)\n",
                       ed->world.chunk_count, ed->light.dx, ed->light.dy, ed->light.dz,
                       ed->light.intensity, ed->point_count);
            } else {
                LOOM_ERR("[editor] load: FAILED (loom-save.manifold present?)\n");
            }
        }
        ed->load_btn_was = down;
    }
    editor_sync_readouts(ed->mesh_node);
}

/**
 * @brief Poll the terrain-generator node: copy the parameter sliders into
 *        ed->terragen, fire GENERATE / CLEAR on the rising edge of a click.
 */
static void editor_poll_terragen(Editor* restrict ed) {
    if (ed->tg_sizex) {
        const float v = ed->tg_sizex->value[CP_COARSE] + ed->tg_sizex->value[CP_FINE];
        ed->terragen.size_x = (uint32_t)(v < (float)EDITOR_TERRAIN_MIN_SIZE ? (float)EDITOR_TERRAIN_MIN_SIZE
                                              : (v > (float)EDITOR_TERRAIN_MAX_SIZE ? (float)EDITOR_TERRAIN_MAX_SIZE : v));
    }
    if (ed->tg_sizey) {
        const float v = ed->tg_sizey->value[CP_COARSE] + ed->tg_sizey->value[CP_FINE];
        ed->terragen.size_y = (uint32_t)(v < (float)EDITOR_TERRAIN_MIN_SIZE ? (float)EDITOR_TERRAIN_MIN_SIZE
                                              : (v > (float)EDITOR_TERRAIN_MAX_SIZE ? (float)EDITOR_TERRAIN_MAX_SIZE : v));
    }
    if (ed->tg_maxh) {
        const float v = ed->tg_maxh->value[CP_COARSE] + ed->tg_maxh->value[CP_FINE];
        if (v >= 1.0f) ed->terragen.max_height = v > 40.0f ? 40.0f : v;
    }
    if (ed->tg_feature) {
        const float v = ed->tg_feature->value[CP_COARSE] + ed->tg_feature->value[CP_FINE];
        if (v >= 1.0f) ed->terragen.feature = v > 64.0f ? 64.0f : v;
    }
    if (ed->tg_seed) {
        const float v = ed->tg_seed->value[CP_COARSE] + ed->tg_seed->value[CP_FINE];
        if (v >= 1.0f) ed->terragen.seed = (uint32_t)(v > 9999999.0f ? 9999999.0f : v);
    }
    if (ed->tg_rocks) {
        const float v = ed->tg_rocks->value[CP_COARSE] + ed->tg_rocks->value[CP_FINE];
        ed->terragen.rocks = (uint32_t)(v < 0.0f ? 0.0f : (v > 60.0f ? 60.0f : v));
    }
    if (ed->tg_gen) {
        const bool down = ed->tg_gen->value[CP_COARSE] > 0.5f;
        if (down && !ed->tg_gen_was)
            editor_generate_terrain(ed);
        ed->tg_gen_was = down;
    }
    if (ed->tg_clear) {
        const bool down = ed->tg_clear->value[CP_COARSE] > 0.5f;
        if (down && !ed->tg_clear_was)
            editor_clear_world(ed);
        ed->tg_clear_was = down;
    }
    editor_sync_readouts(ed->tg_gen ? ed->tg_gen->parent : nullptr);
}

/* --- lights panel polling ---------------------------------------------------------- */

/** @brief Read a control slider (coarse + fine). */
[[nodiscard]] static inline float editor_slider_val(const Entity* restrict e) {
    return e ? e->value[CP_COARSE] + e->value[CP_FINE] : 0.0f;
}

/** @brief Write a control slider (coarse only, fine cleared). */
static inline void editor_set_slider(Entity* restrict e, float v) {
    if (e) { e->value[CP_COARSE] = v; e->value[CP_FINE] = 0.0f; }
}

/** @brief Find a slider's value readout: the TRANSPARENT text line in the
 *         same node on the slider's row, immediately right of it (the
 *         ui-label-slider layout in common.scm). */
[[nodiscard]] static Entity* editor_find_readout(Entity* restrict slider) {
    if (!slider || slider->type != ST_SLIDER || !slider->parent) return nullptr;
    Entity* best = nullptr;
    const Node* node = slider->parent;
    for (uint32_t i = 0; i < node->entities; ++i) {
        Entity* e = &node->at[i];
        if (e == slider || e->type != ST_TEXTBOX) continue;
        if (e->bounds.t != slider->bounds.t || e->bounds.l <= slider->bounds.l) continue;
        if (!best || e->bounds.l < best->bounds.l) best = e;
    }
    return best;
}

/** @brief Push a slider's current value into its readout textbox (only when
 *         the text changed, so an unchanged panel costs no repaint).
 *         Sliders with a zero fine step (SEED, ROCKS, PT SEL) print as
 *         integers, the rest with two decimals. */
static void editor_slider_readout(Entity* restrict slider) {
    Entity* ro = editor_find_readout(slider);
    if (!ro) return;
    const float v = editor_slider_val(slider);
    const auto sl = (const Slider*)slider->extension;
    char buf[24];
    if (sl && sl->step[CP_FINE] == 0.0f) snprintf(buf, sizeof buf, "%.0f", (double)v);
    else snprintf(buf, sizeof buf, "%.2f", (double)v);
    auto tb = (Textbox*)ro->extension;
    if (tb && strcmp(tb->text, buf) != 0) field_set_text_data(ro, buf);
}

/** @brief Refresh every slider's value readout in a panel node. Also folds
 *         the fine fraction into coarse each poll: wheel scrolls accumulate
 *         in CP_FINE (field_scroll_slider), but the grip is drawn from the
 *         coarse value only — folding keeps the grip tracking the wheel. */
static void editor_sync_readouts(const Node* restrict node) {
    if (!node) return;
    for (uint32_t i = 0; i < node->entities; ++i) {
        Entity* e = &node->at[i];
        if (e->type != ST_SLIDER) continue;
        if (e->value[CP_FINE] != 0.0f) {
            e->value[CP_COARSE] += e->value[CP_FINE];
            e->value[CP_FINE] = 0.0f;
        }
        editor_slider_readout(e);
    }
}

/** @brief Find a button's caption textbox: the textbox on the button's row
 *         whose bounds lie INSIDE the button (the centred caption layout of
 *         ui-button in common.scm). */
[[nodiscard]] static Entity* editor_find_caption(Entity* restrict btn) {
    if (!btn || !btn->parent) return nullptr;
    for (uint32_t i = 0; i < btn->parent->entities; ++i) {
        Entity* e = &btn->parent->at[i];
        if (e == btn || e->type != ST_TEXTBOX) continue;
        if (e->bounds.t != btn->bounds.t) continue;
        if (e->bounds.l >= btn->bounds.l && e->bounds.r <= btn->bounds.r) return e;
    }
    return nullptr;
}

/** @brief Push the selected point light's values into the panel sliders. */
static void editor_lights_show_point(Editor* restrict ed, uint32_t sel) {
    if (sel >= ed->point_count) return;
    const EditorPointLight* pl = &ed->points[sel];
    editor_set_slider(ed->lt_px, pl->x);
    editor_set_slider(ed->lt_py, pl->y);
    editor_set_slider(ed->lt_pz, pl->z);
    editor_set_slider(ed->lt_pr, pl->r);
    editor_set_slider(ed->lt_pg, pl->g);
    editor_set_slider(ed->lt_pb, pl->b);
    editor_set_slider(ed->lt_pint, pl->intensity);
}

/** @brief Push ed->light into the sun sliders — called when the SUN becomes
 *         the selected light, so the poll's slider->light writeback cannot
 *         clobber the sun direction with stale slider values. */
static void editor_lights_show_sun(Editor* restrict ed) {
    editor_set_slider(ed->lt_sunx, ed->light.dx);
    editor_set_slider(ed->lt_suny, ed->light.dy);
    editor_set_slider(ed->lt_sunz, ed->light.dz);
    editor_set_slider(ed->lt_sunint, ed->light.intensity);
}

/** @brief Rebuild the LIGHTS LIST (ListView) items when the point-light count
 *         changed: row 0 = "Sun", row i = "Point i". On a rebuild the selection
 *         follows light_sel (row = light_sel + 1). Does NOT touch the selection
 *         when the count is unchanged, so a list click survives the poll. */
static void editor_lights_list_rebuild(Editor* restrict ed) {
    if (!ed->lt_list) return;
    if ((int)ed->point_count == ed->lt_list_n) return;
    const char* items[EDITOR_MAX_POINT_LIGHTS + 1];
    char bufs[EDITOR_MAX_POINT_LIGHTS + 1][16];
    items[0] = "Sun";
    const uint32_t n = ed->point_count > EDITOR_MAX_POINT_LIGHTS ? EDITOR_MAX_POINT_LIGHTS : ed->point_count;
    for (uint32_t i = 0; i < n; ++i) {
        snprintf(bufs[i + 1], sizeof bufs[i + 1], "Point %u", i + 1);
        items[i + 1] = bufs[i + 1];
    }
    field_listview_set_items(ed->lt_list, items, n + 1);
    ed->lt_list_n = (int)ed->point_count;
    field_listview_select(ed->lt_list, ed->light_sel + 1);   /* content changed: selection follows */
    ed->lt_list_sel_last = ed->light_sel + 1;
}

/** @brief Full list sync (manifold LOAD path): rebuild items if needed and
 *         assert the selection from light_sel. */
static void editor_lights_list_sync(Editor* restrict ed) {
    editor_lights_list_rebuild(ed);
    if (!ed->lt_list) return;
    field_listview_select(ed->lt_list, ed->light_sel + 1);
    ed->lt_list_sel_last = ed->light_sel + 1;
}

/** @brief Push ed->light / ed->points into the LIGHTS panel sliders — used
 *         after a manifold LOAD so the panel reflects the restored scene
 *         light (the poll then reads the same values back, keeping them). */
static void editor_lights_sync_panel(Editor* restrict ed) {
    editor_set_slider(ed->lt_sunx, ed->light.dx);
    editor_set_slider(ed->lt_suny, ed->light.dy);
    editor_set_slider(ed->lt_sunz, ed->light.dz);
    editor_set_slider(ed->lt_sunint, ed->light.intensity);
    editor_set_slider(ed->lt_amb, ed->light.ambient);
    editor_lights_list_sync(ed);
    uint32_t sel = ed->light_sel >= 0 ? (uint32_t)ed->light_sel : 0;
    if (ed->point_count == 0) sel = 0;
    if (sel >= ed->point_count) sel = ed->point_count - 1;
    if (ed->point_count > 0) editor_lights_show_point(ed, sel);
}

/**
 * @brief Poll the lights node (editor/lights.scm): the sun sliders drive
 *        ed->light (direction normalised), the point-light editor drives
 *        ed->points[sel], and ADD/DEL POINT fire on the rising edge of a click.
 */
static void editor_poll_lights(Editor* restrict ed) {
    if (ed->lt_gizmo_box) {
        /* GIZMOS toggle (gizmo icon): show/hide ALL light gizmos (point markers,
         * sun arrow, axis triad). The frame's scene pass clears the marker stamps
         * every repaint and only redraws them when show_gizmos is set, so flipping
         * this off erases them on the next repaint. */
        const bool on = ed->lt_gizmo_box->value[CP_COARSE] > 0.5f;
        if (on != ed->show_gizmos) {
            ed->show_gizmos = on;
            ed->field->repaint = true;
            LOOM_ERR("[editor] light gizmos: %s\n", on ? "ON" : "OFF");
        }
    }
    if (ed->lt_sunx && ed->lt_suny && ed->lt_sunz) {
        const float vx = editor_slider_val(ed->lt_sunx);
        const float vy = editor_slider_val(ed->lt_suny);
        const float vz = editor_slider_val(ed->lt_sunz);
        const float l = sqrtf(vx * vx + vy * vy + vz * vz);
        if (l > 1e-6f) {
            ed->light.dx = vx / l;
            ed->light.dy = vy / l;
            ed->light.dz = vz / l;
        }
    }
    if (ed->lt_amb) {
        const float v = editor_slider_val(ed->lt_amb);
        ed->light.ambient = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
    if (ed->lt_sunint) {
        const float v = editor_slider_val(ed->lt_sunint);
        ed->light.intensity = v < 0.0f ? 0.0f : v;
    }

    /* which light the panel edits: the LIGHTS LIST drives light_sel (row 0 =
     * Sun, row i = Point i); scene clicks (marker/gizmo) set light_sel and the
     * poll pushes that back into the list. Two-way edge detect. */
    editor_lights_list_rebuild(ed);
    if (ed->lt_list) {
        int32_t lsel = field_listview_selected(ed->lt_list);
        if (lsel < 0) lsel = 0;
        if (lsel > (int32_t)ed->point_count) lsel = (int32_t)ed->point_count;
        if (lsel != ed->lt_list_sel_last) {          /* the list drove the selection */
            ed->light_sel = lsel - 1;
            ed->lt_list_sel_last = lsel;
            /* refresh the panel to the newly selected light, so the slider
             * writeback below cannot clobber it with the previous light's
             * stale values (the light would teleport onto the other one) */
            if (ed->light_sel >= 0 && (uint32_t)ed->light_sel < ed->point_count)
                editor_lights_show_point(ed, (uint32_t)ed->light_sel);
            else
                editor_lights_show_sun(ed);
        } else if (ed->light_sel + 1 != lsel) {      /* the scene drove light_sel */
            field_listview_select(ed->lt_list, ed->light_sel + 1);
            ed->lt_list_sel_last = ed->light_sel + 1;
        }
    }
    uint32_t sel = ed->light_sel >= 0 ? (uint32_t)ed->light_sel : 0;
    if (sel >= EDITOR_MAX_POINT_LIGHTS) sel = EDITOR_MAX_POINT_LIGHTS - 1;
    if (ed->point_count > 0 && sel >= ed->point_count) sel = ed->point_count - 1;
    EditorPointLight* pl = &ed->points[sel];
    if (ed->lt_px)   pl->x = editor_slider_val(ed->lt_px);
    if (ed->lt_py)   pl->y = editor_slider_val(ed->lt_py);
    if (ed->lt_pz)   pl->z = editor_slider_val(ed->lt_pz);
    if (ed->lt_pr)   pl->r = editor_slider_val(ed->lt_pr);
    if (ed->lt_pg)   pl->g = editor_slider_val(ed->lt_pg);
    if (ed->lt_pb)   pl->b = editor_slider_val(ed->lt_pb);
    if (ed->lt_pint) {
        const float v = editor_slider_val(ed->lt_pint);
        pl->intensity = v < 0.0f ? 0.0f : v;
    }
    for (int i = 0; i < 3; ++i) {
        float* c = i == 0 ? &pl->r : (i == 1 ? &pl->g : &pl->b);
        if (*c < 0.0f) *c = 0.0f;
        if (*c > 1.0f) *c = 1.0f;
    }

    if (ed->lt_add) {
        const bool down = ed->lt_add->value[CP_COARSE] > 0.5f;
        if (down && !ed->lt_add_was && ed->point_count < EDITOR_MAX_POINT_LIGHTS) {
            const uint32_t idx = ed->point_count++;
            ed->points[idx] = (EditorPointLight){ 0.0f, 0.0f, 24.0f, 1.0f, 1.0f, 1.0f, 1.0f };
            ed->light_sel = (int)idx;   /* the list follows on the next sync/poll */
            if (ed->lt_list) { field_listview_select(ed->lt_list, (int32_t)idx + 1); ed->lt_list_sel_last = (int32_t)idx + 1; }
            editor_lights_show_point(ed, idx);
            LOOM_ERR("[editor] light: added point %u at (%.0f %.0f %.0f) — %u active\n",
                   idx, ed->points[idx].x, ed->points[idx].y, ed->points[idx].z,
                   ed->point_count);
        }
        ed->lt_add_was = down;
    }
    if (ed->lt_del) {
        const bool down = ed->lt_del->value[CP_COARSE] > 0.5f;
        if (down && !ed->lt_del_was && ed->point_count > 0 && sel < ed->point_count) {
            for (uint32_t i = sel; i + 1 < ed->point_count; ++i)
                ed->points[i] = ed->points[i + 1];
            --ed->point_count;
            if (ed->light_sel >= (int)ed->point_count)
                ed->light_sel = ed->point_count > 0 ? (int)ed->point_count - 1 : -1;
            LOOM_ERR("[editor] light: removed point %u — %u active\n", sel, ed->point_count);
            if (ed->point_count > 0) editor_lights_show_point(ed, sel < ed->point_count ? sel : 0);
        }
        ed->lt_del_was = down;
    }
    editor_lights_list_rebuild(ed);   /* ADD/DEL changed the count: refresh items now */
    editor_sync_readouts(ed->lt_sunx ? ed->lt_sunx->parent : nullptr);
}

/* --- scene light selection + Blender-like G/S/R transform ------------------------- */

/** @brief Marker pick hit radius on screen (px) — covers the 60 px gizmo. */
#define LIGHT_MARKER_RADIUS 32
/** @brief Light-marker diamond radius (px): 60 px across, selected and unselected alike. */
#define LIGHT_MARKER_R     30
/** @brief Coordinate-axis marker length from the selected light (world units). */
#define LIGHT_AXIS_LEN     5.0f
/** @brief FG marker stamp slots: [0..MAX-1] = point lights, MAX = sun gizmo, MAX+1 = axis triad. */
#define MARKER_SLOT_SUN    EDITOR_MAX_POINT_LIGHTS
#define MARKER_SLOT_AXES   (EDITOR_MAX_POINT_LIGHTS + 1)
#define MARKER_SLOTS       (EDITOR_MAX_POINT_LIGHTS + 2)

/** @brief Pick a point-light marker at field coords (fx, fy); -1 = none. */
[[nodiscard]] static int editor_pick_light_marker(Editor* restrict ed, int fx, int fy) {
    int best = -1;
    int best_d2 = LIGHT_MARKER_RADIUS * LIGHT_MARKER_RADIUS + 1;
    for (uint32_t i = 0; i < ed->point_count; ++i) {
        float sx, sy;
        field_viewport_project(ed->viewport, ed->points[i].x, ed->points[i].y,
                               ed->points[i].z, &sx, &sy);
        const int dx = (int)sx - fx, dy = (int)sy - fy;
        const int d2 = dx * dx + dy * dy;
        if (d2 < best_d2) { best_d2 = d2; best = (int)i; }
    }
    return best;
}

/** @brief Select point light @p i (scene click or panel); -1 clears. */
static void editor_light_select(Editor* restrict ed, int i) {
    if (i >= 0 && (uint32_t)i >= ed->point_count) i = (int)ed->point_count - 1;
    ed->light_sel = i;
    /* refresh the panel to the newly selected light NOW — otherwise the next
     * poll's slider writeback would teleport the light to the previously
     * selected light's slider values (gizmo "disappears" on re-select) */
    if (i >= 0 && (uint32_t)i < ed->point_count) editor_lights_show_point(ed, (uint32_t)i);
    else if (i < 0) editor_lights_show_sun(ed);
    /* the LIGHTS LIST follows on the next poll (two-way sync in editor_poll_lights) */
    if (i >= 0)
        LOOM_ERR("[editor] light: selected point %d at (%.1f %.1f %.1f)\n",
               i, ed->points[i].x, ed->points[i].y, ed->points[i].z);
}

/** @brief World position of the sun gizmo tip: workspace centre + sun dir * SUN_GIZMO_LEN. */
#define SUN_GIZMO_LEN 12.0f
static void editor_sun_tip(const Editor* restrict ed, float* restrict wx,
                           float* restrict wy, float* restrict wz) {
    const SField* w = &ed->world;
    const float cx = (float)(w->bmin.x + w->bmax.x) * 0.5f;
    const float cy = (float)(w->bmin.y + w->bmax.y) * 0.5f;
    const float cz = (float)(w->bmin.z + w->bmax.z) * 0.5f;
    *wx = cx + ed->light.dx * SUN_GIZMO_LEN;
    *wy = cy + ed->light.dy * SUN_GIZMO_LEN;
    *wz = cz + ed->light.dz * SUN_GIZMO_LEN;
}

/** @brief Pick the sun gizmo (tip diamond) at field coords (fx, fy). */
[[nodiscard]] static bool editor_pick_sun_gizmo(const Editor* restrict ed, int fx, int fy) {
    float wx, wy, wz;
    editor_sun_tip(ed, &wx, &wy, &wz);
    float sx, sy;
    field_viewport_project(ed->viewport, wx, wy, wz, &sx, &sy);
    const int dx = (int)sx - fx, dy = (int)sy - fy;
    return dx * dx + dy * dy < LIGHT_MARKER_RADIUS * LIGHT_MARKER_RADIUS + 1;
}

/** @brief Select the sun (the default light) as the transform target. */
static void editor_sun_select(Editor* restrict ed) {
    ed->light_sel = -1;   /* the LIGHTS LIST follows on the next poll (row 0 = Sun) */
    editor_lights_show_sun(ed);   /* keep the sun sliders in sync with ed->light */
    LOOM_ERR("[editor] light: selected the sun (dir %.2f %.2f %.2f)\n",
           ed->light.dx, ed->light.dy, ed->light.dz);
}

/** @brief Begin a Blender-like transform of the selected light (G/S/R).
 *         light_sel = -1 means the sun: G/R rotate its direction, S scales intensity. */
static void editor_xform_begin(Editor* restrict ed, int mode) {
    if (ed->light_sel >= 0 && (uint32_t)ed->light_sel >= ed->point_count) {
        LOOM_ERR("[editor] xform: select a light in the scene first (click its marker)\n");
        return;
    }
    ed->xform_mode = mode;
    ed->xform_axis = -1;
    if (ed->light_sel >= 0)
        ed->xform_saved = ed->points[ed->light_sel];
    else   /* the sun: pack direction + intensity into the saved slot */
        ed->xform_saved = (EditorPointLight){ ed->light.dx, ed->light.dy, ed->light.dz,
                                              0.0f, 0.0f, 0.0f, ed->light.intensity };
    ed->xform_ref = ed->xform_saved;
    ed->xform_mx = ed->mouse_fx;
    ed->xform_my = ed->mouse_fy;
    static const char* names[] = { "", "grab", "scale", "rotate" };
    if (ed->light_sel >= 0)
        LOOM_ERR("[editor] xform: %s light %d (X/Y/Z = dedicated axis op, LMB/Enter confirm, RMB/Esc cancel)\n",
                names[mode & 3], ed->light_sel);
    else
        LOOM_ERR("[editor] xform: %s the sun (X/Y/Z = dedicated axis op, LMB/Enter confirm, RMB/Esc cancel)\n",
                names[mode & 3]);
}

/** @brief Select a world axis for the active transform (X/Y/Z keys): the
 *         G/R/S operation then runs as a dedicated per-axis operation.
 *         The motion reference is re-based to the ACTUAL current state and
 *         the mouse anchor to the current cursor, so switching axis mid-
 *         transform continues from where the light is now — no jump back to
 *         the pre-transform position. xform_saved is kept for cancel. */
static void editor_xform_axis(Editor* restrict ed, int axis) {
    if (ed->xform_mode == XFORM_NONE) return;
    ed->xform_axis = axis;
    if (ed->light_sel >= 0 && (uint32_t)ed->light_sel < ed->point_count)
        ed->xform_ref = ed->points[ed->light_sel];
    else if (ed->light_sel < 0)
        ed->xform_ref = (EditorPointLight){ ed->light.dx, ed->light.dy, ed->light.dz,
                                             0.0f, 0.0f, 0.0f, ed->light.intensity };
    ed->xform_mx = ed->mouse_fx;
    ed->xform_my = ed->mouse_fy;
    LOOM_ERR("[editor] xform: dedicated %c-axis operation\n", "XYZ"[axis]);
}

/** @brief Mouse motion during a transform: apply it to the selected light. */
static void editor_xform_motion(Editor* restrict ed, int fx, int fy) {
    const int sel = ed->light_sel;
    if (ed->xform_mode == XFORM_NONE) return;
    const int dx = fx - ed->xform_mx, dy = fy - ed->xform_my;
    if (sel < 0) {
        /* the sun: G and R swing the direction, S scales the intensity */
        const EditorPointLight* sv = &ed->xform_ref;
        if (ed->xform_mode == XFORM_SCALE) {
            if (ed->xform_axis >= 0) {
                /* S + X/Y/Z: dedicated scale along that axis — the direction
                 * component on the axis follows the mouse dx, then renormalise */
                float vx = sv->x, vy = sv->y, vz = sv->z;
                const float f = 1.0f + (float)dx * 0.01f;
                if (ed->xform_axis == 0) vx *= f;
                else if (ed->xform_axis == 1) vy *= f;
                else vz *= f;
                const float l = sqrtf(vx * vx + vy * vy + vz * vz);
                if (l > 1e-6f) {
                    ed->light.dx = vx / l;
                    ed->light.dy = vy / l;
                    ed->light.dz = vz / l;
                }
            } else {
                /* free S scales the intensity with the mouse dx */
                float v = sv->intensity + (float)dx * 0.05f;
                ed->light.intensity = v < 0.0f ? 0.0f : (v > 4.0f ? 4.0f : v);
            }
        } else {   /* GRAB and ROTATE both rotate the direction vector */
            float vx = sv->x, vy = sv->y, vz = sv->z;
            const float a = (ed->xform_axis >= 0 ? (float)(dx - dy) : (float)dx) * 0.01f;
            if (ed->xform_axis == 0) {          /* around X: y,z rotate */
                const float c = cosf(a), s = sinf(a);
                const float y = vy * c - vz * s; vz = vy * s + vz * c; vy = y;
            } else if (ed->xform_axis == 1) {   /* around Y: x,z rotate */
                const float c = cosf(a), s = sinf(a);
                const float x = vx * c + vz * s; vz = -vx * s + vz * c; vx = x;
            } else if (ed->xform_axis == 2) {   /* around Z: x,y rotate */
                const float c = cosf(a), s = sinf(a);
                const float x = vx * c - vy * s; vy = vx * s + vy * c; vx = x;
            } else {                            /* free: around Z by dx, then X by -dy */
                const float az = (float)dx * 0.01f, ax = -(float)dy * 0.01f;
                const float cz = cosf(az), sz = sinf(az);
                const float x = vx * cz - vy * sz; vy = vx * sz + vy * cz; vx = x;
                const float cx = cosf(ax), sx = sinf(ax);
                const float y = vy * cx - vz * sx; vz = vy * sx + vz * cx; vy = y;
            }
            const float l = sqrtf(vx * vx + vy * vy + vz * vz);
            if (l > 1e-6f) {
                ed->light.dx = vx / l;
                ed->light.dy = vy / l;
                ed->light.dz = vz / l;
            }
        }
        /* keep the LIGHTS panel sliders in sync with the transformed sun */
        editor_set_slider(ed->lt_sunx, ed->light.dx);
        editor_set_slider(ed->lt_suny, ed->light.dy);
        editor_set_slider(ed->lt_sunz, ed->light.dz);
        editor_set_slider(ed->lt_sunint, ed->light.intensity);
        ed->field->repaint = true;
        return;
    }
    if ((uint32_t)sel >= ed->point_count) return;
    EditorPointLight* pl = &ed->points[sel];
    const EditorPointLight* sv = &ed->xform_ref;
    switch (ed->xform_mode) {
        case XFORM_GRAB: {
            /* free = slide on the horizontal plane at the light's z;
             * X/Y constrain to that axis, Z lifts with the mouse dy */
            float wx = sv->x, wy = sv->y;
            field_viewport_pick_plane(ed->viewport, fx, fy,
                                      (int32_t)floorf(sv->z + 0.5f), &wx, &wy);
            if (ed->xform_axis == 0) { pl->x = wx; pl->y = sv->y; pl->z = sv->z; }
            else if (ed->xform_axis == 1) { pl->x = sv->x; pl->y = wy; pl->z = sv->z; }
            else if (ed->xform_axis == 2) { pl->x = sv->x; pl->y = sv->y; pl->z = sv->z - dy * 0.1f; }
            else { pl->x = wx; pl->y = wy; pl->z = sv->z; }
            break;
        }
        case XFORM_SCALE: {
            if (ed->xform_axis >= 0) {
                /* S + X/Y/Z: dedicated scale along that axis — the position
                 * component on the axis follows the mouse dx (factor 1+dx*0.01) */
                const float f = 1.0f + (float)dx * 0.01f;
                if (ed->xform_axis == 0) pl->x = sv->x * f;
                else if (ed->xform_axis == 1) pl->y = sv->y * f;
                else pl->z = sv->z * f;
            } else {
                /* free S scales the light's intensity with the mouse dx */
                float v = sv->intensity + (float)dx * 0.05f;
                pl->intensity = v < 0.0f ? 0.0f : (v > 4.0f ? 4.0f : v);
            }
            break;
        }
        case XFORM_ROTATE: {
            /* R orbits the position around the origin; free = around Z (xy
             * plane), X/Y constrain to rotation about that axis */
            const float a = (float)dx * 0.01f;
            const float ca = cosf(a), sa = sinf(a);
            if (ed->xform_axis == 0) {          /* around X: y,z rotate */
                pl->x = sv->x;
                pl->y = sv->y * ca - sv->z * sa;
                pl->z = sv->y * sa + sv->z * ca;
            } else if (ed->xform_axis == 1) {   /* around Y: x,z rotate */
                pl->x = sv->x * ca + sv->z * sa;
                pl->y = sv->y;
                pl->z = -sv->x * sa + sv->z * ca;
            } else {                            /* around Z: x,y rotate */
                pl->x = sv->x * ca - sv->y * sa;
                pl->y = sv->x * sa + sv->y * ca;
                pl->z = sv->z;
            }
            break;
        }
        default: return;
    }
    editor_lights_show_point(ed, (uint32_t)sel);
    ed->field->repaint = true;
}

/** @brief Confirm the active transform (LMB / Enter). */
static void editor_xform_confirm(Editor* restrict ed) {
    if (ed->xform_mode == XFORM_NONE) return;
    ed->xform_mode = XFORM_NONE;
    ed->xform_axis = -1;
}

/** @brief Cancel the active transform, restoring the pre-transform state (RMB / Esc). */
static void editor_xform_cancel(Editor* restrict ed) {
    if (ed->xform_mode == XFORM_NONE) return;
    const int sel = ed->light_sel;
    if (sel < 0) {
        /* restore the sun's pre-transform direction + intensity */
        ed->light.dx = ed->xform_saved.x;
        ed->light.dy = ed->xform_saved.y;
        ed->light.dz = ed->xform_saved.z;
        ed->light.intensity = ed->xform_saved.intensity;
        editor_set_slider(ed->lt_sunx, ed->light.dx);
        editor_set_slider(ed->lt_suny, ed->light.dy);
        editor_set_slider(ed->lt_sunz, ed->light.dz);
        editor_set_slider(ed->lt_sunint, ed->light.intensity);
        ed->field->repaint = true;
    } else if (sel >= 0 && (uint32_t)sel < ed->point_count) {
        ed->points[sel] = ed->xform_saved;
        editor_lights_show_point(ed, (uint32_t)sel);
        ed->field->repaint = true;
    }
    ed->xform_mode = XFORM_NONE;
    ed->xform_axis = -1;
}

/** @brief Map a key to a transform action (G/S/R begin, X/Y/Z constrain,
 *         Enter confirms). Returns true when the key was consumed. */
static bool editor_xform_key(Editor* restrict ed, uint32_t key) {
    if (ed->xform_mode != XFORM_NONE) {
        switch (key) {
            case SDLK_X: editor_xform_axis(ed, 0); return true;
            case SDLK_Y: editor_xform_axis(ed, 1); return true;
            case SDLK_Z: editor_xform_axis(ed, 2); return true;
            case SDLK_RETURN: case SDLK_KP_ENTER:
                editor_xform_confirm(ed); return true;
            default: return false;
        }
    }
    switch (key) {
        case SDLK_G: editor_xform_begin(ed, XFORM_GRAB); return true;
        case SDLK_S: editor_xform_begin(ed, XFORM_SCALE); return true;
        case SDLK_R: editor_xform_begin(ed, XFORM_ROTATE); return true;
        default: return false;
    }
}

/* --- light markers on the viewport (FG layer, over the mesh) ------------------------- */

/** @brief Clamp a marker stamp rect to the frame; a rect lying entirely
 *         outside the frame becomes the canonical empty rect {1,1,0,0}.
 *         field_draw_ltrb_f() iterates uint32 bounds, so an unclamped negative
 *         edge wraps to ~2^32: the clear loop then either never runs (leaving
 *         traces on screen) or spins ~2^32 iterations (a hang) — see
 *         field_clamp_range in field/geometry.h. */
static inline ltrb32u editor_stamp_clamped(const Frame* restrict fg,
                                           int32_t l, int32_t t, int32_t r, int32_t b) {
    const int32_t fw = (int32_t)fg->width, fh = (int32_t)fg->height;
    if (r < 0 || b < 0 || l >= fw || t >= fh) return (ltrb32u){ 1, 1, 0, 0 };  /* empty */
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r >= fw) r = fw - 1;
    if (b >= fh) b = fh - 1;
    return (ltrb32u){ (uint32_t)l, (uint32_t)t, (uint32_t)r, (uint32_t)b };
}

/** @brief Clear the last frame's light-marker stamps from FG. */
static void editor_markers_clear(Editor* restrict ed) {
    /* markers live in TL (above FG): their erase/redraw cycle runs every
     * scene frame and must not punch holes into the FG voxel-wire overlay */
    Frame* tl = ed->field->layer[TL];
    for (uint32_t i = 0; i < MARKER_SLOTS; ++i) {   /* point markers + sun gizmo + axis triad */
        if (ed->marker_valid[i]) {
            field_draw_ltrb_f(tl, &ed->marker_rects[i], 0);
            ed->marker_valid[i] = false;
        }
    }
}

/** @brief Draw one point-light marker: a small diamond in the light's colour;
 *         the selected light gets a white ring. Records the stamp rect. */
static void editor_draw_light_marker(Editor* restrict ed, uint32_t i, Frame* restrict fg) {
    const EditorPointLight* pl = &ed->points[i];
    float sx, sy;
    field_viewport_project(ed->viewport, pl->x, pl->y, pl->z, &sx, &sy);
    const int32_t cx = (int32_t)sx, cy = (int32_t)sy;
    if (cx < LIGHT_MARKER_R + 1 || cy < LIGHT_MARKER_R + 1 ||
        cx >= (int32_t)fg->width - LIGHT_MARKER_R - 1 ||
        cy >= (int32_t)fg->height - LIGHT_MARKER_R - 1) return;
    const bool sel = (int)i == ed->light_sel;
    const int32_t r = LIGHT_MARKER_R;
    ed->marker_rects[i] = (ltrb32u){ (uint32_t)(cx - r - 1), (uint32_t)(cy - r - 1),
                                      (uint32_t)(cx + r + 1), (uint32_t)(cy + r + 1) };
    /* selected = pal-green, unselected = pal-accent — both solid */
    const uint32_t mcol = sel ? vp_col_highlight : vp_col_marker;
    /* diamond outline via 4 segments */
    field_draw_segment_aa(fg, (float)cx, (float)(cy - r), (float)(cx + r), (float)cy, 0.5f, mcol);
    field_draw_segment_aa(fg, (float)(cx + r), (float)cy, (float)cx, (float)(cy + r), 0.5f, mcol);
    field_draw_segment_aa(fg, (float)cx, (float)(cy + r), (float)(cx - r), (float)cy, 0.5f, mcol);
    field_draw_segment_aa(fg, (float)(cx - r), (float)cy, (float)cx, (float)(cy - r), 0.5f, mcol);
    field_draw_ltrb_f(fg, &(ltrb32u){ (uint32_t)(cx - 1), (uint32_t)(cy - 1),
                                       (uint32_t)(cx + 1), (uint32_t)(cy + 1) }, mcol);
    ed->marker_valid[i] = true;
}

/** @brief Draw the sun gizmo: an arrow from the workspace centre toward the
 *         sun, with a diamond at the tip; white ring while the sun is the
 *         selected transform target. Records the stamp rect (slot MAX). */
static void editor_draw_sun_gizmo(Editor* restrict ed, Frame* restrict fg) {
    const SField* w = &ed->world;
    const float cx = (float)(w->bmin.x + w->bmax.x) * 0.5f;
    const float cy = (float)(w->bmin.y + w->bmax.y) * 0.5f;
    const float cz = (float)(w->bmin.z + w->bmax.z) * 0.5f;
    float x0, y0, x1, y1;
    field_viewport_project(ed->viewport, cx, cy, cz, &x0, &y0);
    float tx, ty, tz;
    editor_sun_tip(ed, &tx, &ty, &tz);
    field_viewport_project(ed->viewport, tx, ty, tz, &x1, &y1);
    const bool sel = ed->light_sel < 0;
    /* selected = pal-green, unselected = pal-accent — both solid */
    const uint32_t gcol = sel ? vp_col_highlight : vp_col_marker;
    field_draw_segment_aa(fg, x0, y0, x1, y1, 0.5f, gcol);
    const int32_t r = LIGHT_MARKER_R;
    /* stamp rect covers the whole arrow so clear() removes it fully — clamped
     * to the frame, and recorded even when the tip diamond below is skipped,
     * so an off-screen tip still clears the arrow on the next pass */
    ed->marker_rects[MARKER_SLOT_SUN] = editor_stamp_clamped(fg,
        (int32_t)fminf(x0, x1) - r - 1, (int32_t)fminf(y0, y1) - r - 1,
        (int32_t)fmaxf(x0, x1) + r + 1, (int32_t)fmaxf(y0, y1) + r + 1);
    ed->marker_valid[MARKER_SLOT_SUN] = true;
    const int32_t cxp = (int32_t)x1, cyp = (int32_t)y1;
    if (cxp < LIGHT_MARKER_R + 1 || cyp < LIGHT_MARKER_R + 1 ||
        cxp >= (int32_t)fg->width - LIGHT_MARKER_R - 1 ||
        cyp >= (int32_t)fg->height - LIGHT_MARKER_R - 1) return;
    field_draw_segment_aa(fg, (float)cxp, (float)(cyp - r), (float)(cxp + r), (float)cyp, 0.5f, gcol);
    field_draw_segment_aa(fg, (float)(cxp + r), (float)cyp, (float)cxp, (float)(cyp + r), 0.5f, gcol);
    field_draw_segment_aa(fg, (float)cxp, (float)(cyp + r), (float)(cxp - r), (float)cyp, 0.5f, gcol);
    field_draw_segment_aa(fg, (float)(cxp - r), (float)cyp, (float)cxp, (float)(cyp - r), 0.5f, gcol);
    field_draw_ltrb_f(fg, &(ltrb32u){ (uint32_t)(cxp - 1), (uint32_t)(cyp - 1),
                                       (uint32_t)(cxp + 1), (uint32_t)(cyp + 1) }, gcol);
}

/** @brief Draw the 3 coordinate-axis markers at the selected light: +X/+Y/+Z
 *         segments from the light's position (the sun gizmo tip when the sun is
 *         selected) — X = pal-axis-x (red), Y = pal-axis-y (green), Z = pal-axis-z
 *         (blue) — each with a filled dot at its tip. Always drawn on the field
 *         (every markers pass), so they stay visible during a G grab and track
 *         the light as it moves. Records the stamp rect in slot MARKER_SLOT_AXES. */
static void editor_draw_light_axes(Editor* restrict ed, Frame* restrict fg) {
    float ox, oy, oz;
    if (ed->light_sel >= 0 && (uint32_t)ed->light_sel < ed->point_count) {
        const EditorPointLight* pl = &ed->points[ed->light_sel];
        ox = pl->x; oy = pl->y; oz = pl->z;
    } else {
        editor_sun_tip(ed, &ox, &oy, &oz);
    }
    const uint32_t acol[3] = { vp_col_axis_x, vp_col_axis_y, vp_col_axis_z };
    float sx0, sy0;
    field_viewport_project(ed->viewport, ox, oy, oz, &sx0, &sy0);
    float minx = sx0, maxx = sx0, miny = sy0, maxy = sy0;
    for (int a = 0; a < 3; ++a) {
        float wx = ox, wy = oy, wz = oz;
        if (a == 0) wx += LIGHT_AXIS_LEN;
        else if (a == 1) wy += LIGHT_AXIS_LEN;
        else wz += LIGHT_AXIS_LEN;
        float tx, ty;
        field_viewport_project(ed->viewport, wx, wy, wz, &tx, &ty);
        field_draw_segment_aa(fg, sx0, sy0, tx, ty, 0.5f, acol[a]);
        /* filled dot at the tip so the axis end reads as a solid marker */
        const int32_t cxp = (int32_t)tx, cyp = (int32_t)ty;
        if (cxp >= 1 && cyp >= 1 && cxp < (int32_t)fg->width - 1 && cyp < (int32_t)fg->height - 1)
            field_draw_ltrb_f(fg, &(ltrb32u){ (uint32_t)(cxp - 1), (uint32_t)(cyp - 1),
                                               (uint32_t)(cxp + 1), (uint32_t)(cyp + 1) }, acol[a]);
        if (tx < minx) minx = tx; else if (tx > maxx) maxx = tx;
        if (ty < miny) miny = ty; else if (ty > maxy) maxy = ty;
    }
    const int32_t m = 3;   /* dot half-size + AA fringe, so clear() removes all of it */
    ed->marker_rects[MARKER_SLOT_AXES] = editor_stamp_clamped(fg,
        (int32_t)minx - m, (int32_t)miny - m, (int32_t)maxx + m, (int32_t)maxy + m);
    ed->marker_valid[MARKER_SLOT_AXES] = true;
}

/** @brief Redraw all light markers (axis triad + points + sun gizmo) into TL
 *         (call after field_draw_scene). The triad is drawn first so the light
 *         marker diamond paints over the axis origin. */
static void editor_markers_draw(Editor* restrict ed) {
    Frame* tl = ed->field->layer[TL];   /* TL: above the FG voxel-wire overlay */
    editor_draw_light_axes(ed, tl);
    for (uint32_t i = 0; i < ed->point_count; ++i)
        editor_draw_light_marker(ed, i, tl);
    editor_draw_sun_gizmo(ed, tl);
}

/** @brief Is the screen point over the viewport entity (not over a panel)? */
[[nodiscard]] static inline bool editor_over_viewport(const Editor* restrict ed, int x, int y) {
    const Field* f = ed->field;
    return field_frame_get(f->layer[SC], (uint32_t)x, (uint32_t)y) == ed->viewport->index &&
           field_frame_get(f->layer[SN], (uint32_t)x, (uint32_t)y) == ed->viewport_node->index;
}

/* --- input --------------------------------------------------------------------- */

/** @brief Map a cursor position from window (logical) coords to field
 *  (framebuffer pixel) coords. */
static inline void editor_window_to_field(const Editor* restrict ed, SDL_Window* window,
                                          double x, double y, int* restrict fx, int* restrict fy) {
    int ww = 1, wh = 1;
    SDL_GetWindowSize(window, &ww, &wh);
    const double sx = ww > 0 ? (double)ed->field->width / (double)ww : 1.0;
    const double sy = wh > 0 ? (double)ed->field->height / (double)wh : 1.0;
    *fx = (int)(x * sx);
    *fy = (int)(y * sy);
}

/** @brief Monotonic time in seconds (SDL performance counter). */
static inline double editor_now(void) {
    return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency();
}

/** @brief Monotonic time for the headless/bench harness (no SDL needed). */
static double editor_now_dbg(void);

/** @brief Apply a view-transform drag (rotate / scale / pan). */
static void editor_apply_view_drag(Editor* restrict ed, int fx, int fy) {
    auto ext = (Viewport*)ed->viewport->extension;
    const int dx = fx - ed->last_fx;
    const int dy = fy - ed->last_fy;
    switch (ed->drag_mode) {
        case DRAG_ROTATE: {
            LOOM_ZONE("drag:rotate");
            ext->rot += (float)dx * 0.01f;
            LOOM_ZONE_END();
            break;
        }
        case DRAG_SCALE: {
            LOOM_ZONE("drag:scale");
            float z = ext->zoom * expf((float)-dy * 0.004f);
            if (z < 0.2f) z = 0.2f;
            if (z > 16.0f) z = 16.0f;
            ext->zoom = z;
            LOOM_ZONE_END();
            break;
        }
        case DRAG_PAN: {
            LOOM_ZONE("drag:pan");
            ext->pan_x += (float)dx;
            ext->pan_y += (float)dy;
            LOOM_ZONE_END();
            break;
        }
        default:
            break;
    }
    ed->viewport->repaint = true;
    ed->field->repaint = true;
}

/** @brief Cursor logic in field coords (shared by the SDL handler and the
 *         LOOM_TEST_WIGGLE debug hook). */
static void editor_cursor_at(Editor* restrict ed, int fx, int fy) {
    LOOM_ZONE("cursor_at");
    if (!ed->field) return;   /* startup events before build_ui */
    ed->input_dirty = true;
    ed->mouse_fx = fx;
    ed->mouse_fy = fy;
    if (ed->xform_mode != XFORM_NONE) {
        /* mid-transform: mouse motion drives the G/S/R transform, no hover */
        editor_xform_motion(ed, fx, fy);
        field_viewport_hover_clear(ed->viewport);
        LOOM_ZONE_END();
        return;
    }
    if (ed->field->drag || ed->field->pressed)
        field_hit_test_drag(ed->field, fx, fy);
    else
        field_hit_test(ed->field, fx, fy);
    if (editor_over_viewport(ed, fx, fy)) {
        if (ed->drag_mode == DRAG_PAINT) {
            /* z-locked brush stroke: inverse-project the cursor onto the z
             * plane captured at the press — dragging never alters z, so
             * strokes stay flat instead of climbing over stacked geometry */
            float wx, wy;
            const int32_t wz = (int32_t)floorf(ed->paint_z + 0.5f);
            field_viewport_pick_plane(ed->viewport, fx, fy, wz, &wx, &wy);
            const float bz = ed->paint_z;
            const SFCoord c = { (int32_t)floorf(wx), (int32_t)floorf(wy), wz };
            const int32_t dist = abs(c.x - ed->paint_cell.x) + abs(c.y - ed->paint_cell.y) +
                                 abs(c.z - ed->paint_cell.z);
            if (dist >= (int32_t)(ed->brush_radius * 0.7f)) {
                ed->paint_cell = c;
                editor_apply_brush_at(ed, wx, wy, bz);
            }
            field_viewport_set_hover(ed->viewport, true, wx, wy, bz);
        } else if (ed->drag_mode != DRAG_NONE) {
            editor_apply_view_drag(ed, fx, fy);          /* rotate/scale/pan */
            field_viewport_hover_clear(ed->viewport);
        } else {
            /* plain hover: marker at the picked surface (mesh picking keeps
             * the cursor exactly on the visible geometry). At most ONE pick
             * per pump call — a mouse-motion flood must not raycast the
             * whole mesh per event (that froze the loop at 1024^2); the AABB
             * pre-filter in sw_pick keeps the single pick cheap. */
            if (ed->picks_this_pump++ == 0) {
                SwHit hit;
                if (editor_pick(ed, fx, fy, &hit))
                    field_viewport_set_hover(ed->viewport, true, hit.px, hit.py, hit.pz);
                else
                    field_viewport_hover_clear(ed->viewport);
            }
        }
    } else {
        field_viewport_hover_clear(ed->viewport);         /* off the viewport: no cursor */
    }
    ed->last_fx = fx;
    ed->last_fy = fy;
    LOOM_ZONE_END();
}

static void editor_press(Editor* restrict ed, int x, int y, uint32_t bm, SDL_Keymod mods) {
    Field* f = ed->field;
    field_hit_test_down(f, x, y, bm);
    /* NOTE: a press on a panel's BARE FRAME resolves to the ST_NODE carrier
     * (the field stencils give every visible node ownership of its whole SC
     * rect), and the carrier has no press behaviour — so clicking a panel
     * does NOTHING. Controls only fire when clicked directly on themselves;
     * there is deliberately no panel-click action. */
    if (f->pressed == ed->viewport) {
        ed->last_fx = x;
        ed->last_fy = y;
        ed->drag_button = bm;
        ed->mouse_fx = x;
        ed->mouse_fy = y;
        const int marker = editor_pick_light_marker(ed, x, y);
        if (ed->xform_mode != XFORM_NONE) {
            /* mid-transform: LMB confirms, RMB cancels — never paint */
            if (bm == LMB) editor_xform_confirm(ed);
            else if (bm == RMB) editor_xform_cancel(ed);
            ed->drag_mode = DRAG_NONE;
        } else if ((bm == LMB || bm == RMB) && marker >= 0) {
            /* clicked a light marker with LMB or RMB (Blender-style select):
             * select it instead of painting */
            editor_light_select(ed, marker);
            ed->drag_mode = DRAG_NONE;
        } else if ((bm == LMB || bm == RMB) && !(mods & (SDL_KMOD_ALT | SDL_KMOD_SHIFT)) &&
                   editor_pick_sun_gizmo(ed, x, y)) {
            /* clicked the sun gizmo tip: select the sun (default light) */
            editor_sun_select(ed);
            ed->drag_mode = DRAG_NONE;
        }
        else if (bm == MMB)                                          ed->drag_mode = DRAG_PAN;
        else if (bm == LMB && (mods & SDL_KMOD_ALT))            ed->drag_mode = DRAG_ROTATE;
        else if (bm == LMB && (mods & SDL_KMOD_SHIFT))          ed->drag_mode = DRAG_SCALE;
        else if (bm == LMB) {
            /* LMB paints with the toolbar's brush mode (ADD/SUB radio).
             * RMB never draws — it is selection-only (marker/gizmo clicks
             * above); on empty viewport it starts no drag at all. */
            ed->drag_mode = DRAG_PAINT;
            ed->painting = true;
            ed->paint_button = bm;
            editor_brush_press(ed, x, y);
        }
    }
}

static void editor_release(Editor* restrict ed, int x, int y, uint32_t bm) {
    field_hit_test_up(ed->field, x, y, bm);
    if (bm == ed->drag_button) {
        ed->drag_mode = DRAG_NONE;
        ed->painting = false;
        editor_cong_stroke_end(ed);     /* stroke over: drop the CONG snapshot */
    }
}

/* --- SDL3 event handling ---------------------------------------------------------- */

/**
 * @brief Begin a slider/encoder drag grab: hide AND freeze the OS cursor
 *        (SDL relative mouse mode) so only the slider moves. While grabbed,
 *        the host feeds a virtual cursor accumulated from motion deltas —
 *        see editor_cursor_grab_motion. On release, editor_cursor_grab_end
 *        warps the real cursor back to the exact press point. Without a
 *        window (headless) only the flags are tracked, which the tests use.
 */
static void editor_cursor_grab_begin(Editor* restrict ed, float win_x, float win_y) {
    ed->slider_grab = true;
    ed->grab_x = win_x;
    ed->grab_y = win_y;
    ed->virt_x = win_x;
    ed->virt_y = win_y;
    if (ed->window && !SDL_SetWindowRelativeMouseMode(ed->window, true))
        LOOM_ERR("[editor] relative mouse mode refused on slider grab: %s\n", SDL_GetError());
}

/** @brief Advance the virtual cursor during a grab by a motion delta.
 *  xrel/yrel keep flowing even at the window edge precisely because the real
 *  cursor is frozen in relative mode — so the virtual cursor is deliberately
 *  NOT clamped to the window: the slider is delta-driven and clamps its value
 *  to its own range, so dragging past the edge must keep moving it.
 *  Returned via ox/oy. */
static void editor_cursor_grab_motion(Editor* restrict ed, float xrel, float yrel,
                                      float* restrict ox, float* restrict oy) {
    ed->virt_x += xrel;
    ed->virt_y += yrel;
    if (ox) *ox = ed->virt_x;
    if (oy) *oy = ed->virt_y;
}

/** @brief End a drag grab: warp the cursor back to the press point (SDL
 *        recommends warping BEFORE leaving relative mode), then restore
 *        normal cursor visibility and motion. */
static void editor_cursor_grab_end(Editor* restrict ed) {
    if (!ed->slider_grab) return;
    if (ed->window) {
        SDL_WarpMouseInWindow(ed->window, ed->grab_x, ed->grab_y);
        SDL_SetWindowRelativeMouseMode(ed->window, false);
        SDL_ShowCursor();
    }
    ed->slider_grab = false;
}

/** @brief Handle one SDL event (window-relative mouse coords → field coords). */
static void editor_handle_event(Editor* restrict ed, const SDL_Event* restrict e) {
    switch (e->type) {
        case SDL_EVENT_QUIT:
            ed->quit = true;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(ed->window, &w, &h);
            if (w > 0 && h > 0) { ed->pending_w = (uint32_t)w; ed->pending_h = (uint32_t)h; }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            if (!ed->field) break;   /* events can arrive before build_ui */
            int fx, fy;
            float wx = e->motion.x, wy = e->motion.y;
            if (ed->slider_grab)
                /* cursor is frozen in relative mode: drive the slider from the
                 * virtual position accumulated from the motion deltas */
                editor_cursor_grab_motion(ed, e->motion.xrel, e->motion.yrel, &wx, &wy);
            editor_window_to_field(ed, ed->window, wx, wy, &fx, &fy);
            editor_cursor_at(ed, fx, fy);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (!ed->field) break;
            ed->input_dirty = true;
            int fx, fy;
            editor_window_to_field(ed, ed->window, e->button.x, e->button.y, &fx, &fy);
            const uint32_t bm = e->button.button == SDL_BUTTON_LEFT  ? LMB :
                                e->button.button == SDL_BUTTON_RIGHT ? RMB : MMB;
            if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                editor_press(ed, fx, fy, bm, SDL_GetModState());
                /* a slider/encoder press grabs the cursor: hidden + unmovable
                 * while dragging; on release it warps back to the press point */
                const Entity* pr = ed->field->pressed;
                if (pr && (pr->type == ST_SLIDER || pr->type == ST_ENCODER))
                    editor_cursor_grab_begin(ed, e->button.x, e->button.y);
            } else {
                editor_release(ed, fx, fy, bm);
                if (ed->slider_grab && !ed->field->pressed)
                    editor_cursor_grab_end(ed);
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            if (!ed->field) break;
            ed->input_dirty = true;
            int fx, fy;
            /* the wheel event carries the cursor position in mouse_x/mouse_y;
             * x/y are the scroll DELTAS — passing them as the hit position sent
             * every scroll to the top-left corner, so sliders never scrolled
             * (and the stray hover change repainted the background grey).
             * During a grab the real position is frozen — use the virtual one. */
            float mwx = e->wheel.mouse_x, mwy = e->wheel.mouse_y;
            if (ed->slider_grab) { mwx = ed->virt_x; mwy = ed->virt_y; }
            editor_window_to_field(ed, ed->window, mwx, mwy, &fx, &fy);
            field_scroll(ed->field, fx, fy, (int)e->wheel.x, (int)e->wheel.y);
            break;
        }
        case SDL_EVENT_KEY_DOWN:
            ed->input_dirty = true;
            if (e->key.key == SDLK_ESCAPE) {
                /* Esc cancels an active light transform instead of quitting */
                if (ed->xform_mode != XFORM_NONE) editor_xform_cancel(ed);
                else ed->quit = true;
            } else {
                editor_xform_key(ed, (uint32_t)e->key.key);
            }
            break;
        default:
            break;
    }
}

/** @brief Drain pending SDL events; when wait_ms > 0, block up to wait_ms. */
static void editor_pump_events(Editor* restrict ed, int wait_ms) {
    SDL_Event e;
    ed->picks_this_pump = 0;   /* the hover pick is capped at 1 per pump call */
    if (wait_ms > 0) {
        if (!SDL_WaitEventTimeout(&e, wait_ms)) return;
        editor_handle_event(ed, &e);
    }
    while (SDL_PollEvent(&e))
        editor_handle_event(ed, &e);
}

/* --- presentation ------------------------------------------------------------------ */

/** @brief Upload all field layers to the backend textures (init / resize). */
static void editor_upload_all(Editor* restrict ed) {
    renderer_upload_layer(&ed->renderer, R_LAYER_BG, ed->field->layer[BG]->data,
                          ed->field->layer[BG]->width, ed->field->layer[BG]->height);
    renderer_upload_layer(&ed->renderer, R_LAYER_NG, ed->field->layer[NG]->data,
                          ed->field->layer[NG]->width, ed->field->layer[NG]->height);
    renderer_upload_layer(&ed->renderer, R_LAYER_FG, ed->field->layer[FG]->data,
                          ed->field->layer[FG]->width, ed->field->layer[FG]->height);
    renderer_upload_layer(&ed->renderer, R_LAYER_TL, ed->field->layer[TL]->data,
                          ed->field->layer[TL]->width, ed->field->layer[TL]->height);
    renderer_upload_layer(&ed->renderer, R_LAYER_ST, ed->field->layer[ST]->data,
                          ed->field->layer[ST]->width, ed->field->layer[ST]->height);
    renderer_upload_layer(&ed->renderer, R_LAYER_SN, ed->field->layer[SN]->data,
                          ed->field->layer[SN]->width, ed->field->layer[SN]->height);
}

/** @brief Upload only the dirty rect of each layer (per-frame path). */
static void editor_upload_dirty(Editor* restrict ed) {
    static const int map[][2] = {
        { R_LAYER_BG, BG }, { R_LAYER_NG, NG }, { R_LAYER_FG, FG },
        { R_LAYER_TL, TL }, { R_LAYER_ST, ST }, { R_LAYER_SN, SN },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        Frame* fr = ed->field->layer[map[i][1]];
        if (!fr->is_dirty) continue;
        renderer_update_layer_rect(&ed->renderer, map[i][0], fr->data, fr->width, fr->height,
                                   fr->dirty.l, fr->dirty.t,
                                   fr->dirty.r - fr->dirty.l + 1,
                                   fr->dirty.b - fr->dirty.t + 1);
        fr->is_dirty = false;
    }
}

/** @brief Apply a pending window resize: resize the field, fix up the
 *         viewport entity, resize the renderer + mesh GPU, re-upload. */
/** @brief Re-stamp the hit-test stencils after a resize (the windowed loop's
 *         resize path). The viewport plugin entity is fullscreen, but
 *         field_anchor_node's buffer resize crops/zero-fills, so the grown
 *         area would be unstamped — re-stamp the viewport node's LOCAL
 *         buffer first, then rebuild SC/SN via field_rebuild_stencils.
 *         The rebuild (NOT a bare re-copy of the node buffers) is the
 *         point: copy_at skips zero pixels, so a bare re-copy would leak the
 *         fullscreen viewport stamp through every panel's bare frame, and
 *         the hit test would resolve that leaked index as a node-local
 *         entity of the panel — hovering/clicking a panel would act on a
 *         phantom control (e.g. the mesh panel's VIEW button). */
static void editor_stencils_after_resize(Editor* restrict ed) {
    Node* vn = ed->viewport_node;
    if (!vn || !ed->viewport) return;
    const ltrb32u local = { 0, 0, vn->width - 1, vn->height - 1 };
    field_draw_ltrb_f(&vn->buffer, &local, ed->viewport->index);
    field_rebuild_stencils(ed->field);
}

static void editor_apply_pending_resize(Editor* restrict ed) {
    if (!ed->pending_w) return;
    const uint32_t w = ed->pending_w, h = ed->pending_h;
    ed->pending_w = 0;

    field_resize_field(ed->field, w, h);

    Node* vn = ed->viewport_node;
    Entity* frame = &vn->at[0];
    ed->viewport->bounds.l = frame->bounds.l;
    ed->viewport->bounds.t = frame->bounds.t;
    field_viewport_set_size(ed->viewport, vn->width, vn->height);
    editor_stencils_after_resize(ed);

    if (renderer_resize(&ed->renderer, RENDERER_WINDOW_SDL3(ed->window), w, h))
        editor_upload_all(ed);
#if defined(LOOM_RENDERER_VULKAN)
    mesh_gpu_resize(&ed->mesh_gpu, &ed->renderer, w, h);
#endif
    ed->field->repaint = true;
}

/* --- interactive host loop ----------------------------------------------------------- */

static int editor_write_ppm(const Frame* restrict f, const char* path);

/** @brief Run the interactive editor window. Returns the process exit code. */
static int editor_run(uint32_t w, uint32_t h) {
    /* unbuffered stdout: if the process dies mid-frame, the diagnostic
     * prints must still be on the console */
    setvbuf(stdout, nullptr, _IONBF, 0);
    LOOM_ERR("[editor] startup %ux%u\n", w, h);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOOM_ERR("[editor] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    LOOM_ERR("[editor] SDL_Init ok\n");
#if defined(LOOM_RENDERER_OPENGL)
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP;
#if defined(LOOM_RENDERER_OPENGL)
    flags |= SDL_WINDOW_OPENGL;
#else
    flags |= SDL_WINDOW_VULKAN;
#endif

    Editor ed;
    memset(&ed, 0, sizeof(ed));
    ed.light.dx = 0.45f; ed.light.dy = -0.30f; ed.light.dz = 0.84f;
    ed.light.ambient = 0.30f;
    ed.light.intensity = 1.0f;
    editor_materials_default(ed.materials);
    memcpy(g_sw_mats, ed.materials, sizeof g_sw_mats);
    editor_terragen_defaults(&ed);

    ed.window = SDL_CreateWindow("loom — mesh slice", (int)w, (int)h, flags);
    LOOM_ERR("[editor] window: %s\n", ed.window ? "ok" : SDL_GetError());
    if (!ed.window) {
        LOOM_ERR("[editor] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
#if defined(LOOM_RENDERER_OPENGL)
    SDL_GLContext glctx = SDL_GL_CreateContext(ed.window);
    if (!glctx) {
        LOOM_ERR("[editor] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(ed.window);
        SDL_Quit();
        return 1;
    }
    SDL_GL_SetSwapInterval(1);
#endif
    editor_pump_events(&ed, 0);   /* catch the initial pixel-size event */

    {
        int fw = 0, fh = 0;
        SDL_GetWindowSizeInPixels(ed.window, &fw, &fh);
        if (fw > 0 && fh > 0) { w = (uint32_t)fw; h = (uint32_t)fh; }
    }

    editor_build_ui(&ed, w, h);
    LOOM_ERR("[editor] build_ui returned\n");
    editor_world_init(&ed, false);   /* empty grid; the terragen node generates */
    /* scale the ground grid so the whole workspace fits the window at start */
    const float fit_zoom = field_viewport_fit_grid(ed.viewport);
    LOOM_ERR("[editor] world ready (grid fit zoom %.3f)\n", fit_zoom);
    LOOM_ERR("[editor] volume: %u chunks (%u^3 cells), workspace [%d..%d) — empty grid, TERRAIN panel generates\n",
           ed.world.chunk_count, ed.world.chunk, ed.world.bmin.x, ed.world.bmax.x);

    if (!renderer_init(&ed.renderer, RENDERER_WINDOW_SDL3(ed.window), w, h)) {
        LOOM_ERR("[editor] failed to initialize %s backend\n", EDITOR_RENDERER_NAME);
        SDL_DestroyWindow(ed.window);
        SDL_Quit();
        return 1;
    }
    LOOM_ERR("[editor] renderer: %s (%ux%u) — LMB brush, RMB select, Esc quit (TERRAIN panel: generate/clear)\n",
           EDITOR_RENDERER_NAME, w, h);
    LOOM_ERR("[editor] renderer_init ok\n");
    editor_upload_all(&ed);

#if defined(LOOM_RENDERER_VULKAN)
    /* The GPU mesh path: shadow + offscreen MSAA pass + in-pass overlay.
     * If it cannot come up (device/pipeline limits), wire the software
     * raster hook so the editor still renders meshes instead of nothing.
     * LOOM_MESH_SW=1 forces the software path (diagnostics: separates
     * extraction problems from GPU-path problems). */
    const bool force_sw = getenv("LOOM_MESH_SW") != nullptr;
    if (force_sw)
        LOOM_ERR("[editor] LOOM_MESH_SW set — forcing the software mesh path\n");
    else if (!mesh_gpu_init(&ed.mesh_gpu, &ed.renderer, w, h))
        LOOM_ERR("[editor] mesh GPU path unavailable — falling back to software\n");
    if (force_sw || !ed.mesh_gpu.ok) {
        g_sw_ed = &ed;
        field_viewport_mesh_sw = editor_sw_overlay;
        field_viewport_mat_color = editor_sw_palette;
    }
#else
    /* software path: the viewport plugin calls the raster hook per NG rebuild */
    g_sw_ed = &ed;
    field_viewport_mesh_sw = editor_sw_overlay;
    field_viewport_mat_color = editor_sw_palette;
#endif

    /* FPS + stats state. */
    double fps_t0 = editor_now();
    int    fps_frames = 0;

    /* Frame pacing (same reasoning as the old editor). */
    int refresh = 60;
    {
        SDL_DisplayID disp = SDL_GetDisplayForWindow(ed.window);
        const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(disp);
        if (dm && dm->refresh_rate > 0.0f) refresh = (int)dm->refresh_rate + 0.5f;
    }
    const double frame_interval = 1.0 / (double)refresh;
    double next_frame = editor_now() + frame_interval;

    while (!ed.quit) {
        LOOM_FRAME_MARK();
        const double iter_t0 = editor_now();
#if defined(LOOM_PERF)
        double pf_pump = 0.0, pf_mid = 0.0, pf_begin = 0.0, pf_upload = 0.0;
        double pf_mesh = 0.0, pf_pass = 0.0, pf_present = 0.0;
#endif
        /* pending remesh work counts as frame work: during a GENERATE drain the
         * pump must not idle-wait 100 ms per frame, or the drain crawls */
        const bool had_work = ed.input_dirty || ed.field->repaint || ed.pending_w != 0 ||
                              ed.dirty_left > 0;
#if defined(LOOM_PERF)
        const double pump_t0 = editor_now();
#endif
        if (had_work) {
            const double wait = next_frame - editor_now();
            if (wait > 0.0) editor_pump_events(&ed, (int)(wait * 1000.0) + 1);
            else editor_pump_events(&ed, 0);
        } else {
            editor_pump_events(&ed, 100);
        }
#if defined(LOOM_PERF)
        pf_pump = (editor_now() - pump_t0) * 1e3;   /* ACTUAL pump time, not the requested wait */
        const double mid_t0 = editor_now();
#endif
        editor_apply_pending_resize(&ed);
        editor_poll_sidebar(&ed);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        editor_poll_terragen(&ed);
        editor_poll_lights(&ed);
        editor_remesh_frame(&ed, had_work);
        field_new_frame(ed.field);
        /* safety net: if the drag was lost without a BUTTON_UP, release the grab */
        if (ed.slider_grab && !ed.field->pressed) editor_cursor_grab_end(&ed);
#if defined(LOOM_PERF)
        pf_mid = (editor_now() - mid_t0) * 1e3;     /* polls + remesh + field_new_frame */
#endif

        /* Debug hooks (window-size independent). */
        static int frame_no = 0;
        ++frame_no;

        /* LOOM_TEST_EDIT=x,y — one brush stamp at a screen point, frame 2. */
        if (frame_no == 2) {
            const char* ev = getenv("LOOM_TEST_EDIT");
            if (ev) {
                int cx = 0, cy = 0;
                if (sscanf(ev, "%d,%d", &cx, &cy) == 2) {
                    editor_brush_press(&ed, cx, cy);
                    /* the hook fires after this frame's remesh; keep the mesh
                     * array covering the new chunks before the draw reads it */
                    editor_meshes_sync(&ed);
                }
            }
        }
        /* LOOM_TEST_VIEW=mode — force a debug view, frame 2. */
        if (frame_no == 2) {
            const char* v = getenv("LOOM_TEST_VIEW2");
            if (v) editor_set_view_mode(&ed, (int32_t)atoi(v));
        }
        /* LOOM_TEST_QUIT_AT=<frame> — clean shutdown at that frame. */
        {
            const char* qa = getenv("LOOM_TEST_QUIT_AT");
            if (qa && frame_no == atoi(qa)) ed.quit = true;
        }
        /* One-shot pipeline probe: SN stencil + extraction state, so a
         * blank viewport can be attributed without a debugger. */
        if (frame_no == 2) {
            const uint32_t px = ((uint32_t)ed.viewport->bounds.l +
                                 (uint32_t)ed.viewport->bounds.r) / 2;
            const uint32_t py = ((uint32_t)ed.viewport->bounds.t +
                                 (uint32_t)ed.viewport->bounds.b) / 2;
#if defined(LOOM_RENDERER_VULKAN)
            const int gpu_ok = (int)ed.mesh_gpu.ok;
#else
            const int gpu_ok = 0;   /* software path build */
#endif
            LOOM_ERR("[mesh] probe: SN@vp-center=%u node=%u tris=%llu chunks=%u "
                   "dirty=%u gpu=%d\n",
                   field_frame_get(ed.field->layer[SN], px, py),
                   (uint32_t)(ed.viewport_node - ed.field->node),
                   (unsigned long long)ed.tri_count, ed.world.chunk_count,
                   ed.dirty_last, gpu_ok);
        }

        const bool active = ed.input_dirty || ed.field->repaint;
        ed.input_dirty = false;
        if (!active) {
            fps_frames = 0;
            fps_t0 = editor_now();
#if defined(LOOM_PERF)
            LOOM_PERF_LOG("idle frame: %.1fms total (pump %.1f mid %.1f)  dirty %u left %u  tris %llu",
                          (editor_now() - iter_t0) * 1e3, pf_pump, pf_mid,
                          ed.dirty_last, ed.dirty_left, (unsigned long long)ed.tri_count);
#endif
            continue;
        }

        const bool scene = ed.field->repaint;
        const bool prof = getenv("LOOM_PROFILE") != nullptr;
        double t_draw = 0;
        if (scene) {
            const double t0 = editor_now();
            editor_markers_clear(&ed);
            LOOM_ZONE("field_draw_scene");
            field_draw_scene(ed.field);
            if (ed.show_gizmos)   /* GIZMOS toggle OFF: leave the marker stamps cleared */
                editor_markers_draw(&ed);
            t_draw = editor_now() - t0;
            LOOM_ZONE_END();
        }

        uint32_t image_index;
        {
            LOOM_ZONE("renderer_begin_frame");
#if defined(LOOM_PERF)
            const double pb0 = editor_now();
#endif
            const bool ok = renderer_begin_frame(&ed.renderer, &image_index);
            LOOM_ZONE_END();
#if defined(LOOM_PERF)
            pf_begin = (editor_now() - pb0) * 1e3;
#endif
            if (!ok) {
                int fw2 = 0, fh2 = 0;
                SDL_GetWindowSizeInPixels(ed.window, &fw2, &fh2);
                if (fw2 > 0 && fh2 > 0) { ed.pending_w = (uint32_t)fw2; ed.pending_h = (uint32_t)fh2; }
                editor_apply_pending_resize(&ed);
                continue;
            }
        }
        if (scene) {
            LOOM_ZONE("editor_upload_dirty");
#if defined(LOOM_PERF)
            const double pu0 = editor_now();
#endif
            editor_upload_dirty(&ed);
            LOOM_ZONE_END();
#if defined(LOOM_PERF)
            pf_upload = (editor_now() - pu0) * 1e3;
#endif
        }
#if defined(LOOM_RENDERER_VULKAN)
        /* Mesh GPU frame: upload changed chunk buffers, shadow pass,
         * offscreen MSAA mesh pass (records into the current command
         * buffer, outside the backend's render pass). */
        if (ed.mesh_gpu.ok) {
            LOOM_ZONE("mesh_gpu_frame");
#if defined(LOOM_PERF)
            const double pm0 = editor_now();
#endif
            auto ext = (Viewport*)ed.viewport->extension;
            EditorCam cam;
            editor_cam_build(&cam, ed.viewport, ed.field->width, ed.field->height);
            ed.uploads_last = mesh_gpu_frame(&ed.mesh_gpu, &ed.renderer, &cam, &ed.light,
                                             ed.points, ed.point_count,
                                             ed.materials, ed.meshes, ed.world.chunk_count,
                                             nullptr, nullptr, 0,
                                             ext->mode, &ed.world, &ed.viewport->bounds,
                                             (uint32_t)(ed.viewport_node - ed.field->node),
                                             0.008 /* 8 ms upload budget per frame */);
            LOOM_ZONE_END();
#if defined(LOOM_PERF)
            pf_mesh = (editor_now() - pm0) * 1e3;
#endif
        }
#endif
        {
            LOOM_ZONE("render_pass");
#if defined(LOOM_PERF)
            const double pp0 = editor_now();
#endif
            renderer_begin_render(&ed.renderer, image_index);
            renderer_draw_layer(&ed.renderer, R_LAYER_BG);
            renderer_draw_layer(&ed.renderer, R_LAYER_NG);
#if defined(LOOM_RENDERER_VULKAN)
            /* Mesh overlay between NG and FG (hover highlight stays on top). */
            if (ed.mesh_gpu.ok)
                mesh_gpu_draw(&ed.mesh_gpu, &ed.renderer,
                              (uint32_t)(ed.viewport_node - ed.field->node));
#endif
            renderer_draw_layer(&ed.renderer, R_LAYER_FG);
            renderer_draw_layer(&ed.renderer, R_LAYER_TL);
            if (ed.field->staging)
                renderer_draw_layer(&ed.renderer, R_LAYER_ST);
            LOOM_ZONE_END();
#if defined(LOOM_PERF)
            pf_pass = (editor_now() - pp0) * 1e3;
#endif
        }
        {
            LOOM_ZONE("present");
#if defined(LOOM_PERF)
            const double pr0 = editor_now();
#endif
            renderer_end_frame(&ed.renderer, image_index);
            LOOM_ZONE_END();
#if defined(LOOM_PERF)
            pf_present = (editor_now() - pr0) * 1e3;
#endif
            if (frame_no == 1)
                LOOM_ERR("[editor] first frame presented\n");
        }
        next_frame = editor_now() + frame_interval;
        if (prof) {
            static int prof_n = 0;
            if (++prof_n % 30 == 1)
                LOOM_LOG("[prof] draw %.1f ms  remesh %.2f ms  dirty %u  tris %llu\n",
                        t_draw * 1e3, ed.remesh_ms, ed.dirty_last,
                        (unsigned long long)ed.tri_count);
        }

        /* FPS + stats lines. */
        ++fps_frames;
        {
            const double now = editor_now();
            if (now - fps_t0 >= 0.5) {
                char buf[TEXTBOX_SIZE];
                const double fps = (double)fps_frames / (now - fps_t0);
                snprintf(buf, sizeof buf, "FPS %.0f", fps);
                field_set_text_data(ed.fps_box, buf);
                const double vol_mb = (double)ed.world.chunk_count *
                                     ((double)SFIELD_CHUNK_VOL * 6.0) / (1024.0 * 1024.0);
                const double mesh_mb = 0.0;   /* filled by the GPU path below */
                /* the EMA only updates on frames that actually remeshed —
                 * show "--" when the last frame had no dirty chunks, so a
                 * one-off 900 ms GENERATE remesh doesn't read as ongoing.
                 * The textbox holds TEXTBOX_SIZE-1 = 31 chars, so the on-panel
                 * line is compact (tris in K/M); the full line goes to stderr. */
                char rem[24];
                if (ed.dirty_last > 0) snprintf(rem, sizeof rem, "%.2fms", ed.remesh_ms);
                else                   snprintf(rem, sizeof rem, "--");
                char tris[16];
                if (ed.tri_count >= 1000000u)
                    snprintf(tris, sizeof tris, "%.2fM", (double)ed.tri_count / 1e6);
                else if (ed.tri_count >= 1000u)
                    snprintf(tris, sizeof tris, "%.1fK", (double)ed.tri_count / 1e3);
                else
                    snprintf(tris, sizeof tris, "%llu", (unsigned long long)ed.tri_count);
                snprintf(buf, sizeof buf, "REMESH %s D%u T%s V%uMB",
                         rem, ed.dirty_last, tris, (unsigned)vol_mb);
                field_set_text_data(ed.stats_box, buf);
                LOOM_LOG("[stats] REMESH %s  DIRTY %u  LEFT %u  TRIS %llu  UPLOADS %u  VOL %.1fMB  MESH %.1fMB\n",
                        rem, ed.dirty_last, ed.dirty_left, (unsigned long long)ed.tri_count,
                        ed.uploads_last, vol_mb, mesh_mb);
                ed.field->repaint = true;
                fps_frames = 0;
                fps_t0 = now;
            }
        }

        /* LOOM_DUMP_FRAME=path — composited layers to PPM (GUI layers only;
         * the GPU mesh pass lives on the swapchain, so windowed dumps show
         * the software overlay — use --headless for the mesh capture). */
        {
            const char* p = getenv("LOOM_DUMP_FRAME");
            if (p) {
                Frame out;
                field_frame_init(&out, ed.field->width, ed.field->height);
                field_composite(ed.field, &out, 0, 0);
                if (editor_write_ppm(&out, p) == 0)
                    LOOM_ERR("[editor] dumped frame (%ux%u) to %s\n",
                           ed.field->width, ed.field->height, p);
                field_frame_flush(&out);
            }
        }
#if defined(LOOM_PERF)
        {
            static int perf_frame = 0;
            LOOM_PERF_LOG("frame %d: %.1fms total | pump %.1f mid %.1f draw %.1f begin %.1f upload %.1f mesh %.1f pass %.1f present %.1f | remesh %.2fms dirty %u left %u tris %llu chunks %u",
                          perf_frame++, (editor_now() - iter_t0) * 1e3,
                          pf_pump, pf_mid, t_draw * 1e3, pf_begin, pf_upload, pf_mesh, pf_pass, pf_present,
                          ed.remesh_ms, ed.dirty_last, ed.dirty_left,
                          (unsigned long long)ed.tri_count, ed.world.chunk_count);
        }
#endif
    }

#if defined(LOOM_RENDERER_VULKAN)
    mesh_gpu_destroy(&ed.mesh_gpu, &ed.renderer);
#endif
    renderer_destroy(&ed.renderer);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);
    for (uint32_t i = 0; i < ed.mesh_cap; ++i) free(ed.meshes[i].v);
    free(ed.meshes);
    free(ed.mesh_aabb);
    editor_cong_stroke_end(&ed);
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n) free(ed.tex_px[n]);
    editor_sidebar_free_sprite();
    snets_ctx_free(&ed.snctx);
    dcon_ctx_free(&ed.dconctx);
    sfield_free(&ed.world);
    if (ed.slider_grab && ed.window) SDL_SetWindowRelativeMouseMode(ed.window, false);
    SDL_ShowCursor();   /* never leave the OS cursor hidden */
    SDL_DestroyWindow(ed.window);
    SDL_Quit();
    return 0;
}

/* --- benchmark harness (loom --bench) --------------------------------------------
 * Headless timings for the mesh slice: cold full-scene extraction, a single
 * dirty-chunk remesh (the per-frame cost of one brush stamp), continuous
 * sculpting (stamp + remesh every frame), and the software raster fallback.
 *
 *   loom --bench        LOOM_WIN=WxH, LOOM_BENCH_SEED=N
 */
#if defined(_WIN32)
    #include <windows.h>
#else
    #include <time.h>
#endif

static double editor_now_dbg(void) {
#if defined(_WIN32)
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

/* Cold full-scene extraction + dirty single-stamp remesh timings for the
 * currently active extractor (the caller sets ed.extractor). */
static void editor_bench_remesh(Editor* restrict ed, const char* tag) {
    const int N = 30;
    /* cold: full-scene extraction */
    {
        const double t0 = editor_now_dbg();
        for (uint32_t i = 0; i < ed->world.chunk_count; ++i) ed->world.chunks[i].dirty = true;
        editor_remesh_dirty(ed);
        LOOM_ERR("[bench] %s cold extract : %8.2f ms  (%u chunks, %llu tris)\n",
               tag, (editor_now_dbg() - t0) * 1e3, ed->world.chunk_count,
               (unsigned long long)ed->tri_count);
    }
    /* dirty: one brush stamp -> remesh (the interactive editing cost) */
    {
        double ms = 0;
        uint32_t dirty = 0;
        for (int i = 0; i < N; ++i) {
            sfield_brush_sphere(&ed->world, (SFCoord){ 3 * i, 0, 14 }, 2.5f, 1, SFIELD_SUBTRACT);
            const double t0 = editor_now_dbg();
            editor_remesh_dirty(ed);
            ms += (editor_now_dbg() - t0) * 1e3;
            dirty += ed->dirty_last;
        }
        LOOM_ERR("[bench] %s dirty remesh : %8.2f ms/frame avg over %d  (dirty avg %.1f chunks)\n",
               tag, ms / N, N, (double)dirty / N);
    }
}

static int editor_bench(uint32_t w, uint32_t h) {
    Editor ed;
    memset(&ed, 0, sizeof(ed));
    editor_materials_default(ed.materials);
    memcpy(g_sw_mats, ed.materials, sizeof g_sw_mats);
    editor_terragen_defaults(&ed);
    ed.light.dx = 0.45f; ed.light.dy = -0.30f; ed.light.dz = 0.84f;
    ed.light.ambient = 0.30f;
    ed.light.intensity = 1.0f;
    editor_build_ui(&ed, w, h);
    editor_world_init(&ed, true);
    editor_meshes_sync(&ed);

    /* both extractors, each on a freshly seeded demo scene */
    editor_bench_remesh(&ed, "snets");
    editor_set_extractor(&ed, EXT_DCON);
    sfield_clear(&ed.world);
    sfield_scene_demo(&ed.world, 20260101u);
    editor_bench_remesh(&ed, "dcon ");
    editor_set_extractor(&ed, EXT_SNETS);
    /* software raster fallback (the headless/OpenGL render path) */
    {
        EditorCam cam;
        editor_cam_build(&cam, ed.viewport, w, h);
        float* zbuf = malloc((size_t)w * h * sizeof(float));
        Frame* ng = ed.field->layer[NG];
        const double t0 = editor_now_dbg();
        meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_sw_palette,
                      ed.meshes, ed.world.chunk_count, nullptr, 0, ng, nullptr, zbuf,
                      nullptr);
        const double ms = (editor_now_dbg() - t0) * 1e3;
        LOOM_ERR("[bench] software raster: %8.2f ms  (%ux%u, %llu tris)\n",
               ms, w, h, (unsigned long long)ed.tri_count);
        free(zbuf);
    }
    /* save/load round trip (manifold asset) */
    {
        const double t0 = editor_now_dbg();
        const bool ok = sfield_save_manifold(&ed.world, ed.materials, &ed.light,
                                            ed.points, ed.point_count, "loom-save.manifold");
        LOOM_ERR("[bench] manifold save: %8.2f ms  (%s)\n", (editor_now_dbg() - t0) * 1e3,
               ok ? "ok" : "FAILED");
    }

    for (uint32_t i = 0; i < ed.mesh_cap; ++i) free(ed.meshes[i].v);
    free(ed.meshes);
    free(ed.mesh_aabb);
    editor_cong_stroke_end(&ed);
    for (int n = 1; n <= EDITOR_TEX_MAX; ++n) free(ed.tex_px[n]);
    editor_sidebar_free_sprite();
    snets_ctx_free(&ed.snctx);
    dcon_ctx_free(&ed.dconctx);
    sfield_free(&ed.world);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);
    LOOM_ERR("[bench] done\n");
    return 0;
}

/* --- headless self-test --------------------------------------------------------------- */

static int g_fail_count = 0;
#define CHECK(cond, ...) do { \
    if (cond) { printf("  ok: " __VA_ARGS__); printf("\n"); } \
    else { ++g_fail_count; printf("  FAIL: " __VA_ARGS__); printf("\n"); } \
} while (0)

/** @brief Write a composited frame as a binary PPM (P6). Returns 0 on success. */
static int editor_write_ppm(const Frame* restrict f, const char* path) {
    FILE* fp = fopen(path, "wb");
    if (!fp) return -1;
    fprintf(fp, "P6\n%u %u\n255\n", f->width, f->height);
    for (uint32_t i = 0; i < f->width * f->height; ++i) {
        const uint32_t px = f->data[i];
        const uint8_t rgb[3] = {
            (uint8_t)((px >> 24) & 0xFF),
            (uint8_t)((px >> 16) & 0xFF),
            (uint8_t)((px >>  8) & 0xFF),
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}

/** @brief The software overlay the viewport hook calls in headless/OpenGL.
 *         (defined near the top of this file: editor_sw_overlay) */

/** @brief FNV-1a hash of a chunk mesh's vertex soup (test helper). */
static uint64_t editor_mesh_hash(const SNMesh* restrict m) {
    uint64_t h = 1469598103934665603ull;
    const uint8_t* p = (const uint8_t*)m->v;
    for (uint32_t i = 0; i < m->vert_count * (uint32_t)sizeof(SNVertex); ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

/**
 * @brief Headless mode: no window/GPU. Builds the UI through the s7 layout,
 *        seeds the demo scene, extracts it, runs the host-integration checks
 *        (brush via screen pick, radio modes, save/load),
 *        renders the meshes with the SOFTWARE rasteriser through the same
 *        viewport hook the OpenGL backend uses, and writes the composited
 *        frame to editor_headless.ppm. Data-level volume/extraction tests
 *        live in tests/test_mesh.c (the loom-tests target).
 * @return 0 when all checks pass, 1 otherwise.
 */
/** @brief True when the world column (x,y) has any solid cell (test helper). */
static bool editor_col_solid(const Editor* restrict ed, int32_t x, int32_t y) {
    for (int32_t z = ed->world.bmin.z; z < ed->world.bmax.z; ++z)
        if (sfield_get_sdf(&ed->world, x, y, z) < 0.0f) return true;
    return false;
}

static int editor_headless(uint32_t w, uint32_t h) {
    int rc = 0;
    Editor ed;
    memset(&ed, 0, sizeof(ed));
    editor_materials_default(ed.materials);
    memcpy(g_sw_mats, ed.materials, sizeof g_sw_mats);
    editor_terragen_defaults(&ed);
    ed.light.dx = 0.45f; ed.light.dy = -0.30f; ed.light.dz = 0.84f;
    ed.light.ambient = 0.30f;
    ed.light.intensity = 1.0f;

    LOOM_ERR("[headless] build UI (%ux%u)\n", w, h);
    editor_build_ui(&ed, w, h);
    editor_world_init(&ed, true);
    g_sw_ed = &ed;
    field_viewport_mesh_sw = editor_sw_overlay;   /* the software mesh path */
    field_viewport_mat_color = editor_sw_palette; /* voxel debug-view colours */
    editor_meshes_sync(&ed);
    CHECK(ed.viewport && ed.add_box && ed.stats_box, "init.scm published all handles");
    /* rule 21: every UID is unique and carries a known module byte (AA) —
     * UIDs must come from encode-uid with the mt-…/pt-… constants, never raw hex */
    {
        uint32_t seen[512];
        uint32_t nseen = 0;
        bool dup = false, badmt = false;
        for (uint32_t n = 1; n < ed.field->nodes && !dup; ++n)   /* node 0 = canvas, uid 0 */
            for (uint32_t i = 0; i < ed.field->node[n].entities; ++i) {
                const uint32_t u = ed.field->node[n].at[i].uid;
                if (!u) continue;
                const uint32_t mt = u >> 24;
                if (mt < 1 || mt > 9) badmt = true;   /* mt-viewport..mt-placeholder */
                for (uint32_t k = 0; k < nseen; ++k)
                    if (seen[k] == u) { dup = true; break; }
                if (!dup && nseen < 512) seen[nseen++] = u;
            }
        CHECK(!dup && !badmt, "all %u entity UIDs unique with a valid mt-* module byte (dup=%d badmt=%d)",
              nseen, (int)dup, (int)badmt);
    }

    /* Layout rules (editor/common.scm): read the grid back from s7 and pin
     * the derived geometry — dense grid (ui-gap=2, all heights == ui-text-h),
     * panels stacked FLUSH right of the sidebar strip (x = sidebar-width, no
     * margin, no gaps between widgets), rows on ui-row-pitch, buttons filling
     * the content row. Rule-driven, so grid tweaks in common.scm don't break it. */
    {
        const uint32_t pad   = editor_s7_uid(&ed, "ui-pad");
        const uint32_t gap   = editor_s7_uid(&ed, "ui-gap");
        const uint32_t unit  = editor_s7_uid(&ed, "ui-unit");
        const uint32_t texth = editor_s7_uid(&ed, "ui-text-h");
        const uint32_t rowh  = editor_s7_uid(&ed, "ui-row-h");
        const uint32_t btnh  = editor_s7_uid(&ed, "ui-btn-h");
        const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
        const uint32_t labelw = editor_s7_uid(&ed, "ui-label-w");
        const Node* tb = ed.toolbar_node;
        const Node* st = ed.stats_node;
        const Node* me = ed.mesh_node;
        const Node* xn = ed.texture_node;
        const Node* tg = ed.terragen_node;
        const Node* ph = ed.placeholder_node;
        const Node* lt = ed.lights_node;
        const uint32_t txh = editor_s7_uid(&ed, "texture-height");
        const uint32_t lth = editor_s7_uid(&ed, "lights-height");
        const uint32_t tgh = editor_s7_uid(&ed, "terragen-height");
        CHECK(gap == 4 && texth == 8 && rowh == texth + unit && btnh == rowh &&
              pitch == rowh + gap,
              "dense centred grid: unit=%u gap=%u text-h=%u row-h=%u btn-h=%u pitch=%u"
              " (want 2/4/8/10/10/14)",
              unit, gap, texth, rowh, btnh, pitch);
        /* a text line spans its full element row (core centres the glyph);
         * the mesh widget's mode label (me-mode-uid) sits on ui-row 0 of the
         * mesh panel (mesh.scm) */
        CHECK(me && ed.mode_box && ed.mode_box->parent == me &&
              ed.mode_box->bounds.b - ed.mode_box->bounds.t == (int32_t)rowh &&
              ed.mode_box->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 0 * pitch),
              "text line spans its element row (h=%d want %u, t-off=%d want %u)",
              ed.mode_box ? (int)(ed.mode_box->bounds.b - ed.mode_box->bounds.t) : -1, rowh,
              ed.mode_box && me ? (int)(ed.mode_box->bounds.t - me->at[0].bounds.t) : -1,
              pad + 0 * pitch);
        /* the panels stack FLUSH right of the sidebar strip (x = sidebar-width,
         * no margin), top to bottom with NO gaps: stats, brush widget (toolbar),
         * mesh widget, texture widget, lights panel, terragen panel */
        const uint32_t sbw = editor_s7_uid(&ed, "sidebar-width");
        const uint32_t sth = editor_s7_uid(&ed, "stats-height");
        const uint32_t tbh = editor_s7_uid(&ed, "toolbar-height");
        const uint32_t meh = editor_s7_uid(&ed, "mesh-height");
        CHECK(st && ed.stats_box && ed.stats_box->parent == st &&
              st->at[0].bounds.l == (int32_t)sbw && st->at[0].bounds.t == 0 &&
              st->at[0].bounds.r - st->at[0].bounds.l == (int32_t)st->width,
              "stats panel flush right of the sidebar at (%u,%u), holds the stats readout, %ux%u",
              sbw, 0u, st ? st->width : 0, st ? st->height : 0);
        CHECK(tb && tb->at[0].bounds.l == (int32_t)sbw &&
              tb->at[0].bounds.t == (int32_t)sth &&
              tb->at[0].bounds.r - tb->at[0].bounds.l == (int32_t)tb->width &&
              tb->at[0].bounds.b - tb->at[0].bounds.t == (int32_t)tb->height,
              "brush widget flush right of the sidebar, directly below the stats panel at (%u,%u), frame matches node %ux%u",
              sbw, sth, tb ? tb->width : 0, tb ? tb->height : 0);
        CHECK(me && me->at[0].bounds.l == (int32_t)sbw &&
              me->at[0].bounds.t == (int32_t)(sth + tbh) &&
              me->at[0].bounds.r - me->at[0].bounds.l == (int32_t)me->width,
              "mesh widget flush below the brush widget at (%u,%u), %ux%u",
              sbw, sth + tbh, me ? me->width : 0, me ? me->height : 0);
        CHECK(xn && ed.texture_box && ed.texture_box->parent == xn &&
              xn->at[0].bounds.l == (int32_t)sbw &&
              xn->at[0].bounds.t == (int32_t)(sth + tbh + meh) &&
              xn->at[0].bounds.r - xn->at[0].bounds.l == (int32_t)xn->width,
              "texture widget flush below the mesh widget at (%u,%u), holds the TEXTURE toggle, %ux%u",
              sbw, sth + tbh + meh, xn ? xn->width : 0, xn ? xn->height : 0);
        CHECK(lt && lt->at[0].bounds.l == (int32_t)sbw &&
              lt->at[0].bounds.t == (int32_t)(sth + tbh + meh + txh),
              "lights panel flush below the texture widget at (%d,%d)",
              lt ? (int)lt->at[0].bounds.l : -1, lt ? (int)lt->at[0].bounds.t : -1);
        CHECK(tg && tg->at[0].bounds.l == (int32_t)sbw &&
              tg->at[0].bounds.t == (int32_t)(sth + tbh + meh + txh + lth) &&
              tg->at[0].bounds.r - tg->at[0].bounds.l == (int32_t)tg->width,
              "terragen flush in the left column right under the lights panel at (%d,%d), w=%u",
              tg ? (int)tg->at[0].bounds.l : -1, tg ? (int)tg->at[0].bounds.t : -1,
              tg ? tg->width : 0);
        CHECK(ph && ph->at[0].bounds.l == (int32_t)sbw &&
              ph->at[0].bounds.t == (int32_t)(sth + tbh + meh + txh + lth + tgh) &&
              ph->at[0].bounds.b == (int32_t)h &&
              ph->at[0].bounds.r - ph->at[0].bounds.l == ph->width,
              "placeholder panel fills the rest of the column flush under terragen at (%d,%d), down to the window bottom (b=%d, h=%u), w=%u",
              ph ? (int)ph->at[0].bounds.l : -1, ph ? (int)ph->at[0].bounds.t : -1,
              ph ? (int)ph->at[0].bounds.b : -1, h, ph ? ph->width : 0);
        /* no gaps anywhere in the column: each panel's top == previous panel's
         * bottom (node bounds are exclusive: r = l+width, b = t+height), and the
         * left edge == sidebar right edge (sidebar spans 0..sbw-1) */
        CHECK(st && tb && me && xn && lt && tg && ph &&
              tb->at[0].bounds.t == st->at[0].bounds.b &&
              me->at[0].bounds.t == tb->at[0].bounds.b &&
              xn->at[0].bounds.t == me->at[0].bounds.b &&
              lt->at[0].bounds.t == xn->at[0].bounds.b &&
              tg->at[0].bounds.t == lt->at[0].bounds.b &&
              ph->at[0].bounds.t == tg->at[0].bounds.b &&
              st->at[0].bounds.l == (int32_t)sbw,
              "no gaps: sidebar | stats | brush | mesh | texture | lights | terragen | placeholder all flush");
        /* slider rows on the pitch grid, in the control column, text height
         * (terragen.scm: title row 0, SIZE X row 1, SIZE Y row 2, MAX H row 3) */
        CHECK(ed.tg_sizex && ed.tg_maxh && ed.tg_feature && tg &&
              ed.tg_sizex->bounds.t - tg->at[0].bounds.t == (int32_t)(pad + 1 * pitch) &&
              ed.tg_maxh->bounds.t - ed.tg_sizex->bounds.t == (int32_t)(2 * pitch) &&
              ed.tg_feature->bounds.t - ed.tg_maxh->bounds.t == (int32_t)pitch &&
              ed.tg_maxh->bounds.l == tg->at[0].bounds.l + (int32_t)(pad + labelw + gap) &&
              ed.tg_maxh->bounds.b - ed.tg_maxh->bounds.t == (int32_t)rowh,
              "terragen slider rows on the grid (sizex t-off=%d want %u, maxh pitch=%d want %u, l-off=%d want %u, h=%d want %u)",
              ed.tg_sizex && tg ? (int)(ed.tg_sizex->bounds.t - tg->at[0].bounds.t) : -1, pad + 1 * pitch,
              ed.tg_maxh && ed.tg_sizex ? (int)(ed.tg_maxh->bounds.t - ed.tg_sizex->bounds.t) : -1, 2 * pitch,
              ed.tg_maxh && tg ? (int)(ed.tg_maxh->bounds.l - tg->at[0].bounds.l) : -1, pad + labelw + gap,
              ed.tg_maxh ? (int)(ed.tg_maxh->bounds.b - ed.tg_maxh->bounds.t) : -1, rowh);
        /* the GENERATE/CLEAR button row exactly fills the content row */
        CHECK(ed.tg_gen && ed.tg_clear && tg &&
              ed.tg_gen->bounds.l == tg->at[0].bounds.l + (int32_t)pad &&
              ed.tg_clear->bounds.l - ed.tg_gen->bounds.r == (int32_t)gap &&
              ed.tg_clear->bounds.r == tg->at[0].bounds.r - (int32_t)pad &&
              ed.tg_gen->bounds.b - ed.tg_gen->bounds.t == (int32_t)btnh,
              "button row fills the panel (gen l-off=%d, gap=%d want %u, clear r-off=%d want %u, h=%d want %u)",
              ed.tg_gen && tg ? (int)(ed.tg_gen->bounds.l - tg->at[0].bounds.l) : -1,
              ed.tg_gen && ed.tg_clear ? (int)(ed.tg_clear->bounds.l - ed.tg_gen->bounds.r) : -1, gap,
              ed.tg_clear && tg ? (int)(tg->at[0].bounds.r - ed.tg_clear->bounds.r) : -1, pad,
              ed.tg_gen ? (int)(ed.tg_gen->bounds.b - ed.tg_gen->bounds.t) : -1, btnh);
        /* the mesh widget's SAVE/LOAD button row fills its content row the
         * same way (mesh.scm row 5) */
        CHECK(ed.save_btn && ed.load_btn && me &&
              ed.save_btn->bounds.l == me->at[0].bounds.l + (int32_t)pad &&
              ed.load_btn->bounds.l - ed.save_btn->bounds.r == (int32_t)gap &&
              ed.load_btn->bounds.r == me->at[0].bounds.r - (int32_t)pad &&
              ed.save_btn->bounds.b - ed.save_btn->bounds.t == (int32_t)btnh,
              "mesh SAVE/LOAD row fills the content row (save l-off=%d, gap=%d want %u, load r-off=%d want %u, h=%d want %u)",
              ed.save_btn && me ? (int)(ed.save_btn->bounds.l - me->at[0].bounds.l) : -1,
              ed.save_btn && ed.load_btn ? (int)(ed.load_btn->bounds.l - ed.save_btn->bounds.r) : -1, gap,
              ed.load_btn && me ? (int)(me->at[0].bounds.r - ed.load_btn->bounds.r) : -1, pad,
              ed.save_btn ? (int)(ed.save_btn->bounds.b - ed.save_btn->bounds.t) : -1, btnh);
        /* button captions are CENTRED: the caption box is sized to the text
         * (8px per glyph) and sits at the button's horizontal centre */
        {
            Entity* cap = editor_find_caption(ed.save_btn);
            CHECK(cap && cap->width == 4 * texth &&
                  (int)(cap->bounds.l - ed.save_btn->bounds.l) ==
                      (int)((ed.save_btn->width - cap->width) / 2),
                  "SAVE caption centred over the button (cap w=%u want %u, l-off=%d want %d)",
                  cap ? cap->width : 0, 4 * texth,
                  cap ? (int)(cap->bounds.l - ed.save_btn->bounds.l) : -1,
                  cap ? (int)((ed.save_btn->width - cap->width) / 2) : -1);
        }
        /* slider grips start INSIDE their range: the fine fraction of the
         * default value is folded into coarse at startup (NORM dv=0.5 with
         * min=0.1 would otherwise draw the grip beyond the left border) */
        CHECK(ed.norm_slider && ed.norm_slider->value[CP_FINE] == 0.0f &&
              fabsf(editor_slider_val(ed.norm_slider) - 0.5f) < 1e-6f,
              "NORM slider initial value folded into coarse (v=%.2f fine=%.2f)",
              editor_slider_val(ed.norm_slider), ed.norm_slider->value[CP_FINE]);
        CHECK(ed.brush_slider && fabsf(editor_slider_val(ed.brush_slider) - 2.5f) < 1e-6f,
              "BRUSH slider initial value folded (%.2f)", editor_slider_val(ed.brush_slider));
        /* the brush widget's BRUSH slider sits in the control column on ui-row 0 */
        CHECK(ed.brush_slider && tb &&
              ed.brush_slider->bounds.t - tb->at[0].bounds.t == (int32_t)(pad + 0 * pitch) &&
              ed.brush_slider->bounds.l == tb->at[0].bounds.l + (int32_t)(pad + labelw + gap) &&
              ed.brush_slider->bounds.b - ed.brush_slider->bounds.t == (int32_t)rowh,
              "brush widget BRUSH slider on the grid (t-off=%d want %u, l-off=%d want %u, h=%d want %u)",
              ed.brush_slider && tb ? (int)(ed.brush_slider->bounds.t - tb->at[0].bounds.t) : -1,
              pad + 0 * pitch,
              ed.brush_slider && tb ? (int)(ed.brush_slider->bounds.l - tb->at[0].bounds.l) : -1,
              pad + labelw + gap,
              ed.brush_slider ? (int)(ed.brush_slider->bounds.b - ed.brush_slider->bounds.t) : -1, rowh);
        /* the mesh widget's NORM slider sits on ui-row 2 in the same column
         * (row 0..1 right end is the VOXWIRE icon square, mesh.scm) */
        CHECK(ed.norm_slider && me &&
              ed.norm_slider->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 2 * pitch) &&
              ed.norm_slider->bounds.l == me->at[0].bounds.l + (int32_t)(pad + labelw + gap) &&
              ed.norm_slider->bounds.b - ed.norm_slider->bounds.t == (int32_t)rowh,
              "mesh widget NORM slider on the grid (t-off=%d want %u, l-off=%d want %u, h=%d want %u)",
              ed.norm_slider && me ? (int)(ed.norm_slider->bounds.t - me->at[0].bounds.t) : -1,
              pad + 2 * pitch,
              ed.norm_slider ? (int)(ed.norm_slider->bounds.l - me->at[0].bounds.l) : -1,
              pad + labelw + gap,
              ed.norm_slider ? (int)(ed.norm_slider->bounds.b - ed.norm_slider->bounds.t) : -1, rowh);
        /* WPOW (row 7) and PROJ (row 8) sliders sit in the same control column */
        CHECK(ed.wpow_slider && ed.proj_slider && me &&
              ed.wpow_slider->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 7 * pitch) &&
              ed.proj_slider->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 8 * pitch) &&
              ed.wpow_slider->bounds.l == me->at[0].bounds.l + (int32_t)(pad + labelw + gap) &&
              ed.proj_slider->bounds.l == me->at[0].bounds.l + (int32_t)(pad + labelw + gap),
              "mesh widget WPOW/PROJ sliders on the grid (wpow t-off=%d proj t-off=%d want %u)",
              ed.wpow_slider && me ? (int)(ed.wpow_slider->bounds.t - me->at[0].bounds.t) : -1,
              ed.proj_slider && me ? (int)(ed.proj_slider->bounds.t - me->at[0].bounds.t) : -1,
              pad + 8 * pitch);
    }

    /* WPOW/PROJ start on the classic defaults (0 = uniform QEF weights /
     * plain crossing average, bitwise the pre-feature behavior) and drive
     * the extraction scratch + queue a full remesh on change */
    CHECK(ed.wpow_slider && fabsf(editor_slider_val(ed.wpow_slider) - 0.0f) < 1e-6f &&
          ed.dcon_wpow == 0.0f && ed.dconctx.wpow == 0.0f,
          "WPOW starts at 0 (slider + ctx)");
    CHECK(ed.proj_slider && fabsf(editor_slider_val(ed.proj_slider) - 0.0f) < 1e-6f &&
          ed.snets_proj == 0 && ed.snctx.proj == 0,
          "PROJ starts at 0 (slider + ctx)");
    {
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
        editor_set_slider(ed.wpow_slider, 2.0f);
        editor_poll_mesh(&ed);
        bool all_dirty = ed.world.chunk_count > 0;
        for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
            all_dirty = ed.world.chunks[i].dirty;
        CHECK(fabsf(ed.dcon_wpow - 2.0f) < 1e-6f && all_dirty,
              "WPOW slider -> dcon_wpow 2 + full remesh queued");
        editor_set_slider(ed.proj_slider, 2.0f);
        editor_poll_mesh(&ed);
        CHECK(ed.snets_proj == 2, "PROJ slider -> snets_proj 2");
        editor_set_slider(ed.wpow_slider, 0.0f);
        editor_set_slider(ed.proj_slider, 0.0f);
        editor_poll_mesh(&ed);
        CHECK(ed.dcon_wpow == 0.0f && ed.snets_proj == 0, "WPOW/PROJ restored to 0");
    }

    /* Grip-release semantics for the extraction-baked sliders (NORM/WPOW/PROJ):
     * while the grip is HELD (field->pressed on the slider) only the live value
     * moves and NO remesh is queued; on RELEASE a changed value queues the full
     * remesh — the net updates after the grip is let go, not only on edits.
     * (Programmatic sets in headless have pressed == NULL, i.e. at rest.) */
    {
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
        ed.field->pressed = ed.norm_slider;                    /* grip held */
        editor_set_slider(ed.norm_slider, 1.5f);
        editor_poll_mesh(&ed);
        bool any_dirty = false;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) any_dirty |= ed.world.chunks[i].dirty;
        CHECK(fabsf(ed.snets_h - 1.5f) < 1e-6f && !any_dirty,
              "NORM mid-drag: live h=1.5, no remesh while the grip is held");
        ed.field->pressed = nullptr;                         /* grip released */
        editor_poll_mesh(&ed);
        bool all_dirty = ed.world.chunk_count > 0;
        for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
            all_dirty = ed.world.chunks[i].dirty;
        CHECK(all_dirty && fabsf(ed.snets_h - 1.5f) < 1e-6f,
              "NORM on release: full remesh queued");
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
        ed.field->pressed = ed.wpow_slider;
        editor_set_slider(ed.wpow_slider, 3.0f);
        editor_poll_mesh(&ed);
        any_dirty = false;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) any_dirty |= ed.world.chunks[i].dirty;
        CHECK(fabsf(ed.dcon_wpow - 3.0f) < 1e-6f && !any_dirty,
              "WPOW mid-drag: live 3.0, no remesh while the grip is held");
        ed.field->pressed = nullptr;
        editor_poll_mesh(&ed);
        all_dirty = ed.world.chunk_count > 0;
        for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
            all_dirty = ed.world.chunks[i].dirty;
        CHECK(all_dirty && fabsf(ed.dcon_wpow - 3.0f) < 1e-6f,
              "WPOW on release: full remesh queued");
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
        ed.field->pressed = ed.proj_slider;
        editor_set_slider(ed.proj_slider, 2.0f);
        editor_poll_mesh(&ed);
        any_dirty = false;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) any_dirty |= ed.world.chunks[i].dirty;
        CHECK(ed.snets_proj == 2 && !any_dirty,
              "PROJ mid-drag: live 2, no remesh while the grip is held");
        ed.field->pressed = nullptr;
        editor_poll_mesh(&ed);
        all_dirty = ed.world.chunk_count > 0;
        for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
            all_dirty = ed.world.chunks[i].dirty;
        CHECK(all_dirty && ed.snets_proj == 2, "PROJ on release: full remesh queued");
        /* restore defaults (at rest -> each change queues a remesh, harmless here) */
        editor_set_slider(ed.norm_slider, 0.5f);
        editor_set_slider(ed.wpow_slider, 0.0f);
        editor_set_slider(ed.proj_slider, 0.0f);
        editor_poll_mesh(&ed);
        CHECK(fabsf(ed.snets_h - 0.5f) < 1e-6f && ed.dcon_wpow == 0.0f && ed.snets_proj == 0,
              "NORM/WPOW/PROJ restored to defaults");
    }

    /* STYLE radio (group 5, one row 9): SMOOTH default on; switching to
     * STRICT/CRYSTAL updates mesh_style and queues a full remesh */
    {
        const Node* me = ed.mesh_node;
        const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
        const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
        CHECK(ed.style_smooth_box && ed.style_strict_box && ed.style_crystal_box && me &&
              ed.style_smooth_box->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 9 * pitch) &&
              ed.style_strict_box->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 9 * pitch) &&
              ed.style_crystal_box->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 9 * pitch),
              "STYLE radios share ui-row 9 (t-off=%d want %u)",
              ed.style_smooth_box && me ? (int)(ed.style_smooth_box->bounds.t - me->at[0].bounds.t) : -1,
              pad + 9 * pitch);
        CHECK(ed.style_smooth_box->value[CP_COARSE] > 0.5f &&
              ed.style_strict_box->value[CP_COARSE] < 0.5f &&
              ed.style_crystal_box->value[CP_COARSE] < 0.5f &&
              ed.mesh_style == SN_STYLE_SMOOTH && ed.snctx.style == SN_STYLE_SMOOTH &&
              ed.dconctx.style == SN_STYLE_SMOOTH,
              "STYLE starts SMOOTH (radios + ctx)");
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
        ed.style_smooth_box->value[CP_COARSE] = 0.0f;
        ed.style_strict_box->value[CP_COARSE] = 1.0f;
        editor_poll_mesh(&ed);
        bool all_dirty = ed.world.chunk_count > 0;
        for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
            all_dirty = ed.world.chunks[i].dirty;
        CHECK(ed.mesh_style == SN_STYLE_STRICT && all_dirty,
              "STYLE radio -> STRICT + full remesh queued");
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "strict remesh via radio (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.style_strict_box->value[CP_COARSE] = 0.0f;
        ed.style_crystal_box->value[CP_COARSE] = 1.0f;
        editor_poll_mesh(&ed);
        CHECK(ed.mesh_style == SN_STYLE_CRYSTAL, "STYLE radio -> CRYSTAL");
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "crystal remesh via radio (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.style_crystal_box->value[CP_COARSE] = 0.0f;
        ed.style_smooth_box->value[CP_COARSE] = 1.0f;
        editor_poll_mesh(&ed);
        CHECK(ed.mesh_style == SN_STYLE_SMOOTH, "STYLE radio back to SMOOTH");
        editor_remesh_dirty(&ed);
    }

    /* tuning table actually drove the host values; texture-index materials 1
     * ..6 share one neutral grey albedo so the per-slot texture (n.png) is
     * not tinted differently per material */
    CHECK(fabsf(ed.materials[1].r - 0.75f) < 0.01f && ed.light.ambient > 0.2f,
          "tuning.scm drove materials + light (mat1 r=%.2f amb=%.2f)",
          ed.materials[1].r, ed.light.ambient);
    {
        bool all_grey = true;
        for (int n = 1; n <= EDITOR_TEX_MAX && all_grey; ++n)
            if (fabsf(ed.materials[n].r - ed.materials[1].r) > 1e-6f ||
                fabsf(ed.materials[n].g - ed.materials[1].g) > 1e-6f ||
                fabsf(ed.materials[n].b - ed.materials[1].b) > 1e-6f ||
                fabsf(ed.materials[n].r - ed.materials[n].g) > 1e-6f ||
                fabsf(ed.materials[n].g - ed.materials[n].b) > 1e-6f)
                all_grey = false;
        CHECK(all_grey, "materials 1..%d are the same grey (mat1 %.2f %.2f %.2f)",
              EDITOR_TEX_MAX, ed.materials[1].r, ed.materials[1].g, ed.materials[1].b);
    }

    /* palette.scm is the single source of truth for UI colours: every define
     * must read back, and the field library's built-in palette enum (which it
     * uses to draw panels/buttons/text) must equal the scm values — that is
     * what makes ALL UI colours trace back to the scm file */
    {
        static const struct { const char* name; uint32_t want; } pal[] = {
            /* pal-background intentionally differs from the library's BACKGROUND enum:
             * the viewport NG fill (vp_col_background) covers the canvas BG layer */
            { "pal-background", 0x1E272CFFu }, { "pal-foreground", FOREGROUND },
            { "pal-text", TEXT }, { "pal-selection-background", SELECTIONBACKGROUND },
            { "pal-selection-foreground", SELECTIONFOREGROUND }, { "pal-buttons", BUTTONS },
            { "pal-second-background", SECONDBACKGROUND }, { "pal-disabled", DISABLED },
            { "pal-contrast", CONTRAST }, { "pal-active", ACTIVE }, { "pal-border", BORDER },
            { "pal-highlight", HIGHLIGHT }, { "pal-notifications", NOTIFICATIONS },
            { "pal-accent", ACCENT }, { "pal-excluded", EXCLUDED },
            { "pal-green", GREEN }, { "pal-yellow", YELLOW }, { "pal-blue", BLUE },
            { "pal-red", RED }, { "pal-purple", PURPLE }, { "pal-orange", ORANGE },
            { "pal-cyan", CYAN }, { "pal-gray", GRAY }, { "pal-white", VARIABLES },
            { "pal-error", 0xFF5370FFu },  /* enum ERROR is clobbered by the Win32 ERROR macro */
            { "pal-comments", COMMENTS }, { "pal-variables", VARIABLES },
            { "pal-links", LINKS }, { "pal-functions", FUNCTIONS }, { "pal-keywords", KEYWORDS },
            { "pal-tags", TAGS }, { "pal-strings", STRINGS }, { "pal-operators", OPERATORS },
            { "pal-attributes", ATTRIBUTES }, { "pal-numbers", NUMBERS }, { "pal-parameters", PARAMETERS },
            { "pal-minor", MINOR }, { "pal-major", MAJOR },
            { "pal-socket-in", SOCKET_IN }, { "pal-socket-out", SOCKET_OUT },
            { "pal-tree", 0x546E7A70u },   /* editor-side only (has alpha) */
            { "pal-editor-bg", 0x141A1FFFu }, { "pal-grid", 0x2E3C43FFu },  /* editor-side only */
            { "pal-icon-dim", 0x3A4E58FFu },   /* editor-side only: sidebar icon OFF tint */
            /* axis markers alias the RGB entries (pal-axis-x = pal-red, ...) */
            { "pal-axis-x", RED }, { "pal-axis-y", GREEN }, { "pal-axis-z", BLUE },
        };
        bool all = true;
        for (size_t i = 0; i < sizeof(pal) / sizeof(pal[0]); ++i) {
            s7_pointer v = s7_name_to_value(ed.s7, pal[i].name);
            if (!s7_is_integer(v) || (uint32_t)s7_integer(v) != pal[i].want) {
                printf("    palette mismatch: %s -> %s%08llx, want %08x\n", pal[i].name,
                       s7_is_integer(v) ? "" : "<missing> ",
                       s7_is_integer(v) ? (unsigned long long)s7_integer(v) : 0ull,
                       pal[i].want);
                all = false;
            }
        }
        CHECK(all, "palette.scm: all %zu colours read back and match the library palette enum",
              sizeof(pal) / sizeof(pal[0]));
        CHECK(vp_col_background == 0x141A1FFFu && vp_col_grid == 0x2E3C43FFu &&
              vp_col_grid_minor == (uint32_t)MINOR &&
              vp_col_highlight == (uint32_t)GREEN && vp_col_slice_solid == (uint32_t)RED &&
              vp_col_slice_empty == (uint32_t)CYAN &&
              vp_col_selection_fg == (uint32_t)SELECTIONFOREGROUND &&
              vp_col_marker == (uint32_t)ACCENT &&
              vp_col_axis_x == (uint32_t)RED && vp_col_axis_y == (uint32_t)GREEN &&
              vp_col_axis_z == (uint32_t)BLUE,
              "viewport colours applied from palette.scm (bg=%08x grid=%08x grid-minor=%08x hl=%08x)",
              vp_col_background, vp_col_grid, vp_col_grid_minor, vp_col_highlight);
    }

    /* full extract once */
    for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
    editor_remesh_dirty(&ed);
    CHECK(ed.tri_count > 2000, "demo scene extracted (%llu tris over %u chunks)",
          (unsigned long long)ed.tri_count, ed.world.chunk_count);
    CHECK(ed.dirty_last == ed.world.chunk_count, "remesh consumed the whole dirty set (%u/%u)",
          ed.dirty_last, ed.world.chunk_count);

    /* extractor switch: both algorithms must extract the demo scene, the
     * switch must queue a full remesh, and dcon vertices must be finite
     * (QEF must never blow up) */
    {
        const int ext0 = ed.extractor;   /* LOOM_MESHER may start on dcon */
        editor_set_extractor(&ed, EXT_SNETS);   /* normalise for the switch test */
        editor_remesh_dirty(&ed);
        editor_set_extractor(&ed, EXT_DCON);
        uint32_t dirty = 0;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) dirty += ed.world.chunks[i].dirty;
        CHECK(dirty == ed.world.chunk_count,
              "switching extractor marks every chunk dirty (%u/%u)", dirty, ed.world.chunk_count);
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "dcon extracted the demo scene (%llu tris)",
              (unsigned long long)ed.tri_count);
        bool finite = ed.mesh_cap >= ed.world.chunk_count;
        for (uint32_t i = 0; finite && i < ed.world.chunk_count; ++i) {
            const SNMesh* m = &ed.meshes[i];
            for (uint32_t v = 0; v < m->vert_count; ++v) {
                const SNVertex* sv = &m->v[v];
                if (!isfinite(sv->px) || !isfinite(sv->py) || !isfinite(sv->pz) ||
                    !isfinite(sv->nx) || !isfinite(sv->ny) || !isfinite(sv->nz)) {
                    finite = false;
                    break;
                }
            }
        }
        CHECK(finite, "dcon vertices/normals all finite (no QEF blow-up)");
        editor_set_extractor(&ed, EXT_SNETS);
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "switched back to snets (%llu tris)",
              (unsigned long long)ed.tri_count);
        editor_set_extractor(&ed, ext0);   /* restore the startup extractor */
        editor_remesh_dirty(&ed);
    }

    /* brush through the screen-pick path: click the hill top (project a
     * world point on the hill to the screen, stamp SUB there) */
    {
        float sx, sy;
        field_viewport_project(ed.viewport, 0.5f, 0.5f, 15.5f, &sx, &sy);
        const uint64_t before = ed.tri_count;
        ed.brush_op = SFIELD_SUBTRACT;
        ed.brush_radius = 3.0f;
        editor_brush_press(&ed, (int)sx, (int)sy);
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count != before, "brush via screen pick changed the mesh (%llu -> %llu)",
              (unsigned long long)before, (unsigned long long)ed.tri_count);
        CHECK(sfield_sample(&ed.world, 0.5f, 0.5f, 15.5f) > 0.0f,
              "carve actually removed the hill-top cells at the pick point");
    }

    /* ground-plane press (no mesh under the cursor): the brush must rest ON
     * the z=0 plane, so even the minimum radius (1) stamps real z extent —
     * stamping at z=0 would clip the lower half below the workspace floor and
     * leave a flat pancake (z extent 0..0) */
    {
        sfield_clear(&ed.world);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count == 0, "cleared world renders no geometry");
        ed.brush_op = SFIELD_UNION;
        ed.brush_radius = EDITOR_BRUSH_RADIUS_MIN;
        editor_brush_press(&ed, (int)(ed.field->width / 2), (int)(ed.field->height / 2));
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 0, "min-radius ground-plane press stamped geometry (%llu tris)",
              (unsigned long long)ed.tri_count);
        int32_t minz = INT32_MAX, maxz = -1;
        for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x; ++x)
                    if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f) {
                        if (z < minz) minz = z;
                        if (z > maxz) maxz = z;
                    }
        CHECK(maxz > minz, "min-radius ground stamp has z extent (z %d..%d)", minz, maxz);
        /* restore the demo scene for the remaining checks */
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored (%llu tris)",
              (unsigned long long)ed.tri_count);
    }

    /* z-locked paint drags: press locks paint_z; drag motions must stamp on
     * that same z plane even when the cursor moves over taller geometry */
    {
        float sx, sy;
        field_viewport_project(ed.viewport, 22.5f, 0.5f, 24.5f, &sx, &sy);  /* arch pillar top */
        ed.brush_op = SFIELD_UNION;
        ed.brush_radius = 3.0f;
        editor_brush_press(&ed, (int)sx, (int)sy);
        const float locked_z = ed.paint_z;
        CHECK(locked_z > 20.0f, "press locked the brush z at the pillar top (%.2f)", locked_z);
        /* drag far across the viewport — over lower ground geometry */
        ed.drag_mode = DRAG_PAINT;
        ed.painting = true;
        editor_cursor_at(&ed, (int)sx + 200, (int)sy + 120);
        CHECK((int32_t)floorf(ed.paint_z + 0.5f) == (int32_t)floorf(locked_z + 0.5f),
              "drag kept the locked z (%.2f)", ed.paint_z);
        CHECK(ed.paint_cell.z == (int32_t)floorf(locked_z + 0.5f),
              "drag stamp stayed on the locked plane (cell z=%d want %d)",
              ed.paint_cell.z, (int32_t)floorf(locked_z + 0.5f));
        ed.drag_mode = DRAG_NONE;
        ed.painting = false;
        editor_remesh_dirty(&ed);
    }

    /* radio modes: SUB checkbox on -> op switches */
    {
        ed.add_box->value[CP_COARSE] = 0.0f;
        ed.sub_box->value[CP_COARSE] = 1.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ed.brush_op == SFIELD_SUBTRACT, "toolbar radio switches the brush op");
        ed.add_box->value[CP_COARSE] = 1.0f;
        ed.sub_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ed.brush_op == SFIELD_UNION, "and back to UNION");
    }

    /* radio-group exclusivity is PER GROUP: clicking a radio must clear only
     * the other radios of the SAME group id, never radios of other groups.
     * (The core compared the pressed entity's radio_id to itself — always
     * true — so any radio click cleared EVERY radio in the field; e.g.
     * clicking a TEX grid slot switched PLANAR/TRIPLANAR off.) */
    {
        /* known state: ADD/SUB = group 1, SNETS/DCON = group 2,
         * PLANAR/TRIPLANAR = group 3, TEX grid = group 4 */
        ed.add_box->value[CP_COARSE] = 1.0f;       ed.sub_box->value[CP_COARSE] = 0.0f;
        ed.snets_box->value[CP_COARSE] = 1.0f;     ed.dcon_box->value[CP_COARSE] = 0.0f;
        ed.tex_planar_box->value[CP_COARSE] = 1.0f; ed.tex_tri_box->value[CP_COARSE] = 0.0f;
        ed.tex1_box->value[CP_COARSE] = 1.0f;      ed.tex2_box->value[CP_COARSE] = 0.0f;
        /* click TEX 2 (a real press/release through the hit test) */
        {
            const int cx = (ed.tex2_box->bounds.l + ed.tex2_box->bounds.r) / 2;
            const int cy = (ed.tex2_box->bounds.t + ed.tex2_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
        }
        CHECK(ed.tex2_box->value[CP_COARSE] > 0.5f && ed.tex1_box->value[CP_COARSE] < 0.5f,
              "clicking TEX 2 selects it and clears TEX 1 (same group 4)");
        CHECK(ed.tex_planar_box->value[CP_COARSE] > 0.5f && ed.tex_tri_box->value[CP_COARSE] < 0.5f,
              "clicking a TEX radio leaves the mapping group 3 untouched (PLANAR still on)");
        CHECK(ed.add_box->value[CP_COARSE] > 0.5f && ed.sub_box->value[CP_COARSE] < 0.5f &&
              ed.snets_box->value[CP_COARSE] > 0.5f,
              "clicking a TEX radio leaves groups 1/2 untouched (ADD, SNETS still on)");
        /* click TRIPLANAR (group 3) */
        {
            const int cx = (ed.tex_tri_box->bounds.l + ed.tex_tri_box->bounds.r) / 2;
            const int cy = (ed.tex_tri_box->bounds.t + ed.tex_tri_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
        }
        CHECK(ed.tex_tri_box->value[CP_COARSE] > 0.5f && ed.tex_planar_box->value[CP_COARSE] < 0.5f,
              "clicking TRIPLANAR flips the mapping group 3");
        CHECK(ed.tex2_box->value[CP_COARSE] > 0.5f,
              "clicking a mapping radio leaves the TEX group 4 untouched (TEX 2 still on)");
        /* click SUB (group 1) */
        {
            const int cx = (ed.sub_box->bounds.l + ed.sub_box->bounds.r) / 2;
            const int cy = (ed.sub_box->bounds.t + ed.sub_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
        }
        CHECK(ed.sub_box->value[CP_COARSE] > 0.5f && ed.add_box->value[CP_COARSE] < 0.5f,
              "clicking SUB flips group 1");
        CHECK(ed.tex2_box->value[CP_COARSE] > 0.5f && ed.tex_tri_box->value[CP_COARSE] > 0.5f &&
              ed.snets_box->value[CP_COARSE] > 0.5f,
              "clicking SUB leaves groups 2/3/4 untouched");
        /* restore defaults */
        ed.add_box->value[CP_COARSE] = 1.0f;       ed.sub_box->value[CP_COARSE] = 0.0f;
        ed.tex_planar_box->value[CP_COARSE] = 1.0f; ed.tex_tri_box->value[CP_COARSE] = 0.0f;
        ed.tex1_box->value[CP_COARSE] = 1.0f;      ed.tex2_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
    }

    /* FREEZE toggle (brush widget, stack-push sprite, right end of rows 1..2):
     * ON -> ADD/SUB stamp only a 1-voxel-thick layer per column; the BRUSH
     * slider still sets the XY radius */
    {
        CHECK(ed.freeze_box && ed.freeze_box->type == ST_SPRITE_CHECKBOX &&
              ed.freeze_box->parent == ed.toolbar_node,
              "FREEZE toggle exists: ST_SPRITE_CHECKBOX in the brush widget");
        {
            const Node* bn = ed.toolbar_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const uint32_t chk = editor_s7_uid(&ed, "ui-check");
            const int32_t side = (int32_t)(2 * chk + gap);
            CHECK(ed.freeze_box->bounds.r - bn->at[0].bounds.r == -(int32_t)pad &&
                  ed.freeze_box->bounds.t - bn->at[0].bounds.t == (int32_t)(pad + 1 * pitch) &&
                  (int32_t)ed.freeze_box->width == side && (int32_t)ed.freeze_box->height == side,
                  "FREEZE toggle is a %d px square at the right end of rows 1..2", side);
        }
        CHECK(((Checkbox*)ed.freeze_box->extension)->sprite != nullptr,
              "FREEZE toggle has its stack-push sprite attached");
        CHECK(!ed.brush_freeze, "FREEZE off by default");
        {
            const int cx = (ed.freeze_box->bounds.l + ed.freeze_box->bounds.r) / 2;
            const int cy = (ed.freeze_box->bounds.t + ed.freeze_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
            editor_poll_toolbar(&ed);
            CHECK(ed.brush_freeze, "clicking FREEZE toggles it ON");
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
            editor_poll_toolbar(&ed);
            CHECK(!ed.brush_freeze, "and back OFF");
        }

        /* ADD on an empty world: freeze ON stamps exactly 1 z-layer per column,
         * XY extent follows the radius; freeze OFF stamps a ball */
        {
            ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
            editor_set_slider(ed.brush_slider, 3.0f);
            editor_poll_toolbar(&ed);   /* drives brush_op + brush_radius from the controls */
            CHECK(ed.brush_op == SFIELD_UNION && fabsf(ed.brush_radius - 3.0f) < 1e-4f,
                  "ADD + radius 3.0 driven through the controls");
            int32_t maxh = 0;
            uint32_t cols = 0;
            bool col_2_0 = false, col_4_0 = false;
            ed.freeze_box->value[CP_COARSE] = 1.0f;   /* drive the checkbox, poll reads it */
            editor_poll_toolbar(&ed);
            CHECK(ed.brush_freeze, "FREEZE checkbox ON -> brush_freeze flag set");
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x; ++x) {
                    int32_t h = 0;
                    for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                        if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f) ++h;
                    if (h > 0) ++cols;
                    if (h > maxh) maxh = h;
                    if (x == 2 && y == 0) col_2_0 = h > 0;
                    if (x == 4 && y == 0) col_4_0 = h > 0;
                }
            CHECK(maxh == 1 && cols > 0,
                  "FREEZE on: ADD stamps exactly 1 z-layer per column (maxh=%d over %u cols)",
                  maxh, cols);
            CHECK(col_2_0 && !col_4_0,
                  "FREEZE on: XY radius still follows the BRUSH slider (col x=2 in, x=4 out)");

            ed.freeze_box->value[CP_COARSE] = 0.0f;
            editor_poll_toolbar(&ed);
            CHECK(!ed.brush_freeze, "FREEZE checkbox OFF -> flag cleared");
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            maxh = 0;
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x; ++x) {
                    int32_t h = 0;
                    for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                        if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f) ++h;
                    if (h > maxh) maxh = h;
                }
            CHECK(maxh > 1, "FREEZE off: the same stamp is a ball (maxh=%d)", maxh);

            /* SUB with freeze removes exactly ONE layer from a column */
            sfield_clear(&ed.world);
            sfield_brush_box(&ed.world, (SFCoord){ 0, 0, 6 }, 5.0f, 5.0f, 2.5f, 0.0f, 1, SFIELD_UNION);
            int32_t h0 = 0;
            for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                if (sfield_get_sdf(&ed.world, 0, 0, z) < 0.0f) ++h0;
            ed.add_box->value[CP_COARSE] = 0.0f; ed.sub_box->value[CP_COARSE] = 1.0f;
            ed.freeze_box->value[CP_COARSE] = 1.0f;
            editor_poll_toolbar(&ed);
            CHECK(ed.brush_op == SFIELD_SUBTRACT, "SUB driven through the radio");
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 7.0f);   /* top layer of the slab */
            int32_t h1 = 0;
            for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                if (sfield_get_sdf(&ed.world, 0, 0, z) < 0.0f) ++h1;
            CHECK(h1 == h0 - 1,
                  "FREEZE on: SUB removes exactly 1 layer (col height %d -> %d)", h0, h1);
            ed.freeze_box->value[CP_COARSE] = 0.0f;
            editor_poll_toolbar(&ed);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 7.0f);
            int32_t h2 = 0;
            for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                if (sfield_get_sdf(&ed.world, 0, 0, z) < 0.0f) ++h2;
            CHECK(h2 < h1, "FREEZE off: SUB carves deeper (col height -> %d)", h2);
        }

        /* restore the demo scene for the remaining checks */
        ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
        ed.freeze_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed);
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored after the FREEZE test (%llu tris)",
              (unsigned long long)ed.tri_count);
    }

    /* SHAPE radios (brush widget row 3, circle/square icon sprites, group 5):
     * circle = round footprint (ball, or flat disc when frozen), square =
     * box footprint (cube / 1-layer slab) */
    {
        CHECK(ed.shape_circle_box && ed.shape_square_box &&
              ed.shape_circle_box->type == ST_SPRITE_CHECKBOX &&
              ed.shape_square_box->type == ST_SPRITE_CHECKBOX &&
              ed.shape_circle_box->parent == ed.toolbar_node,
              "SHAPE radios exist: sprite checkboxes in the brush widget");
        {
            const Node* bn = ed.toolbar_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const uint32_t chk = editor_s7_uid(&ed, "ui-check");
            const int32_t side = (int32_t)(2 * chk + gap);   /* same 24 px as the FREEZE (stack-push) square */
            CHECK(ed.shape_circle_box->bounds.t - bn->at[0].bounds.t == (int32_t)(pad + 1 * pitch) &&
                  (int32_t)ed.shape_circle_box->width == side &&
                  (int32_t)ed.shape_circle_box->height == side &&
                  (int32_t)ed.shape_square_box->width == side,
                  "SHAPE radios are %d px squares on rows 1..2 (same size as FREEZE)", side);
            CHECK(ed.shape_circle_box->bounds.l < ed.shape_square_box->bounds.l &&
                  ed.shape_square_box->bounds.l < ed.cong_box->bounds.l &&
                  ed.cong_box->bounds.l < ed.freeze_box->bounds.l &&
                  ed.freeze_box->bounds.r - bn->at[0].bounds.r == -(int32_t)pad &&
                  ed.cong_box->bounds.l + side + (int32_t)gap == ed.freeze_box->bounds.l &&
                  ed.shape_square_box->bounds.l + side + (int32_t)gap == ed.cong_box->bounds.l &&
                  ed.shape_circle_box->bounds.l + side + (int32_t)gap == ed.shape_square_box->bounds.l,
                  "icon squares left-to-right: circle, square, CONG, FREEZE (SHAPE before CONG/FREEZE)");
            CHECK((ed.shape_circle_box->flags & RADIO) && (ed.shape_square_box->flags & RADIO) &&
                  ((Checkbox*)ed.shape_circle_box->extension)->radio_id == 5 &&
                  ((Checkbox*)ed.shape_square_box->extension)->radio_id == 5,
                  "both SHAPE radios are RADIO group 5");
            CHECK(((Checkbox*)ed.shape_circle_box->extension)->sprite != nullptr &&
                  ((Checkbox*)ed.shape_square_box->extension)->sprite != nullptr,
                  "both SHAPE radios have their icon sprites attached");
        }
        editor_poll_toolbar(&ed);
        CHECK(ed.brush_round, "SHAPE defaults to circle (brush_round=true)");
        /* click SQUARE: group-5 exclusivity must clear CIRCLE */
        {
            const int cx = (ed.shape_square_box->bounds.l + ed.shape_square_box->bounds.r) / 2;
            const int cy = (ed.shape_square_box->bounds.t + ed.shape_square_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
            editor_poll_toolbar(&ed);
            CHECK(!ed.brush_round && ed.shape_square_box->value[CP_COARSE] > 0.5f &&
                  ed.shape_circle_box->value[CP_COARSE] < 0.5f,
                  "clicking SQUARE selects it and clears CIRCLE (group 5), brush_round=false");
            const int kx = (ed.shape_circle_box->bounds.l + ed.shape_circle_box->bounds.r) / 2;
            const int ky = (ed.shape_circle_box->bounds.t + ed.shape_circle_box->bounds.b) / 2;
            editor_press(&ed, kx, ky, LMB, 0);
            editor_release(&ed, kx, ky, LMB);
            editor_poll_toolbar(&ed);
            CHECK(ed.brush_round && ed.shape_circle_box->value[CP_COARSE] > 0.5f &&
                  ed.shape_square_box->value[CP_COARSE] < 0.5f,
                  "clicking CIRCLE switches back (group 5)");
        }

        /* footprint: non-freeze, radius 3 at (0,0,6) — square (cube) claims the
         * corner column (2,2), circle (ball) leaves it empty */
        {
            ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
            ed.freeze_box->value[CP_COARSE] = 0.0f;
            editor_set_slider(ed.brush_slider, 3.0f);
            editor_poll_toolbar(&ed);
#define COL_SOLID(X, Y) ({ int32_t zz, hh = 0;                 for (zz = ed.world.bmin.z; zz < ed.world.bmax.z; ++zz)                     if (sfield_get_sdf(&ed.world, (X), (Y), zz) < 0.0f) { hh = 1; break; } hh; })
            ed.shape_square_box->value[CP_COARSE] = 1.0f;
            ed.shape_circle_box->value[CP_COARSE] = 0.0f;
            editor_poll_toolbar(&ed);
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            CHECK(editor_col_solid(&ed, 2, 2) && editor_col_solid(&ed, 2, 0),
                  "SHAPE=square: ADD claims the box corner column (2,2)");
            ed.shape_circle_box->value[CP_COARSE] = 1.0f;
            ed.shape_square_box->value[CP_COARSE] = 0.0f;
            editor_poll_toolbar(&ed);
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            CHECK(!editor_col_solid(&ed, 2, 2) && editor_col_solid(&ed, 2, 0),
                  "SHAPE=circle: ADD leaves the corner (2,2) empty, keeps (2,0)");
            /* freeze + square: still exactly 1 layer, corner claimed */
            ed.shape_square_box->value[CP_COARSE] = 1.0f;
            ed.shape_circle_box->value[CP_COARSE] = 0.0f;
            ed.freeze_box->value[CP_COARSE] = 1.0f;
            editor_poll_toolbar(&ed);
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            int32_t maxh = 0;
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x; ++x) {
                    int32_t h = 0;
                    for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                        if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f) ++h;
                    if (h > maxh) maxh = h;
                }
            CHECK(maxh == 1 && editor_col_solid(&ed, 2, 2),
                  "FREEZE+square: 1 layer thick AND corner column claimed (maxh=%d)", maxh);
            /* freeze + circle: still 1 layer, but the corner is OUT (true disc) */
            ed.shape_circle_box->value[CP_COARSE] = 1.0f;
            ed.shape_square_box->value[CP_COARSE] = 0.0f;
            editor_poll_toolbar(&ed);
            sfield_clear(&ed.world);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            maxh = 0;
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x; ++x) {
                    int32_t h = 0;
                    for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z; ++z)
                        if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f) ++h;
                    if (h > maxh) maxh = h;
                }
            CHECK(maxh == 1 && !editor_col_solid(&ed, 2, 2) && editor_col_solid(&ed, 2, 0),
                  "FREEZE+circle: 1 layer thick, corner (2,2) OUT, (2,0) in — a real disc (maxh=%d)",
                  maxh);
        }

        /* restore the demo scene for the remaining checks */
        ed.shape_circle_box->value[CP_COARSE] = 1.0f;
        ed.shape_square_box->value[CP_COARSE] = 0.0f;
        ed.freeze_box->value[CP_COARSE] = 0.0f;
        ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed);
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored after the SHAPE test (%llu tris)",
              (unsigned long long)ed.tri_count);
    }

    /* CONG toggle (brush widget, congruent-to icon, between SHAPE and FREEZE):
     * FREEZE-mode only — the 1-layer stamp follows the terrain height per
     * column and does nothing over empty columns */
    {
        CHECK(ed.cong_box && ed.cong_box->type == ST_SPRITE_CHECKBOX &&
              ed.cong_box->parent == ed.toolbar_node,
              "CONG toggle exists: ST_SPRITE_CHECKBOX in the brush widget");
        {
            const Node* bn = ed.toolbar_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const int32_t side = (int32_t)(ed.freeze_box->width);
            CHECK((int32_t)ed.cong_box->width == side &&
                  ed.cong_box->bounds.l + side + (int32_t)gap == ed.freeze_box->bounds.l &&
                  ed.cong_box->bounds.t == ed.freeze_box->bounds.t,
                  "CONG toggle is a %d px square directly before FREEZE", side);
        }
        CHECK(((Checkbox*)ed.cong_box->extension)->sprite != nullptr,
              "CONG toggle has its congruent-to sprite attached");
        editor_poll_toolbar(&ed);
        CHECK(!ed.brush_congruent, "CONG off by default");
        {
            const int cx = (ed.cong_box->bounds.l + ed.cong_box->bounds.r) / 2;
            const int cy = (ed.cong_box->bounds.t + ed.cong_box->bounds.b) / 2;
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
            editor_poll_toolbar(&ed);
            CHECK(ed.brush_congruent, "clicking CONG toggles it ON");
            editor_press(&ed, cx, cy, LMB, 0);
            editor_release(&ed, cx, cy, LMB);
            editor_poll_toolbar(&ed);
            CHECK(!ed.brush_congruent, "and back OFF");
        }

        /* behavior: two blobs of different heights. FREEZE+CONG+ADD puts exactly
         * one new cell on top of EACH column's own terrain top inside the radius.
         * The reference top is snapshotted at PRESS: within ONE stroke
         * (press..release) repeat stamps restamp the same layer (no piling up),
         * while a NEW stroke re-snapshots and sees previous strokes' edits.
         * Empty/outside columns are never touched. */
        {
            ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
            ed.shape_circle_box->value[CP_COARSE] = 1.0f; ed.shape_square_box->value[CP_COARSE] = 0.0f;
            ed.freeze_box->value[CP_COARSE] = 1.0f;
            ed.cong_box->value[CP_COARSE] = 1.0f;
            editor_set_slider(ed.brush_slider, 4.0f);
            editor_poll_toolbar(&ed);
            sfield_clear(&ed.world);
            sfield_brush_sphere(&ed.world, (SFCoord){ -4, 0, 6 }, 3.0f, 1, SFIELD_UNION);  /* low blob */
            sfield_brush_sphere(&ed.world, (SFCoord){  4, 0, 9 }, 3.0f, 1, SFIELD_UNION);  /* high blob */
            /* snapshot the column tops as they are before any stroke */
            const int32_t wx = ed.world.bmax.x - ed.world.bmin.x;
            const int32_t wy = ed.world.bmax.y - ed.world.bmin.y;
            int32_t* top0 = (int32_t*)malloc((size_t)wx * wy * sizeof(int32_t));
            for (int32_t y = 0; y < wy; ++y)
                for (int32_t x = 0; x < wx; ++x) {
                    const size_t idx = (size_t)x * wy + y;
                    top0[idx] = editor_col_top(&ed.world, ed.world.bmin.x + x, ed.world.bmin.y + y);
                }
            /* STROKE 1 (press..release): ADD, then ADD again at the same point
             * inside the SAME stroke — the second stamp must restamp, not stack */
            editor_cong_stroke_begin(&ed);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);   /* brush centre between the blobs */
            bool ok = true, grew = false, outside = true;
            for (int32_t y = 0; y < wy && ok; ++y)
                for (int32_t x = 0; x < wx && ok; ++x) {
                    const size_t idx = (size_t)x * wy + y;
                    const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                    const float dx = (float)gx + 0.5f - 0.0f, dy = (float)gy + 0.5f - 0.0f;
                    const bool inside = sqrtf(dx * dx + dy * dy) <= 4.0f;
                    int32_t top1 = -1;
                    for (int32_t z = ed.world.bmax.z - 1; z >= ed.world.bmin.z; --z)
                        if (sfield_get_sdf(&ed.world, gx, gy, z) < 0.0f) { top1 = z; break; }
                    if (top0[idx] < 0) {
                        if (inside && top1 >= 0) outside = false;   /* empty column got stamped */
                    } else if (inside) {
                        if (top1 != top0[idx] + 1) ok = false;       /* must grow by exactly 1 */
                        else grew = true;
                    } else {
                        if (top1 != top0[idx]) ok = false;           /* outside: unchanged */
                    }
                }
            CHECK(grew && ok && outside,
                  "FREEZE+CONG+ADD: every terrain column in the radius grew by exactly 1 at its own height; empty/outside columns untouched");
            /* ADD again at the same point within the SAME stroke: the reference
             * is the press-time snapshot, so this restamps the SAME layer */
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            bool idem = true, idem_any = false;
            for (int32_t y = 0; y < wy && idem; ++y)
                for (int32_t x = 0; x < wx && idem; ++x) {
                    const size_t idx = (size_t)x * wy + y;
                    const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                    const float dx = (float)gx + 0.5f, dy = (float)gy + 0.5f;
                    const bool inside = sqrtf(dx * dx + dy * dy) <= 4.0f;
                    int32_t top1 = -1;
                    for (int32_t z = ed.world.bmax.z - 1; z >= ed.world.bmin.z; --z)
                        if (sfield_get_sdf(&ed.world, gx, gy, z) < 0.0f) { top1 = z; break; }
                    if (top0[idx] < 0) { if (inside && top1 >= 0) idem = false; }
                    else if (inside) {
                        if (top1 != top0[idx] + 1) idem = false;   /* must stay +1, not pile to +2 */
                        else idem_any = true;
                    } else if (top1 != top0[idx]) idem = false;
                }
            CHECK(idem && idem_any,
                  "FREEZE+CONG+ADD twice in ONE stroke: restamps the same layer (press-time snapshot, no piling up)");
            editor_cong_stroke_end(&ed);
            /* STROKE 2 (new press): re-snapshots — the stroke-1 layer now counts
             * as terrain, so ADD grows the columns to top0+2 */
            editor_cong_stroke_begin(&ed);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            bool ok2 = true, grew2 = false;
            for (int32_t y = 0; y < wy && ok2; ++y)
                for (int32_t x = 0; x < wx && ok2; ++x) {
                    const size_t idx = (size_t)x * wy + y;
                    const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                    const float dx = (float)gx + 0.5f, dy = (float)gy + 0.5f;
                    const bool inside = sqrtf(dx * dx + dy * dy) <= 4.0f;
                    const int32_t t = editor_col_top(&ed.world, gx, gy);
                    if (top0[idx] < 0) { if (inside && t >= 0) ok2 = false; }
                    else if (inside) {
                        if (t != top0[idx] + 2) ok2 = false;   /* previous strokes ARE seen */
                        else grew2 = true;
                    } else if (t != top0[idx]) ok2 = false;
                }
            CHECK(grew2 && ok2,
                  "FREEZE+CONG+ADD in a NEW stroke: sees previous strokes' edits (grew to top+2, not stuck at the first press)");
            editor_cong_stroke_end(&ed);
            /* STROKE 3: SUB peels exactly the current top layer per column */
            ed.add_box->value[CP_COARSE] = 0.0f; ed.sub_box->value[CP_COARSE] = 1.0f;
            editor_poll_toolbar(&ed);
            editor_cong_stroke_begin(&ed);
            editor_apply_brush_at(&ed, 0.0f, 0.0f, 6.0f);
            bool ok3 = true, peeled = false;
            for (int32_t y = 0; y < wy && ok3; ++y)
                for (int32_t x = 0; x < wx && ok3; ++x) {
                    const size_t idx = (size_t)x * wy + y;
                    const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                    const float dx = (float)gx + 0.5f, dy = (float)gy + 0.5f;
                    const bool inside = sqrtf(dx * dx + dy * dy) <= 4.0f;
                    const int32_t t = editor_col_top(&ed.world, gx, gy);
                    if (top0[idx] < 0) { if (inside && t >= 0) ok3 = false; }
                    else if (inside) {
                        if (t != top0[idx] + 1) ok3 = false;   /* top+2 peeled back to top+1 */
                        else peeled = true;
                    } else if (t != top0[idx]) ok3 = false;
                }
            CHECK(peeled && ok3,
                  "FREEZE+CONG+SUB: peeled exactly the top layer per column (top+2 -> top+1); empty/outside columns unchanged");
            editor_cong_stroke_end(&ed);
            free(top0);
        }

        /* restore the demo scene for the remaining checks */
        ed.cong_box->value[CP_COARSE] = 0.0f;
        ed.freeze_box->value[CP_COARSE] = 0.0f;
        ed.add_box->value[CP_COARSE] = 1.0f; ed.sub_box->value[CP_COARSE] = 0.0f;
        ed.shape_circle_box->value[CP_COARSE] = 1.0f; ed.shape_square_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed);
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored after the CONG test (%llu tris)",
              (unsigned long long)ed.tri_count);
    }

    /* TEX radio grid (group 4, texture widget rows 1..2, 2x8 caption-less
     * radios): TEX 2 on -> the brush stamps material/texture index 2 into the
     * field, and the extracted net carries it per quad (the quad's material
     * comes from the solid cell the brush claimed) — that is what makes the
     * renderer pick 2.png for those parts */
    {
        CHECK(ed.tex1_box && ed.tex2_box, "init.scm published the TEX 1/2 radios");
        CHECK(ed.tex1_box->value[CP_COARSE] > 0.5f && ed.tex2_box->value[CP_COARSE] < 0.5f,
              "TEX 1 is the default texture index (matches loom-brush-material)");
        /* the grid lives in the TEXTURE widget: 16 radios, 8 columns x 2 rows
         * from (ui-pad, ui-row 1); slots 1..2 clickable, 3..16 TRANSPARENT
         * placeholders */
        {
            const Node* xn = ed.texture_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const uint32_t chk = editor_s7_uid(&ed, "ui-check");
            const uint32_t mt = editor_s7_uid(&ed, "mt-texture");
            const uint32_t pt = editor_s7_uid(&ed, "pt-control");
            CHECK(xn && ed.tex1_box->parent == xn && ed.tex2_box->parent == xn,
                  "TEX radios live in the texture widget");
            CHECK(ed.tex1_box->bounds.l - xn->at[0].bounds.l == (int32_t)pad &&
                  ed.tex1_box->bounds.t - xn->at[0].bounds.t == (int32_t)(pad + 1 * pitch) &&
                  ed.tex2_box->bounds.l - ed.tex1_box->bounds.l == (int32_t)(chk + gap),
                  "TEX slots 1,2 on grid row 1, columns 0..1 (l-off=%d want %u, t-off=%d want %u, col pitch=%d want %u)",
                  ed.tex1_box->bounds.l - xn->at[0].bounds.l, pad,
                  ed.tex1_box->bounds.t - xn->at[0].bounds.t, pad + 1 * pitch,
                  ed.tex2_box->bounds.l - ed.tex1_box->bounds.l, chk + gap);
            bool all16 = true, placeholders_ok = true;
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t uid = (mt << 24) | (pt << 8) | (6 + i);
                Entity* e = field_find_entity_by_id(ed.field, uid);
                if (!e) { all16 = false; break; }
                const bool want_transp = i >= 6;   /* slots 1..6 live, 7..16 placeholders */
                if (!(e->flags & RADIO) || ((e->flags & TRANSPARENT) != 0) != want_transp)
                    placeholders_ok = false;
                if (i == 8 && xn)
                    CHECK(e->bounds.t - xn->at[0].bounds.t == (int32_t)(pad + 2 * pitch),
                          "grid row 2 starts at ui-row 2 (slot 9 t-off=%d want %u)",
                          (int)(e->bounds.t - xn->at[0].bounds.t), pad + 2 * pitch);
            }
            CHECK(all16, "all 16 TEX grid radios exist (pt-control 6..21)");
            CHECK(placeholders_ok,
                  "slots 1..6 are live radios, slots 7..16 are RADIO|TRANSPARENT placeholders (not clickable)");
            CHECK(ed.tex_box[3] && ed.tex_box[4] && ed.tex_box[5] && ed.tex_box[6],
                  "init.scm published the TEX 3..6 radios");
        }
        ed.tex1_box->value[CP_COARSE] = 0.0f;
        ed.tex2_box->value[CP_COARSE] = 1.0f;
        editor_poll_texture(&ed);
        CHECK(ed.brush_material == 2, "TEX 2 radio sets brush_material = 2");
        /* a mid-grid slot: TEX 5 -> brush_material 5 */
        ed.tex2_box->value[CP_COARSE] = 0.0f;
        ed.tex_box[5]->value[CP_COARSE] = 1.0f;
        editor_poll_texture(&ed);
        CHECK(ed.brush_material == 5, "TEX 5 radio sets brush_material = 5");
        ed.tex_box[5]->value[CP_COARSE] = 0.0f;
        ed.tex2_box->value[CP_COARSE] = 1.0f;
        editor_poll_texture(&ed);
        CHECK(ed.brush_material == 2, "back to TEX 2");
        /* clear, stamp a ground-plane blob with TEX 2, and verify the field
         * cells AND the extracted mesh vertices carry material 2 */
        sfield_clear(&ed.world);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        ed.brush_op = SFIELD_UNION;
        ed.brush_radius = 3.0f;
        editor_brush_press(&ed, (int)(ed.field->width / 2), (int)(ed.field->height / 2));
        editor_remesh_dirty(&ed);
        bool cell2 = false;
        for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z && !cell2; ++z)
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y && !cell2; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x && !cell2; ++x)
                    if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f &&
                        sfield_get_mat(&ed.world, x, y, z) == 2)
                        cell2 = true;
        CHECK(cell2, "TEX 2 stamp wrote material id 2 into the solid cells");
        bool vert2 = false;
        for (uint32_t i = 0; i < ed.world.chunk_count && !vert2; ++i)
            for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi)
                if (ed.meshes[i].v[vi].mat == 2) { vert2 = true; break; }
        CHECK(vert2, "extracted net parts made from 2 carry material id 2 (renderer picks 2.png)");
        /* restore the demo scene for the remaining checks */
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.tex1_box->value[CP_COARSE] = 1.0f;
        ed.tex2_box->value[CP_COARSE] = 0.0f;
        editor_poll_texture(&ed);
        CHECK(ed.brush_material == 1, "TEX 1 radio sets brush_material = 1");
    }

    /* FILL button (texture widget, droplet sprite, right end of row 0): one
     * click stamps a 1-cell layer of the SELECTED texture index above the
     * existing terrain — exactly one new solid cell above each column's
     * topmost solid cell; existing cells keep their material, empty columns
     * stay empty, and every click is its own press/release, so a second
     * click stacks a second layer */
    {
        CHECK(ed.fill_btn && ed.fill_btn->type == ST_SPRITE_BUTTON &&
              ed.fill_btn->parent == ed.texture_node,
              "FILL button exists: ST_SPRITE_BUTTON in the texture widget");
        {
            const Node* xn = ed.texture_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const uint32_t chk = editor_s7_uid(&ed, "ui-check");
            /* right after the 2x8 TEX grid, square side = grid height */
            const int32_t want_l = (int32_t)(pad + 8 * (chk + gap));
            const int32_t want_t = (int32_t)(pad + 1 * pitch);
            const int32_t want_side = (int32_t)(2 * chk + gap);
            CHECK(ed.fill_btn->bounds.l - xn->at[0].bounds.l == want_l &&
                  ed.fill_btn->bounds.t - xn->at[0].bounds.t == want_t &&
                  (int32_t)ed.fill_btn->width == want_side &&
                  (int32_t)ed.fill_btn->height == want_side,
                  "FILL button is a %d px square right after the TEX grid "
                  "(l-off=%d t-off=%d w=%d h=%d want l=%d t=%d side=%d)",
                  want_side,
                  ed.fill_btn->bounds.l - xn->at[0].bounds.l,
                  ed.fill_btn->bounds.t - xn->at[0].bounds.t,
                  ed.fill_btn->bounds.r - ed.fill_btn->bounds.l,
                  ed.fill_btn->bounds.b - ed.fill_btn->bounds.t,
                  want_l, want_t, want_side);
            /* and it does not overlap any TEX grid radio */
            bool overlap = false;
            for (int i = 0; i < 16 && !overlap; ++i) {
                const uint32_t mt = editor_s7_uid(&ed, "mt-texture");
                const uint32_t pt = editor_s7_uid(&ed, "pt-control");
                Entity* e = field_find_entity_by_id(ed.field, (mt << 24) | (pt << 8) | (6 + i));
                if (!e) continue;
                if (ed.fill_btn->bounds.l < e->bounds.r && e->bounds.l < ed.fill_btn->bounds.r &&
                    ed.fill_btn->bounds.t < e->bounds.b && e->bounds.t < ed.fill_btn->bounds.b)
                    overlap = true;
            }
            CHECK(!overlap, "FILL button does not overlap the TEX grid radios");
        }
        CHECK(((SpriteButton*)ed.fill_btn->extension)->sprite != nullptr,
              "FILL button has its droplet sprite attached");

        /* known terrain: clear, stamp one blob with the brush */
        sfield_clear(&ed.world);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        ed.brush_op = SFIELD_UNION;
        ed.brush_radius = 4.0f;
        editor_brush_press(&ed, (int)(ed.field->width / 2), (int)(ed.field->height / 2));
        /* select TEX 2 so the fill layer is distinguishable from the blob */
        ed.tex1_box->value[CP_COARSE] = 0.0f;
        ed.tex2_box->value[CP_COARSE] = 1.0f;
        editor_poll_texture(&ed);
        CHECK(ed.brush_material == 2, "TEX 2 selected for the fill layer");

        /* snapshot every column's topmost solid cell + its material */
        const int32_t wx = ed.world.bmax.x - ed.world.bmin.x;
        const int32_t wy = ed.world.bmax.y - ed.world.bmin.y;
        int32_t* top_before = (int32_t*)malloc((size_t)wx * wy * sizeof(int32_t));
        uint8_t* topmat_before = (uint8_t*)malloc((size_t)wx * wy);
        for (int32_t y = 0; y < wy; ++y)
            for (int32_t x = 0; x < wx; ++x) {
                const size_t idx = (size_t)x * wy + y;
                top_before[idx] = -1;
                for (int32_t z = ed.world.bmax.z - 1; z >= ed.world.bmin.z; --z)
                    if (sfield_get_sdf(&ed.world, ed.world.bmin.x + x, ed.world.bmin.y + y, z) < 0.0f) {
                        top_before[idx] = z;
                        topmat_before[idx] = sfield_get_mat(&ed.world, ed.world.bmin.x + x, ed.world.bmin.y + y, z);
                        break;
                    }
            }
        const uint64_t rev0 = ed.world.revision;

        /* click FILL through the hit test (press + poll + release, like the
         * frame loop — the momentary fires on the rising edge at press) */
        const int fx = (ed.fill_btn->bounds.l + ed.fill_btn->bounds.r) / 2;
        const int fy = (ed.fill_btn->bounds.t + ed.fill_btn->bounds.b) / 2;
        editor_press(&ed, fx, fy, LMB, 0);
        editor_poll_texture(&ed);
        editor_release(&ed, fx, fy, LMB);
        editor_poll_texture(&ed);

        bool ok_layer = true, ok_mat = true, ok_old = true, ok_empty = true, ok_above = true;
        uint32_t filled = 0;
        for (int32_t y = 0; y < wy && ok_layer; ++y)
            for (int32_t x = 0; x < wx && ok_layer; ++x) {
                const size_t idx = (size_t)x * wy + y;
                const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                int32_t top_now = -1;
                for (int32_t z = ed.world.bmax.z - 1; z >= ed.world.bmin.z; --z)
                    if (sfield_get_sdf(&ed.world, gx, gy, z) < 0.0f) { top_now = z; break; }
                if (top_before[idx] < 0) {
                    if (top_now >= 0) ok_empty = false;   /* empty column got filled */
                    continue;
                }
                ++filled;
                if (top_now != top_before[idx] + 1) { ok_layer = false; break; }
                if (sfield_get_mat(&ed.world, gx, gy, top_now) != 2) ok_mat = false;
                if (sfield_get_mat(&ed.world, gx, gy, top_before[idx]) != topmat_before[idx])
                    ok_old = false;
                if (top_now + 1 < ed.world.bmax.z &&
                    sfield_get_sdf(&ed.world, gx, gy, top_now + 1) < 0.0f)
                    ok_above = false;
            }
        CHECK(filled > 0, "FILL covered %u terrain columns", filled);
        CHECK(ok_layer, "each terrain column grew by exactly one solid cell (top+1)");
        CHECK(ok_mat, "the new layer cells carry the selected texture index (mat 2)");
        CHECK(ok_old, "the pre-existing top cells kept their material");
        CHECK(ok_empty, "empty columns were not filled");
        CHECK(ok_above, "nothing solid above the new layer");
        CHECK(ed.world.revision > rev0, "FILL bumped the volume revision (%llu -> %llu)",
              (unsigned long long)rev0, (unsigned long long)ed.world.revision);
        bool any_dirty = false;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
            if (ed.world.chunks[i].dirty) { any_dirty = true; break; }
        CHECK(any_dirty, "FILL marked chunks dirty for remesh");
        editor_remesh_dirty(&ed);
        bool vert2 = false;
        for (uint32_t i = 0; i < ed.world.chunk_count && !vert2; ++i)
            for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi)
                if (ed.meshes[i].v[vi].mat == 2) { vert2 = true; break; }
        CHECK(vert2, "extracted net carries the fill layer with material 2 (renders with 2.png)");
        /* second FILL click: every click is its own press/release, so the
         * second layer STACKS (tops go to top_before+2) */
        editor_press(&ed, fx, fy, LMB, 0);
        editor_poll_texture(&ed);
        editor_release(&ed, fx, fy, LMB);
        editor_poll_texture(&ed);
        bool stacked = true, stacked_any = false;
        for (int32_t y = 0; y < wy && stacked; ++y)
            for (int32_t x = 0; x < wx && stacked; ++x) {
                const size_t idx = (size_t)x * wy + y;
                if (top_before[idx] < 0) continue;
                const int32_t gx = ed.world.bmin.x + x, gy = ed.world.bmin.y + y;
                int32_t top_now = -1;
                for (int32_t z = ed.world.bmax.z - 1; z >= ed.world.bmin.z; --z)
                    if (sfield_get_sdf(&ed.world, gx, gy, z) < 0.0f) { top_now = z; break; }
                if (top_now != top_before[idx] + 2) stacked = false;   /* stacked a 2nd layer */
                else stacked_any = true;
            }
        CHECK(stacked && stacked_any, "FILL twice: each click is its own stroke, so a second layer stacks (top+2)");
        free(top_before);
        free(topmat_before);
        /* restore the demo scene for the remaining checks */
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored after the FILL test (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.tex1_box->value[CP_COARSE] = 1.0f;
        ed.tex2_box->value[CP_COARSE] = 0.0f;
        editor_poll_texture(&ed);
    }

    /* radio group 2 (MESH): DCON checkbox on -> the extractor switches and
     * every chunk is marked dirty for a full remesh */
    {
        const int ext0 = ed.extractor;
        ed.snets_box->value[CP_COARSE] = 0.0f;
        ed.dcon_box->value[CP_COARSE] = 1.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ed.extractor == EXT_DCON, "toolbar MESH radio switches to DCON");
        uint32_t dirty = 0;
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) dirty += ed.world.chunks[i].dirty;
        CHECK(dirty == ed.world.chunk_count, "extractor switch dirties all chunks (%u/%u)",
              dirty, ed.world.chunk_count);
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "dcon remesh via radio (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.snets_box->value[CP_COARSE] = 1.0f;
        ed.dcon_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ed.extractor == ext0, "and back to the previous extractor (%d)", ext0);
        editor_remesh_dirty(&ed);
    }

    /* TEXTURE toggle: a plain checkbox (not a radio) — each change flips the
     * mesh albedo-texture state (the GPU path loads assets/1.png + 2.png,
     * one per texture slot) */
    {
        CHECK(ed.texture_box != nullptr, "init.scm published the texture checkbox");
        ed.texture_box->value[CP_COARSE] = 1.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ed.textured, "TEXTURE checkbox ON enables the mesh texture");
        CHECK(ed.tex_px[1] && ed.tex_w[1] == 1024 && ed.tex_h[1] == 1024 &&
              ed.tex_px[2] && ed.tex_w[2] == 1024 && ed.tex_h[2] == 1024,
              "1.png and 2.png decoded once into editor-owned per-slot pixels (1024x1024 RGBA8)");
        {
            bool all6 = true;
            for (int n = 1; n <= EDITOR_TEX_MAX; ++n)
                if (!ed.tex_px[n] || ed.tex_w[n] != 1024 || ed.tex_h[n] != 1024) all6 = false;
            CHECK(all6, "assets/1.png..%d.png all decoded into per-slot pixels (1024x1024 RGBA8)",
                  EDITOR_TEX_MAX);
        }
        /* software path proof: one synthetic on-screen triangle, rasterized
         * with the texture off vs on — every covered pixel must change */
        {
            ViewTrig vt;
            field_viewport_trig(ed.viewport, &vt);
            vt.oy += 630.0f;   /* headless default cam puts the scene above the frame */
            EditorCam cam;
            editor_cam_from_trig(&cam, &vt, w, h);
            SNVertex v[3] = {
                { -30.0f, -30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1 },
                {  30.0f, -30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1 },
                {   0.0f,  30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1 },
            };
            float sx[3], sy[3], t[3];
            for (int k = 0; k < 3; ++k)
                editor_cam_project(&cam, v[k].px, v[k].py, v[k].pz, &sx[k], &sy[k], &t[k]);
            (void)((sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0])); /* winding-agnostic now */
            SNMesh m = { .v = v, .vert_count = 3, .tri_count = 1 };
            const SNMesh* mm[1] = { &m };
            Frame fa, fb;
            field_frame_init(&fa, w, h);
            field_frame_init(&fb, w, h);
            float* zb = malloc((size_t)w * h * sizeof(float));
            SwTex st;
            memset(&st, 0, sizeof st);
            for (int n = 1; n <= EDITOR_TEX_MAX; ++n) {
                st.px[n] = ed.tex_px[n];
                st.w[n] = ed.tex_w[n];
                st.h[n] = ed.tex_h[n];
            }
            st.inv_w = st.inv_h = 0.05f;
            st.mode = 0;
            meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_sw_palette,
                          nullptr, 0, mm, 1, &fa, nullptr, zb, nullptr);
            meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_sw_palette,
                          nullptr, 0, mm, 1, &fb, nullptr, zb, &st);
            uint64_t mpx = 0, diff = 0;
            for (uint32_t i = 0; i < w * h; ++i) {
                if (fa.data[i]) ++mpx;
                if (fa.data[i] != fb.data[i]) ++diff;
            }
            CHECK(mpx > 1000, "sw raster draws the synthetic triangle (%llu px)",
                  (unsigned long long)mpx);
            CHECK(diff == mpx, "sw raster: texture recolors every mesh pixel (%llu of %llu differ)",
                  (unsigned long long)diff, (unsigned long long)mpx);
            /* per-slot proof: the SAME triangle with mat 1 vs mat 2 must sample
             * different texture slots. Synthetic 2x2 solid slots (slot 1 red,
             * slot 2 blue) + a white palette isolate the texture contribution:
             * every covered pixel of the mat-1 frame differs from the mat-2 one */
            {
                static const uint8_t red[16]  = { 255,0,0,255, 255,0,0,255, 255,0,0,255, 255,0,0,255 };
                static const uint8_t blue[16] = { 0,0,255,255, 0,0,255,255, 0,0,255,255, 0,0,255,255 };
                SwTex s2;
                memset(&s2, 0, sizeof s2);
                s2.px[1] = red;  s2.w[1] = s2.h[1] = 2;
                s2.px[2] = blue; s2.w[2] = s2.h[2] = 2;
                s2.inv_w = s2.inv_h = 0.05f;
                s2.mode = 0;
                SNVertex v1[3], v2[3];
                memcpy(v1, v, sizeof v); memcpy(v2, v, sizeof v);
                v1[0].mat = v1[1].mat = v1[2].mat = 1;
                v2[0].mat = v2[1].mat = v2[2].mat = 2;
                SNMesh m1 = { .v = v1, .vert_count = 3, .tri_count = 1 };
                SNMesh m2 = { .v = v2, .vert_count = 3, .tri_count = 1 };
                const SNMesh* mm1[1] = { &m1 };
                const SNMesh* mm2[1] = { &m2 };
                Frame f1, f2;
                field_frame_init(&f1, w, h);
                field_frame_init(&f2, w, h);
                meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_white_palette,
                              nullptr, 0, mm1, 1, &f1, nullptr, zb, &s2);
                meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_white_palette,
                              nullptr, 0, mm2, 1, &f2, nullptr, zb, &s2);
                uint64_t cov = 0, sdiff = 0, redish = 0;
                for (uint32_t i = 0; i < w * h; ++i) {
                    if (!f1.data[i]) continue;
                    ++cov;
                    if (f1.data[i] != f2.data[i]) ++sdiff;
                    const uint32_t r = (f1.data[i] >> 24) & 0xFF, b = (f1.data[i] >> 8) & 0xFF;
                    if (r > b) ++redish;   /* mat 1 frame is red-dominant */
                }
                CHECK(cov > 1000, "sw per-slot raster covers the triangle (%llu px)",
                      (unsigned long long)cov);
                CHECK(sdiff == cov, "sw raster: mat 1 samples slot 1, mat 2 slot 2 (%llu of %llu px differ)",
                      (unsigned long long)sdiff, (unsigned long long)cov);
                CHECK(redish == cov, "mat-1 pixels are red (slot 1 = red texel), not blue (%llu of %llu)",
                      (unsigned long long)redish, (unsigned long long)cov);
                field_frame_flush(&f1);
                field_frame_flush(&f2);
            }
            free(zb);
            field_frame_flush(&fa);
            field_frame_flush(&fb);
        }
        ed.texture_box->value[CP_COARSE] = 0.0f;
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(!ed.textured, "TEXTURE checkbox OFF disables it again (pixels stay cached)");
    }

    /* texture mapping radio (group 3): PLANAR default; TRIPLANAR switches
     * ed->tex_mode and propagates to both render paths (GPU ubo tex.w,
     * software SwTex.mode) */
    {
        CHECK(ed.tex_planar_box && ed.tex_tri_box,
              "init.scm published the mapping radios");
        const Node* xn = ed.texture_node;
        const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
        const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
        CHECK(xn && ed.tex_planar_box->bounds.t - xn->at[0].bounds.t == (int32_t)(pad + 3 * pitch) &&
              ed.tex_tri_box->bounds.t - ed.tex_planar_box->bounds.t == (int32_t)pitch,
              "mapping radios on rows 3..4 of the texture widget (below the TEX grid)");
        CHECK(ed.tex_planar_box->value[CP_COARSE] > 0.5f && ed.tex_tri_box->value[CP_COARSE] < 0.5f,
              "PLANAR is the default mapping");
        editor_poll_texture(&ed);
        CHECK(ed.tex_mode == 0, "poll keeps planar mode (0)");
        ed.texture_box->value[CP_COARSE] = 1.0f;
        ed.tex_tri_box->value[CP_COARSE] = 1.0f;
        ed.tex_planar_box->value[CP_COARSE] = 0.0f;
        editor_poll_texture(&ed);
        CHECK(ed.tex_mode == 1 && ed.mesh_gpu.tex_mode == 1,
              "TRIPLANAR radio sets mode 1 on the GPU path too");
        const SwTex st = editor_sw_tex(&ed);
        CHECK(st.px && st.mode == 1 && st.inv_z > 0.0f,
              "software SwTex carries the mode + z scale (mode=%d inv_z=%.3f)", st.mode, st.inv_z);
        ed.tex_planar_box->value[CP_COARSE] = 1.0f;
        ed.tex_tri_box->value[CP_COARSE] = 0.0f;
        editor_poll_texture(&ed);
        CHECK(ed.tex_mode == 0, "back to PLANAR (0)");
        ed.texture_box->value[CP_COARSE] = 0.0f;
        editor_poll_texture(&ed);
    }

    /* BLEND controls (texture widget rows 5..6): the toggle switches the
     * smooth 1/2 texture border on/off (full remesh, the weight is baked
     * into the vertices at extraction); the slider sets the blend radius in
     * cells. Extraction proof: a mat-1 blob painted half mat-2 yields
     * fractional vertex tw at the border when BLEND is on, and only binary
     * tw when off */
    {
        CHECK(ed.blend_box && ed.blend_slider, "init.scm published the BLEND toggle + slider");
        const Node* xn = ed.texture_node;
        const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
        const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
        CHECK(xn && ed.blend_box->bounds.t - xn->at[0].bounds.t == (int32_t)(pad + 5 * pitch) &&
              ed.blend_slider->bounds.t - ed.blend_box->bounds.t == (int32_t)pitch,
              "BLEND toggle on row 5, BLEND slider on row 6 of the texture widget");
        CHECK(ed.blend_box->value[CP_COARSE] < 0.5f && !ed.tex_blend_on,
              "BLEND is off by default");

        /* build a two-material scene: mat-1 blob, half of it painted mat 2 */
        sfield_clear(&ed.world);
        sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 7.0f, 1, SFIELD_UNION);
        sfield_brush_sphere(&ed.world, (SFCoord){ 5, 0, 6 }, 6.0f, 2, SFIELD_PAINT);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 0, "two-material scene extracted (%llu tris)",
              (unsigned long long)ed.tri_count);

        /* BLEND off: the weight is unused — extraction bakes tw = 0 (hard
         * border; radius 0 in the scratch) */
        ed.blend_box->value[CP_COARSE] = 0.0f;
        editor_set_slider(ed.blend_slider, 2.0f);
        editor_poll_texture(&ed);
        CHECK(!ed.tex_blend_on && fabsf(ed.tex_blend_r - 2.0f) < 1e-4f,
              "BLEND off + width 2 polled (on=%d r=%.2f)", (int)ed.tex_blend_on, ed.tex_blend_r);
        /* mesh-baked slider rule (AGENTS.md #22): mid-drag no remesh, on
         * release the full remesh queues */
        {
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = false;
            ed.field->pressed = ed.blend_slider;              /* grip held */
            editor_set_slider(ed.blend_slider, 0.5f);
            editor_poll_texture(&ed);
            bool any_dirty = false;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) any_dirty |= ed.world.chunks[i].dirty;
            CHECK(fabsf(ed.tex_blend_r - 0.5f) < 1e-4f && !any_dirty,
                  "BLEND width mid-drag: live 0.5, no remesh while the grip is held");
            ed.field->pressed = nullptr;                    /* grip released */
            editor_poll_texture(&ed);
            bool all_dirty = ed.world.chunk_count > 0;
            for (uint32_t i = 0; i < ed.world.chunk_count && all_dirty; ++i)
                all_dirty = ed.world.chunks[i].dirty;
            CHECK(all_dirty && fabsf(ed.tex_blend_r - 0.5f) < 1e-4f,
                  "BLEND width on release: full remesh queued");
            editor_set_slider(ed.blend_slider, 2.0f);         /* restore, at rest */
            editor_poll_texture(&ed);
            CHECK(fabsf(ed.tex_blend_r - 2.0f) < 1e-4f, "BLEND width restored to 2.0");
        }
        editor_remesh_dirty(&ed);
        CHECK(fabsf(ed.snctx.tex_blend - 0.0f) < 1e-6f,
              "blend off pushes radius 0 into the extraction scratch (%.2f)", ed.snctx.tex_blend);
        {
            bool zero = true;
            for (uint32_t i = 0; i < ed.world.chunk_count && zero; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi)
                    if (ed.meshes[i].v[vi].tw != 0.0f) { zero = false; break; }
            CHECK(zero, "BLEND off: every vertex tw is 0 (hard border)");
        }

        /* BLEND on, width 2: toggling queues a full remesh; after it, border
         * vertices carry fractional tw */
        ed.blend_box->value[CP_COARSE] = 1.0f;
        editor_poll_texture(&ed);
        CHECK(ed.tex_blend_on && ed.mesh_gpu.tex_blend_on == 1,
              "BLEND toggle ON sets the flag on the editor and the GPU path");
        {
            uint32_t dirty = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) dirty += ed.world.chunks[i].dirty;
            CHECK(dirty == ed.world.chunk_count,
                  "BLEND toggle marks every chunk dirty (%u/%u)", dirty, ed.world.chunk_count);
        }
        editor_remesh_dirty(&ed);
        CHECK(fabsf(ed.snctx.tex_blend - 2.0f) < 1e-6f && fabsf(ed.dconctx.tex_blend - 2.0f) < 1e-6f,
              "blend width 2 pushed into both extractors' scratch (sn=%.2f dc=%.2f)",
              ed.snctx.tex_blend, ed.dconctx.tex_blend);
        {
            bool bad = false, saw0 = false;
            uint64_t mid = 0;
            bool m1n2 = false, m2n1 = false;   /* mat/nmat pairing across the 1/2 border */
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi) {
                    const SNVertex* sv = &ed.meshes[i].v[vi];
                    const float tw = sv->tw;
                    if (tw < 0.0f || tw > 1.0f) { bad = true; break; }
                    if (tw <= 0.0f) saw0 = true;
                    else ++mid;   /* fractional = border vertex */
                    if (sv->mat == 1 && sv->nmat == 2 && tw > 0.0f && tw < 1.0f) m1n2 = true;
                    if (sv->mat == 2 && sv->nmat == 1 && tw > 0.0f && tw < 1.0f) m2n1 = true;
                }
            CHECK(!bad, "BLEND on: all vertex tw within [0,1]");
            CHECK(saw0, "BLEND on: pure-own vertices exist (tw=0)");
            CHECK(mid > 0, "BLEND on: %llu border vertices carry a fractional tw (smooth border)",
                  (unsigned long long)mid);
            CHECK(m1n2 && m2n1,
                  "BLEND on: border vertices pair mat 1<->nmat 2 and mat 2<->nmat 1 (both directions blend)");
        }

        /* any-pair proof: a mat-3 blob half painted mat 4 must yield
         * fractional tw with nmat 4 on mat-3 vertices and vice versa —
         * with the old slot-2-only weight these transitions did not blend */
        {
            sfield_clear(&ed.world);
            sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 7.0f, 3, SFIELD_UNION);
            sfield_brush_sphere(&ed.world, (SFCoord){ 5, 0, 6 }, 6.0f, 4, SFIELD_PAINT);
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
            editor_remesh_dirty(&ed);
            bool m3n4 = false, m4n3 = false;
            uint64_t mid = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi) {
                    const SNVertex* sv = &ed.meshes[i].v[vi];
                    if (sv->tw > 0.0f && sv->tw < 1.0f) {
                        ++mid;
                        if (sv->mat == 3 && sv->nmat == 4) m3n4 = true;
                        if (sv->mat == 4 && sv->nmat == 3) m4n3 = true;
                    }
                }
            CHECK(mid > 0 && m3n4 && m4n3,
                  "BLEND on: mat 3<->4 border blends too (%llu fractional verts, 3->4=%d 4->3=%d)",
                  (unsigned long long)mid, (int)m3n4, (int)m4n3);
            /* restore the two-material scene for the sw-raster proof below */
            sfield_clear(&ed.world);
            sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 7.0f, 1, SFIELD_UNION);
            sfield_brush_sphere(&ed.world, (SFCoord){ 5, 0, 6 }, 6.0f, 2, SFIELD_PAINT);
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
            editor_remesh_dirty(&ed);
        }

        /* BLEND purity: a SINGLE-material scene must yield nmat==mat and tw==0
         * on EVERY vertex — no blending when no second material is present */
        {
            sfield_clear(&ed.world);
            sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 7.0f, 3, SFIELD_UNION);
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
            editor_remesh_dirty(&ed);
            bool pure = true;
            uint64_t nonpure = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi) {
                    const SNVertex* sv = &ed.meshes[i].v[vi];
                    if (sv->nmat != sv->mat || sv->tw != 0.0f) { pure = false; ++nonpure; }
                }
            CHECK(pure, "BLEND on, single-material scene: every vertex nmat==mat, tw==0 (%llu non-pure)",
                  (unsigned long long)nonpure);
            /* buried different material (a mat-4 core inside the mat-3 blob,
             * like the terrain under a 1-cell FILL layer) must NOT bleed into
             * the blend weight: surface vertices stay pure */
            sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 3.0f, 4, SFIELD_UNION);
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
            editor_remesh_dirty(&ed);
            pure = true;
            nonpure = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi) {
                    const SNVertex* sv = &ed.meshes[i].v[vi];
                    if (sv->nmat != sv->mat || sv->tw != 0.0f) { pure = false; ++nonpure; }
                }
            CHECK(pure, "BLEND on: a BURIED mat-4 core does not bleed into surface blend weights (%llu non-pure)",
                  (unsigned long long)nonpure);
            /* restore the two-material scene for the border-locality check */
            sfield_clear(&ed.world);
            sfield_brush_sphere(&ed.world, (SFCoord){ 0, 0, 6 }, 7.0f, 1, SFIELD_UNION);
            sfield_brush_sphere(&ed.world, (SFCoord){ 5, 0, 6 }, 6.0f, 2, SFIELD_PAINT);
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
            editor_remesh_dirty(&ed);
        }

        /* BLEND locality: every fractional-tw vertex must sit within
         * ceil(radius)+1 cells of a solid cell whose material differs from the
         * vertex's own — the blend band must hug the material border, not
         * cover pure regions */
        {
            const int32_t R = (int32_t)ceilf(ed.snctx.tex_blend) + 1;
            uint64_t tot = 0, mid = 0, far_cnt = 0;   /* near/far: reserved macros on Windows (minwindef.h) */
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                for (uint32_t vi = 0; vi < ed.meshes[i].vert_count; ++vi) {
                    const SNVertex* sv = &ed.meshes[i].v[vi];
                    ++tot;
                    if (!(sv->tw > 0.0f && sv->tw < 1.0f)) continue;
                    ++mid;
                    const int32_t cx = (int32_t)floorf(sv->px), cy = (int32_t)floorf(sv->py),
                                  cz = (int32_t)floorf(sv->pz);
                    bool near_border = false;
                    for (int32_t z = cz - R; z <= cz + R && !near_border; ++z)
                        for (int32_t y = cy - R; y <= cy + R && !near_border; ++y)
                            for (int32_t x = cx - R; x <= cx + R && !near_border; ++x)
                                if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f &&
                                    sfield_get_mat(&ed.world, x, y, z) != sv->mat)
                                    near_border = true;
                    if (!near_border) ++far_cnt;
                }
            CHECK(mid > 0 && far_cnt == 0,
                  "BLEND on: %llu of %llu vertices fractional, ALL within %d cells of a material border (%llu far)",
                  (unsigned long long)mid, (unsigned long long)tot, R, (unsigned long long)far_cnt);
        }

        /* software raster proof: one triangle with tw=0.5 over red/blue
         * slots must come out mixed (both r and b > 0), tw=0 pure red */
        {
            static const uint8_t red[16]  = { 255,0,0,255, 255,0,0,255, 255,0,0,255, 255,0,0,255 };
            static const uint8_t blue[16] = { 0,0,255,255, 0,0,255,255, 0,0,255,255, 0,0,255,255 };
            ViewTrig vt;
            field_viewport_trig(ed.viewport, &vt);
            vt.oy += 630.0f;
            EditorCam cam;
            editor_cam_from_trig(&cam, &vt, w, h);
            SNVertex v[3] = {
                { -30.0f, -30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1, 2, 0.5f, 0 },
                {  30.0f, -30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1, 2, 0.5f, 0 },
                {   0.0f,  30.0f, 10.0f,  0.0f, 0.0f, 1.0f, 1, 2, 0.5f, 0 },
            };
            SNMesh m = { .v = v, .vert_count = 3, .tri_count = 1 };
            const SNMesh* mm[1] = { &m };
            SwTex s2;
            memset(&s2, 0, sizeof s2);
            s2.px[1] = red;  s2.w[1] = s2.h[1] = 2;
            s2.px[2] = blue; s2.w[2] = s2.h[2] = 2;
            s2.inv_w = s2.inv_h = 0.05f;
            s2.mode = 0;
            s2.blend = 1;
            Frame fb;
            field_frame_init(&fb, w, h);
            float* zb = malloc((size_t)w * h * sizeof(float));
            meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_white_palette,
                          nullptr, 0, mm, 1, &fb, nullptr, zb, &s2);
            uint64_t cov = 0, mixed = 0;
            for (uint32_t i = 0; i < w * h; ++i) {
                if (!fb.data[i]) continue;
                ++cov;
                const uint32_t r = (fb.data[i] >> 24) & 0xFF, b = (fb.data[i] >> 8) & 0xFF;
                if (r > 0 && b > 0) ++mixed;
            }
            CHECK(cov > 1000 && mixed == cov,
                  "sw raster: BLEND on, tw=0.5 mixes slot 1+2 (%llu of %llu px are red+blue)",
                  (unsigned long long)mixed, (unsigned long long)cov);
            s2.blend = 0;
            Frame fc;
            field_frame_init(&fc, w, h);
            meshsw_raster(&cam, &ed.light, ed.points, ed.point_count, editor_white_palette,
                          nullptr, 0, mm, 1, &fc, nullptr, zb, &s2);
            uint64_t pure = 0;
            for (uint32_t i = 0; i < w * h; ++i) {
                if (!fc.data[i]) continue;
                const uint32_t r = (fc.data[i] >> 24) & 0xFF, b = (fc.data[i] >> 8) & 0xFF;
                if (r > 0 && b == 0) ++pure;
            }
            CHECK(pure == cov,
                  "sw raster: BLEND off ignores tw, mat 1 stays pure slot 1 (%llu of %llu px)",
                  (unsigned long long)pure, (unsigned long long)cov);
            free(zb);
            field_frame_flush(&fb);
            field_frame_flush(&fc);
        }

        /* restore the demo scene for the remaining checks */
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "demo scene restored (%llu tris)",
              (unsigned long long)ed.tri_count);
        ed.blend_box->value[CP_COARSE] = 0.0f;
        editor_set_slider(ed.blend_slider, 1.0f);
        editor_poll_texture(&ed);
        CHECK(!ed.tex_blend_on && ed.mesh_gpu.tex_blend_on == 0 &&
              fabsf(ed.tex_blend_r - 1.0f) < 1e-4f,
              "BLEND back off, width back to the 1.0 default");
        editor_remesh_dirty(&ed);
    }

    /* panel-click semantics: an LMB on a panel's BARE FRAME (the ST_NODE
     * carrier — controls stamp their own SC stencil) must do NOTHING — no
     * control may fire from a panel click (the stencil leak that used to do
     * exactly that is fixed in field: every visible node owns its SC rect).
     * Controls fire only when clicked DIRECTLY on themselves. */
    {
        const Node* xn = ed.texture_node;
        const Node* tb = ed.toolbar_node;
        CHECK(xn && tb && ed.mesh_node && ed.texture_box && ed.norm_slider && ed.view_btn,
              "panels + controls exist for the click test");
        /* bare-frame point: 2 px inside the node's bottom-right corner (padding
         * below/right of every control) */
        const int px = xn->at[0].bounds.r - 2, py = xn->at[0].bounds.b - 2;
        const bool was = ed.textured;
        editor_press(&ed, px, py, LMB, 0);
        editor_release(&ed, px, py, LMB);
        editor_poll_texture(&ed);
        CHECK(ed.textured == was &&
              (ed.texture_box->value[CP_COARSE] > 0.5f) == was,
              "click on the texture widget's bare frame does NOTHING (texture stays %d, checkbox untouched)",
              (int)was);
        /* clicking the checkbox itself toggles exactly once */
        const int cx = (ed.texture_box->bounds.l + ed.texture_box->bounds.r) / 2;
        const int cy = (ed.texture_box->bounds.t + ed.texture_box->bounds.b) / 2;
        editor_press(&ed, cx, cy, LMB, 0);
        editor_release(&ed, cx, cy, LMB);
        editor_poll_texture(&ed);
        CHECK(ed.textured == !was, "clicking the TEXTURE checkbox directly toggles once");
        editor_press(&ed, cx, cy, LMB, 0);
        editor_release(&ed, cx, cy, LMB);
        editor_poll_texture(&ed);
        CHECK(ed.textured == was, "and back via the checkbox alone");

        auto ext = (Viewport*)ed.viewport->extension;
        const int vmode0 = ext->mode;
        /* bare-frame clicks on the brush and mesh panels: nothing happens */
        const int tx = tb->at[0].bounds.r - 2, ty = tb->at[0].bounds.b - 2;
        editor_press(&ed, tx, ty, LMB, 0);
        editor_release(&ed, tx, ty, LMB);
        CHECK(ext->mode == vmode0, "click on the brush widget's bare frame does nothing (%d)", ext->mode);
        const int mx = ed.mesh_node->at[0].bounds.r - 2, my = ed.mesh_node->at[0].bounds.b - 2;
        editor_press(&ed, mx, my, LMB, 0);
        editor_release(&ed, mx, my, LMB);
        CHECK(ext->mode == vmode0,
              "click on the mesh widget's bare frame does NOT trigger the view (%d)", ext->mode);
        /* clicking the VIEW button directly cycles once: the core's momentary
         * toggles ON at press and back OFF at release, so the rising edge is
         * polled between press and release (as the frame loop does) */
        const int vx = (ed.view_btn->bounds.l + ed.view_btn->bounds.r) / 2;
        const int vy = (ed.view_btn->bounds.t + ed.view_btn->bounds.b) / 2;
        editor_press(&ed, vx, vy, LMB, 0);
        editor_poll_mesh(&ed);
        CHECK(ext->mode == (vmode0 + 1) % VP_MODE_LIMIT,
              "clicking the VIEW button directly cycles the view once (%d -> %d)", vmode0, ext->mode);
        editor_release(&ed, vx, vy, LMB);
        editor_poll_mesh(&ed);
        CHECK(ext->mode == (vmode0 + 1) % VP_MODE_LIMIT,
              "VIEW release does not cycle again (%d)", ext->mode);
        editor_set_view_mode(&ed, vmode0);
    }

    /* panels are undraggable: no panel carrier carries MOVEABLE, and a press on
     * a panel's bare frame + mouse motion must NOT start a node drag.
     * field_hit_test_drag gates ST_NODE on MOVEABLE — without the gate the
     * carrier's drag handler moved the panel bounds mid-drag (the carrier then
     * painted at the new rect while the SN stamp still showed the old one:
     * duplicated panels, dirty view). */
    {
        const Node* panels[4] = { ed.stats_node, ed.toolbar_node, ed.mesh_node, ed.texture_node };
        for (int p = 0; p < 4; ++p) {
            Node* pn = (Node*)panels[p];
            CHECK(pn && pn->visible, "panel %d exists and is visible for the drag test", p);
            if (!pn || !pn->visible) continue;
            CHECK(!(pn->at[0].flags & MOVEABLE), "panel %d carrier is not MOVEABLE", p);
            const ltrb32u ob = pn->at[0].bounds;
            const int px = (int)ob.r - 2, py = (int)ob.b - 2;
            editor_press(&ed, px, py, LMB, 0);
            CHECK(ed.field->pressed == &pn->at[0] && !ed.field->drag,
                  "panel %d bare-frame press: carrier pressed, drag flag NOT set", p);
            for (int i = 1; i <= 8; ++i)
                editor_cursor_at(&ed, px + i * 16, py + i * 8);
            ltrb32u mb = pn->at[0].bounds;
            CHECK(!ed.field->drag &&
                  mb.l == ob.l && mb.t == ob.t && mb.r == ob.r && mb.b == ob.b,
                  "panel %d: dragging across the screen does not move it mid-drag "
                  "(l=%d t=%d r=%d b=%d want l=%d t=%d r=%d b=%d)",
                  p, (int)mb.l, (int)mb.t, (int)mb.r, (int)mb.b,
                  (int)ob.l, (int)ob.t, (int)ob.r, (int)ob.b);
            editor_release(&ed, px + 128, py + 64, LMB);
            mb = pn->at[0].bounds;
            CHECK(mb.l == ob.l && mb.t == ob.t && mb.r == ob.r && mb.b == ob.b,
                  "panel %d did not move after release (l=%d t=%d r=%d b=%d)",
                  p, (int)mb.l, (int)mb.t, (int)mb.r, (int)mb.b);
        }
    }

    /* stencil consistency: inside a visible panel's rect the SC stencil is
     * owned by that node — either 0 (carrier: bare frame / TRANSPARENT
     * captions) or the index of an entity whose bounds actually contain the
     * point. A leaked value from the node beneath (copy_at skips zeros, so
     * the node must clear its rect first) would resolve to a WRONG entity —
     * i.e. "clicking a panel triggers a control". Checked before AND after
     * the resize path (the windowed loop resizes at startup; the old manual
     * restamp there leaked the fullscreen viewport stamp through every
     * panel's bare frame). */
    {
        const Node* panels[4] = { ed.stats_node, ed.toolbar_node, ed.mesh_node, ed.texture_node };
        bool ok = true;
        for (int p = 0; p < 4 && ok; ++p) {
            const Node* pn = panels[p];
            CHECK(pn && pn->visible, "panel %d exists and is visible", p);
            if (!pn || !pn->visible) continue;
            const ltrb32u r = pn->at[0].bounds;
            for (int32_t y = r.t; y < r.b && ok; ++y)
                for (int32_t x = r.l; x < r.r && ok; ++x) {
                    const uint32_t sn = field_frame_get(ed.field->layer[SN], x, y);
                    const uint32_t sc = field_frame_get(ed.field->layer[SC], x, y);
                    if (sn != pn->index) { ok = false; break; }
                    if (sc == 0) continue;   /* carrier */
                    if (sc >= pn->entities) { ok = false; break; }
                    const Entity* e = &pn->at[sc];
                    /* stencil stamps are INCLUSIVE of r/b (field_draw_ltrb_f),
                     * so the entity legitimately owns its edge pixels too */
                    if (!(x >= e->bounds.l && x <= e->bounds.r &&
                          y >= e->bounds.t && y <= e->bounds.b)) {
                        ok = false;   /* leaked index */
                    }
                }
        }
        CHECK(ok, "all panels: SC stencil owned by the node at every pixel (startup)");

        /* simulate the windowed resize path (field_resize_field +
         * editor_stencils_after_resize — what editor_apply_pending_resize
         * runs; the windowed app gets a resize event at startup) and check
         * the stencils again: the panels must still own their rects */
        field_resize_field(ed.field, w, h);
        editor_stencils_after_resize(&ed);
        ok = true;
        for (int p = 0; p < 4 && ok; ++p) {
            const Node* pn = panels[p];
            if (!pn || !pn->visible) continue;
            const ltrb32u r = pn->at[0].bounds;
            for (int32_t y = r.t; y < r.b && ok; ++y)
                for (int32_t x = r.l; x < r.r && ok; ++x) {
                    const uint32_t sn = field_frame_get(ed.field->layer[SN], x, y);
                    const uint32_t sc = field_frame_get(ed.field->layer[SC], x, y);
                    if (sn != pn->index) { ok = false; break; }
                    if (sc == 0) continue;
                    if (sc >= pn->entities) { ok = false; break; }
                    const Entity* e = &pn->at[sc];
                    if (!(x >= e->bounds.l && x <= e->bounds.r &&
                          y >= e->bounds.t && y <= e->bounds.b))
                        ok = false;
                }
        }
        CHECK(ok, "all panels: SC stencil still owned after the resize path (no viewport-stamp leak)");
        /* post-resize end-to-end: a panel bare-frame click still resolves to
         * the panel carrier, not to a phantom control — and since panel
         * clicks are inert, the view must NOT change */
        {
            auto ext = (Viewport*)ed.viewport->extension;
            const int m0 = ext->mode;
            editor_press(&ed, ed.mesh_node->at[0].bounds.r - 2,
                         ed.mesh_node->at[0].bounds.b - 2, LMB, 0);
            editor_release(&ed, ed.mesh_node->at[0].bounds.r - 2,
                           ed.mesh_node->at[0].bounds.b - 2, LMB);
            CHECK(ext->mode == m0,
                  "post-resize: mesh widget bare-frame click does NOT trigger the view button (%d)",
                  ext->mode);
        }
    }

    /* hover consistency: moving the cursor across a panel must never hover an
     * entity whose bounds do NOT contain the cursor — a leaked SC value from
     * the node beneath (copy_at skips zeros) resolves to a wrong node-local
     * entity and would do exactly that, e.g. the mesh panel's bare frame
     * highlighting its VIEW button while the cursor is really over the brush
     * widget above it */
    {
        const Node* scan[2] = { ed.toolbar_node, ed.mesh_node };
        uint32_t leaks = 0;
        for (int p = 0; p < 2; ++p) {
            const Node* pn = scan[p];
            if (!pn || !pn->visible) continue;
            const ltrb32u r = pn->at[0].bounds;
            for (int32_t y = r.t; y < r.b; y += 2)
                for (int32_t x = r.l; x < r.r; x += 2) {
                    editor_cursor_at(&ed, x, y);
                    const uint32_t cn = ed.field->current[IP_NODE];
                    const uint32_t ce = ed.field->current[IP_ENTITY];
                    if (cn >= ed.field->nodes || ce >= ed.field->node[cn].entities) continue;
                    const Entity* e = &ed.field->node[cn].at[ce];
                    if (e->hovered && e->type != ST_NODE &&
                        !(x >= e->bounds.l && x <= e->bounds.r &&
                          y >= e->bounds.t && y <= e->bounds.b))
                        ++leaks;
                }
        }
        CHECK(leaks == 0, "hover scan over the brush/mesh panels: no leaked hover (%u leaks)", leaks);
        /* cursor parked on the brush widget's bare frame: the mesh widget's
         * VIEW button must NOT be hovered */
        editor_cursor_at(&ed, (ed.toolbar_node->at[0].bounds.l + ed.toolbar_node->at[0].bounds.r) / 2,
                             ed.toolbar_node->at[0].bounds.b - 2);
        CHECK(ed.view_btn && !ed.view_btn->hovered,
              "cursor on the brush widget does not hover the mesh widget's VIEW button");
    }

    /* sidebar strip: anchored to the left window border, 18 px wide, full
     * window height; its toggle checkbox shows/hides the toolbar node */
    {
        CHECK(ed.sidebar_node && ed.toolbar_node && ed.mesh_node && ed.texture_node && ed.stats_node &&
              ed.lights_node && ed.terragen_node &&
              ed.sidebar_tb && ed.sidebar_mesh && ed.sidebar_tex && ed.sidebar_stats && ed.sidebar_lights &&
              ed.sidebar_terr,
              "init.scm published the sidebar handles (incl. the lamp-2 + mountain toggles)");
        CHECK(ed.sidebar_node->anchors == (LEFT | TOP | BOTTOM),
              "sidebar anchored LEFT|TOP|BOTTOM (left border, full height)");
        const uint32_t sbw = editor_s7_uid(&ed, "sidebar-width");
        const Entity* sn = &ed.sidebar_node->at[0];
        CHECK(sn->bounds.r - sn->bounds.l == (int32_t)sbw, "sidebar is sidebar-width px wide (%d)",
              (int)(sn->bounds.r - sn->bounds.l));
        CHECK(sn->bounds.b - sn->bounds.t == (int32_t)h,
              "sidebar height == window height (%d)", (int)(sn->bounds.b - sn->bounds.t));
        const Entity* tbx = ed.sidebar_tb;
        const uint32_t sbx = editor_s7_uid(&ed, "sb-check-x");
        const uint32_t sbp = editor_s7_uid(&ed, "sb-pitch");
        /* all six toggles: brush / mesh / texture / stats / lights / terragen */
        const struct { Entity* box; Node* node; Entity* probe; const char* name; } tog[6] = {
            { ed.sidebar_tb,     ed.toolbar_node,  ed.add_box,     "brush"    },
            { ed.sidebar_mesh,   ed.mesh_node,     ed.save_btn,    "mesh"     },
            { ed.sidebar_tex,    ed.texture_node,  ed.texture_box, "texture"  },
            { ed.sidebar_stats,  ed.stats_node,    ed.fps_box,     "stats"    },
            { ed.sidebar_lights, ed.lights_node,   ed.lt_sunx,     "lights"   },
            { ed.sidebar_terr,   ed.terragen_node, ed.tg_gen,      "terragen" },
        };
        for (int i = 0; i < 6; ++i) {
            Entity* bx = tog[i].box;
            CHECK(bx && tog[i].node && tog[i].probe,
                  "toggle %d (%s) has its checkbox, panel node and probe control", i, tog[i].name);
            if (!bx || !tog[i].node || !tog[i].probe) continue;
            CHECK(bx->bounds.r - bx->bounds.l == (int32_t)sbw - 4 &&
                  bx->bounds.b - bx->bounds.t == (int32_t)sbw - 4,
                  "%s checkbox is a square, side = panel width - 4 (%dx%d)",
                  tog[i].name, (int)(bx->bounds.r - bx->bounds.l), (int)(bx->bounds.b - bx->bounds.t));
            CHECK(bx->bounds.l - sn->bounds.l == (int32_t)sbx &&
                  sn->bounds.r - bx->bounds.r == (int32_t)sbx,
                  "%s checkbox centered horizontally (x-off %d)", tog[i].name,
                  (int)(bx->bounds.l - sn->bounds.l));
            CHECK(bx->bounds.t - sn->bounds.t == (int32_t)(sbx + (uint32_t)i * sbp),
                  "%s checkbox on row %d (t-off %d want %d)", tog[i].name, i,
                  (int)(bx->bounds.t - sn->bounds.t), (int)(sbx + (uint32_t)i * sbp));
            const Sprite* tspr = ((const Checkbox*)bx->extension)->sprite;
            CHECK(tspr == &g_sidebar_spr[i] && tspr && tspr->nframes == 2 &&
                  tspr->width == sbw - 6 && tspr->height == sbw - 6,
                  "%s checkbox carries its own 2-frame icon sprite, 2 px smaller than the button (%ux%u)",
                  tog[i].name, tspr ? tspr->width : 0, tspr ? tspr->height : 0);
            /* hide/show round-trip: stencil falls through to the viewport,
             * then restores */
            CHECK(tog[i].node->visible, "%s panel starts visible", tog[i].name);
            const int32_t px = (tog[i].probe->bounds.l + tog[i].probe->bounds.r) / 2;
            const int32_t py = (tog[i].probe->bounds.t + tog[i].probe->bounds.b) / 2;
            const uint32_t sc0 = field_frame_get(ed.field->layer[SC], px, py);
            CHECK(field_frame_get(ed.field->layer[SN], px, py) == tog[i].node->index,
                  "%s panel stamped in the SN stencil while visible", tog[i].name);
            bx->value[CP_COARSE] = 0.0f;
            editor_poll_sidebar(&ed);
            CHECK(!tog[i].node->visible, "%s toggle hides the %s panel", tog[i].name, tog[i].name);
            CHECK(field_frame_get(ed.field->layer[SN], px, py) == ed.viewport_node->index,
                  "hidden %s panel falls through to the viewport in SN", tog[i].name);
            bx->value[CP_COARSE] = 1.0f;
            editor_poll_sidebar(&ed);
            CHECK(tog[i].node->visible, "and shows it again");
            CHECK(field_frame_get(ed.field->layer[SN], px, py) == tog[i].node->index &&
                  field_frame_get(ed.field->layer[SC], px, py) == sc0,
                  "%s panel SC/SN stencils restored on show", tog[i].name);
        }
        CHECK(ed.toolbar_node->visible && ed.mesh_node->visible &&
              ed.texture_node->visible && ed.stats_node->visible && ed.lights_node->visible &&
              ed.terragen_node->visible,
              "all six panels visible again after the toggle round-trips");
        CHECK(g_sidebar_spr_ok[4] && g_sidebar_spr_icon[4],
              "lamp-2.svg icon embedded + rasterized onto the lights toggle (no circle fallback)");
        CHECK(g_sidebar_spr_ok[5] && g_sidebar_spr_icon[5],
              "mountain.svg icon embedded + rasterized onto the terragen toggle (no circle fallback)");
        /* the sprite checkbox carries the 2-frame icon sprite, 2 px smaller
         * than the button (side = sbw-4) and drawn centred inside it */
        const Sprite* spr = ((const Checkbox*)ed.sidebar_tb->extension)->sprite;
        CHECK(spr && spr->nframes == 2 && spr->width == sbw - 6 && spr->height == sbw - 6,
              "sidebar icon sprite is 2 px smaller than the button: %ux%u (button %u)",
              spr ? spr->width : 0, spr ? spr->height : 0, sbw - 4);
        if (spr && spr->width == sbw - 6) {
            /* draw the ON frame and verify the 1 px centred inset in FG */
            field_draw_ltrb_f(ed.field->layer[FG], &tbx->bounds, 0x0);
            draw_entity[ST_SPRITE_CHECKBOX](ed.sidebar_tb);
            const int32_t inset = (int32_t)((sbw - 4) - spr->width) / 2;
            CHECK(field_frame_get(ed.field->layer[FG], tbx->bounds.l, tbx->bounds.t) == 0 &&
                  field_frame_get(ed.field->layer[FG],
                                  tbx->bounds.l + (uint32_t)inset, tbx->bounds.t + (uint32_t)inset) == (uint32_t)BORDER &&
                  field_frame_get(ed.field->layer[FG],
                                  tbx->bounds.l + (uint32_t)inset + 1, tbx->bounds.t + (uint32_t)inset + 1) == (uint32_t)BUTTONS,
                  "icon sprite drawn centred in the button (inset %d px, corner untouched)", inset);
        }
        if (spr && spr->nframes == 2) {
            /* ink = pixels that are neither widget bg nor border outline */
            uint64_t ink_off = 0, ink_on = 0, a_off = 0, a_on = 0, lum_off = 0, lum_on = 0;
            uint64_t rr = 0, gg = 0, bb = 0;   /* ON-frame ink rgb sums (tint check) */
            uint64_t r0 = 0, g0 = 0, b0 = 0;   /* OFF-frame ink rgb sums */
            int32_t mnx = 1 << 30, mny = 1 << 30, mxx = -1, mxy = -1;
            for (uint32_t y = 0; y < spr->height; ++y)
                for (uint32_t x = 0; x < spr->width; ++x) {
                    const uint32_t p0 = field_frame_get(&spr->data[0], x, y);
                    const uint32_t p1 = field_frame_get(&spr->data[1], x, y);
                    if (p0 && p0 != (uint32_t)BUTTONS && p0 != (uint32_t)BORDER) {
                        ++ink_off;
                        a_off += p0 & 0xFF;
                        lum_off += ((p0 >> 24) & 0xFF) + ((p0 >> 16) & 0xFF) + ((p0 >> 8) & 0xFF);
                        r0 += (p0 >> 24) & 0xFF;
                        g0 += (p0 >> 16) & 0xFF;
                        b0 += (p0 >> 8) & 0xFF;
                    }
                    if (p1 && p1 != (uint32_t)BUTTONS && p1 != (uint32_t)BORDER) {
                        ++ink_on;
                        a_on += p1 & 0xFF;
                        lum_on += ((p1 >> 24) & 0xFF) + ((p1 >> 16) & 0xFF) + ((p1 >> 8) & 0xFF);
                        rr += (p1 >> 24) & 0xFF;
                        gg += (p1 >> 16) & 0xFF;
                        bb += (p1 >> 8) & 0xFF;
                        if ((int32_t)x < mnx) mnx = (int32_t)x;
                        if ((int32_t)x > mxx) mxx = (int32_t)x;
                        if ((int32_t)y < mny) mny = (int32_t)y;
                        if ((int32_t)y > mxy) mxy = (int32_t)y;
                    }
                }
            if (g_sidebar_spr_icon[0]) {
                CHECK(ink_off > 50, "icon visible in the OFF frame too (%llu px, dimmed grey)",
                      (unsigned long long)ink_off);
                CHECK(ink_on > 50 && ink_on == ink_off && lum_on > lum_off,
                      "ON frame same glyph, brighter than OFF (%llu px, lum %llu vs %llu)",
                      (unsigned long long)ink_on,
                      (unsigned long long)lum_on, (unsigned long long)lum_off);
                CHECK(ink_on > 0 && rr / ink_on == 0x54 && gg / ink_on == 0x6E && bb / ink_on == 0x7A,
                      "ON-frame tint is pal-gray #x546E7AFF (got %02llx%02llx%02llx, want 546e7a)",
                      ink_on ? (unsigned long long)(rr / ink_on) : 0,
                      ink_on ? (unsigned long long)(gg / ink_on) : 0,
                      ink_on ? (unsigned long long)(bb / ink_on) : 0);
                CHECK(ink_off > 0 && r0 / ink_off == 0x3A && g0 / ink_off == 0x4E && b0 / ink_off == 0x58,
                      "OFF-frame (dimmed) tint is pal-icon-dim #x3A4E58FF (got %02llx%02llx%02llx, want 3a4e58)",
                      ink_off ? (unsigned long long)(r0 / ink_off) : 0,
                      ink_off ? (unsigned long long)(g0 / ink_off) : 0,
                      ink_off ? (unsigned long long)(b0 / ink_off) : 0);
                /* the glyph fills the whole frame now: the ink bbox must span
                 * nearly the full sprite, centred within a couple of px */
                const int32_t cx_err = mnx + mxx - ((int32_t)spr->width - 1);
                const int32_t cy_err = mny + mxy - ((int32_t)spr->height - 1);
                CHECK(mnx >= 0 && mxx - mnx >= (int32_t)spr->width - 10 &&
                      mxy - mny >= (int32_t)spr->height - 10 &&
                      cx_err >= -2 && cx_err <= 3 && cy_err >= -2 && cy_err <= 3,
                      "icon fills the sprite frame, centred (bbox %d..%d, %d..%d in %ux%u)",
                      mnx, mxx, mny, mxy, spr->width, spr->height);
            } else {
                CHECK(ink_off == 0, "fallback: off-frame has no glyph");
                CHECK(ink_on > 100, "fallback: on-frame carries the procedural glyph (%llu px)",
                      (unsigned long long)ink_on);
            }
        }
    }

    /* BRUSH slider: values below the minimal usable radius clamp to it (the
     * slider min is 1 cell — smaller spheres would stamp nothing) */
    {
        editor_set_slider(ed.brush_slider, 0.5f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(fabsf(ed.brush_radius - EDITOR_BRUSH_RADIUS_MIN) < 1e-4f,
              "brush radius clamps to the minimum (%.2f)", ed.brush_radius);
        editor_set_slider(ed.brush_slider, 1.0f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(fabsf(ed.brush_radius - 1.0f) < 1e-4f,
              "brush radius accepts the minimum (%.2f)", ed.brush_radius);
        editor_set_slider(ed.brush_slider, 3.0f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(fabsf(ed.brush_radius - 3.0f) < 1e-4f, "brush radius follows the slider (%.2f)",
              ed.brush_radius);
    }

    /* the NORM slider drives the surface-nets gradient step h (SNetsCtx):
     * h changes the vertex normals (positions stay) -> mesh hash differs */
    {
        editor_set_slider(ed.norm_slider, 0.5f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        const uint64_t base_hash = editor_mesh_hash(&ed.meshes[0]);
        CHECK(fabsf(ed.snctx.h - 0.5f) < 1e-6f,
              "snets scratch carries the slider default (h=%.2f)", ed.snctx.h);
        editor_set_slider(ed.norm_slider, 2.0f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(fabsf(ed.snctx.h - 2.0f) < 1e-6f && editor_mesh_hash(&ed.meshes[0]) != base_hash,
              "NORM slider changes the gradient step h and the vertex normals");
        editor_set_slider(ed.norm_slider, 0.5f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(editor_mesh_hash(&ed.meshes[0]) == base_hash,
              "h back to 0.5 restores the exact mesh");
    }

    /* every slider has a value readout immediately right of it, showing the
     * current value (floats as %.2f, integral values as %.0f) */
    {
        editor_set_slider(ed.brush_slider, 3.0f);
        editor_set_slider(ed.tg_seed, 424242.0f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        editor_poll_terragen(&ed);
        const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
        Entity* ro = editor_find_readout(ed.brush_slider);
        CHECK(ro && strcmp(((Textbox*)ro->extension)->text, "3.00") == 0,
              "BRUSH slider readout shows the value (%s)",
              ro ? ((Textbox*)ro->extension)->text : "(none)");
        CHECK(ro && (uint32_t)(ro->bounds.l - ed.brush_slider->bounds.l) ==
                    ed.brush_slider->width + gap,
              "readout sits immediately right of the slider (off=%d want %u)",
              ro ? (int)(ro->bounds.l - ed.brush_slider->bounds.l) : -1,
              ed.brush_slider->width + gap);
        ro = editor_find_readout(ed.tg_seed);
        CHECK(ro && strcmp(((Textbox*)ro->extension)->text, "424242") == 0,
              "SEED slider readout shows the integral value (%s)",
              ro ? ((Textbox*)ro->extension)->text : "(none)");
        editor_set_slider(ed.tg_seed, 20260101.0f);
        editor_poll_terragen(&ed);
    }

    /* VIEW button: one cycle per click (press fires, release must NOT —
     * the core's momentary toggles on press AND back on release) */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        ed.view_btn->value[CP_COARSE] = 1.0f;    /* press */
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ext->mode == VP_MODE_WIREFRAME, "VIEW press cycles the mode (%d)", ext->mode);
        auto mext = (Textbox*)ed.mode_box->extension;
        CHECK(strcmp(mext->text, EDITOR_VIEW_NAMES[ext->mode]) == 0,
              "view label follows the mode (%s)", mext->text);
        ed.view_btn->value[CP_COARSE] = 0.0f;    /* release (core toggled back) */
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(ext->mode == VP_MODE_WIREFRAME,
              "VIEW release does not cycle again (%d)", ext->mode);
        editor_set_view_mode(&ed, VP_MODE_LIT);  /* restore for the capture */
        ed.view_btn_was = false;
    }

    /* VOXWIRE toggle (hexagon-3d icon, right end of the mesh widget's row 0,
     * spanning rows 0..1): an ST_SPRITE_CHECKBOX in the mesh node; clicking it
     * flips Viewport.voxel_wire (the wireframe overlay), NOT the view mode */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        CHECK(ed.voxw_box && ed.voxw_box->type == ST_SPRITE_CHECKBOX &&
              ed.voxw_box->parent == ed.mesh_node,
              "VOXWIRE toggle exists: ST_SPRITE_CHECKBOX in the mesh widget");
        {
            const Node* mn = ed.mesh_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t chk = editor_s7_uid(&ed, "ui-check");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const int32_t side = (int32_t)(2 * chk + gap);
            CHECK(ed.voxw_box->bounds.r - mn->at[0].bounds.r == -(int32_t)pad &&
                  ed.voxw_box->bounds.t - mn->at[0].bounds.t == (int32_t)pad &&
                  (int32_t)ed.voxw_box->width == side && (int32_t)ed.voxw_box->height == side,
                  "VOXWIRE toggle is a %d px square at the right end of row 0, spanning rows 0..1 "
                  "(r-off=%d t-off=%d w=%d h=%d)", side,
                  mn->at[0].bounds.r - ed.voxw_box->bounds.r,
                  ed.voxw_box->bounds.t - mn->at[0].bounds.t,
                  ed.voxw_box->bounds.r - ed.voxw_box->bounds.l,
                  ed.voxw_box->bounds.b - ed.voxw_box->bounds.t);
        }
        CHECK(((Checkbox*)ed.voxw_box->extension)->sprite != nullptr,
              "VOXWIRE toggle has its hexagon-3d sprite attached");
        editor_poll_mesh(&ed);
        CHECK(!ext->voxel_wire, "voxel wireframe overlay off by default");
        {
            const int wx = (ed.voxw_box->bounds.l + ed.voxw_box->bounds.r) / 2;
            const int wy = (ed.voxw_box->bounds.t + ed.voxw_box->bounds.b) / 2;
            const int mode0 = ext->mode;
            editor_press(&ed, wx, wy, LMB, 0);
            editor_release(&ed, wx, wy, LMB);
            editor_poll_mesh(&ed);
            CHECK(ext->voxel_wire, "clicking VOXWIRE turns the overlay ON");
            CHECK(ext->mode == mode0, "VOXWIRE click does not change the view mode (%d)", ext->mode);
            editor_press(&ed, wx, wy, LMB, 0);
            editor_release(&ed, wx, wy, LMB);
            editor_poll_mesh(&ed);
            CHECK(!ext->voxel_wire, "clicking VOXWIRE again turns the overlay OFF");
        }
    }

    /* VOX OPACITY slider (mesh widget ui-row 6, grip style): drives the wire
     * overlay alpha 0..1 -> 0..255; default 0.5 = 50% (alpha 0x80) */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        CHECK(ed.voxo_slider && ed.voxo_slider->parent == ed.mesh_node &&
              ed.voxo_slider->type == ST_SLIDER,
              "VOX OPACITY slider exists in the mesh widget");
        {
            const Node* me = ed.mesh_node;
            const uint32_t pad = editor_s7_uid(&ed, "ui-pad");
            const uint32_t gap = editor_s7_uid(&ed, "ui-gap");
            const uint32_t pitch = editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t labelw = editor_s7_uid(&ed, "ui-label-w");
            const uint32_t rowh = editor_s7_uid(&ed, "ui-row-h");
            CHECK(ed.voxo_slider->bounds.t - me->at[0].bounds.t == (int32_t)(pad + 6 * pitch) &&
                  ed.voxo_slider->bounds.l - me->at[0].bounds.l == (int32_t)(pad + labelw + gap) &&
                  ed.voxo_slider->bounds.b - ed.voxo_slider->bounds.t == (int32_t)rowh,
                  "VOX OPACITY slider on ui-row 6 in the control column (t-off=%d want %u, l-off=%d want %u, h=%d want %u)",
                  ed.voxo_slider ? (int)(ed.voxo_slider->bounds.t - me->at[0].bounds.t) : -1, pad + 6 * pitch,
                  ed.voxo_slider ? (int)(ed.voxo_slider->bounds.l - me->at[0].bounds.l) : -1, pad + labelw + gap,
                  ed.voxo_slider ? (int)(ed.voxo_slider->bounds.b - ed.voxo_slider->bounds.t) : -1, rowh);
        }
        editor_poll_mesh(&ed);
        CHECK(fabsf(ed.voxw_opacity - 0.5f) < 1e-3f && field_viewport_voxw_alpha == 0x80,
              "default opacity 0.5 -> alpha 0x80, 50%% (op=%.2f alpha=%u)",
              ed.voxw_opacity, field_viewport_voxw_alpha);
        /* drive the slider to 0.25 -> alpha 64, redraw, wire px carry alpha 64 */
        editor_set_slider(ed.voxo_slider, 0.25f);
        editor_poll_mesh(&ed);
        CHECK(fabsf(ed.voxw_opacity - 0.25f) < 1e-3f && field_viewport_voxw_alpha == 64,
              "slider 0.25 -> alpha 64 (op=%.2f alpha=%u)", ed.voxw_opacity, field_viewport_voxw_alpha);
        ext->voxel_wire = true;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* fg = ed.field->layer[FG];
        uint64_t w25 = 0;
        for (uint32_t i = 0; i < fg->width * fg->height; ++i)
            if ((fg->data[i] & 0xFFu) == 64u) ++w25;
        CHECK(w25 > 500, "opacity 0.25 redraws the wire at alpha 64 (%llu px)", (unsigned long long)w25);
        /* opacity 0 hides the overlay entirely: FG with the overlay ON at
         * alpha 0 must be pixel-identical to FG with the overlay OFF */
        editor_set_slider(ed.voxo_slider, 0.0f);
        editor_poll_mesh(&ed);
        ext->voxel_wire = true;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* fga = ed.field->layer[FG];
        ext->voxel_wire = false;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* fgb = ed.field->layer[FG];
        uint64_t diff = 0;
        for (uint32_t i = 0; i < fgb->width * fgb->height; ++i)
            if (fgb->data[i] != fga->data[i]) ++diff;
        CHECK(field_viewport_voxw_alpha == 0 && diff == 0,
              "opacity 0 -> alpha 0, overlay not drawn (FG identical to overlay-off: %llu differing px)",
              (unsigned long long)diff);
        /* restore 50% for the later overlay render checks */
        editor_set_slider(ed.voxo_slider, 0.5f);
        editor_poll_mesh(&ed);
        ext->voxel_wire = false;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        CHECK(field_viewport_voxw_alpha == 0x80, "restored opacity 0.5 -> alpha 0x80");
    }

    /* save/load through the host path: .manifold asset round-trip (cell-exact
     * via the meta sdf slices) + remesh after load + the scene light(s)
     * saved as a top-level (light ...) key and restored on load */
    {
        /* distinctive light state for the round-trip check */
        const EditorLight saved_light = ed.light;
        const uint32_t saved_count = ed.point_count;
        const EditorPointLight saved_p0 = ed.points[0];
        ed.light.dx = 0.11f; ed.light.dy = -0.22f; ed.light.dz = 0.97f;
        ed.light.ambient = 0.42f; ed.light.intensity = 2.75f;
        ed.points[0] = (EditorPointLight){ 7.5f, -3.25f, 24.0f, 0.9f, 0.2f, 0.5f, 3.25f };
        ed.point_count = 1;
        CHECK(sfield_save_manifold(&ed.world, ed.materials, &ed.light, ed.points,
                                   ed.point_count, "loom-save.manifold"),
              "host save wrote loom-save.manifold/");
        SField check;
        sfield_init(&check, 32, ed.world.bmin, ed.world.bmax);
        EditorLight l2 = { 0 };
        EditorPointLight p2[EDITOR_MAX_POINT_LIGHTS];
        uint32_t n2 = 0;
        CHECK(sfield_load_manifold(&check, ed.materials, "loom-save.manifold", &l2, p2, &n2),
              "host load read it back (manifold reader + validator)");
        CHECK(fabsf(l2.dx - ed.light.dx) < 1e-6f && fabsf(l2.dy - ed.light.dy) < 1e-6f &&
              fabsf(l2.dz - ed.light.dz) < 1e-6f && fabsf(l2.ambient - ed.light.ambient) < 1e-6f &&
              fabsf(l2.intensity - ed.light.intensity) < 1e-6f,
              "sun saved+loaded (dir %.3f %.3f %.3f amb %.2f int %.2f)",
              l2.dx, l2.dy, l2.dz, l2.ambient, l2.intensity);
        CHECK(n2 == 1 && fabsf(p2[0].x - 7.5f) < 1e-4f && fabsf(p2[0].y - -3.25f) < 1e-4f &&
              fabsf(p2[0].z - 24.0f) < 1e-4f && fabsf(p2[0].r - 0.9f) < 1e-4f &&
              fabsf(p2[0].g - 0.2f) < 1e-4f && fabsf(p2[0].b - 0.5f) < 1e-4f &&
              fabsf(p2[0].intensity - 3.25f) < 1e-4f,
              "point light saved+loaded (n=%u, x=%.2f int=%.2f)", n2, p2[0].x, p2[0].intensity);
        /* cell-exact on the occupied surface: layers are cropped to each
         * slice's occupied bbox (SPEC §2), so positive-SDF cells outside the
         * rects are not stored — every sdf<0 cell must round-trip exactly */
        bool same = true;
        for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z && same; ++z)
            for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y && same; ++y)
                for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x && same; ++x) {
                    const float s0 = sfield_get_sdf(&ed.world, x, y, z);
                    if (s0 >= 0.0f) continue;   /* cropped away by the save */
                    if (sfield_get_sdf(&check, x, y, z) != s0 ||
                        sfield_get_mat(&ed.world, x, y, z) != sfield_get_mat(&check, x, y, z))
                        same = false;
                }
        CHECK(same, "manifold save/load round-trip is cell-exact on the occupied surface");
        /* remesh the loaded copy and compare triangle counts */
        for (uint32_t i = 0; i < check.chunk_count; ++i) check.chunks[i].dirty = true;
        SNetsCtx cctx;
        snets_ctx_init(&cctx, check.chunk);
        SNMesh* cm = calloc(check.chunk_count, sizeof(SNMesh));
        for (uint32_t i = 0; i < check.chunk_count; ++i)
            if (check.chunks[i].dirty) snets_extract(&check, i, &cctx, &cm[i]);
        uint64_t tris = 0;
        for (uint32_t i = 0; i < check.chunk_count; ++i) tris += cm[i].tri_count;
        CHECK(tris == ed.tri_count, "loaded volume re-extracts identically (%llu vs %llu tris)",
              (unsigned long long)tris, (unsigned long long)ed.tri_count);
        for (uint32_t i = 0; i < check.chunk_count; ++i) free(cm[i].v);
        free(cm);
        snets_ctx_free(&cctx);
        sfield_free(&check);
        /* restore the pre-test light state for the later checks */
        ed.light = saved_light;
        ed.point_count = saved_count;
        ed.points[0] = saved_p0;
    }

    /* SDF slice debug mode draws into NG (viewport plugin) */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        ext->mode = VP_MODE_SDF;
        ext->slice_z = 8.0f;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        uint64_t warm = 0;
        Frame* ng = ed.field->layer[NG];
        for (uint32_t i = 0; i < ng->width * ng->height; ++i)
            if ((ng->data[i] >> 24 & 0xFF) > 100 && (ng->data[i] >> 16 & 0xFF) < 120) ++warm;
        CHECK(warm > 500, "SDF-slice overlay rendered (%llu warm px)",
              (unsigned long long)warm);
        ext->mode = VP_MODE_LIT;
        ed.field->repaint = true;
    }

    /* ground grid: MAJOR lines only (every 4th cell edge, vp_col_grid) — no
     * minor unit lines (vp_col_grid_minor). Checked on an EMPTY world so the
     * mesh cannot cover the z=0 grid; the demo scene is restored after. */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        ext->mode = VP_MODE_LIT;
        sfield_clear(&ed.world);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* ng = ed.field->layer[NG];
        const ltrb32u vb = ed.viewport->bounds;
        uint64_t maj = 0, min = 0;
        for (uint32_t y = vb.t; y <= vb.b && y < ng->height; ++y)
            for (uint32_t x = vb.l; x <= vb.r && x < ng->width; ++x) {
                const uint32_t px = ng->data[y * ng->width + x];
                if (px == vp_col_grid) ++maj;
                else if (px == vp_col_grid_minor) ++min;
            }
        CHECK(maj > 500 && min == 0,
              "ground grid draws major lines only (%llu major px, %llu minor px — want 0)",
              (unsigned long long)maj, (unsigned long long)min);
        /* restore the demo scene for the following checks */
        sfield_scene_demo(&ed.world, 20260101u);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        ed.viewport->repaint = true;
        ed.field->repaint = true;
    }

    /* voxel WIREFRAME overlay (VOXWIRE toggle, hexagon-3d): occupied cells'
     * camera-facing EDGES are drawn into FG with the z colour gradient, ON TOP
     * of the mesh, in EVERY view mode — checked at yaw 0 AND yaw pi (cells
     * are sorted far-to-near by the view-depth key, correct at any yaw), and
     * in two different view modes */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        CHECK(field_viewport_z_color(&ed.world, ed.world.bmin.z) !=
              field_viewport_z_color(&ed.world, ed.world.bmax.z - 1),
              "z gradient: floor and ceiling layers get different colours");
        ext->voxel_wire = true;
        for (int pass = 0; pass < 2; ++pass) {
            ext->rot = pass == 0 ? 0.0f : 3.14159265f;
            ed.viewport->repaint = true;
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            Frame* fg = ed.field->layer[FG];
            /* FG also carries the panel widgets (opaque); the wire overlay is
             * exactly the set of alpha=0x80 pixels in the viewport area */
            uint64_t wire = 0;
            uint32_t seen[256]; uint32_t nseen = 0;
            for (uint32_t i = 0; i < fg->width * fg->height; ++i) {
                const uint32_t px = fg->data[i];
                if ((px & 0xFFu) != 0x80u) continue;   /* 50% transparent wire */
                ++wire;
                bool found = false;
                for (uint32_t s = 0; s < nseen; ++s)
                    if (seen[s] == px) { found = true; break; }
                if (!found && nseen < 256) seen[nseen++] = px;
            }
            CHECK(wire > 500 && nseen > 8,
                  "voxel wire overlay at rot=%s draws cell edges into FG with a z colour gradient, "
                  "50%% transparent (%llu px at alpha=0x80, %u distinct layer colours)",
                  pass == 0 ? "0" : "pi", (unsigned long long)wire, nseen);
        }
        /* alongside the main view: NG still holds the rendered mesh underneath */
        ext->rot = 0.0f;
        ext->mode = VP_MODE_LIT;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* ng = ed.field->layer[NG];
        uint64_t mesh = 0;
        for (uint32_t i = 0; i < ng->width * ng->height; ++i)
            if (ng->data[i] != vp_col_background && (ng->data[i] >> 24 & 0xFF) > 100) ++mesh;
        CHECK(mesh > 1000, "voxel wire is an overlay: the mesh still renders underneath in NG (%llu px)",
              (unsigned long long)mesh);
        /* and in another view mode too (every type) */
        ext->mode = VP_MODE_WIREFRAME;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* fg2 = ed.field->layer[FG];
        uint64_t wire2 = 0;
        for (uint32_t i = 0; i < fg2->width * fg2->height; ++i)
            if ((fg2->data[i] & 0xFFu) == 0x80u) ++wire2;
        CHECK(wire2 > 500, "voxel wire also draws in WIREFRAME mode, 50%% transparent (%llu px)",
              (unsigned long long)wire2);
        ext->mode = VP_MODE_LIT;
        /* regression: the wire is SN-clipped to the viewport node — zero wire
         * pixels inside any panel rect (it must never paint over the GUI) */
        {
            ed.viewport->repaint = true;
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            Frame* fg = ed.field->layer[FG];
            const Node* panels[7] = { ed.stats_node, ed.toolbar_node, ed.mesh_node, ed.texture_node,
                                       ed.sidebar_node,
                                       ed.tg_gen ? ed.tg_gen->parent : nullptr,
                                       ed.lt_add ? ed.lt_add->parent : nullptr };
            /* the wire only ever writes where SN == viewport node id; inside a
             * panel interior SN is the panel's id, so a wire px there would
             * mean the clip failed. (Other 0x80-alpha px, e.g. AA icon glyph
             * edges, are not the wire — hence the SN comparison.) */
            const uint32_t vp_node = (uint32_t)(ed.viewport_node - ed.field->node);
            Frame* sn = ed.field->layer[SN];
            uint64_t in_panels = 0;
            for (int p = 0; p < 7; ++p) {
                if (!panels[p] || !panels[p]->visible) continue;
                const ltrb32u r = panels[p]->at[0].bounds;
                /* interior only (inset 2 px): a border pixel can still carry
                 * the viewport's SN id at the stencil boundary */
                for (uint32_t y = r.t + 2; y + 2 <= r.b && y < fg->height; ++y)
                    for (uint32_t x = r.l + 2; x + 2 <= r.r && x < fg->width; ++x)
                        if ((fg->data[y * fg->width + x] & 0xFFu) == 0x80u &&
                            sn->data[y * sn->width + x] == vp_node)
                            ++in_panels;
            }
            CHECK(in_panels == 0,
                  "voxel wire SN-clipped to the scene: 0 wire px inside the panel rects (%llu)",
                  (unsigned long long)in_panels);
        }
        /* regression: a non-full scene frame (mouse hover move over the mesh +
         * the per-frame marker clear/draw) must NOT erase the wire — hover and
         * gizmos now live in TL, so FG keeps its pixels */
        {
            Frame* fg = ed.field->layer[FG];
            uint64_t before = 0;
            for (uint32_t i = 0; i < fg->width * fg->height; ++i)
                if ((fg->data[i] & 0xFFu) == 0x80u) ++before;
            editor_cursor_at(&ed, (int)(w / 2), (int)(h / 2));   /* hover move over the scene */
            editor_markers_clear(&ed);
            ed.viewport->repaint = true;
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            editor_cursor_at(&ed, (int)(w / 2) + 17, (int)(h / 2) - 11);   /* another move */
            editor_markers_clear(&ed);
            ed.viewport->repaint = true;
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            uint64_t after = 0;
            for (uint32_t i = 0; i < fg->width * fg->height; ++i)
                if ((fg->data[i] & 0xFFu) == 0x80u) ++after;
            CHECK(before > 500 && after == before,
                  "hover moves + marker clear/draw do not erase the wire (FG wire px %llu -> %llu)",
                  (unsigned long long)before, (unsigned long long)after);
        }
        ext->voxel_wire = false;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
    }

    /* SDF slice plane: brush stamps only move it while the SDF view is active;
     * the wheel scrolls it there (and not in other modes) */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        ext->mode = VP_MODE_LIT;
        ext->slice_z = 8.0f;
        editor_apply_brush_at(&ed, 0.5f, 0.5f, 20.0f);
        CHECK(ext->slice_z == 8.0f, "brush in LIT mode leaves the SDF slice alone (%.1f)",
              ext->slice_z);
        ext->mode = VP_MODE_SDF;
        editor_apply_brush_at(&ed, 0.5f, 0.5f, 20.0f);
        CHECK(ext->slice_z == 20.0f, "brush in SDF mode follows the sculpt (%.1f)", ext->slice_z);
        field_scroll(ed.field, (int)(w / 2), (int)(h / 2), 0, 2);   /* wheel up */
        CHECK(ext->slice_z == 22.0f, "wheel scrolls the slice in SDF mode (%.1f)", ext->slice_z);
        ext->mode = VP_MODE_LIT;
        field_scroll(ed.field, (int)(w / 2), (int)(h / 2), 0, 2);
        CHECK(ext->slice_z == 22.0f, "wheel does nothing outside SDF mode (%.1f)", ext->slice_z);
        ext->slice_z = 8.0f;
        ed.field->repaint = true;
    }

    /* regression: wheeling over the scene must NOT paint it grey. field_scroll
     * used to clear current[IP_ENTITY] after dispatching, so the NEXT hit test
     * at the same pixel saw a phantom hover transition: the viewport node's
     * carrier (at[0]) got repaint=true and painted its grey panel over the
     * whole NG rect, while the viewport entity's signature was unchanged and
     * it skipped its NG refill — the grey stayed on screen. */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        ext->mode = VP_MODE_LIT;
        ed.viewport->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame out;
        field_frame_init(&out, w, h);
        field_composite(ed.field, &out, 0, 0);
        const int cx = (int)(w / 2), cy = (int)(h / 2);
        const uint32_t before = field_frame_get(&out, cx, cy);
        CHECK(before != (uint32_t)SECONDBACKGROUND,
              "scene centre is not the grey panel before wheeling (0x%08x)", before);
        editor_cursor_at(&ed, cx, cy);            /* motion: hover the viewport */
        field_scroll(ed.field, cx, cy, 0, 2);     /* wheel #1 over the scene */
        field_scroll(ed.field, cx, cy, 0, -2);    /* wheel #2 — phantom trigger pre-fix */
        field_hit_test(ed.field, cx, cy);         /* any later hit test, same pixel */
        CHECK(!ed.viewport->parent->at[0].repaint,
              "wheeling over the scene never flags the viewport node's carrier "
              "(no grey panel repaint)");
        uint64_t grey_before = 0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = w / 2; x < w; ++x)
                if (field_frame_get(&out, x, y) == (uint32_t)SECONDBACKGROUND) ++grey_before;
        field_draw_scene(ed.field);
        field_composite(ed.field, &out, 0, 0);
        const uint32_t after = field_frame_get(&out, cx, cy);
        CHECK(after != (uint32_t)SECONDBACKGROUND,
              "scene centre is not the grey panel after wheeling (0x%08x)", after);
        uint64_t grey = 0;   /* right half of the screen is pure viewport */
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = w / 2; x < w; ++x)
                if (field_frame_get(&out, x, y) == (uint32_t)SECONDBACKGROUND) ++grey;
        CHECK(grey == grey_before,
              "wheeling over the scene adds no grey panel pixels (%llu -> %llu)",
              (unsigned long long)grey_before, (unsigned long long)grey);
        field_frame_flush(&out);
    }

    /* ListView plugin (field/plugins/listview.h): a scratch node hosts a
     * listview entity; items come in through the s7 bindings, rows render
     * alternating grey/dark-grey in FG with texts in TL, LMB selects a row,
     * the wheel scrolls with clamping */
    {
        const uint32_t lv_type = editor_s7_uid(&ed, "ST_LISTVIEW");
        CHECK(lv_type != 0 && lv_type != (uint32_t)FIELD_SECTOR_INVALID,
              "ST_LISTVIEW registered + bound to s7 (%u)", lv_type);
        Node* tn = fieldCreateNode(ed.field, 120, 50, 8);
        fieldPlaceNode(ed.field, tn, 500, 420);
        const uint32_t mt = editor_s7_uid(&ed, "mt-texture");
        const uint32_t pt = editor_s7_uid(&ed, "pt-control");
        const uint32_t lv_uid = (mt << 24) | (pt << 8) | 30;
        SectorDescriptor d = {0};
        d.id = lv_uid;
        d.type = (SectorType)lv_type;
        d.core_type = F_CT_CONTROL;
        d.bounds.l = 0; d.bounds.t = 0; d.bounds.w = 120; d.bounds.h = 50;  /* 5 visible rows */
        Entity* lv = fieldCreateEntity(tn, &d);
        CHECK(lv && lv->type == (SectorType)lv_type && field_listview_count(lv) == 0,
              "listview entity created (type=%u)", lv ? lv->type : 0);
        /* fill 10 items through the Scheme bindings */
        {
            char cmd[512];
            snprintf(cmd, sizeof cmd,
                     "(listview-set-items %u '(\"i0\" \"i1\" \"i2\" \"i3\" \"i4\" \"i5\" \"i6\" \"i7\" \"i8\" \"i9\"))",
                     lv_uid);
            s7_eval_c_string(ed.s7, cmd);
            snprintf(cmd, sizeof cmd, "(listview-count %u)", lv_uid);
            s7_pointer v = s7_eval_c_string(ed.s7, cmd);
            CHECK(s7_is_integer(v) && s7_integer(v) == 10,
                  "(listview-set-items/count) through s7: %lld items", (long long)(s7_is_integer(v) ? s7_integer(v) : -1));
        }
        CHECK(field_listview_count(lv) == 10, "C API sees 10 items");
        lv->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        Frame* fg = ed.field->layer[FG];
        Frame* tl = ed.field->layer[TL];
        const ltrb32u b = lv->bounds;
        const uint32_t px_fg = fg->data[(b.t + 5) * fg->width + (b.l + 5)];
        const uint32_t px_fg1 = fg->data[(b.t + 15) * fg->width + (b.l + 5)];
        CHECK(px_fg == (uint32_t)BACKGROUND && px_fg1 == (uint32_t)SECONDBACKGROUND,
              "rows alternate dark-grey/grey in FG (row0=%08x want %08x, row1=%08x want %08x)",
              px_fg, (uint32_t)BACKGROUND, px_fg1, (uint32_t)SECONDBACKGROUND);
        uint64_t ink = 0;
        for (uint32_t y = b.t; y <= b.t + 9 && y < tl->height; ++y)
            for (uint32_t x = b.l; x <= b.r && x < tl->width; ++x)
                if (tl->data[y * tl->width + x] == (uint32_t)TEXT) ++ink;
        CHECK(ink > 10, "row text rendered into TL in TEXT colour (%llu px)", (unsigned long long)ink);
        /* LMB press on row 2 selects it */
        set_entity[lv->type](lv, (int)b.l + 5, (int)b.t + 2 * (int)FIELD_LISTVIEW_ROW_H + 5);
        CHECK(field_listview_selected(lv) == 2, "press selects row 2 (sel=%d)", (int)field_listview_selected(lv));
        lv->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        const uint32_t px_sel = fg->data[(b.t + 25) * fg->width + (b.l + 5)];
        CHECK(px_sel == (uint32_t)SELECTIONBACKGROUND,
              "selected row renders SELECTIONBACKGROUND (%08x want %08x)", px_sel, (uint32_t)SELECTIONBACKGROUND);
        {
            char cmd[128];
            snprintf(cmd, sizeof cmd, "(listview-selected %u)", lv_uid);
            s7_pointer v = s7_eval_c_string(ed.s7, cmd);
            CHECK(s7_is_integer(v) && s7_integer(v) == 2, "(listview-selected) reads back 2");
        }
        /* wheel scroll: dy<0 moves down, clamped to count-visible = 5 */
        scroll_entity[lv->type](lv, 0, -6);
        CHECK(((ListView*)lv->extension)->scroll == 5, "wheel scroll clamped to max (scroll=%d)", (int)((ListView*)lv->extension)->scroll);
        lv->repaint = true;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        const uint32_t px_top = fg->data[(b.t + 5) * fg->width + (b.l + 5)];
        CHECK(px_top == (uint32_t)SECONDBACKGROUND,
              "after scrolling to 5, first visible row is item 5 (odd -> grey %08x)", px_top);
        scroll_entity[lv->type](lv, 0, +20);
        CHECK(((ListView*)lv->extension)->scroll == 0, "wheel back up clamps to 0 (scroll=%d)", (int)((ListView*)lv->extension)->scroll);
        /* clear via s7 */
        {
            char cmd[128];
            snprintf(cmd, sizeof cmd, "(begin (listview-clear %u) (listview-count %u))", lv_uid, lv_uid);
            s7_pointer v = s7_eval_c_string(ed.s7, cmd);
            CHECK(s7_is_integer(v) && s7_integer(v) == 0 && field_listview_selected(lv) == -1,
                  "(listview-clear) empties the list, selection resets to -1");
        }
    }

    /* wheel over a slider adjusts it: the hit test uses the cursor position,
     * and the fine-step delta lands in CP_FINE, folded into coarse by the
     * next poll so the grip tracks the wheel */
    {
        const int32_t sx = (ed.brush_slider->bounds.l + ed.brush_slider->bounds.r) / 2;
        const int32_t sy = (ed.brush_slider->bounds.t + ed.brush_slider->bounds.b) / 2;
        editor_set_slider(ed.brush_slider, 3.0f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        field_scroll(ed.field, sx, sy, 0, 2);   /* wheel up over the BRUSH slider */
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
        CHECK(fabsf(editor_slider_val(ed.brush_slider) - 3.10f) < 1e-4f &&
              ed.brush_slider->value[CP_FINE] == 0.0f,
              "wheel over the BRUSH slider adjusts it (%.2f, fine folded into coarse)",
              editor_slider_val(ed.brush_slider));
        editor_set_slider(ed.brush_slider, 2.5f);
        editor_poll_toolbar(&ed); editor_poll_mesh(&ed); editor_poll_texture(&ed);
    }

    /* the visual capture: full scene through the software path -> PPM */
    {
        /* LOOM_TEST_GEN=1: replace the demo scene with generated terrain
         * before the capture, so the PPM shows the terragen output */
        if (getenv("LOOM_TEST_GEN")) {
            editor_generate_terrain(&ed);
            editor_remesh_dirty(&ed);
            LOOM_ERR("[headless] LOOM_TEST_GEN: terrain generated (%llu tris)\n",
                   (unsigned long long)ed.tri_count);
            /* budgeted per-frame remesh: stamp a small brush (dirties a few
             * chunks), then a tiny budget must remesh >= 1 chunk but not all */
            ed.brush_op = SFIELD_UNION;
            ed.brush_radius = 2.5f;
            editor_apply_brush_at(&ed, 0.5f, 0.5f, 20.0f);
            uint32_t ndirty = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                if (ed.world.chunks[i].dirty) ++ndirty;
            editor_remesh_dirty_impl(&ed, 1e-9);
            CHECK(ndirty > 1 && ed.dirty_last >= 1 && ed.dirty_last < ndirty,
                  "budgeted remesh processed %u of %u dirty chunks (budget hit)",
                  ed.dirty_last, ndirty);
            editor_remesh_dirty(&ed);   /* drain the rest */
            uint32_t left = 0;
            for (uint32_t i = 0; i < ed.world.chunk_count; ++i)
                if (ed.world.chunks[i].dirty) ++left;
            CHECK(left == 0, "full remesh drained all dirty chunks (%u left)", left);
        }
        /* LOOM_TEST_SIZE=WxH: drive the terragen SIZE X/Y sliders through the
         * poll + GENERATE path and check the workspace actually resized */
        {
            const char* ts = getenv("LOOM_TEST_SIZE");
            if (ts) {
                unsigned sx = 0, sy = 0;
                if (sscanf(ts, "%ux%u", &sx, &sy) == 2 && sx >= 1 && sy >= 1 &&
                    ed.tg_sizex && ed.tg_sizey) {
                    /* the sliders/poll clamp to [32, 2048] — mirror that here */
                    const uint32_t ex = sx < 32 ? 32u : (sx > 2048 ? 2048u : sx);
                    const uint32_t ey = sy < 32 ? 32u : (sy > 2048 ? 2048u : sy);
                    editor_set_slider(ed.tg_sizex, (float)sx);
                    editor_set_slider(ed.tg_sizey, (float)sy);
                    editor_poll_terragen(&ed);
                    editor_generate_terrain(&ed);
                    editor_remesh_dirty(&ed);
                    CHECK(ed.world.bmax.x - ed.world.bmin.x == (int32_t)ex &&
                          ed.world.bmax.y - ed.world.bmin.y == (int32_t)ey,
                          "LOOM_TEST_SIZE %ux%u applied (clamped to %ux%u): workspace is %dx%d",
                          sx, sy, ex, ey, ed.world.bmax.x - ed.world.bmin.x,
                          ed.world.bmax.y - ed.world.bmin.y);
                    CHECK(ed.world.chunk_count > 0 && ed.tri_count > 0,
                          "resized world generated terrain (%u chunks, %llu tris)",
                          ed.world.chunk_count, (unsigned long long)ed.tri_count);
                }
            }
        }
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        /* glyph vertical centering, measured on the rendered TL layer: the
         * mode label ("LIT", 8px text line) must sit centred in its 10px row
         * (the VIEW button's row) — ink gaps above/below within 1 px */
        {
            const Entity* btn = ed.view_btn;
            const Entity* lbl = ed.mode_box;
            const int32_t row_t = (int32_t)btn->bounds.t;
            const int32_t row_b = (int32_t)btn->bounds.b;   /* exclusive */
            int32_t ink_top = -1, ink_bot = -1;
            const Frame* tl = ed.field->layer[TL];
            for (uint32_t y = (uint32_t)row_t; y < (uint32_t)row_b; ++y)
                for (uint32_t x = lbl->bounds.l; x < lbl->bounds.r; ++x) {
                    const uint32_t px = field_frame_get(tl, x, y);
                    if ((px & 0xFFFFFF00u) == ((uint32_t)TEXT & 0xFFFFFF00u)) {
                        if (ink_top < 0) ink_top = (int32_t)y;
                        ink_bot = (int32_t)y;
                    }
                }
            const int32_t gap_top = ink_top - row_t;
            const int32_t gap_bot = (row_b - 1) - ink_bot;
            const int32_t cell_off = (int32_t)((btn->bounds.b - btn->bounds.t) - 8) / 2;
            /* the 8px glyph cell must sit centred in the element row:
             * core draws it at row_t + (row_h - 8)/2 */
            CHECK(ink_top >= 0 && gap_top == cell_off &&
                  gap_top - gap_bot >= -1 && gap_top - gap_bot <= 1,
                  "glyph cell centred in its element row (ink rows %d..%d, element rows %d..%d,"
                  " gaps top=%d bot=%d, want cell off %d)",
                  ink_top, ink_bot, row_t, row_b - 1, gap_top, gap_bot, cell_off);
        }
        Frame out;
        field_frame_init(&out, w, h);
        field_composite(ed.field, &out, 0, 0);
        /* the meshes must actually be on screen: count non-background pixels */
        uint64_t mesh_px = 0, panel_px = 0;
        for (uint32_t i = 0; i < w * h; ++i) {
            const uint32_t px = out.data[i];
            if (px != vp_col_background && px != vp_col_grid) ++mesh_px;
            if (px == (uint32_t)SECONDBACKGROUND) ++panel_px;
        }
        CHECK(mesh_px > 20000, "mesh pixels rendered in software (%llu px)", (unsigned long long)mesh_px);
        CHECK(panel_px > 1000, "toolbar panel rendered (%llu px)", (unsigned long long)panel_px);
        const int wr = editor_write_ppm(&out, "editor_headless.ppm");
        CHECK(wr == 0, "wrote editor_headless.ppm");
        field_frame_flush(&out);
    }

    /* view transform round-trip (project a ground cell, invert it back) */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        const float s_rot = ext->rot, s_zoom = ext->zoom, s_px = ext->pan_x, s_py = ext->pan_y;
        ext->rot = 0.7f; ext->zoom = 1.5f; ext->pan_x = 30.0f; ext->pan_y = -20.0f;
        float sx, sy;
        field_viewport_project(ed.viewport, 5.5f, -2.5f, 0.0f, &sx, &sy);
        float wx, wy;
        field_viewport_pick_plane(ed.viewport, (int)sx, (int)sy, 0, &wx, &wy);
        CHECK(fabsf(wx - 5.5f) < 1.0f && fabsf(wy + 2.5f) < 1.0f,
              "view transform round-trip: (%.1f,%.1f) -> (%.1f,%.1f)", 5.5f, -2.5f, wx, wy);
        ext->rot = s_rot; ext->zoom = s_zoom; ext->pan_x = s_px; ext->pan_y = s_py;
    }

    /* grid fit-to-window: the fit zoom must shrink (grid is bigger than the
     * window at zoom 1) and all four workspace corners must land inside */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        const float saved_zoom = ext->zoom;
        const float z = field_viewport_fit_grid(ed.viewport);
        CHECK(z > 0.0f && z < 1.0f, "fit zoom shrinks for %ux%u (%.3f)", w, h, z);
        bool inside = true;
        const float xs[2] = { (float)ext->bx0, (float)ext->bx1 };
        const float ys[2] = { (float)ext->by0, (float)ext->by1 };
        for (int i = 0; i < 2 && inside; ++i)
            for (int j = 0; j < 2 && inside; ++j) {
                float sx, sy;
                field_viewport_project(ed.viewport, xs[i], ys[j], 0.0f, &sx, &sy);
                if (sx < 0.0f || sy < 0.0f || sx >= (float)w || sy >= (float)h)
                    inside = false;
            }
        CHECK(inside, "all workspace grid corners inside the window after fit");
        ext->zoom = saved_zoom;   /* restore */
    }

    /* initial centering respects the left panel column: reserved_left is the
     * column width, the initial pan shifts the origin to the centre of the
     * visible area, and the fit zoom makes the grid land inside [colw, w] */
    {
        auto ext = (Viewport*)ed.viewport->extension;
        const uint32_t sbw = editor_s7_uid(&ed, "sidebar-width");
        const uint32_t txw = editor_s7_uid(&ed, "texture-width");
        const uint32_t colw = sbw + txw;
        CHECK(ext->reserved_left == (float)colw && ext->pan_x == (float)colw * 0.5f,
              "view reserves the left column (%u px) and pans +%.0f (origin centres in the visible area)",
              colw, ext->pan_x);
        const float saved_zoom = ext->zoom;
        const float saved_pan = ext->pan_x;
        field_viewport_fit_grid(ed.viewport);
        float minx = 1e30f, maxx = -1e30f;
        const float xs[2] = { (float)ext->bx0, (float)ext->bx1 };
        const float ys[2] = { (float)ext->by0, (float)ext->by1 };
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j) {
                float sx, sy;
                field_viewport_project(ed.viewport, xs[i], ys[j], 0.0f, &sx, &sy);
                if (sx < minx) minx = sx;
                if (sx > maxx) maxx = sx;
            }
        CHECK(minx >= (float)colw - 1.0f && maxx <= (float)w + 1.0f,
              "after fit the grid spans the VISIBLE area only (x %.0f..%.0f in [%u,%u])",
              minx, maxx, colw, w);
        /* the world origin projects to the visible-area centre, not window centre */
        float ox, oy;
        field_viewport_project(ed.viewport, 0.0f, 0.0f, 0.0f, &ox, &oy);
        CHECK(fabsf(ox - ((float)colw + (float)w) * 0.5f) < 1.0f,
              "world origin at visible-area centre x=%.0f (want %.0f)", ox, ((float)colw + w) * 0.5f);
        ext->zoom = saved_zoom;
        ext->pan_x = saved_pan;
    }

    /* TERRAIN GEN node: set the parameter sliders, press GENERATE through
     * the poll path (exactly like the windowed host), terrain generates;
     * release must NOT fire again; then CLEAR -> empty grid */
    {
        CHECK(ed.tg_gen && ed.tg_clear && ed.tg_maxh && ed.tg_feature &&
              ed.tg_seed && ed.tg_rocks, "init.scm published the terragen handles");
        /* slider style rule: amount sliders are ribbons (SS_RIBBON), tuning
         * sliders keep the grip (SS_GRIP) — see docs/gui.md */
        CHECK(ed.tg_sizex && ed.tg_sizey && ed.tg_rocks && ed.tg_maxh &&
              ((Slider*)ed.tg_sizex->extension)->type == SS_RIBBON &&
              ((Slider*)ed.tg_sizey->extension)->type == SS_RIBBON &&
              ((Slider*)ed.tg_rocks->extension)->type == SS_RIBBON &&
              ((Slider*)ed.tg_maxh->extension)->type == SS_GRIP &&
              ((Slider*)ed.tg_feature->extension)->type == SS_GRIP &&
              ((Slider*)ed.brush_slider->extension)->type == SS_RIBBON &&
              ((Slider*)ed.norm_slider->extension)->type == SS_GRIP,
              "slider styles: amounts ribbon (SS_RIBBON), tuning grip (SS_GRIP)");
        /* a slider press grabs the cursor (hidden + unmovable while dragging);
         * the virtual position accumulates motion deltas and the grab ends on
         * release (the windowed host then warps the cursor to the press point) */
        ed.field->pressed = ed.tg_maxh;
        editor_cursor_grab_begin(&ed, 100.0f, 60.0f);
        CHECK(ed.slider_grab && ed.virt_x == 100.0f && ed.virt_y == 60.0f,
              "cursor grab begins at the press point");
        float vx = 0.0f, vy = 0.0f;
        editor_cursor_grab_motion(&ed, 30.0f, -10.0f, &vx, &vy);
        CHECK(vx == 130.0f && vy == 50.0f, "virtual cursor accumulates motion deltas");
        editor_cursor_grab_motion(&ed, -10000.0f, -10000.0f, &vx, &vy);
        CHECK(vx == -9870.0f && vy == -9950.0f,
              "virtual cursor NOT clamped at the window edge (drag keeps moving the slider)");
        ed.field->pressed = nullptr;
        editor_cursor_grab_end(&ed);
        CHECK(!ed.slider_grab, "grab ends on release (cursor restored at press point)");

        /* slider limit hysteresis: over-dragging past a range limit must not
         * bank distance — reversing the drag has to move the value off the
         * limit immediately (field_set_slider rebases its drag base at the
         * clamp, like the encoder does) */
        {
            Entity* s = ed.tg_maxh;
            auto* sx = (Slider*)s->extension;
            const int cx = (s->bounds.l + s->bounds.r) / 2;
            const int cy = (s->bounds.t + s->bounds.b) / 2;
            const float lo = sx->range[0], hi = sx->range[1];
            s->value[CP_COARSE] = (lo + hi) * 0.5f;
            field_hit_test_down(ed.field, cx, cy, LMB);
            CHECK(ed.field->pressed == s, "press grabbed the max-height slider");
            for (int i = 1; i <= 40; ++i) field_hit_test_drag(ed.field, cx - i * 10, cy);
            const float lim1 = s->value[CP_COARSE];
            CHECK(lim1 == lo || lim1 == hi, "long drag clamped at a range limit");
            field_hit_test_drag(ed.field, cx - 400 + 20, cy);   /* reverse 20 px */
            CHECK(s->value[CP_COARSE] != lim1,
                  "no hysteresis: value leaves the limit as soon as the drag reverses");
            const int xn = cx - 400 + 20;
            for (int i = 1; i <= 80; ++i) field_hit_test_drag(ed.field, xn + i * 10, cy);
            const float lim2 = s->value[CP_COARSE];
            CHECK((lim2 == lo || lim2 == hi) && lim2 != lim1,
                  "drag clamped at the opposite limit");
            field_hit_test_drag(ed.field, xn + 800 - 20, cy);   /* reverse 20 px */
            CHECK(s->value[CP_COARSE] != lim2, "no hysteresis at the opposite limit either");
            field_hit_test_up(ed.field, xn + 780, cy, LMB);
            CHECK(ed.field->pressed == nullptr, "release cleared the slider press");
        }
        ed.tg_maxh->value[CP_COARSE]    = 14.0f;
        ed.tg_feature->value[CP_COARSE] = 22.0f;
        ed.tg_seed->value[CP_COARSE]    = 424242.0f;
        ed.tg_rocks->value[CP_COARSE]   = 8.0f;
        ed.tg_gen->value[CP_COARSE] = 1.0f;    /* press */
        editor_poll_terragen(&ed);
        CHECK(ed.terragen.seed == 424242u && ed.terragen.max_height == 14.0f &&
              ed.terragen.feature == 22.0f && ed.terragen.rocks == 8u,
              "terragen sliders drove the parameters (seed=%u maxh=%.1f feat=%.1f rocks=%u)",
              ed.terragen.seed, ed.terragen.max_height, ed.terragen.feature, ed.terragen.rocks);
        for (uint32_t i = 0; i < ed.world.chunk_count; ++i) ed.world.chunks[i].dirty = true;
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count > 2000, "GENERATE extracted terrain (%llu tris over %u chunks)",
              (unsigned long long)ed.tri_count, ed.world.chunk_count);
        bool floor_solid = true;
        for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y && floor_solid; y += 7)
            for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x && floor_solid; x += 7)
                if (sfield_get_sdf(&ed.world, x, y, ed.world.bmin.z) >= 0.0f) floor_solid = false;
        CHECK(floor_solid, "GENERATE terrain covers the whole workspace floor (grid xy size)");
        /* max height respected: with maxh=14 nothing is solid at z >= 18 */
        bool high_empty = true;
        for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y && high_empty; y += 3)
            for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x && high_empty; x += 3)
                if (sfield_get_sdf(&ed.world, x, y, 18) <= 0.0f) high_empty = false;
        CHECK(high_empty, "max height respected (z >= 18 empty with maxh=14)");
        bool uniform = true;
        for (int32_t y = ed.world.bmin.y; y < ed.world.bmax.y && uniform; y += 5)
            for (int32_t x = ed.world.bmin.x; x < ed.world.bmax.x && uniform; x += 5)
                for (int32_t z = ed.world.bmin.z; z < ed.world.bmax.z && uniform; ++z)
                    if (sfield_get_sdf(&ed.world, x, y, z) < 0.0f &&
                        sfield_get_mat(&ed.world, x, y, z) != ed.terragen.material)
                        uniform = false;
        CHECK(uniform, "GENERATE terrain is one uniform material (mat %u)",
              ed.terragen.material);
        CHECK(sfield_get_sdf(&ed.world, 0, 0, ed.world.bmax.z - 1) > 0.0f,
              "GENERATE terrain leaves the top slice empty");
        ed.tg_gen->value[CP_COARSE] = 0.0f;    /* release (core toggled back) */
        editor_poll_terragen(&ed);
        CHECK(ed.world.revision > 0 && ed.tri_count > 2000,
              "GENERATE release does not fire again");
        ed.tg_clear->value[CP_COARSE] = 1.0f;  /* press CLEAR */
        editor_poll_terragen(&ed);
        editor_remesh_dirty(&ed);
        CHECK(ed.tri_count == 0, "CLEAR returns the volume to empty (%llu tris)",
              (unsigned long long)ed.tri_count);
    }

    /* LIGHTS node: handles published, docked in the left column right after
     * the texture panel on the rule grid, and the poll path drives the sun +
     * point lights (same as the windowed host: sliders -> ed.light /
     * ed.points, ADD/DEL on the rising edge) */
    {
        CHECK(ed.lt_sunx && ed.lt_suny && ed.lt_sunz && ed.lt_amb && ed.lt_sunint &&
              ed.lt_list && ed.lt_px && ed.lt_py && ed.lt_pz && ed.lt_pr && ed.lt_pg &&
              ed.lt_pb && ed.lt_pint && ed.lt_add && ed.lt_del && ed.lt_gizmo_box,
              "init.scm published the lights handles (incl. the ST_LISTVIEW light list + GIZMOS toggle)");
        /* stacking: PT sliders -> LIGHTS LIST -> GIZMOS toggle -> ADD/DEL buttons */
        {
            const int32_t pitch = (int32_t)editor_s7_uid(&ed, "ui-row-pitch");
            const uint32_t btnh = editor_s7_uid(&ed, "ui-btn-h");
            CHECK(ed.lt_gizmo_box->width == 2 * btnh && ed.lt_gizmo_box->height == 2 * btnh,
                  "GIZMOS toggle is 2x the button size (%ux%u, btn-h=%u)",
                  ed.lt_gizmo_box->width, ed.lt_gizmo_box->height, btnh);
            CHECK(g_gizmo_spr_ok && g_gizmo_spr_icon,
                  "gizmo.svg icon embedded + rasterized onto the GIZMOS toggle (no circle fallback)");
            CHECK(ed.lt_pint->bounds.b < ed.lt_list->bounds.t &&
                  ed.lt_list->bounds.b < ed.lt_gizmo_box->bounds.t &&
                  ed.lt_gizmo_box->bounds.t - ed.lt_list->bounds.b <= pitch &&
                  ed.lt_gizmo_box->bounds.b < ed.lt_add->bounds.t,
                  "list above the GIZMOS toggle above the ADD/DEL buttons (list b=%d, gizmo t=%d b=%d, add t=%d)",
                  (int)ed.lt_list->bounds.b, (int)ed.lt_gizmo_box->bounds.t,
                  (int)ed.lt_gizmo_box->bounds.b, (int)ed.lt_add->bounds.t);
            /* the GIZMOS toggle (gizmo icon) defaults to ON and drives show_gizmos */
            CHECK(ed.lt_gizmo_box->value[CP_COARSE] > 0.5f,
                  "GIZMOS toggle defaults to ON (DefaultValue: 1)");
            editor_poll_lights(&ed);
            CHECK(ed.show_gizmos, "gizmos ON after the first poll");
            ed.lt_gizmo_box->value[CP_COARSE] = 0.0f;
            editor_poll_lights(&ed);
            CHECK(!ed.show_gizmos, "GIZMOS off -> show_gizmos=false");
            ed.lt_gizmo_box->value[CP_COARSE] = 1.0f;
            editor_poll_lights(&ed);
            CHECK(ed.show_gizmos, "GIZMOS back on -> show_gizmos=true");
            draw_entity[ed.lt_list->type](ed.lt_list);   /* repaint the list into FG/TL */
            const Frame* fg = ed.field->layer[FG];
            const ltrb32u lb = ed.lt_list->bounds;
            const uint32_t corner = fg->data[(size_t)lb.t * fg->width + lb.l];
            const uint32_t midl   = fg->data[(size_t)((lb.t + lb.b) / 2) * fg->width + lb.l];
            CHECK(corner == (uint32_t)BORDER && midl == (uint32_t)BORDER,
                  "list widget has a BORDER outline on all edges (corner #%08X, mid-left #%08X)",
                  corner, midl);
            /* group labels: "SUN" one row above the sun sliders, "POINT" one row
             * above the point sliders; slider captions carry no SUN/PT prefix */
            {
                const Entity* sun_lbl = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "lt-sungrp-uid"));
                const Entity* pt_lbl  = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "lt-ptgrp-uid"));
                const Entity* sx_lbl  = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "lt-sunx-label-uid"));
                const Entity* px_lbl  = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "lt-px-label-uid"));
                const char* sun_t = sun_lbl ? ((const Textbox*)sun_lbl->extension)->text : "";
                const char* pt_t  = pt_lbl  ? ((const Textbox*)pt_lbl->extension)->text  : "";
                const char* sx_t  = sx_lbl  ? ((const Textbox*)sx_lbl->extension)->text  : "";
                const char* px_t  = px_lbl  ? ((const Textbox*)px_lbl->extension)->text  : "";
                CHECK(sun_lbl && pt_lbl && strcmp(sun_t, "SUN") == 0 && strcmp(pt_t, "POINT") == 0 &&
                      sun_lbl->bounds.t == ed.lt_sunx->bounds.t - pitch &&
                      pt_lbl->bounds.t == ed.lt_px->bounds.t - pitch,
                      "SUN/POINT group labels sit one row above their slider groups");
                CHECK(sx_lbl && px_lbl && strcmp(sx_t, "X") == 0 && strcmp(px_t, "X") == 0,
                      "slider captions are bare — sun X and point X are both \"X\"");
            }
        }
        const Node* lt = ed.lights_node;
        const uint32_t sbw2 = editor_s7_uid(&ed, "sidebar-width");
        const uint32_t sth2 = editor_s7_uid(&ed, "stats-height");
        const uint32_t tbh2 = editor_s7_uid(&ed, "toolbar-height");
        const uint32_t meh2 = editor_s7_uid(&ed, "mesh-height");
        const uint32_t txh2 = editor_s7_uid(&ed, "texture-height");
        CHECK(lt && lt->at[0].bounds.l == (int32_t)sbw2 &&
              lt->at[0].bounds.t == (int32_t)(sth2 + tbh2 + meh2 + txh2),
              "lights panel flush in the left column right after the texture panel at (%d,%d)",
              lt ? (int)lt->at[0].bounds.l : -1, lt ? (int)lt->at[0].bounds.t : -1);
        /* the panel starts showing the tuning-table sun */
        CHECK(fabsf(editor_slider_val(ed.lt_sunx) - ed.light.dx) < 1e-4f &&
              fabsf(editor_slider_val(ed.lt_amb) - ed.light.ambient) < 1e-4f,
              "sun sliders initialised from the tuning table (%.2f %.2f)",
              editor_slider_val(ed.lt_sunx), editor_slider_val(ed.lt_amb));
        /* sliders drive the sun (direction normalised) */
        const float sun_l = sqrtf(ed.light.dx * ed.light.dx + ed.light.dy * ed.light.dy +
                                  ed.light.dz * ed.light.dz);
        CHECK(fabsf(sun_l - 1.0f) < 1e-4f, "tuning sun is normalised (%.4f)", sun_l);
        editor_set_slider(ed.lt_sunx, 0.0f);
        editor_set_slider(ed.lt_suny, 0.0f);
        editor_set_slider(ed.lt_sunz, 1.0f);
        editor_set_slider(ed.lt_sunint, 2.5f);
        editor_set_slider(ed.lt_amb, 0.5f);
        editor_poll_lights(&ed);
        CHECK(fabsf(ed.light.dz - 1.0f) < 1e-4f && fabsf(ed.light.intensity - 2.5f) < 1e-4f &&
              fabsf(ed.light.ambient - 0.5f) < 1e-4f,
              "lights sliders drove the sun (dz=%.2f int=%.2f amb=%.2f)",
              ed.light.dz, ed.light.intensity, ed.light.ambient);
        /* ADD POINT appends a light and selects it; sliders edit it */
        CHECK(ed.point_count == 0, "no point lights initially");
        ed.lt_add->value[CP_COARSE] = 1.0f;    /* press */
        editor_poll_lights(&ed);
        CHECK(ed.point_count == 1, "ADD POINT appended a light (%u)", ed.point_count);
        CHECK(ed.light_sel == 0 && field_listview_selected(ed.lt_list) == 1 &&
              field_listview_count(ed.lt_list) == 2,
              "new light selected: light_sel=0, list row 1 of [Sun, Point 1] (rows=%u)",
              field_listview_count(ed.lt_list));
        /* clicking a list row drives the selection (list -> scene sync) */
        {
            const ltrb32u lb = ed.lt_list->bounds;
            const int lx = (int)((lb.l + lb.r) / 2);
            set_entity[ed.lt_list->type](ed.lt_list, lx, (int)lb.t + 5);   /* row 0 = Sun */
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == -1 && field_listview_selected(ed.lt_list) == 0,
                  "clicking list row 0 selects the sun (light_sel=%d)", ed.light_sel);
            set_entity[ed.lt_list->type](ed.lt_list, lx, (int)lb.t + (int)FIELD_LISTVIEW_ROW_H + 5);   /* row 1 = Point 1 */
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == 0 && field_listview_selected(ed.lt_list) == 1,
                  "clicking list row 1 selects Point 1 (light_sel=%d)", ed.light_sel);
        }
        editor_set_slider(ed.lt_px, 10.0f);
        editor_set_slider(ed.lt_pr, 1.0f);
        editor_set_slider(ed.lt_pg, 0.0f);
        editor_set_slider(ed.lt_pint, 2.0f);
        editor_poll_lights(&ed);
        CHECK(fabsf(ed.points[0].x - 10.0f) < 1e-4f && fabsf(ed.points[0].g) < 1e-4f &&
              fabsf(ed.points[0].intensity - 2.0f) < 1e-4f,
              "point sliders drove points[0] (x=%.1f g=%.2f int=%.2f)",
              ed.points[0].x, ed.points[0].g, ed.points[0].intensity);
        ed.lt_add->value[CP_COARSE] = 0.0f;  /* release (core toggled back) */
        editor_poll_lights(&ed);
        CHECK(ed.point_count == 1, "ADD release does not fire again");

        /* scene selection: the marker projects to its screen position */
        {
            float sx, sy;
            field_viewport_project(ed.viewport, ed.points[0].x, ed.points[0].y,
                                   ed.points[0].z, &sx, &sy);
            CHECK(editor_pick_light_marker(&ed, (int)sx, (int)sy) == 0,
                  "click on the marker picks light 0");
            CHECK(editor_pick_light_marker(&ed, (int)sx + 200, (int)sy + 200) < 0,
                  "click far from any marker picks nothing");
            editor_light_select(&ed, 0);
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == 0 && field_listview_selected(ed.lt_list) == 1,
                  "selecting sets light_sel=0 and list row 1 (scene -> list sync)");
            /* the selected marker renders solid (full alpha) at LIGHT_MARKER_R px */
            {
                editor_markers_clear(&ed);
                ed.field->repaint = true;
                field_draw_scene(ed.field);
                editor_markers_draw(&ed);
                Frame* fg = ed.field->layer[TL];   /* markers live in TL now (above the FG wire) */
                const uint32_t cxp = (uint32_t)sx, cyp = (uint32_t)sy;
                CHECK(fg->data[cyp * fg->width + cxp] == (uint32_t)GREEN,
                      "selected marker centre is solid pal-green (got %08x)",
                      fg->data[cyp * fg->width + cxp]);
                CHECK(fg->data[(cyp - LIGHT_MARKER_R) * fg->width + cxp] != 0,
                      "marker top vertex at r=%d", LIGHT_MARKER_R);
                /* up-left of the diamond is clear of the diamond AND of all 3 axes
                 * (+Z is vertical above the marker; +X/+Y slope down-right/left) */
                CHECK(fg->data[(cyp - LIGHT_MARKER_R - 2) * fg->width + (cxp - LIGHT_MARKER_R - 2)] == 0,
                      "nothing drawn beyond the marker (no white selection rect)");
                /* the 3 coordinate markers are always drawn on the field at the
                 * selected light — xform_mode is NONE here, they are not grab-only:
                 * +X pal-red, +Y pal-green, +Z pal-blue, with a dot at each tip */
                const uint32_t awant[3] = { (uint32_t)RED, (uint32_t)GREEN, (uint32_t)BLUE };
                bool axes_ok = ed.marker_valid[MARKER_SLOT_AXES];
                for (int a = 0; a < 3; ++a) {
                    float wx = ed.points[0].x, wy = ed.points[0].y, wz = ed.points[0].z;
                    if (a == 0) wx += LIGHT_AXIS_LEN;
                    else if (a == 1) wy += LIGHT_AXIS_LEN;
                    else wz += LIGHT_AXIS_LEN;
                    float txx, tyy;
                    field_viewport_project(ed.viewport, wx, wy, wz, &txx, &tyy);
                    const uint32_t px = (uint32_t)txx, py = (uint32_t)tyy;
                    const uint32_t got = (px < fg->width && py < fg->height)
                                         ? fg->data[py * fg->width + px] : 0;
                    if (got != awant[a]) {
                        printf("    axis %c tip (%u,%u) = %08x, want %08x\n",
                               "XYZ"[a], px, py, got, awant[a]);
                        axes_ok = false;
                    }
                }
                CHECK(axes_ok, "3 coordinate markers at the selected light: X=red Y=green Z=blue");
            }
            /* G grab: free move slides on the light's z plane */
            ed.last_fx = (int)sx; ed.last_fy = (int)sy;
            ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;
            const float px0 = ed.points[0].x, py0 = ed.points[0].y, pz0 = ed.points[0].z;
            editor_xform_begin(&ed, XFORM_GRAB);
            CHECK(ed.xform_mode == XFORM_GRAB, "G begins grab");
            editor_xform_motion(&ed, (int)sx + 60, (int)sy + 20);
            CHECK(fabsf(ed.points[0].x - px0) > 0.5f && fabsf(ed.points[0].z - pz0) < 1e-4f,
                  "grab moved x (%.1f -> %.1f), z locked (%.1f)",
                  px0, ed.points[0].x, ed.points[0].z);
            editor_xform_axis(&ed, 2);   /* Z constrain: mouse dy lifts */
            editor_xform_motion(&ed, (int)sx + 60, (int)sy - 50);
            CHECK(fabsf(ed.points[0].z - pz0) > 0.5f, "Z-constrained grab lifts z (%.1f -> %.1f)",
                  pz0, ed.points[0].z);
            /* regression: switching axis mid-grab must re-base at the ACTUAL
             * position — no jump back to the pre-grab spot */
            {
                const float gx = ed.points[0].x;
                ed.mouse_fx = (int)sx + 60; ed.mouse_fy = (int)sy - 50;  /* the Y press happens here */
                editor_xform_axis(&ed, 1);   /* Y */
                editor_xform_motion(&ed, (int)sx + 60, (int)sy - 50);   /* zero delta */
                CHECK(fabsf(ed.points[0].x - gx) < 1e-3f,
                      "G then Y, zero delta: x stays at the moved value (%.2f), not the pre-grab %.2f",
                      ed.points[0].x, px0);
                const float gy2 = ed.points[0].y;
                editor_xform_motion(&ed, (int)sx + 60, (int)sy - 90);
                CHECK(fabsf(ed.points[0].x - gx) < 1e-3f && fabsf(ed.points[0].y - gy2) > 0.5f,
                      "G then Y then move: x locked at %.2f, y follows the mouse (%.2f -> %.2f)",
                      gx, gy2, ed.points[0].y);
                ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;   /* restore the anchor for the next xform */
            }
            editor_xform_cancel(&ed);     /* RMB/Esc: restore */
            CHECK(ed.xform_mode == XFORM_NONE && fabsf(ed.points[0].x - px0) < 1e-4f &&
                  fabsf(ed.points[0].z - pz0) < 1e-4f,
                  "cancel restores the pre-grab position");
            /* S scale: intensity follows mouse dx */
            editor_xform_begin(&ed, XFORM_SCALE);
            editor_xform_motion(&ed, (int)sx + 40, (int)sy);
            CHECK(fabsf(ed.points[0].intensity - (2.0f + 40 * 0.05f)) < 1e-3f,
                  "scale set intensity %.2f (want %.2f)", ed.points[0].intensity, 2.0f + 40 * 0.05f);
            editor_xform_confirm(&ed);
            CHECK(ed.xform_mode == XFORM_NONE, "LMB/Enter confirms");
            /* R rotate: orbits the position around the origin (radius kept) */
            const float r0 = sqrtf(px0 * px0 + py0 * py0);
            editor_xform_begin(&ed, XFORM_ROTATE);
            editor_xform_motion(&ed, (int)sx + 63, (int)sy);
            const float r1 = sqrtf(ed.points[0].x * ed.points[0].x +
                                  ed.points[0].y * ed.points[0].y);
            CHECK(fabsf(r1 - r0) < 1e-3f &&
                  (fabsf(ed.points[0].x - px0) > 0.1f || fabsf(ed.points[0].y - py0) > 0.1f),
                  "rotate orbited the light, radius preserved (%.2f -> %.2f)", r0, r1);
            editor_xform_confirm(&ed);
            /* dedicated per-axis operations: R+X rotates about X (y,z only),
             * S+Z scales the z component only, G+X moves x only */
            {
                const float ax0 = ed.points[0].x, ay0 = ed.points[0].y, az0 = ed.points[0].z;
                const float ai0 = ed.points[0].intensity;
                ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;
                editor_xform_begin(&ed, XFORM_ROTATE);
                editor_xform_motion(&ed, (int)sx + 30, (int)sy);   /* free orbit first */
                const float rx = ed.points[0].x, ry = ed.points[0].y, rz = ed.points[0].z;
                ed.mouse_fx = (int)sx + 30; ed.mouse_fy = (int)sy;
                editor_xform_axis(&ed, 0);   /* X */
                editor_xform_motion(&ed, (int)sx + 30, (int)sy);   /* zero delta: no jump */
                CHECK(fabsf(ed.points[0].x - rx) < 1e-3f && fabsf(ed.points[0].y - ry) < 1e-3f &&
                      fabsf(ed.points[0].z - rz) < 1e-3f,
                      "R then X, zero delta: position unchanged (%.2f,%.2f,%.2f) — no jump",
                      rx, ry, rz);
                editor_xform_motion(&ed, (int)sx + 40, (int)sy);
                CHECK(fabsf(ed.points[0].x - rx) < 1e-4f &&
                      (fabsf(ed.points[0].y - ry) > 1e-3f || fabsf(ed.points[0].z - rz) > 1e-3f),
                      "R+X rotates about X: x fixed (%.2f), y/z swung (%.2f, %.2f)",
                      ed.points[0].x, ed.points[0].y, ed.points[0].z);
                editor_xform_cancel(&ed);
                CHECK(fabsf(ed.points[0].x - ax0) < 1e-4f && fabsf(ed.points[0].y - ay0) < 1e-4f &&
                      fabsf(ed.points[0].z - az0) < 1e-4f, "cancel restores after R+X");
                ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;
                editor_xform_begin(&ed, XFORM_SCALE);
                editor_xform_axis(&ed, 2);   /* Z */
                editor_xform_motion(&ed, (int)sx + 50, (int)sy);
                CHECK(fabsf(ed.points[0].z - az0 * 1.5f) < 1e-3f &&
                      fabsf(ed.points[0].x - ax0) < 1e-4f && fabsf(ed.points[0].y - ay0) < 1e-4f &&
                      fabsf(ed.points[0].intensity - ai0) < 1e-4f,
                      "S+Z scales z only (%.2f -> %.2f), x/y/intensity unchanged",
                      az0, ed.points[0].z);
                editor_xform_cancel(&ed);
                ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;
                editor_xform_begin(&ed, XFORM_GRAB);
                editor_xform_axis(&ed, 0);   /* X */
                editor_xform_motion(&ed, (int)sx + 60, (int)sy + 20);
                CHECK(fabsf(ed.points[0].x - ax0) > 0.5f &&
                      fabsf(ed.points[0].y - ay0) < 1e-4f && fabsf(ed.points[0].z - az0) < 1e-4f,
                      "G+X moves x only (%.2f -> %.2f), y/z locked", ax0, ed.points[0].x);
                editor_xform_cancel(&ed);
            }
        }

        /* the sun is a first-class transform target: gizmo pick + select,
         * R rotates its direction (stays normalised), S scales intensity */
        {
            float tx, ty, tz;
            editor_sun_tip(&ed, &tx, &ty, &tz);
            float gsx, gsy;
            field_viewport_project(ed.viewport, tx, ty, tz, &gsx, &gsy);
            CHECK(editor_pick_sun_gizmo(&ed, (int)gsx, (int)gsy),
                  "sun gizmo picks at its tip");
            CHECK(!editor_pick_sun_gizmo(&ed, (int)gsx + 200, (int)gsy + 200),
                  "far from the sun gizmo picks nothing");
            editor_sun_select(&ed);
            CHECK(ed.light_sel == -1, "selecting the sun sets light_sel = -1");
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == -1 && field_listview_selected(ed.lt_list) == 0,
                  "panel poll keeps the sun selected (list row 0 = Sun)");
            /* with the sun selected, the point marker renders at 30% opacity */
            {
                editor_markers_clear(&ed);
                ed.field->repaint = true;
                field_draw_scene(ed.field);
                editor_markers_draw(&ed);
                Frame* fg = ed.field->layer[TL];   /* markers live in TL now (above the FG wire) */
                float psx, psy;
                field_viewport_project(ed.viewport, ed.points[0].x, ed.points[0].y,
                                       ed.points[0].z, &psx, &psy);
                const uint32_t cxp = (uint32_t)psx, cyp = (uint32_t)psy;
                CHECK(fg->data[cyp * fg->width + cxp] == (uint32_t)ACCENT,
                      "unselected marker centre is solid pal-accent (got %08x)",
                      fg->data[cyp * fg->width + cxp]);
                CHECK(fg->data[(cyp - LIGHT_MARKER_R) * fg->width + cxp] != 0,
                      "unselected marker top vertex at r=%d", LIGHT_MARKER_R);
                CHECK(fg->data[(cyp - LIGHT_MARKER_R - 2) * fg->width + (cxp - LIGHT_MARKER_R - 2)] == 0,
                      "nothing drawn beyond the unselected marker");
            }
            /* with the sun selected, the axis triad is drawn at the sun gizmo
             * tip, same 3 colours — aim the sun sideways for this check so the
             * tip + axes project on-screen (straight up puts them off-frame) */
            {
                const float sdx = ed.light.dx, sdy = ed.light.dy, sdz = ed.light.dz;
                ed.light.dx = 1.0f; ed.light.dy = 0.0f; ed.light.dz = 0.0f;
                float stx, sty, stz;
                editor_sun_tip(&ed, &stx, &sty, &stz);
                editor_markers_clear(&ed);
                ed.field->repaint = true;
                field_draw_scene(ed.field);
                editor_markers_draw(&ed);
                ed.light.dx = sdx; ed.light.dy = sdy; ed.light.dz = sdz;
                Frame* fg = ed.field->layer[TL]   /* markers live in TL now */;
                const uint32_t swant[3] = { (uint32_t)RED, (uint32_t)GREEN, (uint32_t)BLUE };
                bool saxes_ok = ed.marker_valid[MARKER_SLOT_AXES];
                for (int a = 0; a < 3; ++a) {
                    float wx = stx, wy = sty, wz = stz;
                    if (a == 0) wx += LIGHT_AXIS_LEN;
                    else if (a == 1) wy += LIGHT_AXIS_LEN;
                    else wz += LIGHT_AXIS_LEN;
                    float axx, ayy;
                    field_viewport_project(ed.viewport, wx, wy, wz, &axx, &ayy);
                    const uint32_t px = (uint32_t)axx, py = (uint32_t)ayy;
                    const uint32_t got = (px < fg->width && py < fg->height)
                                         ? fg->data[py * fg->width + px] : 0;
                    if (got != swant[a]) {
                        printf("    sun axis %c tip (%u,%u) = %08x, want %08x\n",
                               "XYZ"[a], px, py, got, swant[a]);
                        saxes_ok = false;
                    }
                }
                CHECK(saxes_ok, "axis triad follows the selection (sun tip when the sun is selected)");
            }
            const float dx0 = ed.light.dx, dy0 = ed.light.dy, dz0 = ed.light.dz;
            const float di0 = ed.light.intensity;
            ed.mouse_fx = (int)gsx; ed.mouse_fy = (int)gsy;
            editor_xform_begin(&ed, XFORM_ROTATE);
            CHECK(ed.xform_mode == XFORM_ROTATE, "R begins a sun rotate");
            editor_xform_motion(&ed, (int)gsx + 60, (int)gsy - 20);
            const float l1 = sqrtf(ed.light.dx * ed.light.dx + ed.light.dy * ed.light.dy +
                                   ed.light.dz * ed.light.dz);
            CHECK(fabsf(l1 - 1.0f) < 1e-3f, "rotated sun direction stays normalised (%.4f)", l1);
            CHECK(fabsf(ed.light.dx - dx0) > 1e-3f || fabsf(ed.light.dy - dy0) > 1e-3f ||
                  fabsf(ed.light.dz - dz0) > 1e-3f,
                  "R rotated the sun (%.2f,%.2f,%.2f -> %.2f,%.2f,%.2f)",
                  dx0, dy0, dz0, ed.light.dx, ed.light.dy, ed.light.dz);
            CHECK(fabsf(editor_slider_val(ed.lt_sunx) - ed.light.dx) < 1e-4f,
                  "X slider of the SUN group synced to the rotated direction");
            editor_xform_cancel(&ed);
            CHECK(fabsf(ed.light.dx - dx0) < 1e-4f && fabsf(ed.light.dz - dz0) < 1e-4f,
                  "cancel restores the sun direction");
            editor_xform_begin(&ed, XFORM_SCALE);
            editor_xform_motion(&ed, (int)gsx + 20, (int)gsy);
            CHECK(fabsf(ed.light.intensity - (di0 + 20 * 0.05f)) < 1e-3f,
                  "S scales the sun intensity (%.2f)", ed.light.intensity);
            editor_xform_confirm(&ed);
            CHECK(ed.xform_mode == XFORM_NONE, "confirm ends the sun xform");
            /* S+X on the sun: dedicated scale of the direction's x component
             * (factor 1+dx*0.01), renormalised; intensity untouched */
            {
                ed.light.dx = 0.6f; ed.light.dy = 0.0f; ed.light.dz = 0.8f;   /* normalised */
                const float sdx = ed.light.dx, sdy = ed.light.dy, sdz = ed.light.dz;
                const float si0 = ed.light.intensity;
                editor_xform_begin(&ed, XFORM_SCALE);
                editor_xform_axis(&ed, 0);
                editor_xform_motion(&ed, (int)gsx + 50, (int)gsy);
                const float f = 1.5f;
                const float l = sqrtf(sdx * sdx * f * f + sdy * sdy + sdz * sdz);
                const float l1 = sqrtf(ed.light.dx * ed.light.dx + ed.light.dy * ed.light.dy +
                                       ed.light.dz * ed.light.dz);
                CHECK(fabsf(ed.light.dx - sdx * f / l) < 1e-4f && fabsf(l1 - 1.0f) < 1e-4f &&
                      fabsf(ed.light.intensity - si0) < 1e-4f,
                      "S+X scaled the sun direction x-component and renormalised (dx %.3f -> %.3f)",
                      sdx, ed.light.dx);
                editor_xform_cancel(&ed);
                CHECK(fabsf(ed.light.dx - sdx) < 1e-4f && fabsf(ed.light.dz - sdz) < 1e-4f,
                      "cancel restores the sun direction after S+X");
            }
            /* restore the panel state for the later checks */
            editor_set_slider(ed.lt_sunx, dx0);
            editor_set_slider(ed.lt_suny, dy0);
            editor_set_slider(ed.lt_sunz, dz0);
            editor_set_slider(ed.lt_sunint, di0);
            editor_poll_lights(&ed);
            editor_light_select(&ed, 0);
        }

        /* regression: an axis triad projecting partly off-frame must still
         * clear — field_draw_ltrb_f iterates uint32 bounds, so an unclamped
         * negative stamp edge wraps to a huge value and the clear loop never
         * runs, leaving duplicated lines on screen during view drags */
        {
            const EditorPointLight saved = ed.points[0];
            editor_light_select(&ed, 0);
            field_viewport_hover_clear(ed.viewport);
            /* lift the light just above the top edge: sy(wz) = sy0 - wz*ES*zoom */
            ViewTrig vt;
            field_viewport_trig(ed.viewport, &vt);
            float sx0, sy0;
            field_viewport_project(ed.viewport, ed.points[0].x, ed.points[0].y, 0.0f, &sx0, &sy0);
            float wz = sy0 > -2.0f ? (sy0 + 2.0f) / (VP_ES * vt.zoom) : ed.points[0].z;
            if (wz < 0.0f) wz = 0.0f;
            ed.points[0].z = wz;
            editor_markers_clear(&ed);
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            Frame* fg = ed.field->layer[TL]   /* markers live in TL now */;
            const ltrb32u sr = ed.marker_rects[MARKER_SLOT_AXES];
            CHECK(ed.marker_valid[MARKER_SLOT_AXES] &&
                  sr.l < fg->width && sr.t < fg->height &&
                  sr.r < fg->width && sr.b < fg->height,
                  "axis stamp rect clamped to the frame (l=%u t=%u r=%u b=%u in %ux%u)",
                  sr.l, sr.t, sr.r, sr.b, fg->width, fg->height);
            /* find an on-screen X-axis (red-dominant) pixel inside the stamp */
            uint32_t ppx = 0, ppy = 0;
            bool found = false;
            for (uint32_t y = sr.t; y <= sr.b && !found; ++y)
                for (uint32_t x = sr.l; x <= sr.r; ++x) {
                    const uint32_t p = fg->data[y * fg->width + x];
                    const uint32_t rr = (p >> 24) & 0xFF, gg = (p >> 16) & 0xFF, bb = (p >> 8) & 0xFF;
                    if (rr > 0x40 && rr > gg && rr > bb) { ppx = x; ppy = y; found = true; break; }
                }
            CHECK(found, "off-frame-origin triad drew on-screen X-axis pixels (origin sy=%.1f)",
                  sy0 - wz * VP_ES * vt.zoom);
            if (found) {
                const uint32_t was = fg->data[ppy * fg->width + ppx];
                editor_markers_clear(&ed);
                CHECK(fg->data[ppy * fg->width + ppx] == 0,
                      "markers_clear erases the off-frame triad stamp (was %08x at %u,%u) — no traces on rotate",
                      was, ppx, ppy);
            }
            /* leave the field clean at the restored position */
            ed.points[0] = saved;
            editor_markers_clear(&ed);
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
        }

        /* regression (hang): a triad dragged ENTIRELY beyond the frame border
         * must get a canonical empty stamp — pre-fix the negative edge wrapped to
         * ~2^32 and the next markers_clear spun forever in field_draw_ltrb_f */
        {
            const EditorPointLight saved = ed.points[0];
            editor_light_select(&ed, 0);
            field_viewport_hover_clear(ed.viewport);
            ViewTrig vt;
            field_viewport_trig(ed.viewport, &vt);
            float sx0, sy0;
            field_viewport_project(ed.viewport, ed.points[0].x, ed.points[0].y, 0.0f, &sx0, &sy0);
            ed.points[0].z = (sy0 + 200.0f) / (VP_ES * vt.zoom);   /* origin ~200px above the top edge */
            editor_markers_clear(&ed);
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            const ltrb32u sr = ed.marker_rects[MARKER_SLOT_AXES];
            CHECK(ed.marker_valid[MARKER_SLOT_AXES] && (sr.l > sr.r || sr.t > sr.b),
                  "fully off-screen triad gets an empty stamp (l=%u t=%u r=%u b=%u)",
                  sr.l, sr.t, sr.r, sr.b);
            editor_markers_clear(&ed);   /* must return immediately — pre-fix this hung */
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            ed.points[0] = saved;
            editor_markers_clear(&ed);
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
        }

        /* view drags (regression: cursor_at must not zero the drag deltas)
         * and Blender-style marker selection with LMB AND RMB */
        {
            auto ext = (Viewport*)ed.viewport->extension;
            const float rot0 = ext->rot, panx0 = ext->pan_x, pany0 = ext->pan_y, zoom0 = ext->zoom;
            float msx, msy;
            field_viewport_project(ed.viewport, ed.points[0].x, ed.points[0].y,
                                   ed.points[0].z, &msx, &msy);
            const int px = (int)msx, py = (int)msy;
            /* away from the marker and from the panels (the left-docked stack
             * top-left ends with the terragen panel; the right half of the
             * window is all viewport): pick x right of the panel column and
             * below the marker, clamped into the window */
            const Node* lt = ed.terragen_node;
            const int lt_bottom = lt ? lt->at[0].bounds.b : 0;
            const int farx = px > 640 ? 400 : 900;
            int fary = lt_bottom + 60 > 260 ? lt_bottom + 60 : 260;
            if (fary > (int)h - 20) fary = (int)h / 2;
            const uint64_t rev0 = ed.world.revision;
            editor_press(&ed, px, py, RMB, 0);
            CHECK(ed.light_sel == 0 && ed.drag_mode == DRAG_NONE && ed.world.revision == rev0,
                  "RMB on the marker selects the light (no carve)");
            editor_release(&ed, px, py, RMB);
            editor_press(&ed, px, py, LMB, 0);
            CHECK(ed.light_sel == 0 && ed.drag_mode == DRAG_NONE && ed.world.revision == rev0,
                  "LMB on the marker selects the light (no paint)");
            editor_release(&ed, px, py, LMB);
            /* RMB is selection-only: on empty viewport it must not draw, even
             * while the cursor moves with the button held */
            editor_press(&ed, farx, fary, RMB, 0);
            CHECK(ed.drag_mode == DRAG_NONE && !ed.painting && ed.world.revision == rev0,
                  "RMB on empty viewport starts no paint (selection only)");
            ed.last_fx = farx; ed.last_fy = fary;
            editor_cursor_at(&ed, farx + 30, fary + 10);
            CHECK(ed.world.revision == rev0 && !ed.painting && ed.drag_mode == DRAG_NONE,
                  "RMB held + moved: still no drawing (world revision unchanged)");
            editor_release(&ed, farx + 30, fary + 10, RMB);
            editor_press(&ed, farx, fary, MMB, 0);
            CHECK(ed.drag_mode == DRAG_PAN, "MMB starts a pan drag");
            ed.last_fx = farx; ed.last_fy = fary;
            editor_cursor_at(&ed, farx + 30, fary + 10);
            CHECK(fabsf(ext->pan_x - (panx0 + 30.0f)) < 1e-3f &&
                  fabsf(ext->pan_y - (pany0 + 10.0f)) < 1e-3f,
                  "pan drag applied the cursor delta (pan %.1f,%.1f)", ext->pan_x, ext->pan_y);
            editor_release(&ed, farx + 30, fary + 10, MMB);
            editor_press(&ed, farx, fary, LMB, SDL_KMOD_ALT);
            CHECK(ed.drag_mode == DRAG_ROTATE, "ALT+LMB starts a rotate drag");
            ed.last_fx = farx; ed.last_fy = fary;
            editor_cursor_at(&ed, farx + 50, fary);
            CHECK(fabsf(ext->rot - (rot0 + 0.5f)) < 1e-3f, "rotate drag applied delta (rot %.3f)", ext->rot);
            editor_release(&ed, farx + 50, fary, LMB);
            editor_press(&ed, farx, fary, LMB, SDL_KMOD_SHIFT);
            CHECK(ed.drag_mode == DRAG_SCALE, "SHIFT+LMB starts a zoom drag");
            ed.last_fx = farx; ed.last_fy = fary;
            editor_cursor_at(&ed, farx, fary - 50);
            CHECK(fabsf(ext->zoom - zoom0 * expf(0.2f)) < 1e-3f, "zoom drag applied delta (zoom %.3f)", ext->zoom);
            editor_release(&ed, farx, fary - 50, LMB);
            ext->rot = rot0; ext->pan_x = panx0; ext->pan_y = pany0; ext->zoom = zoom0;
            ed.drag_mode = DRAG_NONE;
            ed.painting = false;
        }
        ed.lt_del->value[CP_COARSE] = 1.0f;  /* press DEL */
        editor_poll_lights(&ed);
        CHECK(ed.point_count == 0, "DEL POINT removed the selected light");
        ed.lt_del->value[CP_COARSE] = 0.0f;
        editor_poll_lights(&ed);
        /* restore the tuning sun for the capture below */
        editor_read_tuning(&ed);
        editor_set_slider(ed.lt_sunx, ed.light.dx);
        editor_set_slider(ed.lt_suny, ed.light.dy);
        editor_set_slider(ed.lt_sunz, ed.light.dz);
        editor_set_slider(ed.lt_amb, ed.light.ambient);
        editor_set_slider(ed.lt_sunint, ed.light.intensity);
        editor_poll_lights(&ed);

        /* regression: two lights at the same spot — RMB-select the first, move
         * it, then RMB-select the second: the second must NOT be teleported by
         * stale panel sliders (its marker/gizmo must stay where it was) */
        {
            ed.lt_add->value[CP_COARSE] = 1.0f;    /* ADD POINT #1 */
            editor_poll_lights(&ed);
            ed.lt_add->value[CP_COARSE] = 0.0f;
            editor_poll_lights(&ed);
            ed.lt_add->value[CP_COARSE] = 1.0f;    /* ADD POINT #2 (same spot) */
            editor_poll_lights(&ed);
            ed.lt_add->value[CP_COARSE] = 0.0f;
            editor_poll_lights(&ed);
            CHECK(ed.point_count == 2 && ed.light_sel == 1,
                  "two ADD POINTs appended at the same spot (count=%u, sel=%d)",
                  ed.point_count, ed.light_sel);
            float sx, sy;
            field_viewport_project(ed.viewport, ed.points[1].x, ed.points[1].y,
                                   ed.points[1].z, &sx, &sy);
            CHECK(editor_pick_light_marker(&ed, (int)sx, (int)sy) == 0,
                  "overlapping markers: the pick returns the first light");
            editor_light_select(&ed, 0);           /* RMB on the overlap */
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == 0, "RMB on the overlap selects light 0");
            ed.mouse_fx = (int)sx; ed.mouse_fy = (int)sy;
            editor_xform_begin(&ed, XFORM_GRAB);   /* G + move + confirm */
            editor_xform_motion(&ed, (int)sx + 80, (int)sy + 30);
            editor_xform_confirm(&ed);
            const float moved_x = ed.points[0].x;
            CHECK(fabsf(moved_x - ed.points[1].x) > 1.0f,
                  "light 0 moved away (x=%.1f, light 1 x=%.1f)", moved_x, ed.points[1].x);
            editor_poll_lights(&ed);
            CHECK(fabsf(ed.points[0].x - moved_x) < 1e-3f,
                  "poll does not clobber the moved light 0 (x=%.1f)", ed.points[0].x);
            CHECK(editor_pick_light_marker(&ed, (int)sx, (int)sy) == 1,
                  "pick at the original spot now returns light 1");
            editor_light_select(&ed, 1);           /* RMB on light 1's marker */
            editor_poll_lights(&ed);
            CHECK(ed.light_sel == 1 && field_listview_selected(ed.lt_list) == 2,
                  "RMB selects light 1 (list row 2)");
            CHECK(fabsf(ed.points[1].x) < 1e-3f && fabsf(ed.points[1].z - 24.0f) < 1e-3f,
                  "light 1 NOT teleported by stale sliders (pos %.1f,%.1f,%.1f)",
                  ed.points[1].x, ed.points[1].y, ed.points[1].z);
            CHECK(fabsf(editor_slider_val(ed.lt_px) - ed.points[1].x) < 1e-4f,
                  "panel sliders refreshed to the newly selected light (px=%.1f)",
                  editor_slider_val(ed.lt_px));
            editor_markers_clear(&ed);
            ed.field->repaint = true;
            field_draw_scene(ed.field);
            editor_markers_draw(&ed);
            CHECK(ed.marker_valid[1] && ed.marker_valid[MARKER_SLOT_AXES],
                  "marker + axis gizmo drawn for light 1 after selecting it");
        }
    }

    for (uint32_t i = 0; i < ed.mesh_cap; ++i) free(ed.meshes[i].v);
    free(ed.meshes);
    free(ed.mesh_aabb);
    free(g_sw_zbuf);
    g_sw_zbuf = nullptr;
    snets_ctx_free(&ed.snctx);
    dcon_ctx_free(&ed.dconctx);
    sfield_free(&ed.world);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);

    LOOM_ERR("[headless] %s (%d failures)\n", g_fail_count ? "FAILED" : "ALL PASS", g_fail_count);
    if (g_fail_count) rc = 1;
    return rc;
}
