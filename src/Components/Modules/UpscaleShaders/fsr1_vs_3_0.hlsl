// IW4x-32: the vertex half of the FSR 1 passes. Direct3D 9 pairs a ps_3_0 pixel shader only with a
// vs_3_0 vertex shader (fixed-function vertex processing cannot feed it), so the full-screen quad the
// three entry points of fsr1_ps_3_0.hlsl draw over needs this.
//
// The quad arrives in clip space (-1..1) with the destination's uv (0..1, y down). D3D9 samples a
// pixel at its top-left corner rather than its centre, so the quad is moved half a pixel up and left
// (c0 = -1/width, +1/height): the uv a pixel then interpolates is its own centre, and
// floor(uv * Fsr1OutSize) in the pixel shader is exactly the pixel being drawn.

float4 Fsr1HalfPixel : register(c0);

struct Fsr1VsOut
{
  float4 pos : POSITION;
  float2 uv : TEXCOORD0;
};

Fsr1VsOut Fsr1FullscreenVS(float3 pos : POSITION, float2 uv : TEXCOORD0)
{
  Fsr1VsOut o;
  o.pos = float4(pos.xy + Fsr1HalfPixel.xy, 0.0, 1.0);
  o.uv = uv;
  return o;
}
