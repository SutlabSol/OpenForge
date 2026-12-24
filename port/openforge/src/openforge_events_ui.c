/*
 * OPENFORGE_EVENTS_UI.C
 *
 * Compact Small-Font [V] Properties Menu for Core Event Markers and
 * Welded Child Points (CONTEXT-SPECIFIC OPTIONS, INLINE NAME EDITOR,
 * SUB-PAGES, LIVE HALOSCRIPT PREVIEW, CHILD INHERIT/CUSTOM OVERRIDES).
 */

#include "cseries.h"
#include "memory/data.h"
#include "cache/cache_files.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "hs/hs_scenario_definitions.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_hs_gen.h"
#include "openforge_stock_index.h"
#include "openforge_autosave.h"
#include "openforge_packs.h"
#include "openforge_blam_loader.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void forge_set_status(char const *fmt, ...);

enum
{
	EV_PAGE_MAIN = 0,
	EV_PAGE_SQUAD,
	EV_PAGE_WAVES,
	EV_PAGE_ONCOMP,
	EV_PAGE_ADD_CHILD,
	EV_PAGE_PREVIEW,
	EV_PAGE_RECIPES,
	EV_PAGE_TAG_PICKER
};

enum
{
	EV_PICK_ACTOR_A = 0,
	EV_PICK_ACTOR_B,
	EV_PICK_CHILD_ACTOR,
	EV_PICK_DROPSHIP,
	EV_PICK_ITEM,
	EV_PICK_CREW_VEHI,
	EV_PICK_AUDIO_FX
};

enum
{
	EV_FILT_ALL = 0,
	EV_FILT_IN_MAP,
	EV_FILT_BLAM,
	EV_FILT_PACKS,
	EV_FILT_MAPS,
	EV_FILT_COUNT
};

#define EV_PICKER_MAX_ITEMS   512
#define EV_PICKER_VISIBLE     10

struct ev_picker_item
{
	uint32_t group_tag;
	uint8_t src_kind;
	char tag_path[256];
	char source_map[256];
	char label[48];
	char badge[16];
};

struct ev_picker_cache
{
	struct ev_picker_item items[EV_PICKER_MAX_ITEMS];
	int count;
};

FORGE_HEAP_STATIC(struct ev_picker_cache, s_ev_pick_heap)
#define PICKER (FORGE_HEAP(s_ev_pick_heap))

enum
{
	ROW_EV_TYPE = 0,
	ROW_EV_NAME,
	ROW_EV_WELDED,
	ROW_EV_ENABLED,
	ROW_EV_AUTO_IMPORT,
	/* Trigger Zone */
	ROW_EV_TRIG_MODE,
	ROW_EV_TRIG_WHO,
	ROW_EV_TRIG_ALL,
	ROW_EV_TRIG_ACT,
	ROW_EV_TRIG_DELAY,
	/* AI / Waves / Dropship */
	ROW_EV_START_WHEN,
	ROW_EV_FF_PATTERN,
	ROW_EV_SHIP_KIND,
	ROW_EV_SHIP_SEAT,
	ROW_EV_SHIP_CARGO_TAG,
	ROW_EV_SHIP_WAIT,
	ROW_EV_PAGE_SQUAD,
	ROW_EV_PAGE_WAVES,
	ROW_EV_PAGE_ONCOMP,
	/* Door / Switch */
	ROW_EV_DOOR_ACT,
	ROW_EV_DOOR_TRIG,
	ROW_EV_DOOR_REQ_CLR,
	ROW_EV_DOOR_LINK,
	/* Objective / Nav */
	ROW_EV_OBJ_KIND,
	ROW_EV_NAV_ICON,
	ROW_EV_OBJ_HUD,
	ROW_EV_OBJ_SLOT,
	/* Cutscene / Flow */
	ROW_EV_FLOW_KIND,
	ROW_EV_TITLE_TEXT,
	ROW_EV_FLOW_BSP,
	ROW_EV_FLOW_FADE,
	ROW_EV_FLOW_SKIP,
	/* Item / Vehicle */
	ROW_EV_ITEM_PRESET,
	ROW_EV_ITEM_TRIG,
	ROW_EV_ITEM_RESPAWN,
	/* Dropship & Item Custom Tag Selectors */
	ROW_EV_SHIP_TAG,
	ROW_EV_ITEM_TAG,
	/* Shared Footer Actions */
	ROW_EV_REBUILD_KIT,
	ROW_EV_PAGE_ADD_CHILD,
	ROW_EV_PAGE_RECIPES,
	ROW_EV_PAGE_PREVIEW,
	ROW_EV_DELETE_EVENT,
	/* Audio / FX */
	ROW_EV_AFX_KIND,
	ROW_EV_AFX_TAG,
	ROW_EV_AFX_SHAKE,
	ROW_EV_AFX_REPEAT,
	/* Subpage: Squad */
	ROW_SQ_PRESET,
	ROW_SQ_ACTOR_A,
	ROW_SQ_B_PRESET,
	ROW_SQ_ACTOR_B,
	ROW_SQ_COUNT,
	ROW_SQ_DIFF_SCALE,
	ROW_SQ_CREW_MODE,
	ROW_SQ_CREW_TAG,
	ROW_SQ_BEHAVIOR,
	ROW_SQ_TEAM,
	ROW_SQ_IMPORT_NOW,
	ROW_SQ_BACK,
	/* Subpage: Waves */
	ROW_WV_MAX,
	ROW_WV_DELAY,
	ROW_WV_BACK,
	/* Subpage: On Complete */
	ROW_OC_ACTION,
	ROW_OC_CHAIN,
	ROW_OC_CHAIN2,
	ROW_OC_CHAIN3,
	ROW_OC_BACK,
	/* Subpage: Recipes */
	ROW_RC_PELICAN_WARTHOG,
	ROW_RC_HOLDOUT,
	ROW_RC_SWITCH_BREACH,
	ROW_RC_BOSS_ARENA,
	ROW_RC_BACK,
	/* Subpage: Add Child */
	ROW_AC_TRIG_BOX,
	ROW_AC_ENEMY,
	ROW_AC_SQUAD_B,
	ROW_AC_FIRE_POS,
	ROW_AC_WAYPOINT,
	ROW_AC_DROP_STOP,
	ROW_AC_CAMERA,
	ROW_AC_NAV,
	ROW_AC_TARGET_OBJ,
	ROW_AC_TELE_DEST,
	ROW_AC_BACK,
	/* Subpage: Preview */
	ROW_PV_SCROLL,
	ROW_PV_CONTEXT,
	ROW_PV_BACK,
	/* Child Main Page */
	ROW_CH_PARENT,
	ROW_CH_OVERRIDE,
	ROW_CH_SQ_PRESET,
	ROW_CH_ACTOR_TAG,
	ROW_CH_COUNT,
	ROW_CH_TEAM,
	ROW_CH_BOX_X,
	ROW_CH_BOX_Y,
	ROW_CH_BOX_Z,
	ROW_CH_ORDER,
	ROW_CH_CAM_FOV,
	ROW_CH_CAM_HOLD,
	ROW_CH_ITEM_PRESET,
	ROW_CH_SELECT_PARENT,
	ROW_CH_DELETE_CHILD
};

static struct
{
	int32_t target_live;
	int page;
	int cursor;
	int editing_mode; /* 0 = off, 1 = event name, 2 = title card text */
	char edit_buf[48];
	int preview_ctx;
	int preview_scroll;
	int preview_nodes;
	char preview_buf[4096];
	int pick_target;
	int pick_filter;
	int pick_scroll;
	int pick_return_page;
	int pick_return_cursor;
	int pick_is_core;
	int pick_owner_idx;
} s_ev_ui = { -1, EV_PAGE_MAIN, 0, 0, "", OF_EV_CTX_AUTO, 0, 0, "", EV_PICK_ACTOR_A, EV_FILT_ALL, 0, EV_PAGE_MAIN, 0, 1, -1 };

static int s_blam_scanned = 0;
static int s_packs_scanned = 0;

/* ---------- Cross-Source Engine Tag Resolver & Live Import */

static char const *ev_stristr(char const *hay, char const *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0])
		return NULL;
	nlen = strlen(needle);
	for (; *hay; hay++)
	{
		if (_strnicmp(hay, needle, nlen) == 0)
			return hay;
	}
	return NULL;
}

static void ev_leaf_tag_name(char const *path, char *out, size_t cap)
{
	char const *s1, *s2, *p;
	if (!out || cap == 0)
		return;
	if (!path || !path[0])
	{
		out[0] = '\0';
		return;
	}
	s1 = strrchr(path, '\\');
	s2 = strrchr(path, '/');
	p = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
	snprintf(out, cap, "%s", p ? p + 1 : path);
}

static void ev_leaf_map_name(char const *map_path, char *out, size_t cap)
{
	char tmp[64];
	char *dot;
	if (!out || cap == 0)
		return;
	if (!map_path || !map_path[0])
	{
		out[0] = '\0';
		return;
	}
	ev_leaf_tag_name(map_path, tmp, sizeof(tmp));
	dot = strrchr(tmp, '.');
	if (dot)
		*dot = '\0';
	snprintf(out, cap, "%s", tmp);
}

static void ev_format_source_badge(uint32_t group_tag, int src_kind, char const *source_map, char const *tag_path, char *out, size_t cap)
{
	char mleaf[24];
	if (!out || cap == 0)
		return;
	if (src_kind == OF_EV_TAG_SRC_IN_MAP || (group_tag != 0u && tag_path && tag_path[0] && tag_loaded((long)group_tag, tag_path) != NONE))
	{
		snprintf(out, cap, "[IN MAP]");
		return;
	}
	if (src_kind == OF_EV_TAG_SRC_BLAM_TAG)
	{
		snprintf(out, cap, "[TAG]");
		return;
	}
	if (src_kind == OF_EV_TAG_SRC_PACK)
	{
		snprintf(out, cap, "[PACK]");
		return;
	}
	if (source_map && source_map[0])
	{
		ev_leaf_map_name(source_map, mleaf, sizeof(mleaf));
		if (mleaf[0])
		{
			snprintf(out, cap, "[%s]", mleaf);
			return;
		}
	}
	if (src_kind == OF_EV_TAG_SRC_STOCK_MAP)
	{
		snprintf(out, cap, "[MAP]");
		return;
	}
	snprintf(out, cap, "[AUTO]");
}

static void ev_ensure_catalogs_scanned(int force_refresh)
{
	if (force_refresh || (!s_blam_scanned && openforge_blam_entry_count() == 0))
	{
		openforge_blam_scan_folders();
		s_blam_scanned = 1;
	}
	if (force_refresh || (!s_packs_scanned && openforge_packs_entry_count() == 0))
	{
		openforge_packs_scan(force_refresh);
		s_packs_scanned = 1;
	}
	if (force_refresh || !openforge_stock_index_ready())
		openforge_stock_index_scan(force_refresh);
}

static int ev_match_any_keyword(char const *path, char const *const *keywords, int kw_count)
{
	int k;
	if (!path || !path[0] || !keywords || kw_count <= 0)
		return 0;
	for (k = 0; k < kw_count; k++)
	{
		if (keywords[k] && keywords[k][0] && ev_stristr(path, keywords[k]))
			return 1;
	}
	return 0;
}

static int ev_engine_tag_resolver(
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
	int i, n;
	struct tag_iterator it;
	long ti;

	if (out_tag_path && out_tag_sz > 0) out_tag_path[0] = '\0';
	if (out_source_map && out_map_sz > 0) out_source_map[0] = '\0';
	if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_NONE;

	/* 1. Currently loaded map */
	for (i = 0; i < candidate_count; i++)
	{
		if (!candidates[i] || !candidates[i][0]) continue;
		if (tag_loaded((long)group_tag, candidates[i]) != NONE)
		{
			if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", candidates[i]);
			if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_IN_MAP;
			return 1;
		}
	}
	if (keyword_count > 0)
	{
		tag_iterator_new(&it, (long)group_tag);
		while ((ti = tag_iterator_next(&it)) != NONE)
		{
			char const *tn = tag_get_name(ti);
			if (ev_match_any_keyword(tn, keywords, keyword_count))
			{
				if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", tn);
				if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_IN_MAP;
				return 1;
			}
		}
	}

	ev_ensure_catalogs_scanned(0);

	/* 2. Loose HEK tags in OpenForge/tags/ */
	for (i = 0; i < candidate_count; i++)
	{
		struct openforge_blam_entry const *be = openforge_blam_find(group_tag, candidates[i]);
		if (be && be->tag_path[0])
		{
			if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", be->tag_path);
			if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_BLAM_TAG;
			return 1;
		}
	}
	n = openforge_blam_entry_count();
	for (i = 0; i < n && keyword_count > 0; i++)
	{
		struct openforge_blam_entry const *be = openforge_blam_entry_get(i);
		if (be && be->group_tag == group_tag && ev_match_any_keyword(be->tag_path, keywords, keyword_count))
		{
			if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", be->tag_path);
			if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_BLAM_TAG;
			return 1;
		}
	}

	/* 3. Enabled .ofpack packs */
	n = openforge_packs_entry_count();
	for (i = 0; i < n; i++)
	{
		struct openforge_pack_entry const *pe = openforge_packs_entry_get(i);
		struct openforge_pack_info const *pi;
		int match = 0, c_i;
		if (!pe || !pe->active || pe->group_tag != group_tag) continue;
		pi = openforge_packs_get(pe->pack_index);
		if (!pi || !pi->enabled) continue;
		for (c_i = 0; c_i < candidate_count && !match; c_i++)
		{
			if (candidates[c_i] && (_stricmp(pe->tag_path, candidates[c_i]) == 0 ||
				(pe->source_tag_path[0] && _stricmp(pe->source_tag_path, candidates[c_i]) == 0)))
				match = 1;
		}
		if (!match && keyword_count > 0)
		{
			match = ev_match_any_keyword(pe->tag_path, keywords, keyword_count) ||
				ev_match_any_keyword(pe->source_tag_path, keywords, keyword_count) ||
				ev_match_any_keyword(pe->display_name, keywords, keyword_count);
		}
		if (match)
		{
			char const *use_path = pe->source_tag_path[0] ? pe->source_tag_path : pe->tag_path;
			if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", use_path);
			if (pe->source_tag_path[0])
			{
				int si = openforge_stock_index_find_in_map(group_tag, pe->source_tag_path,
					pe->source_map[0] ? pe->source_map : NULL);
				if (si >= 0)
				{
					struct openforge_stock_entry const *se = openforge_stock_index_get(si);
					if (se && se->source_file[0] && out_source_map)
						snprintf(out_source_map, out_map_sz, "%s", se->source_file);
				}
			}
			if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_PACK;
			return 1;
		}
	}

	/* 4. Indexed campaign / custom / MCC donor maps */
	for (i = 0; i < candidate_count; i++)
	{
		int si = openforge_stock_index_find(group_tag, candidates[i]);
		if (si >= 0)
		{
			struct openforge_stock_entry const *se = openforge_stock_index_get(si);
			if (se && se->tag_path[0])
			{
				if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", se->tag_path);
				if (out_source_map && se->source_file[0]) snprintf(out_source_map, out_map_sz, "%s", se->source_file);
				if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_STOCK_MAP;
				return 1;
			}
		}
	}
	n = openforge_stock_index_count();
	for (i = 0; i < n && keyword_count > 0; i++)
	{
		struct openforge_stock_entry const *se = openforge_stock_index_get(i);
		if (se && se->group_tag == group_tag && ev_match_any_keyword(se->tag_path, keywords, keyword_count))
		{
			if (out_tag_path) snprintf(out_tag_path, out_tag_sz, "%s", se->tag_path);
			if (out_source_map && se->source_file[0]) snprintf(out_source_map, out_map_sz, "%s", se->source_file);
			if (out_source_kind) *out_source_kind = OF_EV_TAG_SRC_STOCK_MAP;
			return 1;
		}
	}
	return 0;
}

void openforge_events_register_engine_resolver(void)
{
	if (!openforge_events_get_tag_resolver())
		openforge_events_set_tag_resolver(ev_engine_tag_resolver);
}

static int ev_import_tag_live_now(uint32_t group_tag, char const *tag_path, char const *source_map)
{
	char leaf[48], mleaf[32];
	uint32_t actual_grp = group_tag;
	long idx;

	if (!tag_path || !tag_path[0])
		return 0;
	ev_leaf_tag_name(tag_path, leaf, sizeof(leaf));
	if (tag_loaded((long)group_tag, tag_path) != NONE)
	{
		forge_set_status("'%s' already loaded [IN MAP]", leaf);
		return 1;
	}
	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}
	if (source_map && source_map[0] && openforge_stock_index_find(group_tag, tag_path) < 0)
	{
		ev_leaf_map_name(source_map, mleaf, sizeof(mleaf));
		openforge_stock_index_register_temp_entry(group_tag, tag_path, mleaf, source_map, 0u);
	}
	idx = forge_resolve_engine_tag(group_tag, tag_path, &actual_grp);
	if (idx != NONE)
	{
		forge_set_status("Imported '%s' live into session!", leaf);
		return 1;
	}
	forge_set_status("Selected '%s' (auto-imports on Bake)", leaf);
	return 0;
}

int openforge_events_import_tag_live(uint32_t group_tag, char const *tag_path, char const *source_map)
{
	return ev_import_tag_live_now(group_tag, tag_path, source_map);
}

static int picker_has_dup(uint32_t group_tag, char const *tag_path)
{
	int i;
	for (i = 0; i < PICKER.count; i++)
	{
		if (PICKER.items[i].group_tag == group_tag &&
			_stricmp(PICKER.items[i].tag_path, tag_path) == 0)
			return 1;
	}
	return 0;
}

static void picker_push_item(uint32_t group_tag, int src_kind, char const *tag_path, char const *source_map, char const *opt_label)
{
	struct ev_picker_item *it;
	char leaf[48];
	if (PICKER.count >= EV_PICKER_MAX_ITEMS || !tag_path || !tag_path[0])
		return;
	if (picker_has_dup(group_tag, tag_path))
		return;
	it = &PICKER.items[PICKER.count++];
	memset(it, 0, sizeof(*it));
	it->group_tag = group_tag;
	it->src_kind = (uint8_t)src_kind;
	snprintf(it->tag_path, sizeof(it->tag_path), "%s", tag_path);
	if (source_map && source_map[0])
		snprintf(it->source_map, sizeof(it->source_map), "%s", source_map);
	ev_leaf_tag_name(tag_path, leaf, sizeof(leaf));
	snprintf(it->label, sizeof(it->label), "%s", (opt_label && opt_label[0]) ? opt_label : leaf);
	ev_format_source_badge(group_tag, src_kind, source_map, NULL, it->badge, sizeof(it->badge));
}

static uint32_t afx_expected_group(struct of_event_def const *ev)
{
	if (!ev || ev->audio_fx_kind == OF_EV_AFX_CAMERA_SHAKE)
		return 0u;
	if (ev->audio_fx_kind == OF_EV_AFX_EFFECT_BURST)
		return 'effe';
	if (ev->audio_fx_kind == OF_EV_AFX_SOUND_SFX || ev->audio_fx_kind == OF_EV_AFX_AI_DIALOGUE)
		return 'snd!';
	return 'lsnd';
}

static int picker_group_matches(int target, uint32_t g)
{
	if (target == EV_PICK_ITEM)
		return (g == 'vehi' || g == 'weap' || g == 'eqip');
	if (target == EV_PICK_DROPSHIP || target == EV_PICK_CREW_VEHI)
		return (g == 'vehi');
	if (target == EV_PICK_AUDIO_FX)
	{
		struct of_event_def const *ev = s_ev_ui.pick_is_core ? openforge_events_get(s_ev_ui.pick_owner_idx) : NULL;
		uint32_t want = afx_expected_group(ev);
		return want ? (g == want) : 0;
	}
	return (g == 'actv');
}

static void picker_rebuild_list(int force_refresh)
{
	static uint32_t const s_item_groups[3] = { 'vehi', 'weap', 'eqip' };
	uint32_t target_groups[3];
	int ng = 0, gi, i, n;
	int filt = s_ev_ui.pick_filter;

	openforge_events_register_engine_resolver();
	ev_ensure_catalogs_scanned(force_refresh);
	PICKER.count = 0;
	s_ev_ui.pick_scroll = 0;

	if (s_ev_ui.pick_target == EV_PICK_ITEM)
	{
		for (gi = 0; gi < 3; gi++) target_groups[ng++] = s_item_groups[gi];
	}
	else if (s_ev_ui.pick_target == EV_PICK_DROPSHIP || s_ev_ui.pick_target == EV_PICK_CREW_VEHI)
	{
		target_groups[ng++] = 'vehi';
	}
	else if (s_ev_ui.pick_target == EV_PICK_AUDIO_FX)
	{
		struct of_event_def const *ev = s_ev_ui.pick_is_core ? openforge_events_get(s_ev_ui.pick_owner_idx) : NULL;
		uint32_t want = afx_expected_group(ev);
		if (want) target_groups[ng++] = want;
	}
	else
	{
		target_groups[ng++] = 'actv';
	}

	/* 1. [IN MAP] */
	if (filt == EV_FILT_ALL || filt == EV_FILT_IN_MAP)
	{
		for (gi = 0; gi < ng; gi++)
		{
			struct tag_iterator it;
			long ti;
			tag_iterator_new(&it, (long)target_groups[gi]);
			while ((ti = tag_iterator_next(&it)) != NONE && PICKER.count < EV_PICKER_MAX_ITEMS)
			{
				char const *tn = tag_get_name(ti);
				if (tn && tn[0])
					picker_push_item(target_groups[gi], OF_EV_TAG_SRC_IN_MAP, tn, "", NULL);
			}
		}
	}

	/* 2. [TAG] OpenForge/tags/ */
	if (filt == EV_FILT_ALL || filt == EV_FILT_BLAM)
	{
		n = openforge_blam_entry_count();
		for (i = 0; i < n && PICKER.count < EV_PICKER_MAX_ITEMS; i++)
		{
			struct openforge_blam_entry const *be = openforge_blam_entry_get(i);
			if (be && picker_group_matches(s_ev_ui.pick_target, be->group_tag))
				picker_push_item(be->group_tag, OF_EV_TAG_SRC_BLAM_TAG, be->tag_path, "", NULL);
		}
	}

	/* 3. [PACK] .ofpack entries */
	if (filt == EV_FILT_ALL || filt == EV_FILT_PACKS)
	{
		n = openforge_packs_entry_count();
		for (i = 0; i < n && PICKER.count < EV_PICKER_MAX_ITEMS; i++)
		{
			struct openforge_pack_entry const *pe = openforge_packs_entry_get(i);
			struct openforge_pack_info const *pi;
			if (!pe || !pe->active || !picker_group_matches(s_ev_ui.pick_target, pe->group_tag))
				continue;
			pi = openforge_packs_get(pe->pack_index);
			if (!pi || !pi->enabled)
				continue;
			{
				char const *use_path = pe->source_tag_path[0] ? pe->source_tag_path : pe->tag_path;
				char const *smap = "";
				if (pe->source_tag_path[0])
				{
					int si = openforge_stock_index_find_in_map(pe->group_tag, pe->source_tag_path,
						pe->source_map[0] ? pe->source_map : NULL);
					if (si >= 0)
					{
						struct openforge_stock_entry const *se = openforge_stock_index_get(si);
						if (se && se->source_file[0]) smap = se->source_file;
					}
				}
				picker_push_item(pe->group_tag, OF_EV_TAG_SRC_PACK, use_path, smap, pe->display_name);
			}
		}
	}

	/* 4. [MAP] Stock / Campaign / Custom Maps */
	if (filt == EV_FILT_ALL || filt == EV_FILT_MAPS)
	{
		n = openforge_stock_index_count();
		for (i = 0; i < n && PICKER.count < EV_PICKER_MAX_ITEMS; i++)
		{
			struct openforge_stock_entry const *se = openforge_stock_index_get(i);
			if (se && picker_group_matches(s_ev_ui.pick_target, se->group_tag))
				picker_push_item(se->group_tag, OF_EV_TAG_SRC_STOCK_MAP, se->tag_path, se->source_file, NULL);
		}
	}
}

static void open_tag_picker(int pick_target, int is_core, int owner_idx, int ret_page, int ret_cursor)
{
	s_ev_ui.pick_target = pick_target;
	s_ev_ui.pick_is_core = is_core;
	s_ev_ui.pick_owner_idx = owner_idx;
	s_ev_ui.pick_return_page = ret_page;
	s_ev_ui.pick_return_cursor = ret_cursor;
	s_ev_ui.page = EV_PAGE_TAG_PICKER;
	picker_rebuild_list(0);
	s_ev_ui.cursor = (PICKER.count > 0) ? 2 : 1;
}

static void picker_close_restore(void)
{
	s_ev_ui.page = s_ev_ui.pick_return_page;
	s_ev_ui.cursor = s_ev_ui.pick_return_cursor;
}

static char const *const s_prefix_table[OF_EV_TYPE_COUNT] = {
	"trig_", "enc_", "wave_", "drop_", "door_", "obj_", "cut_", "item_", "fx_"
};

static int has_default_type_prefix(char const *name, int type)
{
	if (type < 0 || type >= OF_EV_TYPE_COUNT || !name)
		return 0;
	return _strnicmp(name, s_prefix_table[type], strlen(s_prefix_table[type])) == 0;
}

static void refresh_preview_buffer(int event_idx)
{
	int ctx = (s_ev_ui.preview_ctx == OF_EV_CTX_AUTO)
		? openforge_events_detect_context_mode()
		: s_ev_ui.preview_ctx;
	int32_t n_nodes = 0, n_scr = 0, n_glob = 0;
	char err[128];

	s_ev_ui.preview_buf[0] = '\0';
	s_ev_ui.preview_nodes = 0;
	s_ev_ui.preview_scroll = 0;
	if (!openforge_events_preview_hsc(event_idx, ctx, s_ev_ui.preview_buf, sizeof(s_ev_ui.preview_buf)))
	{
		snprintf(s_ev_ui.preview_buf, sizeof(s_ev_ui.preview_buf),
			"; Blocked in %s mode (SP / Co-op Only)", openforge_events_context_label(ctx));
		return;
	}
	if (openforge_hs_validate_source_safety(s_ev_ui.preview_buf, &n_nodes, &n_scr, &n_glob, err, sizeof(err)))
		s_ev_ui.preview_nodes = (int)n_nodes;
	else
		s_ev_ui.preview_nodes = -1;
}

static int ev_count_missing_tags(struct of_event_def const *ev)
{
	int missing = 0;
	char p[256], m[256], sv[32];
	int src = 0;
	uint32_t grp = 0u;

	if (!ev)
		return 0;
	if (ev->type == OF_EV_AI_ENCOUNTER || ev->type == OF_EV_FIREFIGHT_WAVE || ev->type == OF_EV_DROPSHIP)
	{
		p[0] = '\0'; m[0] = '\0';
		openforge_events_resolve_event_actor(ev, 0, p, sizeof(p), m, sizeof(m), &src);
		if (p[0] && tag_loaded('actv', p) == NONE) missing++;
		if (ev->squad_b_preset != 0 || ev->actor_b_tag_path[0])
		{
			p[0] = '\0'; m[0] = '\0';
			openforge_events_resolve_event_actor(ev, 1, p, sizeof(p), m, sizeof(m), &src);
			if (p[0] && tag_loaded('actv', p) == NONE) missing++;
		}
		if (ev->crew_mode != OF_EV_CREW_NONE)
		{
			p[0] = '\0'; m[0] = '\0'; sv[0] = '\0';
			openforge_events_resolve_crew_vehicle(ev, p, sizeof(p), m, sizeof(m), sv, sizeof(sv), &src);
			if (p[0] && tag_loaded('vehi', p) == NONE) missing++;
		}
		if (ev->type == OF_EV_DROPSHIP)
		{
			p[0] = '\0'; m[0] = '\0';
			openforge_events_resolve_event_ship(ev, p, sizeof(p), m, sizeof(m), &src);
			if (p[0] && tag_loaded('vehi', p) == NONE) missing++;
		}
	}
	else if (ev->type == OF_EV_ITEM_VEHICLE)
	{
		p[0] = '\0'; m[0] = '\0'; grp = 0u;
		openforge_events_resolve_event_item(ev, &grp, p, sizeof(p), m, sizeof(m), &src);
		if (p[0] && grp != 0u && tag_loaded((long)grp, p) == NONE) missing++;
	}
	else if (ev->type == OF_EV_AUDIO_FX)
	{
		p[0] = '\0'; m[0] = '\0'; grp = 0u;
		openforge_events_resolve_audio_fx(ev, &grp, p, sizeof(p), m, sizeof(m), &src);
		if (p[0] && grp != 0u && tag_loaded((long)grp, p) == NONE) missing++;
	}
	return missing;
}

static int build_core_rows(struct of_event_def const *ev, int *rows, int cap)
{
	int n = 0;
#define ADD_R(x) do { if (n < cap) rows[n++] = (x); } while (0)
	if (s_ev_ui.page == EV_PAGE_SQUAD)
	{
		ADD_R(ROW_SQ_PRESET);
		ADD_R(ROW_SQ_ACTOR_A);
		ADD_R(ROW_SQ_B_PRESET);
		ADD_R(ROW_SQ_ACTOR_B);
		ADD_R(ROW_SQ_COUNT);
		ADD_R(ROW_SQ_DIFF_SCALE);
		ADD_R(ROW_SQ_CREW_MODE);
		if (ev->crew_mode != OF_EV_CREW_NONE)
			ADD_R(ROW_SQ_CREW_TAG);
		ADD_R(ROW_SQ_BEHAVIOR);
		ADD_R(ROW_SQ_TEAM);
		ADD_R(ROW_SQ_IMPORT_NOW);
		ADD_R(ROW_SQ_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_WAVES)
	{
		ADD_R(ROW_WV_MAX);
		ADD_R(ROW_WV_DELAY);
		ADD_R(ROW_WV_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_ONCOMP)
	{
		ADD_R(ROW_OC_ACTION);
		ADD_R(ROW_OC_CHAIN);
		ADD_R(ROW_OC_CHAIN2);
		ADD_R(ROW_OC_CHAIN3);
		ADD_R(ROW_OC_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_RECIPES)
	{
		ADD_R(ROW_RC_PELICAN_WARTHOG);
		ADD_R(ROW_RC_HOLDOUT);
		ADD_R(ROW_RC_SWITCH_BREACH);
		ADD_R(ROW_RC_BOSS_ARENA);
		ADD_R(ROW_RC_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_ADD_CHILD)
	{
		ADD_R(ROW_AC_TRIG_BOX);
		ADD_R(ROW_AC_ENEMY);
		ADD_R(ROW_AC_SQUAD_B);
		ADD_R(ROW_AC_FIRE_POS);
		ADD_R(ROW_AC_WAYPOINT);
		ADD_R(ROW_AC_DROP_STOP);
		ADD_R(ROW_AC_CAMERA);
		ADD_R(ROW_AC_NAV);
		ADD_R(ROW_AC_TARGET_OBJ);
		ADD_R(ROW_AC_TELE_DEST);
		ADD_R(ROW_AC_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_PREVIEW)
	{
		ADD_R(ROW_PV_CONTEXT);
		ADD_R(ROW_PV_SCROLL);
		ADD_R(ROW_PV_BACK);
		return n;
	}

	/* EV_PAGE_MAIN */
	ADD_R(ROW_EV_TYPE);
	ADD_R(ROW_EV_NAME);
	ADD_R(ROW_EV_WELDED);
	ADD_R(ROW_EV_ENABLED);
	if (ev_count_missing_tags(ev) > 0)
		ADD_R(ROW_EV_AUTO_IMPORT);

	switch (ev->type)
	{
	case OF_EV_TRIGGER_ZONE:
		ADD_R(ROW_EV_TRIG_MODE);
		ADD_R(ROW_EV_TRIG_WHO);
		ADD_R(ROW_EV_TRIG_ALL);
		ADD_R(ROW_EV_TRIG_ACT);
		ADD_R(ROW_EV_TRIG_DELAY);
		ADD_R(ROW_OC_CHAIN);
		ADD_R(ROW_OC_CHAIN2);
		break;
	case OF_EV_AI_ENCOUNTER:
		ADD_R(ROW_EV_START_WHEN);
		ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_WAVES);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_FIREFIGHT_WAVE:
		ADD_R(ROW_EV_FF_PATTERN);
		ADD_R(ROW_EV_PAGE_WAVES);
		ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_DROPSHIP:
		ADD_R(ROW_EV_SHIP_KIND);
		ADD_R(ROW_EV_SHIP_TAG);
		ADD_R(ROW_EV_SHIP_SEAT);
		if (ev->ship_seat_mode == OF_EV_SHIP_SEAT_VEHICLE_DROP)
			ADD_R(ROW_EV_SHIP_CARGO_TAG);
		ADD_R(ROW_EV_START_WHEN);
		ADD_R(ROW_EV_SHIP_WAIT);
		if (ev->ship_seat_mode != OF_EV_SHIP_SEAT_VEHICLE_DROP)
			ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_DOOR_SWITCH:
		ADD_R(ROW_EV_DOOR_ACT);
		ADD_R(ROW_EV_DOOR_TRIG);
		ADD_R(ROW_EV_DOOR_REQ_CLR);
		ADD_R(ROW_EV_DOOR_LINK);
		ADD_R(ROW_OC_CHAIN);
		ADD_R(ROW_OC_CHAIN2);
		break;
	case OF_EV_OBJECTIVE_NAV:
		ADD_R(ROW_EV_OBJ_KIND);
		ADD_R(ROW_EV_NAV_ICON);
		ADD_R(ROW_EV_OBJ_HUD);
		ADD_R(ROW_EV_OBJ_SLOT);
		break;
	case OF_EV_CUTSCENE_FLOW:
		ADD_R(ROW_EV_FLOW_KIND);
		if (ev->flow_kind == OF_EV_FLOW_TITLE_CARD)
			ADD_R(ROW_EV_TITLE_TEXT);
		if (ev->flow_kind == OF_EV_FLOW_BSP_SWITCH)
			ADD_R(ROW_EV_FLOW_BSP);
		ADD_R(ROW_EV_FLOW_FADE);
		ADD_R(ROW_EV_FLOW_SKIP);
		ADD_R(ROW_OC_CHAIN);
		break;
	case OF_EV_ITEM_VEHICLE:
		ADD_R(ROW_EV_ITEM_PRESET);
		ADD_R(ROW_EV_ITEM_TAG);
		ADD_R(ROW_EV_ITEM_TRIG);
		ADD_R(ROW_EV_ITEM_RESPAWN);
		break;
	case OF_EV_AUDIO_FX:
		ADD_R(ROW_EV_AFX_KIND);
		if (ev->audio_fx_kind == OF_EV_AFX_CAMERA_SHAKE)
			ADD_R(ROW_EV_AFX_SHAKE);
		else
			ADD_R(ROW_EV_AFX_TAG);
		ADD_R(ROW_EV_START_WHEN);
		ADD_R(ROW_EV_AFX_REPEAT);
		ADD_R(ROW_OC_CHAIN);
		ADD_R(ROW_OC_CHAIN2);
		ADD_R(ROW_OC_CHAIN3);
		break;
	default:
		break;
	}

	ADD_R(ROW_EV_REBUILD_KIT);
	ADD_R(ROW_EV_PAGE_ADD_CHILD);
	ADD_R(ROW_EV_PAGE_RECIPES);
	ADD_R(ROW_EV_PAGE_PREVIEW);
	ADD_R(ROW_EV_DELETE_EVENT);
#undef ADD_R
	return n;
}

static int build_child_rows(struct of_event_child const *c, int *rows, int cap)
{
	int n = 0;
#define ADD_R(x) do { if (n < cap) rows[n++] = (x); } while (0)
	ADD_R(ROW_CH_PARENT);
	ADD_R(ROW_CH_OVERRIDE);
	if (c->override_mode)
	{
		if (c->role == OF_EVC_ENEMY_SPAWN || c->role == OF_EVC_SQUAD_B_SPAWN)
		{
			ADD_R(ROW_CH_SQ_PRESET);
			ADD_R(ROW_CH_ACTOR_TAG);
			ADD_R(ROW_CH_COUNT);
			ADD_R(ROW_CH_TEAM);
		}
		else if (c->role == OF_EVC_TRIGGER_BOX)
		{
			ADD_R(ROW_CH_BOX_X);
			ADD_R(ROW_CH_BOX_Y);
			ADD_R(ROW_CH_BOX_Z);
		}
		else if (c->role == OF_EVC_CAMERA_POINT)
		{
			ADD_R(ROW_CH_ORDER);
			ADD_R(ROW_CH_CAM_FOV);
			ADD_R(ROW_CH_CAM_HOLD);
		}
		else if (c->role == OF_EVC_PATROL_WAYPOINT || c->role == OF_EVC_DROPSHIP_STOP || c->role == OF_EVC_NAV_FLAG)
		{
			ADD_R(ROW_CH_ORDER);
		}
		else if (c->role == OF_EVC_TARGET_OBJECT)
		{
			ADD_R(ROW_CH_ITEM_PRESET);
		}
	}
	ADD_R(ROW_CH_SELECT_PARENT);
	ADD_R(ROW_CH_DELETE_CHILD);
#undef ADD_R
	return n;
}

/* ---------- Public Hooks */

int openforge_events_is_props_target(int32_t live_idx)
{
	int is_core = 0, idx = -1;
	return openforge_events_find_by_live(live_idx, &is_core, &idx);
}

void openforge_events_props_open(int32_t live_idx)
{
	openforge_events_register_engine_resolver();
	s_ev_ui.target_live = live_idx;
	s_ev_ui.page = EV_PAGE_MAIN;
	s_ev_ui.cursor = 0;
	s_ev_ui.editing_mode = 0;
	s_ev_ui.edit_buf[0] = '\0';
	s_ev_ui.preview_scroll = 0;
	s_ev_ui.preview_buf[0] = '\0';
}

void openforge_events_props_close(void)
{
	s_ev_ui.editing_mode = 0;
	s_ev_ui.page = EV_PAGE_MAIN;
	s_ev_ui.cursor = 0;
}

int openforge_events_props_back(void)
{
	if (s_ev_ui.editing_mode)
	{
		s_ev_ui.editing_mode = 0;
		return 1;
	}
	if (s_ev_ui.page == EV_PAGE_TAG_PICKER)
	{
		picker_close_restore();
		return 1;
	}
	if (s_ev_ui.page != EV_PAGE_MAIN)
	{
		s_ev_ui.page = EV_PAGE_MAIN;
		s_ev_ui.cursor = 0;
		return 1;
	}
	return 0;
}

int openforge_events_props_is_editing_text(void)
{
	return s_ev_ui.editing_mode != 0;
}

int openforge_events_props_handle_char(char ch)
{
	size_t len;
	if (!s_ev_ui.editing_mode)
		return 0;
	len = strlen(s_ev_ui.edit_buf);
	if (ch == '\b')
	{
		if (len > 0)
			s_ev_ui.edit_buf[len - 1] = '\0';
		return 1;
	}
	if (s_ev_ui.editing_mode == 2)
	{
		if ((isalnum((unsigned char)ch) || ch == ' ' || ch == '_' || ch == '-' ||
			ch == '.' || ch == ',' || ch == '!' || ch == '?' || ch == '\'') &&
			len + 1 < sizeof(s_ev_ui.edit_buf))
		{
			s_ev_ui.edit_buf[len] = ch;
			s_ev_ui.edit_buf[len + 1] = '\0';
			return 1;
		}
		return 0;
	}
	if ((isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == ' ') &&
		len + 1 < OPENFORGE_EVENT_NAME_MAX)
	{
		char mapped = (ch == '-' || ch == ' ') ? '_' : (char)tolower((unsigned char)ch);
		s_ev_ui.edit_buf[len] = mapped;
		s_ev_ui.edit_buf[len + 1] = '\0';
		return 1;
	}
	return 0;
}

static int wrap_step(int cur, int count, int dir)
{
	if (count <= 0)
		return 0;
	return (cur + count + (dir < 0 ? -1 : 1)) % count;
}

static float clampf_val(float v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static void format_short_tag_val(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	int src_kind,
	int is_auto,
	char *out,
	size_t cap)
{
	char leaf[32], badge[16];
	size_t max_leaf = 20;
	ev_leaf_tag_name(tag_path, leaf, sizeof(leaf));
	if (!leaf[0])
		snprintf(leaf, sizeof(leaf), "(none)");
	if (strlen(leaf) > max_leaf)
	{
		leaf[max_leaf - 2] = '.';
		leaf[max_leaf - 1] = '.';
		leaf[max_leaf] = '\0';
	}
	ev_format_source_badge(group_tag, src_kind, source_map, tag_path, badge, sizeof(badge));
	snprintf(out, cap, "%s%s %s", is_auto ? "*" : "", leaf, badge);
}

static uint32_t badge_color_for_src(int src_kind)
{
	switch (src_kind)
	{
	case OF_EV_TAG_SRC_IN_MAP:    return 0xFF70FF98u;
	case OF_EV_TAG_SRC_BLAM_TAG:  return 0xFF7CE8FFu;
	case OF_EV_TAG_SRC_PACK:      return 0xFFE890FFu;
	case OF_EV_TAG_SRC_STOCK_MAP: return 0xFFFFC860u;
	default:                      return 0xFFB8C8D8u;
	}
}

static void picker_apply_selection(struct ev_picker_item const *it)
{
	struct of_event_def *ev = s_ev_ui.pick_is_core
		? openforge_events_get_mut(s_ev_ui.pick_owner_idx)
		: NULL;
	struct of_event_child *ch = !s_ev_ui.pick_is_core
		? openforge_events_child_mut(s_ev_ui.pick_owner_idx)
		: NULL;

	if (s_ev_ui.pick_target == EV_PICK_ACTOR_A && ev)
	{
		if (it)
		{
			snprintf(ev->actor_tag_path, sizeof(ev->actor_tag_path), "%s", it->tag_path);
			snprintf(ev->actor_source_map, sizeof(ev->actor_source_map), "%s", it->source_map);
		}
		else
		{
			ev->actor_tag_path[0] = '\0';
			ev->actor_source_map[0] = '\0';
		}
	}
	else if (s_ev_ui.pick_target == EV_PICK_ACTOR_B && ev)
	{
		if (it)
		{
			snprintf(ev->actor_b_tag_path, sizeof(ev->actor_b_tag_path), "%s", it->tag_path);
			snprintf(ev->actor_b_source_map, sizeof(ev->actor_b_source_map), "%s", it->source_map);
		}
		else
		{
			ev->actor_b_tag_path[0] = '\0';
			ev->actor_b_source_map[0] = '\0';
		}
	}
	else if (s_ev_ui.pick_target == EV_PICK_CHILD_ACTOR && ch)
	{
		if (it)
		{
			ch->override_mode = 1;
			snprintf(ch->custom_actor_path, sizeof(ch->custom_actor_path), "%s", it->tag_path);
			snprintf(ch->custom_actor_source_map, sizeof(ch->custom_actor_source_map), "%s", it->source_map);
		}
		else
		{
			ch->custom_actor_path[0] = '\0';
			ch->custom_actor_source_map[0] = '\0';
		}
	}
	else if (s_ev_ui.pick_target == EV_PICK_DROPSHIP && ev)
	{
		if (it)
		{
			snprintf(ev->ship_tag_path, sizeof(ev->ship_tag_path), "%s", it->tag_path);
			snprintf(ev->ship_source_map, sizeof(ev->ship_source_map), "%s", it->source_map);
		}
		else
		{
			ev->ship_tag_path[0] = '\0';
			ev->ship_source_map[0] = '\0';
		}
	}
	else if ((s_ev_ui.pick_target == EV_PICK_ITEM || s_ev_ui.pick_target == EV_PICK_CREW_VEHI || s_ev_ui.pick_target == EV_PICK_AUDIO_FX) && ev)
	{
		if (it)
		{
			snprintf(ev->item_tag_path, sizeof(ev->item_tag_path), "%s", it->tag_path);
			snprintf(ev->item_source_map, sizeof(ev->item_source_map), "%s", it->source_map);
			ev->item_group_tag = it->group_tag;
			if (s_ev_ui.pick_target == EV_PICK_CREW_VEHI && ev->type != OF_EV_DROPSHIP && ev->crew_mode == OF_EV_CREW_NONE)
				ev->crew_mode = OF_EV_CREW_CUSTOM;
		}
		else
		{
			ev->item_tag_path[0] = '\0';
			ev->item_source_map[0] = '\0';
			ev->item_group_tag = 0u;
		}
	}

	if (it)
		ev_import_tag_live_now(it->group_tag, it->tag_path, it->source_map);
	else
		forge_set_status("Reset tag to auto preset");
}

static int picker_handle_input(
	int up_edge, int down_edge,
	int left_edge, int right_edge,
	int select_edge, int back_edge)
{
	int max_scroll;
	if (back_edge)
	{
		picker_close_restore();
		return 1;
	}
	max_scroll = (PICKER.count > EV_PICKER_VISIBLE) ? (PICKER.count - EV_PICKER_VISIBLE) : 0;

	if (up_edge)
	{
		if (s_ev_ui.cursor == 2)
		{
			if (s_ev_ui.pick_scroll > 0) s_ev_ui.pick_scroll--;
			else s_ev_ui.cursor = 1;
		}
		else if (s_ev_ui.cursor > 0)
		{
			s_ev_ui.cursor--;
		}
		else
		{
			int vis = PICKER.count - max_scroll;
			if (vis > EV_PICKER_VISIBLE) vis = EV_PICKER_VISIBLE;
			s_ev_ui.pick_scroll = max_scroll;
			s_ev_ui.cursor = (PICKER.count > 0) ? (2 + vis - 1) : 1;
		}
	}
	if (down_edge)
	{
		if (s_ev_ui.cursor < 2)
		{
			if (s_ev_ui.cursor == 0)
				s_ev_ui.cursor = 1;
			else if (PICKER.count > 0)
				s_ev_ui.cursor = 2;
			else
				s_ev_ui.cursor = 0;
		}
		else
		{
			int item_idx = s_ev_ui.pick_scroll + (s_ev_ui.cursor - 2);
			if (item_idx + 1 < PICKER.count)
			{
				if (s_ev_ui.cursor - 2 + 1 < EV_PICKER_VISIBLE)
					s_ev_ui.cursor++;
				else if (s_ev_ui.pick_scroll < max_scroll)
					s_ev_ui.pick_scroll++;
			}
			else
			{
				s_ev_ui.cursor = 0;
				s_ev_ui.pick_scroll = 0;
			}
		}
	}

	if (s_ev_ui.cursor == 0)
	{
		if (left_edge || right_edge)
		{
			s_ev_ui.pick_filter = wrap_step(s_ev_ui.pick_filter, EV_FILT_COUNT, left_edge ? -1 : 1);
			picker_rebuild_list(0);
		}
		else if (select_edge)
		{
			picker_rebuild_list(1);
			forge_set_status("Refreshed tag catalog (%d tags)", PICKER.count);
		}
	}
	else if (s_ev_ui.cursor == 1)
	{
		if (select_edge)
		{
			picker_apply_selection(NULL);
			picker_close_restore();
		}
	}
	else
	{
		int item_idx = s_ev_ui.pick_scroll + (s_ev_ui.cursor - 2);
		if (left_edge || right_edge)
		{
			int delta = left_edge ? -8 : 8;
			int next = item_idx + delta;
			if (next < 0) next = 0;
			if (next >= PICKER.count) next = PICKER.count > 0 ? PICKER.count - 1 : 0;
			if (next < s_ev_ui.pick_scroll)
				s_ev_ui.pick_scroll = next;
			else if (next >= s_ev_ui.pick_scroll + EV_PICKER_VISIBLE)
				s_ev_ui.pick_scroll = next - EV_PICKER_VISIBLE + 1;
			if (s_ev_ui.pick_scroll < 0) s_ev_ui.pick_scroll = 0;
			if (s_ev_ui.pick_scroll > max_scroll) s_ev_ui.pick_scroll = max_scroll;
			s_ev_ui.cursor = 2 + (next - s_ev_ui.pick_scroll);
		}
		else if (select_edge && item_idx >= 0 && item_idx < PICKER.count)
		{
			picker_apply_selection(&PICKER.items[item_idx]);
			picker_close_restore();
		}
	}
	return 1;
}

static void picker_draw(short win_x0, short win_y0, long font_index)
{
	static char const *const s_filt_names[EV_FILT_COUNT] = {
		"ALL SOURCES", "IN MAP", "MY TAGS", "PACKS", "MAPS"
	};
	static char const *const s_tgt_titles[7] = {
		"PICK PRIMARY AI TAG",
		"PICK SQUAD B AI TAG",
		"PICK POINT AI TAG",
		"PICK DROPSHIP VEHICLE",
		"PICK ITEM / VEHICLE TAG",
		"PICK VEHICLE TAG",
		"PICK AUDIO / FX TAG"
	};
	short box_w = 432;
	short row_h = 20;
	short px0 = (short)(win_x0 + 16);
	short py0 = (short)(win_y0 + 34);
	short px1 = (short)(px0 + box_w);
	int vis = PICKER.count - s_ev_ui.pick_scroll;
	int i;
	short total_rows, box_h, py1, foot_y0, ry0, ry1;
	char count_str[32], full_info[128];
	int hi_idx = (s_ev_ui.cursor >= 2) ? (s_ev_ui.pick_scroll + (s_ev_ui.cursor - 2)) : -1;

	if (vis < 0) vis = 0;
	if (vis > EV_PICKER_VISIBLE) vis = EV_PICKER_VISIBLE;
	total_rows = (short)(2 + (vis > 0 ? vis : 1));
	box_h = (short)(30 + total_rows * row_h + 26 + 24);
	py1 = (short)(py0 + box_h);

	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 12), (short)(py0 + 6),
		s_tgt_titles[s_ev_ui.pick_target % 7], 0xFFFFD860u);
	snprintf(count_str, sizeof(count_str), "%d FOUND", PICKER.count);
	openforge_ui_draw_str_box(0, font_index, (short)(px1 - 120), (short)(py0 + 4),
		(short)(px1 - 12), (short)(py0 + 22), 1, count_str, 0xFF9AC8EAu);

	/* Row 0: Filter */
	ry0 = (short)(py0 + 26);
	ry1 = (short)(ry0 + row_h - 2);
	openforge_ui_draw_row_bar(s_ev_ui.cursor == 0, (short)(px0 + 8), ry0, (short)(px1 - 8), ry1);
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 1), (short)(px0 + 170), ry1, 0,
		"FILTER [L/R]:", s_ev_ui.cursor == 0 ? 0xFFFFFFFFu : 0xFF9AC8EAu);
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 172), (short)(ry0 + 1), (short)(px1 - 14), ry1, 1,
		s_filt_names[s_ev_ui.pick_filter % EV_FILT_COUNT], s_ev_ui.cursor == 0 ? 0xFF78FF9Au : 0xFFE2EBF5u);

	/* Row 1: Auto Preset */
	ry0 = (short)(py0 + 26 + row_h);
	ry1 = (short)(ry0 + row_h - 2);
	openforge_ui_draw_row_bar(s_ev_ui.cursor == 1, (short)(px0 + 8), ry0, (short)(px1 - 8), ry1);
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 1), (short)(px1 - 14), ry1, 0,
		"< USE AUTO PRESET TAG >", s_ev_ui.cursor == 1 ? 0xFF78FF9Au : 0xFFFFD860u);

	/* Tag rows */
	if (PICKER.count == 0)
	{
		ry0 = (short)(py0 + 26 + 2 * row_h);
		ry1 = (short)(ry0 + row_h - 2);
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 1), (short)(px1 - 14), ry1, 2,
			"(No matching tags in this source - try ALL SOURCES)", 0xFFAECAE4u);
	}
	else
	{
		for (i = 0; i < vis; i++)
		{
			struct ev_picker_item const *it = &PICKER.items[s_ev_ui.pick_scroll + i];
			int sel = (s_ev_ui.cursor == 2 + i);
			ry0 = (short)(py0 + 26 + (2 + i) * row_h);
			ry1 = (short)(ry0 + row_h - 2);
			openforge_ui_draw_row_bar(sel, (short)(px0 + 8), ry0, (short)(px1 - 8), ry1);
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 1), (short)(px1 - 92), ry1, 0,
				it->label, sel ? 0xFFFFFFFFu : 0xFFE2EBF5u);
			openforge_ui_draw_str_box(0, font_index, (short)(px1 - 90), (short)(ry0 + 1), (short)(px1 - 14), ry1, 1,
				it->badge, badge_color_for_src(it->src_kind));
		}
	}

	foot_y0 = (short)(py1 - 46);
	openforge_ui_draw_rect((short)(px0 + 8), foot_y0, (short)(px1 - 8), (short)(foot_y0 + 20), 0xC008101Eu);
	if (hi_idx >= 0 && hi_idx < PICKER.count)
	{
		char const *tp = PICKER.items[hi_idx].tag_path;
		size_t plen = strlen(tp);
		if (plen > 56)
			snprintf(full_info, sizeof(full_info), "...%s", tp + (plen - 53));
		else
			snprintf(full_info, sizeof(full_info), "%s", tp);
	}
	else if (s_ev_ui.cursor == 0)
	{
		snprintf(full_info, sizeof(full_info), "[ENTER] rescan OpenForge/tags, .ofpack & maps");
	}
	else
	{
		snprintf(full_info, sizeof(full_info), "Auto-resolves best match from preset across all sources");
	}
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 12), (short)(foot_y0 + 2),
		(short)(px1 - 12), (short)(foot_y0 + 18), 0, full_info, 0xFF8CE8FFu);

	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 10), (short)(py1 - 22), (short)(px1 - 10), (short)(py1 - 4),
		2, "[UP/DN] TAG  [L/R] PAGE  [ENTER] PICK & IMPORT  [ESC] BACK", 0xFFAECAE4u);
}

static void cycle_chain_slot(int self_idx, int16_t *io_slot, int step_dir)
{
	int cand = *io_slot;
	int tries;
	for (tries = 0; tries <= OPENFORGE_MAX_EVENTS + 1; tries++)
	{
		cand += (step_dir > 0 ? 1 : -1);
		if (cand >= OPENFORGE_MAX_EVENTS) cand = -1;
		if (cand < -1) cand = OPENFORGE_MAX_EVENTS - 1;
		if (cand == -1) { *io_slot = -1; break; }
		if (cand != self_idx && openforge_events_get(cand) != NULL)
		{
			*io_slot = (int16_t)cand;
			break;
		}
	}
}

int openforge_events_props_input(
	int32_t live_idx,
	int up_edge, int down_edge,
	int left_edge, int right_edge,
	int left_hold, int right_hold,
	int select_edge, int back_edge, int del_edge)
{
	int is_core = 0, idx = -1;
	int rows[24];
	int row_count, rcode;
	int step_dir = left_edge ? -1 : (right_edge || select_edge ? 1 : 0);
	int hold_dir = left_hold ? -1 : (right_hold ? 1 : 0);

	(void)del_edge;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
		return 0;
	if (s_ev_ui.target_live != live_idx)
		openforge_events_props_open(live_idx);

	if (s_ev_ui.page == EV_PAGE_TAG_PICKER)
		return picker_handle_input(up_edge, down_edge, left_edge, right_edge, select_edge, back_edge);

	/* Inline event name / title card text editing */
	if (is_core && s_ev_ui.editing_mode)
	{
		struct of_event_def *ev = openforge_events_get_mut(idx);
		if (select_edge && ev)
		{
			if (s_ev_ui.editing_mode == 2)
			{
				snprintf(ev->message, sizeof(ev->message), "%s", s_ev_ui.edit_buf);
				forge_set_status("Title set to '%s'", ev->message[0] ? ev->message : ev->name);
			}
			else
			{
				char final_name[OPENFORGE_EVENT_NAME_MAX];
				openforge_events_make_unique_name(idx, s_ev_ui.edit_buf, final_name, sizeof(final_name));
				snprintf(ev->name, sizeof(ev->name), "%s", final_name);
				forge_set_status("Event renamed to '%s'", ev->name);
			}
			s_ev_ui.editing_mode = 0;
		}
		else if (back_edge)
		{
			s_ev_ui.editing_mode = 0;
		}
		return 1;
	}

	if (is_core)
	{
		struct of_event_def *ev = openforge_events_get_mut(idx);
		if (!ev)
			return 0;
		row_count = build_core_rows(ev, rows, 24);
		if (row_count <= 0)
			return 0;
		if (s_ev_ui.cursor >= row_count)
			s_ev_ui.cursor = row_count - 1;
		if (up_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor == 0) ? (row_count - 1) : (s_ev_ui.cursor - 1);
		if (down_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor + 1 >= row_count) ? 0 : (s_ev_ui.cursor + 1);
		if (back_edge)
		{
			if (s_ev_ui.page != EV_PAGE_MAIN)
			{
				s_ev_ui.page = EV_PAGE_MAIN;
				s_ev_ui.cursor = 0;
				return 1;
			}
			return 2; /* Request panel close */
		}

		rcode = rows[s_ev_ui.cursor];
		switch (rcode)
		{
		case ROW_EV_TYPE:
			if (left_edge || right_edge || select_edge)
			{
				int old_type = ev->type;
				int new_type = wrap_step(ev->type, OF_EV_TYPE_COUNT, left_edge ? -1 : 1);
				ev->type = (uint8_t)new_type;
				if (has_default_type_prefix(ev->name, old_type))
				{
					char nb[OPENFORGE_EVENT_NAME_MAX];
					snprintf(nb, sizeof(nb), "%s01", s_prefix_table[new_type]);
					openforge_events_make_unique_name(idx, nb, ev->name, sizeof(ev->name));
				}
				openforge_event_rebuild_default_kit(idx);
				forge_set_status("Event '%s' -> %s kit rebuilt", ev->name, openforge_event_type_name(new_type));
			}
			break;
		case ROW_EV_NAME:
			if (select_edge)
			{
				s_ev_ui.editing_mode = 1;
				snprintf(s_ev_ui.edit_buf, sizeof(s_ev_ui.edit_buf), "%s", ev->name);
			}
			break;
		case ROW_EV_WELDED:
			if (step_dir) ev->welded_kit = !ev->welded_kit;
			break;
		case ROW_EV_ENABLED:
			if (step_dir) ev->enabled = !ev->enabled;
			break;
		case ROW_EV_AUTO_IMPORT:
			if (select_edge)
			{
				char p[256], m[256], sv[32];
				int src = 0, missing = 0, imported = 0;
				uint32_t grp = 0u;
				if (!openforge_stock_index_ready())
					openforge_stock_index_load_cached_only();
				if (ev->type == OF_EV_AI_ENCOUNTER || ev->type == OF_EV_FIREFIGHT_WAVE || ev->type == OF_EV_DROPSHIP)
				{
					p[0] = '\0'; m[0] = '\0';
					openforge_events_resolve_event_actor(ev, 0, p, sizeof(p), m, sizeof(m), &src);
					if (p[0] && tag_loaded('actv', p) == NONE) { missing++; if (openforge_events_import_tag_live('actv', p, m)) imported++; }
					if (ev->squad_b_preset != 0 || ev->actor_b_tag_path[0])
					{
						p[0] = '\0'; m[0] = '\0';
						openforge_events_resolve_event_actor(ev, 1, p, sizeof(p), m, sizeof(m), &src);
						if (p[0] && tag_loaded('actv', p) == NONE) { missing++; if (openforge_events_import_tag_live('actv', p, m)) imported++; }
					}
					if (ev->crew_mode != OF_EV_CREW_NONE)
					{
						p[0] = '\0'; m[0] = '\0'; sv[0] = '\0';
						openforge_events_resolve_crew_vehicle(ev, p, sizeof(p), m, sizeof(m), sv, sizeof(sv), &src);
						if (p[0] && tag_loaded('vehi', p) == NONE) { missing++; if (openforge_events_import_tag_live('vehi', p, m)) imported++; }
					}
					if (ev->type == OF_EV_DROPSHIP)
					{
						p[0] = '\0'; m[0] = '\0';
						openforge_events_resolve_event_ship(ev, p, sizeof(p), m, sizeof(m), &src);
						if (p[0] && tag_loaded('vehi', p) == NONE) { missing++; if (openforge_events_import_tag_live('vehi', p, m)) imported++; }
					}
				}
				else if (ev->type == OF_EV_ITEM_VEHICLE)
				{
					p[0] = '\0'; m[0] = '\0'; grp = 0u;
					openforge_events_resolve_event_item(ev, &grp, p, sizeof(p), m, sizeof(m), &src);
					if (p[0] && grp != 0u && tag_loaded((long)grp, p) == NONE) { missing++; if (openforge_events_import_tag_live(grp, p, m)) imported++; }
				}
				else if (ev->type == OF_EV_AUDIO_FX)
				{
					p[0] = '\0'; m[0] = '\0'; grp = 0u;
					openforge_events_resolve_audio_fx(ev, &grp, p, sizeof(p), m, sizeof(m), &src);
					if (p[0] && grp != 0u && tag_loaded((long)grp, p) == NONE) { missing++; if (openforge_events_import_tag_live(grp, p, m)) imported++; }
				}
				if (imported > 0)
					openforge_autosave_mark_dirty();
				forge_set_status("Auto-imported %d/%d missing tags for '%s'", imported, missing, ev->name);
			}
			break;
		case ROW_EV_TRIG_MODE:
			if (step_dir) ev->trig_mode = (uint8_t)wrap_step(ev->trig_mode, OF_EV_TRIG_MODE_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_WHO:
			if (step_dir) ev->trig_who = (uint8_t)wrap_step(ev->trig_who, OF_EV_TRIG_WHO_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_ALL:
			if (step_dir) ev->trig_require_all = !ev->trig_require_all;
			break;
		case ROW_EV_TRIG_ACT:
			if (step_dir) ev->trig_action = (uint8_t)wrap_step(ev->trig_action, OF_EV_ACT_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_DELAY:
			if (step_dir) ev->delay_sec = (uint8_t)wrap_step(ev->delay_sec, 31, step_dir);
			break;
		case ROW_EV_START_WHEN:
			if (step_dir) ev->start_trigger = (uint8_t)wrap_step(ev->start_trigger, 3, step_dir);
			break;
		case ROW_EV_FF_PATTERN:
			if (step_dir) ev->squad_preset = (uint8_t)wrap_step(ev->squad_preset, OF_EV_FF_PATTERN_COUNT, step_dir);
			break;
		case ROW_EV_SHIP_KIND:
			if (step_dir)
			{
				ev->ship_kind = (uint8_t)wrap_step(ev->ship_kind, OF_EV_SHIP_COUNT, step_dir);
				ev->ship_tag_path[0] = '\0';
				ev->ship_source_map[0] = '\0';
			}
			break;
		case ROW_EV_SHIP_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_DROPSHIP, 1, idx, EV_PAGE_MAIN, s_ev_ui.cursor);
			break;
		case ROW_EV_SHIP_SEAT:
			if (step_dir) ev->ship_seat_mode = (uint8_t)wrap_step(ev->ship_seat_mode, OF_EV_SHIP_SEAT_COUNT, step_dir);
			break;
		case ROW_EV_SHIP_CARGO_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_CREW_VEHI, 1, idx, EV_PAGE_MAIN, s_ev_ui.cursor);
			break;
		case ROW_EV_SHIP_WAIT:
			if (step_dir) ev->ship_unload_wait_sec = (uint8_t)wrap_step(ev->ship_unload_wait_sec, 21, step_dir);
			break;
		case ROW_EV_DOOR_ACT:
			if (step_dir) ev->door_action = (uint8_t)wrap_step(ev->door_action, OF_EV_DOOR_COUNT, step_dir);
			break;
		case ROW_EV_DOOR_TRIG:
			if (step_dir) ev->door_trigger_mode = (uint8_t)wrap_step(ev->door_trigger_mode, OF_EV_DOOR_TRIG_COUNT, step_dir);
			break;
		case ROW_EV_DOOR_REQ_CLR:
			if (step_dir) ev->door_require_clear = !ev->door_require_clear;
			break;
		case ROW_EV_DOOR_LINK:
			if (select_edge || left_edge || right_edge)
			{
				int32_t nearest = openforge_events_pick_nearest_door(ev->pos, 25.0f);
				ev->linked_object_live_idx = nearest;
				forge_set_status(nearest >= 0 ? "Linked Door/Object #%d" : "Auto-nearest Door mode", (int)nearest);
			}
			break;
		case ROW_EV_OBJ_KIND:
			if (step_dir) ev->obj_kind = (uint8_t)wrap_step(ev->obj_kind, OF_EV_OBJ_KIND_COUNT, step_dir);
			break;
		case ROW_EV_NAV_ICON:
			if (step_dir) ev->nav_icon = (uint8_t)wrap_step(ev->nav_icon, OF_EV_NAV_ICON_COUNT, step_dir);
			break;
		case ROW_EV_OBJ_HUD:
			if (step_dir) ev->show_objective_hud = !ev->show_objective_hud;
			break;
		case ROW_EV_OBJ_SLOT:
			if (step_dir) ev->obj_slot = (uint8_t)wrap_step(ev->obj_slot, 8, step_dir);
			break;
		case ROW_EV_FLOW_KIND:
			if (step_dir) ev->flow_kind = (uint8_t)wrap_step(ev->flow_kind, OF_EV_FLOW_COUNT, step_dir);
			break;
		case ROW_EV_TITLE_TEXT:
			if (select_edge)
			{
				s_ev_ui.editing_mode = 2;
				snprintf(s_ev_ui.edit_buf, sizeof(s_ev_ui.edit_buf), "%s",
					ev->message[0] ? ev->message : ev->name);
			}
			break;
		case ROW_EV_FLOW_BSP:
			if (step_dir) ev->bsp_index = (uint8_t)wrap_step(ev->bsp_index, 8, step_dir);
			break;
		case ROW_EV_FLOW_FADE:
			if (step_dir)
			{
				int ft = (int)ev->fade_ticks + step_dir * 15;
				if (ft < 0) ft = 120;
				if (ft > 120) ft = 0;
				ev->fade_ticks = (uint8_t)ft;
			}
			break;
		case ROW_EV_FLOW_SKIP:
			if (step_dir) ev->skippable = !ev->skippable;
			break;
		case ROW_EV_ITEM_PRESET:
			if (step_dir)
			{
				ev->spawn_preset = (uint8_t)wrap_step(ev->spawn_preset, OF_EV_SPAWN_PRESET_COUNT, step_dir);
				ev->item_tag_path[0] = '\0';
				ev->item_source_map[0] = '\0';
				ev->item_group_tag = 0u;
			}
			break;
		case ROW_EV_ITEM_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_ITEM, 1, idx, EV_PAGE_MAIN, s_ev_ui.cursor);
			break;
		case ROW_EV_ITEM_TRIG:
			if (step_dir) ev->spawn_trigger = (uint8_t)wrap_step(ev->spawn_trigger, 3, step_dir);
			break;
		case ROW_EV_ITEM_RESPAWN:
			if (step_dir)
			{
				int rs = (int)ev->respawn_sec + step_dir * 15;
				if (rs < 0) rs = 120;
				if (rs > 120) rs = 0;
				ev->respawn_sec = (uint8_t)rs;
			}
			break;
		case ROW_EV_PAGE_SQUAD:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_SQUAD; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_WAVES:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_WAVES; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_ONCOMP:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_ONCOMP; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_ADD_CHILD:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_ADD_CHILD; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_RECIPES:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_RECIPES; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_AFX_KIND:
			if (step_dir)
			{
				ev->audio_fx_kind = (uint8_t)wrap_step(ev->audio_fx_kind, OF_EV_AFX_COUNT, step_dir);
				ev->item_tag_path[0] = '\0';
				ev->item_source_map[0] = '\0';
				ev->item_group_tag = 0u;
			}
			break;
		case ROW_EV_AFX_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_AUDIO_FX, 1, idx, EV_PAGE_MAIN, s_ev_ui.cursor);
			break;
		case ROW_EV_AFX_SHAKE:
			if (step_dir) ev->shake_preset = (uint8_t)wrap_step(ev->shake_preset, OF_EV_SHAKE_COUNT, step_dir);
			break;
		case ROW_EV_AFX_REPEAT:
			if (step_dir) ev->afx_repeat = !ev->afx_repeat;
			break;
		case ROW_EV_PAGE_PREVIEW:
			if (select_edge || right_edge)
			{
				s_ev_ui.page = EV_PAGE_PREVIEW;
				s_ev_ui.cursor = 0;
				refresh_preview_buffer(idx);
			}
			break;
		case ROW_EV_REBUILD_KIT:
			if (select_edge)
			{
				openforge_event_rebuild_default_kit(idx);
				forge_set_status("Rebuilt default kit for '%s'", ev->name);
			}
			break;
		case ROW_EV_DELETE_EVENT:
			if (select_edge)
			{
				forge_3d_delete_instance(live_idx, 1);
				return 2;
			}
			break;
		/* Subpages */
		case ROW_SQ_PRESET:
			if (step_dir)
			{
				ev->squad_preset = (uint8_t)wrap_step(ev->squad_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
				ev->actor_tag_path[0] = '\0';
				ev->actor_source_map[0] = '\0';
			}
			break;
		case ROW_SQ_ACTOR_A:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_ACTOR_A, 1, idx, EV_PAGE_SQUAD, s_ev_ui.cursor);
			break;
		case ROW_SQ_B_PRESET:
			if (step_dir)
			{
				ev->squad_b_preset = (uint8_t)wrap_step(ev->squad_b_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
				ev->actor_b_tag_path[0] = '\0';
				ev->actor_b_source_map[0] = '\0';
			}
			break;
		case ROW_SQ_ACTOR_B:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_ACTOR_B, 1, idx, EV_PAGE_SQUAD, s_ev_ui.cursor);
			break;
		case ROW_SQ_COUNT:
			if (step_dir)
			{
				int c = (int)ev->spawn_count + step_dir;
				if (c < 1) c = 6;
				if (c > 6) c = 1;
				ev->spawn_count = (uint8_t)c;
			}
			break;
		case ROW_SQ_DIFF_SCALE:
			if (step_dir) ev->diff_scaling = !ev->diff_scaling;
			break;
		case ROW_SQ_CREW_MODE:
			if (step_dir)
			{
				ev->crew_mode = (uint8_t)wrap_step(ev->crew_mode, OF_EV_CREW_COUNT, step_dir);
				ev->item_tag_path[0] = '\0';
				ev->item_source_map[0] = '\0';
				ev->item_group_tag = 0u;
			}
			break;
		case ROW_SQ_CREW_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_CREW_VEHI, 1, idx, EV_PAGE_SQUAD, s_ev_ui.cursor);
			break;
		case ROW_SQ_BEHAVIOR:
			if (step_dir) ev->behavior = (uint8_t)wrap_step(ev->behavior, OF_EV_AI_BEHAVIOR_COUNT, step_dir);
			break;
		case ROW_SQ_TEAM:
			if (step_dir) ev->team_mode = !ev->team_mode;
			break;
		case ROW_SQ_IMPORT_NOW:
			if (select_edge)
			{
				char pA[256], mA[256], pB[256], mB[256], pv[256], mv[256], sv[32];
				int sA = 0, sB = 0, svs = 0;
				openforge_events_resolve_event_actor(ev, 0, pA, sizeof(pA), mA, sizeof(mA), &sA);
				openforge_events_resolve_event_actor(ev, 1, pB, sizeof(pB), mB, sizeof(mB), &sB);
				ev_import_tag_live_now('actv', pA, mA);
				if (pB[0] && _stricmp(pB, pA) != 0)
					ev_import_tag_live_now('actv', pB, mB);
				if (ev->crew_mode != OF_EV_CREW_NONE)
				{
					openforge_events_resolve_crew_vehicle(ev, pv, sizeof(pv), mv, sizeof(mv), sv, sizeof(sv), &svs);
					if (pv[0])
						ev_import_tag_live_now('vehi', pv, mv);
				}
			}
			break;
		case ROW_WV_MAX:
			if (step_dir)
			{
				int mw = (int)ev->max_waves + step_dir;
				if (mw < 1) mw = 10;
				if (mw > 10) mw = 1;
				ev->max_waves = (uint8_t)mw;
			}
			break;
		case ROW_WV_DELAY:
			if (step_dir)
			{
				int wd = (int)ev->wave_delay_sec + step_dir * 2;
				if (wd < 2) wd = 30;
				if (wd > 30) wd = 2;
				ev->wave_delay_sec = (uint8_t)wd;
			}
			break;
		case ROW_OC_ACTION:
			if (step_dir) ev->on_complete = (uint8_t)wrap_step(ev->on_complete, OF_EV_ONCOMP_COUNT, step_dir);
			break;
		case ROW_OC_CHAIN:
			if (step_dir) cycle_chain_slot(idx, &ev->chain_next_event, step_dir);
			break;
		case ROW_OC_CHAIN2:
			if (step_dir) cycle_chain_slot(idx, &ev->chain_extra[0], step_dir);
			break;
		case ROW_OC_CHAIN3:
			if (step_dir) cycle_chain_slot(idx, &ev->chain_extra[1], step_dir);
			break;
		case ROW_RC_PELICAN_WARTHOG:
		case ROW_RC_HOLDOUT:
		case ROW_RC_SWITCH_BREACH:
		case ROW_RC_BOSS_ARENA:
			if (select_edge)
			{
				int rid = rcode - ROW_RC_PELICAN_WARTHOG;
				int spawned = openforge_events_spawn_recipe(rid, ev->pos, ev->yaw, openforge_events_detect_context_mode());
				forge_set_status("Spawned recipe '%s' (%d events)", openforge_event_recipe_name(rid), spawned);
				s_ev_ui.page = EV_PAGE_MAIN;
				s_ev_ui.cursor = 0;
			}
			break;
		case ROW_AC_TRIG_BOX:
		case ROW_AC_ENEMY:
		case ROW_AC_SQUAD_B:
		case ROW_AC_FIRE_POS:
		case ROW_AC_WAYPOINT:
		case ROW_AC_DROP_STOP:
		case ROW_AC_CAMERA:
		case ROW_AC_NAV:
		case ROW_AC_TARGET_OBJ:
		case ROW_AC_TELE_DEST:
			if (select_edge)
			{
				int role = rcode - ROW_AC_TRIG_BOX;
				float p[3];
				p[0] = ev->pos[0] + 2.5f;
				p[1] = ev->pos[1];
				p[2] = ev->pos[2] + (role == OF_EVC_CAMERA_POINT || role == OF_EVC_DROPSHIP_STOP ? 2.0f : 0.25f);
				if (openforge_event_add_child(idx, role, p, ev->yaw, NULL, 1) >= 0)
					forge_set_status("Added %s to '%s'", openforge_event_child_role_name(role), ev->name);
			}
			break;
		case ROW_PV_CONTEXT:
			if (step_dir)
			{
				s_ev_ui.preview_ctx = wrap_step(s_ev_ui.preview_ctx, 4, step_dir);
				refresh_preview_buffer(idx);
			}
			break;
		case ROW_PV_SCROLL:
			if (step_dir || hold_dir)
			{
				int d = step_dir ? step_dir : hold_dir;
				s_ev_ui.preview_scroll += d * 3;
				if (s_ev_ui.preview_scroll < 0) s_ev_ui.preview_scroll = 0;
			}
			break;
		case ROW_SQ_BACK:
		case ROW_WV_BACK:
		case ROW_OC_BACK:
		case ROW_AC_BACK:
		case ROW_PV_BACK:
		case ROW_RC_BACK:
			if (select_edge || left_edge)
			{
				s_ev_ui.page = EV_PAGE_MAIN;
				s_ev_ui.cursor = 0;
			}
			break;
		default:
			break;
		}
		return 1;
	}
	else
	{
		struct of_event_child *c = openforge_events_child_mut(idx);
		struct of_event_def const *parent;
		int dval;
		if (!c)
			return 0;
		parent = openforge_events_get(c->event_idx);
		row_count = build_child_rows(c, rows, 24);
		if (row_count <= 0)
			return 0;
		if (s_ev_ui.cursor >= row_count)
			s_ev_ui.cursor = row_count - 1;
		if (up_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor == 0) ? (row_count - 1) : (s_ev_ui.cursor - 1);
		if (down_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor + 1 >= row_count) ? 0 : (s_ev_ui.cursor + 1);
		if (back_edge)
			return 2;

		rcode = rows[s_ev_ui.cursor];
		dval = step_dir ? step_dir : hold_dir;
		switch (rcode)
		{
		case ROW_CH_OVERRIDE:
			if (step_dir) c->override_mode = !c->override_mode;
			break;
		case ROW_CH_SQ_PRESET:
			if (step_dir)
			{
				c->custom_squad_preset = (uint8_t)wrap_step(c->custom_squad_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
				c->custom_actor_path[0] = '\0';
				c->custom_actor_source_map[0] = '\0';
			}
			break;
		case ROW_CH_ACTOR_TAG:
			if (select_edge || right_edge)
				open_tag_picker(EV_PICK_CHILD_ACTOR, 0, idx, EV_PAGE_MAIN, s_ev_ui.cursor);
			break;
		case ROW_CH_COUNT:
			if (step_dir)
			{
				int cc = (int)c->custom_count + step_dir;
				if (cc < 1) cc = 6;
				if (cc > 6) cc = 1;
				c->custom_count = (uint8_t)cc;
			}
			break;
		case ROW_CH_TEAM:
			if (step_dir) c->custom_team = (uint8_t)wrap_step(c->custom_team, 3, step_dir);
			break;
		case ROW_CH_BOX_X:
			if (dval) c->half_extents[0] = clampf_val(c->half_extents[0] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_BOX_Y:
			if (dval) c->half_extents[1] = clampf_val(c->half_extents[1] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_BOX_Z:
			if (dval) c->half_extents[2] = clampf_val(c->half_extents[2] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_ORDER:
			if (step_dir)
			{
				int oi = (int)c->order_index + step_dir;
				if (oi < 0) oi = 0;
				if (oi > 15) oi = 15;
				c->order_index = (uint16_t)oi;
			}
			break;
		case ROW_CH_CAM_FOV:
			if (dval) c->fov_deg = clampf_val(c->fov_deg + (float)dval * 5.0f, 30.0f, 110.0f);
			break;
		case ROW_CH_CAM_HOLD:
			if (dval)
			{
				int ht = (int)c->hold_ticks + dval * 15;
				if (ht < 30) ht = 30;
				if (ht > 300) ht = 300;
				c->hold_ticks = (uint16_t)ht;
			}
			break;
		case ROW_CH_ITEM_PRESET:
			if (step_dir) c->custom_item_preset = (uint8_t)wrap_step(c->custom_item_preset, OF_EV_SPAWN_PRESET_COUNT, step_dir);
			break;
		case ROW_CH_SELECT_PARENT:
			if (select_edge && parent && parent->core_live_idx >= 0)
			{
				g_forge.grabbed_live_index = parent->core_live_idx;
				g_forge.grabbed_object_index = NONE;
				openforge_events_props_open(parent->core_live_idx);
			}
			break;
		case ROW_CH_DELETE_CHILD:
			if (select_edge)
			{
				forge_3d_delete_instance(live_idx, 1);
				return 2;
			}
			break;
		default:
			break;
		}
		return 1;
	}
}

static void format_row_strings(
	int is_core,
	struct of_event_def const *ev,
	struct of_event_child const *c,
	int rcode,
	char *lbl, size_t lsz,
	char *val, size_t vsz)
{
	static char const *const s_trig_modes[OF_EV_TRIG_MODE_COUNT] = { "ONCE", "REPEAT", "MANUAL" };
	static char const *const s_trig_who[OF_EV_TRIG_WHO_COUNT] = { "ANY PLAYER", "RED TEAM", "BLUE TEAM" };
	static char const *const s_trig_act[OF_EV_ACT_COUNT] = { "SPAWN AI", "MSG + SOUND", "TELEPORT", "CHAIN NEXT", "NONE", "CO-OP GATHER", "ERASE AI" };
	static char const *const s_start_when[3] = { "IN ZONE", "ON START", "WAIT CHAIN" };
	static char const *const s_behav[OF_EV_AI_BEHAVIOR_COUNT] = { "ATTACK", "DEFEND", "PATROL", "HUNT", "ALLY FOLLOW", "AMBUSH", "FACTION FIGHT", "RETREAT" };
	static char const *const s_oncomp[OF_EV_ONCOMP_COUNT] = { "NONE", "CHAIN NEXT", "SHOW NAV", "SET OBJECTIVE", "OPEN DOOR", "CHECKPOINT", "WIN LEVEL", "MIGRATE NEXT" };
	static char const *const s_ship[OF_EV_SHIP_COUNT] = { "PELICAN", "SPIRIT" };
	static char const *const s_ship_seat[OF_EV_SHIP_SEAT_COUNT] = { "ALL SEATS", "PELICAN SIDES", "SPIRIT SIDES", "VEHICLE DROP" };
	static char const *const s_door[OF_EV_DOOR_COUNT] = { "OPEN", "CLOSE", "TOGGLE", "LOCK", "UNLOCK PWR", "POWER OFF" };
	static char const *const s_door_trig[OF_EV_DOOR_TRIG_COUNT] = { "IN ZONE", "INTERACT SW", "AI CLEARED" };
	static char const *const s_crew_modes[OF_EV_CREW_COUNT] = { "NONE (FOOT)", "WARTHOG", "GHOST", "BANSHEE", "SCORPION", "TURRET", "CUSTOM VEHI" };
	static char const *const s_afx_kinds[OF_EV_AFX_COUNT] = { "MUSIC START", "MUSIC INTENSE", "MUSIC STOP", "SOUND SFX", "CAMERA SHAKE", "EFFECT BURST", "AI DIALOGUE" };
	static char const *const s_shake_presets[OF_EV_SHAKE_COUNT] = { "LIGHT", "MEDIUM", "HEAVY" };
	static char const *const s_objk[OF_EV_OBJ_KIND_COUNT] = { "OBJECTIVE", "NAV MARKER", "CLEAR NAV" };
	static char const *const s_navi[OF_EV_NAV_ICON_COUNT] = { "DEFAULT", "ATTACK", "DEFEND", "MOVE" };
	static char const *const s_flow[OF_EV_FLOW_COUNT] = { "CHECKPOINT", "CAMERA CUT", "TITLE CARD", "BSP SWITCH", "GAME WON" };
	static char const *const s_itm_tr[3] = { "ON EVENT", "IN ZONE", "AFTER CLEAR" };
	static char const *const s_teams[3] = { "ENEMY", "ALLY", "INHERIT" };

	lbl[0] = '\0';
	val[0] = '\0';
	if (is_core && ev)
	{
		switch (rcode)
		{
		case ROW_EV_TYPE: snprintf(lbl, lsz, "EVENT TYPE:"); snprintf(val, vsz, "< %s >", openforge_event_type_name(ev->type)); break;
		case ROW_EV_NAME:
			snprintf(lbl, lsz, "EVENT NAME:");
			if (s_ev_ui.editing_mode == 1) snprintf(val, vsz, "%s_", s_ev_ui.edit_buf);
			else snprintf(val, vsz, "%s  [EDIT]", ev->name);
			break;
		case ROW_EV_WELDED: snprintf(lbl, lsz, "WELDED KIT:"); snprintf(val, vsz, "%s", ev->welded_kit ? "ON" : "OFF"); break;
		case ROW_EV_ENABLED: snprintf(lbl, lsz, "ENABLED:"); snprintf(val, vsz, "%s", ev->enabled ? "YES" : "NO"); break;
		case ROW_EV_AUTO_IMPORT:
			snprintf(lbl, lsz, "! AUTO-IMPORT MISSING TAGS");
			snprintf(val, vsz, "[ENTER] IMPORT (%d)", ev_count_missing_tags(ev));
			break;
		case ROW_EV_TRIG_MODE: snprintf(lbl, lsz, "FIRE MODE:"); snprintf(val, vsz, "%s", s_trig_modes[ev->trig_mode % OF_EV_TRIG_MODE_COUNT]); break;
		case ROW_EV_TRIG_WHO: snprintf(lbl, lsz, "WHO TRIGGERS:"); snprintf(val, vsz, "%s", s_trig_who[ev->trig_who % OF_EV_TRIG_WHO_COUNT]); break;
		case ROW_EV_TRIG_ALL: snprintf(lbl, lsz, "REQUIRE ALL:"); snprintf(val, vsz, "%s", ev->trig_require_all ? "ALL CO-OP" : "ANY PLAYER"); break;
		case ROW_EV_TRIG_ACT: snprintf(lbl, lsz, "ACTION:"); snprintf(val, vsz, "%s", s_trig_act[ev->trig_action % OF_EV_ACT_COUNT]); break;
		case ROW_EV_TRIG_DELAY: snprintf(lbl, lsz, "DELAY (SEC):"); snprintf(val, vsz, "%d s", (int)ev->delay_sec); break;
		case ROW_EV_START_WHEN: snprintf(lbl, lsz, "START WHEN:"); snprintf(val, vsz, "%s", s_start_when[ev->start_trigger % 3]); break;
		case ROW_EV_FF_PATTERN: snprintf(lbl, lsz, "WAVE TYPE:"); snprintf(val, vsz, "%s", openforge_event_ff_pattern_name(ev->squad_preset)); break;
		case ROW_EV_SHIP_KIND: snprintf(lbl, lsz, "DROPSHIP:"); snprintf(val, vsz, "%s", s_ship[ev->ship_kind % OF_EV_SHIP_COUNT]); break;
		case ROW_EV_SHIP_TAG:
		{
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_event_ship(ev, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "SHIP TAG >");
			format_short_tag_val('vehi', rp, rm, rs, ev->ship_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_EV_SHIP_SEAT: snprintf(lbl, lsz, "UNLOAD MODE:"); snprintf(val, vsz, "%s", s_ship_seat[ev->ship_seat_mode % OF_EV_SHIP_SEAT_COUNT]); break;
		case ROW_EV_SHIP_CARGO_TAG:
		{
			char rp[256], rm[256], seat[32];
			int rs = OF_EV_TAG_SRC_NONE;
			uint32_t rg = 'vehi';
			if (ev->item_tag_path[0])
			{
				snprintf(rp, sizeof(rp), "%s", ev->item_tag_path);
				snprintf(rm, sizeof(rm), "%s", ev->item_source_map);
				rs = ev->item_source_map[0] ? OF_EV_TAG_SRC_STOCK_MAP : OF_EV_TAG_SRC_IN_MAP;
			}
			else
			{
				openforge_events_resolve_crew_vehicle(ev, rp, sizeof(rp), rm, sizeof(rm), seat, sizeof(seat), &rs);
			}
			if (!rp[0])
				openforge_events_resolve_event_item(ev, &rg, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "CARGO VEHI >");
			format_short_tag_val('vehi', rp, rm, rs, ev->item_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_EV_SHIP_WAIT: snprintf(lbl, lsz, "UNLOAD WAIT:"); snprintf(val, vsz, "%d s", (int)ev->ship_unload_wait_sec); break;
		case ROW_EV_DOOR_ACT: snprintf(lbl, lsz, "DOOR ACTION:"); snprintf(val, vsz, "%s", s_door[ev->door_action % OF_EV_DOOR_COUNT]); break;
		case ROW_EV_DOOR_TRIG: snprintf(lbl, lsz, "TRIGGER BY:"); snprintf(val, vsz, "%s", s_door_trig[ev->door_trigger_mode % OF_EV_DOOR_TRIG_COUNT]); break;
		case ROW_EV_DOOR_REQ_CLR: snprintf(lbl, lsz, "WAIT AI CLEAR:"); snprintf(val, vsz, "%s", ev->door_require_clear ? "YES" : "NO"); break;
		case ROW_EV_DOOR_LINK:
			snprintf(lbl, lsz, "TARGET DOOR:");
			if (ev->linked_object_live_idx >= 0) snprintf(val, vsz, "LOCKED #%d", (int)ev->linked_object_live_idx);
			else snprintf(val, vsz, "AUTO NEAREST [SCAN]");
			break;
		case ROW_EV_OBJ_KIND: snprintf(lbl, lsz, "MODE:"); snprintf(val, vsz, "%s", s_objk[ev->obj_kind % OF_EV_OBJ_KIND_COUNT]); break;
		case ROW_EV_NAV_ICON: snprintf(lbl, lsz, "NAV ICON:"); snprintf(val, vsz, "%s", s_navi[ev->nav_icon % OF_EV_NAV_ICON_COUNT]); break;
		case ROW_EV_OBJ_HUD: snprintf(lbl, lsz, "SHOW HUD TEXT:"); snprintf(val, vsz, "%s", ev->show_objective_hud ? "ON" : "OFF"); break;
		case ROW_EV_OBJ_SLOT: snprintf(lbl, lsz, "OBJECTIVE #:"); snprintf(val, vsz, "%d", (int)ev->obj_slot + 1); break;
		case ROW_EV_FLOW_KIND: snprintf(lbl, lsz, "FLOW ACTION:"); snprintf(val, vsz, "%s", s_flow[ev->flow_kind % OF_EV_FLOW_COUNT]); break;
		case ROW_EV_TITLE_TEXT:
			snprintf(lbl, lsz, "TITLE TEXT:");
			if (s_ev_ui.editing_mode == 2) snprintf(val, vsz, "%s_", s_ev_ui.edit_buf);
			else snprintf(val, vsz, "%s  [EDIT]", ev->message[0] ? ev->message : ev->name);
			break;
		case ROW_EV_FLOW_BSP: snprintf(lbl, lsz, "TARGET BSP:"); snprintf(val, vsz, "%d", (int)ev->bsp_index); break;
		case ROW_EV_FLOW_FADE: snprintf(lbl, lsz, "FADE / BLEND:"); snprintf(val, vsz, "%d ticks", (int)ev->fade_ticks); break;
		case ROW_EV_FLOW_SKIP: snprintf(lbl, lsz, "SKIPPABLE:"); snprintf(val, vsz, "%s", ev->skippable ? "YES" : "NO"); break;
		case ROW_EV_ITEM_PRESET: snprintf(lbl, lsz, "SPAWN ITEM:"); snprintf(val, vsz, "%s", openforge_event_spawn_preset_name(ev->spawn_preset)); break;
		case ROW_EV_ITEM_TAG:
		{
			uint32_t rg = 0u;
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_event_item(ev, &rg, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "CUSTOM TAG >");
			format_short_tag_val(rg, rp, rm, rs, ev->item_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_EV_ITEM_TRIG: snprintf(lbl, lsz, "SPAWN WHEN:"); snprintf(val, vsz, "%s", s_itm_tr[ev->spawn_trigger % 3]); break;
		case ROW_EV_ITEM_RESPAWN:
			snprintf(lbl, lsz, "RESPAWN:");
			if (ev->respawn_sec == 0) snprintf(val, vsz, "ONCE");
			else snprintf(val, vsz, "%d s", (int)ev->respawn_sec);
			break;
		case ROW_EV_PAGE_SQUAD: snprintf(lbl, lsz, "SQUAD SETUP >"); snprintf(val, vsz, "%s x%d", openforge_event_squad_preset_name(ev->squad_preset), (int)ev->spawn_count); break;
		case ROW_EV_PAGE_WAVES: snprintf(lbl, lsz, "WAVE RULES >"); snprintf(val, vsz, "%d WAVES / %ds", (int)ev->max_waves, (int)ev->wave_delay_sec); break;
		case ROW_EV_PAGE_ONCOMP: snprintf(lbl, lsz, "ON COMPLETE >"); snprintf(val, vsz, "%s", s_oncomp[ev->on_complete % OF_EV_ONCOMP_COUNT]); break;
		case ROW_EV_REBUILD_KIT: snprintf(lbl, lsz, "REBUILD DEFAULT KIT"); break;
		case ROW_EV_PAGE_ADD_CHILD: snprintf(lbl, lsz, "ADD MARKER POINT >"); break;
		case ROW_EV_PAGE_RECIPES: snprintf(lbl, lsz, "MISSION RECIPES >"); snprintf(val, vsz, "4 TEMPLATES"); break;
		case ROW_EV_AFX_KIND: snprintf(lbl, lsz, "FX / AUDIO KIND:"); snprintf(val, vsz, "%s", s_afx_kinds[ev->audio_fx_kind % OF_EV_AFX_COUNT]); break;
		case ROW_EV_AFX_TAG:
		{
			uint32_t rg = 0u;
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_audio_fx(ev, &rg, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "AUDIO / FX TAG >");
			format_short_tag_val(rg, rp, rm, rs, ev->item_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_EV_AFX_SHAKE: snprintf(lbl, lsz, "SHAKE STRENGTH:"); snprintf(val, vsz, "%s", s_shake_presets[ev->shake_preset % OF_EV_SHAKE_COUNT]); break;
		case ROW_EV_AFX_REPEAT: snprintf(lbl, lsz, "REPEAT MODE:"); snprintf(val, vsz, "%s", ev->afx_repeat ? "CONTINUOUS" : "ONCE"); break;
		case ROW_EV_PAGE_PREVIEW: snprintf(lbl, lsz, "PREVIEW HALOSCRIPT >"); snprintf(val, vsz, "%s", openforge_events_context_label(openforge_events_detect_context_mode())); break;
		case ROW_EV_DELETE_EVENT: snprintf(lbl, lsz, "DELETE EVENT & KIT"); break;
		case ROW_SQ_PRESET: snprintf(lbl, lsz, "PRIMARY SQUAD:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(ev->squad_preset)); break;
		case ROW_SQ_ACTOR_A:
		{
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_event_actor(ev, 0, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "PRIMARY AI TAG >");
			format_short_tag_val('actv', rp, rm, rs, ev->actor_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_SQ_B_PRESET: snprintf(lbl, lsz, "SQUAD B:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(ev->squad_b_preset)); break;
		case ROW_SQ_ACTOR_B:
		{
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_event_actor(ev, 1, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "SQUAD B AI TAG >");
			format_short_tag_val('actv', rp, rm, rs, ev->actor_b_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_SQ_COUNT: snprintf(lbl, lsz, "UNITS / SPAWN:"); snprintf(val, vsz, "%d", (int)ev->spawn_count); break;
		case ROW_SQ_DIFF_SCALE: snprintf(lbl, lsz, "DIFF SCALING:"); snprintf(val, vsz, "%s", ev->diff_scaling ? "ON (E/N/H/L)" : "OFF (FLAT)"); break;
		case ROW_SQ_CREW_MODE: snprintf(lbl, lsz, "CREW VEHICLE:"); snprintf(val, vsz, "%s", s_crew_modes[ev->crew_mode % OF_EV_CREW_COUNT]); break;
		case ROW_SQ_CREW_TAG:
		{
			char rp[256], rm[256], seat[32];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_crew_vehicle(ev, rp, sizeof(rp), rm, sizeof(rm), seat, sizeof(seat), &rs);
			snprintf(lbl, lsz, "CREW VEHI >");
			format_short_tag_val('vehi', rp, rm, rs, ev->item_tag_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_SQ_BEHAVIOR: snprintf(lbl, lsz, "BEHAVIOR:"); snprintf(val, vsz, "%s", s_behav[ev->behavior % OF_EV_AI_BEHAVIOR_COUNT]); break;
		case ROW_SQ_TEAM: snprintf(lbl, lsz, "ALLEGIANCE:"); snprintf(val, vsz, "%s", ev->team_mode ? "ALLY" : "ENEMY"); break;
		case ROW_SQ_IMPORT_NOW: snprintf(lbl, lsz, "IMPORT AI TAGS NOW"); snprintf(val, vsz, "[LIVE]"); break;
		case ROW_WV_MAX: snprintf(lbl, lsz, "MAX WAVES:"); snprintf(val, vsz, "%d", (int)ev->max_waves); break;
		case ROW_WV_DELAY: snprintf(lbl, lsz, "WAVE DELAY:"); snprintf(val, vsz, "%d s", (int)ev->wave_delay_sec); break;
		case ROW_OC_ACTION: snprintf(lbl, lsz, "ON CLEAR:"); snprintf(val, vsz, "%s", s_oncomp[ev->on_complete % OF_EV_ONCOMP_COUNT]); break;
		case ROW_OC_CHAIN:
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
			snprintf(lbl, lsz, "CHAIN TARGET 1:");
			snprintf(val, vsz, "%s", nxt ? nxt->name : "(NONE)");
			break;
		}
		case ROW_OC_CHAIN2:
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_extra[0]);
			snprintf(lbl, lsz, "CHAIN TARGET 2:");
			snprintf(val, vsz, "%s", nxt ? nxt->name : "(NONE)");
			break;
		}
		case ROW_OC_CHAIN3:
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_extra[1]);
			snprintf(lbl, lsz, "CHAIN TARGET 3:");
			snprintf(val, vsz, "%s", nxt ? nxt->name : "(NONE)");
			break;
		}
		case ROW_RC_PELICAN_WARTHOG: snprintf(lbl, lsz, "+ PELICAN + WARTHOG"); snprintf(val, vsz, "3 EVENTS"); break;
		case ROW_RC_HOLDOUT: snprintf(lbl, lsz, "+ HOLDOUT DEFENSE"); snprintf(val, vsz, "4-5 EVENTS"); break;
		case ROW_RC_SWITCH_BREACH: snprintf(lbl, lsz, "+ SWITCH BREACH"); snprintf(val, vsz, "3 EVENTS"); break;
		case ROW_RC_BOSS_ARENA: snprintf(lbl, lsz, "+ BOSS ARENA"); snprintf(val, vsz, "5 EVENTS"); break;
		case ROW_PV_CONTEXT:
			snprintf(lbl, lsz, "TARGET MODE:");
			snprintf(val, vsz, "%s",
				s_ev_ui.preview_ctx == OF_EV_CTX_AUTO ? "AUTO" : openforge_events_context_label(s_ev_ui.preview_ctx));
			break;
		case ROW_PV_SCROLL:
			snprintf(lbl, lsz, "SCROLL CODE:");
			snprintf(val, vsz, "LINE %d   NODES:%d", s_ev_ui.preview_scroll + 1, s_ev_ui.preview_nodes);
			break;
		case ROW_AC_TRIG_BOX: snprintf(lbl, lsz, "+ TRIGGER ZONE"); break;
		case ROW_AC_ENEMY: snprintf(lbl, lsz, "+ ENEMY SPAWN"); break;
		case ROW_AC_SQUAD_B: snprintf(lbl, lsz, "+ SQUAD B SPAWN"); break;
		case ROW_AC_FIRE_POS: snprintf(lbl, lsz, "+ FIRING POS"); break;
		case ROW_AC_WAYPOINT: snprintf(lbl, lsz, "+ WAYPOINT"); break;
		case ROW_AC_DROP_STOP: snprintf(lbl, lsz, "+ DROP / UNLOAD"); break;
		case ROW_AC_CAMERA: snprintf(lbl, lsz, "+ CAMERA POINT"); break;
		case ROW_AC_NAV: snprintf(lbl, lsz, "+ NAV FLAG"); break;
		case ROW_AC_TARGET_OBJ: snprintf(lbl, lsz, "+ TARGET OBJECT"); break;
		case ROW_AC_TELE_DEST: snprintf(lbl, lsz, "+ TELEPORT DEST"); break;
		case ROW_SQ_BACK:
		case ROW_WV_BACK:
		case ROW_OC_BACK:
		case ROW_AC_BACK:
		case ROW_PV_BACK:
		case ROW_RC_BACK:
			snprintf(lbl, lsz, "< BACK");
			break;
		default:
			break;
		}
	}
	else if (c)
	{
		struct of_event_def const *p = openforge_events_get(c->event_idx);
		switch (rcode)
		{
		case ROW_CH_PARENT: snprintf(lbl, lsz, "PARENT EVENT:"); snprintf(val, vsz, "%s", p ? p->name : "(ORPHAN)"); break;
		case ROW_CH_OVERRIDE: snprintf(lbl, lsz, "SETTINGS:"); snprintf(val, vsz, "%s", c->override_mode ? "CUSTOM OVERRIDE" : "INHERIT PARENT"); break;
		case ROW_CH_SQ_PRESET: snprintf(lbl, lsz, "POINT SQUAD:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(c->custom_squad_preset)); break;
		case ROW_CH_ACTOR_TAG:
		{
			char rp[256], rm[256];
			int rs = OF_EV_TAG_SRC_NONE;
			openforge_events_resolve_child_actor(p, c, rp, sizeof(rp), rm, sizeof(rm), &rs);
			snprintf(lbl, lsz, "POINT AI TAG >");
			format_short_tag_val('actv', rp, rm, rs, c->custom_actor_path[0] == '\0', val, vsz);
			break;
		}
		case ROW_CH_COUNT: snprintf(lbl, lsz, "POINT COUNT:"); snprintf(val, vsz, "%d", (int)c->custom_count); break;
		case ROW_CH_TEAM: snprintf(lbl, lsz, "POINT TEAM:"); snprintf(val, vsz, "%s", s_teams[c->custom_team % 3]); break;
		case ROW_CH_BOX_X: snprintf(lbl, lsz, "HALF WIDTH X:"); snprintf(val, vsz, "%.1f", c->half_extents[0]); break;
		case ROW_CH_BOX_Y: snprintf(lbl, lsz, "HALF DEPTH Y:"); snprintf(val, vsz, "%.1f", c->half_extents[1]); break;
		case ROW_CH_BOX_Z: snprintf(lbl, lsz, "HALF HEIGHT Z:"); snprintf(val, vsz, "%.1f", c->half_extents[2]); break;
		case ROW_CH_ORDER: snprintf(lbl, lsz, "ORDER INDEX:"); snprintf(val, vsz, "#%d", (int)c->order_index + 1); break;
		case ROW_CH_CAM_FOV: snprintf(lbl, lsz, "CAMERA FOV:"); snprintf(val, vsz, "%.0f deg", c->fov_deg); break;
		case ROW_CH_CAM_HOLD: snprintf(lbl, lsz, "HOLD DURATION:"); snprintf(val, vsz, "%u ticks", (unsigned)c->hold_ticks); break;
		case ROW_CH_ITEM_PRESET: snprintf(lbl, lsz, "ITEM PRESET:"); snprintf(val, vsz, "%s", openforge_event_spawn_preset_name(c->custom_item_preset)); break;
		case ROW_CH_SELECT_PARENT: snprintf(lbl, lsz, "SELECT PARENT CORE"); break;
		case ROW_CH_DELETE_CHILD: snprintf(lbl, lsz, "DELETE THIS POINT"); break;
		default:
			break;
		}
	}
}

void openforge_events_props_draw(
	int32_t live_idx,
	short win_x0, short win_y0, short win_x1, short win_y1,
	long font_index)
{
	int is_core = 0, idx = -1;
	int rows[24], row_count = 0, r;
	struct of_event_def const *ev = NULL;
	struct of_event_child const *c = NULL;
	short box_w = 432;
	short row_h = 22;
	short px0 = (short)(win_x0 + 16);
	short py0 = (short)(win_y0 + 34);
	short px1 = (short)(px0 + box_w);
	short preview_h = 0;
	short box_h, py1;
	char title[64];

	(void)win_x1;
	(void)win_y1;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
		return;
	if (s_ev_ui.target_live != live_idx)
		openforge_events_props_open(live_idx);
	if (s_ev_ui.page == EV_PAGE_TAG_PICKER)
	{
		picker_draw(win_x0, win_y0, font_index);
		return;
	}

	if (is_core)
	{
		ev = openforge_events_get(idx);
		if (!ev) return;
		row_count = build_core_rows(ev, rows, 24);
		if (s_ev_ui.page == EV_PAGE_PREVIEW)
			preview_h = 152;
		snprintf(title, sizeof(title), "EVENT: %s%s", ev->name,
			ev->type == OF_EV_CUTSCENE_FLOW ? " [SP-ONLY]" : "");
	}
	else
	{
		c = openforge_events_child(idx);
		if (!c) return;
		row_count = build_child_rows(c, rows, 24);
		snprintf(title, sizeof(title), "%s #%d",
			openforge_event_child_role_name(c->role), (int)c->order_index + 1);
	}

	box_h = (short)(30 + row_count * row_h + preview_h + 28);
	py1 = (short)(py0 + box_h);

	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 12), (short)(py0 + 6), title, 0xFFFFD860u);

	for (r = 0; r < row_count; r++)
	{
		short ry0 = (short)(py0 + 26 + r * row_h);
		short ry1 = (short)(ry0 + row_h - 2);
		int sel = (r == s_ev_ui.cursor);
		char lbl[48], val[48];
		uint32_t lc = sel ? 0xFFFFFFFFu : 0xFF9AC8EAu;
		uint32_t vc = sel ? 0xFF78FF9Au : 0xFFE2EBF5u;

		format_row_strings(is_core, ev, c, rows[r], lbl, sizeof(lbl), val, sizeof(val));
		openforge_ui_draw_row_bar(sel, (short)(px0 + 8), ry0, (short)(px1 - 8), ry1);
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 2), (short)(px0 + 186), ry1, 0, lbl, lc);
		if (val[0])
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 184), (short)(ry0 + 2), (short)(px1 - 14), ry1, 1, val, vc);
	}

	if (is_core && s_ev_ui.page == EV_PAGE_PREVIEW)
	{
		short code_y0 = (short)(py0 + 26 + row_count * row_h + 4);
		short code_y1 = (short)(code_y0 + preview_h - 8);
		char const *p = s_ev_ui.preview_buf;
		int line_idx = 0, drawn = 0;
		openforge_ui_draw_rect((short)(px0 + 10), code_y0, (short)(px1 - 10), code_y1, 0xD8060B16u);
		while (p && *p && drawn < 8)
		{
			char const *nl = strchr(p, '\n');
			size_t len = nl ? (size_t)(nl - p) : strlen(p);
			if (line_idx >= s_ev_ui.preview_scroll)
			{
				char line_buf[64];
				size_t copy_n = len < sizeof(line_buf) - 1 ? len : sizeof(line_buf) - 1;
				memcpy(line_buf, p, copy_n);
				line_buf[copy_n] = '\0';
				openforge_ui_draw_str(0, font_index, (short)(px0 + 14), (short)(code_y0 + 4 + drawn * 17),
					line_buf, line_buf[0] == ';' ? 0xFFFFB040u : 0xFF8CE8FFu);
				drawn++;
			}
			line_idx++;
			p = nl ? (nl + 1) : NULL;
		}
	}

	{
		char const *hint = (s_ev_ui.editing_mode == 2)
			? "[TYPE TITLE TEXT]  [ENTER] SAVE  [ESC] CANCEL"
			: ((s_ev_ui.editing_mode == 1)
				? "[TYPE A-Z 0-9 _]  [ENTER] SAVE  [ESC] CANCEL"
				: "[UP/DN] ROW  [L/R/ENTER] CHANGE  [C] COPY PT  [ESC] BACK");
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 10), (short)(py1 - 22), (short)(px1 - 10), (short)(py1 - 4),
			2, hint, 0xFFAECAE4u);
	}
}

/* ---------- [F8] Live Test-Mode Event Debugger HUD */

extern struct data_array *hs_thread_data;
extern long game_time_get(void);
extern short ai_scripting_living_count(long ai_reference);
extern long player_control_get_unit_index(short local_player_index);

static int s_ev_debug_open = 0;

void openforge_events_debug_toggle(void)
{
	s_ev_debug_open = !s_ev_debug_open;
}

int openforge_events_debug_is_open(void)
{
	return s_ev_debug_open;
}

void openforge_events_debug_draw_hud(
	short win_x0, short win_y0, short win_x1, short win_y1,
	long font_index)
{
	struct scenario *scen;
	struct dbg_row { char txt[56]; uint32_t col; } rows[22];
	int nrows = 0;
	int scr_cnt = 0, enc_cnt = 0, vol_cnt = 0;
	long now_t = 0, p0_unit = NONE;
	short box_w = 344, row_h = 16, box_h, px0, py0, px1;
	int i;

	if (!s_ev_debug_open)
		return;
	(void)win_x0;
	(void)win_y1;
	scen = global_scenario_try_and_get();
	if (!scen)
		return;

	now_t = game_time_get();
	p0_unit = player_control_get_unit_index(0);

	if (hs_thread_data && hs_thread_data->data && hs_thread_data->size == 0x218 && scen->hs_scripts.count > 0)
	{
		struct hs_script const *scripts = (struct hs_script const *)scen->hs_scripts.address;
		struct data_iterator it;
		byte const *th;
		data_iterator_new(&it, hs_thread_data);
		while ((th = (byte const *)data_iterator_next(&it)) != NULL && scr_cnt < 8 && nrows < 20)
		{
			uint8_t ttype = th[2];
			int32_t si = *(int32_t const *)(th + 4);
			int32_t slp = *(int32_t const *)(th + 8);
			char const *snm = (scripts && si >= 0 && si < scen->hs_scripts.count) ? scripts[si].name : "thread";
			if (ttype != 0)
				continue;
			if (slp == NONE)
			{
				snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "HS %-20.20s  DONE", snm);
				rows[nrows].col = 0xFF8898A8u;
			}
			else if (slp == NONE - 1)
			{
				snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "HS %-20.20s  DORMANT", snm);
				rows[nrows].col = 0xFFB0C0D0u;
			}
			else if (slp > now_t)
			{
				snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "HS %-20.20s  WAIT %ldt", snm, (long)(slp - now_t));
				rows[nrows].col = 0xFFFFD860u;
			}
			else
			{
				snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "HS %-20.20s  RUNNING", snm);
				rows[nrows].col = 0xFF70FF98u;
			}
			nrows++;
			scr_cnt++;
		}
	}

	if (scen->ai_encounters.count > 0 && nrows < 20)
	{
		byte const *enc_base = (byte const *)scen->ai_encounters.address;
		for (i = 0; i < scen->ai_encounters.count && enc_cnt < 6 && nrows < 20; i++)
		{
			char const *enm = enc_base ? (char const *)(enc_base + (size_t)i * 0xB0u) : "enc";
			short alive = ai_scripting_living_count((long)i);
			snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "AI %-20.20s  ALIVE %d", enm, (int)alive);
			rows[nrows].col = alive > 0 ? 0xFF70FF98u : 0xFF8898A8u;
			nrows++;
			enc_cnt++;
		}
	}

	if (scen->trigger_volumes.count > 0 && nrows < 20)
	{
		struct scenario_trigger_volume const *vols = (struct scenario_trigger_volume const *)scen->trigger_volumes.address;
		for (i = 0; vols && i < scen->trigger_volumes.count && vol_cnt < 6 && nrows < 20; i++)
		{
			boolean inside = (p0_unit != NONE) ? scenario_trigger_volume_test_object((short)i, p0_unit) : FALSE;
			snprintf(rows[nrows].txt, sizeof(rows[nrows].txt), "TV %-20.20s  %s",
				vols[i].name, inside ? "[INSIDE]" : "--");
			rows[nrows].col = inside ? 0xFF70FF98u : 0xFF8CA0B8u;
			nrows++;
			vol_cnt++;
		}
	}

	if (nrows == 0)
	{
		snprintf(rows[0].txt, sizeof(rows[0].txt), "NO ACTIVE SCRIPTS / AI / VOLUMES");
		rows[0].col = 0xFFB0C0D0u;
		nrows = 1;
	}

	box_h = (short)(28 + nrows * row_h + 10);
	px1 = (short)(win_x1 - 12);
	px0 = (short)(px1 - box_w);
	py0 = (short)(win_y0 + 94);

	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 6),
		"EVENT DEBUGGER [F8]", 0xFFFFD860u);
	for (i = 0; i < nrows; i++)
	{
		openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 26 + i * row_h),
			rows[i].txt, rows[i].col);
	}
}
