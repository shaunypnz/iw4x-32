#version 450
// IW4x-32: one full-screen triangle, one set of texture coordinates. The post pass is a resolve, not a
// scene: one draw call, no vertex buffer.
layout(location = 0) out vec2 vUv;

void main()
{
  // (-1,-1) (3,-1) (-1,3) covers the viewport with one triangle
  vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
  vUv = pos;
  gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
