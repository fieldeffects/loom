/**
 * @file editor/editor.h
 * @brief loom voxel editor — application glue.
 *
 * The editor is a field-library application: the whole UI (a fullscreen voxel
 * viewport node + a toolbar node) is declared in s7 — editor/common.scm
 * (helpers), one .scm per node type (viewport.scm, toolbar.scm), and the
 * entry point editor/init.scm — and built through the field s7 bindings
 * (field/field_s7.h: load-module / place-node), the same convention as old
 * loom's modules/*.scm. See docs/gui.md. The window is
 * a GLFW host with the field GPU backend (field/backend/) that uploads the
 * field layers as textures. Input events are forwarded to the field input
 * API; clicks that land on the viewport entity are additionally picked
 * against the viewport's per-pixel buffer (editor/viewport.h):
 *
 *     LMB — add a voxel on the picked face (or on the z = 0 ground plane)
 *     RMB — delete the picked voxel
 * While a paint button is held (drag), edits stay on the z plane captured at
 * the press, so dragging never changes z.
 *
 * The voxel world itself is editor/voxel.h (chunked, authoritative; edits go
 * straight to it — rendering is a derived view).
 *
 * Single-threaded SDL3 host loop (unlike the old synth's two-thread
 * field_glfw.h): pump SDL events → field_new_frame → field_draw_scene →
 * upload dirty layers → render. Rendering happens only when field->repaint.
 *
 * Run modes (main.c):
 *     loom                — interactive editor window
 *     loom --headless     — no window: build the UI, run voxel/pick/render
 *                           self-tests, dump a composited frame to PPM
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
#include "voxel.h"
#include "viewport.h"
#include "splat_gpu.h"   /* no-op unless LOOM_RENDERER_VULKAN */
#include "prof.h"        /* TracyC zones (no-op unless LOOM_TRACY) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The editor layout, declared in s7 and evaluated by editor_build_ui:
 *   common.scm   — shared helpers (sector macro, …)
 *   viewport.scm, toolbar.scm — one file per node type (<prefix>-descriptor)
 *   init.scm     — entry point: load-module + place-node per node
 * Same convention as old loom's modules/*.scm + patches/init.scm.
 * See docs/gui.md. */
static const char editor_common_scm[] = {
    #embed "common.scm"
    , 0
};
static const char editor_viewport_scm[] = {
    #embed "viewport.scm"
    , 0
};
static const char editor_toolbar_scm[] = {
    #embed "toolbar.scm"
    , 0
};
static const char editor_init_scm[] = {
    #embed "init.scm"
    , 0
};

/* Renderer layer slots (compositing order) — map to the backend's textures. */
enum {
    R_LAYER_BG = 0,
    R_LAYER_NG = 1,
    R_LAYER_FG = 2,
    R_LAYER_TL = 3,
    R_LAYER_ST = 4,
};

/** @brief Default window size. */
#define EDITOR_WIDTH  1280
#define EDITOR_HEIGHT 720

/** @brief The editor application state. */
typedef struct {
    Field*      field;
    s7_scheme*  s7;               ///< Scheme interpreter that built the UI.
    VoxelWorld  world;
    Node*       viewport_node;     ///< Filled from init.scm's editor-viewport-node.
    Entity*     viewport;         ///< Viewport entity (uid: editor-viewport-uid).
    Entity*     fps_box;          ///< Toolbar FPS readout (uid: editor-fps-uid).
    Entity*     splat_box;       ///< Toolbar "gaussian splats" checkbox (uid: editor-splat-uid).
    Entity*     blur_box;        ///< Toolbar "BLUR" slider (uid: editor-blur-uid).
    float       splat_blur;      ///< Last blur value applied to the splat cache.
    uint32_t    viewport_type;

    SplatCache  splats;            ///< Render-only Gaussian-splat cache over `world`.
    uint32_t    splat_dispatched_rev;  ///< splat cache revision last sent to the GPU
    bool        splat_mode;        ///< Checkbox: render the world as soft 3D Gaussians.
    bool        splat_gpu_ok;      ///< Host has a GPU compute path for splats (Vulkan).
#if defined(LOOM_RENDERER_VULKAN)
    SplatGpu    splat_gpu;
#endif

    SDL_Window*     window;
    bool            quit;
    RendererContext renderer;

    bool        painting;      ///< LMB/RMB held down on the viewport (paint mode).
    uint32_t    paint_button;  ///< Which button is painting (LMB / RMB).
    int32_t     paint_z;       ///< Z plane locked at button press; drags paint on it.

    /** @brief Drag modes — what a held mouse button does on the viewport. */
    enum {
        DRAG_NONE = 0,
        DRAG_PAINT,            ///< LMB/RMB — add/delete voxels
        DRAG_ROTATE,           ///< ALT + LMB — rotate the scene
        DRAG_SCALE,            ///< SHIFT + LMB — scale the scene
        DRAG_PAN,              ///< MMB — move around
    };
    int      drag_mode;        ///< Active DRAG_* while a button is held.
    uint32_t drag_button;       ///< The button that started the drag.
    int      last_fx, last_fy; ///< Previous cursor position (field coords, for deltas).

    bool        input_dirty;  ///< An input callback fired since the last frame.

    uint32_t    pending_w;    ///< Pending framebuffer resize (0 = none).
    uint32_t    pending_h;
} Editor;

/* --- UI construction --------------------------------------------------------- */

/** @brief Read an integer variable published by init.scm. */
[[nodiscard]] static uint32_t editor_s7_uid(const Editor* restrict ed, const char* name) {
    s7_pointer v = s7_name_to_value(ed->s7, name);
    return s7_is_integer(v) ? (uint32_t)s7_integer(v) : 0;
}

/** @brief Create the field, then build the whole editor UI from s7:
 *         editor/common.scm + one script per node type + editor/init.scm
 *         (which calls load-module/place-node for the viewport and toolbar).
 *         Afterwards the host grabs the node and entity handles it needs
 *         from the variables init.scm publishes. */
static void editor_build_ui(Editor* restrict ed, uint32_t w, uint32_t h) {
    Field* f = fieldCreateField(0, 0, w, h, 8, ROOT);
    ed->field = f;
    ed->viewport_type = field_viewport_register(f);
    field_viewport_bind_world(&ed->world);

    s7_scheme* s7 = s7_init();
    ed->s7 = s7;
    field_s7_bind(s7, f);   /* *field*, constants, create-node / place-node / load-module / … */
    /* The viewport plugin sector type + the window size, for init.scm. */
    s7_define_variable(s7, "ST_VIEWPORT",     s7_make_integer(s7, (s7_int)ed->viewport_type));
    s7_define_variable(s7, "*editor-width*",  s7_make_integer(s7, (s7_int)w));
    s7_define_variable(s7, "*editor-height*", s7_make_integer(s7, (s7_int)h));

    /* Load the layout scripts in dependency order: helpers, node types, entry. */
    static const struct { const char* name; const char* src; s7_int bytes; } scm_files[] = {
        { "editor/common.scm",   editor_common_scm,   (s7_int)(sizeof(editor_common_scm) - 1)   },
        { "editor/viewport.scm", editor_viewport_scm, (s7_int)(sizeof(editor_viewport_scm) - 1) },
        { "editor/toolbar.scm",  editor_toolbar_scm,  (s7_int)(sizeof(editor_toolbar_scm) - 1)  },
        { "editor/init.scm",     editor_init_scm,     (s7_int)(sizeof(editor_init_scm) - 1)     },
    };
    for (size_t i = 0; i < sizeof(scm_files) / sizeof(scm_files[0]); ++i) {
        printf("[editor] loading %s (%lld bytes)\n", scm_files[i].name, (long long)scm_files[i].bytes);
        s7_load_c_string(s7, scm_files[i].src, scm_files[i].bytes);
    }

    /* Fetch the handles the host drives directly. */
    s7_pointer vn = s7_name_to_value(s7, "editor-viewport-node");
    ed->viewport_node = s7_is_c_pointer(vn) ? (Node*)s7_c_pointer(vn) : nullptr;
    ed->viewport      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-viewport-uid"));
    ed->fps_box       = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-fps-uid"));
    ed->splat_box     = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-splat-uid"));
    ed->blur_box      = field_find_entity_by_id(f, editor_s7_uid(ed, "editor-blur-uid"));
    if (!ed->viewport_node || !ed->viewport || !ed->fps_box || !ed->splat_box || !ed->blur_box)
        fprintf(stderr, "[editor] init.scm did not publish the expected handles "
                        "(node=%p viewport=%p fps=%p splat=%p blur=%p)\n",
                (void*)ed->viewport_node, (void*)ed->viewport, (void*)ed->fps_box,
                (void*)ed->splat_box, (void*)ed->blur_box);

    /* Render-only Gaussian-splat cache over the authoritative voxel world
     * (regenerated per dirty chunk; physics/mutations never see it). */
    splat_cache_init(&ed->splats, &ed->world);
    ed->splats.palette = field_viewport_palette;
    ed->splats.blur   = 1.0f;
    ed->splat_blur    = 1.0f;
    if (ed->viewport)
        field_viewport_set_splat(ed->viewport, &ed->splats, false, false);

    /* Normalise the viewport entity's bounds r/b (inclusive) — see viewport.h. */
    if (ed->viewport) field_viewport_set_size(ed->viewport, w, h);
}

/* --- editing ------------------------------------------------------------------ */

/** @brief Is a cell inside the viewport's edit bounds? */
[[nodiscard]] static inline bool editor_in_bounds(const Editor* restrict ed, VoxelCoord c) {
    auto ext = (const Viewport*)ed->viewport->extension;
    return c.x >= ext->bx0 && c.x < ext->bx1 &&
           c.y >= ext->by0 && c.y < ext->by1 &&
           c.z >= ext->bz0 && c.z < ext->bz1;
}

/** @brief Add a voxel at a cell (bounds-checked) and request a repaint. */
static void editor_add_cell(Editor* restrict ed, VoxelCoord t) {
    if (editor_in_bounds(ed, t) && !voxel_occupied(&ed->world, t.x, t.y, t.z))
        voxel_set(&ed->world, t.x, t.y, t.z, 1);
    ed->viewport->repaint = true;
    ed->field->repaint = true;
}

/** @brief Delete the voxel at a cell (bounds-checked) and request a repaint. */
static void editor_delete_cell(Editor* restrict ed, VoxelCoord c) {
    if (editor_in_bounds(ed, c))
        voxel_set(&ed->world, c.x, c.y, c.z, 0);
    ed->viewport->repaint = true;
    ed->field->repaint = true;
}

/** @brief LMB press: add a voxel at the picked face, or on the ground plane,
 *         and lock the drag's z plane to the target's z. */
static void editor_add_at(Editor* restrict ed, int x, int y) {
    Entity* vp = ed->viewport;
    VoxelCoord cell;
    int face = -1;
    VoxelCoord target;
    if (field_viewport_pick(vp, x, y, &cell, &face)) {
        VoxelCoord off = field_viewport_face_offset(face);
        target = (VoxelCoord){ cell.x + off.x, cell.y + off.y, cell.z + off.z };
    } else {
        target = field_viewport_pick_ground(vp, x, y);
    }
    ed->paint_z = target.z;
    editor_add_cell(ed, target);
}

/** @brief RMB press: delete the picked voxel and lock the drag's z plane to
 *         the picked cell (ground plane when the press hits empty space). */
static void editor_delete_at(Editor* restrict ed, int x, int y) {
    Entity* vp = ed->viewport;
    VoxelCoord cell;
    int face = -1;
    if (field_viewport_pick(vp, x, y, &cell, &face)) {
        ed->paint_z = cell.z;
        editor_delete_cell(ed, cell);
    } else {
        ed->paint_z = field_viewport_pick_ground(vp, x, y).z;
        vp->repaint = true;
        ed->field->repaint = true;
    }
}

/** @brief Apply the current paint button at a screen position during a drag.
 *         The target is the inverse projection onto the z plane locked at
 *         button press, so the drag edits cells at a constant z. */
/** @brief Apply the current paint button at a locked-plane target cell. */
static void editor_apply_paint_at(Editor* restrict ed, VoxelCoord target) {
    LOOM_ZONE("drag:paint");
    if (ed->paint_button == RMB)      editor_delete_cell(ed, target);
    else if (ed->paint_button == LMB) editor_add_cell(ed, target);
    LOOM_ZONE_END();
}

/** @brief Poll the toolbar "gaussian splats" checkbox and apply a mode change:
 *         switch the viewport between hard voxel faces and the soft Gaussian
 *         cloud (render-only; the voxel world stays authoritative). */
static void editor_poll_splat(Editor* restrict ed) {
    if (!ed->splat_box) return;
    const bool want = ed->splat_box->value[CP_COARSE] > 0.5f;
    if (want == ed->splat_mode) return;
    ed->splat_mode = want;
    if (ed->viewport)
        field_viewport_set_splat(ed->viewport, &ed->splats, want, ed->splat_gpu_ok);
    fprintf(stderr, "[editor] render mode: %s\n",
            want ? "GAUSSIAN SPLATS (soft cloud)" : "voxel faces");
}

/** @brief Poll the toolbar "BLUR" slider and apply it as the splat semi-axis
 *         multiplier. Blur is applied at projection time (SplatView.blur),
 *         so changing it only re-projects the splats — no chunk rebuild. */
static void editor_poll_blur(Editor* restrict ed) {
    if (!ed->blur_box) return;
    const float v = ed->blur_box->value[CP_COARSE] + ed->blur_box->value[CP_FINE];
    if (v == ed->splat_blur) return;
    ed->splat_blur   = v;
    ed->splats.blur  = v;
    /* blur only matters for the splat render path; force a full draw there
     * so the view/blur memcmp in splat_render_build re-fires */
    if (ed->splat_mode && ed->viewport)
        field_viewport_invalidate(ed->viewport);
}

/** @brief Is the screen point over the viewport entity (not over a panel)? */
[[nodiscard]] static inline bool editor_over_viewport(const Editor* restrict ed, int x, int y) {
    const Field* f = ed->field;
    return field_frame_get(f->layer[SC], (uint32_t)x, (uint32_t)y) == ed->viewport->index &&
           field_frame_get(f->layer[SN], (uint32_t)x, (uint32_t)y) == ed->viewport_node->index;
}

/* --- input --------------------------------------------------------------------- */

/** @brief Map a cursor position from window (logical) coords to field
 *  (framebuffer pixel) coords. The field layers are framebuffer-sized
 *  (SDL_GetWindowSizeInPixels); SDL mouse events are window-relative, so the
 *  ratio scales correctly on HiDPI/scaled displays. */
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

/** @brief Apply a view-transform drag (rotate / scale / pan) by the cursor
 *         delta since the last event. */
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

/** @brief Cursor logic in field coords (shared by the SDL event handler and
 *         the LOOM_TEST_WIGGLE debug hook). */
static void editor_cursor_at(Editor* restrict ed, int fx, int fy) {
    LOOM_ZONE("cursor_at");
    Field* f = ed->field;
    ed->input_dirty = true;
    /* f->drag is only set for MOVEABLE entities; controls (sliders, …) keep
     * f->pressed set instead — route held-button motion to the drag handler
     * whenever anything is pressed, so slider drags reach field_set_slider
     * (drag_entity[ST_SLIDER]); plugin types default to field_drag_none. */
    if (f->drag || f->pressed)
        field_hit_test_drag(f, fx, fy);
    else
        field_hit_test(f, fx, fy);
    if (editor_over_viewport(ed, fx, fy)) {
        if (ed->drag_mode == DRAG_PAINT) {
            /* one inverse projection per event — the same target drives both
             * the edit and the cursor (was: two pick_plane calls per event) */
            const VoxelCoord target = field_viewport_pick_plane(ed->viewport, fx, fy, ed->paint_z);
            editor_apply_paint_at(ed, target);                       /* drag-paint */
            field_viewport_set_hover(ed->viewport, true, target, -1); /* cursor at the target */
        } else if (ed->drag_mode != DRAG_NONE) {
            editor_apply_view_drag(ed, fx, fy);          /* rotate/scale/pan */
            /* the pick buffer is stale until the redraw this drag triggers,
             * so don't hover from it — the cursor reappears on the next move */
            field_viewport_hover_clear(ed->viewport);
        } else
            field_viewport_hover(ed->viewport, fx, fy);   /* selection cursor */
    } else {
        field_viewport_hover_clear(ed->viewport);         /* off the viewport: no cursor */
    }
    ed->last_fx = fx;
    ed->last_fy = fy;
    LOOM_ZONE_END();
}

static void editor_press(Editor* restrict ed, int x, int y, uint32_t bm, SDL_Keymod mods) {
    Field* f = ed->field;
    const uint32_t sc = field_frame_get(f->layer[SC], (uint32_t)x, (uint32_t)y);
    const uint32_t sn = field_frame_get(f->layer[SN], (uint32_t)x, (uint32_t)y);
    field_hit_test_down(f, x, y, bm);
    if (f->pressed == ed->viewport) {
        ed->last_fx = x;
        ed->last_fy = y;
        ed->drag_button = bm;
        if (bm == MMB)                                          ed->drag_mode = DRAG_PAN;
        else if (bm == LMB && (mods & SDL_KMOD_ALT))            ed->drag_mode = DRAG_ROTATE;
        else if (bm == LMB && (mods & SDL_KMOD_SHIFT))          ed->drag_mode = DRAG_SCALE;
        else if (bm == LMB || bm == RMB) {
            ed->drag_mode = DRAG_PAINT;
            ed->painting = true;
            ed->paint_button = bm;
            if (bm == RMB) editor_delete_at(ed, x, y);   /* press edit + lock paint_z */
            else           editor_add_at(ed, x, y);
            field_viewport_hover_plane(ed->viewport, x, y, ed->paint_z);  /* cursor at press */
        }
    }
    fprintf(stderr, "[input] press bm=%u at %d,%d SC=%u SN=%u pressed_vp=%d mode=%d occupied=%llu field=%ux%u vp=%ux%u\n",
            bm, x, y, sc, sn, f->pressed == ed->viewport, ed->drag_mode,
            (unsigned long long)voxel_occupied_count(&ed->world),
            f->width, f->height, ed->viewport->width, ed->viewport->height);
}

static void editor_release(Editor* restrict ed, int x, int y, uint32_t bm) {
    field_hit_test_up(ed->field, x, y, bm);
    if (bm == ed->drag_button) {
        ed->drag_mode = DRAG_NONE;
        ed->painting = false;
    }
}

/* --- SDL3 event handling ---------------------------------------------------------- */

/** @brief Handle one SDL event (window-relative mouse coords → field coords). */
static void editor_handle_event(Editor* restrict ed, const SDL_Event* restrict e) {
    switch (e->type) {
        case SDL_EVENT_QUIT:
            ed->quit = true;
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            /* Recorded here, applied on the main loop (the only thread touching
             * the renderer) — same split as the old field_glfw host. */
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(ed->window, &w, &h);
            if (w > 0 && h > 0) { ed->pending_w = (uint32_t)w; ed->pending_h = (uint32_t)h; }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            int fx, fy;
            editor_window_to_field(ed, ed->window, e->motion.x, e->motion.y, &fx, &fy);
            editor_cursor_at(ed, fx, fy);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            ed->input_dirty = true;
            int fx, fy;
            editor_window_to_field(ed, ed->window, e->button.x, e->button.y, &fx, &fy);
            const uint32_t bm = e->button.button == SDL_BUTTON_LEFT  ? LMB :
                                e->button.button == SDL_BUTTON_RIGHT ? RMB : MMB;
            if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN)
                editor_press(ed, fx, fy, bm, SDL_GetModState());
            else
                editor_release(ed, fx, fy, bm);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            ed->input_dirty = true;
            int fx, fy;
            editor_window_to_field(ed, ed->window, e->wheel.x, e->wheel.y, &fx, &fy);
            field_scroll(ed->field, fx, fy, (int)e->wheel.x, (int)e->wheel.y);
            break;
        }
        case SDL_EVENT_KEY_DOWN:
            ed->input_dirty = true;
            if (e->key.key == SDLK_ESCAPE)
                ed->quit = true;
            break;
        default:
            break;
    }
}

/** @brief Drain pending SDL events; when wait_ms > 0, block up to wait_ms for
 *         the first event first (idle path — wakes on input, resize, quit). */
static void editor_pump_events(Editor* restrict ed, int wait_ms) {
    SDL_Event e;
    if (wait_ms > 0) {
        if (!SDL_WaitEventTimeout(&e, wait_ms)) return;
        editor_handle_event(ed, &e);
    }
    while (SDL_PollEvent(&e))
        editor_handle_event(ed, &e);
}

/* --- presentation -------------------------------------------------------------- */

/* Renderer slot 5 is reserved for the SN stencil (uploaded so the splat
 * compute pass can clip splats to the viewport via the node stencil). */
#define R_LAYER_SN 5

/** @brief Upload all field layers to the backend textures (init / after resize). */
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

/** @brief Apply a pending window resize: resize the field (layers + anchored
 *         nodes + stencils), fix up the viewport entity, resize the renderer,
 *         re-upload all layers. */
static void editor_apply_pending_resize(Editor* restrict ed) {
    if (!ed->pending_w) return;
    const uint32_t w = ed->pending_w, h = ed->pending_h;
    ed->pending_w = 0;

    field_resize_field(ed->field, w, h);

    /* The viewport node is anchored (ALL) so field_resize_field re-anchored it;
     * now resize the viewport entity itself and re-stamp the stencils. */
    Node* vn = ed->viewport_node;
    Entity* frame = &vn->at[0];
    ed->viewport->bounds.l = frame->bounds.l;
    ed->viewport->bounds.t = frame->bounds.t;
    field_viewport_set_size(ed->viewport, vn->width, vn->height);
    const ltrb32u local = { 0, 0, vn->width - 1, vn->height - 1 };
    field_draw_ltrb_f(&vn->buffer, &local, ed->viewport->index);
    /* Restamp SC for every visible node, not just the viewport: the viewport
     * node is fullscreen, so copying its buffer alone would clobber the stencil
     * entries of nodes drawn on top of it (e.g. the toolbar checkbox). */
    for (uint32_t n = 1; n < ed->field->nodes; ++n) {
        Node* nd = &ed->field->node[n];
        if (!nd->visible) continue;
        Entity* fr = nullptr;
        for (uint32_t i = 0; i < nd->entities; ++i)
            if (nd->at[i].type == ST_NODE) { fr = &nd->at[i]; break; }
        if (!fr) continue;
        field_frame_copy_at(ed->field->layer[SC], &nd->buffer, fr->bounds.l, fr->bounds.t);
    }

    if (renderer_resize(&ed->renderer, RENDERER_WINDOW_SDL3(ed->window), w, h))
        editor_upload_all(ed);
#if defined(LOOM_RENDERER_VULKAN)
    if (ed->splat_gpu_ok)
        splat_gpu_resize(&ed->splat_gpu, &ed->renderer, w, h);
#endif
    ed->field->repaint = true;
}

/* --- interactive host loop ------------------------------------------------------ */

static int editor_write_ppm(const Frame* restrict f, const char* path);

/** @brief Run the interactive editor window. Returns the process exit code. */
static int editor_run(uint32_t w, uint32_t h) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "[editor] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
#if defined(LOOM_RENDERER_OPENGL)
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif
    /* Same presentation shape as the old GLFW host: resizable, floating
     * (always-on-top), undecorated. The Vulkan backend needs SDL_WINDOW_VULKAN
     * so SDL_Vulkan_CreateSurface can make a surface for it. */
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP;
#if defined(LOOM_RENDERER_OPENGL)
    flags |= SDL_WINDOW_OPENGL;
#else
    flags |= SDL_WINDOW_VULKAN;
#endif

    Editor ed;
    memset(&ed, 0, sizeof(ed));
    voxel_world_init(&ed.world);

    ed.window = SDL_CreateWindow("loom — voxel editor", (int)w, (int)h, flags);
    if (!ed.window) {
        fprintf(stderr, "[editor] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
#if defined(LOOM_RENDERER_OPENGL)
    SDL_GLContext glctx = SDL_GL_CreateContext(ed.window);
    if (!glctx) {
        fprintf(stderr, "[editor] SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(ed.window);
        SDL_Quit();
        return 1;
    }
    SDL_GL_SetSwapInterval(1);
#endif
    /* Pump once before sizing so the initial pixel-size event (the compositor
     * may constrain the window) is never missed. */
    editor_pump_events(&ed, 0);

    /* Size the field and renderer to the ACTUAL framebuffer (pixel size), not
     * the requested window size — on Wayland/X11 the two can differ
     * (compositor constrain, content scale). */
    {
        int fw = 0, fh = 0;
        SDL_GetWindowSizeInPixels(ed.window, &fw, &fh);
        if (fw > 0 && fh > 0) { w = (uint32_t)fw; h = (uint32_t)fh; }
    }

    editor_build_ui(&ed, w, h);

    if (!renderer_init(&ed.renderer, RENDERER_WINDOW_SDL3(ed.window), w, h)) {
        fprintf(stderr, "[editor] failed to initialize %s backend\n", EDITOR_RENDERER_NAME);
        SDL_DestroyWindow(ed.window);
        SDL_Quit();
        return 1;
    }
    printf("[editor] renderer: %s (%ux%u) — LMB add voxel, RMB delete, Esc quit\n",
           EDITOR_RENDERER_NAME, w, h);
    editor_upload_all(&ed);
#if defined(LOOM_RENDERER_VULKAN)
    /* GPU compute path for the Gaussian-splat render option (16×16 tiles,
     * per-tile front-to-back alpha compositing — editor/splat_gpu.h). */
    ed.splat_gpu_ok = splat_gpu_init(&ed.splat_gpu, &ed.renderer, w, h);
    if (ed.splat_gpu_ok && ed.viewport)
        field_viewport_set_splat(ed.viewport, &ed.splats, ed.splat_mode, true);
    else
        fprintf(stderr, "[editor] splat GPU compute unavailable — splat mode will rasterize on CPU\n");
#endif

    /* FPS counter state: presented frames over a rolling 0.5 s window. */
    double fps_t0 = editor_now();
    int    fps_frames = 0;

    /* Frame pacing: the Vulkan backend prefers MAILBOX (never blocks), so cap
     * the active loop at the monitor refresh rate (fallback 60 Hz) — otherwise
     * continuous editing spins at 100% CPU. Idle frames are throttled separately
     * below via SDL_WaitEventTimeout. */
    int refresh = 60;
    {
        SDL_DisplayID disp = SDL_GetDisplayForWindow(ed.window);
        const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(disp);
        if (dm && dm->refresh_rate > 0.0f) refresh = (int)(dm->refresh_rate + 0.5f);
    }
    const double frame_interval = 1.0 / (double)refresh;
    double next_frame = editor_now() + frame_interval;
    fprintf(stderr, "[render] frame pacing: %d Hz (interval %.2f ms)\n", refresh, frame_interval * 1000.0);

    while (!ed.quit) {
        LOOM_FRAME_MARK();
        const double iter_t0 = editor_now();
        /* Idle throttle: the Vulkan backend prefers MAILBOX present mode
         * (field/backend/vulkan_backend.h), so vkAcquireNextImageKHR never
         * blocks and an unconditional present loop spins at 100% CPU even when
         * nothing changes. When there is no work (no input, no repaint request,
         * no pending resize) block on events instead of presenting. */
        const bool had_work = ed.input_dirty || ed.field->repaint || ed.pending_w != 0;
        if (had_work) {
            /* pace active frames to the refresh rate; events are still
             * processed while waiting, so input latency stays <= 1 frame */
            const double wait = next_frame - editor_now();
            if (wait > 0.0) editor_pump_events(&ed, (int)(wait * 1000.0) + 1); else editor_pump_events(&ed, 0);
        } else {
            editor_pump_events(&ed, 100);
        }
        editor_apply_pending_resize(&ed);
        editor_poll_splat(&ed);
        editor_poll_blur(&ed);
        field_new_frame(ed.field);

        /* Debug hook: LOOM_TEST_CLICK=x,y,LMB|RMB — inject one click after
         * iteration 2 (runs even when idle so tests stay deterministic). */
        static int frame_no = 0;
        ++frame_no;
        if (frame_no == 2) {
            const char* click = getenv("LOOM_TEST_CLICK");
            if (click) {
                int cx = 0, cy = 0;
                char btn[8] = {0};
                if (sscanf(click, "%d,%d,%7s", &cx, &cy, btn) == 3) {
                    const uint32_t bm = strcmp(btn, "RMB") == 0 ? RMB : LMB;
                    editor_press(&ed, cx, cy, bm, 0);
                    editor_release(&ed, cx, cy, bm);
                    ed.field->repaint = true;   /* repaint so the next frame shows the edit */
                    printf("[editor] injected click %d,%d %s (occupied=%llu)\n", cx, cy, btn,
                           (unsigned long long)voxel_occupied_count(&ed.world));
                }
            }
        }

        /* Debug hook: LOOM_TEST_SPLAT_ON_AT / LOOM_TEST_SPLAT_OFF_AT=<frame> —
         * drive the splat checkbox value directly (window-size independent). */
        if (ed.splat_box) {
            const char* on = getenv("LOOM_TEST_SPLAT_ON_AT");
            const char* off = getenv("LOOM_TEST_SPLAT_OFF_AT");
            if (on && frame_no == atoi(on))  ed.splat_box->value[CP_COARSE] = 1.0f;
            if (off && frame_no == atoi(off)) ed.splat_box->value[CP_COARSE] = 0.0f;
        }

        /* Debug hook: LOOM_TEST_BLOB=WxHxD — paint a WxHxD voxel box at (8,8,0). */
        if (frame_no == 2) {
            const char* blob = getenv("LOOM_TEST_BLOB");
            if (blob) {
                int bw = 0, bh = 0, bd = 0;
                if (sscanf(blob, "%d,%d,%d", &bw, &bh, &bd) == 3) {
                    for (int z = 0; z < bd; ++z)
                        for (int y = 0; y < bh; ++y)
                            for (int x = 0; x < bw; ++x)
                                voxel_set(&ed.world, 8 + x, 8 + y, z, 1);
                    ed.field->repaint = true;
                    printf("[editor] injected blob %dx%dx%d (occupied=%llu)\n", bw, bh, bd,
                           (unsigned long long)voxel_occupied_count(&ed.world));
                }
            }
        }

        /* Debug hook: LOOM_TEST_VIEW=rot,zoom,panx,pany — set the viewport view
         * transform after iteration 2 (smoke-test rotate/scale/pan rendering). */
        if (frame_no == 2) {
            const char* v = getenv("LOOM_TEST_VIEW");
            if (v) {
                float rot = 0, zoom = 1, px = 0, py = 0;
                if (sscanf(v, "%f,%f,%f,%f", &rot, &zoom, &px, &py) == 4) {
                    auto ext = (Viewport*)ed.viewport->extension;
                    ext->rot = rot;
                    ext->zoom = zoom;
                    ext->pan_x = px;
                    ext->pan_y = py;
                    ed.viewport->repaint = true;
                    ed.field->repaint = true;
                    printf("[editor] injected view rot=%f zoom=%f pan=%f,%f\n", rot, zoom, px, py);
                }
            }
        }

        /* Debug hook: LOOM_TEST_WIGGLE=1 — simulate continuous drag-painting:
         * press LMB at frame 3, move the cursor in a small circle every frame
         * until frame 300, then release. Exercises the full
         * edit → repaint → upload → present path under load. */
        if (frame_no >= 3 && frame_no < 300 && getenv("LOOM_TEST_WIGGLE")) {
            const int cx = (int)ed.field->width / 2 + (int)(20.0 * cos(frame_no * 0.3));
            const int cy = (int)ed.field->height / 2 + (int)(15.0 * sin(frame_no * 0.3));
            if (frame_no == 3) editor_press(&ed, cx, cy, LMB, 0);
            else                editor_cursor_at(&ed, cx, cy);
            if (frame_no == 299) editor_release(&ed, cx, cy, LMB);
            /* synthetic input bypasses SDL — wake the idle wait so the test
             * behaves like real mouse movement */
            SDL_Event ue = { .type = SDL_EVENT_USER };
            SDL_PushEvent(&ue);
        }

        /* Debug hook: LOOM_TEST_ROTATE=1 — simulate an ALT+LMB rotate drag:
         * press at frame 3, wiggle the cursor horizontally frames 4..299
         * (each move changes ext->rot), release at 299. Exercises the pure
         * view-change path (full redraw + fullscreen upload per frame). */
        if (frame_no >= 3 && frame_no < 300 && getenv("LOOM_TEST_ROTATE")) {
            const int cx = (int)ed.field->width / 2;
            const int cy = (int)ed.field->height / 2;
            if (frame_no == 3) editor_press(&ed, cx, cy, LMB, SDL_KMOD_ALT);
            else if (ed.drag_mode == DRAG_ROTATE)
                editor_cursor_at(&ed, cx + (frame_no % 37), cy);
            if (frame_no == 299) editor_release(&ed, cx, cy, LMB);
            SDL_Event ue = { .type = SDL_EVENT_USER };
            SDL_PushEvent(&ue);
        }

        /* Debug hook: LOOM_TEST_HOVER=1 — plain cursor movement over the
         * viewport (no button): hover-only repaints frames 3..300. */
        if (frame_no >= 3 && frame_no < 300 && getenv("LOOM_TEST_HOVER")) {
            const int cx = (int)ed.field->width / 2 + (int)(60.0 * cos(frame_no * 0.21));
            const int cy = (int)ed.field->height / 2 + (int)(40.0 * sin(frame_no * 0.21));
            editor_cursor_at(&ed, cx, cy);
            SDL_Event ue = { .type = SDL_EVENT_USER };
            SDL_PushEvent(&ue);
        }

        /* Debug hook: LOOM_TEST_QUIT_AT=<frame> — clean quit (full shutdown
         * path: splat GPU destroy, renderer destroy, SDL_Quit) at that frame. */
        {
            const char* qa = getenv("LOOM_TEST_QUIT_AT");
            if (qa && frame_no == atoi(qa)) ed.quit = true;
        }

        /* Idle: no input and nothing to repaint — skip draw/upload/present. */
        const bool active = ed.input_dirty || ed.field->repaint;
        ed.input_dirty = false;
        if (!active) {
            /* keep the FPS window honest across idle gaps */
            fps_frames = 0;
            fps_t0 = editor_now();
            continue;
        }

        /* CPU-side redraw only when something changed. */
        const bool scene = ed.field->repaint;
        /* (the viewport's splat branch rebuilds the cache during the draw above) */
        double t_draw = 0, t_up = 0, t_present = 0;
        const bool prof = getenv("LOOM_PROFILE") != nullptr;
        if (scene) {
            const double t0 = editor_now();
            LOOM_ZONE("field_draw_scene");
            field_draw_scene(ed.field);
            t_draw = editor_now() - t0;
            LOOM_ZONE_END();
        }

        uint32_t image_index;
        double t_begin = 0;
        {
            const double t0 = prof ? editor_now() : 0.0;
            LOOM_ZONE("renderer_begin_frame");
            const bool ok = renderer_begin_frame(&ed.renderer, &image_index);
            LOOM_ZONE_END();
            if (prof) t_begin = editor_now() - t0;
            if (!ok) {
                /* Swapchain out of date (window resized underneath us):
                 * resync field+renderer to the real framebuffer size. */
                int fw = 0, fh = 0;
                SDL_GetWindowSizeInPixels(ed.window, &fw, &fh);
                if (fw > 0 && fh > 0) { ed.pending_w = (uint32_t)fw; ed.pending_h = (uint32_t)fh; }
                fprintf(stderr, "[render] begin_frame out-of-date, resync to %dx%d\n", fw, fh);
                editor_apply_pending_resize(&ed);
                continue;
            }
        }
        /* Dirty-rect uploads record into the per-frame command buffer, which
         * begin_frame has just reset+begun — so they MUST come after
         * begin_frame and before the render pass (copies are illegal inside
         * it). Same order as the field_glfw host. */
        if (scene) {
            const double t0 = editor_now();
            LOOM_ZONE("editor_upload_dirty");
            editor_upload_dirty(&ed);
            t_up = editor_now() - t0;
            LOOM_ZONE_END();
        }
#if defined(LOOM_RENDERER_VULKAN)
        /* Splat compute dispatch (outside the render pass): the viewport draw
         * above rebuilt the screen-space splat cache; upload + dispatch it —
         * but only when the cache revision actually moved (edit or view
         * change) or the output image was just (re)created. Hover-only
         * repaints skip the full-screen dispatch entirely. */
        if (scene && ed.splat_mode && ed.splat_gpu_ok &&
            (ed.splats.revision != ed.splat_dispatched_rev || !ed.splat_gpu.image_ready)) {
            LOOM_ZONE("splat_gpu_frame");
            splat_gpu_frame(&ed.splat_gpu, &ed.renderer, &ed.splats,
                            &ed.viewport->bounds,
                            (uint32_t)(ed.viewport_node - ed.field->node),
                            ed.renderer.width, ed.renderer.height);
            ed.splat_dispatched_rev = ed.splats.revision;
            LOOM_ZONE_END();
        }
#endif
        {
            LOOM_ZONE("render_pass");
            renderer_begin_render(&ed.renderer, image_index);
            renderer_draw_layer(&ed.renderer, R_LAYER_BG);
            renderer_draw_layer(&ed.renderer, R_LAYER_NG);
#if defined(LOOM_RENDERER_VULKAN)
            /* Gaussian-splat overlay between NG and FG (hover highlight in FG stays on top). */
            if (ed.splat_mode && ed.splat_gpu_ok)
                splat_gpu_draw(&ed.splat_gpu, &ed.renderer);
#endif
            renderer_draw_layer(&ed.renderer, R_LAYER_FG);
            renderer_draw_layer(&ed.renderer, R_LAYER_TL);
            if (ed.field->staging)
                renderer_draw_layer(&ed.renderer, R_LAYER_ST);
            LOOM_ZONE_END();
        }
        {
            LOOM_ZONE("present");
            const double t0 = editor_now();
            renderer_end_frame(&ed.renderer, image_index);
            t_present = editor_now() - t0;
            LOOM_ZONE_END();
        }
        next_frame = editor_now() + frame_interval;
        if (prof) {
            static int prof_n = 0;
            if (++prof_n % 30 == 1)
                fprintf(stderr, "[prof] iter %.1f ms  begin %.1f ms  draw %.1f ms  upload %.1f ms  present %.1f ms  scene=%d\n",
                        (editor_now() - iter_t0) * 1e3, t_begin * 1e3, t_draw * 1e3, t_up * 1e3, t_present * 1e3, (int)scene);
        }

        static int presented = 0;
        ++presented;
        if (presented % 60 == 1)
            fprintf(stderr, "[render] presented #%d at %ux%u\n", presented, ed.renderer.width, ed.renderer.height);

        /* FPS: presented frames over the elapsed window -> toolbar textbox. */
        ++fps_frames;
        {
            const double now = editor_now();
            if (now - fps_t0 >= 0.5) {
                char buf[TEXTBOX_SIZE];
                const double fps = (double)fps_frames / (now - fps_t0);
                snprintf(buf, sizeof buf, "FPS %.0f", fps);
                fprintf(stderr, "[fps] %.0f\n", fps);
                field_set_text_data(ed.fps_box, buf);
                ed.field->repaint = true;   /* redraw the label next frame */
                fps_frames = 0;
                fps_t0 = now;
            }
        }

        /* Debug hook: LOOM_DUMP_FRAME=<path> — dump composited layers every
         * presented frame (smoke tests). */
        {
            const char* p = getenv("LOOM_DUMP_FRAME");
            if (p) {
                Frame out;
                field_frame_init(&out, ed.field->width, ed.field->height);
                field_composite(ed.field, &out, 0, 0);
                if (editor_write_ppm(&out, p) == 0)
                    printf("[editor] dumped frame (%ux%u) to %s\n",
                           ed.field->width, ed.field->height, p);
                field_frame_flush(&out);
            }
        }
    }

#if defined(LOOM_RENDERER_VULKAN)
    if (ed.splat_gpu_ok)
        splat_gpu_destroy(&ed.splat_gpu, &ed.renderer);
#endif
    splat_cache_free(&ed.splats);
    renderer_destroy(&ed.renderer);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);
    voxel_world_free(&ed.world);
    SDL_DestroyWindow(ed.window);
    SDL_Quit();
    return 0;
}

/* --- benchmark harness (loom --bench) -------------------------------------------
 * Headless load test for the frame pipeline: seeds a voxel blob, then times
 * field_draw_scene per scenario (rotate drag / hover / paint drag) in face and
 * splat mode, plus the NG/FG dirty-rect areas the host would upload per frame.
 * The windowed path can't run everywhere, so this exercises the same CPU code
 * (viewport draw, splat build/raster) without a GPU.
 *
 *   loom --bench                          LOOM_WIN=WxH, LOOM_BENCH_BLOB=WxHxD
 */
#if defined(_WIN32)
    #include <windows.h>
#else
    #include <time.h>
#endif

static double bench_now(void) {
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

/** @brief One measured frame: force a scene repaint, time field_draw_scene,
 *         then "upload" = read the NG/FG dirty rects and reset all layers
 *         (what editor_upload_dirty does per frame). */
static double bench_frame(Editor* restrict ed, uint64_t* ng_area, uint64_t* fg_area) {
    Frame* ng = ed->field->layer[NG];
    Frame* fg = ed->field->layer[FG];
    ed->viewport->repaint = true;
    ed->field->repaint = true;
    const double t0 = bench_now();
    field_draw_scene(ed->field);
    const double dt = bench_now() - t0;
    *ng_area = ng->is_dirty
             ? (uint64_t)(ng->dirty.r - ng->dirty.l + 1) * (uint64_t)(ng->dirty.b - ng->dirty.t + 1) : 0;
    *fg_area = fg->is_dirty
             ? (uint64_t)(fg->dirty.r - fg->dirty.l + 1) * (uint64_t)(fg->dirty.b - fg->dirty.t + 1) : 0;
    for (uint32_t i = 0; i < CC; ++i)
        if (ed->field->layer[i]) field_frame_dirty_reset(ed->field->layer[i]);
    return dt;
}

/** @brief Run the rotate/hover/paint scenarios once, printing per-frame draw
 *         time and average dirty-rect (upload) areas, tagged with @p label. */
static void bench_scenarios(Editor* restrict ed, const char* label, int N, int bw, int bh, int bd) {
    Entity* vp = ed->viewport;
    auto ext = (Viewport*)vp->extension;
    uint64_t nga, fga;

    /* R — rotate/pan drag: the view transform changes every frame. */
    {
        double ms = 0;
        uint64_t a = 0;
        for (int i = 0; i < N; ++i) {
            ext->rot += 0.07f;
            ext->pan_x += 0.4f;
            ms += bench_frame(ed, &nga, &fga);
            a += nga;
        }
        printf("[bench] %-6s rotate-drag : %8.3f ms/frame   NG upload avg %9llu px\n",
               label, ms / N * 1e3, (unsigned long long)(a / (uint64_t)N));
    }
    /* H — plain hover: cursor circles over the blob, view fixed. */
    {
        float cx, cy;
        field_viewport_project(vp, 4.0f + bw * 0.5f, 4.0f + bh * 0.5f, bd * 0.5f, &cx, &cy);
        double ms = 0;
        uint64_t a = 0, fa = 0;
        for (int i = 0; i < N; ++i) {
            const float t = (float)i / (float)N * 6.2831853f;
            const int x = (int)(cx + 140.0f * cosf(t));
            const int y = (int)(cy + 90.0f * sinf(t));
            field_viewport_hover(vp, x, y);
            ms += bench_frame(ed, &nga, &fga);
            a += nga;
            fa += fga;
        }
        printf("[bench] %-6s hover       : %8.3f ms/frame   NG upload avg %9llu px   FG upload avg %9llu px\n",
               label, ms / N * 1e3, (unsigned long long)(a / (uint64_t)N), (unsigned long long)(fa / (uint64_t)N));
    }
    /* P — paint drag: one voxel_set (edit) + full redraw per frame. */
    {
        ed->drag_mode = DRAG_PAINT;
        ed->paint_button = LMB;
        ed->paint_z = bd + 2;
        float cx, cy;
        field_viewport_project(vp, 4.0f + bw * 0.5f, 4.0f + bh * 0.5f, (float)ed->paint_z, &cx, &cy);
        double ms = 0;
        uint64_t a = 0;
        for (int i = 0; i < N; ++i) {
            const float t = (float)i / (float)N * 6.2831853f;
            const int x = (int)(cx + 140.0f * cosf(t));
            const int y = (int)(cy + 90.0f * sinf(t));
            const VoxelCoord tc = field_viewport_pick_plane(vp, x, y, ed->paint_z);
            editor_add_cell(ed, tc);
            ms += bench_frame(ed, &nga, &fga);
            a += nga;
        }
        ed->drag_mode = DRAG_NONE;
        printf("[bench] %-6s paint-drag  : %8.3f ms/frame   NG upload avg %9llu px   (occupied=%llu)\n",
               label, ms / N * 1e3, (unsigned long long)(a / (uint64_t)N),
               (unsigned long long)voxel_occupied_count(&ed->world));
    }
}

static int editor_bench(uint32_t w, uint32_t h) {
    Editor ed;
    memset(&ed, 0, sizeof(ed));
    voxel_world_init(&ed.world);
    editor_build_ui(&ed, w, h);

    int bw = 20, bh = 20, bd = 10;
    const char* blob = getenv("LOOM_BENCH_BLOB");
    if (blob) sscanf(blob, "%d,%d,%d", &bw, &bh, &bd);
    for (int z = 0; z < bd; ++z)
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
                voxel_set(&ed.world, 4 + x, 4 + y, z, 1);

    Entity* vp = ed.viewport;
    auto ext = (Viewport*)vp->extension;
    const int N = 60;
    uint64_t nga, fga;
    printf("[bench] %ux%u  blob %dx%dx%d at (4,4,0)  occupied=%llu  iters=%d\n",
           w, h, bw, bh, bd, (unsigned long long)voxel_occupied_count(&ed.world), N);

    bench_frame(&ed, &nga, &fga);   /* warmup: build pick buffer, splat cache */

    bench_scenarios(&ed, "face", N, bw, bh, bd);

    /* Splat render mode, CPU raster (headless has no GPU compute path). */
    field_viewport_set_splat(vp, &ed.splats, true, false);
    bench_frame(&ed, &nga, &fga);
    bench_scenarios(&ed, "splat", N, bw, bh, bd);

    /* splat_render_build alone on a view change (project + sort + bucket) */
    {
        SplatView v = {
            .rot = ext->rot, .zoom = ext->zoom,
            .pan_x = ext->pan_x, .pan_y = ext->pan_y,
            .ox = (float)vp->bounds.l + (float)vp->width * 0.5f + ext->pan_x,
            .oy = (float)vp->bounds.t + (float)vp->height * 0.55f + ext->pan_y,
            .blur = ed.splats.blur,
        };
        double ms = 0;
        for (int i = 0; i < N; ++i) {
            v.rot += 0.07f;
            const double t0 = bench_now();
            splat_render_build(&ed.splats, &v, w, h);
            ms += bench_now() - t0;
        }
        printf("[bench] splat  splat_render_build on view change: %8.3f ms  (%u splats projected, %u cached)\n",
               ms / N * 1e3, ed.splats.proj_count, ed.splats.all_count);
    }

    splat_cache_free(&ed.splats);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);
    voxel_world_free(&ed.world);
    printf("[bench] done\n");
    return 0;
}

/* --- headless self-test ---------------------------------------------------------- */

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

/**
 * @brief Headless mode: no window/GPU. Builds the field UI, exercises the
 *        voxel world and the pick/add/delete path, renders one frame in
 *        software (field_composite) and writes it to editor_headless.ppm.
 * @return 0 when all checks pass, 1 otherwise.
 */
static int editor_headless(uint32_t w, uint32_t h) {
    int rc = 0;
    printf("[headless] voxel world tests\n");
    {
        VoxelWorld t;
        voxel_world_init(&t);
        CHECK(voxel_floor_div(-1, 16) == -1, "floor_div(-1,16) == -1");
        CHECK(voxel_floor_div(-16, 16) == -1 && voxel_floor_div(-17, 16) == -2, "floor_div negatives");
        CHECK(voxel_local_coord(-1, 0, 0).x == 15, "local_coord(-1) wraps to 15");
        CHECK(voxel_chunk_coord(-1, 0, 0).x == -1, "chunk_coord(-1) == -1");
        voxel_set(&t, -1, -1, -1, 3);
        CHECK(voxel_get(&t, -1, -1, -1) == 3, "set/get across negative boundary");
        CHECK(voxel_get(&t, -17, -1, -1) == 0, "neighbour cell empty");
        voxel_set(&t, 16, 0, 0, 1);
        CHECK(voxel_get(&t, 16, 0, 0) == 1 && t.chunk_count == 2, "second chunk allocated (chunk_count=2)");
        CHECK(t.chunks[voxel_find_chunk(&t, voxel_chunk_coord(16, 0, 0))].dirty, "edited chunk dirty");
        voxel_set(&t, -1, -1, -1, 0);
        CHECK(!voxel_occupied(&t, -1, -1, -1) && voxel_occupied_count(&t) == 1, "delete + occupied_count");
        voxel_world_free(&t);
    }

    printf("[headless] build UI, edit, render one frame (%ux%u)\n", w, h);
    Editor ed;
    memset(&ed, 0, sizeof(ed));
    voxel_world_init(&ed.world);
    editor_build_ui(&ed, w, h);

    /* Seed a small stepped pyramid (like Larvae's make_voxel_pyramid). */
    for (int32_t z = 0; z < 5; ++z) {
        const int32_t half = 4 - z;
        for (int32_t y = -half; y <= half; ++y)
            for (int32_t x = -half; x <= half; ++x)
                voxel_set(&ed.world, x, y, z, 1);
    }
    CHECK(voxel_occupied_count(&ed.world) == 165, "pyramid has 165 voxels (9^2+7^2+5^2+3^2+1^2, got %llu)",
          (unsigned long long)voxel_occupied_count(&ed.world));

    /* Render the scene into the layers (this also fills the pick buffer).
     * The interactive loop redraws every repaint; here we redraw explicitly
     * between edits so picks always see the current frame. */
    #define REDRAW() do { ed.field->repaint = true; field_draw_scene(ed.field); } while (0)
    REDRAW();

    /* Pick the centre of the top face of the pyramid apex (0,0,4). */
    Entity* vp = ed.viewport;
    float sx, sy;
    field_viewport_project(vp, 0.5f, 0.5f, 5.0f, &sx, &sy);
    VoxelCoord cell;
    int face = -1;
    const bool hit = field_viewport_pick(vp, (int)sx, (int)sy, &cell, &face);
    CHECK(hit && cell.x == 0 && cell.y == 0 && cell.z == 4 && face == VP_FACE_TOP,
          "pick apex top face -> cell (0,0,4) face TOP (got %d,%d,%d face %d)",
          cell.x, cell.y, cell.z, face);

    /* RMB path: delete the picked voxel. */
    ed.paint_button = RMB;
    editor_delete_at(&ed, (int)sx, (int)sy);
    CHECK(!voxel_occupied(&ed.world, 0, 0, 4), "RMB delete removes apex");

    /* LMB path: add on the picked face -> cell above the remaining top (0,0,3)+Z = (0,0,4). */
    REDRAW();
    field_viewport_project(vp, 0.5f, 0.5f, 4.0f, &sx, &sy);
    ed.paint_button = LMB;
    editor_add_at(&ed, (int)sx, (int)sy);
    CHECK(voxel_occupied(&ed.world, 0, 0, 4), "LMB add on top face restores (0,0,4)");

    /* LMB on empty space: ground-plane add at a far corner of the grid. */
    const int32_t gx = 20, gy = 20;
    field_viewport_project(vp, (float)gx + 0.5f, (float)gy + 0.5f, 0.0f, &sx, &sy);
    editor_add_at(&ed, (int)sx, (int)sy);
    CHECK(voxel_occupied(&ed.world, gx, gy, 0), "LMB on empty ground adds (%d,%d,0)", gx, gy);

    /* RMB on the freshly added voxel deletes it. */
    REDRAW();
    editor_delete_at(&ed, (int)sx, (int)sy);
    CHECK(voxel_occupied(&ed.world, gx, gy, 0) == false, "RMB deletes the ground voxel");

    /* Drag-paint z-lock: press LMB on the apex top face — adds (0,0,5) and
     * locks the drag to z=5. Dragging over empty ground far away must paint
     * on the z=5 plane, never drop to the z=0 ground plane. The screen point
     * of ground cell (15,15) lies over world (20.5,20.5) at z=5 (the iso
     * projection shifts x+y with z), so the drag must add (20,20,5). */
    REDRAW();
    field_viewport_project(vp, 0.5f, 0.5f, 5.0f, &sx, &sy);
    editor_press(&ed, (int)sx, (int)sy, LMB, 0);
    CHECK(ed.drag_mode == DRAG_PAINT && ed.paint_z == 5 && voxel_occupied(&ed.world, 0, 0, 5),
          "press LMB on apex top: mode=PAINT paint_z=5, added (0,0,5) (mode=%d paint_z=%d)",
          ed.drag_mode, (int)ed.paint_z);
    float dx, dy;
    field_viewport_project(vp, 15.5f, 15.5f, 0.0f, &dx, &dy);
    editor_cursor_at(&ed, (int)dx, (int)dy);
    CHECK(voxel_occupied(&ed.world, 20, 20, 5) && !voxel_occupied(&ed.world, 20, 20, 0) &&
          !voxel_occupied(&ed.world, 15, 15, 5),
          "drag keeps the press z: added (20,20,5); (20,20,0) and (15,15,5) untouched");
    {
        auto hext = (Viewport*)vp->extension;
        CHECK(hext->hover_valid && hext->hover_face == -1 &&
              hext->hover.x == 20 && hext->hover.y == 20 && hext->hover.z == 5,
              "drag cursor shows the locked-plane target (20,20,5) (got %d,%d,%d face %d)",
              hext->hover.x, hext->hover.y, hext->hover.z, hext->hover_face);
    }
    editor_release(&ed, (int)dx, (int)dy, LMB);
    CHECK(ed.drag_mode == DRAG_NONE && !ed.painting, "release ends the paint drag");
    voxel_set(&ed.world, 0, 0, 5, 0);
    voxel_set(&ed.world, 20, 20, 5, 0);

    /* Selection cursor: hovering a voxel sets the hover cell AND the
     * field-level repaint (so the highlight redraws on the next frame);
     * hovering empty ground or hover_clear hides it. */
    REDRAW();
    field_viewport_project(vp, 0.5f, 0.5f, 4.5f, &sx, &sy);   /* apex (0,0,4) top face */
    ed.field->repaint = false;
    field_viewport_hover(vp, (int)sx, (int)sy);
    auto vpext = (Viewport*)vp->extension;
    CHECK(vpext->hover_valid && vpext->hover.x == 0 && vpext->hover.y == 0 && vpext->hover.z == 4 &&
          ed.field->repaint,
          "hover on apex: cursor at (0,0,4), field->repaint set (highlight redraws at once)");
    field_viewport_project(vp, 15.5f, 15.5f, 0.0f, &dx, &dy); /* empty ground */
    field_viewport_hover(vp, (int)dx, (int)dy);
    CHECK(vpext->hover_valid && vpext->hover_face == -1 &&
          vpext->hover.x == 15 && vpext->hover.y == 15 && vpext->hover.z == 0 && ed.field->repaint,
          "hover on empty ground shows the grid cursor at (15,15,0) (got %d,%d,%d face %d)",
          vpext->hover.x, vpext->hover.y, vpext->hover.z, vpext->hover_face);
    field_viewport_hover_clear(vp);
    CHECK(!vpext->hover_valid, "hover_clear hides the cursor");

    /* --- Gaussian-splat render option (toolbar checkbox) ----------------------
     * Splats are a render-only cache regenerated per dirty chunk; the voxel
     * world stays the sole source of truth for edits/picking. Headless has no
     * GPU, so the CPU raster path (same 16×16 tiles + compositing math as the
     * GPU compute path) is exercised here. */
    printf("[headless] gaussian splat render option\n");
    Entity* sbox = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "editor-splat-uid"));
    CHECK(sbox != nullptr, "init.scm published editor-splat-uid (splat checkbox)");
    {
        const int cx = (int)(sbox->bounds.l + sbox->bounds.r) / 2;
        const int cy = (int)(sbox->bounds.t + sbox->bounds.b) / 2;
        editor_press(&ed, cx, cy, LMB, 0);
        editor_release(&ed, cx, cy, LMB);
        editor_poll_splat(&ed);
    }
    CHECK(sbox->value[CP_COARSE] > 0.5f, "press on splat checkbox toggles value on");
    CHECK(ed.splat_mode, "checkbox on -> splat render mode (soft Gaussian cloud)");
    REDRAW();
    CHECK(ed.splats.built && ed.splats.proj_count > 0,
          "splat cache rebuilt per dirty region (%u projected / %u cached splats)",
          ed.splats.proj_count, ed.splats.all_count);
    {
        /* one splat per iso-zero surface face (the 5 camera-relevant faces —
         * bottom -Z is never visible from the fixed above-camera): brute-force
         * the exposed-face count over the edit bounds */
        auto vext = (Viewport*)vp->extension;
        uint64_t exposed = 0;
        for (int32_t z = vext->bz0; z < vext->bz1; ++z)
            for (int32_t y = vext->by0; y < vext->by1; ++y)
                for (int32_t x = vext->bx0; x < vext->bx1; ++x) {
                    if (!voxel_occupied(&ed.world, x, y, z)) continue;
                    for (int f = 0; f < SPLAT_FACE_LIMIT; ++f)
                        if (!voxel_occupied(&ed.world, x + SPLAT_FACE_DIR[f][0],
                                             y + SPLAT_FACE_DIR[f][1], z + SPLAT_FACE_DIR[f][2]))
                            ++exposed;
                }
        CHECK(ed.splats.all_count == exposed,
              "one splat per iso-zero surface face (%llu == %llu)",
              (unsigned long long)ed.splats.all_count, (unsigned long long)exposed);
    }
    /* Blur slider: init.scm publishes the entity, the host poll applies its
     * value to the cache, and a larger blur widens the projected splat bboxes
     * (blur scales the semi-axes at projection time — no chunk rebuild). */
    {
        Entity* bbox = field_find_entity_by_id(ed.field, editor_s7_uid(&ed, "editor-blur-uid"));
        CHECK(bbox != nullptr, "init.scm published editor-blur-uid (blur slider)");
        if (bbox) {
            bbox->value[CP_COARSE] = 2.0f;
            bbox->value[CP_FINE]   = 0.0f;
            editor_poll_blur(&ed);
            CHECK(ed.splats.blur == 2.0f, "host poll applies slider value to splat cache blur");
            float r1 = 0.0f;
            for (uint32_t i = 0; i < ed.splats.proj_count; ++i)
                if (ed.splats.proj[i].b[3] > r1) r1 = ed.splats.proj[i].b[3];
            field_viewport_invalidate(vp);
            REDRAW();
            float r2 = 0.0f;
            for (uint32_t i = 0; i < ed.splats.proj_count; ++i)
                if (ed.splats.proj[i].b[3] > r2) r2 = ed.splats.proj[i].b[3];
            CHECK(r2 > r1 * 1.5f, "blur=2 widens projected splat radius (%.2f -> %.2f)", r1, r2);
            bbox->value[CP_COARSE] = 1.0f;
            editor_poll_blur(&ed);
            field_viewport_invalidate(vp);
            REDRAW();
            /* the slider is draggable end-to-end: press on it, drag right,
             * release — the value (and the polled cache blur) must increase */
            const int sx = (int)(bbox->bounds.l + bbox->bounds.r) / 2;
            const int sy = (int)(bbox->bounds.t + bbox->bounds.b) / 2;
            const float before = bbox->value[CP_COARSE] + bbox->value[CP_FINE];
            editor_press(&ed, sx, sy, LMB, 0);
            editor_cursor_at(&ed, sx + 60, sy);
            editor_release(&ed, sx + 60, sy, LMB);
            const float after = bbox->value[CP_COARSE] + bbox->value[CP_FINE];
            CHECK(after > before, "slider drag changes value (%.2f -> %.2f)", before, after);
            editor_poll_blur(&ed);
            CHECK(ed.splats.blur == after, "blur poll picks up the dragged value");
            bbox->value[CP_COARSE] = 1.0f;
            bbox->value[CP_FINE]   = 0.0f;
            editor_poll_blur(&ed);
        }
    }
    /* isolated voxel -> exactly 6 face splats; its TOP splat normal is +Z (SDF gradient) */
    editor_add_cell(&ed, (VoxelCoord){ 15, -15, 2 });
    REDRAW();
    {
        uint32_t n6 = 0;
        bool top_ok = false;
        for (uint32_t i = 0; i < ed.splats.all_count; ++i) {
            const Splat* s = &ed.splats.all[i];
            if (s->cx == 15 && s->cy == -15 && s->cz == 2) {
                ++n6;
                if (s->face == SPLAT_FACE_TOP && fabsf(s->nz - 1.0f) < 0.05f) top_ok = true;
            }
        }
        CHECK(n6 == SPLAT_FACE_LIMIT, "isolated voxel emits one splat per exposed face (got %u, want %d)",
              n6, SPLAT_FACE_LIMIT);
        CHECK(top_ok, "top-face splat normal is +Z from the SDF gradient");
    }
    editor_delete_cell(&ed, (VoxelCoord){ 15, -15, 2 });
    REDRAW();
    /* picking still works in splat mode (front-most splat wins) */
    field_viewport_project(vp, 0.5f, 0.5f, 5.0f, &sx, &sy);
    {
        VoxelCoord cell;
        int face = -1;
        const bool hit = field_viewport_pick(vp, (int)sx, (int)sy, &cell, &face);
        CHECK(hit && cell.x == 0 && cell.y == 0 && cell.z == 4 && face == VP_FACE_TOP,
              "splat mode: pick apex top -> (0,0,4) face TOP (got %d,%d,%d face %d)",
              cell.x, cell.y, cell.z, face);
    }
    /* not spotty: the apex top-face diamond must be densely covered by
     * overlapping low-opacity splats (no holes), and its centre must be a
     * saturated soft blend, not one faint disc over the background. */
    {
        float p[4][2];
        field_viewport_face_quad(vp, (VoxelCoord){ 0, 0, 4 }, VP_FACE_TOP, p);
        float minx = p[0][0], maxx = p[0][0], miny = p[0][1], maxy = p[0][1];
        for (int e = 1; e < 4; ++e) {
            if (p[e][0] < minx) minx = p[e][0];
            if (p[e][0] > maxx) maxx = p[e][0];
            if (p[e][1] < miny) miny = p[e][1];
            if (p[e][1] > maxy) maxy = p[e][1];
        }
        uint32_t total = 0, covered = 0;
        for (int y = (int)floorf(miny); y <= (int)ceilf(maxy); ++y)
            for (int x = (int)floorf(minx); x <= (int)ceilf(maxx); ++x) {
                int sign = 0;
                bool inside = true;
                for (int e = 0; e < 4 && inside; ++e) {
                    const float* a = p[e];
                    const float* bq = p[(e + 1) & 3];
                    const float cross = (bq[0] - a[0]) * ((float)y + 0.5f - a[1]) -
                                        (bq[1] - a[1]) * ((float)x + 0.5f - a[0]);
                    if (cross != 0.0f) {
                        const int s = cross > 0.0f ? 1 : -1;
                        if (sign == 0) sign = s;
                        else if (s != sign) inside = false;
                    }
                }
                if (!inside) continue;
                ++total;
                const uint32_t px = field_frame_get(ed.field->layer[NG], (uint32_t)x, (uint32_t)y);
                if (px != VP_BACKGROUND && px != VP_GRID) ++covered;
            }
        CHECK(total > 0 && covered * 100 >= total * 85,
              "apex diamond densely covered, not spotty (%u/%u px)", covered, total);
        const uint32_t px = field_frame_get(ed.field->layer[NG], (uint32_t)sx, (uint32_t)sy);
        const uint32_t r = (px >> 24) & 0xFF, g = (px >> 16) & 0xFF, b = (px >> 8) & 0xFF;
        CHECK(px != VP_BACKGROUND && px != 0xE08BD0FF && r > 150 && b > 150,
              "apex centre is a saturated soft blend, not a single faint disc (got %08X r=%u g=%u b=%u)",
              px, r, g, b);
    }
    /* editing still works in splat mode: LMB on the picked apex face adds (0,0,5) */
    ed.paint_button = LMB;
    editor_add_at(&ed, (int)sx, (int)sy);
    CHECK(voxel_occupied(&ed.world, 0, 0, 5), "splat mode: LMB adds on apex top -> (0,0,5)");
    editor_delete_cell(&ed, (VoxelCoord){ 0, 0, 5 });
    REDRAW();
    /* toggle back off */
    {
        const int cx = (int)(sbox->bounds.l + sbox->bounds.r) / 2;
        const int cy = (int)(sbox->bounds.t + sbox->bounds.b) / 2;
        editor_press(&ed, cx, cy, LMB, 0);
        editor_release(&ed, cx, cy, LMB);
        editor_poll_splat(&ed);
    }
    CHECK(!ed.splat_mode && sbox->value[CP_COARSE] < 0.5f,
          "second press -> back to voxel-face mode");
    REDRAW();
    {
        VoxelCoord cell;
        int face = -1;
        field_viewport_project(vp, 0.5f, 0.5f, 5.0f, &sx, &sy);
        const bool hit = field_viewport_pick(vp, (int)sx, (int)sy, &cell, &face);
        CHECK(hit && cell.x == 0 && cell.y == 0 && cell.z == 4 && face == VP_FACE_TOP,
              "face mode again: pick apex top -> (0,0,4) face TOP (got %d,%d,%d face %d)",
              cell.x, cell.y, cell.z, face);
    }
    /* leave the viewport flagged for repaint, as the earlier hover_clear did,
     * so the following direct field_draw_scene tests (rot=pi pick) redraw it */
    vp->repaint = true;
    #undef REDRAW

    /* View transform round-trip: rotate + zoom + pan, project a known ground
     * cell, invert via pick_ground — must land back on the same cell. */
    {
        auto ext = (Viewport*)vp->extension;
        ext->rot = 0.7f;
        ext->zoom = 1.5f;
        ext->pan_x = 30.0f;
        ext->pan_y = -20.0f;
        float sx, sy;
        field_viewport_project(vp, 5.5f, -2.5f, 0.0f, &sx, &sy);   /* centre of cell (5,-3,0) */
        VoxelCoord g = field_viewport_pick_ground(vp, (int)sx, (int)sy);
        CHECK(g.x == 5 && g.y == -3 && g.z == 0,
              "view transform round-trip: project(5.5,-2.5,0) -> pick_ground = (%d,%d,%d), want (5,-3,0)",
              g.x, g.y, g.z);
        ext->rot = 0.0f;
        ext->zoom = 1.0f;
        ext->pan_x = 0.0f;
        ext->pan_y = 0.0f;
    }

    /* Rotated view: at rot=pi the -X/-Y sides face the camera and must be
     * rendered (not hollow) and pickable. Use an isolated voxel so nothing
     * occludes the face. */
    {
        voxel_set(&ed.world, 10, 10, 0, 1);
        auto ext = (Viewport*)vp->extension;
        ext->rot = 3.14159265358979f;
        ed.field->repaint = true;
        field_draw_scene(ed.field);
        float sx, sy;
        field_viewport_project(vp, 10.0f, 10.5f, 0.5f, &sx, &sy);   /* centre of -X face of (10,10,0) */
        VoxelCoord cell;
        int face = -1;
        const bool hit = field_viewport_pick(vp, (int)sx, (int)sy, &cell, &face);
        CHECK(hit && cell.x == 10 && cell.y == 10 && cell.z == 0 && face == VP_FACE_NX,
              "rot=pi: -X face of (10,10,0) pickable (hit=%d cell=%d,%d,%d face=%d)",
              (int)hit, cell.x, cell.y, cell.z, face);
        ext->rot = 0.0f;
        voxel_set(&ed.world, 10, 10, 0, 0);
    }

    /* Re-render and composite everything to a frame; write PPM. */
    ed.field->repaint = true;
    field_draw_scene(ed.field);

    /* Regression: an unrelated global repaint (the interactive loop's FPS text
     * tick sets only field->repaint) must NOT erase the viewport — the node
     * frame repaints grey, the viewport entity must redraw on top in the same
     * pass. Pre-fix this pass left the NG layer grey. */
    ed.field->repaint = true;
    field_draw_scene(ed.field);

    Frame out;
    field_frame_init(&out, w, h);
    field_composite(ed.field, &out, 0, 0);

    uint64_t pink = 0, panel = 0, grid = 0;
    for (uint32_t i = 0; i < w * h; ++i) {
        const uint32_t px = out.data[i];
        if (px == 0xE08BD0FF || px == field_viewport_shade(0xE08BD0FF, 0.78f) ||
            px == field_viewport_shade(0xE08BD0FF, 0.58f)) ++pink;
        if (px == SECONDBACKGROUND) ++panel;
        if (px == VP_GRID) ++grid;
    }
    CHECK(pink > 500, "voxel pixels rendered (%llu pink-ish px)", (unsigned long long)pink);
    CHECK(panel > 1000, "toolbar panel rendered (%llu px)", (unsigned long long)panel);
    CHECK(grid > 100, "ground grid rendered (%llu px)", (unsigned long long)grid);

    const int wr = editor_write_ppm(&out, "editor_headless.ppm");
    CHECK(wr == 0, "wrote editor_headless.ppm");
    field_frame_flush(&out);

    splat_cache_free(&ed.splats);
    fieldDestroyField(ed.field);
    s7_free(ed.s7);
    voxel_world_free(&ed.world);

    printf("[headless] %s (%d failures)\n", g_fail_count ? "FAILED" : "ALL PASS", g_fail_count);
    if (g_fail_count) rc = 1;
    return rc;
}
