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
 *                renderer_begin_frame, render_pass, present;
 *                per input event: cursor_at, drag:rotate/scale/pan/paint
 *   viewport.h — inside field_viewport_draw: vp:bg_grid, vp:collect, vp:sort,
 *                vp:faces, vp:hover
 *
 * --- debug log ---------------------------------------------------------------
 * STANDING RULE (AGENTS.md §8.1): all loom diagnostic output goes to
 * `loom-debug.log` NEXT TO THE RUNNING BINARY (e.g. build/linux-Release/
 * loom-debug.log), truncated at process start and flushed per line so a hang
 * or SIGKILL never loses the tail. Override with LOOM_LOG=<path>. Errors are
 * additionally written to stderr (LOOM_ERR). High-volume lines ([perf], [stats])
 * are file-only so an IDE console pipe can never block the loop. The file is
 * gitignored. Open once from main() via loom_log_open().
 */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#if defined(_WIN32)
    #include <windows.h>
#else
    #include <unistd.h>
#endif

[[maybe_unused]] static FILE* loom_log_fp = nullptr;

/** @brief Open the debug log (once): LOOM_LOG=<path> wins, else
 *         `<dir of the loom executable>/loom-debug.log`, truncated. */
[[maybe_unused]] static inline void loom_log_open(const char* argv0) {
    if (loom_log_fp) return;
    char path[1024];
    const char* env = getenv("LOOM_LOG");
    if (env && env[0]) {
        snprintf(path, sizeof path, "%s", env);
    } else {
        size_t len = 0;
#if defined(_WIN32)
        DWORD n = GetModuleFileNameA(nullptr, path, (DWORD)sizeof path);
        len = (n > 0 && n < sizeof path) ? (size_t)n : 0;
        while (len > 0 && path[len - 1] != '\\' && path[len - 1] != '/') --len;
#else
        const ssize_t r = readlink("/proc/self/exe", path, sizeof path - 1);
        if (r > 0) {
            path[r] = '\0';
            len = (size_t)r;
            while (len > 0 && path[len - 1] != '/') --len;
        }
#endif
        snprintf(path + len, sizeof path - len, "loom-debug.log");
    }
    loom_log_fp = fopen(path, "w");
    if (loom_log_fp) {
        const time_t t = time(nullptr);
        fprintf(loom_log_fp,
                "# loom debug log — %s# argv0=%s  LOOM_PERF=%d LOOM_TRACY=%d renderer=%s\n"
                "# log path: %s\n",
                ctime(&t), argv0 ? argv0 : "?",
#if defined(LOOM_PERF)
                1,
#else
                0,
#endif
#if defined(LOOM_TRACY)
                1,
#else
                0,
#endif
#if defined(LOOM_RENDERER_VULKAN)
                "vulkan",
#elif defined(LOOM_RENDERER_OPENGL)
                "opengl",
#else
                "?",
#endif
                path);
        fflush(loom_log_fp);
    } else {
        fprintf(stderr, "[loom] cannot open debug log %s — logging to stderr only\n", path);
    }
}

/** @brief Diagnostic line -> debug log file only (flushed per line). */
#define LOOM_LOG(...) do { \
    if (loom_log_fp) { fprintf(loom_log_fp, __VA_ARGS__); fflush(loom_log_fp); } \
} while (0)

/** @brief Error/warning -> stderr AND the debug log file. */
#define LOOM_ERR(...) do { \
    fprintf(stderr, __VA_ARGS__); \
    if (loom_log_fp) { fprintf(loom_log_fp, __VA_ARGS__); fflush(loom_log_fp); } \
} while (0)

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
