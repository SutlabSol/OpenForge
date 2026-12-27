/*
 * OPENFORGE_ENV_STUDIO.C
 *
 * World & Environment Studio implementation.
 * 7-tab OF_PANEL_LEFT_COMPACT UI: SKY | FOG | SUN | LIGHTMAPS | SOUND | WEATHER | MATERIALS.
 * - Live cross-map Sky swapping + Cloud drift/density modulation ('schi'/'scex')
 * - Sun Azimuth/Elevation, 3D Sun/Shadow Gizmo & Synchronized Terrain + Dynamic Shadows
 * - Outdoor/Indoor Atmospheric Fog + Planar Fog safety fallback
 * - Lightmap Color Grading, Collision-Ray Re-Bake & Radiosity Normal Sync
 * - Cluster Ambience ('lsnd'), EAX Reverb ('snde') & Sound Scenery ('ssce')
 * - Live Weather ('rain') & Wind ('wind') hot-reload + outdoor cluster binding
 * - BSP Surface Material ('senv') Swaps + Toggleable Snow Frost Overlay
 * - 1-click WINTER BLIZZARD preset with independent toggles, full .ofproj round-trip,
 *   and vanilla CE v609 baking via openforge_cb_import_donor_tag_ex().
 */

#include "cseries.h"
#include "errors.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "render/render.h"
#include "models/model_definitions.h"
#include "shaders/shader_texture_animation.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "scenario/fog_definitions.h"
#include "sound/sound_environment_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "openforge_engine.h"
#include "openforge_stock_index.h"
#include "openforge_map_settings.h"
#include "openforge_ui_panels.h"
#include "openforge_cache_builder.h"
#include "openforge_env_studio.h"
#include "openforge_lightmap_gpu.h"
#include "openforge_autosave.h"

extern unsigned long tag_get_group_tag(long tag_index);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef malloc
#undef calloc
#undef realloc
#undef free

extern uint32_t openforge_cb_active_tag_base(void);
#define OF_CE_TAG_BASE openforge_cb_active_tag_base()
#define EV_DEG_TO_RAD 0.0174532925f
#define EV_MAX_CAP_CLOUD 24
#define EV_MAX_CAP_RAIN_TYPES 8
#define EV_MAX_CAP_CLUSTERS 512

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

struct ev_weather_palette_entry
{
	char name[32];
	struct tag_reference particle_system;
	word pad30;
	short runtime_particle_system_global_function_index;
	char particle_system_global_function_name[32];
	long particle_system_unused[11];
	struct tag_reference wind;
	real_vector3d wind_direction;
	real wind_magnitude;
	word padA0;
	short wind_global_function_index;
	char wind_global_function_name[32];
	long wind_unused[11];
};

typedef char ev_verify_wp_size[sizeof(struct ev_weather_palette_entry) == 0xF0 ? 1 : -1];

struct ev_sky_light_raw
{
	struct tag_reference lens_flare;
	char marker_name[32];
	byte unused30[0x38];
	real_euler_angles2d direction;
	byte unused70[0x4];
};

typedef char ev_verify_sky_light_size[sizeof(struct ev_sky_light_raw) == 0x74 ? 1 : -1];

/* Helpers exposed by openforge_cache_builder.c */
extern void openforge_cb_ensure_tag_names_relocated(struct forge_byte_buf *out, uint32_t tag_data_offset);
extern int16_t openforge_cb_ensure_palette(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	int32_t tag_idx);
extern uint32_t openforge_cb_append_element(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t elem_sz);
extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);
extern uint32_t openforge_cb_alloc_bsp_block_space(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	int32_t bsp_index,
	uint32_t byte_size,
	uint32_t *out_block_va);

/* Engine weather / wind hot-reload & 3D helpers */
extern void *cache_files_tag_instances(long *count);
extern struct data_array *weather_particle_data;
extern void weather_particle_systems_dispose_from_old_map(void);
extern void weather_particle_systems_initialize_for_new_map(void);
extern void wind_dispose_from_old_map(void);
extern void wind_initialize_for_new_map(void);
extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);

static struct openforge_env_state s_env;
static int s_env_initialized = 0;
static long s_last_relight_sky_tag = NONE;
static long s_last_relight_bsp = NONE;

struct snde_preset_def
{
	char const *name;
	float room;
	float decay;
	float refl;
	float rev;
	float diff;
	float dens;
};

static struct snde_preset_def const s_snde_presets[OPENFORGE_SNDE_PRESET_COUNT] = {
	{ "MAP DEFAULT",     0.0f,  1.0f,  0.0f,  0.0f, 1.0f, 1.0f },
	{ "OUTDOOR CANYON", -0.35f, 2.4f, -0.45f,-0.25f,0.75f,0.65f },
	{ "STONE HALL",     -0.15f, 3.1f, -0.20f, 0.0f, 0.85f,0.90f },
	{ "METAL CORRIDOR", -0.10f, 1.6f, -0.05f,-0.10f,0.90f,1.00f },
	{ "CAVERN",         -0.20f, 4.5f, -0.15f,-0.05f,0.70f,0.80f },
	{ "UNDERWATER",     -0.60f, 1.9f, -0.75f,-0.20f,0.50f,1.00f },
	{ "CUSTOM",         -0.20f, 2.0f, -0.25f,-0.15f,0.80f,0.85f }
};

struct of_tag_choice
{
	char tag_path[256];
	char source_map[256];
	long loaded_tag_index;
};

static struct
{
	int tab;
	int row_cursor[OPENFORGE_ENV_TAB_COUNT];
	int row_scroll[OPENFORGE_ENV_TAB_COUNT];
	int lmap_submode;
	int sel_light;
	int picking_active;
	uint32_t pick_group;
	int pick_mat_slot;
	int pick_target; /* 0 = primary sky tab, 1 = cycle tab night sky, 2 = cycle tab day sky */
	struct of_tag_choice picks[OPENFORGE_ENV_MAX_TAG_CHOICES];
	int pick_count;
	int pick_cursor;
	int pick_scroll;
	char status_line[128];
} s_env_ui;

/* Reversible per-level baselines */
struct ev_sky_cap
{
	long sky_idx;
	int has_fog;
	struct sky_atmospheric_fog outdoor_fog;
	struct sky_atmospheric_fog indoor_fog;
	int has_light0;
	char marker[32];
	float yaw;
	float pitch;
};

static struct
{
	int captured_level;
	struct structure_bsp const *captured_bsp_ptr;
	int has_sky_light0;
	float orig_sky_yaw;
	float orig_sky_pitch;
	char orig_sky_marker[32];

	struct ev_sky_cap sky_caps[16];
	int sky_cap_count;
	long last_applied_sky_idx;
	struct openforge_env_state stock_seed;

	int has_wp;
	long orig_wp_count;
	void *orig_wp_addr;
	struct ev_weather_palette_entry orig_wp0;
	struct ev_weather_palette_entry fallback_wp;

	int orig_cluster_count;
	int16_t orig_cluster_wp[EV_MAX_CAP_CLUSTERS];

	long rain_cap_idx;
	int rain_cap_count;
	float rain_c0[EV_MAX_CAP_RAIN_TYPES];
	float rain_c1[EV_MAX_CAP_RAIN_TYPES];
	float rain_r0[EV_MAX_CAP_RAIN_TYPES];
	float rain_r1[EV_MAX_CAP_RAIN_TYPES];

	struct
	{
		long shdr_idx;
		int valid;
		float u_period, v_period, u_scale, v_scale, map_u, map_v;
	} cloud_caps[EV_MAX_CAP_CLOUD];
	int cloud_cap_count;

	struct
	{
		long orig_idx;
		char orig_path[256];
		float orig_mat_color[3];
		int has_color;
	} mat_caps[OPENFORGE_ENV_MAX_MAT_SWAPS];
	int mat_cap_count;

	struct
	{
		int li;
		int mi;
		long orig_shader_idx;
	} bsp_mats[512];
	int bsp_mat_count;

	long orig_sky_idx;
	int orig_fog_valid;
	struct sky_atmospheric_fog orig_outdoor_fog;
	struct sky_atmospheric_fog orig_indoor_fog;
	int orig_fog_plane0_valid;
	float orig_fog_plane0_d;
	uint8_t orig_default_lighting[256];
	size_t orig_default_lighting_sz;
	int orig_snde_valid;
	float orig_snde_room, orig_snde_decay, orig_snde_refl, orig_snde_rev, orig_snde_diff, orig_snde_dens;

	int prev_sky_override;
	int prev_sun_override;
	int prev_sun_sync_dynamic_shadows;
	int prev_outdoor_override;
	int prev_indoor_override;
	int prev_planar_override;
	int prev_bsp_light_override;
	int prev_snde_override;

	int weather_dirty_init;
	uint32_t last_wthr_hash;
} s_cap;

static struct
{
	int light_idx;
	int moved;
	float last_pos[3];
	float last_dir[3];
	float last_radius;
	float last_intensity;
	float last_cone;
	float union_min[3];
	float union_max[3];
	double last_preview_ms;
} s_bake_drag = { -1 };

static char const *const s_snow_senv_presets[] = {
	"levels\\b40\\shaders\\b40_cliff_snow",
	"levels\\b40\\shaders\\b40_cliff_wall",
	"levels\\b40\\shaders\\b40_cliff_ice",
	"levels\\b40\\shaders\\b40_cliff_iceb"
};

/* ---------- little-endian helpers */

static uint16_t ev_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t ev_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t ev_rs32(void const *p)
{
	return (int32_t)ev_r32(p);
}

static float ev_rf32(void const *p)
{
	uint32_t u = ev_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void ev_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void ev_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void ev_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	ev_w32(p, u);
}

static float ev_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static char const *ev_short_path(char const *p)
{
	char const *s = p ? strrchr(p, '\\') : NULL;
	char const *f = p ? strrchr(p, '/') : NULL;
	char const *cut = (s && f) ? ((s > f) ? s : f) : (s ? s : f);
	return cut ? cut + 1 : (p ? p : "");
}

static int ev_stristr(char const *hay, char const *ndl)
{
	size_t nl;
	char const *p;
	if (!hay || !ndl || !ndl[0]) return 0;
	nl = strlen(ndl);
	for (p = hay; *p; p++)
	{
		size_t i = 0;
		while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)ndl[i]))
			i++;
		if (i == nl) return 1;
	}
	return 0;
}

static void ev_sun_dir_from_angles(float az_deg, float elev_deg, float out_dir[3])
{
	float az = az_deg * EV_DEG_TO_RAD;
	float el = elev_deg * EV_DEG_TO_RAD;
	float ce = cosf(el);
	out_dir[0] = ce * cosf(az);
	out_dir[1] = ce * sinf(az);
	out_dir[2] = sinf(el);
}

static int ev_split_pipes(char const *src, char out_tok[][260], int max_tok)
{
	int cnt = 0;
	char const *p = src;
	if (!src || max_tok <= 0)
		return 0;
	while (cnt < max_tok)
	{
		char const *bar = strchr(p, '|');
		size_t len = bar ? (size_t)(bar - p) : strlen(p);
		if (!bar)
		{
			while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n'))
				len--;
		}
		if (len >= 260u) len = 259u;
		memcpy(out_tok[cnt], p, len);
		out_tok[cnt][len] = '\0';
		cnt++;
		if (!bar) break;
		p = bar + 1;
	}
	return cnt;
}

static uint32_t ev_hash_str(uint32_t h, char const *s)
{
	if (!s) return h;
	while (*s)
		h = (h * 16777619u) ^ (uint8_t)tolower((unsigned char)(*s++));
	return h;
}

/* ---------- state access & presets */

static void ev_ensure_init(void)
{
	if (!s_env_initialized)
		openforge_env_reset();
}

struct openforge_env_state *openforge_env_get_mut(void)
{
	ev_ensure_init();
	return &s_env;
}

struct openforge_env_state const *openforge_env_get(void)
{
	ev_ensure_init();
	return &s_env;
}

static void ev_fill_defaults(struct openforge_env_state *dst)
{
	memset(dst, 0, sizeof(*dst));
	dst->sky_cluster_target = -1;
	dst->sun_tint[0] = 1.0f; dst->sun_tint[1] = 1.0f; dst->sun_tint[2] = 1.0f;
	dst->sun_intensity = 1.0f;
	dst->sun_azimuth_deg = 45.0f;
	dst->sun_elevation_deg = 42.0f;
	dst->sun_shadow_strength = 0.85f;
	dst->sun_sync_lightmap = 1;
	dst->sun_sync_dynamic_shadows = 1;
	dst->sun_show_gizmo = 1;

	dst->cloud_density = 1.0f;
	dst->cloud_drift_speed = 1.0f;
	dst->cloud_drift_angle_deg = 35.0f;
	dst->cloud_tint[0] = 1.0f; dst->cloud_tint[1] = 1.0f; dst->cloud_tint[2] = 1.0f;

	dst->outdoor_color[0] = 0.55f; dst->outdoor_color[1] = 0.62f; dst->outdoor_color[2] = 0.72f;
	dst->outdoor_density = 0.50f;
	dst->outdoor_start = 8.0f;
	dst->outdoor_opaque = 140.0f;
	dst->indoor_color[0] = 0.45f; dst->indoor_color[1] = 0.50f; dst->indoor_color[2] = 0.60f;
	dst->indoor_density = 0.60f;
	dst->indoor_start = 4.0f;
	dst->indoor_opaque = 75.0f;
	dst->planar_color[0] = 0.15f; dst->planar_color[1] = 0.25f; dst->planar_color[2] = 0.35f;
	dst->planar_density = 0.85f;

	dst->ambient_color[0] = 0.18f; dst->ambient_color[1] = 0.20f; dst->ambient_color[2] = 0.26f;
	dst->distant0_color[0] = 0.90f; dst->distant0_color[1] = 0.85f; dst->distant0_color[2] = 0.78f;
	dst->distant0_dir[0] = 0.45f; dst->distant0_dir[1] = 0.45f; dst->distant0_dir[2] = -0.77f;
	dst->shadow_color[0] = 0.08f; dst->shadow_color[1] = 0.10f; dst->shadow_color[2] = 0.15f;

	openforge_lightmap_grade_defaults(&dst->grade);
	openforge_lightmap_rebake_defaults(&dst->rebake);
	dst->auto_relightmap_on_sky = 1;

	dst->sound_cluster_target = -1;
	dst->snde_preset = OPENFORGE_SNDE_MAP_DEFAULT;
	dst->snde_room_intensity = -0.25f;
	dst->snde_decay_time = 2.0f;
	dst->snde_reflections = -0.30f;
	dst->snde_reverb = -0.15f;
	dst->snde_diffusion = 0.80f;
	dst->snde_density = 0.80f;

	dst->weather_density = 1.0f;
	dst->weather_flake_scale = 1.0f;
	dst->wind_azimuth_deg = 35.0f;
	dst->wind_speed = 1.0f;
	dst->wind_dir[0] = 0.7f; dst->wind_dir[1] = 0.5f; dst->wind_dir[2] = -0.2f;
	dst->wind_vel_min = 4.0f;
	dst->wind_vel_max = 12.0f;

	dst->frost_strength = 0.35f;
	dst->frost_tint[0] = 0.88f; dst->frost_tint[1] = 0.93f; dst->frost_tint[2] = 1.0f;
	dst->frost_upward_bias = 0.75f;

	openforge_dn_fill_defaults(&dst->day_night);
}

static void ev_set_defaults_only(void)
{
	ev_fill_defaults(&s_env);
	s_env_initialized = 1;
}

void openforge_env_reset(void)
{
	s_bake_drag.light_idx = -1;
	s_bake_drag.moved = 0;
	s_bake_drag.last_preview_ms = 0.0;
	openforge_dn_restore_live(s_cap.orig_sky_idx);
	if (s_cap.captured_level)
	{
		s_env = s_cap.stock_seed;
		s_env_initialized = 1;
	}
	else
	{
		ev_set_defaults_only();
	}
	s_last_relight_sky_tag = NONE;
	s_last_relight_bsp = NONE;
	if (s_cap.captured_level && global_scenario_try_and_get() != NULL)
	{
		s_cap.weather_dirty_init = 1;
		s_cap.last_wthr_hash = 0;
		openforge_lightmap_reset_live();
		openforge_env_apply_live();
	}
}

void openforge_env_level_reset(void)
{
	openforge_dn_level_reset();
	openforge_lightmap_level_reset();
	ev_set_defaults_only();
	memset(&s_env_ui, 0, sizeof(s_env_ui));
	memset(&s_cap, 0, sizeof(s_cap));
	s_bake_drag.light_idx = -1;
	s_bake_drag.moved = 0;
	s_bake_drag.last_preview_ms = 0.0;
	s_cap.rain_cap_idx = NONE;
	s_cap.orig_sky_idx = NONE;
	s_cap.last_applied_sky_idx = NONE;
	ev_fill_defaults(&s_cap.stock_seed);
	s_last_relight_sky_tag = NONE;
	s_last_relight_bsp = NONE;
}

void openforge_env_apply_twilight_preset(void)
{
	ev_ensure_init();
	s_env.sun_override = 1;
	s_env.sun_azimuth_deg = 215.0f;
	s_env.sun_elevation_deg = 22.0f;
	s_env.sun_intensity = 0.75f;
	s_env.sun_shadow_strength = 0.85f;
	s_env.sun_sync_dynamic_shadows = 1;

	s_env.outdoor_override = 1;
	s_env.outdoor_color[0] = 0.22f;
	s_env.outdoor_color[1] = 0.28f;
	s_env.outdoor_color[2] = 0.52f;
	s_env.outdoor_density = 0.72f;
	s_env.outdoor_start = 12.0f;
	s_env.outdoor_opaque = 135.0f;

	s_env.indoor_override = 1;
	s_env.indoor_color[0] = 0.12f;
	s_env.indoor_color[1] = 0.16f;
	s_env.indoor_color[2] = 0.30f;
	s_env.indoor_density = 0.65f;
	s_env.indoor_start = 4.0f;
	s_env.indoor_opaque = 65.0f;

	s_env.bsp_light_override = 1;
	s_env.ambient_color[0] = 0.10f;
	s_env.ambient_color[1] = 0.14f;
	s_env.ambient_color[2] = 0.28f;
	s_env.distant0_color[0] = 0.42f;
	s_env.distant0_color[1] = 0.52f;
	s_env.distant0_color[2] = 0.85f;
	s_env.shadow_color[0] = 0.06f;
	s_env.shadow_color[1] = 0.08f;
	s_env.shadow_color[2] = 0.20f;

	s_env.grade.enabled = 1;
	s_env.grade.tint[0] = 0.62f;
	s_env.grade.tint[1] = 0.72f;
	s_env.grade.tint[2] = 1.15f;
	s_env.grade.exposure = 0.72f;
	s_env.grade.gamma = 0.95f;
	s_env.grade.contrast = 1.15f;
	s_env.grade.saturation = 1.05f;
	s_env.grade.shadow_lift = 0.04f;

	s_env.rebake.sky_top[0] = 0.12f;
	s_env.rebake.sky_top[1] = 0.18f;
	s_env.rebake.sky_top[2] = 0.44f;
	s_env.rebake.sun_color[0] = 0.48f;
	s_env.rebake.sun_color[1] = 0.58f;
	s_env.rebake.sun_color[2] = 0.95f;
	s_env.rebake.sun_intensity = 0.65f;

	s_env.snde_preset = OPENFORGE_SNDE_OUTDOOR_CANYON;
	s_env.snde_override = 1;
	s_env.snde_room_intensity = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].room;
	s_env.snde_decay_time = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].decay;
	s_env.snde_reflections = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].refl;
	s_env.snde_reverb = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].rev;
	s_env.snde_diffusion = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].diff;
	s_env.snde_density = s_snde_presets[OPENFORGE_SNDE_OUTDOOR_CANYON].dens;
}

void openforge_env_apply_nightfall_preset(void)
{
	ev_ensure_init();
	openforge_env_apply_twilight_preset();
	s_env.sun_elevation_deg = 12.0f;
	s_env.sun_intensity = 0.40f;
	s_env.outdoor_color[0] = 0.06f;
	s_env.outdoor_color[1] = 0.08f;
	s_env.outdoor_color[2] = 0.18f;
	s_env.outdoor_density = 0.85f;
	s_env.outdoor_opaque = 100.0f;
	s_env.grade.tint[0] = 0.45f;
	s_env.grade.tint[1] = 0.55f;
	s_env.grade.tint[2] = 0.95f;
	s_env.grade.exposure = 0.48f;
	s_env.grade.shadow_lift = 0.02f;
}

static void ev_set_mat_swap_slot(char const *orig_shader, char const *new_shader, char const *source_map)
{
	int i, empty = -1;
	if (!orig_shader || !orig_shader[0])
		return;
	for (i = 0; i < OPENFORGE_ENV_MAX_MAT_SWAPS; i++)
	{
		if (s_env.mat_swaps[i].active && _stricmp(s_env.mat_swaps[i].orig_shader, orig_shader) == 0)
		{
			snprintf(s_env.mat_swaps[i].new_shader, sizeof(s_env.mat_swaps[i].new_shader), "%s", new_shader ? new_shader : "");
			snprintf(s_env.mat_swaps[i].source_map, sizeof(s_env.mat_swaps[i].source_map), "%s", source_map ? source_map : "");
			s_env.mat_swaps[i].active = (new_shader && new_shader[0]) ? 1 : 0;
			return;
		}
		if (!s_env.mat_swaps[i].active && empty < 0)
			empty = i;
	}
	if (empty >= 0 && new_shader && new_shader[0])
	{
		s_env.mat_swaps[empty].active = 1;
		snprintf(s_env.mat_swaps[empty].orig_shader, sizeof(s_env.mat_swaps[empty].orig_shader), "%s", orig_shader);
		snprintf(s_env.mat_swaps[empty].new_shader, sizeof(s_env.mat_swaps[empty].new_shader), "%s", new_shader);
		snprintf(s_env.mat_swaps[empty].source_map, sizeof(s_env.mat_swaps[empty].source_map), "%s", source_map ? source_map : "");
	}
}

void openforge_env_apply_winter_blizzard_preset(void)
{
	int i;
	ev_ensure_init();

	/* 1. Snow Skybox + Overcast Clouds (each independently toggleable) */
	s_env.sky_override = 1;
	snprintf(s_env.sky_tag_path, sizeof(s_env.sky_tag_path), "levels\\b40\\b40 snowy sky");
	snprintf(s_env.sky_source_map, sizeof(s_env.sky_source_map), "maps/b40.map");

	s_env.cloud_override = 1;
	s_env.cloud_density = 1.35f;
	s_env.cloud_drift_speed = 1.80f;
	s_env.cloud_drift_angle_deg = 240.0f;
	s_env.cloud_tint[0] = 0.88f; s_env.cloud_tint[1] = 0.94f; s_env.cloud_tint[2] = 1.00f;

	/* 2. Winter Low-Angle Sun & Cool Crisp Shadows */
	s_env.sun_override = 1;
	s_env.sun_azimuth_deg = 225.0f;
	s_env.sun_elevation_deg = 24.0f;
	s_env.sun_intensity = 0.92f;
	s_env.sun_shadow_strength = 0.80f;
	s_env.sun_sync_lightmap = 1;
	s_env.sun_sync_dynamic_shadows = 1;
	s_env.sun_tint[0] = 0.88f; s_env.sun_tint[1] = 0.94f; s_env.sun_tint[2] = 1.00f;

	/* 3. Cold Pale-Blue Atmospheric Fog */
	s_env.outdoor_override = 1;
	s_env.outdoor_color[0] = 0.66f; s_env.outdoor_color[1] = 0.74f; s_env.outdoor_color[2] = 0.84f;
	s_env.outdoor_density = 0.68f;
	s_env.outdoor_start = 10.0f;
	s_env.outdoor_opaque = 115.0f;

	/* 4. Winter Terrain Lighting & Frost Lightmap Grade */
	s_env.bsp_light_override = 1;
	s_env.ambient_color[0] = 0.34f; s_env.ambient_color[1] = 0.40f; s_env.ambient_color[2] = 0.50f;
	s_env.distant0_color[0] = 0.80f; s_env.distant0_color[1] = 0.88f; s_env.distant0_color[2] = 1.00f;
	s_env.shadow_color[0] = 0.16f; s_env.shadow_color[1] = 0.22f; s_env.shadow_color[2] = 0.34f;
	ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, s_env.rebake.sun_dir);
	s_env.distant0_dir[0] = -s_env.rebake.sun_dir[0];
	s_env.distant0_dir[1] = -s_env.rebake.sun_dir[1];
	s_env.distant0_dir[2] = -s_env.rebake.sun_dir[2];

	s_env.grade.enabled = 1;
	s_env.grade.tint[0] = 0.86f; s_env.grade.tint[1] = 0.95f; s_env.grade.tint[2] = 1.12f;
	s_env.grade.exposure = 1.05f;
	s_env.grade.gamma = 0.96f;
	s_env.grade.contrast = 1.04f;
	s_env.grade.saturation = 0.82f;
	s_env.grade.shadow_lift = 0.08f;

	/* 5. Falling Snow + Blizzard Wind */
	s_env.weather_override = 1;
	snprintf(s_env.weather_tag_path, sizeof(s_env.weather_tag_path), "levels\\b40\\snow");
	snprintf(s_env.weather_source_map, sizeof(s_env.weather_source_map), "maps/b40.map");
	s_env.weather_density = 1.40f;
	s_env.weather_flake_scale = 1.15f;

	s_env.wind_override = 1;
	snprintf(s_env.wind_tag_path, sizeof(s_env.wind_tag_path), "levels\\b30\\outside");
	snprintf(s_env.wind_source_map, sizeof(s_env.wind_source_map), "maps/b40.map");
	s_env.wind_azimuth_deg = 240.0f;
	s_env.wind_speed = 1.80f;
	s_env.wind_dir[0] = cosf(240.0f * EV_DEG_TO_RAD);
	s_env.wind_dir[1] = sinf(240.0f * EV_DEG_TO_RAD);
	s_env.wind_dir[2] = -0.15f;
	s_env.wind_vel_min = 6.0f;
	s_env.wind_vel_max = 16.0f;

	/* 6. Real Snow / Ice BSP Material Swaps + Frost Overlay */
	s_env.mat_swaps_enabled = 1;
	memset(s_env.mat_swaps, 0, sizeof(s_env.mat_swaps));
	ev_set_mat_swap_slot("levels\\test\\bloodgulch\\shaders\\blood ground", "levels\\b40\\shaders\\b40_cliff_snow", "maps/b40.map");
	ev_set_mat_swap_slot("levels\\test\\bloodgulch\\shaders\\cap_cliff01b", "levels\\b40\\shaders\\b40_cliff_wall", "maps/b40.map");
	ev_set_mat_swap_slot("levels\\test\\beavercreek\\shaders\\beavercreek boulder", "levels\\b40\\shaders\\b40_cliff_ice", "maps/b40.map");
	for (i = 0; i < s_cap.mat_cap_count; i++)
	{
		char const *op = s_cap.mat_caps[i].orig_path;
		if (ev_stristr(op, "ground") || ev_stristr(op, "dirt") || ev_stristr(op, "grass") || ev_stristr(op, "sand"))
			ev_set_mat_swap_slot(op, "levels\\b40\\shaders\\b40_cliff_snow", "maps/b40.map");
		else if (ev_stristr(op, "cliff") || ev_stristr(op, "wall") || ev_stristr(op, "rock"))
			ev_set_mat_swap_slot(op, "levels\\b40\\shaders\\b40_cliff_wall", "maps/b40.map");
		else if (ev_stristr(op, "boulder"))
			ev_set_mat_swap_slot(op, "levels\\b40\\shaders\\b40_cliff_ice", "maps/b40.map");
	}

	s_env.frost_override = 1;
	s_env.frost_strength = 0.38f;
	s_env.frost_tint[0] = 0.88f; s_env.frost_tint[1] = 0.93f; s_env.frost_tint[2] = 1.00f;
	s_env.frost_upward_bias = 0.75f;
}

static void ev_build_effective_grade(struct openforge_lightmap_grade *out_grade);
static long ev_active_day_sky_idx(void);

static void ev_start_neutral_twilight_rebake(void)
{
	struct openforge_lightmap_grade eff;
	if (s_env.day_night.lighting_style == OF_DN_LIGHT_SKY_ONLY)
		return;
	s_env.rebake.active = 1;
	s_env.rebake.blend = 1.0f;
	s_env.rebake.use_sky_radiosity = 0;
	if (s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
	{
		/* True midnight zero-sun base so orbiting Sun & Moon lights cast all directional shadows */
		float zero_dir[3] = { 0.0f, 0.0f, 1.0f };
		float zero_sun[3] = { 0.0f, 0.0f, 0.0f };
		float night_amb[3] = { 0.04f, 0.05f, 0.09f };
		float night_sh[3] = { 0.02f, 0.03f, 0.05f };
		s_env.rebake.midnight_zero_sun = 1;
		s_env.rebake.sky_top[0] = 0.035f; s_env.rebake.sky_top[1] = 0.045f; s_env.rebake.sky_top[2] = 0.085f;
		s_env.rebake.sky_ground[0] = 0.025f; s_env.rebake.sky_ground[1] = 0.032f; s_env.rebake.sky_ground[2] = 0.055f;
		s_env.rebake.sun_intensity = 0.0f;
		s_env.rebake.bounce_strength = 0.0f;
		s_env.rebake.sky_ao_strength = 0.15f;
		s_env.rebake.keep_interior_lamps = 0.0f;
		openforge_lightmap_sync_dynamic_normals_live(
			zero_dir, zero_sun, night_amb, night_sh, 0.0f);
	}
	else
	{
		s_env.rebake.midnight_zero_sun = 0;
		s_env.rebake.sky_top[0] = 0.18f; s_env.rebake.sky_top[1] = 0.22f; s_env.rebake.sky_top[2] = 0.34f;
		s_env.rebake.sky_ground[0] = 0.08f; s_env.rebake.sky_ground[1] = 0.09f; s_env.rebake.sky_ground[2] = 0.12f;
		s_env.rebake.sun_intensity = 0.12f;
		s_env.rebake.bounce_strength = 0.10f;
		s_env.rebake.sky_ao_strength = 0.70f;
		s_env.rebake.keep_interior_lamps = 0.60f;
	}
	ev_build_effective_grade(&eff);
	if (!openforge_lightmap_rebake_begin(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff))
		openforge_lightmap_rebake_live(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff);
}

void openforge_env_apply_day_night_preset(void)
{
	ev_ensure_init();
	s_env.day_night.enabled = 1;
	s_env.day_night.preview_speed_idx = 2; /* 10x live preview so motion is visible immediately */
	if (s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
	{
		s_env.sun_override = 0;
		s_env.bsp_light_override = 0;
	}
	openforge_dn_apply_live(&s_env.day_night, ev_active_day_sky_idx());
	if (s_env.day_night.auto_twilight_lightmap)
		ev_start_neutral_twilight_rebake();
	s_env_ui.tab = OPENFORGE_ENV_TAB_CYCLE;
	s_env_ui.row_cursor[OPENFORGE_ENV_TAB_CYCLE] = 14; /* highlight Preview Time Scrub */
	snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
		"1-Click Day/Night Cycle ACTIVE (Vanilla CE v609 compatible, 60s-30m)");
}

void openforge_env_tick_live(float dt_sec, int in_monitor_mode)
{
	ev_ensure_init();
	openforge_dn_tick_live(&s_env.day_night, dt_sec, in_monitor_mode);
}

/* ---------- tag enumeration & live application */

struct ev_tag_inst
{
	long group_tag;
	long parent_group_tags[2];
	long tag_index;
	char *name;
	void *base_address;
	unsigned long unused[2];
};

static long ev_find_loaded_tag(uint32_t group, char const *path)
{
	long cnt = 0, i;
	struct ev_tag_inst const *inst = (struct ev_tag_inst const *)cache_files_tag_instances(&cnt);
	if (!inst || !path || !path[0])
		return NONE;
	for (i = 0; i < cnt; i++)
	{
		if ((uint32_t)inst[i].group_tag == group && inst[i].name && _stricmp(inst[i].name, path) == 0)
			return inst[i].tag_index;
	}
	return NONE;
}

static char const *ev_find_loaded_tag_name(long tag_index)
{
	long cnt = 0, i;
	struct ev_tag_inst const *inst = (struct ev_tag_inst const *)cache_files_tag_instances(&cnt);
	if (!inst || tag_index == NONE)
		return NULL;
	for (i = 0; i < cnt; i++)
	{
		if (inst[i].tag_index == tag_index && inst[i].name && inst[i].name[0])
			return inst[i].name;
	}
	return NULL;
}

static struct ev_sky_cap const *ev_capture_sky_baseline(long sky_idx, struct sky const *sk)
{
	int i;
	struct ev_sky_cap *sc;
	struct tag_block *lights_blk;

	if (sky_idx == NONE || !sk)
		return NULL;
	for (i = 0; i < s_cap.sky_cap_count; i++)
	{
		if (s_cap.sky_caps[i].sky_idx == sky_idx)
			return &s_cap.sky_caps[i];
	}
	if (s_cap.sky_cap_count >= (int)(sizeof(s_cap.sky_caps) / sizeof(s_cap.sky_caps[0])))
		return NULL;
	sc = &s_cap.sky_caps[s_cap.sky_cap_count++];
	memset(sc, 0, sizeof(*sc));
	sc->sky_idx = sky_idx;
	sc->has_fog = 1;
	sc->outdoor_fog = sk->outdoor_fog;
	sc->indoor_fog = sk->indoor_fog;
	lights_blk = (struct tag_block *)((uint8_t *)sk + 0xC4u);
	if (lights_blk->count > 0 && lights_blk->address)
	{
		struct ev_sky_light_raw const *sl = (struct ev_sky_light_raw const *)lights_blk->address;
		sc->has_light0 = 1;
		sc->yaw = sl->direction.yaw;
		sc->pitch = sl->direction.pitch;
		memcpy(sc->marker, sl->marker_name, 32);
	}
	return sc;
}

static void ev_capture_live_baselines(struct scenario *scnr, struct structure_bsp *sbsp)
{
	int i;
	int need_bsp = (sbsp && s_cap.captured_bsp_ptr != sbsp);
	if (!s_cap.captured_level)
	{
		s_cap.captured_level = 1;
		ev_fill_defaults(&s_cap.stock_seed);
		s_cap.last_applied_sky_idx = NONE;

		s_cap.orig_sky_idx = NONE;
		if (scnr && scnr->sky_references.count > 0)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference);
			struct sky *sk = (sref && sref->index != NONE) ? sky_definition_get(sref->index) : NULL;
			if (sref)
				s_cap.orig_sky_idx = sref->index;
			if (sk)
			{
				struct ev_sky_cap const *sc = ev_capture_sky_baseline(s_cap.orig_sky_idx, sk);
				struct tag_block *lights_blk = (struct tag_block *)((uint8_t *)sk + 0xC4u);
				(void)sc;
				s_cap.orig_fog_valid = 1;
				s_cap.orig_outdoor_fog = sk->outdoor_fog;
				s_cap.orig_indoor_fog = sk->indoor_fog;
				s_cap.stock_seed.outdoor_color[0] = sk->outdoor_fog.color.red;
				s_cap.stock_seed.outdoor_color[1] = sk->outdoor_fog.color.green;
				s_cap.stock_seed.outdoor_color[2] = sk->outdoor_fog.color.blue;
				s_cap.stock_seed.outdoor_density = sk->outdoor_fog.maximum_density;
				s_cap.stock_seed.outdoor_start = sk->outdoor_fog.start_distance;
				s_cap.stock_seed.outdoor_opaque = sk->outdoor_fog.opaque_distance;
				s_cap.stock_seed.indoor_color[0] = sk->indoor_fog.color.red;
				s_cap.stock_seed.indoor_color[1] = sk->indoor_fog.color.green;
				s_cap.stock_seed.indoor_color[2] = sk->indoor_fog.color.blue;
				s_cap.stock_seed.indoor_density = sk->indoor_fog.maximum_density;
				s_cap.stock_seed.indoor_start = sk->indoor_fog.start_distance;
				s_cap.stock_seed.indoor_opaque = sk->indoor_fog.opaque_distance;
				if (lights_blk->count > 0 && lights_blk->address)
				{
					struct ev_sky_light_raw *sl = (struct ev_sky_light_raw *)lights_blk->address;
					s_cap.has_sky_light0 = 1;
					s_cap.orig_sky_yaw = sl->direction.yaw;
					s_cap.orig_sky_pitch = sl->direction.pitch;
					memcpy(s_cap.orig_sky_marker, sl->marker_name, 32);
					s_cap.stock_seed.sun_azimuth_deg = fmodf(sl->direction.yaw / EV_DEG_TO_RAD + 360.0f, 360.0f);
					s_cap.stock_seed.sun_elevation_deg = ev_clampf(fabsf(sl->direction.pitch / EV_DEG_TO_RAD), 5.0f, 89.0f);
				}
			}
		}
	}
	else if (!need_bsp)
	{
		return;
	}

	if (sbsp)
	{
		s_cap.captured_bsp_ptr = sbsp;
		s_cap.has_wp = 1;
		s_cap.orig_wp_count = sbsp->weather_palette.count;
		s_cap.orig_wp_addr = sbsp->weather_palette.address;
		if (sbsp->weather_palette.count > 0 && sbsp->weather_palette.address)
		{
			memcpy(&s_cap.orig_wp0, sbsp->weather_palette.address, sizeof(s_cap.orig_wp0));
			s_cap.stock_seed.wind_speed = ev_clampf(s_cap.orig_wp0.wind_magnitude, 0.0f, 4.0f);
			if (fabsf(s_cap.orig_wp0.wind_direction.i) > 1e-4f || fabsf(s_cap.orig_wp0.wind_direction.j) > 1e-4f)
			{
				s_cap.stock_seed.wind_azimuth_deg = fmodf(
					atan2f(s_cap.orig_wp0.wind_direction.j, s_cap.orig_wp0.wind_direction.i) / EV_DEG_TO_RAD + 360.0f,
					360.0f);
			}
		}

		s_cap.orig_fog_plane0_valid = 0;
		if (sbsp->fog_planes.count > 0)
		{
			struct structure_fog_plane *fp = TAG_BLOCK_GET_ELEMENT(&sbsp->fog_planes, 0, struct structure_fog_plane);
			if (fp)
			{
				s_cap.orig_fog_plane0_valid = 1;
				s_cap.orig_fog_plane0_d = fp->plane.d;
			}
		}

		s_cap.orig_default_lighting_sz = sizeof(sbsp->default_lighting);
		if (s_cap.orig_default_lighting_sz > sizeof(s_cap.orig_default_lighting))
			s_cap.orig_default_lighting_sz = sizeof(s_cap.orig_default_lighting);
		memcpy(s_cap.orig_default_lighting, &sbsp->default_lighting, s_cap.orig_default_lighting_sz);
		s_cap.stock_seed.ambient_color[0] = sbsp->default_lighting.ambient_color.red;
		s_cap.stock_seed.ambient_color[1] = sbsp->default_lighting.ambient_color.green;
		s_cap.stock_seed.ambient_color[2] = sbsp->default_lighting.ambient_color.blue;
		if (sbsp->default_lighting.distant_light_count > 0)
		{
			s_cap.stock_seed.distant0_color[0] = sbsp->default_lighting.distant_lights[0].color.red;
			s_cap.stock_seed.distant0_color[1] = sbsp->default_lighting.distant_lights[0].color.green;
			s_cap.stock_seed.distant0_color[2] = sbsp->default_lighting.distant_lights[0].color.blue;
			s_cap.stock_seed.distant0_dir[0] = sbsp->default_lighting.distant_lights[0].direction.i;
			s_cap.stock_seed.distant0_dir[1] = sbsp->default_lighting.distant_lights[0].direction.j;
			s_cap.stock_seed.distant0_dir[2] = sbsp->default_lighting.distant_lights[0].direction.k;
		}
		s_cap.stock_seed.shadow_color[0] = sbsp->default_lighting.shadow_color.red;
		s_cap.stock_seed.shadow_color[1] = sbsp->default_lighting.shadow_color.green;
		s_cap.stock_seed.shadow_color[2] = sbsp->default_lighting.shadow_color.blue;

		s_cap.orig_snde_valid = 0;
		for (i = 0; i < sbsp->sound_environment_palette.count; i++)
		{
			struct structure_sound_environment_palette_entry *pe =
				TAG_BLOCK_GET_ELEMENT(&sbsp->sound_environment_palette, i, struct structure_sound_environment_palette_entry);
			if (pe && pe->sound_environment.index != NONE)
			{
				struct sound_environment_definition *sd = sound_environment_definition_get(pe->sound_environment.index);
				if (sd)
				{
					s_cap.orig_snde_valid = 1;
					s_cap.orig_snde_room = sd->room_intensity;
					s_cap.orig_snde_decay = sd->decay_time;
					s_cap.orig_snde_refl = sd->reflections_intensity;
					s_cap.orig_snde_rev = sd->reverb_intensity;
					s_cap.orig_snde_diff = sd->diffusion;
					s_cap.orig_snde_dens = sd->density;
					s_cap.stock_seed.snde_room_intensity = sd->room_intensity;
					s_cap.stock_seed.snde_decay_time = sd->decay_time;
					s_cap.stock_seed.snde_reflections = sd->reflections_intensity;
					s_cap.stock_seed.snde_reverb = sd->reverb_intensity;
					s_cap.stock_seed.snde_diffusion = sd->diffusion;
					s_cap.stock_seed.snde_density = sd->density;
					break;
				}
			}
		}

		s_cap.orig_cluster_count = (sbsp->clusters.count < EV_MAX_CAP_CLUSTERS) ? (int)sbsp->clusters.count : EV_MAX_CAP_CLUSTERS;
		for (i = 0; i < s_cap.orig_cluster_count; i++)
		{
			struct structure_cluster *cl = TAG_BLOCK_GET_ELEMENT(&sbsp->clusters, i, struct structure_cluster);
			s_cap.orig_cluster_wp[i] = cl ? cl->weather_palette_index : -1;
		}

		/* Capture unique BSP environment shader materials AND exact per-(li,mi) shader slots */
		s_cap.mat_cap_count = 0;
		s_cap.bsp_mat_count = 0;
		for (i = 0; i < sbsp->lightmaps.count; i++)
		{
			struct structure_lightmap *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, i, struct structure_lightmap);
			int mi;
			if (!lm) continue;
			for (mi = 0; mi < lm->materials.count; mi++)
			{
				struct structure_material *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
				char const *nm;
				int k, dup = 0;
				if (!mat || mat->shader.index == NONE) continue;
				if (s_cap.bsp_mat_count < 512)
				{
					s_cap.bsp_mats[s_cap.bsp_mat_count].li = i;
					s_cap.bsp_mats[s_cap.bsp_mat_count].mi = mi;
					s_cap.bsp_mats[s_cap.bsp_mat_count].orig_shader_idx = mat->shader.index;
					s_cap.bsp_mat_count++;
				}
				nm = ev_find_loaded_tag_name(mat->shader.index);
				if (!nm || !nm[0]) continue;
				for (k = 0; k < s_cap.mat_cap_count; k++)
				{
					if (s_cap.mat_caps[k].orig_idx == mat->shader.index)
					{
						dup = 1;
						break;
					}
				}
				if (!dup && s_cap.mat_cap_count < OPENFORGE_ENV_MAX_MAT_SWAPS)
				{
					void *sd = ((uint32_t)tag_get_group_tag(mat->shader.index) == 'senv')
						? tag_get('senv', mat->shader.index) : NULL;
					s_cap.mat_caps[s_cap.mat_cap_count].orig_idx = mat->shader.index;
					snprintf(s_cap.mat_caps[s_cap.mat_cap_count].orig_path,
						sizeof(s_cap.mat_caps[s_cap.mat_cap_count].orig_path), "%s", nm);
					if (sd)
					{
						s_cap.mat_caps[s_cap.mat_cap_count].has_color = 1;
						s_cap.mat_caps[s_cap.mat_cap_count].orig_mat_color[0] = ev_rf32((uint8_t *)sd + 0x10Cu);
						s_cap.mat_caps[s_cap.mat_cap_count].orig_mat_color[1] = ev_rf32((uint8_t *)sd + 0x110u);
						s_cap.mat_caps[s_cap.mat_cap_count].orig_mat_color[2] = ev_rf32((uint8_t *)sd + 0x114u);
					}
					s_cap.mat_cap_count++;
				}
			}
		}
	}

	/* Seed active UI sliders from captured stock baselines whenever overrides are OFF */
	if (!s_env.outdoor_override)
	{
		memcpy(s_env.outdoor_color, s_cap.stock_seed.outdoor_color, sizeof(s_env.outdoor_color));
		s_env.outdoor_density = s_cap.stock_seed.outdoor_density;
		s_env.outdoor_start = s_cap.stock_seed.outdoor_start;
		s_env.outdoor_opaque = s_cap.stock_seed.outdoor_opaque;
	}
	if (!s_env.indoor_override)
	{
		memcpy(s_env.indoor_color, s_cap.stock_seed.indoor_color, sizeof(s_env.indoor_color));
		s_env.indoor_density = s_cap.stock_seed.indoor_density;
		s_env.indoor_start = s_cap.stock_seed.indoor_start;
		s_env.indoor_opaque = s_cap.stock_seed.indoor_opaque;
	}
	if (!s_env.sun_override)
	{
		s_env.sun_azimuth_deg = s_cap.stock_seed.sun_azimuth_deg;
		s_env.sun_elevation_deg = s_cap.stock_seed.sun_elevation_deg;
		s_env.sun_intensity = s_cap.stock_seed.sun_intensity;
		s_env.sun_shadow_strength = s_cap.stock_seed.sun_shadow_strength;
	}
	if (!s_env.bsp_light_override)
	{
		memcpy(s_env.ambient_color, s_cap.stock_seed.ambient_color, sizeof(s_env.ambient_color));
		memcpy(s_env.distant0_color, s_cap.stock_seed.distant0_color, sizeof(s_env.distant0_color));
		memcpy(s_env.distant0_dir, s_cap.stock_seed.distant0_dir, sizeof(s_env.distant0_dir));
		memcpy(s_env.shadow_color, s_cap.stock_seed.shadow_color, sizeof(s_env.shadow_color));
	}
	if (!s_env.snde_override)
	{
		s_env.snde_room_intensity = s_cap.stock_seed.snde_room_intensity;
		s_env.snde_decay_time = s_cap.stock_seed.snde_decay_time;
		s_env.snde_reflections = s_cap.stock_seed.snde_reflections;
		s_env.snde_reverb = s_cap.stock_seed.snde_reverb;
		s_env.snde_diffusion = s_cap.stock_seed.snde_diffusion;
		s_env.snde_density = s_cap.stock_seed.snde_density;
	}
	if (!s_env.wind_override)
	{
		s_env.wind_azimuth_deg = s_cap.stock_seed.wind_azimuth_deg;
		s_env.wind_speed = s_cap.stock_seed.wind_speed;
	}
}

static void ev_apply_clouds_live(struct scenario *scnr)
{
	int si, mi;
	if (!scnr || scnr->sky_references.count <= 0)
		return;
	for (si = 0; si < scnr->sky_references.count; si++)
	{
		struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, si, struct tag_reference);
		struct sky *sk;
		struct tag_reference *mdl_ref;
		struct model *mdl;
		if (!sref || sref->index == NONE) continue;
		sk = sky_definition_get(sref->index);
		if (!sk) continue;
		mdl_ref = (struct tag_reference *)sk; /* model at +0x00 of struct sky */
		if (mdl_ref->index == NONE) continue;
		mdl = model_definition_get(mdl_ref->index);
		if (!mdl || mdl->shaders.count <= 0) continue;

		for (mi = 0; mi < mdl->shaders.count; mi++)
		{
			uint8_t *ms = (uint8_t *)mdl->shaders.address + (size_t)mi * 0x20u;
			struct tag_reference *sh_ref = (struct tag_reference *)ms;
			uint32_t sg;
			void *sh_ptr;
			struct tag_block *maps_blk;
			int ci;
			if (!sh_ref || sh_ref->index == NONE) continue;
			sg = (uint32_t)tag_get_group_tag(sh_ref->index);
			if (sg != 'schi' && sg != 'scex') continue;
			sh_ptr = tag_get(sg, sh_ref->index);
			if (!sh_ptr) continue;
			maps_blk = (struct tag_block *)((uint8_t *)sh_ptr + 0x54u);
			if (maps_blk->count <= 0 || !maps_blk->address) continue;

			for (ci = 0; ci < maps_blk->count && ci < 4; ci++)
			{
				uint8_t *m_ptr = (uint8_t *)maps_blk->address + (size_t)ci * 0xDCu;
				struct shader_texture_animation *anim = (struct shader_texture_animation *)(m_ptr + 0xA4u);
				int cap_i = -1, k;
				long cap_key = (long)(((uint32_t)(sh_ref->index & 0xFFFF) * 16u) + (uint32_t)ci);
				for (k = 0; k < s_cap.cloud_cap_count; k++)
				{
					if (s_cap.cloud_caps[k].shdr_idx == cap_key)
					{
						cap_i = k;
						break;
					}
				}
				if (cap_i < 0 && s_cap.cloud_cap_count < EV_MAX_CAP_CLOUD)
				{
					cap_i = s_cap.cloud_cap_count++;
					s_cap.cloud_caps[cap_i].shdr_idx = cap_key;
					s_cap.cloud_caps[cap_i].valid = 1;
					s_cap.cloud_caps[cap_i].u_period = anim->u_period;
					s_cap.cloud_caps[cap_i].v_period = anim->v_period;
					s_cap.cloud_caps[cap_i].u_scale = anim->u_scale;
					s_cap.cloud_caps[cap_i].v_scale = anim->v_scale;
					s_cap.cloud_caps[cap_i].map_u = ev_rf32(m_ptr + 0x54u);
					s_cap.cloud_caps[cap_i].map_v = ev_rf32(m_ptr + 0x58u);
				}
				if (cap_i >= 0)
				{
					if (s_env.cloud_override)
					{
						float spd = ev_clampf(s_env.cloud_drift_speed, 0.05f, 5.0f);
						float ang = s_env.cloud_drift_angle_deg * EV_DEG_TO_RAD;
						float cu = cosf(ang), su = sinf(ang);
						float dens = ev_clampf(s_env.cloud_density, 0.25f, 2.5f);
						float bp_u = (fabsf(s_cap.cloud_caps[cap_i].u_period) > 0.01f) ? s_cap.cloud_caps[cap_i].u_period : 40.0f;
						float bp_v = (fabsf(s_cap.cloud_caps[cap_i].v_period) > 0.01f) ? s_cap.cloud_caps[cap_i].v_period : 40.0f;
						anim->u_period = (fabsf(cu) > 0.1f) ? (bp_u / (spd * cu)) : 9999.0f;
						anim->v_period = (fabsf(su) > 0.1f) ? (bp_v / (spd * su)) : 9999.0f;
						if (anim->u_scale == 0.0f && s_env.cloud_drift_speed > 0.1f)
							anim->u_scale = s_cap.cloud_caps[cap_i].u_scale;
						ev_wf32(m_ptr + 0x54u, s_cap.cloud_caps[cap_i].map_u * dens);
						ev_wf32(m_ptr + 0x58u, s_cap.cloud_caps[cap_i].map_v * dens);
					}
					else
					{
						anim->u_period = s_cap.cloud_caps[cap_i].u_period;
						anim->v_period = s_cap.cloud_caps[cap_i].v_period;
						anim->u_scale = s_cap.cloud_caps[cap_i].u_scale;
						anim->v_scale = s_cap.cloud_caps[cap_i].v_scale;
						ev_wf32(m_ptr + 0x54u, s_cap.cloud_caps[cap_i].map_u);
						ev_wf32(m_ptr + 0x58u, s_cap.cloud_caps[cap_i].map_v);
					}
				}
			}
		}
	}
}

static void ev_restore_captured_rain_tag(void)
{
	if (s_cap.rain_cap_idx != NONE && s_cap.rain_cap_count > 0)
	{
		uint8_t *rain_ptr = (uint8_t *)tag_get('rain', s_cap.rain_cap_idx);
		if (rain_ptr)
		{
			struct tag_block *pt_blk = (struct tag_block *)(rain_ptr + 0x24u);
			int ti;
			for (ti = 0; ti < s_cap.rain_cap_count && ti < pt_blk->count && pt_blk->address; ti++)
			{
				uint8_t *pt = (uint8_t *)pt_blk->address + (size_t)ti * 0x25Cu;
				ev_wf32(pt + 0xA4u, s_cap.rain_c0[ti]);
				ev_wf32(pt + 0xA8u, s_cap.rain_c1[ti]);
				ev_wf32(pt + 0xFCu, s_cap.rain_r0[ti]);
				ev_wf32(pt + 0x100u, s_cap.rain_r1[ti]);
			}
		}
	}
}

static void ev_apply_weather_wind_live(struct structure_bsp *sbsp)
{
	uint32_t h = 2166136261u;
	long rain_idx = NONE, wind_idx = NONE;
	struct ev_weather_palette_entry *wp0;
	int i;

	if (!sbsp)
		return;

	h = (h * 16777619u) ^ (uint32_t)(s_env.weather_override ? 1 : 0);
	h = (h * 16777619u) ^ (uint32_t)(s_env.wind_override ? 1 : 0);
	h = ev_hash_str(h, s_env.weather_tag_path);
	h = ev_hash_str(h, s_env.wind_tag_path);
	h = (h * 16777619u) ^ (uint32_t)(int)(s_env.weather_density * 100.0f + 0.5f);
	h = (h * 16777619u) ^ (uint32_t)(int)(s_env.weather_flake_scale * 100.0f + 0.5f);
	h = (h * 16777619u) ^ (uint32_t)(int)(s_env.wind_azimuth_deg * 10.0f + 0.5f);
	h = (h * 16777619u) ^ (uint32_t)(int)(s_env.wind_speed * 100.0f + 0.5f);

	if (!s_env.weather_override && !s_env.wind_override)
	{
		if (s_cap.weather_dirty_init && h != s_cap.last_wthr_hash)
		{
			ev_restore_captured_rain_tag();
			s_cap.fallback_wp.particle_system.index = NONE;
			s_cap.fallback_wp.wind.index = NONE;
			sbsp->weather_palette.count = s_cap.orig_wp_count;
			sbsp->weather_palette.address = s_cap.orig_wp_addr;
			if (s_cap.orig_wp_count > 0 && s_cap.orig_wp_addr)
				memcpy(s_cap.orig_wp_addr, &s_cap.orig_wp0, sizeof(s_cap.orig_wp0));
			for (i = 0; i < s_cap.orig_cluster_count && i < sbsp->clusters.count; i++)
			{
				struct structure_cluster *cl = TAG_BLOCK_GET_ELEMENT(&sbsp->clusters, i, struct structure_cluster);
				if (cl) cl->weather_palette_index = s_cap.orig_cluster_wp[i];
			}
			if (weather_particle_data)
			{
				weather_particle_systems_dispose_from_old_map();
				weather_particle_systems_initialize_for_new_map();
				wind_dispose_from_old_map();
				wind_initialize_for_new_map();
			}
			s_cap.weather_dirty_init = 0;
			s_cap.last_wthr_hash = h;
		}
		return;
	}

	if (s_env.weather_override && s_env.weather_tag_path[0])
	{
		rain_idx = ev_find_loaded_tag('rain', s_env.weather_tag_path);
		if (rain_idx == NONE)
		{
			uint32_t act = 'rain';
			rain_idx = forge_resolve_engine_tag('rain', s_env.weather_tag_path, &act);
		}
	}
	if (s_env.wind_override && s_env.wind_tag_path[0])
	{
		wind_idx = ev_find_loaded_tag('wind', s_env.wind_tag_path);
		if (wind_idx == NONE)
		{
			uint32_t act = 'wind';
			wind_idx = forge_resolve_engine_tag('wind', s_env.wind_tag_path, &act);
		}
	}

	if (sbsp->weather_palette.count <= 0 || !sbsp->weather_palette.address)
	{
		memset(&s_cap.fallback_wp, 0, sizeof(s_cap.fallback_wp));
		s_cap.fallback_wp.particle_system.index = NONE;
		s_cap.fallback_wp.wind.index = NONE;
		sbsp->weather_palette.count = 1;
		sbsp->weather_palette.address = &s_cap.fallback_wp;
	}
	wp0 = (struct ev_weather_palette_entry *)sbsp->weather_palette.address;

	if (s_env.weather_override && rain_idx != NONE)
	{
		uint8_t *rain_ptr = (uint8_t *)tag_get('rain', rain_idx);
		wp0->particle_system.group_tag = 'rain';
		wp0->particle_system.index = rain_idx;
		if (rain_ptr)
		{
			struct tag_block *pt_blk = (struct tag_block *)(rain_ptr + 0x24u);
			int ti;
			if (s_cap.rain_cap_idx != rain_idx)
			{
				ev_restore_captured_rain_tag();
				s_cap.rain_cap_idx = rain_idx;
				s_cap.rain_cap_count = (pt_blk->count < EV_MAX_CAP_RAIN_TYPES) ? (int)pt_blk->count : EV_MAX_CAP_RAIN_TYPES;
				for (ti = 0; ti < s_cap.rain_cap_count && pt_blk->address; ti++)
				{
					uint8_t *pt = (uint8_t *)pt_blk->address + (size_t)ti * 0x25Cu;
					s_cap.rain_c0[ti] = ev_rf32(pt + 0xA4u);
					s_cap.rain_c1[ti] = ev_rf32(pt + 0xA8u);
					s_cap.rain_r0[ti] = ev_rf32(pt + 0xFCu);
					s_cap.rain_r1[ti] = ev_rf32(pt + 0x100u);
				}
			}
			for (ti = 0; ti < s_cap.rain_cap_count && pt_blk->address; ti++)
			{
				uint8_t *pt = (uint8_t *)pt_blk->address + (size_t)ti * 0x25Cu;
				ev_wf32(pt + 0xA4u, s_cap.rain_c0[ti] * s_env.weather_density);
				ev_wf32(pt + 0xA8u, s_cap.rain_c1[ti] * s_env.weather_density);
				ev_wf32(pt + 0xFCu, s_cap.rain_r0[ti] * s_env.weather_flake_scale);
				ev_wf32(pt + 0x100u, s_cap.rain_r1[ti] * s_env.weather_flake_scale);
			}
		}
	}
	else if (s_env.weather_override == 0)
	{
		ev_restore_captured_rain_tag();
		if (s_cap.orig_wp_count > 0)
			wp0->particle_system = s_cap.orig_wp0.particle_system;
		else
			wp0->particle_system.index = NONE;
	}

	if (s_env.wind_override)
	{
		float az = s_env.wind_azimuth_deg * EV_DEG_TO_RAD;
		if (wind_idx != NONE)
		{
			wp0->wind.group_tag = 'wind';
			wp0->wind.index = wind_idx;
		}
		wp0->wind_direction.i = cosf(az);
		wp0->wind_direction.j = sinf(az);
		wp0->wind_direction.k = -0.15f;
		wp0->wind_magnitude = s_env.wind_speed;
	}
	else
	{
		if (s_cap.orig_wp_count > 0)
		{
			wp0->wind = s_cap.orig_wp0.wind;
			wp0->wind_direction = s_cap.orig_wp0.wind_direction;
			wp0->wind_magnitude = s_cap.orig_wp0.wind_magnitude;
		}
		else
		{
			wp0->wind.index = NONE;
			wp0->wind_direction.i = 0.0f;
			wp0->wind_direction.j = 0.0f;
			wp0->wind_direction.k = 0.0f;
			wp0->wind_magnitude = 0.0f;
		}
	}

	/* Bind all outdoor sky-visible clusters to weather palette entry 0 */
	{
		int outdoor_found = 0;
		for (i = 0; i < sbsp->clusters.count; i++)
		{
			struct structure_cluster *cl = TAG_BLOCK_GET_ELEMENT(&sbsp->clusters, i, struct structure_cluster);
			if (cl && cl->sky_index >= 0) { outdoor_found = 1; break; }
		}
		for (i = 0; i < sbsp->clusters.count; i++)
		{
			struct structure_cluster *cl = TAG_BLOCK_GET_ELEMENT(&sbsp->clusters, i, struct structure_cluster);
			if (!cl) continue;
			if (!outdoor_found || cl->sky_index >= 0)
				cl->weather_palette_index = 0;
		}
	}

	if (weather_particle_data && (!s_cap.weather_dirty_init || h != s_cap.last_wthr_hash))
	{
		weather_particle_systems_dispose_from_old_map();
		weather_particle_systems_initialize_for_new_map();
		wind_dispose_from_old_map();
		wind_initialize_for_new_map();
		s_cap.weather_dirty_init = 1;
		s_cap.last_wthr_hash = h;
	}
}

static void ev_apply_materials_and_frost_live(struct structure_bsp *sbsp)
{
	int li, mi, k;
	if (!sbsp)
		return;

	/* Unconditionally restore all captured BSP surface shader slots first */
	for (k = 0; k < s_cap.bsp_mat_count; k++)
	{
		struct structure_lightmap *lm;
		struct structure_material *mat;
		int cli = s_cap.bsp_mats[k].li;
		int cmi = s_cap.bsp_mats[k].mi;
		if (cli < 0 || cli >= sbsp->lightmaps.count) continue;
		lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, cli, struct structure_lightmap);
		if (!lm || cmi < 0 || cmi >= lm->materials.count) continue;
		mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, cmi, struct structure_material);
		if (mat)
			mat->shader.index = s_cap.bsp_mats[k].orig_shader_idx;
	}

	if (s_env.mat_swaps_enabled)
	{
		for (li = 0; li < sbsp->lightmaps.count; li++)
		{
			struct structure_lightmap *lm = TAG_BLOCK_GET_ELEMENT(&sbsp->lightmaps, li, struct structure_lightmap);
			if (!lm) continue;
			for (mi = 0; mi < lm->materials.count; mi++)
			{
				struct structure_material *mat = TAG_BLOCK_GET_ELEMENT(&lm->materials, mi, struct structure_material);
				char const *nm;
				int s;
				if (!mat || mat->shader.index == NONE) continue;
				nm = ev_find_loaded_tag_name(mat->shader.index);
				if (!nm || !nm[0]) continue;
				for (s = 0; s < OPENFORGE_ENV_MAX_MAT_SWAPS; s++)
				{
					if (s_env.mat_swaps[s].active &&
						_stricmp(s_env.mat_swaps[s].orig_shader, nm) == 0 &&
						s_env.mat_swaps[s].new_shader[0])
					{
						long ni = ev_find_loaded_tag('senv', s_env.mat_swaps[s].new_shader);
						if (ni == NONE)
						{
							uint32_t act = 'senv';
							ni = forge_resolve_engine_tag('senv', s_env.mat_swaps[s].new_shader, &act);
						}
						if (ni != NONE)
							mat->shader.index = ni;
						break;
					}
				}
			}
		}
	}

	/* Apply reversible Frost tint on original BSP senv diffuse material_color */
	for (k = 0; k < s_cap.mat_cap_count; k++)
	{
		void *sd;
		if (!s_cap.mat_caps[k].has_color) continue;
		sd = tag_get('senv', s_cap.mat_caps[k].orig_idx);
		if (!sd) continue;
		if (s_env.frost_override)
		{
			float f = ev_clampf(s_env.frost_strength, 0.0f, 1.0f);
			int c;
			for (c = 0; c < 3; c++)
			{
				float v = s_cap.mat_caps[k].orig_mat_color[c] * (1.0f - f) + s_env.frost_tint[c] * f;
				ev_wf32((uint8_t *)sd + 0x10Cu + (uint32_t)c * 4u, v);
			}
		}
		else
		{
			ev_wf32((uint8_t *)sd + 0x10Cu, s_cap.mat_caps[k].orig_mat_color[0]);
			ev_wf32((uint8_t *)sd + 0x110u, s_cap.mat_caps[k].orig_mat_color[1]);
			ev_wf32((uint8_t *)sd + 0x114u, s_cap.mat_caps[k].orig_mat_color[2]);
		}
	}
}

static void ev_build_effective_grade(struct openforge_lightmap_grade *out_grade)
{
	*out_grade = s_env.grade;
	if (s_env.frost_override)
	{
		float fs = ev_clampf(s_env.frost_strength, 0.0f, 1.0f);
		int c;
		if (!out_grade->enabled)
			openforge_lightmap_grade_defaults(out_grade);
		out_grade->enabled = 1;
		for (c = 0; c < 3; c++)
			out_grade->tint[c] = out_grade->tint[c] * (1.0f - fs * 0.45f) + (s_env.frost_tint[c] * 1.15f) * (fs * 0.45f);
		out_grade->saturation = ev_clampf(out_grade->saturation * (1.0f - fs * 0.30f), 0.0f, 2.0f);
		out_grade->shadow_lift = ev_clampf(out_grade->shadow_lift + fs * 0.08f, 0.0f, 0.35f);
	}
}

void openforge_env_apply_live(void)
{
	struct scenario *scnr = global_scenario_try_and_get();
	struct structure_bsp *sbsp = global_structure_bsp_get();
	float sun_dir[3];
	int i;

	ev_ensure_init();
	if (!scnr)
		return;

	ev_capture_live_baselines(scnr, sbsp);

	/* 1. Sky selection + fog + sun direction + cloud edits */
	{
		int dn_dual_active = (s_env.day_night.enabled && s_env.day_night.mode == OF_DN_MODE_DUAL_SKY_BLEND) ? 1 : 0;
		if (s_env.sky_override && s_env.sky_tag_path[0])
		{
			if (!dn_dual_active)
			{
				long sky_idx = ev_find_loaded_tag('sky ', s_env.sky_tag_path);
				if (sky_idx == NONE)
				{
					uint32_t actual = 'sky ';
					sky_idx = forge_resolve_engine_tag('sky ', s_env.sky_tag_path, &actual);
				}
				if (sky_idx != NONE)
					forge_map_settings_set_tag(_forge_map_kind_sky, 0, sky_idx);
			}
		}
		else if (!s_env.sky_override && s_cap.prev_sky_override)
		{
			s_env.sky_tag_path[0] = '\0';
			s_env.sky_source_map[0] = '\0';
			if (!dn_dual_active)
			{
				forge_map_settings_set_tag(_forge_map_kind_sky, 0, NONE);
				if (scnr->sky_references.count > 0 && s_cap.orig_sky_idx != NONE)
				{
					struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference);
					if (sref)
						sref->index = s_cap.orig_sky_idx;
				}
				openforge_env_on_sky_switched(s_cap.orig_sky_idx, 1);
			}
		}
	}

	ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, sun_dir);

	if (scnr->sky_references.count > 0)
	{
		long cur_sky0 = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference)->index;
		int sky_changed = (cur_sky0 != s_cap.last_applied_sky_idx) ? 1 : 0;

		for (i = 0; i < scnr->sky_references.count; i++)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, i, struct tag_reference);
			struct sky *sk;
			struct ev_sky_cap const *sc;
			if (!sref || sref->index == NONE) continue;
			sk = sky_definition_get(sref->index);
			if (!sk) continue;
			sc = ev_capture_sky_baseline(sref->index, sk);

			if (s_env.outdoor_override)
			{
				sk->outdoor_fog.color.red = s_env.outdoor_color[0];
				sk->outdoor_fog.color.green = s_env.outdoor_color[1];
				sk->outdoor_fog.color.blue = s_env.outdoor_color[2];
				sk->outdoor_fog.maximum_density = s_env.outdoor_density;
				sk->outdoor_fog.start_distance = s_env.outdoor_start;
				sk->outdoor_fog.opaque_distance = s_env.outdoor_opaque;
			}
			else if ((s_cap.prev_outdoor_override || sky_changed) && sc && sc->has_fog)
			{
				sk->outdoor_fog = sc->outdoor_fog;
			}
			else if (!s_env.sky_override && s_cap.prev_outdoor_override && s_cap.orig_fog_valid)
			{
				sk->outdoor_fog = s_cap.orig_outdoor_fog;
			}
			if (s_env.indoor_override)
			{
				sk->indoor_fog.color.red = s_env.indoor_color[0];
				sk->indoor_fog.color.green = s_env.indoor_color[1];
				sk->indoor_fog.color.blue = s_env.indoor_color[2];
				sk->indoor_fog.maximum_density = s_env.indoor_density;
				sk->indoor_fog.start_distance = s_env.indoor_start;
				sk->indoor_fog.opaque_distance = s_env.indoor_opaque;
			}
			else if ((s_cap.prev_indoor_override || sky_changed) && sc && sc->has_fog)
			{
				sk->indoor_fog = sc->indoor_fog;
			}
			else if (!s_env.sky_override && s_cap.prev_indoor_override && s_cap.orig_fog_valid)
			{
				sk->indoor_fog = s_cap.orig_indoor_fog;
			}

			{
				struct tag_block *lights_blk = (struct tag_block *)((uint8_t *)sk + 0xC4u);
				int dn_dark = (s_env.day_night.enabled && s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 1 : 0;
				if (!dn_dark && lights_blk->count > 0 && lights_blk->address)
				{
					struct ev_sky_light_raw *sl = (struct ev_sky_light_raw *)lights_blk->address;
					if (s_env.sun_override)
					{
						sl->marker_name[0] = '\0';
						sl->direction.yaw = s_env.sun_azimuth_deg * EV_DEG_TO_RAD;
						sl->direction.pitch = s_env.sun_elevation_deg * EV_DEG_TO_RAD;
					}
					else if ((s_cap.prev_sun_override || sky_changed) && sc && sc->has_light0)
					{
						memcpy(sl->marker_name, sc->marker, 32);
						sl->direction.yaw = sc->yaw;
						sl->direction.pitch = sc->pitch;
					}
					else if (s_cap.has_sky_light0 && !s_env.sky_override)
					{
						memcpy(sl->marker_name, s_cap.orig_sky_marker, 32);
						sl->direction.yaw = s_cap.orig_sky_yaw;
						sl->direction.pitch = s_cap.orig_sky_pitch;
					}
				}
			}
		}
		s_cap.last_applied_sky_idx = cur_sky0;
	}

	ev_apply_clouds_live(scnr);

	if (s_env.outdoor_override)
	{
		forge_map_settings_set_fog(
			s_env.outdoor_color,
			s_env.outdoor_density,
			s_env.outdoor_start,
			s_env.outdoor_opaque,
			s_env.indoor_override ? 1 : 0,
			_forge_sky_auto);
	}
	else if (s_cap.prev_outdoor_override)
	{
		forge_map_settings_set_atmosphere(_forge_atmosphere_map_default);
	}

	/* 2. BSP Lighting, Sun-Synced Dynamic Shadows, Planar Fog, Reverb, Weather/Wind, Materials, Lightmaps */
	if (sbsp)
	{
		if ((s_cap.prev_sun_override && s_cap.prev_sun_sync_dynamic_shadows) &&
			!(s_env.sun_override && s_env.sun_sync_dynamic_shadows))
		{
			openforge_lightmap_restore_dynamic_normals_live();
		}

		if (s_env.bsp_light_override &&
			!(s_env.day_night.enabled && s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON))
		{
			sbsp->default_lighting.ambient_color.red = s_env.ambient_color[0];
			sbsp->default_lighting.ambient_color.green = s_env.ambient_color[1];
			sbsp->default_lighting.ambient_color.blue = s_env.ambient_color[2];
			if (sbsp->default_lighting.distant_light_count > 0)
			{
				sbsp->default_lighting.distant_lights[0].color.red = s_env.distant0_color[0] * s_env.sun_intensity;
				sbsp->default_lighting.distant_lights[0].color.green = s_env.distant0_color[1] * s_env.sun_intensity;
				sbsp->default_lighting.distant_lights[0].color.blue = s_env.distant0_color[2] * s_env.sun_intensity;
				sbsp->default_lighting.distant_lights[0].direction.i = s_env.sun_override ? -sun_dir[0] : s_env.distant0_dir[0];
				sbsp->default_lighting.distant_lights[0].direction.j = s_env.sun_override ? -sun_dir[1] : s_env.distant0_dir[1];
				sbsp->default_lighting.distant_lights[0].direction.k = s_env.sun_override ? -sun_dir[2] : s_env.distant0_dir[2];
			}
			sbsp->default_lighting.shadow_color.red = s_env.shadow_color[0];
			sbsp->default_lighting.shadow_color.green = s_env.shadow_color[1];
			sbsp->default_lighting.shadow_color.blue = s_env.shadow_color[2];
		}
		else if (s_cap.prev_bsp_light_override && s_cap.orig_default_lighting_sz > 0 &&
			!(s_env.day_night.enabled && s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON))
		{
			memcpy(&sbsp->default_lighting, s_cap.orig_default_lighting, s_cap.orig_default_lighting_sz);
		}

		if (s_env.sun_override && s_env.sun_sync_dynamic_shadows &&
			!(s_env.day_night.enabled && s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON))
		{
			float scaled_sun[3];
			scaled_sun[0] = s_env.distant0_color[0] * s_env.sun_intensity * s_env.sun_tint[0];
			scaled_sun[1] = s_env.distant0_color[1] * s_env.sun_intensity * s_env.sun_tint[1];
			scaled_sun[2] = s_env.distant0_color[2] * s_env.sun_intensity * s_env.sun_tint[2];
			openforge_lightmap_sync_dynamic_normals_live(
				sun_dir, scaled_sun, s_env.ambient_color, s_env.shadow_color, s_env.sun_shadow_strength);
		}

		if (sbsp->fog_planes.count > 0)
		{
			struct structure_fog_plane *fp = TAG_BLOCK_GET_ELEMENT(&sbsp->fog_planes, 0, struct structure_fog_plane);
			if (fp)
			{
				if (s_env.planar_override)
					fp->plane.d = (s_cap.orig_fog_plane0_valid ? s_cap.orig_fog_plane0_d : fp->plane.d) + s_env.planar_height_delta * 0.01f;
				else if (s_cap.prev_planar_override && s_cap.orig_fog_plane0_valid)
					fp->plane.d = s_cap.orig_fog_plane0_d;
			}
		}

		if (sbsp->sound_environment_palette.count > 0 && (s_env.snde_override || s_cap.prev_snde_override))
		{
			for (i = 0; i < sbsp->sound_environment_palette.count; i++)
			{
				struct structure_sound_environment_palette_entry *pe =
					TAG_BLOCK_GET_ELEMENT(&sbsp->sound_environment_palette, i, struct structure_sound_environment_palette_entry);
				if (pe && pe->sound_environment.index != NONE)
				{
					struct sound_environment_definition *sd = sound_environment_definition_get(pe->sound_environment.index);
					if (sd)
					{
						if (s_env.snde_override)
						{
							sd->room_intensity = s_env.snde_room_intensity;
							sd->decay_time = s_env.snde_decay_time;
							sd->reflections_intensity = s_env.snde_reflections;
							sd->reverb_intensity = s_env.snde_reverb;
							sd->diffusion = s_env.snde_diffusion;
							sd->density = s_env.snde_density;
						}
						else if (s_cap.orig_snde_valid)
						{
							sd->room_intensity = s_cap.orig_snde_room;
							sd->decay_time = s_cap.orig_snde_decay;
							sd->reflections_intensity = s_cap.orig_snde_refl;
							sd->reverb_intensity = s_cap.orig_snde_rev;
							sd->diffusion = s_cap.orig_snde_diff;
							sd->density = s_cap.orig_snde_dens;
						}
					}
				}
			}
		}

		ev_apply_weather_wind_live(sbsp);
		ev_apply_materials_and_frost_live(sbsp);

		{
			struct openforge_lightmap_grade eff_grade;
			ev_build_effective_grade(&eff_grade);
			openforge_lightmap_apply_live(&eff_grade, &s_env.rebake);
		}
	}

	if (s_env.day_night.enabled)
		openforge_dn_apply_live(&s_env.day_night, ev_active_day_sky_idx());
	else
		openforge_dn_restore_live(s_cap.orig_sky_idx);

	s_cap.prev_sky_override = s_env.sky_override;
	s_cap.prev_sun_override = s_env.sun_override;
	s_cap.prev_sun_sync_dynamic_shadows = s_env.sun_sync_dynamic_shadows;
	s_cap.prev_outdoor_override = s_env.outdoor_override;
	s_cap.prev_indoor_override = s_env.indoor_override;
	s_cap.prev_planar_override = s_env.planar_override;
	s_cap.prev_bsp_light_override = s_env.bsp_light_override;
	s_cap.prev_snde_override = s_env.snde_override;
}

static long ev_active_day_sky_idx(void)
{
	if (s_env.sky_override && s_env.sky_tag_path[0])
	{
		long sky_idx = ev_find_loaded_tag('sky ', s_env.sky_tag_path);
		if (sky_idx == NONE)
		{
			uint32_t actual = 'sky ';
			sky_idx = forge_resolve_engine_tag('sky ', s_env.sky_tag_path, &actual);
		}
		if (sky_idx != NONE)
			return sky_idx;
	}
	return s_cap.orig_sky_idx;
}

/* ---------- Cross-map tag picker population */

static void ev_open_tag_picker_ex(uint32_t group_tag, int mat_slot, int target)
{
	long cnt = 0, i;
	int sc, si;
	struct ev_tag_inst const *inst = (struct ev_tag_inst const *)cache_files_tag_instances(&cnt);

	s_env_ui.picking_active = 1;
	s_env_ui.pick_group = group_tag;
	s_env_ui.pick_mat_slot = mat_slot;
	s_env_ui.pick_target = target;
	s_env_ui.pick_count = 0;
	s_env_ui.pick_cursor = 0;
	s_env_ui.pick_scroll = 0;

	snprintf(s_env_ui.picks[0].tag_path, sizeof(s_env_ui.picks[0].tag_path),
		(group_tag == 'sky ' && target == 1) ? "<PROCEDURAL NIGHT SKY>" :
		((group_tag == 'sky ' && target == 2) ? "<MAP DEFAULT SKY>" : "<MAP DEFAULT / NONE>"));
	s_env_ui.picks[0].source_map[0] = '\0';
	s_env_ui.picks[0].loaded_tag_index = NONE;
	s_env_ui.pick_count = 1;

	for (i = 0; inst && i < cnt && s_env_ui.pick_count < OPENFORGE_ENV_MAX_TAG_CHOICES; i++)
	{
		if ((uint32_t)inst[i].group_tag == group_tag && inst[i].name && inst[i].name[0])
		{
			struct of_tag_choice *c = &s_env_ui.picks[s_env_ui.pick_count++];
			memset(c, 0, sizeof(*c));
			snprintf(c->tag_path, sizeof(c->tag_path), "%s", inst[i].name);
			c->loaded_tag_index = inst[i].tag_index;
		}
	}

	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	sc = openforge_stock_index_count();
	for (si = 0; si < sc && s_env_ui.pick_count < OPENFORGE_ENV_MAX_TAG_CHOICES; si++)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(si);
		int k, dup = 0;
		if (!e || e->group_tag != group_tag || !e->tag_path[0])
			continue;
		for (k = 0; k < s_env_ui.pick_count; k++)
		{
			if (_stricmp(s_env_ui.picks[k].tag_path, e->tag_path) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (!dup)
		{
			struct of_tag_choice *c = &s_env_ui.picks[s_env_ui.pick_count++];
			memset(c, 0, sizeof(*c));
			snprintf(c->tag_path, sizeof(c->tag_path), "%s", e->tag_path);
			snprintf(c->source_map, sizeof(c->source_map), "%s", e->source_file);
			c->loaded_tag_index = NONE;
		}
	}
}

static void ev_open_tag_picker(uint32_t group_tag, int mat_slot)
{
	ev_open_tag_picker_ex(group_tag, mat_slot, 0);
}

/* ---------- 3D Wireframes (Bake Lights, Sound Scenery, Sun/Shadow Ray Gizmo) */

void openforge_env_render_3d(void)
{
	int i;
	ev_ensure_init();
	if (g_forge.mode != _forge_mode_3d_monitor)
		return;

	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		struct openforge_bake_light const *lt = &s_env.lights[i];
		float r = lt->radius > 0.5f ? lt->radius : 4.0f;
		float a[3], b[3];
		if (!lt->active)
			continue;
		openforge_draw_world_diamond(lt->pos, 0.35f, 0 /* gold */);
		a[0] = lt->pos[0] - 0.8f; a[1] = lt->pos[1]; a[2] = lt->pos[2];
		b[0] = lt->pos[0] + 0.8f; b[1] = lt->pos[1]; b[2] = lt->pos[2];
		openforge_draw_world_line(a, b, 0, 1.0f);
		a[0] = lt->pos[0]; a[1] = lt->pos[1] - 0.8f; a[2] = lt->pos[2];
		b[0] = lt->pos[0]; b[1] = lt->pos[1] + 0.8f; b[2] = lt->pos[2];
		openforge_draw_world_line(a, b, 0, 1.0f);
		/* Concentric falloff radius rings (XY + XZ for point lights, or 8-rib cone for spotlight) */
		if (lt->type == OPENFORGE_LIGHT_SPOT)
		{
			float rr = (r > 24.0f) ? 24.0f : r;
			float dir_n[3], len_d, ux[3], vy[3], cone_len, half_rad, cos_a, sin_a;
			int seg;
			dir_n[0] = lt->dir[0]; dir_n[1] = lt->dir[1]; dir_n[2] = lt->dir[2];
			len_d = sqrtf(dir_n[0]*dir_n[0] + dir_n[1]*dir_n[1] + dir_n[2]*dir_n[2]);
			if (len_d < 0.001f) { dir_n[0] = 0.0f; dir_n[1] = 0.0f; dir_n[2] = -1.0f; }
			else { dir_n[0] /= len_d; dir_n[1] /= len_d; dir_n[2] /= len_d; }

			/* Orthonormal basis around spot dir */
			if (fabsf(dir_n[2]) < 0.9f)
			{
				ux[0] = -dir_n[1]; ux[1] = dir_n[0]; ux[2] = 0.0f;
			}
			else
			{
				ux[0] = 1.0f; ux[1] = 0.0f; ux[2] = 0.0f;
			}
			len_d = sqrtf(ux[0]*ux[0] + ux[1]*ux[1] + ux[2]*ux[2]);
			if (len_d > 0.0001f) { ux[0]/=len_d; ux[1]/=len_d; ux[2]/=len_d; }
			vy[0] = dir_n[1]*ux[2] - dir_n[2]*ux[1];
			vy[1] = dir_n[2]*ux[0] - dir_n[0]*ux[2];
			vy[2] = dir_n[0]*ux[1] - dir_n[1]*ux[0];

			cos_a = lt->cone_cos > 0.05f && lt->cone_cos < 0.99f ? lt->cone_cos : 0.72f;
			sin_a = sqrtf(1.0f - cos_a * cos_a);
			cone_len = rr * 0.65f;
			half_rad = cone_len * (sin_a / cos_a);
			if (half_rad > cone_len * 1.5f) half_rad = cone_len * 1.5f;

			b[0] = lt->pos[0] + dir_n[0] * cone_len;
			b[1] = lt->pos[1] + dir_n[1] * cone_len;
			b[2] = lt->pos[2] + dir_n[2] * cone_len;
			openforge_draw_world_line(lt->pos, b, 0, 1.8f);

			{
				float in_cos = cos_a + (1.0f - cos_a) * 0.35f;
				float in_rad = cone_len * (sqrtf(1.0f - in_cos * in_cos) / in_cos);
				if (in_rad > half_rad * 0.85f) in_rad = half_rad * 0.85f;
				for (seg = 0; seg < 8; seg++)
				{
					float a0 = ((float)seg / 8.0f) * 6.2831853f;
					float a1 = ((float)(seg + 1) / 8.0f) * 6.2831853f;
					float p0[3], p1[3], q0[3], q1[3];
					int col = (g_forge.active_modal == _forge_modal_env_studio && s_env_ui.tab == OPENFORGE_ENV_TAB_LIGHTMAPS && i == s_env_ui.sel_light) ? 1 : 0;
					p0[0] = b[0] + (ux[0] * cosf(a0) + vy[0] * sinf(a0)) * half_rad;
					p0[1] = b[1] + (ux[1] * cosf(a0) + vy[1] * sinf(a0)) * half_rad;
					p0[2] = b[2] + (ux[2] * cosf(a0) + vy[2] * sinf(a0)) * half_rad;
					p1[0] = b[0] + (ux[0] * cosf(a1) + vy[0] * sinf(a1)) * half_rad;
					p1[1] = b[1] + (ux[1] * cosf(a1) + vy[1] * sinf(a1)) * half_rad;
					p1[2] = b[2] + (ux[2] * cosf(a1) + vy[2] * sinf(a1)) * half_rad;
					openforge_draw_world_line(lt->pos, p0, col, 1.15f);
					openforge_draw_world_line(p0, p1, col, 1.15f);
					q0[0] = b[0] + (ux[0] * cosf(a0) + vy[0] * sinf(a0)) * in_rad;
					q0[1] = b[1] + (ux[1] * cosf(a0) + vy[1] * sinf(a0)) * in_rad;
					q0[2] = b[2] + (ux[2] * cosf(a0) + vy[2] * sinf(a0)) * in_rad;
					q1[0] = b[0] + (ux[0] * cosf(a1) + vy[0] * sinf(a1)) * in_rad;
					q1[1] = b[1] + (ux[1] * cosf(a1) + vy[1] * sinf(a1)) * in_rad;
					q1[2] = b[2] + (ux[2] * cosf(a1) + vy[2] * sinf(a1)) * in_rad;
					openforge_draw_world_line(q0, q1, 2, 1.0f);
				}
			}
		}
		else if (lt->type == OPENFORGE_LIGHT_DIRECTIONAL)
		{
			float dir_n[3], len_d;
			int col = (g_forge.active_modal == _forge_modal_env_studio && s_env_ui.tab == OPENFORGE_ENV_TAB_LIGHTMAPS && i == s_env_ui.sel_light) ? 1 : 0;
			dir_n[0] = lt->dir[0]; dir_n[1] = lt->dir[1]; dir_n[2] = lt->dir[2];
			len_d = sqrtf(dir_n[0]*dir_n[0] + dir_n[1]*dir_n[1] + dir_n[2]*dir_n[2]);
			if (len_d < 0.001f) { dir_n[0] = 0.0f; dir_n[1] = 0.0f; dir_n[2] = -1.0f; }
			else { dir_n[0] /= len_d; dir_n[1] /= len_d; dir_n[2] /= len_d; }
			b[0] = lt->pos[0] + dir_n[0] * 4.5f;
			b[1] = lt->pos[1] + dir_n[1] * 4.5f;
			b[2] = lt->pos[2] + dir_n[2] * 4.5f;
			openforge_draw_world_line(lt->pos, b, col, 2.0f);
			openforge_draw_world_diamond(b, 0.25f, col);
		}
		else
		{
			int seg;
			float rr = (r > 24.0f) ? 24.0f : r;
			int col = (g_forge.active_modal == _forge_modal_env_studio && s_env_ui.tab == OPENFORGE_ENV_TAB_LIGHTMAPS && i == s_env_ui.sel_light) ? 1 : 0;
			for (seg = 0; seg < 12; seg++)
			{
				float a0 = ((float)seg / 12.0f) * 6.2831853f;
				float a1 = ((float)(seg + 1) / 12.0f) * 6.2831853f;
				float p0[3] = { lt->pos[0] + cosf(a0) * rr, lt->pos[1] + sinf(a0) * rr, lt->pos[2] };
				float p1[3] = { lt->pos[0] + cosf(a1) * rr, lt->pos[1] + sinf(a1) * rr, lt->pos[2] };
				float q0[3] = { lt->pos[0] + cosf(a0) * (rr * 0.5f), lt->pos[1], lt->pos[2] + sinf(a0) * (rr * 0.5f) };
				float q1[3] = { lt->pos[0] + cosf(a1) * (rr * 0.5f), lt->pos[1], lt->pos[2] + sinf(a1) * (rr * 0.5f) };
				openforge_draw_world_line(p0, p1, col, 1.0f);
				openforge_draw_world_line(q0, q1, col, 0.9f);
			}
		}
	}

	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
	{
		if (s_env.ssce[i].active)
			openforge_draw_world_diamond(s_env.ssce[i].pos, 0.32f, 5 /* green */);
	}

	/* 3D Sun Aim & Shadow-Cast Ray Gizmo when editing SUN or sun_show_gizmo enabled */
	if (s_env.sun_show_gizmo &&
		((g_forge.active_modal == _forge_modal_env_studio && s_env_ui.tab == OPENFORGE_ENV_TAB_SUN) || s_env.sun_override))
	{
		float sun_dir[3], anchor[3], sun_tip[3], sh_tip[3], yaw_rad = g_forge.cam_yaw;
		ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, sun_dir);
		anchor[0] = g_forge.cam_x + cosf(yaw_rad) * 5.0f;
		anchor[1] = g_forge.cam_y + sinf(yaw_rad) * 5.0f;
		anchor[2] = g_forge.cam_z - 0.4f;
		sun_tip[0] = anchor[0] + sun_dir[0] * 2.2f;
		sun_tip[1] = anchor[1] + sun_dir[1] * 2.2f;
		sun_tip[2] = anchor[2] + sun_dir[2] * 2.2f;
		sh_tip[0] = anchor[0] - sun_dir[0] * 1.4f;
		sh_tip[1] = anchor[1] - sun_dir[1] * 1.4f;
		sh_tip[2] = anchor[2] - sun_dir[2] * 1.4f;
		openforge_draw_world_diamond(sun_tip, 0.28f, 0 /* gold sun */);
		openforge_draw_world_line(anchor, sun_tip, 0, 2.0f);
		openforge_draw_world_line(anchor, sh_tip, 2 /* shadow vector */, 1.5f);
	}

	openforge_dn_render_3d_gizmo(&s_env.day_night,
		s_env.sun_show_gizmo &&
		g_forge.active_modal == _forge_modal_env_studio &&
		s_env_ui.tab == OPENFORGE_ENV_TAB_CYCLE);
}

/* ---------- Modal UI Input & Drawing (OF_PANEL_LEFT_COMPACT, 8 Tabs) */

static char const *const s_tab_names[OPENFORGE_ENV_TAB_COUNT] = {
	"SKY", "FOG", "SUN", "CYCLE", "LIGHTMAPS", "SOUND", "WEATHER", "MATERIALS"
};

static int ev_tab_row_count(int tab)
{
	switch (tab)
	{
	case OPENFORGE_ENV_TAB_SKY: return 11;
	case OPENFORGE_ENV_TAB_FOG: return 11;
	case OPENFORGE_ENV_TAB_SUN: return 13;
	case OPENFORGE_ENV_TAB_CYCLE: return 23;
	case OPENFORGE_ENV_TAB_LIGHTMAPS: return s_env_ui.lmap_submode ? 9 : 22;
	case OPENFORGE_ENV_TAB_SOUND: return 7;
	case OPENFORGE_ENV_TAB_WEATHER: return 10;
	case OPENFORGE_ENV_TAB_MATERIALS:
		return 7 + (s_cap.mat_cap_count > 0 ? s_cap.mat_cap_count : 3);
	default: return 1;
	}
}

struct ev_light_color_preset
{
	char const *name;
	float r, g, b;
};

static struct ev_light_color_preset const s_light_color_presets[] = {
	{ "WARM WHITE",      1.00f, 0.88f, 0.72f },
	{ "COOL WHITE",      0.86f, 0.93f, 1.00f },
	{ "DAYLIGHT",        1.00f, 0.97f, 0.92f },
	{ "AMBER SODIUM",    1.00f, 0.68f, 0.25f },
	{ "RED ALERT",       1.00f, 0.22f, 0.16f },
	{ "CYAN FORERUNNER", 0.30f, 0.85f, 1.00f },
	{ "COVENANT PURPLE", 0.76f, 0.38f, 1.00f },
	{ "EMERALD",         0.28f, 1.00f, 0.48f },
	{ "TUNGSTEN",        1.00f, 0.76f, 0.46f },
};

static int ev_light_color_preset_index(struct openforge_bake_light const *lt)
{
	int best = 0;
	float best_d2 = 999.0f;
	int i, n = (int)(sizeof(s_light_color_presets) / sizeof(s_light_color_presets[0]));
	for (i = 0; i < n; i++)
	{
		float dr = lt->color[0] - s_light_color_presets[i].r;
		float dg = lt->color[1] - s_light_color_presets[i].g;
		float db = lt->color[2] - s_light_color_presets[i].b;
		float d2 = dr * dr + dg * dg + db * db;
		if (d2 < best_d2) { best_d2 = d2; best = i; }
	}
	return best;
}

static void ev_ensure_sky_rad_loaded(void)
{
	struct scenario *scnr;
	long sky_idx = NONE;
	struct openforge_sky_radiosity sr;

	if (s_env.rebake.use_sky_radiosity && s_env.rebake.sky_rad.valid)
		return;
	scnr = global_scenario_try_and_get();
	if (!scnr)
		return;
	sky_idx = forge_map_settings_tag(_forge_map_kind_sky, 0);
	if (sky_idx == NONE && scnr->sky_references.count > 0)
	{
		struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference);
		if (sref) sky_idx = sref->index;
	}
	if (sky_idx != NONE && openforge_lightmap_extract_sky_radiosity_live(sky_idx, &sr))
		openforge_lightmap_apply_sky_radiosity_to_opts(&sr, &s_env.rebake);
}

static void ev_trigger_light_rebake(int dirty_light_idx, float const *old_pos, float old_radius)
{
	struct openforge_lightmap_grade eff;
	ev_ensure_sky_rad_loaded();
	s_env.rebake.active = 1;
	if (s_env.rebake.blend <= 0.01f)
		s_env.rebake.blend = 1.0f;
	ev_build_effective_grade(&eff);

	if (dirty_light_idx >= 0 && dirty_light_idx < OPENFORGE_MAX_BAKE_LIGHTS &&
		s_env.lights[dirty_light_idx].type != OPENFORGE_LIGHT_DIRECTIONAL &&
		openforge_lightmap_baked_page_count() > 0 &&
		!s_env.rebake.force_cpu && openforge_lightmap_gpu_is_ready())
	{
		struct openforge_bake_light const *lt = &s_env.lights[dirty_light_idx];
		float dc[3];
		float dr;
		if (old_pos && old_radius > 0.1f && lt->active)
		{
			float dx = lt->pos[0] - old_pos[0];
			float dy = lt->pos[1] - old_pos[1];
			float dz = lt->pos[2] - old_pos[2];
			float half_d = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz);
			float rmax = (lt->radius > old_radius) ? lt->radius : old_radius;
			dc[0] = 0.5f * (lt->pos[0] + old_pos[0]);
			dc[1] = 0.5f * (lt->pos[1] + old_pos[1]);
			dc[2] = 0.5f * (lt->pos[2] + old_pos[2]);
			dr = half_d + rmax;
		}
		else
		{
			dc[0] = lt->pos[0]; dc[1] = lt->pos[1]; dc[2] = lt->pos[2];
			dr = (lt->radius > old_radius) ? lt->radius : old_radius;
		}
		if (openforge_lightmap_rebake_dirty_begin(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff, dc, dr))
			return;
	}

	if (!openforge_lightmap_rebake_begin(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff))
		openforge_lightmap_rebake_live(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff);
}

static void ev_auto_rebake_light(int dirty_light_idx, float const *old_pos, float old_radius)
{
	if (!s_env.auto_relightmap_on_sky || s_env.rebake.force_cpu || !openforge_lightmap_gpu_is_ready())
		return;
	ev_trigger_light_rebake(dirty_light_idx, old_pos, old_radius);
}

static void ev_add_light_at_camera(int type)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		if (!s_env.lights[i].active)
		{
			struct openforge_bake_light *lt = &s_env.lights[i];
			float cy = cosf(g_forge.cam_yaw);
			float sy = sinf(g_forge.cam_yaw);
			float cp = cosf(g_forge.cam_pitch);
			float sp = sinf(g_forge.cam_pitch);
			memset(lt, 0, sizeof(*lt));
			{
				struct openforge_bake_light before;
				memset(&before, 0, sizeof(before));
				lt->active = 1;
				lt->type = type;
				lt->pos[0] = g_forge.cam_x;
				lt->pos[1] = g_forge.cam_y;
				lt->pos[2] = g_forge.cam_z;
				lt->dir[0] = cp * cy;
				lt->dir[1] = cp * sy;
				lt->dir[2] = sp;
				lt->color[0] = 1.0f;
				lt->color[1] = 0.88f;
				lt->color[2] = 0.72f;
				lt->intensity = (type == OPENFORGE_LIGHT_SPOT) ? 1.85f : 1.35f;
				lt->radius = 22.0f;
				lt->cone_cos = 0.72f;
				lt->source_radius = 0.35f;
				lt->cast_shadows = 1;
				s_env_ui.sel_light = i;
				snprintf(lt->label, sizeof(lt->label),
					type == OPENFORGE_LIGHT_SPOT ? "Spot_%02d" :
					(type == OPENFORGE_LIGHT_DIRECTIONAL ? "Dir_%02d" : "Point_%02d"), i + 1);
				openforge_3d_history_record_bake_light(i, &before, lt);
			}
			ev_auto_rebake_light(i, NULL, lt->radius);
			forge_set_status("Added Bake %s #%d at camera%s",
				type == OPENFORGE_LIGHT_SPOT ? "Spotlight" :
				(type == OPENFORGE_LIGHT_DIRECTIONAL ? "Directional" : "Point Light"),
				i + 1,
				(!s_env.rebake.force_cpu && openforge_lightmap_gpu_is_ready() && s_env.auto_relightmap_on_sky)
					? " (Rebaking...)" : " ([ENTER] Rebake Lightmaps)");
			return;
		}
	}
}

static int ev_count_lights(void)
{
	int i, c = 0;
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
		if (s_env.lights[i].active) c++;
	return c;
}

static int ev_count_ssce(void)
{
	int i, c = 0;
	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
		if (s_env.ssce[i].active) c++;
	return c;
}

static int ev_count_mat_swaps(void)
{
	int i, c = 0;
	for (i = 0; i < OPENFORGE_ENV_MAX_MAT_SWAPS; i++)
		if (s_env.mat_swaps[i].active) c++;
	return c;
}

static char const *ev_mat_slot_orig_path(int slot)
{
	static char const *const s_bg_defaults[3] = {
		"levels\\test\\bloodgulch\\shaders\\blood ground",
		"levels\\test\\bloodgulch\\shaders\\cap_cliff01b",
		"levels\\test\\beavercreek\\shaders\\beavercreek boulder"
	};
	if (slot >= 0 && slot < s_cap.mat_cap_count)
		return s_cap.mat_caps[slot].orig_path;
	if (slot >= 0 && slot < 3)
		return s_bg_defaults[slot];
	return "";
}

static char const *ev_mat_slot_new_path(char const *orig_path)
{
	int i;
	if (!orig_path || !orig_path[0])
		return NULL;
	for (i = 0; i < OPENFORGE_ENV_MAX_MAT_SWAPS; i++)
	{
		if (s_env.mat_swaps[i].active && _stricmp(s_env.mat_swaps[i].orig_shader, orig_path) == 0)
			return s_env.mat_swaps[i].new_shader;
	}
	return NULL;
}

void openforge_env_menu_open(void)
{
	ev_ensure_init();
	s_env_ui.picking_active = 0;
	snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
		"%s Lightmap Ready | [Alt+L] Before/After | [F5] Save",
		openforge_lightmap_gpu_is_ready() ? "GPU Compute" : "CPU");
	g_forge.active_modal = _forge_modal_env_studio;
}

void openforge_env_menu_open_tab(int tab)
{
	openforge_env_menu_open();
	if (tab >= 0 && tab < OPENFORGE_ENV_TAB_COUNT)
	{
		s_env_ui.tab = tab;
		if (tab == OPENFORGE_ENV_TAB_LIGHTMAPS)
			s_env_ui.lmap_submode = 0;
	}
}

static int ev_rebake_from_active_sky_ex(int force_full_blend)
{
	struct scenario *scnr;
	long sky_idx = NONE;
	struct openforge_sky_radiosity sr;
	struct openforge_lightmap_grade eff;
	float sun_col[3], amb_col[3], sh_col[3];
	extern short global_structure_bsp_index;

	ev_ensure_init();
	scnr = global_scenario_try_and_get();
	if (scnr)
	{
		long wanted = forge_map_settings_tag(_forge_map_kind_sky, 0);
		if (wanted != NONE)
			sky_idx = wanted;
		else if (scnr->sky_references.count > 0)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference);
			if (sref) sky_idx = sref->index;
		}
	}
	if (sky_idx != NONE && openforge_lightmap_extract_sky_radiosity_live(sky_idx, &sr))
	{
		s_last_relight_sky_tag = sky_idx;
		s_last_relight_bsp = (long)global_structure_bsp_index;
		openforge_lightmap_apply_sky_radiosity_to_opts(&sr, &s_env.rebake);
	}
	else
	{
		s_env.rebake.use_sky_radiosity = 0;
		memset(&sr, 0, sizeof(sr));
		sr.primary_color[0] = s_env.sun_tint[0];
		sr.primary_color[1] = s_env.sun_tint[1];
		sr.primary_color[2] = s_env.sun_tint[2];
		sr.primary_power = s_env.sun_intensity;
		sr.primary_azimuth_deg = s_env.sun_azimuth_deg;
		sr.primary_elevation_deg = s_env.sun_elevation_deg;
		sr.outdoor_ambient_color[0] = s_env.ambient_color[0];
		sr.outdoor_ambient_color[1] = s_env.ambient_color[1];
		sr.outdoor_ambient_color[2] = s_env.ambient_color[2];
		sr.outdoor_ambient_power = 0.65f;
	}
	s_env.rebake.active = 1;
	if (force_full_blend || s_env.rebake.blend <= 0.01f)
		s_env.rebake.blend = 1.0f;

	if (!s_env.sun_override)
	{
		s_env.sun_azimuth_deg = sr.primary_azimuth_deg;
		s_env.sun_elevation_deg = sr.primary_elevation_deg;
		s_env.sun_intensity = (sr.primary_power > 0.05f) ? sr.primary_power : 0.80f;
	}
	else
	{
		ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, s_env.rebake.sun_dir);
		if (s_env.rebake.sky_rad.valid && s_env.rebake.sky_rad.light_count > 0)
		{
			s_env.rebake.sky_rad.lights[0].dir[0] = s_env.rebake.sun_dir[0];
			s_env.rebake.sky_rad.lights[0].dir[1] = s_env.rebake.sun_dir[1];
			s_env.rebake.sky_rad.lights[0].dir[2] = s_env.rebake.sun_dir[2];
			s_env.rebake.sky_rad.lights[0].power = s_env.sun_intensity;
		}
		else
		{
			s_env.rebake.sky_rad.valid = 1;
			s_env.rebake.sky_rad.light_count = 1;
			s_env.rebake.sky_rad.lights[0].active = 1;
			s_env.rebake.sky_rad.lights[0].radiosity_flags = 3u;
			s_env.rebake.sky_rad.lights[0].dir[0] = s_env.rebake.sun_dir[0];
			s_env.rebake.sky_rad.lights[0].dir[1] = s_env.rebake.sun_dir[1];
			s_env.rebake.sky_rad.lights[0].dir[2] = s_env.rebake.sun_dir[2];
			s_env.rebake.sky_rad.lights[0].color[0] = s_env.sun_tint[0];
			s_env.rebake.sky_rad.lights[0].color[1] = s_env.sun_tint[1];
			s_env.rebake.sky_rad.lights[0].color[2] = s_env.sun_tint[2];
			s_env.rebake.sky_rad.lights[0].power = s_env.sun_intensity;
			s_env.rebake.sky_rad.lights[0].test_distance = 400.0f;
			s_env.rebake.sky_rad.lights[0].angular_radius = 0.035f;
		}
	}

	sun_col[0] = sr.primary_color[0] * (sr.primary_power > 0.01f ? sr.primary_power : 0.5f);
	sun_col[1] = sr.primary_color[1] * (sr.primary_power > 0.01f ? sr.primary_power : 0.5f);
	sun_col[2] = sr.primary_color[2] * (sr.primary_power > 0.01f ? sr.primary_power : 0.5f);
	amb_col[0] = sr.outdoor_ambient_color[0] * sr.outdoor_ambient_power;
	amb_col[1] = sr.outdoor_ambient_color[1] * sr.outdoor_ambient_power;
	amb_col[2] = sr.outdoor_ambient_color[2] * sr.outdoor_ambient_power;
	sh_col[0] = amb_col[0] * 0.35f;
	sh_col[1] = amb_col[1] * 0.35f;
	sh_col[2] = amb_col[2] * 0.35f;
	openforge_lightmap_sync_dynamic_normals_live(
		s_env.rebake.sun_dir, sun_col, amb_col, sh_col, s_env.sun_shadow_strength);

	ev_build_effective_grade(&eff);
	if (!openforge_lightmap_rebake_begin(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff))
		openforge_lightmap_rebake_live(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff);

	snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
		"Matched sky radiosity -> %s rebaking BSP...",
		(!s_env.rebake.force_cpu && openforge_lightmap_gpu_is_ready()) ? "GPU" : "CPU");
	forge_set_status("Relightmapping BSP from sky radiosity (%s)...",
		(!s_env.rebake.force_cpu && openforge_lightmap_gpu_is_ready()) ? "GPU" : "CPU");
	return 1;
}

int openforge_env_rebake_from_active_sky(void)
{
	return ev_rebake_from_active_sky_ex(0);
}

void openforge_env_on_sky_switched(long new_sky_tag, int is_map_default)
{
	extern short global_structure_bsp_index;
	long cur_bsp = (long)global_structure_bsp_index;

	ev_ensure_init();
	if (new_sky_tag == s_last_relight_sky_tag && cur_bsp == s_last_relight_bsp)
		return;
	s_last_relight_sky_tag = new_sky_tag;
	s_last_relight_bsp = cur_bsp;

	if (!s_env.auto_relightmap_on_sky)
		return;
	if (s_env.day_night.enabled &&
		s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON &&
		s_env.day_night.auto_twilight_lightmap)
		return;

	if (is_map_default)
	{
		s_env.rebake.active = 0;
		s_env.rebake.use_sky_radiosity = 0;
		openforge_lightmap_reset_live();
		snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
			"Sky reset to Map Default -> Stock lightmaps restored");
		forge_set_status("Sky reset to Map Default -> Stock lightmaps restored");
		return;
	}
	if (new_sky_tag != NONE)
		ev_rebake_from_active_sky_ex(1);
}

static int ev_feq(float a, float b, float eps)
{
	return fabsf(a - b) <= eps ? 1 : 0;
}

static int ev_ang_eq(float a, float b, float eps)
{
	float d = fmodf(fabsf(a - b), 360.0f);
	if (d > 180.0f)
		d = 360.0f - d;
	return d <= eps ? 1 : 0;
}

static void ev_auto_clear_matching_overrides(void)
{
	struct openforge_env_state const *st = &s_cap.stock_seed;

	if (s_env.cloud_override &&
		ev_feq(s_env.cloud_density, st->cloud_density, 0.01f) &&
		ev_feq(s_env.cloud_drift_speed, st->cloud_drift_speed, 0.01f) &&
		ev_ang_eq(s_env.cloud_drift_angle_deg, st->cloud_drift_angle_deg, 1.0f))
	{
		s_env.cloud_override = 0;
	}
	if (s_env.outdoor_override &&
		ev_feq(s_env.outdoor_color[0], st->outdoor_color[0], 0.005f) &&
		ev_feq(s_env.outdoor_color[1], st->outdoor_color[1], 0.005f) &&
		ev_feq(s_env.outdoor_color[2], st->outdoor_color[2], 0.005f) &&
		ev_feq(s_env.outdoor_density, st->outdoor_density, 0.005f) &&
		ev_feq(s_env.outdoor_start, st->outdoor_start, 0.5f) &&
		ev_feq(s_env.outdoor_opaque, st->outdoor_opaque, 0.5f))
	{
		s_env.outdoor_override = 0;
	}
	if (s_env.indoor_override &&
		ev_feq(s_env.indoor_color[0], st->indoor_color[0], 0.005f) &&
		ev_feq(s_env.indoor_color[1], st->indoor_color[1], 0.005f) &&
		ev_feq(s_env.indoor_color[2], st->indoor_color[2], 0.005f) &&
		ev_feq(s_env.indoor_density, st->indoor_density, 0.005f))
	{
		s_env.indoor_override = 0;
	}
	if (s_env.planar_override && ev_feq(s_env.planar_height_delta, 0.0f, 0.05f))
		s_env.planar_override = 0;
	if (s_env.sun_override &&
		ev_ang_eq(s_env.sun_azimuth_deg, st->sun_azimuth_deg, 1.0f) &&
		ev_feq(s_env.sun_elevation_deg, st->sun_elevation_deg, 0.5f) &&
		ev_feq(s_env.sun_intensity, st->sun_intensity, 0.01f) &&
		ev_feq(s_env.sun_shadow_strength, st->sun_shadow_strength, 0.01f))
	{
		s_env.sun_override = 0;
	}
	if (s_env.bsp_light_override &&
		ev_feq(s_env.ambient_color[0], st->ambient_color[0], 0.005f) &&
		ev_feq(s_env.ambient_color[1], st->ambient_color[1], 0.005f) &&
		ev_feq(s_env.ambient_color[2], st->ambient_color[2], 0.005f))
	{
		s_env.bsp_light_override = 0;
	}
	if (s_env.grade.enabled &&
		ev_feq(s_env.grade.tint[0], 1.0f, 0.01f) &&
		ev_feq(s_env.grade.tint[1], 1.0f, 0.01f) &&
		ev_feq(s_env.grade.tint[2], 1.0f, 0.01f) &&
		ev_feq(s_env.grade.exposure, 1.0f, 0.01f) &&
		ev_feq(s_env.grade.gamma, 1.0f, 0.01f) &&
		ev_feq(s_env.grade.contrast, 1.0f, 0.01f) &&
		ev_feq(s_env.grade.shadow_lift, 0.0f, 0.005f))
	{
		s_env.grade.enabled = 0;
	}
	if (s_env.snde_override &&
		(s_env.snde_preset == OPENFORGE_SNDE_CUSTOM || s_env.snde_preset == OPENFORGE_SNDE_MAP_DEFAULT) &&
		ev_feq(s_env.snde_room_intensity, st->snde_room_intensity, 0.01f) &&
		ev_feq(s_env.snde_decay_time, st->snde_decay_time, 0.05f) &&
		ev_feq(s_env.snde_reverb, st->snde_reverb, 0.01f))
	{
		s_env.snde_override = 0;
		s_env.snde_preset = OPENFORGE_SNDE_MAP_DEFAULT;
	}
	if (s_env.wind_override && !s_env.wind_tag_path[0] &&
		ev_ang_eq(s_env.wind_azimuth_deg, st->wind_azimuth_deg, 1.0f) &&
		ev_feq(s_env.wind_speed, st->wind_speed, 0.01f))
	{
		s_env.wind_override = 0;
	}
}

static int ev_reset_current_slider_to_stock(int tab, int row)
{
	struct openforge_env_state const *st = &s_cap.stock_seed;
	switch (tab)
	{
	case OPENFORGE_ENV_TAB_SKY:
		if (row == 2) { s_env.cloud_density = st->cloud_density; return 1; }
		if (row == 3) { s_env.cloud_drift_speed = st->cloud_drift_speed; return 1; }
		if (row == 4) { s_env.cloud_drift_angle_deg = st->cloud_drift_angle_deg; return 1; }
		if (row == 5) { s_env.sky_cluster_target = -1; return 1; }
		break;
	case OPENFORGE_ENV_TAB_CYCLE:
		if (row == 16) { s_env.day_night.orbit_azimuth_deg = 90.0f; return 1; }
		if (row == 17) { s_env.day_night.orbit_tilt_deg = 22.0f; return 1; }
		break;
	case OPENFORGE_ENV_TAB_FOG:
		if (row >= 1 && row <= 3) { s_env.outdoor_color[row - 1] = st->outdoor_color[row - 1]; return 1; }
		if (row == 4) { s_env.outdoor_density = st->outdoor_density; return 1; }
		if (row == 5) { s_env.outdoor_start = st->outdoor_start; return 1; }
		if (row == 6) { s_env.outdoor_opaque = st->outdoor_opaque; return 1; }
		if (row == 8) { s_env.indoor_density = st->indoor_density; return 1; }
		if (row == 10) { s_env.planar_height_delta = 0.0f; return 1; }
		break;
	case OPENFORGE_ENV_TAB_SUN:
		if (row == 1) { s_env.sun_azimuth_deg = st->sun_azimuth_deg; return 1; }
		if (row == 2) { s_env.sun_elevation_deg = st->sun_elevation_deg; return 1; }
		if (row == 3) { s_env.sun_intensity = st->sun_intensity; return 1; }
		if (row == 4) { s_env.sun_shadow_strength = st->sun_shadow_strength; return 1; }
		if (row == 9) { s_env.ambient_color[2] = st->ambient_color[2]; return 1; }
		break;
	case OPENFORGE_ENV_TAB_LIGHTMAPS:
		if (s_env_ui.lmap_submode == 1)
		{
			if (row >= 2 && row <= 4) { s_env.grade.tint[row - 2] = 1.0f; return 1; }
			if (row == 5) { s_env.grade.exposure = 1.0f; return 1; }
			if (row == 6) { s_env.grade.gamma = 1.0f; return 1; }
			if (row == 7) { s_env.grade.contrast = 1.0f; return 1; }
			if (row == 8) { s_env.grade.shadow_lift = 0.0f; return 1; }
		}
		else
		{
			if (row == 5) { s_env.rebake.bounce_strength = st->rebake.bounce_strength; return 1; }
			if (row == 6) { s_env.rebake.sky_ao_strength = st->rebake.sky_ao_strength; return 1; }
			if (row == 7) { s_env.rebake.keep_interior_lamps = st->rebake.keep_interior_lamps; return 1; }
			if (row == 8) { s_env.rebake.uv_dilation_px = st->rebake.uv_dilation_px; return 1; }
			if (row == 9) { s_env.rebake.denoise_passes = st->rebake.denoise_passes; return 1; }
			if (row == 10) { s_env.rebake.blend = st->rebake.blend; return 1; }
		}
		break;
	case OPENFORGE_ENV_TAB_SOUND:
		if (row == 1) { s_env.snde_preset = OPENFORGE_SNDE_MAP_DEFAULT; s_env.snde_override = 0; s_env.snde_room_intensity = st->snde_room_intensity; s_env.snde_decay_time = st->snde_decay_time; s_env.snde_reflections = st->snde_reflections; s_env.snde_reverb = st->snde_reverb; return 1; }
		if (row == 2) { s_env.snde_room_intensity = st->snde_room_intensity; return 1; }
		if (row == 3) { s_env.snde_decay_time = st->snde_decay_time; return 1; }
		if (row == 4) { s_env.snde_reverb = st->snde_reverb; return 1; }
		break;
	case OPENFORGE_ENV_TAB_WEATHER:
		if (row == 2) { s_env.weather_density = 1.0f; return 1; }
		if (row == 3) { s_env.weather_flake_scale = 1.0f; return 1; }
		if (row == 6) { s_env.wind_azimuth_deg = st->wind_azimuth_deg; return 1; }
		if (row == 7) { s_env.wind_speed = st->wind_speed; return 1; }
		break;
	case OPENFORGE_ENV_TAB_MATERIALS:
		if (row == 2) { s_env.frost_strength = st->frost_strength; return 1; }
		if (row == 3) { s_env.frost_upward_bias = st->frost_upward_bias; return 1; }
		break;
	}
	return 0;
}

void openforge_env_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back)
{
	int rows;
	int *cur;
	float dir;

	ev_ensure_init();
	if (s_env_ui.picking_active)
	{
		if (back)
		{
			s_env_ui.picking_active = 0;
			return;
		}
		if (up && s_env_ui.pick_count > 0)
			s_env_ui.pick_cursor = (s_env_ui.pick_cursor + s_env_ui.pick_count - 1) % s_env_ui.pick_count;
		if (down && s_env_ui.pick_count > 0)
			s_env_ui.pick_cursor = (s_env_ui.pick_cursor + 1) % s_env_ui.pick_count;
		if (enter && s_env_ui.pick_cursor >= 0 && s_env_ui.pick_cursor < s_env_ui.pick_count)
		{
			struct of_tag_choice const *ch = &s_env_ui.picks[s_env_ui.pick_cursor];
			int is_def = (s_env_ui.pick_cursor == 0);
			if (s_env_ui.pick_group == 'sky ')
			{
				if (s_env_ui.pick_target == 1)
				{
					int was_disabled = !s_env.day_night.enabled;
					snprintf(s_env.day_night.night_sky_tag_path, sizeof(s_env.day_night.night_sky_tag_path),
						"%s", is_def ? "" : ch->tag_path);
					snprintf(s_env.day_night.night_sky_source_map, sizeof(s_env.day_night.night_sky_source_map),
						"%s", is_def ? "" : ch->source_map);
					s_env.day_night.mode = OF_DN_MODE_DUAL_SKY_BLEND;
					s_env.day_night.enabled = 1;
					if (s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
					{
						s_env.sun_override = 0;
						s_env.bsp_light_override = 0;
					}
					s_env.day_night.preview_time_hours = 18.0f;
					s_env.day_night.preview_speed_idx = 0;
					openforge_dn_apply_live(&s_env.day_night, ev_active_day_sky_idx());
					if (was_disabled && s_env.day_night.auto_twilight_lightmap)
						ev_start_neutral_twilight_rebake();
					snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
						"Night Sky: %s (Time set 18:00 to align)", is_def ? "PROCEDURAL" : ev_short_path(ch->tag_path));
					forge_set_status("Night Sky: %s", is_def ? "PROCEDURAL NIGHT" : ev_short_path(ch->tag_path));
					s_env_ui.picking_active = 0;
					return;
				}
				else if (s_env_ui.pick_target == 2)
				{
					int was_disabled = !s_env.day_night.enabled;
					if (!is_def && s_cap.orig_sky_idx != NONE && ch->loaded_tag_index == s_cap.orig_sky_idx)
						is_def = 1;
					s_env.sky_override = !is_def;
					snprintf(s_env.sky_tag_path, sizeof(s_env.sky_tag_path),
						"%s", is_def ? "" : ch->tag_path);
					snprintf(s_env.sky_source_map, sizeof(s_env.sky_source_map),
						"%s", is_def ? "" : ch->source_map);
					s_env.day_night.mode = OF_DN_MODE_DUAL_SKY_BLEND;
					s_env.day_night.enabled = 1;
					if (s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
					{
						s_env.sun_override = 0;
						s_env.bsp_light_override = 0;
					}
					s_env.day_night.preview_time_hours = 12.0f;
					s_env.day_night.preview_speed_idx = 0;
					openforge_dn_apply_live(&s_env.day_night, ev_active_day_sky_idx());
					if (was_disabled && s_env.day_night.auto_twilight_lightmap)
						ev_start_neutral_twilight_rebake();
					snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
						"Day Sky: %s (Time set 12:00 to align)", is_def ? "MAP DEFAULT" : ev_short_path(ch->tag_path));
					forge_set_status("Day Sky: %s", is_def ? "MAP DEFAULT" : ev_short_path(ch->tag_path));
					s_env_ui.picking_active = 0;
					return;
				}
				if (!is_def && s_cap.orig_sky_idx != NONE && ch->loaded_tag_index == s_cap.orig_sky_idx)
					is_def = 1;
				s_env.sky_override = !is_def;
				snprintf(s_env.sky_tag_path, sizeof(s_env.sky_tag_path), "%s", is_def ? "" : ch->tag_path);
				snprintf(s_env.sky_source_map, sizeof(s_env.sky_source_map), "%s", is_def ? "" : ch->source_map);
			}
			else if (s_env_ui.pick_group == 'lsnd')
			{
				s_env.bg_sound_override = !is_def;
				snprintf(s_env.bg_sound_path, sizeof(s_env.bg_sound_path), "%s", is_def ? "" : ch->tag_path);
				snprintf(s_env.bg_sound_map, sizeof(s_env.bg_sound_map), "%s", is_def ? "" : ch->source_map);
			}
			else if (s_env_ui.pick_group == 'rain')
			{
				s_env.weather_override = !is_def;
				snprintf(s_env.weather_tag_path, sizeof(s_env.weather_tag_path), "%s", is_def ? "" : ch->tag_path);
				snprintf(s_env.weather_source_map, sizeof(s_env.weather_source_map), "%s", is_def ? "" : ch->source_map);
			}
			else if (s_env_ui.pick_group == 'wind')
			{
				s_env.wind_override = !is_def;
				snprintf(s_env.wind_tag_path, sizeof(s_env.wind_tag_path), "%s", is_def ? "" : ch->tag_path);
				snprintf(s_env.wind_source_map, sizeof(s_env.wind_source_map), "%s", is_def ? "" : ch->source_map);
			}
			else if (s_env_ui.pick_group == 'senv')
			{
				char const *op = ev_mat_slot_orig_path(s_env_ui.pick_mat_slot);
				if (op[0])
				{
					s_env.mat_swaps_enabled = 1;
					ev_set_mat_swap_slot(op, is_def ? "" : ch->tag_path, is_def ? "" : ch->source_map);
				}
			}
			else if (s_env_ui.pick_group == 'ssce' && !is_def)
			{
				int idx;
				for (idx = 0; idx < OPENFORGE_ENV_MAX_SSCE; idx++)
				{
					if (!s_env.ssce[idx].active)
					{
						s_env.ssce[idx].active = 1;
						s_env.ssce[idx].pos[0] = g_forge.cam_x;
						s_env.ssce[idx].pos[1] = g_forge.cam_y;
						s_env.ssce[idx].pos[2] = g_forge.cam_z;
						snprintf(s_env.ssce[idx].tag_path, sizeof(s_env.ssce[idx].tag_path), "%s", ch->tag_path);
						snprintf(s_env.ssce[idx].source_map, sizeof(s_env.ssce[idx].source_map), "%s", ch->source_map);
						forge_set_status("Placed Sound Scenery: %s", ev_short_path(ch->tag_path));
						break;
					}
				}
			}
			s_env_ui.picking_active = 0;
			openforge_env_apply_live();
		}
		return;
	}

	if (back)
	{
		g_forge.active_modal = _forge_modal_none;
		return;
	}
	if (tab_prev)
		s_env_ui.tab = (s_env_ui.tab + OPENFORGE_ENV_TAB_COUNT - 1) % OPENFORGE_ENV_TAB_COUNT;
	if (tab_next)
		s_env_ui.tab = (s_env_ui.tab + 1) % OPENFORGE_ENV_TAB_COUNT;

	rows = ev_tab_row_count(s_env_ui.tab);
	cur = &s_env_ui.row_cursor[s_env_ui.tab];
	if (*cur >= rows) *cur = rows - 1;
	if (up) *cur = (*cur + rows - 1) % rows;
	if (down) *cur = (*cur + 1) % rows;

	if (!left && !right && !enter)
		return;
	dir = left ? -1.0f : 1.0f;

	switch (s_env_ui.tab)
	{
	case OPENFORGE_ENV_TAB_SKY:
		if (*cur == 0 && enter) ev_open_tag_picker('sky ', -1);
		else if (*cur == 1 && (enter || left || right)) s_env.cloud_override = !s_env.cloud_override;
		else if (*cur == 2 && (left || right)) { s_env.cloud_override = 1; s_env.cloud_density = ev_clampf(s_env.cloud_density + dir * 0.1f, 0.25f, 2.5f); }
		else if (*cur == 3 && (left || right)) { s_env.cloud_override = 1; s_env.cloud_drift_speed = ev_clampf(s_env.cloud_drift_speed + dir * 0.15f, 0.05f, 5.0f); }
		else if (*cur == 4 && (left || right)) { s_env.cloud_override = 1; s_env.cloud_drift_angle_deg = fmodf(s_env.cloud_drift_angle_deg + dir * 15.0f + 360.0f, 360.0f); }
		else if (*cur == 5 && (left || right)) s_env.sky_cluster_target = (s_env.sky_cluster_target < -1) ? -1 : (s_env.sky_cluster_target + (int)dir);
		else if (*cur == 6 && enter) { openforge_env_apply_day_night_preset(); forge_set_status("1-Click Day/Night Cycle ACTIVE"); return; }
		else if (*cur == 7 && enter) { openforge_env_apply_winter_blizzard_preset(); snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Applied WINTER BLIZZARD Preset (all parts toggleable)"); forge_set_status("Applied WINTER BLIZZARD Preset"); }
		else if (*cur == 8 && enter) { openforge_env_apply_twilight_preset(); forge_set_status("Applied Twilight Storm Env Preset"); }
		else if (*cur == 9 && enter) { openforge_env_apply_nightfall_preset(); forge_set_status("Applied Nightfall Env Preset"); }
		else if (*cur == 10 && enter) { openforge_env_reset(); forge_set_status("Environment Studio Reset"); }
		if (s_env.sky_cluster_target < -1) s_env.sky_cluster_target = -1;
		break;

	case OPENFORGE_ENV_TAB_CYCLE:
	{
		struct openforge_day_night_state *dn = &s_env.day_night;
		if (*cur == 0 && (enter || left || right))
		{
			if (!dn->enabled)
			{
				openforge_env_apply_day_night_preset();
				forge_set_status("1-Click Day/Night Cycle ENABLED");
				return;
			}
			dn->enabled = 0;
			openforge_dn_restore_live(ev_active_day_sky_idx());
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Day/Night Cycle OFF - Restored Map Sky");
			forge_set_status("Day/Night Cycle Disabled");
			return;
		}
		else if (*cur == 1 && (enter || left || right))
		{
			int step = left ? (OF_DN_MODE_COUNT - 1) : 1;
			dn->mode = (dn->mode + step) % OF_DN_MODE_COUNT;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Sky Mode: %s", openforge_dn_mode_name(dn->mode));
		}
		else if (*cur == 2 && enter)
		{
			ev_open_tag_picker_ex('sky ', -1, 1);
			return;
		}
		else if (*cur == 3 && (left || right || enter))
		{
			dn->night_sky_yaw_deg = enter ? 0.0f : ev_clampf(dn->night_sky_yaw_deg + dir * 5.0f, -180.0f, 180.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Night Sky Yaw: %.0f DEG", dn->night_sky_yaw_deg);
		}
		else if (*cur == 4 && (left || right || enter))
		{
			dn->night_sky_pitch_deg = enter ? 0.0f : ev_clampf(dn->night_sky_pitch_deg + dir * 5.0f, -90.0f, 90.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Night Sky Pitch: %.0f DEG", dn->night_sky_pitch_deg);
		}
		else if (*cur == 5 && (left || right || enter))
		{
			dn->night_sky_roll_deg = enter ? 0.0f : ev_clampf(dn->night_sky_roll_deg + dir * 5.0f, -180.0f, 180.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Night Sky Roll: %.0f DEG", dn->night_sky_roll_deg);
		}
		else if (*cur == 6 && (left || right || enter))
		{
			dn->night_sky_spin = !dn->night_sky_spin;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Night Sky Spin: %s", dn->night_sky_spin ? "SLOW SPIN" : "LOCKED");
		}
		else if (*cur == 7 && enter)
		{
			ev_open_tag_picker_ex('sky ', -1, 2);
			return;
		}
		else if (*cur == 8 && (left || right || enter))
		{
			dn->day_sky_yaw_deg = enter ? 0.0f : ev_clampf(dn->day_sky_yaw_deg + dir * 5.0f, -180.0f, 180.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Day Sky Yaw: %.0f DEG", dn->day_sky_yaw_deg);
		}
		else if (*cur == 9 && (left || right || enter))
		{
			dn->day_sky_pitch_deg = enter ? 0.0f : ev_clampf(dn->day_sky_pitch_deg + dir * 5.0f, -90.0f, 90.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Day Sky Pitch: %.0f DEG", dn->day_sky_pitch_deg);
		}
		else if (*cur == 10 && (left || right || enter))
		{
			dn->day_sky_roll_deg = enter ? 0.0f : ev_clampf(dn->day_sky_roll_deg + dir * 5.0f, -180.0f, 180.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Day Sky Roll: %.0f DEG", dn->day_sky_roll_deg);
		}
		else if (*cur == 11 && (enter || left || right))
		{
			int step = left ? -1 : 1;
			dn->palette = (dn->palette + step + OF_DN_PALETTE_COUNT) % OF_DN_PALETTE_COUNT;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Atmosphere Preset: %s", openforge_dn_palette_name(dn->palette));
		}
		else if (*cur == 12 && (left || right || enter))
		{
			dn->cycle_period_sec = openforge_dn_cycle_preset_next(dn->cycle_period_sec, left ? -1 : 1);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Baked Cycle Length: %.0fs (%.0fm)", dn->cycle_period_sec, dn->cycle_period_sec / 60.0f);
		}
		else if (*cur == 13 && (left || right))
		{
			dn->start_time_hours = (float)fmod((double)(dn->start_time_hours + dir * 0.5f + 24.0f), 24.0);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Match Start Time: %02d:%02d %s",
				(int)dn->start_time_hours, (int)((dn->start_time_hours - (float)(int)dn->start_time_hours) * 60.0f + 0.5f),
				openforge_dn_phase_name(dn->start_time_hours));
		}
		else if (*cur == 14 && (left || right))
		{
			dn->preview_time_hours = (float)fmod((double)(dn->preview_time_hours + dir * 0.5f + 24.0f), 24.0);
			dn->preview_speed_idx = 0; /* pause when manually scrubbing */
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Scrubbing Preview Time: %02d:%02d %s (Baked Range: 60s-30m)",
				(int)dn->preview_time_hours, (int)((dn->preview_time_hours - (float)(int)dn->preview_time_hours) * 60.0f + 0.5f),
				openforge_dn_phase_name(dn->preview_time_hours));
		}
		else if (*cur == 15 && (left || right || enter))
		{
			dn->preview_speed_idx = (dn->preview_speed_idx + (left ? 4 : 1)) % 5;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Editor Live Preview Speed: %s", openforge_dn_speed_label(dn->preview_speed_idx));
		}
		else if (*cur == 16 && (left || right))
		{
			dn->orbit_azimuth_deg = (float)fmod((double)(dn->orbit_azimuth_deg + dir * 15.0f + 360.0f), 360.0);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Sun Orbit Compass: %.0f DEG (East/West Path)", dn->orbit_azimuth_deg);
		}
		else if (*cur == 17 && (left || right))
		{
			dn->orbit_tilt_deg = ev_clampf(dn->orbit_tilt_deg + dir * 5.0f, 5.0f, 65.0f);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Sun Orbit Tilt: %.0f DEG (Arc Height)", dn->orbit_tilt_deg);
		}
		else if (*cur == 18 && (enter || left || right))
		{
			if (enter || dn->lighting_style == OF_DN_LIGHT_SKY_ONLY)
			{
				int step = left ? (OF_DN_LIGHT_STYLE_COUNT - 1) : 1;
				dn->lighting_style = (dn->lighting_style + step) % OF_DN_LIGHT_STYLE_COUNT;
				dn->dynamic_sun_light = (dn->lighting_style != OF_DN_LIGHT_SKY_ONLY) ? 1 : 0;
				dn->auto_twilight_lightmap = (dn->lighting_style != OF_DN_LIGHT_SKY_ONLY) ? 1 : 0;
				if (dn->enabled)
				{
					if (dn->lighting_style == OF_DN_LIGHT_SKY_ONLY)
					{
						s_env.rebake.active = 0;
						openforge_lightmap_reset_live();
					}
					else
					{
						ev_start_neutral_twilight_rebake();
					}
				}
				snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Lighting Style: %s", openforge_dn_lighting_style_name(dn->lighting_style));
			}
			else
			{
				dn->dynamic_sun_light = 1;
				dn->dynamic_light_intensity = ev_clampf(dn->dynamic_light_intensity + dir * 0.10f, 0.2f, 2.0f);
				snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Lighting Style: %s (%.2fx)",
					openforge_dn_lighting_style_name(dn->lighting_style), dn->dynamic_light_intensity);
			}
		}
		else if (*cur == 19 && (enter || left || right))
		{
			if (enter)
			{
				if (dn->lighting_style == OF_DN_LIGHT_SKY_ONLY)
				{
					snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Sky Only mode keeps existing map lightmap");
					return;
				}
				dn->auto_twilight_lightmap = 1;
				ev_start_neutral_twilight_rebake();
				if (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
				{
					snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Rebaking Midnight Base Lightmap (No Sun)...");
					forge_set_status("Midnight Zero-Sun Lightmap Rebake Started");
				}
				else
				{
					snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Rebaking Neutral-Twilight GPU Lightmap...");
					forge_set_status("Neutral-Twilight Lightmap Rebake Started");
				}
				return;
			}
			dn->auto_twilight_lightmap = !dn->auto_twilight_lightmap;
		}
		else if (*cur == 20 && (enter || left || right))
		{
			dn->screen_mood_tint = (dn->screen_mood_tint + (left ? 2 : 1)) % 3;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Dusk/Night Mood Tint: %s", openforge_dn_mood_name(dn->screen_mood_tint));
		}
		else if (*cur == 21 && (enter || left || right))
		{
			dn->sky_extras = (dn->sky_extras + (left ? 2 : 1)) % 3;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Sky Layers: %s", openforge_dn_extras_name(dn->sky_extras));
		}
		else if (*cur == 22 && (enter || left || right))
		{
			dn->auto_night_lamps = !dn->auto_night_lamps;
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Auto Night Lamps (HS): %s", dn->auto_night_lamps ? "ON" : "OFF");
		}
		break;
	}

	case OPENFORGE_ENV_TAB_FOG:
		if (*cur == 0 && (enter || left || right)) s_env.outdoor_override = !s_env.outdoor_override;
		else if (*cur >= 1 && *cur <= 3 && (left || right))
		{
			s_env.outdoor_override = 1;
			s_env.outdoor_color[*cur - 1] = ev_clampf(s_env.outdoor_color[*cur - 1] + dir * 0.04f, 0.0f, 1.0f);
		}
		else if (*cur == 4 && (left || right)) { s_env.outdoor_override = 1; s_env.outdoor_density = ev_clampf(s_env.outdoor_density + dir * 0.05f, 0.0f, 1.0f); }
		else if (*cur == 5 && (left || right)) { s_env.outdoor_override = 1; s_env.outdoor_start = ev_clampf(s_env.outdoor_start + dir * 2.0f, 0.0f, 300.0f); }
		else if (*cur == 6 && (left || right)) { s_env.outdoor_override = 1; s_env.outdoor_opaque = ev_clampf(s_env.outdoor_opaque + dir * 5.0f, 5.0f, 500.0f); }
		else if (*cur == 7 && (enter || left || right)) s_env.indoor_override = !s_env.indoor_override;
		else if (*cur == 8 && (left || right)) { s_env.indoor_override = 1; s_env.indoor_density = ev_clampf(s_env.indoor_density + dir * 0.05f, 0.0f, 1.0f); }
		else if (*cur == 9 && (enter || left || right)) s_env.planar_override = !s_env.planar_override;
		else if (*cur == 10 && (left || right)) { s_env.planar_override = 1; s_env.planar_height_delta = ev_clampf(s_env.planar_height_delta + dir * 0.5f, -50.0f, 50.0f); }
		break;

	case OPENFORGE_ENV_TAB_SUN:
		if (*cur == 0 && (enter || left || right)) s_env.sun_override = !s_env.sun_override;
		else if (*cur == 1 && (left || right)) { s_env.sun_override = 1; s_env.sun_azimuth_deg = fmodf(s_env.sun_azimuth_deg + dir * 10.0f + 360.0f, 360.0f); }
		else if (*cur == 2 && (left || right)) { s_env.sun_override = 1; s_env.sun_elevation_deg = ev_clampf(s_env.sun_elevation_deg + dir * 3.0f, 5.0f, 89.0f); }
		else if (*cur == 3 && (left || right)) { s_env.sun_override = 1; s_env.sun_intensity = ev_clampf(s_env.sun_intensity + dir * 0.08f, 0.1f, 3.0f); }
		else if (*cur == 4 && (left || right)) { s_env.sun_override = 1; s_env.sun_shadow_strength = ev_clampf(s_env.sun_shadow_strength + dir * 0.05f, 0.0f, 1.0f); }
		else if (*cur == 5 && (enter || left || right)) s_env.sun_sync_dynamic_shadows = !s_env.sun_sync_dynamic_shadows;
		else if (*cur == 6 && (enter || left || right)) s_env.sun_show_gizmo = !s_env.sun_show_gizmo;
		else if (*cur == 7 && enter)
		{
			float sd[3];
			struct openforge_lightmap_grade eff;
			ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, sd);
			s_env.sun_override = 1;
			s_env.rebake.sun_dir[0] = sd[0]; s_env.rebake.sun_dir[1] = sd[1]; s_env.rebake.sun_dir[2] = sd[2];
			s_env.rebake.sun_color[0] = s_env.sun_tint[0];
			s_env.rebake.sun_color[1] = s_env.sun_tint[1];
			s_env.rebake.sun_color[2] = s_env.sun_tint[2];
			s_env.rebake.sun_intensity = s_env.sun_intensity;
			if (s_env.rebake.use_sky_radiosity && s_env.rebake.sky_rad.valid)
			{
				if (s_env.rebake.sky_rad.light_count <= 0)
				{
					s_env.rebake.sky_rad.light_count = 1;
					s_env.rebake.sky_rad.lights[0].active = 1;
					s_env.rebake.sky_rad.lights[0].radiosity_flags = 3u;
					s_env.rebake.sky_rad.lights[0].test_distance = 400.0f;
					s_env.rebake.sky_rad.lights[0].angular_radius = 0.035f;
				}
				s_env.rebake.sky_rad.lights[0].active = 1;
				s_env.rebake.sky_rad.lights[0].dir[0] = sd[0];
				s_env.rebake.sky_rad.lights[0].dir[1] = sd[1];
				s_env.rebake.sky_rad.lights[0].dir[2] = sd[2];
				s_env.rebake.sky_rad.lights[0].color[0] = s_env.sun_tint[0];
				s_env.rebake.sky_rad.lights[0].color[1] = s_env.sun_tint[1];
				s_env.rebake.sky_rad.lights[0].color[2] = s_env.sun_tint[2];
				s_env.rebake.sky_rad.lights[0].power = s_env.sun_intensity;
				s_env.rebake.sky_rad.primary_dir[0] = sd[0];
				s_env.rebake.sky_rad.primary_dir[1] = sd[1];
				s_env.rebake.sky_rad.primary_dir[2] = sd[2];
				s_env.rebake.sky_rad.primary_color[0] = s_env.sun_tint[0];
				s_env.rebake.sky_rad.primary_color[1] = s_env.sun_tint[1];
				s_env.rebake.sky_rad.primary_color[2] = s_env.sun_tint[2];
				s_env.rebake.sky_rad.primary_power = s_env.sun_intensity;
			}
			s_env.rebake.active = 1;
			openforge_env_apply_live();
			ev_build_effective_grade(&eff);
			if (!openforge_lightmap_rebake_begin(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff))
				openforge_lightmap_rebake_live(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff);
			snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line),
				"Rebaking terrain lightmap (Az %.0f El %.0f) - [Alt+L] Before/After", s_env.sun_azimuth_deg, s_env.sun_elevation_deg);
			forge_set_status("Syncing Terrain Lightmap & Sun Shadows...");
			return;
		}
		else if (*cur == 8 && (enter || left || right)) s_env.bsp_light_override = !s_env.bsp_light_override;
		else if (*cur == 9 && (left || right)) { s_env.bsp_light_override = 1; s_env.ambient_color[2] = ev_clampf(s_env.ambient_color[2] + dir * 0.04f, 0.0f, 1.0f); }
		else if (*cur == 10 && enter) ev_add_light_at_camera(OPENFORGE_LIGHT_POINT);
		else if (*cur == 11 && enter) ev_add_light_at_camera(OPENFORGE_LIGHT_SPOT);
		else if (*cur == 12 && enter)
		{
			int i;
			for (i = OPENFORGE_MAX_BAKE_LIGHTS - 1; i >= 0; i--)
			{
				if (s_env.lights[i].active)
				{
					openforge_env_delete_bake_light_undoable(i);
					forge_set_status("Removed Bake Light #%d [Ctrl+Z] Undo", i + 1);
					break;
				}
			}
		}
		break;

	case OPENFORGE_ENV_TAB_LIGHTMAPS:
		if (*cur == 0 && (enter || left || right))
		{
			s_env_ui.lmap_submode = !s_env_ui.lmap_submode;
			s_env_ui.row_scroll[s_env_ui.tab] = 0;
		}
		else if (s_env_ui.lmap_submode == 0)
		{
			struct openforge_bake_light *lt;
			if (s_env_ui.sel_light < 0 || s_env_ui.sel_light >= OPENFORGE_MAX_BAKE_LIGHTS) s_env_ui.sel_light = 0;
			lt = &s_env.lights[s_env_ui.sel_light];
			if (*cur == 1 && (left || right || enter))
			{
				s_env.rebake.force_cpu = !s_env.rebake.force_cpu;
			}
			else if (*cur == 2 && (left || right || enter))
			{
				s_env.auto_relightmap_on_sky = !s_env.auto_relightmap_on_sky;
			}
			else if (*cur == 3 && enter)
			{
				ev_rebake_from_active_sky_ex(0);
				return;
			}
			else if (*cur == 4 && (left || right || enter))
			{
				s_env.rebake.quality_preset = (s_env.rebake.quality_preset + (left ? 2 : 1)) % 3;
			}
			else if (*cur == 5 && (left || right))
			{
				s_env.rebake.bounce_strength = ev_clampf(s_env.rebake.bounce_strength + dir * 0.05f, 0.0f, 1.0f);
			}
			else if (*cur == 6 && (left || right))
			{
				s_env.rebake.sky_ao_strength = ev_clampf(s_env.rebake.sky_ao_strength + dir * 0.05f, 0.0f, 1.0f);
			}
			else if (*cur == 7 && (left || right))
			{
				s_env.rebake.keep_interior_lamps = ev_clampf(s_env.rebake.keep_interior_lamps + dir * 0.05f, 0.0f, 1.0f);
			}
			else if (*cur == 8 && (left || right))
			{
				int dil = s_env.rebake.uv_dilation_px + (int)dir;
				if (dil < 0) dil = 0;
				if (dil > 12) dil = 12;
				s_env.rebake.uv_dilation_px = dil;
			}
			else if (*cur == 9 && (left || right || enter))
			{
				int dn = (s_env.rebake.denoise_passes + (left ? 3 : 1)) % 4;
				s_env.rebake.denoise_passes = dn;
			}
			else if (*cur == 10 && (left || right))
			{
				s_env.rebake.blend = ev_clampf(s_env.rebake.blend + dir * 0.05f, 0.0f, 1.0f);
			}
			else if (*cur == 11 && enter)
			{
				ev_add_light_at_camera(OPENFORGE_LIGHT_SPOT);
				return;
			}
			else if (*cur == 12 && enter)
			{
				ev_add_light_at_camera(OPENFORGE_LIGHT_POINT);
				return;
			}
			else if (*cur == 13)
			{
				if (enter)
				{
					if (!lt->active) ev_add_light_at_camera(OPENFORGE_LIGHT_SPOT);
					else
					{
						lt->type = (lt->type + 1) % 3;
						ev_auto_rebake_light(s_env_ui.sel_light, NULL, lt->radius);
					}
				}
				else if (left || right)
				{
					s_env_ui.sel_light = (s_env_ui.sel_light + (int)dir + OPENFORGE_MAX_BAKE_LIGHTS) % OPENFORGE_MAX_BAKE_LIGHTS;
				}
			}
			else if (*cur == 14 && lt->active)
			{
				int n = (int)(sizeof(s_light_color_presets) / sizeof(s_light_color_presets[0]));
				int idx = enter ? 0 : ((ev_light_color_preset_index(lt) + (int)dir + n) % n);
				if (enter || left || right)
				{
					lt->color[0] = s_light_color_presets[idx].r;
					lt->color[1] = s_light_color_presets[idx].g;
					lt->color[2] = s_light_color_presets[idx].b;
					ev_auto_rebake_light(s_env_ui.sel_light, NULL, lt->radius);
				}
			}
			else if (*cur == 15 && lt->active && (left || right))
			{
				lt->intensity = ev_clampf(lt->intensity + dir * 0.15f, 0.10f, 8.0f);
				ev_auto_rebake_light(s_env_ui.sel_light, NULL, lt->radius);
			}
			else if (*cur == 16 && lt->active && (left || right))
			{
				float old_r = lt->radius;
				lt->radius = ev_clampf(lt->radius + dir * 2.0f, 2.0f, 120.0f);
				ev_auto_rebake_light(s_env_ui.sel_light, lt->pos, old_r);
			}
			else if (*cur == 17 && lt->active && (left || right))
			{
				float c = ev_clampf(lt->cone_cos, 0.17f, 0.98f);
				float deg = acosf(c) * (180.0f / 3.14159265f);
				deg = ev_clampf(deg + dir * 3.0f, 12.0f, 80.0f);
				lt->cone_cos = cosf(deg * (3.14159265f / 180.0f));
				ev_auto_rebake_light(s_env_ui.sel_light, NULL, lt->radius);
			}
			else if (*cur == 18 && lt->active && (enter || left || right))
			{
				int mode;
				if (!lt->cast_shadows) mode = 0;
				else if (lt->source_radius < 0.05f) mode = 1;
				else if (lt->source_radius < 0.65f) mode = 2;
				else mode = 3;
				mode = (mode + (left ? 3 : 1)) % 4;
				if (mode == 0) { lt->cast_shadows = 0; }
				else if (mode == 1) { lt->cast_shadows = 1; lt->source_radius = 0.0f; }
				else if (mode == 2) { lt->cast_shadows = 1; lt->source_radius = 0.35f; }
				else { lt->cast_shadows = 1; lt->source_radius = 0.95f; }
				ev_auto_rebake_light(s_env_ui.sel_light, NULL, lt->radius);
			}
			else if (*cur == 19 && lt->active && enter)
			{
				struct openforge_bake_light before = *lt;
				float old_p[3] = { lt->pos[0], lt->pos[1], lt->pos[2] };
				float old_r = lt->radius;
				float cy = cosf(g_forge.cam_yaw), sy = sinf(g_forge.cam_yaw);
				float cp = cosf(g_forge.cam_pitch), sp = sinf(g_forge.cam_pitch);
				lt->pos[0] = g_forge.cam_x;
				lt->pos[1] = g_forge.cam_y;
				lt->pos[2] = g_forge.cam_z;
				lt->dir[0] = cp * cy;
				lt->dir[1] = cp * sy;
				lt->dir[2] = sp;
				openforge_3d_history_record_bake_light(s_env_ui.sel_light, &before, lt);
				ev_auto_rebake_light(s_env_ui.sel_light, old_p, old_r);
				forge_set_status("Moved & aimed Bake Light #%d to camera", s_env_ui.sel_light + 1);
				return;
			}
			else if (*cur == 20 && lt->active && enter)
			{
				openforge_env_delete_bake_light_undoable(s_env_ui.sel_light);
				forge_set_status("Deleted Bake Light #%d [Ctrl+Z] Undo", s_env_ui.sel_light + 1);
				return;
			}
			else if (*cur == 21 && enter)
			{
				s_env.rebake.active = 0;
				s_env.rebake.use_sky_radiosity = 0;
				openforge_lightmap_grade_defaults(&s_env.grade);
				openforge_lightmap_reset_live();
				snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Reset Lightmaps to Original Map");
				forge_set_status("Lightmaps Reset to Default");
				return;
			}
		}
		else
		{
			if (*cur == 1 && (enter || left || right)) s_env.grade.enabled = !s_env.grade.enabled;
			else if (*cur >= 2 && *cur <= 4 && (left || right))
			{
				s_env.grade.enabled = 1;
				s_env.grade.tint[*cur - 2] = ev_clampf(s_env.grade.tint[*cur - 2] + dir * 0.05f, 0.1f, 2.0f);
			}
			else if (*cur == 5 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.exposure = ev_clampf(s_env.grade.exposure + dir * 0.05f, 0.1f, 3.0f); }
			else if (*cur == 6 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.gamma = ev_clampf(s_env.grade.gamma + dir * 0.05f, 0.4f, 2.4f); }
			else if (*cur == 7 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.contrast = ev_clampf(s_env.grade.contrast + dir * 0.05f, 0.2f, 2.0f); }
			else if (*cur == 8 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.shadow_lift = ev_clampf(s_env.grade.shadow_lift + dir * 0.02f, 0.0f, 0.35f); }
		}
		break;

	case OPENFORGE_ENV_TAB_SOUND:
		if (*cur == 0 && enter) ev_open_tag_picker('lsnd', -1);
		else if (*cur == 1 && (left || right))
		{
			int np = (s_env.snde_preset + (int)dir + OPENFORGE_SNDE_PRESET_COUNT) % OPENFORGE_SNDE_PRESET_COUNT;
			s_env.snde_preset = np;
			s_env.snde_override = (np != OPENFORGE_SNDE_MAP_DEFAULT);
			if (s_env.snde_override)
			{
				s_env.snde_room_intensity = s_snde_presets[np].room;
				s_env.snde_decay_time = s_snde_presets[np].decay;
				s_env.snde_reflections = s_snde_presets[np].refl;
				s_env.snde_reverb = s_snde_presets[np].rev;
				s_env.snde_diffusion = s_snde_presets[np].diff;
				s_env.snde_density = s_snde_presets[np].dens;
			}
		}
		else if (*cur == 2 && (left || right)) { s_env.snde_override = 1; s_env.snde_preset = OPENFORGE_SNDE_CUSTOM; s_env.snde_room_intensity = ev_clampf(s_env.snde_room_intensity + dir * 0.05f, -1.0f, 0.0f); }
		else if (*cur == 3 && (left || right)) { s_env.snde_override = 1; s_env.snde_preset = OPENFORGE_SNDE_CUSTOM; s_env.snde_decay_time = ev_clampf(s_env.snde_decay_time + dir * 0.25f, 0.1f, 10.0f); }
		else if (*cur == 4 && (left || right)) { s_env.snde_override = 1; s_env.snde_preset = OPENFORGE_SNDE_CUSTOM; s_env.snde_reverb = ev_clampf(s_env.snde_reverb + dir * 0.05f, -1.0f, 0.5f); }
		else if (*cur == 5 && enter) ev_open_tag_picker('ssce', -1);
		else if (*cur == 6 && enter)
		{
			int i;
			for (i = OPENFORGE_ENV_MAX_SSCE - 1; i >= 0; i--)
			{
				if (s_env.ssce[i].active) { s_env.ssce[i].active = 0; forge_set_status("Removed last Sound Scenery"); break; }
			}
		}
		break;

	case OPENFORGE_ENV_TAB_WEATHER:
		if (*cur == 0 && (enter || left || right)) s_env.weather_override = !s_env.weather_override;
		else if (*cur == 1 && enter) ev_open_tag_picker('rain', -1);
		else if (*cur == 2 && (left || right)) { s_env.weather_override = 1; s_env.weather_density = ev_clampf(s_env.weather_density + dir * 0.1f, 0.1f, 3.0f); }
		else if (*cur == 3 && (left || right)) { s_env.weather_override = 1; s_env.weather_flake_scale = ev_clampf(s_env.weather_flake_scale + dir * 0.1f, 0.25f, 3.0f); }
		else if (*cur == 4 && (enter || left || right)) s_env.wind_override = !s_env.wind_override;
		else if (*cur == 5 && enter) ev_open_tag_picker('wind', -1);
		else if (*cur == 6 && (left || right))
		{
			s_env.wind_override = 1;
			s_env.wind_azimuth_deg = fmodf(s_env.wind_azimuth_deg + dir * 15.0f + 360.0f, 360.0f);
			s_env.wind_dir[0] = cosf(s_env.wind_azimuth_deg * EV_DEG_TO_RAD);
			s_env.wind_dir[1] = sinf(s_env.wind_azimuth_deg * EV_DEG_TO_RAD);
		}
		else if (*cur == 7 && (left || right)) { s_env.wind_override = 1; s_env.wind_speed = ev_clampf(s_env.wind_speed + dir * 0.15f, 0.0f, 4.0f); }
		else if (*cur == 8 && enter)
		{
			s_env.weather_override = 1;
			snprintf(s_env.weather_tag_path, sizeof(s_env.weather_tag_path), "levels\\b40\\snow");
			snprintf(s_env.weather_source_map, sizeof(s_env.weather_source_map), "maps/b40.map");
			forge_set_status("Loaded Stock B40 Falling Snow");
		}
		else if (*cur == 9 && enter)
		{
			s_env.weather_override = 1;
			snprintf(s_env.weather_tag_path, sizeof(s_env.weather_tag_path), "levels\\c10\\swamp bugs and rain");
			snprintf(s_env.weather_source_map, sizeof(s_env.weather_source_map), "maps/c10.map");
			forge_set_status("Loaded Stock C10 Rain/Mist");
		}
		break;

	case OPENFORGE_ENV_TAB_MATERIALS:
		if (*cur == 0 && (enter || left || right)) s_env.mat_swaps_enabled = !s_env.mat_swaps_enabled;
		else if (*cur == 1 && (enter || left || right)) s_env.frost_override = !s_env.frost_override;
		else if (*cur == 2 && (left || right)) { s_env.frost_override = 1; s_env.frost_strength = ev_clampf(s_env.frost_strength + dir * 0.05f, 0.05f, 1.0f); }
		else if (*cur == 3 && (left || right)) { s_env.frost_override = 1; s_env.frost_upward_bias = ev_clampf(s_env.frost_upward_bias + dir * 0.05f, 0.0f, 1.0f); }
		else if (*cur == 4 && enter)
		{
			int i, nslots = (s_cap.mat_cap_count > 0) ? s_cap.mat_cap_count : 3;
			s_env.mat_swaps_enabled = 1;
			for (i = 0; i < nslots; i++)
			{
				char const *op = ev_mat_slot_orig_path(i);
				if (ev_stristr(op, "ground") || ev_stristr(op, "dirt") || ev_stristr(op, "grass") || ev_stristr(op, "sand"))
					ev_set_mat_swap_slot(op, "levels\\b40\\shaders\\b40_cliff_snow", "maps/b40.map");
			}
			forge_set_status("Swapped Ground Shaders -> B40 Snow");
		}
		else if (*cur == 5 && enter)
		{
			int i, nslots = (s_cap.mat_cap_count > 0) ? s_cap.mat_cap_count : 3;
			s_env.mat_swaps_enabled = 1;
			for (i = 0; i < nslots; i++)
			{
				char const *op = ev_mat_slot_orig_path(i);
				if (ev_stristr(op, "cliff") || ev_stristr(op, "wall") || ev_stristr(op, "rock") || ev_stristr(op, "boulder"))
					ev_set_mat_swap_slot(op, "levels\\b40\\shaders\\b40_cliff_wall", "maps/b40.map");
			}
			forge_set_status("Swapped Cliffs -> B40 Snowy Rock");
		}
		else if (*cur == 6 && enter)
		{
			memset(s_env.mat_swaps, 0, sizeof(s_env.mat_swaps));
			s_env.mat_swaps_enabled = 0;
			forge_set_status("Cleared All BSP Material Swaps");
		}
		else if (*cur >= 7)
		{
			int slot = *cur - 7;
			char const *op = ev_mat_slot_orig_path(slot);
			if (op[0] && enter)
				ev_open_tag_picker('senv', slot);
			else if (op[0] && (left || right))
			{
				char const *cur_new = ev_mat_slot_new_path(op);
				int idx = -1, p;
				int npre = (int)(sizeof(s_snow_senv_presets) / sizeof(s_snow_senv_presets[0]));
				for (p = 0; p < npre; p++)
				{
					if (cur_new && _stricmp(cur_new, s_snow_senv_presets[p]) == 0) { idx = p; break; }
				}
				idx += (int)dir;
				if (idx < -1) idx = npre - 1;
				if (idx >= npre) idx = -1;
				s_env.mat_swaps_enabled = 1;
				if (idx < 0)
					ev_set_mat_swap_slot(op, "", "");
				else
					ev_set_mat_swap_slot(op, s_snow_senv_presets[idx], "maps/b40.map");
			}
		}
		break;
	}

	if (enter && ev_reset_current_slider_to_stock(s_env_ui.tab, *cur))
	{
		snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Reverted setting to stock baseline");
		forge_set_status("Reverted setting to stock baseline");
	}
	if (left || right || enter)
	{
		ev_auto_clear_matching_overrides();
		openforge_autosave_mark_dirty();
	}

	openforge_env_apply_live();
}

static void ev_draw_subbar_pill(struct of_rect const *r, long font_index, char const *text)
{
	char trunc[180];
	if (!r || r->x1 <= r->x0 || r->y1 <= r->y0)
		return;
	openforge_ui_draw_rect(r->x0, r->y0, r->x1, r->y1, 0x78061428u);
	openforge_ui_draw_rect(r->x0, r->y0, r->x1, (short)(r->y0 + 1), 0x602896FFu);
	openforge_ui_draw_rect(r->x0, (short)(r->y1 - 1), r->x1, r->y1, 0x602896FFu);
	openforge_ui_draw_rect(r->x0, r->y0, (short)(r->x0 + 1), r->y1, 0x602896FFu);
	openforge_ui_draw_rect((short)(r->x1 - 1), r->y0, r->x1, r->y1, 0x602896FFu);
	if (text && text[0])
	{
		of_panel_fit_text(text, (int)(r->x1 - r->x0) - 16, 0, font_index, trunc, sizeof(trunc));
		openforge_ui_draw_str_box_vcenter(0, font_index, (short)(r->x0 + 8), r->y0,
			(short)(r->x1 - 8), r->y1, 2, trunc, 0xFFB8E2FFu);
	}
}

static void ev_row_text(int tab, int row, char *lbl, size_t lsz, char *val, size_t vsz)
{
	val[0] = '\0';
	switch (tab)
	{
	case OPENFORGE_ENV_TAB_SKY:
		if (row == 0) { snprintf(lbl, lsz, "SKYBOX TAG [ENTER]:"); snprintf(val, vsz, "%s", s_env.sky_override && s_env.sky_tag_path[0] ? ev_short_path(s_env.sky_tag_path) : "<MAP DEFAULT>"); }
		else if (row == 1) { snprintf(lbl, lsz, "CLOUD MOTION & DENSITY:"); snprintf(val, vsz, "%s", s_env.cloud_override ? "ON" : "OFF"); }
		else if (row == 2) { snprintf(lbl, lsz, "CLOUD DENSITY SCALE:"); snprintf(val, vsz, "%.2fx", s_env.cloud_density); }
		else if (row == 3) { snprintf(lbl, lsz, "CLOUD DRIFT SPEED:"); snprintf(val, vsz, "%.2fx", s_env.cloud_drift_speed); }
		else if (row == 4) { snprintf(lbl, lsz, "CLOUD DRIFT ANGLE:"); snprintf(val, vsz, "%.0f DEG", s_env.cloud_drift_angle_deg); }
		else if (row == 5) { snprintf(lbl, lsz, "TARGET BSP CLUSTER:"); snprintf(val, vsz, s_env.sky_cluster_target < 0 ? "ALL CLUSTERS" : "CLUSTER #%d", s_env.sky_cluster_target); }
		else if (row == 6) { snprintf(lbl, lsz, "PRESET: DYNAMIC DAY/NIGHT CYCLE"); snprintf(val, vsz, s_env.day_night.enabled ? "[ACTIVE]" : "[ENTER] APPLY"); }
		else if (row == 7) { snprintf(lbl, lsz, "PRESET: WINTER BLIZZARD"); snprintf(val, vsz, "[ENTER] APPLY"); }
		else if (row == 8) { snprintf(lbl, lsz, "PRESET: TWILIGHT STORM"); snprintf(val, vsz, "[ENTER] APPLY"); }
		else if (row == 9) { snprintf(lbl, lsz, "PRESET: NIGHTFALL"); snprintf(val, vsz, "[ENTER] APPLY"); }
		else { snprintf(lbl, lsz, "RESET ALL ENVIRONMENT EDITS"); snprintf(val, vsz, "[ENTER] RESET"); }
		break;

	case OPENFORGE_ENV_TAB_CYCLE:
	{
		struct openforge_day_night_state const *dn = &s_env.day_night;
		if (row == 0) { snprintf(lbl, lsz, "DAY/NIGHT CYCLE [ENTER]:"); snprintf(val, vsz, "%s", dn->enabled ? "ACTIVE" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "SKY MODE:"); snprintf(val, vsz, "%s", openforge_dn_mode_name(dn->mode)); }
		else if (row == 2) { snprintf(lbl, lsz, "NIGHT SKY TAG [ENTER]:"); snprintf(val, vsz, "%s", dn->night_sky_tag_path[0] ? ev_short_path(dn->night_sky_tag_path) : "<PROCEDURAL NIGHT>"); }
		else if (row == 3) { snprintf(lbl, lsz, "NIGHT SKY YAW [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->night_sky_yaw_deg); }
		else if (row == 4) { snprintf(lbl, lsz, "NIGHT SKY PITCH [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->night_sky_pitch_deg); }
		else if (row == 5) { snprintf(lbl, lsz, "NIGHT SKY ROLL [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->night_sky_roll_deg); }
		else if (row == 6) { snprintf(lbl, lsz, "NIGHT SKY SPIN:"); snprintf(val, vsz, "%s", dn->night_sky_spin ? "SLOW SPIN" : "LOCKED"); }
		else if (row == 7) { snprintf(lbl, lsz, "DAY SKY TAG [ENTER]:"); snprintf(val, vsz, "%s", (s_env.sky_override && s_env.sky_tag_path[0]) ? ev_short_path(s_env.sky_tag_path) : "<MAP DEFAULT SKY>"); }
		else if (row == 8) { snprintf(lbl, lsz, "DAY SKY YAW [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->day_sky_yaw_deg); }
		else if (row == 9) { snprintf(lbl, lsz, "DAY SKY PITCH [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->day_sky_pitch_deg); }
		else if (row == 10) { snprintf(lbl, lsz, "DAY SKY ROLL [ENT=0]:"); snprintf(val, vsz, "%+.0f DEG", dn->day_sky_roll_deg); }
		else if (row == 11) { snprintf(lbl, lsz, "ATMOSPHERE PRESET:"); snprintf(val, vsz, "%s", openforge_dn_palette_name(dn->palette)); }
		else if (row == 12) { snprintf(lbl, lsz, "GAMEPLAY CYCLE LENGTH:"); snprintf(val, vsz, "%.0fS (%.0fM)", dn->cycle_period_sec, dn->cycle_period_sec / 60.0f); }
		else if (row == 13)
		{
			int hh = (int)dn->start_time_hours;
			int mm = (int)((dn->start_time_hours - (float)hh) * 60.0f + 0.5f);
			if (mm >= 60) { mm = 0; hh = (hh + 1) % 24; }
			snprintf(lbl, lsz, "MATCH START TIME:");
			snprintf(val, vsz, "%02d:%02d %s", hh, mm, openforge_dn_phase_name(dn->start_time_hours));
		}
		else if (row == 14)
		{
			int hh = (int)dn->preview_time_hours;
			int mm = (int)((dn->preview_time_hours - (float)hh) * 60.0f + 0.5f);
			if (mm >= 60) { mm = 0; hh = (hh + 1) % 24; }
			snprintf(lbl, lsz, "PREVIEW TIME SCRUB:");
			snprintf(val, vsz, "%02d:%02d %s", hh, mm, openforge_dn_phase_name(dn->preview_time_hours));
		}
		else if (row == 15) { snprintf(lbl, lsz, "EDITOR PREVIEW SPEED:"); snprintf(val, vsz, "%s", openforge_dn_speed_label(dn->preview_speed_idx)); }
		else if (row == 16) { snprintf(lbl, lsz, "SUN ORBIT COMPASS:"); snprintf(val, vsz, "%.0f DEG", dn->orbit_azimuth_deg); }
		else if (row == 17) { snprintf(lbl, lsz, "SUN ORBIT TILT:"); snprintf(val, vsz, "%.0f DEG", dn->orbit_tilt_deg); }
		else if (row == 18)
		{
			snprintf(lbl, lsz, "LIGHTING STYLE [ENT]:");
			if (dn->lighting_style == OF_DN_LIGHT_SKY_ONLY)
				snprintf(val, vsz, "%s", openforge_dn_lighting_style_name(dn->lighting_style));
			else
				snprintf(val, vsz, "%s (%.1fX)", openforge_dn_lighting_style_name(dn->lighting_style), dn->dynamic_light_intensity);
		}
		else if (row == 19) { snprintf(lbl, lsz, "MIDNIGHT BASE LIGHTMAP:"); snprintf(val, vsz, "%s", dn->auto_twilight_lightmap ? "ON [ENT=BAKE]" : "OFF"); }
		else if (row == 20) { snprintf(lbl, lsz, "DUSK/NIGHT MOOD TINT:"); snprintf(val, vsz, "%s", openforge_dn_mood_name(dn->screen_mood_tint)); }
		else if (row == 21) { snprintf(lbl, lsz, "STARS, MOON & CLOUDS:"); snprintf(val, vsz, "%s", openforge_dn_extras_name(dn->sky_extras)); }
		else { snprintf(lbl, lsz, "AUTO NIGHT LAMPS (HS):"); snprintf(val, vsz, "%s", dn->auto_night_lamps ? "ON" : "OFF"); }
		break;
	}

	case OPENFORGE_ENV_TAB_FOG:
		if (row == 0) { snprintf(lbl, lsz, "OUTDOOR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.outdoor_override ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "OUTDOOR FOG RED:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[0] * 255.0f)); }
		else if (row == 2) { snprintf(lbl, lsz, "OUTDOOR FOG GREEN:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[1] * 255.0f)); }
		else if (row == 3) { snprintf(lbl, lsz, "OUTDOOR FOG BLUE:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[2] * 255.0f)); }
		else if (row == 4) { snprintf(lbl, lsz, "OUTDOOR FOG DENSITY:"); snprintf(val, vsz, "%d%%", (int)(s_env.outdoor_density * 100.0f)); }
		else if (row == 5) { snprintf(lbl, lsz, "FOG START DISTANCE:"); snprintf(val, vsz, "%.0f", s_env.outdoor_start); }
		else if (row == 6) { snprintf(lbl, lsz, "FOG OPAQUE DISTANCE:"); snprintf(val, vsz, "%.0f", s_env.outdoor_opaque); }
		else if (row == 7) { snprintf(lbl, lsz, "INDOOR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.indoor_override ? "ON" : "OFF"); }
		else if (row == 8) { snprintf(lbl, lsz, "INDOOR FOG DENSITY:"); snprintf(val, vsz, "%d%%", (int)(s_env.indoor_density * 100.0f)); }
		else if (row == 9) { snprintf(lbl, lsz, "PLANAR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.planar_override ? "ON" : "OFF"); }
		else { snprintf(lbl, lsz, "PLANAR FOG HEIGHT DELTA:"); snprintf(val, vsz, "%+.1f", s_env.planar_height_delta); }
		break;

	case OPENFORGE_ENV_TAB_SUN:
		if (row == 0) { snprintf(lbl, lsz, "SUN & SHADOW OVERRIDE:"); snprintf(val, vsz, "%s", s_env.sun_override ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "SUN AZIMUTH ANGLE:"); snprintf(val, vsz, "%.0f DEG", s_env.sun_azimuth_deg); }
		else if (row == 2) { snprintf(lbl, lsz, "SUN ELEVATION ANGLE:"); snprintf(val, vsz, "%.0f DEG", s_env.sun_elevation_deg); }
		else if (row == 3) { snprintf(lbl, lsz, "SUN INTENSITY:"); snprintf(val, vsz, "%.2fx", s_env.sun_intensity); }
		else if (row == 4) { snprintf(lbl, lsz, "SHADOW STRENGTH:"); snprintf(val, vsz, "%d%%", (int)(s_env.sun_shadow_strength * 100.0f)); }
		else if (row == 5) { snprintf(lbl, lsz, "SYNC OBJECT SHADOWS:"); snprintf(val, vsz, "%s", s_env.sun_sync_dynamic_shadows ? "ON" : "OFF"); }
		else if (row == 6) { snprintf(lbl, lsz, "3D SUN AIM GIZMO:"); snprintf(val, vsz, "%s", s_env.sun_show_gizmo ? "ON" : "OFF"); }
		else if (row == 7) { snprintf(lbl, lsz, "REBAKE TERRAIN & SHADOWS:"); snprintf(val, vsz, "[ENTER] REBAKE"); }
		else if (row == 8) { snprintf(lbl, lsz, "BSP DEFAULT LIGHTING:"); snprintf(val, vsz, "%s", s_env.bsp_light_override ? "ON" : "OFF"); }
		else if (row == 9) { snprintf(lbl, lsz, "AMBIENT BLUE TINT:"); snprintf(val, vsz, "%d%%", (int)(s_env.ambient_color[2] * 100.0f)); }
		else if (row == 10) { snprintf(lbl, lsz, "+ PLACE POINT LIGHT"); snprintf(val, vsz, "%d ACTIVE", ev_count_lights()); }
		else if (row == 11) { snprintf(lbl, lsz, "+ PLACE SPOTLIGHT"); snprintf(val, vsz, "[ENTER] PLACE"); }
		else { snprintf(lbl, lsz, "DELETE LAST BAKE LIGHT"); snprintf(val, vsz, "[ENTER] DELETE"); }
		break;

	case OPENFORGE_ENV_TAB_LIGHTMAPS:
		if (row == 0)
		{
			snprintf(lbl, lsz, "LIGHTMAP MODE [LEFT/RIGHT]:");
			snprintf(val, vsz, "%s", s_env_ui.lmap_submode ? "COLOR GRADING" : "REBAKE & LIGHTS");
		}
		else if (s_env_ui.lmap_submode == 0)
		{
			static char const *const s_qnames[3] = { "FAST", "BALANCED", "ULTRA" };
			int q = (s_env.rebake.quality_preset < 0 || s_env.rebake.quality_preset > 2) ? 1 : s_env.rebake.quality_preset;
			struct openforge_bake_light const *lt = &s_env.lights[(s_env_ui.sel_light >= 0 && s_env_ui.sel_light < OPENFORGE_MAX_BAKE_LIGHTS) ? s_env_ui.sel_light : 0];
			if (row == 1)
			{
				snprintf(lbl, lsz, "BAKE ENGINE [LEFT/RIGHT]:");
				if (s_env.rebake.force_cpu)
					snprintf(val, vsz, "CPU FORCED");
				else if (openforge_lightmap_gpu_is_ready())
				{
					double ms = openforge_lightmap_last_bake_ms();
					if (ms > 0.1 && openforge_lightmap_last_used_gpu())
						snprintf(val, vsz, "GPU COMPUTE (%.0f MS)", ms);
					else
						snprintf(val, vsz, "GPU COMPUTE READY");
				}
				else
					snprintf(val, vsz, "CPU FALLBACK");
			}
			else if (row == 2) { snprintf(lbl, lsz, "AUTO-RELIGHT ON SKY CHANGE:"); snprintf(val, vsz, "%s", s_env.auto_relightmap_on_sky ? "ON" : "OFF"); }
			else if (row == 3) { snprintf(lbl, lsz, "REBAKE ALL LIGHTMAPS:"); snprintf(val, vsz, openforge_lightmap_is_showing_before() ? "[BEFORE VIEW] [Alt+L]" : "[ENTER] (%d PAGES) [Alt+L]", openforge_lightmap_baked_page_count()); }
			else if (row == 4) { snprintf(lbl, lsz, "REBAKE QUALITY PRESET:"); snprintf(val, vsz, "%s", s_qnames[q]); }
			else if (row == 5) { snprintf(lbl, lsz, "1-BOUNCE GI STRENGTH:"); snprintf(val, vsz, "%d%%", (int)(s_env.rebake.bounce_strength * 100.0f)); }
			else if (row == 6) { snprintf(lbl, lsz, "SKY-VISIBILITY AMBIENT OCCLUSION:"); snprintf(val, vsz, "%d%%", (int)(s_env.rebake.sky_ao_strength * 100.0f)); }
			else if (row == 7) { snprintf(lbl, lsz, "PRESERVE INDOOR LAMPS:"); snprintf(val, vsz, "%d%%", (int)(s_env.rebake.keep_interior_lamps * 100.0f)); }
			else if (row == 8) { snprintf(lbl, lsz, "UV GUTTER DILATION:"); snprintf(val, vsz, "%d PX", s_env.rebake.uv_dilation_px); }
			else if (row == 9) { snprintf(lbl, lsz, "ATROUS DENOISE PASSES:"); snprintf(val, vsz, "%d PASS%s", s_env.rebake.denoise_passes, s_env.rebake.denoise_passes == 1 ? "" : "ES"); }
			else if (row == 10) { snprintf(lbl, lsz, "REBAKE BLEND STRENGTH:"); snprintf(val, vsz, "%d%%", (int)(s_env.rebake.blend * 100.0f)); }
			else if (row == 11) { snprintf(lbl, lsz, "+ ADD SPOTLIGHT AT CAMERA:"); snprintf(val, vsz, "[ENTER] PLACE"); }
			else if (row == 12) { snprintf(lbl, lsz, "+ ADD POINT LIGHT AT CAMERA:"); snprintf(val, vsz, "[ENTER] PLACE"); }
			else if (row == 13)
			{
				snprintf(lbl, lsz, "SELECTED LIGHT #%d (%d ACTIVE):", s_env_ui.sel_light + 1, ev_count_lights());
				snprintf(val, vsz, lt->active ?
					(lt->type == OPENFORGE_LIGHT_SPOT ? "SPOTLIGHT [ENT=TYPE]" :
					 (lt->type == OPENFORGE_LIGHT_DIRECTIONAL ? "DIRECTIONAL [ENT=TYPE]" : "POINT LIGHT [ENT=TYPE]"))
					: "EMPTY [ENT=+SPOT]");
			}
			else if (row == 14)
			{
				snprintf(lbl, lsz, "LIGHT COLOR PRESET:");
				snprintf(val, vsz, "%s", lt->active ? s_light_color_presets[ev_light_color_preset_index(lt)].name : "--");
			}
			else if (row == 15)
			{
				snprintf(lbl, lsz, "LIGHT INTENSITY:");
				if (lt->active) snprintf(val, vsz, "%.2fx", lt->intensity);
				else snprintf(val, vsz, "--");
			}
			else if (row == 16)
			{
				snprintf(lbl, lsz, "LIGHT RADIUS:");
				if (lt->active) snprintf(val, vsz, "%.0fM", lt->radius);
				else snprintf(val, vsz, "--");
			}
			else if (row == 17)
			{
				snprintf(lbl, lsz, "SPOTLIGHT CONE ANGLE:");
				if (lt->active && lt->type == OPENFORGE_LIGHT_SPOT)
				{
					float deg = acosf(ev_clampf(lt->cone_cos, 0.17f, 0.98f)) * (180.0f / 3.14159265f);
					snprintf(val, vsz, "%.0f DEG", deg);
				}
				else snprintf(val, vsz, lt->active ? "SPOT ONLY" : "--");
			}
			else if (row == 18)
			{
				snprintf(lbl, lsz, "SHADOWS / PENUMBRA:");
				if (!lt->active) snprintf(val, vsz, "--");
				else if (!lt->cast_shadows) snprintf(val, vsz, "OFF");
				else if (lt->source_radius < 0.05f) snprintf(val, vsz, "HARD");
				else if (lt->source_radius < 0.65f) snprintf(val, vsz, "SOFT (%.2fM)", lt->source_radius);
				else snprintf(val, vsz, "VERY SOFT (%.2fM)", lt->source_radius);
			}
			else if (row == 19)
			{
				snprintf(lbl, lsz, "AIM / MOVE LIGHT TO CAMERA:");
				snprintf(val, vsz, lt->active ? "[ENTER] MOVE + AIM" : "--");
			}
			else if (row == 20)
			{
				snprintf(lbl, lsz, "DELETE SELECTED LIGHT:");
				snprintf(val, vsz, lt->active ? "[ENTER] DELETE" : "--");
			}
			else
			{
				snprintf(lbl, lsz, "RESET LIGHTMAPS TO DEFAULT");
				snprintf(val, vsz, "[ENTER] RESET");
			}
		}
		else
		{
			if (row == 1) { snprintf(lbl, lsz, "LIGHTMAP COLOR GRADING:"); snprintf(val, vsz, "%s", s_env.grade.enabled ? "ON" : "OFF"); }
			else if (row == 2) { snprintf(lbl, lsz, "COLOR TINT RED:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[0]); }
			else if (row == 3) { snprintf(lbl, lsz, "COLOR TINT GREEN:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[1]); }
			else if (row == 4) { snprintf(lbl, lsz, "COLOR TINT BLUE:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[2]); }
			else if (row == 5) { snprintf(lbl, lsz, "LIGHTMAP EXPOSURE:"); snprintf(val, vsz, "%.2fx", s_env.grade.exposure); }
			else if (row == 6) { snprintf(lbl, lsz, "LIGHTMAP GAMMA:"); snprintf(val, vsz, "%.2f", s_env.grade.gamma); }
			else if (row == 7) { snprintf(lbl, lsz, "LIGHTMAP CONTRAST:"); snprintf(val, vsz, "%.2f", s_env.grade.contrast); }
			else { snprintf(lbl, lsz, "SHADOW FLOOR LIFT:"); snprintf(val, vsz, "%.2f", s_env.grade.shadow_lift); }
		}
		break;

	case OPENFORGE_ENV_TAB_SOUND:
		if (row == 0) { snprintf(lbl, lsz, "AMBIENT SOUND LOOP (LSND):"); snprintf(val, vsz, "%s", s_env.bg_sound_override && s_env.bg_sound_path[0] ? ev_short_path(s_env.bg_sound_path) : "<MAP DEFAULT>"); }
		else if (row == 1)
		{
			int sp = s_env.snde_preset;
			if (sp < 0 || sp >= OPENFORGE_SNDE_PRESET_COUNT) sp = 0;
			snprintf(lbl, lsz, "EAX REVERB PRESET:");
			snprintf(val, vsz, "%s", s_snde_presets[sp].name);
		}
		else if (row == 2) { snprintf(lbl, lsz, "ROOM INTENSITY:"); snprintf(val, vsz, "%.2f", s_env.snde_room_intensity); }
		else if (row == 3) { snprintf(lbl, lsz, "REVERB DECAY TIME:"); snprintf(val, vsz, "%.2f SEC", s_env.snde_decay_time); }
		else if (row == 4) { snprintf(lbl, lsz, "REVERB GAIN:"); snprintf(val, vsz, "%.2f", s_env.snde_reverb); }
		else if (row == 5) { snprintf(lbl, lsz, "+ PLACE SOUND SCENERY"); snprintf(val, vsz, "%d PLACED", ev_count_ssce()); }
		else { snprintf(lbl, lsz, "DELETE LAST SOUND SCENERY"); snprintf(val, vsz, "[ENTER] DELETE"); }
		break;

	case OPENFORGE_ENV_TAB_WEATHER:
		if (row == 0) { snprintf(lbl, lsz, "WEATHER OVERRIDE:"); snprintf(val, vsz, "%s", s_env.weather_override ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "WEATHER PARTICLE TAG (RAIN):"); snprintf(val, vsz, "%s", s_env.weather_override && s_env.weather_tag_path[0] ? ev_short_path(s_env.weather_tag_path) : "<MAP DEFAULT>"); }
		else if (row == 2) { snprintf(lbl, lsz, "WEATHER DENSITY SCALE:"); snprintf(val, vsz, "%.2fx", s_env.weather_density); }
		else if (row == 3) { snprintf(lbl, lsz, "FLAKE / DROP SCALE:"); snprintf(val, vsz, "%.2fx", s_env.weather_flake_scale); }
		else if (row == 4) { snprintf(lbl, lsz, "WIND OVERRIDE:"); snprintf(val, vsz, "%s", s_env.wind_override ? "ON" : "OFF"); }
		else if (row == 5) { snprintf(lbl, lsz, "WIND TAG:"); snprintf(val, vsz, "%s", s_env.wind_override && s_env.wind_tag_path[0] ? ev_short_path(s_env.wind_tag_path) : "<MAP DEFAULT>"); }
		else if (row == 6) { snprintf(lbl, lsz, "WIND AZIMUTH ANGLE:"); snprintf(val, vsz, "%.0f DEG", s_env.wind_azimuth_deg); }
		else if (row == 7) { snprintf(lbl, lsz, "WIND SPEED SCALE:"); snprintf(val, vsz, "%.2fx", s_env.wind_speed); }
		else if (row == 8) { snprintf(lbl, lsz, "QUICK LOAD: B40 FALLING SNOW"); snprintf(val, vsz, "[ENTER] LOAD"); }
		else { snprintf(lbl, lsz, "QUICK LOAD: C10 SWAMP RAIN"); snprintf(val, vsz, "[ENTER] LOAD"); }
		break;

	case OPENFORGE_ENV_TAB_MATERIALS:
		if (row == 0) { snprintf(lbl, lsz, "BSP MATERIAL SWAPS:"); snprintf(val, vsz, "%s (%d ACTIVE)", s_env.mat_swaps_enabled ? "ON" : "OFF", ev_count_mat_swaps()); }
		else if (row == 1) { snprintf(lbl, lsz, "SNOW FROST OVERLAY:"); snprintf(val, vsz, "%s", s_env.frost_override ? "ON" : "OFF"); }
		else if (row == 2) { snprintf(lbl, lsz, "FROST INTENSITY:"); snprintf(val, vsz, "%d%%", (int)(s_env.frost_strength * 100.0f)); }
		else if (row == 3) { snprintf(lbl, lsz, "FROST UPWARD BIAS:"); snprintf(val, vsz, "%d%%", (int)(s_env.frost_upward_bias * 100.0f)); }
		else if (row == 4) { snprintf(lbl, lsz, "BULK SWAP: GROUND -> SNOW"); snprintf(val, vsz, "[ENTER] APPLY"); }
		else if (row == 5) { snprintf(lbl, lsz, "BULK SWAP: CLIFFS -> SNOW ROCK"); snprintf(val, vsz, "[ENTER] APPLY"); }
		else if (row == 6) { snprintf(lbl, lsz, "CLEAR ALL MATERIAL SWAPS"); snprintf(val, vsz, "[ENTER] CLEAR"); }
		else
		{
			char const *op = ev_mat_slot_orig_path(row - 7);
			char const *np = ev_mat_slot_new_path(op);
			snprintf(lbl, lsz, "MATERIAL: %s", ev_short_path(op));
			snprintf(val, vsz, "%s", np && np[0] ? ev_short_path(np) : "<ORIGINAL>");
		}
		break;
	}
}

int openforge_env_toggle_lightmap_before_after(void)
{
	struct openforge_lightmap_grade eff;
	int res;
	ev_ensure_init();
	ev_build_effective_grade(&eff);
	res = openforge_lightmap_toggle_before_after(&eff, &s_env.rebake);
	if (res == 1)
		snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Previewing BEFORE (Original Map Lightmap) - [Alt+L] Toggle");
	else if (res == 0)
		snprintf(s_env_ui.status_line, sizeof(s_env_ui.status_line), "Previewing AFTER (Rebaked / Graded Lightmap) - [Alt+L] Toggle");
	return res;
}

void openforge_env_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	char subbar_txt[180], hdr_right[48];
	int i;

	ev_ensure_init();

	if (s_env_ui.picking_active)
	{
		int vis, start = 0;
		of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
			OF_PANEL_LEFT_COMPACT, 1, 0, 1, &lay);
		{
			static char const *const s_pick_tab[1] = { "PICKER" };
			snprintf(hdr_right, sizeof(hdr_right), "%d CHOICES", s_env_ui.pick_count);
			of_panel_draw_frame(&lay, font_index,
				"SELECT CROSS-MAP DONOR TAG", hdr_right,
				s_pick_tab, 0, s_env_ui.status_line,
				"[UP/DOWN] SELECT   [ENTER] APPLY DONOR TAG   [ESC] BACK");
		}
		snprintf(subbar_txt, sizeof(subbar_txt), "FILTER GROUP: '%c%c%c%c'   (MAPS / CUSTOM MAPS / MCC MAPS)",
			(char)((s_env_ui.pick_group >> 24) & 0xFFu),
			(char)((s_env_ui.pick_group >> 16) & 0xFFu),
			(char)((s_env_ui.pick_group >> 8) & 0xFFu),
			(char)(s_env_ui.pick_group & 0xFFu));
		ev_draw_subbar_pill(&lay.subbar_rect, font_index, subbar_txt);

		if (s_env_ui.pick_scroll > s_env_ui.pick_cursor) s_env_ui.pick_scroll = s_env_ui.pick_cursor;
		if (s_env_ui.pick_cursor >= s_env_ui.pick_scroll + lay.max_visible_rows)
			s_env_ui.pick_scroll = s_env_ui.pick_cursor - lay.max_visible_rows + 1;
		if (s_env_ui.pick_scroll < 0) s_env_ui.pick_scroll = 0;
		start = s_env_ui.pick_scroll;

		for (vis = 0; vis < lay.max_visible_rows && start + vis < s_env_ui.pick_count; vis++)
		{
			int idx = start + vis;
			char const *src = s_env_ui.picks[idx].source_map[0] ? ev_short_path(s_env_ui.picks[idx].source_map) : "MAP";
			of_panel_draw_row(&lay, font_index, vis, idx == s_env_ui.pick_cursor,
				ev_short_path(s_env_ui.picks[idx].tag_path), src,
				(idx == s_env_ui.pick_cursor) ? 0xFFFFFFFFu : 0xFF9AC8FFu);
		}
		of_panel_draw_scrollbar(&lay, s_env_ui.pick_count, s_env_ui.pick_scroll);
		return;
	}

	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_LEFT_COMPACT, OPENFORGE_ENV_TAB_COUNT, 0, 1, &lay);

	snprintf(hdr_right, sizeof(hdr_right), "TAB %d / %d", s_env_ui.tab + 1, OPENFORGE_ENV_TAB_COUNT);
	of_panel_draw_frame(&lay, font_index,
		"ENVIRONMENT STUDIO", hdr_right,
		s_tab_names, s_env_ui.tab, s_env_ui.status_line,
		"[Q/E] SWITCH TAB   [UP/DOWN] SELECT ROW   [LEFT/RIGHT] ADJUST   [ENTER] SET / RESET   [ESC] CLOSE");

	if (s_env.day_night.enabled)
	{
		int hh = (int)s_env.day_night.preview_time_hours;
		int mm = (int)((s_env.day_night.preview_time_hours - (float)hh) * 60.0f + 0.5f);
		if (mm >= 60) { mm = 0; hh = (hh + 1) % 24; }
		snprintf(subbar_txt, sizeof(subbar_txt),
			"CYCLE: ACTIVE   TIME: %02d:%02d (%s)   LENGTH: %.0fM   SUN LIGHT: %s",
			hh, mm, openforge_dn_phase_name(s_env.day_night.preview_time_hours),
			s_env.day_night.cycle_period_sec / 60.0f,
			s_env.day_night.dynamic_sun_light ? "ON" : "OFF");
	}
	else
	{
		snprintf(subbar_txt, sizeof(subbar_txt),
			"SKY: %s   SUN: %s   CLOUDS: %s   WEATHER: %s   MATERIALS: %d   FROST: %s",
			s_env.sky_override ? "CUSTOM" : "MAP",
			s_env.sun_override ? "CUSTOM" : "MAP",
			s_env.cloud_override ? "CUSTOM" : "MAP",
			s_env.weather_override ? "CUSTOM" : "MAP",
			ev_count_mat_swaps(),
			s_env.frost_override ? "ON" : "OFF");
	}
	ev_draw_subbar_pill(&lay.subbar_rect, font_index, subbar_txt);

	{
		int rows = ev_tab_row_count(s_env_ui.tab);
		int cur = s_env_ui.row_cursor[s_env_ui.tab];
		int *scr = &s_env_ui.row_scroll[s_env_ui.tab];
		if (cur >= rows) cur = rows - 1;
		if (cur < 0) cur = 0;
		if (*scr > cur) *scr = cur;
		if (cur >= *scr + lay.max_visible_rows)
			*scr = cur - lay.max_visible_rows + 1;
		if (*scr < 0) *scr = 0;

		for (i = 0; i < lay.max_visible_rows && (*scr + i) < rows; i++)
		{
			int r = *scr + i;
			char lbl[96], val[96];
			int sel = (r == cur);
			ev_row_text(s_env_ui.tab, r, lbl, sizeof(lbl), val, sizeof(val));
			of_panel_draw_row(&lay, font_index, i, sel, lbl, val, sel ? 0xFFFFFFFFu : 0xFF9AC8FFu);
		}
		of_panel_draw_scrollbar(&lay, rows, *scr);
	}
}

/* ---------- .ofproj persistence */

void openforge_env_write_ofproj(FILE *f)
{
	int i;
	if (!f)
		return;
	ev_ensure_init();
	fprintf(f, "ENV|sky=%d|%s|%s|out=%d|%.3f|%.3f|%.3f|%.3f|%.1f|%.1f|in=%d|%.3f|%.3f|%.3f|%.3f|%.1f|%.1f|plan=%d|%.2f\n",
		s_env.sky_override, s_env.sky_tag_path, s_env.sky_source_map,
		s_env.outdoor_override, s_env.outdoor_color[0], s_env.outdoor_color[1], s_env.outdoor_color[2],
		s_env.outdoor_density, s_env.outdoor_start, s_env.outdoor_opaque,
		s_env.indoor_override, s_env.indoor_color[0], s_env.indoor_color[1], s_env.indoor_color[2],
		s_env.indoor_density, s_env.indoor_start, s_env.indoor_opaque,
		s_env.planar_override, s_env.planar_height_delta);
	fprintf(f, "ENV_SUN|%d|%.2f|%.2f|%.2f|%.2f|%d|%d|%d|%.3f|%.3f|%.3f\n",
		s_env.sun_override, s_env.sun_azimuth_deg, s_env.sun_elevation_deg,
		s_env.sun_intensity, s_env.sun_shadow_strength,
		s_env.sun_sync_lightmap, s_env.sun_sync_dynamic_shadows, s_env.sun_show_gizmo,
		s_env.sun_tint[0], s_env.sun_tint[1], s_env.sun_tint[2]);
	fprintf(f, "ENV_CLOUD|%d|%.2f|%.2f|%.1f|%.3f|%.3f|%.3f\n",
		s_env.cloud_override, s_env.cloud_density, s_env.cloud_drift_speed, s_env.cloud_drift_angle_deg,
		s_env.cloud_tint[0], s_env.cloud_tint[1], s_env.cloud_tint[2]);
	fprintf(f, "ENV_LIGHT|bsp=%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|grade=%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|rebake=%d|%.3f|%d|%d|%.3f|%.3f|%d|%d\n",
		s_env.bsp_light_override, s_env.ambient_color[0], s_env.ambient_color[1], s_env.ambient_color[2],
		s_env.distant0_color[0], s_env.distant0_color[1], s_env.distant0_color[2],
		s_env.grade.enabled, s_env.grade.tint[0], s_env.grade.tint[1], s_env.grade.tint[2],
		s_env.grade.exposure, s_env.grade.gamma, s_env.grade.contrast, s_env.grade.shadow_lift,
		s_env.rebake.active, s_env.rebake.blend, s_env.rebake.use_collision_rays,
		s_env.rebake.quality_preset, s_env.rebake.sky_ao_strength, s_env.rebake.keep_interior_lamps,
		s_env.rebake.uv_dilation_px, s_env.rebake.denoise_passes);
	fprintf(f, "ENV_SOUND|bg=%d|%s|%s|snde=%d|%d|%.3f|%.3f|%.3f|%.3f|rain=%d|%s|%s|wind=%d|%.2f|%.2f|%.2f\n",
		s_env.bg_sound_override, s_env.bg_sound_path, s_env.bg_sound_map,
		s_env.snde_override, s_env.snde_preset, s_env.snde_room_intensity, s_env.snde_decay_time,
		s_env.snde_reflections, s_env.snde_reverb,
		s_env.weather_override, s_env.weather_tag_path, s_env.weather_source_map,
		s_env.wind_override, s_env.wind_dir[0], s_env.wind_dir[1], s_env.wind_vel_max);
	fprintf(f, "ENV_WEATHER|%.2f|%.2f|%s|%s|%.1f|%.2f\n",
		s_env.weather_density, s_env.weather_flake_scale,
		s_env.wind_tag_path, s_env.wind_source_map,
		s_env.wind_azimuth_deg, s_env.wind_speed);
	fprintf(f, "ENV_MAT|en=%d|||\n", s_env.mat_swaps_enabled);
	for (i = 0; i < OPENFORGE_ENV_MAX_MAT_SWAPS; i++)
	{
		if (!s_env.mat_swaps[i].active) continue;
		fprintf(f, "ENV_MAT|slot|%s|%s|%s\n",
			s_env.mat_swaps[i].orig_shader, s_env.mat_swaps[i].new_shader, s_env.mat_swaps[i].source_map);
	}
	fprintf(f, "ENV_FROST|%d|%.2f|%.3f|%.3f|%.3f|%.2f\n",
		s_env.frost_override, s_env.frost_strength,
		s_env.frost_tint[0], s_env.frost_tint[1], s_env.frost_tint[2], s_env.frost_upward_bias);
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		struct openforge_bake_light const *lt = &s_env.lights[i];
		if (!lt->active) continue;
		fprintf(f, "BAKE_LIGHT|%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.2f|%.2f|%.2f|%d|%.2f\n",
			lt->type, lt->pos[0], lt->pos[1], lt->pos[2], lt->dir[0], lt->dir[1], lt->dir[2],
			lt->color[0], lt->color[1], lt->color[2], lt->intensity, lt->radius, lt->cone_cos, lt->cast_shadows, lt->source_radius);
	}
	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
	{
		if (!s_env.ssce[i].active) continue;
		fprintf(f, "SSCE|%.3f|%.3f|%.3f|%s|%s\n",
			s_env.ssce[i].pos[0], s_env.ssce[i].pos[1], s_env.ssce[i].pos[2],
			s_env.ssce[i].tag_path, s_env.ssce[i].source_map);
	}
	fprintf(f, "ENV_EXTRA|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.2f\n",
		s_env.shadow_color[0], s_env.shadow_color[1], s_env.shadow_color[2],
		s_env.distant0_dir[0], s_env.distant0_dir[1], s_env.distant0_dir[2],
		s_env.rebake.sun_color[0], s_env.rebake.sun_color[1], s_env.rebake.sun_color[2],
		s_env.rebake.sun_intensity);
	fprintf(f, "ENV_SKYRAD|%d|%d|%d\n",
		s_env.auto_relightmap_on_sky, s_env.rebake.use_sky_radiosity, s_env.rebake.force_cpu);
	openforge_dn_write_ofproj(f, &s_env.day_night);
}

int openforge_env_parse_ofproj_line(char const *line)
{
	char tok[28][260];
	int tc;

	ev_ensure_init();
	if (!line)
		return 0;

	if (strncmp(line, "ENV|", 4) == 0)
	{
		tc = ev_split_pipes(line, tok, 22);
		if (tc >= 20)
		{
			s_env.sky_override = atoi(strncmp(tok[1], "sky=", 4) == 0 ? tok[1] + 4 : tok[1]);
			snprintf(s_env.sky_tag_path, sizeof(s_env.sky_tag_path), "%s", tok[2]);
			snprintf(s_env.sky_source_map, sizeof(s_env.sky_source_map), "%s", tok[3]);
			s_env.outdoor_override = atoi(strncmp(tok[4], "out=", 4) == 0 ? tok[4] + 4 : tok[4]);
			s_env.outdoor_color[0] = (float)atof(tok[5]);
			s_env.outdoor_color[1] = (float)atof(tok[6]);
			s_env.outdoor_color[2] = (float)atof(tok[7]);
			s_env.outdoor_density = (float)atof(tok[8]);
			s_env.outdoor_start = (float)atof(tok[9]);
			s_env.outdoor_opaque = (float)atof(tok[10]);
			s_env.indoor_override = atoi(strncmp(tok[11], "in=", 3) == 0 ? tok[11] + 3 : tok[11]);
			s_env.indoor_color[0] = (float)atof(tok[12]);
			s_env.indoor_color[1] = (float)atof(tok[13]);
			s_env.indoor_color[2] = (float)atof(tok[14]);
			s_env.indoor_density = (float)atof(tok[15]);
			s_env.indoor_start = (float)atof(tok[16]);
			s_env.indoor_opaque = (float)atof(tok[17]);
			s_env.planar_override = atoi(strncmp(tok[18], "plan=", 5) == 0 ? tok[18] + 5 : tok[18]);
			s_env.planar_height_delta = (float)atof(tok[19]);
		}
		return 1;
	}
	if (strncmp(line, "ENV_SUN|", 8) == 0)
	{
		tc = ev_split_pipes(line, tok, 16);
		if (tc >= 12)
		{
			s_env.sun_override = atoi(tok[1]);
			s_env.sun_azimuth_deg = (float)atof(tok[2]);
			s_env.sun_elevation_deg = (float)atof(tok[3]);
			s_env.sun_intensity = (float)atof(tok[4]);
			s_env.sun_shadow_strength = (float)atof(tok[5]);
			s_env.sun_sync_lightmap = atoi(tok[6]);
			s_env.sun_sync_dynamic_shadows = atoi(tok[7]);
			s_env.sun_show_gizmo = atoi(tok[8]);
			s_env.sun_tint[0] = (float)atof(tok[9]);
			s_env.sun_tint[1] = (float)atof(tok[10]);
			s_env.sun_tint[2] = (float)atof(tok[11]);
		}
		return 1;
	}
	if (strncmp(line, "ENV_CLOUD|", 10) == 0)
	{
		tc = ev_split_pipes(line, tok, 12);
		if (tc >= 8)
		{
			s_env.cloud_override = atoi(tok[1]);
			s_env.cloud_density = (float)atof(tok[2]);
			s_env.cloud_drift_speed = (float)atof(tok[3]);
			s_env.cloud_drift_angle_deg = (float)atof(tok[4]);
			s_env.cloud_tint[0] = (float)atof(tok[5]);
			s_env.cloud_tint[1] = (float)atof(tok[6]);
			s_env.cloud_tint[2] = (float)atof(tok[7]);
		}
		return 1;
	}
	if (strncmp(line, "ENV_LIGHT|", 10) == 0)
	{
		tc = ev_split_pipes(line, tok, 28);
		if (tc >= 19)
		{
			s_env.bsp_light_override = atoi(strncmp(tok[1], "bsp=", 4) == 0 ? tok[1] + 4 : tok[1]);
			s_env.ambient_color[0] = (float)atof(tok[2]);
			s_env.ambient_color[1] = (float)atof(tok[3]);
			s_env.ambient_color[2] = (float)atof(tok[4]);
			s_env.distant0_color[0] = (float)atof(tok[5]);
			s_env.distant0_color[1] = (float)atof(tok[6]);
			s_env.distant0_color[2] = (float)atof(tok[7]);
			s_env.grade.enabled = atoi(strncmp(tok[8], "grade=", 6) == 0 ? tok[8] + 6 : tok[8]);
			s_env.grade.tint[0] = (float)atof(tok[9]);
			s_env.grade.tint[1] = (float)atof(tok[10]);
			s_env.grade.tint[2] = (float)atof(tok[11]);
			s_env.grade.exposure = (float)atof(tok[12]);
			s_env.grade.gamma = (float)atof(tok[13]);
			s_env.grade.contrast = (float)atof(tok[14]);
			s_env.grade.shadow_lift = (float)atof(tok[15]);
			s_env.rebake.active = atoi(strncmp(tok[16], "rebake=", 7) == 0 ? tok[16] + 7 : tok[16]);
			s_env.rebake.blend = (float)atof(tok[17]);
			s_env.rebake.use_collision_rays = atoi(tok[18]);
			if (tc >= 24)
			{
				s_env.rebake.quality_preset = atoi(tok[19]);
				s_env.rebake.sky_ao_strength = (float)atof(tok[20]);
				s_env.rebake.keep_interior_lamps = (float)atof(tok[21]);
				s_env.rebake.uv_dilation_px = atoi(tok[22]);
				s_env.rebake.denoise_passes = atoi(tok[23]);
			}
		}
		return 1;
	}
	if (strncmp(line, "ENV_SOUND|", 10) == 0)
	{
		tc = ev_split_pipes(line, tok, 20);
		if (tc >= 17)
		{
			s_env.bg_sound_override = atoi(strncmp(tok[1], "bg=", 3) == 0 ? tok[1] + 3 : tok[1]);
			snprintf(s_env.bg_sound_path, sizeof(s_env.bg_sound_path), "%s", tok[2]);
			snprintf(s_env.bg_sound_map, sizeof(s_env.bg_sound_map), "%s", tok[3]);
			s_env.snde_override = atoi(strncmp(tok[4], "snde=", 5) == 0 ? tok[4] + 5 : tok[4]);
			s_env.snde_preset = atoi(tok[5]);
			if (s_env.snde_preset < 0 || s_env.snde_preset >= OPENFORGE_SNDE_PRESET_COUNT)
				s_env.snde_preset = 0;
			s_env.snde_room_intensity = (float)atof(tok[6]);
			s_env.snde_decay_time = (float)atof(tok[7]);
			s_env.snde_reflections = (float)atof(tok[8]);
			s_env.snde_reverb = (float)atof(tok[9]);
			s_env.weather_override = atoi(strncmp(tok[10], "rain=", 5) == 0 ? tok[10] + 5 : tok[10]);
			snprintf(s_env.weather_tag_path, sizeof(s_env.weather_tag_path), "%s", tok[11]);
			snprintf(s_env.weather_source_map, sizeof(s_env.weather_source_map), "%s", tok[12]);
			s_env.wind_override = atoi(strncmp(tok[13], "wind=", 5) == 0 ? tok[13] + 5 : tok[13]);
			s_env.wind_dir[0] = (float)atof(tok[14]);
			s_env.wind_dir[1] = (float)atof(tok[15]);
			s_env.wind_vel_max = (float)atof(tok[16]);
		}
		return 1;
	}
	if (strncmp(line, "ENV_WEATHER|", 12) == 0)
	{
		tc = ev_split_pipes(line, tok, 10);
		if (tc >= 7)
		{
			s_env.weather_density = (float)atof(tok[1]);
			s_env.weather_flake_scale = (float)atof(tok[2]);
			snprintf(s_env.wind_tag_path, sizeof(s_env.wind_tag_path), "%s", tok[3]);
			snprintf(s_env.wind_source_map, sizeof(s_env.wind_source_map), "%s", tok[4]);
			s_env.wind_azimuth_deg = (float)atof(tok[5]);
			s_env.wind_speed = (float)atof(tok[6]);
		}
		return 1;
	}
	if (strncmp(line, "ENV_MAT|", 8) == 0)
	{
		tc = ev_split_pipes(line, tok, 8);
		if (tc >= 2 && strncmp(tok[1], "en=", 3) == 0)
			s_env.mat_swaps_enabled = atoi(tok[1] + 3);
		else if (tc >= 5 && strcmp(tok[1], "slot") == 0)
			ev_set_mat_swap_slot(tok[2], tok[3], tok[4]);
		return 1;
	}
	if (strncmp(line, "ENV_FROST|", 10) == 0)
	{
		tc = ev_split_pipes(line, tok, 10);
		if (tc >= 7)
		{
			s_env.frost_override = atoi(tok[1]);
			s_env.frost_strength = (float)atof(tok[2]);
			s_env.frost_tint[0] = (float)atof(tok[3]);
			s_env.frost_tint[1] = (float)atof(tok[4]);
			s_env.frost_tint[2] = (float)atof(tok[5]);
			s_env.frost_upward_bias = (float)atof(tok[6]);
		}
		return 1;
	}
	if (strncmp(line, "BAKE_LIGHT|", 11) == 0)
	{
		int i;
		for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
		{
			if (!s_env.lights[i].active)
			{
				struct openforge_bake_light *lt = &s_env.lights[i];
				lt->source_radius = 0.35f;
				lt->cast_shadows = 1;
				if (sscanf(line + 11, "%d|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%d|%f",
					&lt->type, &lt->pos[0], &lt->pos[1], &lt->pos[2], &lt->dir[0], &lt->dir[1], &lt->dir[2],
					&lt->color[0], &lt->color[1], &lt->color[2], &lt->intensity, &lt->radius, &lt->cone_cos, &lt->cast_shadows, &lt->source_radius) >= 13)
				{
					lt->active = 1;
				}
				return 1;
			}
		}
		return 1;
	}
	if (strncmp(line, "SSCE|", 5) == 0)
	{
		int i;
		for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
		{
			if (!s_env.ssce[i].active)
			{
				struct openforge_sound_scenery_entry *se = &s_env.ssce[i];
				tc = ev_split_pipes(line, tok, 8);
				if (tc >= 6)
				{
					se->pos[0] = (float)atof(tok[1]);
					se->pos[1] = (float)atof(tok[2]);
					se->pos[2] = (float)atof(tok[3]);
					snprintf(se->tag_path, sizeof(se->tag_path), "%s", tok[4]);
					snprintf(se->source_map, sizeof(se->source_map), "%s", tok[5]);
					se->active = 1;
				}
				return 1;
			}
		}
		return 1;
	}
	if (strncmp(line, "ENV_EXTRA|", 10) == 0)
	{
		float sc0, sc1, sc2, dd0, dd1, dd2, rc0, rc1, rc2, rint;
		if (sscanf(line + 10, "%f|%f|%f|%f|%f|%f|%f|%f|%f|%f",
			&sc0, &sc1, &sc2, &dd0, &dd1, &dd2, &rc0, &rc1, &rc2, &rint) >= 10)
		{
			s_env.shadow_color[0] = sc0; s_env.shadow_color[1] = sc1; s_env.shadow_color[2] = sc2;
			s_env.distant0_dir[0] = dd0; s_env.distant0_dir[1] = dd1; s_env.distant0_dir[2] = dd2;
			s_env.rebake.sun_color[0] = rc0; s_env.rebake.sun_color[1] = rc1; s_env.rebake.sun_color[2] = rc2;
			s_env.rebake.sun_intensity = rint;
		}
		return 1;
	}
	if (strncmp(line, "ENV_SKYRAD|", 11) == 0)
	{
		int auto_r = 1, sky_r = 0, force_c = 0;
		if (sscanf(line + 11, "%d|%d|%d", &auto_r, &sky_r, &force_c) >= 2)
		{
			s_env.auto_relightmap_on_sky = auto_r ? 1 : 0;
			s_env.rebake.use_sky_radiosity = sky_r ? 1 : 0;
			s_env.rebake.force_cpu = force_c ? 1 : 0;
		}
		return 1;
	}
	if (openforge_dn_parse_ofproj_line(line, &s_env.day_night))
		return 1;
	return 0;
}

/* ---------- Vanilla CE v609 Environment Baking */

static int ev_has_any_bake_work(void)
{
	int i;
	if (s_env.sky_override || s_env.cloud_override || s_env.sun_override ||
		s_env.outdoor_override || s_env.indoor_override || s_env.planar_override ||
		s_env.bsp_light_override || s_env.bg_sound_override || s_env.snde_override ||
		s_env.weather_override || s_env.wind_override ||
		s_env.mat_swaps_enabled || s_env.frost_override || s_env.day_night.enabled)
		return 1;
	if (openforge_lightmap_has_edits(&s_env.grade, &s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS))
		return 1;
	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
		if (s_env.ssce[i].active) return 1;
	return 0;
}

int openforge_env_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	char const *base_map_path)
{
	uint32_t tag_data_offset, scnr_off, scnr_foff;
	int32_t bsp_cnt, bspi;
	uint32_t bsp_ref_addr, bsp_arr_foff;
	float sun_dir[3];
	(void)base_map_path;

	ev_ensure_init();
	if (!out || !out->data || !io_tag_data_offset || !io_scnr_off)
		return 0;
	tag_data_offset = *io_tag_data_offset;
	scnr_off = *io_scnr_off;
	if (tag_data_offset + scnr_off + sizeof(struct scenario) > out->size)
		return 0;
	if (!ev_has_any_bake_work())
		return 1;

	openforge_cb_ensure_tag_names_relocated(out, tag_data_offset);
	scnr_foff = tag_data_offset + scnr_off;
	ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, sun_dir);

	/* 1. Cross-map Sky swap */
	if (s_env.sky_override && s_env.sky_tag_path[0])
	{
		int32_t sky_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'sky ', s_env.sky_tag_path);
		if (sky_idx < 0)
		{
			sky_idx = openforge_cb_import_donor_tag_ex(
				out, io_tag_data_offset, scnr_off, 'sky ', s_env.sky_tag_path,
				s_env.sky_source_map[0] ? s_env.sky_source_map : NULL, 0);
			tag_data_offset = *io_tag_data_offset;
			scnr_foff = tag_data_offset + scnr_off;
		}
		if (sky_idx >= 0)
		{
			uint32_t io = tag_data_offset + 0x28u + (uint32_t)sky_idx * 32u;
			uint32_t s_handle = ev_r32(out->data + io + 0x0Cu);
			uint32_t s_naddr = ev_r32(out->data + io + 0x10u);
			int32_t sref_cnt = ev_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 0u);
			uint32_t sref_addr = ev_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
			if (sref_cnt == 0)
			{
				uint32_t r0 = openforge_cb_append_element(
					out, tag_data_offset, scnr_foff,
					(uint32_t)offsetof(struct scenario, sky_references), 16u);
				if (r0)
				{
					ev_w32(out->data + r0 + 0x00u, 'sky ');
					ev_w32(out->data + r0 + 0x04u, s_naddr);
					ev_w32(out->data + r0 + 0x08u, 0u);
					ev_w32(out->data + r0 + 0x0Cu, s_handle);
				}
			}
			else if (sref_cnt > 0 && sref_addr >= OF_CE_TAG_BASE)
			{
				uint32_t r0 = tag_data_offset + (sref_addr - OF_CE_TAG_BASE);
				ev_w32(out->data + r0 + 0x00u, 'sky ');
				ev_w32(out->data + r0 + 0x04u, s_naddr);
				ev_w32(out->data + r0 + 0x0Cu, s_handle);
			}
		}
	}

	/* Fog, Sun Lights & Cloud 'schi'/'scex' writes into scenario sky tags */
	if (s_env.outdoor_override || s_env.indoor_override || s_env.sun_override || s_env.cloud_override)
	{
		int32_t sref_cnt = ev_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 0u);
		uint32_t sref_addr = ev_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
		int32_t si;
		uint32_t tag_cnt = ev_r32(out->data + tag_data_offset + 0x0Cu);
		for (si = 0; si < sref_cnt && sref_addr >= OF_CE_TAG_BASE; si++)
		{
			uint32_t ro = tag_data_offset + (sref_addr - OF_CE_TAG_BASE) + (uint32_t)si * 16u;
			uint32_t sh = ev_r32(out->data + ro + 0x0Cu);
			int32_t tidx;
			uint32_t sio, saddr, sfoff;
			if (ro + 16u > out->size || sh == 0xFFFFFFFFu) continue;
			tidx = (int32_t)(sh & 0xFFFFu);
			if (tidx < 0 || (uint32_t)tidx >= tag_cnt) continue;
			sio = tag_data_offset + 0x28u + (uint32_t)tidx * 32u;
			saddr = ev_r32(out->data + sio + 0x14u);
			if (saddr < OF_CE_TAG_BASE) continue;
			sfoff = tag_data_offset + (saddr - OF_CE_TAG_BASE);
			if (sfoff + 0xD0u > out->size) continue;

			if (s_env.outdoor_override)
			{
				uint32_t off = sfoff + (uint32_t)offsetof(struct sky, outdoor_fog);
				ev_wf32(out->data + off + 0x00u, s_env.outdoor_color[0]);
				ev_wf32(out->data + off + 0x04u, s_env.outdoor_color[1]);
				ev_wf32(out->data + off + 0x08u, s_env.outdoor_color[2]);
				ev_wf32(out->data + off + 0x14u, s_env.outdoor_density);
				ev_wf32(out->data + off + 0x18u, s_env.outdoor_start);
				ev_wf32(out->data + off + 0x1Cu, s_env.outdoor_opaque);
			}
			if (s_env.indoor_override)
			{
				uint32_t off = sfoff + (uint32_t)offsetof(struct sky, indoor_fog);
				ev_wf32(out->data + off + 0x00u, s_env.indoor_color[0]);
				ev_wf32(out->data + off + 0x04u, s_env.indoor_color[1]);
				ev_wf32(out->data + off + 0x08u, s_env.indoor_color[2]);
				ev_wf32(out->data + off + 0x14u, s_env.indoor_density);
				ev_wf32(out->data + off + 0x18u, s_env.indoor_start);
				ev_wf32(out->data + off + 0x1Cu, s_env.indoor_opaque);
			}
			if (s_env.sun_override)
			{
				int32_t lc = ev_rs32(out->data + sfoff + 0xC4u);
				uint32_t lva = ev_r32(out->data + sfoff + 0xC8u);
				if (lc > 0 && lva >= OF_CE_TAG_BASE)
				{
					uint32_t l0 = tag_data_offset + (lva - OF_CE_TAG_BASE);
					if (l0 + 0x74u <= out->size)
					{
						out->data[l0 + 0x10u] = 0; /* clear marker_name so render_sky uses direction */
						ev_wf32(out->data + l0 + 0x68u, s_env.sun_azimuth_deg * EV_DEG_TO_RAD);
						ev_wf32(out->data + l0 + 0x6Cu, s_env.sun_elevation_deg * EV_DEG_TO_RAD);
					}
				}
			}
			if (s_env.cloud_override)
			{
				uint32_t m_id = ev_r32(out->data + sfoff + 0x0Cu);
				if (m_id != 0xFFFFFFFFu && (m_id & 0xFFFFu) < tag_cnt)
				{
					uint32_t m_va = ev_r32(out->data + tag_data_offset + 0x28u + (m_id & 0xFFFFu) * 32u + 0x14u);
					if (m_va >= OF_CE_TAG_BASE)
					{
						uint32_t m_foff = tag_data_offset + (m_va - OF_CE_TAG_BASE);
						int32_t shc = ev_rs32(out->data + m_foff + (uint32_t)offsetof(struct model, shaders) + 0u);
						uint32_t shva = ev_r32(out->data + m_foff + (uint32_t)offsetof(struct model, shaders) + 4u);
						int32_t sj;
						if (shc > 0 && shva >= OF_CE_TAG_BASE)
						{
							uint32_t sharr = tag_data_offset + (shva - OF_CE_TAG_BASE);
							for (sj = 0; sj < shc && sharr + (uint32_t)(sj + 1) * 32u <= out->size; sj++)
							{
								uint32_t sgrp = ev_r32(out->data + sharr + (uint32_t)sj * 32u + 0u);
								uint32_t sid = ev_r32(out->data + sharr + (uint32_t)sj * 32u + 12u);
								uint32_t st_idx = sid & 0xFFFFu;
								uint32_t st_va, st_foff;
								int32_t mc, mi;
								uint32_t mva, marr;
								if ((sgrp != 'schi' && sgrp != 'scex') || sid == 0xFFFFFFFFu || st_idx >= tag_cnt)
									continue;
								st_va = ev_r32(out->data + tag_data_offset + 0x28u + st_idx * 32u + 0x14u);
								if (st_va < OF_CE_TAG_BASE) continue;
								st_foff = tag_data_offset + (st_va - OF_CE_TAG_BASE);
								if (st_foff + 0x6Cu > out->size) continue;
								mc = ev_rs32(out->data + st_foff + 0x54u);
								mva = ev_r32(out->data + st_foff + 0x58u);
								if (mc <= 0 || mva < OF_CE_TAG_BASE) continue;
								marr = tag_data_offset + (mva - OF_CE_TAG_BASE);
								for (mi = 0; mi < mc && marr + (uint32_t)(mi + 1) * 0xDCu <= out->size; mi++)
								{
									uint32_t mf = marr + (uint32_t)mi * 0xDCu;
									float spd = ev_clampf(s_env.cloud_drift_speed, 0.05f, 5.0f);
									float ang = s_env.cloud_drift_angle_deg * EV_DEG_TO_RAD;
									float cu = cosf(ang), su = sinf(ang);
									float bp_u = ev_rf32(out->data + mf + 0xA8u);
									float bp_v = ev_rf32(out->data + mf + 0xB8u);
									if (fabsf(bp_u) < 0.01f) bp_u = 40.0f;
									if (fabsf(bp_v) < 0.01f) bp_v = 40.0f;
									ev_wf32(out->data + mf + 0xA8u, (fabsf(cu) > 0.1f) ? (bp_u / (spd * cu)) : 9999.0f);
									ev_wf32(out->data + mf + 0xB8u, (fabsf(su) > 0.1f) ? (bp_v / (spd * su)) : 9999.0f);
									ev_wf32(out->data + mf + 0x54u, ev_rf32(out->data + mf + 0x54u) * s_env.cloud_density);
									ev_wf32(out->data + mf + 0x58u, ev_rf32(out->data + mf + 0x58u) * s_env.cloud_density);
								}
							}
						}
					}
				}
			}
		}
	}

	/* 2. Cross-map Sound Scenery ('ssce') placements */
	{
		int si;
		for (si = 0; si < OPENFORGE_ENV_MAX_SSCE; si++)
		{
			struct openforge_sound_scenery_entry const *se = &s_env.ssce[si];
			int32_t ss_idx;
			int16_t pal_idx;
			uint32_t eo;
			if (!se->active || !se->tag_path[0])
				continue;
			ss_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'ssce', se->tag_path);
			if (ss_idx < 0)
			{
				ss_idx = openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off, 'ssce', se->tag_path,
					se->source_map[0] ? se->source_map : NULL, 0);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
			if (ss_idx < 0)
				continue;
			pal_idx = openforge_cb_ensure_palette(
				out, tag_data_offset, scnr_foff, (uint32_t)offsetof(struct scenario, sound_scenery_palette), ss_idx);
			if (pal_idx < 0)
				continue;
			eo = openforge_cb_append_element(
				out, tag_data_offset, scnr_foff, (uint32_t)offsetof(struct scenario, sound_scenery), 40u);
			if (eo > 0 && eo + 40u <= out->size)
			{
				memset(out->data + eo, 0, 40u);
				ev_w16(out->data + eo + 0x00u, (uint16_t)pal_idx);
				ev_w16(out->data + eo + 0x02u, 0xFFFFu);
				ev_wf32(out->data + eo + 0x08u, se->pos[0]);
				ev_wf32(out->data + eo + 0x0Cu, se->pos[1]);
				ev_wf32(out->data + eo + 0x10u, se->pos[2]);
			}
		}
	}

	/* 3. Cross-map Ambience ('lsnd'), Weather ('rain'), Wind ('wind'), Material ('senv') pre-imports */
	{
		int32_t bg_lsnd_idx = -1, rain_idx = -1, wind_idx = -1, snde_idx = -1, tag_cnt;
		int32_t mat_swap_idxs[OPENFORGE_ENV_MAX_MAT_SWAPS];
		int mi_s;

		for (mi_s = 0; mi_s < OPENFORGE_ENV_MAX_MAT_SWAPS; mi_s++)
			mat_swap_idxs[mi_s] = -1;

		if (s_env.bg_sound_override && s_env.bg_sound_path[0])
		{
			bg_lsnd_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'lsnd', s_env.bg_sound_path);
			if (bg_lsnd_idx < 0)
			{
				bg_lsnd_idx = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, 'lsnd',
					s_env.bg_sound_path, s_env.bg_sound_map[0] ? s_env.bg_sound_map : NULL, 0);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
		}
		if (s_env.weather_override && s_env.weather_tag_path[0])
		{
			rain_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'rain', s_env.weather_tag_path);
			if (rain_idx < 0)
			{
				rain_idx = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, 'rain',
					s_env.weather_tag_path, s_env.weather_source_map[0] ? s_env.weather_source_map : NULL, 0);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
			if (rain_idx >= 0)
			{
				uint32_t rva = ev_r32(out->data + tag_data_offset + 0x28u + (uint32_t)rain_idx * 32u + 0x14u);
				if (rva >= OF_CE_TAG_BASE)
				{
					uint32_t rfoff = tag_data_offset + (rva - OF_CE_TAG_BASE);
					if (rfoff + 0x2Cu <= out->size)
					{
						int32_t pc = ev_rs32(out->data + rfoff + 0x24u);
						uint32_t pva = ev_r32(out->data + rfoff + 0x28u);
						int32_t ti;
						if (pc > 0 && pva >= OF_CE_TAG_BASE)
						{
							uint32_t parr = tag_data_offset + (pva - OF_CE_TAG_BASE);
							for (ti = 0; ti < pc && parr + (uint32_t)(ti + 1) * 0x25Cu <= out->size; ti++)
							{
								uint32_t pf = parr + (uint32_t)ti * 0x25Cu;
								ev_wf32(out->data + pf + 0xA4u, ev_rf32(out->data + pf + 0xA4u) * s_env.weather_density);
								ev_wf32(out->data + pf + 0xA8u, ev_rf32(out->data + pf + 0xA8u) * s_env.weather_density);
								ev_wf32(out->data + pf + 0xFCu, ev_rf32(out->data + pf + 0xFCu) * s_env.weather_flake_scale);
								ev_wf32(out->data + pf + 0x100u, ev_rf32(out->data + pf + 0x100u) * s_env.weather_flake_scale);
							}
						}
					}
				}
			}
		}
		if (s_env.wind_override && s_env.wind_tag_path[0])
		{
			wind_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'wind', s_env.wind_tag_path);
			if (wind_idx < 0)
			{
				wind_idx = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, 'wind',
					s_env.wind_tag_path, s_env.wind_source_map[0] ? s_env.wind_source_map : NULL, 0);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
		}
		if (s_env.mat_swaps_enabled)
		{
			for (mi_s = 0; mi_s < OPENFORGE_ENV_MAX_MAT_SWAPS; mi_s++)
			{
				if (!s_env.mat_swaps[mi_s].active || !s_env.mat_swaps[mi_s].new_shader[0])
					continue;
				mat_swap_idxs[mi_s] = openforge_cb_out_find_tag(out, tag_data_offset, 'senv', s_env.mat_swaps[mi_s].new_shader);
				if (mat_swap_idxs[mi_s] < 0)
				{
					mat_swap_idxs[mi_s] = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, 'senv',
						s_env.mat_swaps[mi_s].new_shader,
						s_env.mat_swaps[mi_s].source_map[0] ? s_env.mat_swaps[mi_s].source_map : NULL, 0);
					tag_data_offset = *io_tag_data_offset;
					scnr_foff = tag_data_offset + scnr_off;
				}
			}
		}

		openforge_cb_ensure_tag_names_relocated(out, tag_data_offset);
		scnr_foff = tag_data_offset + scnr_off;
		tag_cnt = ev_rs32(out->data + tag_data_offset + 0x0Cu);
		bsp_cnt = ev_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
		bsp_ref_addr = ev_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
		if (bsp_cnt > 0 && bsp_ref_addr >= OF_CE_TAG_BASE)
		{
			bsp_arr_foff = tag_data_offset + (bsp_ref_addr - OF_CE_TAG_BASE);
			for (bspi = 0; bspi < bsp_cnt; bspi++)
			{
				uint32_t beo = bsp_arr_foff + (uint32_t)bspi * 32u;
				uint32_t bsp_foff, bsp_size, bsp_base_va, root_va, root_foff;
				if (beo + 32u > out->size) break;
				bsp_foff = ev_r32(out->data + beo + 0x00u);
				bsp_size = ev_r32(out->data + beo + 0x04u);
				bsp_base_va = ev_r32(out->data + beo + 0x08u);
				if (bsp_foff < 0x800u || bsp_size < 0x200u || bsp_foff + bsp_size > out->size) continue;
				root_va = ev_r32(out->data + bsp_foff + 0x00u);
				if (root_va < bsp_base_va || root_va - bsp_base_va + sizeof(struct structure_bsp) > bsp_size) continue;
				root_foff = bsp_foff + (root_va - bsp_base_va);

				if (s_env.bsp_light_override)
				{
					uint32_t dl = root_foff + (uint32_t)offsetof(struct structure_bsp, default_lighting);
					uint32_t sc_off = (uint32_t)offsetof(struct render_lighting, shadow_color);
					int16_t dcnt = (int16_t)ev_r16(out->data + dl + (uint32_t)offsetof(struct render_lighting, distant_light_count));
					ev_wf32(out->data + dl + 0x00u, s_env.ambient_color[0]);
					ev_wf32(out->data + dl + 0x04u, s_env.ambient_color[1]);
					ev_wf32(out->data + dl + 0x08u, s_env.ambient_color[2]);
					if (dcnt > 0)
					{
						float ddir[3];
						if (s_env.sun_override)
						{
							ev_sun_dir_from_angles(s_env.sun_azimuth_deg, s_env.sun_elevation_deg, sun_dir);
							ddir[0] = -sun_dir[0]; ddir[1] = -sun_dir[1]; ddir[2] = -sun_dir[2];
						}
						else
						{
							ddir[0] = s_env.distant0_dir[0]; ddir[1] = s_env.distant0_dir[1]; ddir[2] = s_env.distant0_dir[2];
						}
						ev_wf32(out->data + dl + 0x10u, s_env.distant0_color[0] * s_env.sun_intensity);
						ev_wf32(out->data + dl + 0x14u, s_env.distant0_color[1] * s_env.sun_intensity);
						ev_wf32(out->data + dl + 0x18u, s_env.distant0_color[2] * s_env.sun_intensity);
						ev_wf32(out->data + dl + 0x1Cu, ddir[0]);
						ev_wf32(out->data + dl + 0x20u, ddir[1]);
						ev_wf32(out->data + dl + 0x24u, ddir[2]);
					}
					ev_wf32(out->data + dl + sc_off + 0u, s_env.shadow_color[0]);
					ev_wf32(out->data + dl + sc_off + 4u, s_env.shadow_color[1]);
					ev_wf32(out->data + dl + sc_off + 8u, s_env.shadow_color[2]);
				}

				if (s_env.planar_override)
				{
					int32_t fp_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, fog_planes) + 0u);
					uint32_t fp_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, fog_planes) + 4u);
					if (fp_cnt > 0 && fp_va >= bsp_base_va)
					{
						uint32_t fp0 = bsp_foff + (fp_va - bsp_base_va);
						if (fp0 + 0x20u <= bsp_foff + bsp_size)
							ev_wf32(out->data + fp0 + 0x10u, ev_rf32(out->data + fp0 + 0x10u) + s_env.planar_height_delta * 0.01f);
					}
				}

				if (s_env.snde_override)
				{
					int32_t se_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, sound_environment_palette) + 0u);
					uint32_t se_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, sound_environment_palette) + 4u);
					if (se_cnt > 0 && se_va >= bsp_base_va)
					{
						int32_t ei;
						for (ei = 0; ei < se_cnt; ei++)
						{
							uint32_t pe = bsp_foff + (se_va - bsp_base_va) + (uint32_t)ei * 0x50u;
							uint32_t sh;
							if (pe + 0x50u > bsp_foff + bsp_size) break;
							sh = ev_r32(out->data + pe + 0x2Cu);
							snde_idx = (sh != 0xFFFFFFFFu) ? (int32_t)(sh & 0xFFFFu) : -1;
							if (snde_idx >= 0 && snde_idx < tag_cnt)
							{
								uint32_t tio = tag_data_offset + 0x28u + (uint32_t)snde_idx * 32u;
								uint32_t sd_addr = ev_r32(out->data + tio + 0x14u);
								if (sd_addr >= OF_CE_TAG_BASE)
								{
									uint32_t sd_foff = tag_data_offset + (sd_addr - OF_CE_TAG_BASE);
									if (sd_foff + sizeof(struct sound_environment_definition) <= out->size)
									{
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, room_intensity), s_env.snde_room_intensity);
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, decay_time), s_env.snde_decay_time);
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, reflections_intensity), s_env.snde_reflections);
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, reverb_intensity), s_env.snde_reverb);
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, diffusion), s_env.snde_diffusion);
										ev_wf32(out->data + sd_foff + (uint32_t)offsetof(struct sound_environment_definition, density), s_env.snde_density);
									}
								}
							}
						}
					}
				}

				if (bg_lsnd_idx >= 0)
				{
					int32_t bg_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, background_sound_palette) + 0u);
					uint32_t bg_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, background_sound_palette) + 4u);
					if (bg_cnt > 0 && bg_va >= bsp_base_va)
					{
						uint32_t p0 = bsp_foff + (bg_va - bsp_base_va);
						uint32_t bio = tag_data_offset + 0x28u + (uint32_t)bg_lsnd_idx * 32u;
						if (p0 + 0x74u <= bsp_foff + bsp_size)
						{
							ev_w32(out->data + p0 + 0x20u, 'lsnd');
							ev_w32(out->data + p0 + 0x24u, ev_r32(out->data + bio + 0x10u));
							ev_w32(out->data + p0 + 0x2Cu, ev_r32(out->data + bio + 0x0Cu));
						}
					}
				}

				/* Weather & Wind palette + cluster assignment */
				if (rain_idx >= 0 || s_env.wind_override)
				{
					int32_t wp_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 0u);
					uint32_t wp_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 4u);
					if (wp_cnt <= 0 || wp_va < bsp_base_va)
					{
						uint32_t new_wp_va = 0u;
						uint32_t wp_foff = openforge_cb_alloc_bsp_block_space(
							out, io_tag_data_offset, scnr_off, bspi, 0xF0u, &new_wp_va);
						if (wp_foff > 0u && new_wp_va != 0u)
						{
							tag_data_offset = *io_tag_data_offset;
							scnr_foff = tag_data_offset + scnr_off;
							bsp_ref_addr = ev_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
							bsp_arr_foff = tag_data_offset + (bsp_ref_addr - OF_CE_TAG_BASE);
							beo = bsp_arr_foff + (uint32_t)bspi * 32u;
							bsp_foff = ev_r32(out->data + beo + 0x00u);
							bsp_size = ev_r32(out->data + beo + 0x04u);
							bsp_base_va = ev_r32(out->data + beo + 0x08u);
							root_va = ev_r32(out->data + bsp_foff + 0x00u);
							root_foff = bsp_foff + (root_va - bsp_base_va);

							memset(out->data + wp_foff, 0, 0xF0u);
							snprintf((char *)(out->data + wp_foff), 32, "winter_blizzard");
							ev_w32(out->data + wp_foff + 0x20u, 0xFFFFFFFFu);
							ev_w32(out->data + wp_foff + 0x2Cu, 0xFFFFFFFFu);
							ev_w32(out->data + wp_foff + 0x80u, 0xFFFFFFFFu);
							ev_w32(out->data + wp_foff + 0x8Cu, 0xFFFFFFFFu);

							ev_w32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 0u, 1u);
							ev_w32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 4u, new_wp_va);
							ev_w32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 8u, 0u);
							wp_cnt = 1;
							wp_va = new_wp_va;
						}
					}
					if (wp_cnt > 0 && wp_va >= bsp_base_va)
					{
						uint32_t p0 = bsp_foff + (wp_va - bsp_base_va);
						if (p0 + 0xF0u <= bsp_foff + bsp_size)
						{
							if (rain_idx >= 0)
							{
								uint32_t rio = tag_data_offset + 0x28u + (uint32_t)rain_idx * 32u;
								ev_w32(out->data + p0 + 0x20u, 'rain');
								ev_w32(out->data + p0 + 0x24u, ev_r32(out->data + rio + 0x10u));
								ev_w32(out->data + p0 + 0x2Cu, ev_r32(out->data + rio + 0x0Cu));
							}
							if (s_env.wind_override)
							{
								float az = s_env.wind_azimuth_deg * EV_DEG_TO_RAD;
								if (wind_idx >= 0)
								{
									uint32_t wio = tag_data_offset + 0x28u + (uint32_t)wind_idx * 32u;
									ev_w32(out->data + p0 + 0x80u, 'wind');
									ev_w32(out->data + p0 + 0x84u, ev_r32(out->data + wio + 0x10u));
									ev_w32(out->data + p0 + 0x8Cu, ev_r32(out->data + wio + 0x0Cu));
								}
								ev_wf32(out->data + p0 + 0x90u, cosf(az));
								ev_wf32(out->data + p0 + 0x94u, sinf(az));
								ev_wf32(out->data + p0 + 0x98u, -0.15f);
								ev_wf32(out->data + p0 + 0x9Cu, s_env.wind_speed);
							}
						}
						/* Bind outdoor clusters -> weather palette 0 */
						{
							int32_t cl_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, clusters) + 0u);
							uint32_t cl_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, clusters) + 4u);
							if (cl_cnt > 0 && cl_va >= bsp_base_va)
							{
								uint32_t cl_arr = bsp_foff + (cl_va - bsp_base_va);
								int32_t cli, any_sky = 0;
								for (cli = 0; cli < cl_cnt && cl_arr + (uint32_t)(cli + 1) * sizeof(struct structure_cluster) <= bsp_foff + bsp_size; cli++)
								{
									int16_t sky_i = (int16_t)ev_r16(out->data + cl_arr + (uint32_t)cli * sizeof(struct structure_cluster) + 0u);
									if (sky_i >= 0) { any_sky = 1; break; }
								}
								for (cli = 0; cli < cl_cnt && cl_arr + (uint32_t)(cli + 1) * sizeof(struct structure_cluster) <= bsp_foff + bsp_size; cli++)
								{
									uint32_t cf = cl_arr + (uint32_t)cli * sizeof(struct structure_cluster);
									int16_t sky_i = (int16_t)ev_r16(out->data + cf + 0u);
									if (!any_sky || sky_i >= 0)
										ev_w16(out->data + cf + 8u, 0u);
								}
							}
						}
					}
				}

				/* BSP surface 'senv' material shader swaps + Frost tint */
				if (s_env.mat_swaps_enabled || s_env.frost_override)
				{
					int32_t lms_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 0u);
					uint32_t lms_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, lightmaps) + 4u);
					int32_t li;
					int32_t frosted_tags[256];
					int frosted_cnt = 0;
					if (lms_cnt > 0 && lms_va >= bsp_base_va)
					{
						uint32_t lms_arr = bsp_foff + (lms_va - bsp_base_va);
						for (li = 0; li < lms_cnt && lms_arr + (uint32_t)(li + 1) * 0x20u <= bsp_foff + bsp_size; li++)
						{
							uint32_t lf = lms_arr + (uint32_t)li * 0x20u;
							int32_t mc = ev_rs32(out->data + lf + 0x14u);
							uint32_t mva = ev_r32(out->data + lf + 0x18u);
							int32_t mi;
							if (mc <= 0 || mva < bsp_base_va) continue;
							for (mi = 0; mi < mc; mi++)
							{
								uint32_t mf = bsp_foff + (mva - bsp_base_va) + (uint32_t)mi * (uint32_t)sizeof(struct structure_material);
								uint32_t sh_id;
								int32_t sidx;
								uint32_t orig_nva;
								char const *orig_nm;
								if (mf + sizeof(struct structure_material) > bsp_foff + bsp_size) break;
								sh_id = ev_r32(out->data + mf + 0x0Cu);
								if (sh_id == 0xFFFFFFFFu) continue;
								sidx = (int32_t)(sh_id & 0xFFFFu);
								if (sidx < 0 || sidx >= tag_cnt) continue;
								orig_nva = ev_r32(out->data + tag_data_offset + 0x28u + (uint32_t)sidx * 32u + 0x10u);
								orig_nm = (orig_nva >= OF_CE_TAG_BASE) ? (char const *)(out->data + tag_data_offset + (orig_nva - OF_CE_TAG_BASE)) : NULL;

								if (s_env.mat_swaps_enabled && orig_nm)
								{
									for (mi_s = 0; mi_s < OPENFORGE_ENV_MAX_MAT_SWAPS; mi_s++)
									{
										if (s_env.mat_swaps[mi_s].active && mat_swap_idxs[mi_s] >= 0 &&
											_stricmp(s_env.mat_swaps[mi_s].orig_shader, orig_nm) == 0)
										{
											uint32_t nio = tag_data_offset + 0x28u + (uint32_t)mat_swap_idxs[mi_s] * 32u;
											ev_w32(out->data + mf + 0x00u, 'senv');
											ev_w32(out->data + mf + 0x04u, ev_r32(out->data + nio + 0x10u));
											ev_w32(out->data + mf + 0x0Cu, ev_r32(out->data + nio + 0x0Cu));
											break;
										}
									}
								}
								if (s_env.frost_override)
								{
									uint32_t cur_id = ev_r32(out->data + mf + 0x0Cu);
									int32_t cs = (cur_id != 0xFFFFFFFFu) ? (int32_t)(cur_id & 0xFFFFu) : -1;
									if (cs >= 0 && cs < tag_cnt)
									{
										uint32_t cio = tag_data_offset + 0x28u + (uint32_t)cs * 32u;
										uint32_t cgrp = ev_r32(out->data + cio + 0x00u);
										int fi, seen = 0;
										if (cgrp != 'senv')
											continue;
										for (fi = 0; fi < frosted_cnt; fi++)
										{
											if (frosted_tags[fi] == cs) { seen = 1; break; }
										}
										if (!seen && frosted_cnt < 256)
										{
											uint32_t sva = ev_r32(out->data + cio + 0x14u);
											frosted_tags[frosted_cnt++] = cs;
											if (sva >= OF_CE_TAG_BASE)
											{
												uint32_t sfoff = tag_data_offset + (sva - OF_CE_TAG_BASE);
												if (sfoff + 0x344u <= out->size)
												{
													float f = ev_clampf(s_env.frost_strength, 0.0f, 1.0f);
													int c;
													for (c = 0; c < 3; c++)
													{
														float ov = ev_rf32(out->data + sfoff + 0x10Cu + (uint32_t)c * 4u);
														ev_wf32(out->data + sfoff + 0x10Cu + (uint32_t)c * 4u, ov * (1.0f - f) + s_env.frost_tint[c] * f);
													}
												}
											}
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}

	/* 4. Sync Dynamic Object Shadows & Radiosity Normals */
	if (s_env.day_night.enabled &&
		s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
	{
		/* Null out static pre-baked noon sun on vehicles/Spartans/scenery so orbiting Sun & Moon lights drive the swing */
		float zero_dir[3] = { 0.0f, 0.0f, 1.0f };
		float zero_sun[3] = { 0.0f, 0.0f, 0.0f };
		float night_amb[3] = { 0.04f, 0.05f, 0.09f };
		float night_sh[3] = { 0.02f, 0.03f, 0.05f };
		openforge_lightmap_sync_dynamic_normals_ce(
			out, tag_data_offset, scnr_foff,
			zero_dir, zero_sun, night_amb, night_sh, 0.0f);
	}
	else if (s_env.sun_sync_dynamic_shadows &&
		(s_env.sun_override || (s_env.rebake.use_sky_radiosity && s_env.rebake.sky_rad.valid)))
	{
		float scaled_sun[3], amb_col[3], sh_col[3], eff_dir[3];
		if (s_env.sun_override)
		{
			eff_dir[0] = sun_dir[0]; eff_dir[1] = sun_dir[1]; eff_dir[2] = sun_dir[2];
			scaled_sun[0] = s_env.distant0_color[0] * s_env.sun_intensity * s_env.sun_tint[0];
			scaled_sun[1] = s_env.distant0_color[1] * s_env.sun_intensity * s_env.sun_tint[1];
			scaled_sun[2] = s_env.distant0_color[2] * s_env.sun_intensity * s_env.sun_tint[2];
			amb_col[0] = s_env.ambient_color[0];
			amb_col[1] = s_env.ambient_color[1];
			amb_col[2] = s_env.ambient_color[2];
			sh_col[0] = s_env.shadow_color[0];
			sh_col[1] = s_env.shadow_color[1];
			sh_col[2] = s_env.shadow_color[2];
		}
		else
		{
			struct openforge_sky_radiosity const *sr = &s_env.rebake.sky_rad;
			float spwr = (sr->primary_power > 0.01f) ? sr->primary_power : 0.5f;
			eff_dir[0] = sr->primary_dir[0]; eff_dir[1] = sr->primary_dir[1]; eff_dir[2] = sr->primary_dir[2];
			scaled_sun[0] = sr->primary_color[0] * spwr;
			scaled_sun[1] = sr->primary_color[1] * spwr;
			scaled_sun[2] = sr->primary_color[2] * spwr;
			amb_col[0] = sr->outdoor_ambient_color[0] * sr->outdoor_ambient_power;
			amb_col[1] = sr->outdoor_ambient_color[1] * sr->outdoor_ambient_power;
			amb_col[2] = sr->outdoor_ambient_color[2] * sr->outdoor_ambient_power;
			sh_col[0] = amb_col[0] * 0.35f;
			sh_col[1] = amb_col[1] * 0.35f;
			sh_col[2] = amb_col[2] * 0.35f;
		}
		openforge_lightmap_sync_dynamic_normals_ce(
			out, tag_data_offset, scnr_foff,
			eff_dir, scaled_sun, amb_col, sh_col, s_env.sun_shadow_strength);
	}

	/* 5. Lightmap color grading (+ Frost tint) & radiosity rebake */
	{
		struct openforge_lightmap_grade eff_grade;
		struct openforge_lightmap_rebake_opts eff_rebake;
		int lm_ok;
		eff_rebake = s_env.rebake;
		if (s_env.day_night.enabled &&
			s_env.day_night.lighting_style == OF_DN_LIGHT_DARK_SUN_MOON &&
			s_env.day_night.auto_twilight_lightmap)
		{
			/* Unconditionally bake a true midnight zero-sun base so zero permanent sun shadows remain */
			eff_rebake.active = 1;
			eff_rebake.blend = 1.0f;
			eff_rebake.use_sky_radiosity = 0;
			eff_rebake.midnight_zero_sun = 1;
			eff_rebake.sky_top[0] = 0.035f; eff_rebake.sky_top[1] = 0.045f; eff_rebake.sky_top[2] = 0.085f;
			eff_rebake.sky_ground[0] = 0.025f; eff_rebake.sky_ground[1] = 0.032f; eff_rebake.sky_ground[2] = 0.055f;
			eff_rebake.sun_intensity = 0.0f;
			eff_rebake.bounce_strength = 0.0f;
			eff_rebake.sky_ao_strength = 0.15f;
			eff_rebake.keep_interior_lamps = 0.0f;
		}
		ev_build_effective_grade(&eff_grade);
		lm_ok = openforge_lightmap_bake_into_ce(
			out,
			tag_data_offset,
			scnr_foff,
			&eff_grade,
			&eff_rebake,
			s_env.lights,
			OPENFORGE_MAX_BAKE_LIGHTS);
		if (!lm_ok)
			return 0;
	}

	/* 6. 1-Click Dynamic Day/Night Cycle procedural / dual-sky bake */
	if (s_env.day_night.enabled)
	{
		if (s_env.day_night.mode == OF_DN_MODE_DUAL_SKY_BLEND &&
			s_env.day_night.night_sky_tag_path[0])
		{
			int32_t ns_idx = openforge_cb_out_find_tag(out, *io_tag_data_offset, 'sky ', s_env.day_night.night_sky_tag_path);
			if (ns_idx < 0)
			{
				openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, *io_scnr_off,
					'sky ', s_env.day_night.night_sky_tag_path,
					s_env.day_night.night_sky_source_map[0] ? s_env.day_night.night_sky_source_map : NULL,
					0);
			}
		}
		if (!openforge_dn_bake_into_ce(out, io_tag_data_offset, io_scnr_off, &s_env.day_night))
			return 0;
	}
	return 1;
}

int openforge_env_pick_bake_light(float cam_x, float cam_y, float cam_z, float fx, float fy, float fz)
{
	int i, best = -1;
	float best_d2 = 0.85f;
	ev_ensure_init();
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		struct openforge_bake_light const *lt = &s_env.lights[i];
		float vx, vy, vz, along, px, py, pz, d2;
		if (!lt->active) continue;
		vx = lt->pos[0] - cam_x; vy = lt->pos[1] - cam_y; vz = lt->pos[2] - cam_z;
		along = vx * fx + vy * fy + vz * fz;
		if (along < 0.5f || along > 36.0f) continue;
		px = vx - fx * along; py = vy - fy * along; pz = vz - fz * along;
		d2 = px * px + py * py + pz * pz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = i;
		}
	}
	return best;
}

int openforge_env_move_bake_light(int idx, float x, float y, float z)
{
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return 0;
	s_env.lights[idx].pos[0] = x;
	s_env.lights[idx].pos[1] = y;
	s_env.lights[idx].pos[2] = z;
	s_env_ui.sel_light = idx;
	return 1;
}

int openforge_env_adjust_bake_light(int idx, float d_radius, float d_intensity, float d_cone, float const *opt_dir)
{
	struct openforge_bake_light *lt;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return 0;
	lt = &s_env.lights[idx];
	lt->radius += d_radius;
	if (lt->radius < 2.0f) lt->radius = 2.0f;
	if (lt->radius > 120.0f) lt->radius = 120.0f;
	lt->intensity += d_intensity;
	if (lt->intensity < 0.1f) lt->intensity = 0.1f;
	if (lt->intensity > 8.0f) lt->intensity = 8.0f;
	if (d_cone != 0.0f)
	{
		lt->cone_cos += d_cone;
		if (lt->cone_cos < 0.17f) lt->cone_cos = 0.17f;
		if (lt->cone_cos > 0.98f) lt->cone_cos = 0.98f;
	}
	if (opt_dir)
	{
		float dlen = sqrtf(opt_dir[0] * opt_dir[0] + opt_dir[1] * opt_dir[1] + opt_dir[2] * opt_dir[2]);
		if (dlen > 0.0001f)
		{
			lt->dir[0] = opt_dir[0] / dlen;
			lt->dir[1] = opt_dir[1] / dlen;
			lt->dir[2] = opt_dir[2] / dlen;
		}
	}
	return 1;
}

static void ev_drag_expand_union(float const pos[3], float radius)
{
	int a;
	for (a = 0; a < 3; a++)
	{
		float lo = pos[a] - radius;
		float hi = pos[a] + radius;
		if (lo < s_bake_drag.union_min[a]) s_bake_drag.union_min[a] = lo;
		if (hi > s_bake_drag.union_max[a]) s_bake_drag.union_max[a] = hi;
	}
}

void openforge_env_on_bake_light_grab_begin(int idx)
{
	struct openforge_bake_light const *lt;
	int a;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
	{
		s_bake_drag.light_idx = -1;
		s_bake_drag.moved = 0;
		return;
	}
	lt = &s_env.lights[idx];
	s_bake_drag.light_idx = idx;
	s_bake_drag.moved = 0;
	s_bake_drag.last_preview_ms = 0.0;
	for (a = 0; a < 3; a++)
	{
		s_bake_drag.last_pos[a] = lt->pos[a];
		s_bake_drag.last_dir[a] = lt->dir[a];
		s_bake_drag.union_min[a] = lt->pos[a] - lt->radius;
		s_bake_drag.union_max[a] = lt->pos[a] + lt->radius;
	}
	s_bake_drag.last_radius = lt->radius;
	s_bake_drag.last_intensity = lt->intensity;
	s_bake_drag.last_cone = lt->cone_cos;
}

void openforge_env_on_bake_light_dragging(int idx)
{
	struct openforge_bake_light const *lt;
	float pos_d2, dir_d2, dr_rad, dr_int, dr_cone;
	double now_ms, min_interval;
	struct openforge_lightmap_grade eff;
	struct openforge_lightmap_rebake_opts p_opts;
	float dc[3], dr;
	int a;

	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return;
	if (s_bake_drag.light_idx != idx)
	{
		openforge_env_on_bake_light_grab_begin(idx);
		return;
	}
	lt = &s_env.lights[idx];
	pos_d2 =
		(lt->pos[0] - s_bake_drag.last_pos[0]) * (lt->pos[0] - s_bake_drag.last_pos[0]) +
		(lt->pos[1] - s_bake_drag.last_pos[1]) * (lt->pos[1] - s_bake_drag.last_pos[1]) +
		(lt->pos[2] - s_bake_drag.last_pos[2]) * (lt->pos[2] - s_bake_drag.last_pos[2]);
	dir_d2 =
		(lt->dir[0] - s_bake_drag.last_dir[0]) * (lt->dir[0] - s_bake_drag.last_dir[0]) +
		(lt->dir[1] - s_bake_drag.last_dir[1]) * (lt->dir[1] - s_bake_drag.last_dir[1]) +
		(lt->dir[2] - s_bake_drag.last_dir[2]) * (lt->dir[2] - s_bake_drag.last_dir[2]);
	dr_rad = fabsf(lt->radius - s_bake_drag.last_radius);
	dr_int = fabsf(lt->intensity - s_bake_drag.last_intensity);
	dr_cone = fabsf(lt->cone_cos - s_bake_drag.last_cone);

	if (pos_d2 <= 0.01f && dir_d2 <= 0.0004f &&
		dr_rad <= 0.05f && dr_int <= 0.01f && dr_cone <= 0.003f)
	{
		return;
	}

	s_bake_drag.moved = 1;
	ev_drag_expand_union(lt->pos, lt->radius);

	if (openforge_lightmap_rebake_in_progress() ||
		s_env.rebake.force_cpu ||
		!openforge_lightmap_gpu_is_ready())
	{
		return;
	}

	now_ms = openforge_lightmap_gpu_now_ms();
	min_interval = (lt->type == OPENFORGE_LIGHT_DIRECTIONAL) ? 180.0 : 55.0;
	if (s_bake_drag.last_preview_ms != 0.0 && (now_ms - s_bake_drag.last_preview_ms) < min_interval)
		return;

	ev_ensure_sky_rad_loaded();
	s_env.rebake.active = 1;
	if (s_env.rebake.blend <= 0.01f)
		s_env.rebake.blend = 1.0f;
	ev_build_effective_grade(&eff);

	p_opts = s_env.rebake;
	p_opts.active = 1;
	if (p_opts.blend <= 0.01f)
		p_opts.blend = 1.0f;
	p_opts.quality_preset = 0;
	p_opts.denoise_passes = 0;
	p_opts.uv_dilation_px = 1;

	if (lt->type == OPENFORGE_LIGHT_DIRECTIONAL)
	{
		openforge_lightmap_rebake_dirty_begin_ex(
			&p_opts, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff, NULL, 0.0f, 1);
	}
	else
	{
		float dx = lt->pos[0] - s_bake_drag.last_pos[0];
		float dy = lt->pos[1] - s_bake_drag.last_pos[1];
		float dz = lt->pos[2] - s_bake_drag.last_pos[2];
		float half_d = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz);
		float rmax = (lt->radius > s_bake_drag.last_radius) ? lt->radius : s_bake_drag.last_radius;
		dc[0] = 0.5f * (lt->pos[0] + s_bake_drag.last_pos[0]);
		dc[1] = 0.5f * (lt->pos[1] + s_bake_drag.last_pos[1]);
		dc[2] = 0.5f * (lt->pos[2] + s_bake_drag.last_pos[2]);
		dr = half_d + rmax + 1.5f;
		openforge_lightmap_rebake_dirty_begin_ex(
			&p_opts, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff, dc, dr, 1);
	}

	for (a = 0; a < 3; a++)
	{
		s_bake_drag.last_pos[a] = lt->pos[a];
		s_bake_drag.last_dir[a] = lt->dir[a];
	}
	s_bake_drag.last_radius = lt->radius;
	s_bake_drag.last_intensity = lt->intensity;
	s_bake_drag.last_cone = lt->cone_cos;
	s_bake_drag.last_preview_ms = now_ms;
}

void openforge_env_on_bake_light_moved(int idx)
{
	struct openforge_bake_light const *lt;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return;
	lt = &s_env.lights[idx];
	if (s_bake_drag.light_idx == idx)
	{
		int was_moved = s_bake_drag.moved;
		float umin[3], umax[3];
		int a;
		ev_drag_expand_union(lt->pos, lt->radius);
		for (a = 0; a < 3; a++)
		{
			umin[a] = s_bake_drag.union_min[a];
			umax[a] = s_bake_drag.union_max[a];
		}
		s_bake_drag.light_idx = -1;
		s_bake_drag.moved = 0;
		s_bake_drag.last_preview_ms = 0.0;
		if (!was_moved)
			return;
		if (lt->type != OPENFORGE_LIGHT_DIRECTIONAL &&
			!s_env.rebake.force_cpu &&
			openforge_lightmap_gpu_is_ready())
		{
			struct openforge_lightmap_grade eff;
			float dc[3], dx, dy, dz, dr;
			ev_ensure_sky_rad_loaded();
			s_env.rebake.active = 1;
			if (s_env.rebake.blend <= 0.01f)
				s_env.rebake.blend = 1.0f;
			ev_build_effective_grade(&eff);
			dc[0] = 0.5f * (umin[0] + umax[0]);
			dc[1] = 0.5f * (umin[1] + umax[1]);
			dc[2] = 0.5f * (umin[2] + umax[2]);
			dx = umax[0] - umin[0];
			dy = umax[1] - umin[1];
			dz = umax[2] - umin[2];
			dr = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz) + 1.5f;
			if (openforge_lightmap_rebake_dirty_begin_ex(
				&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &eff, dc, dr, 0))
			{
				return;
			}
		}
	}
	ev_auto_rebake_light(idx, NULL, lt->radius);
}

int openforge_env_bake_light_info(int idx, float out_pos[3], float *out_radius, float *out_intensity, int *out_is_spot)
{
	struct openforge_bake_light const *lt;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return 0;
	lt = &s_env.lights[idx];
	if (out_pos) { out_pos[0] = lt->pos[0]; out_pos[1] = lt->pos[1]; out_pos[2] = lt->pos[2]; }
	if (out_radius) *out_radius = lt->radius;
	if (out_intensity) *out_intensity = lt->intensity;
	if (out_is_spot) *out_is_spot = (lt->type == OPENFORGE_LIGHT_SPOT);
	return 1;
}

float openforge_env_bake_light_cone_cos(int idx)
{
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return 0.72f;
	return s_env.lights[idx].cone_cos;
}

int openforge_env_get_outdoor_fog_override(float out_rgb[3], float *out_density, float *out_start, float *out_opaque)
{
	ev_ensure_init();
	if (!s_env.outdoor_override)
		return 0;
	if (out_rgb)
	{
		out_rgb[0] = s_env.outdoor_color[0];
		out_rgb[1] = s_env.outdoor_color[1];
		out_rgb[2] = s_env.outdoor_color[2];
	}
	if (out_density) *out_density = s_env.outdoor_density;
	if (out_start) *out_start = s_env.outdoor_start;
	if (out_opaque) *out_opaque = s_env.outdoor_opaque;
	return 1;
}

void openforge_env_restore_bake_light_state(int idx, struct openforge_bake_light const *state)
{
	struct openforge_bake_light prev;
	int had_prev;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !state)
		return;
	prev = s_env.lights[idx];
	had_prev = prev.active;
	s_env.lights[idx] = *state;
	if (had_prev || state->active)
	{
		float const *old_p = had_prev ? prev.pos : NULL;
		float old_r = had_prev ? prev.radius : state->radius;
		ev_auto_rebake_light(idx, old_p, old_r);
	}
	openforge_env_apply_live();
	openforge_autosave_mark_dirty();
}

int openforge_env_delete_bake_light_undoable(int idx)
{
	struct openforge_bake_light before, after;
	ev_ensure_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_BAKE_LIGHTS || !s_env.lights[idx].active)
		return 0;
	before = s_env.lights[idx];
	after = before;
	after.active = 0;
	s_env.lights[idx].active = 0;
	openforge_3d_history_record_bake_light(idx, &before, &after);
	ev_auto_rebake_light(idx, before.pos, before.radius);
	openforge_autosave_mark_dirty();
	return 1;
}

void openforge_env_select_bake_light(int idx)
{
	openforge_env_menu_open_tab(OPENFORGE_ENV_TAB_LIGHTMAPS);
	s_env_ui.lmap_submode = 0;
	if (idx >= 0 && idx < OPENFORGE_MAX_BAKE_LIGHTS)
		s_env_ui.sel_light = idx;
	s_env_ui.row_cursor[OPENFORGE_ENV_TAB_LIGHTMAPS] = 13;
}
