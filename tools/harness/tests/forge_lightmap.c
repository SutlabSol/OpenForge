/*
FORGE_LIGHTMAP.C (test)

Tests Halo 1 sky tag radiosity extraction (indoor/outdoor ambient, retail power
soft-compression, directional multi-light direction/flags/test_distance/diameter),
invalid/malicious tag hardening, and flat SAH BVH2 construction & occlusion.
*/

#include "harness.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "lightmap_core.inc"

static void write_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_f32(uint8_t *p, float f)
{
	uint32_t u;
	memcpy(&u, &f, 4u);
	write_u32(p, u);
}

static void add_tri(
	struct of_bvh_tri *tris,
	int *cnt,
	float ax, float ay, float az,
	float bx, float by, float bz,
	float cx, float cy, float cz)
{
	struct of_bvh_tri *t = &tris[(*cnt)++];
	t->v0[0] = ax; t->v0[1] = ay; t->v0[2] = az; t->v0[3] = 0.0f;
	t->e1[0] = bx - ax; t->e1[1] = by - ay; t->e1[2] = bz - az; t->e1[3] = 0.0f;
	t->e2[0] = cx - ax; t->e2[1] = cy - ay; t->e2[2] = cz - az; t->e2[3] = 0.0f;
}

static void add_quad(
	struct of_bvh_tri *tris,
	int *cnt,
	float ax, float ay, float az,
	float bx, float by, float bz,
	float cx, float cy, float cz,
	float dx, float dy, float dz)
{
	add_tri(tris, cnt, ax, ay, az, bx, by, bz, cx, cy, cz);
	add_tri(tris, cnt, ax, ay, az, cx, cy, cz, dx, dy, dz);
}

struct tri_rec
{
	int i0;
	int i1;
	int i2;
};

struct tri_collect_ctx
{
	struct tri_rec *out;
	int count;
	int cap;
};

static int collect_tri_cb(int i0, int i1, int i2, void *user)
{
	struct tri_collect_ctx *ctx = (struct tri_collect_ctx *)user;
	if (!ctx || ctx->count >= ctx->cap)
		return 0;
	ctx->out[ctx->count].i0 = i0;
	ctx->out[ctx->count].i1 = i1;
	ctx->out[ctx->count].i2 = i2;
	ctx->count++;
	return 1;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("bloodgulch_sky")
	{
		uint8_t sky[0xD0];
		uint8_t light0[0x74];
		struct openforge_sky_radiosity sr;

		memset(sky, 0, sizeof(sky));
		memset(light0, 0, sizeof(light0));

		/* Retail bloodgulch.sky values */
		write_f32(sky + 0x38, 0.23922f);
		write_f32(sky + 0x3C, 0.29412f);
		write_f32(sky + 0x40, 0.37255f);
		write_f32(sky + 0x44, 20.0f);
		write_f32(sky + 0x48, 0.87059f);
		write_f32(sky + 0x4C, 0.84314f);
		write_f32(sky + 0x50, 0.75294f);
		write_f32(sky + 0x54, 0.20f);

		write_u32(light0 + 0x4C, 3u); /* ext + int */
		write_f32(light0 + 0x50, 0.90588f);
		write_f32(light0 + 0x54, 0.89412f);
		write_f32(light0 + 0x58, 0.79608f);
		write_f32(light0 + 0x5C, 1.80f);
		write_f32(light0 + 0x60, 50.0f);
		write_f32(light0 + 0x68, 0.1745329f);
		write_f32(light0 + 0x6C, 0.6981317f);
		write_f32(light0 + 0x70, 0.00349f);

		CHECK(openforge_lightmap_parse_sky_radiosity_raw(sky, sizeof(sky), light0, 1, &sr) == 1,
			"bloodgulch sky should parse cleanly");
		CHECK(fabsf(sr.outdoor_ambient_color[0] - 0.87059f) < 1e-4f, "outdoor red matches");
		CHECK(fabsf(sr.outdoor_ambient_power - 0.20f) < 1e-4f, "outdoor power matches");
		CHECK(sr.indoor_ambient_power > 1.0f && sr.indoor_ambient_power < 1.30f,
			"indoor power=20.0 must be soft-compressed cleanly");
		CHECK(sr.light_count == 1 && sr.lights[0].active, "light0 active");
		CHECK(sr.lights[0].radiosity_flags == 3u, "light0 flags preserved");
		CHECK(sr.lights[0].test_distance >= 250.0f, "test distance clamped above 250wu");
		CHECK(fabsf(sr.primary_dir[2] - sinf(0.6981317f)) < 1e-4f, "primary z matches sin(pitch)");
		CHECK(fabsf(sr.primary_azimuth_deg - 10.0f) < 0.25f, "azimuth ~ 10 deg");
		CHECK(fabsf(sr.primary_elevation_deg - 40.0f) < 0.25f, "elevation ~ 40 deg");
	}
	else CASE("a50_multilight")
	{
		uint8_t sky[0xD0];
		uint8_t lights[2 * 0x74];
		struct openforge_sky_radiosity sr;

		memset(sky, 0, sizeof(sky));
		memset(lights, 0, sizeof(lights));

		write_f32(sky + 0x48, 0.23f);
		write_f32(sky + 0x4C, 0.28f);
		write_f32(sky + 0x50, 0.52f);
		write_f32(sky + 0x54, 0.10f);

		/* Light 0: moon */
		write_u32(lights + 0x4C, 1u);
		write_f32(lights + 0x50, 0.51f);
		write_f32(lights + 0x54, 0.51f);
		write_f32(lights + 0x58, 0.51f);
		write_f32(lights + 0x5C, 0.40f);
		write_f32(lights + 0x60, 50.0f);
		write_f32(lights + 0x68, -2.44346f);
		write_f32(lights + 0x6C, 0.26180f);
		write_f32(lights + 0x70, 0.00698f);

		/* Light 1: wide blue night dome */
		write_u32(lights + 0x74 + 0x4C, 1u);
		write_f32(lights + 0x74 + 0x50, 0.24f);
		write_f32(lights + 0x74 + 0x54, 0.20f);
		write_f32(lights + 0x74 + 0x58, 0.60f);
		write_f32(lights + 0x74 + 0x5C, 0.35f);
		write_f32(lights + 0x74 + 0x60, 50.0f);
		write_f32(lights + 0x74 + 0x68, 0.0f);
		write_f32(lights + 0x74 + 0x6C, 1.5707963f);
		write_f32(lights + 0x74 + 0x70, 0.87266f);

		CHECK(openforge_lightmap_parse_sky_radiosity_raw(sky, sizeof(sky), lights, 2, &sr) == 1,
			"a50 night sky parses");
		CHECK(sr.light_count == 2 && sr.lights[0].active && sr.lights[1].active, "both lights active");
		CHECK(fabsf(sr.lights[1].dir[2] - 1.0f) < 1e-4f, "dome light points straight up");
		CHECK(sr.lights[1].angular_radius > 0.40f && sr.lights[1].angular_radius < 0.50f, "50 deg dome radius");
		CHECK(sr.primary_power > 0.38f, "stronger moon wins primary directional sun");
	}
	else CASE("invalid_sky")
	{
		uint8_t sky[0xD0];
		uint8_t nan_bytes[4] = { 0x00, 0x00, 0xC0, 0x7F };
		struct openforge_sky_radiosity sr;

		CHECK(openforge_lightmap_parse_sky_radiosity_raw(NULL, sizeof(sky), NULL, 0, &sr) == 0,
			"NULL sky rejected");
		CHECK(openforge_lightmap_parse_sky_radiosity_raw(sky, 0x40u, NULL, 0, &sr) == 0,
			"truncated sky rejected");

		memset(sky, 0, sizeof(sky));
		memcpy(sky + 0x38, nan_bytes, 4);
		write_f32(sky + 0x44, -5.0f);
		write_f32(sky + 0x54, 999.0f);
		CHECK(openforge_lightmap_parse_sky_radiosity_raw(sky, sizeof(sky), NULL, 64, &sr) == 1,
			"NaN/negative/huge values sanitized without crash");
		CHECK(sr.indoor_ambient_color[0] == 0.0f && sr.indoor_ambient_power == 0.0f,
			"negative/NaN sanitized to 0");
		CHECK(sr.outdoor_ambient_power <= 3.0f, "outdoor power clamped");
		CHECK(sr.light_count == 0, "NULL lights_bytes produces 0 lights safely");
	}
	else CASE("bvh_occlusion")
	{
		struct of_bvh_tri tris[64];
		struct of_bvh_node *nodes = NULL;
		int tri_count = 0, node_count = 0;
		int i;

		/* Room walls + ceiling + open skylight gap + extra clustered geometry */
		add_quad(tris, &tri_count, -5.0f, -5.0f, 4.0f,  0.0f, -5.0f, 4.0f,  0.0f,  5.0f, 4.0f, -5.0f,  5.0f, 4.0f);
		add_quad(tris, &tri_count,  5.0f, -5.0f, 0.0f,  5.0f,  5.0f, 0.0f,  5.0f,  5.0f, 4.0f,  5.0f, -5.0f, 4.0f);
		for (i = 0; i < 20; i++)
		{
			float x = -4.0f + (float)i * 0.4f;
			add_tri(tris, &tri_count, x, 10.0f, 0.0f, x + 0.2f, 10.0f, 0.0f, x + 0.1f, 10.0f, 1.0f);
		}

		CHECK(of_bvh_build(tris, tri_count, &nodes, &node_count) == 1 && nodes && node_count > 1,
			"BVH built cleanly");

		{
			float orig[3] = { -2.0f, 0.0f, 1.0f };
			float up[3] = { 0.0f, 0.0f, 1.0f };
			float open_orig[3] = { 2.0f, 0.0f, 1.0f };
			float wall_dir[3] = { 1.0f, 0.0f, 0.0f };
			CHECK(of_bvh_occluded(tris, nodes, node_count, orig, up, 0.02f, 50.0f) == 1,
				"ceiling at z=4 occludes ray");
			CHECK(of_bvh_occluded(tris, nodes, node_count, orig, up, 0.02f, 2.0f) == 0,
				"short t_max=2.0 misses z=4 ceiling");
			CHECK(of_bvh_occluded(tris, nodes, node_count, open_orig, up, 0.02f, 50.0f) == 0,
				"open skylight misses ceiling");
			CHECK(of_bvh_occluded(tris, nodes, node_count, open_orig, wall_dir, 0.02f, 50.0f) == 1,
				"east wall at x=5 occludes horizontal ray");
		}
		free(nodes);

		CHECK(of_bvh_build(tris, 0, &nodes, &node_count) == 0 && nodes == NULL && node_count == 0,
			"empty triangle list handled safely");
	}
	else CASE("tri_strip_decode")
	{
		struct tri_rec got[16];
		struct tri_collect_ctx ctx;
		int emitted;
		uint16_t const strip[] = {
			0, 1, 2, 3,          /* 2 valid tris: (0,1,2), (1,3,2) */
			0xFFFFu,             /* restart sentinel: skips (2,3,FFFF), (3,FFFF,4), (FFFF,4,5) */
			4, 5, 6,             /* valid tri at k=7 (odd): (4,6,5) */
			6, 7,                /* (5,6,6) deg, (6,6,7) deg -> skipped */
			99, 8                /* index 99 >= vcount (16) -> skipped */
		};
		uint16_t const list[] = {
			0, 1, 2,             /* valid */
			3, 3, 4,             /* degenerate */
			5, 16, 6,            /* out of bounds (>= 16) */
			7, 8, 9,             /* valid */
			10, 0xFFFFu, 11      /* sentinel -> skipped */
		};

		ctx.out = got;
		ctx.count = 0;
		ctx.cap = 16;
		emitted = of_decode_tri_indices(
			strip, (int)(sizeof(strip) / sizeof(strip[0])), 1, 16, 16, collect_tri_cb, &ctx);
		CHECK(emitted == 3 && ctx.count == 3, "strip emits exactly 3 valid non-degenerate tris");
		CHECK(got[0].i0 == 0 && got[0].i1 == 1 && got[0].i2 == 2, "even k=0 preserves winding");
		CHECK(got[1].i0 == 1 && got[1].i1 == 3 && got[1].i2 == 2, "odd k=1 flips winding");
		CHECK(got[2].i0 == 4 && got[2].i1 == 6 && got[2].i2 == 5, "odd k=7 post-restart preserves flipped winding");

		/* Check max_tris clamp on strip */
		ctx.count = 0;
		emitted = of_decode_tri_indices(
			strip, (int)(sizeof(strip) / sizeof(strip[0])), 1, 16, 2, collect_tri_cb, &ctx);
		CHECK(emitted == 2 && ctx.count == 2, "max_tris=2 caps emitted strip tris");

		/* Check triangle list mode */
		ctx.count = 0;
		emitted = of_decode_tri_indices(
			list, (int)(sizeof(list) / sizeof(list[0])), 0, 16, 16, collect_tri_cb, &ctx);
		CHECK(emitted == 2 && ctx.count == 2, "list emits 2 valid tris");
		CHECK(got[0].i0 == 0 && got[0].i1 == 1 && got[0].i2 == 2, "list tri 0 matches");
		CHECK(got[1].i0 == 7 && got[1].i1 == 8 && got[1].i2 == 9, "list tri 1 matches");

		/* Invalid inputs return 0 cleanly */
		CHECK(of_decode_tri_indices(NULL, 6, 1, 16, 16, collect_tri_cb, &ctx) == 0, "NULL indices returns 0");
		CHECK(of_decode_tri_indices(list, 0, 0, 16, 16, collect_tri_cb, &ctx) == 0, "zero index_count returns 0");
	}
	else CASE("bvh_tri_albedo_emissive")
	{
		struct of_bvh_tri tris[16];
		struct of_bvh_node *nodes = NULL;
		int tri_count = 0, node_count = 0;
		int i, found_albedo = 0, found_emissive = 0;

		/* Populate triangles with alternating reflective albedo and negative-RGB emissive payloads */
		for (i = 0; i < 12; i++)
		{
			float x = (float)(11 - i) * 3.0f;
			int idx = tri_count;
			add_tri(tris, &tri_count, x, 0.0f, 0.0f, x + 1.0f, 0.0f, 0.0f, x + 0.5f, 1.0f, 0.5f);
			if (i & 1)
			{
				tris[idx].v0[3] = -1.5f;
				tris[idx].e1[3] = -0.75f;
				tris[idx].e2[3] = -0.25f;
			}
			else
			{
				tris[idx].v0[3] = 0.85f;
				tris[idx].e1[3] = 0.25f;
				tris[idx].e2[3] = 0.20f;
			}
		}

		CHECK(of_bvh_build(tris, tri_count, &nodes, &node_count) == 1 && nodes && node_count > 1,
			"BVH built cleanly with payload triangles");
		for (i = 0; i < tri_count; i++)
		{
			if (fabsf(tris[i].v0[3] + 1.5f) < 1e-5f && fabsf(tris[i].e1[3] + 0.75f) < 1e-5f && fabsf(tris[i].e2[3] + 0.25f) < 1e-5f)
				found_emissive++;
			if (fabsf(tris[i].v0[3] - 0.85f) < 1e-5f && fabsf(tris[i].e1[3] - 0.25f) < 1e-5f && fabsf(tris[i].e2[3] - 0.20f) < 1e-5f)
				found_albedo++;
		}
		CHECK(found_emissive == 6 && found_albedo == 6,
			"of_bvh_build must preserve per-triangle .w albedo and negative-RGB emissive payloads across reordering");
		free(nodes);
	}
	else
	{
		return 2;
	}
	return 0;
}
