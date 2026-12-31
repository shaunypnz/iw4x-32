#version 450
// IW4x-32: the ground of the graphics CHECK's test frame: a checker of a stated pixel size, smooth luma
// ramps, and the flat colour cells on top. See pattern_vert.glsl for what the markers mean.
//
//
// The checker is the detail the antialiasing and the sharpening are graded on, so its cell size, its
// colours and the image's size come from the C pattern table as push constants: the shader and the
// gate's numbers cannot drift apart. The ramp rectangles come from the same place for the same reason.
//
// gl_FragCoord in Vulkan is measured from the TOP LEFT of the framebuffer (framebuffer space has its
// origin there), so the checker's parity and the ramp's t are read straight off it - which is also how
// the captured PPM and the judge count rows. If that convention were wrong, the CHECK's geometry gate
// would read the frame upside down and say so.
layout(push_constant) uniform Push
{
  vec4 checkerEven; // the colour of an even checker cell
  vec4 checkerOdd;  // the colour of an odd one
  vec2 cellPx;      // the checker's cell size, in pixels
  vec2 imageSize;   // the image, in pixels (kept: a run says what it drew with)
  vec4 rampRect;    // the ramp band, in pixels: x0, x1, y0, y1
  vec4 rampFrom;    // the ramp's colour at its left edge
  vec4 rampTo;      // and at its right edge
};

layout(location = 0) in vec4 vColour;
layout(location = 1) in vec4 vColourTo;
layout(location = 2) in flat float vMarker;
layout(location = 0) out vec4 outColor;

void main()
{
  if (vMarker >= 0.0)
  {
    outColor = vColour;
    return;
  }
  if (vMarker < -1.5) // -2: a ramp band; -1 (the ground) is the only marker left
  {
    float t = clamp((gl_FragCoord.x - rampRect.x) / max(rampRect.y - rampRect.x, 1.0), 0.0, 1.0);
    outColor = mix(rampFrom, rampTo, t);
    return;
  }
  ivec2 c = ivec2(floor(gl_FragCoord.xy / cellPx));
  outColor = ((c.x + c.y) & 1) == 0 ? checkerEven : checkerOdd;
}
