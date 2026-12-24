/*
 * OPENFORGE_EVENTS.C
 *
 * Guided Event Marker Registry, Auto-Sanitized Naming, Default Welded Kits,
 * [C] Copy Child Inheritance, 3D Wireframes / Tethers / Labels, Edge Picking,
 * and .ofproj / .txt Sidecar Persistence.
 */

#include "cseries.h"
#include "math/real_math.h"
#include "camera/observer.h"
#include "render/render.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_mission.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern boolean render_camera_world_to_screen(
	const struct render_camera *camera,
	const struct render_frustum *frustum,
	const real_point3d *world_point,
	real_point2d *screen_point);

struct of_events_registry
{
	struct of_event_def events[OPENFORGE_MAX_EVENTS];
	struct of_event_child children[OPENFORGE_MAX_EVENT_CHILDREN];
	int spawning_kit_guard;
	int deleting_guard;
	int moving_guard;
	int16_t pending_load_event_idx;
	int16_t last_loaded_child_idx;
};

FORGE_HEAP_STATIC(struct of_events_registry, s_ev_reg)
#define REG (FORGE_HEAP(s_ev_reg))

static of_event_tag_resolve_fn s_ev_tag_resolver = NULL;

/* ---------- Lookup Tables */

static char const *const s_ev_type_names[OF_EV_TYPE_COUNT] = {
	"TRIGGER ZONE",
	"AI ENCOUNTER",
	"FIREFIGHT WAVE",
	"DROPSHIP",
	"DOOR / SWITCH",
	"OBJECTIVE / NAV",
	"CUTSCENE / FLOW",
	"ITEM / VEHICLE",
	"AUDIO / FX"
};

static char const *const s_ev_type_prefixes[OF_EV_TYPE_COUNT] = {
	"trig",
	"enc",
	"wave",
	"drop",
	"door",
	"obj",
	"cut",
	"item",
	"fx"
};

static char const *const s_ev_type_badges[OF_EV_TYPE_COUNT] = {
	"TRG",
	"AI",
	"FF",
	"SHP",
	"DOR",
	"OBJ",
	"CUT",
	"ITM",
	"SFX"
};

static char const *const s_child_role_names[OF_EVC_ROLE_COUNT] = {
	"TRIGGER ZONE",
	"ENEMY SPAWN",
	"SQUAD B SPAWN",
	"FIRING POS",
	"WAYPOINT",
	"DROP / UNLOAD",
	"CAMERA POINT",
	"NAV FLAG",
	"TARGET OBJECT",
	"TELEPORT DEST"
};

static char const *const s_child_role_tags[OF_EVC_ROLE_COUNT] = {
	"events\\child_trigger_box",
	"events\\child_enemy_spawn",
	"events\\child_squad_b_spawn",
	"events\\child_firing_pos",
	"events\\child_patrol_waypoint",
	"events\\child_dropship_stop",
	"events\\child_camera_point",
	"events\\child_nav_flag",
	"events\\child_target_object",
	"events\\child_teleport_dest"
};

static char const *const s_squad_preset_names[OF_EV_AI_SQUAD_COUNT] = {
	"ELITE + GRUNTS",
	"GRUNTS",
	"JACKALS",
	"HUNTERS",
	"FLOOD FORMS",
	"MARINES (ALLY)",
	"SENTINELS",
	"MIXED COVENANT"
};

static char const *const s_ff_pattern_names[OF_EV_FF_PATTERN_COUNT] = {
	"COVENANT ASSAULT",
	"FLOOD SWARM",
	"MIXED ELITE FORCE",
	"BOSS / HUNTER DROP"
};

static char const *const s_spawn_preset_names[OF_EV_SPAWN_PRESET_COUNT] = {
	"WARTHOG",
	"GHOST",
	"BANSHEE",
	"SCORPION",
	"WEAPONS CACHE",
	"HEALTH & SHIELD"
};

char const *openforge_event_type_name(int type)
{
	if (type >= 0 && type < OF_EV_TYPE_COUNT)
		return s_ev_type_names[type];
	return "EVENT";
}

char const *openforge_event_child_role_name(int role)
{
	if (role >= 0 && role < OF_EVC_ROLE_COUNT)
		return s_child_role_names[role];
	return "POINT";
}

char const *openforge_event_squad_preset_name(int preset)
{
	if (preset >= 0 && preset < OF_EV_AI_SQUAD_COUNT)
		return s_squad_preset_names[preset];
	return "ELITE + GRUNTS";
}

char const *openforge_event_ff_pattern_name(int pattern)
{
	if (pattern >= 0 && pattern < OF_EV_FF_PATTERN_COUNT)
		return s_ff_pattern_names[pattern];
	return "COVENANT ASSAULT";
}

char const *openforge_event_spawn_preset_name(int preset)
{
	if (preset >= 0 && preset < OF_EV_SPAWN_PRESET_COUNT)
		return s_spawn_preset_names[preset];
	return "WARTHOG";
}

static char const *const s_recipe_names[OF_EV_RECIPE_COUNT] = {
	"PELICAN + WARTHOG",
	"HOLDOUT DEFENSE",
	"SWITCH BREACH",
	"BOSS ARENA"
};

char const *openforge_event_recipe_name(int recipe_id)
{
	if (recipe_id >= 0 && recipe_id < OF_EV_RECIPE_COUNT)
		return s_recipe_names[recipe_id];
	return "RECIPE";
}

static int role_from_tag_path(char const *tag_path)
{
	int r;
	if (!tag_path)
		return OF_EVC_ENEMY_SPAWN;
	for (r = 0; r < OF_EVC_ROLE_COUNT; r++)
	{
		if (_stricmp(tag_path, s_child_role_tags[r]) == 0)
			return r;
	}
	return OF_EVC_ENEMY_SPAWN;
}

static void rotate_xy(float lx, float ly, float yaw_rad, float *ox, float *oy)
{
	float c = (float)cosine((double)yaw_rad);
	float s = (float)sine((double)yaw_rad);
	*ox = lx * c - ly * s;
	*oy = lx * s + ly * c;
}

/* ---------- Registry Accessors */

void openforge_events_reset(void)
{
	memset(&REG, 0, sizeof(REG));
	REG.pending_load_event_idx = -1;
	REG.last_loaded_child_idx = -1;
}

void openforge_events_set_tag_resolver(of_event_tag_resolve_fn fn)
{
	s_ev_tag_resolver = fn;
}

of_event_tag_resolve_fn openforge_events_get_tag_resolver(void)
{
	return s_ev_tag_resolver;
}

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
	int *out_source_kind)
{
	if (out_tag_path && out_tag_sz > 0)
		out_tag_path[0] = '\0';
	if (out_source_map && out_map_sz > 0)
		out_source_map[0] = '\0';
	if (out_source_kind)
		*out_source_kind = OF_EV_TAG_SRC_NONE;
	if (!s_ev_tag_resolver)
		return 0;
	return s_ev_tag_resolver(
		group_tag,
		candidates, candidate_count,
		keywords, keyword_count,
		out_tag_path, out_tag_sz,
		out_source_map, out_map_sz,
		out_source_kind);
}

int openforge_events_count(void)
{
	int i, n = 0;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (REG.events[i].used)
			n++;
	}
	return n;
}

int openforge_events_child_count(void)
{
	int i, n = 0;
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (REG.children[i].used)
			n++;
	}
	return n;
}

struct of_event_def *openforge_events_get_mut(int event_idx)
{
	if (event_idx < 0 || event_idx >= OPENFORGE_MAX_EVENTS || !REG.events[event_idx].used)
		return NULL;
	return &REG.events[event_idx];
}

struct of_event_def const *openforge_events_get(int event_idx)
{
	if (event_idx < 0 || event_idx >= OPENFORGE_MAX_EVENTS || !REG.events[event_idx].used)
		return NULL;
	return &REG.events[event_idx];
}

struct of_event_child *openforge_events_child_mut(int child_idx)
{
	if (child_idx < 0 || child_idx >= OPENFORGE_MAX_EVENT_CHILDREN || !REG.children[child_idx].used)
		return NULL;
	return &REG.children[child_idx];
}

struct of_event_child const *openforge_events_child(int child_idx)
{
	if (child_idx < 0 || child_idx >= OPENFORGE_MAX_EVENT_CHILDREN || !REG.children[child_idx].used)
		return NULL;
	return &REG.children[child_idx];
}

int openforge_events_find_by_live(int32_t live_idx, int *out_is_core, int *out_idx)
{
	int i;
	if (live_idx < 0 || live_idx >= FORGE_MAX_LIVE_INSTANCES)
		return 0;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (REG.events[i].used && REG.events[i].core_live_idx == live_idx)
		{
			if (out_is_core) *out_is_core = 1;
			if (out_idx) *out_idx = i;
			return 1;
		}
	}
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (REG.children[i].used && REG.children[i].live_idx == live_idx)
		{
			if (out_is_core) *out_is_core = 0;
			if (out_idx) *out_idx = i;
			return 1;
		}
	}
	return 0;
}

int openforge_events_find_by_name(char const *name)
{
	int i;
	if (!name || !name[0])
		return -1;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (REG.events[i].used && _stricmp(REG.events[i].name, name) == 0)
			return i;
	}
	return -1;
}

int openforge_events_count_children(int event_idx, int role_filter)
{
	int i, n = 0;
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (!REG.children[i].used || REG.children[i].event_idx != event_idx)
			continue;
		if (role_filter < 0 || (int)REG.children[i].role == role_filter)
			n++;
	}
	return n;
}

/* ---------- Auto-Sanitized Unique Names */

void openforge_events_sanitize_name(char const *in_name, char *out_name, size_t out_sz)
{
	char tmp[OPENFORGE_EVENT_NAME_MAX];
	size_t i, o = 0;
	int prev_us = 0;

	if (!out_name || out_sz == 0)
		return;
	tmp[0] = '\0';
	if (in_name)
	{
		for (i = 0; in_name[i] && o + 1 < sizeof(tmp) && o + 1 < out_sz; i++)
		{
			unsigned char ch = (unsigned char)in_name[i];
			if (isalpha(ch))
			{
				tmp[o++] = (char)tolower(ch);
				prev_us = 0;
			}
			else if (isdigit(ch))
			{
				if (o == 0)
				{
					tmp[o++] = 'e';
					if (o + 1 < sizeof(tmp))
						tmp[o++] = 'v';
					if (o + 1 < sizeof(tmp))
						tmp[o++] = '_';
				}
				if (o + 1 < sizeof(tmp) && o + 1 < out_sz)
					tmp[o++] = (char)ch;
				prev_us = 0;
			}
			else if ((ch == '_' || ch == '-' || ch == ' ') && o > 0 && !prev_us)
			{
				tmp[o++] = '_';
				prev_us = 1;
			}
		}
	}
	while (o > 0 && tmp[o - 1] == '_')
		o--;
	if (o == 0)
	{
		snprintf(tmp, sizeof(tmp), "ev");
		o = strlen(tmp);
	}
	/* Reserve 6 chars for script/encounter suffixes within CE 31-char limit */
	if (o > 18)
		o = 18;
	tmp[o] = '\0';
	snprintf(out_name, out_sz, "%s", tmp);
}

void openforge_events_make_unique_name(int exclude_ev, char const *base, char *out_name, size_t out_sz)
{
	char clean[OPENFORGE_EVENT_NAME_MAX];
	char stem[OPENFORGE_EVENT_NAME_MAX];
	char cand[OPENFORGE_EVENT_NAME_MAX];
	size_t clen;
	int suffix, dup = 0, i;

	openforge_events_sanitize_name(base, clean, sizeof(clean));
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (i == exclude_ev || !REG.events[i].used)
			continue;
		if (_stricmp(REG.events[i].name, clean) == 0)
		{
			dup = 1;
			break;
		}
	}
	if (!dup)
	{
		snprintf(out_name, out_sz, "%s", clean);
		return;
	}

	snprintf(stem, sizeof(stem), "%s", clean);
	clen = strlen(stem);
	if (clen > 3 && stem[clen - 3] == '_' &&
		isdigit((unsigned char)stem[clen - 2]) &&
		isdigit((unsigned char)stem[clen - 1]))
	{
		stem[clen - 3] = '\0';
	}
	if (strlen(stem) > 14)
		stem[14] = '\0';

	for (suffix = 2; suffix < 999; suffix++)
	{
		snprintf(cand, sizeof(cand), "%s_%02d", stem, suffix);
		dup = 0;
		for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
		{
			if (i == exclude_ev || !REG.events[i].used)
				continue;
			if (_stricmp(REG.events[i].name, cand) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (!dup)
		{
			snprintf(out_name, out_sz, "%s", cand);
			return;
		}
	}
	snprintf(out_name, out_sz, "ev_%d", exclude_ev >= 0 ? exclude_ev + 1 : 99);
}

static void init_event_defaults(struct of_event_def *ev, int event_idx, int type, float const pos[3], float yaw)
{
	char base_buf[OPENFORGE_EVENT_NAME_MAX];
	memset(ev, 0, sizeof(*ev));
	ev->used = 1;
	ev->type = (uint8_t)((type >= 0 && type < OF_EV_TYPE_COUNT) ? type : OF_EV_TRIGGER_ZONE);
	ev->welded_kit = 1;
	ev->enabled = 1;
	ev->core_live_idx = -1;
	ev->pos[0] = pos[0];
	ev->pos[1] = pos[1];
	ev->pos[2] = pos[2];
	ev->yaw = yaw;
	ev->chain_next_event = -1;

	snprintf(base_buf, sizeof(base_buf), "%s_01", s_ev_type_prefixes[ev->type]);
	openforge_events_make_unique_name(event_idx, base_buf, ev->name, sizeof(ev->name));

	ev->trig_mode = OF_EV_TRIG_ONCE;
	ev->trig_who = OF_EV_TRIG_WHO_ANY;
	ev->trig_action = (ev->type == OF_EV_TRIGGER_ZONE) ? OF_EV_ACT_MUSIC_MSG : OF_EV_ACT_SPAWN_AI;
	ev->delay_sec = 0;
	snprintf(ev->message, sizeof(ev->message), "EVENT ACTIVATED");

	ev->squad_preset = (ev->type == OF_EV_FIREFIGHT_WAVE) ? OF_EV_FF_PATTERN_COVN : OF_EV_AI_SQUAD_COVN_ELITE;
	ev->squad_b_preset = OF_EV_AI_SQUAD_GRUNTS;
	ev->spawn_count = 3;
	ev->behavior = OF_EV_AI_BEHAVIOR_ATTACK;
	ev->team_mode = 0;
	ev->start_trigger = (ev->type == OF_EV_FIREFIGHT_WAVE) ? 1 : 0;
	ev->on_complete = OF_EV_ONCOMP_NONE;
	ev->max_waves = (ev->type == OF_EV_FIREFIGHT_WAVE) ? 3 : 1;
	ev->wave_delay_sec = 6;

	ev->ship_kind = OF_EV_SHIP_PELICAN;
	ev->ship_unload_wait_sec = 5;

	ev->door_action = OF_EV_DOOR_OPEN;
	ev->door_require_clear = 0;
	ev->linked_object_live_idx = -1;

	ev->obj_kind = OF_EV_OBJ_KIND_OBJECTIVE;
	ev->nav_icon = OF_EV_NAV_ICON_DEFAULT;
	ev->show_objective_hud = 1;
	ev->obj_slot = 0;

	ev->flow_kind = OF_EV_FLOW_CHECKPOINT;
	ev->bsp_index = 0;
	ev->fade_ticks = 30;
	ev->skippable = 1;

	ev->spawn_preset = OF_EV_SPAWN_WARTHOG;
	ev->spawn_trigger = 1;
	ev->respawn_sec = 0;

	ev->chain_extra[0] = -1;
	ev->chain_extra[1] = -1;
	ev->audio_fx_kind = OF_EV_AFX_MUSIC_START;
	ev->shake_preset = OF_EV_SHAKE_MEDIUM;
	ev->afx_repeat = 0;
}

static void delete_child_slot(int child_idx, int delete_live)
{
	struct of_event_child *c;
	int32_t li;
	if (child_idx < 0 || child_idx >= OPENFORGE_MAX_EVENT_CHILDREN || !REG.children[child_idx].used)
		return;
	c = &REG.children[child_idx];
	li = c->live_idx;
	memset(c, 0, sizeof(*c));
	if (delete_live && li >= 0 && li < g_forge.live_instance_count && g_forge.live_instances[li].active)
	{
		REG.deleting_guard++;
		forge_3d_delete_instance(li, 0);
		REG.deleting_guard--;
	}
}

int openforge_event_add_child(int event_idx, int role, float const pos[3], float yaw, float const half_ext[3], int sync_live)
{
	int slot = -1, i;
	struct of_event_child *c;
	uint16_t order_idx = 0;

	if (event_idx < 0 || event_idx >= OPENFORGE_MAX_EVENTS || !REG.events[event_idx].used)
		return -1;
	if (role < 0 || role >= OF_EVC_ROLE_COUNT)
		role = OF_EVC_ENEMY_SPAWN;

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (!REG.children[i].used)
		{
			if (slot < 0)
				slot = i;
		}
		else if (REG.children[i].event_idx == event_idx && (int)REG.children[i].role == role)
		{
			if (REG.children[i].order_index >= order_idx)
				order_idx = (uint16_t)(REG.children[i].order_index + 1);
		}
	}
	if (slot < 0)
		return -1;

	c = &REG.children[slot];
	memset(c, 0, sizeof(*c));
	c->used = 1;
	c->role = (uint8_t)role;
	c->override_mode = 0;
	c->event_idx = event_idx;
	c->live_idx = -1;
	c->pos[0] = pos[0];
	c->pos[1] = pos[1];
	c->pos[2] = pos[2];
	c->yaw = yaw;
	if (half_ext)
	{
		c->half_extents[0] = half_ext[0];
		c->half_extents[1] = half_ext[1];
		c->half_extents[2] = half_ext[2];
	}
	else
	{
		c->half_extents[0] = 3.5f;
		c->half_extents[1] = 3.5f;
		c->half_extents[2] = 2.5f;
	}
	c->custom_squad_preset = REG.events[event_idx].squad_preset;
	c->custom_count = REG.events[event_idx].spawn_count;
	c->custom_team = 2; /* INHERIT */
	c->custom_item_preset = REG.events[event_idx].spawn_preset;
	c->order_index = order_idx;
	c->fov_deg = 70.0f;
	c->hold_ticks = 90;

	if (sync_live)
	{
		int32_t li;
		REG.spawning_kit_guard++;
		li = forge_3d_spawn_object_at(
			FORGE_GROUP_EVENT_CHILD,
			s_child_role_tags[role],
			1,
			pos[0], pos[1], pos[2],
			yaw, 0.0f, 0.0f,
			(int16_t)event_idx,
			0);
		REG.spawning_kit_guard--;
		if (li >= 0)
		{
			c->live_idx = li;
			g_forge.live_instances[li].edit_entry_index = slot;
		}
		else
		{
			memset(c, 0, sizeof(*c));
			return -1;
		}
	}
	return slot;
}

static void add_kit_offset_child(int event_idx, int role, float lx, float ly, float lz, float yaw_off, float const half_ext[3])
{
	struct of_event_def const *ev = &REG.events[event_idx];
	float rx, ry, wpos[3];
	rotate_xy(lx, ly, ev->yaw, &rx, &ry);
	wpos[0] = ev->pos[0] + rx;
	wpos[1] = ev->pos[1] + ry;
	wpos[2] = ev->pos[2] + lz;
	openforge_event_add_child(event_idx, role, wpos, ev->yaw + yaw_off, half_ext, 1);
}

void openforge_event_rebuild_default_kit(int event_idx)
{
	struct of_event_def const *ev;
	float trig_large[3]  = { 5.0f, 5.0f, 3.0f };
	float trig_med[3]    = { 4.0f, 4.0f, 2.5f };
	float trig_small[3]  = { 2.5f, 2.5f, 2.0f };
	int i;

	if (event_idx < 0 || event_idx >= OPENFORGE_MAX_EVENTS || !REG.events[event_idx].used)
		return;

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (REG.children[i].used && REG.children[i].event_idx == event_idx)
			delete_child_slot(i, 1);
	}

	ev = &REG.events[event_idx];
	switch (ev->type)
	{
	case OF_EV_TRIGGER_ZONE:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_med);
		add_kit_offset_child(event_idx, OF_EVC_TELEPORT_DEST, 6.0f, 0.0f, 0.0f, 0.0f, NULL);
		break;
	case OF_EV_AI_ENCOUNTER:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_large);
		add_kit_offset_child(event_idx, OF_EVC_ENEMY_SPAWN, 4.5f, 0.0f, 0.0f, (float)M_PI, NULL);
		add_kit_offset_child(event_idx, OF_EVC_FIRING_POS, 1.5f, 2.5f, 0.0f, (float)M_PI, NULL);
		break;
	case OF_EV_FIREFIGHT_WAVE:
		add_kit_offset_child(event_idx, OF_EVC_ENEMY_SPAWN, -4.5f, 0.0f, 0.0f, 0.0f, NULL);
		add_kit_offset_child(event_idx, OF_EVC_SQUAD_B_SPAWN, 4.5f, 0.0f, 0.0f, (float)M_PI, NULL);
		add_kit_offset_child(event_idx, OF_EVC_FIRING_POS, 0.0f, 3.0f, 0.0f, 0.0f, NULL);
		add_kit_offset_child(event_idx, OF_EVC_PATROL_WAYPOINT, 0.0f, -3.0f, 0.0f, 0.0f, NULL);
		break;
	case OF_EV_DROPSHIP:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_large);
		add_kit_offset_child(event_idx, OF_EVC_PATROL_WAYPOINT, -8.0f, 0.0f, 8.0f, 0.0f, NULL);
		add_kit_offset_child(event_idx, OF_EVC_DROPSHIP_STOP, 0.0f, 0.0f, 3.5f, 0.0f, NULL);
		add_kit_offset_child(event_idx, OF_EVC_PATROL_WAYPOINT, 8.0f, 0.0f, 8.0f, 0.0f, NULL);
		break;
	case OF_EV_DOOR_SWITCH:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_small);
		add_kit_offset_child(event_idx, OF_EVC_TARGET_OBJECT, 2.5f, 0.0f, 0.0f, 0.0f, NULL);
		break;
	case OF_EV_OBJECTIVE_NAV:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_med);
		add_kit_offset_child(event_idx, OF_EVC_NAV_FLAG, 0.0f, 0.0f, 1.8f, 0.0f, NULL);
		break;
	case OF_EV_CUTSCENE_FLOW:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_med);
		add_kit_offset_child(event_idx, OF_EVC_CAMERA_POINT, -4.0f, -3.0f, 2.2f, 0.7f, NULL);
		add_kit_offset_child(event_idx, OF_EVC_CAMERA_POINT, 4.0f, 3.0f, 2.2f, -2.4f, NULL);
		break;
	case OF_EV_ITEM_VEHICLE:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_med);
		add_kit_offset_child(event_idx, OF_EVC_TARGET_OBJECT, 2.5f, 0.0f, 0.0f, 0.0f, NULL);
		break;
	case OF_EV_AUDIO_FX:
		add_kit_offset_child(event_idx, OF_EVC_TRIGGER_BOX, 0.0f, 0.0f, 0.5f, 0.0f, trig_med);
		add_kit_offset_child(event_idx, OF_EVC_NAV_FLAG, 0.0f, 0.0f, 1.2f, 0.0f, NULL);
		break;
	default:
		break;
	}
}

static int spawn_recipe_ev(
	int type,
	float const origin[3],
	float lx,
	float ly,
	float lz,
	float yaw)
{
	float rx, ry, wx, wy, wz;
	int32_t li;
	int ev_idx;
	struct of_event_def *ev;
	char nb[OPENFORGE_EVENT_NAME_MAX];

	rotate_xy(lx, ly, yaw, &rx, &ry);
	wx = origin[0] + rx;
	wy = origin[1] + ry;
	wz = origin[2] + lz;

	li = forge_3d_spawn_object_at(
		FORGE_GROUP_EVENT,
		FORGE_EVENT_MARKER_PATH,
		1,
		wx, wy, wz,
		yaw, 0.0f, 0.0f,
		0,
		0);
	if (li < 0 || li >= g_forge.live_instance_count)
		return -1;
	ev_idx = g_forge.live_instances[li].edit_entry_index;
	ev = openforge_events_get_mut(ev_idx);
	if (!ev)
		return -1;
	ev->type = (uint8_t)type;
	snprintf(nb, sizeof(nb), "%s01", s_ev_type_prefixes[type % OF_EV_TYPE_COUNT]);
	openforge_events_make_unique_name(ev_idx, nb, ev->name, sizeof(ev->name));
	openforge_event_rebuild_default_kit(ev_idx);
	return ev_idx;
}

int openforge_events_spawn_recipe(int recipe_id, float const origin[3], float yaw, int ctx_mode)
{
	float zero[3] = { 0.0f, 0.0f, 0.0f };
	float const *orig = origin ? origin : zero;
	int e0 = -1, e1 = -1, e2 = -1, e3 = -1, e4 = -1;
	struct of_event_def *d0, *d1, *d2, *d3, *d4;
	int spawned = 0;

	switch (recipe_id)
	{
	case OF_EV_RECIPE_PELICAN_WARTHOG:
		e0 = spawn_recipe_ev(OF_EV_DROPSHIP, orig, 0.0f, 0.0f, 0.0f, yaw);
		e1 = spawn_recipe_ev(OF_EV_AI_ENCOUNTER, orig, 14.0f, 0.0f, 0.0f, yaw);
		e2 = spawn_recipe_ev(OF_EV_OBJECTIVE_NAV, orig, 14.0f, 0.0f, 0.0f, yaw);
		d0 = openforge_events_get_mut(e0);
		d1 = openforge_events_get_mut(e1);
		d2 = openforge_events_get_mut(e2);
		if (d0)
		{
			d0->ship_kind = OF_EV_SHIP_PELICAN;
			d0->ship_seat_mode = OF_EV_SHIP_SEAT_VEHICLE_DROP;
			d0->start_trigger = 0;
			d0->on_complete = OF_EV_ONCOMP_CHAIN_NEXT;
			d0->chain_next_event = (int16_t)e1;
			d0->chain_extra[0] = (int16_t)e2;
			spawned++;
		}
		if (d1)
		{
			d1->start_trigger = 2;
			d1->diff_scaling = 1;
			spawned++;
		}
		if (d2)
		{
			d2->obj_kind = OF_EV_OBJ_KIND_NAV_ONLY;
			d2->nav_icon = OF_EV_NAV_ICON_ATTACK;
			spawned++;
		}
		break;

	case OF_EV_RECIPE_HOLDOUT_DEFENSE:
		e0 = spawn_recipe_ev(OF_EV_TRIGGER_ZONE, orig, 0.0f, 0.0f, 0.0f, yaw);
		e1 = spawn_recipe_ev(OF_EV_AUDIO_FX, orig, 2.0f, 3.0f, 0.0f, yaw);
		e2 = spawn_recipe_ev(OF_EV_AI_ENCOUNTER, orig, 12.0f, 0.0f, 0.0f, yaw);
		e3 = spawn_recipe_ev(OF_EV_AUDIO_FX, orig, 14.0f, 3.0f, 0.0f, yaw);
		if (ctx_mode != OF_EV_CTX_MP)
			e4 = spawn_recipe_ev(OF_EV_CUTSCENE_FLOW, orig, 16.0f, 0.0f, 0.0f, yaw);
		d0 = openforge_events_get_mut(e0);
		d1 = openforge_events_get_mut(e1);
		d2 = openforge_events_get_mut(e2);
		d3 = openforge_events_get_mut(e3);
		d4 = openforge_events_get_mut(e4);
		if (d0)
		{
			d0->trig_mode = OF_EV_TRIG_ONCE;
			d0->trig_action = OF_EV_ACT_NEXT_EV;
			d0->chain_next_event = (int16_t)e2;
			d0->chain_extra[0] = (int16_t)e1;
			spawned++;
		}
		if (d1)
		{
			d1->audio_fx_kind = OF_EV_AFX_MUSIC_START;
			d1->start_trigger = 2;
			spawned++;
		}
		if (d2)
		{
			d2->max_waves = 3;
			d2->wave_delay_sec = 8;
			d2->diff_scaling = 1;
			d2->start_trigger = 2;
			d2->on_complete = OF_EV_ONCOMP_CHAIN_NEXT;
			d2->chain_next_event = (int16_t)e3;
			if (e4 >= 0) d2->chain_extra[0] = (int16_t)e4;
			spawned++;
		}
		if (d3)
		{
			d3->audio_fx_kind = OF_EV_AFX_MUSIC_STOP;
			d3->start_trigger = 2;
			spawned++;
		}
		if (d4)
		{
			d4->flow_kind = OF_EV_FLOW_CHECKPOINT;
			spawned++;
		}
		break;

	case OF_EV_RECIPE_SWITCH_BREACH:
		e0 = spawn_recipe_ev(OF_EV_DOOR_SWITCH, orig, 0.0f, 0.0f, 0.0f, yaw);
		e1 = spawn_recipe_ev(OF_EV_AUDIO_FX, orig, 2.0f, 2.0f, 0.0f, yaw);
		e2 = spawn_recipe_ev(OF_EV_AI_ENCOUNTER, orig, 10.0f, 0.0f, 0.0f, yaw);
		d0 = openforge_events_get_mut(e0);
		d1 = openforge_events_get_mut(e1);
		d2 = openforge_events_get_mut(e2);
		if (d0)
		{
			d0->door_action = OF_EV_DOOR_UNLOCK_POWER;
			d0->door_trigger_mode = OF_EV_DOOR_TRIG_SWITCH;
			d0->chain_next_event = (int16_t)e2;
			d0->chain_extra[0] = (int16_t)e1;
			spawned++;
		}
		if (d1)
		{
			d1->audio_fx_kind = OF_EV_AFX_CAMERA_SHAKE;
			d1->shake_preset = OF_EV_SHAKE_MEDIUM;
			d1->start_trigger = 2;
			spawned++;
		}
		if (d2)
		{
			d2->behavior = OF_EV_AI_BEHAVIOR_AMBUSH;
			d2->start_trigger = 2;
			d2->diff_scaling = 1;
			spawned++;
		}
		break;

	case OF_EV_RECIPE_BOSS_ARENA:
	default:
		e0 = spawn_recipe_ev(OF_EV_TRIGGER_ZONE, orig, 0.0f, 0.0f, 0.0f, yaw);
		e1 = spawn_recipe_ev(OF_EV_DOOR_SWITCH, orig, -3.0f, 0.0f, 0.0f, yaw);
		e2 = spawn_recipe_ev(OF_EV_AUDIO_FX, orig, 2.0f, 4.0f, 0.0f, yaw);
		e3 = spawn_recipe_ev(OF_EV_AI_ENCOUNTER, orig, 12.0f, 0.0f, 0.0f, yaw);
		e4 = spawn_recipe_ev(OF_EV_AUDIO_FX, orig, 14.0f, 4.0f, 0.0f, yaw);
		d0 = openforge_events_get_mut(e0);
		d1 = openforge_events_get_mut(e1);
		d2 = openforge_events_get_mut(e2);
		d3 = openforge_events_get_mut(e3);
		d4 = openforge_events_get_mut(e4);
		if (d0)
		{
			d0->trig_mode = OF_EV_TRIG_ONCE;
			d0->trig_action = OF_EV_ACT_NEXT_EV;
			d0->chain_next_event = (int16_t)e3;
			d0->chain_extra[0] = (int16_t)e2;
			d0->chain_extra[1] = (int16_t)e1;
			spawned++;
		}
		if (d1)
		{
			d1->door_action = OF_EV_DOOR_LOCK;
			d1->door_trigger_mode = OF_EV_DOOR_TRIG_ZONE;
			spawned++;
		}
		if (d2)
		{
			d2->audio_fx_kind = OF_EV_AFX_MUSIC_START;
			d2->start_trigger = 2;
			spawned++;
		}
		if (d3)
		{
			d3->squad_preset = OF_EV_AI_SQUAD_HUNTERS;
			d3->spawn_count = 2;
			d3->diff_scaling = 1;
			d3->start_trigger = 2;
			d3->on_complete = OF_EV_ONCOMP_DOOR_OPEN;
			d3->chain_extra[0] = (int16_t)e4;
			spawned++;
		}
		if (d4)
		{
			d4->audio_fx_kind = OF_EV_AFX_MUSIC_STOP;
			d4->start_trigger = 2;
			spawned++;
		}
		break;
	}
	return spawned;
}

int openforge_event_spawned(int32_t live_idx, char const *tag_path)
{
	struct forge_live_instance *inst;
	int slot = -1, i;
	float pos[3];

	if (live_idx < 0 || live_idx >= FORGE_MAX_LIVE_INSTANCES)
		return -1;
	inst = &g_forge.live_instances[live_idx];

	if (inst->group_tag == FORGE_GROUP_EVENT_CHILD)
	{
		if (REG.spawning_kit_guard > 0)
			return -1;
		return role_from_tag_path(tag_path);
	}
	if (inst->group_tag != FORGE_GROUP_EVENT)
		return -1;

	/* Re-use any pending slot queued by file loader if valid */
	if (REG.pending_load_event_idx >= 0 && REG.pending_load_event_idx < OPENFORGE_MAX_EVENTS &&
		REG.events[REG.pending_load_event_idx].used &&
		REG.events[REG.pending_load_event_idx].core_live_idx < 0)
	{
		slot = REG.pending_load_event_idx;
		REG.events[slot].core_live_idx = live_idx;
		inst->edit_entry_index = slot;
		REG.pending_load_event_idx = -1;
		return slot;
	}

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (!REG.events[i].used)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
	{
		forge_set_status("Event Limit Reached (%d)!", OPENFORGE_MAX_EVENTS);
		return -1;
	}

	pos[0] = inst->x;
	pos[1] = inst->y;
	pos[2] = inst->z;
	init_event_defaults(&REG.events[slot], slot, OF_EV_AI_ENCOUNTER, pos, inst->yaw);
	REG.events[slot].core_live_idx = live_idx;
	inst->edit_entry_index = slot;

	if (REG.spawning_kit_guard == 0)
		openforge_event_rebuild_default_kit(slot);
	return slot;
}

int openforge_event_core_copied(int32_t src_live_idx, int32_t new_live_idx)
{
	int is_core = 0, src_ev = -1, dst_ev = -1;
	struct of_event_def const *src;
	struct of_event_def *dst;
	char new_name[OPENFORGE_EVENT_NAME_MAX];

	if (!openforge_events_find_by_live(src_live_idx, &is_core, &src_ev) || !is_core)
		return -1;
	if (!openforge_events_find_by_live(new_live_idx, &is_core, &dst_ev) || !is_core)
		return -1;

	src = openforge_events_get(src_ev);
	dst = openforge_events_get_mut(dst_ev);
	if (!src || !dst)
		return -1;

	{
		float saved_pos[3];
		float saved_yaw = dst->yaw;
		int32_t saved_live = dst->core_live_idx;
		saved_pos[0] = dst->pos[0];
		saved_pos[1] = dst->pos[1];
		saved_pos[2] = dst->pos[2];

		openforge_events_make_unique_name(dst_ev, src->name, new_name, sizeof(new_name));
		*dst = *src;
		dst->used = 1;
		dst->core_live_idx = saved_live;
		dst->pos[0] = saved_pos[0];
		dst->pos[1] = saved_pos[1];
		dst->pos[2] = saved_pos[2];
		dst->yaw = saved_yaw;
		snprintf(dst->name, sizeof(dst->name), "%s", new_name);
	}
	openforge_event_rebuild_default_kit(dst_ev);
	return dst_ev;
}

int openforge_event_child_copied(int32_t src_live_idx, int32_t new_live_idx)
{
	int is_core = 0, src_ci = -1;
	struct of_event_child const *sc;
	struct of_event_child *nc;
	struct forge_live_instance *dinst;
	float pos[3];
	int new_ci;

	if (new_live_idx < 0 || new_live_idx >= g_forge.live_instance_count)
		return -1;
	if (!openforge_events_find_by_live(src_live_idx, &is_core, &src_ci) || is_core)
		return -1;

	sc = openforge_events_child(src_ci);
	if (!sc || sc->event_idx < 0 || !REG.events[sc->event_idx].used)
		return -1;

	dinst = &g_forge.live_instances[new_live_idx];
	pos[0] = dinst->x;
	pos[1] = dinst->y;
	pos[2] = dinst->z;

	new_ci = openforge_event_add_child(sc->event_idx, sc->role, pos, dinst->yaw, sc->half_extents, 0);
	if (new_ci < 0)
	{
		forge_set_status("Event Child Marker Limit Reached (%d)!", OPENFORGE_MAX_EVENT_CHILDREN);
		return -1;
	}
	nc = &REG.children[new_ci];
	nc->override_mode = sc->override_mode;
	nc->custom_squad_preset = sc->custom_squad_preset;
	nc->custom_count = sc->custom_count;
	nc->custom_team = sc->custom_team;
	nc->custom_item_preset = sc->custom_item_preset;
	nc->fov_deg = sc->fov_deg;
	nc->hold_ticks = sc->hold_ticks;
	snprintf(nc->custom_actor_path, sizeof(nc->custom_actor_path), "%s", sc->custom_actor_path);
	snprintf(nc->custom_actor_source_map, sizeof(nc->custom_actor_source_map), "%s", sc->custom_actor_source_map);
	nc->live_idx = new_live_idx;
	dinst->team_designator = (int16_t)sc->event_idx;
	dinst->edit_entry_index = new_ci;
	forge_set_status("Copied %s for '%s' (#%d)",
		openforge_event_child_role_name(nc->role),
		REG.events[sc->event_idx].name,
		(int)nc->order_index + 1);
	return new_ci;
}

void openforge_event_core_moved(int32_t live_idx)
{
	int is_core = 0, ev_idx = -1, i;
	struct forge_live_instance const *inst;
	struct of_event_def *ev;
	float dx, dy, dz;

	if (REG.moving_guard > 0 || live_idx < 0 || live_idx >= g_forge.live_instance_count)
		return;
	if (!openforge_events_find_by_live(live_idx, &is_core, &ev_idx) || !is_core)
		return;

	inst = &g_forge.live_instances[live_idx];
	ev = &REG.events[ev_idx];
	dx = inst->x - ev->pos[0];
	dy = inst->y - ev->pos[1];
	dz = inst->z - ev->pos[2];
	ev->pos[0] = inst->x;
	ev->pos[1] = inst->y;
	ev->pos[2] = inst->z;
	ev->yaw = inst->yaw;

	if (!ev->welded_kit)
		return;
	if (fabsf(dx) < 1e-5f && fabsf(dy) < 1e-5f && fabsf(dz) < 1e-5f)
		return;

	REG.moving_guard++;
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child *c = &REG.children[i];
		if (!c->used || c->event_idx != ev_idx)
			continue;
		c->pos[0] += dx;
		c->pos[1] += dy;
		c->pos[2] += dz;
		if (c->live_idx >= 0 && c->live_idx < g_forge.live_instance_count &&
			g_forge.live_instances[c->live_idx].active)
		{
			struct forge_live_instance *ci = &g_forge.live_instances[c->live_idx];
			ci->x = c->pos[0];
			ci->y = c->pos[1];
			ci->z = c->pos[2];
		}
	}
	REG.moving_guard--;
}

void openforge_event_child_moved(int32_t live_idx)
{
	int is_core = 0, ci = -1;
	struct forge_live_instance const *inst;
	struct of_event_child *c;

	if (REG.moving_guard > 0 || live_idx < 0 || live_idx >= g_forge.live_instance_count)
		return;
	if (!openforge_events_find_by_live(live_idx, &is_core, &ci) || is_core)
		return;

	inst = &g_forge.live_instances[live_idx];
	c = &REG.children[ci];
	c->pos[0] = inst->x;
	c->pos[1] = inst->y;
	c->pos[2] = inst->z;
	c->yaw = inst->yaw;
}

void openforge_events_delete_by_index(int idx)
{
	int i;
	if (idx < 0 || idx >= OPENFORGE_MAX_EVENTS || !REG.events[idx].used)
		return;
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (REG.children[i].used && REG.children[i].event_idx == idx)
			delete_child_slot(i, 1);
	}
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (!REG.events[i].used)
			continue;
		if (REG.events[i].chain_next_event == idx)
			REG.events[i].chain_next_event = -1;
		if (REG.events[i].chain_extra[0] == idx)
			REG.events[i].chain_extra[0] = -1;
		if (REG.events[i].chain_extra[1] == idx)
			REG.events[i].chain_extra[1] = -1;
	}
	memset(&REG.events[idx], 0, sizeof(REG.events[idx]));
}

void openforge_event_deleted(int32_t live_idx)
{
	int is_core = 0, idx = -1, i;

	if (REG.deleting_guard > 0)
		return;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
		return;

	if (is_core)
	{
		for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
		{
			if (REG.children[i].used && REG.children[i].event_idx == idx)
				delete_child_slot(i, 1);
		}
		for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
		{
			if (!REG.events[i].used)
				continue;
			if (REG.events[i].chain_next_event == idx)
				REG.events[i].chain_next_event = -1;
			if (REG.events[i].chain_extra[0] == idx)
				REG.events[i].chain_extra[0] = -1;
			if (REG.events[i].chain_extra[1] == idx)
				REG.events[i].chain_extra[1] = -1;
		}
		memset(&REG.events[idx], 0, sizeof(REG.events[idx]));
	}
	else
	{
		memset(&REG.children[idx], 0, sizeof(REG.children[idx]));
	}
}

void openforge_event_describe_live(int32_t live_idx, char *out_buf, unsigned long out_sz)
{
	int is_core = 0, idx = -1;
	if (!out_buf || out_sz == 0)
		return;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
	{
		snprintf(out_buf, out_sz, "EVENT MARKER");
		return;
	}
	if (is_core)
	{
		struct of_event_def const *ev = &REG.events[idx];
		snprintf(out_buf, out_sz, "[%s] %s (%s)",
			s_ev_type_badges[ev->type % OF_EV_TYPE_COUNT],
			ev->name,
			openforge_event_type_name(ev->type));
	}
	else
	{
		struct of_event_child const *c = &REG.children[idx];
		char const *pname = (c->event_idx >= 0 && REG.events[c->event_idx].used)
			? REG.events[c->event_idx].name : "ORPHAN";
		snprintf(out_buf, out_sz, "%s (%s #%d%s)",
			openforge_event_child_role_name(c->role),
			pname,
			(int)c->order_index + 1,
			c->override_mode ? " CUSTOM" : "");
	}
}

int32_t openforge_events_pick_nearest_door(float const pos[3], float max_dist)
{
	int32_t i, best = -1;
	float best_d2 = max_dist * max_dist;
	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		float dx, dy, dz, d2;
		if (!inst->active || inst->object_index == NONE)
			continue;
		if (inst->group_tag != 'mach' && inst->group_tag != 'ctrl' &&
			inst->group_tag != 'scen' && inst->group_tag != 'devi')
			continue;
		dx = inst->x - pos[0];
		dy = inst->y - pos[1];
		dz = inst->z - pos[2];
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = i;
		}
	}
	return best;
}

/* ---------- 3D Rendering, Edge Picking & World Labels */

static void draw_box_wireframe(float const center[3], float const half[3], float yaw_rad, int color_id, float thick)
{
	static int const edges[12][2] = {
		{0,1},{1,2},{2,3},{3,0},
		{4,5},{5,6},{6,7},{7,4},
		{0,4},{1,5},{2,6},{3,7}
	};
	float sx[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
	float sy[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
	float pts[8][3];
	int k;

	for (k = 0; k < 4; k++)
	{
		float rx, ry;
		rotate_xy(sx[k] * half[0], sy[k] * half[1], yaw_rad, &rx, &ry);
		pts[k][0]     = center[0] + rx;
		pts[k][1]     = center[1] + ry;
		pts[k][2]     = center[2] - half[2];
		pts[k + 4][0] = center[0] + rx;
		pts[k + 4][1] = center[1] + ry;
		pts[k + 4][2] = center[2] + half[2];
	}
	for (k = 0; k < 12; k++)
		openforge_draw_world_line(pts[edges[k][0]], pts[edges[k][1]], color_id, thick);
}

static void draw_dashed_line(float const a[3], float const b[3], int color_id, float thick)
{
	float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
	float len = (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
	int segs = (int)(len / 0.8f);
	int s;
	if (segs < 2)
	{
		openforge_draw_world_line(a, b, color_id, thick);
		return;
	}
	if (segs > 16)
		segs = 16;
	for (s = 0; s < segs; s += 2)
	{
		float t0 = (float)s / (float)segs;
		float t1 = (float)(s + 1) / (float)segs;
		float p0[3], p1[3];
		if (t1 > 1.0f) t1 = 1.0f;
		p0[0] = a[0] + dx * t0; p0[1] = a[1] + dy * t0; p0[2] = a[2] + dz * t0;
		p1[0] = a[0] + dx * t1; p1[1] = a[1] + dy * t1; p1[2] = a[2] + dz * t1;
		openforge_draw_world_line(p0, p1, color_id, thick);
	}
}

static void draw_world_arrow(float const from[3], float const to[3], int color_id, float thick)
{
	float a[3], b[3];
	float dx, dy, dz, len, hlen, blen, tip_t, wing, ux, uy, uz, sx, sy;
	int pass;

	a[0] = from[0]; a[1] = from[1]; a[2] = from[2] + 0.25f;
	b[0] = to[0];   b[1] = to[1];   b[2] = to[2] + 0.25f;
	dx = b[0] - a[0]; dy = b[1] - a[1]; dz = b[2] - a[2];
	len = (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
	openforge_draw_world_line(a, b, color_id, thick);
	if (len < 0.35f)
		return;

	ux = dx / len; uy = dy / len; uz = dz / len;
	hlen = (float)sqrt((double)(dx * dx + dy * dy));
	if (hlen > 0.05f)
	{
		sx = -dy / hlen;
		sy = dx / hlen;
	}
	else
	{
		sx = 1.0f;
		sy = 0.0f;
	}

	blen = len * 0.22f;
	if (blen > 0.70f) blen = 0.70f;
	if (blen < 0.22f) blen = 0.22f;
	wing = blen * 0.55f;

	for (pass = 0; pass < (len > 4.0f ? 2 : 1); pass++)
	{
		float tip[3], w1[3], w2[3];
		tip_t = (pass == 0) ? 0.65f : 0.90f;
		tip[0] = a[0] + dx * tip_t;
		tip[1] = a[1] + dy * tip_t;
		tip[2] = a[2] + dz * tip_t;
		w1[0] = tip[0] - ux * blen + sx * wing;
		w1[1] = tip[1] - uy * blen + sy * wing;
		w1[2] = tip[2] - uz * blen;
		w2[0] = tip[0] - ux * blen - sx * wing;
		w2[1] = tip[1] - uy * blen - sy * wing;
		w2[2] = tip[2] - uz * blen;
		openforge_draw_world_line(tip, w1, color_id, thick);
		openforge_draw_world_line(tip, w2, color_id, thick);
	}
}

static void draw_world_curved_arrow(float const from[3], float const to[3], int color_id, float thick)
{
	float a[3], b[3], p0[3], p1[3], dx, dy, dz, len, lift;
	float ux, uy, uz, hlen, sx, sy, blen, wing;
	float tip[3], w1[3], w2[3];
	int seg;

	a[0] = from[0]; a[1] = from[1]; a[2] = from[2] + 0.25f;
	b[0] = to[0];   b[1] = to[1];   b[2] = to[2] + 0.25f;
	dx = b[0] - a[0]; dy = b[1] - a[1]; dz = b[2] - a[2];
	len = (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
	if (len < 0.35f)
		return;
	lift = len * 0.16f;
	if (lift < 0.5f) lift = 0.5f;
	if (lift > 5.5f) lift = 5.5f;

	for (seg = 0; seg < 4; seg++)
	{
		float t0 = (float)seg * 0.25f;
		float t1 = (float)(seg + 1) * 0.25f;
		float h0 = 4.0f * t0 * (1.0f - t0) * lift;
		float h1 = 4.0f * t1 * (1.0f - t1) * lift;
		p0[0] = a[0] + dx * t0; p0[1] = a[1] + dy * t0; p0[2] = a[2] + dz * t0 + h0;
		p1[0] = a[0] + dx * t1; p1[1] = a[1] + dy * t1; p1[2] = a[2] + dz * t1 + h1;
		openforge_draw_world_line(p0, p1, color_id, thick);
	}

	/* Tangent vector at t=1.0 for arrowhead orientation */
	ux = dx; uy = dy; uz = dz - 4.0f * lift;
	{
		float tlen = (float)sqrt((double)(ux * ux + uy * uy + uz * uz));
		if (tlen < 0.001f) tlen = 1.0f;
		ux /= tlen; uy /= tlen; uz /= tlen;
	}
	hlen = (float)sqrt((double)(dx * dx + dy * dy));
	if (hlen > 0.05f) { sx = -dy / hlen; sy = dx / hlen; }
	else { sx = 1.0f; sy = 0.0f; }

	blen = len * 0.20f;
	if (blen > 0.75f) blen = 0.75f;
	if (blen < 0.24f) blen = 0.24f;
	wing = blen * 0.55f;

	tip[0] = b[0] - ux * 0.15f;
	tip[1] = b[1] - uy * 0.15f;
	tip[2] = b[2] - uz * 0.15f;
	w1[0] = tip[0] - ux * blen + sx * wing;
	w1[1] = tip[1] - uy * blen + sy * wing;
	w1[2] = tip[2] - uz * blen;
	w2[0] = tip[0] - ux * blen - sx * wing;
	w2[1] = tip[1] - uy * blen - sy * wing;
	w2[2] = tip[2] - uz * blen;
	openforge_draw_world_line(tip, w1, color_id, thick);
	openforge_draw_world_line(tip, w2, color_id, thick);
}

void openforge_events_render_3d(void)
{
	int i, j;

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *ev = &REG.events[i];
		int hi, col;
		float top[3], fwd[3], rx, ry;
		if (!ev->used)
			continue;

		hi = (g_forge.hovered_live_index == ev->core_live_idx || g_forge.grabbed_live_index == ev->core_live_idx);
		col = hi ? 5 : (ev->type == OF_EV_CUTSCENE_FLOW ? 7 : (ev->enabled ? 0 : 2));

		openforge_draw_world_diamond(ev->pos, hi ? 0.56f : 0.42f, col);
		top[0] = ev->pos[0];
		top[1] = ev->pos[1];
		top[2] = ev->pos[2] + (hi ? 1.55f : 1.15f);
		openforge_draw_world_line(ev->pos, top, col, hi ? 2.6f : 1.8f);

		rotate_xy(0.85f, 0.0f, ev->yaw, &rx, &ry);
		fwd[0] = ev->pos[0] + rx;
		fwd[1] = ev->pos[1] + ry;
		fwd[2] = ev->pos[2] + 0.15f;
		openforge_draw_world_line(ev->pos, fwd, col, 2.0f);

		/* Directional elevated chain arcs (primary + fan-out slots) */
		if (ev->chain_next_event >= 0 && ev->chain_next_event < OPENFORGE_MAX_EVENTS &&
			REG.events[ev->chain_next_event].used)
		{
			struct of_event_def const *nxt = &REG.events[ev->chain_next_event];
			draw_world_curved_arrow(ev->pos, nxt->pos, 3 /* purple primary chain */, 2.2f);
		}
		if (ev->chain_extra[0] >= 0 && ev->chain_extra[0] < OPENFORGE_MAX_EVENTS &&
			REG.events[ev->chain_extra[0]].used)
		{
			struct of_event_def const *nxt = &REG.events[ev->chain_extra[0]];
			draw_world_curved_arrow(ev->pos, nxt->pos, 6 /* cyan fan-out */, 1.8f);
		}
		if (ev->chain_extra[1] >= 0 && ev->chain_extra[1] < OPENFORGE_MAX_EVENTS &&
			REG.events[ev->chain_extra[1]].used)
		{
			struct of_event_def const *nxt = &REG.events[ev->chain_extra[1]];
			draw_world_curved_arrow(ev->pos, nxt->pos, 7 /* amber fan-out */, 1.8f);
		}
		/* Missing-tag amber warning diamond above event marker */
		if ((ev->actor_tag_path[0] && tag_loaded('actv', ev->actor_tag_path) == NONE) ||
			(ev->ship_tag_path[0] && tag_loaded('vehi', ev->ship_tag_path) == NONE) ||
			(ev->item_tag_path[0] && ev->item_group_tag != 0u && tag_loaded((long)ev->item_group_tag, ev->item_tag_path) == NONE))
		{
			float warn_pt[3];
			warn_pt[0] = top[0]; warn_pt[1] = top[1]; warn_pt[2] = top[2] + 0.45f;
			openforge_draw_world_diamond(warn_pt, 0.24f, 7 /* amber */);
		}
		if (ev->type == OF_EV_DOOR_SWITCH)
		{
			float dpos[3];
			int has_door = 0;
			if (ev->linked_object_live_idx >= 0 && ev->linked_object_live_idx < g_forge.live_instance_count &&
				g_forge.live_instances[ev->linked_object_live_idx].active)
			{
				dpos[0] = g_forge.live_instances[ev->linked_object_live_idx].x;
				dpos[1] = g_forge.live_instances[ev->linked_object_live_idx].y;
				dpos[2] = g_forge.live_instances[ev->linked_object_live_idx].z;
				has_door = 1;
			}
			else
			{
				for (j = 0; j < OPENFORGE_MAX_EVENT_CHILDREN; j++)
				{
					struct of_event_child const *dc = &REG.children[j];
					if (dc->used && dc->event_idx == i && dc->role == OF_EVC_TARGET_OBJECT)
					{
						dpos[0] = dc->pos[0]; dpos[1] = dc->pos[1]; dpos[2] = dc->pos[2];
						has_door = 1;
						break;
					}
				}
			}
			if (has_door)
				draw_world_curved_arrow(ev->pos, dpos, 4, 1.9f);
			else if (openforge_events_pick_nearest_door(ev->pos, 25.0f) < 0)
			{
				/* Red warning ring + cross beacon for unlinked door switches */
				int rs;
				float rx0, ry0, rx1, ry1;
				float c0[3], c1[3], xa[3], xb[3], ya[3], yb[3];
				for (rs = 0; rs < 12; rs++)
				{
					float a0 = ((float)rs / 12.0f) * 6.2831853f;
					float a1 = ((float)(rs + 1) / 12.0f) * 6.2831853f;
					rx0 = (float)cos((double)a0) * 0.72f; ry0 = (float)sin((double)a0) * 0.72f;
					rx1 = (float)cos((double)a1) * 0.72f; ry1 = (float)sin((double)a1) * 0.72f;
					c0[0] = top[0] + rx0; c0[1] = top[1] + ry0; c0[2] = top[2];
					c1[0] = top[0] + rx1; c1[1] = top[1] + ry1; c1[2] = top[2];
					openforge_draw_world_line(c0, c1, 1 /* red */, 1.8f);
				}
				xa[0] = top[0] - 0.35f; xa[1] = top[1]; xa[2] = top[2] + 0.55f;
				xb[0] = top[0] + 0.35f; xb[1] = top[1]; xb[2] = top[2] + 0.55f;
				ya[0] = top[0]; ya[1] = top[1]; ya[2] = top[2] + 0.20f;
				yb[0] = top[0]; yb[1] = top[1]; yb[2] = top[2] + 0.90f;
				openforge_draw_world_line(xa, xb, 1 /* red */, 2.2f);
				openforge_draw_world_line(ya, yb, 1 /* red */, 2.2f);
			}
		}
		else if (ev->type == OF_EV_TRIGGER_ZONE &&
			(ev->trig_action == OF_EV_ACT_TELEPORT || ev->trig_action == OF_EV_ACT_COOP_GATHER))
		{
			for (j = 0; j < OPENFORGE_MAX_EVENT_CHILDREN; j++)
			{
				struct of_event_child const *tc = &REG.children[j];
				if (tc->used && tc->event_idx == i && tc->role == OF_EVC_TELEPORT_DEST)
				{
					draw_world_arrow(ev->pos, tc->pos, 6, 1.9f);
					break;
				}
			}
		}
	}

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = &REG.children[i];
		struct of_event_def const *ev;
		int hi, col;
		if (!c->used || c->event_idx < 0 || !REG.events[c->event_idx].used)
			continue;
		ev = &REG.events[c->event_idx];
		hi = (g_forge.hovered_live_index == c->live_idx || g_forge.grabbed_live_index == c->live_idx ||
			g_forge.hovered_live_index == ev->core_live_idx || g_forge.grabbed_live_index == ev->core_live_idx);

		switch (c->role)
		{
		case OF_EVC_TRIGGER_BOX:
			col = hi ? 5 : 4;
			openforge_draw_world_diamond(c->pos, hi ? 0.34f : 0.24f, col);
			draw_box_wireframe(c->pos, c->half_extents, c->yaw, col, hi ? 2.2f : 1.25f);
			break;
		case OF_EVC_ENEMY_SPAWN:
		case OF_EVC_SQUAD_B_SPAWN:
		{
			float fx, fy, tip[3];
			col = (c->role == OF_EVC_SQUAD_B_SPAWN) ? 7 : (c->override_mode && c->custom_team == 1 ? 2 : 1);
			if (hi) col = 5;
			openforge_draw_world_diamond(c->pos, hi ? 0.44f : 0.32f, col);
			rotate_xy(1.1f, 0.0f, c->yaw, &fx, &fy);
			tip[0] = c->pos[0] + fx; tip[1] = c->pos[1] + fy; tip[2] = c->pos[2] + 0.1f;
			openforge_draw_world_line(c->pos, tip, col, hi ? 2.6f : 1.8f);
			break;
		}
		case OF_EVC_CAMERA_POINT:
		{
			float fx, fy, lx, ly, rx, ry;
			float corners[4][3];
			float d = 1.4f, spread = 0.65f;
			col = hi ? 5 : 3;
			openforge_draw_world_diamond(c->pos, hi ? 0.38f : 0.28f, col);
			rotate_xy(d, 0.0f, c->yaw, &fx, &fy);
			rotate_xy(0.0f, spread, c->yaw, &lx, &ly);
			rotate_xy(0.0f, -spread, c->yaw, &rx, &ry);
			corners[0][0] = c->pos[0] + fx + lx; corners[0][1] = c->pos[1] + fy + ly; corners[0][2] = c->pos[2] + 0.4f;
			corners[1][0] = c->pos[0] + fx + rx; corners[1][1] = c->pos[1] + fy + ry; corners[1][2] = c->pos[2] + 0.4f;
			corners[2][0] = c->pos[0] + fx + rx; corners[2][1] = c->pos[1] + fy + ry; corners[2][2] = c->pos[2] - 0.4f;
			corners[3][0] = c->pos[0] + fx + lx; corners[3][1] = c->pos[1] + fy + ly; corners[3][2] = c->pos[2] - 0.4f;
			for (j = 0; j < 4; j++)
			{
				openforge_draw_world_line(c->pos, corners[j], col, 1.4f);
				openforge_draw_world_line(corners[j], corners[(j + 1) & 3], col, 1.4f);
			}
			break;
		}
		default:
			col = hi ? 5 : ((c->role == OF_EVC_PATROL_WAYPOINT || c->role == OF_EVC_DROPSHIP_STOP) ? 6 : 0);
			openforge_draw_world_diamond(c->pos, hi ? 0.40f : 0.28f, col);
			break;
		}

		/* Dashed weld tether to parent Core */
		draw_dashed_line(ev->pos, c->pos, hi ? 5 : 6, hi ? 1.6f : 1.0f);

		/* Sequential line for waypoints / dropship stops / cameras */
		if (c->role == OF_EVC_PATROL_WAYPOINT || c->role == OF_EVC_DROPSHIP_STOP || c->role == OF_EVC_CAMERA_POINT)
		{
			struct of_event_child const *next_c = NULL;
			for (j = 0; j < OPENFORGE_MAX_EVENT_CHILDREN; j++)
			{
				struct of_event_child const *cand = &REG.children[j];
				if (!cand->used || cand->event_idx != c->event_idx || cand->role != c->role)
					continue;
				if (cand->order_index == c->order_index + 1)
				{
					next_c = cand;
					break;
				}
			}
			if (next_c)
				draw_world_arrow(c->pos, next_c->pos, 6, 1.8f);
		}
	}
}

int openforge_events_pick_volume_edge(
	float const cam_pos[3],
	float const ray_dir[3],
	float max_dist,
	float *out_best_d2,
	int32_t *out_live_idx)
{
	int i, hit = 0;
	float best_d2 = out_best_d2 ? *out_best_d2 : (max_dist * max_dist);
	static int const edges[12][2] = {
		{0,1},{1,2},{2,3},{3,0},
		{4,5},{5,6},{6,7},{7,4},
		{0,4},{1,5},{2,6},{3,7}
	};
	float sx[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
	float sy[4] = { -1.0f, -1.0f, 1.0f, 1.0f };

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = &REG.children[i];
		float pts[8][3];
		int k, e;
		if (!c->used || c->role != OF_EVC_TRIGGER_BOX || c->live_idx < 0)
			continue;
		if (c->live_idx == g_forge.grabbed_live_index)
			continue;

		for (k = 0; k < 4; k++)
		{
			float rx, ry;
			rotate_xy(sx[k] * c->half_extents[0], sy[k] * c->half_extents[1], c->yaw, &rx, &ry);
			pts[k][0]     = c->pos[0] + rx;
			pts[k][1]     = c->pos[1] + ry;
			pts[k][2]     = c->pos[2] - c->half_extents[2];
			pts[k + 4][0] = c->pos[0] + rx;
			pts[k + 4][1] = c->pos[1] + ry;
			pts[k + 4][2] = c->pos[2] + c->half_extents[2];
		}

		for (e = 0; e < 12; e++)
		{
			float const *a = pts[edges[e][0]];
			float const *b = pts[edges[e][1]];
			float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
			float wx = cam_pos[0] - a[0], wy = cam_pos[1] - a[1], wz = cam_pos[2] - a[2];
			float aa = 1.0f;
			float ab = ray_dir[0]*ux + ray_dir[1]*uy + ray_dir[2]*uz;
			float bb = ux*ux + uy*uy + uz*uz;
			float ac = ray_dir[0]*wx + ray_dir[1]*wy + ray_dir[2]*wz;
			float bc = ux*wx + uy*wy + uz*wz;
			float denom = aa * bb - ab * ab;
			float s, t, dx, dy, dz, perp2, cam_d2;
			if (bb < 1e-6f)
				continue;
			if (denom < 1e-5f)
			{
				s = 0.0f;
				t = bc / bb;
			}
			else
			{
				s = (ab * bc - bb * ac) / denom;
				t = (aa * bc - ab * ac) / denom;
			}
			if (s < 0.0f || s > max_dist)
				continue;
			if (t < 0.0f) t = 0.0f;
			if (t > 1.0f) t = 1.0f;
			dx = (cam_pos[0] + ray_dir[0] * s) - (a[0] + ux * t);
			dy = (cam_pos[1] + ray_dir[1] * s) - (a[1] + uy * t);
			dz = (cam_pos[2] + ray_dir[2] * s) - (a[2] + uz * t);
			perp2 = dx*dx + dy*dy + dz*dz;
			if (perp2 > 0.30f * 0.30f)
				continue;
			cam_d2 = s * s;
			if (cam_d2 < best_d2)
			{
				best_d2 = cam_d2;
				if (out_best_d2) *out_best_d2 = best_d2;
				if (out_live_idx) *out_live_idx = c->live_idx;
				hit = 1;
			}
		}
	}
	return hit;
}

void openforge_events_draw_3d_labels(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	int i, drawn = 0;
	float max_d2 = 45.0f * 45.0f;

	for (i = 0; i < OPENFORGE_MAX_EVENTS && drawn < 20; i++)
	{
		struct of_event_def const *ev = &REG.events[i];
		float dx, dy, dz;
		real_point3d wp;
		real_point2d sp;
		char lbl[64];
		short sx, sy;
		uint32_t col;
		if (!ev->used)
			continue;
		dx = ev->pos[0] - render.camera.position.x;
		dy = ev->pos[1] - render.camera.position.y;
		dz = ev->pos[2] - render.camera.position.z;
		if (dx*dx + dy*dy + dz*dz > max_d2)
			continue;
		wp.x = ev->pos[0];
		wp.y = ev->pos[1];
		wp.z = ev->pos[2] + 1.35f;
		if (!render_camera_world_to_screen(&render.camera, &render.frustum, &wp, &sp))
			continue;
		sx = (short)(win_x0 + (short)(sp.x + 0.5f));
		sy = (short)(win_y0 + (short)(sp.y + 0.5f));
		if (sx < win_x0 + 40 || sx > win_x1 - 40 || sy < win_y0 + 20 || sy > win_y1 - 20)
			continue;

		snprintf(lbl, sizeof(lbl), "[%s] %s", s_ev_type_badges[ev->type % OF_EV_TYPE_COUNT], ev->name);
		col = (ev->core_live_idx == g_forge.hovered_live_index) ? 0xFF70FF98u :
			(ev->type == OF_EV_CUTSCENE_FLOW ? 0xFFFFB040u : 0xFFFFD860u);
		openforge_ui_draw_rect((short)(sx - 74), (short)(sy - 19), (short)(sx + 74), (short)(sy - 1), 0xB808101Eu);
		openforge_ui_draw_str_box(0, font_index, (short)(sx - 72), (short)(sy - 18), (short)(sx + 72), (short)(sy - 2), 2, lbl, col);
		drawn++;
	}

	/* Highlighted or hovered child label */
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && drawn < 24; i++)
	{
		struct of_event_child const *c = &REG.children[i];
		real_point3d wp;
		real_point2d sp;
		char lbl[48];
		short sx, sy;
		if (!c->used)
			continue;
		if (c->live_idx != g_forge.hovered_live_index && c->live_idx != g_forge.grabbed_live_index)
			continue;
		wp.x = c->pos[0];
		wp.y = c->pos[1];
		wp.z = c->pos[2] + 0.75f;
		if (!render_camera_world_to_screen(&render.camera, &render.frustum, &wp, &sp))
			continue;
		sx = (short)(win_x0 + (short)(sp.x + 0.5f));
		sy = (short)(win_y0 + (short)(sp.y + 0.5f));
		snprintf(lbl, sizeof(lbl), "%s #%d%s",
			openforge_event_child_role_name(c->role),
			(int)c->order_index + 1,
			c->override_mode ? " *" : "");
		openforge_ui_draw_rect((short)(sx - 72), (short)(sy - 19), (short)(sx + 72), (short)(sy - 1), 0xC0101828u);
		openforge_ui_draw_str_box(0, font_index, (short)(sx - 70), (short)(sy - 18), (short)(sx + 70), (short)(sy - 2), 2, lbl, 0xFF7CE8FFu);
		drawn++;
	}
}

/* ---------- Serialization (.ofproj & .txt sidecar) */

static void encode_msg_safe(char const *in, char *out, size_t out_sz)
{
	size_t i, o = 0;
	for (i = 0; in[i] && o + 1 < out_sz; i++)
	{
		char ch = in[i];
		if (ch == '|' || ch == '\n' || ch == '\r')
			ch = '_';
		out[o++] = ch;
	}
	out[o] = '\0';
}

static void encode_path_safe(char const *in, char *out, size_t out_sz)
{
	size_t i, o = 0;
	if (!out || out_sz == 0)
		return;
	if (!in)
	{
		out[0] = '\0';
		return;
	}
	for (i = 0; in[i] && o + 1 < out_sz; i++)
	{
		char ch = in[i];
		if (ch == '|' || ch == '\n' || ch == '\r')
			ch = '_';
		out[o++] = ch;
	}
	out[o] = '\0';
}

static void format_group4(uint32_t g, char out[5])
{
	if (!g)
	{
		snprintf(out, 5, "none");
		return;
	}
	out[0] = (char)((g >> 24) & 0xFFu);
	out[1] = (char)((g >> 16) & 0xFFu);
	out[2] = (char)((g >> 8) & 0xFFu);
	out[3] = (char)(g & 0xFFu);
	out[4] = '\0';
}

static uint32_t parse_group4(char const *s)
{
	if (!s || strlen(s) < 4 || strcmp(s, "none") == 0)
		return 0u;
	return ((uint32_t)(uint8_t)s[0] << 24) |
		((uint32_t)(uint8_t)s[1] << 16) |
		((uint32_t)(uint8_t)s[2] << 8) |
		(uint32_t)(uint8_t)s[3];
}

static int format_evtag_line(
	char const *tag,
	int ev_idx,
	int slot_id,
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char *out,
	size_t out_sz)
{
	char grp[5];
	char safe_path[256];
	char safe_map[256];
	if (!tag_path || !tag_path[0])
		return 0;
	format_group4(group_tag, grp);
	encode_path_safe(tag_path, safe_path, sizeof(safe_path));
	encode_path_safe(source_map ? source_map : "", safe_map, sizeof(safe_map));
	return snprintf(out, out_sz, "%s|%d|%d|%s|%s|%s\n",
		tag, ev_idx, slot_id, grp, safe_path, safe_map);
}

static int format_evchtag_line(
	char const *tag,
	struct of_event_child const *c,
	char *out,
	size_t out_sz)
{
	char safe_path[256];
	char safe_map[256];
	if (!c || !c->custom_actor_path[0])
		return 0;
	encode_path_safe(c->custom_actor_path, safe_path, sizeof(safe_path));
	encode_path_safe(c->custom_actor_source_map, safe_map, sizeof(safe_map));
	return snprintf(out, out_sz, "%s|%d|%s|%s\n",
		tag, (int)c->event_idx, safe_path, safe_map);
}

static int format_event_line(char const *tag, int idx, struct of_event_def const *ev, char *out, size_t out_sz)
{
	char msg[48];
	encode_msg_safe(ev->message, msg, sizeof(msg));
	return snprintf(out, out_sz,
		"%s|%d|%s|%d|%d|%d|%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%s\n",
		tag, idx, ev->name, (int)ev->type, (int)ev->welded_kit, (int)ev->enabled,
		ev->pos[0], ev->pos[1], ev->pos[2], ev->yaw, (int)ev->chain_next_event,
		(int)ev->trig_mode, (int)ev->trig_who, (int)ev->trig_action, (int)ev->delay_sec,
		(int)ev->squad_preset, (int)ev->squad_b_preset, (int)ev->spawn_count,
		(int)ev->behavior, (int)ev->team_mode, (int)ev->start_trigger,
		(int)ev->on_complete, (int)ev->max_waves, (int)ev->wave_delay_sec,
		(int)ev->ship_kind, (int)ev->ship_unload_wait_sec,
		(int)ev->door_action, (int)ev->door_require_clear,
		(int)ev->obj_kind, (int)ev->nav_icon, (int)ev->show_objective_hud, (int)ev->obj_slot,
		(int)ev->flow_kind, (int)ev->bsp_index, (int)ev->fade_ticks,
		(int)ev->skippable, (int)ev->spawn_preset, (int)ev->spawn_trigger, (int)ev->respawn_sec,
		msg);
}

static int format_child_line(char const *tag, struct of_event_child const *c, char *out, size_t out_sz)
{
	return snprintf(out, out_sz,
		"%s|%d|%d|%d|%.4f|%.4f|%.4f|%.4f|%.3f|%.3f|%.3f|%d|%d|%d|%d|%u|%.2f|%u\n",
		tag, (int)c->event_idx, (int)c->role, (int)c->override_mode,
		c->pos[0], c->pos[1], c->pos[2], c->yaw,
		c->half_extents[0], c->half_extents[1], c->half_extents[2],
		(int)c->custom_squad_preset, (int)c->custom_count,
		(int)c->custom_team, (int)c->custom_item_preset,
		(unsigned)c->order_index, c->fov_deg, (unsigned)c->hold_ticks);
}

static void parse_event_fields(char const *payload)
{
	char buf[512];
	char *toks[42];
	int nt = 0, slot = -1;
	char *p;
	struct of_event_def ev;

	snprintf(buf, sizeof(buf), "%s", payload);
	p = buf;
	while (p && nt < 42)
	{
		char *bar = strchr(p, '|');
		if (bar)
		{
			*bar = '\0';
			toks[nt++] = p;
			p = bar + 1;
		}
		else
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			toks[nt++] = p;
			break;
		}
	}
	if (nt < 10)
		return;

	slot = atoi(toks[0]);
	if (slot < 0 || slot >= OPENFORGE_MAX_EVENTS)
		return;

	memset(&ev, 0, sizeof(ev));
	{
		float pos0[3] = { (float)atof(toks[5]), (float)atof(toks[6]), (float)atof(toks[7]) };
		init_event_defaults(&ev, slot, atoi(toks[2]), pos0, (float)atof(toks[8]));
	}
	openforge_events_make_unique_name(slot, toks[1], ev.name, sizeof(ev.name));
	ev.welded_kit = (uint8_t)(atoi(toks[3]) != 0);
	ev.enabled = (uint8_t)(atoi(toks[4]) != 0);
	ev.chain_next_event = (int16_t)atoi(toks[9]);
	if (ev.chain_next_event < -1 || ev.chain_next_event >= OPENFORGE_MAX_EVENTS)
		ev.chain_next_event = -1;

	if (nt > 13)
	{
		ev.trig_mode = (uint8_t)atoi(toks[10]);
		ev.trig_who = (uint8_t)atoi(toks[11]);
		ev.trig_action = (uint8_t)atoi(toks[12]);
		ev.delay_sec = (uint8_t)atoi(toks[13]);
	}
	if (nt > 22)
	{
		ev.squad_preset = (uint8_t)atoi(toks[14]);
		ev.squad_b_preset = (uint8_t)atoi(toks[15]);
		ev.spawn_count = (uint8_t)(atoi(toks[16]) > 0 ? atoi(toks[16]) : 3);
		ev.behavior = (uint8_t)atoi(toks[17]);
		ev.team_mode = (uint8_t)atoi(toks[18]);
		ev.start_trigger = (uint8_t)atoi(toks[19]);
		ev.on_complete = (uint8_t)atoi(toks[20]);
		ev.max_waves = (uint8_t)(atoi(toks[21]) > 0 ? atoi(toks[21]) : 1);
		ev.wave_delay_sec = (uint8_t)(atoi(toks[22]) > 0 ? atoi(toks[22]) : 6);
	}
	if (nt > 24)
	{
		ev.ship_kind = (uint8_t)atoi(toks[23]);
		ev.ship_unload_wait_sec = (uint8_t)atoi(toks[24]);
	}
	if (nt > 26)
	{
		ev.door_action = (uint8_t)atoi(toks[25]);
		ev.door_require_clear = (uint8_t)atoi(toks[26]);
	}
	if (nt > 30)
	{
		ev.obj_kind = (uint8_t)atoi(toks[27]);
		ev.nav_icon = (uint8_t)atoi(toks[28]);
		ev.show_objective_hud = (uint8_t)atoi(toks[29]);
		ev.obj_slot = (uint8_t)atoi(toks[30]);
	}
	if (nt > 33)
	{
		ev.flow_kind = (uint8_t)atoi(toks[31]);
		ev.bsp_index = (uint8_t)atoi(toks[32]);
		ev.fade_ticks = (uint8_t)atoi(toks[33]);
	}
	if (nt > 38)
	{
		ev.skippable = (uint8_t)(atoi(toks[34]) != 0);
		ev.spawn_preset = (uint8_t)atoi(toks[35]);
		ev.spawn_trigger = (uint8_t)atoi(toks[36]);
		ev.respawn_sec = (uint8_t)atoi(toks[37]);
		snprintf(ev.message, sizeof(ev.message), "%s", toks[38]);
	}
	else if (nt > 34)
	{
		snprintf(ev.message, sizeof(ev.message), "%s", toks[34]);
	}

	REG.events[slot] = ev;
}

static void parse_child_fields(char const *payload)
{
	char buf[384];
	char *toks[20];
	int nt = 0, ev_idx, role, slot = -1, i;
	char *p;
	float pos[3], half[3];
	struct of_event_child *c;

	snprintf(buf, sizeof(buf), "%s", payload);
	p = buf;
	while (p && nt < 20)
	{
		char *bar = strchr(p, '|');
		if (bar)
		{
			*bar = '\0';
			toks[nt++] = p;
			p = bar + 1;
		}
		else
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			toks[nt++] = p;
			break;
		}
	}
	if (nt < 10)
		return;

	ev_idx = atoi(toks[0]);
	role = atoi(toks[1]);
	if (ev_idx < 0 || ev_idx >= OPENFORGE_MAX_EVENTS || !REG.events[ev_idx].used)
		return;
	if (role < 0 || role >= OF_EVC_ROLE_COUNT)
		role = OF_EVC_ENEMY_SPAWN;

	pos[0] = (float)atof(toks[3]);
	pos[1] = (float)atof(toks[4]);
	pos[2] = (float)atof(toks[5]);
	half[0] = (float)atof(toks[7]);
	half[1] = (float)atof(toks[8]);
	half[2] = (float)atof(toks[9]);
	if (half[0] < 0.25f) half[0] = 3.5f;
	if (half[1] < 0.25f) half[1] = 3.5f;
	if (half[2] < 0.25f) half[2] = 2.5f;

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (!REG.children[i].used)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return;

	c = &REG.children[slot];
	memset(c, 0, sizeof(*c));
	c->used = 1;
	c->event_idx = ev_idx;
	c->role = (uint8_t)role;
	c->override_mode = (uint8_t)(atoi(toks[2]) != 0);
	c->live_idx = -1;
	c->pos[0] = pos[0];
	c->pos[1] = pos[1];
	c->pos[2] = pos[2];
	c->yaw = (float)atof(toks[6]);
	c->half_extents[0] = half[0];
	c->half_extents[1] = half[1];
	c->half_extents[2] = half[2];
	if (nt > 13)
	{
		c->custom_squad_preset = (uint8_t)atoi(toks[10]);
		c->custom_count = (uint8_t)(atoi(toks[11]) > 0 ? atoi(toks[11]) : 3);
		c->custom_team = (uint8_t)atoi(toks[12]);
		c->custom_item_preset = (uint8_t)atoi(toks[13]);
	}
	if (nt > 16)
	{
		c->order_index = (uint16_t)atoi(toks[14]);
		c->fov_deg = (float)atof(toks[15]);
		if (c->fov_deg < 20.0f || c->fov_deg > 120.0f) c->fov_deg = 70.0f;
		c->hold_ticks = (uint16_t)atoi(toks[16]);
		if (c->hold_ticks == 0) c->hold_ticks = 90;
	}
	REG.last_loaded_child_idx = (int16_t)slot;
}

static int split_pipe_tokens(char *buf, char **toks, int max_toks)
{
	int nt = 0;
	char *p = buf;
	while (p && nt < max_toks)
	{
		char *bar = strchr(p, '|');
		if (bar)
		{
			*bar = '\0';
			toks[nt++] = p;
			p = bar + 1;
		}
		else
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			toks[nt++] = p;
			break;
		}
	}
	return nt;
}

static void parse_evtag_fields(char const *payload)
{
	char buf[768];
	char *toks[8];
	int nt, ev_idx, slot_id;
	uint32_t grp;
	struct of_event_def *ev;

	snprintf(buf, sizeof(buf), "%s", payload);
	nt = split_pipe_tokens(buf, toks, 8);
	if (nt < 4)
		return;
	ev_idx = atoi(toks[0]);
	slot_id = atoi(toks[1]);
	if (ev_idx < 0 || ev_idx >= OPENFORGE_MAX_EVENTS || !REG.events[ev_idx].used)
		return;
	ev = &REG.events[ev_idx];
	grp = parse_group4(toks[2]);
	switch (slot_id)
	{
	case 0:
		snprintf(ev->actor_tag_path, sizeof(ev->actor_tag_path), "%s", toks[3]);
		if (nt >= 5) snprintf(ev->actor_source_map, sizeof(ev->actor_source_map), "%s", toks[4]);
		break;
	case 1:
		snprintf(ev->actor_b_tag_path, sizeof(ev->actor_b_tag_path), "%s", toks[3]);
		if (nt >= 5) snprintf(ev->actor_b_source_map, sizeof(ev->actor_b_source_map), "%s", toks[4]);
		break;
	case 2:
		snprintf(ev->ship_tag_path, sizeof(ev->ship_tag_path), "%s", toks[3]);
		if (nt >= 5) snprintf(ev->ship_source_map, sizeof(ev->ship_source_map), "%s", toks[4]);
		break;
	case 3:
		snprintf(ev->item_tag_path, sizeof(ev->item_tag_path), "%s", toks[3]);
		if (nt >= 5) snprintf(ev->item_source_map, sizeof(ev->item_source_map), "%s", toks[4]);
		ev->item_group_tag = grp;
		break;
	default:
		break;
	}
}

static void parse_evchtag_fields(char const *payload)
{
	char buf[768];
	char *toks[6];
	int nt, ev_idx, ci;
	struct of_event_child *c;

	snprintf(buf, sizeof(buf), "%s", payload);
	nt = split_pipe_tokens(buf, toks, 6);
	if (nt < 2)
		return;
	ev_idx = atoi(toks[0]);
	ci = (int)REG.last_loaded_child_idx;
	if (ci < 0 || ci >= OPENFORGE_MAX_EVENT_CHILDREN || !REG.children[ci].used)
		return;
	c = &REG.children[ci];
	if (c->event_idx != ev_idx)
		return;
	snprintf(c->custom_actor_path, sizeof(c->custom_actor_path), "%s", toks[1]);
	if (nt >= 3)
		snprintf(c->custom_actor_source_map, sizeof(c->custom_actor_source_map), "%s", toks[2]);
}

static int format_evb_line(char const *tag, int ev_idx, struct of_event_def const *ev, char *out, size_t out_sz)
{
	if (!ev)
		return 0;
	if (!ev->diff_scaling && !ev->crew_mode && !ev->ship_seat_mode && !ev->door_trigger_mode &&
		!ev->trig_require_all && ev->chain_extra[0] < 0 && ev->chain_extra[1] < 0 &&
		!ev->audio_fx_kind && ev->shake_preset == OF_EV_SHAKE_MEDIUM && !ev->afx_repeat)
		return 0;
	return snprintf(out, out_sz, "%s|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d\n",
		tag, ev_idx,
		(int)ev->diff_scaling, (int)ev->crew_mode,
		(int)ev->ship_seat_mode, (int)ev->door_trigger_mode,
		(int)ev->trig_require_all,
		(int)ev->chain_extra[0], (int)ev->chain_extra[1],
		(int)ev->audio_fx_kind, (int)ev->shake_preset,
		(int)ev->afx_repeat);
}

static void parse_evb_fields(char const *payload)
{
	char buf[192];
	char *toks[14];
	int nt, ev_idx;
	struct of_event_def *ev;

	snprintf(buf, sizeof(buf), "%s", payload);
	nt = split_pipe_tokens(buf, toks, 14);
	if (nt < 6)
		return;
	ev_idx = atoi(toks[0]);
	if (ev_idx < 0 || ev_idx >= OPENFORGE_MAX_EVENTS || !REG.events[ev_idx].used)
		return;
	ev = &REG.events[ev_idx];
	ev->diff_scaling = (uint8_t)(atoi(toks[1]) != 0);
	ev->crew_mode = (uint8_t)atoi(toks[2]);
	ev->ship_seat_mode = (uint8_t)atoi(toks[3]);
	ev->door_trigger_mode = (uint8_t)atoi(toks[4]);
	ev->trig_require_all = (uint8_t)(atoi(toks[5]) != 0);
	if (nt >= 8)
	{
		int c1 = atoi(toks[6]), c2 = atoi(toks[7]);
		ev->chain_extra[0] = (c1 >= 0 && c1 < OPENFORGE_MAX_EVENTS) ? (int16_t)c1 : -1;
		ev->chain_extra[1] = (c2 >= 0 && c2 < OPENFORGE_MAX_EVENTS) ? (int16_t)c2 : -1;
	}
	if (nt >= 11)
	{
		ev->audio_fx_kind = (uint8_t)atoi(toks[8]);
		ev->shake_preset = (uint8_t)atoi(toks[9]);
		ev->afx_repeat = (uint8_t)(atoi(toks[10]) != 0);
	}
}

static void append_line_buf(char *text, unsigned long size, unsigned long *io_pos, char const *line, int len)
{
	if (len > 0 && *io_pos + (unsigned long)len + 1 < size)
	{
		memcpy(text + *io_pos, line, (size_t)len);
		*io_pos += (unsigned long)len;
		text[*io_pos] = '\0';
	}
}

static void emit_ev_custom_tags_fp(FILE *fp, char const *tag, int ev_idx, struct of_event_def const *ev, char *line, size_t line_sz)
{
	if (format_evtag_line(tag, ev_idx, 0, 'actv', ev->actor_tag_path, ev->actor_source_map, line, line_sz) > 0)
		fputs(line, fp);
	if (format_evtag_line(tag, ev_idx, 1, 'actv', ev->actor_b_tag_path, ev->actor_b_source_map, line, line_sz) > 0)
		fputs(line, fp);
	if (format_evtag_line(tag, ev_idx, 2, 'vehi', ev->ship_tag_path, ev->ship_source_map, line, line_sz) > 0)
		fputs(line, fp);
	if (format_evtag_line(tag, ev_idx, 3, ev->item_group_tag, ev->item_tag_path, ev->item_source_map, line, line_sz) > 0)
		fputs(line, fp);
}

static void emit_ev_custom_tags_buf(char *text, unsigned long size, unsigned long *io_pos, char const *tag, int ev_idx, struct of_event_def const *ev, char *line, size_t line_sz)
{
	int len;
	len = format_evtag_line(tag, ev_idx, 0, 'actv', ev->actor_tag_path, ev->actor_source_map, line, line_sz);
	append_line_buf(text, size, io_pos, line, len);
	len = format_evtag_line(tag, ev_idx, 1, 'actv', ev->actor_b_tag_path, ev->actor_b_source_map, line, line_sz);
	append_line_buf(text, size, io_pos, line, len);
	len = format_evtag_line(tag, ev_idx, 2, 'vehi', ev->ship_tag_path, ev->ship_source_map, line, line_sz);
	append_line_buf(text, size, io_pos, line, len);
	len = format_evtag_line(tag, ev_idx, 3, ev->item_group_tag, ev->item_tag_path, ev->item_source_map, line, line_sz);
	append_line_buf(text, size, io_pos, line, len);
}

int openforge_events_write_ofproj(void *fp_void)
{
	FILE *fp = (FILE *)fp_void;
	int i, n = 0;
	char line[768];
	if (!fp)
		return 0;

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		if (!REG.events[i].used)
			continue;
		format_event_line("OF_EVENT", i, &REG.events[i], line, sizeof(line));
		fputs(line, fp);
		if (format_evb_line("OF_EVB", i, &REG.events[i], line, sizeof(line)) > 0)
			fputs(line, fp);
		emit_ev_custom_tags_fp(fp, "OF_EVTAG", i, &REG.events[i], line, sizeof(line));
		n++;
	}
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		if (!REG.children[i].used)
			continue;
		format_child_line("OF_EVCH", &REG.children[i], line, sizeof(line));
		fputs(line, fp);
		if (format_evchtag_line("OF_EVCHTAG", &REG.children[i], line, sizeof(line)) > 0)
			fputs(line, fp);
	}
	return n;
}

int openforge_events_parse_ofproj_line(char const *line)
{
	if (!line)
		return 0;
	if (strncmp(line, "OF_EVENT|", 9) == 0)
	{
		parse_event_fields(line + 9);
		return 1;
	}
	if (strncmp(line, "OF_EVB|", 7) == 0)
	{
		parse_evb_fields(line + 7);
		return 1;
	}
	if (strncmp(line, "OF_EVTAG|", 9) == 0)
	{
		parse_evtag_fields(line + 9);
		return 1;
	}
	if (strncmp(line, "OF_EVCH|", 8) == 0)
	{
		parse_child_fields(line + 8);
		return 1;
	}
	if (strncmp(line, "OF_EVCHTAG|", 11) == 0)
	{
		parse_evchtag_fields(line + 11);
		return 1;
	}
	return 0;
}

int openforge_events_save_lines(char *text, unsigned long size)
{
	unsigned long pos = 0;
	int i;
	char line[768];
	if (!text || size == 0)
		return 0;
	text[0] = '\0';

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		int len;
		if (!REG.events[i].used)
			continue;
		len = format_event_line("EVENT", i, &REG.events[i], line, sizeof(line));
		append_line_buf(text, size, &pos, line, len);
		len = format_evb_line("EVB", i, &REG.events[i], line, sizeof(line));
		append_line_buf(text, size, &pos, line, len);
		emit_ev_custom_tags_buf(text, size, &pos, "EVTAG", i, &REG.events[i], line, sizeof(line));
	}
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		int len;
		if (!REG.children[i].used)
			continue;
		len = format_child_line("EVCH", &REG.children[i], line, sizeof(line));
		append_line_buf(text, size, &pos, line, len);
		len = format_evchtag_line("EVCHTAG", &REG.children[i], line, sizeof(line));
		append_line_buf(text, size, &pos, line, len);
	}
	return (int)pos;
}

void openforge_events_load_line(char const *line)
{
	if (!line)
		return;
	if (strncmp(line, "EVENT|", 6) == 0)
		parse_event_fields(line + 6);
	else if (strncmp(line, "EVB|", 4) == 0)
		parse_evb_fields(line + 4);
	else if (strncmp(line, "EVTAG|", 6) == 0)
		parse_evtag_fields(line + 6);
	else if (strncmp(line, "EVCH|", 5) == 0)
		parse_child_fields(line + 5);
	else if (strncmp(line, "EVCHTAG|", 8) == 0)
		parse_evchtag_fields(line + 8);
}

void openforge_events_rebind_live_after_load(void)
{
	int i;
	if (!g_forge_session_enabled)
		return;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def *ev = &REG.events[i];
		if (!ev->used)
			continue;
		if (ev->core_live_idx >= 0 && ev->core_live_idx < g_forge.live_instance_count &&
			g_forge.live_instances[ev->core_live_idx].active &&
			g_forge.live_instances[ev->core_live_idx].group_tag == FORGE_GROUP_EVENT)
			continue;

		REG.pending_load_event_idx = (int16_t)i;
		ev->core_live_idx = forge_3d_spawn_object_at(
			FORGE_GROUP_EVENT,
			FORGE_EVENT_MARKER_PATH,
			1,
			ev->pos[0], ev->pos[1], ev->pos[2],
			ev->yaw, 0.0f, 0.0f,
			(int16_t)i,
			0);
		REG.pending_load_event_idx = -1;
	}

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child *c = &REG.children[i];
		if (!c->used || c->event_idx < 0 || !REG.events[c->event_idx].used)
			continue;
		if (c->live_idx >= 0 && c->live_idx < g_forge.live_instance_count &&
			g_forge.live_instances[c->live_idx].active &&
			g_forge.live_instances[c->live_idx].group_tag == FORGE_GROUP_EVENT_CHILD)
			continue;

		REG.spawning_kit_guard++;
		c->live_idx = forge_3d_spawn_object_at(
			FORGE_GROUP_EVENT_CHILD,
			s_child_role_tags[c->role % OF_EVC_ROLE_COUNT],
			1,
			c->pos[0], c->pos[1], c->pos[2],
			c->yaw, 0.0f, 0.0f,
			(int16_t)c->event_idx,
			0);
		REG.spawning_kit_guard--;
		if (c->live_idx >= 0)
			g_forge.live_instances[c->live_idx].edit_entry_index = i;
	}
}

int openforge_events_encounter_is_deferred(char const *enc_name)
{
	int i;
	if (!enc_name || !enc_name[0])
		return 0;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *ev = &REG.events[i];
		size_t nlen;
		if (!ev->used || !ev->enabled)
			continue;
		if (ev->type != OF_EV_AI_ENCOUNTER &&
			ev->type != OF_EV_FIREFIGHT_WAVE &&
			ev->type != OF_EV_DROPSHIP)
			continue;
		nlen = strlen(ev->name);
		if (_stricmp(enc_name, ev->name) == 0 ||
			(_strnicmp(enc_name, ev->name, nlen) == 0 && _strnicmp(enc_name + nlen, "_w", 2) == 0))
		{
			if (ev->type == OF_EV_FIREFIGHT_WAVE || ev->type == OF_EV_DROPSHIP || ev->start_trigger != 1)
				return 1;
		}
	}
	return 0;
}
