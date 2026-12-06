/*
OPENFORGE_BAKER.H

Format-preserving vanilla map baker & budget telemetry for OpenForge:
- Xbox v5 (maps/<name>.map) -> self-contained CE v609 (zero external resource maps, zero FLG1 trailer)
- CE v609 (custom_maps/<name>.map) -> CE v609 (zero FLG1 trailer)
- MCC v13 (mcc_maps/<name>.map) -> MCC v13 (64 MB budget preserved)
- Duplicate & Rename Variant native tag cloning + atomic .tmp / .bak1..3 swap
- Companion .ofproj metadata & CLI --openforge-bake-test verifier
*/

#ifndef OPENFORGE_BAKER_H
#define OPENFORGE_BAKER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct forge_scenario_edit_state;

#define OPENFORGE_CE_TAG_BUDGET_BYTES  0x01700000UL /* 23.0 MB */
#define OPENFORGE_MCC_TAG_BUDGET_BYTES 0x04000000UL /* 64.0 MB */

struct openforge_budget_info
{
	uint32_t tag_used_bytes;
	uint32_t tag_limit_bytes;
	int32_t placed_objects;
	int32_t variant_count;
	int32_t hs_nodes;
	int is_mcc;
	char format_label[32];
};

void openforge_baker_get_budget(struct openforge_budget_info *out);

/* Clones active openforge_variants entries natively into an open CE v609 map buffer
   and resolves placed object paths matching "openforge\\variants\\*" or variant name. */
int openforge_baker_apply_variants_to_ce(
	uint8_t **io_ce_buf,
	uint32_t *io_ce_size,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct forge_scenario_edit_state *io_edits_copy,
	int32_t *out_variants_baked);

/* Core CE-buffer baker exposed by openforge_cache_builder.c (no duplicate logic). */
int openforge_ce_bake_from_buffer(
	uint8_t const *ce_base_data,
	uint32_t ce_base_size,
	char const *base_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	int append_flg1_trailer,
	uint8_t **out_ce_buf,
	uint32_t *out_ce_size);

/* Format-preserving bake entry point:
   Detects Xbox v5, CE v609, or MCC v13 from src_map_path, applies edits & variants,
   runs pre-flight validation, atomically writes dst_map_path with .bak1..3 rotation,
   and writes companion .ofproj when write_ofproj != 0. */
int openforge_baker_bake_file(
	char const *src_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	char const *dst_map_path,
	int write_ofproj,
	char *err_buf,
	size_t err_buf_sz);

int openforge_baker_write_ofproj_path(
	char const *proj_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits);

int openforge_baker_load_ofproj_studio_state(char const *proj_path);

/* Rolling 3-slot autosave helpers */
int openforge_baker_write_autosave_slot(
	int slot,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits);
int openforge_baker_load_autosave_slot(int slot, char *out_map_buf, size_t out_map_sz);
int openforge_baker_autosave_find_latest(char *out_path, size_t out_sz, char *out_map, size_t out_map_sz, int *out_slot);
void openforge_baker_autosave_set_lock(int active, char const *map_name);
int openforge_baker_autosave_is_dirty_lock(char *out_map, size_t out_map_sz);

char const *openforge_baker_last_error(void);

/* Handles --openforge-bake-test <src_map> <dst_map> before engine startup.
   Returns 1 if handled (process exits cleanly via exit()), 0 otherwise. */
int openforge_baker_cli_maybe_run(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_BAKER_H */
