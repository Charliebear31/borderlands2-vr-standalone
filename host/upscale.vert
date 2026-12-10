// Eye upscaler, vertex stage: one triangle covering the swapchain image; uv runs over the eye
// region of the game's texture (p.rect = u0, v0, u1, v1).
#version 450
layout(location = 0) out vec2 uv;
layout(push_constant) uniform P { vec4 rect; vec4 tex; int srgb; float sharp; } p;
void main() {
    vec2 q = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(q * 2.0 - 1.0, 0.0, 1.0);
    uv = mix(p.rect.xy, p.rect.zw, q);
}
