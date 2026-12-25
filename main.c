/**
 * @file main.c
 * @brief loom — mesh-slice engine entry point.
 *
 *   loom                interactive editor (SDL3 window + field GUI + mesh render path)
 *   loom --headless     self-test: volume + extraction + host integration +
 *                       software mesh render to editor_headless.ppm (no window)
 *   loom --bench        headless extraction / remesh / raster benchmarks
 *   loom-tests (CMake target) — data-level volume/meshing tests (tests/test_mesh.c)
 */
#include <stdlib.h>
#include <string.h>
#include "editor/editor.h"

int main(int argc, char** argv) {
    /* unbuffered stdout: a crash mid-run must not swallow diagnostics */
    setvbuf(stdout, NULL, _IONBF, 0);
    /* Debug log (AGENTS.md §8.1): loom-debug.log next to this binary, truncated
     * per run, flushed per line. LOOM_LOG=<path> overrides the location. */
    loom_log_open(argc > 0 ? argv[0] : "loom");
    /* Debug hook: LOOM_WIN=WxH overrides the editor window size (testing). */
    uint32_t w = EDITOR_WIDTH, h = EDITOR_HEIGHT;
    const char* sz = getenv("LOOM_WIN");
    if (sz) sscanf(sz, "%u,%u", &w, &h);
    if (argc > 1 && strcmp(argv[1], "--headless") == 0)
        return editor_headless(w, h);
    if (argc > 1 && strcmp(argv[1], "--bench") == 0)
        return editor_bench(w, h);
    return editor_run(w, h);
}
