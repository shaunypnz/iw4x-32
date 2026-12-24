/* IW4x-32: rt_replay.c - the fixture scene, traced by the REAL module, printed for check_rt.py.
 *
 * Compiled by the checker with the host cc (never part of iw4x.dll):
 *   cc -std=c17 -I iw4x32/vkrender/src rt_replay.c iw4x32/vkrender/src/vk_rt.c -lm
 * It builds the scene from rt_fixture.h (rt_fixture.py generates it into the scratch folder),
 * runs every fixture ray through vk_rt_trace AND vk_rt_occluded, and prints one line per ray:
 *
 *   ray NNN hit t=.... inst=N geom=N prim=N n=x,y,z occ=0|1
 *   ray NNN miss occ=0|1
 *
 * The checker compares the tuple and t against the brute-force table, AND compares the two
 * queries with each other: a nearest hit must be reported by occluded too (same window), and a
 * miss must not be "occluded". They share no code path to an answer beyond the scene, so one of
 * them silently lying - the BVH dropping a nearer hit, occlusion stopping on a stale box - trips
 * one comparison or the other.
 *
 * Then the policy line, the fallback question with the three facts in the states that matter:
 *   policy default         - nobody configured anything
 *   policy capable-asked0  - an RTX card with r_rtEffects 0: still the stock look
 *   policy nocaps          - asked everything, no ray queries (the RX 570): lighting everywhere
 *   policy shadows+refl    - bits 0 and 2 on a capable card: RT shadow, GTAO, RT reflection
 * The checker knows what each case must answer; a policy that answers RAY_QUERY without caps is
 * the fallback rule broken, and it prints in that line.
 *
 */
#include <stdio.h>

#include "vk_rt.h"

/* the generated header lives beside this file (the checker writes it there before compiling) */
#include "rt_fixture.h"

static const float* fix_geoms[RT_FIX_GEOM_COUNT];

int main(void)
{
  static struct vk_rt_scene scene;
  uint32_t gi, ii, ri;

  vk_rt_scene_init(&scene, "fixture");

  fix_geoms[0] = rt_fix_geom0;
#if RT_FIX_GEOM_COUNT > 1
  fix_geoms[1] = rt_fix_geom1;
#endif
#if RT_FIX_GEOM_COUNT > 2
  fix_geoms[2] = rt_fix_geom2;
#endif
#if RT_FIX_GEOM_COUNT > 3
  fix_geoms[3] = rt_fix_geom3;
#endif

  for (gi = 0; gi < RT_FIX_GEOM_COUNT; gi++)
  {
    uint32_t out = 0;

    if (!vk_rt_add_geometry(&scene, fix_geoms[gi], rt_fix_geom_tri[gi], rt_fix_geom_flat[gi],
                            &out))
    {
      printf("build FAIL add_geometry %u: %s\n", gi, scene.error ? scene.error : "?");
      return 2;
    }
  }
  for (ii = 0; ii < RT_FIX_INST_COUNT; ii++)
  {
    if (!vk_rt_add_instance(&scene, rt_fix_inst_geom[ii], rt_fix_inst_m[ii], rt_fix_inst_mask[ii],
                            rt_fix_inst_custom[ii]))
    {
      printf("build FAIL add_instance %u: %s\n", ii, scene.error ? scene.error : "?");
      return 2;
    }
  }
  if (!vk_rt_build(&scene))
  {
    printf("build FAIL: %s\n", scene.error ? scene.error : "?");
    return 2;
  }

  for (ri = 0; ri < RT_FIX_RAY_COUNT; ri++)
  {
    const float* ray = rt_fix_ray[ri]; /* ro(3) rd(3) tmin tmax */
    struct vk_rt_hit hit;
    int got = vk_rt_trace(&scene, ray, ray + 3, ray[6], ray[7], rt_fix_ray_mask[ri], &hit) ? 1 : 0;
    int occ = vk_rt_occluded(&scene, ray, ray + 3, ray[6], ray[7], rt_fix_ray_mask[ri]) ? 1 : 0;

    if (got)
    {
      printf("ray %03u hit t=%.4f inst=%u geom=%u prim=%u n=%.4f,%.4f,%.4f occ=%d\n", ri, hit.t,
             hit.inst, hit.geom, hit.prim, hit.normal[0], hit.normal[1], hit.normal[2], occ);
    }
    else
    {
      printf("ray %03u miss occ=%d\n", ri, occ);
    }
  }

  printf("policy default %d,%d,%d\n", (int)vk_rt_effect_source_for(VK_RT_EFFECT_SUN_SHADOW),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_AMBIENT_OCCLUSION),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_REFLECTION));
  vk_rt_set_policy(0, 1, 1);
  printf("policy capable-asked0 %d,%d,%d\n", (int)vk_rt_effect_source_for(VK_RT_EFFECT_SUN_SHADOW),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_AMBIENT_OCCLUSION),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_REFLECTION));
  vk_rt_set_policy(7, 0, 1);
  printf("policy nocaps %d,%d,%d\n", (int)vk_rt_effect_source_for(VK_RT_EFFECT_SUN_SHADOW),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_AMBIENT_OCCLUSION),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_REFLECTION));
  vk_rt_set_policy(5, 1, 1);
  printf("policy shadows+refl %d,%d,%d\n", (int)vk_rt_effect_source_for(VK_RT_EFFECT_SUN_SHADOW),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_AMBIENT_OCCLUSION),
         (int)vk_rt_effect_source_for(VK_RT_EFFECT_REFLECTION));
  return 0;
}
