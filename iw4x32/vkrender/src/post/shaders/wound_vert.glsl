#version 450
// IW4x-32: a wound's rectangle on the screen (clip x0 y0 x1 y1), as a strip of four.
layout(push_constant) uniform Push { vec4 dx, dy, d1, d0, view, range, look, rect; } pc;
void main()
{
  vec2 c = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
  gl_Position = vec4(mix(pc.rect.xy, pc.rect.zw, c), 0.0, 1.0);
}
