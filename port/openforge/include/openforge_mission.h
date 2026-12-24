/*
 * OPENFORGE_MISSION.H
 *
 * Campaign Mission Builder, AI Encounters/Squads/Command Lists/Conversations,
 * Trigger Volumes, Compound Visual Triggers, Dropship Routes, Cutscene Camera
 * Points + Local [B] Preview, and Multi-BSP Navigation ([F8] Mission Studio).
 */

#ifndef OPENFORGE_MISSION_H
#define OPENFORGE_MISSION_H

#include "openforge_rec_anim.h"
#include "openforge_audio_import.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_TRIG_VOLUMES     64
#define OPENFORGE_MAX_ENCOUNTERS       32
#define OPENFORGE_MAX_SQUADS_PER_ENC    4
#define OPENFORGE_MAX_START_LOCS        8
#define OPENFORGE_MAX_FIRE_POS         16
#define OPENFORGE_MAX_CMD_LISTS        16
#define OPENFORGE_MAX_CMD_ATOMS         8
#define OPENFORGE_MAX_CONVERSATIONS    16
#define OPENFORGE_MAX_CONV_PARTS        4
#define OPENFORGE_MAX_CONV_LINES        8
#define OPENFORGE_MAX_CAM_POINTS       32
#define OPENFORGE_MAX_CUTSCENE_FLAGS   32
#define OPENFORGE_MAX_CUTSCENE_TITLES  16
#define OPENFORGE_MAX_TRIGGERS         64
#define OPENFORGE_MAX_TRIG_ACTIONS      6
#define OPENFORGE_MAX_NAMED_OBJS       64
#define OPENFORGE_MAX_CHANNEL_LINKS    64
#define OPENFORGE_MAX_ZOMBIE_STATIONS  32
#define OPENFORGE_MAX_SCRIPT_TAG_IMPORTS 32

#define OF_DIFF_EASY      0
#define OF_DIFF_NORMAL    1
#define OF_DIFF_HEROIC    2
#define OF_DIFF_LEGENDARY 3
#define OF_DIFF_COUNT     4

enum of_channel_link_kind
{
	OF_LINK_TRIG_TO_ENCOUNTER = 0,
	OF_LINK_TRIG_TO_DROPSHIP,
	OF_LINK_TRIG_TO_CUTSCENE,
	OF_LINK_TRIG_TO_TRIG,
	OF_LINK_SQ_REINFORCE,
	OF_LINK_SQ_AMBIENT
};

struct of_channel_link
{
	int active;
	int channel_id;
	int kind;
	int src_index;
	int dst_index;
};

struct of_squad_diff_profile
{
	int enabled;
	int count;
	char actor_tag_path[128];
	char actor_source_map[128];
	char vehicle_tag_path[128];
	char vehicle_seat[32];
};

enum openforge_mission_tab
{
	OPENFORGE_MISSION_TAB_MODE = 0,
	OPENFORGE_MISSION_TAB_STOCK_MAP,
	OPENFORGE_MISSION_TAB_TRIGGERS,
	OPENFORGE_MISSION_TAB_AI,
	OPENFORGE_MISSION_TAB_CUTSCENES,
	OPENFORGE_MISSION_TAB_DROPSHIPS,
	OPENFORGE_MISSION_TAB_AUDIO,
	OPENFORGE_MISSION_TAB_BSP_FLOW,
	OPENFORGE_MISSION_TAB_HALOSCRIPT,
	OPENFORGE_MISSION_TAB_COUNT
};

enum openforge_map_mode
{
	OF_MODE_STANDARD_MP = 0,
	OF_MODE_CAMPAIGN = 1,
	OF_MODE_FIREFIGHT = 2,
	OF_MODE_ZOMBIES = 3,
	OF_MODE_CUSTOM_PROFILE = 4,
	OF_MODE_COUNT = 5
};

enum openforge_zombie_station_kind
{
	OF_ZST_BARRICADE = 0,
	OF_ZST_BUY_DOOR = 1,
	OF_ZST_WALL_BUY = 2,
	OF_ZST_MYSTERY_BOX = 3,
	OF_ZST_POWER_SWITCH = 4,
	OF_ZST_JUGGERNOG = 5,
	OF_ZST_RESUPPLY = 6,
	OF_ZST_PACK_A_PUNCH = 7,
	OF_ZST_KIND_COUNT = 8
};

struct openforge_zombie_station
{
	int active;
	int kind;
	char name[32];
	float pos[3];
	float yaw;
	int cost;
	int zone_id;       /* 1 = Zone 1 (open at start), 2 = Zone 2, 3 = Zone 3 */
	int weapon_preset; /* 0=Shotgun, 1=Sniper, 2=Rocket, 3=Needler, 4=Plasma Rifle */
	char custom_weapon_path[128];
};

#define OPENFORGE_MAX_PAP_RECIPES 16

struct openforge_pap_recipe
{
	int active;
	char base_weapon_path[128];
	char upgraded_weapon_path[128]; /* Explicit weapon path or "auto:" */
	int cost;                       /* 0 = inherit station cost (5000) */
	float damage_mult;
	float mag_mult;
	float rof_mult;
	float tint_rgb[3];
	char display_name[48];
};

enum openforge_trig_cond_type
{
	OF_COND_PLAYER_IN_VOLUME = 0,
	OF_COND_AI_DEAD,
	OF_COND_AI_COUNT_LE,
	OF_COND_TIMER_AFTER_START,
	OF_COND_TRIGGER_FIRED,
	OF_COND_OBJECT_DESTROYED,
	OF_COND_DEVICE_POS_GE,
	OF_COND_COMPOUND_AND,
	OF_COND_COMPOUND_OR,
	OF_COND_COUNT
};

enum openforge_trig_act_type
{
	OF_ACT_AI_PLACE = 0,
	OF_ACT_AI_KILL,
	OF_ACT_AI_ERASE,
	OF_ACT_AI_MIGRATE,
	OF_ACT_AI_FOLLOW_PLAYERS,
	OF_ACT_AI_COMMAND_LIST,
	OF_ACT_PLAY_VOICE_LINE,
	OF_ACT_PLAY_MUSIC,
	OF_ACT_STOP_MUSIC,
	OF_ACT_START_CONVERSATION,
	OF_ACT_PLAY_CUTSCENE,
	OF_ACT_LAUNCH_DROPSHIP,
	OF_ACT_CHECKPOINT_SAVE,
	OF_ACT_SET_OBJECTIVE,
	OF_ACT_NAV_POINT_FLAG,
	OF_ACT_CLEAR_NAV_POINT,
	OF_ACT_DEVICE_SET_POS,
	OF_ACT_OBJECT_CREATE,
	OF_ACT_OBJECT_DESTROY,
	OF_ACT_TELEPORT_PLAYERS,
	OF_ACT_SWITCH_BSP,
	OF_ACT_GAME_WON,
	OF_ACT_NEXT_LEVEL,
	OF_ACT_COUNT
};

struct openforge_trigger_volume_entry
{
	int active;
	char name[32];
	float pos[3];
	float extents[3];
	float yaw;
	int is_kill_volume;
	float damage_per_sec;
};

struct openforge_ai_start_loc
{
	int active;
	float pos[3];
	float facing;
	int command_list_idx; /* -1 = none */
};

struct openforge_ai_squad_entry
{
	int active;
	char name[32];
	char actor_tag_path[256];
	char actor_source_map[256];
	int min_count;
	int max_count;
	int initial_state;
	int default_state;
	int respawn_enabled;
	int respawn_total;
	int start_count;
	struct openforge_ai_start_loc starts[OPENFORGE_MAX_START_LOCS];
	struct of_squad_diff_profile diff[OF_DIFF_COUNT];
	int reinforce_threshold; /* 0 = off, >0 = wake reinforce_channel when living <= threshold */
	int reinforce_channel;   /* -1 = none */
	int ambient_target_enc;  /* -1 = none, >=0 = target encounter index for ai_try_to_fight */
	int ambient_sight_disabled;
	int vehicle_crewed;
	char crew_vehicle_name[32];
	char crew_vehicle_source_map[256];
};

struct openforge_ai_fire_pos
{
	int active;
	float pos[3];
	int group_letter; /* 0='A' .. 25='Z' */
};

struct openforge_ai_encounter_entry
{
	int active;
	char name[32];
	int team_index; /* 0=default, 1=player/human, 2=covenant, 3=flood, 4=sentinel */
	int bsp_index;
	struct openforge_ai_squad_entry squads[OPENFORGE_MAX_SQUADS_PER_ENC];
	struct openforge_ai_fire_pos fire_pos[OPENFORGE_MAX_FIRE_POS];
};

struct openforge_ai_cmd_atom
{
	int active;
	int atom_type; /* 0=go_to, 1=pause, 2=crouch, 3=shoot, 4=loop */
	float pos[3];
	float param1;
};

struct openforge_ai_cmd_list_entry
{
	int active;
	char name[32];
	struct openforge_ai_cmd_atom atoms[OPENFORGE_MAX_CMD_ATOMS];
};

struct openforge_conv_part_entry
{
	int active;
	char ai_name[32];
	int actor_type;
};

struct openforge_conv_line_entry
{
	int active;
	int participant_idx;
	int audio_clip_idx;
	float delay_sec;
	char sound_tag_path[256];
	char sound_source_map[256];
};

struct openforge_ai_conv_entry
{
	int active;
	char name[32];
	float trigger_dist;
	struct openforge_conv_part_entry participants[OPENFORGE_MAX_CONV_PARTS];
	struct openforge_conv_line_entry lines[OPENFORGE_MAX_CONV_LINES];
};

struct openforge_cam_point_entry
{
	int active;
	char name[32];
	float pos[3];
	float yaw;
	float pitch;
	float roll;
	float fov;
	int move_ticks;
	int linger_ticks;
	int cutscene_id;
	int audio_clip_idx; /* -1 = none */
};

struct openforge_cutscene_flag_entry
{
	int active;
	char name[32];
	float pos[3];
	float yaw;
	float pitch;
};

struct openforge_cutscene_title_entry
{
	int active;
	char name[32];
	char text[64];
	float fade_in;
	float up_time;
	float fade_out;
};

struct openforge_named_object_entry
{
	int active;
	char name[32];
	int object_type; /* 0=scenery, 1=biped, 2=vehicle, 3=weapon, 6=machine */
	float match_pos[3];
	uint32_t spawn_group_tag;
	char spawn_tag_path[256];
	char spawn_source_map[256];
	char device_group_name[32];
	float match_yaw;
};

struct openforge_script_tag_import
{
	int active;
	uint32_t group_tag;
	char tag_path[256];
	char source_map[256];
};

struct openforge_trigger_action
{
	int active;
	int action_type;
	float delay_sec;
	char arg1[64];
	char arg2[64];
	float arg_float;
};

struct openforge_trigger_entry
{
	int active;
	char name[32];
	int channel_id;
	int one_shot;
	int enabled;
	float delay_sec;
	int cond_type;
	char target_name[32];
	int param_int;
	float param_float;
	int compound_a;
	int compound_b;
	struct openforge_trigger_action actions[OPENFORGE_MAX_TRIG_ACTIONS];
};

struct openforge_mission_state
{
	int script_mode;            /* 0 = CLEAN_SLATE, 1 = REMIX */
	int scenario_type_override; /* -1 = keep, 0 = solo, 1 = multiplayer */
	int append_custom_hsc;
	int test_start_channel;     /* -1 = normal bake (ZERO test code), >= 0 = transient F6 test jump */
	char next_level_name[64];
	char custom_hsc_path[256];

	/* Game-Mode Template & Zombies Survival Config */
	int map_mode;               /* enum openforge_map_mode */
	int wave_count;             /* 1..20 (ignored if endless_mode == 1) */
	int endless_mode;           /* 1 = endless waves */
	int z_start_points;         /* default 500 */
	int z_kill_points;          /* default 100 */
	int z_wave_bonus;           /* default 500 */
	int z_archetype;            /* 0=Flood Combat+Infect, 1=Flood Pure, 2=Covenant Horde */
	int z_boss_interval;        /* default 5 */
	char active_profile_id[64];
	char active_profile_path[260];
	struct openforge_zombie_station z_stations[OPENFORGE_MAX_ZOMBIE_STATIONS];
	struct openforge_pap_recipe pap_recipes[OPENFORGE_MAX_PAP_RECIPES];
	uint8_t pap_baked[OPENFORGE_MAX_PAP_RECIPES];

	struct openforge_trigger_volume_entry volumes[OPENFORGE_MAX_TRIG_VOLUMES];
	struct openforge_ai_encounter_entry encounters[OPENFORGE_MAX_ENCOUNTERS];
	struct openforge_ai_cmd_list_entry cmd_lists[OPENFORGE_MAX_CMD_LISTS];
	struct openforge_ai_conv_entry conversations[OPENFORGE_MAX_CONVERSATIONS];
	struct openforge_cam_point_entry cam_points[OPENFORGE_MAX_CAM_POINTS];
	struct openforge_cutscene_flag_entry flags[OPENFORGE_MAX_CUTSCENE_FLAGS];
	struct openforge_cutscene_title_entry titles[OPENFORGE_MAX_CUTSCENE_TITLES];
	struct openforge_named_object_entry named_objects[OPENFORGE_MAX_NAMED_OBJS];
	struct openforge_trigger_entry triggers[OPENFORGE_MAX_TRIGGERS];
	struct openforge_dropship_route routes[OPENFORGE_MAX_DROPSHIP_ROUTES];
	struct of_channel_link links[OPENFORGE_MAX_CHANNEL_LINKS];
	struct openforge_script_tag_import script_tag_imports[OPENFORGE_MAX_SCRIPT_TAG_IMPORTS];
};

struct forge_byte_buf;

struct openforge_mission_state *openforge_mission_get_mut(void);
struct openforge_mission_state const *openforge_mission_get(void);
void openforge_mission_level_reset(void);

/* Studio modal ([F8]) */
void openforge_mission_menu_open(void);
void openforge_mission_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_mission_subtab_step(int dir);
void openforge_mission_set_tab(int tab_idx);
void openforge_mission_set_subtab(int sub_idx);
void openforge_mission_click_row(int row_idx, int is_left_half);
void openforge_mission_hover_row(int row_idx);
void openforge_mission_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_mission_draw_3d_labels(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_mission_render_3d(void);

/* Campaign Forge Sandbox, Single-Trigger Chain Test, & Rapid Channel Test */
int openforge_campaign_sandbox_active(void);
void openforge_mission_set_campaign_sandbox(int active, int orig_enc, int orig_scr, int orig_vol, int orig_bsps);
void openforge_campaign_sandbox_meta(int *out_enc, int *out_scr, int *out_vol, int *out_bsps);
int openforge_mission_selected_channel(void);
void openforge_mission_test_active_trigger(void);
void openforge_mission_undo_trigger_test(void);

/* Squad Templates (.ofsquad) */
int openforge_mission_save_squad_template(int enc_idx, int sq_idx, char const *name);
int openforge_mission_load_squad_template(int enc_idx, int sq_idx, char const *name);

/* Channel Filters, Beam-Grabbable Markers/Volumes, Visual Timeline & Mission Debug */
enum of_mission_pick_kind
{
	OF_MPICK_NONE = 0,
	OF_MPICK_TRIG_VOL = 1,
	OF_MPICK_CAM_POINT = 2,
	OF_MPICK_CUTSCENE_FLAG = 3,
	OF_MPICK_WAYPOINT = 4,
	OF_MPICK_AI_START = 5,
	OF_MPICK_AI_FIRE_POS = 6,
	OF_MPICK_ZOMBIE_STATION = 7
};

void openforge_mission_apply_mode_template(int mode, int spawn_starter_kit);
int openforge_mission_add_zombie_station_here(int kind, int cost, int zone_id, int weapon_preset);
void openforge_mission_open_mode_tab(void);

/* Per-Map Pack-a-Punch Upgrade Matrix */
void openforge_mission_pap_reset_defaults(void);
int openforge_mission_pap_add(
	char const *base_path,
	char const *upg_path,
	int cost,
	float dmg_mult,
	float mag_mult,
	float rof_mult,
	float const tint_rgb[3],
	char const *display_name);
void openforge_mission_pap_remove(int idx);
int openforge_mission_pap_count(void);
struct openforge_pap_recipe *openforge_mission_pap_get_mut(int idx);

struct of_mission_pick
{
	int kind;
	int index;
	int sub;
};

void openforge_mission_inspect_pick(struct of_mission_pick const *pick);
int openforge_mission_wire_switch_to_door(int32_t switch_live_idx, int32_t door_live_idx);
int openforge_mission_wire_trigger_to_squad(int trig_vol_idx, int enc_idx, int squad_idx);

void openforge_mission_cycle_link_filter(void);
int openforge_mission_link_filter_mode(void);
int openforge_mission_pick_3d(float const ray_org[3], float const ray_dir[3], float max_dist,
	struct of_mission_pick *out_pick, float out_hit_pos[3]);
void openforge_mission_set_hover_grab_3d(struct of_mission_pick const *hover, struct of_mission_pick const *grab);
void openforge_mission_describe_pick(struct of_mission_pick const *pick, char *buf, size_t buf_sz);
int openforge_mission_get_pick_transform(struct of_mission_pick const *pick,
	float out_pos[3], float *out_yaw, float *out_pitch, float out_extents[3]);
void openforge_mission_move_pick(struct of_mission_pick const *pick, float const pos[3], float yaw, float pitch);
void openforge_mission_scale_trigger_vol(int vol_idx, float dxy, float dz);
void openforge_mission_set_trigger_vol_extents(int vol_idx, float const ext[3]);
int openforge_mission_delete_pick(struct of_mission_pick const *pick);
int openforge_mission_pick_cam_point(float const ray_org[3], float const ray_dir[3], float max_dist);
void openforge_mission_move_cam_point(int cam_idx, float const pos[3], float yaw, float pitch);
void openforge_mission_timeline_toggle(void);
int openforge_mission_timeline_active(void);
void openforge_mission_timeline_input(int up, int down, int left, int right, int q, int e, int enter, int back);
void openforge_mission_timeline_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_mission_debug_toggle(void);
int openforge_mission_debug_active(void);
void openforge_mission_debug_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

/* Local-only [B] Cutscene Preview */
void openforge_mission_preview_toggle(void);
int openforge_mission_preview_active(void);
void openforge_mission_preview_update(float dt);
int openforge_mission_preview_override_camera(void *out_observer_result);
void openforge_mission_preview_draw_overlay(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

/* Persistence (.ofproj) */
void openforge_mission_write_ofproj(FILE *f);
int openforge_mission_parse_ofproj_line(char const *line);

/* Vanilla CE v609 Scenario & HaloScript Baker */
int openforge_mission_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path,
	char *err_buf,
	size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MISSION_H */
