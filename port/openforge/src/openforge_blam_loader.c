/*
 * OPENFORGE_BLAM_LOADER.C
 *
 * Recursive HEK Loose Tag ('blam') Importer & Scanner for OpenForge.
 */

#ifndef HALO_RELEASE
#define HALO_RELEASE
#endif

#include "cseries/cseries.h"
#include "cache/cache_files.h"
#include "tag_files/tag_groups.h"
#include "tag_files/tag_files.h"
#include "tag_schema.h"
#include "bitmaps/bitmap_group.h"
#include "sound/sound_definitions.h"
#include "openforge_engine.h"
#include "openforge_blam_loader.h"
#include "openforge_blam_endian.inl"
#include "../../linux/src/posix.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

extern char const *platform_data_root(void);

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose

#define BLAM_MAGIC_TAG 0x626C616Du /* 'blam' */
extern uint32_t openforge_cb_active_tag_base(void);
#undef CE_TAG_BASE_ADDR
#define CE_TAG_BASE_ADDR openforge_cb_active_tag_base()

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers exported by openforge_runtime_tags.c and openforge_cache_builder.c */
extern long forge_runtime_register_tag_instance(
	long group_tag,
	long parent0,
	long parent1,
	char const *tag_path,
	void *base_address);
extern void forge_runtime_postprocess_blam_tag(
	uint32_t group_tag,
	long runtime_handle,
	void *tag_buf,
	size_t buf_size);

extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);
extern int32_t openforge_cb_alloc_custom_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t g0,
	uint32_t g1,
	uint32_t g2,
	char const *tag_name,
	uint32_t def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr);
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern int32_t openforge_cb_import_donor_tag_ex(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null,
	int flush_raw_now);
extern int openforge_cb_splice_pre_tag_media(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	void const *bytes,
	uint32_t sz,
	uint32_t *out_foff);
extern int openforge_cb_splice_model_raw(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	void const *verts,
	uint32_t verts_sz,
	void const *indices,
	uint32_t indices_sz,
	uint32_t *out_vtx_rel,
	uint32_t *out_idx_rel);

/* ---------- Extension to Halo 4CC Table */

struct blam_ext_map
{
	char const *ext;
	uint32_t group_tag;
	int placeable;
};

static struct blam_ext_map const s_ext_map[] = {
	{ ".scenery",                            'scen', 1 },
	{ ".vehicle",                            'vehi', 1 },
	{ ".weapon",                             'weap', 1 },
	{ ".equipment",                          'eqip', 1 },
	{ ".biped",                              'bipd', 1 },
	{ ".device_machine",                     'mach', 1 },
	{ ".device_control",                     'ctrl', 1 },
	{ ".device_light_fixture",               'lifi', 1 },
	{ ".effect",                             'effe', 1 },
	{ ".decal",                              'deca', 1 },
	{ ".actor_variant",                      'actv', 1 },
	{ ".sound_scenery",                      'ssce', 1 },
	{ ".projectile",                         'proj', 0 },
	{ ".gbxmodel",                           'mod2', 0 },
	{ ".model",                              'mode', 0 },
	{ ".model_collision_geometry",           'coll', 0 },
	{ ".physics",                            'phys', 0 },
	{ ".model_animations",                   'antr', 0 },
	{ ".bitmap",                             'bitm', 0 },
	{ ".sound",                              'snd!', 0 },
	{ ".sound_looping",                      'lsnd', 0 },
	{ ".damage_effect",                      'jpt!', 0 },
	{ ".shader_environment",                 'senv', 0 },
	{ ".shader_model",                       'soso', 0 },
	{ ".shader_transparent_chicago",         'schi', 0 },
	{ ".shader_transparent_chicago_extended",'scex', 0 },
	{ ".shader_transparent_glass",           'sgla', 0 },
	{ ".shader_transparent_meter",           'smet', 0 },
	{ ".shader_transparent_generic",         'sotr', 0 },
	{ ".shader_transparent_plasma",          'spla', 0 },
	{ ".shader_transparent_water",           'swat', 0 },
	{ ".light",                              'ligh', 0 },
	{ ".lens_flare",                         'lens', 0 },
	{ ".particle",                           'part', 0 },
	{ ".particle_system",                    'pctl', 0 },
	{ ".contrail",                           'cont', 0 },
	{ ".actor",                              'actr', 0 },
	{ ".item_collection",                    'itmc', 0 },
	{ ".sky",                                'sky ', 0 },
	{ ".weather_particle_system",            'rain', 0 },
	{ ".wind",                               'wind', 0 },
	{ ".weapon_hud_interface",               'wphi', 0 },
	{ ".unit_hud_interface",                 'unhi', 0 },
	{ ".grenade_hud_interface",              'grhi', 0 },
	{ NULL, 0u, 0 }
};

static struct openforge_blam_entry *s_entries = NULL;
static int s_entry_count = 0;
static char s_extra_dir[512] = "";

struct blam_rt_cache_entry
{
	uint32_t group_tag;
	char tag_path[256];
	long runtime_handle;
};

static struct blam_rt_cache_entry s_rt_cache[512];
static int s_rt_cache_count = 0;
static void **s_rt_allocs = NULL;
static int s_rt_alloc_count = 0;
static int s_rt_alloc_cap = 0;

static void blam_track_alloc(void *ptr)
{
	if (!ptr)
		return;
	if (s_rt_alloc_count >= s_rt_alloc_cap)
	{
		int nc = s_rt_alloc_cap ? s_rt_alloc_cap * 2 : 128;
		void **na = (void **)realloc(s_rt_allocs, (size_t)nc * sizeof(void *));
		if (!na)
			return;
		s_rt_allocs = na;
		s_rt_alloc_cap = nc;
	}
	s_rt_allocs[s_rt_alloc_count++] = ptr;
}

void openforge_blam_reset_runtime_cache(void)
{
	int i;
	for (i = 0; i < s_rt_alloc_count; i++)
		free(s_rt_allocs[i]);
	free(s_rt_allocs);
	s_rt_allocs = NULL;
	s_rt_alloc_count = 0;
	s_rt_alloc_cap = 0;
	s_rt_cache_count = 0;
}

void openforge_blam_set_extra_dir(char const *dir_or_null)
{
	if (dir_or_null && dir_or_null[0])
		snprintf(s_extra_dir, sizeof(s_extra_dir), "%s", dir_or_null);
	else
		s_extra_dir[0] = '\0';
}

int openforge_blam_is_placeable_group(uint32_t group_tag)
{
	int i;
	for (i = 0; s_ext_map[i].ext; i++)
	{
		if (s_ext_map[i].group_tag == group_tag)
			return s_ext_map[i].placeable;
	}
	return 0;
}

uint8_t openforge_blam_category_for_group(uint32_t group_tag)
{
	if (group_tag == 'weap') return _forge_cat_weapons;
	if (group_tag == 'eqip') return _forge_cat_equipment;
	if (group_tag == 'vehi') return _forge_cat_vehicles;
	if (group_tag == 'bipd') return _forge_cat_bipeds;
	if (group_tag == 'actv') return _forge_cat_ai_squads;
	if (group_tag == 'lifi') return _forge_cat_lights;
	if (group_tag == 'mach' || group_tag == 'ctrl') return _forge_cat_barriers_devices;
	if (group_tag == 'effe') return _forge_cat_effects;
	if (group_tag == 'deca') return _forge_cat_decals;
	return _forge_cat_scenery;
}

static uint32_t blam_ext_to_group(char const *filename, char *out_stem, size_t stem_cap)
{
	char const *dot = strrchr(filename, '.');
	int i;
	size_t slen;
	if (!dot || dot == filename)
		return 0u;
	for (i = 0; s_ext_map[i].ext; i++)
	{
		if (_stricmp(dot, s_ext_map[i].ext) == 0)
		{
			slen = (size_t)(dot - filename);
			if (slen >= stem_cap) slen = stem_cap - 1u;
			memcpy(out_stem, filename, slen);
			out_stem[slen] = '\0';
			return s_ext_map[i].group_tag;
		}
	}
	return 0u;
}

static void blam_scan_dir_rec(char const *fs_dir, char const *tag_prefix, int depth)
{
	void *dir;
	char entry_name[260];

	if (!fs_dir || !fs_dir[0] || depth > 10 || s_entry_count >= OPENFORGE_BLAM_MAX_ENTRIES)
		return;
	dir = posix_directory_open(fs_dir);
	if (!dir)
		return;

	while (s_entry_count < OPENFORGE_BLAM_MAX_ENTRIES &&
		posix_directory_next(dir, entry_name, (posix_ulong)sizeof(entry_name)) != 0)
	{
		char full_fs[512];
		struct posix_file_information st;
		if (strcmp(entry_name, ".") == 0 || strcmp(entry_name, "..") == 0)
			continue;
		snprintf(full_fs, sizeof(full_fs), "%s/%s", fs_dir, entry_name);
		if (posix_stat(full_fs, &st) == 0 && (st.flags & _posix_file_is_directory) != 0u)
		{
			char sub_tag[256];
			if (tag_prefix[0])
				snprintf(sub_tag, sizeof(sub_tag), "%s\\%s", tag_prefix, entry_name);
			else
				snprintf(sub_tag, sizeof(sub_tag), "%s", entry_name);
			blam_scan_dir_rec(full_fs, sub_tag, depth + 1);
		}
		else
		{
			char stem[256];
			uint32_t g = blam_ext_to_group(entry_name, stem, sizeof(stem));
			if (g != 0u && s_entry_count < OPENFORGE_BLAM_MAX_ENTRIES)
			{
				char full_tag[256];
				size_t k;
				if (tag_prefix[0])
					snprintf(full_tag, sizeof(full_tag), "%s\\%s", tag_prefix, stem);
				else
					snprintf(full_tag, sizeof(full_tag), "%s", stem);
				for (k = 0; full_tag[k]; k++)
				{
					if (full_tag[k] == '/') full_tag[k] = '\\';
					else full_tag[k] = (char)tolower((unsigned char)full_tag[k]);
				}

				if (!openforge_blam_find(g, full_tag))
				{
					struct openforge_blam_entry *ent = &s_entries[s_entry_count++];
					ent->group_tag = g;
					snprintf(ent->tag_path, sizeof(ent->tag_path), "%s", full_tag);
					snprintf(ent->file_path, sizeof(ent->file_path), "%s", full_fs);
				}
			}
		}
	}

	posix_directory_close(dir);
}

int openforge_blam_scan_folders(void)
{
	static char const *const s_roots[2] = { "OpenForge/tags", "tags" };
	char const *data_root = platform_data_root();
	int r;
	if (!s_entries)
	{
		s_entries = (struct openforge_blam_entry *)calloc(
			OPENFORGE_BLAM_MAX_ENTRIES, sizeof(struct openforge_blam_entry));
		if (!s_entries)
			return 0;
	}
	s_entry_count = 0;
	if (s_extra_dir[0])
		blam_scan_dir_rec(s_extra_dir, "", 0);
	for (r = 0; r < 2; r++)
		blam_scan_dir_rec(s_roots[r], "", 0);
	if (data_root && data_root[0] && strcmp(data_root, ".") != 0)
	{
		for (r = 0; r < 2; r++)
		{
			char dr_path[512];
			snprintf(dr_path, sizeof(dr_path), "%s/%s", data_root, s_roots[r]);
			blam_scan_dir_rec(dr_path, "", 0);
		}
	}
	return s_entry_count;
}

int openforge_blam_entry_count(void)
{
	return s_entry_count;
}

struct openforge_blam_entry const *openforge_blam_entry_get(int index)
{
	if (!s_entries || index < 0 || index >= s_entry_count)
		return NULL;
	return &s_entries[index];
}

struct openforge_blam_entry const *openforge_blam_find(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!s_entries || !tag_path || !tag_path[0])
		return NULL;
	for (i = 0; i < s_entry_count; i++)
	{
		if (s_entries[i].group_tag == group_tag && _stricmp(s_entries[i].tag_path, tag_path) == 0)
			return &s_entries[i];
	}
	/* Allow object refs targeting 'mode' to resolve loose .gbxmodel ('mod2') and vice versa */
	if (group_tag == 'mode' || group_tag == 'mod2')
	{
		uint32_t alt = (group_tag == 'mode') ? 'mod2' : 'mode';
		for (i = 0; i < s_entry_count; i++)
		{
			if (s_entries[i].group_tag == alt && _stricmp(s_entries[i].tag_path, tag_path) == 0)
				return &s_entries[i];
		}
	}
	return NULL;
}

/* ---------- Endian Swap & Schema Traversal Helpers */

static uint32_t blam_be32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void blam_swap16_inplace(uint8_t *p)
{
	uint8_t t = p[0];
	p[0] = p[1];
	p[1] = t;
}

static void blam_swap32_inplace(uint8_t *p)
{
	uint8_t t0 = p[0], t1 = p[1];
	p[0] = p[3]; p[1] = p[2];
	p[2] = t1;   p[3] = t0;
}

static struct tag_schema_group const *blam_schema_get(uint32_t group_tag)
{
	int li;
	for (li = 0; tag_schema_group_lists[li]; li++)
	{
		struct tag_schema_group const *grp;
		for (grp = tag_schema_group_lists[li]; grp->group_tag != 0; grp++)
		{
			if (grp->group_tag == (unsigned long)group_tag)
				return grp;
		}
	}
	{
		struct tag_schema_group const *grp;
		for (grp = tag_schema_custom_edition_groups; grp->group_tag != 0; grp++)
		{
			if (grp->group_tag == (unsigned long)group_tag)
				return grp;
		}
	}
	return NULL;
}

static struct blam_schema_swap_def const *blam_find_swap_def(char const *name, uint32_t sz)
{
	int i;
	if (!name)
		return NULL;
	for (i = 0; s_blam_schema_swap_defs[i].schema_name; i++)
	{
		if (s_blam_schema_swap_defs[i].struct_size == sz &&
			strcmp(s_blam_schema_swap_defs[i].schema_name, name) == 0)
			return &s_blam_schema_swap_defs[i];
	}
	for (i = 0; s_blam_schema_swap_defs[i].schema_name; i++)
	{
		if (strcmp(s_blam_schema_swap_defs[i].schema_name, name) == 0 &&
			s_blam_schema_swap_defs[i].struct_size >= sz)
			return &s_blam_schema_swap_defs[i];
	}
	return NULL;
}

static void blam_swap_element_fields(
	uint8_t *elem,
	uint32_t elem_sz,
	struct tag_schema_definition const *def)
{
	struct blam_schema_swap_def const *sd = def ? blam_find_swap_def(def->name, elem_sz) : NULL;
	if (sd)
	{
		uint32_t oi;
		for (oi = 0; oi < sd->op_count; oi++)
		{
			struct blam_swap_op const *op = &s_blam_swap_ops[sd->op_start + oi];
			uint16_t k;
			for (k = 0; k < op->count; k++)
			{
				uint32_t pos = (uint32_t)op->off + (uint32_t)k * (uint32_t)op->width;
				if (pos + op->width > elem_sz)
					break;
				if (op->width == 2u)
					blam_swap16_inplace(elem + pos);
				else if (op->width == 4u)
					blam_swap32_inplace(elem + pos);
			}
		}
		return;
	}

	/* Fallback: at minimum swap schema-known control/ref/enum/block_index fields */
	if (def && def->fields)
	{
		struct tag_schema_field const *f;
		for (f = def->fields; f->type != _tag_schema_terminator; f++)
		{
			int16_t cnt = (f->count > 0) ? f->count : 1;
			uint32_t stride = (f->size > 0) ? (uint32_t)f->size : 0u;
			int16_t k;
			for (k = 0; k < cnt; k++)
			{
				uint32_t pos = (uint32_t)f->offset + (uint32_t)k * stride;
				if (f->type == _tag_schema_block && pos + 4u <= elem_sz)
					blam_swap32_inplace(elem + pos);
				else if ((f->type == _tag_schema_data || f->type == _tag_schema_file_data) && pos + 12u <= elem_sz)
				{
					blam_swap32_inplace(elem + pos);
					blam_swap32_inplace(elem + pos + 4u);
					blam_swap32_inplace(elem + pos + 8u);
				}
				else if (f->type == _tag_schema_reference && pos + 12u <= elem_sz)
				{
					blam_swap32_inplace(elem + pos);
					blam_swap32_inplace(elem + pos + 8u);
				}
				else if (f->type == _tag_schema_tag_index && pos + 4u <= elem_sz)
					blam_swap32_inplace(elem + pos);
				else if ((f->type == _tag_schema_enum || f->type == _tag_schema_block_index) && pos + (uint32_t)f->size <= elem_sz)
				{
					if (f->size == 2) blam_swap16_inplace(elem + pos);
					else if (f->size == 4) blam_swap32_inplace(elem + pos);
				}
			}
		}
	}
}

struct blam_flat_field
{
	uint32_t abs_off;
	struct tag_schema_field const *field;
};

static int blam_cmp_flat_field(void const *a, void const *b)
{
	struct blam_flat_field const *fa = (struct blam_flat_field const *)a;
	struct blam_flat_field const *fb = (struct blam_flat_field const *)b;
	if (fa->abs_off < fb->abs_off) return -1;
	if (fa->abs_off > fb->abs_off) return 1;
	return 0;
}

static void blam_collect_flat_fields(
	struct tag_schema_definition const *def,
	uint32_t base_off,
	struct blam_flat_field *out_arr,
	int *io_count,
	int max_count,
	int depth)
{
	struct tag_schema_field const *f;
	if (!def || !def->fields || depth > 8)
		return;
	for (f = def->fields; f->type != _tag_schema_terminator; f++)
	{
		int16_t cnt = (f->count > 0) ? f->count : 1;
		uint32_t stride = (f->size > 0) ? (uint32_t)f->size : 0u;
		int16_t k;
		for (k = 0; k < cnt; k++)
		{
			uint32_t abs_o = base_off + (uint32_t)f->offset + (uint32_t)k * stride;
			if (f->type == _tag_schema_struct)
			{
				struct tag_schema_definition const *sub = (struct tag_schema_definition const *)f->definition;
				blam_collect_flat_fields(sub, abs_o, out_arr, io_count, max_count, depth + 1);
			}
			else if (f->type == _tag_schema_block || f->type == _tag_schema_data ||
				f->type == _tag_schema_file_data || f->type == _tag_schema_reference)
			{
				if (*io_count < max_count)
				{
					out_arr[*io_count].abs_off = abs_o;
					out_arr[*io_count].field = f;
					(*io_count)++;
				}
			}
		}
	}
	if (depth == 0 && def->name && strcmp(def->name, "bitmap_group") == 0)
	{
		static struct tag_schema_field const s_bitm_import_data = {
			_tag_schema_data, (short)sizeof(struct tag_data), 1, 0,
			(long)offsetof(struct bitmap_group, import_bitmap), 0, 0, 0, NULL, NULL, "import_bitmap"
		};
		static struct tag_schema_field const s_bitm_pixel_data = {
			_tag_schema_data, (short)sizeof(struct tag_data), 1, 0,
			(long)offsetof(struct bitmap_group, pixel_data), 0, 0, 0, NULL, NULL, "pixel_data"
		};
		if (*io_count < max_count)
		{
			out_arr[*io_count].abs_off = base_off + (uint32_t)s_bitm_import_data.offset;
			out_arr[*io_count].field = &s_bitm_import_data;
			(*io_count)++;
		}
		if (*io_count < max_count)
		{
			out_arr[*io_count].abs_off = base_off + (uint32_t)s_bitm_pixel_data.offset;
			out_arr[*io_count].field = &s_bitm_pixel_data;
			(*io_count)++;
		}
	}
}

struct blam_parse_ctx
{
	uint8_t const *src;
	uint32_t src_size;
	uint32_t cursor;
	struct forge_byte_buf out;
	struct openforge_blam_ptr_fixup *ptrs;
	int ptr_count;
	int ptr_cap;
	struct openforge_blam_ref_fixup *refs;
	int ref_count;
	int ref_cap;
	char *err;
	size_t err_cap;
};

static uint32_t blam_out_alloc(struct blam_parse_ctx *ctx, uint32_t sz, uint32_t align)
{
	uint32_t off = ctx->out.size;
	uint32_t end_off;
	if (align > 1u)
		off = (off + align - 1u) & ~(align - 1u);
	if (sz > 64u * 1024u * 1024u || off > 64u * 1024u * 1024u - sz)
		return 0xFFFFFFFFu;
	end_off = off + sz;
	if (end_off > ctx->out.capacity)
	{
		uint32_t ncap = ctx->out.capacity ? ctx->out.capacity * 2u : 8192u;
		uint8_t *nd;
		while (ncap < end_off)
			ncap *= 2u;
		nd = (uint8_t *)realloc(ctx->out.data, ncap);
		if (!nd)
			return 0xFFFFFFFFu;
		ctx->out.data = nd;
		ctx->out.capacity = ncap;
	}
	if (end_off > ctx->out.size)
		memset(ctx->out.data + ctx->out.size, 0, end_off - ctx->out.size);
	ctx->out.size = end_off;
	return off;
}

static void blam_push_ptr(struct blam_parse_ctx *ctx, uint32_t field_rel, uint32_t target_rel, uint8_t kind)
{
	if (ctx->ptr_count >= ctx->ptr_cap)
	{
		int nc = ctx->ptr_cap ? ctx->ptr_cap * 2 : 64;
		struct openforge_blam_ptr_fixup *na = (struct openforge_blam_ptr_fixup *)realloc(
			ctx->ptrs, (size_t)nc * sizeof(*na));
		if (!na) return;
		ctx->ptrs = na;
		ctx->ptr_cap = nc;
	}
	ctx->ptrs[ctx->ptr_count].field_rel = field_rel;
	ctx->ptrs[ctx->ptr_count].target_rel = target_rel;
	ctx->ptrs[ctx->ptr_count].kind = kind;
	ctx->ptr_count++;
}

static void blam_push_ref(struct blam_parse_ctx *ctx, uint32_t field_rel, uint32_t grp, char const *path)
{
	if (ctx->ref_count >= ctx->ref_cap)
	{
		int nc = ctx->ref_cap ? ctx->ref_cap * 2 : 32;
		struct openforge_blam_ref_fixup *na = (struct openforge_blam_ref_fixup *)realloc(
			ctx->refs, (size_t)nc * sizeof(*na));
		if (!na) return;
		ctx->refs = na;
		ctx->ref_cap = nc;
	}
	ctx->refs[ctx->ref_count].field_rel = field_rel;
	ctx->refs[ctx->ref_count].group_tag = grp;
	snprintf(ctx->refs[ctx->ref_count].target_path, sizeof(ctx->refs[ctx->ref_count].target_path), "%s", path);
	ctx->ref_count++;
}

static int blam_parse_block_rec(
	struct blam_parse_ctx *ctx,
	struct tag_schema_definition const *def,
	int32_t count,
	uint32_t *out_block_rel,
	int depth)
{
	uint32_t elem_sz, total_bytes, block_rel;
	struct blam_flat_field flat[256];
	int flat_cnt = 0;
	int32_t e;
	int fi;

	if (out_block_rel) *out_block_rel = 0xFFFFFFFFu;
	if (!def || def->size <= 0 || count <= 0 || depth > 14)
		return 1;
	elem_sz = (uint32_t)def->size;
	if ((uint64_t)count > 65536ull || (uint64_t)count * elem_sz > (uint64_t)(ctx->src_size - ctx->cursor))
	{
		if (ctx->err) snprintf(ctx->err, ctx->err_cap, "blam block %s count %ld overflows file", def->name, (long)count);
		return 0;
	}
	total_bytes = (uint32_t)count * elem_sz;
	block_rel = blam_out_alloc(ctx, total_bytes, 4u);
	if (block_rel == 0xFFFFFFFFu)
		return 0;

	memcpy(ctx->out.data + block_rel, ctx->src + ctx->cursor, total_bytes);
	ctx->cursor += total_bytes;

	for (e = 0; e < count; e++)
		blam_swap_element_fields(ctx->out.data + block_rel + (uint32_t)e * elem_sz, elem_sz, def);

	blam_collect_flat_fields(def, 0u, flat, &flat_cnt, 256, 0);
	if (flat_cnt > 1)
		qsort(flat, (size_t)flat_cnt, sizeof(flat[0]), blam_cmp_flat_field);

	for (e = 0; e < count; e++)
	{
		uint32_t elem_rel = block_rel + (uint32_t)e * elem_sz;
		for (fi = 0; fi < flat_cnt; fi++)
		{
			uint32_t f_rel = elem_rel + flat[fi].abs_off;
			struct tag_schema_field const *f = flat[fi].field;
			if (f->type == _tag_schema_reference)
			{
				uint32_t grp, nlen;
				if (f_rel + 16u > ctx->out.size) continue;
				memcpy(&grp, ctx->out.data + f_rel + 0u, 4);
				memcpy(&nlen, ctx->out.data + f_rel + 8u, 4);
				if (nlen > 0u && nlen < 512u)
				{
					uint32_t read_sz = nlen + 1u;
					char tmp_path[256];
					uint32_t copy_len = (nlen < 255u) ? nlen : 255u;
					uint32_t p_rel;
					if (ctx->cursor + read_sz <= ctx->src_size && ctx->src[ctx->cursor + nlen] == '\0')
					{
						memcpy(tmp_path, ctx->src + ctx->cursor, copy_len);
						tmp_path[copy_len] = '\0';
						ctx->cursor += read_sz;
					}
					else if (ctx->cursor + nlen <= ctx->src_size)
					{
						memcpy(tmp_path, ctx->src + ctx->cursor, copy_len);
						tmp_path[copy_len] = '\0';
						ctx->cursor += nlen;
					}
					else
					{
						if (ctx->err) snprintf(ctx->err, ctx->err_cap, "blam tag_ref string truncated");
						return 0;
					}
					p_rel = blam_out_alloc(ctx, (uint32_t)strlen(tmp_path) + 1u, 1u);
					if (p_rel != 0xFFFFFFFFu)
					{
						memcpy(ctx->out.data + p_rel, tmp_path, strlen(tmp_path) + 1u);
						blam_push_ptr(ctx, f_rel, p_rel, 2u);
					}
					blam_push_ref(ctx, f_rel, grp, tmp_path);
				}
				memset(ctx->out.data + f_rel + 4u, 0, 12u);
				*(uint32_t *)(ctx->out.data + f_rel + 12u) = 0xFFFFFFFFu;
			}
			else if (f->type == _tag_schema_data || f->type == _tag_schema_file_data)
			{
				uint32_t dsz = 0u;
				if (f_rel + 20u > ctx->out.size) continue;
				memcpy(&dsz, ctx->out.data + f_rel + 0u, 4);
				if (dsz > 0u)
				{
					uint32_t d_rel;
					if ((uint64_t)dsz > (uint64_t)(ctx->src_size - ctx->cursor))
					{
						if (ctx->err) snprintf(ctx->err, ctx->err_cap, "blam tag_data size %lu exceeds file", (unsigned long)dsz);
						return 0;
					}
					d_rel = blam_out_alloc(ctx, dsz, 4u);
					if (d_rel == 0xFFFFFFFFu) return 0;
					memcpy(ctx->out.data + d_rel, ctx->src + ctx->cursor, dsz);
					ctx->cursor += dsz;
					blam_push_ptr(ctx, f_rel, d_rel, 1u);
				}
				memset(ctx->out.data + f_rel + 4u, 0, 16u);
			}
			else if (f->type == _tag_schema_block)
			{
				int32_t c_cnt = 0;
				struct tag_schema_definition const *cdef = (struct tag_schema_definition const *)f->definition;
				if (f_rel + 12u > ctx->out.size) continue;
				memcpy(&c_cnt, ctx->out.data + f_rel + 0u, 4);
				memset(ctx->out.data + f_rel + 4u, 0, 8u);
				if (c_cnt > 0 && cdef && cdef->size > 0)
				{
					uint32_t child_rel = 0xFFFFFFFFu;
					if (!blam_parse_block_rec(ctx, cdef, c_cnt, &child_rel, depth + 1))
						return 0;
					if (child_rel != 0xFFFFFFFFu)
						blam_push_ptr(ctx, f_rel, child_rel, 0u);
				}
				else
				{
					int32_t z = 0;
					memcpy(ctx->out.data + f_rel + 0u, &z, 4);
				}
			}
		}
	}

	if (out_block_rel) *out_block_rel = block_rel;
	return 1;
}

static uint32_t blam_find_ptr_target(
	struct openforge_blam_ptr_fixup const *ptrs,
	int ptr_count,
	uint32_t field_rel,
	uint8_t kind)
{
	int i;
	for (i = 0; i < ptr_count; i++)
	{
		if (ptrs[i].field_rel == field_rel && ptrs[i].kind == kind)
			return ptrs[i].target_rel;
	}
	return 0xFFFFFFFFu;
}

static void blam_swap_model_part_buffers(struct blam_parse_ctx *ctx, uint32_t group_tag)
{
	uint32_t pstride = (group_tag == 'mod2') ? 132u : 104u;
	int32_t gcnt = 0, gi;
	uint32_t g_rel;
	if (ctx->out.size < 0xE8u)
		return;
	memcpy(&gcnt, ctx->out.data + 0xD0u, 4);
	g_rel = blam_find_ptr_target(ctx->ptrs, ctx->ptr_count, 0xD0u, 0u);
	if (gcnt <= 0 || g_rel == 0xFFFFFFFFu)
		return;

	for (gi = 0; gi < gcnt; gi++)
	{
		uint32_t gf = g_rel + (uint32_t)gi * 48u;
		int32_t pcnt = 0, pi;
		uint32_t p_rel;
		if (gf + 48u > ctx->out.size) break;
		memcpy(&pcnt, ctx->out.data + gf + 36u, 4);
		p_rel = blam_find_ptr_target(ctx->ptrs, ctx->ptr_count, gf + 36u, 0u);
		if (pcnt <= 0 || p_rel == 0xFFFFFFFFu)
			continue;

		for (pi = 0; pi < pcnt; pi++)
		{
			uint32_t pf = p_rel + (uint32_t)pi * pstride;
			int32_t ucnt = 0, ccnt = 0, k;
			uint32_t u_rel, c_rel;
			if (pf + pstride > ctx->out.size) break;

			memcpy(&ucnt, ctx->out.data + pf + 32u, 4);
			u_rel = blam_find_ptr_target(ctx->ptrs, ctx->ptr_count, pf + 32u, 0u);
			for (k = 0; k < ucnt && u_rel != 0xFFFFFFFFu; k++)
			{
				uint32_t vf = u_rel + (uint32_t)k * 68u;
				uint32_t f;
				if (vf + 68u > ctx->out.size) break;
				for (f = 0; f < 56u; f += 4u)
					blam_swap32_inplace(ctx->out.data + vf + f);
				blam_swap16_inplace(ctx->out.data + vf + 56u);
				blam_swap16_inplace(ctx->out.data + vf + 58u);
				blam_swap32_inplace(ctx->out.data + vf + 60u);
				blam_swap32_inplace(ctx->out.data + vf + 64u);
			}

			memcpy(&ccnt, ctx->out.data + pf + 44u, 4);
			c_rel = blam_find_ptr_target(ctx->ptrs, ctx->ptr_count, pf + 44u, 0u);
			for (k = 0; k < ccnt && c_rel != 0xFFFFFFFFu; k++)
			{
				uint32_t vf = c_rel + (uint32_t)k * 32u;
				uint32_t f;
				if (vf + 32u > ctx->out.size) break;
				for (f = 0; f < 24u; f += 4u)
					blam_swap32_inplace(ctx->out.data + vf + f);
				blam_swap16_inplace(ctx->out.data + vf + 24u);
				blam_swap16_inplace(ctx->out.data + vf + 26u);
				blam_swap16_inplace(ctx->out.data + vf + 30u);
			}

			/* model_triangle is already byte-swapped by s_blam_swap_ops during blam_parse_block_rec */
		}
	}
}

void openforge_blam_parsed_free(struct openforge_blam_parsed *p)
{
	if (!p)
		return;
	free(p->linear_buf);
	free(p->ptr_fixups);
	free(p->ref_fixups);
	memset(p, 0, sizeof(*p));
}

int openforge_blam_parse_file(
	char const *file_path,
	struct openforge_blam_parsed *out_parsed,
	char *err,
	size_t err_cap)
{
	FILE *f;
	long fsz;
	uint8_t *raw;
	uint32_t magic, gtag, hdr_sz, root_rel = 0;
	struct tag_schema_group const *sgrp;
	struct blam_parse_ctx ctx;

	if (err && err_cap > 0) err[0] = '\0';
	if (!out_parsed)
		return 0;
	memset(out_parsed, 0, sizeof(*out_parsed));
	if (!file_path || !file_path[0])
		return 0;

	f = fopen(file_path, "rb");
	if (!f)
	{
		if (err) snprintf(err, err_cap, "cannot open %s", file_path);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	fsz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (fsz < 64 || fsz > 64 * 1024 * 1024)
	{
		fclose(f);
		if (err) snprintf(err, err_cap, "invalid blam size %ld", fsz);
		return 0;
	}
	raw = (uint8_t *)malloc((size_t)fsz);
	if (!raw || fread(raw, 1, (size_t)fsz, f) != (size_t)fsz)
	{
		free(raw);
		fclose(f);
		if (err) snprintf(err, err_cap, "failed reading %s", file_path);
		return 0;
	}
	fclose(f);

	gtag = blam_be32(raw + 0x24u);
	hdr_sz = blam_be32(raw + 0x2Cu);
	magic = blam_be32(raw + 0x3Cu);
	if (magic != BLAM_MAGIC_TAG || gtag == 0u || hdr_sz < 64u || hdr_sz >= (uint32_t)fsz)
	{
		free(raw);
		if (err) snprintf(err, err_cap, "invalid blam header in %s", file_path);
		return 0;
	}

	sgrp = blam_schema_get(gtag);
	if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
	{
		free(raw);
		if (err) snprintf(err, err_cap, "unsupported tag group schema");
		return 0;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.src = raw;
	ctx.src_size = (uint32_t)fsz;
	ctx.cursor = hdr_sz;
	ctx.err = err;
	ctx.err_cap = err_cap;

	if (!blam_parse_block_rec(&ctx, sgrp->definition, 1, &root_rel, 0))
	{
		free(raw);
		free(ctx.out.data);
		free(ctx.ptrs);
		free(ctx.refs);
		return 0;
	}
	free(raw);

	if (gtag == 'mod2' || gtag == 'mode')
		blam_swap_model_part_buffers(&ctx, gtag);

	out_parsed->group_tag = gtag;
	out_parsed->linear_buf = ctx.out.data;
	out_parsed->linear_size = ctx.out.size;
	out_parsed->ptr_fixups = ctx.ptrs;
	out_parsed->ptr_fixup_count = ctx.ptr_count;
	out_parsed->ref_fixups = ctx.refs;
	out_parsed->ref_fixup_count = ctx.ref_count;
	return 1;
}

/* ---------- Runtime Fault-In Into global_tag_instances */

struct blam_rt_visit_node
{
	uint32_t group_tag;
	char tag_path[256];
};
static struct blam_rt_visit_node s_rt_visiting[32];
static int s_rt_visit_depth = 0;

static long blam_load_runtime_rec(uint32_t group_tag, char const *tag_path, int depth)
{
	struct openforge_blam_entry const *ent;
	struct openforge_blam_parsed parsed;
	struct tag_schema_group const *sgrp;
	uint8_t *rt_buf;
	uint32_t eff_g;
	long loaded, hdl, p0, p1;
	int i, pushed = 0;

	if (!tag_path || !tag_path[0] || depth > 10 || s_rt_visit_depth >= 32)
		return NONE;

	for (i = 0; i < s_rt_visit_depth; i++)
	{
		if (s_rt_visiting[i].group_tag == group_tag && _stricmp(s_rt_visiting[i].tag_path, tag_path) == 0)
			return NONE;
	}

	for (i = 0; i < s_rt_cache_count; i++)
	{
		if (s_rt_cache[i].group_tag == group_tag && _stricmp(s_rt_cache[i].tag_path, tag_path) == 0)
			return s_rt_cache[i].runtime_handle;
	}

	loaded = tag_loaded((long)group_tag, tag_path);
	if (loaded != NONE)
		return loaded;

	ent = openforge_blam_find(group_tag, tag_path);
	if (!ent)
		return NONE;

	if (!openforge_blam_parse_file(ent->file_path, &parsed, NULL, 0))
		return NONE;

	s_rt_visiting[s_rt_visit_depth].group_tag = group_tag;
	snprintf(s_rt_visiting[s_rt_visit_depth].tag_path, sizeof(s_rt_visiting[s_rt_visit_depth].tag_path), "%s", tag_path);
	s_rt_visit_depth++;
	pushed = 1;

	rt_buf = (uint8_t *)malloc(parsed.linear_size);
	if (!rt_buf)
	{
		if (pushed && s_rt_visit_depth > 0) s_rt_visit_depth--;
		openforge_blam_parsed_free(&parsed);
		return NONE;
	}
	memcpy(rt_buf, parsed.linear_buf, parsed.linear_size);
	blam_track_alloc(rt_buf);

	/* Wire internal blocks/data pointers into rt_buf */
	for (i = 0; i < parsed.ptr_fixup_count; i++)
	{
		struct openforge_blam_ptr_fixup const *pf = &parsed.ptr_fixups[i];
		if (pf->target_rel == 0xFFFFFFFFu || pf->target_rel >= parsed.linear_size)
			continue;
		if (pf->kind == 0u)
			*(void **)(rt_buf + pf->field_rel + 4u) = (void *)(rt_buf + pf->target_rel);
		else if (pf->kind == 1u)
			*(void **)(rt_buf + pf->field_rel + 12u) = (void *)(rt_buf + pf->target_rel);
		else if (pf->kind == 2u)
			*(void **)(rt_buf + pf->field_rel + 4u) = (void *)(rt_buf + pf->target_rel);
	}

	/* Recursively resolve tag_references */
	for (i = 0; i < parsed.ref_fixup_count; i++)
	{
		struct openforge_blam_ref_fixup const *rf = &parsed.ref_fixups[i];
		uint32_t actual_g = rf->group_tag;
		long dep_idx = forge_resolve_engine_tag(rf->group_tag, rf->target_path, &actual_g);
		if (dep_idx == NONE)
			dep_idx = blam_load_runtime_rec(rf->group_tag, rf->target_path, depth + 1);
		if (dep_idx != NONE)
		{
			*(uint32_t *)(rt_buf + rf->field_rel + 0u) = actual_g;
			*(long *)(rt_buf + rf->field_rel + 12u) = dep_idx;
		}
	}

	eff_g = parsed.group_tag ? parsed.group_tag : group_tag;
	sgrp = blam_schema_get(eff_g);
	p0 = (sgrp && sgrp->parent_group_tags[0]) ? sgrp->parent_group_tags[0] : NONE;
	p1 = (sgrp && sgrp->parent_group_tags[1]) ? sgrp->parent_group_tags[1] : NONE;

	hdl = forge_runtime_register_tag_instance((long)eff_g, p0, p1, tag_path, rt_buf);
	if (hdl != NONE)
	{
		forge_runtime_postprocess_blam_tag(eff_g, hdl, rt_buf, parsed.linear_size);
		if (s_rt_cache_count < 512)
		{
			s_rt_cache[s_rt_cache_count].group_tag = eff_g;
			snprintf(s_rt_cache[s_rt_cache_count].tag_path, 256, "%s", tag_path);
			s_rt_cache[s_rt_cache_count].runtime_handle = hdl;
			s_rt_cache_count++;
		}
	}
	if (pushed && s_rt_visit_depth > 0)
		s_rt_visit_depth--;
	openforge_blam_parsed_free(&parsed);
	return hdl;
}

long openforge_blam_load_runtime_tag(
	uint32_t group_tag,
	char const *tag_path,
	uint32_t *out_actual_group)
{
	long hdl = blam_load_runtime_rec(group_tag, tag_path, 0);
	if (hdl != NONE && out_actual_group)
		*out_actual_group = (uint32_t)tag_get_group_tag(hdl);
	return hdl;
}

/* ---------- CE v609 Baker */

static struct openforge_blam_bake_stats s_bake_stats;

struct blam_visit_node
{
	uint32_t group_tag;
	char tag_path[256];
};

void openforge_blam_reset_bake_stats(void)
{
	memset(&s_bake_stats, 0, sizeof(s_bake_stats));
}

struct openforge_blam_bake_stats const *openforge_blam_get_bake_stats(void)
{
	return &s_bake_stats;
}

static void blam_skip_ptr_fixup(
	struct openforge_blam_ptr_fixup *ptrs,
	int ptr_count,
	uint32_t field_rel,
	uint8_t kind)
{
	int i;
	for (i = 0; i < ptr_count; i++)
	{
		if (ptrs[i].field_rel == field_rel && ptrs[i].kind == kind)
			ptrs[i].target_rel = 0xFFFFFFFFu;
	}
}

static float blam_unpack_norm11(uint32_t packed, int shift, int bits)
{
	uint32_t mask = (1u << bits) - 1u;
	uint32_t denom = (1u << bits) - 1u;
	int32_t sign_bit = (int32_t)(1u << (bits - 1));
	int32_t raw = (int32_t)((packed >> shift) & mask);
	if (raw & sign_bit)
		raw -= (int32_t)(1u << bits);
	return ((float)raw * 2.0f + 1.0f) / (float)denom;
}

static uint8_t *blam_expand_compressed_verts(
	uint8_t const *cverts,
	int32_t count,
	int32_t node_limit)
{
	uint8_t *uverts;
	int32_t i;
	if (!cverts || count <= 0)
		return NULL;
	uverts = (uint8_t *)calloc((size_t)count, 68u);
	if (!uverts)
		return NULL;
	for (i = 0; i < count; i++)
	{
		uint8_t const *src = cverts + (uint32_t)i * 32u;
		uint8_t *dst = uverts + (uint32_t)i * 68u;
		uint32_t pn, pb, pt;
		float fvals[14];
		int16_t u16, v16, nw0;
		int16_t dni0, dni1;
		float fw0, fw1;
		/* Position (0..11) */
		memcpy(dst + 0u, src + 0u, 12u);
		memcpy(&pn, src + 12u, 4u);
		memcpy(&pb, src + 16u, 4u);
		memcpy(&pt, src + 20u, 4u);
		/* Normal, Binormal, Tangent (12..47) using symmetric Halo formula */
		fvals[0] = blam_unpack_norm11(pn, 0, 11);
		fvals[1] = blam_unpack_norm11(pn, 11, 11);
		fvals[2] = blam_unpack_norm11(pn, 22, 10);
		fvals[3] = blam_unpack_norm11(pb, 0, 11);
		fvals[4] = blam_unpack_norm11(pb, 11, 11);
		fvals[5] = blam_unpack_norm11(pb, 22, 10);
		fvals[6] = blam_unpack_norm11(pt, 0, 11);
		fvals[7] = blam_unpack_norm11(pt, 11, 11);
		fvals[8] = blam_unpack_norm11(pt, 22, 10);
		memcpy(&u16, src + 24u, 2u);
		memcpy(&v16, src + 26u, 2u);
		fvals[9] = ((float)u16 * 2.0f + 1.0f) / 65535.0f;
		fvals[10] = ((float)v16 * 2.0f + 1.0f) / 65535.0f;
		memcpy(dst + 12u, fvals, 11u * 4u);
		/* Halo stores compressed node indices as unsigned byte == node_index * 3 */
		dni0 = (int16_t)((uint8_t)src[28] / 3u);
		dni1 = (int16_t)((uint8_t)src[29] / 3u);
		if (node_limit > 0)
		{
			if (dni0 < 0 || dni0 >= node_limit) dni0 = 0;
			if (dni1 < 0 || dni1 >= node_limit) dni1 = 0;
		}
		memcpy(&nw0, src + 30u, 2u);
		fw0 = ((float)nw0 * 2.0f + 1.0f) / 65535.0f;
		if (fw0 < 0.0f) fw0 = 0.0f;
		if (fw0 > 1.0f) fw0 = 1.0f;
		fw1 = 1.0f - fw0;
		memcpy(dst + 56u, &dni0, 2u);
		memcpy(dst + 58u, &dni1, 2u);
		memcpy(dst + 60u, &fw0, 4u);
		memcpy(dst + 64u, &fw1, 4u);
	}
	return uverts;
}

struct blam_dead_range
{
	uint32_t start;
	uint32_t end;
};

static int blam_cmp_dead_range(void const *a, void const *b)
{
	struct blam_dead_range const *da = (struct blam_dead_range const *)a;
	struct blam_dead_range const *db = (struct blam_dead_range const *)b;
	if (da->start < db->start) return -1;
	if (da->start > db->start) return 1;
	if (da->end < db->end) return -1;
	if (da->end > db->end) return 1;
	return 0;
}

static void blam_add_dead_range(
	struct blam_dead_range *ranges,
	int *io_count,
	int max_ranges,
	uint32_t start,
	uint32_t end,
	uint32_t limit)
{
	if (!ranges || !io_count || *io_count >= max_ranges)
		return;
	if (start >= end || end > limit)
		return;
	ranges[*io_count].start = start;
	ranges[*io_count].end = end;
	(*io_count)++;
}

static void blam_compact_linear_buf(
	struct openforge_blam_parsed *p,
	struct blam_dead_range *raw_cuts,
	int raw_cnt)
{
	struct blam_dead_range safe[256];
	int sc = 0, i, j;
	uint32_t total_cut = 0u, new_sz, src_pos = 0u, dst_pos = 0u;
	uint8_t *nbuf;

	if (!p || !p->linear_buf || raw_cnt <= 0)
		return;

	/* Only accept a dead range if NO remaining live pointer/fixup targets inside [start, end) */
	for (i = 0; i < raw_cnt && sc < 256; i++)
	{
		uint32_t cs = (raw_cuts[i].start + 3u) & ~3u;
		uint32_t ce = raw_cuts[i].end & ~3u;
		int blocked = 0;
		if (cs < 0x20u || ce <= cs || ce > p->linear_size)
			continue;
		for (j = 0; j < p->ptr_fixup_count; j++)
		{
			uint32_t fr = p->ptr_fixups[j].field_rel;
			uint32_t tr = p->ptr_fixups[j].target_rel;
			if (fr >= cs && fr < ce) { blocked = 1; break; }
			if (tr != 0xFFFFFFFFu && tr >= cs && tr < ce) { blocked = 1; break; }
		}
		if (!blocked)
		{
			for (j = 0; j < p->ref_fixup_count; j++)
			{
				uint32_t fr = p->ref_fixups[j].field_rel;
				if (fr >= cs && fr < ce) { blocked = 1; break; }
			}
		}
		if (!blocked)
		{
			safe[sc].start = cs;
			safe[sc].end = ce;
			sc++;
		}
	}
	if (sc == 0)
		return;

	qsort(safe, (size_t)sc, sizeof(safe[0]), blam_cmp_dead_range);
	{
		int m = 0;
		for (i = 0; i < sc; i++)
		{
			if (m > 0 && safe[i].start <= safe[m - 1].end)
			{
				if (safe[i].end > safe[m - 1].end)
					safe[m - 1].end = safe[i].end;
			}
			else
			{
				safe[m++] = safe[i];
			}
		}
		sc = m;
	}
	for (i = 0; i < sc; i++)
		total_cut += (safe[i].end - safe[i].start);
	if (total_cut == 0u || total_cut >= p->linear_size)
		return;

	new_sz = p->linear_size - total_cut;
	nbuf = (uint8_t *)malloc((size_t)new_sz);
	if (!nbuf)
		return;
	for (i = 0; i < sc; i++)
	{
		if (safe[i].start > src_pos)
		{
			uint32_t k = safe[i].start - src_pos;
			memcpy(nbuf + dst_pos, p->linear_buf + src_pos, k);
			dst_pos += k;
		}
		src_pos = safe[i].end;
	}
	if (src_pos < p->linear_size)
	{
		memcpy(nbuf + dst_pos, p->linear_buf + src_pos, p->linear_size - src_pos);
		dst_pos += (p->linear_size - src_pos);
	}

	for (i = 0; i < p->ptr_fixup_count; i++)
	{
		uint32_t sh_f = 0u, sh_t = 0u;
		uint32_t fr = p->ptr_fixups[i].field_rel;
		uint32_t tr = p->ptr_fixups[i].target_rel;
		for (j = 0; j < sc; j++)
		{
			if (fr >= safe[j].end) sh_f += (safe[j].end - safe[j].start);
			if (tr != 0xFFFFFFFFu && tr >= safe[j].end) sh_t += (safe[j].end - safe[j].start);
		}
		p->ptr_fixups[i].field_rel = fr - sh_f;
		if (tr != 0xFFFFFFFFu)
			p->ptr_fixups[i].target_rel = tr - sh_t;
	}
	for (i = 0; i < p->ref_fixup_count; i++)
	{
		uint32_t sh_f = 0u;
		uint32_t fr = p->ref_fixups[i].field_rel;
		for (j = 0; j < sc; j++)
		{
			if (fr >= safe[j].end) sh_f += (safe[j].end - safe[j].start);
		}
		p->ref_fixups[i].field_rel = fr - sh_f;
	}

	free(p->linear_buf);
	p->linear_buf = nbuf;
	p->linear_size = dst_pos;
}

static float blam_clamp_unit_f(float v)
{
	if (v != v) return 0.0f;
	if (v < -1.0f) return -1.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

static void blam_sanitize_vertex_68(uint8_t *v, int32_t node_limit)
{
	float fvals[14];
	int16_t n0, n1;
	float w0, w1, nlen;
	int k;
	if (node_limit <= 0) node_limit = 1;
	memcpy(fvals, v + 0x0Cu, 11u * 4u);
	for (k = 0; k < 9; k++)
		fvals[k] = blam_clamp_unit_f(fvals[k]);
	nlen = sqrtf(fvals[0] * fvals[0] + fvals[1] * fvals[1] + fvals[2] * fvals[2]);
	if (nlen > 0.0001f)
	{
		fvals[0] /= nlen; fvals[1] /= nlen; fvals[2] /= nlen;
	}
	else
	{
		fvals[0] = 0.0f; fvals[1] = 0.0f; fvals[2] = 1.0f;
	}
	for (k = 9; k < 11; k++)
	{
		if (fvals[k] != fvals[k]) fvals[k] = 0.0f;
	}
	memcpy(v + 0x0Cu, fvals, 11u * 4u);
	memcpy(&n0, v + 0x38u, 2u);
	memcpy(&n1, v + 0x3Au, 2u);
	memcpy(&w0, v + 0x3Cu, 4u);
	memcpy(&w1, v + 0x40u, 4u);
	if (n0 < 0 || n0 >= node_limit) n0 = 0;
	if (n1 < 0 || n1 >= node_limit)
	{
		n1 = n0;
		w0 = 1.0f;
		w1 = 0.0f;
	}
	if (w0 != w0 || w0 < 0.0f || w0 > 1.0f) w0 = 1.0f;
	if (w1 != w1 || w1 < 0.0f || w1 > 1.0f) w1 = 1.0f - w0;
	if (w0 + w1 > 0.0001f)
	{
		float ws = w0 + w1;
		w0 /= ws; w1 /= ws;
	}
	else
	{
		w0 = 1.0f; w1 = 0.0f;
	}
	memcpy(v + 0x38u, &n0, 2u);
	memcpy(v + 0x3Au, &n1, 2u);
	memcpy(v + 0x3Cu, &w0, 4u);
	memcpy(v + 0x40u, &w1, 4u);
}

static int32_t blam_bake_ce_rec(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	struct blam_visit_node *visiting,
	int depth)
{
	int32_t existing, idx, pcnt;
	struct openforge_blam_entry const *ent;
	struct openforge_blam_parsed parsed;
	struct tag_schema_group const *sgrp;
	uint32_t g1, g2, tag_foff, tag_data_offset, handle = 0xFFFFFFFFu, name_addr = 0u;
	uint32_t write_sz, eff_group;
	struct blam_dead_range dead_cuts[256];
	int dead_cnt = 0;
	int i;
	int32_t *dep_idxs = NULL;

	uint32_t lookup_group;

	if (!out || !out->data || !io_tag_data_offset || !tag_path || !tag_path[0] || depth >= 32)
		return -1;

	lookup_group = (group_tag == 'mode') ? 'mod2' : group_tag;
	existing = openforge_cb_out_find_tag(out, *io_tag_data_offset, lookup_group, tag_path);
	if (existing < 0 && lookup_group != group_tag)
		existing = openforge_cb_out_find_tag(out, *io_tag_data_offset, group_tag, tag_path);
	if (existing >= 0)
	{
		s_bake_stats.stock_dedup_hits++;
		return existing;
	}

	/* Guard against self-referential / cyclic loose tag graphs */
	for (i = 0; i < depth; i++)
	{
		if (visiting[i].group_tag == lookup_group && _stricmp(visiting[i].tag_path, tag_path) == 0)
			return -1;
	}

	ent = openforge_blam_find(group_tag, tag_path);
	if (!ent)
		return -1;

	if (!openforge_blam_parse_file(ent->file_path, &parsed, NULL, 0))
		return -1;

	eff_group = parsed.group_tag ? parsed.group_tag : group_tag;
	visiting[depth].group_tag = lookup_group;
	snprintf(visiting[depth].tag_path, sizeof(visiting[depth].tag_path), "%s", tag_path);

	/* 1. Depth-first bake dependencies FIRST so pre-tag splices happen before parent tag write */
	pcnt = parsed.ref_fixup_count;
	if (pcnt > 0)
	{
		dep_idxs = (int32_t *)malloc((size_t)pcnt * sizeof(int32_t));
		if (!dep_idxs)
		{
			openforge_blam_parsed_free(&parsed);
			return -1;
		}
		for (i = 0; i < pcnt; i++)
			dep_idxs[i] = -1;
	}
	for (i = 0; i < pcnt; i++)
	{
		struct openforge_blam_ref_fixup const *rf = &parsed.ref_fixups[i];
		uint32_t dep_find_grp = (rf->group_tag == 'mode') ? 'mod2' : rf->group_tag;
		int32_t di = openforge_cb_out_find_tag(out, *io_tag_data_offset, dep_find_grp, rf->target_path);
		if (di < 0 && dep_find_grp != rf->group_tag)
			di = openforge_cb_out_find_tag(out, *io_tag_data_offset, rf->group_tag, rf->target_path);
		if (di >= 0)
			s_bake_stats.stock_dedup_hits++;
		if (di < 0 && openforge_blam_find(rf->group_tag, rf->target_path))
			di = blam_bake_ce_rec(out, io_tag_data_offset, scnr_off, rf->group_tag, rf->target_path, visiting, depth + 1);
		if (di < 0 && rf->group_tag == 'mod2' && openforge_blam_find('mode', rf->target_path))
			di = blam_bake_ce_rec(out, io_tag_data_offset, scnr_off, 'mode', rf->target_path, visiting, depth + 1);
		if (di < 0)
			di = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, dep_find_grp, rf->target_path, NULL, 0);
		dep_idxs[i] = di;
	}

	/* 2. For 'bitm', splice raw pixel bytes before tag_data_offset and clear import_bitmap */
	if (eff_group == 'bitm' && parsed.linear_size >= 0x6Cu)
	{
		uint32_t imp_field = (uint32_t)offsetof(struct bitmap_group, import_bitmap);
		uint32_t px_field = (uint32_t)offsetof(struct bitmap_group, pixel_data);
		int32_t pdsz = 0, impsz = 0;
		uint32_t pd_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, px_field, 1u);
		uint32_t imp_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, imp_field, 1u);
		int32_t bdcnt = 0, bi;
		uint32_t bd_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, 0x60u, 0u);

		memcpy(&impsz, parsed.linear_buf + imp_field, 4);
		if (impsz > 0 && imp_rel != 0xFFFFFFFFu && imp_rel + (uint32_t)impsz <= parsed.linear_size)
			blam_add_dead_range(dead_cuts, &dead_cnt, 256, imp_rel, imp_rel + (uint32_t)impsz, parsed.linear_size);
		memset(parsed.linear_buf + imp_field, 0, 20u);
		blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, imp_field, 1u);

		memcpy(&pdsz, parsed.linear_buf + px_field, 4);
		memcpy(&bdcnt, parsed.linear_buf + 0x60u, 4);
		if (pdsz > 0 && pd_rel != 0xFFFFFFFFu && pd_rel + (uint32_t)pdsz <= parsed.linear_size)
		{
			uint32_t base_file_off = 0u;
			if (!openforge_cb_splice_pre_tag_media(out, io_tag_data_offset,
					parsed.linear_buf + pd_rel, (uint32_t)pdsz, &base_file_off))
			{
				if (dep_idxs) free(dep_idxs);
				openforge_blam_parsed_free(&parsed);
				return -1;
			}
			for (bi = 0; bi < bdcnt && bd_rel != 0xFFFFFFFFu; bi++)
			{
				uint32_t bdo = bd_rel + (uint32_t)bi * 48u;
				uint32_t rel_px = 0u, px_sz = 0u;
				uint16_t flg = 0u;
				if (bdo + 48u > parsed.linear_size) break;
				memcpy(&flg, parsed.linear_buf + bdo + 0x0Eu, 2);
				memcpy(&rel_px, parsed.linear_buf + bdo + 0x18u, 4);
				memcpy(&px_sz, parsed.linear_buf + bdo + 0x1Cu, 4);
				if (px_sz == 0u || (uint64_t)rel_px + (uint64_t)px_sz > (uint64_t)(uint32_t)pdsz)
				{
					uint32_t z = 0u;
					flg &= (uint16_t)~(0x0100u | 0x0080u | 0x0008u);
					memcpy(parsed.linear_buf + bdo + 0x0Eu, &flg, 2);
					memcpy(parsed.linear_buf + bdo + 0x18u, &z, 4);
					memcpy(parsed.linear_buf + bdo + 0x1Cu, &z, 4);
				}
				else
				{
					flg &= (uint16_t)~(0x0100u | 0x0008u); /* Unswizzled internal CE pixels */
					flg |= 0x0080u;                        /* _bitmap_cached_bit */
					memcpy(parsed.linear_buf + bdo + 0x0Eu, &flg, 2);
					rel_px += base_file_off;
					memcpy(parsed.linear_buf + bdo + 0x18u, &rel_px, 4);
				}
			}
			s_bake_stats.bitm_spliced++;
			s_bake_stats.media_bytes_spliced += (uint32_t)pdsz;
			blam_add_dead_range(dead_cuts, &dead_cnt, 256, pd_rel, pd_rel + (uint32_t)pdsz, parsed.linear_size);
			memset(parsed.linear_buf + px_field, 0, 20u); /* pixel_data not used inline in CE maps */
			blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, px_field, 1u);
		}
		else if (pdsz <= 0)
		{
			for (bi = 0; bi < bdcnt && bd_rel != 0xFFFFFFFFu; bi++)
			{
				uint32_t bdo = bd_rel + (uint32_t)bi * 48u;
				uint16_t flg = 0u;
				uint32_t z = 0u;
				if (bdo + 48u > parsed.linear_size) break;
				memcpy(&flg, parsed.linear_buf + bdo + 0x0Eu, 2);
				flg &= (uint16_t)~(0x0100u | 0x0080u | 0x0008u);
				memcpy(parsed.linear_buf + bdo + 0x0Eu, &flg, 2);
				memcpy(parsed.linear_buf + bdo + 0x18u, &z, 4);
				memcpy(parsed.linear_buf + bdo + 0x1Cu, &z, 4);
			}
			memset(parsed.linear_buf + px_field, 0, 20u);
			blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, px_field, 1u);
		}
	}

	/* 2b. For 'snd!', byte-swap BE uncompressed PCM (comp==0) to LE and externalize samples pre-tag_data_offset */
	if (eff_group == 'snd!' && parsed.linear_size >= sizeof(struct sound_definition))
	{
		uint32_t pr_field = (uint32_t)offsetof(struct sound_definition, pitch_ranges);
		int16_t root_comp = 0;
		int32_t pr_cnt = 0, pri;
		uint32_t pr_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pr_field, 0u);
		memcpy(&root_comp, parsed.linear_buf + (uint32_t)offsetof(struct sound_definition, compression), 2);
		memcpy(&pr_cnt, parsed.linear_buf + pr_field, 4);
		for (pri = 0; pri < pr_cnt && pr_rel != 0xFFFFFFFFu; pri++)
		{
			uint32_t pro = pr_rel + (uint32_t)pri * (uint32_t)sizeof(struct sound_pitch_range);
			uint32_t pm_field;
			int32_t pm_cnt = 0, pmi;
			uint32_t pm_rel;
			if (pro + sizeof(struct sound_pitch_range) > parsed.linear_size) break;
			pm_field = pro + (uint32_t)offsetof(struct sound_pitch_range, permutations);
			pm_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pm_field, 0u);
			memcpy(&pm_cnt, parsed.linear_buf + pm_field, 4);
			for (pmi = 0; pmi < pm_cnt && pm_rel != 0xFFFFFFFFu; pmi++)
			{
				uint32_t pmo = pm_rel + (uint32_t)pmi * (uint32_t)sizeof(struct sound_permutation);
				uint32_t samp_field;
				int32_t ssz = 0;
				int16_t pm_comp = 0;
				uint32_t sd_rel;
				if (pmo + sizeof(struct sound_permutation) > parsed.linear_size) break;
				{
					uint32_t unk0 = 0xFFFFFFFFu, unk1 = 0u;
					memcpy(parsed.linear_buf + pmo + (uint32_t)offsetof(struct sound_permutation, unknown0), &unk0, 4);
					memcpy(parsed.linear_buf + pmo + (uint32_t)offsetof(struct sound_permutation, unknown1), &unk1, 4);
				}
				memcpy(&pm_comp, parsed.linear_buf + pmo + (uint32_t)offsetof(struct sound_permutation, compression), 2);
				if (pm_comp < 0) pm_comp = root_comp;
				samp_field = pmo + (uint32_t)offsetof(struct sound_permutation, samples);
				sd_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, samp_field, 1u);
				memcpy(&ssz, parsed.linear_buf + samp_field, 4);
				if (ssz > 0 && sd_rel != 0xFFFFFFFFu && sd_rel + (uint32_t)ssz <= parsed.linear_size)
				{
					uint32_t base_foff = 0u;
					uint8_t *le_pcm = NULL;
					uint8_t const *src_pcm = parsed.linear_buf + sd_rel;
					if (pm_comp == 0 && (uint32_t)ssz >= 2u)
					{
						le_pcm = (uint8_t *)malloc((size_t)ssz);
						if (le_pcm)
						{
							int32_t si;
							memcpy(le_pcm, src_pcm, (size_t)ssz);
							for (si = 0; si + 1 < ssz; si += 2)
								blam_swap16_inplace(le_pcm + si);
							src_pcm = le_pcm;
						}
					}
					if (openforge_cb_splice_pre_tag_media(out, io_tag_data_offset,
							src_pcm, (uint32_t)ssz, &base_foff))
					{
						uint32_t flg = 0u, z = 0u, sz_u = (uint32_t)ssz;
						memcpy(&flg, parsed.linear_buf + samp_field + 4u, 4);
						flg &= ~1u; /* Clear external sounds.map bit */
						memcpy(parsed.linear_buf + samp_field + 4u, &flg, 4);
						memcpy(parsed.linear_buf + samp_field + 8u, &base_foff, 4);
						memcpy(parsed.linear_buf + samp_field + 12u, &z, 4);
						memcpy(parsed.linear_buf + samp_field + 0u, &sz_u, 4);
						memcpy(parsed.linear_buf + pmo + (uint32_t)offsetof(struct sound_permutation, sample_buffer_size), &sz_u, 4);
						blam_add_dead_range(dead_cuts, &dead_cnt, 256, sd_rel, sd_rel + (uint32_t)ssz, parsed.linear_size);
						blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, samp_field, 1u);
						s_bake_stats.snd_spliced++;
						s_bake_stats.media_bytes_spliced += (uint32_t)ssz;
					}
					free(le_pcm);
				}
			}
		}
	}

	/* 3. For 'mode' -> convert 104B parts into 132B CE 'mod2' parts, then splice vertex/triangle pools */
	if (eff_group == 'mode' && parsed.linear_size >= 0xE8u)
	{
		uint32_t mflags = 0u;
		int32_t gcnt = 0, gi;
		uint32_t g_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, 0xD0u, 0u);
		memcpy(&mflags, parsed.linear_buf + 0x00u, 4);
		mflags &= ~0x02u; /* clear _gbxmodel_parts_have_local_nodes_bit */
		memcpy(parsed.linear_buf + 0x00u, &mflags, 4);
		memcpy(&gcnt, parsed.linear_buf + 0xD0u, 4);
		for (gi = 0; gi < gcnt && g_rel != 0xFFFFFFFFu; gi++)
		{
			uint32_t gf = g_rel + (uint32_t)gi * 48u;
			int32_t pcnt_m = 0, pi;
			uint32_t p_rel, new_parts_rel, old_parts_end, aligned_old_sz;
			uint8_t *grown;
			if (gf + 48u > parsed.linear_size) break;
			p_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, gf + 36u, 0u);
			memcpy(&pcnt_m, parsed.linear_buf + gf + 36u, 4);
			if (pcnt_m <= 0 || p_rel == 0xFFFFFFFFu || p_rel + (uint32_t)pcnt_m * 104u > parsed.linear_size)
				continue;
			old_parts_end = p_rel + (uint32_t)pcnt_m * 104u;
			aligned_old_sz = (parsed.linear_size + 3u) & ~3u;
			grown = (uint8_t *)realloc(parsed.linear_buf, (size_t)(aligned_old_sz + (uint32_t)pcnt_m * 132u));
			if (!grown)
			{
				if (dep_idxs) free(dep_idxs);
				openforge_blam_parsed_free(&parsed);
				return -1;
			}
			parsed.linear_buf = grown;
			if (aligned_old_sz > parsed.linear_size)
				memset(parsed.linear_buf + parsed.linear_size, 0, aligned_old_sz - parsed.linear_size);
			new_parts_rel = aligned_old_sz;
			parsed.linear_size = aligned_old_sz + (uint32_t)pcnt_m * 132u;
			memset(parsed.linear_buf + new_parts_rel, 0, (size_t)pcnt_m * 132u);
			for (pi = 0; pi < pcnt_m; pi++)
			{
				uint32_t src_p = p_rel + (uint32_t)pi * 104u;
				uint32_t dst_p = new_parts_rel + (uint32_t)pi * 132u;
				int fx_i;
				memcpy(parsed.linear_buf + dst_p, parsed.linear_buf + src_p, 104u);
				for (fx_i = 0; fx_i < parsed.ptr_fixup_count; fx_i++)
				{
					uint32_t fr = parsed.ptr_fixups[fx_i].field_rel;
					if (fr >= src_p && fr < src_p + 104u)
						parsed.ptr_fixups[fx_i].field_rel = dst_p + (fr - src_p);
				}
				for (fx_i = 0; fx_i < parsed.ref_fixup_count; fx_i++)
				{
					uint32_t fr = parsed.ref_fixups[fx_i].field_rel;
					if (fr >= src_p && fr < src_p + 104u)
						parsed.ref_fixups[fx_i].field_rel = dst_p + (fr - src_p);
				}
			}
			{
				int fx_i;
				for (fx_i = 0; fx_i < parsed.ptr_fixup_count; fx_i++)
				{
					if (parsed.ptr_fixups[fx_i].field_rel == gf + 36u && parsed.ptr_fixups[fx_i].kind == 0u)
						parsed.ptr_fixups[fx_i].target_rel = new_parts_rel;
				}
			}
			blam_add_dead_range(dead_cuts, &dead_cnt, 256, p_rel, old_parts_end, parsed.linear_size);
		}
		eff_group = 'mod2';
	}

	if (eff_group == 'mod2' && parsed.linear_size >= 0xE8u)
	{
		uint32_t pstride = 132u;
		uint32_t mflags = 0u;
		int local_nodes;
		int32_t node_cnt = 0, gcnt = 0, shdr_cnt = 0, gi;
		uint32_t g_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, 0xD0u, 0u);
		memcpy(&mflags, parsed.linear_buf + 0x00u, 4);
		local_nodes = (mflags & 0x02u) != 0u;
		memcpy(&node_cnt, parsed.linear_buf + 0xB8u, 4);
		memcpy(&gcnt, parsed.linear_buf + 0xD0u, 4);
		memcpy(&shdr_cnt, parsed.linear_buf + 0xDCu, 4);
		for (gi = 0; gi < gcnt && g_rel != 0xFFFFFFFFu; gi++)
		{
			uint32_t gf = g_rel + (uint32_t)gi * 48u;
			int32_t pcnt_m = 0, pi;
			uint32_t p_rel;
			if (gf + 48u > parsed.linear_size) break;
			p_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, gf + 36u, 0u);
			memcpy(&pcnt_m, parsed.linear_buf + gf + 36u, 4);
			for (pi = 0; pi < pcnt_m && p_rel != 0xFFFFFFFFu; pi++)
			{
				uint32_t pf = p_rel + (uint32_t)pi * pstride;
				int32_t tcnt = 0, ucnt = 0, ccnt = 0;
				int16_t s_idx = 0, cp_node = 0, cs_node = 0;
				int8_t prev_p = -1, next_p = -1;
				uint32_t u_rel, c_rel, t_rel;
				uint8_t lnc = 0u;
				int have_u, have_c, have_t;
				if (pf + pstride > parsed.linear_size) break;

				/* Clamp part header indices */
				memcpy(&s_idx, parsed.linear_buf + pf + 0x04u, 2);
				if (s_idx < 0 || (shdr_cnt > 0 && s_idx >= shdr_cnt))
				{
					s_idx = 0;
					memcpy(parsed.linear_buf + pf + 0x04u, &s_idx, 2);
				}
				prev_p = (int8_t)parsed.linear_buf[pf + 0x06u];
				next_p = (int8_t)parsed.linear_buf[pf + 0x07u];
				if (prev_p < -1 || prev_p >= pcnt_m) parsed.linear_buf[pf + 0x06u] = 0xFFu;
				if (next_p < -1 || next_p >= pcnt_m) parsed.linear_buf[pf + 0x07u] = 0xFFu;
				memcpy(&cp_node, parsed.linear_buf + pf + 0x08u, 2);
				memcpy(&cs_node, parsed.linear_buf + pf + 0x0Au, 2);
				if (cp_node < 0 || (node_cnt > 0 && cp_node >= node_cnt))
				{
					cp_node = 0;
					memcpy(parsed.linear_buf + pf + 0x08u, &cp_node, 2);
				}
				if (cs_node < 0 || (node_cnt > 0 && cs_node >= node_cnt))
				{
					cs_node = 0;
					memcpy(parsed.linear_buf + pf + 0x0Au, &cs_node, 2);
				}
				if (local_nodes)
				{
					uint8_t ni;
					lnc = parsed.linear_buf[pf + 0x6Bu];
					if (lnc == 0 || lnc > 22u)
					{
						lnc = 1u;
						parsed.linear_buf[pf + 0x6Bu] = 1u;
						parsed.linear_buf[pf + 0x6Cu] = 0u;
					}
					for (ni = 0; ni < lnc; ni++)
					{
						if (node_cnt > 0 && parsed.linear_buf[pf + 0x6Cu + ni] >= (uint8_t)node_cnt)
							parsed.linear_buf[pf + 0x6Cu + ni] = 0u;
					}
				}

				u_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 32u, 0u);
				c_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 44u, 0u);
				t_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 56u, 0u);
				memcpy(&ucnt, parsed.linear_buf + pf + 32u, 4);
				memcpy(&ccnt, parsed.linear_buf + pf + 44u, 4);
				memcpy(&tcnt, parsed.linear_buf + pf + 56u, 4);
				have_u = (ucnt > 0 && u_rel != 0xFFFFFFFFu && u_rel + (uint32_t)ucnt * 68u <= parsed.linear_size);
				have_c = (ccnt > 0 && c_rel != 0xFFFFFFFFu && c_rel + (uint32_t)ccnt * 32u <= parsed.linear_size);
				have_t = (tcnt > 0 && t_rel != 0xFFFFFFFFu && t_rel + (uint32_t)tcnt * 6u <= parsed.linear_size);
				if (have_t && (have_u || have_c))
				{
					uint8_t *sanitized_verts = NULL;
					int32_t use_vcnt = 0;
					int32_t raw_cnt = tcnt * 3;
					int32_t ic = raw_cnt;
					uint16_t const *raw_tri = (uint16_t const *)(parsed.linear_buf + t_rel);
					uint16_t *strips = NULL;
					int32_t max_vert_node = (local_nodes && lnc > 0) ? (int32_t)lnc : node_cnt;
					while (ic > 0 && raw_tri[ic - 1] == 0xFFFFu)
						ic--;
					if (have_u)
					{
						use_vcnt = ucnt;
						sanitized_verts = (uint8_t *)malloc((size_t)use_vcnt * 68u);
						if (sanitized_verts)
							memcpy(sanitized_verts, parsed.linear_buf + u_rel, (size_t)use_vcnt * 68u);
					}
					else
					{
						use_vcnt = ccnt;
						sanitized_verts = blam_expand_compressed_verts(parsed.linear_buf + c_rel, ccnt, max_vert_node);
					}
					if (sanitized_verts && use_vcnt > 0)
					{
						int32_t vi;
						for (vi = 0; vi < use_vcnt; vi++)
							blam_sanitize_vertex_68(sanitized_verts + (uint32_t)vi * 68u, max_vert_node);
					}
					if (ic >= 3 && sanitized_verts && use_vcnt > 0)
						strips = (uint16_t *)malloc((size_t)(ic + 2) * sizeof(uint16_t));
					if (strips)
					{
						int32_t k;
						uint32_t vtx_rel = 0u, idx_rel = 0u;
						memcpy(strips, raw_tri, (size_t)ic * 2u);
						strips[ic] = 0xFFFFu;
						strips[ic + 1] = 0xFFFFu;
						for (k = 0; k < ic; k++)
							if (strips[k] >= (uint16_t)use_vcnt) strips[k] = 0u;
						if (openforge_cb_splice_model_raw(out, io_tag_data_offset,
								sanitized_verts, (uint32_t)use_vcnt * 68u,
								strips, (uint32_t)(ic + 2) * 2u,
								&vtx_rel, &idx_rel))
						{
							int16_t st = 1;  /* TRIANGLE_BUFFER_TYPE_PRECOMPILED_STRIP */
							int16_t vt = 4;  /* uncompressed */
							int32_t tri_cnt = ic - 2;
							uint32_t z = 0u;
							memcpy(parsed.linear_buf + pf + 68u, &st, 2);
							memcpy(parsed.linear_buf + pf + 72u, &tri_cnt, 4);
							memcpy(parsed.linear_buf + pf + 76u, &idx_rel, 4);
							memcpy(parsed.linear_buf + pf + 80u, &idx_rel, 4);
							memcpy(parsed.linear_buf + pf + 84u, &vt, 2);
							memcpy(parsed.linear_buf + pf + 88u, &use_vcnt, 4);
							memcpy(parsed.linear_buf + pf + 92u, &z, 4);
							memcpy(parsed.linear_buf + pf + 96u, &vtx_rel, 4);
							memcpy(parsed.linear_buf + pf + 100u, &vtx_rel, 4);

							if (have_u) blam_add_dead_range(dead_cuts, &dead_cnt, 256, u_rel, u_rel + (uint32_t)ucnt * 68u, parsed.linear_size);
							if (have_c) blam_add_dead_range(dead_cuts, &dead_cnt, 256, c_rel, c_rel + (uint32_t)ccnt * 32u, parsed.linear_size);
							blam_add_dead_range(dead_cuts, &dead_cnt, 256, t_rel, t_rel + (uint32_t)tcnt * 6u, parsed.linear_size);
							memset(parsed.linear_buf + pf + 32u, 0, 36u);
							blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 32u, 0u);
							blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 44u, 0u);
							blam_skip_ptr_fixup(parsed.ptr_fixups, parsed.ptr_fixup_count, pf + 56u, 0u);
							s_bake_stats.mod2_spliced++;
							s_bake_stats.media_bytes_spliced += (uint32_t)use_vcnt * 68u + (uint32_t)(ic + 2) * 2u;
						}
					}
					free(strips);
					free(sanitized_verts);
				}
			}
		}
	}

	/* 3b. Ensure shader tags carry exact CE v609 shader.type (+0x24) */
	if (parsed.linear_size >= 0x28u)
	{
		int16_t stype = -1;
		if (eff_group == 'senv') stype = 3;
		else if (eff_group == 'soso') stype = 4;
		else if (eff_group == 'sotr') stype = 5;
		else if (eff_group == 'schi') stype = 6;
		else if (eff_group == 'scex') stype = 7;
		else if (eff_group == 'swat') stype = 8;
		else if (eff_group == 'sgla') stype = 9;
		else if (eff_group == 'smet') stype = 10;
		else if (eff_group == 'spla') stype = 11;
		if (stype >= 0)
			memcpy(parsed.linear_buf + 0x24u, &stype, 2);
	}

	/* 3c. Strip dead raw media / replaced part arrays out of linear_buf before allocating in CE tag heap */
	if (dead_cnt > 0)
		blam_compact_linear_buf(&parsed, dead_cuts, dead_cnt);

	write_sz = parsed.linear_size;
	tag_data_offset = *io_tag_data_offset;
	tag_foff = openforge_cb_buf_alloc(out, write_sz, 4u);
	if (!tag_foff || !out->data)
	{
		free(dep_idxs);
		openforge_blam_parsed_free(&parsed);
		return -1;
	}
	memcpy(out->data + tag_foff, parsed.linear_buf, write_sz);

	/* 4. Rebase internal pointers to CE_TAG_BASE_ADDR + rel */
	for (i = 0; i < parsed.ptr_fixup_count; i++)
	{
		struct openforge_blam_ptr_fixup const *pf = &parsed.ptr_fixups[i];
		uint32_t ffoff = tag_foff + pf->field_rel;
		uint32_t va;
		if (pf->target_rel == 0xFFFFFFFFu || pf->target_rel >= write_sz)
			continue;
		if (pf->kind == 1u && eff_group == 'bitm' &&
			(pf->field_rel == 0x1Cu || pf->field_rel == (uint32_t)offsetof(struct bitmap_group, pixel_data)))
			continue;
		va = CE_TAG_BASE_ADDR + (tag_foff - tag_data_offset) + pf->target_rel;
		if (pf->kind == 0u)
			memcpy(out->data + ffoff + 4u, &va, 4);
		else if (pf->kind == 1u)
			memcpy(out->data + ffoff + 12u, &va, 4);
		else if (pf->kind == 2u)
			memcpy(out->data + ffoff + 4u, &va, 4);
	}

	/* 5. Wire resolved tag_reference slots */
	for (i = 0; i < pcnt; i++)
	{
		int32_t di = dep_idxs[i];
		uint32_t ffoff = tag_foff + parsed.ref_fixups[i].field_rel;
		if (di >= 0)
		{
			uint32_t dio = tag_data_offset + 0x28u + (uint32_t)di * 32u;
			if (dio + 32u <= out->size)
			{
				memcpy(out->data + ffoff + 0u, out->data + dio + 0x00u, 4);
				memcpy(out->data + ffoff + 4u, out->data + dio + 0x10u, 4);
				memset(out->data + ffoff + 8u, 0, 4);
				memcpy(out->data + ffoff + 12u, out->data + dio + 0x0Cu, 4);
			}
		}
	}
	free(dep_idxs);

	sgrp = blam_schema_get(eff_group);
	g1 = (sgrp && sgrp->parent_group_tags[0]) ? (uint32_t)sgrp->parent_group_tags[0] : 0xFFFFFFFFu;
	g2 = (sgrp && sgrp->parent_group_tags[1]) ? (uint32_t)sgrp->parent_group_tags[1] : 0xFFFFFFFFu;

	idx = openforge_cb_alloc_custom_tag(
		out, tag_data_offset, scnr_off,
		eff_group, g1, g2, tag_path, tag_foff, &handle, &name_addr);

	/* 5b. Stamp bitmap_data runtime tag_index / cache_block_index for CE validation */
	if (idx >= 0 && eff_group == 'bitm' && parsed.linear_size >= 0x6Cu)
	{
		int32_t bdcnt = 0, bi;
		uint32_t bd_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, 0x60u, 0u);
		memcpy(&bdcnt, parsed.linear_buf + 0x60u, 4);
		for (bi = 0; bi < bdcnt && bd_rel != 0xFFFFFFFFu; bi++)
		{
			uint32_t bdo = tag_foff + bd_rel + (uint32_t)bi * 48u;
			if (bdo + 48u <= out->size)
			{
				uint32_t inv = 0xFFFFFFFFu, z = 0u;
				memcpy(out->data + bdo + 0x20u, &handle, 4);
				memcpy(out->data + bdo + 0x24u, &inv, 4);
				memcpy(out->data + bdo + 0x28u, &z, 4);
				memcpy(out->data + bdo + 0x2Cu, &z, 4);
			}
		}
	}

	/* 6. Stamp sound_permutation unknown2/unknown3 with allocated handle for CE sound_check */
	if (idx >= 0 && eff_group == 'snd!' && parsed.linear_size >= sizeof(struct sound_definition))
	{
		uint32_t pr_field = (uint32_t)offsetof(struct sound_definition, pitch_ranges);
		int32_t pr_cnt = 0, pri;
		uint32_t pr_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pr_field, 0u);
		memcpy(&pr_cnt, parsed.linear_buf + pr_field, 4);
		for (pri = 0; pri < pr_cnt && pr_rel != 0xFFFFFFFFu; pri++)
		{
			uint32_t pro = pr_rel + (uint32_t)pri * (uint32_t)sizeof(struct sound_pitch_range);
			uint32_t pm_field;
			int32_t pm_cnt = 0, pmi;
			uint32_t pm_rel;
			if (pro + sizeof(struct sound_pitch_range) > parsed.linear_size) break;
			pm_field = pro + (uint32_t)offsetof(struct sound_pitch_range, permutations);
			pm_rel = blam_find_ptr_target(parsed.ptr_fixups, parsed.ptr_fixup_count, pm_field, 0u);
			memcpy(&pm_cnt, parsed.linear_buf + pm_field, 4);
			for (pmi = 0; pmi < pm_cnt && pm_rel != 0xFFFFFFFFu; pmi++)
			{
				uint32_t pmo = tag_foff + pm_rel + (uint32_t)pmi * (uint32_t)sizeof(struct sound_permutation);
				if (pmo + sizeof(struct sound_permutation) <= out->size)
				{
					memcpy(out->data + pmo + (uint32_t)offsetof(struct sound_permutation, unknown2), &handle, 4);
					memcpy(out->data + pmo + (uint32_t)offsetof(struct sound_permutation, unknown3), &handle, 4);
				}
			}
		}
	}

	if (idx >= 0)
		s_bake_stats.blam_baked_new++;

	openforge_blam_parsed_free(&parsed);
	(void)name_addr;
	return idx;
}

int32_t openforge_blam_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path)
{
	struct blam_visit_node visiting[32];
	memset(visiting, 0, sizeof(visiting));
	return blam_bake_ce_rec(out, io_tag_data_offset, scnr_off, group_tag, tag_path, visiting, 0);
}
