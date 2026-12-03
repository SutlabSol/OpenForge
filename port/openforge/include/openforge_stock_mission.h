/*
 * OPENFORGE_STOCK_MISSION.H
 *
 * Snapshot, HaloScript AST Cross-Reference Scanner, 3D Layer Inspector,
 * and Index-Preserving In-Place Editor for existing Halo CE Campaign & MP maps.
 */

#ifndef OPENFORGE_STOCK_MISSION_H
#define OPENFORGE_STOCK_MISSION_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

struct scenario;
struct forge_byte_buf;
struct of_mission_pick;

/* Pick kinds in the stock domain (must align with openforge_mission.h) */
enum of_stock_pick_kind
{
	OF_MPICK_STOCK_TRIG_VOL = 10,
	OF_MPICK_STOCK_AI_SPAWN = 11,
	OF_MPICK_STOCK_FIRE_POS = 12,
	OF_MPICK_STOCK_CAM_POINT = 13
};

struct of_stock_trig_vol
{
	int orig_index;
	char name[32];
	float orig_pos[3];
	float orig_extents[3];
	float orig_yaw;
	float pos[3];
	float extents[3];
	float yaw;
	int muted;
	int modified;
	int ref_script_count;
	char ref_scripts[96];
};

struct of_stock_start_loc
{
	float orig_pos[3];
	float orig_facing;
	float pos[3];
	float facing;
	int command_list_index;
	int modified;
};

struct of_stock_fire_pos
{
	float orig_pos[3];
	float pos[3];
	int group_index;
	int modified;
};

struct of_stock_squad
{
	int orig_index;
	char name[32];
	int orig_actor_pal_idx;
	char orig_actor_path[256];
	char override_actor_path[256];
	char override_actor_source_map[256];
	int orig_min;
	int orig_max;
	int orig_respawn_total;
	int min_count;
	int max_count;
	int respawn_total;
	int initial_state;
	int default_state;
	int muted;
	int modified;
	int start_count;
	struct of_stock_start_loc *starts;
};

struct of_stock_encounter
{
	int orig_index;
	char name[32];
	int orig_team_index;
	int team_index;
	int bsp_index;
	int muted;
	int modified;
	int ref_script_count;
	char ref_scripts[96];
	int squad_count;
	struct of_stock_squad *squads;
	int fire_pos_count;
	struct of_stock_fire_pos *fire_pos;
};

struct of_stock_rec_anim
{
	int orig_index;
	char name[32];
	uint8_t version;
	int length_in_ticks;
	uint32_t stream_size;
	char paired_vehicle_name[32];
	int has_vehicle_pos;
	float paired_vehicle_pos[3];
	int replace_route_idx; /* -1 = keep stock, >=0 = index into custom routes[] */
	int muted;
	int modified;
	int ref_script_count;
	char ref_scripts[96];
};

struct of_stock_cam_point
{
	int orig_index;
	char name[32];
	float orig_pos[3];
	float orig_yaw;
	float orig_pitch;
	float orig_roll;
	float orig_fov_deg;
	float pos[3];
	float yaw;
	float pitch;
	float roll;
	float fov_deg;
	int modified;
};

struct of_stock_flag
{
	int orig_index;
	char name[32];
	float orig_pos[3];
	float orig_yaw;
	float orig_pitch;
	float pos[3];
	float yaw;
	float pitch;
	int modified;
};

struct of_stock_script
{
	int orig_index;
	char name[32];
	int orig_script_type;
	int return_type;
	int disabled; /* only toggleable for startup/continuous/dormant */
	int trig_refs;
	int enc_refs;
	int rec_refs;
	char summary[96];
};

struct of_stock_link
{
	int kind; /* 0 = trig -> encounter, 1 = trig -> rec_anim */
	int src_vol;
	int dst_idx;
};

struct of_stock_mission_state
{
	int captured;
	int orig_hs_nodes_used;
	int orig_bsp_count;

	/* 3D Overlay layer filters */
	int layer_trig;     /* 0 = OFF, 1 = NEAR/BSP, 2 = ALL */
	int layer_ai;       /* 0 = OFF, 1 = BSP,      2 = ALL */
	int layer_fp;       /* 0 = OFF, 1 = SEL ENC */
	int layer_cam_drop; /* 0 = OFF, 1 = ON */

	int vol_count;
	struct of_stock_trig_vol *volumes;
	int enc_count;
	struct of_stock_encounter *encounters;
	int rec_count;
	struct of_stock_rec_anim *rec_anims;
	int cam_count;
	struct of_stock_cam_point *cam_points;
	int flag_count;
	struct of_stock_flag *flags;
	int script_count;
	struct of_stock_script *scripts;
	int link_count;
	struct of_stock_link *links;
};

struct of_stock_mission_state *openforge_stock_mission_get_mut(void);
struct of_stock_mission_state const *openforge_stock_mission_get(void);

void openforge_stock_mission_reset(void);
int openforge_stock_mission_capture(struct scenario *scen);
int openforge_stock_mission_capture_from_ce_buf(
	uint8_t const *buf,
	uint32_t size,
	uint32_t tag_data_offset,
	uint32_t scnr_off);

void openforge_stock_mission_cycle_3d_preset(void);
char const *openforge_stock_mission_layer_label(void);
int openforge_stock_mission_has_edits(void);
int openforge_stock_mission_has_disabled_scripts(void);
int openforge_stock_mission_script_disabled(int script_idx);
int openforge_stock_mission_route_bound_to_stock(int route_idx);

/* 3D Render, Ray Pick, Move, Scale & Index-Safe Mute */
void openforge_stock_mission_render_3d(
	int selected_enc,
	int link_mode,
	struct of_mission_pick const *hover,
	struct of_mission_pick const *grab);
int openforge_stock_mission_pick_3d(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	int selected_enc,
	struct of_mission_pick *out_pick,
	float out_hit_pos[3]);
void openforge_stock_mission_describe_pick(struct of_mission_pick const *pick, char *buf, size_t buf_sz);
int openforge_stock_mission_get_pick_transform(
	struct of_mission_pick const *pick,
	float out_pos[3],
	float *out_yaw,
	float *out_pitch,
	float out_extents[3]);
void openforge_stock_mission_move_pick(
	struct of_mission_pick const *pick,
	float const pos[3],
	float yaw,
	float pitch);
void openforge_stock_mission_scale_trig_vol(int vol_idx, float dxy, float dz);
void openforge_stock_mission_set_trig_vol_extents(int vol_idx, float const ext[3]);
int openforge_stock_mission_toggle_mute_pick(struct of_mission_pick const *pick);

/* Helpers for [F8] MAP tab */
void openforge_stock_mission_reset_vol(int vol_idx);
void openforge_stock_mission_reset_cam(int cam_idx);
void openforge_stock_mission_reset_squad(int enc_idx, int sq_idx);
void openforge_stock_mission_reset_all_edits(void);
int openforge_stock_mission_clone_vol_to_custom(int vol_idx);
int openforge_stock_mission_clone_enc_to_custom(int enc_idx);
int openforge_stock_mission_create_route_for_rec(int rec_idx);

/* .ofproj Persistence & In-Place CE v609 Bake */
void openforge_stock_mission_write_ofproj(FILE *f);
int openforge_stock_mission_parse_ofproj_line(char const *line);
int openforge_stock_mission_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char *err_buf,
	size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_STOCK_MISSION_H */
