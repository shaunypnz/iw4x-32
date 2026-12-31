#ifndef IW4X32_VK_RTX_MAP_H
#define IW4X32_VK_RTX_MAP_H
// IW4x-32: what src/IW4x32Rays.cpp hands to vk_rtx.c. No Vulkan in here: the client's own sources, which
// include this, have none.

#include <stddef.h>

#define VK_RTX_TEXTURES 1024u

// ---- the map (src/IW4x32Vk.cpp, any thread) ----
struct vk_rtx_cut // a triangle whose texture has holes in it
{
  float uv[6];
  unsigned int texture; // index into vk_rtx_map.textures
};
struct vk_rtx_mesh
{
  const float* solid; // nine floats per triangle
  const float* cut;   // the same, for the triangles of cutInfo
  const struct vk_rtx_cut* cutInfo;
  unsigned int solidTris, cutTris;
};
struct vk_rtx_instance
{
  unsigned int mesh;
  float m[12]; // row-major 3x4, model to world
};
struct vk_rtx_probe
{
  const void* texture; // the reflection cube the engine binds, as the IDirect3D object it holds
  float origin[3];
};
struct vk_rtx_map
{
  const char* name;
  const struct vk_rtx_mesh* meshes;
  const struct vk_rtx_instance* instances; // the first one is the map's own surfaces
  // Where the engine keeps each IDirect3DTexture9, not the texture: streaming puts another one there while
  // the map runs. The places stay readable for as long as the map is the one handed over.
  const void* const* const* textures;
  const struct vk_rtx_probe* probes;
  unsigned int meshCount, instanceCount, textureCount, probeCount;
  const void* vertexBuffer; // the map's IDirect3DVertexBuffer9: its draws say where the eye is
};
int vk_rtx_world(const struct vk_rtx_map* map, char* why, size_t whySize); // NULL = the map is gone
void vk_rtx_effects(unsigned int bits);  // r_rtEffects
int vk_rtx_wants_world(void);   // 1 = an effect is on, the device can, and it has no map yet

#endif // IW4X32_VK_RTX_MAP_H
