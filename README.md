# loom — mesh-slice vertical slice

A vertical slice replacing the editor's render path with **extracted triangle
meshes**: a sparse, editable signed-distance volume as the authoritative
world, CPU dual-grid extraction into per-chunk meshes (**Naive Surface Nets**
or **Dual Contouring with QEF**, switchable at runtime), and a regular mesh
renderer (lighting, shadows, materials, debug views). The volume remains the
sole source of truth for physics and picking; meshes are derived, rebuildable
render caches.

```
sparse SDF volume (editor/sfield.h)
        │  brush edits (union / subtract / paint), SDF maintained per edit
        ▼
extractor: editor/snets.h (Surface Nets, default) or editor/dcon.h (DC+QEF)
        │  per dirty chunk, ≤1 remesh/frame; switch = full remesh
        │  position + gradient normal + material, crack-free across chunks
        ▼
mesh render path
        ├── GPU (Vulkan, editor/mesh_gpu.h): MSAA + depth + shadow map +
        │        PBR-lite + triplanar micro-detail + debug modes,
        │        composited over the field GUI
        └── software (editor/meshsw.h): same camera/light/palette,
                 z-buffered raster — `--headless` capture + OpenGL fallback
```

## Data layout

**Volume** (`editor/sfield.h`) — sparse map of `32×32×32`-cell chunks
(configurable at `sfield_init`), allocated lazily on first edit:

| per cell      | type    | notes                                        |
|---------------|---------|----------------------------------------------|
| SDF           | `float` | distance to the iso-zero surface, negative inside solid, clamped to ±64 |
| material id   | `uint8` | never interpolated; assigned by brushes      |
| flags         | `uint8` | runtime state (e.g. `SFIELD_CELL_EDITED`)   |

A chunk is 196 KB (`32³ × 6 B`). Unallocated space reads as `+64` (pure
empty). Chunk indices are stable (chunks are never removed), so meshes and
GPU buffers live in parallel arrays.

**Meshes** (`editor/snets.h` defines the shared format) — one `SNMesh` per
chunk: a non-indexed triangle soup of 28-byte vertices `{pos3f, normal3f,
mat u32}` (6 vertices per quad; per-quad materials need no index buffer or
provoking-vertex support). Empty and fully-solid chunks produce no geometry.

## Meshing flow (Surface Nets / Dual Contouring)

Two CPU extractors share one contract — `extract(SField*, chunk, ctx,
SNMesh*)` — and are switchable at runtime (toolbar **MESH** radio
SNETS/DCON, `LOOM_MESHER=dcon` for headless, `editor_set_extractor` in C;
`loom --bench` times both). Switching marks every chunk dirty for a full
remesh; the render path never notices. Extraction samples cell **centres**
(cell `(x,y,z)` → point `(+½,+½,+½)`):

- A **dual cell** is a 2×2×2 block of samples; when its 8 samples straddle
  iso-zero it gets one vertex:
  - **Surface Nets** (`editor/snets.h`): the average of its 12-edge
    zero-crossings (linear interpolation — smooth silhouettes, no
    stair-steps). The mesh panel's **PROJ** slider (0..2, default 0) then
    Newton-refines that vertex onto the true iso-surface of the trilinear
    field (`x ← x − f·∇f/|∇f|²`, sampled world-exact, so border vertices
    stay bitwise identical) — 0 keeps the plain average.
  - **Dual Contouring** (`editor/dcon.h`): the QEF minimiser
    `min Σ (nᵢ·(x−pᵢ))²` over the edge crossings (pᵢ, with nᵢ the field
    gradient at pᵢ), Tikhonov-regularised toward the crossing centroid and
    clamped into the dual cell — sharp edges/corners are reproduced where
    snets rounds them. The mesh panel's **WPOW** slider (0..4, default 0)
    additionally weights each crossing row by `|nᵢ·eᵢ|^WPOW` (edge alignment
    with its own gradient — the classic sharp-feature weighting); 0 keeps
    uniform weights.
- **Geometry styles** (mesh panel **STYLE** radio, one row; applies to the
  active extractor, default **SMOOTH** = bitwise classic): **STRICT**
  quantizes normals to the dominant axis and snaps vertices to cell-boundary
  planes (flat axis-aligned faces, crisp edges); **CRYSTAL** snaps normals to
  the nearest of 26 crystallographic directions ({100}/{111}/{110}) and bakes
  flat per-quad facet normals — a faceted gemstone look. All styles are pure
  functions of world samples, so border vertices stay bitwise identical
  (watertightness-tested for both extractors).
- Mesh-baked **sliders** (mesh panel **NORM**/**WPOW**/**PROJ**, texture panel
  **BLEND width**) queue their full remesh when the grip is **released** (or
  the value is set programmatically) — never mid-drag: mid-drag only the live
  value moves, so dragging never stalls the frame on a remesh; the net updates
  as soon as you let go. This is a standing rule (AGENTS.md #22), implemented
  via `editor_slider_at_rest()` + `editor_queue_full_remesh()`.
- A **primal edge** (two adjacent samples along an axis) that straddles
  iso-zero emits one **quad** joining the 4 dual vertices around it. Winding
  flips by the sign of the first sample, so front faces point out of the
  solid everywhere.
- **Ownership** (crack-free + duplicate-free): a chunk emits exactly the
  edges whose *first sample cell* it owns — every edge has exactly one owner,
  and border vertices are recomputed from identical world samples by identical
  code on both sides, so they are **bitwise identical**: no cracks, no normal
  seams, no duplicated quads. (DC samples its QEF gradients in world-exact
  integer+fraction coordinates precisely so this holds — a chunk-local float
  coordinate loses low fraction bits to rounding and opens ~1e-5 cracks.)
  Verified by the 8-chunk watertightness test for BOTH extractors
  (`tests/test_mesh.c`: every edge of the union mesh appears exactly twice).
- **Workspace boundary**: an edge whose *far* sample cell lies outside
  `[bmin, bmax)` is never meshed, so the volume has no vertical side faces at
  the grid edge (the far sides never had any — their boundary edges have no
  owner chunk). The volume data still spans the full grid xy; only the
  boundary face is skipped, in both extractors. Pinned by the full-grid-slab
  test (0 boundary wall triangles for snets and dcon).
- **Halo**: extraction reads a 2-cell halo — one cell feeds geometry, the
  second feeds per-vertex normal gradients so central differences at border
  vertices never clamp on either side.
- **Normals** are the negated-free gradient of the trilinearly interpolated
  field (`+grad` points out of solid — the SDF grows away from it), never
  triangle faces.
- **Materials**: a quad carries the material of the solid cell of its
  bracketing pair — deterministic, never interpolated. Triplanar coordinates
  are derived in the fragment shader from world position (no UV attribute;
  currently driving a subtle procedural micro-detail, ready for an atlas).

## Editing pipeline

Brushes are analytic rounded boxes (spheres are the `half == round` case):

1. `sfield_brush_*` stamps the brush SDF into every cell of the brush AABB
   (+2 cells margin, so the whole near-surface band gets exact distances):
   **union** = `min`, **subtract** = `max(-d)`, **paint** = recolour solid
   cells inside the brush.
2. Every touched chunk plus every neighbour whose extraction read range
   (2-cell halo + `ceil(h)` gradient step, tracked in `SField.dirty_halo`,
   host-set from the NORM slider) overlaps the edit AABB is marked mesh-dirty —
   a too-small halo leaves stale border vertices in un-remeshed chunks and
   opens gaps at dirty-region borders (regression-tested at h=2).
3. The host consumes the dirty set **once per frame** — each chunk is
   re-extracted at most once per frame. In the interactive loop the remesh is
   **budgeted** (`editor_remesh_frame`): 6 ms on busy frames, 16 ms on
   otherwise-idle frames, and pending dirty chunks count as frame work so the
   event pump doesn't idle-wait during a drain. A GENERATE-sized dirty set
   (e.g. ~0.9 s of remesh at 1024×1024) therefore drains over frames instead of
   freezing the UI in one frame; extraction reads the field, never neighbour
   meshes, so deferring chunks stays crack-free. Tests/bench use the
   unlimited `editor_remesh_dirty`. The stats line shows `REMESH --` on
   frames with no dirty chunks (the EMA only updates on active frames); the
   on-panel line is compact (31-char textbox) and the full stats go to stderr.
4. Only meshes whose `revision` moved are uploaded (`mesh_gpu_frame`);
   uploads are counted per frame in the stats line.

Edits are driven from the panels (s7-declared): the brush widget's ADD/SUB
radio group and brush-radius slider, and the texture widget's TEX radio grid
(2x8 caption-less radios, slots 1..6 usable — the picked texture
index is stamped as the cells' material id, so net parts drawn with n render
with `assets/n.png` (n = 1..6) when the TEXTURE switch is
on), applied at the picked surface point (orthographic ray vs the extracted
triangles, Möller–Trumbore). The texture widget's BLEND toggle smooths the border
between ANY two texture slots: extraction bakes a per-vertex blend weight
(fraction of the neighbour material in a cell neighbourhood, radius set by the
BLEND slider, plus the neighbour material id) that the renderers interpolate,
instead of the hard per-quad material pick. The texture widget's FILL button (droplet icon, the square
right of the 2x8 TEX grid) stamps a 1-cell-thick layer of the selected TEX
index on top of the existing terrain — one new solid cell above each column's
topmost solid cell, existing cells untouched, empty columns skipped (each
click stacks its own layer).

## Rendering and engine integration

- **One lighting/material code path** for extracted surfaces and regular
  meshes: the mesh pipeline takes extra regular meshes through the same
  pipeline, uniform and material table as the extracted chunks (the extras
  path; the editor currently draws only the extracted world).
- **Lighting**: directional sun + ambient, Lambert diffuse, Blinn-Phong
  specular scaled by `(1 − roughness)` — PBR-lite (not full PBR; reported
  as such), one 2048² shadow map with 3×3 PCF and slope-scaled bias.
- **Antialiasing**: the mesh pass renders at the backend's MSAA sample count
  (silhouette AA). No post-processing.
- **Render views** (toolbar `VIEW` cycles; also `LOOM_TEST_VIEW2=<mode>`):
  lit surface-nets / wireframe / normals /
  material ids / SDF slice / dirty-chunk flash.
  The SDF slice shows the
  ±6-cell distance band on one z-plane; the wheel scrolls the plane while in
  that mode, and brush stamps move it only while the SDF view is active
  (clicking in other modes no longer jumps the layer you see later).
  Separately, the mesh widget's **VOXWIRE** toggle (hexagon-3d icon) draws the
  occupied cells as a voxel WIREFRAME overlay on top of the current view — in
  every view mode, not as a mode of its own. The overlay is SN-clipped to the
  viewport node (never over the GUI panels), edges are coloured by a z-axis
  hue gradient (red at the floor -> magenta at the ceiling), and drawn with
  the opacity set by the mesh widget's **OPACITY** slider (0..1, default 0.5 =
  50% transparent over the main view). Hover marker and light gizmos live in
  the TL layer above the overlay so their redraws never erase it.
- **s7 content plane**: `editor/tuning.scm` — sun direction, ambient and
  intensity, brush defaults and the material table (id, rgb, roughness,
  metallic) — read back by the host at startup (AGENTS.md §3.2: Scheme
  defines *what the numbers are*).
- **manifold interchange** (the save/load path): `sfield_save_manifold` /
  `sfield_load_manifold` (editor/manifold_io.h) write/read a `.manifold`
  voxel asset using the vendored manifold/ submodule format (SPEC.md):
  folder form `loom-save.manifold/` = `manifest.scm` (manifoldscm manifest:
  dims, axis z, palette encoding, palette = material table, cropped layer
  rects, empty slices omitted) + `layers/NNN.plane` (PLANE shift=5 RGBA8:
  alpha = occupancy, R = palette/material id). The exact float SDF rides in
  `sdf/NNN.plane` slices referenced via `(meta (sdf-dir "sdf"))` — unknown
  keys are ignored by conforming readers, so the asset stays valid for
  other tools while our round-trip stays cell-exact. Load accepts folder
  AND packed (`MNF1`) forms, parsed + validated with the manifold library's
  own reader (`manifold_validate`, `manifold_image_decode`); foreign
  occupancy-only assets get a ±0.5 cell band and a full remesh.
  Raw PLANE stacks remain in `sfield_save/sfield_load` for the data-level
  tests (plane/plane.h, AGENTS.md §9).

## Known tolerances and limitations

- **SDF composition** (`min`/`max` brushes) is sign-exact and exact within
  ~2.5 cells of every new surface (the band Surface Nets interpolates in);
  deep interior/exterior magnitudes can stay stale until a brush reaches
  them, and saturate at the ±64 clamp. This never moves the iso-surface or
  near-surface normals; it is the standard CSG-composed-SDF trade-off.
- Face culling is disabled on the mesh/shadow pipelines (depth handles
  self-occlusion); the winding was verified outward by the CPU tests, but
  culling is deferred until the Vulkan-side orientation is confirmed
  on-device.
- The software path renders plain Lambert (no MSAA/shadows/debug modes) —
  it is the verification/fallback raster, not the target look.
- Save/load writes a `.manifold` asset with per-slice cropped rects (empty
  slices omitted) + meta-referenced exact SDF slices — cell-exact round-trip
  for our own assets; foreign occupancy-only assets load with a ±0.5 band.
- One directional light, one shadow map; no ambient occlusion, no
  transparency (per AGENTS.md these arrive incrementally).

## Building and running

All third-party code lives in git submodules (`field`, `plane`, `manifold`,
`glfw`, `s7`, `third_party/…`) — after cloning:

```powershell
git submodule update --init --recursive
.\build-windows.ps1                # Vulkan + Tracy, clang, Release
.\build-windows.ps1 -Renderer opengl   # software-mesh build
cd build\windows-clang-Release
.\loom.exe                         # interactive editor
.\loom-tests.exe                   # data-level tests (tests/test_mesh.c)
.\loom.exe --headless              # host-integration tests + PPM capture
.\loom.exe --bench                 # extraction / remesh / raster timings
```

On **Linux** (clang + ninja + python3; all deps still build from source, no
system SDK needed):

```bash
git submodule update --init --recursive
./build-linux.sh                    # Vulkan + Tracy, clang, Release -> build/linux-Release
./build-linux.sh --renderer opengl  # software-mesh build (needs system OpenGL dev libs)
./build/linux-Release/loom          # interactive editor (needs a display + Vulkan)
./build/linux-Release/loom-tests    # data-level tests (tests/test_mesh.c)
./build/linux-Release/loom --headless   # host-integration tests + PPM capture
./build/linux-Release/loom --bench      # extraction / remesh / raster timings
```

**CLion/CLion Nova:** the repo root has `CMakePresets.json` — reopen the
project and the presets appear as CMake profiles (Settings → Build, Execution,
Deployment → CMake → CMake Presets): `linux-debug`, `linux-release`,
`linux-release-perf` (Release + `LOOM_PERF=ON` verbose `[perf]` timing) on
Linux, `windows-debug` / `windows-release` on Windows. They use the same
build directories as the scripts above (`build/linux-Release`, …), so CLI and
IDE builds share artifacts. Note the Debug profile is `-O0` — use
`linux-release` for real performance numbers. Command-line equivalents:
`cmake --preset linux-release && cmake --build --preset linux-release`.

### Utilities

- `png2manifold` (built alongside everything else, `utility/png2manifold.c`) —
  extrude a PNG's colour data into a `.manifold` voxel asset:
  `./build/linux-Release/png2manifold assets/1.png out.manifold 8 [name]`
  writes the folder form (`out.manifold/manifest.scm` + one identical
  `layers/NNN.plane` per z slice; dims `png_w × png_h × depth`, axis z,
  encoding rgba). Rule: every PNG pixel becomes the same colour in **all**
  z layers; pixel alpha < 128 → empty voxel, otherwise solid (SPEC alpha is
  0/255). The tool self-validates the written asset with the manifold
  library before exiting 0, and the result loads directly via the editor's
  LOAD (`sfield_load_manifold`).

The windowed run needs a Vulkan driver and a Wayland or X11 session: the
Vulkan-Loader submodule is built with the platform WSI surface extensions on
Linux (Wayland always — it dlopens `libwayland-client` at runtime; XCB/Xlib
only when pkg-config finds `xcb`/`x11` dev packages), because SDL3 creates the
`VkSurfaceKHR` through the loader.

`s7/` is pinned at `c0c59cb` (fieldeffects/s7), the commit the former vendored
copy came from. That upstream pin predates C23-on-MSVC-clang, so the build
compiles a configure-time patched copy from the build dir instead of touching
the submodule — see `cmake/s7.cmake`. On glibc the force-included patched
`s7.h` would otherwise pull in `features.h` before `s7.c`'s own
`#define _GNU_SOURCE`, leaving `qsort_r` undeclared, so `cmake/s7.cmake` also
passes `-D_GNU_SOURCE` on non-Windows. `glfw/` (tag 3.4) is the reference host
for `field/backend/field_glfw.h`; nothing links it yet.

A fresh window opens on an **empty grid** (no chunks) — terrain is
generated on demand from the dedicated **TERRAIN** panel (left column, right
under the lights panel, shown/hidden by the sidebar's mountain toggle;
`editor/terragen.scm`): **SIZE X / SIZE Y** (terrain size in cells, 32..2048 —
2048 max for now; applied on **GENERATE**, which resizes the workspace and the
ground grid to match, centred on the origin, z extent unchanged), **MAX H**
(max elevation), **FEATURE** (noise feature size), **SEED** (deterministic —
same seed gives identical terrain, parameters logged to stdout), **ROCKS**
(boulders), then **GENERATE** (clears the volume and generates heightmap
terrain: fractal value noise, one exact-box UNION stamp
per column, one uniform material — the `loom-brush-material` tuning value;
the terrain spans the full workspace x/y, the same xy size as the ground grid)
and **CLEAR**
(back to the empty grid). The **LIGHTS** panel (left column, right after
the texture widget, shown/hidden by the sidebar's lamp-2 toggle;
`editor/lights.scm`) edits the sun (the **SUN** group label over **X/Y/Z**
direction, **INT**, **AMB** ambient — initialised from `tuning.scm`) and
manages up to 4 point lights (the **LIGHTS LIST** ListView picks one — row 0
is the sun, row i is Point i — and the **POINT** group label over its
**X/Y/Z** position, **R/G/B** colour, **INT** intensity sliders; **ADD POINT** appends one above the origin and selects
it, **DEL POINT** removes the selected one; the **GIZMOS** toggle (gizmo icon,
row above the buttons) shows/hides all light gizmos — point markers, the sun
arrow, and the axis triad). Point lights are unshadowed,
distance-attenuated Lambert in both render paths. Each light (point lights and
the sun, which has an arrow gizmo from the workspace centre) is drawn as a
60 px diamond marker — **pal-green (#C3E88D) when selected, pal-accent
(#009688) otherwise, both solid** — and **click a marker with LMB or
RMB to select that light** (Blender-style; no painting on a marker click),
then Blender-style keys transform it: **G** grab (slide on the
light's z-plane), **S** scale intensity, **R** rotate (orbit around the
origin); **X/Y/Z** while transforming constrain to that axis, **LMB/Enter**
confirms, **RMB/Esc** cancels. Controls: **LMB** brush
(mode per toolbar; drags are z-locked at press),
**RMB** never draws — it only selects (click a light marker or the sun gizmo),
**ALT+LMB** rotate, **SHIFT+LMB** zoom, **MMB** pan, **Esc**
quit. The **wheel** over a slider adjusts it by its fine step (the readout
and grip follow); over the viewport it scrolls the SDF slice in SDF mode.
Every slider (toolbar, terragen, lights) is narrow and followed by a
value readout field. Toolbar: ADD/SUB brush radio + FREEZE toggle (stack-push
icon; when on, ADD/SUB stamp only a 1-voxel-thick layer, XY radius from the
BRUSH slider) + SHAPE radio (circle/square icons: ball vs cube footprint) + CONG toggle
(congruent-to icon, freeze-mode only: the 1-layer stamp follows the terrain
height per column, referenced to the mesh as of brush PRESS — edits made during
the same press..release drag are ignored, so dragging over the same spot
restamps one layer instead of piling up; the next stroke re-snapshots),
TEX 1..6 texture-index
radio, BRUSH radius, NORM slider
(surface-nets normal gradient step h, in cells), VIEW
debug-cycle, VOXWIRE toggle (hexagon-3d icon: voxel wireframe overlay on top
of any view), SAVE/LOAD as a `.manifold` asset (`loom-save.manifold/`), live
stats line (remesh ms, dirty chunks, triangles, buffer uploads, memory).

## What is verified (and how)

| claim | evidence |
|---|---|
| SDF matches analytic near the surface; composition keeps signs | `loom-tests` (axis sweep + carve test) |
| Smooth silhouette, no stair-steps | perimeter/ideal-circle = 0.90 at 8× (cube stairs ≈ 1.27) — `loom-tests` |
| Watertight across chunk borders, no duplicated quads | 8-chunk sphere-at-corner edge census: every edge exactly twice — `loom-tests` |
| Same seed → byte-identical meshes | `loom-tests` determinism test |
| Dirty-region remeshing (≤1 extract/chunk/frame, exact dirty set) | `loom-tests` |
| PLANE save/load cell-exact + identical re-extraction | `loom-tests` |
| `.manifold` asset round-trip cell-exact + identical re-extraction (manifold/ submodule reader + validator) | `loom --headless` checks |
| Host integration: UI handles, brush-via-screen-pick, radio modes, save/load, SDF slice, software render | `loom --headless` checks + `editor_headless.ppm` |
| Timings (cold extract, dirty remesh, software raster, save) | `loom --bench` |

The **GPU path** (mesh pipeline, shadows, overlay composite) is built on the
field backend's device exactly like the old splat compute path, but its
visuals need a windowed run on real hardware — run `loom.exe` and cycle the
VIEW modes; stderr logs the per-frame stats line (`LOOM_PROFILE=1` adds
phase timings).

**Debug log:** all diagnostics (`[editor]` lifecycle, per-frame `[stats]`,
verbose `[perf]` in `LOOM_PERF` builds, `[mesh]`, errors) are written to
**`loom-debug.log` next to the running `loom` binary** — truncated each run,
flushed per line, so it survives a hang/kill. `LOOM_LOG=<path>` overrides the
location; the file is gitignored (AGENTS.md §8.1). Errors also go to stderr;
`[perf]`/`[stats]` are file-only so an IDE console can never block the loop.

Debug levers for a blank viewport (also printed on frame 2: a one-shot
`[mesh] probe` line with the SN stencil value at the viewport centre, the
expected node index, triangle count and GPU-path status):

- `LOOM_MESH_SW=1` — force the software raster path (skips the GPU mesh
  path entirely). Meshes appear → the fault is in the GPU path; still
  blank → extraction/sync.
- `LOOM_PERF=ON` (CMake option, rebuild; preset `linux-release-perf`) — verbose
  `[perf]` timing in `loom-debug.log`: per-frame phase totals (pump/mid/draw/
  begin/upload/mesh/pass/present), every budgeted remesh batch with
  dirty-remaining, and the GENERATE phase split (resize / heightmap / fill).
- `LOOM_REMESH_MS=<ms>` — runtime override of the remesh budget per frame
  (6 ms busy / 16 ms idle, `EDITOR_REMESH_BUDGET_S`) without a rebuild.
- `LOOM_MESH_NOSNCLIP=1` — composite the mesh overlay everywhere, without
  the viewport-node SN clip. Meshes appear → the SN stencil content is the
  fault; still blank → the offscreen mesh pass.
- `LOOM_MESH_DUMP=1` — on the 4th frame, read back the offscreen resolved
  mesh image and write `mesh_resolve.ppm`. World visible in the PPM → the
  mesh pass rendered fine and the overlay composite is the fault; empty
  PPM → the mesh pass itself produced nothing.

Console output is unbuffered, so a crash never swallows the startup
lines (`[editor] startup`, `[mesh] GPU path ready…`, `[mesh] probe: …`).

## Repository map (slice-relevant)

```
editor/sfield.h     authoritative sparse SDF volume (+ brushes, scene, PLANE IO)
editor/snets.h      CPU Naive Surface Nets extraction (+ the shared SNMesh format)
editor/dcon.h       CPU Dual Contouring with QEF extraction (switchable with snets)
editor/meshsw.h     shared camera math + software raster + mesh picking
editor/mesh_gpu.h   Vulkan mesh render path (Vulkan builds only)
editor/viewport.h   viewport plugin: view transform, grid, SDF slice, hover
editor/editor.h     host: world lifecycle, remesh scheduler, input, toolbar,
                    terragen + lights nodes, bench, headless suite
editor/*.scm        UI + tuning + palette (s7 content plane; palette.scm is
                    THE UI colour file — all UI colours come from it)
shaders/mesh.*      mesh pipeline (lighting/shadow/debug modes)
shaders/shadow.*    depth-only shadow pass
shaders/overlay.*   in-pass composite of the mesh image over the GUI
tests/test_mesh.c   data-level tests (fast small TU)
```
