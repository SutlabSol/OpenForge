/*
 * FABER_SOCIAL_BRIDGE.C
 *
 * Fork-agnostic bridge backing faber_social.c & faber_guide.c:
 * - Zlib-decompressed CE UI 9-slice/3-slice/icon textures uploaded via halo_menus_art_register_rgba()
 * - Edge gradient dimming, on-demand nameplate PNGs, and composed 64x64 emblems
 * - Stats / identity / HMAC+Ed25519 signing / clan & country helpers via faber_game_hooks
 * - Remote Spartan/Elite Service Record inspection modal
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#endif
#include "cseries/cseries.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "interface/interface.h"
#include "rasterizer/rasterizer.h"
#include "tag_files/tag_groups.h"
#include "text/draw_string.h"
#include "text/font_group.h"

#include "../../third_party/zlib/zlib_prefixed.h"
#include "faber_social.h"
#include "faber_guide.h"
#include "faber_social_ui_data.h"
#include "faber_game_hooks.h"
#include "halo_menus.h"

#ifdef HALO_WINDOWS
#include "faber_lite_loader.h"
#endif

extern unsigned long system_milliseconds(void);
extern long hud_get_font_index(void);
extern long halo_screen_width(void);
extern void draw_quad(rectangle2d const *rect, pixel32 color);
extern void rasterizer_text_set_scale(real scale, real origin_x, real origin_y);
extern boolean rasterizer_bitmap_new(struct bitmap_data *bitmap);
extern void rasterizer_psuedo_dynamic_screen_quad_draw(
	struct rasterizer_dynamic_screen_geometry_parameters *parameters,
	struct dynamic_screen_vertex *vertices);
extern char const *config_string(char const *name);

/* ---------- color & quad primitives */

static pixel32 bridge_apply_alpha(pixel32 argb, real alpha)
{
	real a = PIN(alpha, 0.0f, 1.0f);
	unsigned long base_a = (unsigned long)((argb >> 24) & 0xFFUL);
	unsigned long out_a = (unsigned long)((real)base_a * a + 0.5f);

	if (out_a > 255UL)
		out_a = 255UL;
	return (argb & 0x00FFFFFFUL) | (out_a << 24);
}

static pixel32 bridge_lerp_argb(pixel32 c0, pixel32 c1, real t)
{
	real f = PIN(t, 0.0f, 1.0f);
	unsigned long a0 = (c0 >> 24) & 0xFFUL, r0 = (c0 >> 16) & 0xFFUL, g0 = (c0 >> 8) & 0xFFUL, b0 = c0 & 0xFFUL;
	unsigned long a1 = (c1 >> 24) & 0xFFUL, r1 = (c1 >> 16) & 0xFFUL, g1 = (c1 >> 8) & 0xFFUL, b1 = c1 & 0xFFUL;
	unsigned long a = (unsigned long)((real)a0 + (real)((long)a1 - (long)a0) * f + 0.5f);
	unsigned long r = (unsigned long)((real)r0 + (real)((long)r1 - (long)r0) * f + 0.5f);
	unsigned long g = (unsigned long)((real)g0 + (real)((long)g1 - (long)g0) * f + 0.5f);
	unsigned long b = (unsigned long)((real)b0 + (real)((long)b1 - (long)b0) * f + 0.5f);

	return ((a & 0xFFUL) << 24) | ((r & 0xFFUL) << 16) | ((g & 0xFFUL) << 8) | (b & 0xFFUL);
}

static void bridge_quad(short x0, short y0, short x1, short y1, pixel32 col)
{
	rectangle2d r;

	if (x1 <= x0 || y1 <= y0 || ((col >> 24) & 0xFFUL) == 0UL)
		return;
	r.x0 = x0;
	r.y0 = y0;
	r.x1 = x1;
	r.y1 = y1;
	draw_quad(&r, col);
}

static void bridge_draw_bitmap_uv(
	struct bitmap_data *bitmap,
	short x0, short y0, short x1, short y1,
	real u0, real v0, real u1, real v1,
	pixel32 tint_argb)
{
	struct dynamic_screen_vertex vertices[4];
	struct rasterizer_dynamic_screen_geometry_parameters parameters;
	int v;

	if (!bitmap || !bitmap->hardware_format || x1 <= x0 || y1 <= y0 || ((tint_argb >> 24) & 0xFFUL) == 0UL)
		return;

	for (v = 0; v < 4; v++)
	{
		vertices[v].position.x = (v % 3) ? (real)x1 : (real)x0;
		vertices[v].position.y = (v > 1) ? (real)y1 : (real)y0;
		vertices[v].texture_coordinates.x = (v % 3) ? u1 : u0;
		vertices[v].texture_coordinates.y = (v > 1) ? v1 : v0;
		vertices[v].color = tint_argb;
	}

	csmemset(&parameters, 0, sizeof(parameters));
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

/* ---------- baked social UI texture cache (zlib ARGB -> RGBA for halo_menus_art_register_rgba) */

enum
{
	_social_tex_panel_header = 0,
	_social_tex_panel_plain,
	_social_tex_drawer_right,
	_social_tex_side_tab_normal,
	_social_tex_side_tab_focus,
	_social_tex_pill_normal,
	_social_tex_pill_active,
	_social_tex_btn_normal,
	_social_tex_btn_focus,
	_social_tex_icons,
	SOCIAL_TEX_COUNT
};

struct bridge_ui_tex_slot
{
	boolean decoded;
	boolean failed;
	boolean bmp_inited;
	unsigned long registered_forget_gen;
	short w;
	short h;
	unsigned char *rgba;
	struct bitmap_data bmp;
	unsigned char dummy[16];
};

static struct bridge_ui_tex_slot s_ui_tex[SOCIAL_TEX_COUNT];

static void bridge_get_ui_blob(
	int tex_idx,
	unsigned char const **out_data,
	unsigned long *out_comp,
	unsigned long *out_raw,
	short *out_w,
	short *out_h)
{
	switch (tex_idx)
	{
	case _social_tex_panel_header:
		*out_data = g_social_panel_header_z; *out_comp = G_SOCIAL_PANEL_HEADER_Z_SIZE;
		*out_raw = G_SOCIAL_PANEL_HEADER_RAW_SIZE; *out_w = SOCIAL_PANEL_W; *out_h = SOCIAL_PANEL_H;
		break;
	case _social_tex_panel_plain:
		*out_data = g_social_panel_plain_z; *out_comp = G_SOCIAL_PANEL_PLAIN_Z_SIZE;
		*out_raw = G_SOCIAL_PANEL_PLAIN_RAW_SIZE; *out_w = SOCIAL_PANEL_W; *out_h = SOCIAL_PANEL_H;
		break;
	case _social_tex_drawer_right:
		*out_data = g_social_drawer_right_z; *out_comp = G_SOCIAL_DRAWER_RIGHT_Z_SIZE;
		*out_raw = G_SOCIAL_DRAWER_RIGHT_RAW_SIZE; *out_w = SOCIAL_PANEL_W; *out_h = SOCIAL_PANEL_H;
		break;
	case _social_tex_side_tab_normal:
		*out_data = g_social_side_tab_normal_z; *out_comp = G_SOCIAL_SIDE_TAB_NORMAL_Z_SIZE;
		*out_raw = G_SOCIAL_SIDE_TAB_NORMAL_RAW_SIZE; *out_w = SOCIAL_SIDE_TAB_W; *out_h = SOCIAL_SIDE_TAB_H;
		break;
	case _social_tex_side_tab_focus:
		*out_data = g_social_side_tab_focus_z; *out_comp = G_SOCIAL_SIDE_TAB_FOCUS_Z_SIZE;
		*out_raw = G_SOCIAL_SIDE_TAB_FOCUS_RAW_SIZE; *out_w = SOCIAL_SIDE_TAB_W; *out_h = SOCIAL_SIDE_TAB_H;
		break;
	case _social_tex_pill_normal:
		*out_data = g_social_pill_normal_z; *out_comp = G_SOCIAL_PILL_NORMAL_Z_SIZE;
		*out_raw = G_SOCIAL_PILL_NORMAL_RAW_SIZE; *out_w = SOCIAL_BAR_W; *out_h = SOCIAL_BAR_H;
		break;
	case _social_tex_pill_active:
		*out_data = g_social_pill_active_z; *out_comp = G_SOCIAL_PILL_ACTIVE_Z_SIZE;
		*out_raw = G_SOCIAL_PILL_ACTIVE_RAW_SIZE; *out_w = SOCIAL_BAR_W; *out_h = SOCIAL_BAR_H;
		break;
	case _social_tex_btn_normal:
		*out_data = g_social_btn_normal_z; *out_comp = G_SOCIAL_BTN_NORMAL_Z_SIZE;
		*out_raw = G_SOCIAL_BTN_NORMAL_RAW_SIZE; *out_w = SOCIAL_BAR_W; *out_h = SOCIAL_BAR_H;
		break;
	case _social_tex_btn_focus:
		*out_data = g_social_btn_focus_z; *out_comp = G_SOCIAL_BTN_FOCUS_Z_SIZE;
		*out_raw = G_SOCIAL_BTN_FOCUS_RAW_SIZE; *out_w = SOCIAL_BAR_W; *out_h = SOCIAL_BAR_H;
		break;
	case _social_tex_icons:
	default:
		*out_data = g_social_icon_atlas_z; *out_comp = G_SOCIAL_ICON_ATLAS_Z_SIZE;
		*out_raw = G_SOCIAL_ICON_ATLAS_RAW_SIZE; *out_w = SOCIAL_ICON_ATLAS_W; *out_h = SOCIAL_ICON_ATLAS_H;
		break;
	}
}

static struct bitmap_data *bridge_get_social_ui_bitmap(int tex_idx)
{
	struct bridge_ui_tex_slot *slot;
	unsigned long forget_gen;

	if (tex_idx < 0 || tex_idx >= SOCIAL_TEX_COUNT)
		return NULL;
	slot = &s_ui_tex[tex_idx];
	if (slot->failed)
		return NULL;

	if (!slot->decoded)
	{
		unsigned char const *z_data = NULL;
		unsigned long z_comp = 0;
		unsigned long raw_bytes = 0;
		short w = 0, h = 0;
		unsigned char *buf;
		uLongf dest_len;
		unsigned long px_count;
		unsigned long i;

		bridge_get_ui_blob(tex_idx, &z_data, &z_comp, &raw_bytes, &w, &h);
		if (!z_data || raw_bytes == 0 || (unsigned long)w * (unsigned long)h * 4UL != raw_bytes)
		{
			slot->failed = TRUE;
			return NULL;
		}
		buf = (unsigned char *)malloc((size_t)raw_bytes);
		if (!buf)
		{
			slot->failed = TRUE;
			return NULL;
		}
		dest_len = (uLongf)raw_bytes;
		if (z_uncompress(buf, &dest_len, z_data, (uLong)z_comp) != Z_OK || dest_len != (uLongf)raw_bytes)
		{
			free(buf);
			slot->failed = TRUE;
			return NULL;
		}
		/* Convert baked D3DFMT_A8R8G8B8 (B,G,R,A bytes in LE) into RGBA bytes for GL upload. */
		px_count = (unsigned long)w * (unsigned long)h;
		for (i = 0; i < px_count; i++)
		{
			pixel32 px = ((pixel32 const *)buf)[i];
			buf[i * 4UL + 0] = (unsigned char)((px >> 16) & 0xFFUL);
			buf[i * 4UL + 1] = (unsigned char)((px >> 8) & 0xFFUL);
			buf[i * 4UL + 2] = (unsigned char)(px & 0xFFUL);
			buf[i * 4UL + 3] = (unsigned char)((px >> 24) & 0xFFUL);
		}
		slot->rgba = buf;
		slot->w = w;
		slot->h = h;
		slot->decoded = TRUE;
		slot->registered_forget_gen = 0xFFFFFFFFUL;
	}

	if (!slot->bmp_inited)
	{
		csmemset(&slot->bmp, 0, sizeof(slot->bmp));
		csmemset(slot->dummy, 0xFF, sizeof(slot->dummy));
		slot->bmp.signature = 'bitm';
		slot->bmp.width = 2;
		slot->bmp.height = 2;
		slot->bmp.depth = 1;
		slot->bmp.type = 0;
		slot->bmp.format = 11;
		slot->bmp.flags = 1;
		slot->bmp.base_address = slot->dummy;
		if (!rasterizer_bitmap_new(&slot->bmp) || !slot->bmp.hardware_format)
			return NULL;
		slot->bmp.width = slot->w;
		slot->bmp.height = slot->h;
		slot->bmp_inited = TRUE;
		slot->registered_forget_gen = 0xFFFFFFFFUL;
	}

	forget_gen = halo_menus_art_forget_generation();
	if (slot->registered_forget_gen != forget_gen && slot->bmp.hardware_format && slot->rgba)
	{
		halo_menus_art_register_rgba(slot->bmp.hardware_format, slot->rgba,
			(unsigned long)slot->w, (unsigned long)slot->h);
		slot->registered_forget_gen = forget_gen;
	}
	return &slot->bmp;
}

static void bridge_draw_9slice(
	struct bitmap_data *bmp,
	short x, short y, short w, short h,
	short src_l, short src_r, short src_t, short src_b,
	short dst_l, short dst_r, short dst_t, short dst_b,
	pixel32 tint)
{
	short sx[4], sy[4], dx[4], dy[4];
	int r, c;

	if (!bmp || !bmp->hardware_format || bmp->width <= 0 || bmp->height <= 0 || w <= 2 || h <= 2)
		return;

	sx[0] = 0; sx[1] = src_l; sx[2] = (short)(bmp->width - src_r); sx[3] = bmp->width;
	sy[0] = 0; sy[1] = src_t; sy[2] = (short)(bmp->height - src_b); sy[3] = bmp->height;
	dx[0] = x; dx[1] = (short)(x + dst_l); dx[2] = (short)(x + w - dst_r); dx[3] = (short)(x + w);
	dy[0] = y; dy[1] = (short)(y + dst_t); dy[2] = (short)(y + h - dst_b); dy[3] = (short)(y + h);

	for (r = 0; r < 3; r++)
	{
		real v0, v1;
		if (dy[r + 1] <= dy[r] || sy[r + 1] <= sy[r])
			continue;
		v0 = (real)sy[r] / (real)bmp->height;
		v1 = (real)sy[r + 1] / (real)bmp->height;
		for (c = 0; c < 3; c++)
		{
			real u0, u1;
			if (dx[c + 1] <= dx[c] || sx[c + 1] <= sx[c])
				continue;
			u0 = (real)sx[c] / (real)bmp->width;
			u1 = (real)sx[c + 1] / (real)bmp->width;
			bridge_draw_bitmap_uv(bmp, dx[c], dy[r], dx[c + 1], dy[r + 1], u0, v0, u1, v1, tint);
		}
	}
}

static void bridge_draw_3slice(
	struct bitmap_data *bmp,
	short x, short y, short w, short h,
	short src_cap, short dst_cap,
	pixel32 tint)
{
	short sx[4], dx[4];
	int c;

	if (!bmp || !bmp->hardware_format || bmp->width <= 0 || bmp->height <= 0 || w <= 2 || h <= 2)
		return;

	sx[0] = 0; sx[1] = src_cap; sx[2] = (short)(bmp->width - src_cap); sx[3] = bmp->width;
	dx[0] = x; dx[1] = (short)(x + dst_cap); dx[2] = (short)(x + w - dst_cap); dx[3] = (short)(x + w);

	for (c = 0; c < 3; c++)
	{
		real u0, u1;
		if (dx[c + 1] <= dx[c] || sx[c + 1] <= sx[c])
			continue;
		u0 = (real)sx[c] / (real)bmp->width;
		u1 = (real)sx[c + 1] / (real)bmp->width;
		bridge_draw_bitmap_uv(bmp, dx[c], y, dx[c + 1], (short)(y + h), u0, 0.0f, u1, 1.0f, tint);
	}
}

static void bridge_draw_3slice_v(
	struct bitmap_data *bmp,
	short x, short y, short w, short h,
	short src_cap, short dst_cap,
	pixel32 tint)
{
	short sy[4], dy[4];
	int r;

	if (!bmp || !bmp->hardware_format || bmp->width <= 0 || bmp->height <= 0 || w <= 2 || h <= 2)
		return;

	sy[0] = 0; sy[1] = src_cap; sy[2] = (short)(bmp->height - src_cap); sy[3] = bmp->height;
	dy[0] = y; dy[1] = (short)(y + dst_cap); dy[2] = (short)(y + h - dst_cap); dy[3] = (short)(y + h);

	for (r = 0; r < 3; r++)
	{
		real v0, v1;
		if (dy[r + 1] <= dy[r] || sy[r + 1] <= sy[r])
			continue;
		v0 = (real)sy[r] / (real)bmp->height;
		v1 = (real)sy[r + 1] / (real)bmp->height;
		bridge_draw_bitmap_uv(bmp, x, dy[r], (short)(x + w), dy[r + 1], 0.0f, v0, 1.0f, v1, tint);
	}
}

/* ---------- UI theme & social widget primitives */

long ui_theme_font(boolean large)
{
	struct scenario;
	struct hud_messaging_parameters_definition;
	extern struct scenario *global_scenario_try_and_get(void);
	extern struct hud_messaging_parameters_definition *hud_msg_def;
	long f = NONE;

	if (!global_scenario_try_and_get())
		return NONE;
	f = tag_loaded('font', large ? "ui\\large_ui" : "ui\\small_ui");
	if (f == NONE)
		f = tag_loaded('font', large ? "ui\\small_ui" : "ui\\large_ui");
	if (f == NONE && hud_msg_def)
		f = hud_get_font_index();
	return f;
}

pixel32 ui_theme_accent_color(void)
{
	return 0xFF38BDF8UL;
}

void firefight_draw_social_box(short x, short y, short w, short h, boolean with_header, real alpha)
{
	struct bitmap_data *bmp;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 tint;

	if (w <= 4 || h <= 4 || clamped_a <= 0.01f)
		return;

	tint = bridge_apply_alpha(0xFFFFFFFFUL, clamped_a);
	bmp = bridge_get_social_ui_bitmap(with_header ? _social_tex_panel_header : _social_tex_panel_plain);
	if (bmp)
	{
		if (with_header)
		{
			short dl = (short)MIN(16L, (long)(w / 3));
			short dr = dl;
			short dt = (short)MIN(30L, (long)(h / 2));
			short db = (short)MIN(14L, (long)((h - dt) / 2));
			bridge_draw_9slice(bmp, x, y, w, h, 32, 32, 60, 28, dl, dr, dt, db, tint);
		}
		else
		{
			short dl = (short)MIN(14L, (long)(w / 3));
			short dr = dl;
			short dt = (short)MIN(14L, (long)(h / 3));
			short db = dt;
			bridge_draw_9slice(bmp, x, y, w, h, 32, 32, 28, 28, dl, dr, dt, db, tint);
		}
		return;
	}

	{
		pixel32 fill = bridge_apply_alpha(0xC00A2649UL, clamped_a);
		pixel32 border = bridge_apply_alpha(0xFF2896FFUL, clamped_a);
		bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
		if (with_header && h > 30)
		{
			bridge_quad((short)(x + 1), (short)(y + 1), (short)(x + w - 1), (short)(y + 28),
				bridge_apply_alpha(0xEE000000UL, clamped_a));
			bridge_quad(x, (short)(y + 28), (short)(x + w), (short)(y + 30), border);
		}
		bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
		bridge_quad(x, (short)(y + h - 1), (short)(x + w), (short)(y + h), border);
		bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
		bridge_quad((short)(x + w - 1), y, (short)(x + w), (short)(y + h), border);
	}
}

void firefight_draw_social_drawer_right(short x, short y, short w, short h, real alpha)
{
	struct bitmap_data *bmp;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 tint;

	if (w <= 4 || h <= 4 || clamped_a <= 0.01f)
		return;

	tint = bridge_apply_alpha(0xFFFFFFFFUL, clamped_a);
	bmp = bridge_get_social_ui_bitmap(_social_tex_drawer_right);
	if (bmp)
	{
		short dl = (short)MIN(16L, (long)(w / 3));
		short dt = (short)MIN(30L, (long)(h / 2));
		short db = (short)MIN(14L, (long)((h - dt) / 2));
		bridge_draw_9slice(bmp, x, y, w, h, 32, 4, 60, 28, dl, 2, dt, db, tint);
		return;
	}

	{
		pixel32 fill = bridge_apply_alpha(0xC00A2649UL, clamped_a);
		pixel32 border = bridge_apply_alpha(0xFF2896FFUL, clamped_a);
		bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
		if (h > 30)
		{
			bridge_quad((short)(x + 1), (short)(y + 1), (short)(x + w), (short)(y + 28),
				bridge_apply_alpha(0xEE000000UL, clamped_a));
			bridge_quad(x, (short)(y + 28), (short)(x + w), (short)(y + 30), border);
		}
		bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
		bridge_quad(x, (short)(y + h - 1), (short)(x + w), (short)(y + h), border);
		bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
	}
}

void firefight_draw_social_side_tab(short x, short y, short w, short h, boolean active, real alpha)
{
	struct bitmap_data *bmp;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 tint;

	if (w <= 2 || h <= 4 || clamped_a <= 0.01f)
		return;

	tint = bridge_apply_alpha(0xFFFFFFFFUL, clamped_a);
	bmp = bridge_get_social_ui_bitmap(active ? _social_tex_side_tab_focus : _social_tex_side_tab_normal);
	if (bmp)
	{
		short cap = (short)MIN(16L, (long)(h / 3));
		bridge_draw_3slice_v(bmp, x, y, w, h, 32, cap, tint);
		return;
	}

	{
		pixel32 fill = bridge_apply_alpha(active ? 0xE81C4775UL : 0xDF041E3AUL, clamped_a);
		pixel32 border = bridge_apply_alpha(active ? 0xFF56C0FFUL : 0xFF2896FFUL, clamped_a);
		bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
		bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
		bridge_quad(x, (short)(y + h - 1), (short)(x + w), (short)(y + h), border);
		bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
	}
}

void firefight_draw_social_pill(short x, short y, short w, short h, boolean active, real alpha)
{
	struct bitmap_data *bmp;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 tint;

	if (w <= 4 || h <= 2 || clamped_a <= 0.01f)
		return;

	tint = bridge_apply_alpha(0xFFFFFFFFUL, clamped_a);
	bmp = bridge_get_social_ui_bitmap(active ? _social_tex_pill_active : _social_tex_pill_normal);
	if (bmp)
	{
		short cap = (short)MIN(10L, (long)(w / 3));
		bridge_draw_3slice(bmp, x, y, w, h, 18, cap, tint);
		return;
	}

	{
		pixel32 fill = bridge_apply_alpha(active ? 0xE8041A36UL : 0xCC4A5868UL, clamped_a);
		pixel32 border = bridge_apply_alpha(active ? 0xFF2896FFUL : 0x883A5268UL, clamped_a);
		bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
		bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
		bridge_quad(x, (short)(y + h - 1), (short)(x + w), (short)(y + h), border);
		bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
		bridge_quad((short)(x + w - 1), y, (short)(x + w), (short)(y + h), border);
	}
}

void firefight_draw_social_button(short x, short y, short w, short h, boolean focused, real alpha)
{
	struct bitmap_data *bmp;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 tint;

	if (w <= 4 || h <= 2 || clamped_a <= 0.01f)
		return;

	tint = bridge_apply_alpha(0xFFFFFFFFUL, clamped_a);
	bmp = bridge_get_social_ui_bitmap(focused ? _social_tex_btn_focus : _social_tex_btn_normal);
	if (bmp)
	{
		short cap = (short)MIN(12L, (long)(w / 3));
		bridge_draw_3slice(bmp, x, y, w, h, 26, cap, tint);
		return;
	}

	{
		pixel32 fill = bridge_apply_alpha(focused ? 0xD8507AA0UL : 0xDF041E3AUL, clamped_a);
		pixel32 border = bridge_apply_alpha(focused ? 0xFF56C0FFUL : 0xFF2896FFUL, clamped_a);
		bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
		bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
		bridge_quad(x, (short)(y + h - 1), (short)(x + w), (short)(y + h), border);
		bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
		bridge_quad((short)(x + w - 1), y, (short)(x + w), (short)(y + h), border);
	}
}

void firefight_draw_social_divider(short x0, short y0, short x1, short height, real alpha)
{
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 col;
	short h = (height > 0) ? height : 1;

	if (x1 <= x0 || clamped_a <= 0.01f)
		return;
	col = bridge_apply_alpha(0xFF2896FFUL, clamped_a);
	bridge_quad(x0, y0, x1, (short)(y0 + h), col);
}

void firefight_draw_social_panel(short x, short y, short w, short h, real alpha)
{
	firefight_draw_social_box(x, y, w, h, FALSE, alpha);
}

void firefight_draw_social_header(short x, short y, short w, short h, boolean gold_accent, real alpha)
{
	pixel32 fill = bridge_apply_alpha(gold_accent ? 0xEA183B66UL : 0xE60B2038UL, alpha);
	pixel32 border = bridge_apply_alpha(gold_accent ? 0xFF56D4FFUL : 0xFF2896FFUL, alpha);
	pixel32 accent_rule = bridge_apply_alpha(gold_accent ? 0xFFFFD040UL : 0xFF2896FFUL, alpha);

	if (w <= 4 || h <= 2 || alpha <= 0.01f)
		return;

	bridge_quad(x, y, (short)(x + w), (short)(y + h), fill);
	bridge_quad(x, y, (short)(x + w), (short)(y + 1), border);
	bridge_quad(x, y, (short)(x + 1), (short)(y + h), border);
	bridge_quad((short)(x + w - 1), y, (short)(x + w), (short)(y + h), border);
	bridge_quad(x, (short)(y + h - 2), (short)(x + w), (short)(y + h), accent_rule);
}

void firefight_draw_social_icon(short icon_index, short x, short y, short size, pixel32 tint_argb)
{
	struct bitmap_data *bmp;
	real u0, v0, u1, v1;
	short col, row;

	if (icon_index < 0 || icon_index >= (SOCIAL_ICON_COLS * SOCIAL_ICON_ROWS) || size <= 1)
		return;
	bmp = bridge_get_social_ui_bitmap(_social_tex_icons);
	if (!bmp || !bmp->hardware_format || bmp->width <= 0 || bmp->height <= 0)
		return;

	col = icon_index % SOCIAL_ICON_COLS;
	row = icon_index / SOCIAL_ICON_COLS;
	u0 = (real)(col * SOCIAL_ICON_CELL_SIZE) / (real)bmp->width;
	v0 = (real)(row * SOCIAL_ICON_CELL_SIZE) / (real)bmp->height;
	u1 = (real)((col + 1) * SOCIAL_ICON_CELL_SIZE) / (real)bmp->width;
	v1 = (real)((row + 1) * SOCIAL_ICON_CELL_SIZE) / (real)bmp->height;
	bridge_draw_bitmap_uv(bmp, x, y, (short)(x + size), (short)(y + size), u0, v0, u1, v1, tint_argb);
}

void firefight_draw_edge_gradient_dim(short screen_w, short screen_h, short blade_edge_x, boolean from_left, real progress)
{
	real p = PIN(progress, 0.0f, 1.0f);
	short span_x0, span_x1, span_w, i;
	const short steps = 24;
	pixel32 acc = ui_theme_accent_color();
	pixel32 col_edge, col_far, seam_col, halo_col;

	if (p <= 0.01f || screen_w <= 0 || screen_h <= 0)
		return;

	col_edge = bridge_apply_alpha(0xF202060EUL, p);
	col_far = bridge_apply_alpha(0x7802060EUL, p);

	if (from_left)
	{
		span_x0 = (short)PIN(blade_edge_x, 0, screen_w);
		span_x1 = screen_w;
	}
	else
	{
		span_x0 = 0;
		span_x1 = (short)PIN(blade_edge_x, 0, screen_w);
	}
	span_w = (short)(span_x1 - span_x0);

	if (span_w > 2)
	{
		for (i = 0; i < steps; i++)
		{
			short sx0 = (short)(span_x0 + (long)i * span_w / steps);
			short sx1 = (short)(span_x0 + (long)(i + 1) * span_w / steps);
			real frac = ((real)i + 0.5f) / (real)steps;
			real t = from_left ? frac : (1.0f - frac);
			real ease = 1.0f - (1.0f - t) * (1.0f - t);
			pixel32 band_col;

			if (sx1 <= sx0)
				continue;
			band_col = bridge_lerp_argb(col_edge, col_far, ease);
			bridge_quad(sx0, 0, sx1, screen_h, band_col);
		}
	}

	if (blade_edge_x > 2 && blade_edge_x < (short)(screen_w - 2))
	{
		halo_col = bridge_apply_alpha(acc, p * 0.24f);
		seam_col = bridge_apply_alpha(acc, p * 0.92f);
		if (from_left)
		{
			bridge_quad(blade_edge_x, 0, (short)MIN(screen_w, blade_edge_x + 6), screen_h, halo_col);
			bridge_quad(blade_edge_x, 0, (short)MIN(screen_w, blade_edge_x + 2), screen_h, seam_col);
		}
		else
		{
			bridge_quad((short)MAX(0, blade_edge_x - 6), 0, blade_edge_x, screen_h, halo_col);
			bridge_quad((short)MAX(0, blade_edge_x - 2), 0, blade_edge_x, screen_h, seam_col);
		}
	}
}

/* ---------- dynamic LRU cache for streamed nameplates & composed emblems */

#define BRIDGE_NP_CACHE_SLOTS 16
#define BRIDGE_EMB_CACHE_SLOTS 24

struct bridge_np_slot
{
	boolean used;
	short id;
	unsigned long last_use_ms;
	unsigned long w;
	unsigned long h;
	unsigned char *rgba;
	boolean bmp_inited;
	unsigned long registered_forget_gen;
	struct bitmap_data bmp;
	unsigned char dummy[16];
};

struct bridge_emb_slot
{
	boolean used;
	unsigned long long key;
	unsigned long last_use_ms;
	unsigned char *rgba;
	boolean bmp_inited;
	unsigned long registered_forget_gen;
	struct bitmap_data bmp;
	unsigned char dummy[16];
};

static struct bridge_np_slot s_np_cache[BRIDGE_NP_CACHE_SLOTS];
static struct bridge_emb_slot s_emb_cache[BRIDGE_EMB_CACHE_SLOTS];
static unsigned long s_np_miss_ms[FIREFIGHT_NAMEPLATE_MAX_ID + 1];

static pixel32 const k_bridge_emblem_argb[FIREFIGHT_EMBLEM_COLOR_COUNT] = {
	0xFFECECECUL, 0xFF26262AUL, 0xFFD62B2BUL, 0xFF245EE0UL,
	0xFF7E848CUL, 0xFFF0C829UL, 0xFF33A63CUL, 0xFFF278B0UL,
	0xFF853CC4UL, 0xFF29D4E6UL, 0xFF1F42A6UL, 0xFFF0801FUL,
	0xFF1F968CUL, 0xFF5E8049UL, 0xFF754E30UL, 0xFFC7B080UL,
	0xFF821C26UL, 0xFFF0736BUL
};

static boolean bridge_ensure_slot_bmp(
	struct bitmap_data *bmp,
	unsigned char dummy[16],
	boolean *inited,
	unsigned long *reg_gen,
	unsigned long w,
	unsigned long h,
	unsigned char const *rgba)
{
	unsigned long forget_gen;

	if (!rgba || w == 0 || h == 0)
		return FALSE;

	if (!*inited)
	{
		csmemset(bmp, 0, sizeof(*bmp));
		csmemset(dummy, 0xFF, 16);
		bmp->signature = 'bitm';
		bmp->width = 2;
		bmp->height = 2;
		bmp->depth = 1;
		bmp->type = 0;
		bmp->format = 11;
		bmp->flags = 1;
		bmp->base_address = dummy;
		if (!rasterizer_bitmap_new(bmp) || !bmp->hardware_format)
			return FALSE;
		bmp->width = (short)w;
		bmp->height = (short)h;
		*inited = TRUE;
		*reg_gen = 0xFFFFFFFFUL;
	}

	forget_gen = halo_menus_art_forget_generation();
	if (*reg_gen != forget_gen && bmp->hardware_format)
	{
		halo_menus_art_register_rgba(bmp->hardware_format, rgba, w, h);
		*reg_gen = forget_gen;
	}
	return bmp->hardware_format != NULL;
}

void firefight_draw_mcc_nameplate(
	short x0, short y0, short x1, short y1,
	short nameplate_id, pixel32 armor_accent, real alpha)
{
	short id = (short)PIN(nameplate_id, 0, FIREFIGHT_NAMEPLATE_MAX_ID);
	short w = (short)(x1 - x0);
	short h = (short)(y1 - y0);
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	pixel32 border_col;
	unsigned long now_ms;
	int i, found = -1, empty = -1, oldest = 0;

	if (w <= 8 || h <= 6 || clamped_a <= 0.01f)
		return;

	border_col = ((armor_accent & 0x00FFFFFFUL) != 0)
		? (0xFF000000UL | (armor_accent & 0x00FFFFFFUL))
		: 0xFF38BDF8UL;
	now_ms = system_milliseconds();

	for (i = 0; i < BRIDGE_NP_CACHE_SLOTS; i++)
	{
		if (s_np_cache[i].used && s_np_cache[i].id == id)
		{
			found = i;
			break;
		}
		if (!s_np_cache[i].used && empty < 0)
			empty = i;
		if (s_np_cache[i].used && s_np_cache[i].last_use_ms < s_np_cache[oldest].last_use_ms)
			oldest = i;
	}

	if (found < 0 && (s_np_miss_ms[id] == 0 || (now_ms - s_np_miss_ms[id]) >= 15000UL))
	{
		char np_path[512];
		np_path[0] = '\0';
		if (faber_hook_get_cached_cosmetic_paths((int)id, np_path, sizeof(np_path), NULL, 0, NULL, 0) &&
			np_path[0])
		{
			unsigned long nw = 0, nh = 0;
			unsigned char *rgba = faber_hook_decode_png_file(np_path, &nw, &nh);
			if (rgba && nw > 0 && nh > 0)
			{
				int slot_idx = (empty >= 0) ? empty : oldest;
				struct bridge_np_slot *sl = &s_np_cache[slot_idx];
				if (sl->rgba)
					faber_hook_free_image(sl->rgba);
				sl->used = TRUE;
				sl->id = id;
				sl->w = nw;
				sl->h = nh;
				sl->rgba = rgba;
				sl->registered_forget_gen = 0xFFFFFFFFUL;
				if (sl->bmp_inited)
					sl->bmp.width = (short)nw, sl->bmp.height = (short)nh;
				s_np_miss_ms[id] = 0;
				found = slot_idx;
			}
		}
		if (found < 0)
		{
			s_np_miss_ms[id] = now_ms ? now_ms : 1UL;
			faber_hook_request_cosmetics_sync((int)id);
		}
	}

	if (found >= 0)
	{
		struct bridge_np_slot *sl = &s_np_cache[found];
		sl->last_use_ms = now_ms;
		if (bridge_ensure_slot_bmp(&sl->bmp, sl->dummy, &sl->bmp_inited, &sl->registered_forget_gen,
			sl->w, sl->h, sl->rgba))
		{
			bridge_draw_bitmap_uv(&sl->bmp, x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f,
				bridge_apply_alpha(0xFFFFFFFFUL, clamped_a));
			return;
		}
	}

	{
		pixel32 bg_left = 0xE60B1828UL;
		pixel32 bg_right = bridge_lerp_argb(0xE6050D1CUL, border_col, 0.16f);
		short b;
		for (b = 0; b < 4; b++)
		{
			short bx0 = (short)(x0 + (w * b) / 4);
			short bx1 = (b == 3) ? x1 : (short)(x0 + (w * (b + 1)) / 4);
			bridge_quad(bx0, y0, bx1, y1, bridge_apply_alpha(bridge_lerp_argb(bg_left, bg_right, (real)b / 3.0f), clamped_a));
		}
		bridge_quad(x0, y0, x1, (short)(y0 + 1), bridge_apply_alpha(border_col, clamped_a * 0.7f));
		bridge_quad(x0, (short)(y1 - 1), x1, y1, bridge_apply_alpha(border_col, clamped_a * 0.7f));
	}
}

void firefight_draw_player_emblem(
	short x0, short y0, short size,
	struct firefight_emblem_info const *emblem, real alpha)
{
	struct firefight_emblem_info def_emb = { 0, 1, TRUE, 11, 0, 3, 0 };
	struct firefight_emblem_info const *e = emblem ? emblem : &def_emb;
	short fg_id = (short)PIN(e->foreground, 0, FIREFIGHT_EMBLEM_FOREGROUND_COUNT - 1);
	short bg_id = (short)PIN(e->background, 0, FIREFIGHT_EMBLEM_BACKGROUND_COUNT - 1);
	boolean sec = e->secondary_layer ? TRUE : FALSE;
	short c_pri = (short)PIN(e->primary_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	short c_sec = (short)PIN(e->secondary_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	short c_bg = (short)PIN(e->background_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	unsigned long long key = ((unsigned long long)fg_id << 36) | ((unsigned long long)bg_id << 30) |
		((sec ? 1ULL : 0ULL) << 28) | ((unsigned long long)c_pri << 16) |
		((unsigned long long)c_sec << 8) | (unsigned long long)c_bg;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);
	unsigned long now_ms = system_milliseconds();
	int i, found = -1, empty = -1, oldest = 0;

	if (size <= 2 || clamped_a <= 0.01f)
		return;

	for (i = 0; i < BRIDGE_EMB_CACHE_SLOTS; i++)
	{
		if (s_emb_cache[i].used && s_emb_cache[i].key == key)
		{
			found = i;
			break;
		}
		if (!s_emb_cache[i].used && empty < 0)
			empty = i;
		if (s_emb_cache[i].used && s_emb_cache[i].last_use_ms < s_emb_cache[oldest].last_use_ms)
			oldest = i;
	}

	if (found < 0)
	{
		static unsigned long long s_last_emb_miss_key = 0;
		static unsigned long s_last_emb_miss_ms = 0;
		int throttled = (s_last_emb_miss_key == key && (now_ms - s_last_emb_miss_ms) < 1000UL);
		char fg_path[512], bg_path[512];
		fg_path[0] = '\0';
		bg_path[0] = '\0';
		if (!throttled &&
			faber_hook_get_cached_cosmetic_paths(0, NULL, 0, fg_path, sizeof(fg_path), bg_path, sizeof(bg_path)) &&
			(fg_path[0] || bg_path[0]))
		{
			int too_small = 0;
			unsigned char *rgba = faber_hook_compose_emblem_64(
				fg_path, bg_path, (int)fg_id, (int)bg_id, sec ? 1 : 0, (int)c_pri, (int)c_sec, (int)c_bg, &too_small);
			if (rgba)
			{
				int slot_idx = (empty >= 0) ? empty : oldest;
				struct bridge_emb_slot *sl = &s_emb_cache[slot_idx];
				if (sl->rgba)
					faber_hook_free_image(sl->rgba);
				sl->used = TRUE;
				sl->key = key;
				sl->rgba = rgba;
				sl->registered_forget_gen = 0xFFFFFFFFUL;
				if (sl->bmp_inited)
					sl->bmp.width = 64, sl->bmp.height = 64;
				found = slot_idx;
				s_last_emb_miss_key = 0;
			}
			else
			{
				s_last_emb_miss_key = key;
				s_last_emb_miss_ms = now_ms;
				if (too_small)
					faber_hook_request_cosmetics_sync(0);
			}
		}
	}

	if (found >= 0)
	{
		struct bridge_emb_slot *sl = &s_emb_cache[found];
		sl->last_use_ms = now_ms;
		if (bridge_ensure_slot_bmp(&sl->bmp, sl->dummy, &sl->bmp_inited, &sl->registered_forget_gen,
			64UL, 64UL, sl->rgba))
		{
			bridge_draw_bitmap_uv(&sl->bmp, x0, y0, (short)(x0 + size), (short)(y0 + size), 0.0f, 0.0f, 1.0f, 1.0f,
				bridge_apply_alpha(0xFFFFFFFFUL, clamped_a));
			return;
		}
	}

	{
		short pad = (short)MAX(2, (int)(size / 5));
		bridge_quad(x0, y0, (short)(x0 + size), (short)(y0 + size),
			bridge_apply_alpha(k_bridge_emblem_argb[c_bg], clamped_a));
		bridge_quad((short)(x0 + pad), (short)(y0 + pad), (short)(x0 + size - pad), (short)(y0 + size - pad),
			bridge_apply_alpha(k_bridge_emblem_argb[c_pri], clamped_a));
		if (sec && size >= 10)
		{
			short inner = (short)(size / 3);
			bridge_quad((short)(x0 + inner), (short)(y0 + inner), (short)(x0 + size - inner), (short)(y0 + size - inner),
				bridge_apply_alpha(k_bridge_emblem_argb[c_sec], clamped_a));
		}
	}
}

static void bridge_set_px_rgba(unsigned char *rgba, int idx, int r, int g, int b, int a)
{
	rgba[idx * 4 + 0] = (unsigned char)PIN(r, 0, 255);
	rgba[idx * 4 + 1] = (unsigned char)PIN(g, 0, 255);
	rgba[idx * 4 + 2] = (unsigned char)PIN(b, 0, 255);
	rgba[idx * 4 + 3] = (unsigned char)PIN(a, 0, 255);
}

void firefight_draw_mcc_rank_shield(
	short x0, short y0, short size,
	pixel32 accent, real alpha)
{
	static unsigned char s_shield_rgba[64 * 64 * 4];
	static unsigned char s_shield_dummy[16];
	static struct bitmap_data s_shield_bmp;
	static boolean s_shield_pix_ready = FALSE;
	static boolean s_shield_bmp_inited = FALSE;
	static unsigned long s_shield_reg_gen = 0xFFFFFFFFUL;
	real clamped_a = PIN(alpha, 0.0f, 1.0f);

	(void)accent;
	if (size <= 4 || clamped_a <= 0.01f)
		return;

	if (!s_shield_pix_ready)
	{
		int py, px;
		csmemset(s_shield_rgba, 0, sizeof(s_shield_rgba));
		for (py = 0; py < 64; py++)
		{
			real ny = ((real)py + 0.5f) / 32.0f - 1.0f; /* -1 top .. +1 bottom */
			/* Heraldic MCC shield half-width envelope */
			real hw_outer;
			real hw_bevel;
			real hw_inner;
			if (ny < -0.84f || ny > 0.90f)
				continue;
			if (ny < 0.08f)
			{
				hw_outer = 0.78f;
			}
			else
			{
				real t = (ny - 0.08f) / 0.82f;
				hw_outer = 0.78f * (1.0f - t * t);
			}
			hw_bevel = hw_outer - 0.11f;
			hw_inner = hw_outer - 0.22f;

			for (px = 0; px < 64; px++)
			{
				real nx = ((real)px + 0.5f) / 32.0f - 1.0f;
				real ax = (nx < 0.0f) ? -nx : nx;
				int idx = py * 64 + px;
				boolean in_inner_y = (ny >= -0.64f && ny <= 0.66f);
				boolean in_bevel_y = (ny >= -0.74f && ny <= 0.78f);

				if (ax > hw_outer)
					continue;

				if (in_inner_y && ax <= hw_inner)
				{
					/* Recessed dark navy/slate shield cavity */
					real gt = (ny + 0.64f) / 1.30f;
					int r = (int)(16.0f + gt * 12.0f);
					int g = (int)(30.0f + gt * 18.0f);
					int b = (int)(54.0f + gt * 26.0f);

					/* Subtle metallic top diamond star inside cavity */
					{
						real sy = ny + 0.28f;
						real asy = (sy < 0.0f) ? -sy : sy;
						if (ax + asy <= 0.20f)
						{
							r = 248; g = 212; b = 112;
						}
						else if (ax + asy <= 0.25f)
						{
							r = 168; g = 132; b = 60;
						}
					}

					/* Crisp centered chevron bar inside cavity */
					{
						real chev_y = ny - (0.28f - ax * 0.62f);
						real achev = (chev_y < 0.0f) ? -chev_y : chev_y;
						if (ax <= 0.36f && achev <= 0.095f)
						{
							int hi = (chev_y < 0.0f) ? 24 : -18;
							r = 238 + hi; g = 192 + hi; b = 86 + hi / 2;
						}
						else if (ax <= 0.39f && achev <= 0.135f)
						{
							r = 130; g = 98; b = 38;
						}
					}
					bridge_set_px_rgba(s_shield_rgba, idx, r, g, b, 255);
				}
				else if (in_bevel_y && ax <= hw_bevel)
				{
					/* Brushed steel-silver beveled rim with top-left specular */
					real spec = 0.55f - 0.32f * ny - 0.22f * nx;
					int lum = (int)(152.0f + spec * 88.0f);
					if (lum < 96) lum = 96;
					if (lum > 246) lum = 246;
					bridge_set_px_rgba(s_shield_rgba, idx, lum, lum + 5, lum + 14, 255);
				}
				else
				{
					/* Crisp dark metallic outer contour */
					bridge_set_px_rgba(s_shield_rgba, idx, 22, 30, 44, 240);
				}
			}
		}
		s_shield_pix_ready = TRUE;
	}

	if (bridge_ensure_slot_bmp(&s_shield_bmp, s_shield_dummy, &s_shield_bmp_inited, &s_shield_reg_gen,
		64UL, 64UL, s_shield_rgba))
	{
		bridge_draw_bitmap_uv(&s_shield_bmp, x0, y0, (short)(x0 + size), (short)(y0 + size),
			0.0f, 0.0f, 1.0f, 1.0f, bridge_apply_alpha(0xFFFFFFFFUL, clamped_a));
		return;
	}

	/* Software/no-texture fallback */
	bridge_quad(x0, y0, (short)(x0 + size), (short)(y0 + size), bridge_apply_alpha(0xFFC8D4E4UL, clamped_a));
	bridge_quad((short)(x0 + 2), (short)(y0 + 2), (short)(x0 + size - 2), (short)(y0 + size - 2),
		bridge_apply_alpha(0xFF14243EUL, clamped_a));
	bridge_quad((short)(x0 + size / 3), (short)(y0 + size / 3), (short)(x0 + (size * 2) / 3), (short)(y0 + (size * 2) / 3),
		bridge_apply_alpha(0xFFEAC054UL, clamped_a));
}

/* ---------- stats, identity, clan & country bridge */

static char const *const s_bridge_country_codes[FIREFIGHT_NAMEPLATE_FLAG_COUNT] =
{
	"AU", "NZ", "US", "UK", "CA", "JP", "DE", "FR", "BR", "MX", "SE", "KR",
	"IE", "SC", "ES", "IT", "NL", "PL", "NO", "FI", "AR", "CL", "PH", "ZA"
};

static char s_bridge_clan_tag[8] = "";
static boolean s_bridge_clan_loaded = FALSE;

void firefight_stats_get_api_base_url(char *out_base, size_t base_sz)
{
	char const *cfg;
	size_t len;

	if (!out_base || base_sz == 0)
		return;
	cfg = config_string("stats.api_url");
	while (cfg && *cfg == ' ')
		cfg++;
	if (!cfg || !cfg[0] || strncmp(cfg, "https://", 8) != 0 || cfg[8] == '\0')
		cfg = "https://halostats.cc";
	snprintf(out_base, base_sz, "%s", cfg);
	len = strlen(out_base);
	while (len > 8 && (out_base[len - 1] == '/' || out_base[len - 1] == ' '))
		out_base[--len] = '\0';
}

boolean firefight_stats_build_signed_headers_ex(
	char const *method,
	char const *api_path,
	char const *body,
	char *out_headers,
	size_t out_size)
{
	char const *req_method = (method && method[0]) ? method : "POST";
	return faber_hook_build_signed_headers(req_method, api_path, body ? body : "", out_headers, out_size) ? TRUE : FALSE;
}

boolean firefight_stats_build_signed_headers(
	char const *path,
	char const *body,
	char *out_headers,
	size_t headers_sz)
{
	return firefight_stats_build_signed_headers_ex("POST", path, body, out_headers, headers_sz);
}

void firefight_stats_get_player_id(long profile_index, char *out_id, size_t id_size)
{
	(void)profile_index;
	if (!out_id || id_size == 0)
		return;
	out_id[0] = '\0';
#ifdef HALO_WINDOWS
	if (fl_loader_is_ready())
	{
		struct fl_profile_view prof;
		if (fl_loader_get_profile(&prof) && prof.player_id[0])
		{
			snprintf(out_id, id_size, "%s", prof.player_id);
			return;
		}
	}
#endif
	{
		char pid[24] = "", key[40] = "";
		if (faber_hook_get_identity(pid, sizeof(pid), key, sizeof(key)) && pid[0])
		{
			snprintf(out_id, id_size, "%s", pid);
			return;
		}
	}
	snprintf(out_id, id_size, "%s", "0000000000000000");
}

void firefight_stats_get_friend_code(long profile_index, char *out_code, size_t code_sz)
{
	char pid[32];
	size_t len, i, out_i = 0;

	if (!out_code || code_sz == 0)
		return;
	out_code[0] = '\0';
#ifdef HALO_WINDOWS
	if (fl_loader_is_ready())
	{
		char buf[32] = "";
		if (fl_loader_get_extra_cosmetic("friend_code", buf, sizeof(buf)) && buf[0])
		{
			snprintf(out_code, code_sz, "%s", buf);
			return;
		}
	}
#endif
	firefight_stats_get_player_id(profile_index, pid, sizeof(pid));
	len = strlen(pid);
	for (i = 0; i < len && i < 8 && out_i + 2 < code_sz; i++)
	{
		if (i == 4 && out_i + 2 < code_sz)
			out_code[out_i++] = '-';
		out_code[out_i++] = (char)toupper((unsigned char)pid[i]);
	}
	out_code[out_i] = '\0';
}

void firefight_stats_get_emblem(long profile_index, struct firefight_emblem_info *out_emblem)
{
	(void)profile_index;
	if (!out_emblem)
		return;
	csmemset(out_emblem, 0, sizeof(*out_emblem));
	out_emblem->foreground = 0;
	out_emblem->background = 1;
	out_emblem->secondary_layer = TRUE;
	out_emblem->primary_color = 11;
	out_emblem->secondary_color = 0;
	out_emblem->background_color = 3;
	out_emblem->nameplate = 0;
	{
		struct faber_game_profile prof;
		if (faber_hook_get_profile(&prof))
		{
			out_emblem->foreground = (short)PIN(prof.fg, 0, FIREFIGHT_EMBLEM_FOREGROUND_COUNT - 1);
			out_emblem->background = (short)PIN(prof.bg, 0, FIREFIGHT_EMBLEM_BACKGROUND_COUNT - 1);
			out_emblem->secondary_layer = prof.secondary_layer ? TRUE : FALSE;
			out_emblem->primary_color = (short)PIN(prof.primary_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
			out_emblem->secondary_color = (short)PIN(prof.secondary_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
			out_emblem->background_color = (short)PIN(prof.background_color, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
			out_emblem->nameplate = (short)PIN(prof.nameplate, 0, FIREFIGHT_NAMEPLATE_MAX_ID);
		}
	}
}

short firefight_stats_get_country_code_idx(long profile_index)
{
	(void)profile_index;
	{
		struct faber_game_profile prof;
		int i;
		if (faber_hook_get_profile(&prof) && prof.country[0])
		{
			for (i = 0; i < FIREFIGHT_NAMEPLATE_FLAG_COUNT; i++)
			{
				if (_stricmp(prof.country, s_bridge_country_codes[i]) == 0)
					return (short)i;
			}
		}
	}
	return 0;
}

char const *firefight_stats_country_code_str(short country_idx)
{
	return s_bridge_country_codes[PIN(country_idx, 0, FIREFIGHT_NAMEPLATE_FLAG_COUNT - 1)];
}

void firefight_stats_get_clan_tag(long profile_index, char *out_tag, size_t tag_sz)
{
	(void)profile_index;
	if (!out_tag || tag_sz == 0)
		return;
	if (!s_bridge_clan_loaded)
	{
		char clan_path[512];
		FILE *fp;
		s_bridge_clan_loaded = TRUE;
		s_bridge_clan_tag[0] = '\0';
		snprintf(clan_path, sizeof(clan_path), "%s/social_clan.txt", faber_hook_data_dir());
		fp = fopen(clan_path, "r");
		if (fp)
		{
			char raw[16] = "";
			if (fgets(raw, sizeof(raw), fp))
			{
				char clean[8];
				size_t i, j = 0;
				for (i = 0; raw[i] && j < 4; i++)
				{
					unsigned char c = (unsigned char)raw[i];
					if (isalnum(c))
						clean[j++] = (char)toupper(c);
				}
				clean[j] = '\0';
				snprintf(s_bridge_clan_tag, sizeof(s_bridge_clan_tag), "%s", clean);
			}
			fclose(fp);
		}
		if (!s_bridge_clan_tag[0])
		{
			struct faber_game_profile prof;
			if (faber_hook_get_profile(&prof) && prof.clan_tag[0])
			{
				char clean[8];
				size_t i, j = 0;
				for (i = 0; prof.clan_tag[i] && j < 4; i++)
				{
					unsigned char c = (unsigned char)prof.clan_tag[i];
					if (isalnum(c))
						clean[j++] = (char)toupper(c);
				}
				clean[j] = '\0';
				snprintf(s_bridge_clan_tag, sizeof(s_bridge_clan_tag), "%s", clean);
			}
		}
	}
	snprintf(out_tag, tag_sz, "%s", s_bridge_clan_tag);
}

void firefight_stats_set_clan_tag(long profile_index, char const *tag)
{
	char clean[8];
	char clan_path[512];
	char const *dir = faber_hook_data_dir();
	size_t i, j = 0;
	FILE *fp;

	(void)profile_index;
	s_bridge_clan_loaded = TRUE;
	if (tag)
	{
		for (i = 0; tag[i] && j < 4; i++)
		{
			unsigned char c = (unsigned char)tag[i];
			if (isalnum(c))
				clean[j++] = (char)toupper(c);
		}
	}
	clean[j] = '\0';
	snprintf(s_bridge_clan_tag, sizeof(s_bridge_clan_tag), "%s", clean);
#ifdef _WIN32
	if (strcmp(dir, ".") != 0)
		_mkdir(dir);
#endif
	snprintf(clan_path, sizeof(clan_path), "%s/social_clan.txt", dir);
	fp = fopen(clan_path, "w");
	if (fp)
	{
		fprintf(fp, "%s\n", s_bridge_clan_tag);
		fclose(fp);
	}
}

/* ---------- remote Spartan/Elite Service Record inspection modal */

static short s_rp_hover_x = -1;
static short s_rp_hover_y = -1;

static void bridge_modal_widen(wchar_t *dst, size_t cap, char const *src)
{
	size_t i = 0;
	if (!dst || cap == 0)
		return;
	if (src)
	{
		for (; src[i] && i + 1 < cap; i++)
			dst[i] = (wchar_t)(unsigned char)src[i];
	}
	dst[i] = 0;
}

static void bridge_modal_draw_text(
	short x0, short x1, real mid_y,
	long font_tag, real scale,
	short just, real_argb_color const *col,
	wchar_t const *wide)
{
	rectangle2d measure_bounds, text_bounds, cursor_bounds, draw_bounds, clip_rect;
	real avail_w;
	real raw_w;
	short cap_mid, draw_y, draw_x;
	short screen_w = (short)halo_screen_width();
	real use_scale = scale;

	if (font_tag == NONE || !wide || !wide[0] || x1 <= x0)
		return;

	avail_w = (real)(x1 - x0);
	measure_bounds.x0 = 0;
	measure_bounds.y0 = 0;
	measure_bounds.x1 = 2048;
	measure_bounds.y1 = 128;
	csmemset(&text_bounds, 0, sizeof(text_bounds));
	csmemset(&cursor_bounds, 0, sizeof(cursor_bounds));

	draw_string_set_draw_mode(font_tag, NONE, 0, 0, col);
	rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
	draw_unicode_string_compute_bounds(&measure_bounds, wide, &text_bounds, &cursor_bounds);

	raw_w = (real)MAX(1, (int)(text_bounds.x1 - text_bounds.x0));
	if (raw_w * use_scale > avail_w)
		use_scale = MAX(0.35f, avail_w / raw_w);

	cap_mid = (short)((text_bounds.y0 + text_bounds.y1) / 2);
	if (cap_mid <= 0)
		cap_mid = 8;

	if (just == 2)
		draw_x = (short)(x0 + (avail_w - raw_w * use_scale) * 0.5f + 0.5f);
	else if (just == 1)
		draw_x = (short)(x1 - raw_w * use_scale + 0.5f);
	else
		draw_x = x0;

	draw_y = (short)(mid_y - (real)cap_mid * use_scale + 0.5f);
	draw_bounds.x0 = (short)MAX(0, (int)draw_x - (text_bounds.x0 > 0 ? text_bounds.x0 : 0));
	draw_bounds.y0 = draw_y;
	draw_bounds.x1 = (short)(draw_bounds.x0 + MAX((short)(raw_w + 32.0f), (short)(avail_w / use_scale) + 32));
	draw_bounds.y1 = (short)(draw_y + 48);

	clip_rect.x0 = (short)MAX(0, (int)x0 - 2);
	clip_rect.y0 = (short)MAX(0, (int)draw_y - 4);
	clip_rect.x1 = (short)MIN((int)screen_w, (int)x1 + 2);
	clip_rect.y1 = (short)MIN(480, (int)draw_y + 48);
	if (clip_rect.x1 <= clip_rect.x0 || clip_rect.y1 <= clip_rect.y0)
		return;

	rasterizer_text_set_scale(use_scale, (real)draw_x, (real)draw_y);
	draw_string_set_draw_mode(font_tag, NONE, 0, 0, col);
	rasterizer_draw_unicode_string(&draw_bounds, &clip_rect, NULL, 0, wide);
	rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
}

void faber_social_draw_remote_profile_modal(void)
{
	struct faber_remote_profile const *rp = faber_social_get_cached_profile();
	long large_font, small_font;
	real_argb_color lbl_col = { 1.0f, 0.45f, 0.78f, 1.0f };
	real_argb_color white_col = { 1.0f, 0.96f, 0.98f, 1.0f };
	real_argb_color gold_col = { 1.0f, 1.0f, 0.80f, 0.28f };
	real_argb_color green_col = { 1.0f, 0.35f, 0.92f, 0.55f };
	real_argb_color muted_col = { 1.0f, 0.68f, 0.78f, 0.90f };
	short screen_left, screen_right;

	if (!rp || (!rp->loaded && !rp->loading))
		return;

	large_font = ui_theme_font(TRUE);
	small_font = ui_theme_font(FALSE);
	if (small_font == NONE || large_font == NONE)
		return;

	screen_left = (short)(-(halo_screen_width() - 640) / 2);
	screen_right = (short)(640 + (halo_screen_width() - 640) / 2);
	bridge_quad(screen_left, 0, screen_right, 480, 0xE4020710UL);

	bridge_quad(60, 44, 580, 436, 0xF6040C18UL);
	firefight_draw_social_box(58, 42, 524, 396, TRUE, 0.99f);

	if (!rp->loaded)
	{
		bridge_modal_draw_text(70, 570, 220.0f, large_font, 0.85f, 2, &lbl_col,
			L"LOADING REMOTE SPARTAN PROFILE...");
	}
	else
	{
		char buf[96];
		wchar_t wb[96];
		long hrs = rp->total_seconds / 3600L;
		long mins = (rp->total_seconds % 3600L) / 60L;

		firefight_draw_mcc_nameplate(70, 52, 430, 88, rp->emblem.nameplate, 0xFF2896FFUL, 1.0f);
		firefight_draw_player_emblem(76, 57, 26, &rp->emblem, 1.0f);
		snprintf(buf, sizeof(buf), "%s  [%s]", rp->gamertag, firefight_stats_country_code_str(rp->country_idx));
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(112, 424, 70.0f, large_font, 0.78f, 0, &white_col, wb);

		bridge_modal_widen(wb, NUMBEROF(wb), rp->activity[0] ? rp->activity : (rp->online ? "Online" : "Offline"));
		bridge_modal_draw_text(436, 572, 62.0f, small_font, 0.66f, 0,
			rp->online ? &green_col : &muted_col, wb);
		snprintf(buf, sizeof(buf), "CODE: %s", rp->friend_code);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(436, 572, 78.0f, small_font, 0.62f, 0, &lbl_col, wb);

		/* Armor identity card */
		bridge_quad(70, 96, 214, 344, 0xCC061120UL);
		firefight_draw_social_box(70, 96, 144, 248, FALSE, 0.96f);
		firefight_draw_player_emblem(110, 144, 64, &rp->emblem, 1.0f);
		snprintf(buf, sizeof(buf), "%s", (rp->armor.species == _faber_species_elite) ? "SANGHEILI ELITE" : "SPARTAN-II");
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(74, 210, 232.0f, small_font, 0.66f, 2, &gold_col, wb);
		snprintf(buf, sizeof(buf), "VISOR STYLE #%d", (int)rp->armor.visor_style + 1);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(74, 210, 256.0f, small_font, 0.60f, 2, &lbl_col, wb);

		/* Creator-tool identity metrics on OpenForge; positive career metrics elsewhere */
		bridge_quad(222, 96, 570, 344, 0xCC061120UL);
		firefight_draw_social_box(222, 96, 348, 248, FALSE, 0.96f);
#ifdef OPENFORGE_BUILD
		bridge_modal_draw_text(232, 562, 118.0f, small_font, 0.68f, 0, &gold_col,
			L"OPENFORGE CREATOR STUDIO   |   HALOSTATS.CC");

		bridge_modal_draw_text(232, 562, 146.0f, small_font, 0.66f, 0, &white_col,
			L"WORKSHOP  |  CO-BUILD LOBBIES  |  .OFPACK FILE SHARE");

		snprintf(buf, sizeof(buf), "STUDIO TIME: %ldh %ldm   |   STATUS: %s",
			hrs, mins, rp->online ? "ONLINE" : "OFFLINE");
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(232, 562, 174.0f, small_font, 0.66f, 0, &green_col, wb);

		bridge_modal_draw_text(232, 562, 206.0f, small_font, 0.64f, 0, &lbl_col,
			L"NO COMPETITIVE XP OR LEADERBOARDS IN OPENFORGE");
		bridge_modal_draw_text(232, 562, 236.0f, small_font, 0.62f, 0, &white_col,
			L"USE DM OR INVITE BELOW TO CO-BUILD CUSTOM MAPS");
#else
		snprintf(buf, sizeof(buf), "CAREER XP: %ld   |   ACHIEVEMENTS: %dG (%d UNLOCKED)",
			rp->mcc_rank.total_xp, (int)rp->achievement_score, (int)rp->achievements_unlocked);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(232, 562, 118.0f, small_font, 0.68f, 0, &gold_col, wb);

		snprintf(buf, sizeof(buf), "MATCHES: %ld   ASSISTS: %ld   TIME PLAYED: %ldh %ldm",
			rp->total_matches, rp->total_assists, hrs, mins);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(232, 562, 146.0f, small_font, 0.68f, 0, &white_col, wb);

		snprintf(buf, sizeof(buf), "MEDALS: %ld   BEST SPREE: %ld   RANKED WINS: %ldW",
			rp->total_medals, rp->best_spree, rp->ranked_wins);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(232, 562, 174.0f, small_font, 0.66f, 0, &green_col, wb);

		bridge_modal_draw_text(232, 562, 206.0f, small_font, 0.64f, 0, &lbl_col,
			L"PUBLIC K/D & DEATHS HIDDEN BY HALOSTATS.CC PRIVACY");
		snprintf(buf, sizeof(buf), "MASTERY  M6D:%ld  MA5B:%ld  M90:%ld  S2:%ld  SPNKr:%ld",
			rp->weapon_kills[0], rp->weapon_kills[1], rp->weapon_kills[2], rp->weapon_kills[3], rp->weapon_kills[4]);
		bridge_modal_widen(wb, NUMBEROF(wb), buf);
		bridge_modal_draw_text(232, 562, 236.0f, small_font, 0.62f, 0, &white_col, wb);
#endif
	}

	firefight_draw_social_divider(66, 388, 574, 2, 0.90f);
	{
		boolean h_dm  = (s_rp_hover_x >= 76  && s_rp_hover_x <= 190 && s_rp_hover_y >= 396 && s_rp_hover_y <= 424);
		boolean h_inv = (s_rp_hover_x >= 198 && s_rp_hover_x <= 314 && s_rp_hover_y >= 396 && s_rp_hover_y <= 424);
		boolean h_hs  = (s_rp_hover_x >= 322 && s_rp_hover_x <= 444 && s_rp_hover_y >= 396 && s_rp_hover_y <= 424);
		boolean h_cls = (s_rp_hover_x >= 452 && s_rp_hover_x <= 564 && s_rp_hover_y >= 396 && s_rp_hover_y <= 424);
		firefight_draw_social_button(76, 396, 114, 28, h_dm, 1.0f);
		bridge_modal_draw_text(80, 186, 410.0f, small_font, 0.68f, 2, h_dm ? &gold_col : &white_col, L"SEND DM");
		firefight_draw_social_button(198, 396, 116, 28, h_inv, 1.0f);
		bridge_modal_draw_text(202, 310, 410.0f, small_font, 0.68f, 2, h_inv ? &white_col : &green_col, L"INVITE");
		firefight_draw_social_button(322, 396, 122, 28, h_hs || TRUE, 1.0f);
		bridge_modal_draw_text(326, 440, 410.0f, small_font, 0.68f, 2, h_hs ? &white_col : &gold_col, L"HALOSTATS");
		firefight_draw_social_button(452, 396, 112, 28, h_cls, 1.0f);
		bridge_modal_draw_text(456, 560, 410.0f, small_font, 0.68f, 2, h_cls ? &gold_col : &white_col, L"CLOSE");
	}
}

boolean faber_social_handle_remote_profile_pointer(struct halo_ui_pointer const *pointer)
{
	struct faber_remote_profile const *rp;

	if (!pointer)
		return FALSE;
	rp = faber_social_get_cached_profile();
	if (!rp || (!rp->loaded && !rp->loading))
		return FALSE;

	s_rp_hover_x = pointer->x;
	s_rp_hover_y = pointer->y;

	if (pointer->right_clicks > 0)
	{
		faber_social_close_remote_profile();
		return TRUE;
	}
	if (pointer->left_clicks > 0)
	{
		short cx = pointer->click_x;
		short cy = pointer->click_y;
		if (cy >= 396 && cy <= 424)
		{
			if (cx >= 76 && cx <= 190 && rp->loaded)
			{
				faber_social_open_dm(rp->player_id, rp->gamertag);
				faber_social_close_remote_profile();
			}
			else if (cx >= 198 && cx <= 314 && rp->loaded)
			{
				faber_social_send_invite(rp->player_id);
			}
			else if (cx >= 322 && cx <= 444 && rp->loaded)
			{
				char gt[32], pid[24];
				snprintf(gt, sizeof(gt), "%s", rp->gamertag);
				snprintf(pid, sizeof(pid), "%s", rp->player_id);
				faber_social_close_remote_profile();
				faber_guide_open_profile(gt, pid);
			}
			else if (cx >= 452 && cx <= 564)
			{
				faber_social_close_remote_profile();
			}
		}
	}
	return TRUE;
}
