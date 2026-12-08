#version 450
// The fullscreen triangle strip the colour grade draws with: four
// vertices, no buffer, the picture's corners in NDC and UV together.
layout(location = 0) out vec2 uv;

void main()
{
    const vec2 corner = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1));
    uv = corner;
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
