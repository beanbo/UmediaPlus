#version 440
// NV12 → RGB. Y comes from an R8 texture, the (U,V) pair from one RG8 texel — the layout the decoder
// produces natively, so nothing is converted on the CPU.
//
// The colour matrix is selected per stream instead of being hard-wired: SD material is mastered for
// BT.601 and HD/UHD for BT.709. Decoding SD with the 709 matrix (what we used to do for everything)
// visibly skews skin tones and reds. `matrix` is 0 for BT.601, 1 for BT.709.
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float matrix;
    float fullRange;   // 0 = limited (16..235), 1 = full (0..255)
} ubuf;
layout(binding = 1) uniform sampler2D yTex;
layout(binding = 2) uniform sampler2D uvTex;

void main()
{
    float ySample = texture(yTex, vTexCoord).r;
    vec2 uv = texture(uvTex, vTexCoord).rg - vec2(0.5, 0.5);
    float y = mix((ySample - 0.0625) * 1.1644, ySample, ubuf.fullRange);
    vec2 chroma = mix(uv, uv * 1.1384, ubuf.fullRange);

    // BT.601 / BT.709 coefficients (R, G-from-U, G-from-V, B)
    vec4 c601 = vec4(1.5960, -0.3918, -0.8130, 2.0172);
    vec4 c709 = vec4(1.7928, -0.2133, -0.5330, 2.1124);
    vec4 c = mix(c601, c709, ubuf.matrix);

    vec3 rgb = vec3(y + c.x * chroma.y,
                    y + c.y * chroma.x + c.z * chroma.y,
                    y + c.w * chroma.x);
    fragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0) * ubuf.qt_Opacity;
}
