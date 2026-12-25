/*
 * OPENFORGE_LIGHTMAP.C
 *
 * Real-time lightmap color grading, DXT1 block codec, UV-space lightmap
 * rasterizer with collision_test_vector() shadow casting, and CE v609
 * lightmap baker for OpenForge.
 */

#include "cseries.h"
#include "errors.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "bitmaps/bitmap_group.h"
#include "physics/collisions.h"
#include "objects/objects.h"
#include "objects/object_types.h"
#include "objects/object_definitions.h"
#include "models/model_definitions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "shaders/shaders.h"
#include "shaders/shader_definitions.h"
#include "render/render.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "openforge_engine.h"
#include "openforge_cache_builder.h"
#include "openforge_lightmap.h"
#include "openforge_lightmap_gpu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

extern uint32_t openforge_cb_active_tag_base(void);
extern int openforge_cb_active_is_mcc(void);
#define OF_CE_TAG_BASE openforge_cb_active_tag_base()
#define OF_LM_MAX_PAGES 512

/* From port/linux/src/xgpu.h */
extern void xgpu_texture_cache_invalidate_address(void const *address);
extern short global_structure_bsp_index;

/* From openforge_cache_builder.c (registered media section for CE internal bitmaps) */
extern int openforge_cb_queue_raw_media(
	uint32_t field_foff,
	uint8_t const *bytes,
	uint32_t byte_count,
	uint32_t alignment);
extern short custom_edition_part_palette(
	struct vertex_buffer const *vertex_buffer,
	byte const **nodes);

/* Model & shader sub-structures matching source/models/models.c */
enum
{
	OF_LM_PART_STRIPPED_BIT = 0,
	OF_LM_SHADER_TYPE_MODEL = 4,
	OF_LM_SHADER_MODEL_ALPHA_DECAL_BIT = 3,
	OF_LM_MAX_OBJ_TRIS = 6000,
	OF_LM_MAX_TOTAL_DYN_TRIS = 120000
};

struct of_lm_model_shader_ref
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

struct of_lm_model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct of_lm_model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

struct of_lm_shader_model_def
{
	struct shader shader;
	word flags;
	short type;
	byte reserved_before_translucency[0xC];
	real translucency;
};

typedef char of_lm_verify_shader_ref_sz[sizeof(struct of_lm_model_shader_ref) == 0x20 ? 1 : -1];
typedef char of_lm_verify_part_sz[sizeof(struct of_lm_model_geometry_part) == 0x68 ? 1 : -1];

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

struct of_lm_page_cache
{
	int valid;
	int width;
	int height;
	int format;
	int mip_count;
	uint8_t *orig_rgba; /* width * height * 4 */
	uint8_t *rebake_rgba; /* width * height * 4 (when rebake ran) */
	int has_rebake;
	int has_bounds;
	float bmin[3];
	float bmax[3];
};

struct of_lm_mat_orig_normals
{
	int32_t li;
	int32_t mi;
	int32_t lvc;
	uint8_t *uncomp_nrm; /* 12 * lvc bytes */
	uint32_t *comp_nrm;  /* lvc uint32_t */
};

static struct
{
	int initialized;
	long bsp_tag_index;
	long bitm_tag_index;
	char bitm_tag_path[256];
	int page_count;
	struct of_lm_page_cache pages[OF_LM_MAX_PAGES];
	int preview_before;
	int rebake_was_midnight;
	int has_orig_normals;
	long orig_normals_bsp;
	uint8_t orig_default_lighting[256];
	size_t orig_default_lighting_sz;
	int orig_mat_count;
	struct of_lm_mat_orig_normals *orig_mats;
	uint8_t *surf_indoor;
	long surf_indoor_count;
	long surf_indoor_bsp;
} s_lm_cache;

static int s_lm_last_used_gpu = 0;
static double s_lm_last_bake_ms = 0.0;

static struct
{
	int active;
	int silent;
	int cur_lmi;
	int total_lmi;
	int use_gpu;
	double start_ms;
	uint8_t page_done[OF_LM_MAX_PAGES];
	uint8_t page_updated[OF_LM_MAX_PAGES];
	int use_dirty_sphere;
	float dirty_center[3];
	float dirty_radius;
	struct openforge_lightmap_rebake_opts opts;
	struct openforge_bake_light compact_lights[OPENFORGE_MAX_BAKE_LIGHTS];
	int compact_light_count;
	struct openforge_lightmap_grade grade;
} s_async_rebake;

static void lm_free_orig_normals(void)
{
	int i;
	if (s_lm_cache.orig_mats)
	{
		for (i = 0; i < s_lm_cache.orig_mat_count; i++)
		{
			free(s_lm_cache.orig_mats[i].uncomp_nrm);
			free(s_lm_cache.orig_mats[i].comp_nrm);
		}
		free(s_lm_cache.orig_mats);
	}
	s_lm_cache.orig_mats = NULL;
	s_lm_cache.orig_mat_count = 0;
	s_lm_cache.has_orig_normals = 0;
	s_lm_cache.orig_normals_bsp = NONE;
}

/* ---------- little-endian helpers */

static uint16_t lm_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t lm_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t lm_rs32(void const *p)
{
	return (int32_t)lm_r32(p);
}

static float lm_rf32(void const *p)
{
	uint32_t u = lm_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void lm_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void lm_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void lm_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, 4u);
	lm_w32(p, u);
}

static float lm_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static uint8_t lm_f2u8(float v)
{
	int iv = (int)(lm_clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
	return (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
}

/* ---------- defaults & cache lifecycle */

void openforge_lightmap_grade_defaults(struct openforge_lightmap_grade *g)
{
	if (!g)
		return;
	memset(g, 0, sizeof(*g));
	g->enabled = 0;
	g->tint[0] = 1.0f;
	g->tint[1] = 1.0f;
	g->tint[2] = 1.0f;
	g->exposure = 1.0f;
	g->gamma = 1.0f;
	g->contrast = 1.0f;
	g->saturation = 1.0f;
	g->shadow_lift = 0.0f;
	g->target_page = -1;
}

void openforge_lightmap_rebake_defaults(struct openforge_lightmap_rebake_opts *r)
{
	if (!r)
		return;
	memset(r, 0, sizeof(*r));
	r->active = 0;
	r->blend = 0.85f;
	r->sky_top[0] = 0.25f;
	r->sky_top[1] = 0.35f;
	r->sky_top[2] = 0.58f;
	r->sky_ground[0] = 0.14f;
	r->sky_ground[1] = 0.13f;
	r->sky_ground[2] = 0.12f;
	r->sun_dir[0] = 0.48f;
	r->sun_dir[1] = 0.48f;
	r->sun_dir[2] = 0.73f;
	r->sun_color[0] = 1.0f;
	r->sun_color[1] = 0.92f;
	r->sun_color[2] = 0.82f;
	r->sun_intensity = 0.90f;
	r->bounce_strength = 0.22f;
	r->use_collision_rays = 1;
	r->quality_preset = 1;
	r->sky_ao_strength = 0.65f;
	r->keep_interior_lamps = 0.85f;
	r->uv_dilation_px = 5;
	r->denoise_passes = 1;
	r->use_sky_radiosity = 0;
	r->force_cpu = 0;
	r->midnight_zero_sun = 0;
	memset(&r->sky_rad, 0, sizeof(r->sky_rad));
}

int openforge_lightmap_extract_sky_radiosity_live(long sky_tag_index, struct openforge_sky_radiosity *out)
{
	struct sky *sk;
	struct tag_block const *lights_blk;
	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (sky_tag_index == NONE)
		return 0;
	sk = sky_definition_get(sky_tag_index);
	if (!sk)
		return 0;
	lights_blk = (struct tag_block const *)((uint8_t const *)sk + 0xC4u);
	return openforge_lightmap_parse_sky_radiosity_raw(
		(uint8_t const *)sk,
		0xD0u,
		(uint8_t const *)lights_blk->address,
		(int)lights_blk->count,
		out);
}

void openforge_lightmap_apply_sky_radiosity_to_opts(
	struct openforge_sky_radiosity const *sr,
	struct openforge_lightmap_rebake_opts *opts)
{
	if (!sr || !sr->valid || !opts)
		return;
	opts->use_sky_radiosity = 1;
	opts->sky_rad = *sr;
	opts->sun_dir[0] = sr->primary_dir[0];
	opts->sun_dir[1] = sr->primary_dir[1];
	opts->sun_dir[2] = sr->primary_dir[2];
	opts->sun_color[0] = sr->primary_color[0];
	opts->sun_color[1] = sr->primary_color[1];
	opts->sun_color[2] = sr->primary_color[2];
	opts->sun_intensity = sr->primary_power > 0.001f ? sr->primary_power : 0.0f;
	if (sr->outdoor_ambient_power > 0.001f)
	{
		opts->sky_top[0] = lm_clampf(sr->outdoor_ambient_color[0] * sr->outdoor_ambient_power * 1.15f, 0.0f, 1.5f);
		opts->sky_top[1] = lm_clampf(sr->outdoor_ambient_color[1] * sr->outdoor_ambient_power * 1.15f, 0.0f, 1.5f);
		opts->sky_top[2] = lm_clampf(sr->outdoor_ambient_color[2] * sr->outdoor_ambient_power * 1.15f, 0.0f, 1.5f);
		opts->sky_ground[0] = opts->sky_top[0] * 0.55f;
		opts->sky_ground[1] = opts->sky_top[1] * 0.55f;
		opts->sky_ground[2] = opts->sky_top[2] * 0.55f;
	}
	else
	{
		opts->sky_top[0] = sr->indoor_ambient_color[0] * sr->indoor_ambient_power * 0.65f;
		opts->sky_top[1] = sr->indoor_ambient_color[1] * sr->indoor_ambient_power * 0.65f;
		opts->sky_top[2] = sr->indoor_ambient_color[2] * sr->indoor_ambient_power * 0.65f;
		opts->sky_ground[0] = opts->sky_top[0] * 0.50f;
		opts->sky_ground[1] = opts->sky_top[1] * 0.50f;
		opts->sky_ground[2] = opts->sky_top[2] * 0.50f;
	}
}

int openforge_lightmap_gpu_is_ready(void)
{
	return openforge_lightmap_gpu_available();
}

int openforge_lightmap_last_used_gpu(void)
{
	return s_lm_last_used_gpu;
}

double openforge_lightmap_last_bake_ms(void)
{
	return s_lm_last_bake_ms;
}

void openforge_lightmap_level_reset(void)
{
	int i;
	for (i = 0; i < OF_LM_MAX_PAGES; i++)
	{
		free(s_lm_cache.pages[i].orig_rgba);
		free(s_lm_cache.pages[i].rebake_rgba);
		memset(&s_lm_cache.pages[i], 0, sizeof(s_lm_cache.pages[i]));
	}
	free(s_lm_cache.surf_indoor);
	s_lm_cache.surf_indoor = NULL;
	s_lm_cache.surf_indoor_count = 0;
	s_lm_cache.surf_indoor_bsp = NONE;
	s_lm_cache.initialized = 0;
	s_lm_cache.bsp_tag_index = -1;
	s_lm_cache.bitm_tag_index = -1;
	s_lm_cache.bitm_tag_path[0] = '\0';
	s_lm_cache.page_count = 0;
	s_lm_cache.preview_before = 0;
	s_lm_cache.rebake_was_midnight = 0;
	memset(&s_async_rebake, 0, sizeof(s_async_rebake));
	lm_free_orig_normals();
	openforge_lightmap_gpu_level_reset();
}

static struct
{
	int active;
	int page_count;
	struct
	{
		int valid;
		int width;
		int height;
		uint8_t *rgba;
	} pages[OF_LM_MAX_PAGES];
} s_lm_test_stash;

void openforge_lightmap_clear_test_stash(void)
{
	int i;
	for (i = 0; i < OF_LM_MAX_PAGES; i++)
	{
		free(s_lm_test_stash.pages[i].rgba);
		s_lm_test_stash.pages[i].rgba = NULL;
		s_lm_test_stash.pages[i].valid = 0;
		s_lm_test_stash.pages[i].width = 0;
		s_lm_test_stash.pages[i].height = 0;
	}
	s_lm_test_stash.active = 0;
	s_lm_test_stash.page_count = 0;
}

int openforge_lightmap_stash_for_test_mode(void)
{
	int i, stashed = 0;
	openforge_lightmap_clear_test_stash();
	if (!s_lm_cache.initialized || openforge_lightmap_baked_page_count() <= 0)
		return 0;
	for (i = 0; i < s_lm_cache.page_count && i < OF_LM_MAX_PAGES; i++)
	{
		struct of_lm_page_cache const *pc = &s_lm_cache.pages[i];
		size_t nbytes;
		if (!pc->valid || !pc->has_rebake || !pc->rebake_rgba || pc->width <= 0 || pc->height <= 0)
			continue;
		nbytes = (size_t)pc->width * (size_t)pc->height * 4u;
		s_lm_test_stash.pages[i].rgba = (uint8_t *)malloc(nbytes);
		if (!s_lm_test_stash.pages[i].rgba)
			continue;
		memcpy(s_lm_test_stash.pages[i].rgba, pc->rebake_rgba, nbytes);
		s_lm_test_stash.pages[i].valid = 1;
		s_lm_test_stash.pages[i].width = pc->width;
		s_lm_test_stash.pages[i].height = pc->height;
		stashed++;
	}
	if (stashed > 0)
	{
		s_lm_test_stash.active = 1;
		s_lm_test_stash.page_count = s_lm_cache.page_count;
	}
	return stashed;
}

static int lm_ensure_live_cache(void);

int openforge_lightmap_restore_from_test_mode(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts)
{
	int i, restored = 0;
	if (!s_lm_test_stash.active)
		return 0;
	if (!lm_ensure_live_cache() || s_lm_cache.page_count != s_lm_test_stash.page_count)
	{
		openforge_lightmap_clear_test_stash();
		return 0;
	}
	for (i = 0; i < s_lm_cache.page_count && i < OF_LM_MAX_PAGES; i++)
	{
		struct of_lm_page_cache *pc = &s_lm_cache.pages[i];
		size_t nbytes;
		if (!s_lm_test_stash.pages[i].valid || !s_lm_test_stash.pages[i].rgba)
			continue;
		if (pc->width != s_lm_test_stash.pages[i].width || pc->height != s_lm_test_stash.pages[i].height)
			continue;
		nbytes = (size_t)pc->width * (size_t)pc->height * 4u;
		if (!pc->rebake_rgba)
			pc->rebake_rgba = (uint8_t *)malloc(nbytes);
		if (!pc->rebake_rgba)
			continue;
		memcpy(pc->rebake_rgba, s_lm_test_stash.pages[i].rgba, nbytes);
		pc->has_rebake = 1;
		restored++;
	}
	openforge_lightmap_clear_test_stash();
	if (restored > 0)
	{
		openforge_lightmap_apply_live(grade, rebake_opts);
		return 1;
	}
	return 0;
}

/* ---------- Xbox swizzle & DXT1 / RGB565 / BGRA8 codecs */

static void lm_swizzle_masks(int w, int h, uint32_t *out_xm, uint32_t *out_ym)
{
	uint32_t xm = 0, ym = 0, bit = 1;
	int tw = w, th = h;
	while (tw > 1 || th > 1)
	{
		if (tw > 1) { xm |= bit; bit <<= 1; tw >>= 1; }
		if (th > 1) { ym |= bit; bit <<= 1; th >>= 1; }
	}
	*out_xm = xm;
	*out_ym = ym;
}

static void lm_rgb565_to_rgb8(uint16_t c, uint8_t *r, uint8_t *g, uint8_t *b)
{
	uint32_t r5 = (c >> 11) & 0x1Fu;
	uint32_t g6 = (c >> 5) & 0x3Fu;
	uint32_t b5 = c & 0x1Fu;
	*r = (uint8_t)((r5 << 3) | (r5 >> 2));
	*g = (uint8_t)((g6 << 2) | (g6 >> 4));
	*b = (uint8_t)((b5 << 3) | (b5 >> 2));
}

static uint16_t lm_rgb8_to_565(int r, int g, int b)
{
	int r5 = (r < 0 ? 0 : (r > 255 ? 255 : r)) >> 3;
	int g6 = (g < 0 ? 0 : (g > 255 ? 255 : g)) >> 2;
	int b5 = (b < 0 ? 0 : (b > 255 ? 255 : b)) >> 3;
	return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static uint32_t lm_mip_byte_size(int fmt, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (fmt == 14) /* _bitmap_format_dxt1 */
	{
		int bw = (w + 3) / 4;
		int bh = (h + 3) / 4;
		return (uint32_t)(bw * bh * 8);
	}
	if (fmt == 15 || fmt == 16) /* dxt3 / dxt5 */
	{
		int bw = (w + 3) / 4;
		int bh = (h + 3) / 4;
		return (uint32_t)(bw * bh * 16);
	}
	if (fmt == 6 || fmt == 8 || fmt == 9) /* r5g6b5 / a1r5g5b5 / a4r4g4b4 */
		return (uint32_t)(w * h * 2);
	if (fmt == 10 || fmt == 11) /* x8r8g8b8 / a8r8g8b8 */
		return (uint32_t)(w * h * 4);
	return (uint32_t)(w * h * 2);
}

static uint32_t lm_total_mip_bytes(int fmt, int w, int h, int mip_count)
{
	int m;
	uint32_t total = 0;
	int n_mips = (mip_count < 0) ? 1 : (mip_count + 1);
	for (m = 0; m < n_mips; m++)
	{
		int mw = w >> m;
		int mh = h >> m;
		if (mw < 1) mw = 1;
		if (mh < 1) mh = 1;
		total += lm_mip_byte_size(fmt, mw, mh);
	}
	return total;
}

static void lm_decode_dxt1_to_rgba(uint8_t const *src, int w, int h, uint8_t *rgba)
{
	int bw = (w + 3) / 4;
	int bh = (h + 3) / 4;
	int by, bx;
	for (by = 0; by < bh; by++)
	{
		for (bx = 0; bx < bw; bx++)
		{
			uint8_t const *blk = src + (size_t)(by * bw + bx) * 8u;
			uint16_t c0 = lm_r16(blk + 0);
			uint16_t c1 = lm_r16(blk + 2);
			uint32_t lut = lm_r32(blk + 4);
			uint8_t pal[4][4];
			int py, px;

			lm_rgb565_to_rgb8(c0, &pal[0][0], &pal[0][1], &pal[0][2]);
			pal[0][3] = 255;
			lm_rgb565_to_rgb8(c1, &pal[1][0], &pal[1][1], &pal[1][2]);
			pal[1][3] = 255;
			if (c0 > c1)
			{
				pal[2][0] = (uint8_t)((2 * pal[0][0] + pal[1][0] + 1) / 3);
				pal[2][1] = (uint8_t)((2 * pal[0][1] + pal[1][1] + 1) / 3);
				pal[2][2] = (uint8_t)((2 * pal[0][2] + pal[1][2] + 1) / 3);
				pal[2][3] = 255;
				pal[3][0] = (uint8_t)((pal[0][0] + 2 * pal[1][0] + 1) / 3);
				pal[3][1] = (uint8_t)((pal[0][1] + 2 * pal[1][1] + 1) / 3);
				pal[3][2] = (uint8_t)((pal[0][2] + 2 * pal[1][2] + 1) / 3);
				pal[3][3] = 255;
			}
			else
			{
				pal[2][0] = (uint8_t)((pal[0][0] + pal[1][0]) / 2);
				pal[2][1] = (uint8_t)((pal[0][1] + pal[1][1]) / 2);
				pal[2][2] = (uint8_t)((pal[0][2] + pal[1][2]) / 2);
				pal[2][3] = 255;
				pal[3][0] = pal[3][1] = pal[3][2] = 0;
				pal[3][3] = 255;
			}

			for (py = 0; py < 4; py++)
			{
				int iy = by * 4 + py;
				if (iy >= h) continue;
				for (px = 0; px < 4; px++)
				{
					int ix = bx * 4 + px;
					uint32_t ci;
					uint8_t *dst;
					if (ix >= w) continue;
					ci = (lut >> ((py * 4 + px) * 2)) & 3u;
					dst = rgba + ((size_t)iy * (size_t)w + (size_t)ix) * 4u;
					dst[0] = pal[ci][0];
					dst[1] = pal[ci][1];
					dst[2] = pal[ci][2];
					dst[3] = pal[ci][3];
				}
			}
		}
	}
}

static void lm_encode_dxt1_block_4x4(uint8_t const *rgba, int w, int h, int bx, int by, uint8_t *blk)
{
	/* Ordered 4x4 Bayer offsets in [-7..+8] to reduce 5:6:5 banding on smooth lightmap gradients */
	static const signed char k_bayer4[4][4] = {
		{ -7,  1, -5,  3 },
		{  5, -3,  7, -1 },
		{ -4,  4, -6,  2 },
		{  8,  0,  6, -2 }
	};
	int min_r = 255, min_g = 255, min_b = 255;
	int max_r = 0, max_g = 0, max_b = 0;
	int py, px;
	int inset_r, inset_g, inset_b;
	uint16_t c0, c1;
	uint8_t pal[4][3];
	uint32_t lut = 0;

	for (py = 0; py < 4; py++)
	{
		int iy = by * 4 + py;
		if (iy >= h) iy = h - 1;
		for (px = 0; px < 4; px++)
		{
			int ix = bx * 4 + px;
			uint8_t const *p;
			if (ix >= w) ix = w - 1;
			p = rgba + ((size_t)iy * (size_t)w + (size_t)ix) * 4u;
			if (p[0] < min_r) min_r = p[0];
			if (p[1] < min_g) min_g = p[1];
			if (p[2] < min_b) min_b = p[2];
			if (p[0] > max_r) max_r = p[0];
			if (p[1] > max_g) max_g = p[1];
			if (p[2] > max_b) max_b = p[2];
		}
	}

	inset_r = (max_r - min_r) >> 4;
	inset_g = (max_g - min_g) >> 4;
	inset_b = (max_b - min_b) >> 4;
	max_r -= inset_r; max_g -= inset_g; max_b -= inset_b;
	min_r += inset_r; min_g += inset_g; min_b += inset_b;

	c0 = lm_rgb8_to_565(max_r, max_g, max_b);
	c1 = lm_rgb8_to_565(min_r, min_g, min_b);
	if (c0 < c1)
	{
		uint16_t t = c0; c0 = c1; c1 = t;
	}
	else if (c0 == c1)
	{
		if (c0 < 0xFFFFu) c0++;
		else c1--;
	}

	lm_rgb565_to_rgb8(c0, &pal[0][0], &pal[0][1], &pal[0][2]);
	lm_rgb565_to_rgb8(c1, &pal[1][0], &pal[1][1], &pal[1][2]);
	pal[2][0] = (uint8_t)((2 * pal[0][0] + pal[1][0] + 1) / 3);
	pal[2][1] = (uint8_t)((2 * pal[0][1] + pal[1][1] + 1) / 3);
	pal[2][2] = (uint8_t)((2 * pal[0][2] + pal[1][2] + 1) / 3);
	pal[3][0] = (uint8_t)((pal[0][0] + 2 * pal[1][0] + 1) / 3);
	pal[3][1] = (uint8_t)((pal[0][1] + 2 * pal[1][1] + 1) / 3);
	pal[3][2] = (uint8_t)((pal[0][2] + 2 * pal[1][2] + 1) / 3);

	for (py = 0; py < 4; py++)
	{
		int iy = by * 4 + py;
		if (iy >= h) iy = h - 1;
		for (px = 0; px < 4; px++)
		{
			int ix = bx * 4 + px;
			uint8_t const *p;
			int pr, pg, pb;
			int d = (int)k_bayer4[iy & 3][ix & 3];
			int ci, best_ci = 0;
			uint32_t best_err = 0xFFFFFFFFu;
			if (ix >= w) ix = w - 1;
			p = rgba + ((size_t)iy * (size_t)w + (size_t)ix) * 4u;
			pr = (int)p[0] + (d / 2);
			pg = (int)p[1] + (d / 4);
			pb = (int)p[2] + (d / 2);
			for (ci = 0; ci < 4; ci++)
			{
				int dr = pr - (int)pal[ci][0];
				int dg = pg - (int)pal[ci][1];
				int db = pb - (int)pal[ci][2];
				uint32_t err = (uint32_t)(dr * dr * 3 + dg * dg * 6 + db * db * 2);
				if (err < best_err)
				{
					best_err = err;
					best_ci = ci;
				}
			}
			lut |= ((uint32_t)best_ci & 3u) << ((py * 4 + px) * 2);
		}
	}
	lm_w16(blk + 0, c0);
	lm_w16(blk + 2, c1);
	lm_w32(blk + 4, lut);
}

static void lm_encode_dxt1_from_rgba(uint8_t const *rgba, int w, int h, uint8_t *dst)
{
	int bw = (w + 3) / 4;
	int bh = (h + 3) / 4;
	int by, bx;
	for (by = 0; by < bh; by++)
	{
		for (bx = 0; bx < bw; bx++)
		{
			lm_encode_dxt1_block_4x4(rgba, w, h, bx, by, dst + (size_t)(by * bw + bx) * 8u);
		}
	}
}

static void lm_downsample_rgba(uint8_t const *src, int sw, int sh, uint8_t *dst, int dw, int dh)
{
	int y, x;
	for (y = 0; y < dh; y++)
	{
		int sy0 = y * 2;
		int sy1 = (sy0 + 1 < sh) ? (sy0 + 1) : sy0;
		for (x = 0; x < dw; x++)
		{
			int sx0 = x * 2;
			int sx1 = (sx0 + 1 < sw) ? (sx0 + 1) : sx0;
			uint8_t const *p00 = src + ((size_t)sy0 * sw + sx0) * 4u;
			uint8_t const *p01 = src + ((size_t)sy0 * sw + sx1) * 4u;
			uint8_t const *p10 = src + ((size_t)sy1 * sw + sx0) * 4u;
			uint8_t const *p11 = src + ((size_t)sy1 * sw + sx1) * 4u;
			uint8_t *d = dst + ((size_t)y * dw + x) * 4u;
			d[0] = (uint8_t)((p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2);
			d[1] = (uint8_t)((p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2);
			d[2] = (uint8_t)((p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2);
			d[3] = 255;
		}
	}
}

static void lm_decode_dxt_alpha_color_to_rgba(uint8_t const *raw, int w, int h, int block_stride, int allow_3color, uint8_t *out_rgba)
{
	int bw = (w + 3) / 4;
	int bh = (h + 3) / 4;
	int bx, by;
	int color_off = (block_stride >= 16) ? 8 : 0;

	for (by = 0; by < bh; by++)
	{
		for (bx = 0; bx < bw; bx++)
		{
			uint8_t const *blk = raw + (size_t)(by * bw + bx) * (size_t)block_stride + color_off;
			uint16_t c0 = lm_r16(blk + 0);
			uint16_t c1 = lm_r16(blk + 2);
			uint32_t lut = lm_r32(blk + 4);
			uint8_t pal[4][3];
			int px, py;

			lm_rgb565_to_rgb8(c0, &pal[0][0], &pal[0][1], &pal[0][2]);
			lm_rgb565_to_rgb8(c1, &pal[1][0], &pal[1][1], &pal[1][2]);
			if (!allow_3color || c0 > c1)
			{
				for (px = 0; px < 3; px++)
				{
					pal[2][px] = (uint8_t)((2 * pal[0][px] + pal[1][px] + 1) / 3);
					pal[3][px] = (uint8_t)((pal[0][px] + 2 * pal[1][px] + 1) / 3);
				}
			}
			else
			{
				for (px = 0; px < 3; px++)
				{
					pal[2][px] = (uint8_t)((pal[0][px] + pal[1][px]) >> 1);
					pal[3][px] = 0;
				}
			}
			for (py = 0; py < 4; py++)
			{
				int iy = by * 4 + py;
				if (iy >= h) break;
				for (px = 0; px < 4; px++)
				{
					int ix = bx * 4 + px;
					uint32_t ci;
					uint8_t *d;
					if (ix >= w) break;
					ci = (lut >> ((py * 4 + px) * 2)) & 3u;
					d = out_rgba + ((size_t)iy * (size_t)w + (size_t)ix) * 4u;
					d[0] = pal[ci][0];
					d[1] = pal[ci][1];
					d[2] = pal[ci][2];
					d[3] = 255;
				}
			}
		}
	}
}

static void lm_encode_dxt1_block(uint8_t const *rgba, int w, int h, int bx, int by, uint8_t *blk)
{
	lm_encode_dxt1_block_4x4(rgba, w, h, bx, by, blk);
}

static void lm_encode_dxt35_from_rgba(uint8_t const *rgba, int w, int h, uint8_t *dst)
{
	int bw = (w + 3) / 4;
	int bh = (h + 3) / 4;
	int bx, by;
	for (by = 0; by < bh; by++)
	{
		for (bx = 0; bx < bw; bx++)
		{
			uint8_t *blk = dst + (size_t)(by * bw + bx) * 16u;
			memset(blk, 0xFF, 8);
			lm_encode_dxt1_block(rgba, w, h, bx, by, blk + 8);
		}
	}
}

static int lm_decode_bitmap_to_rgba(
	uint8_t const *raw,
	uint32_t raw_bytes,
	int w,
	int h,
	int fmt,
	uint16_t flags,
	uint8_t *out_rgba)
{
	uint32_t need = lm_mip_byte_size(fmt, w, h);
	int is_swizzled = ((flags & (1u << 3)) != 0) && fmt != 14 && fmt != 15 && fmt != 16;
	int i, total = w * h;

	if (!raw || !out_rgba || w <= 0 || h <= 0 || raw_bytes < need)
		return 0;

	if (fmt == 14) /* DXT1 */
	{
		lm_decode_dxt1_to_rgba(raw, w, h, out_rgba);
		return 1;
	}
	if (fmt == 15 || fmt == 16) /* DXT3 / DXT5 */
	{
		lm_decode_dxt_alpha_color_to_rgba(raw, w, h, 16, 0, out_rgba);
		return 1;
	}
	if (fmt == 6 || fmt == 8 || fmt == 9) /* R5G6B5 / A1R5G5B5 / A4R4G4B4 */
	{
		if (is_swizzled)
		{
			uint32_t xm = 0, ym = 0, y_sw = 0, x_sw = 0;
			int x, y;
			lm_swizzle_masks(w, h, &xm, &ym);
			for (y = 0, y_sw = 0; y < h; y++, y_sw = (y_sw - ym) & ym)
			{
				for (x = 0, x_sw = 0; x < w; x++, x_sw = (x_sw - xm) & xm)
				{
					uint16_t c = lm_r16(raw + (size_t)(y_sw | x_sw) * 2u);
					uint8_t *d = out_rgba + ((size_t)y * w + x) * 4u;
					if (fmt == 6)
						lm_rgb565_to_rgb8(c, &d[0], &d[1], &d[2]);
					else if (fmt == 8)
					{
						uint32_t r5 = (c >> 10) & 0x1Fu, g5 = (c >> 5) & 0x1Fu, b5 = c & 0x1Fu;
						d[0] = (uint8_t)((r5 << 3) | (r5 >> 2));
						d[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
						d[2] = (uint8_t)((b5 << 3) | (b5 >> 2));
					}
					else
					{
						d[0] = (uint8_t)(((c >> 8) & 0xFu) * 17u);
						d[1] = (uint8_t)(((c >> 4) & 0xFu) * 17u);
						d[2] = (uint8_t)((c & 0xFu) * 17u);
					}
					d[3] = 255;
				}
			}
		}
		else
		{
			for (i = 0; i < total; i++)
			{
				uint16_t c = lm_r16(raw + (size_t)i * 2u);
				uint8_t *d = out_rgba + (size_t)i * 4u;
				if (fmt == 6)
					lm_rgb565_to_rgb8(c, &d[0], &d[1], &d[2]);
				else if (fmt == 8)
				{
					uint32_t r5 = (c >> 10) & 0x1Fu, g5 = (c >> 5) & 0x1Fu, b5 = c & 0x1Fu;
					d[0] = (uint8_t)((r5 << 3) | (r5 >> 2));
					d[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
					d[2] = (uint8_t)((b5 << 3) | (b5 >> 2));
				}
				else
				{
					d[0] = (uint8_t)(((c >> 8) & 0xFu) * 17u);
					d[1] = (uint8_t)(((c >> 4) & 0xFu) * 17u);
					d[2] = (uint8_t)((c & 0xFu) * 17u);
				}
				d[3] = 255;
			}
		}
		return 1;
	}
	if (fmt == 10 || fmt == 11) /* X8R8G8B8 / A8R8G8B8 (BGRA in LE) */
	{
		if (is_swizzled)
		{
			uint32_t xm = 0, ym = 0, y_sw = 0, x_sw = 0;
			int x, y;
			lm_swizzle_masks(w, h, &xm, &ym);
			for (y = 0, y_sw = 0; y < h; y++, y_sw = (y_sw - ym) & ym)
			{
				for (x = 0, x_sw = 0; x < w; x++, x_sw = (x_sw - xm) & xm)
				{
					uint8_t const *s = raw + (size_t)(y_sw | x_sw) * 4u;
					uint8_t *d = out_rgba + ((size_t)y * w + x) * 4u;
					d[0] = s[2];
					d[1] = s[1];
					d[2] = s[0];
					d[3] = 255;
				}
			}
		}
		else
		{
			for (i = 0; i < total; i++)
			{
				uint8_t const *s = raw + (size_t)i * 4u;
				uint8_t *d = out_rgba + (size_t)i * 4u;
				d[0] = s[2];
				d[1] = s[1];
				d[2] = s[0];
				d[3] = 255;
			}
		}
		return 1;
	}
	return 0;
}

static uint16_t lm_pack_16bpp(uint8_t const *s, int fmt)
{
	if (fmt == 8) /* A1R5G5B5 */
		return (uint16_t)(0x8000u | (((uint16_t)s[0] >> 3) << 10) | (((uint16_t)s[1] >> 3) << 5) | ((uint16_t)s[2] >> 3));
	if (fmt == 9) /* A4R4G4B4 */
		return (uint16_t)(0xF000u | (((uint16_t)s[0] >> 4) << 8) | (((uint16_t)s[1] >> 4) << 4) | ((uint16_t)s[2] >> 4));
	return lm_rgb8_to_565(s[0], s[1], s[2]);
}

static void lm_encode_level_from_rgba(
	uint8_t const *rgba,
	int w,
	int h,
	int fmt,
	uint16_t flags,
	uint8_t *dst)
{
	int is_swizzled = ((flags & (1u << 3)) != 0) && fmt != 14 && fmt != 15 && fmt != 16;
	int i, total = w * h;

	if (fmt == 14)
	{
		lm_encode_dxt1_from_rgba(rgba, w, h, dst);
		return;
	}
	if (fmt == 15 || fmt == 16)
	{
		lm_encode_dxt35_from_rgba(rgba, w, h, dst);
		return;
	}
	if (fmt == 6 || fmt == 8 || fmt == 9)
	{
		if (is_swizzled)
		{
			uint32_t xm = 0, ym = 0, y_sw = 0, x_sw = 0;
			int x, y;
			lm_swizzle_masks(w, h, &xm, &ym);
			for (y = 0, y_sw = 0; y < h; y++, y_sw = (y_sw - ym) & ym)
			{
				for (x = 0, x_sw = 0; x < w; x++, x_sw = (x_sw - xm) & xm)
				{
					uint8_t const *s = rgba + ((size_t)y * w + x) * 4u;
					lm_w16(dst + (size_t)(y_sw | x_sw) * 2u, lm_pack_16bpp(s, fmt));
				}
			}
		}
		else
		{
			for (i = 0; i < total; i++)
			{
				uint8_t const *s = rgba + (size_t)i * 4u;
				lm_w16(dst + (size_t)i * 2u, lm_pack_16bpp(s, fmt));
			}
		}
		return;
	}
	if (fmt == 10 || fmt == 11)
	{
		if (is_swizzled)
		{
			uint32_t xm = 0, ym = 0, y_sw = 0, x_sw = 0;
			int x, y;
			lm_swizzle_masks(w, h, &xm, &ym);
			for (y = 0, y_sw = 0; y < h; y++, y_sw = (y_sw - ym) & ym)
			{
				for (x = 0, x_sw = 0; x < w; x++, x_sw = (x_sw - xm) & xm)
				{
					uint8_t const *s = rgba + ((size_t)y * w + x) * 4u;
					uint8_t *d = dst + (size_t)(y_sw | x_sw) * 4u;
					d[0] = s[2];
					d[1] = s[1];
					d[2] = s[0];
					d[3] = 255;
				}
			}
		}
		else
		{
			for (i = 0; i < total; i++)
			{
				uint8_t const *s = rgba + (size_t)i * 4u;
				uint8_t *d = dst + (size_t)i * 4u;
				d[0] = s[2];
				d[1] = s[1];
				d[2] = s[0];
				d[3] = 255;
			}
		}
	}
}

static int lm_encode_bitmap_with_mips(
	uint8_t const *base_rgba,
	int w,
	int h,
	int fmt,
	uint16_t flags,
	int mip_count,
	uint8_t *dst,
	uint32_t dst_cap)
{
	int m, n_mips = (mip_count < 0) ? 1 : (mip_count + 1);
	int cw = w, ch = h;
	uint8_t *cur = NULL, *nxt = NULL;
	uint32_t off = 0;

	cur = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
	if (!cur)
		return 0;
	memcpy(cur, base_rgba, (size_t)w * (size_t)h * 4u);

	for (m = 0; m < n_mips; m++)
	{
		uint32_t lsz = lm_mip_byte_size(fmt, cw, ch);
		if (off + lsz > dst_cap)
			break;
		lm_encode_level_from_rgba(cur, cw, ch, fmt, flags, dst + off);
		off += lsz;
		if (m + 1 < n_mips)
		{
			int nw = cw >> 1;
			int nh = ch >> 1;
			if (nw < 1) nw = 1;
			if (nh < 1) nh = 1;
			nxt = (uint8_t *)malloc((size_t)nw * (size_t)nh * 4u);
			if (!nxt)
				break;
			lm_downsample_rgba(cur, cw, ch, nxt, nw, nh);
			free(cur);
			cur = nxt;
			nxt = NULL;
			cw = nw;
			ch = nh;
		}
	}
	free(cur);
	return 1;
}

/* ---------- Color Grading Kernel */

static void lm_grade_pixel(
	float r_in,
	float g_in,
	float b_in,
	struct openforge_lightmap_grade const *gr,
	float *out_r,
	float *out_g,
	float *out_b)
{
	float r = r_in;
	float g = g_in;
	float b = b_in;

	if (!gr || !gr->enabled)
	{
		*out_r = r;
		*out_g = g;
		*out_b = b;
		return;
	}

	/* 1. Tint + exposure */
	r *= gr->tint[0] * gr->exposure;
	g *= gr->tint[1] * gr->exposure;
	b *= gr->tint[2] * gr->exposure;

	/* 2. Saturation */
	if (fabsf(gr->saturation - 1.0f) > 0.001f)
	{
		float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
		r = lum + (r - lum) * gr->saturation;
		g = lum + (g - lum) * gr->saturation;
		b = lum + (b - lum) * gr->saturation;
	}

	/* 3. Contrast around 0.5 mid-gray */
	if (fabsf(gr->contrast - 1.0f) > 0.001f)
	{
		r = (r - 0.5f) * gr->contrast + 0.5f;
		g = (g - 0.5f) * gr->contrast + 0.5f;
		b = (b - 0.5f) * gr->contrast + 0.5f;
	}

	/* 4. Gamma */
	r = lm_clampf(r, 0.0f, 4.0f);
	g = lm_clampf(g, 0.0f, 4.0f);
	b = lm_clampf(b, 0.0f, 4.0f);
	if (fabsf(gr->gamma - 1.0f) > 0.005f && gr->gamma > 0.05f)
	{
		float inv_g = 1.0f / gr->gamma;
		r = powf(r, inv_g);
		g = powf(g, inv_g);
		b = powf(b, inv_g);
	}

	/* 5. Shadow floor lift */
	if (gr->shadow_lift > 0.0005f)
	{
		float sl = gr->shadow_lift;
		r = sl + r * (1.0f - sl);
		g = sl + g * (1.0f - sl);
		b = sl + b * (1.0f - sl);
	}

	*out_r = lm_clampf(r, 0.0f, 1.0f);
	*out_g = lm_clampf(g, 0.0f, 1.0f);
	*out_b = lm_clampf(b, 0.0f, 1.0f);
}

static void lm_apply_grade_buffer(
	uint8_t const *src_rgba,
	uint8_t *dst_rgba,
	int w,
	int h,
	struct openforge_lightmap_grade const *gr)
{
	int i, n = w * h;
	if (!gr || !gr->enabled)
	{
		if (dst_rgba != src_rgba)
			memcpy(dst_rgba, src_rgba, (size_t)n * 4u);
		return;
	}
	for (i = 0; i < n; i++)
	{
		float r = (float)src_rgba[(size_t)i * 4u + 0u] / 255.0f;
		float g = (float)src_rgba[(size_t)i * 4u + 1u] / 255.0f;
		float b = (float)src_rgba[(size_t)i * 4u + 2u] / 255.0f;
		lm_grade_pixel(r, g, b, gr, &r, &g, &b);
		dst_rgba[(size_t)i * 4u + 0u] = lm_f2u8(r);
		dst_rgba[(size_t)i * 4u + 1u] = lm_f2u8(g);
		dst_rgba[(size_t)i * 4u + 2u] = lm_f2u8(b);
		dst_rgba[(size_t)i * 4u + 3u] = 255;
	}
}

/* ---------- Live Bitmap Snapshot & GPU Update */

extern void *_texture_cache_bitmap_get_hardware_format(
	struct bitmap_data *bitmap,
	boolean block,
	boolean load);

static int lm_ensure_live_cache(void)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	struct bitmap_group *grp;
	int i, count;

	if (!sbsp || sbsp->lightmap_group.index == NONE)
		return 0;
	if (s_lm_cache.initialized &&
		s_lm_cache.bsp_tag_index == (long)global_structure_bsp_index &&
		s_lm_cache.bitm_tag_index == sbsp->lightmap_group.index)
	{
		return s_lm_cache.page_count > 0;
	}

	openforge_lightmap_level_reset();
	grp = bitmap_group_get(sbsp->lightmap_group.index);
	if (!grp || grp->bitmaps.count <= 0)
		return 0;

	s_lm_cache.initialized = 1;
	s_lm_cache.bsp_tag_index = (long)global_structure_bsp_index;
	s_lm_cache.bitm_tag_index = sbsp->lightmap_group.index;
	{
		char const *bname = tag_get_name(sbsp->lightmap_group.index);
		snprintf(s_lm_cache.bitm_tag_path, sizeof(s_lm_cache.bitm_tag_path), "%s", bname ? bname : "");
	}
	count = grp->bitmaps.count;
	if (count > OF_LM_MAX_PAGES)
		count = OF_LM_MAX_PAGES;
	s_lm_cache.page_count = count;

	for (i = 0; i < count; i++)
	{
		struct bitmap_data *bd = TAG_BLOCK_GET_ELEMENT(&grp->bitmaps, i, struct bitmap_data);
		struct of_lm_page_cache *pc = &s_lm_cache.pages[i];
		uint8_t *rgba;
		if (bd && !bd->base_address)
			_texture_cache_bitmap_get_hardware_format(bd, TRUE, TRUE);
		if (!bd || !bd->base_address || bd->width <= 0 || bd->height <= 0)
			continue;
		if (bd->width > 1024 || bd->height > 1024)
			continue;
		rgba = (uint8_t *)malloc((size_t)bd->width * (size_t)bd->height * 4u);
		if (!rgba)
			continue;
		if (!lm_decode_bitmap_to_rgba(
				(uint8_t const *)bd->base_address,
				(uint32_t)bd->pixels_size,
				bd->width,
				bd->height,
				bd->format,
				bd->flags,
				rgba))
		{
			free(rgba);
			continue;
		}
		pc->valid = 1;
		pc->width = bd->width;
		pc->height = bd->height;
		pc->format = bd->format;
		pc->mip_count = bd->mipmap_count;
		pc->orig_rgba = rgba;
	}
	return 1;
}

static void lm_flush_page_to_live_gpu(int page_idx, uint8_t const *rgba)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	struct bitmap_group *grp;
	struct bitmap_data *bd;

	if (!sbsp || sbsp->lightmap_group.index == NONE)
		return;
	grp = bitmap_group_get(sbsp->lightmap_group.index);
	if (!grp || page_idx < 0 || page_idx >= grp->bitmaps.count)
		return;
	bd = TAG_BLOCK_GET_ELEMENT(&grp->bitmaps, page_idx, struct bitmap_data);
	if (bd && !bd->base_address)
		_texture_cache_bitmap_get_hardware_format(bd, TRUE, TRUE);
	if (!bd || !bd->base_address || bd->pixels_size <= 0)
		return;
	lm_encode_bitmap_with_mips(
		rgba,
		bd->width,
		bd->height,
		bd->format,
		bd->flags,
		bd->mipmap_count,
		(uint8_t *)bd->base_address,
		(uint32_t)bd->pixels_size);
	xgpu_texture_cache_invalidate_address(bd->base_address);
}

static void lm_capture_orig_normals_if_needed(struct structure_bsp *sbsp);

static void lm_invalidate_object_lighting_cache(void)
{
	struct object_iterator it;
	struct object_datum *obj;
	object_iterator_new(&it,
		_object_mask_scenery | _object_mask_machine | _object_mask_control |
		_object_mask_light_fixture | _object_mask_vehicle | _object_mask_weapon |
		_object_mask_equipment,
		0);
	while ((obj = (struct object_datum *)object_iterator_next(&it)) != NULL)
	{
		obj->object.cached_render_state_index = NONE;
	}
}

static int openforge_lightmap_apply_page_subset(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts,
	uint8_t const *page_mask)
{
	int i;
	int flushed_any = 0;
	uint8_t *work = NULL;
	struct structure_bsp *sbsp;

	if (!lm_ensure_live_cache())
		return 0;

	for (i = 0; i < s_lm_cache.page_count; i++)
	{
		struct of_lm_page_cache *pc = &s_lm_cache.pages[i];
		uint8_t const *base_buf;
		int use_grade;
		if (page_mask && !page_mask[i])
			continue;
		if (!pc->valid || !pc->orig_rgba)
			continue;
		if (s_lm_cache.preview_before)
		{
			base_buf = pc->orig_rgba;
			use_grade = 0;
		}
		else
		{
			base_buf = (rebake_opts && rebake_opts->active && pc->has_rebake && pc->rebake_rgba)
				? pc->rebake_rgba
				: pc->orig_rgba;
			use_grade = grade && grade->enabled && (grade->target_page < 0 || grade->target_page == i);
		}
		work = (uint8_t *)malloc((size_t)pc->width * (size_t)pc->height * 4u);
		if (!work)
			continue;
		if (use_grade)
			lm_apply_grade_buffer(base_buf, work, pc->width, pc->height, grade);
		else
			memcpy(work, base_buf, (size_t)pc->width * (size_t)pc->height * 4u);
		lm_flush_page_to_live_gpu(i, work);
		flushed_any = 1;
		free(work);
	}

	/* Refresh BSP default_lighting and cached object lighting so scenery matches the rebake/grade */
	sbsp = global_structure_bsp_get();
	if (sbsp && rebake_opts && rebake_opts->active)
	{
		if (s_lm_cache.preview_before)
		{
			if (s_lm_cache.has_orig_normals && s_lm_cache.orig_normals_bsp == (long)global_structure_bsp_index &&
				s_lm_cache.orig_default_lighting_sz > 0)
			{
				memcpy(&sbsp->default_lighting, s_lm_cache.orig_default_lighting, s_lm_cache.orig_default_lighting_sz);
			}
		}
		else if (!rebake_opts->use_sky_radiosity)
		{
			lm_capture_orig_normals_if_needed(sbsp);
			sbsp->default_lighting.ambient_color.red = lm_clampf(0.5f * (rebake_opts->sky_top[0] + rebake_opts->sky_ground[0]), 0.02f, 1.0f);
			sbsp->default_lighting.ambient_color.green = lm_clampf(0.5f * (rebake_opts->sky_top[1] + rebake_opts->sky_ground[1]), 0.02f, 1.0f);
			sbsp->default_lighting.ambient_color.blue = lm_clampf(0.5f * (rebake_opts->sky_top[2] + rebake_opts->sky_ground[2]), 0.02f, 1.0f);
			if (sbsp->default_lighting.distant_light_count > 0)
			{
				float si = (rebake_opts->sun_intensity <= 0.001f) ? 0.0f : lm_clampf(rebake_opts->sun_intensity, 0.02f, 1.0f);
				sbsp->default_lighting.distant_lights[0].color.red = rebake_opts->sun_color[0] * si;
				sbsp->default_lighting.distant_lights[0].color.green = rebake_opts->sun_color[1] * si;
				sbsp->default_lighting.distant_lights[0].color.blue = rebake_opts->sun_color[2] * si;
			}
		}
	}
	if (flushed_any)
		lm_invalidate_object_lighting_cache();
	return 1;
}

int openforge_lightmap_apply_live(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts)
{
	return openforge_lightmap_apply_page_subset(grade, rebake_opts, NULL);
}

/* ---------- In-Engine Radiosity & Shadow Ray Re-Baker */

static void lm_build_ortho_basis(float const d[3], float u[3], float v[3])
{
	float ref[3];
	float len;
	if (fabsf(d[2]) < 0.9f) { ref[0] = 0.0f; ref[1] = 0.0f; ref[2] = 1.0f; }
	else { ref[0] = 1.0f; ref[1] = 0.0f; ref[2] = 0.0f; }
	u[0] = ref[1] * d[2] - ref[2] * d[1];
	u[1] = ref[2] * d[0] - ref[0] * d[2];
	u[2] = ref[0] * d[1] - ref[1] * d[0];
	len = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
	if (len > 0.0001f) { u[0] /= len; u[1] /= len; u[2] /= len; }
	else { u[0] = 1.0f; u[1] = 0.0f; u[2] = 0.0f; }
	v[0] = d[1] * u[2] - d[2] * u[1];
	v[1] = d[2] * u[0] - d[0] * u[2];
	v[2] = d[0] * u[1] - d[1] * u[0];
}

static float lm_soft_knee(float x)
{
	float over;
	if (x <= 0.0f) return 0.0f;
	if (x <= 0.72f) return x;
	over = x - 0.72f;
	return 0.72f + 0.28f * (over / (0.28f + over));
}

static void lm_eval_illumination(
	float const P[3],
	float const N[3],
	float const orig_rgb[3],
	int is_indoor,
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	int allow_collision_rays,
	float out_rgb[3])
{
	float sdir[3], slen;
	float hemi_t;
	float rad_r, rad_g, rad_b;
	float sun_ndotl;
	float sky_vis = 1.0f;
	float bias;
	int q = lm_clampf((float)opts->quality_preset, 0.0f, 2.0f) > 1.5f ? 2 : (opts->quality_preset == 1 ? 1 : 0);
	unsigned long col_flags = FLAG(_collision_test_structure_bit) |
		FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) |
		FLAG(_collision_test_objects_scenery_bit);
	int li;

	sdir[0] = opts->sun_dir[0];
	sdir[1] = opts->sun_dir[1];
	sdir[2] = opts->sun_dir[2];
	slen = sqrtf(sdir[0] * sdir[0] + sdir[1] * sdir[1] + sdir[2] * sdir[2]);
	if (slen > 0.0001f)
	{
		sdir[0] /= slen;
		sdir[1] /= slen;
		sdir[2] /= slen;
	}
	else
	{
		sdir[0] = 0.0f; sdir[1] = 0.0f; sdir[2] = 1.0f;
	}
	sun_ndotl = N[0] * sdir[0] + N[1] * sdir[1] + N[2] * sdir[2];
	bias = 0.035f;

	/* Hemisphere Sky-Visibility AO so base interiors stay naturally shaded */
	if (allow_collision_rays && opts->use_collision_rays &&
		(opts->sky_ao_strength > 0.01f || (orig_rgb && opts->keep_interior_lamps > 0.01f)))
	{
		float nu[3], nv[3];
		int n_ao = (q == 2) ? 8 : 4;
		float ao_reach = (q == 2) ? 40.0f : ((q == 1) ? 28.0f : 18.0f);
		int ai, open_cnt = 0;
		real_point3d ro;
		ro.x = P[0] + N[0] * bias;
		ro.y = P[1] + N[1] * bias;
		ro.z = P[2] + N[2] * bias;
		lm_build_ortho_basis(N, nu, nv);
		for (ai = 0; ai < n_ao; ai++)
		{
			float ang = ((float)ai + 0.5f) * (6.2831853f / (float)n_ao);
			float elev = (ai & 1) ? 0.52f : 0.80f;
			float sin_e = sqrtf(lm_clampf(1.0f - elev * elev, 0.0f, 1.0f));
			float ca = cosf(ang) * sin_e, sa = sinf(ang) * sin_e;
			real_vector3d rv;
			struct collision_result hit;
			rv.i = (N[0] * elev + nu[0] * ca + nv[0] * sa) * ao_reach;
			rv.j = (N[1] * elev + nu[1] * ca + nv[1] * sa) * ao_reach;
			rv.k = (N[2] * elev + nu[2] * ca + nv[2] * sa) * ao_reach;
			if (!collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
				open_cnt++;
		}
		sky_vis = (float)open_cnt / (float)n_ao;
	}

	/* Ambient radiosity + indoor lamp preservation */
	if (opts->use_sky_radiosity && opts->sky_rad.valid)
	{
		if (is_indoor)
		{
			float k_in = opts->sky_rad.indoor_ambient_power * (0.55f + 0.45f * sky_vis);
			rad_r = opts->sky_rad.indoor_ambient_color[0] * k_in;
			rad_g = opts->sky_rad.indoor_ambient_color[1] * k_in;
			rad_b = opts->sky_rad.indoor_ambient_color[2] * k_in;
			if (orig_rgb && opts->keep_interior_lamps > 0.01f)
			{
				float iw = lm_clampf(opts->keep_interior_lamps, 0.0f, 1.0f) * (0.45f + 0.55f * (1.0f - sky_vis));
				rad_r += orig_rgb[0] * iw;
				rad_g += orig_rgb[1] * iw;
				rad_b += orig_rgb[2] * iw;
			}
		}
		else
		{
			float ao_fac = 1.0f - lm_clampf(opts->sky_ao_strength, 0.0f, 1.0f) * (1.0f - sky_vis);
			float k_out;
			hemi_t = 0.62f + 0.38f * (0.5f + 0.5f * lm_clampf(N[2], -1.0f, 1.0f));
			k_out = opts->sky_rad.outdoor_ambient_power * hemi_t * ao_fac;
			rad_r = opts->sky_rad.outdoor_ambient_color[0] * k_out;
			rad_g = opts->sky_rad.outdoor_ambient_color[1] * k_out;
			rad_b = opts->sky_rad.outdoor_ambient_color[2] * k_out;
		}
	}
	else
	{
		/* Hemisphere sky ambient modulated by Sky-Visibility AO */
		hemi_t = 0.5f + 0.5f * lm_clampf(N[2], -1.0f, 1.0f);
		{
			float ao_fac = 1.0f - lm_clampf(opts->sky_ao_strength, 0.0f, 1.0f) * (1.0f - sky_vis);
			rad_r = (opts->sky_ground[0] + (opts->sky_top[0] - opts->sky_ground[0]) * hemi_t) * ao_fac;
			rad_g = (opts->sky_ground[1] + (opts->sky_top[1] - opts->sky_ground[1]) * hemi_t) * ao_fac;
			rad_b = (opts->sky_ground[2] + (opts->sky_top[2] - opts->sky_ground[2]) * hemi_t) * ao_fac;
		}

		/* Preserve original baked indoor lamps ONLY on indoor surfaces */
		if (is_indoor && orig_rgb && opts->keep_interior_lamps > 0.01f)
		{
			float iw = lm_clampf(opts->keep_interior_lamps, 0.0f, 1.0f) * (0.45f + 0.55f * (1.0f - sky_vis));
			rad_r += orig_rgb[0] * iw;
			rad_g += orig_rgb[1] * iw;
			rad_b += orig_rgb[2] * iw;
		}
	}

	/* Sky tag multi-light radiosity OR manual Sun Directional PCF */
	if (opts->use_sky_radiosity && opts->sky_rad.valid)
	{
		int si;
		uint32_t want_flag = is_indoor
			? OPENFORGE_SKY_LIGHT_AFFECTS_INTERIORS
			: OPENFORGE_SKY_LIGHT_AFFECTS_EXTERIORS;
		for (si = 0; si < opts->sky_rad.light_count; si++)
		{
			struct openforge_sky_light_desc const *sl = &opts->sky_rad.lights[si];
			float ndotl;
			float vis = 1.0f;
			if (!sl->active || (sl->radiosity_flags & want_flag) == 0u)
				continue;
			ndotl = N[0] * sl->dir[0] + N[1] * sl->dir[1] + N[2] * sl->dir[2];
			if (ndotl <= 0.0f)
			{
				if (!is_indoor)
				{
					float b = sl->power * opts->bounce_strength * 0.10f * sky_vis;
					rad_r += sl->color[0] * b;
					rad_g += sl->color[1] * b;
					rad_b += sl->color[2] * b;
				}
				continue;
			}
			if (allow_collision_rays && opts->use_collision_rays)
			{
				static float const s_pcf[5][2] = {
					{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f }
				};
				int n_sun = (q == 2) ? 5 : ((q == 1) ? 3 : 1);
				float spread = lm_clampf(sl->angular_radius, 0.020f, 0.45f);
				float su[3], sv[3];
				real_point3d ro;
				int ri, unoccluded = 0;
				float lbias = 0.03f + 0.04f * (1.0f - lm_clampf(ndotl, 0.0f, 1.0f));
				ro.x = P[0] + N[0] * lbias;
				ro.y = P[1] + N[1] * lbias;
				ro.z = P[2] + N[2] * lbias;
				lm_build_ortho_basis(sl->dir, su, sv);
				for (ri = 0; ri < n_sun; ri++)
				{
					real_vector3d rv;
					struct collision_result hit;
					float rx = sl->dir[0] + (su[0] * s_pcf[ri][0] + sv[0] * s_pcf[ri][1]) * spread;
					float ry = sl->dir[1] + (su[1] * s_pcf[ri][0] + sv[1] * s_pcf[ri][1]) * spread;
					float rz = sl->dir[2] + (su[2] * s_pcf[ri][0] + sv[2] * s_pcf[ri][1]) * spread;
					float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
					if (rlen > 0.0001f) { rx /= rlen; ry /= rlen; rz /= rlen; }
					rv.i = rx * sl->test_distance;
					rv.j = ry * sl->test_distance;
					rv.k = rz * sl->test_distance;
					if (!collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
						unoccluded++;
				}
				vis = (float)unoccluded / (float)n_sun;
			}
			{
				float bterm = opts->bounce_strength * (1.0f - vis) * (0.35f + 0.65f * sky_vis);
				float contrib = ndotl * sl->power * (vis + bterm);
				rad_r += sl->color[0] * contrib;
				rad_g += sl->color[1] * contrib;
				rad_b += sl->color[2] * contrib;
			}
		}
	}
	else if (sun_ndotl > 0.0f && opts->sun_intensity > 0.001f)
	{
		float vis = 1.0f;
		if (allow_collision_rays && opts->use_collision_rays)
		{
			static float const s_pcf[5][2] = {
				{ 0.0f, 0.0f }, { 0.032f, 0.0f }, { -0.032f, 0.0f }, { 0.0f, 0.032f }, { 0.0f, -0.032f }
			};
			int n_sun = (q == 2) ? 5 : ((q == 1) ? 3 : 1);
			float su[3], sv[3];
			real_point3d ro;
			int ri, unoccluded = 0;
			float lbias = 0.03f + 0.04f * (1.0f - lm_clampf(sun_ndotl, 0.0f, 1.0f));
			ro.x = P[0] + N[0] * lbias;
			ro.y = P[1] + N[1] * lbias;
			ro.z = P[2] + N[2] * lbias;
			lm_build_ortho_basis(sdir, su, sv);
			for (ri = 0; ri < n_sun; ri++)
			{
				real_vector3d rv;
				struct collision_result hit;
				float rx = sdir[0] + su[0] * s_pcf[ri][0] + sv[0] * s_pcf[ri][1];
				float ry = sdir[1] + su[1] * s_pcf[ri][0] + sv[1] * s_pcf[ri][1];
				float rz = sdir[2] + su[2] * s_pcf[ri][0] + sv[2] * s_pcf[ri][1];
				float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
				if (rlen > 0.0001f) { rx /= rlen; ry /= rlen; rz /= rlen; }
				rv.i = rx * 400.0f;
				rv.j = ry * 400.0f;
				rv.k = rz * 400.0f;
				if (!collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
					unoccluded++;
			}
			vis = (float)unoccluded / (float)n_sun;
		}
		{
			float contrib = sun_ndotl * opts->sun_intensity * (vis + opts->bounce_strength * (1.0f - vis));
			rad_r += opts->sun_color[0] * contrib;
			rad_g += opts->sun_color[1] * contrib;
			rad_b += opts->sun_color[2] * contrib;
		}
	}

	/* Dynamic user-placed Bake Lights */
	for (li = 0; li < light_count; li++)
	{
		struct openforge_bake_light const *lt = &lights[li];
		float lx, ly, lz, dist, dist2, invd, ndotl, atten, vis = 1.0f;

		if (!lt->active || lt->intensity <= 0.001f)
			continue;
		if (lt->type == OPENFORGE_LIGHT_DIRECTIONAL)
		{
			float dlen = sqrtf(lt->dir[0] * lt->dir[0] + lt->dir[1] * lt->dir[1] + lt->dir[2] * lt->dir[2]);
			float dx = dlen > 0.0001f ? (-lt->dir[0] / dlen) : 0.0f;
			float dy = dlen > 0.0001f ? (-lt->dir[1] / dlen) : 0.0f;
			float dz = dlen > 0.0001f ? (-lt->dir[2] / dlen) : 1.0f;
			float dvis = 1.0f;
			ndotl = N[0] * dx + N[1] * dy + N[2] * dz;
			if (ndotl <= 0.0f) continue;
			if (allow_collision_rays && opts->use_collision_rays && lt->cast_shadows)
			{
				real_point3d ro;
				real_vector3d rv;
				struct collision_result hit;
				float lbias = 0.03f + 0.04f * (1.0f - lm_clampf(ndotl, 0.0f, 1.0f));
				ro.x = P[0] + N[0] * lbias;
				ro.y = P[1] + N[1] * lbias;
				ro.z = P[2] + N[2] * lbias;
				rv.i = dx * 400.0f;
				rv.j = dy * 400.0f;
				rv.k = dz * 400.0f;
				if (collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
					dvis = 0.0f;
			}
			{
				float dterm = lt->intensity * ndotl * (dvis + opts->bounce_strength * 0.25f * (1.0f - dvis));
				rad_r += lt->color[0] * dterm;
				rad_g += lt->color[1] * dterm;
				rad_b += lt->color[2] * dterm;
			}
			continue;
		}

		lx = lt->pos[0] - P[0];
		ly = lt->pos[1] - P[1];
		lz = lt->pos[2] - P[2];
		dist2 = lx * lx + ly * ly + lz * lz;
		if (lt->radius <= 0.05f || dist2 >= lt->radius * lt->radius)
			continue;
		dist = sqrtf(dist2);
		invd = dist > 0.0001f ? (1.0f / dist) : 1.0f;
		lx *= invd;
		ly *= invd;
		lz *= invd;
		ndotl = N[0] * lx + N[1] * ly + N[2] * lz;
		if (ndotl <= 0.0f)
			continue;

		{
			float qf = 1.0f - (dist2 / (lt->radius * lt->radius));
			float inv_sq = 1.0f / (1.0f + dist2 / fmaxf(0.06f * lt->radius * lt->radius, 0.5f));
			atten = qf * qf * inv_sq * ndotl * lt->intensity;
		}
		if (lt->type == OPENFORGE_LIGHT_SPOT)
		{
			float dlen = sqrtf(lt->dir[0] * lt->dir[0] + lt->dir[1] * lt->dir[1] + lt->dir[2] * lt->dir[2]);
			float sdx = dlen > 0.0001f ? (lt->dir[0] / dlen) : 0.0f;
			float sdy = dlen > 0.0001f ? (lt->dir[1] / dlen) : 0.0f;
			float sdz = dlen > 0.0001f ? (lt->dir[2] / dlen) : -1.0f;
			float spot_cos = -(lx * sdx + ly * sdy + lz * sdz);
			float cmin = lm_clampf(lt->cone_cos, 0.05f, 0.985f);
			float cmax = lm_clampf(cmin + (1.0f - cmin) * 0.35f, cmin + 0.015f, 0.999f);
			if (spot_cos <= cmin)
				continue;
			if (spot_cos < cmax)
			{
				float t = (spot_cos - cmin) / (cmax - cmin);
				atten *= t * t * (3.0f - 2.0f * t);
			}
		}

		if (allow_collision_rays && opts->use_collision_rays && lt->cast_shadows && dist > 0.12f)
		{
			real_point3d ro;
			float lbias = 0.025f + 0.035f * (1.0f - lm_clampf(ndotl, 0.0f, 1.0f));
			float srad = lt->source_radius > 0.0f ? lt->source_radius : 0.0f;
			ro.x = P[0] + N[0] * lbias;
			ro.y = P[1] + N[1] * lbias;
			ro.z = P[2] + N[2] * lbias;
			if (q > 0 && srad > 0.01f)
			{
				static float const s_lpcf[3][2] = { { 0.0f, 0.0f }, { 0.85f, 0.0f }, { -0.85f, 0.5f } };
				float lvec[3], lu[3], lv[3];
				float sr = srad < dist * 0.25f ? srad : dist * 0.25f;
				int unocc = 0, ri;
				lvec[0] = lx; lvec[1] = ly; lvec[2] = lz;
				lm_build_ortho_basis(lvec, lu, lv);
				for (ri = 0; ri < 3; ri++)
				{
					real_vector3d rv;
					struct collision_result hit;
					rv.i = (lt->pos[0] + (lu[0] * s_lpcf[ri][0] + lv[0] * s_lpcf[ri][1]) * sr - ro.x) * 0.98f;
					rv.j = (lt->pos[1] + (lu[1] * s_lpcf[ri][0] + lv[1] * s_lpcf[ri][1]) * sr - ro.y) * 0.98f;
					rv.k = (lt->pos[2] + (lu[2] * s_lpcf[ri][0] + lv[2] * s_lpcf[ri][1]) * sr - ro.z) * 0.98f;
					if (!collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
						unocc++;
				}
				vis = (float)unocc / 3.0f;
			}
			else
			{
				real_vector3d rv;
				struct collision_result hit;
				rv.i = (lt->pos[0] - ro.x) * 0.98f;
				rv.j = (lt->pos[1] - ro.y) * 0.98f;
				rv.k = (lt->pos[2] - ro.z) * 0.98f;
				if (collision_test_vector(col_flags, &ro, &rv, NONE, &hit))
					vis = 0.0f;
			}
		}

		atten *= (vis + opts->bounce_strength * 0.25f * (1.0f - vis));
		rad_r += lt->color[0] * atten;
		rad_g += lt->color[1] * atten;
		rad_b += lt->color[2] * atten;
	}

	out_rgb[0] = lm_soft_knee(rad_r);
	out_rgb[1] = lm_soft_knee(rad_g);
	out_rgb[2] = lm_soft_knee(rad_b);
}

static float lm_edge_fn(float ax, float ay, float bx, float by, float cx, float cy)
{
	return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

static void lm_read_env_vertex_pos_norm(
	struct structure_material const *mat,
	int v_idx,
	float out_p[3],
	float out_n[3])
{
	/* Uncompressed environment vertex: 56 bytes (pos 0..11, normal 12..23) */
	if (mat->uncompressed_vertex_data.size >= (long)(v_idx + 1) * 56 &&
		mat->uncompressed_vertex_data.address)
	{
		uint8_t const *v = (uint8_t const *)mat->uncompressed_vertex_data.address + (size_t)v_idx * 56u;
		out_p[0] = lm_rf32(v + 0);
		out_p[1] = lm_rf32(v + 4);
		out_p[2] = lm_rf32(v + 8);
		out_n[0] = lm_rf32(v + 12);
		out_n[1] = lm_rf32(v + 16);
		out_n[2] = lm_rf32(v + 20);
		return;
	}
	/* Compressed Xbox environment vertex: 32 bytes (pos 0..11, packed 11:11:10 normal at +12) */
	if (mat->compressed_vertex_data.size >= (long)(v_idx + 1) * 32 &&
		mat->compressed_vertex_data.address)
	{
		uint8_t const *v = (uint8_t const *)mat->compressed_vertex_data.address + (size_t)v_idx * 32u;
		uint32_t pn = lm_r32(v + 12);
		int32_t sx = (int32_t)(pn << 21) >> 21;
		int32_t sy = (int32_t)((pn >> 11) << 21) >> 21;
		int32_t sz = (int32_t)((pn >> 22) << 22) >> 22;
		out_p[0] = lm_rf32(v + 0);
		out_p[1] = lm_rf32(v + 4);
		out_p[2] = lm_rf32(v + 8);
		out_n[0] = (float)sx / 1023.0f;
		out_n[1] = (float)sy / 1023.0f;
		out_n[2] = (float)sz / 511.0f;
		return;
	}
	out_p[0] = out_p[1] = out_p[2] = 0.0f;
	out_n[0] = 0.0f; out_n[1] = 0.0f; out_n[2] = 1.0f;
}

static void lm_read_lm_vertex_uv(
	struct structure_material const *mat,
	int env_count,
	int v_idx,
	float out_uv[2])
{
	long env_bytes = (long)env_count * 56L;
	long comp_env_bytes = (long)env_count * 32L;

	/* Uncompressed lightmap vertex: 20 bytes after env vertices (normal 0..11, u 12..15, v 16..19) */
	if (mat->uncompressed_vertex_data.size >= env_bytes + (long)(v_idx + 1) * 20L &&
		mat->uncompressed_vertex_data.address)
	{
		uint8_t const *lv = (uint8_t const *)mat->uncompressed_vertex_data.address +
			(size_t)env_bytes + (size_t)v_idx * 20u;
		out_uv[0] = lm_rf32(lv + 12);
		out_uv[1] = lm_rf32(lv + 16);
		return;
	}
	/* Compressed Xbox lightmap vertex: 8 bytes (packed normal +4B, int16 UV +4..+7) */
	if (mat->compressed_vertex_data.size >= comp_env_bytes + (long)(v_idx + 1) * 8L &&
		mat->compressed_vertex_data.address)
	{
		uint8_t const *lv = (uint8_t const *)mat->compressed_vertex_data.address +
			(size_t)comp_env_bytes + (size_t)v_idx * 8u;
		int16_t su = (int16_t)lm_r16(lv + 4);
		int16_t sv = (int16_t)lm_r16(lv + 6);
		out_uv[0] = (float)su / 32767.0f;
		out_uv[1] = (float)sv / 32767.0f;
		return;
	}
	out_uv[0] = 0.0f;
	out_uv[1] = 0.0f;
}

static int lm_compact_lights(
	struct openforge_bake_light const *src,
	int src_count,
	struct openforge_bake_light *dst,
	int max_dst)
{
	int i, cnt = 0;
	for (i = 0; i < src_count && cnt < max_dst; i++)
	{
		if (src && src[i].active && src[i].intensity > 0.001f)
			dst[cnt++] = src[i];
	}
	return cnt;
}

/* ---------- Indoor/Outdoor Surface Classifier & GPU Compute Helpers */

static void lm_ensure_surface_indoor_mask(struct structure_bsp *sbsp)
{
	long nsurf, li;
	uint8_t *seen_out;
	uint8_t *seen_in;
	uint8_t *indoor;

	if (!sbsp || sbsp->surfaces.count <= 0)
		return;
	if (s_lm_cache.surf_indoor &&
		s_lm_cache.surf_indoor_bsp == (long)global_structure_bsp_index &&
		s_lm_cache.surf_indoor_count == sbsp->surfaces.count)
	{
		return;
	}

	free(s_lm_cache.surf_indoor);
	s_lm_cache.surf_indoor = NULL;
	s_lm_cache.surf_indoor_count = 0;
	s_lm_cache.surf_indoor_bsp = (long)global_structure_bsp_index;

	nsurf = sbsp->surfaces.count;
	indoor = (uint8_t *)calloc((size_t)nsurf, 1u);
	seen_out = (uint8_t *)calloc((size_t)nsurf, 1u);
	seen_in = (uint8_t *)calloc((size_t)nsurf, 1u);
	if (!indoor || !seen_out || !seen_in)
	{
		free(indoor);
		free(seen_out);
		free(seen_in);
		return;
	}

	for (li = 0; li < sbsp->leaves.count; li++)
	{
		struct structure_leaf const *lf = TAG_BLOCK_GET_ELEMENT(&sbsp->leaves, li, struct structure_leaf);
		struct structure_cluster const *cl;
		int is_out;
		long ri;
		if (!lf || lf->cluster_index < 0 || lf->cluster_index >= sbsp->clusters.count)
			continue;
		cl = TAG_BLOCK_GET_ELEMENT(&sbsp->clusters, lf->cluster_index, struct structure_cluster);
		if (!cl)
			continue;
		is_out = (cl->sky_index != NONE) ? 1 : 0;
		for (ri = 0; ri < (long)lf->surface_reference_count; ri++)
		{
			long sr_idx = lf->first_surface_reference_index + ri;
			int32_t s_id;
			if (sr_idx < 0 || sr_idx >= sbsp->surface_references.count || !sbsp->surface_references.address)
				continue;
			s_id = lm_rs32((uint8_t const *)sbsp->surface_references.address + (size_t)sr_idx * 8u);
			if (s_id < 0 || s_id >= nsurf)
				continue;
			if (is_out) seen_out[s_id] = 1;
			else        seen_in[s_id] = 1;
		}
	}

	{
		long s;
		for (s = 0; s < nsurf; s++)
			indoor[s] = (seen_in[s] && !seen_out[s]) ? 1u : 0u;
	}
	free(seen_out);
	free(seen_in);
	s_lm_cache.surf_indoor = indoor;
	s_lm_cache.surf_indoor_count = nsurf;
}

static uint64_t lm_fnv1a64_bytes(uint64_t h, void const *data, size_t n)
{
	uint8_t const *p = (uint8_t const *)data;
	size_t i;
	for (i = 0; i < n; i++)
	{
		h ^= (uint64_t)p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static int lm_is_forge_editor_marker_object(long obj_index)
{
	int32_t i;
	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		if (!inst->active || inst->object_index != obj_index)
			continue;
		return (inst->group_tag != 'scen' && inst->group_tag != 'mach' && inst->group_tag != 'ctrl') ? 1 : 0;
	}
	return 0;
}

static uint64_t lm_compute_scene_geom_hash(struct structure_bsp *sbsp)
{
	uint64_t h = 14695981039346656037ULL;
	uint32_t bvh_ver = 0x4D455349u; /* "MESI": stock + placed mesh-triangle BVH */
	long bsp_idx = (long)global_structure_bsp_index;
	long surf_cnt = sbsp ? sbsp->surfaces.count : 0;
	struct object_iterator it;
	struct object_datum const *obj;

	h = lm_fnv1a64_bytes(h, &bvh_ver, sizeof(bvh_ver));
	h = lm_fnv1a64_bytes(h, &bsp_idx, sizeof(bsp_idx));
	h = lm_fnv1a64_bytes(h, &surf_cnt, sizeof(surf_cnt));
	object_iterator_new(&it, _object_mask_scenery | _object_mask_machine | _object_mask_control, 0);
	while ((obj = (struct object_datum const *)object_iterator_next(&it)) != NULL)
	{
		if (it.index == g_forge.grabbed_object_index)
			continue;
		if (TEST_FLAG(obj->object.flags, _object_invisible_bit) ||
			TEST_FLAG(obj->object.flags, _object_outside_of_map_bit))
			continue;
		if (lm_is_forge_editor_marker_object(it.index))
			continue;
		h = lm_fnv1a64_bytes(h, &obj->definition_index, sizeof(obj->definition_index));
		h = lm_fnv1a64_bytes(h, &obj->object.position, sizeof(obj->object.position));
		h = lm_fnv1a64_bytes(h, &obj->object.forward, sizeof(obj->object.forward));
		h = lm_fnv1a64_bytes(h, &obj->object.up, sizeof(obj->object.up));
		h = lm_fnv1a64_bytes(h, &obj->object.scale, sizeof(obj->object.scale));
		h = lm_fnv1a64_bytes(h, obj->object.region_permutations, sizeof(obj->object.region_permutations));
	}
	return h;
}

struct of_lm_tri_vec
{
	struct of_bvh_tri *data;
	int count;
	int cap;
};

static int lm_tri_vec_reserve(struct of_lm_tri_vec *v, int needed)
{
	int ncap;
	struct of_bvh_tri *nbuf;
	if (!v)
		return 0;
	if (needed <= v->cap)
		return 1;
	ncap = v->cap > 0 ? v->cap : 1024;
	while (ncap < needed)
	{
		if (ncap > 0x1FFFFFFF / 2)
		{
			ncap = needed;
			break;
		}
		ncap *= 2;
	}
	nbuf = (struct of_bvh_tri *)realloc(v->data, (size_t)ncap * sizeof(*nbuf));
	if (!nbuf)
		return 0;
	v->data = nbuf;
	v->cap = ncap;
	return 1;
}

static int lm_tri_vec_push_color(
	struct of_lm_tri_vec *v,
	float const a[3],
	float const b[3],
	float const c[3],
	float cr,
	float cg,
	float cb)
{
	float e1x = b[0] - a[0], e1y = b[1] - a[1], e1z = b[2] - a[2];
	float e2x = c[0] - a[0], e2y = c[1] - a[1], e2z = c[2] - a[2];
	float cx = e1y * e2z - e1z * e2y;
	float cy = e1z * e2x - e1x * e2z;
	float cz = e1x * e2y - e1y * e2x;
	struct of_bvh_tri *t;

	if ((cx * cx + cy * cy + cz * cz) < 1.0e-10f)
		return 1; /* skip degenerate zero-area tri without aborting */
	if (!lm_tri_vec_reserve(v, v->count + 1))
		return 0;
	t = &v->data[v->count++];
	t->v0[0] = a[0]; t->v0[1] = a[1]; t->v0[2] = a[2]; t->v0[3] = cr;
	t->e1[0] = e1x;  t->e1[1] = e1y;  t->e1[2] = e1z;  t->e1[3] = cg;
	t->e2[0] = e2x;  t->e2[1] = e2y;  t->e2[2] = e2z;  t->e2[3] = cb;
	return 1;
}

static int lm_tri_vec_push(
	struct of_lm_tri_vec *v,
	float const a[3],
	float const b[3],
	float const c[3])
{
	return lm_tri_vec_push_color(v, a, b, c, 0.44f, 0.44f, 0.44f);
}

static void lm_append_proxy_box_tris_vec(
	struct of_lm_tri_vec *vec,
	float const center[3],
	float const fwd[3],
	float const up[3],
	float half_ext)
{
	static int const k_box_idx[12][3] = {
		{0, 1, 2}, {0, 2, 3}, /* bottom (-z) */
		{4, 6, 5}, {4, 7, 6}, /* top (+z) */
		{0, 4, 5}, {0, 5, 1}, /* -y */
		{1, 5, 6}, {1, 6, 2}, /* +x */
		{2, 6, 7}, {2, 7, 3}, /* +y */
		{3, 7, 4}, {3, 4, 0}  /* -x */
	};
	float side[3];
	float slen;
	float corners[8][3];
	int i;

	side[0] = up[1] * fwd[2] - up[2] * fwd[1];
	side[1] = up[2] * fwd[0] - up[0] * fwd[2];
	side[2] = up[0] * fwd[1] - up[1] * fwd[0];
	slen = sqrtf(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
	if (slen > 0.0001f) { side[0] /= slen; side[1] /= slen; side[2] /= slen; }
	else { side[0] = 0.0f; side[1] = 1.0f; side[2] = 0.0f; }

	for (i = 0; i < 8; i++)
	{
		float sx = (i == 1 || i == 2 || i == 5 || i == 6) ? half_ext : -half_ext;
		float sy = (i == 2 || i == 3 || i == 6 || i == 7) ? half_ext : -half_ext;
		float sz = (i >= 4) ? half_ext : -half_ext;
		corners[i][0] = center[0] + fwd[0] * sx + side[0] * sy + up[0] * sz;
		corners[i][1] = center[1] + fwd[1] * sx + side[1] * sy + up[1] * sz;
		corners[i][2] = center[2] + fwd[2] * sx + side[2] * sy + up[2] * sz;
	}
	for (i = 0; i < 12; i++)
		lm_tri_vec_push(vec, corners[k_box_idx[i][0]], corners[k_box_idx[i][1]], corners[k_box_idx[i][2]]);
}

struct lm_model_emit_ctx
{
	struct of_lm_tri_vec *vec;
	float const *wpos;
	int vertex_count;
	int added;
	int max_add;
};

static int lm_emit_model_tri_cb(int i0, int i1, int i2, void *user)
{
	struct lm_model_emit_ctx *ctx = (struct lm_model_emit_ctx *)user;
	float const *a;
	float const *b;
	float const *c;
	int prev_cnt;

	if (!ctx || !ctx->wpos || ctx->added >= ctx->max_add)
		return 0;
	if (i0 < 0 || i1 < 0 || i2 < 0 ||
		i0 >= ctx->vertex_count || i1 >= ctx->vertex_count || i2 >= ctx->vertex_count)
		return 1;
	a = ctx->wpos + (size_t)i0 * 3u;
	b = ctx->wpos + (size_t)i1 * 3u;
	c = ctx->wpos + (size_t)i2 * 3u;
	prev_cnt = ctx->vec->count;
	if (!lm_tri_vec_push(ctx->vec, a, b, c))
		return 0;
	if (ctx->vec->count > prev_cnt)
		ctx->added++;
	return (ctx->added < ctx->max_add) ? 1 : 0;
}

static int lm_append_object_model_tris(
	struct object_datum const *obj,
	long obj_index,
	struct of_lm_tri_vec *vec,
	int max_obj_tris)
{
	struct object_definition const *odef;
	struct model const *model;
	real_matrix4x3 const *node_mats;
	short region_count;
	short r;
	int obj_tris_added = 0;

	if (!obj || !vec || max_obj_tris <= 0 || obj->definition_index == NONE)
		return 0;
	odef = object_definition_get(obj->definition_index);
	if (!odef || odef->object.model.index == NONE)
		return 0;
	model = model_definition_get(odef->object.model.index);
	if (!model || model->nodes.count <= 0 || model->regions.count <= 0 || model->geometries.count <= 0)
		return 0;
	if (obj->object.node_matrices.offset <= 0 ||
		obj->object.node_matrices.size < (short)(model->nodes.count * (long)sizeof(real_matrix4x3)))
		return 0;
	node_mats = object_get_node_matrices(obj_index);
	if (!node_mats)
		return 0;

	region_count = (short)MIN(model->regions.count, MAXIMUM_REGIONS_PER_OBJECT);
	for (r = 0; r < region_count && obj_tris_added < max_obj_tris; r++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r, struct model_region);
		char perm_idx = obj->object.region_permutations[r];
		struct model_region_permutation const *perm;
		short geom_idx = NONE;
		int lvl;
		struct of_lm_model_geometry const *geom;
		long part_idx;

		if (!region || perm_idx == NONE || !VALID_INDEX(perm_idx, region->permutations.count))
			continue;
		perm = TAG_BLOCK_GET_ELEMENT(&region->permutations, perm_idx, struct model_region_permutation);
		if (!perm)
			continue;

		/* Pick highest exterior detail LOD (cutoff <= 1000px), falling back to highest present LOD */
		for (lvl = 4; lvl >= 0; lvl--)
		{
			short gi = perm->geometry_indices[lvl];
			if (gi != NONE && VALID_INDEX(gi, model->geometries.count) &&
				model->detail_cutoff_pixels[lvl] <= 1000.0f)
			{
				geom_idx = gi;
				break;
			}
		}
		if (geom_idx == NONE)
		{
			for (lvl = 4; lvl >= 0; lvl--)
			{
				short gi = perm->geometry_indices[lvl];
				if (gi != NONE && VALID_INDEX(gi, model->geometries.count))
				{
					geom_idx = gi;
					break;
				}
			}
		}
		if (geom_idx == NONE)
			continue;

		geom = TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_idx, struct of_lm_model_geometry);
		if (!geom || geom->parts.count <= 0 || !geom->parts.address)
			continue;

		for (part_idx = 0; part_idx < geom->parts.count && obj_tris_added < max_obj_tris; part_idx++)
		{
			struct of_lm_model_geometry_part const *part = TAG_BLOCK_GET_ELEMENT(
				&geom->parts, part_idx, struct of_lm_model_geometry_part);
			int vcount, is_strip, index_count, vi;
			float *wpos;
			byte const *pal_nodes = NULL;
			short pal_cnt = 0;
			void const *vb_data = NULL;
			void const *ib_data = NULL;
			struct lm_model_emit_ctx emit_ctx;

			if (!part || TEST_FLAG(part->flags, OF_LM_PART_STRIPPED_BIT))
				continue;

			if (VALID_INDEX(part->shader_index, model->shaders.count))
			{
				struct of_lm_model_shader_ref const *sref = TAG_BLOCK_GET_ELEMENT(
					&model->shaders, part->shader_index, struct of_lm_model_shader_ref);
				struct shader const *sh = (sref && sref->shader.index != NONE)
					? shader_definition_get(sref->shader.index)
					: NULL;
				if (!sh || !shader_type_is_valid_for_model(sh->base.type) ||
					shader_type_is_transparent(sh->base.type))
					continue;
				if (sh->base.type == OF_LM_SHADER_TYPE_MODEL)
				{
					struct of_lm_shader_model_def const *sm = (struct of_lm_shader_model_def const *)sh;
					if (TEST_FLAG(sm->flags, OF_LM_SHADER_MODEL_ALPHA_DECAL_BIT))
						continue;
				}
			}

			if (part->vertex_buffer.hardware_format)
			{
				BYTE *locked_v = NULL;
				IDirect3DVertexBuffer8_Lock(
					(D3DVertexBuffer *)part->vertex_buffer.hardware_format, 0, 0, &locked_v, D3DLOCK_READONLY);
				IDirect3DVertexBuffer8_Unlock((D3DVertexBuffer *)part->vertex_buffer.hardware_format);
				vb_data = locked_v;
			}
			if (!vb_data)
				vb_data = part->vertex_buffer.base_address;

			if (part->triangle_buffer.hardware_format)
			{
				BYTE *locked_i = NULL;
				IDirect3DIndexBuffer8_Lock(
					(D3DIndexBuffer *)part->triangle_buffer.hardware_format, 0, 0, &locked_i, D3DLOCK_READONLY);
				IDirect3DIndexBuffer8_Unlock((D3DIndexBuffer *)part->triangle_buffer.hardware_format);
				ib_data = locked_i;
			}
			if (!ib_data)
				ib_data = part->triangle_buffer.base_address;

			if (!vb_data || part->vertex_buffer.count <= 0 ||
				part->vertex_buffer.count > 65535 ||
				!ib_data || part->triangle_buffer.count <= 0)
				continue;
			if (part->vertex_buffer.type != _rasterizer_vertex_type_model_compressed &&
				part->vertex_buffer.type != _rasterizer_vertex_type_model_uncompressed)
				continue;
			if (part->triangle_buffer.type != _triangle_buffer_type_triangles &&
				part->triangle_buffer.type != _triangle_buffer_type_precompiled_strip)
				continue;

			vcount = (int)part->vertex_buffer.count;
			wpos = (float *)malloc((size_t)vcount * 3u * sizeof(float));
			if (!wpos)
				continue;

			pal_cnt = custom_edition_part_palette(&part->vertex_buffer, &pal_nodes);
			for (vi = 0; vi < vcount; vi++)
			{
				real_point3d lp, wp0, wp1;
				int n0 = 0, n1 = 0;
				float w0 = 1.0f, w1 = 0.0f;

				if (part->vertex_buffer.type == _rasterizer_vertex_type_model_compressed)
				{
					struct model_vertex_compressed const *cv =
						(struct model_vertex_compressed const *)vb_data + vi;
					lp = cv->position;
					n0 = (int)(cv->nodes[0] / 3);
					n1 = (int)(cv->nodes[1] / 3);
					w0 = lm_clampf((float)cv->node_weight * (1.0f / 32767.0f), 0.0f, 1.0f);
					w1 = 1.0f - w0;
				}
				else
				{
					struct model_vertex_uncompressed const *uv =
						(struct model_vertex_uncompressed const *)vb_data + vi;
					lp = uv->position;
					n0 = (int)uv->nodes[0];
					n1 = (int)uv->nodes[1];
					w0 = lm_clampf(uv->node_weights[0], 0.0f, 1.0f);
					w1 = lm_clampf(uv->node_weights[1], 0.0f, 1.0f);
				}

				if (pal_cnt > 0 && pal_nodes)
				{
					n0 = (n0 >= 0 && n0 < (int)pal_cnt) ? (int)pal_nodes[n0] : 0;
					n1 = (n1 >= 0 && n1 < (int)pal_cnt) ? (int)pal_nodes[n1] : 0;
				}
				if (!VALID_INDEX(n0, model->nodes.count))
					n0 = 0;
				if (!VALID_INDEX(n1, model->nodes.count))
					n1 = n0;

				matrix4x3_transform_point(&node_mats[n0], &lp, &wp0);
				if (w1 > 0.001f && n1 != n0)
				{
					matrix4x3_transform_point(&node_mats[n1], &lp, &wp1);
					wpos[vi * 3 + 0] = wp0.x * w0 + wp1.x * w1;
					wpos[vi * 3 + 1] = wp0.y * w0 + wp1.y * w1;
					wpos[vi * 3 + 2] = wp0.z * w0 + wp1.z * w1;
				}
				else
				{
					wpos[vi * 3 + 0] = wp0.x;
					wpos[vi * 3 + 1] = wp0.y;
					wpos[vi * 3 + 2] = wp0.z;
				}
			}

			is_strip = (part->triangle_buffer.type == _triangle_buffer_type_precompiled_strip) ? 1 : 0;
			index_count = is_strip
				? (int)part->triangle_buffer.count + 2
				: (int)part->triangle_buffer.count * 3;
			emit_ctx.vec = vec;
			emit_ctx.wpos = wpos;
			emit_ctx.vertex_count = vcount;
			emit_ctx.added = 0;
			emit_ctx.max_add = max_obj_tris - obj_tris_added;
			of_decode_tri_indices(
				(uint16_t const *)ib_data,
				index_count,
				is_strip,
				vcount,
				emit_ctx.max_add,
				lm_emit_model_tri_cb,
				&emit_ctx);
			obj_tris_added += emit_ctx.added;
			free(wpos);
		}
	}
	return obj_tris_added;
}

static int lm_ensure_gpu_scene(struct structure_bsp *sbsp)
{
	uint64_t geom_hash;
	int bsp_cap = 0, bsp_tris = 0;
	int mesh_objs = 0, mesh_tris = 0, proxy_objs = 0;
	int lmi, mi;
	struct object_iterator it;
	struct object_datum *obj;
	struct of_lm_tri_vec vec;
	struct of_bvh_node *nodes = NULL;
	int node_count = 0;
	int ok = 0;

	if (!sbsp || !openforge_lightmap_gpu_available())
		return 0;

	geom_hash = lm_compute_scene_geom_hash(sbsp);
	if (openforge_lightmap_gpu_has_scene(geom_hash))
		return 1;

	for (lmi = 0; lmi < sbsp->lightmaps.count; lmi++)
	{
		struct structure_lightmap const *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, lmi, struct structure_lightmap);
		if (!lm || lm->bitmap_index < 0)
			continue;
		for (mi = 0; mi < lm->materials.count; mi++)
		{
			struct structure_material const *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
			if (mat && mat->surface_count > 0)
				bsp_cap += (int)mat->surface_count;
		}
	}

	memset(&vec, 0, sizeof(vec));
	if (bsp_cap > 0 && !lm_tri_vec_reserve(&vec, bsp_cap + 256))
		return 0;

	for (lmi = 0; lmi < sbsp->lightmaps.count; lmi++)
	{
		struct structure_lightmap const *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, lmi, struct structure_lightmap);
		if (!lm || lm->bitmap_index < 0)
			continue;
		for (mi = 0; mi < lm->materials.count; mi++)
		{
			struct structure_material const *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
			struct shader const *sh;
			float cr = 0.48f, cg = 0.46f, cb = 0.44f;
			int si;
			if (!mat || mat->surface_count <= 0)
				continue;
			sh = (mat->shader.index != NONE) ? shader_definition_get(mat->shader.index) : NULL;
			if (sh)
			{
				struct shader_radiosity_properties const *rp = &sh->base.radiosity;
				float em_sum = rp->color_of_emitted_light.red + rp->color_of_emitted_light.green + rp->color_of_emitted_light.blue;
				float tn_sum = rp->tint_color.red + rp->tint_color.green + rp->tint_color.blue;
				if (rp->power > 0.05f && em_sum > 0.01f)
				{
					/* Negative RGB encodes emissive BSP light panels for 1-bounce GPU radiosity */
					float pwr = lm_clampf(rp->power, 0.05f, 6.0f);
					cr = -lm_clampf(rp->color_of_emitted_light.red, 0.0f, 2.0f) * pwr;
					cg = -lm_clampf(rp->color_of_emitted_light.green, 0.0f, 2.0f) * pwr;
					cb = -lm_clampf(rp->color_of_emitted_light.blue, 0.0f, 2.0f) * pwr;
				}
				else if (tn_sum > 0.02f)
				{
					cr = lm_clampf(rp->tint_color.red, 0.08f, 0.92f);
					cg = lm_clampf(rp->tint_color.green, 0.08f, 0.92f);
					cb = lm_clampf(rp->tint_color.blue, 0.08f, 0.92f);
				}
			}
			for (si = 0; si < mat->surface_count; si++)
			{
				long surf_idx = mat->first_surface_index + si;
				struct structure_surface const *sf;
				float p[3][3], n_dummy[3];
				int k, prev_c;
				if (surf_idx < 0 || surf_idx >= sbsp->surfaces.count)
					continue;
				sf = TAG_BLOCK_GET_ELEMENT(&sbsp->surfaces, surf_idx, struct structure_surface);
				if (!sf)
					continue;
				for (k = 0; k < 3; k++)
				{
					uint16_t vi = sf->vertex_indices[k];
					if (vi >= (uint16_t)mat->vertices.count)
						break;
					lm_read_env_vertex_pos_norm(mat, vi, p[k], n_dummy);
				}
				if (k < 3)
					continue;
				prev_c = vec.count;
				if (lm_tri_vec_push_color(&vec, p[0], p[1], p[2], cr, cg, cb) && vec.count > prev_c)
					bsp_tris++;
			}
		}
	}

	object_iterator_new(&it, _object_mask_scenery | _object_mask_machine | _object_mask_control | _object_mask_light_fixture, 0);
	while ((obj = (struct object_datum *)object_iterator_next(&it)) != NULL)
	{
		int added = 0;
		if (it.index == g_forge.grabbed_object_index)
			continue;
		if (TEST_FLAG(obj->object.flags, _object_invisible_bit) ||
			TEST_FLAG(obj->object.flags, _object_outside_of_map_bit))
			continue;
		if (lm_is_forge_editor_marker_object(it.index))
			continue;

		if (mesh_tris < OF_LM_MAX_TOTAL_DYN_TRIS)
		{
			int cap_left = OF_LM_MAX_TOTAL_DYN_TRIS - mesh_tris;
			int obj_cap = (cap_left < OF_LM_MAX_OBJ_TRIS) ? cap_left : OF_LM_MAX_OBJ_TRIS;
			added = lm_append_object_model_tris(obj, it.index, &vec, obj_cap);
		}
		if (added > 0)
		{
			mesh_objs++;
			mesh_tris += added;
		}
		else if (obj->object.bounding_sphere_radius > 0.10f && proxy_objs < 2000)
		{
			float center[3], fwd[3], up[3], rad;
			center[0] = obj->object.bounding_sphere_center.x;
			center[1] = obj->object.bounding_sphere_center.y;
			center[2] = obj->object.bounding_sphere_center.z;
			fwd[0] = obj->object.forward.i; fwd[1] = obj->object.forward.j; fwd[2] = obj->object.forward.k;
			up[0] = obj->object.up.i; up[1] = obj->object.up.j; up[2] = obj->object.up.k;
			rad = lm_clampf(obj->object.bounding_sphere_radius * 0.72f, 0.15f, 12.0f);
			lm_append_proxy_box_tris_vec(&vec, center, fwd, up, rad);
			proxy_objs++;
		}
	}

	if (vec.count > 0 && of_bvh_build(vec.data, vec.count, &nodes, &node_count))
	{
		ok = openforge_lightmap_gpu_upload_scene(geom_hash, vec.data, vec.count, nodes, node_count);
		error(
			_error_silent,
			"openforge-lightmap: GPU BVH built (bsp_tris=%d mesh_objs=%d mesh_tris=%d proxy_objs=%d total_tris=%d nodes=%d)",
			bsp_tris, mesh_objs, mesh_tris, proxy_objs, vec.count, node_count);
		free(nodes);
	}
	free(vec.data);
	return ok;
}

static int lm_ensure_gpu_page_gbuffer(struct structure_bsp *sbsp, int bitmap_index, int w, int h, struct of_lm_page_cache *pc)
{
	size_t n_pix;
	float *pos_cov, *nrm_pad, *orig_rgb;
	uint8_t *exact_cov;
	int lmi, mi, i, ok = 0;

	if (!sbsp || bitmap_index < 0 || !pc || !pc->orig_rgba)
		return 0;
	if (pc->has_bounds && openforge_lightmap_gpu_has_page_gbuffer(s_lm_cache.bsp_tag_index, bitmap_index, w, h))
		return 1;

	lm_ensure_surface_indoor_mask(sbsp);
	pc->has_bounds = 0;
	n_pix = (size_t)w * (size_t)h;
	pos_cov = (float *)calloc(n_pix * 4u, sizeof(float));
	nrm_pad = (float *)calloc(n_pix * 4u, sizeof(float));
	orig_rgb = (float *)calloc(n_pix * 4u, sizeof(float));
	exact_cov = (uint8_t *)calloc(n_pix, 1u);
	if (!pos_cov || !nrm_pad || !orig_rgb || !exact_cov)
	{
		free(pos_cov);
		free(nrm_pad);
		free(orig_rgb);
		free(exact_cov);
		return 0;
	}

	for (i = 0; i < (int)n_pix; i++)
	{
		orig_rgb[i * 4 + 0] = (float)pc->orig_rgba[i * 4 + 0] / 255.0f;
		orig_rgb[i * 4 + 1] = (float)pc->orig_rgba[i * 4 + 1] / 255.0f;
		orig_rgb[i * 4 + 2] = (float)pc->orig_rgba[i * 4 + 2] / 255.0f;
		orig_rgb[i * 4 + 3] = 1.0f;
		nrm_pad[i * 4 + 2] = 1.0f;
	}

	for (lmi = 0; lmi < sbsp->lightmaps.count; lmi++)
	{
		struct structure_lightmap const *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, lmi, struct structure_lightmap);
		if (!lm || lm->bitmap_index != bitmap_index)
			continue;
		for (mi = 0; mi < lm->materials.count; mi++)
		{
			struct structure_material const *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
			int si;
			if (!mat || mat->surface_count <= 0)
				continue;
			for (si = 0; si < mat->surface_count; si++)
			{
				long surf_idx = mat->first_surface_index + si;
				struct structure_surface const *sf;
				float p[3][3], nrm[3][3], uv[3][2];
				float sx[3], sy[3], area, inv_area;
				int min_x, max_x, min_y, max_y, px, py, k;
				int is_in;

				if (surf_idx < 0 || surf_idx >= sbsp->surfaces.count)
					continue;
				sf = TAG_BLOCK_GET_ELEMENT(&sbsp->surfaces, surf_idx, struct structure_surface);
				if (!sf)
					continue;
				is_in = (s_lm_cache.surf_indoor && surf_idx < s_lm_cache.surf_indoor_count &&
					s_lm_cache.surf_indoor[surf_idx]) ? 1 : 0;

				for (k = 0; k < 3; k++)
				{
					uint16_t vi = sf->vertex_indices[k];
					if (vi >= (uint16_t)mat->vertices.count)
						break;
					lm_read_env_vertex_pos_norm(mat, vi, p[k], nrm[k]);
					lm_read_lm_vertex_uv(mat, (int)mat->vertices.count, vi, uv[k]);
					sx[k] = uv[k][0] * (float)w;
					sy[k] = uv[k][1] * (float)h;
				}
				if (k < 3)
					continue;

				area = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
				if (fabsf(area) < 0.05f)
					continue;
				inv_area = 1.0f / area;

				min_x = (int)floorf(lm_clampf(fminf(sx[0], fminf(sx[1], sx[2])) - 0.5f, 0.0f, (float)(w - 1)));
				max_x = (int)ceilf(lm_clampf(fmaxf(sx[0], fmaxf(sx[1], sx[2])) + 0.5f, 0.0f, (float)(w - 1)));
				min_y = (int)floorf(lm_clampf(fminf(sy[0], fminf(sy[1], sy[2])) - 0.5f, 0.0f, (float)(h - 1)));
				max_y = (int)ceilf(lm_clampf(fmaxf(sy[0], fmaxf(sy[1], sy[2])) + 0.5f, 0.0f, (float)(h - 1)));

				for (py = min_y; py <= max_y; py++)
				{
					for (px = min_x; px <= max_x; px++)
					{
						float cx = (float)px + 0.5f, cy = (float)py + 0.5f;
						float w0, w1, w2;
						float wp[3], wn[3], nl;
						int pidx = py * w + px;
						int is_exact;
						w0 = lm_edge_fn(sx[1], sy[1], sx[2], sy[2], cx, cy) * inv_area;
						w1 = lm_edge_fn(sx[2], sy[2], sx[0], sy[0], cx, cy) * inv_area;
						w2 = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], cx, cy) * inv_area;
						if (w0 < -0.15f || w1 < -0.15f || w2 < -0.15f)
							continue;
						is_exact = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ? 1 : 0;
						if (exact_cov[pidx] || (pos_cov[pidx * 4 + 3] > 0.5f && !is_exact))
							continue;
						w0 = lm_clampf(w0, 0.0f, 1.0f);
						w1 = lm_clampf(w1, 0.0f, 1.0f);
						w2 = lm_clampf(w2, 0.0f, 1.0f);
						{
							float wsum = w0 + w1 + w2;
							if (wsum > 0.0001f) { w0 /= wsum; w1 /= wsum; w2 /= wsum; }
						}
						for (k = 0; k < 3; k++)
						{
							wp[k] = p[0][k] * w0 + p[1][k] * w1 + p[2][k] * w2;
							wn[k] = nrm[0][k] * w0 + nrm[1][k] * w1 + nrm[2][k] * w2;
						}
						nl = sqrtf(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
						if (nl > 0.0001f) { wn[0] /= nl; wn[1] /= nl; wn[2] /= nl; }
						else { wn[0] = 0.0f; wn[1] = 0.0f; wn[2] = 1.0f; }

						if (is_exact) exact_cov[pidx] = 1u;
						if (!pc->has_bounds)
						{
							pc->has_bounds = 1;
							pc->bmin[0] = pc->bmax[0] = wp[0];
							pc->bmin[1] = pc->bmax[1] = wp[1];
							pc->bmin[2] = pc->bmax[2] = wp[2];
						}
						else
						{
							if (wp[0] < pc->bmin[0]) pc->bmin[0] = wp[0];
							if (wp[1] < pc->bmin[1]) pc->bmin[1] = wp[1];
							if (wp[2] < pc->bmin[2]) pc->bmin[2] = wp[2];
							if (wp[0] > pc->bmax[0]) pc->bmax[0] = wp[0];
							if (wp[1] > pc->bmax[1]) pc->bmax[1] = wp[1];
							if (wp[2] > pc->bmax[2]) pc->bmax[2] = wp[2];
						}
						pos_cov[pidx * 4 + 0] = wp[0];
						pos_cov[pidx * 4 + 1] = wp[1];
						pos_cov[pidx * 4 + 2] = wp[2];
						pos_cov[pidx * 4 + 3] = is_in ? 2.0f : 1.0f;
						nrm_pad[pidx * 4 + 0] = wn[0];
						nrm_pad[pidx * 4 + 1] = wn[1];
						nrm_pad[pidx * 4 + 2] = wn[2];
						nrm_pad[pidx * 4 + 3] = 0.0f;
					}
				}
			}
		}
	}

	ok = openforge_lightmap_gpu_upload_page_gbuffer(
		s_lm_cache.bsp_tag_index, bitmap_index, w, h, pos_cov, nrm_pad, orig_rgb);
	free(pos_cov);
	free(nrm_pad);
	free(orig_rgb);
	free(exact_cov);
	return ok;
}

static void lm_fill_gpu_params(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	int w,
	int h,
	struct of_gpu_bake_params *out)
{
	int i, sl_cnt = 0, bl_cnt = 0;
	memset(out, 0, sizeof(*out));

	out->indoor_ambient[0] = opts->sky_rad.indoor_ambient_color[0];
	out->indoor_ambient[1] = opts->sky_rad.indoor_ambient_color[1];
	out->indoor_ambient[2] = opts->sky_rad.indoor_ambient_color[2];
	out->indoor_ambient[3] = opts->sky_rad.indoor_ambient_power;

	out->outdoor_ambient[0] = opts->sky_rad.outdoor_ambient_color[0];
	out->outdoor_ambient[1] = opts->sky_rad.outdoor_ambient_color[1];
	out->outdoor_ambient[2] = opts->sky_rad.outdoor_ambient_color[2];
	out->outdoor_ambient[3] = opts->sky_rad.outdoor_ambient_power;

	out->sky_top[0] = opts->sky_top[0];
	out->sky_top[1] = opts->sky_top[1];
	out->sky_top[2] = opts->sky_top[2];
	out->sky_ground[0] = opts->sky_ground[0];
	out->sky_ground[1] = opts->sky_ground[1];
	out->sky_ground[2] = opts->sky_ground[2];

	out->sun_dir_int[0] = opts->sun_dir[0];
	out->sun_dir_int[1] = opts->sun_dir[1];
	out->sun_dir_int[2] = opts->sun_dir[2];
	out->sun_dir_int[3] = opts->sun_intensity;

	out->sun_color_blend[0] = opts->sun_color[0];
	out->sun_color_blend[1] = opts->sun_color[1];
	out->sun_color_blend[2] = opts->sun_color[2];
	out->sun_color_blend[3] = lm_clampf(opts->blend, 0.0f, 1.0f);

	out->scalars0[0] = opts->bounce_strength;
	out->scalars0[1] = opts->sky_ao_strength;
	out->scalars0[2] = opts->keep_interior_lamps;
	out->scalars0[3] = (opts->use_sky_radiosity && opts->sky_rad.valid) ? 1.0f : 0.0f;

	if (opts->use_sky_radiosity && opts->sky_rad.valid)
	{
		sl_cnt = opts->sky_rad.light_count;
		if (sl_cnt > OF_GPU_LM_MAX_SKY_LIGHTS)
			sl_cnt = OF_GPU_LM_MAX_SKY_LIGHTS;
		for (i = 0; i < sl_cnt; i++)
		{
			struct openforge_sky_light_desc const *s = &opts->sky_rad.lights[i];
			out->sky_lights[i].dir_angrad[0] = s->dir[0];
			out->sky_lights[i].dir_angrad[1] = s->dir[1];
			out->sky_lights[i].dir_angrad[2] = s->dir[2];
			out->sky_lights[i].dir_angrad[3] = s->angular_radius;
			out->sky_lights[i].color_power[0] = s->color[0];
			out->sky_lights[i].color_power[1] = s->color[1];
			out->sky_lights[i].color_power[2] = s->color[2];
			out->sky_lights[i].color_power[3] = s->active ? s->power : 0.0f;
			out->sky_lights[i].flags_dist[0] = (float)s->radiosity_flags;
			out->sky_lights[i].flags_dist[1] = s->test_distance;
		}
	}

	for (i = 0; i < light_count && bl_cnt < OF_GPU_LM_MAX_BAKE_LIGHTS; i++)
	{
		struct openforge_bake_light const *b = &lights[i];
		float dlen, dx, dy, dz, cmin, inner_cos, srad;
		if (!b || !b->active || b->intensity <= 0.001f)
			continue;
		dlen = sqrtf(b->dir[0] * b->dir[0] + b->dir[1] * b->dir[1] + b->dir[2] * b->dir[2]);
		if (dlen > 0.0001f)
		{
			dx = b->dir[0] / dlen;
			dy = b->dir[1] / dlen;
			dz = b->dir[2] / dlen;
		}
		else
		{
			dx = 0.0f;
			dy = 0.0f;
			dz = -1.0f;
		}
		cmin = lm_clampf(b->cone_cos, 0.05f, 0.985f);
		inner_cos = lm_clampf(cmin + (1.0f - cmin) * 0.35f, cmin + 0.015f, 0.999f);
		srad = b->source_radius >= 0.0f ? b->source_radius : 0.35f;
		out->bake_lights[bl_cnt].pos_radius[0] = b->pos[0];
		out->bake_lights[bl_cnt].pos_radius[1] = b->pos[1];
		out->bake_lights[bl_cnt].pos_radius[2] = b->pos[2];
		out->bake_lights[bl_cnt].pos_radius[3] = b->radius;
		out->bake_lights[bl_cnt].dir_cone[0] = dx;
		out->bake_lights[bl_cnt].dir_cone[1] = dy;
		out->bake_lights[bl_cnt].dir_cone[2] = dz;
		out->bake_lights[bl_cnt].dir_cone[3] = cmin;
		out->bake_lights[bl_cnt].color_intensity[0] = b->color[0];
		out->bake_lights[bl_cnt].color_intensity[1] = b->color[1];
		out->bake_lights[bl_cnt].color_intensity[2] = b->color[2];
		out->bake_lights[bl_cnt].color_intensity[3] = b->intensity;
		out->bake_lights[bl_cnt].meta[0] = (float)b->type;
		out->bake_lights[bl_cnt].meta[1] = b->cast_shadows ? 1.0f : 0.0f;
		out->bake_lights[bl_cnt].meta[2] = inner_cos;
		out->bake_lights[bl_cnt].meta[3] = srad;
		bl_cnt++;
	}

	out->counts0[0] = (float)opts->quality_preset;
	out->counts0[1] = opts->use_collision_rays ? 1.0f : 0.0f;
	out->counts0[2] = (float)sl_cnt;
	out->counts0[3] = (float)bl_cnt;

	out->post0[0] = (float)opts->denoise_passes;
	out->post0[1] = (float)opts->uv_dilation_px;
	out->post0[2] = (float)w;
	out->post0[3] = (float)h;
}

static void lm_rebake_single_bsp_lightmap(
	struct structure_bsp *sbsp,
	int lmi,
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	int try_gpu,
	uint8_t *io_page_done)
{
	struct structure_lightmap const *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, lmi, struct structure_lightmap);
	struct of_lm_page_cache *pc;
	uint8_t *cov = NULL;
	float *accum = NULL;
	int w, h, n_pix, bm_idx, li, mi, i;

	if (!lm || lm->bitmap_index < 0 || lm->bitmap_index >= s_lm_cache.page_count)
		return;
	bm_idx = lm->bitmap_index;
	if (io_page_done && bm_idx < OF_LM_MAX_PAGES)
	{
		if (io_page_done[bm_idx])
			return;
		io_page_done[bm_idx] = 1u;
	}
	pc = &s_lm_cache.pages[bm_idx];
	if (!pc->valid || !pc->orig_rgba)
		return;

	w = pc->width;
	h = pc->height;
	n_pix = w * h;
	if (!pc->rebake_rgba)
	{
		pc->rebake_rgba = (uint8_t *)malloc((size_t)n_pix * 4u);
		if (!pc->rebake_rgba)
			return;
	}

	/* GPU compute fast path: reuse persistent BVH2 + per-page UV G-buffer */
	if (try_gpu && !opts->force_cpu && lm_ensure_gpu_page_gbuffer(sbsp, bm_idx, w, h, pc))
	{
		struct of_gpu_bake_params *gparams = (struct of_gpu_bake_params *)malloc(sizeof(*gparams));
		if (gparams)
		{
			int gpu_ok;
			lm_fill_gpu_params(opts, lights, light_count, w, h, gparams);
			gpu_ok = openforge_lightmap_gpu_rebake_page(bm_idx, gparams, pc->rebake_rgba);
			free(gparams);
			if (gpu_ok)
			{
				pc->has_rebake = 1;
				return;
			}
		}
	}

	lm_ensure_surface_indoor_mask(sbsp);
	memcpy(pc->rebake_rgba, pc->orig_rgba, (size_t)n_pix * 4u);
	cov = (uint8_t *)calloc((size_t)n_pix, 1u);
	accum = (float *)calloc((size_t)n_pix * 3u, sizeof(float));
	if (!cov || !accum)
	{
		free(cov);
		free(accum);
		return;
	}

	for (li = 0; li < sbsp->lightmaps.count; li++)
	{
		struct structure_lightmap const *lm_it = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, li, struct structure_lightmap);
		if (!lm_it || lm_it->bitmap_index != bm_idx)
			continue;
		for (mi = 0; mi < lm_it->materials.count; mi++)
		{
			struct structure_material const *mat = TAG_BLOCK_GET_ELEMENT(&lm_it->materials, mi, struct structure_material);
			int si;
			if (!mat || mat->surface_count <= 0)
				continue;
			for (si = 0; si < mat->surface_count; si++)
			{
				long surf_idx = mat->first_surface_index + si;
				struct structure_surface const *sf;
				float p[3][3], nrm[3][3], uv[3][2];
				float sx[3], sy[3], area, inv_area;
				int min_x, max_x, min_y, max_y, px, py, k;

				if (surf_idx < 0 || surf_idx >= sbsp->surfaces.count)
					continue;
				sf = TAG_BLOCK_GET_ELEMENT(&sbsp->surfaces, surf_idx, struct structure_surface);
				if (!sf)
					continue;
				for (k = 0; k < 3; k++)
				{
					uint16_t vi = sf->vertex_indices[k];
					if (vi >= (uint16_t)mat->vertices.count)
						break;
					lm_read_env_vertex_pos_norm(mat, vi, p[k], nrm[k]);
					lm_read_lm_vertex_uv(mat, (int)mat->vertices.count, vi, uv[k]);
					sx[k] = uv[k][0] * (float)w;
					sy[k] = uv[k][1] * (float)h;
				}
				if (k < 3)
					continue;

				area = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
				if (fabsf(area) < 0.05f)
					continue;
				inv_area = 1.0f / area;

				min_x = (int)floorf(lm_clampf(fminf(sx[0], fminf(sx[1], sx[2])) - 0.5f, 0.0f, (float)(w - 1)));
				max_x = (int)ceilf(lm_clampf(fmaxf(sx[0], fmaxf(sx[1], sx[2])) + 0.5f, 0.0f, (float)(w - 1)));
				min_y = (int)floorf(lm_clampf(fminf(sy[0], fminf(sy[1], sy[2])) - 0.5f, 0.0f, (float)(h - 1)));
				max_y = (int)ceilf(lm_clampf(fmaxf(sy[0], fmaxf(sy[1], sy[2])) + 0.5f, 0.0f, (float)(h - 1)));

				for (py = min_y; py <= max_y; py++)
				{
					for (px = min_x; px <= max_x; px++)
					{
						float cx = (float)px + 0.5f;
						float cy = (float)py + 0.5f;
						float w0, w1, w2;
						float world_p[3], world_n[3], rgb[3], orig_rgb[3];
						int pidx = py * w + px;
						int is_exact;
						w0 = lm_edge_fn(sx[1], sy[1], sx[2], sy[2], cx, cy) * inv_area;
						w1 = lm_edge_fn(sx[2], sy[2], sx[0], sy[0], cx, cy) * inv_area;
						w2 = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], cx, cy) * inv_area;
						if (w0 < -0.15f || w1 < -0.15f || w2 < -0.15f)
							continue;
						is_exact = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ? 1 : 0;
						if (cov[pidx] >= 2u || (cov[pidx] && !is_exact))
							continue;
						w0 = lm_clampf(w0, 0.0f, 1.0f);
						w1 = lm_clampf(w1, 0.0f, 1.0f);
						w2 = lm_clampf(w2, 0.0f, 1.0f);
						{
							float wsum = w0 + w1 + w2;
							if (wsum > 0.0001f) { w0 /= wsum; w1 /= wsum; w2 /= wsum; }
						}
						for (k = 0; k < 3; k++)
						{
							world_p[k] = p[0][k] * w0 + p[1][k] * w1 + p[2][k] * w2;
							world_n[k] = nrm[0][k] * w0 + nrm[1][k] * w1 + nrm[2][k] * w2;
						}
						{
							float nl = sqrtf(world_n[0] * world_n[0] + world_n[1] * world_n[1] + world_n[2] * world_n[2]);
							if (nl > 0.0001f) { world_n[0] /= nl; world_n[1] /= nl; world_n[2] /= nl; }
						}
						if (!pc->has_bounds)
						{
							pc->has_bounds = 1;
							pc->bmin[0] = pc->bmax[0] = world_p[0];
							pc->bmin[1] = pc->bmax[1] = world_p[1];
							pc->bmin[2] = pc->bmax[2] = world_p[2];
						}
						else
						{
							if (world_p[0] < pc->bmin[0]) pc->bmin[0] = world_p[0];
							if (world_p[1] < pc->bmin[1]) pc->bmin[1] = world_p[1];
							if (world_p[2] < pc->bmin[2]) pc->bmin[2] = world_p[2];
							if (world_p[0] > pc->bmax[0]) pc->bmax[0] = world_p[0];
							if (world_p[1] > pc->bmax[1]) pc->bmax[1] = world_p[1];
							if (world_p[2] > pc->bmax[2]) pc->bmax[2] = world_p[2];
						}
						orig_rgb[0] = (float)pc->orig_rgba[pidx * 4 + 0] / 255.0f;
						orig_rgb[1] = (float)pc->orig_rgba[pidx * 4 + 1] / 255.0f;
						orig_rgb[2] = (float)pc->orig_rgba[pidx * 4 + 2] / 255.0f;
						{
							int is_in = (s_lm_cache.surf_indoor && surf_idx < s_lm_cache.surf_indoor_count &&
								s_lm_cache.surf_indoor[surf_idx]) ? 1 : 0;
							lm_eval_illumination(world_p, world_n, orig_rgb, is_in, opts, lights, light_count, 1, rgb);
						}
						cov[pidx] = (uint8_t)(is_exact ? 2u : 1u);
						accum[pidx * 3 + 0] = rgb[0];
						accum[pidx * 3 + 1] = rgb[1];
						accum[pidx * 3 + 2] = rgb[2];
					}
				}
			}
		}
	}

	/* Edge-aware 3x3 bilateral denoise over covered texels */
	{
		int dn, passes = opts->denoise_passes;
		if (passes < 0) passes = 0;
		if (passes > 3) passes = 3;
		if (passes > 0)
		{
			float *tmp_a = (float *)malloc((size_t)n_pix * 3u * sizeof(float));
			if (tmp_a)
			{
				for (dn = 0; dn < passes; dn++)
				{
					int py, px;
					memcpy(tmp_a, accum, (size_t)n_pix * 3u * sizeof(float));
					for (py = 0; py < h; py++)
					{
						for (px = 0; px < w; px++)
						{
							int ci = py * w + px;
							float cr, cg, cb, sr = 0.0f, sg = 0.0f, sb = 0.0f, wsum = 0.0f;
							int dy, dx;
							if (!cov[ci]) continue;
							cr = tmp_a[ci * 3 + 0]; cg = tmp_a[ci * 3 + 1]; cb = tmp_a[ci * 3 + 2];
							for (dy = -1; dy <= 1; dy++)
							{
								int ny = py + dy;
								if (ny < 0 || ny >= h) continue;
								for (dx = -1; dx <= 1; dx++)
								{
									int nx = px + dx, ni;
									float nr, ng, nb, diff2, wt;
									if (nx < 0 || nx >= w) continue;
									ni = ny * w + nx;
									if (!cov[ni]) continue;
									nr = tmp_a[ni * 3 + 0]; ng = tmp_a[ni * 3 + 1]; nb = tmp_a[ni * 3 + 2];
									diff2 = (nr - cr) * (nr - cr) + (ng - cg) * (ng - cg) + (nb - cb) * (nb - cb);
									wt = (dx == 0 && dy == 0) ? 2.0f : expf(-diff2 * 28.0f);
									sr += nr * wt; sg += ng * wt; sb += nb * wt;
									wsum += wt;
								}
							}
							if (wsum > 0.0001f)
							{
								accum[ci * 3 + 0] = sr / wsum;
								accum[ci * 3 + 1] = sg / wsum;
								accum[ci * 3 + 2] = sb / wsum;
							}
						}
					}
				}
				free(tmp_a);
			}
		}
	}

	/* UV chart gutter dilation to prevent black bilinear/mipmap seam bleeding */
	{
		int dil = opts->uv_dilation_px;
		int it;
		if (dil < 0) dil = 0;
		if (dil > 12) dil = 12;
		if (dil > 0)
		{
			uint8_t *cov_next = (uint8_t *)malloc((size_t)n_pix);
			float *acc_next = (float *)malloc((size_t)n_pix * 3u * sizeof(float));
			if (cov_next && acc_next)
			{
				for (it = 0; it < dil; it++)
				{
					int py, px, any_filled = 0;
					memcpy(cov_next, cov, (size_t)n_pix);
					memcpy(acc_next, accum, (size_t)n_pix * 3u * sizeof(float));
					for (py = 0; py < h; py++)
					{
						for (px = 0; px < w; px++)
						{
							int ci = py * w + px;
							float sr = 0.0f, sg = 0.0f, sb = 0.0f;
							int dy, dx, cnt = 0;
							if (cov[ci]) continue;
							for (dy = -1; dy <= 1; dy++)
							{
								int ny = py + dy;
								if (ny < 0 || ny >= h) continue;
								for (dx = -1; dx <= 1; dx++)
								{
									int nx = px + dx, ni;
									if (nx < 0 || nx >= w || (dx == 0 && dy == 0)) continue;
									ni = ny * w + nx;
									if (!cov[ni]) continue;
									sr += accum[ni * 3 + 0];
									sg += accum[ni * 3 + 1];
									sb += accum[ni * 3 + 2];
									cnt++;
								}
							}
							if (cnt > 0)
							{
								cov_next[ci] = 1;
								acc_next[ci * 3 + 0] = sr / (float)cnt;
								acc_next[ci * 3 + 1] = sg / (float)cnt;
								acc_next[ci * 3 + 2] = sb / (float)cnt;
								any_filled = 1;
							}
						}
					}
					memcpy(cov, cov_next, (size_t)n_pix);
					memcpy(accum, acc_next, (size_t)n_pix * 3u * sizeof(float));
					if (!any_filled) break;
				}
			}
			free(cov_next);
			free(acc_next);
		}
	}

	/* Mix baked radiosity onto rebake_rgba */
	{
		float blend = lm_clampf(opts->blend, 0.0f, 1.0f);
		for (i = 0; i < n_pix; i++)
		{
			if (!cov[i]) continue;
			{
				float or = (float)pc->orig_rgba[i * 4 + 0] / 255.0f;
				float og = (float)pc->orig_rgba[i * 4 + 1] / 255.0f;
				float ob = (float)pc->orig_rgba[i * 4 + 2] / 255.0f;
				float nr = or * (1.0f - blend) + accum[i * 3 + 0] * blend;
				float ng = og * (1.0f - blend) + accum[i * 3 + 1] * blend;
				float nb = ob * (1.0f - blend) + accum[i * 3 + 2] * blend;
				pc->rebake_rgba[i * 4 + 0] = lm_f2u8(nr);
				pc->rebake_rgba[i * 4 + 1] = lm_f2u8(ng);
				pc->rebake_rgba[i * 4 + 2] = lm_f2u8(nb);
				pc->rebake_rgba[i * 4 + 3] = 255;
			}
		}
	}
	pc->has_rebake = 1;
	free(cov);
	free(accum);
}

int openforge_lightmap_rebake_live(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	struct openforge_bake_light clights[OPENFORGE_MAX_BAKE_LIGHTS];
	uint8_t page_done[OF_LM_MAX_PAGES];
	int clight_cnt, lmi, use_gpu;
	double t0;

	if (!opts || !sbsp || !lm_ensure_live_cache())
		return 0;

	memset(page_done, 0, sizeof(page_done));
	s_lm_cache.preview_before = 0;
	s_lm_cache.rebake_was_midnight = (opts->midnight_zero_sun ||
		(opts->blend >= 0.999f && opts->sun_intensity <= 0.001f &&
		 opts->keep_interior_lamps <= 0.001f && !opts->use_sky_radiosity)) ? 1 : 0;
	clight_cnt = lm_compact_lights(lights, light_count, clights, OPENFORGE_MAX_BAKE_LIGHTS);
	t0 = openforge_lightmap_gpu_now_ms();
	use_gpu = (!opts->force_cpu && lm_ensure_gpu_scene(sbsp)) ? 1 : 0;
	for (lmi = 0; lmi < sbsp->lightmaps.count; lmi++)
		lm_rebake_single_bsp_lightmap(sbsp, lmi, opts, clights, clight_cnt, use_gpu, page_done);

	s_lm_last_used_gpu = use_gpu;
	s_lm_last_bake_ms = openforge_lightmap_gpu_now_ms() - t0;
	return openforge_lightmap_apply_live(grade, opts);
}

static int lm_sphere_intersects_aabb(
	float const center[3],
	float radius,
	float const bmin[3],
	float const bmax[3])
{
	float d2 = 0.0f;
	int a;
	for (a = 0; a < 3; a++)
	{
		float d = 0.0f;
		if (center[a] < bmin[a]) d = bmin[a] - center[a];
		else if (center[a] > bmax[a]) d = center[a] - bmax[a];
		d2 += d * d;
	}
	return d2 <= radius * radius;
}

int openforge_lightmap_rebake_dirty_begin_ex(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade,
	float const *dirty_center,
	float dirty_radius,
	int silent)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	if (!opts || !sbsp || !lm_ensure_live_cache() || sbsp->lightmaps.count <= 0)
		return 0;
	s_lm_cache.preview_before = 0;
	s_lm_cache.rebake_was_midnight = (opts->midnight_zero_sun ||
		(opts->blend >= 0.999f && opts->sun_intensity <= 0.001f &&
		 opts->keep_interior_lamps <= 0.001f && !opts->use_sky_radiosity)) ? 1 : 0;
	memset(&s_async_rebake, 0, sizeof(s_async_rebake));
	s_async_rebake.active = 1;
	s_async_rebake.silent = silent ? 1 : 0;
	s_async_rebake.cur_lmi = 0;
	s_async_rebake.total_lmi = (int)sbsp->lightmaps.count;
	s_async_rebake.opts = *opts;
	s_async_rebake.compact_light_count = lm_compact_lights(
		lights, light_count, s_async_rebake.compact_lights, OPENFORGE_MAX_BAKE_LIGHTS);
	if (grade) s_async_rebake.grade = *grade;
	else openforge_lightmap_grade_defaults(&s_async_rebake.grade);
	if (dirty_center && dirty_radius > 0.05f)
	{
		s_async_rebake.use_dirty_sphere = 1;
		s_async_rebake.dirty_center[0] = dirty_center[0];
		s_async_rebake.dirty_center[1] = dirty_center[1];
		s_async_rebake.dirty_center[2] = dirty_center[2];
		s_async_rebake.dirty_radius = dirty_radius;
	}
	s_async_rebake.start_ms = openforge_lightmap_gpu_now_ms();
	s_async_rebake.use_gpu = (!opts->force_cpu && lm_ensure_gpu_scene(sbsp)) ? 1 : 0;
	return 1;
}

int openforge_lightmap_rebake_dirty_begin(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade,
	float const *dirty_center,
	float dirty_radius)
{
	return openforge_lightmap_rebake_dirty_begin_ex(
		opts, lights, light_count, grade, dirty_center, dirty_radius, 0);
}

int openforge_lightmap_rebake_begin(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade)
{
	return openforge_lightmap_rebake_dirty_begin(opts, lights, light_count, grade, NULL, 0.0f);
}

int openforge_lightmap_rebake_step(void)
{
	struct structure_bsp *sbsp;
	int batch, done_this_tick = 0;
	if (!s_async_rebake.active)
		return 0;
	sbsp = global_structure_bsp_get();
	if (!sbsp || !lm_ensure_live_cache() || s_async_rebake.total_lmi != (int)sbsp->lightmaps.count)
	{
		s_async_rebake.active = 0;
		return 0;
	}
	batch = s_async_rebake.use_gpu ? (s_async_rebake.silent ? 16 : 8) : 1;
	while (done_this_tick < batch && s_async_rebake.cur_lmi < s_async_rebake.total_lmi)
	{
		struct structure_lightmap const *lm = TAG_BLOCK_GET_ELEMENT(
			&sbsp->lightmaps, s_async_rebake.cur_lmi, struct structure_lightmap);
		int bm_idx = (lm && lm->bitmap_index >= 0 && lm->bitmap_index < s_lm_cache.page_count)
			? lm->bitmap_index : -1;
		int skip = 0;
		if (bm_idx >= 0 && bm_idx < OF_LM_MAX_PAGES && s_async_rebake.page_done[bm_idx])
			skip = 1;
		else if (bm_idx >= 0 && bm_idx < OF_LM_MAX_PAGES && s_async_rebake.use_dirty_sphere)
		{
			struct of_lm_page_cache const *pc = &s_lm_cache.pages[bm_idx];
			if (pc->has_rebake && pc->has_bounds &&
				!lm_sphere_intersects_aabb(
					s_async_rebake.dirty_center,
					s_async_rebake.dirty_radius + 1.0f,
					pc->bmin,
					pc->bmax))
			{
				s_async_rebake.page_done[bm_idx] = 1u;
				skip = 1;
			}
		}
		if (!skip)
		{
			lm_rebake_single_bsp_lightmap(
				sbsp, s_async_rebake.cur_lmi,
				&s_async_rebake.opts,
				s_async_rebake.compact_lights,
				s_async_rebake.compact_light_count,
				s_async_rebake.use_gpu,
				s_async_rebake.page_done);
			if (bm_idx >= 0 && bm_idx < OF_LM_MAX_PAGES)
				s_async_rebake.page_updated[bm_idx] = 1u;
			done_this_tick++;
		}
		s_async_rebake.cur_lmi++;
	}
	if (s_async_rebake.cur_lmi >= s_async_rebake.total_lmi)
	{
		extern void forge_set_status(char const *fmt, ...);
		int was_silent = s_async_rebake.silent;
		s_async_rebake.active = 0;
		s_lm_last_used_gpu = s_async_rebake.use_gpu;
		s_lm_last_bake_ms = openforge_lightmap_gpu_now_ms() - s_async_rebake.start_ms;
		openforge_lightmap_apply_page_subset(
			&s_async_rebake.grade,
			&s_async_rebake.opts,
			s_async_rebake.use_dirty_sphere ? s_async_rebake.page_updated : NULL);
		if (was_silent)
			return 3; /* silent preview finished */
		forge_set_status("%s Lightmap Re-Bake Complete (%d/%d pages in %.0f ms)",
			s_lm_last_used_gpu ? "GPU" : "CPU",
			openforge_lightmap_baked_page_count(),
			s_async_rebake.total_lmi,
			s_lm_last_bake_ms);
		return 2; /* finished */
	}
	return 1; /* more pages left */
}

int openforge_lightmap_rebake_in_progress(void)
{
	return s_async_rebake.active;
}

void openforge_lightmap_draw_progress_hud(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
	extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
	extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
	int pct;
	short bw = 360, bh = 42;
	short x0, y0, bar_w, fill_w;
	char msg[96];
	(void)win_y0;
	if (!s_async_rebake.active || s_async_rebake.silent || s_async_rebake.total_lmi <= 0)
		return;
	pct = (s_async_rebake.cur_lmi * 100) / s_async_rebake.total_lmi;
	x0 = (short)((win_x0 + win_x1 - bw) / 2);
	y0 = (short)(win_y1 - bh - 54);
	openforge_ui_draw_panel_box(x0, y0, bw, bh);
	snprintf(msg, sizeof(msg), "%s REBAKING LIGHTMAP: PAGE %d / %d (%d%%)",
		s_async_rebake.use_gpu ? "[GPU]" : "[CPU]",
		s_async_rebake.cur_lmi, s_async_rebake.total_lmi, pct);
	openforge_ui_draw_str_box(0, font_index, (short)(x0 + 10), (short)(y0 + 5), (short)(x0 + bw - 10), (short)(y0 + 21), 2, msg, 0xFFE6F4FFu);
	bar_w = (short)(bw - 24);
	fill_w = (short)((bar_w * pct) / 100);
	openforge_ui_draw_rect((short)(x0 + 12), (short)(y0 + 25), (short)(x0 + 12 + bar_w), (short)(y0 + 34), 0xD0061224u);
	if (fill_w > 0)
		openforge_ui_draw_rect((short)(x0 + 12), (short)(y0 + 25), (short)(x0 + 12 + fill_w), (short)(y0 + 34), 0xFF2896FFu);
}

int openforge_lightmap_toggle_before_after(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts)
{
	if (!lm_ensure_live_cache())
		return -1;
	s_lm_cache.preview_before = !s_lm_cache.preview_before;
	openforge_lightmap_apply_live(grade, rebake_opts);
	return s_lm_cache.preview_before;
}

int openforge_lightmap_is_showing_before(void)
{
	return s_lm_cache.preview_before;
}

int openforge_lightmap_has_edits(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts,
	struct openforge_bake_light const *lights,
	int light_count)
{
	int i;
	if (grade && grade->enabled)
		return 1;
	if (rebake_opts && rebake_opts->active)
		return 1;
	for (i = 0; i < light_count; i++)
	{
		if (lights && lights[i].active)
			return 1;
	}
	return 0;
}

/* ---------- CE v609 Offline / Map Baker Integration */

int openforge_lightmap_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts,
	struct openforge_bake_light const *lights,
	int light_count)
{
	int32_t bsp_cnt, bspi;
	uint32_t bsp_ref_addr, bsp_arr_foff;
	int use_live_cache;

	if (!out || !out->data || scnr_foff + sizeof(struct scenario) > out->size)
		return 0;
	if (!openforge_lightmap_has_edits(grade, rebake_opts, lights, light_count))
		return 1;

	bsp_cnt = lm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
	bsp_ref_addr = lm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
	if (bsp_cnt <= 0 || bsp_ref_addr < OF_CE_TAG_BASE)
		return 1;
	bsp_arr_foff = tag_data_offset + (bsp_ref_addr - OF_CE_TAG_BASE);
	use_live_cache = (s_lm_cache.initialized && s_lm_cache.page_count > 0);

	for (bspi = 0; bspi < bsp_cnt; bspi++)
	{
		uint32_t beo = bsp_arr_foff + (uint32_t)bspi * 32u;
		uint32_t bsp_foff, bsp_size, bsp_base_va, root_va, root_foff;
		uint32_t lm_bitm_handle;
		int32_t lm_bitm_idx;
		uint32_t tag_cnt;
		uint32_t bitm_foff, bd_cnt, bd_addr, bd_arr;
		int32_t pi;
		int is_mcc, cache_matches_tag = 0;
		uint32_t ext_vtx_sz = 0, ext_vtx_off = 0;

		if (beo + 32u > out->size)
			break;
		bsp_foff = lm_r32(out->data + beo + 0x00u);
		bsp_size = lm_r32(out->data + beo + 0x04u);
		bsp_base_va = lm_r32(out->data + beo + 0x08u);
		if (bsp_foff < 0x800u || bsp_size < 0x200u || (uint64_t)bsp_foff + (uint64_t)bsp_size > (uint64_t)out->size)
			continue;
		is_mcc = (lm_r32(out->data + 0x04u) == 13u && lm_r32(out->data + bsp_foff + 0x14u) == 'sbsp');
		if (is_mcc)
		{
			ext_vtx_sz = lm_r32(out->data + bsp_foff + 0x04u);
			ext_vtx_off = lm_r32(out->data + bsp_foff + 0x08u);
		}
		root_va = lm_r32(out->data + bsp_foff + 0x00u);
		if (root_va < bsp_base_va || root_va - bsp_base_va + 0x200u > bsp_size)
			continue;
		root_foff = bsp_foff + (root_va - bsp_base_va);

		lm_bitm_handle = lm_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmap_group) + 0x0Cu);
		if (lm_bitm_handle == 0xFFFFFFFFu)
			continue;
		lm_bitm_idx = (int32_t)(lm_bitm_handle & 0xFFFFu);
		tag_cnt = lm_r32(out->data + tag_data_offset + 0x0Cu);
		if (lm_bitm_idx < 0 || (uint32_t)lm_bitm_idx >= tag_cnt)
			continue;
		{
			uint32_t io = tag_data_offset + 0x28u + (uint32_t)lm_bitm_idx * 32u;
			uint32_t name_addr = lm_r32(out->data + io + 0x10u);
			uint32_t baddr = lm_r32(out->data + io + 0x14u);
			char const *target_bitm_name = NULL;
			if (baddr < OF_CE_TAG_BASE)
				continue;
			bitm_foff = tag_data_offset + (baddr - OF_CE_TAG_BASE);
			if (name_addr >= OF_CE_TAG_BASE)
			{
				uint32_t noff = tag_data_offset + (name_addr - OF_CE_TAG_BASE);
				if (noff < out->size)
				{
					size_t rem = out->size - noff;
					if (memchr(out->data + noff, '\0', rem > 260u ? 260u : rem) != NULL)
						target_bitm_name = (char const *)(out->data + noff);
				}
			}
			cache_matches_tag = (use_live_cache &&
				s_lm_cache.bitm_tag_path[0] && target_bitm_name &&
				_stricmp(target_bitm_name, s_lm_cache.bitm_tag_path) == 0 &&
				(long)bspi == s_lm_cache.bsp_tag_index);
		}
		if (bitm_foff + 0x6Cu > out->size)
			continue;
		bd_cnt = lm_r32(out->data + bitm_foff + 0x60u);
		bd_addr = lm_r32(out->data + bitm_foff + 0x64u);
		if (bd_cnt == 0 || bd_addr < OF_CE_TAG_BASE)
			continue;
		bd_arr = tag_data_offset + (bd_addr - OF_CE_TAG_BASE);

		for (pi = 0; pi < (int32_t)bd_cnt && bd_arr + (uint32_t)(pi + 1) * 48u <= out->size; pi++)
		{
			uint32_t bd_foff = bd_arr + (uint32_t)pi * 48u;
			int16_t w = (int16_t)lm_r16(out->data + bd_foff + 0x04u);
			int16_t h = (int16_t)lm_r16(out->data + bd_foff + 0x06u);
			int16_t fmt = (int16_t)lm_r16(out->data + bd_foff + 0x0Cu);
			uint16_t bflags = lm_r16(out->data + bd_foff + 0x0Eu);
			int16_t mips = (int16_t)lm_r16(out->data + bd_foff + 0x14u);
			uint32_t px_off = lm_r32(out->data + bd_foff + 0x18u);
			uint32_t px_sz = lm_r32(out->data + bd_foff + 0x1Cu);
			uint8_t *rgba = NULL, *graded = NULL, *encoded = NULL;
			uint32_t enc_sz;

			if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || (bflags & (1u << 8)) ||
				(uint64_t)px_off + (uint64_t)px_sz > (uint64_t)out->size)
				continue;

			rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
			graded = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
			if (!rgba || !graded)
			{
				free(rgba);
				free(graded);
				continue;
			}

			if (cache_matches_tag && pi < s_lm_cache.page_count &&
				s_lm_cache.pages[pi].valid &&
				s_lm_cache.pages[pi].width == w && s_lm_cache.pages[pi].height == h)
			{
				int live_rebake_ok = (rebake_opts && rebake_opts->active &&
					s_lm_cache.pages[pi].has_rebake && s_lm_cache.pages[pi].rebake_rgba &&
					(!rebake_opts->midnight_zero_sun || s_lm_cache.rebake_was_midnight)) ? 1 : 0;
				uint8_t const *src = live_rebake_ok
					? s_lm_cache.pages[pi].rebake_rgba
					: s_lm_cache.pages[pi].orig_rgba;
				memcpy(rgba, src, (size_t)w * (size_t)h * 4u);
			}
			else if (!lm_decode_bitmap_to_rgba(out->data + px_off, px_sz, w, h, fmt, (uint16_t)(bflags & ~(1u << 3)), rgba))
			{
				free(rgba);
				free(graded);
				continue;
			}

			if (rebake_opts && rebake_opts->active &&
				!(cache_matches_tag && pi < s_lm_cache.page_count &&
					s_lm_cache.pages[pi].has_rebake && s_lm_cache.pages[pi].rebake_rgba &&
					(!rebake_opts->midnight_zero_sun || s_lm_cache.rebake_was_midnight)))
			{
				/* Offline / CLI analytic rebake against CE BSP geometry */
				int32_t lms_cnt = lm_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 0u);
				uint32_t lms_va = lm_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 4u);
				int32_t surfs_cnt = lm_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, surfaces) + 0u);
				uint32_t surfs_va = lm_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, surfaces) + 4u);
				if (lms_cnt > 0 && lms_va >= bsp_base_va && surfs_cnt > 0 && surfs_va >= bsp_base_va)
				{
					uint32_t lms_foff = bsp_foff + (lms_va - bsp_base_va);
					uint32_t surfs_foff = bsp_foff + (surfs_va - bsp_base_va);
					int32_t li_idx;
					float blend = lm_clampf(rebake_opts->blend, 0.0f, 1.0f);
					size_t n_pix = (size_t)w * (size_t)h;
					uint8_t *orig_copy = (uint8_t *)malloc(n_pix * 4u);
					uint8_t *cov = (uint8_t *)calloc(n_pix, 1u);
					if (orig_copy && cov)
					{
						memcpy(orig_copy, rgba, n_pix * 4u);
						for (li_idx = 0; li_idx < lms_cnt && lms_foff + (uint32_t)(li_idx + 1) * 0x20u <= out->size; li_idx++)
						{
							uint32_t lm_foff = lms_foff + (uint32_t)li_idx * 0x20u;
							int16_t bm_i = (int16_t)lm_r16(out->data + lm_foff + 0x00u);
							int32_t mat_cnt = lm_rs32(out->data + lm_foff + 0x14u);
							uint32_t mat_va = lm_r32(out->data + lm_foff + 0x18u);
							int32_t mi;
							if (bm_i != pi || mat_cnt <= 0 || mat_va < bsp_base_va)
								continue;
							for (mi = 0; mi < mat_cnt; mi++)
							{
								uint32_t m_foff = bsp_foff + (mat_va - bsp_base_va) + (uint32_t)mi * (uint32_t)sizeof(struct structure_material);
								int32_t first_s, scnt, vc, lvc, si;
								uint32_t uv_sz = 0, uv_va = 0, uv_foff = 0;
								uint32_t vo = 0, lo = 0;
								if (m_foff + (uint32_t)sizeof(struct structure_material) > out->size) break;
								first_s = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, first_surface_index));
								scnt = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, surface_count));
								vc = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, vertices) + (uint32_t)offsetof(struct vertex_buffer, count));
								lvc = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, lightmap_vertices) + (uint32_t)offsetof(struct vertex_buffer, count));
								if (vc <= 0 || lvc <= 0)
									continue;
								if (is_mcc)
								{
									vo = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, vertices) + (uint32_t)offsetof(struct vertex_buffer, offset));
									lo = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, lightmap_vertices) + (uint32_t)offsetof(struct vertex_buffer, offset));
									if (ext_vtx_off < 0x800u ||
										(uint64_t)ext_vtx_off + (uint64_t)ext_vtx_sz > (uint64_t)out->size ||
										(uint64_t)vo + (uint64_t)vc * 56u > (uint64_t)ext_vtx_sz ||
										(uint64_t)lo + (uint64_t)lvc * 20u > (uint64_t)ext_vtx_sz)
										continue;
								}
								else
								{
									uv_sz = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, uncompressed_vertex_data) + 0u);
									uv_va = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, uncompressed_vertex_data) + 12u);
									if (uv_va < bsp_base_va || (uint64_t)uv_sz < (uint64_t)vc * 56u + (uint64_t)lvc * 20u)
										continue;
									uv_foff = bsp_foff + (uv_va - bsp_base_va);
									if ((uint64_t)uv_foff + (uint64_t)uv_sz > (uint64_t)out->size)
										continue;
								}
								for (si = 0; si < scnt; si++)
								{
									int32_t s_id = first_s + si;
									uint32_t sf_foff = surfs_foff + (uint32_t)s_id * 6u;
									float pp[3][3], nn[3][3], uvv[3][2], sx[3], sy[3], area;
									int min_x, max_x, min_y, max_y, x, y, k;
									if (s_id < 0 || s_id >= surfs_cnt || sf_foff + 6u > out->size)
										continue;
									for (k = 0; k < 3; k++)
									{
										uint16_t vi = lm_r16(out->data + sf_foff + (uint32_t)k * 2u);
										uint32_t ev, lv;
										if ((uint32_t)vi >= (uint32_t)vc || (uint32_t)vi >= (uint32_t)lvc) break;
										if (is_mcc)
										{
											ev = ext_vtx_off + vo + (uint32_t)vi * 56u;
											lv = ext_vtx_off + lo + (uint32_t)vi * 20u;
										}
										else
										{
											ev = uv_foff + (uint32_t)vi * 56u;
											lv = uv_foff + (uint32_t)vc * 56u + (uint32_t)vi * 20u;
										}
										pp[k][0] = lm_rf32(out->data + ev + 0u);
										pp[k][1] = lm_rf32(out->data + ev + 4u);
										pp[k][2] = lm_rf32(out->data + ev + 8u);
										nn[k][0] = lm_rf32(out->data + ev + 12u);
										nn[k][1] = lm_rf32(out->data + ev + 16u);
										nn[k][2] = lm_rf32(out->data + ev + 20u);
										uvv[k][0] = lm_rf32(out->data + lv + 12u);
										uvv[k][1] = lm_rf32(out->data + lv + 16u);
										sx[k] = uvv[k][0] * (float)w;
										sy[k] = uvv[k][1] * (float)h;
									}
									if (k < 3) continue;
									area = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
									if (fabsf(area) < 0.05f) continue;
									min_x = (int)floorf(lm_clampf(fminf(sx[0], fminf(sx[1], sx[2])), 0.0f, (float)(w - 1)));
									max_x = (int)ceilf(lm_clampf(fmaxf(sx[0], fmaxf(sx[1], sx[2])), 0.0f, (float)(w - 1)));
									min_y = (int)floorf(lm_clampf(fminf(sy[0], fminf(sy[1], sy[2])), 0.0f, (float)(h - 1)));
									max_y = (int)ceilf(lm_clampf(fmaxf(sy[0], fmaxf(sy[1], sy[2])), 0.0f, (float)(h - 1)));
									for (y = min_y; y <= max_y; y++)
									{
										for (x = min_x; x <= max_x; x++)
										{
											float cx = (float)x + 0.5f, cy = (float)y + 0.5f;
											float w0 = lm_edge_fn(sx[1], sy[1], sx[2], sy[2], cx, cy) / area;
											float w1 = lm_edge_fn(sx[2], sy[2], sx[0], sy[0], cx, cy) / area;
											float w2 = lm_edge_fn(sx[0], sy[0], sx[1], sy[1], cx, cy) / area;
											float wp[3], wn[3], rgb[3], nl;
											int pidx;
											if (w0 < -0.1f || w1 < -0.1f || w2 < -0.1f) continue;
											w0 = lm_clampf(w0, 0.0f, 1.0f);
											w1 = lm_clampf(w1, 0.0f, 1.0f);
											w2 = lm_clampf(w2, 0.0f, 1.0f);
											{
												float ws = w0 + w1 + w2;
												if (ws > 0.0001f) { w0 /= ws; w1 /= ws; w2 /= ws; }
											}
											for (k = 0; k < 3; k++)
											{
												wp[k] = pp[0][k] * w0 + pp[1][k] * w1 + pp[2][k] * w2;
												wn[k] = nn[0][k] * w0 + nn[1][k] * w1 + nn[2][k] * w2;
											}
											nl = sqrtf(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
											if (nl > 0.0001f) { wn[0] /= nl; wn[1] /= nl; wn[2] /= nl; }
											{
												float orig_rgb[3];
												pidx = y * w + x;
												orig_rgb[0] = (float)orig_copy[pidx * 4 + 0] / 255.0f;
												orig_rgb[1] = (float)orig_copy[pidx * 4 + 1] / 255.0f;
												orig_rgb[2] = (float)orig_copy[pidx * 4 + 2] / 255.0f;
												lm_eval_illumination(wp, wn, orig_rgb, 0, rebake_opts, lights, light_count, 0, rgb);
												cov[pidx] = 1;
												rgba[pidx * 4 + 0] = lm_f2u8(orig_rgb[0] * (1.0f - blend) + rgb[0] * blend);
												rgba[pidx * 4 + 1] = lm_f2u8(orig_rgb[1] * (1.0f - blend) + rgb[1] * blend);
												rgba[pidx * 4 + 2] = lm_f2u8(orig_rgb[2] * (1.0f - blend) + rgb[2] * blend);
											}
										}
									}
								}
							}
						}
						/* UV gutter dilation reading from snapshots so covered texel colors bleed cleanly without smearing */
						{
							int dil = rebake_opts->uv_dilation_px;
							int it;
							if (dil < 0) dil = 0;
							if (dil > 12) dil = 12;
							if (dil > 0)
							{
								uint8_t *cov_next = (uint8_t *)malloc(n_pix);
								uint8_t *rgba_prev = (uint8_t *)malloc(n_pix * 4u);
								if (cov_next && rgba_prev)
								{
									for (it = 0; it < dil; it++)
									{
										int py, px, any_filled = 0;
										memcpy(cov_next, cov, n_pix);
										memcpy(rgba_prev, rgba, n_pix * 4u);
										for (py = 0; py < h; py++)
										{
											for (px = 0; px < w; px++)
											{
												int ci = py * w + px;
												int sr = 0, sg = 0, sb = 0, cnt = 0, dy, dx;
												if (cov[ci]) continue;
												for (dy = -1; dy <= 1; dy++)
												{
													int ny = py + dy;
													if (ny < 0 || ny >= h) continue;
													for (dx = -1; dx <= 1; dx++)
													{
														int nx = px + dx, ni;
														if (nx < 0 || nx >= w || (dx == 0 && dy == 0)) continue;
														ni = ny * w + nx;
														if (!cov[ni]) continue;
														sr += (int)rgba_prev[ni * 4 + 0];
														sg += (int)rgba_prev[ni * 4 + 1];
														sb += (int)rgba_prev[ni * 4 + 2];
														cnt++;
													}
												}
												if (cnt > 0)
												{
													cov_next[ci] = 1;
													rgba[ci * 4 + 0] = (uint8_t)(sr / cnt);
													rgba[ci * 4 + 1] = (uint8_t)(sg / cnt);
													rgba[ci * 4 + 2] = (uint8_t)(sb / cnt);
													any_filled = 1;
												}
											}
										}
										memcpy(cov, cov_next, n_pix);
										if (!any_filled) break;
									}
								}
								free(cov_next);
								free(rgba_prev);
							}
						}
						/* In midnight zero-sun mode, fill any remaining uncovered texels with midnight ambient floor */
						if (rebake_opts->midnight_zero_sun ||
							(blend >= 0.999f && rebake_opts->sun_intensity <= 0.001f &&
							 rebake_opts->keep_interior_lamps <= 0.001f && !rebake_opts->use_sky_radiosity))
						{
							uint8_t fr = lm_f2u8(rebake_opts->sky_ground[0]);
							uint8_t fg = lm_f2u8(rebake_opts->sky_ground[1]);
							uint8_t fb = lm_f2u8(rebake_opts->sky_ground[2]);
							size_t ci;
							for (ci = 0; ci < n_pix; ci++)
							{
								if (!cov[ci])
								{
									rgba[ci * 4 + 0] = fr;
									rgba[ci * 4 + 1] = fg;
									rgba[ci * 4 + 2] = fb;
									rgba[ci * 4 + 3] = 255;
								}
							}
						}
					}
					free(orig_copy);
					free(cov);
				}
			}

			if (grade && grade->enabled && (grade->target_page < 0 || grade->target_page == pi))
				lm_apply_grade_buffer(rgba, graded, w, h, grade);
			else
				memcpy(graded, rgba, (size_t)w * (size_t)h * 4u);

			enc_sz = lm_total_mip_bytes(fmt, w, h, mips);
			if (enc_sz > 0)
			{
				encoded = (uint8_t *)malloc(enc_sz);
				if (encoded)
				{
					lm_encode_bitmap_with_mips(graded, w, h, fmt, (uint16_t)(bflags & ~(1u << 3)), mips, encoded, enc_sz);
					lm_w16(out->data + bd_foff + 0x0Eu, (uint16_t)(bflags & ~(1u << 3)));
					if ((uint64_t)px_off + (uint64_t)enc_sz <= (uint64_t)out->size && enc_sz <= px_sz)
					{
						memcpy(out->data + px_off, encoded, enc_sz);
					}
					else
					{
						openforge_cb_queue_raw_media(bd_foff + 0x18u, encoded, enc_sz, 32u);
						lm_w32(out->data + bd_foff + 0x1Cu, enc_sz);
					}
					free(encoded);
				}
			}
			free(rgba);
			free(graded);
		}
	}
	return 1;
}

static void lm_normalize_sun_vec(float const in_v[3], float out_v[3])
{
	float len;
	out_v[0] = in_v ? in_v[0] : 0.45f;
	out_v[1] = in_v ? in_v[1] : 0.45f;
	out_v[2] = in_v ? in_v[2] : 0.77f;
	len = sqrtf(out_v[0] * out_v[0] + out_v[1] * out_v[1] + out_v[2] * out_v[2]);
	if (len > 0.0001f)
	{
		out_v[0] /= len;
		out_v[1] /= len;
		out_v[2] /= len;
	}
	else
	{
		out_v[0] = 0.0f;
		out_v[1] = 0.0f;
		out_v[2] = 1.0f;
	}
}

static void lm_capture_orig_normals_if_needed(struct structure_bsp *sbsp)
{
	int32_t li, mi, vi, total_mats = 0, idx = 0;
	if (!sbsp) return;
	if (s_lm_cache.has_orig_normals && s_lm_cache.orig_normals_bsp == (long)global_structure_bsp_index)
		return;
	lm_free_orig_normals();

	s_lm_cache.orig_normals_bsp = (long)global_structure_bsp_index;
	s_lm_cache.orig_default_lighting_sz = sizeof(sbsp->default_lighting);
	if (s_lm_cache.orig_default_lighting_sz > sizeof(s_lm_cache.orig_default_lighting))
		s_lm_cache.orig_default_lighting_sz = sizeof(s_lm_cache.orig_default_lighting);
	memcpy(s_lm_cache.orig_default_lighting, &sbsp->default_lighting, s_lm_cache.orig_default_lighting_sz);

	for (li = 0; li < sbsp->lightmaps.count; li++)
	{
		struct structure_lightmap *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, li, struct structure_lightmap);
		if (lm) total_mats += lm->materials.count;
	}
	if (total_mats > 0)
	{
		s_lm_cache.orig_mats = (struct of_lm_mat_orig_normals *)calloc((size_t)total_mats, sizeof(*s_lm_cache.orig_mats));
		if (s_lm_cache.orig_mats)
		{
			s_lm_cache.orig_mat_count = total_mats;
			for (li = 0; li < sbsp->lightmaps.count; li++)
			{
				struct structure_lightmap *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, li, struct structure_lightmap);
				if (!lm) continue;
				for (mi = 0; mi < lm->materials.count && idx < total_mats; mi++)
				{
					struct structure_material *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
					struct of_lm_mat_orig_normals *om = &s_lm_cache.orig_mats[idx++];
					long vc, lvc;
					om->li = li;
					om->mi = mi;
					if (!mat) continue;
					vc = mat->vertices.count;
					lvc = mat->lightmap_vertices.count;
					if (vc <= 0 || lvc <= 0) continue;
					om->lvc = lvc;
					if (mat->uncompressed_vertex_data.address &&
						(uint64_t)mat->uncompressed_vertex_data.size >= (uint64_t)vc * 56u + (uint64_t)lvc * 20u)
					{
						uint8_t const *base = (uint8_t const *)mat->uncompressed_vertex_data.address + (uint64_t)vc * 56u;
						om->uncomp_nrm = (uint8_t *)malloc((size_t)lvc * 12u);
						if (om->uncomp_nrm)
						{
							for (vi = 0; vi < lvc; vi++)
								memcpy(om->uncomp_nrm + (size_t)vi * 12u, base + (uint64_t)vi * 20u, 12u);
						}
					}
					if (mat->compressed_vertex_data.address &&
						(uint64_t)mat->compressed_vertex_data.size >= (uint64_t)vc * 32u + (uint64_t)lvc * 8u)
					{
						uint8_t const *base = (uint8_t const *)mat->compressed_vertex_data.address + (uint64_t)vc * 32u;
						om->comp_nrm = (uint32_t *)malloc((size_t)lvc * sizeof(uint32_t));
						if (om->comp_nrm)
						{
							for (vi = 0; vi < lvc; vi++)
								om->comp_nrm[vi] = lm_r32(base + (uint64_t)vi * 8u);
						}
					}
				}
			}
		}
	}
	s_lm_cache.has_orig_normals = 1;
}

int openforge_lightmap_restore_dynamic_normals_live(void)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	int32_t k;

	if (!sbsp || !s_lm_cache.has_orig_normals || s_lm_cache.orig_normals_bsp != (long)global_structure_bsp_index)
		return 0;

	if (s_lm_cache.orig_default_lighting_sz > 0)
		memcpy(&sbsp->default_lighting, s_lm_cache.orig_default_lighting, s_lm_cache.orig_default_lighting_sz);
	for (k = 0; k < s_lm_cache.orig_mat_count; k++)
	{
		struct of_lm_mat_orig_normals const *om = &s_lm_cache.orig_mats[k];
		struct structure_lightmap *lm;
		struct structure_material *mat;
		long vc, lvc, vi;
		if (om->li < 0 || om->li >= sbsp->lightmaps.count) continue;
		lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, om->li, struct structure_lightmap);
		if (!lm || om->mi < 0 || om->mi >= lm->materials.count) continue;
		mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, om->mi, struct structure_material);
		if (!mat) continue;
		vc = mat->vertices.count;
		lvc = mat->lightmap_vertices.count;
		if (vc <= 0 || lvc <= 0 || lvc != om->lvc) continue;
		if (om->uncomp_nrm && mat->uncompressed_vertex_data.address &&
			(uint64_t)mat->uncompressed_vertex_data.size >= (uint64_t)vc * 56u + (uint64_t)lvc * 20u)
		{
			uint8_t *base = (uint8_t *)mat->uncompressed_vertex_data.address + (uint64_t)vc * 56u;
			for (vi = 0; vi < lvc; vi++)
				memcpy(base + (uint64_t)vi * 20u, om->uncomp_nrm + (size_t)vi * 12u, 12u);
		}
		if (om->comp_nrm && mat->compressed_vertex_data.address &&
			(uint64_t)mat->compressed_vertex_data.size >= (uint64_t)vc * 32u + (uint64_t)lvc * 8u)
		{
			uint8_t *base = (uint8_t *)mat->compressed_vertex_data.address + (uint64_t)vc * 32u;
			for (vi = 0; vi < lvc; vi++)
				lm_w32(base + (uint64_t)vi * 8u, om->comp_nrm[vi]);
		}
	}
	return 1;
}

int openforge_lightmap_reset_live(void)
{
	int i;
	s_lm_cache.preview_before = 0;
	s_async_rebake.active = 0;

	if (s_lm_cache.initialized && s_lm_cache.bsp_tag_index == (long)global_structure_bsp_index)
	{
		for (i = 0; i < s_lm_cache.page_count; i++)
		{
			struct of_lm_page_cache *pc = &s_lm_cache.pages[i];
			if (pc->valid && pc->orig_rgba)
				lm_flush_page_to_live_gpu(i, pc->orig_rgba);
			if (pc->rebake_rgba)
			{
				free(pc->rebake_rgba);
				pc->rebake_rgba = NULL;
			}
			pc->has_rebake = 0;
		}
	}

	openforge_lightmap_restore_dynamic_normals_live();
	lm_invalidate_object_lighting_cache();
	return 1;
}

int openforge_lightmap_baked_page_count(void)
{
	int i, cnt = 0;
	if (!s_lm_cache.initialized)
		return 0;
	for (i = 0; i < s_lm_cache.page_count; i++)
	{
		if (s_lm_cache.pages[i].valid && s_lm_cache.pages[i].has_rebake)
			cnt++;
	}
	return cnt;
}

int openforge_lightmap_sync_dynamic_normals_live(
	float const sun_dir[3],
	float const sun_color[3],
	float const ambient_color[3],
	float const shadow_color[3],
	float shadow_strength)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	float dir_toward[3];
	real_vector3d nvec;
	uint32_t packed_n;
	int32_t li, mi, vi;

	if (!sbsp)
		return 0;

	lm_capture_orig_normals_if_needed(sbsp);
	lm_normalize_sun_vec(sun_dir, dir_toward);
	nvec.i = dir_toward[0];
	nvec.j = dir_toward[1];
	nvec.k = dir_toward[2];
	packed_n = (uint32_t)compress_real_vector3d_to_int32_clamp(&nvec);

	/* Sync default_lighting (distant_lights[0].direction = FROM sun = -dir_toward) */
	if (ambient_color)
	{
		sbsp->default_lighting.ambient_color.red = ambient_color[0];
		sbsp->default_lighting.ambient_color.green = ambient_color[1];
		sbsp->default_lighting.ambient_color.blue = ambient_color[2];
	}
	if (sbsp->default_lighting.distant_light_count > 0)
	{
		int dl_i;
		int zero_sun = (sun_color && (sun_color[0] + sun_color[1] + sun_color[2]) <= 0.0001f) ? 1 : 0;
		sbsp->default_lighting.distant_lights[0].direction.i = -dir_toward[0];
		sbsp->default_lighting.distant_lights[0].direction.j = -dir_toward[1];
		sbsp->default_lighting.distant_lights[0].direction.k = -dir_toward[2];
		if (sun_color)
		{
			sbsp->default_lighting.distant_lights[0].color.red = sun_color[0];
			sbsp->default_lighting.distant_lights[0].color.green = sun_color[1];
			sbsp->default_lighting.distant_lights[0].color.blue = sun_color[2];
		}
		if (zero_sun)
		{
			for (dl_i = 1; dl_i < sbsp->default_lighting.distant_light_count && dl_i < 2; dl_i++)
			{
				sbsp->default_lighting.distant_lights[dl_i].color.red = 0.0f;
				sbsp->default_lighting.distant_lights[dl_i].color.green = 0.0f;
				sbsp->default_lighting.distant_lights[dl_i].color.blue = 0.0f;
			}
		}
	}
	if (shadow_color)
	{
		float ss = lm_clampf(shadow_strength, 0.0f, 1.0f);
		sbsp->default_lighting.shadow_color.red = shadow_color[0] * ss;
		sbsp->default_lighting.shadow_color.green = shadow_color[1] * ss;
		sbsp->default_lighting.shadow_color.blue = shadow_color[2] * ss;
		sbsp->default_lighting.shadow_vector.i = -dir_toward[0];
		sbsp->default_lighting.shadow_vector.j = -dir_toward[1];
		sbsp->default_lighting.shadow_vector.k = -dir_toward[2];
	}

	/* Update radiosity normal on every BSP material lightmap vertex so dynamic objects
	   standing over terrain cast shadows matching sun azimuth/elevation (object_lights.c) */
	for (li = 0; li < sbsp->lightmaps.count; li++)
	{
		struct structure_lightmap *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, li, struct structure_lightmap);
		if (!lm) continue;
		for (mi = 0; mi < lm->materials.count; mi++)
		{
			struct structure_material *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
			long vc, lvc;
			if (!mat) continue;
			vc = mat->vertices.count;
			lvc = mat->lightmap_vertices.count;
			if (vc <= 0 || lvc <= 0) continue;

			if (mat->uncompressed_vertex_data.address &&
				(uint64_t)mat->uncompressed_vertex_data.size >= (uint64_t)vc * 56u + (uint64_t)lvc * 20u)
			{
				uint8_t *base = (uint8_t *)mat->uncompressed_vertex_data.address + (uint64_t)vc * 56u;
				for (vi = 0; vi < lvc; vi++)
				{
					uint8_t *lv = base + (uint64_t)vi * 20u;
					lm_wf32(lv + 0u, dir_toward[0]);
					lm_wf32(lv + 4u, dir_toward[1]);
					lm_wf32(lv + 8u, dir_toward[2]);
				}
			}
			if (mat->compressed_vertex_data.address &&
				(uint64_t)mat->compressed_vertex_data.size >= (uint64_t)vc * 32u + (uint64_t)lvc * 8u)
			{
				uint8_t *base = (uint8_t *)mat->compressed_vertex_data.address + (uint64_t)vc * 32u;
				for (vi = 0; vi < lvc; vi++)
					lm_w32(base + (uint64_t)vi * 8u, packed_n);
			}
		}
	}
	return 1;
}

int openforge_lightmap_sync_dynamic_normals_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	float const sun_dir[3],
	float const sun_color[3],
	float const ambient_color[3],
	float const shadow_color[3],
	float shadow_strength)
{
	int32_t bsp_cnt, bspi;
	uint32_t bsp_ref_addr, bsp_arr_foff;
	float dir_toward[3];
	real_vector3d nvec;
	uint32_t packed_n;

	if (!out || !out->data || scnr_foff + sizeof(struct scenario) > out->size)
		return 0;

	lm_normalize_sun_vec(sun_dir, dir_toward);
	nvec.i = dir_toward[0];
	nvec.j = dir_toward[1];
	nvec.k = dir_toward[2];
	packed_n = (uint32_t)compress_real_vector3d_to_int32_clamp(&nvec);

	(void)tag_data_offset;
	bsp_cnt = lm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
	bsp_ref_addr = lm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
	if (bsp_cnt <= 0 || bsp_ref_addr < OF_CE_TAG_BASE)
		return 1;
	bsp_arr_foff = tag_data_offset + (bsp_ref_addr - OF_CE_TAG_BASE);

	for (bspi = 0; bspi < bsp_cnt; bspi++)
	{
		uint32_t beo = bsp_arr_foff + (uint32_t)bspi * 32u;
		uint32_t bsp_foff, bsp_size, bsp_base_va, root_va, root_foff;
		int32_t lms_cnt, li_idx;
		uint32_t lms_va, lms_foff;
		if (beo + 32u > out->size) break;
		bsp_foff = lm_r32(out->data + beo + 0x00u);
		bsp_size = lm_r32(out->data + beo + 0x04u);
		bsp_base_va = lm_r32(out->data + beo + 0x08u);
		if (bsp_foff < 0x800u || bsp_size < 0x200u || bsp_foff + bsp_size > out->size) continue;
		root_va = lm_r32(out->data + bsp_foff + 0x00u);
		if (root_va < bsp_base_va || root_va - bsp_base_va + sizeof(struct structure_bsp) > bsp_size) continue;
		root_foff = bsp_foff + (root_va - bsp_base_va);

		/* Update CE sbsp->default_lighting */
		{
			uint32_t dl = root_foff + (uint32_t)offsetof(struct structure_bsp, default_lighting);
			if (ambient_color)
			{
				lm_wf32(out->data + dl + 0x00u, ambient_color[0]);
				lm_wf32(out->data + dl + 0x04u, ambient_color[1]);
				lm_wf32(out->data + dl + 0x08u, ambient_color[2]);
			}
			if ((int16_t)lm_r16(out->data + dl + (uint32_t)offsetof(struct render_lighting, distant_light_count)) > 0)
			{
				int16_t dl_cnt = (int16_t)lm_r16(out->data + dl + (uint32_t)offsetof(struct render_lighting, distant_light_count));
				int zero_sun = (sun_color && (sun_color[0] + sun_color[1] + sun_color[2]) <= 0.0001f) ? 1 : 0;
				if (sun_color)
				{
					lm_wf32(out->data + dl + 0x10u, sun_color[0]);
					lm_wf32(out->data + dl + 0x14u, sun_color[1]);
					lm_wf32(out->data + dl + 0x18u, sun_color[2]);
				}
				lm_wf32(out->data + dl + 0x1Cu, -dir_toward[0]);
				lm_wf32(out->data + dl + 0x20u, -dir_toward[1]);
				lm_wf32(out->data + dl + 0x24u, -dir_toward[2]);
				if (zero_sun && dl_cnt > 1)
				{
					uint32_t dl1 = dl + 0x28u;
					lm_wf32(out->data + dl1 + 0x00u, 0.0f);
					lm_wf32(out->data + dl1 + 0x04u, 0.0f);
					lm_wf32(out->data + dl1 + 0x08u, 0.0f);
				}
			}
			if (shadow_color)
			{
				float ss = lm_clampf(shadow_strength, 0.0f, 1.0f);
				uint32_t sv_off = (uint32_t)offsetof(struct render_lighting, shadow_vector);
				uint32_t sc_off = (uint32_t)offsetof(struct render_lighting, shadow_color);
				lm_wf32(out->data + dl + sv_off + 0u, -dir_toward[0]);
				lm_wf32(out->data + dl + sv_off + 4u, -dir_toward[1]);
				lm_wf32(out->data + dl + sv_off + 8u, -dir_toward[2]);
				lm_wf32(out->data + dl + sc_off + 0u, shadow_color[0] * ss);
				lm_wf32(out->data + dl + sc_off + 4u, shadow_color[1] * ss);
				lm_wf32(out->data + dl + sc_off + 8u, shadow_color[2] * ss);
			}
		}

		{
			int is_mcc = (lm_r32(out->data + 0x04u) == 13u && lm_r32(out->data + bsp_foff + 0x14u) == 'sbsp');
			uint32_t ext_vtx_sz = is_mcc ? lm_r32(out->data + bsp_foff + 0x04u) : 0u;
			uint32_t ext_vtx_off = is_mcc ? lm_r32(out->data + bsp_foff + 0x08u) : 0u;
			lms_cnt = lm_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 0u);
			lms_va = lm_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 4u);
			if (lms_cnt <= 0 || lms_va < bsp_base_va) continue;
			lms_foff = bsp_foff + (lms_va - bsp_base_va);

			for (li_idx = 0; li_idx < lms_cnt && lms_foff + (uint32_t)(li_idx + 1) * 0x20u <= bsp_foff + bsp_size; li_idx++)
			{
				uint32_t lm_foff = lms_foff + (uint32_t)li_idx * 0x20u;
				int32_t mat_cnt = lm_rs32(out->data + lm_foff + 0x14u);
				uint32_t mat_va = lm_r32(out->data + lm_foff + 0x18u);
				int32_t mi;
				if (mat_cnt <= 0 || mat_va < bsp_base_va) continue;
				for (mi = 0; mi < mat_cnt; mi++)
				{
					uint32_t m_foff = bsp_foff + (mat_va - bsp_base_va) + (uint32_t)mi * (uint32_t)sizeof(struct structure_material);
					int32_t vc, lvc, vi;
					uint32_t uv_sz, uv_va, cv_sz, cv_va;
					if (m_foff + sizeof(struct structure_material) > bsp_foff + bsp_size) break;
					vc = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, vertices) + (uint32_t)offsetof(struct vertex_buffer, count));
					lvc = lm_rs32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, lightmap_vertices) + (uint32_t)offsetof(struct vertex_buffer, count));
					if (vc <= 0 || lvc <= 0) continue;

					if (is_mcc)
					{
						uint32_t lo = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, lightmap_vertices) + (uint32_t)offsetof(struct vertex_buffer, offset));
						if (ext_vtx_off >= 0x800u &&
							(uint64_t)ext_vtx_off + (uint64_t)ext_vtx_sz <= (uint64_t)out->size &&
							(uint64_t)lo + (uint64_t)lvc * 20u <= (uint64_t)ext_vtx_sz)
						{
							uint32_t lv_base = ext_vtx_off + lo;
							for (vi = 0; vi < lvc; vi++)
							{
								uint32_t lv = lv_base + (uint32_t)vi * 20u;
								lm_wf32(out->data + lv + 0u, dir_toward[0]);
								lm_wf32(out->data + lv + 4u, dir_toward[1]);
								lm_wf32(out->data + lv + 8u, dir_toward[2]);
							}
						}
						continue;
					}

					uv_sz = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, uncompressed_vertex_data) + 0u);
					uv_va = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, uncompressed_vertex_data) + 0x0Cu);
					if (uv_va >= bsp_base_va && (uint64_t)uv_sz >= (uint64_t)vc * 56u + (uint64_t)lvc * 20u)
					{
						uint32_t uv_foff = bsp_foff + (uv_va - bsp_base_va);
						if ((uint64_t)uv_foff + (uint64_t)uv_sz <= (uint64_t)(bsp_foff + bsp_size))
						{
							uint32_t lv_base = uv_foff + (uint32_t)vc * 56u;
							for (vi = 0; vi < lvc; vi++)
							{
								uint32_t lv = lv_base + (uint32_t)vi * 20u;
								lm_wf32(out->data + lv + 0u, dir_toward[0]);
								lm_wf32(out->data + lv + 4u, dir_toward[1]);
								lm_wf32(out->data + lv + 8u, dir_toward[2]);
							}
						}
					}

					cv_sz = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, compressed_vertex_data) + 0u);
					cv_va = lm_r32(out->data + m_foff + (uint32_t)offsetof(struct structure_material, compressed_vertex_data) + 0x0Cu);
					if (cv_va >= bsp_base_va && (uint64_t)cv_sz >= (uint64_t)vc * 32u + (uint64_t)lvc * 8u)
					{
						uint32_t cv_foff = bsp_foff + (cv_va - bsp_base_va);
						if ((uint64_t)cv_foff + (uint64_t)cv_sz <= (uint64_t)(bsp_foff + bsp_size))
						{
							uint32_t lv_base = cv_foff + (uint32_t)vc * 32u;
							for (vi = 0; vi < lvc; vi++)
								lm_w32(out->data + lv_base + (uint32_t)vi * 8u, packed_n);
						}
					}
				}
			}
		}
	}
	return 1;
}
