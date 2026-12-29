/*
FORGE_CACHE_BUILDER.C

Custom Edition (v609) and Halo PC (v7) cache parser, schema-driven tag cloner,
PC-to-CE bitmap/sound internalizer, gbxmodel geometry packer, credits.md
attribution generator, 2D blueprint collision extractor, and "Save Copy As..."
scenario exporter (.map, 140x114 .bmp, .txt).
*/

#ifndef HALO_RELEASE
#define HALO_RELEASE
#endif
#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "openforge_cache_builder.h"
#include "openforge_map_settings.h"
#include "openforge_volumes.h"
#include "openforge_ai_routes.h"
#include "openforge_events.h"
#include "openforge_slim_map.h"
#include "openforge_sections.h"
#include "openforge_env_studio.h"
#include "openforge_packs.h"
#include "openforge_mission.h"
#include "openforge_stock_index.h"
#include "openforge_mcc_hud_fix.h"
#include "openforge_mcc_bitm.h"
#include "openforge_tag_gc.h"
#include "openforge_blam_loader.h"
#include "of_io_guard.h"

extern long port_tag_profiles_scan(void);
extern long port_tag_profiles_count(void);
extern long port_tag_profiles_tag_count(long profile);
extern unsigned long port_tag_profiles_tag_group(long profile, long tag);
extern char const *port_tag_profiles_tag_name(long profile, long tag);
#include "mcc_cache.h"
#include "mcc_cache_format.h"
#include "../../linux/src/sha256.h"
#include "cache_file_formats.h"
#include "openforge_xbox_to_ce.h"
#include "tag_schema.h"
#include "math/real_math.h"
#include "render/render.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "rasterizer/rasterizer_swizzle.h"
#include "rasterizer/rasterizer_geometry.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "sound/sound_definitions.h"
#include "items/item_definitions.h"
#include "units/unit_definitions.h"
/* openforge: external pack profiles disabled until Phase 6 */
#include "openforge_tag_bundle.h"
#include "zlib_prefixed.h"

extern void *custom_edition_sounds_encode(
	void const *samples,
	long size,
	short compression,
	boolean big_endian_pcm,
	long channels,
	long rate,
	long encoded_rate,
	unsigned long *encoded_bytes);
extern void platform_translate_path(char const *xbox_path, char *out_path, unsigned long out_size);

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>
#include "openforge_engine.h"

#ifdef _WIN32
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#ifndef MOVEFILE_WRITE_THROUGH
#define MOVEFILE_WRITE_THROUGH 0x00000008u
#endif
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
#endif

#define FORGE_MKDIR(p) CreateDirectoryA((p), NULL)

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef fopen
#undef fflush
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef remove
#undef rename
#undef _mkdir
#undef mkdir
#undef memcmp
#undef memcpy
#undef memmove
#undef memset

#define fopen(p, m) ((FILE *)forge_host_fopen((p), (m)))
#define remove(p) forge_host_remove((p))

/* ---------- constants */

#define CACHE_HEADER_SIGNATURE 'head'
#define CACHE_FOOTER_SIGNATURE 'foot'
#define TAG_INDEX_SIGNATURE 'tags'
#define CACHE_VERSION_XBOX 5
#define CACHE_VERSION_PC 7
#define CACHE_VERSION_CE 609
#define MCC_FORGE_CACHE_VERSION 13

extern uint32_t openforge_cb_active_tag_base(void);
extern uint32_t openforge_cb_active_tag_capacity(void);
extern int openforge_cb_active_is_mcc(void);
extern void openforge_cb_set_active_target(uint32_t base_va, uint32_t capacity, int is_mcc);

#define CE_TAG_BASE_ADDR openforge_cb_active_tag_base()
#define XBOX_TAG_BASE_ADDR 0x803A6000UL

#define TAG_INSTANCE_SIZE 0x20
/* (a saved map's state text, as large as its loaders read:
openforge_runtime_tags.c's forge_saved_map_state) */
#define FORGE_STATE_TEXT_MAX (4u * 1024u * 1024u)

/* ---------- little-endian memory helpers */

static uint16_t read_u16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t read_s16(void const *p)
{
	return (int16_t)read_u16(p);
}

static uint32_t read_u32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t read_s32(void const *p)
{
	return (int32_t)read_u32(p);
}

static float read_f32(void const *p)
{
	uint32_t bits = read_u32(p);
	float val;
	memcpy(&val, &bits, sizeof(val));
	return val;
}

static void write_u16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFF);
	b[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void write_s16(void *p, int16_t v)
{
	write_u16(p, (uint16_t)v);
}

static void write_u32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFF);
	b[1] = (uint8_t)((v >> 8) & 0xFF);
	b[2] = (uint8_t)((v >> 16) & 0xFF);
	b[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void write_s32(void *p, int32_t v)
{
	write_u32(p, (uint32_t)v);
}

static void write_f32(void *p, float v)
{
	uint32_t bits;
	memcpy(&bits, &v, sizeof(bits));
	write_u32(p, bits);
}

/* ---------- CRC-32 (IEEE 802.3, matching OpenCE cache_file_formats.c) */

static uint32_t forge_crc32_update(uint32_t crc, void const *data, size_t size)
{
	uint8_t const *bytes = (uint8_t const *)data;
	size_t i;
	int bit;

	for (i = 0; i < size; i++)
	{
		crc ^= bytes[i];
		for (bit = 0; bit < 8; bit++)
		{
			crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1UL)));
		}
	}
	return crc;
}

/* ---------- growable byte buffer */

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

static void buf_init(struct forge_byte_buf *b, uint32_t initial_cap)
{
	uint32_t cap = initial_cap ? initial_cap : 65536u;
	b->size = 0;
	b->data = (uint8_t *)calloc(1, cap);
	b->capacity = b->data ? cap : 0u;
}

static void buf_free(struct forge_byte_buf *b)
{
	if (b->data)
		free(b->data);
	b->data = NULL;
	b->size = 0;
	b->capacity = 0;
}

static int buf_alloc_checked(struct forge_byte_buf *b, uint32_t bytes, uint32_t align, uint32_t *out_off)
{
	uint64_t offset64;
	uint64_t needed64;
	uint32_t offset;
	uint32_t needed;

	if (!b || !b->data)
		return 0;
	offset64 = (uint64_t)b->size;
	if (align > 1u)
	{
		uint64_t a64 = (uint64_t)align;
		offset64 = (offset64 + (a64 - 1u)) & ~(a64 - 1u);
	}
	needed64 = offset64 + (uint64_t)bytes;
	if (needed64 > 0x7FFFFFFFu)
		return 0;
	offset = (uint32_t)offset64;
	needed = (uint32_t)needed64;
	if (!b->data || needed > b->capacity)
	{
		uint64_t new_cap64 = b->capacity ? (uint64_t)b->capacity : 65536u;
		uint32_t new_cap;
		uint8_t *new_data;
		while (new_cap64 < needed64 && new_cap64 <= 0x40000000u)
			new_cap64 *= 2u;
		if (new_cap64 < needed64)
			new_cap64 = needed64;
		if (new_cap64 > 0x7FFFFFFFu)
			return 0;
		new_cap = (uint32_t)new_cap64;
		new_data = (uint8_t *)realloc(b->data, new_cap);
		if (!new_data)
			return 0;
		memset(new_data + b->capacity, 0, new_cap - b->capacity);
		b->data = new_data;
		b->capacity = new_cap;
	}
	if (offset > b->size)
		memset(b->data + b->size, 0, offset - b->size);
	if (bytes > 0)
		memset(b->data + offset, 0, bytes);
	b->size = needed;
	if (out_off)
		*out_off = offset;
	return 1;
}

static uint32_t buf_alloc(struct forge_byte_buf *b, uint32_t bytes, uint32_t align)
{
	uint32_t offset = 0u;
	return buf_alloc_checked(b, bytes, align, &offset) ? offset : 0u;
}

static int buf_reserve_additional(struct forge_byte_buf *b, uint32_t add_bytes)
{
	uint64_t needed64;
	uint64_t ncap64;
	uint32_t ncap;
	uint8_t *nd;

	if (!b || !b->data)
		return 0;
	needed64 = (uint64_t)b->size + (uint64_t)add_bytes;
	if (needed64 > 0x7FFFFFFFu)
		return 0;
	if ((uint32_t)needed64 <= b->capacity)
		return 1;
	ncap64 = b->capacity ? (uint64_t)b->capacity : 65536u;
	while (ncap64 < needed64 && ncap64 <= 0x40000000u)
		ncap64 *= 2u;
	if (ncap64 < needed64)
		ncap64 = needed64;
	if (ncap64 > 0x7FFFFFFFu)
		return 0;
	ncap = (uint32_t)ncap64;
	nd = (uint8_t *)realloc(b->data, ncap);
	if (!nd)
		return 0;
	b->data = nd;
	b->capacity = ncap;
	return 1;
}

static int cb_buf_append_bytes(struct forge_byte_buf *b, void const *src, uint32_t len)
{
	uint32_t off = 0u;
	if (!b || !b->data)
		return 0;
	if (!src || len == 0)
		return 1;
	if (!buf_alloc_checked(b, len, 1u, &off))
		return 0;
	memcpy(b->data + off, src, len);
	return 1;
}

static int cb_is_valid_output_map_name(char const *name)
{
	if (!name || !name[0])
		return 0;
	if (strpbrk(name, "/\\:") != NULL || strstr(name, "..") != NULL)
		return 0;
	if (_stricmp(name, "bitmaps") == 0 || _stricmp(name, "bitmaps.map") == 0 ||
		_stricmp(name, "sounds") == 0 || _stricmp(name, "sounds.map") == 0 ||
		_stricmp(name, "loc") == 0 || _stricmp(name, "loc.map") == 0 ||
		_stricmp(name, "ui") == 0 || _stricmp(name, "ui.map") == 0)
		return 0;
	return 1;
}

static void cb_translate_xbox_virtual_path(char const *path, char *out_host, size_t cap)
{
	if (!path || !out_host || cap == 0u)
		return;
	if ((path[0] == 'd' || path[0] == 'D' || path[0] == 'h' || path[0] == 'H' ||
		 path[0] == 'z' || path[0] == 'Z' || path[0] == 't' || path[0] == 'T' ||
		 path[0] == 'u' || path[0] == 'U') &&
		path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
	{
		char norm[1024];
		size_t i;
		snprintf(norm, sizeof(norm), "%s", path);
		for (i = 0; norm[i]; i++)
			if (norm[i] == '/') norm[i] = '\\';
		platform_translate_path(norm, out_host, (unsigned long)cap);
	}
	else
	{
		snprintf(out_host, cap, "%s", path);
	}
}

static int cb_move_replace_atomic(char const *src_path, char const *dst_path)
{
	char src_host[1024];
	char dst_host[1024];

	cb_translate_xbox_virtual_path(src_path, src_host, sizeof(src_host));
	cb_translate_xbox_virtual_path(dst_path, dst_host, sizeof(dst_host));
#ifdef _WIN32
	return MoveFileExA(src_host, dst_host, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
	return rename(src_host, dst_host) == 0;
#endif
}

/* ---------- schema lookup */

static struct tag_schema_group const *forge_schema_group_get(uint32_t group_tag)
{
	struct tag_schema_group const *const *list;
	struct tag_schema_group const *group;

	for (group = tag_schema_custom_edition_groups; group->group_tag; group++)
	{
		if (group->group_tag == group_tag)
			return group;
	}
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

static int forge_groups_compatible(uint32_t group_a, uint32_t group_b)
{
	if (group_a == group_b)
		return 1;
	if ((group_a == 'mod2' && group_b == 'mode') || (group_a == 'mode' && group_b == 'mod2'))
		return 1;
	if ((group_a == 'scex' && group_b == 'schi') || (group_a == 'schi' && group_b == 'scex'))
		return 1;
	return 0;
}

/* ---------- source .map loader */

struct forge_source_map
{
	char path[512];
	char filename[128];
	char map_name[36];
	uint8_t *data;
	uint32_t file_size;
	int32_t version;
	int16_t scenario_type;
	uint32_t tag_base_addr;
	uint32_t tag_data_offset;
	uint32_t tag_data_size;
	uint32_t instances_offset;
	int32_t scenario_tag_index;
	int32_t tag_count;
	uint32_t model_vertex_data_offset;
	uint32_t model_index_data_offset;
	uint32_t model_data_size;
};

static void forge_extract_basename(char const *path, char *out_name, size_t max_len)
{
	char const *slash1 = strrchr(path, '/');
	char const *slash2 = strrchr(path, '\\');
	char const *base = slash1 > slash2 ? slash1 + 1 : (slash2 ? slash2 + 1 : path);
	snprintf(out_name, max_len, "%s", base);
}

static int forge_source_map_open_memory(
	uint8_t const *mem_data,
	uint32_t mem_size,
	char const *path_hint,
	struct forge_source_map *map)
{
	uint32_t tag_hdr_off;
	uint32_t inst_addr;

	memset(map, 0, sizeof(*map));
	if (!mem_data || mem_size < 0x800u)
		return 0;
	if (path_hint && path_hint[0])
	{
		snprintf(map->path, sizeof(map->path), "%s", path_hint);
		forge_extract_basename(path_hint, map->filename, sizeof(map->filename));
	}
	if (read_u32(mem_data) != CACHE_HEADER_SIGNATURE ||
		read_u32(mem_data + 0x7FC) != CACHE_FOOTER_SIGNATURE)
		return 0;
	map->version = read_s32(mem_data + 0x04);
	if (map->version != CACHE_VERSION_CE && map->version != CACHE_VERSION_PC && map->version != MCC_FORGE_CACHE_VERSION)
		return 0;
	map->tag_data_offset = read_u32(mem_data + 0x10);
	map->tag_data_size = read_u32(mem_data + 0x14);
	memcpy(map->map_name, mem_data + 0x20, 32);
	map->map_name[31] = 0;
	map->scenario_type = read_s16(mem_data + 0x60);
	map->file_size = mem_size;
	map->data = (uint8_t *)malloc(mem_size);
	if (!map->data)
		return 0;
	memcpy(map->data, mem_data, mem_size);

	if (map->tag_data_offset < 0x800u || map->tag_data_size < 0x28u ||
		map->tag_data_offset + map->tag_data_size > map->file_size)
	{
		free(map->data);
		map->data = NULL;
		return 0;
	}
	tag_hdr_off = map->tag_data_offset;
	if (read_u32(map->data + tag_hdr_off + 0x24) != TAG_INDEX_SIGNATURE)
	{
		free(map->data);
		map->data = NULL;
		return 0;
	}
	inst_addr = read_u32(map->data + tag_hdr_off + 0x00);
	map->scenario_tag_index = read_s32(map->data + tag_hdr_off + 0x04) & 0xFFFF;
	map->tag_count = read_s32(map->data + tag_hdr_off + 0x0C);
	map->model_vertex_data_offset = read_u32(map->data + tag_hdr_off + 0x14);
	map->model_index_data_offset = read_u32(map->data + tag_hdr_off + 0x1C);
	map->model_data_size = read_u32(map->data + tag_hdr_off + 0x20);
	map->tag_base_addr = (map->version == MCC_FORGE_CACHE_VERSION)
		? ((inst_addr >= 0x28u) ? (inst_addr - 0x28u) : 0x50000000UL)
		: 0x40440000UL;
	if (inst_addr < map->tag_base_addr ||
		map->tag_count <= 0 || map->tag_count > 65535 ||
		(inst_addr - map->tag_base_addr) + (uint32_t)map->tag_count * TAG_INSTANCE_SIZE > map->tag_data_size)
	{
		free(map->data);
		map->data = NULL;
		return 0;
	}
	map->instances_offset = inst_addr - map->tag_base_addr;
	return 1;
}

static int forge_source_map_open(char const *path, struct forge_source_map *map)
{
	FILE *f;
	long sz;
	uint32_t tag_hdr_off;
	uint32_t inst_addr;
	uint8_t hdr_peek[0x800];

	memset(map, 0, sizeof(*map));
	if (!path || !path[0])
		return 0;
	snprintf(map->path, sizeof(map->path), "%s", path);
	forge_extract_basename(path, map->filename, sizeof(map->filename));

	f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0x800)
	{
		fclose(f);
		return 0;
	}
	fseek(f, 0, SEEK_SET);
	if (fread(hdr_peek, 1, 0x800, f) != 0x800)
	{
		fclose(f);
		return 0;
	}
	if (read_u32(hdr_peek) != CACHE_HEADER_SIGNATURE ||
		read_u32(hdr_peek + 0x7FC) != CACHE_FOOTER_SIGNATURE)
	{
		fclose(f);
		return 0;
	}
	map->version = read_s32(hdr_peek + 0x04);
	if (map->version != CACHE_VERSION_XBOX &&
		map->version != CACHE_VERSION_PC &&
		map->version != CACHE_VERSION_CE &&
		map->version != MCC_FORGE_CACHE_VERSION)
	{
		fclose(f);
		return 0;
	}
	map->tag_data_offset = read_u32(hdr_peek + 0x10);
	map->tag_data_size = read_u32(hdr_peek + 0x14);
	memcpy(map->map_name, hdr_peek + 0x20, 32);
	map->map_name[31] = 0;
	map->scenario_type = read_s16(hdr_peek + 0x60);

	/* Transparently handle zlib-compressed Xbox v5 maps (or compressed CE v609 base maps in OpenForge/maps/) */
	if ((map->version == CACHE_VERSION_XBOX || map->version == CACHE_VERSION_CE) &&
		(uint64_t)map->tag_data_offset + (uint64_t)map->tag_data_size > (uint64_t)sz)
	{
		uint32_t decomp_len = read_u32(hdr_peek + 0x08);
		char cache_cand[512];
		FILE *cf = NULL;

		if ((uint64_t)map->tag_data_offset + (uint64_t)map->tag_data_size > 0x7FFFFFFFu)
		{
			fclose(f);
			return 0;
		}
		if (decomp_len < map->tag_data_offset + map->tag_data_size)
			decomp_len = map->tag_data_offset + map->tag_data_size;
		if (decomp_len < 0x800u || decomp_len > 512u * 1024u * 1024u)
		{
			fclose(f);
			return 0;
		}

		if (map->version == CACHE_VERSION_XBOX)
		{
			int slot;
			for (slot = 0; slot <= 6; slot++)
			{
				char z_xbox[64];
				if (slot < 6)
				{
					snprintf(z_xbox, sizeof(z_xbox), "z:\\cache00%d.map", slot);
					platform_translate_path(z_xbox, cache_cand, sizeof(cache_cand));
				}
				else
				{
					snprintf(z_xbox, sizeof(z_xbox), "z:\\cache_donor.map");
					platform_translate_path(z_xbox, cache_cand, sizeof(cache_cand));
				}
				cf = fopen(cache_cand, "rb");
				if (cf)
				{
					uint8_t zhdr[0x800];
					long csz = 0;
					if (fseek(cf, 0, SEEK_END) == 0 &&
						(csz = ftell(cf)) >= (long)(map->tag_data_offset + map->tag_data_size) &&
						fseek(cf, 0, SEEK_SET) == 0 &&
						fread(zhdr, 1, sizeof(zhdr), cf) == sizeof(zhdr) &&
						read_u32(zhdr) == CACHE_HEADER_SIGNATURE &&
						read_s32(zhdr + 0x04) == CACHE_VERSION_XBOX &&
						read_u32(zhdr + 0x10) == map->tag_data_offset &&
						read_u32(zhdr + 0x14) == map->tag_data_size &&
						_strnicmp((char const *)(zhdr + 0x20), map->map_name, 31) == 0)
					{
						map->file_size = (uint32_t)csz;
						map->data = (uint8_t *)malloc(map->file_size);
						if (map->data)
						{
							fseek(cf, 0, SEEK_SET);
							if (fread(map->data, 1, map->file_size, cf) == map->file_size)
							{
								fclose(cf);
								fclose(f);
								goto parse_tag_header;
							}
							free(map->data);
							map->data = NULL;
						}
					}
					fclose(cf);
				}
			}
		}

		{
			uint32_t comp_len = (uint32_t)sz - 0x800u;
			uint8_t *comp_buf = (uint8_t *)malloc(comp_len);
			uLongf dst_len = (uLongf)(decomp_len - 0x800u);
			if (!comp_buf)
			{
				fclose(f);
				return 0;
			}
			fseek(f, 0x800, SEEK_SET);
			if (fread(comp_buf, 1, comp_len, f) != comp_len)
			{
				free(comp_buf);
				fclose(f);
				return 0;
			}
			fclose(f);
			f = NULL;

			map->file_size = decomp_len;
			map->data = (uint8_t *)malloc(decomp_len);
			if (!map->data)
			{
				free(comp_buf);
				return 0;
			}
			memcpy(map->data, hdr_peek, 0x800u);
			{
				size_t got_len = 0;
				if (!of_zlib_decompress_bounded(comp_buf, comp_len, map->data + 0x800u, (size_t)dst_len, &got_len, (size_t)dst_len, OF_IO_MAX_RATIO_DEFAULT) ||
					0x800u + (uint32_t)got_len < map->tag_data_offset + map->tag_data_size)
				{
					free(comp_buf);
					free(map->data);
					map->data = NULL;
					return 0;
				}
				free(comp_buf);
				map->file_size = 0x800u + (uint32_t)got_len;
			}
		}
	}
	else
	{
		map->file_size = (uint32_t)sz;
		map->data = (uint8_t *)malloc(map->file_size);
		if (!map->data)
		{
			fclose(f);
			return 0;
		}
		fseek(f, 0, SEEK_SET);
		if (fread(map->data, 1, map->file_size, f) != map->file_size)
		{
			free(map->data);
			map->data = NULL;
			fclose(f);
			return 0;
		}
		fclose(f);
	}

parse_tag_header:
	{
		uint32_t min_tag_hdr = (map->version == CACHE_VERSION_XBOX) ? 0x24u : 0x28u;
		if (map->tag_data_offset < 0x800 ||
			map->tag_data_size < min_tag_hdr ||
			(uint64_t)map->tag_data_offset + (uint64_t)map->tag_data_size > (uint64_t)map->file_size)
		{
			free(map->data);
			map->data = NULL;
			return 0;
		}
	}
	tag_hdr_off = map->tag_data_offset;
	if (map->version == CACHE_VERSION_XBOX)
	{
		if (read_u32(map->data + tag_hdr_off + 0x20) != TAG_INDEX_SIGNATURE)
		{
			free(map->data);
			map->data = NULL;
			return 0;
		}
	}
	else if (read_u32(map->data + tag_hdr_off + 0x24) != TAG_INDEX_SIGNATURE)
	{
		free(map->data);
		map->data = NULL;
		return 0;
	}
	inst_addr = read_u32(map->data + tag_hdr_off + 0x00);
	map->scenario_tag_index = read_s32(map->data + tag_hdr_off + 0x04) & 0xFFFF;
	map->tag_count = read_s32(map->data + tag_hdr_off + 0x0C);
	map->model_vertex_data_offset = read_u32(map->data + tag_hdr_off + 0x14);
	map->model_index_data_offset = read_u32(map->data + tag_hdr_off + 0x1C);
	map->model_data_size = read_u32(map->data + tag_hdr_off + 0x20);
	map->tag_base_addr = (map->version == CACHE_VERSION_XBOX)
		? ((inst_addr >= 0x24u) ? (inst_addr - 0x24u) : XBOX_TAG_BASE_ADDR)
		: ((map->version == MCC_FORGE_CACHE_VERSION)
			? ((inst_addr >= 0x28u) ? (inst_addr - 0x28u) : 0x50000000UL)
			: 0x40440000UL);

	if (inst_addr < map->tag_base_addr ||
		map->tag_count <= 0 ||
		map->tag_count > 65535 ||
		(inst_addr - map->tag_base_addr) + (uint32_t)map->tag_count * TAG_INSTANCE_SIZE > map->tag_data_size)
	{
		free(map->data);
		map->data = NULL;
		return 0;
	}
	map->instances_offset = inst_addr - map->tag_base_addr;
	return 1;
}

static void forge_source_map_close(struct forge_source_map *map)
{
	if (map->data)
		free(map->data);
	memset(map, 0, sizeof(*map));
}

static uint8_t const *src_tag_instance(struct forge_source_map const *map, int32_t idx)
{
	if (idx < 0 || idx >= map->tag_count)
		return NULL;
	return map->data + map->tag_data_offset + map->instances_offset + (uint32_t)idx * TAG_INSTANCE_SIZE;
}

static char const *src_tag_name(struct forge_source_map const *map, int32_t idx)
{
	uint8_t const *inst = src_tag_instance(map, idx);
	uint32_t name_addr;
	uint32_t off;
	if (!inst)
		return NULL;
	name_addr = read_u32(inst + 0x10);
	if (name_addr < map->tag_base_addr)
		return NULL;
	off = name_addr - map->tag_base_addr;
	if (off >= map->tag_data_size)
		return NULL;
	if (!memchr(map->data + map->tag_data_offset + off, 0, map->tag_data_size - off))
		return NULL;
	return (char const *)(map->data + map->tag_data_offset + off);
}

static int32_t src_map_find_tag(struct forge_source_map const *map, uint32_t group_tag, char const *name)
{
	int32_t i;
	if (!map || !map->data || !name)
		return -1;
	for (i = 0; i < map->tag_count; i++)
	{
		uint8_t const *inst = src_tag_instance(map, i);
		char const *tname = src_tag_name(map, i);
		if (inst && tname &&
			forge_groups_compatible(read_u32(inst + 0x00), group_tag) &&
			_stricmp(tname, name) == 0)
		{
			return i;
		}
	}
	return -1;
}

/* ---------- 2D Blueprint Floorplan & Scenario Exporter ("Save Copy As...") */

int forge_load_map_blueprint(
	char const *map_path,
	struct forge_map_blueprint_data *out_blueprint)
{
	struct forge_source_map sm;
	uint8_t const *scnr_inst;
	uint32_t scnr_addr, scnr_off;
	int32_t bsp_count;
	uint32_t bsp_addr, ref_off, foff, bsp_sz, bsp_base, bsp_ptr, bsp_root_off;
	int32_t cbsp_count, edge_count, vert_count, e;
	uint32_t cbsp_addr, cbsp_off, edge_addr, vert_addr, edge_off, vert_off;

	if (!map_path || !out_blueprint)
		return 0;
	memset(out_blueprint, 0, sizeof(*out_blueprint));

	if (!forge_source_map_open(map_path, &sm))
		return 0;

	snprintf(out_blueprint->map_name, sizeof(out_blueprint->map_name), "%s", sm.map_name);
	out_blueprint->scenario_type = sm.scenario_type;

	scnr_inst = src_tag_instance(&sm, sm.scenario_tag_index);
	if (!scnr_inst)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	scnr_addr = read_u32(scnr_inst + 0x14);
	if (scnr_addr < sm.tag_base_addr)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	scnr_off = scnr_addr - sm.tag_base_addr;
	if (scnr_off + sizeof(struct scenario) > sm.tag_data_size)
	{
		forge_source_map_close(&sm);
		return 0;
	}

	/* Extract existing player spawns (offsetof(struct scenario, players), 52 bytes each) */
	{
		uint32_t pl_field = (uint32_t)offsetof(struct scenario, players);
		int32_t sp_count = read_s32(sm.data + sm.tag_data_offset + scnr_off + pl_field + 0);
		uint32_t sp_addr = read_u32(sm.data + sm.tag_data_offset + scnr_off + pl_field + 4);
		if (sp_count > 0 && sp_addr >= sm.tag_base_addr)
		{
			uint32_t sp_off = sp_addr - sm.tag_base_addr;
			int32_t i;
			for (i = 0; i < sp_count && out_blueprint->initial_state.player_spawn_count < FORGE_MAX_PLAYER_SPAWNS; i++)
			{
				uint32_t eo = sp_off + (uint32_t)i * 52u;
				struct forge_player_spawn_entry *dst;
				if (eo + 52u > sm.tag_data_size)
					break;
				dst = &out_blueprint->initial_state.player_spawns[out_blueprint->initial_state.player_spawn_count++];
				dst->x = read_f32(sm.data + sm.tag_data_offset + eo + 0x00u);
				dst->y = read_f32(sm.data + sm.tag_data_offset + eo + 0x04u);
				dst->z = read_f32(sm.data + sm.tag_data_offset + eo + 0x08u);
				dst->yaw = read_f32(sm.data + sm.tag_data_offset + eo + 0x0Cu);
				dst->team_index = read_s16(sm.data + sm.tag_data_offset + eo + 0x10u);
				dst->bsp_index = read_s16(sm.data + sm.tag_data_offset + eo + 0x12u);
				dst->type0 = read_s16(sm.data + sm.tag_data_offset + eo + 0x14u);
			}
		}
	}

	/* Extract existing netgame flags (offsetof(struct scenario, netgame_flags), 148 bytes each) */
	{
		uint32_t nf_field = (uint32_t)offsetof(struct scenario, netgame_flags);
		int32_t nf_count = read_s32(sm.data + sm.tag_data_offset + scnr_off + nf_field + 0);
		uint32_t nf_addr = read_u32(sm.data + sm.tag_data_offset + scnr_off + nf_field + 4);
		if (nf_count > 0 && nf_addr >= sm.tag_base_addr)
		{
			uint32_t nf_off = nf_addr - sm.tag_base_addr;
			int32_t i;
			for (i = 0; i < nf_count && out_blueprint->initial_state.netgame_flag_count < FORGE_MAX_NETGAME_FLAGS; i++)
			{
				uint32_t eo = nf_off + (uint32_t)i * 148u;
				struct forge_netgame_flag_entry *dst;
				if (eo + 148u > sm.tag_data_size)
					break;
				dst = &out_blueprint->initial_state.netgame_flags[out_blueprint->initial_state.netgame_flag_count++];
				dst->x = read_f32(sm.data + sm.tag_data_offset + eo + 0x00u);
				dst->y = read_f32(sm.data + sm.tag_data_offset + eo + 0x04u);
				dst->z = read_f32(sm.data + sm.tag_data_offset + eo + 0x08u);
				dst->yaw = read_f32(sm.data + sm.tag_data_offset + eo + 0x0Cu);
				dst->type = read_s16(sm.data + sm.tag_data_offset + eo + 0x10u);
				dst->usage_id = read_s16(sm.data + sm.tag_data_offset + eo + 0x12u);
			}
		}
	}

	/* Extract collision BSP wireframe edges */
	bsp_count = read_s32(sm.data + sm.tag_data_offset + scnr_off + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0);
	bsp_addr = read_u32(sm.data + sm.tag_data_offset + scnr_off + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4);
	if (bsp_count > 0 && bsp_addr >= sm.tag_base_addr &&
		(uint64_t)(bsp_addr - sm.tag_base_addr) + 0x10u <= (uint64_t)sm.tag_data_size)
	{
		ref_off = bsp_addr - sm.tag_base_addr;
		foff = read_u32(sm.data + sm.tag_data_offset + ref_off + 0x00u);
		bsp_sz = read_u32(sm.data + sm.tag_data_offset + ref_off + 0x04u);
		bsp_base = read_u32(sm.data + sm.tag_data_offset + ref_off + 0x08u);
		if (bsp_sz >= 0x100u && (uint64_t)foff + bsp_sz <= sm.file_size)
		{
			bsp_ptr = read_u32(sm.data + foff);
			if (bsp_ptr >= bsp_base)
			{
				bsp_root_off = foff + (bsp_ptr - bsp_base);
				if ((uint64_t)bsp_root_off + sizeof(struct structure_bsp) <= sm.file_size)
				{
					uint32_t wb_off = bsp_root_off + (uint32_t)offsetof(struct structure_bsp, world_bounds);
					uint32_t cb_field = bsp_root_off + (uint32_t)offsetof(struct structure_bsp, collision_bsp);
					out_blueprint->min_x = read_f32(sm.data + wb_off + 0x00u);
					out_blueprint->max_x = read_f32(sm.data + wb_off + 0x04u);
					out_blueprint->min_y = read_f32(sm.data + wb_off + 0x08u);
					out_blueprint->max_y = read_f32(sm.data + wb_off + 0x0Cu);
					out_blueprint->min_z = read_f32(sm.data + wb_off + 0x10u);
					out_blueprint->max_z = read_f32(sm.data + wb_off + 0x14u);

					cbsp_count = read_s32(sm.data + cb_field + 0);
					cbsp_addr = read_u32(sm.data + cb_field + 4);
					if (cbsp_count > 0 && cbsp_addr >= bsp_base)
					{
						cbsp_off = foff + (cbsp_addr - bsp_base);
						if ((uint64_t)cbsp_off + sizeof(struct collision_bsp) <= sm.file_size)
						{
							edge_count = read_s32(sm.data + cbsp_off + (uint32_t)offsetof(struct collision_bsp, edges) + 0);
							edge_addr = read_u32(sm.data + cbsp_off + (uint32_t)offsetof(struct collision_bsp, edges) + 4);
							vert_count = read_s32(sm.data + cbsp_off + (uint32_t)offsetof(struct collision_bsp, vertices) + 0);
							vert_addr = read_u32(sm.data + cbsp_off + (uint32_t)offsetof(struct collision_bsp, vertices) + 4);
							if (edge_count > 0 && vert_count > 0 && edge_addr >= bsp_base && vert_addr >= bsp_base)
							{
								edge_off = foff + (edge_addr - bsp_base);
								vert_off = foff + (vert_addr - bsp_base);
								if ((uint64_t)edge_off + (uint64_t)edge_count * 24u <= sm.file_size &&
									(uint64_t)vert_off + (uint64_t)vert_count * 16u <= sm.file_size)
								{
									out_blueprint->edges = (struct forge_bsp_edge_2d *)malloc(
										(size_t)edge_count * sizeof(struct forge_bsp_edge_2d));
									if (out_blueprint->edges)
									{
										for (e = 0; e < edge_count; e++)
										{
											uint32_t eo = edge_off + (uint32_t)e * 24u;
											int32_t v0 = read_s32(sm.data + eo + 0x00u);
											int32_t v1 = read_s32(sm.data + eo + 0x04u);
											if (v0 >= 0 && v0 < vert_count && v1 >= 0 && v1 < vert_count)
											{
												uint32_t vo0 = vert_off + (uint32_t)v0 * 16u;
												uint32_t vo1 = vert_off + (uint32_t)v1 * 16u;
												struct forge_bsp_edge_2d *ed =
													&out_blueprint->edges[out_blueprint->edge_count++];
												ed->x0 = read_f32(sm.data + vo0 + 0x00u);
												ed->y0 = read_f32(sm.data + vo0 + 0x04u);
												ed->z0 = read_f32(sm.data + vo0 + 0x08u);
												ed->x1 = read_f32(sm.data + vo1 + 0x00u);
												ed->y1 = read_f32(sm.data + vo1 + 0x04u);
												ed->z1 = read_f32(sm.data + vo1 + 0x08u);
											}
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}

	forge_source_map_close(&sm);
	return 1;
}

void forge_free_map_blueprint(struct forge_map_blueprint_data *blueprint)
{
	if (!blueprint)
		return;
	if (blueprint->edges)
		free(blueprint->edges);
	memset(blueprint, 0, sizeof(*blueprint));
}

static uint8_t *build_blueprint_bmp_buffer(
	char const *custom_bmp_hint_path,
	struct forge_map_blueprint_data const *bp,
	struct forge_scenario_edit_state const *edits,
	uint32_t *out_bmp_size)
{
	enum { W = 140, H = 114, IMG_BYTES = 54 + 140 * 114 * 3 };
	uint8_t *img;
	uint8_t *px;
	int x, y, i;
	float span_x = 1.0f, span_y = 1.0f;

	if (out_bmp_size)
		*out_bmp_size = 0;

	/* Allow a user-supplied custom .bmp (if present) to be embedded into the .map */
	if (custom_bmp_hint_path && custom_bmp_hint_path[0])
	{
		FILE *f = fopen(custom_bmp_hint_path, "rb");
		if (f)
		{
			uint8_t hdr[14];
			size_t nr = fread(hdr, 1, sizeof(hdr), f);
			if (nr == sizeof(hdr) && hdr[0] == 'B' && hdr[1] == 'M')
			{
				uint32_t sig = read_u32(hdr + 6);
				uint32_t fsz = read_u32(hdr + 2);
				if (sig != 0x504D4246u && fsz >= 54u && fsz <= 4u * 1024u * 1024u)
				{
					uint8_t *custom_buf = (uint8_t *)malloc(fsz);
					if (custom_buf)
					{
						fseek(f, 0, SEEK_SET);
						if (fread(custom_buf, 1, fsz, f) == fsz)
						{
							fclose(f);
							if (out_bmp_size)
								*out_bmp_size = fsz;
							return custom_buf;
						}
						free(custom_buf);
					}
				}
			}
			fclose(f);
		}
	}

	img = (uint8_t *)calloc(1, IMG_BYTES);
	if (!img)
		return NULL;
	px = img + 54;
	img[0] = 'B';
	img[1] = 'M';
	write_u32(img + 2, IMG_BYTES);
	write_u32(img + 6, 0x504D4246u); /* 'FBMP' auto-generated blueprint marker in bfReserved1/2 */
	write_u32(img + 10, 54);
	write_u32(img + 14, 40);
	write_s32(img + 18, W);
	write_s32(img + 22, H);
	write_u16(img + 26, 1);
	write_u16(img + 28, 24);
	write_u32(img + 34, W * H * 3);

	for (y = 0; y < H; y++)
	{
		for (x = 0; x < W; x++)
		{
			uint8_t *p = px + (y * W + x) * 3;
			int grid = ((x % 14) == 0) || ((y % 14) == 0);
			p[0] = grid ? 62 : 34;
			p[1] = grid ? 42 : 22;
			p[2] = grid ? 20 : 10;
		}
	}

	if (bp && bp->edge_count > 0)
	{
		span_x = bp->max_x - bp->min_x;
		span_y = bp->max_y - bp->min_y;
		if (span_x < 0.001f) span_x = 1.0f;
		if (span_y < 0.001f) span_y = 1.0f;

		for (i = 0; i < bp->edge_count; i++)
		{
			int x0 = 6 + (int)(((bp->edges[i].x0 - bp->min_x) / span_x) * (W - 12));
			int y0 = 6 + (int)(((bp->edges[i].y0 - bp->min_y) / span_y) * (H - 12));
			int x1 = 6 + (int)(((bp->edges[i].x1 - bp->min_x) / span_x) * (W - 12));
			int y1 = 6 + (int)(((bp->edges[i].y1 - bp->min_y) / span_y) * (H - 12));
			int steps = abs(x1 - x0) > abs(y1 - y0) ? abs(x1 - x0) : abs(y1 - y0);
			int s;
			if (steps > 200) steps = 200;
			for (s = 0; s <= steps; s++)
			{
				int cx = steps ? (x0 + (x1 - x0) * s / steps) : x0;
				int cy = steps ? (y0 + (y1 - y0) * s / steps) : y0;
				if (cx >= 0 && cx < W && cy >= 0 && cy < H)
				{
					uint8_t *p = px + (cy * W + cx) * 3;
					p[0] = 215; p[1] = 175; p[2] = 95;
				}
			}
		}
	}

	if (bp && edits)
	{
		for (i = 0; i < edits->placed_object_count; i++)
		{
			int cx = 6 + (int)(((edits->placed_objects[i].x - bp->min_x) / span_x) * (W - 12));
			int cy = 6 + (int)(((edits->placed_objects[i].y - bp->min_y) / span_y) * (H - 12));
			int dx, dy;
			for (dy = -1; dy <= 1; dy++)
				for (dx = -1; dx <= 1; dx++)
					if (cx + dx >= 0 && cx + dx < W && cy + dy >= 0 && cy + dy < H)
					{
						uint8_t *p = px + ((cy + dy) * W + (cx + dx)) * 3;
						p[0] = 80; p[1] = 240; p[2] = 255;
					}
		}
	}

	if (out_bmp_size)
		*out_bmp_size = (uint32_t)IMG_BYTES;
	return img;
}

static int32_t src_map_find_tag_or_variant(
	struct forge_source_map const *map,
	uint32_t group_tag,
	char const *tag_path)
{
	int32_t idx;
	size_t i;

	if (!map || !tag_path || !tag_path[0])
		return -1;

	idx = src_map_find_tag(map, group_tag, tag_path);
	if (idx >= 0)
		return idx;

	if (group_tag == 'mach' && _stricmp(tag_path, "levels\\a30\\devices\\beam emitter\\beam emitter red") == 0)
	{
		idx = src_map_find_tag(map, 'mach', "levels\\a30\\devices\\beam emitter\\beam emitter");
		if (idx >= 0)
			return idx;
	}

	if (group_tag == 'vehi')
	{
		static struct { char const *a; char const *b; } const vehi_pairs[] = {
			{ "vehicles\\warthog\\warthog", "vehicles\\warthog\\mp_warthog" },
			{ "vehicles\\ghost\\ghost", "vehicles\\ghost\\ghost_mp" },
			{ "vehicles\\scorpion\\scorpion", "vehicles\\scorpion\\scorpion_mp" },
			{ "vehicles\\banshee\\banshee", "vehicles\\banshee\\banshee_mp" },
			{ "vehicles\\c gun turret\\c gun turret", "vehicles\\c gun turret\\c gun turret_mp" },
			{ "vehicles\\c_gun_turret\\c_gun_turret", "vehicles\\c gun turret\\c gun turret_mp" },
			{ "vehicles\\c_gun_turret\\c_gun_turret", "vehicles\\c_gun_turret\\c_gun_turret_mp" }
		};
		for (i = 0; i < sizeof(vehi_pairs) / sizeof(vehi_pairs[0]); i++)
		{
			if (_stricmp(tag_path, vehi_pairs[i].a) == 0)
			{
				idx = src_map_find_tag(map, 'vehi', vehi_pairs[i].b);
				if (idx >= 0) return idx;
			}
			else if (_stricmp(tag_path, vehi_pairs[i].b) == 0)
			{
				idx = src_map_find_tag(map, 'vehi', vehi_pairs[i].a);
				if (idx >= 0) return idx;
			}
		}
	}
	return -1;
}

static uint32_t inplace_append_scenario_element(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t block_field_off,
	uint32_t elem_size)
{
	int32_t count;
	uint32_t addr;
	uint32_t new_foff;
	uint32_t old_foff = 0;

	if (!out || !out->data || scnr_foff + block_field_off + 12u > out->size)
		return 0;

	count = read_s32(out->data + scnr_foff + block_field_off + 0u);
	addr = read_u32(out->data + scnr_foff + block_field_off + 4u);
	if (count < 0 || count > 8192)
		count = 0;
	if (count > 0 && addr >= CE_TAG_BASE_ADDR)
	{
		old_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
		if ((uint64_t)old_foff + (uint64_t)count * elem_size > out->size)
			count = 0;
	}
	else
	{
		count = 0;
	}

	new_foff = buf_alloc(out, (uint32_t)(count + 1) * elem_size, 4);
	if (!new_foff || !out->data)
		return 0;

	if (count > 0 && old_foff > 0)
	{
		memcpy(out->data + new_foff, out->data + old_foff, (size_t)count * elem_size);
	}

	write_s32(out->data + scnr_foff + block_field_off + 0u, count + 1);
	write_u32(out->data + scnr_foff + block_field_off + 4u, CE_TAG_BASE_ADDR + (new_foff - tag_data_offset));
	write_u32(out->data + scnr_foff + block_field_off + 8u, 0);
	return new_foff + (uint32_t)count * elem_size;
}

static int16_t inplace_ensure_scenario_palette_entry(
	struct forge_byte_buf *out,
	struct forge_source_map const *base_map,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_field_off,
	uint32_t elem_size,
	int32_t tag_idx)
{
	uint8_t const *inst;
	uint32_t inst_foff;
	uint32_t target_group, target_name_addr, target_handle;
	int32_t count, i, cur_tag_count;
	uint32_t addr;
	uint32_t new_eo;

	(void)base_map;
	if (!out || !out->data || tag_idx < 0 || scnr_foff + pal_field_off + 12u > out->size)
		return -1;
	cur_tag_count = read_s32(out->data + tag_data_offset + 0x0Cu);
	inst_foff = tag_data_offset + 0x28u + (uint32_t)tag_idx * 32u;
	if (tag_idx >= cur_tag_count || inst_foff + 32u > out->size)
		return -1;
	inst = out->data + inst_foff;

	target_group = read_u32(inst + 0x00u);
	target_handle = read_u32(inst + 0x0Cu);
	target_name_addr = read_u32(inst + 0x10u);

	count = read_s32(out->data + scnr_foff + pal_field_off + 0u);
	addr = read_u32(out->data + scnr_foff + pal_field_off + 4u);
	if (count > 0 && addr >= CE_TAG_BASE_ADDR)
	{
		uint32_t arr_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
		for (i = 0; i < count; i++)
		{
			uint32_t eo = arr_foff + (uint32_t)i * elem_size;
			if (eo + 16u <= out->size && read_u32(out->data + eo + 12u) == target_handle)
				return (int16_t)i;
		}
	}
	else
	{
		count = 0;
	}

	new_eo = inplace_append_scenario_element(out, tag_data_offset, scnr_foff, pal_field_off, elem_size);
	if (!new_eo || !out->data)
		return -1;

	write_u32(out->data + new_eo + 0u, target_group);
	write_u32(out->data + new_eo + 4u, target_name_addr);
	write_s32(out->data + new_eo + 8u, 0);
	write_u32(out->data + new_eo + 12u, target_handle);
	return (int16_t)count;
}

struct forge_pending_ocetags_gpart
{
	uint32_t tag_idx;
	uint32_t geom_idx;
	uint32_t part_idx;
	uint32_t vtx_count;
	uint32_t idx_count;
	uint32_t extra_vtx_rel_off;
	uint32_t extra_idx_rel_off;
};

struct forge_pending_bake_obj
{
	uint32_t group_tag;
	char tag_path[256];
	char *ocetags_json;
	size_t ocetags_json_len;
	long vault_profile_idx;
	long vault_tag_idx;
	char xbox_map_path[512];
	int ocetags_gpart_count;
	int ocetags_gpart_cap;
	struct forge_pending_ocetags_gpart *ocetags_gparts;
	int32_t baked_tag_idx;
};

static struct forge_pending_ocetags_gpart *cb_pobj_push_gpart(struct forge_pending_bake_obj *pobj)
{
	if (!pobj)
		return NULL;
	if (pobj->ocetags_gpart_count >= pobj->ocetags_gpart_cap)
	{
		int new_cap = (pobj->ocetags_gpart_cap > 0) ? (pobj->ocetags_gpart_cap * 2) : 64;
		struct forge_pending_ocetags_gpart *grown = (struct forge_pending_ocetags_gpart *)realloc(
			pobj->ocetags_gparts, (size_t)new_cap * sizeof(struct forge_pending_ocetags_gpart));
		if (!grown)
			return NULL;
		pobj->ocetags_gparts = grown;
		pobj->ocetags_gpart_cap = new_cap;
	}
	return &pobj->ocetags_gparts[pobj->ocetags_gpart_count++];
}

static void cb_pobj_free(struct forge_pending_bake_obj *pobj)
{
	if (!pobj)
		return;
	free(pobj->ocetags_json);
	pobj->ocetags_json = NULL;
	free(pobj->ocetags_gparts);
	pobj->ocetags_gparts = NULL;
	pobj->ocetags_gpart_count = 0;
	pobj->ocetags_gpart_cap = 0;
}

struct cb_deferred_media_patch
{
	uint32_t field_foff;
	uint32_t media_rel_off;
};

struct cb_deferred_media_unique
{
	uint32_t size;
	uint32_t rel_off;
	uint8_t digest[32];
};

#define CB_MAX_MEDIA_PATCHES 16384

static struct forge_byte_buf s_cb_raw_media;
static struct cb_deferred_media_patch s_cb_media_patches[CB_MAX_MEDIA_PATCHES];
static int s_cb_media_patch_count = 0;
static struct cb_deferred_media_unique s_cb_media_uniques[CB_MAX_MEDIA_PATCHES];
static int s_cb_media_unique_count = 0;

static void cb_cleanup_deferred_media(void)
{
	buf_free(&s_cb_raw_media);
	s_cb_media_patch_count = 0;
	s_cb_media_unique_count = 0;
}

static void cb_reset_deferred_media(void)
{
	cb_cleanup_deferred_media();
	buf_init(&s_cb_raw_media, 65536u);
}

static void cb_alloc_deferred_media(uint8_t const *bytes, uint32_t size, uint32_t align, uint32_t field_foff)
{
	struct sha256 sha;
	uint32_t rel_off;
	uint8_t digest[32];
	uint32_t eff_align = align ? align : 1u;
	int i;
	if (!bytes || size == 0 || s_cb_media_patch_count >= CB_MAX_MEDIA_PATCHES)
		return;
	sha256_begin(&sha);
	sha256_add(&sha, bytes, (int)size);
	sha256_end(&sha, digest);
	for (i = 0; i < s_cb_media_unique_count; i++)
	{
		if (s_cb_media_uniques[i].size == size &&
			(s_cb_media_uniques[i].rel_off % eff_align) == 0 &&
			memcmp(s_cb_media_uniques[i].digest, digest, 32u) == 0)
		{
			s_cb_media_patches[s_cb_media_patch_count].field_foff = field_foff;
			s_cb_media_patches[s_cb_media_patch_count].media_rel_off = s_cb_media_uniques[i].rel_off;
			s_cb_media_patch_count++;
			return;
		}
	}
	{
		uint32_t old_raw_sz = s_cb_raw_media.size;
		rel_off = buf_alloc(&s_cb_raw_media, size, align);
		if (!s_cb_raw_media.data || (uint64_t)s_cb_raw_media.size < (uint64_t)old_raw_sz + (uint64_t)size)
			return;
	}
	memcpy(s_cb_raw_media.data + rel_off, bytes, size);
	if (s_cb_media_unique_count < CB_MAX_MEDIA_PATCHES)
	{
		s_cb_media_uniques[s_cb_media_unique_count].size = size;
		s_cb_media_uniques[s_cb_media_unique_count].rel_off = rel_off;
		memcpy(s_cb_media_uniques[s_cb_media_unique_count].digest, digest, 32u);
		s_cb_media_unique_count++;
	}
	s_cb_media_patches[s_cb_media_patch_count].field_foff = field_foff;
	s_cb_media_patches[s_cb_media_patch_count].media_rel_off = rel_off;
	s_cb_media_patch_count++;
}

int openforge_cb_queue_raw_media(uint32_t field_foff, uint8_t const *bytes, uint32_t byte_count, uint32_t alignment)
{
	if (!bytes || byte_count == 0 || s_cb_media_patch_count >= CB_MAX_MEDIA_PATCHES)
		return 0;
	cb_alloc_deferred_media(bytes, byte_count, alignment ? alignment : 32u, field_foff);
	return 1;
}

static float cb_clamp_unit_float(float v)
{
	if (v != v) return 0.0f;
	if (v < -1.0f) return -1.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

static void cb_sanitize_vertex_68(uint8_t *v)
{
	float nx, ny, nz, bx, by, bz, tx, ty, tz;
	nx = cb_clamp_unit_float(read_f32(v + 0x0Cu));
	ny = cb_clamp_unit_float(read_f32(v + 0x10u));
	nz = cb_clamp_unit_float(read_f32(v + 0x14u));
	if (nx == 0.0f && ny == 0.0f && nz == 0.0f)
		nz = 1.0f;
	bx = cb_clamp_unit_float(read_f32(v + 0x18u));
	by = cb_clamp_unit_float(read_f32(v + 0x1Cu));
	bz = cb_clamp_unit_float(read_f32(v + 0x20u));
	tx = cb_clamp_unit_float(read_f32(v + 0x24u));
	ty = cb_clamp_unit_float(read_f32(v + 0x28u));
	tz = cb_clamp_unit_float(read_f32(v + 0x2Cu));
	write_f32(v + 0x0Cu, nx);
	write_f32(v + 0x10u, ny);
	write_f32(v + 0x14u, nz);
	write_f32(v + 0x18u, bx);
	write_f32(v + 0x1Cu, by);
	write_f32(v + 0x20u, bz);
	write_f32(v + 0x24u, tx);
	write_f32(v + 0x28u, ty);
	write_f32(v + 0x2Cu, tz);
	write_s16(v + 0x38u, 0);
	write_s16(v + 0x3Au, 0);
	write_f32(v + 0x3Cu, 1.0f);
	write_f32(v + 0x40u, 0.0f);
}

static void cb_sanitize_OpenForge_vertex_68(uint8_t *v, int32_t node_limit)
{
	float nx, ny, nz, bx, by, bz, tx, ty, tz;
	int16_t n0, n1;
	float w0, w1;

	if (node_limit <= 0)
		node_limit = 1;
	nx = cb_clamp_unit_float(read_f32(v + 0x0Cu));
	ny = cb_clamp_unit_float(read_f32(v + 0x10u));
	nz = cb_clamp_unit_float(read_f32(v + 0x14u));
	if (nx == 0.0f && ny == 0.0f && nz == 0.0f)
		nz = 1.0f;
	bx = cb_clamp_unit_float(read_f32(v + 0x18u));
	by = cb_clamp_unit_float(read_f32(v + 0x1Cu));
	bz = cb_clamp_unit_float(read_f32(v + 0x20u));
	tx = cb_clamp_unit_float(read_f32(v + 0x24u));
	ty = cb_clamp_unit_float(read_f32(v + 0x28u));
	tz = cb_clamp_unit_float(read_f32(v + 0x2Cu));
	write_f32(v + 0x0Cu, nx);
	write_f32(v + 0x10u, ny);
	write_f32(v + 0x14u, nz);
	write_f32(v + 0x18u, bx);
	write_f32(v + 0x1Cu, by);
	write_f32(v + 0x20u, bz);
	write_f32(v + 0x24u, tx);
	write_f32(v + 0x28u, ty);
	write_f32(v + 0x2Cu, tz);

	n0 = read_s16(v + 0x38u);
	n1 = read_s16(v + 0x3Au);
	w0 = read_f32(v + 0x3Cu);
	w1 = read_f32(v + 0x40u);
	if (n0 < 0 || n0 >= node_limit)
		n0 = 0;
	if (n1 < 0 || n1 >= node_limit)
	{
		n1 = n0;
		w0 = 1.0f;
		w1 = 0.0f;
	}
	if (w0 != w0 || w0 < 0.0f || w0 > 1.0f)
		w0 = 1.0f;
	if (w1 != w1 || w1 < 0.0f || w1 > 1.0f)
		w1 = 0.0f;
	write_s16(v + 0x38u, n0);
	write_s16(v + 0x3Au, n1);
	write_f32(v + 0x3Cu, w0);
	write_f32(v + 0x40u, w1);
}

static int32_t out_map_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path)
{
	int32_t count, i;
	if (!out || !out->data || !tag_path || !tag_path[0])
		return -1;
	count = read_s32(out->data + tag_data_offset + 0x0Cu);
	for (i = 0; i < count; i++)
	{
		uint32_t io = tag_data_offset + 0x28u + (uint32_t)i * 32u;
		uint32_t g, naddr;
		if (io + 32u > out->size)
			break;
		g = read_u32(out->data + io + 0x00u);
		if (group_tag != 0 && g != group_tag)
			continue;
		naddr = read_u32(out->data + io + 0x10u);
		if (naddr >= CE_TAG_BASE_ADDR && (uint64_t)tag_data_offset + (uint64_t)(naddr - CE_TAG_BASE_ADDR) < out->size)
		{
			uint32_t noff = tag_data_offset + (naddr - CE_TAG_BASE_ADDR);
			char const *nm = (char const *)(out->data + noff);
			if (memchr(nm, '\0', (size_t)(out->size - noff)) && _stricmp(nm, tag_path) == 0)
				return i;
		}
	}
	return -1;
}

static int16_t cb_ce_shader_type_for_group(uint32_t g)
{
	switch (g)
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

static int32_t out_map_alloc_tag_instance(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t g0,
	uint32_t g1,
	uint32_t g2,
	char const *tag_path,
	uint32_t def_foff,
	uint32_t in_res_map,
	uint32_t *out_handle,
	uint32_t *out_name_addr)
{
	int32_t idx, ti;
	uint32_t io, name_foff, handle, name_addr, min_data_off, new_end_off;
	uint16_t salt;
	size_t nlen;

	if (!out || !out->data || !tag_path)
		return -1;
	idx = read_s32(out->data + tag_data_offset + 0x0Cu);
	if (idx < 0 || idx >= 65535)
		return -1;
	new_end_off = 0x28u + (uint32_t)(idx + 1) * 32u;
	min_data_off = scnr_off;
	for (ti = 0; ti < idx; ti++)
	{
		uint32_t tio = tag_data_offset + 0x28u + (uint32_t)ti * 32u;
		uint32_t tg, ext, daddr, naddr;
		if (tio + 32u > out->size)
			break;
		tg = read_u32(out->data + tio + 0x00u);
		ext = read_u32(out->data + tio + 0x18u);
		daddr = read_u32(out->data + tio + 0x14u);
		if (!ext && tg != 'sbsp' && daddr >= CE_TAG_BASE_ADDR)
		{
			uint32_t doff = daddr - CE_TAG_BASE_ADDR;
			if (doff >= 0x28u + (uint32_t)idx * 32u && doff < min_data_off)
				min_data_off = doff;
		}
		naddr = read_u32(out->data + tio + 0x10u);
		if (naddr >= CE_TAG_BASE_ADDR && tag_data_offset + (naddr - CE_TAG_BASE_ADDR) < out->size)
		{
			uint32_t noff = naddr - CE_TAG_BASE_ADDR;
			if (noff < new_end_off)
			{
				char const *old_nm = (char const *)(out->data + tag_data_offset + noff);
				size_t old_len = strlen(old_nm);
				uint32_t moved = buf_alloc(out, (uint32_t)old_len + 1u, 1);
				if (!moved || !out->data)
					return -1;
				memcpy(out->data + moved, out->data + tag_data_offset + noff, old_len + 1u);
				write_u32(out->data + tio + 0x10u, CE_TAG_BASE_ADDR + (moved - tag_data_offset));
			}
		}
	}
	if (new_end_off > min_data_off)
		return -1;

	nlen = strlen(tag_path);
	name_foff = buf_alloc(out, (uint32_t)nlen + 1u, 1);
	if (!name_foff || !out->data)
		return -1;
	memcpy(out->data + name_foff, tag_path, nlen + 1u);

	io = tag_data_offset + 0x28u + (uint32_t)idx * 32u;
	salt = (uint16_t)((0xE174u + (uint32_t)idx) & 0xFFFFu);
	if (salt == 0u || salt == 0xFFFFu)
		salt = 0xE175u;
	handle = ((uint32_t)salt << 16) | ((uint32_t)idx & 0xFFFFu);
	name_addr = CE_TAG_BASE_ADDR + (name_foff - tag_data_offset);

	write_u32(out->data + io + 0x00u, g0);
	write_u32(out->data + io + 0x04u, g1);
	write_u32(out->data + io + 0x08u, g2);
	write_u32(out->data + io + 0x0Cu, handle);
	write_u32(out->data + io + 0x10u, name_addr);
	write_u32(out->data + io + 0x14u, def_foff ? (CE_TAG_BASE_ADDR + (def_foff - tag_data_offset)) : 0u);
	write_u32(out->data + io + 0x18u, in_res_map);
	write_u32(out->data + io + 0x1Cu, 0u);

	write_s32(out->data + tag_data_offset + 0x0Cu, idx + 1);
	if (out_handle) *out_handle = handle;
	if (out_name_addr) *out_name_addr = name_addr;
	return idx;
}

static void out_map_init_schema_null_refs(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	struct tag_schema_definition const *def,
	uint32_t elem_foff,
	int32_t elem_count)
{
	int32_t elem;
	struct tag_schema_field const *field;

	if (!out || !out->data || !def || !def->fields || elem_count <= 0)
		return;

	for (elem = 0; elem < elem_count; elem++)
	{
		uint32_t base_foff = elem_foff + (uint32_t)elem * (uint32_t)def->size;
		if (base_foff + (uint32_t)def->size > out->size)
			break;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_foff = base_foff + (uint32_t)field->offset + (uint32_t)k * fstride;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def)
						out_map_init_schema_null_refs(out, tag_data_offset, sub_def, f_foff, 1);
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_foff + 16u <= out->size &&
						read_u32(out->data + f_foff + 0u) == 0u &&
						read_u32(out->data + f_foff + 12u) == 0u)
					{
						write_u32(out->data + f_foff + 0u, 0xFFFFFFFFu);
						write_u32(out->data + f_foff + 4u, 0u);
						write_u32(out->data + f_foff + 8u, 0u);
						write_u32(out->data + f_foff + 12u, 0xFFFFFFFFu);
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_foff + 4u <= out->size && read_u32(out->data + f_foff) == 0u)
						write_u32(out->data + f_foff, 0xFFFFFFFFu);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					int32_t cnt = read_s32(out->data + f_foff + 0u);
					uint32_t addr = read_u32(out->data + f_foff + 4u);
					if (child_def && cnt > 0 && addr >= CE_TAG_BASE_ADDR)
					{
						uint32_t child_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
						if ((uint64_t)child_foff + (uint64_t)(uint32_t)cnt * (uint32_t)child_def->size <= out->size)
							out_map_init_schema_null_refs(out, tag_data_offset, child_def, child_foff, cnt);
					}
				}
			}
		}
	}
}

static void out_map_clone_schema_blocks(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	struct tag_schema_definition const *def,
	uint32_t elem_foff,
	int32_t elem_count)
{
	int32_t elem;
	struct tag_schema_field const *field;

	if (!out || !out->data || !def || !def->fields || elem_count <= 0)
		return;

	for (elem = 0; elem < elem_count; elem++)
	{
		uint32_t base_foff = elem_foff + (uint32_t)elem * (uint32_t)def->size;
		if (base_foff + (uint32_t)def->size > out->size)
			break;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_foff = base_foff + (uint32_t)field->offset + (uint32_t)k * fstride;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def)
						out_map_clone_schema_blocks(out, tag_data_offset, sub_def, f_foff, 1);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					int32_t cnt = read_s32(out->data + f_foff + 0u);
					uint32_t addr = read_u32(out->data + f_foff + 4u);
					write_u32(out->data + f_foff + 8u, 0u);

					if (cnt <= 0 || !child_def || child_def->size <= 0 || addr < CE_TAG_BASE_ADDR)
					{
						write_s32(out->data + f_foff + 0u, 0);
						write_u32(out->data + f_foff + 4u, 0u);
					}
					else
					{
						uint32_t child_src_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
						uint64_t total_bytes;
						if (field->maximum > 0 && !(field->flags & (1 << _tag_schema_tool_maximum_bit)) &&
							cnt > field->maximum)
						{
							cnt = field->maximum;
						}
						total_bytes = (uint64_t)(uint32_t)cnt * (uint64_t)(uint32_t)child_def->size;
						if ((uint64_t)child_src_foff + total_bytes > out->size)
						{
							write_s32(out->data + f_foff + 0u, 0);
							write_u32(out->data + f_foff + 4u, 0u);
						}
						else
						{
							uint32_t child_dst_foff = buf_alloc(out, (uint32_t)total_bytes, 4);
							if (child_dst_foff && out->data)
							{
								memcpy(out->data + child_dst_foff, out->data + child_src_foff, (size_t)total_bytes);
								write_s32(out->data + f_foff + 0u, cnt);
								write_u32(out->data + f_foff + 4u, CE_TAG_BASE_ADDR + (child_dst_foff - tag_data_offset));
								out_map_clone_schema_blocks(out, tag_data_offset, child_def, child_dst_foff, cnt);
							}
							else
							{
								write_s32(out->data + f_foff + 0u, 0);
								write_u32(out->data + f_foff + 4u, 0u);
							}
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					int32_t sz = read_s32(out->data + f_foff + 0u);
					uint32_t addr = read_u32(out->data + f_foff + 12u);
					write_u32(out->data + f_foff + 16u, 0u);

					if (sz <= 0 || addr < CE_TAG_BASE_ADDR)
					{
						memset(out->data + f_foff, 0, 20u);
					}
					else
					{
						uint32_t td_src_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
						if ((uint64_t)td_src_foff + (uint32_t)sz > out->size)
						{
							memset(out->data + f_foff, 0, 20u);
						}
						else
						{
							uint32_t td_dst_foff = buf_alloc(out, (uint32_t)sz, 4);
							if (td_dst_foff && out->data)
							{
								memcpy(out->data + td_dst_foff, out->data + td_src_foff, (size_t)sz);
								write_s32(out->data + f_foff + 0u, sz);
								write_u32(out->data + f_foff + 12u, CE_TAG_BASE_ADDR + (td_dst_foff - tag_data_offset));
							}
							else
							{
								memset(out->data + f_foff, 0, 20u);
							}
						}
					}
				}
			}
		}
	}
}

static int cb_ocetags_find_key_range(char const *buf, size_t start, size_t end, char const *key, size_t *out_val_pos)
{
	char pat[128];
	size_t pat_len, p;
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	pat_len = strlen(pat);
	if (end <= start || end - start < pat_len)
		return 0;
	for (p = start; p + pat_len <= end; p++)
	{
		if (memcmp(buf + p, pat, pat_len) == 0)
		{
			size_t q = p + pat_len;
			while (q < end && (buf[q] == ' ' || buf[q] == '\t' || buf[q] == '\r' || buf[q] == '\n'))
				q++;
			if (q < end && buf[q] == ':')
			{
				q++;
				while (q < end && (buf[q] == ' ' || buf[q] == '\t' || buf[q] == '\r' || buf[q] == '\n'))
					q++;
				if (out_val_pos)
					*out_val_pos = q;
				return 1;
			}
		}
	}
	return 0;
}

static int cb_ocetags_skip_value(char const *buf, size_t pos, size_t end, size_t *out_next)
{
	char open_c, close_c;
	int depth = 0, in_str = 0;
	size_t p = pos;
	while (p < end && (buf[p] == ' ' || buf[p] == '\t' || buf[p] == '\r' || buf[p] == '\n'))
		p++;
	if (p >= end)
		return 0;
	if (buf[p] == '"')
	{
		p++;
		while (p < end)
		{
			if (buf[p] == '\\' && p + 1 < end) p += 2;
			else if (buf[p] == '"') { p++; break; }
			else p++;
		}
		if (out_next) *out_next = p;
		return 1;
	}
	if (buf[p] == '{' || buf[p] == '[')
	{
		open_c = buf[p];
		close_c = (open_c == '{') ? '}' : ']';
		while (p < end)
		{
			char c = buf[p];
			if (in_str)
			{
				if (c == '\\' && p + 1 < end) { p += 2; continue; }
				if (c == '"') in_str = 0;
			}
			else
			{
				if (c == '"') in_str = 1;
				else if (c == open_c) depth++;
				else if (c == close_c)
				{
					depth--;
					if (depth == 0) { p++; break; }
				}
			}
			p++;
		}
		if (out_next) *out_next = p;
		return (depth == 0);
	}
	while (p < end && buf[p] != ',' && buf[p] != '}' && buf[p] != ']' &&
		   buf[p] != ' ' && buf[p] != '\t' && buf[p] != '\r' && buf[p] != '\n')
		p++;
	if (out_next) *out_next = p;
	return 1;
}

static int cb_ocetags_get_str(char const *buf, size_t start, size_t end, char const *key, char *out_str, size_t out_sz)
{
	size_t vpos = 0, o = 0;
	if (!out_str || out_sz == 0)
		return 0;
	out_str[0] = 0;
	if (!cb_ocetags_find_key_range(buf, start, end, key, &vpos))
		return 0;
	if (vpos >= end || buf[vpos] != '"')
		return 0;
	vpos++;
	while (vpos < end && buf[vpos] != '"' && o + 1 < out_sz)
	{
		if (buf[vpos] == '\\' && vpos + 1 < end)
		{
			vpos++;
			out_str[o++] = buf[vpos++];
		}
		else
		{
			out_str[o++] = buf[vpos++];
		}
	}
	out_str[o] = 0;
	return 1;
}

static int cb_ocetags_get_u32(char const *buf, size_t start, size_t end, char const *key, uint32_t *out_val)
{
	size_t vpos = 0;
	if (!cb_ocetags_find_key_range(buf, start, end, key, &vpos) || vpos >= end)
		return 0;
	if ((buf[vpos] < '0' || buf[vpos] > '9') && buf[vpos] != '-')
		return 0;
	if (out_val)
		*out_val = (uint32_t)strtoul(buf + vpos, NULL, 10);
	return 1;
}

static uint8_t *cb_ocetags_decode_base64_key(char const *buf, size_t start, size_t end, char const *key, size_t *out_len)
{
	size_t vpos = 0, b64_start, b64_len, cap, o = 0, p;
	uint8_t *out;
	uint32_t val = 0;
	int valb = -8;

	if (out_len) *out_len = 0;
	if (!cb_ocetags_find_key_range(buf, start, end, key, &vpos) || vpos >= end || buf[vpos] != '"')
		return NULL;
	vpos++;
	b64_start = vpos;
	while (vpos < end && buf[vpos] != '"')
	{
		if (buf[vpos] == '\\' && vpos + 1 < end) vpos += 2;
		else vpos++;
	}
	b64_len = vpos - b64_start;
	cap = (b64_len * 3u) / 4u + 16u;
	out = (uint8_t *)malloc(cap);
	if (!out)
		return NULL;
	for (p = b64_start; p < vpos; p++)
	{
		unsigned char c = (unsigned char)buf[p];
		int d = -1;
		if (c >= 'A' && c <= 'Z') d = c - 'A';
		else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
		else if (c >= '0' && c <= '9') d = c - '0' + 52;
		else if (c == '+') d = 62;
		else if (c == '/') d = 63;
		else if (c == '=') break;
		else continue;
		val = (val << 6) | (uint32_t)d;
		valb += 6;
		if (valb >= 0)
		{
			if (o < cap)
				out[o++] = (uint8_t)((val >> valb) & 0xFFu);
			valb -= 8;
		}
	}
	if (out_len) *out_len = o;
	return out;
}

static uint32_t cb_ocetags_group_str_to_fourcc(char const *grp)
{
	static struct { char const *name; uint32_t fourcc; } const s_map[] = {
		{ "actor", 'actr' },
		{ "actor_variant", 'actv' },
		{ "antenna", 'ant!' },
		{ "model_animations", 'antr' },
		{ "biped", 'bipd' },
		{ "bitmap", 'bitm' },
		{ "continuous_damage_effect", 'cdmg' },
		{ "model_collision_geometry", 'coll' },
		{ "color_table", 'colo' },
		{ "contrail", 'cont' },
		{ "device_control", 'ctrl' },
		{ "decal", 'deca' },
		{ "ui_widget_definition", 'DeLa' },
		{ "input_device_defaults", 'devc' },
		{ "device", 'devi' },
		{ "detail_object_collection", 'dobc' },
		{ "effect", 'effe' },
		{ "equipment", 'eqip' },
		{ "flag", 'flag' },
		{ "fog", 'fog ' },
		{ "font", 'font' },
		{ "material_effects", 'foot' },
		{ "garbage", 'garb' },
		{ "glow", 'glw!' },
		{ "grenade_hud_interface", 'grhi' },
		{ "hud_message_text", 'hmt ' },
		{ "hud_number", 'hud#' },
		{ "hud_globals", 'hudg' },
		{ "item", 'item' },
		{ "item_collection", 'itmc' },
		{ "damage_effect", 'jpt!' },
		{ "lens_flare", 'lens' },
		{ "lightning", 'elec' },
		{ "device_light_fixture", 'lifi' },
		{ "light", 'ligh' },
		{ "sound_looping", 'lsnd' },
		{ "device_machine", 'mach' },
		{ "globals", 'matg' },
		{ "meter", 'metr' },
		{ "light_volume", 'mgs2' },
		{ "gbxmodel", 'mod2' },
		{ "model", 'mode' },
		{ "multiplayer_scenario_description", 'mply' },
		{ "preferences_network_game", 'ngpr' },
		{ "object", 'obje' },
		{ "particle", 'part' },
		{ "particle_system", 'pctl' },
		{ "physics", 'phys' },
		{ "placeholder", 'plac' },
		{ "point_physics", 'pphy' },
		{ "projectile", 'proj' },
		{ "weather_particle_system", 'rain' },
		{ "scenario_structure_bsp", 'sbsp' },
		{ "scenery", 'scen' },
		{ "shader_transparent_chicago_extended", 'scex' },
		{ "shader_transparent_chicago", 'schi' },
		{ "scenario", 'scnr' },
		{ "shader_environment", 'senv' },
		{ "shader_transparent_glass", 'sgla' },
		{ "shader", 'shdr' },
		{ "sky", 'sky ' },
		{ "shader_transparent_meter", 'smet' },
		{ "sound", 'snd!' },
		{ "sound_environment", 'snde' },
		{ "shader_model", 'soso' },
		{ "shader_transparent_generic", 'sotr' },
		{ "ui_widget_collection", 'Soul' },
		{ "shader_transparent_plasma", 'spla' },
		{ "sound_scenery", 'ssce' },
		{ "string_list", 'str#' },
		{ "shader_transparent_water", 'swat' },
		{ "tag_collection", 'tagc' },
		{ "camera_track", 'trak' },
		{ "dialogue", 'udlg' },
		{ "unit_hud_interface", 'unhi' },
		{ "unit", 'unit' },
		{ "unicode_string_list", 'ustr' },
		{ "virtual_keyboard", 'vcky' },
		{ "vehicle", 'vehi' },
		{ "weapon", 'weap' },
		{ "wind", 'wind' },
		{ "weapon_hud_interface", 'wphi' }
	};
	size_t i;

	if (!grp || !grp[0])
		return 0;
	for (i = 0; i < sizeof(s_map) / sizeof(s_map[0]); i++)
	{
		if (_stricmp(grp, s_map[i].name) == 0)
			return s_map[i].fourcc;
	}
	if (strlen(grp) == 4)
	{
		return ((uint32_t)(uint8_t)grp[0] << 24) |
		       ((uint32_t)(uint8_t)grp[1] << 16) |
		       ((uint32_t)(uint8_t)grp[2] << 8) |
		       (uint32_t)(uint8_t)grp[3];
	}
	return 0;
}

static int cb_load_matching_ocetags_json(
	uint32_t req_group,
	char const *req_path,
	char **out_json,
	size_t *out_json_len)
{
	static char const *const s_dirs[] = {
		"OpenForge/custom_tags",
		"custom_tags",
		"OpenForge/ocetags",
		"OpenForge/cached_tags",
		"OpenForge",
		"ocetags",
		"custom_maps",
		"maps",
		"mods",
		"sample tags",
		"../sample tags"
	};
	int d;

	if (out_json) *out_json = NULL;
	if (out_json_len) *out_json_len = 0;
	if (!req_path || !req_path[0])
		return 0;

	for (d = 0; d < (int)(sizeof(s_dirs) / sizeof(s_dirs[0])); d++)
	{
		char pattern[512];
		WIN32_FIND_DATAA fd;
		HANDLE h;
		snprintf(pattern, sizeof(pattern), "%s/*.ocetags", s_dirs[d]);
		h = FindFirstFileA(pattern, &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				{
					char full_path[512];
					FILE *fp;
					snprintf(full_path, sizeof(full_path), "%s/%s", s_dirs[d], fd.cFileName);
					fp = fopen(full_path, "rb");
					if (fp)
					{
						long fsz;
						fseek(fp, 0, SEEK_END);
						fsz = ftell(fp);
						fseek(fp, 0, SEEK_SET);
						if (fsz > 32 && fsz <= 128 * 1024 * 1024)
						{
							char peek[8193];
							size_t pn = fread(peek, 1, 8192, fp);
							peek[pn] = 0;
							if (strstr(peek, "\"formatVersion\"") != NULL)
							{
								size_t t_pos = 0;
								if (cb_ocetags_find_key_range(peek, 0, pn, "tags", &t_pos))
								{
									size_t p = t_pos + 1;
									while (p < pn && peek[p] != '{') p++;
									if (p < pn)
									{
										char gstr[64], pstr[256];
										gstr[0] = 0;
										pstr[0] = 0;
										cb_ocetags_get_str(peek, p, pn, "group", gstr, sizeof(gstr));
										cb_ocetags_get_str(peek, p, pn, "path", pstr, sizeof(pstr));
										if (cb_ocetags_group_str_to_fourcc(gstr) == req_group &&
											_stricmp(pstr, req_path) == 0)
										{
											char *jbuf = (char *)malloc((size_t)fsz + 1u);
											fseek(fp, 0, SEEK_SET);
											if (jbuf && fread(jbuf, 1, (size_t)fsz, fp) == (size_t)fsz)
											{
												jbuf[fsz] = 0;
												fclose(fp);
												FindClose(h);
												if (out_json) *out_json = jbuf;
												if (out_json_len) *out_json_len = (size_t)fsz;
												return 1;
											}
											free(jbuf);
										}
									}
								}
							}
						}
						fclose(fp);
					}
				}
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
	}
	return 0;
}

struct cb_ocetags_bake_tag
{
	uint32_t fourcc;
	uint32_t orig_index;
	uint16_t orig_low;
	char path[256];
	size_t obj_start;
	size_t obj_end;
	uint32_t def_foff;
	size_t raw_len;
	int32_t baked_tag_idx;
	uint32_t baked_handle;
	uint32_t baked_name_addr;
	int is_reused_existing;
};

static void cb_ocetags_rebase_and_link_schema(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	struct tag_schema_definition const *def,
	uint32_t elem_foff,
	int32_t elem_count,
	uint32_t tag_def_foff,
	size_t raw_len,
	uint32_t root_size,
	struct cb_ocetags_bake_tag const *pkg_tags,
	int pkg_tag_count,
	int depth)
{
	int32_t e;
	struct tag_schema_field const *field;
	uint32_t elem_size;

	if (!out || !out->data || !def || !def->fields || elem_count <= 0 || def->size <= 0 || depth > 10)
		return;

	elem_size = (uint32_t)def->size;
	for (e = 0; e < elem_count; e++)
	{
		uint32_t base_foff = elem_foff + (uint32_t)e * elem_size;
		if (base_foff + elem_size > out->size)
			break;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_foff = base_foff + (uint32_t)field->offset + (uint32_t)k * fstride;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && (uint32_t)field->offset + (uint32_t)k * fstride + (uint32_t)sub_def->size <= elem_size)
					{
						cb_ocetags_rebase_and_link_schema(
							out, tag_data_offset, sub_def, f_foff, 1,
							tag_def_foff, raw_len, root_size, pkg_tags, pkg_tag_count, depth + 1);
					}
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_foff + 12u <= out->size)
					{
						int32_t cnt = read_s32(out->data + f_foff + 0u);
						uint32_t rel = read_u32(out->data + f_foff + 4u);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (cnt > 0 && cnt <= 65536 &&
							rel >= root_size &&
							(uint64_t)rel + (uint64_t)cnt * child_sz <= (uint64_t)raw_len)
						{
							uint32_t child_foff = tag_def_foff + rel;
							write_s32(out->data + f_foff + 0u, cnt);
							write_u32(out->data + f_foff + 4u, CE_TAG_BASE_ADDR + (child_foff - tag_data_offset));
							write_u32(out->data + f_foff + 8u, 0u);
							cb_ocetags_rebase_and_link_schema(
								out, tag_data_offset, child_def, child_foff, cnt,
								tag_def_foff, raw_len, root_size, pkg_tags, pkg_tag_count, depth + 1);
						}
						else
						{
							memset(out->data + f_foff, 0, 12u);
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_foff + 20u <= out->size)
					{
						int32_t sz = read_s32(out->data + f_foff + 0u);
						uint32_t rel = read_u32(out->data + f_foff + 12u);
						if (sz > 0 && sz <= 16 * 1024 * 1024 &&
							rel >= root_size &&
							(uint64_t)rel + (uint64_t)sz <= (uint64_t)raw_len)
						{
							uint32_t td_foff = tag_def_foff + rel;
							write_s32(out->data + f_foff + 0u, sz);
							write_u32(out->data + f_foff + 4u, 0u);
							write_u32(out->data + f_foff + 8u, 0u);
							write_u32(out->data + f_foff + 12u, CE_TAG_BASE_ADDR + (td_foff - tag_data_offset));
							write_u32(out->data + f_foff + 16u, 0u);
						}
						else
						{
							memset(out->data + f_foff, 0, 20u);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_foff + 16u <= out->size)
					{
						int32_t ref_idx = read_s32(out->data + f_foff + 12u);
						uint32_t resolved_handle = 0xFFFFFFFFu;
						uint32_t resolved_name_addr = 0u;
						uint32_t resolved_grp = read_u32(out->data + f_foff + 0u);
						if (ref_idx != -1 && ref_idx != 0)
						{
							uint16_t orig_low = (uint16_t)((uint32_t)ref_idx & 0xFFFFu);
							int m;
							for (m = 0; m < pkg_tag_count; m++)
							{
								if ((uint32_t)ref_idx == pkg_tags[m].orig_index || orig_low == pkg_tags[m].orig_low)
								{
									if (pkg_tags[m].baked_tag_idx >= 0)
									{
										resolved_handle = pkg_tags[m].baked_handle;
										resolved_name_addr = pkg_tags[m].baked_name_addr;
										resolved_grp = pkg_tags[m].fourcc;
									}
									break;
								}
							}
						}
						write_u32(out->data + f_foff + 0u, (resolved_handle != 0xFFFFFFFFu) ? resolved_grp : 0xFFFFFFFFu);
						write_u32(out->data + f_foff + 4u, resolved_name_addr);
						write_s32(out->data + f_foff + 8u, 0);
						write_u32(out->data + f_foff + 12u, resolved_handle);
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_foff + 4u <= out->size)
					{
						int32_t ref_idx = read_s32(out->data + f_foff);
						uint32_t resolved_handle = 0xFFFFFFFFu;
						if (ref_idx != -1 && ref_idx != 0)
						{
							uint16_t orig_low = (uint16_t)((uint32_t)ref_idx & 0xFFFFu);
							int m;
							for (m = 0; m < pkg_tag_count; m++)
							{
								if ((uint32_t)ref_idx == pkg_tags[m].orig_index || orig_low == pkg_tags[m].orig_low)
								{
									if (pkg_tags[m].baked_tag_idx >= 0)
										resolved_handle = pkg_tags[m].baked_handle;
									break;
								}
							}
						}
						write_u32(out->data + f_foff, resolved_handle);
					}
				}
			}
		}
	}
}

static void cb_patch_baked_vehicle_for_driving(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t def_foff,
	uint32_t raw_len,
	char const *tag_path)
{
	typedef char cb_verify_unit_seat_sz[sizeof(struct unit_seat) == 0x11Cu ? 1 : -1];
	uint32_t seats_off = (uint32_t)offsetof(struct unit_definition, unit.seats);
	uint32_t unit_flags_off = (uint32_t)offsetof(struct unit_definition, unit.flags);
	uint32_t unit_cam_min_off = (uint32_t)offsetof(struct unit_definition, unit.camera.pitch_minimum);
	uint32_t unit_cam_max_off = (uint32_t)offsetof(struct unit_definition, unit.camera.pitch_maximum);
	uint32_t coll_ref_idx_off = (uint32_t)offsetof(struct unit_definition, object.collision_model) + 12u;
	uint32_t actor_ref_idx_off = (uint32_t)offsetof(struct unit_seat, built_in_actor_reference) + 12u;
	uint32_t seat_yaw_rate_off = (uint32_t)offsetof(struct unit_seat, yaw_rate);
	uint32_t seat_pitch_rate_off = (uint32_t)offsetof(struct unit_seat, pitch_rate);
	uint32_t seat_cam_min_off = (uint32_t)offsetof(struct unit_seat, camera.pitch_minimum);
	uint32_t seat_cam_max_off = (uint32_t)offsetof(struct unit_seat, camera.pitch_maximum);
	int32_t seat_cnt;
	uint32_t seat_addr;
	int is_pelican = 0;
	int is_dropship = 0;
	int is_phantom = 0;
	int is_wraith = 0;
	int pilot_idx = 0;
	int32_t si, sc;
	uint32_t tag_base;
	uint32_t s_base = 0;
	(void)sizeof(cb_verify_unit_seat_sz);

	if (!out || !out->data || raw_len < 0x3F0u || def_foff + 0x3F0u > out->size)
		return;

	tag_base = CE_TAG_BASE_ADDR;
	write_u32(out->data + def_foff + unit_flags_off,
		read_u32(out->data + def_foff + unit_flags_off) | (1u << 29) | (1u << 4));

	if (tag_path && (strstr(tag_path, "phantom") || strstr(tag_path, "Phantom")))
		is_phantom = 1;
	if (tag_path && (strstr(tag_path, "wraith") || strstr(tag_path, "Wraith")))
		is_wraith = 1;

	seat_cnt = read_s32(out->data + def_foff + seats_off + 0u);
	seat_addr = read_u32(out->data + def_foff + seats_off + 4u);
	if (seat_cnt > 0 && seat_addr >= tag_base)
	{
		s_base = tag_data_offset + (seat_addr - tag_base);
		sc = (seat_cnt > 32) ? 32 : seat_cnt;
		for (si = 0; si < sc; si++)
		{
			uint32_t s_foff = s_base + (uint32_t)si * 0x11Cu;
			char const *slabel;
			if (s_foff + 0x11Cu > out->size)
				break;
			write_u32(out->data + s_foff + actor_ref_idx_off, 0xFFFFFFFFu);
			slabel = (char const *)(out->data + s_foff + 0x04u);
			if (_stricmp(slabel, "P-driver") == 0)
			{
				is_pelican = 1;
				pilot_idx = (int)si;
			}
			else if (_stricmp(slabel, "c_dropship driver") == 0)
			{
				is_dropship = 1;
				pilot_idx = (int)si;
			}
			else if (strstr(slabel, "wraith") || strstr(slabel, "Wraith"))
			{
				is_wraith = 1;
			}
		}

		if (is_pelican || is_dropship || is_phantom)
		{
			uint32_t p_foff = s_base + (uint32_t)pilot_idx * 0x11Cu;
			write_u32(out->data + def_foff + unit_flags_off,
				read_u32(out->data + def_foff + unit_flags_off) & ~(1u << _unit_has_no_aiming_bit));
			for (si = 0; si < sc; si++)
			{
				uint32_t s_foff = s_base + (uint32_t)si * 0x11Cu;
				uint32_t sf;
				if (s_foff + 0x11Cu > out->size)
					break;
				sf = read_u32(out->data + s_foff + 0x00u);
				sf &= ~(0x00000803u); /* clear invisible | locked | invalid_for_player */
				write_u32(out->data + s_foff + 0x00u, sf);
			}
			if (p_foff + 0x11Cu <= out->size)
			{
				uint32_t pflags = read_u32(out->data + p_foff + 0x00u);
				char const *pmarker = (char const *)(out->data + p_foff + 0x24u);
				pflags &= ~(0x00000803u);
				pflags |= (1u << _unit_seat_driver_bit) |
					(1u << _unit_seat_third_person_camera_bit) |
					(1u << _unit_seat_third_person_on_enter_bit);
				write_u32(out->data + p_foff + 0x00u, pflags);
				memset(out->data + p_foff + 0x04u, 0, 32u);
				memcpy(out->data + p_foff + 0x04u, "W-driver", 8u);
				if (is_dropship)
				{
					memset(out->data + p_foff + 0x24u, 0, 32u);
					memcpy(out->data + p_foff + 0x24u, "cd-passengerl01", 15u);
				}
				else if (!pmarker[0])
				{
					memset(out->data + p_foff + 0x24u, 0, 32u);
					memcpy(out->data + p_foff + 0x24u, is_pelican ? "driver enter" : "driver",
						is_pelican ? 12u : 6u);
				}
				if (read_f32(out->data + p_foff + seat_yaw_rate_off) < 1.5f)
					write_f32(out->data + p_foff + seat_yaw_rate_off, 1.5f);
				if (read_f32(out->data + p_foff + seat_pitch_rate_off) < 1.5f)
					write_f32(out->data + p_foff + seat_pitch_rate_off, 1.5f);
				if (read_f32(out->data + p_foff + seat_cam_min_off) > -0.7854f)
					write_f32(out->data + p_foff + seat_cam_min_off, -0.7854f);
				if (read_f32(out->data + p_foff + seat_cam_max_off) < 0.7854f)
					write_f32(out->data + p_foff + seat_cam_max_off, 0.7854f);
				if (read_f32(out->data + def_foff + unit_cam_min_off) > -0.7854f)
					write_f32(out->data + def_foff + unit_cam_min_off, -0.7854f);
				if (read_f32(out->data + def_foff + unit_cam_max_off) < 0.7854f)
					write_f32(out->data + def_foff + unit_cam_max_off, 0.7854f);
			}
			write_s16(out->data + def_foff + 0x2F4u, 3); /* _vehicle_type_human_plane */
			write_f32(out->data + def_foff + 0x2F8u, is_pelican ? 0.55f : 0.45f);
			write_f32(out->data + def_foff + 0x300u, is_pelican ? 0.03f : 0.025f);
		}
		else if (s_base + 0x11Cu <= out->size)
		{
			uint32_t sflags = read_u32(out->data + s_base + 0x00u);
			char const *slabel = (char const *)(out->data + s_base + 0x04u);
			sflags &= ~(0x00000803u); /* clear invisible | locked | invalid_for_player */
			sflags |= (1u << _unit_seat_driver_bit) |
				(1u << _unit_seat_third_person_camera_bit) |
				(1u << _unit_seat_third_person_on_enter_bit);
			if (is_wraith)
				sflags |= (1u << _unit_seat_gunner_bit);
			write_u32(out->data + s_base + 0x00u, sflags);
			if (_stricmp(slabel, "W-driver") != 0 &&
				_stricmp(slabel, "G-driver") != 0 &&
				_stricmp(slabel, "B-driver") != 0 &&
				_stricmp(slabel, "S-driver") != 0 &&
				_stricmp(slabel, "R-driver") != 0 &&
				_stricmp(slabel, "scorpion-driver") != 0 &&
				_stricmp(slabel, "CT-driver") != 0)
			{
				memset(out->data + s_base + 0x04u, 0, 32u);
				memcpy(out->data + s_base + 0x04u, "W-driver", 8u);
			}
		}
	}

	if (is_wraith)
	{
		uint32_t coll_hdl = read_u32(out->data + def_foff + coll_ref_idx_off);
		uint32_t tag_cnt = read_u32(out->data + tag_data_offset + 0x0Cu);
		uint32_t c_idx = coll_hdl & 0xFFFFu;
		if (coll_hdl != 0xFFFFFFFFu && c_idx < tag_cnt)
		{
			uint32_t cio = tag_data_offset + 0x28u + c_idx * 32u;
			if (cio + 32u <= out->size &&
				read_u32(out->data + cio + 0x00u) == 'coll' &&
				read_u32(out->data + cio + 0x0Cu) == coll_hdl)
			{
				uint32_t caddr = read_u32(out->data + cio + 0x14u);
				if (caddr >= tag_base)
				{
					uint32_t cfoff = tag_data_offset + (caddr - tag_base);
					if (cfoff + 0x234u <= out->size)
					{
						int32_t m_cnt = read_s32(out->data + cfoff + 0x220u);
						uint32_t m_addr = read_u32(out->data + cfoff + 0x224u);
						int32_t r_cnt = read_s32(out->data + cfoff + 0x22Cu);
						uint32_t r_addr = read_u32(out->data + cfoff + 0x230u);
						int32_t k;

						write_f32(out->data + cfoff + 0x04u, 0.0f);
						write_f32(out->data + cfoff + 0x08u, 0.0f);
						write_f32(out->data + cfoff + 0x4Cu, 0.0f);
						write_u32(out->data + cfoff + 0x60u, 0xFFFFFFFFu);
						write_f32(out->data + cfoff + 0x64u, 0.0f);
						write_u32(out->data + cfoff + 0x74u, 0xFFFFFFFFu);
						write_f32(out->data + cfoff + 0x78u, 0.0f);

						if (m_cnt > 0 && m_cnt <= 64 && m_addr >= tag_base)
						{
							uint32_t mbase = tag_data_offset + (m_addr - tag_base);
							for (k = 0; k < m_cnt; k++)
							{
								uint32_t mp = mbase + (uint32_t)k * 0x48u;
								if (mp + 0x48u > out->size) break;
								write_f32(out->data + mp + 0x2Cu, 0.0f);
								write_f32(out->data + mp + 0x3Cu, 0.0f);
							}
						}
						if (r_cnt > 0 && r_cnt <= 64 && r_addr >= tag_base)
						{
							uint32_t rbase = tag_data_offset + (r_addr - tag_base);
							for (k = 0; k < r_cnt; k++)
							{
								uint32_t rp = rbase + (uint32_t)k * 0x54u;
								if (rp + 0x54u > out->size) break;
								write_f32(out->data + rp + 0x10u, 0.0f);
								write_f32(out->data + rp + 0x18u, 0.0f);
								write_f32(out->data + rp + 0x1Cu, 0.0f);
							}
						}
					}
				}
			}
		}
	}
}

static int32_t out_map_bake_ocetags_package(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t orig_vtx_size,
	uint32_t orig_idx_size,
	struct forge_pending_bake_obj const *pobj)
{
	char const *json = pobj->ocetags_json;
	size_t json_len = pobj->ocetags_json_len;
	size_t tags_pos = 0, tags_end = 0;
	struct cb_ocetags_bake_tag *pkg_tags = NULL;
	int pkg_tag_count = 0;
	uint8_t **raw_assets = NULL;
	size_t *raw_asset_lens = NULL;
	int raw_asset_count = 0;
	int i;
	int32_t root_baked_idx = -1;

	if (!json || json_len < 32)
		return -1;
	if (!cb_ocetags_find_key_range(json, 0, json_len, "tags", &tags_pos) ||
		!cb_ocetags_skip_value(json, tags_pos, json_len, &tags_end))
		return -1;

	pkg_tags = (struct cb_ocetags_bake_tag *)calloc(512, sizeof(*pkg_tags));
	if (!pkg_tags)
		return -1;

	/* 1. Parse tags[] */
	{
		size_t p = tags_pos + 1;
		while (p < tags_end && pkg_tag_count < 512)
		{
			size_t obj_start, obj_end;
			while (p < tags_end && json[p] != '{' && json[p] != ']') p++;
			if (p >= tags_end || json[p] != '{') break;
			obj_start = p;
			if (!cb_ocetags_skip_value(json, obj_start, tags_end, &obj_end)) break;
			{
				struct cb_ocetags_bake_tag *pt = &pkg_tags[pkg_tag_count++];
				char gstr[64];
				gstr[0] = 0;
				cb_ocetags_get_str(json, obj_start, obj_end, "group", gstr, sizeof(gstr));
				cb_ocetags_get_str(json, obj_start, obj_end, "path", pt->path, sizeof(pt->path));
				cb_ocetags_get_u32(json, obj_start, obj_end, "originalIndex", &pt->orig_index);
				pt->orig_low = (uint16_t)(pt->orig_index & 0xFFFFu);
				pt->fourcc = cb_ocetags_group_str_to_fourcc(gstr);
				pt->obj_start = obj_start;
				pt->obj_end = obj_end;
				pt->baked_tag_idx = -1;
				pt->baked_handle = 0xFFFFFFFFu;
			}
			p = obj_end;
		}
	}

	if (pkg_tag_count <= 0)
	{
		free(pkg_tags);
		return -1;
	}

	/* 2. Decode embeddedRawDataAssets[] */
	{
		size_t assets_pos = 0, assets_end = 0;
		if (cb_ocetags_find_key_range(json, 0, json_len, "embeddedRawDataAssets", &assets_pos) &&
			cb_ocetags_skip_value(json, assets_pos, json_len, &assets_end))
		{
			size_t p = assets_pos + 1;
			raw_assets = (uint8_t **)calloc(256, sizeof(uint8_t *));
			raw_asset_lens = (size_t *)calloc(256, sizeof(size_t));
			while (raw_assets && raw_asset_lens && p < assets_end && raw_asset_count < 256)
			{
				size_t a_start, a_end;
				while (p < assets_end && json[p] != '{' && json[p] != ']') p++;
				if (p >= assets_end || json[p] != '{') break;
				a_start = p;
				if (!cb_ocetags_skip_value(json, a_start, assets_end, &a_end)) break;
				raw_assets[raw_asset_count] = cb_ocetags_decode_base64_key(
					json, a_start, a_end, "data", &raw_asset_lens[raw_asset_count]);
				raw_asset_count++;
				p = a_end;
			}
		}
	}

	/* 3. Allocate each tag in out */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct cb_ocetags_bake_tag *pt = &pkg_tags[i];
		struct tag_schema_group const *schema_grp = forge_schema_group_get(pt->fourcc);
		uint32_t p0 = schema_grp ? (uint32_t)schema_grp->parent_group_tags[0] : 0xFFFFFFFFu;
		uint32_t p1 = schema_grp ? (uint32_t)schema_grp->parent_group_tags[1] : 0xFFFFFFFFu;
		uint8_t *decoded = NULL;
		size_t decoded_len = 0;

		if (pt->fourcc == 'scex')
		{
			p0 = 'shdr';
			p1 = 0xFFFFFFFFu;
		}

		/* Reuse existing tag in out if non-root and already baked/native (for 'snd!' or already-baked shared dependencies) */
		if (i > 0)
		{
			int32_t ex = out_map_find_tag(out, tag_data_offset, pt->fourcc, pt->path);
			if (ex >= 0 && (pt->fourcc == 'snd!' || read_u32(out->data + tag_data_offset + 0x28u + (uint32_t)ex * 32u + 0x18u) == 0u))
			{
				uint32_t io = tag_data_offset + 0x28u + (uint32_t)ex * 32u;
				pt->baked_tag_idx = ex;
				pt->baked_handle = read_u32(out->data + io + 0x0Cu);
				pt->baked_name_addr = read_u32(out->data + io + 0x10u);
				pt->is_reused_existing = 1;
				continue;
			}
		}

		decoded = cb_ocetags_decode_base64_key(json, pt->obj_start, pt->obj_end, "data", &decoded_len);
		if (!decoded || decoded_len == 0)
		{
			free(decoded);
			continue;
		}

		pt->def_foff = buf_alloc(out, (uint32_t)decoded_len, 4);
		if (!pt->def_foff || !out->data)
		{
			free(decoded);
			continue;
		}
		memcpy(out->data + pt->def_foff, decoded, decoded_len);
		pt->raw_len = decoded_len;
		free(decoded);

		if (pt->fourcc == 'snd!' && decoded_len >= 0xA4u)
		{
			memset(out->data + pt->def_foff + 0x98u, 0, 12u);
		}

		pt->baked_tag_idx = out_map_alloc_tag_instance(
			out, tag_data_offset, scnr_off,
			pt->fourcc, p0, p1,
			pt->path, pt->def_foff, 0u,
			&pt->baked_handle, &pt->baked_name_addr);
	}

	/* 4. Rebase internal tag_blocks/tag_data and link tag_references */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct cb_ocetags_bake_tag *pt = &pkg_tags[i];
		struct tag_schema_group const *schema_grp;
		uint32_t root_sz;

		if (!pt->def_foff || pt->is_reused_existing || pt->baked_tag_idx < 0)
			continue;
		schema_grp = forge_schema_group_get(pt->fourcc);
		if (!schema_grp || !schema_grp->definition || schema_grp->definition->size <= 0)
			continue;
		root_sz = (uint32_t)schema_grp->definition->size;
		if (pt->raw_len < root_sz)
			continue;

		cb_ocetags_rebase_and_link_schema(
			out, tag_data_offset, schema_grp->definition,
			pt->def_foff, 1, pt->def_foff, pt->raw_len, root_sz,
			pkg_tags, pkg_tag_count, 0);
	}

	/* 5. Embed raw bitmap pixel data from top-level and per-tag embeddedRawDataPatches[] */
	{
		size_t patches_pos = 0, patches_end = 0;
		if (raw_asset_count > 0 &&
			cb_ocetags_find_key_range(json, 0, json_len, "embeddedRawDataPatches", &patches_pos) &&
			cb_ocetags_skip_value(json, patches_pos, json_len, &patches_end))
		{
			size_t p = patches_pos + 1;
			while (p < patches_end)
			{
				size_t p_start, p_end;
				uint32_t t_idx = 0xFFFFFFFFu, a_idx = 0xFFFFFFFFu, off_field = 0, sz_field = 0;
				while (p < patches_end && json[p] != '{' && json[p] != ']') p++;
				if (p >= patches_end || json[p] != '{') break;
				p_start = p;
				if (!cb_ocetags_skip_value(json, p_start, patches_end, &p_end)) break;
				if (cb_ocetags_get_u32(json, p_start, p_end, "tagIndex", &t_idx) &&
					cb_ocetags_get_u32(json, p_start, p_end, "assetIndex", &a_idx) &&
					cb_ocetags_get_u32(json, p_start, p_end, "offsetFieldOffset", &off_field) &&
					t_idx < (uint32_t)pkg_tag_count &&
					a_idx < (uint32_t)raw_asset_count &&
					raw_assets[a_idx] && raw_asset_lens[a_idx] > 0)
				{
					struct cb_ocetags_bake_tag *pt = &pkg_tags[t_idx];
					cb_ocetags_get_u32(json, p_start, p_end, "sizeFieldOffset", &sz_field);
					if (pt->def_foff && !pt->is_reused_existing && pt->fourcc == 'bitm' &&
						off_field >= 24u && off_field + 24u <= pt->raw_len)
					{
						uint32_t asset_len = (uint32_t)raw_asset_lens[a_idx];
						uint32_t bdata_foff = pt->def_foff + (off_field - 24u);
						uint16_t bflags = read_u16(out->data + bdata_foff + 0x0Eu);
						bflags &= (uint16_t)~0x0100u; /* clear _bitmap_in_resource_map_bit */
						bflags |= 0x0080u;            /* set _bitmap_cached_bit */
						write_u16(out->data + bdata_foff + 0x0Eu, bflags);
						write_u32(out->data + bdata_foff + 0x18u, 0u);
						write_u32(out->data + bdata_foff + 0x1Cu, asset_len);
						write_u32(out->data + bdata_foff + 0x20u, pt->baked_handle);
						write_u32(out->data + bdata_foff + 0x24u, 0xFFFFFFFFu);
						write_u32(out->data + bdata_foff + 0x28u, 0u);
						cb_alloc_deferred_media(raw_assets[a_idx], asset_len, 32, bdata_foff + 0x18u);
					}
				}
				p = p_end;
			}
		}

		/* Also support per-tag embeddedRawDataAssets[] + embeddedRawDataPatches[] inside tags[i] */
		if (cb_ocetags_find_key_range(json, 0, json_len, "tags", &tags_pos) &&
			cb_ocetags_skip_value(json, tags_pos, json_len, &tags_end))
		{
			size_t p = tags_pos + 1;
			i = 0;
			while (p < tags_end && i < pkg_tag_count)
			{
				size_t obj_start, obj_end;
				struct cb_ocetags_bake_tag *pt = &pkg_tags[i];
				size_t ta_pos = 0, ta_end = 0, tp_pos = 0, tp_end = 0;
				while (p < tags_end && json[p] != '{' && json[p] != ']') p++;
				if (p >= tags_end || json[p] != '{') break;
				obj_start = p;
				if (!cb_ocetags_skip_value(json, obj_start, tags_end, &obj_end)) break;

				if (pt->def_foff && !pt->is_reused_existing && pt->fourcc == 'bitm' &&
					cb_ocetags_find_key_range(json, obj_start, obj_end, "embeddedRawDataAssets", &ta_pos) &&
					cb_ocetags_skip_value(json, ta_pos, obj_end, &ta_end) &&
					cb_ocetags_find_key_range(json, obj_start, obj_end, "embeddedRawDataPatches", &tp_pos) &&
					cb_ocetags_skip_value(json, tp_pos, obj_end, &tp_end))
				{
					uint8_t *t_assets[32];
					size_t t_lens[32];
					int t_acount = 0, k;
					size_t ap = ta_pos + 1;
					memset(t_assets, 0, sizeof(t_assets));
					memset(t_lens, 0, sizeof(t_lens));
					while (ap < ta_end && t_acount < 32)
					{
						size_t a_start, a_end;
						while (ap < ta_end && json[ap] != '{' && json[ap] != ']') ap++;
						if (ap >= ta_end || json[ap] != '{') break;
						a_start = ap;
						if (!cb_ocetags_skip_value(json, a_start, ta_end, &a_end)) break;
						t_assets[t_acount] = cb_ocetags_decode_base64_key(json, a_start, a_end, "data", &t_lens[t_acount]);
						if (!t_assets[t_acount])
							t_assets[t_acount] = cb_ocetags_decode_base64_key(json, a_start, a_end, "rawData", &t_lens[t_acount]);
						t_acount++;
						ap = a_end;
					}
					ap = tp_pos + 1;
					while (ap < tp_end)
					{
						size_t p_start, p_end;
						uint32_t a_idx = 0xFFFFFFFFu, off_field = 0;
						while (ap < tp_end && json[ap] != '{' && json[ap] != ']') ap++;
						if (ap >= tp_end || json[ap] != '{') break;
						p_start = ap;
						if (!cb_ocetags_skip_value(json, p_start, tp_end, &p_end)) break;
						if (cb_ocetags_get_u32(json, p_start, p_end, "assetIndex", &a_idx) &&
							(cb_ocetags_get_u32(json, p_start, p_end, "patchOffset", &off_field) ||
							 cb_ocetags_get_u32(json, p_start, p_end, "offsetFieldOffset", &off_field)) &&
							a_idx < (uint32_t)t_acount && t_assets[a_idx] && t_lens[a_idx] > 0 &&
							off_field >= 24u && off_field + 24u <= pt->raw_len)
						{
							uint32_t asset_len = (uint32_t)t_lens[a_idx];
							uint32_t bdata_foff = pt->def_foff + (off_field - 24u);
							uint16_t bflags = read_u16(out->data + bdata_foff + 0x0Eu);
							bflags &= (uint16_t)~0x0100u;
							bflags |= 0x0080u;
							write_u16(out->data + bdata_foff + 0x0Eu, bflags);
							write_u32(out->data + bdata_foff + 0x18u, 0u);
							write_u32(out->data + bdata_foff + 0x1Cu, asset_len);
							write_u32(out->data + bdata_foff + 0x20u, pt->baked_handle);
							write_u32(out->data + bdata_foff + 0x24u, 0xFFFFFFFFu);
							write_u32(out->data + bdata_foff + 0x28u, 0u);
							cb_alloc_deferred_media(t_assets[a_idx], asset_len, 32, bdata_foff + 0x18u);
						}
						ap = p_end;
					}
					for (k = 0; k < t_acount; k++)
						free(t_assets[k]);
				}
				i++;
				p = obj_end;
			}
		}
	}

	/* 6. Patch gbxmodel ('mod2') part vertex/strip offsets and sanitize coll/antr/vehi */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct cb_ocetags_bake_tag *pt = &pkg_tags[i];
		if (!pt->def_foff || pt->is_reused_existing || pt->baked_tag_idx < 0)
			continue;

		if (pt->fourcc == 'mod2' && pt->raw_len >= 0xE8u)
		{
			int32_t geom_cnt = read_s32(out->data + pt->def_foff + 0xD0u);
			uint32_t geom_addr = read_u32(out->data + pt->def_foff + 0xD4u);
			int32_t shdr_cnt = read_s32(out->data + pt->def_foff + 0xDCu);
			int32_t node_cnt = read_s32(out->data + pt->def_foff + 0xB8u);
			int g_idx;

			if (!(read_f32(out->data + pt->def_foff + 0x30u) > 0.0001f))
				write_f32(out->data + pt->def_foff + 0x30u, 1.0f);
			if (!(read_f32(out->data + pt->def_foff + 0x34u) > 0.0001f))
				write_f32(out->data + pt->def_foff + 0x34u, 1.0f);

			if (geom_cnt > 0 && geom_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t geom_base_foff = tag_data_offset + (geom_addr - CE_TAG_BASE_ADDR);
				for (g_idx = 0; g_idx < geom_cnt; g_idx++)
				{
					uint32_t g_foff = geom_base_foff + (uint32_t)g_idx * 48u;
					int32_t part_cnt = read_s32(out->data + g_foff + 36u);
					uint32_t part_addr = read_u32(out->data + g_foff + 40u);
					int p_idx;

					if (part_cnt <= 0 || part_addr < CE_TAG_BASE_ADDR)
						continue;
					for (p_idx = 0; p_idx < part_cnt; p_idx++)
					{
						uint32_t p_foff = tag_data_offset + (part_addr - CE_TAG_BASE_ADDR) + (uint32_t)p_idx * 132u;
						int gp;
						int16_t s_idx = read_s16(out->data + p_foff + 0x04u);
						int16_t c_pri = read_s16(out->data + p_foff + 0x08u);
						int16_t c_sec = read_s16(out->data + p_foff + 0x0Au);
						if (s_idx < 0 || s_idx >= shdr_cnt)
							write_s16(out->data + p_foff + 0x04u, (shdr_cnt > 0) ? 0 : -1);
						out->data[p_foff + 0x06u] = 0xFFu; /* previous_part_index = -1 */
						out->data[p_foff + 0x07u] = 0xFFu; /* next_part_index = -1 */
						if (c_pri < 0 || c_pri >= node_cnt)
							write_s16(out->data + p_foff + 0x08u, 0);
						if (c_sec < 0 || c_sec >= node_cnt)
							write_s16(out->data + p_foff + 0x0Au, 0);
						memset(out->data + p_foff + 0x20u, 0, 36u); /* zero uncompressed_vertices, compressed_vertices, triangles tag_blocks */
						write_u32(out->data + p_foff + 0x00u, read_u32(out->data + p_foff + 0x00u) & ~0x02u); /* clear _model_geometry_part_local_nodes_bit */
						out->data[p_foff + 0x6Bu] = 0u; /* local_node_count = 0 (resolved to model nodes) */
						for (gp = 0; gp < pobj->ocetags_gpart_count; gp++)
						{
							struct forge_pending_ocetags_gpart const *ogp = &pobj->ocetags_gparts[gp];
							if (ogp->tag_idx == (uint32_t)i &&
								ogp->geom_idx == (uint32_t)g_idx &&
								ogp->part_idx == (uint32_t)p_idx)
							{
								int32_t tri_cnt = (ogp->idx_count >= 2u) ? (int32_t)(ogp->idx_count - 2u) : 1;
								write_s16(out->data + p_foff + 0x44u, 1); /* TRIANGLE_BUFFER_TYPE_PRECOMPILED_STRIP */
								write_s32(out->data + p_foff + 0x48u, tri_cnt);
								write_u32(out->data + p_foff + 0x4Cu, orig_idx_size + ogp->extra_idx_rel_off);
								write_u32(out->data + p_foff + 0x50u, orig_idx_size + ogp->extra_idx_rel_off);
								write_s16(out->data + p_foff + 0x54u, 4);
								write_s32(out->data + p_foff + 0x58u, (int32_t)ogp->vtx_count);
								write_u32(out->data + p_foff + 0x60u, orig_vtx_size + ogp->extra_vtx_rel_off);
								write_u32(out->data + p_foff + 0x64u, orig_vtx_size + ogp->extra_vtx_rel_off);
								break;
							}
						}
					}
				}
			}
			write_u32(out->data + pt->def_foff + 0x00u, read_u32(out->data + pt->def_foff + 0x00u) & ~0x02u); /* clear _gbxmodel_parts_have_local_nodes_bit */
			write_f32(out->data + pt->def_foff + 0x08u, 0.0f); /* super_low detail_cutoff_pixels[0] = 0.0f */
			{
				int32_t reg_cnt = read_s32(out->data + pt->def_foff + 0xC4u);
				uint32_t reg_addr = read_u32(out->data + pt->def_foff + 0xC8u);
				int r_idx, pm_idx, lv;
				if (reg_cnt > 0 && reg_cnt <= 32 && reg_addr >= CE_TAG_BASE_ADDR && geom_cnt > 0)
				{
					uint32_t reg_base = tag_data_offset + (reg_addr - CE_TAG_BASE_ADDR);
					for (r_idx = 0; r_idx < reg_cnt; r_idx++)
					{
						uint32_t r_foff = reg_base + (uint32_t)r_idx * 76u;
						int32_t pm_cnt = read_s32(out->data + r_foff + 0x40u);
						uint32_t pm_addr = read_u32(out->data + r_foff + 0x44u);
						if (pm_cnt <= 0 || pm_cnt > 32 || pm_addr < CE_TAG_BASE_ADDR)
							continue;
						for (pm_idx = 0; pm_idx < pm_cnt; pm_idx++)
						{
							uint32_t pm_foff = tag_data_offset + (pm_addr - CE_TAG_BASE_ADDR) + (uint32_t)pm_idx * 88u;
							int16_t best_g = -1;
							for (lv = 4; lv >= 0; lv--)
							{
								int16_t gi = read_s16(out->data + pm_foff + 0x40u + (uint32_t)lv * 2u);
								if (gi >= 0 && gi < (int16_t)geom_cnt)
								{
									best_g = gi;
									break;
								}
							}
							if (best_g >= 0)
							{
								for (lv = 0; lv < 5; lv++)
								{
									int16_t gi = read_s16(out->data + pm_foff + 0x40u + (uint32_t)lv * 2u);
									if (gi < 0 || gi >= (int16_t)geom_cnt)
										write_s16(out->data + pm_foff + 0x40u + (uint32_t)lv * 2u, best_g);
								}
							}
						}
					}
				}
			}
		}
		else if (pt->fourcc == 'coll' && pt->raw_len >= 0x298u)
		{
			int pf_i, n;
			int32_t reg_cnt = read_s32(out->data + pt->def_foff + 0x240u);
			int32_t cn_cnt = read_s32(out->data + pt->def_foff + 0x28Cu);
			uint32_t cn_addr = read_u32(out->data + pt->def_foff + 0x290u);
			for (pf_i = 0; pf_i < 6; pf_i++)
			{
				float pfv = read_f32(out->data + pt->def_foff + 0x268u + (uint32_t)pf_i * 4u);
				if (!(pfv >= -500.0f && pfv <= 500.0f))
					write_f32(out->data + pt->def_foff + 0x268u + (uint32_t)pf_i * 4u, (pf_i & 1) ? 2.5f : -2.5f);
			}
			if (cn_cnt > 0 && cn_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t cn_base = tag_data_offset + (cn_addr - CE_TAG_BASE_ADDR);
				for (n = 0; n < cn_cnt; n++)
				{
					uint32_t cn_foff = cn_base + (uint32_t)n * 64u;
					int16_t r_idx = read_s16(out->data + cn_foff + 0x20u);
					int32_t bsp_cnt = read_s32(out->data + cn_foff + 0x34u);
					uint32_t bsp_addr = read_u32(out->data + cn_foff + 0x38u);
					int b;
					if (r_idx != -1 && (r_idx < 0 || r_idx >= reg_cnt))
						write_s16(out->data + cn_foff + 0x20u, (reg_cnt > 0) ? 0 : -1);
					if (bsp_cnt > 0 && bsp_addr >= CE_TAG_BASE_ADDR)
					{
						uint32_t bsp_base = tag_data_offset + (bsp_addr - CE_TAG_BASE_ADDR);
						for (b = 0; b < bsp_cnt; b++)
						{
							uint32_t bsp_foff = bsp_base + (uint32_t)b * 96u;
							int32_t v_cnt = read_s32(out->data + bsp_foff + 7u * 12u + 0u);
							uint32_t v_addr = read_u32(out->data + bsp_foff + 7u * 12u + 4u);
							if (v_cnt > 0 && v_addr >= CE_TAG_BASE_ADDR)
							{
								uint32_t v_base = tag_data_offset + (v_addr - CE_TAG_BASE_ADDR);
								int v_i, c_i;
								for (v_i = 0; v_i < v_cnt; v_i++)
								{
									uint32_t cv = v_base + (uint32_t)v_i * 16u;
									for (c_i = 0; c_i < 3; c_i++)
									{
										float val = read_f32(out->data + cv + (uint32_t)c_i * 4u);
										if (!(val >= -500.0f && val <= 500.0f))
										{
											uint32_t raw_bits = read_u32(out->data + cv + (uint32_t)c_i * 4u);
											uint32_t fixed_bits = raw_bits - 0x0BDEA5CEu;
											float fixed_val = 0.0f;
											if (fixed_bits >= 0x40440000u && fixed_bits <= 0x41B40000u)
												memcpy(&fixed_val, &fixed_bits, 4);
											write_f32(out->data + cv + (uint32_t)c_i * 4u, fixed_val);
										}
									}
								}
							}
						}
					}
				}
			}
		}
		else if ((pt->fourcc == 'scen' || pt->fourcc == 'lifi' || pt->fourcc == 'mach') && pt->raw_len >= 0x17Cu)
		{
			if (read_f32(out->data + pt->def_foff + 0x04u) < 1.5f)
				write_f32(out->data + pt->def_foff + 0x04u, 1.5f);
			if (read_f32(out->data + pt->def_foff + 0x104u) < 8.0f)
				write_f32(out->data + pt->def_foff + 0x104u, 8.0f);
		}
		else if (pt->fourcc == 'vehi' && pt->raw_len >= 0x3F0u)
		{
			cb_patch_baked_vehicle_for_driving(out, tag_data_offset, pt->def_foff, pt->raw_len, pt->path);
		}
	}

	root_baked_idx = pkg_tags[0].baked_tag_idx;

	if (raw_assets)
	{
		for (i = 0; i < raw_asset_count; i++)
			free(raw_assets[i]);
		free(raw_assets);
	}
	free(raw_asset_lens);
	free(pkg_tags);
	return root_baked_idx;
}

/* Native Xbox (.map v5) Tag Closure Baking into Custom Edition (.map v609) */

struct cb_xbox_bake_tag
{
	int32_t src_tag_idx;
	uint32_t fourcc;
	char name[256];
	uint32_t src_base_addr;
	uint32_t def_foff;
	int32_t baked_tag_idx;
	uint32_t baked_handle;
	uint32_t baked_name_addr;
	int is_reused_existing;
};

struct cb_vault_bake_tag
{
	uint32_t fourcc;
	uint32_t p0;
	uint32_t p1;
	uint32_t root_off;
	uint32_t root_sz;
	char name[256];
	uint32_t def_foff;
	int32_t baked_tag_idx;
	uint32_t baked_handle;
	uint32_t baked_name_addr;
};

static int cb_find_OpenForge_vault_bundle_for_tag(
	uint32_t req_group,
	char const *req_path,
	long *out_profile,
	long *out_tag)
{
	long pcount, p, tcount, t;

	if (out_profile) *out_profile = -1;
	if (out_tag) *out_tag = -1;
	if (!req_path || !req_path[0])
		return 0;

	pcount = port_tag_profiles_count();
	if (pcount <= 0)
	{
		port_tag_profiles_scan();
		pcount = port_tag_profiles_count();
	}
	for (p = 0; p < pcount; p++)
	{
		tcount = port_tag_profiles_tag_count(p);
		for (t = 0; t < tcount; t++)
		{
			uint32_t tgrp = (uint32_t)port_tag_profiles_tag_group(p, t);
			char const *tnm = port_tag_profiles_tag_name(p, t);
			if (tnm && tnm[0] && forge_groups_compatible(tgrp, req_group) &&
				_stricmp(tnm, req_path) == 0)
			{
				if (out_profile) *out_profile = p;
				if (out_tag) *out_tag = t;
				return 1;
			}
		}
	}
	return 0;
}

static void cb_prescan_OpenForge_vault_models(
	long prof_idx,
	long tag_idx,
	struct forge_pending_bake_obj *pobj,
	struct forge_byte_buf *extra_verts,
	struct forge_byte_buf *extra_strips)
{
	unsigned long bundle_size = 0;
	long b_handle = -1;
	uint8_t header_bytes[TAG_BUNDLE_HEADER_BYTES];
	uint32_t tags_size = 0;
	uint8_t *bundle_bytes = NULL;
	struct tag_bundle_loaded loaded;
	int32_t ti;

	if (!pobj || !extra_verts || !extra_strips || prof_idx < 0 || tag_idx < 0)
		return;
	b_handle = port_tag_profiles_bundle_open(prof_idx, tag_idx, &bundle_size);
	if (b_handle < 0 || bundle_size < TAG_BUNDLE_HEADER_BYTES)
	{
		if (b_handle >= 0) port_tag_profiles_bundle_close(b_handle);
		return;
	}
	if (!port_tag_profiles_bundle_read_at(b_handle, 0, header_bytes, TAG_BUNDLE_HEADER_BYTES))
	{
		port_tag_profiles_bundle_close(b_handle);
		return;
	}
	tags_size = tag_bundle_file_data_offset(header_bytes);
	if (!tags_size || tags_size > bundle_size)
	{
		port_tag_profiles_bundle_close(b_handle);
		return;
	}
	bundle_bytes = (uint8_t *)malloc(tags_size);
	if (!bundle_bytes || !port_tag_profiles_bundle_read_at(b_handle, 0, bundle_bytes, tags_size))
	{
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return;
	}
	memset(&loaded, 0, sizeof(loaded));
	if (tag_bundle_load_tags(bundle_bytes, tags_size, (uint32_t)bundle_size, &loaded) != _tag_bundle_status_ok)
	{
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return;
	}

	for (ti = 0; ti < loaded.tag_count; ti++)
	{
		uint8_t const *ti_rec = loaded.tags + (uint32_t)ti * 32u;
		uint32_t grp = read_u32(ti_rec + 0u);
		uint32_t root_off = read_u32(ti_rec + 16u);
		uint32_t root_sz = read_u32(ti_rec + 20u);

		if (grp == 'mod2' && root_sz >= 0xE8u && root_off + 0xE8u <= loaded.data_size)
		{
			uint8_t const *mod2 = loaded.data + root_off;
			uint32_t mod2_flags = read_u32(mod2 + 0x00u);
			int local_nodes = (mod2_flags & 2u) != 0;
			int32_t mnode_cnt = *(int32_t const *)(mod2 + 0xB8u);
			int32_t geom_cnt = *(int32_t const *)(mod2 + 0xD0u);
			uint8_t const *geom_ptr = *(uint8_t *const *)(mod2 + 0xD4u);
			int32_t g_idx;

			if (geom_cnt > 0 && geom_ptr >= loaded.data &&
				geom_ptr + (uint64_t)(uint32_t)geom_cnt * 48u <= loaded.data + loaded.data_size)
			{
				for (g_idx = 0; g_idx < geom_cnt; g_idx++)
				{
					uint8_t const *geom = geom_ptr + (uint32_t)g_idx * 48u;
					int32_t part_cnt = *(int32_t const *)(geom + 0x24u);
					uint8_t const *part_ptr = *(uint8_t *const *)(geom + 0x28u);
					int32_t p_idx;

					if (part_cnt > 0 && part_ptr >= loaded.data &&
						part_ptr + (uint64_t)(uint32_t)part_cnt * 132u <= loaded.data + loaded.data_size)
					{
						for (p_idx = 0; p_idx < part_cnt; p_idx++)
						{
							uint8_t const *part = part_ptr + (uint32_t)p_idx * 132u;
							int32_t tri_cnt = read_s32(part + 0x48u);
							uint32_t strip_off = read_u32(part + 0x4Cu);
							int32_t vtx_cnt = read_s32(part + 0x58u);
							uint32_t vtx_off = read_u32(part + 0x64u);
							int32_t node_limit = local_nodes ? (int32_t)part[0x6Bu] : mnode_cnt;

							if (node_limit <= 0)
								node_limit = 1;
							if (vtx_cnt > 0 && vtx_cnt <= 65535 && tri_cnt > 0 && tri_cnt <= 0x1FFFFFFF)
							{
								uint32_t vc = (uint32_t)vtx_cnt;
								uint32_t ic = (uint32_t)tri_cnt + 2u;
								uint64_t v_bytes64 = (uint64_t)vc * 68u;
								uint64_t i_bytes64 = (uint64_t)ic * 2u;
								uint32_t v_bytes = (uint32_t)v_bytes64;
								uint32_t i_bytes = (uint32_t)i_bytes64;

								if (v_bytes64 <= loaded.file_data_size && i_bytes64 <= loaded.file_data_size &&
									(uint64_t)vtx_off + v_bytes64 <= loaded.file_data_size &&
									(uint64_t)strip_off + i_bytes64 <= loaded.file_data_size)
								{
									uint32_t v_rel = 0u, i_rel = 0u;
									int alloc_ok = buf_alloc_checked(extra_verts, v_bytes, 4, &v_rel) &&
										buf_alloc_checked(extra_strips, (ic + 2u) * 2u, 4, &i_rel);
									struct forge_pending_ocetags_gpart *ogp =
										(alloc_ok && extra_verts->data && extra_strips->data &&
										 port_tag_profiles_bundle_read_at(b_handle, loaded.file_data_offset + vtx_off, extra_verts->data + v_rel, v_bytes) &&
										 port_tag_profiles_bundle_read_at(b_handle, loaded.file_data_offset + strip_off, extra_strips->data + i_rel, i_bytes))
										? cb_pobj_push_gpart(pobj) : NULL;
									if (ogp)
									{
										uint32_t k;
										for (k = 0; k < vc; k++)
											cb_sanitize_OpenForge_vertex_68(extra_verts->data + v_rel + k * 68u, node_limit);
										for (k = 0; k < ic; k++)
										{
											uint16_t idx_val = read_u16(extra_strips->data + i_rel + k * 2u);
											if (idx_val >= vc)
											{
												uint16_t safe_val = (k > 0) ? read_u16(extra_strips->data + i_rel + (k - 1u) * 2u) : 0u;
												if (safe_val >= vc) safe_val = 0u;
												write_u16(extra_strips->data + i_rel + k * 2u, safe_val);
											}
										}
										write_u16(extra_strips->data + i_rel + ic * 2u, 0xFFFFu);
										write_u16(extra_strips->data + i_rel + (ic + 1u) * 2u, 0xFFFFu);
										ogp->tag_idx = (uint32_t)ti;
										ogp->geom_idx = (uint32_t)g_idx;
										ogp->part_idx = (uint32_t)p_idx;
										ogp->vtx_count = vc;
										ogp->idx_count = ic;
										ogp->extra_vtx_rel_off = v_rel;
										ogp->extra_idx_rel_off = i_rel;
									}
								}
							}
						}
					}
				}
			}
		}
	}

	free(bundle_bytes);
	port_tag_profiles_bundle_close(b_handle);
}

static void cb_vault_rebase_and_link_schema(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	struct tag_bundle_loaded const *loaded,
	uint32_t bundle_data_foff,
	struct tag_schema_definition const *def,
	uint32_t elem_rel_off,
	int32_t elem_count,
	struct cb_vault_bake_tag const *fb_tags,
	int32_t fb_tag_count,
	int depth)
{
	int32_t e;
	struct tag_schema_field const *field;
	uint32_t elem_size;

	if (!out || !out->data || !loaded || !loaded->data || !def || !def->fields ||
		elem_count <= 0 || def->size <= 0 || depth > 24)
		return;

	elem_size = (uint32_t)def->size;
	for (e = 0; e < elem_count; e++)
	{
		uint32_t base_rel_off = elem_rel_off + (uint32_t)e * elem_size;
		uint32_t base_foff = bundle_data_foff + base_rel_off;
		if ((uint64_t)base_rel_off + elem_size > loaded->data_size ||
			(uint64_t)base_foff + elem_size > out->size)
			break;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_rel_off = base_rel_off + (uint32_t)field->offset + (uint32_t)k * fstride;
				uint32_t f_foff = bundle_data_foff + f_rel_off;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && (uint32_t)field->offset + (uint32_t)k * fstride + (uint32_t)sub_def->size <= elem_size)
					{
						cb_vault_rebase_and_link_schema(
							out, tag_data_offset, loaded, bundle_data_foff,
							sub_def, f_rel_off, 1, fb_tags, fb_tag_count, depth + 1);
					}
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 &&
						f_rel_off + 12u <= loaded->data_size && f_foff + 12u <= out->size)
					{
						int32_t cnt = *(int32_t const *)(loaded->data + f_rel_off + 0u);
						uint8_t const *ptr = *(uint8_t *const *)(loaded->data + f_rel_off + 4u);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (cnt > 0 && ptr >= loaded->data &&
							ptr + (uint64_t)(uint32_t)cnt * child_sz <= loaded->data + loaded->data_size)
						{
							uint32_t child_rel = (uint32_t)(ptr - loaded->data);
							write_s32(out->data + f_foff + 0u, cnt);
							write_u32(out->data + f_foff + 4u,
								CE_TAG_BASE_ADDR + (bundle_data_foff + child_rel - tag_data_offset));
							write_u32(out->data + f_foff + 8u, 0u);
							cb_vault_rebase_and_link_schema(
								out, tag_data_offset, loaded, bundle_data_foff,
								child_def, child_rel, cnt, fb_tags, fb_tag_count, depth + 1);
						}
						else
						{
							memset(out->data + f_foff, 0, 12u);
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_rel_off + 20u <= loaded->data_size && f_foff + 20u <= out->size)
					{
						int32_t sz = *(int32_t const *)(loaded->data + f_rel_off + 0u);
						uint8_t const *ptr = *(uint8_t *const *)(loaded->data + f_rel_off + 12u);
						if (sz > 0 && ptr >= loaded->data &&
							ptr + (uint32_t)sz <= loaded->data + loaded->data_size)
						{
							uint32_t td_rel = (uint32_t)(ptr - loaded->data);
							write_s32(out->data + f_foff + 0u, sz);
							write_u32(out->data + f_foff + 4u, 0u);
							write_u32(out->data + f_foff + 8u, 0u);
							write_u32(out->data + f_foff + 12u,
								CE_TAG_BASE_ADDR + (bundle_data_foff + td_rel - tag_data_offset));
							write_u32(out->data + f_foff + 16u, 0u);
						}
						else
						{
							memset(out->data + f_foff, 0, 20u);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_rel_off + 16u <= loaded->data_size && f_foff + 16u <= out->size)
					{
						int32_t b_idx = *(int32_t const *)(loaded->data + f_rel_off + 12u);
						if (b_idx >= 0 && b_idx < fb_tag_count && fb_tags[b_idx].baked_tag_idx >= 0)
						{
							write_u32(out->data + f_foff + 0u, fb_tags[b_idx].fourcc);
							write_u32(out->data + f_foff + 4u, fb_tags[b_idx].baked_name_addr);
							write_s32(out->data + f_foff + 8u, 0);
							write_u32(out->data + f_foff + 12u, fb_tags[b_idx].baked_handle);
						}
						else
						{
							write_u32(out->data + f_foff + 0u, 0xFFFFFFFFu);
							write_u32(out->data + f_foff + 4u, 0u);
							write_s32(out->data + f_foff + 8u, 0);
							write_u32(out->data + f_foff + 12u, 0xFFFFFFFFu);
						}
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_rel_off + 4u <= loaded->data_size && f_foff + 4u <= out->size)
					{
						int32_t b_idx = *(int32_t const *)(loaded->data + f_rel_off);
						if (b_idx >= 0 && b_idx < fb_tag_count && fb_tags[b_idx].baked_tag_idx >= 0)
							write_u32(out->data + f_foff, fb_tags[b_idx].baked_handle);
						else
							write_u32(out->data + f_foff, 0xFFFFFFFFu);
					}
				}
			}
		}
	}
}

static int32_t out_map_bake_vault_bundle(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t orig_vtx_size,
	uint32_t orig_idx_size,
	struct forge_pending_bake_obj const *pobj)
{
	unsigned long bundle_size = 0;
	long b_handle = -1;
	uint8_t header_bytes[TAG_BUNDLE_HEADER_BYTES];
	uint32_t tags_size = 0;
	uint8_t *bundle_bytes = NULL;
	struct tag_bundle_loaded loaded;
	struct cb_vault_bake_tag *fb_tags = NULL;
	uint32_t bundle_data_foff;
	int32_t ti;
	int32_t root_baked_idx = -1;

	if (!out || !out->data || !pobj || pobj->vault_profile_idx < 0 || pobj->vault_tag_idx < 0)
		return -1;
	b_handle = port_tag_profiles_bundle_open(pobj->vault_profile_idx, pobj->vault_tag_idx, &bundle_size);
	if (b_handle < 0 || bundle_size < TAG_BUNDLE_HEADER_BYTES)
	{
		if (b_handle >= 0) port_tag_profiles_bundle_close(b_handle);
		return -1;
	}
	if (!port_tag_profiles_bundle_read_at(b_handle, 0, header_bytes, TAG_BUNDLE_HEADER_BYTES))
	{
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}
	tags_size = tag_bundle_file_data_offset(header_bytes);
	if (!tags_size || tags_size > bundle_size)
	{
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}
	bundle_bytes = (uint8_t *)malloc(tags_size);
	if (!bundle_bytes || !port_tag_profiles_bundle_read_at(b_handle, 0, bundle_bytes, tags_size))
	{
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}
	memset(&loaded, 0, sizeof(loaded));
	if (tag_bundle_load_tags(bundle_bytes, tags_size, (uint32_t)bundle_size, &loaded) != _tag_bundle_status_ok ||
		loaded.tag_count <= 0 || loaded.data_size == 0)
	{
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}

	fb_tags = (struct cb_vault_bake_tag *)calloc((size_t)loaded.tag_count, sizeof(*fb_tags));
	if (!fb_tags)
	{
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}

	bundle_data_foff = buf_alloc(out, loaded.data_size, 16);
	if (!bundle_data_foff || !out->data)
	{
		free(fb_tags);
		free(bundle_bytes);
		port_tag_profiles_bundle_close(b_handle);
		return -1;
	}
	memcpy(out->data + bundle_data_foff, loaded.data, loaded.data_size);

	/* 1. Allocate tag_instances in out for all tags in the bundle */
	for (ti = 0; ti < loaded.tag_count; ti++)
	{
		uint8_t const *ti_rec = loaded.tags + (uint32_t)ti * 32u;
		struct cb_vault_bake_tag *ft = &fb_tags[ti];
		uint32_t name_off = read_u32(ti_rec + 12u);
		char const *tname = (name_off < loaded.names_size)
			? (char const *)(loaded.names + name_off) : "forge\\custom_tag";
		char alloc_name[256];

		ft->fourcc = read_u32(ti_rec + 0u);
		ft->p0 = read_u32(ti_rec + 4u);
		ft->p1 = read_u32(ti_rec + 8u);
		ft->root_off = read_u32(ti_rec + 16u);
		ft->root_sz = read_u32(ti_rec + 20u);
		ft->def_foff = bundle_data_foff + ft->root_off;
		snprintf(ft->name, sizeof(ft->name), "%s", tname);

		if (ft->fourcc == 'scex')
		{
			ft->p0 = 'shdr';
			ft->p1 = 0xFFFFFFFFu;
		}
		if (ti > 0 && out_map_find_tag(out, tag_data_offset, ft->fourcc, ft->name) >= 0)
		{
			snprintf(alloc_name, sizeof(alloc_name), "%.220s__fb%d_%d",
				ft->name, (int)pobj->vault_profile_idx, (int)pobj->vault_tag_idx);
		}
		else
		{
			snprintf(alloc_name, sizeof(alloc_name), "%s", ft->name);
		}

		ft->baked_tag_idx = out_map_alloc_tag_instance(
			out, tag_data_offset, scnr_off,
			ft->fourcc, ft->p0, ft->p1,
			alloc_name, ft->def_foff, 0u,
			&ft->baked_handle, &ft->baked_name_addr);
	}

	/* 2. Rebase all tag_blocks and tag_data to CE_TAG_BASE_ADDR and link all tag_references */
	for (ti = 0; ti < loaded.tag_count; ti++)
	{
		struct cb_vault_bake_tag *ft = &fb_tags[ti];
		struct tag_schema_group const *sgrp = forge_schema_group_get(ft->fourcc);
		if (ft->baked_tag_idx < 0 || !sgrp || !sgrp->definition)
			continue;
		cb_vault_rebase_and_link_schema(
			out, tag_data_offset, &loaded, bundle_data_foff,
			sgrp->definition, ft->root_off, 1, fb_tags, loaded.tag_count, 0);
	}

	/* 3. Post-process mod2 geometry offsets, bitm pixels, snd! samples, shader types, and vehicle seats */
	for (ti = 0; ti < loaded.tag_count; ti++)
	{
		struct cb_vault_bake_tag *ft = &fb_tags[ti];
		uint32_t def_foff = ft->def_foff;
		if (ft->baked_tag_idx < 0 || def_foff + ft->root_sz > out->size)
			continue;

		if (ft->fourcc == 'mod2' && ft->root_sz >= 0xE8u)
		{
			uint32_t mod2_flags = read_u32(out->data + def_foff + 0x00u);
			int local_nodes = (mod2_flags & 2u) != 0;
			int32_t mnode_cnt = read_s32(out->data + def_foff + 0xB8u);
			int32_t geom_cnt = read_s32(out->data + def_foff + 0xD0u);
			uint32_t geom_addr = read_u32(out->data + def_foff + 0xD4u);
			int32_t shdr_cnt = read_s32(out->data + def_foff + 0xDCu);
			int32_t g_idx;

			if (geom_cnt > 0 && geom_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t geom_base = tag_data_offset + (geom_addr - CE_TAG_BASE_ADDR);
				for (g_idx = 0; g_idx < geom_cnt; g_idx++)
				{
					uint32_t g_foff = geom_base + (uint32_t)g_idx * 48u;
					int32_t part_cnt, p_idx;
					uint32_t part_addr, part_base;

					if (g_foff + 48u > out->size)
						break;
					part_cnt = read_s32(out->data + g_foff + 0x24u);
					part_addr = read_u32(out->data + g_foff + 0x28u);
					if (part_cnt <= 0 || part_addr < CE_TAG_BASE_ADDR)
						continue;
					part_base = tag_data_offset + (part_addr - CE_TAG_BASE_ADDR);
					for (p_idx = 0; p_idx < part_cnt; p_idx++)
					{
						uint32_t p_foff = part_base + (uint32_t)p_idx * 132u;
						int16_t s_idx, cp_node, cs_node;
						int8_t prev_p, next_p;
						int gp_i;

						if (p_foff + 132u > out->size)
							break;
						s_idx = read_s16(out->data + p_foff + 0x04u);
						if (s_idx < 0 || (shdr_cnt > 0 && s_idx >= shdr_cnt))
							write_s16(out->data + p_foff + 0x04u, 0);
						prev_p = (int8_t)out->data[p_foff + 0x06u];
						next_p = (int8_t)out->data[p_foff + 0x07u];
						if (prev_p < -1 || prev_p >= part_cnt)
							out->data[p_foff + 0x06u] = 0xFFu;
						if (next_p < -1 || next_p >= part_cnt)
							out->data[p_foff + 0x07u] = 0xFFu;
						cp_node = read_s16(out->data + p_foff + 0x08u);
						cs_node = read_s16(out->data + p_foff + 0x0Au);
						if (cp_node < 0 || (mnode_cnt > 0 && cp_node >= mnode_cnt))
							write_s16(out->data + p_foff + 0x08u, 0);
						if (cs_node < 0 || (mnode_cnt > 0 && cs_node >= mnode_cnt))
							write_s16(out->data + p_foff + 0x0Au, 0);
						if (local_nodes)
						{
							uint8_t lnc = out->data[p_foff + 0x6Bu];
							uint8_t ni;
							if (lnc == 0 || lnc > 22)
							{
								lnc = 1;
								out->data[p_foff + 0x6Bu] = 1;
								out->data[p_foff + 0x6Cu] = 0;
							}
							for (ni = 0; ni < lnc; ni++)
							{
								if (mnode_cnt > 0 && out->data[p_foff + 0x6Cu + ni] >= (uint8_t)mnode_cnt)
									out->data[p_foff + 0x6Cu + ni] = 0;
							}
						}
						memset(out->data + p_foff + 0x20u, 0, 36u);

						for (gp_i = 0; gp_i < pobj->ocetags_gpart_count; gp_i++)
						{
							struct forge_pending_ocetags_gpart const *ogp = &pobj->ocetags_gparts[gp_i];
							if (ogp->tag_idx == (uint32_t)ti &&
								ogp->geom_idx == (uint32_t)g_idx &&
								ogp->part_idx == (uint32_t)p_idx)
							{
								write_s16(out->data + p_foff + 0x44u, 1);
								write_s32(out->data + p_foff + 0x48u,
									(int32_t)(ogp->idx_count >= 2u ? (ogp->idx_count - 2u) : 1u));
								write_u32(out->data + p_foff + 0x4Cu, orig_idx_size + ogp->extra_idx_rel_off);
								write_u32(out->data + p_foff + 0x50u, orig_idx_size + ogp->extra_idx_rel_off);
								write_s16(out->data + p_foff + 0x54u, 4);
								write_s32(out->data + p_foff + 0x58u, (int32_t)ogp->vtx_count);
								write_u32(out->data + p_foff + 0x5Cu, 0u);
								write_u32(out->data + p_foff + 0x60u, orig_vtx_size + ogp->extra_vtx_rel_off);
								write_u32(out->data + p_foff + 0x64u, orig_vtx_size + ogp->extra_vtx_rel_off);
								break;
							}
						}
					}
				}
			}
		}
		else if (ft->fourcc == 'bitm' && ft->root_sz >= 0x6Cu)
		{
			uint16_t bgrp_flags = read_u16(out->data + def_foff + 0x06u);
			int32_t b_cnt = read_s32(out->data + def_foff + 0x60u);
			uint32_t b_addr = read_u32(out->data + def_foff + 0x64u);
			int32_t b_i;

			/* Clear BITMAP_HALF_HUD_SCALE_BIT | BITMAP_FORCE_HUD_HIGH_RESOLUTION_SCALE_BIT so HUD scales are not halved twice */
			write_u16(out->data + def_foff + 0x06u, (uint16_t)(bgrp_flags & ~0x0090u));
			memset(out->data + def_foff + 0x1Cu, 0, 20u);

			if (b_cnt > 0 && b_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t b_base = tag_data_offset + (b_addr - CE_TAG_BASE_ADDR);
				for (b_i = 0; b_i < b_cnt; b_i++)
				{
					uint32_t bd_foff = b_base + (uint32_t)b_i * 48u;
					uint16_t bd_flags;
					uint32_t pix_off, pix_sz;

					if (bd_foff + 48u > out->size)
						break;
					bd_flags = read_u16(out->data + bd_foff + 0x0Eu);
					pix_off = read_u32(out->data + bd_foff + 0x18u);
					pix_sz = read_u32(out->data + bd_foff + 0x1Cu);
					bd_flags = (uint16_t)((bd_flags & ~0x0100u) | 0x0080u);
					write_u16(out->data + bd_foff + 0x0Eu, bd_flags);
					write_u32(out->data + bd_foff + 0x20u, ft->baked_handle);
					write_u32(out->data + bd_foff + 0x24u, 0xFFFFFFFFu);
					write_u32(out->data + bd_foff + 0x28u, 0u);
					write_u32(out->data + bd_foff + 0x2Cu, 0u);

					if (pix_sz > 0 && (uint64_t)pix_off + pix_sz <= loaded.file_data_size)
					{
						uint8_t *tmp_pix = (uint8_t *)malloc(pix_sz);
						if (tmp_pix && port_tag_profiles_bundle_read_at(b_handle, loaded.file_data_offset + pix_off, tmp_pix, pix_sz))
						{
							write_u32(out->data + bd_foff + 0x18u, 0u);
							cb_alloc_deferred_media(tmp_pix, pix_sz, 32, bd_foff + 0x18u);
						}
						free(tmp_pix);
					}
					else
					{
						write_u32(out->data + bd_foff + 0x18u, 0u);
						write_u32(out->data + bd_foff + 0x1Cu, 0u);
					}
				}
			}
		}
		else if (ft->fourcc == 'snd!' && ft->root_sz >= 0xA4u)
		{
			int32_t pr_cnt = read_s32(out->data + def_foff + 0x98u);
			uint32_t pr_addr = read_u32(out->data + def_foff + 0x9Cu);
			int32_t pr_i;

			write_u32(out->data + def_foff + 0x70u, 0xFFFFFFFFu);
			write_u32(out->data + def_foff + 0x74u, 0u);
			write_u32(out->data + def_foff + 0x78u, 0u);
			write_u32(out->data + def_foff + 0x7Cu, 0xFFFFFFFFu);
			write_s16(out->data + def_foff + 0x80u, 0);

			if (pr_cnt > 0 && pr_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t pr_base = tag_data_offset + (pr_addr - CE_TAG_BASE_ADDR);
				for (pr_i = 0; pr_i < pr_cnt; pr_i++)
				{
					uint32_t pr_foff = pr_base + (uint32_t)pr_i * 72u;
					int32_t pm_cnt, pm_i;
					uint32_t pm_addr, pm_base;

					if (pr_foff + 72u > out->size)
						break;
					pm_cnt = read_s32(out->data + pr_foff + 0x3Cu);
					pm_addr = read_u32(out->data + pr_foff + 0x40u);
					if (pm_cnt <= 0 || pm_addr < CE_TAG_BASE_ADDR)
						continue;
					pm_base = tag_data_offset + (pm_addr - CE_TAG_BASE_ADDR);
					for (pm_i = 0; pm_i < pm_cnt; pm_i++)
					{
						uint32_t pm_foff = pm_base + (uint32_t)pm_i * 124u;
						int32_t smp_sz;
						uint32_t smp_off;

						if (pm_foff + 124u > out->size)
							break;
						smp_sz = read_s32(out->data + pm_foff + 0x40u);
						smp_off = read_u32(out->data + pm_foff + 0x48u);
						write_u32(out->data + pm_foff + 0x2Cu, 0xFFFFFFFFu);
						write_u32(out->data + pm_foff + 0x30u, 0u);
						write_u32(out->data + pm_foff + 0x34u, ft->baked_handle);
						write_u32(out->data + pm_foff + 0x3Cu, ft->baked_handle);

						if (smp_sz > 0 && (uint64_t)smp_off + (uint32_t)smp_sz <= loaded.file_data_size)
						{
							uint8_t *tmp_snd = (uint8_t *)malloc((uint32_t)smp_sz);
							if (tmp_snd && port_tag_profiles_bundle_read_at(
								b_handle, loaded.file_data_offset + smp_off, tmp_snd, (uint32_t)smp_sz))
							{
								write_s32(out->data + pm_foff + 0x40u, smp_sz);
								write_u32(out->data + pm_foff + 0x44u, 0u);
								write_u32(out->data + pm_foff + 0x48u, 0u);
								write_u32(out->data + pm_foff + 0x4Cu, 0u);
								write_u32(out->data + pm_foff + 0x50u, 0u);
								cb_alloc_deferred_media(tmp_snd, (uint32_t)smp_sz, 16, pm_foff + 0x48u);
							}
							free(tmp_snd);
						}
						else
						{
							memset(out->data + pm_foff + 0x40u, 0, 20u);
						}
					}
				}
			}
		}
		else if (ft->fourcc == 'swat' && ft->root_sz >= 0x28u)
			write_u16(out->data + def_foff + 0x24u, 8u);
		else if (ft->fourcc == 'sgla' && ft->root_sz >= 0x28u)
			write_u16(out->data + def_foff + 0x24u, 9u);
		else if (ft->fourcc == 'smet' && ft->root_sz >= 0x28u)
			write_u16(out->data + def_foff + 0x24u, 10u);
		else if (ft->fourcc == 'spla' && ft->root_sz >= 0x28u)
			write_u16(out->data + def_foff + 0x24u, 11u);
		else if (ft->fourcc == 'ligh' && ft->root_sz >= 0x58u)
		{
			uint32_t flags = read_u32(out->data + def_foff + 0x00u);
			float rad = read_f32(out->data + def_foff + 0x04u);
			write_u32(out->data + def_foff + 0x00u, flags | 0x01u);
			if (rad < 4.5f)
				write_f32(out->data + def_foff + 0x04u, 4.5f);
		}
		else if ((ft->fourcc == 'scen' || ft->fourcc == 'lifi' || ft->fourcc == 'mach') && ft->root_sz >= 0x17Cu) { if (read_f32(out->data + def_foff + 0x04u) < 1.5f) write_f32(out->data + def_foff + 0x04u, 1.5f); if (read_f32(out->data + def_foff + 0x104u) < 8.0f) write_f32(out->data + def_foff + 0x104u, 8.0f); } else if (0)
		{
			if (read_f32(out->data + def_foff + 0x04u) < 0.45f)
				write_f32(out->data + def_foff + 0x04u, 0.45f);
			if (read_f32(out->data + def_foff + 0x104u) < 1.5f)
				write_f32(out->data + def_foff + 0x104u, 1.5f);
		}
		else if (ft->fourcc == 'vehi' && ft->root_sz >= 0x3F0u)
		{
			cb_patch_baked_vehicle_for_driving(out, tag_data_offset, def_foff, ft->root_sz, ft->name);
		}
	}

	root_baked_idx = fb_tags[0].baked_tag_idx;
	free(fb_tags);
	free(bundle_bytes);
	port_tag_profiles_bundle_close(b_handle);
	return root_baked_idx;
}

static int cb_xbox_map_contains_tag_fast(
	char const *cand_path,
	uint32_t group_tag,
	char const *tag_path)
{
	FILE *f;
	uint8_t hdr[0x800];
	long fsz;
	uint32_t tag_data_off, tag_data_sz;
	uint8_t *tag_buf;
	uint32_t inst_addr, base_addr, inst_off;
	int32_t tag_count, i;
	int found = 0;

	f = fopen(cand_path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (fsz = ftell(f)) < 0x800L ||
		fseek(f, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
	{
		fclose(f);
		return 0;
	}
	if (read_u32(hdr) != CACHE_HEADER_SIGNATURE || read_s32(hdr + 0x04) != CACHE_VERSION_XBOX)
	{
		fclose(f);
		return 0;
	}
	tag_data_off = read_u32(hdr + 0x10);
	tag_data_sz = read_u32(hdr + 0x14);
	if ((uint64_t)tag_data_off + (uint64_t)tag_data_sz > (uint64_t)fsz)
	{
		struct forge_source_map xmap;
		fclose(f);
		if (!forge_source_map_open(cand_path, &xmap))
			return 0;
		found = (xmap.version == CACHE_VERSION_XBOX && src_map_find_tag_or_variant(&xmap, group_tag, tag_path) >= 0);
		forge_source_map_close(&xmap);
		return found;
	}
	if (tag_data_sz < 0x28u || tag_data_sz > 64u * 1024u * 1024u)
	{
		fclose(f);
		return 0;
	}
	tag_buf = (uint8_t *)malloc(tag_data_sz);
	if (!tag_buf)
	{
		fclose(f);
		return 0;
	}
	if (fseek(f, (long)tag_data_off, SEEK_SET) != 0 || fread(tag_buf, 1, tag_data_sz, f) != tag_data_sz)
	{
		free(tag_buf);
		fclose(f);
		return 0;
	}
	fclose(f);

	inst_addr = read_u32(tag_buf + 0x00);
	tag_count = read_s32(tag_buf + 0x0C);
	base_addr = (inst_addr >= 0x24u) ? (inst_addr - 0x24u) : XBOX_TAG_BASE_ADDR;
	inst_off = inst_addr - base_addr;
	if (tag_count > 0 && tag_count <= 65535 && inst_off + (uint32_t)tag_count * 32u <= tag_data_sz)
	{
		for (i = 0; i < tag_count; i++)
		{
			uint8_t const *inst = tag_buf + inst_off + (uint32_t)i * 32u;
			uint32_t grp = read_u32(inst + 0x00);
			uint32_t naddr = read_u32(inst + 0x10);
			if (forge_groups_compatible(grp, group_tag) && naddr >= base_addr && (naddr - base_addr) < tag_data_sz)
			{
				char const *nm = (char const *)(tag_buf + (naddr - base_addr));
				if (_stricmp(nm, tag_path) == 0)
				{
					found = 1;
					break;
				}
			}
		}
	}
	free(tag_buf);
	return found;
}

static int cb_find_xbox_donor_map_for_tag(
	uint32_t group_tag,
	char const *tag_path,
	char *out_map_path,
	size_t out_map_path_sz)
{
	static char const *const map_files[] = {
		"a10.map", "a30.map", "a50.map", "b30.map", "b40.map",
		"c10.map", "c20.map", "c40.map", "d20.map", "d40.map",
		"beavercreek.map", "boardingaction.map", "bloodgulch.map",
		"carousel.map", "chillout.map", "damnation.map", "hangemhigh.map",
		"longest.map", "prisoner.map", "putput.map", "ratrace.map",
		"sidewinder.map", "wizard.map"
	};
	static char const *const map_dirs[] = {
		"maps",
		"assets/maps",
		"../assets/maps"
	};
	size_t m, d;

	if (!tag_path || !tag_path[0] || !out_map_path || out_map_path_sz == 0)
		return 0;
	out_map_path[0] = '\0';

	/* 1. Check .fxtg compressed Xbox tag bundles in OpenForge/custom_tags/ */
	{
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA("OpenForge/custom_tags/*.fxtg", &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				{
					char fxtg_path[512];
					FILE *fp;
					snprintf(fxtg_path, sizeof(fxtg_path), "OpenForge/custom_tags/%s", fd.cFileName);
					fp = fopen(fxtg_path, "rb");
					if (fp)
					{
						uint8_t fhdr[304];
						if (fread(fhdr, 1, sizeof(fhdr), fp) == sizeof(fhdr) &&
							memcmp(fhdr, "FXTG", 4) == 0 && read_u32(fhdr + 4) == 1u)
						{
							uint32_t fgrp = read_u32(fhdr + 8);
							char const *fpath;
							uint32_t uncomp_sz = read_u32(fhdr + 296);
							uint32_t comp_sz = read_u32(fhdr + 300);
							fhdr[295] = '\0';
							fpath = (char const *)(fhdr + 12);
							if (forge_groups_compatible(fgrp, group_tag) &&
								_stricmp(fpath, tag_path) == 0 &&
								uncomp_sz >= 0x800u && uncomp_sz <= 512u * 1024u * 1024u &&
								comp_sz > 0u && comp_sz <= 512u * 1024u * 1024u)
							{
								uint8_t *cbuf = (uint8_t *)malloc(comp_sz);
								uint8_t *ubuf = (uint8_t *)malloc(uncomp_sz);
								uLongf dst_len = (uLongf)uncomp_sz;
								size_t got_len = 0;
								if (cbuf && ubuf &&
									fread(cbuf, 1, comp_sz, fp) == comp_sz &&
									of_zlib_decompress_bounded(cbuf, comp_sz, ubuf, (size_t)dst_len, &got_len, (size_t)uncomp_sz, OF_IO_MAX_RATIO_DEFAULT) &&
									got_len == (size_t)uncomp_sz)
								{
									char tmp_donor[512];
									FILE *df;
									char const *sr = openforge_shared_root();
									char xc_dir[512];
									if (_stricmp(sr, "OpenForge") == 0)
									{
										FORGE_MKDIR("OpenForge/cached_tags");
										snprintf(xc_dir, sizeof(xc_dir), "OpenForge/cached_tags/xbox_cache");
									}
									else
									{
										FORGE_MKDIR(sr);
										snprintf(xc_dir, sizeof(xc_dir), "%s/xbox_cache", sr);
									}
									FORGE_MKDIR(xc_dir);
									snprintf(tmp_donor, sizeof(tmp_donor),
										"%s/_fxtg_bake_donor.map", xc_dir);
									df = fopen(tmp_donor, "wb");
									if (df)
									{
										fwrite(ubuf, 1, uncomp_sz, df);
										fclose(df);
										snprintf(out_map_path, out_map_path_sz, "%s", tmp_donor);
										free(cbuf);
										free(ubuf);
										fclose(fp);
										FindClose(h);
										return 1;
									}
								}
								free(cbuf);
								free(ubuf);
							}
						}
						fclose(fp);
					}
				}
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
	}

	/* 1b. Consult cross-map catalog (Xbox v5, CE v609, PC v7, MCC v13 across maps/, custom_maps/, mcc_maps/) */
	{
		int si;
		if (!openforge_stock_index_ready())
			openforge_stock_index_scan(0);
		si = openforge_stock_index_find(group_tag, tag_path);
		if (si >= 0)
		{
			struct openforge_stock_entry const *se = openforge_stock_index_get(si);
			if (se && se->source_file[0])
			{
				snprintf(out_map_path, out_map_path_sz, "%s", se->source_file);
				return 1;
			}
		}
	}

	for (d = 0; d < sizeof(map_dirs) / sizeof(map_dirs[0]); d++)
	{
		for (m = 0; m < sizeof(map_files) / sizeof(map_files[0]); m++)
		{
			char cand[512];

			snprintf(cand, sizeof(cand), "%s/%s", map_dirs[d], map_files[m]);
			if (cb_xbox_map_contains_tag_fast(cand, group_tag, tag_path))
			{
				snprintf(out_map_path, out_map_path_sz, "%s", cand);
				return 1;
			}
		}
	}
	return 0;
}

static real_vector3d cb_uncompress_int32_to_real_vector3d(uint32_t compressed)
{
	real_vector3d v;
	float value = (float)(int32_t)(compressed << 21);

	v.i = (value * (1.0f / 1048576.0f) + 1.0f) * (1.0f / 2047.0f);
	compressed >>= 11;
	value = (float)(int32_t)(compressed << 21);
	v.j = (value * (1.0f / 1048576.0f) + 1.0f) * (1.0f / 2047.0f);
	compressed >>= 11;
	value = (float)(int32_t)(compressed << 22);
	v.k = (value * (1.0f / 2097152.0f) + 1.0f) * (1.0f / 1023.0f);
	return v;
}

#include "openforge_xbox_to_ce.h"
#include "openforge_baker.h"

static void cb_uncompress_xbox_model_vertex(uint8_t const *src32, uint8_t *dst68, int32_t node_limit)
{
	openforge_uncompress_xbox_model_vertex(src32, dst68, node_limit);
}

void openforge_uncompress_xbox_model_vertex(uint8_t const *src32, uint8_t *dst68, int32_t node_limit)
{
	real_vector3d v;
	int16_t u_s16, v_s16, w_s16;
	int16_t n0, n1;
	float w0, w1;

	memset(dst68, 0, 68u);
	memcpy(dst68 + 0x00u, src32 + 0x00u, 12u); /* position (3 floats) */

	v = cb_uncompress_int32_to_real_vector3d(read_u32(src32 + 0x0Cu));
	write_f32(dst68 + 0x0Cu, PIN(v.i, -1.0f, 1.0f));
	write_f32(dst68 + 0x10u, PIN(v.j, -1.0f, 1.0f));
	write_f32(dst68 + 0x14u, PIN(v.k, -1.0f, 1.0f));

	v = cb_uncompress_int32_to_real_vector3d(read_u32(src32 + 0x10u));
	write_f32(dst68 + 0x18u, PIN(v.i, -1.0f, 1.0f));
	write_f32(dst68 + 0x1Cu, PIN(v.j, -1.0f, 1.0f));
	write_f32(dst68 + 0x20u, PIN(v.k, -1.0f, 1.0f));

	v = cb_uncompress_int32_to_real_vector3d(read_u32(src32 + 0x14u));
	write_f32(dst68 + 0x24u, PIN(v.i, -1.0f, 1.0f));
	write_f32(dst68 + 0x28u, PIN(v.j, -1.0f, 1.0f));
	write_f32(dst68 + 0x2Cu, PIN(v.k, -1.0f, 1.0f));

	u_s16 = read_s16(src32 + 0x18u);
	v_s16 = read_s16(src32 + 0x1Au);
	write_f32(dst68 + 0x30u, ((float)u_s16 * 2.0f + 1.0f) / 65535.0f);
	write_f32(dst68 + 0x34u, ((float)v_s16 * 2.0f + 1.0f) / 65535.0f);

	if (node_limit <= 0) node_limit = 1;
	n0 = (int16_t)(src32[0x1Cu] / 3u);
	n1 = (int16_t)(src32[0x1Du] / 3u);
	if (n0 < 0 || n0 >= node_limit) n0 = 0;
	if (n1 < 0 || n1 >= node_limit) n1 = 0;
	write_s16(dst68 + 0x38u, n0);
	write_s16(dst68 + 0x3Au, n1);

	w_s16 = read_s16(src32 + 0x1Eu);
	w0 = ((float)w_s16 * 2.0f + 1.0f) / 65535.0f;
	w0 = PIN(w0, 0.0f, 1.0f);
	w1 = 1.0f - w0;
	write_f32(dst68 + 0x3Cu, w0);
	write_f32(dst68 + 0x40u, w1);
}

static void cb_prescan_xbox_models(
	struct forge_source_map const *xmap,
	int32_t root_tag_idx,
	struct forge_pending_bake_obj *pobj,
	struct forge_byte_buf *extra_verts,
	struct forge_byte_buf *extra_strips)
{
	uint8_t *visited;
	int32_t *queue;
	int q_head = 0, q_tail = 0, q_cap = 8192;

	if (!xmap || root_tag_idx < 0 || root_tag_idx >= xmap->tag_count)
		return;
	visited = (uint8_t *)calloc((size_t)xmap->tag_count, 1u);
	queue = (int32_t *)malloc((size_t)q_cap * sizeof(int32_t));
	if (!visited || !queue)
	{
		free(visited);
		free(queue);
		return;
	}
	visited[root_tag_idx] = 1;
	queue[q_tail++] = root_tag_idx;

	while (q_head < q_tail)
	{
		int32_t tidx = queue[q_head++];
		uint8_t const *inst = src_tag_instance(xmap, tidx);
		uint32_t fourcc, daddr;
		struct tag_schema_group const *sgrp;

		if (!inst) continue;
		fourcc = read_u32(inst + 0x00u);
		daddr = read_u32(inst + 0x14u);
		if (daddr < xmap->tag_base_addr || daddr >= xmap->tag_base_addr + xmap->tag_data_size)
			continue;

		if (fourcc == 'mode' || fourcc == 'mod2')
		{
			uint32_t m_foff = xmap->tag_data_offset + (daddr - xmap->tag_base_addr);
			if (m_foff + 0xE8u <= xmap->file_size)
			{
				int is_local = (fourcc == 'mod2') && ((read_u32(xmap->data + m_foff + 0x00u) & 2u) != 0);
				int32_t node_cnt = read_s32(xmap->data + m_foff + 0xB8u);
				int32_t geom_cnt = read_s32(xmap->data + m_foff + 0xD0u);
				uint32_t geom_addr = read_u32(xmap->data + m_foff + 0xD4u);
				int g_idx;

				if (node_cnt <= 0) node_cnt = 1;
				if (geom_cnt > 0 && geom_cnt <= 64 && geom_addr >= xmap->tag_base_addr &&
					(geom_addr - xmap->tag_base_addr) + (uint32_t)geom_cnt * 48u <= xmap->tag_data_size)
				{
					uint32_t g_base = xmap->tag_data_offset + (geom_addr - xmap->tag_base_addr);
					for (g_idx = 0; g_idx < geom_cnt; g_idx++)
					{
						uint32_t g_foff = g_base + (uint32_t)g_idx * 48u;
						int32_t part_cnt = read_s32(xmap->data + g_foff + 36u);
						uint32_t part_addr = read_u32(xmap->data + g_foff + 40u);
						int p_idx;
						uint32_t part_stride = (fourcc == 'mod2') ? 132u : 104u;
						if (part_cnt <= 0 || part_cnt > 64 || part_addr < xmap->tag_base_addr ||
							(part_addr - xmap->tag_base_addr) + (uint32_t)part_cnt * part_stride > xmap->tag_data_size)
							continue;
						for (p_idx = 0; p_idx < part_cnt; p_idx++)
						{
							uint32_t p_foff = xmap->tag_data_offset + (part_addr - xmap->tag_base_addr) + (uint32_t)p_idx * part_stride;
							int16_t tri_type = read_s16(xmap->data + p_foff + 68u);
							int32_t tri_cnt = read_s32(xmap->data + p_foff + 72u);
							uint32_t tb_hw_addr = read_u32(xmap->data + p_foff + 80u);
							int16_t vtx_type = read_s16(xmap->data + p_foff + 84u);
							int32_t vtx_cnt = read_s32(xmap->data + p_foff + 88u);
							uint32_t vb_hw_addr = read_u32(xmap->data + p_foff + 100u);
							uint32_t vtx_stride = (fourcc == 'mod2' || vtx_type != 5) ? 68u : 32u;

							if (fourcc == 'mod2')
							{
								uint32_t tri_off = read_u32(xmap->data + p_foff + 0x4Cu);
								uint32_t vtx_off = read_u32(xmap->data + p_foff + 0x64u);
								uint8_t lnc = xmap->data[p_foff + 0x6Bu];
								int32_t vnode_lim = (is_local && lnc > 0 && lnc <= 22) ? (int32_t)lnc : node_cnt;
								uint32_t i_file_off = xmap->model_vertex_data_offset + xmap->model_index_data_offset + tri_off;
								uint32_t v_file_off = xmap->model_vertex_data_offset + vtx_off;
								uint32_t ic = (tri_cnt > 0) ? ((uint32_t)tri_cnt + 2u) : 0u;
								if (tri_type == 1 && tri_cnt > 0 && tri_cnt <= 0x1FFFFFFF &&
									vtx_cnt >= 3 && vtx_cnt <= 65535 &&
									xmap->model_vertex_data_offset > 0 &&
									(uint64_t)v_file_off + (uint64_t)vtx_cnt * 68u <= xmap->file_size &&
									(uint64_t)xmap->model_vertex_data_offset + (uint64_t)xmap->model_index_data_offset + (uint64_t)tri_off + (uint64_t)ic * 2u <= xmap->file_size)
								{
									uint32_t v_rel = 0u, i_rel = 0u;
									int alloc_ok = buf_alloc_checked(extra_verts, (uint32_t)vtx_cnt * 68u, 4, &v_rel) &&
										buf_alloc_checked(extra_strips, (ic + 2u) * 2u, 4, &i_rel);
									struct forge_pending_ocetags_gpart *ogp =
										(alloc_ok && extra_verts->data && extra_strips->data) ? cb_pobj_push_gpart(pobj) : NULL;
									if (ogp)
									{
										int32_t vi;
										uint32_t k;
										for (vi = 0; vi < vtx_cnt; vi++)
										{
											uint8_t *vdst = extra_verts->data + v_rel + (uint32_t)vi * 68u;
											memcpy(vdst, xmap->data + v_file_off + (uint32_t)vi * 68u, 68u);
											cb_sanitize_OpenForge_vertex_68(vdst, vnode_lim);
										}
										memcpy(extra_strips->data + i_rel, xmap->data + i_file_off, ic * 2u);
										while (ic > 3u && read_u16(extra_strips->data + i_rel + (ic - 1u) * 2u) >= (uint32_t)vtx_cnt)
											ic--;
										for (k = 0; k < ic; k++)
										{
											uint16_t idx_val = read_u16(extra_strips->data + i_rel + k * 2u);
											if (idx_val >= (uint32_t)vtx_cnt)
											{
												uint16_t safe_val = (k > 0) ? read_u16(extra_strips->data + i_rel + (k - 1u) * 2u) : 0u;
												if (safe_val >= (uint32_t)vtx_cnt) safe_val = 0u;
												write_u16(extra_strips->data + i_rel + k * 2u, safe_val);
											}
										}
										write_u16(extra_strips->data + i_rel + ic * 2u, 0xFFFFu);
										write_u16(extra_strips->data + i_rel + (ic + 1u) * 2u, 0xFFFFu);
										ogp->tag_idx = (uint32_t)tidx;
										ogp->geom_idx = (uint32_t)g_idx;
										ogp->part_idx = (uint32_t)p_idx;
										ogp->vtx_count = (uint32_t)vtx_cnt;
										ogp->idx_count = ic;
										ogp->extra_vtx_rel_off = v_rel;
										ogp->extra_idx_rel_off = i_rel;
									}
								}
								continue;
							}

							if (tri_type == 1 && tri_cnt > 0 && tri_cnt <= 0x1FFFFFFF &&
								vtx_cnt >= 3 && vtx_cnt <= 65535 &&
								tb_hw_addr >= xmap->tag_base_addr && vb_hw_addr >= xmap->tag_base_addr &&
								(tb_hw_addr - xmap->tag_base_addr) + 12u <= xmap->tag_data_size &&
								(vb_hw_addr - xmap->tag_base_addr) + 12u <= xmap->tag_data_size)
							{
								uint32_t tb_hdr_foff = xmap->tag_data_offset + (tb_hw_addr - xmap->tag_base_addr);
								uint32_t vb_hdr_foff = xmap->tag_data_offset + (vb_hw_addr - xmap->tag_base_addr);
								uint32_t ib_data_addr = read_u32(xmap->data + tb_hdr_foff + 4u);
								uint32_t vb_data_addr = read_u32(xmap->data + vb_hdr_foff + 4u);
								if (ib_data_addr >= xmap->tag_base_addr && vb_data_addr >= xmap->tag_base_addr)
								{
									uint32_t i_file_off = xmap->tag_data_offset + (ib_data_addr - xmap->tag_base_addr);
									uint32_t v_file_off = xmap->tag_data_offset + (vb_data_addr - xmap->tag_base_addr);
									uint32_t ic = (uint32_t)tri_cnt + 2u;

									if ((uint64_t)v_file_off + (uint64_t)vtx_cnt * vtx_stride <= xmap->file_size &&
										(uint64_t)i_file_off + (uint64_t)ic * 2u <= xmap->file_size)
									{
										uint32_t v_rel = 0u, i_rel = 0u;
										int alloc_ok = buf_alloc_checked(extra_verts, (uint32_t)vtx_cnt * 68u, 4, &v_rel) &&
											buf_alloc_checked(extra_strips, (ic + 2u) * 2u, 4, &i_rel);
										struct forge_pending_ocetags_gpart *ogp =
											(alloc_ok && extra_verts->data && extra_strips->data) ? cb_pobj_push_gpart(pobj) : NULL;
										if (ogp)
										{
											int32_t vi;
											uint32_t k;
											for (vi = 0; vi < vtx_cnt; vi++)
											{
												uint8_t const *vsrc = xmap->data + v_file_off + (uint32_t)vi * vtx_stride;
												uint8_t *vdst = extra_verts->data + v_rel + (uint32_t)vi * 68u;
												if (vtx_stride == 32u)
													cb_uncompress_xbox_model_vertex(vsrc, vdst, node_cnt);
												else
												{
													memcpy(vdst, vsrc, 68u);
													cb_sanitize_OpenForge_vertex_68(vdst, node_cnt);
												}
											}
											memcpy(extra_strips->data + i_rel, xmap->data + i_file_off, ic * 2u);
											while (ic > 3u && read_u16(extra_strips->data + i_rel + (ic - 1u) * 2u) >= (uint32_t)vtx_cnt)
												ic--;
											for (k = 0; k < ic; k++)
											{
												uint16_t idx_val = read_u16(extra_strips->data + i_rel + k * 2u);
												if (idx_val >= (uint32_t)vtx_cnt)
												{
													uint16_t safe_val = (k > 0) ? read_u16(extra_strips->data + i_rel + (k - 1u) * 2u) : 0u;
													if (safe_val >= (uint32_t)vtx_cnt) safe_val = 0u;
													write_u16(extra_strips->data + i_rel + k * 2u, safe_val);
												}
											}
											write_u16(extra_strips->data + i_rel + ic * 2u, 0xFFFFu);
											write_u16(extra_strips->data + i_rel + (ic + 1u) * 2u, 0xFFFFu);
											ogp->tag_idx = (uint32_t)tidx;
											ogp->geom_idx = (uint32_t)g_idx;
											ogp->part_idx = (uint32_t)p_idx;
											ogp->vtx_count = (uint32_t)vtx_cnt;
											ogp->idx_count = ic;
											ogp->extra_vtx_rel_off = v_rel;
											ogp->extra_idx_rel_off = i_rel;
										}
									}
								}
							}
						}
					}
				}
			}
		}

		/* Walk schema references in this tag to discover all dependent tags */
		sgrp = forge_schema_group_get(fourcc);
		if (sgrp && sgrp->definition)
		{
			struct cb_schema_frame { struct tag_schema_definition const *def; uint32_t foff; int32_t count; };
			int stack_cap = 256;
			struct cb_schema_frame *stack = (struct cb_schema_frame *)malloc((size_t)stack_cap * sizeof(*stack));
			int sp = 0;
			if (!stack)
			{
				free(visited);
				free(queue);
				return;
			}
			stack[sp].def = sgrp->definition;
			stack[sp].foff = xmap->tag_data_offset + (daddr - xmap->tag_base_addr);
			stack[sp].count = 1;
			sp++;

			while (sp > 0)
			{
				struct tag_schema_definition const *def = stack[sp - 1].def;
				uint32_t base_foff = stack[sp - 1].foff;
				int32_t count = stack[sp - 1].count;
				uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
				int32_t e;
				sp--;
				if (!def || !def->fields || elem_sz == 0) continue;

				for (e = 0; e < count; e++)
				{
					uint32_t e_foff = base_foff + (uint32_t)e * elem_sz;
					struct tag_schema_field const *f;
					if (e_foff + elem_sz > xmap->file_size) break;
					for (f = def->fields; f->type != _tag_schema_terminator; f++)
					{
						int32_t arr_cnt = (f->count > 0) ? (int32_t)f->count : 1;
						uint32_t arr_stride = (f->size > 0) ? (uint32_t)f->size : 0u;
						int32_t ak;
						struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
						for (ak = 0; ak < arr_cnt; ak++)
						{
							uint32_t f_off = e_foff + (uint32_t)f->offset + (uint32_t)ak * arr_stride;
							if (ak > 0 && arr_stride == 0)
								break;
							if (f->type == _tag_schema_struct && fdef)
							{
								if (sp >= stack_cap && stack_cap < 16384)
								{
									int nc = stack_cap * 2;
									struct cb_schema_frame *ns = (struct cb_schema_frame *)realloc(stack, (size_t)nc * sizeof(*stack));
									if (ns) { stack = ns; stack_cap = nc; }
								}
								if (sp < stack_cap)
								{
									stack[sp].def = fdef;
									stack[sp].foff = f_off;
									stack[sp].count = 1;
									sp++;
								}
							}
							else if (f->type == _tag_schema_block && fdef && fdef->size > 0)
							{
								if (f_off + 12u <= xmap->file_size)
								{
									int32_t cnt = read_s32(xmap->data + f_off + 0u);
									uint32_t addr = read_u32(xmap->data + f_off + 4u);
									uint32_t c_sz = (uint32_t)fdef->size;
									if (cnt > 0 && cnt <= 32768 && addr >= xmap->tag_base_addr &&
										(uint64_t)(addr - xmap->tag_base_addr) + (uint64_t)cnt * c_sz <= xmap->tag_data_size)
									{
										if (sp >= stack_cap && stack_cap < 16384)
										{
											int nc = stack_cap * 2;
											struct cb_schema_frame *ns = (struct cb_schema_frame *)realloc(stack, (size_t)nc * sizeof(*stack));
											if (ns) { stack = ns; stack_cap = nc; }
										}
										if (sp < stack_cap)
										{
											stack[sp].def = fdef;
											stack[sp].foff = xmap->tag_data_offset + (addr - xmap->tag_base_addr);
											stack[sp].count = cnt;
											sp++;
										}
									}
								}
							}
							else if (f->type == _tag_schema_reference && f_off + 16u <= xmap->file_size)
							{
								uint32_t ref_h = read_u32(xmap->data + f_off + 12u);
								int32_t ref_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
								if (ref_idx >= 0 && ref_idx < xmap->tag_count &&
									!visited[ref_idx] && q_tail < q_cap)
								{
									uint8_t const *rinst = src_tag_instance(xmap, ref_idx);
									uint32_t rgrp = rinst ? read_u32(rinst) : 0u;
									if (rgrp != 'udlg' && rgrp != 'sbsp' && rgrp != 'scnr')
									{
										visited[ref_idx] = 1;
										queue[q_tail++] = ref_idx;
									}
								}
							}
							else if (f->type == _tag_schema_tag_index && f_off + 4u <= xmap->file_size)
							{
								uint32_t ref_h = read_u32(xmap->data + f_off);
								int32_t ref_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
								if (ref_idx >= 0 && ref_idx < xmap->tag_count &&
									!visited[ref_idx] && q_tail < q_cap)
								{
									uint8_t const *rinst = src_tag_instance(xmap, ref_idx);
									uint32_t rgrp = rinst ? read_u32(rinst) : 0u;
									if (rgrp != 'udlg' && rgrp != 'sbsp' && rgrp != 'scnr')
									{
										visited[ref_idx] = 1;
										queue[q_tail++] = ref_idx;
									}
								}
							}
						}
					}
				}
			}
			free(stack);
		}
	}
	free(visited);
	free(queue);
}

static uint32_t cb_peek_map_version(char const *path)
{
	FILE *f;
	uint8_t hdr[24];
	if (!path || !path[0])
		return 0u;
	f = fopen(path, "rb");
	if (!f)
		return 0u;
	if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || read_u32(hdr) != CACHE_HEADER_SIGNATURE)
	{
		fclose(f);
		return 0u;
	}
	fclose(f);
	return read_u32(hdr + 4u);
}

static FILE *cb_open_donor_sibling_res(char const *map_path, char const *leaf_map)
{
	char cand[512];
	FILE *fp;
	if (map_path && map_path[0])
	{
		char dir[512];
		char *s1, *s2, *cut;
		snprintf(dir, sizeof(dir), "%s", map_path);
		s1 = strrchr(dir, '\\');
		s2 = strrchr(dir, '/');
		cut = (s1 && s2) ? ((s1 > s2) ? s1 : s2) : (s1 ? s1 : s2);
		if (cut)
		{
			*cut = '\0';
			snprintf(cand, sizeof(cand), "%s/%s", dir, leaf_map);
			fp = fopen(cand, "rb");
			if (fp) return fp;
		}
	}
	snprintf(cand, sizeof(cand), "custom_maps/%s", leaf_map);
	fp = fopen(cand, "rb");
	if (fp) return fp;
	snprintf(cand, sizeof(cand), "maps/%s", leaf_map);
	fp = fopen(cand, "rb");
	if (fp) return fp;
	snprintf(cand, sizeof(cand), "assets/maps/%s", leaf_map);
	return fopen(cand, "rb");
}

static int cb_open_mcc_shim(
	char const *mcc_path,
	FILE **out_fp,
	struct mcc_runtime **out_rt,
	struct forge_source_map *out_shim)
{
	FILE *fp;
	struct mcc_runtime *rt;
	uint8_t const *raw;

	if (out_fp) *out_fp = NULL;
	if (out_rt) *out_rt = NULL;
	if (!mcc_path || !mcc_path[0] || !out_shim)
		return 0;
	memset(out_shim, 0, sizeof(*out_shim));
	fp = fopen(mcc_path, "rb");
	if (!fp)
		return 0;
	rt = mcc_forge_browser_open(fp, mcc_path);
	if (!rt)
	{
		fclose(fp);
		return 0;
	}
	raw = mcc_forge_browser_raw_tags(rt);
	out_shim->data = (uint8_t *)raw;
	out_shim->file_size = (uint32_t)mcc_forge_browser_tag_data_size(rt);
	out_shim->tag_base_addr = (uint32_t)mcc_forge_browser_tag_base(rt);
	out_shim->tag_data_offset = 0u;
	out_shim->tag_data_size = out_shim->file_size;
	out_shim->instances_offset = 0x28u;
	out_shim->tag_count = (int32_t)mcc_forge_browser_tag_count(rt);
	out_shim->version = 13;
	snprintf(out_shim->path, sizeof(out_shim->path), "%s", mcc_path);
	if (out_fp) *out_fp = fp;
	if (out_rt) *out_rt = rt;
	return 1;
}

static void cb_enqueue_schema_refs(
	struct forge_source_map const *xmap,
	uint32_t fourcc,
	uint32_t daddr,
	uint8_t *visited,
	int32_t *queue,
	int *io_q_tail,
	int q_cap)
{
	struct tag_schema_group const *sgrp = forge_schema_group_get(fourcc);
	struct { struct tag_schema_definition const *def; uint32_t foff; int32_t count; } *stack;
	int stack_cap = 256;
	int sp = 0;

	if (!sgrp || !sgrp->definition)
		return;
	stack = malloc((size_t)stack_cap * sizeof(*stack));
	if (!stack)
		return;
	stack[sp].def = sgrp->definition;
	stack[sp].foff = xmap->tag_data_offset + (daddr - xmap->tag_base_addr);
	stack[sp].count = 1;
	sp++;
	while (sp > 0)
	{
		struct tag_schema_definition const *def = stack[sp - 1].def;
		uint32_t base_foff = stack[sp - 1].foff;
		int32_t count = stack[sp - 1].count;
		uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
		int32_t e;
		sp--;
		if (!def || !def->fields || elem_sz == 0) continue;
		for (e = 0; e < count; e++)
		{
			uint32_t e_foff = base_foff + (uint32_t)e * elem_sz;
			struct tag_schema_field const *f;
			if (e_foff + elem_sz > xmap->file_size) break;
			for (f = def->fields; f->type != _tag_schema_terminator; f++)
			{
				int32_t arr_cnt = (f->count > 0) ? (int32_t)f->count : 1;
				uint32_t arr_stride = (f->size > 0) ? (uint32_t)f->size : 0u;
				int32_t ak;
				struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
				for (ak = 0; ak < arr_cnt; ak++)
				{
					uint32_t f_off = e_foff + (uint32_t)f->offset + (uint32_t)ak * arr_stride;
					if (ak > 0 && arr_stride == 0)
						break;
					if (f->type == _tag_schema_struct && fdef)
					{
						if (sp >= stack_cap && stack_cap < 16384)
						{
							int nc = stack_cap * 2;
							void *ns = realloc(stack, (size_t)nc * sizeof(*stack));
							if (ns) { stack = ns; stack_cap = nc; }
						}
						if (sp < stack_cap)
						{
							stack[sp].def = fdef; stack[sp].foff = f_off; stack[sp].count = 1; sp++;
						}
					}
					else if (f->type == _tag_schema_block && fdef && fdef->size > 0 && f_off + 12u <= xmap->file_size)
					{
						int32_t cnt = read_s32(xmap->data + f_off + 0u);
						uint32_t addr = read_u32(xmap->data + f_off + 4u);
						if (cnt > 0 && cnt <= 32768 && addr >= xmap->tag_base_addr &&
							(uint64_t)(addr - xmap->tag_base_addr) + (uint64_t)cnt * (uint32_t)fdef->size <= xmap->tag_data_size)
						{
							if (sp >= stack_cap && stack_cap < 16384)
							{
								int nc = stack_cap * 2;
								void *ns = realloc(stack, (size_t)nc * sizeof(*stack));
								if (ns) { stack = ns; stack_cap = nc; }
							}
							if (sp < stack_cap)
							{
								stack[sp].def = fdef;
								stack[sp].foff = xmap->tag_data_offset + (addr - xmap->tag_base_addr);
								stack[sp].count = cnt;
								sp++;
							}
						}
					}
					else if ((f->type == _tag_schema_reference && f_off + 16u <= xmap->file_size) ||
							 (f->type == _tag_schema_tag_index && f_off + 4u <= xmap->file_size))
					{
						uint32_t ref_h = read_u32(xmap->data + f_off + ((f->type == _tag_schema_reference) ? 12u : 0u));
						int32_t ref_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
						if (ref_idx >= 0 && ref_idx < xmap->tag_count && !visited[ref_idx] && *io_q_tail < q_cap)
						{
							uint8_t const *rinst = src_tag_instance(xmap, ref_idx);
							uint32_t rgrp = rinst ? read_u32(rinst) : 0u;
							if (rgrp != 'udlg' && rgrp != 'sbsp' && rgrp != 'scnr')
							{
								visited[ref_idx] = 1;
								queue[(*io_q_tail)++] = ref_idx;
							}
						}
					}
				}
			}
		}
	}
	free(stack);
}

static int cb_prescan_mcc_models(
	char const *mcc_path,
	uint32_t group_tag,
	char const *tag_path,
	struct forge_pending_bake_obj *pobj,
	struct forge_byte_buf *extra_verts,
	struct forge_byte_buf *extra_strips)
{
	FILE *fp = NULL;
	struct mcc_runtime *rt = NULL;
	struct forge_source_map xmap;
	int32_t root_tag_idx;
	uint8_t *visited = NULL;
	int32_t *queue = NULL;
	int q_head = 0, q_tail = 0, q_cap = 8192;
	unsigned long mfo, mvb;

	if (!cb_open_mcc_shim(mcc_path, &fp, &rt, &xmap))
		return 0;
	root_tag_idx = src_map_find_tag_or_variant(&xmap, group_tag, tag_path);
	if (root_tag_idx < 0 || root_tag_idx >= xmap.tag_count)
	{
		mcc_forge_browser_close(rt);
		fclose(fp);
		return 0;
	}

	visited = (uint8_t *)calloc((size_t)xmap.tag_count, 1u);
	queue = (int32_t *)malloc((size_t)q_cap * sizeof(int32_t));
	if (!visited || !queue)
	{
		free(visited);
		free(queue);
		mcc_forge_browser_close(rt);
		fclose(fp);
		return 0;
	}

	mfo = mcc_forge_browser_model_file_offset(rt);
	mvb = mcc_forge_browser_model_vertex_bytes(rt);
	visited[root_tag_idx] = 1;
	queue[q_tail++] = root_tag_idx;

	while (q_head < q_tail)
	{
		int32_t tidx = queue[q_head++];
		uint8_t const *inst = src_tag_instance(&xmap, tidx);
		uint32_t fourcc, daddr;
		if (!inst) continue;
		fourcc = read_u32(inst + 0x00u);
		daddr = read_u32(inst + 0x14u);
		if (daddr < xmap.tag_base_addr || daddr >= xmap.tag_base_addr + xmap.tag_data_size)
			continue;

		if (fourcc == 'mod2')
		{
			uint32_t m_foff = daddr - xmap.tag_base_addr;
			if (m_foff + 0xE8u <= xmap.file_size)
			{
				int is_local = (read_u32(xmap.data + m_foff + 0x00u) & 2u) != 0;
				int32_t node_cnt = read_s32(xmap.data + m_foff + 0xB8u);
				int32_t geom_cnt = read_s32(xmap.data + m_foff + 0xD0u);
				uint32_t geom_addr = read_u32(xmap.data + m_foff + 0xD4u);
				int g_idx;
				if (node_cnt <= 0) node_cnt = 1;
				if (geom_cnt > 0 && geom_cnt <= 64 && geom_addr >= xmap.tag_base_addr &&
					(geom_addr - xmap.tag_base_addr) + (uint32_t)geom_cnt * 48u <= xmap.tag_data_size)
				{
					uint32_t g_base = geom_addr - xmap.tag_base_addr;
					for (g_idx = 0; g_idx < geom_cnt; g_idx++)
					{
						uint32_t g_foff = g_base + (uint32_t)g_idx * 48u;
						int32_t part_cnt = read_s32(xmap.data + g_foff + 36u);
						uint32_t part_addr = read_u32(xmap.data + g_foff + 40u);
						int p_idx;
						if (part_cnt <= 0 || part_cnt > 64 || part_addr < xmap.tag_base_addr ||
							(part_addr - xmap.tag_base_addr) + (uint32_t)part_cnt * 132u > xmap.tag_data_size)
							continue;
						for (p_idx = 0; p_idx < part_cnt; p_idx++)
						{
							uint32_t p_foff = (part_addr - xmap.tag_base_addr) + (uint32_t)p_idx * 132u;
							int16_t tri_type = read_s16(xmap.data + p_foff + 0x44u);
							int32_t tri_cnt = read_s32(xmap.data + p_foff + 0x48u);
							uint32_t tri_off = read_u32(xmap.data + p_foff + 0x4Cu);
							int32_t vtx_cnt = read_s32(xmap.data + p_foff + 0x58u);
							uint32_t vtx_off = read_u32(xmap.data + p_foff + 0x64u);
							uint8_t lnc = xmap.data[p_foff + 0x6Bu];
							int32_t vnode_lim = (is_local && lnc > 0 && lnc <= 22) ? (int32_t)lnc : node_cnt;
							uint32_t ic = (tri_cnt > 0) ? ((uint32_t)tri_cnt + 2u) : 0u;
							if (tri_type == 1 && tri_cnt > 0 && tri_cnt <= 0x1FFFFFFF &&
								vtx_cnt >= 3 && vtx_cnt <= 65535 && ic >= 3u)
							{
								uint32_t v_rel = 0u, i_rel = 0u;
								uint64_t v_bytes64 = (uint64_t)vtx_cnt * 68u;
								uint64_t i_bytes64 = (uint64_t)ic * 2u;
								uint64_t v_src64 = (uint64_t)mfo + (uint64_t)vtx_off;
								uint64_t i_src64 = (uint64_t)mfo + (uint64_t)mvb + (uint64_t)tri_off;
								int alloc_ok = (v_bytes64 <= 0x40000000ULL && i_bytes64 <= 0x40000000ULL &&
									v_src64 <= 0xFFFFFFFFULL - v_bytes64 && i_src64 <= 0xFFFFFFFFULL - i_bytes64) &&
									buf_alloc_checked(extra_verts, (uint32_t)v_bytes64, 4, &v_rel) &&
									buf_alloc_checked(extra_strips, (ic + 2u) * 2u, 4, &i_rel);
								struct forge_pending_ocetags_gpart *ogp =
									(alloc_ok && extra_verts->data && extra_strips->data &&
									 mcc_forge_browser_read_raw(rt, mfo + vtx_off, (unsigned long)vtx_cnt * 68u, extra_verts->data + v_rel) &&
									 mcc_forge_browser_read_raw(rt, mfo + mvb + tri_off, ic * 2u, extra_strips->data + i_rel))
									? cb_pobj_push_gpart(pobj) : NULL;
								if (ogp)
								{
									int32_t vi;
									uint32_t k;
									for (vi = 0; vi < vtx_cnt; vi++)
										cb_sanitize_OpenForge_vertex_68(extra_verts->data + v_rel + (uint32_t)vi * 68u, vnode_lim);
									while (ic > 3u && read_u16(extra_strips->data + i_rel + (ic - 1u) * 2u) >= (uint32_t)vtx_cnt)
										ic--;
									for (k = 0; k < ic; k++)
									{
										uint16_t idx_val = read_u16(extra_strips->data + i_rel + k * 2u);
										if (idx_val >= (uint32_t)vtx_cnt)
										{
											uint16_t safe_val = (k > 0) ? read_u16(extra_strips->data + i_rel + (k - 1u) * 2u) : 0u;
											if (safe_val >= (uint32_t)vtx_cnt) safe_val = 0u;
											write_u16(extra_strips->data + i_rel + k * 2u, safe_val);
										}
									}
									write_u16(extra_strips->data + i_rel + ic * 2u, 0xFFFFu);
									write_u16(extra_strips->data + i_rel + (ic + 1u) * 2u, 0xFFFFu);
									ogp->tag_idx = (uint32_t)tidx;
									ogp->geom_idx = (uint32_t)g_idx;
									ogp->part_idx = (uint32_t)p_idx;
									ogp->vtx_count = (uint32_t)vtx_cnt;
									ogp->idx_count = ic;
									ogp->extra_vtx_rel_off = v_rel;
									ogp->extra_idx_rel_off = i_rel;
								}
							}
						}
					}
				}
			}
		}

		cb_enqueue_schema_refs(&xmap, fourcc, daddr, visited, queue, &q_tail, q_cap);
	}

	free(visited);
	free(queue);
	mcc_forge_browser_close(rt);
	fclose(fp);
	return 1;
}

static void cb_xbox_rebase_and_link_schema(
	struct forge_byte_buf *out,
	struct forge_source_map const *xmap,
	uint32_t tag_data_offset,
	struct tag_schema_definition const *def,
	uint32_t elem_base_foff,
	int32_t count,
	struct cb_xbox_bake_tag const *xtags,
	int xtag_count,
	int depth)
{
	int32_t i;
	uint32_t elem_sz;

	if (!out || !out->data || !xmap || !def || !def->fields || count <= 0 || depth > 28)
		return;
	elem_sz = (uint32_t)def->size;
	if (elem_sz == 0)
		return;

	for (i = 0; i < count; i++)
	{
		uint32_t e_foff = elem_base_foff + (uint32_t)i * elem_sz;
		struct tag_schema_field const *f;
		if (e_foff + elem_sz > out->size)
			break;

		for (f = def->fields; f->type != _tag_schema_terminator; f++)
		{
			int32_t arr_cnt = (f->count > 0) ? (int32_t)f->count : 1;
			uint32_t arr_stride = (f->size > 0) ? (uint32_t)f->size : 0u;
			int32_t ak;
			struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;

			for (ak = 0; ak < arr_cnt; ak++)
			{
				uint32_t f_off = e_foff + (uint32_t)f->offset + (uint32_t)ak * arr_stride;
				if (ak > 0 && arr_stride == 0)
					break;

				if (f->type == _tag_schema_struct && fdef)
				{
					cb_xbox_rebase_and_link_schema(
						out, xmap, tag_data_offset, fdef, f_off, 1,
						xtags, xtag_count, depth + 1);
				}
				else if (f->type == _tag_schema_block && fdef)
				{
					int32_t cnt;
					uint32_t addr;
					uint32_t child_elem_sz = (uint32_t)fdef->size;
					if (f_off + 12u > out->size)
						continue;
					cnt = read_s32(out->data + f_off + 0u);
					addr = read_u32(out->data + f_off + 4u);
					if (cnt <= 0 || child_elem_sz == 0)
					{
						write_s32(out->data + f_off + 0u, 0);
						write_u32(out->data + f_off + 4u, 0u);
						write_u32(out->data + f_off + 8u, 0u);
						continue;
					}
					if (f->maximum > 0 && cnt > f->maximum)
						cnt = f->maximum;

					if (addr >= xmap->tag_base_addr &&
						(uint64_t)(addr - xmap->tag_base_addr) + (uint64_t)cnt * child_elem_sz <= xmap->tag_data_size)
					{
						uint32_t total_bytes = (uint32_t)cnt * child_elem_sz;
						uint32_t child_foff = buf_alloc(out, total_bytes, 4);
						if (child_foff && out->data)
						{
							memcpy(out->data + child_foff,
								xmap->data + xmap->tag_data_offset + (addr - xmap->tag_base_addr),
								total_bytes);
							write_s32(out->data + f_off + 0u, cnt);
							write_u32(out->data + f_off + 4u, CE_TAG_BASE_ADDR + (child_foff - tag_data_offset));
							write_u32(out->data + f_off + 8u, 0u);
							cb_xbox_rebase_and_link_schema(
								out, xmap, tag_data_offset, fdef, child_foff, cnt,
								xtags, xtag_count, depth + 1);
						}
						else
						{
							write_s32(out->data + f_off + 0u, 0);
							write_u32(out->data + f_off + 4u, 0u);
							write_u32(out->data + f_off + 8u, 0u);
						}
					}
					else
					{
						write_s32(out->data + f_off + 0u, 0);
						write_u32(out->data + f_off + 4u, 0u);
						write_u32(out->data + f_off + 8u, 0u);
					}
				}
				else if (f->type == _tag_schema_data)
				{
					int32_t sz;
					uint32_t addr;
					if (f_off + 20u > out->size)
						continue;
					sz = read_s32(out->data + f_off + 0u);
					addr = read_u32(out->data + f_off + 12u);
					if (sz <= 0 || (f->maximum > 0 && sz > f->maximum))
					{
						memset(out->data + f_off, 0, 20u);
						continue;
					}
					if (addr >= xmap->tag_base_addr &&
						(uint64_t)(addr - xmap->tag_base_addr) + (uint64_t)sz <= xmap->tag_data_size)
					{
						uint32_t data_foff = buf_alloc(out, (uint32_t)sz, 4);
						if (data_foff && out->data)
						{
							memcpy(out->data + data_foff,
								xmap->data + xmap->tag_data_offset + (addr - xmap->tag_base_addr),
								(size_t)sz);
							write_u32(out->data + f_off + 4u, 0u);
							write_u32(out->data + f_off + 8u, 0u);
							write_u32(out->data + f_off + 12u, CE_TAG_BASE_ADDR + (data_foff - tag_data_offset));
							write_u32(out->data + f_off + 16u, 0u);
						}
						else
						{
							memset(out->data + f_off, 0, 20u);
						}
					}
					else
					{
						memset(out->data + f_off, 0, 20u);
					}
				}
				else if (f->type == _tag_schema_reference)
				{
					uint32_t ref_h;
					int32_t ref_src_idx;
					int k, linked = 0;
					if (f_off + 16u > out->size)
						continue;
					ref_h = read_u32(out->data + f_off + 12u);
					ref_src_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
					if (ref_src_idx >= 0)
					{
						for (k = 0; k < xtag_count; k++)
						{
							if (xtags[k].src_tag_idx == ref_src_idx && xtags[k].baked_tag_idx >= 0)
							{
								uint32_t dst_grp = (xtags[k].fourcc == 'mode') ? 'mod2' : xtags[k].fourcc;
								write_u32(out->data + f_off + 0u, dst_grp);
								write_u32(out->data + f_off + 4u, xtags[k].baked_name_addr);
								write_u32(out->data + f_off + 8u, 0u);
								write_u32(out->data + f_off + 12u, xtags[k].baked_handle);
								linked = 1;
								break;
							}
						}
					}
					if (!linked)
					{
						if (read_u32(out->data + f_off + 0u) == 0u)
							write_u32(out->data + f_off + 0u, 0xFFFFFFFFu);
						write_u32(out->data + f_off + 4u, 0u);
						write_u32(out->data + f_off + 8u, 0u);
						write_u32(out->data + f_off + 12u, 0xFFFFFFFFu);
					}
				}
				else if (f->type == _tag_schema_tag_index)
				{
					uint32_t ref_h;
					int32_t ref_src_idx;
					int k, linked = 0;
					if (f_off + 4u > out->size)
						continue;
					ref_h = read_u32(out->data + f_off);
					ref_src_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
					if (ref_src_idx >= 0)
					{
						for (k = 0; k < xtag_count; k++)
						{
							if (xtags[k].src_tag_idx == ref_src_idx && xtags[k].baked_tag_idx >= 0)
							{
								write_u32(out->data + f_off, xtags[k].baked_handle);
								linked = 1;
								break;
							}
						}
					}
					if (!linked)
						write_u32(out->data + f_off, 0xFFFFFFFFu);
				}
			}
		}
	}
}

static void cb_compute_swizzle_masks(
	int16_t width,
	int16_t height,
	int16_t depth,
	uint32_t *out_x_mask,
	uint32_t *out_y_mask,
	uint32_t *out_z_mask)
{
	uint32_t x_mask = 0, y_mask = 0, z_mask = 0;
	uint32_t bit = 1, swiz_bit = 1;
	int i;

	for (i = 0; i < 16; i++)
	{
		if (bit < (uint32_t)width)  { x_mask |= swiz_bit; swiz_bit <<= 1; }
		if (bit < (uint32_t)height) { y_mask |= swiz_bit; swiz_bit <<= 1; }
		if (bit < (uint32_t)depth)  { z_mask |= swiz_bit; swiz_bit <<= 1; }
		bit <<= 1;
	}
	*out_x_mask = x_mask;
	*out_y_mask = y_mask;
	*out_z_mask = z_mask;
}

static uint8_t *cb_unpack_xbox_bitmap_to_ce(
	uint8_t const *xbox_pixels,
	uint32_t xbox_pixel_bytes,
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	uint16_t flags,
	int16_t mipmap_count,
	uint32_t *out_ce_size)
{
	return openforge_unpack_xbox_bitmap_to_ce(
		xbox_pixels, xbox_pixel_bytes, width, height, depth,
		type, format, flags, mipmap_count, out_ce_size);
}

uint8_t *openforge_unpack_xbox_bitmap_to_ce(
	uint8_t const *xbox_pixels,
	uint32_t xbox_pixel_bytes,
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	uint16_t flags,
	int16_t mipmap_count,
	uint32_t *out_ce_size)
{
	uint32_t ce_total_bytes = 0;
	uint8_t *ce_buf;
	uint8_t *unpacked_buf = NULL;
	uint8_t const *src_pixels = xbox_pixels;
	boolean is_compressed;
	boolean is_swizzled;
	uint32_t bits_per_pix;
	int16_t mips;
	int m_idx;

	if (out_ce_size) *out_ce_size = 0;
	if (!xbox_pixels || xbox_pixel_bytes == 0 || width <= 0 || height <= 0 || depth <= 0)
		return NULL;
	if ((uint16_t)type >= 4u || (uint16_t)format >= 18u)
		return NULL;

	/* Formats: 0=a8, 1=y8, 2=ay8, 3=a8y8, 6=r5g6b5, 8=a1r5g5b5, 9=a4r4g4b4,
	 * 10=x8r8g8b8, 11=a8r8g8b8, 14=dxt1, 15=dxt3, 16=dxt5, 17=p8-bump */
	is_compressed = (format >= 14 && format <= 16) ? TRUE : FALSE;
	is_swizzled = ((flags & 0x0008u) != 0 && !is_compressed) ? TRUE : FALSE;
	bits_per_pix = (format == 14) ? 4u :
		((format == 15 || format == 16) ? 8u :
		((format == 0 || format == 1 || format == 2 || format == 17) ? 8u :
		((format == 10 || format == 11) ? 32u : 16u)));
	mips = (mipmap_count >= 0) ? mipmap_count : 0;
	if (mips > 13)
		mips = 13;

	for (m_idx = 0; m_idx <= (int)mips; m_idx++)
	{
		uint32_t mw = (uint32_t)width >> m_idx;
		uint32_t mh = (uint32_t)height >> m_idx;
		uint32_t md = (uint32_t)depth >> m_idx;
		uint32_t mpix;
		if (mw == 0) mw = 1;
		if (mh == 0) mh = 1;
		if (md == 0) md = 1;
		if (is_compressed)
		{
			mw = (mw + 3u) & ~3u;
			mh = (mh + 3u) & ~3u;
		}
		mpix = mw * mh * md;
		if (type == 2) /* _bitmap_type_cube_map */
			mpix *= 6u;
		ce_total_bytes += (mpix * bits_per_pix) >> 3;
	}
	if (ce_total_bytes == 0 || ce_total_bytes > 16u * 1024u * 1024u)
		return NULL;

	ce_buf = (uint8_t *)calloc(1, ce_total_bytes);
	if (!ce_buf)
		return NULL;

	if (type == 2) /* _bitmap_type_cube_map */
	{
		static int const face_inv[6] = { 0, 2, 1, 3, 4, 5 };
		uint32_t src_off = 0;
		int face, mip;
		int mip_total = (int)mips + 1;

		unpacked_buf = (uint8_t *)calloc(1, ce_total_bytes);
		if (!unpacked_buf)
		{
			free(ce_buf);
			return NULL;
		}
		for (face = 0; face < 6; face++)
		{
			uint32_t dst_off = 0;
			int ce_face = face_inv[face];
			for (mip = 0; mip < mip_total; mip++)
			{
				uint32_t mw = (uint32_t)width >> mip;
				uint32_t mh = (uint32_t)height >> mip;
				uint32_t face_bytes;
				if (mw == 0) mw = 1;
				if (mh == 0) mh = 1;
				if (is_compressed)
				{
					uint32_t bw = (mw + 3u) & ~3u;
					uint32_t bh = (mh + 3u) & ~3u;
					face_bytes = (bw * bh * bits_per_pix) >> 3;
				}
				else
				{
					face_bytes = (mw * mh * bits_per_pix) >> 3;
				}
				if (src_off + face_bytes <= xbox_pixel_bytes &&
					dst_off + (uint32_t)(ce_face + 1) * face_bytes <= ce_total_bytes)
				{
					memcpy(unpacked_buf + dst_off + (uint32_t)ce_face * face_bytes,
						xbox_pixels + src_off, face_bytes);
				}
				src_off += face_bytes;
				dst_off += face_bytes * 6u;
			}
			src_off = (src_off + 127u) & ~127u;
		}
		src_pixels = unpacked_buf;
	}
	else if (!is_compressed && !is_swizzled && type == 0) /* _bitmap_type_2d_textures */
	{
		uint32_t row_bytes = ((uint32_t)width * bits_per_pix) >> 3;
		uint32_t pitch = (row_bytes + 63u) & ~63u;
		if (pitch != row_bytes && pitch * (uint32_t)height <= xbox_pixel_bytes)
		{
			int y;
			for (y = 0; y < (int)height; y++)
			{
				if ((uint32_t)(y + 1) * row_bytes <= ce_total_bytes)
					memcpy(ce_buf + (uint32_t)y * row_bytes, xbox_pixels + (uint32_t)y * pitch, row_bytes);
			}
			if (out_ce_size) *out_ce_size = ce_total_bytes;
			return ce_buf;
		}
	}

	if (is_swizzled)
	{
		uint32_t bytes_per_pix = bits_per_pix >> 3;
		int mip, mip_total = (int)mips + 1;
		int faces = (type == 2) ? 6 : 1;
		uint32_t mip_off = 0;

		for (mip = 0; mip < mip_total; mip++)
		{
			int16_t mw = (int16_t)(width >> mip);
			int16_t mh = (int16_t)(height >> mip);
			int16_t md = (int16_t)(depth >> mip);
			uint32_t face_bytes;
			int f_idx;
			if (mw <= 0) mw = 1;
			if (mh <= 0) mh = 1;
			if (md <= 0) md = 1;
			face_bytes = (uint32_t)mw * (uint32_t)mh * (uint32_t)md * bytes_per_pix;

			for (f_idx = 0; f_idx < faces; f_idx++)
			{
				uint32_t sub_off = mip_off + (uint32_t)f_idx * face_bytes;
				uint32_t src_limit = (src_pixels == unpacked_buf) ? ce_total_bytes : xbox_pixel_bytes;
				if ((uint64_t)sub_off + face_bytes <= ce_total_bytes && (uint64_t)sub_off + face_bytes <= src_limit)
				{
					uint32_t x_mask = 0, y_mask = 0, z_mask = 0;
					int x, y, z;
					uint32_t z_swiz, y_swiz, x_swiz, src_idx = 0;
					uint8_t const *s_base = src_pixels + sub_off;
					uint8_t *d_base = ce_buf + sub_off;
					uint32_t elem_cap = (uint32_t)mw * (uint32_t)mh * (uint32_t)md;

					cb_compute_swizzle_masks(mw, mh, md, &x_mask, &y_mask, &z_mask);
					for (z = 0, z_swiz = 0; z < (int)md; z++, z_swiz = (z_swiz - z_mask) & z_mask)
					{
						for (y = 0, y_swiz = 0; y < (int)mh; y++, y_swiz = (y_swiz - y_mask) & y_mask)
						{
							for (x = 0, x_swiz = 0; x < (int)mw; x++, x_swiz = (x_swiz - x_mask) & x_mask)
							{
								uint32_t sw_i = z_swiz | y_swiz | x_swiz;
								if (sw_i >= elem_cap)
									sw_i = src_idx;
								if (bytes_per_pix == 1u)
									d_base[src_idx] = s_base[sw_i];
								else if (bytes_per_pix == 2u)
									((uint16_t *)d_base)[src_idx] = ((uint16_t const *)s_base)[sw_i];
								else if (bytes_per_pix == 4u)
									((uint32_t *)d_base)[src_idx] = ((uint32_t const *)s_base)[sw_i];
								src_idx++;
							}
						}
					}
				}
			}
			mip_off += face_bytes * (uint32_t)faces;
		}
	}
	else
	{
		uint32_t src_limit = (src_pixels == unpacked_buf) ? ce_total_bytes : xbox_pixel_bytes;
		uint32_t copy_n = (src_limit < ce_total_bytes) ? src_limit : ce_total_bytes;
		memcpy(ce_buf, src_pixels, copy_n);
	}

	free(unpacked_buf);
	if (out_ce_size) *out_ce_size = ce_total_bytes;
	return ce_buf;
}

static void cb_tint_dxt1_blue_to_red(uint8_t *pix, uint32_t byte_count)
{
	uint32_t off;
	if (!pix)
		return;
	for (off = 0; off + 8u <= byte_count; off += 8u)
	{
		uint16_t c0 = read_u16(pix + off + 0u);
		uint16_t c1 = read_u16(pix + off + 2u);
		uint32_t lut = read_u32(pix + off + 4u);
		uint16_t r0 = (uint16_t)((c0 >> 11) & 0x1Fu);
		uint16_t g0 = (uint16_t)((c0 >> 5) & 0x3Fu);
		uint16_t b0 = (uint16_t)(c0 & 0x1Fu);
		uint16_t r1 = (uint16_t)((c1 >> 11) & 0x1Fu);
		uint16_t g1 = (uint16_t)((c1 >> 5) & 0x3Fu);
		uint16_t b1 = (uint16_t)(c1 & 0x1Fu);
		uint16_t nr0 = (b0 > r0) ? b0 : r0;
		uint16_t nb0 = (r0 < b0) ? (uint16_t)(r0 >> 1) : (uint16_t)(b0 >> 1);
		uint16_t ng0 = (uint16_t)(g0 >> 2);
		uint16_t nr1 = (b1 > r1) ? b1 : r1;
		uint16_t nb1 = (r1 < b1) ? (uint16_t)(r1 >> 1) : (uint16_t)(b1 >> 1);
		uint16_t ng1 = (uint16_t)(g1 >> 2);
		uint16_t nc0 = (uint16_t)((nr0 << 11) | (ng0 << 5) | nb0);
		uint16_t nc1 = (uint16_t)((nr1 << 11) | (ng1 << 5) | nb1);

		if (c0 > c1)
		{
			if (nc0 < nc1)
			{
				uint16_t tmp = nc0;
				nc0 = nc1;
				nc1 = tmp;
				lut ^= 0x55555555u;
			}
			else if (nc0 == nc1)
			{
				if (nc0 < 0xFFFFu) nc0++;
				else nc1--;
			}
		}
		else
		{
			if (nc0 > nc1)
			{
				uint16_t tmp = nc0;
				uint32_t new_lut = 0;
				int p;
				nc0 = nc1;
				nc1 = tmp;
				for (p = 0; p < 16; p++)
				{
					uint32_t idx = (lut >> (p * 2)) & 3u;
					if (idx == 0u) idx = 1u;
					else if (idx == 1u) idx = 0u;
					new_lut |= (idx << (p * 2));
				}
				lut = new_lut;
			}
		}
		write_u16(pix + off + 0u, nc0);
		write_u16(pix + off + 2u, nc1);
		write_u32(pix + off + 4u, lut);
	}
}

static int32_t out_map_bake_xbox_tag_closure(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t orig_vtx_size,
	uint32_t orig_idx_size,
	struct forge_pending_bake_obj const *pobj)
{
	struct forge_source_map xmap;
	int32_t root_src_idx;
	struct cb_xbox_bake_tag *xtags = NULL;
	int xtag_count = 0;
	uint8_t visited[8192];
	int32_t queue[2048];
	int q_head = 0, q_tail = 0;
	int i;
	int32_t root_baked_idx = -1;
	int is_red_beam_variant = 0;

	if (!out || !out->data || !pobj || !pobj->xbox_map_path[0])
		return -1;
	is_red_beam_variant = (pobj->group_tag == 'mach' &&
		_stricmp(pobj->tag_path, "levels\\a30\\devices\\beam emitter\\beam emitter red") == 0) ? 1 : 0;
	if (!forge_source_map_open(pobj->xbox_map_path, &xmap) || xmap.version != CACHE_VERSION_XBOX)
	{
		if (xmap.data) forge_source_map_close(&xmap);
		return -1;
	}

	root_src_idx = src_map_find_tag_or_variant(&xmap, pobj->group_tag, pobj->tag_path);
	if (root_src_idx < 0 || root_src_idx >= 8192)
	{
		forge_source_map_close(&xmap);
		return -1;
	}

	xtags = (struct cb_xbox_bake_tag *)calloc(2048, sizeof(struct cb_xbox_bake_tag));
	if (!xtags)
	{
		forge_source_map_close(&xmap);
		return -1;
	}

	/* 1. Discover transitive closure of tags starting at root_src_idx */
	memset(visited, 0, sizeof(visited));
	visited[root_src_idx] = 1;
	queue[q_tail++] = root_src_idx;

	while (q_head < q_tail && xtag_count < 2048)
	{
		int32_t tidx = queue[q_head++];
		uint8_t const *inst = src_tag_instance(&xmap, tidx);
		uint32_t fourcc, daddr;
		char const *nm;
		struct cb_xbox_bake_tag *xt;
		struct tag_schema_group const *sgrp;

		if (!inst) continue;
		fourcc = read_u32(inst + 0x00u);
		daddr = read_u32(inst + 0x14u);
		if (daddr < xmap.tag_base_addr || daddr >= xmap.tag_base_addr + xmap.tag_data_size)
			continue;
		nm = src_tag_name(&xmap, tidx);

		xt = &xtags[xtag_count++];
		memset(xt, 0, sizeof(*xt));
		xt->src_tag_idx = tidx;
		xt->fourcc = fourcc;
		snprintf(xt->name, sizeof(xt->name), "%s", nm ? nm : "");
		xt->src_base_addr = daddr;
		xt->baked_tag_idx = -1;
		xt->baked_handle = 0xFFFFFFFFu;

		sgrp = forge_schema_group_get(fourcc);
		if (sgrp && sgrp->definition)
		{
			struct cb_xb_stack_frame
			{
				struct tag_schema_definition const *def;
				uint32_t foff;
				int32_t count;
			};
			int stack_cap = 256;
			struct cb_xb_stack_frame *stack = (struct cb_xb_stack_frame *)malloc((size_t)stack_cap * sizeof(*stack));
			int sp = 0;
			if (!stack)
			{
				free(xtags);
				forge_source_map_close(&xmap);
				return -1;
			}
			stack[sp].def = sgrp->definition;
			stack[sp].foff = xmap.tag_data_offset + (daddr - xmap.tag_base_addr);
			stack[sp].count = 1;
			sp++;

			while (sp > 0)
			{
				struct tag_schema_definition const *def = stack[sp - 1].def;
				uint32_t base_foff = stack[sp - 1].foff;
				int32_t count = stack[sp - 1].count;
				uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
				int32_t e;
				sp--;
				if (!def || !def->fields || elem_sz == 0) continue;

				for (e = 0; e < count; e++)
				{
					uint32_t e_foff = base_foff + (uint32_t)e * elem_sz;
					struct tag_schema_field const *f;
					if (e_foff + elem_sz > xmap.file_size) break;
					for (f = def->fields; f->type != _tag_schema_terminator; f++)
					{
						int32_t arr_cnt = (f->count > 0) ? (int32_t)f->count : 1;
						uint32_t arr_stride = (f->size > 0) ? (uint32_t)f->size : 0u;
						int32_t ak;
						struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
						for (ak = 0; ak < arr_cnt; ak++)
						{
							uint32_t f_off = e_foff + (uint32_t)f->offset + (uint32_t)ak * arr_stride;
							if (ak > 0 && arr_stride == 0)
								break;
							if (f->type == _tag_schema_struct && fdef)
							{
								if (sp >= stack_cap && stack_cap < 16384)
								{
									int nc = stack_cap * 2;
									struct cb_xb_stack_frame *ns = (struct cb_xb_stack_frame *)realloc(stack, (size_t)nc * sizeof(*stack));
									if (ns) { stack = ns; stack_cap = nc; }
								}
								if (sp < stack_cap)
								{
									stack[sp].def = fdef;
									stack[sp].foff = f_off;
									stack[sp].count = 1;
									sp++;
								}
							}
							else if (f->type == _tag_schema_block && fdef && fdef->size > 0)
							{
								if (f_off + 12u <= xmap.file_size)
								{
									int32_t cnt = read_s32(xmap.data + f_off + 0u);
									uint32_t addr = read_u32(xmap.data + f_off + 4u);
									uint32_t c_sz = (uint32_t)fdef->size;
									if (cnt > 0 && cnt <= 32768 && addr >= xmap.tag_base_addr &&
										(uint64_t)(addr - xmap.tag_base_addr) + (uint64_t)cnt * c_sz <= xmap.tag_data_size)
									{
										if (sp >= stack_cap && stack_cap < 16384)
										{
											int nc = stack_cap * 2;
											struct cb_xb_stack_frame *ns = (struct cb_xb_stack_frame *)realloc(stack, (size_t)nc * sizeof(*stack));
											if (ns) { stack = ns; stack_cap = nc; }
										}
										if (sp < stack_cap)
										{
											stack[sp].def = fdef;
											stack[sp].foff = xmap.tag_data_offset + (addr - xmap.tag_base_addr);
											stack[sp].count = cnt;
											sp++;
										}
									}
								}
							}
							else if (f->type == _tag_schema_reference && f_off + 16u <= xmap.file_size)
							{
								uint32_t ref_h = read_u32(xmap.data + f_off + 12u);
								int32_t ref_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
								if (ref_idx >= 0 && ref_idx < xmap.tag_count && ref_idx < 8192 &&
									!visited[ref_idx] && q_tail < 2048)
								{
									uint8_t const *rinst = src_tag_instance(&xmap, ref_idx);
									uint32_t rgrp = rinst ? read_u32(rinst) : 0u;
									if (rgrp != 'udlg' && rgrp != 'sbsp' && rgrp != 'scnr')
									{
										visited[ref_idx] = 1;
										queue[q_tail++] = ref_idx;
									}
								}
							}
							else if (f->type == _tag_schema_tag_index && f_off + 4u <= xmap.file_size)
							{
								uint32_t ref_h = read_u32(xmap.data + f_off);
								int32_t ref_idx = (ref_h != 0xFFFFFFFFu) ? (int32_t)(ref_h & 0xFFFFu) : -1;
								if (ref_idx >= 0 && ref_idx < xmap.tag_count && ref_idx < 8192 &&
									!visited[ref_idx] && q_tail < 2048)
								{
									uint8_t const *rinst = src_tag_instance(&xmap, ref_idx);
									uint32_t rgrp = rinst ? read_u32(rinst) : 0u;
									if (rgrp != 'udlg' && rgrp != 'sbsp' && rgrp != 'scnr')
									{
										visited[ref_idx] = 1;
										queue[q_tail++] = ref_idx;
									}
								}
							}
						}
					}
				}
			}
			free(stack);
		}
	}

	/* 2. Allocate root tag definitions (or reuse existing tags in out) */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		uint32_t dst_grp = (xt->fourcc == 'mode') ? 'mod2' : xt->fourcc;
		uint32_t p1 = 0xFFFFFFFFu, p2 = 0xFFFFFFFFu;
		int32_t existing;
		struct tag_schema_group const *sgrp;
		uint32_t root_sz;
		char alloc_name[256];

		if (i == 0 && is_red_beam_variant)
			snprintf(xt->name, sizeof(xt->name), "%s", pobj->tag_path);

		existing = (i > 0 && dst_grp != 'bitm' && dst_grp != 'snd!')
			? out_map_find_tag(out, tag_data_offset, dst_grp, xt->name) : -1;
		if (is_red_beam_variant &&
			(dst_grp == 'mod2' || dst_grp == 'sotr' || dst_grp == 'ligh' || dst_grp == 'lens' || dst_grp == 'bitm'))
		{
			existing = -1;
		}

		if (existing >= 0)
		{
			uint32_t eio = tag_data_offset + 0x28u + (uint32_t)existing * 32u;
			xt->is_reused_existing = 1;
			xt->baked_tag_idx = existing;
			xt->baked_handle = read_u32(out->data + eio + 0x0Cu);
			xt->baked_name_addr = read_u32(out->data + eio + 0x10u);
			continue;
		}

		sgrp = forge_schema_group_get(dst_grp);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		root_sz = (uint32_t)sgrp->definition->size;
		if ((uint64_t)(xt->src_base_addr - xmap.tag_base_addr) + root_sz > xmap.tag_data_size)
			continue;

		xt->def_foff = buf_alloc(out, root_sz, 4);
		if (!xt->def_foff || !out->data)
			continue;
		memcpy(out->data + xt->def_foff,
			xmap.data + xmap.tag_data_offset + (xt->src_base_addr - xmap.tag_base_addr),
			root_sz);

		if (dst_grp == 'vehi' || dst_grp == 'bipd') { p1 = 'unit'; p2 = 'obje'; }
		else if (dst_grp == 'weap' || dst_grp == 'eqip' || dst_grp == 'garb') { p1 = 'item'; p2 = 'obje'; }
		else if (dst_grp == 'scen' || dst_grp == 'proj') { p1 = 'obje'; p2 = 0xFFFFFFFFu; }
		else if (dst_grp == 'mach' || dst_grp == 'ctrl' || dst_grp == 'lifi') { p1 = 'devi'; p2 = 'obje'; }
		else if (dst_grp == 'soso' || dst_grp == 'senv' || dst_grp == 'sgla' || dst_grp == 'schi' ||
				 dst_grp == 'scex' || dst_grp == 'swat' || dst_grp == 'smet' || dst_grp == 'spla' || dst_grp == 'strn' || dst_grp == 'sotr')
		{
			p1 = 'shdr'; p2 = 0xFFFFFFFFu;
			if (!openforge_cb_active_is_mcc())
			{
				int16_t ce_st = cb_ce_shader_type_for_group(dst_grp);
				if (ce_st >= 0 && root_sz >= 0x26u)
					write_s16(out->data + xt->def_foff + 0x24u, ce_st);
			}
		}

		if (is_red_beam_variant && i > 0 &&
			(dst_grp == 'mod2' || dst_grp == 'sotr' || dst_grp == 'ligh' || dst_grp == 'lens' || dst_grp == 'bitm'))
		{
			snprintf(alloc_name, sizeof(alloc_name), "%s__red", xt->name);
		}
		else if (dst_grp == 'bitm' || dst_grp == 'snd!')
			snprintf(alloc_name, sizeof(alloc_name), "%s__xbox", xt->name);
		else
			snprintf(alloc_name, sizeof(alloc_name), "%s", xt->name);

		xt->baked_tag_idx = out_map_alloc_tag_instance(
			out, tag_data_offset, scnr_off,
			dst_grp, p1, p2,
			alloc_name, xt->def_foff, 0u,
			&xt->baked_handle, &xt->baked_name_addr);
	}

	/* 3. Rebase & clone all nested tag_blocks and tag_data, and link tag_references */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		struct tag_schema_group const *sgrp;
		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0)
			continue;
		/* Note: for 'mode', walk the Xbox 'mode' schema first (where parts are 104 bytes),
		 * then step 4 converts each 104-byte Xbox part block into a 132-byte CE 'mod2' part block! */
		sgrp = forge_schema_group_get(xt->fourcc);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		cb_xbox_rebase_and_link_schema(
			out, &xmap, tag_data_offset, sgrp->definition,
			xt->def_foff, 1, xtags, xtag_count, 0);
	}

	/* 4. Convert Xbox 'mode' (104-byte parts) to Custom Edition 'mod2' (132-byte parts) */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		int32_t geom_cnt, shdr_cnt, node_cnt;
		uint32_t geom_addr;
		int g_idx;

		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0 || xt->fourcc != 'mode')
			continue;

		/* Clear parts_have_local_nodes bit (bit 1) and ensure non-zero UV scales */
		write_u32(out->data + xt->def_foff + 0x00u, read_u32(out->data + xt->def_foff + 0x00u) & ~0x02u);
		if (!(read_f32(out->data + xt->def_foff + 0x30u) > 0.0001f))
			write_f32(out->data + xt->def_foff + 0x30u, 1.0f);
		if (!(read_f32(out->data + xt->def_foff + 0x34u) > 0.0001f))
			write_f32(out->data + xt->def_foff + 0x34u, 1.0f);

		node_cnt = read_s32(out->data + xt->def_foff + 0xB8u);
		geom_cnt = read_s32(out->data + xt->def_foff + 0xD0u);
		geom_addr = read_u32(out->data + xt->def_foff + 0xD4u);
		shdr_cnt = read_s32(out->data + xt->def_foff + 0xDCu);

		/* Shift beam emitter root node down by 6.5 world units (~10m in Forge HUD) so its flare collar sits at the placement origin */
		if (is_red_beam_variant || strstr(xt->name, "beam emitter") != NULL)
		{
			uint32_t node_addr = read_u32(out->data + xt->def_foff + 0xBCu);
			if (node_cnt > 0 && node_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t node0_foff = tag_data_offset + (node_addr - CE_TAG_BASE_ADDR);
				if (node0_foff + 156u <= out->size)
					write_f32(out->data + node0_foff + 48u, -6.5f);
			}
		}

		if (geom_cnt > 0 && geom_addr >= CE_TAG_BASE_ADDR)
		{
			uint32_t geom_base_foff = tag_data_offset + (geom_addr - CE_TAG_BASE_ADDR);
			for (g_idx = 0; g_idx < geom_cnt; g_idx++)
			{
				uint32_t g_foff = geom_base_foff + (uint32_t)g_idx * 48u;
				int32_t part_cnt = read_s32(out->data + g_foff + 36u);
				uint32_t old_part_addr = read_u32(out->data + g_foff + 40u);
				uint32_t new_parts_foff;
				int p_idx;

				if (part_cnt <= 0 || old_part_addr < CE_TAG_BASE_ADDR)
				{
					write_s32(out->data + g_foff + 36u, 0);
					write_u32(out->data + g_foff + 40u, 0u);
					continue;
				}
				new_parts_foff = buf_alloc(out, (uint32_t)part_cnt * 132u, 4);
				if (!new_parts_foff || !out->data)
					continue;
				memset(out->data + new_parts_foff, 0, (size_t)part_cnt * 132u);
				geom_base_foff = tag_data_offset + (geom_addr - CE_TAG_BASE_ADDR);
				g_foff = geom_base_foff + (uint32_t)g_idx * 48u;

				for (p_idx = 0; p_idx < part_cnt; p_idx++)
				{
					uint32_t old_p = tag_data_offset + (old_part_addr - CE_TAG_BASE_ADDR) + (uint32_t)p_idx * 104u;
					uint32_t new_p = new_parts_foff + (uint32_t)p_idx * 132u;
					int16_t s_idx = read_s16(out->data + old_p + 0x04u);
					int16_t c_pri = read_s16(out->data + old_p + 0x08u);
					int16_t c_sec = read_s16(out->data + old_p + 0x0Au);
					int gp, matched = 0;

					/* Copy first 0x48 bytes (flags, shader_index, prev/next, centroid, bounds) */
					memcpy(out->data + new_p, out->data + old_p, 0x48u);
					write_u32(out->data + new_p + 0x00u, read_u32(out->data + new_p + 0x00u) & ~0x02u);
					memset(out->data + new_p + 0x20u, 0, 36u);
					if (s_idx < 0 || s_idx >= shdr_cnt)
						write_s16(out->data + new_p + 0x04u, (shdr_cnt > 0) ? 0 : -1);
					out->data[new_p + 0x06u] = 0xFFu;
					out->data[new_p + 0x07u] = 0xFFu;
					if (c_pri < 0 || c_pri >= node_cnt)
						write_s16(out->data + new_p + 0x08u, 0);
					if (c_sec < 0 || c_sec >= node_cnt)
						write_s16(out->data + new_p + 0x0Au, 0);

					for (gp = 0; gp < pobj->ocetags_gpart_count; gp++)
					{
						struct forge_pending_ocetags_gpart const *ogp = &pobj->ocetags_gparts[gp];
						if (ogp->tag_idx == (uint32_t)xt->src_tag_idx &&
							ogp->geom_idx == (uint32_t)g_idx &&
							ogp->part_idx == (uint32_t)p_idx)
						{
							int32_t tri_cnt = (ogp->idx_count >= 2u) ? (int32_t)(ogp->idx_count - 2u) : 1;
							write_s16(out->data + new_p + 0x44u, 1); /* TRIANGLE_BUFFER_TYPE_PRECOMPILED_STRIP */
							write_s32(out->data + new_p + 0x48u, tri_cnt);
							write_u32(out->data + new_p + 0x4Cu, orig_idx_size + ogp->extra_idx_rel_off);
							write_u32(out->data + new_p + 0x50u, orig_idx_size + ogp->extra_idx_rel_off);
							write_s16(out->data + new_p + 0x54u, 4); /* VERTEX_TYPE_MODEL_UNCOMPRESSED */
							write_s32(out->data + new_p + 0x58u, (int32_t)ogp->vtx_count);
							write_u32(out->data + new_p + 0x60u, orig_vtx_size + ogp->extra_vtx_rel_off);
							write_u32(out->data + new_p + 0x64u, orig_vtx_size + ogp->extra_vtx_rel_off);
							matched = 1;
							break;
						}
					}
					if (!matched)
					{
						write_s16(out->data + new_p + 0x44u, 1);
						write_s32(out->data + new_p + 0x48u, 0);
						write_s16(out->data + new_p + 0x54u, 4);
						write_s32(out->data + new_p + 0x58u, 0);
					}
				}
				write_u32(out->data + g_foff + 40u, CE_TAG_BASE_ADDR + (new_parts_foff - tag_data_offset));
			}
		}
	}

	/* 5. Convert Xbox 'bitm' raw pixel data into CE format and embed in out */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		int32_t b_cnt;
		uint32_t b_addr;
		int b_idx;

		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0 || xt->fourcc != 'bitm')
			continue;

		b_cnt = read_s32(out->data + xt->def_foff + 0x60u);
		b_addr = read_u32(out->data + xt->def_foff + 0x64u);
		if (b_cnt <= 0 || b_addr < CE_TAG_BASE_ADDR)
			continue;

		for (b_idx = 0; b_idx < b_cnt; b_idx++)
		{
			uint32_t bd_foff = tag_data_offset + (b_addr - CE_TAG_BASE_ADDR) + (uint32_t)b_idx * 48u;
			int16_t w = read_s16(out->data + bd_foff + 0x04u);
			int16_t h = read_s16(out->data + bd_foff + 0x06u);
			int16_t d = read_s16(out->data + bd_foff + 0x08u);
			int16_t type = read_s16(out->data + bd_foff + 0x0Au);
			int16_t fmt = read_s16(out->data + bd_foff + 0x0Cu);
			uint16_t flg = read_u16(out->data + bd_foff + 0x0Eu);
			int16_t mips = read_s16(out->data + bd_foff + 0x14u);
			uint32_t raw_off = read_u32(out->data + bd_foff + 0x18u) & 0x7FFFFFFFu;
			uint32_t ce_sz = 0;
			uint8_t *ce_pix = NULL;

			if (raw_off < xmap.file_size)
			{
				ce_pix = cb_unpack_xbox_bitmap_to_ce(
					xmap.data + raw_off, xmap.file_size - raw_off,
					w, h, d, type, fmt, flg, mips, &ce_sz);
			}
			if (ce_pix && ce_sz > 0)
			{
				uint16_t new_flg = (uint16_t)((flg & 0x00FFu) & ~0x0008u) | 0x0080u;
				if (is_red_beam_variant && fmt == 14 &&
					(strstr(xt->name, "jackal shield") != NULL || strstr(xt->name, "static blue") != NULL))
				{
					cb_tint_dxt1_blue_to_red(ce_pix, ce_sz);
				}
				bd_foff = tag_data_offset + (b_addr - CE_TAG_BASE_ADDR) + (uint32_t)b_idx * 48u;
				write_u16(out->data + bd_foff + 0x0Eu, new_flg);
				write_u32(out->data + bd_foff + 0x18u, 0u);
				write_u32(out->data + bd_foff + 0x1Cu, ce_sz);
				write_u32(out->data + bd_foff + 0x20u, xt->baked_handle);
				write_u32(out->data + bd_foff + 0x24u, 0u);
				write_u32(out->data + bd_foff + 0x28u, 0u);
				cb_alloc_deferred_media(ce_pix, ce_sz, 32, bd_foff + 0x18u);
			}
			free(ce_pix);
		}

		/* Ensure OpenCE's reordered_bitmaps_find sees this Xbox bitmap as drawn_otherwise
		 * so its Xbox multipurpose/meter RGBA channels are never reordered as Custom Edition! */
		{
			uint32_t guard_foff = buf_alloc(out, 440u, 4);
			if (guard_foff && out->data)
			{
				struct tag_schema_group const *soso_grp = forge_schema_group_get('soso');
				char guard_name[256];
				memset(out->data + guard_foff, 0, 440u);
				if (soso_grp && soso_grp->definition)
					out_map_init_schema_null_refs(out, tag_data_offset, soso_grp->definition, guard_foff, 1);
				write_s16(out->data + guard_foff + 0x24u, 4); /* _shader_type_model */
				write_u32(out->data + guard_foff + 0xA4u + 0u, 'bitm');
				write_u32(out->data + guard_foff + 0xA4u + 4u, xt->baked_name_addr);
				write_u32(out->data + guard_foff + 0xA4u + 8u, 0u);
				write_u32(out->data + guard_foff + 0xA4u + 12u, xt->baked_handle);
				snprintf(guard_name, sizeof(guard_name), "%s__xbox_ch_guard", xt->name);
				out_map_alloc_tag_instance(
					out, tag_data_offset, scnr_off,
					'soso', 'shdr', 0xFFFFFFFFu,
					guard_name, guard_foff, 0u,
					NULL, NULL);
			}
		}
	}

	/* 6. Copy Xbox 'snd!' raw audio samples (already Xbox ADPCM) and embed in out */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		int32_t pr_cnt;
		uint32_t pr_addr;
		int pr_i;

		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0 || xt->fourcc != 'snd!')
			continue;

		pr_cnt = read_s32(out->data + xt->def_foff + 0x98u);
		pr_addr = read_u32(out->data + xt->def_foff + 0x9Cu);
		if (pr_cnt <= 0 || pr_addr < CE_TAG_BASE_ADDR)
			continue;

		for (pr_i = 0; pr_i < pr_cnt; pr_i++)
		{
			uint32_t pr_foff = tag_data_offset + (pr_addr - CE_TAG_BASE_ADDR) + (uint32_t)pr_i * 72u;
			int32_t pm_cnt = read_s32(out->data + pr_foff + 0x3Cu);
			uint32_t pm_addr = read_u32(out->data + pr_foff + 0x40u);
			int pm_i;

			if (pm_cnt <= 0 || pm_addr < CE_TAG_BASE_ADDR)
				continue;
			for (pm_i = 0; pm_i < pm_cnt; pm_i++)
			{
				uint32_t pm_foff = tag_data_offset + (pm_addr - CE_TAG_BASE_ADDR) + (uint32_t)pm_i * 124u;
				int32_t smp_sz = read_s32(out->data + pm_foff + 0x40u);
				uint32_t smp_off = read_u32(out->data + pm_foff + 0x48u) & 0x7FFFFFFFu;

				/* Set tag_index0 (+0x34) and tag_index1 (+0x3C) to baked_handle */
				write_u32(out->data + pm_foff + 0x34u, xt->baked_handle);
				write_u32(out->data + pm_foff + 0x3Cu, xt->baked_handle);
				/* Clear mouth_data (+0x54) and subtitle_data (+0x68) */
				memset(out->data + pm_foff + 0x54u, 0, 40u);

				if (smp_sz > 0 && (uint64_t)smp_off + (uint64_t)smp_sz <= xmap.file_size)
				{
					uint32_t use_sz = (uint32_t)smp_sz;
					write_s32(out->data + pm_foff + 0x40u, (int32_t)use_sz);
					/* Bit 0 (1u) is SOUND_SAMPLES_IN_RESOURCE_MAP_BIT; 0u means embedded in this .map! */
					write_u32(out->data + pm_foff + 0x44u, 0u);
					write_u32(out->data + pm_foff + 0x48u, 0u);
					write_u32(out->data + pm_foff + 0x4Cu, 0u);
					write_u32(out->data + pm_foff + 0x50u, 0u);
					cb_alloc_deferred_media(xmap.data + smp_off, use_sz, 16, pm_foff + 0x48u);
				}
				else
				{
					memset(out->data + pm_foff + 0x40u, 0, 20u);
				}
			}
		}
	}

	/* 7. Apply light / door / vehicle patches so baked tags work identically in halo.exe */
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0)
			continue;

		if (xt->fourcc == 'ligh')
		{
			uint32_t flags = read_u32(out->data + xt->def_foff + 0x00u);
			float rad = read_f32(out->data + xt->def_foff + 0x04u);
			flags |= 0x01u; /* _light_definition_dynamic_bit */
			write_u32(out->data + xt->def_foff + 0x00u, flags);
			if (rad < 4.5f)
				write_f32(out->data + xt->def_foff + 0x04u, 4.5f);
			write_f32(out->data + xt->def_foff + 0x08u, 1.0f);
			write_f32(out->data + xt->def_foff + 0x0Cu, 1.0f);
			if (is_red_beam_variant)
			{
				write_f32(out->data + xt->def_foff + 0x38u, 1.0f);
				write_f32(out->data + xt->def_foff + 0x3Cu, 1.0f);
				write_f32(out->data + xt->def_foff + 0x40u, 0.12f);
				write_f32(out->data + xt->def_foff + 0x44u, 0.08f);
				write_f32(out->data + xt->def_foff + 0x48u, 1.0f);
				write_f32(out->data + xt->def_foff + 0x4Cu, 1.0f);
				write_f32(out->data + xt->def_foff + 0x50u, 0.18f);
				write_f32(out->data + xt->def_foff + 0x54u, 0.10f);
			}
			else if (read_f32(out->data + xt->def_foff + 0x3Cu) <= 0.01f &&
				read_f32(out->data + xt->def_foff + 0x40u) <= 0.01f &&
				read_f32(out->data + xt->def_foff + 0x44u) <= 0.01f)
			{
				write_f32(out->data + xt->def_foff + 0x38u, 1.0f);
				write_f32(out->data + xt->def_foff + 0x3Cu, 1.0f);
				write_f32(out->data + xt->def_foff + 0x40u, 0.96f);
				write_f32(out->data + xt->def_foff + 0x44u, 0.88f);
				write_f32(out->data + xt->def_foff + 0x48u, 1.0f);
				write_f32(out->data + xt->def_foff + 0x4Cu, 1.0f);
				write_f32(out->data + xt->def_foff + 0x50u, 0.96f);
				write_f32(out->data + xt->def_foff + 0x54u, 0.88f);
			}
		}
		else if (xt->fourcc == 'lens' && is_red_beam_variant)
		{
			int32_t refl_cnt = read_s32(out->data + xt->def_foff + 0xC4u);
			uint32_t refl_addr = read_u32(out->data + xt->def_foff + 0xC8u);
			if (refl_cnt > 0 && refl_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t refl_base = tag_data_offset + (refl_addr - CE_TAG_BASE_ADDR);
				int r_idx;
				for (r_idx = 0; r_idx < refl_cnt; r_idx++)
				{
					uint32_t rf = refl_base + (uint32_t)r_idx * 128u;
					if (rf + 128u <= out->size)
					{
						write_f32(out->data + rf + 0x40u, 1.0f);
						write_f32(out->data + rf + 0x44u, 1.0f);
						write_f32(out->data + rf + 0x48u, 0.12f);
						write_f32(out->data + rf + 0x4Cu, 0.08f);
						write_f32(out->data + rf + 0x50u, 1.0f);
						write_f32(out->data + rf + 0x54u, 1.0f);
						write_f32(out->data + rf + 0x58u, 0.18f);
						write_f32(out->data + rf + 0x5Cu, 0.10f);
						write_f32(out->data + rf + 0x60u, 1.0f);
						write_f32(out->data + rf + 0x64u, 1.0f);
						write_f32(out->data + rf + 0x68u, 0.12f);
						write_f32(out->data + rf + 0x6Cu, 0.08f);
					}
				}
			}
		}
		else if (xt->fourcc == 'scen' || xt->fourcc == 'lifi') { if (read_f32(out->data + xt->def_foff + 0x04u) < 1.5f) write_f32(out->data + xt->def_foff + 0x04u, 1.5f); if (read_f32(out->data + xt->def_foff + 0x104u) < 8.0f) write_f32(out->data + xt->def_foff + 0x104u, 8.0f); } else if (0)
		{
			if (read_f32(out->data + xt->def_foff + 0x04u) < 0.45f)
				write_f32(out->data + xt->def_foff + 0x04u, 0.45f);
			if (read_f32(out->data + xt->def_foff + 0x104u) < 1.5f)
				write_f32(out->data + xt->def_foff + 0x104u, 1.5f);
		}
		else if (xt->fourcc == 'mach')
		{
			int16_t mtype = read_s16(out->data + xt->def_foff + 0x290u);
			if (read_f32(out->data + xt->def_foff + 0x04u) < 1.5f)
				write_f32(out->data + xt->def_foff + 0x04u, 1.5f);
			if (read_f32(out->data + xt->def_foff + 0x104u) < 8.0f)
				write_f32(out->data + xt->def_foff + 0x104u, 8.0f);
			if (read_f32(out->data + xt->def_foff + 0x04u) < 0.45f)
				write_f32(out->data + xt->def_foff + 0x04u, 0.45f);
			if (read_f32(out->data + xt->def_foff + 0x104u) < 1.5f)
				write_f32(out->data + xt->def_foff + 0x104u, 1.5f);
			if (is_red_beam_variant || strstr(xt->name, "beam emitter") != NULL)
			{
				write_f32(out->data + xt->def_foff + 0x04u, 65.0f);  /* bounding_radius */
				write_f32(out->data + xt->def_foff + 0x10u, 0.0f);   /* bounding_offset.z */
				write_f32(out->data + xt->def_foff + 0x104u, 65.0f); /* render_bounding_radius */
			}
			if (mtype == 0 || strstr(xt->name, "door") != NULL)
			{
				write_s16(out->data + xt->def_foff + 0x290u, 0);    /* _machine_type_door */
				write_f32(out->data + xt->def_foff + 0x21Cu, 2.5f); /* device.automatic_activation_radius */
				write_u16(out->data + xt->def_foff + 0x292u,
					(uint16_t)(read_u16(out->data + xt->def_foff + 0x292u) | 0x0003u));
				write_f32(out->data + xt->def_foff + 0x294u, 3.0f); /* machine.door_open_time */
				write_s32(out->data + xt->def_foff + 0x320u, 90);   /* machine.runtime_door_open_ticks */
			}
		}
		else if (xt->fourcc == 'antr')
		{
			/* Clear _animation_world_relative_bit (0x0002) on scenery/character animations (e.g. flood_captain in d20)
			 * so placed objects render at their placed world position rather than teleporting to campaign cutscene coordinates. */
			int32_t anim_cnt = read_s32(out->data + xt->def_foff + 0x74u);
			uint32_t anim_addr = read_u32(out->data + xt->def_foff + 0x78u);
			float n0_tx = 0.0f, n0_ty = 0.0f, n0_tz = 0.0f;
			int m_k, a_idx;

			for (m_k = 0; m_k < xtag_count; m_k++)
			{
				if (xtags[m_k].fourcc == 'mode' && xtags[m_k].def_foff)
				{
					int32_t n_cnt = read_s32(out->data + xtags[m_k].def_foff + 0xB8u);
					uint32_t n_addr = read_u32(out->data + xtags[m_k].def_foff + 0xBCu);
					if (n_cnt > 0 && n_addr >= CE_TAG_BASE_ADDR)
					{
						uint32_t n0_foff = tag_data_offset + (n_addr - CE_TAG_BASE_ADDR);
						if (n0_foff + 156u <= out->size)
						{
							float tx = read_f32(out->data + n0_foff + 40u);
							float ty = read_f32(out->data + n0_foff + 44u);
							float tz = read_f32(out->data + n0_foff + 48u);
							if (tx > -10.0f && tx < 10.0f && ty > -10.0f && ty < 10.0f && tz > -10.0f && tz < 10.0f)
							{
								n0_tx = tx;
								n0_ty = ty;
								n0_tz = tz;
							}
						}
					}
					break;
				}
			}

			if (anim_cnt > 0 && anim_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t anim_base = tag_data_offset + (anim_addr - CE_TAG_BASE_ADDR);
				for (a_idx = 0; a_idx < anim_cnt; a_idx++)
				{
					uint32_t af = anim_base + (uint32_t)a_idx * 180u;
					uint16_t aflags;
					if (af + 180u > out->size)
						break;
					aflags = read_u16(out->data + af + 0x3Au);
					if (aflags & 0x0002u)
					{
						write_u16(out->data + af + 0x3Au, (uint16_t)(aflags & ~0x0002u));
						if (!(aflags & 0x0001u))
						{
							uint32_t trans_flags0 = read_u32(out->data + af + 0x5Cu);
							uint32_t rot_flags0 = read_u32(out->data + af + 0x64u);
							uint32_t n0_trans_off = (rot_flags0 & 1u) ? 0u : 8u;
							if (!(trans_flags0 & 1u))
							{
								int32_t def_sz = read_s32(out->data + af + 0x80u);
								uint32_t def_addr = read_u32(out->data + af + 0x88u);
								if (def_sz >= (int32_t)(n0_trans_off + 12u) && def_addr >= CE_TAG_BASE_ADDR)
								{
									uint32_t d_foff = tag_data_offset + (def_addr - CE_TAG_BASE_ADDR) + n0_trans_off;
									if (d_foff + 12u <= out->size)
									{
										write_f32(out->data + d_foff + 0u, n0_tx);
										write_f32(out->data + d_foff + 4u, n0_ty);
										write_f32(out->data + d_foff + 8u, n0_tz);
									}
								}
							}
							else
							{
								int16_t frame_cnt = read_s16(out->data + af + 0x24u);
								int16_t frame_sz = read_s16(out->data + af + 0x26u);
								int32_t fdata_sz = read_s32(out->data + af + 0x94u);
								uint32_t fdata_addr = read_u32(out->data + af + 0x9Cu);
								if (frame_cnt > 0 && frame_sz >= (int16_t)(n0_trans_off + 12u) &&
									fdata_sz > 0 && fdata_addr >= CE_TAG_BASE_ADDR)
								{
									uint32_t fb_foff = tag_data_offset + (fdata_addr - CE_TAG_BASE_ADDR);
									int f_i;
									for (f_i = 0; f_i < frame_cnt; f_i++)
									{
										uint32_t f_off = (uint32_t)f_i * (uint32_t)frame_sz + n0_trans_off;
										if (f_off + 12u <= (uint32_t)fdata_sz && fb_foff + f_off + 12u <= out->size)
										{
											write_f32(out->data + fb_foff + f_off + 0u, n0_tx);
											write_f32(out->data + fb_foff + f_off + 4u, n0_ty);
											write_f32(out->data + fb_foff + f_off + 8u, n0_tz);
										}
									}
								}
							}
						}
					}
				}
			}
		}
		else if (xt->fourcc == 'vehi')
		{
			cb_patch_baked_vehicle_for_driving(out, tag_data_offset, xt->def_foff, 0x3F0u, xt->name);
		}
	}

	root_baked_idx = xtags[0].baked_tag_idx;
	free(xtags);
	forge_source_map_close(&xmap);
	return root_baked_idx;
}

struct cb_mcc_bitm_track
{
	unsigned mask; /* 1=ordinary, 2=gbx_multi, 4=gbx_meter, 8=xbox_order */
	int guard_emitted;
	uint32_t clone_handle[2];   /* 0=gbx_multi, 1=gbx_meter */
	uint32_t clone_name_addr[2];
	uint32_t clone_def_foff[2];
};

static int cb_find_xtag_by_handle(
	struct cb_xbox_bake_tag const *xtags,
	int xtag_count,
	uint32_t baked_handle)
{
	int i;
	if (baked_handle == 0xFFFFFFFFu)
		return -1;
	for (i = 0; i < xtag_count; i++)
	{
		if (xtags[i].baked_tag_idx >= 0 && xtags[i].baked_handle == baked_handle)
			return i;
	}
	return -1;
}

static int cb_find_deferred_media_rel_off(uint32_t field_foff, uint32_t *out_rel)
{
	int i;
	for (i = s_cb_media_patch_count - 1; i >= 0; i--)
	{
		if (s_cb_media_patches[i].field_foff == field_foff)
		{
			if (out_rel) *out_rel = s_cb_media_patches[i].media_rel_off;
			return 1;
		}
	}
	return 0;
}

static void cb_mcc_clone_baked_bitm(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct cb_xbox_bake_tag const *src_xt,
	int slot,
	struct cb_mcc_bitm_track *tr)
{
	uint32_t new_def_foff, new_hdl = 0xFFFFFFFFu, new_naddr = 0u;
	uint32_t seq_cnt, seq_addr, bmp_cnt, bmp_addr;
	uint32_t new_seq_foff = 0u, new_bmp_foff = 0u;
	char cname[256];
	uint32_t i;

	if (!out || !out->data || !src_xt || src_xt->def_foff == 0 || !tr)
		return;
	if (tr->clone_handle[slot] != 0u && tr->clone_handle[slot] != 0xFFFFFFFFu)
		return;

	new_def_foff = buf_alloc(out, 0x6Cu, 4);
	if (!new_def_foff || !out->data)
		return;
	memcpy(out->data + new_def_foff, out->data + src_xt->def_foff, 0x6Cu);
	memset(out->data + new_def_foff + 0x1Cu, 0, 20u); /* import_bitmap */
	memset(out->data + new_def_foff + 0x30u, 0, 20u); /* pixel_data */

	snprintf(cname, sizeof(cname), "%s__mcc_%s", src_xt->name, (slot == 0) ? "multi" : "meter");
	if (out_map_alloc_tag_instance(out, tag_data_offset, scnr_off, 'bitm', 0xFFFFFFFFu, 0xFFFFFFFFu,
			cname, new_def_foff, 0u, &new_hdl, &new_naddr) < 0)
		return;

	seq_cnt = (uint32_t)read_s32(out->data + new_def_foff + 0x54u);
	seq_addr = read_u32(out->data + new_def_foff + 0x58u);
	if (seq_cnt > 0u && seq_cnt <= 256u && seq_addr >= CE_TAG_BASE_ADDR)
	{
		uint32_t src_seq_foff = tag_data_offset + (seq_addr - CE_TAG_BASE_ADDR);
		new_seq_foff = buf_alloc(out, seq_cnt * 64u, 4);
		if (new_seq_foff && out->data)
		{
			memcpy(out->data + new_seq_foff, out->data + src_seq_foff, (size_t)seq_cnt * 64u);
			write_u32(out->data + new_def_foff + 0x58u, CE_TAG_BASE_ADDR + (new_seq_foff - tag_data_offset));
			write_u32(out->data + new_def_foff + 0x5Cu, 0u);
			for (i = 0; i < seq_cnt; i++)
			{
				uint32_t sq = new_seq_foff + i * 64u;
				uint32_t sp_cnt = (uint32_t)read_s32(out->data + sq + 0x34u);
				uint32_t sp_addr = read_u32(out->data + sq + 0x38u);
				if (sp_cnt > 0u && sp_cnt <= 4096u && sp_addr >= CE_TAG_BASE_ADDR)
				{
					uint32_t src_sp = tag_data_offset + (sp_addr - CE_TAG_BASE_ADDR);
					uint32_t new_sp = buf_alloc(out, sp_cnt * 32u, 4);
					if (new_sp && out->data)
					{
						sq = new_seq_foff + i * 64u;
						memcpy(out->data + new_sp, out->data + src_sp, (size_t)sp_cnt * 32u);
						write_u32(out->data + sq + 0x38u, CE_TAG_BASE_ADDR + (new_sp - tag_data_offset));
						write_u32(out->data + sq + 0x3Cu, 0u);
					}
				}
			}
		}
	}

	bmp_cnt = (uint32_t)read_s32(out->data + new_def_foff + 0x60u);
	bmp_addr = read_u32(out->data + new_def_foff + 0x64u);
	if (bmp_cnt > 0u && bmp_cnt <= 256u && bmp_addr >= CE_TAG_BASE_ADDR)
	{
		uint32_t src_bmp_foff = tag_data_offset + (bmp_addr - CE_TAG_BASE_ADDR);
		new_bmp_foff = buf_alloc(out, bmp_cnt * 48u, 4);
		if (new_bmp_foff && out->data)
		{
			memcpy(out->data + new_bmp_foff, out->data + src_bmp_foff, (size_t)bmp_cnt * 48u);
			write_u32(out->data + new_def_foff + 0x64u, CE_TAG_BASE_ADDR + (new_bmp_foff - tag_data_offset));
			write_u32(out->data + new_def_foff + 0x68u, 0u);
			for (i = 0; i < bmp_cnt; i++)
			{
				uint32_t old_bd = src_bmp_foff + i * 48u;
				uint32_t new_bd = new_bmp_foff + i * 48u;
				uint32_t rel_off = 0u;
				write_u32(out->data + new_bd + 0x20u, new_hdl);
				if (cb_find_deferred_media_rel_off(old_bd + 0x18u, &rel_off) &&
					s_cb_media_patch_count < CB_MAX_MEDIA_PATCHES)
				{
					s_cb_media_patches[s_cb_media_patch_count].field_foff = new_bd + 0x18u;
					s_cb_media_patches[s_cb_media_patch_count].media_rel_off = rel_off;
					s_cb_media_patch_count++;
				}
			}
		}
	}

	tr->clone_handle[slot] = new_hdl;
	tr->clone_name_addr[slot] = new_naddr;
	tr->clone_def_foff[slot] = new_def_foff;
}

static void cb_mcc_track_ref(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t ref_foff,
	unsigned bit_mask,
	int repoint_slot,
	struct cb_xbox_bake_tag const *xtags,
	int xtag_count,
	struct cb_mcc_bitm_track *btrack)
{
	uint32_t hdl;
	int xi;

	if (!out || !out->data || ref_foff + 16u > out->size)
		return;
	hdl = read_u32(out->data + ref_foff + 12u);
	xi = cb_find_xtag_by_handle(xtags, xtag_count, hdl);
	if (xi < 0 || xtags[xi].fourcc != 'bitm' || xtags[xi].is_reused_existing)
		return;
	if (repoint_slot < 0)
	{
		btrack[xi].mask |= bit_mask;
	}
	else if ((btrack[xi].mask & ~bit_mask) != 0u)
	{
		cb_mcc_clone_baked_bitm(out, tag_data_offset, scnr_off, &xtags[xi], repoint_slot, &btrack[xi]);
		if (btrack[xi].clone_handle[repoint_slot] != 0u &&
			btrack[xi].clone_handle[repoint_slot] != 0xFFFFFFFFu)
		{
			write_u32(out->data + ref_foff + 0u, 'bitm');
			write_u32(out->data + ref_foff + 4u, btrack[xi].clone_name_addr[repoint_slot]);
			write_u32(out->data + ref_foff + 8u, 0u);
			write_u32(out->data + ref_foff + 12u, btrack[xi].clone_handle[repoint_slot]);
		}
	}
}

static void cb_mcc_bake_scan_usages(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct cb_xbox_bake_tag const *xtags,
	int xtag_count,
	struct cb_mcc_bitm_track *btrack,
	int pass)
{
	int i;
	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag const *xt = &xtags[i];
		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0)
			continue;
		if (xt->fourcc == 'soso')
		{
			uint16_t sflags = read_u16(out->data + xt->def_foff + 0x28u);
			int is_xbox = (sflags & 0x40u) != 0;
			if (pass == 0)
			{
				cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + 0xA4u, 1u, -1, xtags, xtag_count, btrack);
				cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + 0xBCu, is_xbox ? 8u : 2u, -1, xtags, xtag_count, btrack);
				cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + 0xDCu, 1u, -1, xtags, xtag_count, btrack);
				cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + 0x164u, 1u, -1, xtags, xtag_count, btrack);
			}
			else if (!is_xbox)
			{
				cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + 0xBCu, 2u, 0, xtags, xtag_count, btrack);
			}
		}
		else if (xt->fourcc == 'wphi')
		{
			int32_t cnt, k;
			uint32_t addr;
			if (pass == 0)
			{
				cnt = read_s32(out->data + xt->def_foff + 0x60u);
				addr = read_u32(out->data + xt->def_foff + 0x64u);
				for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off,
						tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0xB4u + 0x24u + 0x24u,
						1u, -1, xtags, xtag_count, btrack);
				cnt = read_s32(out->data + xt->def_foff + 0x84u);
				addr = read_u32(out->data + xt->def_foff + 0x88u);
				for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off,
						tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0x68u + 0x24u,
						1u, -1, xtags, xtag_count, btrack);
				cnt = read_s32(out->data + xt->def_foff + 0x90u);
				addr = read_u32(out->data + xt->def_foff + 0x94u);
				for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off,
						tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0x68u + 0x24u,
						1u, -1, xtags, xtag_count, btrack);
			}
			cnt = read_s32(out->data + xt->def_foff + 0x6Cu);
			addr = read_u32(out->data + xt->def_foff + 0x70u);
			for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
			{
				uint32_t el = tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0xB4u + 0x24u;
				int is_xbox_m = (out->data[el + 0x44u] & 0x20u) != 0;
				if (pass == 0)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, el + 0x24u, is_xbox_m ? 8u : 4u, -1, xtags, xtag_count, btrack);
				else if (!is_xbox_m)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, el + 0x24u, 4u, 1, xtags, xtag_count, btrack);
			}
		}
		else if (xt->fourcc == 'unhi')
		{
			static unsigned const s_stat_offs[] = { 0x024u, 0x08Cu, 0x17Cu, 0x26Cu, 0x2D4u };
			static unsigned const s_met_offs[] = { 0x0F4u, 0x1E4u };
			int n;
			int32_t cnt, k;
			uint32_t addr;
			if (pass == 0)
			{
				for (n = 0; n < (int)(sizeof(s_stat_offs) / sizeof(s_stat_offs[0])); n++)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, xt->def_foff + s_stat_offs[n] + 0x24u, 1u, -1, xtags, xtag_count, btrack);
				cnt = read_s32(out->data + xt->def_foff + 0x3A4u);
				addr = read_u32(out->data + xt->def_foff + 0x3A8u);
				for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off,
						tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0x84u + 0x24u,
						1u, -1, xtags, xtag_count, btrack);
			}
			for (n = 0; n < (int)(sizeof(s_met_offs) / sizeof(s_met_offs[0])); n++)
			{
				uint32_t el = xt->def_foff + s_met_offs[n];
				int is_xbox_m = (out->data[el + 0x44u] & 0x20u) != 0;
				if (pass == 0)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, el + 0x24u, is_xbox_m ? 8u : 4u, -1, xtags, xtag_count, btrack);
				else if (!is_xbox_m)
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, el + 0x24u, 4u, 1, xtags, xtag_count, btrack);
			}
			cnt = read_s32(out->data + xt->def_foff + 0x3CCu);
			addr = read_u32(out->data + xt->def_foff + 0x3D0u);
			for (k = 0; k < cnt && addr >= CE_TAG_BASE_ADDR; k++)
			{
				uint32_t am = tag_data_offset + (addr - CE_TAG_BASE_ADDR) + (uint32_t)k * 0x144u;
				int is_xbox_m = (out->data[am + 0x7Cu + 0x44u] & 0x20u) != 0;
				if (pass == 0)
				{
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, am + 0x14u + 0x24u, 1u, -1, xtags, xtag_count, btrack);
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, am + 0x7Cu + 0x24u, is_xbox_m ? 8u : 4u, -1, xtags, xtag_count, btrack);
				}
				else if (!is_xbox_m)
				{
					cb_mcc_track_ref(out, tag_data_offset, scnr_off, am + 0x7Cu + 0x24u, 4u, 1, xtags, xtag_count, btrack);
				}
			}
		}
	}
}

static int32_t out_map_bake_ce_or_mcc_tag_closure(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t orig_vtx_size,
	uint32_t orig_idx_size,
	struct forge_pending_bake_obj const *pobj)
{
	struct forge_source_map xmap;
	FILE *mcc_fp = NULL;
	struct mcc_runtime *mcc_rt = NULL;
	FILE *bitm_ext_fp = NULL;
	FILE *snd_ext_fp = NULL;
	int is_mcc = 0;
	int32_t root_src_idx;
	struct cb_xbox_bake_tag *xtags = NULL;
	int xtag_count = 0, xtag_cap = 8192;
	uint8_t *visited = NULL;
	int32_t *queue = NULL;
	int q_head = 0, q_tail = 0, q_cap = 8192;
	struct cb_mcc_bitm_track *btrack = NULL;
	int i;
	int32_t root_baked_idx = -1;

	if (!out || !out->data || !pobj || !pobj->xbox_map_path[0])
		return -1;

	if (cb_peek_map_version(pobj->xbox_map_path) == 13u)
	{
		is_mcc = 1;
		if (!cb_open_mcc_shim(pobj->xbox_map_path, &mcc_fp, &mcc_rt, &xmap))
			return -1;
	}
	else
	{
		if (!forge_source_map_open(pobj->xbox_map_path, &xmap))
			return -1;
	}

	root_src_idx = src_map_find_tag_or_variant(&xmap, pobj->group_tag, pobj->tag_path);
	if (root_src_idx < 0 || root_src_idx >= xmap.tag_count)
	{
		if (is_mcc) { mcc_forge_browser_close(mcc_rt); fclose(mcc_fp); }
		else forge_source_map_close(&xmap);
		return -1;
	}

	xtags = (struct cb_xbox_bake_tag *)calloc((size_t)xtag_cap, sizeof(struct cb_xbox_bake_tag));
	visited = (uint8_t *)calloc((size_t)xmap.tag_count, 1u);
	queue = (int32_t *)malloc((size_t)q_cap * sizeof(int32_t));
	if (!xtags || !visited || !queue)
	{
		free(xtags);
		free(visited);
		free(queue);
		if (is_mcc) { mcc_forge_browser_close(mcc_rt); fclose(mcc_fp); }
		else forge_source_map_close(&xmap);
		return -1;
	}

	visited[root_src_idx] = 1;
	queue[q_tail++] = root_src_idx;

	while (q_head < q_tail && xtag_count < xtag_cap)
	{
		int32_t tidx = queue[q_head++];
		uint8_t const *inst = src_tag_instance(&xmap, tidx);
		uint32_t fourcc, daddr;
		char const *nm;
		struct cb_xbox_bake_tag *xt;
		if (!inst) continue;
		fourcc = read_u32(inst + 0x00u);
		daddr = read_u32(inst + 0x14u);
		if (daddr < xmap.tag_base_addr || daddr >= xmap.tag_base_addr + xmap.tag_data_size)
			continue;
		nm = src_tag_name(&xmap, tidx);

		xt = &xtags[xtag_count++];
		memset(xt, 0, sizeof(*xt));
		xt->src_tag_idx = tidx;
		xt->fourcc = fourcc;
		snprintf(xt->name, sizeof(xt->name), "%s", nm ? nm : "");
		xt->src_base_addr = daddr;
		xt->baked_tag_idx = -1;
		xt->baked_handle = 0xFFFFFFFFu;

		cb_enqueue_schema_refs(&xmap, fourcc, daddr, visited, queue, &q_tail, q_cap);
	}
	free(visited);
	free(queue);
	visited = NULL;
	queue = NULL;

	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		uint32_t dst_grp = (xt->fourcc == 'mode') ? 'mod2' : xt->fourcc;
		uint32_t p1 = 0xFFFFFFFFu, p2 = 0xFFFFFFFFu;
		int32_t existing;
		struct tag_schema_group const *sgrp;
		uint32_t root_sz;
		char alloc_name[256];

		existing = (i > 0 && dst_grp != 'bitm' && dst_grp != 'snd!' && dst_grp != 'wphi' &&
			dst_grp != 'unhi' && dst_grp != 'grhi' && dst_grp != 'hud#' && dst_grp != 'hudg')
			? out_map_find_tag(out, tag_data_offset, dst_grp, xt->name) : -1;

		if (existing >= 0)
		{
			uint32_t eio = tag_data_offset + 0x28u + (uint32_t)existing * 32u;
			xt->is_reused_existing = 1;
			xt->baked_tag_idx = existing;
			xt->baked_handle = read_u32(out->data + eio + 0x0Cu);
			xt->baked_name_addr = read_u32(out->data + eio + 0x10u);
			continue;
		}

		sgrp = forge_schema_group_get(dst_grp);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		root_sz = (uint32_t)sgrp->definition->size;
		if ((uint64_t)(xt->src_base_addr - xmap.tag_base_addr) + root_sz > xmap.tag_data_size)
			continue;

		xt->def_foff = buf_alloc(out, root_sz, 4);
		if (!xt->def_foff || !out->data)
			continue;
		memcpy(out->data + xt->def_foff,
			xmap.data + xmap.tag_data_offset + (xt->src_base_addr - xmap.tag_base_addr), root_sz);

		if (dst_grp == 'vehi' || dst_grp == 'bipd') { p1 = 'unit'; p2 = 'obje'; }
		else if (dst_grp == 'weap' || dst_grp == 'eqip' || dst_grp == 'garb') { p1 = 'item'; p2 = 'obje'; }
		else if (dst_grp == 'scen' || dst_grp == 'proj') { p1 = 'obje'; p2 = 0xFFFFFFFFu; }
		else if (dst_grp == 'mach' || dst_grp == 'ctrl' || dst_grp == 'lifi') { p1 = 'devi'; p2 = 'obje'; }
		else if (dst_grp == 'soso' || dst_grp == 'senv' || dst_grp == 'sgla' || dst_grp == 'schi' ||
				 dst_grp == 'scex' || dst_grp == 'swat' || dst_grp == 'smet' || dst_grp == 'spla' || dst_grp == 'strn' || dst_grp == 'sotr')
		{
			p1 = 'shdr'; p2 = 0xFFFFFFFFu;
			if (!openforge_cb_active_is_mcc())
			{
				int16_t ce_st = cb_ce_shader_type_for_group(dst_grp);
				if (ce_st >= 0 && root_sz >= 0x26u)
					write_s16(out->data + xt->def_foff + 0x24u, ce_st);
			}
		}

		if (dst_grp == 'bitm' || dst_grp == 'snd!' || (is_mcc && i > 0 && (dst_grp == 'wphi' || dst_grp == 'unhi' || dst_grp == 'grhi' || dst_grp == 'hud#' || dst_grp == 'hudg')))
			snprintf(alloc_name, sizeof(alloc_name), "%s__%s", xt->name, is_mcc ? "mcc" : "ce");
		else
			snprintf(alloc_name, sizeof(alloc_name), "%s", xt->name);

		xt->baked_tag_idx = out_map_alloc_tag_instance(
			out, tag_data_offset, scnr_off, dst_grp, p1, p2,
			alloc_name, xt->def_foff, 0u, &xt->baked_handle, &xt->baked_name_addr);
	}

	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		struct tag_schema_group const *sgrp;
		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0)
			continue;
		sgrp = forge_schema_group_get(xt->fourcc);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		cb_xbox_rebase_and_link_schema(
			out, &xmap, tag_data_offset, sgrp->definition,
			xt->def_foff, 1, xtags, xtag_count, 0);
	}

	for (i = 0; i < xtag_count; i++)
	{
		struct cb_xbox_bake_tag *xt = &xtags[i];
		if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0)
			continue;

		if (xt->fourcc == 'mod2')
		{
			uint32_t mflags = read_u32(out->data + xt->def_foff + 0x00u);
			int is_local = (mflags & 0x02u) != 0;
			int32_t mnode_cnt = read_s32(out->data + xt->def_foff + 0xB8u);
			int32_t geom_cnt = read_s32(out->data + xt->def_foff + 0xD0u);
			uint32_t geom_addr = read_u32(out->data + xt->def_foff + 0xD4u);
			int32_t shdr_cnt = read_s32(out->data + xt->def_foff + 0xDCu);
			int g_idx;
			if (mnode_cnt <= 0) mnode_cnt = 1;
			/* Preserve _gbxmodel_parts_have_local_nodes_bit (0x02) so CE local node tables stay valid! */
			write_u32(out->data + xt->def_foff + 0x00u, mflags & ~0x04u);
			if (!(read_f32(out->data + xt->def_foff + 0x30u) > 0.0001f)) write_f32(out->data + xt->def_foff + 0x30u, 1.0f);
			if (!(read_f32(out->data + xt->def_foff + 0x34u) > 0.0001f)) write_f32(out->data + xt->def_foff + 0x34u, 1.0f);
			if (geom_cnt > 0 && geom_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t geom_base = tag_data_offset + (geom_addr - CE_TAG_BASE_ADDR);
				for (g_idx = 0; g_idx < geom_cnt; g_idx++)
				{
					uint32_t g_foff = geom_base + (uint32_t)g_idx * 48u;
					int32_t part_cnt = read_s32(out->data + g_foff + 36u);
					uint32_t part_addr = read_u32(out->data + g_foff + 40u);
					int p_idx;
					if (part_cnt <= 0 || part_addr < CE_TAG_BASE_ADDR) continue;
					for (p_idx = 0; p_idx < part_cnt; p_idx++)
					{
						uint32_t p_foff = tag_data_offset + (part_addr - CE_TAG_BASE_ADDR) + (uint32_t)p_idx * 132u;
						int16_t s_idx = read_s16(out->data + p_foff + 0x04u);
						int16_t c0 = read_s16(out->data + p_foff + 0x08u);
						int16_t c1 = read_s16(out->data + p_foff + 0x0Au);
						uint8_t lnc = out->data[p_foff + 0x6Bu];
						int32_t c_lim = mnode_cnt;
						int gp, matched = 0;
						if (s_idx < 0 || s_idx >= shdr_cnt) write_s16(out->data + p_foff + 0x04u, (shdr_cnt > 0) ? 0 : -1);
						out->data[p_foff + 0x06u] = 0xFFu;
						out->data[p_foff + 0x07u] = 0xFFu;
						if (is_local)
						{
							uint8_t ni;
							if (lnc == 0 || lnc > 22u)
							{
								lnc = 1u;
								out->data[p_foff + 0x6Bu] = 1u;
								out->data[p_foff + 0x6Cu] = 0u;
							}
							for (ni = 0; ni < lnc; ni++)
							{
								if ((int32_t)out->data[p_foff + 0x6Cu + ni] >= mnode_cnt)
									out->data[p_foff + 0x6Cu + ni] = 0u;
							}
							if ((int32_t)lnc < c_lim)
								c_lim = (int32_t)lnc;
						}
						if (c0 < 0 || c0 >= c_lim) write_s16(out->data + p_foff + 0x08u, 0);
						if (c1 < 0 || c1 >= c_lim) write_s16(out->data + p_foff + 0x0Au, 0);
						memset(out->data + p_foff + 0x20u, 0, 36u);
						for (gp = 0; gp < pobj->ocetags_gpart_count; gp++)
						{
							struct forge_pending_ocetags_gpart const *ogp = &pobj->ocetags_gparts[gp];
							if (ogp->tag_idx == (uint32_t)xt->src_tag_idx &&
								ogp->geom_idx == (uint32_t)g_idx &&
								ogp->part_idx == (uint32_t)p_idx)
							{
								int32_t tri_cnt = (ogp->idx_count >= 2u) ? (int32_t)(ogp->idx_count - 2u) : 1;
								write_s16(out->data + p_foff + 0x44u, 1);
								write_s32(out->data + p_foff + 0x48u, tri_cnt);
								write_u32(out->data + p_foff + 0x4Cu, orig_idx_size + ogp->extra_idx_rel_off);
								write_u32(out->data + p_foff + 0x50u, orig_idx_size + ogp->extra_idx_rel_off);
								write_s16(out->data + p_foff + 0x54u, 4);
								write_s32(out->data + p_foff + 0x58u, (int32_t)ogp->vtx_count);
								write_u32(out->data + p_foff + 0x5Cu, 0u);
								write_u32(out->data + p_foff + 0x60u, orig_vtx_size + ogp->extra_vtx_rel_off);
								write_u32(out->data + p_foff + 0x64u, orig_vtx_size + ogp->extra_vtx_rel_off);
								matched = 1;
								break;
							}
						}
						if (!matched)
						{
							write_s16(out->data + p_foff + 0x44u, 1);
							write_s32(out->data + p_foff + 0x48u, 0);
							write_s16(out->data + p_foff + 0x54u, 4);
							write_s32(out->data + p_foff + 0x58u, 0);
						}
					}
				}
			}
		}
		else if (xt->fourcc == 'bitm')
		{
			int32_t b_cnt = read_s32(out->data + xt->def_foff + 0x60u);
			uint32_t b_addr = read_u32(out->data + xt->def_foff + 0x64u);
			int b_idx;
			memset(out->data + xt->def_foff + 0x1Cu, 0, 20u);
			if (b_cnt > 0 && b_addr >= CE_TAG_BASE_ADDR)
			{
				for (b_idx = 0; b_idx < b_cnt; b_idx++)
				{
					uint32_t bd_foff = tag_data_offset + (b_addr - CE_TAG_BASE_ADDR) + (uint32_t)b_idx * 48u;
					int16_t bw = read_s16(out->data + bd_foff + 0x04u);
					int16_t bh = read_s16(out->data + bd_foff + 0x06u);
					int16_t bd_d = read_s16(out->data + bd_foff + 0x08u);
					int16_t btype = read_s16(out->data + bd_foff + 0x0Au);
					int16_t bfmt = read_s16(out->data + bd_foff + 0x0Cu);
					uint16_t flg = read_u16(out->data + bd_foff + 0x0Eu);
					int16_t bmips = read_s16(out->data + bd_foff + 0x14u);
					int is_ext = (flg & 0x0100u) != 0;
					uint32_t raw_off = read_u32(out->data + bd_foff + 0x18u);
					uint32_t raw_sz = read_u32(out->data + bd_foff + 0x1Cu);
					uint8_t *tmp_pix = (raw_sz > 0 && raw_sz <= 64u * 1024u * 1024u) ? (uint8_t *)malloc(raw_sz) : NULL;
					int ok_pix = 0;

					if (tmp_pix)
					{
						if (is_mcc)
							ok_pix = mcc_forge_browser_read_media(mcc_rt, 0, xt->name, (unsigned long)b_idx, is_ext, raw_off, raw_sz, tmp_pix);
						else if (is_ext)
						{
							if (!bitm_ext_fp) bitm_ext_fp = cb_open_donor_sibling_res(pobj->xbox_map_path, "bitmaps.map");
							if (bitm_ext_fp && fseek(bitm_ext_fp, (long)raw_off, SEEK_SET) == 0 && fread(tmp_pix, 1, raw_sz, bitm_ext_fp) == raw_sz)
								ok_pix = 1;
						}
						else if ((uint64_t)raw_off + raw_sz <= xmap.file_size)
						{
							memcpy(tmp_pix, xmap.data + raw_off, raw_sz);
							ok_pix = 1;
						}
					}
					if (ok_pix)
					{
						int16_t norm_fmt = bfmt, norm_mips = bmips;
						uint16_t norm_flg = flg;
						uint8_t *ce_pix = NULL;
						uint32_t ce_sz = 0;
						int conv_argb = 0;

						if (is_mcc && !openforge_cb_active_is_mcc() &&
							of_mcc_bitm_convert_to_ce(
								bw, bh, bd_d, btype, bfmt, bmips, flg,
								tmp_pix, raw_sz, OF_MCC_CH_ORDINARY, 0,
								&norm_fmt, &norm_flg, &norm_mips,
								&ce_pix, &ce_sz, &conv_argb) &&
							ce_pix && ce_sz > 0u)
						{
							write_s16(out->data + bd_foff + 0x0Cu, norm_fmt);
							write_u16(out->data + bd_foff + 0x0Eu, norm_flg);
							write_s16(out->data + bd_foff + 0x14u, norm_mips);
							write_u32(out->data + bd_foff + 0x18u, 0u);
							write_u32(out->data + bd_foff + 0x1Cu, ce_sz);
							write_u32(out->data + bd_foff + 0x20u, xt->baked_handle);
							write_u32(out->data + bd_foff + 0x24u, 0xFFFFFFFFu);
							write_u32(out->data + bd_foff + 0x28u, 0u);
							write_u32(out->data + bd_foff + 0x2Cu, 0u);
							cb_alloc_deferred_media(ce_pix, ce_sz, 32, bd_foff + 0x18u);
							free(ce_pix);
						}
						else
						{
							uint16_t new_flg;
							free(ce_pix);
							new_flg = (is_mcc && openforge_cb_active_is_mcc())
								? (uint16_t)(flg & ~0x0100u)
								: (uint16_t)((flg & ~(0x0100u | 0x0200u | 0x0040u | 0x1000u)) | 0x0080u);
							write_u16(out->data + bd_foff + 0x0Eu, new_flg);
							write_u32(out->data + bd_foff + 0x18u, 0u);
							write_u32(out->data + bd_foff + 0x1Cu, raw_sz);
							write_u32(out->data + bd_foff + 0x20u, xt->baked_handle);
							write_u32(out->data + bd_foff + 0x24u, 0xFFFFFFFFu);
							write_u32(out->data + bd_foff + 0x28u, 0u);
							write_u32(out->data + bd_foff + 0x2Cu, 0u);
							cb_alloc_deferred_media(tmp_pix, raw_sz, 32, bd_foff + 0x18u);
						}
					}
					else
					{
						write_u32(out->data + bd_foff + 0x18u, 0u);
						write_u32(out->data + bd_foff + 0x1Cu, 0u);
					}
					free(tmp_pix);
				}
			}
		}
		else if (xt->fourcc == 'snd!')
		{
			int32_t pr_cnt = read_s32(out->data + xt->def_foff + 0x98u);
			uint32_t pr_addr = read_u32(out->data + xt->def_foff + 0x9Cu);
			int pr_i;
			write_u32(out->data + xt->def_foff + 0x70u, 0xFFFFFFFFu);
			write_u32(out->data + xt->def_foff + 0x74u, 0u);
			write_u32(out->data + xt->def_foff + 0x78u, 0u);
			write_u32(out->data + xt->def_foff + 0x7Cu, 0xFFFFFFFFu);
			write_s16(out->data + xt->def_foff + 0x80u, 0);
			if (pr_cnt > 0 && pr_addr >= CE_TAG_BASE_ADDR)
			{
				for (pr_i = 0; pr_i < pr_cnt; pr_i++)
				{
					uint32_t pr_foff = tag_data_offset + (pr_addr - CE_TAG_BASE_ADDR) + (uint32_t)pr_i * 72u;
					int32_t pm_cnt = read_s32(out->data + pr_foff + 0x3Cu);
					uint32_t pm_addr = read_u32(out->data + pr_foff + 0x40u);
					int pm_i;
					if (pm_cnt <= 0 || pm_addr < CE_TAG_BASE_ADDR) continue;
					for (pm_i = 0; pm_i < pm_cnt; pm_i++)
					{
						uint32_t pm_foff = tag_data_offset + (pm_addr - CE_TAG_BASE_ADDR) + (uint32_t)pm_i * 124u;
						int32_t smp_sz = read_s32(out->data + pm_foff + 0x40u);
						uint32_t ext_flg = read_u32(out->data + pm_foff + 0x44u);
						uint32_t smp_off = read_u32(out->data + pm_foff + 0x48u);
						uint8_t *tmp_snd = (smp_sz > 0 && smp_sz <= 16 * 1024 * 1024) ? (uint8_t *)malloc((size_t)smp_sz) : NULL;
						int ok_snd = 0;

						write_u32(out->data + pm_foff + 0x34u, xt->baked_handle);
						write_u32(out->data + pm_foff + 0x3Cu, xt->baked_handle);
						memset(out->data + pm_foff + 0x54u, 0, 40u);

						if (tmp_snd)
						{
							if (is_mcc)
								ok_snd = mcc_forge_browser_read_sound_media(mcc_rt, xt->name, (unsigned long)pr_i, (unsigned long)pm_i, (ext_flg & 1u) != 0, smp_off, (unsigned long)smp_sz, tmp_snd);
							else if (ext_flg & 1u)
							{
								if (!snd_ext_fp) snd_ext_fp = cb_open_donor_sibling_res(pobj->xbox_map_path, "sounds.map");
								if (snd_ext_fp && fseek(snd_ext_fp, (long)smp_off, SEEK_SET) == 0 && fread(tmp_snd, 1, (size_t)smp_sz, snd_ext_fp) == (size_t)smp_sz)
									ok_snd = 1;
							}
							else if ((uint64_t)smp_off + (uint64_t)smp_sz <= xmap.file_size)
							{
								memcpy(tmp_snd, xmap.data + smp_off, (size_t)smp_sz);
								ok_snd = 1;
							}
						}
						if (ok_snd)
						{
							write_s32(out->data + pm_foff + 0x40u, smp_sz);
							write_u32(out->data + pm_foff + 0x44u, 0u);
							write_u32(out->data + pm_foff + 0x48u, 0u);
							write_u32(out->data + pm_foff + 0x4Cu, 0u);
							write_u32(out->data + pm_foff + 0x50u, 0u);
							cb_alloc_deferred_media(tmp_snd, (uint32_t)smp_sz, 16, pm_foff + 0x48u);
						}
						else
						{
							memset(out->data + pm_foff + 0x40u, 0, 20u);
						}
						free(tmp_snd);
					}
				}
			}
		}
		else if (xt->fourcc == 'antr')
		{
			int32_t anim_cnt = read_s32(out->data + xt->def_foff + 0x74u);
			uint32_t anim_addr = read_u32(out->data + xt->def_foff + 0x78u);
			if (anim_cnt > 0 && anim_addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t abase = tag_data_offset + (anim_addr - CE_TAG_BASE_ADDR);
				int32_t a_idx;
				for (a_idx = 0; a_idx < anim_cnt; a_idx++)
				{
					uint32_t a_foff = abase + (uint32_t)a_idx * 180u;
					if (a_foff + 0x3Cu <= out->size)
					{
						uint16_t aflags = read_u16(out->data + a_foff + 0x3Au);
						if (aflags & 0x0002u)
							write_u16(out->data + a_foff + 0x3Au, (uint16_t)(aflags & ~0x0002u));
					}
				}
			}
		}
		else if (xt->fourcc == 'ligh')
		{
			uint32_t flags = read_u32(out->data + xt->def_foff + 0x00u);
			float rad = read_f32(out->data + xt->def_foff + 0x04u);
			write_u32(out->data + xt->def_foff + 0x00u, flags | 0x01u);
			if (rad < 4.5f) write_f32(out->data + xt->def_foff + 0x04u, 4.5f);
		}
		else if (xt->fourcc == 'vehi')
		{
			cb_patch_baked_vehicle_for_driving(out, tag_data_offset, xt->def_foff, 0x3F0u, xt->name);
		}
	}

	/* Specialize conflicting shared MCC bitmaps (__mcc_meter / __mcc_multi) & protect Xbox-channel bitmaps (CE target only) */
	if (is_mcc && !openforge_cb_active_is_mcc() && xtag_count > 0)
	{
		btrack = (struct cb_mcc_bitm_track *)calloc((size_t)xtag_count, sizeof(struct cb_mcc_bitm_track));
		if (btrack)
		{
			cb_mcc_bake_scan_usages(out, tag_data_offset, scnr_off, xtags, xtag_count, btrack, 0);
			cb_mcc_bake_scan_usages(out, tag_data_offset, scnr_off, xtags, xtag_count, btrack, 1);
			for (i = 0; i < xtag_count; i++)
			{
				struct cb_xbox_bake_tag *xt = &xtags[i];
				if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0 || xt->fourcc != 'bitm')
					continue;
				if ((btrack[i].mask & 8u) != 0u && (btrack[i].mask & (2u | 4u)) == 0u)
				{
					uint32_t guard_foff = buf_alloc(out, 440u, 4);
					if (guard_foff && out->data)
					{
						struct tag_schema_group const *soso_grp = forge_schema_group_get('soso');
						char guard_name[256];
						memset(out->data + guard_foff, 0, 440u);
						if (soso_grp && soso_grp->definition)
							out_map_init_schema_null_refs(out, tag_data_offset, soso_grp->definition, guard_foff, 1);
						write_s16(out->data + guard_foff + 0x24u, 4);
						write_u32(out->data + guard_foff + 0xA4u + 0u, 'bitm');
						write_u32(out->data + guard_foff + 0xA4u + 4u, xt->baked_name_addr);
						write_u32(out->data + guard_foff + 0xA4u + 8u, 0u);
						write_u32(out->data + guard_foff + 0xA4u + 12u, xt->baked_handle);
						snprintf(guard_name, sizeof(guard_name), "%s__mcc_ch_guard", xt->name);
						out_map_alloc_tag_instance(
							out, tag_data_offset, scnr_off,
							'soso', 'shdr', 0xFFFFFFFFu,
							guard_name, guard_foff, 0u,
							NULL, NULL);
					}
				}
			}
		}
	}

	/* MCC 960p -> native CE 480p HUD Fix on baked closures (CE target only; STRICT order: HUD tags first, bitm second!) */
	if (is_mcc && !openforge_cb_active_is_mcc())
	{
		for (i = 0; i < xtag_count; i++)
		{
			struct cb_xbox_bake_tag *xt = &xtags[i];
			if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0) continue;
			if (xt->fourcc == 'wphi' || xt->fourcc == 'unhi' || xt->fourcc == 'grhi' ||
				xt->fourcc == 'hud#' || xt->fourcc == 'hudg' || xt->fourcc == 'weap')
			{
				of_mcc_hud_normalize_ce_baked_tag(
					out->data, out->size, tag_data_offset, xt->fourcc, xt->def_foff, xt->name);
			}
		}
		for (i = 0; i < xtag_count; i++)
		{
			struct cb_xbox_bake_tag *xt = &xtags[i];
			if (!xt->def_foff || xt->is_reused_existing || xt->baked_tag_idx < 0) continue;
			if (xt->fourcc == 'bitm')
			{
				of_mcc_hud_normalize_ce_baked_tag(
					out->data, out->size, tag_data_offset, 'bitm', xt->def_foff, xt->name);
				if (btrack)
				{
					int slot;
					for (slot = 0; slot < 2; slot++)
					{
						if (btrack[i].clone_def_foff[slot])
						{
							of_mcc_hud_normalize_ce_baked_tag(
								out->data, out->size, tag_data_offset, 'bitm',
								btrack[i].clone_def_foff[slot], xt->name);
						}
					}
				}
			}
		}
	}

	free(btrack);
	root_baked_idx = (xtag_count > 0) ? xtags[0].baked_tag_idx : -1;
	free(xtags);
	if (bitm_ext_fp) fclose(bitm_ext_fp);
	if (snd_ext_fp) fclose(snd_ext_fp);
	if (is_mcc) { mcc_forge_browser_close(mcc_rt); fclose(mcc_fp); }
	else forge_source_map_close(&xmap);
	return root_baked_idx;
}

void openforge_cb_ensure_tag_names_relocated(struct forge_byte_buf *out, uint32_t tag_data_offset)
{
	int32_t tag_count, i;

	if (!out || !out->data)
		return;
	tag_count = read_s32(out->data + tag_data_offset + 0x0Cu);
	for (i = 0; i < tag_count; i++)
	{
		uint32_t io = tag_data_offset + 0x28u + (uint32_t)i * 32u;
		uint32_t naddr;
		if (io + 32u > out->size)
			break;
		naddr = read_u32(out->data + io + 0x10u);
		if (naddr >= CE_TAG_BASE_ADDR && tag_data_offset + (naddr - CE_TAG_BASE_ADDR) < out->size)
		{
			char const *nm = (char const *)(out->data + tag_data_offset + (naddr - CE_TAG_BASE_ADDR));
			size_t nlen = strlen(nm);
			/* Only relocate if name sits inside tag_instance table area or right next to scnr */
			if (naddr < CE_TAG_BASE_ADDR + 0x28u + (uint32_t)tag_count * 32u + 32768u)
			{
				uint32_t new_nfoff = buf_alloc(out, (uint32_t)nlen + 1u, 1);
				if (new_nfoff && out->data)
				{
					memcpy(out->data + new_nfoff, out->data + tag_data_offset + (naddr - CE_TAG_BASE_ADDR), nlen + 1u);
					write_u32(out->data + io + 0x10u, CE_TAG_BASE_ADDR + (new_nfoff - tag_data_offset));
				}
			}
		}
	}
}

int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path)
{
	return out_map_find_tag(out, tag_data_offset, group_tag, tag_path);
}

int32_t openforge_cb_alloc_custom_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t g0,
	uint32_t g1,
	uint32_t g2,
	char const *tag_name,
	uint32_t def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr)
{
	openforge_cb_ensure_tag_names_relocated(out, tag_data_offset);
	return out_map_alloc_tag_instance(out, tag_data_offset, scnr_off, g0, g1, g2, tag_name, def_foff, 0u, out_handle, out_name_addr);
}

uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align)
{
	return buf_alloc(buf, size, align);
}

static uint32_t s_cb_active_tag_base = 0x40440000UL;
static uint32_t s_cb_active_tag_capacity = 0x01700000UL;
static int s_cb_active_is_mcc = 0;

uint32_t openforge_cb_active_tag_base(void)
{
	return s_cb_active_tag_base;
}

uint32_t openforge_cb_active_tag_capacity(void)
{
	return s_cb_active_tag_capacity;
}

int openforge_cb_active_is_mcc(void)
{
	return s_cb_active_is_mcc;
}

void openforge_cb_set_active_target(uint32_t base_va, uint32_t capacity, int is_mcc)
{
	s_cb_active_tag_base = base_va ? base_va : 0x40440000UL;
	s_cb_active_tag_capacity = capacity ? capacity : 0x01700000UL;
	s_cb_active_is_mcc = is_mcc ? 1 : 0;
}

void openforge_cb_init_schema_null_refs(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	uint32_t elem_foff)
{
	struct tag_schema_group const *sgrp = forge_schema_group_get(group_tag);
	if (sgrp && sgrp->definition)
		out_map_init_schema_null_refs(out, tag_data_offset, sgrp->definition, elem_foff, 1);
}

int16_t openforge_cb_ensure_palette_ex(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	uint32_t elem_size,
	int32_t tag_idx)
{
	return inplace_ensure_scenario_palette_entry(out, NULL, tag_data_offset, scnr_foff, pal_off, elem_size ? elem_size : 48u, tag_idx);
}

int16_t openforge_cb_ensure_palette(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	int32_t tag_idx)
{
	return openforge_cb_ensure_palette_ex(out, tag_data_offset, scnr_foff, pal_off, 48u, tag_idx);
}

uint32_t openforge_cb_append_element(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t elem_sz)
{
	return inplace_append_scenario_element(out, tag_data_offset, scnr_foff, blk_off, elem_sz);
}

void openforge_cb_replace_block_array(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t count,
	uint32_t elem_sz,
	uint32_t *out_arr_foff)
{
	if (out_arr_foff) *out_arr_foff = 0;
	if (!out || !out->data || scnr_foff + blk_off + 12u > out->size)
		return;
	if (count == 0 || elem_sz == 0)
	{
		write_s32(out->data + scnr_foff + blk_off + 0u, 0);
		write_u32(out->data + scnr_foff + blk_off + 4u, 0u);
		write_u32(out->data + scnr_foff + blk_off + 8u, 0u);
		return;
	}
	{
		uint32_t arr_foff = buf_alloc(out, count * elem_sz, 4u);
		if (!arr_foff || !out->data)
			return;
		memset(out->data + arr_foff, 0, count * elem_sz);
		write_s32(out->data + scnr_foff + blk_off + 0u, (int32_t)count);
		write_u32(out->data + scnr_foff + blk_off + 4u, CE_TAG_BASE_ADDR + (arr_foff - tag_data_offset));
		write_u32(out->data + scnr_foff + blk_off + 8u, 0u);
		if (out_arr_foff) *out_arr_foff = arr_foff;
	}
}

static int cb_splice_region(
	struct forge_byte_buf *buf,
	uint32_t insert_foff,
	uint8_t const *bytes,
	uint32_t byte_count)
{
	uint64_t needed64;
	uint32_t needed;
	if (!buf || !buf->data || insert_foff > buf->size)
		return 0;
	if (!bytes || byte_count == 0)
		return 1;
	needed64 = (uint64_t)buf->size + (uint64_t)byte_count;
	if (needed64 > 0x7FFFFFFFu)
		return 0;
	needed = (uint32_t)needed64;
	if (needed > buf->capacity)
	{
		uint64_t ncap64 = buf->capacity ? (uint64_t)buf->capacity : 65536u;
		uint32_t ncap;
		uint8_t *nd;
		while (ncap64 < needed64 && ncap64 <= 0x40000000u)
			ncap64 *= 2u;
		if (ncap64 < needed64)
			ncap64 = needed64;
		if (ncap64 > 0x7FFFFFFFu)
			return 0;
		ncap = (uint32_t)ncap64;
		nd = (uint8_t *)realloc(buf->data, ncap);
		if (!nd)
			return 0;
		buf->data = nd;
		buf->capacity = ncap;
	}
	if (insert_foff < buf->size)
		memmove(buf->data + insert_foff + byte_count, buf->data + insert_foff, buf->size - insert_foff);
	memcpy(buf->data + insert_foff, bytes, byte_count);
	buf->size += byte_count;
	return 1;
}

static void cb_mcc_shift_bsp_offsets_after_splice(
	struct forge_byte_buf *out,
	uint32_t toff,
	uint32_t insert_pos,
	uint32_t delta,
	int skip_bsp_index)
{
	int32_t tc, bsp_cnt, i;
	uint32_t scnr_hdl, scnr_idx, scnr_va, scnr_foff, bsp_va, barr;
	uint32_t base_va = CE_TAG_BASE_ADDR;
	if (!openforge_cb_active_is_mcc() || delta == 0u || !out || !out->data || toff + 0x28u > out->size)
		return;
	tc = read_s32(out->data + toff + 0x0Cu);
	scnr_hdl = read_u32(out->data + toff + 0x04u);
	scnr_idx = scnr_hdl & 0xFFFFu;
	if ((int32_t)scnr_idx < 0 || (int32_t)scnr_idx >= tc)
		return;
	scnr_va = read_u32(out->data + toff + 0x28u + scnr_idx * 32u + 0x14u);
	if (scnr_va < base_va)
		return;
	scnr_foff = toff + (scnr_va - base_va);
	if (scnr_foff + sizeof(struct scenario) > out->size)
		return;
	bsp_cnt = read_s32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
	bsp_va = read_u32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
	if (bsp_cnt <= 0 || bsp_cnt > 32 || bsp_va < base_va)
		return;
	barr = toff + (bsp_va - base_va);
	for (i = 0; i < bsp_cnt; i++)
	{
		uint32_t beo = barr + (uint32_t)i * 32u;
		uint32_t bsp_foff;
		if (beo + 32u > out->size) break;
		bsp_foff = read_u32(out->data + beo + 0x00u);
		if (i != skip_bsp_index && bsp_foff >= insert_pos)
		{
			bsp_foff += delta;
			write_u32(out->data + beo + 0x00u, bsp_foff);
		}
		if (bsp_foff >= 0x800u && bsp_foff + 0x18u <= out->size &&
			read_u32(out->data + bsp_foff + 0x14u) == 'sbsp')
		{
			uint32_t vtx_sz = read_u32(out->data + bsp_foff + 0x04u);
			uint32_t vtx_foff = read_u32(out->data + bsp_foff + 0x08u);
			if (vtx_sz > 0u && vtx_foff >= insert_pos)
				write_u32(out->data + bsp_foff + 0x08u, vtx_foff + delta);
		}
	}
}

static int cb_flush_deferred_media_pre_model(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset)
{
	uint32_t toff, m_off, insert_pos, padded_sz, bsp_end = 0x800u;
	int32_t tag_cnt, i;
	int mp_i;

	if (!out || !out->data || !io_tag_data_offset || !s_cb_raw_media.data || s_cb_raw_media.size == 0)
		return 1;
	toff = *io_tag_data_offset;
	if (toff + 0x28u > out->size)
		return 0;

	m_off = read_u32(out->data + toff + 0x14u);
	tag_cnt = read_s32(out->data + toff + 0x0Cu);
	/* Place raw media immediately before modelDataFileOffset (or tag_data_offset if modelDataSize == 0) */
	insert_pos = (read_u32(out->data + toff + 0x20u) > 0 && m_off >= 0x800u && m_off <= toff) ? m_off : toff;
	if (insert_pos < bsp_end)
		insert_pos = toff;

	padded_sz = (s_cb_raw_media.size + 31u) & ~31u;
	if (padded_sz > s_cb_raw_media.size)
	{
		uint32_t pad_off = 0u;
		if (!buf_alloc_checked(&s_cb_raw_media, padded_sz - s_cb_raw_media.size, 1u, &pad_off))
			return 0;
	}
	if (!cb_splice_region(out, insert_pos, s_cb_raw_media.data, padded_sz))
		return 0;

	toff += padded_sz;
	*io_tag_data_offset = toff;
	write_u32(out->data + 0x10u, toff);
	if (m_off >= insert_pos)
		write_u32(out->data + toff + 0x14u, m_off + padded_sz);

	/* Shift existing internal bitmap/sound file offsets that lay >= insert_pos */
	for (i = 0; i < tag_cnt; i++)
	{
		uint32_t io = toff + 0x28u + (uint32_t)i * 32u;
		uint32_t gtag, dva, dfoff, is_ext;
		if (io + 32u > out->size) break;
		gtag = read_u32(out->data + io + 0x00u);
		dva = read_u32(out->data + io + 0x14u);
		is_ext = read_u32(out->data + io + 0x18u);
		if (is_ext || dva < CE_TAG_BASE_ADDR) continue;
		dfoff = toff + (dva - CE_TAG_BASE_ADDR);
		if (gtag == 'bitm' && dfoff + 0x6Cu <= out->size)
		{
			int32_t bc = read_s32(out->data + dfoff + 0x60u);
			uint32_t ba = read_u32(out->data + dfoff + 0x64u);
			if (bc > 0 && ba >= CE_TAG_BASE_ADDR)
			{
				uint32_t barr = toff + (ba - CE_TAG_BASE_ADDR);
				int32_t bi;
				for (bi = 0; bi < bc && barr + (uint32_t)(bi + 1) * 48u <= out->size; bi++)
				{
					uint32_t bd = barr + (uint32_t)bi * 48u;
					uint16_t bfl = read_u16(out->data + bd + 0x0Eu);
					uint32_t px = read_u32(out->data + bd + 0x18u);
					if (!(bfl & 0x0100u) && px >= insert_pos)
						write_u32(out->data + bd + 0x18u, px + padded_sz);
				}
			}
		}
		else if (gtag == 'snd!' && dfoff + 0xA4u <= out->size)
		{
			int32_t prc = read_s32(out->data + dfoff + 0x98u);
			uint32_t pra = read_u32(out->data + dfoff + 0x9Cu);
			if (prc > 0 && pra >= CE_TAG_BASE_ADDR)
			{
				uint32_t prarr = toff + (pra - CE_TAG_BASE_ADDR);
				int32_t pri;
				for (pri = 0; pri < prc && prarr + (uint32_t)(pri + 1) * 72u <= out->size; pri++)
				{
					uint32_t pr = prarr + (uint32_t)pri * 72u;
					int32_t pmc = read_s32(out->data + pr + 0x3Cu);
					uint32_t pma = read_u32(out->data + pr + 0x40u);
					if (pmc > 0 && pma >= CE_TAG_BASE_ADDR)
					{
						uint32_t pmarr = toff + (pma - CE_TAG_BASE_ADDR);
						int32_t pmi;
						for (pmi = 0; pmi < pmc && pmarr + (uint32_t)(pmi + 1) * 124u <= out->size; pmi++)
						{
							uint32_t pm = pmarr + (uint32_t)pmi * 124u;
							uint32_t efl = read_u32(out->data + pm + 0x44u);
							uint32_t soff = read_u32(out->data + pm + 0x48u);
							if (!(efl & 1u) && soff >= insert_pos)
								write_u32(out->data + pm + 0x48u, soff + padded_sz);
						}
					}
				}
			}
		}
	}

	/* Patch queued media fields (which were inside tagData >= insert_pos) */
	for (mp_i = 0; mp_i < s_cb_media_patch_count; mp_i++)
	{
		uint32_t f_foff = s_cb_media_patches[mp_i].field_foff;
		if (f_foff >= insert_pos)
			f_foff += padded_sz;
		if (f_foff + 4u <= out->size)
			write_u32(out->data + f_foff, insert_pos + s_cb_media_patches[mp_i].media_rel_off);
	}
	cb_mcc_shift_bsp_offsets_after_splice(out, toff, insert_pos, padded_sz, -1);

	buf_free(&s_cb_raw_media);
	s_cb_media_patch_count = 0;
	s_cb_media_unique_count = 0;
	return 1;
}

int openforge_cb_splice_pre_tag_media(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	void const *bytes,
	uint32_t sz,
	uint32_t *out_foff)
{
	uint32_t toff, m_off, insert_pos;
	if (!out || !out->data || !io_tag_data_offset || !bytes || sz == 0u)
		return 0;
	if (s_cb_raw_media.data && s_cb_raw_media.size > 0u &&
		!cb_flush_deferred_media_pre_model(out, io_tag_data_offset))
		return 0;
	toff = *io_tag_data_offset;
	if (toff + 0x28u > out->size)
		return 0;
	m_off = read_u32(out->data + toff + 0x14u);
	insert_pos = (read_u32(out->data + toff + 0x20u) > 0 && m_off >= 0x800u && m_off <= toff) ? m_off : toff;
	if (insert_pos < 0x800u)
		insert_pos = toff;
	if (!s_cb_raw_media.data)
		buf_init(&s_cb_raw_media, (sz > 65536u) ? (sz + 1024u) : 65536u);
	if (!cb_buf_append_bytes(&s_cb_raw_media, bytes, sz))
		return 0;
	if (!cb_flush_deferred_media_pre_model(out, io_tag_data_offset))
		return 0;
	if (out_foff) *out_foff = insert_pos;
	return 1;
}

int openforge_cb_splice_model_raw(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	void const *verts,
	uint32_t verts_sz,
	void const *indices,
	uint32_t indices_sz,
	uint32_t *out_vtx_rel,
	uint32_t *out_idx_rel)
{
	uint32_t tag_data_offset, orig_model_off, orig_vtx_size, orig_model_size, orig_idx_size;
	uint32_t ev_pad, ei_pad, add_total;
	uint8_t zeros[4] = { 0, 0, 0, 0 };
	int mp_i;

	if (!out || !out->data || !io_tag_data_offset)
		return 0;
	tag_data_offset = *io_tag_data_offset;
	if (tag_data_offset + 0x28u > out->size)
		return 0;

	orig_model_off = read_u32(out->data + tag_data_offset + 0x14u);
	if (orig_model_off < 0x800u || orig_model_off > tag_data_offset)
	{
		orig_model_off = tag_data_offset;
		write_u32(out->data + tag_data_offset + 0x14u, orig_model_off);
	}
	orig_vtx_size = read_u32(out->data + tag_data_offset + 0x1Cu);
	orig_model_size = read_u32(out->data + tag_data_offset + 0x20u);
	orig_idx_size = (orig_model_size >= orig_vtx_size) ? (orig_model_size - orig_vtx_size) : 0u;

	ev_pad = (verts && verts_sz > 0u) ? ((verts_sz + 3u) & ~3u) : 0u;
	ei_pad = (indices && indices_sz > 0u) ? ((indices_sz + 3u) & ~3u) : 0u;
	add_total = ev_pad + ei_pad;
	if (out_vtx_rel) *out_vtx_rel = orig_vtx_size;
	if (out_idx_rel) *out_idx_rel = orig_idx_size;
	if (add_total == 0u)
		return 1;
	if (!buf_reserve_additional(out, add_total))
		return 0;

	if (ev_pad > 0u)
	{
		if (!cb_splice_region(out, orig_model_off + orig_vtx_size, verts, verts_sz))
			return 0;
		if (ev_pad > verts_sz && !cb_splice_region(out, orig_model_off + orig_vtx_size + verts_sz, zeros, ev_pad - verts_sz))
			return 0;
	}
	if (ei_pad > 0u)
	{
		uint32_t ei_pos = orig_model_off + orig_vtx_size + ev_pad + orig_idx_size;
		if (ei_pos > tag_data_offset + ev_pad)
			ei_pos = tag_data_offset + ev_pad;
		if (!cb_splice_region(out, ei_pos, indices, indices_sz))
			return 0;
		if (ei_pad > indices_sz && !cb_splice_region(out, ei_pos + indices_sz, zeros, ei_pad - indices_sz))
			return 0;
	}
	for (mp_i = 0; mp_i < s_cb_media_patch_count; mp_i++)
	{
		if (s_cb_media_patches[mp_i].field_foff >= tag_data_offset)
			s_cb_media_patches[mp_i].field_foff += add_total;
	}
	tag_data_offset += add_total;
	*io_tag_data_offset = tag_data_offset;
	write_u32(out->data + 0x10u, tag_data_offset);
	write_u32(out->data + tag_data_offset + 0x1Cu, orig_vtx_size + ev_pad);
	write_u32(out->data + tag_data_offset + 0x20u, orig_model_size + add_total);
	if (ev_pad > 0u)
		cb_mcc_shift_bsp_offsets_after_splice(out, tag_data_offset, orig_model_off + orig_vtx_size, ev_pad, -1);
	if (ei_pad > 0u)
	{
		uint32_t ei_pos = orig_model_off + orig_vtx_size + ev_pad + orig_idx_size;
		if (ei_pos > (tag_data_offset - ei_pad))
			ei_pos = tag_data_offset - ei_pad;
		cb_mcc_shift_bsp_offsets_after_splice(out, tag_data_offset, ei_pos, ei_pad, -1);
	}
	return 1;
}

uint32_t openforge_cb_alloc_bsp_block_space(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	int32_t bsp_index,
	uint32_t byte_size,
	uint32_t *out_block_va)
{
	uint32_t toff, scnr_foff, bsp_va, beo, bsp_foff, bsp_size, bsp_base_va;
	uint32_t add, used_tag_bytes, insert_pos, m_off, bsp_arr;
	int32_t bsp_cnt, tag_cnt, i, mp_i;
	uint8_t *zeros;

	if (out_block_va) *out_block_va = 0u;
	if (!out || !out->data || !io_tag_data_offset || byte_size == 0u)
		return 0u;

	toff = *io_tag_data_offset;
	scnr_foff = toff + scnr_off;
	if (scnr_foff + sizeof(struct scenario) > out->size)
		return 0u;

	bsp_cnt = read_s32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
	bsp_va = read_u32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
	if (bsp_index < 0 || bsp_index >= bsp_cnt || bsp_va < CE_TAG_BASE_ADDR)
		return 0u;

	beo = toff + (bsp_va - CE_TAG_BASE_ADDR) + (uint32_t)bsp_index * 32u;
	if (beo + 32u > out->size)
		return 0u;

	bsp_foff = read_u32(out->data + beo + 0x00u);
	bsp_size = read_u32(out->data + beo + 0x04u);
	bsp_base_va = read_u32(out->data + beo + 0x08u);
	add = (byte_size + 31u) & ~31u;

	if (bsp_foff < 0x800u || bsp_size < 0x18u || (uint64_t)bsp_foff + (uint64_t)bsp_size > out->size)
		return 0u;

	used_tag_bytes = out->size - toff;
	if (bsp_base_va < CE_TAG_BASE_ADDR + used_tag_bytes + add + 0x4000u)
		return 0u;

	insert_pos = bsp_foff + 0x18u;
	zeros = (uint8_t *)calloc(1u, add);
	if (!zeros)
		return 0u;
	if (!cb_splice_region(out, insert_pos, zeros, add))
	{
		free(zeros);
		return 0u;
	}
	free(zeros);

	toff += add;
	*io_tag_data_offset = toff;
	write_u32(out->data + 0x10u, toff);

	scnr_foff = toff + scnr_off;
	bsp_arr = toff + (bsp_va - CE_TAG_BASE_ADDR);
	write_u32(out->data + bsp_arr + (uint32_t)bsp_index * 32u + 0x04u, bsp_size + add);
	write_u32(out->data + bsp_arr + (uint32_t)bsp_index * 32u + 0x08u, bsp_base_va - add);
	if (!openforge_cb_active_is_mcc())
	{
		for (i = 0; i < bsp_cnt; i++)
		{
			if (i != bsp_index)
			{
				uint32_t oe = bsp_arr + (uint32_t)i * 32u;
				uint32_t of = read_u32(out->data + oe + 0x00u);
				if (of >= insert_pos)
					write_u32(out->data + oe + 0x00u, of + add);
			}
		}
	}

	m_off = read_u32(out->data + toff + 0x14u);
	if (m_off >= insert_pos)
		write_u32(out->data + toff + 0x14u, m_off + add);

	tag_cnt = read_s32(out->data + toff + 0x0Cu);
	for (i = 0; i < tag_cnt; i++)
	{
		uint32_t io = toff + 0x28u + (uint32_t)i * 32u;
		uint32_t gtag, dva, dfoff, is_ext;
		if (io + 32u > out->size) break;
		gtag = read_u32(out->data + io + 0x00u);
		dva = read_u32(out->data + io + 0x14u);
		is_ext = read_u32(out->data + io + 0x18u);
		if (is_ext || dva < CE_TAG_BASE_ADDR) continue;
		dfoff = toff + (dva - CE_TAG_BASE_ADDR);
		if (gtag == 'bitm' && dfoff + 0x6Cu <= out->size)
		{
			int32_t bc = read_s32(out->data + dfoff + 0x60u);
			uint32_t ba = read_u32(out->data + dfoff + 0x64u);
			if (bc > 0 && ba >= CE_TAG_BASE_ADDR)
			{
				uint32_t barr = toff + (ba - CE_TAG_BASE_ADDR);
				int32_t bi;
				for (bi = 0; bi < bc && barr + (uint32_t)(bi + 1) * 48u <= out->size; bi++)
				{
					uint32_t bd = barr + (uint32_t)bi * 48u;
					uint16_t bfl = read_u16(out->data + bd + 0x0Eu);
					uint32_t px = read_u32(out->data + bd + 0x18u);
					if (!(bfl & 0x0100u) && px >= insert_pos)
						write_u32(out->data + bd + 0x18u, px + add);
				}
			}
		}
		else if (gtag == 'snd!' && dfoff + 0xA4u <= out->size)
		{
			int32_t prc = read_s32(out->data + dfoff + 0x98u);
			uint32_t pra = read_u32(out->data + dfoff + 0x9Cu);
			if (prc > 0 && pra >= CE_TAG_BASE_ADDR)
			{
				uint32_t prarr = toff + (pra - CE_TAG_BASE_ADDR);
				int32_t pri;
				for (pri = 0; pri < prc && prarr + (uint32_t)(pri + 1) * 72u <= out->size; pri++)
				{
					uint32_t pr = prarr + (uint32_t)pri * 72u;
					int32_t pmc = read_s32(out->data + pr + 0x3Cu);
					uint32_t pma = read_u32(out->data + pr + 0x40u);
					if (pmc > 0 && pma >= CE_TAG_BASE_ADDR)
					{
						uint32_t pmarr = toff + (pma - CE_TAG_BASE_ADDR);
						int32_t pmi;
						for (pmi = 0; pmi < pmc && pmarr + (uint32_t)(pmi + 1) * 124u <= out->size; pmi++)
						{
							uint32_t pm = pmarr + (uint32_t)pmi * 124u;
							uint32_t efl = read_u32(out->data + pm + 0x44u);
							uint32_t soff = read_u32(out->data + pm + 0x48u);
							if (!(efl & 1u) && soff >= insert_pos)
								write_u32(out->data + pm + 0x48u, soff + add);
						}
					}
				}
			}
		}
	}

	for (mp_i = 0; mp_i < s_cb_media_patch_count; mp_i++)
	{
		if (s_cb_media_patches[mp_i].field_foff >= insert_pos)
			s_cb_media_patches[mp_i].field_foff += add;
	}
	cb_mcc_shift_bsp_offsets_after_splice(out, toff, insert_pos, add, bsp_index);

	if (out_block_va)
		*out_block_va = (bsp_base_va - add) + 0x18u;
	return insert_pos;
}

int32_t openforge_cb_import_donor_tag_ex(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null,
	int flush_raw_now)
{
	struct forge_pending_bake_obj pobj;
	struct forge_byte_buf ev, ei;
	int32_t existing;
	uint32_t tag_data_offset;
	uint32_t orig_vtx_size = 0u, orig_idx_size = 0u, orig_model_off = 0u, orig_model_size = 0u;
	int32_t baked_idx;
	int have_donor = 0;

	if (!out || !out->data || !io_tag_data_offset || !tag_path || !tag_path[0])
		return -1;
	tag_data_offset = *io_tag_data_offset;
	existing = out_map_find_tag(out, tag_data_offset, group_tag, tag_path);
	if (existing >= 0)
		return existing;

	openforge_cb_ensure_tag_names_relocated(out, tag_data_offset);
	memset(&pobj, 0, sizeof(pobj));
	pobj.group_tag = group_tag;
	snprintf(pobj.tag_path, sizeof(pobj.tag_path), "%s", tag_path);
	pobj.vault_profile_idx = -1;
	pobj.vault_tag_idx = -1;
	pobj.baked_tag_idx = -1;
	if (donor_map_path_or_null && donor_map_path_or_null[0])
	{
		FILE *chk = fopen(donor_map_path_or_null, "rb");
		if (chk)
		{
			fclose(chk);
			snprintf(pobj.xbox_map_path, sizeof(pobj.xbox_map_path), "%s", donor_map_path_or_null);
			have_donor = 1;
		}
	}
	if (!have_donor && !cb_find_xbox_donor_map_for_tag(group_tag, tag_path, pobj.xbox_map_path, sizeof(pobj.xbox_map_path)))
	{
		baked_idx = openforge_blam_bake_into_ce(out, io_tag_data_offset, scnr_off, group_tag, tag_path);
		if (baked_idx >= 0 && flush_raw_now)
			cb_flush_deferred_media_pre_model(out, io_tag_data_offset);
		return baked_idx;
	}

	buf_init(&ev, 16384u);
	buf_init(&ei, 16384u);
	{
		uint32_t donor_ver = cb_peek_map_version(pobj.xbox_map_path);
		if (donor_ver == 13u)
		{
			cb_prescan_mcc_models(pobj.xbox_map_path, group_tag, tag_path, &pobj, &ev, &ei);
		}
		else if (donor_ver == CACHE_VERSION_XBOX || donor_ver == CACHE_VERSION_CE || donor_ver == CACHE_VERSION_PC)
		{
			struct forge_source_map xmap;
			if (forge_source_map_open(pobj.xbox_map_path, &xmap))
			{
				int32_t r_idx = src_map_find_tag_or_variant(&xmap, group_tag, tag_path);
				if (r_idx >= 0)
					cb_prescan_xbox_models(&xmap, r_idx, &pobj, &ev, &ei);
				forge_source_map_close(&xmap);
			}
		}
	}

	orig_model_off = read_u32(out->data + tag_data_offset + 0x14u);
	if (orig_model_off < 0x800u || orig_model_off > tag_data_offset)
	{
		orig_model_off = tag_data_offset;
		write_u32(out->data + tag_data_offset + 0x14u, orig_model_off);
	}
	orig_vtx_size = read_u32(out->data + tag_data_offset + 0x1Cu);
	orig_model_size = read_u32(out->data + tag_data_offset + 0x20u);
	orig_idx_size = (orig_model_size >= orig_vtx_size) ? (orig_model_size - orig_vtx_size) : 0u;

	if (ev.size > 0 || ei.size > 0)
	{
		uint32_t ev_pad = (ev.size + 3u) & ~3u;
		uint32_t ei_pad = (ei.size + 3u) & ~3u;
		uint32_t add_total = ev_pad + ei_pad;
		uint8_t zeros[4] = { 0, 0, 0, 0 };
		int mp_i;

		int splice_ok = buf_reserve_additional(out, add_total);

		if (splice_ok && ev_pad > 0)
		{
			splice_ok = cb_splice_region(out, orig_model_off + orig_vtx_size, ev.data, ev.size);
			if (splice_ok && ev_pad > ev.size)
				splice_ok = cb_splice_region(out, orig_model_off + orig_vtx_size + ev.size, zeros, ev_pad - ev.size);
		}
		if (splice_ok && ei_pad > 0)
		{
			uint32_t ei_pos = orig_model_off + orig_vtx_size + ev_pad + orig_idx_size;
			if (ei_pos > tag_data_offset + ev_pad)
				ei_pos = tag_data_offset + ev_pad;
			splice_ok = cb_splice_region(out, ei_pos, ei.data, ei.size);
			if (splice_ok && ei_pad > ei.size)
				splice_ok = cb_splice_region(out, ei_pos + ei.size, zeros, ei_pad - ei.size);
		}
		if (!splice_ok)
		{
			buf_free(&ev);
			buf_free(&ei);
			cb_pobj_free(&pobj);
			return -1;
		}
		for (mp_i = 0; mp_i < s_cb_media_patch_count; mp_i++)
		{
			if (s_cb_media_patches[mp_i].field_foff >= tag_data_offset)
				s_cb_media_patches[mp_i].field_foff += add_total;
		}
		tag_data_offset += add_total;
		*io_tag_data_offset = tag_data_offset;
		write_u32(out->data + 0x10u, tag_data_offset);
		write_u32(out->data + tag_data_offset + 0x1Cu, orig_vtx_size + ev_pad);
		write_u32(out->data + tag_data_offset + 0x20u, orig_model_size + add_total);
		if (ev_pad > 0u)
			cb_mcc_shift_bsp_offsets_after_splice(out, tag_data_offset, orig_model_off + orig_vtx_size, ev_pad, -1);
		if (ei_pad > 0u)
		{
			uint32_t ei_pos = orig_model_off + orig_vtx_size + ev_pad + orig_idx_size;
			if (ei_pos > (tag_data_offset - ei_pad))
				ei_pos = tag_data_offset - ei_pad;
			cb_mcc_shift_bsp_offsets_after_splice(out, tag_data_offset, ei_pos, ei_pad, -1);
		}
	}
	buf_free(&ev);
	buf_free(&ei);

	if (cb_peek_map_version(pobj.xbox_map_path) == CACHE_VERSION_XBOX)
		baked_idx = out_map_bake_xbox_tag_closure(out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, &pobj);
	else
		baked_idx = out_map_bake_ce_or_mcc_tag_closure(out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, &pobj);

	if (flush_raw_now)
		cb_flush_deferred_media_pre_model(out, io_tag_data_offset);

	cb_pobj_free(&pobj);
	return baked_idx;
}

int32_t openforge_cb_import_donor_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null)
{
	uint32_t toff = tag_data_offset;
	return openforge_cb_import_donor_tag_ex(out, &toff, scnr_off, group_tag, tag_path, donor_map_path_or_null, 0);
}

int32_t openforge_cb_clone_tag(
	uint8_t **io_buf,
	uint32_t *io_size,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *source_tag_path,
	char const *new_tag_name,
	uint32_t *out_def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr)
{
	struct forge_byte_buf wrap;
	int32_t tag_count, i, src_idx = -1, cloned_idx;
	uint32_t io, g0, g1, g2, daddr, src_foff, new_foff;
	struct tag_schema_group const *sgrp;
	uint32_t root_sz;

	if (out_def_foff) *out_def_foff = 0;
	if (out_handle) *out_handle = 0xFFFFFFFFu;
	if (out_name_addr) *out_name_addr = 0;
	if (!io_buf || !*io_buf || !io_size || !source_tag_path || !new_tag_name)
		return -1;

	wrap.data = *io_buf;
	wrap.size = *io_size;
	wrap.capacity = *io_size;

	tag_count = read_s32(wrap.data + tag_data_offset + 0x0Cu);
	for (i = 0; i < tag_count; i++)
	{
		uint32_t eio = tag_data_offset + 0x28u + (uint32_t)i * 32u;
		uint32_t eg;
		uint32_t naddr;
		uint32_t noff;
		char const *nm;
		if ((uint64_t)eio + 32u > wrap.size)
			continue;
		eg = read_u32(wrap.data + eio + 0x00u);
		naddr = read_u32(wrap.data + eio + 0x10u);
		if (!forge_groups_compatible(eg, group_tag) || naddr < CE_TAG_BASE_ADDR)
			continue;
		if ((uint64_t)tag_data_offset + (uint64_t)(naddr - CE_TAG_BASE_ADDR) >= wrap.size)
			continue;
		noff = tag_data_offset + (naddr - CE_TAG_BASE_ADDR);
		nm = (char const *)(wrap.data + noff);
		if (!memchr(nm, '\0', (size_t)(wrap.size - noff)))
			continue;
		if (_stricmp(nm, new_tag_name) == 0)
		{
			uint32_t d = read_u32(wrap.data + eio + 0x14u);
			if (out_def_foff && d >= CE_TAG_BASE_ADDR)
				*out_def_foff = tag_data_offset + (d - CE_TAG_BASE_ADDR);
			if (out_handle) *out_handle = read_u32(wrap.data + eio + 0x0Cu);
			if (out_name_addr) *out_name_addr = naddr;
			return i;
		}
		if (src_idx < 0 && _stricmp(nm, source_tag_path) == 0)
			src_idx = i;
	}
	if (src_idx < 0)
		return -1;

	io = tag_data_offset + 0x28u + (uint32_t)src_idx * 32u;
	g0 = read_u32(wrap.data + io + 0x00u);
	g1 = read_u32(wrap.data + io + 0x04u);
	g2 = read_u32(wrap.data + io + 0x08u);
	daddr = read_u32(wrap.data + io + 0x14u);
	sgrp = forge_schema_group_get(g0);
	if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0 || daddr < CE_TAG_BASE_ADDR)
		return -1;
	root_sz = (uint32_t)sgrp->definition->size;
	src_foff = tag_data_offset + (daddr - CE_TAG_BASE_ADDR);
	if (src_foff + root_sz > wrap.size)
		return -1;

	new_foff = buf_alloc(&wrap, root_sz, 4);
	if (!new_foff || !wrap.data)
		return -1;
	memcpy(wrap.data + new_foff, wrap.data + src_foff, root_sz);
	out_map_clone_schema_blocks(&wrap, tag_data_offset, sgrp->definition, new_foff, 1);

	openforge_cb_ensure_tag_names_relocated(&wrap, tag_data_offset);
	cloned_idx = out_map_alloc_tag_instance(
		&wrap, tag_data_offset, scnr_off, g0, g1, g2,
		new_tag_name, new_foff, 0u, out_handle, out_name_addr);

	*io_buf = wrap.data;
	*io_size = wrap.size;
	if (out_def_foff) *out_def_foff = new_foff;
	return cloned_idx;
}

static int32_t out_map_clone_vehicle_tag_for_mp(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	int32_t src_vehi_tag_idx,
	int32_t unique_seq)
{
	uint32_t io, daddr, new_foff;
	struct tag_schema_group const *sgrp = forge_schema_group_get('vehi');
	uint32_t root_sz = (sgrp && sgrp->definition && sgrp->definition->size > 0)
		? (uint32_t)sgrp->definition->size : 1008u;
	char neutral_name[128];

	if (!out || !out->data || src_vehi_tag_idx < 0)
		return src_vehi_tag_idx;
	io = tag_data_offset + 0x28u + (uint32_t)src_vehi_tag_idx * 32u;
	if (io + 32u > out->size)
		return src_vehi_tag_idx;
	daddr = read_u32(out->data + io + 0x14u);
	if (daddr < CE_TAG_BASE_ADDR || tag_data_offset + (daddr - CE_TAG_BASE_ADDR) + root_sz > out->size)
		return src_vehi_tag_idx;

	new_foff = buf_alloc(out, root_sz, 4);
	if (!new_foff || !out->data)
		return src_vehi_tag_idx;
	memcpy(out->data + new_foff, out->data + tag_data_offset + (daddr - CE_TAG_BASE_ADDR), root_sz);
	if (sgrp && sgrp->definition)
		out_map_clone_schema_blocks(out, tag_data_offset, sgrp->definition, new_foff, 1);

	/* Give the placed vehicle a neutral tag path that does not match any of the 6 substring checks
	 * in game_engine_variant_vehicle_type (warthog, ghost, scorpion, rwarthog, banshee, turret)
	 * so standard halo.exe spawns it unconditionally in all multiplayer game modes! */
	snprintf(neutral_name, sizeof(neutral_name), "forge\\vehicles\\placed_unit_%d", (int)unique_seq);
	return out_map_alloc_tag_instance(
		out, tag_data_offset, scnr_off,
		'vehi', 'unit', 'obje',
		neutral_name, new_foff, 0u,
		NULL, NULL);
}

static int32_t out_map_create_item_collection_for_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t item_group,
	int32_t item_tag_idx,
	int32_t unique_seq,
	uint32_t *out_itmc_handle,
	uint32_t *out_itmc_name_addr)
{
	uint32_t io, item_handle, item_name_addr;
	uint32_t itmc_foff, perm_foff;
	char itmc_name[128];

	if (out_itmc_handle) *out_itmc_handle = 0xFFFFFFFFu;
	if (out_itmc_name_addr) *out_itmc_name_addr = 0u;
	if (!out || !out->data || item_tag_idx < 0)
		return -1;
	io = tag_data_offset + 0x28u + (uint32_t)item_tag_idx * 32u;
	if (io + 32u > out->size)
		return -1;
	item_handle = read_u32(out->data + io + 0x0Cu);
	item_name_addr = read_u32(out->data + io + 0x10u);

	itmc_foff = buf_alloc(out, (uint32_t)sizeof(struct item_collection_definition), 4);
	perm_foff = buf_alloc(out, (uint32_t)sizeof(struct item_permutation_definition), 4);
	if (!itmc_foff || !perm_foff || !out->data)
		return -1;

	memset(out->data + itmc_foff, 0, sizeof(struct item_collection_definition));
	write_s32(out->data + itmc_foff + 0x00u, 1);
	write_u32(out->data + itmc_foff + 0x04u, CE_TAG_BASE_ADDR + (perm_foff - tag_data_offset));
	write_u32(out->data + itmc_foff + 0x08u, 0u);
	write_s16(out->data + itmc_foff + 0x0Cu, 30); /* spawn_time = 30s */

	memset(out->data + perm_foff, 0, sizeof(struct item_permutation_definition));
	write_f32(out->data + perm_foff + 0x20u, 100.0f); /* weight = 100.0f */
	write_u32(out->data + perm_foff + 0x24u, item_group);
	write_u32(out->data + perm_foff + 0x28u, item_name_addr);
	write_s32(out->data + perm_foff + 0x2Cu, 0);
	write_u32(out->data + perm_foff + 0x30u, item_handle);

	snprintf(itmc_name, sizeof(itmc_name), "forge\\items\\placed_item_%d", (int)unique_seq);
	return out_map_alloc_tag_instance(
		out, tag_data_offset, scnr_off,
		'itmc', 0xFFFFFFFFu, 0xFFFFFFFFu,
		itmc_name, itmc_foff, 0u,
		out_itmc_handle, out_itmc_name_addr);
}

static int32_t out_map_bake_non_native_object(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t orig_vtx_size,
	uint32_t orig_idx_size,
	struct forge_pending_bake_obj const *pobj)
{
	if (!pobj)
		return -1;
	if (pobj->ocetags_json && pobj->ocetags_json_len > 0)
	{
		return out_map_bake_ocetags_package(
			out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, pobj);
	}
	if (pobj->vault_profile_idx >= 0 && pobj->vault_tag_idx >= 0)
	{
		return out_map_bake_vault_bundle(
			out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, pobj);
	}
	if (pobj->xbox_map_path[0])
	{
		if (cb_peek_map_version(pobj->xbox_map_path) == CACHE_VERSION_XBOX)
		{
			return out_map_bake_xbox_tag_closure(
				out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, pobj);
		}
		return out_map_bake_ce_or_mcc_tag_closure(
			out, tag_data_offset, scnr_off, orig_vtx_size, orig_idx_size, pobj);
	}
	return -1;
}

static uint32_t compute_ce_map_checksum(uint8_t const *map_bytes, uint32_t map_size, uint32_t tag_data_offset, uint32_t scnr_foff)
{
	uint32_t crc = 0xFFFFFFFFu;
	uint32_t tag_data_size;
	uint32_t vtx_off, model_sz;
	int32_t bsp_count, i;
	uint32_t bsp_addr;

	if (!map_bytes || tag_data_offset + 0x28u > map_size)
		return 0;

	/* 1. Structure BSPs (vanilla OpenCE/OpenSauce hashes BSPs contiguously from 0x800) */
	if (scnr_foff + 0x5B0u <= map_size)
	{
		bsp_count = read_s32(map_bytes + scnr_foff + 0x5A4u);
		bsp_addr = read_u32(map_bytes + scnr_foff + 0x5A8u);
		if (bsp_count > 0 && bsp_count <= 32 && bsp_addr >= CE_TAG_BASE_ADDR)
		{
			uint32_t barr_foff = tag_data_offset + (bsp_addr - CE_TAG_BASE_ADDR);
			uint32_t checksum_offset = 0x800u;
			for (i = 0; i < bsp_count; i++)
			{
				uint32_t beo = barr_foff + (uint32_t)i * 32u;
				if (beo + 32u <= map_size)
				{
					uint32_t bsz = read_u32(map_bytes + beo + 0x04u);
					if ((uint64_t)checksum_offset + bsz <= map_size)
						crc = forge_crc32_update(crc, map_bytes + checksum_offset, bsz);
					checksum_offset += bsz;
				}
			}
		}
	}

	/* 2. Model data (vertices + triangles) */
	vtx_off = read_u32(map_bytes + tag_data_offset + 0x14u);
	model_sz = read_u32(map_bytes + tag_data_offset + 0x20u);
	if (vtx_off >= 0x800u && (uint64_t)vtx_off + model_sz <= map_size)
		crc = forge_crc32_update(crc, map_bytes + vtx_off, model_sz);

	/* 3. Tag data */
	tag_data_size = read_u32(map_bytes + 0x14u);
	if ((uint64_t)tag_data_offset + tag_data_size <= map_size)
		crc = forge_crc32_update(crc, map_bytes + tag_data_offset, tag_data_size);

	return crc;
}

static uint32_t cb_compute_mcc_map_checksum(uint8_t const *map_bytes, uint32_t map_size, uint32_t tag_data_offset, uint32_t scnr_foff)
{
	uint32_t crc = 0xFFFFFFFFu;
	uint32_t tag_data_size, vtx_off, model_sz;
	uint32_t base_va = CE_TAG_BASE_ADDR;
	int32_t bsp_count, i;
	uint32_t bsp_addr;

	if (!map_bytes || tag_data_offset + 0x28u > map_size)
		return 1u;

	/* 1. Structure BSPs (MCC v13 stores file offsets per BSP descriptor) */
	if (scnr_foff + 0x5B0u <= map_size)
	{
		bsp_count = read_s32(map_bytes + scnr_foff + 0x5A4u);
		bsp_addr = read_u32(map_bytes + scnr_foff + 0x5A8u);
		if (bsp_count > 0 && bsp_count <= 32 && bsp_addr >= base_va)
		{
			uint32_t barr_foff = tag_data_offset + (bsp_addr - base_va);
			for (i = 0; i < bsp_count && barr_foff + (uint32_t)(i + 1) * 32u <= map_size; i++)
			{
				uint32_t beo = barr_foff + (uint32_t)i * 32u;
				uint32_t bfoff = read_u32(map_bytes + beo + 0x00u);
				uint32_t bsz = read_u32(map_bytes + beo + 0x04u);
				if (bfoff >= 0x800u && (uint64_t)bfoff + bsz <= map_size)
				{
					if (bsz >= 0x18u)
					{
						uint32_t vtx_sz = read_u32(map_bytes + bfoff + 0x04u);
						uint32_t vtx_foff = read_u32(map_bytes + bfoff + 0x08u);
						if (vtx_sz > 0u && (uint64_t)vtx_foff + vtx_sz <= map_size)
							crc = forge_crc32_update(crc, map_bytes + vtx_foff, vtx_sz);
					}
					crc = forge_crc32_update(crc, map_bytes + bfoff, bsz);
				}
			}
		}
	}

	/* 2. Model data */
	vtx_off = read_u32(map_bytes + tag_data_offset + 0x14u);
	model_sz = read_u32(map_bytes + tag_data_offset + 0x20u);
	if (vtx_off >= 0x800u && (uint64_t)vtx_off + model_sz <= map_size)
		crc = forge_crc32_update(crc, map_bytes + vtx_off, model_sz);

	/* 3. Tag data */
	tag_data_size = read_u32(map_bytes + 0x14u);
	if ((uint64_t)tag_data_offset + tag_data_size <= map_size)
		crc = forge_crc32_update(crc, map_bytes + tag_data_offset, tag_data_size);

	return crc ? crc : 1u;
}

static int forge_mem_source_read(void *context, uint64_t offset, uint32_t size, void *buffer)
{
	struct forge_byte_buf const *buf = (struct forge_byte_buf const *)context;
	if (!buf || !buf->data || offset > buf->size || size > buf->size - offset)
		return 0;
	if (size > 0)
		memcpy(buffer, buf->data + (size_t)offset, size);
	return 1;
}

static void inplace_apply_default_object_edit(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	struct forge_default_object_edit const *de)
{
	static struct
	{
		uint32_t group_tag;
		uint32_t blk_off;
		uint32_t elem_sz;
	} const obj_blocks[8] = {
		{ 'scen', (uint32_t)offsetof(struct scenario, scenery), 72u },
		{ 'bipd', (uint32_t)offsetof(struct scenario, bipeds), 120u },
		{ 'vehi', (uint32_t)offsetof(struct scenario, vehicles), 120u },
		{ 'eqip', (uint32_t)offsetof(struct scenario, equipment), 40u },
		{ 'weap', (uint32_t)offsetof(struct scenario, weapons), 92u },
		{ 'mach', (uint32_t)offsetof(struct scenario, machines), 64u },
		{ 'ctrl', (uint32_t)offsetof(struct scenario, controls), 64u },
		{ 'lifi', (uint32_t)offsetof(struct scenario, light_fixtures), 88u }
	};
	uint32_t best_obj_foff = 0;
	float best_obj_d2 = 36.0f; /* Within 6.0 world units of original spawn position */
	uint32_t best_ne_foff = 0;
	float best_ne_d2 = 36.0f;
	size_t b;
	int32_t i;

	if (!out || !out->data || !de || !de->active)
		return;

	/* 1. Search standard scenario object placement blocks matching group_tag */
	for (b = 0; b < 8; b++)
	{
		uint32_t f_off;
		int32_t cnt;
		uint32_t addr, arr_foff;
		if (de->group_tag != 0 && obj_blocks[b].group_tag != de->group_tag)
			continue;
		f_off = scnr_foff + obj_blocks[b].blk_off;
		if (f_off + 12u > out->size)
			continue;
		cnt = read_s32(out->data + f_off + 0u);
		addr = read_u32(out->data + f_off + 4u);
		if (cnt <= 0 || addr < CE_TAG_BASE_ADDR)
			continue;
		arr_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
		for (i = 0; i < cnt; i++)
		{
			uint32_t eo = arr_foff + (uint32_t)i * obj_blocks[b].elem_sz;
			float ex, ey, ez, dx, dy, dz, d2;
			if (eo + obj_blocks[b].elem_sz > out->size)
				break;
			ex = read_f32(out->data + eo + 0x08u);
			ey = read_f32(out->data + eo + 0x0Cu);
			ez = read_f32(out->data + eo + 0x10u);
			dx = ex - de->orig_x;
			dy = ey - de->orig_y;
			dz = ez - de->orig_z;
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_obj_d2)
			{
				best_obj_d2 = d2;
				best_obj_foff = eo;
			}
		}
	}

	/* 2. Search multiplayer netgame_equipment block (MP weapons, powerups, grenades) */
	if (de->group_tag == 0 || de->group_tag == 'weap' || de->group_tag == 'eqip' || de->group_tag == 'vehi')
	{
		uint32_t ne_field = scnr_foff + (uint32_t)offsetof(struct scenario, netgame_equipment);
		if (ne_field + 12u <= out->size)
		{
			int32_t cnt = read_s32(out->data + ne_field + 0u);
			uint32_t addr = read_u32(out->data + ne_field + 4u);
			if (cnt > 0 && addr >= CE_TAG_BASE_ADDR)
			{
				uint32_t arr_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
				for (i = 0; i < cnt; i++)
				{
					uint32_t eo = arr_foff + (uint32_t)i * 144u;
					float ex, ey, ez, dx, dy, dz, d2;
					if (eo + 144u > out->size)
						break;
					ex = read_f32(out->data + eo + 0x40u);
					ey = read_f32(out->data + eo + 0x44u);
					ez = read_f32(out->data + eo + 0x48u);
					dx = ex - de->orig_x;
					dy = ey - de->orig_y;
					dz = ez - de->orig_z;
					d2 = dx * dx + dy * dy + dz * dz;
					if (d2 < best_ne_d2)
					{
						best_ne_d2 = d2;
						best_ne_foff = eo;
					}
				}
			}
		}
	}

	/* 3. Apply mutation to whichever SINGLE closer entry matched (never both) */
	if (best_ne_foff > 0 && (best_obj_foff == 0 || best_ne_d2 <= best_obj_d2))
	{
		if (de->deleted)
		{
			write_s16(out->data + best_ne_foff + 0x04u, 0);
			write_s16(out->data + best_ne_foff + 0x06u, 0);
			write_s16(out->data + best_ne_foff + 0x08u, 0);
			write_s16(out->data + best_ne_foff + 0x0Au, 0);
			write_s32(out->data + best_ne_foff + 0x5Cu, -1);
			write_f32(out->data + best_ne_foff + 0x40u, -99999.0f);
			write_f32(out->data + best_ne_foff + 0x44u, -99999.0f);
			write_f32(out->data + best_ne_foff + 0x48u, -99999.0f);
		}
		else
		{
			write_f32(out->data + best_ne_foff + 0x40u, de->new_x);
			write_f32(out->data + best_ne_foff + 0x44u, de->new_y);
			write_f32(out->data + best_ne_foff + 0x48u, de->new_z);
			write_f32(out->data + best_ne_foff + 0x4Cu, de->new_yaw);
		}
	}
	else if (best_obj_foff > 0)
	{
		if (de->deleted)
		{
			write_s16(out->data + best_obj_foff + 0x00u, -1);
			write_f32(out->data + best_obj_foff + 0x08u, -99999.0f);
			write_f32(out->data + best_obj_foff + 0x0Cu, -99999.0f);
			write_f32(out->data + best_obj_foff + 0x10u, -99999.0f);
		}
		else
		{
			write_f32(out->data + best_obj_foff + 0x08u, de->new_x);
			write_f32(out->data + best_obj_foff + 0x0Cu, de->new_y);
			write_f32(out->data + best_obj_foff + 0x10u, de->new_z);
			write_f32(out->data + best_obj_foff + 0x14u, de->new_yaw);
			write_f32(out->data + best_obj_foff + 0x18u, de->new_pitch);
			write_f32(out->data + best_obj_foff + 0x1Cu, de->new_roll);
		}
	}
}

extern int forge_baked_archive_make(
	struct forge_scenario_edit_state const *edits,
	char *path,
	unsigned long path_size,
	char *id,
	unsigned long id_size,
	uint32_t *size);
extern int forge_baked_local_lines(struct forge_scenario_edit_state const *edits, char *text, unsigned long text_size);

static uint32_t forge_crc32_skip_cr(void const *data, size_t len)
{
	unsigned char const *bytes = (unsigned char const *)data;
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;

	if (!bytes || len == 0)
		return 0u;
	for (i = 0; i < len; i++)
	{
		unsigned char ch = bytes[i];
		int bit;
		if (ch == '\r')
			continue;
		crc ^= (uint32_t)ch;
		for (bit = 0; bit < 8; bit++)
		{
			if (crc & 1u)
				crc = (crc >> 1) ^ 0xEDB88320u;
			else
				crc >>= 1;
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

static int append_forge_map_metadata_and_preview_trailer(
	struct forge_byte_buf *out,
	char const *output_map_name,
	char const *base_map_label,
	char const *blueprint_map_path,
	struct forge_scenario_edit_state const *edits,
	struct forge_source_map const *ce_base_map,
	struct forge_pending_bake_obj const *pending_objs,
	int pending_count,
	uint32_t file_bias)
{
	struct forge_byte_buf state_buf;
	struct forge_map_blueprint_data *bp = NULL;
	char custom_bmp_hint[512];
	char desc_buf[512];
	char line[512];
	uint8_t *bmp_mem = NULL;
	uint32_t bmp_size = 0, desc_len = 0;
	uint32_t state_foff = 0, state_size = 0, bmp_foff = 0, desc_foff = 0;
	/* the tags of a stock map's placed objects, saved in it: the archive
	(forge_baked_archive_make), last in the file, and where its line's offset
	is in the state's text, written once the file has a place for it */
	char baked_path[1024];
	char baked_id[40];
	uint32_t baked_size = 0;
	uint32_t baked_line = 0;
	uint32_t checksum_hex_off = 0;
	uint32_t state_start_off = 0;
	int line_len, i, j;

	buf_init(&state_buf, 16384u);
	line_len = snprintf(line, sizeof(line),
		"[OpenForge Map]\r\n"
		"ForgeSource=UserCreated\r\n"
		"Map Name: %s\r\n"
		"Base Map: %s\r\n"
		"Author: OpenCE : Forge Creator\r\n"
		"Objects Placed: %d\r\n"
		"AI Squads: %d\r\n"
		"FormatVersion=2\r\n"
		"%s"
		"Checksum=",
		output_map_name,
		base_map_label,
		edits ? (int)edits->placed_object_count : 0,
		edits ? (int)edits->ai_spawn_count : 0,
		(edits && edits->clear_stock_objects) ? "ClearStockObjects=1\r\n" : "");
	if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
	{
		buf_free(&state_buf);
		return 0;
	}
	checksum_hex_off = state_buf.size;
	{
		static char const crc_hdr_tail[] = "00000000\r\n[ForgeState]\r\n";
		if (!cb_buf_append_bytes(&state_buf, crc_hdr_tail, (uint32_t)(sizeof(crc_hdr_tail) - 1u)))
		{
			buf_free(&state_buf);
			return 0;
		}
		state_start_off = checksum_hex_off + 10u;
	}

	if (edits)
	{
		int emitted_de = 0;
		int emitted_po = 0;
		if (edits->clear_stock_objects)
		{
			static char const clear_line[] = "ClearStockObjects=1\r\n";
			if (!cb_buf_append_bytes(&state_buf, clear_line, (uint32_t)(sizeof(clear_line) - 1u)))
			{
				buf_free(&state_buf);
				return 0;
			}
		}
		for (i = 0; i < edits->default_edit_count; i++)
		{
			struct forge_default_object_edit const *de = &edits->default_edits[i];
			if (!de->active)
				continue;
			line_len = snprintf(line, sizeof(line),
				"DEFAULT_EDIT|%u|%d|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%s\r\n",
				(unsigned)de->group_tag, (int)de->deleted,
				de->orig_x, de->orig_y, de->orig_z,
				de->new_x, de->new_y, de->new_z,
				de->new_yaw, de->new_pitch, de->new_roll,
				de->tag_path);
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			if (de->scenario_category >= 0 && de->scenario_block_index >= 0)
			{
				line_len = snprintf(line, sizeof(line),
					"DEFAULT_INDEX|%d|%d|%d\r\n",
					emitted_de, (int)de->scenario_category, (int)de->scenario_block_index);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			if (!de->deleted && (de->physics_mode != 0 || de->group_id != 0))
			{
				line_len = snprintf(line, sizeof(line),
					"DEFAULT_PROPS|%d|%u|0|%u\r\n",
					emitted_de, (unsigned)de->physics_mode, (unsigned)de->group_id);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			emitted_de++;
		}
		for (i = 0; i < edits->placed_object_count; i++)
		{
			struct forge_placed_object_entry const *po = &edits->placed_objects[i];
			int baked = 0;
			if (!po->tag_path[0] || po->x < -90000.0f)
				continue;
			if (ce_base_map && po->group_tag != 'effe' && po->group_tag != 'deca')
			{
				uint32_t g = po->group_tag;
				if (g == 'mach' || g == 'lifi' || g == 'ctrl')
					;
				else if (g == 'scen' || po->category == _forge_object_scenery) g = 'scen';
				else if (g == 'bipd' || po->category == _forge_object_biped) g = 'bipd';
				else if (g == 'vehi' || po->category == _forge_object_vehicle) g = 'vehi';
				else if (g == 'weap' || po->category == _forge_object_weapon) g = 'weap';
				else if (g == 'eqip' || po->category == _forge_object_equipment) g = 'eqip';
				if (src_map_find_tag_or_variant(ce_base_map, g, po->tag_path) >= 0)
					baked = 1;
				else
				{
					for (j = 0; j < pending_count; j++)
					{
						if (pending_objs[j].group_tag == g &&
							_stricmp(pending_objs[j].tag_path, po->tag_path) == 0 &&
							pending_objs[j].baked_tag_idx >= 0)
						{
							baked = 1;
							break;
						}
					}
				}
			}
			/* (a vehicle's ALWAYS SPAWN, before its OBJECT line: the level
			reads it as it makes the object from that line. A build of before
			reads none of it) */
			if (po->always_spawn)
			{
				static char const always_line[] = "OBJECT_ALWAYS_SPAWN\r\n";
				if (!cb_buf_append_bytes(&state_buf, always_line, (uint32_t)(sizeof(always_line) - 1u)))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			/* (an emitter's DEAL DAMAGE off, the same way) */
			if (po->no_damage)
			{
				static char const no_damage_line[] = "OBJECT_NO_DAMAGE\r\n";
				if (!cb_buf_append_bytes(&state_buf, no_damage_line, (uint32_t)(sizeof(no_damage_line) - 1u)))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			/* (a scenery's COLLISION off, the same way) */
			if (po->no_collision)
			{
				static char const no_collision_line[] = "OBJECT_NO_COLLISION\r\n";
				if (!cb_buf_append_bytes(&state_buf, no_collision_line, (uint32_t)(sizeof(no_collision_line) - 1u)))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			/* (a door's OPENS CLOSED ONLY, the same way) */
			if (po->closed_door)
			{
				static char const closed_door_line[] = "OBJECT_CLOSED_DOOR\r\n";
				if (!cb_buf_append_bytes(&state_buf, closed_door_line, (uint32_t)(sizeof(closed_door_line) - 1u)))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			/* (and a scenery's SCALE, the same way) */
			if (po->scale > 0.0f)
			{
				char scale_line[48];
				int scale_len = snprintf(scale_line, sizeof(scale_line), "OBJECT_SCALE|%.3f\r\n", (double)po->scale);

				if (scale_len > 0 && !cb_buf_append_bytes(&state_buf, scale_line, (uint32_t)scale_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			line_len = snprintf(line, sizeof(line),
				"OBJECT|%u|%d|%d|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d|%s\r\n",
				(unsigned)po->group_tag,
				(int)po->source_cache_id,
				baked,
				po->x, po->y, po->z,
				po->yaw, po->pitch, po->roll,
				(int)po->team_index,
				po->tag_path);
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			if (po->physics_mode != 0 || po->group_id != 0)
			{
				line_len = snprintf(line, sizeof(line),
					"OBJECT_PROPS|%d|%u|0|%u\r\n",
					emitted_po, (unsigned)po->physics_mode, (unsigned)po->group_id);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
			emitted_po++;
		}
		/* the campaign's tags its spawns use, which the level copies in as it loads */
		for (i = 0; i < edits->ai_actor_count; i++)
		{
			char actor_line[512];

			line_len = snprintf(actor_line, sizeof(actor_line), "%s|%s|%s\r\n",
				edits->ai_actors[i].group_tag == 'weap' ? "AI_WEAPON" : "AI_ACTOR",
				edits->ai_actors[i].map, edits->ai_actors[i].path);
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, actor_line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
		}
		/* the AI's spawns, on any base map: the level plays them from here
		(forge_ai_saved_parse), its encounters left as the map has them */
		if (edits->ai_spawns_edited)
		{
			char ai_line[1024];

			line_len = snprintf(ai_line, sizeof(ai_line), "AI_SPAWNS_SAVED|%d\r\n", edits->replace_ai_spawns);
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, ai_line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			for (i = 0; i < edits->ai_spawn_count; i++)
			{
				struct forge_ai_spawn_entry const *ai = &edits->ai_spawns[i];

				if (!ai->active || !ai->actor_variant_path[0])
					continue;
				line_len = snprintf(ai_line, sizeof(ai_line),
					"AI_SPAWN|%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%d|%d|%u|%d|%d|%d|%d|%s|%s|fx=%d|ck=%d|ht=%d|gl=%d|gn=%d|gw=%d|gs=%d|gf=%d|ga=%d\r\n",
					ai->x, ai->y, ai->z, ai->yaw,
					(int)ai->team, (int)ai->unit_count,
					(int)ai->respawn_alive, (int)ai->respawn_delay_seconds, (int)ai->respawn_total,
					(unsigned)ai->gametype_flags,
					(int)ai->encounter_index, (int)ai->squad_index, (int)ai->location_index, (int)ai->detached,
					ai->actor_variant_path, ai->weapon_path, (int)ai->spawn_effect, (int)ai->cloaked,
					(int)ai->hover_height, (int)ai->goal, (int)ai->goal_link, (int)ai->goal_who, (int)ai->goal_start,
					(int)ai->goal_follow, (int)ai->goal_alert);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, ai_line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
		}
		/* a stock map's spawns and flags (a Custom Edition base has them in
		its scenario): each whole, and that they stand in the map's place, so
		one deleted stays deleted */
		if (!ce_base_map && edits->replace_player_spawns)
		{
			line_len = snprintf(line, sizeof(line), "PLAYER_SPAWNS_SAVED\r\n");
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			for (i = 0; i < edits->player_spawn_count; i++)
			{
				struct forge_player_spawn_entry const *sp = &edits->player_spawns[i];
				line_len = snprintf(line, sizeof(line),
					"PLAYER_SPAWN|%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%d|%d|%d\r\n",
					sp->x, sp->y, sp->z, sp->yaw,
					(int)sp->team_index, (int)sp->bsp_index,
					(int)sp->type0, (int)sp->type1, (int)sp->type2, (int)sp->type3);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
		}
		if (!ce_base_map && edits->replace_netgame_flags)
		{
			line_len = snprintf(line, sizeof(line), "NETGAME_FLAGS_SAVED\r\n");
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			for (i = 0; i < edits->netgame_flag_count; i++)
			{
				struct forge_netgame_flag_entry const *nf = &edits->netgame_flags[i];
				/* (Firefight's have their FF_SPAWN lines) */
				if (nf->type == 15)
					continue;
				line_len = snprintf(line, sizeof(line),
					"NETGAME_FLAG|%.4f|%.4f|%.4f|%.4f|%d|%d|%s\r\n",
					nf->x, nf->y, nf->z, nf->yaw,
					(int)nf->type, (int)nf->usage_id, nf->weapon_group_path);
				if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
				{
					buf_free(&state_buf);
					return 0;
				}
			}
		}
		for (i = 0; i < edits->netgame_flag_count; i++)
		{
			struct forge_netgame_flag_entry const *nf = &edits->netgame_flags[i];
			if (nf->type != 15)
				continue;
			line_len = snprintf(line, sizeof(line),
				"FF_SPAWN|%.4f|%.4f|%.4f|%.4f|%d\r\n",
				nf->x, nf->y, nf->z, nf->yaw,
				(int)nf->usage_id);
			if (line_len > 0 && !cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
		}
	}

	/* the map's general settings (openforge_map_settings.c): its name, sky,
	players' bipeds and hands, atmosphere; read as its level loads */
	if (edits && state_buf.data)
	{
		char settings_lines[4096];
		int settings_length = forge_map_settings_save_lines(settings_lines, sizeof(settings_lines));

		if (settings_length > 0 && !cb_buf_append_bytes(&state_buf, settings_lines, (uint32_t)settings_length))
		{
			buf_free(&state_buf);
			return 0;
		}
	}

	/* its damage and kill volumes (openforge_volumes.c), and the map's own it
	moved or set; read as its level loads */
	if (edits && state_buf.data && forge_sections_count() > 0)
	{
		/* (a campaign level's: its seals are among its volumes, the
		doorways' made none of again, forge_sections.c) */
		static char const seals_line[] = "SEALS_SAVED\r\n";
		if (!cb_buf_append_bytes(&state_buf, seals_line, (uint32_t)(sizeof(seals_line) - 1u)))
		{
			buf_free(&state_buf);
			return 0;
		}
	}
	if (edits && state_buf.data)
	{
		char *volume_lines = (char *)malloc(0x40000u);
		int volume_length = volume_lines ? forge_volumes_save_lines(volume_lines, 0x40000u) : 0;

		if (volume_length > 0 && !cb_buf_append_bytes(&state_buf, volume_lines, (uint32_t)volume_length))
		{
			free(volume_lines);
			buf_free(&state_buf);
			return 0;
		}
		free(volume_lines);
	}

	/* its AI routes' points (forge_ai_routes.c); read as its level loads */
	if (edits && state_buf.data)
	{
		char *route_lines = (char *)malloc(0x20000u);
		int route_length = route_lines ? forge_ai_routes_save_lines(route_lines, 0x20000u) : 0;

		if (route_length > 0 && !cb_buf_append_bytes(&state_buf, route_lines, (uint32_t)route_length))
		{
			free(route_lines);
			buf_free(&state_buf);
			return 0;
		}
		free(route_lines);
	}

	/* its guided events and welded children (openforge_events.c) */
	if (edits && state_buf.data)
	{
		char *event_lines = (char *)malloc(0x20000u);
		int event_length = event_lines ? openforge_events_save_lines(event_lines, 0x20000u) : 0;

		if (event_length > 0 && !cb_buf_append_bytes(&state_buf, event_lines, (uint32_t)event_length))
		{
			free(event_lines);
			buf_free(&state_buf);
			return 0;
		}
		free(event_lines);
	}

	/* (the tags the bake leaves out, MCC's own content: each machine reads
	them from its own profiles, forge_level_local_tags_add) */
	if (edits && !ce_base_map && state_buf.data)
	{
		char *local_lines = (char *)malloc(0x20000u);
		int local_length = local_lines ? forge_baked_local_lines(edits, local_lines, 0x20000u) : 0;

		if (local_length > 0 && !cb_buf_append_bytes(&state_buf, local_lines, (uint32_t)local_length))
		{
			free(local_lines);
			buf_free(&state_buf);
			return 0;
		}
		free(local_lines);
	}
	if (edits && !ce_base_map &&
		forge_baked_archive_make(edits, baked_path, sizeof(baked_path), baked_id, sizeof(baked_id), &baked_size) &&
		baked_size)
	{
		line_len = snprintf(line, sizeof(line), "BAKED_TAGS|00000000|%u|%s\r\n", (unsigned)baked_size, baked_id);
		if (line_len > 0 && state_buf.data)
		{
			uint32_t o = state_buf.size;
			if (!cb_buf_append_bytes(&state_buf, line, (uint32_t)line_len))
			{
				buf_free(&state_buf);
				return 0;
			}
			baked_line = o + 11u;
		}
	}

	desc_len = (uint32_t)snprintf(desc_buf, sizeof(desc_buf),
		"OpenCE : Forge Map: %s\r\n"
		"Base Map: %s\r\n"
		"Author: OpenCE : Forge Creator\r\n"
		"Objects Placed: %d\r\n",
		output_map_name,
		base_map_label,
		edits ? (int)edits->placed_object_count : 0);

	snprintf(custom_bmp_hint, sizeof(custom_bmp_hint), "OpenForge/custom_bmp/%s.bmp", output_map_name);
	bp = (struct forge_map_blueprint_data *)calloc(1, sizeof(*bp));
	if (bp)
	{
		forge_load_map_blueprint(blueprint_map_path, bp);
		bmp_mem = build_blueprint_bmp_buffer(custom_bmp_hint, bp, edits, &bmp_size);
		forge_free_map_blueprint(bp);
		free(bp);
		bp = NULL;
	}

	if (!ce_base_map)
		buf_alloc(out, 0, 32);

	if (state_buf.data && state_buf.size > 0)
	{
		state_size = state_buf.size;
		state_foff = buf_alloc(out, state_size + 1u, 4);
		if (state_foff && out->data)
		{
			memcpy(out->data + state_foff, state_buf.data, state_size);
			out->data[state_foff + state_size] = 0;
		}
	}
	buf_free(&state_buf);

	if (bmp_mem && bmp_size > 0)
	{
		bmp_foff = buf_alloc(out, bmp_size, 4);
		if (bmp_foff && out->data)
			memcpy(out->data + bmp_foff, bmp_mem, bmp_size);
		free(bmp_mem);
	}

	if (desc_len > 0)
	{
		desc_foff = buf_alloc(out, desc_len + 1u, 4);
		if (desc_foff && out->data)
		{
			memcpy(out->data + desc_foff, desc_buf, desc_len);
			out->data[desc_foff + desc_len] = 0;
		}
	}

	if (ce_base_map)
		buf_alloc(out, 0, 32);

	/* (after the state, so a save over this map strips it with the rest) */
	if (baked_size && baked_line && state_foff)
	{
		uint32_t baked_foff = buf_alloc(out, baked_size, 4);
		FILE *baked_file = fopen(baked_path, "rb");

		if (baked_foff && out->data && baked_file &&
			fread(out->data + baked_foff, 1, baked_size, baked_file) == baked_size)
		{
			char digits[9];

			snprintf(digits, sizeof(digits), "%08X", (unsigned)(baked_foff + file_bias));
			memcpy(out->data + state_foff + baked_line, digits, 8);
		}
		if (baked_file)
			fclose(baked_file);
		remove(baked_path);
	}
	if (out->data && state_foff && state_size > state_start_off && checksum_hex_off > 0)
	{
		uint32_t body_crc = forge_crc32_skip_cr(
			out->data + state_foff + state_start_off,
			(size_t)(state_size - state_start_off));
		char crc_hex[9];
		snprintf(crc_hex, sizeof(crc_hex), "%08x", (unsigned)body_crc);
		memcpy(out->data + state_foff + checksum_hex_off, crc_hex, 8);
	}

	if (!out->data)
		return 0;

	memset(out->data + 0x20u, 0, 32);
	snprintf((char *)(out->data + 0x20u), 32, "%s", output_map_name);
	write_u32(out->data + 0x1E4u, state_foff ? state_foff + file_bias : 0u);
	write_u32(out->data + 0x1E8u, state_size);
	write_u32(out->data + 0x1ECu, bmp_foff ? bmp_foff + file_bias : 0u);
	write_u32(out->data + 0x1F0u, bmp_size);
	write_u32(out->data + 0x1F4u, desc_foff ? desc_foff + file_bias : 0u);
	write_u32(out->data + 0x1F8u, desc_len);
	write_u32(out->data + 0x1FCu, 0x464C4731u); /* 'FLG1' OpenCE : Forge map signature */
	/* the name map lists show it by (custom_edition_maps.c), 'FGDN' then
	the name: where the header has nothing, or a name of before */
	{
		uint8_t *name_field = out->data + FORGE_DISPLAY_NAME_HEADER_OFFSET;
		char const *display_name = forge_map_settings_get()->display_name;
		int empty = 1;
		uint32_t b;

		for (b = 0; b < FORGE_DISPLAY_NAME_HEADER_SIZE; b++)
			empty = empty && !name_field[b];
		if (empty || read_u32(name_field) == FORGE_DISPLAY_NAME_MAGIC)
		{
			memset(name_field, 0, FORGE_DISPLAY_NAME_HEADER_SIZE);
			if (display_name[0])
			{
				write_u32(name_field, FORGE_DISPLAY_NAME_MAGIC);
				snprintf((char *)name_field + 4, FORGE_DISPLAY_NAME_HEADER_SIZE - 4, "%s", display_name);
			}
		}
	}
	return 1;
}

/* ---------- a map made on a campaign level, slim (forge_slim_map.c) */

/* a file of custom_maps put in another's place (the Forge host's paths:
openforge_runtime_tags.c's forge_host_fopen) */
static int forge_custom_map_replace(char const *from, char const *to)
{
	char from_xbox[600], to_xbox[600];
	char from_host[1024], to_host[1024];
	FILE *in_f, *out_f;
	uint8_t *chunk;
	int ok;

	snprintf(from_xbox, sizeof(from_xbox), "d:\\%s", from);
	snprintf(to_xbox, sizeof(to_xbox), "d:\\%s", to);
	{
		char *c;

		for (c = from_xbox; *c; c++)
			if (*c == '/') *c = '\\';
		for (c = to_xbox; *c; c++)
			if (*c == '/') *c = '\\';
	}
	platform_translate_path(from_xbox, from_host, sizeof(from_host));
	platform_translate_path(to_xbox, to_host, sizeof(to_host));
	if (cb_move_replace_atomic(from_host, to_host))
		return 1;
	remove(to);
	if (rename(from_host, to_host) == 0)
		return 1;
	/* (copied, where a rename can't: the old file still open) */
	in_f = fopen(from, "rb");
	out_f = in_f ? fopen(to, "wb") : NULL;
	chunk = (uint8_t *)malloc(0x40000u);
	ok = in_f && out_f && chunk;
	while (ok)
	{
		size_t got = fread(chunk, 1, 0x40000u, in_f);

		if (got == 0)
			break;
		ok = fwrite(chunk, 1, got, out_f) == got;
	}
	if (in_f)
		fclose(in_f);
	if (out_f && fclose(out_f) != 0)
		ok = 0;
	free(chunk);
	/* (kept when it is all there is) */
	if (ok)
		remove(from);
	return ok;
}

/* the base (`base_size` bytes of `in_f`, its trailer left out) written slim
to `temp_path`, with the saved map's trailer: 1 when it is whole */
static int forge_build_xbox_slim_map(
	FILE *in_f,
	uint32_t base_size,
	char const *temp_path,
	char const *output_map_name,
	char const *base_stem,
	char const *xbox_path,
	struct forge_scenario_edit_state const *edits)
{
	static uint8_t const zeros[32];
	uint8_t header[0x800];
	uint32_t written = 0, body_end;
	struct forge_byte_buf out;
	FILE *out_f;
	int ok;

	out_f = fopen(temp_path, "wb");
	if (!out_f)
	{
		error(_error_silent, "forge: save: %s can't be made", temp_path);
		return 0;
	}
	ok = forge_slim_map_write(in_f, base_size, forge_map_settings_get()->section, out_f, header, &written);
	body_end = (written + 31u) & ~31u;
	buf_init(&out, 0x800u + 65536u);
	ok = ok && out.data;
	if (ok)
	{
		memcpy(out.data, header, sizeof(header));
		out.size = sizeof(header);
		ok = append_forge_map_metadata_and_preview_trailer(&out, output_map_name, base_stem, xbox_path, edits, NULL,
			NULL, 0, body_end - 0x800u);
	}
	ok = ok && fseek(out_f, (long)written, SEEK_SET) == 0 &&
		fwrite(zeros, 1, body_end - written, out_f) == body_end - written &&
		(out.size <= 0x800u || fwrite(out.data + 0x800u, 1, out.size - 0x800u, out_f) == out.size - 0x800u) &&
		fseek(out_f, 0, SEEK_SET) == 0 && fwrite(out.data, 1, 0x800u, out_f) == 0x800u;
	if (fclose(out_f) != 0)
		ok = 0;
	buf_free(&out);
	if (!ok)
		remove(temp_path);
	return ok;
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((unused))
#endif
static int forge_build_xbox_flg1_map(
	char const *want_file,
	char const *base_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits)
{
	char xbox_path[512];
	char base_stem[64];
	char map_path[512];
	char temp_flg1_path[560];
	FILE *in_f = NULL;
	FILE *out_f = NULL;
	long raw_sz = 0;
	struct forge_byte_buf out;

	if (!cb_is_valid_output_map_name(output_map_name))
		return 0;

	snprintf(base_stem, sizeof(base_stem), "%s", want_file);
	{
		char *dot = strrchr(base_stem, '.');
		if (dot)
			*dot = '\0';
	}
	if (!base_stem[0])
		snprintf(base_stem, sizeof(base_stem), "bloodgulch");

	snprintf(xbox_path, sizeof(xbox_path), "maps/%s.map", base_stem);
	in_f = fopen(xbox_path, "rb");
	if (!in_f && base_map_path && base_map_path[0])
	{
		snprintf(xbox_path, sizeof(xbox_path), "%s", base_map_path);
		in_f = fopen(xbox_path, "rb");
	}
	if (!in_f)
	{
		error(_error_silent, "forge: save: no Xbox base map maps/%s.map (nor %s)", base_stem,
			base_map_path ? base_map_path : "-");
		return 0;
	}

	if (fseek(in_f, 0, SEEK_END) != 0 || (raw_sz = ftell(in_f)) < 0x800L || fseek(in_f, 0, SEEK_SET) != 0)
	{
		error(_error_silent, "forge: save: %s can't be read (%ld bytes)", xbox_path, raw_sz);
		fclose(in_f);
		return 0;
	}

	/* If in_f is an already-saved FLG1 Xbox map, strip its previous trailer at 0x1E4 and preserve its Base Map stem */
	{
		uint8_t hdr_peek[0x200];
		if (fread(hdr_peek, 1, sizeof(hdr_peek), in_f) == sizeof(hdr_peek))
		{
			uint32_t prev_sig = read_u32(hdr_peek + 0x1FCu);
			uint32_t prev_st = read_u32(hdr_peek + 0x1E4u);
			uint32_t prev_st_sz = read_u32(hdr_peek + 0x1E8u);
			if (prev_sig == 0x464C4731u && prev_st >= 0x800u && (long)prev_st < raw_sz)
			{
				if (prev_st_sz > 0 && prev_st_sz < FORGE_STATE_TEXT_MAX && (long)(prev_st + prev_st_sz) <= raw_sz)
				{
					char *st_buf = (char *)malloc(prev_st_sz + 1u);
					if (st_buf)
					{
						if (fseek(in_f, (long)prev_st, SEEK_SET) == 0 &&
							fread(st_buf, 1, prev_st_sz, in_f) == prev_st_sz)
						{
							char const *bm;
							st_buf[prev_st_sz] = '\0';
							bm = strstr(st_buf, "Base Map: ");
							if (bm)
							{
								size_t bi = 0;
								bm += 10;
								while (bm[bi] && bm[bi] != '\r' && bm[bi] != '\n' && bi + 1 < sizeof(base_stem))
								{
									base_stem[bi] = bm[bi];
									bi++;
								}
								base_stem[bi] = '\0';
							}
						}
						free(st_buf);
					}
				}
				raw_sz = (long)prev_st;
			}
		}
		fseek(in_f, 0, SEEK_SET);
	}

	/* (a campaign level's, not yet slim: written slim, its other sections,
	music, cinematics and mission dialogue left out, forge_slim_map.c; a
	slim one is copied as it is) */
	{
		uint8_t peek[0x800];

		if (fread(peek, 1, sizeof(peek), in_f) == sizeof(peek) &&
			read_u32(peek + 0x00u) == CACHE_HEADER_SIGNATURE && read_s32(peek + 0x04u) == CACHE_VERSION_XBOX &&
			read_s16(peek + 0x60u) == 0 /* _scenario_type_solo */ && !forge_slim_map_header_is_slim(peek))
		{
			char temp_path[600];
			int slim;

			snprintf(temp_path, sizeof(temp_path), "custom_maps/%s.map.part", output_map_name);
			snprintf(map_path, sizeof(map_path), "custom_maps/%s.map", output_map_name);
			slim = forge_build_xbox_slim_map(in_f, (uint32_t)raw_sz, temp_path, output_map_name, base_stem, xbox_path,
				edits);
			if (slim)
			{
				extern void cache_files_forget_cached_maps(void);

				fclose(in_f);
				if (!forge_custom_map_replace(temp_path, map_path))
				{
					error(_error_silent, "forge: save: %s can't be put in %s's place", temp_path, map_path);
					return 0;
				}
				/* (a copy the cache files hold of a map of its name is the
				old layout's: copied again from the new file) */
				cache_files_forget_cached_maps();
				return 1;
			}
			error(_error_silent, "forge: save: %s is saved whole (it can't be made slim)", output_map_name);
		}
		fseek(in_f, 0, SEEK_SET);
	}

	buf_init(&out, (uint32_t)raw_sz + 65536u);
	if (!out.data || fread(out.data, 1, (size_t)raw_sz, in_f) != (size_t)raw_sz)
	{
		error(_error_silent, "forge: save: %s's %ld bytes can't be read into memory", xbox_path, raw_sz);
		fclose(in_f);
		buf_free(&out);
		return 0;
	}
	fclose(in_f);
	out.size = (uint32_t)raw_sz;

	/* (a multiplayer map's, or a campaign level's played in Forge:
	forge_campaign_level_strip makes it a multiplayer map's as it loads. Its
	header keeps its type, so it is read into a campaign map's cache file,
	which a campaign level's size needs) */
	if (read_u32(out.data + 0x00u) != CACHE_HEADER_SIGNATURE ||
		read_s32(out.data + 0x04u) != CACHE_VERSION_XBOX ||
		(read_s16(out.data + 0x60u) != 1 /* _scenario_type_multiplayer */ &&
			read_s16(out.data + 0x60u) != 0 /* _scenario_type_solo */))
	{
		error(_error_silent, "forge: save: %s is no Xbox map Forge can save on (version %ld, type %d)", xbox_path,
			(long)read_s32(out.data + 0x04u), (int)read_s16(out.data + 0x60u));
		buf_free(&out);
		return 0;
	}

	if (!append_forge_map_metadata_and_preview_trailer(
			&out,
			output_map_name,
			base_stem,
			xbox_path,
			edits,
			NULL,
			NULL,
			0,
			0u))
	{
		error(_error_silent, "forge: save: the Forge state of %s can't be written", output_map_name);
		buf_free(&out);
		return 0;
	}

	snprintf(map_path, sizeof(map_path), "custom_maps/%s.map", output_map_name);
	snprintf(temp_flg1_path, sizeof(temp_flg1_path), "custom_maps/%s.map.part", output_map_name);
	out_f = fopen(temp_flg1_path, "wb");
	if (!out_f)
	{
		error(_error_silent, "forge: save: %s can't be made", temp_flg1_path);
		buf_free(&out);
		return 0;
	}
	if (fwrite(out.data, 1, out.size, out_f) != out.size || fflush(out_f) != 0)
	{
		error(_error_silent, "forge: save: %s can't be written whole (%lu bytes)", temp_flg1_path, (unsigned long)out.size);
		fclose(out_f);
		remove(temp_flg1_path);
		buf_free(&out);
		return 0;
	}
	if (fclose(out_f) != 0)
	{
		remove(temp_flg1_path);
		buf_free(&out);
		return 0;
	}
	buf_free(&out);
	if (!forge_custom_map_replace(temp_flg1_path, map_path))
	{
		remove(temp_flg1_path);
		error(_error_silent, "forge: save: %s can't be put in %s's place", temp_flg1_path, map_path);
		return 0;
	}
	return 1;
}

static void cb_neutralize_baked_object_placement(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t group_tag,
	float x,
	float y,
	float z)
{
	uint32_t place_field_off = 0, place_elem_sz = 0;
	int is_netgame_eq = 0;
	int32_t cnt, k, best_k = -1;
	uint32_t addr, arr_foff;
	float best_d2 = 0.05f;

	if (!out || !out->data)
		return;

	if (group_tag == 0x77656170u || group_tag == 0x65716970u)
	{
		is_netgame_eq = 1;
		place_field_off = (uint32_t)offsetof(struct scenario, netgame_equipment);
		place_elem_sz = 144u;
	}
	else if (group_tag == 0x76656869u)
	{
		place_field_off = (uint32_t)offsetof(struct scenario, vehicles);
		place_elem_sz = 120u;
	}
	else if (group_tag == 0x62697064u)
	{
		place_field_off = (uint32_t)offsetof(struct scenario, bipeds);
		place_elem_sz = 120u;
	}
	else
	{
		place_field_off = (uint32_t)offsetof(struct scenario, scenery);
		place_elem_sz = 72u;
	}

	if (scnr_foff + place_field_off + 12u > out->size)
		return;
	cnt = read_s32(out->data + scnr_foff + place_field_off + 0u);
	addr = read_u32(out->data + scnr_foff + place_field_off + 4u);
	if (cnt <= 0 || addr < CE_TAG_BASE_ADDR)
		return;
	arr_foff = tag_data_offset + (addr - CE_TAG_BASE_ADDR);
	if (arr_foff + (uint32_t)cnt * place_elem_sz > out->size)
		return;

	for (k = 0; k < cnt; k++)
	{
		uint32_t eo = arr_foff + (uint32_t)k * place_elem_sz;
		uint32_t pos_off = is_netgame_eq ? 0x40u : 0x08u;
		float ex, ey, ez, dx, dy, dz, d2;
		if (is_netgame_eq)
		{
			if (read_s32(out->data + eo + 0x5Cu) == -1)
				continue;
		}
		else
		{
			if (read_s16(out->data + eo + 0x00u) < 0)
				continue;
		}
		ex = read_f32(out->data + eo + pos_off + 0u);
		ey = read_f32(out->data + eo + pos_off + 4u);
		ez = read_f32(out->data + eo + pos_off + 8u);
		dx = ex - x;
		dy = ey - y;
		dz = ez - z;
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 <= best_d2)
		{
			best_d2 = d2;
			best_k = k;
		}
	}

	if (best_k >= 0)
	{
		uint32_t eo = arr_foff + (uint32_t)best_k * place_elem_sz;
		if (is_netgame_eq)
		{
			memset(out->data + eo + 0x50u, 0, 16u);
			write_s32(out->data + eo + 0x5Cu, -1);
			write_f32(out->data + eo + 0x40u, -99999.0f);
			write_f32(out->data + eo + 0x44u, -99999.0f);
			write_f32(out->data + eo + 0x48u, -99999.0f);
		}
		else
		{
			write_s16(out->data + eo + 0x00u, -1);
			write_s16(out->data + eo + 0x02u, -1);
			write_f32(out->data + eo + 0x08u, -99999.0f);
			write_f32(out->data + eo + 0x0Cu, -99999.0f);
			write_f32(out->data + eo + 0x10u, -99999.0f);
		}
	}
}

static void cb_undo_previous_flg1_edits(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	char const *prev_state_text)
{
	char const *cur = prev_state_text;
	char line[512];

	if (!out || !out->data || !prev_state_text)
		return;

	while (*cur)
	{
		size_t len = 0;
		while (cur[len] && cur[len] != '\n' && cur[len] != '\r')
			len++;
		if (len > 0 && len < sizeof(line))
		{
			memcpy(line, cur, len);
			line[len] = '\0';
			if (strncmp(line, "DEFAULT_EDIT|", 13) == 0)
			{
				unsigned int grp = 0;
				int del_flag = 0;
				float ox = 0.0f, oy = 0.0f, oz = 0.0f;
				float nx = 0.0f, ny = 0.0f, nz = 0.0f;
				float nyaw = 0.0f, npitch = 0.0f, nroll = 0.0f;
				if (sscanf(line + 13, "%u|%d|%f|%f|%f|%f|%f|%f|%f|%f|%f",
						&grp, &del_flag, &ox, &oy, &oz, &nx, &ny, &nz, &nyaw, &npitch, &nroll) >= 8 &&
					!del_flag)
				{
					struct forge_default_object_edit rev;
					memset(&rev, 0, sizeof(rev));
					rev.active = 1;
					rev.group_tag = (uint32_t)grp;
					rev.orig_x = nx;
					rev.orig_y = ny;
					rev.orig_z = nz;
					rev.new_x = ox;
					rev.new_y = oy;
					rev.new_z = oz;
					rev.new_yaw = nyaw;
					rev.new_pitch = npitch;
					rev.new_roll = nroll;
					rev.deleted = 0;
					inplace_apply_default_object_edit(out, tag_data_offset, scnr_foff, &rev);
				}
			}
			else if (strncmp(line, "OBJECT|", 7) == 0)
			{
				char const *p1 = strchr(line + 7, '|');
				char const *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
				if (p1 && p2)
				{
					unsigned int grp = 0;
					int baked_flag = 0;
					float ox = 0.0f, oy = 0.0f, oz = 0.0f;
					sscanf(line + 7, "%u", &grp);
					if (sscanf(p2 + 1, "%d|%f|%f|%f", &baked_flag, &ox, &oy, &oz) == 4 && baked_flag == 1)
					{
						cb_neutralize_baked_object_placement(out, tag_data_offset, scnr_foff, (uint32_t)grp, ox, oy, oz);
					}
				}
			}
		}
		cur += len;
		while (*cur == '\r' || *cur == '\n')
			cur++;
	}
}

static short cb_map_forge_team_to_engine(int16_t forge_team)
{
	switch (forge_team)
	{
	case 0:  return 1; /* _game_team_player / human */
	case 1:  return 1; /* player */
	case 2:  return 2; /* human */
	case 3:  return 3; /* covenant */
	case 4:  return 4; /* flood */
	case 5:  return 5; /* sentinel */
	default: return 3; /* covenant */
	}
}

static void openforge_cb_bake_forge_ai_spawns(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	struct forge_scenario_edit_state const *edits)
{
	int32_t i;
	uint32_t tag_data_offset;
	uint32_t scnr_foff;

	if (!out || !out->data || !io_tag_data_offset || !edits || edits->ai_spawn_count <= 0)
		return;
	tag_data_offset = *io_tag_data_offset;

	for (i = 0; i < edits->ai_spawn_count; i++)
	{
		struct forge_ai_spawn_entry const *ai = &edits->ai_spawns[i];
		char const *src_map = NULL;
		int32_t actv_idx, a;
		int16_t pal_idx;
		uint32_t enc_foff, sq_foff, stl_foff, fp_foff;
		int k;
		uint16_t sq_flags = 0u;

		if (!ai->active || !ai->actor_variant_path[0])
			continue;

		for (a = 0; a < edits->ai_actor_count; a++)
		{
			if (edits->ai_actors[a].group_tag == 'actv' &&
				edits->ai_actors[a].path[0] &&
				_stricmp(edits->ai_actors[a].path, ai->actor_variant_path) == 0 &&
				edits->ai_actors[a].map[0])
			{
				src_map = edits->ai_actors[a].map;
				break;
			}
		}

		actv_idx = openforge_cb_import_donor_tag_ex(
			out, io_tag_data_offset, scnr_off, 'actv', ai->actor_variant_path, src_map, 0u);
		tag_data_offset = *io_tag_data_offset;
		if (actv_idx < 0)
			continue;

		scnr_foff = tag_data_offset + scnr_off;
		pal_idx = openforge_cb_ensure_palette_ex(
			out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_actor_palette),
			16u,
			actv_idx);
		if (pal_idx < 0)
			continue;

		scnr_foff = tag_data_offset + scnr_off;
		enc_foff = openforge_cb_append_element(
			out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_encounters), 0xB0u);
		if (!enc_foff || !out->data)
			continue;

		snprintf((char *)(out->data + enc_foff), 32, "forge_ai_%02d", (int)i);
		write_u16(out->data + enc_foff + 0x24u, (uint16_t)cb_map_forge_team_to_engine(ai->team));
		write_u16(out->data + enc_foff + 0x2Au, 0u);
		write_u16(out->data + enc_foff + 0x7Eu, 0u);

		sq_foff = buf_alloc(out, 0xE8u, 4u);
		stl_foff = buf_alloc(out, 0x1Cu, 4u);
		fp_foff = buf_alloc(out, 8u * 0x18u, 4u);
		if (!sq_foff || !stl_foff || !fp_foff || !out->data)
			continue;

		/* Note: buf_alloc may realloc out->data, so fetch enc_foff from scenario.ai_encounters tail */
		scnr_foff = tag_data_offset + scnr_off;
		{
			int32_t enc_cnt = read_s32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x00u);
			uint32_t enc_addr = read_u32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x04u);
			if (enc_cnt <= 0 || enc_addr < CE_TAG_BASE_ADDR)
				continue;
			enc_foff = tag_data_offset + (enc_addr - CE_TAG_BASE_ADDR) + (uint32_t)(enc_cnt - 1) * 0xB0u;
		}

		write_u32(out->data + enc_foff + 0x80u + 0u, 1u);
		write_u32(out->data + enc_foff + 0x80u + 4u, CE_TAG_BASE_ADDR + (sq_foff - tag_data_offset));
		write_u32(out->data + enc_foff + 0x98u + 0u, 8u);
		write_u32(out->data + enc_foff + 0x98u + 4u, CE_TAG_BASE_ADDR + (fp_foff - tag_data_offset));

		if (ai->respawn_total > 0 || ai->respawn_alive > 0)
			sq_flags |= (1u << 2); /* _squad_respawn_enabled_bit */
		snprintf((char *)(out->data + sq_foff), 32, "sq_%02d", (int)i);
		write_u16(out->data + sq_foff + 0x20u, (uint16_t)pal_idx);
		write_u16(out->data + sq_foff + 0x22u, 0xFFFFu);
		write_u16(out->data + sq_foff + 0x24u, 7u); /* _ai_initial_state_guarding */
		write_u16(out->data + sq_foff + 0x26u, 7u); /* _ai_return_state_guarding */
		write_u16(out->data + sq_foff + 0x28u, 0u);
		write_u16(out->data + sq_foff + 0x2Au, sq_flags);
		write_u16(out->data + sq_foff + 0x4Eu, 0xFFFFu);
		{
			int16_t ucnt = (ai->unit_count > 0) ? ai->unit_count : 1;
			write_u16(out->data + sq_foff + 0x7Cu, (uint16_t)ucnt);
			write_u16(out->data + sq_foff + 0x7Eu, (uint16_t)ucnt);
		}
		write_u16(out->data + sq_foff + 0x84u, (uint16_t)(ai->respawn_alive > 0 ? ai->respawn_alive : 0));
		write_u16(out->data + sq_foff + 0x86u, (uint16_t)(ai->respawn_alive > 0 ? ai->respawn_alive : 0));
		write_u16(out->data + sq_foff + 0x88u, (uint16_t)ai->respawn_total);
		write_f32(out->data + sq_foff + 0x8Cu, (float)(ai->respawn_delay_seconds > 0 ? ai->respawn_delay_seconds : 5));
		write_f32(out->data + sq_foff + 0x90u, (float)(ai->respawn_delay_seconds > 0 ? ai->respawn_delay_seconds : 5));
		write_u32(out->data + sq_foff + 0xD0u + 0u, 1u);
		write_u32(out->data + sq_foff + 0xD0u + 4u, CE_TAG_BASE_ADDR + (stl_foff - tag_data_offset));

		write_f32(out->data + stl_foff + 0x00u, ai->x);
		write_f32(out->data + stl_foff + 0x04u, ai->y);
		write_f32(out->data + stl_foff + 0x08u, ai->z);
		write_f32(out->data + stl_foff + 0x0Cu, ai->yaw);
		write_u16(out->data + stl_foff + 0x10u, 0u);
		out->data[stl_foff + 0x12u] = 0xFFu;
		write_u16(out->data + stl_foff + 0x14u, 7u);
		write_u16(out->data + stl_foff + 0x16u, 7u);
		write_u16(out->data + stl_foff + 0x18u, (uint16_t)pal_idx);
		write_u16(out->data + stl_foff + 0x1Au, 0xFFFFu);

		for (k = 0; k < 8; k++)
		{
			float ang = (float)k * (6.2831853f / 8.0f);
			uint32_t fo = fp_foff + (uint32_t)k * 0x18u;
			write_f32(out->data + fo + 0x00u, ai->x + cosf(ang) * 4.0f);
			write_f32(out->data + fo + 0x04u, ai->y + sinf(ang) * 4.0f);
			write_f32(out->data + fo + 0x08u, ai->z);
			write_u16(out->data + fo + 0x0Cu, 0u);
			write_u32(out->data + fo + 0x14u, 0xFFFFFFFFu);
		}
	}
}

static int cb_bake_cache_from_buffer_impl(
	uint8_t const *ce_base_data,
	uint32_t ce_base_size,
	char const *base_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	int append_flg1_trailer,
	uint8_t **out_ce_buf,
	uint32_t *out_ce_size)
{
	struct forge_source_map base_map;
	struct forge_byte_buf out;
	struct forge_byte_buf extra_verts;
	struct forge_byte_buf extra_strips;
	struct forge_pending_bake_obj *pending_objs = NULL;
	int pending_count = 0;
	uint8_t const *scnr_inst;
	uint32_t scnr_addr, scnr_off, scnr_foff;
	uint32_t orig_vtx_off, orig_vtx_size, orig_model_size, orig_idx_off, orig_idx_size;
	uint32_t tag_data_offset;
	uint32_t orig_tag_end = 0;
	uint8_t *prev_media_buf = NULL;
	uint32_t prev_media_size = 0;
	char *prev_state_text = NULL;
	struct forge_scenario_edit_state *edits_mut = NULL;
	uint32_t orig_mcc_flags = 0;
	int is_mcc = 0;
	int32_t i, j;

	if (out_ce_buf) *out_ce_buf = NULL;
	if (out_ce_size) *out_ce_size = 0;
	if (!ce_base_data || ce_base_size < 0x800u || !output_map_name || !out_ce_buf || !out_ce_size)
		return 0;

	if (!forge_source_map_open_memory(ce_base_data, ce_base_size, base_map_path, &base_map))
		return 0;
	is_mcc = (base_map.version == MCC_FORGE_CACHE_VERSION);
	if (base_map.version != CACHE_VERSION_CE && !is_mcc)
	{
		forge_source_map_close(&base_map);
		return 0;
	}
	if (is_mcc)
	{
		orig_mcc_flags = read_u32(base_map.data + 0x68u);
		openforge_cb_set_active_target(base_map.tag_base_addr, 0x04000000UL, 1);
	}

	if (edits)
	{
		edits_mut = (struct forge_scenario_edit_state *)malloc(sizeof(*edits_mut));
		if (!edits_mut)
		{
			forge_source_map_close(&base_map);
			return 0;
		}
		memcpy(edits_mut, edits, sizeof(*edits_mut));
		edits = edits_mut;
	}

	scnr_inst = src_tag_instance(&base_map, base_map.scenario_tag_index);
	if (!scnr_inst)
	{
		if (edits_mut) free(edits_mut);
		forge_source_map_close(&base_map);
		return 0;
	}
	scnr_addr = read_u32(scnr_inst + 0x14u);
	if (scnr_addr < CE_TAG_BASE_ADDR)
	{
		if (edits_mut) free(edits_mut);
		forge_source_map_close(&base_map);
		return 0;
	}
	scnr_off = scnr_addr - CE_TAG_BASE_ADDR;
	if (scnr_off + sizeof(struct scenario) > base_map.tag_data_size)
	{
		if (edits_mut) free(edits_mut);
		forge_source_map_close(&base_map);
		return 0;
	}

	orig_vtx_off = read_u32(base_map.data + base_map.tag_data_offset + 0x14u);
	orig_vtx_size = read_u32(base_map.data + base_map.tag_data_offset + 0x1Cu);
	orig_model_size = read_u32(base_map.data + base_map.tag_data_offset + 0x20u);
	orig_idx_off = orig_vtx_off + orig_vtx_size;
	orig_idx_size = (orig_model_size >= orig_vtx_size) ? (orig_model_size - orig_vtx_size) : 0u;
	orig_tag_end = base_map.tag_data_offset + base_map.tag_data_size;

	/* If base_map is already an FLG1 v609 map, strip its previous trailer and preserve any deferred raw media */
	if (read_u32(base_map.data + 0x1FCu) == 0x464C4731u)
	{
		uint32_t prev_st_foff = read_u32(base_map.data + 0x1E4u);
		uint32_t prev_st_size = read_u32(base_map.data + 0x1E8u);
		if (prev_st_foff >= orig_tag_end && prev_st_foff <= base_map.file_size)
		{
			if (prev_st_size > 0 && prev_st_size < FORGE_STATE_TEXT_MAX &&
				(uint64_t)prev_st_foff + prev_st_size <= base_map.file_size)
			{
				prev_state_text = (char *)malloc(prev_st_size + 1u);
				if (prev_state_text)
				{
					char const *bm;
					memcpy(prev_state_text, base_map.data + prev_st_foff, prev_st_size);
					prev_state_text[prev_st_size] = '\0';
					bm = strstr(prev_state_text, "Base Map: ");
					if (bm)
					{
						size_t bi = 0;
						bm += 10;
						while (bm[bi] && bm[bi] != '\r' && bm[bi] != '\n' && bi + 1 < sizeof(base_map.map_name))
						{
							base_map.map_name[bi] = bm[bi];
							bi++;
						}
						base_map.map_name[bi] = '\0';
					}
				}
			}
			if (prev_st_foff > orig_tag_end)
			{
				prev_media_size = prev_st_foff - orig_tag_end;
				prev_media_buf = (uint8_t *)malloc(prev_media_size);
				if (!prev_media_buf)
				{
					free(prev_state_text);
					if (edits_mut) free(edits_mut);
					forge_source_map_close(&base_map);
					return 0;
				}
				memcpy(prev_media_buf, base_map.data + orig_tag_end, prev_media_size);
			}
			base_map.file_size = orig_tag_end;
		}
	}

	buf_init(&extra_verts, 65536u);
	buf_init(&extra_strips, 32768u);
	cb_reset_deferred_media();

	/* Pre-scan non-native placed objects and AI spawns, collecting .ocetags or Xbox/MCC model vertices & triangle strips */
	if (edits && (edits->placed_object_count > 0 || edits->ai_spawn_count > 0) &&
		orig_vtx_off >= 0x800u && orig_idx_off <= base_map.tag_data_offset)
	{
		pending_objs = (struct forge_pending_bake_obj *)calloc(128, sizeof(struct forge_pending_bake_obj));
		if (pending_objs)
		{
			for (i = 0; i < edits->placed_object_count && pending_count < 128; i++)
			{
				struct forge_placed_object_entry const *po = &edits->placed_objects[i];
				uint32_t g = po->group_tag;
				int already = 0;

				if (!po->tag_path[0] || po->x < -90000.0f)
					continue;
				if (g == 'mach' || g == 'lifi' || g == 'ctrl')
					;
				else if (g == 'scen' || po->category == _forge_object_scenery) g = 'scen';
				else if (g == 'bipd' || po->category == _forge_object_biped) g = 'bipd';
				else if (g == 'vehi' || po->category == _forge_object_vehicle) g = 'vehi';
				else if (g == 'weap' || po->category == _forge_object_weapon) g = 'weap';
				else if (g == 'eqip' || po->category == _forge_object_equipment) g = 'eqip';
				else continue;
				/* (an effect spot, a decal, is no object to bake: the level makes it from its OBJECT line) */
				if (po->group_tag == 'effe' || po->group_tag == 'deca')
					continue;

				for (j = 0; j < pending_count; j++)
				{
					if (pending_objs[j].group_tag == g && _stricmp(pending_objs[j].tag_path, po->tag_path) == 0)
					{
						already = 1;
						break;
					}
				}
				if (already)
					continue;

				/* 1. Try baking from a Custom Edition .ocetags package first (so .ocetags overrides any prior donor tag) */
				{
					char *oce_json = NULL;
					size_t oce_json_len = 0;
					if (cb_load_matching_ocetags_json(g, po->tag_path, &oce_json, &oce_json_len) && oce_json)
					{
						struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
						size_t t_pos = 0, t_end = 0;
						memset(pobj, 0, sizeof(*pobj));
						pobj->group_tag = g;
						snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", po->tag_path);
						pobj->ocetags_json = oce_json;
						pobj->ocetags_json_len = oce_json_len;
						pobj->vault_profile_idx = -1;
						pobj->vault_tag_idx = -1;
						pobj->baked_tag_idx = -1;

						if (cb_ocetags_find_key_range(oce_json, 0, oce_json_len, "tags", &t_pos) &&
							cb_ocetags_skip_value(oce_json, t_pos, oce_json_len, &t_end))
						{
							size_t p = t_pos + 1;
							uint32_t t_idx = 0;
							while (p < t_end)
							{
								size_t obj_start, obj_end;
								char gstr[64];
								while (p < t_end && oce_json[p] != '{' && oce_json[p] != ']') p++;
								if (p >= t_end || oce_json[p] != '{') break;
								obj_start = p;
								if (!cb_ocetags_skip_value(oce_json, obj_start, t_end, &obj_end)) break;
								gstr[0] = 0;
								cb_ocetags_get_str(oce_json, obj_start, obj_end, "group", gstr, sizeof(gstr));
								if (cb_ocetags_group_str_to_fourcc(gstr) == 'mod2')
								{
									size_t gp_arr = 0, gp_end = 0;
									if (cb_ocetags_find_key_range(oce_json, obj_start, obj_end, "gbxmodelGeometryParts", &gp_arr) &&
										cb_ocetags_skip_value(oce_json, gp_arr, obj_end, &gp_end))
									{
										size_t gp = gp_arr + 1;
										while (gp < gp_end)
										{
											size_t gp_start, gp_end_obj;
											uint32_t j_geom = 0, j_part = 0;
											uint8_t *v_raw = NULL, *i_raw = NULL;
											size_t v_bytes = 0, i_bytes = 0;
											while (gp < gp_end && oce_json[gp] != '{' && oce_json[gp] != ']') gp++;
											if (gp >= gp_end || oce_json[gp] != '{') break;
											gp_start = gp;
											if (!cb_ocetags_skip_value(oce_json, gp_start, gp_end, &gp_end_obj)) break;
											cb_ocetags_get_u32(oce_json, gp_start, gp_end_obj, "geometryIndex", &j_geom);
											cb_ocetags_get_u32(oce_json, gp_start, gp_end_obj, "partIndex", &j_part);
											v_raw = cb_ocetags_decode_base64_key(oce_json, gp_start, gp_end_obj, "vertexData", &v_bytes);
											if (!v_raw)
												v_raw = cb_ocetags_decode_base64_key(oce_json, gp_start, gp_end_obj, "vertices", &v_bytes);
											i_raw = cb_ocetags_decode_base64_key(oce_json, gp_start, gp_end_obj, "triangleData", &i_bytes);
											if (!i_raw)
												i_raw = cb_ocetags_decode_base64_key(oce_json, gp_start, gp_end_obj, "triangles", &i_bytes);
											if (v_raw && i_raw && v_bytes >= 3u * 68u && i_bytes >= 6u)
											{
												uint32_t vc = (uint32_t)(v_bytes / 68u);
												uint32_t ic = (uint32_t)(i_bytes / 2u);
												uint32_t v_rel = 0u, i_rel = 0u;
												int alloc_ok = buf_alloc_checked(&extra_verts, vc * 68u, 4, &v_rel) &&
													buf_alloc_checked(&extra_strips, (ic + 2u) * 2u, 4, &i_rel);
												struct forge_pending_ocetags_gpart *ogp =
													(alloc_ok && extra_verts.data && extra_strips.data) ? cb_pobj_push_gpart(pobj) : NULL;
												if (ogp)
												{
													uint32_t k;
													memcpy(extra_verts.data + v_rel, v_raw, vc * 68u);
													for (k = 0; k < vc; k++)
														cb_sanitize_vertex_68(extra_verts.data + v_rel + k * 68u);
													memcpy(extra_strips.data + i_rel, i_raw, ic * 2u);
													while (ic > 3u && read_u16(extra_strips.data + i_rel + (ic - 1u) * 2u) >= vc)
														ic--;
													for (k = 0; k < ic; k++)
													{
														uint16_t idx_val = read_u16(extra_strips.data + i_rel + k * 2u);
														if (idx_val >= vc)
														{
															uint16_t safe_val = (k > 0) ? read_u16(extra_strips.data + i_rel + (k - 1u) * 2u) : 0u;
															if (safe_val >= vc) safe_val = 0u;
															write_u16(extra_strips.data + i_rel + k * 2u, safe_val);
														}
													}
													write_u16(extra_strips.data + i_rel + ic * 2u, 0xFFFFu);
													write_u16(extra_strips.data + i_rel + (ic + 1u) * 2u, 0xFFFFu);
													ogp->tag_idx = t_idx;
													ogp->geom_idx = j_geom;
													ogp->part_idx = j_part;
													ogp->vtx_count = vc;
													ogp->idx_count = ic;
													ogp->extra_vtx_rel_off = v_rel;
													ogp->extra_idx_rel_off = i_rel;
												}
											}
											free(v_raw);
											free(i_raw);
											gp = gp_end_obj;
										}
									}
								}
								t_idx++;
								p = obj_end;
							}
						}
						pending_count++;
						continue;
					}
				}

				if (src_map_find_tag_or_variant(&base_map, g, po->tag_path) >= 0)
					continue;

				/* 2. Try baking from a OpenForge Tag Vault bundle (.fbrtag / OpenForge_vault.bin) */
				{
					long fb_prof = -1, fb_tag = -1;
					if (cb_find_OpenForge_vault_bundle_for_tag(g, po->tag_path, &fb_prof, &fb_tag) &&
						fb_prof >= 0 && fb_tag >= 0)
					{
						struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
						memset(pobj, 0, sizeof(*pobj));
						pobj->group_tag = g;
						snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", po->tag_path);
						pobj->vault_profile_idx = fb_prof;
						pobj->vault_tag_idx = fb_tag;
						pobj->baked_tag_idx = -1;
						cb_prescan_OpenForge_vault_models(fb_prof, fb_tag, pobj, &extra_verts, &extra_strips);
						pending_count++;
						continue;
					}
				}

				/* 3. Otherwise locate the tag in an Xbox donor map (campaign, MP map, or .fxtg bundle)
				 * and pre-scan its 'mode' geometry so the full Xbox tag closure is baked into the saved .map! */
				{
					char xbox_path[512];
					if (cb_find_xbox_donor_map_for_tag(g, po->tag_path, xbox_path, sizeof(xbox_path)))
					{
						if (cb_peek_map_version(xbox_path) == 13u)
						{
							struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
							memset(pobj, 0, sizeof(*pobj));
							pobj->group_tag = g;
							snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", po->tag_path);
							snprintf(pobj->xbox_map_path, sizeof(pobj->xbox_map_path), "%s", xbox_path);
							pobj->vault_profile_idx = -1;
							pobj->vault_tag_idx = -1;
							pobj->baked_tag_idx = -1;
							if (cb_prescan_mcc_models(xbox_path, g, po->tag_path, pobj, &extra_verts, &extra_strips))
								pending_count++;
						}
						else
						{
							struct forge_source_map xmap;
							if (forge_source_map_open(xbox_path, &xmap))
							{
								int32_t root_idx = src_map_find_tag_or_variant(&xmap, g, po->tag_path);
								if (root_idx >= 0)
								{
									struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
									memset(pobj, 0, sizeof(*pobj));
									pobj->group_tag = g;
									snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", po->tag_path);
									snprintf(pobj->xbox_map_path, sizeof(pobj->xbox_map_path), "%s", xbox_path);
									pobj->vault_profile_idx = -1;
									pobj->vault_tag_idx = -1;
									pobj->baked_tag_idx = -1;
									cb_prescan_xbox_models(&xmap, root_idx, pobj, &extra_verts, &extra_strips);
									pending_count++;
								}
								forge_source_map_close(&xmap);
							}
						}
					}
				}
			}

			for (i = 0; i < edits->ai_spawn_count && pending_count < 128; i++)
			{
				struct forge_ai_spawn_entry const *ai = &edits->ai_spawns[i];
				char xbox_path[512];
				int already = 0;
				int32_t a;

				if (!ai->active || !ai->actor_variant_path[0])
					continue;
				if (src_map_find_tag_or_variant(&base_map, 'actv', ai->actor_variant_path) >= 0)
					continue;
				for (j = 0; j < pending_count; j++)
				{
					if (pending_objs[j].group_tag == 'actv' &&
						_stricmp(pending_objs[j].tag_path, ai->actor_variant_path) == 0)
					{
						already = 1;
						break;
					}
				}
				if (already)
					continue;

				xbox_path[0] = '\0';
				for (a = 0; a < edits->ai_actor_count; a++)
				{
					if (edits->ai_actors[a].group_tag == 'actv' &&
						edits->ai_actors[a].path[0] &&
						_stricmp(edits->ai_actors[a].path, ai->actor_variant_path) == 0 &&
						edits->ai_actors[a].map[0])
					{
						snprintf(xbox_path, sizeof(xbox_path), "%s", edits->ai_actors[a].map);
						break;
					}
				}
				if (!xbox_path[0] &&
					!cb_find_xbox_donor_map_for_tag('actv', ai->actor_variant_path, xbox_path, sizeof(xbox_path)))
					continue;

				if (cb_peek_map_version(xbox_path) == 13u)
				{
					struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
					memset(pobj, 0, sizeof(*pobj));
					pobj->group_tag = 'actv';
					snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", ai->actor_variant_path);
					snprintf(pobj->xbox_map_path, sizeof(pobj->xbox_map_path), "%s", xbox_path);
					pobj->vault_profile_idx = -1;
					pobj->vault_tag_idx = -1;
					pobj->baked_tag_idx = -1;
					if (cb_prescan_mcc_models(xbox_path, 'actv', ai->actor_variant_path, pobj, &extra_verts, &extra_strips))
						pending_count++;
				}
				else
				{
					struct forge_source_map xmap;
					if (forge_source_map_open(xbox_path, &xmap))
					{
						int32_t root_idx = src_map_find_tag_or_variant(&xmap, 'actv', ai->actor_variant_path);
						if (root_idx >= 0)
						{
							struct forge_pending_bake_obj *pobj = &pending_objs[pending_count];
							memset(pobj, 0, sizeof(*pobj));
							pobj->group_tag = 'actv';
							snprintf(pobj->tag_path, sizeof(pobj->tag_path), "%s", ai->actor_variant_path);
							snprintf(pobj->xbox_map_path, sizeof(pobj->xbox_map_path), "%s", xbox_path);
							pobj->vault_profile_idx = -1;
							pobj->vault_tag_idx = -1;
							pobj->baked_tag_idx = -1;
							cb_prescan_xbox_models(&xmap, root_idx, pobj, &extra_verts, &extra_strips);
							pending_count++;
						}
						forge_source_map_close(&xmap);
					}
				}
			}
		}
	}

	buf_alloc(&extra_verts, 0, 4);
	buf_alloc(&extra_strips, 0, 4);

	/* Assemble out buffer with extra model vertices and triangle strips spliced before tag_data */
	buf_init(&out, base_map.file_size + extra_verts.size + extra_strips.size + 524288u);
	if (!out.data)
	{
		if (edits_mut) free(edits_mut);
		buf_free(&extra_verts);
		buf_free(&extra_strips);
		for (j = 0; j < pending_count; j++)
			cb_pobj_free(&pending_objs[j]);
		free(pending_objs);
		free(prev_media_buf);
		free(prev_state_text);
		forge_source_map_close(&base_map);
		return 0;
	}

	if (pending_count > 0 && (extra_verts.size > 0 || extra_strips.size > 0) &&
		orig_vtx_off >= 0x800u && orig_vtx_off <= base_map.tag_data_offset &&
		(uint64_t)orig_idx_off + orig_idx_size <= base_map.tag_data_offset &&
		(uint64_t)orig_idx_off + orig_idx_size <= base_map.file_size)
	{
		uint32_t pos = 0;
		uint32_t orig_model_end = orig_idx_off + orig_idx_size;
		memcpy(out.data + pos, base_map.data, orig_idx_off);
		pos += orig_idx_off;
		if (extra_verts.size > 0)
		{
			memcpy(out.data + pos, extra_verts.data, extra_verts.size);
			pos += extra_verts.size;
		}
		if (orig_idx_size > 0)
		{
			memcpy(out.data + pos, base_map.data + orig_idx_off, orig_idx_size);
			pos += orig_idx_size;
		}
		if (extra_strips.size > 0)
		{
			memcpy(out.data + pos, extra_strips.data, extra_strips.size);
			pos += extra_strips.size;
		}
		if (base_map.tag_data_offset > orig_model_end)
		{
			uint32_t pad_bytes = base_map.tag_data_offset - orig_model_end;
			memcpy(out.data + pos, base_map.data + orig_model_end, pad_bytes);
			pos += pad_bytes;
		}
		tag_data_offset = pos;
		write_u32(out.data + 0x10u, tag_data_offset);
		memcpy(out.data + pos, base_map.data + base_map.tag_data_offset, base_map.file_size - base_map.tag_data_offset);
		pos += (base_map.file_size - base_map.tag_data_offset);
		out.size = pos;

		write_u32(out.data + tag_data_offset + 0x1Cu, orig_vtx_size + extra_verts.size);
		write_u32(out.data + tag_data_offset + 0x20u, orig_model_size + extra_verts.size + extra_strips.size);
		if (is_mcc && extra_verts.size > 0)
			cb_mcc_shift_bsp_offsets_after_splice(&out, tag_data_offset, orig_idx_off, extra_verts.size, -1);
		if (is_mcc && extra_strips.size > 0)
			cb_mcc_shift_bsp_offsets_after_splice(&out, tag_data_offset, orig_idx_off + extra_verts.size + orig_idx_size, extra_strips.size, -1);
	}
	else
	{
		memcpy(out.data, base_map.data, base_map.file_size);
		out.size = base_map.file_size;
		tag_data_offset = base_map.tag_data_offset;
	}

	buf_free(&extra_verts);
	buf_free(&extra_strips);
	scnr_foff = tag_data_offset + scnr_off;

	if (prev_media_buf && prev_media_size > 0)
	{
		uint32_t prev_media_rel = 0u;
		if (buf_alloc_checked(&s_cb_raw_media, prev_media_size, 32, &prev_media_rel) && s_cb_raw_media.data)
		{
			memcpy(s_cb_raw_media.data + prev_media_rel, prev_media_buf, prev_media_size);
			for (i = 0; i < base_map.tag_count; i++)
			{
				uint32_t io = tag_data_offset + 0x28u + (uint32_t)i * 32u;
				uint32_t gtag, taddr, t_foff;
				if (io + 32u > out.size || read_u32(out.data + io + 0x18u) != 0)
					continue;
				gtag = read_u32(out.data + io + 0x00u);
				taddr = read_u32(out.data + io + 0x14u);
				if (taddr < CE_TAG_BASE_ADDR)
					continue;
				t_foff = tag_data_offset + (taddr - CE_TAG_BASE_ADDR);
				if (gtag == 0x6269746Du && t_foff + 0x6Cu <= out.size)
				{
					int32_t bd_cnt = read_s32(out.data + t_foff + 0x60u);
					uint32_t bd_addr = read_u32(out.data + t_foff + 0x64u);
					if (bd_cnt > 0 && bd_addr >= CE_TAG_BASE_ADDR)
					{
						uint32_t bd_arr = tag_data_offset + (bd_addr - CE_TAG_BASE_ADDR);
						int32_t bi;
						for (bi = 0; bi < bd_cnt && bd_arr + (uint32_t)(bi + 1) * 48u <= out.size; bi++)
						{
							uint32_t bd_foff = bd_arr + (uint32_t)bi * 48u;
							uint16_t bflags = read_u16(out.data + bd_foff + 0x0Eu);
							uint32_t px_off = read_u32(out.data + bd_foff + 0x18u);
							if (!(bflags & (1u << 8)) && px_off >= orig_tag_end && px_off < orig_tag_end + prev_media_size &&
								s_cb_media_patch_count < CB_MAX_MEDIA_PATCHES)
							{
								s_cb_media_patches[s_cb_media_patch_count].field_foff = bd_foff + 0x18u;
								s_cb_media_patches[s_cb_media_patch_count].media_rel_off = prev_media_rel + (px_off - orig_tag_end);
								s_cb_media_patch_count++;
							}
						}
					}
				}
				else if (gtag == 0x736E6421u && t_foff + 0xA4u <= out.size)
				{
					int32_t pr_cnt = read_s32(out.data + t_foff + 0x98u);
					uint32_t pr_addr = read_u32(out.data + t_foff + 0x9Cu);
					if (pr_cnt > 0 && pr_addr >= CE_TAG_BASE_ADDR)
					{
						uint32_t pr_arr = tag_data_offset + (pr_addr - CE_TAG_BASE_ADDR);
						int32_t pri;
						for (pri = 0; pri < pr_cnt && pr_arr + (uint32_t)(pri + 1) * 72u <= out.size; pri++)
						{
							uint32_t pr_foff = pr_arr + (uint32_t)pri * 72u;
							int32_t pm_cnt = read_s32(out.data + pr_foff + 0x3Cu);
							uint32_t pm_addr = read_u32(out.data + pr_foff + 0x40u);
							if (pm_cnt > 0 && pm_addr >= CE_TAG_BASE_ADDR)
							{
								uint32_t pm_arr = tag_data_offset + (pm_addr - CE_TAG_BASE_ADDR);
								int32_t pmi;
								for (pmi = 0; pmi < pm_cnt && pm_arr + (uint32_t)(pmi + 1) * 124u <= out.size; pmi++)
								{
									uint32_t pm_foff = pm_arr + (uint32_t)pmi * 124u;
									uint32_t ext_fl = read_u32(out.data + pm_foff + 0x44u);
									uint32_t smp_off = read_u32(out.data + pm_foff + 0x48u);
									if (!(ext_fl & 1u) && smp_off >= orig_tag_end && smp_off < orig_tag_end + prev_media_size &&
										s_cb_media_patch_count < CB_MAX_MEDIA_PATCHES)
									{
										s_cb_media_patches[s_cb_media_patch_count].field_foff = pm_foff + 0x48u;
										s_cb_media_patches[s_cb_media_patch_count].media_rel_off = prev_media_rel + (smp_off - orig_tag_end);
										s_cb_media_patch_count++;
									}
								}
							}
						}
					}
				}
			}
		}
	}
	if (prev_media_buf)
	{
		free(prev_media_buf);
		prev_media_buf = NULL;
	}
	if (prev_state_text)
	{
		cb_undo_previous_flg1_edits(&out, tag_data_offset, scnr_foff, prev_state_text);
		free(prev_state_text);
		prev_state_text = NULL;
	}

	/* Relocate existing tag_instance name strings unconditionally so subsequent tag additions
	 * (variants, donors, scripts, mission audio, Tag GC) can grow the tag table without collision. */
	openforge_cb_ensure_tag_names_relocated(&out, tag_data_offset);
	if (pending_count > 0 || (edits && edits->placed_object_count > 0))
	{
		for (j = 0; j < pending_count; j++)
		{
			pending_objs[j].baked_tag_idx = out_map_bake_non_native_object(
				&out, tag_data_offset, scnr_off,
				orig_vtx_size, orig_idx_size, &pending_objs[j]);
			free(pending_objs[j].ocetags_json);
			pending_objs[j].ocetags_json = NULL;
		}
		if (edits && edits->placed_object_count > 0)
		{
			for (i = 0; i < edits->placed_object_count; i++)
			{
				struct forge_placed_object_entry const *po = &edits->placed_objects[i];
				if (!po->active || !po->tag_path[0])
					continue;
				if (out_map_find_tag(&out, tag_data_offset, po->group_tag, po->tag_path) < 0 &&
					openforge_blam_find(po->group_tag, po->tag_path))
				{
					openforge_blam_bake_into_ce(&out, &tag_data_offset, scnr_off, po->group_tag, po->tag_path);
				}
			}
			scnr_foff = tag_data_offset + scnr_off;
		}
	}

	if (edits_mut)
	{
		int32_t variants_baked = 0;
		openforge_baker_apply_variants_to_ce(
			&out.data, &out.size, tag_data_offset, scnr_off, edits_mut, &variants_baked);
		out.capacity = out.size;
	}

	if (edits)
	{
		/* 1. Apply edits/deletions to default scenario objects */
		for (i = 0; i < edits->default_edit_count; i++)
		{
			inplace_apply_default_object_edit(&out, tag_data_offset, scnr_foff, &edits->default_edits[i]);
		}

		/* 2. Apply player spawn and netgame flag additions/replacements */
		if (edits->replace_player_spawns)
		{
			uint32_t pl_field = (uint32_t)offsetof(struct scenario, players);
			if (edits->player_spawn_count > 0)
			{
				uint32_t arr_foff = buf_alloc(&out, (uint32_t)edits->player_spawn_count * 52u, 4);
				if (arr_foff > 0 && out.data)
				{
					write_s32(out.data + scnr_foff + pl_field + 0u, edits->player_spawn_count);
					write_u32(out.data + scnr_foff + pl_field + 4u, CE_TAG_BASE_ADDR + (arr_foff - tag_data_offset));
					write_u32(out.data + scnr_foff + pl_field + 8u, 0);
					for (i = 0; i < edits->player_spawn_count; i++)
					{
						struct forge_player_spawn_entry const *sp = &edits->player_spawns[i];
						uint32_t eo = arr_foff + (uint32_t)i * 52u;
						write_f32(out.data + eo + 0x00u, sp->x);
						write_f32(out.data + eo + 0x04u, sp->y);
						write_f32(out.data + eo + 0x08u, sp->z);
						write_f32(out.data + eo + 0x0Cu, sp->yaw);
						write_s16(out.data + eo + 0x10u, sp->team_index);
						write_s16(out.data + eo + 0x12u, sp->bsp_index);
						write_s16(out.data + eo + 0x14u, sp->type0);
						write_s16(out.data + eo + 0x16u, sp->type1);
						write_s16(out.data + eo + 0x18u, sp->type2);
						write_s16(out.data + eo + 0x1Au, sp->type3);
					}
				}
			}
			else
			{
				write_s32(out.data + scnr_foff + pl_field + 0u, 0);
			}
		}
		else
		{
			for (i = 0; i < edits->player_spawn_count; i++)
			{
				struct forge_player_spawn_entry const *sp = &edits->player_spawns[i];
				uint32_t eo = inplace_append_scenario_element(
					&out, tag_data_offset, scnr_foff, (uint32_t)offsetof(struct scenario, players), 52u);
				if (eo > 0 && out.data)
				{
					write_f32(out.data + eo + 0x00u, sp->x);
					write_f32(out.data + eo + 0x04u, sp->y);
					write_f32(out.data + eo + 0x08u, sp->z);
					write_f32(out.data + eo + 0x0Cu, sp->yaw);
					write_s16(out.data + eo + 0x10u, sp->team_index);
					write_s16(out.data + eo + 0x12u, sp->bsp_index);
					write_s16(out.data + eo + 0x14u, sp->type0 ? sp->type0 : 12);
					write_s16(out.data + eo + 0x16u, sp->type1);
					write_s16(out.data + eo + 0x18u, sp->type2);
					write_s16(out.data + eo + 0x1Au, sp->type3);
				}
			}
		}

		if (edits->replace_netgame_flags)
		{
			uint32_t nf_field = (uint32_t)offsetof(struct scenario, netgame_flags);
			if (edits->netgame_flag_count > 0)
			{
				uint32_t arr_foff = buf_alloc(&out, (uint32_t)edits->netgame_flag_count * 148u, 4);
				if (arr_foff > 0 && out.data)
				{
					write_s32(out.data + scnr_foff + nf_field + 0u, edits->netgame_flag_count);
					write_u32(out.data + scnr_foff + nf_field + 4u, CE_TAG_BASE_ADDR + (arr_foff - tag_data_offset));
					write_u32(out.data + scnr_foff + nf_field + 8u, 0);
					for (i = 0; i < edits->netgame_flag_count; i++)
					{
						struct forge_netgame_flag_entry const *nf = &edits->netgame_flags[i];
						uint32_t eo = arr_foff + (uint32_t)i * 148u;
						write_f32(out.data + eo + 0x00u, nf->x);
						write_f32(out.data + eo + 0x04u, nf->y);
						write_f32(out.data + eo + 0x08u, nf->z);
						write_f32(out.data + eo + 0x0Cu, nf->yaw);
						write_s16(out.data + eo + 0x10u, nf->type);
						write_s16(out.data + eo + 0x12u, nf->usage_id);
						write_s32(out.data + eo + 0x1Cu, 0);
						write_s32(out.data + eo + 0x20u, -1);
					}
				}
			}
			else
			{
				write_s32(out.data + scnr_foff + nf_field + 0u, 0);
			}
		}
		else
		{
			for (i = 0; i < edits->netgame_flag_count; i++)
			{
				struct forge_netgame_flag_entry const *nf = &edits->netgame_flags[i];
				uint32_t eo = inplace_append_scenario_element(
					&out, tag_data_offset, scnr_foff, (uint32_t)offsetof(struct scenario, netgame_flags), 148u);
				if (eo > 0 && out.data)
				{
					write_f32(out.data + eo + 0x00u, nf->x);
					write_f32(out.data + eo + 0x04u, nf->y);
					write_f32(out.data + eo + 0x08u, nf->z);
					write_f32(out.data + eo + 0x0Cu, nf->yaw);
					write_s16(out.data + eo + 0x10u, nf->type);
					write_s16(out.data + eo + 0x12u, nf->usage_id);
					write_s32(out.data + eo + 0x1Cu, 0);
					write_s32(out.data + eo + 0x20u, -1);
				}
			}
		}

		/* 3. Append all placed objects (both native base_map tags and newly baked non-native tags) */
		{
			int is_solo_scnr = 0;
			int16_t raw_scnr_type = (scnr_foff + (uint32_t)offsetof(struct scenario, type) + 2u <= out.size)
				? (int16_t)read_s32(out.data + scnr_foff + (uint32_t)offsetof(struct scenario, type))
				: 0;
			int ov_type = openforge_mission_get()->scenario_type_override;
			/* read_s32 reads 4 bytes (2 bytes type + 2 bytes flags); mask lower 16 bits cleanly */
			raw_scnr_type = (int16_t)((uint16_t)(uint32_t)raw_scnr_type);
			if (ov_type == 0)
				is_solo_scnr = 1;
			else if (ov_type == 1)
				is_solo_scnr = 0;
			else
				is_solo_scnr = (raw_scnr_type == 0);

		for (i = 0; i < edits->placed_object_count; i++)
		{
			struct forge_placed_object_entry const *po = &edits->placed_objects[i];
			uint32_t g = po->group_tag;
			uint32_t pal_off = 0, blk_off = 0, elem_sz = 0;
			int32_t tag_idx;

			if (!po->active && po->tag_path[0] == 0)
				continue;
			if (po->active == 0 && (po->x < -90000.0f))
				continue;

			if (g == 'mach')
			{
				blk_off = (uint32_t)offsetof(struct scenario, machines);
				pal_off = (uint32_t)offsetof(struct scenario, machine_palette);
				elem_sz = 64u;
			}
			else if (g == 'lifi')
			{
				blk_off = (uint32_t)offsetof(struct scenario, light_fixtures);
				pal_off = (uint32_t)offsetof(struct scenario, light_fixtures_palette);
				elem_sz = 88u;
			}
			else if (g == 'ctrl')
			{
				blk_off = (uint32_t)offsetof(struct scenario, controls);
				pal_off = (uint32_t)offsetof(struct scenario, control_palette);
				elem_sz = 64u;
			}
			else if (g == 'scen' || po->category == _forge_object_scenery)
			{
				g = 'scen'; blk_off = (uint32_t)offsetof(struct scenario, scenery); pal_off = (uint32_t)offsetof(struct scenario, scenery_palette); elem_sz = 72u;
			}
			else if (g == 'bipd' || po->category == _forge_object_biped)
			{
				g = 'bipd'; blk_off = (uint32_t)offsetof(struct scenario, bipeds); pal_off = (uint32_t)offsetof(struct scenario, biped_palette); elem_sz = 120u;
			}
			else if (g == 'vehi' || po->category == _forge_object_vehicle)
			{
				g = 'vehi'; blk_off = (uint32_t)offsetof(struct scenario, vehicles); pal_off = (uint32_t)offsetof(struct scenario, vehicle_palette); elem_sz = 120u;
			}
			else if (g == 'weap' || po->category == _forge_object_weapon)
			{
				g = 'weap'; blk_off = (uint32_t)offsetof(struct scenario, weapons); pal_off = (uint32_t)offsetof(struct scenario, weapon_palette); elem_sz = 92u;
			}
			else if (g == 'eqip' || po->category == _forge_object_equipment)
			{
				g = 'eqip'; blk_off = (uint32_t)offsetof(struct scenario, equipment); pal_off = (uint32_t)offsetof(struct scenario, equipment_palette); elem_sz = 40u;
			}

			if (elem_sz > 0)
			{
				tag_idx = -1;
				for (j = 0; j < pending_count; j++)
				{
					if (pending_objs[j].group_tag == g && _stricmp(pending_objs[j].tag_path, po->tag_path) == 0)
					{
						tag_idx = pending_objs[j].baked_tag_idx;
						break;
					}
				}
				if (tag_idx < 0)
					tag_idx = src_map_find_tag_or_variant(&base_map, g, po->tag_path);
				if (tag_idx < 0)
					tag_idx = out_map_find_tag(&out, tag_data_offset, g, po->tag_path);
				if (tag_idx >= 0)
				{
					int16_t pal;
					if (!is_solo_scnr && (g == 'weap' || g == 'eqip'))
					{
						uint32_t itmc_handle = 0xFFFFFFFFu, itmc_name_addr = 0u;
						int32_t itmc_idx = out_map_create_item_collection_for_tag(
							&out, tag_data_offset, scnr_off, g, tag_idx, i,
							&itmc_handle, &itmc_name_addr);
						if (itmc_idx >= 0 && itmc_handle != 0xFFFFFFFFu)
						{
							uint32_t ne_eo = inplace_append_scenario_element(
								&out, tag_data_offset, scnr_foff,
								(uint32_t)offsetof(struct scenario, netgame_equipment), 144u);
							if (ne_eo > 0 && out.data)
							{
								memset(out.data + ne_eo, 0, 144u);
								write_u32(out.data + ne_eo + 0x00u, 0u);
								write_s16(out.data + ne_eo + 0x04u, 12); /* _game_engine_all */
								write_s16(out.data + ne_eo + 0x06u, 0);
								write_s16(out.data + ne_eo + 0x08u, 0);
								write_s16(out.data + ne_eo + 0x0Au, 0);
								write_s16(out.data + ne_eo + 0x0Cu, po->team_index);
								write_s16(out.data + ne_eo + 0x0Eu, 30); /* spawn_time = 30s */
								write_f32(out.data + ne_eo + 0x40u, po->x);
								write_f32(out.data + ne_eo + 0x44u, po->y);
								write_f32(out.data + ne_eo + 0x48u, po->z);
								write_f32(out.data + ne_eo + 0x4Cu, po->yaw);
								write_u32(out.data + ne_eo + 0x50u, 'itmc');
								write_u32(out.data + ne_eo + 0x54u, itmc_name_addr);
								write_s32(out.data + ne_eo + 0x58u, 0);
								write_u32(out.data + ne_eo + 0x5Cu, itmc_handle);
								continue;
							}
						}
					}
					if (!is_solo_scnr && g == 'vehi')
						tag_idx = out_map_clone_vehicle_tag_for_mp(&out, tag_data_offset, scnr_off, tag_idx, i);
					pal = inplace_ensure_scenario_palette_entry(
						&out, &base_map, tag_data_offset, scnr_foff, pal_off, 48u, tag_idx);
					if (pal >= 0)
					{
						uint32_t eo = inplace_append_scenario_element(
							&out, tag_data_offset, scnr_foff, blk_off, elem_sz);
						if (eo > 0 && out.data)
						{
							write_s16(out.data + eo + 0x00u, pal);
							write_s16(out.data + eo + 0x02u, -1);
							write_u16(out.data + eo + 0x04u, po->placement_flags);
							write_s16(out.data + eo + 0x06u, 0);
							write_f32(out.data + eo + 0x08u, po->x);
							write_f32(out.data + eo + 0x0Cu, po->y);
							write_f32(out.data + eo + 0x10u, po->z);
							write_f32(out.data + eo + 0x14u, po->yaw);
							write_f32(out.data + eo + 0x18u, po->pitch);
							write_f32(out.data + eo + 0x1Cu, po->roll);
							if (g == 'vehi')
							{
								write_u16(out.data + eo + 0x5Au, 0x3F3Fu);
							}
							else if (g == 'weap')
							{
								write_s16(out.data + eo + 0x28u, 9999);
								write_s16(out.data + eo + 0x2Au, 9999);
							}
							else if (g == 'mach' || g == 'ctrl')
							{
								write_s16(out.data + eo + 0x28u, -1);
								write_s16(out.data + eo + 0x2Au, -1);
							}
							else if (g == 'lifi')
							{
								write_s16(out.data + eo + 0x28u, -1);
								write_s16(out.data + eo + 0x2Au, -1);
								write_f32(out.data + eo + 0x40u, 1.0f);
								write_f32(out.data + eo + 0x44u, 1.0f);
								write_f32(out.data + eo + 0x48u, 1.0f);
								write_f32(out.data + eo + 0x4Cu, 1.0f);
								write_f32(out.data + eo + 0x50u, 1.0f);
								write_f32(out.data + eo + 0x54u, 1.2f);
							}
						}
					}
				}
			}
		}
		}
	}

	/* Bake World & Environment Studio edits (sky, clouds, fog, sun/shadows, lightmaps, sound, weather, snow materials) */
	openforge_env_bake_into_ce(&out, &tag_data_offset, &scnr_off, base_map_path);
	scnr_foff = tag_data_offset + scnr_off;

	/* Bake Forge AI spawns natively into scenario ai_encounters + ai_actor_palette + firing_positions */
	openforge_cb_bake_forge_ai_spawns(&out, &tag_data_offset, scnr_off, edits);
	scnr_foff = tag_data_offset + scnr_off;

	/* Bake Mission Studio audio, triggers, AI encounters, cutscenes, dropships & HaloScript */
	{
		char ms_err[256] = "";
		if (!openforge_mission_bake_into_ce(&out, &tag_data_offset, scnr_off, base_map_path, ms_err, sizeof(ms_err)))
		{
			fprintf(stderr, "OPENFORGE MISSION BAKE ERR: %s\n", ms_err[0] ? ms_err : "(unknown)");
			cb_cleanup_deferred_media();
			if (edits_mut) free(edits_mut);
			for (j = 0; j < pending_count; j++)
				cb_pobj_free(&pending_objs[j]);
			free(pending_objs);
			buf_free(&out);
			forge_source_map_close(&base_map);
			return 0;
		}
	}
	scnr_foff = tag_data_offset + scnr_off;

	/* Append deferred raw bitmap pixels and sound samples BEFORE modelDataFileOffset (Spec 4.4),
	   then run Safe Tag Swaps + 3-Tier Tag GC (Tier 1 raw + Tier 2 tag + Tier 3 mod2) when requested. */
	if (!cb_flush_deferred_media_pre_model(&out, &tag_data_offset))
	{
		cb_cleanup_deferred_media();
		if (edits_mut) free(edits_mut);
		for (j = 0; j < pending_count; j++)
			cb_pobj_free(&pending_objs[j]);
		free(pending_objs);
		buf_free(&out);
		forge_source_map_close(&base_map);
		return 0;
	}
	scnr_foff = tag_data_offset + scnr_off;

	if (openforge_tag_gc_op_count() > 0)
	{
		char gc_err[256] = "";
		if (is_mcc)
		{
			uint32_t pre_gc_end = 0u;
			uint8_t *mcc_buf;
			uint32_t mcc_sz;
			if (!buf_alloc_checked(&out, 0u, 32u, &pre_gc_end) || pre_gc_end < tag_data_offset)
			{
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
			mcc_buf = out.data;
			mcc_sz = pre_gc_end;
			write_s32(out.data + 0x04u, MCC_FORGE_CACHE_VERSION);
			write_u32(out.data + 0x08u, pre_gc_end);
			write_u32(out.data + 0x10u, tag_data_offset);
			write_u32(out.data + 0x14u, pre_gc_end - tag_data_offset);
			write_u32(out.data + 0x7FCu, CACHE_FOOTER_SIGNATURE);
			out.data = NULL;
			out.size = 0;
			out.capacity = 0;
			if (!openforge_tag_gc_apply_queued_to_mcc(&mcc_buf, &mcc_sz, gc_err, sizeof(gc_err)))
			{
				fprintf(stderr, "OPENFORGE MCC TAG GC ERR: %s\n", gc_err[0] ? gc_err : "(unknown)");
				cb_cleanup_deferred_media();
				free(mcc_buf);
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				forge_source_map_close(&base_map);
				return 0;
			}
			out.data = mcc_buf;
			out.size = mcc_sz;
			out.capacity = mcc_sz;
			tag_data_offset = read_u32(out.data + 0x10u);
			{
				uint32_t s_hdl = read_u32(out.data + tag_data_offset + 0x04u);
				uint32_t s_idx = s_hdl & 0xFFFFu;
				uint32_t s_va = read_u32(out.data + tag_data_offset + 0x28u + s_idx * 32u + 0x14u);
				if (s_va >= CE_TAG_BASE_ADDR)
					scnr_off = s_va - CE_TAG_BASE_ADDR;
			}
			scnr_foff = tag_data_offset + scnr_off;
		}
		else
		{
			if (!openforge_tag_gc_apply_queued_to_ce(&out, &tag_data_offset, &scnr_off, NULL, gc_err, sizeof(gc_err)))
			{
				fprintf(stderr, "OPENFORGE TAG GC ERR: %s\n", gc_err[0] ? gc_err : "(unknown)");
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
			if (!cb_flush_deferred_media_pre_model(&out, &tag_data_offset))
			{
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
			scnr_foff = tag_data_offset + scnr_off;
		}
	}

	/* Build internal [OpenForge Map] + [ForgeState] text, menu description text, and 140x114 BMP preview in memory,
	 * and embed them inside custom_maps/<output_map_name>.map (recording their offsets at 0x1E4..0x1F8 in the header)
	 * so no external .bmp or .txt files are ever created! */
	{
		uint32_t tag_data_end_foff = buf_alloc(&out, 0, 32);
		uint32_t final_tag_data_size = tag_data_end_foff - tag_data_offset;
		uint32_t max_cap = openforge_cb_active_tag_capacity();
		uint32_t min_bsp_va = 0xFFFFFFFFu;

		if (scnr_foff + 0x5B0u <= out.size)
		{
			int32_t bsp_cnt = read_s32(out.data + scnr_foff + 0x5A4u);
			uint32_t bsp_va = read_u32(out.data + scnr_foff + 0x5A8u);
			if (bsp_cnt > 0 && bsp_cnt <= 32 && bsp_va >= CE_TAG_BASE_ADDR)
			{
				uint32_t barr_foff = tag_data_offset + (bsp_va - CE_TAG_BASE_ADDR);
				int32_t bi;
				for (bi = 0; bi < bsp_cnt && barr_foff + (uint32_t)(bi + 1) * 32u <= out.size; bi++)
				{
					uint32_t va = read_u32(out.data + barr_foff + (uint32_t)bi * 32u + 0x08u);
					if (va > CE_TAG_BASE_ADDR && va < min_bsp_va)
						min_bsp_va = va;
				}
			}
		}
		if (final_tag_data_size > max_cap ||
			(min_bsp_va != 0xFFFFFFFFu && final_tag_data_size > min_bsp_va - CE_TAG_BASE_ADDR))
		{
			fprintf(stderr, "OPENFORGE BAKE ERR: tag data (%lu bytes) exceeds window/BSP headroom (max=%lu, bsp_va=0x%08lX)\n",
				(unsigned long)final_tag_data_size, (unsigned long)max_cap, (unsigned long)min_bsp_va);
			cb_cleanup_deferred_media();
			if (edits_mut) free(edits_mut);
			for (j = 0; j < pending_count; j++)
				cb_pobj_free(&pending_objs[j]);
			free(pending_objs);
			buf_free(&out);
			forge_source_map_close(&base_map);
			return 0;
		}

		if (append_flg1_trailer && !is_mcc)
		{
			if (!append_forge_map_metadata_and_preview_trailer(
					&out,
					output_map_name,
					base_map.map_name,
					base_map_path,
					edits,
					&base_map,
					pending_objs,
					pending_count,
					0u))
			{
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
		}
		else
		{
			/* Pure vanilla CE v609 / MCC v13: write clean output_map_name with zero FLG1 trailer */
			if (output_map_name && output_map_name[0] && out.size >= 0x40u)
			{
				memset(out.data + 0x20u, 0, 32u);
				snprintf((char *)(out.data + 0x20u), 32, "%s", output_map_name);
			}
			if (is_mcc)
			{
				write_u32(out.data + 0x68u, orig_mcc_flags);
				if (out.size >= 0x200u)
					memset(out.data + 0x1E4u, 0, 0x200u - 0x1E4u);
			}
			else if (out.size >= 0x800u)
			{
				memset(out.data + 0x68u, 0, 0x800u - 4u - 0x68u);
			}
		}

		write_s32(out.data + 0x04u, is_mcc ? MCC_FORGE_CACHE_VERSION : CACHE_VERSION_CE);
		write_u32(out.data + 0x08u, out.size);
		write_u32(out.data + 0x0Cu, 0);
		write_u32(out.data + 0x10u, tag_data_offset);
		write_u32(out.data + 0x14u, final_tag_data_size);
		write_u32(out.data + 0x7FCu, CACHE_FOOTER_SIGNATURE);

		/* Update CRC-32 checksum (+0x64) */
		write_u32(out.data + 0x64u,
			is_mcc
				? cb_compute_mcc_map_checksum(out.data, out.size, tag_data_offset, scnr_foff)
				: compute_ce_map_checksum(out.data, out.size, tag_data_offset, scnr_foff));

		/* Verify baked cache container via OpenCE's built-in reader */
		if (is_mcc)
		{
			struct mcc_cache_identity verify_mcc;
			memset(&verify_mcc, 0, sizeof(verify_mcc));
			if (mcc_cache_identify(out.data, 0x800u, out.size, &verify_mcc) != MCC_CACHE_OK)
			{
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
		}
		else
		{
			struct cache_file_source mem_src;
			struct cache_file_identity verify_id;
			mem_src.context = &out;
			mem_src.read = forge_mem_source_read;
			mem_src.size = out.size;
			memset(&verify_id, 0, sizeof(verify_id));
			if (cache_file_identify(&mem_src, &verify_id) != _cache_file_status_ok)
			{
				cb_cleanup_deferred_media();
				if (edits_mut) free(edits_mut);
				for (j = 0; j < pending_count; j++)
					cb_pobj_free(&pending_objs[j]);
				free(pending_objs);
				buf_free(&out);
				forge_source_map_close(&base_map);
				return 0;
			}
		}
	}

	cb_cleanup_deferred_media();
	if (edits_mut) free(edits_mut);
	for (j = 0; j < pending_count; j++)
		cb_pobj_free(&pending_objs[j]);
	free(pending_objs);
	forge_source_map_close(&base_map);
	*out_ce_buf = out.data;
	*out_ce_size = out.size;
	out.data = NULL;
	return 1;
}

int openforge_ce_bake_from_buffer(
	uint8_t const *ce_base_data,
	uint32_t ce_base_size,
	char const *base_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	int append_flg1_trailer,
	uint8_t **out_ce_buf,
	uint32_t *out_ce_size)
{
	int ok;
	openforge_cb_set_active_target(0x40440000UL, 0x01700000UL, 0);
	ok = cb_bake_cache_from_buffer_impl(
		ce_base_data,
		ce_base_size,
		base_map_path,
		edits,
		output_map_name,
		append_flg1_trailer,
		out_ce_buf,
		out_ce_size);
	openforge_cb_set_active_target(0x40440000UL, 0x01700000UL, 0);
	return ok;
}

int forge_export_scenario_map(
	char const *base_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name)
{
	char map_path[512];
	char err_buf[256];

	if (!base_map_path || !cb_is_valid_output_map_name(output_map_name))
		return 0;

#undef _mkdir
#undef mkdir
	FORGE_MKDIR("d:\\custom_maps");
	FORGE_MKDIR("custom_maps");
	snprintf(map_path, sizeof(map_path), "custom_maps/%s.map", output_map_name);
	err_buf[0] = '\0';
	return openforge_baker_bake_file(
		base_map_path,
		edits,
		output_map_name,
		map_path,
		1,
		err_buf,
		sizeof(err_buf));
}

/* ---------- a map made on an MCC map

An MCC map (version 13) is natively baked in memory using MCC's native
header tag_base_addr and 64 MiB tag capacity with ZERO FLG1 trailer so
vanilla OpenCE loads, validates, and map-shares it cleanly via
mcc_maps\<package>\<package>.map. Package-local non-_shared bitmaps.map and
sounds.map are copied alongside when referenced. */

#define MCC_FORGE_CACHE_VERSION 13
#define MCC_FORGE_COPY_CHUNK 0x40000u
/* (the Xbox SDK's headers have none: the port's file layer takes any) */
#ifndef FILE_SHARE_READ
#define FILE_SHARE_READ 0x00000001
#endif
#ifndef FILE_SHARE_WRITE
#define FILE_SHARE_WRITE 0x00000002
#endif

static int cb_copy_file_atomic(char const *src_path, char const *dst_path)
{
	FILE *in_f, *out_f;
	uint8_t *chunk;
	char temp_path[560];
	size_t nread;
	int ok = 1;

	if (!src_path || !dst_path || _stricmp(src_path, dst_path) == 0)
		return 1;
	in_f = fopen(src_path, "rb");
	if (!in_f)
		return 0;
	snprintf(temp_path, sizeof(temp_path), "%s.part", dst_path);
	chunk = (uint8_t *)malloc(MCC_FORGE_COPY_CHUNK);
	out_f = chunk ? fopen(temp_path, "wb") : NULL;
	if (!out_f)
	{
		free(chunk);
		fclose(in_f);
		return 0;
	}
	while ((nread = fread(chunk, 1, MCC_FORGE_COPY_CHUNK, in_f)) > 0)
	{
		if (fwrite(chunk, 1, nread, out_f) != nread)
		{
			ok = 0;
			break;
		}
	}
	if (ferror(in_f))
		ok = 0;
	if (fflush(out_f) != 0)
		ok = 0;
	if (fclose(out_f) != 0)
		ok = 0;
	fclose(in_f);
	free(chunk);
	if (!ok || !cb_move_replace_atomic(temp_path, dst_path))
	{
		DeleteFileA(temp_path);
		return 0;
	}
	return 1;
}

static void cb_extract_parent_dir(char const *path, char *out_dir, size_t cap)
{
	char const *s1, *s2, *slash;
	size_t len;
	if (!path || !out_dir || cap == 0)
		return;
	s1 = strrchr(path, '\\');
	s2 = strrchr(path, '/');
	slash = (s1 > s2) ? s1 : s2;
	if (!slash)
	{
		out_dir[0] = '\0';
		return;
	}
	len = (size_t)(slash - path);
	if (len >= cap) len = cap - 1u;
	memcpy(out_dir, path, len);
	out_dir[len] = '\0';
}

int forge_export_mcc_scenario_map(
	char const *base_map_path,
	char const *base_level,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	char const *output_map_path)
{
	FILE *in_f, *out_f;
	long raw_sz;
	uint32_t base_size, baked_sz = 0;
	uint8_t *base_buf = NULL, *baked_buf = NULL;
	struct mcc_cache_report mcc_rep;
	char val_err[256] = "";
	char temp_path[560];
	char folder[560];
	char base_dir[560];
	char out_dir[560];
	int ok = 0;

	if (!base_map_path || !base_level || !cb_is_valid_output_map_name(output_map_name) || !output_map_path)
		return 0;

	in_f = fopen(base_map_path, "rb");
	if (!in_f)
	{
		error(_error_silent, "forge: save: the MCC base map %s can't be opened", base_map_path);
		return 0;
	}
	if (fseek(in_f, 0, SEEK_END) != 0 || (raw_sz = ftell(in_f)) < 0x800L || fseek(in_f, 0, SEEK_SET) != 0 ||
		(uint64_t)(uint32_t)raw_sz > 512ULL * 1024ULL * 1024ULL)
	{
		fclose(in_f);
		error(_error_silent, "forge: save: %s size invalid for native MCC bake", base_map_path);
		return 0;
	}
	base_size = (uint32_t)raw_sz;
	base_buf = (uint8_t *)malloc(base_size);
	if (!base_buf || fread(base_buf, 1, base_size, in_f) != base_size)
	{
		free(base_buf);
		fclose(in_f);
		error(_error_silent, "forge: save: failed reading MCC base map %s", base_map_path);
		return 0;
	}
	fclose(in_f);

	if (read_u32(base_buf + 0x00u) != CACHE_HEADER_SIGNATURE ||
		read_s32(base_buf + 0x04u) != MCC_FORGE_CACHE_VERSION ||
		read_u32(base_buf + 0x7FCu) != CACHE_FOOTER_SIGNATURE ||
		(read_s16(base_buf + 0x60u) != 1 && read_s16(base_buf + 0x60u) != 0))
	{
		free(base_buf);
		error(_error_silent, "forge: save: %s is no MCC v13 map Forge can save natively", base_map_path);
		return 0;
	}

	if (!openforge_ce_bake_from_buffer(base_buf, base_size, base_map_path, edits, output_map_name, 0, &baked_buf, &baked_sz) ||
		!baked_buf || baked_sz < 0x800u)
	{
		free(base_buf);
		free(baked_buf);
		error(_error_silent, "forge: save: native MCC v13 bake failed on %s", base_map_path);
		return 0;
	}
	free(base_buf);
	base_buf = NULL;

	memset(&mcc_rep, 0, sizeof(mcc_rep));
	if (!openforge_validate_mcc_map_buffer(baked_buf, baked_sz, output_map_name, &mcc_rep, val_err, sizeof(val_err)))
	{
		free(baked_buf);
		error(_error_silent, "forge: save: MCC validation failed (%s)", val_err[0] ? val_err : "unknown");
		return 0;
	}

#undef _mkdir
#undef mkdir
	{
		char mcc_root_host[1024], folder_host[1024], base_host[1024], out_host[1024], temp_host[1024];
		cb_translate_xbox_virtual_path("d:\\mcc_maps", mcc_root_host, sizeof(mcc_root_host));
		FORGE_MKDIR(mcc_root_host);
		cb_extract_parent_dir(output_map_path, folder, sizeof(folder));
		if (folder[0])
		{
			cb_translate_xbox_virtual_path(folder, folder_host, sizeof(folder_host));
			FORGE_MKDIR(folder_host);
		}
		cb_translate_xbox_virtual_path(base_map_path, base_host, sizeof(base_host));
		cb_translate_xbox_virtual_path(output_map_path, out_host, sizeof(out_host));
		snprintf(temp_path, sizeof(temp_path), "%s.part", output_map_path);
		cb_translate_xbox_virtual_path(temp_path, temp_host, sizeof(temp_host));

		out_f = fopen(temp_path, "wb");
		ok = (out_f != NULL) && (fwrite(baked_buf, 1, baked_sz, out_f) == baked_sz);
		if (out_f && fflush(out_f) != 0)
			ok = 0;
		if (out_f && fclose(out_f) != 0)
			ok = 0;
		if (ok)
		{
			ok = cb_move_replace_atomic(temp_host, out_host);
			if (!ok && _stricmp(base_host, out_host) == 0)
			{
				HANDLE file = CreateFileA(out_host, GENERIC_READ | GENERIC_WRITE,
					FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
				if (file != INVALID_HANDLE_VALUE)
				{
					DWORD done = 0;
					ok = SetFilePointer(file, 0, NULL, FILE_BEGIN) == 0 &&
						WriteFile(file, baked_buf, baked_sz, &done, NULL) && done == baked_sz &&
						SetEndOfFile(file);
					CloseHandle(file);
				}
			}
		}
		DeleteFileA(temp_host);
		free(baked_buf);
		baked_buf = NULL;
		if (!ok)
			return 0;

		/* Copy package-local bitmaps.map / sounds.map if the baked MCC map still references external resources,
		   or clean stale companion files when switching to a shared-resource base package */
		cb_extract_parent_dir(base_host, base_dir, sizeof(base_dir));
		cb_extract_parent_dir(out_host, out_dir, sizeof(out_dir));
		if (base_dir[0] && out_dir[0] && _stricmp(base_dir, out_dir) != 0)
		{
			char src_res[600], dst_res[600];
			int src_is_shared = (strstr(base_dir, "_shared") != NULL);
			snprintf(src_res, sizeof(src_res), "%s/bitmaps.map", base_dir);
			snprintf(dst_res, sizeof(dst_res), "%s/bitmaps.map", out_dir);
			if (mcc_rep.external_bitmap_count > 0 && !src_is_shared && cb_copy_file_atomic(src_res, dst_res))
				;
			else if (mcc_rep.external_bitmap_count == 0 || src_is_shared)
				DeleteFileA(dst_res);

			snprintf(src_res, sizeof(src_res), "%s/sounds.map", base_dir);
			snprintf(dst_res, sizeof(dst_res), "%s/sounds.map", out_dir);
			if (mcc_rep.external_sound_count > 0 && !src_is_shared && cb_copy_file_atomic(src_res, dst_res))
				;
			else if (mcc_rep.external_sound_count == 0 || src_is_shared)
				DeleteFileA(dst_res);
		}
	}
	return 1;
}

int openforge_cb_extract_stock_sound_raw(
	char const *map_file_path,
	uint32_t group_tag,
	char const *tag_path,
	uint8_t **out_encoded_data,
	uint32_t *out_encoded_bytes,
	int *out_compression,
	int *out_rate,
	int *out_channels)
{
	struct forge_source_map sm;
	int32_t tidx;
	uint8_t const *inst;
	uint32_t def_addr, def_foff;
	int32_t pr_cnt, pm_cnt;
	uint32_t pr_addr, pr_foff, pm_addr, pm_foff;
	int16_t sr_code, enc_code, comp;
	int32_t smp_sz;
	uint32_t ext_flg, smp_off;
	uint8_t *buf;
	int ok = 0;

	if (out_encoded_data) *out_encoded_data = NULL;
	if (out_encoded_bytes) *out_encoded_bytes = 0;
	if (out_compression) *out_compression = 0;
	if (out_rate) *out_rate = 22050;
	if (out_channels) *out_channels = 1;
	if (!map_file_path || !map_file_path[0] || !tag_path || !tag_path[0] || !out_encoded_data || !out_encoded_bytes)
		return 0;

	memset(&sm, 0, sizeof(sm));
	if (!forge_source_map_open(map_file_path, &sm))
		return 0;

	tidx = src_map_find_tag(&sm, group_tag, tag_path);
	if (tidx < 0 && group_tag == 'lsnd')
		tidx = src_map_find_tag(&sm, 'lsnd', tag_path);
	if (tidx < 0)
	{
		forge_source_map_close(&sm);
		return 0;
	}

	inst = src_tag_instance(&sm, tidx);
	if (!inst)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	def_addr = read_u32(inst + 0x14u);
	if (def_addr < sm.tag_base_addr || (def_addr - sm.tag_base_addr) >= sm.tag_data_size)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	def_foff = sm.tag_data_offset + (def_addr - sm.tag_base_addr);

	if (read_u32(inst + 0x00u) == 'lsnd')
	{
		int32_t trk_cnt = read_s32(sm.data + def_foff + (uint32_t)offsetof(struct looping_sound_definition, tracks));
		uint32_t trk_addr = read_u32(sm.data + def_foff + (uint32_t)offsetof(struct looping_sound_definition, tracks) + 4u);
		int32_t snd_idx = -1;
		if (trk_cnt > 0 && trk_addr >= sm.tag_base_addr && (trk_addr - sm.tag_base_addr) + sizeof(struct looping_sound_track) <= sm.tag_data_size)
		{
			uint32_t trk_foff = sm.tag_data_offset + (trk_addr - sm.tag_base_addr);
			uint32_t h_loop = read_u32(sm.data + trk_foff + (uint32_t)offsetof(struct looping_sound_track, loop_sound) + 0x0Cu);
			uint32_t h_start = read_u32(sm.data + trk_foff + (uint32_t)offsetof(struct looping_sound_track, start_sound) + 0x0Cu);
			uint32_t h_use = (h_loop != 0xFFFFFFFFu) ? h_loop : h_start;
			if (h_use != 0xFFFFFFFFu)
				snd_idx = (int32_t)(h_use & 0xFFFFu);
		}
		if (snd_idx < 0 || snd_idx >= sm.tag_count)
		{
			forge_source_map_close(&sm);
			return 0;
		}
		inst = src_tag_instance(&sm, snd_idx);
		if (!inst || read_u32(inst + 0x00u) != 'snd!')
		{
			forge_source_map_close(&sm);
			return 0;
		}
		def_addr = read_u32(inst + 0x14u);
		if (def_addr < sm.tag_base_addr || (def_addr - sm.tag_base_addr) >= sm.tag_data_size)
		{
			forge_source_map_close(&sm);
			return 0;
		}
		def_foff = sm.tag_data_offset + (def_addr - sm.tag_base_addr);
	}

	if (def_foff + sizeof(struct sound_definition) > sm.file_size)
	{
		forge_source_map_close(&sm);
		return 0;
	}

	sr_code = read_s16(sm.data + def_foff + (uint32_t)offsetof(struct sound_definition, sample_rate));
	enc_code = read_s16(sm.data + def_foff + (uint32_t)offsetof(struct sound_definition, encoding));
	comp = read_s16(sm.data + def_foff + (uint32_t)offsetof(struct sound_definition, compression));
	pr_cnt = read_s32(sm.data + def_foff + (uint32_t)offsetof(struct sound_definition, pitch_ranges));
	pr_addr = read_u32(sm.data + def_foff + (uint32_t)offsetof(struct sound_definition, pitch_ranges) + 4u);
	if (pr_cnt <= 0 || pr_addr < sm.tag_base_addr || (pr_addr - sm.tag_base_addr) + sizeof(struct sound_pitch_range) > sm.tag_data_size)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	pr_foff = sm.tag_data_offset + (pr_addr - sm.tag_base_addr);
	pm_cnt = read_s32(sm.data + pr_foff + (uint32_t)offsetof(struct sound_pitch_range, permutations));
	pm_addr = read_u32(sm.data + pr_foff + (uint32_t)offsetof(struct sound_pitch_range, permutations) + 4u);
	if (pm_cnt <= 0 || pm_addr < sm.tag_base_addr || (pm_addr - sm.tag_base_addr) + sizeof(struct sound_permutation) > sm.tag_data_size)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	{
		int32_t pmi;
		uint32_t pm_arr = sm.tag_data_offset + (pm_addr - sm.tag_base_addr);
		pm_foff = pm_arr;
		smp_sz = 0;
		ext_flg = 0;
		smp_off = 0;
		for (pmi = 0; pmi < pm_cnt && pm_arr + (uint32_t)(pmi + 1) * sizeof(struct sound_permutation) <= sm.file_size; pmi++)
		{
			uint32_t cand_off = pm_arr + (uint32_t)pmi * sizeof(struct sound_permutation);
			int32_t c_sz = read_s32(sm.data + cand_off + (uint32_t)offsetof(struct sound_permutation, samples) + 0x00u);
			if (c_sz > 0)
			{
				pm_foff = cand_off;
				if (read_s16(sm.data + pm_foff + (uint32_t)offsetof(struct sound_permutation, compression)) >= 0)
					comp = read_s16(sm.data + pm_foff + (uint32_t)offsetof(struct sound_permutation, compression));
				smp_sz = c_sz;
				ext_flg = read_u32(sm.data + pm_foff + (uint32_t)offsetof(struct sound_permutation, samples) + 0x04u);
				smp_off = read_u32(sm.data + pm_foff + (uint32_t)offsetof(struct sound_permutation, samples) + 0x08u);
				break;
			}
		}
	}
	if (sm.version == CACHE_VERSION_XBOX)
		smp_off &= 0x7FFFFFFFu;

	if (smp_sz <= 0 || smp_sz > 16 * 1024 * 1024)
	{
		forge_source_map_close(&sm);
		return 0;
	}
	buf = (uint8_t *)malloc((size_t)smp_sz);
	if (!buf)
	{
		forge_source_map_close(&sm);
		return 0;
	}

	if ((ext_flg & 1u) && sm.version != CACHE_VERSION_XBOX)
	{
		FILE *sfp = cb_open_donor_sibling_res(map_file_path, "sounds.map");
		if (!sfp)
			sfp = fopen("maps/sounds.map", "rb");
		if (!sfp)
			sfp = fopen("custom_maps/sounds.map", "rb");
		if (sfp)
		{
			if (fseek(sfp, (long)smp_off, SEEK_SET) == 0 && fread(buf, 1, (size_t)smp_sz, sfp) == (size_t)smp_sz)
				ok = 1;
			fclose(sfp);
		}
	}
	else if ((uint64_t)smp_off + (uint64_t)smp_sz <= sm.file_size)
	{
		memcpy(buf, sm.data + smp_off, (size_t)smp_sz);
		ok = 1;
	}

	forge_source_map_close(&sm);
	if (!ok)
	{
		free(buf);
		return 0;
	}

	*out_encoded_data = buf;
	*out_encoded_bytes = (uint32_t)smp_sz;
	if (out_compression) *out_compression = (int)comp;
	if (out_rate) *out_rate = (sr_code == 1) ? 44100 : 22050;
	if (out_channels) *out_channels = (enc_code == 1) ? 2 : 1;
	return 1;
}
