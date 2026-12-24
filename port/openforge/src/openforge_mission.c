/*
 * OPENFORGE_MISSION.C
 *
 * Campaign Mission Builder, 7-tab [F8] Mission Studio modal,
 * Local-only [B] Cutscene Preview, 3D Trigger/Camera/AI/Dropship wireframes,
 * Multi-BSP Navigation, .ofproj serialization, and Native CE v609 Scenario Baker.
 */

#include "cseries.h"
#include "math/real_math.h"
#include "camera/observer.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "ai/ai_scenario_definitions.h"
#include "cutscene/recorded_animation_definitions.h"
#include "items/weapon_definitions.h"
#include "items/projectile_definitions.h"
#include "game/game_globals.h"
#include "objects/damage_effect_definitions.h"
#include "effects/effect_definitions.h"
#include "openforge_engine.h"
#include "openforge_sections.h"
#include "openforge_map_settings.h"
#include "openforge_stock_index.h"
#include "openforge_ui_panels.h"
#include "openforge_mission.h"
#include "openforge_events.h"
#include "openforge_stock_mission.h"
#include "openforge_hs_gen.h"
#include "openforge_env_studio.h"
#include "openforge_profiles.h"
#include "openforge_cache_builder.h"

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

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers exposed by openforge_cache_builder.c */
#include "openforge_debug.h"
#include "physics/collisions.h"
#include "render/render.h"

extern int32_t openforge_cb_alloc_custom_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t g0,
	uint32_t g1,
	uint32_t g2,
	char const *tag_name,
	uint32_t def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr);
extern int16_t openforge_cb_ensure_palette(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	int32_t tag_idx);
extern int16_t openforge_cb_ensure_palette_ex(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	uint32_t elem_size,
	int32_t tag_idx);
extern void openforge_cb_init_schema_null_refs(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	uint32_t elem_foff);
extern uint32_t openforge_cb_append_element(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t elem_sz);
extern void openforge_cb_replace_block_array(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t count,
	uint32_t elem_sz,
	uint32_t *out_arr_foff);
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);
extern int32_t openforge_cb_clone_tag(
	uint8_t **io_buf,
	uint32_t *io_size,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *source_tag_path,
	char const *new_tag_name,
	uint32_t *out_def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr);

/* 3D wireframe & UI draw helpers */
extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);
extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void draw_quad(rectangle2d *bounds, pixel32 color);
extern void forge_set_status(char const *fmt, ...);
extern boolean render_camera_world_to_screen(
	const struct render_camera *camera,
	const struct render_frustum *frustum,
	const real_point3d *world_point,
	real_point2d *screen_point);

static struct openforge_mission_state s_mission;
static int s_mission_inited = 0;

static int mission_tab_row_count(int tab);

/* Local-only cutscene preview state */
static struct
{
	int active;
	int cutscene_id;
	int point_indices[OPENFORGE_MAX_CAM_POINTS];
	int point_count;
	int seg_idx;
	float seg_elapsed;
	int last_audition_point;
	float pos[3];
	float fwd[3];
	float up[3];
	float fov;
} s_preview;

/* Studio Modal UI state */
static struct
{
	int tab;
	int row;
	int scroll;
	int ai_subtab; /* 0=GENERAL, 1=DIFFICULTY, 2=CREW/REINF */
	int map_subtab; /* 0=LAYERS, 1=TRIG/CAM, 2=AI, 3=SCRIPTS */
	int diff_sel;  /* 0..3 */
	int sel_trig;
	int sel_enc;
	int sel_cam;
	int sel_route;
	int sel_audio;
	int sel_stock_vol;
	int sel_stock_cam;
	int sel_stock_enc;
	int sel_stock_sq;
	int sel_stock_script;
	int sel_stock_rec;
	int actv_pick_open;
	int actv_pick_for_stock;
	int actv_pick_cursor;
	int hs_scroll_line;
	int sel_zst;
	int mode_wpreset;
	int mode_kind_alt; /* 0=MYSTERY_BOX, 1=POWER_SWITCH, 2=JUGGERNOG */
	int mode_door_zone; /* 2 or 3 */
	int snd_source; /* 0=CUSTOM, 1=STOCK */
	int snd_cat;    /* 0=ALL, 1=DLG, 2=MUS, 3=ANN, 4=SFX */
	int sel_stock_snd;
	char hs_preview_buf[32768];
	char hs_diag[256];
	int32_t hs_est_nodes;
	int32_t hs_est_scripts;
	int hs_est_globals;
} s_mui;

/* Phase 8/9/10 Sandbox, Timeline, Link Filter & Chain Test Undo State */
static int s_sandbox_active = 0;
static int s_sandbox_enc = 0;
static int s_sandbox_scr = 0;
static int s_sandbox_vol = 0;
static int s_sandbox_bsps = 1;
static int s_link_filter_mode = 0; /* 0 = SELECTED CHANNEL, 1 = ALL, 2 = OFF */
static int s_timeline_active = 0;
static int s_debug_active = 0;
static int s_hovered_cam_idx = -1;
static struct of_mission_pick s_hover_pick_3d = { 0, -1, 0 };
static struct of_mission_pick s_grab_pick_3d = { 0, -1, 0 };
static struct openforge_mission_state *s_test_undo_snapshot = NULL;
static int s_test_undo_active = 0;
static int s_test_highlight_trig = -1;
static uint32_t s_test_highlight_until_ms = 0;
static int s_ofproj_parse_enc = -1;
static int s_ofproj_parse_sq = -1;
static int s_ofproj_parse_trig = -1;

static void of_mission_diff_sq_name(char const *base, int diff_idx, char *dst, size_t cap)
{
	static char const s_dc[4] = { 'e', 'n', 'h', 'l' };
	if (diff_idx < 0 || diff_idx > 3) diff_idx = 1;
	snprintf(dst, cap, "%.29s_%c", (base && base[0]) ? base : "sq", s_dc[diff_idx]);
}

#define OF_STOCK_ACTV_MAX 128
struct of_actv_choice
{
	char tag_path[256];
	char source_map[256];
};
static struct of_actv_choice s_actv_choices[OF_STOCK_ACTV_MAX];
static int s_actv_choice_count = 0;

/* ---------- endian helpers */

static uint16_t m_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t m_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static float m_rf32(void const *p)
{
	uint32_t u = m_r32(p);
	float v;
	memcpy(&v, &u, sizeof(v));
	return v;
}

static void m_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void m_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void m_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	m_w32(p, u);
}

/* ---------- State Lifecycle */

static void ensure_mission_init(void)
{
	int i, j;
	if (s_mission_inited)
		return;
	s_mission_inited = 1;
	memset(&s_mission, 0, sizeof(s_mission));
	s_mission.scenario_type_override = -1;
	s_mission.test_start_channel = -1;
	s_mission.map_mode = OF_MODE_STANDARD_MP;
	s_mission.wave_count = 10;
	s_mission.endless_mode = 1;
	s_mission.z_start_points = 500;
	s_mission.z_kill_points = 100;
	s_mission.z_wave_bonus = 500;
	s_mission.z_boss_interval = 5;
	s_mui.mode_door_zone = 2;
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			s_mission.encounters[i].squads[j].reinforce_channel = -1;
			s_mission.encounters[i].squads[j].ambient_target_enc = -1;
		}
	}
	if (openforge_stock_mission_get()->captured && openforge_stock_mission_get()->script_count > 0)
		s_mission.script_mode = 1;
	snprintf(s_mission.custom_hsc_path, sizeof(s_mission.custom_hsc_path),
		"OpenForge/projects/mission_custom.hsc");
	openforge_mission_pap_reset_defaults();
}

void openforge_mission_pap_reset_defaults(void)
{
	static struct { char const *base; char const *name; float dmg, mag, rof; float r, g, b; } const s_defs[6] = {
		{ "weapons\\assault rifle\\assault rifle",     "MA5B Overclocked",  2.0f, 2.0f, 1.25f, 0.7f, 0.2f, 1.0f },
		{ "weapons\\pistol\\pistol",                   "M6D Overdrive",     2.0f, 2.0f, 1.20f, 0.3f, 0.8f, 1.0f },
		{ "weapons\\shotgun\\shotgun",                 "M90 Hellfire",      2.0f, 1.5f, 1.25f, 1.0f, 0.4f, 0.2f },
		{ "weapons\\sniper rifle\\sniper rifle",       "SRS99 Railburst",   2.25f,2.0f, 1.30f, 0.4f, 0.9f, 1.0f },
		{ "weapons\\plasma rifle\\plasma rifle",       "T25 Supernova",     2.0f, 1.5f, 1.35f, 0.2f, 0.5f, 1.0f },
		{ "weapons\\rocket launcher\\rocket launcher", "M19 Annihilator",   2.0f, 2.0f, 1.25f, 1.0f, 0.8f, 0.2f }
	};
	int i;
	memset(s_mission.pap_recipes, 0, sizeof(s_mission.pap_recipes));
	for (i = 0; i < 6; i++)
	{
		struct openforge_pap_recipe *r = &s_mission.pap_recipes[i];
		r->active = 1;
		snprintf(r->base_weapon_path, sizeof(r->base_weapon_path), "%s", s_defs[i].base);
		snprintf(r->upgraded_weapon_path, sizeof(r->upgraded_weapon_path), "auto:");
		r->cost = 5000;
		r->damage_mult = s_defs[i].dmg;
		r->mag_mult = s_defs[i].mag;
		r->rof_mult = s_defs[i].rof;
		r->tint_rgb[0] = s_defs[i].r; r->tint_rgb[1] = s_defs[i].g; r->tint_rgb[2] = s_defs[i].b;
		snprintf(r->display_name, sizeof(r->display_name), "%s", s_defs[i].name);
	}
}

int openforge_mission_pap_add(
	char const *base_path,
	char const *upg_path,
	int cost,
	float dmg_mult,
	float mag_mult,
	float rof_mult,
	float const tint_rgb[3],
	char const *display_name)
{
	int i;
	ensure_mission_init();
	if (!base_path || !base_path[0])
		return -1;
	for (i = 0; i < OPENFORGE_MAX_PAP_RECIPES; i++)
	{
		if (s_mission.pap_recipes[i].active &&
			_stricmp(s_mission.pap_recipes[i].base_weapon_path, base_path) == 0)
			break;
	}
	if (i >= OPENFORGE_MAX_PAP_RECIPES)
	{
		for (i = 0; i < OPENFORGE_MAX_PAP_RECIPES; i++)
			if (!s_mission.pap_recipes[i].active) break;
	}
	if (i >= OPENFORGE_MAX_PAP_RECIPES)
		return -1;
	{
		struct openforge_pap_recipe *r = &s_mission.pap_recipes[i];
		memset(r, 0, sizeof(*r));
		r->active = 1;
		snprintf(r->base_weapon_path, sizeof(r->base_weapon_path), "%s", base_path);
		snprintf(r->upgraded_weapon_path, sizeof(r->upgraded_weapon_path), "%s",
			(upg_path && upg_path[0]) ? upg_path : "auto:");
		r->cost = (cost >= 0) ? cost : 0;
		r->damage_mult = (dmg_mult >= 0.25f) ? dmg_mult : 2.0f;
		r->mag_mult = (mag_mult >= 0.25f) ? mag_mult : 2.0f;
		r->rof_mult = (rof_mult >= 0.25f) ? rof_mult : 1.25f;
		if (tint_rgb) { r->tint_rgb[0] = tint_rgb[0]; r->tint_rgb[1] = tint_rgb[1]; r->tint_rgb[2] = tint_rgb[2]; }
		else { r->tint_rgb[0] = 0.7f; r->tint_rgb[1] = 0.2f; r->tint_rgb[2] = 1.0f; }
		snprintf(r->display_name, sizeof(r->display_name), "%s",
			(display_name && display_name[0]) ? display_name : "Pack-a-Punched");
	}
	return i;
}

void openforge_mission_pap_remove(int idx)
{
	ensure_mission_init();
	if (idx >= 0 && idx < OPENFORGE_MAX_PAP_RECIPES)
		memset(&s_mission.pap_recipes[idx], 0, sizeof(s_mission.pap_recipes[idx]));
}

int openforge_mission_pap_count(void)
{
	int i, c = 0;
	ensure_mission_init();
	for (i = 0; i < OPENFORGE_MAX_PAP_RECIPES; i++)
		if (s_mission.pap_recipes[i].active) c++;
	return c;
}

struct openforge_pap_recipe *openforge_mission_pap_get_mut(int idx)
{
	ensure_mission_init();
	if (idx < 0 || idx >= OPENFORGE_MAX_PAP_RECIPES)
		return NULL;
	return &s_mission.pap_recipes[idx];
}

static void mission_clamp_stock_sel(struct of_stock_mission_state const *sm)
{
	if (!sm) return;
	if (sm->vol_count <= 0) s_mui.sel_stock_vol = 0;
	else s_mui.sel_stock_vol = ((s_mui.sel_stock_vol % sm->vol_count) + sm->vol_count) % sm->vol_count;

	if (sm->cam_count <= 0) s_mui.sel_stock_cam = 0;
	else s_mui.sel_stock_cam = ((s_mui.sel_stock_cam % sm->cam_count) + sm->cam_count) % sm->cam_count;

	if (sm->enc_count <= 0)
	{
		s_mui.sel_stock_enc = 0;
		s_mui.sel_stock_sq = 0;
	}
	else
	{
		int sc;
		s_mui.sel_stock_enc = ((s_mui.sel_stock_enc % sm->enc_count) + sm->enc_count) % sm->enc_count;
		sc = sm->encounters[s_mui.sel_stock_enc].squad_count;
		if (sc <= 0) s_mui.sel_stock_sq = 0;
		else s_mui.sel_stock_sq = ((s_mui.sel_stock_sq % sc) + sc) % sc;
	}

	if (sm->script_count <= 0) s_mui.sel_stock_script = 0;
	else s_mui.sel_stock_script = ((s_mui.sel_stock_script % sm->script_count) + sm->script_count) % sm->script_count;

	if (sm->rec_count <= 0) s_mui.sel_stock_rec = 0;
	else s_mui.sel_stock_rec = ((s_mui.sel_stock_rec % sm->rec_count) + sm->rec_count) % sm->rec_count;
}

static void mission_teleport_camera_to(float const pos[3], float yaw, float pitch, int has_angles, int bsp_idx)
{
	if (!pos) return;
	if (bsp_idx >= 0 && forge_sections_available() && bsp_idx < forge_sections_count() &&
		forge_sections_loaded() != bsp_idx)
	{
		forge_map_settings_set_section(bsp_idx);
	}
	if (has_angles)
	{
		g_forge.cam_x = pos[0];
		g_forge.cam_y = pos[1];
		g_forge.cam_z = pos[2];
		g_forge.cam_yaw = yaw;
		g_forge.cam_pitch = pitch;
	}
	else
	{
		g_forge.cam_x = pos[0] - 4.0f;
		g_forge.cam_y = pos[1] - 4.0f;
		g_forge.cam_z = pos[2] + 3.0f;
		g_forge.cam_yaw = 0.785398f;
		g_forge.cam_pitch = -0.35f;
	}
	g_forge.monitor_cam_initialized = 1;
}

struct openforge_mission_state *openforge_mission_get_mut(void)
{
	ensure_mission_init();
	return &s_mission;
}

struct openforge_mission_state const *openforge_mission_get(void)
{
	ensure_mission_init();
	return &s_mission;
}

void openforge_mission_level_reset(void)
{
	s_mission_inited = 0;
	ensure_mission_init();
	openforge_profiles_clear_for_map();
	memset(&s_preview, 0, sizeof(s_preview));
	s_preview.last_audition_point = -1;
	memset(&s_mui, 0, sizeof(s_mui));
	s_mui.mode_door_zone = 2;
	s_timeline_active = 0;
	s_hovered_cam_idx = -1;
	s_test_undo_active = 0;
	s_test_highlight_trig = -1;
	s_test_highlight_until_ms = 0;
	s_ofproj_parse_enc = -1;
	s_ofproj_parse_sq = -1;
	s_ofproj_parse_trig = -1;
}

static void scan_actv_choices(void)
{
	int32_t total, i;
	s_actv_choice_count = 0;
	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}
	total = openforge_stock_index_count();
	for (i = 0; i < total && s_actv_choice_count < OF_STOCK_ACTV_MAX; i++)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(i);
		int dup = 0, k;
		if (!e || e->group_tag != 'actv' || !e->tag_path[0])
			continue;
		for (k = 0; k < s_actv_choice_count; k++)
		{
			if (_stricmp(s_actv_choices[k].tag_path, e->tag_path) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (!dup)
		{
			snprintf(s_actv_choices[s_actv_choice_count].tag_path, 256, "%s", e->tag_path);
			snprintf(s_actv_choices[s_actv_choice_count].source_map, 256, "%s", e->source_file);
			s_actv_choice_count++;
		}
	}
}

static void refresh_hs_preview(void)
{
	ensure_mission_init();
	openforge_hs_generate_source(&s_mission, s_mui.hs_preview_buf, sizeof(s_mui.hs_preview_buf));
	s_mui.hs_diag[0] = '\0';
	if (!openforge_hs_validate_source_safety(
			s_mui.hs_preview_buf,
			&s_mui.hs_est_nodes,
			&s_mui.hs_est_scripts,
			&s_mui.hs_est_globals,
			s_mui.hs_diag,
			sizeof(s_mui.hs_diag)))
	{
		if (!s_mui.hs_diag[0])
			snprintf(s_mui.hs_diag, sizeof(s_mui.hs_diag), "HaloScript check failed");
	}
	else
	{
		snprintf(s_mui.hs_diag, sizeof(s_mui.hs_diag), "OK: %ld scripts, %ld globals, %ld/19001 nodes",
			(long)s_mui.hs_est_scripts, (long)s_mui.hs_est_globals, (long)s_mui.hs_est_nodes);
	}
}

#define OF_STOCK_SND_MAX 1024

static void of_format_leaf_path(char const *path, char *out, size_t out_sz, int max_chars)
{
	size_t len;
	char const *p;
	int sep_count = 0;
	if (!out || out_sz == 0) return;
	out[0] = '\0';
	if (!path || !path[0]) return;
	len = strlen(path);
	if ((int)len <= max_chars || max_chars < 8)
	{
		snprintf(out, out_sz, "%s", path);
		return;
	}
	/* Keep trailing parent\\leaf where possible */
	for (p = path + len; p > path; p--)
	{
		if (p[-1] == '\\' || p[-1] == '/')
		{
			sep_count++;
			if (sep_count == 2 && (int)(len - (size_t)(p - path)) + 3 <= max_chars)
			{
				snprintf(out, out_sz, "...%s", p);
				return;
			}
		}
	}
	snprintf(out, out_sz, "...%s", path + (len - (size_t)(max_chars - 3)));
}
struct of_stock_snd_choice
{
	uint32_t group_tag;
	char tag_path[256];
	char source_map[64];
};
static struct of_stock_snd_choice s_stock_snd[OF_STOCK_SND_MAX];
static int s_stock_snd_count = 0;
static int s_stock_snd_cat = -1;

static int of_str_ci_contains(char const *hay, char const *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0]) return 0;
	nlen = strlen(needle);
	for (; *hay; hay++)
	{
		if (_strnicmp(hay, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static void scan_stock_sound_choices(int cat)
{
	int32_t total, i;
	s_stock_snd_count = 0;
	s_stock_snd_cat = cat;
	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}
	total = openforge_stock_index_count();
	for (i = 0; i < total && s_stock_snd_count < OF_STOCK_SND_MAX; i++)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(i);
		int is_mus, is_dlg, is_ann, dup = 0, k;
		if (!e || (e->group_tag != 'snd!' && e->group_tag != 'lsnd') || !e->tag_path[0])
			continue;
		is_mus = (e->group_tag == 'lsnd') || of_str_ci_contains(e->tag_path, "music") ||
			of_str_ci_contains(e->tag_path, "\\sin\\") || of_str_ci_contains(e->tag_path, "track");
		is_dlg = of_str_ci_contains(e->tag_path, "dialog") || of_str_ci_contains(e->tag_path, "speech") ||
			of_str_ci_contains(e->tag_path, "voice") || of_str_ci_contains(e->tag_path, "cortana") ||
			of_str_ci_contains(e->tag_path, "johnson") || of_str_ci_contains(e->tag_path, "foehammer") ||
			of_str_ci_contains(e->tag_path, "marine") || of_str_ci_contains(e->tag_path, "cov");
		is_ann = of_str_ci_contains(e->tag_path, "announcer") || of_str_ci_contains(e->tag_path, "multiplayer") ||
			of_str_ci_contains(e->tag_path, "slayer") || of_str_ci_contains(e->tag_path, "flag");
		if (cat == 1 && !is_dlg) continue;
		if (cat == 2 && !is_mus) continue;
		if (cat == 3 && !is_ann) continue;
		if (cat == 4 && (is_dlg || is_mus || is_ann)) continue;
		for (k = 0; k < s_stock_snd_count; k++)
		{
			if (s_stock_snd[k].group_tag == e->group_tag &&
				_stricmp(s_stock_snd[k].tag_path, e->tag_path) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (!dup)
		{
			s_stock_snd[s_stock_snd_count].group_tag = e->group_tag;
			snprintf(s_stock_snd[s_stock_snd_count].tag_path, 256, "%s", e->tag_path);
			snprintf(s_stock_snd[s_stock_snd_count].source_map, 64, "%s", e->source_map);
			s_stock_snd_count++;
		}
	}
	if (s_mui.sel_stock_snd >= s_stock_snd_count)
		s_mui.sel_stock_snd = 0;
}

static void ms_snap_spawn_pos(float dist, float yaw_offset_rad, float out_pos[3])
{
	extern struct scenario *global_scenario_try_and_get(void);
	extern boolean game_in_progress(void);
	float yaw = g_forge.cam_yaw + yaw_offset_rad;
	float tx = g_forge.cam_x + cosf(yaw) * dist;
	float ty = g_forge.cam_y + sinf(yaw) * dist;
	float tz = g_forge.cam_z;
	real_point3d ray_pt = { { tx, ty, g_forge.cam_z + 2.0f } };
	real_vector3d ray_vec = { { 0.0f, 0.0f, -40.0f } };
	struct collision_result cr;
	unsigned long cflags = (unsigned long)(
		(1u << _collision_test_front_facing_surfaces_bit) |
		(1u << _collision_test_structure_bit) |
		(1u << _collision_test_objects_bit) |
		(1u << _collision_test_objects_scenery_bit));
	memset(&cr, 0, sizeof(cr));
	if (global_scenario_try_and_get() && game_in_progress() &&
		collision_test_vector(cflags, &ray_pt, &ray_vec, -1, &cr))
		tz = cr.point.z + 0.15f;
	out_pos[0] = tx;
	out_pos[1] = ty;
	out_pos[2] = tz;
}

/* ---------- Quick Authoring Helpers (Place At Monitor Camera) */

static void add_trigger_volume_here(int is_kill)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		if (!s_mission.volumes[i].active)
		{
			struct openforge_trigger_volume_entry *v = &s_mission.volumes[i];
			memset(v, 0, sizeof(*v));
			v->active = 1;
			snprintf(v->name, sizeof(v->name), "%s_%02d", is_kill ? "kill_vol" : "tv", i);
			ms_snap_spawn_pos(6.0f, 0.0f, v->pos);
			v->extents[0] = 6.0f;
			v->extents[1] = 6.0f;
			v->extents[2] = 4.0f;
			v->yaw = g_forge.cam_yaw;
			v->is_kill_volume = is_kill;
			v->damage_per_sec = is_kill ? 999.0f : 0.0f;

			/* Auto-link a matching Trigger on the first empty trigger slot for volume triggers */
			if (!is_kill)
			{
				int t;
				for (t = 0; t < OPENFORGE_MAX_TRIGGERS; t++)
				{
					if (!s_mission.triggers[t].active)
					{
						struct openforge_trigger_entry *tr = &s_mission.triggers[t];
						memset(tr, 0, sizeof(*tr));
						tr->active = 1;
						tr->channel_id = t;
						tr->one_shot = 1;
						tr->enabled = 1;
						tr->cond_type = OF_COND_PLAYER_IN_VOLUME;
						snprintf(tr->name, sizeof(tr->name), "trig_%02d", t);
						snprintf(tr->target_name, sizeof(tr->target_name), "%s", v->name);
						s_mui.sel_trig = t;
						break;
					}
				}
			}
			forge_set_status("Placed %s '%s'", is_kill ? "Kill Volume" : "Trigger Volume", v->name);
			return;
		}
	}
}

static void add_encounter_here(void)
{
	int i;
	char const *default_actv = "characters\\marine_armored\\marine_armored_rifle";
	char const *default_map = "";
	if (s_actv_choice_count == 0)
		scan_actv_choices();
	if (s_actv_choice_count > 0)
	{
		default_actv = s_actv_choices[0].tag_path;
		default_map = s_actv_choices[0].source_map;
	}

	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		if (!s_mission.encounters[i].active)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[i];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "enc_%02d", i);
			e->team_index = 2; /* Covenant enemy default */
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;

			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_alpha");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", default_actv);
			snprintf(e->squads[0].actor_source_map, 256, "%s", default_map);
			e->squads[0].min_count = 3;
			e->squads[0].max_count = 4;
			e->squads[0].initial_state = 2; /* alert */
			e->squads[0].default_state = 8; /* guard */
			{
				int sj;
				for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++)
				{
					e->squads[sj].reinforce_channel = -1;
					e->squads[sj].ambient_target_enc = -1;
				}
			}
			e->squads[0].start_count = 1;
			e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(7.0f, 0.0f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].facing = g_forge.cam_yaw;
			e->squads[0].starts[0].command_list_idx = -1;

			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(10.0f, 0.0f, e->fire_pos[0].pos);
			e->fire_pos[0].group_letter = 0;

			s_mui.sel_enc = i;
			forge_set_status("Added AI Encounter '%s' (sq_alpha)", e->name);
			return;
		}
	}
}

static void add_quick_build_vol_ai_pair(void)
{
	int vi = -1, ei = -1, ti = -1, i;
	char const *default_actv = "characters\\marine_armored\\marine_armored_rifle";
	char const *default_map = "";
	if (s_actv_choice_count == 0) scan_actv_choices();
	if (s_actv_choice_count > 0)
	{
		default_actv = s_actv_choices[0].tag_path;
		default_map = s_actv_choices[0].source_map;
	}
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++) if (!s_mission.volumes[i].active) { vi = i; break; }
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++) if (!s_mission.encounters[i].active) { ei = i; break; }
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++) if (!s_mission.triggers[i].active) { ti = i; break; }
	if (vi < 0 || ei < 0 || ti < 0)
	{
		forge_set_status("Quick Build failed: free volume/encounter/trigger slot required");
		return;
	}
	{
		struct openforge_trigger_volume_entry *v = &s_mission.volumes[vi];
		struct openforge_ai_encounter_entry *e = &s_mission.encounters[ei];
		struct openforge_trigger_entry *tr = &s_mission.triggers[ti];
		int sj;
		memset(v, 0, sizeof(*v));
		v->active = 1;
		snprintf(v->name, sizeof(v->name), "tv_qb_%02d", vi);
		ms_snap_spawn_pos(5.0f, 0.0f, v->pos);
		v->extents[0] = 6.0f; v->extents[1] = 6.0f; v->extents[2] = 4.0f;
		v->yaw = g_forge.cam_yaw;

		memset(e, 0, sizeof(*e));
		e->active = 1;
		snprintf(e->name, sizeof(e->name), "enc_qb_%02d", ei);
		e->team_index = 2;
		e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
		for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++)
		{
			e->squads[sj].reinforce_channel = -1;
			e->squads[sj].ambient_target_enc = -1;
		}
		e->squads[0].active = 1;
		snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_alpha");
		snprintf(e->squads[0].actor_tag_path, 256, "%s", default_actv);
		snprintf(e->squads[0].actor_source_map, 256, "%s", default_map);
		e->squads[0].min_count = 3; e->squads[0].max_count = 4;
		e->squads[0].initial_state = 2; e->squads[0].default_state = 8;
		e->squads[0].start_count = 1;
		e->squads[0].starts[0].active = 1;
		ms_snap_spawn_pos(12.0f, 0.0f, e->squads[0].starts[0].pos);
		e->squads[0].starts[0].facing = g_forge.cam_yaw + 3.14159265f;
		e->squads[0].starts[0].command_list_idx = -1;
		e->fire_pos[0].active = 1;
		ms_snap_spawn_pos(9.5f, 0.0f, e->fire_pos[0].pos);

		memset(tr, 0, sizeof(*tr));
		tr->active = 1;
		tr->channel_id = ti;
		tr->one_shot = 1;
		tr->enabled = 1;
		tr->cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(tr->name, sizeof(tr->name), "trig_qb_%02d", ti);
		snprintf(tr->target_name, sizeof(tr->target_name), "%s", v->name);
		tr->actions[0].active = 1;
		tr->actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", e->name);

		s_mui.sel_trig = ti;
		s_mui.sel_enc = ei;
		forge_set_status("Quick Build: %s -> %s", v->name, e->name);
	}
}

int openforge_mission_add_zombie_station_here(int kind, int cost, int zone_id, int weapon_preset)
{
	int i;
	static char const *const s_knames[OF_ZST_KIND_COUNT] = {
		"bar", "door", "wb", "mbox", "pwr", "jug", "ammo", "pap"
	};
	ensure_mission_init();
	if (kind < 0 || kind >= OF_ZST_KIND_COUNT) kind = OF_ZST_BARRICADE;
	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
	{
		if (!s_mission.z_stations[i].active)
		{
			struct openforge_zombie_station *st = &s_mission.z_stations[i];
			memset(st, 0, sizeof(*st));
			st->active = 1;
			st->kind = kind;
			snprintf(st->name, sizeof(st->name), "z_%s_%02d", s_knames[kind], i);
			ms_snap_spawn_pos(5.5f, 0.0f, st->pos);
			st->yaw = g_forge.cam_yaw;
			st->cost = (cost > 0) ? cost : (kind == OF_ZST_PACK_A_PUNCH ? 5000 : (kind == OF_ZST_BUY_DOOR ? 750 : (kind == OF_ZST_MYSTERY_BOX ? 950 : (kind == OF_ZST_JUGGERNOG ? 2500 : (kind == OF_ZST_WALL_BUY ? 500 : 0)))));
			st->zone_id = (zone_id >= 1 && zone_id <= 3) ? zone_id : 1;
			st->weapon_preset = weapon_preset % 5;
			s_mui.sel_zst = i;
			forge_set_status("Placed Zombie Station '%s'", st->name);
			return i;
		}
	}
	forge_set_status("Zombie Station limit reached");
	return -1;
}

static void of_place_zombie_station_offset(int kind, int cost, int zone_id, int weapon_preset, float dist, float yaw_off)
{
	int idx = openforge_mission_add_zombie_station_here(kind, cost, zone_id, weapon_preset);
	if (idx >= 0)
		ms_snap_spawn_pos(dist, yaw_off, s_mission.z_stations[idx].pos);
}

static void of_pick_zombies_actor(int archetype, int is_boss, char *out_path, size_t path_cap, char *out_map, size_t map_cap)
{
	static char const *const s_p0[3] = { "floodcombat_human", "flood_infection", "grunt" };
	static char const *const s_p0_boss[3] = { "floodcombat_elite", "floodcarrier", "hunter" };
	static char const *const s_p1[3] = { "flood", "flood", "elite" };
	int i, a = archetype % 3;
	char const *k0;
	char const *k1;
	if (a < 0) a = 0;
	k0 = is_boss ? s_p0_boss[a] : s_p0[a];
	k1 = is_boss ? "elite" : s_p1[a];
	if (s_actv_choice_count == 0) scan_actv_choices();
	for (i = 0; i < s_actv_choice_count; i++)
	{
		if (of_str_ci_contains(s_actv_choices[i].tag_path, k0))
		{
			snprintf(out_path, path_cap, "%s", s_actv_choices[i].tag_path);
			snprintf(out_map, map_cap, "%s", s_actv_choices[i].source_map);
			return;
		}
	}
	for (i = 0; i < s_actv_choice_count; i++)
	{
		if (of_str_ci_contains(s_actv_choices[i].tag_path, k1))
		{
			snprintf(out_path, path_cap, "%s", s_actv_choices[i].tag_path);
			snprintf(out_map, map_cap, "%s", s_actv_choices[i].source_map);
			return;
		}
	}
	if (s_actv_choice_count > 0)
	{
		snprintf(out_path, path_cap, "%s", s_actv_choices[0].tag_path);
		snprintf(out_map, map_cap, "%s", s_actv_choices[0].source_map);
	}
	else
	{
		snprintf(out_path, path_cap, "characters\\floodcombat_human\\floodcombat_human assault rifle");
		out_map[0] = '\0';
	}
}

extern long tag_loaded(long group_tag, char const *name);

static int of_mission_try_auto_import_live(
	uint32_t group_tag,
	char const *primary_path,
	char const *opt_source_map)
{
	char const *src_map = NULL;
	int si;
	struct openforge_stock_entry const *e;

	if (!g_forge_session_enabled)
		return 0;

	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}

	if (primary_path && primary_path[0])
	{
		if (tag_loaded((long)group_tag, primary_path) != NONE)
			return 0;
		if (opt_source_map && opt_source_map[0])
		{
			src_map = opt_source_map;
		}
		else
		{
			si = openforge_stock_index_find(group_tag, primary_path);
			e = (si >= 0) ? openforge_stock_index_get(si) : NULL;
			if (e && e->source_file[0])
				src_map = e->source_file;
		}
		if (openforge_events_import_tag_live(group_tag, primary_path, src_map))
			return 1;
	}

	if (group_tag == 'ctrl' || group_tag == 'mach' || group_tag == 'actv')
	{
		int32_t total = openforge_stock_index_count();
		int32_t k;
		for (k = 0; k < total; k++)
		{
			e = openforge_stock_index_get(k);
			if (!e || e->group_tag != group_tag || !e->tag_path[0])
				continue;
			if (tag_loaded((long)group_tag, e->tag_path) != NONE)
				return 0;
			if (openforge_events_import_tag_live(
					group_tag,
					e->tag_path,
					e->source_file[0] ? e->source_file : NULL))
				return 1;
		}
	}
	return 0;
}

void openforge_mission_apply_mode_template(int mode, int spawn_starter_kit)
{
	ensure_mission_init();
	if (mode < 0 || mode >= OF_MODE_COUNT) mode = OF_MODE_STANDARD_MP;
	s_mission.map_mode = mode;
	if (!spawn_starter_kit)
	{
		forge_set_status("Map Mode set to %d", mode);
		return;
	}

	if (mode == OF_MODE_ZOMBIES)
	{
		char actv[256], amap[256], boss_actv[256], boss_map[256];
		int e0 = -1, e1 = -1, e2 = -1, i, sj;
		int team = (s_mission.z_archetype == 2) ? 2 : 3;
		of_pick_zombies_actor(s_mission.z_archetype, 0, actv, sizeof(actv), amap, sizeof(amap));
		of_pick_zombies_actor(s_mission.z_archetype, 1, boss_actv, sizeof(boss_actv), boss_map, sizeof(boss_map));
		if (s_mission.z_start_points <= 0) s_mission.z_start_points = 500;
		if (s_mission.z_kill_points <= 0) s_mission.z_kill_points = 100;
		if (s_mission.z_wave_bonus <= 0) s_mission.z_wave_bonus = 500;
		if (s_mission.z_boss_interval <= 0) s_mission.z_boss_interval = 5;
		s_mission.endless_mode = 1;

		for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
		{
			if (!s_mission.encounters[i].active)
			{
				if (e0 < 0) e0 = i;
				else if (e1 < 0) e1 = i;
				else if (e2 < 0) { e2 = i; break; }
			}
		}
		if (e0 >= 0)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[e0];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "z_horde_zone1");
			e->team_index = team;
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
			for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++) { e->squads[sj].reinforce_channel = -1; e->squads[sj].ambient_target_enc = -1; }
			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_z1");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", actv);
			snprintf(e->squads[0].actor_source_map, 256, "%s", amap);
			e->squads[0].min_count = 4; e->squads[0].max_count = 6;
			e->squads[0].initial_state = 2; e->squads[0].default_state = 2;
			e->squads[0].start_count = 1; e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(14.0f, -0.35f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].command_list_idx = -1;
			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(7.0f, -0.35f, e->fire_pos[0].pos);
		}
		if (e1 >= 0)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[e1];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "z_horde_zone2");
			e->team_index = team;
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
			for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++) { e->squads[sj].reinforce_channel = -1; e->squads[sj].ambient_target_enc = -1; }
			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_z2");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", actv);
			snprintf(e->squads[0].actor_source_map, 256, "%s", amap);
			e->squads[0].min_count = 4; e->squads[0].max_count = 6;
			e->squads[0].initial_state = 2; e->squads[0].default_state = 2;
			e->squads[0].start_count = 1; e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(16.0f, 0.35f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].command_list_idx = -1;
			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(9.0f, 0.35f, e->fire_pos[0].pos);
		}
		if (e2 >= 0)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[e2];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "z_horde_boss");
			e->team_index = team;
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
			for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++) { e->squads[sj].reinforce_channel = -1; e->squads[sj].ambient_target_enc = -1; }
			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_zboss");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", boss_actv);
			snprintf(e->squads[0].actor_source_map, 256, "%s", boss_map);
			e->squads[0].min_count = 2; e->squads[0].max_count = 3;
			e->squads[0].initial_state = 2; e->squads[0].default_state = 2;
			e->squads[0].start_count = 1; e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(18.0f, 0.0f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].command_list_idx = -1;
			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(8.0f, 0.0f, e->fire_pos[0].pos);
		}
		of_place_zombie_station_offset(OF_ZST_BARRICADE, 0, 1, 0, 7.5f, -0.45f);
		of_place_zombie_station_offset(OF_ZST_BARRICADE, 0, 1, 0, 7.5f, 0.45f);
		of_place_zombie_station_offset(OF_ZST_BUY_DOOR, 750, 2, 0, 9.0f, 0.0f);
		of_place_zombie_station_offset(OF_ZST_WALL_BUY, 500, 1, 0, 5.0f, -0.75f);
		of_place_zombie_station_offset(OF_ZST_MYSTERY_BOX, 950, 1, 1, 5.0f, 0.75f);
		of_place_zombie_station_offset(OF_ZST_POWER_SWITCH, 0, 2, 0, 11.5f, -0.60f);
		of_place_zombie_station_offset(OF_ZST_JUGGERNOG, 2500, 2, 0, 11.5f, 0.60f);
		{
			int imported = 0;
			static char const *const s_wb_weap[5] = {
				"weapons\\shotgun\\shotgun",
				"weapons\\sniper rifle\\sniper rifle",
				"weapons\\rocket launcher\\rocket launcher",
				"weapons\\needler\\needler",
				"weapons\\plasma rifle\\plasma rifle"
			};
			int wi;
			imported += of_mission_try_auto_import_live('actv', actv, amap);
			imported += of_mission_try_auto_import_live('actv', boss_actv, boss_map);
			imported += of_mission_try_auto_import_live('ctrl', "levels\\b30\\devices\\interior tech objects\\holo control\\holo control", NULL);
			imported += of_mission_try_auto_import_live('mach', "levels\\b30\\devices\\doors\\door small\\door small", NULL);
			imported += of_mission_try_auto_import_live('scen', "scenery\\h_barricade_large\\h_barricade_large", NULL);
			for (wi = 0; wi < 5; wi++)
				imported += of_mission_try_auto_import_live('weap', s_wb_weap[wi], NULL);
			if (imported > 0)
				forge_set_status("Spawned Zombies Starter Kit (7 stations + 3 zones, auto-imported %d tags from cache)", imported);
			else
				forge_set_status("Spawned Nazi Zombies Starter Arena Kit (7 stations + 3 Horde zones)");
		}
	}
	else if (mode == OF_MODE_FIREFIGHT)
	{
		char cov_a[256], map_a[256], cov_b[256], map_b[256];
		int e0 = -1, e1 = -1, i, sj;
		if (s_mission.wave_count <= 0 || s_mission.wave_count > 20 || s_mission.wave_count == 10) s_mission.wave_count = 5;
		s_mission.endless_mode = 0;
		of_pick_zombies_actor(2, 0, cov_a, sizeof(cov_a), map_a, sizeof(map_a));
		of_pick_zombies_actor(2, 1, cov_b, sizeof(cov_b), map_b, sizeof(map_b));
		for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
		{
			if (!s_mission.encounters[i].active)
			{
				if (e0 < 0) e0 = i;
				else if (e1 < 0) { e1 = i; break; }
			}
		}
		if (e0 >= 0)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[e0];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "ff_squad_alpha");
			e->team_index = 2;
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
			for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++) { e->squads[sj].reinforce_channel = -1; e->squads[sj].ambient_target_enc = -1; }
			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_alpha");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", cov_a);
			snprintf(e->squads[0].actor_source_map, 256, "%s", map_a);
			e->squads[0].min_count = 3; e->squads[0].max_count = 4;
			e->squads[0].initial_state = 2; e->squads[0].default_state = 2;
			e->squads[0].start_count = 1; e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(12.0f, -0.40f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].command_list_idx = -1;
			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(7.0f, -0.40f, e->fire_pos[0].pos);
			s_mui.sel_enc = e0;
		}
		if (e1 >= 0)
		{
			struct openforge_ai_encounter_entry *e = &s_mission.encounters[e1];
			memset(e, 0, sizeof(*e));
			e->active = 1;
			snprintf(e->name, sizeof(e->name), "ff_squad_bravo");
			e->team_index = 2;
			e->bsp_index = forge_sections_available() ? forge_sections_loaded() : 0;
			for (sj = 0; sj < OPENFORGE_MAX_SQUADS_PER_ENC; sj++) { e->squads[sj].reinforce_channel = -1; e->squads[sj].ambient_target_enc = -1; }
			e->squads[0].active = 1;
			snprintf(e->squads[0].name, sizeof(e->squads[0].name), "sq_bravo");
			snprintf(e->squads[0].actor_tag_path, 256, "%s", cov_b);
			snprintf(e->squads[0].actor_source_map, 256, "%s", map_b);
			e->squads[0].min_count = 2; e->squads[0].max_count = 3;
			e->squads[0].initial_state = 2; e->squads[0].default_state = 2;
			e->squads[0].start_count = 1; e->squads[0].starts[0].active = 1;
			ms_snap_spawn_pos(15.0f, 0.40f, e->squads[0].starts[0].pos);
			e->squads[0].starts[0].command_list_idx = -1;
			e->fire_pos[0].active = 1;
			ms_snap_spawn_pos(9.0f, 0.40f, e->fire_pos[0].pos);
		}
		{
			int imported = 0;
			imported += of_mission_try_auto_import_live('actv', cov_a, map_a);
			imported += of_mission_try_auto_import_live('actv', cov_b, map_b);
			if (imported > 0)
				forge_set_status("Applied Firefight Wave Template (2 squads, auto-imported %d tags from cache)", imported);
			else
				forge_set_status("Applied Firefight Wave Template (2 hostile Covenant squads)");
		}
	}
	else if (mode == OF_MODE_CAMPAIGN)
	{
		add_quick_build_vol_ai_pair();
	}
	else
	{
		forge_set_status("Mode set to Standard Multiplayer");
	}
}

void openforge_mission_open_mode_tab(void)
{
	openforge_mission_menu_open();
	s_mui.tab = OPENFORGE_MISSION_TAB_MODE;
	s_mui.row = 0;
	s_mui.scroll = 0;
}

static void add_camera_point_here(void)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		if (!s_mission.cam_points[i].active)
		{
			struct openforge_cam_point_entry *cp = &s_mission.cam_points[i];
			memset(cp, 0, sizeof(*cp));
			cp->active = 1;
			snprintf(cp->name, sizeof(cp->name), "cam_%02d", i + 1);
			cp->pos[0] = g_forge.cam_x;
			cp->pos[1] = g_forge.cam_y;
			cp->pos[2] = g_forge.cam_z;
			cp->yaw = g_forge.cam_yaw;
			cp->pitch = g_forge.cam_pitch;
			cp->roll = 0.0f;
			cp->fov = 70.0f;
			cp->move_ticks = 90;
			cp->linger_ticks = 30;
			cp->cutscene_id = 0;
			cp->audio_clip_idx = -1;
			s_mui.sel_cam = i;
			forge_set_status("Captured Cutscene Camera '%s'", cp->name);
			return;
		}
	}
}

static void add_dropship_waypoint_here(void)
{
	struct openforge_dropship_route *r = &s_mission.routes[s_mui.sel_route];
	if (!r->active)
	{
		memset(r, 0, sizeof(*r));
		r->active = 1;
		snprintf(r->name, sizeof(r->name), "rec_drop_%d", s_mui.sel_route);
		snprintf(r->vehicle_object_name, sizeof(r->vehicle_object_name), "dropship_%d", s_mui.sel_route);
		snprintf(r->seat_name, sizeof(r->seat_name), "passenger");
		r->is_flying = 1;
		r->unload_mode = 0;
		r->max_turn_rate = 1.8f;
		r->delete_at_end = 1;
	}
	if (r->waypoint_count < OPENFORGE_MAX_ROUTE_WAYPOINTS)
	{
		struct openforge_route_waypoint *wp = &r->waypoints[r->waypoint_count++];
		wp->pos[0] = g_forge.cam_x;
		wp->pos[1] = g_forge.cam_y;
		wp->pos[2] = g_forge.cam_z;
		wp->speed = 12.0f;
		wp->hover_seconds = (r->waypoint_count == 2) ? 3.0f : 0.0f;
		wp->unload_here = (r->waypoint_count == 2) ? 1 : 0;
		forge_set_status("Dropship '%s': Added WP %d", r->name, r->waypoint_count);
	}
}

/* ---------- Local-Only [B] Cutscene Preview */

void openforge_mission_preview_toggle(void)
{
	int i;
	ensure_mission_init();
	if (s_preview.active)
	{
		s_preview.active = 0;
		openforge_audio_stop_audition();
		forge_set_status("Cutscene Preview stopped");
		return;
	}
	s_preview.point_count = 0;
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		if (s_mission.cam_points[i].active)
			s_preview.point_indices[s_preview.point_count++] = i;
	}
	if (s_preview.point_count < 1)
	{
		forge_set_status("No Cutscene Camera Points placed ([F8] -> CUTSCENES)");
		return;
	}
	s_preview.active = 1;
	s_preview.seg_idx = 0;
	s_preview.seg_elapsed = 0.0f;
	s_preview.last_audition_point = -1;
	forge_set_status("Local Cutscene Preview (%d cameras) - [B] Stop", s_preview.point_count);
}

int openforge_mission_preview_active(void)
{
	return s_preview.active;
}

void openforge_mission_preview_update(float dt)
{
	struct openforge_cam_point_entry const *a, *b;
	float move_sec, total_sec, t;
	float yaw, pitch;
	int c_idx_a;

	if (!s_preview.active || s_preview.point_count <= 0)
		return;

	c_idx_a = s_preview.point_indices[s_preview.seg_idx];
	a = &s_mission.cam_points[c_idx_a];
	if (s_preview.last_audition_point != c_idx_a)
	{
		s_preview.last_audition_point = c_idx_a;
		if (a->audio_clip_idx >= 0)
			openforge_audio_audition(a->audio_clip_idx);
	}

	b = (s_preview.seg_idx + 1 < s_preview.point_count)
		? &s_mission.cam_points[s_preview.point_indices[s_preview.seg_idx + 1]]
		: a;

	move_sec = (float)(b->move_ticks > 0 ? b->move_ticks : 60) / 30.0f;
	total_sec = move_sec + (float)(b->linger_ticks > 0 ? b->linger_ticks : 0) / 30.0f;
	if (total_sec < 0.25f) total_sec = 0.25f;

	s_preview.seg_elapsed += (dt > 0.0f && dt < 0.25f) ? dt : 0.0166f;
	if (s_preview.seg_elapsed >= total_sec)
	{
		s_preview.seg_elapsed = 0.0f;
		s_preview.seg_idx++;
		if (s_preview.seg_idx >= s_preview.point_count - (s_preview.point_count > 1 ? 1 : 0))
		{
			s_preview.active = 0;
			openforge_audio_stop_audition();
			forge_set_status("Cutscene Preview finished");
			return;
		}
		c_idx_a = s_preview.point_indices[s_preview.seg_idx];
		a = &s_mission.cam_points[c_idx_a];
		b = &s_mission.cam_points[s_preview.point_indices[s_preview.seg_idx + 1]];
	}

	t = (move_sec > 0.01f) ? (s_preview.seg_elapsed / move_sec) : 1.0f;
	if (t < 0.0f) t = 0.0f;
	if (t > 1.0f) t = 1.0f;
	/* Smoothstep interpolation matching camera_set ease */
	t = t * t * (3.0f - 2.0f * t);

	s_preview.pos[0] = a->pos[0] + (b->pos[0] - a->pos[0]) * t;
	s_preview.pos[1] = a->pos[1] + (b->pos[1] - a->pos[1]) * t;
	s_preview.pos[2] = a->pos[2] + (b->pos[2] - a->pos[2]) * t;

	yaw = a->yaw + (b->yaw - a->yaw) * t;
	pitch = a->pitch + (b->pitch - a->pitch) * t;
	s_preview.fov = (a->fov + (b->fov - a->fov) * t) * (3.14159265f / 180.0f);
	if (s_preview.fov < 0.2f || s_preview.fov > 2.5f)
		s_preview.fov = 1.22173f;

	s_preview.fwd[0] = cosf(yaw) * cosf(pitch);
	s_preview.fwd[1] = sinf(yaw) * cosf(pitch);
	s_preview.fwd[2] = sinf(pitch);
	s_preview.up[0] = -cosf(yaw) * sinf(pitch);
	s_preview.up[1] = -sinf(yaw) * sinf(pitch);
	s_preview.up[2] = cosf(pitch);
}

int openforge_mission_preview_override_camera(void *out_observer_result)
{
	struct observer_result *obs = (struct observer_result *)out_observer_result;
	if (!s_preview.active || !obs)
		return 0;
	obs->position.x = s_preview.pos[0];
	obs->position.y = s_preview.pos[1];
	obs->position.z = s_preview.pos[2];
	obs->forward.i = s_preview.fwd[0];
	obs->forward.j = s_preview.fwd[1];
	obs->forward.k = s_preview.fwd[2];
	obs->up.i = s_preview.up[0];
	obs->up.j = s_preview.up[1];
	obs->up.k = s_preview.up[2];
	obs->field_of_view = s_preview.fov;
	return 1;
}

void openforge_mission_preview_draw_overlay(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	char msg[160];
	if (!s_preview.active)
		return;
	/* Classic Halo CE letterbox bars */
	openforge_ui_draw_rect(win_x0, win_y0, win_x1, (short)(win_y0 + 44), 0xF0000000u);
	openforge_ui_draw_rect(win_x0, (short)(win_y1 - 54), win_x1, win_y1, 0xF0000000u);

	snprintf(msg, sizeof(msg), "LOCAL CUTSCENE PREVIEW   CAM %d / %d   T=%.2fs   [B] STOP",
		s_preview.seg_idx + 1, s_preview.point_count, s_preview.seg_elapsed);
	openforge_ui_draw_str_box(1, font_index, win_x0, (short)(win_y1 - 46), win_x1, (short)(win_y1 - 22), 2, msg, 0xFF6EC6FFu);

	/* Track timeline bar */
	{
		float frac = (s_preview.point_count > 1)
			? ((float)s_preview.seg_idx / (float)(s_preview.point_count - 1))
			: 1.0f;
		short bx0 = (short)(win_x0 + 80);
		short bx1 = (short)(win_x1 - 80);
		openforge_ui_draw_rect(bx0, (short)(win_y1 - 18), bx1, (short)(win_y1 - 12), 0xFF102038u);
		openforge_ui_draw_rect(bx0, (short)(win_y1 - 18), (short)(bx0 + (short)((float)(bx1 - bx0) * frac)), (short)(win_y1 - 12), 0xFF2896FFu);
	}
}

/* ---------- 3D Wireframes (Trigger Volumes, Camera Frustums, AI Firing Positions, Dropship Splines) */

/* ---------- Phase 8/9/10 APIs: Sandbox, Chain Test/Undo, .ofsquad, Filtered Links, Timeline, Debug HUD */

int openforge_campaign_sandbox_active(void)
{
	return s_sandbox_active;
}

void openforge_mission_set_campaign_sandbox(int active, int orig_enc, int orig_scr, int orig_vol, int orig_bsps)
{
	s_sandbox_active = active ? 1 : 0;
	s_sandbox_enc = orig_enc;
	s_sandbox_scr = orig_scr;
	s_sandbox_vol = orig_vol;
	s_sandbox_bsps = orig_bsps > 0 ? orig_bsps : 1;
}

void openforge_campaign_sandbox_meta(int *out_enc, int *out_scr, int *out_vol, int *out_bsps)
{
	if (out_enc) *out_enc = s_sandbox_enc;
	if (out_scr) *out_scr = s_sandbox_scr;
	if (out_vol) *out_vol = s_sandbox_vol;
	if (out_bsps) *out_bsps = s_sandbox_bsps;
}

int openforge_mission_selected_channel(void)
{
	ensure_mission_init();
	if (s_mui.sel_trig >= 0 && s_mui.sel_trig < OPENFORGE_MAX_TRIGGERS &&
		s_mission.triggers[s_mui.sel_trig].active)
		return s_mission.triggers[s_mui.sel_trig].channel_id;
	return s_mui.sel_trig;
}

void openforge_mission_subtab_step(int dir)
{
	if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
	{
		s_mui.map_subtab = (s_mui.map_subtab + (dir >= 0 ? 1 : 3)) % 4;
		s_mui.row = 0;
		s_mui.scroll = 0;
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		s_mui.ai_subtab = (s_mui.ai_subtab + (dir >= 0 ? 1 : 2)) % 3;
		s_mui.row = 0;
		s_mui.scroll = 0;
	}
}

void openforge_mission_set_tab(int tab_idx)
{
	ensure_mission_init();
	if (tab_idx < 0 || tab_idx >= OPENFORGE_MISSION_TAB_COUNT)
		return;
	s_mui.tab = tab_idx;
	s_mui.row = 0;
	s_mui.scroll = 0;
	s_mui.actv_pick_open = 0;
	s_mui.actv_pick_for_stock = 0;
	if (s_mui.tab == OPENFORGE_MISSION_TAB_HALOSCRIPT)
		refresh_hs_preview();
}

void openforge_mission_set_subtab(int sub_idx)
{
	ensure_mission_init();
	if (s_mui.actv_pick_open)
		return;
	if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
	{
		if (sub_idx >= 0 && sub_idx < 4)
		{
			s_mui.map_subtab = sub_idx;
			s_mui.row = 0;
			s_mui.scroll = 0;
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		if (sub_idx >= 0 && sub_idx < 3)
		{
			s_mui.ai_subtab = sub_idx;
			s_mui.row = 0;
			s_mui.scroll = 0;
		}
	}
}

void openforge_mission_hover_row(int row_idx)
{
	ensure_mission_init();
	if (s_mui.actv_pick_open)
	{
		if (row_idx >= 0 && row_idx < s_actv_choice_count)
			s_mui.actv_pick_cursor = row_idx;
	}
	else
	{
		int max_r = mission_tab_row_count(s_mui.tab);
		if (row_idx >= 0 && row_idx < max_r)
			s_mui.row = row_idx;
	}
}

void openforge_mission_click_row(int row_idx, int is_left_half)
{
	ensure_mission_init();
	if (s_mui.actv_pick_open)
	{
		if (row_idx >= 0 && row_idx < s_actv_choice_count)
		{
			s_mui.actv_pick_cursor = row_idx;
			openforge_mission_input(0, 0, 0, 0, 0, 0, 1, 0);
		}
		return;
	}
	else
	{
		int max_r = mission_tab_row_count(s_mui.tab);
		if (row_idx < 0 || row_idx >= max_r)
			return;
		s_mui.row = row_idx;
		openforge_mission_input(0, 0, is_left_half ? 1 : 0, 0, 0, 0, is_left_half ? 0 : 1, 0);
	}
}

void openforge_mission_test_active_trigger(void)
{
	struct openforge_trigger_entry const *tr;
	int ai, launched = 0;
	char summary[128] = "";

	ensure_mission_init();
	if (s_mui.sel_trig < 0 || s_mui.sel_trig >= OPENFORGE_MAX_TRIGGERS)
		return;
	tr = &s_mission.triggers[s_mui.sel_trig];
	if (!tr->active)
	{
		forge_set_status("Trigger #%02d is empty - place or configure it first", s_mui.sel_trig);
		return;
	}
	if (!s_test_undo_snapshot)
		s_test_undo_snapshot = (struct openforge_mission_state *)calloc(1, sizeof(*s_test_undo_snapshot));
	if (s_test_undo_snapshot && !s_test_undo_active)
		*s_test_undo_snapshot = s_mission;
	s_test_undo_active = 1;
	s_test_highlight_trig = s_mui.sel_trig;
	s_test_highlight_until_ms = (uint32_t)GetTickCount() + 4500u;

	for (ai = 0; ai < OPENFORGE_MAX_TRIG_ACTIONS; ai++)
	{
		struct openforge_trigger_action const *act = &tr->actions[ai];
		if (!act->active) continue;
		launched++;
		if (act->action_type == OF_ACT_PLAY_VOICE_LINE || act->action_type == OF_ACT_PLAY_MUSIC)
		{
			int cidx = openforge_audio_find_by_name(act->arg1);
			if (cidx >= 0) openforge_audio_audition(cidx);
		}
		else if (act->action_type == OF_ACT_PLAY_CUTSCENE && !s_preview.active)
		{
			openforge_mission_preview_toggle();
		}
		if (!summary[0])
			snprintf(summary, sizeof(summary), "%s", act->arg1[0] ? act->arg1 : tr->name);
	}
	forge_set_status("[T] Simulating '%s' CH:%02d (%d action%s: %s) - [U] Undo",
		tr->name, tr->channel_id, launched, launched == 1 ? "" : "s", summary[0] ? summary : "ready");
}

void openforge_mission_undo_trigger_test(void)
{
	ensure_mission_init();
	openforge_audio_stop_audition();
	if (s_preview.active)
		openforge_mission_preview_toggle();
	s_test_highlight_trig = -1;
	s_test_highlight_until_ms = 0;
	if (s_test_undo_active && s_test_undo_snapshot)
	{
		s_mission = *s_test_undo_snapshot;
		s_test_undo_active = 0;
		forge_set_status("[U] Reverted Trigger Chain Test state");
	}
	else
	{
		forge_set_status("[U] Cleared trigger test preview");
	}
}

int openforge_mission_save_squad_template(int enc_idx, int sq_idx, char const *name)
{
	char path[512];
	FILE *f;
	struct openforge_ai_squad_entry const *sq;
	int d;

	ensure_mission_init();
	if (enc_idx < 0 || enc_idx >= OPENFORGE_MAX_ENCOUNTERS ||
		sq_idx < 0 || sq_idx >= OPENFORGE_MAX_SQUADS_PER_ENC ||
		!name || !name[0])
		return 0;
	sq = &s_mission.encounters[enc_idx].squads[sq_idx];
	if (!sq->active)
		return 0;

	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/squad_templates", NULL);
	snprintf(path, sizeof(path), "OpenForge/squad_templates/%s.ofsquad", name);
	f = fopen(path, "w");
	if (!f)
		return 0;

	fprintf(f, "SQ_TPL|%s|%s|%s|%d|%d|%d|%d|%d|%d|%d|%d|%d|%s\n",
		sq->name, sq->actor_tag_path, sq->actor_source_map,
		sq->min_count, sq->max_count, sq->initial_state, sq->default_state,
		sq->reinforce_threshold, sq->reinforce_channel,
		sq->ambient_target_enc, sq->ambient_sight_disabled,
		sq->vehicle_crewed, sq->crew_vehicle_name);
	for (d = 0; d < OF_DIFF_COUNT; d++)
	{
		fprintf(f, "SQ_DIFF|%d|%d|%d|%s|%s|%s|%s\n",
			d, sq->diff[d].enabled, sq->diff[d].count,
			sq->diff[d].actor_tag_path, sq->diff[d].actor_source_map,
			sq->diff[d].vehicle_tag_path, sq->diff[d].vehicle_seat);
	}
	fclose(f);
	forge_set_status("Saved squad template '%s.ofsquad'", name);
	return 1;
}

int openforge_mission_load_squad_template(int enc_idx, int sq_idx, char const *name)
{
	char path[512];
	char line[1024];
	FILE *f;
	struct openforge_ai_squad_entry *sq;

	ensure_mission_init();
	if (enc_idx < 0 || enc_idx >= OPENFORGE_MAX_ENCOUNTERS ||
		sq_idx < 0 || sq_idx >= OPENFORGE_MAX_SQUADS_PER_ENC ||
		!name || !name[0])
		return 0;

	snprintf(path, sizeof(path), "OpenForge/squad_templates/%s.ofsquad", name);
	f = fopen(path, "r");
	if (!f)
	{
		forge_set_status("Template not found: %s", path);
		return 0;
	}
	sq = &s_mission.encounters[enc_idx].squads[sq_idx];
	sq->active = 1;
	while (fgets(line, sizeof(line), f))
	{
		size_t ln = strlen(line);
		while (ln > 0 && (line[ln - 1] == '\r' || line[ln - 1] == '\n')) line[--ln] = '\0';
		if (strncmp(line, "SQ_TPL|", 7) == 0)
		{
			char *p = line + 7, *tok[16];
			int n = 0;
			while (n < 16 && p)
			{
				tok[n++] = p;
				p = strchr(p, '|');
				if (p) *p++ = '\0';
			}
			if (n >= 13)
			{
				snprintf(sq->name, sizeof(sq->name), "%s", tok[0]);
				snprintf(sq->actor_tag_path, sizeof(sq->actor_tag_path), "%s", tok[1]);
				snprintf(sq->actor_source_map, sizeof(sq->actor_source_map), "%s", tok[2]);
				sq->min_count = atoi(tok[3]);
				sq->max_count = atoi(tok[4]);
				sq->initial_state = atoi(tok[5]);
				sq->default_state = atoi(tok[6]);
				sq->reinforce_threshold = atoi(tok[7]);
				sq->reinforce_channel = atoi(tok[8]);
				sq->ambient_target_enc = atoi(tok[9]);
				sq->ambient_sight_disabled = atoi(tok[10]);
				sq->vehicle_crewed = atoi(tok[11]);
				snprintf(sq->crew_vehicle_name, sizeof(sq->crew_vehicle_name), "%s", tok[12]);
			}
		}
		else if (strncmp(line, "SQ_DIFF|", 8) == 0)
		{
			char *p = line + 8, *tok[8];
			int n = 0;
			while (n < 8 && p)
			{
				tok[n++] = p;
				p = strchr(p, '|');
				if (p) *p++ = '\0';
			}
			if (n >= 7)
			{
				int d = atoi(tok[0]);
				if (d >= 0 && d < OF_DIFF_COUNT)
				{
					sq->diff[d].enabled = atoi(tok[1]);
					sq->diff[d].count = atoi(tok[2]);
					snprintf(sq->diff[d].actor_tag_path, sizeof(sq->diff[d].actor_tag_path), "%s", tok[3]);
					snprintf(sq->diff[d].actor_source_map, sizeof(sq->diff[d].actor_source_map), "%s", tok[4]);
					snprintf(sq->diff[d].vehicle_tag_path, sizeof(sq->diff[d].vehicle_tag_path), "%s", tok[5]);
					snprintf(sq->diff[d].vehicle_seat, sizeof(sq->diff[d].vehicle_seat), "%s", tok[6]);
				}
			}
		}
	}
	fclose(f);
	s_mission.encounters[enc_idx].active = 1;
	forge_set_status("Loaded squad template '%s.ofsquad'", name);
	return 1;
}

void openforge_mission_cycle_link_filter(void)
{
	static char const *const s_lnm[3] = { "SELECTED CH", "ALL CHANNELS", "OFF" };
	s_link_filter_mode = (s_link_filter_mode + 1) % 3;
	forge_set_status("[L] Channel Links: %s", s_lnm[s_link_filter_mode]);
}

int openforge_mission_link_filter_mode(void)
{
	return s_link_filter_mode;
}

static void of_trigger_vol_corners(struct openforge_trigger_volume_entry const *v, float c[8][3])
{
	float cy = cosf(v->yaw), sy = sinf(v->yaw);
	int j;
	for (j = 0; j < 8; j++)
	{
		float lx = ((j & 1) ? 0.5f : -0.5f) * v->extents[0];
		float ly = ((j & 2) ? 0.5f : -0.5f) * v->extents[1];
		float lz = ((j & 4) ? 0.5f : -0.5f) * v->extents[2];
		c[j][0] = v->pos[0] + lx * cy - ly * sy;
		c[j][1] = v->pos[1] + lx * sy + ly * cy;
		c[j][2] = v->pos[2] + lz;
	}
}

static int of_picks_equal(struct of_mission_pick const *a, struct of_mission_pick const *b)
{
	if (!a || !b) return 0;
	if (a->kind == OF_MPICK_NONE || a->kind != b->kind) return 0;
	if (a->index != b->index) return 0;
	if ((a->kind == OF_MPICK_WAYPOINT || a->kind == OF_MPICK_AI_START ||
		a->kind == OF_MPICK_AI_FIRE_POS || a->kind == OF_MPICK_STOCK_AI_SPAWN ||
		a->kind == OF_MPICK_STOCK_FIRE_POS) && a->sub != b->sub)
		return 0;
	return 1;
}

static int of_ray_point_hit(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	float const pt[3],
	float radius,
	float *out_t)
{
	float vx = pt[0] - ray_org[0];
	float vy = pt[1] - ray_org[1];
	float vz = pt[2] - ray_org[2];
	float proj = vx * ray_dir[0] + vy * ray_dir[1] + vz * ray_dir[2];
	float d2;
	if (proj < 0.35f || proj > max_dist) return 0;
	d2 = (vx * vx + vy * vy + vz * vz) - proj * proj;
	if (d2 > radius * radius) return 0;
	*out_t = proj;
	return 1;
}

static int of_ray_segment_hit(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	float const p0[3],
	float const p1[3],
	float radius,
	float *out_t,
	float out_hit[3])
{
	float ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
	float wx = ray_org[0] - p0[0], wy = ray_org[1] - p0[1], wz = ray_org[2] - p0[2];
	float a = 1.0f; /* ray_dir normalized */
	float b = ray_dir[0] * ux + ray_dir[1] * uy + ray_dir[2] * uz;
	float c = ux * ux + uy * uy + uz * uz;
	float d = ray_dir[0] * wx + ray_dir[1] * wy + ray_dir[2] * wz;
	float e = ux * wx + uy * wy + uz * wz;
	float denom = a * c - b * b;
	float sN, sD = denom, tN, tD = denom;
	float sc, tc, dx, dy, dz, dist2;

	if (denom < 1e-6f)
	{
		sN = 0.0f; sD = 1.0f;
		tN = e; tD = c;
	}
	else
	{
		sN = b * e - c * d;
		tN = a * e - b * d;
		if (sN < 0.0f) { sN = 0.0f; tN = e; tD = c; }
	}
	if (tN < 0.0f)
	{
		tN = 0.0f;
		if (-d < 0.0f) sN = 0.0f;
		else { sN = -d; sD = a; }
	}
	else if (tN > tD)
	{
		tN = tD;
		if ((-d + b) < 0.0f) sN = 0.0f;
		else { sN = (-d + b); sD = a; }
	}
	sc = (fabsf(sN) < 1e-6f) ? 0.0f : (sN / sD);
	tc = (fabsf(tN) < 1e-6f) ? 0.0f : (tN / tD);
	if (sc < 0.35f || sc > max_dist) return 0;
	if (tc < 0.0f) tc = 0.0f;
	if (tc > 1.0f) tc = 1.0f;

	dx = (ray_org[0] + ray_dir[0] * sc) - (p0[0] + ux * tc);
	dy = (ray_org[1] + ray_dir[1] * sc) - (p0[1] + uy * tc);
	dz = (ray_org[2] + ray_dir[2] * sc) - (p0[2] + uz * tc);
	dist2 = dx * dx + dy * dy + dz * dz;
	if (dist2 > radius * radius) return 0;

	*out_t = sc;
	if (out_hit)
	{
		out_hit[0] = p0[0] + ux * tc;
		out_hit[1] = p0[1] + uy * tc;
		out_hit[2] = p0[2] + uz * tc;
	}
	return 1;
}

int openforge_mission_pick_3d(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	struct of_mission_pick *out_pick,
	float out_hit_pos[3])
{
	static int const k_edges[12][2] = {
		{0,1}, {1,3}, {3,2}, {2,0},
		{4,5}, {5,7}, {7,6}, {6,4},
		{0,4}, {1,5}, {2,6}, {3,7}
	};
	struct of_mission_pick best = { OF_MPICK_NONE, -1, 0 };
	float best_t = max_dist;
	float best_hit[3] = { 0.0f, 0.0f, 0.0f };
	int i, j;

	ensure_mission_init();
	if (out_pick) memset(out_pick, 0, sizeof(*out_pick));
	if (!ray_org || !ray_dir) return 0;

	/* 1. Trigger & Kill Volumes (center handle diamond + all 12 wireframe OBB edges) */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		struct of_mission_pick cand = { OF_MPICK_TRIG_VOL, i, 0 };
		float c[8][3], t = 0.0f, hp[3];
		int ei;
		if (!v->active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
		if (of_ray_point_hit(ray_org, ray_dir, best_t, v->pos, 0.65f, &t))
		{
			best_t = t; best = cand;
			best_hit[0] = v->pos[0]; best_hit[1] = v->pos[1]; best_hit[2] = v->pos[2];
		}
		of_trigger_vol_corners(v, c);
		for (ei = 0; ei < 12; ei++)
		{
			if (of_ray_segment_hit(ray_org, ray_dir, best_t, c[k_edges[ei][0]], c[k_edges[ei][1]], 0.45f, &t, hp))
			{
				best_t = t; best = cand;
				best_hit[0] = hp[0]; best_hit[1] = hp[1]; best_hit[2] = hp[2];
			}
		}
	}

	/* 2. Cutscene Camera Points */
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
		struct of_mission_pick cand = { OF_MPICK_CAM_POINT, i, 0 };
		float t = 0.0f;
		if (!cp->active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
		if (of_ray_point_hit(ray_org, ray_dir, best_t, cp->pos, 0.65f, &t))
		{
			best_t = t; best = cand;
			best_hit[0] = cp->pos[0]; best_hit[1] = cp->pos[1]; best_hit[2] = cp->pos[2];
		}
	}

	/* 3. Cutscene Flags */
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
	{
		struct openforge_cutscene_flag_entry const *fl = &s_mission.flags[i];
		struct of_mission_pick cand = { OF_MPICK_CUTSCENE_FLAG, i, 0 };
		float t = 0.0f;
		if (!fl->active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
		if (of_ray_point_hit(ray_org, ray_dir, best_t, fl->pos, 0.55f, &t))
		{
			best_t = t; best = cand;
			best_hit[0] = fl->pos[0]; best_hit[1] = fl->pos[1]; best_hit[2] = fl->pos[2];
		}
	}

	/* 4. Dropship / Ground Route Waypoints */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		if (!r->active) continue;
		for (j = 0; j < r->waypoint_count; j++)
		{
			struct of_mission_pick cand = { OF_MPICK_WAYPOINT, i, j };
			float t = 0.0f;
			if (of_picks_equal(&cand, &s_grab_pick_3d)) continue;
			if (of_ray_point_hit(ray_org, ray_dir, best_t, r->waypoints[j].pos, 0.50f, &t))
			{
				best_t = t; best = cand;
				best_hit[0] = r->waypoints[j].pos[0];
				best_hit[1] = r->waypoints[j].pos[1];
				best_hit[2] = r->waypoints[j].pos[2];
			}
		}
	}

	/* 5. Custom AI Starting Locations, Firing Positions & Zombie Mode Stations */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		int s, k;
		if (!e->active) continue;
		for (s = 0; s < OPENFORGE_MAX_SQUADS_PER_ENC; s++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[s];
			if (!sq->active) continue;
			for (k = 0; k < sq->start_count && k < OPENFORGE_MAX_START_LOCS; k++)
			{
				struct of_mission_pick cand = { OF_MPICK_AI_START, i, (s << 16) | k };
				float t = 0.0f;
				if (!sq->starts[k].active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
				if (of_ray_point_hit(ray_org, ray_dir, best_t, sq->starts[k].pos, 0.70f, &t))
				{
					best_t = t; best = cand;
					best_hit[0] = sq->starts[k].pos[0];
					best_hit[1] = sq->starts[k].pos[1];
					best_hit[2] = sq->starts[k].pos[2];
				}
			}
		}
		for (k = 0; k < OPENFORGE_MAX_FIRE_POS; k++)
		{
			struct of_mission_pick cand = { OF_MPICK_AI_FIRE_POS, i, k };
			float t = 0.0f;
			if (!e->fire_pos[k].active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
			if (of_ray_point_hit(ray_org, ray_dir, best_t, e->fire_pos[k].pos, 0.65f, &t))
			{
				best_t = t; best = cand;
				best_hit[0] = e->fire_pos[k].pos[0];
				best_hit[1] = e->fire_pos[k].pos[1];
				best_hit[2] = e->fire_pos[k].pos[2];
			}
		}
	}
	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[i];
		struct of_mission_pick cand = { OF_MPICK_ZOMBIE_STATION, i, 0 };
		float t = 0.0f;
		if (!st->active || of_picks_equal(&cand, &s_grab_pick_3d)) continue;
		if (of_ray_point_hit(ray_org, ray_dir, best_t, st->pos, 0.75f, &t))
		{
			best_t = t; best = cand;
			best_hit[0] = st->pos[0];
			best_hit[1] = st->pos[1];
			best_hit[2] = st->pos[2];
		}
	}

	{
		struct of_mission_pick sp;
		float shit[3] = { 0.0f, 0.0f, 0.0f };
		if (openforge_stock_mission_pick_3d(ray_org, ray_dir, best_t, s_mui.sel_stock_enc, &sp, shit) &&
			!of_picks_equal(&sp, &s_grab_pick_3d))
		{
			best = sp;
			best_hit[0] = shit[0];
			best_hit[1] = shit[1];
			best_hit[2] = shit[2];
		}
	}

	s_hovered_cam_idx = (best.kind == OF_MPICK_CAM_POINT) ? best.index : -1;
	if (out_pick) *out_pick = best;
	if (out_hit_pos)
	{
		out_hit_pos[0] = best_hit[0];
		out_hit_pos[1] = best_hit[1];
		out_hit_pos[2] = best_hit[2];
	}
	return best.kind != OF_MPICK_NONE;
}

void openforge_mission_set_hover_grab_3d(struct of_mission_pick const *hover, struct of_mission_pick const *grab)
{
	if (hover) s_hover_pick_3d = *hover;
	else memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
	if (grab) s_grab_pick_3d = *grab;
	else memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
	s_hovered_cam_idx = (s_hover_pick_3d.kind == OF_MPICK_CAM_POINT) ? s_hover_pick_3d.index : -1;
}

void openforge_mission_describe_pick(struct of_mission_pick const *pick, char *buf, size_t buf_sz)
{
	if (!buf || buf_sz == 0) return;
	buf[0] = '\0';
	if (!pick) return;
	ensure_mission_init();
	if (pick->kind >= OF_MPICK_STOCK_TRIG_VOL)
	{
		openforge_stock_mission_describe_pick(pick, buf, buf_sz);
		return;
	}
	if (pick->kind == OF_MPICK_TRIG_VOL && pick->index >= 0 && pick->index < OPENFORGE_MAX_TRIG_VOLUMES &&
		s_mission.volumes[pick->index].active)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[pick->index];
		snprintf(buf, buf_sz, "%s %s (%.1fx%.1fx%.1fm)",
			v->is_kill_volume ? "KILL ZONE" : "TRIGGER ZONE",
			v->name, v->extents[0], v->extents[1], v->extents[2]);
	}
	else if (pick->kind == OF_MPICK_CAM_POINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_CAM_POINTS &&
		s_mission.cam_points[pick->index].active)
	{
		snprintf(buf, buf_sz, "CUTSCENE CAM #%02d (%s)",
			pick->index + 1, s_mission.cam_points[pick->index].name);
	}
	else if (pick->kind == OF_MPICK_CUTSCENE_FLAG && pick->index >= 0 && pick->index < OPENFORGE_MAX_CUTSCENE_FLAGS &&
		s_mission.flags[pick->index].active)
	{
		snprintf(buf, buf_sz, "CUTSCENE FLAG %s", s_mission.flags[pick->index].name);
	}
	else if (pick->kind == OF_MPICK_WAYPOINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_DROPSHIP_ROUTES &&
		s_mission.routes[pick->index].active && pick->sub >= 0 && pick->sub < s_mission.routes[pick->index].waypoint_count)
	{
		snprintf(buf, buf_sz, "%s ROUTE #%d WP %d",
			s_mission.routes[pick->index].is_flying ? "DROPSHIP" : "GROUND",
			pick->index + 1, pick->sub + 1);
	}
	else if (pick->kind == OF_MPICK_AI_START && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active)
	{
		int sqi = (int)(((uint32_t)pick->sub >> 16) & 0xFFFFu);
		int sli = pick->sub & 0xFFFF;
		snprintf(buf, buf_sz, "AI START %s/%s #%d",
			s_mission.encounters[pick->index].name,
			(sqi >= 0 && sqi < OPENFORGE_MAX_SQUADS_PER_ENC) ? s_mission.encounters[pick->index].squads[sqi].name : "sq",
			sli + 1);
	}
	else if (pick->kind == OF_MPICK_AI_FIRE_POS && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active)
	{
		snprintf(buf, buf_sz, "AI FIRE POS %s #%d", s_mission.encounters[pick->index].name, pick->sub + 1);
	}
	else if (pick->kind == OF_MPICK_ZOMBIE_STATION && pick->index >= 0 && pick->index < OPENFORGE_MAX_ZOMBIE_STATIONS &&
		s_mission.z_stations[pick->index].active)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[pick->index];
		snprintf(buf, buf_sz, "ZOMBIE %s (%d PTS)", st->name, st->cost);
	}
}

int openforge_mission_get_pick_transform(
	struct of_mission_pick const *pick,
	float out_pos[3],
	float *out_yaw,
	float *out_pitch,
	float out_extents[3])
{
	ensure_mission_init();
	if (!pick || pick->kind == OF_MPICK_NONE) return 0;
	if (pick->kind >= OF_MPICK_STOCK_TRIG_VOL)
		return openforge_stock_mission_get_pick_transform(pick, out_pos, out_yaw, out_pitch, out_extents);
	if (pick->kind == OF_MPICK_TRIG_VOL && pick->index >= 0 && pick->index < OPENFORGE_MAX_TRIG_VOLUMES &&
		s_mission.volumes[pick->index].active)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[pick->index];
		if (out_pos) { out_pos[0] = v->pos[0]; out_pos[1] = v->pos[1]; out_pos[2] = v->pos[2]; }
		if (out_yaw) *out_yaw = v->yaw;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) { out_extents[0] = v->extents[0]; out_extents[1] = v->extents[1]; out_extents[2] = v->extents[2]; }
		return 1;
	}
	if (pick->kind == OF_MPICK_CAM_POINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_CAM_POINTS &&
		s_mission.cam_points[pick->index].active)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[pick->index];
		if (out_pos) { out_pos[0] = cp->pos[0]; out_pos[1] = cp->pos[1]; out_pos[2] = cp->pos[2]; }
		if (out_yaw) *out_yaw = cp->yaw;
		if (out_pitch) *out_pitch = cp->pitch;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
		return 1;
	}
	if (pick->kind == OF_MPICK_CUTSCENE_FLAG && pick->index >= 0 && pick->index < OPENFORGE_MAX_CUTSCENE_FLAGS &&
		s_mission.flags[pick->index].active)
	{
		struct openforge_cutscene_flag_entry const *fl = &s_mission.flags[pick->index];
		if (out_pos) { out_pos[0] = fl->pos[0]; out_pos[1] = fl->pos[1]; out_pos[2] = fl->pos[2]; }
		if (out_yaw) *out_yaw = fl->yaw;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
		return 1;
	}
	if (pick->kind == OF_MPICK_WAYPOINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_DROPSHIP_ROUTES &&
		s_mission.routes[pick->index].active && pick->sub >= 0 && pick->sub < s_mission.routes[pick->index].waypoint_count)
	{
		struct openforge_route_waypoint const *wp = &s_mission.routes[pick->index].waypoints[pick->sub];
		if (out_pos) { out_pos[0] = wp->pos[0]; out_pos[1] = wp->pos[1]; out_pos[2] = wp->pos[2]; }
		if (out_yaw) *out_yaw = 0.0f;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
		return 1;
	}
	if (pick->kind == OF_MPICK_AI_START && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active)
	{
		int sqi = (int)(((uint32_t)pick->sub >> 16) & 0xFFFFu);
		int sli = pick->sub & 0xFFFF;
		if (sqi >= 0 && sqi < OPENFORGE_MAX_SQUADS_PER_ENC && sli >= 0 && sli < OPENFORGE_MAX_START_LOCS &&
			s_mission.encounters[pick->index].squads[sqi].active &&
			s_mission.encounters[pick->index].squads[sqi].starts[sli].active)
		{
			struct openforge_ai_start_loc const *sl = &s_mission.encounters[pick->index].squads[sqi].starts[sli];
			if (out_pos) { out_pos[0] = sl->pos[0]; out_pos[1] = sl->pos[1]; out_pos[2] = sl->pos[2]; }
			if (out_yaw) *out_yaw = sl->facing;
			if (out_pitch) *out_pitch = 0.0f;
			if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.6f; }
			return 1;
		}
	}
	if (pick->kind == OF_MPICK_AI_FIRE_POS && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active && pick->sub >= 0 && pick->sub < OPENFORGE_MAX_FIRE_POS &&
		s_mission.encounters[pick->index].fire_pos[pick->sub].active)
	{
		struct openforge_ai_fire_pos const *fp = &s_mission.encounters[pick->index].fire_pos[pick->sub];
		if (out_pos) { out_pos[0] = fp->pos[0]; out_pos[1] = fp->pos[1]; out_pos[2] = fp->pos[2]; }
		if (out_yaw) *out_yaw = 0.0f;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
		return 1;
	}
	if (pick->kind == OF_MPICK_ZOMBIE_STATION && pick->index >= 0 && pick->index < OPENFORGE_MAX_ZOMBIE_STATIONS &&
		s_mission.z_stations[pick->index].active)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[pick->index];
		if (out_pos) { out_pos[0] = st->pos[0]; out_pos[1] = st->pos[1]; out_pos[2] = st->pos[2]; }
		if (out_yaw) *out_yaw = st->yaw;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.75f; }
		return 1;
	}
	return 0;
}

void openforge_mission_move_pick(struct of_mission_pick const *pick, float const pos[3], float yaw, float pitch)
{
	ensure_mission_init();
	if (!pick || !pos) return;
	if (pick->kind >= OF_MPICK_STOCK_TRIG_VOL)
	{
		openforge_stock_mission_move_pick(pick, pos, yaw, pitch);
		if (pick->kind == OF_MPICK_STOCK_TRIG_VOL)
			s_mui.sel_stock_vol = pick->index;
		else if (pick->kind == OF_MPICK_STOCK_CAM_POINT)
			s_mui.sel_stock_cam = pick->index;
		else if (pick->kind == OF_MPICK_STOCK_AI_SPAWN)
		{
			s_mui.sel_stock_enc = pick->index;
			s_mui.sel_stock_sq = pick->sub & 0xFFFF;
		}
		else if (pick->kind == OF_MPICK_STOCK_FIRE_POS)
			s_mui.sel_stock_enc = pick->index;
		return;
	}
	if (pick->kind == OF_MPICK_TRIG_VOL && pick->index >= 0 && pick->index < OPENFORGE_MAX_TRIG_VOLUMES &&
		s_mission.volumes[pick->index].active)
	{
		struct openforge_trigger_volume_entry *v = &s_mission.volumes[pick->index];
		v->pos[0] = pos[0]; v->pos[1] = pos[1]; v->pos[2] = pos[2];
		v->yaw = yaw;
	}
	else if (pick->kind == OF_MPICK_CAM_POINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_CAM_POINTS &&
		s_mission.cam_points[pick->index].active)
	{
		struct openforge_cam_point_entry *cp = &s_mission.cam_points[pick->index];
		cp->pos[0] = pos[0]; cp->pos[1] = pos[1]; cp->pos[2] = pos[2];
		cp->yaw = yaw; cp->pitch = pitch;
		s_mui.sel_cam = pick->index;
	}
	else if (pick->kind == OF_MPICK_CUTSCENE_FLAG && pick->index >= 0 && pick->index < OPENFORGE_MAX_CUTSCENE_FLAGS &&
		s_mission.flags[pick->index].active)
	{
		struct openforge_cutscene_flag_entry *fl = &s_mission.flags[pick->index];
		fl->pos[0] = pos[0]; fl->pos[1] = pos[1]; fl->pos[2] = pos[2];
		fl->yaw = yaw;
	}
	else if (pick->kind == OF_MPICK_WAYPOINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_DROPSHIP_ROUTES &&
		s_mission.routes[pick->index].active && pick->sub >= 0 && pick->sub < s_mission.routes[pick->index].waypoint_count)
	{
		struct openforge_route_waypoint *wp = &s_mission.routes[pick->index].waypoints[pick->sub];
		wp->pos[0] = pos[0]; wp->pos[1] = pos[1]; wp->pos[2] = pos[2];
	}
	else if (pick->kind == OF_MPICK_AI_START && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active)
	{
		int sqi = (int)(((uint32_t)pick->sub >> 16) & 0xFFFFu);
		int sli = pick->sub & 0xFFFF;
		if (sqi >= 0 && sqi < OPENFORGE_MAX_SQUADS_PER_ENC && sli >= 0 && sli < OPENFORGE_MAX_START_LOCS &&
			s_mission.encounters[pick->index].squads[sqi].active &&
			s_mission.encounters[pick->index].squads[sqi].starts[sli].active)
		{
			struct openforge_ai_start_loc *sl = &s_mission.encounters[pick->index].squads[sqi].starts[sli];
			sl->pos[0] = pos[0]; sl->pos[1] = pos[1]; sl->pos[2] = pos[2];
			sl->facing = yaw;
			s_mui.sel_enc = pick->index;
		}
	}
	else if (pick->kind == OF_MPICK_AI_FIRE_POS && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active && pick->sub >= 0 && pick->sub < OPENFORGE_MAX_FIRE_POS &&
		s_mission.encounters[pick->index].fire_pos[pick->sub].active)
	{
		struct openforge_ai_fire_pos *fp = &s_mission.encounters[pick->index].fire_pos[pick->sub];
		fp->pos[0] = pos[0]; fp->pos[1] = pos[1]; fp->pos[2] = pos[2];
		s_mui.sel_enc = pick->index;
	}
	else if (pick->kind == OF_MPICK_ZOMBIE_STATION && pick->index >= 0 && pick->index < OPENFORGE_MAX_ZOMBIE_STATIONS &&
		s_mission.z_stations[pick->index].active)
	{
		struct openforge_zombie_station *st = &s_mission.z_stations[pick->index];
		st->pos[0] = pos[0]; st->pos[1] = pos[1]; st->pos[2] = pos[2];
		st->yaw = yaw;
		s_mui.sel_zst = pick->index;
	}
}

void openforge_mission_scale_trigger_vol(int vol_idx, float dxy, float dz)
{
	struct openforge_trigger_volume_entry *v;
	ensure_mission_init();
	if (vol_idx <= -2)
	{
		openforge_stock_mission_scale_trig_vol(-2 - vol_idx, dxy, dz);
		return;
	}
	if (vol_idx < 0 || vol_idx >= OPENFORGE_MAX_TRIG_VOLUMES) return;
	v = &s_mission.volumes[vol_idx];
	if (!v->active) return;
	v->extents[0] += dxy;
	v->extents[1] += dxy;
	v->extents[2] += dz;
	if (v->extents[0] < 1.0f) v->extents[0] = 1.0f;
	if (v->extents[1] < 1.0f) v->extents[1] = 1.0f;
	if (v->extents[2] < 1.0f) v->extents[2] = 1.0f;
	if (v->extents[0] > 80.0f) v->extents[0] = 80.0f;
	if (v->extents[1] > 80.0f) v->extents[1] = 80.0f;
	if (v->extents[2] > 50.0f) v->extents[2] = 50.0f;
}

void openforge_mission_set_trigger_vol_extents(int vol_idx, float const ext[3])
{
	struct openforge_trigger_volume_entry *v;
	ensure_mission_init();
	if (!ext) return;
	if (vol_idx <= -2)
	{
		openforge_stock_mission_set_trig_vol_extents(-2 - vol_idx, ext);
		return;
	}
	if (vol_idx < 0 || vol_idx >= OPENFORGE_MAX_TRIG_VOLUMES) return;
	v = &s_mission.volumes[vol_idx];
	if (!v->active) return;
	v->extents[0] = ext[0]; v->extents[1] = ext[1]; v->extents[2] = ext[2];
}

int openforge_mission_delete_pick(struct of_mission_pick const *pick)
{
	ensure_mission_init();
	if (!pick || pick->kind == OF_MPICK_NONE) return 0;
	if (pick->kind >= OF_MPICK_STOCK_TRIG_VOL)
	{
		int ok = openforge_stock_mission_toggle_mute_pick(pick);
		if (ok && of_picks_equal(&s_grab_pick_3d, pick))
			memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return ok;
	}
	if (pick->kind == OF_MPICK_TRIG_VOL && pick->index >= 0 && pick->index < OPENFORGE_MAX_TRIG_VOLUMES &&
		s_mission.volumes[pick->index].active)
	{
		s_mission.volumes[pick->index].active = 0;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	if (pick->kind == OF_MPICK_CAM_POINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_CAM_POINTS &&
		s_mission.cam_points[pick->index].active)
	{
		s_mission.cam_points[pick->index].active = 0;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	if (pick->kind == OF_MPICK_CUTSCENE_FLAG && pick->index >= 0 && pick->index < OPENFORGE_MAX_CUTSCENE_FLAGS &&
		s_mission.flags[pick->index].active)
	{
		s_mission.flags[pick->index].active = 0;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	if (pick->kind == OF_MPICK_WAYPOINT && pick->index >= 0 && pick->index < OPENFORGE_MAX_DROPSHIP_ROUTES &&
		s_mission.routes[pick->index].active && pick->sub >= 0 && pick->sub < s_mission.routes[pick->index].waypoint_count)
	{
		struct openforge_dropship_route *r = &s_mission.routes[pick->index];
		int j;
		for (j = pick->sub; j + 1 < r->waypoint_count; j++)
			r->waypoints[j] = r->waypoints[j + 1];
		r->waypoint_count--;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	if (pick->kind == OF_MPICK_AI_START && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active)
	{
		int sqi = (int)(((uint32_t)pick->sub >> 16) & 0xFFFFu);
		int sli = pick->sub & 0xFFFF;
		if (sqi >= 0 && sqi < OPENFORGE_MAX_SQUADS_PER_ENC && sli >= 0 && sli < OPENFORGE_MAX_START_LOCS &&
			s_mission.encounters[pick->index].squads[sqi].active &&
			s_mission.encounters[pick->index].squads[sqi].starts[sli].active)
		{
			s_mission.encounters[pick->index].squads[sqi].starts[sli].active = 0;
			if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
			if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
			return 1;
		}
	}
	if (pick->kind == OF_MPICK_AI_FIRE_POS && pick->index >= 0 && pick->index < OPENFORGE_MAX_ENCOUNTERS &&
		s_mission.encounters[pick->index].active && pick->sub >= 0 && pick->sub < OPENFORGE_MAX_FIRE_POS &&
		s_mission.encounters[pick->index].fire_pos[pick->sub].active)
	{
		s_mission.encounters[pick->index].fire_pos[pick->sub].active = 0;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	if (pick->kind == OF_MPICK_ZOMBIE_STATION && pick->index >= 0 && pick->index < OPENFORGE_MAX_ZOMBIE_STATIONS &&
		s_mission.z_stations[pick->index].active)
	{
		s_mission.z_stations[pick->index].active = 0;
		if (of_picks_equal(&s_hover_pick_3d, pick)) memset(&s_hover_pick_3d, 0, sizeof(s_hover_pick_3d));
		if (of_picks_equal(&s_grab_pick_3d, pick)) memset(&s_grab_pick_3d, 0, sizeof(s_grab_pick_3d));
		return 1;
	}
	return 0;
}

int openforge_mission_pick_cam_point(float const ray_org[3], float const ray_dir[3], float max_dist)
{
	int i, best = -1;
	float best_t = max_dist;
	ensure_mission_init();
	if (!ray_org || !ray_dir)
		return -1;
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
		float t = 0.0f;
		if (!cp->active) continue;
		if (of_ray_point_hit(ray_org, ray_dir, best_t, cp->pos, 0.65f, &t))
		{
			best_t = t;
			best = i;
		}
	}
	s_hovered_cam_idx = best;
	return best;
}

void openforge_mission_move_cam_point(int cam_idx, float const pos[3], float yaw, float pitch)
{
	struct of_mission_pick p;
	p.kind = OF_MPICK_CAM_POINT;
	p.index = cam_idx;
	p.sub = 0;
	openforge_mission_move_pick(&p, pos, yaw, pitch);
}

void openforge_mission_timeline_toggle(void)
{
	ensure_mission_init();
	s_timeline_active = !s_timeline_active;
	forge_set_status("Cutscene Visual Timeline: %s", s_timeline_active ? "OPEN" : "CLOSED");
}

int openforge_mission_timeline_active(void)
{
	return s_timeline_active;
}

void openforge_mission_timeline_input(int up, int down, int left, int right, int q, int e, int enter, int back)
{
	struct openforge_cam_point_entry *cp;
	int active_cams[OPENFORGE_MAX_CAM_POINTS];
	int acnt = 0, cur_pos = 0, i;

	ensure_mission_init();
	if (!s_timeline_active) return;
	if (back)
	{
		s_timeline_active = 0;
		return;
	}
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		if (s_mission.cam_points[i].active)
		{
			if (i == s_mui.sel_cam) cur_pos = acnt;
			active_cams[acnt++] = i;
		}
	}
	if (acnt > 0 && (left || right))
	{
		cur_pos = (cur_pos + (right ? 1 : acnt - 1)) % acnt;
		s_mui.sel_cam = active_cams[cur_pos];
	}
	cp = &s_mission.cam_points[s_mui.sel_cam];
	if (cp->active)
	{
		if (q) cp->move_ticks = (cp->move_ticks > 15) ? (cp->move_ticks - 15) : 15;
		if (e) cp->move_ticks += 15;
		if (up) cp->linger_ticks += 15;
		if (down && cp->linger_ticks >= 15) cp->linger_ticks -= 15;
	}
	if (enter)
		openforge_mission_preview_toggle();
}

void openforge_mission_timeline_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	int active_cams[OPENFORGE_MAX_CAM_POINTS];
	int acnt = 0, i;
	int32_t total_ticks = 0, acc_ticks = 0;
	short track_x0, track_x1, track_y0, track_y1;
	char hdr[64];

	if (!s_timeline_active) return;
	ensure_mission_init();
	{
		int nv = 0, nt = 0, ne = 0, nz = 0, na = 0, ii;
		for (ii = 0; ii < OPENFORGE_MAX_TRIG_VOLUMES; ii++) if (s_mission.volumes[ii].active) nv++;
		for (ii = 0; ii < OPENFORGE_MAX_TRIGGERS; ii++) if (s_mission.triggers[ii].active) nt++;
		for (ii = 0; ii < OPENFORGE_MAX_ENCOUNTERS; ii++) if (s_mission.encounters[ii].active) ne++;
		for (ii = 0; ii < OPENFORGE_MAX_ZOMBIE_STATIONS; ii++) if (s_mission.z_stations[ii].active) nz++;
		for (ii = 0; ii < OPENFORGE_MAX_AUDIO_CLIPS; ii++) if (openforge_audio_get(ii)) na++;
		openforge_debug_set_scenario_stats(nv, nt, ne, nz, na, 0, s_mission.map_mode,
			(uint32_t)openforge_hs_estimated_node_count());
	}
	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1, OF_PANEL_BOTTOM_TIMELINE, 0, 0, 0, &lay);

	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		if (s_mission.cam_points[i].active)
		{
			int32_t mv = s_mission.cam_points[i].move_ticks > 0 ? s_mission.cam_points[i].move_ticks : 60;
			int32_t lg = s_mission.cam_points[i].linger_ticks > 0 ? s_mission.cam_points[i].linger_ticks : 0;
			active_cams[acnt++] = i;
			total_ticks += mv + lg;
		}
	}
	if (total_ticks <= 0) total_ticks = 60;
	snprintf(hdr, sizeof(hdr), "%d CAMERAS  %.1fS", acnt, (float)total_ticks / 30.0f);
	of_panel_draw_frame(&lay, font_index, "CUTSCENE TIMELINE [Alt+B]", hdr, NULL, 0,
		NULL, "[L/R] CAM  [Q/E] MOVE  [U/D] LINGER  [ENTER] PREVIEW  [ESC] CLOSE");

	track_x0 = (short)(lay.list_rect.x0 + 8);
	track_x1 = (short)(lay.list_rect.x1 - 8);
	track_y0 = (short)(lay.list_rect.y0 + 18);
	track_y1 = (short)(lay.list_rect.y1 - 8);
	if (track_x1 <= track_x0 + 20 || track_y1 <= track_y0 + 16)
		return;

	if (acnt == 0)
	{
		openforge_ui_draw_str_box(0, font_index, track_x0, track_y0, track_x1, track_y1, 2,
			"No camera points captured yet - open [F8] CUTSCENES -> CAPTURE CAMERA HERE", 0xFF6EC6FFu);
		return;
	}

	for (i = 0; i < acnt; i++)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[active_cams[i]];
		int32_t mv = cp->move_ticks > 0 ? cp->move_ticks : 60;
		int32_t lg = cp->linger_ticks > 0 ? cp->linger_ticks : 0;
		int32_t seg = mv + lg;
		short sx0 = (short)(track_x0 + (short)(((float)acc_ticks / (float)total_ticks) * (float)(track_x1 - track_x0)));
		short sx1 = (short)(track_x0 + (short)(((float)(acc_ticks + seg) / (float)total_ticks) * (float)(track_x1 - track_x0)));
		int sel = (active_cams[i] == s_mui.sel_cam);
		char blk_lbl[32], fit_lbl[32];
		rectangle2d br;

		if (sx1 < sx0 + 6) sx1 = (short)(sx0 + 6);
		br.x0 = (short)(sx0 + 1); br.y0 = track_y0;
		br.x1 = (short)(sx1 - 1); br.y1 = (short)(track_y0 + 26);
		if (br.y1 > lay.list_rect.y1 - 2) br.y1 = (short)(lay.list_rect.y1 - 2);
		openforge_ui_draw_rect(br.x0, br.y0, br.x1, br.y1, sel ? 0xE81C6EC0u : 0xD80A2A52u);
		openforge_ui_draw_line(br.x0, br.y0, br.x1, br.y0, sel ? 2 : 1);
		openforge_ui_draw_line(br.x0, br.y1, br.x1, br.y1, 1);

		snprintf(blk_lbl, sizeof(blk_lbl), "%s%s", cp->name, cp->audio_clip_idx >= 0 ? " *AUD" : "");
		of_panel_truncate_text(blk_lbl, (int)(br.x1 - br.x0 - 6), 0, fit_lbl, sizeof(fit_lbl));
		if (br.x1 - br.x0 >= 28)
			openforge_ui_draw_str_box(0, font_index, (short)(br.x0 + 3), (short)(br.y0 + 5), (short)(br.x1 - 3), br.y1, 2,
				fit_lbl, sel ? 0xFFFFFFFFu : 0xFF9CD4FFu);

		acc_ticks += seg;
	}

	if (s_mui.sel_cam >= 0 && s_mui.sel_cam < OPENFORGE_MAX_CAM_POINTS &&
		s_mission.cam_points[s_mui.sel_cam].active)
	{
		struct openforge_cam_point_entry const *scp = &s_mission.cam_points[s_mui.sel_cam];
		char info[128];
		snprintf(info, sizeof(info), "SEL: %s   FOV:%.0f   MOVE:%dt (%.1fs)   LINGER:%dt (%.1fs)",
			scp->name, scp->fov, scp->move_ticks, (float)scp->move_ticks / 30.0f,
			scp->linger_ticks, (float)scp->linger_ticks / 30.0f);
		openforge_ui_draw_str_box(0, font_index, track_x0, (short)(lay.list_rect.y0 + 1), track_x1, (short)(lay.list_rect.y0 + 16),
			0, info, 0xFFFFD060u);
	}
}

void openforge_mission_debug_toggle(void)
{
	s_debug_active = !s_debug_active;
	forge_set_status("Mission Debug HUD [Ctrl+F8]: %s", s_debug_active ? "ON" : "OFF");
}

int openforge_mission_debug_active(void)
{
	return s_debug_active;
}

void openforge_mission_debug_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	short px0, py0, pw = 278, ph = 92;
	int i, n_tr = 0, n_enc = 0, n_rt = 0, n_cam = 0;
	char l1[96], l2[96], l3[96];
	static char const *const s_lnm[3] = { "SELECTED", "ALL", "OFF" };

	extern int openforge_monitor_mode_active(void);

	if (!s_debug_active) return;
	ensure_mission_init();
	px0 = (short)(win_x1 - pw - 12);
	py0 = (short)(win_y0 + (openforge_monitor_mode_active() ? 112 : 154));
	if (px0 < win_x0 + 8) px0 = (short)(win_x0 + 8);
	if (py0 + ph > win_y1 - 80) ph = (short)(win_y1 - 80 - py0);
	if (ph < 48) return;

	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++) if (s_mission.triggers[i].active) n_tr++;
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++) if (s_mission.encounters[i].active) n_enc++;
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++) if (s_mission.routes[i].active) n_rt++;
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++) if (s_mission.cam_points[i].active) n_cam++;

	openforge_ui_draw_panel_box(px0, py0, pw, ph);
	openforge_ui_draw_str(1, font_index, (short)(px0 + 10), (short)(py0 + 4), "MISSION DEBUG  [Ctrl+F8]", 0xFFFFD060u);
	snprintf(l1, sizeof(l1), "TR:%d  ENC:%d  ROUTES:%d  CAM:%d", n_tr, n_enc, n_rt, n_cam);
	snprintf(l2, sizeof(l2), "LINKS[L]:%s  BSP:%d/%d",
		s_lnm[s_link_filter_mode % 3],
		forge_sections_available() ? forge_sections_loaded() + 1 : 1,
		forge_sections_available() ? forge_sections_count() : 1);
	snprintf(l3, sizeof(l3), "CH:%02d  HS:%ld/19001",
		openforge_mission_selected_channel(), (long)openforge_hs_estimated_node_count());
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 28), l1, 0xFFE0F0FFu);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 46), l2, 0xFF6EC6FFu);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 64), l3, 0xFF9CD4FFu);
}

static int of_find_vol_center(char const *name, float out_pos[3])
{
	int i;
	if (!name || !name[0]) return 0;
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		if (s_mission.volumes[i].active && _stricmp(s_mission.volumes[i].name, name) == 0)
		{
			out_pos[0] = s_mission.volumes[i].pos[0];
			out_pos[1] = s_mission.volumes[i].pos[1];
			out_pos[2] = s_mission.volumes[i].pos[2];
			return 1;
		}
	}
	return 0;
}

static int of_find_enc_center(char const *name, float out_pos[3])
{
	int i, s;
	if (!name || !name[0]) return 0;
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		if (!e->active || _stricmp(e->name, name) != 0) continue;
		for (s = 0; s < OPENFORGE_MAX_SQUADS_PER_ENC; s++)
		{
			if (e->squads[s].active && e->squads[s].starts[0].active)
			{
				out_pos[0] = e->squads[s].starts[0].pos[0];
				out_pos[1] = e->squads[s].starts[0].pos[1];
				out_pos[2] = e->squads[s].starts[0].pos[2];
				return 1;
			}
		}
	}
	return 0;
}

void openforge_mission_render_3d(void)
{
	int i, j;
	int sel_ch = openforge_mission_selected_channel();
	int hl_active = (s_test_highlight_trig >= 0 && (uint32_t)GetTickCount() < s_test_highlight_until_ms);
	ensure_mission_init();

	/* Trigger & Kill Volumes (amber = trigger=1, red = kill=0, cyan = hovered/grabbed=2) */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		struct of_mission_pick vp = { OF_MPICK_TRIG_VOL, i, 0 };
		int is_hi = of_picks_equal(&vp, &s_hover_pick_3d) || of_picks_equal(&vp, &s_grab_pick_3d);
		float c[8][3], thick = is_hi ? 3.2f : 1.6f;
		int col;
		if (!v->active) continue;
		col = is_hi ? 2 : (v->is_kill_volume ? 0 : 1);
		of_trigger_vol_corners(v, c);
		openforge_draw_world_line(c[0], c[1], col, thick); openforge_draw_world_line(c[1], c[3], col, thick);
		openforge_draw_world_line(c[3], c[2], col, thick); openforge_draw_world_line(c[2], c[0], col, thick);
		openforge_draw_world_line(c[4], c[5], col, thick); openforge_draw_world_line(c[5], c[7], col, thick);
		openforge_draw_world_line(c[7], c[6], col, thick); openforge_draw_world_line(c[6], c[4], col, thick);
		openforge_draw_world_line(c[0], c[4], col, thick); openforge_draw_world_line(c[1], c[5], col, thick);
		openforge_draw_world_line(c[2], c[6], col, thick); openforge_draw_world_line(c[3], c[7], col, thick);
		openforge_draw_world_diamond(v->pos, is_hi ? 0.56f : 0.36f, col);
	}

	/* Cutscene Flags */
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
	{
		struct openforge_cutscene_flag_entry const *fl = &s_mission.flags[i];
		struct of_mission_pick fp = { OF_MPICK_CUTSCENE_FLAG, i, 0 };
		int is_hi = of_picks_equal(&fp, &s_hover_pick_3d) || of_picks_equal(&fp, &s_grab_pick_3d);
		if (!fl->active) continue;
		openforge_draw_world_diamond(fl->pos, is_hi ? 0.52f : 0.32f, is_hi ? 1 : 2);
	}

	/* Cutscene Camera Frustums + Spline */
	{
		float const *prev_cam = NULL;
		for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
		{
			struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
			float fx, fy, fz;
			float tip[3];
			int is_hi = (i == s_mui.sel_cam || i == s_hovered_cam_idx);
			if (!cp->active) continue;
			fx = cosf(cp->yaw) * cosf(cp->pitch);
			fy = sinf(cp->yaw) * cosf(cp->pitch);
			fz = sinf(cp->pitch);
			tip[0] = cp->pos[0] + fx * 1.6f;
			tip[1] = cp->pos[1] + fy * 1.6f;
			tip[2] = cp->pos[2] + fz * 1.6f;
			openforge_draw_world_diamond(cp->pos, is_hi ? 0.52f : 0.35f, is_hi ? 1 : 2);
			openforge_draw_world_line(cp->pos, tip, is_hi ? 1 : 2, is_hi ? 2.6f : 2.0f);
			if (prev_cam)
				openforge_draw_world_line(prev_cam, cp->pos, 2, 1.25f);
			prev_cam = cp->pos;
		}
	}

	/* AI Encounter Starting Locations, Firing Positions, & Ambient/Reinforce Links */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		int s, k;
		if (!e->active) continue;
		for (s = 0; s < OPENFORGE_MAX_SQUADS_PER_ENC; s++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[s];
			if (!sq->active) continue;
			for (k = 0; k < sq->start_count && k < OPENFORGE_MAX_START_LOCS; k++)
			{
				struct of_mission_pick ap = { OF_MPICK_AI_START, i, (s << 16) | k };
				int a_hi = of_picks_equal(&ap, &s_hover_pick_3d) || of_picks_equal(&ap, &s_grab_pick_3d);
				int col = a_hi ? 2 : 3; /* emerald spawn marker, cyan on hover/grab */
				float r = a_hi ? 0.85f : 0.60f;
				float ftip[3], p0[3], p1[3], p2[3], p3[3];
				if (!sq->starts[k].active) continue;
				openforge_draw_world_diamond(sq->starts[k].pos, a_hi ? 0.56f : 0.42f, col);
				p0[0] = sq->starts[k].pos[0] + r; p0[1] = sq->starts[k].pos[1];     p0[2] = sq->starts[k].pos[2];
				p1[0] = sq->starts[k].pos[0];     p1[1] = sq->starts[k].pos[1] + r; p1[2] = sq->starts[k].pos[2];
				p2[0] = sq->starts[k].pos[0] - r; p2[1] = sq->starts[k].pos[1];     p2[2] = sq->starts[k].pos[2];
				p3[0] = sq->starts[k].pos[0];     p3[1] = sq->starts[k].pos[1] - r; p3[2] = sq->starts[k].pos[2];
				openforge_draw_world_line(p0, p1, col, a_hi ? 2.4f : 1.5f);
				openforge_draw_world_line(p1, p2, col, a_hi ? 2.4f : 1.5f);
				openforge_draw_world_line(p2, p3, col, a_hi ? 2.4f : 1.5f);
				openforge_draw_world_line(p3, p0, col, a_hi ? 2.4f : 1.5f);
				ftip[0] = sq->starts[k].pos[0] + cosf(sq->starts[k].facing) * 1.1f;
				ftip[1] = sq->starts[k].pos[1] + sinf(sq->starts[k].facing) * 1.1f;
				ftip[2] = sq->starts[k].pos[2];
				openforge_draw_world_line(sq->starts[k].pos, ftip, col, 2.0f);
			}
			if (s_link_filter_mode != 2 && sq->starts[0].active && sq->ambient_target_enc >= 0 &&
				sq->ambient_target_enc < OPENFORGE_MAX_ENCOUNTERS)
			{
				struct openforge_ai_encounter_entry const *te = &s_mission.encounters[sq->ambient_target_enc];
				if (te->active && te->squads[0].starts[0].active)
					openforge_draw_world_line(sq->starts[0].pos, te->squads[0].starts[0].pos, 0, 1.8f);
			}
		}
		for (k = 0; k < OPENFORGE_MAX_FIRE_POS; k++)
		{
			struct of_mission_pick fp = { OF_MPICK_AI_FIRE_POS, i, k };
			int f_hi = of_picks_equal(&fp, &s_hover_pick_3d) || of_picks_equal(&fp, &s_grab_pick_3d);
			int fcol = f_hi ? 2 : 1; /* amber firing pos, cyan on hover/grab */
			if (!e->fire_pos[k].active) continue;
			openforge_draw_world_diamond(e->fire_pos[k].pos, f_hi ? 0.44f : 0.28f, fcol);
		}
	}

	/* Zombie Survival Stations (color-coded beacons + vertical poles) */
	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[i];
		struct of_mission_pick zp = { OF_MPICK_ZOMBIE_STATION, i, 0 };
		int z_hi = of_picks_equal(&zp, &s_hover_pick_3d) || of_picks_equal(&zp, &s_grab_pick_3d);
		int zcol = z_hi ? 2 : ((st->kind == OF_ZST_BARRICADE) ? 1 : (st->kind == OF_ZST_BUY_DOOR ? 0 : (st->kind == OF_ZST_MYSTERY_BOX ? 4 : 3)));
		float top[3];
		if (!st->active) continue;
		top[0] = st->pos[0]; top[1] = st->pos[1]; top[2] = st->pos[2] + 1.4f;
		openforge_draw_world_diamond(st->pos, z_hi ? 0.60f : 0.44f, zcol);
		openforge_draw_world_line(st->pos, top, zcol, z_hi ? 3.0f : 2.0f);
		if (st->kind == OF_ZST_BARRICADE)
		{
			float p0[3] = { st->pos[0] - 1.5f, st->pos[1] - 1.5f, st->pos[2] };
			float p1[3] = { st->pos[0] + 1.5f, st->pos[1] - 1.5f, st->pos[2] };
			float p2[3] = { st->pos[0] + 1.5f, st->pos[1] + 1.5f, st->pos[2] };
			float p3[3] = { st->pos[0] - 1.5f, st->pos[1] + 1.5f, st->pos[2] };
			openforge_draw_world_line(p0, p1, zcol, 1.5f);
			openforge_draw_world_line(p1, p2, zcol, 1.5f);
			openforge_draw_world_line(p2, p3, zcol, 1.5f);
			openforge_draw_world_line(p3, p0, zcol, 1.5f);
		}
	}

	/* Filtered 3D Channel Links ([L]: 0=Selected Channel, 1=All, 2=Off) */
	if (s_link_filter_mode != 2)
	{
		for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		{
			struct openforge_trigger_entry const *tr = &s_mission.triggers[i];
			float src_pos[3], dst_pos[3];
			int ai;
			if (!tr->active) continue;
			if (s_link_filter_mode == 0 && tr->channel_id != sel_ch && !(hl_active && i == s_test_highlight_trig))
				continue;
			if (!of_find_vol_center(tr->target_name, src_pos))
				continue;
			for (ai = 0; ai < OPENFORGE_MAX_TRIG_ACTIONS; ai++)
			{
				struct openforge_trigger_action const *act = &tr->actions[ai];
				int col = (hl_active && i == s_test_highlight_trig) ? 1 : 2;
				float thick = (hl_active && i == s_test_highlight_trig) ? 2.8f : 1.6f;
				if (!act->active) continue;
				if (act->action_type == OF_ACT_AI_PLACE && of_find_enc_center(act->arg1, dst_pos))
					openforge_draw_world_line(src_pos, dst_pos, col, thick);
				else if (act->action_type == OF_ACT_LAUNCH_DROPSHIP)
				{
					int ri = atoi(act->arg1);
					if (ri >= 0 && ri < OPENFORGE_MAX_DROPSHIP_ROUTES && s_mission.routes[ri].active && s_mission.routes[ri].waypoint_count > 0)
						openforge_draw_world_line(src_pos, s_mission.routes[ri].waypoints[0].pos, col, thick);
				}
				else if (act->action_type == OF_ACT_PLAY_CUTSCENE)
				{
					int cid = atoi(act->arg1), ci;
					for (ci = 0; ci < OPENFORGE_MAX_CAM_POINTS; ci++)
					{
						if (s_mission.cam_points[ci].active && s_mission.cam_points[ci].cutscene_id == cid)
						{
							openforge_draw_world_line(src_pos, s_mission.cam_points[ci].pos, col, thick);
							break;
						}
					}
				}
			}
		}
	}

	/* Dropship & Ground Vehicle Route Splines */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		int col = r->is_flying ? 4 : 1;
		if (!r->active) continue;
		for (j = 0; j < r->waypoint_count; j++)
		{
			struct of_mission_pick wp = { OF_MPICK_WAYPOINT, i, j };
			int w_hi = of_picks_equal(&wp, &s_hover_pick_3d) || of_picks_equal(&wp, &s_grab_pick_3d);
			openforge_draw_world_diamond(r->waypoints[j].pos, w_hi ? 0.62f : (r->waypoints[j].unload_here ? 0.55f : 0.3f), w_hi ? 2 : col);
			if (j > 0)
				openforge_draw_world_line(r->waypoints[j - 1].pos, r->waypoints[j].pos, col, 2.0f);
		}
	}

	openforge_stock_mission_render_3d(s_mui.sel_stock_enc, s_link_filter_mode, &s_hover_pick_3d, &s_grab_pick_3d);
}

/* ---------- Mission Studio 9-Tab Modal ([F8]) */

static char const *const s_cond_names[OF_COND_COUNT] = {
	"PLAYER IN VOLUME", "AI SQUAD DEAD", "AI COUNT <=", "TIMER AFTER START",
	"TRIGGER FIRED", "OBJECT DESTROYED", "DEVICE POS >=", "COMPOUND AND", "COMPOUND OR"
};

static char const *const s_act_names[OF_ACT_COUNT] = {
	"AI PLACE", "AI KILL", "AI ERASE", "AI MIGRATE", "AI FOLLOW PLAYER", "AI CMD LIST",
	"PLAY VOICE LINE", "PLAY MUSIC", "STOP MUSIC", "START CONV", "PLAY CUTSCENE",
	"LAUNCH DROPSHIP", "CHECKPOINT SAVE", "SET OBJECTIVE", "NAV POINT FLAG",
	"CLEAR NAV POINT", "DEVICE SET POS", "OBJECT CREATE", "OBJECT DESTROY",
	"TELEPORT PLAYER", "SWITCH BSP", "GAME WON", "NEXT LEVEL"
};

void openforge_mission_menu_open(void)
{
	ensure_mission_init();
	g_forge.active_modal = _forge_modal_mission_studio;
	s_mui.row = 0;
	s_mui.actv_pick_open = 0;
	s_mui.actv_pick_for_stock = 0;
	mission_clamp_stock_sel(openforge_stock_mission_get());
	if (s_actv_choice_count == 0)
		scan_actv_choices();
	refresh_hs_preview();
}

void openforge_mission_inspect_pick(struct of_mission_pick const *pick)
{
	struct of_stock_mission_state const *sm;
	ensure_mission_init();
	openforge_mission_menu_open();
	if (!pick)
		return;
	sm = openforge_stock_mission_get();
	if (pick->kind == OF_MPICK_STOCK_TRIG_VOL)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_STOCK_MAP;
		s_mui.map_subtab = 1;
		s_mui.sel_stock_vol = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_STOCK_CAM_POINT)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_STOCK_MAP;
		s_mui.map_subtab = 1;
		s_mui.sel_stock_cam = pick->index;
		s_mui.row = 5;
	}
	else if (pick->kind == OF_MPICK_STOCK_AI_SPAWN)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_STOCK_MAP;
		s_mui.map_subtab = 2;
		s_mui.sel_stock_enc = pick->index;
		s_mui.sel_stock_sq = pick->sub & 0xFFFF;
		s_mui.row = 1;
	}
	else if (pick->kind == OF_MPICK_STOCK_FIRE_POS)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_STOCK_MAP;
		s_mui.map_subtab = 2;
		s_mui.sel_stock_enc = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_TRIG_VOL)
	{
		int ti;
		s_mui.tab = OPENFORGE_MISSION_TAB_TRIGGERS;
		s_mui.row = 0;
		if (pick->index >= 0 && pick->index < OPENFORGE_MAX_TRIG_VOLUMES && s_mission.volumes[pick->index].active)
		{
			for (ti = 0; ti < OPENFORGE_MAX_TRIGGERS; ti++)
			{
				if (s_mission.triggers[ti].active &&
					_stricmp(s_mission.triggers[ti].target_name, s_mission.volumes[pick->index].name) == 0)
				{
					s_mui.sel_trig = ti;
					break;
				}
			}
		}
	}
	else if (pick->kind == OF_MPICK_CAM_POINT)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_CUTSCENES;
		s_mui.sel_cam = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_CUTSCENE_FLAG)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_CUTSCENES;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_WAYPOINT)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_DROPSHIPS;
		s_mui.sel_route = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_AI_START || pick->kind == OF_MPICK_AI_FIRE_POS)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_AI;
		s_mui.sel_enc = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_ZOMBIE_STATION)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_MODE;
		s_mui.sel_zst = (pick->index >= 0 && pick->index < OPENFORGE_MAX_ZOMBIE_STATIONS) ? pick->index : 0;
		s_mui.row = 7;
	}
	mission_clamp_stock_sel(sm);
	s_mui.scroll = 0;
}

static int mission_tab_row_count(int tab)
{
	switch (tab)
	{
	case OPENFORGE_MISSION_TAB_MODE:
		if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE)
		{
			struct openforge_profile const *ap = openforge_profiles_active_for_map();
			if (!ap && openforge_profiles_count() > 0)
			{
				openforge_profiles_select_for_map(openforge_profiles_get(0)->id, 1);
				ap = openforge_profiles_active_for_map();
			}
			return 4 + (ap ? ap->param_count : 0);
		}
		return 12;
	case OPENFORGE_MISSION_TAB_STOCK_MAP:
		if (s_mui.actv_pick_open)
			return s_actv_choice_count > 0 ? s_actv_choice_count : 1;
		switch (s_mui.map_subtab)
		{
		case 0: return 9;
		case 1: return 9;
		case 2: return 10;
		case 3: return 8;
		default: return 1;
		}
	case OPENFORGE_MISSION_TAB_TRIGGERS:   return 12;
	case OPENFORGE_MISSION_TAB_AI:
		if (s_mui.actv_pick_open)
			return s_actv_choice_count > 0 ? s_actv_choice_count : 1;
		return (s_mui.ai_subtab == 0) ? 8 : 6;
	case OPENFORGE_MISSION_TAB_CUTSCENES:  return 7;
	case OPENFORGE_MISSION_TAB_DROPSHIPS:  return 8;
	case OPENFORGE_MISSION_TAB_AUDIO:      return 7;
	case OPENFORGE_MISSION_TAB_BSP_FLOW:   return 5;
	case OPENFORGE_MISSION_TAB_HALOSCRIPT: return 4;
	default: return 1;
	}
}

static char const *const s_crew_vehi_presets[6] = {
	"",
	"vehicles\\warthog\\warthog",
	"vehicles\\ghost\\ghost",
	"vehicles\\wraith\\wraith",
	"vehicles\\scorpion\\scorpion",
	"vehicles\\banshee\\banshee"
};

static char const *const s_crew_seat_presets[3] = {
	"driver", "gunner", "passenger"
};

static void ms_cycle_trig_target(struct openforge_trigger_entry *tr, int dir, int for_action)
{
	char names[256][64];
	int cnt = 0, i, cur = -1;
	struct of_stock_mission_state const *sm = openforge_stock_mission_get();
	int want_enc = for_action
		? (tr->actions[0].action_type == OF_ACT_AI_PLACE || tr->actions[0].action_type == OF_ACT_AI_KILL ||
		   tr->actions[0].action_type == OF_ACT_AI_ERASE || tr->actions[0].action_type == OF_ACT_AI_MIGRATE ||
		   tr->actions[0].action_type == OF_ACT_AI_FOLLOW_PLAYERS || tr->actions[0].action_type == OF_ACT_AI_COMMAND_LIST)
		: (tr->cond_type == OF_COND_AI_DEAD || tr->cond_type == OF_COND_AI_COUNT_LE);
	int want_vol = (!for_action && tr->cond_type == OF_COND_PLAYER_IN_VOLUME);
	int want_route = (for_action && tr->actions[0].action_type == OF_ACT_LAUNCH_DROPSHIP);
	int want_audio = (for_action && (tr->actions[0].action_type == OF_ACT_PLAY_VOICE_LINE || tr->actions[0].action_type == OF_ACT_PLAY_MUSIC));
	int want_cut = (for_action && tr->actions[0].action_type == OF_ACT_PLAY_CUTSCENE);

	if (want_vol)
	{
		for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES && cnt < 256; i++)
			if (s_mission.volumes[i].active) snprintf(names[cnt++], 64, "%s", s_mission.volumes[i].name);
		if (sm->captured)
			for (i = 0; i < sm->vol_count && cnt < 256; i++)
				if (!sm->volumes[i].muted) snprintf(names[cnt++], 64, "%s", sm->volumes[i].name);
	}
	else if (want_enc)
	{
		for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS && cnt < 256; i++)
			if (s_mission.encounters[i].active) snprintf(names[cnt++], 64, "%s", s_mission.encounters[i].name);
		if (sm->captured)
			for (i = 0; i < sm->enc_count && cnt < 256; i++)
				if (!sm->encounters[i].muted) snprintf(names[cnt++], 64, "%s", sm->encounters[i].name);
	}
	else if (want_route)
	{
		for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES && cnt < 256; i++)
			if (s_mission.routes[i].active) snprintf(names[cnt++], 64, "%d", i);
	}
	else if (want_cut)
	{
		for (i = 0; i < OPENFORGE_MAX_CAM_POINTS && cnt < 256; i++)
			if (s_mission.cam_points[i].active) snprintf(names[cnt++], 64, "%d", s_mission.cam_points[i].cutscene_id);
	}
	else if (want_audio)
	{
		for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS && cnt < 256; i++)
		{
			struct openforge_audio_clip const *ac = openforge_audio_get(i);
			if (ac) snprintf(names[cnt++], 64, "%s", ac->name);
		}
	}
	else
	{
		for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES && cnt < 256; i++)
			if (s_mission.volumes[i].active) snprintf(names[cnt++], 64, "%s", s_mission.volumes[i].name);
		for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS && cnt < 256; i++)
			if (s_mission.encounters[i].active) snprintf(names[cnt++], 64, "%s", s_mission.encounters[i].name);
	}
	if (cnt == 0) return;
	{
		char const *cur_str = for_action ? tr->actions[0].arg1 : tr->target_name;
		for (i = 0; i < cnt; i++)
			if (_stricmp(names[i], cur_str) == 0) { cur = i; break; }
		cur = (cur < 0) ? 0 : ((cur + dir + cnt) % cnt);
		if (for_action) snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", names[cur]);
		else snprintf(tr->target_name, sizeof(tr->target_name), "%s", names[cur]);
	}
}

void openforge_mission_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back)
{
	int max_r = mission_tab_row_count(s_mui.tab);
	ensure_mission_init();

	if (back)
	{
		if (s_mui.actv_pick_open)
		{
			s_mui.actv_pick_open = 0;
			return;
		}
		g_forge.active_modal = _forge_modal_none;
		return;
	}

	if (!s_mui.actv_pick_open && (tab_prev || tab_next))
	{
		s_mui.tab = (s_mui.tab + (tab_next ? 1 : OPENFORGE_MISSION_TAB_COUNT - 1)) % OPENFORGE_MISSION_TAB_COUNT;
		s_mui.row = 0;
		s_mui.scroll = 0;
		if (s_mui.tab == OPENFORGE_MISSION_TAB_HALOSCRIPT)
			refresh_hs_preview();
		return;
	}

	if (max_r > 0)
	{
		if (up) s_mui.row = (s_mui.row + max_r - 1) % max_r;
		if (down) s_mui.row = (s_mui.row + 1) % max_r;
		if (s_mui.row >= max_r) s_mui.row = max_r - 1;
	}
	if (s_mui.row < 0) s_mui.row = 0;

	if (s_mui.actv_pick_open)
	{
		if (s_actv_choice_count > 0)
		{
			if (up) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + s_actv_choice_count - 1) % s_actv_choice_count;
			if (down) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + 1) % s_actv_choice_count;
		}
		if (enter && s_actv_choice_count > 0)
		{
			if (s_mui.actv_pick_for_stock)
			{
				struct of_stock_mission_state *sm_mut = openforge_stock_mission_get_mut();
				if (sm_mut->captured && sm_mut->enc_count > 0)
				{
					int ei = s_mui.sel_stock_enc % sm_mut->enc_count;
					struct of_stock_encounter *se = &sm_mut->encounters[ei];
					if (se->squad_count > 0)
					{
						int si = s_mui.sel_stock_sq % se->squad_count;
						struct of_stock_squad *sq = &se->squads[si];
						snprintf(sq->override_actor_path, sizeof(sq->override_actor_path), "%s",
							s_actv_choices[s_mui.actv_pick_cursor].tag_path);
						snprintf(sq->override_actor_source_map, sizeof(sq->override_actor_source_map), "%s",
							s_actv_choices[s_mui.actv_pick_cursor].source_map);
						sq->modified = 1;
						forge_set_status("Stock squad '%s' actor -> %s", sq->name, sq->override_actor_path);
					}
				}
			}
			else
			{
				struct openforge_ai_encounter_entry *e = &s_mission.encounters[s_mui.sel_enc];
				struct openforge_ai_squad_entry *sq = &e->squads[0];
				sq->active = 1;
				snprintf(sq->actor_tag_path, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].tag_path);
				snprintf(sq->actor_source_map, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].source_map);
			}
			s_mui.actv_pick_open = 0;
			s_mui.actv_pick_for_stock = 0;
		}
		return;
	}

	if (s_mui.tab == OPENFORGE_MISSION_TAB_MODE)
	{
		static int const s_alt_kinds[3] = { OF_ZST_MYSTERY_BOX, OF_ZST_POWER_SWITCH, OF_ZST_JUGGERNOG };
		if (s_mui.mode_door_zone != 2 && s_mui.mode_door_zone != 3) s_mui.mode_door_zone = 2;
		if (s_mui.row == 0 && (left || right))
		{
			s_mission.map_mode = (s_mission.map_mode + (right ? 1 : OF_MODE_COUNT - 1)) % OF_MODE_COUNT;
			if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE && !openforge_profiles_active_for_map() &&
				openforge_profiles_count() > 0)
			{
				openforge_profiles_select_for_map(openforge_profiles_get(0)->id, 1);
			}
			return;
		}
		if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE)
		{
			struct openforge_profile const *ap = openforge_profiles_active_for_map();
			if (s_mui.row == 1)
			{
				if ((left || right) && openforge_profiles_count() > 0)
				{
					int cnt = openforge_profiles_count();
					int cur = 0, k;
					if (ap)
					{
						for (k = 0; k < cnt; k++)
						{
							if (_stricmp(openforge_profiles_get(k)->id, ap->id) == 0) { cur = k; break; }
						}
					}
					cur = (cur + (right ? 1 : cnt - 1)) % cnt;
					openforge_profiles_select_for_map(openforge_profiles_get(cur)->id, 1);
				}
				else if (enter)
				{
					openforge_profiles_enter(1);
					openforge_profiles_set_tab(0);
				}
			}
			else if (s_mui.row == 2 && enter)
			{
				openforge_profiles_apply_starter_kit();
			}
			else if (s_mui.row == 3 && enter)
			{
				openforge_profiles_enter(1);
				openforge_profiles_set_tab(2);
			}
			else if (s_mui.row >= 4 && ap && (s_mui.row - 4) < ap->param_count && (left || right || enter))
			{
				openforge_profiles_step_param(s_mui.row - 4, left ? -1 : 1);
			}
			return;
		}
		else if (s_mui.row == 1)
		{
			if (enter) s_mission.endless_mode = !s_mission.endless_mode;
			else if (left || right)
			{
				s_mission.endless_mode = 0;
				s_mission.wave_count += right ? 1 : -1;
				if (s_mission.wave_count < 1) s_mission.wave_count = 1;
				if (s_mission.wave_count > 20) s_mission.wave_count = 20;
			}
		}
		else if (s_mui.row == 2)
		{
			if (left || right)
			{
				s_mission.z_start_points += right ? 100 : -100;
				if (s_mission.z_start_points < 100) s_mission.z_start_points = 100;
				if (s_mission.z_start_points > 5000) s_mission.z_start_points = 5000;
			}
			else if (enter)
			{
				s_mission.z_kill_points += 50;
				if (s_mission.z_kill_points > 500) s_mission.z_kill_points = 50;
			}
		}
		else if (s_mui.row == 3 && (left || right))
		{
			s_mission.z_wave_bonus += right ? 100 : -100;
			if (s_mission.z_wave_bonus < 100) s_mission.z_wave_bonus = 100;
			if (s_mission.z_wave_bonus > 5000) s_mission.z_wave_bonus = 5000;
		}
		else if (s_mui.row == 4 && (left || right))
		{
			s_mission.z_archetype = (s_mission.z_archetype + (right ? 1 : 2)) % 3;
		}
		else if (s_mui.row == 5 && (left || right))
		{
			s_mission.z_boss_interval += right ? 1 : -1;
			if (s_mission.z_boss_interval < 2) s_mission.z_boss_interval = 10;
			if (s_mission.z_boss_interval > 10) s_mission.z_boss_interval = 2;
		}
		else if (s_mui.row == 6 && enter)
		{
			openforge_mission_apply_mode_template(s_mission.map_mode, 1);
		}
		else if (s_mui.row == 7)
		{
			if (left || right)
				s_mui.sel_zst = (s_mui.sel_zst + (right ? 1 : OPENFORGE_MAX_ZOMBIE_STATIONS - 1)) % OPENFORGE_MAX_ZOMBIE_STATIONS;
			else if (enter && s_mui.sel_zst >= 0 && s_mui.sel_zst < OPENFORGE_MAX_ZOMBIE_STATIONS && s_mission.z_stations[s_mui.sel_zst].active)
				s_mission.z_stations[s_mui.sel_zst].active = 0;
		}
		else if (s_mui.row == 8 && enter)
			openforge_mission_add_zombie_station_here(OF_ZST_BARRICADE, 0, 1, 0);
		else if (s_mui.row == 9)
		{
			if (left || right) s_mui.mode_door_zone = (s_mui.mode_door_zone == 2) ? 3 : 2;
			else if (enter) openforge_mission_add_zombie_station_here(OF_ZST_BUY_DOOR, 750, s_mui.mode_door_zone, 0);
		}
		else if (s_mui.row == 10)
		{
			if (left || right) s_mui.mode_wpreset = (s_mui.mode_wpreset + (right ? 1 : 4)) % 5;
			else if (enter) openforge_mission_add_zombie_station_here(OF_ZST_WALL_BUY, 500 + s_mui.mode_wpreset * 150, 1, s_mui.mode_wpreset);
		}
		else if (s_mui.row == 11)
		{
			if (left || right) s_mui.mode_kind_alt = (s_mui.mode_kind_alt + (right ? 1 : 2)) % 3;
			else if (enter) openforge_mission_add_zombie_station_here(s_alt_kinds[s_mui.mode_kind_alt % 3], 0, 1, 0);
		}
		return;
	}

	if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
	{
		struct of_stock_mission_state *sm = openforge_stock_mission_get_mut();
		mission_clamp_stock_sel(sm);
		if (!sm->captured)
			return;
		if (s_mui.map_subtab == 0)
		{
			if (s_mui.row == 0 && (left || right || enter))
				sm->layer_trig = (sm->layer_trig + (left ? 2 : 1)) % 3;
			else if (s_mui.row == 1 && (left || right || enter))
				sm->layer_ai = (sm->layer_ai + (left ? 2 : 1)) % 3;
			else if (s_mui.row == 2 && (left || right || enter))
				sm->layer_fp = !sm->layer_fp;
			else if (s_mui.row == 3 && (left || right || enter))
				sm->layer_cam_drop = !sm->layer_cam_drop;
			else if (s_mui.row == 4 && (left || right || enter))
				s_link_filter_mode = (s_link_filter_mode + (left ? 2 : 1)) % 3;
			else if (s_mui.row == 5 && (left || right || enter))
			{
				openforge_stock_mission_cycle_3d_preset();
				forge_set_status("3D Overlay: %s", openforge_stock_mission_layer_label());
			}
			else if (s_mui.row == 7 && (left || right || enter))
			{
				int bsp_cnt = forge_sections_available() ? forge_sections_count() : 1;
				int cur_bsp = forge_sections_available() ? forge_sections_loaded() : 0;
				if (bsp_cnt > 1)
				{
					int next_bsp = (cur_bsp + (left ? bsp_cnt - 1 : 1)) % bsp_cnt;
					forge_map_settings_set_section(next_bsp);
				}
			}
			else if (s_mui.row == 8 && enter)
			{
				openforge_stock_mission_reset_all_edits();
				forge_set_status("Reset all stock mission edits to original map state");
			}
		}
		else if (s_mui.map_subtab == 1)
		{
			if (s_mui.row == 0 && (left || right) && sm->vol_count > 0)
				s_mui.sel_stock_vol = (s_mui.sel_stock_vol + (right ? 1 : sm->vol_count - 1)) % sm->vol_count;
			else if (s_mui.row == 1 && enter && sm->vol_count > 0)
			{
				struct of_stock_trig_vol const *v = &sm->volumes[s_mui.sel_stock_vol];
				if (sm->layer_trig == 0) sm->layer_trig = 1;
				mission_teleport_camera_to(v->pos, 0.0f, 0.0f, 0, -1);
				forge_set_status("Teleported to trigger volume '%s'", v->name);
			}
			else if (s_mui.row == 2 && (left || right || enter) && sm->vol_count > 0)
			{
				sm->volumes[s_mui.sel_stock_vol].muted = !sm->volumes[s_mui.sel_stock_vol].muted;
				sm->volumes[s_mui.sel_stock_vol].modified = 1;
			}
			else if (s_mui.row == 3 && enter && sm->vol_count > 0)
			{
				int ci = openforge_stock_mission_clone_vol_to_custom(s_mui.sel_stock_vol);
				if (ci >= 0)
					forge_set_status("Cloned '%s' to custom Trigger Volume #%d", sm->volumes[s_mui.sel_stock_vol].name, ci + 1);
				else
					forge_set_status("Custom Trigger Volume limit reached");
			}
			else if (s_mui.row == 4 && enter && sm->vol_count > 0)
			{
				openforge_stock_mission_reset_vol(s_mui.sel_stock_vol);
				forge_set_status("Reset volume '%s' to stock", sm->volumes[s_mui.sel_stock_vol].name);
			}
			else if (s_mui.row == 5 && (left || right) && sm->cam_count > 0)
				s_mui.sel_stock_cam = (s_mui.sel_stock_cam + (right ? 1 : sm->cam_count - 1)) % sm->cam_count;
			else if (s_mui.row == 6 && enter && sm->cam_count > 0)
			{
				struct of_stock_cam_point const *cp = &sm->cam_points[s_mui.sel_stock_cam];
				sm->layer_cam_drop = 1;
				mission_teleport_camera_to(cp->pos, cp->yaw, cp->pitch, 1, -1);
				forge_set_status("Teleported to camera '%s'", cp->name);
			}
			else if (s_mui.row == 7 && enter && sm->cam_count > 0)
			{
				struct of_stock_cam_point *cp = &sm->cam_points[s_mui.sel_stock_cam];
				cp->pos[0] = g_forge.cam_x;
				cp->pos[1] = g_forge.cam_y;
				cp->pos[2] = g_forge.cam_z;
				cp->yaw = g_forge.cam_yaw;
				cp->pitch = g_forge.cam_pitch;
				cp->modified = 1;
				forge_set_status("Captured Forge camera to '%s'", cp->name);
			}
			else if (s_mui.row == 8 && enter && sm->cam_count > 0)
			{
				openforge_stock_mission_reset_cam(s_mui.sel_stock_cam);
				forge_set_status("Reset camera '%s' to stock", sm->cam_points[s_mui.sel_stock_cam].name);
			}
		}
		else if (s_mui.map_subtab == 2)
		{
			struct of_stock_encounter *se = (sm->enc_count > 0) ? &sm->encounters[s_mui.sel_stock_enc] : NULL;
			struct of_stock_squad *sq = (se && se->squad_count > 0) ? &se->squads[s_mui.sel_stock_sq] : NULL;
			if (s_mui.row == 0 && (left || right) && sm->enc_count > 0)
			{
				s_mui.sel_stock_enc = (s_mui.sel_stock_enc + (right ? 1 : sm->enc_count - 1)) % sm->enc_count;
				s_mui.sel_stock_sq = 0;
			}
			else if (s_mui.row == 1 && (left || right) && se && se->squad_count > 0)
				s_mui.sel_stock_sq = (s_mui.sel_stock_sq + (right ? 1 : se->squad_count - 1)) % se->squad_count;
			else if (s_mui.row == 2 && enter && se)
			{
				float const *tpos = NULL;
				if (sq && sq->start_count > 0)
					tpos = sq->starts[0].pos;
				else if (se->fire_pos_count > 0)
					tpos = se->fire_pos[0].pos;
				if (tpos)
				{
					if (sm->layer_ai == 0) sm->layer_ai = 1;
					mission_teleport_camera_to(tpos, 0.0f, 0.0f, 0, se->bsp_index);
					forge_set_status("Teleported to '%s' (BSP %d)", se->name, se->bsp_index);
				}
				else
					forge_set_status("Encounter '%s' has no spawn/fire coordinates", se->name);
			}
			else if (s_mui.row == 3 && se)
			{
				if (enter && sq)
				{
					sq->muted = !sq->muted;
					sq->modified = 1;
				}
				else if ((left || right))
				{
					se->muted = !se->muted;
					se->modified = 1;
				}
			}
			else if (s_mui.row == 4 && sq)
			{
				if (enter)
				{
					scan_actv_choices();
					if (s_actv_choice_count > 0)
					{
						s_mui.actv_pick_open = 1;
						s_mui.actv_pick_for_stock = 1;
						s_mui.actv_pick_cursor = 0;
					}
				}
				else if (left || right)
				{
					sq->override_actor_path[0] = '\0';
					sq->override_actor_source_map[0] = '\0';
					sq->modified = 1;
				}
			}
			else if (s_mui.row == 5 && (left || right) && sq)
			{
				sq->max_count += right ? 1 : -1;
				if (sq->max_count < 0) sq->max_count = 0;
				if (sq->max_count > 32) sq->max_count = 32;
				if (sq->min_count > sq->max_count) sq->min_count = sq->max_count;
				sq->modified = 1;
			}
			else if (s_mui.row == 6 && (left || right) && sq)
			{
				sq->respawn_total += right ? 1 : -1;
				if (sq->respawn_total < 0) sq->respawn_total = 0;
				if (sq->respawn_total > 99) sq->respawn_total = 99;
				sq->modified = 1;
			}
			else if (s_mui.row == 7 && (left || right) && se)
			{
				se->team_index = (se->team_index + (right ? 1 : 5)) % 6;
				se->modified = 1;
			}
			else if (s_mui.row == 8 && enter && se)
			{
				int ci = openforge_stock_mission_clone_enc_to_custom(s_mui.sel_stock_enc);
				if (ci >= 0)
					forge_set_status("Cloned '%s' to custom AI Encounter #%d", se->name, ci + 1);
				else
					forge_set_status("Custom AI Encounter limit reached");
			}
			else if (s_mui.row == 9 && enter && se && sq)
			{
				openforge_stock_mission_reset_squad(s_mui.sel_stock_enc, s_mui.sel_stock_sq);
				forge_set_status("Reset squad '%s' to stock", sq->name);
			}
		}
		else if (s_mui.map_subtab == 3)
		{
			struct of_stock_script *scr = (sm->script_count > 0) ? &sm->scripts[s_mui.sel_stock_script] : NULL;
			struct of_stock_rec_anim *rec = (sm->rec_count > 0) ? &sm->rec_anims[s_mui.sel_stock_rec] : NULL;
			if (s_mui.row == 0 && (left || right) && sm->script_count > 0)
				s_mui.sel_stock_script = (s_mui.sel_stock_script + (right ? 1 : sm->script_count - 1)) % sm->script_count;
			else if (s_mui.row == 2 && (left || right || enter) && scr)
			{
				if (scr->orig_script_type == 0 || scr->orig_script_type == 1 || scr->orig_script_type == 2)
				{
					scr->disabled = !scr->disabled;
					forge_set_status("Script '%s' %s", scr->name, scr->disabled ? "MUTED" : "ACTIVE");
				}
				else
					forge_set_status("Static/Stub script '%s' cannot be muted safely", scr->name);
			}
			else if (s_mui.row == 4 && (left || right) && sm->rec_count > 0)
				s_mui.sel_stock_rec = (s_mui.sel_stock_rec + (right ? 1 : sm->rec_count - 1)) % sm->rec_count;
			else if (s_mui.row == 5 && enter && rec)
			{
				if (rec->has_vehicle_pos)
				{
					sm->layer_cam_drop = 1;
					mission_teleport_camera_to(rec->paired_vehicle_pos, 0.0f, 0.0f, 0, -1);
					forge_set_status("Teleported to dropship '%s'", rec->paired_vehicle_name);
				}
				else
					forge_set_status("No vehicle placement found for '%s'", rec->name);
			}
			else if (s_mui.row == 6 && rec)
			{
				if (enter)
				{
					int ri = openforge_stock_mission_create_route_for_rec(s_mui.sel_stock_rec);
					if (ri >= 0)
					{
						s_mui.sel_route = ri;
						forge_set_status("Created custom route #%02d for '%s' ([DRP] tab)", ri, rec->name);
					}
					else
						forge_set_status("Custom Dropship Route limit reached");
				}
				else if (left || right)
				{
					if (rec->replace_route_idx >= 0)
					{
						rec->replace_route_idx = -1;
						rec->modified = 1;
					}
					else if (s_mission.routes[s_mui.sel_route].active)
					{
						rec->replace_route_idx = s_mui.sel_route;
						rec->modified = 1;
					}
				}
			}
			else if (s_mui.row == 7 && (left || right || enter) && rec)
			{
				rec->muted = !rec->muted;
				rec->modified = 1;
			}
		}
		return;
	}

	if (s_mui.tab == OPENFORGE_MISSION_TAB_TRIGGERS)
	{
		struct openforge_trigger_entry *tr = &s_mission.triggers[s_mui.sel_trig];
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_trig = (s_mui.sel_trig + (right ? 1 : OPENFORGE_MAX_TRIGGERS - 1)) % OPENFORGE_MAX_TRIGGERS;
		else if (s_mui.row == 1 && (left || right))
		{
			tr->channel_id = (tr->channel_id + (right ? 1 : 63)) % 64;
		}
		else if (s_mui.row == 2 && enter)
			add_quick_build_vol_ai_pair();
		else if (s_mui.row == 3 && enter)
			add_trigger_volume_here(0);
		else if (s_mui.row == 4 && enter)
			add_trigger_volume_here(1);
		else if (s_mui.row == 5 && (left || right || enter))
		{
			if (!tr->active)
			{
				memset(tr, 0, sizeof(*tr));
				tr->active = 1;
				tr->channel_id = s_mui.sel_trig;
				tr->one_shot = 1;
				tr->enabled = 1;
				tr->cond_type = OF_COND_PLAYER_IN_VOLUME;
				snprintf(tr->name, sizeof(tr->name), "trig_%02d", s_mui.sel_trig);
			}
			else
				tr->cond_type = (tr->cond_type + (left ? OF_COND_COUNT - 1 : 1)) % OF_COND_COUNT;
			if (!tr->target_name[0]) ms_cycle_trig_target(tr, 1, 0);
		}
		else if (s_mui.row == 6 && (left || right || enter))
		{
			tr->active = 1;
			tr->enabled = 1;
			tr->actions[0].active = 1;
			tr->actions[0].action_type = (tr->actions[0].action_type + (left ? OF_ACT_COUNT - 1 : 1)) % OF_ACT_COUNT;
			ms_cycle_trig_target(tr, 0, 1);
		}
		else if (s_mui.row == 7 && (left || right || enter))
		{
			if (!tr->active)
			{
				memset(tr, 0, sizeof(*tr));
				tr->active = 1;
				tr->channel_id = s_mui.sel_trig;
				tr->one_shot = 1;
				tr->enabled = 1;
				snprintf(tr->name, sizeof(tr->name), "trig_%02d", s_mui.sel_trig);
			}
			ms_cycle_trig_target(tr, left ? -1 : 1, 0);
		}
		else if (s_mui.row == 8 && (left || right || enter))
		{
			tr->active = 1;
			tr->enabled = 1;
			tr->actions[0].active = 1;
			ms_cycle_trig_target(tr, left ? -1 : 1, 1);
		}
		else if (s_mui.row == 9)
		{
			if (left || right)
			{
				tr->delay_sec += right ? 0.5f : -0.5f;
				if (tr->delay_sec < 0.0f) tr->delay_sec = 0.0f;
			}
			else if (enter)
				tr->enabled = !tr->enabled;
		}
		else if (s_mui.row == 10 && enter)
			openforge_mission_test_active_trigger();
		else if (s_mui.row == 11 && enter)
			memset(tr, 0, sizeof(*tr));
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		struct openforge_ai_encounter_entry *e = &s_mission.encounters[s_mui.sel_enc];
		struct openforge_ai_squad_entry *sq = &e->squads[0];
		if (s_mui.actv_pick_open)
		{
			if (s_actv_choice_count > 0)
			{
				if (up) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + s_actv_choice_count - 1) % s_actv_choice_count;
				if (down) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + 1) % s_actv_choice_count;
			}
			if (enter && s_actv_choice_count > 0)
			{
				sq->active = 1;
				snprintf(sq->actor_tag_path, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].tag_path);
				snprintf(sq->actor_source_map, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].source_map);
				s_mui.actv_pick_open = 0;
			}
			return;
		}
		if (s_mui.ai_subtab == 0)
		{
			if (s_mui.row == 0 && (left || right))
				s_mui.sel_enc = (s_mui.sel_enc + (right ? 1 : OPENFORGE_MAX_ENCOUNTERS - 1)) % OPENFORGE_MAX_ENCOUNTERS;
			else if (s_mui.row == 1 && enter)
				add_encounter_here();
			else if (s_mui.row == 2 && enter)
			{
				scan_actv_choices();
				if (s_actv_choice_count > 0)
				{
					s_mui.actv_pick_open = 1;
					s_mui.actv_pick_cursor = 0;
				}
			}
			else if (s_mui.row == 3 && (left || right) && e->active)
				e->team_index = (e->team_index + (right ? 1 : 4)) % 5;
			else if (s_mui.row == 4 && (left || right) && e->active)
			{
				sq->max_count += right ? 1 : -1;
				if (sq->max_count < 1) sq->max_count = 1;
				if (sq->max_count > 16) sq->max_count = 16;
				sq->min_count = sq->max_count;
			}
			else if (s_mui.row == 5 && enter && e->active)
			{
				int fp;
				for (fp = 0; fp < OPENFORGE_MAX_FIRE_POS; fp++)
				{
					if (!e->fire_pos[fp].active)
					{
						e->fire_pos[fp].active = 1;
						e->fire_pos[fp].pos[0] = g_forge.cam_x;
						e->fire_pos[fp].pos[1] = g_forge.cam_y;
						e->fire_pos[fp].pos[2] = g_forge.cam_z;
						e->fire_pos[fp].group_letter = 0;
						forge_set_status("Added Firing Position %d to '%s'", fp + 1, e->name);
						break;
					}
				}
			}
			else if (s_mui.row == 6)
			{
				if (enter && e->active)
					openforge_mission_save_squad_template(s_mui.sel_enc, 0, "sq_template");
				else if (left || right)
					openforge_mission_load_squad_template(s_mui.sel_enc, 0, "sq_template");
			}
			else if (s_mui.row == 7 && enter)
				memset(e, 0, sizeof(*e));
		}
		else if (s_mui.ai_subtab == 1)
		{
			struct of_squad_diff_profile *dp = &sq->diff[s_mui.diff_sel % OF_DIFF_COUNT];
			if (s_mui.row == 0 && (left || right))
				s_mui.diff_sel = (s_mui.diff_sel + (right ? 1 : OF_DIFF_COUNT - 1)) % OF_DIFF_COUNT;
			else if (s_mui.row == 1 && (left || right || enter) && e->active)
			{
				dp->enabled = !dp->enabled;
				if (dp->enabled && dp->count <= 0)
					dp->count = sq->max_count > 0 ? sq->max_count : 3;
			}
			else if (s_mui.row == 2 && (left || right) && e->active)
			{
				dp->enabled = 1;
				dp->count += right ? 1 : -1;
				if (dp->count < 0) dp->count = 0;
				if (dp->count > 16) dp->count = 16;
			}
			else if (s_mui.row == 3 && (left || right || enter) && e->active)
			{
				scan_actv_choices();
				if (enter)
				{
					dp->actor_tag_path[0] = '\0';
					dp->actor_source_map[0] = '\0';
				}
				else if (s_actv_choice_count > 0)
				{
					int ci = 0, k;
					for (k = 0; k < s_actv_choice_count; k++)
						if (_stricmp(s_actv_choices[k].tag_path, dp->actor_tag_path) == 0) { ci = k; break; }
					ci = (ci + (right ? 1 : s_actv_choice_count - 1)) % s_actv_choice_count;
					dp->enabled = 1;
					snprintf(dp->actor_tag_path, sizeof(dp->actor_tag_path), "%s", s_actv_choices[ci].tag_path);
					snprintf(dp->actor_source_map, sizeof(dp->actor_source_map), "%s", s_actv_choices[ci].source_map);
				}
			}
			else if (s_mui.row == 4 && (left || right || enter) && e->active)
			{
				int cur = 0, k;
				for (k = 0; k < 6; k++)
					if (_stricmp(dp->vehicle_tag_path, s_crew_vehi_presets[k]) == 0) { cur = k; break; }
				cur = (cur + (left ? 5 : 1)) % 6;
				snprintf(dp->vehicle_tag_path, sizeof(dp->vehicle_tag_path), "%s", s_crew_vehi_presets[cur]);
			}
			else if (s_mui.row == 5 && (left || right || enter) && e->active)
			{
				int cur = 0, k;
				for (k = 0; k < 3; k++)
					if (_stricmp(dp->vehicle_seat, s_crew_seat_presets[k]) == 0) { cur = k; break; }
				cur = (cur + (left ? 2 : 1)) % 3;
				snprintf(dp->vehicle_seat, sizeof(dp->vehicle_seat), "%s", s_crew_seat_presets[cur]);
			}
		}
		else
		{
			if (s_mui.row == 0 && (left || right || enter) && e->active)
			{
				sq->vehicle_crewed = !sq->vehicle_crewed;
				if (sq->vehicle_crewed && !sq->crew_vehicle_name[0])
					snprintf(sq->crew_vehicle_name, sizeof(sq->crew_vehicle_name), "crew_veh_%02d", s_mui.sel_enc);
			}
			else if (s_mui.row == 1 && (left || right) && e->active)
			{
				int idx = atoi(sq->crew_vehicle_name + 9);
				idx = (idx + (right ? 1 : 7)) % 8;
				snprintf(sq->crew_vehicle_name, sizeof(sq->crew_vehicle_name), "crew_veh_%02d", idx);
			}
			else if (s_mui.row == 2 && (left || right) && e->active)
			{
				int span = OPENFORGE_MAX_ENCOUNTERS + 1;
				int cur = sq->ambient_target_enc + 1;
				cur = (cur + (right ? 1 : span - 1)) % span;
				sq->ambient_target_enc = cur - 1;
			}
			else if (s_mui.row == 3 && (left || right || enter) && e->active)
				sq->ambient_sight_disabled = !sq->ambient_sight_disabled;
			else if (s_mui.row == 4 && (left || right) && e->active)
			{
				sq->reinforce_threshold += right ? 1 : -1;
				if (sq->reinforce_threshold < 0) sq->reinforce_threshold = 0;
				if (sq->reinforce_threshold > 16) sq->reinforce_threshold = 16;
			}
			else if (s_mui.row == 5 && (left || right) && e->active)
			{
				int span = 17;
				int cur = sq->reinforce_channel + 1;
				cur = (cur + (right ? 1 : span - 1)) % span;
				sq->reinforce_channel = cur - 1;
			}
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_CUTSCENES)
	{
		struct openforge_cam_point_entry *cp = &s_mission.cam_points[s_mui.sel_cam];
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_cam = (s_mui.sel_cam + (right ? 1 : OPENFORGE_MAX_CAM_POINTS - 1)) % OPENFORGE_MAX_CAM_POINTS;
		else if (s_mui.row == 1 && enter)
			add_camera_point_here();
		else if (s_mui.row == 2 && (left || right) && cp->active)
		{
			cp->fov += right ? 5.0f : -5.0f;
			if (cp->fov < 30.0f) cp->fov = 30.0f;
			if (cp->fov > 120.0f) cp->fov = 120.0f;
		}
		else if (s_mui.row == 3 && (left || right) && cp->active)
		{
			cp->move_ticks += right ? 15 : -15;
			if (cp->move_ticks < 15) cp->move_ticks = 15;
		}
		else if (s_mui.row == 4 && (left || right) && cp->active)
		{
			cp->linger_ticks += right ? 15 : -15;
			if (cp->linger_ticks < 0) cp->linger_ticks = 0;
		}
		else if (s_mui.row == 5 && (left || right || enter) && cp->active)
		{
			int cnt = OPENFORGE_MAX_AUDIO_CLIPS;
			int span = cnt + 1;
			int k;
			for (k = 1; k <= span; k++)
			{
				int cand = ((cp->audio_clip_idx + 1 + (left ? -k : k)) % span + span) % span - 1;
				if (cand == -1 || openforge_audio_get(cand))
				{
					cp->audio_clip_idx = cand;
					break;
				}
			}
		}
		else if (s_mui.row == 6 && enter)
		{
			g_forge.active_modal = _forge_modal_none;
			openforge_mission_timeline_toggle();
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_DROPSHIPS)
	{
		struct openforge_dropship_route *r = &s_mission.routes[s_mui.sel_route];
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_route = (s_mui.sel_route + (right ? 1 : OPENFORGE_MAX_DROPSHIP_ROUTES - 1)) % OPENFORGE_MAX_DROPSHIP_ROUTES;
		else if (s_mui.row == 1 && enter)
			add_dropship_waypoint_here();
		else if (s_mui.row == 2 && (left || right || enter) && r->active)
			r->is_flying = !r->is_flying;
		else if (s_mui.row == 3 && (left || right || enter) && r->active)
			r->unload_mode = (r->unload_mode + (left ? 2 : 1)) % 3;
		else if (s_mui.row == 4 && (left || right) && r->active)
		{
			if (r->max_turn_rate <= 0.1f) r->max_turn_rate = 1.8f;
			r->max_turn_rate += right ? 0.2f : -0.2f;
			if (r->max_turn_rate < 0.4f) r->max_turn_rate = 0.4f;
			if (r->max_turn_rate > 4.0f) r->max_turn_rate = 4.0f;
		}
		else if (s_mui.row == 5 && (left || right || enter) && r->active)
			r->delete_at_end = !r->delete_at_end;
		else if (s_mui.row == 6 && enter && r->active)
		{
			snprintf(r->cargo_encounter, sizeof(r->cargo_encounter), "%s",
				s_mission.encounters[s_mui.sel_enc].active ? s_mission.encounters[s_mui.sel_enc].name : "enc_00");
			snprintf(r->cargo_squad, sizeof(r->cargo_squad), "sq_alpha");
		}
		else if (s_mui.row == 7 && enter)
			memset(r, 0, sizeof(*r));
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AUDIO)
	{
		char files[32][512];
		int fc = openforge_audio_scan_import_folder(files, 32);
		if (s_stock_snd_cat != s_mui.snd_cat)
			scan_stock_sound_choices(s_mui.snd_cat);
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_audio = (s_mui.sel_audio + (right ? 1 : OPENFORGE_MAX_AUDIO_CLIPS - 1)) % OPENFORGE_MAX_AUDIO_CLIPS;
		else if (s_mui.row == 1 && (left || right || enter))
		{
			s_mui.snd_source = !s_mui.snd_source;
			if (s_mui.snd_source && s_stock_snd_cat != s_mui.snd_cat)
				scan_stock_sound_choices(s_mui.snd_cat);
		}
		else if (s_mui.row == 2)
		{
			if (s_mui.snd_source == 0)
			{
				if (enter)
				{
					if (fc > 0)
					{
						char err[128];
						int idx = -1;
						if (openforge_audio_import_file(files[s_mui.sel_audio % fc], NULL, 0, "", &idx, err, sizeof(err)))
						{
							s_mui.sel_audio = idx;
							forge_set_status("Imported WAV/OGG clip #%d (Xbox ADPCM)", idx);
						}
						else
							forge_set_status("Audio Import Error: %s", err);
					}
					else
						forge_set_status("Place .wav / .ogg files in OpenForge/audio_imports/");
				}
			}
			else if (left || right || enter)
			{
				s_mui.snd_cat = (s_mui.snd_cat + (left ? 4 : 1)) % 5;
				scan_stock_sound_choices(s_mui.snd_cat);
			}
		}
		else if (s_mui.row == 3 && s_mui.snd_source == 1 && s_stock_snd_count > 0)
		{
			if (left || right)
				s_mui.sel_stock_snd = (s_mui.sel_stock_snd + (right ? 1 : s_stock_snd_count - 1)) % s_stock_snd_count;
			else if (enter)
			{
				struct of_stock_snd_choice const *ss = &s_stock_snd[s_mui.sel_stock_snd];
				char err[128];
				int idx = -1;
				if (openforge_audio_add_stock_tag(ss->group_tag, ss->tag_path, ss->source_map[0] ? ss->source_map : NULL, &idx, err, sizeof(err)))
				{
					s_mui.sel_audio = idx;
					forge_set_status("Added Stock Sound #%d (%s)", idx, ss->tag_path);
				}
				else
					forge_set_status("Stock Sound Error: %s", err);
			}
		}
		else if (s_mui.row == 4 && enter)
		{
			if (s_mui.snd_source == 1 && s_stock_snd_count > 0)
			{
				struct of_stock_snd_choice const *ss = &s_stock_snd[s_mui.sel_stock_snd];
				if (!openforge_audio_audition_stock_tag(ss->group_tag, ss->tag_path, ss->source_map[0] ? ss->source_map : NULL))
					forge_set_status("Unable to audition stock sound: %s", ss->tag_path);
			}
			else if (!openforge_audio_audition(s_mui.sel_audio))
				forge_set_status("No audio clip loaded in slot #%d", s_mui.sel_audio);
		}
		else if (s_mui.row == 5 && (left || right || enter))
		{
			struct openforge_audio_clip *ac = openforge_audio_get_mut(s_mui.sel_audio);
			if (ac) ac->is_looping_music = !ac->is_looping_music;
		}
		else if (s_mui.row == 6 && enter)
		{
			openforge_audio_remove(s_mui.sel_audio);
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_BSP_FLOW)
	{
		int bsp_cnt = forge_sections_available() ? forge_sections_count() : 1;
		int cur_bsp = forge_sections_available() ? forge_sections_loaded() : 0;
		if (s_mui.row == 0 && (left || right || enter) && bsp_cnt > 1)
		{
			int next_bsp = (cur_bsp + (left ? bsp_cnt - 1 : 1)) % bsp_cnt;
			forge_map_settings_set_section(next_bsp);
		}
		else if (s_mui.row == 1 && (left || right || enter))
			s_mission.script_mode = !s_mission.script_mode;
		else if (s_mui.row == 2 && (left || right || enter))
		{
			s_mission.scenario_type_override = (s_mission.scenario_type_override == -1) ? 0 :
				(s_mission.scenario_type_override == 0) ? 1 : -1;
		}
		else if (s_mui.row == 3 && (left || right || enter))
			s_mission.append_custom_hsc = !s_mission.append_custom_hsc;
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_HALOSCRIPT)
	{
		if (s_mui.row == 0 && enter)
			refresh_hs_preview();
		else if (s_mui.row == 1 && (left || right))
		{
			s_mui.hs_scroll_line += right ? 3 : -3;
			if (s_mui.hs_scroll_line < 0) s_mui.hs_scroll_line = 0;
		}
	}
}

void openforge_mission_draw_3d_labels(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	static char const *const s_wb_short[5] = { "SHOTGUN", "SNIPER", "ROCKET", "NEEDLER", "PLASMA" };
	int i, drawn = 0;
	float max_d2 = 35.0f * 35.0f;
	ensure_mission_init();

	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS && drawn < 18; i++)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[i];
		float dx, dy, dz;
		real_point3d wp;
		real_point2d sp;
		char lbl[48];
		uint32_t col = 0xFF6EC6FFu;
		if (!st->active) continue;
		dx = st->pos[0] - render.camera.position.x;
		dy = st->pos[1] - render.camera.position.y;
		dz = st->pos[2] - render.camera.position.z;
		if (dx * dx + dy * dy + dz * dz > max_d2) continue;
		wp.x = st->pos[0]; wp.y = st->pos[1]; wp.z = st->pos[2] + 1.05f;
		if (!render_camera_world_to_screen(&render.camera, &render.frustum, &wp, &sp)) continue;
		switch (st->kind)
		{
		case OF_ZST_BARRICADE: snprintf(lbl, sizeof(lbl), "BARRICADE"); col = 0xFFFFB040u; break;
		case OF_ZST_BUY_DOOR: snprintf(lbl, sizeof(lbl), "BUY DOOR %dP [Z%d]", st->cost, st->zone_id); col = 0xFF40E0FFu; break;
		case OF_ZST_WALL_BUY: snprintf(lbl, sizeof(lbl), "%s %dP", s_wb_short[st->weapon_preset % 5], st->cost); col = 0xFF54FF88u; break;
		case OF_ZST_MYSTERY_BOX: snprintf(lbl, sizeof(lbl), "MYSTERY BOX %dP", st->cost); col = 0xFFE070FFu; break;
		case OF_ZST_POWER_SWITCH: snprintf(lbl, sizeof(lbl), "POWER SWITCH"); col = 0xFFFFFF40u; break;
		case OF_ZST_JUGGERNOG: snprintf(lbl, sizeof(lbl), "JUGGERNOG %dP", st->cost); col = 0xFFFF5050u; break;
		case OF_ZST_PACK_A_PUNCH: snprintf(lbl, sizeof(lbl), "PACK-A-PUNCH %dP", st->cost); col = 0xFFFF8820u; break;
		default: snprintf(lbl, sizeof(lbl), "STATION %dP", st->cost); col = 0xFF90D0FFu; break;
		}
		{
			short sx = (short)(win_x0 + (short)(sp.x + 0.5f));
			short sy = (short)(win_y0 + (short)(sp.y + 0.5f));
			if (sx >= win_x0 + 24 && sx <= win_x1 - 24 && sy >= win_y0 + 14 && sy <= win_y1 - 14)
			{
				openforge_ui_draw_rect((short)(sx - 68), (short)(sy - 20), (short)(sx + 68), (short)(sy - 2), 0xA808101Eu);
				openforge_ui_draw_str_box(0, font_index, (short)(sx - 110), (short)(sy - 20), (short)(sx + 110), (short)(sy + 4), 2, lbl, col);
				drawn++;
			}
		}
	}

	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES && drawn < 18; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		float dx, dy, dz;
		real_point3d wp;
		real_point2d sp;
		char lbl[48];
		if (!v->active) continue;
		dx = v->pos[0] - render.camera.position.x;
		dy = v->pos[1] - render.camera.position.y;
		dz = v->pos[2] - render.camera.position.z;
		if (dx * dx + dy * dy + dz * dz > max_d2) continue;
		wp.x = v->pos[0]; wp.y = v->pos[1]; wp.z = v->pos[2] + v->extents[2] * 0.5f + 0.4f;
		if (!render_camera_world_to_screen(&render.camera, &render.frustum, &wp, &sp)) continue;
		snprintf(lbl, sizeof(lbl), "%s: %s", v->is_kill_volume ? "KILL" : "VOL", v->name);
		{
			short sx = (short)(win_x0 + (short)(sp.x + 0.5f));
			short sy = (short)(win_y0 + (short)(sp.y + 0.5f));
			if (sx >= win_x0 + 24 && sx <= win_x1 - 24 && sy >= win_y0 + 14 && sy <= win_y1 - 14)
			{
				openforge_ui_draw_rect((short)(sx - 64), (short)(sy - 20), (short)(sx + 64), (short)(sy - 2), 0xA808101Eu);
				openforge_ui_draw_str_box(0, font_index, (short)(sx - 100), (short)(sy - 20), (short)(sx + 100), (short)(sy + 4), 2,
					lbl, v->is_kill_volume ? 0xFFFF5050u : 0xFF40E0FFu);
				drawn++;
			}
		}
	}

	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS && drawn < 18; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		float dx, dy, dz;
		real_point3d wp;
		real_point2d sp;
		char lbl[48];
		if (!e->active || !e->squads[0].active || !e->squads[0].starts[0].active) continue;
		dx = e->squads[0].starts[0].pos[0] - render.camera.position.x;
		dy = e->squads[0].starts[0].pos[1] - render.camera.position.y;
		dz = e->squads[0].starts[0].pos[2] - render.camera.position.z;
		if (dx * dx + dy * dy + dz * dz > max_d2) continue;
		wp.x = e->squads[0].starts[0].pos[0];
		wp.y = e->squads[0].starts[0].pos[1];
		wp.z = e->squads[0].starts[0].pos[2] + 1.15f;
		if (!render_camera_world_to_screen(&render.camera, &render.frustum, &wp, &sp)) continue;
		snprintf(lbl, sizeof(lbl), "AI: %s (%d)", e->name, e->squads[0].max_count);
		{
			short sx = (short)(win_x0 + (short)(sp.x + 0.5f));
			short sy = (short)(win_y0 + (short)(sp.y + 0.5f));
			if (sx >= win_x0 + 24 && sx <= win_x1 - 24 && sy >= win_y0 + 14 && sy <= win_y1 - 14)
			{
				openforge_ui_draw_rect((short)(sx - 68), (short)(sy - 20), (short)(sx + 68), (short)(sy - 2), 0xA808101Eu);
				openforge_ui_draw_str_box(0, font_index, (short)(sx - 110), (short)(sy - 20), (short)(sx + 110), (short)(sy + 4), 2, lbl, 0xFFFFC824u);
				drawn++;
			}
		}
	}
}

void openforge_mission_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	static char const *const s_ui_tabs[OPENFORGE_MISSION_TAB_COUNT + 1] = {
		"MODE", "STOCK MAP", "TRIGGERS", "AI SQUADS", "CAMERAS", "DROPSHIPS", "AUDIO", "SECTIONS", "SCRIPTS", NULL
	};
	static char const *const s_map_sub_names[4] = { "3D LAYERS", "TRIGGERS & CAMERAS", "STOCK AI", "SCRIPTS & SHIPS" };
	static char const *const s_sub_names[3] = { "GENERAL", "DIFFICULTY", "CREW & REINFORCE" };
	static char const *const s_diff_names[OF_DIFF_COUNT] = { "EASY", "NORMAL", "HEROIC", "LEGENDARY" };
	static char const *const s_unload_names[3] = { "ALL AT ONCE", "STAGGERED", "HOVER + DELAY" };
	int use_subbar = !s_mui.actv_pick_open &&
		(s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP || s_mui.tab == OPENFORGE_MISSION_TAB_AI);
	int i, max_r, lbl_max_px, val_max_px;
	int nv = 0, nt = 0, ne = 0, nz = 0, na = 0;
	char hdr_r[64];
	char status_line[160];
	char const *footer_hint;

	ensure_mission_init();
	mission_clamp_stock_sel(openforge_stock_mission_get());
	{
		int ii;
		for (ii = 0; ii < OPENFORGE_MAX_TRIG_VOLUMES; ii++) if (s_mission.volumes[ii].active) nv++;
		for (ii = 0; ii < OPENFORGE_MAX_TRIGGERS; ii++) if (s_mission.triggers[ii].active) nt++;
		for (ii = 0; ii < OPENFORGE_MAX_ENCOUNTERS; ii++) if (s_mission.encounters[ii].active) ne++;
		for (ii = 0; ii < OPENFORGE_MAX_ZOMBIE_STATIONS; ii++) if (s_mission.z_stations[ii].active) nz++;
		for (ii = 0; ii < OPENFORGE_MAX_AUDIO_CLIPS; ii++) if (openforge_audio_get(ii)) na++;
		openforge_debug_set_scenario_stats(nv, nt, ne, nz, na, 0, s_mission.map_mode,
			(uint32_t)openforge_hs_estimated_node_count());
	}
	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_LEFT_COMPACT, OPENFORGE_MISSION_TAB_COUNT, 0, use_subbar, &lay);
	if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
	{
		char bnm[48] = "MAIN BSP";
		int cur_b = forge_sections_available() ? forge_sections_loaded() : 0;
		int tot_b = forge_sections_available() ? forge_sections_count() : 1;
		if (forge_sections_available())
			forge_sections_name(cur_b, bnm, sizeof(bnm));
		snprintf(hdr_r, sizeof(hdr_r), "%s", openforge_stock_mission_layer_label());
		snprintf(status_line, sizeof(status_line), "LAYER: %s  |  BSP %d/%d (%s)  |  SUB-TAB %d/4: %s",
			openforge_stock_mission_layer_label(), cur_b + 1, tot_b, bnm,
			(s_mui.map_subtab % 4) + 1, s_map_sub_names[s_mui.map_subtab % 4]);
		footer_hint = "[Q/E/TAB] TAB   [1-4 / CLICK] SUB-TAB   [ENTER] ACT   [J] 3D LAYER   [ESC] CLOSE";
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		snprintf(hdr_r, sizeof(hdr_r), "CHANNEL %02d", openforge_mission_selected_channel());
		snprintf(status_line, sizeof(status_line), "CHANNEL %02d  |  ENCOUNTERS: %d  |  SUB-TAB %d/3: %s",
			openforge_mission_selected_channel(), ne,
			(s_mui.ai_subtab % 3) + 1, s_sub_names[s_mui.ai_subtab % 3]);
		footer_hint = "[Q/E/TAB] TAB   [1-3 / CLICK] SUB-TAB   [ENTER] ACT   [T] TEST   [ESC] CLOSE";
	}
	else
	{
		snprintf(hdr_r, sizeof(hdr_r), "CHANNEL %02d", openforge_mission_selected_channel());
		snprintf(status_line, sizeof(status_line), "CHANNEL %02d  |  %d VOLUMES   %d TRIGGERS   %d SQUADS   %d AUDIO",
			openforge_mission_selected_channel(), nv, nt, ne, na);
		footer_hint = "[Q/E/TAB] TAB   [ARROWS] NAVIGATE   [ENTER] ACT   [T] TEST   [ESC] CLOSE";
	}
	of_panel_draw_frame(&lay, font_index, "MISSION STUDIO [F8]", hdr_r, s_ui_tabs, s_mui.tab,
		status_line, footer_hint);

	if (lay.tab_count > 1)
	{
		for (i = 0; i < lay.tab_count; i++)
		{
			forge_ui_register_mission_hit(FORGE_MISSION_HIT_TAB, i,
				lay.tab_rects[i].x0, lay.tab_rects[i].y0, lay.tab_rects[i].x1, lay.tab_rects[i].y1);
		}
	}

	if (use_subbar)
	{
		if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
		{
			short sb_w = (short)(lay.subbar_rect.x1 - lay.subbar_rect.x0 - 8);
			short sw = (short)(sb_w / 4);
			for (i = 0; i < 4; i++)
			{
				short sx0 = (short)(lay.subbar_rect.x0 + 4 + i * sw);
				short bw = (i == 3) ? (short)(lay.subbar_rect.x1 - 4 - sx0) : (short)(sw - 3);
				short sy0 = (short)(lay.subbar_rect.y0 + 1);
				short bh = (short)(lay.subbar_rect.y1 - lay.subbar_rect.y0 - 2);
				openforge_ui_draw_button(font_index, sx0, sy0, bw, bh,
					i == s_mui.map_subtab, s_map_sub_names[i]);
				forge_ui_register_mission_hit(FORGE_MISSION_HIT_SUBTAB, i,
					sx0, sy0, (short)(sx0 + bw), (short)(sy0 + bh));
			}
		}
		else
		{
			short sb_w = (short)(lay.subbar_rect.x1 - lay.subbar_rect.x0 - 8);
			short sw = (short)(sb_w / 3);
			for (i = 0; i < 3; i++)
			{
				short sx0 = (short)(lay.subbar_rect.x0 + 4 + i * sw);
				short bw = (i == 2) ? (short)(lay.subbar_rect.x1 - 4 - sx0) : (short)(sw - 3);
				short sy0 = (short)(lay.subbar_rect.y0 + 1);
				short bh = (short)(lay.subbar_rect.y1 - lay.subbar_rect.y0 - 2);
				openforge_ui_draw_button(font_index, sx0, sy0, bw, bh,
					i == s_mui.ai_subtab, s_sub_names[i]);
				forge_ui_register_mission_hit(FORGE_MISSION_HIT_SUBTAB, i,
					sx0, sy0, (short)(sx0 + bw), (short)(sy0 + bh));
			}
		}
	}

	if (s_mui.actv_pick_open &&
		(s_mui.tab == OPENFORGE_MISSION_TAB_AI || s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP))
	{
		int vis = lay.max_visible_rows > 0 ? lay.max_visible_rows : 8;
		int start = (s_mui.actv_pick_cursor >= vis) ? (s_mui.actv_pick_cursor - vis + 1) : 0;
		for (i = 0; i < vis && (start + i) < s_actv_choice_count; i++)
		{
			int idx = start + i;
			int sel = (idx == s_mui.actv_pick_cursor);
			char fit[96];
			short ry0 = (short)(lay.list_rect.y0 + i * lay.row_height);
			short ry1 = (short)(ry0 + lay.row_height - 3);
			of_panel_truncate_text(s_actv_choices[idx].tag_path,
				(int)(lay.list_rect.x1 - lay.list_rect.x0 - 24), 0, fit, sizeof(fit));
			of_panel_draw_row(&lay, font_index, i, sel, fit, "", sel ? 0xFFFFFFFFu : 0xFF6EC6FFu);
			forge_ui_register_mission_hit(FORGE_MISSION_HIT_ROW, idx,
				lay.list_rect.x0, ry0, (short)(lay.scrollbar_rect.x0 - 2), ry1);
		}
		of_panel_draw_scrollbar(&lay, s_actv_choice_count, start);
		return;
	}

	if (s_mui.tab == OPENFORGE_MISSION_TAB_HALOSCRIPT)
	{
		char const *line_ptr = s_mui.hs_preview_buf;
		int skip = s_mui.hs_scroll_line;
		int row_i;
		int vis = lay.max_visible_rows > 0 ? lay.max_visible_rows : 8;
		char diag_fit[128];
		of_panel_truncate_text(s_mui.hs_diag[0] ? s_mui.hs_diag : "HaloScript Preview",
			(int)(lay.list_rect.x1 - lay.list_rect.x0 - 8), 0, diag_fit, sizeof(diag_fit));
		openforge_ui_draw_str_box(0, font_index, (short)(lay.list_rect.x0 + 4), lay.list_rect.y0,
			(short)(lay.list_rect.x1 - 4), (short)(lay.list_rect.y0 + 18), 0, diag_fit, 0xFFFFB020u);
		while (skip > 0 && *line_ptr)
		{
			if (*line_ptr == '\n') skip--;
			line_ptr++;
		}
		for (row_i = 0; row_i < vis && *line_ptr; row_i++)
		{
			char lbuf[128], lfit[128];
			size_t n = 0;
			short ry = (short)(lay.list_rect.y0 + 22 + row_i * 22);
			while (line_ptr[n] && line_ptr[n] != '\n' && line_ptr[n] != '\r' && n + 1 < sizeof(lbuf))
				n++;
			memcpy(lbuf, line_ptr, n);
			lbuf[n] = '\0';
			line_ptr += n;
			while (*line_ptr == '\r' || *line_ptr == '\n') line_ptr++;
			of_panel_truncate_text(lbuf, (int)(lay.list_rect.x1 - lay.list_rect.x0 - 12), 0, lfit, sizeof(lfit));
			openforge_ui_draw_str(0, font_index, (short)(lay.list_rect.x0 + 4), ry, lfit, 0xFFE0F0FFu);
		}
		return;
	}

	max_r = mission_tab_row_count(s_mui.tab);
	if (s_mui.row < s_mui.scroll) s_mui.scroll = s_mui.row;
	if (lay.max_visible_rows > 0 && s_mui.row >= s_mui.scroll + lay.max_visible_rows)
		s_mui.scroll = s_mui.row - lay.max_visible_rows + 1;
	if (s_mui.scroll < 0) s_mui.scroll = 0;

	lbl_max_px = (int)(lay.label_x1 - lay.label_x0);
	val_max_px = (int)(lay.value_x1 - lay.value_x0);

	for (i = 0; i < lay.max_visible_rows && (s_mui.scroll + i) < max_r; i++)
	{
		int row_idx = s_mui.scroll + i;
		char lbl[96] = "", val[128] = "", lbl_fit[96], val_fit[96];
		int sel = (row_idx == s_mui.row);
		uint32_t col = sel ? 0xFFFFFFFFu : 0xFF6EC6FFu;
		short ry0 = (short)(lay.list_rect.y0 + i * lay.row_height);
		short ry1 = (short)(ry0 + lay.row_height - 3);

		if (s_mui.tab == OPENFORGE_MISSION_TAB_MODE)
		{
			static char const *const s_mode_nm[OF_MODE_COUNT] = { "STANDARD MULTIPLAYER", "CAMPAIGN", "FIREFIGHT", "ZOMBIES SURVIVAL", "CUSTOM PROFILE" };
			static char const *const s_arch_nm[3] = { "FLOOD COMBAT", "FLOOD SWARM", "COVENANT HORDE" };
			static char const *const s_zst_nm[OF_ZST_KIND_COUNT] = { "BARRICADE", "BUY DOOR", "WALL BUY", "MYSTERY BOX", "POWER SWITCH", "JUGGERNOG", "RESUPPLY", "PACK-A-PUNCH" };
			static char const *const s_wb_nm[5] = { "SHOTGUN", "SNIPER RIFLE", "ROCKET LAUNCHER", "NEEDLER", "PLASMA RIFLE" };
			static char const *const s_alt_nm[3] = { "MYSTERY BOX", "POWER SWITCH", "JUGGERNOG" };
			struct openforge_zombie_station const *zst = &s_mission.z_stations[s_mui.sel_zst];
			if (s_mui.mode_door_zone != 2 && s_mui.mode_door_zone != 3) s_mui.mode_door_zone = 2;
			if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE)
			{
				struct openforge_profile const *ap = openforge_profiles_active_for_map();
				if (row_idx == 0)
				{
					snprintf(lbl, sizeof(lbl), "MAP GAME MODE");
					snprintf(val, sizeof(val), "%s", s_mode_nm[OF_MODE_CUSTOM_PROFILE]);
				}
				else if (row_idx == 1)
				{
					snprintf(lbl, sizeof(lbl), "ACTIVE PROFILE");
					snprintf(val, sizeof(val), ap ? "%s [ENTER]" : "NONE [ENTER HUB]", ap ? ap->name : "");
				}
				else if (row_idx == 2)
				{
					snprintf(lbl, sizeof(lbl), "STARTER KIT");
					snprintf(val, sizeof(val), "[ENTER] PLACE %d", ap ? ap->starter_count : 0);
				}
				else if (row_idx == 3)
				{
					snprintf(lbl, sizeof(lbl), "PROFILE HUB / EXPORT");
					snprintf(val, sizeof(val), "[ENTER] EXPORT PROFILE");
				}
				else if (ap && (row_idx - 4) < ap->param_count)
				{
					struct of_profile_param const *pm = &ap->params[row_idx - 4];
					snprintf(lbl, sizeof(lbl), "%s", pm->label);
					if (pm->type == OF_PPARAM_INT)
						snprintf(val, sizeof(val), "%d [L/R]", pm->cur_int);
					else if (pm->type == OF_PPARAM_FLOAT)
						snprintf(val, sizeof(val), "%.2f [L/R]", (double)pm->cur_float);
					else if (pm->type == OF_PPARAM_BOOL)
						snprintf(val, sizeof(val), "%s", pm->cur_bool ? "ON" : "OFF");
					else
					{
						int ei = (pm->cur_enum >= 0 && pm->cur_enum < pm->enum_count) ? pm->cur_enum : 0;
						snprintf(val, sizeof(val), "%s [L/R]", pm->enum_opts[ei]);
					}
				}
			}
			else switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "MAP GAME MODE"); snprintf(val, sizeof(val), "%s", s_mode_nm[s_mission.map_mode % OF_MODE_COUNT]); break;
			case 1: snprintf(lbl, sizeof(lbl), "WAVE SCHEDULE"); snprintf(val, sizeof(val), s_mission.endless_mode ? "ENDLESS WAVES" : "%d WAVES MAX", s_mission.wave_count); break;
			case 2: snprintf(lbl, sizeof(lbl), "START / KILL POINTS"); snprintf(val, sizeof(val), "%d / +%d PTS", s_mission.z_start_points, s_mission.z_kill_points); break;
			case 3: snprintf(lbl, sizeof(lbl), "WAVE BONUS POINTS"); snprintf(val, sizeof(val), "+%d PTS", s_mission.z_wave_bonus); break;
			case 4: snprintf(lbl, sizeof(lbl), "ZOMBIE ARCHETYPE"); snprintf(val, sizeof(val), "%s", s_arch_nm[s_mission.z_archetype % 3]); break;
			case 5: snprintf(lbl, sizeof(lbl), "BOSS WAVE INTERVAL"); snprintf(val, sizeof(val), "EVERY %d WAVES", s_mission.z_boss_interval); break;
			case 6: snprintf(lbl, sizeof(lbl), "APPLY MODE KIT"); snprintf(val, sizeof(val), s_mission.map_mode == OF_MODE_ZOMBIES ? "[ENTER] ARENA KIT" : "[ENTER] SPAWN KIT"); break;
			case 7:
				snprintf(lbl, sizeof(lbl), "ZOMBIE STATION SLOT");
				if (zst->active) snprintf(val, sizeof(val), "#%02d %s (%dP Z%d)", s_mui.sel_zst, s_zst_nm[zst->kind % OF_ZST_KIND_COUNT], zst->cost, zst->zone_id);
				else snprintf(val, sizeof(val), "#%02d EMPTY", s_mui.sel_zst);
				break;
			case 8: snprintf(lbl, sizeof(lbl), "ADD BARRICADE (FREE)"); snprintf(val, sizeof(val), "[ENTER] PLACE"); break;
			case 9: snprintf(lbl, sizeof(lbl), "ADD BUY DOOR (750P)"); snprintf(val, sizeof(val), "ZONE %d [L/R]", s_mui.mode_door_zone); break;
			case 10: snprintf(lbl, sizeof(lbl), "ADD WALL BUY (%dP)", 500 + (s_mui.mode_wpreset % 5) * 150); snprintf(val, sizeof(val), "%s [L/R]", s_wb_nm[s_mui.mode_wpreset % 5]); break;
			case 11: snprintf(lbl, sizeof(lbl), "ADD STATION [L/R]"); snprintf(val, sizeof(val), "%s [ENTER]", s_alt_nm[s_mui.mode_kind_alt % 3]); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
		{
			struct of_stock_mission_state const *sm = openforge_stock_mission_get();
			if (!sm->captured)
			{
				if (row_idx == 0)
				{
					snprintf(lbl, sizeof(lbl), "NO STOCK MAP CAPTURED");
					snprintf(val, sizeof(val), "OPEN A CAMPAIGN MAP");
				}
			}
			else if (s_mui.map_subtab == 0)
			{
				static char const *const trig_l[3] = { "OFF", "NEAR / ACTIVE BSP", "ALL VOLUMES" };
				static char const *const ai_l[3] = { "OFF", "ACTIVE BSP ONLY", "ALL ENCOUNTERS" };
				static char const *const link_l[3] = { "SELECTED ONLY", "ALL LINKS", "OFF" };
				char bnm[64] = "MAIN BSP";
				int cur_b = forge_sections_available() ? forge_sections_loaded() : 0;
				int tot_b = forge_sections_available() ? forge_sections_count() : 1;
				if (forge_sections_available()) forge_sections_name(cur_b, bnm, sizeof(bnm));
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "TRIGGER VOLUMES 3D"); snprintf(val, sizeof(val), "%s (%d)", trig_l[sm->layer_trig % 3], sm->vol_count); break;
				case 1: snprintf(lbl, sizeof(lbl), "AI SPAWNS 3D OVERLAY"); snprintf(val, sizeof(val), "%s (%d)", ai_l[sm->layer_ai % 3], sm->enc_count); break;
				case 2: snprintf(lbl, sizeof(lbl), "FIRING POSITIONS 3D"); snprintf(val, sizeof(val), "%s", sm->layer_fp ? "SELECTED ENCOUNTER" : "OFF"); break;
				case 3: snprintf(lbl, sizeof(lbl), "CAMERAS & DROPSHIPS 3D"); snprintf(val, sizeof(val), "%s (%d CAM / %d SHIP)", sm->layer_cam_drop ? "ON" : "OFF", sm->cam_count, sm->rec_count); break;
				case 4: snprintf(lbl, sizeof(lbl), "SCRIPT REFERENCE LINKS"); snprintf(val, sizeof(val), "%s (%d)", link_l[s_link_filter_mode % 3], sm->link_count); break;
				case 5: snprintf(lbl, sizeof(lbl), "3D LAYER PRESET [J]"); snprintf(val, sizeof(val), "%s", openforge_stock_mission_layer_label()); break;
				case 6: snprintf(lbl, sizeof(lbl), "SCENARIO SCAN TOTALS"); snprintf(val, sizeof(val), "%d VOL  %d ENC  %d REC  %d SCR", sm->vol_count, sm->enc_count, sm->rec_count, sm->script_count); break;
				case 7: snprintf(lbl, sizeof(lbl), "ACTIVE STRUCTURE BSP"); snprintf(val, sizeof(val), "%d/%d %s", cur_b + 1, tot_b, bnm); break;
				case 8: snprintf(lbl, sizeof(lbl), "RESET ALL MAP EDITS"); snprintf(val, sizeof(val), "%s", openforge_stock_mission_has_edits() ? "MODIFIED [ENTER]" : "STOCK"); break;
				}
			}
			else if (s_mui.map_subtab == 1)
			{
				struct of_stock_trig_vol const *v = (sm->vol_count > 0) ? &sm->volumes[s_mui.sel_stock_vol] : NULL;
				struct of_stock_cam_point const *cp = (sm->cam_count > 0) ? &sm->cam_points[s_mui.sel_stock_cam] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK TRIGGER VOLUME"); snprintf(val, sizeof(val), v ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_vol + 1, sm->vol_count, v ? v->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "TELEPORT TO VOLUME"); snprintf(val, sizeof(val), "%s", (v && v->ref_scripts[0]) ? v->ref_scripts : "JUMP TO POSITION"); break;
				case 2: snprintf(lbl, sizeof(lbl), "MUTE / DISABLE VOLUME"); snprintf(val, sizeof(val), v ? (v->muted ? "MUTED" : "ACTIVE") : "-"); break;
				case 3: snprintf(lbl, sizeof(lbl), "CLONE TO CUSTOM TRIGGER"); snprintf(val, sizeof(val), v ? "COPY -> TRIGGERS TAB" : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "RESET VOLUME TO STOCK"); snprintf(val, sizeof(val), v ? (v->modified ? "RESTORE" : "STOCK") : "-"); break;
				case 5: snprintf(lbl, sizeof(lbl), "STOCK CAMERA POINT"); snprintf(val, sizeof(val), cp ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_cam + 1, sm->cam_count, cp ? cp->name : ""); break;
				case 6: snprintf(lbl, sizeof(lbl), "TELEPORT TO CAMERA"); snprintf(val, sizeof(val), cp ? "MATCH VIEW ANGLE" : "-"); break;
				case 7: snprintf(lbl, sizeof(lbl), "CAPTURE CAMERA POSITION"); snprintf(val, sizeof(val), cp ? (cp->modified ? "MODIFIED [SET HERE]" : "SET TO CURRENT VIEW") : "-"); break;
				case 8: snprintf(lbl, sizeof(lbl), "RESET CAMERA TO STOCK"); snprintf(val, sizeof(val), cp ? (cp->modified ? "RESTORE" : "STOCK") : "-"); break;
				}
			}
			else if (s_mui.map_subtab == 2)
			{
				static char const *const tm_names[6] = { "DEFAULT", "PLAYER", "HUMAN", "COVENANT", "FLOOD", "SENTINEL" };
				struct of_stock_encounter const *se = (sm->enc_count > 0) ? &sm->encounters[s_mui.sel_stock_enc] : NULL;
				struct of_stock_squad const *sq = (se && se->squad_count > 0) ? &se->squads[s_mui.sel_stock_sq] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK AI ENCOUNTER"); snprintf(val, sizeof(val), se ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_enc + 1, sm->enc_count, se ? se->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "STOCK AI SQUAD"); snprintf(val, sizeof(val), sq ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_sq + 1, se ? se->squad_count : 0, sq ? sq->name : ""); break;
				case 2:
					snprintf(lbl, sizeof(lbl), "TELEPORT TO SQUAD");
					if (se && se->ref_scripts[0]) snprintf(val, sizeof(val), "%s", se->ref_scripts);
					else snprintf(val, sizeof(val), "BSP %d", se ? se->bsp_index : 0);
					break;
				case 3: snprintf(lbl, sizeof(lbl), "MUTE SQUAD [ENT] / ENC [L/R]"); snprintf(val, sizeof(val), "%s / %s", (sq && sq->muted) ? "MUTED" : "ACTIVE", (se && se->muted) ? "MUTED" : "ACTIVE"); break;
				case 4: snprintf(lbl, sizeof(lbl), "ACTOR VARIANT"); snprintf(val, sizeof(val), "%s", sq ? (sq->override_actor_path[0] ? sq->override_actor_path : sq->orig_actor_path) : "-"); break;
				case 5: snprintf(lbl, sizeof(lbl), "SPAWN COUNT"); snprintf(val, sizeof(val), sq ? "%d (STOCK %d)" : "-", sq ? sq->max_count : 0, sq ? sq->orig_max : 0); break;
				case 6: snprintf(lbl, sizeof(lbl), "RESPAWN LIMIT"); snprintf(val, sizeof(val), sq ? "%d (STOCK %d)" : "-", sq ? sq->respawn_total : 0, sq ? sq->orig_respawn_total : 0); break;
				case 7: snprintf(lbl, sizeof(lbl), "ENCOUNTER TEAM"); snprintf(val, sizeof(val), "%s", (se && se->team_index >= 0) ? tm_names[(uint32_t)se->team_index % 6] : "-"); break;
				case 8: snprintf(lbl, sizeof(lbl), "CLONE TO CUSTOM AI"); snprintf(val, sizeof(val), se ? "COPY -> AI SQUADS TAB" : "-"); break;
				case 9: snprintf(lbl, sizeof(lbl), "RESET SQUAD TO STOCK"); snprintf(val, sizeof(val), sq ? (sq->modified ? "RESTORE" : "STOCK") : "-"); break;
				}
			}
			else if (s_mui.map_subtab == 3)
			{
				static char const *const st_names[5] = { "STARTUP", "DORMANT", "CONTINUOUS", "STATIC", "STUB" };
				struct of_stock_script const *scr = (sm->script_count > 0) ? &sm->scripts[s_mui.sel_stock_script] : NULL;
				struct of_stock_rec_anim const *rec = (sm->rec_count > 0) ? &sm->rec_anims[s_mui.sel_stock_rec] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK SCRIPT"); snprintf(val, sizeof(val), scr ? "#%03d/%03d %s" : "NONE", s_mui.sel_stock_script + 1, sm->script_count, scr ? scr->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "TYPE & SCRIPT REFERENCES"); snprintf(val, sizeof(val), scr ? "%s (%dV %dE %dR)" : "-", scr ? st_names[(uint32_t)scr->orig_script_type % 5] : "", scr ? scr->trig_refs : 0, scr ? scr->enc_refs : 0, scr ? scr->rec_refs : 0); break;
				case 2: snprintf(lbl, sizeof(lbl), "MUTE STOCK SCRIPT"); snprintf(val, sizeof(val), scr ? (scr->disabled ? "MUTED (NO-OP)" : "ACTIVE") : "-"); break;
				case 3: snprintf(lbl, sizeof(lbl), "REFERENCE SUMMARY"); snprintf(val, sizeof(val), "%s", (scr && scr->summary[0]) ? scr->summary : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "RECORDED DROPSHIP"); snprintf(val, sizeof(val), rec ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_rec + 1, sm->rec_count, rec ? rec->name : ""); break;
				case 5: snprintf(lbl, sizeof(lbl), "TELEPORT TO DROPSHIP"); snprintf(val, sizeof(val), "%s", (rec && rec->has_vehicle_pos) ? rec->paired_vehicle_name : "NO VEHICLE POSITION"); break;
				case 6:
					snprintf(lbl, sizeof(lbl), "REPLACE DROPSHIP ROUTE");
					if (rec && rec->replace_route_idx >= 0) snprintf(val, sizeof(val), "ROUTE #%02d (DROPSHIPS TAB)", rec->replace_route_idx);
					else snprintf(val, sizeof(val), "KEEP STOCK ([ENTER] NEW)");
					break;
				case 7: snprintf(lbl, sizeof(lbl), "MUTE DROPSHIP"); snprintf(val, sizeof(val), rec ? (rec->muted ? "MUTED" : "ACTIVE") : "-"); break;
				}
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_TRIGGERS)
		{
			struct openforge_trigger_entry const *tr = &s_mission.triggers[s_mui.sel_trig];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "TRIGGER SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_trig, tr->active ? tr->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "CHANNEL ID"); snprintf(val, sizeof(val), "CHANNEL %02d", tr->channel_id); break;
			case 2: snprintf(lbl, sizeof(lbl), "QUICK BUILD: VOLUME + AI"); snprintf(val, sizeof(val), "[ENTER] SPAWN + LINK"); break;
			case 3: snprintf(lbl, sizeof(lbl), "PLACE TRIGGER VOLUME"); snprintf(val, sizeof(val), "FLOOR SNAP / BEAM GRAB"); break;
			case 4: snprintf(lbl, sizeof(lbl), "PLACE KILL VOLUME"); snprintf(val, sizeof(val), "SHIFT/CTRL + SCROLL SIZE"); break;
			case 5: snprintf(lbl, sizeof(lbl), "CONDITION"); snprintf(val, sizeof(val), "%s", tr->active ? s_cond_names[tr->cond_type % OF_COND_COUNT] : "-"); break;
			case 6: snprintf(lbl, sizeof(lbl), "ACTION 1"); snprintf(val, sizeof(val), "%s", (tr->active && tr->actions[0].active) ? s_act_names[tr->actions[0].action_type % OF_ACT_COUNT] : "NONE"); break;
			case 7: snprintf(lbl, sizeof(lbl), "CONDITION TARGET"); snprintf(val, sizeof(val), "%s", (tr->active && tr->target_name[0]) ? tr->target_name : "(NONE - L/R)"); break;
			case 8: snprintf(lbl, sizeof(lbl), "ACTION TARGET"); snprintf(val, sizeof(val), "%s", (tr->active && tr->actions[0].arg1[0]) ? tr->actions[0].arg1 : "(NONE - L/R)"); break;
			case 9: snprintf(lbl, sizeof(lbl), "DELAY / ENABLED"); snprintf(val, sizeof(val), "%.1fS / %s", tr->delay_sec, tr->enabled ? "ON" : "OFF"); break;
			case 10: snprintf(lbl, sizeof(lbl), "TEST TRIGGER CHAIN [T]"); snprintf(val, sizeof(val), s_test_undo_active ? "[U] UNDO TEST" : "RUN IN SANDBOX"); break;
			case 11: snprintf(lbl, sizeof(lbl), "CLEAR TRIGGER SLOT"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
		{
			struct openforge_ai_encounter_entry const *e = &s_mission.encounters[s_mui.sel_enc];
			struct openforge_ai_squad_entry const *sq = &e->squads[0];
			static char const *const tm_names[5] = { "DEFAULT", "HUMAN", "COVENANT", "FLOOD", "SENTINEL" };
			if (s_mui.ai_subtab == 0)
			{
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "ENCOUNTER SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_enc, e->active ? e->name : "EMPTY"); break;
				case 1: snprintf(lbl, sizeof(lbl), "ADD ENCOUNTER + SQUAD HERE"); break;
				case 2: snprintf(lbl, sizeof(lbl), "ACTOR VARIANT"); snprintf(val, sizeof(val), "%s", e->active ? sq->actor_tag_path : "(NONE)"); break;
				case 3: snprintf(lbl, sizeof(lbl), "ENCOUNTER TEAM"); snprintf(val, sizeof(val), "%s", e->active ? tm_names[e->team_index % 5] : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "BASE SPAWN COUNT"); snprintf(val, sizeof(val), "%d", e->active ? sq->max_count : 0); break;
				case 5: snprintf(lbl, sizeof(lbl), "ADD FIRING POSITION HERE"); break;
				case 6: snprintf(lbl, sizeof(lbl), "SQUAD TEMPLATE (.OFSQUAD)"); snprintf(val, sizeof(val), "ENTER: SAVE   L/R: LOAD"); break;
				case 7: snprintf(lbl, sizeof(lbl), "DELETE ENCOUNTER"); break;
				}
			}
			else if (s_mui.ai_subtab == 1)
			{
				struct of_squad_diff_profile const *dp = &sq->diff[s_mui.diff_sel % OF_DIFF_COUNT];
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "DIFFICULTY TIER"); snprintf(val, sizeof(val), "%s", s_diff_names[s_mui.diff_sel % OF_DIFF_COUNT]); break;
				case 1: snprintf(lbl, sizeof(lbl), "TIER OVERRIDE"); snprintf(val, sizeof(val), "%s", dp->enabled ? "ENABLED" : "INHERIT"); break;
				case 2: snprintf(lbl, sizeof(lbl), "TIER SPAWN COUNT"); snprintf(val, sizeof(val), "%d", dp->enabled ? dp->count : sq->max_count); break;
				case 3: snprintf(lbl, sizeof(lbl), "TIER ACTOR VARIANT"); snprintf(val, sizeof(val), "%s", dp->actor_tag_path[0] ? dp->actor_tag_path : "(INHERIT)"); break;
				case 4: snprintf(lbl, sizeof(lbl), "TIER VEHICLE"); snprintf(val, sizeof(val), "%s", dp->vehicle_tag_path[0] ? dp->vehicle_tag_path : "(NONE)"); break;
				case 5: snprintf(lbl, sizeof(lbl), "TIER VEHICLE SEAT"); snprintf(val, sizeof(val), "%s", dp->vehicle_seat[0] ? dp->vehicle_seat : "driver"); break;
				}
			}
			else
			{
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "CREWED VEHICLE"); snprintf(val, sizeof(val), "%s", sq->vehicle_crewed ? "ON" : "OFF"); break;
				case 1: snprintf(lbl, sizeof(lbl), "VEHICLE OBJECT NAME"); snprintf(val, sizeof(val), "%s", sq->crew_vehicle_name[0] ? sq->crew_vehicle_name : "NONE"); break;
				case 2: snprintf(lbl, sizeof(lbl), "AMBIENT BATTLE TARGET"); snprintf(val, sizeof(val), sq->ambient_target_enc >= 0 ? "ENCOUNTER #%02d" : "NONE", sq->ambient_target_enc); break;
				case 3: snprintf(lbl, sizeof(lbl), "AMBIENT SIGHT MODE"); snprintf(val, sizeof(val), "%s", sq->ambient_sight_disabled ? "NATURAL SIGHT" : "MAGIC SIGHT"); break;
				case 4: snprintf(lbl, sizeof(lbl), "REINFORCE THRESHOLD"); snprintf(val, sizeof(val), sq->reinforce_threshold > 0 ? "<= %d ALIVE" : "OFF", sq->reinforce_threshold); break;
				case 5: snprintf(lbl, sizeof(lbl), "REINFORCE CHANNEL"); snprintf(val, sizeof(val), sq->reinforce_channel >= 0 ? "CHANNEL %02d" : "NONE", sq->reinforce_channel); break;
				}
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_CUTSCENES)
		{
			struct openforge_cam_point_entry const *cp = &s_mission.cam_points[s_mui.sel_cam];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "CAMERA POINT SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_cam + 1, cp->active ? cp->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "CAPTURE CAMERA POSITION"); break;
			case 2: snprintf(lbl, sizeof(lbl), "FIELD OF VIEW"); snprintf(val, sizeof(val), "%.0f DEGREES", cp->active ? cp->fov : 70.0f); break;
			case 3: snprintf(lbl, sizeof(lbl), "FLIGHT DURATION"); snprintf(val, sizeof(val), "%d TICKS (%.1fS)", cp->move_ticks, (float)cp->move_ticks / 30.0f); break;
			case 4: snprintf(lbl, sizeof(lbl), "LINGER DURATION"); snprintf(val, sizeof(lbl), "%d TICKS (%.1fS)", cp->linger_ticks, (float)cp->linger_ticks / 30.0f); break;
			case 5: snprintf(lbl, sizeof(lbl), "VOICE AUDIO CLIP"); snprintf(val, sizeof(val), "%s", (cp->active && cp->audio_clip_idx >= 0 && openforge_audio_get(cp->audio_clip_idx)) ? openforge_audio_get(cp->audio_clip_idx)->name : "NONE"); break;
			case 6: snprintf(lbl, sizeof(lbl), "CUTSCENE TIMELINE [Alt+B]"); snprintf(val, sizeof(val), "[ENTER] OPEN VISUAL"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_DROPSHIPS)
		{
			struct openforge_dropship_route const *r = &s_mission.routes[s_mui.sel_route];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "DROPSHIP ROUTE SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_route, r->active ? r->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "ADD WAYPOINT HERE"); snprintf(val, sizeof(val), "%d WAYPOINTS", r->waypoint_count); break;
			case 2: snprintf(lbl, sizeof(lbl), "PATH TRAVEL MODE"); snprintf(val, sizeof(val), "%s", r->is_flying ? "FLYING SPLINE" : "GROUND ROUTE"); break;
			case 3: snprintf(lbl, sizeof(lbl), "TROOP UNLOAD MODE"); snprintf(val, sizeof(val), "%s", s_unload_names[r->unload_mode % 3]); break;
			case 4: snprintf(lbl, sizeof(lbl), "MAX TURN RATE"); snprintf(val, sizeof(val), "%.1f RAD/SEC", r->max_turn_rate > 0.1f ? r->max_turn_rate : 1.8f); break;
			case 5: snprintf(lbl, sizeof(lbl), "DELETE SHIP AT END"); snprintf(val, sizeof(val), "%s", r->delete_at_end ? "YES" : "NO"); break;
			case 6: snprintf(lbl, sizeof(lbl), "BIND AI ENCOUNTER"); snprintf(val, sizeof(val), "%s", r->cargo_encounter[0] ? r->cargo_encounter : "NONE"); break;
			case 7: snprintf(lbl, sizeof(lbl), "CLEAR DROPSHIP ROUTE"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_AUDIO)
		{
			static char const *const s_snd_cats[5] = { "ALL", "DIALOGUE", "MUSIC", "ANNOUNCER", "SFX" };
			struct openforge_audio_clip const *ac = openforge_audio_get(s_mui.sel_audio);
			if (s_stock_snd_cat != s_mui.snd_cat) scan_stock_sound_choices(s_mui.snd_cat);
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "AUDIO CLIP SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_audio, ac ? ac->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "SOUND SOURCE"); snprintf(val, sizeof(val), "%s", s_mui.snd_source ? "STOCK IN-GAME" : "CUSTOM WAV / OGG"); break;
			case 2:
				if (s_mui.snd_source == 0) { snprintf(lbl, sizeof(lbl), "IMPORT audio_imports/"); snprintf(val, sizeof(val), "[ENTER] IMPORT"); }
				else { snprintf(lbl, sizeof(lbl), "STOCK SOUND CATEGORY"); snprintf(val, sizeof(val), "%s (%d)", s_snd_cats[s_mui.snd_cat % 5], s_stock_snd_count); }
				break;
			case 3:
				if (s_mui.snd_source == 0) { snprintf(lbl, sizeof(lbl), "AUDIO FORMAT"); snprintf(val, sizeof(val), "XBOX IMA ADPCM"); }
				else if (s_stock_snd_count > 0) { snprintf(lbl, sizeof(lbl), "STOCK TAG [ENTER: ADD]"); of_format_leaf_path(s_stock_snd[s_mui.sel_stock_snd].tag_path, val, sizeof(val), 28); }
				else { snprintf(lbl, sizeof(lbl), "STOCK TAG [ENTER: ADD]"); snprintf(val, sizeof(val), "(NONE)"); }
				break;
			case 4:
				snprintf(lbl, sizeof(lbl), "PREVIEW AUDIO (SDL3)");
				if (s_mui.snd_source == 1 && s_stock_snd_count > 0)
					snprintf(val, sizeof(val), "[ENTER] PREVIEW STOCK");
				else
					snprintf(val, sizeof(val), ac ? "%.1fS %s" : "[ENTER] PREVIEW", ac ? (float)ac->duration_ms / 1000.0f : 0.0f, ac ? (ac->is_stock_tag ? "STOCK" : "CUSTOM") : "");
				break;
			case 5: snprintf(lbl, sizeof(lbl), "LOOPING MUSIC"); snprintf(val, sizeof(val), "%s", (ac && ac->is_looping_music) ? "YES (lsnd)" : "NO (snd!)"); break;
			case 6: snprintf(lbl, sizeof(lbl), "REMOVE AUDIO CLIP"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_BSP_FLOW)
		{
			char bnm[64] = "MAIN BSP";
			int cur = forge_sections_available() ? forge_sections_loaded() : 0;
			int tot = forge_sections_available() ? forge_sections_count() : 1;
			if (forge_sections_available())
				forge_sections_name(cur, bnm, sizeof(bnm));
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "ACTIVE STRUCTURE BSP"); snprintf(val, sizeof(val), "%d/%d %s", cur + 1, tot, bnm); break;
			case 1: snprintf(lbl, sizeof(lbl), "SCRIPT BAKE MODE"); snprintf(val, sizeof(val), "%s", s_mission.script_mode ? "REMIX" : "CLEAN SLATE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "SCENARIO TYPE OVERRIDE"); snprintf(val, sizeof(val), s_mission.scenario_type_override == 0 ? "SOLO / CO-OP" : (s_mission.scenario_type_override == 1 ? "MULTIPLAYER" : "KEEP BASE")); break;
			case 3: snprintf(lbl, sizeof(lbl), "APPEND CUSTOM .HSC"); snprintf(val, sizeof(val), "%s", s_mission.append_custom_hsc ? "ON" : "OFF"); break;
			case 4: snprintf(lbl, sizeof(lbl), "HALOSCRIPT SYNTAX NODES"); snprintf(val, sizeof(val), "%ld / 19001", (long)openforge_hs_estimated_node_count()); break;
			}
		}

		of_panel_truncate_text(lbl, lbl_max_px, 0, lbl_fit, sizeof(lbl_fit));
		of_panel_truncate_text(val, val_max_px, 0, val_fit, sizeof(val_fit));
		of_panel_draw_row(&lay, font_index, i, sel, lbl_fit, val_fit, col);
		forge_ui_register_mission_hit(FORGE_MISSION_HIT_ROW, row_idx,
			lay.list_rect.x0, ry0, (short)(lay.scrollbar_rect.x0 - 2), ry1);
	}
	of_panel_draw_scrollbar(&lay, max_r, s_mui.scroll);
}

/* ---------- .ofproj Persistence */

static int of_split_pipe(char *buf, char *tok[], int max_tok)
{
	int n = 0;
	char *p = buf;
	while (n < max_tok && p)
	{
		tok[n++] = p;
		p = strchr(p, '|');
		if (p) *p++ = '\0';
	}
	return n;
}

void openforge_mission_write_ofproj(FILE *f)
{
	int i, j, k, d;
	if (!f) return;
	ensure_mission_init();
	fprintf(f, "MISSION_CFG|%d|%d|%d|%s|%s\n",
		s_mission.script_mode, s_mission.scenario_type_override,
		s_mission.append_custom_hsc, s_mission.next_level_name, s_mission.custom_hsc_path);
	fprintf(f, "MAP_MODE|%d|%d|%d|%d|%d|%d|%d|%d\n",
		s_mission.map_mode, s_mission.wave_count, s_mission.endless_mode,
		s_mission.z_start_points, s_mission.z_kill_points, s_mission.z_wave_bonus,
		s_mission.z_archetype, s_mission.z_boss_interval);
	if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE)
	{
		struct openforge_profile const *ap = openforge_profiles_active_for_map();
		char const *pid = ap ? ap->id : s_mission.active_profile_id;
		char const *ppath = ap ? ap->file_path : s_mission.active_profile_path;
		if (pid[0] || ppath[0])
			fprintf(f, "SCRIPT_PROFILE|%s|%s\n", pid, ppath);
		if (ap)
		{
			for (i = 0; i < ap->param_count; i++)
			{
				struct of_profile_param const *pm = &ap->params[i];
				if (pm->type == OF_PPARAM_INT)
					fprintf(f, "PROFILE_PARAM|%s|%d\n", pm->key, pm->cur_int);
				else if (pm->type == OF_PPARAM_FLOAT)
					fprintf(f, "PROFILE_PARAM|%s|%.3f\n", pm->key, (double)pm->cur_float);
				else if (pm->type == OF_PPARAM_BOOL)
					fprintf(f, "PROFILE_PARAM|%s|%s\n", pm->key, pm->cur_bool ? "true" : "false");
				else
				{
					int ei = (pm->cur_enum >= 0 && pm->cur_enum < pm->enum_count) ? pm->cur_enum : 0;
					fprintf(f, "PROFILE_PARAM|%s|%s\n", pm->key, pm->enum_opts[ei]);
				}
			}
		}
	}
	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[i];
		if (!st->active) continue;
		fprintf(f, "Z_STATION|%d|%d|%s|%.3f|%.3f|%.3f|%.4f|%d|%d|%d|%s\n",
			i, st->kind, st->name, st->pos[0], st->pos[1], st->pos[2], st->yaw,
			st->cost, st->zone_id, st->weapon_preset, st->custom_weapon_path[0] ? st->custom_weapon_path : "-");
	}
	fprintf(f, "PAP_CLEAR\n");
	for (i = 0; i < OPENFORGE_MAX_PAP_RECIPES; i++)
	{
		struct openforge_pap_recipe const *rc = &s_mission.pap_recipes[i];
		if (!rc->active) continue;
		fprintf(f, "PAP_RECIPE|%d|%s|%s|%d|%.3f|%.3f|%.3f|%.2f,%.2f,%.2f|%s\n",
			i, rc->base_weapon_path, rc->upgraded_weapon_path[0] ? rc->upgraded_weapon_path : "auto:",
			rc->cost, rc->damage_mult, rc->mag_mult, rc->rof_mult,
			rc->tint_rgb[0], rc->tint_rgb[1], rc->tint_rgb[2], rc->display_name);
	}
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		if (!v->active) continue;
		fprintf(f, "TRIG_VOL|%s|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.4f|%d|%.1f\n",
			v->name, v->pos[0], v->pos[1], v->pos[2], v->extents[0], v->extents[1], v->extents[2],
			v->yaw, v->is_kill_volume, v->damage_per_sec);
	}
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
	{
		struct openforge_trigger_entry const *tr = &s_mission.triggers[i];
		if (!tr->active) continue;
		fprintf(f, "TRIG|%d|%s|%d|%d|%d|%.2f|%d|%s|%d|%.2f|%d|%d\n",
			i, tr->name, tr->channel_id, tr->one_shot, tr->enabled, tr->delay_sec,
			tr->cond_type, tr->target_name, tr->param_int, tr->param_float, tr->compound_a, tr->compound_b);
		for (j = 0; j < OPENFORGE_MAX_TRIG_ACTIONS; j++)
		{
			struct openforge_trigger_action const *act = &tr->actions[j];
			if (!act->active) continue;
			fprintf(f, "TRIG_ACT|%d|%d|%d|%.2f|%s|%s|%.2f\n",
				i, j, act->action_type, act->delay_sec, act->arg1, act->arg2, act->arg_float);
		}
	}
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		if (!e->active) continue;
		fprintf(f, "ENC|%d|%s|%d|%d\n", i, e->name, e->team_index, e->bsp_index);
		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[j];
			if (!sq->active) continue;
			fprintf(f, "SQ|%d|%d|%s|%s|%s|%d|%d|%d|%d|%d|%d|%d|%d|%d|%s\n",
				i, j, sq->name, sq->actor_tag_path, sq->actor_source_map,
				sq->min_count, sq->max_count, sq->initial_state, sq->default_state,
				sq->reinforce_threshold, sq->reinforce_channel, sq->ambient_target_enc,
				sq->ambient_sight_disabled, sq->vehicle_crewed, sq->crew_vehicle_name);
			for (k = 0; k < OPENFORGE_MAX_START_LOCS; k++)
			{
				if (!sq->starts[k].active) continue;
				fprintf(f, "SQ_START|%d|%d|%.3f|%.3f|%.3f|%.4f|%d\n",
					i, j, sq->starts[k].pos[0], sq->starts[k].pos[1], sq->starts[k].pos[2],
					sq->starts[k].facing, sq->starts[k].command_list_idx);
			}
			for (d = 0; d < OF_DIFF_COUNT; d++)
			{
				if (!sq->diff[d].enabled) continue;
				fprintf(f, "SQ_DIFF|%d|%d|%d|%d|%d|%s|%s|%s|%s\n",
					i, j, d, sq->diff[d].enabled, sq->diff[d].count,
					sq->diff[d].actor_tag_path, sq->diff[d].actor_source_map,
					sq->diff[d].vehicle_tag_path, sq->diff[d].vehicle_seat);
			}
		}
		for (k = 0; k < OPENFORGE_MAX_FIRE_POS; k++)
		{
			if (!e->fire_pos[k].active) continue;
			fprintf(f, "ENC_FP|%d|%.3f|%.3f|%.3f|%d\n",
				i, e->fire_pos[k].pos[0], e->fire_pos[k].pos[1], e->fire_pos[k].pos[2],
				e->fire_pos[k].group_letter);
		}
	}
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
		if (!cp->active) continue;
		fprintf(f, "CAM_PT|%s|%.3f|%.3f|%.3f|%.4f|%.4f|%.4f|%.2f|%d|%d|%d|%d\n",
			cp->name, cp->pos[0], cp->pos[1], cp->pos[2], cp->yaw, cp->pitch, cp->roll,
			cp->fov, cp->move_ticks, cp->linger_ticks, cp->cutscene_id, cp->audio_clip_idx);
	}
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		if (!r->active) continue;
		fprintf(f, "DROPSHIP|%d|%s|%s|%s|%s|%s|%d|%d|%d|%d|%.3f\n",
			i, r->name, r->vehicle_object_name, r->seat_name, r->cargo_encounter, r->cargo_squad,
			r->is_flying, r->delete_at_end, r->waypoint_count, r->unload_mode, r->max_turn_rate);
		for (j = 0; j < r->waypoint_count; j++)
		{
			fprintf(f, "DROPSHIP_WP|%d|%.3f|%.3f|%.3f|%.2f|%.2f|%d\n",
				i, r->waypoints[j].pos[0], r->waypoints[j].pos[1], r->waypoints[j].pos[2],
				r->waypoints[j].speed, r->waypoints[j].hover_seconds, r->waypoints[j].unload_here);
		}
	}
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		struct openforge_named_object_entry const *no = &s_mission.named_objects[i];
		if (!no->active || !no->name[0]) continue;
		fprintf(f, "NAMED_OBJ|%s|%d|%.3f|%.3f|%.3f\n",
			no->name, no->object_type, no->match_pos[0], no->match_pos[1], no->match_pos[2]);
	}
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
	{
		struct openforge_cutscene_flag_entry const *fl = &s_mission.flags[i];
		if (!fl->active || !fl->name[0]) continue;
		fprintf(f, "CUT_FLAG|%s|%.3f|%.3f|%.3f|%.4f|%.4f\n",
			fl->name, fl->pos[0], fl->pos[1], fl->pos[2], fl->yaw, fl->pitch);
	}
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_TITLES; i++)
	{
		struct openforge_cutscene_title_entry const *tt = &s_mission.titles[i];
		if (!tt->active || !tt->name[0]) continue;
		fprintf(f, "CUT_TITLE|%s|%s|%.2f|%.2f|%.2f\n",
			tt->name, tt->text, tt->fade_in, tt->up_time, tt->fade_out);
	}
	for (i = 0; i < OPENFORGE_MAX_CMD_LISTS; i++)
	{
		struct openforge_ai_cmd_list_entry const *cl = &s_mission.cmd_lists[i];
		if (!cl->active || !cl->name[0]) continue;
		fprintf(f, "CMD_LIST|%d|%s\n", i, cl->name);
		for (j = 0; j < OPENFORGE_MAX_CMD_ATOMS; j++)
		{
			struct openforge_ai_cmd_atom const *at = &cl->atoms[j];
			if (!at->active) continue;
			fprintf(f, "CMD_ATOM|%d|%d|%.3f|%.3f|%.3f|%.3f\n",
				i, at->atom_type, at->param1, at->pos[0], at->pos[1], at->pos[2]);
		}
	}
	for (i = 0; i < OPENFORGE_MAX_CONVERSATIONS; i++)
	{
		struct openforge_ai_conv_entry const *cv = &s_mission.conversations[i];
		if (!cv->active || !cv->name[0]) continue;
		fprintf(f, "CONV|%d|%s|%.2f\n", i, cv->name, cv->trigger_dist);
		for (j = 0; j < OPENFORGE_MAX_CONV_PARTS; j++)
		{
			if (!cv->participants[j].active) continue;
			fprintf(f, "CONV_PART|%d|%d|%s|%d\n",
				i, j, cv->participants[j].ai_name, cv->participants[j].actor_type);
		}
		for (j = 0; j < OPENFORGE_MAX_CONV_LINES; j++)
		{
			if (!cv->lines[j].active) continue;
			fprintf(f, "CONV_LINE|%d|%d|%d|%.2f\n",
				i, cv->lines[j].participant_idx, cv->lines[j].audio_clip_idx, cv->lines[j].delay_sec);
		}
	}
	for (i = 0; i < OPENFORGE_MAX_CHANNEL_LINKS; i++)
	{
		struct of_channel_link const *lk = &s_mission.links[i];
		if (!lk->active) continue;
		fprintf(f, "CH_LINK|%d|%d|%d|%d\n", lk->channel_id, lk->kind, lk->src_index, lk->dst_index);
	}
	openforge_audio_write_ofproj(f);
	openforge_stock_mission_write_ofproj(f);
}

int openforge_mission_parse_ofproj_line(char const *line)
{
	char copy[1024];
	char *tok[20];
	size_t ln;
	int n;

	if (!line) return 0;
	ensure_mission_init();
	if (openforge_audio_parse_ofproj_line(line))
		return 1;
	if (openforge_stock_mission_parse_ofproj_line(line))
		return 1;

	snprintf(copy, sizeof(copy), "%s", line);
	ln = strlen(copy);
	while (ln > 0 && (copy[ln - 1] == '\r' || copy[ln - 1] == '\n')) copy[--ln] = '\0';

	if (strncmp(copy, "MISSION_CFG|", 12) == 0)
	{
		n = of_split_pipe(copy + 12, tok, 8);
		if (n >= 3)
		{
			s_mission.script_mode = atoi(tok[0]);
			s_mission.scenario_type_override = atoi(tok[1]);
			s_mission.append_custom_hsc = atoi(tok[2]);
			if (n >= 4) snprintf(s_mission.next_level_name, sizeof(s_mission.next_level_name), "%s", tok[3]);
			if (n >= 5 && tok[4][0]) snprintf(s_mission.custom_hsc_path, sizeof(s_mission.custom_hsc_path), "%s", tok[4]);
		}
		return 1;
	}
	if (strncmp(copy, "TRIG_VOL|", 9) == 0)
	{
		int i;
		n = of_split_pipe(copy + 9, tok, 12);
		if (n >= 10)
		{
			for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
			{
				if (!s_mission.volumes[i].active)
				{
					struct openforge_trigger_volume_entry *v = &s_mission.volumes[i];
					memset(v, 0, sizeof(*v));
					v->active = 1;
					snprintf(v->name, sizeof(v->name), "%s", tok[0]);
					v->pos[0] = (float)atof(tok[1]); v->pos[1] = (float)atof(tok[2]); v->pos[2] = (float)atof(tok[3]);
					v->extents[0] = (float)atof(tok[4]); v->extents[1] = (float)atof(tok[5]); v->extents[2] = (float)atof(tok[6]);
					v->yaw = (float)atof(tok[7]);
					v->is_kill_volume = atoi(tok[8]);
					v->damage_per_sec = (float)atof(tok[9]);
					break;
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "TRIG|", 5) == 0)
	{
		n = of_split_pipe(copy + 5, tok, 14);
		if (n >= 12)
		{
			int idx = atoi(tok[0]);
			if (idx >= 0 && idx < OPENFORGE_MAX_TRIGGERS)
			{
				struct openforge_trigger_entry *tr = &s_mission.triggers[idx];
				memset(tr, 0, sizeof(*tr));
				tr->active = 1;
				snprintf(tr->name, sizeof(tr->name), "%s", tok[1]);
				tr->channel_id = atoi(tok[2]);
				tr->one_shot = atoi(tok[3]);
				tr->enabled = atoi(tok[4]);
				tr->delay_sec = (float)atof(tok[5]);
				tr->cond_type = atoi(tok[6]);
				snprintf(tr->target_name, sizeof(tr->target_name), "%s", tok[7]);
				tr->param_int = atoi(tok[8]);
				tr->param_float = (float)atof(tok[9]);
				tr->compound_a = atoi(tok[10]);
				tr->compound_b = atoi(tok[11]);
				s_ofproj_parse_trig = idx;
			}
		}
		return 1;
	}
	if (strncmp(copy, "TRIG_ACT|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 8);
		if (n >= 7)
		{
			int ti = atoi(tok[0]), ai = atoi(tok[1]);
			if (ti >= 0 && ti < OPENFORGE_MAX_TRIGGERS && ai >= 0 && ai < OPENFORGE_MAX_TRIG_ACTIONS)
			{
				struct openforge_trigger_action *act = &s_mission.triggers[ti].actions[ai];
				act->active = 1;
				act->action_type = atoi(tok[2]);
				act->delay_sec = (float)atof(tok[3]);
				snprintf(act->arg1, sizeof(act->arg1), "%s", tok[4]);
				snprintf(act->arg2, sizeof(act->arg2), "%s", tok[5]);
				act->arg_float = (float)atof(tok[6]);
			}
		}
		return 1;
	}
	if (strncmp(copy, "ENC|", 4) == 0)
	{
		n = of_split_pipe(copy + 4, tok, 6);
		if (n >= 4)
		{
			int ei = atoi(tok[0]);
			if (ei >= 0 && ei < OPENFORGE_MAX_ENCOUNTERS)
			{
				struct openforge_ai_encounter_entry *e = &s_mission.encounters[ei];
				memset(e, 0, sizeof(*e));
				e->active = 1;
				snprintf(e->name, sizeof(e->name), "%s", tok[1]);
				e->team_index = atoi(tok[2]);
				e->bsp_index = atoi(tok[3]);
				s_ofproj_parse_enc = ei;
			}
		}
		return 1;
	}
	if (strncmp(copy, "SQ|", 3) == 0)
	{
		n = of_split_pipe(copy + 3, tok, 16);
		if (n >= 15)
		{
			int ei = atoi(tok[0]), si = atoi(tok[1]);
			if (ei >= 0 && ei < OPENFORGE_MAX_ENCOUNTERS && si >= 0 && si < OPENFORGE_MAX_SQUADS_PER_ENC)
			{
				struct openforge_ai_squad_entry *sq = &s_mission.encounters[ei].squads[si];
				memset(sq, 0, sizeof(*sq));
				sq->active = 1;
				snprintf(sq->name, sizeof(sq->name), "%s", tok[2]);
				snprintf(sq->actor_tag_path, sizeof(sq->actor_tag_path), "%s", tok[3]);
				snprintf(sq->actor_source_map, sizeof(sq->actor_source_map), "%s", tok[4]);
				sq->min_count = atoi(tok[5]);
				sq->max_count = atoi(tok[6]);
				sq->initial_state = atoi(tok[7]);
				sq->default_state = atoi(tok[8]);
				sq->reinforce_threshold = atoi(tok[9]);
				sq->reinforce_channel = atoi(tok[10]);
				sq->ambient_target_enc = atoi(tok[11]);
				sq->ambient_sight_disabled = atoi(tok[12]);
				sq->vehicle_crewed = atoi(tok[13]);
				snprintf(sq->crew_vehicle_name, sizeof(sq->crew_vehicle_name), "%s", tok[14]);
				s_ofproj_parse_enc = ei;
				s_ofproj_parse_sq = si;
			}
		}
		return 1;
	}
	if (strncmp(copy, "SQ_START|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 8);
		if (n >= 7)
		{
			int ei = atoi(tok[0]), si = atoi(tok[1]);
			if (ei >= 0 && ei < OPENFORGE_MAX_ENCOUNTERS && si >= 0 && si < OPENFORGE_MAX_SQUADS_PER_ENC)
			{
				struct openforge_ai_squad_entry *sq = &s_mission.encounters[ei].squads[si];
				if (sq->start_count < OPENFORGE_MAX_START_LOCS)
				{
					int sk = sq->start_count++;
					sq->starts[sk].active = 1;
					sq->starts[sk].pos[0] = (float)atof(tok[2]);
					sq->starts[sk].pos[1] = (float)atof(tok[3]);
					sq->starts[sk].pos[2] = (float)atof(tok[4]);
					sq->starts[sk].facing = (float)atof(tok[5]);
					sq->starts[sk].command_list_idx = atoi(tok[6]);
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "ENC_FP|", 7) == 0)
	{
		n = of_split_pipe(copy + 7, tok, 6);
		if (n >= 5)
		{
			int ei = atoi(tok[0]);
			if (ei >= 0 && ei < OPENFORGE_MAX_ENCOUNTERS)
			{
				struct openforge_ai_encounter_entry *e = &s_mission.encounters[ei];
				int fk;
				for (fk = 0; fk < OPENFORGE_MAX_FIRE_POS; fk++)
				{
					if (!e->fire_pos[fk].active)
					{
						e->fire_pos[fk].active = 1;
						e->fire_pos[fk].pos[0] = (float)atof(tok[1]);
						e->fire_pos[fk].pos[1] = (float)atof(tok[2]);
						e->fire_pos[fk].pos[2] = (float)atof(tok[3]);
						e->fire_pos[fk].group_letter = atoi(tok[4]);
						break;
					}
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "SQ_DIFF|", 8) == 0)
	{
		n = of_split_pipe(copy + 8, tok, 10);
		if (n >= 9)
		{
			int ei = atoi(tok[0]), si = atoi(tok[1]), d = atoi(tok[2]);
			if (ei >= 0 && ei < OPENFORGE_MAX_ENCOUNTERS && si >= 0 && si < OPENFORGE_MAX_SQUADS_PER_ENC &&
				d >= 0 && d < OF_DIFF_COUNT)
			{
				struct of_squad_diff_profile *dp = &s_mission.encounters[ei].squads[si].diff[d];
				dp->enabled = atoi(tok[3]);
				dp->count = atoi(tok[4]);
				snprintf(dp->actor_tag_path, sizeof(dp->actor_tag_path), "%s", tok[5]);
				snprintf(dp->actor_source_map, sizeof(dp->actor_source_map), "%s", tok[6]);
				snprintf(dp->vehicle_tag_path, sizeof(dp->vehicle_tag_path), "%s", tok[7]);
				snprintf(dp->vehicle_seat, sizeof(dp->vehicle_seat), "%s", tok[8]);
			}
		}
		return 1;
	}
	if (strncmp(copy, "CAM_PT|", 7) == 0)
	{
		int i;
		n = of_split_pipe(copy + 7, tok, 14);
		if (n >= 12)
		{
			for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
			{
				if (!s_mission.cam_points[i].active)
				{
					struct openforge_cam_point_entry *cp = &s_mission.cam_points[i];
					memset(cp, 0, sizeof(*cp));
					cp->active = 1;
					snprintf(cp->name, sizeof(cp->name), "%s", tok[0]);
					cp->pos[0] = (float)atof(tok[1]); cp->pos[1] = (float)atof(tok[2]); cp->pos[2] = (float)atof(tok[3]);
					cp->yaw = (float)atof(tok[4]); cp->pitch = (float)atof(tok[5]); cp->roll = (float)atof(tok[6]);
					cp->fov = (float)atof(tok[7]);
					cp->move_ticks = atoi(tok[8]);
					cp->linger_ticks = atoi(tok[9]);
					cp->cutscene_id = atoi(tok[10]);
					cp->audio_clip_idx = atoi(tok[11]);
					break;
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "DROPSHIP|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 12);
		if (n >= 8)
		{
			int ri = atoi(tok[0]);
			if (ri >= 0 && ri < OPENFORGE_MAX_DROPSHIP_ROUTES)
			{
				struct openforge_dropship_route *r = &s_mission.routes[ri];
				memset(r, 0, sizeof(*r));
				r->active = 1;
				snprintf(r->name, sizeof(r->name), "%s", tok[1]);
				snprintf(r->vehicle_object_name, sizeof(r->vehicle_object_name), "%s", tok[2]);
				snprintf(r->seat_name, sizeof(r->seat_name), "%s", tok[3]);
				snprintf(r->cargo_encounter, sizeof(r->cargo_encounter), "%s", tok[4]);
				snprintf(r->cargo_squad, sizeof(r->cargo_squad), "%s", tok[5]);
				r->is_flying = atoi(tok[6]);
				r->delete_at_end = atoi(tok[7]);
				r->unload_mode = (n >= 10) ? atoi(tok[9]) : 0;
				r->max_turn_rate = (n >= 11) ? (float)atof(tok[10]) : 1.8f;
			}
		}
		return 1;
	}
	if (strncmp(copy, "DROPSHIP_WP|", 12) == 0)
	{
		n = of_split_pipe(copy + 12, tok, 8);
		if (n >= 7)
		{
			int ri = atoi(tok[0]);
			if (ri >= 0 && ri < OPENFORGE_MAX_DROPSHIP_ROUTES)
			{
				struct openforge_dropship_route *r = &s_mission.routes[ri];
				if (r->waypoint_count < OPENFORGE_MAX_ROUTE_WAYPOINTS)
				{
					struct openforge_route_waypoint *wp = &r->waypoints[r->waypoint_count++];
					wp->pos[0] = (float)atof(tok[1]); wp->pos[1] = (float)atof(tok[2]); wp->pos[2] = (float)atof(tok[3]);
					wp->speed = (float)atof(tok[4]);
					wp->hover_seconds = (float)atof(tok[5]);
					wp->unload_here = atoi(tok[6]);
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "MAP_MODE|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 10);
		if (n >= 8)
		{
			s_mission.map_mode = atoi(tok[0]);
			if (s_mission.map_mode < 0 || s_mission.map_mode >= OF_MODE_COUNT) s_mission.map_mode = OF_MODE_STANDARD_MP;
			s_mission.wave_count = atoi(tok[1]);
			s_mission.endless_mode = atoi(tok[2]) ? 1 : 0;
			s_mission.z_start_points = atoi(tok[3]);
			s_mission.z_kill_points = atoi(tok[4]);
			s_mission.z_wave_bonus = atoi(tok[5]);
			s_mission.z_archetype = atoi(tok[6]);
			if (s_mission.z_archetype < 0 || s_mission.z_archetype > 2) s_mission.z_archetype = 0;
			s_mission.z_boss_interval = atoi(tok[7]);
		}
		return 1;
	}
	if (strncmp(copy, "SCRIPT_PROFILE|", 15) == 0)
	{
		n = of_split_pipe(copy + 15, tok, 2);
		if (n >= 1)
		{
			if (!openforge_profiles_select_for_map(tok[0], 1) && n >= 2 && tok[1][0])
				openforge_profiles_select_for_map(tok[1], 1);
		}
		return 1;
	}
	if (strncmp(copy, "PROFILE_PARAM|", 14) == 0)
	{
		n = of_split_pipe(copy + 14, tok, 2);
		if (n >= 2)
			openforge_profiles_set_param_str(tok[0], tok[1]);
		return 1;
	}
	if (strncmp(copy, "Z_STATION|", 10) == 0)
	{
		n = of_split_pipe(copy + 10, tok, 11);
		if (n >= 9)
		{
			int zi = atoi(tok[0]);
			if (zi >= 0 && zi < OPENFORGE_MAX_ZOMBIE_STATIONS)
			{
				struct openforge_zombie_station *st = &s_mission.z_stations[zi];
				memset(st, 0, sizeof(*st));
				st->active = 1;
				st->kind = atoi(tok[1]);
				snprintf(st->name, sizeof(st->name), "%s", tok[2]);
				st->pos[0] = (float)atof(tok[3]);
				st->pos[1] = (float)atof(tok[4]);
				st->pos[2] = (float)atof(tok[5]);
				st->yaw = (float)atof(tok[6]);
				st->cost = atoi(tok[7]);
				st->zone_id = atoi(tok[8]);
				st->weapon_preset = (n >= 10) ? atoi(tok[9]) : 0;
				if (n >= 11 && strcmp(tok[10], "-") != 0)
					snprintf(st->custom_weapon_path, sizeof(st->custom_weapon_path), "%s", tok[10]);
			}
		}
		return 1;
	}
	if (strcmp(copy, "PAP_CLEAR") == 0)
	{
		memset(s_mission.pap_recipes, 0, sizeof(s_mission.pap_recipes));
		memset(s_mission.pap_baked, 0, sizeof(s_mission.pap_baked));
		return 1;
	}
	if (strncmp(copy, "PAP_RECIPE|", 11) == 0)
	{
		n = of_split_pipe(copy + 11, tok, 10);
		if (n >= 7)
		{
			int ri = atoi(tok[0]);
			if (ri >= 0 && ri < OPENFORGE_MAX_PAP_RECIPES)
			{
				struct openforge_pap_recipe *rc = &s_mission.pap_recipes[ri];
				float tr = 0.7f, tg = 0.2f, tb = 1.0f;
				memset(rc, 0, sizeof(*rc));
				rc->active = 1;
				snprintf(rc->base_weapon_path, sizeof(rc->base_weapon_path), "%s", tok[1]);
				snprintf(rc->upgraded_weapon_path, sizeof(rc->upgraded_weapon_path), "%s", tok[2]);
				rc->cost = atoi(tok[3]);
				rc->damage_mult = (float)atof(tok[4]); if (rc->damage_mult < 0.25f) rc->damage_mult = 2.0f;
				rc->mag_mult = (float)atof(tok[5]); if (rc->mag_mult < 0.25f) rc->mag_mult = 2.0f;
				rc->rof_mult = (float)atof(tok[6]); if (rc->rof_mult < 0.25f) rc->rof_mult = 1.25f;
				if (n >= 8 && sscanf(tok[7], "%f,%f,%f", &tr, &tg, &tb) == 3)
				{
					rc->tint_rgb[0] = tr; rc->tint_rgb[1] = tg; rc->tint_rgb[2] = tb;
				}
				else
				{
					rc->tint_rgb[0] = 0.7f; rc->tint_rgb[1] = 0.2f; rc->tint_rgb[2] = 1.0f;
				}
				if (n >= 9 && tok[8][0])
					snprintf(rc->display_name, sizeof(rc->display_name), "%s", tok[8]);
				else
					snprintf(rc->display_name, sizeof(rc->display_name), "Pack-a-Punched");
			}
		}
		return 1;
	}
	if (strncmp(copy, "NAMED_OBJ|", 10) == 0)
	{
		n = of_split_pipe(copy + 10, tok, 5);
		if (n >= 5)
		{
			int i;
			for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
			{
				if (!s_mission.named_objects[i].active)
				{
					struct openforge_named_object_entry *ne = &s_mission.named_objects[i];
					memset(ne, 0, sizeof(*ne));
					ne->active = 1;
					snprintf(ne->name, sizeof(ne->name), "%s", tok[0]);
					ne->object_type = atoi(tok[1]);
					ne->match_pos[0] = (float)atof(tok[2]);
					ne->match_pos[1] = (float)atof(tok[3]);
					ne->match_pos[2] = (float)atof(tok[4]);
					break;
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "CUT_FLAG|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 6);
		if (n >= 6)
		{
			int i;
			for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
			{
				if (!s_mission.flags[i].active)
				{
					struct openforge_cutscene_flag_entry *fl = &s_mission.flags[i];
					memset(fl, 0, sizeof(*fl));
					fl->active = 1;
					snprintf(fl->name, sizeof(fl->name), "%s", tok[0]);
					fl->pos[0] = (float)atof(tok[1]); fl->pos[1] = (float)atof(tok[2]); fl->pos[2] = (float)atof(tok[3]);
					fl->yaw = (float)atof(tok[4]); fl->pitch = (float)atof(tok[5]);
					break;
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "CUT_TITLE|", 10) == 0)
	{
		n = of_split_pipe(copy + 10, tok, 5);
		if (n >= 5)
		{
			int i;
			for (i = 0; i < OPENFORGE_MAX_CUTSCENE_TITLES; i++)
			{
				if (!s_mission.titles[i].active)
				{
					struct openforge_cutscene_title_entry *tt = &s_mission.titles[i];
					memset(tt, 0, sizeof(*tt));
					tt->active = 1;
					snprintf(tt->name, sizeof(tt->name), "%s", tok[0]);
					snprintf(tt->text, sizeof(tt->text), "%s", tok[1]);
					tt->fade_in = (float)atof(tok[2]); tt->up_time = (float)atof(tok[3]); tt->fade_out = (float)atof(tok[4]);
					break;
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "CMD_LIST|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 2);
		if (n >= 2)
		{
			int ci = atoi(tok[0]);
			if (ci >= 0 && ci < OPENFORGE_MAX_CMD_LISTS)
			{
				memset(&s_mission.cmd_lists[ci], 0, sizeof(s_mission.cmd_lists[ci]));
				s_mission.cmd_lists[ci].active = 1;
				snprintf(s_mission.cmd_lists[ci].name, sizeof(s_mission.cmd_lists[ci].name), "%s", tok[1]);
			}
		}
		return 1;
	}
	if (strncmp(copy, "CMD_ATOM|", 9) == 0)
	{
		n = of_split_pipe(copy + 9, tok, 6);
		if (n >= 6)
		{
			int ci = atoi(tok[0]), ai;
			if (ci >= 0 && ci < OPENFORGE_MAX_CMD_LISTS && s_mission.cmd_lists[ci].active)
			{
				for (ai = 0; ai < OPENFORGE_MAX_CMD_ATOMS; ai++)
				{
					if (!s_mission.cmd_lists[ci].atoms[ai].active)
					{
						struct openforge_ai_cmd_atom *at = &s_mission.cmd_lists[ci].atoms[ai];
						at->active = 1;
						at->atom_type = atoi(tok[1]);
						at->param1 = (float)atof(tok[2]);
						at->pos[0] = (float)atof(tok[3]); at->pos[1] = (float)atof(tok[4]); at->pos[2] = (float)atof(tok[5]);
						break;
					}
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "CONV|", 5) == 0)
	{
		n = of_split_pipe(copy + 5, tok, 3);
		if (n >= 3)
		{
			int ci = atoi(tok[0]);
			if (ci >= 0 && ci < OPENFORGE_MAX_CONVERSATIONS)
			{
				memset(&s_mission.conversations[ci], 0, sizeof(s_mission.conversations[ci]));
				s_mission.conversations[ci].active = 1;
				snprintf(s_mission.conversations[ci].name, sizeof(s_mission.conversations[ci].name), "%s", tok[1]);
				s_mission.conversations[ci].trigger_dist = (float)atof(tok[2]);
			}
		}
		return 1;
	}
	if (strncmp(copy, "CONV_PART|", 10) == 0)
	{
		n = of_split_pipe(copy + 10, tok, 4);
		if (n >= 4)
		{
			int ci = atoi(tok[0]), pi = atoi(tok[1]);
			if (ci >= 0 && ci < OPENFORGE_MAX_CONVERSATIONS && pi >= 0 && pi < OPENFORGE_MAX_CONV_PARTS)
			{
				s_mission.conversations[ci].participants[pi].active = 1;
				snprintf(s_mission.conversations[ci].participants[pi].ai_name, 32, "%s", tok[2]);
				s_mission.conversations[ci].participants[pi].actor_type = atoi(tok[3]);
			}
		}
		return 1;
	}
	if (strncmp(copy, "CONV_LINE|", 10) == 0)
	{
		n = of_split_pipe(copy + 10, tok, 4);
		if (n >= 4)
		{
			int ci = atoi(tok[0]), li;
			if (ci >= 0 && ci < OPENFORGE_MAX_CONVERSATIONS)
			{
				for (li = 0; li < OPENFORGE_MAX_CONV_LINES; li++)
				{
					if (!s_mission.conversations[ci].lines[li].active)
					{
						s_mission.conversations[ci].lines[li].active = 1;
						s_mission.conversations[ci].lines[li].participant_idx = atoi(tok[1]);
						s_mission.conversations[ci].lines[li].audio_clip_idx = atoi(tok[2]);
						s_mission.conversations[ci].lines[li].delay_sec = (float)atof(tok[3]);
						break;
					}
				}
			}
		}
		return 1;
	}
	if (strncmp(copy, "CH_LINK|", 8) == 0)
	{
		int i;
		n = of_split_pipe(copy + 8, tok, 6);
		if (n >= 4)
		{
			for (i = 0; i < OPENFORGE_MAX_CHANNEL_LINKS; i++)
			{
				if (!s_mission.links[i].active)
				{
					s_mission.links[i].active = 1;
					s_mission.links[i].channel_id = atoi(tok[0]);
					s_mission.links[i].kind = atoi(tok[1]);
					s_mission.links[i].src_index = atoi(tok[2]);
					s_mission.links[i].dst_index = atoi(tok[3]);
					break;
				}
			}
		}
		return 1;
	}
	(void)s_ofproj_parse_enc;
	(void)s_ofproj_parse_sq;
	(void)s_ofproj_parse_trig;
	return 0;
}

/* Ensures a named vehicle placement exists in scenario->vehicles + scenario->object_names
   so dropship/vehicle recorded_animation HaloScript calls (object_create_anew,
   vehicle_load_magic, recording_play_and_delete) resolve with zero engine errors. */
static void of_mission_ensure_named_vehicle(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_foff,
	char const *obj_name,
	float const pos[3],
	char const *preferred_tag_substr)
{
	uint32_t tag_data_offset;
	uint32_t scnr_foff;
	uint32_t on_cnt, on_va, on_foff;
	uint32_t vp_cnt, vp_va, vp_foff;
	uint32_t veh_cnt, veh_eo, eo;
	int16_t pal_idx = 0;
	uint32_t i;
	int existing_empty_name_idx = -1;
	int matched_preferred = 0;

	if (!out || !out->data || !io_tag_data_offset || !io_scnr_foff || !obj_name || !obj_name[0])
		return;
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = *io_scnr_foff;

	on_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x00u);
	on_va  = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
	if (on_cnt > 0 && on_cnt <= 4096u && on_va >= OF_CE_TAG_BASE)
	{
		uint64_t on_foff64 = (uint64_t)tag_data_offset + (uint64_t)(on_va - OF_CE_TAG_BASE);
		if (on_foff64 < (uint64_t)out->size)
		{
			on_foff = (uint32_t)on_foff64;
			for (i = 0; i < on_cnt; i++)
			{
				uint32_t eo_chk = on_foff + i * 0x24u;
				if (eo_chk + 0x24u <= out->size && _stricmp((char const *)(out->data + eo_chk), obj_name) == 0)
				{
					uint16_t rtype = (uint16_t)(out->data[eo_chk + 0x20u] | ((uint16_t)out->data[eo_chk + 0x21u] << 8));
					if (rtype != 0xFFFFu)
						return; /* Already wired to a real object placement */
					existing_empty_name_idx = (int)i;
					break;
				}
			}
		}
	}

	vp_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicle_palette) + 0x00u);
	vp_va  = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicle_palette) + 0x04u);
	if (vp_cnt == 0 || vp_va < OF_CE_TAG_BASE)
	{
		int32_t vtag = openforge_cb_out_find_tag(out, tag_data_offset, 'vehi', "vehicles\\warthog\\warthog");
		if (vtag < 0) vtag = openforge_cb_out_find_tag(out, tag_data_offset, 'vehi', "vehicles\\warthog\\mp_warthog");
		if (vtag < 0)
		{
			uint32_t tc = m_r32(out->data + tag_data_offset + 0x0Cu);
			for (i = 0; i < tc; i++)
			{
				uint32_t io = tag_data_offset + 0x28u + i * 32u;
				if (io + 32u <= out->size && m_r32(out->data + io + 0x00u) == 'vehi')
				{
					vtag = (int32_t)i;
					break;
				}
			}
		}
		{
			uint32_t scnr_rel = scnr_foff - tag_data_offset;
			if (vtag < 0)
				vtag = openforge_cb_import_donor_tag_ex(out, &tag_data_offset, scnr_rel, 'vehi', "vehicles\\warthog\\warthog", NULL, 0u);
			if (vtag < 0)
				vtag = openforge_cb_import_donor_tag_ex(out, &tag_data_offset, scnr_rel, 'vehi', "vehicles\\warthog\\mp_warthog", NULL, 0u);
			if (vtag < 0)
				return;
			scnr_foff = tag_data_offset + scnr_rel;
			*io_tag_data_offset = tag_data_offset;
			*io_scnr_foff = scnr_foff;
		}
		if (openforge_cb_ensure_palette(out, tag_data_offset, scnr_foff,
				(uint32_t)offsetof(struct scenario, vehicle_palette), vtag) < 0)
			return;
		vp_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicle_palette) + 0x00u);
		vp_va  = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicle_palette) + 0x04u);
		if (vp_cnt == 0 || vp_va < OF_CE_TAG_BASE)
			return;
	}

	vp_foff = tag_data_offset + (vp_va - OF_CE_TAG_BASE);
	for (i = 0; i < vp_cnt; i++)
	{
		uint32_t pe = vp_foff + i * 0x30u;
		uint32_t nva;
		if (pe + 0x30u > out->size) break;
		nva = m_r32(out->data + pe + 0x04u);
		if (nva >= OF_CE_TAG_BASE)
		{
			uint32_t nfoff = tag_data_offset + (nva - OF_CE_TAG_BASE);
			if (nfoff < out->size)
			{
				char const *tpath = (char const *)(out->data + nfoff);
				if (preferred_tag_substr && preferred_tag_substr[0] && strstr(tpath, preferred_tag_substr))
				{
					pal_idx = (int16_t)i;
					matched_preferred = 1;
					break;
				}
				if (!matched_preferred &&
					(strstr(tpath, "pelican") || strstr(tpath, "c_dropship") || strstr(tpath, "dropship")))
				{
					pal_idx = (int16_t)i;
				}
			}
		}
	}

	veh_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicles) + 0x00u);
	veh_eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
		(uint32_t)offsetof(struct scenario, vehicles), 120u);
	if (!veh_eo)
		return;
	if (existing_empty_name_idx < 0)
	{
		existing_empty_name_idx = (int)m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x00u);
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, object_names), 0x24u);
		if (!eo)
			return;
		memset(out->data + eo, 0, 0x24u);
		snprintf((char *)(out->data + eo), 32, "%s", obj_name);
		m_w16(out->data + eo + 0x20u, 1u); /* _object_type_vehicle */
		m_w16(out->data + eo + 0x22u, (uint16_t)veh_cnt);
		{
			uint32_t v_va = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, vehicles) + 0x04u);
			veh_eo = tag_data_offset + (v_va - OF_CE_TAG_BASE) + veh_cnt * 120u;
		}
	}
	else
	{
		on_va = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
		eo = tag_data_offset + (on_va - OF_CE_TAG_BASE) + (uint32_t)existing_empty_name_idx * 0x24u;
		m_w16(out->data + eo + 0x20u, 1u);
		m_w16(out->data + eo + 0x22u, (uint16_t)veh_cnt);
	}
	memset(out->data + veh_eo, 0, 120u);
	m_w16(out->data + veh_eo + 0x00u, (uint16_t)pal_idx);
	m_w16(out->data + veh_eo + 0x02u, (uint16_t)existing_empty_name_idx);
	m_w16(out->data + veh_eo + 0x04u, 0x0001u); /* _scenario_object_placement_not_automatic_bit */
	m_wf32(out->data + veh_eo + 0x08u, pos[0]);
	m_wf32(out->data + veh_eo + 0x0Cu, pos[1]);
	m_wf32(out->data + veh_eo + 0x10u, pos[2]);
	m_w16(out->data + veh_eo + 0x5Au, 0x3F3Fu);
}

static int16_t of_bake_add_object_name(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	char const *name,
	int16_t obj_type,
	int16_t placement_idx)
{
	int32_t cnt = (int32_t)m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names));
	uint32_t eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
		(uint32_t)offsetof(struct scenario, object_names), 0x24u);
	if (!eo || !out->data) return -1;
	memset(out->data + eo, 0, 0x24u);
	snprintf((char *)(out->data + eo), 32, "%s", name ? name : "");
	m_w16(out->data + eo + 0x20u, (uint16_t)obj_type);
	m_w16(out->data + eo + 0x22u, (uint16_t)placement_idx);
	return (int16_t)cnt;
}

static int16_t of_bake_add_device_group(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	char const *name,
	float initial_val)
{
	int32_t cnt = (int32_t)m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, device_groups));
	uint32_t eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
		(uint32_t)offsetof(struct scenario, device_groups), 0x34u);
	if (!eo || !out->data) return -1;
	memset(out->data + eo, 0, 0x34u);
	snprintf((char *)(out->data + eo), 32, "%s", name ? name : "");
	m_wf32(out->data + eo + 0x20u, initial_val);
	return (int16_t)cnt;
}

static int32_t of_bake_find_or_import_tag(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *primary_path,
	char const *fallback_path)
{
	int32_t idx = -1;
	uint32_t tag_cnt, i, tag_data_offset;
	char const *paths[2];
	int p;
	paths[0] = primary_path;
	paths[1] = fallback_path;
	for (p = 0; p < 2; p++)
	{
		if (!paths[p] || !paths[p][0]) continue;
		idx = openforge_cb_out_find_tag(out, *io_tag_data_offset, group_tag, paths[p]);
		if (idx >= 0) return idx;
		idx = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, group_tag, paths[p], NULL, 0u);
		if (idx >= 0) return idx;
	}
	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}
	{
		int32_t total = openforge_stock_index_count(), si;
		for (si = 0; si < total; si++)
		{
			struct openforge_stock_entry const *e = openforge_stock_index_get(si);
			if (!e || e->group_tag != group_tag || !e->tag_path[0]) continue;
			idx = openforge_cb_import_donor_tag_ex(out, io_tag_data_offset, scnr_off, group_tag, e->tag_path, e->source_file[0] ? e->source_file : NULL, 0u);
			if (idx >= 0) return idx;
		}
	}
	tag_data_offset = *io_tag_data_offset;
	tag_cnt = m_r32(out->data + tag_data_offset + 0x0Cu);
	for (i = 0; i < tag_cnt; i++)
	{
		uint32_t io = tag_data_offset + 0x28u + i * 32u;
		if (m_r32(out->data + io) == group_tag)
			return (int32_t)i;
	}
	/* Minimal valid synthetic fallback for ctrl/mach in standalone map tests */
	if (group_tag == 'ctrl' || group_tag == 'mach')
	{
		uint32_t def_foff = openforge_cb_buf_alloc(out, 0x320u, 4u);
		uint32_t h = 0xFFFFFFFFu, nm_addr = 0;
		if (def_foff && out->data)
		{
			int16_t otype = (group_tag == 'ctrl') ? 8 : 7;
			char tmp_nm[64];
			snprintf(tmp_nm, sizeof(tmp_nm), "openforge\\fallback_%s", group_tag == 'ctrl' ? "ctrl" : "mach");
			memset(out->data + def_foff, 0, 0x320u);
			openforge_cb_init_schema_null_refs(out, *io_tag_data_offset, group_tag, def_foff);
			m_w16(out->data + def_foff + 0x00u, (uint16_t)otype);
			m_wf32(out->data + def_foff + 0x04u, 0.5f); /* bounding_radius */
			m_w32(out->data + def_foff + 0x28u + 0x0Cu, 0xFFFFFFFFu); /* model */
			m_w32(out->data + def_foff + 0x38u + 0x0Cu, 0xFFFFFFFFu); /* animation_graph */
			m_w32(out->data + def_foff + 0x70u + 0x0Cu, 0xFFFFFFFFu); /* collision_model */
			m_w32(out->data + def_foff + 0x80u + 0x0Cu, 0xFFFFFFFFu); /* physics */
			return openforge_cb_alloc_custom_tag(out, *io_tag_data_offset, scnr_off,
				group_tag, (group_tag == 'ctrl' ? 'devi' : 'devi'), 'obje',
				tmp_nm, def_foff, &h, &nm_addr);
		}
	}
	return -1;
}

static void of_bake_place_named_obj(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *primary_path,
	char const *fallback_path,
	char const *obj_name,
	float const pos[3],
	float yaw,
	uint16_t placement_flags,
	int16_t pwr_grp,
	int16_t pos_grp)
{
	int32_t tag_idx = of_bake_find_or_import_tag(out, io_tag_data_offset, scnr_off, group_tag, primary_path, fallback_path);
	uint32_t tag_data_offset = *io_tag_data_offset;
	uint32_t scnr_foff = tag_data_offset + scnr_off;
	uint32_t blk_off = 0, pal_off = 0, elem_sz = 0, eo;
	int16_t obj_type = 6, pal, place_idx, nm_idx;
	int32_t prev_cnt;
	if (tag_idx < 0) return;

	if (group_tag == 'ctrl')
	{
		blk_off = (uint32_t)offsetof(struct scenario, controls);
		pal_off = (uint32_t)offsetof(struct scenario, control_palette);
		elem_sz = 64u; obj_type = 8;
	}
	else if (group_tag == 'mach')
	{
		blk_off = (uint32_t)offsetof(struct scenario, machines);
		pal_off = (uint32_t)offsetof(struct scenario, machine_palette);
		elem_sz = 64u; obj_type = 7;
	}
	else if (group_tag == 'weap')
	{
		blk_off = (uint32_t)offsetof(struct scenario, weapons);
		pal_off = (uint32_t)offsetof(struct scenario, weapon_palette);
		elem_sz = 92u; obj_type = 2;
	}
	else
	{
		blk_off = (uint32_t)offsetof(struct scenario, scenery);
		pal_off = (uint32_t)offsetof(struct scenario, scenery_palette);
		elem_sz = 72u; obj_type = 6;
	}

	pal = openforge_cb_ensure_palette(out, tag_data_offset, scnr_foff, pal_off, tag_idx);
	if (pal < 0) return;
	prev_cnt = (int32_t)m_r32(out->data + scnr_foff + blk_off);
	eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff, blk_off, elem_sz);
	if (!eo || !out->data) return;
	place_idx = (int16_t)prev_cnt;
	nm_idx = of_bake_add_object_name(out, tag_data_offset, scnr_foff, obj_name, obj_type, place_idx);

	memset(out->data + eo, 0, elem_sz);
	m_w16(out->data + eo + 0x00u, (uint16_t)pal);
	m_w16(out->data + eo + 0x02u, (uint16_t)nm_idx);
	m_w16(out->data + eo + 0x04u, placement_flags);
	m_w16(out->data + eo + 0x06u, 0u);
	m_wf32(out->data + eo + 0x08u, pos[0]);
	m_wf32(out->data + eo + 0x0Cu, pos[1]);
	m_wf32(out->data + eo + 0x10u, pos[2]);
	m_wf32(out->data + eo + 0x14u, yaw);
	if (group_tag == 'weap')
	{
		m_w16(out->data + eo + 0x48u, 9999u);
		m_w16(out->data + eo + 0x4Au, 9999u);
	}
	else if (group_tag == 'mach' || group_tag == 'ctrl')
	{
		m_w16(out->data + eo + 0x28u, (uint16_t)pwr_grp);
		m_w16(out->data + eo + 0x2Au, (uint16_t)pos_grp);
	}
}

static void of_bake_zombies_hmt(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off)
{
	static struct { char const *name; char const *text; } const s_msgs[] = {
		{ "hmt_wave",       "ZOMBIES SURVIVAL - NEW WAVE INCOMING!" },
		{ "hmt_wave_hi",    "ENDLESS HORDE - WAVE 21+ INCOMING!" },
		{ "hmt_boss_wave",  "BOSS WAVE! HEAVY HORDE INCOMING!" },
		{ "hmt_victory",    "VICTORY! ALL WAVES CLEARED!" },
		{ "hmt_ff_victory", "FIREFIGHT COMPLETE - VICTORY!" },
		{ "hmt_repair",     "Barricade repaired (+10 PTS)" },
		{ "hmt_door_open",  "Area unlocked! Next zone active." },
		{ "hmt_wallbuy",    "Weapon purchased off wall!" },
		{ "hmt_mbox",       "Mystery Box weapon acquired!" },
		{ "hmt_power_on",   "POWER ACTIVATED! Perks are now online." },
		{ "hmt_perk_jug",   "JUGGERNOG! Max Health & Shield boosted!" },
		{ "hmt_need_power", "Requires POWER SWITCH first!" },
		{ "hmt_pap_need_weap", "Hold an eligible weapon to Pack-a-Punch!" },
		{ "hmt_no_points",  "Not enough Points!" },
		{ "hmt_pts_0",      "POINTS: 0" },
		{ "hmt_pts_100",    "POINTS: 100" },
		{ "hmt_pts_200",    "POINTS: 200" },
		{ "hmt_pts_300",    "POINTS: 300" },
		{ "hmt_pts_400",    "POINTS: 400" },
		{ "hmt_pts_500",    "POINTS: 500  [WALL BUY READY]" },
		{ "hmt_pts_600",    "POINTS: 600  [WALL BUY READY]" },
		{ "hmt_pts_700",    "POINTS: 700  [WALL BUY READY]" },
		{ "hmt_pts_750",    "POINTS: 750  [BUY DOOR READY]" },
		{ "hmt_pts_900",    "POINTS: 900  [BUY DOOR READY]" },
		{ "hmt_pts_950",    "POINTS: 950  [MYSTERY BOX READY]" },
		{ "hmt_pts_1200",   "POINTS: 1200  [BOX / DOOR READY]" },
		{ "hmt_pts_1500",   "POINTS: 1500  [BOX / DOOR READY]" },
		{ "hmt_pts_2000",   "POINTS: 2000  [BOX / DOOR READY]" },
		{ "hmt_pts_2500",   "POINTS: 2500  [JUGGERNOG READY]" },
		{ "hmt_pts_3000",   "POINTS: 3000+  [ALL STATIONS READY]" },
		{ "hmt_pts_5000",   "POINTS: 5000+  [MAX ECONOMY]" },
		{ "hmt_wave_01", "WAVE 01 - SURVIVE THE HORDE!" }, { "hmt_wave_02", "WAVE 02 - SURVIVE THE HORDE!" },
		{ "hmt_wave_03", "WAVE 03 - SURVIVE THE HORDE!" }, { "hmt_wave_04", "WAVE 04 - SURVIVE THE HORDE!" },
		{ "hmt_wave_05", "WAVE 05 - SURVIVE THE HORDE!" }, { "hmt_wave_06", "WAVE 06 - SURVIVE THE HORDE!" },
		{ "hmt_wave_07", "WAVE 07 - SURVIVE THE HORDE!" }, { "hmt_wave_08", "WAVE 08 - SURVIVE THE HORDE!" },
		{ "hmt_wave_09", "WAVE 09 - SURVIVE THE HORDE!" }, { "hmt_wave_10", "WAVE 10 - SURVIVE THE HORDE!" },
		{ "hmt_wave_11", "WAVE 11 - SURVIVE THE HORDE!" }, { "hmt_wave_12", "WAVE 12 - SURVIVE THE HORDE!" },
		{ "hmt_wave_13", "WAVE 13 - SURVIVE THE HORDE!" }, { "hmt_wave_14", "WAVE 14 - SURVIVE THE HORDE!" },
		{ "hmt_wave_15", "WAVE 15 - SURVIVE THE HORDE!" }, { "hmt_wave_16", "WAVE 16 - SURVIVE THE HORDE!" },
		{ "hmt_wave_17", "WAVE 17 - SURVIVE THE HORDE!" }, { "hmt_wave_18", "WAVE 18 - SURVIVE THE HORDE!" },
		{ "hmt_wave_19", "WAVE 19 - SURVIVE THE HORDE!" }, { "hmt_wave_20", "WAVE 20 - SURVIVE THE HORDE!" },
		{ "hmt_ff_wave_01", "FIREFIGHT - WAVE 01 INCOMING!" }, { "hmt_ff_wave_02", "FIREFIGHT - WAVE 02 INCOMING!" },
		{ "hmt_ff_wave_03", "FIREFIGHT - WAVE 03 INCOMING!" }, { "hmt_ff_wave_04", "FIREFIGHT - WAVE 04 INCOMING!" },
		{ "hmt_ff_wave_05", "FIREFIGHT - WAVE 05 INCOMING!" }, { "hmt_ff_wave_06", "FIREFIGHT - WAVE 06 INCOMING!" },
		{ "hmt_ff_wave_07", "FIREFIGHT - WAVE 07 INCOMING!" }, { "hmt_ff_wave_08", "FIREFIGHT - WAVE 08 INCOMING!" },
		{ "hmt_ff_wave_09", "FIREFIGHT - WAVE 09 INCOMING!" }, { "hmt_ff_wave_10", "FIREFIGHT - WAVE 10 INCOMING!" },
		{ "hmt_ff_wave_11", "FIREFIGHT - WAVE 11 INCOMING!" }, { "hmt_ff_wave_12", "FIREFIGHT - WAVE 12 INCOMING!" },
		{ "hmt_ff_wave_13", "FIREFIGHT - WAVE 13 INCOMING!" }, { "hmt_ff_wave_14", "FIREFIGHT - WAVE 14 INCOMING!" },
		{ "hmt_ff_wave_15", "FIREFIGHT - WAVE 15 INCOMING!" }, { "hmt_ff_wave_16", "FIREFIGHT - WAVE 16 INCOMING!" },
		{ "hmt_ff_wave_17", "FIREFIGHT - WAVE 17 INCOMING!" }, { "hmt_ff_wave_18", "FIREFIGHT - WAVE 18 INCOMING!" },
		{ "hmt_ff_wave_19", "FIREFIGHT - WAVE 19 INCOMING!" }, { "hmt_ff_wave_20", "FIREFIGHT - WAVE 20 INCOMING!" }
	};
	uint32_t stock_count = (uint32_t)(sizeof(s_msgs) / sizeof(s_msgs[0]));
	struct openforge_profile const *prof = (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE) ? openforge_profiles_active_for_map() : NULL;
	uint32_t prof_count = (prof && prof->hmt_count > 0) ? (uint32_t)prof->hmt_count : 0u;
	uint32_t pap_hmt_count = (uint32_t)OPENFORGE_MAX_PAP_RECIPES;
	uint32_t msg_count = stock_count + pap_hmt_count + prof_count;
	char (*all_names)[32] = NULL;
	char (*all_texts)[128] = NULL;
	uint32_t total_chars = 0, ci, scnr_foff;
	uint32_t text_foff, elem_foff, msg_foff, def_foff;
	uint32_t hmt_handle = 0xFFFFFFFFu, hmt_nm = 0;
	int32_t hmt_idx;
	uint16_t cur_char = 0;
	uint32_t base_txt_foff = 0u;
	uint32_t base_txt_chars = 0u;
	uint32_t base_elems_foff = 0u;
	uint32_t base_elem_cnt = 0u;
	uint32_t base_msgs_foff = 0u;
	uint32_t base_msg_cnt = 0u;
	uint8_t *skip_dup = NULL;

	scnr_foff = tag_data_offset + scnr_off;
	if (s_mission.script_mode == 1)
	{
		uint32_t ex_h = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x0Cu);
		uint32_t ex_tc = m_r32(out->data + tag_data_offset + 0x0Cu);
		uint32_t ex_idx = ex_h & 0xFFFFu;
		if (ex_h != 0xFFFFFFFFu && ex_idx < ex_tc &&
			m_r32(out->data + tag_data_offset + 0x28u + ex_idx * 32u + 0x0Cu) == ex_h)
		{
			uint32_t h_va = m_r32(out->data + tag_data_offset + 0x28u + ex_idx * 32u + 0x14u);
			uint32_t h_foff = (h_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (h_va - OF_CE_TAG_BASE)) : 0u;
			if (h_foff && h_foff + 0x80u <= out->size)
			{
				uint32_t td_sz = m_r32(out->data + h_foff + 0x00u);
				uint32_t td_va = m_r32(out->data + h_foff + 0x0Cu);
				uint32_t el_c = m_r32(out->data + h_foff + 0x14u);
				uint32_t el_va = m_r32(out->data + h_foff + 0x18u);
				uint32_t ms_c = m_r32(out->data + h_foff + 0x20u);
				uint32_t ms_va = m_r32(out->data + h_foff + 0x24u);
				uint32_t td_f = (td_sz >= 2u && td_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (td_va - OF_CE_TAG_BASE)) : 0u;
				uint32_t el_f = (el_c > 0 && el_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (el_va - OF_CE_TAG_BASE)) : 0u;
				uint32_t ms_f = (ms_c > 0 && ms_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (ms_va - OF_CE_TAG_BASE)) : 0u;
				if (ms_f && ms_c <= 1024u && (uint64_t)ms_f + (uint64_t)ms_c * 0x40u <= out->size &&
					(!el_c || (el_f && el_c <= 8192u && (uint64_t)el_f + (uint64_t)el_c * 2u <= out->size)) &&
					(!td_sz || (td_f && td_sz <= 262144u && (uint64_t)td_f + (uint64_t)td_sz <= out->size)))
				{
					base_txt_foff = td_f;
					base_txt_chars = td_f ? (td_sz / 2u) : 0u;
					base_elems_foff = el_f;
					base_elem_cnt = el_f ? el_c : 0u;
					base_msgs_foff = ms_f;
					base_msg_cnt = ms_c;
				}
			}
		}
	}

	all_names = (char (*)[32])calloc(msg_count, 32u);
	all_texts = (char (*)[128])calloc(msg_count, 128u);
	skip_dup = (uint8_t *)calloc(msg_count, 1u);
	if (!all_names || !all_texts || !skip_dup)
	{
		free(all_names);
		free(all_texts);
		free(skip_dup);
		return;
	}
	for (ci = 0; ci < stock_count; ci++)
	{
		snprintf(all_names[ci], 32u, "%s", s_msgs[ci].name);
		snprintf(all_texts[ci], 128u, "%s", s_msgs[ci].text);
	}
	for (ci = 0; ci < pap_hmt_count; ci++)
	{
		struct openforge_pap_recipe const *pr = &s_mission.pap_recipes[ci];
		snprintf(all_names[stock_count + ci], 32u, "hmt_pap_r%lu", (unsigned long)ci);
		if (pr->active && pr->display_name[0])
			snprintf(all_texts[stock_count + ci], 128u, "PACK-A-PUNCH! Upgraded to %s!", pr->display_name);
		else
			snprintf(all_texts[stock_count + ci], 128u, "PACK-A-PUNCH! Weapon upgraded!");
	}
	for (ci = 0; ci < prof_count; ci++)
	{
		snprintf(all_names[stock_count + pap_hmt_count + ci], 32u, "%s", prof->hmt_msgs[ci].key);
		openforge_profiles_expand_hmt_text(prof, prof->hmt_msgs[ci].text, all_texts[stock_count + pap_hmt_count + ci], 128u);
	}

	{
		uint32_t new_msg_cnt = 0u;
		total_chars = base_txt_chars;
		for (ci = 0; ci < msg_count; ci++)
		{
			uint32_t bi;
			for (bi = 0; bi < base_msg_cnt && base_msgs_foff; bi++)
			{
				if (_stricmp((char const *)(out->data + base_msgs_foff + bi * 0x40u), all_names[ci]) == 0)
				{
					skip_dup[ci] = 1u;
					break;
				}
			}
			if (!skip_dup[ci])
			{
				uint32_t add_chars = (uint32_t)strlen(all_texts[ci]) + 1u;
				if (total_chars + add_chars > 65535u)
				{
					skip_dup[ci] = 1u;
					continue;
				}
				total_chars += add_chars;
				new_msg_cnt++;
			}
		}

		text_foff = openforge_cb_buf_alloc(out, (total_chars > 0 ? total_chars : 1u) * 2u, 4u);
		elem_foff = openforge_cb_buf_alloc(out, (base_elem_cnt + new_msg_cnt > 0 ? base_elem_cnt + new_msg_cnt : 1u) * 2u, 4u);
		msg_foff  = openforge_cb_buf_alloc(out, (base_msg_cnt + new_msg_cnt > 0 ? base_msg_cnt + new_msg_cnt : 1u) * 0x40u, 4u);
		def_foff  = openforge_cb_buf_alloc(out, 0x80u, 4u);
		if (!text_foff || !elem_foff || !msg_foff || !def_foff || !out->data)
		{
			free(all_names);
			free(all_texts);
			free(skip_dup);
			return;
		}

		memset(out->data + text_foff, 0, (total_chars > 0 ? total_chars : 1u) * 2u);
		memset(out->data + elem_foff, 0, (base_elem_cnt + new_msg_cnt > 0 ? base_elem_cnt + new_msg_cnt : 1u) * 2u);
		memset(out->data + msg_foff, 0, (base_msg_cnt + new_msg_cnt > 0 ? base_msg_cnt + new_msg_cnt : 1u) * 0x40u);
		memset(out->data + def_foff, 0, 0x80u);

		if (base_txt_foff && base_txt_chars > 0u)
			memcpy(out->data + text_foff, out->data + base_txt_foff, base_txt_chars * 2u);
		if (base_elems_foff && base_elem_cnt > 0u)
			memcpy(out->data + elem_foff, out->data + base_elems_foff, base_elem_cnt * 2u);
		if (base_msgs_foff && base_msg_cnt > 0u)
			memcpy(out->data + msg_foff, out->data + base_msgs_foff, base_msg_cnt * 0x40u);

		cur_char = (uint16_t)base_txt_chars;
		{
			uint32_t out_elem_idx = base_elem_cnt;
			uint32_t out_msg_idx = base_msg_cnt;
			for (ci = 0; ci < msg_count; ci++)
			{
				size_t slen, k;
				uint32_t mo, eo;
				if (skip_dup[ci])
					continue;
				slen = strlen(all_texts[ci]);
				mo = msg_foff + out_msg_idx * 0x40u;
				eo = elem_foff + out_elem_idx * 2u;
				for (k = 0; k <= slen; k++)
				{
					uint16_t wc = (k < slen) ? (uint16_t)(uint8_t)all_texts[ci][k] : 0u;
					m_w16(out->data + text_foff + ((uint32_t)cur_char + (uint32_t)k) * 2u, wc);
				}
				out->data[eo + 0] = 0u; /* _hud_message_type_text */
				out->data[eo + 1] = (uint8_t)(slen + 1u);

				snprintf((char *)(out->data + mo + 0x00u), 32, "%s", all_names[ci]);
				m_w16(out->data + mo + 0x20u, cur_char);
				m_w16(out->data + mo + 0x22u, (uint16_t)out_elem_idx);
				out->data[mo + 0x24u] = 1u;

				cur_char = (uint16_t)(cur_char + (uint16_t)(slen + 1u));
				out_elem_idx++;
				out_msg_idx++;
			}
			free(all_names);
			free(all_texts);
			free(skip_dup);

			/* Fill struct hud_message_text_definition (0x80 bytes) */
			m_w32(out->data + def_foff + 0x00u, total_chars * 2u);
			m_w32(out->data + def_foff + 0x0Cu, OF_CE_TAG_BASE + (text_foff - tag_data_offset));
			m_w32(out->data + def_foff + 0x14u, base_elem_cnt + new_msg_cnt);
			m_w32(out->data + def_foff + 0x18u, OF_CE_TAG_BASE + (elem_foff - tag_data_offset));
			m_w32(out->data + def_foff + 0x20u, base_msg_cnt + new_msg_cnt);
			m_w32(out->data + def_foff + 0x24u, OF_CE_TAG_BASE + (msg_foff - tag_data_offset));
		}
	}

	hmt_idx = openforge_cb_alloc_custom_tag(out, tag_data_offset, scnr_off,
		'hmt ', 0xFFFFFFFFu, 0xFFFFFFFFu, "openforge\\zombies_hud",
		def_foff, &hmt_handle, &hmt_nm);
	if (hmt_idx >= 0 && hmt_handle != 0xFFFFFFFFu)
	{
		scnr_foff = tag_data_offset + scnr_off;
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x00u, 'hmt ');
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x04u, hmt_nm);
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x08u, 0u);
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x0Cu, hmt_handle);
	}
}

static void of_bake_cutscene_titles(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off)
{
	int title_indices[OPENFORGE_MAX_CUTSCENE_TITLES];
	int new_cnt = 0, i;
	uint32_t tag_data_offset, scnr_foff;
	uint32_t base_cnt = 0u, base_foff = 0u;
	uint32_t ex_h, ex_tc, ex_idx, total_cnt;
	uint32_t arr_foff, def_foff;
	uint32_t ustr_handle = 0xFFFFFFFFu, ustr_nm = 0u;
	int32_t ustr_idx;

	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_TITLES; i++)
	{
		if (s_mission.titles[i].active && s_mission.titles[i].name[0])
			title_indices[new_cnt++] = i;
	}
	if (new_cnt == 0)
		return;

	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	ex_h = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ingame_help_text) + 0x0Cu);
	ex_tc = m_r32(out->data + tag_data_offset + 0x0Cu);
	ex_idx = ex_h & 0xFFFFu;
	if (ex_h != 0xFFFFFFFFu && ex_idx < ex_tc &&
		m_r32(out->data + tag_data_offset + 0x28u + ex_idx * 32u + 0x0Cu) == ex_h)
	{
		uint32_t u_va = m_r32(out->data + tag_data_offset + 0x28u + ex_idx * 32u + 0x14u);
		uint32_t u_foff = (u_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (u_va - OF_CE_TAG_BASE)) : 0u;
		if (u_foff && u_foff + 12u <= out->size)
		{
			uint32_t sc = m_r32(out->data + u_foff + 0x00u);
			uint32_t sva = m_r32(out->data + u_foff + 0x04u);
			uint32_t sf = (sc > 0u && sva >= OF_CE_TAG_BASE) ? (tag_data_offset + (sva - OF_CE_TAG_BASE)) : 0u;
			if (sf && sc <= 1024u && (uint64_t)sf + (uint64_t)sc * 20u <= out->size)
			{
				base_cnt = sc;
				base_foff = sf;
			}
		}
	}

	total_cnt = base_cnt + (uint32_t)new_cnt;
	arr_foff = openforge_cb_buf_alloc(out, total_cnt * 20u, 4u);
	def_foff = openforge_cb_buf_alloc(out, 12u, 4u);
	if (!arr_foff || !def_foff || !out->data)
		return;

	for (i = 0; i < (int)base_cnt; i++)
	{
		uint32_t src_e = base_foff + (uint32_t)i * 20u;
		uint32_t dst_e = arr_foff + (uint32_t)i * 20u;
		uint32_t ssz = m_r32(out->data + src_e + 0x00u);
		uint32_t sva = m_r32(out->data + src_e + 0x0Cu);
		memset(out->data + dst_e, 0, 20u);
		if (ssz >= 2u && (ssz % 2u) == 0u && sva >= OF_CE_TAG_BASE)
		{
			m_w32(out->data + dst_e + 0x00u, ssz);
			m_w32(out->data + dst_e + 0x0Cu, sva);
		}
		else
		{
			uint32_t empty_f = openforge_cb_buf_alloc(out, 2u, 2u);
			if (empty_f && out->data)
			{
				dst_e = arr_foff + (uint32_t)i * 20u;
				m_w16(out->data + empty_f, 0u);
				m_w32(out->data + dst_e + 0x00u, 2u);
				m_w32(out->data + dst_e + 0x0Cu, OF_CE_TAG_BASE + (empty_f - tag_data_offset));
			}
		}
	}

	for (i = 0; i < new_cnt; i++)
	{
		struct openforge_cutscene_title_entry const *tt = &s_mission.titles[title_indices[i]];
		char const *txt = tt->text[0] ? tt->text : tt->name;
		size_t slen = strlen(txt);
		uint32_t byte_sz = (uint32_t)(slen + 1u) * 2u;
		uint32_t str_f = openforge_cb_buf_alloc(out, byte_sz, 2u);
		uint32_t dst_e = arr_foff + (base_cnt + (uint32_t)i) * 20u;
		size_t k;
		if (!str_f || !out->data)
			return;
		memset(out->data + dst_e, 0, 20u);
		for (k = 0; k <= slen; k++)
			m_w16(out->data + str_f + (uint32_t)k * 2u, (k < slen) ? (uint16_t)(uint8_t)txt[k] : 0u);
		m_w32(out->data + dst_e + 0x00u, byte_sz);
		m_w32(out->data + dst_e + 0x0Cu, OF_CE_TAG_BASE + (str_f - tag_data_offset));
	}

	memset(out->data + def_foff, 0, 12u);
	m_w32(out->data + def_foff + 0x00u, total_cnt);
	m_w32(out->data + def_foff + 0x04u, OF_CE_TAG_BASE + (arr_foff - tag_data_offset));

	ustr_idx = openforge_cb_alloc_custom_tag(out, tag_data_offset, scnr_off,
		'ustr', 0xFFFFFFFFu, 0xFFFFFFFFu, "openforge\\mission_titles",
		def_foff, &ustr_handle, &ustr_nm);
	if (ustr_idx >= 0 && ustr_handle != 0xFFFFFFFFu)
	{
		scnr_foff = tag_data_offset + scnr_off;
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ingame_help_text) + 0x00u, 'ustr');
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ingame_help_text) + 0x04u, ustr_nm);
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ingame_help_text) + 0x08u, 0u);
		m_w32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ingame_help_text) + 0x0Cu, ustr_handle);
	}

	scnr_foff = tag_data_offset + scnr_off;
	for (i = 0; i < new_cnt; i++)
	{
		struct openforge_cutscene_title_entry const *tt = &s_mission.titles[title_indices[i]];
		uint32_t eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, cutscene_chapter_titles), 0x60u);
		if (eo && out->data)
		{
			memset(out->data + eo, 0, 0x60u);
			snprintf((char *)(out->data + eo + 0x04u), 32, "%s", tt->name);
			m_w16(out->data + eo + 0x30u, (uint16_t)(base_cnt + (uint32_t)i));
			m_w16(out->data + eo + 0x32u, 0u); /* style */
			m_w16(out->data + eo + 0x34u, 2u); /* center justification */
			m_w32(out->data + eo + 0x3Cu, 0xFFFFFFFFu); /* white foreground */
			m_w32(out->data + eo + 0x40u, 0xFF000000u); /* black shadow */
			m_wf32(out->data + eo + 0x44u, tt->fade_in > 0.05f ? tt->fade_in : 1.0f);
			m_wf32(out->data + eo + 0x48u, tt->up_time > 0.1f ? tt->up_time : 4.0f);
			m_wf32(out->data + eo + 0x4Cu, tt->fade_out > 0.05f ? tt->fade_out : 1.0f);
		}
	}
	*io_tag_data_offset = tag_data_offset;
}

static int of_resolve_ref_tag_name(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t ref_foff,
	char *out_name,
	size_t out_sz)
{
	uint32_t hdl, tc, idx, inst_off, nva, nfoff;
	if (!out || !out->data || !ref_foff || ref_foff + 16u > out->size || !out_name || out_sz == 0)
		return 0;
	out_name[0] = '\0';
	hdl = m_r32(out->data + ref_foff + 12u);
	if (hdl == 0xFFFFFFFFu)
		return 0;
	tc = m_r32(out->data + tag_data_offset + 0x0Cu);
	idx = hdl & 0xFFFFu;
	if (idx >= tc)
		return 0;
	inst_off = tag_data_offset + 0x28u + idx * 32u;
	if (inst_off + 32u > out->size || m_r32(out->data + inst_off + 0x0Cu) != hdl)
		return 0;
	nva = m_r32(out->data + inst_off + 0x10u);
	if (nva < OF_CE_TAG_BASE)
		return 0;
	nfoff = tag_data_offset + (nva - OF_CE_TAG_BASE);
	if (nfoff >= out->size || !memchr(out->data + nfoff, 0, out->size - nfoff))
		return 0;
	snprintf(out_name, out_sz, "%s", (char const *)(out->data + nfoff));
	return out_name[0] != '\0';
}

static int of_pap_clone_and_scale_jpt(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t ref_foff,
	char const *dst_j_name,
	float dmg_mult)
{
	char src_j_name[256];
	uint32_t j_foff = 0, j_hdl = 0, j_na = 0;
	int32_t j_idx;

	if (!of_resolve_ref_tag_name(out, tag_data_offset, ref_foff, src_j_name, sizeof(src_j_name)))
		return 0;
	j_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'jpt!', dst_j_name);
	if (j_idx >= 0)
	{
		uint32_t inst_off = tag_data_offset + 0x28u + (uint32_t)j_idx * 32u;
		j_hdl = m_r32(out->data + inst_off + 0x0Cu);
		j_na = m_r32(out->data + inst_off + 0x10u);
		m_w32(out->data + ref_foff + 4u, j_na);
		m_w32(out->data + ref_foff + 8u, 0u);
		m_w32(out->data + ref_foff + 12u, j_hdl);
		return 1;
	}
	j_idx = openforge_cb_clone_tag(&out->data, &out->size, tag_data_offset, scnr_off,
		'jpt!', src_j_name, dst_j_name, &j_foff, &j_hdl, &j_na);
	out->capacity = out->size;
	if (j_idx < 0 || !j_foff || j_foff + sizeof(struct damage_effect_definition) > out->size)
		return 0;
	{
		uint32_t dmin = j_foff + (uint32_t)offsetof(struct damage_effect_definition, damage.damage_minimum);
		uint32_t dlo = j_foff + (uint32_t)offsetof(struct damage_effect_definition, damage.damage_lower_bound);
		uint32_t dhi = j_foff + (uint32_t)offsetof(struct damage_effect_definition, damage.damage_upper_bound);
		m_w32(out->data + ref_foff + 4u, j_na);
		m_w32(out->data + ref_foff + 8u, 0u);
		m_w32(out->data + ref_foff + 12u, j_hdl);
		m_wf32(out->data + dmin, m_rf32(out->data + dmin) * dmg_mult);
		m_wf32(out->data + dlo, m_rf32(out->data + dlo) * dmg_mult);
		m_wf32(out->data + dhi, m_rf32(out->data + dhi) * dmg_mult);
	}
	return 1;
}

static int of_bake_pap_weapon_clone(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct openforge_pap_recipe const *rc,
	int rc_idx,
	char *out_upg_path,
	size_t out_upg_sz)
{
	char const *leaf;
	char stem[48], upg_name[128];
	uint32_t w_foff = 0, w_hdl = 0, w_na = 0;
	int32_t w_idx, si = 0, mg_cnt = 0;
	if (!out || !out->data || !rc || !rc->active || !rc->base_weapon_path[0])
		return 0;
	if (openforge_cb_out_find_tag(out, tag_data_offset, 'weap', rc->base_weapon_path) < 0)
		return 0;
	if (rc->upgraded_weapon_path[0] && _strnicmp(rc->upgraded_weapon_path, "auto:", 5) != 0)
	{
		if (openforge_cb_out_find_tag(out, tag_data_offset, 'weap', rc->upgraded_weapon_path) < 0)
			return 0;
		snprintf(out_upg_path, out_upg_sz, "%s", rc->upgraded_weapon_path);
		return 1;
	}

	leaf = strrchr(rc->base_weapon_path, '\\');
	leaf = leaf ? (leaf + 1) : rc->base_weapon_path;
	for (; leaf[si] && si < 40; si++)
	{
		char c = leaf[si];
		stem[si] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) ? (char)tolower((unsigned char)c) : '_';
	}
	stem[si] = '\0';
	snprintf(upg_name, sizeof(upg_name), "openforge\\pap\\%s_pap", stem[0] ? stem : "weap");
	if (openforge_cb_out_find_tag(out, tag_data_offset, 'weap', upg_name) >= 0)
	{
		int32_t k;
		for (k = 0; k < rc_idx; k++)
		{
			if (s_mission.pap_recipes[k].active &&
				_stricmp(s_mission.pap_recipes[k].base_weapon_path, rc->base_weapon_path) == 0)
			{
				snprintf(out_upg_path, out_upg_sz, "%s", upg_name);
				return 1;
			}
		}
		snprintf(upg_name, sizeof(upg_name), "openforge\\pap\\%s_s%d_pap", stem[0] ? stem : "weap", rc_idx);
		snprintf(stem + strlen(stem), sizeof(stem) - strlen(stem), "_s%d", rc_idx);
	}
	snprintf(out_upg_path, out_upg_sz, "%s", upg_name);

	if (openforge_cb_out_find_tag(out, tag_data_offset, 'weap', upg_name) >= 0)
		return 1;

	w_idx = openforge_cb_clone_tag(&out->data, &out->size, tag_data_offset, scnr_off,
		'weap', rc->base_weapon_path, upg_name, &w_foff, &w_hdl, &w_na);
	out->capacity = out->size;
	if (w_idx < 0 || !w_foff || w_foff + sizeof(struct weapon_definition) > out->size)
		return 0;

	/* openforge_cb_clone_tag already deep-cloned magazines and triggers; edit in place. */
	{
		uint32_t mg_off = w_foff + (uint32_t)offsetof(struct weapon_definition, weapon.magazines);
		uint32_t mg_va = m_r32(out->data + mg_off + 4u);
		mg_cnt = (int32_t)m_r32(out->data + mg_off);
		if (mg_cnt > 0 && mg_cnt <= 4 && mg_va >= OF_CE_TAG_BASE)
		{
			uint32_t src_mg = tag_data_offset + (mg_va - OF_CE_TAG_BASE);
			uint32_t blk_sz = (uint32_t)mg_cnt * (uint32_t)sizeof(struct weapon_magazine_definition);
			if (src_mg + blk_sz <= out->size)
			{
				int32_t mi;
				for (mi = 0; mi < mg_cnt; mi++)
				{
					uint32_t bm = src_mg + (uint32_t)mi * (uint32_t)sizeof(struct weapon_magazine_definition);
					uint32_t o_ri = bm + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_total_initial);
					uint32_t o_rm = bm + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_total_maximum);
					uint32_t o_rl = bm + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_loaded_maximum);
					uint32_t o_rr = bm + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_reloaded);
					int ri = (int)((float)(int16_t)m_r16(out->data + o_ri) * rc->mag_mult + 0.5f);
					int rm = (int)((float)(int16_t)m_r16(out->data + o_rm) * rc->mag_mult + 0.5f);
					int rl = (int)((float)(int16_t)m_r16(out->data + o_rl) * rc->mag_mult + 0.5f);
					int rr = (int)((float)(int16_t)m_r16(out->data + o_rr) * rc->mag_mult + 0.5f);
					if (ri > 0) m_w16(out->data + o_ri, (uint16_t)(ri > 32000 ? 32000 : ri));
					if (rm > 0) m_w16(out->data + o_rm, (uint16_t)(rm > 32000 ? 32000 : rm));
					if (rl > 0) m_w16(out->data + o_rl, (uint16_t)(rl > 32000 ? 32000 : rl));
					if (rr > 0) m_w16(out->data + o_rr, (uint16_t)(rr > 32000 ? 32000 : rr));
				}
			}
		}
	}

	{
		uint32_t tr_off = w_foff + (uint32_t)offsetof(struct weapon_definition, weapon.triggers);
		int32_t tr_cnt = (int32_t)m_r32(out->data + tr_off);
		uint32_t tr_va = m_r32(out->data + tr_off + 4u);
		if (tr_cnt > 0 && tr_cnt <= 4 && tr_va >= OF_CE_TAG_BASE)
		{
			uint32_t src_tr = tag_data_offset + (tr_va - OF_CE_TAG_BASE);
			uint32_t blk_sz = (uint32_t)tr_cnt * (uint32_t)sizeof(struct weapon_trigger_definition);
			if (src_tr + blk_sz <= out->size)
			{
				int32_t ti;
				for (ti = 0; ti < tr_cnt; ti++)
				{
					uint32_t bt = src_tr + (uint32_t)ti * (uint32_t)sizeof(struct weapon_trigger_definition);
					(void)mg_cnt;
					if (rc->mag_mult > 0.25f && rc->mag_mult != 1.0f)
					{
						uint32_t o_heat = bt + (uint32_t)offsetof(struct weapon_trigger_definition, heat_generated_per_round);
						uint32_t o_age = bt + (uint32_t)offsetof(struct weapon_trigger_definition, age_generated_per_round);
						float hv = m_rf32(out->data + o_heat);
						float av = m_rf32(out->data + o_age);
						if (hv > 0.0f) m_wf32(out->data + o_heat, hv / rc->mag_mult);
						if (av > 0.0f) m_wf32(out->data + o_age, av / rc->mag_mult);
					}
					if (rc->rof_mult != 1.0f)
					{
						uint32_t o_ir = bt + (uint32_t)offsetof(struct weapon_trigger_definition, initial_rate_of_fire);
						uint32_t o_fr = bt + (uint32_t)offsetof(struct weapon_trigger_definition, final_rate_of_fire);
						m_wf32(out->data + o_ir, m_rf32(out->data + o_ir) * rc->rof_mult);
						m_wf32(out->data + o_fr, m_rf32(out->data + o_fr) * rc->rof_mult);
					}
					if (rc->damage_mult != 1.0f)
					{
						uint32_t pj_ref = bt + (uint32_t)offsetof(struct weapon_trigger_definition, projectile);
						char src_pj_name[256], dst_pj_name[256];
						if (of_resolve_ref_tag_name(out, tag_data_offset, pj_ref, src_pj_name, sizeof(src_pj_name)))
						{
							uint32_t p_foff = 0, p_hdl = 0, p_na = 0;
							int32_t p_idx;
							if (ti == 0)
								snprintf(dst_pj_name, sizeof(dst_pj_name), "openforge\\pap\\%s_pap_proj", stem[0] ? stem : "weap");
							else
								snprintf(dst_pj_name, sizeof(dst_pj_name), "openforge\\pap\\%s_pap_proj%d", stem[0] ? stem : "weap", (int)ti);
							p_idx = openforge_cb_clone_tag(&out->data, &out->size, tag_data_offset, scnr_off,
								'proj', src_pj_name, dst_pj_name, &p_foff, &p_hdl, &p_na);
							out->capacity = out->size;
							if (p_idx >= 0 && p_foff && p_foff + sizeof(struct projectile_definition) <= out->size)
							{
								char j_imp_nm[128], j_att_nm[128], src_eff_nm[256];
								uint32_t eff_ref;
								m_w32(out->data + pj_ref + 4u, p_na);
								m_w32(out->data + pj_ref + 8u, 0u);
								m_w32(out->data + pj_ref + 12u, p_hdl);

								if (ti == 0)
									snprintf(j_imp_nm, sizeof(j_imp_nm), "openforge\\pap\\%s_pap_jpt", stem[0] ? stem : "weap");
								else
									snprintf(j_imp_nm, sizeof(j_imp_nm), "openforge\\pap\\%s_pap_jpt%d", stem[0] ? stem : "weap", (int)ti);
								of_pap_clone_and_scale_jpt(out, tag_data_offset, scnr_off,
									p_foff + (uint32_t)offsetof(struct projectile_definition, projectile.impact_damage),
									j_imp_nm, rc->damage_mult);

								snprintf(j_att_nm, sizeof(j_att_nm), "openforge\\pap\\%s_pap_att%d", stem[0] ? stem : "weap", (int)ti);
								of_pap_clone_and_scale_jpt(out, tag_data_offset, scnr_off,
									p_foff + (uint32_t)offsetof(struct projectile_definition, projectile.attached_detonation_damage),
									j_att_nm, rc->damage_mult);

								eff_ref = p_foff + (uint32_t)offsetof(struct projectile_definition, projectile.effect);
								if (of_resolve_ref_tag_name(out, tag_data_offset, eff_ref, src_eff_nm, sizeof(src_eff_nm)))
								{
									char dst_eff_nm[128];
									uint32_t e_foff = 0, e_hdl = 0, e_na = 0;
									int32_t e_idx;
									snprintf(dst_eff_nm, sizeof(dst_eff_nm), "openforge\\pap\\%s_pap_eff%d", stem[0] ? stem : "weap", (int)ti);
									e_idx = openforge_cb_clone_tag(&out->data, &out->size, tag_data_offset, scnr_off,
										'effe', src_eff_nm, dst_eff_nm, &e_foff, &e_hdl, &e_na);
									out->capacity = out->size;
									if (e_idx >= 0 && e_foff && e_foff + sizeof(struct effect_definition) <= out->size)
									{
										int32_t ev_cnt = (int32_t)m_r32(out->data + e_foff + (uint32_t)offsetof(struct effect_definition, events));
										uint32_t ev_va = m_r32(out->data + e_foff + (uint32_t)offsetof(struct effect_definition, events) + 4u);
										m_w32(out->data + eff_ref + 4u, e_na);
										m_w32(out->data + eff_ref + 8u, 0u);
										m_w32(out->data + eff_ref + 12u, e_hdl);
										if (ev_cnt > 0 && ev_cnt <= 32 && ev_va >= OF_CE_TAG_BASE)
										{
											uint32_t ev_foff = tag_data_offset + (ev_va - OF_CE_TAG_BASE);
											if (ev_foff + (uint32_t)ev_cnt * (uint32_t)sizeof(struct effect_event_definition) <= out->size)
											{
												int32_t ei;
												for (ei = 0; ei < ev_cnt; ei++)
												{
													uint32_t cur_ev = ev_foff + (uint32_t)ei * (uint32_t)sizeof(struct effect_event_definition);
													int32_t pt_cnt = (int32_t)m_r32(out->data + cur_ev + (uint32_t)offsetof(struct effect_event_definition, parts));
													uint32_t pt_va = m_r32(out->data + cur_ev + (uint32_t)offsetof(struct effect_event_definition, parts) + 4u);
													if (pt_cnt > 0 && pt_cnt <= 64 && pt_va >= OF_CE_TAG_BASE)
													{
														uint32_t pt_foff = tag_data_offset + (pt_va - OF_CE_TAG_BASE);
														if (pt_foff + (uint32_t)pt_cnt * (uint32_t)sizeof(struct effect_part_definition) <= out->size)
														{
															int32_t pi;
															for (pi = 0; pi < pt_cnt; pi++)
															{
																uint32_t cur_pt = pt_foff + (uint32_t)pi * (uint32_t)sizeof(struct effect_part_definition);
																uint32_t ref_off = cur_pt + (uint32_t)offsetof(struct effect_part_definition, reference);
																if (m_r32(out->data + ref_off) == 'jpt!')
																{
																	char j_part_nm[128];
																	snprintf(j_part_nm, sizeof(j_part_nm), "openforge\\pap\\%s_pap_ej%d_%d_%d",
																		stem[0] ? stem : "weap", (int)ti, (int)ei, (int)pi);
																	of_pap_clone_and_scale_jpt(out, tag_data_offset, scnr_off,
																		ref_off, j_part_nm, rc->damage_mult);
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
			}
		}
	}
	return 1;
}

static void of_bake_zombies_stations(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off)
{
	static char const *const s_wb_weap[5] = {
		"weapons\\shotgun\\shotgun",
		"weapons\\sniper rifle\\sniper rifle",
		"weapons\\rocket launcher\\rocket launcher",
		"weapons\\needler\\needler",
		"weapons\\plasma rifle\\plasma rifle"
	};
	int i, rk;
	char const *ctrl_path = "levels\\b30\\devices\\interior tech objects\\holo control\\holo control";
	char const *door_path = "levels\\b30\\devices\\doors\\door small\\door small";
	char const *plank_path = "scenery\\h_barricade_large\\h_barricade_large";
	char const *plank_fb = "scenery\\rocks\\boulder\\boulder";
	char const *weap_fb = "weapons\\assault rifle\\assault rifle";

	memset(s_mission.pap_baked, 0, sizeof(s_mission.pap_baked));
	for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
	{
		struct openforge_zombie_station const *st = &s_mission.z_stations[i];
		char cnm[32], onm[32], tvnm[32], gnm[32];
		int16_t grp_idx;
		uint32_t tag_data_offset, scnr_foff;
		if (!st->active) continue;

		tag_data_offset = *io_tag_data_offset;
		scnr_foff = tag_data_offset + scnr_off;

		if (st->kind == OF_ZST_BARRICADE)
		{
			uint32_t tv_eo;
			float fx = cosf(st->yaw), fy = sinf(st->yaw), lx = -fy, ly = fx;
			float p1[3] = { st->pos[0], st->pos[1], st->pos[2] };
			float p2[3] = { st->pos[0], st->pos[1], st->pos[2] + 0.55f };
			float p3[3] = { st->pos[0], st->pos[1], st->pos[2] + 1.10f };
			float cp[3] = { st->pos[0] - fx * 0.9f, st->pos[1] - fy * 0.9f, st->pos[2] };
			snprintf(tvnm, sizeof(tvnm), "z_bar%d_tv", i);
			tv_eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
				(uint32_t)offsetof(struct scenario, trigger_volumes), 0x60u);
			if (tv_eo && out->data)
			{
				m_w16(out->data + tv_eo + 0x00u, 1);
				snprintf((char *)(out->data + tv_eo + 0x04u), 32, "%s", tvnm);
				m_wf32(out->data + tv_eo + 0x30u, fx);
				m_wf32(out->data + tv_eo + 0x34u, fy);
				m_wf32(out->data + tv_eo + 0x44u, 1.0f);
				m_wf32(out->data + tv_eo + 0x48u, st->pos[0] - 1.5f * fx - 1.5f * lx);
				m_wf32(out->data + tv_eo + 0x4Cu, st->pos[1] - 1.5f * fy - 1.5f * ly);
				m_wf32(out->data + tv_eo + 0x50u, st->pos[2] - 1.5f);
				m_wf32(out->data + tv_eo + 0x54u, 3.0f);
				m_wf32(out->data + tv_eo + 0x58u, 3.0f);
				m_wf32(out->data + tv_eo + 0x5Cu, 3.0f);
			}
			snprintf(gnm, sizeof(gnm), "z_bar%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_bar%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, cp, st->yaw, 0u, -1, grp_idx);
			snprintf(onm, sizeof(onm), "z_bar%d_p1", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'scen', plank_path, plank_fb, onm, p1, st->yaw, 0u, -1, -1);
			snprintf(onm, sizeof(onm), "z_bar%d_p2", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'scen', plank_path, plank_fb, onm, p2, st->yaw, 0u, -1, -1);
			snprintf(onm, sizeof(onm), "z_bar%d_p3", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'scen', plank_path, plank_fb, onm, p3, st->yaw, 0u, -1, -1);
		}
		else if (st->kind == OF_ZST_BUY_DOOR)
		{
			float cp[3] = { st->pos[0] - cosf(st->yaw) * 1.1f, st->pos[1] - sinf(st->yaw) * 1.1f, st->pos[2] };
			snprintf(gnm, sizeof(gnm), "z_door%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_door%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, cp, st->yaw, 0u, -1, grp_idx);
			snprintf(onm, sizeof(onm), "z_door%d_mach", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'mach', door_path, NULL, onm, st->pos, st->yaw, 0u, -1, -1);
		}
		else if (st->kind == OF_ZST_WALL_BUY)
		{
			int wp = st->weapon_preset % 5;
			float wpos[3] = { st->pos[0], st->pos[1], st->pos[2] + 0.65f };
			char const *wpath = st->custom_weapon_path[0] ? st->custom_weapon_path : s_wb_weap[wp];
			snprintf(gnm, sizeof(gnm), "z_wb%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_wb%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, st->pos, st->yaw, 0u, -1, grp_idx);
			snprintf(onm, sizeof(onm), "z_wb%d_weap", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'weap', wpath, weap_fb, onm, wpos, st->yaw, 1u, -1, -1);
		}
		else if (st->kind == OF_ZST_MYSTERY_BOX)
		{
			int w;
			float wpos[3] = { st->pos[0], st->pos[1], st->pos[2] + 0.8f };
			snprintf(gnm, sizeof(gnm), "z_mbox%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_mbox%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, st->pos, st->yaw, 0u, -1, grp_idx);
			for (w = 0; w < 5; w++)
			{
				snprintf(onm, sizeof(onm), "z_mbox%d_w%d", i, w + 1);
				of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'weap', s_wb_weap[w], weap_fb, onm, wpos, st->yaw, 1u, -1, -1);
			}
		}
		else if (st->kind == OF_ZST_POWER_SWITCH)
		{
			snprintf(gnm, sizeof(gnm), "z_pwr%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_pwr%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, st->pos, st->yaw, 0u, -1, grp_idx);
		}
		else if (st->kind == OF_ZST_JUGGERNOG || st->kind == OF_ZST_RESUPPLY)
		{
			snprintf(gnm, sizeof(gnm), "z_perk%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_perk%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, st->pos, st->yaw, 0u, -1, grp_idx);
		}
		else if (st->kind == OF_ZST_PACK_A_PUNCH)
		{
			int wp = st->weapon_preset % 5;
			float wpos[3] = { st->pos[0], st->pos[1], st->pos[2] + 0.7f };
			char const *wpath = st->custom_weapon_path[0] ? st->custom_weapon_path : s_wb_weap[wp];
			int baked_recipes = 0;
			snprintf(gnm, sizeof(gnm), "z_pap%d_grp", i);
			grp_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, gnm, 0.0f);
			snprintf(cnm, sizeof(cnm), "z_pap%d_ctrl", i);
			of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'ctrl', ctrl_path, NULL, cnm, st->pos, st->yaw, 0u, -1, grp_idx);
			tag_data_offset = *io_tag_data_offset;
			scnr_foff = tag_data_offset + scnr_off;
			for (rk = 0; rk < OPENFORGE_MAX_PAP_RECIPES; rk++)
			{
				char upg_path[128] = "";
				if (!s_mission.pap_recipes[rk].active)
					continue;
				if (of_bake_pap_weapon_clone(out, *io_tag_data_offset, scnr_off,
						&s_mission.pap_recipes[rk], rk, upg_path, sizeof(upg_path)))
				{
					snprintf(onm, sizeof(onm), "z_pap%d_r%d", i, rk);
					of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'weap', upg_path, weap_fb, onm, wpos, st->yaw, 1u, -1, -1);
					s_mission.pap_baked[rk] = 1u;
					baked_recipes++;
					tag_data_offset = *io_tag_data_offset;
					scnr_foff = tag_data_offset + scnr_off;
				}
			}
			if (baked_recipes == 0)
			{
				snprintf(onm, sizeof(onm), "z_pap%d_weap", i);
				of_bake_place_named_obj(out, io_tag_data_offset, scnr_off, 'weap', wpath, weap_fb, onm, wpos, st->yaw, 1u, -1, -1);
			}
		}
	}
}

static int of_mission_register_named_live_obj(int32_t live_idx, char const *prefix, char *out_name, size_t out_sz)
{
	struct forge_live_instance const *inst;
	int i;
	if (live_idx < 0 || live_idx >= g_forge.live_instance_count || !g_forge.live_instances[live_idx].active)
		return -1;
	inst = &g_forge.live_instances[live_idx];
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		if (!s_mission.named_objects[i].active)
		{
			struct openforge_named_object_entry *ne = &s_mission.named_objects[i];
			memset(ne, 0, sizeof(*ne));
			ne->active = 1;
			snprintf(ne->name, sizeof(ne->name), "%s_%02d", prefix, i);
			ne->object_type = (inst->group_tag == 'bipd') ? 0 :
				(inst->group_tag == 'vehi' ? 1 :
				(inst->group_tag == 'weap' ? 2 :
				(inst->group_tag == 'eqip' ? 3 :
				(inst->group_tag == 'mach' ? 7 :
				(inst->group_tag == 'ctrl' ? 8 :
				(inst->group_tag == 'lifi' ? 9 : 6))))));
			ne->match_pos[0] = inst->x; ne->match_pos[1] = inst->y; ne->match_pos[2] = inst->z;
			snprintf(out_name, out_sz, "%s", ne->name);
			return i;
		}
	}
	return -1;
}

int openforge_mission_wire_switch_to_door(int32_t switch_live_idx, int32_t door_live_idx)
{
	char sw_name[32], dr_name[32];
	int i, ti = -1;
	ensure_mission_init();
	if (of_mission_register_named_live_obj(switch_live_idx, "of_sw", sw_name, sizeof(sw_name)) < 0)
		return 0;
	if (of_mission_register_named_live_obj(door_live_idx, "of_dr", dr_name, sizeof(dr_name)) < 0)
		return 0;
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		if (!s_mission.triggers[i].active) { ti = i; break; }
	if (ti < 0)
		return 0;
	{
		struct openforge_trigger_entry *tr = &s_mission.triggers[ti];
		memset(tr, 0, sizeof(*tr));
		tr->active = 1;
		tr->channel_id = ti;
		tr->one_shot = 1;
		tr->enabled = 1;
		tr->cond_type = OF_COND_DEVICE_POS_GE;
		snprintf(tr->name, sizeof(tr->name), "wire_sd_%02d", ti);
		snprintf(tr->target_name, sizeof(tr->target_name), "%s", sw_name);
		tr->param_float = 0.5f;
		tr->actions[0].active = 1;
		tr->actions[0].action_type = OF_ACT_DEVICE_SET_POS;
		snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", dr_name);
		tr->actions[0].arg_float = 1.0f;
	}
	forge_set_status("Wired Switch '%s' -> Door '%s'", sw_name, dr_name);
	return 1;
}

int openforge_mission_wire_trigger_to_squad(int trig_vol_idx, int enc_idx, int squad_idx)
{
	int i, ti = -1;
	(void)squad_idx;
	ensure_mission_init();
	if (trig_vol_idx < 0 || trig_vol_idx >= OPENFORGE_MAX_TRIG_VOLUMES || !s_mission.volumes[trig_vol_idx].active)
		return 0;
	if (enc_idx < 0 || enc_idx >= OPENFORGE_MAX_ENCOUNTERS || !s_mission.encounters[enc_idx].active)
		return 0;
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		if (!s_mission.triggers[i].active) { ti = i; break; }
	if (ti < 0)
		return 0;
	{
		struct openforge_trigger_entry *tr = &s_mission.triggers[ti];
		memset(tr, 0, sizeof(*tr));
		tr->active = 1;
		tr->channel_id = ti;
		tr->one_shot = 1;
		tr->enabled = 1;
		tr->cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(tr->name, sizeof(tr->name), "wire_ts_%02d", ti);
		snprintf(tr->target_name, sizeof(tr->target_name), "%s", s_mission.volumes[trig_vol_idx].name);
		tr->actions[0].active = 1;
		tr->actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", s_mission.encounters[enc_idx].name);
	}
	forge_set_status("Wired Volume '%s' -> Encounter '%s'",
		s_mission.volumes[trig_vol_idx].name, s_mission.encounters[enc_idx].name);
	return 1;
}

/* ---------- Native Vanilla CE v609 Scenario & HaloScript Baker */

int openforge_mission_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path,
	char *err_buf,
	size_t err_sz)
{
	uint32_t tag_data_offset;
	uint32_t scnr_foff;
	int i, j, k;
	int has_any_mission = 0;
	int32_t base_cmd_cnt = 0;
	int16_t cmd_remap[OPENFORGE_MAX_CMD_LISTS];
	int32_t emitted_cmd_cnt = 0;
	struct openforge_mission_state *saved_mission = NULL;
	char *events_extra_hsc = NULL;

	(void)base_map_path;
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!out || !out->data || !io_tag_data_offset)
		return 0;
	ensure_mission_init();
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	/* 1. Bake imported WAV/OGG & stock 'snd!'/'lsnd' tags first */
	if (!openforge_audio_bake_into_ce(out, io_tag_data_offset, scnr_off, err_buf, err_sz))
		return 0;
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	/* 1b. Apply non-destructive in-place edits to stock volumes, AI squads/spawns, cameras & dropship paths */
	if (!openforge_stock_mission_bake_into_ce(out, io_tag_data_offset, scnr_off, err_buf, err_sz))
		return 0;
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	if (s_mission.scenario_type_override >= 0 && s_mission.scenario_type_override <= 2)
	{
		m_w16(out->data + 0x60u, (uint16_t)s_mission.scenario_type_override);
		m_w16(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, type), (uint16_t)s_mission.scenario_type_override);
	}

	if (openforge_events_count() > 0)
	{
		uint16_t hdr_type = (out->size >= 0x62u) ? m_r16(out->data + 0x60u) : 1u;
		int ctx = (s_mission.map_mode == OF_MODE_FIREFIGHT) ? OF_EV_CTX_FF
			: (hdr_type == 1u ? OF_EV_CTX_MP : OF_EV_CTX_SP);
		saved_mission = (struct openforge_mission_state *)calloc(1, sizeof(*saved_mission));
		events_extra_hsc = (char *)calloc(1, 32768u);
		if (!saved_mission || !events_extra_hsc)
		{
			free(saved_mission);
			free(events_extra_hsc);
			return 0;
		}
		*saved_mission = s_mission;
		openforge_events_register_engine_resolver();
		if (!openforge_events_compile_all(&s_mission, events_extra_hsc, 32768u, ctx, err_buf, err_sz))
		{
			s_mission = *saved_mission;
			free(saved_mission);
			free(events_extra_hsc);
			return 0;
		}
		has_any_mission = 1;
	}

	/* 2. Bake named objects referenced by triggers/dropships and wire matching placements */
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		struct openforge_named_object_entry const *no = &s_mission.named_objects[i];
		uint32_t eo, ex_on_cnt, ex_on_va, ex_on_fo;
		int16_t found_type = -1, found_idx = -1;
		int32_t nidx, dup_name = 0;
		uint32_t best_pe = 0u;
		if (!no->active || !no->name[0]) continue;
		has_any_mission = 1;
		ex_on_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x00u);
		ex_on_va  = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
		ex_on_fo  = (ex_on_cnt > 0 && ex_on_va >= OF_CE_TAG_BASE) ? (tag_data_offset + (ex_on_va - OF_CE_TAG_BASE)) : 0u;
		for (j = 0; j < (int)ex_on_cnt && ex_on_fo; j++)
		{
			uint32_t chk_o = ex_on_fo + (uint32_t)j * 0x24u;
			if (chk_o + 0x24u <= out->size && _stricmp((char const *)(out->data + chk_o), no->name) == 0)
			{
				dup_name = 1;
				break;
			}
		}
		if (dup_name) continue;
		nidx = (int32_t)ex_on_cnt;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, object_names), 0x24u);
		if (eo)
		{
			static struct { uint32_t blk_off; uint32_t elem_sz; int16_t obj_type; } const s_pblks[8] = {
				{ (uint32_t)offsetof(struct scenario, scenery),        72u,  6 },
				{ (uint32_t)offsetof(struct scenario, bipeds),         120u, 0 },
				{ (uint32_t)offsetof(struct scenario, vehicles),       120u, 1 },
				{ (uint32_t)offsetof(struct scenario, weapons),        92u,  2 },
				{ (uint32_t)offsetof(struct scenario, equipment),      40u,  3 },
				{ (uint32_t)offsetof(struct scenario, machines),       64u,  7 },
				{ (uint32_t)offsetof(struct scenario, controls),       64u,  8 },
				{ (uint32_t)offsetof(struct scenario, light_fixtures), 88u,  9 }
			};
			float best_d2 = 0.25f * 0.25f;
			int bi;
			for (bi = 0; bi < 8; bi++)
			{
				int32_t bcnt = (int32_t)m_r32(out->data + scnr_foff + s_pblks[bi].blk_off + 0u);
				uint32_t bva = m_r32(out->data + scnr_foff + s_pblks[bi].blk_off + 4u);
				uint32_t bfo = (bcnt > 0 && bva >= OF_CE_TAG_BASE) ? (tag_data_offset + (bva - OF_CE_TAG_BASE)) : 0u;
				int32_t pi;
				if (!bfo || bfo + (uint32_t)bcnt * s_pblks[bi].elem_sz > out->size) continue;
				for (pi = 0; pi < bcnt; pi++)
				{
					uint32_t pe = bfo + (uint32_t)pi * s_pblks[bi].elem_sz;
					float dx = m_rf32(out->data + pe + 0x08u) - no->match_pos[0];
					float dy = m_rf32(out->data + pe + 0x0Cu) - no->match_pos[1];
					float dz = m_rf32(out->data + pe + 0x10u) - no->match_pos[2];
					float d2 = dx * dx + dy * dy + dz * dz;
					if (d2 <= best_d2)
					{
						best_d2 = d2;
						found_type = s_pblks[bi].obj_type;
						found_idx = (int16_t)pi;
						best_pe = pe;
					}
				}
			}
			if (best_pe == 0 && no->spawn_tag_path[0] && no->spawn_group_tag != 0)
			{
				int32_t imp_idx = openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off,
					no->spawn_group_tag, no->spawn_tag_path,
					no->spawn_source_map[0] ? no->spawn_source_map : NULL, 0u);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
				if (imp_idx < 0 && (no->spawn_group_tag == 'ctrl' || no->spawn_group_tag == 'mach'))
				{
					imp_idx = of_bake_find_or_import_tag(out, io_tag_data_offset, scnr_off, no->spawn_group_tag, no->spawn_tag_path, NULL);
					tag_data_offset = *io_tag_data_offset;
					scnr_foff = tag_data_offset + scnr_off;
				}
				if (imp_idx >= 0)
				{
					uint32_t pal_off = 0u, blk_off = 0u, elem_sz = 0u;
					int16_t tgt_type = -1;
					uint16_t pflags = 0x0001u;
					int16_t dg_idx = -1;
					if (no->spawn_group_tag == 'ctrl' && no->device_group_name[0])
						dg_idx = of_bake_add_device_group(out, tag_data_offset, scnr_foff, no->device_group_name, 0.0f);
					if (no->spawn_group_tag == 'vehi')
					{
						pal_off = (uint32_t)offsetof(struct scenario, vehicle_palette);
						blk_off = (uint32_t)offsetof(struct scenario, vehicles);
						elem_sz = 120u;
						tgt_type = 1;
					}
					else if (no->spawn_group_tag == 'weap')
					{
						pal_off = (uint32_t)offsetof(struct scenario, weapon_palette);
						blk_off = (uint32_t)offsetof(struct scenario, weapons);
						elem_sz = 92u;
						tgt_type = 2;
					}
					else if (no->spawn_group_tag == 'eqip')
					{
						pal_off = (uint32_t)offsetof(struct scenario, equipment_palette);
						blk_off = (uint32_t)offsetof(struct scenario, equipment);
						elem_sz = 40u;
						tgt_type = 3;
					}
					else if (no->spawn_group_tag == 'scen')
					{
						pal_off = (uint32_t)offsetof(struct scenario, scenery_palette);
						blk_off = (uint32_t)offsetof(struct scenario, scenery);
						elem_sz = 72u;
						tgt_type = 6;
					}
					else if (no->spawn_group_tag == 'mach')
					{
						pal_off = (uint32_t)offsetof(struct scenario, machine_palette);
						blk_off = (uint32_t)offsetof(struct scenario, machines);
						elem_sz = 64u;
						tgt_type = 7;
						pflags = 0u;
					}
					else if (no->spawn_group_tag == 'ctrl')
					{
						pal_off = (uint32_t)offsetof(struct scenario, control_palette);
						blk_off = (uint32_t)offsetof(struct scenario, controls);
						elem_sz = 64u;
						tgt_type = 8;
						pflags = 0u;
					}
					if (pal_off && elem_sz)
					{
						int16_t pal_i = openforge_cb_ensure_palette(out, tag_data_offset, scnr_foff, pal_off, imp_idx);
						if (pal_i >= 0)
						{
							int32_t new_pi = (int32_t)m_r32(out->data + scnr_foff + blk_off + 0x00u);
							uint32_t pe_new = openforge_cb_append_element(out, tag_data_offset, scnr_foff, blk_off, elem_sz);
							if (pe_new && out->data)
							{
								memset(out->data + pe_new, 0, elem_sz);
								m_w16(out->data + pe_new + 0x00u, (uint16_t)pal_i);
								m_w16(out->data + pe_new + 0x02u, (uint16_t)nidx);
								m_w16(out->data + pe_new + 0x04u, pflags);
								m_wf32(out->data + pe_new + 0x08u, no->match_pos[0]);
								m_wf32(out->data + pe_new + 0x0Cu, no->match_pos[1]);
								m_wf32(out->data + pe_new + 0x10u, no->match_pos[2]);
								m_wf32(out->data + pe_new + 0x14u, no->match_yaw);
								if (no->spawn_group_tag == 'vehi')
									m_w16(out->data + pe_new + 0x5Au, 0x3F3Fu);
								else if ((no->spawn_group_tag == 'ctrl' || no->spawn_group_tag == 'mach') && dg_idx >= 0)
								{
									m_w16(out->data + pe_new + 0x28u, 0xFFFFu);
									m_w16(out->data + pe_new + 0x2Au, (uint16_t)dg_idx);
								}
								found_type = tgt_type;
								found_idx = (int16_t)new_pi;
								best_pe = pe_new;
							}
						}
					}
				}
				/* Re-resolve eo because openforge_cb_import_donor_tag_ex / append_element may realloc out->data or shift tag_data_offset */
				ex_on_va = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
				eo = (ex_on_va >= OF_CE_TAG_BASE)
					? (tag_data_offset + (ex_on_va - OF_CE_TAG_BASE) + (uint32_t)nidx * 0x24u)
					: 0u;
			}
			else if (best_pe && (int16_t)nidx >= 0)
			{
				m_w16(out->data + best_pe + 0x02u, (uint16_t)nidx);
			}
			if (eo && eo + 0x24u <= out->size)
			{
				snprintf((char *)(out->data + eo), 32, "%s", no->name);
				m_w16(out->data + eo + 0x20u, (uint16_t)found_type);
				m_w16(out->data + eo + 0x22u, (uint16_t)found_idx);
			}
		}
	}

	/* 3. Bake Trigger Volumes (+0x60B struct scenario_trigger_volume) */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		uint32_t eo;
		if (!v->active) continue;
		has_any_mission = 1;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, trigger_volumes), 0x60u);
		if (eo)
		{
			float fx = cosf(v->yaw), fy = sinf(v->yaw);
			float lx = -fy, ly = fx;
			float hx = v->extents[0] * 0.5f, hy = v->extents[1] * 0.5f, hz = v->extents[2] * 0.5f;
			m_w16(out->data + eo + 0x00u, 1); /* oriented trigger volume */
			snprintf((char *)(out->data + eo + 0x04u), 32, "%s", v->name);
			m_wf32(out->data + eo + 0x30u, fx);
			m_wf32(out->data + eo + 0x34u, fy);
			m_wf32(out->data + eo + 0x38u, 0.0f);
			m_wf32(out->data + eo + 0x3Cu, 0.0f);
			m_wf32(out->data + eo + 0x40u, 0.0f);
			m_wf32(out->data + eo + 0x44u, 1.0f);
			m_wf32(out->data + eo + 0x48u, v->pos[0] - hx * fx - hy * lx);
			m_wf32(out->data + eo + 0x4Cu, v->pos[1] - hx * fy - hy * ly);
			m_wf32(out->data + eo + 0x50u, v->pos[2] - hz);
			m_wf32(out->data + eo + 0x54u, v->extents[0]);
			m_wf32(out->data + eo + 0x58u, v->extents[1]);
			m_wf32(out->data + eo + 0x5Cu, v->extents[2]);
		}
	}

	/* 4. Bake Cutscene Camera Points, Flags & Titles */
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
		uint32_t eo;
		if (!cp->active) continue;
		has_any_mission = 1;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, cutscene_camera_points), 0x68u);
		if (eo)
		{
			snprintf((char *)(out->data + eo + 0x04u), 32, "%s", cp->name);
			m_wf32(out->data + eo + 0x28u, cp->pos[0]);
			m_wf32(out->data + eo + 0x2Cu, cp->pos[1]);
			m_wf32(out->data + eo + 0x30u, cp->pos[2]);
			m_wf32(out->data + eo + 0x34u, cp->yaw);
			m_wf32(out->data + eo + 0x38u, cp->pitch);
			m_wf32(out->data + eo + 0x3Cu, cp->roll);
			m_wf32(out->data + eo + 0x40u, cp->fov * (3.14159265f / 180.0f));
		}
	}

	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
	{
		struct openforge_cutscene_flag_entry const *fl = &s_mission.flags[i];
		uint32_t eo;
		if (!fl->active) continue;
		has_any_mission = 1;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, cutscene_flags), 0x5Cu);
		if (eo)
		{
			snprintf((char *)(out->data + eo + 0x04u), 32, "%s", fl->name);
			m_wf32(out->data + eo + 0x24u, fl->pos[0]);
			m_wf32(out->data + eo + 0x28u, fl->pos[1]);
			m_wf32(out->data + eo + 0x2Cu, fl->pos[2]);
			m_wf32(out->data + eo + 0x30u, fl->yaw);
			m_wf32(out->data + eo + 0x34u, fl->pitch);
		}
	}

	of_bake_cutscene_titles(out, io_tag_data_offset, scnr_off);
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	/* 5. Bake Dropship / Vehicle v4 recorded_animations */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		uint8_t *stream = NULL;
		uint32_t s_sz = 0, st_foff, eo;
		int16_t ticks;
		if (!r->active || r->waypoint_count < 2) continue;
		if (openforge_stock_mission_route_bound_to_stock(i))
		{
			if (r->vehicle_object_name[0])
				of_mission_ensure_named_vehicle(out, &tag_data_offset, &scnr_foff, r->vehicle_object_name, r->waypoints[0].pos,
					r->is_flying ? NULL : "warthog");
			continue;
		}
		ticks = openforge_rec_anim_compile(r, &stream, &s_sz);
		if (ticks <= 0 || !stream || s_sz == 0)
		{
			free(stream);
			continue;
		}
		has_any_mission = 1;
		st_foff = openforge_cb_buf_alloc(out, s_sz, 4u);
		if (st_foff && out->data)
		{
			memcpy(out->data + st_foff, stream, s_sz);
			eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
				(uint32_t)offsetof(struct scenario, recorded_animations), 0x40u);
			if (eo)
			{
				snprintf((char *)out->data + eo, 32, "%s", r->name);
				out->data[eo + 0x20u] = 4; /* version 4 */
				out->data[eo + 0x21u] = 0;
				out->data[eo + 0x22u] = 4; /* unit_control_data_version 4 */
				m_w16(out->data + eo + 0x24u, (uint16_t)ticks);
				m_w32(out->data + eo + 0x2Cu + 0x00u, s_sz);
				m_w32(out->data + eo + 0x2Cu + 0x0Cu, OF_CE_TAG_BASE + (st_foff - tag_data_offset));
			}
		}
		free(stream);
		if (r->vehicle_tag_path[0])
		{
			int32_t ship_idx = openforge_cb_import_donor_tag_ex(
				out, io_tag_data_offset, scnr_off,
				'vehi', r->vehicle_tag_path,
				r->vehicle_source_map[0] ? r->vehicle_source_map : NULL, 0u);
			tag_data_offset = *io_tag_data_offset;
			scnr_foff = tag_data_offset + scnr_off;
			if (ship_idx >= 0)
			{
				openforge_cb_ensure_palette(
					out, tag_data_offset, scnr_foff,
					(uint32_t)offsetof(struct scenario, vehicle_palette),
					ship_idx);
			}
		}
		if (r->vehicle_object_name[0])
		{
			of_mission_ensure_named_vehicle(
				out, &tag_data_offset, &scnr_foff,
				r->vehicle_object_name, r->waypoints[0].pos,
				r->vehicle_tag_path[0] ? r->vehicle_tag_path : (r->is_flying ? NULL : "warthog"));
			*io_tag_data_offset = tag_data_offset;
		}
	}

	/* 6. Bake AI Command Lists (nested commands + points) */
	base_cmd_cnt = (int32_t)m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_command_lists) + 0x00u);
	if (base_cmd_cnt < 0) base_cmd_cnt = 0;
	for (i = 0; i < OPENFORGE_MAX_CMD_LISTS; i++) cmd_remap[i] = -1;
	for (i = 0; i < OPENFORGE_MAX_CMD_LISTS; i++)
	{
		struct openforge_ai_cmd_list_entry const *cl = &s_mission.cmd_lists[i];
		uint32_t eo, cmd_foff, pt_foff;
		int acnt = 0;
		if (!cl->active) continue;
		has_any_mission = 1;
		for (j = 0; j < OPENFORGE_MAX_CMD_ATOMS; j++)
			if (cl->atoms[j].active) acnt++;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_command_lists), 0x60u);
		if (eo)
		{
			cmd_remap[i] = (int16_t)(base_cmd_cnt + emitted_cmd_cnt);
			emitted_cmd_cnt++;
			snprintf((char *)(out->data + eo), 32, "%s", cl->name);
			if (acnt > 0)
			{
				cmd_foff = openforge_cb_buf_alloc(out, (uint32_t)acnt * 0x20u, 4u);
				pt_foff = openforge_cb_buf_alloc(out, (uint32_t)acnt * 0x14u, 4u);
				if (cmd_foff && pt_foff)
				{
					int wi = 0;
					m_w32(out->data + eo + 0x30u + 0u, (uint32_t)acnt);
					m_w32(out->data + eo + 0x30u + 4u, OF_CE_TAG_BASE + (cmd_foff - tag_data_offset));
					m_w32(out->data + eo + 0x3Cu + 0u, (uint32_t)acnt);
					m_w32(out->data + eo + 0x3Cu + 4u, OF_CE_TAG_BASE + (pt_foff - tag_data_offset));
					for (j = 0; j < OPENFORGE_MAX_CMD_ATOMS && wi < acnt; j++)
					{
						struct openforge_ai_cmd_atom const *at = &cl->atoms[j];
						uint32_t co = cmd_foff + (uint32_t)wi * 0x20u;
						uint32_t po = pt_foff + (uint32_t)wi * 0x14u;
						int16_t atom_id = _ai_atom_go_to;
						if (!at->active) continue;
						if (at->atom_type == 1) atom_id = _ai_atom_pause;
						else if (at->atom_type == 2) atom_id = _ai_atom_crouch;
						else if (at->atom_type == 3) atom_id = _ai_atom_shoot;
						else if (at->atom_type == 4) atom_id = _ai_atom_loop;
						m_w16(out->data + co + 0x00u, (uint16_t)atom_id);
						m_wf32(out->data + co + 0x04u, at->param1);
						m_w16(out->data + co + 0x0Cu, (uint16_t)wi);
						m_w16(out->data + co + 0x0Eu, 0xFFFFu);
						m_w16(out->data + co + 0x10u, 0xFFFFu);
						m_w16(out->data + co + 0x12u, 0xFFFFu);
						m_w16(out->data + co + 0x14u, 0xFFFFu);
						m_w16(out->data + co + 0x16u, (uint16_t)(atom_id == _ai_atom_loop ? 0 : -1));
						m_w16(out->data + co + 0x18u, 0xFFFFu);
						m_wf32(out->data + po + 0x00u, at->pos[0]);
						m_wf32(out->data + po + 0x04u, at->pos[1]);
						m_wf32(out->data + po + 0x08u, at->pos[2]);
						m_w32(out->data + po + 0x0Cu, 0xFFFFFFFFu);
						wi++;
					}
				}
			}
		}
	}

	/* 7. Bake AI Encounters + Squads (+ Per-Difficulty Variants & Crewed Vehicles) + Starting Locations + Firing Positions */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		uint32_t enc_foff, sq_arr = 0, fp_arr = 0;
		int sq_cnt = 0, fp_cnt = 0, d;
		int32_t pal_indices[OPENFORGE_MAX_SQUADS_PER_ENC];
		int32_t diff_pal[OPENFORGE_MAX_SQUADS_PER_ENC][OF_DIFF_COUNT];
		if (!e->active) continue;
		has_any_mission = 1;

		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[j];
			pal_indices[j] = -1;
			for (d = 0; d < OF_DIFF_COUNT; d++) diff_pal[j][d] = -1;
			if (!sq->active) continue;
			sq_cnt++;
			if (sq->actor_tag_path[0])
			{
				int32_t actv_idx = openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off,
					'actv', sq->actor_tag_path,
					sq->actor_source_map[0] ? sq->actor_source_map : NULL, 0u);
				if (actv_idx < 0)
					actv_idx = of_bake_find_or_import_tag(
						out, io_tag_data_offset, scnr_off, 'actv', sq->actor_tag_path, NULL);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
				if (actv_idx >= 0)
				{
					pal_indices[j] = openforge_cb_ensure_palette_ex(
						out, tag_data_offset, scnr_foff,
						(uint32_t)offsetof(struct scenario, ai_actor_palette),
						16u,
						actv_idx);
				}
			}
			for (d = 0; d < OF_DIFF_COUNT; d++)
			{
				if (sq->diff[d].vehicle_tag_path[0])
				{
					int32_t d_vehi = openforge_cb_import_donor_tag_ex(
						out, io_tag_data_offset, scnr_off,
						'vehi', sq->diff[d].vehicle_tag_path,
						sq->crew_vehicle_source_map[0] ? sq->crew_vehicle_source_map : NULL, 0u);
					tag_data_offset = *io_tag_data_offset;
					scnr_foff = tag_data_offset + scnr_off;
					if (d_vehi >= 0)
					{
						openforge_cb_ensure_palette(
							out, tag_data_offset, scnr_foff,
							(uint32_t)offsetof(struct scenario, vehicle_palette),
							d_vehi);
					}
				}
				if (!sq->diff[d].enabled) continue;
				if (sq->diff[d].count > 0) sq_cnt++;
				diff_pal[j][d] = pal_indices[j];
				if (sq->diff[d].actor_tag_path[0])
				{
					int32_t d_actv = openforge_cb_import_donor_tag_ex(
						out, io_tag_data_offset, scnr_off,
						'actv', sq->diff[d].actor_tag_path,
						sq->diff[d].actor_source_map[0] ? sq->diff[d].actor_source_map : NULL, 0u);
					if (d_actv < 0)
						d_actv = of_bake_find_or_import_tag(
							out, io_tag_data_offset, scnr_off, 'actv', sq->diff[d].actor_tag_path, NULL);
					tag_data_offset = *io_tag_data_offset;
					scnr_foff = tag_data_offset + scnr_off;
					if (d_actv >= 0)
					{
						diff_pal[j][d] = openforge_cb_ensure_palette_ex(
							out, tag_data_offset, scnr_foff,
							(uint32_t)offsetof(struct scenario, ai_actor_palette),
							16u,
							d_actv);
					}
				}
			}
			if (sq->vehicle_crewed && sq->crew_vehicle_name[0])
			{
				char const *pref = NULL;
				for (d = 0; d < OF_DIFF_COUNT && !pref; d++)
					if (sq->diff[d].vehicle_tag_path[0])
						pref = sq->diff[d].vehicle_tag_path;
				of_mission_ensure_named_vehicle(
					out, &tag_data_offset, &scnr_foff, sq->crew_vehicle_name,
					sq->starts[0].active ? sq->starts[0].pos : e->fire_pos[0].pos,
					pref ? pref : "warthog");
				*io_tag_data_offset = tag_data_offset;
			}
		}
		for (j = 0; j < OPENFORGE_MAX_FIRE_POS; j++)
			if (e->fire_pos[j].active) fp_cnt++;

		enc_foff = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_encounters), 0xB0u);
		if (!enc_foff) continue;
		snprintf((char *)(out->data + enc_foff), 32, "%s", e->name);
		{
			int defer_spawn = 0;
			int ti, ai;
			if (s_mission.map_mode == OF_MODE_ZOMBIES || s_mission.map_mode == OF_MODE_FIREFIGHT)
				defer_spawn = 1;
			if (!defer_spawn && openforge_events_encounter_is_deferred(e->name))
				defer_spawn = 1;
			for (ti = 0; ti < OPENFORGE_MAX_TRIGGERS && !defer_spawn; ti++)
			{
				struct openforge_trigger_entry const *tr = &s_mission.triggers[ti];
				if (!tr->active) continue;
				for (ai = 0; ai < OPENFORGE_MAX_TRIG_ACTIONS; ai++)
				{
					if (tr->actions[ai].active &&
						tr->actions[ai].action_type == OF_ACT_AI_PLACE &&
						_stricmp(tr->actions[ai].arg1, e->name) == 0)
					{
						defer_spawn = 1;
						break;
					}
				}
			}
			if (defer_spawn)
				m_w32(out->data + enc_foff + 0x20u, 1u); /* _encounter_not_initially_created_bit */
		}
		m_w16(out->data + enc_foff + 0x24u, (uint16_t)e->team_index);
		m_w16(out->data + enc_foff + 0x2Au, (uint16_t)e->bsp_index);
		m_w16(out->data + enc_foff + 0x7Eu, (uint16_t)e->bsp_index);

		if (sq_cnt > 0)
		{
			sq_arr = openforge_cb_buf_alloc(out, (uint32_t)sq_cnt * 0xE8u, 4u);
			if (sq_arr && out->data)
			{
				int sw = 0;
				m_w32(out->data + enc_foff + 0x80u + 0u, (uint32_t)sq_cnt);
				m_w32(out->data + enc_foff + 0x80u + 4u, OF_CE_TAG_BASE + (sq_arr - tag_data_offset));
				for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC && sw < sq_cnt; j++)
				{
					struct openforge_ai_squad_entry const *sq = &e->squads[j];
					int emit_idx;
					if (!sq->active) continue;
					for (emit_idx = -1; emit_idx < OF_DIFF_COUNT && sw < sq_cnt; emit_idx++)
					{
						uint32_t so;
						int st_cnt = 0;
						char sq_nm[36];
						int16_t use_pal;
						int use_min, use_max;
						if (emit_idx >= 0 && (!sq->diff[emit_idx].enabled || sq->diff[emit_idx].count <= 0))
							continue;
						so = sq_arr + (uint32_t)sw * 0xE8u;
						if (emit_idx < 0)
						{
							snprintf(sq_nm, sizeof(sq_nm), "%s", sq->name);
							use_pal = (int16_t)pal_indices[j];
							use_min = sq->min_count > 0 ? sq->min_count : 1;
							use_max = sq->max_count > 0 ? sq->max_count : 1;
						}
						else
						{
							of_mission_diff_sq_name(sq->name, emit_idx, sq_nm, sizeof(sq_nm));
							use_pal = (int16_t)diff_pal[j][emit_idx];
							use_min = sq->diff[emit_idx].count;
							use_max = sq->diff[emit_idx].count;
						}
						snprintf((char *)(out->data + so), 32, "%s", sq_nm);
						m_w16(out->data + so + 0x20u, (uint16_t)use_pal);
						m_w16(out->data + so + 0x22u, 0xFFFFu);
						m_w16(out->data + so + 0x24u, (uint16_t)sq->initial_state);
						m_w16(out->data + so + 0x26u, (uint16_t)sq->default_state);
						m_w16(out->data + so + 0x4Eu, 0xFFFFu);
						m_w16(out->data + so + 0x7Cu, (uint16_t)use_min);
						m_w16(out->data + so + 0x7Eu, (uint16_t)use_max);
						for (k = 0; k < OPENFORGE_MAX_START_LOCS; k++)
							if (sq->starts[k].active) st_cnt++;
						if (st_cnt > 0)
						{
							uint32_t stl_arr = openforge_cb_buf_alloc(out, (uint32_t)st_cnt * 0x1Cu, 4u);
							if (stl_arr && out->data)
							{
								int slw = 0;
								m_w32(out->data + so + 0xD0u + 0u, (uint32_t)st_cnt);
								m_w32(out->data + so + 0xD0u + 4u, OF_CE_TAG_BASE + (stl_arr - tag_data_offset));
								for (k = 0; k < OPENFORGE_MAX_START_LOCS && slw < st_cnt; k++)
								{
									struct openforge_ai_start_loc const *sl = &sq->starts[k];
									uint32_t lo = stl_arr + (uint32_t)slw * 0x1Cu;
									if (!sl->active) continue;
									m_wf32(out->data + lo + 0x00u, sl->pos[0]);
									m_wf32(out->data + lo + 0x04u, sl->pos[1]);
									m_wf32(out->data + lo + 0x08u, sl->pos[2]);
									m_wf32(out->data + lo + 0x0Cu, sl->facing);
									m_w16(out->data + lo + 0x10u, 0);
									out->data[lo + 0x12u] = 0xFFu;
									m_w16(out->data + lo + 0x14u, (uint16_t)sq->default_state);
									m_w16(out->data + lo + 0x16u, (uint16_t)sq->initial_state);
									m_w16(out->data + lo + 0x18u, (uint16_t)use_pal);
									{
										int16_t mapped_cmd = (sl->command_list_idx >= 0 && sl->command_list_idx < OPENFORGE_MAX_CMD_LISTS)
											? cmd_remap[sl->command_list_idx] : -1;
										m_w16(out->data + lo + 0x1Au, (mapped_cmd >= 0) ? (uint16_t)mapped_cmd : 0xFFFFu);
									}
									slw++;
								}
							}
						}
						sw++;
					}
				}
			}
		}

		if (fp_cnt > 0)
		{
			fp_arr = openforge_cb_buf_alloc(out, (uint32_t)fp_cnt * 0x18u, 4u);
			if (fp_arr && out->data)
			{
				int fw = 0;
				m_w32(out->data + enc_foff + 0x98u + 0u, (uint32_t)fp_cnt);
				m_w32(out->data + enc_foff + 0x98u + 4u, OF_CE_TAG_BASE + (fp_arr - tag_data_offset));
				for (j = 0; j < OPENFORGE_MAX_FIRE_POS && fw < fp_cnt; j++)
				{
					struct openforge_ai_fire_pos const *fp = &e->fire_pos[j];
					uint32_t fo = fp_arr + (uint32_t)fw * 0x18u;
					if (!fp->active) continue;
					m_wf32(out->data + fo + 0x00u, fp->pos[0]);
					m_wf32(out->data + fo + 0x04u, fp->pos[1]);
					m_wf32(out->data + fo + 0x08u, fp->pos[2]);
					m_w16(out->data + fo + 0x0Cu, (uint16_t)(fp->group_letter % 26));
					m_w32(out->data + fo + 0x14u, 0xFFFFFFFFu);
					fw++;
				}
			}
		}
	}

	/* 8. Bake AI Conversations (nested participants + dialogue lines) */
	for (i = 0; i < OPENFORGE_MAX_CONVERSATIONS; i++)
	{
		struct openforge_ai_conv_entry const *cv = &s_mission.conversations[i];
		uint32_t cv_foff, pa_arr = 0, ln_arr = 0;
		int pa_cnt = 0, ln_cnt = 0;
		int16_t part_remap[OPENFORGE_MAX_CONV_PARTS];
		if (!cv->active) continue;
		has_any_mission = 1;
		for (j = 0; j < OPENFORGE_MAX_CONV_PARTS; j++)
		{
			part_remap[j] = -1;
			if (cv->participants[j].active) pa_cnt++;
		}
		for (j = 0; j < OPENFORGE_MAX_CONV_LINES; j++)
		{
			if (!cv->lines[j].active) continue;
			ln_cnt++;
			if (cv->lines[j].audio_clip_idx < 0 && cv->lines[j].sound_tag_path[0])
			{
				openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off,
					'snd!', cv->lines[j].sound_tag_path,
					cv->lines[j].sound_source_map[0] ? cv->lines[j].sound_source_map : NULL, 0u);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
		}
		cv_foff = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_conversations), 0x74u);
		if (!cv_foff) continue;
		snprintf((char *)(out->data + cv_foff), 32, "%s", cv->name);
		m_wf32(out->data + cv_foff + 0x24u, cv->trigger_dist > 0.5f ? cv->trigger_dist : 10.0f);
		if (pa_cnt > 0)
		{
			pa_arr = openforge_cb_buf_alloc(out, (uint32_t)pa_cnt * 0x54u, 4u);
			if (pa_arr && out->data)
			{
				int pw = 0;
				m_w32(out->data + cv_foff + 0x50u + 0u, (uint32_t)pa_cnt);
				m_w32(out->data + cv_foff + 0x50u + 4u, OF_CE_TAG_BASE + (pa_arr - tag_data_offset));
				for (j = 0; j < OPENFORGE_MAX_CONV_PARTS && pw < pa_cnt; j++)
				{
					uint32_t po = pa_arr + (uint32_t)pw * 0x54u;
					if (!cv->participants[j].active) continue;
					part_remap[j] = (int16_t)pw;
					m_w16(out->data + po + 0x04u, 0); /* selection_type */
					m_w16(out->data + po + 0x06u, (uint16_t)cv->participants[j].actor_type);
					m_w16(out->data + po + 0x08u, 0xFFFFu);
					m_w16(out->data + po + 0x0Au, 0xFFFFu);
					snprintf((char *)(out->data + po + 0x24u), 32, "%s", cv->participants[j].ai_name);
					m_w32(out->data + po + 0x44u, 0xFFFFFFFFu);
					pw++;
				}
			}
		}
		if (ln_cnt > 0)
		{
			ln_arr = openforge_cb_buf_alloc(out, (uint32_t)ln_cnt * 0x7Cu, 4u);
			if (ln_arr && out->data)
			{
				int lw = 0;
				m_w32(out->data + cv_foff + 0x5Cu + 0u, (uint32_t)ln_cnt);
				m_w32(out->data + cv_foff + 0x5Cu + 4u, OF_CE_TAG_BASE + (ln_arr - tag_data_offset));
				for (j = 0; j < OPENFORGE_MAX_CONV_LINES && lw < ln_cnt; j++)
				{
					struct openforge_conv_line_entry const *ln = &cv->lines[j];
					uint32_t lo = ln_arr + (uint32_t)lw * 0x7Cu;
					struct openforge_audio_clip const *ac = openforge_audio_get(ln->audio_clip_idx);
					int32_t snd_idx;
					int d;
					int16_t mapped_part;
					if (!ln->active) continue;
					for (d = 0; d < 6; d++)
					{
						uint32_t dr = lo + 0x1Cu + (uint32_t)d * 16u;
						m_w32(out->data + dr + 0x00u, 'snd!');
						m_w32(out->data + dr + 0x04u, 0u);
						m_w32(out->data + dr + 0x08u, 0u);
						m_w32(out->data + dr + 0x0Cu, 0xFFFFFFFFu);
					}
					mapped_part = (ln->participant_idx >= 0 && ln->participant_idx < OPENFORGE_MAX_CONV_PARTS)
						? part_remap[ln->participant_idx] : -1;
					m_w16(out->data + lo + 0x02u, (mapped_part >= 0) ? (uint16_t)mapped_part : 0xFFFFu);
					m_w16(out->data + lo + 0x04u, 0);
					m_w16(out->data + lo + 0x06u, 0xFFFFu);
					m_wf32(out->data + lo + 0x0Cu, ln->delay_sec);
					if (ac)
					{
						snd_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'snd!', ac->tag_path);
						if (snd_idx >= 0)
						{
							uint32_t inst_off = tag_data_offset + 0x28u + (uint32_t)snd_idx * 32u;
							m_w32(out->data + lo + 0x1Cu + 0x00u, 'snd!');
							m_w32(out->data + lo + 0x1Cu + 0x04u, m_r32(out->data + inst_off + 0x10u));
							m_w32(out->data + lo + 0x1Cu + 0x0Cu, m_r32(out->data + inst_off + 0x0Cu));
						}
					}
					else if (ln->sound_tag_path[0])
					{
						snd_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'snd!', ln->sound_tag_path);
						if (snd_idx >= 0)
						{
							uint32_t inst_off = tag_data_offset + 0x28u + (uint32_t)snd_idx * 32u;
							m_w32(out->data + lo + 0x1Cu + 0x00u, 'snd!');
							m_w32(out->data + lo + 0x1Cu + 0x04u, m_r32(out->data + inst_off + 0x10u));
							m_w32(out->data + lo + 0x1Cu + 0x0Cu, m_r32(out->data + inst_off + 0x0Cu));
						}
					}
					lw++;
				}
			}
		}
	}

	/* 8b. Synthesize Zombies/Firefight/Profile/PaP 'hmt ' HUD messages & stations */
	{
		int has_pap_station = 0;
		for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS; i++)
			if (s_mission.z_stations[i].active && s_mission.z_stations[i].kind == OF_ZST_PACK_A_PUNCH) { has_pap_station = 1; break; }
		if (s_mission.map_mode == OF_MODE_ZOMBIES || s_mission.map_mode == OF_MODE_FIREFIGHT ||
			s_mission.map_mode == OF_MODE_CUSTOM_PROFILE || has_pap_station)
		{
			has_any_mission = 1;
			of_bake_zombies_hmt(out, tag_data_offset, scnr_off);
			if (s_mission.map_mode == OF_MODE_ZOMBIES || has_pap_station)
			{
				of_bake_zombies_stations(out, io_tag_data_offset, scnr_off);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
			}
			if (s_mission.map_mode == OF_MODE_CUSTOM_PROFILE)
		{
			struct openforge_profile const *prof = openforge_profiles_active_for_map();
			if (prof && prof->hint_count > 0)
			{
				int hi;
				for (hi = 0; hi < prof->hint_count; hi++)
				{
					char const *g = prof->hints[hi].group;
					uint32_t gt = 0u;
					if (strlen(g) >= 4u)
						gt = ((uint32_t)(uint8_t)g[0] << 24) | ((uint32_t)(uint8_t)g[1] << 16) |
							((uint32_t)(uint8_t)g[2] << 8) | (uint32_t)(uint8_t)g[3];
					if (gt && prof->hints[hi].path[0])
					{
						of_bake_find_or_import_tag(out, io_tag_data_offset, scnr_off, gt, prof->hints[hi].path, NULL);
						tag_data_offset = *io_tag_data_offset;
						scnr_foff = tag_data_offset + scnr_off;
					}
				}
			}
		}
		}
	}

	/* 8c. Import looping sounds / impulse sounds / effects referenced by guided HaloScript events */
	for (i = 0; i < OPENFORGE_MAX_SCRIPT_TAG_IMPORTS; i++)
	{
		struct openforge_script_tag_import const *imp = &s_mission.script_tag_imports[i];
		if (!imp->active || !imp->group_tag || !imp->tag_path[0])
			continue;
		openforge_cb_import_donor_tag_ex(
			out, io_tag_data_offset, scnr_off,
			imp->group_tag, imp->tag_path,
			imp->source_map[0] ? imp->source_map : NULL, 0u);
		tag_data_offset = *io_tag_data_offset;
		scnr_foff = tag_data_offset + scnr_off;
	}

	/* Check if any triggers or custom HSC exist; if none at all, keep base map scripts untouched */
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		if (s_mission.triggers[i].active) has_any_mission = 1;
	if (s_mission.append_custom_hsc) has_any_mission = 1;
	if (openforge_stock_mission_has_disabled_scripts()) has_any_mission = 1;
	if (openforge_dn_needs_hs(&openforge_env_get()->day_night)) has_any_mission = 1;

	if (has_any_mission)
	{
		char *hsc_src = (char *)calloc(1, 65536u);
		int hs_len;
		if (!hsc_src)
		{
			if (saved_mission) { s_mission = *saved_mission; free(saved_mission); }
			free(events_extra_hsc);
			return 0;
		}
		hs_len = openforge_hs_generate_source(&s_mission, hsc_src, 65536u);
		if (hs_len < 0)
			hs_len = 0;
		if (events_extra_hsc && events_extra_hsc[0])
		{
			size_t cur_len = strlen(hsc_src);
			size_t ex_len = strlen(events_extra_hsc);
			if (cur_len + ex_len + 2u < 65536u)
			{
				if (cur_len > 0)
					hsc_src[cur_len++] = '\n';
				memcpy(hsc_src + cur_len, events_extra_hsc, ex_len + 1u);
			}
			else
			{
				if (err_buf && err_sz > 0)
					snprintf(err_buf, err_sz, "Combined HaloScript source exceeds 64 KB buffer");
				free(hsc_src);
				if (saved_mission) { s_mission = *saved_mission; free(saved_mission); }
				free(events_extra_hsc);
				return 0;
			}
		}
		if (openforge_dn_needs_hs(&openforge_env_get()->day_night))
		{
			size_t cur_len = strlen(hsc_src);
			if (cur_len + 2048u < 65536u)
				openforge_dn_generate_hs(&openforge_env_get()->day_night, hsc_src + cur_len, 65536u - cur_len);
			else
			{
				if (err_buf && err_sz > 0)
					snprintf(err_buf, err_sz, "Combined HaloScript source exceeds 64 KB buffer");
				free(hsc_src);
				if (saved_mission) { s_mission = *saved_mission; free(saved_mission); }
				free(events_extra_hsc);
				return 0;
			}
		}
		if (hsc_src[0])
		{
			int ok = openforge_hs_compile_into_ce(out, tag_data_offset, scnr_off, &s_mission, hsc_src, err_buf, err_sz);
			free(hsc_src);
			if (!ok)
			{
				if (saved_mission) { s_mission = *saved_mission; free(saved_mission); }
				free(events_extra_hsc);
				return 0;
			}
		}
		else
		{
			free(hsc_src);
		}
	}

	if (saved_mission)
	{
		s_mission = *saved_mission;
		free(saved_mission);
	}
	free(events_extra_hsc);
	return 1;
}
