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
#include "openforge_tag_browser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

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
	TB_VIEW_INSPECT = 2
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

static char const *const s_maptab_names[TB_MAPTAB_COUNT] = {
	"All Maps", "Xbox v5", "Custom CE", "MCC / Shop"
};

static char const *const s_src_names[TB_SRC_COUNT] = {
	"All Sources", "Xbox v5", "Custom CE", "MCC v13"
};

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

	int need_rebuild;
	char status[160];
} s_tb = { 0 };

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

static void update_preview_for_current_view(void)
{
	struct openforge_stock_entry const *e = NULL;
	if (s_tb.view == TB_VIEW_LIBRARY && s_tb.filtered_count > 0 && s_tb.cursor < s_tb.filtered_count)
		e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
	else if (s_tb.view == TB_VIEW_INSPECT && s_tb.insp_filtered_count > 0 && s_tb.insp_cursor < s_tb.insp_filtered_count)
		e = openforge_map_inspect_get(s_tb.insp_filtered[s_tb.insp_cursor]);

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
		if (!e) continue;
		if (!entry_matches_tab(e->group_tag, s_tb.tab)) continue;
		if (s_tb.src_filter == TB_SRC_XBOX && e->source_format != _openforge_fmt_xbox_v5) continue;
		if (s_tb.src_filter == TB_SRC_CE_PC && e->source_format != _openforge_fmt_ce_v609 && e->source_format != _openforge_fmt_pc_retail) continue;
		if (s_tb.src_filter == TB_SRC_MCC && e->source_format != _openforge_fmt_mcc_v13) continue;
		if (mf && _stricmp(e->source_file, mf->file_path) != 0) continue;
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
		if (!e) continue;
		if (!entry_matches_tab(e->group_tag, s_tb.insp_tab)) continue;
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
	snprintf(out, cap, "Imported %d tag%s (%lu sub-tags, %lu Xbox skipped, %lu dedup)",
		imported, imported == 1 ? "" : "s",
		(unsigned long)rep->subtags_walked,
		(unsigned long)rep->stock_xbox_skipped,
		(unsigned long)rep->pool_dedup_hits);
}

void openforge_tag_browser_enter(void)
{
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	s_tb.active = 1;
	s_tb.is_main_menu = 1;
	s_tb.view = TB_VIEW_LIBRARY;
	s_tb.need_rebuild = 1;
	ui_widgets_inhibit_processing(TRUE);
	snprintf(s_tb.status, sizeof(s_tb.status), "Xbox cache: %d tags (%d maps) | Press [M] to browse all maps",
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
	s_tb.need_rebuild = 1;
	g_forge.active_modal = _forge_modal_tag_browser;
	snprintf(s_tb.status, sizeof(s_tb.status), "Xbox cache ready (%d tags) | [M] Browse CE/MCC Maps",
		openforge_stock_index_count());
	rebuild_library_filtered();
}

void openforge_tag_browser_close(void)
{
	if (s_tb.active && s_tb.is_main_menu)
		ui_widgets_inhibit_processing(FALSE);
	s_tb.active = 0;
	s_tb.view = TB_VIEW_LIBRARY;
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
		else rebuild_library_filtered();
	}

	/* ---------- VIEW 1: Installed Maps Browser */
	if (s_tb.view == TB_VIEW_MAPS)
	{
		if (back)
		{
			s_tb.view = TB_VIEW_LIBRARY;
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
					memset(s_tb.insp_selected, 0, sizeof(s_tb.insp_selected));
					rebuild_inspect_filtered();
					snprintf(s_tb.status, sizeof(s_tb.status), "Opened %s (%d indexable tags) - [SPACE] pick, [A] all",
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
			openforge_map_inspect_close();
			s_tb.view = TB_VIEW_MAPS;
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
		openforge_tag_browser_close();
		return;
	}
	if (key_maps)
	{
		int cnt = openforge_installed_maps_refresh();
		s_tb.view = TB_VIEW_MAPS;
		s_tb.map_cursor = 0;
		s_tb.map_scroll = 0;
		openforge_tag_preview_clear();
		rebuild_maps_filtered();
		snprintf(s_tb.status, sizeof(s_tb.status), "%d installed maps found (Xbox / CE / MCC) - [ENTER] to inspect one", cnt);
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
	if (enter && s_tb.filtered_count > 0)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e)
		{
			struct openforge_dedup_report rep;
			openforge_shared_pool_ingest_donor_tags(e->source_file, e->source_format, &e->group_tag, &e->tag_path, 1, NULL, &rep);
			if (forge_import_tag_to_palette(e->group_tag, e->tag_path, e->source_map, e->source_file, e->source_format))
			{
				char const *leaf = strrchr(e->tag_path, '\\');
				leaf = leaf ? (leaf + 1) : e->tag_path;
				snprintf(s_tb.status, sizeof(s_tb.status), "Pulled [%s] '%s' (%lu sub, %lu stock skip)%s",
					format_source_badge(e->source_format), leaf,
					(unsigned long)rep.subtags_walked, (unsigned long)rep.stock_xbox_skipped,
					e->source_format == _openforge_fmt_mcc_v13 ? " [MCC 480p]" : "");
			}
		}
	}
}

void openforge_tag_browser_update(float dt)
{
	static int p_up, p_dn, p_lt, p_rt, p_q, p_e, p_tab, p_ret, p_f5, p_esc, p_bk;
	static int p_m, p_spc, p_a, p_i;
	int c_up, c_dn, c_lt, c_rt, c_q, c_e, c_tab, c_ret, c_f5, c_esc, c_bk;
	int c_m, c_spc, c_a, c_i;
	(void)dt;
	if (!s_tb.active || !s_tb.is_main_menu)
		return;
	c_up  = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
	c_dn  = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
	c_lt  = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
	c_rt  = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
	c_q   = (GetAsyncKeyState('Q') & 0x8000) != 0;
	c_e   = (GetAsyncKeyState('E') & 0x8000) != 0;
	c_tab = (GetAsyncKeyState(VK_TAB) & 0x8000) != 0;
	c_ret = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
	c_f5  = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
	c_esc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
	c_bk  = (GetAsyncKeyState(VK_BACK) & 0x8000) != 0;
	c_m   = (GetAsyncKeyState('M') & 0x8000) != 0;
	c_spc = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
	c_a   = (GetAsyncKeyState('A') & 0x8000) != 0;
	c_i   = (GetAsyncKeyState('I') & 0x8000) != 0;

	openforge_tag_browser_input(
		c_up && !p_up, c_dn && !p_dn,
		c_lt && !p_lt, c_rt && !p_rt,
		c_q && !p_q, c_e && !p_e,
		c_tab && !p_tab, c_ret && !p_ret,
		c_f5 && !p_f5, (c_esc && !p_esc) || (c_bk && !p_bk),
		c_m && !p_m, c_spc && !p_spc,
		c_a && !p_a, c_i && !p_i);

	p_up = c_up; p_dn = c_dn; p_lt = c_lt; p_rt = c_rt;
	p_q = c_q; p_e = c_e; p_tab = c_tab; p_ret = c_ret;
	p_f5 = c_f5; p_esc = c_esc; p_bk = c_bk;
	p_m = c_m; p_spc = c_spc; p_a = c_a; p_i = c_i;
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
		point2d pt;
		real img_w = (real)(lay->preview_img_rect.x1 - lay->preview_img_rect.x0);
		real sc = img_w / (real)OF_TAG_PREVIEW_SIZE;
		pt.x = lay->preview_img_rect.x0;
		pt.y = lay->preview_img_rect.y0;
		orig_hud_draw_bitmap_direct(pv_bmp, 0, &pt, NULL, sc, 0.0f, 0xFFFFFFFFu, TRUE);
	}

	if (e)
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
		if (e->source_format == _openforge_fmt_mcc_v13)
		{
			of_panel_truncate_text("MCC 480p HUD Fix: ACTIVE", pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF64FF9Au);
		}
		else
		{
			of_panel_truncate_text(openforge_tag_preview_has_model() ? "3D Mesh Preview" : "Tag Descriptor",
				pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay->preview_rect.x0 + 6), ty,
				(short)(lay->preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF8AA8C8u);
		}
	}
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
		else rebuild_library_filtered();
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
			"[Q/E] Filter  [ENTER] Open Map  [I] Index All  [ESC] Back");

		of_panel_truncate_text("Select any map to open right now (Xbox default cache stays tiny & fast)",
			(int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
		openforge_ui_draw_str_box(0, font_index,
			lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
			0, trunc, 0xFFB8E2FFu);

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
			"[SPACE] Select  [ENTER] Import  [A] All  [Q/E] Tab  [ESC] Back");

		snprintf(subbar_txt, sizeof(subbar_txt),
			"Inspector  |  [SPACE] mark [x]  |  Stock Xbox shared tags auto-deduped");
		of_panel_truncate_text(subbar_txt, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
		openforge_ui_draw_str_box(0, font_index,
			lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
			0, trunc, 0xFFB8E2FFu);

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
			int checked;
			uint32_t col;
			if (row >= s_tb.insp_filtered_count) break;
			raw_idx = s_tb.insp_filtered[row];
			e = openforge_map_inspect_get(raw_idx);
			if (!e) continue;
			checked = (raw_idx >= 0 && raw_idx < OPENFORGE_INSPECT_MAX_ENTRIES) ? s_tb.insp_selected[raw_idx] : 0;
			leaf = strrchr(e->tag_path, '\\');
			leaf = leaf ? (leaf + 1) : e->tag_path;
			snprintf(lbl, sizeof(lbl), "[%c] %s", checked ? 'x' : ' ', leaf);
			snprintf(val, sizeof(val), "[%s] %s",
				format_source_badge(e->source_format), format_tag_group(e->group_tag, gtxt));
			col = (row == s_tb.insp_cursor) ? 0xFFFFFFFFu :
				(checked ? 0xFF64FF9Au : (e->source_format == _openforge_fmt_mcc_v13 ? 0xFF8EE8FFu : 0xFFD8E6F8u));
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
		"TAG LIBRARY (XBOX + IMPORTED)", hdr_right,
		s_tab_names, s_tb.tab, s_tb.status,
		"[Q/E] Tab  [M] Maps  [ENTER] Pull  [F5] Xbox Cache  [ESC] Close");

	mf = (s_tb.map_filter > 0) ? openforge_stock_index_map_get(s_tb.map_filter - 1) : NULL;
	snprintf(subbar_txt, sizeof(subbar_txt), "Source: <%s>  |  Map: <%s>  |  [M] Installed Maps",
		s_src_names[s_tb.src_filter], mf ? mf->map_name : "All Maps");
	of_panel_truncate_text(subbar_txt, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
	openforge_ui_draw_str_box(0, font_index,
		lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
		0, trunc, 0xFFB8E2FFu);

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
