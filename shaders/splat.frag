#version 450

// Splat overlay: the compute pass wrote premultiplied rgba8
// (rgb = C, a = coverage), so sample it straight through — no swizzle
// (unlike the field layer textures, which store 0xRRGGBBAA).

layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 FragColor;

layout(set = 0, binding = 0) uniform sampler2D uTex;

void main() {
    FragColor = texture(uTex, vUV);
}
