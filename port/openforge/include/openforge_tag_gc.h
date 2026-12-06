/*
 * OPENFORGE_TAG_GC.H
 *
 * Schema-driven Tag Addition, Swapping & Safe Deletion with 3-Tier Exclusive
 * Dependency Garbage Collection for Halo 1 (CE v609 & MCC v13).
 *
 * - Never shrinks/reorders the Tag Index Array on delete (preserves all TagIDs).
 * - Tombstones deleted entries in-place with unique, non-overlapping 68B 'wind' slots.
 * - Executes Tier 1 (raw bitm/snd! media cut), Tier 2 (4B-aligned tag data compaction
 *   + all-6 pointer site rebasing), and Tier 3 (mod2 vertex/triangle pool repack).
 * - Enforces Tag Space + Largest BSP ceiling and IEEE 802.3 CRC32 finalization.
 */

#ifndef OPENFORGE_TAG_GC_H
#define OPENFORGE_TAG_GC_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_TAG_GC_MAX_PENDING 128
#define OPENFORGE_TAG_GC_MAX_PROTECTED 64

struct openforge_tag_gc_protect
{
	int active;
	uint32_t group_tag; /* 0 = any group */
	char pattern[256];  /* exact tag_path or prefix ending with '*' */
};

enum openforge_tag_gc_op_kind
{
	OF_TAG_OP_NONE = 0,
	OF_TAG_OP_DELETE = 1,
	OF_TAG_OP_SWAP = 2,
	OF_TAG_OP_REASSIGN_START = 3
};

struct openforge_tag_gc_op
{
	int active;
	int kind; /* enum openforge_tag_gc_op_kind */
	uint32_t group_tag;
	char target_path[256];
	char replace_path[256];
	char replace_source_map[512];
	int auto_purge_old;
};

#define OF_TAG_GC_MAX_PREVIEW_ITEMS 24

struct openforge_tag_gc_item
{
	uint32_t group_tag;
	char tag_path[128];
	char keeper_path[96];
	uint32_t reclaim_bytes;
};

struct openforge_tag_gc_impact
{
	int valid;
	int total_exclusive_tags;
	int count_mod2;
	int count_bitm;
	int count_snd;
	int count_antr;
	int count_other;
	int shared_tags_kept;
	int protected_kept_count;
	int script_warning_count;
	int used_by_starting_equip;
	int used_by_matg;
	int used_by_placements;
	uint32_t reclaim_raw_bytes;
	uint32_t reclaim_tag_bytes;
	uint32_t reclaim_model_bytes;
	uint32_t reclaim_bitm_bytes;
	uint32_t reclaim_snd_bytes;
	uint32_t reclaim_antr_bytes;
	uint32_t map_tag_data_used_bytes;
	uint32_t map_largest_bsp_bytes;
	uint32_t map_tag_space_limit_bytes;
	int excl_preview_count;
	struct openforge_tag_gc_item excl_preview[OF_TAG_GC_MAX_PREVIEW_ITEMS];
	int kept_preview_count;
	struct openforge_tag_gc_item kept_preview[OF_TAG_GC_MAX_PREVIEW_ITEMS];
};

struct forge_byte_buf;

/* Queued non-destructive project operations */
void openforge_tag_gc_reset(void);
int openforge_tag_gc_queue_delete(uint32_t group_tag, char const *tag_path);
int openforge_tag_gc_queue_swap(
	uint32_t group_tag,
	char const *old_path,
	char const *new_path,
	char const *source_map_or_null,
	int auto_purge_old);
int openforge_tag_gc_queue_reassign_start_weapon(
	uint32_t group_tag,
	char const *old_path,
	char const *new_weap_path);
int openforge_tag_gc_unqueue_target(uint32_t group_tag, char const *tag_path);
int openforge_tag_gc_undo_last(void);
int openforge_tag_gc_op_count(void);
struct openforge_tag_gc_op const *openforge_tag_gc_op_get(int index);
int openforge_tag_gc_is_deleted(uint32_t group_tag, char const *tag_path);
char const *openforge_tag_gc_swap_target(uint32_t group_tag, char const *tag_path);

/* Protected-tag allowlist (.ofproj TAG_PROTECT|) */
int openforge_tag_gc_protect_add(uint32_t group_tag, char const *pattern);
int openforge_tag_gc_protect_remove(uint32_t group_tag, char const *pattern);
int openforge_tag_gc_protect_toggle(uint32_t group_tag, char const *pattern);
int openforge_tag_gc_is_protected(uint32_t group_tag, char const *tag_path);
int openforge_tag_gc_protect_find_match(uint32_t group_tag, char const *tag_path, char *out_pat, size_t out_sz);
int openforge_tag_gc_protect_count(void);
struct openforge_tag_gc_protect const *openforge_tag_gc_protect_get(int index);

/* Export dry-run GC budget & reference impact manifest (JSON or CSV) */
int openforge_tag_gc_export_report_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t const *root_indices,
	int root_count,
	char const *out_path,
	int format_json,
	char *err,
	size_t err_cap);
int openforge_tag_gc_export_live_report(
	char const *out_path,
	int format_json,
	char *err,
	size_t err_cap);

/* .ofproj persistence */
void openforge_tag_gc_write_ofproj(FILE *f);
int openforge_tag_gc_parse_ofproj_line(char const *line);

/* Exclusive dependency closure + space impact analysis (read-only) */
int openforge_tag_gc_analyze_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t target_tag_index,
	struct openforge_tag_gc_impact *out_impact,
	uint16_t *out_exclusive_indices,
	int max_exclusive_indices);

int openforge_tag_gc_analyze_roots_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	int32_t const *root_indices,
	int root_count,
	struct openforge_tag_gc_impact *out_impact,
	uint16_t *out_exclusive_indices,
	int max_exclusive_indices);

struct openforge_live_map_tag
{
	uint32_t group_tag;
	uint32_t tag_id;
	char tag_path[256];
};

int openforge_tag_gc_analyze_live(
	uint32_t group_tag,
	char const *tag_path,
	struct openforge_tag_gc_impact *out_impact);

int openforge_tag_gc_analyze_queued_live(
	struct openforge_tag_gc_impact *out_impact);

int openforge_tag_gc_find_orphans_buffer(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint16_t *out_orphan_indices,
	int max_orphans);

int openforge_tag_gc_live_orphans(
	struct openforge_live_map_tag *out_items,
	int max_items);

int openforge_tag_gc_live_list(
	struct openforge_live_map_tag *out_items,
	int max_items,
	char *out_source_file,
	size_t src_cap,
	uint32_t *out_source_fmt);

int openforge_tag_gc_live_budget(
	uint32_t *out_used_bytes,
	uint32_t *out_bsp_bytes,
	uint32_t *out_limit_bytes,
	int *out_live_tags,
	int *out_tombstones);

void openforge_tag_gc_invalidate_live_cache(void);

/* Execute full Tier 1 + Tier 2 + Tier 3 safe deletion & compaction on a CE v609 or MCC v13 buffer */
int openforge_tag_gc_delete_from_buffer(
	uint8_t **io_buf,
	uint32_t *io_size,
	uint32_t *io_tag_data_offset,
	int32_t const *root_indices,
	int root_count,
	struct openforge_tag_gc_impact *out_stats,
	char *err,
	size_t err_cap);

/* Remap all references map-wide from old_tag_index -> new_tag_index (for safe SWAP) */
int openforge_tag_gc_remap_refs_in_buffer(
	uint8_t *map_buf,
	uint32_t map_size,
	int32_t old_tag_index,
	int32_t new_tag_index);

/* Apply queued swaps/deletes (and optional extra replaced sky tag paths) onto an open CE bake buffer */
int openforge_tag_gc_apply_queued_to_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	char const *extra_purge_sky_path,
	char *err,
	size_t err_cap);

/* Apply queued swaps/deletes onto an MCC v13 map buffer (preserves split-BSP [extVtx][bspTag] & MCC CRC32) */
int openforge_tag_gc_apply_queued_to_mcc(
	uint8_t **io_buf,
	uint32_t *io_size,
	char *err,
	size_t err_cap);

/* Strict 10-invariant post-edit map verifier (CE v609 & MCC v13) */
int openforge_tag_gc_verify_invariants(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint32_t expected_tag_count,
	int32_t const *expected_tombstones,
	int expected_tombstone_count,
	char *err,
	size_t err_cap);

/* Recompute & write IEEE 802.3 CRC32 (header+0x64) for CE v609 & MCC v13 */
int openforge_tag_gc_update_crc32_in_buffer(
	uint8_t *map_buf,
	uint32_t map_size);

/* CLI self-test: --openforge-tag-gc-test <bloodgulch_map> <a10_map> <out_map> */
int openforge_tag_gc_run_self_test(
	char const *bloodgulch_path,
	char const *a10_path,
	char const *out_map_path,
	char *err,
	size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_TAG_GC_H */
