/*
 * OPENFORGE_TAG_BROWSER.C
 *
 * Clean 3-View Cross-Map Tag Browser & Live 3D Preview Panel (OF_PANEL_CENTER_BROWSER):
 *   View 0 (Library):       Stock Xbox default cache + persisted manual imports
 *   View 1 (Installed Maps): Fast header-peek list of Xbox / CE / MCC / Workshop maps
 *   View 2 (Map Inspector):  On-demand single-map inspector with [SPACE] multi-select,
 *                            [ENTER] selective import, [A] import all + dedup stats
 */

#include "cseries.h"
#include "math/real_math.h"
#include "interface/hud_draw.h"
#include "openforge_engine.h"
#include "openforge_stock_index.h"
#include "openforge_packs.h"
#include "openforge_ui_panels.h"
#include "openforge_tag_preview.h"
#include "openforge_tag_gc.h"
#include "openforge_tag_browser.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#ifndef VK_OEM_2
#define VK_OEM_2 0xBF
#endif
#ifndef VK_OEM_5
#define VK_OEM_5 0xDC
#endif
#ifndef VK_OEM_PERIOD
#define VK_OEM_PERIOD 0xBE
#endif

extern void orig_hud_draw_bitmap_direct(
	struct bitmap_data const *bitmap,
	short placement,
	union point2d const *point,
	union real_rectangle2d const *clip,
	real scale,
	real theta,
	pixel32 color,
	boolean is_interface_bitmap);

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void ui_widgets_inhibit_processing(boolean inhibit);

enum
{
	TB_VIEW_LIBRARY = 0,
	TB_VIEW_MAPS = 1,
	TB_VIEW_INSPECT = 2,
	TB_VIEW_MAP_TAGS = 3
};

enum
{
	TB_MTAB_ALL = 0,
	TB_MTAB_VEHI,
	TB_MTAB_SCEN,
	TB_MTAB_WEAP,
	TB_MTAB_DEVC,
	TB_MTAB_SKY,
	TB_MTAB_WTHR,
	TB_MTAB_SHDR,
	TB_MTAB_COUNT
};

enum
{
	TB_TAB_ALL = 0,
	TB_TAB_SCENERY,
	TB_TAB_VEHICLES,
	TB_TAB_WEAPONS,
	TB_TAB_BIPEDS,
	TB_TAB_DEVICES,
	TB_TAB_FX_SND,
	TB_TAB_COUNT
};

enum
{
	TB_MAPTAB_ALL = 0,
	TB_MAPTAB_XBOX,
	TB_MAPTAB_CE_PC,
	TB_MAPTAB_MCC_SHOP,
	TB_MAPTAB_COUNT
};

enum
{
	TB_SRC_ALL = 0,
	TB_SRC_XBOX,
	TB_SRC_CE_PC,
	TB_SRC_MCC,
	TB_SRC_COUNT
};

static char const *const s_tab_names[TB_TAB_COUNT] = {
	"All", "Scen", "Vehi", "Weap", "Bipd", "Devc", "FX/Snd"
};

static char const *const s_mtab_names[TB_MTAB_COUNT] = {
	"All", "Vehi", "Scen", "Weap", "Devc", "Sky", "Wthr", "Shdr"
};

static char const *const s_maptab_names[TB_MAPTAB_COUNT] = {
	"All Maps", "Xbox v5", "Custom CE", "MCC / Shop"
};

static char const *const s_src_names[TB_SRC_COUNT] = {
	"All Sources", "Xbox v5", "Custom CE", "MCC v13"
};

#define TB_MAX_MAP_TAGS 1024

static struct
{
	int active;
	int is_main_menu;
	int view;

	/* View 0: Library */
	int tab;
	int src_filter;
	int map_filter;
	int cursor;
	int scroll;
	int filtered[OPENFORGE_STOCK_MAX_ENTRIES];
	int filtered_count;

	/* View 1: Installed Maps */
	int map_tab;
	int map_cursor;
	int map_scroll;
	int map_filtered[OPENFORGE_STOCK_MAX_MAPS];
	int map_filtered_count;

	/* View 2: Single-Map Inspector */
	int insp_tab;
	int insp_cursor;
	int insp_scroll;
	int insp_filtered[OPENFORGE_INSPECT_MAX_ENTRIES];
	int insp_filtered_count;
	uint8_t insp_selected[OPENFORGE_INSPECT_MAX_ENTRIES];

	/* View 3: Loaded Map Tags & Safe GC / Swap Manager */
	struct openforge_live_map_tag map_tags[TB_MAX_MAP_TAGS];
	int map_tags_total;
	int map_tags_loaded;
	char map_tags_src_file[512];
	uint32_t map_tags_src_fmt;
	int map_tag_tab;
	int map_tag_cursor;
	int map_tag_scroll;
	int map_tag_filtered[TB_MAX_MAP_TAGS];
	int map_tag_filtered_count;
	int budget_valid;
	uint32_t budget_used;
	uint32_t budget_bsp;
	uint32_t budget_limit;
	int budget_live_tags;
	int budget_tombstones;
	int impact_valid;
	uint32_t impact_group;
	char impact_path[256];
	struct openforge_tag_gc_impact impact;
	int replace_mode;
	uint32_t replace_group;
	char replace_old_path[256];

	int need_rebuild;
	char search_query[64];
	int search_active;
	char status[160];
} s_tb = { 0 };

static int tb_stristr(char const *haystack, char const *needle)
{
	size_t nlen;
	char const *h;
	if (!needle || !needle[0])
		return 1;
	if (!haystack || !haystack[0])
		return 0;
	nlen = strlen(needle);
	for (h = haystack; *h; h++)
	{
		size_t k = 0;
		while (k < nlen && h[k] && tolower((unsigned char)h[k]) == tolower((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

static int entry_matches_tab(uint32_t g, int tab)
{
	switch (tab)
	{
	case TB_TAB_ALL:      return 1;
	case TB_TAB_SCENERY:  return (g == 'scen');
	case TB_TAB_VEHICLES: return (g == 'vehi');
	case TB_TAB_WEAPONS:  return (g == 'weap' || g == 'eqip' || g == 'proj');
	case TB_TAB_BIPEDS:   return (g == 'bipd' || g == 'actv');
	case TB_TAB_DEVICES:  return (g == 'mach' || g == 'ctrl' || g == 'lifi' || g == 'ligh');
	case TB_TAB_FX_SND:   return (g == 'effe' || g == 'deca' || g == 'snd!' || g == 'lsnd' || g == 'sky ' || g == 'ant!');
	default:              return 1;
	}
}

static int map_tag_matches_tab(uint32_t g, int tab)
{
	switch (tab)
	{
	case TB_MTAB_ALL:  return 1;
	case TB_MTAB_VEHI: return (g == 'vehi');
	case TB_MTAB_SCEN: return (g == 'scen');
	case TB_MTAB_WEAP: return (g == 'weap' || g == 'eqip' || g == 'proj');
	case TB_MTAB_DEVC: return (g == 'mach' || g == 'ctrl' || g == 'lifi' || g == 'ligh');
	case TB_MTAB_SKY:  return (g == 'sky ');
	case TB_MTAB_WTHR: return (g == 'rain' || g == 'wind' || g == 'lsnd' || g == 'ssce' || g == 'effe');
	case TB_MTAB_SHDR: return (g == 'senv' || g == 'schi' || g == 'scex' || g == 'soso' || g == 'sgla' || g == 'smet' || g == 'sotr');
	default:           return 1;
	}
}

static char const *format_tag_group(uint32_t g, char out[5])
{
	out[0] = (char)((g >> 24) & 0xFFu);
	out[1] = (char)((g >> 16) & 0xFFu);
	out[2] = (char)((g >> 8) & 0xFFu);
	out[3] = (char)(g & 0xFFu);
	out[4] = '\0';
	return out;
}

static char const *format_source_badge(uint32_t fmt)
{
	if (fmt == _openforge_fmt_mcc_v13) return "MCC";
	if (fmt == _openforge_fmt_ce_v609 || fmt == _openforge_fmt_pc_retail) return "CE";
	return "XBOX";
}

static void refresh_selected_map_tag_impact(void)
{
	struct openforge_live_map_tag const *mt;
	if (s_tb.view != TB_VIEW_MAP_TAGS || s_tb.map_tag_filtered_count <= 0 ||
		s_tb.map_tag_cursor < 0 || s_tb.map_tag_cursor >= s_tb.map_tag_filtered_count)
	{
		s_tb.impact_valid = 0;
		return;
	}
	mt = &s_tb.map_tags[s_tb.map_tag_filtered[s_tb.map_tag_cursor]];
	if (s_tb.impact_valid && s_tb.impact_group == mt->group_tag && _stricmp(s_tb.impact_path, mt->tag_path) == 0)
		return;
	s_tb.impact_group = mt->group_tag;
	snprintf(s_tb.impact_path, sizeof(s_tb.impact_path), "%s", mt->tag_path);
	s_tb.impact_valid = openforge_tag_gc_analyze_live(mt->group_tag, mt->tag_path, &s_tb.impact);
}

static void update_preview_for_current_view(void)
{
	struct openforge_stock_entry const *e = NULL;
	if (s_tb.view == TB_VIEW_LIBRARY && s_tb.filtered_count > 0 && s_tb.cursor < s_tb.filtered_count)
		e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
	else if (s_tb.view == TB_VIEW_INSPECT && s_tb.insp_filtered_count > 0 && s_tb.insp_cursor < s_tb.insp_filtered_count)
		e = openforge_map_inspect_get(s_tb.insp_filtered[s_tb.insp_cursor]);
	else if (s_tb.view == TB_VIEW_MAP_TAGS && s_tb.map_tag_filtered_count > 0 &&
		s_tb.map_tag_cursor >= 0 && s_tb.map_tag_cursor < s_tb.map_tag_filtered_count)
	{
		struct openforge_live_map_tag const *mt = &s_tb.map_tags[s_tb.map_tag_filtered[s_tb.map_tag_cursor]];
		if (s_tb.map_tags_src_file[0])
			openforge_tag_preview_select(mt->group_tag, mt->tag_path, s_tb.map_tags_src_file, s_tb.map_tags_src_fmt);
		else
			openforge_tag_preview_clear();
		refresh_selected_map_tag_impact();
		return;
	}

	if (e)
		openforge_tag_preview_select(e->group_tag, e->tag_path, e->source_file, e->source_format);
	else
		openforge_tag_preview_clear();
}

static void rebuild_library_filtered(void)
{
	int total = openforge_stock_index_count();
	int i;
	struct openforge_stock_map_info const *mf =
		(s_tb.map_filter > 0) ? openforge_stock_index_map_get(s_tb.map_filter - 1) : NULL;

	s_tb.filtered_count = 0;
	for (i = 0; i < total; i++)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(i);
		char gtxt[5];
		if (!e) continue;
		if (s_tb.replace_mode && e->group_tag != s_tb.replace_group) continue;
		if (!s_tb.replace_mode && !entry_matches_tab(e->group_tag, s_tb.tab)) continue;
		if (s_tb.src_filter == TB_SRC_XBOX && e->source_format != _openforge_fmt_xbox_v5) continue;
		if (s_tb.src_filter == TB_SRC_CE_PC && e->source_format != _openforge_fmt_ce_v609 && e->source_format != _openforge_fmt_pc_retail) continue;
		if (s_tb.src_filter == TB_SRC_MCC && e->source_format != _openforge_fmt_mcc_v13) continue;
		if (mf && _stricmp(e->source_file, mf->file_path) != 0) continue;
		if (s_tb.search_query[0])
		{
			format_tag_group(e->group_tag, gtxt);
			if (!tb_stristr(e->tag_path, s_tb.search_query) &&
				!tb_stristr(e->source_map, s_tb.search_query) &&
				!tb_stristr(gtxt, s_tb.search_query))
			{
				continue;
			}
		}
		s_tb.filtered[s_tb.filtered_count++] = i;
	}
	if (s_tb.cursor >= s_tb.filtered_count)
		s_tb.cursor = s_tb.filtered_count > 0 ? (s_tb.filtered_count - 1) : 0;
	if (s_tb.cursor < 0) s_tb.cursor = 0;
	if (s_tb.scroll > s_tb.cursor) s_tb.scroll = s_tb.cursor;
	s_tb.need_rebuild = 0;
	if (s_tb.view == TB_VIEW_LIBRARY)
		update_preview_for_current_view();
}

static void rebuild_map_tags_filtered(void)
{
	int i;
	if (!s_tb.map_tags_loaded)
	{
		s_tb.map_tags_total = openforge_tag_gc_live_list(
			s_tb.map_tags, TB_MAX_MAP_TAGS,
			s_tb.map_tags_src_file, sizeof(s_tb.map_tags_src_file), &s_tb.map_tags_src_fmt);
		s_tb.budget_valid = openforge_tag_gc_live_budget(
			&s_tb.budget_used, &s_tb.budget_bsp, &s_tb.budget_limit,
			&s_tb.budget_live_tags, &s_tb.budget_tombstones);
		s_tb.map_tags_loaded = 1;
	}
	s_tb.map_tag_filtered_count = 0;
	for (i = 0; i < s_tb.map_tags_total; i++)
	{
		struct openforge_live_map_tag const *mt = &s_tb.map_tags[i];
		char gtxt[5];
		if (!map_tag_matches_tab(mt->group_tag, s_tb.map_tag_tab))
			continue;
		if (s_tb.search_query[0])
		{
			format_tag_group(mt->group_tag, gtxt);
			if (!tb_stristr(mt->tag_path, s_tb.search_query) && !tb_stristr(gtxt, s_tb.search_query))
				continue;
		}
		s_tb.map_tag_filtered[s_tb.map_tag_filtered_count++] = i;
	}
	if (s_tb.map_tag_cursor >= s_tb.map_tag_filtered_count)
		s_tb.map_tag_cursor = s_tb.map_tag_filtered_count > 0 ? (s_tb.map_tag_filtered_count - 1) : 0;
	if (s_tb.map_tag_cursor < 0) s_tb.map_tag_cursor = 0;
	if (s_tb.map_tag_scroll > s_tb.map_tag_cursor) s_tb.map_tag_scroll = s_tb.map_tag_cursor;
	s_tb.need_rebuild = 0;
	if (s_tb.view == TB_VIEW_MAP_TAGS)
		update_preview_for_current_view();
}

static void rebuild_maps_filtered(void)
{
	int total = openforge_installed_maps_count();
	int i;

	s_tb.map_filtered_count = 0;
	for (i = 0; i < total; i++)
	{
		struct openforge_installed_map const *m = openforge_installed_maps_get(i);
		if (!m) continue;
		if (s_tb.map_tab == TB_MAPTAB_XBOX && m->source_kind != _openforge_src_xbox) continue;
		if (s_tb.map_tab == TB_MAPTAB_CE_PC && m->source_kind != _openforge_src_ce_pc) continue;
		if (s_tb.map_tab == TB_MAPTAB_MCC_SHOP &&
			m->source_kind != _openforge_src_mcc && m->source_kind != _openforge_src_workshop) continue;
		if (s_tb.search_query[0] &&
			!tb_stristr(m->map_name, s_tb.search_query) &&
			!tb_stristr(m->leaf_name, s_tb.search_query))
		{
			continue;
		}
		s_tb.map_filtered[s_tb.map_filtered_count++] = i;
	}
	if (s_tb.map_cursor >= s_tb.map_filtered_count)
		s_tb.map_cursor = s_tb.map_filtered_count > 0 ? (s_tb.map_filtered_count - 1) : 0;
	if (s_tb.map_cursor < 0) s_tb.map_cursor = 0;
	if (s_tb.map_scroll > s_tb.map_cursor) s_tb.map_scroll = s_tb.map_cursor;
	s_tb.need_rebuild = 0;
}

static void rebuild_inspect_filtered(void)
{
	int total = openforge_map_inspect_count();
	int i;

	s_tb.insp_filtered_count = 0;
	for (i = 0; i < total; i++)
	{
		struct openforge_stock_entry const *e = openforge_map_inspect_get(i);
		char gtxt[5];
		if (!e) continue;
		if (!entry_matches_tab(e->group_tag, s_tb.insp_tab)) continue;
		if (s_tb.search_query[0])
		{
			format_tag_group(e->group_tag, gtxt);
			if (!tb_stristr(e->tag_path, s_tb.search_query) &&
				!tb_stristr(gtxt, s_tb.search_query))
			{
				continue;
			}
		}
		s_tb.insp_filtered[s_tb.insp_filtered_count++] = i;
	}
	if (s_tb.insp_cursor >= s_tb.insp_filtered_count)
		s_tb.insp_cursor = s_tb.insp_filtered_count > 0 ? (s_tb.insp_filtered_count - 1) : 0;
	if (s_tb.insp_cursor < 0) s_tb.insp_cursor = 0;
	if (s_tb.insp_scroll > s_tb.insp_cursor) s_tb.insp_scroll = s_tb.insp_cursor;
	s_tb.need_rebuild = 0;
	if (s_tb.view == TB_VIEW_INSPECT)
		update_preview_for_current_view();
}

static int count_inspected_checked(void)
{
	int i, total = openforge_map_inspect_count(), cnt = 0;
	for (i = 0; i < total && i < OPENFORGE_INSPECT_MAX_ENTRIES; i++)
	{
		if (s_tb.insp_selected[i])
			cnt++;
	}
	return cnt;
}

static void format_import_dedup_status(int imported, struct openforge_dedup_report const *rep, char *out, size_t cap)
{
	if (!rep)
	{
		snprintf(out, cap, "Imported %d tags", imported);
		return;
	}
	if (rep->companion_tags_added > 0u)
	{
		snprintf(out, cap, "Imported %d +%lu related (%lu sub, %lu Xbox skip, %lu dedup)",
			imported,
			(unsigned long)rep->companion_tags_added,
			(unsigned long)rep->subtags_walked,
			(unsigned long)rep->stock_xbox_skipped,
			(unsigned long)rep->pool_dedup_hits);
		return;
	}
	snprintf(out, cap, "Imported %d tag%s (%lu sub-tags, %lu Xbox skipped, %lu dedup)",
		imported, imported == 1 ? "" : "s",
		(unsigned long)rep->subtags_walked,
		(unsigned long)rep->stock_xbox_skipped,
		(unsigned long)rep->pool_dedup_hits);
}

static int s_tb_prev_up, s_tb_prev_dn, s_tb_prev_lt, s_tb_prev_rt, s_tb_prev_pgup, s_tb_prev_pgdn;
static int s_tb_prev_q, s_tb_prev_e, s_tb_prev_tab, s_tb_prev_ret, s_tb_prev_f5, s_tb_prev_esc, s_tb_prev_bk;
static int s_tb_prev_m, s_tb_prev_spc, s_tb_prev_a, s_tb_prev_i, s_tb_prev_slash, s_tb_prev_f;
static int s_tb_prev_del, s_tb_prev_r, s_tb_prev_1, s_tb_prev_2, s_tb_prev_3;
static uint8_t s_tb_prev_char_keys[128];
static unsigned long s_tb_hold_up_ms = 0, s_tb_hold_dn_ms = 0;

static void tb_reset_key_state(void)
{
	int vk;
	s_tb_prev_up   = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
	s_tb_prev_dn   = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
	s_tb_prev_lt   = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
	s_tb_prev_rt   = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
	s_tb_prev_pgup = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
	s_tb_prev_pgdn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
	s_tb_prev_q    = (GetAsyncKeyState('Q') & 0x8000) != 0;
	s_tb_prev_e    = (GetAsyncKeyState('E') & 0x8000) != 0;
	s_tb_prev_tab  = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
	s_tb_prev_ret  = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
	s_tb_prev_f5   = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
	s_tb_prev_esc  = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
	s_tb_prev_bk   = (GetAsyncKeyState(VK_BACK) & 0x8000) != 0;
	s_tb_prev_m    = (GetAsyncKeyState('M') & 0x8000) != 0;
	s_tb_prev_spc  = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
	s_tb_prev_a    = (GetAsyncKeyState('A') & 0x8000) != 0;
	s_tb_prev_i    = (GetAsyncKeyState('I') & 0x8000) != 0;
	s_tb_prev_slash = (GetAsyncKeyState(VK_OEM_2) & 0x8000) != 0;
	s_tb_prev_f    = (GetAsyncKeyState('F') & 0x8000) != 0;
	s_tb_prev_del  = (GetAsyncKeyState(VK_DELETE) & 0x8000) != 0;
	s_tb_prev_r    = (GetAsyncKeyState('R') & 0x8000) != 0;
	s_tb_prev_1    = (GetAsyncKeyState('1') & 0x8000) != 0;
	s_tb_prev_2    = (GetAsyncKeyState('2') & 0x8000) != 0;
	s_tb_prev_3    = (GetAsyncKeyState('3') & 0x8000) != 0;
	s_tb_hold_up_ms = 0;
	s_tb_hold_dn_ms = 0;
	for (vk = 0; vk < 128; vk++)
		s_tb_prev_char_keys[vk] = ((GetAsyncKeyState(vk) & 0x8000) != 0) ? 1u : 0u;
}

static void tb_rebuild_current_view(void)
{
	if (s_tb.view == TB_VIEW_MAPS)
	{
		s_tb.map_cursor = 0;
		s_tb.map_scroll = 0;
		rebuild_maps_filtered();
	}
	else if (s_tb.view == TB_VIEW_INSPECT)
	{
		s_tb.insp_cursor = 0;
		s_tb.insp_scroll = 0;
		rebuild_inspect_filtered();
	}
	else if (s_tb.view == TB_VIEW_MAP_TAGS)
	{
		s_tb.map_tag_cursor = 0;
		s_tb.map_tag_scroll = 0;
		s_tb.impact_valid = 0;
		rebuild_map_tags_filtered();
	}
	else
	{
		s_tb.cursor = 0;
		s_tb.scroll = 0;
		rebuild_library_filtered();
	}
}

static void tb_move_cursor_delta(int delta)
{
	if (s_tb.view == TB_VIEW_MAPS)
	{
		if (s_tb.map_filtered_count <= 0) return;
		if (delta == -1) s_tb.map_cursor = (s_tb.map_cursor > 0) ? (s_tb.map_cursor - 1) : (s_tb.map_filtered_count - 1);
		else if (delta == 1) s_tb.map_cursor = (s_tb.map_cursor + 1) % s_tb.map_filtered_count;
		else
		{
			s_tb.map_cursor += delta;
			if (s_tb.map_cursor < 0) s_tb.map_cursor = 0;
			if (s_tb.map_cursor >= s_tb.map_filtered_count) s_tb.map_cursor = s_tb.map_filtered_count - 1;
		}
		if (s_tb.map_cursor < s_tb.map_scroll) s_tb.map_scroll = s_tb.map_cursor;
		if (s_tb.map_cursor >= s_tb.map_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.map_scroll = s_tb.map_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
	}
	else if (s_tb.view == TB_VIEW_INSPECT)
	{
		if (s_tb.insp_filtered_count <= 0) return;
		if (delta == -1) s_tb.insp_cursor = (s_tb.insp_cursor > 0) ? (s_tb.insp_cursor - 1) : (s_tb.insp_filtered_count - 1);
		else if (delta == 1) s_tb.insp_cursor = (s_tb.insp_cursor + 1) % s_tb.insp_filtered_count;
		else
		{
			s_tb.insp_cursor += delta;
			if (s_tb.insp_cursor < 0) s_tb.insp_cursor = 0;
			if (s_tb.insp_cursor >= s_tb.insp_filtered_count) s_tb.insp_cursor = s_tb.insp_filtered_count - 1;
		}
		if (s_tb.insp_cursor < s_tb.insp_scroll) s_tb.insp_scroll = s_tb.insp_cursor;
		if (s_tb.insp_cursor >= s_tb.insp_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.insp_scroll = s_tb.insp_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		update_preview_for_current_view();
	}
	else if (s_tb.view == TB_VIEW_MAP_TAGS)
	{
		if (s_tb.map_tag_filtered_count <= 0) return;
		if (delta == -1) s_tb.map_tag_cursor = (s_tb.map_tag_cursor > 0) ? (s_tb.map_tag_cursor - 1) : (s_tb.map_tag_filtered_count - 1);
		else if (delta == 1) s_tb.map_tag_cursor = (s_tb.map_tag_cursor + 1) % s_tb.map_tag_filtered_count;
		else
		{
			s_tb.map_tag_cursor += delta;
			if (s_tb.map_tag_cursor < 0) s_tb.map_tag_cursor = 0;
			if (s_tb.map_tag_cursor >= s_tb.map_tag_filtered_count) s_tb.map_tag_cursor = s_tb.map_tag_filtered_count - 1;
		}
		if (s_tb.map_tag_cursor < s_tb.map_tag_scroll) s_tb.map_tag_scroll = s_tb.map_tag_cursor;
		if (s_tb.map_tag_cursor >= s_tb.map_tag_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.map_tag_scroll = s_tb.map_tag_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		update_preview_for_current_view();
	}
	else
	{
		if (s_tb.filtered_count <= 0) return;
		if (delta == -1) s_tb.cursor = (s_tb.cursor > 0) ? (s_tb.cursor - 1) : (s_tb.filtered_count - 1);
		else if (delta == 1) s_tb.cursor = (s_tb.cursor + 1) % s_tb.filtered_count;
		else
		{
			s_tb.cursor += delta;
			if (s_tb.cursor < 0) s_tb.cursor = 0;
			if (s_tb.cursor >= s_tb.filtered_count) s_tb.cursor = s_tb.filtered_count - 1;
		}
		if (s_tb.cursor < s_tb.scroll) s_tb.scroll = s_tb.cursor;
		if (s_tb.cursor >= s_tb.scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.scroll = s_tb.cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		update_preview_for_current_view();
	}
}

void openforge_tag_browser_enter(void)
{
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	s_tb.active = 1;
	s_tb.is_main_menu = 1;
	s_tb.view = TB_VIEW_LIBRARY;
	s_tb.replace_mode = 0;
	s_tb.map_tags_loaded = 0;
	s_tb.impact_valid = 0;
	s_tb.search_query[0] = '\0';
	s_tb.search_active = 0;
	s_tb.need_rebuild = 1;
	ui_widgets_inhibit_processing(TRUE);
	tb_reset_key_state();
	snprintf(s_tb.status, sizeof(s_tb.status), "Xbox cache: %d tags (%d maps) | [/] Search | [M] Maps",
		openforge_stock_index_count(), openforge_stock_index_map_count());
	rebuild_library_filtered();
}

void openforge_tag_browser_open_modal(void)
{
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	s_tb.active = 1;
	s_tb.is_main_menu = 0;
	s_tb.view = TB_VIEW_LIBRARY;
	s_tb.replace_mode = 0;
	s_tb.map_tags_loaded = 0;
	s_tb.impact_valid = 0;
	s_tb.search_query[0] = '\0';
	s_tb.search_active = 0;
	s_tb.need_rebuild = 1;
	g_forge.active_modal = _forge_modal_tag_browser;
	tb_reset_key_state();
	snprintf(s_tb.status, sizeof(s_tb.status), "Cache: %d tags | [1] Lib  [2] Map Tags & Safe GC  [3] Maps",
		openforge_stock_index_count());
	rebuild_library_filtered();
}

void openforge_tag_browser_close(void)
{
	if (s_tb.active && s_tb.is_main_menu)
		ui_widgets_inhibit_processing(FALSE);
	s_tb.active = 0;
	s_tb.view = TB_VIEW_LIBRARY;
	s_tb.replace_mode = 0;
	s_tb.search_query[0] = '\0';
	s_tb.search_active = 0;
	openforge_map_inspect_close();
	openforge_tag_preview_clear();
	if (!s_tb.is_main_menu && g_forge.active_modal == _forge_modal_tag_browser)
		g_forge.active_modal = _forge_modal_none;
}

int openforge_tag_browser_active(void)
{
	return s_tb.active;
}

void openforge_tag_browser_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next, int tab_map,
	int enter, int rescan, int back,
	int key_maps, int key_space, int key_all, int key_index_all)
{
	int mcnt;

	if (!s_tb.active)
		return;
	if (s_tb.need_rebuild)
	{
		if (s_tb.view == TB_VIEW_MAPS) rebuild_maps_filtered();
		else if (s_tb.view == TB_VIEW_INSPECT) rebuild_inspect_filtered();
		else if (s_tb.view == TB_VIEW_MAP_TAGS) rebuild_map_tags_filtered();
		else rebuild_library_filtered();
	}

	/* ---------- VIEW 3: Loaded Map Tags & Safe Delete / Swap Manager */
	if (s_tb.view == TB_VIEW_MAP_TAGS)
	{
		if (back)
		{
			if (s_tb.search_query[0])
			{
				s_tb.search_query[0] = '\0';
				tb_rebuild_current_view();
				return;
			}
			s_tb.view = TB_VIEW_LIBRARY;
			s_tb.replace_mode = 0;
			rebuild_library_filtered();
			return;
		}
		if (tab_prev)
		{
			s_tb.map_tag_tab = (s_tb.map_tag_tab + TB_MTAB_COUNT - 1) % TB_MTAB_COUNT;
			s_tb.map_tag_cursor = 0; s_tb.map_tag_scroll = 0;
			rebuild_map_tags_filtered();
			return;
		}
		if (tab_next)
		{
			s_tb.map_tag_tab = (s_tb.map_tag_tab + 1) % TB_MTAB_COUNT;
			s_tb.map_tag_cursor = 0; s_tb.map_tag_scroll = 0;
			rebuild_map_tags_filtered();
			return;
		}
		if (rescan)
		{
			s_tb.map_tags_loaded = 0;
			s_tb.impact_valid = 0;
			openforge_tag_gc_invalidate_live_cache();
			rebuild_map_tags_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Reloaded live map tag graph (%d tags)", s_tb.map_tags_total);
			return;
		}
		if (up) tb_move_cursor_delta(-1);
		if (down) tb_move_cursor_delta(1);
		return;
	}

	/* ---------- VIEW 1: Installed Maps Browser */
	if (s_tb.view == TB_VIEW_MAPS)
	{
		if (back)
		{
			if (s_tb.search_query[0])
			{
				s_tb.search_query[0] = '\0';
				tb_rebuild_current_view();
				return;
			}
			s_tb.view = TB_VIEW_LIBRARY;
			s_tb.search_query[0] = '\0';
			s_tb.search_active = 0;
			rebuild_library_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Library: %d cached tags across %d maps",
				openforge_stock_index_count(), openforge_stock_index_map_count());
			return;
		}
		if (rescan)
		{
			int cnt = openforge_installed_maps_refresh();
			rebuild_maps_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Refreshed %d installed maps (header-peek only)", cnt);
			return;
		}
		if (key_index_all)
		{
			openforge_stock_index_scan_all_installed();
			s_tb.view = TB_VIEW_LIBRARY;
			s_tb.map_filter = 0;
			rebuild_library_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Indexed all %d installed maps (%d tags)",
				openforge_stock_index_map_count(), openforge_stock_index_count());
			return;
		}
		if (tab_prev || left)
		{
			s_tb.map_tab = (s_tb.map_tab + TB_MAPTAB_COUNT - 1) % TB_MAPTAB_COUNT;
			s_tb.map_cursor = 0; s_tb.map_scroll = 0;
			rebuild_maps_filtered();
			return;
		}
		if (tab_next || right)
		{
			s_tb.map_tab = (s_tb.map_tab + 1) % TB_MAPTAB_COUNT;
			s_tb.map_cursor = 0; s_tb.map_scroll = 0;
			rebuild_maps_filtered();
			return;
		}
		if (up && s_tb.map_filtered_count > 0)
		{
			s_tb.map_cursor = (s_tb.map_cursor > 0) ? (s_tb.map_cursor - 1) : (s_tb.map_filtered_count - 1);
			if (s_tb.map_cursor < s_tb.map_scroll) s_tb.map_scroll = s_tb.map_cursor;
			if (s_tb.map_cursor >= s_tb.map_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
				s_tb.map_scroll = s_tb.map_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		}
		if (down && s_tb.map_filtered_count > 0)
		{
			s_tb.map_cursor = (s_tb.map_cursor + 1) % s_tb.map_filtered_count;
			if (s_tb.map_cursor < s_tb.map_scroll) s_tb.map_scroll = s_tb.map_cursor;
			if (s_tb.map_cursor >= s_tb.map_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
				s_tb.map_scroll = s_tb.map_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		}
		if (enter && s_tb.map_filtered_count > 0)
		{
			struct openforge_installed_map const *m = openforge_installed_maps_get(s_tb.map_filtered[s_tb.map_cursor]);
			if (m)
			{
				if (openforge_map_inspect_open(m->file_path, m->leaf_name))
				{
					s_tb.view = TB_VIEW_INSPECT;
					s_tb.insp_tab = TB_TAB_ALL;
					s_tb.insp_cursor = 0;
					s_tb.insp_scroll = 0;
					s_tb.search_query[0] = '\0';
					s_tb.search_active = 0;
					memset(s_tb.insp_selected, 0, sizeof(s_tb.insp_selected));
					rebuild_inspect_filtered();
					snprintf(s_tb.status, sizeof(s_tb.status), "Opened %s (%d tags) - [/] Search  [SPACE] Pick  [A] All",
						m->map_name, openforge_map_inspect_count());
				}
				else
				{
					snprintf(s_tb.status, sizeof(s_tb.status), "Could not inspect tags in %s", m->leaf_name);
				}
			}
		}
		return;
	}

	/* ---------- VIEW 2: On-Demand Single-Map Inspector */
	if (s_tb.view == TB_VIEW_INSPECT)
	{
		if (back)
		{
			if (s_tb.search_query[0])
			{
				s_tb.search_query[0] = '\0';
				tb_rebuild_current_view();
				return;
			}
			openforge_map_inspect_close();
			s_tb.view = TB_VIEW_MAPS;
			s_tb.search_query[0] = '\0';
			s_tb.search_active = 0;
			openforge_tag_preview_clear();
			rebuild_maps_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Installed Maps (%d maps)", openforge_installed_maps_count());
			return;
		}
		if (tab_prev)
		{
			s_tb.insp_tab = (s_tb.insp_tab + TB_TAB_COUNT - 1) % TB_TAB_COUNT;
			s_tb.insp_cursor = 0; s_tb.insp_scroll = 0;
			rebuild_inspect_filtered();
			return;
		}
		if (tab_next)
		{
			s_tb.insp_tab = (s_tb.insp_tab + 1) % TB_TAB_COUNT;
			s_tb.insp_cursor = 0; s_tb.insp_scroll = 0;
			rebuild_inspect_filtered();
			return;
		}
		if (up && s_tb.insp_filtered_count > 0)
		{
			s_tb.insp_cursor = (s_tb.insp_cursor > 0) ? (s_tb.insp_cursor - 1) : (s_tb.insp_filtered_count - 1);
			if (s_tb.insp_cursor < s_tb.insp_scroll) s_tb.insp_scroll = s_tb.insp_cursor;
			if (s_tb.insp_cursor >= s_tb.insp_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
				s_tb.insp_scroll = s_tb.insp_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
			update_preview_for_current_view();
		}
		if (down && s_tb.insp_filtered_count > 0)
		{
			s_tb.insp_cursor = (s_tb.insp_cursor + 1) % s_tb.insp_filtered_count;
			if (s_tb.insp_cursor < s_tb.insp_scroll) s_tb.insp_scroll = s_tb.insp_cursor;
			if (s_tb.insp_cursor >= s_tb.insp_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
				s_tb.insp_scroll = s_tb.insp_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
			update_preview_for_current_view();
		}
		if (key_space && s_tb.insp_filtered_count > 0)
		{
			int raw_idx = s_tb.insp_filtered[s_tb.insp_cursor];
			if (raw_idx >= 0 && raw_idx < OPENFORGE_INSPECT_MAX_ENTRIES)
				s_tb.insp_selected[raw_idx] = !s_tb.insp_selected[raw_idx];
			if (s_tb.insp_cursor + 1 < s_tb.insp_filtered_count)
			{
				s_tb.insp_cursor++;
				if (s_tb.insp_cursor >= s_tb.insp_scroll + OF_PANEL_MAX_VISIBLE_ROWS)
					s_tb.insp_scroll = s_tb.insp_cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
				update_preview_for_current_view();
			}
			snprintf(s_tb.status, sizeof(s_tb.status), "%d tag(s) marked - press [ENTER] to import",
				count_inspected_checked());
			return;
		}
		if ((enter || key_all) && s_tb.insp_filtered_count > 0)
		{
			int *picks = (int *)malloc((size_t)OPENFORGE_INSPECT_MAX_ENTRIES * sizeof(int));
			int pick_cnt = 0;
			int total = openforge_map_inspect_count();
			int i;
			struct openforge_dedup_report rep;

			if (!picks)
				return;

			if (key_all)
			{
				for (i = 0; i < s_tb.insp_filtered_count; i++)
					picks[pick_cnt++] = s_tb.insp_filtered[i];
			}
			else
			{
				for (i = 0; i < total && i < OPENFORGE_INSPECT_MAX_ENTRIES; i++)
				{
					if (s_tb.insp_selected[i])
						picks[pick_cnt++] = i;
				}
				if (pick_cnt == 0)
					picks[pick_cnt++] = s_tb.insp_filtered[s_tb.insp_cursor];
			}

			if (openforge_stock_index_import_inspected_indices(picks, pick_cnt, &rep) > 0)
			{
				for (i = 0; i < pick_cnt; i++)
				{
					if (picks[i] >= 0 && picks[i] < OPENFORGE_INSPECT_MAX_ENTRIES)
						s_tb.insp_selected[picks[i]] = 0;
				}
				s_tb.need_rebuild = 1;
				format_import_dedup_status(pick_cnt, &rep, s_tb.status, sizeof(s_tb.status));
			}
			else
			{
				snprintf(s_tb.status, sizeof(s_tb.status), "No tags imported from %s", openforge_map_inspect_name());
			}
			free(picks);
		}
		return;
	}

	/* ---------- VIEW 0: Cached Tag Library (Xbox Default + Persisted Manual Imports) */
	if (back)
	{
		if (s_tb.search_query[0])
		{
			s_tb.search_query[0] = '\0';
			tb_rebuild_current_view();
			return;
		}
		if (s_tb.replace_mode)
		{
			s_tb.replace_mode = 0;
			s_tb.view = TB_VIEW_MAP_TAGS;
			rebuild_map_tags_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "Cancelled tag swap picker.");
			return;
		}
		openforge_tag_browser_close();
		return;
	}
	if (key_maps)
	{
		int cnt = openforge_installed_maps_refresh();
		s_tb.view = TB_VIEW_MAPS;
		s_tb.replace_mode = 0;
		s_tb.map_cursor = 0;
		s_tb.map_scroll = 0;
		s_tb.search_query[0] = '\0';
		s_tb.search_active = 0;
		openforge_tag_preview_clear();
		rebuild_maps_filtered();
		snprintf(s_tb.status, sizeof(s_tb.status), "%d installed maps found (Xbox / CE / MCC) - [/] Search  [ENTER] Open", cnt);
		return;
	}
	if (rescan)
	{
		openforge_stock_index_scan(1);
		s_tb.map_filter = 0;
		rebuild_library_filtered();
		snprintf(s_tb.status, sizeof(s_tb.status), "Xbox cache rebuilt: %d tags (%d maps, manual tags preserved)",
			openforge_stock_index_count(), openforge_stock_index_map_count());
		return;
	}
	if (tab_prev)
	{
		s_tb.tab = (s_tb.tab + TB_TAB_COUNT - 1) % TB_TAB_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_library_filtered();
		return;
	}
	if (tab_next)
	{
		s_tb.tab = (s_tb.tab + 1) % TB_TAB_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_library_filtered();
		return;
	}
	if (left || right)
	{
		s_tb.src_filter = (s_tb.src_filter + (right ? 1 : TB_SRC_COUNT - 1)) % TB_SRC_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_library_filtered();
		return;
	}
	if (tab_map)
	{
		mcnt = openforge_stock_index_map_count();
		if (mcnt > 0)
			s_tb.map_filter = (s_tb.map_filter + 1) % (mcnt + 1);
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_library_filtered();
		return;
	}
	if (up && s_tb.filtered_count > 0)
	{
		s_tb.cursor = (s_tb.cursor > 0) ? (s_tb.cursor - 1) : (s_tb.filtered_count - 1);
		if (s_tb.cursor < s_tb.scroll) s_tb.scroll = s_tb.cursor;
		if (s_tb.cursor >= s_tb.scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.scroll = s_tb.cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		update_preview_for_current_view();
	}
	if (down && s_tb.filtered_count > 0)
	{
		s_tb.cursor = (s_tb.cursor + 1) % s_tb.filtered_count;
		if (s_tb.cursor < s_tb.scroll) s_tb.scroll = s_tb.cursor;
		if (s_tb.cursor >= s_tb.scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.scroll = s_tb.cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
		update_preview_for_current_view();
	}
	if ((enter || (s_tb.replace_mode && key_space)) && s_tb.filtered_count > 0)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e && s_tb.replace_mode)
		{
			char const *new_leaf = strrchr(e->tag_path, '\\');
			new_leaf = new_leaf ? (new_leaf + 1) : e->tag_path;
			if (openforge_tag_gc_queue_swap(
					s_tb.replace_group, s_tb.replace_old_path,
					e->tag_path, e->source_file[0] ? e->source_file : NULL, 1))
			{
				snprintf(s_tb.status, sizeof(s_tb.status),
					"QUEUED SWAP -> '%s' [%s] (old auto-purged on Save/Test)",
					new_leaf, format_source_badge(e->source_format));
			}
			else
			{
				snprintf(s_tb.status, sizeof(s_tb.status), "Could not queue tag swap (limit reached)");
			}
			s_tb.replace_mode = 0;
			s_tb.view = TB_VIEW_MAP_TAGS;
			s_tb.impact_valid = 0;
			rebuild_map_tags_filtered();
			return;
		}
		if (e)
		{
			struct openforge_dedup_report rep;
			uint32_t *rel_groups = (uint32_t *)malloc(128u * sizeof(uint32_t));
			char (*rel_paths)[256] = (char (*)[256])malloc(128u * sizeof(*rel_paths));
			int rel_cnt = 0;
			int pulled_ok = 0;

			memset(&rep, 0, sizeof(rep));
			if (rel_groups && rel_paths && e->source_file[0])
			{
				rel_cnt = openforge_stock_index_find_related_in_map(
					e->source_file, e->source_format,
					e->group_tag, e->tag_path,
					rel_groups, rel_paths, 128);
			}
			if (rel_cnt > 0 && rel_groups && rel_paths)
			{
				uint32_t *batch_g = (uint32_t *)malloc((size_t)(1 + rel_cnt) * sizeof(uint32_t));
				char const **batch_p = (char const **)malloc((size_t)(1 + rel_cnt) * sizeof(char const *));
				if (batch_g && batch_p)
				{
					int ri;
					batch_g[0] = e->group_tag;
					batch_p[0] = e->tag_path;
					for (ri = 0; ri < rel_cnt; ri++)
					{
						batch_g[1 + ri] = rel_groups[ri];
						batch_p[1 + ri] = rel_paths[ri];
					}
					openforge_shared_pool_ingest_donor_tags(e->source_file, e->source_format, batch_g, batch_p, 1 + rel_cnt, NULL, &rep);
					if (forge_import_tags_batch_to_palette(batch_g, batch_p, e->source_map, e->source_file, e->source_format, 1 + rel_cnt) > 0)
						pulled_ok = 1;
				}
				free(batch_g);
				free(batch_p);
			}
			if (!pulled_ok)
			{
				rel_cnt = 0;
				openforge_shared_pool_ingest_donor_tags(e->source_file, e->source_format, &e->group_tag, &e->tag_path, 1, NULL, &rep);
				pulled_ok = forge_import_tag_to_palette(e->group_tag, e->tag_path, e->source_map, e->source_file, e->source_format);
			}
			if (pulled_ok)
			{
				char const *leaf = strrchr(e->tag_path, '\\');
				leaf = leaf ? (leaf + 1) : e->tag_path;
				if (rel_cnt > 0)
				{
					snprintf(s_tb.status, sizeof(s_tb.status), "Pulled [%s] '%s' +%d related (%lu sub, %lu stock skip)%s",
						format_source_badge(e->source_format), leaf, rel_cnt,
						(unsigned long)rep.subtags_walked, (unsigned long)rep.stock_xbox_skipped,
						e->source_format == _openforge_fmt_mcc_v13 ? " [MCC 480p]" : "");
				}
				else
				{
					snprintf(s_tb.status, sizeof(s_tb.status), "Pulled [%s] '%s' (%lu sub, %lu stock skip)%s",
						format_source_badge(e->source_format), leaf,
						(unsigned long)rep.subtags_walked, (unsigned long)rep.stock_xbox_skipped,
						e->source_format == _openforge_fmt_mcc_v13 ? " [MCC 480p]" : "");
				}
			}
			free(rel_groups);
			free(rel_paths);
		}
	}
}

void openforge_tag_browser_poll_and_dispatch(void)
{
	unsigned long now_ms = (unsigned long)GetTickCount();
	int c_up, c_dn, c_lt, c_rt, c_pgup, c_pgdn;
	int c_q, c_e, c_tab, c_ret, c_f5, c_esc, c_bk;
	int c_m, c_spc, c_a, c_i, c_slash, c_f;
	int c_del, c_r, c_1, c_2, c_3;
	int fire_up = 0, fire_dn = 0;

	if (!s_tb.active)
		return;

	c_up    = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
	c_dn    = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
	c_lt    = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
	c_rt    = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
	c_pgup  = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
	c_pgdn  = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
	c_q     = (GetAsyncKeyState('Q') & 0x8000) != 0;
	c_e     = (GetAsyncKeyState('E') & 0x8000) != 0;
	c_tab   = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
	c_ret   = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
	c_f5    = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
	c_esc   = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
	c_bk    = (GetAsyncKeyState(VK_BACK) & 0x8000) != 0;
	c_m     = (GetAsyncKeyState('M') & 0x8000) != 0;
	c_spc   = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
	c_a     = (GetAsyncKeyState('A') & 0x8000) != 0;
	c_i     = (GetAsyncKeyState('I') & 0x8000) != 0;
	c_slash = (GetAsyncKeyState(VK_OEM_2) & 0x8000) != 0;
	c_f     = (GetAsyncKeyState('F') & 0x8000) != 0;
	c_del   = (GetAsyncKeyState(VK_DELETE) & 0x8000) != 0;
	c_r     = (GetAsyncKeyState('R') & 0x8000) != 0;
	c_1     = (GetAsyncKeyState('1') & 0x8000) != 0;
	c_2     = (GetAsyncKeyState('2') & 0x8000) != 0;
	c_3     = (GetAsyncKeyState('3') & 0x8000) != 0;

	/* Hold auto-repeat for UP / DOWN so long lists scroll smoothly */
	if (c_up)
	{
		if (!s_tb_prev_up)
		{
			fire_up = 1;
			s_tb_hold_up_ms = now_ms + 250u;
		}
		else if (now_ms >= s_tb_hold_up_ms)
		{
			fire_up = 1;
			s_tb_hold_up_ms = now_ms + 42u;
		}
	}
	if (c_dn)
	{
		if (!s_tb_prev_dn)
		{
			fire_dn = 1;
			s_tb_hold_dn_ms = now_ms + 250u;
		}
		else if (now_ms >= s_tb_hold_dn_ms)
		{
			fire_dn = 1;
			s_tb_hold_dn_ms = now_ms + 42u;
		}
	}

	if (c_pgup && !s_tb_prev_pgup) tb_move_cursor_delta(-10);
	if (c_pgdn && !s_tb_prev_pgdn) tb_move_cursor_delta(10);

	if (s_tb.search_active)
	{
		int vk, shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
		size_t qlen = strlen(s_tb.search_query);
		int changed = 0;

		if (c_esc && !s_tb_prev_esc)
		{
			s_tb.search_query[0] = '\0';
			s_tb.search_active = 0;
			tb_rebuild_current_view();
		}
		else if (c_ret && !s_tb_prev_ret)
		{
			s_tb.search_active = 0;
		}
		else
		{
			if (c_bk && !s_tb_prev_bk && qlen > 0)
			{
				s_tb.search_query[--qlen] = '\0';
				changed = 1;
			}
			for (vk = 'A'; vk <= 'Z'; vk++)
			{
				int down_now = (GetAsyncKeyState(vk) & 0x8000) != 0;
				if (down_now && !s_tb_prev_char_keys[vk] && qlen + 1 < sizeof(s_tb.search_query))
				{
					s_tb.search_query[qlen++] = (char)('a' + (vk - 'A'));
					s_tb.search_query[qlen] = '\0';
					changed = 1;
				}
				s_tb_prev_char_keys[vk] = down_now ? 1u : 0u;
			}
			for (vk = '0'; vk <= '9'; vk++)
			{
				int down_now = (GetAsyncKeyState(vk) & 0x8000) != 0;
				if (down_now && !s_tb_prev_char_keys[vk] && qlen + 1 < sizeof(s_tb.search_query))
				{
					s_tb.search_query[qlen++] = (char)vk;
					s_tb.search_query[qlen] = '\0';
					changed = 1;
				}
				s_tb_prev_char_keys[vk] = down_now ? 1u : 0u;
			}
			{
				static struct { int vk; char ch; char shift_ch; } const s_extra[] = {
					{ VK_OEM_MINUS, '-', '_' },
					{ VK_OEM_5, '\\', '\\' },
					{ VK_SPACE, ' ', ' ' },
					{ VK_OEM_PERIOD, '.', '.' }
				};
				int ei;
				for (ei = 0; ei < (int)(sizeof(s_extra) / sizeof(s_extra[0])); ei++)
				{
					int evk = s_extra[ei].vk & 0x7F;
					int down_now = (GetAsyncKeyState(s_extra[ei].vk) & 0x8000) != 0;
					if (down_now && !s_tb_prev_char_keys[evk] && qlen + 1 < sizeof(s_tb.search_query))
					{
						s_tb.search_query[qlen++] = shift ? s_extra[ei].shift_ch : s_extra[ei].ch;
						s_tb.search_query[qlen] = '\0';
						changed = 1;
					}
					s_tb_prev_char_keys[evk] = down_now ? 1u : 0u;
				}
			}
			if (changed)
				tb_rebuild_current_view();
		}
		if (fire_up) tb_move_cursor_delta(-1);
		if (fire_dn) tb_move_cursor_delta(1);
	}
	else if ((c_slash && !s_tb_prev_slash) || (c_f && !s_tb_prev_f))
	{
		int vk;
		s_tb.search_active = 1;
		for (vk = 0; vk < 128; vk++)
			s_tb_prev_char_keys[vk] = ((GetAsyncKeyState(vk) & 0x8000) != 0) ? 1u : 0u;
	}
	else
	{
		int handled_view_hotkey = 0;
		if (c_1 && !s_tb_prev_1)
		{
			s_tb.view = TB_VIEW_LIBRARY;
			s_tb.replace_mode = 0;
			s_tb.search_query[0] = '\0';
			rebuild_library_filtered();
			handled_view_hotkey = 1;
		}
		else if (c_2 && !s_tb_prev_2 && !s_tb.is_main_menu)
		{
			s_tb.view = TB_VIEW_MAP_TAGS;
			s_tb.replace_mode = 0;
			s_tb.search_query[0] = '\0';
			s_tb.impact_valid = 0;
			rebuild_map_tags_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status),
				"MAP TAGS: [DEL] Safe Delete + 3-Tier GC  [R] Replace/Swap  [Q/E] Filter");
			handled_view_hotkey = 1;
		}
		else if (c_3 && !s_tb_prev_3)
		{
			int cnt = openforge_installed_maps_refresh();
			s_tb.view = TB_VIEW_MAPS;
			s_tb.replace_mode = 0;
			s_tb.search_query[0] = '\0';
			openforge_tag_preview_clear();
			rebuild_maps_filtered();
			snprintf(s_tb.status, sizeof(s_tb.status), "%d installed maps found - [/] Search  [ENTER] Open", cnt);
			handled_view_hotkey = 1;
		}
		else if (s_tb.view == TB_VIEW_MAP_TAGS && s_tb.map_tag_filtered_count > 0 &&
			s_tb.map_tag_cursor >= 0 && s_tb.map_tag_cursor < s_tb.map_tag_filtered_count)
		{
			struct openforge_live_map_tag const *mt = &s_tb.map_tags[s_tb.map_tag_filtered[s_tb.map_tag_cursor]];
			if (c_del && !s_tb_prev_del)
			{
				if (openforge_tag_gc_is_deleted(mt->group_tag, mt->tag_path))
				{
					openforge_tag_gc_unqueue_target(mt->group_tag, mt->tag_path);
					snprintf(s_tb.status, sizeof(s_tb.status), "Unqueued delete: %s", mt->tag_path);
				}
				else if (openforge_tag_gc_queue_delete(mt->group_tag, mt->tag_path))
				{
					snprintf(s_tb.status, sizeof(s_tb.status), "QUEUED DELETE + 3-TIER GC: %s (bakes on Save/Test)", mt->tag_path);
				}
				else
				{
					snprintf(s_tb.status, sizeof(s_tb.status), "Delete queue full (%d max)", OPENFORGE_TAG_GC_MAX_PENDING);
				}
				s_tb.impact_valid = 0;
				refresh_selected_map_tag_impact();
				handled_view_hotkey = 1;
			}
			else if (c_r && !s_tb_prev_r)
			{
				s_tb.replace_mode = 1;
				s_tb.replace_group = mt->group_tag;
				snprintf(s_tb.replace_old_path, sizeof(s_tb.replace_old_path), "%s", mt->tag_path);
				s_tb.view = TB_VIEW_LIBRARY;
				s_tb.search_query[0] = '\0';
				s_tb.cursor = 0; s_tb.scroll = 0;
				rebuild_library_filtered();
				snprintf(s_tb.status, sizeof(s_tb.status),
					"SWAP PICKER: Pick replacement for '%s' -> [ENTER] Swap", mt->tag_path);
				handled_view_hotkey = 1;
			}
		}

		if (!handled_view_hotkey)
		{
			openforge_tag_browser_input(
				fire_up, fire_dn,
				c_lt && !s_tb_prev_lt, c_rt && !s_tb_prev_rt,
				c_q && !s_tb_prev_q, c_e && !s_tb_prev_e,
				c_tab && !s_tb_prev_tab, c_ret && !s_tb_prev_ret,
				c_f5 && !s_tb_prev_f5, (c_esc && !s_tb_prev_esc) || (c_bk && !s_tb_prev_bk),
				c_m && !s_tb_prev_m, c_spc && !s_tb_prev_spc,
				c_a && !s_tb_prev_a, c_i && !s_tb_prev_i);
		}
	}

	s_tb_prev_up = c_up; s_tb_prev_dn = c_dn;
	s_tb_prev_lt = c_lt; s_tb_prev_rt = c_rt;
	s_tb_prev_pgup = c_pgup; s_tb_prev_pgdn = c_pgdn;
	s_tb_prev_q = c_q; s_tb_prev_e = c_e; s_tb_prev_tab = c_tab; s_tb_prev_ret = c_ret;
	s_tb_prev_f5 = c_f5; s_tb_prev_esc = c_esc; s_tb_prev_bk = c_bk;
	s_tb_prev_m = c_m; s_tb_prev_spc = c_spc; s_tb_prev_a = c_a; s_tb_prev_i = c_i;
	s_tb_prev_slash = c_slash; s_tb_prev_f = c_f;
	s_tb_prev_del = c_del; s_tb_prev_r = c_r;
	s_tb_prev_1 = c_1; s_tb_prev_2 = c_2; s_tb_prev_3 = c_3;
}

void openforge_tag_browser_update(float dt)
{
	(void)dt;
	if (!s_tb.active || !s_tb.is_main_menu)
		return;
	openforge_tag_browser_poll_and_dispatch();
}

static void draw_preview_pane(struct of_panel_layout const *lay, long font_index, struct openforge_stock_entry const *e)
{
	struct bitmap_data *pv_bmp;
	char trunc[128];

	openforge_ui_draw_panel_box(
		lay->preview_rect.x0, lay->preview_rect.y0,
		(short)(lay->preview_rect.x1 - lay->preview_rect.x0),
		(short)(lay->preview_rect.y1 - lay->preview_rect.y0));

	pv_bmp = openforge_tag_preview_picture();
	if (pv_bmp)
	{
		openforge_ui_draw_bitmap_rect(
			pv_bmp,
			lay->preview_img_rect.x0, lay->preview_img_rect.y0,
			lay->preview_img_rect.x1, lay->preview_img_rect.y1,
			0xFFFFFFFFu);
	}

	if (s_tb.view == TB_VIEW_MAP_TAGS && s_tb.map_tag_filtered_count > 0 &&
		s_tb.map_tag_cursor >= 0 && s_tb.map_tag_cursor < s_tb.map_tag_filtered_count)
	{
		struct openforge_live_map_tag const *mt = &s_tb.map_tags[s_tb.map_tag_filtered[s_tb.map_tag_cursor]];
		char gtxt[5], line1[96], line2[96], line3[96], line4[96];
		char const *leaf = strrchr(mt->tag_path, '\\');
		short ty = (short)(lay->preview_img_rect.y1 + 4);
		int pw = (int)(lay->preview_rect.x1 - lay->preview_rect.x0) - 12;
		leaf = leaf ? (leaf + 1) : mt->tag_path;

		snprintf(line1, sizeof(line1), "[%s] %s", format_tag_group(mt->group_tag, gtxt), leaf);
		of_panel_truncate_text(line1, pw, 0, trunc, sizeof(trunc));
		if (ty + 13 <= lay->preview_rect.y1 - 4)
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 13), 2, trunc, 0xFFFFFFFFu);

		ty += 13;
		if (s_tb.impact_valid && s_tb.impact.valid)
		{
			double total_mb = (double)(s_tb.impact.reclaim_raw_bytes +
				s_tb.impact.reclaim_tag_bytes + s_tb.impact.reclaim_model_bytes) / (1024.0 * 1024.0);
			snprintf(line2, sizeof(line2), "EXCL:%d (M:%d B:%d S:%d) KEEP:%d",
				s_tb.impact.total_exclusive_tags, s_tb.impact.count_mod2,
				s_tb.impact.count_bitm, s_tb.impact.count_snd, s_tb.impact.shared_tags_kept);
			snprintf(line3, sizeof(line3), "GC RECLAIM: %.2f MB (T1+2+3)", total_mb);
			if (s_tb.impact.script_warning_count > 0)
				snprintf(line4, sizeof(line4), "WARN: %d HS script refs!", s_tb.impact.script_warning_count);
			else
				snprintf(line4, sizeof(line4), "MODE: 68B 'wind' (IDs Safe)");
		}
		else
		{
			snprintf(line2, sizeof(line2), "EXCL: (protected / root tag)");
			snprintf(line3, sizeof(line3), "RECLAIM: 0.00 MB");
			snprintf(line4, sizeof(line4), "SAFE GC: Cannot delete root");
		}
		of_panel_truncate_text(line2, pw, 0, trunc, sizeof(trunc));
		if (ty + 13 <= lay->preview_rect.y1 - 4)
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 13), 2, trunc, 0xFF9AC8FFu);
		ty += 13;
		of_panel_truncate_text(line3, pw, 0, trunc, sizeof(trunc));
		if (ty + 13 <= lay->preview_rect.y1 - 4)
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 13), 2, trunc, 0xFF64FF9Au);
		ty += 13;
		of_panel_truncate_text(line4, pw, 0, trunc, sizeof(trunc));
		if (ty + 13 <= lay->preview_rect.y1 - 4)
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 13), 2, trunc,
				(s_tb.impact_valid && s_tb.impact.script_warning_count > 0) ? 0xFFFFB84Du : 0xFF8AA8C8u);
	}
	else if (e)
	{
		char gtxt[5], line1[96], line2[96];
		short ty = (short)(lay->preview_img_rect.y1 + 6);
		int pw = (int)(lay->preview_rect.x1 - lay->preview_rect.x0) - 12;
		snprintf(line1, sizeof(line1), "[%s] %s", format_tag_group(e->group_tag, gtxt), e->source_map);
		of_panel_truncate_text(line1, pw, 0, trunc, sizeof(trunc));
		openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
			(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFFFFFFFFu);

		ty += 16;
		snprintf(line2, sizeof(line2), "%s", e->tag_path);
		of_panel_truncate_text(line2, pw, 0, trunc, sizeof(trunc));
		openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
			(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF9AC8FFu);

		ty += 16;
		if (openforge_tag_preview_is_loading())
		{
			of_panel_truncate_text("Loading 3D preview...", pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFFFFD060u);
		}
		else if (e->source_format == _openforge_fmt_mcc_v13)
		{
			of_panel_truncate_text("MCC 480p HUD Fix: ACTIVE", pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF64FF9Au);
		}
		else
		{
			of_panel_truncate_text(openforge_tag_preview_kind_label(),
				pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF8AA8C8u);
		}
	}
}

static void draw_search_or_subbar(
	struct of_panel_layout const *lay,
	long font_index,
	char const *default_subbar,
	int match_count)
{
	char txt[160], trunc[160];
	uint32_t col = 0xFFB8E2FFu;

	if (s_tb.search_active)
	{
		snprintf(txt, sizeof(txt), "SEARCH: %s_   |   %d matches   |   [ENTER] Done   [ESC] Clear",
			s_tb.search_query, match_count);
		col = 0xFFFFE066u;
	}
	else if (s_tb.search_query[0])
	{
		snprintf(txt, sizeof(txt), "Filter: \"%s\" (%d hits)   |   [/] Edit Search   [ESC] Clear Filter",
			s_tb.search_query, match_count);
		col = 0xFF64FF9Au;
	}
	else
	{
		snprintf(txt, sizeof(txt), "%s", default_subbar ? default_subbar : "");
	}
	of_panel_truncate_text(txt, (int)(lay->subbar_rect.x1 - lay->subbar_rect.x0), 0, trunc, sizeof(trunc));
	openforge_ui_draw_str_box(0, font_index,
		lay->subbar_rect.x0, lay->subbar_rect.y0, lay->subbar_rect.x1, lay->subbar_rect.y1,
		0, trunc, col);
}

void openforge_tag_browser_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	struct openforge_stock_map_info const *mf;
	char hdr_title[96], hdr_right[64], subbar_txt[160], trunc[128];
	int vis;

	if (!s_tb.active)
		return;
	if (s_tb.need_rebuild)
	{
		if (s_tb.view == TB_VIEW_MAPS) rebuild_maps_filtered();
		else if (s_tb.view == TB_VIEW_INSPECT) rebuild_inspect_filtered();
		else if (s_tb.view == TB_VIEW_MAP_TAGS) rebuild_map_tags_filtered();
		else rebuild_library_filtered();
	}

	/* ---------- Draw VIEW 3: Loaded Map Tags & Safe Delete / Swap Manager */
	if (s_tb.view == TB_VIEW_MAP_TAGS)
	{
		char b_txt[160];
		double used_mb = 0.0, lim_mb = 23.0;
		of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
			OF_PANEL_CENTER_BROWSER, TB_MTAB_COUNT, 1, 1, &lay);

		snprintf(hdr_right, sizeof(hdr_right), "%d/%d",
			s_tb.map_tag_filtered_count, s_tb.map_tags_total);
		of_panel_draw_frame(&lay, font_index,
			"MAP TAGS & SAFE GC MANAGER", hdr_right,
			s_mtab_names, s_tb.map_tag_tab, s_tb.status,
			"[Q/E] Cat  [DEL] Queue Delete+GC  [R] Swap Tag  [1] Lib  [3] Maps  [ESC] Back");

		if (s_tb.budget_valid && s_tb.budget_limit > 0)
		{
			used_mb = (double)(s_tb.budget_used + s_tb.budget_bsp) / (1024.0 * 1024.0);
			lim_mb = (double)s_tb.budget_limit / (1024.0 * 1024.0);
		}
		snprintf(b_txt, sizeof(b_txt),
			"TAG BUDGET: %.1f/%.1f MB | LIVE:%d QUEUED:%d | [1] Lib  [2] Map  [3] Maps",
			used_mb, lim_mb, s_tb.budget_live_tags, openforge_tag_gc_op_count());
		draw_search_or_subbar(&lay, font_index, b_txt, s_tb.map_tag_filtered_count);

		if (s_tb.map_tag_scroll > s_tb.map_tag_cursor) s_tb.map_tag_scroll = s_tb.map_tag_cursor;
		if (s_tb.map_tag_cursor >= s_tb.map_tag_scroll + lay.max_visible_rows)
			s_tb.map_tag_scroll = s_tb.map_tag_cursor - lay.max_visible_rows + 1;
		if (s_tb.map_tag_scroll < 0) s_tb.map_tag_scroll = 0;

		for (vis = 0; vis < lay.max_visible_rows; vis++)
		{
			int row = s_tb.map_tag_scroll + vis;
			struct openforge_live_map_tag const *mt;
			char const *leaf;
			char const *swap_to;
			int is_del;
			char gtxt[5], val[64];
			uint32_t col;
			if (row >= s_tb.map_tag_filtered_count) break;
			mt = &s_tb.map_tags[s_tb.map_tag_filtered[row]];
			leaf = strrchr(mt->tag_path, '\\');
			leaf = leaf ? (leaf + 1) : mt->tag_path;
			is_del = openforge_tag_gc_is_deleted(mt->group_tag, mt->tag_path);
			swap_to = openforge_tag_gc_swap_target(mt->group_tag, mt->tag_path);
			format_tag_group(mt->group_tag, gtxt);
			if (is_del)
				snprintf(val, sizeof(val), "[DEL QUEUED] %s", gtxt);
			else if (swap_to)
			{
				char const *sl = strrchr(swap_to, '\\');
				snprintf(val, sizeof(val), "[SWAP->%s]", sl ? (sl + 1) : swap_to);
			}
			else
				snprintf(val, sizeof(val), "[%s] LIVE", gtxt);

			col = (row == s_tb.map_tag_cursor) ? 0xFFFFFFFFu :
				(is_del ? 0xFFFF6E6Eu : (swap_to ? 0xFFFFD060u : 0xFFD8E6F8u));
			of_panel_draw_row(&lay, font_index, vis, row == s_tb.map_tag_cursor, leaf, val, col);
		}
		of_panel_draw_scrollbar(&lay, s_tb.map_tag_filtered_count, s_tb.map_tag_scroll);
		draw_preview_pane(&lay, font_index, NULL);
		return;
	}

	/* ---------- Draw VIEW 1: Installed Maps Browser */
	if (s_tb.view == TB_VIEW_MAPS)
	{
		of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
			OF_PANEL_CENTER_BROWSER, TB_MAPTAB_COUNT, 0, 1, &lay);

		snprintf(hdr_right, sizeof(hdr_right), "%d/%d",
			s_tb.map_filtered_count, openforge_installed_maps_count());
		of_panel_draw_frame(&lay, font_index,
			"INSTALLED MAPS (ON-DEMAND)", hdr_right,
			s_maptab_names, s_tb.map_tab, s_tb.status,
			"[Q/E] Filter  [/] Search  [PGUP/DN] Jump  [ENTER] Open Map  [I] Index All  [ESC] Back");

		draw_search_or_subbar(&lay, font_index,
			"Select any map to inspect right now  |  Press [/] or [F] to search maps",
			s_tb.map_filtered_count);

		if (s_tb.map_scroll > s_tb.map_cursor) s_tb.map_scroll = s_tb.map_cursor;
		if (s_tb.map_cursor >= s_tb.map_scroll + lay.max_visible_rows)
			s_tb.map_scroll = s_tb.map_cursor - lay.max_visible_rows + 1;
		if (s_tb.map_scroll < 0) s_tb.map_scroll = 0;

		for (vis = 0; vis < lay.max_visible_rows; vis++)
		{
			int row = s_tb.map_scroll + vis;
			struct openforge_installed_map const *m;
			char lbl[96], val[64];
			char const *badge = "XBOX";
			unsigned long mb;
			uint32_t col;
			if (row >= s_tb.map_filtered_count) break;
			m = openforge_installed_maps_get(s_tb.map_filtered[row]);
			if (!m) continue;
			if (m->source_kind == _openforge_src_ce_pc) badge = "CE";
			else if (m->source_kind == _openforge_src_mcc) badge = "MCC";
			else if (m->source_kind == _openforge_src_workshop) badge = "SHOP";
			mb = (unsigned long)((m->file_size + (512u * 1024u)) / (1024u * 1024u));
			snprintf(lbl, sizeof(lbl), "%s (%s)", m->map_name, m->leaf_name);
			snprintf(val, sizeof(val), "[%s] %lu MB%s",
				badge, mb > 0 ? mb : 1ul, m->is_indexed ? " [CACHED]" : "");
			col = (row == s_tb.map_cursor) ? 0xFFFFFFFFu :
				(m->is_indexed ? 0xFF64FF9Au : (m->format_version == _openforge_fmt_mcc_v13 ? 0xFF8EE8FFu : 0xFFD8E6F8u));
			of_panel_draw_row(&lay, font_index, vis, row == s_tb.map_cursor, lbl, val, col);
		}
		of_panel_draw_scrollbar(&lay, s_tb.map_filtered_count, s_tb.map_scroll);
		return;
	}

	/* ---------- Draw VIEW 2: On-Demand Single-Map Inspector */
	if (s_tb.view == TB_VIEW_INSPECT)
	{
		struct openforge_stock_entry const *cur_e = NULL;
		int sel_cnt = count_inspected_checked();
		of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
			OF_PANEL_CENTER_BROWSER, TB_TAB_COUNT, 1, 1, &lay);

		snprintf(hdr_title, sizeof(hdr_title), "MAP: %s [%s]",
			openforge_map_inspect_name(), format_source_badge(openforge_map_inspect_format()));
		snprintf(hdr_right, sizeof(hdr_right), "%d Sel / %d",
			sel_cnt, s_tb.insp_filtered_count);
		of_panel_draw_frame(&lay, font_index,
			hdr_title, hdr_right,
			s_tab_names, s_tb.insp_tab, s_tb.status,
			"[SPACE] Pick  [ENTER] Import  [A] All  [/] Search  [PGUP/DN] Jump  [ESC] Back");

		snprintf(subbar_txt, sizeof(subbar_txt),
			"Inspector  |  [SPACE] mark [x]  |  [/] Search tags  |  Stock Xbox shared auto-deduped");
		draw_search_or_subbar(&lay, font_index, subbar_txt, s_tb.insp_filtered_count);

		if (s_tb.insp_scroll > s_tb.insp_cursor) s_tb.insp_scroll = s_tb.insp_cursor;
		if (s_tb.insp_cursor >= s_tb.insp_scroll + lay.max_visible_rows)
			s_tb.insp_scroll = s_tb.insp_cursor - lay.max_visible_rows + 1;
		if (s_tb.insp_scroll < 0) s_tb.insp_scroll = 0;

		for (vis = 0; vis < lay.max_visible_rows; vis++)
		{
			int row = s_tb.insp_scroll + vis;
			int raw_idx;
			struct openforge_stock_entry const *e;
			char const *leaf;
			char gtxt[5], lbl[128], val[64];
			int checked, is_cached, is_xbox;
			uint32_t col;
			if (row >= s_tb.insp_filtered_count) break;
			raw_idx = s_tb.insp_filtered[row];
			e = openforge_map_inspect_get(raw_idx);
			if (!e) continue;
			checked = (raw_idx >= 0 && raw_idx < OPENFORGE_INSPECT_MAX_ENTRIES) ? s_tb.insp_selected[raw_idx] : 0;
			is_cached = openforge_stock_index_has_entry_in_cache(e->group_tag, e->tag_path, e->source_format, e->source_file);
			is_xbox = (!is_cached && e->source_format != _openforge_fmt_xbox_v5 &&
				openforge_stock_index_has_stock_xbox(e->group_tag, e->tag_path));
			leaf = strrchr(e->tag_path, '\\');
			leaf = leaf ? (leaf + 1) : e->tag_path;
			snprintf(lbl, sizeof(lbl), "[%c] %s", checked ? 'x' : ' ', leaf);
			if (is_cached)
				snprintf(val, sizeof(val), "[CACHED] %s", format_tag_group(e->group_tag, gtxt));
			else if (is_xbox)
				snprintf(val, sizeof(val), "[XBOX] %s", format_tag_group(e->group_tag, gtxt));
			else
				snprintf(val, sizeof(val), "[%s] %s", format_source_badge(e->source_format), format_tag_group(e->group_tag, gtxt));
			col = (row == s_tb.insp_cursor) ? 0xFFFFFFFFu :
				(checked ? 0xFF64FF9Au :
				(is_cached ? 0xFF64FF9Au :
				(is_xbox ? 0xFF7AD4FFu :
				(e->source_format == _openforge_fmt_mcc_v13 ? 0xFF8EE8FFu : 0xFFD8E6F8u))));
			of_panel_draw_row(&lay, font_index, vis, row == s_tb.insp_cursor, lbl, val, col);
		}
		of_panel_draw_scrollbar(&lay, s_tb.insp_filtered_count, s_tb.insp_scroll);

		if (s_tb.insp_filtered_count > 0 && s_tb.insp_cursor >= 0 && s_tb.insp_cursor < s_tb.insp_filtered_count)
			cur_e = openforge_map_inspect_get(s_tb.insp_filtered[s_tb.insp_cursor]);
		draw_preview_pane(&lay, font_index, cur_e);
		return;
	}

	/* ---------- Draw VIEW 0: Cached Tag Library (Xbox Default + Manual Imports) */
	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_CENTER_BROWSER, TB_TAB_COUNT, 1, 1, &lay);

	snprintf(hdr_right, sizeof(hdr_right), "%d/%d",
		s_tb.filtered_count, openforge_stock_index_count());
	of_panel_draw_frame(&lay, font_index,
		s_tb.replace_mode ? "SWAP PICKER (CHOOSE REPLACEMENT)" : "TAG LIBRARY (XBOX + IMPORTED)",
		hdr_right,
		s_tab_names, s_tb.tab, s_tb.status,
		s_tb.replace_mode
			? "[ENTER/SPACE] Select Swap Target  [/] Search  [ESC] Cancel Swap"
			: (s_tb.is_main_menu
				? "[Q/E] Tab  [/] Search  [PGUP/DN] Jump  [3] Maps  [ENTER] Pull  [ESC] Close"
				: "[Q/E] Tab  [/] Search  [2] Map Tags  [3] Maps  [ENTER] Pull  [ESC] Close"));

	mf = (s_tb.map_filter > 0) ? openforge_stock_index_map_get(s_tb.map_filter - 1) : NULL;
	if (s_tb.replace_mode)
		snprintf(subbar_txt, sizeof(subbar_txt), "REPLACING: %s  |  [/] Search replacement  |  [ENTER] Confirm Swap", s_tb.replace_old_path);
	else
		snprintf(subbar_txt, sizeof(subbar_txt), "Source: <%s>  |  Map: <%s>  |  [1] Lib%s  [3] Maps",
			s_src_names[s_tb.src_filter], mf ? mf->map_name : "All Maps", s_tb.is_main_menu ? "" : "  [2] Map Tags");
	draw_search_or_subbar(&lay, font_index, subbar_txt, s_tb.filtered_count);

	if (s_tb.scroll > s_tb.cursor) s_tb.scroll = s_tb.cursor;
	if (s_tb.cursor >= s_tb.scroll + lay.max_visible_rows)
		s_tb.scroll = s_tb.cursor - lay.max_visible_rows + 1;
	if (s_tb.scroll < 0) s_tb.scroll = 0;

	for (vis = 0; vis < lay.max_visible_rows; vis++)
	{
		int row = s_tb.scroll + vis;
		struct openforge_stock_entry const *e;
		char const *leaf;
		char gtxt[5], val[64];
		uint32_t col;
		if (row >= s_tb.filtered_count) break;
		e = openforge_stock_index_get(s_tb.filtered[row]);
		if (!e) continue;
		leaf = strrchr(e->tag_path, '\\');
		leaf = leaf ? (leaf + 1) : e->tag_path;
		snprintf(val, sizeof(val), "[%s] %s (%s)",
			format_source_badge(e->source_format), format_tag_group(e->group_tag, gtxt), e->source_map);
		col = (row == s_tb.cursor) ? 0xFFFFFFFFu :
			(e->source_format == _openforge_fmt_mcc_v13 ? 0xFF8EE8FFu :
			((e->flags & OFSI_ENTRY_FLAG_MANUAL) ? 0xFF64FF9Au : 0xFFD8E6F8u));
		of_panel_draw_row(&lay, font_index, vis, row == s_tb.cursor, leaf, val, col);
	}
	of_panel_draw_scrollbar(&lay, s_tb.filtered_count, s_tb.scroll);

	{
		struct openforge_stock_entry const *cur_e = NULL;
		if (s_tb.filtered_count > 0 && s_tb.cursor >= 0 && s_tb.cursor < s_tb.filtered_count)
			cur_e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		draw_preview_pane(&lay, font_index, cur_e);
	}
}
