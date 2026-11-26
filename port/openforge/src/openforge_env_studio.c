/*
 * OPENFORGE_ENV_STUDIO.C
 *
 * Phase 3: World & Environment Studio implementation.
 * Live cross-map Sky swapping, Fog editing, BSP Lighting & Bake Lights,
 * Lightmap color grading & collision-ray re-baking, Cluster Ambience/Reverb/Sound Scenery,
 * Weather & Wind, tabbed UI modal, 3D wireframes, .ofproj serialization,
 * and self-contained vanilla CE v609 baking.
 */

#include "cseries.h"
#include "errors.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "render/render.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "scenario/fog_definitions.h"
#include "sound/sound_environment_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "openforge_engine.h"
#include "openforge_stock_index.h"
#include "openforge_map_settings.h"
#include "openforge_env_studio.h"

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

#define OF_CE_TAG_BASE 0x40440000UL

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers exposed by openforge_cache_builder.c */
extern void openforge_cb_ensure_tag_names_relocated(struct forge_byte_buf *out, uint32_t tag_data_offset);
extern int32_t openforge_cb_import_donor_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null);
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

/* Engine & 3D helpers */
extern void *cache_files_tag_instances(long *count);
extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);

/* Draw helpers from openforge_3d_mode.c exposed via functions below */
extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);

static struct openforge_env_state s_env;
static int s_env_initialized = 0;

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
	int picking_active;
	uint32_t pick_group;
	struct of_tag_choice picks[OPENFORGE_ENV_MAX_TAG_CHOICES];
	int pick_count;
	int pick_cursor;
	int pick_scroll;
} s_env_ui;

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

void openforge_env_reset(void)
{
	memset(&s_env, 0, sizeof(s_env));
	s_env.sky_cluster_target = -1;
	s_env.sun_tint[0] = 1.0f; s_env.sun_tint[1] = 1.0f; s_env.sun_tint[2] = 1.0f;
	s_env.sun_intensity = 1.0f;
	s_env.outdoor_color[0] = 0.55f; s_env.outdoor_color[1] = 0.62f; s_env.outdoor_color[2] = 0.72f;
	s_env.outdoor_density = 0.50f;
	s_env.outdoor_start = 8.0f;
	s_env.outdoor_opaque = 140.0f;
	s_env.indoor_color[0] = 0.45f; s_env.indoor_color[1] = 0.50f; s_env.indoor_color[2] = 0.60f;
	s_env.indoor_density = 0.60f;
	s_env.indoor_start = 4.0f;
	s_env.indoor_opaque = 75.0f;
	s_env.planar_color[0] = 0.15f; s_env.planar_color[1] = 0.25f; s_env.planar_color[2] = 0.35f;
	s_env.planar_density = 0.85f;
	s_env.ambient_color[0] = 0.18f; s_env.ambient_color[1] = 0.20f; s_env.ambient_color[2] = 0.26f;
	s_env.distant0_color[0] = 0.90f; s_env.distant0_color[1] = 0.85f; s_env.distant0_color[2] = 0.78f;
	s_env.distant0_dir[0] = 0.45f; s_env.distant0_dir[1] = 0.45f; s_env.distant0_dir[2] = -0.77f;
	s_env.shadow_color[0] = 0.08f; s_env.shadow_color[1] = 0.10f; s_env.shadow_color[2] = 0.15f;
	openforge_lightmap_grade_defaults(&s_env.grade);
	openforge_lightmap_rebake_defaults(&s_env.rebake);
	s_env.sound_cluster_target = -1;
	s_env.snde_preset = OPENFORGE_SNDE_MAP_DEFAULT;
	s_env.snde_room_intensity = -0.25f;
	s_env.snde_decay_time = 2.0f;
	s_env.snde_reflections = -0.30f;
	s_env.snde_reverb = -0.15f;
	s_env.snde_diffusion = 0.80f;
	s_env.snde_density = 0.80f;
	s_env.wind_dir[0] = 0.7f; s_env.wind_dir[1] = 0.5f; s_env.wind_dir[2] = -0.2f;
	s_env.wind_vel_min = 4.0f;
	s_env.wind_vel_max = 12.0f;
	s_env_initialized = 1;
}

void openforge_env_level_reset(void)
{
	openforge_lightmap_level_reset();
	openforge_env_reset();
	memset(&s_env_ui, 0, sizeof(s_env_ui));
}

void openforge_env_apply_twilight_preset(void)
{
	ev_ensure_init();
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

void openforge_env_apply_live(void)
{
	struct scenario *scnr = global_scenario_try_and_get();
	struct structure_bsp *sbsp = global_structure_bsp_get();
	int i;

	ev_ensure_init();
	if (!scnr)
		return;

	/* 1. Sky selection + fog edits on active sky */
	if (s_env.sky_override && s_env.sky_tag_path[0])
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

	if (scnr->sky_references.count > 0)
	{
		for (i = 0; i < scnr->sky_references.count; i++)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, i, struct tag_reference);
			struct sky *sk;
			if (!sref || sref->index == NONE)
				continue;
			sk = sky_definition_get(sref->index);
			if (!sk)
				continue;
			if (s_env.outdoor_override)
			{
				sk->outdoor_fog.color.red = s_env.outdoor_color[0];
				sk->outdoor_fog.color.green = s_env.outdoor_color[1];
				sk->outdoor_fog.color.blue = s_env.outdoor_color[2];
				sk->outdoor_fog.maximum_density = s_env.outdoor_density;
				sk->outdoor_fog.start_distance = s_env.outdoor_start;
				sk->outdoor_fog.opaque_distance = s_env.outdoor_opaque;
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
		}
	}

	/* Also sync fog with forge_map_settings so HUD / sky auto-visibility works uniformly */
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

	/* 2. BSP default lighting & planar fog & reverb */
	if (sbsp)
	{
		if (s_env.bsp_light_override)
		{
			sbsp->default_lighting.ambient_color.red = s_env.ambient_color[0];
			sbsp->default_lighting.ambient_color.green = s_env.ambient_color[1];
			sbsp->default_lighting.ambient_color.blue = s_env.ambient_color[2];
			if (sbsp->default_lighting.distant_light_count > 0)
			{
				sbsp->default_lighting.distant_lights[0].color.red = s_env.distant0_color[0];
				sbsp->default_lighting.distant_lights[0].color.green = s_env.distant0_color[1];
				sbsp->default_lighting.distant_lights[0].color.blue = s_env.distant0_color[2];
				sbsp->default_lighting.distant_lights[0].direction.i = s_env.distant0_dir[0];
				sbsp->default_lighting.distant_lights[0].direction.j = s_env.distant0_dir[1];
				sbsp->default_lighting.distant_lights[0].direction.k = s_env.distant0_dir[2];
			}
			sbsp->default_lighting.shadow_color.red = s_env.shadow_color[0];
			sbsp->default_lighting.shadow_color.green = s_env.shadow_color[1];
			sbsp->default_lighting.shadow_color.blue = s_env.shadow_color[2];
		}

		if (s_env.planar_override && sbsp->fog_planes.count > 0)
		{
			struct structure_fog_plane *fp = TAG_BLOCK_GET_ELEMENT(&sbsp->fog_planes, 0, struct structure_fog_plane);
			if (fp)
				fp->plane.d += s_env.planar_height_delta * 0.01f;
		}

		if (s_env.snde_override && sbsp->sound_environment_palette.count > 0)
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
						sd->room_intensity = s_env.snde_room_intensity;
						sd->decay_time = s_env.snde_decay_time;
						sd->reflections_intensity = s_env.snde_reflections;
						sd->reverb_intensity = s_env.snde_reverb;
						sd->diffusion = s_env.snde_diffusion;
						sd->density = s_env.snde_density;
					}
				}
			}
		}

		/* Live Lightmap Color Grading */
		openforge_lightmap_apply_live(&s_env.grade, &s_env.rebake);
	}
}

/* ---------- Cross-map tag picker population */

static void ev_open_tag_picker(uint32_t group_tag)
{
	long cnt = 0, i;
	int sc, si;
	struct ev_tag_inst const *inst = (struct ev_tag_inst const *)cache_files_tag_instances(&cnt);

	s_env_ui.picking_active = 1;
	s_env_ui.pick_group = group_tag;
	s_env_ui.pick_count = 0;
	s_env_ui.pick_cursor = 0;
	s_env_ui.pick_scroll = 0;

	/* First item: Map Default / None */
	snprintf(s_env_ui.picks[0].tag_path, sizeof(s_env_ui.picks[0].tag_path), "<MAP DEFAULT>");
	s_env_ui.picks[0].source_map[0] = '\0';
	s_env_ui.picks[0].loaded_tag_index = NONE;
	s_env_ui.pick_count = 1;

	/* Loaded map tags */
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

	/* Lazy stock Xbox/CE/MCC index across all installed maps */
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

/* ---------- 3D Wireframes (Bake Lights, Sound Scenery, Planar Fog) */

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
		/* Radius axis ticks */
		a[0] = lt->pos[0] - 0.8f; a[1] = lt->pos[1]; a[2] = lt->pos[2];
		b[0] = lt->pos[0] + 0.8f; b[1] = lt->pos[1]; b[2] = lt->pos[2];
		openforge_draw_world_line(a, b, 0, 1.0f);
		a[0] = lt->pos[0]; a[1] = lt->pos[1] - 0.8f; a[2] = lt->pos[2];
		b[0] = lt->pos[0]; b[1] = lt->pos[1] + 0.8f; b[2] = lt->pos[2];
		openforge_draw_world_line(a, b, 0, 1.0f);
		if (lt->type == OPENFORGE_LIGHT_SPOT)
		{
			b[0] = lt->pos[0] + lt->dir[0] * (r * 0.5f);
			b[1] = lt->pos[1] + lt->dir[1] * (r * 0.5f);
			b[2] = lt->pos[2] + lt->dir[2] * (r * 0.5f);
			openforge_draw_world_line(lt->pos, b, 0, 1.6f);
		}
	}

	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
	{
		if (s_env.ssce[i].active)
			openforge_draw_world_diamond(s_env.ssce[i].pos, 0.32f, 5 /* green */);
	}
}

/* ---------- Modal UI Input & Drawing */

static char const *const s_tab_names[OPENFORGE_ENV_TAB_COUNT] = {
	"SKY", "FOG", "LIGHTING", "LIGHTMAPS", "SOUND", "WEATHER"
};

static int ev_tab_row_count(int tab)
{
	switch (tab)
	{
	case OPENFORGE_ENV_TAB_SKY: return 6;
	case OPENFORGE_ENV_TAB_FOG: return 11;
	case OPENFORGE_ENV_TAB_LIGHTING: return 8;
	case OPENFORGE_ENV_TAB_LIGHTMAPS: return 10;
	case OPENFORGE_ENV_TAB_SOUND: return 7;
	case OPENFORGE_ENV_TAB_WEATHER: return 6;
	default: return 1;
	}
}

static void ev_add_light_at_camera(int type)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		if (!s_env.lights[i].active)
		{
			struct openforge_bake_light *lt = &s_env.lights[i];
			float cy = (float)cosine(g_forge.cam_yaw), sy = (float)sine(g_forge.cam_yaw);
			float cp = (float)cosine(g_forge.cam_pitch), sp = (float)sine(g_forge.cam_pitch);
			memset(lt, 0, sizeof(*lt));
			lt->active = 1;
			lt->type = type;
			lt->pos[0] = g_forge.cam_x + cy * cp * 1.5f;
			lt->pos[1] = g_forge.cam_y + sy * cp * 1.5f;
			lt->pos[2] = g_forge.cam_z + sp * 1.5f;
			lt->dir[0] = cy * cp;
			lt->dir[1] = sy * cp;
			lt->dir[2] = sp;
			lt->color[0] = 1.0f;
			lt->color[1] = 0.85f;
			lt->color[2] = 0.65f;
			lt->intensity = 1.35f;
			lt->radius = 18.0f;
			lt->cone_cos = 0.78f;
			lt->cast_shadows = 1;
			snprintf(lt->label, sizeof(lt->label), "%s #%d", type == OPENFORGE_LIGHT_SPOT ? "SPOT" : "POINT", i + 1);
			s_env.rebake.active = 1;
			forge_set_status("Placed Bake %s at camera (#%d)", type == OPENFORGE_LIGHT_SPOT ? "Spotlight" : "Point Light", i + 1);
			return;
		}
	}
	forge_set_status("Max bake lights (%d) reached", OPENFORGE_MAX_BAKE_LIGHTS);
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

void openforge_env_menu_open(void)
{
	ev_ensure_init();
	s_env_ui.picking_active = 0;
	g_forge.active_modal = _forge_modal_env_studio;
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
		if (*cur == 0 && enter) ev_open_tag_picker('sky ');
		else if (*cur == 1 && (left || right)) s_env.sky_cluster_target = (s_env.sky_cluster_target < -1) ? -1 : (s_env.sky_cluster_target + (int)dir);
		else if (*cur == 2 && (left || right)) { s_env.sun_tint[0] = ev_clampf(s_env.sun_tint[0] + dir * 0.05f, 0.1f, 2.0f); }
		else if (*cur == 3 && (left || right)) { s_env.sun_tint[2] = ev_clampf(s_env.sun_tint[2] + dir * 0.05f, 0.1f, 2.0f); }
		else if (*cur == 4 && enter) { openforge_env_apply_twilight_preset(); forge_set_status("Applied Twilight Storm Env Preset"); }
		else if (*cur == 5 && enter) { openforge_env_reset(); forge_set_status("Environment Studio Reset"); }
		if (s_env.sky_cluster_target < -1) s_env.sky_cluster_target = -1;
		break;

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

	case OPENFORGE_ENV_TAB_LIGHTING:
		if (*cur == 0 && (enter || left || right)) s_env.bsp_light_override = !s_env.bsp_light_override;
		else if (*cur >= 1 && *cur <= 3 && (left || right))
		{
			s_env.bsp_light_override = 1;
			s_env.ambient_color[*cur - 1] = ev_clampf(s_env.ambient_color[*cur - 1] + dir * 0.04f, 0.0f, 1.0f);
		}
		else if (*cur == 4 && (left || right)) { s_env.bsp_light_override = 1; s_env.distant0_color[0] = ev_clampf(s_env.distant0_color[0] + dir * 0.05f, 0.0f, 1.5f); }
		else if (*cur == 5 && enter) ev_add_light_at_camera(OPENFORGE_LIGHT_POINT);
		else if (*cur == 6 && enter) ev_add_light_at_camera(OPENFORGE_LIGHT_SPOT);
		else if (*cur == 7 && enter)
		{
			int i;
			for (i = OPENFORGE_MAX_BAKE_LIGHTS - 1; i >= 0; i--)
			{
				if (s_env.lights[i].active) { s_env.lights[i].active = 0; forge_set_status("Removed last Bake Light"); break; }
			}
		}
		break;

	case OPENFORGE_ENV_TAB_LIGHTMAPS:
		if (*cur == 0 && (enter || left || right)) s_env.grade.enabled = !s_env.grade.enabled;
		else if (*cur >= 1 && *cur <= 3 && (left || right))
		{
			s_env.grade.enabled = 1;
			s_env.grade.tint[*cur - 1] = ev_clampf(s_env.grade.tint[*cur - 1] + dir * 0.05f, 0.1f, 2.0f);
		}
		else if (*cur == 4 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.exposure = ev_clampf(s_env.grade.exposure + dir * 0.05f, 0.1f, 3.0f); }
		else if (*cur == 5 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.gamma = ev_clampf(s_env.grade.gamma + dir * 0.05f, 0.4f, 2.4f); }
		else if (*cur == 6 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.contrast = ev_clampf(s_env.grade.contrast + dir * 0.05f, 0.2f, 2.0f); }
		else if (*cur == 7 && (left || right)) { s_env.grade.enabled = 1; s_env.grade.shadow_lift = ev_clampf(s_env.grade.shadow_lift + dir * 0.02f, 0.0f, 0.35f); }
		else if (*cur == 8 && (left || right)) s_env.rebake.use_collision_rays = !s_env.rebake.use_collision_rays;
		else if (*cur == 9 && enter)
		{
			s_env.rebake.active = 1;
			openforge_lightmap_rebake_live(&s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS, &s_env.grade);
			forge_set_status("Lightmap Re-Bake Complete (%d lights)", ev_count_lights());
			return;
		}
		break;

	case OPENFORGE_ENV_TAB_SOUND:
		if (*cur == 0 && enter) ev_open_tag_picker('lsnd');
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
		else if (*cur == 5 && enter) ev_open_tag_picker('ssce');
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
		if (*cur == 0 && enter) ev_open_tag_picker('rain');
		else if (*cur == 1 && (enter || left || right)) s_env.wind_override = !s_env.wind_override;
		else if (*cur == 2 && (left || right)) { s_env.wind_override = 1; s_env.wind_dir[0] = ev_clampf(s_env.wind_dir[0] + dir * 0.1f, -1.0f, 1.0f); }
		else if (*cur == 3 && (left || right)) { s_env.wind_override = 1; s_env.wind_dir[1] = ev_clampf(s_env.wind_dir[1] + dir * 0.1f, -1.0f, 1.0f); }
		else if (*cur == 4 && (left || right)) { s_env.wind_override = 1; s_env.wind_vel_max = ev_clampf(s_env.wind_vel_max + dir * 1.0f, 0.5f, 50.0f); }
		else if (*cur == 5 && enter) { openforge_env_apply_nightfall_preset(); forge_set_status("Applied Nightfall Env Preset"); }
		break;
	}

	openforge_env_apply_live();
}

static void ev_row_text(int tab, int row, char *lbl, size_t lsz, char *val, size_t vsz)
{
	val[0] = '\0';
	switch (tab)
	{
	case OPENFORGE_ENV_TAB_SKY:
		if (row == 0) { snprintf(lbl, lsz, "SKYBOX TAG:"); snprintf(val, vsz, "%s", s_env.sky_override && s_env.sky_tag_path[0] ? ev_short_path(s_env.sky_tag_path) : "<MAP DEFAULT>"); }
		else if (row == 1) { snprintf(lbl, lsz, "TARGET CLUSTER:"); snprintf(val, vsz, s_env.sky_cluster_target < 0 ? "ALL" : "#%d", s_env.sky_cluster_target); }
		else if (row == 2) { snprintf(lbl, lsz, "SUN TINT RED:"); snprintf(val, vsz, "%.2f", s_env.sun_tint[0]); }
		else if (row == 3) { snprintf(lbl, lsz, "SUN TINT BLUE:"); snprintf(val, vsz, "%.2f", s_env.sun_tint[2]); }
		else if (row == 4) { snprintf(lbl, lsz, "PRESET: TWILIGHT STORM"); snprintf(val, vsz, "[ENTER]"); }
		else { snprintf(lbl, lsz, "RESET ALL ENV EDITS"); snprintf(val, vsz, "[ENTER]"); }
		break;

	case OPENFORGE_ENV_TAB_FOG:
		if (row == 0) { snprintf(lbl, lsz, "OUTDOOR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.outdoor_override ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "OUTDOOR RED:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[0] * 255.0f)); }
		else if (row == 2) { snprintf(lbl, lsz, "OUTDOOR GREEN:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[1] * 255.0f)); }
		else if (row == 3) { snprintf(lbl, lsz, "OUTDOOR BLUE:"); snprintf(val, vsz, "%d", (int)(s_env.outdoor_color[2] * 255.0f)); }
		else if (row == 4) { snprintf(lbl, lsz, "OUTDOOR DENSITY:"); snprintf(val, vsz, "%d%%", (int)(s_env.outdoor_density * 100.0f)); }
		else if (row == 5) { snprintf(lbl, lsz, "FOG START DIST:"); snprintf(val, vsz, "%.0f", s_env.outdoor_start); }
		else if (row == 6) { snprintf(lbl, lsz, "FOG OPAQUE DIST:"); snprintf(val, vsz, "%.0f", s_env.outdoor_opaque); }
		else if (row == 7) { snprintf(lbl, lsz, "INDOOR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.indoor_override ? "ON" : "OFF"); }
		else if (row == 8) { snprintf(lbl, lsz, "INDOOR DENSITY:"); snprintf(val, vsz, "%d%%", (int)(s_env.indoor_density * 100.0f)); }
		else if (row == 9) { snprintf(lbl, lsz, "PLANAR FOG OVERRIDE:"); snprintf(val, vsz, "%s", s_env.planar_override ? "ON" : "OFF"); }
		else { snprintf(lbl, lsz, "PLANAR HEIGHT DELTA:"); snprintf(val, vsz, "%+.1f", s_env.planar_height_delta); }
		break;

	case OPENFORGE_ENV_TAB_LIGHTING:
		if (row == 0) { snprintf(lbl, lsz, "BSP LIGHTING OVERRIDE:"); snprintf(val, vsz, "%s", s_env.bsp_light_override ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "AMBIENT RED:"); snprintf(val, vsz, "%d%%", (int)(s_env.ambient_color[0] * 100.0f)); }
		else if (row == 2) { snprintf(lbl, lsz, "AMBIENT GREEN:"); snprintf(val, vsz, "%d%%", (int)(s_env.ambient_color[1] * 100.0f)); }
		else if (row == 3) { snprintf(lbl, lsz, "AMBIENT BLUE:"); snprintf(val, vsz, "%d%%", (int)(s_env.ambient_color[2] * 100.0f)); }
		else if (row == 4) { snprintf(lbl, lsz, "SUN LIGHT RED:"); snprintf(val, vsz, "%d%%", (int)(s_env.distant0_color[0] * 100.0f)); }
		else if (row == 5) { snprintf(lbl, lsz, "+ PLACE POINT LIGHT"); snprintf(val, vsz, "%d ACTIVE", ev_count_lights()); }
		else if (row == 6) { snprintf(lbl, lsz, "+ PLACE SPOTLIGHT"); snprintf(val, vsz, "[ENTER]"); }
		else { snprintf(lbl, lsz, "DELETE LAST BAKE LIGHT"); snprintf(val, vsz, "[ENTER]"); }
		break;

	case OPENFORGE_ENV_TAB_LIGHTMAPS:
		if (row == 0) { snprintf(lbl, lsz, "LIGHTMAP COLOR GRADE:"); snprintf(val, vsz, "%s", s_env.grade.enabled ? "ON" : "OFF"); }
		else if (row == 1) { snprintf(lbl, lsz, "TINT RED:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[0]); }
		else if (row == 2) { snprintf(lbl, lsz, "TINT GREEN:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[1]); }
		else if (row == 3) { snprintf(lbl, lsz, "TINT BLUE:"); snprintf(val, vsz, "%.2fx", s_env.grade.tint[2]); }
		else if (row == 4) { snprintf(lbl, lsz, "EXPOSURE:"); snprintf(val, vsz, "%.2fx", s_env.grade.exposure); }
		else if (row == 5) { snprintf(lbl, lsz, "GAMMA:"); snprintf(val, vsz, "%.2f", s_env.grade.gamma); }
		else if (row == 6) { snprintf(lbl, lsz, "CONTRAST:"); snprintf(val, vsz, "%.2f", s_env.grade.contrast); }
		else if (row == 7) { snprintf(lbl, lsz, "SHADOW FLOOR LIFT:"); snprintf(val, vsz, "%.2f", s_env.grade.shadow_lift); }
		else if (row == 8) { snprintf(lbl, lsz, "COLLISION SHADOW RAYS:"); snprintf(val, vsz, "%s", s_env.rebake.use_collision_rays ? "ON" : "OFF"); }
		else { snprintf(lbl, lsz, "BAKE LIGHTMAPS NOW"); snprintf(val, vsz, "[ENTER]"); }
		break;

	case OPENFORGE_ENV_TAB_SOUND:
		if (row == 0) { snprintf(lbl, lsz, "AMBIENT LOOP (LSND):"); snprintf(val, vsz, "%s", s_env.bg_sound_override && s_env.bg_sound_path[0] ? ev_short_path(s_env.bg_sound_path) : "<MAP DEFAULT>"); }
		else if (row == 1) { snprintf(lbl, lsz, "EAX REVERB PRESET:"); snprintf(val, vsz, "%s", s_snde_presets[s_env.snde_preset].name); }
		else if (row == 2) { snprintf(lbl, lsz, "ROOM INTENSITY:"); snprintf(val, vsz, "%.2f", s_env.snde_room_intensity); }
		else if (row == 3) { snprintf(lbl, lsz, "DECAY TIME (S):"); snprintf(val, vsz, "%.2fs", s_env.snde_decay_time); }
		else if (row == 4) { snprintf(lbl, lsz, "REVERB GAIN:"); snprintf(val, vsz, "%.2f", s_env.snde_reverb); }
		else if (row == 5) { snprintf(lbl, lsz, "+ PLACE SOUND SCENERY"); snprintf(val, vsz, "%d PLACED", ev_count_ssce()); }
		else { snprintf(lbl, lsz, "DELETE LAST SSCE"); snprintf(val, vsz, "[ENTER]"); }
		break;

	case OPENFORGE_ENV_TAB_WEATHER:
		if (row == 0) { snprintf(lbl, lsz, "WEATHER PARTICLE (RAIN):"); snprintf(val, vsz, "%s", s_env.weather_override && s_env.weather_tag_path[0] ? ev_short_path(s_env.weather_tag_path) : "<MAP DEFAULT>"); }
		else if (row == 1) { snprintf(lbl, lsz, "WIND OVERRIDE:"); snprintf(val, vsz, "%s", s_env.wind_override ? "ON" : "OFF"); }
		else if (row == 2) { snprintf(lbl, lsz, "WIND DIR X:"); snprintf(val, vsz, "%+.1f", s_env.wind_dir[0]); }
		else if (row == 3) { snprintf(lbl, lsz, "WIND DIR Y:"); snprintf(val, vsz, "%+.1f", s_env.wind_dir[1]); }
		else if (row == 4) { snprintf(lbl, lsz, "WIND MAX SPEED:"); snprintf(val, vsz, "%.1f", s_env.wind_vel_max); }
		else { snprintf(lbl, lsz, "PRESET: NIGHTFALL"); snprintf(val, vsz, "[ENTER]"); }
		break;
	}
}

void openforge_env_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	short cx = (short)((win_x0 + win_x1) / 2);
	short cy = (short)((win_y0 + win_y1) / 2);
	short box_w = 500;
	short box_h = 340;
	short px0 = (short)(cx - box_w / 2);
	short py0 = (short)(cy - box_h / 2 - 6);
	short px1 = (short)(px0 + box_w);
	short py1 = (short)(py0 + box_h);
	char buf[128];
	int i;

	ev_ensure_init();
	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(1, font_index, (short)(px0 + 16), (short)(py0 + 5), "WORLD & ENVIRONMENT STUDIO", 0xFFFFFFFFu);
	openforge_ui_draw_str(0, font_index, (short)(px1 - 150), (short)(py0 + 7), "[Q/E] TAB  [ESC] CLOSE", 0xFF6EC6FFu);

	if (s_env_ui.picking_active)
	{
		int vis = 10, start = 0;
		openforge_ui_draw_str(1, font_index, (short)(px0 + 18), (short)(py0 + 38), "SELECT CROSS-MAP TAG (UP/DOWN, ENTER):", 0xFF2896FFu);
		if (s_env_ui.pick_cursor >= vis)
			start = s_env_ui.pick_cursor - vis + 1;
		for (i = 0; i < vis && start + i < s_env_ui.pick_count; i++)
		{
			int idx = start + i;
			short ry0 = (short)(py0 + 64 + i * 23);
			short ry1 = (short)(ry0 + 20);
			int sel = (idx == s_env_ui.pick_cursor);
			openforge_ui_draw_row_bar(sel, (short)(px0 + 16), ry0, (short)(px1 - 16), ry1);
			snprintf(buf, sizeof(buf), "%s", s_env_ui.picks[idx].tag_path);
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 24), (short)(ry0 + 2), (short)(px1 - 24), ry1, 0, buf, sel ? 0xFFFFFFFFu : 0xFF6EC6FFu);
		}
		openforge_ui_draw_button(font_index, (short)(px1 - 120), (short)(py1 - 30), 104, 22, 0, "[ESC] BACK");
		return;
	}

	/* Tab strip */
	for (i = 0; i < OPENFORGE_ENV_TAB_COUNT; i++)
	{
		short tw = (short)((box_w - 32) / OPENFORGE_ENV_TAB_COUNT);
		short tx0 = (short)(px0 + 16 + i * tw);
		short tx1 = (short)(tx0 + tw - 4);
		int active = (i == s_env_ui.tab);
		openforge_ui_draw_row_bar(active, tx0, (short)(py0 + 34), tx1, (short)(py0 + 54));
		openforge_ui_draw_str_box(0, font_index, tx0, (short)(py0 + 36), tx1, (short)(py0 + 54), 2,
			s_tab_names[i], active ? 0xFFFFFFFFu : 0xFF6EC6FFu);
	}
	openforge_ui_draw_line((short)(px0 + 16), (short)(py0 + 58), (short)(px1 - 16), (short)(py0 + 58), 2);

	/* Tab rows */
	{
		int rows = ev_tab_row_count(s_env_ui.tab);
		int cur = s_env_ui.row_cursor[s_env_ui.tab];
		int max_show = 11;
		for (i = 0; i < rows && i < max_show; i++)
		{
			char lbl[64], val[64];
			short ry0 = (short)(py0 + 64 + i * 21);
			short ry1 = (short)(ry0 + 19);
			int sel = (i == cur);
			ev_row_text(s_env_ui.tab, i, lbl, sizeof(lbl), val, sizeof(val));
			openforge_ui_draw_row_bar(sel, (short)(px0 + 16), ry0, (short)(px1 - 16), ry1);
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 24), (short)(ry0 + 2), (short)(px0 + 280), ry1, 0, lbl, sel ? 0xFFFFFFFFu : 0xFF6EC6FFu);
			if (val[0])
				openforge_ui_draw_str_box(0, font_index, (short)(px0 + 284), (short)(ry0 + 2), (short)(px1 - 24), ry1, 1, val, sel ? 0xFFFFFFFFu : 0xFFFFB020u);
		}
	}

	openforge_ui_draw_str(0, font_index, (short)(px0 + 18), (short)(py1 - 24),
		"Vanilla CE v609 Native Bake Ready  |  [F5] Save Map", 0xFF2896FFu);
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
	fprintf(f, "ENV_LIGHT|bsp=%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|grade=%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|rebake=%d|%.3f|%d\n",
		s_env.bsp_light_override, s_env.ambient_color[0], s_env.ambient_color[1], s_env.ambient_color[2],
		s_env.distant0_color[0], s_env.distant0_color[1], s_env.distant0_color[2],
		s_env.grade.enabled, s_env.grade.tint[0], s_env.grade.tint[1], s_env.grade.tint[2],
		s_env.grade.exposure, s_env.grade.gamma, s_env.grade.contrast, s_env.grade.shadow_lift,
		s_env.rebake.active, s_env.rebake.blend, s_env.rebake.use_collision_rays);
	fprintf(f, "ENV_SOUND|bg=%d|%s|%s|snde=%d|%d|%.3f|%.3f|%.3f|%.3f|rain=%d|%s|%s|wind=%d|%.2f|%.2f|%.2f\n",
		s_env.bg_sound_override, s_env.bg_sound_path, s_env.bg_sound_map,
		s_env.snde_override, s_env.snde_preset, s_env.snde_room_intensity, s_env.snde_decay_time,
		s_env.snde_reflections, s_env.snde_reverb,
		s_env.weather_override, s_env.weather_tag_path, s_env.weather_source_map,
		s_env.wind_override, s_env.wind_dir[0], s_env.wind_dir[1], s_env.wind_vel_max);
	for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
	{
		struct openforge_bake_light const *lt = &s_env.lights[i];
		if (!lt->active) continue;
		fprintf(f, "BAKE_LIGHT|%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.2f|%.2f|%.2f|%d\n",
			lt->type, lt->pos[0], lt->pos[1], lt->pos[2], lt->dir[0], lt->dir[1], lt->dir[2],
			lt->color[0], lt->color[1], lt->color[2], lt->intensity, lt->radius, lt->cone_cos, lt->cast_shadows);
	}
	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
	{
		if (!s_env.ssce[i].active) continue;
		fprintf(f, "SSCE|%.3f|%.3f|%.3f|%s|%s\n",
			s_env.ssce[i].pos[0], s_env.ssce[i].pos[1], s_env.ssce[i].pos[2],
			s_env.ssce[i].tag_path, s_env.ssce[i].source_map);
	}
}

int openforge_env_parse_ofproj_line(char const *line)
{
	ev_ensure_init();
	if (!line)
		return 0;
	if (strncmp(line, "BAKE_LIGHT|", 11) == 0)
	{
		int i;
		for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS; i++)
		{
			if (!s_env.lights[i].active)
			{
				struct openforge_bake_light *lt = &s_env.lights[i];
				if (sscanf(line + 11, "%d|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%f|%d",
					&lt->type, &lt->pos[0], &lt->pos[1], &lt->pos[2], &lt->dir[0], &lt->dir[1], &lt->dir[2],
					&lt->color[0], &lt->color[1], &lt->color[2], &lt->intensity, &lt->radius, &lt->cone_cos, &lt->cast_shadows) >= 13)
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
				if (sscanf(line + 5, "%f|%f|%f|%255[^|\r\n]|%255[^\r\n]",
					&se->pos[0], &se->pos[1], &se->pos[2], se->tag_path, se->source_map) >= 4)
				{
					se->active = 1;
				}
				return 1;
			}
		}
		return 1;
	}
	return 0;
}

/* ---------- Vanilla CE v609 Environment Baking */

static int ev_has_any_bake_work(void)
{
	int i;
	if (s_env.sky_override || s_env.outdoor_override || s_env.indoor_override ||
		s_env.planar_override || s_env.bsp_light_override ||
		s_env.bg_sound_override || s_env.snde_override ||
		s_env.weather_override || s_env.wind_override)
		return 1;
	if (openforge_lightmap_has_edits(&s_env.grade, &s_env.rebake, s_env.lights, OPENFORGE_MAX_BAKE_LIGHTS))
		return 1;
	for (i = 0; i < OPENFORGE_ENV_MAX_SSCE; i++)
		if (s_env.ssce[i].active) return 1;
	return 0;
}

int openforge_env_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path)
{
	uint32_t scnr_foff;
	int32_t bsp_cnt, bspi;
	uint32_t bsp_ref_addr, bsp_arr_foff;
	(void)base_map_path;

	ev_ensure_init();
	if (!out || !out->data || scnr_off + sizeof(struct scenario) > out->size)
		return 0;
	if (!ev_has_any_bake_work())
		return 1;

	openforge_cb_ensure_tag_names_relocated(out, tag_data_offset);
	scnr_foff = tag_data_offset + scnr_off;

	/* 1. Cross-map Sky swap & Fog writes into scenario's referenced 'sky ' tags */
	if (s_env.sky_override && s_env.sky_tag_path[0])
	{
		int32_t sky_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'sky ', s_env.sky_tag_path);
		if (sky_idx < 0)
		{
			sky_idx = openforge_cb_import_donor_tag(
				out, tag_data_offset, scnr_off, 'sky ', s_env.sky_tag_path,
				s_env.sky_source_map[0] ? s_env.sky_source_map : NULL);
		}
		if (sky_idx >= 0)
		{
			uint32_t io = tag_data_offset + 0x28u + (uint32_t)sky_idx * 32u;
			uint32_t s_handle = ev_r32(out->data + io + 0x0Cu);
			uint32_t s_naddr = ev_r32(out->data + io + 0x10u);
			int32_t sref_cnt = ev_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 0u);
			uint32_t sref_addr = ev_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
			if (sref_cnt > 0 && sref_addr >= OF_CE_TAG_BASE)
			{
				uint32_t r0 = tag_data_offset + (sref_addr - OF_CE_TAG_BASE);
				ev_w32(out->data + r0 + 0x00u, 'sky ');
				ev_w32(out->data + r0 + 0x04u, s_naddr);
				ev_w32(out->data + r0 + 0x0Cu, s_handle);
			}
		}
	}

	if (s_env.outdoor_override || s_env.indoor_override)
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
			if (sfoff + sizeof(struct sky) > out->size) continue;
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
				ss_idx = openforge_cb_import_donor_tag(
					out, tag_data_offset, scnr_off, 'ssce', se->tag_path,
					se->source_map[0] ? se->source_map : NULL);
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

	/* 3. Cross-map Ambience ('lsnd') and Weather ('rain') pre-import so handles exist for BSP palettes */
	{
		int32_t bg_lsnd_idx = -1;
		int32_t rain_idx = -1;
		int32_t snde_idx = -1;
		int32_t tag_cnt;

		if (s_env.bg_sound_override && s_env.bg_sound_path[0])
		{
			bg_lsnd_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'lsnd', s_env.bg_sound_path);
			if (bg_lsnd_idx < 0)
				bg_lsnd_idx = openforge_cb_import_donor_tag(out, tag_data_offset, scnr_off, 'lsnd', s_env.bg_sound_path, s_env.bg_sound_map[0] ? s_env.bg_sound_map : NULL);
		}
		if (s_env.weather_override && s_env.weather_tag_path[0])
		{
			rain_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'rain', s_env.weather_tag_path);
			if (rain_idx < 0)
				rain_idx = openforge_cb_import_donor_tag(out, tag_data_offset, scnr_off, 'rain', s_env.weather_tag_path, s_env.weather_source_map[0] ? s_env.weather_source_map : NULL);
		}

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

				/* BSP default lighting */
				if (s_env.bsp_light_override)
				{
					uint32_t dl = root_foff + (uint32_t)offsetof(struct structure_bsp, default_lighting);
					ev_wf32(out->data + dl + 0x00u, s_env.ambient_color[0]);
					ev_wf32(out->data + dl + 0x04u, s_env.ambient_color[1]);
					ev_wf32(out->data + dl + 0x08u, s_env.ambient_color[2]);
					ev_wf32(out->data + dl + 0x10u, s_env.distant0_color[0]);
					ev_wf32(out->data + dl + 0x14u, s_env.distant0_color[1]);
					ev_wf32(out->data + dl + 0x18u, s_env.distant0_color[2]);
					ev_wf32(out->data + dl + 0x58u, s_env.shadow_color[0]);
					ev_wf32(out->data + dl + 0x5Cu, s_env.shadow_color[1]);
					ev_wf32(out->data + dl + 0x60u, s_env.shadow_color[2]);
				}

				/* Planar fog planes */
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

				/* EAX sound_environment ('snde') tuning */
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

				/* Background ambient loop replacement into palette entry 0 */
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

				/* Weather palette entry 0 swap */
				if (rain_idx >= 0)
				{
					int32_t wp_cnt = ev_rs32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 0u);
					uint32_t wp_va = ev_r32(out->data + root_foff + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 4u);
					if (wp_cnt > 0 && wp_va >= bsp_base_va)
					{
						uint32_t p0 = bsp_foff + (wp_va - bsp_base_va);
						uint32_t rio = tag_data_offset + 0x28u + (uint32_t)rain_idx * 32u;
						if (p0 + 0xF0u <= bsp_foff + bsp_size)
						{
							ev_w32(out->data + p0 + 0x20u, 'rain');
							ev_w32(out->data + p0 + 0x24u, ev_r32(out->data + rio + 0x10u));
							ev_w32(out->data + p0 + 0x2Cu, ev_r32(out->data + rio + 0x0Cu));
						}
					}
				}
			}
		}
	}

	/* 4. Lightmap color grading + radiosity rebake into CE BSP lightmap_group */
	return openforge_lightmap_bake_into_ce(
		out,
		tag_data_offset,
		scnr_foff,
		&s_env.grade,
		&s_env.rebake,
		s_env.lights,
		OPENFORGE_MAX_BAKE_LIGHTS);
}
