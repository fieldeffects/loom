# GUI — the `field` library and how we build UIs with it

This document is the **source of truth** for GUI work in loom: what the GUI
library is, how its layers/repaint model works, how UI is declared in s7, how
custom widget types (plugins) are added, and how the host loop must drive it.
If code and this document disagree, fix the code — or change this document
deliberately.

---

## 1. What `field` is

`field/` is a header-only, immediate-mode 2D GUI library (git submodule,
**modify it only on explicit request** — extend it only through the plugin API below). The
engine links it as an INTERFACE target and the app includes it from
`editor/*.h`:

```
field/
├── field.h            — core: Field, Node, Entity, layers, input, drawing, s7-free
├── field_s7.h         — s7 bindings: field_s7_bind(), load-module, place-node, …
├── geometry.h         — frame/raster helpers (field_draw_ltrb_f, field_draw_segment_aa, …)
├── fonts.h            — built-in font
├── backend/
│   ├── renderer_window.h — platform-agnostic window handle (GLFW or SDL3)
│   ├── field_glfw.h   — reference two-thread GLFW host (read it for loop semantics)
│   ├── vulkan_backend.h / opengl_backend.h — renderer_* API, one per backend
└── plugins/
    └── oscillograph.h — example plugin sector (pattern for editor/viewport.h)
```

Core concepts:

- **Field** — the root canvas. Owns the render **layers**, the node array
  (node 0 is the root canvas), and interaction state (`pressed`, `drag`,
  `memory[SP_CURSOR_PRIOR]` …).
- **Node** — a positioned rectangle on the canvas holding an array of
  entities; has `uid`, `anchors` (resize behaviour), `visible`.
- **Entity** — one widget inside a node, created from a **SectorDescriptor**;
  has `uid`, `type` (sector type), `bounds` (l/t + r/b), `flags`, `repaint`.
- **Layers** (bottom → top): `BG` background grid, `NG` node backgrounds,
  `FG` foreground widgets, `TL` text, `ST` staging (drag preview), plus the
  hit-test stencils `SC` (entity ids) and `SN` (node ids). `field_composite`
  flattens the draw layers into one `Frame` (used by software/headless hosts).

---

## 2. Declaring UI in s7 (the layout convention)

**Widgets are declared in Scheme, never constructed in C** (AGENTS.md rule
17). The C host owns the `Field`, the s7 interpreter, and the frame loop; the
`.scm` files own the layout.

Files (all in `editor/`, `#embed`ed and evaluated by `editor_build_ui` in this
order):

```
editor/common.scm     — shared helpers: encode-uid, control-counter, sector macro
editor/viewport.scm    — one file per node type: <prefix>-width/-height/-id/
editor/toolbar.scm       <prefix>-anchors + (<prefix>-descriptor) → list of
                         sector descriptors
editor/init.scm        — entry point: (load-module "<prefix>") + (place-node …)
                         per node; publishes handles for the C host
```

The `sector` macro (common.scm) turns keyword args into a positional
`(create-sector-descriptor …)` call — the 21 arguments map, in order, to:

```
id node_id l t w h type subtype default_value range_min range_max
step_coarse step_fine radio_id label flags callback_target_id core_type
aux_x aux_y callback_event
```

Before evaluating the scripts the host binds (see `field_s7_bind` +
`editor_build_ui`):

- `*field*` — the Field (c-pointer), used by all construction primitives
- constants: `ST_*` sector types, `SS_*` subtypes, `CP_COARSE/CP_FINE`,
  flags (`TRANSPARENT`, `MOVEABLE`, `RADIO`, …), `ANCHOR_*` (`NONE/LEFT/TOP/
  RIGHT/BOTTOM/ALL`), `F_CT_*` core types, `F_CE_*` events
- plugin sector type ids, e.g. `ST_VIEWPORT` (from `field_viewport_register`)
- host-specific inputs, e.g. `*editor-width*` / `*editor-height*`

Primitives bound by `field_s7_bind` (field/field_s7.h): `create-node`,
`place-node`, `create-entity`, `find-entity`, `load-module`, `set-text`,
`set-control`, `connect-sockets`, `resize-field`.

`load-module "prefix"` reads `<prefix>-width/-height/-descriptor` (evaluated),
optional `<prefix>-id` (auto-incremented per instance) and `<prefix>-anchors`,
creates the node + entities, and returns a node handle. The layout script
then places it. The C host afterwards reads back the variables the entry
script publishes (e.g. `editor-viewport-node`, `editor-viewport-uid`,
`editor-fps-uid`) via `s7_name_to_value` + `field_find_entity_by_id` — that is
the only sanctioned way for C to obtain widget handles. Per-frame widget
updates go through the bindings (`set-text`) or direct `field_set_text_data`
on the read-back handle — never per-frame Scheme evaluation.

---

## 3. Repaint model (read this before debugging "the screen went blank")

- `field_draw_scene(field)` redraws **only entities whose `repaint` flag is
  set**, in node order then entity order, then clears `field->repaint`.
- Layers are **persistent**: nothing erases a layer unless a draw handler
  paints over it. A frame with no `field->repaint` re-present the same textures.
- Each layer tracks a dirty rect (`is_dirty`, `dirty l/t/r/b`); the host
  uploads only dirty rects to the GPU (see §5).
- **Gotcha:** an `ST_NODE` frame entity paints an opaque `SECONDBACKGROUND`
  panel over its whole bounds in `NG` whenever it repaints. A fullscreen
  custom sector that fills `NG` (like the viewport) must therefore **stay
  dirty** (`entity->repaint = true` at the end of its draw) so that any pass
  which repaints the node frame also repaints the custom sector right after it
  (same node, later entity index). Otherwise the frame's grey panel wins and
  the screen "goes grey" while FG/TL labels stay visible.
- `TRANSPARENT` entities are skipped when stamping the `SC` stencil, so clicks
  pass through them to whatever is below.

---

## 4. Plugin sector types (custom widgets)

Core widget types (`ST_SLIDER`, `ST_TEXTBOX`, `ST_NODE`, …) live in
`field.h`. Anything else registers at runtime:

```c
uint32_t t = field_register_sector(&(SectorHandlers){
    .create = my_create,   // allocate the extension struct
    .free   = my_free,
    .init   = my_init,     // called once after create (fieldCreateEntity)
    .set    = my_set,      // press handler (may be NULL — host can handle)
    .draw   = my_draw,     // paint into a layer within entity->bounds
});
```

- Bind the id to Scheme as a variable (e.g. `ST_VIEWPORT`) so `.scm` files can
  use `Type: ST_VIEWPORT`.
- The `draw` handler receives the entity; `entity->parent->parent` is the
  Field. Draw with `field_draw_ltrb_f` / `field_draw_segment_aa` /
  `field_frame_set` into e.g. `field->layer[NG]`, clipped to
  `entity->bounds`.
- For hit-testing beyond the stencil, keep your own per-pixel buffer filled
  during draw (exact screen→widget picking) — see `editor/viewport.h`
  (`field_viewport_pick`).
- Pattern to copy: `field/plugins/oscillograph.h` (library example) and
  `editor/viewport.h` (this project's voxel viewport).

---

## 5. Host loop contract (SDL3 host + GPU backend)

`editor/editor.h` is the SDL3 host (AGENTS.md §2 mandates SDL3 for this
project); `field/backend/field_glfw.h` remains as the reference GLFW host.
Per iteration:

1. Pump events — `SDL_PollEvent` when active, `SDL_WaitEventTimeout` when
   idle (the idle throttle: the Vulkan backend prefers MAILBOX, which never
   blocks, so an unconditional present loop would spin at 100% CPU).
2. Apply pending framebuffer resize (`field_resize_field` + renderer resize +
   full re-upload).
3. `field_new_frame(field)` — runs plugin frame hooks once.
4. If `field->repaint`: `field_draw_scene(field)`.
5. `renderer_begin_frame(ctx, &idx)` — **on out-of-date, resync to the real
   framebuffer size and skip the frame.**
6. Upload dirty layer rects (`renderer_update_layer_rect`) — **must happen
   after `begin_frame`** (it resets the per-frame command buffer) and before
   the render pass (copies are illegal inside it).
7. `renderer_begin_render` → `renderer_draw_layer` for BG, NG, FG, TL (and ST
   when staging) → `renderer_end_frame`.

Window handling that matters: size the field/renderer to the **actual
framebuffer** (`SDL_GetWindowSizeInPixels`), not the requested window size —
on Wayland/X11 the two can differ (compositor constrain, content scale). Map
window→field mouse coords with the window-size ratio (`editor_window_to_field`).
Pump events once before sizing so the initial pixel-size event is never
missed.

Resize path (`editor_apply_pending_resize`): `field_resize_field` re-anchors
anchored nodes and restamps stencils; then fix up fullscreen plugin entities
(`field_viewport_set_size`) and `renderer_resize` + full `renderer_upload_layer`
of every layer.

---

## 6. Input

Forward window events to the field input API with **field (framebuffer)
coordinates** (see §5 for the mapping): `field_hit_test` (mouse move),
`field_hit_test_drag` (move while dragging), `field_hit_test_down/up(f, x, y,
button_bitmask)` (`LMB`/`RMB`/`MMB`), `field_scroll`. The host reads modifiers
itself (SDL: `SDL_GetModState()`) to pick drag modes. After
`field_hit_test_down`, `field->pressed` is the pressed entity (compare against
your viewport entity handle to decide whether the click is an edit).
Drag-paint by re-applying the edit on cursor moves while pressed.

---

## 7. Rendering backends

Selected at configure time: `-DLOOM_RENDERER=vulkan` (default) or `opengl`.
Both implement the same `renderer_*` interface over a **RendererWindow**
(`field/backend/renderer_window.h`): an opaque window handle + platform tag
(`RENDERER_WINDOW_SDL3(win)` / `RENDERER_WINDOW_GLFW(win)`), selected at
compile time with `FIELD_PLATFORM_SDL3` / `FIELD_PLATFORM_GLFW` (GLFW is the
default when neither is defined, so the GLFW host keeps working). The backend
dispatches Vulkan instance extensions + surface creation and GL proc loading
+ swap on the tag (`field/backend/vulkan_backend.h` / `opengl_backend.h`).
Shaders in `shaders/`
are compiled to SPIR-V by `glslangValidator` at build time and `#embed`ed by
the backend; layer textures are uploaded with `renderer_upload_layer` /
`renderer_update_layer_rect` and composited in layer order by
`renderer_draw_layer`.

---

## 8. Verifying GUI changes

- `./loom --headless` — no window/GPU: builds the UI **through the s7 layout**,
  runs the voxel/pick/edit self-tests, composites one frame in software and
  writes `editor_headless.ppm`. All checks must pass. The headless suite also
  covers the toolbar's **gaussian splats** checkbox (`editor-splat-uid` in
  `editor/init.scm`): toggling it switches the viewport between hard voxel
  faces and the soft Gaussian cloud (editor/splat.h), and the tests check the
  splat cache (one splat per iso-zero surface face), splat normals, picking
  in splat mode, and that the surface is densely covered (not spotty).
- Interactive debug hooks (env-gated, in `editor/editor.h`, `main.c`):
  `LOOM_TEST_CLICK=x,y,LMB|RMB` injects a click after presented frame 2
  (e.g. `LOOM_TEST_CLICK=352,28,LMB` clicks the splat checkbox);
  `LOOM_TEST_SPLAT_ON_AT=<frame>` / `LOOM_TEST_SPLAT_OFF_AT=<frame>` drive the
  splat checkbox directly (window-size independent);
  `LOOM_TEST_BLOB=WxHxD` paints a W×H×D voxel box at (8,8,0) at frame 2
  (load-test the splat path at horde scale); `LOOM_WIN=WxH` overrides the
  window size; `LOOM_TEST_WIGGLE=1` drag-paints in a circle for frames 3..300;
  `LOOM_TEST_VIEW=rot,zoom,panx,pany` sets the viewport transform;
  `LOOM_PROFILE=1` prints per-phase ms every 30 frames;
  `LOOM_DUMP_FRAME=path` writes the composited layers to PPM every frame.
- stderr logs: `[input] press …` per click (includes `pressed_vp`, occupied
  count), `[render] presented #N` every 60 frames, `[editor] render mode: …`
  when the splat checkbox flips, `[splat] GPU compute path: …` on the first
  compute dispatch (Vulkan backend only — the OpenGL backend and `--headless`
  rasterize the same splats on the CPU).

---

## 9. Rules of thumb

- Never modify `field/` (submodule). Plugins register their own sector types;
  hosts embed the field headers.
- Declare widgets in `.scm`; C only binds primitives and reads back
  published handles (AGENTS.md rule 17).
- Keep per-frame work in C; Scheme is load-time/event-time only.
- When adding a node type: new `<prefix>.scm` + a line in `init.scm` +
  (if custom rendering) a plugin in `editor/`.
- Keep the repaint gotcha (§3) in mind for any fullscreen opaque sector.
