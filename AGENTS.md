> Living project guide for human developers and AI coding agents.
>
> **Status:** Engine architecture baseline
> **Scope:** A standalone isometric volumetric-field engine
> **Primary languages:** C23 and S7 Scheme

---

## 1. Purpose and Scope

This project builds an **engine**. The engine provides: platform integration, rendering, a volumetric voxel-field world, ECS, a scripting content plane, and asset/tooling infrastructure. Game design, content, and tuning live on the game side and in S7 data; they are not the engine's concern except where the engine must expose capability.

**Speed is the main purpose of this engine.** The world will hold a vast amount of voxels, so every subsystem — field storage, SDF maintenance, raymarching, editing — must be built and kept fast: cache-friendly cell layout, bounded dirty-region recompute, per-cell/per-pixel work in C (never Scheme), and optimization driven by profiling (Tracy), not speculation. When a design choice trades clarity for speed in a hot path, choose speed and document the cost; when it trades speed for clarity in a cold path, choose clarity.

---

## 2. Technology Decisions

| Area | Decision | Notes |
| --- | --- | --- |
| Main implementation language | **C23** | Engine runtime, simulation, all performance-critical code. All core dependencies (SDL3, Flecs, s7, TracyC) are C; the C ABI is the native seam |
| Platform layer | **SDL3** | Window, input, events, audio, time. Stable since January 2025 |
| Graphics API | **SDL3 GPU API** | Vulkan/Metal/D3D12 behind SDL's abstraction; shaders ported with **SDL_shadercross**. No raw Vulkan, no OpenGL |
| Embedded language | **S7 Scheme** | Content plane only: definitions, tuning tables, seeds, event hooks. Hot-reloadable |
| ECS | **Flecs** | C, dependency-free. Entity/component management and queries |
| Math | Minimal in-house headers; **cglm** as candidate if needs grow | GLM is C++ and is not available. Fixed ortho camera keeps the math surface small; do not pull in a large math dependency speculatively |
| World storage | Custom chunked **volumetric SDF field** | Per-cell signed distance, material ID, color/tint, flag bits |
| Asset interchange | **PLANE** (`.plane`) and stacks of `.plane` files | 16-byte LE header, row-major padded rows; zero-copy load via `plane.h`. Not an archive format; large painted assets stay PNG on disk |
| Surface construction | **Raymarched iso-zero surface**; no meshing pipeline | Renderer marches the filtered field per pixel; physics samples the field directly |
| Build system | **CMake** | Reproducible native builds; C23 standard flag enforced |
| Profiling | **Tracy** (TracyC client) | Introduce when there is measurable work; connect per-frame zones in the loop and in the raymarch dispatch |

These are project decisions, not claims that every choice is final forever. Any proposed replacement should include a concrete reason, migration cost, and effect on the architecture.

### C23 usage rules

- Compile as C (`-std=c2x`/C23), never as C++. Do not introduce C++ compilers, STL types, or C++ ABI dependencies into the engine.
- Use C23 features deliberately: `constexpr`, `nullptr`, `bool`, designated initializers, compound literals, `[[attributes]]` where the toolchain supports them. Gate bleeding-edge features behind a feature-test macro block in one header.
- Keep module boundaries C-ABI clean: opaque handles in public headers, no struct-layout leakage across subsystem boundaries.
- Every subsystem is a static library target with its own public header and an internal header. No cyclic includes; enforce with an include-order test if practical.

---

## 3. Architectural Principles

### 3.1 The field world is not ECS

The voxel field is a spatial data structure. It is not a collection of ECS entities.

**Flecs entities** represent gameplay objects: player, NPCs/enemies, projectiles, items, interactive objects, actors with gameplay identity. Enemy "voxel clouds" are field data with an ECS proxy entity; the entity holds handles and gameplay state, never the voxel payload.

**Field-world data** represents: chunk contents (SDF + material + tint + flags), field arithmetic scratch, dirty regions and SDF recompute state, acceleration/empty-space-skip structures, and streaming state.

Do not create one Flecs entity per cell. Gameplay objects refer to field data through stable IDs or handles; never store raw pointers across chunk reallocation or recompute.

### 3.2 C owns mechanism; Scheme owns content

The C core provides safe, explicit primitives for: field storage and arithmetic, SDF building and recompute, raymarch and render passes, ECS integration, movement and field-sampled collision, resource and asset loading (PLANE, PNG), audio, save/load, scheduling.

S7 Scheme is the **data-driven content plane**: perk and mutation definitions, material and tuning tables, run seeds, event hooks, authored encounter parameters. It is hot-reloadable.

**Do not route per-frame simulation, per-voxel loops, or per-pixel work through Scheme.** The per-frame simulation core stays in C for determinism and speed. Scheme changes *what the numbers are*, not how each frame is computed.

### 3.3 Keep subsystem boundaries explicit

Small interfaces between: platform layer (SDL3), renderer (SDL GPU), field-world subsystem, ECS/gameplay runtime, physics/collision (field sampling), s7 scripting runtime, asset/resource management (PLANE/PNG), audio, tooling.

Avoid SDL, GPU-API, Flecs, or s7 types leaking into unrelated subsystems. Prefer opaque handles and pure data structs at the seams.

The GUI library is `field/` (see **docs/gui.md** — the source of truth for the GUI library, its layer/repaint model, the s7 layout convention, plugin sectors, and the host loop contract). UI is declared in s7 (`editor/*.scm`), never constructed in C.

---

## 4. Field World Backbone

### 4.1 Representation

The world is a 3D grid of cells divided into chunks. The mesh slice (editor/sfield.h) uses **32 × 32 × 32** as the working default — still a hypothesis, not a permanent constraint; benchmark before changing it.

Each cell holds, minimally:

- **Signed distance** to the iso-surface (signed distance was chosen over plain density from the very start).
- **Material ID.**
- **Flag bits** (special state).

Keep the cell compact and cache-friendly. Do not add further per-cell fields pre-emptively; extend only when gameplay requires it.

### 4.2 SDF is maintained, never deferred

Signed distance is **computed and maintained when voxel data is authored or mutated**, via an in-house SDF builder (dilation/jump-flood-style recompute per dirty region). This is a commitment from day one, not a later format migration. Consequences:

- The edit path must budget for SDF recompute; there is no "raw voxels now, SDF later" mode.
- The SDF builder is a core engine component with its own tests, not a utility bolted onto the renderer.
- Dirty-region recompute must be bounded and measurable; Tracy-zone it.

### 4.3 Edits and field arithmetic

Edits update authoritative field data first. Rendered surfaces and physics views are derived and always rebuildable.

Field arithmetic is the shared grammar of everything alive:

- **Merge / growth = union** (min of distances).
- **Damage = subtract** (max with the cut shape's negated distance), with the same noise-displaced tear-and-knit shader language for player and enemies.
- **Consumption = literal volume transfer** (cells streaming from one field into the player's metaball field).

Basic edit flow:

1. Validate the requested edit.
2. Apply field arithmetic to authoritative data.
3. Mark the affected chunk region dirty, including adjacent chunks whose extraction read range (halo + gradient step, `SField.dirty_halo`) overlaps the edit.
4. Recompute SDF for the dirty region.
5. Remesh dirty chunks (Surface Nets or Dual Contouring, at most once per chunk per frame); upload only changed mesh buffers.
6. Notify gameplay systems through events.

The edit API is independent of the renderer. A field edit must be valid with rendering disabled or before any re-render.

### 4.4 Chunk coordinates and identity

Define world-to-chunk and world-to-local-cell conventions early.

Requirements:

- Correct handling of negative world coordinates (floor division, not truncation).
- Stable chunk identifiers.
- Explicit ownership of field data.
- No dangling references when chunks unload or recompute.
- Neighbour lookup across chunk boundaries, including SDF recompute reading one cell across a boundary.

### 4.5 Destructibility is first-class

Do not architect the world as static terrain plus destructible props. Geometry is a view over an editable field, and any of it can change. Structural collapse, debris simulation, and persistence of edits are future design topics; do not invent them as mandatory systems now.

---

## 5. Rendering Backbone

### 5.1 Camera and projection

Fixed orthographic isometric camera. No rotation, no zoom, no follow-lag unless explicitly designed later.

A conventional isometric-style ortho projection as the starting point:

``` c
screen_x = (world_x - world_y) * horizontal_scale;
screen_y = (world_x + world_y) * vertical_scale
           - world_z * elevation_scale;
```

Treat the scales as tunable presentation parameters. Exact angle, cell dimensions, and pixel density are not settled; see Open Decisions.

### 5.2 Surfaces are extracted meshes (Surface Nets / Dual Contouring), not raymarched

**Status change (mesh slice):** the render path is now CPU dual-grid
extraction into per-chunk triangle meshes, rendered through the regular mesh
pipeline. Two extractors are implemented side by side and **switchable at
runtime** (toolbar MESH radio, `LOOM_MESHER=dcon`, or
`editor_set_extractor`): **Naive Surface Nets** (editor/snets.h, default —
dual vertex = average of the edge zero-crossings) and **Dual Contouring with
QEF** (editor/dcon.h — dual vertex = quadric-error-function minimiser over
the crossings, clamped into its dual cell, so sharp edges/corners are kept).
Both emit the same per-chunk `SNMesh` triangle soup and share the ownership
rule, so the whole downstream (GPU upload, raster, picking, shaders, dirty
scheduling) is extractor-agnostic; switching marks every chunk dirty for a
full remesh. Raymarching, splats, and cube/face-quad render paths are all
prohibited as the final render path. See README.md for the meshing flow and
its guarantees:

- The iso-zero surface is extracted with one-cell-consistent dual vertices:
  crack-free across chunk borders (border vertices are bitwise identical on
  both sides — DC samples gradients in world-exact coordinates for this),
  no duplicated quads, gradient normals (never face normals), deterministic
  material assignment (never interpolated).
- Extraction reads a two-cell halo (geometry + normal gradients); a chunk
  emits exactly the primal edges whose first sample cell it owns, EXCEPT
  edges whose far sample cell lies outside the workspace bounds — the
  workspace boundary is never meshed as a side face (no "walls" at the grid
  edge), in both extractors. The volume data still spans the full workspace.
- Only dirty chunks remesh, at most once per frame; only changed mesh
  buffers upload. Empty and fully-solid chunks skip extraction.
- Meshes are derived render caches; the field stays authoritative for
  physics, picking, and edits (edit the field, mark dirty, remesh).
- The mesh renderer is editor/mesh_gpu.h (Vulkan, on the field backend's
  device); the software raster (editor/meshsw.h) is the headless/OpenGL
  fallback sharing the same camera/light/palette.

Keep distinct: world-space position, cell coordinates, camera projection, depth/visibility, and gameplay collision. They are five different systems that may share data but not code paths.

### 5.3 Player and enemies share one shader family

- **Player:** a regular mesh (or metaball-resolved mesh) rendered through the same mesh pipeline, lighting and material table as the extracted world — one code path for everything visible (proven by the chrome test ball in the slice).
- **Enemies:** authored voxel blueprints with bounded per-instance procedural noise (variation must never escape the authored silhouette), rendered through the same mesh pipeline and shader family.
- **World/environments:** hand-painted, traditionally authored assets composited with the volumetric elements. The dichotomy is law: the dead world is painted; everything that lives is a field.

### 5.4 Renderer responsibilities and milestones

The renderer consumes field and entity render data. It must not own authoritative field contents.

Initial rendering milestones:

1. Fixed orthographic isometric camera.
2. Full-screen raymarch pass over a small test field, iso-zero surface visible.
3. Correct depth handling for overlapping volumes.
4. Entities rendered alongside/into the field (player metaball).
5. Material, palette, and basic bioluminescent lighting.
6. Live visual response to field edits (damage subtracts visibly; interiors are exposed).
7. Noise-displaced tear-and-knit damage language shared across field actors.

Advanced lighting, shadows, ambient occlusion, and transparency arrive incrementally.

---

## 6. Flecs ECS Guidelines

Use Flecs for gameplay entities and their components.

Initial component candidates:

- `Transform`
- `Velocity`
- `Health`
- `Collider`
- `FieldRef` (stable handle into the field world; never a pointer)
- `AnimState`
- `Interaction`
- `ScriptData` (s7-defined content attachments)

Candidates, not a mandate to implement all immediately.

Guidelines:

- Keep frequently iterated component data compact (Flecs SOA layout does this if components stay small).
- Never put field arrays, SDF scratch, or GPU buffers inside components.
- Field ownership stays outside ECS; components hold handles.
- Start with a straightforward single-threaded update loop; parallel scheduling only when dependencies and profiling justify it.
- C23 and Flecs are both C: no binding layer is needed. Keep a thin naming/API wrapper if desired, but do not wrap Flecs in an abstraction that hides its query model.

---

## 7. S7 Scheme Integration

### 7.1 Boundary

A dedicated scripting subsystem owns the s7 interpreter and exposes a deliberate engine-content API.

Do not expose internal engine structs, GPU handles, or the Flecs API directly to Scheme. Prefer stable handles and explicit operations over unmanaged pointers.

### 7.2 Content plane, not behavior code

Scheme defines and tunes **data and hooks**:

``` scheme
(define-material 'flesh-mass
  (hardness 4)
  (tint palette:biolume-pink)
  (damage-shader 'tear-and-knit))

(define-mutation 'mitotic-bloom
  (cost 12)
  (growth-rate 1.4)
  (on-trigger 'split-player-mass))

(define-run-seed 20261213)
```

This is illustrative pseudocode for the intended content-facing experience, not a claim these functions exist.

### 7.3 Lifetime and safety

The C and s7 runtimes have different memory models.

- Define how Scheme values retained by C are protected from GC.
- Define how callbacks are released when scripts or entities unload.
- Never retain raw pointers to temporary s7 values.
- Pass entity identity across the boundary as stable handles.
- Make error handling explicit when Scheme callbacks fail (log, continue, isolate; never crash the engine on a content error).
- Keep bulk simulation and per-cell loops in C.

### 7.4 Development progression

1. Interpreter lifecycle and a `repl`/eval path.
2. Read tuning tables and definitions into engine data.
3. Register and invoke event hooks at deliberate integration points.
4. Hot reload of definitions and tables.

Hot reload is desirable but must follow correct interpreter/value lifetime management, not ad-hoc re-init.

---

## 8. SDL3 and Runtime Loop

SDL3 provides the platform foundation: window, input, events, audio, time, and the GPU device.

The initial runtime loop stays simple and deterministic:

1. Poll SDL events; update input state.
2. Run C gameplay systems (Flecs) on a fixed-step simulation as appropriate.
3. Apply field edits queued during simulation.
4. Recompute SDF dirty regions.
5. Invoke Scheme hooks at deliberate integration points (content hooks, not per-frame logic).
6. Update field/render derived data as required.
7. Render the frame via the SDL GPU API; present.

Exact fixed timestep, interpolation strategy, and hook cadence are open implementation decisions. **Do not tie simulation correctness to rendering frame rate.**

### 8.1 Debug log (standing rule)

All loom diagnostic output — lifecycle (`[editor]`), the per-frame stats line
(`[stats]`), verbose per-frame timing (`[perf]`, only in `LOOM_PERF` builds),
mesh-path notes (`[mesh]`) and errors — is written to **`loom-debug.log` next
to the running `loom` binary** (e.g. `build/linux-Release/loom-debug.log`,
`cmake-build-debug/loom-debug.log`). The file is truncated at process start
and flushed on every line, so it stays complete even if the process hangs or
is SIGKILLed. Override the location with `LOOM_LOG=<path>`. Errors are
additionally printed to stderr; high-volume lines (`[perf]`/`[stats]`) are
file-only so an IDE console pipe can never block the loop. `loom-debug.log` is
gitignored — never commit it.

To capture verbose per-frame timing, build the `linux-release-perf` CMake
preset (`cmake --preset linux-release-perf`, i.e. `-DLOOM_PERF=ON`), run, then
read the log file. Runtime knobs without a rebuild: `LOOM_REMESH_MS=<ms>`
(remesh budget per frame), `LOOM_PROFILE=1` (periodic `[prof]` line). Never
scrape an IDE console to get debug info — the log file is the source of truth.

---

## 9. Assets: PLANE and Tooling

The in-house container for engine-internal runtime and tooling data is **PLANE** (`.plane`, "Packed Linear Array, Nothing Else"):

- 16-byte little-endian header: `uint32 width`, `uint32 height`, `uint8 shift` (log2 bits per chunk), `uint32 flags` (32 user-defined bits), 3 reserved bytes (zero on write, ignored on read).
- Payload at offset 16, row-major, rows padded to whole bytes: `stride = ceil(width · 2^shift / 8)`; file is exactly `16 + height · stride` bytes.
- No magic, no version, no compression; interpretation lives in flags and filename conventions (`fog_mask.plane`).
- Uses: paint RGBA8 (shift=5), 1-bit masks (shift=0), palette indices (shift=2/3), voxel ID maps. Volume data = a **stack of `.plane` files**, which is the field pipeline's interchange form.
- `plane.h` (single-header C, zero-copy load) is the loader; large painted assets stay PNG-compressed on disk.
- **manifold** (the `manifold/` submodule, consumed read-only) is the voxel **asset exchange** container layered on PLANE: a `.manifold` asset = a manifoldscm manifest (`manifest.scm`, restricted Scheme) + cropped PLANE layer images (RGBA8, alpha = occupancy). Folder form is canonical for authoring/VC; packed single-file form (`MNF1` magic) is the built artifact. Engine save/load of editable volumes goes through manifold (see `editor/manifold_io.h`); raw `.plane` stacks remain the field pipeline's low-level interchange.

Tooling (importers, field sculpting, stack builders) is engine scope. Authoring environments (MagicaVoxel/Avoyd blueprints, painted art) are upstream of the pipeline and not the engine's concern.

---

## 10. Development Roadmap

Build vertical slices. Each milestone must compile and run before expanding the architecture.

### Milestone 1 — Application skeleton

- CMake project with C23 enforced and warnings-as-errors baseline.
- SDL3 window and event loop; logging; clean shutdown.

### Milestone 2 — GPU device

- SDL3 GPU device creation, swapchain, basic pipeline, clear/draw test.
- Shader cross-compilation wired via SDL_shadercross.
- Frame pacing and present; basic resource-lifetime conventions documented.

### Milestone 3 — Isometric camera proof

- Fixed ortho isometric projection.
- World/cell coordinate conventions established.
- Verify projection math and depth behavior with debug visualization (instanced cubes allowed here as debug viz only).

### Milestone 4 — Field storage

- Chunked 3D field: SDF, material, tint, flags per cell.
- Coordinate conversion and neighbour queries.
- Unit tests: negative coordinates, chunk boundaries, round-trips.

### Milestone 5 — SDF builder

- Authoring path: signed distance computed when field data is written.
- Dirty-region recompute (dilation/jump-flood style), including cross-boundary reads.
- Unit tests against analytic distances for primitive shapes.

### Milestone 6 — Mesh renderer

- CPU dual-grid extraction per chunk — Naive Surface Nets and Dual Contouring (QEF), switchable — crack-free, gradient normals.
- Regular mesh pipeline: depth, MSAA, directional shadows, PBR-lite materials.
- Small test world visibly volumetric and smooth under the fixed camera.

### Milestone 7 — Field edits and destruction

- Union/subtract/volume-transfer arithmetic.
- Dirty-region tracking and live SDF recompute.
- Damage visibly subtracts volume and exposes real interior.
- Edit API proven with rendering disabled.

### Milestone 8 — ECS and gameplay objects

- Flecs integration; player proxy entity with `Transform`/`FieldRef`.
- Basic movement with field-sampled collision.
- Entity rendering alongside the field (player metaball first slice).

### Milestone 9 — s7 content plane

- Interpreter lifecycle; stable handles; explicit callback error handling.
- Scheme-defined material and tuning tables driving engine parameters.
- Hot reload of definitions.

### Milestone 10 — Assets and persistence

- PLANE loader (`plane.h`) integrated; `.plane` stacks as field interchange.
- Save/load of authoritative field edits and entity state.

### Milestone 11 — Vertical-slice support

- Engine readiness for the game's first slice: one room, ~100 enemies as voxel clouds, fragment-raymarched metaball player, fixed camera.
- Profile with Tracy; optimize only from measurements.

Performance optimization and asynchronous recompute/marching must be driven by profiling, not added speculatively.

---

## 11. Engineering Rules for Agents

When working in this repository, coding agents should:

1. Read this file before proposing or implementing architectural changes.
2. Inspect existing code and build configuration before editing.
3. Prefer small, testable changes over broad rewrites.
4. Preserve the decisions in this document unless the task explicitly changes them.
5. Compile as C23 C, never C++; do not introduce C++ toolchain or STL dependencies.
6. Keep authoritative field data separate from derived views (SDF scratch, render state).
7. Keep field storage separate from Flecs entity storage; components hold handles, never payloads or pointers.
8. Keep hot loops, per-cell, and per-pixel work in C; Scheme is a content plane, not a per-frame language.
9. Maintain SDF on authoring and mutation; never defer distance recompute to a "later migration".
10. Avoid introducing dependencies without explaining their purpose and maintenance cost.
11. Add tests for coordinate conversion, chunk boundaries, field edits, SDF recompute correctness, and PLANE I/O.
12. Profile before claiming a performance optimization is beneficial.
13. Document public interfaces and non-obvious ownership/lifetime rules.
14. Do not silently add camera rotation, zoom, raymarch/splat/cube render paths, raw OpenGL, or non-volumetric terrain. The render path is extracted dual-grid meshes — Surface Nets or Dual Contouring (§5.2).
15. If a requirement is ambiguous, state the assumption. Ask before making an irreversible architectural choice.
16. Do not claim a feature is implemented unless it exists and has been verified.
17. Declare UI (nodes, entities, widget layouts) in s7 scripts, not in C — see docs/gui.md. Layout lives in `editor/common.scm` (shared helpers: the `sector` macro), one `.scm` per node type (`editor/viewport.scm`, `editor/toolbar.scm`, …) using the `<prefix>-width/-height/-id/-anchors/-descriptor` convention, and the entry point `editor/init.scm` which calls `load-module`/`place-node` per node over the `field/field_s7.h` bindings. C hosts the interpreter, binds constants/primitives (including plugin sector type ids like `ST_VIEWPORT`), and only reads back the handles/UIDs the scripts publish; per-frame updates to widgets go through the same bindings (`set-text`, …), never per-frame Scheme evaluation.
18. Debug info lives in `loom-debug.log` next to the loom binary (LOOM_LOG=<path> overrides) — see §8.1. Read that file for `[editor]`/`[stats]`/`[perf]`/`[mesh]` output; do not scrape IDE consoles, and never pipe loom's stderr through a console that can block.
19. Slider style rule (docs/gui.md): sliders that tune a parameter keep the grip style (`SS_GRIP`, `ui-slider-at`/`ui-label-slider`); sliders representing an amount — sizes, counts, positions, indices — use the ribbon style (`SS_RIBBON`, `ui-ribbon-at`/`ui-ribbon-label-slider`). "How much/many" → ribbon, "how strongly/which way" → grip.
20. The field GUI library (`field/` submodule) is work in progress: when a change is rational there, modify `field` directly (e.g. node visibility must erase the node's rect from all layers and stencils — `field_set_node_visible`) instead of working around it in the host. Commit in the submodule, push it, then bump the pointer in loom.
21. Never use magic UIDs. Every standard UID is built with `encode-uid` and read back with `decode-uid` (both in `editor/common.scm`): a 32-bit UID is `[ AA BB CC DD ]` — AA module id (`mt-viewport`, `mt-toolbar`, …), BB position, CC param type (`pt-node`/`pt-control`/`pt-text`), DD sequential param id. A raw hex UID literal (`#x200`, …) anywhere in the project is a bug; palette/colour hex literals are the only allowed `#x…` values in `.scm` files.
22. Mesh-baked slider rule: any **slider** whose value is baked into the extracted mesh at remesh time (extraction tunables NORM/WPOW/PROJ, texture-border BLEND width, and any future one) must queue its full remesh only when the grip is **released** — or when the value is set programmatically (headless/tests) — never mid-drag; mid-drag only the live value may update. Implement this with `editor_slider_at_rest()` + `editor_queue_full_remesh()` in the `editor_poll_*` functions in `editor/editor.h`, keeping a `*_applied` "last baked value" field per slider for the edge trigger. Discrete clicks (radios, toggles, buttons, the extractor switch) are not sliders and stay edge-triggered/immediate.

### Change proposals

For significant architectural changes, provide: the problem being solved, the proposed change, alternatives considered, impact on existing decisions, performance and complexity implications, and a migration/testing plan.

---

## 12. Open Decisions

These are not settled. Agents must not present guesses as established requirements.

- Exact isometric camera angle and projection scale parameters.
- Cell dimensions and target on-screen cell/pixel density.
- Chunk dimensions after benchmarking.
- Whether the world is finite, streamed, or procedurally expanded.
- Material encoding width and flag-bit allocation.
- Physics/collision approach beyond direct field sampling (gravity, debris, structural collapse are future topics, not commitments).
- Lighting model, and whether field edits affect dynamic shadows.
- Transparency and liquid representation in a raymarched pipeline.
- Save-file format and edit-persistence strategy.
- s7 hook scheduling and hot-reload semantics.
- Math library: in-house headers vs. cglm, decided when the real need appears.
- GPU feature floor: which SDL3 GPU backends and hardware are minimum-supported.
- Target platforms and minimum hardware.

---

## 13. Definition of an Early Technical Success

The first meaningful engine prototype demonstrates all of the following:

- A fixed isometric view of a genuinely volumetric SDF field, rendered as extracted dual-grid meshes — Surface Nets or Dual Contouring (no raymarching, no cubes, no splats).
- Cells small enough to support the intended organic pixel-like density.
- A chunked field representation with maintained signed distance.
- Field edits that visibly subtract and add volume, exposing real interiors.
- Correct dirty-region SDF recompute across chunk boundaries; remeshing is per-dirty-chunk, crack-free across borders.
- At least one entity moving with field-sampled collision (Flecs-managed once Flecs is integrated; the slice proves it with the test ball).
- One s7-defined tuning table driving engine parameters (materials, light, brush) through safe bindings.
- Extracted surfaces and regular meshes sharing the same lighting and material code.

This prototype validates the engine's central technical premise before any game content is built on it.

## 14. Version control

- All read-only git operations are always allowed — run them without asking.
- All other version control actions (commit, push, merge, rebase, stash,
reset, clean, tag creation, branch changes, etc.) only by explicit request.
- Feature branches are short-lived: when a feature is developed on a dedicated
branch, rebase it onto the target branch first, then merge, then delete the
branch — only the main branch (master in loom, main in field/) survives.

## 15. Git & GitHub Attribution Rules
- NEVER add `Co-authored-by:`, `Signed-off-by:`, or any AI attribution 
trailers to Git commit messages, pull request descriptions, or issues.
- NEVER modify `git config` (`user.name` or `user.email`) 
and NEVER pass `--author` when running `git commit`.
- All commits and PRs must be attributed solely to the local Git user.
