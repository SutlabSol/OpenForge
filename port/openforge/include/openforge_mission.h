/*
 * OPENFORGE_MISSION.H
 *
 * Phase 4: Campaign Mission Builder, AI Encounters/Squads/Command Lists/Conversations,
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

enum openforge_mission_tab
{
	OPENFORGE_MISSION_TAB_TRIGGERS = 0,
	OPENFORGE_MISSION_TAB_AI,
	OPENFORGE_MISSION_TAB_CUTSCENES,
	OPENFORGE_MISSION_TAB_DROPSHIPS,
	OPENFORGE_MISSION_TAB_AUDIO,
	OPENFORGE_MISSION_TAB_BSP_FLOW,
	OPENFORGE_MISSION_TAB_HALOSCRIPT,
	OPENFORGE_MISSION_TAB_COUNT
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
	char next_level_name[64];
	char custom_hsc_path[256];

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
};

struct forge_byte_buf;

struct openforge_mission_state *openforge_mission_get_mut(void);
struct openforge_mission_state const *openforge_mission_get(void);
void openforge_mission_level_reset(void);

/* Studio modal ([F8]) */
void openforge_mission_menu_open(void);
void openforge_mission_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_mission_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_mission_render_3d(void);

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
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path,
	char *err_buf,
	size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MISSION_H */
