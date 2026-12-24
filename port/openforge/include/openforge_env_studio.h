/*
 * OPENFORGE_ENV_STUDIO.H
 *
 * World & Environment Studio (Sky, Fog, Lighting, Lightmaps, Sound, Weather).
 * All edits apply live in-engine and bake natively into vanilla CE v609 .map files.
 */

#ifndef OPENFORGE_ENV_STUDIO_H
#define OPENFORGE_ENV_STUDIO_H

#include "openforge_lightmap.h"
#include "openforge_day_night.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_ENV_MAX_SSCE 64
#define OPENFORGE_ENV_MAX_TAG_CHOICES 128
#define OPENFORGE_ENV_MAX_MAT_SWAPS 24

enum openforge_env_tab
{
	OPENFORGE_ENV_TAB_SKY = 0,
	OPENFORGE_ENV_TAB_FOG,
	OPENFORGE_ENV_TAB_SUN,
	OPENFORGE_ENV_TAB_LIGHTING = OPENFORGE_ENV_TAB_SUN,
	OPENFORGE_ENV_TAB_CYCLE,
	OPENFORGE_ENV_TAB_LIGHTMAPS,
	OPENFORGE_ENV_TAB_SOUND,
	OPENFORGE_ENV_TAB_WEATHER,
	OPENFORGE_ENV_TAB_MATERIALS,
	OPENFORGE_ENV_TAB_COUNT
};

enum openforge_snde_preset
{
	OPENFORGE_SNDE_MAP_DEFAULT = 0,
	OPENFORGE_SNDE_OUTDOOR_CANYON,
	OPENFORGE_SNDE_STONE_HALL,
	OPENFORGE_SNDE_METAL_CORRIDOR,
	OPENFORGE_SNDE_CAVERN,
	OPENFORGE_SNDE_UNDERWATER,
	OPENFORGE_SNDE_CUSTOM,
	OPENFORGE_SNDE_PRESET_COUNT
};

struct openforge_sound_scenery_entry
{
	int active;
	float pos[3];
	char tag_path[256];
	char source_map[256];
};

struct openforge_env_mat_swap
{
	int active;
	char orig_shader[256];
	char new_shader[256];
	char source_map[256];
};

struct openforge_env_state
{
	/* Sky & Clouds */
	int sky_override;
	char sky_tag_path[256];
	char sky_source_map[256];
	int sky_cluster_target; /* -1 = all clusters */
	float sun_tint[3];
	float sun_intensity;
	int cloud_override;
	float cloud_density;
	float cloud_drift_speed;
	float cloud_drift_angle_deg;
	float cloud_tint[3];

	/* Sun & Synchronized Dynamic Shadows */
	int sun_override;
	float sun_azimuth_deg;
	float sun_elevation_deg;
	float sun_shadow_strength;
	int sun_sync_lightmap;
	int sun_sync_dynamic_shadows;
	int sun_show_gizmo;

	/* Fog */
	int outdoor_override;
	float outdoor_color[3];
	float outdoor_density;
	float outdoor_start;
	float outdoor_opaque;
	int indoor_override;
	float indoor_color[3];
	float indoor_density;
	float indoor_start;
	float indoor_opaque;
	int planar_override;
	float planar_height_delta;
	float planar_color[3];
	float planar_density;

	/* BSP Lighting & Dynamic Bake Lights */
	int bsp_light_override;
	float ambient_color[3];
	float distant0_color[3];
	float distant0_dir[3];
	float shadow_color[3];
	struct openforge_bake_light lights[OPENFORGE_MAX_BAKE_LIGHTS];

	/* Lightmaps */
	struct openforge_lightmap_grade grade;
	struct openforge_lightmap_rebake_opts rebake;
	int auto_relightmap_on_sky;

	/* Sound (Ambient Looping, EAX Reverb, Sound Scenery) */
	int bg_sound_override;
	char bg_sound_path[256];
	char bg_sound_map[256];
	int sound_cluster_target; /* -1 = all clusters */
	int snde_preset;
	int snde_override;
	float snde_room_intensity;
	float snde_decay_time;
	float snde_reflections;
	float snde_reverb;
	float snde_diffusion;
	float snde_density;
	struct openforge_sound_scenery_entry ssce[OPENFORGE_ENV_MAX_SSCE];

	/* Weather & Wind */
	int weather_override;
	char weather_tag_path[256];
	char weather_source_map[256];
	float weather_density;
	float weather_flake_scale;
	int wind_override;
	char wind_tag_path[256];
	char wind_source_map[256];
	float wind_azimuth_deg;
	float wind_speed;
	float wind_dir[3];
	float wind_vel_min;
	float wind_vel_max;

	/* BSP Surface Materials ('senv') & Toggleable Snow Frost Overlay */
	int mat_swaps_enabled;
	struct openforge_env_mat_swap mat_swaps[OPENFORGE_ENV_MAX_MAT_SWAPS];
	int frost_override;
	float frost_strength;
	float frost_tint[3];
	float frost_upward_bias;

	/* 1-Click Dynamic Day/Night Cycle & Moving Sun */
	struct openforge_day_night_state day_night;
};

struct forge_byte_buf;

struct openforge_env_state *openforge_env_get_mut(void);
struct openforge_env_state const *openforge_env_get(void);

void openforge_env_reset(void);
void openforge_env_level_reset(void);
void openforge_env_apply_twilight_preset(void);
void openforge_env_apply_nightfall_preset(void);
void openforge_env_apply_winter_blizzard_preset(void);
void openforge_env_apply_day_night_preset(void);
void openforge_env_apply_live(void);
void openforge_env_tick_live(float dt_sec, int in_monitor_mode);

void openforge_env_menu_open(void);
void openforge_env_menu_open_tab(int tab);
void openforge_env_on_sky_switched(long new_sky_tag, int is_map_default);
int openforge_env_rebake_from_active_sky(void);
void openforge_env_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
int openforge_env_toggle_lightmap_before_after(void);
void openforge_env_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_env_render_3d(void);
int openforge_env_pick_bake_light(float cam_x, float cam_y, float cam_z, float fx, float fy, float fz);
int openforge_env_move_bake_light(int idx, float x, float y, float z);
int openforge_env_adjust_bake_light(int idx, float d_radius, float d_intensity, float d_cone, float const *opt_dir);
void openforge_env_on_bake_light_grab_begin(int idx);
void openforge_env_on_bake_light_dragging(int idx);
void openforge_env_on_bake_light_moved(int idx);
int openforge_env_bake_light_info(int idx, float out_pos[3], float *out_radius, float *out_intensity, int *out_is_spot);
float openforge_env_bake_light_cone_cos(int idx);
int openforge_env_get_outdoor_fog_override(float out_rgb[3], float *out_density, float *out_start, float *out_opaque);
void openforge_env_restore_bake_light_state(int idx, struct openforge_bake_light const *state);
int openforge_env_delete_bake_light_undoable(int idx);
void openforge_env_select_bake_light(int idx);
void openforge_3d_history_record_bake_light(
	int light_idx,
	struct openforge_bake_light const *before,
	struct openforge_bake_light const *after);

/* Persistence (.ofproj lines) */
void openforge_env_write_ofproj(FILE *f);
int openforge_env_parse_ofproj_line(char const *line);

/* Vanilla CE v609 map baking hook */
int openforge_env_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	char const *base_map_path);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_ENV_STUDIO_H */
