/*
OPENFORGE_XBOX_TO_CE.C

Schema-driven Xbox v5 (build 2276) -> self-contained Custom Edition v609
map transcoder and strict OpenCE validator.
*/

#include "cseries.h"
#include "errors.h"
#include "tag_files/tag_groups.h"
#include "rasterizer/rasterizer_geometry.h"
#include "structures/structure_bsp_definitions.h"
#include "bitmaps/bitmap_group.h"
#include "sound/sound_definitions.h"
#include "models/model_definitions.h"
#include "scenario/scenario_definitions.h"
#include "interface/unit_hud_interface_definition.h"
#include "cache_file_formats.h"
#include "mcc_cache_format.h"
#include "memory/data.h"
#include "custom_edition_cache.h"
#include "tag_schema.h"
#include "zlib_prefixed.h"
#include "openforge_xbox_to_ce.h"
#include "of_io_guard.h"

extern long hud_hires_find_xbox_asset(
	const char *tag,
	int bitmap,
	unsigned int xbox_width,
	unsigned int xbox_height,
	unsigned int xbox_crc);
extern unsigned char *hud_hires_decode_asset_rgba(
	long asset,
	unsigned long *out_width,
	unsigned long *out_height,
	int *out_coverage,
	int *out_point_threshold);
extern unsigned char *hud_hires_upscale_xbox_bgra_4x(
	const unsigned char *bgra,
	unsigned long width,
	unsigned long height,
	long kind);

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef fopen
#undef fread
#undef fseek
#undef ftell
#undef fclose
#undef malloc
#undef calloc
#undef realloc
#undef free

/* ---------- constants */

#define OF_XBOX_TAG_BASE 0x803A6000UL
#define OF_CE_TAG_BASE   0x40440000UL
#define OF_CE_CACHE_CAP  0x01700000UL
#define OF_HEADER_SIZE   0x800UL

#define OF_CACHE_HEAD_SIG 0x68656164UL /* 'head' */
#define OF_CACHE_FOOT_SIG 0x666F6F74UL /* 'foot' */
#define OF_TAGS_SIG       0x74616773UL /* 'tags' */
#define OF_SBSP_SIG       0x73627370UL /* 'sbsp' */

#define OF_ALIGN_UP(v, a) (((uint32_t)(v) + ((uint32_t)(a) - 1u)) & ~((uint32_t)(a) - 1u))

#define OF_STRUCTURE_BSP_HEADER_BYTES 0x18u
#define OF_STRUCTURE_BSP_BYTES        0x288u
#define OF_SCENARIO_BYTES             0x5B0u

#ifndef MEM_COMMIT
#define MEM_COMMIT  0x1000u
#endif
#ifndef MEM_RESERVE
#define MEM_RESERVE 0x2000u
#endif
#ifndef MEM_RELEASE
#define MEM_RELEASE 0x8000u
#endif

/* ---------- exact CE gbxmodel part layout check */

struct of_ce_model_part
{
	uint32_t flags;
	int16_t shader_index;
	int8_t previous_part_index;
	int8_t next_part_index;
	int16_t centroid_primary_node_index;
	int16_t centroid_secondary_node_index;
	float centroid_primary_node_weight;
	float centroid_secondary_node_weight;
	float centroid[3];
	uint8_t uncompressed_vertices[12];
	uint8_t compressed_vertices[12];
	uint8_t triangles[12];
	int16_t strip_type;
	uint16_t pad1;
	int32_t strip_triangle_count;
	uint32_t strip_offset;
	uint32_t unused1;
	int16_t vertex_type;
	uint16_t pad2;
	int32_t vertex_count;
	uint32_t unused2[2];
	uint32_t vertex_offset;
	uint8_t pad3[3];
	uint8_t local_node_count;
	uint8_t local_node_indices[22];
	uint16_t pad4;
};

typedef char verify_of_ce_model_part_size[sizeof(struct of_ce_model_part) == 0x84 ? 1 : -1];
typedef char verify_of_ce_model_part_vtx_off[offsetof(struct of_ce_model_part, vertex_offset) == 0x64 ? 1 : -1];

/* ---------- dynamic byte buffer */

struct of_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t cap;
};

static void of_buf_init(struct of_buf *b, uint32_t init_cap)
{
	memset(b, 0, sizeof(*b));
	if (init_cap > 0)
	{
		b->data = (uint8_t *)malloc(init_cap);
		if (b->data)
			b->cap = init_cap;
	}
}

static void of_buf_free(struct of_buf *b)
{
	if (b && b->data)
	{
		free(b->data);
		b->data = NULL;
	}
	if (b)
	{
		b->size = 0;
		b->cap = 0;
	}
}

static uint32_t of_buf_alloc(struct of_buf *b, uint32_t bytes, uint32_t align)
{
	uint32_t off;
	uint32_t need;

	if (!b)
		return 0xFFFFFFFFu;
	off = (align > 1u) ? OF_ALIGN_UP(b->size, align) : b->size;
	if (bytes > 0x3FFFFFFFu - off)
		return 0xFFFFFFFFu;
	need = off + bytes;
	if (need > b->cap)
	{
		uint32_t new_cap = b->cap ? b->cap : 65536u;
		uint8_t *grown;
		while (new_cap < need)
		{
			if (new_cap > 0x20000000u)
			{
				new_cap = need;
				break;
			}
			new_cap *= 2u;
		}
		grown = (uint8_t *)realloc(b->data, new_cap);
		if (!grown)
			return 0xFFFFFFFFu;
		b->data = grown;
		b->cap = new_cap;
	}
	if (off > b->size)
		memset(b->data + b->size, 0, off - b->size);
	if (bytes > 0)
		memset(b->data + off, 0, bytes);
	b->size = need;
	return off;
}

/* ---------- little-endian accessors */

static uint16_t r_u16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t r_s16(void const *p)
{
	return (int16_t)r_u16(p);
}

static uint32_t r_u32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t r_s32(void const *p)
{
	return (int32_t)r_u32(p);
}

static float r_f32(void const *p)
{
	uint32_t u = r_u32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void w_u16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void w_s16(void *p, int16_t v)
{
	w_u16(p, (uint16_t)v);
}

static void w_u32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void w_s32(void *p, int32_t v)
{
	w_u32(p, (uint32_t)v);
}

static void w_f32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	w_u32(p, u);
}

/* ---------- CRC-32 matching OpenCE cache_file_formats.c */

static uint32_t of_crc32_update(uint32_t crc, uint8_t const *bytes, uint32_t size)
{
	static uint32_t tbl[256];
	static int init = 0;
	uint32_t i;

	if (!init)
	{
		for (i = 0; i < 256u; i++)
		{
			uint32_t c = i;
			int k;
			for (k = 0; k < 8; k++)
				c = (c & 1u) ? (c >> 1) ^ 0xEDB88320UL : (c >> 1);
			tbl[i] = c;
		}
		init = 1;
	}
	for (i = 0; i < size; i++)
		crc = (crc >> 8) ^ tbl[(crc ^ bytes[i]) & 0xFFu];
	return crc;
}

/* ---------- math / vector clamping for unit vectors */

static void of_sanitize_vec3(uint8_t *vec12)
{
	float x = r_f32(vec12 + 0);
	float y = r_f32(vec12 + 4);
	float z = r_f32(vec12 + 8);
	float len2;

	if (!(x >= -1e6f && x <= 1e6f) || !(y >= -1e6f && y <= 1e6f) || !(z >= -1e6f && z <= 1e6f))
	{
		w_f32(vec12 + 0, 0.0f);
		w_f32(vec12 + 4, 0.0f);
		w_f32(vec12 + 8, 1.0f);
		return;
	}
	len2 = x * x + y * y + z * z;
	if (len2 > 1.0001f)
	{
		float inv = 1.0f / (float)sqrt((double)len2);
		x *= inv;
		y *= inv;
		z *= inv;
	}
	if (x < -1.0f) x = -1.0f; else if (x > 1.0f) x = 1.0f;
	if (y < -1.0f) y = -1.0f; else if (y > 1.0f) y = 1.0f;
	if (z < -1.0f) z = -1.0f; else if (z > 1.0f) z = 1.0f;
	w_f32(vec12 + 0, x);
	w_f32(vec12 + 4, y);
	w_f32(vec12 + 8, z);
}

/* ---------- schema lookup strictly in Xbox group lists */

static struct tag_schema_field const of_metr_fields[] =
{
	{ _tag_schema_reference, 16, 1, FLAG(_tag_schema_none_bit), 0x04, 0, 0, 0, NULL, NULL, "stencil_bitmaps" },
	{ _tag_schema_reference, 16, 1, FLAG(_tag_schema_none_bit), 0x14, 0, 0, 0, NULL, NULL, "source_bitmap" },
	{ _tag_schema_data,      20, 1, 0,                          0x98, 0x100000, 0, 0, NULL, NULL, "encoded_stencil" },
	TAG_SCHEMA_END
};

static struct tag_schema_definition const of_metr_schema =
{
	"meter", 0xAC, of_metr_fields
};

static struct tag_schema_group const *of_xbox_schema_group_get(uint32_t group_tag)
{
	struct tag_schema_group const *const *list;
	struct tag_schema_group const *group;

	for (list = tag_schema_group_lists; *list; list++)
	{
		for (group = *list; group->group_tag; group++)
		{
			if (group->group_tag == group_tag)
				return group;
		}
	}
	return NULL;
}

static int of_power_of_two(uint16_t v)
{
	return v != 0 && (v & (v - 1u)) == 0;
}

static int16_t of_ce_shader_type_for_group(uint32_t group_tag)
{
	switch (group_tag)
	{
	case 'senv': return 3;
	case 'soso': return 4;
	case 'sotr': return 5;
	case 'schi': return 6;
	case 'scex': return 7;
	case 'swat': return 8;
	case 'sgla': return 9;
	case 'smet': return 10;
	case 'spla': return 11;
	default: return -1;
	}
}

/* ---------- transcoder state */

struct of_media_patch
{
	uint32_t tag_buf_off;
	uint32_t media_rel_off;
};

struct of_bsp_output
{
	uint8_t *data;
	uint32_t size;
	uint32_t ce_va;
	uint32_t file_offset;
	uint32_t xb_va;
	uint32_t xb_size;
	uint32_t handle;
};

enum of_bitmap_channel_mode
{
	_of_chan_none = 0,
	_of_chan_hud_meter = 1,
	_of_chan_multipurpose = 2,
	_of_chan_conflict = 3
};

struct of_reordered_bitmap_entry
{
	int32_t tag_idx;
	int16_t bitmap_idx;
	uint8_t mode;
};

struct of_hires_bmp_plan
{
	int32_t asset;
	uint8_t upscale_kind;
};

struct of_transcode_ctx
{
	uint8_t const *xb;
	uint32_t xb_size;
	uint32_t xb_tag_off;
	uint32_t xb_tag_sz;
	uint32_t xb_inst_off;
	int32_t tag_count;
	int32_t scnr_idx;

	uint32_t *ce_name_va;
	uint32_t *xb_group;
	uint32_t *xb_handle;
	char const **xb_name;

	struct of_buf tag_buf;
	struct of_buf media_buf;
	struct of_buf model_verts;
	struct of_buf model_strips;
	struct of_media_patch *media_patches;
	int media_patch_count;
	int media_patch_cap;

	struct of_reordered_bitmap_entry *reordered_bitmaps;
	int reordered_bitmap_count;
	int reordered_bitmap_cap;

	uint8_t *hires_tag_tier;
	uint8_t *hires_tag_scale;
	int32_t *hires_tag_bmp_base;
	int32_t *hires_tag_bmp_count;
	struct of_hires_bmp_plan *hires_bmp_plans;
	int32_t hires_bmp_plan_count;
	int32_t hires_bmp_plan_cap;

	struct of_bsp_output bsps[32];
	int32_t bsp_count;
	uint32_t lowest_bsp_va;

	int32_t total_model_parts;
	struct tag_schema_definition const *mode_geom_def;
	struct tag_schema_definition const *bitm_data_def;
	struct tag_schema_definition const *snd_perm_def;
};

static int of_record_media_patch(struct of_transcode_ctx *ctx, uint32_t tag_buf_off, uint32_t media_rel_off)
{
	if (ctx->media_patch_count >= ctx->media_patch_cap)
	{
		int ncap = ctx->media_patch_cap ? ctx->media_patch_cap * 2 : 1024;
		struct of_media_patch *grown = (struct of_media_patch *)realloc(
			ctx->media_patches, (size_t)ncap * sizeof(*grown));
		if (!grown)
			return 0;
		ctx->media_patches = grown;
		ctx->media_patch_cap = ncap;
	}
	ctx->media_patches[ctx->media_patch_count].tag_buf_off = tag_buf_off;
	ctx->media_patches[ctx->media_patch_count].media_rel_off = media_rel_off;
	ctx->media_patch_count++;
	return 1;
}

static int of_xb_va_to_off(struct of_transcode_ctx const *ctx, uint32_t va, uint32_t need, uint32_t *out_off)
{
	uint32_t rel;
	if (va < OF_XBOX_TAG_BASE)
		return 0;
	rel = va - OF_XBOX_TAG_BASE;
	if (rel > ctx->xb_tag_sz || need > ctx->xb_tag_sz - rel)
		return 0;
	*out_off = ctx->xb_tag_off + rel;
	return (*out_off + need <= ctx->xb_size);
}

static uint32_t of_resolve_name_va(struct of_transcode_ctx const *ctx, uint32_t tag_handle)
{
	uint32_t idx;
	if (tag_handle == 0xFFFFFFFFu)
		return 0;
	idx = tag_handle & 0xFFFFu;
	if (idx >= (uint32_t)ctx->tag_count)
		return 0;
	if (ctx->xb_handle[idx] != tag_handle)
		return 0;
	return ctx->ce_name_va[idx];
}

/* ---------- Xbox -> CE HUD meter & multipurpose channel reordering */

static void of_mark_bitm_entry(
	struct of_transcode_ctx *ctx,
	int32_t tag_idx,
	int16_t bitmap_idx,
	uint8_t mode)
{
	int i;

	if (tag_idx < 0 || bitmap_idx < 0)
		return;

	for (i = 0; i < ctx->reordered_bitmap_count; i++)
	{
		if (ctx->reordered_bitmaps[i].tag_idx == tag_idx &&
			ctx->reordered_bitmaps[i].bitmap_idx == bitmap_idx)
		{
			if (ctx->reordered_bitmaps[i].mode != mode)
				ctx->reordered_bitmaps[i].mode = _of_chan_conflict;
			return;
		}
	}

	if (mode == _of_chan_conflict || mode == _of_chan_none)
		return;

	if (ctx->reordered_bitmap_count >= ctx->reordered_bitmap_cap)
	{
		int ncap = ctx->reordered_bitmap_cap ? ctx->reordered_bitmap_cap * 2 : 128;
		struct of_reordered_bitmap_entry *grown = (struct of_reordered_bitmap_entry *)realloc(
			ctx->reordered_bitmaps, (size_t)ncap * sizeof(*grown));
		if (!grown)
			return;
		ctx->reordered_bitmaps = grown;
		ctx->reordered_bitmap_cap = ncap;
	}
	ctx->reordered_bitmaps[ctx->reordered_bitmap_count].tag_idx = tag_idx;
	ctx->reordered_bitmaps[ctx->reordered_bitmap_count].bitmap_idx = bitmap_idx;
	ctx->reordered_bitmaps[ctx->reordered_bitmap_count].mode = mode;
	ctx->reordered_bitmap_count++;
}

static void of_mark_bitm_sequence(
	struct of_transcode_ctx *ctx,
	uint32_t bitm_handle,
	int16_t seq_idx,
	uint8_t mode)
{
	uint32_t tag_idx;
	uint32_t inst_off, bitm_va, bitm_off;
	int32_t seq_cnt, bmp_cnt, i;
	uint32_t seq_va, seq_off;

	if (bitm_handle == 0xFFFFFFFFu)
		return;
	tag_idx = bitm_handle & 0xFFFFu;
	if (tag_idx >= (uint32_t)ctx->tag_count)
		return;
	if (ctx->xb_handle[tag_idx] != bitm_handle || ctx->xb_group[tag_idx] != 'bitm')
		return;

	inst_off = ctx->xb_inst_off + tag_idx * 32u;
	bitm_va = r_u32(ctx->xb + inst_off + 0x14u);
	if (!of_xb_va_to_off(ctx, bitm_va, (uint32_t)sizeof(struct bitmap_group), &bitm_off))
		return;

	seq_cnt = r_s32(ctx->xb + bitm_off + (uint32_t)offsetof(struct bitmap_group, sequences) + 0u);
	seq_va  = r_u32(ctx->xb + bitm_off + (uint32_t)offsetof(struct bitmap_group, sequences) + 4u);
	bmp_cnt = r_s32(ctx->xb + bitm_off + (uint32_t)offsetof(struct bitmap_group, bitmaps) + 0u);
	if (bmp_cnt <= 0)
		return;

	if (seq_idx >= 0 && seq_idx < seq_cnt &&
		of_xb_va_to_off(ctx, seq_va, (uint32_t)seq_cnt * (uint32_t)sizeof(struct bitmap_group_sequence), &seq_off))
	{
		uint32_t s_off = seq_off + (uint32_t)seq_idx * (uint32_t)sizeof(struct bitmap_group_sequence);
		int16_t first_bmp = r_s16(ctx->xb + s_off + (uint32_t)offsetof(struct bitmap_group_sequence, first_bitmap_index));
		int16_t first_cnt = r_s16(ctx->xb + s_off + (uint32_t)offsetof(struct bitmap_group_sequence, bitmap_count));
		int32_t spr_cnt = r_s32(ctx->xb + s_off + (uint32_t)offsetof(struct bitmap_group_sequence, sprites) + 0u);
		uint32_t spr_va = r_u32(ctx->xb + s_off + (uint32_t)offsetof(struct bitmap_group_sequence, sprites) + 4u);
		uint32_t spr_off;

		if (first_cnt > 0)
		{
			for (i = 0; i < first_cnt; i++)
			{
				if (first_bmp + i >= 0 && first_bmp + i < bmp_cnt)
					of_mark_bitm_entry(ctx, (int32_t)tag_idx, (int16_t)(first_bmp + i), mode);
			}
			return;
		}
		if (spr_cnt > 0 &&
			of_xb_va_to_off(ctx, spr_va, (uint32_t)spr_cnt * (uint32_t)sizeof(struct bitmap_group_sprite), &spr_off))
		{
			for (i = 0; i < spr_cnt; i++)
			{
				int16_t bi = r_s16(ctx->xb + spr_off + (uint32_t)i * (uint32_t)sizeof(struct bitmap_group_sprite) +
					(uint32_t)offsetof(struct bitmap_group_sprite, bitmap_index));
				if (bi >= 0 && bi < bmp_cnt)
					of_mark_bitm_entry(ctx, (int32_t)tag_idx, bi, mode);
			}
			return;
		}
	}

	for (i = 0; i < bmp_cnt; i++)
		of_mark_bitm_entry(ctx, (int32_t)tag_idx, (int16_t)i, mode);
}

static void of_scan_xbox_reordered_bitmaps(struct of_transcode_ctx *ctx)
{
	int32_t i;

	/* Mirrors port/linux/game/custom_edition_bitmaps.c:reordered_bitmaps_find() */
	/* Pass 1: HUD meters and model shader multipurpose maps */
	for (i = 0; i < ctx->tag_count; i++)
	{
		uint32_t grp = ctx->xb_group[i];
		uint32_t tag_va = r_u32(ctx->xb + ctx->xb_inst_off + (uint32_t)i * 32u + 0x14u);
		uint32_t tag_off;

		if (!tag_va)
			continue;

		if (grp == 'soso')
		{
			if (of_xb_va_to_off(ctx, tag_va, 0x174u, &tag_off))
				of_mark_bitm_sequence(ctx, r_u32(ctx->xb + tag_off + 0xC8u), -1, _of_chan_multipurpose);
		}
		else if (grp == 'unhi')
		{
			if (of_xb_va_to_off(ctx, tag_va, (uint32_t)sizeof(struct unit_hud_interface_definition), &tag_off))
			{
				uint32_t sh_m = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, shield_meter) +
					(uint32_t)offsetof(struct metered_panel_definition, meter);
				uint32_t hp_m = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, health_meter) +
					(uint32_t)offsetof(struct metered_panel_definition, meter);
				int32_t aux_cnt = r_s32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_meters) + 0u);
				uint32_t aux_va = r_u32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_meters) + 4u);
				uint32_t aux_off;
				int32_t ai;

				of_mark_bitm_sequence(ctx,
					r_u32(ctx->xb + sh_m + (uint32_t)offsetof(struct meter_hud_element_definition, meter_bitmap) + 12u),
					r_s16(ctx->xb + sh_m + (uint32_t)offsetof(struct meter_hud_element_definition, sequence_index)),
					_of_chan_hud_meter);
				of_mark_bitm_sequence(ctx,
					r_u32(ctx->xb + hp_m + (uint32_t)offsetof(struct meter_hud_element_definition, meter_bitmap) + 12u),
					r_s16(ctx->xb + hp_m + (uint32_t)offsetof(struct meter_hud_element_definition, sequence_index)),
					_of_chan_hud_meter);
				if (aux_cnt > 0 &&
					of_xb_va_to_off(ctx, aux_va, (uint32_t)aux_cnt * (uint32_t)sizeof(struct auxilary_meter_definition), &aux_off))
				{
					for (ai = 0; ai < aux_cnt; ai++)
					{
						uint32_t am = aux_off + (uint32_t)ai * (uint32_t)sizeof(struct auxilary_meter_definition) +
							(uint32_t)offsetof(struct auxilary_meter_definition, panel) +
							(uint32_t)offsetof(struct metered_panel_definition, meter);
						of_mark_bitm_sequence(ctx,
							r_u32(ctx->xb + am + (uint32_t)offsetof(struct meter_hud_element_definition, meter_bitmap) + 12u),
							r_s16(ctx->xb + am + (uint32_t)offsetof(struct meter_hud_element_definition, sequence_index)),
							_of_chan_hud_meter);
					}
				}
			}
		}
		else if (grp == 'wphi')
		{
			if (of_xb_va_to_off(ctx, tag_va, 0x78u, &tag_off))
			{
				int32_t m_cnt = r_s32(ctx->xb + tag_off + 0x6Cu);
				uint32_t m_va = r_u32(ctx->xb + tag_off + 0x70u);
				uint32_t m_off;
				int32_t mi;
				if (m_cnt > 0 && of_xb_va_to_off(ctx, m_va, (uint32_t)m_cnt * 0xB4u, &m_off))
				{
					for (mi = 0; mi < m_cnt; mi++)
					{
						uint32_t me = m_off + (uint32_t)mi * 0xB4u + 0x24u;
						of_mark_bitm_sequence(ctx,
							r_u32(ctx->xb + me + (uint32_t)offsetof(struct meter_hud_element_definition, meter_bitmap) + 12u),
							r_s16(ctx->xb + me + (uint32_t)offsetof(struct meter_hud_element_definition, sequence_index)),
							_of_chan_hud_meter);
					}
				}
			}
		}
	}

	/* Pass 2: Mark conflicts if also drawn as normal artwork or HUD static elements */
	for (i = 0; i < ctx->tag_count; i++)
	{
		uint32_t grp = ctx->xb_group[i];
		uint32_t tag_va = r_u32(ctx->xb + ctx->xb_inst_off + (uint32_t)i * 32u + 0x14u);
		uint32_t tag_off;

		if (!tag_va)
			continue;

		if (grp == 'soso')
		{
			if (of_xb_va_to_off(ctx, tag_va, 0x174u, &tag_off))
			{
				of_mark_bitm_sequence(ctx, r_u32(ctx->xb + tag_off + 0xB0u), -1, _of_chan_conflict);
				of_mark_bitm_sequence(ctx, r_u32(ctx->xb + tag_off + 0xE8u), -1, _of_chan_conflict);
				of_mark_bitm_sequence(ctx, r_u32(ctx->xb + tag_off + 0x170u), -1, _of_chan_conflict);
			}
		}
		else if (grp == 'unhi')
		{
			if (of_xb_va_to_off(ctx, tag_va, (uint32_t)sizeof(struct unit_hud_interface_definition), &tag_off))
			{
				uint32_t stat_offs[5];
				int s;
				int32_t ov_cnt, am_cnt, k;
				uint32_t ov_va, ov_off, am_va, am_off;

				stat_offs[0] = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, background);
				stat_offs[1] = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, shield_meter) +
					(uint32_t)offsetof(struct metered_panel_definition, background);
				stat_offs[2] = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, health_meter) +
					(uint32_t)offsetof(struct metered_panel_definition, background);
				stat_offs[3] = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, motion_sensor) +
					(uint32_t)offsetof(struct motion_sensor_panel_definition, background);
				stat_offs[4] = tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, motion_sensor) +
					(uint32_t)offsetof(struct motion_sensor_panel_definition, foreground);
				for (s = 0; s < 5; s++)
				{
					of_mark_bitm_sequence(ctx,
						r_u32(ctx->xb + stat_offs[s] + (uint32_t)offsetof(struct static_hud_element_definition, interface_bitmap) + 12u),
						r_s16(ctx->xb + stat_offs[s] + (uint32_t)offsetof(struct static_hud_element_definition, sequence_index)),
						_of_chan_conflict);
				}

				ov_cnt = r_s32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_panel) +
					(uint32_t)offsetof(struct auxilary_panel_definition, auxilary_overlays) + 0u);
				ov_va  = r_u32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_panel) +
					(uint32_t)offsetof(struct auxilary_panel_definition, auxilary_overlays) + 4u);
				if (ov_cnt > 0 &&
					of_xb_va_to_off(ctx, ov_va, (uint32_t)ov_cnt * (uint32_t)sizeof(struct auxilary_overlay_definition), &ov_off))
				{
					for (k = 0; k < ov_cnt; k++)
					{
						uint32_t se = ov_off + (uint32_t)k * (uint32_t)sizeof(struct auxilary_overlay_definition) +
							(uint32_t)offsetof(struct auxilary_overlay_definition, static_element);
						of_mark_bitm_sequence(ctx,
							r_u32(ctx->xb + se + (uint32_t)offsetof(struct static_hud_element_definition, interface_bitmap) + 12u),
							r_s16(ctx->xb + se + (uint32_t)offsetof(struct static_hud_element_definition, sequence_index)),
							_of_chan_conflict);
					}
				}

				am_cnt = r_s32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_meters) + 0u);
				am_va  = r_u32(ctx->xb + tag_off + (uint32_t)offsetof(struct unit_hud_interface_definition, auxilary_meters) + 4u);
				if (am_cnt > 0 &&
					of_xb_va_to_off(ctx, am_va, (uint32_t)am_cnt * (uint32_t)sizeof(struct auxilary_meter_definition), &am_off))
				{
					for (k = 0; k < am_cnt; k++)
					{
						uint32_t ab = am_off + (uint32_t)k * (uint32_t)sizeof(struct auxilary_meter_definition) +
							(uint32_t)offsetof(struct auxilary_meter_definition, panel) +
							(uint32_t)offsetof(struct metered_panel_definition, background);
						of_mark_bitm_sequence(ctx,
							r_u32(ctx->xb + ab + (uint32_t)offsetof(struct static_hud_element_definition, interface_bitmap) + 12u),
							r_s16(ctx->xb + ab + (uint32_t)offsetof(struct static_hud_element_definition, sequence_index)),
							_of_chan_conflict);
					}
				}
			}
		}
		else if (grp == 'wphi')
		{
			if (of_xb_va_to_off(ctx, tag_va, 0x78u, &tag_off))
			{
				int32_t s_cnt = r_s32(ctx->xb + tag_off + 0x60u);
				uint32_t s_va = r_u32(ctx->xb + tag_off + 0x64u);
				uint32_t s_off;
				int32_t si;
				if (s_cnt > 0 && of_xb_va_to_off(ctx, s_va, (uint32_t)s_cnt * 0xB4u, &s_off))
				{
					for (si = 0; si < s_cnt; si++)
					{
						uint32_t se = s_off + (uint32_t)si * 0xB4u + 0x24u;
						of_mark_bitm_sequence(ctx,
							r_u32(ctx->xb + se + (uint32_t)offsetof(struct static_hud_element_definition, interface_bitmap) + 12u),
							r_s16(ctx->xb + se + (uint32_t)offsetof(struct static_hud_element_definition, sequence_index)),
							_of_chan_conflict);
					}
				}
			}
		}
	}
}

static uint8_t of_get_bitmap_channel_mode(struct of_transcode_ctx const *ctx, int32_t tag_idx, int32_t bitmap_idx)
{
	int i;
	for (i = 0; i < ctx->reordered_bitmap_count; i++)
	{
		if (ctx->reordered_bitmaps[i].tag_idx == tag_idx &&
			ctx->reordered_bitmaps[i].bitmap_idx == (int16_t)bitmap_idx)
		{
			uint8_t m = ctx->reordered_bitmaps[i].mode;
			return (m == _of_chan_hud_meter || m == _of_chan_multipurpose) ? m : _of_chan_none;
		}
	}
	return _of_chan_none;
}

static uint8_t of_expand5(uint16_t v)
{
	return (uint8_t)((v << 3) | (v >> 2));
}

static uint8_t of_expand6(uint16_t v)
{
	return (uint8_t)((v << 2) | (v >> 4));
}

static uint16_t of_pack565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (uint16_t)(b >> 3));
}

static void of_encode_dxt5_alpha_block(uint8_t const alpha16[16], uint8_t out[8])
{
	uint8_t min_a = 255, max_a = 0;
	uint8_t pal[8];
	uint64_t bits = 0;
	int p, k;

	for (p = 0; p < 16; p++)
	{
		if (alpha16[p] < min_a) min_a = alpha16[p];
		if (alpha16[p] > max_a) max_a = alpha16[p];
	}
	out[0] = max_a;
	out[1] = min_a;
	if (max_a == min_a)
	{
		memset(out + 2, 0, 6);
		return;
	}
	pal[0] = max_a;
	pal[1] = min_a;
	for (k = 2; k < 8; k++)
		pal[k] = (uint8_t)(((8 - k) * (int)max_a + (k - 1) * (int)min_a + 3) / 7);

	for (p = 0; p < 16; p++)
	{
		int best_k = 0;
		int best_d = 1000;
		for (k = 0; k < 8; k++)
		{
			int d = abs((int)alpha16[p] - (int)pal[k]);
			if (d < best_d)
			{
				best_d = d;
				best_k = k;
			}
		}
		bits |= ((uint64_t)best_k << (p * 3));
	}
	for (k = 0; k < 6; k++)
		out[2 + k] = (uint8_t)((bits >> (k * 8)) & 0xFFu);
}

static void of_encode_dxt5_rgba_block(uint8_t const rgba[16][4], uint8_t out[16])
{
	uint8_t alpha16[16];
	uint8_t min_rgb[3] = { 255, 255, 255 };
	uint8_t max_rgb[3] = { 0, 0, 0 };
	uint16_t nc0, nc1;
	uint8_t cr[4], cg[4], cb[4];
	uint32_t nlut = 0;
	int p, c;

	for (p = 0; p < 16; p++)
	{
		alpha16[p] = rgba[p][3];
		for (c = 0; c < 3; c++)
		{
			if (rgba[p][c] < min_rgb[c]) min_rgb[c] = rgba[p][c];
			if (rgba[p][c] > max_rgb[c]) max_rgb[c] = rgba[p][c];
		}
	}
	of_encode_dxt5_alpha_block(alpha16, out);

	nc0 = of_pack565(max_rgb[0], max_rgb[1], max_rgb[2]);
	nc1 = of_pack565(min_rgb[0], min_rgb[1], min_rgb[2]);
	if (nc0 < nc1)
	{
		uint16_t tmp = nc0;
		nc0 = nc1;
		nc1 = tmp;
	}
	cr[0] = of_expand5((nc0 >> 11) & 0x1Fu);
	cg[0] = of_expand6((nc0 >> 5) & 0x3Fu);
	cb[0] = of_expand5(nc0 & 0x1Fu);
	cr[1] = of_expand5((nc1 >> 11) & 0x1Fu);
	cg[1] = of_expand6((nc1 >> 5) & 0x3Fu);
	cb[1] = of_expand5(nc1 & 0x1Fu);
	cr[2] = (uint8_t)((2 * cr[0] + cr[1] + 1) / 3);
	cg[2] = (uint8_t)((2 * cg[0] + cg[1] + 1) / 3);
	cb[2] = (uint8_t)((2 * cb[0] + cb[1] + 1) / 3);
	cr[3] = (uint8_t)((cr[0] + 2 * cr[1] + 1) / 3);
	cg[3] = (uint8_t)((cg[0] + 2 * cg[1] + 1) / 3);
	cb[3] = (uint8_t)((cb[0] + 2 * cb[1] + 1) / 3);

	if (nc0 == nc1)
	{
		nlut = 0u;
	}
	else
	{
		for (p = 0; p < 16; p++)
		{
			uint32_t best_d = 0xFFFFFFFFu;
			uint32_t best_k = 0;
			uint32_t k;
			for (k = 0; k < 4; k++)
			{
				int dr = (int)rgba[p][0] - (int)cr[k];
				int dg = (int)rgba[p][1] - (int)cg[k];
				int db = (int)rgba[p][2] - (int)cb[k];
				uint32_t d = (uint32_t)(dr * dr + dg * dg + db * db);
				if (d < best_d)
				{
					best_d = d;
					best_k = k;
				}
			}
			nlut |= (best_k << (p * 2));
		}
	}
	w_u16(out + 8u, nc0);
	w_u16(out + 10u, nc1);
	w_u32(out + 12u, nlut);
}

static void of_decode_dxt_color_block(uint8_t const blk[8], int allow_transp, uint8_t out_rgba[16][4])
{
	uint16_t c0 = r_u16(blk + 0u);
	uint16_t c1 = r_u16(blk + 2u);
	uint32_t lut = r_u32(blk + 4u);
	uint8_t r[4], g[4], b[4], a[4];
	int p;

	r[0] = of_expand5((c0 >> 11) & 0x1Fu);
	g[0] = of_expand6((c0 >> 5) & 0x3Fu);
	b[0] = of_expand5(c0 & 0x1Fu);
	a[0] = 255;

	r[1] = of_expand5((c1 >> 11) & 0x1Fu);
	g[1] = of_expand6((c1 >> 5) & 0x3Fu);
	b[1] = of_expand5(c1 & 0x1Fu);
	a[1] = 255;

	if (!allow_transp || c0 > c1)
	{
		r[2] = (uint8_t)((2 * r[0] + r[1] + 1) / 3);
		g[2] = (uint8_t)((2 * g[0] + g[1] + 1) / 3);
		b[2] = (uint8_t)((2 * b[0] + b[1] + 1) / 3);
		a[2] = 255;
		r[3] = (uint8_t)((r[0] + 2 * r[1] + 1) / 3);
		g[3] = (uint8_t)((g[0] + 2 * g[1] + 1) / 3);
		b[3] = (uint8_t)((b[0] + 2 * b[1] + 1) / 3);
		a[3] = 255;
	}
	else
	{
		r[2] = (uint8_t)((r[0] + r[1]) / 2);
		g[2] = (uint8_t)((g[0] + g[1]) / 2);
		b[2] = (uint8_t)((b[0] + b[1]) / 2);
		a[2] = 255;
		r[3] = 0; g[3] = 0; b[3] = 0; a[3] = 0;
	}

	for (p = 0; p < 16; p++)
	{
		uint32_t code = (lut >> (p * 2)) & 3u;
		out_rgba[p][0] = r[code];
		out_rgba[p][1] = g[code];
		out_rgba[p][2] = b[code];
		out_rgba[p][3] = a[code];
	}
}

static void of_convert_dxt1_block_multipurpose_to_dxt5(uint8_t const blk[8], uint8_t out[16])
{
	uint16_t c0 = r_u16(blk + 0u);
	uint16_t c1 = r_u16(blk + 2u);
	uint32_t lut = r_u32(blk + 4u);

	if (c0 > c1)
	{
		uint16_t r0 = (c0 >> 11) & 0x1Fu, g0 = (c0 >> 5) & 0x3Fu, b0 = c0 & 0x1Fu;
		uint16_t r1 = (c1 >> 11) & 0x1Fu, g1 = (c1 >> 5) & 0x3Fu, b1 = c1 & 0x1Fu;
		uint8_t b_pal[4];
		uint8_t alpha16[16];
		uint16_t nc0, nc1;
		uint32_t nlut;
		int p;

		b_pal[0] = of_expand5(b0);
		b_pal[1] = of_expand5(b1);
		b_pal[2] = (uint8_t)((2 * b_pal[0] + b_pal[1] + 1) / 3);
		b_pal[3] = (uint8_t)((b_pal[0] + 2 * b_pal[1] + 1) / 3);
		for (p = 0; p < 16; p++)
			alpha16[p] = b_pal[(lut >> (p * 2)) & 3u];
		of_encode_dxt5_alpha_block(alpha16, out);

		/* Inverse of OpenCE {2, 1, 3, 0}: CE_R = Xbox_A (255 -> 31), CE_G = Xbox_G, CE_B = Xbox_R */
		nc0 = (uint16_t)((31u << 11) | (g0 << 5) | r0);
		nc1 = (uint16_t)((31u << 11) | (g1 << 5) | r1);
		nlut = lut;
		if (nc0 < nc1)
		{
			uint16_t tmp = nc0;
			nc0 = nc1;
			nc1 = tmp;
			nlut ^= 0x55555555u;
		}
		else if (nc0 == nc1)
		{
			nlut = 0u;
		}
		w_u16(out + 8u, nc0);
		w_u16(out + 10u, nc1);
		w_u32(out + 12u, nlut);
	}
	else
	{
		uint8_t src_rgba[16][4];
		uint8_t dst_rgba[16][4];
		int p;
		of_decode_dxt_color_block(blk, 1, src_rgba);
		for (p = 0; p < 16; p++)
		{
			dst_rgba[p][0] = src_rgba[p][3];
			dst_rgba[p][1] = src_rgba[p][1];
			dst_rgba[p][2] = src_rgba[p][0];
			dst_rgba[p][3] = src_rgba[p][2];
		}
		of_encode_dxt5_rgba_block(dst_rgba, out);
	}
}

static void of_convert_xbox_bitmap_channels_for_ce(
	uint8_t chan_mode,
	uint8_t **io_pix,
	uint32_t *io_size,
	int16_t *io_format)
{
	uint8_t *pix;
	uint32_t sz;
	int16_t fm;
	uint32_t i;

	if (!io_pix || !*io_pix || !io_size || !*io_size || !io_format)
		return;
	pix = *io_pix;
	sz = *io_size;
	fm = *io_format;

	if (chan_mode == _of_chan_hud_meter)
	{
		/* Inverse of OpenCE {3, 3, 3, 0}: CE_R=G=B=Xbox_A, CE_A=Xbox_R */
		if (fm == 3) /* a8y8: swap [Y, A] <-> [A, Y] */
		{
			for (i = 0; i + 2u <= sz; i += 2u)
			{
				uint8_t t = pix[i];
				pix[i] = pix[i + 1u];
				pix[i + 1u] = t;
			}
		}
		else if (fm == 11) /* a8r8g8b8 ([B, G, R, A]) */
		{
			for (i = 0; i + 4u <= sz; i += 4u)
			{
				uint8_t r = pix[i + 2u];
				uint8_t a = pix[i + 3u];
				pix[i + 0u] = a;
				pix[i + 1u] = a;
				pix[i + 2u] = a;
				pix[i + 3u] = r;
			}
		}
		else if (fm == 9) /* a4r4g4b4 */
		{
			for (i = 0; i + 2u <= sz; i += 2u)
			{
				uint16_t v = r_u16(pix + i);
				uint16_t a = (v >> 12) & 0xFu;
				uint16_t r = (v >> 8) & 0xFu;
				w_u16(pix + i, (uint16_t)((r << 12) | (a << 8) | (a << 4) | a));
			}
		}
		else if (fm == 8) /* a1r5g5b5 -> a8y8 */
		{
			for (i = 0; i + 2u <= sz; i += 2u)
			{
				uint16_t v = r_u16(pix + i);
				uint16_t r5 = (v >> 10) & 0x1Fu;
				pix[i + 0u] = (v & 0x8000u) ? 255u : 0u;
				pix[i + 1u] = of_expand5(r5);
			}
			*io_format = 3;
		}
	}
	else if (chan_mode == _of_chan_multipurpose)
	{
		/* Inverse of OpenCE {2, 1, 3, 0}: CE_R=Xbox_A, CE_G=Xbox_G, CE_B=Xbox_R, CE_A=Xbox_B */
		if (fm == 14) /* dxt1 -> dxt5 */
		{
			uint32_t blk_cnt = sz / 8u;
			uint8_t *dxt5 = (uint8_t *)malloc((size_t)blk_cnt * 16u);
			if (!dxt5 || blk_cnt == 0)
			{
				if (dxt5) free(dxt5);
				return;
			}
			for (i = 0; i < blk_cnt; i++)
				of_convert_dxt1_block_multipurpose_to_dxt5(pix + i * 8u, dxt5 + i * 16u);
			free(pix);
			*io_pix = dxt5;
			*io_size = blk_cnt * 16u;
			*io_format = 16; /* _bitmap_format_dxt5 */
		}
		else if (fm == 11 || fm == 10) /* a8r8g8b8 / x8r8g8b8 ([B, G, R, A]) */
		{
			for (i = 0; i + 4u <= sz; i += 4u)
			{
				uint8_t xb_b = pix[i + 0u];
				uint8_t xb_g = pix[i + 1u];
				uint8_t xb_r = pix[i + 2u];
				uint8_t xb_a = (fm == 10) ? 255u : pix[i + 3u];
				pix[i + 0u] = xb_r;
				pix[i + 1u] = xb_g;
				pix[i + 2u] = xb_a;
				pix[i + 3u] = xb_b;
			}
			if (fm == 10)
				*io_format = 11;
		}
		else if (fm == 15 || fm == 16) /* dxt3 / dxt5 -> dxt5 */
		{
			uint32_t blk_cnt = sz / 16u;
			uint8_t *dst = (uint8_t *)malloc((size_t)blk_cnt * 16u);
			if (!dst || blk_cnt == 0)
			{
				if (dst) free(dst);
				return;
			}
			for (i = 0; i < blk_cnt; i++)
			{
				uint8_t const *sblk = pix + i * 16u;
				uint8_t src_rgba[16][4];
				uint8_t dst_rgba[16][4];
				uint8_t pal[8];
				int p;
				of_decode_dxt_color_block(sblk + 8u, 0, src_rgba);
				if (fm == 15)
				{
					for (p = 0; p < 16; p++)
					{
						uint16_t row = r_u16(sblk + (uint32_t)(p / 4) * 2u);
						uint8_t a4 = (uint8_t)((row >> ((p % 4) * 4)) & 0xFu);
						src_rgba[p][3] = (uint8_t)((a4 << 4) | a4);
					}
				}
				else
				{
					uint64_t abits = 0;
					int k;
					pal[0] = sblk[0];
					pal[1] = sblk[1];
					if (pal[0] > pal[1])
					{
						for (k = 2; k < 8; k++)
							pal[k] = (uint8_t)(((8 - k) * pal[0] + (k - 1) * pal[1] + 3) / 7);
					}
					else
					{
						for (k = 2; k < 6; k++)
							pal[k] = (uint8_t)(((6 - k) * pal[0] + (k - 1) * pal[1] + 2) / 5);
						pal[6] = 0;
						pal[7] = 255;
					}
					for (k = 0; k < 6; k++)
						abits |= ((uint64_t)sblk[2 + k] << (k * 8));
					for (p = 0; p < 16; p++)
						src_rgba[p][3] = pal[(abits >> (p * 3)) & 7u];
				}
				for (p = 0; p < 16; p++)
				{
					dst_rgba[p][0] = src_rgba[p][3];
					dst_rgba[p][1] = src_rgba[p][1];
					dst_rgba[p][2] = src_rgba[p][0];
					dst_rgba[p][3] = src_rgba[p][2];
				}
				of_encode_dxt5_rgba_block(dst_rgba, dst + i * 16u);
			}
			free(pix);
			*io_pix = dst;
			*io_size = blk_cnt * 16u;
			*io_format = 16;
		}
	}
}

/* ---------- Xbox -> CE high-res HUD baking */

static int of_ascii_stricmp(char const *a, char const *b)
{
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;
		if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
		if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
		if (ca != cb)
			return (int)ca - (int)cb;
	}
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int of_hires_whitelist_tier(char const *name, uint8_t *out_tier, uint8_t *out_scale)
{
	static char const *const tier1_tags[] =
	{
		"ui\\hud\\bitmaps\\combined\\hud_unit_backgrounds",
		"ui\\hud\\bitmaps\\combined\\hud_unit_meters",
		"ui\\hud\\bitmaps\\combined\\hud_weapon_backgrounds",
		"ui\\hud\\bitmaps\\combined\\hud_ammo_outlines",
		"ui\\hud\\bitmaps\\combined\\hud_ammo_type_icons",
		"ui\\hud\\bitmaps\\combined\\hud_ammo_alphas",
		"ui\\hud\\bitmaps\\combined\\hud_ammo_meters",
		"ui\\hud\\bitmaps\\combined\\hud_reticles",
		"ui\\hud\\bitmaps\\sniper\\hud_reticles_scope",
		"ui\\hud\\bitmaps\\sniper\\sniper_scope_crosshairs2",
		"ui\\hud\\bitmaps\\sniper\\sniper_scope_crosshairs_sm",
	};
	static char const *const tier3_tags[] =
	{
		"ui\\hud\\bitmaps\\hud_sweeper",
		"ui\\hud\\bitmaps\\hud_sweeper_mask",
		"ui\\hud\\bitmaps\\hud_sensor_blip",
		"ui\\hud\\bitmaps\\hud_sensor_blip_custom",
		"weapons\\sniper rifle\\bitmaps\\angle_ticks",
		"weapons\\sniper rifle\\bitmaps\\angle_ticks2",
		"weapons\\sniper rifle\\bitmaps\\angle_ticks_mask",
	};
	size_t i;

	if (!name || !name[0])
		return 0;
	for (i = 0; i < sizeof(tier1_tags) / sizeof(tier1_tags[0]); i++)
	{
		if (of_ascii_stricmp(name, tier1_tags[i]) == 0)
		{
			*out_tier = 1;
			*out_scale = 4;
			return 1;
		}
	}
	if (of_ascii_stricmp(name, "ui\\hud\\bitmaps\\combined\\hud_counter_numbers") == 0)
	{
		*out_tier = 2;
		*out_scale = 2;
		return 1;
	}
	for (i = 0; i < sizeof(tier3_tags) / sizeof(tier3_tags[0]); i++)
	{
		if (of_ascii_stricmp(name, tier3_tags[i]) == 0)
		{
			*out_tier = 3;
			*out_scale = 4;
			return 1;
		}
	}
	return 0;
}

static uint32_t of_xbox_level0_bytes(int16_t w, int16_t h, int16_t fm)
{
	uint32_t bw, bh;
	if (w <= 0 || h <= 0)
		return 0;
	switch (fm)
	{
	case 0: case 1: case 2:
		return (uint32_t)w * (uint32_t)h;
	case 3: case 6: case 8: case 9:
		return (uint32_t)w * (uint32_t)h * 2u;
	case 10: case 11:
		return (uint32_t)w * (uint32_t)h * 4u;
	case 14: case 15: case 16:
		bw = (w > 4) ? ((uint32_t)w >> 2) : 1u;
		bh = (h > 4) ? ((uint32_t)h >> 2) : 1u;
		return bw * bh * (fm == 14 ? 8u : 16u);
	default:
		return 0;
	}
}

static int of_floor_log2(int32_t v)
{
	int l = 0;
	while (v > 1)
	{
		v >>= 1;
		l++;
	}
	return l;
}

static int of_hires_nonmeter_target_format(char const *tag_name, int16_t orig_fm)
{
	if (orig_fm == 0 || orig_fm == 1 || orig_fm == 2 || orig_fm == 3 || orig_fm == 11)
		return orig_fm;
	if (tag_name)
	{
		if (of_ascii_stricmp(tag_name, "ui\\hud\\bitmaps\\hud_sweeper") == 0)
			return 3; /* a8y8 */
		if (of_ascii_stricmp(tag_name, "ui\\hud\\bitmaps\\hud_sweeper_mask") == 0 ||
			of_ascii_stricmp(tag_name, "weapons\\sniper rifle\\bitmaps\\angle_ticks_mask") == 0)
			return 0; /* a8 */
		if (of_ascii_stricmp(tag_name, "ui\\hud\\bitmaps\\hud_sensor_blip") == 0 ||
			of_ascii_stricmp(tag_name, "ui\\hud\\bitmaps\\hud_sensor_blip_custom") == 0)
			return 2; /* ay8 */
	}
	return 11; /* a8r8g8b8 */
}

static void of_scan_xbox_hires_hud_bitmaps(struct of_transcode_ctx *ctx)
{
	int32_t i;

	ctx->hires_tag_tier = (uint8_t *)calloc((size_t)ctx->tag_count, 1u);
	ctx->hires_tag_scale = (uint8_t *)calloc((size_t)ctx->tag_count, 1u);
	ctx->hires_tag_bmp_base = (int32_t *)malloc((size_t)ctx->tag_count * sizeof(int32_t));
	ctx->hires_tag_bmp_count = (int32_t *)calloc((size_t)ctx->tag_count, sizeof(int32_t));
	if (!ctx->hires_tag_tier || !ctx->hires_tag_scale || !ctx->hires_tag_bmp_base || !ctx->hires_tag_bmp_count)
		return;
	for (i = 0; i < ctx->tag_count; i++)
		ctx->hires_tag_bmp_base[i] = -1;

	for (i = 0; i < ctx->tag_count; i++)
	{
		uint8_t tier = 0, scale = 0;
		uint32_t tag_va, bitm_off, bmp_va, bmp_off;
		int32_t bmp_cnt, bi, saved_cnt;
		int is_unit_bg, all_ok = 1;

		if (ctx->xb_group[i] != 'bitm' || !of_hires_whitelist_tier(ctx->xb_name[i], &tier, &scale))
			continue;

		tag_va = r_u32(ctx->xb + ctx->xb_inst_off + (uint32_t)i * 32u + 0x14u);
		if (!tag_va || !of_xb_va_to_off(ctx, tag_va, (uint32_t)sizeof(struct bitmap_group), &bitm_off))
			continue;
		if (r_s16(ctx->xb + bitm_off + 0x00u) == 4) /* _bitmap_group_type_interface_bitmaps */
			continue;

		bmp_cnt = r_s32(ctx->xb + bitm_off + 0x60u);
		bmp_va  = r_u32(ctx->xb + bitm_off + 0x64u);
		if (bmp_cnt <= 0 || !of_xb_va_to_off(ctx, bmp_va, (uint32_t)bmp_cnt * 0x30u, &bmp_off))
			continue;

		is_unit_bg = (of_ascii_stricmp(ctx->xb_name[i], "ui\\hud\\bitmaps\\combined\\hud_unit_backgrounds") == 0);
		saved_cnt = ctx->hires_bmp_plan_count;

		for (bi = 0; bi < bmp_cnt; bi++)
		{
			uint32_t eo = bmp_off + (uint32_t)bi * 0x30u;
			int16_t w = r_s16(ctx->xb + eo + 0x04u);
			int16_t h = r_s16(ctx->xb + eo + 0x06u);
			int16_t d = r_s16(ctx->xb + eo + 0x08u);
			int16_t tp = r_s16(ctx->xb + eo + 0x0Au);
			int16_t fm = r_s16(ctx->xb + eo + 0x0Cu);
			uint32_t pix_off = r_u32(ctx->xb + eo + 0x18u);
			uint32_t pix_sz = r_u32(ctx->xb + eo + 0x1Cu);
			uint32_t l0 = of_xbox_level0_bytes(w, h, fm);
			uint32_t crc;
			long asset;
			struct of_hires_bmp_plan plan;

			if (tp != 0 || d != 1 || w <= 0 || h <= 0 ||
				!of_power_of_two((uint16_t)w) || !of_power_of_two((uint16_t)h) ||
				l0 == 0 || pix_sz < l0 || pix_off < OF_HEADER_SIZE ||
				(uint64_t)pix_off + pix_sz > ctx->xb_size)
			{
				all_ok = 0;
				break;
			}

			crc = ~of_crc32_update(0xFFFFFFFFUL, ctx->xb + pix_off, l0);
			asset = hud_hires_find_xbox_asset(ctx->xb_name[i], (int)bi, (unsigned int)w, (unsigned int)h, crc);
			plan.asset = -1;
			plan.upscale_kind = 0;

			if (asset >= 0)
			{
				plan.asset = (int32_t)asset;
			}
			else if (is_unit_bg && bi >= 8 && bi <= 12 && w == 128 && h == 32 && fm == 2)
			{
				plan.upscale_kind = (uint8_t)((bi == 9 || bi == 10) ? 3 : 2);
			}
			else
			{
				all_ok = 0;
				break;
			}

			if (ctx->hires_bmp_plan_count >= ctx->hires_bmp_plan_cap)
			{
				int32_t ncap = ctx->hires_bmp_plan_cap ? ctx->hires_bmp_plan_cap * 2 : 128;
				struct of_hires_bmp_plan *grown = (struct of_hires_bmp_plan *)realloc(
					ctx->hires_bmp_plans, (size_t)ncap * sizeof(*grown));
				if (!grown)
				{
					all_ok = 0;
					break;
				}
				ctx->hires_bmp_plans = grown;
				ctx->hires_bmp_plan_cap = ncap;
			}
			ctx->hires_bmp_plans[ctx->hires_bmp_plan_count++] = plan;
		}

		if (!all_ok)
		{
			ctx->hires_bmp_plan_count = saved_cnt;
			continue;
		}
		ctx->hires_tag_tier[i] = tier;
		ctx->hires_tag_scale[i] = scale;
		ctx->hires_tag_bmp_base[i] = saved_cnt;
		ctx->hires_tag_bmp_count[i] = bmp_cnt;
	}

	/* Safety check: never Tier-1 scale a bitmap used with _hud_crosshair_hide_outside_area_bit (0x10). */
	for (i = 0; i < ctx->tag_count; i++)
	{
		uint32_t tag_va, wphi_off, ch_va, ch_off;
		int32_t ch_cnt, ci;

		if (ctx->xb_group[i] != 'wphi')
			continue;
		tag_va = r_u32(ctx->xb + ctx->xb_inst_off + (uint32_t)i * 32u + 0x14u);
		if (!tag_va || !of_xb_va_to_off(ctx, tag_va, 0x9Cu, &wphi_off))
			continue;
		ch_cnt = r_s32(ctx->xb + wphi_off + 0x84u);
		ch_va  = r_u32(ctx->xb + wphi_off + 0x88u);
		if (ch_cnt <= 0 || !of_xb_va_to_off(ctx, ch_va, (uint32_t)ch_cnt * 0x68u, &ch_off))
			continue;
		for (ci = 0; ci < ch_cnt; ci++)
		{
			uint32_t co = ch_off + (uint32_t)ci * 0x68u;
			uint32_t bh = r_u32(ctx->xb + co + 0x24u + 12u);
			uint32_t b_idx = bh & 0xFFFFu;
			int32_t ic, mi;
			uint32_t iva, ioff;
			if (bh == 0xFFFFFFFFu || b_idx >= (uint32_t)ctx->tag_count ||
				ctx->xb_handle[b_idx] != bh || ctx->hires_tag_tier[b_idx] != 1)
				continue;
			ic  = r_s32(ctx->xb + co + 0x34u);
			iva = r_u32(ctx->xb + co + 0x38u);
			if (ic <= 0 || !of_xb_va_to_off(ctx, iva, (uint32_t)ic * 0x6Cu, &ioff))
				continue;
			for (mi = 0; mi < ic; mi++)
			{
				if ((r_u32(ctx->xb + ioff + (uint32_t)mi * 0x6Cu + 0x48u) & 0x10u) != 0u)
				{
					ctx->hires_tag_tier[b_idx] = 0;
					ctx->hires_tag_scale[b_idx] = 0;
				}
			}
		}
	}
}

static void of_downsample_rgba_box(
	uint8_t const *src,
	int32_t sw,
	int32_t sh,
	uint8_t *dst,
	int32_t dw,
	int32_t dh,
	int32_t k)
{
	int32_t y, x;
	uint32_t kk = (uint32_t)(k * k);
	uint32_t half = kk / 2u;

	if (k <= 1 && sw == dw && sh == dh)
	{
		memcpy(dst, src, (size_t)sw * (size_t)sh * 4u);
		return;
	}
	for (y = 0; y < dh; y++)
	{
		for (x = 0; x < dw; x++)
		{
			uint32_t r = 0, g = 0, b = 0, a = 0;
			int32_t sy, sx;
			uint8_t *o;
			for (sy = 0; sy < k; sy++)
			{
				uint8_t const *row = src + ((size_t)(y * k + sy) * (size_t)sw + (size_t)(x * k)) * 4u;
				for (sx = 0; sx < k; sx++)
				{
					r += row[sx * 4 + 0];
					g += row[sx * 4 + 1];
					b += row[sx * 4 + 2];
					a += row[sx * 4 + 3];
				}
			}
			o = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4u;
			o[0] = (uint8_t)((r + half) / kk);
			o[1] = (uint8_t)((g + half) / kk);
			o[2] = (uint8_t)((b + half) / kk);
			o[3] = (uint8_t)((a + half) / kk);
		}
	}
}

static void of_encode_rgba_to_ce_level(uint8_t const *rgba, int32_t w, int32_t h, int16_t fm, uint8_t *dst)
{
	int32_t n = w * h;
	int32_t i;

	switch (fm)
	{
	case 0: /* a8 */
	case 2: /* ay8 */
		for (i = 0; i < n; i++)
			dst[i] = rgba[i * 4 + 3];
		break;
	case 1: /* y8 */
		for (i = 0; i < n; i++)
			dst[i] = (uint8_t)(((uint32_t)rgba[i * 4 + 0] + rgba[i * 4 + 1] + rgba[i * 4 + 2] + 1u) / 3u);
		break;
	case 3: /* a8y8 ([Y, A]) */
		for (i = 0; i < n; i++)
		{
			dst[i * 2 + 0] = (uint8_t)(((uint32_t)rgba[i * 4 + 0] + rgba[i * 4 + 1] + rgba[i * 4 + 2] + 1u) / 3u);
			dst[i * 2 + 1] = rgba[i * 4 + 3];
		}
		break;
	default: /* a8r8g8b8 ([B, G, R, A]) */
		for (i = 0; i < n; i++)
		{
			dst[i * 4 + 0] = rgba[i * 4 + 2];
			dst[i * 4 + 1] = rgba[i * 4 + 1];
			dst[i * 4 + 2] = rgba[i * 4 + 0];
			dst[i * 4 + 3] = rgba[i * 4 + 3];
		}
		break;
	}
}

static int of_build_hires_hud_bitmap(
	struct of_transcode_ctx *ctx,
	int32_t tag_idx,
	int32_t elem,
	uint32_t s_base,
	uint32_t d_base,
	int16_t w,
	int16_t h,
	int16_t fm,
	uint16_t fl,
	int16_t mips,
	uint32_t pix_off,
	uint32_t pix_sz)
{
	uint8_t tier;
	uint8_t scale;
	int32_t base, cnt;
	struct of_hires_bmp_plan const *plan;
	int16_t tw, th, rx, ry;
	unsigned long pw = 0, ph = 0;
	int is_cov = 0, is_pt = 0;
	uint8_t *src_rgba = NULL;
	uint8_t *out_pix = NULL;
	uint32_t out_sz = 0, rel;
	int16_t out_fm = fm, out_mips = 0;

	if (tag_idx < 0 || tag_idx >= ctx->tag_count || !ctx->hires_tag_tier || !ctx->hires_tag_tier[tag_idx])
		return 0;
	tier = ctx->hires_tag_tier[tag_idx];
	scale = ctx->hires_tag_scale[tag_idx];
	base = ctx->hires_tag_bmp_base[tag_idx];
	cnt = ctx->hires_tag_bmp_count[tag_idx];
	if (scale <= 1 || base < 0 || elem < 0 || elem >= cnt)
		return 0;
	plan = &ctx->hires_bmp_plans[base + elem];

	tw = (int16_t)(w * (int16_t)scale);
	th = (int16_t)(h * (int16_t)scale);
	if (tw <= 0 || th <= 0)
		return 0;

	if (plan->asset >= 0)
	{
		src_rgba = hud_hires_decode_asset_rgba((long)plan->asset, &pw, &ph, &is_cov, &is_pt);
		(void)is_pt;
		if (!src_rgba)
			return 0;
		if (pw < (unsigned long)tw || ph < (unsigned long)th ||
			(pw % (unsigned long)tw) != 0u || (ph % (unsigned long)th) != 0u ||
			(pw / (unsigned long)tw) != (ph / (unsigned long)th))
		{
			free(src_rgba);
			return 0;
		}
	}
	else if (plan->upscale_kind > 0)
	{
		uint32_t raw_sz = 0;
		uint8_t *raw_ay8 = openforge_unpack_xbox_bitmap_to_ce(
			ctx->xb + pix_off, pix_sz, w, h, 1, 0, fm, fl, mips, &raw_sz);
		uint32_t n = (uint32_t)w * (uint32_t)h;
		uint8_t *bgra;
		uint32_t p;

		if (!raw_ay8 || raw_sz < n)
		{
			if (raw_ay8) free(raw_ay8);
			return 0;
		}
		bgra = (uint8_t *)malloc((size_t)n * 4u);
		if (!bgra)
		{
			free(raw_ay8);
			return 0;
		}
		for (p = 0; p < n; p++)
		{
			uint8_t v = raw_ay8[p];
			bgra[p * 4u + 0u] = v;
			bgra[p * 4u + 1u] = v;
			bgra[p * 4u + 2u] = v;
			bgra[p * 4u + 3u] = v;
		}
		free(raw_ay8);
		src_rgba = hud_hires_upscale_xbox_bgra_4x(bgra, (unsigned long)w, (unsigned long)h, (long)plan->upscale_kind);
		free(bgra);
		if (!src_rgba)
			return 0;
		pw = (unsigned long)tw;
		ph = (unsigned long)th;
	}
	else
	{
		return 0;
	}

	if (is_cov)
	{
		/* HUD meter atlas: output in CE a8y8 [shape=Y, fill=A] at mipmap_count=0 (matches ALPHAKILL shader cleanly). */
		int32_t k = (int32_t)(pw / (unsigned long)tw);
		uint32_t kk = (uint32_t)(k * k);
		uint32_t cov_thresh = kk * 128u;
		int32_t y, x;

		out_fm = 3;
		out_mips = 0;
		out_sz = (uint32_t)tw * (uint32_t)th * 2u;
		out_pix = (uint8_t *)malloc(out_sz);
		if (!out_pix)
		{
			free(src_rgba);
			return 0;
		}

		for (y = 0; y < th; y++)
		{
			for (x = 0; x < tw; x++)
			{
				uint32_t g_sum = 0, a_sum = 0, b_sum = 0, a_cnt = 0;
				uint8_t best_r = 0;
				uint32_t best_score = 0;
				int32_t sy, sx;
				uint8_t *dst = out_pix + ((size_t)y * (size_t)tw + (size_t)x) * 2u;

				for (sy = 0; sy < k; sy++)
				{
					uint8_t const *row = src_rgba + ((size_t)(y * k + sy) * (size_t)pw + (size_t)(x * k)) * 4u;
					for (sx = 0; sx < k; sx++)
					{
						uint8_t pr = row[sx * 4 + 0];
						uint8_t pg = row[sx * 4 + 1];
						uint8_t pb = row[sx * 4 + 2];
						uint8_t pa = row[sx * 4 + 3];
						g_sum += pg;
						if (pa > 0)
						{
							a_sum += pa;
							b_sum += pb;
							a_cnt++;
							if (pr > 0)
							{
								uint32_t sc = ((uint32_t)pa << 8) | (uint32_t)pg;
								if (sc >= best_score)
								{
									best_score = sc;
									best_r = pr;
								}
							}
						}
					}
				}

				if (g_sum < cov_thresh || a_cnt == 0)
				{
					dst[0] = 0u;
					dst[1] = 0u;
				}
				else
				{
					uint32_t a_avg = (a_sum + a_cnt / 2u) / a_cnt;
					uint32_t fill = (best_r > 0) ? (uint32_t)best_r : ((b_sum + a_cnt / 2u) / a_cnt);
					if (a_avg == 0u) a_avg = 1u;
					if (a_avg > 255u) a_avg = 255u;
					if (fill > 255u) fill = 255u;
					dst[0] = (uint8_t)a_avg; /* CE shape (Y -> shader R/G/B) */
					dst[1] = (uint8_t)fill;  /* CE fill threshold (A -> shader A) */
				}
			}
		}
		free(src_rgba);
	}
	else
	{
		int32_t k = (int32_t)(pw / (unsigned long)tw);
		int bpp;
		uint8_t *lvl_rgba;
		uint32_t cursor = 0;
		int32_t lw = tw, lh = th;
		int16_t lvl;

		out_fm = (int16_t)of_hires_nonmeter_target_format(ctx->xb_name[tag_idx], fm);
		bpp = (out_fm == 0 || out_fm == 1 || out_fm == 2) ? 1 : (out_fm == 3 ? 2 : 4);
		out_mips = (int16_t)of_floor_log2(tw > th ? tw : th);

		lvl_rgba = (uint8_t *)malloc((size_t)tw * (size_t)th * 4u);
		if (!lvl_rgba)
		{
			free(src_rgba);
			return 0;
		}
		of_downsample_rgba_box(src_rgba, (int32_t)pw, (int32_t)ph, lvl_rgba, tw, th, k);
		free(src_rgba);

		for (lvl = 0; lvl <= out_mips; lvl++)
		{
			int32_t mw = (tw >> lvl) > 1 ? (tw >> lvl) : 1;
			int32_t mh = (th >> lvl) > 1 ? (th >> lvl) : 1;
			out_sz += (uint32_t)mw * (uint32_t)mh * (uint32_t)bpp;
		}
		out_pix = (uint8_t *)malloc(out_sz);
		if (!out_pix)
		{
			free(lvl_rgba);
			return 0;
		}

		for (lvl = 0; lvl <= out_mips; lvl++)
		{
			of_encode_rgba_to_ce_level(lvl_rgba, lw, lh, out_fm, out_pix + cursor);
			cursor += (uint32_t)lw * (uint32_t)lh * (uint32_t)bpp;
			if (lvl < out_mips)
			{
				int32_t nlw = (lw > 1) ? (lw >> 1) : 1;
				int32_t nlh = (lh > 1) ? (lh >> 1) : 1;
				uint8_t *next_rgba = (uint8_t *)malloc((size_t)nlw * (size_t)nlh * 4u);
				int32_t y, x;
				if (!next_rgba)
				{
					free(lvl_rgba);
					free(out_pix);
					return 0;
				}
				for (y = 0; y < nlh; y++)
				{
					int32_t sy0 = (lh > 1) ? (y * 2) : 0;
					int32_t sy1 = (lh > 1) ? (sy0 + 1) : sy0;
					uint8_t const *r0 = lvl_rgba + (size_t)sy0 * (size_t)lw * 4u;
					uint8_t const *r1 = lvl_rgba + (size_t)sy1 * (size_t)lw * 4u;
					for (x = 0; x < nlw; x++)
					{
						int32_t sx0 = (lw > 1) ? (x * 2) : 0;
						int32_t sx1 = (lw > 1) ? (sx0 + 1) : sx0;
						uint8_t *o = next_rgba + ((size_t)y * (size_t)nlw + (size_t)x) * 4u;
						int c;
						for (c = 0; c < 4; c++)
						{
							uint32_t sum = (uint32_t)r0[sx0 * 4 + c] + r0[sx1 * 4 + c] +
								r1[sx0 * 4 + c] + r1[sx1 * 4 + c];
							o[c] = (uint8_t)((sum + 2u) / 4u);
						}
					}
				}
				free(lvl_rgba);
				lvl_rgba = next_rgba;
				lw = nlw;
				lh = nlh;
			}
		}
		free(lvl_rgba);
	}

	rel = of_buf_alloc(&ctx->media_buf, out_sz, 32u);
	if (rel == 0xFFFFFFFFu)
	{
		free(out_pix);
		return 0;
	}
	memcpy(ctx->media_buf.data + rel, out_pix, out_sz);
	free(out_pix);
	if (!of_record_media_patch(ctx, d_base + 0x18u, rel))
		return 0;

	rx = r_s16(ctx->xb + s_base + 0x10u);
	ry = r_s16(ctx->xb + s_base + 0x12u);
	w_s16(ctx->tag_buf.data + d_base + 0x04u, tw);
	w_s16(ctx->tag_buf.data + d_base + 0x06u, th);
	w_s16(ctx->tag_buf.data + d_base + 0x0Cu, out_fm);
	w_u16(ctx->tag_buf.data + d_base + 0x0Eu, 0x0081u); /* POT | cached */
	w_s16(ctx->tag_buf.data + d_base + 0x10u, (int16_t)(rx * (int16_t)scale));
	w_s16(ctx->tag_buf.data + d_base + 0x12u, (int16_t)(ry * (int16_t)scale));
	w_s16(ctx->tag_buf.data + d_base + 0x14u, out_mips);
	w_u32(ctx->tag_buf.data + d_base + 0x18u, 0u);
	w_u32(ctx->tag_buf.data + d_base + 0x1Cu, out_sz);
	w_u32(ctx->tag_buf.data + d_base + 0x20u, (uint32_t)ctx->xb_handle[tag_idx]);
	w_u32(ctx->tag_buf.data + d_base + 0x24u, 0xFFFFFFFFu);
	w_u32(ctx->tag_buf.data + d_base + 0x28u, 0u);
	w_u32(ctx->tag_buf.data + d_base + 0x2Cu, 0u);
	(void)tier;
	return 1;
}

static int of_ce_va_to_off(struct of_transcode_ctx const *ctx, uint32_t va, uint32_t need, uint32_t *out_off)
{
	uint32_t rel;
	if (va < OF_CE_TAG_BASE)
		return 0;
	rel = va - OF_CE_TAG_BASE;
	if (rel > ctx->tag_buf.size || need > ctx->tag_buf.size - rel)
		return 0;
	*out_off = rel;
	return 1;
}

static void of_scale_ce_hud_placement_for_bitm(
	struct of_transcode_ctx *ctx,
	uint32_t pl_off,
	uint32_t bitm_ref_off)
{
	uint32_t bh;
	uint32_t b_idx;
	float inv;
	uint16_t sfl;

	if (!ctx->hires_tag_tier || !ctx->hires_tag_scale)
		return;
	if (pl_off + 0x24u > ctx->tag_buf.size || bitm_ref_off + 16u > ctx->tag_buf.size)
		return;

	bh = r_u32(ctx->tag_buf.data + bitm_ref_off + 12u);
	if (bh == 0xFFFFFFFFu)
		return;
	b_idx = bh & 0xFFFFu;
	if (b_idx >= (uint32_t)ctx->tag_count || ctx->xb_handle[b_idx] != bh || ctx->xb_group[b_idx] != 'bitm')
		return;
	if (ctx->hires_tag_tier[b_idx] != 1 || ctx->hires_tag_scale[b_idx] <= 1)
		return;

	inv = 1.0f / (float)ctx->hires_tag_scale[b_idx];
	w_f32(ctx->tag_buf.data + pl_off + 0x04u, r_f32(ctx->tag_buf.data + pl_off + 0x04u) * inv);
	w_f32(ctx->tag_buf.data + pl_off + 0x08u, r_f32(ctx->tag_buf.data + pl_off + 0x08u) * inv);
	sfl = r_u16(ctx->tag_buf.data + pl_off + 0x0Cu);
	w_u16(ctx->tag_buf.data + pl_off + 0x0Cu, (uint16_t)(sfl & ~(1u << 2)));
}

static void of_patch_hires_hud_tags(struct of_transcode_ctx *ctx)
{
	int32_t i;

	if (!ctx->hires_tag_tier)
		return;

	for (i = 0; i < ctx->tag_count; i++)
	{
		uint32_t grp = ctx->xb_group[i];
		uint32_t tag_va = r_u32(ctx->tag_buf.data + 0x28u + (uint32_t)i * 32u + 0x14u);
		uint32_t tag_off;

		if (!tag_va)
			continue;

		if (grp == 'bitm' && ctx->hires_tag_tier[i] == 2)
		{
			if (of_ce_va_to_off(ctx, tag_va, (uint32_t)sizeof(struct bitmap_group), &tag_off))
			{
				uint16_t gfl = r_u16(ctx->tag_buf.data + tag_off + 0x06u);
				w_u16(ctx->tag_buf.data + tag_off + 0x06u, (uint16_t)(gfl | 0x0010u)); /* _bitmap_group_half_hud_scale_bit */
			}
		}
		else if (grp == 'unhi')
		{
			static uint32_t const fixed_pls[7] = { 0x24u, 0x8Cu, 0xF4u, 0x17Cu, 0x1E4u, 0x26Cu, 0x2D4u };
			size_t k;
			int32_t cnt, j;
			uint32_t va, blk_off;

			if (!of_ce_va_to_off(ctx, tag_va, 0x56Cu, &tag_off))
				continue;
			for (k = 0; k < 7; k++)
				of_scale_ce_hud_placement_for_bitm(ctx, tag_off + fixed_pls[k], tag_off + fixed_pls[k] + 0x24u);

			cnt = r_s32(ctx->tag_buf.data + tag_off + 0x3A4u);
			va  = r_u32(ctx->tag_buf.data + tag_off + 0x3A8u);
			if (cnt > 0 && of_ce_va_to_off(ctx, va, (uint32_t)cnt * 0x84u, &blk_off))
			{
				for (j = 0; j < cnt; j++)
				{
					uint32_t eo = blk_off + (uint32_t)j * 0x84u;
					of_scale_ce_hud_placement_for_bitm(ctx, eo + 0x00u, eo + 0x24u);
				}
			}

			cnt = r_s32(ctx->tag_buf.data + tag_off + 0x3CCu);
			va  = r_u32(ctx->tag_buf.data + tag_off + 0x3D0u);
			if (cnt > 0 && of_ce_va_to_off(ctx, va, (uint32_t)cnt * 0x144u, &blk_off))
			{
				for (j = 0; j < cnt; j++)
				{
					uint32_t eo = blk_off + (uint32_t)j * 0x144u;
					of_scale_ce_hud_placement_for_bitm(ctx, eo + 0x14u, eo + 0x38u);
					of_scale_ce_hud_placement_for_bitm(ctx, eo + 0x7Cu, eo + 0xA0u);
				}
			}
		}
		else if (grp == 'wphi')
		{
			static uint32_t const elem_blks[2] = { 0x60u, 0x6Cu };
			static uint32_t const item_blks[2][2] = { { 0x84u, 0x6Cu }, { 0x90u, 0x88u } };
			size_t b;
			int32_t cnt, j, ic, mi;
			uint32_t va, blk_off, iva, ioff;

			if (!of_ce_va_to_off(ctx, tag_va, 0x17Cu, &tag_off))
				continue;
			for (b = 0; b < 2; b++)
			{
				cnt = r_s32(ctx->tag_buf.data + tag_off + elem_blks[b] + 0u);
				va  = r_u32(ctx->tag_buf.data + tag_off + elem_blks[b] + 4u);
				if (cnt > 0 && of_ce_va_to_off(ctx, va, (uint32_t)cnt * 0xB4u, &blk_off))
				{
					for (j = 0; j < cnt; j++)
					{
						uint32_t eo = blk_off + (uint32_t)j * 0xB4u;
						of_scale_ce_hud_placement_for_bitm(ctx, eo + 0x24u, eo + 0x48u);
					}
				}
			}
			for (b = 0; b < 2; b++)
			{
				cnt = r_s32(ctx->tag_buf.data + tag_off + item_blks[b][0] + 0u);
				va  = r_u32(ctx->tag_buf.data + tag_off + item_blks[b][0] + 4u);
				if (cnt > 0 && of_ce_va_to_off(ctx, va, (uint32_t)cnt * 0x68u, &blk_off))
				{
					for (j = 0; j < cnt; j++)
					{
						uint32_t eo = blk_off + (uint32_t)j * 0x68u;
						ic  = r_s32(ctx->tag_buf.data + eo + 0x34u);
						iva = r_u32(ctx->tag_buf.data + eo + 0x38u);
						if (ic > 0 && of_ce_va_to_off(ctx, iva, (uint32_t)ic * item_blks[b][1], &ioff))
						{
							for (mi = 0; mi < ic; mi++)
								of_scale_ce_hud_placement_for_bitm(ctx, ioff + (uint32_t)mi * item_blks[b][1], eo + 0x24u);
						}
					}
				}
			}
		}
		else if (grp == 'grhi')
		{
			int32_t ic, mi;
			uint32_t iva, ioff;

			if (!of_ce_va_to_off(ctx, tag_va, 0x1F8u, &tag_off))
				continue;
			of_scale_ce_hud_placement_for_bitm(ctx, tag_off + 0x24u, tag_off + 0x48u);
			of_scale_ce_hud_placement_for_bitm(ctx, tag_off + 0x8Cu, tag_off + 0xB0u);
			ic  = r_s32(ctx->tag_buf.data + tag_off + 0x15Cu);
			iva = r_u32(ctx->tag_buf.data + tag_off + 0x160u);
			if (ic > 0 && of_ce_va_to_off(ctx, iva, (uint32_t)ic * 0x88u, &ioff))
			{
				for (mi = 0; mi < ic; mi++)
					of_scale_ce_hud_placement_for_bitm(ctx, ioff + (uint32_t)mi * 0x88u, tag_off + 0x14Cu);
			}
		}
	}
}

/* ---------- Xbox sbsp -> CE sbsp transcoder */

static void of_bsp_relocate_schema(
	struct of_transcode_ctx const *ctx,
	uint8_t *bsp,
	uint32_t bsp_ce_size,
	uint32_t xb_bsp_va,
	uint32_t xb_bsp_sz,
	uint32_t ce_bsp_va,
	struct tag_schema_definition const *def,
	uint32_t elem_off,
	int32_t elem_count,
	int depth)
{
	int32_t elem;
	struct tag_schema_field const *field;
	int32_t delta = (int32_t)(ce_bsp_va - xb_bsp_va);

	if (!def || !def->fields || elem_count <= 0 || depth > 24)
		return;

	for (elem = 0; elem < elem_count; elem++)
	{
		uint32_t base_off = elem_off + (uint32_t)elem * (uint32_t)def->size;
		if (base_off + (uint32_t)def->size > bsp_ce_size)
			break;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_off = base_off + (uint32_t)field->offset + (uint32_t)k * fstride;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub =
						(struct tag_schema_definition const *)field->definition;
					of_bsp_relocate_schema(ctx, bsp, bsp_ce_size, xb_bsp_va, xb_bsp_sz, ce_bsp_va, sub, f_off, 1, depth + 1);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child =
						(struct tag_schema_definition const *)field->definition;
					int32_t cnt = r_s32(bsp + f_off + 0);
					uint32_t addr = r_u32(bsp + f_off + 4);
					w_u32(bsp + f_off + 8, 0);
					if (cnt > 0 && child && child->size > 0 && addr >= xb_bsp_va && addr < xb_bsp_va + xb_bsp_sz)
					{
						uint32_t rel = addr - xb_bsp_va;
						uint32_t new_addr = (uint32_t)((int32_t)addr + delta);
						w_u32(bsp + f_off + 4, new_addr);
						of_bsp_relocate_schema(ctx, bsp, bsp_ce_size, xb_bsp_va, xb_bsp_sz, ce_bsp_va, child, rel, cnt, depth + 1);
					}
					else if (cnt <= 0 || addr == 0)
					{
						w_s32(bsp + f_off + 0, 0);
						w_u32(bsp + f_off + 4, 0);
					}
				}
				else if (field->type == _tag_schema_data)
				{
					int32_t sz = r_s32(bsp + f_off + 0);
					uint32_t addr = r_u32(bsp + f_off + 12);
					w_u32(bsp + f_off + 16, 0);
					if (sz > 0 && addr >= xb_bsp_va && addr < xb_bsp_va + xb_bsp_sz)
					{
						w_u32(bsp + f_off + 12, (uint32_t)((int32_t)addr + delta));
					}
					else if (sz <= 0)
					{
						w_s32(bsp + f_off + 0, 0);
						w_u32(bsp + f_off + 12, 0);
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					uint32_t ref_grp = r_u32(bsp + f_off + 0u);
					uint32_t h = r_u32(bsp + f_off + 12u);
					if (ref_grp == 'mode')
						w_u32(bsp + f_off + 0u, 'mod2');
					w_u32(bsp + f_off + 4u, of_resolve_name_va(ctx, h));
					w_s32(bsp + f_off + 8u, 0);
				}
			}
		}
	}
}

static int of_transcode_one_bsp(
	struct of_transcode_ctx *ctx,
	uint32_t file_off,
	uint32_t xb_size,
	uint32_t xb_va,
	uint32_t handle,
	struct of_bsp_output *out_bsp,
	char *err_buf,
	size_t err_buf_sz)
{
	struct tag_schema_group const *sbsp_grp = of_xbox_schema_group_get(OF_SBSP_SIG);
	uint32_t xb_root_va;
	uint32_t xb_root_off;
	int32_t lm_count;
	uint32_t lm_va;
	uint32_t lm_off;
	uint64_t total_uncomp = 0;
	int32_t lmi, mi;
	uint64_t ce_bsp_size64;
	uint32_t ce_bsp_size;
	uint32_t ce_bsp_va;
	uint8_t *bsp;
	uint32_t write_cursor;
	uint32_t env_vsz = (uint32_t)rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_uncompressed);
	uint32_t lm_vsz = (uint32_t)rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_uncompressed);
	uint32_t c_env_vsz = (uint32_t)rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	uint32_t c_lm_vsz = (uint32_t)rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);

	memset(out_bsp, 0, sizeof(*out_bsp));
	if (!sbsp_grp || !sbsp_grp->definition)
	{
		snprintf(err_buf, err_buf_sz, "missing 'sbsp' schema definition");
		return 0;
	}
	if (file_off < OF_HEADER_SIZE || xb_size < OF_STRUCTURE_BSP_HEADER_BYTES ||
		(uint64_t)file_off + xb_size > ctx->xb_size)
	{
		snprintf(err_buf, err_buf_sz, "Xbox BSP range out of bounds (off=0x%lX sz=0x%lX)",
			(unsigned long)file_off, (unsigned long)xb_size);
		return 0;
	}

	xb_root_va = r_u32(ctx->xb + file_off + 0x00u);
	if (r_u32(ctx->xb + file_off + 0x14u) != OF_SBSP_SIG ||
		xb_root_va < xb_va + OF_STRUCTURE_BSP_HEADER_BYTES ||
		(uint64_t)(xb_root_va - xb_va) + OF_STRUCTURE_BSP_BYTES > xb_size)
	{
		snprintf(err_buf, err_buf_sz, "invalid Xbox BSP header");
		return 0;
	}
	xb_root_off = xb_root_va - xb_va;
	lm_count = r_s32(ctx->xb + file_off + xb_root_off + 0x104u);
	lm_va = r_u32(ctx->xb + file_off + xb_root_off + 0x108u);
	if (lm_count > 0 && (lm_va < xb_va || (uint64_t)(lm_va - xb_va) + (uint64_t)(uint32_t)lm_count * 0x20u > xb_size))
	{
		snprintf(err_buf, err_buf_sz, "invalid Xbox BSP lightmaps block");
		return 0;
	}
	lm_off = (lm_count > 0) ? (lm_va - xb_va) : 0;

	/* Pass A: exact uncompressed vertex expansion size */
	for (lmi = 0; lmi < lm_count; lmi++)
	{
		uint8_t const *lm = ctx->xb + file_off + lm_off + (uint32_t)lmi * 0x20u;
		int has_bm = (r_s16(lm + 0x00u) != -1);
		int32_t mat_cnt = r_s32(lm + 0x14u);
		uint32_t mat_va = r_u32(lm + 0x18u);
		uint32_t mat_off;
		if (mat_cnt <= 0)
			continue;
		if (mat_va < xb_va || (uint64_t)(mat_va - xb_va) + (uint64_t)(uint32_t)mat_cnt * 0x100u > xb_size)
		{
			snprintf(err_buf, err_buf_sz, "invalid Xbox BSP materials block");
			return 0;
		}
		mat_off = mat_va - xb_va;
		for (mi = 0; mi < mat_cnt; mi++)
		{
			uint8_t const *mat = ctx->xb + file_off + mat_off + (uint32_t)mi * 0x100u;
			int32_t vc = r_s32(mat + 0xB4u);
			int32_t lvc = has_bm ? vc : 0;
			if (vc > 0)
			{
				uint64_t add_b = (uint64_t)(uint32_t)vc * env_vsz + (uint64_t)(uint32_t)lvc * lm_vsz;
				uint64_t aligned = (add_b + 15ULL) & ~15ULL;
				if (aligned > (uint64_t)OF_CE_CACHE_CAP - total_uncomp)
				{
					snprintf(err_buf, err_buf_sz, "CE BSP exceeds 23 MB cache capacity");
					return 0;
				}
				total_uncomp += aligned;
			}
		}
	}

	ce_bsp_size64 = (((uint64_t)xb_size + total_uncomp) + 31ULL) & ~31ULL;
	if (ce_bsp_size64 >= (uint64_t)(OF_CE_CACHE_CAP - 0x40000u))
	{
		snprintf(err_buf, err_buf_sz, "CE BSP exceeds 23 MB cache capacity");
		return 0;
	}
	ce_bsp_size = (uint32_t)ce_bsp_size64;
	ce_bsp_va = OF_CE_TAG_BASE + OF_CE_CACHE_CAP - ce_bsp_size;

	bsp = (uint8_t *)calloc(1, ce_bsp_size);
	if (!bsp)
	{
		snprintf(err_buf, err_buf_sz, "out of memory allocating CE BSP");
		return 0;
	}
	memcpy(bsp, ctx->xb + file_off, xb_size);

	/* Clear Xbox vertex/lightmap buffer arrays in BSP header and set rebased root VA */
	w_u32(bsp + 0x00u, ce_bsp_va + xb_root_off);
	memset(bsp + 0x04u, 0, 16u);
	w_u32(bsp + 0x14u, OF_SBSP_SIG);

	/* Rebase all schema pointers within original Xbox BSP range FIRST */
	of_bsp_relocate_schema(ctx, bsp, ce_bsp_size, xb_va, xb_size, ce_bsp_va, sbsp_grp->definition, xb_root_off, 1, 0);

	/* Pass B: decompress compressed Xbox BSP geometry into appended uncompressed buffer */
	write_cursor = OF_ALIGN_UP(xb_size, 16u);
	for (lmi = 0; lmi < lm_count; lmi++)
	{
		uint8_t const *lm_src = ctx->xb + file_off + lm_off + (uint32_t)lmi * 0x20u;
		int has_bm = (r_s16(lm_src + 0x00u) != -1);
		int32_t mat_cnt = r_s32(lm_src + 0x14u);
		uint32_t mat_va = r_u32(lm_src + 0x18u);
		uint32_t mat_off = (mat_cnt > 0) ? (mat_va - xb_va) : 0;

		for (mi = 0; mi < mat_cnt; mi++)
		{
			uint8_t const *mat_src = ctx->xb + file_off + mat_off + (uint32_t)mi * 0x100u;
			uint8_t *mat_dst = bsp + mat_off + (uint32_t)mi * 0x100u;
			int32_t vc = r_s32(mat_src + 0xB4u);
			int32_t lvc = has_bm ? vc : 0;
			uint32_t comp_sz = r_u32(mat_src + 0xECu);
			uint32_t comp_va = r_u32(mat_src + 0xF8u);
			uint64_t dst_bytes64 = (vc > 0) ? ((uint64_t)(uint32_t)vc * env_vsz + (uint64_t)(uint32_t)lvc * lm_vsz) : 0ULL;
			uint32_t dst_bytes = (dst_bytes64 <= (uint64_t)(ce_bsp_size - write_cursor)) ? (uint32_t)dst_bytes64 : 0u;
			uint32_t vi;

			/* Zero compressed vertex buffer runtime handles & compressed_vertex_data */
			w_s16(mat_dst + 0xB0u, _rasterizer_vertex_type_environment_uncompressed);
			w_s32(mat_dst + 0xB4u, vc);
			w_s32(mat_dst + 0xB8u, 0);
			w_u32(mat_dst + 0xBCu, 0);
			w_u32(mat_dst + 0xC0u, 0);

			w_s16(mat_dst + 0xC4u, _rasterizer_vertex_type_environment_lightmap_uncompressed);
			w_s32(mat_dst + 0xC8u, lvc);
			w_s32(mat_dst + 0xCCu, 0);
			w_u32(mat_dst + 0xD0u, 0);
			w_u32(mat_dst + 0xD4u, 0);

			memset(mat_dst + 0xECu, 0, 20u);

			if (vc > 0 && dst_bytes > 0)
			{
				uint64_t need_comp = (uint64_t)(uint32_t)vc * c_env_vsz + (uint64_t)(uint32_t)lvc * c_lm_vsz;
				uint8_t *dst_env = bsp + write_cursor;
				uint8_t *dst_lm = dst_env + (uint32_t)vc * env_vsz;

				if (comp_va >= xb_va && (uint64_t)(comp_va - xb_va) + need_comp <= xb_size && (uint64_t)comp_sz >= need_comp)
				{
					uint8_t const *src_env = ctx->xb + file_off + (comp_va - xb_va);
					uint8_t const *src_lm = src_env + (uint32_t)vc * c_env_vsz;
					rasterizer_geometry_uncompress_vertices(
						_rasterizer_vertex_type_environment_compressed,
						vc,
						dst_env,
						(long)((uint32_t)vc * env_vsz),
						(void *)src_env,
						(long)((uint32_t)vc * c_env_vsz));
					if (lvc > 0)
					{
						rasterizer_geometry_uncompress_vertices(
							_rasterizer_vertex_type_environment_lightmap_compressed,
							lvc,
							dst_lm,
							(long)((uint32_t)lvc * lm_vsz),
							(void *)src_lm,
							(long)((uint32_t)lvc * c_lm_vsz));
					}
					for (vi = 0; vi < (uint32_t)vc; vi++)
					{
						uint8_t *v = dst_env + vi * env_vsz;
						of_sanitize_vec3(v + 12);
						of_sanitize_vec3(v + 24);
						of_sanitize_vec3(v + 36);
					}
					for (vi = 0; vi < (uint32_t)lvc; vi++)
					{
						uint8_t *lv = dst_lm + vi * lm_vsz;
						of_sanitize_vec3(lv + 0);
					}
				}
				w_u32(mat_dst + 0xD8u, dst_bytes);
				w_u32(mat_dst + 0xDCu, 0);
				w_u32(mat_dst + 0xE0u, 0);
				w_u32(mat_dst + 0xE4u, ce_bsp_va + write_cursor);
				w_u32(mat_dst + 0xE8u, 0);
				write_cursor = OF_ALIGN_UP(write_cursor + dst_bytes, 16u);
			}
			else
			{
				memset(mat_dst + 0xD8u, 0, 20u);
			}
		}
	}

	out_bsp->data = bsp;
	out_bsp->size = ce_bsp_size;
	out_bsp->ce_va = ce_bsp_va;
	out_bsp->xb_va = xb_va;
	out_bsp->xb_size = xb_size;
	out_bsp->handle = handle;
	return 1;
}

/* ---------- Xbox mode part -> CE mod2 part conversion */

static int of_convert_xbox_model_part(
	struct of_transcode_ctx *ctx,
	uint8_t const *xb_part,
	struct of_ce_model_part *ce_part,
	int32_t node_limit)
{
	int16_t tri_type = r_s16(xb_part + 0x44u);
	int32_t tri_cnt = r_s32(xb_part + 0x48u);
	uint32_t tb_hw_va = r_u32(xb_part + 0x50u);
	int16_t vtx_type = r_s16(xb_part + 0x54u);
	int32_t vtx_cnt = r_s32(xb_part + 0x58u);
	uint32_t vb_hw_va = r_u32(xb_part + 0x64u);
	uint32_t tb_off, vb_off;
	uint32_t ib_data_va, vb_data_va;
	uint32_t i_off, v_off;
	uint32_t vtx_stride;
	uint32_t ic;
	uint32_t v_rel, i_rel;
	int32_t vi;
	uint32_t k;

	memset(ce_part, 0, sizeof(*ce_part));
	memcpy(ce_part, xb_part, 0x20u);

	if (node_limit <= 0)
		node_limit = 1;

	if (tri_type != 1 || tri_cnt < 1 || tri_cnt > 0x1FFFFFFF || vtx_cnt < 3 || vtx_cnt > 65535 ||
		!of_xb_va_to_off(ctx, tb_hw_va, 12u, &tb_off) ||
		!of_xb_va_to_off(ctx, vb_hw_va, 12u, &vb_off))
	{
		return 0;
	}
	ib_data_va = r_u32(ctx->xb + tb_off + 4u);
	vb_data_va = r_u32(ctx->xb + vb_off + 4u);
	vtx_stride = (vtx_type == _rasterizer_vertex_type_model_compressed) ? 32u : 68u;
	ic = (uint32_t)tri_cnt + 2u;
	if ((uint64_t)vtx_cnt * vtx_stride > ctx->xb_size || (uint64_t)(ic + 2u) * 2u > ctx->xb_size)
		return 0;

	if (!of_xb_va_to_off(ctx, vb_data_va, (uint32_t)vtx_cnt * vtx_stride, &v_off) ||
		!of_xb_va_to_off(ctx, ib_data_va, ic * 2u, &i_off))
	{
		return 0;
	}

	v_rel = of_buf_alloc(&ctx->model_verts, (uint32_t)vtx_cnt * 68u, 4u);
	i_rel = of_buf_alloc(&ctx->model_strips, (ic + 2u) * 2u, 4u);
	if (v_rel == 0xFFFFFFFFu || i_rel == 0xFFFFFFFFu)
		return 0;

	for (vi = 0; vi < vtx_cnt; vi++)
	{
		uint8_t const *vsrc = ctx->xb + v_off + (uint32_t)vi * vtx_stride;
		uint8_t *vdst = ctx->model_verts.data + v_rel + (uint32_t)vi * 68u;
		if (vtx_stride == 32u)
		{
			openforge_uncompress_xbox_model_vertex(vsrc, vdst, node_limit);
		}
		else
		{
			int16_t n0, n1;
			memcpy(vdst, vsrc, 68u);
			n0 = r_s16(vdst + 0x38u);
			n1 = r_s16(vdst + 0x3Au);
			if (n0 < 0 || n0 >= node_limit) w_s16(vdst + 0x38u, 0);
			if (n1 < 0 || n1 >= node_limit) w_s16(vdst + 0x3Au, 0);
		}
		of_sanitize_vec3(vdst + 12u);
		of_sanitize_vec3(vdst + 24u);
		of_sanitize_vec3(vdst + 36u);
	}

	memcpy(ctx->model_strips.data + i_rel, ctx->xb + i_off, ic * 2u);
	for (k = 0; k < ic; k++)
	{
		uint16_t iv = r_u16(ctx->model_strips.data + i_rel + k * 2u);
		if (iv >= (uint32_t)vtx_cnt)
		{
			uint16_t safe = (k > 0) ? r_u16(ctx->model_strips.data + i_rel + (k - 1u) * 2u) : 0u;
			if (safe >= (uint32_t)vtx_cnt)
				safe = 0u;
			w_u16(ctx->model_strips.data + i_rel + k * 2u, safe);
		}
	}
	w_u16(ctx->model_strips.data + i_rel + ic * 2u, 0xFFFFu);
	w_u16(ctx->model_strips.data + i_rel + (ic + 1u) * 2u, 0xFFFFu);

	ce_part->strip_type = 1;
	ce_part->strip_triangle_count = tri_cnt;
	ce_part->strip_offset = i_rel;
	ce_part->vertex_type = _rasterizer_vertex_type_model_uncompressed;
	ce_part->vertex_count = vtx_cnt;
	ce_part->vertex_offset = v_rel;
	ce_part->local_node_count = 0;
	ctx->total_model_parts++;
	return 1;
}

/* ---------- recursive Xbox -> CE schema repacker */

static int of_repack_schema(
	struct of_transcode_ctx *ctx,
	struct tag_schema_definition const *def,
	uint32_t src_off,
	uint32_t dst_off,
	int32_t count,
	uint32_t root_group,
	uint32_t tag_handle,
	int32_t model_nodes,
	int depth)
{
	int32_t elem;
	struct tag_schema_field const *field;

	if (!def || !def->fields || count <= 0 || depth > 24)
		return 1;

	for (elem = 0; elem < count; elem++)
	{
		uint32_t s_base = src_off + (uint32_t)elem * (uint32_t)def->size;
		uint32_t d_base = dst_off + (uint32_t)elem * (uint32_t)def->size;

		if (s_base + (uint32_t)def->size > ctx->xb_size || d_base + (uint32_t)def->size > ctx->tag_buf.size)
			break;

		/* Per-element media/runtime cleanup for bitm and snd! */
		if (root_group == 'bitm' && def == ctx->bitm_data_def)
		{
			int16_t w = r_s16(ctx->xb + s_base + 0x04u);
			int16_t h = r_s16(ctx->xb + s_base + 0x06u);
			int16_t d = r_s16(ctx->xb + s_base + 0x08u);
			int16_t tp = r_s16(ctx->xb + s_base + 0x0Au);
			int16_t fm = r_s16(ctx->xb + s_base + 0x0Cu);
			uint16_t fl = r_u16(ctx->xb + s_base + 0x0Eu);
			int16_t mips = r_s16(ctx->xb + s_base + 0x14u);
			uint32_t pix_off = r_u32(ctx->xb + s_base + 0x18u);
			uint32_t pix_sz = r_u32(ctx->xb + s_base + 0x1Cu);
			int32_t b_tag_idx = (int32_t)(tag_handle & 0xFFFFu);

			if (of_build_hires_hud_bitmap(ctx, b_tag_idx, elem, s_base, d_base, w, h, fm, fl, mips, pix_off, pix_sz))
			{
				continue;
			}
			else
			{
				uint32_t ce_pix_sz = 0;
				uint8_t *ce_pix = NULL;

				if (pix_sz > 0 && pix_off >= OF_HEADER_SIZE && (uint64_t)pix_off + pix_sz <= ctx->xb_size)
				{
					ce_pix = openforge_unpack_xbox_bitmap_to_ce(
						ctx->xb + pix_off, pix_sz, w, h, d, tp, fm, fl, mips, &ce_pix_sz);
				}
				if (ce_pix && ce_pix_sz > 0)
				{
					uint8_t chan_mode = of_get_bitmap_channel_mode(ctx, b_tag_idx, elem);
					uint32_t rel;
					if (chan_mode != _of_chan_none)
					{
						int16_t orig_fm = fm;
						of_convert_xbox_bitmap_channels_for_ce(chan_mode, &ce_pix, &ce_pix_sz, &fm);
						if (fm != orig_fm)
							w_s16(ctx->tag_buf.data + d_base + 0x0Cu, fm);
					}
					rel = of_buf_alloc(&ctx->media_buf, ce_pix_sz, 32u);
					if (rel == 0xFFFFFFFFu)
					{
						free(ce_pix);
						return 0;
					}
					memcpy(ctx->media_buf.data + rel, ce_pix, ce_pix_sz);
					free(ce_pix);
					if (!of_record_media_patch(ctx, d_base + 0x18u, rel))
						return 0;
					w_u32(ctx->tag_buf.data + d_base + 0x18u, 0u);
					w_u32(ctx->tag_buf.data + d_base + 0x1Cu, ce_pix_sz);
				}
				else
				{
					if (ce_pix)
						free(ce_pix);
					w_u32(ctx->tag_buf.data + d_base + 0x18u, 0u);
					w_u32(ctx->tag_buf.data + d_base + 0x1Cu, 0u);
				}
				fl &= (uint16_t)~(0x0008u | 0x0100u);
				if (tp == 0 && fm < 14 && (!of_power_of_two((uint16_t)w) || !of_power_of_two((uint16_t)h)))
					fl = (uint16_t)((fl | 0x0010u) & ~0x0001u);
				w_u16(ctx->tag_buf.data + d_base + 0x0Eu, fl);
				w_u32(ctx->tag_buf.data + d_base + 0x20u, tag_handle);
				w_u32(ctx->tag_buf.data + d_base + 0x24u, 0xFFFFFFFFu);
				w_u32(ctx->tag_buf.data + d_base + 0x28u, 0u);
				w_u32(ctx->tag_buf.data + d_base + 0x2Cu, 0u);
			}
		}
		else if (root_group == 'snd!' && def == ctx->snd_perm_def)
		{
			uint32_t ssz = r_u32(ctx->xb + s_base + 0x40u);
			uint32_t sfl = r_u32(ctx->xb + s_base + 0x44u);
			uint32_t sfo = r_u32(ctx->xb + s_base + 0x48u);
			w_u32(ctx->tag_buf.data + d_base + 0x34u, 0xFFFFFFFFu);
			w_u32(ctx->tag_buf.data + d_base + 0x38u, 0u);
			w_u32(ctx->tag_buf.data + d_base + 0x3Cu, 0u);
			if (ssz > 0 && sfo >= OF_HEADER_SIZE && (uint64_t)sfo + ssz <= ctx->xb_size)
			{
				uint32_t rel = of_buf_alloc(&ctx->media_buf, ssz, 32u);
				if (rel == 0xFFFFFFFFu)
					return 0;
				memcpy(ctx->media_buf.data + rel, ctx->xb + sfo, ssz);
				if (!of_record_media_patch(ctx, d_base + 0x48u, rel))
					return 0;
				w_u32(ctx->tag_buf.data + d_base + 0x44u, sfl & ~1u);
				w_u32(ctx->tag_buf.data + d_base + 0x48u, 0u);
				w_u32(ctx->tag_buf.data + d_base + 0x4Cu, 0u);
				w_u32(ctx->tag_buf.data + d_base + 0x50u, 0u);
			}
			else
			{
				memset(ctx->tag_buf.data + d_base + 0x40u, 0, 20u);
			}
		}

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t sf = s_base + (uint32_t)field->offset + (uint32_t)k * fstride;
				uint32_t df = d_base + (uint32_t)field->offset + (uint32_t)k * fstride;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub =
						(struct tag_schema_definition const *)field->definition;
					if (!of_repack_schema(ctx, sub, sf, df, 1, root_group, tag_handle, model_nodes, depth + 1))
						return 0;
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child =
						(struct tag_schema_definition const *)field->definition;
					int32_t cnt = r_s32(ctx->xb + sf + 0);
					uint32_t va = r_u32(ctx->xb + sf + 4);
					uint32_t child_src_off;

					w_u32(ctx->tag_buf.data + df + 8u, 0u);
					if ((root_group == 'mode' || root_group == 'mod2') &&
						def == ctx->mode_geom_def && field->name && strcmp(field->name, "parts") == 0)
					{
						if (cnt > 0 && (uint64_t)(uint32_t)cnt * 0x84u <= 0x4000000ULL &&
							of_xb_va_to_off(ctx, va, (uint32_t)cnt * 0x68u, &child_src_off))
						{
							uint32_t child_dst_off = of_buf_alloc(&ctx->tag_buf, (uint32_t)cnt * 0x84u, 4u);
							int32_t pi;
							if (child_dst_off == 0xFFFFFFFFu)
								return 0;
							w_s32(ctx->tag_buf.data + df + 0u, cnt);
							w_u32(ctx->tag_buf.data + df + 4u, OF_CE_TAG_BASE + child_dst_off);
							for (pi = 0; pi < cnt; pi++)
							{
								struct of_ce_model_part ce_part;
								of_convert_xbox_model_part(
									ctx,
									ctx->xb + child_src_off + (uint32_t)pi * 0x68u,
									&ce_part,
									model_nodes);
								memcpy(ctx->tag_buf.data + child_dst_off + (uint32_t)pi * 0x84u, &ce_part, 0x84u);
							}
						}
						else
						{
							w_s32(ctx->tag_buf.data + df + 0u, 0);
							w_u32(ctx->tag_buf.data + df + 4u, 0u);
						}
						continue;
					}

					if (cnt <= 0 || !child || child->size <= 0 ||
						(uint64_t)(uint32_t)cnt * (uint64_t)(uint32_t)child->size > ctx->xb_size ||
						!of_xb_va_to_off(ctx, va, (uint32_t)cnt * (uint32_t)child->size, &child_src_off))
					{
						w_s32(ctx->tag_buf.data + df + 0u, 0);
						w_u32(ctx->tag_buf.data + df + 4u, 0u);
					}
					else
					{
						uint32_t bytes = (uint32_t)cnt * (uint32_t)child->size;
						uint32_t child_dst_off = of_buf_alloc(&ctx->tag_buf, bytes, 4u);
						if (child_dst_off == 0xFFFFFFFFu)
							return 0;
						memcpy(ctx->tag_buf.data + child_dst_off, ctx->xb + child_src_off, bytes);
						w_s32(ctx->tag_buf.data + df + 0u, cnt);
						w_u32(ctx->tag_buf.data + df + 4u, OF_CE_TAG_BASE + child_dst_off);
						if (!of_repack_schema(ctx, child, child_src_off, child_dst_off, cnt, root_group, tag_handle, model_nodes, depth + 1))
							return 0;
					}
				}
				else if (field->type == _tag_schema_data)
				{
					int32_t sz = r_s32(ctx->xb + sf + 0u);
					uint32_t va = r_u32(ctx->xb + sf + 12u);
					uint32_t d_src_off;

					w_u32(ctx->tag_buf.data + df + 4u, 0u);
					w_u32(ctx->tag_buf.data + df + 8u, 0u);
					w_u32(ctx->tag_buf.data + df + 16u, 0u);
					if (sz > 0 && of_xb_va_to_off(ctx, va, (uint32_t)sz, &d_src_off))
					{
						uint32_t d_dst_off = of_buf_alloc(&ctx->tag_buf, (uint32_t)sz, 4u);
						if (d_dst_off == 0xFFFFFFFFu)
							return 0;
						memcpy(ctx->tag_buf.data + d_dst_off, ctx->xb + d_src_off, (uint32_t)sz);
						w_s32(ctx->tag_buf.data + df + 0u, sz);
						w_u32(ctx->tag_buf.data + df + 12u, OF_CE_TAG_BASE + d_dst_off);
					}
					else
					{
						w_s32(ctx->tag_buf.data + df + 0u, 0);
						w_u32(ctx->tag_buf.data + df + 12u, 0u);
					}
				}
				else if (field->type == _tag_schema_file_data)
				{
					if (!(root_group == 'snd!' && def == ctx->snd_perm_def))
					{
						memset(ctx->tag_buf.data + df, 0, 20u);
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					uint32_t ref_grp = r_u32(ctx->xb + sf + 0u);
					uint32_t h = r_u32(ctx->xb + sf + 12u);
					if (ref_grp == 'mode')
						w_u32(ctx->tag_buf.data + df + 0u, 'mod2');
					w_u32(ctx->tag_buf.data + df + 4u, of_resolve_name_va(ctx, h));
					w_s32(ctx->tag_buf.data + df + 8u, 0);
				}
			}
		}
	}
	return 1;
}

/* ---------- public transcoder */

int openforge_transcode_xbox_v5_to_ce_v609(
	uint8_t const *xbox_raw,
	uint32_t xbox_raw_size,
	uint8_t **out_ce_buf,
	uint32_t *out_ce_size,
	char *err_buf,
	size_t err_buf_sz)
{
	struct of_transcode_ctx ctx;
	uint8_t *decomp_alloc = NULL;
	uint32_t decomp_len;
	uint32_t tag_off, tag_sz;
	uint32_t inst_va, scnr_handle, map_id;
	int32_t tag_count, i;
	uint32_t scnr_va, scnr_off;
	int32_t bsp_cnt;
	uint32_t bsp_va, bsp_ref_off;
	struct of_buf final_map;
	uint32_t media_base_foff = 0, vtx_base_foff = 0, idx_base_foff = 0, tag_base_foff = 0;
	uint32_t scnr_ce_foff = 0;
	uint32_t crc;
	struct tag_schema_group const *bitm_grp = of_xbox_schema_group_get('bitm');
	struct tag_schema_group const *snd_grp = of_xbox_schema_group_get('snd!');
	struct tag_schema_group const *mode_grp = of_xbox_schema_group_get('mode');
	int ok = 0;

	if (err_buf && err_buf_sz > 0)
		err_buf[0] = '\0';
	if (out_ce_buf) *out_ce_buf = NULL;
	if (out_ce_size) *out_ce_size = 0;
	memset(&ctx, 0, sizeof(ctx));

	if (!xbox_raw || xbox_raw_size < OF_HEADER_SIZE)
	{
		snprintf(err_buf, err_buf_sz, "Xbox map too small");
		return 0;
	}
	if (r_u32(xbox_raw + 0x00u) != OF_CACHE_HEAD_SIG ||
		r_u32(xbox_raw + 0x7FCu) != OF_CACHE_FOOT_SIG ||
		r_s32(xbox_raw + 0x04u) != CACHE_FILE_VERSION_XBOX)
	{
		snprintf(err_buf, err_buf_sz, "input is not an Xbox v5 cache");
		return 0;
	}

	tag_off = r_u32(xbox_raw + 0x10u);
	tag_sz = r_u32(xbox_raw + 0x14u);
	if ((uint64_t)tag_off + tag_sz > xbox_raw_size)
	{
		uLongf dst_len;
		uint64_t tag_end64 = (uint64_t)tag_off + (uint64_t)tag_sz;
		uint64_t req_len64;
		decomp_len = r_u32(xbox_raw + 0x08u);
		req_len64 = ((uint64_t)decomp_len < tag_end64) ? tag_end64 : (uint64_t)decomp_len;
		if (req_len64 < OF_HEADER_SIZE || req_len64 > 512ULL * 1024ULL * 1024ULL)
		{
			snprintf(err_buf, err_buf_sz, "invalid compressed Xbox map length %llu", (unsigned long long)req_len64);
			return 0;
		}
		decomp_len = (uint32_t)req_len64;
		decomp_alloc = (uint8_t *)malloc(decomp_len);
		if (!decomp_alloc)
		{
			snprintf(err_buf, err_buf_sz, "out of memory decompressing Xbox map");
			return 0;
		}
		memcpy(decomp_alloc, xbox_raw, OF_HEADER_SIZE);
		dst_len = (uLongf)(decomp_len - OF_HEADER_SIZE);
		{
			size_t got_len = 0;
			if (!of_zlib_decompress_bounded(
					xbox_raw + OF_HEADER_SIZE, (size_t)(xbox_raw_size - OF_HEADER_SIZE),
					decomp_alloc + OF_HEADER_SIZE, (size_t)dst_len, &got_len,
					(size_t)dst_len, OF_IO_MAX_RATIO_DEFAULT) ||
				(uint64_t)OF_HEADER_SIZE + (uint64_t)got_len < tag_end64)
			{
				free(decomp_alloc);
				snprintf(err_buf, err_buf_sz, "zlib decompression of Xbox map failed");
				return 0;
			}
			ctx.xb = decomp_alloc;
			ctx.xb_size = OF_HEADER_SIZE + (uint32_t)got_len;
		}
	}
	else
	{
		ctx.xb = xbox_raw;
		ctx.xb_size = xbox_raw_size;
	}

	ctx.xb_tag_off = tag_off;
	ctx.xb_tag_sz = tag_sz;
	if (tag_sz < 0x24u || r_u32(ctx.xb + tag_off + 0x20u) != OF_TAGS_SIG)
	{
		snprintf(err_buf, err_buf_sz, "Xbox tag index signature missing");
		goto cleanup;
	}

	inst_va = r_u32(ctx.xb + tag_off + 0x00u);
	scnr_handle = r_u32(ctx.xb + tag_off + 0x04u);
	map_id = r_u32(ctx.xb + tag_off + 0x08u);
	tag_count = r_s32(ctx.xb + tag_off + 0x0Cu);
	if (tag_count <= 0 || tag_count > 65535 ||
		!of_xb_va_to_off(&ctx, inst_va, (uint32_t)tag_count * 32u, &ctx.xb_inst_off))
	{
		snprintf(err_buf, err_buf_sz, "Xbox tag instance array out of bounds");
		goto cleanup;
	}
	ctx.tag_count = tag_count;
	ctx.scnr_idx = (int32_t)(scnr_handle & 0xFFFFu);
	if (ctx.scnr_idx < 0 || ctx.scnr_idx >= tag_count)
	{
		snprintf(err_buf, err_buf_sz, "invalid scenario tag index");
		goto cleanup;
	}

	ctx.ce_name_va = (uint32_t *)calloc((size_t)tag_count, sizeof(uint32_t));
	ctx.xb_group = (uint32_t *)calloc((size_t)tag_count, sizeof(uint32_t));
	ctx.xb_handle = (uint32_t *)calloc((size_t)tag_count, sizeof(uint32_t));
	ctx.xb_name = (char const **)calloc((size_t)tag_count, sizeof(char const *));
	if (!ctx.ce_name_va || !ctx.xb_group || !ctx.xb_handle || !ctx.xb_name)
	{
		snprintf(err_buf, err_buf_sz, "out of memory for tag metadata tables");
		goto cleanup;
	}

	of_buf_init(&ctx.tag_buf, tag_sz + 0x100000u);
	of_buf_init(&ctx.media_buf, 1024u * 1024u);
	of_buf_init(&ctx.model_verts, 512u * 1024u);
	of_buf_init(&ctx.model_strips, 128u * 1024u);
	of_buf_init(&final_map, ctx.xb_size + 0x400000u);
	ctx.lowest_bsp_va = OF_CE_TAG_BASE + OF_CE_CACHE_CAP;

	/* Locate nested block schemas used during per-element fixups */
	if (bitm_grp && bitm_grp->definition && bitm_grp->definition->fields)
	{
		struct tag_schema_field const *f;
		for (f = bitm_grp->definition->fields; f->type != _tag_schema_terminator; f++)
			if (f->type == _tag_schema_block && f->name && !strcmp(f->name, "bitmaps"))
				ctx.bitm_data_def = (struct tag_schema_definition const *)f->definition;
	}
	if (snd_grp && snd_grp->definition && snd_grp->definition->fields)
	{
		struct tag_schema_field const *f;
		for (f = snd_grp->definition->fields; f->type != _tag_schema_terminator; f++)
		{
			if (f->type == _tag_schema_block && f->name && !strcmp(f->name, "pitch_ranges"))
			{
				struct tag_schema_definition const *pr = (struct tag_schema_definition const *)f->definition;
				struct tag_schema_field const *pf;
				for (pf = pr->fields; pf->type != _tag_schema_terminator; pf++)
					if (pf->type == _tag_schema_block && pf->name && !strcmp(pf->name, "permutations"))
						ctx.snd_perm_def = (struct tag_schema_definition const *)pf->definition;
			}
		}
	}
	if (mode_grp && mode_grp->definition && mode_grp->definition->fields)
	{
		struct tag_schema_field const *f;
		for (f = mode_grp->definition->fields; f->type != _tag_schema_terminator; f++)
			if (f->type == _tag_schema_block && f->name && !strcmp(f->name, "geometries"))
				ctx.mode_geom_def = (struct tag_schema_definition const *)f->definition;
	}

	/* Reserve CE 0x28 header + tag instance array + 256 spare clone slots, then emit tag name strings */
	if (of_buf_alloc(&ctx.tag_buf, 0x28u + (uint32_t)(tag_count + 256) * 32u, 1u) == 0xFFFFFFFFu)
		goto cleanup;

	for (i = 0; i < tag_count; i++)
	{
		uint8_t const *src_inst = ctx.xb + ctx.xb_inst_off + (uint32_t)i * 32u;
		uint8_t *dst_inst;
		uint32_t grp = r_u32(src_inst + 0x00u);
		uint32_t h = r_u32(src_inst + 0x0Cu);
		uint32_t name_va = r_u32(src_inst + 0x10u);
		uint32_t name_off = 0;
		char const *nm = "";
		uint32_t slen, dst_nm_off;

		ctx.xb_group[i] = grp;
		ctx.xb_handle[i] = h;
		if (of_xb_va_to_off(&ctx, name_va, 1u, &name_off))
		{
			uint32_t max_len = ctx.xb_size - name_off;
			void const *nul = memchr(ctx.xb + name_off, 0, max_len < 256u ? max_len : 256u);
			if (nul)
				nm = (char const *)(ctx.xb + name_off);
		}
		slen = (uint32_t)strlen(nm) + 1u;
		ctx.xb_name[i] = nm;
		dst_nm_off = of_buf_alloc(&ctx.tag_buf, slen, 1u);
		if (dst_nm_off == 0xFFFFFFFFu)
			goto cleanup;
		dst_inst = ctx.tag_buf.data + 0x28u + (uint32_t)i * 32u;
		memcpy(ctx.tag_buf.data + dst_nm_off, nm, slen);
		ctx.ce_name_va[i] = OF_CE_TAG_BASE + dst_nm_off;

		w_u32(dst_inst + 0x00u, (grp == 'mode') ? 'mod2' : grp);
		w_u32(dst_inst + 0x04u, r_u32(src_inst + 0x04u));
		w_u32(dst_inst + 0x08u, r_u32(src_inst + 0x08u));
		w_u32(dst_inst + 0x0Cu, h);
		w_u32(dst_inst + 0x10u, ctx.ce_name_va[i]);
		w_u32(dst_inst + 0x14u, 0u);
		w_u32(dst_inst + 0x18u, 0u);
		w_u32(dst_inst + 0x1Cu, 0u);
	}

	/* Transcode each scenario structure BSP */
	scnr_va = r_u32(ctx.xb + ctx.xb_inst_off + (uint32_t)ctx.scnr_idx * 32u + 0x14u);
	if (!of_xb_va_to_off(&ctx, scnr_va, OF_SCENARIO_BYTES, &scnr_off))
	{
		snprintf(err_buf, err_buf_sz, "invalid Xbox scenario tag");
		goto cleanup;
	}
	bsp_cnt = r_s32(ctx.xb + scnr_off + 0x5A4u);
	bsp_va = r_u32(ctx.xb + scnr_off + 0x5A8u);
	if (bsp_cnt <= 0 || bsp_cnt > 32 ||
		!of_xb_va_to_off(&ctx, bsp_va, (uint32_t)bsp_cnt * 32u, &bsp_ref_off))
	{
		snprintf(err_buf, err_buf_sz, "invalid scenario structure_bsps block");
		goto cleanup;
	}
	ctx.bsp_count = bsp_cnt;
	for (i = 0; i < bsp_cnt; i++)
	{
		uint8_t const *bref = ctx.xb + bsp_ref_off + (uint32_t)i * 32u;
		if (!of_transcode_one_bsp(
				&ctx,
				r_u32(bref + 0x00u),
				r_u32(bref + 0x04u),
				r_u32(bref + 0x08u),
				r_u32(bref + 0x1Cu),
				&ctx.bsps[i],
				err_buf,
				err_buf_sz))
		{
			goto cleanup;
		}
		if (ctx.bsps[i].ce_va < ctx.lowest_bsp_va)
			ctx.lowest_bsp_va = ctx.bsps[i].ce_va;
	}

	/* Scan HUD meter & multipurpose bitmap usages and high-res HUD upgrades before repacking */
	of_scan_xbox_reordered_bitmaps(&ctx);
	of_scan_xbox_hires_hud_bitmaps(&ctx);

	/* Repack every non-BSP tag into CE tag heap */
	for (i = 0; i < tag_count; i++)
	{
		uint8_t const *src_inst = ctx.xb + ctx.xb_inst_off + (uint32_t)i * 32u;
		uint32_t grp = ctx.xb_group[i];
		uint32_t src_va = r_u32(src_inst + 0x14u);
		struct tag_schema_group const *sgrp;
		uint32_t src_tag_off, dst_tag_off;
		int32_t model_nodes = 0;

		if (grp == OF_SBSP_SIG || src_va == 0)
			continue;

		sgrp = of_xbox_schema_group_get(grp);
		{
			struct tag_schema_definition const *tag_def = NULL;
			if (grp == 'metr')
				tag_def = &of_metr_schema;
			else if (sgrp)
				tag_def = sgrp->definition;
			if (!tag_def || tag_def->size <= 0)
			{
				snprintf(err_buf, err_buf_sz, "missing schema for Xbox tag group 0x%08lX", (unsigned long)grp);
				goto cleanup;
			}
			if (!of_xb_va_to_off(&ctx, src_va, (uint32_t)tag_def->size, &src_tag_off))
				continue;

			dst_tag_off = of_buf_alloc(&ctx.tag_buf, (uint32_t)tag_def->size, 4u);
			if (dst_tag_off == 0xFFFFFFFFu)
				goto cleanup;

			memcpy(ctx.tag_buf.data + dst_tag_off, ctx.xb + src_tag_off, (uint32_t)tag_def->size);
			w_u32(ctx.tag_buf.data + 0x28u + (uint32_t)i * 32u + 0x14u, OF_CE_TAG_BASE + dst_tag_off);

			if (grp == 'mode')
			{
				model_nodes = r_s32(ctx.xb + src_tag_off + 0xB8u);
				w_u32(ctx.tag_buf.data + dst_tag_off + 0x00u,
					r_u32(ctx.xb + src_tag_off + 0x00u) & ~(1u << 1));
			}
			else if (grp == 'bitm')
			{
				memset(ctx.tag_buf.data + dst_tag_off + 0x30u, 0, 20u);
			}

			if (!of_repack_schema(&ctx, tag_def, src_tag_off, dst_tag_off, 1, grp, ctx.xb_handle[i], model_nodes, 0))
			{
				snprintf(err_buf, err_buf_sz, "out of memory repacking Xbox tags");
				goto cleanup;
			}
		}

		if (of_ce_shader_type_for_group(grp) >= 0)
			w_s16(ctx.tag_buf.data + dst_tag_off + 0x24u, of_ce_shader_type_for_group(grp));

		/* Patch scnr BSP references after repacking scnr */
		if (i == ctx.scnr_idx)
		{
			int32_t ce_bsp_cnt = r_s32(ctx.tag_buf.data + dst_tag_off + 0x5A4u);
			uint32_t ce_bsp_va = r_u32(ctx.tag_buf.data + dst_tag_off + 0x5A8u);
			uint32_t cur_foff = OF_HEADER_SIZE;
			int32_t bi;
			uint32_t ref_off = ce_bsp_va - OF_CE_TAG_BASE;
			for (bi = 0; bi < ce_bsp_cnt && bi < ctx.bsp_count; bi++)
			{
				ctx.bsps[bi].file_offset = cur_foff;
				w_u32(ctx.tag_buf.data + ref_off + (uint32_t)bi * 32u + 0x00u, ctx.bsps[bi].file_offset);
				w_u32(ctx.tag_buf.data + ref_off + (uint32_t)bi * 32u + 0x04u, ctx.bsps[bi].size);
				w_u32(ctx.tag_buf.data + ref_off + (uint32_t)bi * 32u + 0x08u, ctx.bsps[bi].ce_va);
				cur_foff += ctx.bsps[bi].size;
			}
			scnr_ce_foff = dst_tag_off;
		}
	}

	/* Rescale Tier-1 HUD placements and mark Tier-2 HUD digits with half_hud_scale */
	of_patch_hires_hud_tags(&ctx);

	/* Ensure tag heap fits cleanly below lowest BSP address inside CE 23 MB cache */
	if (ctx.tag_buf.size > ctx.lowest_bsp_va - OF_CE_TAG_BASE)
	{
		snprintf(err_buf, err_buf_sz,
			"CE tag data (%lu bytes) exceeds available room below BSP (%lu bytes)",
			(unsigned long)ctx.tag_buf.size,
			(unsigned long)(ctx.lowest_bsp_va - OF_CE_TAG_BASE));
		goto cleanup;
	}

	/* Assemble CE v609 file: Header(0x800) | BSPs (packed) | Raw Media | Model Data | Tag Data */
	if (of_buf_alloc(&final_map, OF_HEADER_SIZE, 1u) == 0xFFFFFFFFu)
		goto cleanup;
	memcpy(final_map.data, ctx.xb, OF_HEADER_SIZE);

	for (i = 0; i < ctx.bsp_count; i++)
	{
		uint32_t bfoff = of_buf_alloc(&final_map, ctx.bsps[i].size, 1u);
		if (bfoff == 0xFFFFFFFFu)
			goto cleanup;
		memcpy(final_map.data + bfoff, ctx.bsps[i].data, ctx.bsps[i].size);
	}

	if (ctx.media_buf.size > 0)
	{
		media_base_foff = of_buf_alloc(&final_map, ctx.media_buf.size, 32u);
		if (media_base_foff == 0xFFFFFFFFu)
			goto cleanup;
		memcpy(final_map.data + media_base_foff, ctx.media_buf.data, ctx.media_buf.size);
		for (i = 0; i < ctx.media_patch_count; i++)
		{
			uint32_t off = ctx.media_patches[i].tag_buf_off;
			w_u32(ctx.tag_buf.data + off, media_base_foff + ctx.media_patches[i].media_rel_off);
		}
	}

	vtx_base_foff = of_buf_alloc(&final_map, ctx.model_verts.size, 32u);
	if (vtx_base_foff == 0xFFFFFFFFu)
		goto cleanup;
	if (ctx.model_verts.size > 0)
		memcpy(final_map.data + vtx_base_foff, ctx.model_verts.data, ctx.model_verts.size);

	idx_base_foff = of_buf_alloc(&final_map, ctx.model_strips.size, 4u);
	if (idx_base_foff == 0xFFFFFFFFu)
		goto cleanup;
	if (ctx.model_strips.size > 0)
		memcpy(final_map.data + idx_base_foff, ctx.model_strips.data, ctx.model_strips.size);

	tag_base_foff = of_buf_alloc(&final_map, ctx.tag_buf.size, 32u);
	if (tag_base_foff == 0xFFFFFFFFu)
		goto cleanup;

	/* Finalize CE 0x28 tag header */
	w_u32(ctx.tag_buf.data + 0x00u, OF_CE_TAG_BASE + 0x28u);
	w_u32(ctx.tag_buf.data + 0x04u, scnr_handle);
	w_u32(ctx.tag_buf.data + 0x08u, map_id);
	w_s32(ctx.tag_buf.data + 0x0Cu, tag_count);
	w_s32(ctx.tag_buf.data + 0x10u, ctx.total_model_parts);
	w_u32(ctx.tag_buf.data + 0x14u, vtx_base_foff);
	w_s32(ctx.tag_buf.data + 0x18u, ctx.total_model_parts);
	w_u32(ctx.tag_buf.data + 0x1Cu, idx_base_foff - vtx_base_foff);
	w_u32(ctx.tag_buf.data + 0x20u, (idx_base_foff - vtx_base_foff) + ctx.model_strips.size);
	w_u32(ctx.tag_buf.data + 0x24u, OF_TAGS_SIG);

	memcpy(final_map.data + tag_base_foff, ctx.tag_buf.data, ctx.tag_buf.size);

	/* Finalize CE v609 file header */
	w_u32(final_map.data + 0x00u, OF_CACHE_HEAD_SIG);
	w_s32(final_map.data + 0x04u, CACHE_FILE_VERSION_CUSTOM_EDITION);
	w_u32(final_map.data + 0x08u, final_map.size);
	w_u32(final_map.data + 0x0Cu, 0u);
	w_u32(final_map.data + 0x10u, tag_base_foff);
	w_u32(final_map.data + 0x14u, ctx.tag_buf.size);
	memset(final_map.data + 0x40u, 0, 32u);
	memcpy(final_map.data + 0x40u, "01.00.00.0609", 13u);
	/* Keep header+tag metadata clean (zero FLG1 or yelo extensions) */
	memset(final_map.data + 0x68u, 0, OF_HEADER_SIZE - 4u - 0x68u);
	w_u32(final_map.data + 0x7FCu, OF_CACHE_FOOT_SIG);

	/* Exact CE CRC-32 checksum over BSPs + model_data + tag_data */
	crc = 0xFFFFFFFFUL;
	for (i = 0; i < ctx.bsp_count; i++)
		crc = of_crc32_update(crc, final_map.data + ctx.bsps[i].file_offset, ctx.bsps[i].size);
	crc = of_crc32_update(crc, final_map.data + vtx_base_foff,
		(idx_base_foff - vtx_base_foff) + ctx.model_strips.size);
	crc = of_crc32_update(crc, final_map.data + tag_base_foff, ctx.tag_buf.size);
	w_u32(final_map.data + 0x64u, crc);

	(void)scnr_ce_foff;
	*out_ce_buf = final_map.data;
	*out_ce_size = final_map.size;
	final_map.data = NULL;
	ok = 1;

cleanup:
	for (i = 0; i < ctx.bsp_count; i++)
		if (ctx.bsps[i].data)
			free(ctx.bsps[i].data);
	if (ctx.reordered_bitmaps) free(ctx.reordered_bitmaps);
	if (ctx.hires_bmp_plans) free(ctx.hires_bmp_plans);
	if (ctx.hires_tag_tier) free(ctx.hires_tag_tier);
	if (ctx.hires_tag_scale) free(ctx.hires_tag_scale);
	if (ctx.hires_tag_bmp_base) free(ctx.hires_tag_bmp_base);
	if (ctx.hires_tag_bmp_count) free(ctx.hires_tag_bmp_count);
	if (ctx.media_patches) free(ctx.media_patches);
	if (ctx.ce_name_va) free(ctx.ce_name_va);
	if (ctx.xb_group) free(ctx.xb_group);
	if (ctx.xb_handle) free(ctx.xb_handle);
	if (ctx.xb_name) free((void *)ctx.xb_name);
	of_buf_free(&ctx.tag_buf);
	of_buf_free(&ctx.media_buf);
	of_buf_free(&ctx.model_verts);
	of_buf_free(&ctx.model_strips);
	of_buf_free(&final_map);
	if (decomp_alloc)
		free(decomp_alloc);
	return ok;
}

/* ---------- strict vanilla OpenCE validation */

struct of_mem_ctx
{
	uint8_t const *data;
	uint32_t size;
};

static int of_mem_read(void *context, uint64_t offset, uint32_t size, void *buffer)
{
	struct of_mem_ctx const *m = (struct of_mem_ctx const *)context;
	if (!m || !m->data || offset > m->size || size > m->size - offset)
		return 0;
	if (size > 0)
		memcpy(buffer, m->data + (size_t)offset, size);
	return 1;
}

static int of_mcc_mem_read(void *context, uint32_t offset, uint32_t size, void *buffer)
{
	return of_mem_read(context, (uint64_t)offset, size, buffer);
}

extern void *openforge_host_valloc(void *addr, size_t size);
extern void openforge_host_vfree(void *addr);

struct of_file_ctx
{
	FILE *f;
	struct cache_file_source src;
};

static int of_file_read(void *context, uint64_t offset, uint32_t size, void *buffer)
{
	struct of_file_ctx *fc = (struct of_file_ctx *)context;
	if (!fc || !fc->f)
		return 0;
#ifdef _WIN32
	if (_fseeki64(fc->f, (__int64)offset, SEEK_SET) != 0)
		return 0;
#else
	if (fseeko(fc->f, (off_t)offset, SEEK_SET) != 0)
		return 0;
#endif
	return fread(buffer, 1, size, fc->f) == size;
}

static int of_try_open_res_map(
	char const *source_dir,
	enum resource_map_type rtype,
	char const *filename,
	struct of_file_ctx *out_ctx,
	struct resource_map *out_rmap)
{
	extern char const *platform_custom_edition_root(void);
	extern char const *platform_data_root(void);
	char cand[12][560];
	char const *ce_root;
	char const *data_root;
	int count = 0;
	int i;

	memset(out_ctx, 0, sizeof(*out_ctx));
	memset(out_rmap, 0, sizeof(*out_rmap));
	if (source_dir && source_dir[0])
		snprintf(cand[count++], sizeof(cand[0]), "%s/%s", source_dir, filename);
	snprintf(cand[count++], sizeof(cand[0]), "custom_maps/%s", filename);
	data_root = platform_data_root();
	if (data_root && data_root[0])
	{
		snprintf(cand[count++], sizeof(cand[0]), "%s/custom_maps/%s", data_root, filename);
		snprintf(cand[count++], sizeof(cand[0]), "%s/maps/%s", data_root, filename);
		snprintf(cand[count++], sizeof(cand[0]), "%s/%s", data_root, filename);
	}
	ce_root = platform_custom_edition_root();
	if (ce_root && ce_root[0])
		snprintf(cand[count++], sizeof(cand[0]), "%s/maps/%s", ce_root, filename);
	snprintf(cand[count++], sizeof(cand[0]), "C:/Program Files (x86)/Steam/steamapps/common/Halo The Master Chief Collection/halo1/maps/custom_edition/%s", filename);
	snprintf(cand[count++], sizeof(cand[0]), "C:/Program Files (x86)/Microsoft Games/Halo Custom Edition/maps/%s", filename);
	snprintf(cand[count++], sizeof(cand[0]), "C:/Program Files/Microsoft Games/Halo Custom Edition/maps/%s", filename);

	for (i = 0; i < count; i++)
	{
		long sz;
		FILE *fp = fopen(cand[i], "rb");
		if (!fp)
			continue;
		if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) <= 0 || fseek(fp, 0, SEEK_SET) != 0)
		{
			fclose(fp);
			continue;
		}
		out_ctx->f = fp;
		out_ctx->src.context = out_ctx;
		out_ctx->src.read = of_file_read;
		out_ctx->src.size = (uint32_t)sz;
		if (resource_map_open(&out_ctx->src, rtype, out_rmap) == _cache_file_status_ok)
			return 1;
		fclose(fp);
		memset(out_ctx, 0, sizeof(*out_ctx));
	}
	return 0;
}

int openforge_validate_ce_map_buffer_ex(
	uint8_t const *ce_buf,
	uint32_t ce_size,
	char const *label,
	char const *source_dir,
	int require_self_contained,
	char *err_buf,
	size_t err_buf_sz)
{
	struct of_mem_ctx mctx;
	struct cache_file_source src;
	struct cache_file_identity id;
	struct resource_map *res_maps[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct resource_map res_storage[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct of_file_ctx res_files[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct custom_edition_load_report load_rep;
	struct custom_edition_conversion_report conv_rep;
	uint32_t res_types = 0;
	uint8_t *tag_cache = NULL;
	int used_valloc = 0;
	enum cache_file_status st;
	int ok = 0;
	int rtype;

	if (err_buf && err_buf_sz > 0)
		err_buf[0] = '\0';
	memset(res_maps, 0, sizeof(res_maps));
	memset(res_storage, 0, sizeof(res_storage));
	memset(res_files, 0, sizeof(res_files));

	if (!ce_buf || ce_size < OF_HEADER_SIZE)
	{
		snprintf(err_buf, err_buf_sz, "empty CE map buffer");
		return 0;
	}
	if (require_self_contained && r_u32(ce_buf + 0x1FCu) == 0x464C4731u)
	{
		snprintf(err_buf, err_buf_sz, "CE map carries FLG1 trailer");
		return 0;
	}

	mctx.data = ce_buf;
	mctx.size = ce_size;
	src.context = &mctx;
	src.read = of_mem_read;
	src.size = ce_size;

	st = cache_file_identify(&src, &id);
	if (st != _cache_file_status_ok || id.format != _cache_file_format_custom_edition_cache)
	{
		snprintf(err_buf, err_buf_sz, "cache_file_identify failed: %s", cache_file_status_describe(st));
		return 0;
	}
	st = cache_file_resource_maps_needed(&src, &res_types);
	if (st != _cache_file_status_ok)
	{
		snprintf(err_buf, err_buf_sz, "resource_maps check failed: %s", cache_file_status_describe(st));
		return 0;
	}
	if (require_self_contained && res_types != 0)
	{
		snprintf(err_buf, err_buf_sz, "map still requires external resource maps (0x%lX)", (unsigned long)res_types);
		return 0;
	}

	if (res_types != 0)
	{
		static char const *const res_names[NUMBER_OF_RESOURCE_MAP_TYPES] = {
			NULL, "bitmaps.map", "sounds.map", "loc.map"
		};
		for (rtype = 1; rtype < NUMBER_OF_RESOURCE_MAP_TYPES; rtype++)
		{
			if ((res_types & (1u << rtype)) != 0)
			{
				if (of_try_open_res_map(source_dir, (enum resource_map_type)rtype,
						res_names[rtype], &res_files[rtype], &res_storage[rtype]))
				{
					res_maps[rtype] = &res_storage[rtype];
				}
				else
				{
					snprintf(err_buf, err_buf_sz, "required external resource map '%s' not found", res_names[rtype]);
					goto cleanup;
				}
			}
		}
	}

	tag_cache = (uint8_t *)openforge_host_valloc(
		(void *)CUSTOM_EDITION_TAG_CACHE_ADDRESS,
		STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES);
	if (tag_cache)
		used_valloc = 1;
	else
		tag_cache = (uint8_t *)malloc(STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES);

	if (!tag_cache)
	{
		snprintf(err_buf, err_buf_sz, "out of memory for CE validation cache");
		goto cleanup;
	}

	memset(&load_rep, 0, sizeof(load_rep));
	st = custom_edition_cache_load(&src, res_maps, tag_cache, STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES, &load_rep);
	if (st != _cache_file_status_ok)
	{
		snprintf(err_buf, err_buf_sz, "custom_edition_cache_load failed: %s (tag=%ld loc=0x%lX)",
			cache_file_status_describe(st), (long)load_rep.problem_tag_index, (unsigned long)load_rep.problem_location);
		goto cleanup;
	}
	if (load_rep.computed_checksum != id.checksum)
	{
		snprintf(err_buf, err_buf_sz, "checksum mismatch (got 0x%08lX, header 0x%08lX)",
			(unsigned long)load_rep.computed_checksum, (unsigned long)id.checksum);
		goto cleanup;
	}

	memset(&conv_rep, 0, sizeof(conv_rep));
	st = custom_edition_cache_convert(
		tag_cache,
		load_rep.tag_data_bytes + load_rep.resource_tag_bytes,
		id.name,
		&conv_rep,
		NULL);
	if (st != _cache_file_status_ok)
	{
		snprintf(err_buf, err_buf_sz, "custom_edition_cache_convert failed: %s", cache_file_status_describe(st));
		goto cleanup;
	}

	/* Validate scenario.hs_syntax_data integrity unconditionally */
	{
		uint32_t loaded_sz = load_rep.tag_data_bytes + load_rep.resource_tag_bytes;
		uint32_t scnr_va = r_u32(tag_cache + 0x28u + (uint32_t)load_rep.scenario_tag_index * 32u + 0x14u);
		if (scnr_va < CUSTOM_EDITION_TAG_CACHE_ADDRESS ||
			scnr_va - CUSTOM_EDITION_TAG_CACHE_ADDRESS + sizeof(struct scenario) > loaded_sz)
		{
			snprintf(err_buf, err_buf_sz, "scenario tag offset out of bounds");
			goto cleanup;
		}
		else
		{
			uint32_t scnr_off = scnr_va - CUSTOM_EDITION_TAG_CACHE_ADDRESS;
			uint32_t syn_sz = r_u32(tag_cache + scnr_off + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x00u);
			uint32_t syn_va = r_u32(tag_cache + scnr_off + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
			if (syn_sz > 0)
			{
				uint32_t syn_off = (syn_va >= CUSTOM_EDITION_TAG_CACHE_ADDRESS) ? (syn_va - CUSTOM_EDITION_TAG_CACHE_ADDRESS) : loaded_sz;
				if (syn_sz < 0x38u || ((syn_sz - 0x38u) % 20u) != 0 ||
					(uint64_t)syn_off + (uint64_t)syn_sz > (uint64_t)loaded_sz ||
					r_u32(tag_cache + syn_off + (uint32_t)offsetof(struct data_array, signature)) != 'd@t@')
				{
					snprintf(err_buf, err_buf_sz, "invalid scenario.hs_syntax_data (size=%lu)", (unsigned long)syn_sz);
					goto cleanup;
				}
			}
		}
	}

	/* Full pointer/schema validation when CE tag window 0x40440000 was mapped */
	if (used_valloc)
	{
		struct tag_validate_file_range ranges[2];
		uint32_t loaded_sz = load_rep.tag_data_bytes + load_rep.resource_tag_bytes;
		uint32_t range_sz = ce_size;
		uint32_t scnr_va = r_u32(tag_cache + 0x28u + (uint32_t)load_rep.scenario_tag_index * 32u + 0x14u);
		uint32_t scnr_off = scnr_va - CUSTOM_EDITION_TAG_CACHE_ADDRESS;
		int32_t bsp_cnt = r_s32(tag_cache + scnr_off + 0x5A4u);
		uint32_t bsp_va = r_u32(tag_cache + scnr_off + 0x5A8u);
		int32_t bi;

		if (res_types != 0)
		{
			for (rtype = 1; rtype < NUMBER_OF_RESOURCE_MAP_TYPES; rtype++)
			{
				if (res_maps[rtype] && res_files[rtype].src.size > range_sz)
					range_sz = res_files[rtype].src.size;
			}
		}

		memset(ranges, 0, sizeof(ranges));
		ranges[0].offset = 0;
		ranges[0].size = range_sz;
		if (!tag_validate_custom_edition_tags(
				tag_cache,
				(long)loaded_sz,
				STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES,
				ranges,
				1,
				label ? label : id.name))
		{
			snprintf(err_buf, err_buf_sz, "tag_validate_custom_edition_tags refused baked map");
			goto cleanup;
		}
		if (bsp_cnt > 0 && bsp_va >= CUSTOM_EDITION_TAG_CACHE_ADDRESS)
		{
			uint32_t bref_off = bsp_va - CUSTOM_EDITION_TAG_CACHE_ADDRESS;
			int32_t checked_cnt = (bsp_cnt < 32) ? bsp_cnt : 32;
			if ((uint64_t)bref_off + (uint64_t)(uint32_t)checked_cnt * 32u > (uint64_t)loaded_sz)
			{
				snprintf(err_buf, err_buf_sz, "BSP descriptor table out of bounds");
				goto cleanup;
			}
			for (bi = 0; bi < bsp_cnt && bi < 32; bi++)
			{
				uint8_t const *bref = tag_cache + bref_off + (uint32_t)bi * 32u;
				uint32_t foff = r_u32(bref + 0x00u);
				uint32_t bsz = r_u32(bref + 0x04u);
				uint32_t baddr = r_u32(bref + 0x08u);
				uint32_t bhandle = r_u32(bref + 0x1Cu);
				uint32_t dst_off;
				if (baddr < CUSTOM_EDITION_TAG_CACHE_ADDRESS + loaded_sz ||
					(uint64_t)(baddr - CUSTOM_EDITION_TAG_CACHE_ADDRESS) + (uint64_t)bsz > (uint64_t)STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES)
				{
					snprintf(err_buf, err_buf_sz, "BSP %ld address/size out of bounds", (long)bi);
					goto cleanup;
				}
				dst_off = baddr - CUSTOM_EDITION_TAG_CACHE_ADDRESS;
				if (!of_mem_read(&mctx, foff, bsz, tag_cache + dst_off))
				{
					snprintf(err_buf, err_buf_sz, "BSP %ld read failed", (long)bi);
					goto cleanup;
				}
				if (!tag_validate_structure_bsp((long)bhandle, tag_cache + dst_off, (long)bsz))
				{
					snprintf(err_buf, err_buf_sz, "tag_validate_structure_bsp refused BSP %ld", (long)bi);
					goto cleanup;
				}
			}
		}
	}

	ok = 1;

cleanup:
	for (rtype = 0; rtype < NUMBER_OF_RESOURCE_MAP_TYPES; rtype++)
	{
		if (res_maps[rtype])
			resource_map_close(res_maps[rtype]);
		if (res_files[rtype].f)
			fclose(res_files[rtype].f);
	}
	if (tag_cache)
	{
		if (used_valloc)
			openforge_host_vfree(tag_cache);
		else
			free(tag_cache);
	}
	return ok;
}

int openforge_validate_ce_map_buffer(
	uint8_t const *ce_buf,
	uint32_t ce_size,
	char const *label,
	char *err_buf,
	size_t err_buf_sz)
{
	return openforge_validate_ce_map_buffer_ex(ce_buf, ce_size, label, NULL, 1, err_buf, err_buf_sz);
}

int openforge_validate_ce_map_file_ex(
	char const *map_path,
	char const *source_dir,
	int require_self_contained,
	char *err_buf,
	size_t err_buf_sz)
{
	FILE *f;
	long sz;
	uint8_t *buf;
	int ok;

	if (!map_path || !map_path[0])
	{
		snprintf(err_buf, err_buf_sz, "missing map path");
		return 0;
	}
	f = fopen(map_path, "rb");
	if (!f)
	{
		snprintf(err_buf, err_buf_sz, "cannot open %s", map_path);
		return 0;
	}
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		snprintf(err_buf, err_buf_sz, "cannot size %s", map_path);
		return 0;
	}
	buf = (uint8_t *)malloc((size_t)sz);
	if (!buf)
	{
		fclose(f);
		snprintf(err_buf, err_buf_sz, "out of memory reading %s", map_path);
		return 0;
	}
	if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
	{
		free(buf);
		fclose(f);
		snprintf(err_buf, err_buf_sz, "short read on %s", map_path);
		return 0;
	}
	fclose(f);
	ok = openforge_validate_ce_map_buffer_ex(
		buf,
		(uint32_t)sz,
		map_path,
		source_dir,
		require_self_contained,
		err_buf,
		err_buf_sz);
	free(buf);
	return ok;
}

int openforge_validate_ce_map_file(
	char const *map_path,
	char *err_buf,
	size_t err_buf_sz)
{
	return openforge_validate_ce_map_file_ex(map_path, NULL, 1, err_buf, err_buf_sz);
}

int openforge_validate_mcc_map_buffer(
	uint8_t const *mcc_buf,
	uint32_t mcc_size,
	char const *label,
	struct mcc_cache_report *out_report,
	char *err_buf,
	size_t err_buf_sz)
{
	struct of_mem_ctx mctx;
	struct mcc_cache_source src;
	struct mcc_cache_report rep;
	enum mcc_cache_status st;

	(void)label;
	if (err_buf && err_buf_sz > 0)
		err_buf[0] = '\0';
	if (out_report)
		memset(out_report, 0, sizeof(*out_report));
	if (!mcc_buf || mcc_size < MCC_CACHE_HEADER_BYTES)
	{
		if (err_buf && err_buf_sz > 0)
			snprintf(err_buf, err_buf_sz, "empty MCC map buffer (%s)", label ? label : "mcc");
		return 0;
	}
	if (r_u32(mcc_buf + 0x1FCu) == 0x464C4731u)
	{
		if (err_buf && err_buf_sz > 0)
			snprintf(err_buf, err_buf_sz, "MCC map carries FLG1 trailer (%s)", label ? label : "mcc");
		return 0;
	}
	mctx.data = mcc_buf;
	mctx.size = mcc_size;
	src.context = &mctx;
	src.read = of_mcc_mem_read;
	src.size = mcc_size;
	memset(&rep, 0, sizeof(rep));
	st = mcc_cache_inspect(&src, &rep);
	if (out_report)
		*out_report = rep;
	if (st != MCC_CACHE_OK)
	{
		if (err_buf && err_buf_sz > 0)
		{
			snprintf(err_buf, err_buf_sz, "%s (%s: %s)",
				mcc_cache_status_string(st), rep.problem_path, rep.problem_detail);
		}
		return 0;
	}
	return 1;
}
