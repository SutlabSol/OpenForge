/*
 * OPENFORGE_PACKS.C
 *
 * Phase 6: Content-Addressed Zstd Community Asset Pack (.ofpack) Store,
 * Dedup Shared Pool (OpenForge/cache/shared.ofti + shared.oftp),
 * Palette/Baker Integration & Creator Export Wizard.
 */

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_variants.h"
#include "openforge_engine.h"
#include "openforge_ui_panels.h"
#include "openforge_packs.h"
#include "../../linux/game/mcc_sha256.h"
#include "zlib.h"

#include <ctype.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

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

	struct openforge_pack_entry entries[OF_PACK_MAX_ENTRIES];
	int entry_count;

	struct openforge_catalog_pack catalog[OF_PACK_MAX_CATALOG];
	int catalog_count;

	struct ofti_disk_rec cache_recs[OF_PACK_MAX_CACHE_RECORDS];
	uint32_t cache_rec_count;
	uint64_t shared_pool_bytes;
} s_pk;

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
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	b = (uint8_t *)malloc((size_t)sz);
	if (!b) { fclose(f); return 0; }
	if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
	fclose(f);
	*out_buf = b;
	*out_sz = (uint32_t)sz;
	return 1;
}

static void pk_ensure_dirs(char const *cache_dir_opt)
{
	if (cache_dir_opt && cache_dir_opt[0])
	{
		CreateDirectoryA(cache_dir_opt, NULL);
		return;
	}
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge\\packs", NULL);
	CreateDirectoryA("OpenForge\\cache", NULL);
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
	char const *dir = (cache_dir_opt && cache_dir_opt[0]) ? cache_dir_opt : "OpenForge\\cache";
	snprintf(out_ofti, sz1, "%s\\shared.ofti", dir);
	snprintf(out_oftp, sz2, "%s\\shared.oftp", dir);
}

static void pk_cache_load(char const *cache_dir_opt)
{
	char ofti_path[540], oftp_path[540];
	FILE *f;
	uint8_t hdr[16];
	uint32_t cnt, i;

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
}

static int pk_cache_save(char const *cache_dir_opt)
{
	char ofti_path[540], oftp_path[540], tmp[560];
	FILE *f;
	uint8_t hdr[16];
	uint32_t i;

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
	fwrite(hdr, 1, sizeof(hdr), f);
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
		fwrite(rec_buf, 1, sizeof(rec_buf), f);
	}
	fclose(f);
	remove(ofti_path);
	rename(tmp, ofti_path);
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
	uint32_t i;

	if (out_dedup_hit) *out_dedup_hit = 0;
	for (i = 0; i < s_pk.cache_rec_count; i++)
	{
		struct ofti_disk_rec *r = &s_pk.cache_recs[i];
		if (r->raw_size == raw_sz && r->fnv1a_64 == fnv && r->crc32 == crc)
		{
			r->ref_count++;
			if (out_dedup_hit) *out_dedup_hit = 1;
			return 1;
		}
	}

	if (s_pk.cache_rec_count >= OF_PACK_MAX_CACHE_RECORDS)
		return 0;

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
	if (comp_sz > 0 && comp_bytes)
		fwrite(comp_bytes, 1, comp_sz, fp);
	s_pk.shared_pool_bytes = write_off + comp_sz;
	fclose(fp);

	{
		struct ofti_disk_rec *nr = &s_pk.cache_recs[s_pk.cache_rec_count++];
		nr->fnv1a_64 = fnv;
		nr->crc32 = crc;
		nr->raw_size = raw_sz;
		nr->comp_size = comp_sz;
		nr->codec = codec;
		nr->offset_in_oftp = write_off;
		nr->ref_count = 1u;
	}
	return 1;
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
	if (raw_sz > 32u * 1024u * 1024u)
	{
		if (err_buf) snprintf(err_buf, err_sz, "chunk raw_size %lu exceeds 32 MB limit", (unsigned long)raw_sz);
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
		if (!openforge_zstd_decompress(comp, comp_sz, raw, raw_sz, &got) || got != raw_sz)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "Zstd chunk decompression failed");
			return 0;
		}
	}
	else if (codec == OF_PACK_CODEC_ZLIB)
	{
		z_stream z;
		int zrc;
		memset(&z, 0, sizeof(z));
		z.next_in = (Bytef *)comp;
		z.avail_in = (uInt)comp_sz;
		z.next_out = (Bytef *)raw;
		z.avail_out = (uInt)raw_sz;
		if (inflateInit(&z) != Z_OK)
		{
			free(raw);
			return 0;
		}
		zrc = inflate(&z, Z_FINISH);
		got = (size_t)z.total_out;
		inflateEnd(&z);
		if (zrc != Z_STREAM_END || got != raw_sz)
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
	struct mcc_sha256 sha;
	uint8_t digest[32];
	struct openforge_pack_info *pk;
	uint32_t i;
	int p_idx;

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
	if (man_off + man_sz > sz ||
		chk_off + chk_cnt * OF_PACK_CHUNK_DESC_BYTES > sz ||
		ent_off + ent_cnt * OF_PACK_ENTRY_DESC_BYTES > sz)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "truncated .ofpack tables");
		return 0;
	}

	mcc_sha256_begin(&sha);
	mcc_sha256_add(&sha, raw + OF_PACK_HEADER_BYTES, (int)(sz - OF_PACK_HEADER_BYTES));
	mcc_sha256_end(&sha, digest);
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
	pk->entry_count = ent_cnt;
	pk->entry_start = (uint32_t)s_pk.entry_count;
	pk->total_raw_bytes = pk_r64(raw + 36u);
	pk->total_stored_bytes = pk_r64(raw + 44u);
	pk_parse_manifest_kv((char const *)(raw + man_off), man_sz, pk);
	if (!pk->name[0]) snprintf(pk->name, sizeof(pk->name), "%s", pk->id[0] ? pk->id : "Community Pack");
	if (!pk->version[0]) snprintf(pk->version, sizeof(pk->version), "1.0.0");

	/* Validate & optionally deduplicate chunks into shared.ofti / shared.oftp */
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

		if (doff + comp_sz > sz)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "chunk #%lu out of bounds", (unsigned long)i);
			return 0;
		}
		if (ingest_to_cache)
		{
			if (!pk_verify_chunk_payload(fnv, crc, raw_sz, codec, raw + doff, comp_sz, err_buf, err_sz))
			{
				free(raw);
				return 0;
			}
			pk_cache_ingest_chunk(cache_dir_opt, fnv, crc, raw_sz, comp_sz, codec, raw + doff, &hit);
			if (hit)
			{
				pk->dedup_hits++;
				pk->dedup_bytes_saved += comp_sz;
			}
		}
		else
		{
			uint32_t k;
			for (k = 0; k < s_pk.cache_rec_count; k++)
			{
				if (s_pk.cache_recs[k].raw_size == raw_sz &&
					s_pk.cache_recs[k].fnv1a_64 == fnv &&
					s_pk.cache_recs[k].crc32 == crc)
				{
					if (s_pk.cache_recs[k].ref_count > 1u)
					{
						pk->dedup_hits++;
						pk->dedup_bytes_saved += comp_sz;
					}
					break;
				}
			}
		}
	}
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
		snprintf(e->tag_path, sizeof(e->tag_path), "%s", (char const *)(ed + 0x08u));
		snprintf(e->display_name, sizeof(e->display_name), "%s", (char const *)(ed + 0x108u));
		snprintf(e->source_map, sizeof(e->source_map), "%s", (char const *)(ed + 0x148u));
		snprintf(e->source_tag_path, sizeof(e->source_tag_path), "%s", (char const *)(ed + 0x188u));
		e->chunk_index = pk_r32(ed + 0x288u);
		e->scale = pk_rf32(ed + 0x28Cu);
		if (e->scale < 0.05f || e->scale > 10.0f) e->scale = 1.0f;
		e->color_perm = pk_r16(ed + 0x290u);
		e->physics_mode = pk_r16(ed + 0x292u);
		e->health_mult = pk_rf32(ed + 0x294u);
		if (e->health_mult <= 0.0f) e->health_mult = 1.0f;
		e->shield_mult = pk_rf32(ed + 0x298u);
		if (e->shield_mult <= 0.0f) e->shield_mult = 1.0f;
		e->speed_mult = pk_rf32(ed + 0x29Cu);
		if (e->speed_mult <= 0.0f) e->speed_mult = 1.0f;
	}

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
	if (s_pk.initialized)
		return;
	memset(&s_pk, 0, sizeof(s_pk));
	s_pk.initialized = 1;
	openforge_packs_scan(1);
}

void openforge_packs_scan(int force)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	if (!s_pk.initialized)
	{
		memset(&s_pk, 0, sizeof(s_pk));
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

	h = FindFirstFileA("OpenForge\\packs\\*.ofpack", &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			{
				char full[540], err[128];
				snprintf(full, sizeof(full), "OpenForge\\packs\\%s", fd.cFileName);
				pk_load_ofpack_internal(full, 1, NULL, err, sizeof(err));
			}
		} while (FindNextFileA(h, &fd));
		CloseHandle(h);
	}
	pk_scan_catalog_json();
}

int openforge_packs_install_file(char const *src_ofpack_path, char const *cache_dir_opt, char *err_buf, size_t err_sz)
{
	if (!s_pk.initialized)
	{
		memset(&s_pk, 0, sizeof(s_pk));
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
	if (index < 0 || index >= s_pk.entry_count) return NULL;
	return &s_pk.entries[index];
}

struct openforge_pack_entry const *openforge_packs_find_entry(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!s_pk.initialized) openforge_packs_init();
	if (!tag_path || !tag_path[0]) return NULL;
	for (i = 0; i < s_pk.entry_count; i++)
	{
		struct openforge_pack_entry const *e = &s_pk.entries[i];
		if (!e->active) continue;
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
	for (i = 0; i < s_pk.pack_count; i++)
	{
		if (s_pk.packs[i].enabled) out->enabled_pack_count++;
		out->total_dedup_hits += s_pk.packs[i].dedup_hits;
		out->total_dedup_bytes_saved += s_pk.packs[i].dedup_bytes_saved;
	}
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
		if (pe && pe->source_tag_path[0])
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

int openforge_packs_export_selection(
	char const *pack_id_opt,
	char const *pack_name_opt,
	char const *author_opt,
	char *out_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz)
{
	char const *pid = (pack_id_opt && pack_id_opt[0]) ? pack_id_opt : "creator_custom_pack";
	char const *pname = (pack_name_opt && pack_name_opt[0]) ? pack_name_opt : "Creator Selection Pack";
	char const *pauth = (author_opt && author_opt[0]) ? author_opt : "OpenForge Creator";
	char manifest[512];
	uint32_t man_sz, chk_off, ent_off, blob_off, total_sz, ent_cnt = 1u;
	uint8_t *buf;
	struct mcc_sha256 sha;
	uint8_t digest[32];
	char payload_str[256];
	uint32_t payload_raw_sz, payload_crc;
	uint64_t payload_fnv;
	uint8_t comp_buf[512];
	uLongf comp_len = sizeof(comp_buf);
	uint32_t gtag = 'scen';
	char src_path[256] = "scenery\\rocks\\boulder_crouch\\boulder_crouch";
	char dst_vpath[256];
	char disp[64] = "Custom Exported Prop";
	float scale = 1.0f;
	FILE *f;
	char full_path[540];

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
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
	{
		z_stream z;
		int zrc;
		memset(&z, 0, sizeof(z));
		if (deflateInit(&z, Z_DEFAULT_COMPRESSION) != Z_OK)
		{
			if (err_buf) snprintf(err_buf, err_sz, "zlib deflateInit failed");
			return 0;
		}
		z.next_in = (Bytef *)payload_str;
		z.avail_in = (uInt)payload_raw_sz;
		z.next_out = (Bytef *)comp_buf;
		z.avail_out = (uInt)sizeof(comp_buf);
		zrc = deflate(&z, Z_FINISH);
		comp_len = (uLongf)z.total_out;
		deflateEnd(&z);
		if (zrc != Z_STREAM_END)
		{
			if (err_buf) snprintf(err_buf, err_sz, "zlib deflate failed");
			return 0;
		}
	}

	chk_off = OF_PACK_HEADER_BYTES + ((man_sz + 3u) & ~3u);
	ent_off = chk_off + OF_PACK_CHUNK_DESC_BYTES;
	blob_off = ent_off + ent_cnt * OF_PACK_ENTRY_DESC_BYTES;
	total_sz = blob_off + (uint32_t)comp_len;

	buf = (uint8_t *)calloc(1, total_sz);
	if (!buf) return 0;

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
	pk_w32(buf + chk_off + 16, (uint32_t)comp_len);
	pk_w32(buf + chk_off + 20, OF_PACK_CODEC_ZLIB);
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

	memcpy(buf + blob_off, comp_buf, (size_t)comp_len);

	mcc_sha256_begin(&sha);
	mcc_sha256_add(&sha, buf + OF_PACK_HEADER_BYTES, (int)(total_sz - OF_PACK_HEADER_BYTES));
	mcc_sha256_end(&sha, digest);
	memcpy(buf + 64u, digest, 32u);

	snprintf(full_path, sizeof(full_path), "OpenForge\\packs\\%s-v1.0.0.ofpack", pid);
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
	return 1;
}

/* ---------- Standalone Main-Menu Vault Modal UI */

void openforge_packs_enter(void)
{
	openforge_packs_scan(1);
	s_pk.ui_active = 1;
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
				snprintf(s_pk.status, sizeof(s_pk.status), "Rescanned OpenForge\\packs (%d packs)", s_pk.pack_count);
			}
		}
		else if (s_pk.ui_tab == 1 && s_pk.ui_row[1] < s_pk.catalog_count)
		{
			struct openforge_catalog_pack const *c = &s_pk.catalog[s_pk.ui_row[1]];
			char path[300], err[128];
			snprintf(path, sizeof(path), "OpenForge\\packs\\%s", c->file_rel);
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
	(void)dt;
	if (!s_pk.ui_active) return;
	cu = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
	cd = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
	cl = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
	cr = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
	cq = (GetAsyncKeyState('Q') & 0x8000) != 0;
	ce = (GetAsyncKeyState('E') & 0x8000) != 0;
	cent = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
	cesc = ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) || ((GetAsyncKeyState(VK_BACK) & 0x8000) != 0);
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
	int i, vis, rows;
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
		"Dedup Pool: %lu chunks (%llu KB)  |  Dedup Saved: %lu hits (%llu B)",
		(unsigned long)st.unique_cache_chunks,
		(unsigned long long)(st.shared_pool_bytes / 1024ULL),
		(unsigned long)st.total_dedup_hits,
		(unsigned long long)st.total_dedup_bytes_saved);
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
				snprintf(lbl, sizeof(lbl), "Rescan OpenForge\\packs [ENTER]");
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
