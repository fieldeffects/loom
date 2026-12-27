#version 450
/* mesh.frag — PBR-lite lighting for the mesh slice, shared by extracted
 * chunk surfaces and regular meshes (the whole point: one code path).
 *
 *   diffuse  = albedo * (ambient + sun * NdotL * shadow)
 *            + sum over point lights of albedo * pcol * NdotL * attenuation
 *              (point lights are unshadowed for now)
 *   specular = Blinn-Phong scaled by (1 - roughness), metal tinted
 *   + 3x3 PCF shadows from the directional shadow map
 *   + triplanar procedural micro-detail from world position (no texture
 *     assets shipped yet: the triplanar coordinates drive a subtle value
 *     noise break-up, ready to swap for a real atlas later)
 *
 * Debug modes (ubo.params.y): 0 lit, 2 normals, 3 material ids, 5 dirty-flash.
 * Wireframe (mode 1) is a pipeline variant (polygon line mode); the SDF
 * slice (mode 4) is a software overlay drawn by the viewport plugin. */

layout(set = 0, binding = 0) uniform UBO {
    mat4  vp;
    mat4  light_vp;
    vec4  sun;
    vec4  view;
    vec4  params;     /* x ambient, y mode, z time, w point-light count */
    vec4  mats[8];
    vec4  points[4];  /* xyz world position, w intensity */
    vec4  pcols[4];   /* rgb colour */
    vec4  tex;        /* x: albedo texture on (0/1), yz: world min xy, w: mapping
                         mode (0 planar XY, 1 triplanar) */
    vec4  tex2;       /* xyz: 1/world extent per axis (uv normalization), w: world min z */
    vec4  tex3;       /* x: texture-border blend on (0/1) — mix the vertex's
                         material slot with its blend-neighbour slot (vNMat)
                         by vTw instead of the hard flat material-id pick */
} ubo;

layout(set = 0, binding = 1) uniform sampler2D shadowTex;
/* TEXTURE checkbox: one albedo texture per texture index — binding 2+n holds
 * assets/<n+1>.png; a fragment whose (flat) material id is n+1 samples slot
 * n (mat 1 -> 1.png … mat 6 -> 6.png; any other material falls back to slot 1) */
layout(set = 0, binding = 2) uniform sampler2D albedoTex1;
layout(set = 0, binding = 3) uniform sampler2D albedoTex2;
layout(set = 0, binding = 4) uniform sampler2D albedoTex3;
layout(set = 0, binding = 5) uniform sampler2D albedoTex4;
layout(set = 0, binding = 6) uniform sampler2D albedoTex5;
layout(set = 0, binding = 7) uniform sampler2D albedoTex6;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) flat in uint vMat;
layout(location = 3) in vec4 vLightClip;
layout(location = 4) in float vTw;   /* interpolated blend weight toward vNMat */
layout(location = 5) flat in uint vNMat;   /* blend-neighbour material id */

layout(push_constant) uniform PC {
    vec4 flash;
} pc;

layout(location = 0) out vec4 outColor;

/* Sample the albedo slot for material id m (mat n -> binding 2+n-1 =
 * assets/<n>.png; other ids fall back to slot 1). With the border BLEND on
 * (ubo.tex3.x), the caller mixes slot(vMat) with slot(vNMat) by vTw — the
 * per-vertex fraction of the neighbour material baked in at extraction —
 * which smooths the border between ANY two texture slots, not just 1/2. */
vec3 tex_slot(uint m, vec2 uv) {
    if (m == 2u) return texture(albedoTex2, uv).rgb;
    if (m == 3u) return texture(albedoTex3, uv).rgb;
    if (m == 4u) return texture(albedoTex4, uv).rgb;
    if (m == 5u) return texture(albedoTex5, uv).rgb;
    if (m == 6u) return texture(albedoTex6, uv).rgb;
    return texture(albedoTex1, uv).rgb;
}

#define TRI(S) (texture(S, uv_yz).rgb * an.x + texture(S, uv_xz).rgb * an.y \
              + texture(S, uv_xy).rgb * an.z)
vec3 tex_slot_tri(uint m, vec2 uv_yz, vec2 uv_xz, vec2 uv_xy, vec3 an) {
    if (m == 2u) return TRI(albedoTex2);
    if (m == 3u) return TRI(albedoTex3);
    if (m == 4u) return TRI(albedoTex4);
    if (m == 5u) return TRI(albedoTex5);
    if (m == 6u) return TRI(albedoTex6);
    return TRI(albedoTex1);
}
#undef TRI

float shadow_pcf(vec3 ndc) {
    /* light_vp already maps depth to [0,1] (Vulkan NDC z, near = 0) — only
     * x/y need the [-1,1] -> [0,1] remap for texture sampling. Applying the
     * remap to z as well halved the compared depth and shadowed everything. */
    vec3 proj = vec3(ndc.xy * 0.5 + 0.5, ndc.z);
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 ||
        proj.z < 0.0 || proj.z > 1.0)
        return 1.0;
    /* slope-scaled bias keeps smooth SDF silhouettes acne-free */
    float slope = 1.0 - clamp(dot(normalize(vNormal), normalize(ubo.sun.xyz)), 0.0, 1.0);
    float bias = clamp(0.0008 + 0.004 * slope, 0.0008, 0.005);
    float s = 0.0;
    const vec2 sz = vec2(textureSize(shadowTex, 0));
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            float d = texture(shadowTex, proj.xy + vec2(dx, dy) / sz).r;
            s += (proj.z - bias <= d) ? 1.0 : 0.0;
        }
    return s / 9.0;
}

float vnoise(vec3 p) {
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    vec3 c = floor(p);
    const vec3 K = vec3(12.9898, 78.233, 37.719);
    float n000 = fract(sin(dot(c + vec3(0, 0, 0), K)) * 43758.5453);
    float n100 = fract(sin(dot(c + vec3(1, 0, 0), K)) * 43758.5453);
    float n010 = fract(sin(dot(c + vec3(0, 1, 0), K)) * 43758.5453);
    float n110 = fract(sin(dot(c + vec3(1, 1, 0), K)) * 43758.5453);
    float n001 = fract(sin(dot(c + vec3(0, 0, 1), K)) * 43758.5453);
    float n101 = fract(sin(dot(c + vec3(1, 0, 1), K)) * 43758.5453);
    float n011 = fract(sin(dot(c + vec3(0, 1, 1), K)) * 43758.5453);
    float n111 = fract(sin(dot(c + vec3(1, 1, 1), K)) * 43758.5453);
    float x00 = mix(n000, n100, f.x);
    float x10 = mix(n010, n110, f.x);
    float x01 = mix(n001, n101, f.x);
    float x11 = mix(n011, n111, f.x);
    return mix(mix(x00, x10, f.y), mix(x01, x11, f.y), f.z);
}

void main() {
    uint mode = uint(ubo.params.y + 0.5);
    if (mode == 2u) {   /* normals */
        outColor = vec4(normalize(vNormal) * 0.5 + 0.5, 1.0);
        return;
    }
    if (mode == 3u) {   /* material ids */
        float h = fract(float(vMat) * 0.6180339887);
        outColor = vec4(h, fract(h * 7.13), fract(h * 3.71), 1.0);
        return;
    }

    vec4 m = ubo.mats[min(vMat, 7u)];
    vec3 albedo = m.rgb;
    vec3 n = normalize(vNormal);
    /* TEXTURE on: modulate by the mesh albedo texture. No uv channel in the
     * vertex format — uv comes from world position, normalized by the world
     * bounds so the image stretches once across the terrain (sampler is
     * REPEAT, so any scale works). The texture SLOT comes from the flat
     * material id (mat n -> slot n = assets/<n>.png, via tex_slot /
     * tex_slot_tri). With the border BLEND on (ubo.tex3.x), the vertex's
     * slot is mixed with its blend-neighbour slot vNMat by the interpolated
     * per-vertex weight vTw (fraction of vNMat material around the vertex,
     * baked in at extraction), smoothing the border between ANY two slots.
     * Mapping mode (ubo.tex.w):
     *   0 PLANAR    — one projection on world XY (z is up)
     *   1 TRIPLANAR — XY/XZ/YZ blended by the normal's dominant axis, so steep
     *                 faces are not smeared into height-contour lines */
    if (ubo.tex.x > 0.5) {
        vec3 w = vWorld - vec3(ubo.tex.yz, ubo.tex2.w);
        vec3 inv = ubo.tex2.xyz;
        vec3 t;
        if (ubo.tex.w < 0.5) {
            vec2 uv = w.xy * inv.xy;
            t = (ubo.tex3.x > 0.5)
              ? mix(tex_slot(vMat, uv), tex_slot(vNMat, uv), clamp(vTw, 0.0, 1.0))
              : tex_slot(vMat, uv);
        } else {
            vec3 an = pow(abs(n), vec3(4.0));
            an /= (an.x + an.y + an.z);
            vec2 uv_yz = w.yz * inv.yz, uv_xz = w.xz * inv.xz, uv_xy = w.xy * inv.xy;
            t = (ubo.tex3.x > 0.5)
              ? mix(tex_slot_tri(vMat, uv_yz, uv_xz, uv_xy, an),
                    tex_slot_tri(vNMat, uv_yz, uv_xz, uv_xy, an), clamp(vTw, 0.0, 1.0))
              : tex_slot_tri(vMat, uv_yz, uv_xz, uv_xy, an);
        }
        albedo *= t;
    }
    float rough = clamp(m.a, 0.0, 1.0);
    vec3 l = normalize(ubo.sun.xyz);
    float ndl = max(dot(n, l), 0.0);
    float shadow = shadow_pcf(vLightClip.xyz / max(vLightClip.w, 1e-6));

    /* triplanar micro-detail (subtle), blended by the normal's dominant axes */
    vec3 an = pow(abs(n), vec3(4.0));
    an /= (an.x + an.y + an.z);
    float detail = vnoise(vWorld.zyx * 0.5) * an.x
                 + vnoise(vWorld.xzy * 0.5) * an.y
                 + vnoise(vWorld.xyz * 0.5) * an.z;
    albedo *= 0.92 + 0.08 * detail;

    float amb = ubo.params.x;
    vec3 diffuse = albedo * (amb + ndl * ubo.sun.w * shadow);

    /* point lights (LIGHTS panel): unshadowed, distance-attenuated Lambert */
    uint pcount = uint(ubo.params.w + 0.5);
    for (uint i = 0u; i < pcount && i < 4u; ++i) {
        vec3 toL = ubo.points[i].xyz - vWorld;
        float d = length(toL);
        float att = ubo.points[i].w / (1.0 + 0.02 * d * d);
        diffuse += albedo * ubo.pcols[i].rgb * max(dot(n, toL / max(d, 1e-4)), 0.0) * att;
    }

    /* Blinn-Phong specular: roughness 0 -> sharp, 1 -> diffuse-only */
    vec3 v = normalize(ubo.view.xyz);
    vec3 h = normalize(l + v);
    float spec_pow = mix(64.0, 2.0, rough);
    float spec = pow(max(dot(n, h), 0.0), spec_pow) * (1.0 - rough) * ndl * shadow;

    vec3 col = diffuse + spec * mix(vec3(0.05), albedo, 0.5);
    /* dirty-chunk flash (debug mode 5): tint freshly remeshed chunks red */
    if (mode == 5u)
        col = mix(col, vec3(0.9, 0.1, 0.1), pc.flash.x * 0.6);
    outColor = vec4(col, 1.0);
}
