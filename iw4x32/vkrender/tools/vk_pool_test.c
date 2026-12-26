// IW4x-32: the shared video memory's bookkeeping (src/backend/vk_pool.h) under 400,000 random takes and gives, with
// every live object checked against a map of who owns each KiB. No graphics card needed.
//   gcc -O1 -Wall -Wextra -fsanitize=address,undefined -o /tmp/t iw4x32/vkrender/tools/vk_pool_test.c && /tmp/t
#include "../src/backend/vk_pool.h"
#include <stdio.h>

#define LIVE 3000
#define HANDLES 4096
#define KIB (VK_POOL_BLOCK >> 10)

struct obj { unsigned long long memory, at, size; unsigned type, kind; };
static struct obj live[LIVE];
static unsigned char* owned[HANDLES]; // per block handle: which KiB is taken
static unsigned seed = 12345;
static unsigned rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
#define NEED(c) do { if (!(c)) { printf("FAIL line %d step %d: %s\n", __LINE__, step, #c); return 1; } } while (0)

int main(void)
{
  struct vk_pool p = { 0 };
  unsigned long long next = 1, bytes = 0, peakBytes = 0;
  unsigned open = 0, peak = 0;
  int step, known;

  for (step = 0; step < 400000; step++)
  {
    // the live count rises and falls, as at map changes; at the end everything goes
    unsigned fill = step > 380000 ? 0u : (step / 50000) % 2 ? 30u : 85u;
    struct obj* o = &live[rnd() % LIVE];
    unsigned long long k;

    if (o->memory)
    {
      unsigned long long back;

      if (rnd() % 100u < fill && step < 380000) { continue; }
      for (k = o->at >> 10; k < (o->at + o->size) >> 10; k++) { NEED(owned[o->memory][k]); owned[o->memory][k] = 0; }
      bytes -= o->size;
      back = vk_pool_give(&p, o->memory, o->at, o->size, &known);
      NEED(known);
      if (back)
      {
        NEED(back == o->memory);
        for (k = 0; k < KIB; k++) { NEED(!owned[back][k]); }
        free(owned[back]); owned[back] = NULL; open--;
      }
      o->memory = 0;
    }
    else if (rnd() % 100u < fill)
    {
      static const unsigned long long sizes[] = { 1, 4, 24, 44, 172, 344, 684, 1368, 2732, 5464, 10924 }; // KiB
      unsigned long long align = 1024ull << (rnd() % 8u);

      o->size = sizes[rnd() % 11u] << 10; o->type = rnd() % 2u; o->kind = rnd() % 2u;
      if (!vk_pool_take(&p, o->size, align, o->type, o->kind, &o->memory, &o->at))
      {
        NEED(next < HANDLES);
        NEED(vk_pool_add(&p, next, VK_POOL_BLOCK, o->type, o->kind));
        owned[next] = calloc(1, KIB); NEED(owned[next]); next++;
        if (++open > peak) { peak = open; }
        NEED(vk_pool_take(&p, o->size, align, o->type, o->kind, &o->memory, &o->at));
      }
      NEED(o->memory && owned[o->memory] && !(o->at & (align - 1)) && o->at + o->size <= VK_POOL_BLOCK);
      for (k = 0; k < p.blocks; k++)
      {
        if (p.block[k].memory == o->memory) { NEED(p.block[k].type == o->type && p.block[k].kind == o->kind); }
      }
      for (k = o->at >> 10; k < (o->at + o->size) >> 10; k++) { NEED(!owned[o->memory][k]); owned[o->memory][k] = 1; }
      bytes += o->size;
      if (bytes > peakBytes) { peakBytes = bytes; }
    }
  }
  for (step = 0; step < LIVE; step++)
  {
    if (live[step].memory)
    {
      unsigned long long back = vk_pool_give(&p, live[step].memory, live[step].at, live[step].size, &known);

      NEED(known);
      if (back) { open--; }
    }
  }
  NEED(open <= 4);                                       // at most one spare block of each sort is kept
  for (step = 0; step < (int)p.blocks; step++)
  {
    struct vk_pool_block* b = &p.block[step];

    NEED(!b->memory || (!b->used && b->ranges == 1 && !b->range[0].at && b->range[0].size == b->size)); // whole again
  }
  vk_pool_give(&p, 999999, 0, 4096, &known);
  NEED(!known);                                          // memory of its own is never mistaken for a block
  printf("ok - %u block(s) at most for %llu MiB of objects (%.0f %% full)\n", peak, peakBytes >> 20,
         100.0 * (double)peakBytes / ((double)peak * (double)VK_POOL_BLOCK));
  return 0;
}
