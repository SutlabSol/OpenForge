/*
 * OPENFORGE_TAG_GC.C
 *
 * Schema-driven Tag Addition, Swapping & Safe Deletion with 3-Tier Exclusive
 * Dependency Garbage Collection for Halo 1 (CE v609 & MCC v13).
 */

#ifndef HALO_RELEASE
#define HALO_RELEASE
#endif

#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "cache/cache_files.h"
#include "memory/data.h"
#include "hs/hs_scenario_definitions.h"
#include "cache_file_formats.h"
#include "tag_schema.h"
#include "scenario/scenario_definitions.h"
#include "game/game_globals.h"
#include "structures/structure_bsp_definitions.h"
#include "openforge_engine.h"
#include "openforge_cache_builder.h"
#include "openforge_xbox_to_ce.h"
#include "openforge_tag_gc.h"

#include <ctype.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>
#include "../../linux/src/posix.h"

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef _mkdir
#undef remove
#undef fopen
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef memcmp
#undef memcpy
#undef memmove
#undef memset

#define fopen(p, m) ((FILE *)forge_host_fopen((p), (m)))

extern char const *custom_edition_cache_loaded_path(void);
extern boolean custom_edition_map_file_path(char const *map_name, char *path);
extern char const *mcc_cache_level_name(void);

/* Declared in port/linux/game/mcc_package.h */
extern int mcc_package_map_path(char const *name, char path[128]);

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* ---------- constants */

#define TGC_HEAD_MAGIC 0x68656164u /* 'head' */
#define TGC_FOOT_MAGIC 0x666F6F74u /* 'foot' */
#define TGC_TAGS_MAGIC 0x74616773u /* 'tags' */
#define TGC_WIND_MAGIC 0x77696E64u /* 'wind' */
#define TGC_SBSP_MAGIC 0x73627370u /* 'sbsp' */
#define TGC_CE_BASE_VA  0x40440000u
#define TGC_MCC_BASE_VA 0x50000000u
#define TGC_CE_LIMIT    0x01700000u /* 23 MiB */
#define TGC_MCC_LIMIT   0x04000000u /* 64 MiB */
#define TGC_YELO_MAGIC  0x79656C6Fu /* 'oley' */
#define TGC_TOMBSTONE_SIZE 68u      /* 64-byte 'wind' struct + 4-byte "~\0\0\0" */
#define TGC_NULL_TAG_ID 0xFFFFFFFFu

/* ---------- little-endian helpers */

static uint16_t tg_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t tg_rs16(void const *p)
{
	return (int16_t)tg_r16(p);
}

static uint32_t tg_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t tg_rs32(void const *p)
{
	return (int32_t)tg_r32(p);
}

static float tg_rf32(void const *p)
{
	uint32_t u = tg_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void tg_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void tg_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t tg_align4(uint32_t v)
{
	return (v + 3u) & ~3u;
}

static uint32_t tg_crc32_update(uint32_t crc, void const *data, size_t len)
{
	uint8_t const *b = (uint8_t const *)data;
	size_t i;
	int bit;
	for (i = 0; i < len; i++)
	{
		crc ^= b[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return crc;
}

static int tg_read_file(char const *path, uint8_t **out_data, uint32_t *out_size)
{
	FILE *f;
	long sz;
	uint8_t *buf;
	*out_data = NULL;
	*out_size = 0;
	if (!path || !path[0])
		return 0;
	f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0x800L || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	buf = (uint8_t *)malloc((size_t)sz);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
	{
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);
	*out_data = buf;
	*out_size = (uint32_t)sz;
	return 1;
}

static int tg_mem_src_read(void *ctx, uint64_t offset, uint32_t size, void *dst)
{
	struct forge_byte_buf const *b = (struct forge_byte_buf const *)ctx;
	if (!b || !b->data || offset > b->size || size > b->size - offset)
		return 0;
	if (size > 0)
		memcpy(dst, b->data + (size_t)offset, size);
	return 1;
}

/* ---------- queued non-destructive project ops */

static struct openforge_tag_gc_op s_ops[OPENFORGE_TAG_GC_MAX_PENDING];
static int s_op_count = 0;
static struct openforge_tag_gc_protect s_protect[OPENFORGE_TAG_GC_MAX_PROTECTED];
static int s_protect_count = 0;

void openforge_tag_gc_reset(void)
{
	memset(s_ops, 0, sizeof(s_ops));
	s_op_count = 0;
	memset(s_protect, 0, sizeof(s_protect));
	s_protect_count = 0;
}

static void tg_norm_slashes_copy(char *dst, size_t dst_sz, char const *src)
{
	size_t i = 0;
	if (!dst || dst_sz == 0u) return;
	if (!src) { dst[0] = '\0'; return; }
	for (; src[i] && i + 1u < dst_sz; i++)
		dst[i] = (src[i] == '/') ? '\\' : src[i];
	dst[i] = '\0';
}

static int tg_glob_match_ci(char const *pat, char const *str)
{
	char const *star_p = NULL;
	char const *star_s = NULL;
	while (*str)
	{
		char pc = *pat;
		char sc = (*str == '/') ? '\\' : *str;
		if (pc == '/') pc = '\\';
		if (pc == '*')
		{
			star_p = pat++;
			star_s = str;
		}
		else if (pc == '?' || tolower((unsigned char)pc) == tolower((unsigned char)sc))
		{
			pat++;
			str++;
		}
		else if (star_p)
		{
			pat = star_p + 1;
			str = ++star_s;
		}
		else
		{
			return 0;
		}
	}
	while (*pat == '*') pat++;
	return (*pat == '\0');
}

int openforge_tag_gc_protect_add(uint32_t group_tag, char const *pattern)
{
	int i;
	char norm[256];
	struct openforge_tag_gc_protect *pr;
	if (!pattern || !pattern[0])
		return 0;
	tg_norm_slashes_copy(norm, sizeof(norm), pattern);
	for (i = 0; i < s_protect_count; i++)
	{
		if (s_protect[i].active && s_protect[i].group_tag == group_tag &&
			_stricmp(s_protect[i].pattern, norm) == 0)
			return 1;
	}
	if (s_protect_count >= OPENFORGE_TAG_GC_MAX_PROTECTED)
		return 0;
	pr = &s_protect[s_protect_count++];
	memset(pr, 0, sizeof(*pr));
	pr->active = 1;
	pr->group_tag = group_tag;
	snprintf(pr->pattern, sizeof(pr->pattern), "%s", norm);
	return 1;
}

int openforge_tag_gc_protect_remove(uint32_t group_tag, char const *pattern)
{
	int i, removed = 0;
	char norm[256];
	if (!pattern || !pattern[0])
		return 0;
	tg_norm_slashes_copy(norm, sizeof(norm), pattern);
	for (i = s_protect_count - 1; i >= 0; i--)
	{
		if (s_protect[i].active && s_protect[i].group_tag == group_tag &&
			_stricmp(s_protect[i].pattern, norm) == 0)
		{
			if (i + 1 < s_protect_count)
			{
				memmove(&s_protect[i], &s_protect[i + 1],
					(size_t)(s_protect_count - 1 - i) * sizeof(s_protect[0]));
			}
			s_protect_count--;
			memset(&s_protect[s_protect_count], 0, sizeof(s_protect[0]));
			removed++;
		}
	}
	return removed;
}

int openforge_tag_gc_protect_toggle(uint32_t group_tag, char const *pattern)
{
	if (!pattern || !pattern[0])
		return 0;
	if (openforge_tag_gc_protect_remove(group_tag, pattern) > 0)
		return 0; /* Now unprotected */
	openforge_tag_gc_protect_add(group_tag, pattern);
	return 1; /* Now protected */
}

int openforge_tag_gc_protect_find_match(uint32_t group_tag, char const *tag_path, char *out_pat, size_t out_sz)
{
	int i;
	if (out_pat && out_sz > 0u) out_pat[0] = '\0';
	if (!tag_path || !tag_path[0])
		return 0;
	for (i = 0; i < s_protect_count; i++)
	{
		if (!s_protect[i].active)
			continue;
		if (s_protect[i].group_tag != 0u && s_protect[i].group_tag != group_tag)
			continue;
		if (tg_glob_match_ci(s_protect[i].pattern, tag_path))
		{
			if (out_pat && out_sz > 0u)
				snprintf(out_pat, out_sz, "%s", s_protect[i].pattern);
			return 1;
		}
	}
	return 0;
}

int openforge_tag_gc_is_protected(uint32_t group_tag, char const *tag_path)
{
	return openforge_tag_gc_protect_find_match(group_tag, tag_path, NULL, 0u);
}

int openforge_tag_gc_protect_count(void)
{
	return s_protect_count;
}

struct openforge_tag_gc_protect const *openforge_tag_gc_protect_get(int index)
{
	if (index < 0 || index >= s_protect_count || !s_protect[index].active)
		return NULL;
	return &s_protect[index];
}

int openforge_tag_gc_op_count(void)
{
	return s_op_count;
}

struct openforge_tag_gc_op const *openforge_tag_gc_op_get(int index)
{
	if (index < 0 || index >= s_op_count || !s_ops[index].active)
		return NULL;
	return &s_ops[index];
}

int openforge_tag_gc_is_deleted(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!tag_path || !tag_path[0])
		return 0;
	for (i = 0; i < s_op_count; i++)
	{
		if (s_ops[i].active && s_ops[i].kind == OF_TAG_OP_DELETE &&
			s_ops[i].group_tag == group_tag &&
			_stricmp(s_ops[i].target_path, tag_path) == 0)
		{
			return 1;
		}
	}
	return 0;
}

char const *openforge_tag_gc_swap_target(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!tag_path || !tag_path[0])
		return NULL;
	for (i = s_op_count - 1; i >= 0; i--)
	{
		if (s_ops[i].active && s_ops[i].kind == OF_TAG_OP_SWAP &&
			s_ops[i].group_tag == group_tag &&
			_stricmp(s_ops[i].target_path, tag_path) == 0)
		{
			return s_ops[i].replace_path;
		}
	}
	return NULL;
}

static int tg_unqueue_kind(uint32_t group_tag, char const *tag_path, int kind_mask)
{
	int i, removed = 0;
	if (!tag_path || !tag_path[0])
		return 0;
	for (i = s_op_count - 1; i >= 0; i--)
	{
		if (s_ops[i].active && s_ops[i].group_tag == group_tag &&
			((1 << s_ops[i].kind) & kind_mask) != 0 &&
			_stricmp(s_ops[i].target_path, tag_path) == 0)
		{
			if (i + 1 < s_op_count)
			{
				memmove(&s_ops[i], &s_ops[i + 1],
					(size_t)(s_op_count - 1 - i) * sizeof(s_ops[0]));
			}
			s_op_count--;
			memset(&s_ops[s_op_count], 0, sizeof(s_ops[0]));
			removed++;
		}
	}
	return removed;
}

int openforge_tag_gc_unqueue_target(uint32_t group_tag, char const *tag_path)
{
	return tg_unqueue_kind(group_tag, tag_path,
		(1 << OF_TAG_OP_DELETE) | (1 << OF_TAG_OP_SWAP) | (1 << OF_TAG_OP_REASSIGN_START));
}

int openforge_tag_gc_queue_delete(uint32_t group_tag, char const *tag_path)
{
	struct openforge_tag_gc_op *op;
	if (!tag_path || !tag_path[0])
		return 0;
	if (group_tag == 'scnr' || group_tag == 'sbsp' || group_tag == 'matg')
		return 0;
	tg_unqueue_kind(group_tag, tag_path, (1 << OF_TAG_OP_DELETE) | (1 << OF_TAG_OP_SWAP));
	if (s_op_count >= OPENFORGE_TAG_GC_MAX_PENDING)
		return 0;
	op = &s_ops[s_op_count++];
	memset(op, 0, sizeof(*op));
	op->active = 1;
	op->kind = OF_TAG_OP_DELETE;
	op->group_tag = group_tag;
	snprintf(op->target_path, sizeof(op->target_path), "%s", tag_path);
	return 1;
}

int openforge_tag_gc_queue_swap(
	uint32_t group_tag,
	char const *old_path,
	char const *new_path,
	char const *source_map_or_null,
	int auto_purge_old)
{
	struct openforge_tag_gc_op *op;
	if (!old_path || !old_path[0] || !new_path || !new_path[0])
		return 0;
	if (group_tag == 'scnr' || group_tag == 'sbsp' || group_tag == 'matg')
		return 0;
	tg_unqueue_kind(group_tag, old_path, (1 << OF_TAG_OP_DELETE) | (1 << OF_TAG_OP_SWAP));
	if (s_op_count >= OPENFORGE_TAG_GC_MAX_PENDING)
		return 0;
	op = &s_ops[s_op_count++];
	memset(op, 0, sizeof(*op));
	op->active = 1;
	op->kind = OF_TAG_OP_SWAP;
	op->group_tag = group_tag;
	snprintf(op->target_path, sizeof(op->target_path), "%s", old_path);
	snprintf(op->replace_path, sizeof(op->replace_path), "%s", new_path);
	if (source_map_or_null && source_map_or_null[0])
		snprintf(op->replace_source_map, sizeof(op->replace_source_map), "%s", source_map_or_null);
	op->auto_purge_old = auto_purge_old ? 1 : 0;
	return 1;
}

int openforge_tag_gc_queue_reassign_start_weapon(
	uint32_t group_tag,
	char const *old_path,
	char const *new_weap_path)
{
	struct openforge_tag_gc_op *op;
	if (!old_path || !old_path[0] || !new_weap_path || !new_weap_path[0])
		return 0;
	tg_unqueue_kind(group_tag, old_path, (1 << OF_TAG_OP_REASSIGN_START));
	if (s_op_count >= OPENFORGE_TAG_GC_MAX_PENDING)
		return 0;
	op = &s_ops[s_op_count++];
	memset(op, 0, sizeof(*op));
	op->active = 1;
	op->kind = OF_TAG_OP_REASSIGN_START;
	op->group_tag = group_tag;
	snprintf(op->target_path, sizeof(op->target_path), "%s", old_path);
	snprintf(op->replace_path, sizeof(op->replace_path), "%s", new_weap_path);
	return 1;
}

int openforge_tag_gc_undo_last(void)
{
	if (s_op_count <= 0)
		return 0;
	s_op_count--;
	memset(&s_ops[s_op_count], 0, sizeof(s_ops[0]));
	return 1;
}

/* ---------- .ofproj persistence */

static int tg_split_pipes(char const *src, char fields[][512], int max_fields)
{
	int count = 0;
	char const *p = src;
	if (!src || max_fields <= 0)
		return 0;
	while (count < max_fields)
	{
		char const *bar = strchr(p, '|');
		size_t len = bar ? (size_t)(bar - p) : strlen(p);
		while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n'))
			len--;
		if (len >= 512)
			len = 511;
		memcpy(fields[count], p, len);
		fields[count][len] = '\0';
		count++;
		if (!bar)
			break;
		p = bar + 1;
	}
	return count;
}

void openforge_tag_gc_write_ofproj(FILE *f)
{
	int i;
	if (!f)
		return;
	for (i = 0; i < s_op_count; i++)
	{
		struct openforge_tag_gc_op const *op = &s_ops[i];
		if (!op->active)
			continue;
		if (op->kind == OF_TAG_OP_DELETE)
		{
			fprintf(f, "TAG_DELETE|0x%08lX|%s\r\n",
				(unsigned long)op->group_tag, op->target_path);
		}
		else if (op->kind == OF_TAG_OP_SWAP)
		{
			fprintf(f, "TAG_SWAP|0x%08lX|%s|%s|%s|%d\r\n",
				(unsigned long)op->group_tag, op->target_path,
				op->replace_path, op->replace_source_map, op->auto_purge_old ? 1 : 0);
		}
		else if (op->kind == OF_TAG_OP_REASSIGN_START)
		{
			fprintf(f, "TAG_REASSIGN_START|0x%08lX|%s|%s\r\n",
				(unsigned long)op->group_tag, op->target_path, op->replace_path);
		}
	}
	for (i = 0; i < s_protect_count; i++)
	{
		if (s_protect[i].active)
		{
			fprintf(f, "TAG_PROTECT|0x%08lX|%s\r\n",
				(unsigned long)s_protect[i].group_tag, s_protect[i].pattern);
		}
	}
}

int openforge_tag_gc_parse_ofproj_line(char const *line)
{
	char fields[8][512];
	if (!line)
		return 0;
	if (strncmp(line, "TAG_DELETE|", 11) == 0)
	{
		int n = tg_split_pipes(line + 11, fields, 4);
		if (n >= 2)
		{
			uint32_t g = (uint32_t)strtoul(fields[0], NULL, 0);
			openforge_tag_gc_queue_delete(g, fields[1]);
			return 1;
		}
		return 1;
	}
	if (strncmp(line, "TAG_SWAP|", 9) == 0)
	{
		int n = tg_split_pipes(line + 9, fields, 6);
		if (n >= 3)
		{
			uint32_t g = (uint32_t)strtoul(fields[0], NULL, 0);
			char const *smap = (n >= 4) ? fields[3] : "";
			int purge = (n >= 5) ? atoi(fields[4]) : 1;
			openforge_tag_gc_queue_swap(g, fields[1], fields[2], smap, purge);
			return 1;
		}
		return 1;
	}
	if (strncmp(line, "TAG_REASSIGN_START|", 19) == 0)
	{
		int n = tg_split_pipes(line + 19, fields, 4);
		if (n >= 3)
		{
			uint32_t g = (uint32_t)strtoul(fields[0], NULL, 0);
			openforge_tag_gc_queue_reassign_start_weapon(g, fields[1], fields[2]);
			return 1;
		}
		return 1;
	}
	if (strncmp(line, "TAG_PROTECT|", 12) == 0)
	{
		int n = tg_split_pipes(line + 12, fields, 4);
		if (n >= 2)
		{
			uint32_t g = (uint32_t)strtoul(fields[0], NULL, 0);
			openforge_tag_gc_protect_add(g, fields[1]);
			return 1;
		}
		return 1;
	}
	return 0;
}

/* ---------- Binary Cache Layout & Schema Lookup */

struct tg_bsp_info
{
	uint32_t start;      /* scenario_structure_bsp_reference.bsp_start */
	uint32_t size;       /* scenario_structure_bsp_reference.bsp_size */
	uint32_t base_va;    /* scenario_structure_bsp_reference.bsp_address */
	uint32_t root_va;
	uint32_t tag_id;
	uint32_t ext_vtx_off;
	uint32_t ext_vtx_sz;
	uint32_t ref_foff;   /* file offset of the 32B structure_bsp_reference element */
};

struct tg_map_view
{
	uint8_t *data;
	uint32_t size;
	int32_t engine;
	int is_mcc;
	int has_yelo;
	uint32_t yelo_cheape_off;
	uint32_t base_va;
	uint32_t tag_space_limit;
	uint32_t tag_data_offset;
	uint32_t tag_data_size;
	uint32_t payload_end; /* excluding trailing .yelo blob if present */
	uint32_t scnr_tag_id;
	int32_t scnr_index;
	uint32_t scnr_foff;
	int32_t tag_count;
	uint32_t model_data_offset;
	uint32_t model_vertex_size;
	uint32_t model_data_size;
	int bsp_count;
	struct tg_bsp_info bsps[32];
	uint32_t bsp_end;
	uint32_t largest_bsp_size;
};

static struct tag_schema_field const tg_metr_fields[] =
{
	{ _tag_schema_reference, 16, 1, FLAG(_tag_schema_none_bit), 0x04, 0, 0, 0, NULL, NULL, "stencil_bitmaps" },
	{ _tag_schema_reference, 16, 1, FLAG(_tag_schema_none_bit), 0x14, 0, 0, 0, NULL, NULL, "source_bitmap" },
	{ _tag_schema_data,      20, 1, 0,                          0x98, 0x100000, 0, 0, NULL, NULL, "encoded_stencil" },
	TAG_SCHEMA_END
};

static struct tag_schema_definition const tg_metr_schema =
{
	"meter", 0xAC, tg_metr_fields
};

static struct tag_schema_group const tg_metr_group =
{
	'metr', { NONE, NONE }, &tg_metr_schema
};

static struct tag_schema_field const tg_tagc_entry_fields[] =
{
	{ _tag_schema_reference, 16, 1, FLAG(_tag_schema_none_bit), 0x00, 0, 0, 0, NULL, NULL, "reference" },
	TAG_SCHEMA_END
};

static struct tag_schema_definition const tg_tagc_entry_schema =
{
	"tag_collection_entry", 16, tg_tagc_entry_fields
};

static struct tag_schema_field const tg_tagc_fields[] =
{
	{ _tag_schema_block, 12, 1, 0, 0x00, 200, 0, 0, &tg_tagc_entry_schema, NULL, "tags" },
	TAG_SCHEMA_END
};

static struct tag_schema_definition const tg_tagc_schema =
{
	"tag_collection", 12, tg_tagc_fields
};

static struct tag_schema_group const tg_tagc_group =
{
	'tagc', { NONE, NONE }, &tg_tagc_schema
};

static struct tag_schema_field const tg_devc_fields[] =
{
	{ _tag_schema_enum, 2, 1, 0, 0x00, 3, 0, 0, NULL, NULL, "device_kind" },
	{ _tag_schema_data, 20, 1, 0, 0x04, 16, 0, 0, NULL, NULL, "identifier" },
	{ _tag_schema_data, 20, 1, 0, 0x18, 41984, 0, 0, NULL, NULL, "profile" },
	TAG_SCHEMA_END
};

static struct tag_schema_definition const tg_devc_schema =
{
	"device_defaults", 44, tg_devc_fields
};

static struct tag_schema_group const tg_devc_group =
{
	'devc', { NONE, NONE }, &tg_devc_schema
};

static struct tag_schema_group const *tg_schema_get(uint32_t group_tag)
{
	struct tag_schema_group const *const *list;
	struct tag_schema_group const *grp;

	if (group_tag == 'metr')
		return &tg_metr_group;
	if (group_tag == 'tagc')
		return &tg_tagc_group;
	if (group_tag == 'devc')
		return &tg_devc_group;

	for (grp = tag_schema_custom_edition_groups; grp->group_tag; grp++)
	{
		if (grp->group_tag == group_tag)
			return grp;
	}
	for (list = tag_schema_group_lists; *list; list++)
	{
		for (grp = *list; grp->group_tag; grp++)
		{
			if (grp->group_tag == group_tag)
				return grp;
		}
	}
	return NULL;
}

static int tg_entry_is_external_index_only(uint32_t group_tag, uint32_t is_ext)
{
	if (!is_ext)
		return 0;
	/* External snd! STILL stores a tag-data VA at +0x14 pointing to its 164B root Sound struct! */
	if (group_tag == 'snd!')
		return 0;
	return 1;
}

static int tg_is_immortal_group(uint32_t group_tag)
{
	return (group_tag == 'scnr' || group_tag == 'sbsp' || group_tag == 'matg');
}

static uint32_t tg_va_to_foff(struct tg_map_view const *mv, uint32_t va, uint32_t min_bytes)
{
	uint32_t rel;
	if (va < mv->base_va)
		return 0;
	rel = va - mv->base_va;
	if (rel >= mv->tag_data_size || (uint64_t)rel + min_bytes > mv->tag_data_size)
		return 0;
	if ((uint64_t)mv->tag_data_offset + rel + min_bytes > mv->size)
		return 0;
	return mv->tag_data_offset + rel;
}

static uint32_t tg_bsp_va_to_foff(struct tg_bsp_info const *b, uint32_t map_size, uint32_t va, uint32_t min_bytes)
{
	uint32_t rel;
	if (!b || va < b->base_va)
		return 0;
	rel = va - b->base_va;
	if (rel >= b->size || (uint64_t)rel + min_bytes > b->size)
		return 0;
	if ((uint64_t)b->start + rel + min_bytes > map_size)
		return 0;
	return b->start + rel;
}

static int tg_parse_map_view(uint8_t *buf, uint32_t sz, struct tg_map_view *mv, char *err, size_t err_cap)
{
	uint32_t arr_va, scnr_va, barr_va;
	int32_t bcnt, bi;
	uint32_t bsp_ref_addr;

	memset(mv, 0, sizeof(*mv));
	mv->data = buf;
	mv->size = sz;
	mv->scnr_index = -1;

	if (!buf || sz < 0x828u)
	{
		if (err) snprintf(err, err_cap, "map buffer too small (%lu)", (unsigned long)sz);
		return 0;
	}
	if (tg_r32(buf + 0x00u) != TGC_HEAD_MAGIC || tg_r32(buf + 0x7FCu) != TGC_FOOT_MAGIC)
	{
		if (err) snprintf(err, err_cap, "invalid Halo cache header/footer magic");
		return 0;
	}
	mv->engine = tg_rs32(buf + 0x04u);
	if (mv->engine == 609)
	{
		mv->is_mcc = 0;
		mv->base_va = TGC_CE_BASE_VA;
		mv->tag_space_limit = TGC_CE_LIMIT;
		if (tg_r32(buf + 0x70u) == TGC_YELO_MAGIC)
		{
			float mult = tg_rf32(buf + 0x7Cu);
			mv->has_yelo = 1;
			mv->yelo_cheape_off = tg_r32(buf + 0x88u);
			if (mult > 1.0f && mult <= 24.0f)
				mv->tag_space_limit = (uint32_t)((double)TGC_CE_LIMIT * (double)mult + 0.5);
		}
	}
	else if (mv->engine == 13)
	{
		mv->is_mcc = 1;
		mv->base_va = 0u;
		mv->tag_space_limit = TGC_MCC_LIMIT;
	}
	else
	{
		if (err) snprintf(err, err_cap, "unsupported cache engine version %ld (expected CE 609 or MCC 13)", (long)mv->engine);
		return 0;
	}

	mv->tag_data_offset = tg_r32(buf + 0x10u);
	mv->tag_data_size = tg_r32(buf + 0x14u);
	if (mv->tag_data_offset < 0x800u || mv->tag_data_size < 0x28u ||
		(uint64_t)mv->tag_data_offset + mv->tag_data_size > sz)
	{
		if (err) snprintf(err, err_cap, "invalid tag_data range (off=0x%lX sz=0x%lX)",
			(unsigned long)mv->tag_data_offset, (unsigned long)mv->tag_data_size);
		return 0;
	}
	mv->payload_end = mv->tag_data_offset + mv->tag_data_size;

	if (tg_r32(buf + mv->tag_data_offset + 0x24u) != TGC_TAGS_MAGIC)
	{
		if (err) snprintf(err, err_cap, "missing 'tags' signature at tag_data_offset+0x24");
		return 0;
	}
	arr_va = tg_r32(buf + mv->tag_data_offset + 0x00u);
	if (mv->is_mcc)
	{
		mv->base_va = (arr_va >= 0x28u) ? (arr_va - 0x28u) : 0u;
		if (mv->base_va < 0x10000000u)
		{
			if (err) snprintf(err, err_cap, "invalid MCC tag array VA 0x%08lX", (unsigned long)arr_va);
			return 0;
		}
	}
	if (arr_va != mv->base_va + 0x28u)
	{
		if (err) snprintf(err, err_cap, "tag array VA 0x%08lX != 0x%08lX",
			(unsigned long)arr_va, (unsigned long)(mv->base_va + 0x28u));
		return 0;
	}
	mv->scnr_tag_id = tg_r32(buf + mv->tag_data_offset + 0x04u);
	mv->tag_count = tg_rs32(buf + mv->tag_data_offset + 0x0Cu);
	mv->model_data_offset = tg_r32(buf + mv->tag_data_offset + 0x14u);
	mv->model_vertex_size = tg_r32(buf + mv->tag_data_offset + 0x1Cu);
	mv->model_data_size = tg_r32(buf + mv->tag_data_offset + 0x20u);

	if (mv->tag_count <= 0 || mv->tag_count > 65535 ||
		0x28u + (uint64_t)mv->tag_count * 32u > mv->tag_data_size)
	{
		if (err) snprintf(err, err_cap, "invalid tag_count %ld", (long)mv->tag_count);
		return 0;
	}

	mv->scnr_index = (int32_t)(mv->scnr_tag_id & 0xFFFFu);
	if (mv->scnr_index < 0 || mv->scnr_index >= mv->tag_count)
	{
		if (err) snprintf(err, err_cap, "scenario index %ld out of bounds", (long)mv->scnr_index);
		return 0;
	}
	scnr_va = tg_r32(buf + mv->tag_data_offset + 0x28u + (uint32_t)mv->scnr_index * 32u + 0x14u);
	mv->scnr_foff = tg_va_to_foff(mv, scnr_va, (uint32_t)sizeof(struct scenario));
	if (!mv->scnr_foff)
	{
		if (err) snprintf(err, err_cap, "scenario root struct VA 0x%08lX invalid", (unsigned long)scnr_va);
		return 0;
	}

	mv->bsp_end = 0x800u;
	bcnt = tg_rs32(buf + mv->scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
	bsp_ref_addr = tg_r32(buf + mv->scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
	barr_va = (bcnt > 0 && bsp_ref_addr >= mv->base_va) ? tg_va_to_foff(mv, bsp_ref_addr, (uint32_t)bcnt * 32u) : 0u;
	for (bi = 0; bi < bcnt && bi < 32 && barr_va; bi++)
	{
		struct tg_bsp_info *b = &mv->bsps[mv->bsp_count];
		uint32_t reo = barr_va + (uint32_t)bi * 32u;
		b->ref_foff = reo;
		b->start = tg_r32(buf + reo + 0x00u);
		b->size = tg_r32(buf + reo + 0x04u);
		b->base_va = tg_r32(buf + reo + 0x08u);
		b->tag_id = tg_r32(buf + reo + 0x1Cu);
		if (b->start >= 0x800u && b->size >= 0x20u && (uint64_t)b->start + b->size <= sz)
		{
			b->root_va = tg_r32(buf + b->start + 0x00u);
			if (mv->is_mcc && tg_r32(buf + b->start + 0x14u) == TGC_SBSP_MAGIC)
			{
				uint32_t ev_sz = tg_r32(buf + b->start + 0x04u);
				uint32_t ev_off = tg_r32(buf + b->start + 0x08u);
				if (ev_sz > 0 && ev_off >= 0x800u && (uint64_t)ev_off + ev_sz <= sz)
				{
					b->ext_vtx_off = ev_off;
					b->ext_vtx_sz = ev_sz;
				}
			}
			if (b->start + b->size > mv->bsp_end)
				mv->bsp_end = b->start + b->size;
			if (b->size > mv->largest_bsp_size)
				mv->largest_bsp_size = b->size;
			mv->bsp_count++;
		}
	}
	return 1;
}

static uint32_t tg_entry_foff(struct tg_map_view const *mv, int32_t idx)
{
	return mv->tag_data_offset + 0x28u + (uint32_t)idx * 32u;
}

static char const *tg_entry_name(struct tg_map_view const *mv, int32_t idx)
{
	uint32_t io, pva, pfoff;
	if (idx < 0 || idx >= mv->tag_count)
		return NULL;
	io = tg_entry_foff(mv, idx);
	pva = tg_r32(mv->data + io + 0x10u);
	pfoff = tg_va_to_foff(mv, pva, 1u);
	if (!pfoff)
		return NULL;
	if (!memchr(mv->data + pfoff, 0, mv->tag_data_offset + mv->tag_data_size - pfoff))
		return NULL;
	return (char const *)(mv->data + pfoff);
}

static int tg_entry_is_tombstone(struct tg_map_view const *mv, int32_t idx)
{
	uint32_t io, prim, tid;
	char const *nm;
	if (idx < 0 || idx >= mv->tag_count)
		return 1;
	io = tg_entry_foff(mv, idx);
	prim = tg_r32(mv->data + io + 0x00u);
	tid = tg_r32(mv->data + io + 0x0Cu);
	if (tid == TGC_NULL_TAG_ID || prim == 0xFFFFFFFFu)
		return 1;
	nm = tg_entry_name(mv, idx);
	if (nm && nm[0] == '~' && nm[1] == '\0')
		return 1;
	return 0;
}

/* ---------- Schema Walker for Graph Edges, Claimed Bytes & Pointer Sites */

enum
{
	TGC_PTR_TAG_PATH = 0,
	TGC_PTR_TAG_DATA,
	TGC_PTR_REFLEXIVE,
	TGC_PTR_DATA_BLOCK,
	TGC_PTR_REF_PATH,
	TGC_PTR_BSP_REF_PATH
};

struct tg_ptr_site
{
	uint32_t field_foff;
	uint32_t target_va;
	uint8_t kind;
};

struct tg_ptr_vec
{
	struct tg_ptr_site *items;
	int count;
	int cap;
};

static int tg_ptr_vec_push(struct tg_ptr_vec *v, uint32_t field_foff, uint32_t target_va, uint8_t kind)
{
	if (!v)
		return 1;
	if (v->count >= v->cap)
	{
		int nc = v->cap ? v->cap * 2 : 1024;
		struct tg_ptr_site *ni = (struct tg_ptr_site *)realloc(v->items, (size_t)nc * sizeof(ni[0]));
		if (!ni)
			return 0;
		v->items = ni;
		v->cap = nc;
	}
	v->items[v->count].field_foff = field_foff;
	v->items[v->count].target_va = target_va;
	v->items[v->count].kind = kind;
	v->count++;
	return 1;
}

typedef void (*tg_dep_cb)(int32_t src_tag_idx, int32_t dst_tag_idx, uint32_t ref_foff, int is_tag_index_only, void *ctx);

struct tg_walk_ctx
{
	struct tg_map_view const *mv;
	int is_bsp;
	struct tg_bsp_info const *bsp;
	int32_t owner_tag_idx;
	uint8_t *claimed_bits; /* tag_data_size bytes (0 or 1), NULL if not marking */
	struct tg_ptr_vec *ptrs;
	tg_dep_cb on_dep;
	void *dep_ctx;
};

static void tg_mark_claim(struct tg_walk_ctx *w, uint32_t foff, uint32_t bytes)
{
	uint32_t rel, end;
	if (!w->claimed_bits || bytes == 0)
		return;
	if (foff < w->mv->tag_data_offset)
		return;
	rel = foff - w->mv->tag_data_offset;
	if (rel >= w->mv->tag_data_size)
		return;
	end = (rel + bytes <= w->mv->tag_data_size) ? (rel + bytes) : w->mv->tag_data_size;
	memset(w->claimed_bits + rel, 1, end - rel);
}

static void tg_mark_claim_cstr(struct tg_walk_ctx *w, uint32_t va)
{
	uint32_t foff = tg_va_to_foff(w->mv, va, 1u);
	char const *s;
	size_t len;
	if (!foff || !w->claimed_bits)
		return;
	s = (char const *)(w->mv->data + foff);
	len = strnlen(s, (size_t)(w->mv->tag_data_offset + w->mv->tag_data_size - foff));
	if (foff + len < w->mv->tag_data_offset + w->mv->tag_data_size)
		len++;
	tg_mark_claim(w, foff, (uint32_t)len);
}

struct tg_walk_frame
{
	struct tag_schema_definition const *def;
	uint32_t foff;
	int32_t count;
};

static void tg_walk_definition(
	struct tg_walk_ctx *w,
	struct tag_schema_definition const *root_def,
	uint32_t root_foff,
	int is_external_sound)
{
	int stack_cap = 256;
	struct tg_walk_frame *stack = (struct tg_walk_frame *)malloc((size_t)stack_cap * sizeof(*stack));
	int sp = 0;

	if (!w || !w->mv || !root_def || root_def->size <= 0 || !root_foff || !stack)
	{
		free(stack);
		return;
	}

	stack[sp].def = root_def;
	stack[sp].foff = root_foff;
	stack[sp].count = 1;
	sp++;

	while (sp > 0)
	{
		struct tag_schema_definition const *def = stack[sp - 1].def;
		uint32_t base_foff = stack[sp - 1].foff;
		int32_t cnt = stack[sp - 1].count;
		uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
		int32_t ei;
		sp--;

		if (!def || !def->fields || elem_sz == 0)
			continue;

		for (ei = 0; ei < cnt; ei++)
		{
			uint32_t e_foff = base_foff + (uint32_t)ei * elem_sz;
			struct tag_schema_field const *f;
			uint32_t max_lim = w->is_bsp
				? (w->bsp->start + w->bsp->size)
				: (w->mv->tag_data_offset + w->mv->tag_data_size);
			if (e_foff + elem_sz > max_lim)
				break;

			for (f = def->fields; f->type != _tag_schema_terminator; f++)
			{
				uint32_t f_off = e_foff + (uint32_t)f->offset;
				struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
				short arr_cnt = (f->count > 1) ? f->count : 1;

				if (f->type == _tag_schema_struct && fdef && fdef->size > 0)
				{
					if (sp >= stack_cap && stack_cap < 16384)
					{
						int ncap = stack_cap * 2;
						struct tg_walk_frame *ns = (struct tg_walk_frame *)realloc(stack, (size_t)ncap * sizeof(*stack));
						if (ns) { stack = ns; stack_cap = ncap; }
					}
					if (sp < stack_cap)
					{
						stack[sp].def = fdef;
						stack[sp].foff = f_off;
						stack[sp].count = arr_cnt;
						sp++;
					}
				}
				else if (f->type == _tag_schema_block && fdef && fdef->size > 0)
				{
					int32_t bcnt = tg_rs32(w->mv->data + f_off + 0u);
					uint32_t bva = tg_r32(w->mv->data + f_off + 4u);
					if (is_external_sound && bva == 0u)
						continue;
					if (bva != 0u && !w->is_bsp && w->ptrs && bcnt > 0)
						tg_ptr_vec_push(w->ptrs, f_off + 4u, bva, TGC_PTR_REFLEXIVE);
					if (bcnt > 0 && bva != 0u)
					{
						uint64_t tot = (uint64_t)bcnt * (uint64_t)fdef->size;
						uint32_t bfoff = w->is_bsp
							? ((tot <= w->bsp->size) ? tg_bsp_va_to_foff(w->bsp, w->mv->size, bva, (uint32_t)tot) : 0u)
							: ((tot <= w->mv->tag_data_size) ? tg_va_to_foff(w->mv, bva, (uint32_t)tot) : 0u);
						if (bfoff)
						{
							if (!w->is_bsp)
								tg_mark_claim(w, bfoff, (uint32_t)tot);
							if (sp >= stack_cap && stack_cap < 16384)
							{
								int ncap = stack_cap * 2;
								struct tg_walk_frame *ns = (struct tg_walk_frame *)realloc(stack, (size_t)ncap * sizeof(*stack));
								if (ns) { stack = ns; stack_cap = ncap; }
							}
							if (sp < stack_cap)
							{
								stack[sp].def = fdef;
								stack[sp].foff = bfoff;
								stack[sp].count = bcnt;
								sp++;
							}
						}
					}
				}
				else if (f->type == _tag_schema_data)
				{
					int32_t dsz = tg_rs32(w->mv->data + f_off + 0u);
					uint32_t dva = tg_r32(w->mv->data + f_off + 0x0Cu);
					if (dva != 0u && !w->is_bsp && w->ptrs && dsz > 0)
						tg_ptr_vec_push(w->ptrs, f_off + 0x0Cu, dva, TGC_PTR_DATA_BLOCK);
					if (dsz > 0 && dva != 0u)
					{
						uint32_t dfoff = w->is_bsp
							? tg_bsp_va_to_foff(w->bsp, w->mv->size, dva, (uint32_t)dsz)
							: tg_va_to_foff(w->mv, dva, (uint32_t)dsz);
						if (dfoff && !w->is_bsp)
							tg_mark_claim(w, dfoff, (uint32_t)dsz);
					}
				}
				else if (f->type == _tag_schema_reference)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t rfoff = f_off + (uint32_t)ai * 16u;
						uint32_t pva = tg_r32(w->mv->data + rfoff + 4u);
						uint32_t th = tg_r32(w->mv->data + rfoff + 12u);
						if (pva != 0u && pva != 0xFFFFFFFFu && w->ptrs)
						{
							tg_ptr_vec_push(w->ptrs, rfoff + 4u, pva,
								w->is_bsp ? TGC_PTR_BSP_REF_PATH : TGC_PTR_REF_PATH);
						}
						if (pva != 0u && pva != 0xFFFFFFFFu)
							tg_mark_claim_cstr(w, pva);
						if (th != TGC_NULL_TAG_ID && w->on_dep)
						{
							int32_t dst = (int32_t)(th & 0xFFFFu);
							if (dst >= 0 && dst < w->mv->tag_count)
								w->on_dep(w->owner_tag_idx, dst, rfoff, 0, w->dep_ctx);
						}
					}
				}
				else if (f->type == _tag_schema_tag_index)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t tfoff = f_off + (uint32_t)ai * 4u;
						uint32_t th = tg_r32(w->mv->data + tfoff);
						if (th != TGC_NULL_TAG_ID && w->on_dep)
						{
							int32_t dst = (int32_t)(th & 0xFFFFu);
							if (dst >= 0 && dst < w->mv->tag_count)
								w->on_dep(w->owner_tag_idx, dst, tfoff, 1, w->dep_ctx);
						}
					}
				}
			}
		}
	}
	free(stack);
}

static void tg_walk_whole_map(
	struct tg_map_view const *mv,
	uint8_t const *skip_tag_mask, /* optional: size tag_count */
	uint8_t *claimed_bits,        /* optional: tag_data_size */
	struct tg_ptr_vec *ptrs,      /* optional */
	tg_dep_cb on_dep,
	void *dep_ctx)
{
	int32_t i;
	int bi;
	struct tag_schema_group const *bsp_grp = tg_schema_get(TGC_SBSP_MAGIC);
	struct tg_walk_ctx w;

	if (claimed_bits)
	{
		uint32_t hdr_end = 0x28u + (uint32_t)mv->tag_count * 32u;
		if (hdr_end <= mv->tag_data_size)
			memset(claimed_bits, 1, hdr_end);
	}

	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t io = tg_entry_foff(mv, i);
		uint32_t prim = tg_r32(mv->data + io + 0x00u);
		uint32_t pva = tg_r32(mv->data + io + 0x10u);
		uint32_t dva = tg_r32(mv->data + io + 0x14u);
		uint32_t is_ext = tg_r32(mv->data + io + 0x18u);
		struct tag_schema_group const *sgrp;
		uint32_t root_foff;

		if (skip_tag_mask && skip_tag_mask[i])
			continue;

		if (pva != 0u && ptrs)
			tg_ptr_vec_push(ptrs, io + 0x10u, pva, TGC_PTR_TAG_PATH);
		memset(&w, 0, sizeof(w));
		w.mv = mv;
		w.owner_tag_idx = i;
		w.claimed_bits = claimed_bits;
		w.ptrs = ptrs;
		w.on_dep = on_dep;
		w.dep_ctx = dep_ctx;

		tg_mark_claim_cstr(&w, pva);

		if (prim == TGC_SBSP_MAGIC)
			continue;
		if (tg_entry_is_external_index_only(prim, is_ext))
			continue;
		if (dva != 0u && ptrs)
			tg_ptr_vec_push(ptrs, io + 0x14u, dva, TGC_PTR_TAG_DATA);

		sgrp = tg_schema_get(prim);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		root_foff = tg_va_to_foff(mv, dva, (uint32_t)sgrp->definition->size);
		if (!root_foff)
			continue;
		tg_mark_claim(&w, root_foff, (uint32_t)sgrp->definition->size);
		tg_walk_definition(&w, sgrp->definition, root_foff, (prim == 'snd!' && is_ext != 0));
	}

	/* Walk every ScenarioStructureBSP (outgoing dependencies & BSP->tagData path pointers) */
	if (bsp_grp && bsp_grp->definition && bsp_grp->definition->size > 0)
	{
		for (bi = 0; bi < mv->bsp_count; bi++)
		{
			struct tg_bsp_info const *b = &mv->bsps[bi];
			int32_t owner = (b->tag_id != TGC_NULL_TAG_ID) ? (int32_t)(b->tag_id & 0xFFFFu) : mv->scnr_index;
			uint32_t root_foff = tg_bsp_va_to_foff(b, mv->size, b->root_va, (uint32_t)bsp_grp->definition->size);
			if (!root_foff)
				continue;
			if (owner < 0 || owner >= mv->tag_count)
				owner = mv->scnr_index;
			memset(&w, 0, sizeof(w));
			w.mv = mv;
			w.is_bsp = 1;
			w.bsp = b;
			w.owner_tag_idx = owner;
			w.claimed_bits = claimed_bits;
			w.ptrs = ptrs;
			w.on_dep = on_dep;
			w.dep_ctx = dep_ctx;
			tg_walk_definition(&w, bsp_grp->definition, root_foff, 0);
		}
	}
}

/* ---------- Exclusive Dependency Closure Graph */

struct tg_edge_list
{
	int32_t *dst;
	int count;
	int cap;
};

struct tg_graph
{
	int32_t tag_count;
	struct tg_edge_list *out;
	struct tg_edge_list *in;
};

static void tg_edge_add_unique(struct tg_edge_list *l, int32_t v)
{
	int i;
	for (i = 0; i < l->count; i++)
	{
		if (l->dst[i] == v)
			return;
	}
	if (l->count >= l->cap)
	{
		int nc = l->cap ? l->cap * 2 : 8;
		int32_t *nd = (int32_t *)realloc(l->dst, (size_t)nc * sizeof(int32_t));
		if (!nd)
			return;
		l->dst = nd;
		l->cap = nc;
	}
	l->dst[l->count++] = v;
}

static void tg_graph_dep_cb(int32_t src, int32_t dst, uint32_t ref_foff, int is_idx, void *ctx)
{
	struct tg_graph *g = (struct tg_graph *)ctx;
	(void)ref_foff;
	(void)is_idx;
	if (!g || src < 0 || src >= g->tag_count || dst < 0 || dst >= g->tag_count || src == dst)
		return;
	tg_edge_add_unique(&g->out[src], dst);
	tg_edge_add_unique(&g->in[dst], src);
}

static void tg_graph_free(struct tg_graph *g)
{
	int32_t i;
	if (!g)
		return;
	if (g->out)
	{
		for (i = 0; i < g->tag_count; i++)
			free(g->out[i].dst);
		free(g->out);
	}
	if (g->in)
	{
		for (i = 0; i < g->tag_count; i++)
			free(g->in[i].dst);
		free(g->in);
	}
	memset(g, 0, sizeof(*g));
}

/* Returns 1 if 'src' is ONLY referencing via scnr palettes/placements or via an itmc already marked */
static int tg_itmc_all_perms_deleted(
	struct tg_map_view const *mv,
	int32_t itmc_idx,
	uint8_t const *del_mask)
{
	uint32_t io = tg_entry_foff(mv, itmc_idx);
	uint32_t dva = tg_r32(mv->data + io + 0x14u);
	uint32_t foff = tg_va_to_foff(mv, dva, 92u);
	int32_t pcnt, pi;
	uint32_t pva, pfoff;
	int any_live = 0;
	if (!foff)
		return 0;
	pcnt = tg_rs32(mv->data + foff + 0x00u);
	pva = tg_r32(mv->data + foff + 0x04u);
	if (pcnt <= 0 || !pva)
		return 0;
	pfoff = tg_va_to_foff(mv, pva, (uint32_t)pcnt * 84u);
	if (!pfoff)
		return 0;
	for (pi = 0; pi < pcnt; pi++)
	{
		uint32_t th = tg_r32(mv->data + pfoff + (uint32_t)pi * 84u + 0x30u);
		if (th != TGC_NULL_TAG_ID)
		{
			int32_t tidx = (int32_t)(th & 0xFFFFu);
			if (tidx >= 0 && tidx < mv->tag_count && !del_mask[tidx])
			{
				any_live = 1;
				break;
			}
		}
	}
	return !any_live;
}

static int tg_compute_closure(
	struct tg_map_view const *mv,
	int32_t const *roots,
	int root_count,
	uint8_t *out_del_mask,
	struct openforge_tag_gc_impact *out_impact)
{
	struct tg_graph g;
	uint8_t *is_root = NULL;
	uint8_t *prot_mask = NULL;
	uint8_t *reachable = NULL;
	int32_t *queue = NULL;
	int qh = 0, qt = 0, i, changed, prot_kept_direct = 0;
	int32_t bi;

	if (!mv || !out_del_mask || mv->tag_count <= 0)
		return 0;

	memset(out_del_mask, 0, (size_t)mv->tag_count);
	memset(&g, 0, sizeof(g));
	g.tag_count = mv->tag_count;
	g.out = (struct tg_edge_list *)calloc((size_t)mv->tag_count, sizeof(struct tg_edge_list));
	g.in = (struct tg_edge_list *)calloc((size_t)mv->tag_count, sizeof(struct tg_edge_list));
	is_root = (uint8_t *)calloc((size_t)mv->tag_count, 1u);
	prot_mask = (uint8_t *)calloc((size_t)mv->tag_count, 1u);
	reachable = (uint8_t *)calloc((size_t)mv->tag_count, 1u);
	queue = (int32_t *)malloc((size_t)mv->tag_count * sizeof(int32_t));
	if (!g.out || !g.in || !is_root || !prot_mask || !reachable || !queue)
	{
		free(is_root);
		free(prot_mask);
		free(reachable);
		free(queue);
		tg_graph_free(&g);
		return 0;
	}

	tg_walk_whole_map(mv, NULL, NULL, NULL, tg_graph_dep_cb, &g);

	/* Add live HaloScript constant tag_reference edges from scnr so GC closure never
	 * tombstones non-root dependencies referenced by compiled hs_syntax_data. */
	{
		uint32_t syn_sz = (uint32_t)tg_rs32(mv->data + mv->scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0u);
		uint32_t syn_va = tg_r32(mv->data + mv->scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
		uint32_t syn_foff = (syn_sz >= 0x38u && syn_va >= mv->base_va) ? tg_va_to_foff(mv, syn_va, syn_sz) : 0u;
		if (syn_foff && syn_sz >= 0x38u + 20u &&
			tg_r32(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, signature)) == 'd@t@' &&
			tg_rs16(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, size)) == 20)
		{
			int32_t max_nodes = tg_rs16(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, maximum_count));
			int32_t ni;
			if (max_nodes > 0 && 0x38u + (uint32_t)max_nodes * 20u <= syn_sz)
			{
				for (ni = 0; ni < max_nodes; ni++)
				{
					uint32_t no = syn_foff + 0x38u + (uint32_t)ni * 20u;
					uint16_t salt = tg_r16(mv->data + no + 0x00u);
					int16_t ntype = tg_rs16(mv->data + no + 0x04u);
					uint16_t flags = tg_r16(mv->data + no + 0x06u);
					uint32_t val = tg_r32(mv->data + no + (uint32_t)offsetof(struct hs_syntax_node, data));
					if (salt != 0 && (flags & 0x0001u) && !(flags & 0x0004u) && ntype >= 24 && ntype <= 31 && val != TGC_NULL_TAG_ID)
					{
						int32_t tidx = (int32_t)(val & 0xFFFFu);
						if (tidx >= 0 && tidx < mv->tag_count && !tg_entry_is_tombstone(mv, tidx))
						{
							uint32_t tid_actual = tg_r32(mv->data + tg_entry_foff(mv, tidx) + 0x0Cu);
							if (tid_actual == val && mv->scnr_index >= 0)
								tg_graph_dep_cb(mv->scnr_index, tidx, no + 0x0Cu, 0, &g);
						}
					}
				}
			}
		}
	}

	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t prim;
		char const *nm;
		if (tg_entry_is_tombstone(mv, i))
			continue;
		prim = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u);
		nm = tg_entry_name(mv, i);
		if (openforge_tag_gc_is_protected(prim, nm))
			prot_mask[i] = 1;
	}

	/* Protect globals (matg) critical root references (interface, player, first_person, falling_damage,
	 * and multiplayer non-vehicle globals) from accidental deletion in GC closure. */
	{
		int32_t matg_i;
		for (matg_i = 0; matg_i < mv->tag_count; matg_i++)
		{
			uint32_t mio = tg_entry_foff(mv, matg_i);
			uint32_t mdva = tg_r32(mv->data + mio + 0x14u);
			struct tag_schema_group const *mgrp;
			uint32_t mfoff;
			struct tag_schema_field const *mf;
			if (tg_entry_is_tombstone(mv, matg_i) || tg_r32(mv->data + mio + 0x00u) != 'matg')
				continue;
			mgrp = tg_schema_get('matg');
			if (!mgrp || !mgrp->definition || mgrp->definition->size <= 0)
				break;
			mfoff = tg_va_to_foff(mv, mdva, (uint32_t)mgrp->definition->size);
			if (!mfoff)
				break;
			for (mf = mgrp->definition->fields; mf->type != _tag_schema_terminator; mf++)
			{
				struct tag_schema_definition const *bdef = (struct tag_schema_definition const *)mf->definition;
				int is_crit;
				int is_mp;
				int32_t bcnt;
				uint32_t bva, bfoff;
				int32_t bi2;
				if (mf->type != _tag_schema_block || !mf->name || !bdef || !bdef->fields || bdef->size <= 0)
					continue;
				is_mp = (strcmp(mf->name, "multiplayer_information") == 0);
				is_crit = (is_mp ||
					strcmp(mf->name, "interface_tag_references") == 0 ||
					strcmp(mf->name, "player_information") == 0 ||
					strcmp(mf->name, "first_person_interface") == 0 ||
					strcmp(mf->name, "falling_damage") == 0);
				if (!is_crit)
					continue;
				bcnt = tg_rs32(mv->data + mfoff + (uint32_t)mf->offset + 0u);
				bva = tg_r32(mv->data + mfoff + (uint32_t)mf->offset + 4u);
				if (bcnt <= 0 || !bva)
					continue;
				bfoff = tg_va_to_foff(mv, bva, (uint32_t)bcnt * (uint32_t)bdef->size);
				if (!bfoff)
					continue;
				for (bi2 = 0; bi2 < bcnt; bi2++)
				{
					uint32_t eb = bfoff + (uint32_t)bi2 * (uint32_t)bdef->size;
					struct tag_schema_field const *sf;
					for (sf = bdef->fields; sf->type != _tag_schema_terminator; sf++)
					{
						if (is_mp && sf->name && strcmp(sf->name, "vehicles") == 0)
							continue;
						if (sf->type == _tag_schema_reference)
						{
							short cnt2 = (sf->count > 1) ? sf->count : 1;
							short ai2;
							for (ai2 = 0; ai2 < cnt2; ai2++)
							{
								uint32_t th = tg_r32(mv->data + eb + (uint32_t)sf->offset + (uint32_t)ai2 * 16u + 0x0Cu);
								if (th != TGC_NULL_TAG_ID)
								{
									int32_t tidx = (int32_t)(th & 0xFFFFu);
									if (tidx >= 0 && tidx < mv->tag_count && !tg_entry_is_tombstone(mv, tidx))
										prot_mask[tidx] = 1;
								}
							}
						}
					}
				}
			}
			break;
		}
	}

	/* Seed BFS with valid non-immortal, non-protected, non-tombstoned roots */
	for (i = 0; i < root_count; i++)
	{
		int32_t r = roots[i];
		uint32_t prim;
		if (r < 0 || r >= mv->tag_count)
			continue;
		if (tg_entry_is_tombstone(mv, r))
			continue;
		prim = tg_r32(mv->data + tg_entry_foff(mv, r) + 0x00u);
		if (tg_is_immortal_group(prim))
			continue;
		if (prot_mask[r])
		{
			reachable[r] = 1;
			prot_kept_direct++;
			continue;
		}
		if (!is_root[r])
		{
			is_root[r] = 1;
			reachable[r] = 1;
			out_del_mask[r] = 1;
			queue[qt++] = r;
		}
	}

	if (qt == 0)
	{
		if (prot_kept_direct > 0 && out_impact)
		{
			memset(out_impact, 0, sizeof(*out_impact));
			out_impact->valid = 1;
			out_impact->protected_kept_count = prot_kept_direct;
			out_impact->shared_tags_kept = prot_kept_direct;
			out_impact->map_tag_data_used_bytes = mv->tag_data_size;
			out_impact->map_largest_bsp_bytes = mv->largest_bsp_size;
			out_impact->map_tag_space_limit_bytes = mv->tag_space_limit;
			for (i = 0; i < root_count && out_impact->kept_preview_count < OF_TAG_GC_MAX_PREVIEW_ITEMS; i++)
			{
				int32_t r = roots[i];
				if (r >= 0 && r < mv->tag_count && prot_mask[r])
				{
					uint32_t prim = tg_r32(mv->data + tg_entry_foff(mv, r) + 0x00u);
					char const *nm = tg_entry_name(mv, r);
					struct openforge_tag_gc_item *kp = &out_impact->kept_preview[out_impact->kept_preview_count++];
					kp->group_tag = prim;
					snprintf(kp->tag_path, sizeof(kp->tag_path), "%s", nm ? nm : "");
					snprintf(kp->keeper_path, sizeof(kp->keeper_path), "PROTECTED (.ofproj)");
					kp->reclaim_bytes = 0u;
				}
			}
		}
		free(is_root);
		free(prot_mask);
		free(reachable);
		free(queue);
		tg_graph_free(&g);
		return (prot_kept_direct > 0) ? 1 : 0;
	}

	while (qh < qt)
	{
		int32_t u = queue[qh++];
		int ei;
		for (ei = 0; ei < g.out[u].count; ei++)
		{
			int32_t v = g.out[u].dst[ei];
			uint32_t vprim;
			if (v < 0 || v >= mv->tag_count || out_del_mask[v] || tg_entry_is_tombstone(mv, v))
				continue;
			vprim = tg_r32(mv->data + tg_entry_foff(mv, v) + 0x00u);
			if (tg_is_immortal_group(vprim) || prot_mask[v])
			{
				reachable[v] = 1;
				continue;
			}
			reachable[v] = 1;
			out_del_mask[v] = 1;
			queue[qt++] = v;
		}
	}

	/* Also include 'itmc' wrappers whose permutations ALL belong to the closure */
	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t prim;
		if (out_del_mask[i] || tg_entry_is_tombstone(mv, i))
			continue;
		prim = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u);
		if (prim == 'itmc' && tg_itmc_all_perms_deleted(mv, i, out_del_mask))
		{
			reachable[i] = 1;
			out_del_mask[i] = 1;
		}
	}

	/* Fixed-point pruning: keep any non-root tag referenced by any surviving live tag (or immortal root) */
	do
	{
		changed = 0;
		for (i = 0; i < mv->tag_count; i++)
		{
			int k, keep = 0;
			uint32_t prim;
			if (!out_del_mask[i] || is_root[i])
				continue;
			prim = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u);
			if (prim == 'itmc' && tg_itmc_all_perms_deleted(mv, i, out_del_mask))
				continue;
			for (k = 0; k < g.in[i].count; k++)
			{
				int32_t src = g.in[i].dst[k];
				if (src >= 0 && src < mv->tag_count && !out_del_mask[src] && !tg_entry_is_tombstone(mv, src))
				{
					/* Note: scnr palette/placements referencing root get cleaned, whereas scnr referencing
					   a dependency of root (e.g. a shared HUD/shader/scenery) keeps that dependency alive! */
					keep = 1;
					break;
				}
			}
			if (keep)
			{
				out_del_mask[i] = 0;
				changed = 1;
			}
		}
	} while (changed);

	if (out_impact)
	{
		/* Check starting equipment, matg refs, scenario placements, hs_syntax_data, and preview lists */
		{
			uint32_t syn_sz = (uint32_t)tg_rs32(mv->data + mv->scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0u);
			uint32_t syn_va = tg_r32(mv->data + mv->scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
			uint32_t syn_foff = (syn_sz >= 0x38u && syn_va >= mv->base_va) ? tg_va_to_foff(mv, syn_va, syn_sz) : 0u;
			uint8_t *live_claim = (uint8_t *)calloc(mv->tag_data_size, 1u);
			uint8_t *all_claim = (uint8_t *)calloc(mv->tag_data_size, 1u);
			int32_t matg_idx = -1;

			memset(out_impact, 0, sizeof(*out_impact));
			out_impact->valid = 1;
			out_impact->map_tag_data_used_bytes = mv->tag_data_size;
			out_impact->map_largest_bsp_bytes = mv->largest_bsp_size;
			out_impact->map_tag_space_limit_bytes = mv->tag_space_limit;

			for (i = 0; i < mv->tag_count; i++)
			{
				uint32_t p = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u);
				if (!tg_entry_is_tombstone(mv, i) && p == 'matg')
				{
					matg_idx = i;
					break;
				}
			}

			for (i = 0; i < mv->tag_count; i++)
			{
				uint32_t io = tg_entry_foff(mv, i);
				uint32_t prim = tg_r32(mv->data + io + 0x00u);
				uint32_t tag_bytes = 0u;
				char const *nm = tg_entry_name(mv, i);

				if (reachable[i] && !out_del_mask[i])
				{
					out_impact->shared_tags_kept++;
					if (prot_mask[i])
						out_impact->protected_kept_count++;
					if (out_impact->kept_preview_count < OF_TAG_GC_MAX_PREVIEW_ITEMS && nm)
					{
						struct openforge_tag_gc_item *kp = &out_impact->kept_preview[out_impact->kept_preview_count++];
						int k;
						kp->group_tag = prim;
						snprintf(kp->tag_path, sizeof(kp->tag_path), "%s", nm);
						kp->keeper_path[0] = '\0';
						kp->reclaim_bytes = 0u;
						if (prot_mask[i])
						{
							snprintf(kp->keeper_path, sizeof(kp->keeper_path), "PROTECTED (.ofproj)");
						}
						else
						{
							for (k = 0; k < g.in[i].count; k++)
							{
								int32_t src = g.in[i].dst[k];
								if (src >= 0 && src < mv->tag_count && !out_del_mask[src] && !tg_entry_is_tombstone(mv, src))
								{
									char const *knm = tg_entry_name(mv, src);
									if (knm)
										snprintf(kp->keeper_path, sizeof(kp->keeper_path), "%s", knm);
									break;
								}
							}
						}
					}
				}
				if (!out_del_mask[i])
					continue;

				out_impact->total_exclusive_tags++;
				if (prim == 'mod2' || prim == 'mode')
					out_impact->count_mod2++;
				else if (prim == 'bitm')
					out_impact->count_bitm++;
				else if (prim == 'snd!')
					out_impact->count_snd++;
				else if (prim == 'antr')
					out_impact->count_antr++;
				else
					out_impact->count_other++;

				/* Estimate raw media + model pool + animation reclamation cleanly */
				{
					uint32_t dva = tg_r32(mv->data + io + 0x14u);
					uint32_t is_ext = tg_r32(mv->data + io + 0x18u);
					if (prim == 'bitm' && !is_ext)
					{
						uint32_t bf = tg_va_to_foff(mv, dva, 0x6Cu);
						if (bf)
						{
							int32_t bd_cnt = tg_rs32(mv->data + bf + 0x60u);
							uint32_t bd_va = tg_r32(mv->data + bf + 0x64u);
							uint32_t bd_arr = (bd_cnt > 0) ? tg_va_to_foff(mv, bd_va, (uint32_t)bd_cnt * 48u) : 0u;
							for (bi = 0; bi < bd_cnt && bd_arr; bi++)
							{
								uint16_t flg = tg_r16(mv->data + bd_arr + (uint32_t)bi * 48u + 0x0Eu);
								uint32_t psz = tg_r32(mv->data + bd_arr + (uint32_t)bi * 48u + 0x1Cu);
								if (!(flg & 0x0100u))
								{
									out_impact->reclaim_raw_bytes += psz;
									out_impact->reclaim_bitm_bytes += psz;
									tag_bytes += psz;
								}
							}
						}
					}
					else if (prim == 'snd!' && !is_ext)
					{
						uint32_t sf = tg_va_to_foff(mv, dva, 0xA4u);
						if (sf)
						{
							int32_t pr_cnt = tg_rs32(mv->data + sf + 0x98u);
							uint32_t pr_va = tg_r32(mv->data + sf + 0x9Cu);
							uint32_t pr_arr = (pr_cnt > 0) ? tg_va_to_foff(mv, pr_va, (uint32_t)pr_cnt * 72u) : 0u;
							for (bi = 0; bi < pr_cnt && pr_arr; bi++)
							{
								uint32_t pr = pr_arr + (uint32_t)bi * 72u;
								int32_t pm_cnt = tg_rs32(mv->data + pr + 0x3Cu);
								uint32_t pm_va = tg_r32(mv->data + pr + 0x40u);
								uint32_t pm_arr = (pm_cnt > 0) ? tg_va_to_foff(mv, pm_va, (uint32_t)pm_cnt * 124u) : 0u;
								int32_t pm_i;
								for (pm_i = 0; pm_i < pm_cnt && pm_arr; pm_i++)
								{
									uint32_t pm = pm_arr + (uint32_t)pm_i * 124u;
									uint32_t ssz = tg_r32(mv->data + pm + 0x40u);
									uint32_t efl = tg_r32(mv->data + pm + 0x44u);
									if (!(efl & 1u))
									{
										out_impact->reclaim_raw_bytes += ssz;
										out_impact->reclaim_snd_bytes += ssz;
										tag_bytes += ssz;
									}
								}
							}
						}
					}
					else if (prim == 'antr')
					{
						uint32_t af = tg_va_to_foff(mv, dva, 128u);
						if (af)
						{
							int32_t an_cnt = tg_rs32(mv->data + af + 0x74u);
							uint32_t an_va = tg_r32(mv->data + af + 0x78u);
							uint32_t an_arr = (an_cnt > 0) ? tg_va_to_foff(mv, an_va, (uint32_t)an_cnt * 180u) : 0u;
							int32_t ai;
							for (ai = 0; ai < an_cnt && an_arr; ai++)
							{
								uint32_t ao = an_arr + (uint32_t)ai * 180u;
								uint32_t fd0 = tg_r32(mv->data + ao + 128u);
								uint32_t fd1 = tg_r32(mv->data + ao + 156u);
								uint32_t ab = fd0 + fd1 + 180u;
								out_impact->reclaim_antr_bytes += ab;
								tag_bytes += ab;
							}
						}
					}
					else if ((prim == 'mod2' || prim == 'mode') && mv->model_data_size > 0)
					{
						uint32_t mf = tg_va_to_foff(mv, dva, 0xE8u);
						if (mf)
						{
							int32_t gc = tg_rs32(mv->data + mf + 0xD0u);
							uint32_t gva = tg_r32(mv->data + mf + 0xD4u);
							uint32_t garr = (gc > 0) ? tg_va_to_foff(mv, gva, (uint32_t)gc * 48u) : 0u;
							int32_t gi;
							for (gi = 0; gi < gc && garr; gi++)
							{
								uint32_t gf = garr + (uint32_t)gi * 48u;
								int32_t pc = tg_rs32(mv->data + gf + 36u);
								uint32_t pva = tg_r32(mv->data + gf + 40u);
								uint32_t pstride = (prim == 'mod2') ? 132u : 104u;
								uint32_t parr = (pc > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pc * pstride) : 0u;
								int32_t pi;
								for (pi = 0; pi < pc && parr; pi++)
								{
									uint32_t pf = parr + (uint32_t)pi * pstride;
									int32_t tcnt = tg_rs32(mv->data + pf + 72u);
									int16_t vtype = tg_rs16(mv->data + pf + 84u);
									int32_t vcnt = tg_rs32(mv->data + pf + 88u);
									uint32_t vs = (prim == 'mod2' || vtype != 5) ? 68u : 32u;
									uint32_t mb = 0u;
									if (vcnt > 0)
										mb += (uint32_t)vcnt * vs;
									if (tcnt > 0)
										mb += (uint32_t)(tcnt + 2) * 2u;
									out_impact->reclaim_model_bytes += mb;
									tag_bytes += mb;
								}
							}
						}
					}
				}

				if (out_impact->excl_preview_count < OF_TAG_GC_MAX_PREVIEW_ITEMS && nm)
				{
					struct openforge_tag_gc_item *ep = &out_impact->excl_preview[out_impact->excl_preview_count++];
					ep->group_tag = prim;
					snprintf(ep->tag_path, sizeof(ep->tag_path), "%s", nm);
					ep->keeper_path[0] = '\0';
					ep->reclaim_bytes = tag_bytes;
				}

				if (is_root[i] && matg_idx >= 0)
				{
					int k;
					for (k = 0; k < g.in[i].count; k++)
					{
						if (g.in[i].dst[k] == matg_idx)
						{
							out_impact->used_by_matg++;
							break;
						}
					}
				}
			}

			/* Check scenario_starting_equipment references to deleted weapons/itmc */
			{
				uint32_t se_off = (uint32_t)offsetof(struct scenario, scenario_starting_equipment);
				int32_t se_cnt = tg_rs32(mv->data + mv->scnr_foff + se_off + 0u);
				uint32_t se_va = tg_r32(mv->data + mv->scnr_foff + se_off + 4u);
				uint32_t se_stride = (uint32_t)sizeof(struct scenario_starting_equipment);
				uint32_t se_foff = (se_cnt > 0) ? tg_va_to_foff(mv, se_va, (uint32_t)se_cnt * se_stride) : 0u;
				int32_t si;
				if (se_foff)
				{
					for (si = 0; si < se_cnt; si++)
					{
						int slot;
						uint32_t row_f = se_foff + (uint32_t)si * se_stride + (uint32_t)offsetof(struct scenario_starting_equipment, item_collection);
						for (slot = 0; slot < 6; slot++)
						{
							uint32_t th = tg_r32(mv->data + row_f + (uint32_t)slot * 16u + 0x0Cu);
							int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
							if (tidx >= 0 && tidx < mv->tag_count && out_del_mask[tidx])
								out_impact->used_by_starting_equip++;
						}
					}
				}
			}

			/* Check scnr palettes + netgame_equipment referencing any deleted root */
			{
				static uint32_t const s_pal_offs[9] = {
					(uint32_t)offsetof(struct scenario, scenery_palette),
					(uint32_t)offsetof(struct scenario, biped_palette),
					(uint32_t)offsetof(struct scenario, vehicle_palette),
					(uint32_t)offsetof(struct scenario, equipment_palette),
					(uint32_t)offsetof(struct scenario, weapon_palette),
					(uint32_t)offsetof(struct scenario, machine_palette),
					(uint32_t)offsetof(struct scenario, control_palette),
					(uint32_t)offsetof(struct scenario, light_fixtures_palette),
					(uint32_t)offsetof(struct scenario, sound_scenery_palette)
				};
				static uint32_t const s_blk_offs[9] = {
					(uint32_t)offsetof(struct scenario, scenery),
					(uint32_t)offsetof(struct scenario, bipeds),
					(uint32_t)offsetof(struct scenario, vehicles),
					(uint32_t)offsetof(struct scenario, equipment),
					(uint32_t)offsetof(struct scenario, weapons),
					(uint32_t)offsetof(struct scenario, machines),
					(uint32_t)offsetof(struct scenario, controls),
					(uint32_t)offsetof(struct scenario, light_fixtures),
					(uint32_t)offsetof(struct scenario, sound_scenery)
				};
				static uint32_t const s_blk_strides[9] = { 72u, 120u, 120u, 40u, 92u, 64u, 64u, 88u, 40u };
				int pi_t;
				uint32_t ne_off = (uint32_t)offsetof(struct scenario, netgame_equipment);
				int32_t ne_cnt = tg_rs32(mv->data + mv->scnr_foff + ne_off + 0u);
				uint32_t ne_va = tg_r32(mv->data + mv->scnr_foff + ne_off + 4u);
				uint32_t ne_foff = (ne_cnt > 0) ? tg_va_to_foff(mv, ne_va, (uint32_t)ne_cnt * 144u) : 0u;
				for (pi_t = 0; pi_t < 9; pi_t++)
				{
					int32_t pcnt = tg_rs32(mv->data + mv->scnr_foff + s_pal_offs[pi_t] + 0u);
					uint32_t pva = tg_r32(mv->data + mv->scnr_foff + s_pal_offs[pi_t] + 4u);
					uint32_t pfoff = (pcnt > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pcnt * 48u) : 0u;
					int32_t bcnt = tg_rs32(mv->data + mv->scnr_foff + s_blk_offs[pi_t] + 0u);
					uint32_t bva = tg_r32(mv->data + mv->scnr_foff + s_blk_offs[pi_t] + 4u);
					uint32_t bfoff = (bcnt > 0) ? tg_va_to_foff(mv, bva, (uint32_t)bcnt * s_blk_strides[pi_t]) : 0u;
					int32_t pi, bi2;
					if (!pfoff)
						continue;
					for (pi = 0; pi < pcnt; pi++)
					{
						uint32_t th = tg_r32(mv->data + pfoff + (uint32_t)pi * 48u + 0x0Cu);
						int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
						if (tidx >= 0 && tidx < mv->tag_count && out_del_mask[tidx] && bfoff)
						{
							for (bi2 = 0; bi2 < bcnt; bi2++)
							{
								int16_t type_idx = tg_rs16(mv->data + bfoff + (uint32_t)bi2 * s_blk_strides[pi_t] + 0u);
								if (type_idx == pi)
									out_impact->used_by_placements++;
							}
						}
					}
				}
				if (ne_foff)
				{
					int32_t ni;
					for (ni = 0; ni < ne_cnt; ni++)
					{
						uint32_t th = tg_r32(mv->data + ne_foff + (uint32_t)ni * 144u + 0x5Cu);
						int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
						if (tidx >= 0 && tidx < mv->tag_count && out_del_mask[tidx])
							out_impact->used_by_placements++;
					}
				}
			}

			/* Exact reclaimable tag-data bytes estimate = bytes claimed by deleted minus live */
			if (live_claim && all_claim)
			{
				uint32_t u, diff = 0;
				tg_walk_whole_map(mv, NULL, all_claim, NULL, NULL, NULL);
				tg_walk_whole_map(mv, out_del_mask, live_claim, NULL, NULL, NULL);
				for (u = 0; u < mv->tag_data_size; u++)
				{
					if (all_claim[u] && !live_claim[u])
						diff++;
				}
				out_impact->reclaim_tag_bytes = diff;
			}
			free(live_claim);
			free(all_claim);

			/* Check hs_syntax_data nodes for literal TagID references to deleted slots */
			if (syn_foff && syn_sz >= 0x38u + 20u &&
				tg_r32(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, signature)) == 'd@t@' &&
				tg_rs16(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, size)) == 20)
			{
				int32_t max_nodes = tg_rs16(mv->data + syn_foff + (uint32_t)offsetof(struct data_array, maximum_count));
				int32_t ni;
				if (max_nodes > 0 && 0x38u + (uint32_t)max_nodes * 20u <= syn_sz)
				{
					for (ni = 0; ni < max_nodes; ni++)
					{
						uint32_t no = syn_foff + 0x38u + (uint32_t)ni * 20u;
						uint16_t salt = tg_r16(mv->data + no + 0x00u);
						int16_t ntype = tg_rs16(mv->data + no + 0x04u);
						uint16_t flags = tg_r16(mv->data + no + 0x06u);
						uint32_t val = tg_r32(mv->data + no + (uint32_t)offsetof(struct hs_syntax_node, data));
						if (salt != 0 && (flags & 0x0001u) && !(flags & 0x0004u) && ntype >= 24 && ntype <= 31 && val != TGC_NULL_TAG_ID)
						{
							int32_t tidx = (int32_t)(val & 0xFFFFu);
							if (tidx >= 0 && tidx < mv->tag_count && out_del_mask[tidx])
							{
								uint32_t tid_actual = tg_r32(mv->data + tg_entry_foff(mv, tidx) + 0x0Cu);
								if (tid_actual == val)
									out_impact->script_warning_count++;
							}
						}
					}
				}
			}
		}
	}

	free(is_root);
	free(prot_mask);
	free(reachable);
	free(queue);
	tg_graph_free(&g);
	return 1;
}

int openforge_tag_gc_analyze_roots_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t const *root_indices,
	int root_count,
	struct openforge_tag_gc_impact *out_impact,
	uint16_t *out_exclusive_indices,
	int max_exclusive_indices)
{
	struct tg_map_view mv;
	uint8_t *del_mask;
	int ok, i, w = 0;

	if (out_impact) memset(out_impact, 0, sizeof(*out_impact));
	if (!map_buf || map_size < 0x828u || !root_indices || root_count <= 0)
		return 0;
	if (!tg_parse_map_view((uint8_t *)map_buf, map_size, &mv, NULL, 0))
		return 0;

	del_mask = (uint8_t *)calloc((size_t)mv.tag_count, 1u);
	if (!del_mask)
		return 0;
	ok = tg_compute_closure(&mv, root_indices, root_count, del_mask, out_impact);
	if (ok && out_exclusive_indices && max_exclusive_indices > 0)
	{
		for (i = 0; i < mv.tag_count && w < max_exclusive_indices; i++)
		{
			if (del_mask[i])
				out_exclusive_indices[w++] = (uint16_t)i;
		}
	}
	free(del_mask);
	return ok;
}

int openforge_tag_gc_analyze_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t target_tag_index,
	struct openforge_tag_gc_impact *out_impact,
	uint16_t *out_exclusive_indices,
	int max_exclusive_indices)
{
	return openforge_tag_gc_analyze_roots_buffer(
		map_buf, map_size, &target_tag_index, 1,
		out_impact, out_exclusive_indices, max_exclusive_indices);
}

static int tg_is_engine_ui_keep(uint32_t prim, char const *path)
{
	if (tg_is_immortal_group(prim))
		return 1;
	if (prim == 'hudg' || prim == 'DeLa' || prim == 'tagc' || prim == 'font' ||
		prim == 'ustr' || prim == 'hmt ' || prim == 'unic' || prim == 'Soul')
		return 1;
	if (path && (
		_strnicmp(path, "ui\\", 3) == 0 ||
		_strnicmp(path, "rasterizer\\", 11) == 0 ||
		_strnicmp(path, "globals\\", 8) == 0 ||
		_strnicmp(path, "sound\\sfx\\ui\\", 13) == 0))
		return 1;
	return 0;
}

int openforge_tag_gc_find_orphans_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint16_t *out_orphan_indices,
	int max_orphans)
{
	struct tg_map_view mv;
	struct tg_graph g;
	uint8_t *visited = NULL;
	int32_t *queue = NULL;
	int qh = 0, qt = 0, orphan_count = 0;
	int32_t i;

	if (!map_buf || map_size < 0x828u)
		return 0;
	if (!tg_parse_map_view((uint8_t *)map_buf, map_size, &mv, NULL, 0))
		return 0;

	memset(&g, 0, sizeof(g));
	g.tag_count = mv.tag_count;
	g.out = (struct tg_edge_list *)calloc((size_t)mv.tag_count, sizeof(struct tg_edge_list));
	g.in = (struct tg_edge_list *)calloc((size_t)mv.tag_count, sizeof(struct tg_edge_list));
	visited = (uint8_t *)calloc((size_t)mv.tag_count, 1u);
	queue = (int32_t *)malloc((size_t)mv.tag_count * sizeof(int32_t));
	if (!g.out || !g.in || !visited || !queue)
	{
		free(visited);
		free(queue);
		tg_graph_free(&g);
		return 0;
	}

	tg_walk_whole_map(&mv, NULL, NULL, NULL, tg_graph_dep_cb, &g);

	/* Seed BFS from scnr, sbsp, matg, UI collections/widgets, and globals paths */
	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t prim;
		char const *nm;
		if (tg_entry_is_tombstone(&mv, i))
			continue;
		prim = tg_r32(mv.data + tg_entry_foff(&mv, i) + 0x00u);
		nm = tg_entry_name(&mv, i);
		if (tg_is_engine_ui_keep(prim, nm) || openforge_tag_gc_is_protected(prim, nm))
		{
			visited[i] = 1;
			queue[qt++] = i;
		}
	}

	/* Seed from hs_syntax_data literal TagID references */
	{
		int32_t syn_sz = tg_rs32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0u);
		uint32_t syn_va = tg_r32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
		uint32_t syn_foff = (syn_sz >= 0x38 && syn_va >= mv.base_va) ? tg_va_to_foff(&mv, syn_va, (uint32_t)syn_sz) : 0u;
		if (syn_foff && (uint32_t)syn_sz >= 0x38u + 20u &&
			tg_r32(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, signature)) == 'd@t@' &&
			tg_rs16(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, size)) == 20)
		{
			int32_t max_nodes = tg_rs16(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, maximum_count));
			int32_t ni;
			if (max_nodes > 0 && 0x38u + (uint32_t)max_nodes * 20u <= (uint32_t)syn_sz)
			{
				for (ni = 0; ni < max_nodes; ni++)
				{
					uint32_t no = syn_foff + 0x38u + (uint32_t)ni * 20u;
					uint16_t salt = tg_r16(mv.data + no + 0x00u);
					int16_t ntype = tg_rs16(mv.data + no + 0x04u);
					uint16_t flags = tg_r16(mv.data + no + 0x06u);
					uint32_t val = tg_r32(mv.data + no + (uint32_t)offsetof(struct hs_syntax_node, data));
					if (salt != 0 && (flags & 0x0001u) && !(flags & 0x0004u) && ntype >= 24 && ntype <= 31 && val != TGC_NULL_TAG_ID)
					{
						int32_t tidx = (int32_t)(val & 0xFFFFu);
						if (tidx >= 0 && tidx < mv.tag_count && !visited[tidx] && !tg_entry_is_tombstone(&mv, tidx))
						{
							uint32_t tid_actual = tg_r32(mv.data + tg_entry_foff(&mv, tidx) + 0x0Cu);
							if (tid_actual == val)
							{
								visited[tidx] = 1;
								queue[qt++] = tidx;
							}
						}
					}
				}
			}
		}
	}

	while (qh < qt)
	{
		int32_t u = queue[qh++];
		int ei;
		for (ei = 0; ei < g.out[u].count; ei++)
		{
			int32_t v = g.out[u].dst[ei];
			if (v >= 0 && v < mv.tag_count && !visited[v] && !tg_entry_is_tombstone(&mv, v))
			{
				visited[v] = 1;
				queue[qt++] = v;
			}
		}
	}

	for (i = 0; i < mv.tag_count; i++)
	{
		if (tg_entry_is_tombstone(&mv, i) || visited[i])
			continue;
		if (out_orphan_indices && orphan_count < max_orphans)
			out_orphan_indices[orphan_count] = (uint16_t)i;
		orphan_count++;
	}

	free(visited);
	free(queue);
	tg_graph_free(&g);
	return orphan_count;
}

/* ---------- Dry-Run JSON / CSV Impact Report Exporter */

static void tg_json_write_str(FILE *f, char const *s)
{
	fputc('"', f);
	if (s)
	{
		for (; *s; s++)
		{
			unsigned char c = (unsigned char)*s;
			if (c == '"' || c == '\\')
			{
				fputc('\\', f);
				fputc((int)c, f);
			}
			else if (c < 0x20u)
			{
				fprintf(f, "\\u%04x", (unsigned)c);
			}
			else
			{
				fputc((int)c, f);
			}
		}
	}
	fputc('"', f);
}

static void tg_fmt_4cc(uint32_t g, char out5[5])
{
	out5[0] = (char)((g >> 24) & 0xFFu);
	out5[1] = (char)((g >> 16) & 0xFFu);
	out5[2] = (char)((g >> 8) & 0xFFu);
	out5[3] = (char)(g & 0xFFu);
	out5[4] = '\0';
}

static void tg_csv_write_str(FILE *f, char const *s)
{
	fputc('"', f);
	if (s)
	{
		for (; *s; s++)
		{
			unsigned char ch = (unsigned char)*s;
			if (ch == '"') fprintf(f, "\"\"");
			else if (ch == '\r' || ch == '\n') fputc(' ', f);
			else fputc((int)ch, f);
		}
	}
	fputc('"', f);
}

int openforge_tag_gc_export_report_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t const *root_indices,
	int root_count,
	char const *out_path,
	int format_json,
	char *err,
	size_t err_cap)
{
	struct openforge_tag_gc_impact imp;
	struct tg_map_view mv;
	uint8_t *del_mask = NULL;
	FILE *f;
	int i;
	int32_t ti;
	uint32_t total_reclaim;

	if (err && err_cap > 0) err[0] = '\0';
	if (!map_buf || map_size < 0x828u || !out_path || !out_path[0])
	{
		if (err) snprintf(err, err_cap, "invalid export arguments");
		return 0;
	}
	memset(&imp, 0, sizeof(imp));
	if (!tg_parse_map_view((uint8_t *)map_buf, map_size, &mv, err, err_cap))
		return 0;
	if (root_indices && root_count > 0 && mv.tag_count > 0)
	{
		del_mask = (uint8_t *)calloc((size_t)mv.tag_count, 1u);
		if (!del_mask)
		{
			if (err) snprintf(err, err_cap, "out of memory");
			return 0;
		}
		if (!tg_compute_closure(&mv, root_indices, root_count, del_mask, &imp))
		{
			free(del_mask);
			if (err) snprintf(err, err_cap, "GC analysis failed for roots");
			return 0;
		}
	}
	else
	{
		imp.valid = 1;
		imp.map_tag_data_used_bytes = mv.tag_data_size;
		imp.map_largest_bsp_bytes = mv.largest_bsp_size;
		imp.map_tag_space_limit_bytes = mv.tag_space_limit;
	}

	_mkdir("OpenForge");
	_mkdir("OpenForge\\exports");
	f = fopen(out_path, "wb");
	if (!f)
	{
		free(del_mask);
		if (err) snprintf(err, err_cap, "cannot create %s", out_path);
		return 0;
	}

	total_reclaim = imp.reclaim_raw_bytes + imp.reclaim_tag_bytes + imp.reclaim_model_bytes;
	if (format_json)
	{
		int first = 1;
		fprintf(f, "{\n");
		fprintf(f, "  \"budget\": {\n");
		fprintf(f, "    \"tag_data_used_bytes\": %lu,\n", (unsigned long)imp.map_tag_data_used_bytes);
		fprintf(f, "    \"largest_bsp_bytes\": %lu,\n", (unsigned long)imp.map_largest_bsp_bytes);
		fprintf(f, "    \"tag_space_limit_bytes\": %lu,\n", (unsigned long)imp.map_tag_space_limit_bytes);
		fprintf(f, "    \"reclaim_total_bytes\": %lu,\n", (unsigned long)total_reclaim);
		fprintf(f, "    \"reclaim_tag_bytes\": %lu,\n", (unsigned long)imp.reclaim_tag_bytes);
		fprintf(f, "    \"reclaim_raw_bytes\": %lu,\n", (unsigned long)imp.reclaim_raw_bytes);
		fprintf(f, "    \"reclaim_model_bytes\": %lu,\n", (unsigned long)imp.reclaim_model_bytes);
		fprintf(f, "    \"reclaim_bitm_bytes\": %lu,\n", (unsigned long)imp.reclaim_bitm_bytes);
		fprintf(f, "    \"reclaim_snd_bytes\": %lu,\n", (unsigned long)imp.reclaim_snd_bytes);
		fprintf(f, "    \"reclaim_antr_bytes\": %lu\n", (unsigned long)imp.reclaim_antr_bytes);
		fprintf(f, "  },\n");
		fprintf(f, "  \"counts\": {\n");
		fprintf(f, "    \"exclusive_tags\": %d,\n", imp.total_exclusive_tags);
		fprintf(f, "    \"mod2\": %d,\n", imp.count_mod2);
		fprintf(f, "    \"bitm\": %d,\n", imp.count_bitm);
		fprintf(f, "    \"snd\": %d,\n", imp.count_snd);
		fprintf(f, "    \"antr\": %d,\n", imp.count_antr);
		fprintf(f, "    \"other\": %d,\n", imp.count_other);
		fprintf(f, "    \"shared_kept\": %d,\n", imp.shared_tags_kept);
		fprintf(f, "    \"protected_kept\": %d,\n", imp.protected_kept_count);
		fprintf(f, "    \"script_warnings\": %d,\n", imp.script_warning_count);
		fprintf(f, "    \"starting_equip_refs\": %d,\n", imp.used_by_starting_equip);
		fprintf(f, "    \"matg_refs\": %d,\n", imp.used_by_matg);
		fprintf(f, "    \"placement_refs\": %d\n", imp.used_by_placements);
		fprintf(f, "  },\n");
		fprintf(f, "  \"protected_patterns\": [\n");
		for (i = 0; i < s_protect_count; i++)
		{
			char g5[5];
			if (!s_protect[i].active) continue;
			if (s_protect[i].group_tag) tg_fmt_4cc(s_protect[i].group_tag, g5);
			else snprintf(g5, sizeof(g5), "*");
			if (!first) fprintf(f, ",\n");
			fprintf(f, "    {\"group\": ");
			tg_json_write_str(f, g5);
			fprintf(f, ", \"pattern\": ");
			tg_json_write_str(f, s_protect[i].pattern);
			fprintf(f, "}");
			first = 0;
		}
		fprintf(f, "\n  ],\n");
		fprintf(f, "  \"exclusive_purge_preview\": [\n");
		first = 1;
		if (del_mask)
		{
			for (ti = 0; ti < mv.tag_count; ti++)
			{
				char g5[5];
				uint32_t prim;
				char const *nm;
				if (!del_mask[ti]) continue;
				prim = tg_r32(mv.data + tg_entry_foff(&mv, ti) + 0x00u);
				nm = tg_entry_name(&mv, ti);
				tg_fmt_4cc(prim, g5);
				if (!first) fprintf(f, ",\n");
				fprintf(f, "    {\"group\": ");
				tg_json_write_str(f, g5);
				fprintf(f, ", \"path\": ");
				tg_json_write_str(f, nm ? nm : "");
				fprintf(f, "}");
				first = 0;
			}
		}
		fprintf(f, "\n  ],\n");
		fprintf(f, "  \"kept_safe_preview\": [\n");
		for (i = 0; i < imp.kept_preview_count; i++)
		{
			char g5[5];
			tg_fmt_4cc(imp.kept_preview[i].group_tag, g5);
			fprintf(f, "    {\"group\": ");
			tg_json_write_str(f, g5);
			fprintf(f, ", \"path\": ");
			tg_json_write_str(f, imp.kept_preview[i].tag_path);
			fprintf(f, ", \"reason\": ");
			tg_json_write_str(f, imp.kept_preview[i].keeper_path);
			fprintf(f, "}%s\n", (i + 1 < imp.kept_preview_count) ? "," : "");
		}
		fprintf(f, "  ]\n");
		fprintf(f, "}\n");
	}
	else
	{
		fprintf(f, "section,group,tag_path,reclaim_bytes,reason\r\n");
		fprintf(f, "BUDGET,tag_used,,%lu,largest_bsp=%lu;limit=%lu;reclaim_total=%lu\r\n",
			(unsigned long)imp.map_tag_data_used_bytes,
			(unsigned long)imp.map_largest_bsp_bytes,
			(unsigned long)imp.map_tag_space_limit_bytes,
			(unsigned long)total_reclaim);
		if (del_mask)
		{
			for (ti = 0; ti < mv.tag_count; ti++)
			{
				char g5[5];
				uint32_t prim;
				char const *nm;
				if (!del_mask[ti]) continue;
				prim = tg_r32(mv.data + tg_entry_foff(&mv, ti) + 0x00u);
				nm = tg_entry_name(&mv, ti);
				tg_fmt_4cc(prim, g5);
				fprintf(f, "PURGE,%s,", g5);
				tg_csv_write_str(f, nm ? nm : "");
				fprintf(f, ",0,exclusive\r\n");
			}
		}
		for (i = 0; i < imp.kept_preview_count; i++)
		{
			char g5[5];
			tg_fmt_4cc(imp.kept_preview[i].group_tag, g5);
			fprintf(f, "KEPT,%s,", g5);
			tg_csv_write_str(f, imp.kept_preview[i].tag_path);
			fprintf(f, ",0,");
			tg_csv_write_str(f, imp.kept_preview[i].keeper_path);
			fprintf(f, "\r\n");
		}
	}
	fclose(f);
	free(del_mask);
	return 1;
}

/* ---------- Live Map Cache for [F9] Real-Time Impact Readouts */

static struct
{
	int ready;
	char map_key[256];
	char source_file[560];
	uint32_t source_fmt;
	uint8_t *buf;
	uint32_t size;
} s_live_view;

void openforge_tag_gc_invalidate_live_cache(void)
{
	free(s_live_view.buf);
	memset(&s_live_view, 0, sizeof(s_live_view));
}

static int tg_ensure_live_buffer(void)
{
	char const *cur_name = main_get_map_name();
	char const *ce_loaded = custom_edition_cache_loaded_path();
	char const *mcc_lvl = mcc_cache_level_name();
	char resolved[560] = "";
	uint8_t *raw = NULL;
	uint32_t raw_sz = 0;
	int32_t ver;

	if (!cur_name || !cur_name[0])
		return 0;
	if (s_live_view.ready && s_live_view.buf && _stricmp(s_live_view.map_key, cur_name) == 0)
		return 1;

	openforge_tag_gc_invalidate_live_cache();

	if (ce_loaded && ce_loaded[0])
	{
		snprintf(resolved, sizeof(resolved), "%s", ce_loaded);
	}
	else if (mcc_lvl && mcc_lvl[0])
	{
		if (!mcc_package_map_path(mcc_lvl, resolved))
			resolved[0] = '\0';
		if (!resolved[0] && !custom_edition_map_file_path(cur_name, resolved))
			resolved[0] = '\0';
	}
	else
	{
		char const *slash = strrchr(cur_name, '\\');
		char const *fslash = strrchr(cur_name, '/');
		char const *leaf = (slash && fslash) ? ((slash > fslash) ? slash + 1 : fslash + 1) :
			(slash ? slash + 1 : (fslash ? fslash + 1 : cur_name));
		snprintf(resolved, sizeof(resolved), "maps/%s.map", leaf);
		if (!tg_read_file(resolved, &raw, &raw_sz))
			custom_edition_map_file_path(leaf, resolved);
	}

	if (!raw && (!resolved[0] || !tg_read_file(resolved, &raw, &raw_sz)))
		return 0;

	if (raw_sz < 0x800u || tg_r32(raw) != TGC_HEAD_MAGIC)
	{
		free(raw);
		return 0;
	}
	ver = tg_rs32(raw + 0x04u);
	if (ver == CACHE_FILE_VERSION_XBOX)
	{
		uint8_t *ce_b = NULL;
		uint32_t ce_sz = 0;
		char dummy[128] = "";
		if (!openforge_transcode_xbox_v5_to_ce_v609(raw, raw_sz, &ce_b, &ce_sz, dummy, sizeof(dummy)))
		{
			free(raw);
			return 0;
		}
		free(raw);
		s_live_view.buf = ce_b;
		s_live_view.size = ce_sz;
	}
	else if (ver == 609 || ver == 13)
	{
		if (ver == 609 && tg_r32(raw + 0x1FCu) == 0x464C4731u)
		{
			uint32_t pst = tg_r32(raw + 0x1E4u);
			uint32_t tend = tg_r32(raw + 0x10u) + tg_r32(raw + 0x14u);
			if (pst >= tend && pst < raw_sz)
				raw_sz = pst;
		}
		s_live_view.buf = raw;
		s_live_view.size = raw_sz;
	}
	else
	{
		free(raw);
		return 0;
	}

	snprintf(s_live_view.map_key, sizeof(s_live_view.map_key), "%s", cur_name);
	snprintf(s_live_view.source_file, sizeof(s_live_view.source_file), "%s", resolved);
	s_live_view.source_fmt = (ver == CACHE_FILE_VERSION_XBOX) ? 1u : ((ver == 13) ? 3u : 2u);
	s_live_view.ready = 1;
	return 1;
}

static int tg_is_browsable_map_group(uint32_t g)
{
	return (g == 'vehi' || g == 'scen' || g == 'weap' || g == 'eqip' || g == 'proj' ||
		g == 'bipd' || g == 'actv' || g == 'mach' || g == 'ctrl' || g == 'lifi' ||
		g == 'ligh' || g == 'sky ' || g == 'rain' || g == 'wind' ||
		g == 'senv' || g == 'schi' || g == 'scex' || g == 'soso' || g == 'sgla' ||
		g == 'smet' || g == 'sotr' || g == 'lsnd' || g == 'ssce' || g == 'effe');
}

int openforge_tag_gc_live_list(
	struct openforge_live_map_tag *out_items,
	int max_items,
	char *out_source_file,
	size_t src_cap,
	uint32_t *out_source_fmt)
{
	struct tg_map_view mv;
	int32_t i;
	int written = 0;

	if (out_source_file && src_cap > 0) out_source_file[0] = '\0';
	if (out_source_fmt) *out_source_fmt = 0u;
	if (!tg_ensure_live_buffer())
		return 0;
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, NULL, 0))
		return 0;
	if (out_source_file && src_cap > 0)
		snprintf(out_source_file, src_cap, "%s", s_live_view.source_file);
	if (out_source_fmt)
		*out_source_fmt = s_live_view.source_fmt;

	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t io = tg_entry_foff(&mv, i);
		uint32_t prim = tg_r32(mv.data + io + 0x00u);
		uint32_t tid = tg_r32(mv.data + io + 0x0Cu);
		char const *nm = tg_entry_name(&mv, i);
		if (!nm || !nm[0] || tg_entry_is_tombstone(&mv, i))
			continue;
		if (!tg_is_browsable_map_group(prim))
			continue;
		if (out_items && written < max_items)
		{
			out_items[written].group_tag = prim;
			out_items[written].tag_id = tid;
			snprintf(out_items[written].tag_path, sizeof(out_items[written].tag_path), "%s", nm);
			written++;
		}
	}
	return written;
}

int openforge_tag_gc_live_budget(
	uint32_t *out_used_bytes,
	uint32_t *out_bsp_bytes,
	uint32_t *out_limit_bytes,
	int *out_live_tags,
	int *out_tombstones)
{
	struct tg_map_view mv;
	int32_t i;
	int live_cnt = 0, tomb_cnt = 0;

	if (!tg_ensure_live_buffer())
		return 0;
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, NULL, 0))
		return 0;
	for (i = 0; i < mv.tag_count; i++)
	{
		if (tg_entry_is_tombstone(&mv, i))
			tomb_cnt++;
		else
			live_cnt++;
	}
	if (out_used_bytes) *out_used_bytes = mv.tag_data_size;
	if (out_bsp_bytes) *out_bsp_bytes = mv.largest_bsp_size;
	if (out_limit_bytes) *out_limit_bytes = mv.tag_space_limit;
	if (out_live_tags) *out_live_tags = live_cnt;
	if (out_tombstones) *out_tombstones = tomb_cnt;
	return 1;
}

int openforge_tag_gc_analyze_live(
	uint32_t group_tag,
	char const *tag_path,
	struct openforge_tag_gc_impact *out_impact)
{
	struct tg_map_view mv;
	int32_t i, found = -1;

	if (out_impact) memset(out_impact, 0, sizeof(*out_impact));
	if (!tag_path || !tag_path[0])
		return 0;
	if (!tg_ensure_live_buffer())
		return 0;
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, NULL, 0))
		return 0;

	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t prim = tg_r32(mv.data + tg_entry_foff(&mv, i) + 0x00u);
		char const *nm = tg_entry_name(&mv, i);
		if (prim == group_tag && nm && _stricmp(nm, tag_path) == 0)
		{
			found = i;
			break;
		}
	}
	if (found < 0)
		return 0;

	return openforge_tag_gc_analyze_buffer(s_live_view.buf, s_live_view.size, found, out_impact, NULL, 0);
}

int openforge_tag_gc_analyze_queued_live(
	struct openforge_tag_gc_impact *out_impact)
{
	struct tg_map_view mv;
	int32_t roots[OPENFORGE_TAG_GC_MAX_PENDING];
	int rcnt = 0, i;

	if (out_impact) memset(out_impact, 0, sizeof(*out_impact));
	if (!tg_ensure_live_buffer())
		return 0;
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, NULL, 0))
		return 0;

	for (i = 0; i < s_op_count && rcnt < OPENFORGE_TAG_GC_MAX_PENDING; i++)
	{
		int32_t j;
		int is_del = (s_ops[i].kind == OF_TAG_OP_DELETE);
		int is_swap_purge = (s_ops[i].kind == OF_TAG_OP_SWAP && s_ops[i].auto_purge_old);
		if (!s_ops[i].active || (!is_del && !is_swap_purge))
			continue;
		for (j = 0; j < mv.tag_count; j++)
		{
			uint32_t prim = tg_r32(mv.data + tg_entry_foff(&mv, j) + 0x00u);
			char const *nm = tg_entry_name(&mv, j);
			if (prim == s_ops[i].group_tag && nm && _stricmp(nm, s_ops[i].target_path) == 0)
			{
				roots[rcnt++] = j;
				break;
			}
		}
	}
	if (rcnt == 0)
		return 0;
	return openforge_tag_gc_analyze_roots_buffer(
		s_live_view.buf, s_live_view.size, roots, rcnt, out_impact, NULL, 0);
}

int openforge_tag_gc_export_live_report(
	char const *out_path,
	int format_json,
	char *err,
	size_t err_cap)
{
	struct tg_map_view mv;
	int32_t roots[OPENFORGE_TAG_GC_MAX_PENDING];
	int rcnt = 0, i;

	if (!tg_ensure_live_buffer())
	{
		if (err) snprintf(err, err_cap, "no live map loaded");
		return 0;
	}
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, err, err_cap))
		return 0;

	for (i = 0; i < s_op_count && rcnt < OPENFORGE_TAG_GC_MAX_PENDING; i++)
	{
		int32_t j;
		int is_del = (s_ops[i].kind == OF_TAG_OP_DELETE);
		int is_swap_purge = (s_ops[i].kind == OF_TAG_OP_SWAP && s_ops[i].auto_purge_old);
		if (!s_ops[i].active || (!is_del && !is_swap_purge))
			continue;
		for (j = 0; j < mv.tag_count; j++)
		{
			uint32_t prim = tg_r32(mv.data + tg_entry_foff(&mv, j) + 0x00u);
			char const *nm = tg_entry_name(&mv, j);
			if (prim == s_ops[i].group_tag && nm && _stricmp(nm, s_ops[i].target_path) == 0)
			{
				roots[rcnt++] = j;
				break;
			}
		}
	}
	return openforge_tag_gc_export_report_buffer(
		s_live_view.buf, s_live_view.size,
		(rcnt > 0) ? roots : NULL, rcnt,
		out_path, format_json, err, err_cap);
}

int openforge_tag_gc_live_orphans(
	struct openforge_live_map_tag *out_items,
	int max_items)
{
	struct tg_map_view mv;
	uint16_t *idx_buf;
	int raw_cnt, i, written = 0;

	if (!tg_ensure_live_buffer())
		return 0;
	if (!tg_parse_map_view(s_live_view.buf, s_live_view.size, &mv, NULL, 0))
		return 0;

	idx_buf = (uint16_t *)malloc((size_t)mv.tag_count * sizeof(uint16_t));
	if (!idx_buf)
		return 0;
	raw_cnt = openforge_tag_gc_find_orphans_buffer(s_live_view.buf, s_live_view.size, idx_buf, mv.tag_count);
	if (raw_cnt > mv.tag_count)
		raw_cnt = mv.tag_count;

	for (i = 0; i < raw_cnt; i++)
	{
		int32_t ti = (int32_t)idx_buf[i];
		uint32_t io = tg_entry_foff(&mv, ti);
		uint32_t prim = tg_r32(mv.data + io + 0x00u);
		uint32_t tid = tg_r32(mv.data + io + 0x0Cu);
		char const *nm = tg_entry_name(&mv, ti);
		int live_used = 0, li;
		if (!nm || !nm[0] || tg_entry_is_tombstone(&mv, ti))
			continue;
		for (li = 0; li < g_forge.live_instance_count; li++)
		{
			if (g_forge.live_instances[li].active &&
				g_forge.live_instances[li].group_tag == prim &&
				_stricmp(g_forge.live_instances[li].tag_path, nm) == 0)
			{
				live_used = 1;
				break;
			}
		}
		if (live_used)
			continue;
		if (out_items && written < max_items)
		{
			out_items[written].group_tag = prim;
			out_items[written].tag_id = tid;
			snprintf(out_items[written].tag_path, sizeof(out_items[written].tag_path), "%s", nm);
		}
		written++;
	}
	free(idx_buf);
	return written;
}

/* ---------- Ordered Scenario Cleanup & Reference Scrubbing */

static void tg_remove_block_elem(uint8_t *buf, uint32_t arr_foff, int32_t *io_cnt, uint32_t elem_sz, int32_t idx)
{
	int32_t cnt = *io_cnt;
	if (idx < 0 || idx >= cnt)
		return;
	if (idx + 1 < cnt)
	{
		memmove(buf + arr_foff + (uint32_t)idx * elem_sz,
			buf + arr_foff + (uint32_t)(idx + 1) * elem_sz,
			(size_t)(cnt - 1 - idx) * elem_sz);
	}
	memset(buf + arr_foff + (uint32_t)(cnt - 1) * elem_sz, 0, elem_sz);
	*io_cnt = cnt - 1;
}

static void tg_reindex_object_names_on_remove(
	struct tg_map_view *mv,
	int16_t obj_type,
	int32_t removed_idx)
{
	uint32_t on_off;
	int32_t on_cnt, i;
	uint32_t on_va, on_foff;
	if (!mv || !mv->data || obj_type < 0 || removed_idx < 0)
		return;
	on_off = (uint32_t)offsetof(struct scenario, object_names);
	on_cnt = tg_rs32(mv->data + mv->scnr_foff + on_off + 0u);
	on_va = tg_r32(mv->data + mv->scnr_foff + on_off + 4u);
	if (on_cnt <= 0 || !on_va)
		return;
	on_foff = tg_va_to_foff(mv, on_va, (uint32_t)on_cnt * 0x24u);
	if (!on_foff)
		return;
	for (i = 0; i < on_cnt; i++)
	{
		uint32_t eo = on_foff + (uint32_t)i * 0x24u;
		int16_t rt = tg_rs16(mv->data + eo + 0x20u);
		int16_t ri = tg_rs16(mv->data + eo + 0x22u);
		if (rt == obj_type)
		{
			if ((int32_t)ri == removed_idx)
			{
				tg_w16(mv->data + eo + 0x20u, 0xFFFFu);
				tg_w16(mv->data + eo + 0x22u, 0xFFFFu);
			}
			else if ((int32_t)ri > removed_idx)
			{
				tg_w16(mv->data + eo + 0x22u, (uint16_t)(ri - 1));
			}
		}
	}
}

static void tg_clean_palette_and_placements(
	struct tg_map_view *mv,
	uint32_t pal_field_off,
	uint32_t blk_field_off,
	uint32_t blk_elem_sz,
	int16_t obj_type_enum,
	uint8_t const *del_mask)
{
	int32_t pcnt = tg_rs32(mv->data + mv->scnr_foff + pal_field_off + 0u);
	uint32_t pva = tg_r32(mv->data + mv->scnr_foff + pal_field_off + 4u);
	uint32_t pfoff = (pcnt > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pcnt * 48u) : 0u;
	int32_t bcnt = tg_rs32(mv->data + mv->scnr_foff + blk_field_off + 0u);
	uint32_t bva = tg_r32(mv->data + mv->scnr_foff + blk_field_off + 4u);
	uint32_t bfoff = (bcnt > 0 && blk_elem_sz > 0) ? tg_va_to_foff(mv, bva, (uint32_t)bcnt * blk_elem_sz) : 0u;
	int32_t pi, bi;

	if (!pfoff)
		return;

	for (pi = pcnt - 1; pi >= 0; pi--)
	{
		uint32_t th = tg_r32(mv->data + pfoff + (uint32_t)pi * 48u + 0x0Cu);
		int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
		if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
		{
			/* Remove placements referencing pi (descending) & shift >pi indices down */
			if (bfoff && bcnt > 0)
			{
				for (bi = bcnt - 1; bi >= 0; bi--)
				{
					int16_t type_idx = tg_rs16(mv->data + bfoff + (uint32_t)bi * blk_elem_sz + 0u);
					if (type_idx == pi)
					{
						tg_remove_block_elem(mv->data, bfoff, &bcnt, blk_elem_sz, bi);
						tg_reindex_object_names_on_remove(mv, obj_type_enum, bi);
					}
					else if (type_idx > pi)
					{
						tg_w16(mv->data + bfoff + (uint32_t)bi * blk_elem_sz + 0u, (uint16_t)(type_idx - 1));
					}
				}
			}
			tg_remove_block_elem(mv->data, pfoff, &pcnt, 48u, pi);
		}
	}

	tg_w32(mv->data + mv->scnr_foff + pal_field_off + 0u, (uint32_t)pcnt);
	if (pcnt == 0)
		tg_w32(mv->data + mv->scnr_foff + pal_field_off + 4u, 0u);
	if (blk_elem_sz > 0)
	{
		tg_w32(mv->data + mv->scnr_foff + blk_field_off + 0u, (uint32_t)bcnt);
		if (bcnt == 0)
			tg_w32(mv->data + mv->scnr_foff + blk_field_off + 4u, 0u);
	}
}

static void tg_clean_scenario_placements(struct tg_map_view *mv, uint8_t const *del_mask)
{
	/* Note: remove placements BEFORE scrubbing TagDependency references */
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, scenery_palette),
		(uint32_t)offsetof(struct scenario, scenery), 72u, 6, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, biped_palette),
		(uint32_t)offsetof(struct scenario, bipeds), 120u, 0, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, vehicle_palette),
		(uint32_t)offsetof(struct scenario, vehicles), 120u, 1, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, equipment_palette),
		(uint32_t)offsetof(struct scenario, equipment), 40u, 3, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, weapon_palette),
		(uint32_t)offsetof(struct scenario, weapons), 92u, 2, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, machine_palette),
		(uint32_t)offsetof(struct scenario, machines), 64u, 7, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, control_palette),
		(uint32_t)offsetof(struct scenario, controls), 64u, 8, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, light_fixtures_palette),
		(uint32_t)offsetof(struct scenario, light_fixtures), 88u, 9, del_mask);
	tg_clean_palette_and_placements(mv,
		(uint32_t)offsetof(struct scenario, sound_scenery_palette),
		(uint32_t)offsetof(struct scenario, sound_scenery), 40u, 11, del_mask);

	/* Clean netgame_equipment (144B, item_collection tag_reference at +0x50, tagId at +0x5C) descending */
	{
		uint32_t ne_off = (uint32_t)offsetof(struct scenario, netgame_equipment);
		int32_t ne_cnt = tg_rs32(mv->data + mv->scnr_foff + ne_off + 0u);
		uint32_t ne_va = tg_r32(mv->data + mv->scnr_foff + ne_off + 4u);
		uint32_t ne_foff = (ne_cnt > 0) ? tg_va_to_foff(mv, ne_va, (uint32_t)ne_cnt * 144u) : 0u;
		int32_t i;
		if (ne_foff)
		{
			for (i = ne_cnt - 1; i >= 0; i--)
			{
				uint32_t th = tg_r32(mv->data + ne_foff + (uint32_t)i * 144u + 0x5Cu);
				int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
				if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
					tg_remove_block_elem(mv->data, ne_foff, &ne_cnt, 144u, i);
			}
			tg_w32(mv->data + mv->scnr_foff + ne_off + 0u, (uint32_t)ne_cnt);
			if (ne_cnt == 0)
				tg_w32(mv->data + mv->scnr_foff + ne_off + 4u, 0u);
		}
	}

	/* Clean ai_actor_palette (16B each: scenario_tag_reference) descending? Keep palette indices safe if AI remains;
	   just scrub deleted actor_variant refs via global ref scrub below if needed, or remove unused trailing entries. */
}

/* Compact specific reflexives whose empty/null slots would break runtime lookups, and scrub TagDependency refs */
static void tg_scrub_refs_in_definition(
	struct tg_map_view *mv,
	struct tag_schema_definition const *root_def,
	uint32_t root_foff,
	int is_bsp,
	struct tg_bsp_info const *bsp,
	int is_external_sound,
	uint8_t const *del_mask)
{
	int stack_cap = 256;
	struct tg_walk_frame *stack = (struct tg_walk_frame *)malloc((size_t)stack_cap * sizeof(*stack));
	int sp = 0;

	if (!root_def || root_def->size <= 0 || !root_foff || !stack)
	{
		free(stack);
		return;
	}
	stack[sp].def = root_def;
	stack[sp].foff = root_foff;
	stack[sp].count = 1;
	sp++;

	while (sp > 0)
	{
		struct tag_schema_definition const *def = stack[sp - 1].def;
		uint32_t base_foff = stack[sp - 1].foff;
		int32_t cnt = stack[sp - 1].count;
		uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
		int32_t ei;
		sp--;
		if (!def || !def->fields || elem_sz == 0)
			continue;

		for (ei = 0; ei < cnt; ei++)
		{
			uint32_t e_foff = base_foff + (uint32_t)ei * elem_sz;
			struct tag_schema_field const *f;
			uint32_t max_lim = is_bsp ? (bsp->start + bsp->size) : (mv->tag_data_offset + mv->tag_data_size);
			if (e_foff + elem_sz > max_lim)
				break;

			for (f = def->fields; f->type != _tag_schema_terminator; f++)
			{
				uint32_t f_off = e_foff + (uint32_t)f->offset;
				struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
				short arr_cnt = (f->count > 1) ? f->count : 1;

				if (f->type == _tag_schema_struct && fdef && fdef->size > 0)
				{
					if (sp >= stack_cap && stack_cap < 16384)
					{
						int ncap = stack_cap * 2;
						struct tg_walk_frame *ns = (struct tg_walk_frame *)realloc(stack, (size_t)ncap * sizeof(*stack));
						if (ns) { stack = ns; stack_cap = ncap; }
					}
					if (sp < stack_cap)
					{
						stack[sp].def = fdef;
						stack[sp].foff = f_off;
						stack[sp].count = arr_cnt;
						sp++;
					}
				}
				else if (f->type == _tag_schema_block && fdef && fdef->size > 0)
				{
					int32_t bcnt = tg_rs32(mv->data + f_off + 0u);
					uint32_t bva = tg_r32(mv->data + f_off + 4u);
					if (is_external_sound && bva == 0u)
						continue;
					if (bcnt > 0 && bva != 0u)
					{
						uint64_t tot = (uint64_t)bcnt * (uint64_t)fdef->size;
						uint32_t bfoff = is_bsp
							? ((tot <= bsp->size) ? tg_bsp_va_to_foff(bsp, mv->size, bva, (uint32_t)tot) : 0u)
							: ((tot <= mv->tag_data_size) ? tg_va_to_foff(mv, bva, (uint32_t)tot) : 0u);
						if (bfoff)
						{
							/* Compact PredictedResource (8B, +0x04), UnitWeapon (36B, +0x0C), ItemCollectionPermutation (84B, +0x30) */
							if (fdef->name && (strcmp(fdef->name, "predicted_resource") == 0 && fdef->size == 8))
							{
								int32_t k;
								for (k = bcnt - 1; k >= 0; k--)
								{
									uint32_t th = tg_r32(mv->data + bfoff + (uint32_t)k * 8u + 0x04u);
									int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
									if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
										tg_remove_block_elem(mv->data, bfoff, &bcnt, 8u, k);
								}
								tg_w32(mv->data + f_off + 0u, (uint32_t)bcnt);
								if (bcnt == 0) tg_w32(mv->data + f_off + 4u, 0u);
							}
							else if (fdef->name && (strcmp(fdef->name, "unit_weapon") == 0 && fdef->size == 36))
							{
								int32_t k;
								for (k = bcnt - 1; k >= 0; k--)
								{
									uint32_t th = tg_r32(mv->data + bfoff + (uint32_t)k * 36u + 0x0Cu);
									int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
									if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
										tg_remove_block_elem(mv->data, bfoff, &bcnt, 36u, k);
								}
								tg_w32(mv->data + f_off + 0u, (uint32_t)bcnt);
								if (bcnt == 0) tg_w32(mv->data + f_off + 4u, 0u);
							}
							else if (fdef->name && (strstr(fdef->name, "item_permutation") != NULL && fdef->size == 84))
							{
								int32_t k;
								for (k = bcnt - 1; k >= 0; k--)
								{
									uint32_t th = tg_r32(mv->data + bfoff + (uint32_t)k * 84u + 0x30u);
									int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
									if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
										tg_remove_block_elem(mv->data, bfoff, &bcnt, 84u, k);
								}
								tg_w32(mv->data + f_off + 0u, (uint32_t)bcnt);
								if (bcnt == 0) tg_w32(mv->data + f_off + 4u, 0u);
							}

							if (bcnt > 0 && sp < 128)
							{
								stack[sp].def = fdef;
								stack[sp].foff = bfoff;
								stack[sp].count = bcnt;
								sp++;
							}
						}
					}
					else if (bcnt == 0 && bva != 0u)
					{
						tg_w32(mv->data + f_off + 4u, 0u);
					}
				}
				else if (f->type == _tag_schema_data)
				{
					int32_t dsz = tg_rs32(mv->data + f_off + 0u);
					uint32_t dva = tg_r32(mv->data + f_off + 0x0Cu);
					if (dsz == 0 && dva != 0u)
						tg_w32(mv->data + f_off + 0x0Cu, 0u);
				}
				else if (f->type == _tag_schema_reference)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t rfoff = f_off + (uint32_t)ai * 16u;
						uint32_t th = tg_r32(mv->data + rfoff + 12u);
						if (th != TGC_NULL_TAG_ID)
						{
							int32_t tidx = (int32_t)(th & 0xFFFFu);
							if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
							{
								tg_w32(mv->data + rfoff + 4u, 0u);
								tg_w32(mv->data + rfoff + 8u, 0u);
								tg_w32(mv->data + rfoff + 12u, TGC_NULL_TAG_ID);
							}
						}
						else
						{
							tg_w32(mv->data + rfoff + 4u, 0u);
						}
					}
				}
				else if (f->type == _tag_schema_tag_index)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t tfoff = f_off + (uint32_t)ai * 4u;
						uint32_t th = tg_r32(mv->data + tfoff);
						if (th != TGC_NULL_TAG_ID)
						{
							int32_t tidx = (int32_t)(th & 0xFFFFu);
							if (tidx >= 0 && tidx < mv->tag_count && del_mask[tidx])
								tg_w32(mv->data + tfoff, TGC_NULL_TAG_ID);
						}
					}
				}
			}
		}
	}
	free(stack);
}

static void tg_scrub_all_deleted_refs(struct tg_map_view *mv, uint8_t const *del_mask)
{
	int32_t i;
	int bi;
	struct tag_schema_group const *bsp_grp = tg_schema_get(TGC_SBSP_MAGIC);

	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t io, prim, dva, is_ext, rfoff;
		struct tag_schema_group const *sgrp;
		if (del_mask[i])
			continue;
		io = tg_entry_foff(mv, i);
		prim = tg_r32(mv->data + io + 0x00u);
		dva = tg_r32(mv->data + io + 0x14u);
		is_ext = tg_r32(mv->data + io + 0x18u);
		if (prim == TGC_SBSP_MAGIC || tg_entry_is_external_index_only(prim, is_ext))
			continue;
		sgrp = tg_schema_get(prim);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		rfoff = tg_va_to_foff(mv, dva, (uint32_t)sgrp->definition->size);
		if (!rfoff)
			continue;
		tg_scrub_refs_in_definition(mv, sgrp->definition, rfoff, 0, NULL, (prim == 'snd!' && is_ext != 0), del_mask);
	}

	if (bsp_grp && bsp_grp->definition && bsp_grp->definition->size > 0)
	{
		for (bi = 0; bi < mv->bsp_count; bi++)
		{
			struct tg_bsp_info const *b = &mv->bsps[bi];
			uint32_t rfoff = tg_bsp_va_to_foff(b, mv->size, b->root_va, (uint32_t)bsp_grp->definition->size);
			if (rfoff)
				tg_scrub_refs_in_definition(mv, bsp_grp->definition, rfoff, 1, b, 0, del_mask);
		}
	}
}

/* ---------- Reference Remapper for Safe SWAP */

static void tg_remap_refs_in_definition(
	struct tg_map_view *mv,
	struct tag_schema_definition const *root_def,
	uint32_t root_foff,
	int is_bsp,
	struct tg_bsp_info const *bsp,
	int is_external_sound,
	uint32_t old_tid,
	uint32_t new_group,
	uint32_t new_tid,
	uint32_t new_path_va)
{
	int stack_cap = 256;
	struct tg_walk_frame *stack = (struct tg_walk_frame *)malloc((size_t)stack_cap * sizeof(*stack));
	int sp = 0;
	if (!root_def || root_def->size <= 0 || !root_foff || !stack)
	{
		free(stack);
		return;
	}
	stack[sp].def = root_def;
	stack[sp].foff = root_foff;
	stack[sp].count = 1;
	sp++;

	while (sp > 0)
	{
		struct tag_schema_definition const *def = stack[sp - 1].def;
		uint32_t base_foff = stack[sp - 1].foff;
		int32_t cnt = stack[sp - 1].count;
		uint32_t elem_sz = (def && def->size > 0) ? (uint32_t)def->size : 0u;
		int32_t ei;
		sp--;
		if (!def || !def->fields || elem_sz == 0)
			continue;

		for (ei = 0; ei < cnt; ei++)
		{
			uint32_t e_foff = base_foff + (uint32_t)ei * elem_sz;
			struct tag_schema_field const *f;
			uint32_t max_lim = is_bsp ? (bsp->start + bsp->size) : (mv->tag_data_offset + mv->tag_data_size);
			if (e_foff + elem_sz > max_lim)
				break;

			for (f = def->fields; f->type != _tag_schema_terminator; f++)
			{
				uint32_t f_off = e_foff + (uint32_t)f->offset;
				struct tag_schema_definition const *fdef = (struct tag_schema_definition const *)f->definition;
				short arr_cnt = (f->count > 1) ? f->count : 1;

				if (f->type == _tag_schema_struct && fdef && fdef->size > 0)
				{
					if (sp >= stack_cap && stack_cap < 16384)
					{
						int ncap = stack_cap * 2;
						struct tg_walk_frame *ns = (struct tg_walk_frame *)realloc(stack, (size_t)ncap * sizeof(*stack));
						if (ns) { stack = ns; stack_cap = ncap; }
					}
					if (sp < stack_cap)
					{
						stack[sp].def = fdef;
						stack[sp].foff = f_off;
						stack[sp].count = arr_cnt;
						sp++;
					}
				}
				else if (f->type == _tag_schema_block && fdef && fdef->size > 0)
				{
					int32_t bcnt = tg_rs32(mv->data + f_off + 0u);
					uint32_t bva = tg_r32(mv->data + f_off + 4u);
					if (is_external_sound && bva == 0u)
						continue;
					if (bcnt > 0 && bva != 0u)
					{
						uint64_t tot = (uint64_t)bcnt * (uint64_t)fdef->size;
						uint32_t bfoff = is_bsp
							? ((tot <= bsp->size) ? tg_bsp_va_to_foff(bsp, mv->size, bva, (uint32_t)tot) : 0u)
							: ((tot <= mv->tag_data_size) ? tg_va_to_foff(mv, bva, (uint32_t)tot) : 0u);
						if (bfoff && sp < 128)
						{
							stack[sp].def = fdef;
							stack[sp].foff = bfoff;
							stack[sp].count = bcnt;
							sp++;
						}
					}
				}
				else if (f->type == _tag_schema_reference)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t rfoff = f_off + (uint32_t)ai * 16u;
						uint32_t th = tg_r32(mv->data + rfoff + 12u);
						if (th == old_tid || ((old_tid != TGC_NULL_TAG_ID) && (th & 0xFFFFu) == (old_tid & 0xFFFFu)))
						{
							tg_w32(mv->data + rfoff + 0u, new_group);
							tg_w32(mv->data + rfoff + 4u, new_path_va);
							tg_w32(mv->data + rfoff + 8u, 0u);
							tg_w32(mv->data + rfoff + 12u, new_tid);
						}
					}
				}
				else if (f->type == _tag_schema_tag_index)
				{
					int ai;
					for (ai = 0; ai < arr_cnt; ai++)
					{
						uint32_t tfoff = f_off + (uint32_t)ai * 4u;
						uint32_t th = tg_r32(mv->data + tfoff);
						if (th == old_tid || ((old_tid != TGC_NULL_TAG_ID) && (th & 0xFFFFu) == (old_tid & 0xFFFFu)))
							tg_w32(mv->data + tfoff, new_tid);
					}
				}
			}
		}
	}
	free(stack);
}

static int tg_remap_refs_in_buffer_ex(
	uint8_t *map_buf,
	uint32_t map_size,
	int32_t old_tag_index,
	int32_t new_tag_index,
	int skip_old_self)
{
	struct tg_map_view mv;
	uint32_t old_io, new_io, old_tid, new_grp, new_tid, new_nva;
	int32_t i;
	int bi;
	struct tag_schema_group const *bsp_grp = tg_schema_get(TGC_SBSP_MAGIC);

	if (!tg_parse_map_view(map_buf, map_size, &mv, NULL, 0))
		return 0;
	if (old_tag_index < 0 || old_tag_index >= mv.tag_count ||
		new_tag_index < 0 || new_tag_index >= mv.tag_count ||
		old_tag_index == new_tag_index)
		return 0;

	old_io = tg_entry_foff(&mv, old_tag_index);
	new_io = tg_entry_foff(&mv, new_tag_index);
	old_tid = tg_r32(mv.data + old_io + 0x0Cu);
	new_grp = tg_r32(mv.data + new_io + 0x00u);
	new_tid = tg_r32(mv.data + new_io + 0x0Cu);
	new_nva = tg_r32(mv.data + new_io + 0x10u);

	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t io = tg_entry_foff(&mv, i);
		uint32_t prim = tg_r32(mv.data + io + 0x00u);
		uint32_t dva = tg_r32(mv.data + io + 0x14u);
		uint32_t is_ext = tg_r32(mv.data + io + 0x18u);
		struct tag_schema_group const *sgrp;
		uint32_t rfoff;
		if (skip_old_self && i == old_tag_index)
			continue;
		if (prim == TGC_SBSP_MAGIC || tg_entry_is_external_index_only(prim, is_ext))
			continue;
		sgrp = tg_schema_get(prim);
		if (!sgrp || !sgrp->definition || sgrp->definition->size <= 0)
			continue;
		rfoff = tg_va_to_foff(&mv, dva, (uint32_t)sgrp->definition->size);
		if (rfoff)
		{
			tg_remap_refs_in_definition(&mv, sgrp->definition, rfoff, 0, NULL,
				(prim == 'snd!' && is_ext != 0), old_tid, new_grp, new_tid, new_nva);
		}
	}

	if (bsp_grp && bsp_grp->definition && bsp_grp->definition->size > 0)
	{
		for (bi = 0; bi < mv.bsp_count; bi++)
		{
			struct tg_bsp_info const *b = &mv.bsps[bi];
			uint32_t rfoff = tg_bsp_va_to_foff(b, mv.size, b->root_va, (uint32_t)bsp_grp->definition->size);
			if (rfoff)
			{
				tg_remap_refs_in_definition(&mv, bsp_grp->definition, rfoff, 1, b, 0,
					old_tid, new_grp, new_tid, new_nva);
			}
		}
	}

	/* Remap compiled hs_syntax_data constant tag references pointing to old_tid */
	{
		uint32_t syn_sz = (uint32_t)tg_rs32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0u);
		uint32_t syn_va = tg_r32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
		uint32_t syn_foff = (syn_sz >= 0x38u && syn_va >= mv.base_va) ? tg_va_to_foff(&mv, syn_va, syn_sz) : 0u;
		if (syn_foff && syn_sz >= 0x38u + 20u &&
			tg_r32(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, signature)) == 'd@t@' &&
			tg_rs16(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, size)) == 20)
		{
			int32_t max_nodes = tg_rs16(mv.data + syn_foff + (uint32_t)offsetof(struct data_array, maximum_count));
			int32_t ni;
			if (max_nodes > 0 && 0x38u + (uint32_t)max_nodes * 20u <= syn_sz)
			{
				for (ni = 0; ni < max_nodes; ni++)
				{
					uint32_t no = syn_foff + 0x38u + (uint32_t)ni * 20u;
					uint16_t salt = tg_r16(mv.data + no + 0x00u);
					int16_t ntype = tg_rs16(mv.data + no + 0x04u);
					uint16_t flags = tg_r16(mv.data + no + 0x06u);
					uint32_t val = tg_r32(mv.data + no + (uint32_t)offsetof(struct hs_syntax_node, data));
					if (salt != 0 && (flags & 0x0001u) && !(flags & 0x0004u) && ntype >= 24 && ntype <= 31 &&
						(val == old_tid || ((old_tid != TGC_NULL_TAG_ID) && (val & 0xFFFFu) == (old_tid & 0xFFFFu))))
					{
						tg_w32(mv.data + no + (uint32_t)offsetof(struct hs_syntax_node, data), new_tid);
					}
				}
			}
		}
	}
	return 1;
}

int openforge_tag_gc_remap_refs_in_buffer(
	uint8_t *map_buf,
	uint32_t map_size,
	int32_t old_tag_index,
	int32_t new_tag_index)
{
	return tg_remap_refs_in_buffer_ex(map_buf, map_size, old_tag_index, new_tag_index, 0);
}

/* ---------- Tier 1: Raw Media Slices Removal ([bspEnd .. modelDataFileOffset)) */

struct tg_raw_slice
{
	int32_t tag_idx;
	uint32_t offset;
	uint32_t size;
	uint32_t patch_foff;
};

struct tg_interval
{
	uint32_t start;
	uint32_t end;
};

static int tg_cmp_interval(void const *a, void const *b)
{
	struct tg_interval const *ia = (struct tg_interval const *)a;
	struct tg_interval const *ib = (struct tg_interval const *)b;
	if (ia->start < ib->start) return -1;
	if (ia->start > ib->start) return 1;
	if (ia->end < ib->end) return -1;
	if (ia->end > ib->end) return 1;
	return 0;
}

static void tg_collect_raw_slices(
	struct tg_map_view const *mv,
	struct tg_raw_slice **out_slices,
	int *out_count)
{
	int cap = 256, cnt = 0;
	struct tg_raw_slice *arr = (struct tg_raw_slice *)malloc((size_t)cap * sizeof(arr[0]));
	int32_t i;

	*out_slices = NULL;
	*out_count = 0;
	if (!arr)
		return;

	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t io = tg_entry_foff(mv, i);
		uint32_t prim = tg_r32(mv->data + io + 0x00u);
		uint32_t dva = tg_r32(mv->data + io + 0x14u);
		uint32_t is_ext = tg_r32(mv->data + io + 0x18u);
		if (tg_entry_is_tombstone(mv, i))
			continue;
		if (prim == 'bitm' && !is_ext)
		{
			uint32_t bf = tg_va_to_foff(mv, dva, 0x6Cu);
			if (bf)
			{
				int32_t bc = tg_rs32(mv->data + bf + 0x60u);
				uint32_t bva = tg_r32(mv->data + bf + 0x64u);
				uint32_t barr = (bc > 0) ? tg_va_to_foff(mv, bva, (uint32_t)bc * 48u) : 0u;
				int32_t bi;
				for (bi = 0; bi < bc && barr; bi++)
				{
					uint32_t bd = barr + (uint32_t)bi * 48u;
					uint16_t flg = tg_r16(mv->data + bd + 0x0Eu);
					uint32_t off = tg_r32(mv->data + bd + 0x18u);
					uint32_t sz = tg_r32(mv->data + bd + 0x1Cu);
					if (!(flg & 0x0100u) && sz > 0 && off >= mv->bsp_end && (uint64_t)off + sz <= mv->payload_end)
					{
						if (cnt >= cap)
						{
							int new_cap = cap * 2;
							struct tg_raw_slice *tmp = (struct tg_raw_slice *)realloc(arr, (size_t)new_cap * sizeof(arr[0]));
							if (!tmp)
							{
								free(arr);
								*out_slices = NULL;
								*out_count = 0;
								return;
							}
							arr = tmp;
							cap = new_cap;
						}
						arr[cnt].tag_idx = i;
						arr[cnt].offset = off;
						arr[cnt].size = sz;
						arr[cnt].patch_foff = bd + 0x18u;
						cnt++;
					}
				}
			}
		}
		else if (prim == 'snd!' && !is_ext)
		{
			uint32_t sf = tg_va_to_foff(mv, dva, 0xA4u);
			if (sf)
			{
				int32_t prc = tg_rs32(mv->data + sf + 0x98u);
				uint32_t prva = tg_r32(mv->data + sf + 0x9Cu);
				uint32_t prarr = (prc > 0) ? tg_va_to_foff(mv, prva, (uint32_t)prc * 72u) : 0u;
				int32_t pri;
				for (pri = 0; pri < prc && prarr; pri++)
				{
					uint32_t pr = prarr + (uint32_t)pri * 72u;
					int32_t pmc = tg_rs32(mv->data + pr + 0x3Cu);
					uint32_t pmva = tg_r32(mv->data + pr + 0x40u);
					uint32_t pmarr = (pmc > 0) ? tg_va_to_foff(mv, pmva, (uint32_t)pmc * 124u) : 0u;
					int32_t pmi;
					for (pmi = 0; pmi < pmc && pmarr; pmi++)
					{
						uint32_t pm = pmarr + (uint32_t)pmi * 124u;
						uint32_t ssz = tg_r32(mv->data + pm + 0x40u);
						uint32_t efl = tg_r32(mv->data + pm + 0x44u);
						uint32_t soff = tg_r32(mv->data + pm + 0x48u);
						if (!(efl & 1u) && ssz > 0 && soff >= mv->bsp_end && (uint64_t)soff + ssz <= mv->payload_end)
						{
							if (cnt >= cap)
							{
								int new_cap = cap * 2;
								struct tg_raw_slice *tmp = (struct tg_raw_slice *)realloc(arr, (size_t)new_cap * sizeof(arr[0]));
								if (!tmp)
								{
									free(arr);
									*out_slices = NULL;
									*out_count = 0;
									return;
								}
								arr = tmp;
								cap = new_cap;
							}
							arr[cnt].tag_idx = i;
							arr[cnt].offset = soff;
							arr[cnt].size = ssz;
							arr[cnt].patch_foff = pm + 0x48u;
							cnt++;
						}
					}
				}
			}
		}
	}
	*out_slices = arr;
	*out_count = cnt;
}

static uint32_t tg_apply_tier1_raw_cuts(
	uint8_t **io_buf,
	uint32_t *io_size,
	struct tg_map_view *mv,
	uint8_t const *del_mask)
{
	struct tg_raw_slice *slices = NULL;
	int slice_cnt = 0;
	struct tg_interval *cuts = NULL;
	int cut_cnt = 0, i, j;
	uint32_t model_bound = (mv->model_data_size > 0 && mv->model_data_offset >= mv->bsp_end)
		? mv->model_data_offset : mv->tag_data_offset;
	uint32_t total_removed = 0;
	uint8_t *new_buf;
	uint32_t new_pos = 0, src_pos = 0;

	tg_collect_raw_slices(mv, &slices, &slice_cnt);
	if (slice_cnt <= 0 || model_bound <= mv->bsp_end)
	{
		free(slices);
		return 0;
	}

	cuts = (struct tg_interval *)malloc((size_t)slice_cnt * sizeof(cuts[0]));
	if (!cuts)
	{
		free(slices);
		return 0;
	}

	/* Collect raw slices inside [bsp_end .. model_bound) belonging solely to deleted tags */
	for (i = 0; i < slice_cnt; i++)
	{
		uint32_t cs = slices[i].offset;
		uint32_t ce = slices[i].offset + slices[i].size;
		int overlaps_live = 0;
		if (!del_mask[slices[i].tag_idx])
			continue;
		if (cs < mv->bsp_end || ce > model_bound)
			continue;
		/* Keep 4-byte boundary cleanly by trimming only full 4B chunks inside raw slice */
		for (j = 0; j < slice_cnt; j++)
		{
			if (!del_mask[slices[j].tag_idx])
			{
				uint32_t ls = slices[j].offset;
				uint32_t le = slices[j].offset + slices[j].size;
				if (ls < ce && le > cs)
				{
					overlaps_live = 1;
					break;
				}
			}
		}
		if (!overlaps_live)
		{
			uint32_t aligned_len = (ce - cs) & ~3u;
			if (aligned_len > 0)
			{
				cuts[cut_cnt].start = cs;
				cuts[cut_cnt].end = cs + aligned_len;
				cut_cnt++;
			}
		}
	}

	if (cut_cnt == 0)
	{
		free(cuts);
		free(slices);
		return 0;
	}

	qsort(cuts, (size_t)cut_cnt, sizeof(cuts[0]), tg_cmp_interval);
	/* Merge adjacent/overlapping cuts */
	{
		int m = 0;
		for (i = 0; i < cut_cnt; i++)
		{
			if (m > 0 && cuts[i].start <= cuts[m - 1].end)
			{
				if (cuts[i].end > cuts[m - 1].end)
					cuts[m - 1].end = cuts[i].end;
			}
			else
			{
				cuts[m++] = cuts[i];
			}
		}
		cut_cnt = m;
	}

	for (i = 0; i < cut_cnt; i++)
		total_removed += (cuts[i].end - cuts[i].start);
	if (total_removed == 0)
	{
		free(cuts);
		free(slices);
		return 0;
	}

	/* Rebuild contiguous buffer omitting cut ranges before applying any patch */
	new_buf = (uint8_t *)malloc((size_t)(*io_size - total_removed));
	if (!new_buf)
	{
		free(cuts);
		free(slices);
		return 0;
	}
	for (i = 0; i < cut_cnt; i++)
	{
		uint32_t keep = cuts[i].start - src_pos;
		if (keep > 0)
		{
			memcpy(new_buf + new_pos, *io_buf + src_pos, keep);
			new_pos += keep;
		}
		src_pos = cuts[i].end;
	}
	if (src_pos < *io_size)
	{
		memcpy(new_buf + new_pos, *io_buf + src_pos, *io_size - src_pos);
		new_pos += (*io_size - src_pos);
	}

	/* Patch surviving raw slice offsets directly inside new_buf */
	for (i = 0; i < slice_cnt; i++)
	{
		uint32_t shift = 0;
		uint32_t p_shift = 0;
		uint32_t p_off = slices[i].patch_foff;
		if (del_mask[slices[i].tag_idx])
			continue;
		for (j = 0; j < cut_cnt; j++)
		{
			if (slices[i].offset >= cuts[j].end)
				shift += (cuts[j].end - cuts[j].start);
			if (p_off >= cuts[j].end)
				p_shift += (cuts[j].end - cuts[j].start);
		}
		if (shift > 0 && p_off >= p_shift && (p_off - p_shift) + 4u <= new_pos)
			tg_w32(new_buf + (p_off - p_shift), slices[i].offset - shift);
	}

	free(*io_buf);
	*io_buf = new_buf;
	*io_size = new_pos;

	/* Update header + tag header offsets (everything after model_bound shifted by -total_removed) */
	{
		uint32_t new_toff = mv->tag_data_offset - total_removed;
		int bi;
		tg_w32(new_buf + 0x10u, new_toff);
		if (tg_r32(new_buf + 0x70u) == TGC_YELO_MAGIC && mv->yelo_cheape_off >= mv->payload_end)
			tg_w32(new_buf + 0x88u, mv->yelo_cheape_off - total_removed);
		if (mv->model_data_offset >= model_bound)
			tg_w32(new_buf + new_toff + 0x14u, mv->model_data_offset - total_removed);
		if (mv->is_mcc)
		{
			for (bi = 0; bi < mv->bsp_count; bi++)
			{
				struct tg_bsp_info const *b = &mv->bsps[bi];
				uint32_t ro_shift = 0u, b_shift = 0u, ev_shift = 0u;
				for (j = 0; j < cut_cnt; j++)
				{
					uint32_t clen = cuts[j].end - cuts[j].start;
					if (b->ref_foff >= cuts[j].end) ro_shift += clen;
					if (b->start >= cuts[j].end) b_shift += clen;
					if (b->ext_vtx_sz > 0 && b->ext_vtx_off >= cuts[j].end) ev_shift += clen;
				}
				if (b_shift > 0 && b->ref_foff >= ro_shift && (b->ref_foff - ro_shift) + 4u <= new_pos)
					tg_w32(new_buf + (b->ref_foff - ro_shift) + 0x00u, b->start - b_shift);
				if (ev_shift > 0 && b->ext_vtx_sz > 0 && b->start >= b_shift && (b->start - b_shift) + 0x18u <= new_pos)
					tg_w32(new_buf + (b->start - b_shift) + 0x08u, b->ext_vtx_off - ev_shift);
			}
		}
		tg_w32(new_buf + 0x08u, (mv->has_yelo && mv->yelo_cheape_off >= mv->payload_end)
			? (mv->payload_end - total_removed) : new_pos);
	}

	free(cuts);
	free(slices);
	return total_removed;
}

/* ---------- Tier 3: GBXModel Vertex & Triangle Index Pool Repacking */

struct tg_part_ref
{
	int32_t tag_idx;
	uint32_t part_foff;
	int16_t tri_type;
	int32_t tri_cnt;
	uint32_t tri_off;
	uint32_t tri_bytes;
	int16_t vtx_type;
	int32_t vtx_cnt;
	uint32_t vtx_off;
	uint32_t vtx_bytes;
	uint32_t new_voff;
	uint32_t new_ioff;
	uint8_t patch_v;
	uint8_t patch_i;
	int surviving;
};

struct tg_pool_map
{
	uint32_t old_off;
	uint32_t bytes;
	uint32_t new_off;
};

static int tg_cmp_part_tri(void const *a, void const *b)
{
	struct tg_part_ref const *pa = (struct tg_part_ref const *)a;
	struct tg_part_ref const *pb = (struct tg_part_ref const *)b;
	if (pa->tri_off < pb->tri_off) return -1;
	if (pa->tri_off > pb->tri_off) return 1;
	if (pa->tri_cnt < pb->tri_cnt) return -1;
	if (pa->tri_cnt > pb->tri_cnt) return 1;
	return 0;
}

static uint32_t tg_apply_tier3_model_repack(
	uint8_t **io_buf,
	uint32_t *io_size,
	struct tg_map_view *mv,
	uint8_t const *del_mask)
{
	struct tg_part_ref *parts = NULL;
	int cap = 512, pcnt = 0, i, j, has_deleted_mod = 0, surv_parts = 0;
	uint32_t m_off = mv->model_data_offset;
	uint32_t old_vsz = mv->model_vertex_size;
	uint32_t old_msz = mv->model_data_size;
	uint32_t old_isz, idx_pool_foff;
	uint8_t *new_verts = NULL, *new_idxs = NULL;
	uint32_t new_vsz = 0, new_vcap = 0, new_isz = 0, new_icap = 0;
	struct tg_pool_map *vmap = NULL, *imap = NULL;
	int vmap_cnt = 0, imap_cnt = 0;
	uint32_t saved_bytes;

	if (old_msz == 0 || m_off < mv->bsp_end || (uint64_t)m_off + old_msz > mv->tag_data_offset || old_vsz > old_msz)
		return 0;

	old_isz = old_msz - old_vsz;
	idx_pool_foff = m_off + old_vsz;

	parts = (struct tg_part_ref *)malloc((size_t)cap * sizeof(parts[0]));
	if (!parts)
		return 0;

	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t io = tg_entry_foff(mv, i);
		uint32_t prim = tg_r32(mv->data + io + 0x00u);
		uint32_t dva = tg_r32(mv->data + io + 0x14u);
		uint32_t is_ext = tg_r32(mv->data + io + 0x18u);
		uint32_t mf;
		int32_t gc, gi;
		uint32_t gva, garr;

		if (tg_entry_is_tombstone(mv, i) || is_ext)
			continue;
		if (prim != 'mod2')
			continue;
		if (del_mask[i])
			has_deleted_mod = 1;

		mf = tg_va_to_foff(mv, dva, 0xE8u);
		if (!mf)
			continue;
		gc = tg_rs32(mv->data + mf + 0xD0u);
		gva = tg_r32(mv->data + mf + 0xD4u);
		garr = (gc > 0) ? tg_va_to_foff(mv, gva, (uint32_t)gc * 48u) : 0u;
		for (gi = 0; gi < gc && garr; gi++)
		{
			uint32_t gf = garr + (uint32_t)gi * 48u;
			int32_t pc = tg_rs32(mv->data + gf + 36u);
			uint32_t pva = tg_r32(mv->data + gf + 40u);
			uint32_t parr = (pc > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pc * 132u) : 0u;
			int32_t pi;
			for (pi = 0; pi < pc && parr; pi++)
			{
				uint32_t pf = parr + (uint32_t)pi * 132u;
				int16_t ttype = tg_rs16(mv->data + pf + 0x44u);
				int32_t tcnt = tg_rs32(mv->data + pf + 0x48u);
				uint32_t toff = tg_r32(mv->data + pf + 0x4Cu);
				int16_t vtype = tg_rs16(mv->data + pf + 0x54u);
				int32_t vcnt = tg_rs32(mv->data + pf + 0x58u);
				uint32_t voff = tg_r32(mv->data + pf + 0x64u);
				uint32_t vs = (vtype == 5) ? 32u : 68u;
				if (pcnt >= cap)
				{
					int new_cap = cap * 2;
					struct tg_part_ref *tmp = (struct tg_part_ref *)realloc(parts, (size_t)new_cap * sizeof(parts[0]));
					if (!tmp)
					{
						free(parts);
						return 0;
					}
					parts = tmp;
					cap = new_cap;
				}
				memset(&parts[pcnt], 0, sizeof(parts[pcnt]));
				parts[pcnt].tag_idx = i;
				parts[pcnt].part_foff = pf;
				parts[pcnt].tri_type = ttype;
				parts[pcnt].tri_cnt = tcnt;
				parts[pcnt].tri_off = toff;
				parts[pcnt].tri_bytes = (tcnt > 0) ? ((uint32_t)(tcnt + 2) * 2u) : 0u;
				parts[pcnt].vtx_type = vtype;
				parts[pcnt].vtx_cnt = vcnt;
				parts[pcnt].vtx_off = voff;
				parts[pcnt].vtx_bytes = (vcnt > 0 && vcnt <= 65535) ? ((uint32_t)vcnt * vs) : 0u;
				parts[pcnt].surviving = del_mask[i] ? 0 : 1;
				if (!del_mask[i])
					surv_parts++;
				pcnt++;
			}
		}
	}

	if (!has_deleted_mod || pcnt == 0)
	{
		free(parts);
		return 0;
	}

	/* Measure exact triangle byte slices via whole-map neighbor gap sorting (handles strip-join restarts) */
	qsort(parts, (size_t)pcnt, sizeof(parts[0]), tg_cmp_part_tri);
	for (i = 0; i < pcnt; i++)
	{
		uint32_t next_off = old_isz;
		uint32_t min_bytes = (parts[i].tri_cnt > 0) ? ((uint32_t)(parts[i].tri_cnt + 2) * 2u) : 0u;
		if (parts[i].tri_off >= old_isz || min_bytes == 0)
		{
			parts[i].tri_bytes = 0;
			continue;
		}
		for (j = i + 1; j < pcnt; j++)
		{
			if (parts[j].tri_off > parts[i].tri_off)
			{
				next_off = parts[j].tri_off;
				break;
			}
		}
		if (next_off > old_isz) next_off = old_isz;
		{
			uint32_t gap = next_off - parts[i].tri_off;
			/* Safety trim at most 1 trailing uint16 pad if not 0xFFFF and >= vtx_cnt */
			if (gap >= min_bytes + 2u && parts[i].vtx_cnt > 0)
			{
				uint16_t last_w = tg_r16(mv->data + idx_pool_foff + parts[i].tri_off + gap - 2u);
				if (last_w != 0xFFFFu && last_w >= (uint16_t)parts[i].vtx_cnt && (gap - 2u) >= min_bytes)
					gap -= 2u;
			}
			parts[i].tri_bytes = (gap >= min_bytes) ? gap : min_bytes;
			if (parts[i].tri_off + parts[i].tri_bytes > old_isz)
				parts[i].tri_bytes = old_isz - parts[i].tri_off;
		}
	}

	new_vcap = old_vsz + 64u;
	new_icap = old_isz + 64u;
	new_verts = (uint8_t *)calloc(1, new_vcap);
	new_idxs = (uint8_t *)calloc(1, new_icap);
	vmap = (struct tg_pool_map *)calloc((size_t)pcnt + 1u, sizeof(vmap[0]));
	imap = (struct tg_pool_map *)calloc((size_t)pcnt + 1u, sizeof(imap[0]));
	if (!new_verts || !new_idxs || !vmap || !imap)
	{
		free(new_verts); free(new_idxs); free(vmap); free(imap); free(parts);
		return 0;
	}

	/* Repack only surviving parts while preserving shared alias offsets */
	for (i = 0; i < pcnt; i++)
	{
		struct tg_part_ref *p = &parts[i];
		uint32_t nv_off = 0, ni_off = 0;
		if (!p->surviving)
			continue;

		if (p->vtx_bytes > 0 && (uint64_t)p->vtx_off + p->vtx_bytes <= old_vsz)
		{
			int found = 0;
			for (j = 0; j < vmap_cnt; j++)
			{
				if (vmap[j].old_off == p->vtx_off && vmap[j].bytes == p->vtx_bytes)
				{
					nv_off = vmap[j].new_off;
					found = 1;
					break;
				}
			}
			if (!found)
			{
				nv_off = tg_align4(new_vsz);
				if (nv_off + p->vtx_bytes > new_vcap)
				{
					uint32_t next_vcap = (nv_off + p->vtx_bytes) * 2u;
					uint8_t *tmp = (uint8_t *)realloc(new_verts, next_vcap);
					if (!tmp)
					{
						free(new_verts); free(new_idxs); free(vmap); free(imap); free(parts);
						return 0;
					}
					new_verts = tmp;
					new_vcap = next_vcap;
				}
				memcpy(new_verts + nv_off, mv->data + m_off + p->vtx_off, p->vtx_bytes);
				new_vsz = nv_off + p->vtx_bytes;
				vmap[vmap_cnt].old_off = p->vtx_off;
				vmap[vmap_cnt].bytes = p->vtx_bytes;
				vmap[vmap_cnt].new_off = nv_off;
				vmap_cnt++;
			}
			p->new_voff = nv_off;
			p->patch_v = 1;
		}

		if (p->tri_bytes > 0 && (uint64_t)p->tri_off + p->tri_bytes <= old_isz)
		{
			int found = 0;
			for (j = 0; j < imap_cnt; j++)
			{
				if (imap[j].old_off == p->tri_off && imap[j].bytes == p->tri_bytes)
				{
					ni_off = imap[j].new_off;
					found = 1;
					break;
				}
			}
			if (!found)
			{
				ni_off = tg_align4(new_isz);
				if (ni_off + p->tri_bytes + 4u > new_icap)
				{
					uint32_t next_icap = (ni_off + p->tri_bytes + 4u) * 2u;
					uint8_t *tmp = (uint8_t *)realloc(new_idxs, next_icap);
					if (!tmp)
					{
						free(new_verts); free(new_idxs); free(vmap); free(imap); free(parts);
						return 0;
					}
					new_idxs = tmp;
					new_icap = next_icap;
				}
				memcpy(new_idxs + ni_off, mv->data + idx_pool_foff + p->tri_off, p->tri_bytes);
				new_isz = ni_off + p->tri_bytes;
				imap[imap_cnt].old_off = p->tri_off;
				imap[imap_cnt].bytes = p->tri_bytes;
				imap[imap_cnt].new_off = ni_off;
				imap_cnt++;
			}
			p->new_ioff = ni_off;
			p->patch_i = 1;
		}
	}

	new_vsz = tg_align4(new_vsz);
	new_isz = tg_align4(new_isz);
	{
		uint32_t new_msz = new_vsz + new_isz;
		uint32_t new_toff = (m_off + new_msz + 31u) & ~31u;
		uint32_t toff_shift;
		if (new_toff >= mv->tag_data_offset)
			new_toff = tg_align4(m_off + new_msz);
		if (new_msz >= old_msz || new_toff >= mv->tag_data_offset)
		{
			/* No net reduction; leave pool as-is without rewriting */
			free(new_verts); free(new_idxs); free(vmap); free(imap); free(parts);
			return 0;
		}
		toff_shift = mv->tag_data_offset - new_toff;
		saved_bytes = toff_shift;
		{
			uint32_t tail_sz = *io_size - mv->tag_data_offset;
			uint8_t *out_buf = (uint8_t *)calloc(1u, (size_t)(new_toff + tail_sz));
			if (!out_buf)
			{
				free(new_verts); free(new_idxs); free(vmap); free(imap); free(parts);
				return 0;
			}
			memcpy(out_buf, mv->data, m_off);
			if (new_vsz > 0) memcpy(out_buf + m_off, new_verts, new_vsz);
			if (new_isz > 0) memcpy(out_buf + m_off + new_vsz, new_idxs, new_isz);
			memcpy(out_buf + new_toff, mv->data + mv->tag_data_offset, tail_sz);

			for (i = 0; i < pcnt; i++)
			{
				struct tg_part_ref const *p = &parts[i];
				if (p->part_foff >= mv->tag_data_offset &&
					(p->part_foff - mv->tag_data_offset) + 0x68u <= tail_sz)
				{
					uint8_t *out_part = out_buf + new_toff + (p->part_foff - mv->tag_data_offset);
					if (p->patch_v)
					{
						tg_w32(out_part + 0x60u, p->new_voff);
						tg_w32(out_part + 0x64u, p->new_voff);
					}
					if (p->patch_i)
					{
						tg_w32(out_part + 0x4Cu, p->new_ioff);
						tg_w32(out_part + 0x50u, p->new_ioff);
					}
				}
			}

			tg_w32(out_buf + new_toff + 0x10u, (uint32_t)surv_parts);
			tg_w32(out_buf + new_toff + 0x18u, (uint32_t)surv_parts);
			tg_w32(out_buf + new_toff + 0x1Cu, new_vsz);
			tg_w32(out_buf + new_toff + 0x20u, new_msz);

			tg_w32(out_buf + 0x10u, new_toff);
			if (tg_r32(out_buf + 0x70u) == TGC_YELO_MAGIC && mv->yelo_cheape_off >= mv->payload_end)
				tg_w32(out_buf + 0x88u, mv->yelo_cheape_off - toff_shift);
			tg_w32(out_buf + 0x08u, (mv->has_yelo && mv->yelo_cheape_off >= mv->payload_end)
				? (mv->payload_end - toff_shift) : (new_toff + tail_sz));

			if (mv->is_mcc)
			{
				int bi;
				for (bi = 0; bi < mv->bsp_count; bi++)
				{
					struct tg_bsp_info const *b = &mv->bsps[bi];
					uint32_t out_b_start = (b->start >= mv->tag_data_offset) ? (b->start - toff_shift) : b->start;
					if (b->ref_foff >= mv->tag_data_offset && b->start >= mv->tag_data_offset &&
						(b->ref_foff - toff_shift) + 4u <= new_toff + tail_sz)
					{
						tg_w32(out_buf + (b->ref_foff - toff_shift) + 0x00u, out_b_start);
					}
					if (b->ext_vtx_sz > 0 && b->ext_vtx_off >= mv->tag_data_offset &&
						out_b_start + 0x18u <= new_toff + tail_sz)
					{
						tg_w32(out_buf + out_b_start + 0x08u, b->ext_vtx_off - toff_shift);
					}
				}
			}

			/* Shift any internal bitm/snd! raw offsets sitting past the compacted model pool */
			{
				struct tg_raw_slice *t3_slices = NULL;
				int t3_cnt = 0, si;
				tg_collect_raw_slices(mv, &t3_slices, &t3_cnt);
				for (si = 0; si < t3_cnt; si++)
				{
					uint32_t old_s_off = t3_slices[si].offset;
					uint32_t p_off = t3_slices[si].patch_foff;
					if (del_mask[t3_slices[si].tag_idx])
						continue;
					if (old_s_off >= mv->tag_data_offset && old_s_off >= toff_shift &&
						p_off >= mv->tag_data_offset &&
						(p_off - toff_shift) + 4u <= new_toff + tail_sz)
					{
						tg_w32(out_buf + (p_off - toff_shift), old_s_off - toff_shift);
					}
				}
				free(t3_slices);
			}

			free(*io_buf);
			*io_buf = out_buf;
			*io_size = new_toff + tail_sz;
		}
	}

	free(new_verts);
	free(new_idxs);
	free(vmap);
	free(imap);
	free(parts);
	return saved_bytes;
}

/* ---------- Tier 2: Unique 68-Byte 'wind' Tombstoning + 4B-Aligned Tag Compaction + 6-Site Rebasing */

struct tg_run
{
	uint32_t old_start;
	uint32_t old_end;
	uint32_t new_start;
};

static uint32_t tg_remap_rel(struct tg_run const *runs, int run_cnt, uint32_t old_rel)
{
	int lo = 0, hi = run_cnt - 1;
	while (lo <= hi)
	{
		int mid = (lo + hi) / 2;
		if (old_rel < runs[mid].old_start)
			hi = mid - 1;
		else if (old_rel >= runs[mid].old_end)
			lo = mid + 1;
		else
			return runs[mid].new_start + (old_rel - runs[mid].old_start);
	}
	return 0xFFFFFFFFu;
}

static uint32_t tg_apply_tier2_tombstone_and_compact(
	uint8_t **io_buf,
	uint32_t *io_size,
	struct tg_map_view *mv,
	uint8_t const *del_mask,
	char *err,
	size_t err_cap)
{
	uint32_t hdr_end = 0x28u + (uint32_t)mv->tag_count * 32u;
	uint8_t *claimed = (uint8_t *)calloc(mv->tag_data_size, 1u);
	struct tg_ptr_vec ptrs = { 0 };
	struct tg_run *runs = NULL;
	int run_cnt = 0, run_cap = 256, i;
	int del_cnt = 0;
	uint32_t cursor = hdr_end;
	uint32_t new_tag_size, trailer_sz, out_total;
	uint8_t *new_buf;

	if (!claimed)
	{
		if (err) snprintf(err, err_cap, "OOM allocating claimed bitmap");
		return 0;
	}

	/* Build claimed map + all 6 pointer site kinds ONLY across surviving tags & all BSPs */
	tg_walk_whole_map(mv, del_mask, claimed, &ptrs, NULL, NULL);

	runs = (struct tg_run *)malloc((size_t)run_cap * sizeof(runs[0]));
	if (!runs)
	{
		free(claimed);
		free(ptrs.items);
		return 0;
	}

	/* Run 0: fixed [0 .. hdr_end) */
	runs[run_cnt].old_start = 0u;
	runs[run_cnt].old_end = hdr_end;
	runs[run_cnt].new_start = 0u;
	run_cnt++;
	cursor = tg_align4(hdr_end);

	/* Construct 4B-aligned (relative to tag_data_offset) surviving runs, merging abutting ranges */
	{
		uint32_t pos = hdr_end;
		while (pos < mv->tag_data_size)
		{
			uint32_t s, e;
			while (pos < mv->tag_data_size && !claimed[pos]) pos++;
			if (pos >= mv->tag_data_size) break;
			s = pos & ~3u;
			if (s < hdr_end) s = hdr_end;
			while (pos < mv->tag_data_size && claimed[pos]) pos++;
			e = tg_align4(pos);
			if (e > mv->tag_data_size) e = mv->tag_data_size;
			if (run_cnt > 1 && s <= runs[run_cnt - 1].old_end)
			{
				if (e > runs[run_cnt - 1].old_end)
					runs[run_cnt - 1].old_end = e;
			}
			else
			{
				if (run_cnt >= run_cap)
				{
					int new_rcap = run_cap * 2;
					struct tg_run *tmp = (struct tg_run *)realloc(runs, (size_t)new_rcap * sizeof(runs[0]));
					if (!tmp)
					{
						free(runs);
						free(claimed);
						free(ptrs.items);
						if (err) snprintf(err, err_cap, "OOM growing compaction runs");
						return 0;
					}
					runs = tmp;
					run_cap = new_rcap;
				}
				runs[run_cnt].old_start = s;
				runs[run_cnt].old_end = e;
				runs[run_cnt].new_start = cursor;
				cursor = runs[run_cnt].new_start + tg_align4(e - s);
				run_cnt++;
			}
			pos = e;
		}
		/* Recompute monotonic new_starts cleanly after all merges */
		cursor = hdr_end;
		for (i = 1; i < run_cnt; i++)
		{
			cursor = tg_align4(cursor);
			runs[i].new_start = cursor;
			cursor += tg_align4(runs[i].old_end - runs[i].old_start);
		}
	}

	for (i = 0; i < mv->tag_count; i++)
	{
		if (del_mask[i])
			del_cnt++;
	}

	cursor = tg_align4(cursor);
	new_tag_size = tg_align4(cursor + (uint32_t)del_cnt * TGC_TOMBSTONE_SIZE);

	/* Enforce Tag Space + Largest BSP ceiling BEFORE writing */
	if (new_tag_size + mv->largest_bsp_size > mv->tag_space_limit)
	{
		if (err) snprintf(err, err_cap, "tag_data (%lu) + max_bsp (%lu) exceeds limit (%lu)",
			(unsigned long)new_tag_size, (unsigned long)mv->largest_bsp_size, (unsigned long)mv->tag_space_limit);
		free(runs);
		free(claimed);
		free(ptrs.items);
		return 0;
	}

	trailer_sz = (*io_size > mv->payload_end) ? (*io_size - mv->payload_end) : 0u;
	out_total = mv->tag_data_offset + new_tag_size + trailer_sz;
	new_buf = (uint8_t *)calloc(1u, out_total);
	if (!new_buf)
	{
		free(runs);
		free(claimed);
		free(ptrs.items);
		return 0;
	}

	/* Copy pre-tag region ([0 .. tag_data_offset)) */
	memcpy(new_buf, mv->data, mv->tag_data_offset);

	/* Copy surviving tag-data runs into compacted positions */
	for (i = 0; i < run_cnt; i++)
	{
		uint32_t len = runs[i].old_end - runs[i].old_start;
		memcpy(new_buf + mv->tag_data_offset + runs[i].new_start,
			mv->data + mv->tag_data_offset + runs[i].old_start,
			len);
	}

	/* Rebase ALL 6 pointer site kinds (tagData sites AND BSP tag_reference path pointers) */
	for (i = 0; i < ptrs.count; i++)
	{
		struct tg_ptr_site const *ps = &ptrs.items[i];
		uint32_t write_foff = ps->field_foff;
		uint32_t old_rel, new_rel;

		if (ps->kind != TGC_PTR_BSP_REF_PATH)
		{
			uint32_t fld_rel = ps->field_foff - mv->tag_data_offset;
			uint32_t mapped_fld = tg_remap_rel(runs, run_cnt, fld_rel);
			if (mapped_fld == 0xFFFFFFFFu)
				continue;
			write_foff = mv->tag_data_offset + mapped_fld;
		}
		if (ps->target_va < mv->base_va)
			continue;
		old_rel = ps->target_va - mv->base_va;
		if (old_rel >= mv->tag_data_size)
			continue;
		new_rel = tg_remap_rel(runs, run_cnt, old_rel);
		if (new_rel != 0xFFFFFFFFu)
		{
			tg_w32(new_buf + write_foff, mv->base_va + new_rel);
		}
		else if (ps->kind == TGC_PTR_REF_PATH || ps->kind == TGC_PTR_BSP_REF_PATH)
		{
			/* Fallback: if ref points to a valid tag entry's path that moved, resolve target_va */
			tg_w32(new_buf + write_foff, 0u);
		}
	}

	/* Write one UNIQUE, non-overlapping 68-byte 'wind' tombstone per deleted tag slot */
	{
		uint32_t tomb_rel = cursor;
		for (i = 0; i < mv->tag_count; i++)
		{
			uint32_t io_new, orig_tid;
			if (!del_mask[i])
				continue;
			io_new = mv->tag_data_offset + 0x28u + (uint32_t)i * 32u;
			orig_tid = tg_r32(new_buf + io_new + 0x0Cu);
			memset(new_buf + mv->tag_data_offset + tomb_rel, 0, 64u);
			memcpy(new_buf + mv->tag_data_offset + tomb_rel + 64u, "~\0\0\0", 4u);

			tg_w32(new_buf + io_new + 0x00u, TGC_WIND_MAGIC);
			tg_w32(new_buf + io_new + 0x04u, 0xFFFFFFFFu);
			tg_w32(new_buf + io_new + 0x08u, 0xFFFFFFFFu);
			tg_w32(new_buf + io_new + 0x0Cu, orig_tid);
			tg_w32(new_buf + io_new + 0x10u, mv->base_va + tomb_rel + 64u);
			tg_w32(new_buf + io_new + 0x14u, mv->base_va + tomb_rel);
			tg_w32(new_buf + io_new + 0x18u, 0u);
			tg_w32(new_buf + io_new + 0x1Cu, 0u);

			tomb_rel += TGC_TOMBSTONE_SIZE;
		}
	}

	/* Preserve optional trailing .yelo blob and update headers */
	if (trailer_sz > 0)
		memcpy(new_buf + mv->tag_data_offset + new_tag_size, mv->data + mv->payload_end, trailer_sz);

	tg_w32(new_buf + 0x14u, new_tag_size);
	tg_w32(new_buf + 0x08u, mv->tag_data_offset + new_tag_size);
	if (mv->has_yelo && trailer_sz > 0)
		tg_w32(new_buf + 0x88u, mv->tag_data_offset + new_tag_size);

	{
		uint32_t saved_tag = (mv->tag_data_size > new_tag_size) ? (mv->tag_data_size - new_tag_size) : 0u;
		free(*io_buf);
		*io_buf = new_buf;
		*io_size = out_total;
		free(runs);
		free(claimed);
		free(ptrs.items);
		return saved_tag ? saved_tag : 1u;
	}
}

/* ---------- CRC32 Finalizer (CE v609 & MCC v13) */

static uint32_t tg_compute_crc32(struct tg_map_view const *mv)
{
	uint32_t crc = 0xFFFFFFFFu;
	int bi;

	if (!mv->is_mcc)
	{
		uint32_t checksum_offset = 0x800u;
		for (bi = 0; bi < mv->bsp_count; bi++)
		{
			struct tg_bsp_info const *b = &mv->bsps[bi];
			if ((uint64_t)checksum_offset + b->size <= mv->size)
				crc = tg_crc32_update(crc, mv->data + checksum_offset, b->size);
			checksum_offset += b->size;
		}
	}
	else
	{
		for (bi = 0; bi < mv->bsp_count; bi++)
		{
			struct tg_bsp_info const *b = &mv->bsps[bi];
			if (b->ext_vtx_sz > 0 && b->ext_vtx_off >= 0x800u &&
				(uint64_t)b->ext_vtx_off + b->ext_vtx_sz <= mv->size)
			{
				crc = tg_crc32_update(crc, mv->data + b->ext_vtx_off, b->ext_vtx_sz);
			}
			if ((uint64_t)b->start + b->size <= mv->size)
				crc = tg_crc32_update(crc, mv->data + b->start, b->size);
		}
	}

	if (mv->model_data_size > 0 && mv->model_data_offset >= 0x800u &&
		(uint64_t)mv->model_data_offset + mv->model_data_size <= mv->size)
	{
		crc = tg_crc32_update(crc, mv->data + mv->model_data_offset, mv->model_data_size);
	}

	if ((uint64_t)mv->tag_data_offset + mv->tag_data_size <= mv->size)
		crc = tg_crc32_update(crc, mv->data + mv->tag_data_offset, mv->tag_data_size);

	return (mv->is_mcc && crc == 0u) ? 1u : crc;
}

int openforge_tag_gc_update_crc32_in_buffer(
	uint8_t *map_buf,
	uint32_t map_size)
{
	struct tg_map_view mv;
	if (!tg_parse_map_view(map_buf, map_size, &mv, NULL, 0))
		return 0;
	tg_w32(map_buf + 0x64u, tg_compute_crc32(&mv));
	return 1;
}

/* ---------- Public Safe Delete Entry Point */

int openforge_tag_gc_delete_from_buffer(
	uint8_t **io_buf,
	uint32_t *io_size,
	uint32_t *io_tag_data_offset,
	int32_t const *root_indices,
	int root_count,
	struct openforge_tag_gc_impact *out_stats,
	char *err,
	size_t err_cap)
{
	struct tg_map_view mv;
	uint8_t *del_mask = NULL;
	uint32_t old_tcnt, t1_saved = 0, t3_saved = 0, t2_saved = 0;
	struct openforge_tag_gc_impact stats;
	int i;

	if (err && err_cap > 0) err[0] = '\0';
	if (out_stats) memset(out_stats, 0, sizeof(*out_stats));
	if (!io_buf || !*io_buf || !io_size || !root_indices || root_count <= 0)
	{
		if (err) snprintf(err, err_cap, "invalid arguments to tag GC");
		return 0;
	}

	if (!tg_parse_map_view(*io_buf, *io_size, &mv, err, err_cap))
		return 0;
	old_tcnt = (uint32_t)mv.tag_count;

	del_mask = (uint8_t *)calloc((size_t)mv.tag_count, 1u);
	if (!del_mask)
		return 0;

	if (!tg_compute_closure(&mv, root_indices, root_count, del_mask, &stats))
	{
		free(del_mask);
		if (err) snprintf(err, err_cap, "no deletable tags in closure (root may be scenario/sbsp/globals)");
		return 0;
	}

	/* Ordered cleanup: scenario placements first (descending), then global ref scrub & reflexive compaction */
	tg_clean_scenario_placements(&mv, del_mask);
	tg_scrub_all_deleted_refs(&mv, del_mask);

	/* Re-check any item_collection emptied by scrubbing */
	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t prim = tg_r32(mv.data + tg_entry_foff(&mv, i) + 0x00u);
		if (!del_mask[i] && prim == 'itmc' && tg_itmc_all_perms_deleted(&mv, i, del_mask))
		{
			del_mask[i] = 1;
			stats.total_exclusive_tags++;
		}
	}
	if (mv.bsp_count >= 0)
	{
		tg_clean_scenario_placements(&mv, del_mask);
		tg_scrub_all_deleted_refs(&mv, del_mask);
	}

	/* Tier 1: Cut exclusive raw bitmap/sound media in [bspEnd .. modelDataOffset) */
	t1_saved = tg_apply_tier1_raw_cuts(io_buf, io_size, &mv, del_mask);
	if (!tg_parse_map_view(*io_buf, *io_size, &mv, err, err_cap))
	{
		free(del_mask);
		return 0;
	}

	/* Tier 3: Repack surviving mod2 vertex + triangle pools */
	t3_saved = tg_apply_tier3_model_repack(io_buf, io_size, &mv, del_mask);
	if (!tg_parse_map_view(*io_buf, *io_size, &mv, err, err_cap))
	{
		free(del_mask);
		return 0;
	}

	/* Tier 2: Unique 68B 'wind' tombstones + 4B tag compaction + 6-site pointer rebasing */
	t2_saved = tg_apply_tier2_tombstone_and_compact(io_buf, io_size, &mv, del_mask, err, err_cap);
	if (!t2_saved)
	{
		free(del_mask);
		return 0;
	}

	/* Finalize CRC32 & re-verify 10 invariants */
	if (!tg_parse_map_view(*io_buf, *io_size, &mv, err, err_cap))
	{
		free(del_mask);
		return 0;
	}
	tg_w32(*io_buf + 0x64u, tg_compute_crc32(&mv));
	if (io_tag_data_offset)
		*io_tag_data_offset = mv.tag_data_offset;

	{
		int32_t *tlist = (int32_t *)malloc((size_t)mv.tag_count * sizeof(int32_t));
		int tc = 0;
		if (tlist)
		{
			for (i = 0; i < mv.tag_count; i++)
			{
				if (del_mask[i]) tlist[tc++] = i;
			}
		}
		if (!openforge_tag_gc_verify_invariants(*io_buf, *io_size, old_tcnt, tlist, tc, err, err_cap))
		{
			free(tlist);
			free(del_mask);
			return 0;
		}
		free(tlist);
	}

	stats.reclaim_raw_bytes = t1_saved;
	stats.reclaim_model_bytes = t3_saved;
	if (out_stats)
		*out_stats = stats;

	free(del_mask);
	return 1;
}

/* ---------- Map-wide 10-Invariant Verifier */

int openforge_tag_gc_verify_invariants(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint32_t expected_tag_count,
	int32_t const *expected_tombstones,
	int expected_tombstone_count,
	char *err,
	size_t err_cap)
{
	struct tg_map_view mv;
	uint32_t crc, hdr_crc, hdr_end;
	int32_t i;
	int k;
	uint8_t *tomb_claimed = NULL;

	if (err && err_cap > 0) err[0] = '\0';
	if (!tg_parse_map_view((uint8_t *)map_buf, map_size, &mv, err, err_cap))
		return 0;

	/* 1. Tag count unchanged */
	if (expected_tag_count > 0 && (uint32_t)mv.tag_count != expected_tag_count)
	{
		if (err) snprintf(err, err_cap, "invariant 1 fail: tag_count=%ld expected %lu",
			(long)mv.tag_count, (unsigned long)expected_tag_count);
		return 0;
	}

	/* 2 & 3. Tag ID slot integrity + valid paths */
	hdr_end = 0x28u + (uint32_t)mv.tag_count * 32u;
	tomb_claimed = (uint8_t *)calloc(mv.tag_data_size, 1u);
	if (!tomb_claimed)
		return 0;

	for (i = 0; i < mv.tag_count; i++)
	{
		uint32_t io = tg_entry_foff(&mv, i);
		uint32_t prim = tg_r32(mv.data + io + 0x00u);
		uint32_t tid = tg_r32(mv.data + io + 0x0Cu);
		uint32_t pva = tg_r32(mv.data + io + 0x10u);
		uint32_t dva = tg_r32(mv.data + io + 0x14u);
		uint32_t is_ext = tg_r32(mv.data + io + 0x18u);
		char const *nm = tg_entry_name(&mv, i);

		if ((int32_t)(tid & 0xFFFFu) != i)
		{
			free(tomb_claimed);
			if (err) snprintf(err, err_cap, "invariant 3 fail: entry %ld tagId=0x%08lX slot mismatch",
				(long)i, (unsigned long)tid);
			return 0;
		}
		if (!nm || pva < mv.base_va + hdr_end)
		{
			free(tomb_claimed);
			if (err) snprintf(err, err_cap, "invariant 3 fail: entry %ld invalid path VA 0x%08lX",
				(long)i, (unsigned long)pva);
			return 0;
		}
		if (prim != TGC_SBSP_MAGIC && !tg_entry_is_external_index_only(prim, is_ext))
		{
			if (dva < mv.base_va + hdr_end || dva >= mv.base_va + mv.tag_data_size)
			{
				free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 4 fail: entry %ld ('%s') root VA 0x%08lX out of bounds",
					(long)i, nm, (unsigned long)dva);
				return 0;
			}
			if (((dva - mv.base_va) & 3u) != 0u)
			{
				free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 7 fail: entry %ld root rel offset 0x%lX not 4B-aligned",
					(long)i, (unsigned long)(dva - mv.base_va));
				return 0;
			}
		}
		if (nm[0] == '~' && nm[1] == '\0')
		{
			uint32_t trel = dva - mv.base_va;
			uint32_t b;
			if (prim != TGC_WIND_MAGIC || is_ext != 0 || trel + TGC_TOMBSTONE_SIZE > mv.tag_data_size)
			{
				free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 3 fail: malformed tombstone at %ld", (long)i);
				return 0;
			}
			for (b = 0; b < TGC_TOMBSTONE_SIZE; b++)
			{
				if (tomb_claimed[trel + b])
				{
					free(tomb_claimed);
					if (err) snprintf(err, err_cap, "invariant 4 fail: overlapping tombstone at %ld", (long)i);
					return 0;
				}
				tomb_claimed[trel + b] = 1;
			}
		}
	}

	if (expected_tombstones && expected_tombstone_count > 0)
	{
		for (k = 0; k < expected_tombstone_count; k++)
		{
			int32_t ti = expected_tombstones[k];
			if (!tg_entry_is_tombstone(&mv, ti))
			{
				free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 3 fail: expected slot %ld to be tombstoned", (long)ti);
				return 0;
			}
		}
	}

	/* 5 & 6. Walk every live tag + BSP: verify zero dangling refs to tombstones & zero overlaps */
	{
		struct tg_ptr_vec ptrs = { 0 };
		uint8_t *live_claimed = (uint8_t *)calloc(mv.tag_data_size, 1u);
		if (!live_claimed)
		{
			free(tomb_claimed);
			return 0;
		}
		tg_walk_whole_map(&mv, NULL, live_claimed, &ptrs, NULL, NULL);
		/* Note: tombstones themselves are 'wind' entries whose root/path sit AFTER live runs cleanly; check
		   that no non-'wind' live tag overlaps a tombstone's 68B region */
		for (i = 0; i < mv.tag_count; i++)
		{
			uint32_t io = tg_entry_foff(&mv, i);
			uint32_t prim = tg_r32(mv.data + io + 0x00u);
			uint32_t dva = tg_r32(mv.data + io + 0x14u);
			uint32_t is_ext = tg_r32(mv.data + io + 0x18u);
			if (tg_entry_is_tombstone(&mv, i)) continue;
			if (prim != TGC_SBSP_MAGIC && !tg_entry_is_external_index_only(prim, is_ext))
			{
				uint32_t rel = dva - mv.base_va;
				if (dva < mv.base_va || rel >= mv.tag_data_size)
				{
					free(live_claimed); free(ptrs.items); free(tomb_claimed);
					if (err) snprintf(err, err_cap, "invariant 4 fail: live tag %ld has out-of-bounds VA 0x%08lX", (long)i, (unsigned long)dva);
					return 0;
				}
				if (tomb_claimed[rel] || (rel + 3u < mv.tag_data_size &&
					(tomb_claimed[rel + 1u] || tomb_claimed[rel + 2u] || tomb_claimed[rel + 3u])))
				{
					free(live_claimed); free(ptrs.items); free(tomb_claimed);
					if (err) snprintf(err, err_cap, "invariant 4 fail: live tag %ld overlaps tombstone", (long)i);
					return 0;
				}
			}
		}
		for (k = 0; k < ptrs.count; k++)
		{
			uint32_t va = ptrs.items[k].target_va;
			if (va < mv.base_va || va - mv.base_va >= mv.tag_data_size)
			{
				free(live_claimed); free(ptrs.items); free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 6 fail: out-of-bounds pointer VA 0x%08lX", (unsigned long)va);
				return 0;
			}
			if (tomb_claimed[va - mv.base_va])
			{
				free(live_claimed); free(ptrs.items); free(tomb_claimed);
				if (err) snprintf(err, err_cap, "invariant 5 fail: pointer VA 0x%08lX lands in tombstone", (unsigned long)va);
				return 0;
			}
		}
		free(live_claimed);
		free(ptrs.items);
	}
	free(tomb_claimed);

	/* 8. Tag + Largest BSP space check */
	if (mv.tag_data_size + mv.largest_bsp_size > mv.tag_space_limit)
	{
		if (err) snprintf(err, err_cap, "invariant 8 fail: %lu + %lu > %lu",
			(unsigned long)mv.tag_data_size, (unsigned long)mv.largest_bsp_size, (unsigned long)mv.tag_space_limit);
		return 0;
	}

	/* 9. Header CRC32 check */
	crc = tg_compute_crc32(&mv);
	hdr_crc = tg_r32(mv.data + 0x64u);
	if (crc != hdr_crc)
	{
		if (err) snprintf(err, err_cap, "invariant 9 fail: CRC32 0x%08lX != 0x%08lX",
			(unsigned long)hdr_crc, (unsigned long)crc);
		return 0;
	}

	/* 10. OpenCE cache_file_identify round-trip check for CE maps */
	if (!mv.is_mcc)
	{
		struct forge_byte_buf mem_wrap;
		struct cache_file_source mem_src;
		struct cache_file_identity cid;
		mem_wrap.data = mv.data;
		mem_wrap.size = mv.size;
		mem_wrap.capacity = mv.size;
		mem_src.context = &mem_wrap;
		mem_src.read = tg_mem_src_read;
		mem_src.size = mv.size;
		memset(&cid, 0, sizeof(cid));
		if (cache_file_identify(&mem_src, &cid) != _cache_file_status_ok)
		{
			if (err) snprintf(err, err_cap, "invariant 10 fail: cache_file_identify rejected buffer");
			return 0;
		}
	}

	return 1;
}

/* ---------- Queued Op Applicator (CE Baker + MCC Updater) */

static int tg_find_tag_in_view(struct tg_map_view const *mv, uint32_t group_tag, char const *path)
{
	int32_t i;
	for (i = 0; i < mv->tag_count; i++)
	{
		uint32_t prim;
		char const *nm;
		if (tg_entry_is_tombstone(mv, i))
			continue;
		prim = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u);
		nm = tg_entry_name(mv, i);
		if (prim == group_tag && nm && _stricmp(nm, path) == 0)
			return i;
	}
	return -1;
}

static void tg_write_tag_ref_entry(
	struct tg_map_view *mv,
	uint32_t ref_foff,
	int32_t dst_tag_idx)
{
	uint32_t io;
	if (!mv || !ref_foff || dst_tag_idx < 0 || dst_tag_idx >= mv->tag_count)
		return;
	io = tg_entry_foff(mv, dst_tag_idx);
	tg_w32(mv->data + ref_foff + 0x00u, tg_r32(mv->data + io + 0x00u));
	tg_w32(mv->data + ref_foff + 0x04u, tg_r32(mv->data + io + 0x10u));
	tg_w32(mv->data + ref_foff + 0x08u, 0u);
	tg_w32(mv->data + ref_foff + 0x0Cu, tg_r32(mv->data + io + 0x0Cu));
}

static int tg_itmc_references_tag(
	struct tg_map_view const *mv,
	int32_t itmc_idx,
	int32_t target_idx)
{
	uint32_t io, dva, foff, pva, pfoff;
	int32_t pcnt, pi;
	if (itmc_idx < 0 || itmc_idx >= mv->tag_count)
		return 0;
	io = tg_entry_foff(mv, itmc_idx);
	if (tg_r32(mv->data + io + 0x00u) != 'itmc')
		return 0;
	dva = tg_r32(mv->data + io + 0x14u);
	foff = tg_va_to_foff(mv, dva, 92u);
	if (!foff)
		return 0;
	pcnt = tg_rs32(mv->data + foff + 0x00u);
	pva = tg_r32(mv->data + foff + 0x04u);
	pfoff = (pcnt > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pcnt * 84u) : 0u;
	if (!pfoff)
		return 0;
	for (pi = 0; pi < pcnt; pi++)
	{
		uint32_t th = tg_r32(mv->data + pfoff + (uint32_t)pi * 84u + 0x30u);
		if (th != TGC_NULL_TAG_ID && (int32_t)(th & 0xFFFFu) == target_idx)
			return 1;
	}
	return 0;
}

static int tg_apply_reassign_ops(struct tg_map_view *mv)
{
	int oi, changed = 0;
	for (oi = 0; oi < s_op_count; oi++)
	{
		struct openforge_tag_gc_op const *op = &s_ops[oi];
		int32_t old_idx, new_idx, new_itmc_idx = -1, i;
		if (!op->active || op->kind != OF_TAG_OP_REASSIGN_START)
			continue;
		old_idx = tg_find_tag_in_view(mv, op->group_tag, op->target_path);
		new_idx = tg_find_tag_in_view(mv, op->group_tag, op->replace_path);
		if (old_idx < 0 || new_idx < 0 || old_idx == new_idx)
			continue;
		changed = 1;

		for (i = 0; i < mv->tag_count; i++)
		{
			if (!tg_entry_is_tombstone(mv, i) && tg_itmc_references_tag(mv, i, new_idx))
			{
				new_itmc_idx = i;
				break;
			}
		}

		/* Reassign scnr.scenario_starting_equipment item_collection[6] */
		{
			uint32_t se_off = (uint32_t)offsetof(struct scenario, scenario_starting_equipment);
			int32_t se_cnt = tg_rs32(mv->data + mv->scnr_foff + se_off + 0u);
			uint32_t se_va = tg_r32(mv->data + mv->scnr_foff + se_off + 4u);
			uint32_t se_stride = (uint32_t)sizeof(struct scenario_starting_equipment);
			uint32_t se_foff = (se_cnt > 0) ? tg_va_to_foff(mv, se_va, (uint32_t)se_cnt * se_stride) : 0u;
			int32_t si;
			for (si = 0; si < se_cnt && se_foff; si++)
			{
				int slot;
				uint32_t row_f = se_foff + (uint32_t)si * se_stride + (uint32_t)offsetof(struct scenario_starting_equipment, item_collection);
				for (slot = 0; slot < 6; slot++)
				{
					uint32_t rf = row_f + (uint32_t)slot * 16u;
					uint32_t th = tg_r32(mv->data + rf + 0x0Cu);
					int32_t tidx = (th != TGC_NULL_TAG_ID) ? (int32_t)(th & 0xFFFFu) : -1;
					if (tidx < 0 || tidx >= mv->tag_count)
						continue;
					if (tidx == old_idx)
					{
						tg_write_tag_ref_entry(mv, rf, new_idx);
					}
					else if (tg_itmc_references_tag(mv, tidx, old_idx))
					{
						if (new_itmc_idx >= 0)
						{
							tg_write_tag_ref_entry(mv, rf, new_itmc_idx);
						}
						else
						{
							uint32_t idva = tg_r32(mv->data + tg_entry_foff(mv, tidx) + 0x14u);
							uint32_t ifoff = tg_va_to_foff(mv, idva, 92u);
							if (ifoff)
							{
								int32_t pcnt = tg_rs32(mv->data + ifoff + 0x00u);
								uint32_t pva = tg_r32(mv->data + ifoff + 0x04u);
								uint32_t pfoff = (pcnt > 0) ? tg_va_to_foff(mv, pva, (uint32_t)pcnt * 84u) : 0u;
								int32_t pi;
								for (pi = 0; pi < pcnt && pfoff; pi++)
								{
									uint32_t pf = pfoff + (uint32_t)pi * 84u + 0x24u;
									uint32_t pth = tg_r32(mv->data + pf + 0x0Cu);
									if (pth != TGC_NULL_TAG_ID && (int32_t)(pth & 0xFFFFu) == old_idx)
										tg_write_tag_ref_entry(mv, pf, new_idx);
								}
							}
						}
					}
				}
			}
		}

		/* Reassign matg.weapon_list references from old_idx -> new_idx */
		for (i = 0; i < mv->tag_count; i++)
		{
			if (!tg_entry_is_tombstone(mv, i) && tg_r32(mv->data + tg_entry_foff(mv, i) + 0x00u) == 'matg')
			{
				uint32_t mdva = tg_r32(mv->data + tg_entry_foff(mv, i) + 0x14u);
				uint32_t mfoff = tg_va_to_foff(mv, mdva, (uint32_t)sizeof(struct game_globals));
				if (mfoff)
				{
					uint32_t wl_off = (uint32_t)offsetof(struct game_globals, weapon_list);
					int32_t wc = tg_rs32(mv->data + mfoff + wl_off + 0u);
					uint32_t wva = tg_r32(mv->data + mfoff + wl_off + 4u);
					uint32_t wfoff = (wc > 0) ? tg_va_to_foff(mv, wva, (uint32_t)wc * 16u) : 0u;
					int32_t wi;
					for (wi = 0; wi < wc && wfoff; wi++)
					{
						uint32_t wf = wfoff + (uint32_t)wi * 16u;
						uint32_t th = tg_r32(mv->data + wf + 0x0Cu);
						if (th != TGC_NULL_TAG_ID && (int32_t)(th & 0xFFFFu) == old_idx)
							tg_write_tag_ref_entry(mv, wf, new_idx);
					}
				}
				break;
			}
		}
	}
	return changed;
}

int openforge_tag_gc_apply_queued_to_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	char const *extra_purge_sky_path,
	char *err,
	size_t err_cap)
{
	int32_t roots[OPENFORGE_TAG_GC_MAX_PENDING + 4];
	int root_cnt = 0;
	int i;
	struct tg_map_view mv;
	uint32_t tag_data_offset;

	if (!out || !out->data || !io_tag_data_offset || !io_scnr_off)
		return 0;
	tag_data_offset = *io_tag_data_offset;

	/* Stamp header extents so tg_parse_map_view sees accurate current offsets */
	tg_w32(out->data + 0x10u, tag_data_offset);
	tg_w32(out->data + 0x08u, out->size);
	if (out->size > tag_data_offset)
		tg_w32(out->data + 0x14u, out->size - tag_data_offset);

	if (!tg_parse_map_view(out->data, out->size, &mv, err, err_cap))
		return 0;

	/* 0. Apply start-weapon / matg reassignments before deletion */
	tg_apply_reassign_ops(&mv);

	/* 1. Execute queued swaps first (remap refs -> new tag, enqueue old tag for auto-purge if requested) */
	for (i = 0; i < s_op_count; i++)
	{
		struct openforge_tag_gc_op const *op = &s_ops[i];
		int32_t old_idx, new_idx;
		if (!op->active || op->kind != OF_TAG_OP_SWAP)
			continue;
		old_idx = tg_find_tag_in_view(&mv, op->group_tag, op->target_path);
		new_idx = tg_find_tag_in_view(&mv, op->group_tag, op->replace_path);
		if (new_idx < 0)
		{
			new_idx = openforge_cb_import_donor_tag_ex(
				out, io_tag_data_offset, *io_scnr_off, op->group_tag, op->replace_path,
				op->replace_source_map[0] ? op->replace_source_map : NULL, 1);
			tag_data_offset = *io_tag_data_offset;
			tg_w32(out->data + 0x10u, tag_data_offset);
			tg_w32(out->data + 0x08u, out->size);
			if (out->size > tag_data_offset)
				tg_w32(out->data + 0x14u, out->size - tag_data_offset);
			if (!tg_parse_map_view(out->data, out->size, &mv, err, err_cap))
				return 0;
		}
		if (old_idx >= 0 && new_idx >= 0 && old_idx != new_idx)
		{
			tg_remap_refs_in_buffer_ex(out->data, out->size, old_idx, new_idx, !op->auto_purge_old);
			if (op->auto_purge_old && root_cnt < OPENFORGE_TAG_GC_MAX_PENDING)
				roots[root_cnt++] = old_idx;
		}
	}

	/* 2. Collect queued deletes + extra auto-purged sky */
	for (i = 0; i < s_op_count; i++)
	{
		struct openforge_tag_gc_op const *op = &s_ops[i];
		int32_t idx;
		if (!op->active || op->kind != OF_TAG_OP_DELETE)
			continue;
		idx = tg_find_tag_in_view(&mv, op->group_tag, op->target_path);
		if (idx >= 0 && root_cnt < OPENFORGE_TAG_GC_MAX_PENDING)
			roots[root_cnt++] = idx;
	}
	if (extra_purge_sky_path && extra_purge_sky_path[0])
	{
		int32_t sidx = tg_find_tag_in_view(&mv, 'sky ', extra_purge_sky_path);
		if (sidx >= 0 && root_cnt < OPENFORGE_TAG_GC_MAX_PENDING + 2)
			roots[root_cnt++] = sidx;
	}

	if (root_cnt == 0)
		return 1;

	if (!openforge_tag_gc_delete_from_buffer(
			&out->data, &out->size, io_tag_data_offset, roots, root_cnt, NULL, err, err_cap))
	{
		out->capacity = out->size;
		return 0;
	}
	out->capacity = out->size;
	if (tg_parse_map_view(out->data, out->size, &mv, NULL, 0))
		*io_scnr_off = mv.scnr_foff - mv.tag_data_offset;
	return 1;
}

int openforge_tag_gc_apply_queued_to_mcc(
	uint8_t **io_buf,
	uint32_t *io_size,
	char *err,
	size_t err_cap)
{
	struct tg_map_view mv;
	int32_t roots[OPENFORGE_TAG_GC_MAX_PENDING];
	int root_cnt = 0, i, modified = 0;
	uint32_t toff;

	if (!io_buf || !*io_buf || !io_size)
		return 0;
	if (!tg_parse_map_view(*io_buf, *io_size, &mv, err, err_cap))
		return 0;
	if (!mv.is_mcc)
		return 0;

	modified |= tg_apply_reassign_ops(&mv);

	/* MCC v13 currently supports in-place SWAP (to existing map tags) + full DELETE / 3-Tier GC */
	for (i = 0; i < s_op_count; i++)
	{
		struct openforge_tag_gc_op const *op = &s_ops[i];
		if (!op->active)
			continue;
		if (op->kind == OF_TAG_OP_SWAP)
		{
			int32_t old_idx = tg_find_tag_in_view(&mv, op->group_tag, op->target_path);
			int32_t new_idx = tg_find_tag_in_view(&mv, op->group_tag, op->replace_path);
			if (old_idx >= 0 && new_idx >= 0 && old_idx != new_idx)
			{
				tg_remap_refs_in_buffer_ex(*io_buf, *io_size, old_idx, new_idx, !op->auto_purge_old);
				modified = 1;
				if (op->auto_purge_old && root_cnt < OPENFORGE_TAG_GC_MAX_PENDING)
					roots[root_cnt++] = old_idx;
			}
		}
		else if (op->kind == OF_TAG_OP_DELETE)
		{
			int32_t idx = tg_find_tag_in_view(&mv, op->group_tag, op->target_path);
			if (idx >= 0 && root_cnt < OPENFORGE_TAG_GC_MAX_PENDING)
				roots[root_cnt++] = idx;
		}
	}

	if (root_cnt == 0)
	{
		if (modified)
			openforge_tag_gc_update_crc32_in_buffer(*io_buf, *io_size);
		return 1;
	}
	toff = mv.tag_data_offset;
	return openforge_tag_gc_delete_from_buffer(io_buf, io_size, &toff, roots, root_cnt, NULL, err, err_cap);
}

/* ---------- CLI Self-Test: --openforge-tag-gc-test <bloodgulch_map> <a10_map> <out_map> */

int openforge_tag_gc_run_self_test(
	char const *bloodgulch_path,
	char const *a10_path,
	char const *out_map_path,
	char *err,
	size_t err_cap)
{
	uint8_t *raw = NULL, *ce_buf = NULL;
	uint32_t raw_sz = 0, ce_sz = 0, toff = 0, orig_file_sz, orig_tag_cnt;
	int32_t ver, hog_idx = -1;
	struct tg_map_view mv;
	struct openforge_tag_gc_impact imp1, imp2;
	FILE *f;

	if (err && err_cap > 0) err[0] = '\0';
	if (!bloodgulch_path || !a10_path || !out_map_path)
	{
		if (err) snprintf(err, err_cap, "missing map paths");
		return 0;
	}

	if (!tg_read_file(bloodgulch_path, &raw, &raw_sz))
	{
		if (err) snprintf(err, err_cap, "cannot read %s", bloodgulch_path);
		return 0;
	}
	ver = tg_rs32(raw + 0x04u);
	if (ver == CACHE_FILE_VERSION_XBOX)
	{
		if (!openforge_transcode_xbox_v5_to_ce_v609(raw, raw_sz, &ce_buf, &ce_sz, err, err_cap))
		{
			free(raw);
			return 0;
		}
		free(raw);
	}
	else if (ver == 609)
	{
		ce_buf = raw;
		ce_sz = raw_sz;
	}
	else
	{
		free(raw);
		if (err) snprintf(err, err_cap, "unexpected version %ld", (long)ver);
		return 0;
	}

	if (!tg_parse_map_view(ce_buf, ce_sz, &mv, err, err_cap))
	{
		free(ce_buf);
		return 0;
	}
	orig_file_sz = ce_sz;
	orig_tag_cnt = (uint32_t)mv.tag_count;
	toff = mv.tag_data_offset;

	/* Case A: Delete Warthog ('vehi') with full Tier 1 + Tier 2 + Tier 3 GC */
	hog_idx = tg_find_tag_in_view(&mv, 'vehi', "vehicles\\warthog\\mp_warthog");
	if (hog_idx < 0)
		hog_idx = tg_find_tag_in_view(&mv, 'vehi', "vehicles\\warthog\\warthog");
	if (hog_idx < 0)
	{
		free(ce_buf);
		if (err) snprintf(err, err_cap, "warthog tag not found in %s", bloodgulch_path);
		return 0;
	}

	if (!openforge_tag_gc_delete_from_buffer(&ce_buf, &ce_sz, &toff, &hog_idx, 1, &imp1, err, err_cap))
	{
		free(ce_buf);
		return 0;
	}
	printf("  [Case A] Delete Warthog GC: excl=%d (mod2=%d bitm=%d snd=%d) kept=%d raw=%luB tag=%luB mod2=%luB file=%lu->%luB\n",
		imp1.total_exclusive_tags, imp1.count_mod2, imp1.count_bitm, imp1.count_snd,
		imp1.shared_tags_kept, (unsigned long)imp1.reclaim_raw_bytes,
		(unsigned long)imp1.reclaim_tag_bytes, (unsigned long)imp1.reclaim_model_bytes,
		(unsigned long)orig_file_sz, (unsigned long)ce_sz);
	if (imp1.total_exclusive_tags < 5 || imp1.count_mod2 < 1 || imp1.reclaim_raw_bytes == 0 ||
		imp1.reclaim_tag_bytes == 0 || imp1.reclaim_model_bytes == 0 || ce_sz >= orig_file_sz)
	{
		free(ce_buf);
		if (err) snprintf(err, err_cap, "Case A failed reclamation assertions");
		return 0;
	}

	/* Case B: Cross-map Sky Swap (a10 sky\space\space -> Blood Gulch) + Auto-Purge Old Sky */
	{
		struct forge_byte_buf out;
		uint32_t scnr_off, old_sky_idx = 0xFFFFFFFFu;
		int32_t new_sky_idx;
		uint32_t pre_swap_cnt;
		int32_t purge_root;

		if (!tg_parse_map_view(ce_buf, ce_sz, &mv, err, err_cap))
		{
			free(ce_buf);
			return 0;
		}
		scnr_off = mv.scnr_foff - mv.tag_data_offset;
		{
			int32_t sref_cnt = tg_rs32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 0u);
			uint32_t sref_va = tg_r32(mv.data + mv.scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
			uint32_t sref_foff = (sref_cnt > 0) ? tg_va_to_foff(&mv, sref_va, 16u) : 0u;
			if (!sref_foff)
			{
				free(ce_buf);
				if (err) snprintf(err, err_cap, "no sky_references in bloodgulch");
				return 0;
			}
			old_sky_idx = tg_r32(mv.data + sref_foff + 0x0Cu) & 0xFFFFu;
		}

		out.data = ce_buf;
		out.size = ce_sz;
		out.capacity = ce_sz;
		new_sky_idx = openforge_cb_import_donor_tag_ex(
			&out, &toff, scnr_off, 'sky ', "sky\\space\\space", a10_path, 1);
		ce_buf = out.data;
		ce_sz = out.size;
		if (new_sky_idx < 0)
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, "failed importing sky\\space\\space from %s", a10_path);
			return 0;
		}
		tg_w32(ce_buf + 0x14u, ce_sz - toff);
		if (!tg_parse_map_view(ce_buf, ce_sz, &mv, err, err_cap))
		{
			free(ce_buf);
			return 0;
		}
		pre_swap_cnt = (uint32_t)mv.tag_count;

		openforge_tag_gc_remap_refs_in_buffer(ce_buf, ce_sz, (int32_t)old_sky_idx, new_sky_idx);
		purge_root = (int32_t)old_sky_idx;
		if (!openforge_tag_gc_delete_from_buffer(&ce_buf, &ce_sz, &toff, &purge_root, 1, &imp2, err, err_cap))
		{
			free(ce_buf);
			return 0;
		}
		if (!openforge_tag_gc_verify_invariants(ce_buf, ce_sz, pre_swap_cnt, &purge_root, 1, err, err_cap))
		{
			free(ce_buf);
			return 0;
		}
		printf("  [Case B] Sky Swap (a10 space sky -> BG): new_idx=%ld old_sky_idx=%lu purged=%d tags (raw=%luB tag=%luB) final_tags=%ld\n",
			(long)new_sky_idx, (unsigned long)old_sky_idx, imp2.total_exclusive_tags,
			(unsigned long)imp2.reclaim_raw_bytes, (unsigned long)imp2.reclaim_tag_bytes,
			(long)mv.tag_count);
		(void)orig_tag_cnt;
	}

	/* Case C: Delete Assault Rifle on fresh Blood Gulch copy & check starting equipment + shared kept */
	{
		uint8_t *raw_c = NULL, *ce_c = NULL;
		uint32_t raw_csz = 0, ce_csz = 0, toff_c = 0, orig_c_sz;
		int32_t ver_c, ar_idx;
		struct tg_map_view mv_c;
		struct openforge_tag_gc_impact imp_pre, imp_c;

		if (!tg_read_file(bloodgulch_path, &raw_c, &raw_csz))
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case C cannot reread %s", bloodgulch_path);
			return 0;
		}
		ver_c = tg_rs32(raw_c + 0x04u);
		if (ver_c == CACHE_FILE_VERSION_XBOX)
		{
			if (!openforge_transcode_xbox_v5_to_ce_v609(raw_c, raw_csz, &ce_c, &ce_csz, err, err_cap))
			{
				free(raw_c);
				free(ce_buf);
				return 0;
			}
			free(raw_c);
		}
		else
		{
			ce_c = raw_c;
			ce_csz = raw_csz;
		}
		orig_c_sz = ce_csz;
		if (!tg_parse_map_view(ce_c, ce_csz, &mv_c, err, err_cap))
		{
			free(ce_c);
			free(ce_buf);
			return 0;
		}
		toff_c = mv_c.tag_data_offset;
		ar_idx = tg_find_tag_in_view(&mv_c, 'weap', "weapons\\assault rifle\\assault rifle");
		if (ar_idx < 0)
			ar_idx = tg_find_tag_in_view(&mv_c, 'weap', "weapons\\assault rifle\\mp_assault rifle");
		if (ar_idx < 0)
		{
			free(ce_c);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case C assault rifle tag not found");
			return 0;
		}
		if (!openforge_tag_gc_analyze_buffer(ce_c, ce_csz, ar_idx, &imp_pre, NULL, 0) ||
			!imp_pre.valid || imp_pre.total_exclusive_tags < 3 || imp_pre.shared_tags_kept < 1 ||
			imp_pre.excl_preview_count < 1 || imp_pre.kept_preview_count < 1)
		{
			free(ce_c);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case C pre-analyze impact assertions failed");
			return 0;
		}
		if (!openforge_tag_gc_delete_from_buffer(&ce_c, &ce_csz, &toff_c, &ar_idx, 1, &imp_c, err, err_cap))
		{
			free(ce_c);
			free(ce_buf);
			return 0;
		}
		printf("  [Case C] Delete Assault Rifle: excl=%d kept=%d start_equip=%d raw=%luB tag=%luB mod2=%luB file=%lu->%luB\n",
			imp_c.total_exclusive_tags, imp_c.shared_tags_kept, imp_pre.used_by_starting_equip,
			(unsigned long)imp_c.reclaim_raw_bytes, (unsigned long)imp_c.reclaim_tag_bytes,
			(unsigned long)imp_c.reclaim_model_bytes, (unsigned long)orig_c_sz, (unsigned long)ce_csz);
		if (ce_csz >= orig_c_sz || imp_c.total_exclusive_tags < 3)
		{
			free(ce_c);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case C reclamation failed");
			return 0;
		}
		free(ce_c);
	}

	/* Case D: Combined Queue (Reassign Start Weapon AR->Pistol + Delete AR + Delete Warthog + Orphan Sweep) */
	{
		uint8_t *raw_d = NULL, *ce_d = NULL;
		uint32_t raw_dsz = 0, ce_dsz = 0, toff_d = 0, scnr_d = 0, orig_d_sz;
		int32_t ver_d, orig_tags_d, ar_idx, hog_idx, pis_idx;
		struct tg_map_view mv_d;
		struct forge_byte_buf out_d;
		struct openforge_tag_gc_impact comb_imp;
		int32_t roots_d[2];
		uint16_t orph_idx[256];
		int orph_cnt = 0;

		if (!tg_read_file(bloodgulch_path, &raw_d, &raw_dsz))
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case D cannot reread %s", bloodgulch_path);
			return 0;
		}
		ver_d = tg_rs32(raw_d + 0x04u);
		if (ver_d == CACHE_FILE_VERSION_XBOX)
		{
			if (!openforge_transcode_xbox_v5_to_ce_v609(raw_d, raw_dsz, &ce_d, &ce_dsz, err, err_cap))
			{
				free(raw_d);
				free(ce_buf);
				return 0;
			}
			free(raw_d);
		}
		else
		{
			ce_d = raw_d;
			ce_dsz = raw_dsz;
		}
		orig_d_sz = ce_dsz;
		if (!tg_parse_map_view(ce_d, ce_dsz, &mv_d, err, err_cap))
		{
			free(ce_d);
			free(ce_buf);
			return 0;
		}
		toff_d = mv_d.tag_data_offset;
		scnr_d = mv_d.scnr_foff - mv_d.tag_data_offset;
		orig_tags_d = mv_d.tag_count;

		ar_idx = tg_find_tag_in_view(&mv_d, 'weap', "weapons\\assault rifle\\assault rifle");
		hog_idx = tg_find_tag_in_view(&mv_d, 'vehi', "vehicles\\warthog\\mp_warthog");
		if (hog_idx < 0) hog_idx = tg_find_tag_in_view(&mv_d, 'vehi', "vehicles\\warthog\\warthog");
		pis_idx = tg_find_tag_in_view(&mv_d, 'weap', "weapons\\pistol\\pistol");
		if (ar_idx < 0 || hog_idx < 0 || pis_idx < 0)
		{
			free(ce_d);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case D missing AR/Warthog/Pistol tags");
			return 0;
		}

		roots_d[0] = ar_idx;
		roots_d[1] = hog_idx;
		if (!openforge_tag_gc_analyze_roots_buffer(ce_d, ce_dsz, roots_d, 2, &comb_imp, NULL, 0) ||
			!comb_imp.valid || comb_imp.total_exclusive_tags < 10)
		{
			free(ce_d);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case D combined multi-root analysis failed");
			return 0;
		}

		openforge_tag_gc_reset();
		openforge_tag_gc_queue_reassign_start_weapon('weap', tg_entry_name(&mv_d, ar_idx), tg_entry_name(&mv_d, pis_idx));
		openforge_tag_gc_queue_delete('weap', tg_entry_name(&mv_d, ar_idx));
		openforge_tag_gc_queue_delete('vehi', tg_entry_name(&mv_d, hog_idx));

		out_d.data = ce_d;
		out_d.size = ce_dsz;
		out_d.capacity = ce_dsz;
		if (!openforge_tag_gc_apply_queued_to_ce(&out_d, &toff_d, &scnr_d, NULL, err, err_cap))
		{
			openforge_tag_gc_reset();
			free(out_d.data);
			free(ce_buf);
			return 0;
		}
		ce_d = out_d.data;
		ce_dsz = out_d.size;
		openforge_tag_gc_reset();

		if (!openforge_tag_gc_verify_invariants(ce_d, ce_dsz, (uint32_t)orig_tags_d, roots_d, 2, err, err_cap))
		{
			free(ce_d);
			free(ce_buf);
			return 0;
		}

		/* Ensure Pistol is still alive AND check orphan detector */
		if (!tg_parse_map_view(ce_d, ce_dsz, &mv_d, err, err_cap) ||
			tg_entry_is_tombstone(&mv_d, pis_idx))
		{
			free(ce_d);
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case D pistol should stay alive after reassign+AR delete");
			return 0;
		}
		orph_cnt = openforge_tag_gc_find_orphans_buffer(ce_d, ce_dsz, orph_idx, 256);
		if (orph_cnt > 0)
		{
			int32_t orph_roots[256];
			int oi, omax = (orph_cnt > 256) ? 256 : orph_cnt;
			for (oi = 0; oi < omax; oi++)
				orph_roots[oi] = (int32_t)orph_idx[oi];
			if (!openforge_tag_gc_delete_from_buffer(&ce_d, &ce_dsz, &toff_d, orph_roots, omax, NULL, err, err_cap) ||
				!openforge_tag_gc_verify_invariants(ce_d, ce_dsz, (uint32_t)orig_tags_d, orph_roots, omax, err, err_cap))
			{
				free(ce_d);
				free(ce_buf);
				return 0;
			}
		}
		printf("  [Case D] Combined AR+Hog+Reassign+Orphans(%d): file=%lu->%luB (pistol alive, 10/10 invariants)\n",
			orph_cnt, (unsigned long)orig_d_sz, (unsigned long)ce_dsz);
		free(ce_d);
	}

	/* Verify .ofproj TAG_DELETE / TAG_SWAP / TAG_REASSIGN_START round-trip */
	{
		char ofp_line1[] = "TAG_DELETE|0x76656869|vehicles\\warthog\\warthog";
		char ofp_line2[] = "TAG_SWAP|0x736B7920|levels\\test\\bloodgulch\\bloodgulch|sky\\space\\space|maps\\a10.map|1";
		char ofp_line3[] = "TAG_REASSIGN_START|0x77656170|weapons\\assault rifle\\assault rifle|weapons\\pistol\\pistol";
		openforge_tag_gc_reset();
		if (!openforge_tag_gc_parse_ofproj_line(ofp_line1) ||
			!openforge_tag_gc_parse_ofproj_line(ofp_line2) ||
			!openforge_tag_gc_parse_ofproj_line(ofp_line3) ||
			openforge_tag_gc_op_count() != 3 ||
			!openforge_tag_gc_is_deleted('vehi', "vehicles\\warthog\\warthog") ||
			!openforge_tag_gc_swap_target('sky ', "levels\\test\\bloodgulch\\bloodgulch"))
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, ".ofproj TAG_DELETE/TAG_SWAP/TAG_REASSIGN_START round-trip fail");
			return 0;
		}
		openforge_tag_gc_reset();
	}

	f = fopen(out_map_path, "wb");
	if (!f || fwrite(ce_buf, 1, ce_sz, f) != ce_sz)
	{
		if (f) fclose(f);
		free(ce_buf);
		if (err) snprintf(err, err_cap, "cannot write %s", out_map_path);
		return 0;
	}
	fclose(f);

	/* [Case E] Protected-tag allowlist + TAG_PROTECT .ofproj round-trip + JSON/CSV dry-run report export */
	{
		struct tg_map_view mv_e;
		int32_t ar_e;
		struct openforge_tag_gc_impact imp_e;
		char json_p[512], csv_p[512];
		FILE *jf, *cf;
		long jsz = 0, csz = 0;
		char prot_line[] = "TAG_PROTECT|0x77656170|weapons\\assault rifle\\*";

		openforge_tag_gc_reset();
		if (!openforge_tag_gc_parse_ofproj_line(prot_line) ||
			openforge_tag_gc_protect_count() != 1 ||
			!openforge_tag_gc_is_protected('weap', "weapons\\assault rifle\\assault rifle"))
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case E TAG_PROTECT parse/match fail");
			return 0;
		}
		if (!tg_parse_map_view(ce_buf, ce_sz, &mv_e, err, err_cap))
		{
			openforge_tag_gc_reset();
			free(ce_buf);
			return 0;
		}
		ar_e = tg_find_tag_in_view(&mv_e, 'weap', "weapons\\assault rifle\\assault rifle");
		if (ar_e < 0 ||
			!openforge_tag_gc_analyze_buffer(ce_buf, ce_sz, ar_e, &imp_e, NULL, 0) ||
			imp_e.total_exclusive_tags != 0 ||
			imp_e.protected_kept_count < 1)
		{
			openforge_tag_gc_reset();
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case E protect allowlist did not shield AR (excl=%d prot=%d)",
				imp_e.total_exclusive_tags, imp_e.protected_kept_count);
			return 0;
		}

		openforge_tag_gc_reset();
		snprintf(json_p, sizeof(json_p), "%s.gc_report.json", out_map_path);
		snprintf(csv_p, sizeof(csv_p), "%s.gc_report.csv", out_map_path);
		if (!openforge_tag_gc_export_report_buffer(ce_buf, ce_sz, &ar_e, 1, json_p, 1, err, err_cap) ||
			!openforge_tag_gc_export_report_buffer(ce_buf, ce_sz, &ar_e, 1, csv_p, 0, err, err_cap))
		{
			free(ce_buf);
			return 0;
		}
		jf = fopen(json_p, "rb");
		cf = fopen(csv_p, "rb");
		if (jf) { fseek(jf, 0, SEEK_END); jsz = ftell(jf); fclose(jf); }
		if (cf) { fseek(cf, 0, SEEK_END); csz = ftell(cf); fclose(cf); }
		remove(json_p);
		remove(csv_p);
		if (jsz < 120 || csz < 80)
		{
			free(ce_buf);
			if (err) snprintf(err, err_cap, "Case E exported report empty (json=%ld csv=%ld)", jsz, csz);
			return 0;
		}
		printf("  [Case E] Protected Allowlist + JSON(%ldB)/CSV(%ldB) Dry-Run Export PASS\n", jsz, csz);
	}

	free(ce_buf);

	printf("OPENFORGE TAG GC TEST PASS: wrote verified map to %s (%lu bytes)\n",
		out_map_path, (unsigned long)ce_sz);
	return 1;
}
