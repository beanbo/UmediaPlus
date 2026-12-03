#version 440
layout(location = 0) in vec4 qt_VertexPosition;
layout(location = 1) in vec2 qt_VertexTexCoord;
layout(location = 0) out vec2 vTexCoord;
// This block must be declared MEMBER-FOR-MEMBER identically to the one in yuv.frag. On the OpenGL ES
// path the uniform block is flattened into a plain struct that both stages share, so a vertex
// declaration with fewer members makes the program fail to link — the TV logged tens of thousands of
// "The fragment structure variable ubuf does not match the vertex variable ubuf. The table members
// count does not match." + "Failed to build graphics pipeline state", i.e. the texture fallback drew
// nothing at all. `matrix`/`fullRange` were added to the fragment shader alone; hence this.
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float matrix;
    float fullRange;
} ubuf;

void main()
{
    vTexCoord = qt_VertexTexCoord;
    gl_Position = ubuf.qt_Matrix * qt_VertexPosition;
    // Keep the extra members referenced so no compiler can strip them back out of the struct and
    // re-create the mismatch. Both are 0 or 1, so min(0.0, sum) is always exactly 0 — a true no-op,
    // but one that cannot be constant-folded away because it reads uniforms.
    gl_Position.w += min(0.0, ubuf.matrix + ubuf.fullRange);
}
