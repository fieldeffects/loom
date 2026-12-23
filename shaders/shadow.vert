#version 450
/* shadow.vert — depth-only shadow pass for the directional light
 * (editor/mesh_gpu.h). Same vertex layout as mesh.vert. */

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in uint aMat;

layout(set = 0, binding = 0) uniform UBO {
    mat4  vp;
    mat4  light_vp;
    vec4  sun;
    vec4  view;
    vec4  params;
    vec4  mats[8];
} ubo;

void main() {
    gl_Position = ubo.light_vp * vec4(aPos, 1.0);
}
