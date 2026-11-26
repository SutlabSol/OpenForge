/*
 * OPENFORGE_ENV_STUDIO.H
 *
 * Phase 3: World & Environment Studio (Sky, Fog, Lighting, Lightmaps, Sound, Weather).
 * All edits apply live in-engine and bake natively into vanilla CE v609 .map files.
 */

#ifndef OPENFORGE_ENV_STUDIO_H
#define OPENFORGE_ENV_STUDIO_H

#include "openforge_lightmap.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_ENV_MAX_SSCE 64
#define OPENFORGE_ENV_MAX_TAG_CHOICES 128

enum openforge_env_tab
{
	OPENFORGE_ENV_TAB_SKY = 0,
	OPENFORGE_ENV_TAB_FOG,
	OPENFORGE_ENV_TAB_LIGHTING,
	OPENFORGE_ENV_TAB_LIGHTMAPS,
	OPENFORGE_ENV_TAB_SOUND,
	OPENFORGE_ENV_TAB_WEATHER,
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

struct openforge_env_state
{
	/* Sky */
	int sky_override;
	char sky_tag_path[256];
	char sky_source_map[256];
	int sky_cluster_target; /* -1 = all clusters */
	float sun_tint[3];
	float sun_intensity;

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
	int wind_override;
	float wind_dir[3];
	float wind_vel_min;
	float wind_vel_max;
};

struct forge_byte_buf;

struct openforge_env_state *openforge_env_get_mut(void);
struct openforge_env_state const *openforge_env_get(void);

void openforge_env_reset(void);
void openforge_env_level_reset(void);
void openforge_env_apply_twilight_preset(void);
void openforge_env_apply_nightfall_preset(void);
void openforge_env_apply_live(void);

void openforge_env_menu_open(void);
void openforge_env_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_env_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
void openforge_env_render_3d(void);

/* Persistence (.ofproj lines) */
void openforge_env_write_ofproj(FILE *f);
int openforge_env_parse_ofproj_line(char const *line);

/* Vanilla CE v609 map baking hook */
int openforge_env_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_ENV_STUDIO_H */
