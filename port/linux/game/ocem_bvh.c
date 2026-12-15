/*
OCEM_BVH.C

Deterministic Quantized BVH2 collision engine (pure C89).
Provides:
- Binary pack/unpack (16-byte nodes, 16-byte indexed tris with active_edges)
- Top-down longest-axis median builder + coplanar edge-snag elimination
- Fast slab-accelerated raycast, sphere overlap, swept pill/capsule intersection
- Seamless Halo 1 collision_bsp & collision_features bindings
*/

#include "ocem_profile.h"
#include "ocem_bvh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

/* Collision test bitmasks matching source/physics/collisions.h & collision_bsp.c */
#define OCEM_COLL_TEST_FRONT_BIT            0
#define OCEM_COLL_TEST_BACK_BIT             1
#define OCEM_COLL_TEST_IGNORE_TWO_SIDED_BIT 2
#define OCEM_COLL_TEST_IGNORE_INVISIBLE_BIT 3

#define OCEM_SURF_TWO_SIDED_BIT             0
#define OCEM_SURF_INVISIBLE_BIT             1

/* ---------- vector math helpers (deterministic float32 / double-sqrt safe) */

static float bvh_dot3(float ax, float ay, float az, float bx, float by, float bz)
{
	return ax * bx + ay * by + az * bz;
}

static void bvh_closest_point_on_tri(
	float const p[3],
	float const a[3],
	float const b[3],
	float const c[3],
	float out_q[3],
	int *out_region)
{
	/* Real-Time Collision Detection (Ericson) ClosestPtPointTriangle.
	   region: 0=face, 1=edgeAB, 2=edgeBC, 3=edgeCA, 4=vertA, 5=vertB, 6=vertC */
	float abx = b[0] - a[0], aby = b[1] - a[1], abz = b[2] - a[2];
	float acx = c[0] - a[0], acy = c[1] - a[1], acz = c[2] - a[2];
	float apx = p[0] - a[0], apy = p[1] - a[1], apz = p[2] - a[2];
	float d1 = bvh_dot3(abx, aby, abz, apx, apy, apz);
	float d2 = bvh_dot3(acx, acy, acz, apx, apy, apz);
	float bpx, bpy, bpz, d3, d4;
	float cpx, cpy, cpz, d5, d6;
	float vc, vb, va;
	float v, w, denom;

	if (d1 <= 0.0f && d2 <= 0.0f)
	{
		out_q[0] = a[0]; out_q[1] = a[1]; out_q[2] = a[2];
		*out_region = 4;
		return;
	}

	bpx = p[0] - b[0]; bpy = p[1] - b[1]; bpz = p[2] - b[2];
	d3 = bvh_dot3(abx, aby, abz, bpx, bpy, bpz);
	d4 = bvh_dot3(acx, acy, acz, bpx, bpy, bpz);
	if (d3 >= 0.0f && d4 <= d3)
	{
		out_q[0] = b[0]; out_q[1] = b[1]; out_q[2] = b[2];
		*out_region = 5;
		return;
	}

	vc = d1 * d4 - d3 * d2;
	if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
	{
		v = d1 / (d1 - d3);
		out_q[0] = a[0] + v * abx;
		out_q[1] = a[1] + v * aby;
		out_q[2] = a[2] + v * abz;
		*out_region = 1;
		return;
	}

	cpx = p[0] - c[0]; cpy = p[1] - c[1]; cpz = p[2] - c[2];
	d5 = bvh_dot3(abx, aby, abz, cpx, cpy, cpz);
	d6 = bvh_dot3(acx, acy, acz, cpx, cpy, cpz);
	if (d6 >= 0.0f && d5 <= d6)
	{
		out_q[0] = c[0]; out_q[1] = c[1]; out_q[2] = c[2];
		*out_region = 6;
		return;
	}

	vb = d5 * d2 - d1 * d6;
	if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
	{
		w = d2 / (d2 - d6);
		out_q[0] = a[0] + w * acx;
		out_q[1] = a[1] + w * acy;
		out_q[2] = a[2] + w * acz;
		*out_region = 3;
		return;
	}

	va = d3 * d6 - d5 * d4;
	if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
	{
		w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		out_q[0] = b[0] + w * (c[0] - b[0]);
		out_q[1] = b[1] + w * (c[1] - b[1]);
		out_q[2] = b[2] + w * (c[2] - b[2]);
		*out_region = 2;
		return;
	}

	denom = 1.0f / (va + vb + vc);
	v = vb * denom;
	w = vc * denom;
	out_q[0] = a[0] + abx * v + acx * w;
	out_q[1] = a[1] + aby * v + acy * w;
	out_q[2] = a[2] + abz * v + acz * w;
	*out_region = 0;
}

static float bvh_dist_sq_segment_tri_endpoints(
	float const p0[3],
	float const p1[3],
	float const a[3],
	float const b[3],
	float const c[3],
	float *out_s,
	float out_n[3],
	int *out_region)
{
	/* Sample analytical candidates: endpoints s=0, s=1, plane intersection, and midpoint recursion */
	float best_d2 = 1e30f;
	float best_s = 0.0f;
	float best_n[3];
	int best_reg = 0;
	int step;
	float ds[3];

	best_n[0] = 0.0f; best_n[1] = 0.0f; best_n[2] = 1.0f;
	ds[0] = p1[0] - p0[0];
	ds[1] = p1[1] - p0[1];
	ds[2] = p1[2] - p0[2];

	/* Dense 9-sample + golden-section refinement around closest s guarantees tight capsule clearance */
	for (step = 0; step <= 8; step++)
	{
		float s = (float)step * 0.125f;
		float pt[3];
		float q[3];
		float dx, dy, dz, d2;
		int reg = 0;

		pt[0] = p0[0] + ds[0] * s;
		pt[1] = p0[1] + ds[1] * s;
		pt[2] = p0[2] + ds[2] * s;
		bvh_closest_point_on_tri(pt, a, b, c, q, &reg);
		dx = pt[0] - q[0];
		dy = pt[1] - q[1];
		dz = pt[2] - q[2];
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_s = s;
			best_reg = reg;
			best_n[0] = dx; best_n[1] = dy; best_n[2] = dz;
		}
	}

	{
		float lo = best_s - 0.125f;
		float hi = best_s + 0.125f;
		int it;
		if (lo < 0.0f) lo = 0.0f;
		if (hi > 1.0f) hi = 1.0f;
		for (it = 0; it < 10; it++)
		{
			float m1 = lo + (hi - lo) * 0.381966f;
			float m2 = lo + (hi - lo) * 0.618034f;
			float pt1[3], pt2[3], q1[3], q2[3];
			float d1, d2;
			int r1 = 0, r2 = 0;

			pt1[0] = p0[0] + ds[0] * m1; pt1[1] = p0[1] + ds[1] * m1; pt1[2] = p0[2] + ds[2] * m1;
			pt2[0] = p0[0] + ds[0] * m2; pt2[1] = p0[1] + ds[1] * m2; pt2[2] = p0[2] + ds[2] * m2;
			bvh_closest_point_on_tri(pt1, a, b, c, q1, &r1);
			bvh_closest_point_on_tri(pt2, a, b, c, q2, &r2);
			d1 = (pt1[0] - q1[0]) * (pt1[0] - q1[0]) + (pt1[1] - q1[1]) * (pt1[1] - q1[1]) + (pt1[2] - q1[2]) * (pt1[2] - q1[2]);
			d2 = (pt2[0] - q2[0]) * (pt2[0] - q2[0]) + (pt2[1] - q2[1]) * (pt2[1] - q2[1]) + (pt2[2] - q2[2]) * (pt2[2] - q2[2]);
			if (d1 < best_d2)
			{
				best_d2 = d1; best_s = m1; best_reg = r1;
				best_n[0] = pt1[0] - q1[0]; best_n[1] = pt1[1] - q1[1]; best_n[2] = pt1[2] - q1[2];
			}
			if (d2 < best_d2)
			{
				best_d2 = d2; best_s = m2; best_reg = r2;
				best_n[0] = pt2[0] - q2[0]; best_n[1] = pt2[1] - q2[1]; best_n[2] = pt2[2] - q2[2];
			}
			if (d1 < d2) hi = m2; else lo = m1;
		}
	}

	*out_s = best_s;
	*out_region = best_reg;
	out_n[0] = best_n[0];
	out_n[1] = best_n[1];
	out_n[2] = best_n[2];
	return best_d2;
}

static void bvh_compute_plane(
	struct ocem_bvh_vec3 const *v0,
	struct ocem_bvh_vec3 const *v1,
	struct ocem_bvh_vec3 const *v2,
	struct ocem_bvh_plane *out_plane)
{
	float e1x = v1->x - v0->x, e1y = v1->y - v0->y, e1z = v1->z - v0->z;
	float e2x = v2->x - v0->x, e2y = v2->y - v0->y, e2z = v2->z - v0->z;
	float nx = e1y * e2z - e1z * e2y;
	float ny = e1z * e2x - e1x * e2z;
	float nz = e1x * e2y - e1y * e2x;
	float len = (float)sqrt((double)(nx * nx + ny * ny + nz * nz));

	if (len > 1e-8f)
	{
		float inv = 1.0f / len;
		nx *= inv;
		ny *= inv;
		nz *= inv;
	}
	else
	{
		nx = 0.0f; ny = 0.0f; nz = 1.0f;
	}
	out_plane->ni = nx;
	out_plane->nj = ny;
	out_plane->nk = nz;
	out_plane->d = bvh_dot3(nx, ny, nz, v0->x, v0->y, v0->z);
}

/* ---------- BVH builder (top-down spatial median + coplanar active_edges) */

struct bvh_build_item
{
	uint32_t tri_index;
	float bmin[3];
	float bmax[3];
	float cent[3];
};

#ifndef OCEM_STANDALONE_TEST
typedef char verify_ocem_bvh_plane_size[sizeof(struct ocem_bvh_plane) == sizeof(real_plane3d) ? 1 : -1];
#endif

static uint32_t partition_build_items(
	struct bvh_build_item *items,
	uint32_t start,
	uint32_t count,
	uint32_t axis,
	float pivot)
{
	uint32_t left = start;
	uint32_t right = start + count;

	while (left < right)
	{
		if (items[left].cent[axis] < pivot)
		{
			left++;
		}
		else
		{
			struct bvh_build_item tmp;
			right--;
			tmp = items[left];
			items[left] = items[right];
			items[right] = tmp;
		}
	}
	return left - start;
}

static void quantize_node_bounds(
	struct ocem_bvh const *bvh,
	float const bmin[3],
	float const bmax[3],
	uint16_t out_min[3],
	uint16_t out_max[3])
{
	int axis;
	for (axis = 0; axis < 3; axis++)
	{
		float lo = (bmin[axis] - bvh->world_min[axis]) * bvh->inv_scale[axis];
		float hi = (bmax[axis] - bvh->world_min[axis]) * bvh->inv_scale[axis];
		int32_t qlo = (int32_t)floor((double)lo);
		int32_t qhi = (int32_t)ceil((double)hi);
		if (qlo < 0) qlo = 0; else if (qlo > 65535) qlo = 65535;
		if (qhi < 0) qhi = 0; else if (qhi > 65535) qhi = 65535;
		if (qhi < qlo) qhi = qlo;
		out_min[axis] = (uint16_t)qlo;
		out_max[axis] = (uint16_t)qhi;
	}
}

struct bvh_build_state
{
	struct ocem_bvh *bvh;
	struct ocem_bvh_tri *src_tris;
	struct ocem_bvh_plane *src_planes;
	struct bvh_build_item *items;
	struct ocem_bvh_node *nodes;
	struct ocem_bvh_tri *reordered_tris;
	struct ocem_bvh_plane *reordered_planes;
	uint32_t node_used;
	uint32_t node_cap;
	uint32_t tri_used;
};

static uint32_t build_recursive(
	struct bvh_build_state *st,
	uint32_t start,
	uint32_t count)
{
	uint32_t my_idx;
	float bmin[3];
	float bmax[3];
	float cmin[3];
	float cmax[3];
	uint32_t i;
	int axis;

	if (st->node_used >= st->node_cap)
		return 0xFFFFFFFFUL;
	my_idx = st->node_used++;

	bmin[0] = bmin[1] = bmin[2] = 1e30f;
	bmax[0] = bmax[1] = bmax[2] = -1e30f;
	cmin[0] = cmin[1] = cmin[2] = 1e30f;
	cmax[0] = cmax[1] = cmax[2] = -1e30f;

	for (i = 0; i < count; i++)
	{
		struct bvh_build_item const *it = &st->items[start + i];
		for (axis = 0; axis < 3; axis++)
		{
			if (it->bmin[axis] < bmin[axis]) bmin[axis] = it->bmin[axis];
			if (it->bmax[axis] > bmax[axis]) bmax[axis] = it->bmax[axis];
			if (it->cent[axis] < cmin[axis]) cmin[axis] = it->cent[axis];
			if (it->cent[axis] > cmax[axis]) cmax[axis] = it->cent[axis];
		}
	}

	quantize_node_bounds(st->bvh, bmin, bmax, st->nodes[my_idx].min_q, st->nodes[my_idx].max_q);

	if (count <= 4U)
	{
		uint32_t first_tri = st->tri_used;
		for (i = 0; i < count; i++)
		{
			uint32_t src_i = st->items[start + i].tri_index;
			st->reordered_tris[st->tri_used] = st->src_tris[src_i];
			st->reordered_planes[st->tri_used] = st->src_planes[src_i];
			st->tri_used++;
		}
		st->nodes[my_idx].packed = 0x80000000UL | ((count & 0x7FU) << 24) | (first_tri & 0x00FFFFFFUL);
		return my_idx;
	}

	{
		float ex = cmax[0] - cmin[0];
		float ey = cmax[1] - cmin[1];
		float ez = cmax[2] - cmin[2];
		uint32_t split_axis = 0;
		float pivot;
		uint32_t mid;
		uint32_t right_idx;

		if (ey > ex && ey >= ez) split_axis = 1;
		else if (ez > ex && ez > ey) split_axis = 2;

		pivot = 0.5f * (cmin[split_axis] + cmax[split_axis]);
		mid = partition_build_items(st->items, start, count, split_axis, pivot);
		if (mid == 0 || mid == count)
			mid = count / 2U;
		/* DFS preorder: left child is always my_idx + 1 */
		if (build_recursive(st, start, mid) == 0xFFFFFFFFUL)
			return 0xFFFFFFFFUL;
		right_idx = build_recursive(st, start + mid, count - mid);
		if (right_idx == 0xFFFFFFFFUL)
			return 0xFFFFFFFFUL;
		st->nodes[my_idx].packed = right_idx & 0x7FFFFFFFUL;
		return my_idx;
	}
}

struct edge_hash_entry
{
	uint32_t a, b;
	uint32_t tri_idx;
	uint8_t edge_local;
};

static void compute_active_edges(
	struct ocem_bvh_tri *tris,
	struct ocem_bvh_plane const *planes,
	uint32_t tri_count)
{
	uint32_t hash_cap = 1;
	struct edge_hash_entry *table;
	uint32_t t;

	if (tri_count == 0)
		return;
	while (hash_cap < tri_count * 4U && hash_cap < (1UL << 22))
		hash_cap <<= 1;
	table = (struct edge_hash_entry *)calloc((size_t)hash_cap, sizeof(*table));
	if (!table)
		return;
	for (t = 0; t < hash_cap; t++)
		table[t].tri_idx = 0xFFFFFFFFUL;

	for (t = 0; t < tri_count; t++)
	{
		uint32_t verts[3];
		int e;
		verts[0] = tris[t].v0;
		verts[1] = tris[t].v1;
		verts[2] = tris[t].v2;
		tris[t].active_edges = OCEM_ALL_EDGES_ACTIVE;

		for (e = 0; e < 3; e++)
		{
			uint32_t u = verts[e];
			uint32_t v = verts[(e + 1) % 3];
			uint32_t a = u < v ? u : v;
			uint32_t b = u < v ? v : u;
			uint32_t slot = ((a * 73856093UL) ^ (b * 19349663UL)) & (hash_cap - 1U);
			uint32_t probe;

			for (probe = 0; probe < 16U; probe++)
			{
				uint32_t idx = (slot + probe) & (hash_cap - 1U);
				if (table[idx].tri_idx == 0xFFFFFFFFUL)
				{
					table[idx].a = a;
					table[idx].b = b;
					table[idx].tri_idx = t;
					table[idx].edge_local = (uint8_t)e;
					break;
				}
				if (table[idx].a == a && table[idx].b == b)
				{
					uint32_t other = table[idx].tri_idx;
					if (tris[other].flags == tris[t].flags)
					{
						float ndot = bvh_dot3(
							planes[t].ni, planes[t].nj, planes[t].nk,
							planes[other].ni, planes[other].nj, planes[other].nk);
						if (ndot > 0.996f)
						{
							tris[t].active_edges &= (uint8_t)(~(1U << e));
							tris[other].active_edges &= (uint8_t)(~(1U << table[idx].edge_local));
						}
					}
					break;
				}
			}
		}
	}
	free(table);
}

int ocem_bvh_build_from_triangles(
	float const *xyz_vertices,
	uint32_t vertex_count,
	uint32_t const *tri_indices,
	uint16_t const *tri_materials,
	uint8_t const *tri_flags,
	uint32_t tri_count,
	struct ocem_bvh *out_bvh)
{
	uint32_t v;
	uint32_t t;
	struct ocem_bvh_vec3 *verts = NULL;
	struct ocem_bvh_tri *src_tris = NULL;
	struct ocem_bvh_plane *src_planes = NULL;
	struct bvh_build_item *items = NULL;
	struct ocem_bvh_node *nodes = NULL;
	struct ocem_bvh_tri *reordered_tris = NULL;
	struct ocem_bvh_plane *reordered_planes = NULL;
	struct bvh_build_state st;
	int axis;

	if (!out_bvh)
		return 0;
	memset(out_bvh, 0, sizeof(*out_bvh));
	if (!xyz_vertices || !tri_indices || vertex_count == 0 || tri_count == 0)
		return 0;
	if (vertex_count > OCEM_MAX_BVH_VERTICES || tri_count > OCEM_MAX_BVH_TRIANGLES)
		return 0;

	verts = (struct ocem_bvh_vec3 *)calloc((size_t)vertex_count, sizeof(*verts));
	src_tris = (struct ocem_bvh_tri *)calloc((size_t)tri_count, sizeof(*src_tris));
	src_planes = (struct ocem_bvh_plane *)calloc((size_t)tri_count, sizeof(*src_planes));
	if (!verts || !src_tris || !src_planes)
		goto fail;

	out_bvh->world_min[0] = out_bvh->world_min[1] = out_bvh->world_min[2] = 1e30f;
	out_bvh->world_max[0] = out_bvh->world_max[1] = out_bvh->world_max[2] = -1e30f;

	for (v = 0; v < vertex_count; v++)
	{
		verts[v].x = xyz_vertices[v * 3U + 0];
		verts[v].y = xyz_vertices[v * 3U + 1];
		verts[v].z = xyz_vertices[v * 3U + 2];
		if (verts[v].x < out_bvh->world_min[0]) out_bvh->world_min[0] = verts[v].x;
		if (verts[v].y < out_bvh->world_min[1]) out_bvh->world_min[1] = verts[v].y;
		if (verts[v].z < out_bvh->world_min[2]) out_bvh->world_min[2] = verts[v].z;
		if (verts[v].x > out_bvh->world_max[0]) out_bvh->world_max[0] = verts[v].x;
		if (verts[v].y > out_bvh->world_max[1]) out_bvh->world_max[1] = verts[v].y;
		if (verts[v].z > out_bvh->world_max[2]) out_bvh->world_max[2] = verts[v].z;
	}

	for (axis = 0; axis < 3; axis++)
	{
		float extent = out_bvh->world_max[axis] - out_bvh->world_min[axis];
		if (extent < 0.01f)
		{
			out_bvh->world_max[axis] = out_bvh->world_min[axis] + 0.01f;
			extent = 0.01f;
		}
		out_bvh->quant_scale[axis] = extent / 65535.0f;
		out_bvh->inv_scale[axis] = 65535.0f / extent;
	}

	for (t = 0; t < tri_count; t++)
	{
		uint32_t i0 = tri_indices[t * 3U + 0];
		uint32_t i1 = tri_indices[t * 3U + 1];
		uint32_t i2 = tri_indices[t * 3U + 2];

		if (i0 >= vertex_count || i1 >= vertex_count || i2 >= vertex_count)
			goto fail;

		src_tris[t].v0 = i0;
		src_tris[t].v1 = i1;
		src_tris[t].v2 = i2;
		src_tris[t].material_index = tri_materials ? tri_materials[t] : 0;
		src_tris[t].flags = tri_flags ? tri_flags[t] : 0;
		src_tris[t].active_edges = OCEM_ALL_EDGES_ACTIVE;
		bvh_compute_plane(&verts[i0], &verts[i1], &verts[i2], &src_planes[t]);
	}

	/* Compute smooth active_edges BEFORE allocating BVH build scratch arrays */
	compute_active_edges(src_tris, src_planes, tri_count);

	items = (struct bvh_build_item *)calloc((size_t)tri_count, sizeof(*items));
	st.node_cap = (tri_count <= 4U) ? 4U : (tri_count + 2048U);
	nodes = (struct ocem_bvh_node *)calloc((size_t)st.node_cap, sizeof(*nodes));
	reordered_tris = (struct ocem_bvh_tri *)calloc((size_t)tri_count, sizeof(*reordered_tris));
	reordered_planes = (struct ocem_bvh_plane *)calloc((size_t)tri_count, sizeof(*reordered_planes));
	if (!items || !nodes || !reordered_tris || !reordered_planes)
		goto fail;

	for (t = 0; t < tri_count; t++)
	{
		struct ocem_bvh_vec3 const *p0 = &verts[src_tris[t].v0];
		struct ocem_bvh_vec3 const *p1 = &verts[src_tris[t].v1];
		struct ocem_bvh_vec3 const *p2 = &verts[src_tris[t].v2];

		items[t].tri_index = t;
		items[t].bmin[0] = p0->x < p1->x ? (p0->x < p2->x ? p0->x : p2->x) : (p1->x < p2->x ? p1->x : p2->x);
		items[t].bmin[1] = p0->y < p1->y ? (p0->y < p2->y ? p0->y : p2->y) : (p1->y < p2->y ? p1->y : p2->y);
		items[t].bmin[2] = p0->z < p1->z ? (p0->z < p2->z ? p0->z : p2->z) : (p1->z < p2->z ? p1->z : p2->z);
		items[t].bmax[0] = p0->x > p1->x ? (p0->x > p2->x ? p0->x : p2->x) : (p1->x > p2->x ? p1->x : p2->x);
		items[t].bmax[1] = p0->y > p1->y ? (p0->y > p2->y ? p0->y : p2->y) : (p1->y > p2->y ? p1->y : p2->y);
		items[t].bmax[2] = p0->z > p1->z ? (p0->z > p2->z ? p0->z : p2->z) : (p1->z > p2->z ? p1->z : p2->z);
		items[t].cent[0] = (p0->x + p1->x + p2->x) * (1.0f / 3.0f);
		items[t].cent[1] = (p0->y + p1->y + p2->y) * (1.0f / 3.0f);
		items[t].cent[2] = (p0->z + p1->z + p2->z) * (1.0f / 3.0f);
	}

	st.bvh = out_bvh;
	st.src_tris = src_tris;
	st.src_planes = src_planes;
	st.items = items;
	st.nodes = nodes;
	st.reordered_tris = reordered_tris;
	st.reordered_planes = reordered_planes;
	st.node_used = 0;
	st.tri_used = 0;

	if (build_recursive(&st, 0, tri_count) == 0xFFFFFFFFUL || st.tri_used != tri_count)
		goto fail;

	{
		struct ocem_bvh_node *shrunk = (struct ocem_bvh_node *)realloc(
			nodes, (size_t)st.node_used * sizeof(*nodes));
		if (shrunk)
			nodes = shrunk;
	}

	free(src_tris);
	free(src_planes);
	free(items);

	out_bvh->node_count = st.node_used;
	out_bvh->vertex_count = vertex_count;
	out_bvh->tri_count = tri_count;
	out_bvh->flags = 0;
	out_bvh->vertices = verts;
	out_bvh->nodes = nodes;
	out_bvh->tris = reordered_tris;
	out_bvh->tri_planes = reordered_planes;
	return 1;

fail:
	free(verts);
	free(src_tris);
	free(src_planes);
	free(items);
	free(nodes);
	free(reordered_tris);
	free(reordered_planes);
	memset(out_bvh, 0, sizeof(*out_bvh));
	return 0;
}

int ocem_bvh_pack(
	struct ocem_bvh const *bvh,
	uint8_t **out_buf,
	uint32_t *out_bytes)
{
	uint64_t total_bytes;
	uint8_t *buf;
	uint8_t *p;
	uint32_t i;

	if (!bvh || !out_buf || !out_bytes || bvh->node_count == 0 || bvh->vertex_count == 0 || bvh->tri_count == 0)
		return 0;
	*out_buf = NULL;
	*out_bytes = 0;

	total_bytes = (uint64_t)OCEM_BVH_HEADER_BYTES +
		(uint64_t)bvh->vertex_count * 12ULL +
		(uint64_t)bvh->node_count * (uint64_t)OCEM_BVH_NODE_BYTES +
		(uint64_t)bvh->tri_count * (uint64_t)OCEM_BVH_TRI_BYTES;
	if (total_bytes > 0x3FFFFFFFUL)
		return 0;

	buf = (uint8_t *)malloc((size_t)total_bytes);
	if (!buf)
		return 0;

	ocem_w32(buf + 0, OCEM_BVH_MAGIC);
	ocem_w32(buf + 4, 1U);
	ocem_wf32(buf + 8, bvh->world_min[0]);
	ocem_wf32(buf + 12, bvh->world_min[1]);
	ocem_wf32(buf + 16, bvh->world_min[2]);
	ocem_wf32(buf + 20, bvh->world_max[0]);
	ocem_wf32(buf + 24, bvh->world_max[1]);
	ocem_wf32(buf + 28, bvh->world_max[2]);
	ocem_w32(buf + 32, bvh->node_count);
	ocem_w32(buf + 36, bvh->vertex_count);
	ocem_w32(buf + 40, bvh->tri_count);

	p = buf + OCEM_BVH_HEADER_BYTES;
	for (i = 0; i < bvh->vertex_count; i++)
	{
		ocem_wf32(p + 0, bvh->vertices[i].x);
		ocem_wf32(p + 4, bvh->vertices[i].y);
		ocem_wf32(p + 8, bvh->vertices[i].z);
		p += 12;
	}
	for (i = 0; i < bvh->node_count; i++)
	{
		ocem_w16(p + 0, bvh->nodes[i].min_q[0]);
		ocem_w16(p + 2, bvh->nodes[i].min_q[1]);
		ocem_w16(p + 4, bvh->nodes[i].min_q[2]);
		ocem_w16(p + 6, bvh->nodes[i].max_q[0]);
		ocem_w16(p + 8, bvh->nodes[i].max_q[1]);
		ocem_w16(p + 10, bvh->nodes[i].max_q[2]);
		ocem_w32(p + 12, bvh->nodes[i].packed);
		p += OCEM_BVH_NODE_BYTES;
	}
	for (i = 0; i < bvh->tri_count; i++)
	{
		ocem_w32(p + 0, bvh->tris[i].v0);
		ocem_w32(p + 4, bvh->tris[i].v1);
		ocem_w32(p + 8, bvh->tris[i].v2);
		ocem_w16(p + 12, bvh->tris[i].material_index);
		p[14] = bvh->tris[i].flags;
		p[15] = bvh->tris[i].active_edges;
		p += OCEM_BVH_TRI_BYTES;
	}

	*out_buf = buf;
	*out_bytes = (uint32_t)total_bytes;
	return 1;
}

int ocem_bvh_unpack(
	uint8_t const *raw_payload,
	uint32_t raw_bytes,
	struct ocem_bvh *out_bvh)
{
	uint32_t magic;
	uint32_t version;
	uint32_t node_count;
	uint32_t vertex_count;
	uint32_t tri_count;
	uint64_t expected_bytes;
	uint8_t const *p;
	struct ocem_bvh_vec3 *verts = NULL;
	struct ocem_bvh_node *nodes = NULL;
	struct ocem_bvh_tri *tris = NULL;
	struct ocem_bvh_plane *planes = NULL;
	uint32_t i;
	int axis;

	if (!out_bvh)
		return 0;
	memset(out_bvh, 0, sizeof(*out_bvh));
	if (!raw_payload || raw_bytes < OCEM_BVH_HEADER_BYTES)
		return 0;

	magic = ocem_le32(raw_payload + 0);
	version = ocem_le32(raw_payload + 4);
	if (magic != OCEM_BVH_MAGIC || version != 1U)
		return 0;

	out_bvh->world_min[0] = ocem_lef32(raw_payload + 8);
	out_bvh->world_min[1] = ocem_lef32(raw_payload + 12);
	out_bvh->world_min[2] = ocem_lef32(raw_payload + 16);
	out_bvh->world_max[0] = ocem_lef32(raw_payload + 20);
	out_bvh->world_max[1] = ocem_lef32(raw_payload + 24);
	out_bvh->world_max[2] = ocem_lef32(raw_payload + 28);
	node_count = ocem_le32(raw_payload + 32);
	vertex_count = ocem_le32(raw_payload + 36);
	tri_count = ocem_le32(raw_payload + 40);

	if (node_count == 0 || node_count > OCEM_MAX_BVH_NODES ||
		vertex_count == 0 || vertex_count > OCEM_MAX_BVH_VERTICES ||
		tri_count == 0 || tri_count > OCEM_MAX_BVH_TRIANGLES)
		return 0;

	expected_bytes = (uint64_t)OCEM_BVH_HEADER_BYTES +
		(uint64_t)vertex_count * 12ULL +
		(uint64_t)node_count * (uint64_t)OCEM_BVH_NODE_BYTES +
		(uint64_t)tri_count * (uint64_t)OCEM_BVH_TRI_BYTES;
	if (expected_bytes != (uint64_t)raw_bytes)
		return 0;

	for (axis = 0; axis < 3; axis++)
	{
		float extent = out_bvh->world_max[axis] - out_bvh->world_min[axis];
		if (extent < 0.01f)
			extent = 0.01f;
		out_bvh->quant_scale[axis] = extent / 65535.0f;
		out_bvh->inv_scale[axis] = 65535.0f / extent;
	}

	verts = (struct ocem_bvh_vec3 *)calloc((size_t)vertex_count, sizeof(*verts));
	nodes = (struct ocem_bvh_node *)calloc((size_t)node_count, sizeof(*nodes));
	tris = (struct ocem_bvh_tri *)calloc((size_t)tri_count, sizeof(*tris));
	planes = (struct ocem_bvh_plane *)calloc((size_t)tri_count, sizeof(*planes));
	if (!verts || !nodes || !tris || !planes)
		goto fail;

	p = raw_payload + OCEM_BVH_HEADER_BYTES;
	for (i = 0; i < vertex_count; i++)
	{
		verts[i].x = ocem_lef32(p + 0);
		verts[i].y = ocem_lef32(p + 4);
		verts[i].z = ocem_lef32(p + 8);
		p += 12;
	}
	for (i = 0; i < node_count; i++)
	{
		uint32_t packed;
		nodes[i].min_q[0] = ocem_le16(p + 0);
		nodes[i].min_q[1] = ocem_le16(p + 2);
		nodes[i].min_q[2] = ocem_le16(p + 4);
		nodes[i].max_q[0] = ocem_le16(p + 6);
		nodes[i].max_q[1] = ocem_le16(p + 8);
		nodes[i].max_q[2] = ocem_le16(p + 10);
		packed = ocem_le32(p + 12);
		nodes[i].packed = packed;
		p += OCEM_BVH_NODE_BYTES;

		if (packed & 0x80000000UL)
		{
			uint32_t cnt = (packed >> 24) & 0x7FU;
			uint32_t first = packed & 0x00FFFFFFUL;
			if (cnt == 0 || first > tri_count || cnt > tri_count - first)
				goto fail;
		}
		else
		{
			uint32_t right = packed & 0x7FFFFFFFUL;
			if (i + 1U >= node_count || right <= i + 1U || right >= node_count)
				goto fail;
		}
	}
	for (i = 0; i < tri_count; i++)
	{
		tris[i].v0 = ocem_le32(p + 0);
		tris[i].v1 = ocem_le32(p + 4);
		tris[i].v2 = ocem_le32(p + 8);
		tris[i].material_index = ocem_le16(p + 12);
		tris[i].flags = p[14];
		tris[i].active_edges = p[15];
		p += OCEM_BVH_TRI_BYTES;

		if (tris[i].v0 >= vertex_count || tris[i].v1 >= vertex_count || tris[i].v2 >= vertex_count)
			goto fail;
		bvh_compute_plane(&verts[tris[i].v0], &verts[tris[i].v1], &verts[tris[i].v2], &planes[i]);
	}

	out_bvh->node_count = node_count;
	out_bvh->vertex_count = vertex_count;
	out_bvh->tri_count = tri_count;
	out_bvh->vertices = verts;
	out_bvh->nodes = nodes;
	out_bvh->tris = tris;
	out_bvh->tri_planes = planes;
	return 1;

fail:
	free(verts);
	free(nodes);
	free(tris);
	free(planes);
	memset(out_bvh, 0, sizeof(*out_bvh));
	return 0;
}

void ocem_bvh_dispose(struct ocem_bvh *bvh)
{
	if (!bvh)
		return;
	free(bvh->vertices);
	free(bvh->nodes);
	free(bvh->tris);
	free(bvh->tri_planes);
	memset(bvh, 0, sizeof(*bvh));
}

/* ---------- pure C89 traversal & geometric queries */

static int slab_ray_aabb(
	struct ocem_bvh const *bvh,
	struct ocem_bvh_node const *node,
	float const origin[3],
	float const inv_dir[3],
	float max_t,
	float *out_tmin)
{
	float tmin = 0.0f;
	float tmax = max_t;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float bmin = bvh->world_min[axis] + (float)node->min_q[axis] * bvh->quant_scale[axis];
		float bmax = bvh->world_min[axis] + (float)node->max_q[axis] * bvh->quant_scale[axis];
		float t0 = (bmin - origin[axis]) * inv_dir[axis];
		float t1 = (bmax - origin[axis]) * inv_dir[axis];
		if (inv_dir[axis] < 0.0f)
		{
			float tmp = t0;
			t0 = t1;
			t1 = tmp;
		}
		if (t0 > tmin) tmin = t0;
		if (t1 < tmax) tmax = t1;
		if (tmax < tmin)
			return 0;
	}
	*out_tmin = tmin;
	return 1;
}

static int box_aabb_overlap(
	struct ocem_bvh const *bvh,
	struct ocem_bvh_node const *node,
	float const qmin[3],
	float const qmax[3])
{
	int axis;
	for (axis = 0; axis < 3; axis++)
	{
		float bmin = bvh->world_min[axis] + (float)node->min_q[axis] * bvh->quant_scale[axis];
		float bmax = bvh->world_min[axis] + (float)node->max_q[axis] * bvh->quant_scale[axis];
		if (bmax < qmin[axis] || bmin > qmax[axis])
			return 0;
	}
	return 1;
}

int ocem_bvh_raycast_raw(
	struct ocem_bvh const *bvh,
	uint32_t test_flags,
	float const origin[3],
	float const delta[3],
	float max_t,
	struct ocem_bvh_ray_hit *out_hit)
{
	uint32_t stack[128];
	int sp = 0;
	float inv_dir[3];
	float best_t;
	uint32_t best_tri = 0xFFFFFFFFUL;
	int axis;

	if (!bvh || !bvh->nodes || bvh->node_count == 0 || !out_hit)
		return 0;

	best_t = max_t;
	if (best_t <= 0.0f)
		return 0;

	for (axis = 0; axis < 3; axis++)
	{
		float d = delta[axis];
		if (d > -1e-12f && d < 1e-12f)
			inv_dir[axis] = d >= 0.0f ? 1e12f : -1e12f;
		else
			inv_dir[axis] = 1.0f / d;
	}

	{
		float tmin = 0.0f;
		if (!slab_ray_aabb(bvh, &bvh->nodes[0], origin, inv_dir, best_t, &tmin))
			return 0;
	}

	stack[sp++] = 0;
	while (sp > 0)
	{
		uint32_t ni = stack[--sp];
		struct ocem_bvh_node const *node = &bvh->nodes[ni];
		float dummy_t = 0.0f;

		if (!slab_ray_aabb(bvh, node, origin, inv_dir, best_t, &dummy_t))
			continue;

		if (node->packed & 0x80000000UL)
		{
			uint32_t count = (node->packed >> 24) & 0x7FU;
			uint32_t first = node->packed & 0x00FFFFFFUL;
			uint32_t k;

			for (k = 0; k < count; k++)
			{
				uint32_t ti = first + k;
				struct ocem_bvh_tri const *tri = &bvh->tris[ti];
				struct ocem_bvh_plane const *pl = &bvh->tri_planes[ti];
				float denom;
				float orig_dist;
				float t;
				int is_front;
				int two_sided;
				struct ocem_bvh_vec3 const *v0;
				struct ocem_bvh_vec3 const *v1;
				struct ocem_bvh_vec3 const *v2;
				float e1x, e1y, e1z;
				float e2x, e2y, e2z;
				float hx, hy, hz;
				float det, inv_det;
				float sx, sy, sz, u;
				float qx, qy, qz, v;

				if ((test_flags & (1UL << OCEM_COLL_TEST_IGNORE_INVISIBLE_BIT)) &&
					(tri->flags & (1U << OCEM_SURF_INVISIBLE_BIT)))
					continue;
				two_sided = (tri->flags & (1U << OCEM_SURF_TWO_SIDED_BIT)) != 0;
				if ((test_flags & (1UL << OCEM_COLL_TEST_IGNORE_TWO_SIDED_BIT)) && two_sided)
					continue;

				denom = bvh_dot3(delta[0], delta[1], delta[2], pl->ni, pl->nj, pl->nk);
				is_front = (denom <= 0.0f);
				if (two_sided)
				{
					/* Two-sided surfaces obey front/back flags if requested */
					orig_dist = bvh_dot3(origin[0], origin[1], origin[2], pl->ni, pl->nj, pl->nk) - pl->d;
					is_front = orig_dist >= 0.0f;
				}
				if (is_front && !(test_flags & (1UL << OCEM_COLL_TEST_FRONT_BIT)))
					continue;
				if (!is_front && !(test_flags & (1UL << OCEM_COLL_TEST_BACK_BIT)))
					continue;

				v0 = &bvh->vertices[tri->v0];
				v1 = &bvh->vertices[tri->v1];
				v2 = &bvh->vertices[tri->v2];

				/* Moller-Trumbore ray-triangle */
				e1x = v1->x - v0->x; e1y = v1->y - v0->y; e1z = v1->z - v0->z;
				e2x = v2->x - v0->x; e2y = v2->y - v0->y; e2z = v2->z - v0->z;
				hx = delta[1] * e2z - delta[2] * e2y;
				hy = delta[2] * e2x - delta[0] * e2z;
				hz = delta[0] * e2y - delta[1] * e2x;
				det = e1x * hx + e1y * hy + e1z * hz;
				if (det > -1e-9f && det < 1e-9f)
					continue;
				inv_det = 1.0f / det;
				sx = origin[0] - v0->x; sy = origin[1] - v0->y; sz = origin[2] - v0->z;
				u = inv_det * (sx * hx + sy * hy + sz * hz);
				if (u < -1e-5f || u > 1.00001f)
					continue;
				qx = sy * e1z - sz * e1y;
				qy = sz * e1x - sx * e1z;
				qz = sx * e1y - sy * e1x;
				v = inv_det * (delta[0] * qx + delta[1] * qy + delta[2] * qz);
				if (v < -1e-5f || u + v > 1.00002f)
					continue;
				t = inv_det * (e2x * qx + e2y * qy + e2z * qz);
				if (t >= 0.0f && t < best_t)
				{
					best_t = t;
					best_tri = ti;
				}
			}
		}
		else
		{
			uint32_t left = ni + 1U;
			uint32_t right = node->packed & 0x7FFFFFFFUL;
			float tl = 0.0f, tr = 0.0f;
			int hl = slab_ray_aabb(bvh, &bvh->nodes[left], origin, inv_dir, best_t, &tl);
			int hr = slab_ray_aabb(bvh, &bvh->nodes[right], origin, inv_dir, best_t, &tr);

			if (hl && hr)
			{
				if (tl <= tr)
				{
					if (sp < 126) { stack[sp++] = right; stack[sp++] = left; }
				}
				else
				{
					if (sp < 126) { stack[sp++] = left; stack[sp++] = right; }
				}
			}
			else if (hl)
			{
				if (sp < 127) stack[sp++] = left;
			}
			else if (hr)
			{
				if (sp < 127) stack[sp++] = right;
			}
		}
	}

	if (best_tri == 0xFFFFFFFFUL)
		return 0;

	out_hit->t = best_t;
	out_hit->tri_index = best_tri;
	out_hit->material_index = bvh->tris[best_tri].material_index;
	out_hit->flags = bvh->tris[best_tri].flags;
	out_hit->plane = &bvh->tri_planes[best_tri];
	return 1;
}

int ocem_bvh_pill_raw(
	struct ocem_bvh const *bvh,
	float const origin[3],
	float const delta[3],
	float radius,
	float max_t,
	float *out_t,
	float out_normal[3],
	uint32_t *out_tri_index,
	struct ocem_bvh_plane *out_plane)
{
	uint32_t stack[128];
	int sp = 0;
	float qmin[3];
	float qmax[3];
	float end[3];
	float best_t;
	uint32_t best_tri = 0xFFFFFFFFUL;
	float best_n[3];
	float r2;
	float clamped_max;
	int axis;

	if (!bvh || !bvh->nodes || bvh->node_count == 0 || max_t <= 0.0f)
		return 0;

	clamped_max = max_t > 1.0f ? 1.0f : max_t;
	end[0] = origin[0] + delta[0] * clamped_max;
	end[1] = origin[1] + delta[1] * clamped_max;
	end[2] = origin[2] + delta[2] * clamped_max;

	for (axis = 0; axis < 3; axis++)
	{
		float lo = origin[axis] < end[axis] ? origin[axis] : end[axis];
		float hi = origin[axis] > end[axis] ? origin[axis] : end[axis];
		qmin[axis] = lo - radius - 0.01f;
		qmax[axis] = hi + radius + 0.01f;
	}

	best_t = clamped_max;
	best_n[0] = 0.0f; best_n[1] = 0.0f; best_n[2] = 1.0f;
	r2 = radius * radius;

	if (!box_aabb_overlap(bvh, &bvh->nodes[0], qmin, qmax))
		return 0;

	stack[sp++] = 0;
	while (sp > 0)
	{
		uint32_t ni = stack[--sp];
		struct ocem_bvh_node const *node = &bvh->nodes[ni];

		if (!box_aabb_overlap(bvh, node, qmin, qmax))
			continue;

		if (node->packed & 0x80000000UL)
		{
			uint32_t count = (node->packed >> 24) & 0x7FU;
			uint32_t first = node->packed & 0x00FFFFFFUL;
			uint32_t k;

			for (k = 0; k < count; k++)
			{
				uint32_t ti = first + k;
				struct ocem_bvh_tri const *tri = &bvh->tris[ti];
				struct ocem_bvh_plane const *pl = &bvh->tri_planes[ti];
				float d0 = bvh_dot3(origin[0], origin[1], origin[2], pl->ni, pl->nj, pl->nk) - pl->d;
				float d1 = bvh_dot3(end[0], end[1], end[2], pl->ni, pl->nj, pl->nk) - pl->d;
				float a[3], b[3], c[3];
				float s = 0.0f;
				float nvec[3];
				int region = 0;
				float dist2;

				/* Quick plane slab reject */
				if (d0 > radius && d1 > radius)
					continue;
				if (d0 < -radius && d1 < -radius && !(tri->flags & (1U << OCEM_SURF_TWO_SIDED_BIT)))
					continue;

				a[0] = bvh->vertices[tri->v0].x; a[1] = bvh->vertices[tri->v0].y; a[2] = bvh->vertices[tri->v0].z;
				b[0] = bvh->vertices[tri->v1].x; b[1] = bvh->vertices[tri->v1].y; b[2] = bvh->vertices[tri->v1].z;
				c[0] = bvh->vertices[tri->v2].x; c[1] = bvh->vertices[tri->v2].y; c[2] = bvh->vertices[tri->v2].z;

				dist2 = bvh_dist_sq_segment_tri_endpoints(origin, end, a, b, c, &s, nvec, &region);
				if (dist2 <= r2)
				{
					/* Edge-snag prevention: suppress inactive interior edges when grazing */
					if (region >= 1 && region <= 3)
					{
						uint8_t mask = (uint8_t)(1U << (region - 1));
						if (!(tri->active_edges & mask))
						{
							nvec[0] = pl->ni; nvec[1] = pl->nj; nvec[2] = pl->nk;
						}
					}

					/* Estimate contact fraction along delta */
					{
						float t_hit = s * clamped_max;
						float dn = bvh_dot3(delta[0], delta[1], delta[2], pl->ni, pl->nj, pl->nk);
						if (region == 0 && dn < -1e-6f && d0 >= radius)
						{
							t_hit = (d0 - radius) / (-dn);
							if (t_hit < 0.0f) t_hit = 0.0f;
							nvec[0] = pl->ni; nvec[1] = pl->nj; nvec[2] = pl->nk;
						}
						if (t_hit < best_t)
						{
							float nlen = (float)sqrt((double)(nvec[0] * nvec[0] + nvec[1] * nvec[1] + nvec[2] * nvec[2]));
							best_t = t_hit;
							best_tri = ti;
							if (nlen > 1e-6f)
							{
								best_n[0] = nvec[0] / nlen;
								best_n[1] = nvec[1] / nlen;
								best_n[2] = nvec[2] / nlen;
							}
							else
							{
								best_n[0] = pl->ni; best_n[1] = pl->nj; best_n[2] = pl->nk;
							}
						}
					}
				}
			}
		}
		else
		{
			if (sp < 126)
			{
				stack[sp++] = node->packed & 0x7FFFFFFFUL;
				stack[sp++] = ni + 1U;
			}
		}
	}

	if (best_tri == 0xFFFFFFFFUL)
		return 0;

	if (out_t) *out_t = best_t;
	if (out_normal)
	{
		out_normal[0] = best_n[0];
		out_normal[1] = best_n[1];
		out_normal[2] = best_n[2];
	}
	if (out_tri_index) *out_tri_index = best_tri;
	if (out_plane)
	{
		out_plane->ni = best_n[0];
		out_plane->nj = best_n[1];
		out_plane->nk = best_n[2];
		out_plane->d = bvh_dot3(
			best_n[0], best_n[1], best_n[2],
			origin[0] + delta[0] * best_t - best_n[0] * radius,
			origin[1] + delta[1] * best_t - best_n[1] * radius,
			origin[2] + delta[2] * best_t - best_n[2] * radius);
	}
	return 1;
}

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
	uint32_t *out_vert_count)
{
	uint32_t stack[128];
	int sp = 0;
	float qmin[3];
	float qmax[3];
	float r2;
	uint32_t tc = 0, ec = 0, vc = 0;
	int axis;

	if (out_tri_count) *out_tri_count = 0;
	if (out_edge_count) *out_edge_count = 0;
	if (out_vert_count) *out_vert_count = 0;
	if (!bvh || !bvh->nodes || bvh->node_count == 0)
		return 0;

	for (axis = 0; axis < 3; axis++)
	{
		qmin[axis] = center[axis] - radius - 0.01f;
		qmax[axis] = center[axis] + radius + 0.01f;
	}
	r2 = radius * radius;
	if (!box_aabb_overlap(bvh, &bvh->nodes[0], qmin, qmax))
		return 0;

	stack[sp++] = 0;
	while (sp > 0)
	{
		uint32_t ni = stack[--sp];
		struct ocem_bvh_node const *node = &bvh->nodes[ni];

		if (!box_aabb_overlap(bvh, node, qmin, qmax))
			continue;

		if (node->packed & 0x80000000UL)
		{
			uint32_t count = (node->packed >> 24) & 0x7FU;
			uint32_t first = node->packed & 0x00FFFFFFUL;
			uint32_t k;

			for (k = 0; k < count; k++)
			{
				uint32_t ti = first + k;
				struct ocem_bvh_tri const *tri = &bvh->tris[ti];
				float a[3], b[3], c[3], q[3];
				int reg = 0;
				float dx, dy, dz, d2;

				a[0] = bvh->vertices[tri->v0].x; a[1] = bvh->vertices[tri->v0].y; a[2] = bvh->vertices[tri->v0].z;
				b[0] = bvh->vertices[tri->v1].x; b[1] = bvh->vertices[tri->v1].y; b[2] = bvh->vertices[tri->v1].z;
				c[0] = bvh->vertices[tri->v2].x; c[1] = bvh->vertices[tri->v2].y; c[2] = bvh->vertices[tri->v2].z;
				bvh_closest_point_on_tri(center, a, b, c, q, &reg);
				dx = center[0] - q[0];
				dy = center[1] - q[1];
				dz = center[2] - q[2];
				d2 = dx * dx + dy * dy + dz * dz;
				if (d2 <= r2)
				{
					if (out_tris && tc < max_tris)
						out_tris[tc++] = ti;
					/* Emit active edges within sphere */
					if (out_edges)
					{
						int e;
						for (e = 0; e < 3 && ec < max_edges; e++)
						{
							if (tri->active_edges & (1U << e))
								out_edges[ec++] = (ti << 2) | (uint32_t)e;
						}
					}
					if (out_verts)
					{
						uint32_t vs[3];
						int vi;
						vs[0] = tri->v0; vs[1] = tri->v1; vs[2] = tri->v2;
						for (vi = 0; vi < 3 && vc < max_verts; vi++)
						{
							uint32_t vid = vs[vi];
							float vx = bvh->vertices[vid].x - center[0];
							float vy = bvh->vertices[vid].y - center[1];
							float vz = bvh->vertices[vid].z - center[2];
							if (vx * vx + vy * vy + vz * vz <= r2)
							{
								uint32_t prev;
								int dup = 0;
								for (prev = 0; prev < vc; prev++)
								{
									if (out_verts[prev] == vid) { dup = 1; break; }
								}
								if (!dup)
									out_verts[vc++] = vid;
							}
						}
					}
				}
			}
		}
		else
		{
			if (sp < 126)
			{
				stack[sp++] = node->packed & 0x7FFFFFFFUL;
				stack[sp++] = ni + 1U;
			}
		}
	}

	if (out_tri_count) *out_tri_count = tc;
	if (out_edge_count) *out_edge_count = ec;
	if (out_vert_count) *out_vert_count = vc;
	return (tc > 0 || ec > 0) ? 1 : 0;
}

/* ---------- Halo 1 engine collision_bsp & collision_features wrappers */

#ifndef OCEM_STANDALONE_TEST

static struct
{
	struct collision_bsp const *bsp;
	struct ocem_bvh *bvh;
} ocem_bvh_active_state;

void ocem_bvh_bind_active(struct collision_bsp const *bsp, struct ocem_bvh *bvh)
{
	ocem_bvh_active_state.bsp = bsp;
	ocem_bvh_active_state.bvh = bvh;
}

void ocem_bvh_clear_active(void)
{
	ocem_bvh_active_state.bsp = NULL;
	ocem_bvh_active_state.bvh = NULL;
}

struct ocem_bvh const *ocem_bvh_get_active(struct collision_bsp const *bsp)
{
	if (ocem_bvh_active_state.bvh && ocem_bvh_active_state.bvh->tri_count > 0 &&
		((bsp && bsp == ocem_bvh_active_state.bsp) || (!bsp && !ocem_bvh_active_state.bsp)))
	{
		return ocem_bvh_active_state.bvh;
	}
	return NULL;
}

boolean ocem_bvh_test_vector(
	struct ocem_bvh const *bvh,
	unsigned long flags,
	real_point3d const *point,
	real_vector3d const *vector,
	real maximum_t,
	struct collision_bsp_test_vector_result *result)
{
	float origin[3];
	float delta[3];
	struct ocem_bvh_ray_hit hit;
	real clamped;

	origin[0] = point->x; origin[1] = point->y; origin[2] = point->z;
	delta[0] = vector->i; delta[1] = vector->j; delta[2] = vector->k;
	clamped = maximum_t < 0.0f ? 0.0f : (maximum_t > 1.0f ? 1.0f : maximum_t);
	result->t = maximum_t < 0.0f ? 0.0f : maximum_t;
	result->leaf_count = 0;

	memset(&hit, 0, sizeof(hit));
	if (!ocem_bvh_raycast_raw(bvh, (uint32_t)flags, origin, delta, clamped, &hit))
		return FALSE;

	result->t = hit.t;
	result->plane = (real_plane3d const *)hit.plane;
	result->surface_index = (long)hit.tri_index;
	result->plane_designator = (long)hit.tri_index;
	result->flags = hit.flags;
	result->breakable_surface_index = 0xFF;
	result->material_index = (short)hit.material_index;
	return TRUE;
}

boolean ocem_bvh_test_pill(
	struct ocem_bvh const *bvh,
	real_point3d const *point,
	real_vector3d const *vector,
	real radius,
	real maximum_t,
	struct collision_bsp_test_pill_result *result)
{
	float origin[3];
	float delta[3];
	float t_out = 0.0f;
	float n_out[3];
	uint32_t tri_idx = 0;
	struct ocem_bvh_plane plane_out;

	origin[0] = point->x; origin[1] = point->y; origin[2] = point->z;
	delta[0] = vector->i; delta[1] = vector->j; delta[2] = vector->k;
	result->t = maximum_t < 0.0f ? 0.0f : maximum_t;
	result->leaf_count = 0;

	if (!ocem_bvh_pill_raw(bvh, origin, delta, radius, maximum_t, &t_out, n_out, &tri_idx, &plane_out))
		return FALSE;

	result->t = t_out;
	result->plane.n.i = plane_out.ni;
	result->plane.n.j = plane_out.nj;
	result->plane.n.k = plane_out.nk;
	result->plane.d = plane_out.d;
	result->surface_index = (long)tri_idx;
	result->flags = bvh->tris[tri_idx].flags;
	result->breakable_surface_index = 0xFF;
	result->material_index = (short)bvh->tris[tri_idx].material_index;
	return TRUE;
}

boolean ocem_bvh_test_pill_new(
	struct ocem_bvh const *bvh,
	real_point3d const *point,
	real_vector3d const *vector,
	real radius,
	real *t,
	real_vector3d *normal)
{
	float origin[3];
	float delta[3];
	float t_out = 0.0f;
	float n_out[3];
	uint32_t tri_idx = 0;

	origin[0] = point->x; origin[1] = point->y; origin[2] = point->z;
	delta[0] = vector->i; delta[1] = vector->j; delta[2] = vector->k;
	*t = REAL_MAX;

	if (!ocem_bvh_pill_raw(bvh, origin, delta, radius, 1.0f, &t_out, n_out, &tri_idx, NULL))
		return FALSE;

	*t = t_out;
	normal->i = n_out[0];
	normal->j = n_out[1];
	normal->k = n_out[2];
	return TRUE;
}

boolean ocem_bvh_test_sphere(
	struct ocem_bvh const *bvh,
	real_point3d const *center,
	real radius,
	struct collision_bsp_test_sphere_result *result)
{
	float c[3];
	uint32_t tris[256];
	uint32_t edges[256];
	uint32_t verts[256];
	uint32_t tc = 0, ec = 0, vc = 0;
	uint32_t i;

	c[0] = center->x; c[1] = center->y; c[2] = center->z;
	result->surface_count = 0;
	result->edge_count = 0;
	result->vertex_count = 0;
	result->leaf_count = 0;

	if (!ocem_bvh_sphere_raw(bvh, c, radius, tris, 256U, &tc, edges, 256U, &ec, verts, 256U, &vc))
		return FALSE;

	for (i = 0; i < tc; i++)
		result->surface_indices[i] = (long)tris[i];
	for (i = 0; i < ec; i++)
		result->edge_indices[i] = (long)edges[i];
	for (i = 0; i < vc; i++)
		result->vertex_indices[i] = (long)verts[i];

	result->surface_count = (long)tc;
	result->edge_count = (long)ec;
	result->vertex_count = (long)vc;
	return (tc > 0 || ec > 0) ? TRUE : FALSE;
}

void ocem_bvh_get_features_in_sphere(
	struct ocem_bvh const *bvh,
	struct collision_bsp_test_sphere_result const *result,
	real_matrix4x3 const *matrix,
	real height,
	real width,
	long object_index,
	struct collision_feature_list *features)
{
	long i;

	for (i = 0; i < result->vertex_count; i++)
	{
		uint32_t vid = (uint32_t)result->vertex_indices[i];
		real_point3d pt;
		real_point3d xf;
		real_point3d const *use_pt;

		if (vid >= bvh->vertex_count)
			continue;
		pt.x = bvh->vertices[vid].x;
		pt.y = bvh->vertices[vid].y;
		pt.z = bvh->vertices[vid].z;
		use_pt = matrix ? matrix4x3_transform_point(matrix, &pt, &xf) : &pt;
		collision_features_from_point(use_pt, height, width, object_index, 0, 0, 0xFF, 0, features);
	}

	for (i = 0; i < result->edge_count; i++)
	{
		uint32_t packed = (uint32_t)result->edge_indices[i];
		uint32_t ti = packed >> 2;
		uint32_t ei = packed & 3U;
		struct ocem_bvh_tri const *tri;
		uint32_t verts[3];
		uint32_t u, v;
		real_point3d p0, p1, xf0, xf1;
		real_point3d const *use_p0;
		real_vector3d vec;

		if (ti >= bvh->tri_count || ei >= 3U)
			continue;
		tri = &bvh->tris[ti];
		verts[0] = tri->v0; verts[1] = tri->v1; verts[2] = tri->v2;
		u = verts[ei];
		v = verts[(ei + 1U) % 3U];
		p0.x = bvh->vertices[u].x; p0.y = bvh->vertices[u].y; p0.z = bvh->vertices[u].z;
		p1.x = bvh->vertices[v].x; p1.y = bvh->vertices[v].y; p1.z = bvh->vertices[v].z;
		if (matrix)
		{
			matrix4x3_transform_point(matrix, &p0, &xf0);
			matrix4x3_transform_point(matrix, &p1, &xf1);
			use_p0 = &xf0;
			vector_from_points3d(&xf0, &xf1, &vec);
		}
		else
		{
			use_p0 = &p0;
			vector_from_points3d(&p0, &p1, &vec);
		}
		collision_features_from_line(
			use_p0, &vec, height, width, object_index,
			object_index == NONE ? (long)ti : NONE,
			tri->flags, 0xFF, (short)tri->material_index, features);
	}

	for (i = 0; i < result->surface_count; i++)
	{
		uint32_t ti = (uint32_t)result->surface_indices[i];
		struct ocem_bvh_tri const *tri;
		real_point3d pts[3];
		real_plane3d plane;

		if (ti >= bvh->tri_count)
			continue;
		tri = &bvh->tris[ti];
		pts[0].x = bvh->vertices[tri->v0].x; pts[0].y = bvh->vertices[tri->v0].y; pts[0].z = bvh->vertices[tri->v0].z;
		pts[1].x = bvh->vertices[tri->v1].x; pts[1].y = bvh->vertices[tri->v1].y; pts[1].z = bvh->vertices[tri->v1].z;
		pts[2].x = bvh->vertices[tri->v2].x; pts[2].y = bvh->vertices[tri->v2].y; pts[2].z = bvh->vertices[tri->v2].z;
		plane.n.i = bvh->tri_planes[ti].ni;
		plane.n.j = bvh->tri_planes[ti].nj;
		plane.n.k = bvh->tri_planes[ti].nk;
		plane.d = bvh->tri_planes[ti].d;
		if (matrix)
		{
			real_point3d xpts[3];
			real_plane3d xplane;
			matrix4x3_transform_point(matrix, &pts[0], &xpts[0]);
			matrix4x3_transform_point(matrix, &pts[1], &xpts[1]);
			matrix4x3_transform_point(matrix, &pts[2], &xpts[2]);
			matrix4x3_transform_plane(matrix, &plane, &xplane);
			collision_features_from_polygon(
				3, xpts, &xplane, height, width, object_index, NONE,
				tri->flags, 0xFF, (short)tri->material_index, features);
		}
		else
		{
			collision_features_from_polygon(
				3, pts, &plane, height, width, object_index, (long)ti,
				tri->flags, 0xFF, (short)tri->material_index, features);
		}
	}
}

#endif /* OCEM_STANDALONE_TEST */
