// IW4x-32: the graphics CHECK's test frame - position, two colours, and what the rectangle IS.
//
//
// The marker says which kind of rectangle this is, and the fragment shader draws it accordingly:
//   -1  the ground: the checker, whose parity needs the pixel's own position
//   -2  a smooth luma ramp (detail an antialiasing pass must NOT smooth, and the levels the
//       "this is a frame, not a fill" gate counts)
//   >=0 a flat colour cell
// A vertex cannot know the pixel, so the ground and the ramp compute theirs; the cells pass `colour`
// through unchanged. `colourTo` is only used by the ramp.
//
// The marker is a FLOAT because that is what the C vertex buffer writes (post_vk.c's
// fill_pattern_vertices). Read it as an integer and the bit pattern of -2.0f is -1073741824: neither -2
// nor >= 0, so the ramp quietly becomes more ground. The attribute format in post_vk.c and the type here
// are one decision, not two.
#version 450

layout(location = 0) in vec2 inPos;
layout(location = 1) in vec4 inColour;
layout(location = 2) in vec4 inColourTo;
layout(location = 3) in float inMarker;

layout(location = 0) out vec4 vColour;
layout(location = 1) out vec4 vColourTo;
layout(location = 2) out flat float vMarker;

void main()
{
  gl_Position = vec4(inPos, 0.0, 1.0);
  vColour = inColour;
  vColourTo = inColourTo;
  vMarker = inMarker;
}
