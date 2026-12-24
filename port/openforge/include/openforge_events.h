/*
 * OPENFORGE_EVENTS.H
 *
 * Guided Event Marker & Auto-Script System:
 *   - Single palette item ("EVENTS" -> [EVENT] Script Event Marker)
 *   - Guided [V] menu selects Event Type (8 types) + auto-sanitized editable Name
 *   - Welded Marker Kit: auto-drops role child markers (trigger box, spawns,
 *     firing positions, patrol waypoints, dropship unload, camera points, etc.)
 *   - [C] Copy any child marker inherits parent event & meshes into auto-script
 *   - Vanilla OpenCE v609 HaloScript compiler supporting SP / Co-op, MP, Firefight
 */

#ifndef OPENFORGE_EVENTS_H
#define OPENFORGE_EVENTS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct openforge_mission_state;

/* ---------- Live Instance Group Tags & Virtual Paths */

#define FORGE_GROUP_EVENT             'evnt'
#define FORGE_GROUP_EVENT_CHILD       'evch'
#define FORGE_EVENT_MARKER_PATH       "events\\event_marker"
#define FORGE_EVENT_CHILD_PATH_PREFIX "events\\child_"

/* ---------- Registry Limits */

#define OPENFORGE_MAX_EVENTS          64
#define OPENFORGE_MAX_EVENT_CHILDREN  256
#define OPENFORGE_EVENT_NAME_MAX      24

/* ---------- 8 Event Types */

enum of_event_type
{
	OF_EV_TRIGGER_ZONE = 0,
	OF_EV_AI_ENCOUNTER,
	OF_EV_FIREFIGHT_WAVE,
	OF_EV_DROPSHIP,
	OF_EV_DOOR_SWITCH,
	OF_EV_OBJECTIVE_NAV,
	OF_EV_CUTSCENE_FLOW,
	OF_EV_ITEM_VEHICLE,
	OF_EV_AUDIO_FX,
	OF_EV_TYPE_COUNT
};

/* ---------- 10 Guided Child Marker Roles */

enum of_event_child_role
{
	OF_EVC_TRIGGER_BOX = 0,
	OF_EVC_ENEMY_SPAWN,
	OF_EVC_SQUAD_B_SPAWN,
	OF_EVC_FIRING_POS,
	OF_EVC_PATROL_WAYPOINT,
	OF_EVC_DROPSHIP_STOP,
	OF_EVC_CAMERA_POINT,
	OF_EVC_NAV_FLAG,
	OF_EVC_TARGET_OBJECT,
	OF_EVC_TELEPORT_DEST,
	OF_EVC_ROLE_COUNT
};

/* ---------- Compiler Target Context Modes */

enum of_event_context_mode
{
	OF_EV_CTX_AUTO = 0,
	OF_EV_CTX_SP,
	OF_EV_CTX_MP,
	OF_EV_CTX_FF
};

/* ---------- Choice Enums */

enum
{
	OF_EV_TRIG_ONCE = 0,
	OF_EV_TRIG_REPEAT,
	OF_EV_TRIG_MANUAL,
	OF_EV_TRIG_MODE_COUNT
};

enum
{
	OF_EV_TRIG_WHO_ANY = 0,
	OF_EV_TRIG_WHO_RED,
	OF_EV_TRIG_WHO_BLUE,
	OF_EV_TRIG_WHO_COUNT
};

enum
{
	OF_EV_ACT_SPAWN_AI = 0,
	OF_EV_ACT_MUSIC_MSG,
	OF_EV_ACT_TELEPORT,
	OF_EV_ACT_NEXT_EV,
	OF_EV_ACT_NONE,
	OF_EV_ACT_COOP_GATHER,
	OF_EV_ACT_ERASE_AI,
	OF_EV_ACT_COUNT
};

enum
{
	OF_EV_ONCOMP_NONE = 0,
	OF_EV_ONCOMP_CHAIN_NEXT,
	OF_EV_ONCOMP_NAV,
	OF_EV_ONCOMP_OBJECTIVE,
	OF_EV_ONCOMP_DOOR_OPEN,
	OF_EV_ONCOMP_CHECKPOINT,
	OF_EV_ONCOMP_GAME_WON,
	OF_EV_ONCOMP_MIGRATE_NEXT,
	OF_EV_ONCOMP_COUNT
};

enum
{
	OF_EV_AI_SQUAD_COVN_ELITE = 0,
	OF_EV_AI_SQUAD_GRUNTS,
	OF_EV_AI_SQUAD_JACKALS,
	OF_EV_AI_SQUAD_HUNTERS,
	OF_EV_AI_SQUAD_FLOOD,
	OF_EV_AI_SQUAD_MARINES,
	OF_EV_AI_SQUAD_SENTINELS,
	OF_EV_AI_SQUAD_MIXED_COVN,
	OF_EV_AI_SQUAD_COUNT
};

enum
{
	OF_EV_AI_BEHAVIOR_ATTACK = 0,
	OF_EV_AI_BEHAVIOR_DEFEND,
	OF_EV_AI_BEHAVIOR_PATROL,
	OF_EV_AI_BEHAVIOR_HUNT,
	OF_EV_AI_BEHAVIOR_ALLY_FOLLOW,
	OF_EV_AI_BEHAVIOR_AMBUSH,
	OF_EV_AI_BEHAVIOR_FACTION_FIGHT,
	OF_EV_AI_BEHAVIOR_RETREAT,
	OF_EV_AI_BEHAVIOR_COUNT
};

enum
{
	OF_EV_CREW_NONE = 0,
	OF_EV_CREW_WARTHOG,
	OF_EV_CREW_GHOST,
	OF_EV_CREW_BANSHEE,
	OF_EV_CREW_SCORPION,
	OF_EV_CREW_TURRET,
	OF_EV_CREW_CUSTOM,
	OF_EV_CREW_COUNT
};

enum
{
	OF_EV_SHIP_SEAT_ALL = 0,
	OF_EV_SHIP_SEAT_PELICAN_SIDES,
	OF_EV_SHIP_SEAT_SPIRIT_SIDES,
	OF_EV_SHIP_SEAT_VEHICLE_DROP,
	OF_EV_SHIP_SEAT_COUNT
};

enum
{
	OF_EV_FF_PATTERN_COVN = 0,
	OF_EV_FF_PATTERN_FLOOD,
	OF_EV_FF_PATTERN_MIXED,
	OF_EV_FF_PATTERN_BOSS,
	OF_EV_FF_PATTERN_COUNT
};

enum
{
	OF_EV_SHIP_PELICAN = 0,
	OF_EV_SHIP_SPIRIT,
	OF_EV_SHIP_COUNT
};

enum
{
	OF_EV_DOOR_OPEN = 0,
	OF_EV_DOOR_CLOSE,
	OF_EV_DOOR_TOGGLE,
	OF_EV_DOOR_LOCK,
	OF_EV_DOOR_UNLOCK_POWER,
	OF_EV_DOOR_POWER_OFF,
	OF_EV_DOOR_COUNT
};

enum
{
	OF_EV_DOOR_TRIG_ZONE = 0,
	OF_EV_DOOR_TRIG_SWITCH,
	OF_EV_DOOR_TRIG_AI_CLEAR,
	OF_EV_DOOR_TRIG_COUNT
};

enum
{
	OF_EV_OBJ_KIND_OBJECTIVE = 0,
	OF_EV_OBJ_KIND_NAV_ONLY,
	OF_EV_OBJ_KIND_CLEAR_NAV,
	OF_EV_OBJ_KIND_COUNT
};

enum
{
	OF_EV_NAV_ICON_DEFAULT = 0,
	OF_EV_NAV_ICON_ATTACK,
	OF_EV_NAV_ICON_DEFEND,
	OF_EV_NAV_ICON_MOVE,
	OF_EV_NAV_ICON_COUNT
};

enum
{
	OF_EV_FLOW_CHECKPOINT = 0,
	OF_EV_FLOW_CUTSCENE,
	OF_EV_FLOW_TITLE_CARD,
	OF_EV_FLOW_BSP_SWITCH,
	OF_EV_FLOW_WIN_LEVEL,
	OF_EV_FLOW_COUNT
};

enum
{
	OF_EV_SPAWN_WARTHOG = 0,
	OF_EV_SPAWN_GHOST,
	OF_EV_SPAWN_BANSHEE,
	OF_EV_SPAWN_SCORPION,
	OF_EV_SPAWN_WEAPONS,
	OF_EV_SPAWN_HEALTH_SHIELD,
	OF_EV_SPAWN_PRESET_COUNT
};

enum
{
	OF_EV_AFX_MUSIC_START = 0,
	OF_EV_AFX_MUSIC_ALT,
	OF_EV_AFX_MUSIC_STOP,
	OF_EV_AFX_SOUND_SFX,
	OF_EV_AFX_CAMERA_SHAKE,
	OF_EV_AFX_EFFECT_BURST,
	OF_EV_AFX_AI_DIALOGUE,
	OF_EV_AFX_COUNT
};

enum
{
	OF_EV_SHAKE_LIGHT = 0,
	OF_EV_SHAKE_MEDIUM,
	OF_EV_SHAKE_HEAVY,
	OF_EV_SHAKE_COUNT
};

enum
{
	OF_EV_RECIPE_PELICAN_WARTHOG = 0,
	OF_EV_RECIPE_HOLDOUT_DEFENSE,
	OF_EV_RECIPE_SWITCH_BREACH,
	OF_EV_RECIPE_BOSS_ARENA,
	OF_EV_RECIPE_COUNT
};

/* ---------- Dynamic Cross-Source Tag Resolution */

enum of_ev_tag_source_kind
{
	OF_EV_TAG_SRC_NONE = 0,
	OF_EV_TAG_SRC_IN_MAP,
	OF_EV_TAG_SRC_BLAM_TAG,
	OF_EV_TAG_SRC_PACK,
	OF_EV_TAG_SRC_STOCK_MAP
};

typedef int (*of_event_tag_resolve_fn)(
	uint32_t group_tag,
	char const *const *candidates,
	int candidate_count,
	char const *const *keywords,
	int keyword_count,
	char *out_tag_path,
	size_t out_tag_sz,
	char *out_source_map,
	size_t out_map_sz,
	int *out_source_kind);

/* ---------- Core Event Definition */

struct of_event_def
{
	uint8_t used;
	uint8_t type;             /* enum of_event_type */
	uint8_t welded_kit;       /* 1 = moving Core translates children together */
	uint8_t enabled;          /* 1 = compiled into baked map */
	int32_t core_live_idx;    /* g_forge.live_instances index (or -1) */
	float pos[3];
	float yaw;
	char name[OPENFORGE_EVENT_NAME_MAX];
	int16_t chain_next_event; /* -1 = none, else target event index */

	/* Trigger Zone */
	uint8_t trig_mode;        /* ONCE / REPEAT / MANUAL */
	uint8_t trig_who;         /* ANY / RED / BLUE */
	uint8_t trig_action;      /* SPAWN_AI / MUSIC_MSG / TELEPORT / NEXT_EV / NONE */
	uint8_t delay_sec;
	char message[48];

	/* AI Encounter, Firefight Wave, Dropship */
	uint8_t squad_preset;     /* OF_EV_AI_SQUAD_* or OF_EV_FF_PATTERN_* */
	uint8_t squad_b_preset;   /* secondary squad preset */
	uint8_t spawn_count;      /* 1..6 units per spawn point */
	uint8_t behavior;         /* ATTACK / DEFEND / PATROL / HUNT */
	uint8_t team_mode;        /* 0 = ENEMY, 1 = ALLY */
	uint8_t start_trigger;    /* 0 = PLAYER_IN_ZONE, 1 = ON_START, 2 = WAIT_CHAIN */
	uint8_t on_complete;      /* OF_EV_ONCOMP_* */
	uint8_t max_waves;        /* 1..10 waves */
	uint8_t wave_delay_sec;   /* 1..30 seconds */

	/* Dropship */
	uint8_t ship_kind;        /* PELICAN / SPIRIT */
	uint8_t ship_unload_wait_sec;

	/* Door / Switch */
	uint8_t door_action;      /* OPEN / CLOSE / TOGGLE / LOCK */
	uint8_t door_require_clear;
	int32_t linked_object_live_idx; /* -1 = auto nearest, else explicit live index */

	/* Objective / Nav */
	uint8_t obj_kind;         /* OBJECTIVE / NAV_ONLY / CLEAR_NAV */
	uint8_t nav_icon;
	uint8_t show_objective_hud;
	uint8_t obj_slot;         /* 0..7 */

	/* Cutscene / Flow */
	uint8_t flow_kind;        /* CHECKPOINT / CUTSCENE / TITLE_CARD / BSP_SWITCH / WIN_LEVEL */
	uint8_t bsp_index;
	uint8_t fade_ticks;
	uint8_t skippable;

	/* Item / Vehicle Spawn */
	uint8_t spawn_preset;     /* OF_EV_SPAWN_* */
	uint8_t spawn_trigger;    /* 0 = ON_EVENT, 1 = IN_ZONE, 2 = AFTER_CLEAR */
	uint8_t respawn_sec;      /* 0 = once, >0 = timer */

	/* Phase B: Difficulty Scaling, Crewed Vehicles, Dropship Seats, Power Doors & Co-op */
	uint8_t diff_scaling;      /* 0 = flat count, 1 = Easy/Normal/Heroic/Legendary scaling */
	uint8_t crew_mode;         /* OF_EV_CREW_* */
	uint8_t ship_seat_mode;    /* OF_EV_SHIP_SEAT_* */
	uint8_t door_trigger_mode; /* OF_EV_DOOR_TRIG_* */
	uint8_t trig_require_all;  /* 0 = volume_test_objects, 1 = volume_test_objects_all */

	/* Phase C: Multi-Action Fan-Out Chains & Audio/Dialogue/FX/Shake */
	int16_t chain_extra[2];    /* -1 = none, secondary fan-out event indices */
	uint8_t audio_fx_kind;     /* OF_EV_AFX_* */
	uint8_t shake_preset;      /* OF_EV_SHAKE_* */
	uint8_t afx_repeat;        /* 0 = once, 1 = repeatable trigger */

	/* Explicit Custom Tag Overrides (empty = auto-resolve preset across map/tags/packs/maps) */
	char actor_tag_path[256];
	char actor_source_map[256];
	char actor_b_tag_path[256];
	char actor_b_source_map[256];
	char ship_tag_path[256];
	char ship_source_map[256];
	char item_tag_path[256];
	char item_source_map[256];
	uint32_t item_group_tag;
};

/* ---------- Welded Child Marker */

struct of_event_child
{
	uint8_t used;
	uint8_t role;             /* enum of_event_child_role */
	uint8_t override_mode;    /* 0 = INHERIT parent, 1 = CUSTOM */
	uint8_t pad;
	int32_t event_idx;        /* parent slot in s_events */
	int32_t live_idx;         /* g_forge.live_instances index (or -1) */
	float pos[3];
	float yaw;
	float half_extents[3];    /* OF_EVC_TRIGGER_BOX half-sizes */

	uint8_t custom_squad_preset;
	uint8_t custom_count;     /* 1..6 */
	uint8_t custom_team;      /* 0 = ENEMY, 1 = ALLY, 2 = INHERIT */
	uint8_t custom_item_preset;

	uint16_t order_index;     /* camera / waypoint / dropship sequence */
	float fov_deg;            /* OF_EVC_CAMERA_POINT FOV */
	uint16_t hold_ticks;      /* OF_EVC_CAMERA_POINT hold duration */

	char custom_actor_path[256];
	char custom_actor_source_map[256];
};

/* ---------- Registry & Lifecycle (openforge_events.c) */

void openforge_events_reset(void);
int openforge_events_count(void);
int openforge_events_child_count(void);
struct of_event_def *openforge_events_get_mut(int event_idx);
struct of_event_def const *openforge_events_get(int event_idx);
struct of_event_child *openforge_events_child_mut(int child_idx);
struct of_event_child const *openforge_events_child(int child_idx);

int openforge_events_find_by_live(int32_t live_idx, int *out_is_core, int *out_idx);
int openforge_events_find_by_name(char const *name);
int openforge_events_count_children(int event_idx, int role_filter);

char const *openforge_event_type_name(int type);
char const *openforge_event_child_role_name(int role);
char const *openforge_event_squad_preset_name(int preset);
char const *openforge_event_ff_pattern_name(int pattern);
char const *openforge_event_spawn_preset_name(int preset);

void openforge_events_sanitize_name(char const *in_name, char *out_name, size_t out_sz);
void openforge_events_make_unique_name(int exclude_ev, char const *base, char *out_name, size_t out_sz);

/* Spawning, Kit Rebuild, Copy, Move & Deletion Hooks */
int openforge_event_spawned(int32_t live_idx, char const *tag_path);
void openforge_event_rebuild_default_kit(int event_idx);
int openforge_event_add_child(int event_idx, int role, float const pos[3], float yaw, float const half_ext[3], int sync_live);
int openforge_event_core_copied(int32_t src_live_idx, int32_t new_live_idx);
int openforge_event_child_copied(int32_t src_live_idx, int32_t new_live_idx);
void openforge_event_core_moved(int32_t live_idx);
void openforge_event_child_moved(int32_t live_idx);
void openforge_event_deleted(int32_t live_idx);
void openforge_event_describe_live(int32_t live_idx, char *out_buf, unsigned long out_sz);
int32_t openforge_events_pick_nearest_door(float const pos[3], float max_dist);

/* 3D Render, World-to-Screen Labels & Edge Picking */
void openforge_events_render_3d(void);
void openforge_events_draw_3d_labels(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
int openforge_events_pick_volume_edge(float const cam_pos[3], float const ray_dir[3], float max_dist, float *out_best_d2, int32_t *out_live_idx);

/* .ofproj & .txt Sidecar Persistence */
int openforge_events_write_ofproj(void *fp_void);
int openforge_events_parse_ofproj_line(char const *line);
int openforge_events_save_lines(char *text, unsigned long size);
void openforge_events_load_line(char const *line);
void openforge_events_rebind_live_after_load(void);
void openforge_events_delete_by_index(int idx);

/* Compact Small-Font [V] Properties UI (openforge_events_ui.c) */
int openforge_events_is_props_target(int32_t live_idx);
int openforge_events_import_tag_live(uint32_t group_tag, char const *tag_path, char const *source_map);
void openforge_events_props_open(int32_t live_idx);
void openforge_events_props_close(void);
int openforge_events_props_back(void);
int openforge_events_props_is_editing_text(void);
int openforge_events_props_handle_char(char ch);
int openforge_events_props_input(
	int32_t live_idx,
	int up_edge, int down_edge,
	int left_edge, int right_edge,
	int left_hold, int right_hold,
	int select_edge, int back_edge, int del_edge);
void openforge_events_props_draw(
	int32_t live_idx,
	short win_x0, short win_y0, short win_x1, short win_y1,
	long font_index);

char const *openforge_event_recipe_name(int recipe_id);
int openforge_events_spawn_recipe(int recipe_id, float const origin[3], float yaw, int ctx_mode);
void openforge_events_debug_toggle(void);
int openforge_events_debug_is_open(void);
void openforge_events_debug_draw_hud(
	short win_x0, short win_y0, short win_x1, short win_y1,
	long font_index);

/* Vanilla OpenCE Compiler & Preview (openforge_events_compile.c) */
void openforge_events_set_tag_resolver(of_event_tag_resolve_fn fn);
of_event_tag_resolve_fn openforge_events_get_tag_resolver(void);
int openforge_events_resolve_tag(
	uint32_t group_tag,
	char const *const *candidates,
	int candidate_count,
	char const *const *keywords,
	int keyword_count,
	char *out_tag_path,
	size_t out_tag_sz,
	char *out_source_map,
	size_t out_map_sz,
	int *out_source_kind);
void openforge_events_register_engine_resolver(void);
void openforge_events_resolve_event_actor(
	struct of_event_def const *ev,
	int squad_slot,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind);
void openforge_events_resolve_child_actor(
	struct of_event_def const *ev,
	struct of_event_child const *c,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind);
void openforge_events_resolve_event_ship(
	struct of_event_def const *ev,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind);
void openforge_events_resolve_event_item(
	struct of_event_def const *ev,
	uint32_t *out_group,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind);
void openforge_events_resolve_crew_vehicle(
	struct of_event_def const *ev,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	char *out_seat,
	size_t out_seat_sz,
	int *out_src_kind);
void openforge_events_resolve_audio_fx(
	struct of_event_def const *ev,
	uint32_t *out_group,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind);
int openforge_events_detect_context_mode(void);
char const *openforge_events_context_label(int ctx_mode);
int openforge_events_compile_all(
	struct openforge_mission_state *dst_mission,
	char *extra_hsc_out,
	size_t extra_hsc_cap,
	int ctx_mode,
	char *err_buf,
	size_t err_sz);
int openforge_events_preview_hsc(
	int event_idx,
	int ctx_mode,
	char *out_buf,
	size_t out_cap);
int openforge_events_encounter_is_deferred(char const *enc_name);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_EVENTS_H */
