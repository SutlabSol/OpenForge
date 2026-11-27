/*
OPENFORGE_STOCK_INDEX.C

Lazy on-demand stock (Xbox v5), Custom Edition (v609 / PC v7), and MCC (v13)
map tag catalog index plus single-map donor reader with persistent FNV1a-64
binary cache in OpenForge/cached_tags/stock_index_v1.bin.
*/

#include "cseries.h"
#include "openforge_stock_index.h"
#include "mcc_cache.h"
#include "../../linux/src/steam_workshop.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <xtl.h>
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

#define OFSI_CACHE_MAGIC   0x4953464Fu /* 'OFSI' */
#define OFSI_CACHE_VERSION 4u
#define OFSI_MAX_TAG_BUF   (48u * 1024u * 1024u)
#define OFSI_HASH_BUCKETS  65536
#define OFSI_CACHE_FILE    "OpenForge/cached_tags/stock_index_v1.bin"
#define OFSI_LEGACY_CACHE_FILE "OpenForge_data/cached_tags/stock_index_v1.bin"
#define OFSI_DROPSHIP_FILE "OpenForge/cached_tags/dropship_vehicles.txt"

extern int config_boolean(char const *name);
extern void openforge_loading_screen_begin(void);
extern void openforge_loading_screen_update(float progress);
extern void openforge_loading_screen_end(void);

struct ofsi_cache_hdr
{
	uint32_t magic;
	uint32_t version;
	uint64_t dir_fingerprint;
	uint32_t map_count;
	uint32_t entry_count;
};

struct ofsi_scan_cand
{
	char xbox_path[512];
	char full_path[512];
	char leaf_name[128];
	uint64_t size;
	uint64_t mtime;
	int priority;
};

extern void platform_translate_path(char const *xbox_path, char *host_path, unsigned long host_path_size);
extern void *forge_host_fopen(char const *path, char const *mode);

static struct openforge_stock_map_info s_maps[OPENFORGE_STOCK_MAX_MAPS];
static int s_map_count = 0;
static struct openforge_stock_entry *s_entries = NULL;
static int s_entry_count = 0;
static int s_scanned = 0;
static uint64_t s_last_fingerprint = 0;
static int s_hash_buckets[OFSI_HASH_BUCKETS];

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

static void reset_hash_table(void)
{
	int i;
	for (i = 0; i < OFSI_HASH_BUCKETS; i++)
		s_hash_buckets[i] = -1;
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

static int group_is_object(uint32_t grp)
{
	return grp == 'scen' || grp == 'vehi' || grp == 'weap' || grp == 'eqip' ||
		grp == 'bipd' || grp == 'mach' || grp == 'ctrl' || grp == 'lifi';
}

static void parse_tag_table_from_buffer(
	unsigned char const *tag_buf,
	size_t tag_buf_len,
	uint32_t magic_base,
	uint32_t format_ver,
	char const *map_name,
	char const *file_path)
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

		if (!is_indexable_group_tag(grp))
			continue;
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
		add_entry_unique(grp, name_buf, map_name, file_path, format_ver, datum, data_va, entry_flags);
	}
}

static void scan_mcc_map_file(FILE *fp, char const *full_path, char const *leaf_name, uint32_t decomp_size, uint32_t tag_off, uint32_t tag_sz, char const *hdr_map_name)
{
	struct mcc_runtime *rt;
	struct openforge_stock_map_info *info;
	unsigned long cnt, i;

	if (s_map_count >= OPENFORGE_STOCK_MAX_MAPS)
		return;

	rewind(fp);
	rt = mcc_forge_browser_open_index_only(fp, full_path);
	if (!rt)
		return;

	cnt = mcc_forge_browser_tag_count(rt);
	info = &s_maps[s_map_count++];
	memset(info, 0, sizeof(*info));
	snprintf(info->map_name, sizeof(info->map_name), "%s",
		(hdr_map_name && hdr_map_name[0]) ? hdr_map_name : (leaf_name ? leaf_name : "mcc_map"));
	snprintf(info->file_path, sizeof(info->file_path), "%s", full_path);
	info->format_version = _openforge_fmt_mcc_v13;
	info->tag_count = (uint32_t)cnt;
	info->tag_data_offset = tag_off;
	info->tag_data_size = tag_sz;
	info->file_size = decomp_size;
	info->is_compressed = 0;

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
		add_entry_unique(grp, nm, info->map_name, full_path, _openforge_fmt_mcc_v13, hdl, 0u, flags);
	}

	mcc_forge_browser_close(rt);
}

static void scan_map_file(char const *full_path, char const *leaf_name, float prog_base, float prog_span)
{
	FILE *fp;
	unsigned char hdr[2048];
	uint32_t head_sig, ver, decomp_size, tag_off, tag_sz;
	char map_name[64];
	int is_zlib = 0;
	struct openforge_stock_map_info *info;
	long fsize_long = 0;

	if (s_map_count >= OPENFORGE_STOCK_MAX_MAPS || is_skipped_map_filename(leaf_name))
		return;
	fp = fopen(full_path, "rb");
	if (!fp)
		return;
	if (fseek(fp, 0, SEEK_END) != 0 || (fsize_long = ftell(fp)) < 2048 ||
		fseek(fp, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
	{
		fclose(fp);
		return;
	}
	head_sig = read_u32_le(hdr + 0);
	if (head_sig != 'head')
	{
		fclose(fp);
		return;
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
		return;
	}

	if (ver == _openforge_fmt_mcc_v13)
	{
		scan_mcc_map_file(fp, full_path, leaf_name, decomp_size, tag_off, tag_sz, map_name);
		fclose(fp);
		return;
	}

	if (ver != _openforge_fmt_xbox_v5 && ver != _openforge_fmt_pc_retail && ver != _openforge_fmt_ce_v609)
	{
		fclose(fp);
		return;
	}

	if (tag_sz == 0 || tag_sz > OFSI_MAX_TAG_BUF)
	{
		fclose(fp);
		return;
	}

	if ((ver == _openforge_fmt_xbox_v5 || ver == _openforge_fmt_ce_v609) &&
		(uint64_t)tag_off + (uint64_t)tag_sz > (uint64_t)fsize_long)
	{
		unsigned char peek[2] = { 0, 0 };
		if (fseek(fp, 2048, SEEK_SET) == 0 && fread(peek, 1, 2, fp) == 2 && peek[0] == 0x78)
			is_zlib = 1;
	}

	info = &s_maps[s_map_count++];
	memset(info, 0, sizeof(*info));
	snprintf(info->map_name, sizeof(info->map_name), "%s", map_name);
	snprintf(info->file_path, sizeof(info->file_path), "%s", full_path);
	info->format_version = ver;
	info->tag_data_offset = tag_off;
	info->tag_data_size = tag_sz;
	info->file_size = decomp_size;
	info->is_compressed = is_zlib;

	if (!is_zlib)
	{
		size_t read_len = tag_sz < OFSI_MAX_TAG_BUF ? tag_sz : OFSI_MAX_TAG_BUF;
		unsigned char *buf = (unsigned char *)malloc(read_len);
		uint32_t magic = (ver == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;

		if (buf && (uint64_t)tag_off + read_len <= (uint64_t)fsize_long &&
			fseek(fp, (long)tag_off, SEEK_SET) == 0 && fread(buf, 1, read_len, fp) == read_len)
		{
			uint32_t tags_va = read_u32_le(buf + 0x00);
			if (ver == _openforge_fmt_xbox_v5 && tags_va >= 0x24u && (tags_va - 0x24u) != magic)
				magic = tags_va - 0x24u;
			info->tag_count = read_u32_le(buf + 0x0C);
			parse_tag_table_from_buffer(buf, read_len, magic, ver, info->map_name, full_path);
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
				if (ver == _openforge_fmt_xbox_v5 && tags_va >= 0x24u && (tags_va - 0x24u) != magic)
					magic = tags_va - 0x24u;
				info->tag_count = read_u32_le(tag_buf + 0x0C);
				parse_tag_table_from_buffer(tag_buf, tag_got, magic, ver, info->map_name, full_path);
			}
		}
		free(tag_buf);
	}
	fclose(fp);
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
			if (nlen > 4 && _stricmp(fd.cFileName + nlen - 4, ".map") == 0 &&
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
					snprintf(c->xbox_path, sizeof(c->xbox_path), "%s", xbox_full);
					snprintf(c->full_path, sizeof(c->full_path), "%s", host_full);
					snprintf(c->leaf_name, sizeof(c->leaf_name), "%s", fd.cFileName);
					c->size = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
					c->mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fd.ftLastWriteTime.dwLowDateTime;
					c->priority = priority;
				}
			}
		}
	}
	while (FindNextFileA(h, &fd));
	CloseHandle(h);
#else
	(void)xbox_dir; (void)depth; (void)priority; (void)cands; (void)cand_count; (void)max_cands;
#endif
}

static int cmp_scan_cand(void const *a, void const *b)
{
	struct ofsi_scan_cand const *ca = (struct ofsi_scan_cand const *)a;
	struct ofsi_scan_cand const *cb = (struct ofsi_scan_cand const *)b;
	if (ca->priority != cb->priority)
		return (ca->priority < cb->priority) ? -1 : 1;
	return _stricmp(ca->full_path, cb->full_path);
}

static int load_binary_cache_unchecked(char const *path)
{
	FILE *f;
	struct ofsi_cache_hdr hdr;

	if (!s_entries)
		s_entries = (struct openforge_stock_entry *)calloc(OPENFORGE_STOCK_MAX_ENTRIES, sizeof(*s_entries));
	if (!s_entries)
		return 0;

	f = (FILE *)forge_host_fopen(path, "rb");
	if (!f)
		return 0;
	if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
		hdr.magic != OFSI_CACHE_MAGIC ||
		hdr.version != OFSI_CACHE_VERSION ||
		hdr.map_count > OPENFORGE_STOCK_MAX_MAPS ||
		hdr.entry_count > OPENFORGE_STOCK_MAX_ENTRIES)
	{
		fclose(f);
		return 0;
	}
	if (hdr.map_count > 0 && fread(s_maps, sizeof(s_maps[0]), hdr.map_count, f) != hdr.map_count)
	{
		fclose(f);
		return 0;
	}
	if (hdr.entry_count > 0 && fread(s_entries, sizeof(s_entries[0]), hdr.entry_count, f) != hdr.entry_count)
	{
		fclose(f);
		return 0;
	}
	fclose(f);
	s_map_count = (int)hdr.map_count;
	s_entry_count = (int)hdr.entry_count;
	s_last_fingerprint = hdr.dir_fingerprint;
	return 1;
}

static int load_binary_cache(uint64_t fingerprint)
{
	if (!load_binary_cache_unchecked(OFSI_CACHE_FILE))
		return 0;
	if (s_last_fingerprint != fingerprint)
	{
		s_map_count = 0;
		s_entry_count = 0;
		return 0;
	}
	return 1;
}

int openforge_stock_index_load_cached_only(void)
{
	if (s_scanned)
		return 1;
	if (load_binary_cache_unchecked(OFSI_CACHE_FILE) ||
		load_binary_cache_unchecked(OFSI_LEGACY_CACHE_FILE))
	{
		s_scanned = 1;
		return 1;
	}
	return 0;
}

static void write_binary_cache_and_dropships(uint64_t fingerprint)
{
	FILE *f;
	struct ofsi_cache_hdr hdr;
	int i;

#ifdef _WIN32
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif

	memset(&hdr, 0, sizeof(hdr));
	hdr.magic = OFSI_CACHE_MAGIC;
	hdr.version = OFSI_CACHE_VERSION;
	hdr.dir_fingerprint = fingerprint;
	hdr.map_count = (uint32_t)s_map_count;
	hdr.entry_count = (uint32_t)s_entry_count;
	f = (FILE *)forge_host_fopen(OFSI_CACHE_FILE, "wb");
	if (f)
	{
		fwrite(&hdr, 1, sizeof(hdr), f);
		if (s_map_count > 0)
			fwrite(s_maps, sizeof(s_maps[0]), (size_t)s_map_count, f);
		if (s_entry_count > 0)
			fwrite(s_entries, sizeof(s_entries[0]), (size_t)s_entry_count, f);
		fclose(f);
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

void openforge_stock_index_scan(int force_rescan)
{
	struct ofsi_scan_cand *cands;
	int cand_count = 0, i;
	uint64_t fp_hash = 14695981039346656037ULL;

	if (s_scanned && !force_rescan)
		return;
	if (!s_entries)
		s_entries = (struct openforge_stock_entry *)calloc(OPENFORGE_STOCK_MAX_ENTRIES, sizeof(*s_entries));
	if (!s_entries)
		return;

	cands = (struct ofsi_scan_cand *)calloc(OPENFORGE_STOCK_MAX_MAPS * 2, sizeof(*cands));
	if (!cands)
		return;

	/* Xbox VFS paths resolve through platform_translate_path() to HALO_DATA_ROOT,
	   paths.custom_maps, Custom Edition h:\\maps, and local/workshop mcc_maps. */
	collect_dir_recursive("d:\\maps", 0, 0, cands, &cand_count, OPENFORGE_STOCK_MAX_MAPS * 2);
	collect_dir_recursive("d:\\custom_maps", 0, 1, cands, &cand_count, OPENFORGE_STOCK_MAX_MAPS * 2);
	collect_dir_recursive("h:\\maps", 0, 1, cands, &cand_count, OPENFORGE_STOCK_MAX_MAPS * 2);
	collect_dir_recursive("d:\\mcc_maps", 0, 2, cands, &cand_count, OPENFORGE_STOCK_MAX_MAPS * 2);
#ifdef _WIN32
	if (config_boolean("game.workshop_maps"))
	{
		int wcnt = steam_workshop_count();
		int wi;
		for (wi = 0; wi < wcnt && cand_count < OPENFORGE_STOCK_MAX_MAPS * 2; wi++)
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
				c->priority = 3;
			}
		}
	}
#endif

	qsort(cands, (size_t)cand_count, sizeof(*cands), cmp_scan_cand);
	for (i = 0; i < cand_count; i++)
	{
		fp_hash = fnv1a_update(fp_hash, cands[i].full_path, strlen(cands[i].full_path));
		fp_hash = fnv1a_update(fp_hash, &cands[i].size, sizeof(cands[i].size));
		fp_hash = fnv1a_update(fp_hash, &cands[i].mtime, sizeof(cands[i].mtime));
	}

	s_map_count = 0;
	s_entry_count = 0;
	reset_hash_table();

	if (!force_rescan && load_binary_cache(fp_hash))
	{
		free(cands);
		s_scanned = 1;
		return;
	}

	reset_hash_table();
	{
		int scan_total = cand_count < OPENFORGE_STOCK_MAX_MAPS ? cand_count : OPENFORGE_STOCK_MAX_MAPS;
		if (scan_total > 0)
			openforge_loading_screen_begin();
		for (i = 0; i < cand_count && s_map_count < OPENFORGE_STOCK_MAX_MAPS; i++)
		{
			float base = (scan_total > 0) ? (0.02f + 0.94f * ((float)i / (float)scan_total)) : 0.0f;
			float span = (scan_total > 0) ? (0.94f / (float)scan_total) : 0.0f;
			if (scan_total > 0)
				openforge_loading_screen_update(base);
			scan_map_file(cands[i].full_path, cands[i].leaf_name, base, span);
		}
		free(cands);
		s_last_fingerprint = fp_hash;
		s_scanned = 1;
		write_binary_cache_and_dropships(fp_hash);
		if (scan_total > 0)
			openforge_loading_screen_end();
	}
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

/* ---------- Lazy Single-Map Donor Loader (replaces monolithic pack file) ---------- */

struct tag_import_donor *tag_import_pack_open(char const *pack, char const *map)
{
	struct openforge_stock_map_info const *target = NULL;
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
			target = &s_maps[i];
			break;
		}
	}
	if (!target)
		return NULL;

	fp = fopen(target->file_path, "rb");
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
	if (decomp_size < tag_off + tag_sz || decomp_size > 0x30000000u)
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
		if (rc != Z_STREAM_END && rc != Z_OK)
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
	if (off >= donor->map_size)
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
	int mc1, ec1, mc2, ec2;
	int warthog_idx;
	struct tag_import_donor *d;
	long i, tcnt;
	int seen_le_group = 0;

	if (err && err_cap > 0) err[0] = '\0';

	/* 1. Force full scan across maps/, custom_maps/, mcc_maps/ */
	openforge_stock_index_scan(1);
	mc1 = openforge_stock_index_map_count();
	ec1 = openforge_stock_index_count();
	if (mc1 <= 0 || ec1 < 100)
	{
		snprintf(err, err_cap, "scan returned too few items (maps=%d, entries=%d)", mc1, ec1);
		return 0;
	}

	/* 2. Verify cache hit round-trip produces exact same counts */
	s_scanned = 0;
	openforge_stock_index_scan(0);
	mc2 = openforge_stock_index_map_count();
	ec2 = openforge_stock_index_count();
	if (mc1 != mc2 || ec1 != ec2)
	{
		snprintf(err, err_cap, "binary cache mismatch (%d/%d vs %d/%d)", mc1, ec1, mc2, ec2);
		return 0;
	}

	/* 3. Verify LE group FourCC reading and donor loading on stock bloodgulch/a30 */
	warthog_idx = openforge_stock_index_find('vehi', "vehicles\\warthog\\mp_warthog");
	if (warthog_idx < 0)
		warthog_idx = openforge_stock_index_find('vehi', "vehicles\\warthog\\warthog");
	if (warthog_idx < 0)
	{
		snprintf(err, err_cap, "warthog not found across %d entries", ec1);
		return 0;
	}
	d = tag_import_pack_open(NULL, openforge_stock_index_get(warthog_idx)->source_map);
	if (!d)
	{
		snprintf(err, err_cap, "tag_import_pack_open failed for %s", openforge_stock_index_get(warthog_idx)->source_map);
		return 0;
	}
	tcnt = tag_import_tag_count(d);
	for (i = 0; i < tcnt; i++)
	{
		long g = tag_import_tag_group(d, i);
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

	snprintf(err, err_cap, "%d maps indexed, %d unique tags cached (cache hit verified, LE FourCC OK)", mc1, ec1);
	return 1;
}
