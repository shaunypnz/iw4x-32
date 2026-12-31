/* IW4x-32: framegen_probe.c - what r_framegen answers, on a frame of any size, with no GPU and no window.
 *
 *     framegen_probe off
 *     framegen_probe mvfg [--colour] [--depth] [--motion] [--two] [--vulkan]
 *
 * IW4x-32.
 *
 * src/upscale.c holds the setting's answers (iw4x32_framegen_name / _per_render / _can_run / _status)
 * and the state they are read from is set by a renderer. This is the renderer: it binds the scene
 * inputs the caller names with the same iw4x32_upscale_bind() the real one calls, says whether the
 * frames are the Vulkan renderer's and whether it owns two targets of each, and prints the four
 * answers tools/check_framegen.py judges. Nothing here draws, nothing here opens a device: the point
 * is the ANSWERS - which state lets a generated frame exist, and what sentence a state that does not
 * say - because a frame generator that runs on a frame pair it should not have joined shows the
 * player a moment that never happened.
 *
 * The buffers are two pixels of storage each. The interface reads a pointer and a size, and no answer
 * in upscale.c looks inside them; a real scene target of 1920x1080 RGBA8 would make this file 24 MB
 * of nothing and prove less.
 */
#include <stdio.h>
#include <string.h>

#include "upscale.h"

static unsigned char pixels[8];

int main(int argc, char** argv)
{
  const char* asked = argc > 1 ? argv[1] : "off";
  int colour = 0, depth = 0, motion = 0, two = 0, vulkan = 0, i;
  struct iw4x32_upscale_bound bound;
  const char* why = NULL;
  char line[512];
  int which;

  for (i = 2; i < argc; ++i)
  {
    if (strcmp(argv[i], "--colour") == 0)
      colour = 1;
    else if (strcmp(argv[i], "--depth") == 0)
      depth = 1;
    else if (strcmp(argv[i], "--motion") == 0)
      motion = 1;
    else if (strcmp(argv[i], "--two") == 0)
      two = 1;
    else if (strcmp(argv[i], "--vulkan") == 0)
      vulkan = 1;
    else
    {
      printf("fg error unknown flag %s\n", argv[i]);
      return 2;
    }
  }

  which = iw4x32_framegen_index(asked);

  /* The state FIRST, then the answers: a reader of this output has to be able to see which of the
   * five flags produced which sentence, so the flags are printed exactly as they were given. */
  printf("fg asked %s\n", asked);
  printf("fg index %d\n", which);
  printf("fg name %s\n", iw4x32_framegen_name(which));
  printf("fg per_render %d\n", iw4x32_framegen_per_render(which));
  printf("fg flags colour=%d depth=%d motion=%d two=%d vulkan=%d\n", colour, depth, motion, two, vulkan);

  if (colour)
    iw4x32_upscale_bind(IW4X32_UPSCALE_COLOUR, pixels, 2, 1, 8, &why);
  if (depth)
    iw4x32_upscale_bind(IW4X32_UPSCALE_DEPTH, pixels, 2, 1, 8, &why);
  if (motion)
    iw4x32_upscale_bind(IW4X32_UPSCALE_MOTION, pixels, 2, 1, 8, &why);

  iw4x32_upscale_inputs_bound(&bound);
  printf("fg bound colour=%d depth=%d motion=%d reactive=%d %ux%u\n", bound.present[IW4X32_UPSCALE_COLOUR],
         bound.present[IW4X32_UPSCALE_DEPTH], bound.present[IW4X32_UPSCALE_MOTION],
         bound.present[IW4X32_UPSCALE_REACTIVE], bound.width, bound.height);

  iw4x32_framegen_scene(vulkan, two);

  printf("fg can_run %d\n", iw4x32_framegen_can_run(which, &why));
  printf("fg why %s\n", why ? why : "");

  iw4x32_framegen_status(which, line, (int)sizeof(line));
  printf("fg status %s\n", line);

  /* A name the table does not carry is a case of its own, because it is what a typo in a config file
   * is: the setting side reads it as `off` (SceneUpscale::FrameGenMode) and the answer must say so rather
   * than run a generator nobody named. */
  iw4x32_framegen_status(iw4x32_framegen_index("mvfgx"), line, (int)sizeof(line));
  printf("fg unknown_status %s\n", line);

  return 0;
}
