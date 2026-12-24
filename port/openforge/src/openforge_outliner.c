/*
 * OPENFORGE_OUTLINER.C
 *
 * Upgraded [O] Object Outliner & Tags panel (OF_PANEL_LEFT_COMPACT)
 * matching OpenForge's native Halo CE blue/cyan studio theme.
 */

#include "openforge_outliner.h"

#ifndef OPENFORGE_OUTLINER_HARNESS
#include "cseries.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_env_studio.h"
#include "openforge_packs.h"
#include "openforge_tag_gc.h"
#include "openforge_variants.h"
#include "openforge_ui_panels.h"
#include "openforge_autosave.h"
#include "openforge_lightmap.h"
#include <math.h>
#else
#include <math.h>
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Pure C89 Filter, Format & Sort Helpers */

int openforge_outliner_str_icontains(char const *haystack, char const *needle)
{
	size_t nlen, hlen, i, j;
	if (!needle || !needle[0])
		return 1;
	if (!haystack || !haystack[0])
		return 0;
	nlen = strlen(needle);
	hlen = strlen(haystack);
	if (nlen > hlen)
		return 0;
	for (i = 0; i + nlen <= hlen; i++)
	{
		int match = 1;
		for (j = 0; j < nlen; j++)
		{
			if (tolower((unsigned char)haystack[i + j]) != tolower((unsigned char)needle[j]))
			{
				match = 0;
				break;
			}
		}
		if (match)
			return 1;
	}
	return 0;
}

void openforge_outliner_format_size(uint32_t bytes, char *out, size_t out_cap)
{
	if (!out || out_cap == 0)
		return;
	if (bytes >= 1024u * 1024u)
		snprintf(out, out_cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
	else if (bytes >= 1024u)
		snprintf(out, out_cap, "%u KB", (unsigned)(bytes / 1024u));
	else if (bytes > 0u)
		snprintf(out, out_cap, "%u B", (unsigned)bytes);
	else
		snprintf(out, out_cap, "0 KB");
}

int openforge_outliner_entry_matches_tab(struct of_outliner_entry const *e, int tab)
{
	if (!e)
		return 0;
	switch (tab)
	{
	case OF_OL_TAB_ALL:
		return 1;
	case OF_OL_TAB_PROPS:
		return e->kind == OF_OL_KIND_INSTANCE;
	case OF_OL_TAB_EVENTS:
		return e->kind == OF_OL_KIND_EVENT;
	case OF_OL_TAB_LIGHTS:
		return e->kind == OF_OL_KIND_LIGHT;
	case OF_OL_TAB_INJECTED:
		return (e->is_injected != 0 || e->kind == OF_OL_KIND_VARIANT || e->is_missing != 0);
	case OF_OL_TAB_GROUPS:
		return (e->kind == OF_OL_KIND_GROUP || e->group_id > 0);
	default:
		return 1;
	}
}

char const *openforge_outliner_sort_name(int sort_mode)
{
	switch (sort_mode)
	{
	case OF_OL_SORT_DISTANCE: return "DISTANCE";
	case OF_OL_SORT_NAME: return "NAME";
	case OF_OL_SORT_SIZE: return "SIZE";
	case OF_OL_SORT_TYPE: return "TYPE";
	default: return "DISTANCE";
	}
}

static int ol_cmp_text_ci(char const *a, char const *b)
{
	while (*a && *b)
	{
		int ca = tolower((unsigned char)*a);
		int cb = tolower((unsigned char)*b);
		if (ca != cb)
			return ca - cb;
		a++;
		b++;
	}
	return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static struct of_outliner_entry const *s_ol_sort_base = NULL;
static int s_ol_sort_mode = OF_OL_SORT_DISTANCE;

static int ol_sort_compare(void const *pa, void const *pb)
{
	int ia = *(int const *)pa;
	int ib = *(int const *)pb;
	struct of_outliner_entry const *ea = &s_ol_sort_base[ia];
	struct of_outliner_entry const *eb = &s_ol_sort_base[ib];
	int r;

	if (s_ol_sort_mode == OF_OL_SORT_NAME)
	{
		r = ol_cmp_text_ci(ea->name, eb->name);
		if (r != 0) return r;
	}
	else if (s_ol_sort_mode == OF_OL_SORT_SIZE)
	{
		if (ea->injected_bytes != eb->injected_bytes)
			return (eb->injected_bytes > ea->injected_bytes) ? 1 : -1;
	}
	else if (s_ol_sort_mode == OF_OL_SORT_TYPE)
	{
		r = ol_cmp_text_ci(ea->badge, eb->badge);
		if (r != 0) return r;
	}
	/* Default / tie-breaker: distance ascending, then name */
	if (ea->dist < eb->dist) return -1;
	if (ea->dist > eb->dist) return 1;
	return ol_cmp_text_ci(ea->name, eb->name);
}

int openforge_outliner_filter_and_sort(
	struct of_outliner_entry const *in_entries,
	int in_count,
	int tab,
	char const *search,
	int sort_mode,
	int *out_indices,
	int max_out)
{
	int i, n = 0;
	if (!in_entries || in_count <= 0 || !out_indices || max_out <= 0)
		return 0;
	for (i = 0; i < in_count && n < max_out; i++)
	{
		struct of_outliner_entry const *e = &in_entries[i];
		if (!openforge_outliner_entry_matches_tab(e, tab))
			continue;
		if (search && search[0])
		{
			if (!openforge_outliner_str_icontains(e->name, search) &&
				!openforge_outliner_str_icontains(e->tag_path, search) &&
				!openforge_outliner_str_icontains(e->badge, search) &&
				!openforge_outliner_str_icontains(e->pack_name, search))
				continue;
		}
		out_indices[n++] = i;
	}
	if (n > 1)
	{
		s_ol_sort_base = in_entries;
		s_ol_sort_mode = sort_mode;
		qsort(out_indices, (size_t)n, sizeof(int), ol_sort_compare);
	}
	return n;
}

#ifndef OPENFORGE_OUTLINER_HARNESS

/* ---------- Runtime Engine Integration */

extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void forge_3d_delete_instance(int32_t live_idx, int broadcast_net);
extern void openforge_variant_tuner_open(int variant_idx);
extern void forge_set_status(char const *fmt, ...);
extern long tag_loaded(long group_tag, char const *name);

static struct
{
	int tab;
	int sort_mode;
	int cursor;
	int scroll;
	int searching;
	char search[48];
	int search_len;
	char status[160];
	struct of_outliner_entry entries[OF_OUTLINER_MAX_ENTRIES];
	int entry_count;
	int total_placed;
	int total_injected;
	uint32_t total_injected_bytes;
	int filtered[OF_OUTLINER_MAX_ENTRIES];
	int filtered_count;
	int dirty;
} s_ol;

static char const *const s_ol_tab_names[OF_OL_TAB_COUNT] = {
	"ALL", "PROPS", "EVENTS", "LIGHTS", "INJECTED", "GROUPS"
};

static void ol_leaf_upper(char const *path, char *out, size_t out_cap)
{
	char const *p = path ? path : "";
	char const *sl;
	size_t i;
	if (!out || out_cap == 0)
		return;
	while ((sl = strpbrk(p, "\\/")) != NULL)
		p = sl + 1;
	snprintf(out, out_cap, "%s", p);
	for (i = 0; out[i]; i++)
		out[i] = (char)toupper((unsigned char)out[i]);
}

static char const *ol_group_badge(uint32_t gt)
{
	if (gt == 'scen') return "SCEN";
	if (gt == 'vehi') return "VEHI";
	if (gt == 'weap') return "WEAP";
	if (gt == 'eqip') return "EQIP";
	if (gt == 'mach') return "MACH";
	if (gt == 'ctrl') return "CTRL";
	if (gt == 'lifi') return "LIFI";
	if (gt == 'bipd') return "AI  ";
	if (gt == 'actv') return "AI  ";
	if (gt == 'evnt') return "EVNT";
	if (gt == 'evch') return "TRIG";
	return "OBJ ";
}

static float ol_dist3(float const a[3], float bx, float by, float bz)
{
	float dx = a[0] - bx;
	float dy = a[1] - by;
	float dz = a[2] - bz;
	return sqrtf(dx * dx + dy * dy + dz * dz);
}

static uint32_t ol_lookup_injected_info(
	uint32_t group_tag,
	char const *tag_path,
	uint8_t source_cache_id,
	uint8_t *out_injected,
	char *out_pack,
	size_t out_pack_cap)
{
	struct openforge_pack_entry const *pe;
	uint32_t est_bytes = 0u;
	if (out_injected) *out_injected = 0;
	if (out_pack && out_pack_cap > 0) out_pack[0] = '\0';
	if (!tag_path || !tag_path[0])
		return 0u;

	pe = openforge_packs_find_entry(group_tag, tag_path);
	if (pe)
	{
		struct openforge_pack_info const *pi = openforge_packs_get(pe->pack_index);
		if (out_injected) *out_injected = 1;
		if (out_pack && out_pack_cap > 0)
			snprintf(out_pack, out_pack_cap, "%s", pi ? pi->name : "COMMUNITY PACK");
		if (pi && pi->entry_count > 0)
			est_bytes = (uint32_t)(pi->total_raw_bytes / (uint64_t)pi->entry_count);
		return est_bytes;
	}

	if (source_cache_id > 1 || strncmp(tag_path, "openforge\\", 10) == 0)
	{
		struct openforge_tag_gc_impact imp;
		if (out_injected) *out_injected = 1;
		if (out_pack && out_pack_cap > 0)
			snprintf(out_pack, out_pack_cap, "CUSTOM TAG");
		if (openforge_tag_gc_analyze_live(group_tag, tag_path, &imp) && imp.valid)
			return imp.reclaim_raw_bytes + imp.reclaim_tag_bytes;
		return 64u * 1024u;
	}
	return 0u;
}

static void ol_rebuild_entries(void)
{
	int32_t i;
	int g;
	int group_counts[17];
	float group_sum[17][3];
	int seen_tags_inj = 0;
	char seen_inj_paths[64][96];
	struct openforge_env_state const *env = openforge_env_get();
	int max_e = OF_OUTLINER_MAX_ENTRIES;

	memset(group_counts, 0, sizeof(group_counts));
	memset(group_sum, 0, sizeof(group_sum));
	s_ol.entry_count = 0;
	s_ol.total_placed = 0;
	s_ol.total_injected = 0;
	s_ol.total_injected_bytes = 0u;

	/* 1. Live placed & stock instances */
	for (i = 0; i < g_forge.live_instance_count && s_ol.entry_count < max_e; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		struct of_outliner_entry *e;
		if (!inst->active)
			continue;
		if (inst->group_tag == FORGE_GROUP_EVENT || inst->group_tag == FORGE_GROUP_EVENT_CHILD)
			continue; /* Events listed cleanly from openforge_events registry */

		e = &s_ol.entries[s_ol.entry_count++];
		memset(e, 0, sizeof(*e));
		e->kind = OF_OL_KIND_INSTANCE;
		e->target_id = i;
		e->group_tag = inst->group_tag;
		e->is_locked = inst->locked ? 1 : 0;
		e->is_stock_default = inst->is_default_scenario_object ? 1 : 0;
		e->group_id = inst->group_id;
		e->pos[0] = inst->x;
		e->pos[1] = inst->y;
		e->pos[2] = inst->z;
		e->dist = ol_dist3(e->pos, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z);
		snprintf(e->badge, sizeof(e->badge), "%s", ol_group_badge(inst->group_tag));
		snprintf(e->tag_path, sizeof(e->tag_path), "%s", inst->tag_path);
		ol_leaf_upper(inst->tag_path, e->name, sizeof(e->name));
		e->injected_bytes = ol_lookup_injected_info(
			inst->group_tag, inst->tag_path, inst->source_cache_id,
			&e->is_injected, e->pack_name, sizeof(e->pack_name));

		if (!inst->is_default_scenario_object)
			s_ol.total_placed++;
		if (e->is_injected)
		{
			int dup = 0, k;
			for (k = 0; k < seen_tags_inj; k++)
			{
				if (_stricmp(seen_inj_paths[k], e->tag_path) == 0)
				{
					dup = 1;
					break;
				}
			}
			if (!dup && seen_tags_inj < 64)
			{
				snprintf(seen_inj_paths[seen_tags_inj++], 96, "%s", e->tag_path);
				s_ol.total_injected++;
				s_ol.total_injected_bytes += e->injected_bytes;
			}
		}
		if (e->is_locked)
			snprintf(e->detail, sizeof(e->detail), "LOCKED");
		else if (e->group_id > 0)
			snprintf(e->detail, sizeof(e->detail), "GRP #%u", (unsigned)e->group_id);
		else
			snprintf(e->detail, sizeof(e->detail), "%.1f WU", e->dist);

		if (e->group_id >= 1 && e->group_id <= 16)
		{
			group_counts[e->group_id]++;
			group_sum[e->group_id][0] += e->pos[0];
			group_sum[e->group_id][1] += e->pos[1];
			group_sum[e->group_id][2] += e->pos[2];
		}
	}

	/* 2. Guided Event markers */
	for (i = 0; i < OPENFORGE_MAX_EVENTS && s_ol.entry_count < max_e; i++)
	{
		struct of_event_def const *ev = openforge_events_get(i);
		struct of_outliner_entry *e;
		int ch_cnt;
		if (!ev || !ev->used)
			continue;
		e = &s_ol.entries[s_ol.entry_count++];
		memset(e, 0, sizeof(*e));
		e->kind = OF_OL_KIND_EVENT;
		e->target_id = i;
		e->group_tag = FORGE_GROUP_EVENT;
		e->pos[0] = ev->pos[0];
		e->pos[1] = ev->pos[1];
		e->pos[2] = ev->pos[2];
		e->dist = ol_dist3(e->pos, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z);
		snprintf(e->badge, sizeof(e->badge), "EVNT");
		snprintf(e->name, sizeof(e->name), "%s", ev->name[0] ? ev->name : "EVENT");
		snprintf(e->tag_path, sizeof(e->tag_path), "%s", openforge_event_type_name(ev->type));
		ch_cnt = openforge_events_count_children(i, -1);

		/* Flag missing custom actor/ship/item tag references */
		if (ev->actor_tag_path[0] && tag_loaded('actv', ev->actor_tag_path) == NONE)
		{
			e->is_missing = 1;
			e->is_warn = 1;
			snprintf(e->detail, sizeof(e->detail), "WARN");
		}
		else if (ev->ship_tag_path[0] && tag_loaded('vehi', ev->ship_tag_path) == NONE)
		{
			e->is_missing = 1;
			e->is_warn = 1;
			snprintf(e->detail, sizeof(e->detail), "WARN");
		}
		else if (ev->item_tag_path[0] && ev->item_group_tag != 0u &&
			tag_loaded((long)ev->item_group_tag, ev->item_tag_path) == NONE)
		{
			e->is_missing = 1;
			e->is_warn = 1;
			snprintf(e->detail, sizeof(e->detail), "WARN");
		}
		else
		{
			snprintf(e->detail, sizeof(e->detail), "%d KIDS", ch_cnt);
		}
		s_ol.total_placed++;
	}

	/* 3. Dynamic Bake Lights (Spotlights & Point Lights) */
	if (env)
	{
		for (i = 0; i < OPENFORGE_MAX_BAKE_LIGHTS && s_ol.entry_count < max_e; i++)
		{
			struct openforge_bake_light const *lt = &env->lights[i];
			struct of_outliner_entry *e;
			if (!lt->active)
				continue;
			e = &s_ol.entries[s_ol.entry_count++];
			memset(e, 0, sizeof(*e));
			e->kind = OF_OL_KIND_LIGHT;
			e->target_id = i;
			e->pos[0] = lt->pos[0];
			e->pos[1] = lt->pos[1];
			e->pos[2] = lt->pos[2];
			e->dist = ol_dist3(e->pos, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z);
			snprintf(e->badge, sizeof(e->badge), "LGHT");
			snprintf(e->name, sizeof(e->name), "%s_%02d",
				lt->type == OPENFORGE_LIGHT_SPOT ? "SPOTLIGHT" : (lt->type == OPENFORGE_LIGHT_DIRECTIONAL ? "SUNLIGHT" : "POINTLIGHT"),
				i + 1);
			snprintf(e->tag_path, sizeof(e->tag_path), "%s",
				lt->type == OPENFORGE_LIGHT_SPOT ? "bake\\spotlight" : "bake\\pointlight");
			snprintf(e->detail, sizeof(e->detail), "RAD %.1f", lt->radius);
			s_ol.total_placed++;
		}
	}

	/* 4. Custom Variants */
	for (i = 0; i < openforge_variants_count() && s_ol.entry_count < max_e; i++)
	{
		struct openforge_variant_entry const *ve = openforge_variants_get(i);
		struct of_outliner_entry *e;
		if (!ve || !ve->active)
			continue;
		e = &s_ol.entries[s_ol.entry_count++];
		memset(e, 0, sizeof(*e));
		e->kind = OF_OL_KIND_VARIANT;
		e->target_id = i;
		e->group_tag = ve->source_group_tag;
		e->is_injected = 1;
		snprintf(e->badge, sizeof(e->badge), "VAR ");
		snprintf(e->name, sizeof(e->name), "%s", ve->name);
		snprintf(e->tag_path, sizeof(e->tag_path), "%s", ve->source_tag_path);
		snprintf(e->pack_name, sizeof(e->pack_name), "CUSTOM VARIANT");
		snprintf(e->detail, sizeof(e->detail), "x%.2f DMG %.1f", ve->scale, ve->damage_mult);
		e->injected_bytes = 32u * 1024u;
		s_ol.total_injected++;
		s_ol.total_injected_bytes += e->injected_bytes;
	}

	/* 5. Welded Groups summary rows */
	for (g = 1; g <= 16 && s_ol.entry_count < max_e; g++)
	{
		struct of_outliner_entry *e;
		if (group_counts[g] <= 0)
			continue;
		e = &s_ol.entries[s_ol.entry_count++];
		memset(e, 0, sizeof(*e));
		e->kind = OF_OL_KIND_GROUP;
		e->target_id = g;
		e->group_id = (uint8_t)g;
		e->pos[0] = group_sum[g][0] / (float)group_counts[g];
		e->pos[1] = group_sum[g][1] / (float)group_counts[g];
		e->pos[2] = group_sum[g][2] / (float)group_counts[g];
		e->dist = ol_dist3(e->pos, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z);
		snprintf(e->badge, sizeof(e->badge), "GRP ");
		snprintf(e->name, sizeof(e->name), "WELD GROUP #%d", g);
		snprintf(e->detail, sizeof(e->detail), "%d ITEMS", group_counts[g]);
	}

	s_ol.dirty = 0;
	s_ol.filtered_count = openforge_outliner_filter_and_sort(
		s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
		s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
	if (s_ol.filtered_count <= 0)
	{
		s_ol.cursor = 0;
		s_ol.scroll = 0;
	}
	else if (s_ol.cursor >= s_ol.filtered_count)
	{
		s_ol.cursor = s_ol.filtered_count - 1;
	}
}

void openforge_outliner_reset(void)
{
	memset(&s_ol, 0, sizeof(s_ol));
	s_ol.dirty = 1;
}

void openforge_outliner_open(void)
{
	s_ol.searching = 0;
	s_ol.status[0] = '\0';
	s_ol.dirty = 1;
	ol_rebuild_entries();
	g_forge.active_modal = _forge_modal_outliner;
}

int openforge_outliner_is_searching(void)
{
	return s_ol.searching;
}

int openforge_outliner_handle_char(char ch)
{
	if (!s_ol.searching)
		return 0;
	if (ch == '\b')
	{
		if (s_ol.search_len > 0)
		{
			s_ol.search[--s_ol.search_len] = '\0';
			s_ol.cursor = 0;
			s_ol.scroll = 0;
			s_ol.filtered_count = openforge_outliner_filter_and_sort(
				s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
				s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
		}
		return 1;
	}
	if (ch >= 32 && ch < 127 && s_ol.search_len < (int)sizeof(s_ol.search) - 1)
	{
		s_ol.search[s_ol.search_len++] = ch;
		s_ol.search[s_ol.search_len] = '\0';
		s_ol.cursor = 0;
		s_ol.scroll = 0;
		s_ol.filtered_count = openforge_outliner_filter_and_sort(
			s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
			s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
		return 1;
	}
	return 0;
}

static void ol_jump_to_pos(float const pos[3], char const *label)
{
	openforge_3d_camera_jump_to(pos[0] - 3.2f, pos[1] - 3.2f, pos[2] + 1.8f, 0.785398f, -0.35f);
	forge_set_status("Jumped to '%s'", label ? label : "target");
}

static void ol_prune_orphans(void)
{
	struct openforge_live_map_tag orphans[32];
	int cnt = openforge_tag_gc_live_orphans(orphans, 32);
	int queued = 0, i;
	if (cnt <= 0)
	{
		snprintf(s_ol.status, sizeof(s_ol.status), "Tag GC: No unused orphan tags found.");
		return;
	}
	for (i = 0; i < cnt && i < 16; i++)
	{
		if (openforge_tag_gc_queue_delete(orphans[i].group_tag, orphans[i].tag_path))
			queued++;
	}
	openforge_autosave_mark_dirty();
	snprintf(s_ol.status, sizeof(s_ol.status), "Tag GC: Queued %d / %d orphan tags for prune on bake", queued, cnt);
}

void openforge_outliner_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next,
	int enter, int back,
	int del_key, int v_key, int f_key, int s_key, int p_key, int l_key)
{
	struct of_outliner_entry const *sel = NULL;
	(void)left;
	(void)right;

	if (s_ol.dirty)
		ol_rebuild_entries();

	if (back)
	{
		if (s_ol.searching)
		{
			s_ol.searching = 0;
			return;
		}
		g_forge.active_modal = _forge_modal_none;
		return;
	}
	if (f_key && !s_ol.searching)
	{
		s_ol.searching = 1;
		return;
	}
	if (s_ol.searching)
	{
		if (enter)
			s_ol.searching = 0;
		return;
	}

	if (tab_prev)
	{
		s_ol.tab = (s_ol.tab + OF_OL_TAB_COUNT - 1) % OF_OL_TAB_COUNT;
		s_ol.cursor = 0;
		s_ol.scroll = 0;
		s_ol.status[0] = '\0';
		s_ol.filtered_count = openforge_outliner_filter_and_sort(
			s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
			s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
		return;
	}
	if (tab_next)
	{
		s_ol.tab = (s_ol.tab + 1) % OF_OL_TAB_COUNT;
		s_ol.cursor = 0;
		s_ol.scroll = 0;
		s_ol.status[0] = '\0';
		s_ol.filtered_count = openforge_outliner_filter_and_sort(
			s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
			s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
		return;
	}
	if (s_key)
	{
		s_ol.sort_mode = (s_ol.sort_mode + 1) % OF_OL_SORT_COUNT;
		s_ol.filtered_count = openforge_outliner_filter_and_sort(
			s_ol.entries, s_ol.entry_count, s_ol.tab, s_ol.search, s_ol.sort_mode,
			s_ol.filtered, OF_OUTLINER_MAX_ENTRIES);
		snprintf(s_ol.status, sizeof(s_ol.status), "Sorted by: %s", openforge_outliner_sort_name(s_ol.sort_mode));
		return;
	}
	if (p_key)
	{
		ol_prune_orphans();
		return;
	}

	if (s_ol.filtered_count <= 0)
		return;
	if (up)
	{
		s_ol.cursor = (s_ol.cursor + s_ol.filtered_count - 1) % s_ol.filtered_count;
		s_ol.status[0] = '\0';
	}
	if (down)
	{
		s_ol.cursor = (s_ol.cursor + 1) % s_ol.filtered_count;
		s_ol.status[0] = '\0';
	}

	sel = &s_ol.entries[s_ol.filtered[s_ol.cursor]];

	if (l_key)
	{
		if (sel->kind == OF_OL_KIND_INSTANCE)
		{
			openforge_3d_set_locked(sel->target_id, !sel->is_locked, 1);
			openforge_autosave_mark_dirty();
			s_ol.dirty = 1;
		}
		else if (sel->kind == OF_OL_KIND_GROUP)
		{
			int i, any_unlocked = 0, cnt = 0;
			for (i = 0; i < g_forge.live_instance_count; i++)
			{
				struct forge_live_instance const *li = &g_forge.live_instances[i];
				if (li->active && li->group_id == sel->group_id)
				{
					if (!li->locked) any_unlocked = 1;
				}
			}
			for (i = 0; i < g_forge.live_instance_count; i++)
			{
				struct forge_live_instance const *li = &g_forge.live_instances[i];
				if (li->active && li->group_id == sel->group_id)
				{
					openforge_3d_set_locked(i, any_unlocked ? 1 : 0, 1);
					cnt++;
				}
			}
			openforge_autosave_mark_dirty();
			s_ol.dirty = 1;
			snprintf(s_ol.status, sizeof(s_ol.status), "%s Weld Group #%d (%d items)",
				any_unlocked ? "Locked" : "Unlocked", (int)sel->group_id, cnt);
		}
		return;
	}
	if (del_key)
	{
		if (sel->kind == OF_OL_KIND_INSTANCE)
		{
			forge_3d_delete_instance(sel->target_id, 1);
			openforge_autosave_mark_dirty();
			s_ol.dirty = 1;
		}
		else if (sel->kind == OF_OL_KIND_LIGHT)
		{
			if (openforge_env_delete_bake_light_undoable(sel->target_id))
			{
				s_ol.dirty = 1;
				snprintf(s_ol.status, sizeof(s_ol.status), "Deleted %s [Ctrl+Z] Undo", sel->name);
			}
		}
		else if (sel->kind == OF_OL_KIND_EVENT)
		{
			struct of_event_def const *ev = openforge_events_get(sel->target_id);
			if (ev)
			{
				if (ev->core_live_idx >= 0)
					forge_3d_delete_instance(ev->core_live_idx, 1);
				else
					openforge_events_delete_by_index(sel->target_id);
				openforge_autosave_mark_dirty();
				s_ol.dirty = 1;
				snprintf(s_ol.status, sizeof(s_ol.status), "Deleted event %s", sel->name);
			}
		}
		else if (sel->kind == OF_OL_KIND_GROUP)
		{
			int i, deleted = 0;
			openforge_3d_history_begin_group();
			for (i = 0; i < g_forge.live_instance_count; i++)
			{
				struct forge_live_instance const *li = &g_forge.live_instances[i];
				if (li->active && !li->locked && li->group_id == sel->group_id)
				{
					forge_3d_delete_instance(i, 1);
					deleted++;
				}
			}
			openforge_3d_history_end_group();
			if (deleted > 0)
				openforge_autosave_mark_dirty();
			s_ol.dirty = 1;
			snprintf(s_ol.status, sizeof(s_ol.status), "Deleted Weld Group #%d (%d items) [Ctrl+Z] Undo",
				(int)sel->group_id, deleted);
		}
		return;
	}
	if (v_key)
	{
		if (sel->kind == OF_OL_KIND_INSTANCE)
		{
			if (g_forge.grabbed_live_index >= 0 && !g_forge.grabbed_for_settings)
				g_forge.grabbed_live_index = -1;
			ol_jump_to_pos(sel->pos, sel->name);
			g_forge.hovered_live_index = sel->target_id;
			g_forge.grabbed_live_index = sel->target_id;
			g_forge.grabbed_for_settings = 1;
			g_forge.active_modal = _forge_modal_object_properties;
		}
		else if (sel->kind == OF_OL_KIND_EVENT)
		{
			struct of_event_def const *ev = openforge_events_get(sel->target_id);
			if (ev)
			{
				ol_jump_to_pos(ev->pos, ev->name);
				if (ev->core_live_idx >= 0)
				{
					if (g_forge.grabbed_live_index >= 0 && !g_forge.grabbed_for_settings)
						g_forge.grabbed_live_index = -1;
					g_forge.grabbed_live_index = ev->core_live_idx;
					g_forge.grabbed_for_settings = 1;
					openforge_events_props_open(ev->core_live_idx);
					g_forge.active_modal = _forge_modal_object_properties;
				}
			}
		}
		else if (sel->kind == OF_OL_KIND_LIGHT)
		{
			ol_jump_to_pos(sel->pos, sel->name);
			openforge_env_select_bake_light(sel->target_id);
		}
		else if (sel->kind == OF_OL_KIND_GROUP)
		{
			int i, first_li = -1;
			for (i = 0; i < g_forge.live_instance_count; i++)
			{
				if (g_forge.live_instances[i].active && g_forge.live_instances[i].group_id == sel->group_id)
				{
					first_li = i;
					break;
				}
			}
			if (first_li >= 0)
			{
				if (g_forge.grabbed_live_index >= 0 && !g_forge.grabbed_for_settings)
					g_forge.grabbed_live_index = -1;
				ol_jump_to_pos(sel->pos, sel->name);
				g_forge.hovered_live_index = first_li;
				g_forge.grabbed_live_index = first_li;
				g_forge.grabbed_for_settings = 1;
				g_forge.active_modal = _forge_modal_object_properties;
			}
		}
		else if (sel->kind == OF_OL_KIND_VARIANT)
		{
			openforge_variant_tuner_open(sel->target_id);
		}
		return;
	}
	if (enter)
	{
		if (sel->kind == OF_OL_KIND_VARIANT)
		{
			openforge_variant_tuner_open(sel->target_id);
		}
		else
		{
			ol_jump_to_pos(sel->pos, sel->name);
			g_forge.active_modal = _forge_modal_none;
		}
	}
}

void openforge_outliner_draw(short wx0, short wy0, short wx1, short wy1, long font_index)
{
	struct of_panel_layout lay;
	char hdr_right[64], subbar[180], status_line[180], sz_buf[32], fit[180];
	int vis, r;

	if (s_ol.dirty)
		ol_rebuild_entries();

	of_panel_compute_layout(wx0, wy0, wx1, wy1, OF_PANEL_LEFT_COMPACT, OF_OL_TAB_COUNT, 0, 1, &lay);
	snprintf(hdr_right, sizeof(hdr_right), "%d PLACED | %d INJECTED", s_ol.total_placed, s_ol.total_injected);

	if (s_ol.status[0])
	{
		snprintf(status_line, sizeof(status_line), "%s", s_ol.status);
	}
	else if (s_ol.filtered_count > 0 && s_ol.cursor >= 0 && s_ol.cursor < s_ol.filtered_count)
	{
		struct of_outliner_entry const *sel = &s_ol.entries[s_ol.filtered[s_ol.cursor]];
		if (sel->is_injected && sel->pack_name[0])
			snprintf(status_line, sizeof(status_line), "SELECTED: %s — PACK: %s (BAKES INTO .MAP)", sel->name, sel->pack_name);
		else if (sel->is_missing)
			snprintf(status_line, sizeof(status_line), "SELECTED: %s — MISSING TAG (OPEN [U] PREFLIGHT TO AUTO-IMPORT)", sel->name);
		else
			snprintf(status_line, sizeof(status_line), "SELECTED: %s — %s", sel->name, sel->tag_path[0] ? sel->tag_path : "READY");
	}
	else
	{
		snprintf(status_line, sizeof(status_line), "NO MATCHING ITEMS — PRESS [F] TO FILTER OR [Q/E] TO SWITCH TAB");
	}

	of_panel_draw_frame(
		&lay, font_index,
		"OBJECT OUTLINER & TAGS [O]", hdr_right,
		s_ol_tab_names, s_ol.tab,
		status_line,
		"[Q/E] TAB   [F] SEARCH   [ENTER] JUMP   [V] PROPS   [L] LOCK   [DEL] DEL   [ESC] CLOSE");

	/* Compact sub-bar */
	openforge_ui_draw_rect(lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1, 0x8008182Eu);
	openforge_ui_draw_rect(lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, (short)(lay.subbar_rect.y0 + 1), 0x602896FFu);
	openforge_ui_draw_rect(lay.subbar_rect.x0, (short)(lay.subbar_rect.y1 - 1), lay.subbar_rect.x1, lay.subbar_rect.y1, 0x602896FFu);
	openforge_outliner_format_size(s_ol.total_injected_bytes, sz_buf, sizeof(sz_buf));
	snprintf(subbar, sizeof(subbar), "SEARCH: [%s%s]   SORT: %s   INJ: %s   [F] FILTER  [S] SORT  [P] PRUNE",
		s_ol.search[0] ? s_ol.search : " _ ",
		s_ol.searching ? "|" : "",
		openforge_outliner_sort_name(s_ol.sort_mode),
		sz_buf);
	of_panel_fit_text(subbar, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0) - 12, 0, font_index, fit, sizeof(fit));
	openforge_ui_draw_str_box_vcenter(0, font_index,
		(short)(lay.subbar_rect.x0 + 6), lay.subbar_rect.y0,
		(short)(lay.subbar_rect.x1 - 6), lay.subbar_rect.y1, 0, fit, 0xFFB8E2FFu);

	vis = lay.max_visible_rows;
	if (s_ol.cursor < s_ol.scroll) s_ol.scroll = s_ol.cursor;
	if (s_ol.cursor >= s_ol.scroll + vis) s_ol.scroll = s_ol.cursor - vis + 1;
	if (s_ol.scroll < 0) s_ol.scroll = 0;

	for (r = 0; r < vis && s_ol.scroll + r < s_ol.filtered_count; r++)
	{
		int fi = s_ol.scroll + r;
		struct of_outliner_entry const *e = &s_ol.entries[s_ol.filtered[fi]];
		int sel = (fi == s_ol.cursor);
		char left_txt[112], right_txt[64], esz[24];
		uint32_t col = sel ? 0xFFFFFFFFu : (e->is_warn ? 0xFFFFD060u : 0xFF9AC8FFu);

		snprintf(left_txt, sizeof(left_txt), "[%s] %s", e->badge, e->name);
		if (e->is_missing)
			snprintf(right_txt, sizeof(right_txt), "MISSING TAG  WARN");
		else if (e->is_injected)
		{
			openforge_outliner_format_size(e->injected_bytes, esz, sizeof(esz));
			snprintf(right_txt, sizeof(right_txt), "INJECTED (%s)  %s", esz, sel ? "[ENTER] JUMP" : e->detail);
		}
		else
		{
			snprintf(right_txt, sizeof(right_txt), "STOCK  %s", sel ? "[ENTER] JUMP" : e->detail);
		}
		of_panel_draw_row(&lay, font_index, r, sel, left_txt, right_txt, col);
	}
	of_panel_draw_scrollbar(&lay, s_ol.filtered_count, s_ol.scroll);
}

#endif /* !OPENFORGE_OUTLINER_HARNESS */
