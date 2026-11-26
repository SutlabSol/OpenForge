/*
OPENFORGE_STOCK_INDEX.C

Lazy on-demand stock/custom/MCC map header and tag-index scanner plus
on-demand single-map donor reader (replacing external monolithic tag packs).
*/

#include "cseries.h"
#include "openforge_stock_index.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static struct openforge_stock_map_info s_maps[OPENFORGE_STOCK_MAX_MAPS];
static int s_map_count = 0;
static struct openforge_stock_entry *s_entries = NULL;
static int s_entry_count = 0;
static int s_scanned = 0;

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
		return 1;
	default:
		return 0;
	}
}

static void add_entry_unique(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char const *source_file,
	uint32_t source_format,
	uint32_t datum_index,
	uint32_t tag_offset)
{
	int i;
	struct openforge_stock_entry *e;

	if (!tag_path || !tag_path[0] || !s_entries || s_entry_count >= OPENFORGE_STOCK_MAX_ENTRIES)
		return;
	for (i = 0; i < s_entry_count; i++)
	{
		if (s_entries[i].group_tag == group_tag &&
			_stricmp(s_entries[i].tag_path, tag_path) == 0)
		{
			return;
		}
	}
	e = &s_entries[s_entry_count++];
	memset(e, 0, sizeof(*e));
	e->group_tag = group_tag;
	snprintf(e->tag_path, sizeof(e->tag_path), "%s", tag_path);
	snprintf(e->source_map, sizeof(e->source_map), "%s", source_map ? source_map : "");
	snprintf(e->source_file, sizeof(e->source_file), "%s", source_file ? source_file : "");
	e->source_format = source_format;
	e->datum_index = datum_index;
	e->tag_offset = tag_offset;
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
		uint32_t grp = (uint32_t)entry[0] << 24 | (uint32_t)entry[1] << 16 |
			(uint32_t)entry[2] << 8 | (uint32_t)entry[3];
		uint32_t datum = read_u32_le(entry + 0x0C);
		uint32_t name_va = read_u32_le(entry + 0x10);
		uint32_t data_va = read_u32_le(entry + 0x14);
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
		add_entry_unique(grp, name_buf, map_name, file_path, format_ver, datum, data_va);
	}
}

static void scan_map_file(char const *full_path, char const *leaf_name)
{
	FILE *fp;
	unsigned char hdr[2048];
	uint32_t head_sig, ver, decomp_size, tag_off, tag_sz;
	char map_name[64];
	int is_zlib = 0;
	struct openforge_stock_map_info *info;

	(void)leaf_name;
	if (s_map_count >= OPENFORGE_STOCK_MAX_MAPS)
		return;
	fp = fopen(full_path, "rb");
	if (!fp)
		return;
	if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
	{
		fclose(fp);
		return;
	}
	head_sig = (uint32_t)hdr[0] << 24 | (uint32_t)hdr[1] << 16 | (uint32_t)hdr[2] << 8 | (uint32_t)hdr[3];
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
		_stricmp(map_name, "sounds") == 0 || _stricmp(map_name, "loc") == 0)
	{
		fclose(fp);
		return;
	}
	if (tag_sz == 0 || tag_sz > (64u * 1024u * 1024u))
	{
		fclose(fp);
		return;
	}

	if (ver == 5 && tag_off >= 2048)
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
		size_t read_len = tag_sz < (2u * 1024u * 1024u) ? tag_sz : (2u * 1024u * 1024u);
		unsigned char *buf = (unsigned char *)malloc(read_len);
		uint32_t magic = (ver == 5) ? 0x803A6000u : 0x40440000u;

		if (buf && fseek(fp, (long)tag_off, SEEK_SET) == 0 && fread(buf, 1, read_len, fp) == read_len)
		{
			info->tag_count = read_u32_le(buf + 0x0C);
			parse_tag_table_from_buffer(buf, read_len, magic, ver, info->map_name, full_path);
		}
		free(buf);
	}
	else
	{
		z_stream zs;
		unsigned char inbuf[32768];
		size_t target_end = (size_t)tag_off + (tag_sz < (1536u * 1024u) ? tag_sz : (1536u * 1024u));
		unsigned char *outbuf = (unsigned char *)malloc(target_end);
		size_t total_out = 0;

		if (outbuf && fseek(fp, 2048, SEEK_SET) == 0)
		{
			memset(&zs, 0, sizeof(zs));
			if (inflateInit(&zs) == Z_OK)
			{
				memcpy(outbuf, hdr, 2048);
				total_out = 2048;
				while (total_out < target_end)
				{
					size_t got = fread(inbuf, 1, sizeof(inbuf), fp);
					int rc;
					if (got == 0)
						break;
					zs.next_in = inbuf;
					zs.avail_in = (uInt)got;
					while (zs.avail_in > 0 && total_out < target_end)
					{
						zs.next_out = outbuf + total_out;
						zs.avail_out = (uInt)(target_end - total_out);
						rc = inflate(&zs, Z_NO_FLUSH);
						total_out = target_end - (size_t)zs.avail_out;
						if (rc != Z_OK)
							break;
					}
					if (zs.avail_in > 0)
						break;
				}
				inflateEnd(&zs);
			}
			if (total_out >= (size_t)tag_off + 64u)
			{
				info->tag_count = read_u32_le(outbuf + tag_off + 0x0C);
				parse_tag_table_from_buffer(outbuf + tag_off, total_out - (size_t)tag_off,
					0x803A6000u, ver, info->map_name, full_path);
			}
		}
		free(outbuf);
	}
	fclose(fp);
}

static void scan_directory(char const *dir_path)
{
#ifdef _WIN32
	char pattern[512];
	WIN32_FIND_DATAA fd;
	HANDLE h;

	if (!dir_path || !dir_path[0])
		return;
	snprintf(pattern, sizeof(pattern), "%s\\*.map", dir_path);
	h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			char full[512];
			snprintf(full, sizeof(full), "%s\\%s", dir_path, fd.cFileName);
			scan_map_file(full, fd.cFileName);
		}
	}
	while (FindNextFileA(h, &fd));
	CloseHandle(h);
#else
	(void)dir_path;
#endif
}

void openforge_stock_index_scan(int force_rescan)
{
	char const *data_root;
	char buf[512];

	if (s_scanned && !force_rescan)
		return;
	if (!s_entries)
		s_entries = (struct openforge_stock_entry *)calloc(OPENFORGE_STOCK_MAX_ENTRIES, sizeof(*s_entries));
	s_map_count = 0;
	s_entry_count = 0;

	data_root = getenv("HALO_DATA_ROOT");
	if (data_root && data_root[0])
	{
		snprintf(buf, sizeof(buf), "%s\\maps", data_root);
		scan_directory(buf);
		snprintf(buf, sizeof(buf), "%s\\custom_maps", data_root);
		scan_directory(buf);
		snprintf(buf, sizeof(buf), "%s\\mcc_maps", data_root);
		scan_directory(buf);
	}
	scan_directory("maps");
	scan_directory("custom_maps");
	scan_directory("mcc_maps");
	s_scanned = 1;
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

int openforge_stock_index_find(uint32_t group_tag, char const *tag_path)
{
	int i;

	if (!tag_path || !tag_path[0] || !s_entries)
		return -1;
	for (i = 0; i < s_entry_count; i++)
	{
		if ((group_tag == 0 || s_entries[i].group_tag == group_tag) &&
			_stricmp(s_entries[i].tag_path, tag_path) == 0)
		{
			return i;
		}
	}
	return -1;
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
		if (_stricmp(s_maps[i].map_name, map) == 0)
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
	if (ver == 5 && fsize >= 2050)
	{
		unsigned char peek[2] = { 0, 0 };
		if (fseek(fp, 2048, SEEK_SET) == 0 && fread(peek, 1, 2, fp) == 2 && peek[0] == 0x78)
			is_zlib = 1;
	}

	d = (struct tag_import_donor *)calloc(1, sizeof(*d));
	if (!d)
	{
		fclose(fp);
		return NULL;
	}
	d->format_version = ver;
	d->magic_base = (ver == 5) ? 0x803A6000u : 0x40440000u;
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
	return (long)(((uint32_t)e[0] << 24) | ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | (uint32_t)e[3]);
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
