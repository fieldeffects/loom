#version 450
/* overlay.vert — fullscreen quad for the mesh overlay pass. Reuses the
 * backend's quad vertex buffer (NDC pos.xy + uv, see field/backend/
 * vulkan_backend.h); the pipeline composites the offscreen-resolved mesh
 * image over the NG layer inside the backend's render pass. */

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;

layout(location = 0) out vec2 vUV;

void main() {
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
