/*
OCEM_BVH.H

Deterministic Quantized BVH2 1:1 triangle collision engine for OCEM v1 BSPs.
Supports 524,288 triangles (Universal) and 2M-4M+ triangles (PC UNLIMITED)
with exact triangle fidelity, coplanar/smooth-edge anti-snagging (active_edges),
and persistent plane pointers compatible with Halo 1 physics & AI.
*/

#ifndef __OCEM_BVH_H
#define __OCEM_BVH_H

#include "ocem_format.h"
#include <stdint.h>

#ifndef OCEM_STANDALONE_TEST
#include "cseries/cseries.h"
#include "math/real_math.h"
#include "physics/collision_bsp.h"
#include "physics/collision_features.h"
#endif

struct ocem_bvh_vec3
{
	float x, y, z;
};

struct ocem_bvh_plane
{
	float ni, nj, nk, d;
};

struct ocem_bvh_node
{
	uint16_t min_q[3];
	uint16_t max_q[3];
	/* If MSB (0x80000000) is set: leaf -> count=(packed>>24)&0x7F, first_tri=packed&0x00FFFFFF.
	   If MSB is clear: internal node -> left = self_idx + 1, right = packed & 0x7FFFFFFF. */
	uint32_t packed;
};

struct ocem_bvh_tri
{
	uint32_t v0;
	uint32_t v1;
	uint32_t v2;
	uint16_t material_index;
	uint8_t flags;        /* _collision_surface_* bits */
	uint8_t active_edges; /* OCEM_EDGE0_ACTIVE | EDGE1 | EDGE2 */
};

struct ocem_bvh
{
	float world_min[3];
	float world_max[3];
	float quant_scale[3];
	float inv_scale[3];
	uint32_t node_count;
	uint32_t vertex_count;
	uint32_t tri_count;
	uint32_t flags;
	struct ocem_bvh_vec3 *vertices;
	struct ocem_bvh_node *nodes;
	struct ocem_bvh_tri *tris;
	struct ocem_bvh_plane *tri_planes;
};

struct ocem_bvh_ray_hit
{
	float t;
	uint32_t tri_index;
	uint16_t material_index;
	uint8_t flags;
	uint8_t pad;
	struct ocem_bvh_plane const *plane;
};

/* ---------- lifecycle, build & binary serialization */

int ocem_bvh_unpack(
	uint8_t const *raw_payload,
	uint32_t raw_bytes,
	struct ocem_bvh *out_bvh);

int ocem_bvh_pack(
	struct ocem_bvh const *bvh,
	uint8_t **out_buf,
	uint32_t *out_bytes);

/* Builds a deterministic Quantized BVH2 from indexed triangles and computes
   pre-baked tri_planes + smooth-edge anti-snagging active_edges bits. */
int ocem_bvh_build_from_triangles(
	float const *xyz_vertices,
	uint32_t vertex_count,
	uint32_t const *tri_indices,
	uint16_t const *tri_materials,
	uint8_t const *tri_flags,
	uint32_t tri_count,
	struct ocem_bvh *out_bvh);

void ocem_bvh_dispose(struct ocem_bvh *bvh);

/* ---------- pure C89 geometric queries (shared by game & standalone tests) */

int ocem_bvh_raycast_raw(
	struct ocem_bvh const *bvh,
	uint32_t test_flags,
	float const origin[3],
	float const delta[3],
	float max_t,
	struct ocem_bvh_ray_hit *out_hit);

int ocem_bvh_pill_raw(
	struct ocem_bvh const *bvh,
	float const origin[3],
	float const delta[3],
	float radius,
	float max_t,
	float *out_t,
	float out_normal[3],
	uint32_t *out_tri_index,
	struct ocem_bvh_plane *out_plane);

int ocem_bvh_sphere_raw(
	struct ocem_bvh const *bvh,
	float const center[3],
	float radius,
	uint32_t *out_tris,
	uint32_t max_tris,
	uint32_t *out_tri_count,
	uint32_t *out_edges,
	uint32_t max_edges,
	uint32_t *out_edge_count,
	uint32_t *out_verts,
	uint32_t max_verts,
	uint32_t *out_vert_count);

/* ---------- Halo 1 engine collision_bsp hooks */

#ifndef OCEM_STANDALONE_TEST
void ocem_bvh_bind_active(struct collision_bsp const *bsp, struct ocem_bvh *bvh);
void ocem_bvh_clear_active(void);
struct ocem_bvh const *ocem_bvh_get_active(struct collision_bsp const *bsp);

boolean ocem_bvh_test_vector(
	struct ocem_bvh const *bvh,
	unsigned long flags,
	real_point3d const *point,
	real_vector3d const *vector,
	real maximum_t,
	struct collision_bsp_test_vector_result *result);

boolean ocem_bvh_test_pill(
	struct ocem_bvh const *bvh,
	real_point3d const *point,
	real_vector3d const *vector,
	real radius,
	real maximum_t,
	struct collision_bsp_test_pill_result *result);

boolean ocem_bvh_test_pill_new(
	struct ocem_bvh const *bvh,
	real_point3d const *point,
	real_vector3d const *vector,
	real radius,
	real *t,
	real_vector3d *normal);

boolean ocem_bvh_test_sphere(
	struct ocem_bvh const *bvh,
	real_point3d const *center,
	real radius,
	struct collision_bsp_test_sphere_result *result);

void ocem_bvh_get_features_in_sphere(
	struct ocem_bvh const *bvh,
	struct collision_bsp_test_sphere_result const *result,
	real_matrix4x3 const *matrix,
	real height,
	real width,
	long object_index,
	struct collision_feature_list *features);
#endif

#endif /* __OCEM_BVH_H */
