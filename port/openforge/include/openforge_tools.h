/*
 * OPENFORGE_TOOLS.H
 *
 * Phase 6: Symmetry Mode (Mirror X / Mirror Y / Radial 180 + Team Flip),
 * Multi-Select & Reusable Rigid Prefabs (.oftpl), and Terrain-Conform
 * Procedural Scatter Brush.
 */

#ifndef OPENFORGE_TOOLS_H
#define OPENFORGE_TOOLS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_TOOLS_MAX_MULTISELECT 64
#define OF_TOOLS_MAX_PREFAB_ITEMS 64
#define OF_TOOLS_MAX_PREFABS 32

enum openforge_symmetry_mode
{
	OF_SYM_OFF = 0,
	OF_SYM_MIRROR_X,
	OF_SYM_MIRROR_Y,
	OF_SYM_RADIAL_180,
	OF_SYM_COUNT
};

struct openforge_sym_transform
{
	float x, y, z;
	float yaw, pitch, roll;
	int16_t team;
};

struct openforge_prefab_item
{
	uint32_t group_tag;
	char tag_path[256];
	float dx, dy, dz;
	float yaw, pitch, roll;
	float scale;
	int16_t team;
};

struct openforge_prefab
{
	int active;
	char name[64];
	char file_path[512];
	int item_count;
	struct openforge_prefab_item items[OF_TOOLS_MAX_PREFAB_ITEMS];
};

struct openforge_tools_state
{
	int sym_mode;
	float sym_pivot[3];
	int sym_flip_teams;
	int mirror_count_session;

	int32_t selected[OF_TOOLS_MAX_MULTISELECT];
	int selected_count;

	int scatter_conform;
	int scatter_rand_yaw;
	float scatter_radius;
	int scatter_count;
	float scatter_scale_min;
	float scatter_scale_max;
	uint32_t scatter_seed;
};

struct openforge_tools_state *openforge_tools_get_mut(void);
struct openforge_tools_state const *openforge_tools_get(void);
void openforge_tools_reset(void);

/* Symmetry */
char const *openforge_tools_sym_name(int mode);
int openforge_tools_cycle_symmetry(void);
void openforge_tools_set_pivot_here(void);
void openforge_tools_reset_pivot(void);
void openforge_tools_compute_mirror(
	int sym_mode,
	float const pivot[3],
	int flip_teams,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int16_t team,
	struct openforge_sym_transform *out);
void openforge_tools_on_object_placed(int32_t live_idx);

/* Multi-select */
void openforge_tools_multiselect_clear(void);
int openforge_tools_multiselect_contains(int32_t live_idx);
int openforge_tools_multiselect_toggle(int32_t live_idx);
int openforge_tools_multiselect_count(void);
int openforge_tools_multiselect_move_group(float dx, float dy, float dz, float dyaw);
int openforge_tools_multiselect_delete_group(void);
int openforge_tools_multiselect_bounds(float out_min[3], float out_max[3], float out_center[3]);
int openforge_tools_multiselect_duplicate_group(float dx, float dy, float dz);

/* Prefab Ghost Wireframe Preview */
void openforge_tools_prefab_ghost_set(int prefab_index);
int openforge_tools_prefab_ghost_index(void);
void openforge_tools_prefab_ghost_set_yaw(float yaw);
float openforge_tools_prefab_ghost_yaw(void);
int openforge_tools_prefab_ghost_stamp_at(float ox, float oy, float oz);

/* Prefabs (.oftpl) */
void openforge_tools_scan_prefabs(void);
int openforge_tools_prefab_count(void);
struct openforge_prefab const *openforge_tools_prefab_get(int index);
int openforge_tools_save_prefab_to_file(
	char const *prefab_name,
	char const *dst_file_opt,
	struct openforge_prefab_item const *items_opt,
	int item_count_opt,
	char *out_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz);
int openforge_tools_load_prefab_file(char const *file_path, struct openforge_prefab *out, char *err_buf, size_t err_sz);
int openforge_tools_stamp_prefab(int prefab_index, float ox, float oy, float oz, float base_yaw);

/* Terrain-Conform & Procedural Scatter Brush */
int openforge_tools_conform_to_terrain(float x, float y, float z, float yaw, float *out_z, float *out_pitch, float *out_roll);
int openforge_tools_scatter_burst_aim(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_TOOLS_H */
