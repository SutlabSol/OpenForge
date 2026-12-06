/*
 * OPENFORGE_BLAM_LOADER.H
 *
 * Recursive HEK Loose Tag ('blam') Importer & Scanner for OpenForge.
 * Scans OpenForge/tags/ and tags/, validates 64-byte big-endian 'blam' headers,
 * performs compiler-accurate struct endian conversion using openforge_blam_endian.inl,
 * resolves transitive tag dependencies, and supports both runtime fault-in and
 * CE v609 baking.
 */

#ifndef OPENFORGE_BLAM_LOADER_H
#define OPENFORGE_BLAM_LOADER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_BLAM_MAX_ENTRIES 1024

struct openforge_blam_entry
{
	uint32_t group_tag;
	char tag_path[256];
	char file_path[512];
};

struct forge_byte_buf;

/* Optional extra directory root (used by CLI tests cleanly without polluting workspace) */
void openforge_blam_set_extra_dir(char const *dir_or_null);

/* Recursive folder scan over OpenForge/tags/ and tags/ */
int openforge_blam_scan_folders(void);
int openforge_blam_entry_count(void);
struct openforge_blam_entry const *openforge_blam_entry_get(int index);
struct openforge_blam_entry const *openforge_blam_find(uint32_t group_tag, char const *tag_path);
int openforge_blam_is_placeable_group(uint32_t group_tag);
uint8_t openforge_blam_category_for_group(uint32_t group_tag);

struct openforge_blam_ptr_fixup
{
	uint32_t field_rel; /* Offset inside out_linear_buf of count/size/ptr struct */
	uint32_t target_rel; /* Target relative offset inside out_linear_buf (or 0xFFFFFFFF if none) */
	uint8_t kind; /* 0 = tag_block, 1 = tag_data, 2 = tag_reference_path */
};

struct openforge_blam_ref_fixup
{
	uint32_t field_rel; /* Offset inside out_linear_buf of 16B tag_reference */
	uint32_t group_tag;
	char target_path[256];
};

struct openforge_blam_parsed
{
	uint32_t group_tag;
	uint8_t *linear_buf;
	uint32_t linear_size;
	struct openforge_blam_ptr_fixup *ptr_fixups;
	int ptr_fixup_count;
	struct openforge_blam_ref_fixup *ref_fixups;
	int ref_fixup_count;
};

void openforge_blam_parsed_free(struct openforge_blam_parsed *p);

/* Bounds-checked parser for a single big-endian 'blam' loose tag file */
int openforge_blam_parse_file(
	char const *file_path,
	struct openforge_blam_parsed *out_parsed,
	char *err,
	size_t err_cap);

/* Runtime fault-in into global_tag_instances (called by forge_resolve_engine_tag fallback) */
long openforge_blam_load_runtime_tag(
	uint32_t group_tag,
	char const *tag_path,
	uint32_t *out_actual_group);

/* Bake telemetry & deduplication counters */
struct openforge_blam_bake_stats
{
	int stock_dedup_hits;
	int blam_baked_new;
	uint32_t media_bytes_spliced;
	int snd_spliced;
	int bitm_spliced;
	int mod2_spliced;
};

void openforge_blam_reset_bake_stats(void);
struct openforge_blam_bake_stats const *openforge_blam_get_bake_stats(void);

/* Bake a loose 'blam' tag + transitive custom deps into a CE v609 cache buffer */
int32_t openforge_blam_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path);

void openforge_blam_reset_runtime_cache(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_BLAM_LOADER_H */
