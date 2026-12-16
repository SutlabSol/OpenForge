/*
 * OPENFORGE_EVENTS_COMPILE.C
 *
 * Compiles Guided Event Markers & Welded Child Kits into struct openforge_mission_state
 * entries (trigger volumes, AI encounters, squads, command lists, dropship routes,
 * camera points, cutscene flags, named objects) + 100% vanilla OpenCE v609 HaloScript
 * supporting SP / Co-op, Multiplayer (host-guarded AI + relay sync), and Firefight.
 */

#include "cseries.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_mission.h"
#include "openforge_hs_gen.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ev_hsc_acc
{
	char *buf;
	size_t len;
	size_t cap;
	int truncated;
};

static void ev_hsc_printf(struct ev_hsc_acc *a, char const *fmt, ...)
{
	va_list ap;
	int w;
	if (!a || !a->buf || a->cap == 0 || a->len + 1 >= a->cap)
	{
		if (a) a->truncated = 1;
		return;
	}
	va_start(ap, fmt);
	w = vsnprintf(a->buf + a->len, a->cap - a->len, fmt, ap);
	va_end(ap);
	if (w < 0)
		return;
	if ((size_t)w >= a->cap - a->len)
	{
		a->len = a->cap - 1;
		a->buf[a->len] = '\0';
		a->truncated = 1;
	}
	else
	{
		a->len += (size_t)w;
	}
}

static char const *squad_preset_actor_tag(int preset)
{
	switch (preset)
	{
	case OF_EV_AI_SQUAD_GRUNTS:     return "characters\\grunt\\grunt_minor";
	case OF_EV_AI_SQUAD_JACKALS:    return "characters\\jackal\\jackal_minor";
	case OF_EV_AI_SQUAD_HUNTERS:    return "characters\\hunter\\hunter";
	case OF_EV_AI_SQUAD_FLOOD:      return "characters\\floodcombat_human\\floodcombat_human";
	case OF_EV_AI_SQUAD_MARINES:    return "characters\\marine\\marine_armored";
	case OF_EV_AI_SQUAD_SENTINELS:  return "characters\\sentinel\\sentinel";
	case OF_EV_AI_SQUAD_MIXED_COVN: return "characters\\elite\\elite_minor";
	case OF_EV_AI_SQUAD_COVN_ELITE:
	default:                        return "characters\\elite\\elite_combat_rifle";
	}
}

static int squad_preset_team_index(int preset, int team_mode)
{
	if (team_mode == 1)
		return 1; /* player/human ally */
	switch (preset)
	{
	case OF_EV_AI_SQUAD_MARINES:   return 1;
	case OF_EV_AI_SQUAD_FLOOD:     return 3;
	case OF_EV_AI_SQUAD_SENTINELS: return 4;
	default:                       return 2; /* covenant */
	}
}

static char const *ff_pattern_actor_tag(int pattern, int squad_slot)
{
	switch (pattern)
	{
	case OF_EV_FF_PATTERN_FLOOD:
		return squad_slot == 0 ? "characters\\floodcombat_human\\floodcombat_human" : "characters\\flood_infection\\flood_infection";
	case OF_EV_FF_PATTERN_MIXED:
		return squad_slot == 0 ? "characters\\elite\\elite_major" : "characters\\jackal\\jackal_major";
	case OF_EV_FF_PATTERN_BOSS:
		return squad_slot == 0 ? "characters\\hunter\\hunter" : "characters\\elite\\elite_combat_rifle";
	case OF_EV_FF_PATTERN_COVN:
	default:
		return squad_slot == 0 ? "characters\\elite\\elite_combat_rifle" : "characters\\grunt\\grunt_minor";
	}
}

int openforge_events_detect_context_mode(void)
{
	struct openforge_mission_state const *ms = openforge_mission_get();
	struct scenario *scen;
	if (ms && ms->map_mode == OF_MODE_FIREFIGHT)
		return OF_EV_CTX_FF;
	if (forge_is_multiplayer_session())
		return OF_EV_CTX_MP;
	if (ms && ms->scenario_type_override == 1)
		return OF_EV_CTX_MP;
	if (ms && ms->scenario_type_override == 0)
		return OF_EV_CTX_SP;
	scen = global_scenario_try_and_get();
	if (scen && scen->type == 1 /* _scenario_type_multiplayer */)
		return OF_EV_CTX_MP;
	return OF_EV_CTX_SP;
}

char const *openforge_events_context_label(int ctx_mode)
{
	switch (ctx_mode)
	{
	case OF_EV_CTX_SP: return "SP / CO-OP";
	case OF_EV_CTX_MP: return "MULTIPLAYER";
	case OF_EV_CTX_FF: return "FIREFIGHT";
	default:           return "AUTO";
	}
}

/* ---------- Scenario Slot Allocators */

static int alloc_trig_vol(
	struct openforge_mission_state *dst,
	char const *name,
	float const pos[3],
	float const half_ext[3],
	float yaw)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		if (!dst->volumes[i].active || _stricmp(dst->volumes[i].name, name) == 0)
		{
			struct openforge_trigger_volume_entry *v = &dst->volumes[i];
			memset(v, 0, sizeof(*v));
			v->active = 1;
			snprintf(v->name, sizeof(v->name), "%s", name);
			v->pos[0] = pos[0];
			v->pos[1] = pos[1];
			v->pos[2] = pos[2];
			/* Convert half-extents to full scenario trigger volume extents */
			v->extents[0] = (half_ext && half_ext[0] > 0.25f) ? (half_ext[0] * 2.0f) : 8.0f;
			v->extents[1] = (half_ext && half_ext[1] > 0.25f) ? (half_ext[1] * 2.0f) : 8.0f;
			v->extents[2] = (half_ext && half_ext[2] > 0.25f) ? (half_ext[2] * 2.0f) : 5.0f;
			v->yaw = yaw;
			return i;
		}
	}
	return -1;
}

static int alloc_flag(struct openforge_mission_state *dst, char const *name, float const pos[3], float yaw)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_FLAGS; i++)
	{
		if (!dst->flags[i].active || _stricmp(dst->flags[i].name, name) == 0)
		{
			struct openforge_cutscene_flag_entry *fl = &dst->flags[i];
			memset(fl, 0, sizeof(*fl));
			fl->active = 1;
			snprintf(fl->name, sizeof(fl->name), "%s", name);
			fl->pos[0] = pos[0];
			fl->pos[1] = pos[1];
			fl->pos[2] = pos[2];
			fl->yaw = yaw;
			return i;
		}
	}
	return -1;
}

static int alloc_cam_point(
	struct openforge_mission_state *dst,
	char const *name,
	float const pos[3],
	float yaw,
	float fov,
	int linger_ticks)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
	{
		if (!dst->cam_points[i].active || _stricmp(dst->cam_points[i].name, name) == 0)
		{
			struct openforge_cam_point_entry *cp = &dst->cam_points[i];
			memset(cp, 0, sizeof(*cp));
			cp->active = 1;
			snprintf(cp->name, sizeof(cp->name), "%s", name);
			cp->pos[0] = pos[0];
			cp->pos[1] = pos[1];
			cp->pos[2] = pos[2];
			cp->yaw = yaw;
			cp->fov = (fov >= 20.0f && fov <= 120.0f) ? fov : 70.0f;
			cp->move_ticks = 45;
			cp->linger_ticks = (linger_ticks > 0) ? linger_ticks : 90;
			cp->audio_clip_idx = -1;
			return i;
		}
	}
	return -1;
}

static int alloc_named_obj(
	struct openforge_mission_state *dst,
	char const *name,
	int obj_type,
	float const pos[3])
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		if (!dst->named_objects[i].active || _stricmp(dst->named_objects[i].name, name) == 0)
		{
			struct openforge_named_object_entry *no = &dst->named_objects[i];
			memset(no, 0, sizeof(*no));
			no->active = 1;
			snprintf(no->name, sizeof(no->name), "%s", name);
			no->object_type = obj_type;
			no->match_pos[0] = pos[0];
			no->match_pos[1] = pos[1];
			no->match_pos[2] = pos[2];
			return i;
		}
	}
	return -1;
}

static struct of_event_child const *find_first_child(int ev_idx, int role)
{
	int i, total = OPENFORGE_MAX_EVENT_CHILDREN;
	for (i = 0; i < total; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && (int)c->role == role)
			return c;
	}
	return NULL;
}

static void make_sub_name(char const *base, char const *suffix, char *out, size_t out_sz)
{
	char stem[24];
	size_t slen = strlen(suffix);
	size_t max_base = (out_sz > slen + 1 && 31 > slen) ? (31 - slen) : 16;
	snprintf(stem, sizeof(stem), "%s", base ? base : "ev");
	if (strlen(stem) > max_base)
		stem[max_base] = '\0';
	snprintf(out, out_sz, "%s%s", stem, suffix);
}

static int ensure_event_trigger_vol(
	struct openforge_mission_state *dst,
	int ev_idx,
	struct of_event_def const *ev,
	char *out_vol_name,
	size_t out_sz)
{
	struct of_event_child const *box = find_first_child(ev_idx, OF_EVC_TRIGGER_BOX);
	float def_half[3] = { 4.0f, 4.0f, 2.5f };
	make_sub_name(ev->name, "_trg", out_vol_name, out_sz);
	if (box)
		return alloc_trig_vol(dst, out_vol_name, box->pos, box->half_extents, box->yaw);
	return alloc_trig_vol(dst, out_vol_name, ev->pos, def_half, ev->yaw);
}

static int alloc_patrol_cmd_list(struct openforge_mission_state *dst, int ev_idx, char const *name)
{
	struct of_event_child const *wps[OPENFORGE_MAX_CMD_ATOMS];
	int wc = 0, i, j, slot = -1;
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && wc < OPENFORGE_MAX_CMD_ATOMS - 1; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && c->role == OF_EVC_PATROL_WAYPOINT)
			wps[wc++] = c;
	}
	if (wc == 0)
		return -1;

	for (i = 0; i < wc - 1; i++)
	{
		for (j = i + 1; j < wc; j++)
		{
			if (wps[j]->order_index < wps[i]->order_index)
			{
				struct of_event_child const *tmp = wps[i];
				wps[i] = wps[j];
				wps[j] = tmp;
			}
		}
	}

	for (i = 0; i < OPENFORGE_MAX_CMD_LISTS; i++)
	{
		if (!dst->cmd_lists[i].active)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return -1;

	{
		struct openforge_ai_cmd_list_entry *cl = &dst->cmd_lists[slot];
		memset(cl, 0, sizeof(*cl));
		cl->active = 1;
		snprintf(cl->name, sizeof(cl->name), "%s", name);
		for (i = 0; i < wc; i++)
		{
			cl->atoms[i].active = 1;
			cl->atoms[i].atom_type = 0; /* go_to */
			cl->atoms[i].pos[0] = wps[i]->pos[0];
			cl->atoms[i].pos[1] = wps[i]->pos[1];
			cl->atoms[i].pos[2] = wps[i]->pos[2];
			cl->atoms[i].param1 = 0.0f;
		}
		if (wc < OPENFORGE_MAX_CMD_ATOMS)
		{
			cl->atoms[wc].active = 1;
			cl->atoms[wc].atom_type = 4; /* loop */
		}
	}
	return slot;
}

static void add_spawn_to_squad(
	struct openforge_ai_squad_entry *sq,
	char const *sq_name,
	char const *actor_path,
	int count,
	float const pos[3],
	float yaw,
	int cmd_list_idx,
	int initial_state)
{
	int si;
	if (!sq->active)
	{
		memset(sq, 0, sizeof(*sq));
		sq->active = 1;
		snprintf(sq->name, sizeof(sq->name), "%s", sq_name);
		snprintf(sq->actor_tag_path, sizeof(sq->actor_tag_path), "%s", actor_path);
		sq->min_count = count;
		sq->max_count = count;
		sq->initial_state = initial_state;
		sq->default_state = initial_state;
		sq->reinforce_channel = -1;
		sq->ambient_target_enc = -1;
		for (si = 0; si < OF_DIFF_COUNT; si++)
		{
			sq->diff[si].enabled = 1;
			sq->diff[si].count = count;
			snprintf(sq->diff[si].actor_tag_path, sizeof(sq->diff[si].actor_tag_path), "%s", actor_path);
		}
	}
	else
	{
		sq->max_count += count;
		for (si = 0; si < OF_DIFF_COUNT; si++)
			sq->diff[si].count += count;
	}

	if (sq->start_count < OPENFORGE_MAX_START_LOCS)
	{
		struct openforge_ai_start_loc *sl = &sq->starts[sq->start_count++];
		sl->active = 1;
		sl->pos[0] = pos[0];
		sl->pos[1] = pos[1];
		sl->pos[2] = pos[2];
		sl->facing = yaw;
		sl->command_list_idx = cmd_list_idx;
	}
}

static int alloc_encounter_for_event(
	struct openforge_mission_state *dst,
	int ev_idx,
	struct of_event_def const *ev,
	char const *enc_name)
{
	int slot = -1, i, cmd_idx = -1, fcnt = 0;
	int init_state = 2; /* attacking/alert */
	struct openforge_ai_encounter_entry *e;
	int custom_sq_cursor = 2;
	int primary_added = 0;

	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		if (!dst->encounters[i].active || _stricmp(dst->encounters[i].name, enc_name) == 0)
		{
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return -1;

	if (ev->behavior == OF_EV_AI_BEHAVIOR_DEFEND)
		init_state = 1; /* guarding */
	else if (ev->behavior == OF_EV_AI_BEHAVIOR_PATROL)
	{
		char cmd_name[32];
		make_sub_name(enc_name, "_cmd", cmd_name, sizeof(cmd_name));
		cmd_idx = alloc_patrol_cmd_list(dst, ev_idx, cmd_name);
		init_state = 1;
	}

	e = &dst->encounters[slot];
	memset(e, 0, sizeof(*e));
	e->active = 1;
	snprintf(e->name, sizeof(e->name), "%s", enc_name);
	e->team_index = squad_preset_team_index(
		ev->type == OF_EV_FIREFIGHT_WAVE ? OF_EV_AI_SQUAD_COVN_ELITE : ev->squad_preset,
		ev->team_mode);
	e->bsp_index = 0;

	/* Collect all OF_EVC_ENEMY_SPAWN & OF_EVC_SQUAD_B_SPAWN children (including [C]-copied points) */
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		int sq_idx, cnt;
		char const *tag;
		char sq_name[32];
		if (!c || c->event_idx != ev_idx)
			continue;
		if (c->role != OF_EVC_ENEMY_SPAWN && c->role != OF_EVC_SQUAD_B_SPAWN)
			continue;

		cnt = c->override_mode && c->custom_count > 0 ? (int)c->custom_count : (ev->spawn_count > 0 ? (int)ev->spawn_count : 3);
		if (ev->type == OF_EV_FIREFIGHT_WAVE && !c->override_mode)
		{
			tag = ff_pattern_actor_tag(ev->squad_preset, c->role == OF_EVC_SQUAD_B_SPAWN ? 1 : 0);
		}
		else if (c->override_mode)
		{
			tag = squad_preset_actor_tag(c->custom_squad_preset);
		}
		else
		{
			tag = squad_preset_actor_tag(c->role == OF_EVC_SQUAD_B_SPAWN ? ev->squad_b_preset : ev->squad_preset);
		}

		if (c->override_mode && c->custom_squad_preset != ev->squad_preset && custom_sq_cursor < OPENFORGE_MAX_SQUADS_PER_ENC)
		{
			sq_idx = custom_sq_cursor++;
			snprintf(sq_name, sizeof(sq_name), "sq_c%d", sq_idx);
		}
		else if (c->role == OF_EVC_SQUAD_B_SPAWN)
		{
			sq_idx = 1;
			snprintf(sq_name, sizeof(sq_name), "sq_b");
		}
		else
		{
			sq_idx = 0;
			snprintf(sq_name, sizeof(sq_name), "sq_a");
		}

		add_spawn_to_squad(&e->squads[sq_idx], sq_name, tag, cnt, c->pos, c->yaw, cmd_idx, init_state);
		primary_added++;
	}

	/* Fallback spawn at Core position if user deleted every spawn child */
	if (primary_added == 0)
	{
		float def_pos[3] = { ev->pos[0] + 3.0f, ev->pos[1], ev->pos[2] };
		char const *tag = (ev->type == OF_EV_FIREFIGHT_WAVE)
			? ff_pattern_actor_tag(ev->squad_preset, 0)
			: squad_preset_actor_tag(ev->squad_preset);
		add_spawn_to_squad(&e->squads[0], "sq_a", tag,
			ev->spawn_count > 0 ? (int)ev->spawn_count : 3,
			def_pos, ev->yaw, cmd_idx, init_state);
	}

	/* Collect firing positions */
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && fcnt < OPENFORGE_MAX_FIRE_POS; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (!c || c->event_idx != ev_idx || c->role != OF_EVC_FIRING_POS)
			continue;
		e->fire_pos[fcnt].active = 1;
		e->fire_pos[fcnt].pos[0] = c->pos[0];
		e->fire_pos[fcnt].pos[1] = c->pos[1];
		e->fire_pos[fcnt].pos[2] = c->pos[2];
		e->fire_pos[fcnt].group_letter = 0;
		fcnt++;
	}
	if (fcnt == 0)
	{
		e->fire_pos[0].active = 1;
		e->fire_pos[0].pos[0] = ev->pos[0];
		e->fire_pos[0].pos[1] = ev->pos[1];
		e->fire_pos[0].pos[2] = ev->pos[2];
		e->fire_pos[0].group_letter = 0;
	}
	return slot;
}

static void emit_on_complete_actions(
	struct openforge_mission_state *dst,
	int ev_idx,
	struct of_event_def const *ev,
	struct ev_hsc_acc *a,
	int ctx,
	char const *indent)
{
	if (ev->on_complete == OF_EV_ONCOMP_CHAIN_NEXT && ev->chain_next_event >= 0)
	{
		struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
		if (nxt && nxt->enabled && (ctx != OF_EV_CTX_MP || nxt->type != OF_EV_CUTSCENE_FLOW))
		{
			char next_scr[32];
			make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
			ev_hsc_printf(a, "%s(wake %s)\n", indent, next_scr);
		}
	}
	else if (ev->on_complete == OF_EV_ONCOMP_NAV)
	{
		struct of_event_child const *nf = find_first_child(ev_idx, OF_EVC_NAV_FLAG);
		char nav_name[32];
		float npos[3] = { ev->pos[0], ev->pos[1], ev->pos[2] + 1.5f };
		make_sub_name(ev->name, "_nav", nav_name, sizeof(nav_name));
		alloc_flag(dst, nav_name, nf ? nf->pos : npos, nf ? nf->yaw : ev->yaw);
		ev_hsc_printf(a, "%s(activate_team_nav_point_flag default player \"%s\" 0.60)\n", indent, nav_name);
	}
	else if (ev->on_complete == OF_EV_ONCOMP_DOOR_OPEN)
	{
		struct of_event_child const *tgt = find_first_child(ev_idx, OF_EVC_TARGET_OBJECT);
		char dr_name[32];
		float const *dpos = tgt ? tgt->pos : ev->pos;
		make_sub_name(ev->name, "_dr", dr_name, sizeof(dr_name));
		alloc_named_obj(dst, dr_name, 7 /* machine */, dpos);
		ev_hsc_printf(a, "%s(device_set_position %s 1.000)\n", indent, dr_name);
	}
	else if (ev->on_complete == OF_EV_ONCOMP_CHECKPOINT && ctx != OF_EV_CTX_MP)
	{
		ev_hsc_printf(a, "%s(game_save_no_timeout)\n", indent);
	}
	else if (ev->on_complete == OF_EV_ONCOMP_GAME_WON && ctx != OF_EV_CTX_MP)
	{
		ev_hsc_printf(a, "%s(game_won)\n", indent);
	}
}

static void emit_host_clear_wait_and_complete(
	struct openforge_mission_state *dst,
	int ev_idx,
	struct of_event_def const *ev,
	char const *enc_name,
	struct ev_hsc_acc *a,
	int ctx)
{
	if (ev->on_complete == OF_EV_ONCOMP_NONE)
		return;
	if (ctx == OF_EV_CTX_MP)
	{
		/* Guard MP clients (whose ai_living_count is always 0) so only Host waits & fires clear action */
		ev_hsc_printf(a, "  (if (> (ai_living_count \"%s\") 0)\n", enc_name);
		ev_hsc_printf(a, "    (begin\n");
		ev_hsc_printf(a, "      (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", enc_name);
		emit_on_complete_actions(dst, ev_idx, ev, a, ctx, "      ");
		ev_hsc_printf(a, "    )\n");
		ev_hsc_printf(a, "  )\n");
	}
	else
	{
		ev_hsc_printf(a, "  (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", enc_name);
		emit_on_complete_actions(dst, ev_idx, ev, a, ctx, "  ");
	}
}

static int compile_single_event(
	int ev_idx,
	struct openforge_mission_state *dst,
	struct ev_hsc_acc *a,
	int ctx,
	char *err_buf,
	size_t err_sz)
{
	struct of_event_def const *ev = openforge_events_get(ev_idx);
	char run_scr[32], boot_scr[32], trig_name[32];

	if (!ev || !ev->enabled)
		return 1;

	if (ev->type == OF_EV_CUTSCENE_FLOW && ctx == OF_EV_CTX_MP)
	{
		if (err_buf && err_sz > 0)
		{
			snprintf(err_buf, err_sz,
				"Event '%s': Cutscene / Mission Flow is SP / Co-op only (not supported in Multiplayer)",
				ev->name);
		}
		return 0;
	}

	make_sub_name(ev->name, "_run", run_scr, sizeof(run_scr));
	make_sub_name(ev->name, "_boot", boot_scr, sizeof(boot_scr));

	switch (ev->type)
	{
	case OF_EV_TRIGGER_ZONE:
	{
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		ev_hsc_printf(a, "(script %s %s\n",
			ev->trig_mode == OF_EV_TRIG_REPEAT ? "continuous" : "dormant",
			run_scr);
		if (ev->trig_mode == OF_EV_TRIG_REPEAT)
		{
			ev_hsc_printf(a, "  (sleep 15)\n");
			ev_hsc_printf(a, "  (if (volume_test_objects \"%s\" (players))\n", trig_name);
			ev_hsc_printf(a, "    (begin\n");
		}
		else
		{
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
		}
		if (ev->delay_sec > 0)
			ev_hsc_printf(a, "      (sleep %d)\n", (int)ev->delay_sec * 30);

		if (ev->trig_action == OF_EV_ACT_TELEPORT)
		{
			struct of_event_child const *tp = find_first_child(ev_idx, OF_EVC_TELEPORT_DEST);
			char fl_name[32];
			float fpos[3] = { ev->pos[0] + 6.0f, ev->pos[1], ev->pos[2] };
			make_sub_name(ev->name, "_tp", fl_name, sizeof(fl_name));
			alloc_flag(dst, fl_name, tp ? tp->pos : fpos, tp ? tp->yaw : ev->yaw);
			ev_hsc_printf(a, "      (object_teleport (unit (list_get (players) 0)) \"%s\")\n", fl_name);
		}
		else if ((ev->trig_action == OF_EV_ACT_NEXT_EV || ev->trig_action == OF_EV_ACT_SPAWN_AI) &&
			ev->chain_next_event >= 0)
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
			if (nxt && nxt->enabled && (ctx != OF_EV_CTX_MP || nxt->type != OF_EV_CUTSCENE_FLOW))
			{
				char next_scr[32];
				make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
				ev_hsc_printf(a, "      (wake %s)\n", next_scr);
			}
		}
		else
		{
			ev_hsc_printf(a, "      (show_hud_help_text true)\n");
		}

		if (ev->trig_mode == OF_EV_TRIG_REPEAT)
		{
			ev_hsc_printf(a, "      (sleep 90)\n");
			ev_hsc_printf(a, "    )\n");
			ev_hsc_printf(a, "  )\n");
		}
		ev_hsc_printf(a, ")\n");
		if (ev->trig_mode == OF_EV_TRIG_ONCE)
			ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_AI_ENCOUNTER:
	case OF_EV_FIREFIGHT_WAVE:
	{
		int waves = (ev->max_waves >= 1 && ev->max_waves <= 10) ? (int)ev->max_waves : 1;
		int w;
		alloc_encounter_for_event(dst, ev_idx, ev, ev->name);
		if (ev->type == OF_EV_AI_ENCOUNTER && ev->start_trigger == 0)
			ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		if (ev->type == OF_EV_AI_ENCOUNTER && ev->start_trigger == 0)
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);

		for (w = 0; w < waves; w++)
		{
			if (w > 0)
			{
				if (ctx == OF_EV_CTX_MP)
				{
					ev_hsc_printf(a, "  (if (> (ai_living_count \"%s\") 0)\n", ev->name);
					ev_hsc_printf(a, "    (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ev->name);
					ev_hsc_printf(a, "  )\n");
				}
				else
				{
					ev_hsc_printf(a, "  (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ev->name);
				}
				ev_hsc_printf(a, "  (sleep %d)\n", (ev->wave_delay_sec > 0 ? (int)ev->wave_delay_sec : 6) * 30);
			}
			ev_hsc_printf(a, "  (ai_place \"%s\")\n", ev->name);
			if (ev->behavior == OF_EV_AI_BEHAVIOR_HUNT)
				ev_hsc_printf(a, "  (ai_magically_see_players \"%s\")\n", ev->name);
		}
		emit_host_clear_wait_and_complete(dst, ev_idx, ev, ev->name, a, ctx);
		ev_hsc_printf(a, ")\n");
		if (ev->type == OF_EV_FIREFIGHT_WAVE || ev->start_trigger != 2)
			ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_DROPSHIP:
	{
		char rec_name[32], ship_name[32];
		int ri = -1, i;
		struct of_event_child const *wps[OPENFORGE_MAX_ROUTE_WAYPOINTS];
		int wc = 0;

		alloc_encounter_for_event(dst, ev_idx, ev, ev->name);
		if (ev->start_trigger == 0)
			ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));

		make_sub_name(ev->name, "_rec", rec_name, sizeof(rec_name));
		make_sub_name(ev->name, "_ship", ship_name, sizeof(ship_name));

		for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && wc < OPENFORGE_MAX_ROUTE_WAYPOINTS; i++)
		{
			struct of_event_child const *c = openforge_events_child(i);
			if (c && (c->event_idx == ev_idx) &&
				(c->role == OF_EVC_PATROL_WAYPOINT || c->role == OF_EVC_DROPSHIP_STOP))
				wps[wc++] = c;
		}
		for (i = 0; i < wc - 1; i++)
		{
			int j;
			for (j = i + 1; j < wc; j++)
			{
				int o_i = (int)wps[i]->order_index + (wps[i]->role == OF_EVC_DROPSHIP_STOP ? 100 : (wps[i]->order_index > 0 ? 200 : 0));
				int o_j = (int)wps[j]->order_index + (wps[j]->role == OF_EVC_DROPSHIP_STOP ? 100 : (wps[j]->order_index > 0 ? 200 : 0));
				if (o_j < o_i)
				{
					struct of_event_child const *tmp = wps[i];
					wps[i] = wps[j];
					wps[j] = tmp;
				}
			}
		}

		for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
		{
			if (!dst->routes[i].active) { ri = i; break; }
		}
		if (ri >= 0)
		{
			struct openforge_dropship_route *r = &dst->routes[ri];
			memset(r, 0, sizeof(*r));
			r->active = 1;
			snprintf(r->name, sizeof(r->name), "%s", rec_name);
			snprintf(r->vehicle_object_name, sizeof(r->vehicle_object_name), "%s", ship_name);
			snprintf(r->vehicle_tag_path, sizeof(r->vehicle_tag_path), "%s",
				ev->ship_kind == OF_EV_SHIP_PELICAN ? "vehicles\\pelican\\pelican" : "vehicles\\c_dropship\\c_dropship");
			snprintf(r->seat_name, sizeof(r->seat_name), "passenger");
			snprintf(r->cargo_encounter, sizeof(r->cargo_encounter), "%s", ev->name);
			r->is_flying = 1;
			r->delete_at_end = 1;
			r->unload_mode = 0;
			if (wc >= 2)
			{
				for (i = 0; i < wc; i++)
				{
					r->waypoints[i].pos[0] = wps[i]->pos[0];
					r->waypoints[i].pos[1] = wps[i]->pos[1];
					r->waypoints[i].pos[2] = wps[i]->pos[2];
					r->waypoints[i].speed = 14.0f;
					r->waypoints[i].unload_here = (wps[i]->role == OF_EVC_DROPSHIP_STOP);
					r->waypoints[i].hover_seconds = r->waypoints[i].unload_here ?
						(float)(ev->ship_unload_wait_sec > 0 ? ev->ship_unload_wait_sec : 5) : 0.0f;
				}
				r->waypoint_count = wc;
			}
			else
			{
				r->waypoint_count = 3;
				r->waypoints[0].pos[0] = ev->pos[0] - 8.0f; r->waypoints[0].pos[1] = ev->pos[1]; r->waypoints[0].pos[2] = ev->pos[2] + 8.0f; r->waypoints[0].speed = 14.0f;
				r->waypoints[1].pos[0] = ev->pos[0];        r->waypoints[1].pos[1] = ev->pos[1]; r->waypoints[1].pos[2] = ev->pos[2] + 3.5f; r->waypoints[1].speed = 10.0f; r->waypoints[1].unload_here = 1; r->waypoints[1].hover_seconds = 5.0f;
				r->waypoints[2].pos[0] = ev->pos[0] + 8.0f; r->waypoints[2].pos[1] = ev->pos[1]; r->waypoints[2].pos[2] = ev->pos[2] + 8.0f; r->waypoints[2].speed = 14.0f;
			}
		}

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		if (ev->start_trigger == 0)
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
		ev_hsc_printf(a, "  (object_create_anew %s)\n", ship_name);
		ev_hsc_printf(a, "  (ai_place \"%s\")\n", ev->name);
		ev_hsc_printf(a, "  (vehicle_load_magic %s \"passenger\" (ai_actors \"%s\"))\n", ship_name, ev->name);
		ev_hsc_printf(a, "  (recording_play_and_delete %s \"%s\")\n", ship_name, rec_name);
		ev_hsc_printf(a, "  (sleep %d)\n", ((int)ev->ship_unload_wait_sec + 3) * 30);
		ev_hsc_printf(a, "  (vehicle_unload %s \"passenger\")\n", ship_name);
		emit_host_clear_wait_and_complete(dst, ev_idx, ev, ev->name, a, ctx);
		ev_hsc_printf(a, ")\n");
		if (ev->start_trigger != 2)
			ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_DOOR_SWITCH:
	{
		struct of_event_child const *tgt = find_first_child(ev_idx, OF_EVC_TARGET_OBJECT);
		char dr_name[32];
		float dpos[3] = { ev->pos[0] + 2.5f, ev->pos[1], ev->pos[2] };
		if (ev->linked_object_live_idx >= 0 && ev->linked_object_live_idx < g_forge.live_instance_count &&
			g_forge.live_instances[ev->linked_object_live_idx].active)
		{
			dpos[0] = g_forge.live_instances[ev->linked_object_live_idx].x;
			dpos[1] = g_forge.live_instances[ev->linked_object_live_idx].y;
			dpos[2] = g_forge.live_instances[ev->linked_object_live_idx].z;
		}
		else
		{
			int32_t nearest_door;
			if (tgt)
			{
				dpos[0] = tgt->pos[0]; dpos[1] = tgt->pos[1]; dpos[2] = tgt->pos[2];
			}
			nearest_door = openforge_events_pick_nearest_door(dpos, 10.0f);
			if (nearest_door >= 0 && nearest_door < g_forge.live_instance_count &&
				g_forge.live_instances[nearest_door].active)
			{
				dpos[0] = g_forge.live_instances[nearest_door].x;
				dpos[1] = g_forge.live_instances[nearest_door].y;
				dpos[2] = g_forge.live_instances[nearest_door].z;
			}
		}

		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		make_sub_name(ev->name, "_dr", dr_name, sizeof(dr_name));
		alloc_named_obj(dst, dr_name, 7 /* machine */, dpos);

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
		if (ev->door_action == OF_EV_DOOR_LOCK)
		{
			ev_hsc_printf(a, "  (device_operates_automatically_set %s false)\n", dr_name);
			ev_hsc_printf(a, "  (device_set_position %s 0.000)\n", dr_name);
		}
		else if (ev->door_action == OF_EV_DOOR_CLOSE)
		{
			ev_hsc_printf(a, "  (device_set_position %s 0.000)\n", dr_name);
		}
		else if (ev->door_action == OF_EV_DOOR_TOGGLE)
		{
			ev_hsc_printf(a, "  (if (>= (device_get_position %s) 0.5)\n", dr_name);
			ev_hsc_printf(a, "    (device_set_position %s 0.000)\n", dr_name);
			ev_hsc_printf(a, "    (device_set_position %s 1.000)\n", dr_name);
			ev_hsc_printf(a, "  )\n");
		}
		else
		{
			ev_hsc_printf(a, "  (device_set_position %s 1.000)\n", dr_name);
		}
		if (ev->chain_next_event >= 0)
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
			if (nxt && nxt->enabled && (ctx != OF_EV_CTX_MP || nxt->type != OF_EV_CUTSCENE_FLOW))
			{
				char next_scr[32];
				make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
				ev_hsc_printf(a, "  (wake %s)\n", next_scr);
			}
		}
		ev_hsc_printf(a, ")\n");
		ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_OBJECTIVE_NAV:
	{
		struct of_event_child const *nf = find_first_child(ev_idx, OF_EVC_NAV_FLAG);
		char nav_name[32];
		float npos[3] = { ev->pos[0], ev->pos[1], ev->pos[2] + 1.8f };
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		make_sub_name(ev->name, "_nav", nav_name, sizeof(nav_name));
		alloc_flag(dst, nav_name, nf ? nf->pos : npos, nf ? nf->yaw : ev->yaw);

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		if (ev->obj_kind == OF_EV_OBJ_KIND_CLEAR_NAV)
		{
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
			ev_hsc_printf(a, "  (deactivate_team_nav_point_flag player \"%s\")\n", nav_name);
		}
		else
		{
			ev_hsc_printf(a, "  (activate_team_nav_point_flag default player \"%s\" 0.60)\n", nav_name);
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
			ev_hsc_printf(a, "  (deactivate_team_nav_point_flag player \"%s\")\n", nav_name);
		}
		ev_hsc_printf(a, ")\n");
		ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_CUTSCENE_FLOW:
	{
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
		if (ev->flow_kind == OF_EV_FLOW_CHECKPOINT)
		{
			ev_hsc_printf(a, "  (game_save_no_timeout)\n");
		}
		else if (ev->flow_kind == OF_EV_FLOW_BSP_SWITCH)
		{
			ev_hsc_printf(a, "  (switch_bsp %d)\n", (int)ev->bsp_index);
		}
		else if (ev->flow_kind == OF_EV_FLOW_WIN_LEVEL)
		{
			ev_hsc_printf(a, "  (game_won)\n");
		}
		else if (ev->flow_kind == OF_EV_FLOW_TITLE_CARD)
		{
			ev_hsc_printf(a, "  (cinematic_show_letterbox true)\n");
			ev_hsc_printf(a, "  (sleep %d)\n", ev->fade_ticks > 0 ? (int)ev->fade_ticks : 60);
			ev_hsc_printf(a, "  (cinematic_show_letterbox false)\n");
		}
		else
		{
			struct of_event_child const *cams[OPENFORGE_MAX_CAM_POINTS];
			int cc = 0, i, j;
			for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && cc < OPENFORGE_MAX_CAM_POINTS; i++)
			{
				struct of_event_child const *c = openforge_events_child(i);
				if (c && c->event_idx == ev_idx && c->role == OF_EVC_CAMERA_POINT)
					cams[cc++] = c;
			}
			for (i = 0; i < cc - 1; i++)
			{
				for (j = i + 1; j < cc; j++)
				{
					if (cams[j]->order_index < cams[i]->order_index)
					{
						struct of_event_child const *tmp = cams[i];
						cams[i] = cams[j];
						cams[j] = tmp;
					}
				}
			}
			ev_hsc_printf(a, "  (cinematic_start)\n");
			ev_hsc_printf(a, "  (cinematic_show_letterbox true)\n");
			ev_hsc_printf(a, "  (camera_control true)\n");
			for (i = 0; i < cc; i++)
			{
				char cam_name[32], sfx[8];
				snprintf(sfx, sizeof(sfx), "_c%d", i);
				make_sub_name(ev->name, sfx, cam_name, sizeof(cam_name));
				alloc_cam_point(dst, cam_name, cams[i]->pos, cams[i]->yaw, cams[i]->fov_deg, cams[i]->hold_ticks);
				ev_hsc_printf(a, "  (camera_set \"%s\" 45)\n", cam_name);
				ev_hsc_printf(a, "  (sleep %u)\n", (unsigned)(cams[i]->hold_ticks > 0 ? cams[i]->hold_ticks : 90));
			}
			ev_hsc_printf(a, "  (camera_control false)\n");
			ev_hsc_printf(a, "  (cinematic_show_letterbox false)\n");
			ev_hsc_printf(a, "  (cinematic_stop)\n");
		}
		if (ev->chain_next_event >= 0)
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
			if (nxt && nxt->enabled)
			{
				char next_scr[32];
				make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
				ev_hsc_printf(a, "  (wake %s)\n", next_scr);
			}
		}
		ev_hsc_printf(a, ")\n");
		ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	case OF_EV_ITEM_VEHICLE:
	{
		struct of_event_child const *tgt = find_first_child(ev_idx, OF_EVC_TARGET_OBJECT);
		char itm_name[32];
		float ipos[3] = { ev->pos[0] + 2.5f, ev->pos[1], ev->pos[2] };
		int obj_type = (ev->spawn_preset <= OF_EV_SPAWN_SCORPION) ? 1 : (ev->spawn_preset == OF_EV_SPAWN_WEAPONS ? 2 : 3);
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		make_sub_name(ev->name, "_itm", itm_name, sizeof(itm_name));
		alloc_named_obj(dst, itm_name, obj_type, tgt ? tgt->pos : ipos);

		ev_hsc_printf(a, "(script %s %s\n",
			ev->respawn_sec > 0 ? "continuous" : "dormant",
			run_scr);
		if (ev->spawn_trigger == 1 && ev->respawn_sec == 0)
			ev_hsc_printf(a, "  (sleep_until (volume_test_objects \"%s\" (players)) 5)\n", trig_name);
		ev_hsc_printf(a, "  (object_create_anew %s)\n", itm_name);
		if (ev->respawn_sec > 0)
			ev_hsc_printf(a, "  (sleep %d)\n", (int)ev->respawn_sec * 30);
		ev_hsc_printf(a, ")\n");
		if (ev->spawn_trigger != 2 && ev->respawn_sec == 0)
			ev_hsc_printf(a, "(script startup %s (wake %s))\n", boot_scr, run_scr);
		break;
	}

	default:
		break;
	}
	return 1;
}

int openforge_events_compile_all(
	struct openforge_mission_state *dst_mission,
	char *extra_hsc_out,
	size_t extra_hsc_cap,
	int ctx_mode,
	char *err_buf,
	size_t err_sz)
{
	struct ev_hsc_acc acc;
	int ctx = (ctx_mode == OF_EV_CTX_AUTO) ? openforge_events_detect_context_mode() : ctx_mode;
	int i;
	int32_t est_nodes = 0, est_scripts = 0, est_globals = 0;

	if (err_buf && err_sz > 0)
		err_buf[0] = '\0';
	if (!dst_mission || !extra_hsc_out || extra_hsc_cap == 0)
	{
		if (err_buf && err_sz > 0)
			snprintf(err_buf, err_sz, "invalid event compiler output buffer");
		return 0;
	}

	extra_hsc_out[0] = '\0';
	acc.buf = extra_hsc_out;
	acc.len = 0;
	acc.cap = extra_hsc_cap;
	acc.truncated = 0;

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *ev = openforge_events_get(i);
		if (!ev || !ev->enabled)
			continue;
		if (!compile_single_event(i, dst_mission, &acc, ctx, err_buf, err_sz))
			return 0;
	}

	if (acc.truncated)
	{
		if (err_buf && err_sz > 0)
			snprintf(err_buf, err_sz, "Generated Event HaloScript exceeded %u bytes", (unsigned)extra_hsc_cap);
		return 0;
	}

	if (acc.len > 0)
	{
		if (!openforge_hs_validate_source_safety(extra_hsc_out, &est_nodes, &est_scripts, &est_globals, err_buf, err_sz))
			return 0;
	}
	return 1;
}

int openforge_events_preview_hsc(
	int event_idx,
	int ctx_mode,
	char *out_buf,
	size_t out_cap)
{
	struct openforge_mission_state *tmp;
	struct ev_hsc_acc acc;
	int ctx = (ctx_mode == OF_EV_CTX_AUTO) ? openforge_events_detect_context_mode() : ctx_mode;
	char err[128];
	int ok;

	if (!out_buf || out_cap == 0)
		return 0;
	out_buf[0] = '\0';
	if (!openforge_events_get(event_idx))
		return 0;

	tmp = (struct openforge_mission_state *)calloc(1, sizeof(*tmp));
	if (!tmp)
		return 0;

	acc.buf = out_buf;
	acc.len = 0;
	acc.cap = out_cap;
	acc.truncated = 0;
	ok = compile_single_event(event_idx, tmp, &acc, ctx, err, sizeof(err));
	free(tmp);
	return ok && !acc.truncated;
}
