/*
 * OPENFORGE_PREFLIGHT.H
 *
 * Vanilla OpenCE Compatibility Preflight Audit, One-Click
 * Campaign ZIP Packager, and Unified [U] Studio Modal
 * (Asset Packs, Symmetry & Prefabs, Scatter Brush, Preflight & Campaign ZIP).
 */

#ifndef OPENFORGE_PREFLIGHT_H
#define OPENFORGE_PREFLIGHT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_PREFLIGHT_MAX_CHECKS 32

enum openforge_preflight_status
{
	OF_CHECK_PASS = 0,
	OF_CHECK_WARN = 1,
	OF_CHECK_FAIL = 2
};

enum openforge_preflight_action
{
	OF_PF_ACT_NONE = 0,
	OF_PF_ACT_JUMP_POS = 1,
	OF_PF_ACT_AUTO_IMPORT_TAG = 2
};

struct openforge_preflight_check
{
	int status;
	char label[48];
	char detail[128];
	int action_kind;
	float jump_pos[3];
	uint32_t target_group_tag;
	char target_tag_path[256];
	char target_source_map[128];
	int32_t target_id;
};

struct openforge_preflight_report
{
	int check_count;
	int pass_count;
	int warn_count;
	int fail_count;
	struct openforge_preflight_check checks[OF_PREFLIGHT_MAX_CHECKS];
};

void openforge_preflight_run(
	uint8_t const *optional_ce_buf,
	uint32_t optional_ce_size,
	struct openforge_preflight_report *out);

int openforge_preflight_package_campaign_zip(
	char const *bundle_name_opt,
	char const *const *map_paths_opt,
	int map_count_opt,
	int include_ui_map,
	char *out_zip_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz);

/* Unified [U] Studio Modal */
void openforge_phase6_studio_open(void);
void openforge_phase6_studio_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_phase6_studio_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_PREFLIGHT_H */
