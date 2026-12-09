/*
 * OPENFORGE_PACKS.H
 *
 * Phase 6: Content-Addressed Zstd Community Asset Pack (.ofpack) Store,
 * Shared Dedup Cache (shared.ofti / shared.oftp), Catalog Browser & Creator
 * Pack Exporter UI.
 */

#ifndef OPENFORGE_PACKS_H
#define OPENFORGE_PACKS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct forge_scenario_edit_state;

#define OF_PACK_MAGIC             0x4B50464FUL /* 'OFPK' LE */
#define OF_OFTI_MAGIC             0x4954464FUL /* 'OFTI' LE */
#define OF_OFTP_MAGIC             0x5054464FUL /* 'OFTP' LE */
#define OF_PACK_VERSION           1u
#define OF_PACK_HEADER_BYTES      96u
#define OF_PACK_CHUNK_DESC_BYTES  40u
#define OF_PACK_ENTRY_DESC_BYTES  688u

#define OF_PACK_CODEC_RAW         0u
#define OF_PACK_CODEC_ZSTD        1u
#define OF_PACK_CODEC_ZLIB        2u

#define OF_PACK_MAX_PACKS         64
#define OF_PACK_MAX_ENTRIES       2048
#define OF_PACK_MAX_CATALOG       64
#define OF_PACK_MAX_CACHE_RECORDS 16384

#define OF_PACK_ENTRY_FLAG_PLACEABLE  1u
#define OF_PACK_ENTRY_FLAG_VALIDATED  2u
#define OF_PACK_ENTRY_FLAG_SHARED_DEP 4u

struct openforge_dedup_report
{
	uint32_t root_tags_processed;
	uint32_t subtags_walked;
	uint32_t stock_xbox_skipped;
	uint32_t pool_dedup_hits;
	uint32_t unique_chunks_added;
	uint64_t raw_bytes_total;
	uint64_t stored_bytes_added;
	uint64_t bytes_saved_dedup;
	uint64_t bytes_saved_stock;
	uint32_t companion_tags_added;
};

struct openforge_pack_entry
{
	int active;
	int pack_index;
	uint32_t group_tag;
	uint32_t flags;
	char tag_path[256];
	char display_name[64];
	char source_map[64];
	char source_tag_path[256];
	uint32_t chunk_index;
	float scale;
	uint16_t color_perm;
	uint16_t physics_mode;
	float health_mult;
	float shield_mult;
	float speed_mult;
};

struct openforge_pack_info
{
	int active;
	int enabled;
	char id[64];
	char name[64];
	char version[32];
	char author[64];
	char license[32];
	char category[32];
	char description[160];
	char file_path[512];
	uint32_t chunk_count;
	uint32_t entry_count;
	uint32_t entry_start;
	uint64_t total_raw_bytes;
	uint64_t total_stored_bytes;
	uint32_t dedup_hits;
	uint64_t dedup_bytes_saved;
	uint32_t stock_skipped;
	uint64_t stock_bytes_saved;
	int sha256_valid;
};

struct openforge_catalog_pack
{
	int active;
	char id[64];
	char name[64];
	char version[32];
	char author[64];
	char category[32];
	char file_rel[160];
	char sha256[80];
	uint64_t size_bytes;
	uint32_t entry_count;
	int installed;
};

struct openforge_pack_vault_stats
{
	int pack_count;
	int enabled_pack_count;
	int total_entries;
	int catalog_count;
	uint32_t unique_cache_chunks;
	uint32_t total_dedup_hits;
	uint64_t total_dedup_bytes_saved;
	uint32_t total_stock_skipped;
	uint64_t total_stock_bytes_saved;
	uint32_t manual_dedup_hits;
	uint64_t manual_bytes_saved;
	uint64_t shared_pool_bytes;
};

/* Core pack manager lifecycle & Zstd/Zlib dedup cache */
void openforge_packs_init(void);
void openforge_packs_scan(int force);
int openforge_packs_install_file(char const *src_ofpack_path, char const *cache_dir_opt, char *err_buf, size_t err_sz);
int openforge_packs_toggle_enabled(int pack_index);
int openforge_packs_remove(int pack_index);

typedef void (*openforge_ingest_progress_fn)(int done, int total, char const *phase, void *user);

int openforge_shared_pool_ingest_raw(char const *cache_dir_opt, uint8_t const *raw_data, uint32_t raw_size, int *out_dedup_hit, uint32_t *out_comp_size);
int openforge_shared_pool_ingest_donor_tags(
	char const *source_file,
	uint32_t source_format,
	uint32_t const *group_tags,
	char const *const *tag_paths,
	int root_count,
	char const *cache_dir_opt,
	struct openforge_dedup_report *out_report);
int openforge_shared_pool_ingest_donor_tags_ex(
	char const *source_file,
	uint32_t source_format,
	uint32_t const *group_tags,
	char const *const *tag_paths,
	int root_count,
	char const *cache_dir_opt,
	struct openforge_dedup_report *out_report,
	openforge_ingest_progress_fn progress_cb,
	void *progress_user);
void openforge_shared_pool_flush(char const *cache_dir_opt);
char const *openforge_shared_root(void);

int openforge_packs_count(void);
struct openforge_pack_info const *openforge_packs_get(int index);
int openforge_packs_entry_count(void);
struct openforge_pack_entry const *openforge_packs_entry_get(int index);
struct openforge_pack_entry const *openforge_packs_find_entry(uint32_t group_tag, char const *tag_path);
int openforge_packs_catalog_count(void);
struct openforge_catalog_pack const *openforge_packs_catalog_get(int index);
void openforge_packs_get_stats(struct openforge_pack_vault_stats *out);

/* Registers placed [PACK] entries into openforge_variants before CE map bake */
int openforge_packs_register_placed_variants(struct forge_scenario_edit_state const *edits);

/* Creator Export Selection Wizard -> .ofpack in OpenForge/packs/ */
int openforge_packs_export_selection(
	char const *pack_id_opt,
	char const *pack_name_opt,
	char const *author_opt,
	char *out_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz);

/* Standalone / Main-Menu Vault Modal UI */
void openforge_packs_enter(void);
void openforge_packs_exit(void);
int openforge_packs_active(void);
void openforge_packs_update(float dt);
void openforge_packs_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_packs_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_PACKS_H */
