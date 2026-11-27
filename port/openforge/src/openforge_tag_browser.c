/*
 * OPENFORGE_TAG_BROWSER.C
 *
 * Cross-Map Tag Browser & Live 3D Preview Panel (OF_PANEL_CENTER_BROWSER).
 */

#include "cseries.h"
#include "math/real_math.h"
#include "interface/hud_draw.h"
#include "openforge_engine.h"
#include "openforge_stock_index.h"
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
	TB_SRC_ALL = 0,
	TB_SRC_XBOX,
	TB_SRC_CE_PC,
	TB_SRC_MCC,
	TB_SRC_COUNT
};

static char const *const s_tab_names[TB_TAB_COUNT] = {
	"All", "Scen", "Vehi", "Weap", "Bipd", "Devc", "FX/Snd"
};

static char const *const s_src_names[TB_SRC_COUNT] = {
	"All Sources", "Xbox v5", "Custom CE", "MCC v13"
};

static struct
{
	int active;
	int is_main_menu;
	int tab;
	int src_filter;
	int map_filter; /* 0 = All Maps, 1..map_count = specific map */
	int cursor;
	int scroll;
	int filtered[OPENFORGE_STOCK_MAX_ENTRIES];
	int filtered_count;
	int need_rebuild;
	char status[128];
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

static void rebuild_filtered(void)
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

	if (s_tb.filtered_count > 0)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e) openforge_tag_preview_select(e->group_tag, e->tag_path, e->source_file, e->source_format);
	}
	else
	{
		openforge_tag_preview_clear();
	}
}

void openforge_tag_browser_enter(void)
{
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	s_tb.active = 1;
	s_tb.is_main_menu = 1;
	s_tb.need_rebuild = 1;
	ui_widgets_inhibit_processing(TRUE);
	snprintf(s_tb.status, sizeof(s_tb.status), "%d tags across %d maps ready",
		openforge_stock_index_count(), openforge_stock_index_map_count());
	rebuild_filtered();
}

void openforge_tag_browser_open_modal(void)
{
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	s_tb.active = 1;
	s_tb.is_main_menu = 0;
	s_tb.need_rebuild = 1;
	g_forge.active_modal = _forge_modal_tag_browser;
	snprintf(s_tb.status, sizeof(s_tb.status), "%d tags indexed (Enter pulls into palette)",
		openforge_stock_index_count());
	rebuild_filtered();
}

void openforge_tag_browser_close(void)
{
	if (s_tb.active && s_tb.is_main_menu)
		ui_widgets_inhibit_processing(FALSE);
	s_tb.active = 0;
	openforge_tag_preview_clear();
	if (!s_tb.is_main_menu && g_forge.active_modal == _forge_modal_tag_browser)
		g_forge.active_modal = _forge_modal_none;
}

int openforge_tag_browser_active(void)
{
	return s_tb.active;
}

void openforge_tag_browser_input(int up, int down, int left, int right, int tab_prev, int tab_next, int tab_map, int enter, int rescan, int back)
{
	int mcnt;

	if (!s_tb.active)
		return;
	if (s_tb.need_rebuild)
		rebuild_filtered();

	if (back)
	{
		openforge_tag_browser_close();
		return;
	}
	if (rescan)
	{
		openforge_stock_index_scan(1);
		s_tb.map_filter = 0;
		rebuild_filtered();
		snprintf(s_tb.status, sizeof(s_tb.status), "Rebuilt cache: %d tags across %d maps",
			openforge_stock_index_count(), openforge_stock_index_map_count());
		return;
	}
	if (tab_prev)
	{
		s_tb.tab = (s_tb.tab + TB_TAB_COUNT - 1) % TB_TAB_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_filtered();
		return;
	}
	if (tab_next)
	{
		s_tb.tab = (s_tb.tab + 1) % TB_TAB_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_filtered();
		return;
	}
	if (left || right)
	{
		s_tb.src_filter = (s_tb.src_filter + (right ? 1 : TB_SRC_COUNT - 1)) % TB_SRC_COUNT;
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_filtered();
		return;
	}
	if (tab_map)
	{
		mcnt = openforge_stock_index_map_count();
		if (mcnt > 0)
			s_tb.map_filter = (s_tb.map_filter + 1) % (mcnt + 1);
		s_tb.cursor = 0; s_tb.scroll = 0;
		rebuild_filtered();
		return;
	}
	if (up && s_tb.filtered_count > 0)
	{
		s_tb.cursor = (s_tb.cursor > 0) ? (s_tb.cursor - 1) : (s_tb.filtered_count - 1);
		if (s_tb.cursor < s_tb.scroll) s_tb.scroll = s_tb.cursor;
		if (s_tb.cursor >= s_tb.scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.scroll = s_tb.cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
	}
	if (down && s_tb.filtered_count > 0)
	{
		s_tb.cursor = (s_tb.cursor + 1) % s_tb.filtered_count;
		if (s_tb.cursor < s_tb.scroll) s_tb.scroll = s_tb.cursor;
		if (s_tb.cursor >= s_tb.scroll + OF_PANEL_MAX_VISIBLE_ROWS)
			s_tb.scroll = s_tb.cursor - OF_PANEL_MAX_VISIBLE_ROWS + 1;
	}
	if ((up || down) && s_tb.filtered_count > 0)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e) openforge_tag_preview_select(e->group_tag, e->tag_path, e->source_file, e->source_format);
	}
	if (enter && s_tb.filtered_count > 0)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e)
		{
			if (forge_import_tag_to_palette(e->group_tag, e->tag_path, e->source_map, e->source_file, e->source_format))
			{
				char const *leaf = strrchr(e->tag_path, '\\');
				leaf = leaf ? (leaf + 1) : e->tag_path;
				snprintf(s_tb.status, sizeof(s_tb.status), "Pulled [%s] '%s' into Palette%s!",
					format_source_badge(e->source_format), leaf,
					e->source_format == _openforge_fmt_mcc_v13 ? " (MCC 480p Fix Ready)" : "");
			}
		}
	}
}

void openforge_tag_browser_update(float dt)
{
	static int p_up, p_dn, p_lt, p_rt, p_q, p_e, p_tab, p_ret, p_f5, p_esc, p_bk;
	int c_up, c_dn, c_lt, c_rt, c_q, c_e, c_tab, c_ret, c_f5, c_esc, c_bk;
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

	openforge_tag_browser_input(
		c_up && !p_up, c_dn && !p_dn,
		c_lt && !p_lt, c_rt && !p_rt,
		c_q && !p_q, c_e && !p_e,
		c_tab && !p_tab, c_ret && !p_ret,
		c_f5 && !p_f5, (c_esc && !p_esc) || (c_bk && !p_bk));

	p_up = c_up; p_dn = c_dn; p_lt = c_lt; p_rt = c_rt;
	p_q = c_q; p_e = c_e; p_tab = c_tab; p_ret = c_ret;
	p_f5 = c_f5; p_esc = c_esc; p_bk = c_bk;
}

void openforge_tag_browser_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	struct openforge_stock_map_info const *mf;
	char hdr_right[64], subbar_txt[160], trunc[128];
	struct bitmap_data *pv_bmp;
	int vis, i;

	if (!s_tb.active)
		return;
	if (s_tb.need_rebuild)
		rebuild_filtered();

	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_CENTER_BROWSER, TB_TAB_COUNT, 1, 1, &lay);

	snprintf(hdr_right, sizeof(hdr_right), "%d/%d",
		s_tb.filtered_count, openforge_stock_index_count());
	of_panel_draw_frame(&lay, font_index,
		"CROSS-MAP TAG BROWSER", hdr_right,
		s_tab_names, s_tb.tab, s_tb.status,
		"[Q/E] Tab  [L/R] Source  [TAB] Map  [ENTER] Pull Tag  [F5] Rescan  [ESC] Close");

	/* Sub-bar: Source filter + Map filter */
	mf = (s_tb.map_filter > 0) ? openforge_stock_index_map_get(s_tb.map_filter - 1) : NULL;
	snprintf(subbar_txt, sizeof(subbar_txt), "Source: <%s>   |   Map: <%s>",
		s_src_names[s_tb.src_filter], mf ? mf->map_name : "All Maps");
	of_panel_truncate_text(subbar_txt, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
	openforge_ui_draw_str_box(0, font_index,
		lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
		0, trunc, 0xFFB8E2FFu);

	/* Left list rows (max 10 visible) */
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
			(e->source_format == _openforge_fmt_mcc_v13 ? 0xFF8EE8FFu : 0xFFD8E6F8u);
		of_panel_draw_row(&lay, font_index, vis, row == s_tb.cursor, leaf, val, col);
	}
	of_panel_draw_scrollbar(&lay, s_tb.filtered_count, s_tb.scroll);

	/* Right 3D software preview box */
	openforge_ui_draw_panel_box(
		lay.preview_rect.x0, lay.preview_rect.y0,
		(short)(lay.preview_rect.x1 - lay.preview_rect.x0),
		(short)(lay.preview_rect.y1 - lay.preview_rect.y0));

	pv_bmp = openforge_tag_preview_picture();
	if (pv_bmp)
	{
		point2d pt;
		real img_w = (real)(lay.preview_img_rect.x1 - lay.preview_img_rect.x0);
		real sc = img_w / (real)OF_TAG_PREVIEW_SIZE;
		pt.x = lay.preview_img_rect.x0;
		pt.y = lay.preview_img_rect.y0;
		orig_hud_draw_bitmap_direct(pv_bmp, 0, &pt, NULL, sc, 0.0f, 0xFFFFFFFFu, TRUE);
	}

	if (s_tb.filtered_count > 0 && s_tb.cursor >= 0 && s_tb.cursor < s_tb.filtered_count)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(s_tb.filtered[s_tb.cursor]);
		if (e)
		{
			char gtxt[5], line1[96], line2[96];
			short ty = (short)(lay.preview_img_rect.y1 + 6);
			int pw = (int)(lay.preview_rect.x1 - lay.preview_rect.x0) - 12;
			snprintf(line1, sizeof(line1), "[%s] %s", format_tag_group(e->group_tag, gtxt), e->source_map);
			of_panel_truncate_text(line1, pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay.preview_rect.x0 + 6), ty,
				(short)(lay.preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFFFFFFFFu);

			ty += 16;
			snprintf(line2, sizeof(line2), "%s", e->tag_path);
			of_panel_truncate_text(line2, pw, 0, trunc, sizeof(trunc));
			openforge_ui_draw_str_box(0, font_index, (short)(lay.preview_rect.x0 + 6), ty,
				(short)(lay.preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF9AC8FFu);

			ty += 16;
			if (e->source_format == _openforge_fmt_mcc_v13)
			{
				of_panel_truncate_text("MCC 480p HUD Fix: ACTIVE", pw, 0, trunc, sizeof(trunc));
				openforge_ui_draw_str_box(0, font_index, (short)(lay.preview_rect.x0 + 6), ty,
					(short)(lay.preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF64FF9Au);
			}
			else
			{
				of_panel_truncate_text(openforge_tag_preview_has_model() ? "3D Mesh Preview" : "Tag Descriptor",
					pw, 0, trunc, sizeof(trunc));
				openforge_ui_draw_str_box(0, font_index, (short)(lay.preview_rect.x0 + 6), ty,
					(short)(lay.preview_rect.x1 - 6), (short)(ty + 16), 2, trunc, 0xFF8AA8C8u);
			}
		}
	}
}
