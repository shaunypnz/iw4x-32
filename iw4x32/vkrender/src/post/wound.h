#ifndef IW4X32_WOUND_H
#define IW4X32_WOUND_H
// IW4x-32: one bullet wound, as the client hands it to the renderer. No Vulkan in here: the client includes it.

struct iw4x32_wound
{
  float pos[3]; // where the bullet went in, in the map
  float out[3]; // the way out of the body there, any length
  float radius; // how far the stain can reach
  float age;    // seconds
  float seed;   // 0..1000: no two look alike
  float strength; // 0..1
  int kind;     // 0 small, 1 large, 2 head
};

#endif
