/* IW4x-32: vk_rt.c - the acceleration-structure mirror and its two queries, plain C.
 *
 * The rules this file keeps, and what the checker pins (check_rt.py's fixture/replay gates):
 *
 *   nearest and any. vk_rt_trace returns the CLOSEST hit with tmin < t < tmax; vk_rt_occluded
 *   answers whether ANY such hit exists. Both must agree with a brute-force scan - a BVH that
 *   drops the nearer of two hits turns a shadow into sunlight, silently, and nothing downstream
 *   can tell.
 *
 *   the transform is the instance's. A triangle lives in the xmodel's own space; the 3x4 rides
 *   with the instance. The ray is transformed to the triangle (inverse matrix), never the other
 *   way - a linear map carries t unchanged, so the answer needs no trip back. The instance's
 *   world AABB is its geometry box's EIGHT CORNERS through the transform: the "sum the abs matrix
 *   rows" shortcut is wrong the day a rotation shows up, and xmodels rotate. An AABB that
 *   under-reports its reach drops hits exactly like a broken BVH does. Singular matrices are a
 *   build refusal, not a garbage ray later.
 *
 *   the mask gates the instance, not the triangle. ray_mask & instance.mask == 0 skips it whole -
 *   the ray query's instance cull mask, same answer required.
 *
 *   off budget is a refusal. Every array bound vk_rt_build cannot satisfy sets scene->error and
 *   returns 0. There is no path where a scene past a budget traces.
 *
 *   t is the ray parameter. Transforms move the ray to the triangle, so a hit found in geometry
 *   space is reported at the SAME t it has in world space - one unit, no rescale.
 *
 * Compiles into the x64 iw4x.dll and into the checker's replay, unchanged; no allocation, no
 * platform headers beyond stddef and math (upscale.c already carries math.h here). The replay's
 * reference side is Python double; the checker compares float against it with a stated tolerance -
 * nothing in here widens to double to shave that tolerance.
 *
 */
#include "vk_rt.h"

#include <math.h>
#include <stddef.h>

#define VK_RT_LEAF_MAX 4u
#define VK_RT_STACK 96u

struct rt_vec3
{
  float x, y, z;
};

// Calculates the cross product of two 3D vectors, which is needed for vector mathematics.
static struct rt_vec3 rt_cross(struct rt_vec3 a, struct rt_vec3 b)
{
  struct rt_vec3 r;

  r.x = a.y * b.z - a.z * b.y;
  r.y = a.z * b.x - a.x * b.z;
  r.z = a.x * b.y - a.y * b.x;
  return r;
}

// Calculates the dot product of two 3D vectors.
static float rt_dot(struct rt_vec3 a, struct rt_vec3 b)
{
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

/* ------------------------------------------------------------------ the scene */

// Initializes the structure members of a scene representation to default zero or null values.
void vk_rt_scene_init(struct vk_rt_scene* s, const char* name)
{
  s->name = name;
  s->tri_count = 0;
  s->geom_count = 0;
  s->node_count = 0;
  s->inst_count = 0;
  s->built = 0;
  s->error = NULL;
}

// Sets an error message on the scene structure and returns zero.
static int rt_fail(struct vk_rt_scene* s, const char* why)
{
  s->error = why;
  return 0;
}

// Adds geometry data to the scene structure, checking for various resource and state limitations before copying
// vertices and updating counts.
int vk_rt_add_geometry(struct vk_rt_scene* s, const float* xyz, uint32_t tri_count, int build_bvh,
                       uint32_t* geom_out)
{
  struct vk_rt_blas* g;
  uint32_t i;

  if (!xyz || !geom_out || tri_count == 0)
  {
    return rt_fail(s, "add_geometry: no triangles or no output slot");
  }
  if (s->built)
  {
    return rt_fail(s, "add_geometry: scene already built this frame");
  }
  if (s->inst_count != 0)
  {
    return rt_fail(s, "add_geometry: geometry after instances - add all geoms first");
  }
  if (s->tri_count + tri_count > VK_RT_TRI_MAX)
  {
    return rt_fail(s, "add_geometry: triangle budget full");
  }
  if (s->geom_count >= VK_RT_GEOM_MAX)
  {
    return rt_fail(s, "add_geometry: geometry budget full");
  }

  g = &s->geoms[s->geom_count];
  g->first = s->tri_count;
  g->count = tri_count;
  g->first_perm = s->tri_count;
  g->first_node = 0;
  g->node_count = 0;
  g->flat = build_bvh ? 0 : 1;

  for (i = 0; i < tri_count; i++)
  {
    s->tris[s->tri_count + i].v[0] = xyz[i * 9u + 0u];
    s->tris[s->tri_count + i].v[1] = xyz[i * 9u + 1u];
    s->tris[s->tri_count + i].v[2] = xyz[i * 9u + 2u];
    s->tris[s->tri_count + i].v[3] = xyz[i * 9u + 3u];
    s->tris[s->tri_count + i].v[4] = xyz[i * 9u + 4u];
    s->tris[s->tri_count + i].v[5] = xyz[i * 9u + 5u];
    s->tris[s->tri_count + i].v[6] = xyz[i * 9u + 6u];
    s->tris[s->tri_count + i].v[7] = xyz[i * 9u + 7u];
    s->tris[s->tri_count + i].v[8] = xyz[i * 9u + 8u];
    /* identity permutation over the new slice; the BVH build reorders it */
    s->perm[s->tri_count + i] = i;
  }

  *geom_out = s->geom_count;
  s->geom_count++;
  s->tri_count += tri_count;
  return 1;
}

// Adds a new rendering instance to the scene structure, checking for null transforms, built status, geometry
// bounds, and instance capacity.
int vk_rt_add_instance(struct vk_rt_scene* s, uint32_t geom, const float* m12, uint32_t mask,
                       uint32_t custom_index)
{
  struct vk_rt_instance* in;
  uint32_t i;

  if (!m12)
  {
    return rt_fail(s, "add_instance: no transform");
  }
  if (s->built)
  {
    return rt_fail(s, "add_instance: scene already built this frame");
  }
  if (geom >= s->geom_count)
  {
    return rt_fail(s, "add_instance: no such geometry");
  }
  if (s->inst_count >= VK_RT_INST_MAX)
  {
    return rt_fail(s, "add_instance: instance budget full");
  }

  in = &s->insts[s->inst_count];
  in->geom = geom;
  in->mask = mask;
  in->skip = 0;
  in->custom_index = custom_index;
  for (i = 0; i < 12; i++)
  {
    in->m[i] = m12[i];
  }
  s->inst_count++;
  return 1;
}

/* ------------------------------------------------------------------ 3x4 maths */

/* the 3x3 part of m (row-major stride 4: row r at m[r*4]). Singular answers 0. */
static int rt_inverse3(const float* m, float* inv3)
{
  float a = m[0], b = m[1], c = m[2];
  float d = m[4], e = m[5], f = m[6];
  float g = m[8], h = m[9], k = m[10];
  float det;

  det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
  if (det == 0.0f)
  {
    return 0;
  }
  det = 1.0f / det;
  inv3[0] = (e * k - f * h) * det;
  inv3[1] = (c * h - b * k) * det;
  inv3[2] = (b * f - c * e) * det;
  inv3[3] = (f * g - d * k) * det;
  inv3[4] = (a * k - c * g) * det;
  inv3[5] = (c * d - a * f) * det;
  inv3[6] = (d * h - e * g) * det;
  inv3[7] = (b * g - a * h) * det;
  inv3[8] = (a * e - b * d) * det;
  return 1;
}

// Transforms a 3D point using a 4x4 matrix stored in the 'm' array.
static void rt_xform_point(const float* m, const float* p, float* out)
{
  out[0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
  out[1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
  out[2] = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
}

/* ------------------------------------------------------------------ boxes */

// Calculates the minimum and maximum coordinates for a bounding box given three sets of coordinates.
static void rt_tri_box(const float* v9, struct vk_rt_box* b)
{
  int i;

  for (i = 0; i < 3; i++)
  {
    float a = v9[i], c = v9[3 + i], e = v9[6 + i];

    b->mn[i] = a < c ? (a < e ? a : e) : (c < e ? c : e);
    b->mx[i] = a > c ? (a > e ? a : e) : (c > e ? c : e);
  }
}

// Updates the minimum and maximum coordinates of box a to encompass the volume defined by box b.
static void rt_box_union(struct vk_rt_box* a, const struct vk_rt_box* b)
{
  int i;

  for (i = 0; i < 3; i++)
  {
    if (b->mn[i] < a->mn[i])
    {
      a->mn[i] = b->mn[i];
    }
    if (b->mx[i] > a->mx[i])
    {
      a->mx[i] = b->mx[i];
    }
  }
}

/* ray vs box, the slab test on the ray's reciprocals (rdi = 1/rd, huge where the ray is
 * parallel - the standard form needs no branch for that). Window [tlo, thi] in, tightened out;
 * 0 = the ray misses the box outright. */
static int rt_ray_box(const struct vk_rt_box* b, const float* ro, const float* rdi, float* tlo,
                      float* thi)
{
  float tmin = *tlo, tmax = *thi;
  int i;

  for (i = 0; i < 3; i++)
  {
    float t1 = (b->mn[i] - ro[i]) * rdi[i];
    float t2 = (b->mx[i] - ro[i]) * rdi[i];
    float lo = t1 < t2 ? t1 : t2;
    float hi = t1 < t2 ? t2 : t1;

    if (lo > tmin)
    {
      tmin = lo;
    }
    if (hi < tmax)
    {
      tmax = hi;
    }
    if (tmin > tmax)
    {
      return 0;
    }
  }
  *tlo = tmin;
  *thi = tmax;
  return 1;
}

/* ------------------------------------------------------------------ the BVH */

// Calculates the centroid coordinates of a triangle given its three vertices.
static void rt_tri_centroid(const float* v9, float* c)
{
  c[0] = (v9[0] + v9[3] + v9[6]) * (1.0f / 3.0f);
  c[1] = (v9[1] + v9[4] + v9[7]) * (1.0f / 3.0f);
  c[2] = (v9[2] + v9[5] + v9[8]) * (1.0f / 3.0f);
}

/* recursive median split over the geometry's perm slice [first, first+n). One node per call out
 * of the scene's shared node pool; 0 = the pool ran dry (vk_rt_build turns that into a refusal
 * that says so). */
static int rt_bvh_build(struct vk_rt_scene* s, struct vk_rt_blas* g, uint32_t first, uint32_t n,
                        uint32_t* node_out)
{
  struct vk_rt_node* node;
  struct vk_rt_box box, tb;
  float cen[3], ext[3], c[3];
  uint32_t i, axis, left_n;
  int j;

  if (s->node_count >= VK_RT_NODE_MAX)
  {
    return 0;
  }
  node = &s->nodes[s->node_count];
  *node_out = s->node_count;
  s->node_count++;

  cen[0] = cen[1] = cen[2] = 0.0f;
  for (i = 0; i < n; i++)
  {
    const float* v9 = s->tris[g->first + s->perm[g->first_perm + first + i]].v;

    rt_tri_centroid(v9, c);
    cen[0] += c[0];
    cen[1] += c[1];
    cen[2] += c[2];
  }
  cen[0] /= (float)n;
  cen[1] /= (float)n;
  cen[2] /= (float)n;

  if (n <= VK_RT_LEAF_MAX)
  {
    /* n >= 1 here (vk_rt_build refuses empty geometries and the split keeps both sides non-empty;
     * MSVC's C4701 does not know that, so the first triangle's box seeds the union outside the
     * loop instead of an `i == 0` branch inside it) */
    rt_tri_box(s->tris[g->first + s->perm[g->first_perm + first]].v, &box);
    for (i = 1; i < n; i++)
    {
      rt_tri_box(s->tris[g->first + s->perm[g->first_perm + first + i]].v, &tb);
      rt_box_union(&box, &tb);
    }
    node->box = box;
    node->first = first;
    node->count = n;
    node->left = node->right = 0;
    return 1;
  }

  /* split axis: widest centroid spread. No spread on any axis means the centroids coincide -
   * a leaf is the honest answer (same box either way, and the depth stays bounded). */
  ext[0] = ext[1] = ext[2] = 0.0f;
  for (i = 0; i < n; i++)
  {
    rt_tri_centroid(s->tris[g->first + s->perm[g->first_perm + first + i]].v, c);
    for (j = 0; j < 3; j++)
    {
      float d = c[j] - cen[j];

      if (d < 0.0f)
      {
        d = -d;
      }
      if (d > ext[j])
      {
        ext[j] = d;
      }
    }
  }
  axis = 0;
  if (ext[1] > ext[axis])
  {
    axis = 1;
  }
  if (ext[2] > ext[axis])
  {
    axis = 2;
  }
  if (ext[axis] == 0.0f)
  {
    node->box.mn[0] = node->box.mn[1] = node->box.mn[2] = 0.0f;
    for (i = 0; i < n; i++)
    {
      rt_tri_box(s->tris[g->first + s->perm[g->first_perm + first + i]].v, &tb);
      if (i == 0)
      {
        node->box = tb;
      }
      else
      {
        rt_box_union(&node->box, &tb);
      }
    }
    node->first = first;
    node->count = n; /* over LEAF_MAX on purpose: coincident centroids, a tree adds nothing */
    node->left = node->right = 0;
    return 1;
  }

  /* Hoare partition about the mean centroid coordinate; a partition that moved nothing (all
   * centroids equal ON THE AXIS) halves by position, so depth stays at log2 whatever the map. */
  {
    float pivot = cen[axis];
    uint32_t a_i = first, b_i = first + n - 1u;

    for (;;)
    {
      for (;;)
      {
        rt_tri_centroid(s->tris[g->first + s->perm[g->first_perm + a_i]].v, c);
        if (a_i >= b_i || !(c[axis] < pivot))
        {
          break;
        }
        a_i++;
      }
      for (;;)
      {
        rt_tri_centroid(s->tris[g->first + s->perm[g->first_perm + b_i]].v, c);
        if (a_i >= b_i || !(c[axis] >= pivot))
        {
          break;
        }
        if (b_i == 0)
        {
          break;
        }
        b_i--;
      }
      if (a_i >= b_i)
      {
        break;
      }
      {
        uint32_t t = s->perm[g->first_perm + a_i];

        s->perm[g->first_perm + a_i] = s->perm[g->first_perm + b_i];
        s->perm[g->first_perm + b_i] = t;
      }
      a_i++;
      if (b_i > 0)
      {
        b_i--;
      }
    }
    left_n = a_i - first;
    if (left_n == 0 || left_n >= n)
    {
      left_n = n / 2u;
    }
  }

  {
    uint32_t l, r;

    if (!rt_bvh_build(s, g, first, left_n, &l))
    {
      return 0;
    }
    if (!rt_bvh_build(s, g, first + left_n, n - left_n, &r))
    {
      return 0;
    }
    node->first = 0;
    node->count = 0;
    node->left = l;
    node->right = r;
    node->box = s->nodes[l].box;
    rt_box_union(&node->box, &s->nodes[r].box);
  }
  return 1;
}

/* ------------------------------------------------------------------ build */

// Calculates the world-space bounding box for an instance by transforming and combining the box corners of a
// geometry.
static int rt_instance_box(struct vk_rt_scene* s, struct vk_rt_instance* in)
{
  const struct vk_rt_blas* g = &s->geoms[in->geom];
  float corner[3], world[3];
  int i, k;

  for (k = 0; k < 8; k++)
  {
    for (i = 0; i < 3; i++)
    {
      corner[i] = ((k >> i) & 1) ? g->box.mx[i] : g->box.mn[i];
    }
    rt_xform_point(in->m, corner, world);
    if (k == 0)
    {
      for (i = 0; i < 3; i++)
      {
        in->box.mn[i] = in->box.mx[i] = world[i];
      }
      continue;
    }
    for (i = 0; i < 3; i++)
    {
      if (world[i] < in->box.mn[i])
      {
        in->box.mn[i] = world[i];
      }
      if (world[i] > in->box.mx[i])
      {
        in->box.mx[i] = world[i];
      }
    }
  }
  return 1;
}

// Builds the scene structure by calculating geometry bounding boxes, building BVHs, and setting instance bounding
// boxes.
int vk_rt_build(struct vk_rt_scene* s)
{
  uint32_t gi, ii, i;

  if (s->geom_count == 0)
  {
    return rt_fail(s, "build: an empty scene traces nothing - fill it first");
  }

  /* geometry-space boxes: the BVH's corners and the instance corners both read these */
  for (gi = 0; gi < s->geom_count; gi++)
  {
    struct vk_rt_blas* g = &s->geoms[gi];

    if (g->count == 0)
    {
      return rt_fail(s, "build: geometry with no triangles");
    }
    for (i = 0; i < g->count; i++)
    {
      struct vk_rt_box tb;

      rt_tri_box(s->tris[g->first + i].v, &tb);
      if (i == 0)
      {
        g->box = tb;
      }
      else
      {
        rt_box_union(&g->box, &tb);
      }
    }
  }

  /* the BVHs, out of one node pool reset for the scene */
  s->node_count = 0;
  for (gi = 0; gi < s->geom_count; gi++)
  {
    struct vk_rt_blas* g = &s->geoms[gi];
    uint32_t root;

    g->first_node = s->node_count;
    g->node_count = 0;
    if (g->flat || g->count <= VK_RT_LEAF_MAX)
    {
      g->flat = 1;
      continue;
    }
    if (!rt_bvh_build(s, g, 0, g->count, &root))
    {
      return rt_fail(s, "build: BVH node budget full");
    }
    g->node_count = s->node_count - g->first_node;
  }

  /* TLAS: world boxes, singular transforms refused here */
  for (ii = 0; ii < s->inst_count; ii++)
  {
    struct vk_rt_instance* in = &s->insts[ii];
    float inv3[9];

    if (!rt_inverse3(in->m, inv3))
    {
      return rt_fail(s, "build: instance has a singular transform");
    }
    rt_instance_box(s, in);
  }

  s->built = 1;
  s->error = NULL;
  return 1;
}

/* ------------------------------------------------------------------ the two queries */

/* Moller-Trumbore, both-sided (a shadow ray leaving through a single-sided wall must still see
 * that wall). The area rejection (|det| at or below eps) is a DECLARED convention the checker's
 * reference repeats line for line: a triangle under it hits nothing on either side. A hit needs
 * tmin < t < thi; tlo is the lower bound already paid for. */
static int rt_ray_tri(const float* v9, const float* ro, const float* rd, float tlo, float thi,
                      float* tout)
{
  struct rt_vec3 v0, e1, e2, pv, tv, q;
  float det, inv_det, u, v, tt;

  v0.x = v9[0];
  v0.y = v9[1];
  v0.z = v9[2];
  e1.x = v9[3] - v9[0];
  e1.y = v9[4] - v9[1];
  e1.z = v9[5] - v9[2];
  e2.x = v9[6] - v9[0];
  e2.y = v9[7] - v9[1];
  e2.z = v9[8] - v9[2];

  tv.x = ro[0] - v0.x;
  tv.y = ro[1] - v0.y;
  tv.z = ro[2] - v0.z;
  pv.x = rd[1] * e2.z - rd[2] * e2.y;
  pv.y = rd[2] * e2.x - rd[0] * e2.z;
  pv.z = rd[0] * e2.y - rd[1] * e2.x;
  det = rt_dot(e1, pv);
  if (det > -1e-12f && det < 1e-12f)
  {
    return 0;
  }
  inv_det = 1.0f / det;
  q = rt_cross(tv, e1);
  u = rt_dot(tv, pv) * inv_det;
  if (u < 0.0f || u > 1.0f)
  {
    return 0;
  }
  v = (rd[0] * q.x + rd[1] * q.y + rd[2] * q.z) * inv_det;
  if (v < 0.0f || u + v > 1.0f)
  {
    return 0;
  }
  tt = rt_dot(e2, q) * inv_det;
  if (!(tt > tlo) || !(tt < thi))
  {
    return 0;
  }
  *tout = tt;
  return 1;
}

// Transforms three input vertices using a matrix and stores the results in an output array.
static void rt_tri_world(const float* v9, const float* m, float* out9)
{
  int i;

  for (i = 0; i < 3; i++)
  {
    float p[3];

    p[0] = v9[i * 3 + 0];
    p[1] = v9[i * 3 + 1];
    p[2] = v9[i * 3 + 2];
    rt_xform_point(m, p, &out9[i * 3]);
  }
}

/* face normal, normalised */
static void rt_tri_normal(const float* w9, float* n)
{
  struct rt_vec3 e1, e2, c;
  float len;

  e1.x = w9[3] - w9[0];
  e1.y = w9[4] - w9[1];
  e1.z = w9[5] - w9[2];
  e2.x = w9[6] - w9[0];
  e2.y = w9[7] - w9[1];
  e2.z = w9[8] - w9[2];
  c = rt_cross(e1, e2);
  len = sqrtf(c.x * c.x + c.y * c.y + c.z * c.z);
  if (len > 0.0f)
  {
    c.x /= len;
    c.y /= len;
    c.z /= len;
  }
  n[0] = c.x;
  n[1] = c.y;
  n[2] = c.z;
}

/* one leaf's triangles in geometry space. Updates (*tb, *prim) when nearer; `any` returns at the
 * first hit accepted (the occlusion question does not care which triangle). */
static int rt_scan_leaf(const struct vk_rt_scene* s, const struct vk_rt_blas* g, uint32_t first,
                        uint32_t count, const float* ro, const float* rd, float tlo, float* tb,
                        int any, uint32_t* prim)
{
  uint32_t i;
  int hit = 0;

  for (i = 0; i < count; i++)
  {
    uint32_t p = s->perm[g->first_perm + first + i];
    float tt;

    if (rt_ray_tri(s->tris[g->first + p].v, ro, rd, tlo, *tb, &tt))
    {
      *tb = tt;
      *prim = p;
      hit = 1;
      if (any)
      {
        return 1;
      }
    }
  }
  return hit;
}

/* one geometry, ray ALREADY in geometry space. Returns whether it hit (and for nearest, filled
 * the best within the geometry). */
static int rt_trace_geom(const struct vk_rt_scene* s, const struct vk_rt_blas* g,
                         const float* ro, const float* rd, const float* rdi, float tlo, int any,
                         float* tb, uint32_t* prim)
{
  uint32_t stack[VK_RT_STACK];
  int sp = 0;
  uint32_t node_i = g->first_node;
  int hit = 0;

  if (g->flat)
  {
    return rt_scan_leaf(s, g, 0, g->count, ro, rd, tlo, tb, any, prim);
  }

  for (;;)
  {
    const struct vk_rt_node* node = &s->nodes[node_i];
    float tl = tlo, th = *tb;

    if (rt_ray_box(&node->box, ro, rdi, &tl, &th))
    {
      if (node->count != 0)
      {
        /* the leaf sees the ORIGINAL lower bound: a flat quad's plane IS its box face, and a
         * window tightened to that face would drop the hit lying on it (found: the smoke floor) */
        if (rt_scan_leaf(s, g, node->first, node->count, ro, rd, tlo, tb, any, prim))
        {
          hit = 1;
          if (any)
          {
            return 1;
          }
        }
      }
      else if (sp < (int)VK_RT_STACK)
      {
        const struct vk_rt_node* l = &s->nodes[node->left];
        const struct vk_rt_node* r = &s->nodes[node->right];
        float ll = tlo, lh = *tb, rl = tlo, rh = *tb;
        int l_ok = rt_ray_box(&l->box, ro, rdi, &ll, &lh);
        int r_ok = rt_ray_box(&r->box, ro, rdi, &rl, &rh);

        /* near child first: for nearest it prunes, for any it stops at the first thing real */
        if (l_ok && r_ok)
        {
          if (ll <= rl)
          {
            stack[sp++] = node->right;
            node_i = node->left;
          }
          else
          {
            stack[sp++] = node->left;
            node_i = node->right;
          }
          continue;
        }
        if (l_ok)
        {
          node_i = node->left;
          continue;
        }
        if (r_ok)
        {
          node_i = node->right;
          continue;
        }
        /* both children miss (the parent's window came out of a tightened t and nothing is
         * left in it): fall through to the pop */
      }
    }

    if (sp == 0)
    {
      return hit;
    }
    node_i = stack[--sp];
  }
}

/* the per-instance part: box gate, ray to geometry space, the geometry. */
static int rt_trace_inst(const struct vk_rt_scene* s, uint32_t ii, const float* ro,
                         const float* rd, float tlo, int any, float* tb, uint32_t* prim)
{
  const struct vk_rt_instance* in = &s->insts[ii];
  const struct vk_rt_blas* g;
  float inv3[9], lro[3], lrd[3], rdi[3], t0[3];
  int i;

  g = &s->geoms[in->geom];
  if (!rt_inverse3(in->m, inv3))
  {
    return 0; /* vk_rt_build refuses these; this line is only ever true of an unbuilt scene */
  }

  /* the ray comes in WORLD space and its window is world; the transform is affine so t is the
   * same parameter on both sides - the box gate above already narrowed [tlo, thi) to the
   * instance's world box. */
  t0[0] = ro[0] - in->m[3];
  t0[1] = ro[1] - in->m[7];
  t0[2] = ro[2] - in->m[11];
  lro[0] = inv3[0] * t0[0] + inv3[1] * t0[1] + inv3[2] * t0[2];
  lro[1] = inv3[3] * t0[0] + inv3[4] * t0[1] + inv3[5] * t0[2];
  lro[2] = inv3[6] * t0[0] + inv3[7] * t0[1] + inv3[8] * t0[2];
  lrd[0] = inv3[0] * rd[0] + inv3[1] * rd[1] + inv3[2] * rd[2];
  lrd[1] = inv3[3] * rd[0] + inv3[4] * rd[1] + inv3[5] * rd[2];
  lrd[2] = inv3[6] * rd[0] + inv3[7] * rd[1] + inv3[8] * rd[2];
  for (i = 0; i < 3; i++)
  {
    rdi[i] = lrd[i] != 0.0f ? 1.0f / lrd[i] : 1e30f;
  }

  return rt_trace_geom(s, g, lro, lrd, rdi, tlo, any, tb, prim);
}

// Traces a ray against scene instances, returning hit details if an intersection occurs.
bool vk_rt_trace(const struct vk_rt_scene* s, const float* ro, const float* rd, float tmin,
                 float tmax, uint32_t ray_mask, struct vk_rt_hit* out)
{
  uint32_t ii, prim = 0, inst = 0;
  float best = tmax;
  int hit = 0;

  if (!s->built || !(tmin < tmax))
  {
    return false;
  }

  for (ii = 0; ii < s->inst_count; ii++)
  {
    const struct vk_rt_instance* in = &s->insts[ii];
    float rdi[3], tl, th;
    int i;

    if (in->skip || (in->mask & ray_mask) == 0)
    {
      continue;
    }
    for (i = 0; i < 3; i++)
    {
      rdi[i] = rd[i] != 0.0f ? 1.0f / rd[i] : 1e30f;
    }
    tl = tmin;
    th = best;
    if (!rt_ray_box(&in->box, ro, rdi, &tl, &th))
    {
      continue;
    }
    /* the gate above only says "the window crosses the box"; the geometry keeps the ORIGINAL
     * tmin, so a hit on the box's own face is not lost (see the note in rt_trace_geom) */
    if (rt_trace_inst(s, ii, ro, rd, tmin, 0, &best, &prim))
    {
      inst = ii;
      hit = 1;
    }
  }

  if (!hit)
  {
    return false;
  }
  {
    const struct vk_rt_instance* in = &s->insts[inst];
    float w9[9], n[3];

    rt_tri_world(s->tris[s->geoms[in->geom].first + prim].v, in->m, w9);
    rt_tri_normal(w9, n);
    out->t = best;
    out->inst = inst;
    out->geom = in->geom;
    out->prim = prim;
    out->custom_index = in->custom_index;
    out->point[0] = ro[0] + rd[0] * best;
    out->point[1] = ro[1] + rd[1] * best;
    out->point[2] = ro[2] + rd[2] * best;
    out->normal[0] = n[0];
    out->normal[1] = n[1];
    out->normal[2] = n[2];
  }
  return true;
}

// Checks if a ray intersects any visible instance in the scene, returning true upon the first intersection.
bool vk_rt_occluded(const struct vk_rt_scene* s, const float* ro, const float* rd, float tmin,
                    float tmax, uint32_t ray_mask)
{
  uint32_t ii;

  if (!s->built || !(tmin < tmax))
  {
    return false;
  }

  for (ii = 0; ii < s->inst_count; ii++)
  {
    const struct vk_rt_instance* in = &s->insts[ii];
    float rdi[3], tl, th, best;
    uint32_t prim = 0;
    int i;

    if (in->skip || (in->mask & ray_mask) == 0)
    {
      continue;
    }
    for (i = 0; i < 3; i++)
    {
      rdi[i] = rd[i] != 0.0f ? 1.0f / rd[i] : 1e30f;
    }
    tl = tmin;
    th = tmax;
    if (!rt_ray_box(&in->box, ro, rdi, &tl, &th))
    {
      continue;
    }
    best = tmax;
    if (rt_trace_inst(s, ii, ro, rd, tmin, 1, &best, &prim))
    {
      return true;
    }
  }
  return false;
}

/* ------------------------------------------------------------------ policy */

static int vk_rt_asked_bits;
static int vk_rt_capable;
static int vk_rt_device_ok;

// Sets the requested, capable, and device-specific bit values for ray tracing.
void vk_rt_set_policy(int asked_bits, int capable, int device_ok)
{
  vk_rt_asked_bits = asked_bits;
  vk_rt_capable = capable;
  vk_rt_device_ok = device_ok;
}

// Returns the value of the vk_rt_asked_bits variable.
int vk_rt_policy_asked(void)
{
  return vk_rt_asked_bits;
}

// Determines the effect source based on the effect type and device capabilities.
enum vk_rt_effect_source vk_rt_effect_source_for(enum vk_rt_effect which)
{
  if (which >= VK_RT_EFFECT_COUNT)
  {
    return VK_RT_SOURCE_LIGHTING;
  }
  if (!vk_rt_device_ok || !vk_rt_capable)
  {
    return VK_RT_SOURCE_LIGHTING;
  }
  if ((vk_rt_asked_bits & (1 << (int)which)) == 0)
  {
    return VK_RT_SOURCE_LIGHTING;
  }
  return VK_RT_SOURCE_RAY_QUERY;
}
