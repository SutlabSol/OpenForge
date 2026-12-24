/*
 * OPENFORGE_UI_PANELS.C
 *
 * Resolution-safe tabbed UI panel layout & clearance verification engine.
 */

#include "cseries.h"
#include "openforge_ui_panels.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern short openforge_ui_measure_str_px(int large, long font, char const *ascii);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);

static int p_clamp(int v, int lo, int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

void of_panel_compute_layout(
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	enum of_panel_style style,
	int tab_count,
	int has_preview,
	int has_subbar,
	struct of_panel_layout *out)
{
	int win_w = (int)win_x1 - (int)win_x0;
	int win_h = (int)win_y1 - (int)win_y0;
	int px0, py0, px1, py1, pw, ph;
	int pad_x = 12;
	int banner_h = 24;
	int top_banner_y0 = (int)win_y0 + 8;
	int header_h = 24;
	int tab_h = (tab_count > 1) ? 22 : 0;
	int subbar_h = has_subbar ? 22 : 0;
	int status_h = 18;
	int footer_h = 20;
	int header_y0;
	int tab_gap = 4;
	int row_cap = (style == OF_PANEL_LEFT_COMPACT) ? OF_PANEL_COMPACT_MAX_VISIBLE_ROWS : OF_PANEL_MAX_VISIBLE_ROWS;
	int y_cur;
	int i;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (win_w < 320) win_w = 320;
	if (win_h < 240) win_h = 240;

	out->style = style;
	out->tab_count = p_clamp(tab_count, 0, OF_PANEL_MAX_TABS);
	out->has_preview = has_preview ? 1 : 0;
	out->has_subbar = has_subbar ? 1 : 0;

	/* Reserve top-left Campaign Sandbox banner pill strictly above y0+40 */
	out->banner_rect.x0 = (short)(win_x0 + 12);
	out->banner_rect.y0 = (short)top_banner_y0;
	out->banner_rect.x1 = (short)(win_x0 + p_clamp(win_w - 24, 240, 440));
	out->banner_rect.y1 = (short)(top_banner_y0 + banner_h);

	if (style == OF_PANEL_LEFT_COMPACT)
	{
		if (win_w >= 1200 && win_h >= 800)
		{
			pad_x = 16;
			header_h = 27;
			tab_h = (tab_count > 1) ? 28 : 0;
			subbar_h = has_subbar ? 26 : 0;
			status_h = 24;
			footer_h = 26;
			tab_gap = 4;
			px0 = (int)win_x0 + 32;
			pw = (tab_count >= 8)
				? p_clamp((win_w * 45) / 100, 920, 1060)
				: p_clamp((win_w * 37) / 100, 760, 860);
			if (pw > win_w - 48)
				pw = win_w - 48;
			py0 = (int)win_y0 + 120;
			ph = 582;
			py1 = py0 + ph;
			if (py1 > (int)win_y1 - 36)
			{
				py1 = (int)win_y1 - 36;
				ph = py1 - py0;
			}
			px1 = px0 + pw;
		}
		else
		{
			px0 = (int)win_x0 + 10;
			pw = (win_w <= 720) ? (win_w - 20) : p_clamp((win_w * 42) / 100, 520, 760);
			px1 = px0 + pw;
			py0 = (int)win_y0 + 40;
			py1 = (int)win_y1 - 14;
			if (py1 - py0 > 582)
				py1 = py0 + 582;
			ph = py1 - py0;
		}
	}
	else if (style == OF_PANEL_LEFT_INSPECTOR)
	{
		if (win_w <= 720)
		{
			px0 = (int)win_x0 + 10;
			pw = win_w - 20;
		}
		else
		{
			px0 = (int)win_x0 + 14;
			pw = p_clamp((win_w * 40) / 100, 340, 500);
		}
		px1 = px0 + pw;
		/* Strictly >= 8px below banner bottom (win_y0+32) -> start at win_y0+40 */
		py0 = (int)win_y0 + 40;
		py1 = (int)win_y1 - 14;
		if (py1 - py0 > 460 && win_h > 640)
			py1 = py0 + 440;
		ph = py1 - py0;
	}
	else if (style == OF_PANEL_CENTER_BROWSER)
	{
		pw = p_clamp((win_w * 82) / 100, 580, 900);
		if (pw > win_w - 24)
			pw = win_w - 24;
		ph = p_clamp((win_h * 82) / 100, 400, 620);
		if (ph > win_h - 24)
			ph = win_h - 24;
		px0 = (int)win_x0 + (win_w - pw) / 2;
		py0 = (int)win_y0 + (win_h - ph) / 2;
		if (py0 < (int)win_y0 + 12) py0 = (int)win_y0 + 12;
		px1 = px0 + pw;
		py1 = py0 + ph;
	}
	else /* OF_PANEL_BOTTOM_TIMELINE */
	{
		pw = win_w - 28;
		if (pw > 1080)
		{
			px0 = (int)win_x0 + (win_w - 1080) / 2;
			pw = 1080;
		}
		else
		{
			px0 = (int)win_x0 + 14;
		}
		ph = p_clamp((win_h * 30) / 100, 164, 210);
		if (ph > win_h - 80)
			ph = win_h - 80;
		px1 = px0 + pw;
		py1 = (int)win_y1 - 12;
		py0 = py1 - ph;
	}

	out->panel_rect.x0 = (short)px0;
	out->panel_rect.y0 = (short)py0;
	out->panel_rect.x1 = (short)px1;
	out->panel_rect.y1 = (short)py1;

	header_y0 = (style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? (py0 + 2) : (py0 + 6);
	y_cur = header_y0;
	out->header_rect.x0 = (short)(px0 + pad_x);
	out->header_rect.y0 = (short)y_cur;
	out->header_rect.x1 = (short)(px1 - pad_x);
	out->header_rect.y1 = (short)(y_cur + header_h);
	y_cur += header_h + ((style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 8 : 4);

	if (out->tab_count > 1)
	{
		int avail_w = pw - pad_x * 2;
		int gap = tab_gap;
		int tab_w = (avail_w - gap * (out->tab_count - 1)) / out->tab_count;
		if (tab_w < 36)
		{
			gap = 2;
			tab_w = (avail_w - gap * (out->tab_count - 1)) / out->tab_count;
		}
		for (i = 0; i < out->tab_count; i++)
		{
			int tx0 = px0 + pad_x + i * (tab_w + gap);
			int tx1 = (i + 1 == out->tab_count) ? (px1 - pad_x) : (tx0 + tab_w);
			out->tab_rects[i].x0 = (short)tx0;
			out->tab_rects[i].y0 = (short)y_cur;
			out->tab_rects[i].x1 = (short)tx1;
			out->tab_rects[i].y1 = (short)(y_cur + tab_h);
		}
		y_cur += tab_h + ((style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 7 : 4);
	}

	if (out->has_subbar)
	{
		out->subbar_rect.x0 = (short)(px0 + pad_x);
		out->subbar_rect.y0 = (short)y_cur;
		out->subbar_rect.x1 = (short)(px1 - pad_x);
		out->subbar_rect.y1 = (short)(y_cur + subbar_h);
		y_cur += subbar_h + ((style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 6 : 4);
	}

	out->divider_y = (short)y_cur;
	y_cur += (style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 8 : 6;

	/* Reserve footer & status cleanly inside bottom slice border */
	out->footer_rect.x0 = (short)(px0 + pad_x);
	out->footer_rect.y1 = (short)(py1 - ((style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 18 : 16));
	out->footer_rect.y0 = (short)(out->footer_rect.y1 - footer_h);
	out->footer_rect.x1 = (short)(px1 - pad_x);

	out->status_rect.x0 = (short)(px0 + pad_x);
	out->status_rect.y1 = (short)(out->footer_rect.y0 - 4);
	out->status_rect.y0 = (short)(out->status_rect.y1 - status_h);
	out->status_rect.x1 = (short)(px1 - pad_x);

	out->body_rect.x0 = (short)(px0 + pad_x);
	out->body_rect.y0 = (short)y_cur;
	out->body_rect.x1 = (short)(px1 - pad_x);
	out->body_rect.y1 = (short)(out->status_rect.y0 - ((style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800) ? 8 : 4));
	if (out->body_rect.y1 < out->body_rect.y0 + 32)
		out->body_rect.y1 = (short)(out->body_rect.y0 + 32);

	if (out->has_preview)
	{
		int body_w = (int)out->body_rect.x1 - (int)out->body_rect.x0;
		int prev_w = p_clamp((body_w * 34) / 100, 152, 224);
		int gutter = 10;
		int img_sz;

		out->preview_rect.x1 = out->body_rect.x1;
		out->preview_rect.x0 = (short)(out->body_rect.x1 - prev_w);
		out->preview_rect.y0 = out->body_rect.y0;
		out->preview_rect.y1 = out->body_rect.y1;

		out->list_rect.x0 = out->body_rect.x0;
		out->list_rect.y0 = out->body_rect.y0;
		out->list_rect.x1 = (short)(out->preview_rect.x0 - gutter);
		out->list_rect.y1 = out->body_rect.y1;

		img_sz = p_clamp(prev_w - 24, 96, 136);
		if (img_sz > ((int)out->preview_rect.y1 - (int)out->preview_rect.y0) - 76)
			img_sz = p_clamp(((int)out->preview_rect.y1 - (int)out->preview_rect.y0) - 76, 64, 136);
		out->preview_img_rect.x0 = (short)(out->preview_rect.x0 + (prev_w - img_sz) / 2);
		out->preview_img_rect.y0 = (short)(out->preview_rect.y0 + 6);
		out->preview_img_rect.x1 = (short)(out->preview_img_rect.x0 + img_sz);
		out->preview_img_rect.y1 = (short)(out->preview_img_rect.y0 + img_sz);
	}
	else
	{
		out->list_rect = out->body_rect;
	}

	out->scrollbar_rect.x1 = out->list_rect.x1;
	out->scrollbar_rect.x0 = (short)(out->list_rect.x1 - 6);
	out->scrollbar_rect.y0 = out->list_rect.y0;
	out->scrollbar_rect.y1 = out->list_rect.y1;

	{
		int is_compact_hi = (style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800);
		int list_inner_x0 = (int)out->list_rect.x0 + (is_compact_hi ? 14 : 8);
		int list_inner_x1 = (int)out->scrollbar_rect.x0 - (is_compact_hi ? 14 : 6);
		int list_inner_w = list_inner_x1 - list_inner_x0;
		int lbl_w = (list_inner_w * (is_compact_hi ? 54 : 56)) / 100;
		if (lbl_w < 80) lbl_w = 80;
		out->label_x0 = (short)list_inner_x0;
		out->label_x1 = (short)(list_inner_x0 + lbl_w);
		out->value_x0 = (short)(out->label_x1 + (is_compact_hi ? 12 : 10));
		out->value_x1 = (short)list_inner_x1;
	}

	if (style == OF_PANEL_LEFT_COMPACT && win_w >= 1200 && win_h >= 800)
		out->row_height = 30;
	else
		out->row_height = (win_h <= 520) ? 22 : 24;
	{
		int body_h = (int)out->list_rect.y1 - (int)out->list_rect.y0;
		out->max_visible_rows = p_clamp(body_h / (int)out->row_height, 3, row_cap);
	}
}

void of_panel_truncate_text(
	char const *src,
	int max_px,
	int large_font,
	char *dst,
	size_t dst_cap)
{
	int char_px = large_font ? 8 : 7;
	size_t max_chars;
	size_t slen;

	if (!dst || dst_cap == 0)
		return;
	if (!src || max_px <= 0)
	{
		dst[0] = '\0';
		return;
	}

	slen = strlen(src);
	max_chars = (size_t)(max_px / char_px);
	if (max_chars == 0)
	{
		dst[0] = '\0';
		return;
	}

	if (slen <= max_chars)
	{
		size_t copy_n = slen < (dst_cap - 1) ? slen : (dst_cap - 1);
		if (dst != src)
			memmove(dst, src, copy_n);
		dst[copy_n] = '\0';
		return;
	}

	if (max_chars <= 3 || dst_cap <= 4)
	{
		size_t copy_n = slen < (dst_cap - 1) ? slen : (dst_cap - 1);
		if (copy_n > max_chars) copy_n = max_chars;
		memmove(dst, src, copy_n);
		dst[copy_n] = '\0';
		return;
	}

	{
		size_t keep = max_chars - 3;
		if (keep + 4 > dst_cap)
			keep = dst_cap - 4;
		if (dst != src)
			memmove(dst, src, keep);
		memcpy(dst + keep, "...", 4);
	}
}

void of_panel_fit_text(
	char const *src,
	int max_px,
	int large_font,
	long font_index,
	char *dst,
	size_t dst_cap)
{
	size_t len;

	if (!dst || dst_cap == 0)
		return;
	dst[0] = '\0';
	if (!src || max_px <= 0)
		return;

	snprintf(dst, dst_cap, "%s", src);
	if ((int)openforge_ui_measure_str_px(large_font, font_index, dst) <= max_px)
		return;

	len = strlen(dst);
	if (len <= 3 || dst_cap <= 4)
	{
		of_panel_truncate_text(src, max_px, large_font, dst, dst_cap);
		return;
	}

	while (len > 1)
	{
		len--;
		while (len > 1 && dst[len - 1] == ' ')
			len--;
		if (len + 4 > dst_cap)
			continue;
		dst[len] = '.';
		dst[len + 1] = '.';
		dst[len + 2] = '.';
		dst[len + 3] = '\0';
		if ((int)openforge_ui_measure_str_px(large_font, font_index, dst) <= max_px)
			return;
	}
	dst[0] = '\0';
}

static int rect_valid(struct of_rect const *r, short wx0, short wy0, short wx1, short wy1)
{
	return r->x0 >= wx0 && r->y0 >= wy0 && r->x1 <= wx1 && r->y1 <= wy1 && r->x0 < r->x1 && r->y0 < r->y1;
}

int of_panel_verify_layout(
	struct of_panel_layout const *lay,
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	char *err,
	size_t err_cap)
{
	int i;

#define OF_PANEL_ERR(...) do { if (err && err_cap > 0) snprintf(err, err_cap, __VA_ARGS__); } while (0)

	if (err && err_cap > 0) err[0] = '\0';
	if (!lay)
	{
		OF_PANEL_ERR("null layout");
		return 0;
	}
	if (!rect_valid(&lay->panel_rect, win_x0, win_y0, win_x1, win_y1))
	{
		OF_PANEL_ERR("panel_rect (%d,%d,%d,%d) out of window (%d,%d,%d,%d)",
			lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1,
			win_x0, win_y0, win_x1, win_y1);
		return 0;
	}
	if (!rect_valid(&lay->header_rect, lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1))
	{
		OF_PANEL_ERR("header_rect out of panel");
		return 0;
	}
	if (lay->tab_count > 1)
	{
		for (i = 0; i < lay->tab_count; i++)
		{
			if (!rect_valid(&lay->tab_rects[i], lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1))
			{
				OF_PANEL_ERR("tab_rect[%d] out of bounds", i);
				return 0;
			}
			if (lay->tab_rects[i].y0 < lay->header_rect.y1)
			{
				OF_PANEL_ERR("tab_rect[%d] overlaps header", i);
				return 0;
			}
			if (i + 1 < lay->tab_count && lay->tab_rects[i].x1 + 2 > lay->tab_rects[i + 1].x0)
			{
				OF_PANEL_ERR("tab_rect[%d] collides with tab[%d]", i, i + 1);
				return 0;
			}
		}
	}
	if (lay->has_subbar)
	{
		if (!rect_valid(&lay->subbar_rect, lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1))
		{
			OF_PANEL_ERR("subbar_rect out of panel");
			return 0;
		}
		if (lay->tab_count > 1 && lay->subbar_rect.y0 < lay->tab_rects[0].y1)
		{
			OF_PANEL_ERR("subbar_rect overlaps tabs");
			return 0;
		}
	}
	if (!rect_valid(&lay->body_rect, lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1) ||
		!rect_valid(&lay->status_rect, lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1) ||
		!rect_valid(&lay->footer_rect, lay->panel_rect.x0, lay->panel_rect.y0, lay->panel_rect.x1, lay->panel_rect.y1))
	{
		OF_PANEL_ERR("body/status/footer rect out of panel");
		return 0;
	}
	if (lay->body_rect.y0 <= lay->divider_y ||
		lay->status_rect.y0 < lay->body_rect.y1 ||
		lay->footer_rect.y0 < lay->status_rect.y1)
	{
		OF_PANEL_ERR("vertical band overlap between body(%d..%d) status(%d..%d) footer(%d..%d)",
			lay->body_rect.y0, lay->body_rect.y1,
			lay->status_rect.y0, lay->status_rect.y1,
			lay->footer_rect.y0, lay->footer_rect.y1);
		return 0;
	}
	if (lay->has_preview)
	{
		if (lay->list_rect.x1 + 8 > lay->preview_rect.x0)
		{
			OF_PANEL_ERR("list_rect collides with preview_rect");
			return 0;
		}
		if (!rect_valid(&lay->preview_img_rect, lay->preview_rect.x0, lay->preview_rect.y0, lay->preview_rect.x1, lay->preview_rect.y1))
		{
			OF_PANEL_ERR("preview_img_rect out of preview_rect");
			return 0;
		}
	}
	if (lay->label_x1 + 8 > lay->value_x0 || lay->value_x1 >= lay->scrollbar_rect.x0)
	{
		OF_PANEL_ERR("label/value/scrollbar column overlap (%d..%d | %d..%d | sb=%d)",
			lay->label_x0, lay->label_x1, lay->value_x0, lay->value_x1, lay->scrollbar_rect.x0);
		return 0;
	}
	{
		int max_cap = (lay->style == OF_PANEL_LEFT_COMPACT) ? OF_PANEL_COMPACT_MAX_VISIBLE_ROWS : OF_PANEL_MAX_VISIBLE_ROWS;
		if (lay->max_visible_rows < 3 || lay->max_visible_rows > max_cap)
		{
			OF_PANEL_ERR("max_visible_rows %d outside [3..%d]", lay->max_visible_rows, max_cap);
			return 0;
		}
	}
	if ((lay->style == OF_PANEL_LEFT_INSPECTOR || lay->style == OF_PANEL_LEFT_COMPACT) &&
		lay->panel_rect.y0 < lay->banner_rect.y1 + 6)
	{
		OF_PANEL_ERR("left inspector y0 (%d) overlaps top-left banner y1 (%d)",
			lay->panel_rect.y0, lay->banner_rect.y1);
		return 0;
	}
#undef OF_PANEL_ERR
	return 1;
}

void of_panel_draw_frame(
	struct of_panel_layout const *lay,
	long font_index,
	char const *title,
	char const *header_right,
	char const *const *tab_names,
	int active_tab,
	char const *status_line,
	char const *footer_hint)
{
	char tbuf[128];
	int i;

	if (!lay)
		return;
	openforge_ui_draw_panel_box(
		lay->panel_rect.x0,
		lay->panel_rect.y0,
		(short)(lay->panel_rect.x1 - lay->panel_rect.x0),
		(short)(lay->panel_rect.y1 - lay->panel_rect.y0));

	if (title && title[0])
	{
		int right_reserve = 8;
		int hdr_w;
		if (header_right && header_right[0])
		{
			int measured_rw = (int)openforge_ui_measure_str_px(0, font_index, header_right) + 20;
			right_reserve = p_clamp(measured_rw, 96, 180);
		}
		hdr_w = (int)lay->header_rect.x1 - (int)lay->header_rect.x0 - right_reserve;
		if (hdr_w < 80) hdr_w = 80;
		of_panel_fit_text(title, hdr_w, 1, font_index, tbuf, sizeof(tbuf));
		openforge_ui_draw_str_box_vcenter(1, font_index, lay->header_rect.x0, lay->header_rect.y0,
			(short)(lay->header_rect.x0 + hdr_w), lay->header_rect.y1, 0, tbuf, 0xFFFFFFFFu);
	}
	if (header_right && header_right[0])
	{
		int right_reserve = p_clamp((int)openforge_ui_measure_str_px(0, font_index, header_right) + 20, 96, 180);
		of_panel_fit_text(header_right, right_reserve - 6, 0, font_index, tbuf, sizeof(tbuf));
		openforge_ui_draw_str_box_vcenter(0, font_index, (short)(lay->header_rect.x1 - right_reserve), lay->header_rect.y0,
			lay->header_rect.x1, lay->header_rect.y1, 1, tbuf, 0xFF6EC6FFu);
	}

	if (tab_names && lay->tab_count > 1)
	{
		for (i = 0; i < lay->tab_count; i++)
		{
			struct of_rect const *tr = &lay->tab_rects[i];
			of_panel_fit_text(tab_names[i] ? tab_names[i] : "", (int)(tr->x1 - tr->x0) - 8, 0, font_index, tbuf, sizeof(tbuf));
			openforge_ui_draw_button(font_index, tr->x0, tr->y0,
				(short)(tr->x1 - tr->x0), (short)(tr->y1 - tr->y0), i == active_tab, tbuf);
		}
	}

	openforge_ui_draw_line(lay->header_rect.x0, lay->divider_y, lay->header_rect.x1, lay->divider_y, 2);

	if (status_line && status_line[0])
	{
		of_panel_fit_text(status_line, (int)(lay->status_rect.x1 - lay->status_rect.x0), 0, font_index, tbuf, sizeof(tbuf));
		openforge_ui_draw_str_box_vcenter(0, font_index, lay->status_rect.x0, lay->status_rect.y0,
			lay->status_rect.x1, lay->status_rect.y1, 0, tbuf, 0xFFFFD060u);
	}
	if (footer_hint && footer_hint[0])
	{
		of_panel_fit_text(footer_hint, (int)(lay->footer_rect.x1 - lay->footer_rect.x0), 0, font_index, tbuf, sizeof(tbuf));
		openforge_ui_draw_str_box_vcenter(0, font_index, lay->footer_rect.x0, lay->footer_rect.y0,
			lay->footer_rect.x1, lay->footer_rect.y1, 2, tbuf, 0xFFFFFFFFu);
	}
}

void of_panel_draw_row(
	struct of_panel_layout const *lay,
	long font_index,
	int vis_index,
	int selected,
	char const *label,
	char const *value,
	uint32_t color)
{
	short ry0, ry1;
	char lbuf[96], vbuf[96];
	short row_gap;

	if (!lay || vis_index < 0 || vis_index >= lay->max_visible_rows)
		return;
	row_gap = (lay->style == OF_PANEL_LEFT_COMPACT) ? 3 : 2;
	ry0 = (short)(lay->list_rect.y0 + vis_index * lay->row_height);
	ry1 = (short)(ry0 + lay->row_height - row_gap);
	if (ry1 > lay->list_rect.y1)
		return;

	openforge_ui_draw_row_bar(selected, lay->list_rect.x0, ry0, (short)(lay->scrollbar_rect.x0 - 2), ry1);
	if (label && label[0])
	{
		short l_x1 = (value && value[0]) ? lay->label_x1 : lay->value_x1;
		of_panel_fit_text(label, (int)(l_x1 - lay->label_x0), 0, font_index, lbuf, sizeof(lbuf));
		openforge_ui_draw_str_box_vcenter(0, font_index, lay->label_x0, ry0,
			l_x1, ry1, 0, lbuf, color);
	}
	if (value && value[0])
	{
		of_panel_fit_text(value, (int)(lay->value_x1 - lay->value_x0), 0, font_index, vbuf, sizeof(vbuf));
		openforge_ui_draw_str_box_vcenter(0, font_index, lay->value_x0, ry0,
			lay->value_x1, ry1, 1, vbuf, color);
	}
}

void of_panel_draw_scrollbar(
	struct of_panel_layout const *lay,
	int total_rows,
	int scroll_offset)
{
	int track_h, thumb_h, max_scroll, thumb_y;
	short tx0, ty0, tx1, ty1;

	if (!lay || total_rows <= lay->max_visible_rows)
		return;

	tx0 = lay->scrollbar_rect.x0;
	ty0 = lay->scrollbar_rect.y0;
	tx1 = lay->scrollbar_rect.x1;
	ty1 = lay->scrollbar_rect.y1;
	openforge_ui_draw_rect(tx0, ty0, tx1, ty1, 0x8008182Eu);

	track_h = (int)ty1 - (int)ty0;
	thumb_h = (track_h * lay->max_visible_rows) / total_rows;
	if (thumb_h < 18) thumb_h = 18;
	if (thumb_h > track_h) thumb_h = track_h;

	max_scroll = total_rows - lay->max_visible_rows;
	if (scroll_offset < 0) scroll_offset = 0;
	if (scroll_offset > max_scroll) scroll_offset = max_scroll;
	thumb_y = (max_scroll > 0) ? ((track_h - thumb_h) * scroll_offset) / max_scroll : 0;

	openforge_ui_draw_rect(tx0, (short)(ty0 + thumb_y), tx1, (short)(ty0 + thumb_y + thumb_h), 0xFF2896FFu);
}

int openforge_ui_clearance_run_self_test(void)
{
	static short const s_resolutions[][2] = {
		{ 640, 480 },
		{ 1280, 720 },
		{ 1920, 1080 },
		{ 2560, 1080 },
		{ 3840, 2160 },
		{ 1706, 1280 },
		{ 2277, 1280 },
		{ 3034, 1280 }
	};
	struct
	{
		char const *name;
		enum of_panel_style style;
		int tabs;
		int preview;
		int subbar;
	} static const s_panels[] = {
		{ "Left Inspector (4-tab Squad)", OF_PANEL_LEFT_INSPECTOR, 4, 0, 0 },
		{ "Left Inspector (3-tab Trigger)", OF_PANEL_LEFT_INSPECTOR, 3, 0, 0 },
		{ "Center Tag Browser (7-tab + 3D Preview)", OF_PANEL_CENTER_BROWSER, 7, 1, 1 },
		{ "Center Installed Maps (4-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 4, 0, 1 },
		{ "Center Studio (7-tab Mission)", OF_PANEL_CENTER_BROWSER, 7, 0, 0 },
		{ "Left Inspector (8-tab Mission + Subbar)", OF_PANEL_LEFT_INSPECTOR, 8, 0, 1 },
		{ "Center Studio (8-tab Mission + Subbar)", OF_PANEL_CENTER_BROWSER, 8, 0, 1 },
		{ "Center Tag Browser (9-tab Map Tags + Orph + Preview)", OF_PANEL_CENTER_BROWSER, 9, 1, 1 },
		{ "Left Inspector (8-tab Env Studio + Subbar)", OF_PANEL_LEFT_INSPECTOR, 8, 0, 1 },
		{ "Left Compact (8-tab Env Studio + Subbar)", OF_PANEL_LEFT_COMPACT, 8, 0, 1 },
		{ "Left Compact (9-tab Mission Studio + Subbar)", OF_PANEL_LEFT_COMPACT, 9, 0, 1 },
		{ "Left Compact (6-tab Object Outliner + Subbar)", OF_PANEL_LEFT_COMPACT, 6, 0, 1 },
		{ "Left Compact (4-tab Studio Modal + Subbar)", OF_PANEL_LEFT_COMPACT, 4, 0, 1 },
		{ "Left Compact (1-tab Env Picker + Subbar)", OF_PANEL_LEFT_COMPACT, 1, 0, 1 },
		{ "Left Inspector (Transform & Group + Subbar)", OF_PANEL_LEFT_INSPECTOR, 1, 0, 1 },
		{ "Center Scene Outliner (5-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 5, 0, 1 },
		{ "Center Autosave Recovery (1-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 1, 0, 1 },
		{ "Center Autosave Recovery (0-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 0, 0, 1 },
		{ "Left Inspector (5-tab Variant Tuner + Subbar)", OF_PANEL_LEFT_INSPECTOR, 5, 0, 1 },
		{ "Center Co-Op & Wiring (5-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 5, 0, 1 },
		{ "Center Pack Vault (3-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 3, 0, 1 },
		{ "Center Script Profiles (3-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 3, 0, 1 },
		{ "Center Credits Viewer (4-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 4, 0, 1 },
		{ "Center Map Optimizer (4-tab + Subbar)", OF_PANEL_CENTER_BROWSER, 4, 0, 1 },
		{ "Bottom Cutscene Timeline (3-tab)", OF_PANEL_BOTTOM_TIMELINE, 3, 0, 0 }
	};
	int r, p;
	char err[256];
	int checked = 0;

	for (r = 0; r < (int)(sizeof(s_resolutions) / sizeof(s_resolutions[0])); r++)
	{
		short w = s_resolutions[r][0];
		short h = s_resolutions[r][1];
		for (p = 0; p < (int)(sizeof(s_panels) / sizeof(s_panels[0])); p++)
		{
			struct of_panel_layout lay;
			of_panel_compute_layout(0, 0, w, h,
				s_panels[p].style, s_panels[p].tabs, s_panels[p].preview, s_panels[p].subbar, &lay);
			if (!of_panel_verify_layout(&lay, 0, 0, w, h, err, sizeof(err)))
			{
				fprintf(stderr, "OPENFORGE UI CLEARANCE TEST FAIL [%s @ %dx%d]: %s\n",
					s_panels[p].name, (int)w, (int)h, err);
				return 0;
			}
			checked++;
		}
	}
	printf("OPENFORGE UI CLEARANCE TEST PASS: %d panel/resolution configurations verified cleanly (0 overlaps, 0 out-of-bounds)\n",
		checked);
	return 1;
}
