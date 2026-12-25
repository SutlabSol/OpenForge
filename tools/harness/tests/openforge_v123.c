/*
OPENFORGE_V123.C (test)

Tests OpenForge v1.23.0 core logic extracted from real sources:
- openforge_monitor_hud_resolve_theme & openforge_monitor_hud_generate_rgba
  from port/openforge/src/openforge_monitor_hud.c
- of_panel_compute_layout, of_panel_verify_layout, openforge_ui_clearance_run_self_test
  from port/openforge/src/openforge_ui_panels.c
*/

#include "harness.h"
#include <stdint.h>
#include <string.h>

enum
{
	OF_MON_HUD_THEME_OFF = 0,
	OF_MON_HUD_THEME_BLUE = 1,
	OF_MON_HUD_THEME_YELLOW = 2
};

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

static short openforge_ui_measure_str_px(int large, long font, char const *ascii)
{
	(void)font;
	return ascii ? (short)(strlen(ascii) * (large ? 8u : 7u)) : 0;
}
static void openforge_ui_draw_panel_box(short x0, short y0, short w, short h) { (void)x0; (void)y0; (void)w; (void)h; }
static void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb)
{
	(void)large; (void)font; (void)x; (void)y; (void)ascii; (void)argb;
}
static void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb)
{
	(void)large; (void)font; (void)x0; (void)y0; (void)x1; (void)y1; (void)align; (void)ascii; (void)argb;
}
static void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb)
{
	(void)large; (void)font; (void)x0; (void)y0; (void)x1; (void)y1; (void)align; (void)ascii; (void)argb;
}
static void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness)
{
	(void)x0; (void)y0; (void)x1; (void)y1; (void)thickness;
}
static void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1)
{
	(void)sel; (void)x0; (void)y0; (void)x1; (void)y1;
}
static void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label)
{
	(void)font; (void)x; (void)y; (void)w; (void)h; (void)sel; (void)label;
}
static void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb)
{
	(void)x0; (void)y0; (void)x1; (void)y1; (void)argb;
}

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "";

	if (strcmp(which, "visor_gating") == 0)
	{
		CHECK(openforge_monitor_hud_resolve_theme(0, 1, 0, 0, 0, 0) == OF_MON_HUD_THEME_OFF, "expected OFF when session disabled");
		CHECK(openforge_monitor_hud_resolve_theme(1, 0, 0, 0, 0, 0) == OF_MON_HUD_THEME_OFF, "expected OFF in play mode");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 1, 0, 0, 0) == OF_MON_HUD_THEME_OFF, "expected OFF in main menu");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 1, 0, 0) == OF_MON_HUD_THEME_OFF, "expected OFF when widgets active");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 0, 0, 3) == OF_MON_HUD_THEME_OFF, "expected OFF when hud_mode=OFF");

		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 0, 0, 0) == OF_MON_HUD_THEME_BLUE, "expected BLUE for 343 Spark auto");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 0, 1, 0) == OF_MON_HUD_THEME_YELLOW, "expected YELLOW for Sentinel auto");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 0, 1, 1) == OF_MON_HUD_THEME_BLUE, "expected BLUE override on Sentinel");
		CHECK(openforge_monitor_hud_resolve_theme(1, 1, 0, 0, 0, 2) == OF_MON_HUD_THEME_YELLOW, "expected YELLOW override on 343 Spark");
		return 0;
	}

	if (strcmp(which, "visor_rgba") == 0)
	{
		unsigned char buf[512 * 288 * 4];
		int x, y;
		int max_blue_a = 0, max_yellow_a = 0;

		openforge_monitor_hud_generate_rgba(buf, 512, 288, OF_MON_HUD_THEME_BLUE);
		CHECK(buf[(144 * 512 + 256) * 4 + 3] == 0, "expected transparent center pixel on blue visor");
		/* Option B: soft peripheral visor veil extends to screen edges and stays lightly translucent over HUD corners */
		CHECK(buf[(144 * 512 + 0) * 4 + 3] > 0 && buf[(144 * 512 + 0) * 4 + 3] < 45, "expected soft outer edge veil on blue visor");
		CHECK(buf[(230 * 512 + 56) * 4 + 3] > 0 && buf[(230 * 512 + 56) * 4 + 3] < 45, "expected soft veil over radar on blue visor");
		CHECK(buf[(31 * 512 + 440) * 4 + 3] > 0 && buf[(31 * 512 + 440) * 4 + 3] < 45, "expected soft veil over shields on blue visor");
		CHECK(buf[(57 * 512 + 440) * 4 + 3] > 0 && buf[(57 * 512 + 440) * 4 + 3] < 45, "expected soft veil over forge counter on blue visor");
		CHECK(buf[(31 * 512 + 61) * 4 + 3] > 0 && buf[(31 * 512 + 61) * 4 + 3] < 45, "expected soft veil over ammo on blue visor");
		for (y = 32; y < 256; y += 32)
		{
			for (x = 0; x < 256; x += 8)
			{
				const unsigned char *lp = &buf[(y * 512 + x) * 4];
				const unsigned char *rp = &buf[(y * 512 + (511 - x)) * 4];
				CHECK(lp[0] == rp[0] && lp[1] == rp[1] && lp[2] == rp[2] && lp[3] == rp[3],
					"expected symmetric left/right visor pixels at (%d,%d)", x, y);
			}
		}
		for (x = 54; x <= 115; x++)
		{
			const unsigned char *px = &buf[(144 * 512 + x) * 4];
			if ((int)px[3] > max_blue_a)
			{
				max_blue_a = (int)px[3];
				CHECK(px[2] > px[0], "expected B > R on blue visor arc");
			}
		}
		CHECK(max_blue_a > 100 && max_blue_a < 210, "expected slightly more transparent blue dual-arc peak alpha (%d)", max_blue_a);
		CHECK(buf[(144 * 512 + 0) * 4 + 3] < buf[(144 * 512 + 58) * 4 + 3], "expected outer wash veil to decay toward screen edge");
		CHECK(buf[(144 * 512 + 58) * 4 + 3] < buf[(144 * 512 + 66) * 4 + 3], "expected outer wash fade to decay");

		openforge_monitor_hud_generate_rgba(buf, 512, 288, OF_MON_HUD_THEME_YELLOW);
		CHECK(buf[(144 * 512 + 256) * 4 + 3] == 0, "expected transparent center pixel on yellow visor");
		CHECK(buf[(144 * 512 + 0) * 4 + 3] > 0 && buf[(144 * 512 + 0) * 4 + 3] < 45, "expected soft outer edge veil on yellow visor");
		CHECK(buf[(230 * 512 + 56) * 4 + 3] > 0 && buf[(230 * 512 + 56) * 4 + 3] < 45, "expected soft veil over radar on yellow visor");
		CHECK(buf[(31 * 512 + 440) * 4 + 3] > 0 && buf[(31 * 512 + 440) * 4 + 3] < 45, "expected soft veil over shields on yellow visor");
		for (x = 54; x <= 115; x++)
		{
			const unsigned char *px = &buf[(144 * 512 + x) * 4];
			if ((int)px[3] > max_yellow_a)
			{
				max_yellow_a = (int)px[3];
				CHECK(px[0] > px[2], "expected R > B on yellow visor arc");
			}
		}
		CHECK(max_yellow_a > 100 && max_yellow_a < 210, "expected slightly more transparent yellow dual-arc peak alpha (%d)", max_yellow_a);
		return 0;
	}

	if (strcmp(which, "ui_clearance") == 0)
	{
		struct of_panel_layout lay;
		CHECK(openforge_ui_clearance_run_self_test() == 1, "openforge_ui_clearance_run_self_test failed");
		of_panel_compute_layout(0, 0, 1706, 1280, OF_PANEL_LEFT_COMPACT, 9, 0, 1, &lay);
		CHECK(lay.panel_rect.x1 - lay.panel_rect.x0 >= 900, "expected widened compact 9-tab width");
		CHECK(lay.tab_count == 9, "expected 9 tabs");
		CHECK(lay.tab_rects[0].x1 < lay.tab_rects[1].x0, "expected gap between tabs 0 and 1");
		return 0;
	}

	return 2;
}
