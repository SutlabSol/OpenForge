/*
 * OPENFORGE_LIGHTMAP_CORE.C
 *
 * Pure C89 sky-radiosity tag parser and binned-SAH flat BVH2 builder/raytracer.
 */

#include "openforge_lightmap_core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OF_LM_PI 3.14159265358979323846f
#define OF_BVH_LEAF_MAX 4
#define OF_BVH_MAX_DEPTH 44
#define OF_BVH_SAH_BINS 8

static uint32_t lm_core_r32(uint8_t const *p)
{
	return (uint32_t)p[0]
		| ((uint32_t)p[1] << 8)
		| ((uint32_t)p[2] << 16)
		| ((uint32_t)p[3] << 24);
}

static float lm_core_rf32(uint8_t const *p)
{
	uint32_t u = lm_core_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static float lm_core_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static float lm_core_sanitize_nonneg(float v, float fallback)
{
	if (!(v >= 0.0f && v < 1.0e6f))
		return fallback;
	return v;
}

static float lm_core_sanitize_signed(float v, float fallback)
{
	if (!(v > -1.0e6f && v < 1.0e6f))
		return fallback;
	return v;
}

int openforge_lightmap_parse_sky_radiosity_raw(
	uint8_t const *sky_bytes,
	size_t sky_size,
	uint8_t const *lights_bytes,
	int light_count,
	struct openforge_sky_radiosity *out)
{
	float raw_in_power;
	float raw_out_power;
	float best_ext_score = -1.0f;
	float best_any_score = -1.0f;
	int best_ext_idx = -1;
	int best_any_idx = -1;
	int max_lights;
	int i;

	if (!sky_bytes || sky_size < 0xD0u || !out)
		return 0;

	memset(out, 0, sizeof(*out));

	for (i = 0; i < 3; i++)
	{
		float ic = lm_core_sanitize_nonneg(lm_core_rf32(sky_bytes + 0x38u + (size_t)i * 4u), 0.0f);
		float oc = lm_core_sanitize_nonneg(lm_core_rf32(sky_bytes + 0x48u + (size_t)i * 4u), 0.0f);
		out->indoor_ambient_color[i] = lm_core_clampf(ic, 0.0f, 4.0f);
		out->outdoor_ambient_color[i] = lm_core_clampf(oc, 0.0f, 4.0f);
	}

	raw_in_power = lm_core_sanitize_nonneg(lm_core_rf32(sky_bytes + 0x44u), 0.0f);
	raw_out_power = lm_core_sanitize_nonneg(lm_core_rf32(sky_bytes + 0x54u), 0.0f);

	/* Retail bloodgulch.sky & beavercreek.sky author indoor_ambient_power = 20.0;
	   preserve values <= 1.0 verbatim and monotonically soft-compress > 1.0 so
	   indoor clusters stay bright without washing out to solid white. */
	if (raw_in_power <= 1.0f)
		out->indoor_ambient_power = raw_in_power;
	else
		out->indoor_ambient_power = 1.0f + 0.25f * (raw_in_power - 1.0f) / (1.0f + (raw_in_power - 1.0f));

	out->outdoor_ambient_power = lm_core_clampf(raw_out_power, 0.0f, 3.0f);

	max_lights = light_count;
	if (max_lights < 0)
		max_lights = 0;
	if (max_lights > OPENFORGE_MAX_SKY_LIGHTS)
		max_lights = OPENFORGE_MAX_SKY_LIGHTS;

	if (lights_bytes && max_lights > 0)
	{
		for (i = 0; i < max_lights; i++)
		{
			uint8_t const *ld = lights_bytes + (size_t)i * 0x74u;
			struct openforge_sky_light_desc *dst = &out->lights[out->light_count];
			uint32_t flags = lm_core_r32(ld + 0x4Cu) & 3u;
			float cr = lm_core_clampf(lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x50u), 0.0f), 0.0f, 4.0f);
			float cg = lm_core_clampf(lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x54u), 0.0f), 0.0f, 4.0f);
			float cb = lm_core_clampf(lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x58u), 0.0f), 0.0f, 4.0f);
			float power = lm_core_clampf(lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x5Cu), 0.0f), 0.0f, 8.0f);
			float raw_dist = lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x60u), 400.0f);
			float yaw = lm_core_sanitize_signed(lm_core_rf32(ld + 0x68u), 0.0f);
			float pitch = lm_core_sanitize_signed(lm_core_rf32(ld + 0x6Cu), 0.785398f);
			float diam = lm_core_sanitize_nonneg(lm_core_rf32(ld + 0x70u), 0.00349f);
			float cp = cosf(pitch);
			float dx = cosf(yaw) * cp;
			float dy = sinf(yaw) * cp;
			float dz = sinf(pitch);
			float dlen = sqrtf(dx * dx + dy * dy + dz * dz);
			float lum;
			float score;

			if (dlen > 0.0001f)
			{
				dx /= dlen;
				dy /= dlen;
				dz /= dlen;
			}
			else
			{
				dx = 0.0f;
				dy = 0.0f;
				dz = 1.0f;
			}

			dst->radiosity_flags = flags;
			dst->dir[0] = dx;
			dst->dir[1] = dy;
			dst->dir[2] = dz;
			dst->color[0] = cr;
			dst->color[1] = cg;
			dst->color[2] = cb;
			dst->power = power;
			dst->test_distance = (raw_dist >= 5.0f && raw_dist <= 2000.0f)
				? (raw_dist < 250.0f ? 250.0f : raw_dist)
				: 400.0f;
			dst->angular_radius = lm_core_clampf(diam * 0.5f, 0.0017f, 0.785f);
			dst->active = (flags != 0u && power > 0.0005f && (cr + cg + cb) > 0.0005f) ? 1 : 0;

			lum = 0.299f * cr + 0.587f * cg + 0.114f * cb;
			score = power * lum;
			if (dst->active)
			{
				if ((flags & OPENFORGE_SKY_LIGHT_AFFECTS_EXTERIORS) && dz > 0.0f && score > best_ext_score)
				{
					best_ext_score = score;
					best_ext_idx = out->light_count;
				}
				if (score > best_any_score)
				{
					best_any_score = score;
					best_any_idx = out->light_count;
				}
			}
			out->light_count++;
		}
	}

	{
		int pick = (best_ext_idx >= 0) ? best_ext_idx : best_any_idx;
		if (pick >= 0)
		{
			struct openforge_sky_light_desc const *pl = &out->lights[pick];
			float az = atan2f(pl->dir[1], pl->dir[0]) * (180.0f / OF_LM_PI);
			float el = asinf(lm_core_clampf(pl->dir[2], -1.0f, 1.0f)) * (180.0f / OF_LM_PI);
			while (az < 0.0f) az += 360.0f;
			while (az >= 360.0f) az -= 360.0f;
			out->primary_dir[0] = pl->dir[0];
			out->primary_dir[1] = pl->dir[1];
			out->primary_dir[2] = pl->dir[2];
			out->primary_color[0] = pl->color[0];
			out->primary_color[1] = pl->color[1];
			out->primary_color[2] = pl->color[2];
			out->primary_power = pl->power;
			out->primary_azimuth_deg = az;
			out->primary_elevation_deg = lm_core_clampf(el, 5.0f, 89.0f);
		}
		else
		{
			out->primary_dir[0] = 0.0f;
			out->primary_dir[1] = 0.0f;
			out->primary_dir[2] = 1.0f;
			out->primary_color[0] = out->outdoor_ambient_color[0];
			out->primary_color[1] = out->outdoor_ambient_color[1];
			out->primary_color[2] = out->outdoor_ambient_color[2];
			out->primary_power = 0.0f;
			out->primary_azimuth_deg = 45.0f;
			out->primary_elevation_deg = 45.0f;
		}
	}

	out->valid = 1;
	return 1;
}

/* ---------- Flat BVH2 builder & traversal */

struct bvh_build_ctx
{
	struct of_bvh_tri *tris;
	struct of_bvh_node *nodes;
	int node_count;
	int node_cap;
};

static void bvh_tri_bounds(
	struct of_bvh_tri const *t,
	float bmin[3],
	float bmax[3],
	float cent[3])
{
	int a;
	for (a = 0; a < 3; a++)
	{
		float p0 = t->v0[a];
		float p1 = p0 + t->e1[a];
		float p2 = p0 + t->e2[a];
		float lo = p0 < p1 ? p0 : p1;
		float hi = p0 > p1 ? p0 : p1;
		if (p2 < lo) lo = p2;
		if (p2 > hi) hi = p2;
		bmin[a] = lo;
		bmax[a] = hi;
		cent[a] = (p0 + p1 + p2) * (1.0f / 3.0f);
	}
}

static float bvh_box_area(float const bmin[3], float const bmax[3])
{
	float dx = bmax[0] - bmin[0];
	float dy = bmax[1] - bmin[1];
	float dz = bmax[2] - bmin[2];
	if (dx < 0.0f) dx = 0.0f;
	if (dy < 0.0f) dy = 0.0f;
	if (dz < 0.0f) dz = 0.0f;
	return 2.0f * (dx * dy + dy * dz + dz * dx);
}

static void bvh_expand_box(float bmin[3], float bmax[3], float const cmin[3], float const cmax[3])
{
	int a;
	for (a = 0; a < 3; a++)
	{
		if (cmin[a] < bmin[a]) bmin[a] = cmin[a];
		if (cmax[a] > bmax[a]) bmax[a] = cmax[a];
	}
}

static void bvh_subdivide(struct bvh_build_ctx *ctx, int node_idx, int first, int count, int depth)
{
	struct of_bvh_node *node = &ctx->nodes[node_idx];
	float bmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
	float bmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
	float cmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
	float cmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
	int i, a;
	int best_axis = 0;
	float best_split = 0.0f;
	float ext;

	for (i = 0; i < count; i++)
	{
		float tbmin[3], tbmax[3], tc[3];
		bvh_tri_bounds(&ctx->tris[first + i], tbmin, tbmax, tc);
		bvh_expand_box(bmin, bmax, tbmin, tbmax);
		for (a = 0; a < 3; a++)
		{
			if (tc[a] < cmin[a]) cmin[a] = tc[a];
			if (tc[a] > cmax[a]) cmax[a] = tc[a];
		}
	}

	node->bmin[0] = bmin[0];
	node->bmin[1] = bmin[1];
	node->bmin[2] = bmin[2];
	node->bmax[0] = bmax[0];
	node->bmax[1] = bmax[1];
	node->bmax[2] = bmax[2];

	if (count <= OF_BVH_LEAF_MAX || depth >= OF_BVH_MAX_DEPTH || ctx->node_count + 2 > ctx->node_cap)
	{
		node->left_or_first = first;
		node->count = count;
		return;
	}

	{
		float e0 = cmax[0] - cmin[0];
		float e1 = cmax[1] - cmin[1];
		float e2 = cmax[2] - cmin[2];
		ext = e0;
		best_axis = 0;
		if (e1 > ext) { ext = e1; best_axis = 1; }
		if (e2 > ext) { ext = e2; best_axis = 2; }
	}

	if (ext < 1.0e-5f)
	{
		node->left_or_first = first;
		node->count = count;
		return;
	}

	if (count > 16)
	{
		float best_cost = 1.0e30f;
		int any_sah = 0;
		for (a = 0; a < 3; a++)
		{
			float aext = cmax[a] - cmin[a];
			float b_min[OF_BVH_SAH_BINS][3];
			float b_max[OF_BVH_SAH_BINS][3];
			int b_cnt[OF_BVH_SAH_BINS];
			float left_area[OF_BVH_SAH_BINS - 1];
			int left_cnt[OF_BVH_SAH_BINS - 1];
			float inv_ext;
			int b;
			if (aext < 1.0e-5f)
				continue;
			inv_ext = (float)OF_BVH_SAH_BINS / aext;
			for (b = 0; b < OF_BVH_SAH_BINS; b++)
			{
				b_min[b][0] = b_min[b][1] = b_min[b][2] = 1.0e30f;
				b_max[b][0] = b_max[b][1] = b_max[b][2] = -1.0e30f;
				b_cnt[b] = 0;
			}
			for (i = 0; i < count; i++)
			{
				float tbmin[3], tbmax[3], tc[3];
				int bi;
				bvh_tri_bounds(&ctx->tris[first + i], tbmin, tbmax, tc);
				bi = (int)((tc[a] - cmin[a]) * inv_ext);
				if (bi < 0) bi = 0;
				if (bi >= OF_BVH_SAH_BINS) bi = OF_BVH_SAH_BINS - 1;
				bvh_expand_box(b_min[bi], b_max[bi], tbmin, tbmax);
				b_cnt[bi]++;
			}
			{
				float lmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
				float lmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
				float rmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
				float rmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
				int lsum = 0, rsum = 0;
				for (b = 0; b < OF_BVH_SAH_BINS - 1; b++)
				{
					if (b_cnt[b] > 0)
					{
						bvh_expand_box(lmin, lmax, b_min[b], b_max[b]);
						lsum += b_cnt[b];
					}
					left_cnt[b] = lsum;
					left_area[b] = (lsum > 0) ? bvh_box_area(lmin, lmax) : 0.0f;
				}
				for (b = OF_BVH_SAH_BINS - 1; b >= 1; b--)
				{
					float rarea;
					float cost;
					if (b_cnt[b] > 0)
					{
						bvh_expand_box(rmin, rmax, b_min[b], b_max[b]);
						rsum += b_cnt[b];
					}
					if (left_cnt[b - 1] <= 0 || rsum <= 0)
						continue;
					rarea = bvh_box_area(rmin, rmax);
					cost = (float)left_cnt[b - 1] * left_area[b - 1] + (float)rsum * rarea;
					if (cost < best_cost)
					{
						best_cost = cost;
						best_axis = a;
						best_split = cmin[a] + ((float)b / (float)OF_BVH_SAH_BINS) * aext;
						any_sah = 1;
					}
				}
			}
		}
		if (!any_sah)
			best_split = 0.5f * (cmin[best_axis] + cmax[best_axis]);
	}
	else
	{
		best_split = 0.5f * (cmin[best_axis] + cmax[best_axis]);
	}

	{
		int left = first;
		int right = first + count - 1;
		int split_idx;
		int left_cnt, right_cnt;
		int lc, rc;

		while (left <= right)
		{
			float cent = ctx->tris[left].v0[best_axis]
				+ (ctx->tris[left].e1[best_axis] + ctx->tris[left].e2[best_axis]) * (1.0f / 3.0f);
			if (cent < best_split)
			{
				left++;
			}
			else
			{
				struct of_bvh_tri tmp = ctx->tris[left];
				ctx->tris[left] = ctx->tris[right];
				ctx->tris[right] = tmp;
				right--;
			}
		}

		split_idx = left - first;
		if (split_idx <= 0 || split_idx >= count)
			split_idx = count / 2;

		left_cnt = split_idx;
		right_cnt = count - split_idx;
		lc = ctx->node_count;
		rc = lc + 1;
		ctx->node_count += 2;
		node->left_or_first = lc;
		node->count = 0;

		bvh_subdivide(ctx, lc, first, left_cnt, depth + 1);
		bvh_subdivide(ctx, rc, first + left_cnt, right_cnt, depth + 1);
	}
}

int of_bvh_build(
	struct of_bvh_tri *tris,
	int tri_count,
	struct of_bvh_node **out_nodes,
	int *out_node_count)
{
	struct bvh_build_ctx ctx;
	int cap;

	if (!out_nodes || !out_node_count)
		return 0;
	*out_nodes = NULL;
	*out_node_count = 0;

	if (!tris || tri_count <= 0)
		return 0;

	cap = tri_count * 2 + 1;
	ctx.tris = tris;
	ctx.nodes = (struct of_bvh_node *)calloc((size_t)cap, sizeof(struct of_bvh_node));
	if (!ctx.nodes)
		return 0;

	ctx.node_count = 1;
	ctx.node_cap = cap;

	bvh_subdivide(&ctx, 0, 0, tri_count, 0);
	*out_nodes = ctx.nodes;
	*out_node_count = ctx.node_count;
	return 1;
}

static float bvh_ray_box_tnear(
	float const bmin[3],
	float const bmax[3],
	float const orig[3],
	float const inv_dir[3],
	float t_max)
{
	float tx1 = (bmin[0] - orig[0]) * inv_dir[0];
	float tx2 = (bmax[0] - orig[0]) * inv_dir[0];
	float tmin = tx1 < tx2 ? tx1 : tx2;
	float tmax = tx1 > tx2 ? tx1 : tx2;

	float ty1 = (bmin[1] - orig[1]) * inv_dir[1];
	float ty2 = (bmax[1] - orig[1]) * inv_dir[1];
	float tyn = ty1 < ty2 ? ty1 : ty2;
	float tyx = ty1 > ty2 ? ty1 : ty2;

	float tz1 = (bmin[2] - orig[2]) * inv_dir[2];
	float tz2 = (bmax[2] - orig[2]) * inv_dir[2];
	float tzn = tz1 < tz2 ? tz1 : tz2;
	float tzx = tz1 > tz2 ? tz1 : tz2;

	if (tyn > tmin) tmin = tyn;
	if (tyx < tmax) tmax = tyx;
	if (tzn > tmin) tmin = tzn;
	if (tzx < tmax) tmax = tzx;

	if (tmax >= (tmin > 0.0f ? tmin : 0.0f) && tmin <= t_max && tmax >= 0.0f)
		return tmin > 0.0f ? tmin : 0.0f;
	return 1.0e30f;
}

static int bvh_ray_tri_hit(
	struct of_bvh_tri const *tr,
	float const orig[3],
	float const dir[3],
	float t_min,
	float t_max)
{
	float px = dir[1] * tr->e2[2] - dir[2] * tr->e2[1];
	float py = dir[2] * tr->e2[0] - dir[0] * tr->e2[2];
	float pz = dir[0] * tr->e2[1] - dir[1] * tr->e2[0];
	float det = tr->e1[0] * px + tr->e1[1] * py + tr->e1[2] * pz;
	float inv_det, u, v, t;
	float tx, ty, tz, qx, qy, qz;

	if (det > -1.0e-7f && det < 1.0e-7f)
		return 0;
	inv_det = 1.0f / det;
	tx = orig[0] - tr->v0[0];
	ty = orig[1] - tr->v0[1];
	tz = orig[2] - tr->v0[2];
	u = (tx * px + ty * py + tz * pz) * inv_det;
	if (u < 0.0f || u > 1.0f)
		return 0;
	qx = ty * tr->e1[2] - tz * tr->e1[1];
	qy = tz * tr->e1[0] - tx * tr->e1[2];
	qz = tx * tr->e1[1] - ty * tr->e1[0];
	v = (dir[0] * qx + dir[1] * qy + dir[2] * qz) * inv_det;
	if (v < 0.0f || u + v > 1.0f)
		return 0;
	t = (tr->e2[0] * qx + tr->e2[1] * qy + tr->e2[2] * qz) * inv_det;
	return (t >= t_min && t <= t_max) ? 1 : 0;
}

int of_bvh_occluded(
	struct of_bvh_tri const *tris,
	struct of_bvh_node const *nodes,
	int node_count,
	float const orig[3],
	float const dir[3],
	float t_min,
	float t_max)
{
	float inv_dir[3];
	int stack[64];
	int sp = 0;
	int a;

	if (!tris || !nodes || node_count <= 0 || !orig || !dir)
		return 0;
	if (bvh_ray_box_tnear(nodes[0].bmin, nodes[0].bmax, orig,
		(inv_dir[0] = (fabsf(dir[0]) > 1.0e-7f ? 1.0f / dir[0] : (dir[0] < 0.0f ? -1.0e7f : 1.0e7f)),
		 inv_dir[1] = (fabsf(dir[1]) > 1.0e-7f ? 1.0f / dir[1] : (dir[1] < 0.0f ? -1.0e7f : 1.0e7f)),
		 inv_dir[2] = (fabsf(dir[2]) > 1.0e-7f ? 1.0f / dir[2] : (dir[2] < 0.0f ? -1.0e7f : 1.0e7f)),
		 inv_dir),
		t_max) >= 1.0e29f)
	{
		return 0;
	}
	(void)a;
	stack[sp++] = 0;

	while (sp > 0)
	{
		int ni = stack[--sp];
		struct of_bvh_node const *nd;
		if (ni < 0 || ni >= node_count)
			continue;
		nd = &nodes[ni];
		if (nd->count > 0)
		{
			int k;
			for (k = 0; k < nd->count; k++)
			{
				if (bvh_ray_tri_hit(&tris[nd->left_or_first + k], orig, dir, t_min, t_max))
					return 1;
			}
		}
		else
		{
			int c0 = nd->left_or_first;
			int c1 = c0 + 1;
			float d0 = (c0 >= 0 && c0 < node_count)
				? bvh_ray_box_tnear(nodes[c0].bmin, nodes[c0].bmax, orig, inv_dir, t_max)
				: 1.0e30f;
			float d1 = (c1 >= 0 && c1 < node_count)
				? bvh_ray_box_tnear(nodes[c1].bmin, nodes[c1].bmax, orig, inv_dir, t_max)
				: 1.0e30f;
			if (d0 < 1.0e29f && d1 < 1.0e29f)
			{
				if (sp + 2 <= 64)
				{
					/* Push farther child first so nearer child pops first */
					if (d0 < d1) { stack[sp++] = c1; stack[sp++] = c0; }
					else         { stack[sp++] = c0; stack[sp++] = c1; }
				}
			}
			else if (d0 < 1.0e29f)
			{
				if (sp < 64) stack[sp++] = c0;
			}
			else if (d1 < 1.0e29f)
			{
				if (sp < 64) stack[sp++] = c1;
			}
		}
	}
	return 0;
}

int of_decode_tri_indices(
	uint16_t const *indices,
	int index_count,
	int is_strip,
	int vertex_count,
	int max_tris,
	of_tri_emit_fn emit_fn,
	void *user)
{
	int k;
	int emitted = 0;

	if (!indices || !emit_fn || index_count <= 0 || vertex_count <= 0 || max_tris <= 0)
		return 0;

	if (!is_strip)
	{
		for (k = 0; k + 2 < index_count && emitted < max_tris; k += 3)
		{
			uint16_t i0 = indices[k + 0];
			uint16_t i1 = indices[k + 1];
			uint16_t i2 = indices[k + 2];
			if (i0 == 0xFFFFu || i1 == 0xFFFFu || i2 == 0xFFFFu)
				continue;
			if ((int)i0 >= vertex_count || (int)i1 >= vertex_count || (int)i2 >= vertex_count)
				continue;
			if (i0 == i1 || i1 == i2 || i2 == i0)
				continue;
			if (!emit_fn((int)i0, (int)i1, (int)i2, user))
				break;
			emitted++;
		}
		return emitted;
	}

	for (k = 0; k + 2 < index_count && emitted < max_tris; k++)
	{
		uint16_t a = indices[k + 0];
		uint16_t b = indices[k + 1];
		uint16_t c = indices[k + 2];
		uint16_t i0, i1, i2;
		if (a == 0xFFFFu || b == 0xFFFFu || c == 0xFFFFu)
			continue;
		if ((int)a >= vertex_count || (int)b >= vertex_count || (int)c >= vertex_count)
			continue;
		if (a == b || b == c || c == a)
			continue;
		i0 = a;
		if (k & 1)
		{
			i1 = c;
			i2 = b;
		}
		else
		{
			i1 = b;
			i2 = c;
		}
		if (!emit_fn((int)i0, (int)i1, (int)i2, user))
			break;
		emitted++;
	}
	return emitted;
}
