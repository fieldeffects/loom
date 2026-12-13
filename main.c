/**
 * @file main.c
 * @brief loom — voxel editor entry point.
 *
 *   loom                interactive editor (GLFW window + field GUI + GPU backend)
 *   loom --headless     self-test: voxel world + pick/add/delete + software
 *                       render to editor_headless.ppm (no window needed)
 */
#include <string.h>
#include "editor/editor.h"

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--headless") == 0)
        return editor_headless(EDITOR_WIDTH, EDITOR_HEIGHT);
    return editor_run(EDITOR_WIDTH, EDITOR_HEIGHT);
}
