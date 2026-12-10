// Eye upscaler, fragment stage: Catmull-Rom (sharp bicubic) from 5 bilinear lookups (the 4
// corner taps of the 4x4 patch are left out, their weights are tiny), clamped to the range of
// those lookups so edges get no halos. The game's pixels hold gamma values in a UNORM texture;
// the swapchain is sRGB, so the value is decoded here and the hardware encodes it back
// (p.srgb = 1: the source is an sRGB texture and is sampled linear already).
#version 450
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 col;
layout(binding = 0) uniform sampler2D src;
layout(push_constant) uniform P { vec4 rect; vec4 tex; int srgb; float sharp; } p;   // tex = size.xy, 1/size.xy

vec3 to_linear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }

void main() {
    vec2 sp = uv * p.tex.xy;
    vec2 t1 = floor(sp - 0.5) + 0.5;
    vec2 f = sp - t1;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t12 = (t1 + w2 / w12) * p.tex.zw;
    vec2 t0 = (t1 - 1.0) * p.tex.zw, t3 = (t1 + 2.0) * p.tex.zw;
    vec3 a = textureLod(src, vec2(t12.x, t0.y), 0.0).rgb;
    vec3 b = textureLod(src, vec2(t0.x, t12.y), 0.0).rgb;
    vec3 c = textureLod(src, t12, 0.0).rgb;
    vec3 d = textureLod(src, vec2(t3.x, t12.y), 0.0).rgb;
    vec3 e = textureLod(src, vec2(t12.x, t3.y), 0.0).rgb;
    float wa = w12.x * w0.y, wb = w0.x * w12.y, wc = w12.x * w12.y, wd = w3.x * w12.y, we = w12.x * w3.y;
    vec3 r = (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
    vec3 mn = min(min(min(a, b), min(d, e)), c), mx = max(max(max(a, b), max(d, e)), c);
    vec3 pad = (mx - mn) * p.sharp;
    r = clamp(r, mn - pad, mx + pad);
    r = clamp(r, 0.0, 1.0);
    col = vec4(p.srgb != 0 ? r : to_linear(r), 1.0);
}
