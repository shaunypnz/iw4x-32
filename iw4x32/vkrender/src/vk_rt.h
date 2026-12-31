/* IW4x-32: vk_rt.h - the ray-tracing module's geometry mirror, in plain C.
 *
 * This is the part of the RT path (r_rtEffects, VK_KHR_ray_query) that decides WHAT the rays hit,
 * before any Vulkan object exists: the triangle pool the world surfaces and xmodels are copied
 * into, the per-geometry BLAS mirror (a median-split BVH over the triangles), the per-frame TLAS
 * mirror (instances: a geometry, a 3x4 transform, a cull mask), and the two queries the effects
 * actually ask - `trace` (nearest hit: reflections) and `occluded` (any hit: sun shadows, AO).
 *
 * Why a CPU mirror when the GPU does the tracing: the RX 570 has no ray queries, so no live test
 * can ever run the GPU path, and "the RT path is built" may not mean "untested until some player's
 * RTX card runs it". The mirror is the SAME decision the GPU path must make - same triangle data,
 * same transforms, same masks, nearest/any semantics - and iw4x32/vkrender/tools/check_rt.py
 * compares it ray by ray against a brute-force Moller-Trumbore reference over a small fixture
 * scene. The BVH, the transforms and the masks are where acceleration goes wrong silently (a
 * missed hit reads as light leaking through a wall), so they are what the replay pins. The GPU
 * side (vk_rt_vk.c and the passes that consume the hits) feeds these same inputs to
 * vkCmdBuildAccelerationStructuresKHR; a disagreement between that and this mirror is a
 * bug-to-hunt there, which is why vk_rt_trace stays the reference the effect layer quotes when
 * both run.
 *
 * No allocation, no platform headers: this file compiles into the x64 iw4x.dll (MSVC, /W4 /WX,
 * C17) and into the checker's host replay (cc) without a line of difference. Fixed budgets say
 * so out loud - vk_rt_build refuses a scene past them instead of writing past the arrays.
 *
 */
#ifndef IW4X32_VK_RT_H
#define IW4X32_VK_RT_H

#include <stdbool.h>
#include <stdint.h>

/* budgets: the fixture is 4 geoms and a few hundred triangles; a real map's world chunking feeds
 * several scenes like this one, one per region, so the budgets stay per-scene and modest. A map
 * that needs more chunks - vk_rt_build's refusal names the number that fell. */
#define VK_RT_GEOM_MAX 64
#define VK_RT_TRI_MAX 8192
#define VK_RT_INST_MAX 256
#define VK_RT_NODE_MAX (VK_RT_TRI_MAX * 2u)

struct vk_rt_tri
{
  float v[9]; /* x0 y0 z0 x1 y1 z1 x2 y2 z2, in the geometry's own space */
};

struct vk_rt_box
{
  float mn[3];
  float mx[3];
};

/* one BLAS mirror: triangles [first, first+count) of the scene pool, its own BVH over `perm`.
 * node_count 0 means a flat scan (a small xmodel: a BVH over 4 triangles buys nothing). */
struct vk_rt_blas
{
  uint32_t first;
  uint32_t count;
  uint32_t first_perm;    /* slice of scene.perm; empty when count == 0 */
  uint32_t first_node;    /* slice of scene.nodes; empty when node_count == 0 */
  uint32_t node_count;
  struct vk_rt_box box;   /* geometry space */
  int flat;               /* 1 = scan, no BVH */
};

/* one TLAS instance: which geometry, where, and the cull mask the ray's own mask must AND with
 * (the ray query's instance mask, same semantics: mask == 0 on either side hits nothing). */
struct vk_rt_instance
{
  uint32_t geom;                  /* index into scene.geoms */
  float m[12];                    /* row-major 3x4: row r = (m[r*4+0..2], translation m[r*4+3]) */
  uint32_t mask;
  uint32_t custom_index;          /* whatever the effect layer needs back (xmodel handle) */
  struct vk_rt_box box;           /* world AABB, computed by vk_rt_build */
  int skip;                       /* 1 = culled out this frame (deleting xmodel), not tested */
};

struct vk_rt_node
{
  struct vk_rt_box box;
  uint32_t first;                 /* leaf: pool-local... geometry-local first triangle */
  uint32_t count;                 /* leaf: how many (1..4); internal: 0 */
  uint32_t left;                  /* internal: left child node index (right is left + subtree) */
  uint32_t right;
};

struct vk_rt_hit
{
  float t;
  uint32_t inst;                  /* TLAS instance */
  uint32_t geom;
  uint32_t prim;                  /* triangle within the geometry */
  float point[3];                 /* world hit point */
  float normal[3];                /* world face normal, normalised */
  uint32_t custom_index;          /* carried from the instance, for the effect layer */
};

struct vk_rt_scene
{
  const char* name;               /* whose it is, for the refusal lines; never read by the maths */
  struct vk_rt_tri tris[VK_RT_TRI_MAX];
  uint32_t tri_count;
  uint32_t geom_count;
  struct vk_rt_blas geoms[VK_RT_GEOM_MAX];
  uint32_t perm[VK_RT_TRI_MAX];
  struct vk_rt_node nodes[VK_RT_NODE_MAX];
  uint32_t node_count;
  struct vk_rt_instance insts[VK_RT_INST_MAX];
  uint32_t inst_count;
  int built;                      /* 1 = vk_rt_build ran over this content */
  const char* error;              /* last refusal, or NULL */
};

/* Reset. Content is added with add_geometry / add_instance, then ONE vk_rt_build closes it; the
 * trace answers only come from a built scene (an unbuilt one is a programming bug, and refuses
 * loudly rather than answering from a half-built TLAS). */
void vk_rt_scene_init(struct vk_rt_scene* s, const char* name);

/* One geometry from tri_count triangles of xyz triples (stride 3 floats, 9 per triangle - so the
 * caller's index buffer is already resolved; fastparse verts and xmodel vertexes both are).
 * build_bvh: 1 = median-split BVH (world-sized), 0 = flat scan (small xmodels). The geometry's
 * index goes to *geom_out. Refuses 0 with scene->error naming why: no room left, null input. */
int vk_rt_add_geometry(struct vk_rt_scene* s, const float* xyz, uint32_t tri_count, int build_bvh,
                       uint32_t* geom_out);

/* One TLAS instance of a geometry. m is the 3x4 above (identity maps local to world); mask 0 is
 * legal (never hit) and matches the ray query's mask == 0. Called per frame after the map's
 * geometries were added, before vk_rt_build - the xmodel set changes with what is PVS-visible. */
int vk_rt_add_instance(struct vk_rt_scene* s, uint32_t geom, const float* m12, uint32_t mask,
                       uint32_t custom_index);

/* Close the frame: per-geometry boxes and BVHs (the geometry data is static once added), each
 * instance's world AABB (transform its geometry's 8 corners - rotation and non-uniform scale
 * both handled), and a singular-transform check. Returns 1 or 0 with scene->error. */
int vk_rt_build(struct vk_rt_scene* s);

/* Nearest hit over [tmin, tmax), every unmasked instance, both faces (xmodels are double-sided
 * to shadow rays in this mirror; a back face is a hit like any other). true = hit in *out. */
bool vk_rt_trace(const struct vk_rt_scene* s, const float* ro, const float* rd, float tmin,
                 float tmax, uint32_t ray_mask, struct vk_rt_hit* out);

/* Any hit over [tmin, tmax) - the sun-shadow / AO question. Stops at the first hit. */
bool vk_rt_occluded(const struct vk_rt_scene* s, const float* ro, const float* rd, float tmin,
                    float tmax, uint32_t ray_mask);

/* Which effect source a pixel gets - the question the lighting path asks every pass. The dvar,
 * the probe and the fallback meet here and nowhere else. */
enum vk_rt_effect
{
  VK_RT_EFFECT_SUN_SHADOW = 0,
  VK_RT_EFFECT_AMBIENT_OCCLUSION = 1,
  VK_RT_EFFECT_REFLECTION = 2,
  VK_RT_EFFECT_COUNT
};

enum vk_rt_effect_source
{
  VK_RT_SOURCE_LIGHTING = 0,      /* feat/x64-modern-lighting's shadow map / GTAO / SSR - what a
                                   * GPU without ray queries runs, and what r_rtEffects 0 always is */
  VK_RT_SOURCE_RAY_QUERY = 1      /* ours, through the acceleration structures above */
};

/* The three facts the decision reads, each set by exactly one place:
 *   asked    - the per-effect bits the user's r_rtEffects carries (bit 0 shadows, 1 AO, 2
 *              reflections); the C++ side (IW4x32Vk.cpp) asks the dvar and pushes it at the call.
 *   capable  - the caps probe's answer (vk_rt_vk.c at device creation): 1 only when
 *              VK_KHR_ray_query AND VK_KHR_acceleration_structure AND
 *              VK_KHR_deferred_host_operations are offered AND the feature-chain enable took.
 *   device_ok- the Vulkan device itself opened. No device, no rays, whatever the card can do.
 * Defaults: asked 0, capable 0, device_ok 0 - an RT module nobody configured answers LIGHTING for
 * every effect, which is the stock look and costs nothing. */
void vk_rt_set_policy(int asked_bits, int capable, int device_ok);

/* the asked bits as they stand - so the device side (vk_rt_vk.c at vkCreateDevice) can re-push
 * the policy with the new caps answer without owning, or forgetting, what the user asked for. */
int vk_rt_policy_asked(void);

enum vk_rt_effect_source vk_rt_effect_source_for(enum vk_rt_effect which);

#endif /* IW4X32_VK_RT_H */
