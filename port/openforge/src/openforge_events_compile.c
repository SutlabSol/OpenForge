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

struct ev_tag_preset_spec
{
	uint32_t group_tag;
	char const *const *candidates;
	int candidate_count;
	char const *const *keywords;
	int keyword_count;
};

static char const *const s_cand_elite[] = {
	"characters\\elite\\elite minor\\elite minor plasma rifle",
	"characters\\elite\\elite major\\elite major plasma rifle",
	"characters\\elite\\elite minor\\elite minor needler",
	"characters\\elite\\elite commander\\elite commander energy sword",
	"characters\\elite\\elite stealth\\stealth elite plasma rifle"
};
static char const *const s_kw_elite[] = { "elite", "plasma rifle" };

static char const *const s_cand_grunt[] = {
	"characters\\grunt\\grunt minor plasma pistol",
	"characters\\grunt\\grunt major plasma pistol",
	"characters\\grunt\\grunt minor needler",
	"characters\\grunt\\grunt major needler"
};
static char const *const s_kw_grunt[] = { "grunt", "minor" };

static char const *const s_cand_jackal[] = {
	"characters\\jackal\\jackal minor plasma pistol",
	"characters\\jackal\\jackal major plasma pistol",
	"characters\\jackal\\jackal minor needler"
};
static char const *const s_kw_jackal[] = { "jackal", "plasma" };

static char const *const s_cand_hunter[] = {
	"characters\\hunter\\hunter",
	"characters\\hunter\\hunter major"
};
static char const *const s_kw_hunter[] = { "hunter" };

static char const *const s_cand_flood[] = {
	"characters\\floodcombat_human\\floodcombat_human assault rifle",
	"characters\\floodcombat elite\\floodcombat elite assault rifle",
	"characters\\floodcombat_human\\floodcombat_human shotgun",
	"characters\\flood_infection\\flood_infection"
};
static char const *const s_kw_flood[] = { "floodcombat", "flood" };

static char const *const s_cand_flood_infect[] = {
	"characters\\flood_infection\\flood_infection",
	"characters\\floodcombat_human\\floodcombat_human assault rifle"
};
static char const *const s_kw_flood_infect[] = { "flood_infection", "infection" };

static char const *const s_cand_marine[] = {
	"characters\\marine_armored\\marine_armored assault rifle",
	"characters\\marine\\marine assault rifle",
	"characters\\marine_armored\\marine_armored assault rifle major",
	"characters\\marine_armored\\marine_armored sniper rifle"
};
static char const *const s_kw_marine[] = { "marine_armored", "marine" };

static char const *const s_cand_sentinel[] = {
	"characters\\sentinel\\sentinel",
	"characters\\sentinel\\sentinel_major"
};
static char const *const s_kw_sentinel[] = { "sentinel" };

static char const *const s_cand_mixed_covn[] = {
	"characters\\elite\\elite minor\\elite minor plasma rifle",
	"characters\\elite\\elite major\\elite major plasma rifle",
	"characters\\grunt\\grunt major plasma pistol"
};

static char const *const s_cand_boss_covn[] = {
	"characters\\elite\\elite commander\\elite commander energy sword",
	"characters\\elite\\elite major\\elite major plasma rifle",
	"characters\\elite\\elite minor\\elite minor plasma rifle"
};

static char const *const s_cand_pelican[] = { "vehicles\\pelican\\pelican" };
static char const *const s_kw_pelican[] = { "pelican" };
static char const *const s_cand_spirit[] = { "vehicles\\c_dropship\\c_dropship" };
static char const *const s_kw_spirit[] = { "c_dropship", "dropship" };

static char const *const s_cand_warthog[] = {
	"vehicles\\warthog\\mp_warthog",
	"vehicles\\warthog\\warthog",
	"vehicles\\rwarthog\\rwarthog"
};
static char const *const s_kw_warthog[] = { "warthog" };

static char const *const s_cand_ghost[] = {
	"vehicles\\ghost\\ghost_mp",
	"vehicles\\ghost\\ghost"
};
static char const *const s_kw_ghost[] = { "ghost" };

static char const *const s_cand_banshee[] = {
	"vehicles\\banshee\\banshee_mp",
	"vehicles\\banshee\\banshee"
};
static char const *const s_kw_banshee[] = { "banshee" };

static char const *const s_cand_scorpion[] = {
	"vehicles\\scorpion\\scorpion_mp",
	"vehicles\\scorpion\\scorpion"
};
static char const *const s_kw_scorpion[] = { "scorpion" };

static char const *const s_cand_weapons[] = {
	"weapons\\rocket launcher\\rocket launcher",
	"weapons\\sniper rifle\\sniper rifle",
	"weapons\\shotgun\\shotgun",
	"weapons\\assault rifle\\assault rifle"
};
static char const *const s_kw_weapons[] = { "rocket", "sniper", "shotgun" };

static char const *const s_cand_health_shield[] = {
	"powerups\\health pack",
	"powerups\\over shield",
	"powerups\\active camouflage"
};
static char const *const s_kw_health_shield[] = { "health", "shield" };

static char const *const s_cand_music[] = {
	"levels\\a30\\music\\a30_01",
	"levels\\b30\\music\\b30_01",
	"levels\\a10\\music\\a10_01",
	"levels\\b40\\music\\b40_01"
};
static char const *const s_kw_music[] = { "music", "a30_", "b30_" };

static char const *const s_cand_sfx[] = {
	"sound\\sfx\\weapons\\fuel rod gun\\explosion",
	"sound\\sfx\\weapons\\plasma_cannon\\plasma_cannon_explosion",
	"sound\\dialog\\a30\\a30_010_cortana"
};
static char const *const s_kw_sfx[] = { "explosion", "alarm", "cortana" };

static char const *const s_cand_effe[] = {
	"vehicles\\scorpion\\shell explosion",
	"vehicles\\wraith\\effects\\death explosion",
	"weapons\\frag grenade\\effects\\impact water pen"
};
static char const *const s_kw_effe[] = { "explosion", "shell" };

static char const *const s_cand_dialog[] = {
	"sound\\dialog\\a30\\a30_010_cortana",
	"sound\\dialog\\b30\\b30_020_cortana",
	"sound\\sfx\\weapons\\fuel rod gun\\explosion"
};
static char const *const s_kw_dialog[] = { "dialog", "cortana", "marine" };

static struct ev_tag_preset_spec get_squad_preset_spec(int preset)
{
	struct ev_tag_preset_spec s;
	s.group_tag = 'actv';
	switch (preset)
	{
	case OF_EV_AI_SQUAD_GRUNTS:
		s.candidates = s_cand_grunt; s.candidate_count = (int)(sizeof(s_cand_grunt) / sizeof(s_cand_grunt[0]));
		s.keywords = s_kw_grunt; s.keyword_count = (int)(sizeof(s_kw_grunt) / sizeof(s_kw_grunt[0]));
		break;
	case OF_EV_AI_SQUAD_JACKALS:
		s.candidates = s_cand_jackal; s.candidate_count = (int)(sizeof(s_cand_jackal) / sizeof(s_cand_jackal[0]));
		s.keywords = s_kw_jackal; s.keyword_count = (int)(sizeof(s_kw_jackal) / sizeof(s_kw_jackal[0]));
		break;
	case OF_EV_AI_SQUAD_HUNTERS:
		s.candidates = s_cand_hunter; s.candidate_count = (int)(sizeof(s_cand_hunter) / sizeof(s_cand_hunter[0]));
		s.keywords = s_kw_hunter; s.keyword_count = (int)(sizeof(s_kw_hunter) / sizeof(s_kw_hunter[0]));
		break;
	case OF_EV_AI_SQUAD_FLOOD:
		s.candidates = s_cand_flood; s.candidate_count = (int)(sizeof(s_cand_flood) / sizeof(s_cand_flood[0]));
		s.keywords = s_kw_flood; s.keyword_count = (int)(sizeof(s_kw_flood) / sizeof(s_kw_flood[0]));
		break;
	case OF_EV_AI_SQUAD_MARINES:
		s.candidates = s_cand_marine; s.candidate_count = (int)(sizeof(s_cand_marine) / sizeof(s_cand_marine[0]));
		s.keywords = s_kw_marine; s.keyword_count = (int)(sizeof(s_kw_marine) / sizeof(s_kw_marine[0]));
		break;
	case OF_EV_AI_SQUAD_SENTINELS:
		s.candidates = s_cand_sentinel; s.candidate_count = (int)(sizeof(s_cand_sentinel) / sizeof(s_cand_sentinel[0]));
		s.keywords = s_kw_sentinel; s.keyword_count = (int)(sizeof(s_kw_sentinel) / sizeof(s_kw_sentinel[0]));
		break;
	case OF_EV_AI_SQUAD_MIXED_COVN:
		s.candidates = s_cand_mixed_covn; s.candidate_count = (int)(sizeof(s_cand_mixed_covn) / sizeof(s_cand_mixed_covn[0]));
		s.keywords = s_kw_elite; s.keyword_count = (int)(sizeof(s_kw_elite) / sizeof(s_kw_elite[0]));
		break;
	case OF_EV_AI_SQUAD_COVN_ELITE:
	default:
		s.candidates = s_cand_elite; s.candidate_count = (int)(sizeof(s_cand_elite) / sizeof(s_cand_elite[0]));
		s.keywords = s_kw_elite; s.keyword_count = (int)(sizeof(s_kw_elite) / sizeof(s_kw_elite[0]));
		break;
	}
	return s;
}

static struct ev_tag_preset_spec get_ff_pattern_spec(int pattern, int squad_slot)
{
	struct ev_tag_preset_spec s;
	s.group_tag = 'actv';
	switch (pattern)
	{
	case OF_EV_FF_PATTERN_FLOOD:
		if (squad_slot == 0)
		{
			s.candidates = s_cand_flood; s.candidate_count = (int)(sizeof(s_cand_flood) / sizeof(s_cand_flood[0]));
			s.keywords = s_kw_flood; s.keyword_count = (int)(sizeof(s_kw_flood) / sizeof(s_kw_flood[0]));
		}
		else
		{
			s.candidates = s_cand_flood_infect; s.candidate_count = (int)(sizeof(s_cand_flood_infect) / sizeof(s_cand_flood_infect[0]));
			s.keywords = s_kw_flood_infect; s.keyword_count = (int)(sizeof(s_kw_flood_infect) / sizeof(s_kw_flood_infect[0]));
		}
		break;
	case OF_EV_FF_PATTERN_MIXED:
		if (squad_slot == 0)
		{
			s.candidates = s_cand_elite; s.candidate_count = (int)(sizeof(s_cand_elite) / sizeof(s_cand_elite[0]));
			s.keywords = s_kw_elite; s.keyword_count = (int)(sizeof(s_kw_elite) / sizeof(s_kw_elite[0]));
		}
		else
		{
			s.candidates = s_cand_jackal; s.candidate_count = (int)(sizeof(s_cand_jackal) / sizeof(s_cand_jackal[0]));
			s.keywords = s_kw_jackal; s.keyword_count = (int)(sizeof(s_kw_jackal) / sizeof(s_kw_jackal[0]));
		}
		break;
	case OF_EV_FF_PATTERN_BOSS:
		if (squad_slot == 0)
		{
			s.candidates = s_cand_hunter; s.candidate_count = (int)(sizeof(s_cand_hunter) / sizeof(s_cand_hunter[0]));
			s.keywords = s_kw_hunter; s.keyword_count = (int)(sizeof(s_kw_hunter) / sizeof(s_kw_hunter[0]));
		}
		else
		{
			s.candidates = s_cand_boss_covn; s.candidate_count = (int)(sizeof(s_cand_boss_covn) / sizeof(s_cand_boss_covn[0]));
			s.keywords = s_kw_elite; s.keyword_count = (int)(sizeof(s_kw_elite) / sizeof(s_kw_elite[0]));
		}
		break;
	case OF_EV_FF_PATTERN_COVN:
	default:
		if (squad_slot == 0)
		{
			s.candidates = s_cand_elite; s.candidate_count = (int)(sizeof(s_cand_elite) / sizeof(s_cand_elite[0]));
			s.keywords = s_kw_elite; s.keyword_count = (int)(sizeof(s_kw_elite) / sizeof(s_kw_elite[0]));
		}
		else
		{
			s.candidates = s_cand_grunt; s.candidate_count = (int)(sizeof(s_cand_grunt) / sizeof(s_cand_grunt[0]));
			s.keywords = s_kw_grunt; s.keyword_count = (int)(sizeof(s_kw_grunt) / sizeof(s_kw_grunt[0]));
		}
		break;
	}
	return s;
}

static void resolve_custom_or_preset(
	char const *custom_path,
	char const *custom_map,
	struct ev_tag_preset_spec spec,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	char res_path[256];
	char res_map[256];
	int src = OF_EV_TAG_SRC_NONE;

	if (out_path && out_path_sz > 0) out_path[0] = '\0';
	if (out_map && out_map_sz > 0) out_map[0] = '\0';
	if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;

	if (custom_path && custom_path[0])
	{
		char const *one[1];
		one[0] = custom_path;
		if (openforge_events_resolve_tag(spec.group_tag, one, 1, NULL, 0,
				res_path, sizeof(res_path), res_map, sizeof(res_map), &src))
		{
			if (out_path) snprintf(out_path, out_path_sz, "%s", res_path);
			if (src == OF_EV_TAG_SRC_IN_MAP)
			{
				if (out_map && out_map_sz > 0) out_map[0] = '\0';
				if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_IN_MAP;
				return;
			}
			if (out_map) snprintf(out_map, out_map_sz, "%s",
				(custom_map && custom_map[0]) ? custom_map : res_map);
			if (out_src_kind) *out_src_kind = src;
			return;
		}
		if (out_path) snprintf(out_path, out_path_sz, "%s", custom_path);
		if (out_map && custom_map && custom_map[0]) snprintf(out_map, out_map_sz, "%s", custom_map);
		if (out_src_kind) *out_src_kind = (custom_map && custom_map[0]) ? OF_EV_TAG_SRC_STOCK_MAP : OF_EV_TAG_SRC_NONE;
		return;
	}

	if (openforge_events_resolve_tag(
			spec.group_tag,
			spec.candidates, spec.candidate_count,
			spec.keywords, spec.keyword_count,
			res_path, sizeof(res_path), res_map, sizeof(res_map), &src))
	{
		if (out_path) snprintf(out_path, out_path_sz, "%s", res_path);
		if (out_map) snprintf(out_map, out_map_sz, "%s", res_map);
		if (out_src_kind) *out_src_kind = src;
		return;
	}

	if (spec.candidates && spec.candidate_count > 0 && out_path)
		snprintf(out_path, out_path_sz, "%s", spec.candidates[0]);
	if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
}

void openforge_events_resolve_event_actor(
	struct of_event_def const *ev,
	int squad_slot,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	char const *custom_path = NULL;
	char const *custom_map = NULL;
	struct ev_tag_preset_spec spec;
	if (!ev)
	{
		if (out_path && out_path_sz > 0) out_path[0] = '\0';
		if (out_map && out_map_sz > 0) out_map[0] = '\0';
		if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
		return;
	}
	if (squad_slot == 1)
	{
		custom_path = ev->actor_b_tag_path;
		custom_map = ev->actor_b_source_map;
		spec = (ev->type == OF_EV_FIREFIGHT_WAVE)
			? get_ff_pattern_spec(ev->squad_preset, 1)
			: get_squad_preset_spec(ev->squad_b_preset);
	}
	else
	{
		custom_path = ev->actor_tag_path;
		custom_map = ev->actor_source_map;
		spec = (ev->type == OF_EV_FIREFIGHT_WAVE)
			? get_ff_pattern_spec(ev->squad_preset, 0)
			: get_squad_preset_spec(ev->squad_preset);
	}
	resolve_custom_or_preset(custom_path, custom_map, spec, out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
}

void openforge_events_resolve_child_actor(
	struct of_event_def const *ev,
	struct of_event_child const *c,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	if (!ev)
	{
		if (out_path && out_path_sz > 0) out_path[0] = '\0';
		if (out_map && out_map_sz > 0) out_map[0] = '\0';
		if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
		return;
	}
	if (c && c->override_mode)
	{
		struct ev_tag_preset_spec spec = get_squad_preset_spec(c->custom_squad_preset);
		resolve_custom_or_preset(c->custom_actor_path, c->custom_actor_source_map, spec,
			out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
		return;
	}
	openforge_events_resolve_event_actor(
		ev,
		(c && c->role == OF_EVC_SQUAD_B_SPAWN) ? 1 : 0,
		out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
}

void openforge_events_resolve_event_ship(
	struct of_event_def const *ev,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	struct ev_tag_preset_spec spec;
	if (!ev)
	{
		if (out_path && out_path_sz > 0) out_path[0] = '\0';
		if (out_map && out_map_sz > 0) out_map[0] = '\0';
		if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
		return;
	}
	spec.group_tag = 'vehi';
	if (ev->ship_kind == OF_EV_SHIP_PELICAN)
	{
		spec.candidates = s_cand_pelican; spec.candidate_count = (int)(sizeof(s_cand_pelican) / sizeof(s_cand_pelican[0]));
		spec.keywords = s_kw_pelican; spec.keyword_count = (int)(sizeof(s_kw_pelican) / sizeof(s_kw_pelican[0]));
	}
	else
	{
		spec.candidates = s_cand_spirit; spec.candidate_count = (int)(sizeof(s_cand_spirit) / sizeof(s_cand_spirit[0]));
		spec.keywords = s_kw_spirit; spec.keyword_count = (int)(sizeof(s_kw_spirit) / sizeof(s_kw_spirit[0]));
	}
	resolve_custom_or_preset(ev->ship_tag_path, ev->ship_source_map, spec,
		out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
}

void openforge_events_resolve_event_item(
	struct of_event_def const *ev,
	uint32_t *out_group,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	struct ev_tag_preset_spec spec;
	if (!ev)
	{
		if (out_group) *out_group = 0u;
		if (out_path && out_path_sz > 0) out_path[0] = '\0';
		if (out_map && out_map_sz > 0) out_map[0] = '\0';
		if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
		return;
	}
	switch (ev->spawn_preset)
	{
	case OF_EV_SPAWN_GHOST:
		spec.group_tag = 'vehi';
		spec.candidates = s_cand_ghost; spec.candidate_count = (int)(sizeof(s_cand_ghost) / sizeof(s_cand_ghost[0]));
		spec.keywords = s_kw_ghost; spec.keyword_count = (int)(sizeof(s_kw_ghost) / sizeof(s_kw_ghost[0]));
		break;
	case OF_EV_SPAWN_BANSHEE:
		spec.group_tag = 'vehi';
		spec.candidates = s_cand_banshee; spec.candidate_count = (int)(sizeof(s_cand_banshee) / sizeof(s_cand_banshee[0]));
		spec.keywords = s_kw_banshee; spec.keyword_count = (int)(sizeof(s_kw_banshee) / sizeof(s_kw_banshee[0]));
		break;
	case OF_EV_SPAWN_SCORPION:
		spec.group_tag = 'vehi';
		spec.candidates = s_cand_scorpion; spec.candidate_count = (int)(sizeof(s_cand_scorpion) / sizeof(s_cand_scorpion[0]));
		spec.keywords = s_kw_scorpion; spec.keyword_count = (int)(sizeof(s_kw_scorpion) / sizeof(s_kw_scorpion[0]));
		break;
	case OF_EV_SPAWN_WEAPONS:
		spec.group_tag = 'weap';
		spec.candidates = s_cand_weapons; spec.candidate_count = (int)(sizeof(s_cand_weapons) / sizeof(s_cand_weapons[0]));
		spec.keywords = s_kw_weapons; spec.keyword_count = (int)(sizeof(s_kw_weapons) / sizeof(s_kw_weapons[0]));
		break;
	case OF_EV_SPAWN_HEALTH_SHIELD:
		spec.group_tag = 'eqip';
		spec.candidates = s_cand_health_shield; spec.candidate_count = (int)(sizeof(s_cand_health_shield) / sizeof(s_cand_health_shield[0]));
		spec.keywords = s_kw_health_shield; spec.keyword_count = (int)(sizeof(s_kw_health_shield) / sizeof(s_kw_health_shield[0]));
		break;
	case OF_EV_SPAWN_WARTHOG:
	default:
		spec.group_tag = 'vehi';
		spec.candidates = s_cand_warthog; spec.candidate_count = (int)(sizeof(s_cand_warthog) / sizeof(s_cand_warthog[0]));
		spec.keywords = s_kw_warthog; spec.keyword_count = (int)(sizeof(s_kw_warthog) / sizeof(s_kw_warthog[0]));
		break;
	}
	if (ev->item_tag_path[0] && ev->item_group_tag)
		spec.group_tag = ev->item_group_tag;
	if (out_group)
		*out_group = spec.group_tag;
	resolve_custom_or_preset(ev->item_tag_path, ev->item_source_map, spec,
		out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
}

static char const *const s_cand_turret[] = {
	"vehicles\\c gun turret\\c gun turret"
};
static char const *const s_kw_turret[] = { "turret" };

void openforge_events_resolve_crew_vehicle(
	struct of_event_def const *ev,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	char *out_seat,
	size_t out_seat_sz,
	int *out_src_kind)
{
	struct ev_tag_preset_spec spec;
	char const *seat = "";
	if (out_path && out_path_sz > 0) out_path[0] = '\0';
	if (out_map && out_map_sz > 0) out_map[0] = '\0';
	if (out_seat && out_seat_sz > 0) out_seat[0] = '\0';
	if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
	if (!ev || ev->crew_mode == OF_EV_CREW_NONE)
		return;

	spec.group_tag = 'vehi';
	switch (ev->crew_mode)
	{
	case OF_EV_CREW_GHOST:
		spec.candidates = s_cand_ghost; spec.candidate_count = (int)(sizeof(s_cand_ghost) / sizeof(s_cand_ghost[0]));
		spec.keywords = s_kw_ghost; spec.keyword_count = (int)(sizeof(s_kw_ghost) / sizeof(s_kw_ghost[0]));
		seat = "g-driver";
		break;
	case OF_EV_CREW_BANSHEE:
		spec.candidates = s_cand_banshee; spec.candidate_count = (int)(sizeof(s_cand_banshee) / sizeof(s_cand_banshee[0]));
		spec.keywords = s_kw_banshee; spec.keyword_count = (int)(sizeof(s_kw_banshee) / sizeof(s_kw_banshee[0]));
		seat = "b-driver";
		break;
	case OF_EV_CREW_SCORPION:
		spec.candidates = s_cand_scorpion; spec.candidate_count = (int)(sizeof(s_cand_scorpion) / sizeof(s_cand_scorpion[0]));
		spec.keywords = s_kw_scorpion; spec.keyword_count = (int)(sizeof(s_kw_scorpion) / sizeof(s_kw_scorpion[0]));
		seat = "";
		break;
	case OF_EV_CREW_TURRET:
		spec.candidates = s_cand_turret; spec.candidate_count = (int)(sizeof(s_cand_turret) / sizeof(s_cand_turret[0]));
		spec.keywords = s_kw_turret; spec.keyword_count = (int)(sizeof(s_kw_turret) / sizeof(s_kw_turret[0]));
		seat = "gunner";
		break;
	case OF_EV_CREW_CUSTOM:
	case OF_EV_CREW_WARTHOG:
	default:
		spec.candidates = s_cand_warthog; spec.candidate_count = (int)(sizeof(s_cand_warthog) / sizeof(s_cand_warthog[0]));
		spec.keywords = s_kw_warthog; spec.keyword_count = (int)(sizeof(s_kw_warthog) / sizeof(s_kw_warthog[0]));
		seat = "";
		break;
	}
	resolve_custom_or_preset(
		ev->item_tag_path[0] ? ev->item_tag_path : NULL,
		ev->item_source_map[0] ? ev->item_source_map : NULL,
		spec, out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
	if (out_seat && out_seat_sz > 0)
		snprintf(out_seat, out_seat_sz, "%s", seat);
}

void openforge_events_resolve_audio_fx(
	struct of_event_def const *ev,
	uint32_t *out_group,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz,
	int *out_src_kind)
{
	struct ev_tag_preset_spec spec;
	uint32_t grp = 'lsnd';
	char const *custom_path = NULL;
	char const *custom_map = NULL;

	if (out_group) *out_group = 0u;
	if (out_path && out_path_sz > 0) out_path[0] = '\0';
	if (out_map && out_map_sz > 0) out_map[0] = '\0';
	if (out_src_kind) *out_src_kind = OF_EV_TAG_SRC_NONE;
	if (!ev || ev->audio_fx_kind == OF_EV_AFX_CAMERA_SHAKE)
		return;

	switch (ev->audio_fx_kind)
	{
	case OF_EV_AFX_SOUND_SFX:
		grp = 'snd!';
		spec.candidates = s_cand_sfx; spec.candidate_count = (int)(sizeof(s_cand_sfx) / sizeof(s_cand_sfx[0]));
		spec.keywords = s_kw_sfx; spec.keyword_count = (int)(sizeof(s_kw_sfx) / sizeof(s_kw_sfx[0]));
		break;
	case OF_EV_AFX_EFFECT_BURST:
		grp = 'effe';
		spec.candidates = s_cand_effe; spec.candidate_count = (int)(sizeof(s_cand_effe) / sizeof(s_cand_effe[0]));
		spec.keywords = s_kw_effe; spec.keyword_count = (int)(sizeof(s_kw_effe) / sizeof(s_kw_effe[0]));
		break;
	case OF_EV_AFX_AI_DIALOGUE:
		grp = 'snd!';
		spec.candidates = s_cand_dialog; spec.candidate_count = (int)(sizeof(s_cand_dialog) / sizeof(s_cand_dialog[0]));
		spec.keywords = s_kw_dialog; spec.keyword_count = (int)(sizeof(s_kw_dialog) / sizeof(s_kw_dialog[0]));
		break;
	case OF_EV_AFX_MUSIC_START:
	case OF_EV_AFX_MUSIC_ALT:
	case OF_EV_AFX_MUSIC_STOP:
	default:
		grp = 'lsnd';
		spec.candidates = s_cand_music; spec.candidate_count = (int)(sizeof(s_cand_music) / sizeof(s_cand_music[0]));
		spec.keywords = s_kw_music; spec.keyword_count = (int)(sizeof(s_kw_music) / sizeof(s_kw_music[0]));
		break;
	}
	spec.group_tag = grp;
	if (ev->item_tag_path[0] && (ev->item_group_tag == 0u || ev->item_group_tag == grp))
	{
		custom_path = ev->item_tag_path;
		custom_map = ev->item_source_map;
	}
	resolve_custom_or_preset(custom_path, custom_map, spec, out_path, out_path_sz, out_map, out_map_sz, out_src_kind);
	if (out_group) *out_group = grp;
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

static int alloc_title(struct openforge_mission_state *dst, char const *name, char const *text)
{
	int i;
	for (i = 0; i < OPENFORGE_MAX_CUTSCENE_TITLES; i++)
	{
		if (!dst->titles[i].active || _stricmp(dst->titles[i].name, name) == 0)
		{
			struct openforge_cutscene_title_entry *tt = &dst->titles[i];
			memset(tt, 0, sizeof(*tt));
			tt->active = 1;
			snprintf(tt->name, sizeof(tt->name), "%s", name);
			snprintf(tt->text, sizeof(tt->text), "%s", (text && text[0]) ? text : name);
			tt->fade_in = 1.0f;
			tt->up_time = 4.0f;
			tt->fade_out = 1.0f;
			return i;
		}
	}
	return -1;
}

static char const *ev_vol_test_fn(struct of_event_def const *ev, int ctx)
{
	if (ev && ev->trig_require_all && ctx != OF_EV_CTX_MP)
		return "volume_test_objects_all";
	return "volume_test_objects";
}

static struct of_event_def const *find_chained_ai_event(struct of_event_def const *ev)
{
	struct of_event_def const *nxt;
	if (!ev || ev->chain_next_event < 0)
		return NULL;
	nxt = openforge_events_get(ev->chain_next_event);
	if (!nxt || !nxt->enabled)
		return NULL;
	if (nxt->type == OF_EV_AI_ENCOUNTER || nxt->type == OF_EV_FIREFIGHT_WAVE || nxt->type == OF_EV_DROPSHIP)
		return nxt;
	return NULL;
}

static struct of_event_def const *find_nearest_ai_event(int ev_idx, struct of_event_def const *ev)
{
	int i;
	float best_d2 = 1e30f;
	struct of_event_def const *best = NULL;
	if (!ev) return NULL;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *cand = openforge_events_get(i);
		float dx, dy, dz, d2;
		if (!cand || !cand->enabled || i == ev_idx)
			continue;
		if (cand->type != OF_EV_AI_ENCOUNTER && cand->type != OF_EV_FIREFIGHT_WAVE && cand->type != OF_EV_DROPSHIP)
			continue;
		dx = cand->pos[0] - ev->pos[0];
		dy = cand->pos[1] - ev->pos[1];
		dz = cand->pos[2] - ev->pos[2];
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = cand;
		}
	}
	return best;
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

static void alloc_script_tag_import(
	struct openforge_mission_state *dst,
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map)
{
	int i;
	if (!dst || !group_tag || !tag_path || !tag_path[0])
		return;
	for (i = 0; i < OPENFORGE_MAX_SCRIPT_TAG_IMPORTS; i++)
	{
		if (dst->script_tag_imports[i].active &&
			dst->script_tag_imports[i].group_tag == group_tag &&
			_stricmp(dst->script_tag_imports[i].tag_path, tag_path) == 0)
			return;
		if (!dst->script_tag_imports[i].active)
		{
			struct openforge_script_tag_import *imp = &dst->script_tag_imports[i];
			memset(imp, 0, sizeof(*imp));
			imp->active = 1;
			imp->group_tag = group_tag;
			snprintf(imp->tag_path, sizeof(imp->tag_path), "%s", tag_path);
			if (source_map && source_map[0])
				snprintf(imp->source_map, sizeof(imp->source_map), "%s", source_map);
			return;
		}
	}
}

static int alloc_dialogue_conv(
	struct openforge_mission_state *dst,
	struct of_event_def const *ev,
	char const *conv_name,
	char const *snd_path,
	char const *snd_map)
{
	int i;
	struct of_event_def const *ai_tgt;
	if (!dst || !conv_name || !conv_name[0])
		return -1;
	ai_tgt = find_chained_ai_event(ev);
	for (i = 0; i < OPENFORGE_MAX_CONVERSATIONS; i++)
	{
		if (!dst->conversations[i].active || _stricmp(dst->conversations[i].name, conv_name) == 0)
		{
			struct openforge_ai_conv_entry *cv = &dst->conversations[i];
			memset(cv, 0, sizeof(*cv));
			cv->active = 1;
			snprintf(cv->name, sizeof(cv->name), "%s", conv_name);
			cv->trigger_dist = 100.0f;
			cv->participants[0].active = 1;
			if (ai_tgt)
				snprintf(cv->participants[0].ai_name, sizeof(cv->participants[0].ai_name), "%s", ai_tgt->name);
			cv->participants[0].actor_type = 0;
			cv->lines[0].active = 1;
			cv->lines[0].participant_idx = 0;
			cv->lines[0].audio_clip_idx = -1;
			cv->lines[0].delay_sec = 0.0f;
			if (snd_path && snd_path[0])
				snprintf(cv->lines[0].sound_tag_path, sizeof(cv->lines[0].sound_tag_path), "%s", snd_path);
			if (snd_map && snd_map[0])
				snprintf(cv->lines[0].sound_source_map, sizeof(cv->lines[0].sound_source_map), "%s", snd_map);
			return i;
		}
	}
	return -1;
}

struct ev_compile_ctx
{
	int use_shake[OF_EV_SHAKE_COUNT];
	int use_cine_io;
	int use_fade30_out;
	int use_fade30_in;
	char boot_wakes[OPENFORGE_MAX_EVENTS][32];
	int boot_count;
};

static void add_boot_wake(struct ev_compile_ctx *cc, char const *run_scr)
{
	int i;
	if (!cc || !run_scr || !run_scr[0])
		return;
	for (i = 0; i < cc->boot_count; i++)
	{
		if (_stricmp(cc->boot_wakes[i], run_scr) == 0)
			return;
	}
	if (cc->boot_count < OPENFORGE_MAX_EVENTS)
		snprintf(cc->boot_wakes[cc->boot_count++], 32, "%s", run_scr);
}

static void make_sub_name(char const *base, char const *suffix, char *out, size_t out_sz);

static void emit_chain_wakes(
	struct of_event_def const *ev,
	struct ev_hsc_acc *a,
	int ctx,
	char const *indent,
	int include_primary)
{
	int16_t targets[3];
	int i, k;
	if (!ev)
		return;
	targets[0] = include_primary ? ev->chain_next_event : -1;
	targets[1] = ev->chain_extra[0];
	targets[2] = ev->chain_extra[1];
	for (i = 0; i < 3; i++)
	{
		int dup = 0;
		struct of_event_def const *nxt;
		char next_scr[32];
		if (targets[i] < 0)
			continue;
		for (k = 0; k < i; k++)
		{
			if (targets[k] == targets[i]) { dup = 1; break; }
		}
		if (dup)
			continue;
		nxt = openforge_events_get(targets[i]);
		if (nxt && nxt->enabled && (ctx != OF_EV_CTX_MP || nxt->type != OF_EV_CUTSCENE_FLOW))
		{
			make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
			ev_hsc_printf(a, "%s(wake %s)\n", indent, next_scr);
		}
	}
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

static void resolve_diff_upgrade_actor(
	struct of_event_def const *ev,
	struct of_event_child const *c,
	char *out_path,
	size_t out_path_sz,
	char *out_map,
	size_t out_map_sz)
{
	int slot = (c && c->role == OF_EVC_SQUAD_B_SPAWN) ? 1 : 0;
	struct ev_tag_preset_spec spec;
	char res_path[256], res_map[256];
	int src = OF_EV_TAG_SRC_NONE;
	int has_custom = 0;

	if (out_path && out_path_sz > 0) out_path[0] = '\0';
	if (out_map && out_map_sz > 0) out_map[0] = '\0';
	if (!ev) return;

	if (c && c->override_mode && c->custom_actor_path[0])
		has_custom = 1;
	else if ((!c || !c->override_mode) && ((slot == 1 && ev->actor_b_tag_path[0]) || (slot == 0 && ev->actor_tag_path[0])))
		has_custom = 1;
	if (has_custom)
		return;

	if (c && c->override_mode)
		spec = get_squad_preset_spec(c->custom_squad_preset);
	else if (ev->type == OF_EV_FIREFIGHT_WAVE)
		spec = get_ff_pattern_spec(ev->squad_preset, slot);
	else
		spec = get_squad_preset_spec(slot == 1 ? ev->squad_b_preset : ev->squad_preset);

	if (spec.candidate_count >= 2 && spec.candidates[1] && spec.candidates[1][0])
	{
		char const *one[1];
		one[0] = spec.candidates[1];
		if (openforge_events_resolve_tag(spec.group_tag, one, 1, NULL, 0,
				res_path, sizeof(res_path), res_map, sizeof(res_map), &src))
		{
			if (out_path) snprintf(out_path, out_path_sz, "%s", res_path);
			if (out_map) snprintf(out_map, out_map_sz, "%s", src == OF_EV_TAG_SRC_IN_MAP ? "" : res_map);
			return;
		}
		if (out_path) snprintf(out_path, out_path_sz, "%s", spec.candidates[1]);
	}
}

static void add_spawn_to_squad(
	struct openforge_ai_squad_entry *sq,
	char const *sq_name,
	char const *actor_path,
	char const *actor_source_map,
	char const *hi_actor_path,
	char const *hi_actor_source_map,
	int count,
	int diff_scaling,
	float const pos[3],
	float yaw,
	int cmd_list_idx,
	int initial_state)
{
	int si;
	static int const s_diff_delta[OF_DIFF_COUNT] = { -1, 0, 1, 2 };
	if (!sq->active)
	{
		memset(sq, 0, sizeof(*sq));
		sq->active = 1;
		snprintf(sq->name, sizeof(sq->name), "%s", sq_name);
		snprintf(sq->actor_tag_path, sizeof(sq->actor_tag_path), "%s", actor_path ? actor_path : "");
		snprintf(sq->actor_source_map, sizeof(sq->actor_source_map), "%s", actor_source_map ? actor_source_map : "");
		sq->min_count = count;
		sq->max_count = count;
		sq->initial_state = initial_state;
		sq->default_state = initial_state;
		sq->reinforce_channel = -1;
		sq->ambient_target_enc = -1;
		for (si = 0; si < OF_DIFF_COUNT; si++)
		{
			int dc = diff_scaling ? (count + s_diff_delta[si]) : count;
			char const *d_path = actor_path;
			char const *d_map = actor_source_map;
			if (dc < 1) dc = 1;
			if (dc > 6) dc = 6;
			if (diff_scaling && si >= OF_DIFF_HEROIC && hi_actor_path && hi_actor_path[0])
			{
				d_path = hi_actor_path;
				d_map = hi_actor_source_map;
			}
			sq->diff[si].enabled = (diff_scaling != 0);
			sq->diff[si].count = dc;
			snprintf(sq->diff[si].actor_tag_path, sizeof(sq->diff[si].actor_tag_path), "%s", d_path ? d_path : "");
			snprintf(sq->diff[si].actor_source_map, sizeof(sq->diff[si].actor_source_map), "%s", d_map ? d_map : "");
		}
	}
	else
	{
		sq->max_count += count;
		for (si = 0; si < OF_DIFF_COUNT; si++)
		{
			int dc = diff_scaling ? (count + s_diff_delta[si]) : count;
			if (dc < 1) dc = 1;
			if (dc > 6) dc = 6;
			sq->diff[si].count += dc;
		}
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

	if (ev->behavior == OF_EV_AI_BEHAVIOR_DEFEND || ev->behavior == OF_EV_AI_BEHAVIOR_AMBUSH)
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
	e->team_index = (ev->behavior == OF_EV_AI_BEHAVIOR_ALLY_FOLLOW)
		? 1
		: squad_preset_team_index(
			ev->type == OF_EV_FIREFIGHT_WAVE ? OF_EV_AI_SQUAD_COVN_ELITE : ev->squad_preset,
			ev->team_mode);
	e->bsp_index = 0;

	/* Collect all OF_EVC_ENEMY_SPAWN & OF_EVC_SQUAD_B_SPAWN children (including [C]-copied points) */
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		int sq_idx, cnt;
		char tag[256], src_map[256], hi_tag[256], hi_map[256];
		int src_kind = OF_EV_TAG_SRC_NONE;
		char sq_name[32];
		if (!c || c->event_idx != ev_idx)
			continue;
		if (c->role != OF_EVC_ENEMY_SPAWN && c->role != OF_EVC_SQUAD_B_SPAWN)
			continue;

		cnt = c->override_mode && c->custom_count > 0 ? (int)c->custom_count : (ev->spawn_count > 0 ? (int)ev->spawn_count : 3);
		openforge_events_resolve_child_actor(ev, c, tag, sizeof(tag), src_map, sizeof(src_map), &src_kind);
		resolve_diff_upgrade_actor(ev, c, hi_tag, sizeof(hi_tag), hi_map, sizeof(hi_map));

		if (c->override_mode && (c->custom_actor_path[0] || c->custom_squad_preset != ev->squad_preset))
		{
			int k, matched_sq = -1;
			for (k = 2; k < custom_sq_cursor && k < OPENFORGE_MAX_SQUADS_PER_ENC; k++)
			{
				if (e->squads[k].active && _stricmp(e->squads[k].actor_tag_path, tag) == 0)
				{
					matched_sq = k;
					break;
				}
			}
			if (matched_sq >= 0)
			{
				sq_idx = matched_sq;
				snprintf(sq_name, sizeof(sq_name), "%s", e->squads[sq_idx].name);
			}
			else if (custom_sq_cursor < OPENFORGE_MAX_SQUADS_PER_ENC)
			{
				sq_idx = custom_sq_cursor++;
				snprintf(sq_name, sizeof(sq_name), "sq_c%d", sq_idx);
			}
			else
			{
				sq_idx = (c->role == OF_EVC_SQUAD_B_SPAWN) ? 1 : 0;
				snprintf(sq_name, sizeof(sq_name), (c->role == OF_EVC_SQUAD_B_SPAWN) ? "sq_b" : "sq_a");
			}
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

		add_spawn_to_squad(&e->squads[sq_idx], sq_name, tag, src_map, hi_tag, hi_map,
			cnt, ev->diff_scaling, c->pos, c->yaw, cmd_idx, init_state);
		primary_added++;
	}

	/* Fallback spawn at Core position if user deleted every spawn child */
	if (primary_added == 0)
	{
		float def_pos[3] = { ev->pos[0] + 3.0f, ev->pos[1], ev->pos[2] };
		char tag[256], src_map[256], hi_tag[256], hi_map[256];
		int src_kind = OF_EV_TAG_SRC_NONE;
		openforge_events_resolve_event_actor(ev, 0, tag, sizeof(tag), src_map, sizeof(src_map), &src_kind);
		resolve_diff_upgrade_actor(ev, NULL, hi_tag, sizeof(hi_tag), hi_map, sizeof(hi_map));
		add_spawn_to_squad(&e->squads[0], "sq_a", tag, src_map, hi_tag, hi_map,
			ev->spawn_count > 0 ? (int)ev->spawn_count : 3,
			ev->diff_scaling, def_pos, ev->yaw, cmd_idx, init_state);
	}

	/* Bind Crewed Vehicle metadata on primary squad when requested */
	if (ev->crew_mode != OF_EV_CREW_NONE && e->squads[0].active &&
		ev->type != OF_EV_DROPSHIP)
	{
		char vpath[256], vmap[256], vseat[32];
		int vsrc = OF_EV_TAG_SRC_NONE, si;
		openforge_events_resolve_crew_vehicle(ev, vpath, sizeof(vpath), vmap, sizeof(vmap), vseat, sizeof(vseat), &vsrc);
		if (vpath[0])
		{
			e->squads[0].vehicle_crewed = 1;
			make_sub_name(enc_name, "_veh", e->squads[0].crew_vehicle_name, sizeof(e->squads[0].crew_vehicle_name));
			snprintf(e->squads[0].crew_vehicle_source_map, sizeof(e->squads[0].crew_vehicle_source_map), "%s", vmap);
			for (si = 0; si < OF_DIFF_COUNT; si++)
			{
				snprintf(e->squads[0].diff[si].vehicle_tag_path, sizeof(e->squads[0].diff[si].vehicle_tag_path), "%s", vpath);
				snprintf(e->squads[0].diff[si].vehicle_seat, sizeof(e->squads[0].diff[si].vehicle_seat), "%s", vseat);
			}
		}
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
	if (ev->on_complete == OF_EV_ONCOMP_CHAIN_NEXT)
	{
		emit_chain_wakes(ev, a, ctx, indent, 1);
		return;
	}
	if (ev->on_complete == OF_EV_ONCOMP_NAV)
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
	else if (ev->on_complete == OF_EV_ONCOMP_MIGRATE_NEXT && ev->chain_next_event >= 0)
	{
		struct of_event_def const *nxt = find_chained_ai_event(ev);
		if (nxt)
		{
			char next_scr[32];
			make_sub_name(nxt->name, "_run", next_scr, sizeof(next_scr));
			ev_hsc_printf(a, "%s(ai_migrate \"%s\" \"%s\")\n", indent, ev->name, nxt->name);
			ev_hsc_printf(a, "%s(wake %s)\n", indent, next_scr);
		}
	}
	emit_chain_wakes(ev, a, ctx, indent, 0);
}

static void emit_diff_place_branch(
	struct ev_hsc_acc *a,
	char const *enc_name,
	char const *const *sq_names,
	int sq_cnt,
	char sfx,
	char const *indent)
{
	int i;
	if (sq_cnt <= 1)
	{
		ev_hsc_printf(a, "%s(ai_place \"%s/%s_%c\")\n", indent, enc_name, sq_cnt > 0 ? sq_names[0] : "sq_a", sfx);
		return;
	}
	ev_hsc_printf(a, "%s(begin\n", indent);
	for (i = 0; i < sq_cnt; i++)
		ev_hsc_printf(a, "%s  (ai_place \"%s/%s_%c\")\n", indent, enc_name, sq_names[i], sfx);
	ev_hsc_printf(a, "%s)\n", indent);
}

static void emit_ai_place_for_event(
	struct openforge_mission_state const *dst,
	int enc_slot,
	struct of_event_def const *ev,
	struct ev_hsc_acc *a,
	char const *indent)
{
	struct openforge_ai_encounter_entry const *e = (dst && enc_slot >= 0 && enc_slot < OPENFORGE_MAX_ENCOUNTERS)
		? &dst->encounters[enc_slot]
		: NULL;
	char const *sq_names[OPENFORGE_MAX_SQUADS_PER_ENC];
	int sq_cnt = 0, j;

	if (!ev || !ev->diff_scaling || !e)
	{
		ev_hsc_printf(a, "%s(ai_place \"%s\")\n", indent, ev ? ev->name : "");
		return;
	}
	for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
	{
		if (e->squads[j].active)
			sq_names[sq_cnt++] = e->squads[j].name;
	}
	if (sq_cnt == 0)
	{
		ev_hsc_printf(a, "%s(ai_place \"%s\")\n", indent, ev->name);
		return;
	}
	ev_hsc_printf(a, "%s(if (= (game_difficulty_get_real) impossible)\n", indent);
	emit_diff_place_branch(a, e->name, sq_names, sq_cnt, 'l', indent);
	ev_hsc_printf(a, "%s  (if (= (game_difficulty_get_real) hard)\n", indent);
	emit_diff_place_branch(a, e->name, sq_names, sq_cnt, 'h', indent);
	ev_hsc_printf(a, "%s    (if (= (game_difficulty_get_real) normal)\n", indent);
	emit_diff_place_branch(a, e->name, sq_names, sq_cnt, 'n', indent);
	emit_diff_place_branch(a, e->name, sq_names, sq_cnt, 'e', indent);
	ev_hsc_printf(a, "%s)))\n", indent);
}

static void emit_ai_post_place_actions(
	struct openforge_mission_state const *dst,
	int enc_slot,
	int ev_idx,
	struct of_event_def const *ev,
	struct ev_hsc_acc *a,
	int ctx)
{
	struct openforge_ai_encounter_entry const *e = (dst && enc_slot >= 0 && enc_slot < OPENFORGE_MAX_ENCOUNTERS)
		? &dst->encounters[enc_slot]
		: NULL;
	(void)ev_idx;
	if (!ev)
		return;

	if (e && e->squads[0].vehicle_crewed && e->squads[0].crew_vehicle_name[0])
	{
		char const *vname = e->squads[0].crew_vehicle_name;
		char const *vseat = e->squads[0].diff[0].vehicle_seat;
		ev_hsc_printf(a, "  (object_create_anew %s)\n", vname);
		ev_hsc_printf(a, "  (ai_vehicle_encounter %s \"%s\")\n", vname, ev->name);
		ev_hsc_printf(a, "  (vehicle_load_magic %s \"%s\" (ai_actors \"%s\"))\n", vname, vseat, ev->name);
	}

	if (ev->behavior == OF_EV_AI_BEHAVIOR_HUNT)
	{
		ev_hsc_printf(a, "  (ai_magically_see_players \"%s\")\n", ev->name);
	}
	else if (ev->behavior == OF_EV_AI_BEHAVIOR_ALLY_FOLLOW)
	{
		ev_hsc_printf(a, "  (ai_follow_target_players \"%s\")\n", ev->name);
	}
	else if (ev->behavior == OF_EV_AI_BEHAVIOR_FACTION_FIGHT)
	{
		struct of_event_def const *nxt = find_chained_ai_event(ev);
		if (nxt)
		{
			ev_hsc_printf(a, "  (ai_magically_see_encounter \"%s\" \"%s\")\n", ev->name, nxt->name);
			ev_hsc_printf(a, "  (ai_try_to_fight \"%s\" \"%s\")\n", ev->name, nxt->name);
		}
		else if (e && e->squads[0].active && e->squads[1].active)
		{
			ev_hsc_printf(a, "  (ai_magically_see_encounter \"%s/sq_a\" \"%s/sq_b\")\n", ev->name, ev->name);
			ev_hsc_printf(a, "  (ai_try_to_fight \"%s/sq_a\" \"%s/sq_b\")\n", ev->name, ev->name);
		}
	}
	else if (ev->behavior == OF_EV_AI_BEHAVIOR_RETREAT)
	{
		struct of_event_def const *nxt = find_chained_ai_event(ev);
		if (ctx == OF_EV_CTX_MP)
		{
			ev_hsc_printf(a, "  (if (> (ai_living_count \"%s\") 0)\n", ev->name);
			ev_hsc_printf(a, "    (begin\n");
			ev_hsc_printf(a, "      (sleep_until (<= (ai_living_count \"%s\") 1) 10)\n", ev->name);
			if (nxt)
				ev_hsc_printf(a, "      (ai_migrate \"%s\" \"%s\")\n", ev->name, nxt->name);
			else
				ev_hsc_printf(a, "      (ai_retreat \"%s\")\n", ev->name);
			ev_hsc_printf(a, "    )\n");
			ev_hsc_printf(a, "  )\n");
		}
		else
		{
			ev_hsc_printf(a, "  (sleep_until (<= (ai_living_count \"%s\") 1) 10)\n", ev->name);
			if (nxt)
				ev_hsc_printf(a, "  (ai_migrate \"%s\" \"%s\")\n", ev->name, nxt->name);
			else
				ev_hsc_printf(a, "  (ai_retreat \"%s\")\n", ev->name);
		}
	}
}

static void compute_route_timing_ticks(
	struct openforge_dropship_route const *route,
	int32_t *out_total_ticks,
	int32_t *out_unload_tick)
{
	int w;
	float total_sec = 0.0f;
	int unload_found = 0;
	int32_t unload_t = 60;
	int32_t total_t = 0;
	if (!route || route->waypoint_count < 2)
	{
		if (out_total_ticks) *out_total_ticks = 180;
		if (out_unload_tick) *out_unload_tick = 60;
		return;
	}
	for (w = 0; w + 1 < route->waypoint_count; w++)
	{
		float dx = route->waypoints[w + 1].pos[0] - route->waypoints[w].pos[0];
		float dy = route->waypoints[w + 1].pos[1] - route->waypoints[w].pos[1];
		float dz = route->waypoints[w + 1].pos[2] - route->waypoints[w].pos[2];
		float dist = sqrtf(dx * dx + dy * dy + dz * dz);
		float spd = route->waypoints[w].speed > 0.5f ? route->waypoints[w].speed : 12.0f;
		float seg_sec = dist / spd;
		if (seg_sec < 0.5f) seg_sec = 0.5f;
		total_sec += seg_sec;
		total_t += (int32_t)(seg_sec * 30.0f);
		if (route->waypoints[w + 1].unload_here && !unload_found)
		{
			unload_t = (int32_t)(total_sec * 30.0f);
			unload_found = 1;
		}
		if (route->waypoints[w + 1].hover_seconds > 0.05f)
		{
			total_sec += route->waypoints[w + 1].hover_seconds;
			total_t += (int32_t)(route->waypoints[w + 1].hover_seconds * 30.0f);
		}
	}
	if (!unload_found)
		unload_t = total_t / 2;
	if (total_t < 60) total_t = 60;
	if (out_total_ticks) *out_total_ticks = total_t;
	if (out_unload_tick) *out_unload_tick = unload_t;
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
	struct ev_compile_ctx *cc,
	int ctx,
	char *err_buf,
	size_t err_sz)
{
	struct of_event_def const *ev = openforge_events_get(ev_idx);
	char run_scr[32], trig_name[32];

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

	switch (ev->type)
	{
	case OF_EV_TRIGGER_ZONE:
	{
		char const *vfn = ev_vol_test_fn(ev, ctx);
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		ev_hsc_printf(a, "(script %s %s\n",
			ev->trig_mode == OF_EV_TRIG_REPEAT ? "continuous" : "dormant",
			run_scr);
		if (ev->trig_mode == OF_EV_TRIG_REPEAT)
		{
			ev_hsc_printf(a, "  (sleep 15)\n");
			ev_hsc_printf(a, "  (if (%s \"%s\" (players))\n", vfn, trig_name);
			ev_hsc_printf(a, "    (begin\n");
		}
		else
		{
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		}
		if (ev->delay_sec > 0)
			ev_hsc_printf(a, "      (sleep %d)\n", (int)ev->delay_sec * 30);

		if (ev->trig_action == OF_EV_ACT_TELEPORT)
		{
			struct of_event_child const *tp = find_first_child(ev_idx, OF_EVC_TELEPORT_DEST);
			char fl_name[32], tpv_name[32];
			float fpos[3] = { ev->pos[0] + 6.0f, ev->pos[1], ev->pos[2] };
			float const *dest_pos = tp ? tp->pos : fpos;
			float dest_yaw = tp ? tp->yaw : ev->yaw;
			make_sub_name(ev->name, "_tp", fl_name, sizeof(fl_name));
			alloc_flag(dst, fl_name, dest_pos, dest_yaw);
			if (ctx != OF_EV_CTX_MP)
			{
				float tp_half[3] = { 1.0f, 1.0f, 1.0f };
				make_sub_name(ev->name, "_tpv", tpv_name, sizeof(tpv_name));
				alloc_trig_vol(dst, tpv_name, dest_pos, tp_half, dest_yaw);
				ev_hsc_printf(a, "      (volume_teleport_players_not_inside \"%s\" \"%s\")\n", tpv_name, fl_name);
			}
			else
			{
				ev_hsc_printf(a, "      (object_teleport (unit (list_get (players) 0)) \"%s\")\n", fl_name);
			}
		}
		else if (ev->trig_action == OF_EV_ACT_COOP_GATHER)
		{
			struct of_event_child const *tp = find_first_child(ev_idx, OF_EVC_TELEPORT_DEST);
			char fl_name[32];
			float fpos[3] = { ev->pos[0], ev->pos[1], ev->pos[2] };
			make_sub_name(ev->name, "_tp", fl_name, sizeof(fl_name));
			alloc_flag(dst, fl_name, tp ? tp->pos : fpos, tp ? tp->yaw : ev->yaw);
			ev_hsc_printf(a, "      (volume_teleport_players_not_inside \"%s\" \"%s\")\n", trig_name, fl_name);
		}
		else if (ev->trig_action == OF_EV_ACT_ERASE_AI)
		{
			struct of_event_def const *nxt = find_chained_ai_event(ev);
			if (nxt)
				ev_hsc_printf(a, "      (ai_erase \"%s\")\n", nxt->name);
			else
				ev_hsc_printf(a, "      (sleep 0)\n");
		}
		else if (ev->trig_action == OF_EV_ACT_NEXT_EV || ev->trig_action == OF_EV_ACT_SPAWN_AI)
		{
			emit_chain_wakes(ev, a, ctx, "      ", 1);
		}
		else
		{
			ev_hsc_printf(a, "      (show_hud_help_text true)\n");
		}
		if (ev->trig_action != OF_EV_ACT_NEXT_EV && ev->trig_action != OF_EV_ACT_SPAWN_AI)
			emit_chain_wakes(ev, a, ctx, "      ", 0);

		if (ev->trig_mode == OF_EV_TRIG_REPEAT)
		{
			ev_hsc_printf(a, "      (sleep 90)\n");
			ev_hsc_printf(a, "    )\n");
			ev_hsc_printf(a, "  )\n");
		}
		ev_hsc_printf(a, ")\n");
		if (ev->trig_mode == OF_EV_TRIG_ONCE)
			add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_AI_ENCOUNTER:
	case OF_EV_FIREFIGHT_WAVE:
	{
		int waves = (ev->max_waves >= 1 && ev->max_waves <= 10) ? (int)ev->max_waves : 1;
		int w, enc_slot;
		int is_ambush = (ev->type == OF_EV_AI_ENCOUNTER && ev->start_trigger == 0 && ev->behavior == OF_EV_AI_BEHAVIOR_AMBUSH);
		char const *vfn = ev_vol_test_fn(ev, ctx);

		enc_slot = alloc_encounter_for_event(dst, ev_idx, ev, ev->name);
		if (ev->type == OF_EV_AI_ENCOUNTER && ev->start_trigger == 0)
			ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		if (is_ambush)
		{
			emit_ai_place_for_event(dst, enc_slot, ev, a, "  ");
			ev_hsc_printf(a, "  (ai_braindead \"%s\" true)\n", ev->name);
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
			ev_hsc_printf(a, "  (ai_braindead \"%s\" false)\n", ev->name);
			emit_ai_post_place_actions(dst, enc_slot, ev_idx, ev, a, ctx);
		}
		else if (ev->type == OF_EV_AI_ENCOUNTER && ev->start_trigger == 0)
		{
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		}

		for (w = (is_ambush ? 1 : 0); w < waves; w++)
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
			emit_ai_place_for_event(dst, enc_slot, ev, a, "  ");
			emit_ai_post_place_actions(dst, enc_slot, ev_idx, ev, a, ctx);
		}
		emit_host_clear_wait_and_complete(dst, ev_idx, ev, ev->name, a, ctx);
		ev_hsc_printf(a, ")\n");
		if (ev->type == OF_EV_FIREFIGHT_WAVE || ev->start_trigger != 2)
			add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_DROPSHIP:
	{
		char rec_name[32], ship_name[32];
		int ri = -1, i, enc_slot = -1;
		struct of_event_child const *wps[OPENFORGE_MAX_ROUTE_WAYPOINTS];
		int wc = 0;
		int32_t total_ticks = 180, unload_tick = 60, remain_ticks, wait_ticks;
		char const *vfn = ev_vol_test_fn(ev, ctx);

		if (ev->ship_seat_mode != OF_EV_SHIP_SEAT_VEHICLE_DROP)
			enc_slot = alloc_encounter_for_event(dst, ev_idx, ev, ev->name);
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
			char ship_path[256];
			char ship_map[256];
			int ship_src = OF_EV_TAG_SRC_NONE;
			int is_spirit_seats = (ev->ship_seat_mode == OF_EV_SHIP_SEAT_SPIRIT_SIDES) ||
				(ev->ship_seat_mode == OF_EV_SHIP_SEAT_ALL && ev->ship_kind == OF_EV_SHIP_SPIRIT);
			memset(r, 0, sizeof(*r));
			r->active = 1;
			snprintf(r->name, sizeof(r->name), "%s", rec_name);
			snprintf(r->vehicle_object_name, sizeof(r->vehicle_object_name), "%s", ship_name);
			openforge_events_resolve_event_ship(ev, ship_path, sizeof(ship_path), ship_map, sizeof(ship_map), &ship_src);
			snprintf(r->vehicle_tag_path, sizeof(r->vehicle_tag_path), "%s", ship_path);
			snprintf(r->vehicle_source_map, sizeof(r->vehicle_source_map), "%s", ship_map);
			snprintf(r->seat_name, sizeof(r->seat_name), "%s", is_spirit_seats ? "cd-passenger" : "p-rider");
			if (ev->ship_seat_mode != OF_EV_SHIP_SEAT_VEHICLE_DROP)
				snprintf(r->cargo_encounter, sizeof(r->cargo_encounter), "%s", ev->name);
			r->is_flying = 1;
			r->delete_at_end = 1;
			r->unload_mode = (ev->ship_seat_mode == OF_EV_SHIP_SEAT_PELICAN_SIDES || ev->ship_seat_mode == OF_EV_SHIP_SEAT_SPIRIT_SIDES) ? 1 : 0;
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
				r->waypoints[1].pos[0] = ev->pos[0];        r->waypoints[1].pos[1] = ev->pos[1]; r->waypoints[1].pos[2] = ev->pos[2] + 3.5f; r->waypoints[1].speed = 10.0f; r->waypoints[1].unload_here = 1; r->waypoints[1].hover_seconds = (float)(ev->ship_unload_wait_sec > 0 ? ev->ship_unload_wait_sec : 5);
				r->waypoints[2].pos[0] = ev->pos[0] + 8.0f; r->waypoints[2].pos[1] = ev->pos[1]; r->waypoints[2].pos[2] = ev->pos[2] + 8.0f; r->waypoints[2].speed = 14.0f;
			}
			compute_route_timing_ticks(r, &total_ticks, &unload_tick);
		}
		remain_ticks = total_ticks - unload_tick;
		if (remain_ticks < 15) remain_ticks = 15;
		wait_ticks = (ev->ship_unload_wait_sec > 0 ? (int32_t)ev->ship_unload_wait_sec : 5) * 30;

		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		if (ev->start_trigger == 0)
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		ev_hsc_printf(a, "  (object_create_anew %s)\n", ship_name);
		ev_hsc_printf(a, "  (unit_set_enterable_by_player %s false)\n", ship_name);

		if (ev->ship_seat_mode == OF_EV_SHIP_SEAT_VEHICLE_DROP)
		{
			char crg_name[32], cargo_path[256], cargo_map[256];
			int cargo_src = OF_EV_TAG_SRC_NONE, no_slot;
			uint32_t cargo_grp = 'vehi';
			struct ev_tag_preset_spec wh_spec;
			make_sub_name(ev->name, "_crg", crg_name, sizeof(crg_name));
			wh_spec.group_tag = 'vehi';
			wh_spec.candidates = s_cand_warthog; wh_spec.candidate_count = (int)(sizeof(s_cand_warthog) / sizeof(s_cand_warthog[0]));
			wh_spec.keywords = s_kw_warthog; wh_spec.keyword_count = (int)(sizeof(s_kw_warthog) / sizeof(s_kw_warthog[0]));
			if (ev->item_tag_path[0])
				resolve_custom_or_preset(ev->item_tag_path, ev->item_source_map, wh_spec, cargo_path, sizeof(cargo_path), cargo_map, sizeof(cargo_map), &cargo_src);
			else
				openforge_events_resolve_event_item(ev, &cargo_grp, cargo_path, sizeof(cargo_path), cargo_map, sizeof(cargo_map), &cargo_src);
			if (cargo_grp != 'vehi')
			{
				cargo_grp = 'vehi';
				resolve_custom_or_preset(NULL, NULL, wh_spec, cargo_path, sizeof(cargo_path), cargo_map, sizeof(cargo_map), &cargo_src);
			}
			no_slot = alloc_named_obj(dst, crg_name, 1 /* vehicle */, ev->pos);
			if (no_slot >= 0 && no_slot < OPENFORGE_MAX_NAMED_OBJS)
			{
				dst->named_objects[no_slot].spawn_group_tag = 'vehi';
				snprintf(dst->named_objects[no_slot].spawn_tag_path, sizeof(dst->named_objects[no_slot].spawn_tag_path), "%s", cargo_path);
				snprintf(dst->named_objects[no_slot].spawn_source_map, sizeof(dst->named_objects[no_slot].spawn_source_map), "%s", cargo_map);
				dst->named_objects[no_slot].match_yaw = ev->yaw;
			}
			ev_hsc_printf(a, "  (object_create_anew %s)\n", crg_name);
			ev_hsc_printf(a, "  (unit_enter_vehicle %s %s \"cargo\")\n", crg_name, ship_name);
			ev_hsc_printf(a, "  (recording_play_and_delete %s \"%s\")\n", ship_name, rec_name);
			ev_hsc_printf(a, "  (sleep_until (<= (recording_time %s) %ld) 5)\n", ship_name, (long)remain_ticks);
			ev_hsc_printf(a, "  (vehicle_hover %s true)\n", ship_name);
			ev_hsc_printf(a, "  (vehicle_unload %s \"cargo\")\n", ship_name);
			ev_hsc_printf(a, "  (sleep %ld)\n", (long)wait_ticks);
			ev_hsc_printf(a, "  (vehicle_hover %s false)\n", ship_name);
			if (ev->on_complete == OF_EV_ONCOMP_CHAIN_NEXT && ev->chain_next_event >= 0)
				emit_on_complete_actions(dst, ev_idx, ev, a, ctx, "  ");
		}
		else
		{
			int is_spirit_seats = (ev->ship_seat_mode == OF_EV_SHIP_SEAT_SPIRIT_SIDES) ||
				(ev->ship_seat_mode == OF_EV_SHIP_SEAT_ALL && ev->ship_kind == OF_EV_SHIP_SPIRIT);
			char const *load_seat = is_spirit_seats ? "cd-passenger" : "p-rider";
			char const *check_seat = is_spirit_seats ? "cd-passengerl01" : "p-riderlf";
			emit_ai_place_for_event(dst, enc_slot, ev, a, "  ");
			ev_hsc_printf(a, "  (vehicle_load_magic %s \"%s\" (ai_actors \"%s\"))\n", ship_name, load_seat, ev->name);
			ev_hsc_printf(a, "  (recording_play_and_delete %s \"%s\")\n", ship_name, rec_name);
			ev_hsc_printf(a, "  (sleep_until (<= (recording_time %s) %ld) 5)\n", ship_name, (long)remain_ticks);
			ev_hsc_printf(a, "  (vehicle_hover %s true)\n", ship_name);
			if (ev->ship_seat_mode == OF_EV_SHIP_SEAT_PELICAN_SIDES)
			{
				ev_hsc_printf(a, "  (vehicle_unload %s \"p-riderl\")\n", ship_name);
				ev_hsc_printf(a, "  (sleep 20)\n");
				ev_hsc_printf(a, "  (vehicle_unload %s \"p-riderr\")\n", ship_name);
				ev_hsc_printf(a, "  (sleep 15)\n");
				ev_hsc_printf(a, "  (vehicle_unload %s \"p-rider\")\n", ship_name);
			}
			else if (ev->ship_seat_mode == OF_EV_SHIP_SEAT_SPIRIT_SIDES)
			{
				ev_hsc_printf(a, "  (vehicle_unload %s \"cd-passengerl\")\n", ship_name);
				ev_hsc_printf(a, "  (sleep 20)\n");
				ev_hsc_printf(a, "  (vehicle_unload %s \"cd-passengerr\")\n", ship_name);
				ev_hsc_printf(a, "  (sleep 15)\n");
				ev_hsc_printf(a, "  (vehicle_unload %s \"cd-passenger\")\n", ship_name);
			}
			else
			{
				ev_hsc_printf(a, "  (vehicle_unload %s \"%s\")\n", ship_name, load_seat);
			}
			ev_hsc_printf(a, "  (sleep_until (not (vehicle_test_seat_list %s \"%s\" (ai_actors \"%s\"))) 15 %ld)\n",
				ship_name, check_seat, ev->name, (long)wait_ticks);
			ev_hsc_printf(a, "  (sleep %ld)\n", (long)(wait_ticks > 60 ? wait_ticks / 2 : 30));
			ev_hsc_printf(a, "  (vehicle_hover %s false)\n", ship_name);
			emit_ai_post_place_actions(dst, enc_slot, ev_idx, ev, a, ctx);
			emit_host_clear_wait_and_complete(dst, ev_idx, ev, ev->name, a, ctx);
		}
		ev_hsc_printf(a, ")\n");
		if (ev->start_trigger != 2)
			add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_DOOR_SWITCH:
	{
		struct of_event_child const *tgt = find_first_child(ev_idx, OF_EVC_TARGET_OBJECT);
		char dr_name[32];
		float dpos[3] = { ev->pos[0] + 2.5f, ev->pos[1], ev->pos[2] };
		char const *vfn = ev_vol_test_fn(ev, ctx);
		struct of_event_def const *ai_wait = find_chained_ai_event(ev);
		if (!ai_wait)
			ai_wait = find_nearest_ai_event(ev_idx, ev);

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
		if (ev->door_action == OF_EV_DOOR_UNLOCK_POWER)
			ev_hsc_printf(a, "  (device_set_power %s 0.000)\n", dr_name);

		if (ev->door_trigger_mode == OF_EV_DOOR_TRIG_SWITCH)
		{
			char sw_name[32], dg_name[32];
			int sw_slot;
			make_sub_name(ev->name, "_sw", sw_name, sizeof(sw_name));
			make_sub_name(ev->name, "_dg", dg_name, sizeof(dg_name));
			sw_slot = alloc_named_obj(dst, sw_name, 8 /* control */, ev->pos);
			if (sw_slot >= 0 && sw_slot < OPENFORGE_MAX_NAMED_OBJS)
			{
				dst->named_objects[sw_slot].spawn_group_tag = 'ctrl';
				snprintf(dst->named_objects[sw_slot].spawn_tag_path, sizeof(dst->named_objects[sw_slot].spawn_tag_path),
					"%s", "levels\\b30\\devices\\interior tech objects\\holo control\\holo control");
				snprintf(dst->named_objects[sw_slot].device_group_name, sizeof(dst->named_objects[sw_slot].device_group_name),
					"%s", dg_name);
				dst->named_objects[sw_slot].match_yaw = ev->yaw;
			}
			if (ev->door_require_clear && ai_wait)
			{
				ev_hsc_printf(a, "  (device_set_power %s 0.000)\n", sw_name);
				if (ctx == OF_EV_CTX_MP)
				{
					ev_hsc_printf(a, "  (if (> (ai_living_count \"%s\") 0)\n", ai_wait->name);
					ev_hsc_printf(a, "    (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ai_wait->name);
					ev_hsc_printf(a, "  )\n");
				}
				else
				{
					ev_hsc_printf(a, "  (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ai_wait->name);
				}
			}
			ev_hsc_printf(a, "  (device_set_power %s 1.000)\n", sw_name);
			ev_hsc_printf(a, "  (sleep_until (> (device_get_position %s) 0.000) 5)\n", sw_name);
		}
		else if (ev->door_trigger_mode == OF_EV_DOOR_TRIG_AI_CLEAR && ai_wait)
		{
			if (ctx == OF_EV_CTX_MP)
			{
				ev_hsc_printf(a, "  (if (> (ai_living_count \"%s\") 0)\n", ai_wait->name);
				ev_hsc_printf(a, "    (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ai_wait->name);
				ev_hsc_printf(a, "  )\n");
			}
			else
			{
				ev_hsc_printf(a, "  (sleep_until (<= (ai_living_count \"%s\") 0) 5)\n", ai_wait->name);
			}
		}
		else
		{
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		}

		if (ev->door_action == OF_EV_DOOR_LOCK)
		{
			ev_hsc_printf(a, "  (device_operates_automatically_set %s false)\n", dr_name);
			ev_hsc_printf(a, "  (device_set_position %s 0.000)\n", dr_name);
		}
		else if (ev->door_action == OF_EV_DOOR_POWER_OFF)
		{
			ev_hsc_printf(a, "  (device_set_position %s 0.000)\n", dr_name);
			ev_hsc_printf(a, "  (device_set_power %s 0.000)\n", dr_name);
		}
		else if (ev->door_action == OF_EV_DOOR_UNLOCK_POWER)
		{
			ev_hsc_printf(a, "  (device_set_power %s 1.000)\n", dr_name);
			ev_hsc_printf(a, "  (device_set_position %s 1.000)\n", dr_name);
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
		emit_chain_wakes(ev, a, ctx, "  ", 1);
		ev_hsc_printf(a, ")\n");
		add_boot_wake(cc, run_scr);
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
		emit_chain_wakes(ev, a, ctx, "  ", 1);
		ev_hsc_printf(a, ")\n");
		add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_CUTSCENE_FLOW:
	{
		char const *vfn = ev_vol_test_fn(ev, ctx);
		int ft = (int)ev->fade_ticks;
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		ev_hsc_printf(a, "(script dormant %s\n", run_scr);
		ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		if (ev->flow_kind == OF_EV_FLOW_CHECKPOINT)
		{
			ev_hsc_printf(a, "  (game_save_no_timeout)\n");
		}
		else if (ev->flow_kind == OF_EV_FLOW_BSP_SWITCH)
		{
			struct of_event_child const *tp = find_first_child(ev_idx, OF_EVC_TELEPORT_DEST);
			char bsp_fl[32];
			make_sub_name(ev->name, "_bsp", bsp_fl, sizeof(bsp_fl));
			alloc_flag(dst, bsp_fl, tp ? tp->pos : ev->pos, tp ? tp->yaw : ev->yaw);
			ev_hsc_printf(a, "  (volume_teleport_players_not_inside \"%s\" \"%s\")\n", trig_name, bsp_fl);
			if (ft == 30)
			{
				cc->use_fade30_out = 1;
				ev_hsc_printf(a, "  (of_h_fade_out_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_out 0.00 0.00 0.00 %d)\n", ft);
				ev_hsc_printf(a, "  (sleep %d)\n", ft);
			}
			ev_hsc_printf(a, "  (switch_bsp %d)\n", (int)ev->bsp_index);
			if (ft == 30)
			{
				cc->use_fade30_in = 1;
				ev_hsc_printf(a, "  (of_h_fade_in_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_in 0.00 0.00 0.00 %d)\n", ft);
			}
		}
		else if (ev->flow_kind == OF_EV_FLOW_WIN_LEVEL)
		{
			ev_hsc_printf(a, "  (game_won)\n");
		}
		else if (ev->flow_kind == OF_EV_FLOW_TITLE_CARD)
		{
			char ttl_name[32];
			make_sub_name(ev->name, "_ttl", ttl_name, sizeof(ttl_name));
			alloc_title(dst, ttl_name, ev->message[0] ? ev->message : ev->name);
			ev_hsc_printf(a, "  (cinematic_show_letterbox true)\n");
			ev_hsc_printf(a, "  (cinematic_set_title \"%s\")\n", ttl_name);
			ev_hsc_printf(a, "  (sleep %d)\n", ft > 0 ? ft : 120);
			ev_hsc_printf(a, "  (cinematic_show_letterbox false)\n");
		}
		else
		{
			struct of_event_child const *cams[OPENFORGE_MAX_CAM_POINTS];
			int cc_cnt = 0, i, j;
			for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN && cc_cnt < OPENFORGE_MAX_CAM_POINTS; i++)
			{
				struct of_event_child const *c = openforge_events_child(i);
				if (c && c->event_idx == ev_idx && c->role == OF_EVC_CAMERA_POINT)
					cams[cc_cnt++] = c;
			}
			for (i = 0; i < cc_cnt - 1; i++)
			{
				for (j = i + 1; j < cc_cnt; j++)
				{
					if (cams[j]->order_index < cams[i]->order_index)
					{
						struct of_event_child const *tmp = cams[i];
						cams[i] = cams[j];
						cams[j] = tmp;
					}
				}
			}
			cc->use_cine_io = 1;
			if (ft == 30)
			{
				cc->use_fade30_out = 1;
				ev_hsc_printf(a, "  (of_h_fade_out_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_out 0.00 0.00 0.00 %d)\n", ft);
				ev_hsc_printf(a, "  (sleep %d)\n", ft);
			}
			ev_hsc_printf(a, "  (of_h_cine_in)\n");
			if (ft == 30)
			{
				cc->use_fade30_in = 1;
				ev_hsc_printf(a, "  (of_h_fade_in_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_in 0.00 0.00 0.00 %d)\n", ft);
			}
			for (i = 0; i < cc_cnt; i++)
			{
				char cam_name[32], sfx[8];
				snprintf(sfx, sizeof(sfx), "_c%d", i);
				make_sub_name(ev->name, sfx, cam_name, sizeof(cam_name));
				alloc_cam_point(dst, cam_name, cams[i]->pos, cams[i]->yaw, cams[i]->fov_deg, cams[i]->hold_ticks);
				ev_hsc_printf(a, "  (camera_set \"%s\" 45)\n", cam_name);
				ev_hsc_printf(a, "  (sleep %u)\n", (unsigned)(cams[i]->hold_ticks > 0 ? cams[i]->hold_ticks : 90));
			}
			if (ft == 30)
			{
				cc->use_fade30_out = 1;
				ev_hsc_printf(a, "  (of_h_fade_out_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_out 0.00 0.00 0.00 %d)\n", ft);
				ev_hsc_printf(a, "  (sleep %d)\n", ft);
			}
			ev_hsc_printf(a, "  (of_h_cine_out)\n");
			if (ft == 30)
			{
				cc->use_fade30_in = 1;
				ev_hsc_printf(a, "  (of_h_fade_in_30)\n");
			}
			else if (ft > 0)
			{
				ev_hsc_printf(a, "  (fade_in 0.00 0.00 0.00 %d)\n", ft);
			}
		}
		emit_chain_wakes(ev, a, ctx, "  ", 1);
		ev_hsc_printf(a, ")\n");
		add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_ITEM_VEHICLE:
	{
		struct of_event_child const *tgt = find_first_child(ev_idx, OF_EVC_TARGET_OBJECT);
		char itm_name[32];
		float ipos[3] = { ev->pos[0] + 2.5f, ev->pos[1], ev->pos[2] };
		float iyaw = tgt ? tgt->yaw : ev->yaw;
		float const *use_pos = tgt ? tgt->pos : ipos;
		uint32_t item_grp = 0u;
		char item_path[256];
		char item_map[256];
		int item_src = OF_EV_TAG_SRC_NONE;
		int obj_type, no_slot;

		openforge_events_resolve_event_item(ev, &item_grp, item_path, sizeof(item_path), item_map, sizeof(item_map), &item_src);
		obj_type = (item_grp == 'weap') ? 2 : ((item_grp == 'eqip') ? 3 : ((item_grp == 'scen') ? 6 : 1));
		ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));
		make_sub_name(ev->name, "_itm", itm_name, sizeof(itm_name));
		no_slot = alloc_named_obj(dst, itm_name, obj_type, use_pos);
		if (no_slot >= 0 && no_slot < OPENFORGE_MAX_NAMED_OBJS)
		{
			dst->named_objects[no_slot].spawn_group_tag = item_grp;
			snprintf(dst->named_objects[no_slot].spawn_tag_path, sizeof(dst->named_objects[no_slot].spawn_tag_path), "%s", item_path);
			snprintf(dst->named_objects[no_slot].spawn_source_map, sizeof(dst->named_objects[no_slot].spawn_source_map), "%s", item_map);
			dst->named_objects[no_slot].match_yaw = iyaw;
		}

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
			add_boot_wake(cc, run_scr);
		break;
	}

	case OF_EV_AUDIO_FX:
	{
		char const *vfn = ev_vol_test_fn(ev, ctx);
		char const *ind = ev->afx_repeat ? "      " : "  ";
		uint32_t afx_grp = 0u;
		char afx_path[256], afx_map[256];
		int afx_src = OF_EV_TAG_SRC_NONE;

		if (ev->afx_repeat || ev->start_trigger == 0)
			ensure_event_trigger_vol(dst, ev_idx, ev, trig_name, sizeof(trig_name));

		ev_hsc_printf(a, "(script %s %s\n", ev->afx_repeat ? "continuous" : "dormant", run_scr);
		if (ev->afx_repeat)
		{
			ev_hsc_printf(a, "  (sleep 15)\n");
			ev_hsc_printf(a, "  (if (%s \"%s\" (players))\n", vfn, trig_name);
			ev_hsc_printf(a, "    (begin\n");
		}
		else if (ev->start_trigger == 0)
		{
			ev_hsc_printf(a, "  (sleep_until (%s \"%s\" (players)) 5)\n", vfn, trig_name);
		}

		openforge_events_resolve_audio_fx(ev, &afx_grp, afx_path, sizeof(afx_path), afx_map, sizeof(afx_map), &afx_src);
		if (ev->audio_fx_kind == OF_EV_AFX_CAMERA_SHAKE)
		{
			int sp = ev->shake_preset % OF_EV_SHAKE_COUNT;
			cc->use_shake[sp] = 1;
			ev_hsc_printf(a, "%s(%s)\n", ind,
				sp == OF_EV_SHAKE_LIGHT ? "of_h_shake_sm" :
				(sp == OF_EV_SHAKE_HEAVY ? "of_h_shake_lg" : "of_h_shake_md"));
		}
		else if (ev->audio_fx_kind == OF_EV_AFX_MUSIC_ALT)
		{
			alloc_script_tag_import(dst, afx_grp, afx_path, afx_map);
			ev_hsc_printf(a, "%s(sound_looping_set_alternate \"%s\" true)\n", ind, afx_path);
		}
		else if (ev->audio_fx_kind == OF_EV_AFX_MUSIC_STOP)
		{
			alloc_script_tag_import(dst, afx_grp, afx_path, afx_map);
			ev_hsc_printf(a, "%s(sound_looping_stop \"%s\")\n", ind, afx_path);
		}
		else if (ev->audio_fx_kind == OF_EV_AFX_SOUND_SFX)
		{
			alloc_script_tag_import(dst, afx_grp, afx_path, afx_map);
			ev_hsc_printf(a, "%s(sound_impulse_start \"%s\" none 1.00)\n", ind, afx_path);
		}
		else if (ev->audio_fx_kind == OF_EV_AFX_EFFECT_BURST)
		{
			struct of_event_child const *nf = find_first_child(ev_idx, OF_EVC_NAV_FLAG);
			char fx_fl[32];
			float fpos[3] = { ev->pos[0], ev->pos[1], ev->pos[2] + 1.2f };
			alloc_script_tag_import(dst, afx_grp, afx_path, afx_map);
			make_sub_name(ev->name, "_fx", fx_fl, sizeof(fx_fl));
			alloc_flag(dst, fx_fl, nf ? nf->pos : fpos, nf ? nf->yaw : ev->yaw);
			ev_hsc_printf(a, "%s(effect_new \"%s\" \"%s\")\n", ind, afx_path, fx_fl);
		}
		else if (ev->audio_fx_kind == OF_EV_AFX_AI_DIALOGUE)
		{
			char dlg_name[32];
			make_sub_name(ev->name, "_dlg", dlg_name, sizeof(dlg_name));
			alloc_dialogue_conv(dst, ev, dlg_name, afx_path, afx_map);
			ev_hsc_printf(a, "%s(ai_conversation \"%s\")\n", ind, dlg_name);
		}
		else
		{
			alloc_script_tag_import(dst, afx_grp, afx_path, afx_map);
			ev_hsc_printf(a, "%s(sound_looping_start \"%s\" none 1.00)\n", ind, afx_path);
		}

		emit_chain_wakes(ev, a, ctx, ind, 1);
		if (ev->afx_repeat)
		{
			ev_hsc_printf(a, "      (sleep 90)\n");
			ev_hsc_printf(a, "    )\n");
			ev_hsc_printf(a, "  )\n");
		}
		ev_hsc_printf(a, ")\n");
		if (!ev->afx_repeat && ev->start_trigger != 2)
			add_boot_wake(cc, run_scr);
		break;
	}

	default:
		break;
	}
	return 1;
}

static void emit_shared_helpers_and_assemble(
	struct ev_compile_ctx const *cc,
	char const *body_hsc,
	char *out_buf,
	size_t out_cap,
	int *out_truncated)
{
	struct ev_hsc_acc fin;
	int i;

	fin.buf = out_buf;
	fin.len = 0;
	fin.cap = out_cap;
	fin.truncated = 0;
	out_buf[0] = '\0';

	if (cc->use_shake[OF_EV_SHAKE_LIGHT])
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_shake_sm\n"
			"  (player_effect_set_max_translation 0.06 0.06 0.06)\n"
			"  (player_effect_set_max_rotation 1.0 1.0 2.0)\n"
			"  (player_effect_set_max_rumble 0.40 0.40)\n"
			"  (player_effect_start 0.70 0.15)\n"
			"  (sleep 30)\n"
			"  (player_effect_stop 0.60)\n"
			")\n");
	}
	if (cc->use_shake[OF_EV_SHAKE_MEDIUM])
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_shake_md\n"
			"  (player_effect_set_max_translation 0.14 0.14 0.14)\n"
			"  (player_effect_set_max_rotation 2.0 2.0 4.0)\n"
			"  (player_effect_set_max_rumble 0.75 0.75)\n"
			"  (player_effect_start 1.00 0.20)\n"
			"  (sleep 60)\n"
			"  (player_effect_stop 1.00)\n"
			")\n");
	}
	if (cc->use_shake[OF_EV_SHAKE_HEAVY])
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_shake_lg\n"
			"  (player_effect_set_max_translation 0.28 0.28 0.28)\n"
			"  (player_effect_set_max_rotation 3.5 3.5 7.0)\n"
			"  (player_effect_set_max_rumble 1.00 1.00)\n"
			"  (player_effect_start 1.00 0.25)\n"
			"  (sleep 90)\n"
			"  (player_effect_stop 1.50)\n"
			")\n");
	}
	if (cc->use_cine_io)
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_cine_in\n"
			"  (player_enable_input false)\n"
			"  (cinematic_start)\n"
			"  (cinematic_show_letterbox true)\n"
			"  (camera_control true)\n"
			")\n"
			"(script static void of_h_cine_out\n"
			"  (camera_control false)\n"
			"  (cinematic_show_letterbox false)\n"
			"  (cinematic_stop)\n"
			"  (player_enable_input true)\n"
			")\n");
	}
	if (cc->use_fade30_out)
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_fade_out_30\n"
			"  (fade_out 0.00 0.00 0.00 30)\n"
			"  (sleep 30)\n"
			")\n");
	}
	if (cc->use_fade30_in)
	{
		ev_hsc_printf(&fin,
			"(script static void of_h_fade_in_30\n"
			"  (fade_in 0.00 0.00 0.00 30)\n"
			")\n");
	}

	if (body_hsc && body_hsc[0])
		ev_hsc_printf(&fin, "%s", body_hsc);

	if (cc->boot_count > 0)
	{
		ev_hsc_printf(&fin, "(script startup of_ev_boot\n");
		for (i = 0; i < cc->boot_count; i++)
			ev_hsc_printf(&fin, "  (wake %s)\n", cc->boot_wakes[i]);
		ev_hsc_printf(&fin, ")\n");
	}
	if (out_truncated && fin.truncated)
		*out_truncated = 1;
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
	struct ev_compile_ctx cc;
	int ctx = (ctx_mode == OF_EV_CTX_AUTO) ? openforge_events_detect_context_mode() : ctx_mode;
	int i;
	int32_t est_nodes = 0, est_scripts = 0, est_globals = 0;
	char *body_buf;
	int truncated = 0;

	if (err_buf && err_sz > 0)
		err_buf[0] = '\0';
	if (!dst_mission || !extra_hsc_out || extra_hsc_cap == 0)
	{
		if (err_buf && err_sz > 0)
			snprintf(err_buf, err_sz, "invalid event compiler output buffer");
		return 0;
	}

	extra_hsc_out[0] = '\0';
	body_buf = (char *)calloc(1, extra_hsc_cap);
	if (!body_buf)
	{
		if (err_buf && err_sz > 0)
			snprintf(err_buf, err_sz, "out of memory compiling events");
		return 0;
	}

	memset(&cc, 0, sizeof(cc));
	acc.buf = body_buf;
	acc.len = 0;
	acc.cap = extra_hsc_cap;
	acc.truncated = 0;

	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *ev = openforge_events_get(i);
		if (!ev || !ev->enabled)
			continue;
		if (!compile_single_event(i, dst_mission, &acc, &cc, ctx, err_buf, err_sz))
		{
			free(body_buf);
			return 0;
		}
	}
	truncated = acc.truncated;
	if (!truncated)
		emit_shared_helpers_and_assemble(&cc, body_buf, extra_hsc_out, extra_hsc_cap, &truncated);
	free(body_buf);

	if (truncated)
	{
		if (err_buf && err_sz > 0)
			snprintf(err_buf, err_sz, "Generated Event HaloScript exceeded %u bytes", (unsigned)extra_hsc_cap);
		return 0;
	}

	if (extra_hsc_out[0])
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
	struct ev_compile_ctx cc;
	int ctx = (ctx_mode == OF_EV_CTX_AUTO) ? openforge_events_detect_context_mode() : ctx_mode;
	char err[128];
	char *body_buf;
	int ok, truncated;

	if (!out_buf || out_cap == 0)
		return 0;
	out_buf[0] = '\0';
	if (!openforge_events_get(event_idx))
		return 0;

	tmp = (struct openforge_mission_state *)calloc(1, sizeof(*tmp));
	body_buf = (char *)calloc(1, out_cap);
	if (!tmp || !body_buf)
	{
		free(tmp);
		free(body_buf);
		return 0;
	}

	memset(&cc, 0, sizeof(cc));
	acc.buf = body_buf;
	acc.len = 0;
	acc.cap = out_cap;
	acc.truncated = 0;
	ok = compile_single_event(event_idx, tmp, &acc, &cc, ctx, err, sizeof(err));
	truncated = acc.truncated;
	if (ok && !truncated)
		emit_shared_helpers_and_assemble(&cc, body_buf, out_buf, out_cap, &truncated);
	free(body_buf);
	free(tmp);
	return ok && !truncated;
}
