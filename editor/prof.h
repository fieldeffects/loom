/**
 * @file editor/prof.h
 * @brief Profiling zones for the editor host (TracyC client, AGENTS.md §2).
 *
 * Usage (C has no RAII, so zones are an explicit begin/end pair inside a block):
 *
 *     { LOOM_ZONE("field_draw_scene"); ...work...; LOOM_ZONE_END(); }
 *
 * The macros expand to TracyC zone calls when the build has LOOM_TRACY defined
 * (CMake option LOOM_TRACY, default ON — the Tracy submodule builds only the
 * client library, and zones are near-zero-cost until a profiler connects).
 * With LOOM_TRACY off they compile to nothing, so hot loops stay clean.
 *
 * Zone placement (frame-pipeline Phase 0 instrumentation):
 *   editor.h   — per-frame: field_draw_scene, editor_upload_dirty,
 *                renderer_begin_frame, splat_gpu_frame, render_pass, present;
 *                per input event: cursor_at, drag:rotate/scale/pan/paint
 *   viewport.h — inside field_viewport_draw: vp:bg_grid, vp:collect, vp:sort,
 *                vp:faces, vp:hover, vp:splat_build, vp:splat_pick/raster
 *   splat.h    — inside splat_render_build: splat:sync, splat:project,
 *                splat:sort, splat:bucket; splat:chunk_rebuild per dirty chunk
 */
#pragma once

#if defined(LOOM_TRACY)

    #include <tracy/TracyC.h>

    /* ___loom_zone_ctx is block-scoped, so nested zones in nested blocks and
     * sequential zones in sibling blocks are fine; two zones on one line are
     * not — keep one pair per line. */
    #define LOOM_ZONE(name)     TracyCZoneN( ___loom_zone_ctx, name, 1 )
    #define LOOM_ZONE_END()     TracyCZoneEnd( ___loom_zone_ctx )
    #define LOOM_FRAME_MARK()   TracyCFrameMark
    #define LOOM_PLOT(name, v)  TracyCPlotF( name, (double)(v) )
    #define LOOM_MESSAGE(t, n)  TracyCMessage( t, n )

#else

    #define LOOM_ZONE(name)     ((void)0)
    #define LOOM_ZONE_END()     ((void)0)
    #define LOOM_FRAME_MARK()   ((void)0)
    #define LOOM_PLOT(name, v)  ((void)0)
    #define LOOM_MESSAGE(t, n)  ((void)0)

#endif
