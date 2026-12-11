/*
 * OPENFORGE_COSMETICS.C
 *
 * FaberOnline v3.2.0 UI & cosmetics presentation for OpenForge:
 * - Main Menu `[Alt+F1] FABERONLINE` pill (hidden under HALO_FABERLIVE_OVERLAY=1)
 * - Scoreboard local nameplate banner & emblem badge (local-only, offline-safe)
 * - Texture caching over halo_menus_art_register_rgba + map-unload recovery
 */

#include "cseries.h"
#include "openforge_cosmetics.h"

#ifdef HALO_WINDOWS
#include "openforge_faberlive.h"
#endif

#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "interface/interface.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "halo_menus.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

extern boolean rasterizer_bitmap_new(struct bitmap_data *bitmap);
extern void draw_quad(rectangle2d *rectangle, pixel32 color);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void platform_video_window_size(int *width, int *height);

extern unsigned char *openforge_cosmetics_decode_png_file(char const *path, unsigned long *out_w, unsigned long *out_h);
extern unsigned char *openforge_cosmetics_compose_emblem_64(
	char const *fg_atlas_path,
	char const *bg_atlas_path,
	int fg,
	int bg,
	int secondary_layer,
	int c1,
	int c2,
	int c3);
extern void openforge_cosmetics_free(void *ptr);

#ifndef HALO_WINDOWS
struct openforge_faberlive_profile {
	int signed_in;
	int hub_managed;
	int ready;
	int nameplate;
	int fg;
	int bg;
	int secondary_layer;
	int primary_color;
	int secondary_color;
	int background_color;
	char gamertag[32];
	char clan_tag[16];
	char country[16];
};
#endif

static struct openforge_faberlive_profile s_prof;
static unsigned long s_last_cos_gen = 0;
static unsigned long s_last_art_forget_gen = 0;
static unsigned long s_last_sync_req_gen = 0;
static int s_last_sync_req_np = -999;

static struct bitmap_data s_np_bmp;
static unsigned char s_np_dummy[16];
static int s_np_bmp_init = 0;
static unsigned char *s_np_rgba = NULL;
static unsigned long s_np_w = 0;
static unsigned long s_np_h = 0;
static int s_np_valid = 0;
static char s_np_loaded_path[512];

static struct bitmap_data s_emblem_bmp;
static unsigned char s_emblem_dummy[16];
static int s_emblem_bmp_init = 0;
static unsigned char *s_emblem_rgba = NULL;
static int s_emblem_valid = 0;
static int s_emblem_key[6] = { -1, -1, -1, -1, -1, -1 };
static char s_emblem_fg_loaded[512];
static char s_emblem_bg_loaded[512];

/* Main Menu pill bounds cached for hit-testing against SDL pointer */
static short s_pill_x0 = 0;
static short s_pill_y0 = 0;
static short s_pill_x1 = 0;
static short s_pill_y1 = 0;
static short s_pill_vp_w = 0;
static short s_pill_vp_h = 0;
static int s_pill_hovered = 0;

static uint32_t of_scale_argb(uint32_t argb, float alpha)
{
	unsigned int base_a;
	unsigned int scaled;

	if (alpha <= 0.0f)
		return (argb & 0x00FFFFFFu);
	if (alpha >= 1.0f)
		return argb;
	base_a = (unsigned int)((argb >> 24) & 0xFFu);
	scaled = (unsigned int)((float)base_a * alpha + 0.5f);
	if (scaled > 255u)
		scaled = 255u;
	return ((uint32_t)scaled << 24) | (argb & 0x00FFFFFFu);
}

static void of_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb)
{
	rectangle2d r;

	if (x1 <= x0 || y1 <= y0 || ((argb >> 24) & 0xFFu) == 0)
		return;
	r.x0 = x0;
	r.y0 = y0;
	r.x1 = x1;
	r.y1 = y1;
	draw_quad(&r, argb);
}

static void of_draw_border(short x0, short y0, short x1, short y1, short thick, uint32_t argb)
{
	if (thick <= 0 || ((argb >> 24) & 0xFFu) == 0 || x1 <= x0 || y1 <= y0)
		return;
	of_draw_rect(x0, y0, x1, (short)(y0 + thick), argb);
	of_draw_rect(x0, (short)(y1 - thick), x1, y1, argb);
	of_draw_rect(x0, y0, (short)(x0 + thick), y1, argb);
	of_draw_rect((short)(x1 - thick), y0, x1, y1, argb);
}

static void of_draw_bitmap_quad(struct bitmap_data *bitmap, short x0, short y0, short x1, short y1, uint32_t tint_argb)
{
	struct dynamic_screen_vertex vertices[4];
	struct rasterizer_dynamic_screen_geometry_parameters parameters;
	int v;

	if (!bitmap || !bitmap->hardware_format || x1 <= x0 || y1 <= y0 || ((tint_argb >> 24) & 0xFFu) == 0)
		return;

	for (v = 0; v < 4; v++)
	{
		vertices[v].position.x = (v % 3) ? (real)x1 : (real)x0;
		vertices[v].position.y = (v > 1) ? (real)y1 : (real)y0;
		vertices[v].texture_coordinates.x = (v % 3) ? 1.0f : 0.0f;
		vertices[v].texture_coordinates.y = (v > 1) ? 1.0f : 0.0f;
		vertices[v].color = tint_argb;
	}

	memset(&parameters, 0, sizeof(parameters));
	parameters.meter_parameters = NULL;
	parameters.map_offset[0] = NULL;
	parameters.map_wrapped[0] = FALSE;
	parameters.map_wrapped[1] = FALSE;
	parameters.map_wrapped[2] = FALSE;
	parameters.map_scale[0].i = 1.0f;
	parameters.map_scale[0].j = 1.0f;
	parameters.map_texture_scale[0].i = 1.0f;
	parameters.map_texture_scale[0].j = 1.0f;
	parameters.point_sampled = FALSE;
	parameters.framebuffer_blend_function = 0;
	parameters.map[0] = bitmap;
	parameters.map[1] = NULL;
	parameters.map[2] = NULL;

	rasterizer_psuedo_dynamic_screen_quad_draw(&parameters, vertices);
}

static int of_ensure_bitmap_slot(struct bitmap_data *bmp, unsigned char dummy[16], int *inited)
{
	if (*inited)
		return bmp->hardware_format != NULL;
	memset(bmp, 0, sizeof(*bmp));
	memset(dummy, 0xFF, 16);
	bmp->signature = 'bitm';
	bmp->width = 2;
	bmp->height = 2;
	bmp->depth = 1;
	bmp->type = 0;
	bmp->format = 11;
	bmp->flags = 1;
	bmp->base_address = dummy;
	if (rasterizer_bitmap_new(bmp) && bmp->hardware_format)
	{
		*inited = 1;
		return 1;
	}
	return 0;
}

static void of_clear_np_texture(void)
{
	if (s_np_bmp_init && s_np_bmp.hardware_format)
		halo_menus_art_unregister(s_np_bmp.hardware_format);
	if (s_np_rgba)
	{
		openforge_cosmetics_free(s_np_rgba);
		s_np_rgba = NULL;
	}
	s_np_w = 0;
	s_np_h = 0;
	s_np_valid = 0;
	s_np_loaded_path[0] = '\0';
}

static void of_clear_emblem_texture(void)
{
	if (s_emblem_bmp_init && s_emblem_bmp.hardware_format)
		halo_menus_art_unregister(s_emblem_bmp.hardware_format);
	if (s_emblem_rgba)
	{
		openforge_cosmetics_free(s_emblem_rgba);
		s_emblem_rgba = NULL;
	}
	s_emblem_valid = 0;
	s_emblem_fg_loaded[0] = '\0';
	s_emblem_bg_loaded[0] = '\0';
	{
		int i;
		for (i = 0; i < 6; i++)
			s_emblem_key[i] = -1;
	}
}

void openforge_cosmetics_sync(void)
{
#ifdef HALO_WINDOWS
	unsigned long cos_gen = openforge_faberlive_cosmetics_generation();
	unsigned long forget_gen = halo_menus_art_forget_generation();
	int need_rebuild = (cos_gen != s_last_cos_gen);
	int need_reregister = (forget_gen != s_last_art_forget_gen);
	char np_path[512];
	char fg_path[512];
	char bg_path[512];
	int mask;

	if (!need_rebuild && !need_reregister)
		return;

	s_last_cos_gen = cos_gen;

	if (need_rebuild)
	{
		if (!openforge_faberlive_get_profile(&s_prof) || !s_prof.signed_in)
		{
			of_clear_np_texture();
			of_clear_emblem_texture();
			return;
		}

		np_path[0] = '\0';
		fg_path[0] = '\0';
		bg_path[0] = '\0';
		mask = openforge_faberlive_get_cached_cosmetic_paths(s_prof.nameplate,
			np_path, sizeof(np_path),
			fg_path, sizeof(fg_path),
			bg_path, sizeof(bg_path));

		if (((mask & 1) == 0 || (mask & 2) == 0 || (s_prof.bg > 0 && (mask & 4) == 0)) &&
			!s_prof.hub_managed && s_prof.ready)
		{
			if (s_last_sync_req_gen != cos_gen || s_last_sync_req_np != s_prof.nameplate)
			{
				s_last_sync_req_gen = cos_gen;
				s_last_sync_req_np = s_prof.nameplate;
				openforge_faberlive_request_cosmetics_sync(s_prof.nameplate);
			}
		}

		/* Decode & cache nameplate PNG if changed */
		if (np_path[0])
		{
			if (!s_np_valid || strcmp(s_np_loaded_path, np_path) != 0)
			{
				unsigned long w = 0, h = 0;
				unsigned char *px = openforge_cosmetics_decode_png_file(np_path, &w, &h);
				if (px && w > 0 && h > 0)
				{
					of_clear_np_texture();
					s_np_rgba = px;
					s_np_w = w;
					s_np_h = h;
					s_np_valid = 1;
					snprintf(s_np_loaded_path, sizeof(s_np_loaded_path), "%s", np_path);
					need_reregister = 1;
				}
				else
				{
					if (px)
						openforge_cosmetics_free(px);
					of_clear_np_texture();
				}
			}
		}
		else
		{
			of_clear_np_texture();
		}

		/* Compose & cache 64x64 emblem if atlas or customization changed */
		if (fg_path[0])
		{
			int key_match = s_emblem_valid &&
				s_emblem_key[0] == s_prof.fg &&
				s_emblem_key[1] == s_prof.bg &&
				s_emblem_key[2] == s_prof.secondary_layer &&
				s_emblem_key[3] == s_prof.primary_color &&
				s_emblem_key[4] == s_prof.secondary_color &&
				s_emblem_key[5] == s_prof.background_color &&
				strcmp(s_emblem_fg_loaded, fg_path) == 0 &&
				strcmp(s_emblem_bg_loaded, bg_path) == 0;

			if (!key_match)
			{
				unsigned char *px = openforge_cosmetics_compose_emblem_64(
					fg_path, bg_path[0] ? bg_path : NULL,
					s_prof.fg, s_prof.bg, s_prof.secondary_layer,
					s_prof.primary_color, s_prof.secondary_color, s_prof.background_color);
				if (px)
				{
					of_clear_emblem_texture();
					s_emblem_rgba = px;
					s_emblem_valid = 1;
					s_emblem_key[0] = s_prof.fg;
					s_emblem_key[1] = s_prof.bg;
					s_emblem_key[2] = s_prof.secondary_layer;
					s_emblem_key[3] = s_prof.primary_color;
					s_emblem_key[4] = s_prof.secondary_color;
					s_emblem_key[5] = s_prof.background_color;
					snprintf(s_emblem_fg_loaded, sizeof(s_emblem_fg_loaded), "%s", fg_path);
					snprintf(s_emblem_bg_loaded, sizeof(s_emblem_bg_loaded), "%s", bg_path);
					need_reregister = 1;
				}
				else
				{
					of_clear_emblem_texture();
				}
			}
		}
		else
		{
			of_clear_emblem_texture();
		}
	}

	if (need_reregister)
	{
		int reg_ok = 1;
		if (s_np_valid && s_np_rgba)
		{
			if (of_ensure_bitmap_slot(&s_np_bmp, s_np_dummy, &s_np_bmp_init))
				halo_menus_art_register_rgba(s_np_bmp.hardware_format, s_np_rgba, s_np_w, s_np_h);
			else
				reg_ok = 0;
		}
		if (s_emblem_valid && s_emblem_rgba)
		{
			if (of_ensure_bitmap_slot(&s_emblem_bmp, s_emblem_dummy, &s_emblem_bmp_init))
				halo_menus_art_register_rgba(s_emblem_bmp.hardware_format, s_emblem_rgba, 64u, 64u);
			else
				reg_ok = 0;
		}
		if (reg_ok)
			s_last_art_forget_gen = forget_gen;
	}
	else
	{
		s_last_art_forget_gen = forget_gen;
	}
#else
	(void)s_last_cos_gen;
	(void)s_last_art_forget_gen;
#endif
}

void openforge_cosmetics_shutdown(void)
{
	/* Called during win32_openforge_faberlive_shutdown (including atexit after GL teardown),
	so release CPU RGBA staging buffers safely without invoking GL texture deletion. */
	if (s_np_rgba)
	{
		openforge_cosmetics_free(s_np_rgba);
		s_np_rgba = NULL;
	}
	s_np_w = 0;
	s_np_h = 0;
	s_np_valid = 0;
	s_np_loaded_path[0] = '\0';

	if (s_emblem_rgba)
	{
		openforge_cosmetics_free(s_emblem_rgba);
		s_emblem_rgba = NULL;
	}
	s_emblem_valid = 0;
	s_emblem_fg_loaded[0] = '\0';
	s_emblem_bg_loaded[0] = '\0';
	{
		int i;
		for (i = 0; i < 6; i++)
			s_emblem_key[i] = -1;
	}
}

void openforge_main_menu_faberlive_clear_hover(void)
{
	s_pill_hovered = 0;
}

int openforge_main_menu_faberlive_pill_visible(void)
{
#ifdef HALO_WINDOWS
	if (openforge_faberlive_is_hub_managed())
		return 0;
	return openforge_faberlive_is_ready() ? 1 : 0;
#else
	return 0;
#endif
}

void openforge_main_menu_faberlive_draw(short vp_w, short vp_h, long font_index)
{
#ifdef HALO_WINDOWS
	char gt[64];
	char label[112];
	int signed_in = 0;
	short pill_w;
	short pill_h = 24;
	short x0, y0, x1, y1;
	short text_x0;
	uint32_t fill_col;
	uint32_t accent_col;
	uint32_t border_col;
	uint32_t text_col;
	int char_count;

	if (!openforge_main_menu_faberlive_pill_visible() || vp_w <= 200 || vp_h <= 100)
		return;

	openforge_cosmetics_sync();
	gt[0] = '\0';
	signed_in = openforge_faberlive_get_gamertag(gt, sizeof(gt));
	if (signed_in && gt[0])
		snprintf(label, sizeof(label), "[Alt+F1] FABERONLINE: %s", gt);
	else
		snprintf(label, sizeof(label), "[Alt+F1] FABERONLINE: Sign In / Offline");

	char_count = (int)strlen(label);
	pill_w = (short)(28 + char_count * 8 + (s_emblem_valid && signed_in ? 24 : 4));
	if (pill_w < 264)
		pill_w = 264;
	if (pill_w > vp_w - 28)
		pill_w = (short)(vp_w - 28);

	x1 = (short)(vp_w - 14);
	y0 = 12;
	x0 = (short)(x1 - pill_w);
	y1 = (short)(y0 + pill_h);

	s_pill_x0 = x0;
	s_pill_y0 = y0;
	s_pill_x1 = x1;
	s_pill_y1 = y1;
	s_pill_vp_w = vp_w;
	s_pill_vp_h = vp_h;

	fill_col = s_pill_hovered ? 0xE6142C48u : 0xCC0A1828u;
	accent_col = signed_in ? 0xFF3FD0FFu : 0xFF7FA6C4u;
	border_col = s_pill_hovered ? 0xFF66D8FFu : 0xAA4EA8DEu;
	text_col = s_pill_hovered ? 0xFFFFFFFFu : 0xFFE6F4FFu;

	of_draw_rect(x0, y0, x1, y1, fill_col);
	of_draw_border(x0, y0, x1, y1, 1, border_col);
	of_draw_rect(x0, y0, (short)(x0 + 3), y1, accent_col);

	text_x0 = (short)(x0 + 9);
	if (signed_in && s_emblem_valid && s_emblem_bmp_init && s_emblem_bmp.hardware_format)
	{
		short ex0 = (short)(x0 + 7);
		short ey0 = (short)(y0 + 3);
		of_draw_bitmap_quad(&s_emblem_bmp, ex0, ey0, (short)(ex0 + 18), (short)(ey0 + 18), 0xFFFFFFFFu);
		text_x0 = (short)(ex0 + 23);
	}

	openforge_ui_draw_str_box(0, font_index, text_x0, (short)(y0 + 5), (short)(x1 - 6), y1, 0, label, text_col);
#else
	(void)vp_w;
	(void)vp_h;
	(void)font_index;
#endif
}

static void of_map_win_to_vp(float win_x, float win_y, short *out_x, short *out_y)
{
	int win_w = 0, win_h = 0;
	float vp_w = (float)(s_pill_vp_w > 0 ? s_pill_vp_w : 640);
	float vp_h = (float)(s_pill_vp_h > 0 ? s_pill_vp_h : 480);
	float fit_w, fit_h, left, top;

	*out_x = -1;
	*out_y = -1;
	platform_video_window_size(&win_w, &win_h);
	if (win_w <= 0 || win_h <= 0 || vp_w <= 0.0f || vp_h <= 0.0f)
		return;
	fit_w = (float)win_w;
	fit_h = fit_w * vp_h / vp_w;
	if (fit_h > (float)win_h)
	{
		fit_h = (float)win_h;
		fit_w = fit_h * vp_w / vp_h;
	}
	left = ((float)win_w - fit_w) * 0.5f;
	top = ((float)win_h - fit_h) * 0.5f;
	*out_x = (short)((win_x - left) * vp_w / fit_w);
	*out_y = (short)((win_y - top) * vp_h / fit_h);
}

int openforge_main_menu_faberlive_handle_pointer(float win_x, float win_y,
	float click_win_x, float click_win_y, int left_clicks)
{
#ifdef HALO_WINDOWS
	short ux = -1, uy = -1;
	short cx = -1, cy = -1;

	if (!openforge_main_menu_faberlive_pill_visible() || s_pill_x1 <= s_pill_x0)
	{
		s_pill_hovered = 0;
		return 0;
	}

	of_map_win_to_vp(win_x, win_y, &ux, &uy);
	s_pill_hovered = (ux >= s_pill_x0 && ux <= s_pill_x1 && uy >= s_pill_y0 && uy <= s_pill_y1) ? 1 : 0;

	if (left_clicks > 0)
	{
		of_map_win_to_vp(click_win_x, click_win_y, &cx, &cy);
		if (cx >= s_pill_x0 && cx <= s_pill_x1 && cy >= s_pill_y0 && cy <= s_pill_y1)
		{
			openforge_faberlive_open_guide(0);
			return 1;
		}
	}
#else
	(void)win_x;
	(void)win_y;
	(void)click_win_x;
	(void)click_win_y;
	(void)left_clicks;
#endif
	return 0;
}

void openforge_scoreboard_draw_faberlive_card(short panel_x0, short panel_y0, short panel_x1, float alpha)
{
	short card_w;
	short card_h = 40;
	short x0, y0, x1, y1;
	long font_index;
	char name_line[80];
	char sub_line[64];
	int is_online = 0;
	uint32_t bg_col;
	uint32_t border_col;
	uint32_t tint_col;
	uint32_t accent_col;
	uint32_t title_col;
	uint32_t sub_col;
	short text_x0;

	if (alpha <= 0.01f || panel_x1 <= panel_x0)
		return;

	openforge_cosmetics_sync();

	card_w = (short)(panel_x1 - panel_x0);
	if (card_w > 268)
		card_w = 268;
	if (card_w < 140)
		card_w = 140;

	x0 = panel_x0;
	x1 = (short)(x0 + card_w);
	y1 = (short)(panel_y0 - 6);
	y0 = (short)(y1 - card_h);
	if (y0 < 6)
	{
		y0 = 6;
		y1 = (short)(y0 + card_h);
	}

	is_online = s_prof.signed_in ? 1 : 0;
	bg_col = of_scale_argb(0xCC0B1626u, alpha);
	border_col = of_scale_argb(is_online ? 0xCC4EA8DEu : 0x995B748Cu, alpha);
	tint_col = of_scale_argb(0xFFFFFFFFu, alpha);
	accent_col = of_scale_argb(is_online ? 0xFF3FD0FFu : 0xFF7A94AAu, alpha);
	title_col = of_scale_argb(0xFFF2F8FFu, alpha);
	sub_col = of_scale_argb(is_online ? 0xFF9EE4FFu : 0xFFAABCCFu, alpha);

	of_draw_rect(x0, y0, x1, y1, bg_col);
	if (is_online && s_np_valid && s_np_bmp_init && s_np_bmp.hardware_format)
	{
		of_draw_bitmap_quad(&s_np_bmp, x0, y0, x1, y1, tint_col);
		/* Subtle dark scrim so white gamertag stays legible over bright nameplates */
		of_draw_rect(x0, y0, x1, y1, of_scale_argb(0x44060D18u, alpha));
	}
	of_draw_border(x0, y0, x1, y1, 1, border_col);
	of_draw_rect(x0, y0, (short)(x0 + 3), y1, accent_col);

	text_x0 = (short)(x0 + 10);
	if (is_online && s_emblem_valid && s_emblem_bmp_init && s_emblem_bmp.hardware_format)
	{
		short ex0 = (short)(x0 + 7);
		short ey0 = (short)(y0 + 4);
		of_draw_bitmap_quad(&s_emblem_bmp, ex0, ey0, (short)(ex0 + 32), (short)(ey0 + 32), tint_col);
		text_x0 = (short)(ex0 + 38);
	}
	else
	{
		/* Neutral Halo geometric badge block when offline */
		short ex0 = (short)(x0 + 8);
		short ey0 = (short)(y0 + 6);
		of_draw_rect(ex0, ey0, (short)(ex0 + 28), (short)(ey0 + 28), of_scale_argb(0xAA17283Cu, alpha));
		of_draw_border(ex0, ey0, (short)(ex0 + 28), (short)(ey0 + 28), 1, of_scale_argb(0xAA6A8AA8u, alpha));
		text_x0 = (short)(ex0 + 35);
	}

	if (is_online && s_prof.gamertag[0])
	{
		if (s_prof.clan_tag[0])
			snprintf(name_line, sizeof(name_line), "[%s] %s", s_prof.clan_tag, s_prof.gamertag);
		else
			snprintf(name_line, sizeof(name_line), "%s", s_prof.gamertag);
		if (s_prof.hub_managed)
			snprintf(sub_line, sizeof(sub_line), "FABERONLINE  %s", s_prof.country[0] ? s_prof.country : "HUB");
		else
			snprintf(sub_line, sizeof(sub_line), "FABERONLINE");
	}
	else
	{
		snprintf(name_line, sizeof(name_line), "LOCAL PLAYER");
		snprintf(sub_line, sizeof(sub_line), "OFFLINE PROFILE");
	}

	font_index = hud_get_font_index();
	openforge_ui_draw_str_box(0, font_index, text_x0, (short)(y0 + 5), (short)(x1 - 6), (short)(y0 + 21), 0, name_line, title_col);
	openforge_ui_draw_str_box(0, font_index, text_x0, (short)(y0 + 21), (short)(x1 - 6), (short)(y1 - 3), 0, sub_line, sub_col);
}

void openforge_scoreboard_draw_local_row_badge(short row_x0, short row_y0, short row_x1, short row_y1, float alpha)
{
	short row_h;
	short icon_sz;
	short ex0, ey0;
	uint32_t tint_col;
	uint32_t row_hi;

	if (alpha <= 0.01f || row_x1 <= row_x0 || row_y1 <= row_y0)
		return;

	row_h = (short)(row_y1 - row_y0);
	tint_col = of_scale_argb(0xFFFFFFFFu, alpha);
	row_hi = of_scale_argb(s_prof.signed_in ? 0x303FD0FFu : 0x2290A8C0u, alpha);
	of_draw_rect(row_x0, row_y0, row_x1, row_y1, row_hi);
	of_draw_rect(row_x0, row_y0, (short)(row_x0 + 2), row_y1, of_scale_argb(s_prof.signed_in ? 0xFF3FD0FFu : 0xFF8AA2B8u, alpha));

	if (s_prof.signed_in && s_emblem_valid && s_emblem_bmp_init && s_emblem_bmp.hardware_format && row_h >= 6)
	{
		icon_sz = (short)(row_h - 2);
		if (icon_sz < 8)
			icon_sz = 8;
		ex0 = (short)(row_x0 - icon_sz - 3);
		if (ex0 < 2)
			ex0 = 2;
		ey0 = (short)(row_y0 + (row_h - icon_sz) / 2);
		of_draw_bitmap_quad(&s_emblem_bmp, ex0, ey0, (short)(ex0 + icon_sz), (short)(ey0 + icon_sz), tint_col);
	}
}

int openforge_cosmetics_force_scoreboard(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *vshot = getenv("OPENFORGE_VISUAL_SHOT");
		cached = (vshot && strcmp(vshot, "v1142_scoreboard") == 0) ? 1 : 0;
	}
	return cached;
}
