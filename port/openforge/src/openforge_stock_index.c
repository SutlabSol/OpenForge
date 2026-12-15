/*
OPENFORGE_STOCK_INDEX.C

Xbox-only default compressed tag catalog index (`d:\maps`), fast header-peek
Installed Maps discovery across maps/, custom_maps/, mcc_maps/, and Steam
Workshop, on-demand single-map inspector, persisted manual tag imports, and
lazy single-map donor reader.
*/

#include "cseries.h"
#include "openforge_stock_index.h"
#include "openforge_packs.h"
#include "openforge_engine.h"
#include "mcc_cache.h"
#include "../../linux/game/tag_schema.h"
#include "../../linux/src/steam_workshop.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <xtl.h>
__declspec(dllimport) BOOL __stdcall FindClose(HANDLE);
#endif

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef fopen
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell

#include "zlib_prefixed.h"

#define OFSI_CACHE_MAGIC        0x4953464Fu /* 'OFSI' */
#define _openforge_fmt_ocem     0x4F430261u /* OCEM v1/v2 container */
#define OFSI_CACHE_VERSION      6u
#define OFSI_MANUAL_MAGIC       0x494D464Fu /* 'OFMI' */
#define OFSI_MANUAL_VERSION     1u
#define OFSI_MAX_TAG_BUF        (48u * 1024u * 1024u)
#define OFSI_HASH_BUCKETS       65536
#define OFSI_MAX_STOCK_HASHES   32768
#define OFSI_STOCK_BUCKETS      65536
#define OFSI_CACHE_FILE         "OpenForge/cached_tags/stock_index_v1.bin"
#define OFSI_LEGACY_CACHE_FILE  "OpenForge_data/cached_tags/stock_index_v1.bin"
#define OFSI_MANUAL_FILE        "OpenForge/cached_tags/manual_index_v1.bin"
#define OFSI_DROPSHIP_FILE      "OpenForge/cached_tags/dropship_vehicles.txt"

extern int config_boolean(char const *name);
extern void openforge_loading_screen_begin(void);
extern void openforge_loading_screen_update(float progress);
extern void openforge_loading_screen_update_status(float progress, char const *status_text);
extern void openforge_loading_screen_end(void);
extern void platform_translate_path(char const *xbox_path, char *host_path, unsigned long host_path_size);
extern void *forge_host_fopen(char const *path, char const *mode);

struct ofsi_cache_hdr
{
	uint32_t magic;
	uint32_t version;
	uint64_t dir_fingerprint;
	uint32_t map_count;
	uint32_t entry_count;
	uint32_t stock_hash_count;
	uint32_t flags;
	uint32_t raw_bytes;
	uint32_t comp_bytes;
};

struct ofsi_manual_hdr
{
	uint32_t magic;
	uint32_t version;
	uint32_t map_count;
	uint32_t entry_count;
	uint32_t raw_bytes;
	uint32_t comp_bytes;
};

struct ofsi_scan_cand
{
	char xbox_path[512];
	char full_path[512];
	char leaf_name[128];
	uint64_t size;
	uint64_t mtime;
	int priority;
	int is_sp; /* 0 = MP (scenario_type 1), 1 = SP (0), 2 = other/UI */
};

struct ofsi_parse_target
{
	int into_inspector;
	int record_stock_hashes;
	uint32_t entry_flags_or;
};

static struct openforge_stock_map_info s_maps[OPENFORGE_STOCK_MAX_MAPS];
static int s_map_count = 0;
static struct openforge_stock_entry *s_entries = NULL;
static int s_entry_count = 0;
static int s_scanned = 0;
static uint64_t s_last_fingerprint = 0;
static int s_hash_buckets[OFSI_HASH_BUCKETS];
static int s_hash_inited = 0;

/* Stock Xbox complete tag hash set (ALL tag groups, e.g. bitm/snd!/soso/mod2/etc.) */
static uint64_t *s_stock_hashes = NULL;
static int s_stock_hash_count = 0;
static int s_stock_hash_buckets[OFSI_STOCK_BUCKETS];

/* Fast header-peek Installed Maps catalog (never bulk-decompressed) */
static struct openforge_installed_map *s_installed_maps = NULL;
static int s_installed_map_count = 0;

/* On-demand Single-Map Inspector storage */
static struct openforge_stock_entry *s_inspect_entries = NULL;
static int s_inspect_count = 0;
static char s_inspect_map_name[64];
static char s_inspect_file[512];
static uint32_t s_inspect_format = 0;
static uint32_t s_inspect_tag_count = 0;

struct tag_import_donor
{
	unsigned char *map_bytes;
	size_t map_size;
	uint32_t format_version;
	uint32_t magic_base;
	uint32_t tag_data_offset;
	uint32_t tag_data_size;
	uint32_t tags_va;
	uint32_t tag_count;
};

static uint16_t read_u16_le(unsigned char const *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32_le(unsigned char const *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t fnv1a_update(uint64_t h, void const *data, size_t len)
{
	unsigned char const *p = (unsigned char const *)data;
	size_t i;
	for (i = 0; i < len; i++)
	{
		h ^= (uint64_t)p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static int is_skipped_map_filename(char const *leaf)
{
	if (!leaf || !leaf[0])
		return 1;
	if (_stricmp(leaf, "ui.map") == 0 ||
		_stricmp(leaf, "bitmaps.map") == 0 ||
		_stricmp(leaf, "sounds.map") == 0 ||
		_stricmp(leaf, "loc.map") == 0 ||
		_stricmp(leaf, "_openforge_test.map") == 0 ||
		_strnicmp(leaf, "_tmp_", 5) == 0)
	{
		return 1;
	}
	return 0;
}

static int is_indexable_group_tag(uint32_t grp)
{
	switch (grp)
	{
	case 'scen':
	case 'vehi':
	case 'weap':
	case 'eqip':
	case 'bipd':
	case 'mach':
	case 'ctrl':
	case 'lifi':
	case 'sky ':
	case 'snd!':
	case 'lsnd':
	case 'deca':
	case 'effe':
	case 'actv':
	case 'proj':
	case 'ligh':
	case 'ant!':
		return 1;
	default:
		return 0;
	}
}

static int group_is_object(uint32_t grp)
{
	return grp == 'scen' || grp == 'vehi' || grp == 'weap' || grp == 'eqip' ||
		grp == 'bipd' || grp == 'mach' || grp == 'ctrl' || grp == 'lifi';
}

static void reset_hash_table(void)
{
	int i;
	for (i = 0; i < OFSI_HASH_BUCKETS; i++)
		s_hash_buckets[i] = -1;
	s_hash_inited = 1;
}

static void reset_stock_hash_table(void)
{
	int i;
	for (i = 0; i < OFSI_STOCK_BUCKETS; i++)
		s_stock_hash_buckets[i] = -1;
}

static int ensure_library_alloc(void)
{
	if (!s_hash_inited)
	{
		reset_hash_table();
		reset_stock_hash_table();
	}
	if (!s_entries)
		s_entries = (struct openforge_stock_entry *)calloc(OPENFORGE_STOCK_MAX_ENTRIES, sizeof(*s_entries));
	if (!s_stock_hashes)
		s_stock_hashes = (uint64_t *)calloc(OFSI_MAX_STOCK_HASHES, sizeof(*s_stock_hashes));
	return (s_entries != NULL && s_stock_hashes != NULL);
}

static uint64_t hash_entry_key(uint32_t group_tag, uint32_t source_format, char const *tag_path)
{
	uint64_t h = 14695981039346656037ULL;
	char const *p;
	h = fnv1a_update(h, &group_tag, sizeof(group_tag));
	h = fnv1a_update(h, &source_format, sizeof(source_format));
	for (p = tag_path; p && *p; p++)
	{
		unsigned char c = (unsigned char)tolower((unsigned char)*p);
		h ^= (uint64_t)c;
		h *= 1099511628211ULL;
	}
	return h;
}

static uint64_t hash_stock_tag_key(uint32_t group_tag, char const *tag_path)
{
	uint32_t ng = group_tag;
	uint64_t h = 14695981039346656037ULL;
	char const *p;
	if (ng == 'mod2') ng = 'mode';
	else if (ng == 'scex') ng = 'schi';
	h = fnv1a_update(h, &ng, sizeof(ng));
	for (p = tag_path; p && *p; p++)
	{
		unsigned char c = (unsigned char)tolower((unsigned char)*p);
		h ^= (uint64_t)c;
		h *= 1099511628211ULL;
	}
	return h ? h : 1ULL;
}

static void add_stock_xbox_hash(uint32_t group_tag, char const *tag_path)
{
	uint64_t h;
	uint32_t slot;
	if (!tag_path || !tag_path[0] || !s_stock_hashes)
		return;
	h = hash_stock_tag_key(group_tag, tag_path);
	slot = (uint32_t)(h & (OFSI_STOCK_BUCKETS - 1));
	while (s_stock_hash_buckets[slot] >= 0)
	{
		int idx = s_stock_hash_buckets[slot];
		if (s_stock_hashes[idx] == h)
			return;
		slot = (slot + 1u) & (OFSI_STOCK_BUCKETS - 1);
	}
	if (s_stock_hash_count >= OFSI_MAX_STOCK_HASHES)
		return;
	s_stock_hash_buckets[slot] = s_stock_hash_count;
	s_stock_hashes[s_stock_hash_count++] = h;
}

static void rebuild_stock_hash_buckets(void)
{
	int i;
	reset_stock_hash_table();
	if (!s_stock_hashes)
		return;
	for (i = 0; i < s_stock_hash_count; i++)
	{
		uint32_t slot = (uint32_t)(s_stock_hashes[i] & (OFSI_STOCK_BUCKETS - 1));
		while (s_stock_hash_buckets[slot] >= 0)
			slot = (slot + 1u) & (OFSI_STOCK_BUCKETS - 1);
		s_stock_hash_buckets[slot] = i;
	}
}

static void rebuild_entry_hash_buckets(void)
{
	int i;
	reset_hash_table();
	if (!s_entries)
		return;
	for (i = 0; i < s_entry_count; i++)
	{
		uint32_t slot = (uint32_t)(hash_entry_key(s_entries[i].group_tag, s_entries[i].source_format, s_entries[i].tag_path) & (OFSI_HASH_BUCKETS - 1));
		while (s_hash_buckets[slot] >= 0)
			slot = (slot + 1u) & (OFSI_HASH_BUCKETS - 1);
		s_hash_buckets[slot] = i;
	}
}

int openforge_stock_index_has_stock_xbox(uint32_t group_tag, char const *tag_path)
{
	uint64_t h;
	uint32_t slot;
	if (!tag_path || !tag_path[0] || !s_stock_hashes || s_stock_hash_count == 0)
		return 0;
	h = hash_stock_tag_key(group_tag, tag_path);
	slot = (uint32_t)(h & (OFSI_STOCK_BUCKETS - 1));
	while (s_stock_hash_buckets[slot] >= 0)
	{
		int idx = s_stock_hash_buckets[slot];
		if (s_stock_hashes[idx] == h)
			return 1;
		slot = (slot + 1u) & (OFSI_STOCK_BUCKETS - 1);
	}
	return 0;
}

static void add_entry_unique(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char const *source_file,
	uint32_t source_format,
	uint32_t datum_index,
	uint32_t tag_offset,
	uint32_t flags)
{
	uint32_t slot;
	struct openforge_stock_entry *e;

	if (!tag_path || !tag_path[0] || !s_entries || s_entry_count >= OPENFORGE_STOCK_MAX_ENTRIES)
		return;
	slot = (uint32_t)(hash_entry_key(group_tag, source_format, tag_path) & (OFSI_HASH_BUCKETS - 1));
	while (s_hash_buckets[slot] >= 0)
	{
		int existing_idx = s_hash_buckets[slot];
		struct openforge_stock_entry *ex = &s_entries[existing_idx];
		if (ex->group_tag == group_tag &&
			ex->source_format == source_format &&
			_stricmp(ex->tag_path, tag_path) == 0)
		{
			if ((flags & OFSI_ENTRY_FLAG_HAS_MODEL) && !(ex->flags & OFSI_ENTRY_FLAG_HAS_MODEL))
				ex->flags |= OFSI_ENTRY_FLAG_HAS_MODEL;
			if ((flags & OFSI_ENTRY_FLAG_MANUAL) && !(ex->flags & OFSI_ENTRY_FLAG_MANUAL))
				ex->flags |= OFSI_ENTRY_FLAG_MANUAL;
			return;
		}
		slot = (slot + 1u) & (OFSI_HASH_BUCKETS - 1);
	}
	s_hash_buckets[slot] = s_entry_count;
	e = &s_entries[s_entry_count++];
	memset(e, 0, sizeof(*e));
	e->group_tag = group_tag;
	snprintf(e->tag_path, sizeof(e->tag_path), "%s", tag_path);
	snprintf(e->source_map, sizeof(e->source_map), "%s", source_map ? source_map : "");
	snprintf(e->source_file, sizeof(e->source_file), "%s", source_file ? source_file : "");
	e->source_format = source_format;
	e->datum_index = datum_index;
	e->tag_offset = tag_offset;
	e->flags = flags;
}

static void add_inspect_entry_unique(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char const *source_file,
	uint32_t source_format,
	uint32_t datum_index,
	uint32_t tag_offset,
	uint32_t flags)
{
	struct openforge_stock_entry *e;
	int i;

	if (!tag_path || !tag_path[0] || !s_inspect_entries || s_inspect_count >= OPENFORGE_INSPECT_MAX_ENTRIES)
		return;
	for (i = 0; i < s_inspect_count; i++)
	{
		if (s_inspect_entries[i].group_tag == group_tag &&
			_stricmp(s_inspect_entries[i].tag_path, tag_path) == 0)
			return;
	}
	e = &s_inspect_entries[s_inspect_count++];
	memset(e, 0, sizeof(*e));
	e->group_tag = group_tag;
	snprintf(e->tag_path, sizeof(e->tag_path), "%s", tag_path);
	snprintf(e->source_map, sizeof(e->source_map), "%s", source_map ? source_map : "");
	snprintf(e->source_file, sizeof(e->source_file), "%s", source_file ? source_file : "");
	e->source_format = source_format;
	e->datum_index = datum_index;
	e->tag_offset = tag_offset;
	e->flags = flags;
}

static void parse_emit_entry(
	struct ofsi_parse_target const *target,
	uint32_t grp,
	char const *tag_path,
	char const *map_name,
	char const *file_path,
	uint32_t format_ver,
	uint32_t datum,
	uint32_t data_va,
	uint32_t flags)
{
	uint32_t f = flags | (target ? target->entry_flags_or : 0u);
	if (target && target->into_inspector)
		add_inspect_entry_unique(grp, tag_path, map_name, file_path, format_ver, datum, data_va, f);
	else
		add_entry_unique(grp, tag_path, map_name, file_path, format_ver, datum, data_va, f);
}

static void parse_tag_table_from_buffer(
	unsigned char const *tag_buf,
	size_t tag_buf_len,
	uint32_t magic_base,
	uint32_t format_ver,
	char const *map_name,
	char const *file_path,
	struct ofsi_parse_target const *target)
{
	uint32_t tags_va;
	uint32_t tag_count;
	uint32_t i;
	size_t table_off;

	if (!tag_buf || tag_buf_len < 40)
		return;
	tags_va = read_u32_le(tag_buf + 0x00);
	tag_count = read_u32_le(tag_buf + 0x0C);
	if (tag_count == 0 || tag_count > 16384)
		return;
	if (tags_va < magic_base)
		return;
	table_off = (size_t)(tags_va - magic_base);
	if (table_off + (size_t)tag_count * 32u > tag_buf_len)
		return;

	for (i = 0; i < tag_count; i++)
	{
		unsigned char const *entry = tag_buf + table_off + (size_t)i * 32u;
		uint32_t grp = read_u32_le(entry + 0x00);
		uint32_t datum = read_u32_le(entry + 0x0C);
		uint32_t name_va = read_u32_le(entry + 0x10);
		uint32_t data_va = read_u32_le(entry + 0x14);
		uint32_t entry_flags = 0u;
		size_t name_off;
		char name_buf[256];
		size_t k;

		if (name_va < magic_base)
			continue;
		name_off = (size_t)(name_va - magic_base);
		if (name_off >= tag_buf_len)
			continue;
		k = 0;
		while (name_off + k < tag_buf_len && k + 1 < sizeof(name_buf) && tag_buf[name_off + k] != 0)
		{
			name_buf[k] = (char)tag_buf[name_off + k];
			k++;
		}
		name_buf[k] = 0;
		if (!name_buf[0])
			continue;

		if (target && target->record_stock_hashes && format_ver == _openforge_fmt_xbox_v5)
			add_stock_xbox_hash(grp, name_buf);

		if (!is_indexable_group_tag(grp))
			continue;

		if (group_is_object(grp) && data_va >= magic_base)
		{
			size_t data_off = (size_t)(data_va - magic_base);
			if (data_off + 0x38u <= tag_buf_len)
			{
				int32_t mod_idx = (int32_t)read_u32_le(tag_buf + data_off + 0x34);
				if (mod_idx != -1 && (uint32_t)(mod_idx & 0xFFFFu) < tag_count)
					entry_flags |= OFSI_ENTRY_FLAG_HAS_MODEL;
			}
		}
		parse_emit_entry(target, grp, name_buf, map_name, file_path, format_ver, datum, data_va, entry_flags);
	}
}

static void record_map_info(
	struct ofsi_parse_target const *target,
	char const *map_name,
	char const *full_path,
	uint32_t ver,
	uint32_t tag_count,
	uint32_t tag_off,
	uint32_t tag_sz,
	uint32_t decomp_size,
	int is_zlib)
{
	if (target && target->into_inspector)
	{
		snprintf(s_inspect_map_name, sizeof(s_inspect_map_name), "%s", map_name);
		snprintf(s_inspect_file, sizeof(s_inspect_file), "%s", full_path);
		s_inspect_format = ver;
		s_inspect_tag_count = tag_count;
		return;
	}
	if (s_map_count < OPENFORGE_STOCK_MAX_MAPS)
	{
		struct openforge_stock_map_info *info = &s_maps[s_map_count++];
		memset(info, 0, sizeof(*info));
		snprintf(info->map_name, sizeof(info->map_name), "%s", map_name);
		snprintf(info->file_path, sizeof(info->file_path), "%s", full_path);
		info->format_version = ver;
		info->tag_count = tag_count;
		info->tag_data_offset = tag_off;
		info->tag_data_size = tag_sz;
		info->file_size = decomp_size;
		info->is_compressed = is_zlib;
	}
}

static void scan_mcc_map_file(
	FILE *fp,
	char const *full_path,
	char const *leaf_name,
	uint32_t decomp_size,
	uint32_t tag_off,
	uint32_t tag_sz,
	char const *hdr_map_name,
	struct ofsi_parse_target const *target)
{
	struct mcc_runtime *rt;
	unsigned long cnt, i;
	char const *mname = (hdr_map_name && hdr_map_name[0]) ? hdr_map_name : (leaf_name ? leaf_name : "mcc_map");

	if (!target || !target->into_inspector)
	{
		if (s_map_count >= OPENFORGE_STOCK_MAX_MAPS)
			return;
	}

	rewind(fp);
	rt = mcc_forge_browser_open_index_only(fp, full_path);
	if (!rt)
		return;

	cnt = mcc_forge_browser_tag_count(rt);
	record_map_info(target, mname, full_path, _openforge_fmt_mcc_v13, (uint32_t)cnt, tag_off, tag_sz, decomp_size, 0);

	for (i = 0; i < cnt; i++)
	{
		uint32_t grp = (uint32_t)mcc_forge_browser_tag_group(rt, i);
		char const *nm = mcc_forge_browser_tag_name(rt, i);
		uint32_t hdl = (uint32_t)mcc_forge_browser_tag_handle(rt, i);
		uint32_t flags = 0u;
		if (!is_indexable_group_tag(grp) || !nm || !nm[0])
			continue;
		if (group_is_object(grp))
		{
			unsigned char const *obj = (unsigned char const *)mcc_forge_browser_tag_data(rt, i, 0x38u);
			if (obj)
			{
				int32_t mod_idx = (int32_t)read_u32_le(obj + 0x34);
				if (mod_idx != -1 && (unsigned long)(mod_idx & 0xFFFFu) < cnt)
					flags |= OFSI_ENTRY_FLAG_HAS_MODEL;
			}
			else
			{
				flags |= OFSI_ENTRY_FLAG_HAS_MODEL;
			}
		}
		parse_emit_entry(target, grp, nm, mname, full_path, _openforge_fmt_mcc_v13, hdl, 0u, flags);
	}

	mcc_forge_browser_close(rt);
}

static int scan_map_file_into(
	char const *full_path,
	char const *leaf_name,
	float prog_base,
	float prog_span,
	struct ofsi_parse_target const *target)
{
	FILE *fp;
	unsigned char hdr[2048];
	uint32_t head_sig, ver, decomp_size, tag_off, tag_sz;
	char map_name[64];
	int is_zlib = 0;
	long fsize_long = 0;

	if ((!target || !target->into_inspector) && s_map_count >= OPENFORGE_STOCK_MAX_MAPS)
		return 0;
	if (is_skipped_map_filename(leaf_name))
		return 0;
	fp = fopen(full_path, "rb");
	if (!fp)
		return 0;
	if (fseek(fp, 0, SEEK_END) != 0 || (fsize_long = ftell(fp)) < 2048 ||
		fseek(fp, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
	{
		fclose(fp);
		return 0;
	}
	head_sig = read_u32_le(hdr + 0);
	if (head_sig != 'head')
	{
		fclose(fp);
		return 0;
	}
	ver = read_u32_le(hdr + 4);
	decomp_size = read_u32_le(hdr + 8);
	tag_off = read_u32_le(hdr + 16);
	tag_sz = read_u32_le(hdr + 20);
	memset(map_name, 0, sizeof(map_name));
	memcpy(map_name, hdr + 32, 31);
	if (!map_name[0])
		snprintf(map_name, sizeof(map_name), "%s", leaf_name ? leaf_name : "unknown");
	if (_stricmp(map_name, "ui") == 0 || _stricmp(map_name, "bitmaps") == 0 ||
		_stricmp(map_name, "sounds") == 0 || _stricmp(map_name, "loc") == 0 ||
		_stricmp(map_name, "_openforge_test") == 0)
	{
		fclose(fp);
		return 0;
	}

	if (ver == _openforge_fmt_ocem)
	{
		fclose(fp);
		return 0;
	}

	if (ver == _openforge_fmt_mcc_v13)
	{
		scan_mcc_map_file(fp, full_path, leaf_name, decomp_size, tag_off, tag_sz, map_name, target);
		fclose(fp);
		return 1;
	}

	if (ver != _openforge_fmt_xbox_v5 && ver != _openforge_fmt_pc_retail && ver != _openforge_fmt_ce_v609)
	{
		fclose(fp);
		return 0;
	}

	if (tag_sz == 0 || tag_sz > OFSI_MAX_TAG_BUF)
	{
		fclose(fp);
		return 0;
	}

	if ((ver == _openforge_fmt_xbox_v5 || ver == _openforge_fmt_ce_v609) &&
		(uint64_t)tag_off + (uint64_t)tag_sz > (uint64_t)fsize_long)
	{
		unsigned char peek[2] = { 0, 0 };
		if (fseek(fp, 2048, SEEK_SET) == 0 && fread(peek, 1, 2, fp) == 2 && peek[0] == 0x78)
			is_zlib = 1;
	}

	if (!is_zlib)
	{
		size_t read_len = tag_sz < OFSI_MAX_TAG_BUF ? tag_sz : OFSI_MAX_TAG_BUF;
		unsigned char *buf = (unsigned char *)malloc(read_len);
		uint32_t magic = (ver == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;
		uint32_t tc = 0;

		if (buf && read_len >= 0x28u && (uint64_t)tag_off + read_len <= (uint64_t)fsize_long &&
			fseek(fp, (long)tag_off, SEEK_SET) == 0 && fread(buf, 1, read_len, fp) == read_len)
		{
			uint32_t tags_va = read_u32_le(buf + 0x00);
			if (ver == _openforge_fmt_xbox_v5 && tags_va >= 0x24u && (tags_va - 0x24u) != magic)
				magic = tags_va - 0x24u;
			else if (ver != _openforge_fmt_xbox_v5 && tags_va >= 0x40000028u && (tags_va - 0x28u) != magic)
				magic = tags_va - 0x28u;
			tc = read_u32_le(buf + 0x0C);
			record_map_info(target, map_name, full_path, ver, tc, tag_off, tag_sz, decomp_size, is_zlib);
			parse_tag_table_from_buffer(buf, read_len, magic, ver, map_name, full_path, target);
		}
		else
		{
			record_map_info(target, map_name, full_path, ver, 0u, tag_off, tag_sz, decomp_size, is_zlib);
		}
		free(buf);
	}
	else if (tag_off >= 2048u)
	{
		z_stream zs;
		unsigned char inbuf[32768];
		unsigned char discard[65536];
		unsigned char *tag_buf = (unsigned char *)malloc((size_t)tag_sz);
		size_t stream_pos = 2048u;
		size_t target_end = (size_t)tag_off + (size_t)tag_sz;

		if (tag_buf && fseek(fp, 2048, SEEK_SET) == 0)
		{
			memset(&zs, 0, sizeof(zs));
			if (inflateInit(&zs) == Z_OK)
			{
				while (stream_pos < target_end)
				{
					size_t got = fread(inbuf, 1, sizeof(inbuf), fp);
					int rc = Z_OK;
					if (got == 0)
						break;
					zs.next_in = inbuf;
					zs.avail_in = (uInt)got;
					while (zs.avail_in > 0 && stream_pos < target_end)
					{
						size_t step;
						if (stream_pos < (size_t)tag_off)
						{
							step = (size_t)tag_off - stream_pos;
							if (step > sizeof(discard))
								step = sizeof(discard);
							zs.next_out = discard;
						}
						else
						{
							size_t tag_written = stream_pos - (size_t)tag_off;
							step = (size_t)tag_sz - tag_written;
							zs.next_out = tag_buf + tag_written;
						}
						zs.avail_out = (uInt)step;
						rc = inflate(&zs, Z_NO_FLUSH);
						stream_pos += step - (size_t)zs.avail_out;
						if (rc != Z_OK)
							break;
					}
					if (prog_span > 0.0f && target_end > 2048u)
					{
						float frac = (float)(stream_pos - 2048u) / (float)(target_end - 2048u);
						if (frac < 0.0f) frac = 0.0f;
						if (frac > 0.99f) frac = 0.99f;
						openforge_loading_screen_update(prog_base + frac * prog_span);
					}
					if (rc == Z_STREAM_END || zs.avail_in > 0)
						break;
				}
				inflateEnd(&zs);
			}
			if (stream_pos > (size_t)tag_off + 64u)
			{
				size_t tag_got = stream_pos - (size_t)tag_off;
				uint32_t magic = (ver == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;
				uint32_t tags_va = read_u32_le(tag_buf + 0x00);
				uint32_t tc;
				if (ver == _openforge_fmt_xbox_v5 && tags_va >= 0x24u && (tags_va - 0x24u) != magic)
					magic = tags_va - 0x24u;
				tc = read_u32_le(tag_buf + 0x0C);
				record_map_info(target, map_name, full_path, ver, tc, tag_off, tag_sz, decomp_size, is_zlib);
				parse_tag_table_from_buffer(tag_buf, tag_got, magic, ver, map_name, full_path, target);
			}
			else
			{
				record_map_info(target, map_name, full_path, ver, 0u, tag_off, tag_sz, decomp_size, is_zlib);
			}
		}
		free(tag_buf);
	}
	fclose(fp);
	return 1;
}

static void collect_dir_recursive(
	char const *xbox_dir,
	int depth,
	int priority,
	struct ofsi_scan_cand *cands,
	int *cand_count,
	int max_cands)
{
#ifdef _WIN32
	char pattern[512];
	WIN32_FIND_DATAA fd;
	HANDLE h;

	if (!xbox_dir || !xbox_dir[0] || depth > 3 || *cand_count >= max_cands)
		return;

	snprintf(pattern, sizeof(pattern), "%s\\*", xbox_dir);
	h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		char xbox_full[512];
		char host_full[512];
		if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;
		snprintf(xbox_full, sizeof(xbox_full), "%s\\%s", xbox_dir, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			collect_dir_recursive(xbox_full, depth + 1, priority, cands, cand_count, max_cands);
		}
		else
		{
			size_t nlen = strlen(fd.cFileName);
			if (((nlen > 4 && _stricmp(fd.cFileName + nlen - 4, ".map") == 0) ||
				(nlen > 5 && _stricmp(fd.cFileName + nlen - 5, ".ocem") == 0) ||
				(nlen > 6 && _stricmp(fd.cFileName + nlen - 6, ".ocemu") == 0)) &&
				!is_skipped_map_filename(fd.cFileName) &&
				*cand_count < max_cands)
			{
				int dup = 0, k;
				platform_translate_path(xbox_full, host_full, sizeof(host_full));
				for (k = 0; k < *cand_count; k++)
				{
					if (_stricmp(cands[k].full_path, host_full) == 0)
					{
						dup = 1;
						break;
					}
				}
				if (!dup)
				{
					struct ofsi_scan_cand *c = &cands[(*cand_count)++];
					FILE *mfp;
					unsigned char hdr[0x64];
					snprintf(c->xbox_path, sizeof(c->xbox_path), "%s", xbox_full);
					snprintf(c->full_path, sizeof(c->full_path), "%s", host_full);
					snprintf(c->leaf_name, sizeof(c->leaf_name), "%s", fd.cFileName);
					c->size = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
					c->mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fd.ftLastWriteTime.dwLowDateTime;
					c->priority = priority;
					c->is_sp = 2;
					mfp = fopen(host_full, "rb");
					if (mfp)
					{
						if (fread(hdr, 1, sizeof(hdr), mfp) == sizeof(hdr) &&
							read_u32_le(hdr + 0) == 0x68656164u)
						{
							uint16_t scen_type = read_u16_le(hdr + 0x60);
							c->is_sp = (scen_type == 1) ? 0 : (scen_type == 0 ? 1 : 2);
						}
						fclose(mfp);
					}
				}
			}
		}
	}
	while (FindNextFileA(h, &fd));
	FindClose(h);
#else
	(void)xbox_dir; (void)depth; (void)priority; (void)cands; (void)cand_count; (void)max_cands;
#endif
}

static int cmp_scan_cand(void const *a, void const *b)
{
	struct ofsi_scan_cand const *ca = (struct ofsi_scan_cand const *)a;
	struct ofsi_scan_cand const *cb = (struct ofsi_scan_cand const *)b;
	int a_bg, b_bg;
	if (ca->priority != cb->priority)
		return (ca->priority < cb->priority) ? -1 : 1;
	/* Always scan Multiplayer maps (is_sp == 0) BEFORE Singleplayer (is_sp == 1) so
	   shared stock assets resolve to clean MP tags and SP never overwrites MP entries. */
	if (ca->is_sp != cb->is_sp)
		return (ca->is_sp < cb->is_sp) ? -1 : 1;
	a_bg = (_stricmp(ca->leaf_name, "bloodgulch.map") == 0);
	b_bg = (_stricmp(cb->leaf_name, "bloodgulch.map") == 0);
	if (a_bg != b_bg)
		return a_bg ? -1 : 1;
	return _stricmp(ca->full_path, cb->full_path);
}

static int collect_map_candidates(
	int include_custom_and_mcc,
	struct ofsi_scan_cand *cands,
	int max_cands)
{
	int cand_count = 0;

	collect_dir_recursive("d:\\maps", 0, _openforge_src_xbox, cands, &cand_count, max_cands);
	if (include_custom_and_mcc)
	{
		collect_dir_recursive("d:\\custom_maps", 0, _openforge_src_ce_pc, cands, &cand_count, max_cands);
		collect_dir_recursive("h:\\maps", 0, _openforge_src_ce_pc, cands, &cand_count, max_cands);
		collect_dir_recursive("d:\\mcc_maps", 0, _openforge_src_mcc, cands, &cand_count, max_cands);
#ifdef _WIN32
		if (config_boolean("game.workshop_maps"))
		{
			int wcnt = steam_workshop_count();
			int wi;
			for (wi = 0; wi < wcnt && cand_count < max_cands; wi++)
			{
				struct steam_workshop_map const *wm = steam_workshop_map(wi);
				struct __stat64 st;
				int dup = 0, k;
				char const *s1, *s2, *leaf;
				if (!wm || !wm->path[0])
					continue;
				for (k = 0; k < cand_count; k++)
				{
					if (_stricmp(cands[k].full_path, wm->path) == 0)
					{
						dup = 1;
						break;
					}
				}
				if (dup)
					continue;
				if (_stat64(wm->path, &st) != 0 || (st.st_mode & _S_IFDIR) != 0)
					continue;
				s1 = strrchr(wm->path, '/');
				s2 = strrchr(wm->path, '\\');
				leaf = (s1 > s2) ? (s1 + 1) : (s2 ? (s2 + 1) : wm->path);
				if (is_skipped_map_filename(leaf))
					continue;
				{
					struct ofsi_scan_cand *c = &cands[cand_count++];
					snprintf(c->xbox_path, sizeof(c->xbox_path), "d:\\mcc_maps\\%s\\%s.map", wm->item_id, wm->name);
					snprintf(c->full_path, sizeof(c->full_path), "%s", wm->path);
					snprintf(c->leaf_name, sizeof(c->leaf_name), "%s", leaf);
					c->size = (uint64_t)st.st_size;
					c->mtime = (uint64_t)st.st_mtime;
					c->priority = _openforge_src_workshop;
				}
			}
		}
#endif
	}

	if (cand_count > 1)
		qsort(cands, (size_t)cand_count, sizeof(*cands), cmp_scan_cand);
	return cand_count;
}

static int ofsi_zlib_compress_best(uint8_t const *raw, uint32_t raw_sz, uint8_t **out_comp, uint32_t *out_comp_sz)
{
	z_stream z;
	uLongf cap = (uLongf)raw_sz + (uLongf)(raw_sz >> 12) + (uLongf)(raw_sz >> 14) + 128u;
	uint8_t *dst;
	int rc;

	*out_comp = NULL;
	*out_comp_sz = 0;
	if (!raw || raw_sz == 0)
		return 1;
	dst = (uint8_t *)malloc((size_t)cap);
	if (!dst)
		return 0;
	memset(&z, 0, sizeof(z));
	if (deflateInit(&z, Z_BEST_COMPRESSION) != Z_OK)
	{
		free(dst);
		return 0;
	}
	z.next_in = (Bytef *)raw;
	z.avail_in = (uInt)raw_sz;
	z.next_out = (Bytef *)dst;
	z.avail_out = (uInt)cap;
	rc = deflate(&z, Z_FINISH);
	*out_comp_sz = (uint32_t)z.total_out;
	deflateEnd(&z);
	if (rc != Z_STREAM_END)
	{
		free(dst);
		return 0;
	}
	*out_comp = dst;
	return 1;
}

static int ofsi_zlib_decompress_exact(uint8_t const *comp, uint32_t comp_sz, uint8_t *raw_dst, uint32_t raw_sz)
{
	z_stream z;
	int rc;
	if (raw_sz == 0)
		return 1;
	if (!comp || !raw_dst || comp_sz == 0)
		return 0;
	memset(&z, 0, sizeof(z));
	z.next_in = (Bytef *)comp;
	z.avail_in = (uInt)comp_sz;
	z.next_out = (Bytef *)raw_dst;
	z.avail_out = (uInt)raw_sz;
	if (inflateInit(&z) != Z_OK)
		return 0;
	rc = inflate(&z, Z_FINISH);
	inflateEnd(&z);
	return (rc == Z_STREAM_END && z.total_out == (uLong)raw_sz);
}

static void add_map_if_missing(struct openforge_stock_map_info const *m)
{
	int i;
	if (!m || !m->file_path[0])
		return;
	for (i = 0; i < s_map_count; i++)
	{
		if (_stricmp(s_maps[i].file_path, m->file_path) == 0)
			return;
	}
	if (s_map_count < OPENFORGE_STOCK_MAX_MAPS)
		s_maps[s_map_count++] = *m;
}

static int load_manual_binary_cache_and_merge(void)
{
	FILE *f;
	struct ofsi_manual_hdr hdr;
	uint8_t *comp = NULL, *raw = NULL;
	size_t expected_raw;
	uint32_t i;

	if (!ensure_library_alloc())
		return 0;
	f = (FILE *)forge_host_fopen(OFSI_MANUAL_FILE, "rb");
	if (!f)
		return 0;
	if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
		hdr.magic != OFSI_MANUAL_MAGIC ||
		hdr.version != OFSI_MANUAL_VERSION ||
		hdr.map_count > OPENFORGE_STOCK_MAX_MAPS ||
		hdr.entry_count > OPENFORGE_STOCK_MAX_ENTRIES)
	{
		fclose(f);
		return 0;
	}
	expected_raw = (size_t)hdr.map_count * sizeof(s_maps[0]) + (size_t)hdr.entry_count * sizeof(s_entries[0]);
	if (hdr.raw_bytes != (uint32_t)expected_raw || hdr.comp_bytes == 0 || hdr.comp_bytes > 32u * 1024u * 1024u)
	{
		fclose(f);
		return 0;
	}
	if (expected_raw == 0)
	{
		fclose(f);
		return 1;
	}
	comp = (uint8_t *)malloc(hdr.comp_bytes);
	raw = (uint8_t *)malloc(expected_raw);
	if (!comp || !raw || fread(comp, 1, hdr.comp_bytes, f) != hdr.comp_bytes)
	{
		free(comp);
		free(raw);
		fclose(f);
		return 0;
	}
	fclose(f);
	if (!ofsi_zlib_decompress_exact(comp, hdr.comp_bytes, raw, hdr.raw_bytes))
	{
		free(comp);
		free(raw);
		return 0;
	}
	free(comp);

	{
		struct openforge_stock_map_info const *mm = (struct openforge_stock_map_info const *)raw;
		struct openforge_stock_entry const *me = (struct openforge_stock_entry const *)(raw + (size_t)hdr.map_count * sizeof(s_maps[0]));
		for (i = 0; i < hdr.map_count; i++)
			add_map_if_missing(&mm[i]);
		for (i = 0; i < hdr.entry_count; i++)
		{
			add_entry_unique(me[i].group_tag, me[i].tag_path, me[i].source_map, me[i].source_file,
				me[i].source_format, me[i].datum_index, me[i].tag_offset, me[i].flags | OFSI_ENTRY_FLAG_MANUAL);
		}
	}
	free(raw);
	return 1;
}

static void save_manual_binary_cache(void)
{
	struct openforge_stock_map_info *mmaps = NULL;
	struct openforge_stock_entry *mentries = NULL;
	uint32_t mmap_cnt = 0, mentry_cnt = 0;
	int i, j;

	if (!s_entries)
		return;
	mmaps = (struct openforge_stock_map_info *)calloc(OPENFORGE_STOCK_MAX_MAPS, sizeof(*mmaps));
	mentries = (struct openforge_stock_entry *)calloc(OPENFORGE_STOCK_MAX_ENTRIES, sizeof(*mentries));
	if (!mmaps || !mentries)
	{
		free(mmaps);
		free(mentries);
		return;
	}

	for (i = 0; i < s_entry_count; i++)
	{
		if (!(s_entries[i].flags & OFSI_ENTRY_FLAG_MANUAL))
			continue;
		mentries[mentry_cnt++] = s_entries[i];
		for (j = 0; j < s_map_count; j++)
		{
			if (_stricmp(s_maps[j].file_path, s_entries[i].source_file) == 0)
			{
				uint32_t k;
				int seen = 0;
				for (k = 0; k < mmap_cnt; k++)
				{
					if (_stricmp(mmaps[k].file_path, s_maps[j].file_path) == 0)
					{
						seen = 1;
						break;
					}
				}
				if (!seen && mmap_cnt < OPENFORGE_STOCK_MAX_MAPS)
					mmaps[mmap_cnt++] = s_maps[j];
				break;
			}
		}
	}

	{
		size_t maps_sz = (size_t)mmap_cnt * sizeof(*mmaps);
		size_t ent_sz = (size_t)mentry_cnt * sizeof(*mentries);
		size_t raw_sz = maps_sz + ent_sz;
		uint8_t *raw = raw_sz ? (uint8_t *)malloc(raw_sz) : NULL;
		uint8_t *comp = NULL;
		uint32_t comp_sz = 0;
		struct ofsi_manual_hdr hdr;
		FILE *f;

#ifdef _WIN32
		CreateDirectoryA("OpenForge", NULL);
		CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif
		if (raw)
		{
			if (maps_sz) memcpy(raw, mmaps, maps_sz);
			if (ent_sz) memcpy(raw + maps_sz, mentries, ent_sz);
		}
		if (raw_sz == 0 || (raw != NULL && ofsi_zlib_compress_best(raw, (uint32_t)raw_sz, &comp, &comp_sz)))
		{
			memset(&hdr, 0, sizeof(hdr));
			hdr.magic = OFSI_MANUAL_MAGIC;
			hdr.version = OFSI_MANUAL_VERSION;
			hdr.map_count = mmap_cnt;
			hdr.entry_count = mentry_cnt;
			hdr.raw_bytes = (uint32_t)raw_sz;
			hdr.comp_bytes = comp_sz;
			f = (FILE *)forge_host_fopen(OFSI_MANUAL_FILE, "wb");
			if (f)
			{
				fwrite(&hdr, 1, sizeof(hdr), f);
				if (comp_sz > 0 && comp)
					fwrite(comp, 1, comp_sz, f);
				fclose(f);
			}
		}
		free(comp);
		free(raw);
	}
	free(mmaps);
	free(mentries);
}

static int load_binary_cache_unchecked(char const *path)
{
	FILE *f;
	struct ofsi_cache_hdr hdr;
	size_t maps_sz, ent_sz, hash_sz, expected_raw;
	uint8_t *comp = NULL, *raw = NULL;

	if (!ensure_library_alloc())
		return 0;

	f = (FILE *)forge_host_fopen(path, "rb");
	if (!f)
		return 0;
	if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
		hdr.magic != OFSI_CACHE_MAGIC ||
		hdr.version != OFSI_CACHE_VERSION ||
		hdr.map_count > OPENFORGE_STOCK_MAX_MAPS ||
		hdr.entry_count > OPENFORGE_STOCK_MAX_ENTRIES ||
		hdr.stock_hash_count > OFSI_MAX_STOCK_HASHES)
	{
		fclose(f);
		return 0;
	}
	maps_sz = (size_t)hdr.map_count * sizeof(s_maps[0]);
	ent_sz = (size_t)hdr.entry_count * sizeof(s_entries[0]);
	hash_sz = (size_t)hdr.stock_hash_count * sizeof(uint64_t);
	expected_raw = maps_sz + ent_sz + hash_sz;
	if (hdr.raw_bytes != (uint32_t)expected_raw || expected_raw == 0 ||
		hdr.comp_bytes == 0 || hdr.comp_bytes > 48u * 1024u * 1024u)
	{
		fclose(f);
		return 0;
	}
	comp = (uint8_t *)malloc(hdr.comp_bytes);
	raw = (uint8_t *)malloc(expected_raw);
	if (!comp || !raw || fread(comp, 1, hdr.comp_bytes, f) != hdr.comp_bytes)
	{
		free(comp);
		free(raw);
		fclose(f);
		return 0;
	}
	fclose(f);
	if (!ofsi_zlib_decompress_exact(comp, hdr.comp_bytes, raw, hdr.raw_bytes))
	{
		free(comp);
		free(raw);
		return 0;
	}
	free(comp);

	if (maps_sz) memcpy(s_maps, raw, maps_sz);
	if (ent_sz) memcpy(s_entries, raw + maps_sz, ent_sz);
	if (hash_sz) memcpy(s_stock_hashes, raw + maps_sz + ent_sz, hash_sz);
	free(raw);

	s_map_count = (int)hdr.map_count;
	s_entry_count = (int)hdr.entry_count;
	s_stock_hash_count = (int)hdr.stock_hash_count;
	s_last_fingerprint = hdr.dir_fingerprint;
	rebuild_entry_hash_buckets();
	rebuild_stock_hash_buckets();
	return 1;
}

static void ofsi_shared_cache_path(char *out, size_t cap)
{
	char const *sr = openforge_shared_root();
	if (_stricmp(sr, "OpenForge") == 0)
		snprintf(out, cap, "%s", OFSI_CACHE_FILE);
	else
		snprintf(out, cap, "%s/stock_index_v1.bin", sr);
}

static int load_binary_cache(uint64_t fingerprint)
{
	char shared_path[540];
	ofsi_shared_cache_path(shared_path, sizeof(shared_path));
	if (!load_binary_cache_unchecked(shared_path) &&
		!load_binary_cache_unchecked(OFSI_CACHE_FILE))
		return 0;
	if (s_last_fingerprint != fingerprint)
	{
		s_map_count = 0;
		s_entry_count = 0;
		s_stock_hash_count = 0;
		reset_hash_table();
		reset_stock_hash_table();
		return 0;
	}
	return 1;
}

int openforge_stock_index_load_cached_only(void)
{
	char shared_path[540];
	if (s_scanned)
		return 1;
	ofsi_shared_cache_path(shared_path, sizeof(shared_path));
	if (load_binary_cache_unchecked(shared_path) ||
		load_binary_cache_unchecked(OFSI_CACHE_FILE) ||
		load_binary_cache_unchecked(OFSI_LEGACY_CACHE_FILE))
	{
		load_manual_binary_cache_and_merge();
		s_scanned = 1;
		return 1;
	}
	return 0;
}

static void write_binary_cache_and_dropships(uint64_t fingerprint, uint32_t flags)
{
	FILE *f;
	struct ofsi_cache_hdr hdr;
	size_t maps_sz, ent_sz, hash_sz, raw_sz;
	uint8_t *raw = NULL, *comp = NULL;
	uint32_t comp_sz = 0;
	int i;

#ifdef _WIN32
	CreateDirectoryA(openforge_shared_root(), NULL);
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif

	maps_sz = (size_t)s_map_count * sizeof(s_maps[0]);
	ent_sz = (size_t)s_entry_count * sizeof(s_entries[0]);
	hash_sz = (size_t)s_stock_hash_count * sizeof(uint64_t);
	raw_sz = maps_sz + ent_sz + hash_sz;

	if (raw_sz > 0)
	{
		raw = (uint8_t *)malloc(raw_sz);
		if (raw)
		{
			if (maps_sz) memcpy(raw, s_maps, maps_sz);
			if (ent_sz) memcpy(raw + maps_sz, s_entries, ent_sz);
			if (hash_sz) memcpy(raw + maps_sz + ent_sz, s_stock_hashes, hash_sz);
			if (ofsi_zlib_compress_best(raw, (uint32_t)raw_sz, &comp, &comp_sz))
			{
				memset(&hdr, 0, sizeof(hdr));
				hdr.magic = OFSI_CACHE_MAGIC;
				hdr.version = OFSI_CACHE_VERSION;
				hdr.dir_fingerprint = fingerprint;
				hdr.map_count = (uint32_t)s_map_count;
				hdr.entry_count = (uint32_t)s_entry_count;
				hdr.stock_hash_count = (uint32_t)s_stock_hash_count;
				hdr.flags = flags;
				hdr.raw_bytes = (uint32_t)raw_sz;
				hdr.comp_bytes = comp_sz;
				{
					char shared_path[540];
					ofsi_shared_cache_path(shared_path, sizeof(shared_path));
					f = (FILE *)forge_host_fopen(shared_path, "wb");
					if (!f)
						f = (FILE *)forge_host_fopen(OFSI_CACHE_FILE, "wb");
				}
				if (f)
				{
					fwrite(&hdr, 1, sizeof(hdr), f);
					if (comp_sz > 0)
						fwrite(comp, 1, comp_sz, f);
					fclose(f);
				}
			}
			free(comp);
			free(raw);
		}
	}

	f = (FILE *)forge_host_fopen(OFSI_DROPSHIP_FILE, "w");
	if (f)
	{
		fprintf(f, "# OpenForge Indexed Vehicles & Dropships (%d tags across %d maps)\n", s_entry_count, s_map_count);
		for (i = 0; i < s_entry_count; i++)
		{
			if (s_entries[i].group_tag == 'vehi')
			{
				fprintf(f, "%s\t%s\t%u\t%s\n",
					s_entries[i].tag_path,
					s_entries[i].source_map,
					s_entries[i].source_format,
					s_entries[i].source_file);
			}
		}
		fclose(f);
	}
}

static uint64_t compute_cands_fingerprint(struct ofsi_scan_cand const *cands, int cand_count)
{
	uint64_t fp_hash = 14695981039346656037ULL;
	int i;
	for (i = 0; i < cand_count; i++)
	{
		fp_hash = fnv1a_update(fp_hash, cands[i].full_path, strlen(cands[i].full_path));
		fp_hash = fnv1a_update(fp_hash, &cands[i].size, sizeof(cands[i].size));
		fp_hash = fnv1a_update(fp_hash, &cands[i].mtime, sizeof(cands[i].mtime));
	}
	return fp_hash;
}

static void run_index_scan_internal(int force_rescan, int include_custom_and_mcc)
{
	struct ofsi_scan_cand *cands;
	int cand_count, i;
	uint64_t fp_hash;
	struct ofsi_parse_target target;

	if (!ensure_library_alloc())
		return;

	cands = (struct ofsi_scan_cand *)calloc(OPENFORGE_STOCK_MAX_MAPS * 2, sizeof(*cands));
	if (!cands)
		return;

	/* Default scans ONLY Stock Xbox d:\maps! Custom/MCC/Workshop are opened on demand via [M]. */
	cand_count = collect_map_candidates(include_custom_and_mcc, cands, OPENFORGE_STOCK_MAX_MAPS * 2);

	/* Fingerprint is derived from Stock Xbox d:\maps (or all candidates when explicit All scan) */
	if (!include_custom_and_mcc)
	{
		fp_hash = compute_cands_fingerprint(cands, cand_count);
	}
	else
	{
		/* Combine with a marker so All scan keeps a deterministic fingerprint */
		fp_hash = compute_cands_fingerprint(cands, cand_count) ^ 0xA11CA5E5ULL;
	}

	s_map_count = 0;
	s_entry_count = 0;
	s_stock_hash_count = 0;
	reset_hash_table();
	reset_stock_hash_table();

	if (!force_rescan && load_binary_cache(fp_hash))
	{
		free(cands);
		load_manual_binary_cache_and_merge();
		s_scanned = 1;
		return;
	}

	target.into_inspector = 0;
	target.record_stock_hashes = 1;
	target.entry_flags_or = 0u;

	{
		int scan_total = cand_count < OPENFORGE_STOCK_MAX_MAPS ? cand_count : OPENFORGE_STOCK_MAX_MAPS;
		if (scan_total > 0)
			openforge_loading_screen_begin();
		for (i = 0; i < cand_count && s_map_count < OPENFORGE_STOCK_MAX_MAPS; i++)
		{
			float base = (scan_total > 0) ? (0.02f + 0.94f * ((float)i / (float)scan_total)) : 0.0f;
			float span = (scan_total > 0) ? (0.94f / (float)scan_total) : 0.0f;
			if (scan_total > 0)
			{
				char msg[128];
				snprintf(msg, sizeof(msg), "INDEXING MAPS (%d / %d): %s", i + 1, scan_total, cands[i].leaf_name);
				openforge_loading_screen_update_status(base, msg);
			}
			scan_map_file_into(cands[i].full_path, cands[i].leaf_name, base, span, &target);
		}
		free(cands);
		s_last_fingerprint = fp_hash;
		s_scanned = 1;
		write_binary_cache_and_dropships(fp_hash, include_custom_and_mcc ? 1u : 0u);
		load_manual_binary_cache_and_merge();
		if (scan_total > 0)
			openforge_loading_screen_end();
	}
}

void openforge_stock_index_scan(int force_rescan)
{
	if (s_scanned && !force_rescan)
		return;
	run_index_scan_internal(force_rescan, 0);
}

void openforge_stock_index_scan_all_installed(void)
{
	run_index_scan_internal(1, 1);
}

int openforge_stock_index_ready(void) { return s_scanned; }
int openforge_stock_index_map_count(void) { return s_map_count; }

struct openforge_stock_map_info const *openforge_stock_index_map_get(int index)
{
	if (index < 0 || index >= s_map_count)
		return NULL;
	return &s_maps[index];
}

int openforge_stock_index_count(void) { return s_entry_count; }

struct openforge_stock_entry const *openforge_stock_index_get(int index)
{
	if (index < 0 || index >= s_entry_count || !s_entries)
		return NULL;
	return &s_entries[index];
}

int openforge_stock_index_find_in_map(uint32_t group_tag, char const *tag_path, char const *source_map_or_null)
{
	int i, first_any = -1;

	if (!tag_path || !tag_path[0] || !s_entries)
		return -1;

	if (source_map_or_null && source_map_or_null[0])
	{
		for (i = 0; i < s_entry_count; i++)
		{
			if ((group_tag == 0 || s_entries[i].group_tag == group_tag ||
				(group_tag == 'mod2' && s_entries[i].group_tag == 'mode')) &&
				_stricmp(s_entries[i].tag_path, tag_path) == 0 &&
				(_stricmp(s_entries[i].source_map, source_map_or_null) == 0 ||
				 _stricmp(s_entries[i].source_file, source_map_or_null) == 0))
			{
				return i;
			}
		}
	}

	for (i = 0; i < s_entry_count; i++)
	{
		if ((group_tag == 0 || s_entries[i].group_tag == group_tag ||
			(group_tag == 'mod2' && s_entries[i].group_tag == 'mode')) &&
			_stricmp(s_entries[i].tag_path, tag_path) == 0)
		{
			if (s_entries[i].source_format == _openforge_fmt_xbox_v5 ||
				s_entries[i].source_format == _openforge_fmt_ce_v609)
			{
				return i;
			}
			if (first_any < 0)
				first_any = i;
		}
	}
	return first_any;
}

int openforge_stock_index_find(uint32_t group_tag, char const *tag_path)
{
	return openforge_stock_index_find_in_map(group_tag, tag_path, NULL);
}

int openforge_stock_index_has_entry_in_cache(uint32_t group_tag, char const *tag_path, uint32_t source_format, char const *source_file_or_null)
{
	uint32_t slot;
	int i;

	if (!tag_path || !tag_path[0] || !s_entries || s_entry_count <= 0 || !s_hash_inited)
		return 0;

	/* Fast O(1) lookup by (group_tag, source_format, tag_path) */
	slot = (uint32_t)(hash_entry_key(group_tag, source_format, tag_path) & (OFSI_HASH_BUCKETS - 1));
	while (s_hash_buckets[slot] >= 0)
	{
		struct openforge_stock_entry const *ex = &s_entries[s_hash_buckets[slot]];
		if (ex->group_tag == group_tag &&
			ex->source_format == source_format &&
			_stricmp(ex->tag_path, tag_path) == 0)
		{
			if (!source_file_or_null || !source_file_or_null[0] ||
				(ex->flags & OFSI_ENTRY_FLAG_MANUAL) ||
				_stricmp(ex->source_file, source_file_or_null) == 0)
			{
				return 1;
			}
		}
		slot = (slot + 1u) & (OFSI_HASH_BUCKETS - 1);
	}

	if (source_file_or_null && source_file_or_null[0])
	{
		for (i = 0; i < s_entry_count; i++)
		{
			if (s_entries[i].group_tag == group_tag &&
				_stricmp(s_entries[i].source_file, source_file_or_null) == 0 &&
				_stricmp(s_entries[i].tag_path, tag_path) == 0)
			{
				return 1;
			}
		}
	}
	return 0;
}

/* ---------- Fast Header-Peek Installed Maps Catalog (Zero Decompression) ---------- */

int openforge_installed_maps_refresh(void)
{
	struct ofsi_scan_cand *cands;
	int cand_count, i;

	if (!s_installed_maps)
		s_installed_maps = (struct openforge_installed_map *)calloc(OPENFORGE_STOCK_MAX_MAPS, sizeof(*s_installed_maps));
	if (!s_installed_maps)
		return 0;

	cands = (struct ofsi_scan_cand *)calloc(OPENFORGE_STOCK_MAX_MAPS * 2, sizeof(*cands));
	if (!cands)
		return 0;

	cand_count = collect_map_candidates(1, cands, OPENFORGE_STOCK_MAX_MAPS * 2);
	s_installed_map_count = 0;

	for (i = 0; i < cand_count && s_installed_map_count < OPENFORGE_STOCK_MAX_MAPS; i++)
	{
		FILE *fp = fopen(cands[i].full_path, "rb");
		unsigned char hdr[64];
		uint32_t head_sig, ver, decomp_size, tag_off, tag_sz;
		char map_name[64];
		int j, indexed = 0, is_comp = 0;
		struct openforge_installed_map *m;

		if (!fp)
			continue;
		if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
		{
			fclose(fp);
			continue;
		}
		head_sig = read_u32_le(hdr + 0);
		if (head_sig != 'head')
		{
			fclose(fp);
			continue;
		}
		ver = read_u32_le(hdr + 4);
		decomp_size = read_u32_le(hdr + 8);
		tag_off = read_u32_le(hdr + 16);
		tag_sz = read_u32_le(hdr + 20);
		if (ver == _openforge_fmt_ocem ||
			(ver != _openforge_fmt_xbox_v5 && ver != _openforge_fmt_pc_retail &&
			ver != _openforge_fmt_ce_v609 && ver != _openforge_fmt_mcc_v13))
		{
			fclose(fp);
			continue;
		}

		memset(map_name, 0, sizeof(map_name));
		memcpy(map_name, hdr + 32, 31);
		if (!map_name[0])
			snprintf(map_name, sizeof(map_name), "%s", cands[i].leaf_name);
		if (_stricmp(map_name, "ui") == 0 || _stricmp(map_name, "bitmaps") == 0 ||
			_stricmp(map_name, "sounds") == 0 || _stricmp(map_name, "loc") == 0 ||
			_stricmp(map_name, "_openforge_test") == 0)
		{
			fclose(fp);
			continue;
		}

		if ((ver == _openforge_fmt_xbox_v5 || ver == _openforge_fmt_ce_v609) &&
			(uint64_t)tag_off + (uint64_t)tag_sz > cands[i].size &&
			cands[i].size >= 2050ULL)
		{
			unsigned char peek[2] = { 0, 0 };
			if (fseek(fp, 2048, SEEK_SET) == 0 && fread(peek, 1, 2, fp) == 2 && peek[0] == 0x78)
				is_comp = 1;
		}
		fclose(fp);

		for (j = 0; j < s_map_count; j++)
		{
			if (_stricmp(s_maps[j].file_path, cands[i].full_path) == 0)
			{
				indexed = 1;
				break;
			}
		}

		m = &s_installed_maps[s_installed_map_count++];
		memset(m, 0, sizeof(*m));
		snprintf(m->map_name, sizeof(m->map_name), "%s", map_name);
		snprintf(m->leaf_name, sizeof(m->leaf_name), "%s", cands[i].leaf_name);
		snprintf(m->file_path, sizeof(m->file_path), "%s", cands[i].full_path);
		m->format_version = ver;
		m->file_size = (uint32_t)(cands[i].size > 0ULL ? cands[i].size : decomp_size);
		m->source_kind = (uint32_t)cands[i].priority;
		m->is_compressed = is_comp;
		m->is_indexed = indexed;
	}

	free(cands);
	return s_installed_map_count;
}

int openforge_installed_maps_count(void)
{
	return s_installed_map_count;
}

struct openforge_installed_map const *openforge_installed_maps_get(int index)
{
	if (!s_installed_maps || index < 0 || index >= s_installed_map_count)
		return NULL;
	return &s_installed_maps[index];
}

/* ---------- On-Demand Single-Map Inspector & Selective/All Import ---------- */

int openforge_map_inspect_open(char const *file_path, char const *leaf_name)
{
	struct ofsi_parse_target target;
	int need_loading_ui = 0;
	int i;

	if (!file_path || !file_path[0])
		return 0;
	if (!s_inspect_entries)
		s_inspect_entries = (struct openforge_stock_entry *)calloc(OPENFORGE_INSPECT_MAX_ENTRIES, sizeof(*s_inspect_entries));
	if (!s_inspect_entries)
		return 0;

	s_inspect_count = 0;
	s_inspect_map_name[0] = '\0';
	s_inspect_file[0] = '\0';
	s_inspect_format = 0;
	s_inspect_tag_count = 0;

	for (i = 0; i < s_installed_map_count; i++)
	{
		if (_stricmp(s_installed_maps[i].file_path, file_path) == 0)
		{
			if (s_installed_maps[i].is_compressed || s_installed_maps[i].format_version == _openforge_fmt_mcc_v13)
				need_loading_ui = 1;
			break;
		}
	}
	if (need_loading_ui)
	{
		char msg[128];
		snprintf(msg, sizeof(msg), "OPENING MAP: %s", leaf_name ? leaf_name : file_path);
		openforge_loading_screen_begin();
		openforge_loading_screen_update_status(0.05f, msg);
	}

	target.into_inspector = 1;
	target.record_stock_hashes = 0;
	target.entry_flags_or = OFSI_ENTRY_FLAG_MANUAL;
	scan_map_file_into(file_path, leaf_name ? leaf_name : file_path, 0.05f, 0.90f, &target);

	if (need_loading_ui)
		openforge_loading_screen_end();
	return s_inspect_count > 0;
}

static void ofsi_import_progress_cb(int done, int total, char const *phase, void *user)
{
	char const *mname = (char const *)user;
	float frac = (total > 0) ? (0.12f + 0.80f * ((float)done / (float)total)) : 0.50f;
	char msg[160];
	if (frac < 0.05f) frac = 0.05f;
	if (frac > 0.96f) frac = 0.96f;
	snprintf(msg, sizeof(msg), "%s: %d / %d (%s)",
		phase ? phase : "IMPORTING TAGS", done, total, mname ? mname : "map");
	openforge_loading_screen_update_status(frac, msg);
}

void openforge_map_inspect_close(void)
{
	s_inspect_count = 0;
	s_inspect_map_name[0] = '\0';
	s_inspect_file[0] = '\0';
	s_inspect_format = 0;
	s_inspect_tag_count = 0;
}

int openforge_map_inspect_count(void) { return s_inspect_count; }

struct openforge_stock_entry const *openforge_map_inspect_get(int index)
{
	if (!s_inspect_entries || index < 0 || index >= s_inspect_count)
		return NULL;
	return &s_inspect_entries[index];
}

char const *openforge_map_inspect_name(void) { return s_inspect_map_name; }
char const *openforge_map_inspect_file(void) { return s_inspect_file; }
uint32_t openforge_map_inspect_format(void) { return s_inspect_format; }

static int ofsi_is_companion_group(uint32_t grp)
{
	return grp == 'vehi' || grp == 'weap' || grp == 'actv' || grp == 'bipd' ||
		grp == 'scen' || grp == 'mach' || grp == 'ctrl' || grp == 'lifi' || grp == 'eqip';
}

static uint32_t ofsi_norm_group(uint32_t g)
{
	if (g == 'mod2') return 'mode';
	if (g == 'scex') return 'schi';
	return g;
}

static int ofsi_group_match(uint32_t a, uint32_t b)
{
	return ofsi_norm_group(a) == ofsi_norm_group(b);
}

static size_t ofsi_read_tag_name_lower(
	unsigned char const *buf,
	size_t buf_len,
	uint32_t magic,
	uint32_t name_va,
	char *out,
	size_t out_cap)
{
	size_t off, k = 0;
	if (!out || out_cap == 0)
		return 0;
	out[0] = '\0';
	if (!buf || name_va < magic)
		return 0;
	off = (size_t)(name_va - magic);
	if (off >= buf_len)
		return 0;
	while (off + k < buf_len && k + 1 < out_cap && buf[off + k] != 0)
	{
		unsigned char c = buf[off + k];
		out[k] = (c == '/') ? '\\' : (char)tolower(c);
		k++;
	}
	out[k] = '\0';
	return k;
}

static struct tag_schema_group const *ofsi_find_schema_group(uint32_t group_tag, uint32_t source_format)
{
	struct tag_schema_group const *const *list;
	struct tag_schema_group const *group;

	if (source_format != _openforge_fmt_xbox_v5)
	{
		for (group = tag_schema_custom_edition_groups; group->group_tag; group++)
		{
			if (group->group_tag == group_tag)
				return group;
		}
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

struct ofsi_rel_ctx
{
	unsigned char const *tag_buf;
	size_t tag_buf_len;
	uint32_t magic_base;
	uint32_t source_format;
	size_t table_off;
	uint32_t tag_count;
	uint8_t *visited;
	uint8_t *is_seed;
	uint8_t *direct_hit;
	int *queue_idx;
	int q_tail;
	int max_queue;
};

static void ofsi_rel_enqueue_datum(struct ofsi_rel_ctx *ctx, uint32_t datum)
{
	uint32_t abs_idx;
	uint32_t entry_datum;
	uint32_t grp;
	if (datum == 0u || datum == 0xFFFFFFFFu)
		return;
	abs_idx = datum & 0xFFFFu;
	if (abs_idx >= ctx->tag_count)
		return;
	entry_datum = read_u32_le(ctx->tag_buf + ctx->table_off + (size_t)abs_idx * 32u + 0x0Cu);
	if (entry_datum != datum)
		return;
	grp = read_u32_le(ctx->tag_buf + ctx->table_off + (size_t)abs_idx * 32u + 0x00u);
	if (grp == 'scnr' || grp == 'sbsp')
		return;
	if (!ctx->is_seed[abs_idx])
		ctx->direct_hit[abs_idx] = 1u;
	if (ctx->visited[abs_idx])
		return;
	ctx->visited[abs_idx] = 1u;
	if (ctx->q_tail < ctx->max_queue)
		ctx->queue_idx[ctx->q_tail++] = (int)abs_idx;
}

static void ofsi_rel_walk_schema_def(
	struct ofsi_rel_ctx *ctx,
	struct tag_schema_definition const *def,
	size_t base_off,
	int schema_depth)
{
	struct tag_schema_field const *f;
	if (!def || !def->fields || def->size <= 0 || schema_depth > 6)
		return;
	if (base_off + (size_t)def->size > ctx->tag_buf_len)
		return;

	for (f = def->fields; f->type != _tag_schema_terminator; f++)
	{
		int16_t k;
		int16_t fcnt = f->count > 0 ? f->count : 1;
		size_t fstride = f->size > 0 ? (size_t)f->size : 0u;
		for (k = 0; k < fcnt; k++)
		{
			size_t foff = base_off + (size_t)f->offset + (size_t)k * fstride;
			if (foff >= ctx->tag_buf_len)
				break;
			if (f->type == _tag_schema_struct)
			{
				struct tag_schema_definition const *sub = (struct tag_schema_definition const *)f->definition;
				if (sub)
					ofsi_rel_walk_schema_def(ctx, sub, foff, schema_depth + 1);
			}
			else if (f->type == _tag_schema_reference)
			{
				if (foff + 16u <= ctx->tag_buf_len)
					ofsi_rel_enqueue_datum(ctx, read_u32_le(ctx->tag_buf + foff + 12u));
			}
			else if (f->type == _tag_schema_tag_index)
			{
				if (foff + 4u <= ctx->tag_buf_len)
					ofsi_rel_enqueue_datum(ctx, read_u32_le(ctx->tag_buf + foff));
			}
			else if (f->type == _tag_schema_block)
			{
				struct tag_schema_definition const *child = (struct tag_schema_definition const *)f->definition;
				if (child && child->size > 0 && foff + 12u <= ctx->tag_buf_len)
				{
					int32_t cnt = (int32_t)read_u32_le(ctx->tag_buf + foff + 0u);
					uint32_t ptr = read_u32_le(ctx->tag_buf + foff + 4u);
					if (cnt > 0 && cnt <= 2048 && ptr >= ctx->magic_base)
					{
						size_t elem_off = (size_t)(ptr - ctx->magic_base);
						size_t total_blk = (size_t)cnt * (size_t)child->size;
						if (elem_off + total_blk <= ctx->tag_buf_len)
						{
							int32_t ei;
							int32_t walk_cnt = (cnt > 512) ? 512 : cnt;
							for (ei = 0; ei < walk_cnt; ei++)
							{
								ofsi_rel_walk_schema_def(
									ctx, child, elem_off + (size_t)ei * (size_t)child->size, schema_depth + 1);
							}
						}
					}
				}
			}
		}
	}
}

static int ofsi_is_generic_segment(char const *seg)
{
	static char const *const k_generic[] = {
		"vehicles", "vehicle", "weapons", "weapon", "bipeds", "biped",
		"scenery", "actors", "actor", "characters", "character", "devices",
		"machines", "controls", "equipment", "projectiles", "effects",
		"models", "animations", "collision", "physics", "shaders", "bitmaps",
		"sounds", "ui", "hud", "tags", "objects", "props", "ai", "turrets",
		"_shared", "shared", "evolved", "cmt", "halo", "halo2", "halo3",
		"halo_reach", "reach", "custom", "h1", "h2", "h3", "levels",
		"globals", "test", "misc", "base", "main", "common", "default",
		"door", "doors", "rock", "rocks", "tree", "trees", "wall", "walls",
		"item", "items", "ammo", "unit", "units", "gun", "guns"
	};
	size_t i;
	if (!seg || !seg[0])
		return 1;
	for (i = 0; i < sizeof(k_generic) / sizeof(k_generic[0]); i++)
	{
		if (strcmp(seg, k_generic[i]) == 0)
			return 1;
	}
	return 0;
}

static int ofsi_is_group_subdir(char const *seg)
{
	static char const *const k_grpdirs[] = {
		"vehicles", "weapons", "bipeds", "scenery", "actors", "characters",
		"devices", "machines", "controls", "equipment", "ai", "turrets",
		"_shared", "shared", "tags"
	};
	size_t i;
	if (!seg || !seg[0])
		return 0;
	for (i = 0; i < sizeof(k_grpdirs) / sizeof(k_grpdirs[0]); i++)
	{
		if (strcmp(seg, k_grpdirs[i]) == 0)
			return 1;
	}
	return 0;
}

static int ofsi_is_wreck_or_debris_leaf(char const *leaf)
{
	if (!leaf || !leaf[0])
		return 0;
	return strstr(leaf, "_wreck") != NULL ||
		strstr(leaf, "wreckage") != NULL ||
		strstr(leaf, "_debris") != NULL ||
		strstr(leaf, "debris") != NULL ||
		strstr(leaf, "_destroyed") != NULL ||
		strstr(leaf, "_husk") != NULL ||
		strstr(leaf, "_dead") != NULL ||
		strstr(leaf, "_trash") != NULL;
}

static void ofsi_extract_family_info(
	char const *seed_path,
	char *out_family_root,
	size_t family_root_cap,
	int *out_is_asset_folder,
	char *out_family_token,
	size_t family_token_cap,
	char *out_seed_leaf,
	size_t seed_leaf_cap)
{
	char norm[256];
	char *slash;
	size_t len, i;
	int stripped = 0;

	out_family_root[0] = '\0';
	out_family_token[0] = '\0';
	out_seed_leaf[0] = '\0';
	*out_is_asset_folder = 0;
	if (!seed_path || !seed_path[0])
		return;

	len = strlen(seed_path);
	if (len >= sizeof(norm)) len = sizeof(norm) - 1u;
	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char)seed_path[i];
		norm[i] = (c == '/') ? '\\' : (char)tolower(c);
	}
	norm[len] = '\0';

	slash = strrchr(norm, '\\');
	if (!slash)
	{
		snprintf(out_seed_leaf, seed_leaf_cap, "%s", norm);
		snprintf(out_family_token, family_token_cap, "%s", norm);
		return;
	}
	snprintf(out_seed_leaf, seed_leaf_cap, "%s", slash + 1);
	*slash = '\0';

	while (stripped < 2)
	{
		char *parent_slash = strrchr(norm, '\\');
		char const *last_seg = parent_slash ? (parent_slash + 1) : norm;
		if (!parent_slash || !ofsi_is_group_subdir(last_seg))
			break;
		*parent_slash = '\0';
		stripped++;
	}

	{
		char *parent_slash = strrchr(norm, '\\');
		char const *last_seg = parent_slash ? (parent_slash + 1) : norm;
		if (strchr(norm, '\\') != NULL && !ofsi_is_generic_segment(last_seg) &&
			(strstr(out_seed_leaf, last_seg) != NULL || strcmp(out_seed_leaf, last_seg) == 0))
		{
			snprintf(out_family_root, family_root_cap, "%s\\", norm);
			snprintf(out_family_token, family_token_cap, "%s", last_seg);
			*out_is_asset_folder = 1;
		}
		else
		{
			/* Restore original directory without stripping parent folder into e.g. levels\b30 */
			char orig_dir[256];
			char *s2;
			len = strlen(seed_path);
			if (len >= sizeof(orig_dir)) len = sizeof(orig_dir) - 1u;
			for (i = 0; i < len; i++)
			{
				unsigned char c = (unsigned char)seed_path[i];
				orig_dir[i] = (c == '/') ? '\\' : (char)tolower(c);
			}
			orig_dir[len] = '\0';
			s2 = strrchr(orig_dir, '\\');
			if (s2)
			{
				s2[1] = '\0';
				snprintf(out_family_root, family_root_cap, "%s", orig_dir);
			}
			snprintf(out_family_token, family_token_cap, "%s", out_seed_leaf);
		}
	}
}

static int ofsi_has_path_segment(char const *path, char const *seg)
{
	char needle[260];
	size_t nlen;
	if (!path || !seg || !seg[0])
		return 0;
	snprintf(needle, sizeof(needle), "\\%s\\", seg);
	if (strstr(path, needle) != NULL)
		return 1;
	nlen = strlen(seg);
	if (_strnicmp(path, seg, nlen) == 0 && path[nlen] == '\\')
		return 1;
	return 0;
}

static int ofsi_leaf_matches_token(char const *leaf, char const *tok)
{
	size_t tlen;
	if (!leaf || !tok || !tok[0])
		return 0;
	tlen = strlen(tok);
	if (tlen < 4u)
		return 0;
	if (strcmp(leaf, tok) == 0)
		return 1;
	if (strncmp(leaf, tok, tlen) == 0 && (leaf[tlen] == '_' || leaf[tlen] == '-'))
		return 1;
	return 0;
}

static int find_related_multi_in_map(
	char const *source_file,
	uint32_t source_format,
	uint32_t const *seed_groups,
	char const *const *seed_paths,
	int seed_count,
	uint32_t *out_groups,
	char (*out_paths)[256],
	int max_out)
{
	FILE *mcc_fp = NULL;
	struct mcc_runtime *mcc_rt = NULL;
	unsigned char *owned_buf = NULL;
	unsigned char const *tag_buf = NULL;
	size_t tag_buf_len = 0;
	uint32_t magic_base = 0, tags_va = 0, tag_count = 0;
	size_t table_off = 0;
	struct ofsi_rel_ctx ctx;
	uint8_t *emitted = NULL;
	int out_cnt = 0;
	int q_head = 0;
	int s;
	uint32_t ti;

	if (!source_file || !source_file[0] || !seed_groups || !seed_paths || seed_count <= 0 ||
		!out_groups || !out_paths || max_out <= 0)
	{
		return 0;
	}

	if (source_format == _openforge_fmt_mcc_v13)
	{
		mcc_fp = fopen(source_file, "rb");
		if (!mcc_fp)
			return 0;
		mcc_rt = mcc_forge_browser_open_index_only(mcc_fp, source_file);
		if (!mcc_rt)
		{
			fclose(mcc_fp);
			return 0;
		}
		tag_buf = mcc_forge_browser_raw_tags(mcc_rt);
		tag_buf_len = (size_t)mcc_forge_browser_tag_data_size(mcc_rt);
		magic_base = (uint32_t)mcc_forge_browser_tag_base(mcc_rt);
		tag_count = (uint32_t)mcc_forge_browser_tag_count(mcc_rt);
		if (!tag_buf || tag_buf_len < 40u || tag_count == 0u || tag_count > 16384u)
		{
			mcc_forge_browser_close(mcc_rt);
			fclose(mcc_fp);
			return 0;
		}
		tags_va = read_u32_le(tag_buf + 0u);
		table_off = (tags_va >= magic_base && (size_t)(tags_va - magic_base) + (size_t)tag_count * 32u <= tag_buf_len)
			? (size_t)(tags_va - magic_base)
			: 40u;
	}
	else
	{
		unsigned long sz = 0;
		struct tag_import_donor *donor = tag_import_pack_open(NULL, source_file);
		if (!donor)
			return 0;
		owned_buf = tag_import_pack_tags(donor, &sz);
		tag_import_pack_close(donor);
		if (!owned_buf || sz < 40u)
		{
			free(owned_buf);
			return 0;
		}
		tag_buf = owned_buf;
		tag_buf_len = (size_t)sz;
		tags_va = read_u32_le(tag_buf + 0x00u);
		tag_count = read_u32_le(tag_buf + 0x0Cu);
		magic_base = (source_format == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;
		if (source_format == _openforge_fmt_xbox_v5 && tags_va >= 0x24u)
			magic_base = tags_va - 0x24u;
		else if (source_format != _openforge_fmt_xbox_v5 && tags_va >= 0x40000028u)
			magic_base = tags_va - 0x28u;
		if (tag_count == 0u || tag_count > 16384u || tags_va < magic_base)
		{
			free(owned_buf);
			return 0;
		}
		table_off = (size_t)(tags_va - magic_base);
	}

	if (table_off + (size_t)tag_count * 32u > tag_buf_len)
	{
		if (mcc_rt) { mcc_forge_browser_close(mcc_rt); fclose(mcc_fp); }
		free(owned_buf);
		return 0;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.tag_buf = tag_buf;
	ctx.tag_buf_len = tag_buf_len;
	ctx.magic_base = magic_base;
	ctx.source_format = source_format;
	ctx.table_off = table_off;
	ctx.tag_count = tag_count;
	ctx.max_queue = (tag_count > 2048u) ? 2048 : (int)tag_count;
	ctx.visited = (uint8_t *)calloc(tag_count, 1);
	ctx.is_seed = (uint8_t *)calloc(tag_count, 1);
	ctx.direct_hit = (uint8_t *)calloc(tag_count, 1);
	ctx.queue_idx = (int *)malloc((size_t)ctx.max_queue * sizeof(int));
	emitted = (uint8_t *)calloc(tag_count, 1);
	if (!ctx.visited || !ctx.is_seed || !ctx.direct_hit || !ctx.queue_idx || !emitted)
	{
		free(ctx.visited); free(ctx.is_seed); free(ctx.direct_hit); free(ctx.queue_idx); free(emitted);
		if (mcc_rt) { mcc_forge_browser_close(mcc_rt); fclose(mcc_fp); }
		free(owned_buf);
		return 0;
	}

	/* Seed matching */
	for (ti = 0; ti < tag_count; ti++)
	{
		unsigned char const *te = tag_buf + table_off + (size_t)ti * 32u;
		uint32_t grp = read_u32_le(te + 0x00u);
		uint32_t name_va = read_u32_le(te + 0x10u);
		char nm[256];
		if (!ofsi_read_tag_name_lower(tag_buf, tag_buf_len, magic_base, name_va, nm, sizeof(nm)))
			continue;
		for (s = 0; s < seed_count; s++)
		{
			if (!seed_paths[s] || !seed_paths[s][0])
				continue;
			if (ofsi_group_match(grp, seed_groups[s]) && _stricmp(nm, seed_paths[s]) == 0)
			{
				ctx.is_seed[ti] = 1u;
				if (!ctx.visited[ti])
				{
					ctx.visited[ti] = 1u;
					if (ctx.q_tail < ctx.max_queue)
						ctx.queue_idx[ctx.q_tail++] = (int)ti;
				}
				break;
			}
		}
	}

	/* Pass 1: Transitive schema-guided tag reference closure across all tag groups */
	while (q_head < ctx.q_tail)
	{
		uint32_t cur_ti = (uint32_t)ctx.queue_idx[q_head++];
		unsigned char const *te = tag_buf + table_off + (size_t)cur_ti * 32u;
		uint32_t grp = read_u32_le(te + 0x00u);
		uint32_t data_va = read_u32_le(te + 0x14u);
		struct tag_schema_group const *sg;
		if (data_va < magic_base)
			continue;
		sg = ofsi_find_schema_group(grp, source_format);
		if (sg && sg->definition)
			ofsi_rel_walk_schema_def(&ctx, sg->definition, (size_t)(data_va - magic_base), 0);
	}

	/* Emit Pass 1 companion objects/actors discovered via tag references */
	for (ti = 0; ti < tag_count && out_cnt < max_out; ti++)
	{
		unsigned char const *te;
		uint32_t grp, name_va;
		char nm[256];
		if (!ctx.direct_hit[ti] || ctx.is_seed[ti] || emitted[ti])
			continue;
		te = tag_buf + table_off + (size_t)ti * 32u;
		grp = read_u32_le(te + 0x00u);
		if (!ofsi_is_companion_group(grp))
			continue;
		name_va = read_u32_le(te + 0x10u);
		if (!ofsi_read_tag_name_lower(tag_buf, tag_buf_len, magic_base, name_va, nm, sizeof(nm)))
			continue;
		if (source_format != _openforge_fmt_xbox_v5 && openforge_stock_index_has_stock_xbox(grp, nm))
			continue;
		emitted[ti] = 1u;
		out_groups[out_cnt] = grp;
		snprintf(out_paths[out_cnt], 256u, "%s", nm);
		out_cnt++;
	}

	/* Pass 2: Asset-family sibling & _shared folder part discovery */
	for (s = 0; s < seed_count && out_cnt < max_out; s++)
	{
		char family_root[256], family_token[64], seed_leaf[64];
		int is_asset_folder = 0, seed_is_wreck = 0, added_for_seed = 0;
		if (!seed_paths[s] || !seed_paths[s][0])
			continue;
		ofsi_extract_family_info(
			seed_paths[s],
			family_root, sizeof(family_root),
			&is_asset_folder,
			family_token, sizeof(family_token),
			seed_leaf, sizeof(seed_leaf));
		seed_is_wreck = ofsi_is_wreck_or_debris_leaf(seed_leaf);

		for (ti = 0; ti < tag_count && out_cnt < max_out && added_for_seed < 32; ti++)
		{
			unsigned char const *te;
			uint32_t grp, name_va;
			char nm[256];
			char const *slash, *c_leaf;
			int matched = 0;

			if (ctx.is_seed[ti] || emitted[ti])
				continue;
			te = tag_buf + table_off + (size_t)ti * 32u;
			grp = read_u32_le(te + 0x00u);
			if (!ofsi_is_companion_group(grp))
				continue;
			name_va = read_u32_le(te + 0x10u);
			if (!ofsi_read_tag_name_lower(tag_buf, tag_buf_len, magic_base, name_va, nm, sizeof(nm)))
				continue;
			slash = strrchr(nm, '\\');
			c_leaf = slash ? (slash + 1) : nm;
			if (!seed_is_wreck && ofsi_is_wreck_or_debris_leaf(c_leaf))
				continue;

			if (is_asset_folder && family_root[0] &&
				_strnicmp(nm, family_root, strlen(family_root)) == 0)
			{
				matched = 1;
			}
			else if (!is_asset_folder && family_root[0] &&
				_strnicmp(nm, family_root, strlen(family_root)) == 0 &&
				ofsi_leaf_matches_token(c_leaf, family_token))
			{
				matched = 1;
			}
			else if (!ofsi_is_generic_segment(family_token) &&
				ofsi_has_path_segment(nm, family_token) &&
				(ofsi_leaf_matches_token(c_leaf, family_token) || ofsi_has_path_segment(nm, "_shared")))
			{
				matched = 1;
			}

			if (!matched)
				continue;
			emitted[ti] = 1u;
			out_groups[out_cnt] = grp;
			snprintf(out_paths[out_cnt], 256u, "%s", nm);
			out_cnt++;
			added_for_seed++;
		}
	}

	free(ctx.visited);
	free(ctx.is_seed);
	free(ctx.direct_hit);
	free(ctx.queue_idx);
	free(emitted);
	if (mcc_rt)
	{
		mcc_forge_browser_close(mcc_rt);
		fclose(mcc_fp);
	}
	free(owned_buf);
	return out_cnt;
}

int openforge_stock_index_register_temp_entry(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char const *source_file,
	uint32_t source_format)
{
	if (!tag_path || !tag_path[0] || !source_file || !source_file[0])
		return 0;
	if (!ensure_library_alloc())
		return 0;
	add_entry_unique(group_tag, tag_path, source_map ? source_map : "", source_file,
		source_format, 0u, 0u, OFSI_ENTRY_FLAG_MANUAL);
	return 1;
}

int openforge_stock_index_find_related_in_map(
	char const *source_file,
	uint32_t source_format,
	uint32_t root_group_tag,
	char const *root_tag_path,
	uint32_t *out_groups,
	char (*out_paths)[256],
	int max_out)
{
	return find_related_multi_in_map(
		source_file, source_format, &root_group_tag, &root_tag_path, 1,
		out_groups, out_paths, max_out);
}

int openforge_map_inspect_expand_related(
	int const *seed_indices,
	int seed_count,
	int *out_indices,
	int max_out)
{
	uint32_t *s_groups, *r_groups;
	char const **s_paths;
	char (*r_paths)[256];
	uint8_t *seen;
	int s_cnt = 0, r_cnt, k, j, out_cnt = 0;

	if (!s_inspect_entries || s_inspect_count <= 0 || !seed_indices || seed_count <= 0 ||
		!out_indices || max_out <= 0 || !s_inspect_file[0])
	{
		return 0;
	}

	s_groups = (uint32_t *)malloc((size_t)seed_count * sizeof(uint32_t));
	s_paths = (char const **)malloc((size_t)seed_count * sizeof(char const *));
	r_groups = (uint32_t *)malloc(256u * sizeof(uint32_t));
	r_paths = (char (*)[256])malloc(256u * sizeof(*r_paths));
	seen = (uint8_t *)calloc((size_t)s_inspect_count, 1);
	if (!s_groups || !s_paths || !r_groups || !r_paths || !seen)
	{
		free(s_groups); free(s_paths); free(r_groups); free(r_paths); free(seen);
		return 0;
	}

	for (k = 0; k < seed_count; k++)
	{
		int idx = seed_indices[k];
		if (idx < 0 || idx >= s_inspect_count || seen[idx])
			continue;
		seen[idx] = 1u;
		s_groups[s_cnt] = s_inspect_entries[idx].group_tag;
		s_paths[s_cnt] = s_inspect_entries[idx].tag_path;
		s_cnt++;
	}

	if (s_cnt > 0)
	{
		int cap = (max_out < 256) ? max_out : 256;
		r_cnt = find_related_multi_in_map(
			s_inspect_file, s_inspect_format,
			s_groups, s_paths, s_cnt,
			r_groups, r_paths, cap);
		for (k = 0; k < r_cnt && out_cnt < max_out; k++)
		{
			for (j = 0; j < s_inspect_count; j++)
			{
				if (seen[j])
					continue;
				if (ofsi_group_match(s_inspect_entries[j].group_tag, r_groups[k]) &&
					_stricmp(s_inspect_entries[j].tag_path, r_paths[k]) == 0)
				{
					seen[j] = 1u;
					out_indices[out_cnt++] = j;
					break;
				}
			}
		}
	}

	free(s_groups);
	free(s_paths);
	free(r_groups);
	free(r_paths);
	free(seen);
	return out_cnt;
}

int openforge_stock_index_import_inspected_indices(
	int const *indices,
	int count,
	struct openforge_dedup_report *out_dedup)
{
	struct openforge_stock_map_info m;
	uint32_t *all_groups = NULL, *pal_groups = NULL;
	char const **all_paths = NULL, **pal_paths = NULL;
	int *comp_indices = NULL;
	int comp_cnt = 0, total_idx_cnt;
	int all_cnt = 0, pal_cnt = 0, k, i;

	if (out_dedup)
		memset(out_dedup, 0, sizeof(*out_dedup));
	if (!s_inspect_entries || s_inspect_count <= 0 || !indices || count <= 0)
		return 0;
	if (!ensure_library_alloc())
		return 0;

	comp_indices = (int *)malloc(256u * sizeof(int));
	if (comp_indices)
		comp_cnt = openforge_map_inspect_expand_related(indices, count, comp_indices, 256);
	total_idx_cnt = count + comp_cnt;

	all_groups = (uint32_t *)malloc((size_t)total_idx_cnt * sizeof(uint32_t));
	all_paths = (char const **)malloc((size_t)total_idx_cnt * sizeof(char const *));
	pal_groups = (uint32_t *)malloc((size_t)total_idx_cnt * sizeof(uint32_t));
	pal_paths = (char const **)malloc((size_t)total_idx_cnt * sizeof(char const *));
	if (!all_groups || !all_paths || !pal_groups || !pal_paths)
	{
		free(comp_indices); free(all_groups); free(all_paths); free(pal_groups); free(pal_paths);
		return 0;
	}

	memset(&m, 0, sizeof(m));
	snprintf(m.map_name, sizeof(m.map_name), "%s", s_inspect_map_name);
	snprintf(m.file_path, sizeof(m.file_path), "%s", s_inspect_file);
	m.format_version = s_inspect_format;
	m.tag_count = s_inspect_tag_count;
	add_map_if_missing(&m);

	for (k = 0; k < total_idx_cnt; k++)
	{
		int idx = (k < count) ? indices[k] : comp_indices[k - count];
		struct openforge_stock_entry const *e;
		if (idx < 0 || idx >= s_inspect_count)
			continue;
		e = &s_inspect_entries[idx];
		add_entry_unique(e->group_tag, e->tag_path, e->source_map, e->source_file,
			e->source_format, e->datum_index, e->tag_offset, e->flags | OFSI_ENTRY_FLAG_MANUAL);
		all_groups[all_cnt] = e->group_tag;
		all_paths[all_cnt] = e->tag_path;
		all_cnt++;

		if (group_is_object(e->group_tag) || e->group_tag == 'effe' || e->group_tag == 'deca' || e->group_tag == 'actv')
		{
			pal_groups[pal_cnt] = e->group_tag;
			pal_paths[pal_cnt] = e->tag_path;
			pal_cnt++;
		}
	}

	for (i = 0; i < s_installed_map_count; i++)
	{
		if (_stricmp(s_installed_maps[i].file_path, s_inspect_file) == 0)
			s_installed_maps[i].is_indexed = 1;
	}

	if (all_cnt > 0)
	{
		char msg[160];
		openforge_loading_screen_begin();
		snprintf(msg, sizeof(msg), "SAVING TAG CACHE: %d tags (%s)", all_cnt, s_inspect_map_name);
		openforge_loading_screen_update_status(0.08f, msg);
		save_manual_binary_cache();
		openforge_shared_pool_ingest_donor_tags_ex(
			s_inspect_file,
			s_inspect_format,
			all_groups,
			all_paths,
			all_cnt,
			NULL,
			out_dedup,
			ofsi_import_progress_cb,
			s_inspect_map_name);
		if (out_dedup)
			out_dedup->companion_tags_added = (uint32_t)comp_cnt;
		if (pal_cnt > 0)
		{
			snprintf(msg, sizeof(msg), "ADDING %d TAGS TO PALETTE (%s)", pal_cnt, s_inspect_map_name);
			openforge_loading_screen_update_status(0.95f, msg);
			forge_import_tags_batch_to_palette(
				pal_groups, pal_paths,
				s_inspect_map_name, s_inspect_file, s_inspect_format, pal_cnt);
		}
		openforge_loading_screen_end();
	}

	free(comp_indices);
	free(all_groups);
	free(all_paths);
	free(pal_groups);
	free(pal_paths);
	return all_cnt;
}

/* ---------- Lazy Single-Map Donor Loader (replaces monolithic pack file) ---------- */

struct tag_import_donor *tag_import_pack_open(char const *pack, char const *map)
{
	char const *target_path = NULL;
	int i;
	FILE *fp;
	long fsize_long;
	size_t fsize;
	unsigned char hdr[2048];
	uint32_t ver, decomp_size, tag_off, tag_sz;
	struct tag_import_donor *d;
	int is_zlib = 0;

	(void)pack;
	openforge_stock_index_scan(0);
	if (!map || !map[0])
		return NULL;
	for (i = 0; i < s_map_count; i++)
	{
		if (_stricmp(s_maps[i].map_name, map) == 0 ||
			_stricmp(s_maps[i].file_path, map) == 0)
		{
			target_path = s_maps[i].file_path;
			break;
		}
	}
	if (!target_path)
	{
		if (s_installed_map_count == 0)
			openforge_installed_maps_refresh();
		for (i = 0; i < s_installed_map_count; i++)
		{
			if (_stricmp(s_installed_maps[i].map_name, map) == 0 ||
				_stricmp(s_installed_maps[i].file_path, map) == 0 ||
				_stricmp(s_installed_maps[i].leaf_name, map) == 0)
			{
				target_path = s_installed_maps[i].file_path;
				break;
			}
		}
	}
	if (!target_path)
		target_path = map;

	fp = fopen(target_path, "rb");
	if (!fp)
		return NULL;
	if (fseek(fp, 0, SEEK_END) != 0 || (fsize_long = ftell(fp)) < 2048 || fseek(fp, 0, SEEK_SET) != 0)
	{
		fclose(fp);
		return NULL;
	}
	fsize = (size_t)fsize_long;
	if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
	{
		fclose(fp);
		return NULL;
	}
	ver = read_u32_le(hdr + 4);
	decomp_size = read_u32_le(hdr + 8);
	tag_off = read_u32_le(hdr + 16);
	tag_sz = read_u32_le(hdr + 20);
	if (decomp_size < 2048u || tag_off < 2048u ||
		(uint64_t)tag_off + (uint64_t)tag_sz > (uint64_t)decomp_size || decomp_size > 0x30000000u)
	{
		fclose(fp);
		return NULL;
	}
	if ((ver == _openforge_fmt_xbox_v5 || ver == _openforge_fmt_ce_v609) && fsize >= 2050)
	{
		unsigned char peek[2] = { 0, 0 };
		if ((uint64_t)tag_off + (uint64_t)tag_sz > (uint64_t)fsize &&
			fseek(fp, 2048, SEEK_SET) == 0 && fread(peek, 1, 2, fp) == 2 && peek[0] == 0x78)
		{
			is_zlib = 1;
		}
	}

	d = (struct tag_import_donor *)calloc(1, sizeof(*d));
	if (!d)
	{
		fclose(fp);
		return NULL;
	}
	d->format_version = ver;
	d->magic_base = (ver == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;
	d->tag_data_offset = tag_off;
	d->tag_data_size = tag_sz;
	d->map_size = is_zlib ? decomp_size : fsize;
	d->map_bytes = (unsigned char *)malloc(d->map_size);
	if (!d->map_bytes)
	{
		free(d);
		fclose(fp);
		return NULL;
	}
	memcpy(d->map_bytes, hdr, 2048);

	if (!is_zlib)
	{
		size_t rem = d->map_size - 2048;
		if (fseek(fp, 2048, SEEK_SET) != 0 || fread(d->map_bytes + 2048, 1, rem, fp) != rem)
		{
			free(d->map_bytes);
			free(d);
			fclose(fp);
			return NULL;
		}
	}
	else
	{
		z_stream zs;
		size_t comp_len = fsize - 2048;
		unsigned char *comp = (unsigned char *)malloc(comp_len);
		int rc;

		if (!comp || fseek(fp, 2048, SEEK_SET) != 0 || fread(comp, 1, comp_len, fp) != comp_len)
		{
			free(comp);
			free(d->map_bytes);
			free(d);
			fclose(fp);
			return NULL;
		}
		memset(&zs, 0, sizeof(zs));
		zs.next_in = comp;
		zs.avail_in = (uInt)comp_len;
		zs.next_out = d->map_bytes + 2048;
		zs.avail_out = (uInt)(d->map_size - 2048);
		rc = inflateInit(&zs);
		if (rc == Z_OK)
		{
			rc = inflate(&zs, Z_FINISH);
			inflateEnd(&zs);
		}
		free(comp);
		if ((rc != Z_STREAM_END && rc != Z_OK) || zs.total_out < (tag_off + 0x28u - 2048u))
		{
			free(d->map_bytes);
			free(d);
			fclose(fp);
			return NULL;
		}
	}
	fclose(fp);

	if (d->tag_data_offset + 0x20u <= d->map_size)
	{
		d->tags_va = read_u32_le(d->map_bytes + d->tag_data_offset + 0x00);
		d->tag_count = read_u32_le(d->map_bytes + d->tag_data_offset + 0x0C);
		if (d->format_version == _openforge_fmt_xbox_v5 && d->tags_va >= 0x24u &&
			(d->tags_va - 0x24u) != d->magic_base)
		{
			d->magic_base = d->tags_va - 0x24u;
		}
		else if (d->format_version != _openforge_fmt_xbox_v5 && d->tags_va >= 0x40000028u &&
			(d->tags_va - 0x28u) != d->magic_base)
		{
			d->magic_base = d->tags_va - 0x28u;
		}
		if (d->tag_count > 16384)
			d->tag_count = 0;
	}
	return d;
}

void tag_import_pack_close(struct tag_import_donor *donor)
{
	if (!donor)
		return;
	free(donor->map_bytes);
	free(donor);
}

unsigned char *tag_import_pack_tags(struct tag_import_donor *donor, unsigned long *size)
{
	unsigned char *copy;

	if (size)
		*size = 0;
	if (!donor || !donor->map_bytes || donor->tag_data_offset + donor->tag_data_size > donor->map_size)
		return NULL;
	copy = (unsigned char *)malloc(donor->tag_data_size);
	if (!copy)
		return NULL;
	memcpy(copy, donor->map_bytes + donor->tag_data_offset, donor->tag_data_size);
	if (size)
		*size = (unsigned long)donor->tag_data_size;
	return copy;
}

long tag_import_pack_read(struct tag_import_donor *donor, long offset, long size, void *buffer)
{
	if (!donor || !donor->map_bytes || !buffer || offset < 0 || size <= 0)
		return 0;
	if ((size_t)offset + (size_t)size > donor->map_size)
		return 0;
	memcpy(buffer, donor->map_bytes + (size_t)offset, (size_t)size);
	return size;
}

long tag_import_tag_count(struct tag_import_donor *donor)
{
	return donor ? (long)donor->tag_count : 0;
}

static unsigned char const *donor_tag_entry(struct tag_import_donor *donor, long absolute)
{
	size_t table_off;

	if (!donor || !donor->map_bytes || absolute < 0 || (uint32_t)absolute >= donor->tag_count)
		return NULL;
	if (donor->tags_va < donor->magic_base)
		return NULL;
	table_off = (size_t)donor->tag_data_offset + (size_t)(donor->tags_va - donor->magic_base) + (size_t)absolute * 32u;
	if (table_off + 32u > donor->map_size)
		return NULL;
	return donor->map_bytes + table_off;
}

long tag_import_tag_group(struct tag_import_donor *donor, long absolute)
{
	unsigned char const *e = donor_tag_entry(donor, absolute);
	if (!e)
		return -1;
	return (long)read_u32_le(e + 0x00);
}

char const *tag_import_tag_name(struct tag_import_donor *donor, long absolute)
{
	unsigned char const *e = donor_tag_entry(donor, absolute);
	uint32_t name_va;
	size_t off;

	if (!e)
		return NULL;
	name_va = read_u32_le(e + 0x10);
	if (name_va < donor->magic_base)
		return NULL;
	off = (size_t)donor->tag_data_offset + (size_t)(name_va - donor->magic_base);
	if (off >= donor->map_size || !memchr(donor->map_bytes + off, 0, donor->map_size - off))
		return NULL;
	return (char const *)(donor->map_bytes + off);
}

void *tag_import_tag_data(struct tag_import_donor *donor, long absolute, unsigned long bytes)
{
	unsigned char const *e = donor_tag_entry(donor, absolute);
	uint32_t data_va;
	size_t off;

	if (!e)
		return NULL;
	data_va = read_u32_le(e + 0x14);
	if (data_va < donor->magic_base)
		return NULL;
	off = (size_t)donor->tag_data_offset + (size_t)(data_va - donor->magic_base);
	if (off + (size_t)bytes > donor->map_size)
		return NULL;
	return donor->map_bytes + off;
}

int openforge_stock_index_run_self_test(char *err, size_t err_cap)
{
	int mc1, ec1, mc2, ec2, im_cnt;
	int warthog_idx, i;
	struct tag_import_donor *d;
	long ti, tcnt;
	int seen_le_group = 0;

	if (err && err_cap > 0) err[0] = '\0';

	/* 1. Default scan MUST index ONLY Stock Xbox d:\maps */
	openforge_stock_index_scan(1);
	mc1 = openforge_stock_index_map_count();
	ec1 = openforge_stock_index_count();
	if (mc1 <= 0 || ec1 < 100)
	{
		snprintf(err, err_cap, "Xbox-only default scan returned too few items (maps=%d, entries=%d)", mc1, ec1);
		return 0;
	}
	for (i = 0; i < mc1; i++)
	{
		struct openforge_stock_map_info const *mi = openforge_stock_index_map_get(i);
		if (mi && mi->format_version != _openforge_fmt_xbox_v5)
		{
			/* Ignore any persisted manual entries */
			int has_manual = 0, ei;
			for (ei = 0; ei < ec1; ei++)
			{
				struct openforge_stock_entry const *e = openforge_stock_index_get(ei);
				if (e && (e->flags & OFSI_ENTRY_FLAG_MANUAL) && _stricmp(e->source_file, mi->file_path) == 0)
				{
					has_manual = 1;
					break;
				}
			}
			if (!has_manual)
			{
				snprintf(err, err_cap, "non-Xbox map auto-scanned in default mode: %s (ver=%u)",
					mi->map_name, mi->format_version);
				return 0;
			}
		}
	}

	/* 2. Verify compressed v5 cache hit round-trip + stock hash table restoration */
	s_scanned = 0;
	openforge_stock_index_scan(0);
	mc2 = openforge_stock_index_map_count();
	ec2 = openforge_stock_index_count();
	if (mc1 != mc2 || ec1 != ec2)
	{
		snprintf(err, err_cap, "compressed binary cache mismatch (%d/%d vs %d/%d)", mc1, ec1, mc2, ec2);
		return 0;
	}
	if (!openforge_stock_index_has_stock_xbox('vehi', "vehicles\\warthog\\mp_warthog") &&
		!openforge_stock_index_has_stock_xbox('vehi', "vehicles\\warthog\\warthog"))
	{
		snprintf(err, err_cap, "stock Xbox hash lookup failed after compressed cache load");
		return 0;
	}

	/* 3. Fast header-peek Installed Maps catalog & single-map on-demand inspector */
	im_cnt = openforge_installed_maps_refresh();
	if (im_cnt < mc1)
	{
		snprintf(err, err_cap, "installed maps refresh found fewer maps (%d) than indexed (%d)", im_cnt, mc1);
		return 0;
	}
	if (!openforge_map_inspect_open(openforge_installed_maps_get(0)->file_path, openforge_installed_maps_get(0)->leaf_name) ||
		openforge_map_inspect_count() <= 0)
	{
		snprintf(err, err_cap, "single-map inspector failed on %s", openforge_installed_maps_get(0)->leaf_name);
		return 0;
	}
	openforge_map_inspect_close();

	/* 4. Verify MP-first ordering + LE group FourCC reading on stock maps */
	warthog_idx = openforge_stock_index_find('vehi', "vehicles\\warthog\\mp_warthog");
	if (warthog_idx < 0)
		warthog_idx = openforge_stock_index_find('vehi', "vehicles\\warthog\\warthog");
	if (warthog_idx < 0)
	{
		snprintf(err, err_cap, "warthog not found across %d entries", ec1);
		return 0;
	}
	{
		struct openforge_stock_entry const *we = openforge_stock_index_get(warthog_idx);
		int saw_sp_before_mp = 0, seen_sp_map = 0, mi_idx;
		for (mi_idx = 0; mi_idx < mc1; mi_idx++)
		{
			struct openforge_stock_map_info const *mi = openforge_stock_index_map_get(mi_idx);
			FILE *mfp;
			unsigned char hdr[0x64];
			if (!mi || mi->format_version != _openforge_fmt_xbox_v5)
				continue;
			mfp = fopen(mi->file_path, "rb");
			if (mfp)
			{
				if (fread(hdr, 1, sizeof(hdr), mfp) == sizeof(hdr) &&
					read_u32_le(hdr + 0) == 0x68656164u)
				{
					uint16_t st = read_u16_le(hdr + 0x60);
					if (st == 0) seen_sp_map = 1;
					else if (st == 1 && seen_sp_map) saw_sp_before_mp = 1;
				}
				fclose(mfp);
			}
		}
		if (saw_sp_before_mp)
		{
			snprintf(err, err_cap, "SP Xbox map appeared before MP Xbox map in stock index");
			return 0;
		}
		if (we && we->source_file[0])
		{
			FILE *wfp = fopen(we->source_file, "rb");
			unsigned char hdr[0x64];
			if (wfp)
			{
				if (fread(hdr, 1, sizeof(hdr), wfp) == sizeof(hdr) &&
					read_u32_le(hdr + 0) == 0x68656164u &&
					read_u16_le(hdr + 0x60) == 0)
				{
					fclose(wfp);
					snprintf(err, err_cap, "stock warthog resolved from SP map (%s) instead of MP map",
						we->source_map);
					return 0;
				}
				fclose(wfp);
			}
		}
	}
	d = tag_import_pack_open(NULL, openforge_stock_index_get(warthog_idx)->source_map);
	if (!d)
	{
		snprintf(err, err_cap, "tag_import_pack_open failed for %s", openforge_stock_index_get(warthog_idx)->source_map);
		return 0;
	}
	tcnt = tag_import_tag_count(d);
	for (ti = 0; ti < tcnt; ti++)
	{
		long g = tag_import_tag_group(d, ti);
		if (g == 'scen' || g == 'vehi' || g == 'weap' || g == 'bipd')
		{
			seen_le_group = 1;
			break;
		}
	}
	tag_import_pack_close(d);
	if (!seen_le_group)
	{
		snprintf(err, err_cap, "LE group FourCC check failed (%ld tags inspected)", tcnt);
		return 0;
	}

	snprintf(err, err_cap, "%d Xbox maps indexed (%d tags compressed), %d installed maps peeked (cache + inspector OK)",
		mc1, ec1, im_cnt);
	return 1;
}
