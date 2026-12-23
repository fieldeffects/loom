#version 450
/* overlay.frag — composite the resolved mesh image over the field GUI.
 * Premultiplied alpha (the mesh pass writes alpha=1 where geometry, the
 * offscreen target clears to 0). Clips to the viewport node by comparing
 * the SN node-stencil texture against the viewport node id, so toolbar
 * panels drawn on top of the viewport keep their pixels. */

layout(set = 0, binding = 0) uniform sampler2D sceneTex;
layout(set = 0, binding = 1) uniform sampler2D snTex;

layout(push_constant) uniform PC {
    vec4 clip;      /* x: viewport node index, yzw: unused */
} pc;

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;

void main() {
    ivec2 pix = ivec2(gl_FragCoord.xy);
    /* the SN layer texture is UNORM: the node index is stored in the red
     * byte, so denormalize exactly like the proven splat.comp clip did.
     * pc.clip.y = 1 (LOOM_MESH_NOSNCLIP) bypasses the clip for debugging. */
    const int sn = int(texelFetch(snTex, pix, 0).r * 255.0 + 0.5);
    if (pc.clip.y < 0.5 && sn != int(pc.clip.x + 0.5)) {
        outColor = vec4(0.0);
        return;
    }
    vec4 c = texture(sceneTex, vUV);
    outColor = vec4(c.rgb * c.a, c.a);
}
