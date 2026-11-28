/*
 * OPENFORGE_MISSION.C
 *
 * Phase 4: Campaign Mission Builder, 7-tab [F8] Mission Studio modal,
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
#include "openforge_engine.h"
#include "openforge_sections.h"
#include "openforge_map_settings.h"
#include "openforge_stock_index.h"
#include "openforge_ui_panels.h"
#include "openforge_mission.h"
#include "openforge_stock_mission.h"
#include "openforge_hs_gen.h"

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

static struct openforge_mission_state s_mission;
static int s_mission_inited = 0;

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

static uint32_t m_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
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
	memset(&s_preview, 0, sizeof(s_preview));
	s_preview.last_audition_point = -1;
	memset(&s_mui, 0, sizeof(s_mui));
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
		openforge_stock_index_scan(0);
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
			v->pos[0] = g_forge.cam_x;
			v->pos[1] = g_forge.cam_y;
			v->pos[2] = g_forge.cam_z;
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
			e->squads[0].starts[0].pos[0] = g_forge.cam_x;
			e->squads[0].starts[0].pos[1] = g_forge.cam_y;
			e->squads[0].starts[0].pos[2] = g_forge.cam_z;
			e->squads[0].starts[0].facing = g_forge.cam_yaw;
			e->squads[0].starts[0].command_list_idx = -1;

			e->fire_pos[0].active = 1;
			e->fire_pos[0].pos[0] = g_forge.cam_x + 4.0f;
			e->fire_pos[0].pos[1] = g_forge.cam_y;
			e->fire_pos[0].pos[2] = g_forge.cam_z;
			e->fire_pos[0].group_letter = 0;

			s_mui.sel_enc = i;
			forge_set_status("Added AI Encounter '%s' (sq_alpha)", e->name);
			return;
		}
	}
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
	rectangle2d r;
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
	if ((a->kind == OF_MPICK_WAYPOINT || a->kind == OF_MPICK_STOCK_AI_SPAWN ||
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

	if (!s_debug_active) return;
	ensure_mission_init();
	px0 = (short)(win_x1 - pw - 12);
	py0 = (short)(win_y0 + 154);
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
				if (sq->starts[k].active)
					openforge_draw_world_diamond(sq->starts[k].pos, 0.4f, 3);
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
			if (e->fire_pos[k].active)
				openforge_draw_world_diamond(e->fire_pos[k].pos, 0.25f, 3);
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

/* ---------- Mission Studio 7-Tab Modal ([F8]) */

static char const *const s_tab_names[OPENFORGE_MISSION_TAB_COUNT] = {
	"STOCK MAP", "TRIGGERS", "AI SQUADS", "CUTSCENES", "DROPSHIPS", "AUDIO", "BSP/FLOW", "HALOSCRIPT"
};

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
		s_mui.tab = OPENFORGE_MISSION_TAB_TRIGGERS;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_CAM_POINT)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_CUTSCENES;
		s_mui.sel_cam = pick->index;
		s_mui.row = 0;
	}
	else if (pick->kind == OF_MPICK_WAYPOINT)
	{
		s_mui.tab = OPENFORGE_MISSION_TAB_DROPSHIPS;
		s_mui.sel_route = pick->index;
		s_mui.row = 0;
	}
	mission_clamp_stock_sel(sm);
	s_mui.scroll = 0;
}

static int mission_tab_row_count(int tab)
{
	switch (tab)
	{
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
	case OPENFORGE_MISSION_TAB_TRIGGERS:   return 10;
	case OPENFORGE_MISSION_TAB_AI:
		if (s_mui.actv_pick_open)
			return s_actv_choice_count > 0 ? s_actv_choice_count : 1;
		return (s_mui.ai_subtab == 0) ? 8 : 6;
	case OPENFORGE_MISSION_TAB_CUTSCENES:  return 7;
	case OPENFORGE_MISSION_TAB_DROPSHIPS:  return 8;
	case OPENFORGE_MISSION_TAB_AUDIO:      return 5;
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

	if (up) s_mui.row = (s_mui.row + max_r - 1) % max_r;
	if (down) s_mui.row = (s_mui.row + 1) % max_r;
	if (s_mui.row >= max_r) s_mui.row = max_r - 1;
	if (s_mui.row < 0) s_mui.row = 0;

	if (s_mui.actv_pick_open)
	{
		if (up) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + s_actv_choice_count - 1) % s_actv_choice_count;
		if (down) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + 1) % s_actv_choice_count;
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
			add_trigger_volume_here(0);
		else if (s_mui.row == 3 && enter)
			add_trigger_volume_here(1);
		else if (s_mui.row == 4 && (left || right || enter))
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
			else
				tr->cond_type = (tr->cond_type + (left ? OF_COND_COUNT - 1 : 1)) % OF_COND_COUNT;
		}
		else if (s_mui.row == 5 && (left || right || enter))
		{
			tr->active = 1;
			tr->enabled = 1;
			tr->actions[0].active = 1;
			tr->actions[0].action_type = (tr->actions[0].action_type + (left ? OF_ACT_COUNT - 1 : 1)) % OF_ACT_COUNT;
		}
		else if (s_mui.row == 6 && (left || right || enter))
		{
			struct of_stock_mission_state const *sm = openforge_stock_mission_get();
			mission_clamp_stock_sel(sm);
			if (sm->captured)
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
				if (enter)
				{
					if (sm->vol_count > 0)
						snprintf(tr->target_name, sizeof(tr->target_name), "%s", sm->volumes[s_mui.sel_stock_vol].name);
					if (sm->enc_count > 0)
					{
						tr->actions[0].active = 1;
						snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", sm->encounters[s_mui.sel_stock_enc].name);
					}
				}
				else if (right && sm->vol_count > 0)
				{
					s_mui.sel_stock_vol = (s_mui.sel_stock_vol + 1) % sm->vol_count;
					snprintf(tr->target_name, sizeof(tr->target_name), "%s", sm->volumes[s_mui.sel_stock_vol].name);
				}
				else if (left && sm->enc_count > 0)
				{
					s_mui.sel_stock_enc = (s_mui.sel_stock_enc + 1) % sm->enc_count;
					s_mui.sel_stock_sq = 0;
					tr->actions[0].active = 1;
					snprintf(tr->actions[0].arg1, sizeof(tr->actions[0].arg1), "%s", sm->encounters[s_mui.sel_stock_enc].name);
					if (tr->cond_type == OF_COND_AI_DEAD || tr->cond_type == OF_COND_AI_COUNT_LE)
						snprintf(tr->target_name, sizeof(tr->target_name), "%s", sm->encounters[s_mui.sel_stock_enc].name);
				}
			}
		}
		else if (s_mui.row == 7)
		{
			if (left || right)
			{
				tr->delay_sec += right ? 0.5f : -0.5f;
				if (tr->delay_sec < 0.0f) tr->delay_sec = 0.0f;
			}
			else if (enter)
				tr->enabled = !tr->enabled;
		}
		else if (s_mui.row == 8 && enter)
			openforge_mission_test_active_trigger();
		else if (s_mui.row == 9 && enter)
			memset(tr, 0, sizeof(*tr));
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		struct openforge_ai_encounter_entry *e = &s_mission.encounters[s_mui.sel_enc];
		struct openforge_ai_squad_entry *sq = &e->squads[0];
		if (s_mui.actv_pick_open)
		{
			if (up) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + s_actv_choice_count - 1) % s_actv_choice_count;
			if (down) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + 1) % s_actv_choice_count;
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
			int k;
			for (k = 1; k <= cnt + 1; k++)
			{
				int cand = cp->audio_clip_idx + (left ? -k : k);
				if (cand < -1) cand = cnt - 1;
				if (cand >= cnt) cand = -1;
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
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_audio = (s_mui.sel_audio + (right ? 1 : OPENFORGE_MAX_AUDIO_CLIPS - 1)) % OPENFORGE_MAX_AUDIO_CLIPS;
		else if (s_mui.row == 1 && enter)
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
		else if (s_mui.row == 2 && enter)
		{
			if (!openforge_audio_audition(s_mui.sel_audio))
				forge_set_status("No audio clip loaded in slot #%d", s_mui.sel_audio);
		}
		else if (s_mui.row == 3 && enter)
		{
			struct openforge_audio_clip *ac = openforge_audio_get_mut(s_mui.sel_audio);
			if (ac) ac->is_looping_music = !ac->is_looping_music;
		}
		else if (s_mui.row == 4 && enter)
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

void openforge_mission_draw_panel(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	static char const *const s_ui_tabs[OPENFORGE_MISSION_TAB_COUNT + 1] = {
		"MAP", "TRG", "AI", "CAM", "DRP", "SND", "BSP", "HSC", NULL
	};
	static char const *const s_map_sub_names[4] = { "LAYERS", "TRIG/CAM", "AI", "SCRIPTS" };
	static char const *const s_sub_names[3] = { "GENERAL", "DIFFICULTY", "CREW/REINF" };
	static char const *const s_diff_names[OF_DIFF_COUNT] = { "EASY", "NORMAL", "HEROIC", "LEGENDARY" };
	static char const *const s_unload_names[3] = { "ALL AT ONCE", "STAGGERED", "HOVER+DELAY" };
	int use_subbar = !s_mui.actv_pick_open &&
		(s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP || s_mui.tab == OPENFORGE_MISSION_TAB_AI);
	int i, max_r, lbl_max_px, val_max_px;
	char hdr_r[64];

	ensure_mission_init();
	mission_clamp_stock_sel(openforge_stock_mission_get());
	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_LEFT_INSPECTOR, OPENFORGE_MISSION_TAB_COUNT, 0, use_subbar, &lay);
	if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
		snprintf(hdr_r, sizeof(hdr_r), "%s", openforge_stock_mission_layer_label());
	else
		snprintf(hdr_r, sizeof(hdr_r), "CH:%02d", openforge_mission_selected_channel());
	of_panel_draw_frame(&lay, font_index, "MISSION STUDIO [F8]", hdr_r, s_ui_tabs, s_mui.tab,
		NULL, s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP ?
			"[Q/E/TAB]TAB  [/]SUB  [ENTER]ACT  [J]LAYER" :
			"[Q/E/TAB]TAB  [/]SUB  [ENTER]ACT  [T]TEST");

	if (use_subbar)
	{
		if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
		{
			short sw = (short)((lay.subbar_rect.x1 - lay.subbar_rect.x0 - 8) / 4);
			for (i = 0; i < 4; i++)
			{
				short sx = (short)(lay.subbar_rect.x0 + 4 + i * sw);
				openforge_ui_draw_button(font_index, sx, (short)(lay.subbar_rect.y0 + 1),
					(short)(sw - 2), (short)(lay.subbar_rect.y1 - lay.subbar_rect.y0 - 2),
					i == s_mui.map_subtab, s_map_sub_names[i]);
			}
		}
		else
		{
			short sw = (short)((lay.subbar_rect.x1 - lay.subbar_rect.x0 - 8) / 3);
			for (i = 0; i < 3; i++)
			{
				short sx = (short)(lay.subbar_rect.x0 + 4 + i * sw);
				openforge_ui_draw_button(font_index, sx, (short)(lay.subbar_rect.y0 + 1),
					(short)(sw - 3), (short)(lay.subbar_rect.y1 - lay.subbar_rect.y0 - 2),
					i == s_mui.ai_subtab, s_sub_names[i]);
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
			of_panel_truncate_text(s_actv_choices[idx].tag_path,
				(int)(lay.list_rect.x1 - lay.list_rect.x0 - 24), 0, fit, sizeof(fit));
			of_panel_draw_row(&lay, font_index, i, sel, fit, "", sel ? 0xFFFFFFFFu : 0xFF6EC6FFu);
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
			short ry = (short)(lay.list_rect.y0 + 22 + row_i * 20);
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

		if (s_mui.tab == OPENFORGE_MISSION_TAB_STOCK_MAP)
		{
			struct of_stock_mission_state const *sm = openforge_stock_mission_get();
			if (!sm->captured)
			{
				if (row_idx == 0)
				{
					snprintf(lbl, sizeof(lbl), "NO STOCK MAP CAPTURE");
					snprintf(val, sizeof(val), "OPEN A CAMPAIGN MAP");
				}
			}
			else if (s_mui.map_subtab == 0)
			{
				static char const *const trig_l[3] = { "OFF", "NEAR/BSP", "ALL" };
				static char const *const ai_l[3] = { "OFF", "ACTIVE BSP", "ALL" };
				static char const *const link_l[3] = { "OFF", "SEL ONLY", "ALL" };
				char bnm[64] = "MAIN BSP";
				int cur_b = forge_sections_available() ? forge_sections_loaded() : 0;
				int tot_b = forge_sections_available() ? forge_sections_count() : 1;
				if (forge_sections_available()) forge_sections_name(cur_b, bnm, sizeof(bnm));
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "TRIG VOLUMES 3D"); snprintf(val, sizeof(val), "%s (%d)", trig_l[sm->layer_trig % 3], sm->vol_count); break;
				case 1: snprintf(lbl, sizeof(lbl), "AI SPAWNS 3D"); snprintf(val, sizeof(val), "%s (%d)", ai_l[sm->layer_ai % 3], sm->enc_count); break;
				case 2: snprintf(lbl, sizeof(lbl), "FIRE POSITIONS"); snprintf(val, sizeof(val), "%s", sm->layer_fp ? "SEL ENC" : "OFF"); break;
				case 3: snprintf(lbl, sizeof(lbl), "CAMERAS & DROPS"); snprintf(val, sizeof(val), "%s (%dC/%dR)", sm->layer_cam_drop ? "ON" : "OFF", sm->cam_count, sm->rec_count); break;
				case 4: snprintf(lbl, sizeof(lbl), "AST XREF LINKS"); snprintf(val, sizeof(val), "%s (%d)", link_l[s_link_filter_mode % 3], sm->link_count); break;
				case 5: snprintf(lbl, sizeof(lbl), "LAYER PRESET [J]"); snprintf(val, sizeof(val), "%s", openforge_stock_mission_layer_label()); break;
				case 6: snprintf(lbl, sizeof(lbl), "SCENARIO SCAN"); snprintf(val, sizeof(val), "%dV %dE %dR %dS", sm->vol_count, sm->enc_count, sm->rec_count, sm->script_count); break;
				case 7: snprintf(lbl, sizeof(lbl), "ACTIVE BSP"); snprintf(val, sizeof(val), "%d/%d %s", cur_b + 1, tot_b, bnm); break;
				case 8: snprintf(lbl, sizeof(lbl), "RESET ALL EDITS"); snprintf(val, sizeof(val), "%s", openforge_stock_mission_has_edits() ? "MODIFIED" : "STOCK"); break;
				}
			}
			else if (s_mui.map_subtab == 1)
			{
				struct of_stock_trig_vol const *v = (sm->vol_count > 0) ? &sm->volumes[s_mui.sel_stock_vol] : NULL;
				struct of_stock_cam_point const *cp = (sm->cam_count > 0) ? &sm->cam_points[s_mui.sel_stock_cam] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK TRIG VOL"); snprintf(val, sizeof(val), v ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_vol + 1, sm->vol_count, v ? v->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "TELEPORT TO VOL"); snprintf(val, sizeof(val), (v && v->ref_scripts[0]) ? v->ref_scripts : "JUMP"); break;
				case 2: snprintf(lbl, sizeof(lbl), "MUTE / DISABLE VOL"); snprintf(val, sizeof(val), v ? (v->muted ? "MUTED" : "ACTIVE") : "-"); break;
				case 3: snprintf(lbl, sizeof(lbl), "CLONE TO CUSTOM"); snprintf(val, sizeof(val), v ? "COPY -> [TRG]" : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "RESET VOL STOCK"); snprintf(val, sizeof(val), v ? (v->modified ? "RESTORE" : "STOCK") : "-"); break;
				case 5: snprintf(lbl, sizeof(lbl), "STOCK CAMERA PT"); snprintf(val, sizeof(val), cp ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_cam + 1, sm->cam_count, cp ? cp->name : ""); break;
				case 6: snprintf(lbl, sizeof(lbl), "TELEPORT TO CAM"); snprintf(val, sizeof(val), cp ? "VIEW ANGLE" : "-"); break;
				case 7: snprintf(lbl, sizeof(lbl), "CAPTURE HERE"); snprintf(val, sizeof(val), cp ? (cp->modified ? "MODIFIED" : "SET POS") : "-"); break;
				case 8: snprintf(lbl, sizeof(lbl), "RESET CAM STOCK"); snprintf(val, sizeof(val), cp ? (cp->modified ? "RESTORE" : "STOCK") : "-"); break;
				}
			}
			else if (s_mui.map_subtab == 2)
			{
				static char const *const tm_names[6] = { "DEFAULT", "PLAYER", "HUMAN", "COVENANT", "FLOOD", "SENTINEL" };
				struct of_stock_encounter const *se = (sm->enc_count > 0) ? &sm->encounters[s_mui.sel_stock_enc] : NULL;
				struct of_stock_squad const *sq = (se && se->squad_count > 0) ? &se->squads[s_mui.sel_stock_sq] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK ENCOUNTER"); snprintf(val, sizeof(val), se ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_enc + 1, sm->enc_count, se ? se->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "STOCK SQUAD"); snprintf(val, sizeof(val), sq ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_sq + 1, se->squad_count, sq ? sq->name : ""); break;
				case 2:
					snprintf(lbl, sizeof(lbl), "TELEPORT TO SQUAD");
					if (se && se->ref_scripts[0]) snprintf(val, sizeof(val), "%s", se->ref_scripts);
					else snprintf(val, sizeof(val), "BSP %d", se ? se->bsp_index : 0);
					break;
				case 3: snprintf(lbl, sizeof(lbl), "MUTE SQ[ENT] ENC[L/R]"); snprintf(val, sizeof(val), "%s / %s", (sq && sq->muted) ? "MUTE" : "ON", (se && se->muted) ? "MUTE" : "ON"); break;
				case 4: snprintf(lbl, sizeof(lbl), "ACTOR VARIANT"); snprintf(val, sizeof(val), sq ? (sq->override_actor_path[0] ? sq->override_actor_path : sq->orig_actor_path) : "-"); break;
				case 5: snprintf(lbl, sizeof(lbl), "SPAWN COUNT"); snprintf(val, sizeof(val), sq ? "%d (ORIG %d)" : "-", sq ? sq->max_count : 0, sq ? sq->orig_max : 0); break;
				case 6: snprintf(lbl, sizeof(lbl), "RESPAWN LIMIT"); snprintf(val, sizeof(val), sq ? "%d (ORIG %d)" : "-", sq ? sq->respawn_total : 0, sq ? sq->orig_respawn_total : 0); break;
				case 7: snprintf(lbl, sizeof(lbl), "ENCOUNTER TEAM"); snprintf(val, sizeof(val), se ? tm_names[se->team_index % 6] : "-"); break;
				case 8: snprintf(lbl, sizeof(lbl), "CLONE TO CUSTOM"); snprintf(val, sizeof(val), se ? "COPY -> [AI]" : "-"); break;
				case 9: snprintf(lbl, sizeof(lbl), "RESET SQUAD STOCK"); snprintf(val, sizeof(val), sq ? (sq->modified ? "RESTORE" : "STOCK") : "-"); break;
				}
			}
			else if (s_mui.map_subtab == 3)
			{
				static char const *const st_names[5] = { "STARTUP", "DORMANT", "CONT", "STATIC", "STUB" };
				struct of_stock_script const *scr = (sm->script_count > 0) ? &sm->scripts[s_mui.sel_stock_script] : NULL;
				struct of_stock_rec_anim const *rec = (sm->rec_count > 0) ? &sm->rec_anims[s_mui.sel_stock_rec] : NULL;
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "STOCK SCRIPT"); snprintf(val, sizeof(val), scr ? "#%03d/%03d %s" : "NONE", s_mui.sel_stock_script + 1, sm->script_count, scr ? scr->name : ""); break;
				case 1: snprintf(lbl, sizeof(lbl), "TYPE & AST REFS"); snprintf(val, sizeof(val), scr ? "%s (%dV %dE %dR)" : "-", scr ? st_names[(uint32_t)scr->orig_script_type % 5] : "", scr ? scr->trig_refs : 0, scr ? scr->enc_refs : 0, scr ? scr->rec_refs : 0); break;
				case 2: snprintf(lbl, sizeof(lbl), "MUTE STOCK SCRIPT"); snprintf(val, sizeof(val), scr ? (scr->disabled ? "MUTED (NO-OP)" : "ACTIVE") : "-"); break;
				case 3: snprintf(lbl, sizeof(lbl), "REFS SUMMARY"); snprintf(val, sizeof(val), (scr && scr->summary[0]) ? scr->summary : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "RECORDED DROPSHIP"); snprintf(val, sizeof(val), rec ? "#%02d/%02d %s" : "NONE", s_mui.sel_stock_rec + 1, sm->rec_count, rec ? rec->name : ""); break;
				case 5: snprintf(lbl, sizeof(lbl), "TELEPORT TO SHIP"); snprintf(val, sizeof(val), (rec && rec->has_vehicle_pos) ? rec->paired_vehicle_name : "NO VEHI POS"); break;
				case 6:
					snprintf(lbl, sizeof(lbl), "REPLACE ROUTE");
					if (rec && rec->replace_route_idx >= 0) snprintf(val, sizeof(val), "ROUTE #%02d (EDIT [DRP])", rec->replace_route_idx);
					else snprintf(val, sizeof(val), "KEEP STOCK (ENT:NEW)");
					break;
				case 7: snprintf(lbl, sizeof(lbl), "MUTE DROPSHIP"); snprintf(val, sizeof(val), rec ? (rec->muted ? "MUTED (1T)" : "ACTIVE") : "-"); break;
				}
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_TRIGGERS)
		{
			struct openforge_trigger_entry const *tr = &s_mission.triggers[s_mui.sel_trig];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "TRIGGER SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_trig, tr->active ? tr->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "CHANNEL ID"); snprintf(val, sizeof(val), "CH %02d", tr->channel_id); break;
			case 2: snprintf(lbl, sizeof(lbl), "PLACE TRIGGER VOL"); snprintf(val, sizeof(val), "LMB GRAB / DEL"); break;
			case 3: snprintf(lbl, sizeof(lbl), "PLACE KILL VOL"); snprintf(val, sizeof(val), "SHIFT/CTRL+SCR SIZE"); break;
			case 4: snprintf(lbl, sizeof(lbl), "CONDITION"); snprintf(val, sizeof(val), "%s", tr->active ? s_cond_names[tr->cond_type % OF_COND_COUNT] : "-"); break;
			case 5: snprintf(lbl, sizeof(lbl), "ACTION 1"); snprintf(val, sizeof(val), "%s", (tr->active && tr->actions[0].active) ? s_act_names[tr->actions[0].action_type % OF_ACT_COUNT] : "NONE"); break;
			case 6: snprintf(lbl, sizeof(lbl), "STOCK TGT VOL/ENC"); snprintf(val, sizeof(val), "%s%s%s", tr->target_name[0] ? tr->target_name : "-", tr->actions[0].arg1[0] ? " -> " : "", tr->actions[0].arg1); break;
			case 7: snprintf(lbl, sizeof(lbl), "DELAY / ENABLED"); snprintf(val, sizeof(val), "%.1fS / %s", tr->delay_sec, tr->enabled ? "ON" : "OFF"); break;
			case 8: snprintf(lbl, sizeof(lbl), "TEST CHAIN [T]"); snprintf(val, sizeof(val), s_test_undo_active ? "[U] UNDO" : "RUN SANDBOX"); break;
			case 9: snprintf(lbl, sizeof(lbl), "CLEAR TRIGGER SLOT"); break;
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
				case 1: snprintf(lbl, sizeof(lbl), "ADD ENCOUNTER + SQUAD"); break;
				case 2: snprintf(lbl, sizeof(lbl), "ACTOR VARIANT"); snprintf(val, sizeof(val), "%s", e->active ? sq->actor_tag_path : "(NONE)"); break;
				case 3: snprintf(lbl, sizeof(lbl), "TEAM"); snprintf(val, sizeof(val), "%s", e->active ? tm_names[e->team_index % 5] : "-"); break;
				case 4: snprintf(lbl, sizeof(lbl), "BASE COUNT"); snprintf(val, sizeof(val), "%d", e->active ? sq->max_count : 0); break;
				case 5: snprintf(lbl, sizeof(lbl), "ADD FIRING POS HERE"); break;
				case 6: snprintf(lbl, sizeof(lbl), ".OFSQUAD TEMPLATE"); snprintf(val, sizeof(val), "ENTER:SAVE  L/R:LOAD"); break;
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
				case 2: snprintf(lbl, sizeof(lbl), "TIER COUNT"); snprintf(val, sizeof(val), "%d", dp->enabled ? dp->count : sq->max_count); break;
				case 3: snprintf(lbl, sizeof(lbl), "TIER ACTOR"); snprintf(val, sizeof(val), "%s", dp->actor_tag_path[0] ? dp->actor_tag_path : "(INHERIT)"); break;
				case 4: snprintf(lbl, sizeof(lbl), "TIER VEHICLE"); snprintf(val, sizeof(val), "%s", dp->vehicle_tag_path[0] ? dp->vehicle_tag_path : "(NONE)"); break;
				case 5: snprintf(lbl, sizeof(lbl), "TIER SEAT"); snprintf(val, sizeof(val), "%s", dp->vehicle_seat[0] ? dp->vehicle_seat : "driver"); break;
				}
			}
			else
			{
				switch (row_idx)
				{
				case 0: snprintf(lbl, sizeof(lbl), "CREWED VEHICLE"); snprintf(val, sizeof(val), "%s", sq->vehicle_crewed ? "ON" : "OFF"); break;
				case 1: snprintf(lbl, sizeof(lbl), "VEHICLE OBJECT"); snprintf(val, sizeof(val), "%s", sq->crew_vehicle_name[0] ? sq->crew_vehicle_name : "NONE"); break;
				case 2: snprintf(lbl, sizeof(lbl), "AMBIENT BATTLE TGT"); snprintf(val, sizeof(val), sq->ambient_target_enc >= 0 ? "ENC #%02d" : "NONE", sq->ambient_target_enc); break;
				case 3: snprintf(lbl, sizeof(lbl), "AMBIENT SIGHT"); snprintf(val, sizeof(val), "%s", sq->ambient_sight_disabled ? "NATURAL" : "MAGIC SEE"); break;
				case 4: snprintf(lbl, sizeof(lbl), "REINFORCE THRESH"); snprintf(val, sizeof(val), sq->reinforce_threshold > 0 ? "<= %d ALIVE" : "OFF", sq->reinforce_threshold); break;
				case 5: snprintf(lbl, sizeof(lbl), "REINFORCE CHANNEL"); snprintf(val, sizeof(val), sq->reinforce_channel >= 0 ? "CH %02d" : "NONE", sq->reinforce_channel); break;
				}
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_CUTSCENES)
		{
			struct openforge_cam_point_entry const *cp = &s_mission.cam_points[s_mui.sel_cam];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "CAMERA POINT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_cam + 1, cp->active ? cp->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "CAPTURE CAMERA HERE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "FIELD OF VIEW"); snprintf(val, sizeof(val), "%.0f DEG", cp->active ? cp->fov : 70.0f); break;
			case 3: snprintf(lbl, sizeof(lbl), "FLIGHT TICKS"); snprintf(val, sizeof(val), "%d (%.1fS)", cp->move_ticks, (float)cp->move_ticks / 30.0f); break;
			case 4: snprintf(lbl, sizeof(lbl), "LINGER TICKS"); snprintf(val, sizeof(val), "%d (%.1fS)", cp->linger_ticks, (float)cp->linger_ticks / 30.0f); break;
			case 5: snprintf(lbl, sizeof(lbl), "VOICE CLIP"); snprintf(val, sizeof(val), "%s", (cp->active && cp->audio_clip_idx >= 0 && openforge_audio_get(cp->audio_clip_idx)) ? openforge_audio_get(cp->audio_clip_idx)->name : "NONE"); break;
			case 6: snprintf(lbl, sizeof(lbl), "TIMELINE [Alt+B]"); snprintf(val, sizeof(val), "OPEN VISUAL"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_DROPSHIPS)
		{
			struct openforge_dropship_route const *r = &s_mission.routes[s_mui.sel_route];
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "ROUTE SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_route, r->active ? r->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "ADD WAYPOINT HERE"); snprintf(val, sizeof(val), "%d WPs", r->waypoint_count); break;
			case 2: snprintf(lbl, sizeof(lbl), "PATH MODE"); snprintf(val, sizeof(val), "%s", r->is_flying ? "FLYING SPLINE" : "GROUND ROUTE"); break;
			case 3: snprintf(lbl, sizeof(lbl), "UNLOAD MODE"); snprintf(val, sizeof(val), "%s", s_unload_names[r->unload_mode % 3]); break;
			case 4: snprintf(lbl, sizeof(lbl), "MAX TURN RATE"); snprintf(val, sizeof(val), "%.1f RAD/S", r->max_turn_rate > 0.1f ? r->max_turn_rate : 1.8f); break;
			case 5: snprintf(lbl, sizeof(lbl), "DELETE ON FINISH"); snprintf(val, sizeof(val), "%s", r->delete_at_end ? "YES" : "NO"); break;
			case 6: snprintf(lbl, sizeof(lbl), "BIND AI ENCOUNTER"); snprintf(val, sizeof(val), "%s", r->cargo_encounter[0] ? r->cargo_encounter : "NONE"); break;
			case 7: snprintf(lbl, sizeof(lbl), "CLEAR ROUTE"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_AUDIO)
		{
			struct openforge_audio_clip const *ac = openforge_audio_get(s_mui.sel_audio);
			switch (row_idx)
			{
			case 0: snprintf(lbl, sizeof(lbl), "AUDIO CLIP SLOT"); snprintf(val, sizeof(val), "#%02d %s", s_mui.sel_audio, ac ? ac->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "IMPORT audio_imports/"); break;
			case 2: snprintf(lbl, sizeof(lbl), "AUDITION CLIP (SDL3)"); snprintf(val, sizeof(val), ac ? "%.1fS %uB" : "-", ac ? (float)ac->duration_ms / 1000.0f : 0.0f, ac ? ac->adpcm_bytes : 0u); break;
			case 3: snprintf(lbl, sizeof(lbl), "LOOPING MUSIC"); snprintf(val, sizeof(val), "%s", (ac && ac->is_looping_music) ? "YES (lsnd)" : "NO (snd!)"); break;
			case 4: snprintf(lbl, sizeof(lbl), "REMOVE CLIP"); break;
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
			case 0: snprintf(lbl, sizeof(lbl), "ACTIVE BSP"); snprintf(val, sizeof(val), "%d/%d %s", cur + 1, tot, bnm); break;
			case 1: snprintf(lbl, sizeof(lbl), "SCRIPT MODE"); snprintf(val, sizeof(val), "%s", s_mission.script_mode ? "REMIX" : "CLEAN SLATE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "SCENARIO TYPE"); snprintf(val, sizeof(val), s_mission.scenario_type_override == 0 ? "SOLO/CO-OP" : (s_mission.scenario_type_override == 1 ? "MULTIPLAYER" : "KEEP BASE")); break;
			case 3: snprintf(lbl, sizeof(lbl), "CUSTOM .HSC"); snprintf(val, sizeof(val), "%s", s_mission.append_custom_hsc ? "ON" : "OFF"); break;
			case 4: snprintf(lbl, sizeof(lbl), "HS NODES"); snprintf(val, sizeof(val), "%ld / 19001", (long)openforge_hs_estimated_node_count()); break;
			}
		}

		of_panel_truncate_text(lbl, lbl_max_px, 0, lbl_fit, sizeof(lbl_fit));
		of_panel_truncate_text(val, val_max_px, 0, val_fit, sizeof(val_fit));
		of_panel_draw_row(&lay, font_index, i, sel, lbl_fit, val_fit, col);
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
	int i, j, d;
	if (!f) return;
	ensure_mission_init();
	fprintf(f, "MISSION_CFG|%d|%d|%d|%s|%s\n",
		s_mission.script_mode, s_mission.scenario_type_override,
		s_mission.append_custom_hsc, s_mission.next_level_name, s_mission.custom_hsc_path);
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
			if (sq->starts[0].active)
			{
				fprintf(f, "SQ_START|%d|%d|%.3f|%.3f|%.3f|%.4f|%d\n",
					i, j, sq->starts[0].pos[0], sq->starts[0].pos[1], sq->starts[0].pos[2],
					sq->starts[0].facing, sq->starts[0].command_list_idx);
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
				sq->start_count = 1;
				sq->starts[0].active = 1;
				sq->starts[0].pos[0] = (float)atof(tok[2]);
				sq->starts[0].pos[1] = (float)atof(tok[3]);
				sq->starts[0].pos[2] = (float)atof(tok[4]);
				sq->starts[0].facing = (float)atof(tok[5]);
				sq->starts[0].command_list_idx = atoi(tok[6]);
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
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	char const *obj_name,
	float const pos[3],
	char const *preferred_tag_substr)
{
	uint32_t on_cnt, on_va, on_foff;
	uint32_t vp_cnt, vp_va, vp_foff;
	uint32_t veh_cnt, veh_eo, eo;
	int16_t pal_idx = 0;
	uint32_t i;
	int existing_empty_name_idx = -1;
	int matched_preferred = 0;

	if (!out || !out->data || !obj_name || !obj_name[0])
		return;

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
		return;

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
	}
	else
	{
		on_va = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
		eo = tag_data_offset + (on_va - OF_CE_TAG_BASE) + (uint32_t)existing_empty_name_idx * 0x24u;
		m_w16(out->data + eo + 0x20u, 1u);
		m_w16(out->data + eo + 0x22u, (uint16_t)veh_cnt);
	}

	veh_eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
		(uint32_t)offsetof(struct scenario, vehicles), 120u);
	if (!veh_eo)
		return;
	memset(out->data + veh_eo, 0, 120u);
	m_w16(out->data + veh_eo + 0x00u, (uint16_t)pal_idx);
	m_w16(out->data + veh_eo + 0x02u, (uint16_t)existing_empty_name_idx);
	m_w16(out->data + veh_eo + 0x04u, 0x0001u); /* _scenario_object_placement_not_automatic_bit */
	m_wf32(out->data + veh_eo + 0x08u, pos[0]);
	m_wf32(out->data + veh_eo + 0x0Cu, pos[1]);
	m_wf32(out->data + veh_eo + 0x10u, pos[2]);
	m_w16(out->data + veh_eo + 0x5Au, 0x3F3Fu);
}

/* ---------- Native Vanilla CE v609 Scenario & HaloScript Baker */

int openforge_mission_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	char const *base_map_path,
	char *err_buf,
	size_t err_sz)
{
	uint32_t scnr_foff;
	int i, j, k;
	int has_any_mission = 0;

	(void)base_map_path;
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!out || !out->data)
		return 0;
	ensure_mission_init();
	scnr_foff = tag_data_offset + scnr_off;

	/* 1. Bake imported WAV/OGG -> internal Xbox IMA ADPCM 'snd!' & 'lsnd' tags first */
	if (!openforge_audio_bake_into_ce(out, tag_data_offset, scnr_off, err_buf, err_sz))
		return 0;

	/* 1b. Apply non-destructive in-place edits to stock volumes, AI squads/spawns, cameras & dropship paths */
	if (!openforge_stock_mission_bake_into_ce(out, tag_data_offset, scnr_off, err_buf, err_sz))
		return 0;

	if (s_mission.scenario_type_override >= 0 && s_mission.scenario_type_override <= 2)
	{
		m_w16(out->data + 0x60u, (uint16_t)s_mission.scenario_type_override);
		m_w16(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, type), (uint16_t)s_mission.scenario_type_override);
	}

	/* 2. Bake named objects referenced by triggers/dropships if present */
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		struct openforge_named_object_entry const *no = &s_mission.named_objects[i];
		uint32_t eo;
		if (!no->active || !no->name[0]) continue;
		has_any_mission = 1;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, object_names), 0x24u);
		if (eo)
		{
			snprintf((char *)(out->data + eo), 32, "%s", no->name);
			m_w16(out->data + eo + 0x20u, 0xFFFFu);
			m_w16(out->data + eo + 0x22u, 0xFFFFu);
		}
	}

	/* 3. Bake Trigger Volumes (+0x60B struct scenario_trigger_volume) */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		uint32_t eo;
		float cy, sy;
		if (!v->active) continue;
		has_any_mission = 1;
		eo = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, trigger_volumes), 0x60u);
		if (eo)
		{
			cy = cosf(v->yaw); sy = sinf(v->yaw);
			m_w16(out->data + eo + 0x00u, 1); /* oriented trigger volume */
			snprintf((char *)(out->data + eo + 0x04u), 32, "%s", v->name);
			m_wf32(out->data + eo + 0x30u, cy);
			m_wf32(out->data + eo + 0x34u, sy);
			m_wf32(out->data + eo + 0x38u, 0.0f);
			m_wf32(out->data + eo + 0x3Cu, 0.0f);
			m_wf32(out->data + eo + 0x40u, 0.0f);
			m_wf32(out->data + eo + 0x44u, 1.0f);
			m_wf32(out->data + eo + 0x48u, v->pos[0] - v->extents[0] * 0.5f);
			m_wf32(out->data + eo + 0x4Cu, v->pos[1] - v->extents[1] * 0.5f);
			m_wf32(out->data + eo + 0x50u, v->pos[2] - v->extents[2] * 0.5f);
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

	/* 5. Bake Dropship / Vehicle v4 recorded_animations */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		uint8_t *stream = NULL;
		uint32_t s_sz = 0, st_foff, eo;
		int16_t ticks;
		if (!r->active || r->waypoint_count < 2 || openforge_stock_mission_route_bound_to_stock(i)) continue;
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
		if (r->vehicle_object_name[0])
			of_mission_ensure_named_vehicle(out, tag_data_offset, scnr_foff, r->vehicle_object_name, r->waypoints[0].pos,
				r->is_flying ? NULL : "warthog");
	}

	/* 6. Bake AI Command Lists (nested commands + points) */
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
				int32_t actv_idx = openforge_cb_import_donor_tag(
					out, tag_data_offset, scnr_off,
					'actv', sq->actor_tag_path,
					sq->actor_source_map[0] ? sq->actor_source_map : NULL);
				if (actv_idx >= 0)
				{
					pal_indices[j] = openforge_cb_ensure_palette(
						out, tag_data_offset, scnr_foff,
						(uint32_t)offsetof(struct scenario, ai_actor_palette),
						actv_idx);
				}
			}
			for (d = 0; d < OF_DIFF_COUNT; d++)
			{
				if (!sq->diff[d].enabled) continue;
				if (sq->diff[d].count > 0) sq_cnt++;
				diff_pal[j][d] = pal_indices[j];
				if (sq->diff[d].actor_tag_path[0])
				{
					int32_t d_actv = openforge_cb_import_donor_tag(
						out, tag_data_offset, scnr_off,
						'actv', sq->diff[d].actor_tag_path,
						sq->diff[d].actor_source_map[0] ? sq->diff[d].actor_source_map : NULL);
					if (d_actv >= 0)
					{
						diff_pal[j][d] = openforge_cb_ensure_palette(
							out, tag_data_offset, scnr_foff,
							(uint32_t)offsetof(struct scenario, ai_actor_palette),
							d_actv);
					}
				}
				if (sq->diff[d].vehicle_tag_path[0])
				{
					int32_t d_vehi = openforge_cb_import_donor_tag(
						out, tag_data_offset, scnr_off,
						'vehi', sq->diff[d].vehicle_tag_path, NULL);
					if (d_vehi >= 0)
					{
						openforge_cb_ensure_palette(
							out, tag_data_offset, scnr_foff,
							(uint32_t)offsetof(struct scenario, vehicle_palette),
							d_vehi);
					}
				}
			}
			if (sq->vehicle_crewed && sq->crew_vehicle_name[0])
			{
				char const *pref = NULL;
				for (d = 0; d < OF_DIFF_COUNT && !pref; d++)
					if (sq->diff[d].enabled && sq->diff[d].vehicle_tag_path[0])
						pref = sq->diff[d].vehicle_tag_path;
				of_mission_ensure_named_vehicle(
					out, tag_data_offset, scnr_foff, sq->crew_vehicle_name,
					sq->starts[0].active ? sq->starts[0].pos : e->fire_pos[0].pos,
					pref ? pref : "warthog");
			}
		}
		for (j = 0; j < OPENFORGE_MAX_FIRE_POS; j++)
			if (e->fire_pos[j].active) fp_cnt++;

		enc_foff = openforge_cb_append_element(out, tag_data_offset, scnr_foff,
			(uint32_t)offsetof(struct scenario, ai_encounters), 0xB0u);
		if (!enc_foff) continue;
		snprintf((char *)(out->data + enc_foff), 32, "%s", e->name);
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
									m_w16(out->data + lo + 0x1Au, (uint16_t)(int16_t)sl->command_list_idx);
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
		if (!cv->active) continue;
		has_any_mission = 1;
		for (j = 0; j < OPENFORGE_MAX_CONV_PARTS; j++) if (cv->participants[j].active) pa_cnt++;
		for (j = 0; j < OPENFORGE_MAX_CONV_LINES; j++) if (cv->lines[j].active) ln_cnt++;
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
					if (!ln->active) continue;
					m_w16(out->data + lo + 0x02u, (uint16_t)ln->participant_idx);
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
					lw++;
				}
			}
		}
	}

	/* Check if any triggers or custom HSC exist; if none at all, keep base map scripts untouched */
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		if (s_mission.triggers[i].active) has_any_mission = 1;
	if (s_mission.append_custom_hsc) has_any_mission = 1;
	if (openforge_stock_mission_has_disabled_scripts()) has_any_mission = 1;

	if (has_any_mission)
	{
		char *hsc_src = (char *)calloc(1, 65536u);
		if (!hsc_src)
			return 0;
		if (openforge_hs_generate_source(&s_mission, hsc_src, 65536u) > 0)
		{
			int ok = openforge_hs_compile_into_ce(out, tag_data_offset, scnr_off, &s_mission, hsc_src, err_buf, err_sz);
			free(hsc_src);
			if (!ok)
				return 0;
		}
		else
		{
			free(hsc_src);
		}
	}

	return 1;
}
