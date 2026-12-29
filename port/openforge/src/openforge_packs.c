/*
 * OPENFORGE_PACKS.C
 *
 * Phase 6 / v1.1.1: Content-Addressed Zstd/Zlib Community Asset Pack (.ofpack) Store,
 * Shared Dedup Pool (OpenForge/cache/shared.ofti + shared.oftp),
 * Schema-Guided Sub-Tag Dependency Deduplication (Stock Xbox Stripping),
 * Palette/Baker Integration & Creator Export Wizard.
 */

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_variants.h"
#include "openforge_engine.h"
#include "openforge_ui_panels.h"
#include "openforge_stock_index.h"
#include "openforge_packs.h"
#include "openforge_faberlive.h"
#include "../../linux/game/mcc_cache.h"
#include "../../linux/src/sha256.h"
#include "../../linux/game/tag_schema.h"
#include "zlib_prefixed.h"
#include "of_io_guard.h"

#include <ctype.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#ifdef _WIN32
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
__declspec(dllimport) DWORD WINAPI GetModuleFileNameA(HANDLE hModule, LPSTR lpFilename, DWORD nSize);
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#endif

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef remove
#undef rename
#undef _mkdir
#undef malloc
#undef calloc
#undef realloc
#undef free

extern int openforge_zstd_decompress(void const *src, size_t src_size, void *dst, size_t dst_cap, size_t *out_size);
extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);
extern void forge_runtime_reload_catalogs(void);
extern void ui_widgets_inhibit_processing(boolean inhibit);
extern int openforge_hooks_poll_ui_wheel_and_rclick(int *out_wheel, int *out_rclick);

static int s_pk_prev_inited = 0;

struct ofti_disk_rec
{
	uint64_t fnv1a_64;
	uint32_t crc32;
	uint32_t raw_size;
	uint32_t comp_size;
	uint32_t codec;
	uint64_t offset_in_oftp;
	uint32_t ref_count;
};

static struct
{
	int initialized;
	int ui_active;
	int ui_tab;
	int ui_row[3];
	int ui_scroll[3];
	char status[160];

	struct openforge_pack_info packs[OF_PACK_MAX_PACKS];
	int pack_count;

	struct openforge_pack_entry *entries;
	int entry_count;

	struct openforge_catalog_pack catalog[OF_PACK_MAX_CATALOG];
	int catalog_count;

	struct ofti_disk_rec *cache_recs;
	int32_t *cache_hash;
	uint32_t cache_rec_count;
	uint64_t shared_pool_bytes;
	uint32_t manual_dedup_hits;
	uint64_t manual_bytes_saved;
} s_pk;

#define OF_PACK_HASH_BUCKETS 65536u
static FILE *s_batch_oftp = NULL;
static char s_batch_oftp_path[540] = "";

static uint32_t pk_cache_hash_slot(uint64_t fnv, uint32_t crc, uint32_t raw_sz)
{
	return (uint32_t)(fnv ^ (fnv >> 32) ^ ((uint64_t)crc * 2654435761ULL) ^ raw_sz) & (OF_PACK_HASH_BUCKETS - 1u);
}

static void pk_cache_hash_rebuild(void)
{
	uint32_t i;
	if (!s_pk.cache_hash)
		return;
	memset(s_pk.cache_hash, -1, OF_PACK_HASH_BUCKETS * sizeof(int32_t));
	for (i = 0; i < s_pk.cache_rec_count; i++)
	{
		uint32_t slot = pk_cache_hash_slot(s_pk.cache_recs[i].fnv1a_64, s_pk.cache_recs[i].crc32, s_pk.cache_recs[i].raw_size);
		while (s_pk.cache_hash[slot] >= 0)
			slot = (slot + 1u) & (OF_PACK_HASH_BUCKETS - 1u);
		s_pk.cache_hash[slot] = (int32_t)i;
	}
}

static int32_t pk_cache_hash_find(uint64_t fnv, uint32_t crc, uint32_t raw_sz)
{
	uint32_t slot;
	if (!s_pk.cache_hash || s_pk.cache_rec_count == 0)
		return -1;
	slot = pk_cache_hash_slot(fnv, crc, raw_sz);
	while (s_pk.cache_hash[slot] >= 0)
	{
		int32_t idx = s_pk.cache_hash[slot];
		struct ofti_disk_rec const *r = &s_pk.cache_recs[idx];
		if (r->raw_size == raw_sz && r->fnv1a_64 == fnv && r->crc32 == crc)
			return idx;
		slot = (slot + 1u) & (OF_PACK_HASH_BUCKETS - 1u);
	}
	return -1;
}

static void pk_cache_hash_insert(int32_t idx)
{
	uint32_t slot;
	if (!s_pk.cache_hash || idx < 0 || (uint32_t)idx >= s_pk.cache_rec_count)
		return;
	slot = pk_cache_hash_slot(s_pk.cache_recs[idx].fnv1a_64, s_pk.cache_recs[idx].crc32, s_pk.cache_recs[idx].raw_size);
	while (s_pk.cache_hash[slot] >= 0)
		slot = (slot + 1u) & (OF_PACK_HASH_BUCKETS - 1u);
	s_pk.cache_hash[slot] = idx;
}

static int pk_ensure_alloc(void)
{
	if (!s_pk.entries)
		s_pk.entries = (struct openforge_pack_entry *)calloc(OF_PACK_MAX_ENTRIES, sizeof(*s_pk.entries));
	if (!s_pk.cache_recs)
		s_pk.cache_recs = (struct ofti_disk_rec *)calloc(OF_PACK_MAX_CACHE_RECORDS, sizeof(*s_pk.cache_recs));
	if (!s_pk.cache_hash)
	{
		s_pk.cache_hash = (int32_t *)malloc(OF_PACK_HASH_BUCKETS * sizeof(int32_t));
		if (s_pk.cache_hash)
			memset(s_pk.cache_hash, -1, OF_PACK_HASH_BUCKETS * sizeof(int32_t));
	}
	return (s_pk.entries != NULL && s_pk.cache_recs != NULL && s_pk.cache_hash != NULL);
}

static void pk_reset_state_keep_allocs(void)
{
	s_pk.ui_active = 0;
	s_pk.ui_tab = 0;
	s_pk.ui_row[0] = s_pk.ui_row[1] = s_pk.ui_row[2] = 0;
	s_pk.ui_scroll[0] = s_pk.ui_scroll[1] = s_pk.ui_scroll[2] = 0;
	s_pk.status[0] = '\0';
	memset(s_pk.packs, 0, sizeof(s_pk.packs));
	s_pk.pack_count = 0;
	if (s_pk.entries)
		memset(s_pk.entries, 0, OF_PACK_MAX_ENTRIES * sizeof(*s_pk.entries));
	s_pk.entry_count = 0;
	memset(s_pk.catalog, 0, sizeof(s_pk.catalog));
	s_pk.catalog_count = 0;
	if (s_pk.cache_recs)
		memset(s_pk.cache_recs, 0, OF_PACK_MAX_CACHE_RECORDS * sizeof(*s_pk.cache_recs));
	if (s_pk.cache_hash)
		memset(s_pk.cache_hash, -1, OF_PACK_HASH_BUCKETS * sizeof(int32_t));
	s_pk.cache_rec_count = 0;
	s_pk.shared_pool_bytes = 0;
	s_pk.manual_dedup_hits = 0;
	s_pk.manual_bytes_saved = 0;
}

/* ---------- Little-endian & hashing utilities */

static uint16_t pk_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t pk_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static uint64_t pk_r64(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint64_t)pk_r32(b) | ((uint64_t)pk_r32(b + 4) << 32);
}

static float pk_rf32(void const *p)
{
	uint32_t u = pk_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void pk_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void pk_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void pk_w64(void *p, uint64_t v)
{
	pk_w32(p, (uint32_t)(v & 0xFFFFFFFFULL));
	pk_w32((uint8_t *)p + 4, (uint32_t)(v >> 32));
}

static void pk_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	pk_w32(p, u);
}

static uint64_t pk_fnv1a64(uint8_t const *data, size_t len)
{
	uint64_t h = 14695981039346656037ULL;
	size_t i;
	for (i = 0; i < len; i++)
	{
		h ^= (uint64_t)data[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static uint32_t pk_crc32(uint8_t const *data, size_t len)
{
	static uint32_t tbl[256];
	static int inited = 0;
	uint32_t c = 0xFFFFFFFFUL;
	size_t i;
	if (!inited)
	{
		uint32_t k;
		for (k = 0; k < 256u; k++)
		{
			uint32_t v = k;
			int b;
			for (b = 0; b < 8; b++)
				v = (v & 1u) ? (v >> 1) ^ 0xEDB88320UL : (v >> 1);
			tbl[k] = v;
		}
		inited = 1;
	}
	for (i = 0; i < len; i++)
		c = (c >> 8) ^ tbl[(c ^ data[i]) & 0xFFu];
	return c ^ 0xFFFFFFFFUL;
}

static int pk_read_file(char const *path, uint8_t **out_buf, uint32_t *out_sz)
{
	FILE *f;
	long sz;
	uint8_t *b;
	*out_buf = NULL;
	*out_sz = 0;
	if (!path || !path[0]) return 0;
	f = fopen(path, "rb");
	if (!f) return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 ||
		(unsigned long)sz > 256UL * 1024UL * 1024UL || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	b = (uint8_t *)malloc((size_t)sz + 1u);
	if (!b) { fclose(f); return 0; }
	if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
	b[sz] = '\0';
	fclose(f);
	*out_buf = b;
	*out_sz = (uint32_t)sz;
	return 1;
}

char const *openforge_shared_root(void)
{
	static char s_root[512] = "";
	char const *env_v;
	char exe[512];
	DWORD len;
	char *sl;
	char probe[540];

	if (s_root[0])
		return s_root;
	env_v = getenv("HALO_FORGE_SHARED_ROOT");
	if (env_v && env_v[0])
	{
		size_t slen;
		snprintf(s_root, sizeof(s_root), "%s", env_v);
		slen = strlen(s_root);
		while (slen > 1 && (s_root[slen - 1] == '/' || s_root[slen - 1] == '\\'))
		{
			if (slen == 3 && s_root[1] == ':')
				break;
			s_root[--slen] = '\0';
		}
		return s_root;
	}
#ifdef _WIN32
	len = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
	if (len > 0 && len < sizeof(exe))
	{
		sl = strrchr(exe, '\\');
		if (sl)
		{
			*sl = '\0';
			snprintf(probe, sizeof(probe), "%s\\..\\SharedForge", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s", probe);
				return s_root;
			}
			snprintf(probe, sizeof(probe), "%s\\..\\..\\FaberOnline.exe", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s\\..\\SharedForge", exe);
				CreateDirectoryA(s_root, NULL);
				return s_root;
			}
			snprintf(probe, sizeof(probe), "%s\\..\\..\\FaberSuite.exe", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s\\..\\SharedForge", exe);
				CreateDirectoryA(s_root, NULL);
				return s_root;
			}
			snprintf(probe, sizeof(probe), "%s\\..\\..\\GAME MAPS", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s\\..\\SharedForge", exe);
				CreateDirectoryA(s_root, NULL);
				return s_root;
			}
			snprintf(probe, sizeof(probe), "%s\\..\\..\\SharedForge", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s", probe);
				return s_root;
			}
			snprintf(probe, sizeof(probe), "%s\\SharedForge", exe);
			if (GetFileAttributesA(probe) != 0xFFFFFFFFUL)
			{
				snprintf(s_root, sizeof(s_root), "%s", probe);
				return s_root;
			}
		}
	}
#endif
	if (GetFileAttributesA("SharedForge") != 0xFFFFFFFFUL)
	{
		snprintf(s_root, sizeof(s_root), "SharedForge");
		return s_root;
	}
	snprintf(s_root, sizeof(s_root), "OpenForge");
	return s_root;
}

static void pk_ensure_dirs(char const *cache_dir_opt)
{
	char const *sr = openforge_shared_root();
	char sub[540];
	if (cache_dir_opt && cache_dir_opt[0])
	{
		CreateDirectoryA(cache_dir_opt, NULL);
		return;
	}
	CreateDirectoryA(sr, NULL);
	snprintf(sub, sizeof(sub), "%s\\packs", sr); CreateDirectoryA(sub, NULL);
	snprintf(sub, sizeof(sub), "%s\\cache", sr); CreateDirectoryA(sub, NULL);
	snprintf(sub, sizeof(sub), "%s\\xbox_cache", sr); CreateDirectoryA(sub, NULL);
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge\\templates", NULL);
	CreateDirectoryA("OpenForge\\exports", NULL);
}

static void pk_parse_manifest_kv(char const *txt, uint32_t len, struct openforge_pack_info *pk)
{
	uint32_t pos = 0;
	while (pos < len)
	{
		uint32_t end = pos;
		char line[256];
		char *eq;
		size_t cp;
		while (end < len && txt[end] != '\n' && txt[end] != '\r')
			end++;
		cp = (size_t)(end - pos);
		if (cp >= sizeof(line)) cp = sizeof(line) - 1;
		memcpy(line, txt + pos, cp);
		line[cp] = '\0';
		eq = strchr(line, '=');
		if (eq)
		{
			char const *k = line;
			char const *v = eq + 1;
			*eq = '\0';
			if (strcmp(k, "id") == 0) snprintf(pk->id, sizeof(pk->id), "%s", v);
			else if (strcmp(k, "name") == 0) snprintf(pk->name, sizeof(pk->name), "%s", v);
			else if (strcmp(k, "version") == 0) snprintf(pk->version, sizeof(pk->version), "%s", v);
			else if (strcmp(k, "author") == 0) snprintf(pk->author, sizeof(pk->author), "%s", v);
			else if (strcmp(k, "license") == 0) snprintf(pk->license, sizeof(pk->license), "%s", v);
			else if (strcmp(k, "category") == 0) snprintf(pk->category, sizeof(pk->category), "%s", v);
			else if (strcmp(k, "description") == 0) snprintf(pk->description, sizeof(pk->description), "%s", v);
		}
		pos = end;
		while (pos < len && (txt[pos] == '\n' || txt[pos] == '\r'))
			pos++;
	}
}

/* ---------- Shared Deduplicated Chunk Cache (shared.ofti + shared.oftp) */

static void pk_cache_paths(char const *cache_dir_opt, char *out_ofti, size_t sz1, char *out_oftp, size_t sz2)
{
	char def_dir[540];
	char const *dir;
	if (cache_dir_opt && cache_dir_opt[0])
	{
		dir = cache_dir_opt;
	}
	else
	{
		snprintf(def_dir, sizeof(def_dir), "%s\\cache", openforge_shared_root());
		dir = def_dir;
	}
	snprintf(out_ofti, sz1, "%s\\shared.ofti", dir);
	snprintf(out_oftp, sz2, "%s\\shared.oftp", dir);
}

static void pk_cache_load(char const *cache_dir_opt)
{
	char ofti_path[540], oftp_path[540];
	FILE *f;
	uint8_t hdr[16];
	uint32_t cnt, i;

	if (!pk_ensure_alloc())
		return;
	s_pk.cache_rec_count = 0;
	s_pk.shared_pool_bytes = 0;
	pk_cache_paths(cache_dir_opt, ofti_path, sizeof(ofti_path), oftp_path, sizeof(oftp_path));

	f = fopen(oftp_path, "rb");
	if (f)
	{
		if (fseek(f, 0, SEEK_END) == 0)
		{
			long ps = ftell(f);
			if (ps > 0) s_pk.shared_pool_bytes = (uint64_t)ps;
		}
		fclose(f);
	}

	f = fopen(ofti_path, "rb");
	if (!f)
		return;
	if (fread(hdr, 1, 16, f) != 16 || pk_r32(hdr + 0) != OF_OFTI_MAGIC || pk_r32(hdr + 4) != 1u)
	{
		fclose(f);
		return;
	}
	cnt = pk_r32(hdr + 8);
	if (cnt > OF_PACK_MAX_CACHE_RECORDS)
		cnt = OF_PACK_MAX_CACHE_RECORDS;
	for (i = 0; i < cnt; i++)
	{
		uint8_t rec_buf[36];
		if (fread(rec_buf, 1, sizeof(rec_buf), f) != sizeof(rec_buf))
			break;
		s_pk.cache_recs[i].fnv1a_64 = pk_r64(rec_buf + 0);
		s_pk.cache_recs[i].crc32 = pk_r32(rec_buf + 8);
		s_pk.cache_recs[i].raw_size = pk_r32(rec_buf + 12);
		s_pk.cache_recs[i].comp_size = pk_r32(rec_buf + 16);
		s_pk.cache_recs[i].codec = pk_r32(rec_buf + 20);
		s_pk.cache_recs[i].offset_in_oftp = pk_r64(rec_buf + 24);
		s_pk.cache_recs[i].ref_count = pk_r32(rec_buf + 32);
		s_pk.cache_rec_count++;
	}
	fclose(f);
	pk_cache_hash_rebuild();
}

static void pk_cache_batch_begin(char const *cache_dir_opt)
{
	char ofti_path[540], oftp_path[540];
	if (s_batch_oftp)
		return;
	pk_ensure_dirs(cache_dir_opt);
	pk_cache_paths(cache_dir_opt, ofti_path, sizeof(ofti_path), oftp_path, sizeof(oftp_path));
	s_batch_oftp = fopen(oftp_path, "r+b");
	if (!s_batch_oftp)
	{
		uint8_t phdr[8];
		s_batch_oftp = fopen(oftp_path, "w+b");
		if (s_batch_oftp)
		{
			pk_w32(phdr + 0, OF_OFTP_MAGIC);
			pk_w32(phdr + 4, 1u);
			fwrite(phdr, 1, sizeof(phdr), s_batch_oftp);
			s_pk.shared_pool_bytes = 8u;
		}
	}
	if (s_batch_oftp)
	{
		fseek(s_batch_oftp, 0, SEEK_END);
		s_pk.shared_pool_bytes = (uint64_t)ftell(s_batch_oftp);
		snprintf(s_batch_oftp_path, sizeof(s_batch_oftp_path), "%s", oftp_path);
	}
}

static void pk_cache_batch_end(void)
{
	if (s_batch_oftp)
	{
		fflush(s_batch_oftp);
		fclose(s_batch_oftp);
		s_batch_oftp = NULL;
		s_batch_oftp_path[0] = '\0';
	}
}

static int pk_cache_save(char const *cache_dir_opt)
{
	char ofti_path[540], oftp_path[540], tmp[560];
	FILE *f;
	uint8_t hdr[16];
	uint32_t i;

	if (!pk_ensure_alloc())
		return 0;
	pk_ensure_dirs(cache_dir_opt);
	pk_cache_paths(cache_dir_opt, ofti_path, sizeof(ofti_path), oftp_path, sizeof(oftp_path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", ofti_path);
	f = fopen(tmp, "wb");
	if (!f) return 0;

	memset(hdr, 0, sizeof(hdr));
	pk_w32(hdr + 0, OF_OFTI_MAGIC);
	pk_w32(hdr + 4, 1u);
	pk_w32(hdr + 8, s_pk.cache_rec_count);
	pk_w32(hdr + 12, 36u);
	if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
	{
		fclose(f);
		remove(tmp);
		return 0;
	}
	for (i = 0; i < s_pk.cache_rec_count; i++)
	{
		uint8_t rec_buf[36];
		pk_w64(rec_buf + 0, s_pk.cache_recs[i].fnv1a_64);
		pk_w32(rec_buf + 8, s_pk.cache_recs[i].crc32);
		pk_w32(rec_buf + 12, s_pk.cache_recs[i].raw_size);
		pk_w32(rec_buf + 16, s_pk.cache_recs[i].comp_size);
		pk_w32(rec_buf + 20, s_pk.cache_recs[i].codec);
		pk_w64(rec_buf + 24, s_pk.cache_recs[i].offset_in_oftp);
		pk_w32(rec_buf + 32, s_pk.cache_recs[i].ref_count);
		if (fwrite(rec_buf, 1, sizeof(rec_buf), f) != sizeof(rec_buf))
		{
			fclose(f);
			remove(tmp);
			return 0;
		}
	}
	if (fclose(f) != 0)
	{
		remove(tmp);
		return 0;
	}
	if (!MoveFileExA(tmp, ofti_path, MOVEFILE_REPLACE_EXISTING))
	{
		remove(ofti_path);
		if (rename(tmp, ofti_path) != 0)
		{
			remove(tmp);
			return 0;
		}
	}
	return 1;
}

static int pk_compress_zlib_level(
	uint8_t const *raw,
	uint32_t raw_sz,
	int level,
	uint8_t **out_comp,
	uint32_t *out_comp_sz,
	uint32_t *out_codec)
{
	z_stream z;
	uLongf bound;
	uint8_t *dst;
	int zrc;

	*out_comp = NULL;
	*out_comp_sz = 0;
	*out_codec = OF_PACK_CODEC_RAW;
	if (!raw || raw_sz == 0)
		return 1;

	bound = (uLongf)raw_sz + (uLongf)(raw_sz >> 12) + (uLongf)(raw_sz >> 14) + 128u;
	dst = (uint8_t *)malloc((size_t)bound);
	if (!dst)
		return 0;
	memset(&z, 0, sizeof(z));
	if (deflateInit(&z, level) != Z_OK)
	{
		free(dst);
		return 0;
	}
	z.next_in = (Bytef *)raw;
	z.avail_in = (uInt)raw_sz;
	z.next_out = (Bytef *)dst;
	z.avail_out = (uInt)bound;
	zrc = deflate(&z, Z_FINISH);
	deflateEnd(&z);
	if (zrc == Z_STREAM_END && (uint32_t)z.total_out < raw_sz)
	{
		*out_comp = dst;
		*out_comp_sz = (uint32_t)z.total_out;
		*out_codec = OF_PACK_CODEC_ZLIB;
		return 1;
	}
	/* Compression did not shrink payload: store raw bytes cleanly */
	if (raw_sz <= bound)
		memcpy(dst, raw, raw_sz);
	else
	{
		free(dst);
		dst = (uint8_t *)malloc(raw_sz);
		if (!dst) return 0;
		memcpy(dst, raw, raw_sz);
	}
	*out_comp = dst;
	*out_comp_sz = raw_sz;
	*out_codec = OF_PACK_CODEC_RAW;
	return 1;
}

static int pk_cache_ingest_chunk(
	char const *cache_dir_opt,
	uint64_t fnv,
	uint32_t crc,
	uint32_t raw_sz,
	uint32_t comp_sz,
	uint32_t codec,
	uint8_t const *comp_bytes,
	int *out_dedup_hit)
{
	char ofti_path[540], oftp_path[540];
	FILE *fp;
	uint64_t write_off;
	int32_t found_idx;
	int close_fp = 0;

	if (!pk_ensure_alloc())
		return 0;
	if (out_dedup_hit) *out_dedup_hit = 0;
	found_idx = pk_cache_hash_find(fnv, crc, raw_sz);
	if (found_idx >= 0)
	{
		s_pk.cache_recs[found_idx].ref_count++;
		if (out_dedup_hit) *out_dedup_hit = 1;
		return 1;
	}

	if (s_pk.cache_rec_count >= OF_PACK_MAX_CACHE_RECORDS)
		return 0;

	if (s_batch_oftp)
	{
		fp = s_batch_oftp;
		write_off = s_pk.shared_pool_bytes;
	}
	else
	{
		pk_ensure_dirs(cache_dir_opt);
		pk_cache_paths(cache_dir_opt, ofti_path, sizeof(ofti_path), oftp_path, sizeof(oftp_path));
		fp = fopen(oftp_path, "r+b");
		if (!fp)
		{
			uint8_t phdr[8];
			fp = fopen(oftp_path, "w+b");
			if (!fp) return 0;
			pk_w32(phdr + 0, OF_OFTP_MAGIC);
			pk_w32(phdr + 4, 1u);
			fwrite(phdr, 1, sizeof(phdr), fp);
		}
		fseek(fp, 0, SEEK_END);
		write_off = (uint64_t)ftell(fp);
		close_fp = 1;
	}
	if (comp_sz > 0 && comp_bytes)
		fwrite(comp_bytes, 1, comp_sz, fp);
	s_pk.shared_pool_bytes = write_off + comp_sz;
	if (close_fp)
		fclose(fp);

	{
		int32_t new_idx = (int32_t)s_pk.cache_rec_count++;
		struct ofti_disk_rec *nr = &s_pk.cache_recs[new_idx];
		nr->fnv1a_64 = fnv;
		nr->crc32 = crc;
		nr->raw_size = raw_sz;
		nr->comp_size = comp_sz;
		nr->codec = codec;
		nr->offset_in_oftp = write_off;
		nr->ref_count = 1u;
		pk_cache_hash_insert(new_idx);
	}
	return 1;
}

static int pk_ingest_raw_with_level(
	char const *cache_dir_opt,
	uint8_t const *raw_data,
	uint32_t raw_size,
	int level,
	int *out_dedup_hit,
	uint32_t *out_comp_size)
{
	uint64_t fnv;
	uint32_t crc, comp_sz = 0, codec = OF_PACK_CODEC_RAW;
	uint8_t *comp = NULL;
	int hit = 0, ok;
	int32_t found_idx;

	if (out_dedup_hit) *out_dedup_hit = 0;
	if (out_comp_size) *out_comp_size = 0;
	if (!pk_ensure_alloc())
		return 0;
	if (!s_pk.initialized)
	{
		pk_reset_state_keep_allocs();
		s_pk.initialized = 1;
		pk_cache_load(cache_dir_opt);
	}

	fnv = pk_fnv1a64(raw_data, raw_size);
	crc = pk_crc32(raw_data, raw_size);

	found_idx = pk_cache_hash_find(fnv, crc, raw_size);
	if (found_idx >= 0)
	{
		struct ofti_disk_rec *r = &s_pk.cache_recs[found_idx];
		r->ref_count++;
		s_pk.manual_dedup_hits++;
		s_pk.manual_bytes_saved += (r->comp_size > 0u) ? r->comp_size : raw_size;
		if (out_dedup_hit) *out_dedup_hit = 1;
		if (out_comp_size) *out_comp_size = r->comp_size;
		return 1;
	}

	if (!pk_compress_zlib_level(raw_data, raw_size, level, &comp, &comp_sz, &codec))
		return 0;
	ok = pk_cache_ingest_chunk(cache_dir_opt, fnv, crc, raw_size, comp_sz, codec, comp, &hit);
	free(comp);
	if (out_dedup_hit) *out_dedup_hit = hit;
	if (out_comp_size) *out_comp_size = comp_sz;
	return ok;
}

int openforge_shared_pool_ingest_raw(
	char const *cache_dir_opt,
	uint8_t const *raw_data,
	uint32_t raw_size,
	int *out_dedup_hit,
	uint32_t *out_comp_size)
{
	return pk_ingest_raw_with_level(cache_dir_opt, raw_data, raw_size, Z_BEST_COMPRESSION, out_dedup_hit, out_comp_size);
}

void openforge_shared_pool_flush(char const *cache_dir_opt)
{
	pk_cache_save(cache_dir_opt);
}

/* ---------- Schema-Guided Donor Sub-Tag Dependency Walker ---------- */

struct pk_byte_buf
{
	uint8_t *data;
	size_t size;
	size_t cap;
};

static void pk_buf_append(struct pk_byte_buf *b, void const *src, size_t n)
{
	if (!b || !src || n == 0 || b->size >= 65536u)
		return;
	if (b->size + n > 65536u)
		n = 65536u - b->size;
	if (b->size + n > b->cap)
	{
		size_t ncap = b->cap ? (b->cap * 2u) : 1024u;
		uint8_t *nb;
		while (ncap < b->size + n) ncap *= 2u;
		if (ncap > 65536u) ncap = 65536u;
		nb = (uint8_t *)realloc(b->data, ncap);
		if (!nb) return;
		b->data = nb;
		b->cap = ncap;
	}
	memcpy(b->data + b->size, src, n);
	b->size += n;
}

static struct tag_schema_group const *pk_find_schema_group(uint32_t group_tag, uint32_t source_format)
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

struct pk_bfs_ctx
{
	uint8_t const *tag_buf;
	size_t tag_buf_len;
	uint32_t magic_base;
	uint32_t source_format;
	size_t table_off;
	uint32_t tag_count;
	uint8_t *visited;
	int *queue_idx;
	int *queue_depth;
	int q_tail;
};

static void pk_enqueue_datum(struct pk_bfs_ctx *ctx, uint32_t datum, int depth)
{
	uint32_t abs_idx;
	uint32_t entry_datum;
	if (datum == 0u || datum == 0xFFFFFFFFu)
		return;
	abs_idx = datum & 0xFFFFu;
	if (abs_idx >= ctx->tag_count)
		return;
	entry_datum = pk_r32(ctx->tag_buf + ctx->table_off + (size_t)abs_idx * 32u + 0x0Cu);
	if (entry_datum != datum)
		return;
	if (ctx->visited[abs_idx])
		return;
	ctx->visited[abs_idx] = 1;
	if ((uint32_t)ctx->q_tail < ctx->tag_count)
	{
		ctx->queue_idx[ctx->q_tail] = (int)abs_idx;
		ctx->queue_depth[ctx->q_tail] = depth;
		ctx->q_tail++;
	}
}

static void pk_walk_schema_def(
	struct pk_bfs_ctx *ctx,
	struct tag_schema_definition const *def,
	size_t base_off,
	struct pk_byte_buf *canon,
	int tag_depth,
	int schema_depth)
{
	struct tag_schema_field const *f;
	uint8_t local_copy[4096];
	size_t sz;

	if (!def || !def->fields || def->size <= 0 || schema_depth > 6)
		return;
	sz = (size_t)def->size;
	if (base_off + sz > ctx->tag_buf_len)
		return;

	/* Normalize runtime virtual pointers so identical tags in different maps deduplicate */
	if (canon && sz <= sizeof(local_copy))
	{
		memcpy(local_copy, ctx->tag_buf + base_off, sz);
		for (f = def->fields; f->type != _tag_schema_terminator; f++)
		{
			int16_t k;
			int16_t fcnt = f->count > 0 ? f->count : 1;
			size_t fstride = f->size > 0 ? (size_t)f->size : 0u;
			for (k = 0; k < fcnt; k++)
			{
				size_t loff = (size_t)f->offset + (size_t)k * fstride;
				if (f->type == _tag_schema_block && loff + 12u <= sz)
					memset(local_copy + loff + 4u, 0, 8u);
				else if (f->type == _tag_schema_reference && loff + 16u <= sz)
					memset(local_copy + loff + 4u, 0, 12u);
				else if (f->type == _tag_schema_data && loff + 20u <= sz)
					memset(local_copy + loff + 12u, 0, 8u);
				else if (f->type == _tag_schema_file_data && loff + 20u <= sz)
					memset(local_copy + loff + 8u, 0, 12u);
				else if (f->type == _tag_schema_tag_index && loff + 4u <= sz)
					memset(local_copy + loff, 0, 4u);
			}
		}
		pk_buf_append(canon, local_copy, sz);
	}
	else if (canon)
	{
		size_t chunk = sz > 4096u ? 4096u : sz;
		pk_buf_append(canon, ctx->tag_buf + base_off, chunk);
	}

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
					pk_walk_schema_def(ctx, sub, foff, canon, tag_depth, schema_depth + 1);
			}
			else if (f->type == _tag_schema_reference)
			{
				if (foff + 16u <= ctx->tag_buf_len)
				{
					uint32_t datum = pk_r32(ctx->tag_buf + foff + 12u);
					pk_enqueue_datum(ctx, datum, tag_depth + 1);
				}
			}
			else if (f->type == _tag_schema_tag_index)
			{
				if (foff + 4u <= ctx->tag_buf_len)
				{
					uint32_t datum = pk_r32(ctx->tag_buf + foff);
					pk_enqueue_datum(ctx, datum, tag_depth + 1);
				}
			}
			else if (f->type == _tag_schema_data)
			{
				if (canon && foff + 20u <= ctx->tag_buf_len)
				{
					uint32_t dsz = pk_r32(ctx->tag_buf + foff + 0u);
					uint32_t dptr = pk_r32(ctx->tag_buf + foff + 12u);
					if (dsz > 0u && dsz <= 262144u && dptr >= ctx->magic_base)
					{
						size_t doff = (size_t)(dptr - ctx->magic_base);
						if (doff + dsz <= ctx->tag_buf_len)
							pk_buf_append(canon, ctx->tag_buf + doff, dsz);
					}
				}
			}
			else if (f->type == _tag_schema_block)
			{
				struct tag_schema_definition const *child = (struct tag_schema_definition const *)f->definition;
				if (child && child->size > 0 && foff + 12u <= ctx->tag_buf_len)
				{
					int32_t cnt = (int32_t)pk_r32(ctx->tag_buf + foff + 0u);
					uint32_t ptr = pk_r32(ctx->tag_buf + foff + 4u);
					if (cnt > 0 && cnt <= 2048 && ptr >= ctx->magic_base)
					{
						size_t elem_off = (size_t)(ptr - ctx->magic_base);
						size_t total_blk = (size_t)cnt * (size_t)child->size;
						if (elem_off + total_blk <= ctx->tag_buf_len)
						{
							int32_t ei;
							int32_t walk_cnt = (cnt > 64) ? 64 : cnt;
							for (ei = 0; ei < walk_cnt; ei++)
							{
								pk_walk_schema_def(ctx, child, elem_off + (size_t)ei * (size_t)child->size,
									canon, tag_depth, schema_depth + 1);
							}
						}
					}
				}
			}
		}
	}
}

static size_t pk_read_tag_name_lower(uint8_t const *buf, size_t buf_len, uint32_t magic, uint32_t name_va, char *out, size_t out_cap)
{
	size_t off, k = 0;
	out[0] = '\0';
	if (name_va < magic) return 0;
	off = (size_t)(name_va - magic);
	if (off >= buf_len) return 0;
	while (off + k < buf_len && k + 1 < out_cap && buf[off + k] != 0)
	{
		out[k] = (char)tolower((unsigned char)buf[off + k]);
		k++;
	}
	out[k] = '\0';
	return k;
}

int openforge_shared_pool_ingest_donor_tags_ex(
	char const *source_file,
	uint32_t source_format,
	uint32_t const *group_tags,
	char const *const *tag_paths,
	int root_count,
	char const *cache_dir_opt,
	struct openforge_dedup_report *out_report,
	openforge_ingest_progress_fn progress_cb,
	void *progress_user)
{
	struct openforge_dedup_report rep;
	memset(&rep, 0, sizeof(rep));

	if (out_report)
		memset(out_report, 0, sizeof(*out_report));
	if (!source_file || !source_file[0] || !group_tags || !tag_paths || root_count <= 0)
		return 0;
	if (!pk_ensure_alloc())
		return 0;
	if (!s_pk.initialized)
	{
		pk_reset_state_keep_allocs();
		s_pk.initialized = 1;
		pk_cache_load(cache_dir_opt);
	}

	pk_cache_batch_begin(cache_dir_opt);

	if (source_format == _openforge_fmt_mcc_v13)
	{
		FILE *fp = fopen(source_file, "rb");
		struct mcc_runtime *rt;
		unsigned long cnt;
		int k;
		if (!fp) { pk_cache_batch_end(); return 0; }
		rt = mcc_forge_browser_open_index_only(fp, source_file);
		if (!rt) { fclose(fp); pk_cache_batch_end(); return 0; }
		cnt = mcc_forge_browser_tag_count(rt);

		for (k = 0; k < root_count; k++)
		{
			unsigned long ti;
			if (progress_cb && (k == 0 || (k & 7) == 0 || k + 1 == root_count))
				progress_cb(k, root_count, "Deduplicating MCC tags", progress_user);
			for (ti = 0; ti < cnt; ti++)
			{
				uint32_t grp = (uint32_t)mcc_forge_browser_tag_group(rt, ti);
				char const *nm = mcc_forge_browser_tag_name(rt, ti);
				if (grp == group_tags[k] && nm && _stricmp(nm, tag_paths[k]) == 0)
				{
					uint8_t *td = (uint8_t *)mcc_forge_browser_tag_data(rt, ti, 64u);
					struct pk_byte_buf canon = { 0 };
					uint8_t gbytes[4];
					int hit = 0;
					uint32_t csz = 0;

					rep.root_tags_processed++;
					pk_w32(gbytes, grp);
					pk_buf_append(&canon, gbytes, 4);
					pk_buf_append(&canon, nm, strlen(nm) + 1);
					if (td)
						pk_buf_append(&canon, td, 64u);
					if (canon.data && canon.size > 0)
					{
						rep.raw_bytes_total += canon.size;
						if (pk_ingest_raw_with_level(cache_dir_opt, canon.data, (uint32_t)canon.size, 4, &hit, &csz))
						{
							if (hit)
							{
								rep.pool_dedup_hits++;
								rep.bytes_saved_dedup += csz ? csz : canon.size;
							}
							else
							{
								rep.unique_chunks_added++;
								rep.stored_bytes_added += csz;
							}
						}
					}
					free(canon.data);
					break;
				}
			}
		}

		mcc_forge_browser_close(rt);
		fclose(fp);
		pk_cache_batch_end();
		pk_cache_save(cache_dir_opt);
		if (progress_cb)
			progress_cb(root_count, root_count, "Finalizing cache", progress_user);
		if (out_report) *out_report = rep;
		return 1;
	}

	/* Xbox v5 / CE v609 / PC v7 schema-guided dependency BFS */
	{
		struct tag_import_donor *donor;
		unsigned long tag_buf_sz = 0;
		uint8_t *tag_buf;
		uint32_t tags_va, tag_count, magic_base;
		size_t table_off;
		struct pk_bfs_ctx ctx;
		int q_head = 0, k;

		if (progress_cb)
			progress_cb(0, root_count, "Reading donor tag table", progress_user);
		donor = tag_import_pack_open(NULL, source_file);
		if (!donor) { pk_cache_batch_end(); return 0; }
		tag_buf = tag_import_pack_tags(donor, &tag_buf_sz);
		tag_import_pack_close(donor);
		if (!tag_buf || tag_buf_sz < 40)
		{
			free(tag_buf);
			pk_cache_batch_end();
			return 0;
		}

		tags_va = pk_r32(tag_buf + 0x00u);
		tag_count = pk_r32(tag_buf + 0x0Cu);
		magic_base = (source_format == _openforge_fmt_xbox_v5) ? 0x803A6000u : 0x40440000u;
		if (source_format == _openforge_fmt_xbox_v5 && tags_va >= 0x24u)
			magic_base = tags_va - 0x24u;
		else if (source_format != _openforge_fmt_xbox_v5 && tags_va >= 0x40000028u)
			magic_base = tags_va - 0x28u;

		if (tag_count == 0 || tag_count > 16384 || tags_va < magic_base)
		{
			free(tag_buf);
			pk_cache_batch_end();
			return 0;
		}
		table_off = (size_t)(tags_va - magic_base);
		if (table_off + (size_t)tag_count * 32u > tag_buf_sz)
		{
			free(tag_buf);
			pk_cache_batch_end();
			return 0;
		}

		memset(&ctx, 0, sizeof(ctx));
		ctx.tag_buf = tag_buf;
		ctx.tag_buf_len = (size_t)tag_buf_sz;
		ctx.magic_base = magic_base;
		ctx.source_format = source_format;
		ctx.table_off = table_off;
		ctx.tag_count = tag_count;
		ctx.visited = (uint8_t *)calloc(tag_count, 1);
		ctx.queue_idx = (int *)malloc((size_t)tag_count * sizeof(int));
		ctx.queue_depth = (int *)malloc((size_t)tag_count * sizeof(int));
		if (!ctx.visited || !ctx.queue_idx || !ctx.queue_depth)
		{
			free(ctx.visited); free(ctx.queue_idx); free(ctx.queue_depth);
			free(tag_buf);
			pk_cache_batch_end();
			return 0;
		}

		/* Enqueue all matching root tags (depth = 0) using O(N) single scan with root hash lookup */
		if (root_count > 16)
		{
			int32_t rbuckets[4096];
			uint64_t *rhashes = (uint64_t *)malloc((size_t)root_count * sizeof(uint64_t));
			int *rnext = (int *)malloc((size_t)root_count * sizeof(int));
			if (rhashes && rnext)
			{
				uint32_t ti;
				memset(rbuckets, -1, sizeof(rbuckets));
				for (k = 0; k < root_count; k++)
				{
					uint64_t h = 14695981039346656037ULL;
					char const *p;
					uint32_t slot;
					h ^= (uint64_t)group_tags[k]; h *= 1099511628211ULL;
					for (p = tag_paths[k]; p && *p; p++)
					{
						h ^= (uint64_t)(unsigned char)tolower((unsigned char)*p);
						h *= 1099511628211ULL;
					}
					rhashes[k] = h;
					slot = (uint32_t)(h & 4095u);
					rnext[k] = rbuckets[slot];
					rbuckets[slot] = (int32_t)k;
				}
				for (ti = 0; ti < tag_count; ti++)
				{
					uint8_t const *te = tag_buf + table_off + (size_t)ti * 32u;
					uint32_t grp = pk_r32(te + 0x00u);
					uint32_t name_va = pk_r32(te + 0x10u);
					char nm[256];
					uint64_t h = 14695981039346656037ULL;
					char const *p;
					int32_t cur_k;
					if (ctx.visited[ti]) continue;
					pk_read_tag_name_lower(tag_buf, tag_buf_sz, magic_base, name_va, nm, sizeof(nm));
					if (!nm[0]) continue;
					h ^= (uint64_t)grp; h *= 1099511628211ULL;
					for (p = nm; *p; p++) { h ^= (uint64_t)(unsigned char)*p; h *= 1099511628211ULL; }
					cur_k = rbuckets[(uint32_t)(h & 4095u)];
					while (cur_k >= 0)
					{
						if (rhashes[cur_k] == h && group_tags[cur_k] == grp && _stricmp(nm, tag_paths[cur_k]) == 0)
						{
							ctx.visited[ti] = 1;
							ctx.queue_idx[ctx.q_tail] = (int)ti;
							ctx.queue_depth[ctx.q_tail] = 0;
							ctx.q_tail++;
							rep.root_tags_processed++;
							break;
						}
						cur_k = rnext[cur_k];
					}
				}
			}
			else
			{
				for (k = 0; k < root_count; k++)
				{
					uint32_t ti;
					for (ti = 0; ti < tag_count; ti++)
					{
						uint8_t const *te = tag_buf + table_off + (size_t)ti * 32u;
						uint32_t grp = pk_r32(te + 0x00u);
						uint32_t name_va = pk_r32(te + 0x10u);
						char nm[256];
						if (grp != group_tags[k] || ctx.visited[ti])
							continue;
						pk_read_tag_name_lower(tag_buf, tag_buf_sz, magic_base, name_va, nm, sizeof(nm));
						if (nm[0] && _stricmp(nm, tag_paths[k]) == 0)
						{
							ctx.visited[ti] = 1;
							ctx.queue_idx[ctx.q_tail] = (int)ti;
							ctx.queue_depth[ctx.q_tail] = 0;
							ctx.q_tail++;
							rep.root_tags_processed++;
							break;
						}
					}
				}
			}
			free(rhashes);
			free(rnext);
		}
		else
		{
			for (k = 0; k < root_count; k++)
			{
				uint32_t ti;
				for (ti = 0; ti < tag_count; ti++)
				{
					uint8_t const *te = tag_buf + table_off + (size_t)ti * 32u;
					uint32_t grp = pk_r32(te + 0x00u);
					uint32_t name_va = pk_r32(te + 0x10u);
					char nm[256];
					if (grp != group_tags[k] || ctx.visited[ti])
						continue;
					pk_read_tag_name_lower(tag_buf, tag_buf_sz, magic_base, name_va, nm, sizeof(nm));
					if (nm[0] && _stricmp(nm, tag_paths[k]) == 0)
					{
						ctx.visited[ti] = 1;
						ctx.queue_idx[ctx.q_tail] = (int)ti;
						ctx.queue_depth[ctx.q_tail] = 0;
						ctx.q_tail++;
						rep.root_tags_processed++;
						break;
					}
				}
			}
		}

		while (q_head < ctx.q_tail && q_head < 2048)
		{
			int ti = ctx.queue_idx[q_head];
			int depth = ctx.queue_depth[q_head];
			uint8_t const *te = tag_buf + table_off + (size_t)ti * 32u;
			uint32_t grp = pk_r32(te + 0x00u);
			uint32_t name_va = pk_r32(te + 0x10u);
			uint32_t data_va = pk_r32(te + 0x14u);
			char nm[256];
			struct tag_schema_group const *sg;
			struct pk_byte_buf canon = { 0 };
			uint8_t gbytes[4];
			int hit = 0;
			uint32_t csz = 0;
			int bfs_cap = (ctx.q_tail < 2048) ? ctx.q_tail : 2048;

			if (progress_cb && (q_head == 0 || (q_head & 7) == 0 || q_head + 1 == bfs_cap))
				progress_cb(q_head, bfs_cap, "Deduplicating & compressing tags", progress_user);
			q_head++;

			pk_read_tag_name_lower(tag_buf, tag_buf_sz, magic_base, name_va, nm, sizeof(nm));
			if (depth > 0)
				rep.subtags_walked++;

			sg = pk_find_schema_group(grp, source_format);

			/* Skip unmodified shared Stock Xbox dependencies cleanly */
			if (depth > 0 && nm[0] && openforge_stock_index_has_stock_xbox(grp, nm))
			{
				size_t est = (sg && sg->definition && sg->definition->size > 0) ? (size_t)sg->definition->size : 128u;
				rep.stock_xbox_skipped++;
				rep.bytes_saved_stock += est;
				continue;
			}

			pk_w32(gbytes, grp);
			pk_buf_append(&canon, gbytes, 4);
			pk_buf_append(&canon, nm, strlen(nm) + 1);

			if (sg && sg->definition && data_va >= magic_base)
			{
				size_t doff = (size_t)(data_va - magic_base);
				pk_walk_schema_def(&ctx, sg->definition, doff, &canon, depth, 0);
			}

			if (canon.data && canon.size > 0)
			{
				int clevel = (canon.size > 8192u) ? 4 : Z_DEFAULT_COMPRESSION;
				rep.raw_bytes_total += canon.size;
				if (pk_ingest_raw_with_level(cache_dir_opt, canon.data, (uint32_t)canon.size, clevel, &hit, &csz))
				{
					if (hit)
					{
						rep.pool_dedup_hits++;
						rep.bytes_saved_dedup += (csz > 0u) ? csz : canon.size;
					}
					else
					{
						rep.unique_chunks_added++;
						rep.stored_bytes_added += csz;
					}
				}
			}
			free(canon.data);
		}

		pk_cache_batch_end();
		pk_cache_save(cache_dir_opt);
		if (progress_cb)
			progress_cb(1, 1, "Import complete", progress_user);
		free(ctx.visited);
		free(ctx.queue_idx);
		free(ctx.queue_depth);
		free(tag_buf);
	}

	if (out_report)
		*out_report = rep;
	return 1;
}

int openforge_shared_pool_ingest_donor_tags(
	char const *source_file,
	uint32_t source_format,
	uint32_t const *group_tags,
	char const *const *tag_paths,
	int root_count,
	char const *cache_dir_opt,
	struct openforge_dedup_report *out_report)
{
	return openforge_shared_pool_ingest_donor_tags_ex(
		source_file, source_format, group_tags, tag_paths, root_count,
		cache_dir_opt, out_report, NULL, NULL);
}

static int pk_verify_chunk_payload(
	uint64_t expected_fnv,
	uint32_t expected_crc,
	uint32_t raw_sz,
	uint32_t codec,
	uint8_t const *comp,
	uint32_t comp_sz,
	char *err_buf,
	size_t err_sz)
{
	uint8_t *raw = NULL;
	size_t got = 0;

	if (raw_sz == 0)
		return 1;
	if (raw_sz > OF_IO_MAX_ENTRY_BYTES)
	{
		if (err_buf) snprintf(err_buf, err_sz, "chunk raw_size %lu exceeds 64 MB limit", (unsigned long)raw_sz);
		return 0;
	}
	if (codec != OF_PACK_CODEC_RAW &&
		!of_check_decompress_ratio(comp_sz, raw_sz, OF_IO_MAX_ENTRY_BYTES, OF_IO_MAX_RATIO_DEFAULT))
	{
		if (err_buf) snprintf(err_buf, err_sz, "chunk decompression ratio rejected");
		return 0;
	}
	raw = (uint8_t *)malloc(raw_sz);
	if (!raw)
	{
		if (err_buf) snprintf(err_buf, err_sz, "out of memory verifying chunk");
		return 0;
	}

	if (codec == OF_PACK_CODEC_RAW)
	{
		if (comp_sz != raw_sz)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "raw chunk size mismatch");
			return 0;
		}
		memcpy(raw, comp, raw_sz);
	}
	else if (codec == OF_PACK_CODEC_ZSTD)
	{
		if (!of_zstd_decompress_bounded(comp, comp_sz, raw, raw_sz, &got, OF_IO_MAX_ENTRY_BYTES, OF_IO_MAX_RATIO_DEFAULT) || got != raw_sz)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "Zstd chunk decompression failed");
			return 0;
		}
	}
	else if (codec == OF_PACK_CODEC_ZLIB)
	{
		if (!of_zlib_decompress_bounded(comp, comp_sz, raw, raw_sz, &got, OF_IO_MAX_ENTRY_BYTES, OF_IO_MAX_RATIO_DEFAULT) || got != raw_sz)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "zlib chunk decompression failed");
			return 0;
		}
	}
	else
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "unknown chunk codec %lu", (unsigned long)codec);
		return 0;
	}

	if (pk_fnv1a64(raw, raw_sz) != expected_fnv || pk_crc32(raw, raw_sz) != expected_crc)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "chunk FNV1a/CRC32 integrity mismatch");
		return 0;
	}
	free(raw);
	return 1;
}

static int pk_load_ofpack_internal(
	char const *path,
	int ingest_to_cache,
	char const *cache_dir_opt,
	char *err_buf,
	size_t err_sz)
{
	uint8_t *raw = NULL;
	uint32_t sz = 0;
	uint32_t magic, ver, man_off, man_sz, chk_off, chk_cnt, ent_off, ent_cnt;
	struct sha256 sha;
	uint8_t digest[32];
	struct openforge_pack_info *pk;
	uint8_t *chunk_stock_skip = NULL;
	uint32_t i;
	int p_idx;

	if (!pk_ensure_alloc())
		return 0;
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!pk_read_file(path, &raw, &sz) || sz < OF_PACK_HEADER_BYTES)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "cannot read %s", path ? path : "");
		return 0;
	}

	magic = pk_r32(raw + 0);
	ver = pk_r32(raw + 4);
	man_off = pk_r32(raw + 12);
	man_sz = pk_r32(raw + 16);
	chk_off = pk_r32(raw + 20);
	chk_cnt = pk_r32(raw + 24);
	ent_off = pk_r32(raw + 28);
	ent_cnt = pk_r32(raw + 32);

	if (magic != OF_PACK_MAGIC || ver != OF_PACK_VERSION)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "invalid .ofpack header or version");
		return 0;
	}
	if ((uint64_t)man_off + (uint64_t)man_sz > (uint64_t)sz ||
		(uint64_t)chk_off + (uint64_t)chk_cnt * OF_PACK_CHUNK_DESC_BYTES > (uint64_t)sz ||
		(uint64_t)ent_off + (uint64_t)ent_cnt * OF_PACK_ENTRY_DESC_BYTES > (uint64_t)sz)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "truncated .ofpack tables");
		return 0;
	}

	sha256_begin(&sha);
	sha256_add(&sha, raw + OF_PACK_HEADER_BYTES, (int)(sz - OF_PACK_HEADER_BYTES));
	sha256_end(&sha, digest);
	if (memcmp(digest, raw + 64u, 32u) != 0)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "SHA-256 verification failed for %s", path);
		return 0;
	}

	if (s_pk.pack_count >= OF_PACK_MAX_PACKS)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "max %d packs reached", OF_PACK_MAX_PACKS);
		return 0;
	}

	p_idx = s_pk.pack_count;
	pk = &s_pk.packs[p_idx];
	memset(pk, 0, sizeof(*pk));
	pk->active = 1;
	pk->enabled = 1;
	pk->sha256_valid = 1;
	snprintf(pk->file_path, sizeof(pk->file_path), "%s", path);
	pk->chunk_count = chk_cnt;
	pk->entry_count = 0u;
	pk->entry_start = (uint32_t)s_pk.entry_count;
	pk->total_raw_bytes = pk_r64(raw + 36u);
	pk->total_stored_bytes = pk_r64(raw + 44u);
	pk_parse_manifest_kv((char const *)(raw + man_off), man_sz, pk);
	if (!pk->name[0]) snprintf(pk->name, sizeof(pk->name), "%s", pk->id[0] ? pk->id : "Community Pack");
	if (!pk->version[0]) snprintf(pk->version, sizeof(pk->version), "1.0.0");

	/* Detect dependency chunks already provided by Stock Xbox maps */
	if (chk_cnt > 0 && ent_cnt > 0)
	{
		chunk_stock_skip = (uint8_t *)calloc(chk_cnt, 1);
		if (chunk_stock_skip)
		{
			for (i = 0; i < ent_cnt; i++)
			{
				uint8_t const *ed = raw + ent_off + i * OF_PACK_ENTRY_DESC_BYTES;
				uint32_t gtag = pk_r32(ed + 0x00u);
				uint32_t eflags = pk_r32(ed + 0x04u);
				char epath[256];
				uint32_t cidx = pk_r32(ed + 0x288u);
				snprintf(epath, sizeof(epath), "%.255s", (char const *)(ed + 0x08u));
				if (cidx < chk_cnt)
				{
					if ((eflags & OF_PACK_ENTRY_FLAG_SHARED_DEP) &&
						openforge_stock_index_has_stock_xbox(gtag, epath))
					{
						if (chunk_stock_skip[cidx] == 0)
							chunk_stock_skip[cidx] = 1;
					}
					else
					{
						chunk_stock_skip[cidx] = 2; /* Non-stock / root consumer */
					}
				}
			}
		}
	}

	/* Pass 1: Verify ALL chunk bounds and payloads atomically BEFORE touching shared cache */
	for (i = 0; i < chk_cnt; i++)
	{
		uint8_t const *cd = raw + chk_off + i * OF_PACK_CHUNK_DESC_BYTES;
		uint64_t fnv = pk_r64(cd + 0);
		uint32_t crc = pk_r32(cd + 8);
		uint32_t raw_sz = pk_r32(cd + 12);
		uint32_t comp_sz = pk_r32(cd + 16);
		uint32_t codec = pk_r32(cd + 20);
		uint64_t doff = pk_r64(cd + 24);

		if (doff > (uint64_t)sz || (uint64_t)comp_sz > (uint64_t)sz - doff)
		{
			free(chunk_stock_skip);
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "chunk #%lu out of bounds", (unsigned long)i);
			return 0;
		}
		if (chunk_stock_skip && chunk_stock_skip[i] == 1)
			continue;
		if (ingest_to_cache &&
			!pk_verify_chunk_payload(fnv, crc, raw_sz, codec, raw + doff, comp_sz, err_buf, err_sz))
		{
			free(chunk_stock_skip);
			free(raw);
			return 0;
		}
	}

	/* Pass 2: Deduplicate & ingest verified chunks into shared.ofti / shared.oftp */
	if (ingest_to_cache)
		pk_cache_batch_begin(cache_dir_opt);
	for (i = 0; i < chk_cnt; i++)
	{
		uint8_t const *cd = raw + chk_off + i * OF_PACK_CHUNK_DESC_BYTES;
		uint64_t fnv = pk_r64(cd + 0);
		uint32_t crc = pk_r32(cd + 8);
		uint32_t raw_sz = pk_r32(cd + 12);
		uint32_t comp_sz = pk_r32(cd + 16);
		uint32_t codec = pk_r32(cd + 20);
		uint64_t doff = pk_r64(cd + 24);
		int hit = 0;

		if (chunk_stock_skip && chunk_stock_skip[i] == 1)
		{
			pk->stock_skipped++;
			pk->stock_bytes_saved += raw_sz;
			continue;
		}
		if (ingest_to_cache == 1)
		{
			pk_cache_ingest_chunk(cache_dir_opt, fnv, crc, raw_sz, comp_sz, codec, raw + doff, &hit);
			if (hit)
			{
				pk->dedup_hits++;
				pk->dedup_bytes_saved += comp_sz;
			}
		}
		else if (ingest_to_cache == 2)
		{
			int32_t found_idx = pk_cache_hash_find(fnv, crc, raw_sz);
			if (found_idx < 0)
			{
				pk_cache_ingest_chunk(cache_dir_opt, fnv, crc, raw_sz, comp_sz, codec, raw + doff, &hit);
			}
			else if (s_pk.cache_recs[found_idx].ref_count > 1u)
			{
				pk->dedup_hits++;
				pk->dedup_bytes_saved += comp_sz;
			}
		}
		else
		{
			int32_t found_idx = pk_cache_hash_find(fnv, crc, raw_sz);
			if (found_idx >= 0 && s_pk.cache_recs[found_idx].ref_count > 1u)
			{
				pk->dedup_hits++;
				pk->dedup_bytes_saved += comp_sz;
			}
		}
	}
	if (ingest_to_cache)
		pk_cache_batch_end();
	free(chunk_stock_skip);
	if (ingest_to_cache)
		pk_cache_save(cache_dir_opt);

	/* Parse pack entries into registry */
	for (i = 0; i < ent_cnt && s_pk.entry_count < OF_PACK_MAX_ENTRIES; i++)
	{
		uint8_t const *ed = raw + ent_off + i * OF_PACK_ENTRY_DESC_BYTES;
		struct openforge_pack_entry *e = &s_pk.entries[s_pk.entry_count++];
		memset(e, 0, sizeof(*e));
		e->active = 1;
		e->pack_index = p_idx;
		e->group_tag = pk_r32(ed + 0x00u);
		e->flags = pk_r32(ed + 0x04u);
		snprintf(e->tag_path, sizeof(e->tag_path), "%.255s", (char const *)(ed + 0x08u));
		snprintf(e->display_name, sizeof(e->display_name), "%.63s", (char const *)(ed + 0x108u));
		snprintf(e->source_map, sizeof(e->source_map), "%.63s", (char const *)(ed + 0x148u));
		snprintf(e->source_tag_path, sizeof(e->source_tag_path), "%.255s", (char const *)(ed + 0x188u));
		e->chunk_index = pk_r32(ed + 0x288u);
		e->scale = pk_rf32(ed + 0x28Cu);
		if (!(e->scale >= 0.05f && e->scale <= 10.0f)) e->scale = 1.0f;
		e->color_perm = pk_r16(ed + 0x290u);
		e->physics_mode = pk_r16(ed + 0x292u);
		e->health_mult = pk_rf32(ed + 0x294u);
		if (!(e->health_mult > 0.0f && e->health_mult <= 100.0f)) e->health_mult = 1.0f;
		e->shield_mult = pk_rf32(ed + 0x298u);
		if (!(e->shield_mult > 0.0f && e->shield_mult <= 100.0f)) e->shield_mult = 1.0f;
		e->speed_mult = pk_rf32(ed + 0x29Cu);
		if (!(e->speed_mult > 0.0f && e->speed_mult <= 100.0f)) e->speed_mult = 1.0f;
	}
	pk->entry_count = (uint32_t)s_pk.entry_count - pk->entry_start;

	s_pk.pack_count++;
	free(raw);
	return 1;
}

/* ---------- Lightweight catalog.json Reader */

static void pk_json_read_str(char const *obj, size_t obj_len, char const *key, char *out, size_t out_sz)
{
	char pat[64];
	size_t plen, p;
	out[0] = '\0';
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	plen = strlen(pat);
	for (p = 0; p + plen < obj_len; p++)
	{
		if (memcmp(obj + p, pat, plen) == 0)
		{
			size_t q = p + plen;
			while (q < obj_len && (obj[q] == ' ' || obj[q] == '\t' || obj[q] == ':')) q++;
			if (q < obj_len && obj[q] == '"')
			{
				size_t w = 0;
				q++;
				while (q < obj_len && obj[q] != '"' && w + 1 < out_sz)
					out[w++] = obj[q++];
				out[w] = '\0';
				return;
			}
		}
	}
}

static uint64_t pk_json_read_u64(char const *obj, size_t obj_len, char const *key)
{
	char pat[64];
	size_t plen, p;
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	plen = strlen(pat);
	for (p = 0; p + plen < obj_len; p++)
	{
		if (memcmp(obj + p, pat, plen) == 0)
		{
			size_t q = p + plen;
			while (q < obj_len && (obj[q] == ' ' || obj[q] == '\t' || obj[q] == ':')) q++;
			return (uint64_t)_atoi64(obj + q);
		}
	}
	return 0;
}

static void pk_scan_catalog_json(void)
{
	uint8_t *raw = NULL;
	uint32_t sz = 0, p = 0;
	s_pk.catalog_count = 0;
	if (!pk_read_file("OpenForge\\catalog.json", &raw, &sz) || !raw)
		return;
	while (p < sz && s_pk.catalog_count < OF_PACK_MAX_CATALOG)
	{
		if (raw[p] == '{')
		{
			uint32_t start = p;
			while (p < sz && raw[p] != '}') p++;
			if (p < sz)
			{
				char id_buf[64] = "";
				size_t olen = (size_t)(p - start + 1);
				pk_json_read_str((char const *)(raw + start), olen, "id", id_buf, sizeof(id_buf));
				if (id_buf[0])
				{
					struct openforge_catalog_pack *c = &s_pk.catalog[s_pk.catalog_count++];
					int k;
					memset(c, 0, sizeof(*c));
					c->active = 1;
					snprintf(c->id, sizeof(c->id), "%s", id_buf);
					pk_json_read_str((char const *)(raw + start), olen, "name", c->name, sizeof(c->name));
					pk_json_read_str((char const *)(raw + start), olen, "version", c->version, sizeof(c->version));
					pk_json_read_str((char const *)(raw + start), olen, "author", c->author, sizeof(c->author));
					pk_json_read_str((char const *)(raw + start), olen, "category", c->category, sizeof(c->category));
					pk_json_read_str((char const *)(raw + start), olen, "file", c->file_rel, sizeof(c->file_rel));
					pk_json_read_str((char const *)(raw + start), olen, "sha256", c->sha256, sizeof(c->sha256));
					c->size_bytes = pk_json_read_u64((char const *)(raw + start), olen, "size_bytes");
					c->entry_count = (uint32_t)pk_json_read_u64((char const *)(raw + start), olen, "entry_count");
					for (k = 0; k < s_pk.pack_count; k++)
					{
						if (strcmp(s_pk.packs[k].id, c->id) == 0)
							c->installed = 1;
					}
				}
			}
		}
		p++;
	}
	free(raw);
}

/* ---------- Public Pack API */

void openforge_packs_init(void)
{
	if (!pk_ensure_alloc())
		return;
	if (s_pk.initialized)
		return;
	pk_reset_state_keep_allocs();
	s_pk.initialized = 1;
	openforge_packs_scan(1);
}

void openforge_packs_scan(int force)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	if (!pk_ensure_alloc())
		return;
	if (!s_pk.initialized)
	{
		pk_reset_state_keep_allocs();
		s_pk.initialized = 1;
	}
	else if (!force)
	{
		return;
	}

	pk_ensure_dirs(NULL);
	pk_cache_load(NULL);
	s_pk.pack_count = 0;
	s_pk.entry_count = 0;

	{
		char const *sr = openforge_shared_root();
		char pat[540];
		int pass;
		for (pass = 0; pass < 2; pass++)
		{
			char const *base = (pass == 0) ? sr : "OpenForge";
			if (pass == 1 && _stricmp(sr, "OpenForge") == 0)
				continue;
			snprintf(pat, sizeof(pat), "%s\\packs\\*.ofpack", base);
			h = FindFirstFileA(pat, &fd);
			if (h != INVALID_HANDLE_VALUE)
			{
				do
				{
					if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
					{
						char full[540], err[128];
						snprintf(full, sizeof(full), "%s\\packs\\%s", base, fd.cFileName);
						pk_load_ofpack_internal(full, 2, NULL, err, sizeof(err));
					}
				} while (FindNextFileA(h, &fd));
				FindClose(h);
			}
		}
	}
	pk_scan_catalog_json();
}

int openforge_packs_install_file(char const *src_ofpack_path, char const *cache_dir_opt, char *err_buf, size_t err_sz)
{
	if (!pk_ensure_alloc())
		return 0;
	if (!s_pk.initialized)
	{
		pk_reset_state_keep_allocs();
		s_pk.initialized = 1;
		pk_cache_load(cache_dir_opt);
	}
	return pk_load_ofpack_internal(src_ofpack_path, 1, cache_dir_opt, err_buf, err_sz);
}

int openforge_packs_toggle_enabled(int pack_index)
{
	if (pack_index < 0 || pack_index >= s_pk.pack_count)
		return 0;
	s_pk.packs[pack_index].enabled = !s_pk.packs[pack_index].enabled;
	forge_runtime_reload_catalogs();
	return 1;
}

int openforge_packs_remove(int pack_index)
{
	if (pack_index < 0 || pack_index >= s_pk.pack_count)
		return 0;
	if (s_pk.packs[pack_index].file_path[0])
		remove(s_pk.packs[pack_index].file_path);
	openforge_packs_scan(1);
	forge_runtime_reload_catalogs();
	return 1;
}

int openforge_packs_count(void)
{
	if (!s_pk.initialized) openforge_packs_init();
	return s_pk.pack_count;
}

struct openforge_pack_info const *openforge_packs_get(int index)
{
	if (!s_pk.initialized) openforge_packs_init();
	if (index < 0 || index >= s_pk.pack_count) return NULL;
	return &s_pk.packs[index];
}

int openforge_packs_entry_count(void)
{
	if (!s_pk.initialized) openforge_packs_init();
	return s_pk.entry_count;
}

struct openforge_pack_entry const *openforge_packs_entry_get(int index)
{
	if (!s_pk.initialized) openforge_packs_init();
	if (!s_pk.entries || index < 0 || index >= s_pk.entry_count) return NULL;
	return &s_pk.entries[index];
}

struct openforge_pack_entry const *openforge_packs_find_entry(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!s_pk.initialized) openforge_packs_init();
	if (!s_pk.entries || !tag_path || !tag_path[0]) return NULL;
	for (i = 0; i < s_pk.entry_count; i++)
	{
		struct openforge_pack_entry const *e = &s_pk.entries[i];
		if (!e->active) continue;
		if (e->pack_index < 0 || e->pack_index >= s_pk.pack_count || !s_pk.packs[e->pack_index].enabled)
			continue;
		if ((group_tag == 0 || e->group_tag == group_tag) && _stricmp(e->tag_path, tag_path) == 0)
			return e;
	}
	return NULL;
}

int openforge_packs_catalog_count(void)
{
	if (!s_pk.initialized) openforge_packs_init();
	return s_pk.catalog_count;
}

struct openforge_catalog_pack const *openforge_packs_catalog_get(int index)
{
	if (!s_pk.initialized) openforge_packs_init();
	if (index < 0 || index >= s_pk.catalog_count) return NULL;
	return &s_pk.catalog[index];
}

void openforge_packs_get_stats(struct openforge_pack_vault_stats *out)
{
	int i;
	if (!out) return;
	if (!s_pk.initialized) openforge_packs_init();
	memset(out, 0, sizeof(*out));
	out->pack_count = s_pk.pack_count;
	out->total_entries = s_pk.entry_count;
	out->catalog_count = s_pk.catalog_count;
	out->unique_cache_chunks = s_pk.cache_rec_count;
	out->shared_pool_bytes = s_pk.shared_pool_bytes;
	out->manual_dedup_hits = s_pk.manual_dedup_hits;
	out->manual_bytes_saved = s_pk.manual_bytes_saved;
	for (i = 0; i < s_pk.pack_count; i++)
	{
		if (s_pk.packs[i].enabled) out->enabled_pack_count++;
		out->total_dedup_hits += s_pk.packs[i].dedup_hits;
		out->total_dedup_bytes_saved += s_pk.packs[i].dedup_bytes_saved;
		out->total_stock_skipped += s_pk.packs[i].stock_skipped;
		out->total_stock_bytes_saved += s_pk.packs[i].stock_bytes_saved;
	}
	out->total_dedup_hits += s_pk.manual_dedup_hits;
	out->total_dedup_bytes_saved += s_pk.manual_bytes_saved;
}

int openforge_packs_register_placed_variants(struct forge_scenario_edit_state const *edits)
{
	int32_t i;
	int registered = 0;
	if (!edits) return 0;
	if (!s_pk.initialized) openforge_packs_init();
	for (i = 0; i < edits->placed_object_count; i++)
	{
		struct forge_placed_object_entry const *po = &edits->placed_objects[i];
		struct openforge_pack_entry const *pe = openforge_packs_find_entry(0, po->tag_path);
		if (pe && (pe->flags & OF_PACK_ENTRY_FLAG_PLACEABLE) && pe->source_tag_path[0])
		{
			if (openforge_variants_find_by_name(pe->tag_path) < 0)
			{
				int v_idx = -1;
				if (openforge_variants_create_from_source(
						pe->tag_path,
						pe->group_tag,
						pe->source_tag_path,
						1,
						pe->scale,
						&v_idx) && v_idx >= 0)
				{
					struct openforge_variant_entry *v = openforge_variants_get_mut(v_idx);
					if (v)
					{
						v->health_mult = pe->health_mult;
						v->shield_mult = pe->shield_mult;
						v->speed_mult = pe->speed_mult;
						v->color_perm = (uint8_t)pe->color_perm;
						v->physics_mode = (uint8_t)pe->physics_mode;
					}
					registered++;
				}
			}
		}
	}
	return registered;
}

static void pk_sanitize_pack_slug(char const *src, char *dst, size_t cap)
{
	size_t i = 0, o = 0;
	if (!dst || cap == 0) return;
	dst[0] = '\0';
	if (!src || !src[0])
	{
		snprintf(dst, cap, "creator_custom_pack");
		return;
	}
	while (src[i] && o + 1 < cap)
	{
		unsigned char c = (unsigned char)src[i++];
		if (isalnum(c) || c == '_' || c == '-')
			dst[o++] = (char)tolower(c);
		else if ((c == ' ' || c == '.') && o > 0 && dst[o - 1] != '_')
			dst[o++] = '_';
	}
	while (o > 0 && (dst[o - 1] == '_' || dst[o - 1] == '-'))
		o--;
	if (o == 0)
		snprintf(dst, cap, "creator_custom_pack");
	else
		dst[o] = '\0';
}

int openforge_packs_export_selection(
	char const *pack_id_opt,
	char const *pack_name_opt,
	char const *author_opt,
	char *out_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz)
{
	char pid[64];
	char const *pname = (pack_name_opt && pack_name_opt[0]) ? pack_name_opt : "Creator Selection Pack";
	char const *pauth = (author_opt && author_opt[0]) ? author_opt : "OpenForge Creator";
	char manifest[512];
	uint32_t man_sz, chk_off, ent_off, blob_off, total_sz, ent_cnt = 1u;
	uint8_t *buf;
	struct sha256 sha;
	uint8_t digest[32];
	char payload_str[256];
	uint32_t payload_raw_sz, payload_crc;
	uint64_t payload_fnv;
	uint8_t *comp_buf = NULL;
	uint32_t comp_len = 0, comp_codec = OF_PACK_CODEC_ZLIB;
	uint32_t gtag = 'scen';
	char src_path[256] = "scenery\\rocks\\boulder_crouch\\boulder_crouch";
	char dst_vpath[256];
	char disp[64] = "Custom Exported Prop";
	float scale = 1.0f;
	FILE *f;
	char full_path[540];

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	pk_sanitize_pack_slug((pack_id_opt && pack_id_opt[0]) ? pack_id_opt : "creator_custom_pack", pid, sizeof(pid));
	pk_ensure_dirs(NULL);

	if (g_forge.grabbed_live_index >= 0 && g_forge.grabbed_live_index < g_forge.live_instance_count)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[g_forge.grabbed_live_index];
		if (inst->active && inst->tag_path[0])
		{
			gtag = inst->group_tag;
			snprintf(src_path, sizeof(src_path), "%s", inst->tag_path);
			snprintf(disp, sizeof(disp), "%s", inst->label[0] ? inst->label : inst->tag_path);
			scale = inst->scale > 0.05f ? inst->scale : 1.0f;
		}
	}
	else if (openforge_variants_count() > 0)
	{
		struct openforge_variant_entry const *v = openforge_variants_get(0);
		if (v && v->active)
		{
			gtag = v->source_group_tag;
			snprintf(src_path, sizeof(src_path), "%s", v->source_tag_path);
			snprintf(disp, sizeof(disp), "%s", v->name);
			scale = v->scale;
		}
	}

	snprintf(dst_vpath, sizeof(dst_vpath), "openforge\\packs\\%s\\%s", pid, disp);
	snprintf(manifest, sizeof(manifest),
		"id=%s\nname=%s\nversion=1.0.0\nauthor=%s\nlicense=MIT\ncategory=Custom\ndescription=Exported directly from OpenForge Creator\n",
		pid, pname, pauth);
	man_sz = (uint32_t)strlen(manifest);

	snprintf(payload_str, sizeof(payload_str), "OF_CREATOR_TAG|%08lX|%s|scale=%.3f\n",
		(unsigned long)gtag, src_path, scale);
	payload_raw_sz = (uint32_t)strlen(payload_str);
	payload_fnv = pk_fnv1a64((uint8_t const *)payload_str, payload_raw_sz);
	payload_crc = pk_crc32((uint8_t const *)payload_str, payload_raw_sz);

	if (!pk_compress_zlib_level((uint8_t const *)payload_str, payload_raw_sz, 9, &comp_buf, &comp_len, &comp_codec))
	{
		if (err_buf) snprintf(err_buf, err_sz, "zlib deflate failed");
		return 0;
	}

	chk_off = OF_PACK_HEADER_BYTES + ((man_sz + 3u) & ~3u);
	ent_off = chk_off + OF_PACK_CHUNK_DESC_BYTES;
	blob_off = ent_off + ent_cnt * OF_PACK_ENTRY_DESC_BYTES;
	total_sz = blob_off + comp_len;

	buf = (uint8_t *)calloc(1, total_sz);
	if (!buf)
	{
		free(comp_buf);
		return 0;
	}

	pk_w32(buf + 0, OF_PACK_MAGIC);
	pk_w32(buf + 4, OF_PACK_VERSION);
	pk_w32(buf + 8, 0u);
	pk_w32(buf + 12, OF_PACK_HEADER_BYTES);
	pk_w32(buf + 16, man_sz);
	pk_w32(buf + 20, chk_off);
	pk_w32(buf + 24, 1u);
	pk_w32(buf + 28, ent_off);
	pk_w32(buf + 32, ent_cnt);
	pk_w64(buf + 36, payload_raw_sz);
	pk_w64(buf + 44, (uint64_t)comp_len);
	memcpy(buf + OF_PACK_HEADER_BYTES, manifest, man_sz);

	pk_w64(buf + chk_off + 0, payload_fnv);
	pk_w32(buf + chk_off + 8, payload_crc);
	pk_w32(buf + chk_off + 12, payload_raw_sz);
	pk_w32(buf + chk_off + 16, comp_len);
	pk_w32(buf + chk_off + 20, comp_codec);
	pk_w64(buf + chk_off + 24, blob_off);

	pk_w32(buf + ent_off + 0x00u, gtag);
	pk_w32(buf + ent_off + 0x04u, 3u);
	snprintf((char *)(buf + ent_off + 0x08u), 256, "%s", dst_vpath);
	snprintf((char *)(buf + ent_off + 0x108u), 64, "%s", disp);
	snprintf((char *)(buf + ent_off + 0x148u), 64, "%s", "");
	snprintf((char *)(buf + ent_off + 0x188u), 256, "%s", src_path);
	pk_w32(buf + ent_off + 0x288u, 0u);
	pk_wf32(buf + ent_off + 0x28Cu, scale);
	pk_w16(buf + ent_off + 0x290u, 0u);
	pk_w16(buf + ent_off + 0x292u, 0u);
	pk_wf32(buf + ent_off + 0x294u, 1.0f);
	pk_wf32(buf + ent_off + 0x298u, 1.0f);
	pk_wf32(buf + ent_off + 0x29Cu, 1.0f);

	if (comp_len > 0 && comp_buf)
		memcpy(buf + blob_off, comp_buf, comp_len);
	free(comp_buf);

	sha256_begin(&sha);
	sha256_add(&sha, buf + OF_PACK_HEADER_BYTES, (int)(total_sz - OF_PACK_HEADER_BYTES));
	sha256_end(&sha, digest);
	memcpy(buf + 64u, digest, 32u);

	pk_ensure_dirs(NULL);
	snprintf(full_path, sizeof(full_path), "%s\\packs\\%s-v1.0.0.ofpack", openforge_shared_root(), pid);
	f = fopen(full_path, "wb");
	if (!f || fwrite(buf, 1, total_sz, f) != total_sz)
	{
		if (f) fclose(f);
		free(buf);
		if (err_buf) snprintf(err_buf, err_sz, "cannot write %s", full_path);
		return 0;
	}
	fclose(f);
	free(buf);

	if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", full_path);
	openforge_packs_scan(1);
	forge_runtime_reload_catalogs();
	openforge_faberlive_record_event("pack_built", pid, (int)ent_cnt);
	return 1;
}

/* ---------- Standalone Main-Menu Vault Modal UI */

void openforge_packs_enter(void)
{
	openforge_packs_scan(1);
	s_pk.ui_active = 1;
	s_pk_prev_inited = 0;
	openforge_hooks_poll_ui_wheel_and_rclick(NULL, NULL);
	s_pk.ui_tab = 0;
	s_pk.ui_scroll[0] = 0;
	s_pk.ui_scroll[1] = 0;
	s_pk.ui_scroll[2] = 0;
	ui_widgets_inhibit_processing(TRUE);
	snprintf(s_pk.status, sizeof(s_pk.status), "Pack Vault ready (%d packs, %lu unique chunks)",
		s_pk.pack_count, (unsigned long)s_pk.cache_rec_count);
}

void openforge_packs_exit(void)
{
	if (s_pk.ui_active)
	{
		s_pk.ui_active = 0;
		ui_widgets_inhibit_processing(FALSE);
	}
}

int openforge_packs_active(void)
{
	return s_pk.ui_active;
}

void openforge_packs_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back)
{
	int rows = 1;
	(void)left;
	(void)right;
	if (!s_pk.initialized) openforge_packs_init();
	if (back) { openforge_packs_exit(); return; }
	if (tab_prev) s_pk.ui_tab = (s_pk.ui_tab + 2) % 3;
	if (tab_next) s_pk.ui_tab = (s_pk.ui_tab + 1) % 3;

	if (s_pk.ui_tab == 0) rows = s_pk.pack_count > 0 ? s_pk.pack_count + 1 : 1;
	else if (s_pk.ui_tab == 1) rows = s_pk.catalog_count > 0 ? s_pk.catalog_count : 1;
	else rows = 2;

	if (s_pk.ui_row[s_pk.ui_tab] >= rows) s_pk.ui_row[s_pk.ui_tab] = rows - 1;
	if (up) s_pk.ui_row[s_pk.ui_tab] = (s_pk.ui_row[s_pk.ui_tab] + rows - 1) % rows;
	if (down) s_pk.ui_row[s_pk.ui_tab] = (s_pk.ui_row[s_pk.ui_tab] + 1) % rows;
	if (s_pk.ui_scroll[s_pk.ui_tab] > s_pk.ui_row[s_pk.ui_tab])
		s_pk.ui_scroll[s_pk.ui_tab] = s_pk.ui_row[s_pk.ui_tab];
	if (s_pk.ui_row[s_pk.ui_tab] >= s_pk.ui_scroll[s_pk.ui_tab] + OF_PANEL_MAX_VISIBLE_ROWS)
		s_pk.ui_scroll[s_pk.ui_tab] = s_pk.ui_row[s_pk.ui_tab] - OF_PANEL_MAX_VISIBLE_ROWS + 1;

	if (enter)
	{
		if (s_pk.ui_tab == 0)
		{
			if (s_pk.ui_row[0] < s_pk.pack_count)
			{
				openforge_packs_toggle_enabled(s_pk.ui_row[0]);
				snprintf(s_pk.status, sizeof(s_pk.status), "%s: %s",
					s_pk.packs[s_pk.ui_row[0]].name,
					s_pk.packs[s_pk.ui_row[0]].enabled ? "ENABLED" : "DISABLED");
			}
			else
			{
				openforge_packs_scan(1);
				snprintf(s_pk.status, sizeof(s_pk.status), "Rescanned %s\\packs (%d packs)", openforge_shared_root(), s_pk.pack_count);
			}
		}
		else if (s_pk.ui_tab == 1 && s_pk.ui_row[1] < s_pk.catalog_count)
		{
			struct openforge_catalog_pack const *c = &s_pk.catalog[s_pk.ui_row[1]];
			char path[600], err[128];
			if (!c->file_rel[0] || strpbrk(c->file_rel, "/\\:") != NULL || strstr(c->file_rel, "..") != NULL)
			{
				snprintf(s_pk.status, sizeof(s_pk.status), "Unsafe catalog path blocked");
				return;
			}
			snprintf(path, sizeof(path), "%s\\packs\\%s", openforge_shared_root(), c->file_rel);
			if (openforge_packs_install_file(path, NULL, err, sizeof(err)))
			{
				openforge_packs_scan(1);
				snprintf(s_pk.status, sizeof(s_pk.status), "Installed %s (%lu entries)", c->name, (unsigned long)c->entry_count);
			}
			else
			{
				snprintf(s_pk.status, sizeof(s_pk.status), "Catalog entry ready at %s (%s)", c->file_rel, err);
			}
		}
		else if (s_pk.ui_tab == 2)
		{
			if (s_pk.ui_row[2] == 0)
			{
				char outp[300], err[128];
				if (openforge_packs_export_selection("creator_pack", "Creator Custom Pack", "OpenForge", outp, sizeof(outp), err, sizeof(err)))
					snprintf(s_pk.status, sizeof(s_pk.status), "Exported %s", outp);
				else
					snprintf(s_pk.status, sizeof(s_pk.status), "Export failed: %s", err);
			}
			else
			{
				openforge_packs_scan(1);
				snprintf(s_pk.status, sizeof(s_pk.status), "Refreshed Pack Registry (%d packs)", s_pk.pack_count);
			}
		}
	}
}

void openforge_packs_update(float dt)
{
	static int pu, pd, pl, pr, pq, pe, pent, pesc;
	int cu, cd, cl, cr, cq, ce, cent, cesc;
	int wheel = 0, rclick = 0;
	(void)dt;
	if (!s_pk.ui_active) return;

	if (openforge_hooks_poll_ui_wheel_and_rclick(&wheel, &rclick))
	{
		if (rclick > 0)
		{
			openforge_packs_exit();
			return;
		}
		while (wheel > 0)
		{
			openforge_packs_input(1, 0, 0, 0, 0, 0, 0, 0);
			wheel--;
		}
		while (wheel < 0)
		{
			openforge_packs_input(0, 1, 0, 0, 0, 0, 0, 0);
			wheel++;
		}
	}

	cu = ((forge_key_state(VK_UP) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_UP);
	cd = ((forge_key_state(VK_DOWN) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_DOWN);
	cl = ((forge_key_state(VK_LEFT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_LEFT);
	cr = ((forge_key_state(VK_RIGHT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_RIGHT);
	cq = ((forge_key_state('Q') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_LB);
	ce = ((forge_key_state('E') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_RB);
	cent = ((forge_key_state(VK_RETURN) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_A);
	cesc = ((forge_key_state(VK_ESCAPE) & 0x8000) != 0) || ((forge_key_state(VK_BACK) & 0x8000) != 0) ||
		forge_gp_button_down(FORGE_GP_B);

	if (!s_pk_prev_inited)
	{
		pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce; pent = cent; pesc = cesc;
		s_pk_prev_inited = 1;
		return;
	}

	if ((cu && !pu) || (cd && !pd) || (cl && !pl) || (cr && !pr) ||
		(cq && !pq) || (ce && !pe) || (cent && !pent) || (cesc && !pesc))
	{
		openforge_packs_input(cu && !pu, cd && !pd, cl && !pl, cr && !pr, cq && !pq, ce && !pe, cent && !pent, cesc && !pesc);
	}
	pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce; pent = cent; pesc = cesc;
}

void openforge_packs_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	char const *tabs[3] = { "Installed (.ofpack)", "Catalog.json", "Creator Export" };
	char hdr_right[48], stats_line[160], trunc[160];
	int vis, rows;
	int *scroll;
	struct openforge_pack_vault_stats st;

	if (!s_pk.initialized) openforge_packs_init();
	openforge_packs_get_stats(&st);

	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_CENTER_BROWSER, 3, 0, 1, &lay);

	snprintf(hdr_right, sizeof(hdr_right), "%d Packs", s_pk.pack_count);
	of_panel_draw_frame(&lay, font_index,
		"COMMUNITY ASSET PACK VAULT", hdr_right,
		tabs, s_pk.ui_tab, s_pk.status,
		"[Q/E] Tab  [UP/DN] Select  [ENTER] Toggle/Install/Export  [ESC] Close");

	snprintf(stats_line, sizeof(stats_line),
		"Pool: %lu chunks (%llu KB)  |  Dedup: %lu hits (%llu KB)  |  Stock Skipped: %lu",
		(unsigned long)st.unique_cache_chunks,
		(unsigned long long)(st.shared_pool_bytes / 1024ULL),
		(unsigned long)st.total_dedup_hits,
		(unsigned long long)(st.total_dedup_bytes_saved / 1024ULL),
		(unsigned long)st.total_stock_skipped);
	of_panel_truncate_text(stats_line, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
	openforge_ui_draw_str_box(0, font_index,
		lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
		0, trunc, 0xFFB8E2FFu);

	rows = s_pk.ui_tab == 0 ? (s_pk.pack_count + 1) : (s_pk.ui_tab == 1 ? (s_pk.catalog_count > 0 ? s_pk.catalog_count : 1) : 2);
	scroll = &s_pk.ui_scroll[s_pk.ui_tab];
	if (*scroll > s_pk.ui_row[s_pk.ui_tab])
		*scroll = s_pk.ui_row[s_pk.ui_tab];
	if (s_pk.ui_row[s_pk.ui_tab] >= *scroll + lay.max_visible_rows)
		*scroll = s_pk.ui_row[s_pk.ui_tab] - lay.max_visible_rows + 1;
	if (*scroll < 0)
		*scroll = 0;

	for (vis = 0; vis < lay.max_visible_rows; vis++)
	{
		int row = *scroll + vis;
		int sel;
		uint32_t col;
		char lbl[96] = "", val[64] = "";

		if (row >= rows)
			break;
		sel = (row == s_pk.ui_row[s_pk.ui_tab]);
		col = sel ? 0xFFFFFFFFu : 0xFF9CD4FFu;

		if (s_pk.ui_tab == 0)
		{
			if (row < s_pk.pack_count)
			{
				struct openforge_pack_info const *p = &s_pk.packs[row];
				snprintf(lbl, sizeof(lbl), "%s (v%s)", p->name, p->version);
				snprintf(val, sizeof(val), "%s | %lu TAGS", p->enabled ? "ON" : "OFF", (unsigned long)p->entry_count);
			}
			else
			{
				snprintf(lbl, sizeof(lbl), "Rescan %s\\packs [ENTER]", openforge_shared_root());
				snprintf(val, sizeof(val), "%d PACKS", s_pk.pack_count);
			}
		}
		else if (s_pk.ui_tab == 1)
		{
			if (row < s_pk.catalog_count)
			{
				struct openforge_catalog_pack const *c = &s_pk.catalog[row];
				snprintf(lbl, sizeof(lbl), "%s (%s)", c->name, c->author[0] ? c->author : "Community");
				snprintf(val, sizeof(val), "%s", c->installed ? "INSTALLED" : "INSTALL [ENTER]");
			}
			else
			{
				snprintf(lbl, sizeof(lbl), "No Catalog Entries Found");
				snprintf(val, sizeof(val), "catalog.json");
			}
		}
		else
		{
			if (row == 0) { snprintf(lbl, sizeof(lbl), "Export Selection (.ofpack) [ENTER]"); snprintf(val, sizeof(val), "v%s", OPENFORGE_VERSION_STRING); }
			else { snprintf(lbl, sizeof(lbl), "Refresh Pack Registry [ENTER]"); snprintf(val, sizeof(val), "%d TAGS", st.total_entries); }
		}

		of_panel_draw_row(&lay, font_index, vis, sel, lbl, val, col);
	}
	of_panel_draw_scrollbar(&lay, rows, *scroll);
}
