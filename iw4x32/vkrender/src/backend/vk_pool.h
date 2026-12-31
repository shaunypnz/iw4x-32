#pragma once
// IW4x-32: the bookkeeping behind shared video memory. A map makes about 2,700 textures and buffers, and one
// driver allocation for each is slow to make and close to the 4,096 allocations many Windows drivers stop at.
// So objects share big blocks: this file only decides WHERE in a block an object goes. It makes no Vulkan call,
// which is why tools/vk_pool_test.c can run it with no graphics card. The caller holds the resource lock.

#include <stdlib.h>
#include <string.h>

#define VK_POOL_BLOCK (64ull << 20) // one block
#define VK_POOL_LARGE (16ull << 20) // an object this big gets memory of its own: it would waste a block's end

struct vk_pool_range
{
  unsigned long long at, size;
};

// One block: its free ranges, in order of address, never touching each other.
struct vk_pool_block
{
  unsigned long long memory; // the driver's handle, as a number; 0 = this entry is unused
  unsigned long long size, used;
  unsigned type, kind; // the memory type, and what it holds: images and buffers never share a block, so
                       // the device's rule about how far apart the two must lie never applies
  struct vk_pool_range* range;
  unsigned ranges, cap;
};

struct vk_pool
{
  struct vk_pool_block* block;
  unsigned blocks, cap;
};

static int vk_pool_reserve(struct vk_pool_block* b, unsigned want)
{
  struct vk_pool_range* grown;
  unsigned cap = b->cap ? b->cap : 16u;

  while (cap < want)
  {
    cap *= 2u;
  }
  if (cap == b->cap)
  {
    return 1;
  }
  grown = (struct vk_pool_range*)realloc(b->range, cap * sizeof(*grown));
  if (!grown)
  {
    return 0;
  }
  b->range = grown;
  b->cap = cap;
  return 1;
}

// Add a block the driver just gave us, all of it free. 0 = out of host memory, and the block is not taken.
static int vk_pool_add(struct vk_pool* p, unsigned long long memory, unsigned long long size, unsigned type, unsigned kind)
{
  struct vk_pool_block* b = NULL;
  unsigned i;

  for (i = 0; i < p->blocks && !b; i++)
  {
    if (!p->block[i].memory)
    {
      b = &p->block[i];
    }
  }
  if (!b)
  {
    if (p->blocks == p->cap)
    {
      unsigned cap = p->cap ? p->cap * 2u : 32u;
      struct vk_pool_block* grown = (struct vk_pool_block*)realloc(p->block, cap * sizeof(*grown));

      if (!grown)
      {
        return 0;
      }
      p->block = grown;
      p->cap = cap;
    }
    b = &p->block[p->blocks];
    memset(b, 0, sizeof(*b));
    p->blocks++;
  }
  if (!vk_pool_reserve(b, 1u))
  {
    return 0;
  }
  b->memory = memory;
  b->size = size;
  b->used = 0;
  b->type = type;
  b->kind = kind;
  b->ranges = 1u;
  b->range[0].at = 0;
  b->range[0].size = size;
  return 1;
}

// Find room: the smallest free range it fits in, over every block of this type and kind. 1 = *memory and *at say
// where. `align` is a power of two (Vulkan's own promise). The bytes skipped to reach it stay free.
static int vk_pool_take(struct vk_pool* p, unsigned long long size, unsigned long long align, unsigned type, unsigned kind,
                        unsigned long long* memory, unsigned long long* at)
{
  struct vk_pool_block* best = NULL;
  unsigned long long left = ~0ull, start = 0;
  unsigned i, r, bestR = 0;

  for (i = 0; i < p->blocks; i++)
  {
    struct vk_pool_block* b = &p->block[i];

    if (!b->memory || b->type != type || b->kind != kind || b->size - b->used < size)
    {
      continue;
    }
    for (r = 0; r < b->ranges; r++)
    {
      unsigned long long from = (b->range[r].at + align - 1ull) & ~(align - 1ull);
      unsigned long long end = b->range[r].at + b->range[r].size;

      if (from + size <= end && end - from - size < left)
      {
        best = b;
        bestR = r;
        start = from;
        left = end - from - size;
      }
    }
  }
  if (!best || !vk_pool_reserve(best, best->ranges + 1u))
  {
    return 0;
  }
  {
    struct vk_pool_range* f = &best->range[bestR];
    unsigned long long head = start - f->at;

    if (head && left)
    {
      memmove(f + 1, f, (best->ranges - bestR) * sizeof(*f));
      best->ranges++;
      f[0].size = head;
      f[1].at = start + size;
      f[1].size = left;
    }
    else if (head)
    {
      f->size = head;
    }
    else if (left)
    {
      f->at = start + size;
      f->size = left;
    }
    else
    {
      memmove(f, f + 1, (best->ranges - bestR - 1u) * sizeof(*f));
      best->ranges--;
    }
  }
  best->used += size;
  *memory = best->memory;
  *at = start;
  return 1;
}

// Give a place back. Returns the handle of a block the driver may have back now, or 0: an empty block goes when
// another block of its sort is empty too, so a map change does not free and make the same block over and over.
// *known is 0 when no block has that handle: then the memory was an allocation of its own, and is the caller's.
static unsigned long long vk_pool_give(struct vk_pool* p, unsigned long long memory, unsigned long long at,
                                       unsigned long long size, int* known)
{
  struct vk_pool_block* b = NULL;
  unsigned i, r;

  *known = 0;
  for (i = 0; i < p->blocks && !b; i++)
  {
    if (memory && p->block[i].memory == memory)
    {
      b = &p->block[i];
    }
  }
  if (!b)
  {
    return 0;
  }
  *known = 1;
  for (r = 0; r < b->ranges && b->range[r].at < at; r++)
  {
  }
  b->used -= size;
  {
    int before = r > 0 && b->range[r - 1u].at + b->range[r - 1u].size == at;
    int after = r < b->ranges && at + size == b->range[r].at;

    if (before && after)
    {
      b->range[r - 1u].size += size + b->range[r].size;
      memmove(&b->range[r], &b->range[r + 1u], (b->ranges - r - 1u) * sizeof(b->range[0]));
      b->ranges--;
    }
    else if (before)
    {
      b->range[r - 1u].size += size;
    }
    else if (after)
    {
      b->range[r].at = at;
      b->range[r].size += size;
    }
    else if (vk_pool_reserve(b, b->ranges + 1u))
    {
      memmove(&b->range[r + 1u], &b->range[r], (b->ranges - r) * sizeof(b->range[0]));
      b->ranges++;
      b->range[r].at = at;
      b->range[r].size = size;
    }
    else
    {
      b->used += size; // out of host memory: the place stays taken, which is the safe answer
    }
  }
  if (b->used)
  {
    return 0;
  }
  for (i = 0; i < p->blocks; i++)
  {
    struct vk_pool_block* o = &p->block[i];

    if (o != b && o->memory && !o->used && o->type == b->type && o->kind == b->kind)
    {
      b->memory = 0;
      b->ranges = 0;
      return memory;
    }
  }
  return 0;
}
