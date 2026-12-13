/*
 * OPENFORGE_UI_PANELS.H
 *
 * Resolution-safe tabbed UI panel layout & clearance verification engine.
 * Guarantees zero overlap across 640x480 through 3840x2160 and <=10 rows/tab.
 */

#ifndef OPENFORGE_UI_PANELS_H
#define OPENFORGE_UI_PANELS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_PANEL_MAX_TABS 12
#define OF_PANEL_MAX_VISIBLE_ROWS 10
#define OF_PANEL_COMPACT_MAX_VISIBLE_ROWS 13

enum of_panel_style
{
	OF_PANEL_LEFT_INSPECTOR = 0,
	OF_PANEL_CENTER_BROWSER = 1,
	OF_PANEL_BOTTOM_TIMELINE = 2,
	OF_PANEL_LEFT_COMPACT = 3
};

struct of_rect
{
	short x0, y0, x1, y1;
};

struct of_panel_layout
{
	enum of_panel_style style;
	struct of_rect panel_rect;
	struct of_rect header_rect;
	int tab_count;
	struct of_rect tab_rects[OF_PANEL_MAX_TABS];
	int has_subbar;
	struct of_rect subbar_rect;
	short divider_y;
	struct of_rect body_rect;
	struct of_rect list_rect;
	int has_preview;
	struct of_rect preview_rect;
	struct of_rect preview_img_rect;
	struct of_rect scrollbar_rect;
	short label_x0, label_x1;
	short value_x0, value_x1;
	short row_height;
	int max_visible_rows;
	struct of_rect status_rect;
	struct of_rect footer_rect;
	struct of_rect banner_rect;
};

void of_panel_compute_layout(
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	enum of_panel_style style,
	int tab_count,
	int has_preview,
	int has_subbar,
	struct of_panel_layout *out);

void of_panel_truncate_text(
	char const *src,
	int max_px,
	int large_font,
	char *dst,
	size_t dst_cap);

void of_panel_fit_text(
	char const *src,
	int max_px,
	int large_font,
	long font_index,
	char *dst,
	size_t dst_cap);

int of_panel_verify_layout(
	struct of_panel_layout const *lay,
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	char *err,
	size_t err_cap);

void of_panel_draw_frame(
	struct of_panel_layout const *lay,
	long font_index,
	char const *title,
	char const *header_right,
	char const *const *tab_names,
	int active_tab,
	char const *status_line,
	char const *footer_hint);

void of_panel_draw_row(
	struct of_panel_layout const *lay,
	long font_index,
	int vis_index,
	int selected,
	char const *label,
	char const *value,
	uint32_t color);

void of_panel_draw_scrollbar(
	struct of_panel_layout const *lay,
	int total_rows,
	int scroll_offset);

struct bitmap_data;
void openforge_ui_draw_bitmap_rect(
	struct bitmap_data *bitmap,
	short x0, short y0, short x1, short y1,
	uint32_t tint_argb);

int openforge_ui_clearance_run_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_UI_PANELS_H */
