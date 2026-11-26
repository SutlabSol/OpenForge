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
#include "openforge_mission.h"
#include "openforge_hs_gen.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
	int sel_trig;
	int sel_enc;
	int sel_cam;
	int sel_route;
	int sel_audio;
	int actv_pick_open;
	int actv_pick_cursor;
	int hs_scroll_line;
	char hs_preview_buf[32768];
	char hs_diag[256];
	int32_t hs_est_nodes;
	int32_t hs_est_scripts;
	int hs_est_globals;
} s_mui;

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
	if (s_mission_inited)
		return;
	s_mission_inited = 1;
	memset(&s_mission, 0, sizeof(s_mission));
	s_mission.scenario_type_override = -1;
	snprintf(s_mission.custom_hsc_path, sizeof(s_mission.custom_hsc_path),
		"OpenForge_data/projects/mission_custom.hsc");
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
	r.x0 = win_x0; r.x1 = win_x1; r.y0 = win_y0; r.y1 = (short)(win_y0 + 44);
	draw_quad(&r, 0xF0000000u);
	r.y0 = (short)(win_y1 - 54); r.y1 = win_y1;
	draw_quad(&r, 0xF0000000u);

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
		r.x0 = bx0; r.x1 = bx1; r.y0 = (short)(win_y1 - 18); r.y1 = (short)(win_y1 - 12);
		draw_quad(&r, 0xFF102038u);
		r.x1 = (short)(bx0 + (short)((float)(bx1 - bx0) * frac));
		draw_quad(&r, 0xFF2896FFu);
	}
}

/* ---------- 3D Wireframes (Trigger Volumes, Camera Frustums, AI Firing Positions, Dropship Splines) */

void openforge_mission_render_3d(void)
{
	int i, j;
	ensure_mission_init();

	/* Trigger & Kill Volumes (amber = trigger=1, red = kill=0) */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		struct openforge_trigger_volume_entry const *v = &s_mission.volumes[i];
		float c[8][3];
		int col;
		if (!v->active) continue;
		col = v->is_kill_volume ? 0 : 1;
		for (j = 0; j < 8; j++)
		{
			float lx = ((j & 1) ? 0.5f : -0.5f) * v->extents[0];
			float ly = ((j & 2) ? 0.5f : -0.5f) * v->extents[1];
			float lz = ((j & 4) ? 0.5f : -0.5f) * v->extents[2];
			float cy = cosf(v->yaw), sy = sinf(v->yaw);
			c[j][0] = v->pos[0] + lx * cy - ly * sy;
			c[j][1] = v->pos[1] + lx * sy + ly * cy;
			c[j][2] = v->pos[2] + lz;
		}
		openforge_draw_world_line(c[0], c[1], col, 1.5f); openforge_draw_world_line(c[1], c[3], col, 1.5f);
		openforge_draw_world_line(c[3], c[2], col, 1.5f); openforge_draw_world_line(c[2], c[0], col, 1.5f);
		openforge_draw_world_line(c[4], c[5], col, 1.5f); openforge_draw_world_line(c[5], c[7], col, 1.5f);
		openforge_draw_world_line(c[7], c[6], col, 1.5f); openforge_draw_world_line(c[6], c[4], col, 1.5f);
		openforge_draw_world_line(c[0], c[4], col, 1.5f); openforge_draw_world_line(c[1], c[5], col, 1.5f);
		openforge_draw_world_line(c[2], c[6], col, 1.5f); openforge_draw_world_line(c[3], c[7], col, 1.5f);
	}

	/* Cutscene Camera Frustums + Spline */
	{
		float const *prev_cam = NULL;
		for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
		{
			struct openforge_cam_point_entry const *cp = &s_mission.cam_points[i];
			float fx, fy, fz;
			float tip[3];
			if (!cp->active) continue;
			fx = cosf(cp->yaw) * cosf(cp->pitch);
			fy = sinf(cp->yaw) * cosf(cp->pitch);
			fz = sinf(cp->pitch);
			tip[0] = cp->pos[0] + fx * 1.6f;
			tip[1] = cp->pos[1] + fy * 1.6f;
			tip[2] = cp->pos[2] + fz * 1.6f;
			openforge_draw_world_diamond(cp->pos, 0.35f, 2);
			openforge_draw_world_line(cp->pos, tip, 2, 2.0f);
			if (prev_cam)
				openforge_draw_world_line(prev_cam, cp->pos, 2, 1.25f);
			prev_cam = cp->pos;
		}
	}

	/* AI Encounter Starting Locations & Firing Positions */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		int s, k;
		if (!e->active) continue;
		for (s = 0; s < OPENFORGE_MAX_SQUADS_PER_ENC; s++)
		{
			if (!e->squads[s].active) continue;
			for (k = 0; k < e->squads[s].start_count && k < OPENFORGE_MAX_START_LOCS; k++)
			{
				if (e->squads[s].starts[k].active)
					openforge_draw_world_diamond(e->squads[s].starts[k].pos, 0.4f, 3);
			}
		}
		for (k = 0; k < OPENFORGE_MAX_FIRE_POS; k++)
		{
			if (e->fire_pos[k].active)
				openforge_draw_world_diamond(e->fire_pos[k].pos, 0.25f, 3);
		}
	}

	/* Dropship Route Splines */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &s_mission.routes[i];
		if (!r->active) continue;
		for (j = 0; j < r->waypoint_count; j++)
		{
			openforge_draw_world_diamond(r->waypoints[j].pos, r->waypoints[j].unload_here ? 0.55f : 0.3f, 4);
			if (j > 0)
				openforge_draw_world_line(r->waypoints[j - 1].pos, r->waypoints[j].pos, 4, 2.0f);
		}
	}
}

/* ---------- Mission Studio 7-Tab Modal ([F8]) */

static char const *const s_tab_names[OPENFORGE_MISSION_TAB_COUNT] = {
	"TRIGGERS", "AI SQUADS", "CUTSCENES", "DROPSHIPS", "AUDIO", "BSP/FLOW", "HALOSCRIPT"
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
	if (s_actv_choice_count == 0)
		scan_actv_choices();
	refresh_hs_preview();
}

static int mission_tab_row_count(int tab)
{
	switch (tab)
	{
	case OPENFORGE_MISSION_TAB_TRIGGERS:   return 8;
	case OPENFORGE_MISSION_TAB_AI:         return s_mui.actv_pick_open ? (s_actv_choice_count > 0 ? s_actv_choice_count : 1) : 7;
	case OPENFORGE_MISSION_TAB_CUTSCENES:  return 6;
	case OPENFORGE_MISSION_TAB_DROPSHIPS:  return 6;
	case OPENFORGE_MISSION_TAB_AUDIO:      return 5;
	case OPENFORGE_MISSION_TAB_BSP_FLOW:   return 5;
	case OPENFORGE_MISSION_TAB_HALOSCRIPT: return 4;
	default: return 1;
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

	if (up) s_mui.row = (s_mui.row + max_r - 1) % max_r;
	if (down) s_mui.row = (s_mui.row + 1) % max_r;

	if (s_mui.tab == OPENFORGE_MISSION_TAB_TRIGGERS)
	{
		struct openforge_trigger_entry *tr = &s_mission.triggers[s_mui.sel_trig];
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_trig = (s_mui.sel_trig + (right ? 1 : OPENFORGE_MAX_TRIGGERS - 1)) % OPENFORGE_MAX_TRIGGERS;
		else if (s_mui.row == 1 && enter)
			add_trigger_volume_here(0);
		else if (s_mui.row == 2 && enter)
			add_trigger_volume_here(1);
		else if (s_mui.row == 3 && (left || right || enter))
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
		else if (s_mui.row == 4 && (left || right || enter))
		{
			tr->active = 1;
			tr->enabled = 1;
			tr->actions[0].active = 1;
			tr->actions[0].action_type = (tr->actions[0].action_type + (left ? OF_ACT_COUNT - 1 : 1)) % OF_ACT_COUNT;
		}
		else if (s_mui.row == 5 && (left || right))
		{
			tr->delay_sec += right ? 0.5f : -0.5f;
			if (tr->delay_sec < 0.0f) tr->delay_sec = 0.0f;
		}
		else if (s_mui.row == 6 && enter)
		{
			tr->enabled = !tr->enabled;
		}
		else if (s_mui.row == 7 && enter)
		{
			memset(tr, 0, sizeof(*tr));
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
	{
		struct openforge_ai_encounter_entry *e = &s_mission.encounters[s_mui.sel_enc];
		if (s_mui.actv_pick_open)
		{
			if (up) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + s_actv_choice_count - 1) % s_actv_choice_count;
			if (down) s_mui.actv_pick_cursor = (s_mui.actv_pick_cursor + 1) % s_actv_choice_count;
			if (enter && s_actv_choice_count > 0)
			{
				e->squads[0].active = 1;
				snprintf(e->squads[0].actor_tag_path, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].tag_path);
				snprintf(e->squads[0].actor_source_map, 256, "%s", s_actv_choices[s_mui.actv_pick_cursor].source_map);
				s_mui.actv_pick_open = 0;
			}
			return;
		}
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
		else if (s_mui.row == 3 && (left || right))
		{
			if (e->active)
				e->team_index = (e->team_index + (right ? 1 : 4)) % 5;
		}
		else if (s_mui.row == 4 && (left || right))
		{
			if (e->active)
			{
				e->squads[0].max_count += right ? 1 : -1;
				if (e->squads[0].max_count < 1) e->squads[0].max_count = 1;
				if (e->squads[0].max_count > 16) e->squads[0].max_count = 16;
				e->squads[0].min_count = e->squads[0].max_count;
			}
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
		else if (s_mui.row == 6 && enter)
			memset(e, 0, sizeof(*e));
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
		else if (s_mui.row == 4 && (left || right || enter) && cp->active)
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
		else if (s_mui.row == 5 && enter)
		{
			g_forge.active_modal = _forge_modal_none;
			openforge_mission_preview_toggle();
		}
	}
	else if (s_mui.tab == OPENFORGE_MISSION_TAB_DROPSHIPS)
	{
		struct openforge_dropship_route *r = &s_mission.routes[s_mui.sel_route];
		if (s_mui.row == 0 && (left || right))
			s_mui.sel_route = (s_mui.sel_route + (right ? 1 : OPENFORGE_MAX_DROPSHIP_ROUTES - 1)) % OPENFORGE_MAX_DROPSHIP_ROUTES;
		else if (s_mui.row == 1 && enter)
			add_dropship_waypoint_here();
		else if (s_mui.row == 2 && enter && r->active)
			r->is_flying = !r->is_flying;
		else if (s_mui.row == 3 && enter && r->active)
			r->delete_at_end = !r->delete_at_end;
		else if (s_mui.row == 4 && enter && r->active)
		{
			snprintf(r->cargo_encounter, sizeof(r->cargo_encounter), "%s",
				s_mission.encounters[s_mui.sel_enc].active ? s_mission.encounters[s_mui.sel_enc].name : "enc_00");
			snprintf(r->cargo_squad, sizeof(r->cargo_squad), "sq_alpha");
		}
		else if (s_mui.row == 5 && enter)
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
				forge_set_status("Place .wav / .ogg files in OpenForge_data/audio_imports/");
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
	short box_w = 560;
	short box_h = 376;
	short cx = (short)((win_x0 + win_x1) / 2);
	short cy = (short)((win_y0 + win_y1) / 2);
	short px0 = (short)(cx - box_w / 2);
	short py0 = (short)(cy - box_h / 2 - 4);
	short px1 = (short)(px0 + box_w);
	short py1 = (short)(py0 + box_h);
	short tab_w;
	int i, max_r;
	char buf[256];

	ensure_mission_init();
	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(1, font_index, (short)(px0 + 16), (short)(py0 + 5), "CAMPAIGN & MISSION STUDIO  [F8]", 0xFFFFFFFFu);

	/* 7-Tab Ribbon */
	tab_w = (short)((box_w - 28) / OPENFORGE_MISSION_TAB_COUNT);
	for (i = 0; i < OPENFORGE_MISSION_TAB_COUNT; i++)
	{
		short tx = (short)(px0 + 14 + i * tab_w);
		openforge_ui_draw_button(font_index, tx, (short)(py0 + 30), (short)(tab_w - 3), 22,
			i == s_mui.tab, s_tab_names[i]);
	}
	openforge_ui_draw_line((short)(px0 + 14), (short)(py0 + 56), (short)(px1 - 14), (short)(py0 + 56), 2);

	/* Tab Content */
	if (s_mui.tab == OPENFORGE_MISSION_TAB_AI && s_mui.actv_pick_open)
	{
		int start = (s_mui.actv_pick_cursor > 8) ? (s_mui.actv_pick_cursor - 8) : 0;
		for (i = 0; i < 9 && (start + i) < s_actv_choice_count; i++)
		{
			int idx = start + i;
			short ry = (short)(py0 + 64 + i * 26);
			int sel = (idx == s_mui.actv_pick_cursor);
			openforge_ui_draw_row_bar(sel, (short)(px0 + 16), ry, (short)(px1 - 16), (short)(ry + 23));
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 24), (short)(ry + 3), (short)(px1 - 24), (short)(ry + 23), 0,
				s_actv_choices[idx].tag_path, sel ? 0xFFFFFFFFu : 0xFF6EC6FFu);
		}
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py1 - 28), (short)(px1 - 16), (short)(py1 - 8), 0,
			"[UP/DOWN] SELECT ACTOR VARIANT   [ENTER] ASSIGN   [ESC] BACK", 0xFF2896FFu);
		return;
	}

	if (s_mui.tab == OPENFORGE_MISSION_TAB_HALOSCRIPT)
	{
		char const *line_ptr = s_mui.hs_preview_buf;
		int skip = s_mui.hs_scroll_line;
		int row_i;
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py0 + 60), (short)(px1 - 16), (short)(py0 + 80), 0,
			s_mui.hs_diag[0] ? s_mui.hs_diag : "HaloScript Preview", 0xFFFFB020u);
		while (skip > 0 && *line_ptr)
		{
			if (*line_ptr == '\n') skip--;
			line_ptr++;
		}
		for (row_i = 0; row_i < 10 && *line_ptr; row_i++)
		{
			char lbuf[96];
			size_t n = 0;
			short ry = (short)(py0 + 84 + row_i * 22);
			while (line_ptr[n] && line_ptr[n] != '\n' && line_ptr[n] != '\r' && n + 1 < sizeof(lbuf))
				n++;
			memcpy(lbuf, line_ptr, n);
			lbuf[n] = '\0';
			line_ptr += n;
			while (*line_ptr == '\r' || *line_ptr == '\n') line_ptr++;
			openforge_ui_draw_str(0, font_index, (short)(px0 + 18), ry, lbuf, 0xFFE0F0FFu);
		}
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py1 - 28), (short)(px1 - 16), (short)(py1 - 8), 0,
			"[Q/E] TABS   [LEFT/RIGHT] SCROLL SOURCE   [ENTER] REFRESH   [ESC] CLOSE", 0xFF2896FFu);
		return;
	}

	max_r = mission_tab_row_count(s_mui.tab);
	for (i = 0; i < max_r; i++)
	{
		char lbl[64] = "", val[96] = "";
		short ry = (short)(py0 + 64 + i * 28);
		int sel = (i == s_mui.row);
		uint32_t col = sel ? 0xFFFFFFFFu : 0xFF2896FFu;

		if (s_mui.tab == OPENFORGE_MISSION_TAB_TRIGGERS)
		{
			struct openforge_trigger_entry const *tr = &s_mission.triggers[s_mui.sel_trig];
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "TRIGGER SLOT:"); snprintf(val, sizeof(val), "#%02d (%s)", s_mui.sel_trig, tr->active ? tr->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "PLACE TRIGGER VOLUME HERE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "PLACE KILL VOLUME HERE"); break;
			case 3: snprintf(lbl, sizeof(lbl), "CONDITION:"); snprintf(val, sizeof(val), "%s", tr->active ? s_cond_names[tr->cond_type % OF_COND_COUNT] : "-"); break;
			case 4: snprintf(lbl, sizeof(lbl), "ACTION 1:"); snprintf(val, sizeof(val), "%s", (tr->active && tr->actions[0].active) ? s_act_names[tr->actions[0].action_type % OF_ACT_COUNT] : "NONE"); break;
			case 5: snprintf(lbl, sizeof(lbl), "DELAY (SEC):"); snprintf(val, sizeof(val), "%.1fS", tr->delay_sec); break;
			case 6: snprintf(lbl, sizeof(lbl), "ENABLED:"); snprintf(val, sizeof(val), "%s", tr->enabled ? "YES" : "NO"); break;
			case 7: snprintf(lbl, sizeof(lbl), "CLEAR TRIGGER SLOT"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_AI)
		{
			struct openforge_ai_encounter_entry const *e = &s_mission.encounters[s_mui.sel_enc];
			static char const *const tm_names[5] = { "DEFAULT", "HUMAN", "COVENANT", "FLOOD", "SENTINEL" };
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "ENCOUNTER SLOT:"); snprintf(val, sizeof(val), "#%02d (%s)", s_mui.sel_enc, e->active ? e->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "ADD ENCOUNTER + SQUAD HERE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "ACTOR VARIANT:"); snprintf(val, sizeof(val), "%s", e->active ? e->squads[0].actor_tag_path : "(NONE)"); break;
			case 3: snprintf(lbl, sizeof(lbl), "TEAM:"); snprintf(val, sizeof(val), "%s", e->active ? tm_names[e->team_index % 5] : "-"); break;
			case 4: snprintf(lbl, sizeof(lbl), "SQUAD COUNT:"); snprintf(val, sizeof(val), "%d", e->active ? e->squads[0].max_count : 0); break;
			case 5: snprintf(lbl, sizeof(lbl), "ADD FIRING POSITION HERE"); break;
			case 6: snprintf(lbl, sizeof(lbl), "DELETE ENCOUNTER"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_CUTSCENES)
		{
			struct openforge_cam_point_entry const *cp = &s_mission.cam_points[s_mui.sel_cam];
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "CAMERA POINT:"); snprintf(val, sizeof(val), "#%02d (%s)", s_mui.sel_cam + 1, cp->active ? cp->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "CAPTURE CAMERA POINT HERE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "FIELD OF VIEW:"); snprintf(val, sizeof(val), "%.0f DEG", cp->active ? cp->fov : 70.0f); break;
			case 3: snprintf(lbl, sizeof(lbl), "FLIGHT TICKS:"); snprintf(val, sizeof(val), "%d (%.1fS)", cp->move_ticks, (float)cp->move_ticks / 30.0f); break;
			case 4: snprintf(lbl, sizeof(lbl), "VOICE CLIP:"); snprintf(val, sizeof(val), "%s", (cp->active && cp->audio_clip_idx >= 0 && openforge_audio_get(cp->audio_clip_idx)) ? openforge_audio_get(cp->audio_clip_idx)->name : "NONE"); break;
			case 5: snprintf(lbl, sizeof(lbl), "LAUNCH LOCAL [B] PREVIEW"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_DROPSHIPS)
		{
			struct openforge_dropship_route const *r = &s_mission.routes[s_mui.sel_route];
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "ROUTE SLOT:"); snprintf(val, sizeof(val), "#%02d (%s)", s_mui.sel_route, r->active ? r->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "ADD WAYPOINT HERE"); snprintf(val, sizeof(val), "%d WPs", r->waypoint_count); break;
			case 2: snprintf(lbl, sizeof(lbl), "VEHICLE TYPE:"); snprintf(val, sizeof(val), "%s", r->is_flying ? "FLYING DROPSHIP" : "GROUND VEHICLE"); break;
			case 3: snprintf(lbl, sizeof(lbl), "DELETE ON FINISH:"); snprintf(val, sizeof(val), "%s", r->delete_at_end ? "YES" : "NO"); break;
			case 4: snprintf(lbl, sizeof(lbl), "BIND SELECTED AI ENCOUNTER"); snprintf(val, sizeof(val), "%s", r->cargo_encounter[0] ? r->cargo_encounter : "NONE"); break;
			case 5: snprintf(lbl, sizeof(lbl), "CLEAR ROUTE"); break;
			}
		}
		else if (s_mui.tab == OPENFORGE_MISSION_TAB_AUDIO)
		{
			struct openforge_audio_clip const *ac = openforge_audio_get(s_mui.sel_audio);
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "AUDIO CLIP SLOT:"); snprintf(val, sizeof(val), "#%02d (%s)", s_mui.sel_audio, ac ? ac->name : "EMPTY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "IMPORT FROM audio_imports/"); break;
			case 2: snprintf(lbl, sizeof(lbl), "AUDITION CLIP (SDL3)"); snprintf(val, sizeof(val), ac ? "%.1fS / %uB ADPCM" : "-", ac ? (float)ac->duration_ms / 1000.0f : 0.0f, ac ? ac->adpcm_bytes : 0u); break;
			case 3: snprintf(lbl, sizeof(lbl), "LOOPING MUSIC ('lsnd'):"); snprintf(val, sizeof(val), "%s", (ac && ac->is_looping_music) ? "YES (MUSIC)" : "NO (VOICE/LIP-SYNC)"); break;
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
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "ACTIVE BSP SECTION:"); snprintf(val, sizeof(val), "%d/%d (%s)", cur + 1, tot, bnm); break;
			case 1: snprintf(lbl, sizeof(lbl), "SCRIPT MODE:"); snprintf(val, sizeof(val), "%s", s_mission.script_mode ? "REMIX (APPEND STOCK)" : "CLEAN SLATE"); break;
			case 2: snprintf(lbl, sizeof(lbl), "EXPORT SCENARIO TYPE:"); snprintf(val, sizeof(val), "%s", s_mission.scenario_type_override == 0 ? "SOLO / CO-OP" : (s_mission.scenario_type_override == 1 ? "MULTIPLAYER" : "KEEP BASE MAP")); break;
			case 3: snprintf(lbl, sizeof(lbl), "APPEND CUSTOM .HSC:"); snprintf(val, sizeof(val), "%s", s_mission.append_custom_hsc ? "ON" : "OFF"); break;
			case 4: snprintf(lbl, sizeof(lbl), "HALOSCRIPT NODES:"); snprintf(val, sizeof(val), "%ld / 19001", (long)openforge_hs_estimated_node_count()); break;
			}
		}

		openforge_ui_draw_row_bar(sel, (short)(px0 + 16), ry, (short)(px1 - 16), (short)(ry + 24));
		openforge_ui_draw_str_box(1, font_index, (short)(px0 + 24), (short)(ry + 2), (short)(px0 + 300), (short)(ry + 24), 0, lbl, col);
		if (val[0])
		{
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 290), (short)(ry + 3), (short)(px1 - 24), (short)(ry + 24), 1, val, col);
		}
	}

	snprintf(buf, sizeof(buf), "[Q/E] TABS   [UP/DOWN] ROW   [LEFT/RIGHT] ADJUST   [ENTER] ACT   [ESC] CLOSE");
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py1 - 28), (short)(px1 - 16), (short)(py1 - 8), 0, buf, 0xFF2896FFu);
}

/* ---------- .ofproj Persistence */

void openforge_mission_write_ofproj(FILE *f)
{
	int i, j;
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
		fprintf(f, "DROPSHIP|%s|%s|%s|%s|%s|%d|%d|%d\n",
			r->name, r->vehicle_object_name, r->seat_name, r->cargo_encounter, r->cargo_squad,
			r->is_flying, r->delete_at_end, r->waypoint_count);
		for (j = 0; j < r->waypoint_count; j++)
		{
			fprintf(f, "DROPSHIP_WP|%d|%.3f|%.3f|%.3f|%.2f|%.2f|%d\n",
				i, r->waypoints[j].pos[0], r->waypoints[j].pos[1], r->waypoints[j].pos[2],
				r->waypoints[j].speed, r->waypoints[j].hover_seconds, r->waypoints[j].unload_here);
		}
	}
	openforge_audio_write_ofproj(f);
}

int openforge_mission_parse_ofproj_line(char const *line)
{
	if (!line) return 0;
	ensure_mission_init();
	if (openforge_audio_parse_ofproj_line(line))
		return 1;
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
	float const pos[3])
{
	uint32_t on_cnt, on_va, on_foff;
	uint32_t vp_cnt, vp_va, vp_foff;
	uint32_t veh_cnt, veh_eo, eo;
	int16_t pal_idx = 0;
	uint32_t i;
	int existing_empty_name_idx = -1;

	if (!out || !out->data || !obj_name || !obj_name[0])
		return;

	on_cnt = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x00u);
	on_va  = m_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
	if (on_cnt > 0 && on_va >= OF_CE_TAG_BASE)
	{
		on_foff = tag_data_offset + (on_va - OF_CE_TAG_BASE);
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
				if (strstr(tpath, "pelican") || strstr(tpath, "c_dropship") || strstr(tpath, "dropship"))
				{
					pal_idx = (int16_t)i;
					break;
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
		if (!r->active || r->waypoint_count < 2) continue;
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
			of_mission_ensure_named_vehicle(out, tag_data_offset, scnr_foff, r->vehicle_object_name, r->waypoints[0].pos);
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

	/* 7. Bake AI Encounters + Squads + Starting Locations + Firing Positions */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &s_mission.encounters[i];
		uint32_t enc_foff, sq_arr = 0, fp_arr = 0;
		int sq_cnt = 0, fp_cnt = 0;
		int32_t pal_indices[OPENFORGE_MAX_SQUADS_PER_ENC];
		if (!e->active) continue;
		has_any_mission = 1;

		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			pal_indices[j] = -1;
			if (!e->squads[j].active) continue;
			sq_cnt++;
			if (e->squads[j].actor_tag_path[0])
			{
				int32_t actv_idx = openforge_cb_import_donor_tag(
					out, tag_data_offset, scnr_off,
					'actv', e->squads[j].actor_tag_path,
					e->squads[j].actor_source_map[0] ? e->squads[j].actor_source_map : NULL);
				if (actv_idx >= 0)
				{
					pal_indices[j] = openforge_cb_ensure_palette(
						out, tag_data_offset, scnr_foff,
						(uint32_t)offsetof(struct scenario, ai_actor_palette),
						actv_idx);
				}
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
					uint32_t so = sq_arr + (uint32_t)sw * 0xE8u;
					int st_cnt = 0;
					if (!sq->active) continue;
					snprintf((char *)(out->data + so), 32, "%s", sq->name);
					m_w16(out->data + so + 0x20u, (uint16_t)(int16_t)pal_indices[j]);
					m_w16(out->data + so + 0x22u, 0xFFFFu); /* platoon NONE */
					m_w16(out->data + so + 0x24u, (uint16_t)sq->initial_state);
					m_w16(out->data + so + 0x26u, (uint16_t)sq->default_state);
					m_w16(out->data + so + 0x4Eu, 0xFFFFu); /* maneuver_squad NONE */
					m_w16(out->data + so + 0x7Cu, (uint16_t)(sq->min_count > 0 ? sq->min_count : 1));
					m_w16(out->data + so + 0x7Eu, (uint16_t)(sq->max_count > 0 ? sq->max_count : 1));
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
								out->data[lo + 0x12u] = 0xFFu; /* noncombat_sequence_id NONE */
								m_w16(out->data + lo + 0x14u, (uint16_t)sq->default_state);
								m_w16(out->data + lo + 0x16u, (uint16_t)sq->initial_state);
								m_w16(out->data + lo + 0x18u, (uint16_t)(int16_t)pal_indices[j]);
								m_w16(out->data + lo + 0x1Au, (uint16_t)(int16_t)sl->command_list_idx);
								slw++;
							}
						}
					}
					sw++;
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
