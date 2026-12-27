#version 450
/* mesh.vert — the mesh-slice vertex stage (editor/mesh_gpu.h).
 * One vertex layout for extracted chunks AND regular meshes: world position,
 * gradient normal, material id. Triplanar coordinates are derived from the
 * world position in the fragment stage (no UV attribute needed).
 *
 * The UBO block MUST match mesh.frag's declaration member-for-member. */

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in uint aMat;
layout(location = 3) in float aTw;   /* blend weight 0..1 toward the aNMat slot, interpolated */
layout(location = 4) in uint aNMat;  /* blend-neighbour material id (flat) */

layout(set = 0, binding = 0) uniform UBO {
    mat4  vp;
    mat4  light_vp;
    vec4  sun;        /* xyz: unit dir toward the light, w: intensity */
    vec4  view;       /* xyz: camera forward (into the screen), w: unused */
    vec4  params;     /* x: ambient, y: debug mode, z: time, w: point-light count */
    vec4  mats[8];    /* per material: rgb albedo, a: roughness */
    vec4  points[4];  /* per point light: xyz world position, w intensity */
    vec4  pcols[4];   /* per point light: rgb colour */
    vec4  tex;        /* x: albedo texture on (0/1), yz: world min xy, w: mapping
                         mode (0 planar XY, 1 triplanar) */
    vec4  tex2;       /* xyz: 1/world extent per axis (uv normalization), w: world min z */
    vec4  tex3;       /* x: texture-border blend on (0/1) — mix the vertex's
                         material slot with its blend-neighbour slot (vNMat)
                         by vTw instead of the hard flat material-id pick */
} ubo;

layout(push_constant) uniform PC {
    vec4 flash;      /* x: dirty-flash 0..1, y: chunk id, zw: unused */
} pc;

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) flat out uint vMat;
layout(location = 3) out vec4 vLightClip;
layout(location = 4) out float vTw;
layout(location = 5) flat out uint vNMat;

void main() {
    vWorld  = aPos;
    vNormal = aNormal;
    vMat    = aMat;
    vTw     = aTw;
    vNMat   = aNMat;
    vLightClip = ubo.light_vp * vec4(aPos, 1.0);
    gl_Position = ubo.vp * vec4(aPos, 1.0);
}
