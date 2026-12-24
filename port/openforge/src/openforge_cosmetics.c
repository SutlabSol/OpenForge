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
#include "faber_social.h"

#ifdef HALO_WINDOWS
#include "openforge_faberlive.h"
#endif

#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "cutscene/cinematics.h"
#include "game/players.h"
#include "interface/interface.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "objects/object_types.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "render/render_camera_projection.h"
#include "text/draw_string.h"
#include "text/font_group.h"
#include "units/units.h"
#include "halo_menus.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

extern long hud_get_font_index(void);
extern pixel32 ui_theme_accent_color(void);
extern unsigned long system_milliseconds(void);
extern boolean rasterizer_bitmap_new(struct bitmap_data *bitmap);
extern void draw_quad(rectangle2d *rectangle, pixel32 color);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void platform_video_window_size(int *width, int *height);
extern long player_control_get_unit_index(short player_index);
extern int config_boolean(char const *name);
extern char const *config_string(char const *name);

extern unsigned char *openforge_cosmetics_decode_png_file(char const *path, unsigned long *out_w, unsigned long *out_h);
extern unsigned char *openforge_cosmetics_compose_emblem_64(
	char const *fg_atlas_path,
	char const *bg_atlas_path,
	int fg,
	int bg,
	int secondary_layer,
	int c1,
	int c2,
	int c3,
	int *out_atlas_too_small);
extern void openforge_cosmetics_free(void *ptr);

#ifndef HALO_WINDOWS
struct openforge_faberlive_profile {
	int signed_in;
	int hub_managed;
	int ready;
	int nameplate;
	int nameplate_corner;
	int fg;
	int bg;
	int secondary_layer;
	int primary_color;
	int secondary_color;
	int background_color;
	int visor_style;
	int armor_fx;
	int visor_enabled;
	int armor_fx_enabled;
	int weapon_skin;
	int armor_skin;
	int weapon_skins_enabled;
	int armor_skins_enabled;
	int has_armor;
	char armor_line[96];
	char gamertag[32];
	char clan_tag[16];
	char country[16];
};
#endif

enum openforge_fx_anchor {
	_of_fx_anchor_none = 0,
	_of_fx_anchor_spine = 1,
	_of_fx_anchor_head = 2,
	_of_fx_anchor_aura = 3
};

enum openforge_fx_style {
	_of_fx_none = 0,
	_of_fx_aura,
	_of_fx_mist,
	_of_fx_sparks,
	_of_fx_flame,
	_of_fx_ring,
	_of_fx_spore,
	_of_fx_confetti,
	_of_fx_lightning
};

struct openforge_armor_fx_desc {
	int id;
	char const *name;
	char const *badge_label;
	int anchor;
	int style;
	unsigned char hi_r, hi_g, hi_b;
	unsigned char lo_r, lo_g, lo_b;
};

static const struct openforge_armor_fx_desc k_armor_fx_specs[16] = {
	{  0, "None",                "NONE",     _of_fx_anchor_none,  _of_fx_none,      100, 116, 139,  30,  41,  59 },
	{  1, "Shield Shimmer",      "SHIMMER",  _of_fx_anchor_spine, _of_fx_aura,       56, 189, 248,   3, 105, 161 },
	{  2, "Cryo Mist",           "CRYO",     _of_fx_anchor_head,  _of_fx_mist,      186, 230, 253,   2, 132, 199 },
	{  3, "Overcharge Sparks",   "SPARKS",   _of_fx_anchor_spine, _of_fx_sparks,    250, 204,  21, 180,  83,   9 },
	{  4, "Covenant Plasma",     "PLASMA",   _of_fx_anchor_head,  _of_fx_flame,     168,  85, 247,  76,  29, 149 },
	{  5, "Sentinel Pulse",      "SENTINEL", _of_fx_anchor_spine, _of_fx_ring,       34, 197,  94,  20,  83,  45 },
	{  6, "Canyon Embers",       "EMBERS",   _of_fx_anchor_spine, _of_fx_sparks,    251, 146,  60, 154,  52,  18 },
	{  7, "Sidewinder Flurry",   "FLURRY",   _of_fx_anchor_aura,  _of_fx_mist,      224, 242, 254,  14, 165, 233 },
	{  8, "Flood Pestilence",    "FLOOD",    _of_fx_anchor_spine, _of_fx_spore,     163, 230,  53,  54,  83,  20 },
	{  9, "Grunt Birthday",      "BIRTHDAY", _of_fx_anchor_head,  _of_fx_confetti,  244, 114, 182, 253, 224,  71 },
	{ 10, "Solar Flame",         "SOLAR",    _of_fx_anchor_head,  _of_fx_flame,     251, 146,  60, 220,  38,  38 },
	{ 11, "Cartographer Halo",   "HALO FX",  _of_fx_anchor_head,  _of_fx_ring,      103, 232, 249,  37,  99, 235 },
	{ 12, "Slipspace Lightning", "SLIPSPCE", _of_fx_anchor_spine, _of_fx_lightning,  56, 189, 248,  99, 102, 241 },
	{ 13, "Blue Flame",          "BLUE FLM", _of_fx_anchor_head,  _of_fx_flame,      96, 165, 250,  29,  78, 216 },
	{ 14, "Hardlight Crown",     "HARDLGHT", _of_fx_anchor_head,  _of_fx_ring,      103, 232, 249, 129, 140, 248 },
	{ 15, "Mythic Supernova",    "SUPRNOVA", _of_fx_anchor_aura,  _of_fx_lightning, 244, 114, 182,  56, 189, 248 }
};

static const struct openforge_armor_fx_desc *of_armor_fx_get(int fx_id)
{
	if (fx_id < 0)
		fx_id = 0;
	if (fx_id >= 16)
		fx_id = 15;
	return &k_armor_fx_specs[fx_id];
}

struct openforge_visor_style_desc {
	int id;
	char const *name;
	unsigned char hi_r, hi_g, hi_b;
	unsigned char lo_r, lo_g, lo_b;
	int stock_fallback;
};

static const struct openforge_visor_style_desc k_visor_styles[16] = {
	{  0, "Standard Gold",        250, 204,  21, 133,  77,  14,  5 },
	{  1, "UNSC Chrome",          226, 232, 240,  71,  85, 105,  0 },
	{  2, "Field Olive",          132, 169, 108,  54,  77,  41, 13 },
	{  3, "Cobalt MK-V",           59, 130, 246,  30,  58, 138, 10 },
	{  4, "Midnight Obsidian",     71,  85, 105,   9,  13,  22,  1 },
	{  5, "Crimson Stalker",      239,  68,  68, 127,  29,  29,  2 },
	{  6, "Emerald Cartographer",  34, 197,  94,  20,  83,  45,  6 },
	{  7, "Slipspace Cyan",        34, 211, 238,  14, 116, 144,  9 },
	{  8, "Covenant Violet",      168,  85, 247,  76,  29, 149,  8 },
	{  9, "Blood Gulch Copper",   251, 146,  60, 124,  45,  18, 14 },
	{ 10, "Arctic Platinum",      248, 250, 252, 100, 116, 139,  0 },
	{ 11, "Flood Necrotic",       163, 230,  53,  54,  83,  20, 13 },
	{ 12, "Cortana Hologram",      96, 165, 250,  29,  78, 216,  3 },
	{ 13, "Solar Flare",          253, 224,  71, 234,  88,  12,  5 },
	{ 14, "Forerunner Hardlight", 103, 232, 249,  99, 102, 241,  9 },
	{ 15, "Mythic Prism",         244, 114, 182,  56, 189, 248,  7 }
};

static const struct openforge_visor_style_desc *of_visor_get(int visor_id)
{
	if (visor_id < 0)
		visor_id = 0;
	if (visor_id >= 16)
		visor_id = 15;
	return &k_visor_styles[visor_id];
}

static uint32_t of_rgb_argb(unsigned char r, unsigned char g, unsigned char b)
{
	return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static uint32_t of_blend_rgb_argb(const struct openforge_visor_style_desc *vs)
{
	unsigned int r = ((unsigned int)vs->hi_r + (unsigned int)vs->lo_r) / 2u;
	unsigned int g = ((unsigned int)vs->hi_g + (unsigned int)vs->lo_g) / 2u;
	unsigned int b = ((unsigned int)vs->hi_b + (unsigned int)vs->lo_b) / 2u;
	return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

struct openforge_skin_spec {
	short pattern; /* 0=stock, 1=matte, 2=camo, 3=alloy, 4=stripe, 5=hazard, 6=circuit, 7=mythic */
	unsigned char hi_r, hi_g, hi_b;
	unsigned char lo_r, lo_g, lo_b;
	unsigned char sp_r, sp_g, sp_b;
};

static const struct openforge_skin_spec k_visor_skin_specs[16] = {
	{ 0, 250, 204,  21, 133,  77,  14, 254, 240, 138 },
	{ 3, 226, 232, 240,  71,  85, 105, 248, 250, 252 },
	{ 1, 132, 169, 108,  54,  77,  41, 163, 190, 140 },
	{ 3,  59, 130, 246,  30,  58, 138, 147, 197, 253 },
	{ 1,  71,  85, 105,   9,  13,  22, 148, 163, 184 },
	{ 3, 239,  68,  68, 127,  29,  29, 252, 165, 165 },
	{ 3,  34, 197,  94,  20,  83,  45, 134, 239, 172 },
	{ 6,  34, 211, 238,  14, 116, 144, 165, 243, 252 },
	{ 3, 168,  85, 247,  76,  29, 149, 216, 180, 254 },
	{ 3, 251, 146,  60, 124,  45,  18, 253, 186, 116 },
	{ 3, 248, 250, 252, 100, 116, 139, 255, 255, 255 },
	{ 5, 163, 230,  53,  54,  83,  20, 217, 249, 157 },
	{ 6,  96, 165, 250,  29,  78, 216, 191, 219, 254 },
	{ 6, 253, 224,  71, 234,  88,  12, 254, 249, 195 },
	{ 6, 103, 232, 249,  99, 102, 241, 224, 242, 254 },
	{ 7, 244, 114, 182,  56, 189, 248, 253, 224,  71 }
};

static const struct openforge_skin_spec k_weapon_skins[16] = {
	{ 0, 148, 163, 184,  51,  65,  85, 203, 213, 225 },
	{ 1, 132, 169, 108,  54,  77,  41, 163, 190, 140 },
	{ 2, 214, 180, 124, 120,  88,  48, 238, 214, 168 },
	{ 1, 100, 116, 139,  15,  23,  42, 148, 163, 184 },
	{ 3, 203, 213, 225,  71,  85, 105, 248, 250, 252 },
	{ 2, 234,  88,  12, 124,  45,  18, 251, 146,  60 },
	{ 4, 226, 232, 240,  56, 189, 248, 240, 249, 255 },
	{ 3, 168,  85, 247,  59,   7, 100, 216, 180, 254 },
	{ 6,  56, 189, 248,  12,  74, 110, 125, 211, 252 },
	{ 5, 163, 230,  53,  54,  83,  20, 190, 242, 100 },
	{ 5, 239,  68,  68, 127,  29,  29, 250, 204,  21 },
	{ 3, 250, 204,  21, 133,  77,  14, 254, 240, 138 },
	{ 6, 245, 158,  11,  69,  26,   3, 103, 232, 249 },
	{ 1,  99, 102, 241,  17,  24,  39, 165, 180, 252 },
	{ 6, 103, 232, 249,  49,  46, 129, 224, 242, 254 },
	{ 7, 244, 114, 182,  14, 116, 144, 253, 224,  71 }
};

static const struct openforge_skin_spec k_armor_skins[16] = {
	{ 0, 148, 163, 184,  51,  65,  85, 203, 213, 225 },
	{ 1, 101, 138,  76,  38,  56,  28, 163, 190, 140 },
	{ 2, 226, 232, 240, 100, 116, 139, 255, 255, 255 },
	{ 3,  59, 130, 246,  30,  58, 138, 147, 197, 253 },
	{ 3, 203, 213, 225,  51,  65,  85, 248, 250, 252 },
	{ 2, 217, 119,   6, 120,  53,  15, 253, 186, 116 },
	{ 4, 186, 230, 253,  30,  64, 175, 240, 249, 255 },
	{ 3, 168,  85, 247,  76,  29, 149, 233, 213, 255 },
	{ 2,  34, 197,  94,  20,  83,  45, 134, 239, 172 },
	{ 5, 163, 230,  53,  63,  98,  18, 217, 249, 157 },
	{ 4, 239,  68,  68, 127,  29,  29, 252, 165, 165 },
	{ 1,  71,  85, 105,   9,  13,  22, 148, 163, 184 },
	{ 3, 250, 204,  21, 113,  63,  18, 254, 249, 195 },
	{ 6,  96, 165, 250,  30,  58, 138, 191, 219, 254 },
	{ 6, 103, 232, 249,  49,  46, 129, 224, 242, 254 },
	{ 7, 244, 114, 182,  56, 189, 248, 253, 224,  71 }
};

static int s_fp_hands_draw = 0;

static struct openforge_faberlive_profile s_prof;
static unsigned long s_last_cos_gen = 0;

static int of_visors_enabled(void)
{
	return config_boolean("display.custom_visors") && s_prof.visor_enabled;
}

static int of_armor_fx_enabled(void)
{
	return config_boolean("display.armor_effects") && s_prof.armor_fx_enabled;
}

static int of_weapon_skins_enabled(void)
{
	return config_boolean("display.weapon_skins") && s_prof.weapon_skins_enabled;
}

static int of_armor_skins_enabled(void)
{
	return config_boolean("display.armor_skins") && s_prof.armor_skins_enabled;
}
static unsigned long s_last_art_forget_gen = 0;
static unsigned long s_last_sync_req_gen = 0;
static int s_last_sync_req_np = -999;
static int s_last_sync_req_fg = -1;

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

static struct bitmap_data s_fx_glow_bmp;
static unsigned char s_fx_glow_dummy[16];
static int s_fx_glow_bmp_init = 0;
static unsigned char s_fx_glow_rgba[64 * 64 * 4];
static int s_fx_glow_rgba_init = 0;
static unsigned long s_fx_glow_forget_gen = 0;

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

static void of_draw_scaled_str(
	long font_index,
	short x0, short y0,
	short x1, short y1,
	float scale,
	short align,
	char const *ascii,
	uint32_t argb,
	int shadow)
{
	wchar_t wbuf[128];
	int i = 0;
	rectangle2d bounds, ink, cursor;
	short box_w = (short)(x1 - x0);
	short box_h = (short)(y1 - y0);
	real_argb_color col, scol;
	float eff_scale = scale;
	float origin_x, origin_y;
	short ink_w, ink_h, mid_y;

	if (font_index == NONE || !ascii || !ascii[0] || box_w <= 2 || box_h <= 2 || ((argb >> 24) & 0xFFu) == 0)
		return;
	while (ascii[i] && i < 126)
	{
		wbuf[i] = (wchar_t)(unsigned char)ascii[i];
		i++;
	}
	wbuf[i] = 0;

	col.alpha = (real)((argb >> 24) & 0xFFu) / 255.0f;
	col.red   = (real)((argb >> 16) & 0xFFu) / 255.0f;
	col.green = (real)((argb >> 8)  & 0xFFu) / 255.0f;
	col.blue  = (real)(argb         & 0xFFu) / 255.0f;

	bounds.x0 = x0;
	bounds.x1 = (short)(x0 + 2048);
	bounds.y0 = y0;
	bounds.y1 = (short)(y0 + 128);
	draw_string_set_draw_mode(font_index, NONE, 0, 0, &col);
	draw_unicode_string_compute_bounds(&bounds, wbuf, &ink, &cursor);
	ink_w = (short)(ink.x1 - ink.x0);
	ink_h = (short)(ink.y1 - ink.y0);
	if (ink_w > 0 && (float)ink_w * eff_scale > (float)(box_w - 2))
	{
		eff_scale = (float)(box_w - 2) / (float)ink_w;
		if (eff_scale < 0.38f)
			eff_scale = 0.38f;
	}

	mid_y = (short)((y0 + y1) / 2);
	origin_x = (align == 1) ? (float)x1 : ((align == 2) ? (float)(x0 + x1) * 0.5f : (float)x0);
	origin_y = (float)mid_y;
	if (ink_h > 0)
	{
		short ink_mid = (short)((ink.y0 + ink.y1) / 2);
		bounds.y0 = (short)(bounds.y0 + (mid_y - ink_mid));
		bounds.y1 = (short)(bounds.y0 + 128);
	}

	if (align == 2)
	{
		short cx = (short)((x0 + x1) / 2);
		bounds.x0 = (short)(cx - 1024);
		bounds.x1 = (short)(cx + 1024);
	}
	else if (align == 1)
	{
		bounds.x0 = (short)(x1 - 2048);
		bounds.x1 = x1;
	}
	else
	{
		bounds.x0 = x0;
		bounds.x1 = (short)(x0 + 2048);
	}

	if (eff_scale != 1.0f)
		rasterizer_text_set_scale(eff_scale, origin_x, origin_y);
	if (shadow)
	{
		rectangle2d sb = bounds;
		sb.x0 += 1; sb.x1 += 1;
		sb.y0 += 1; sb.y1 += 1;
		scol.alpha = col.alpha * 0.85f;
		scol.red = scol.green = scol.blue = 0.02f;
		draw_string_set_draw_mode(font_index, NONE, align, 0, &scol);
		rasterizer_draw_unicode_string(&sb, NULL, NULL, 0, wbuf);
	}
	draw_string_set_draw_mode(font_index, NONE, align, 0, &col);
	rasterizer_draw_unicode_string(&bounds, NULL, NULL, 0, wbuf);
	if (eff_scale != 1.0f)
		rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
}

static void of_draw_bitmap_quad_blend(struct bitmap_data *bitmap, float x0, float y0, float x1, float y1, uint32_t tint_argb, short blend_fn)
{
	struct dynamic_screen_vertex vertices[4];
	struct rasterizer_dynamic_screen_geometry_parameters parameters;
	int v;

	if (!bitmap || !bitmap->hardware_format || x1 <= x0 || y1 <= y0 || ((tint_argb >> 24) & 0xFFu) == 0)
		return;

	for (v = 0; v < 4; v++)
	{
		vertices[v].position.x = (v % 3) ? x1 : x0;
		vertices[v].position.y = (v > 1) ? y1 : y0;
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
	parameters.framebuffer_blend_function = blend_fn;
	parameters.map[0] = bitmap;
	parameters.map[1] = NULL;
	parameters.map[2] = NULL;

	rasterizer_psuedo_dynamic_screen_quad_draw(&parameters, vertices);
}

static void of_draw_bitmap_quad(struct bitmap_data *bitmap, short x0, short y0, short x1, short y1, uint32_t tint_argb)
{
	of_draw_bitmap_quad_blend(bitmap, (float)x0, (float)y0, (float)x1, (float)y1, tint_argb, 0);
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

static struct bitmap_data *of_ensure_fx_glow_bitmap(void)
{
	unsigned long forget_gen = halo_menus_art_forget_generation();

	if (!s_fx_glow_rgba_init)
	{
		int x, y;
		for (y = 0; y < 64; y++)
		{
			real dy = (((real)y + 0.5f) / 32.0f) - 1.0f;
			for (x = 0; x < 64; x++)
			{
				real dx = (((real)x + 0.5f) / 32.0f) - 1.0f;
				real r = square_root(dx * dx + dy * dy);
				real g = (r < 1.0f) ? (1.0f - r) : 0.0f;
				unsigned int a = (unsigned int)(g * g * 255.0f + 0.5f);
				unsigned char *px = s_fx_glow_rgba + ((size_t)y * 64u + (size_t)x) * 4u;
				if (a > 255u)
					a = 255u;
				px[0] = 255u;
				px[1] = 255u;
				px[2] = 255u;
				px[3] = (unsigned char)a;
			}
		}
		s_fx_glow_rgba_init = 1;
	}

	if (!s_fx_glow_bmp_init || !s_fx_glow_bmp.hardware_format || s_fx_glow_forget_gen != forget_gen)
	{
		if (!of_ensure_bitmap_slot(&s_fx_glow_bmp, s_fx_glow_dummy, &s_fx_glow_bmp_init))
			return NULL;
		halo_menus_art_register_rgba(s_fx_glow_bmp.hardware_format, s_fx_glow_rgba, 64u, 64u);
		s_fx_glow_forget_gen = forget_gen;
	}
	return &s_fx_glow_bmp;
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
			s_last_art_forget_gen = forget_gen;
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
				int atlas_too_small = 0;
				unsigned char *px = openforge_cosmetics_compose_emblem_64(
					fg_path, bg_path[0] ? bg_path : NULL,
					s_prof.fg, s_prof.bg, s_prof.secondary_layer,
					s_prof.primary_color, s_prof.secondary_color, s_prof.background_color,
					&atlas_too_small);
				if (atlas_too_small && !s_prof.hub_managed && s_prof.ready &&
					(s_last_sync_req_gen != cos_gen || s_last_sync_req_fg != s_prof.fg))
				{
					s_last_sync_req_gen = cos_gen;
					s_last_sync_req_fg = s_prof.fg;
					openforge_faberlive_request_cosmetics_sync(s_prof.nameplate);
				}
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
	/* the child corner nameplate: hidden under FaberOnline's overlay (its own
	chrome) and by Settings > Social; the scoreboard's card stays */
	if (openforge_faberlive_is_hub_managed())
		return 0;
	if (!config_boolean("display.nameplate_enabled") || !config_boolean("social.main_menu_ui") ||
		!config_boolean("social.enabled"))
	{
		return 0;
	}
	return openforge_faberlive_is_ready() ? 1 : 0;
#else
	return 0;
#endif
}

/* display.nameplate_corner (Settings > Social), else the corner FaberOnline's
cosmetics name while the setting is its default */
static int of_nameplate_corner(int profile_corner)
{
	char const *corner = config_string("display.nameplate_corner");

	if (corner && !strcmp(corner, "top_left"))
		return 1;
	if (corner && !strcmp(corner, "bottom_left"))
		return 2;
	if (corner && !strcmp(corner, "bottom_right"))
		return 3;
	return (profile_corner >= 0 && profile_corner <= 3) ? profile_corner : 0;
}

static void of_draw_nameplate_card(
	short x0, short y0,
	short x1, short y1,
	float alpha,
	int hovered,
	char const *sub_override)
{
	short card_w = (short)(x1 - x0);
	short card_h = (short)(y1 - y0);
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
	short em_sz;
	short scrim_mid1, scrim_mid2;
	short row_mid;

	if (alpha <= 0.01f || card_w <= 20 || card_h <= 20)
		return;

	is_online = s_prof.signed_in ? 1 : 0;
	bg_col = of_scale_argb(0xCC0B1626u, alpha);
	border_col = of_scale_argb(hovered ? 0xFF66D8FFu : (is_online ? 0xCC4EA8DEu : 0x995B748Cu), alpha);
	tint_col = of_scale_argb(0xFFFFFFFFu, alpha);
	accent_col = of_scale_argb(is_online ? 0xFF3FD0FFu : 0xFF7A94AAu, alpha);
	title_col = of_scale_argb(0xFFF4F9FFu, alpha);
	sub_col = of_scale_argb(hovered ? 0xFFFFFFFFu : (is_online ? 0xFFA6E6FFu : 0xFFAABCCFu), alpha);

	of_draw_rect(x0, y0, x1, y1, bg_col);
	if (is_online && s_np_valid && s_np_bmp_init && s_np_bmp.hardware_format)
	{
		of_draw_bitmap_quad(&s_np_bmp, x0, y0, x1, y1, tint_col);
		/* Graduated left-side readability scrim so right-hand nameplate hero art stays crisp */
		scrim_mid1 = (short)(x0 + (card_w * 56) / 100);
		scrim_mid2 = (short)(x0 + (card_w * 74) / 100);
		of_draw_rect(x0, y0, scrim_mid1, y1, of_scale_argb(0x70060D18u, alpha));
		of_draw_rect(scrim_mid1, y0, scrim_mid2, y1, of_scale_argb(0x30060D18u, alpha));
	}
	of_draw_border(x0, y0, x1, y1, 1, border_col);
	if (is_online && of_visors_enabled())
	{
		const struct openforge_visor_style_desc *vs = of_visor_get(s_prof.visor_style);
		short sx0 = (short)(x0 + 1);
		short sx1 = (short)(x1 - 1);
		short sw = (short)(sx1 - sx0);
		if (sw >= 6)
		{
			short smid1 = (short)(sx0 + (sw * 42) / 100);
			short smid2 = (short)(sx0 + (sw * 72) / 100);
			of_draw_rect(sx0, (short)(y1 - 2), smid1, y1, of_scale_argb(of_rgb_argb(vs->hi_r, vs->hi_g, vs->hi_b), alpha));
			of_draw_rect(smid1, (short)(y1 - 2), smid2, y1, of_scale_argb(of_blend_rgb_argb(vs), alpha));
			of_draw_rect(smid2, (short)(y1 - 2), sx1, y1, of_scale_argb(of_rgb_argb(vs->lo_r, vs->lo_g, vs->lo_b), alpha));
		}
	}
	else if (!is_online)
	{
		of_draw_rect(x0, y0, (short)(x0 + 3), y1, accent_col);
	}

	em_sz = (short)(card_h - 14);
	if (em_sz > 42)
		em_sz = 42;
	if (em_sz < 22)
		em_sz = 22;

	text_x0 = (short)(x0 + 10);
	if (is_online && s_emblem_valid && s_emblem_bmp_init && s_emblem_bmp.hardware_format)
	{
		short ex0 = (short)(x0 + 8);
		short ey0 = (short)(y0 + ((card_h - 2) - em_sz) / 2);
		if (s_prof.bg == 0)
			of_draw_rect((short)(ex0 - 1), (short)(ey0 - 1), (short)(ex0 + em_sz + 1), (short)(ey0 + em_sz + 1),
				of_scale_argb(0x44060D18u, alpha));
		of_draw_bitmap_quad(&s_emblem_bmp, ex0, ey0, (short)(ex0 + em_sz), (short)(ey0 + em_sz), tint_col);
		text_x0 = (short)(ex0 + em_sz + 8);
	}
	else
	{
		short off_sz = (short)(em_sz - 4);
		short ex0 = (short)(x0 + 9);
		short ey0 = (short)(y0 + ((card_h - 2) - off_sz) / 2);
		if (off_sz < 18) off_sz = 18;
		of_draw_rect(ex0, ey0, (short)(ex0 + off_sz), (short)(ey0 + off_sz), of_scale_argb(0xAA17283Cu, alpha));
		of_draw_border(ex0, ey0, (short)(ex0 + off_sz), (short)(ey0 + off_sz), 1, of_scale_argb(0xAA6A8AA8u, alpha));
		text_x0 = (short)(ex0 + off_sz + 8);
	}

	if (is_online && s_prof.gamertag[0])
	{
		if (s_prof.clan_tag[0])
			snprintf(name_line, sizeof(name_line), "[%s] %s", s_prof.clan_tag, s_prof.gamertag);
		else
			snprintf(name_line, sizeof(name_line), "%s", s_prof.gamertag);
		if (sub_override && sub_override[0])
			snprintf(sub_line, sizeof(sub_line), "%s", sub_override);
		else if (s_prof.hub_managed && s_prof.country[0])
			snprintf(sub_line, sizeof(sub_line), "FABERONLINE  %s", s_prof.country);
		else
			snprintf(sub_line, sizeof(sub_line), "FABERONLINE");
	}
	else
	{
		snprintf(name_line, sizeof(name_line), "LOCAL PLAYER");
		if (sub_override && sub_override[0])
			snprintf(sub_line, sizeof(sub_line), "%s", sub_override);
		else
			snprintf(sub_line, sizeof(sub_line), "OFFLINE PROFILE");
	}

	font_index = hud_get_font_index();
	row_mid = (short)(y0 + (card_h * 52) / 100);
	{
		short name_x1 = (short)(x1 - 8);
		int show_ws = (is_online && of_weapon_skins_enabled() && s_prof.weapon_skin > 0 && s_prof.weapon_skin < 16 && card_w >= 200) ? 1 : 0;
		int show_as = (is_online && of_armor_skins_enabled() && s_prof.armor_skin > 0 && s_prof.armor_skin < 16 && card_w >= 200) ? 1 : 0;
		if (show_ws || show_as)
		{
			short sx1 = (short)(x1 - 6);
			short sy0 = (short)(y0 + 7);
			short sy1 = (short)(sy0 + 13);
			if (show_ws)
			{
				const struct openforge_skin_spec *ws = &k_weapon_skins[s_prof.weapon_skin];
				short sx0 = (short)(sx1 - 18);
				of_draw_rect(sx0, sy0, (short)(sx0 + 9), sy1, of_scale_argb(of_rgb_argb(ws->hi_r, ws->hi_g, ws->hi_b), alpha));
				of_draw_rect((short)(sx0 + 9), sy0, sx1, sy1, of_scale_argb(of_rgb_argb(ws->lo_r, ws->lo_g, ws->lo_b), alpha));
				of_draw_border(sx0, sy0, sx1, sy1, 1, of_scale_argb(of_rgb_argb(ws->sp_r, ws->sp_g, ws->sp_b), alpha));
				of_draw_rect((short)(sx0 + 1), (short)(sy0 + 1), (short)(sx1 - 1), (short)(sy1 - 1), of_scale_argb(0x66060D18u, alpha));
				of_draw_scaled_str(font_index, sx0, sy0, sx1, sy1, 0.50f, 2, "W", of_scale_argb(0xFFF8FAFCu, alpha), 0);
				sx1 = (short)(sx0 - 4);
			}
			if (show_as)
			{
				const struct openforge_skin_spec *as = &k_armor_skins[s_prof.armor_skin];
				short sx0 = (short)(sx1 - 18);
				of_draw_rect(sx0, sy0, (short)(sx0 + 9), sy1, of_scale_argb(of_rgb_argb(as->hi_r, as->hi_g, as->hi_b), alpha));
				of_draw_rect((short)(sx0 + 9), sy0, sx1, sy1, of_scale_argb(of_rgb_argb(as->lo_r, as->lo_g, as->lo_b), alpha));
				of_draw_border(sx0, sy0, sx1, sy1, 1, of_scale_argb(of_rgb_argb(as->sp_r, as->sp_g, as->sp_b), alpha));
				of_draw_rect((short)(sx0 + 1), (short)(sy0 + 1), (short)(sx1 - 1), (short)(sy1 - 1), of_scale_argb(0x66060D18u, alpha));
				of_draw_scaled_str(font_index, sx0, sy0, sx1, sy1, 0.50f, 2, "A", of_scale_argb(0xFFF8FAFCu, alpha), 0);
				sx1 = (short)(sx0 - 4);
			}
			if (sx1 < name_x1)
				name_x1 = sx1;
		}
		of_draw_scaled_str(font_index, text_x0, (short)(y0 + 5), name_x1, row_mid, 0.78f, 0, name_line, title_col, 1);
	}
	{
		short sub_x1 = (short)(x1 - 8);
		if (is_online && of_armor_fx_enabled() && s_prof.armor_fx > 0 && s_prof.armor_fx < 16 && card_w >= 200)
		{
			const struct openforge_armor_fx_desc *fx = of_armor_fx_get(s_prof.armor_fx);
			struct bitmap_data *glow = of_ensure_fx_glow_bitmap();
			short badge_w = (short)(18 + (int)strlen(fx->badge_label) * 6);
			short max_badge_w = (short)(x1 - text_x0 - 80);
			if (badge_w > 86)
				badge_w = 86;
			if (badge_w > max_badge_w)
				badge_w = max_badge_w;
			if (badge_w >= 46)
			{
				short bx1 = (short)(x1 - 6);
				short bx0 = (short)(bx1 - badge_w);
				short by0 = (short)(row_mid + 2);
				short by1 = (short)(y1 - 6);
				if (by1 - by0 >= 12)
				{
					uint32_t hi_c = of_rgb_argb(fx->hi_r, fx->hi_g, fx->hi_b);
					uint32_t lo_c = of_rgb_argb(fx->lo_r, fx->lo_g, fx->lo_b);
					of_draw_rect(bx0, by0, bx1, by1, of_scale_argb((lo_c & 0x00FFFFFFu) | 0xA8000000u, alpha));
					of_draw_border(bx0, by0, bx1, by1, 1, of_scale_argb((hi_c & 0x00FFFFFFu) | 0xB8000000u, alpha));
					if (glow && glow->hardware_format)
						of_draw_bitmap_quad_blend(glow, (float)bx0 + 1.0f, (float)by0 + 1.0f, (float)bx0 + 11.0f, (float)by1 - 1.0f, of_scale_argb(hi_c, alpha), 0);
					of_draw_scaled_str(font_index, (short)(bx0 + 11), by0, (short)(bx1 - 3), by1, 0.50f, 0, fx->badge_label, of_scale_argb(0xFFF2F8FFu, alpha), 0);
					sub_x1 = (short)(bx0 - 4);
				}
			}
		}
		of_draw_scaled_str(font_index, text_x0, row_mid, sub_x1, (short)(y1 - 4), 0.55f, 0, sub_line, sub_col, 1);
	}
}

void openforge_main_menu_faberlive_draw(short vp_w, short vp_h, long font_index)
{
#ifdef HALO_WINDOWS
	short card_w = 236;
	short card_h = 34;
	short x0, y0, x1, y1;
	int corner;
	struct firefight_emblem_info emb;
	pixel32 accent;
	pixel32 border_col;
	short scrim_mid1, scrim_mid2;
	char clan_tag[16];
	char name_line[80];
	char const *gt;

	if (!openforge_main_menu_faberlive_pill_visible() || vp_w <= 64 || vp_h <= 48)
		return;

	openforge_cosmetics_sync();
	if (card_w > vp_w - 12)
		card_w = (short)(vp_w - 12);

	corner = of_nameplate_corner(s_prof.nameplate_corner);
	if (corner == 1) /* top_left */
	{
		x0 = 6;
		x1 = (short)(x0 + card_w);
		y0 = 6;
		y1 = (short)(y0 + card_h);
	}
	else if (corner == 2) /* bottom_left */
	{
		x0 = 6;
		x1 = (short)(x0 + card_w);
		y1 = (short)(vp_h - 6);
		y0 = (short)(y1 - card_h);
	}
	else if (corner == 3) /* bottom_right */
	{
		x1 = (short)(vp_w - 6);
		x0 = (short)(x1 - card_w);
		y1 = (short)(vp_h - 6);
		y0 = (short)(y1 - card_h);
	}
	else /* top_right (default) */
	{
		x1 = (short)(vp_w - 6);
		x0 = (short)(x1 - card_w);
		y0 = 6;
		y1 = (short)(y0 + card_h);
	}

	s_pill_x0 = x0;
	s_pill_y0 = y0;
	s_pill_x1 = x1;
	s_pill_y1 = y1;
	s_pill_vp_w = vp_w;
	s_pill_vp_h = vp_h;

	firefight_stats_get_emblem(NONE, &emb);
	accent = ui_theme_accent_color();
	if ((accent & 0x00FFFFFFu) == 0u)
		accent = 0xFF3FD0FFu;
	border_col = s_pill_hovered
		? 0xFF7CE2FFu
		: ((accent & 0x00FFFFFFu) | 0xCC000000u);

	/* 1. Full-bleed horizontal MCC nameplate banner */
	firefight_draw_mcc_nameplate(x0, y0, x1, y1, emb.nameplate, accent, 1.0f);

	/* 2. Subtle dark readability scrim (preserves hero art on right) */
	scrim_mid1 = (short)(x0 + (card_w * 64) / 100);
	scrim_mid2 = (short)(x0 + (card_w * 82) / 100);
	of_draw_rect(x0, y0, scrim_mid1, y1, 0x66060D18u);
	of_draw_rect(scrim_mid1, y0, scrim_mid2, y1, 0x2A060D18u);

	/* 3. Crisp 1px outer trim matching accent/HUD theme */
	of_draw_border(x0, y0, x1, y1, 1, border_col);

	/* 4. Emblem (24x24) at (x0 + 6, y0 + 5) */
	firefight_draw_player_emblem((short)(x0 + 6), (short)(y0 + 5), 24, &emb, 1.0f);

	/* 5. MCC Rank Shield (20x20) at (x0 + 34, y0 + 7) */
	firefight_draw_mcc_rank_shield((short)(x0 + 34), (short)(y0 + 7), 20, accent, 1.0f);

	/* 6. Single-line bold white text at (x0 + 60 .. x1 - 8), vertically centered */
	clan_tag[0] = '\0';
	firefight_stats_get_clan_tag(NONE, clan_tag, sizeof(clan_tag));
	if (!clan_tag[0] && s_prof.clan_tag[0])
		snprintf(clan_tag, sizeof(clan_tag), "%s", s_prof.clan_tag);
	gt = (s_prof.gamertag[0]) ? s_prof.gamertag : "LOCAL PLAYER";
	if (clan_tag[0])
		snprintf(name_line, sizeof(name_line), "[%s] %s", clan_tag, gt);
	else
		snprintf(name_line, sizeof(name_line), "%s", gt);

	of_draw_scaled_str(font_index, (short)(x0 + 60), y0, (short)(x1 - 8), y1, 0.78f, 0, name_line, 0xFFF5FAFFu, 1);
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
	short avail_w, avail_h;
	short card_w, card_h;
	float aspect = 4.0f;
	short x0, y0, x1, y1;

	if (alpha <= 0.01f || panel_x1 <= panel_x0)
		return;

	openforge_cosmetics_sync();

	avail_w = (short)(panel_x1 - panel_x0);
	if (avail_w < 144)
		avail_w = 144;
	avail_h = (short)(panel_y0 - 12);
	if (avail_h < 28)
		return;

	if (s_np_valid && s_np_w > 0 && s_np_h > 0)
	{
		aspect = (float)s_np_w / (float)s_np_h;
		if (aspect < 3.0f)
			aspect = 3.0f;
		if (aspect > 4.5f)
			aspect = 4.5f;
	}

	/* Preserve 4:1 nameplate artwork proportions without vertical squish or scoreboard overlap */
	card_h = 60;
	if (card_h > avail_h)
		card_h = avail_h;
	if (card_h > 64)
		card_h = 64;
	card_w = (short)((float)card_h * aspect + 0.5f);
	if (card_w > avail_w || card_w > 256)
	{
		card_w = (avail_w < 256) ? avail_w : 256;
		card_h = (short)((float)card_w / aspect + 0.5f);
		if (card_h < 28)
			card_h = 28;
		if (card_h > avail_h)
			card_h = avail_h;
		card_w = (short)((float)card_h * aspect + 0.5f);
		if (card_w > avail_w)
			card_w = avail_w;
	}

	x0 = (short)(panel_x0 + (avail_w - card_w) / 2);
	x1 = (short)(x0 + card_w);
	y1 = (short)(panel_y0 - 6);
	y0 = (short)(y1 - card_h);
	if (y0 < 6)
	{
		y0 = 6;
		y1 = (short)(y0 + card_h);
	}

	of_draw_nameplate_card(x0, y0, x1, y1, alpha, 0, NULL);
}

void openforge_scoreboard_draw_local_row_badge(short row_x0, short row_y0, short row_x1, short row_y1, float alpha)
{
	uint32_t row_hi;

	if (alpha <= 0.01f || row_x1 <= row_x0 || row_y1 <= row_y0)
		return;

	row_hi = of_scale_argb(s_prof.signed_in ? 0x303FD0FFu : 0x2290A8C0u, alpha);
	of_draw_rect(row_x0, row_y0, row_x1, row_y1, row_hi);
	of_draw_rect(row_x0, row_y0, (short)(row_x0 + 2), row_y1, of_scale_argb(s_prof.signed_in ? 0xFF3FD0FFu : 0xFF8AA2B8u, alpha));
}

int openforge_cosmetics_force_scoreboard(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *vshot = getenv("OPENFORGE_VISUAL_SHOT");
		cached = (vshot && (strcmp(vshot, "v1142_scoreboard") == 0 ||
			strcmp(vshot, "v1150_scoreboard") == 0 ||
			strcmp(vshot, "v1160_scoreboard") == 0 ||
			strcmp(vshot, "v1170_scoreboard") == 0)) ? 1 : 0;
	}
	return cached;
}

void openforge_cosmetics_draw_armor_fx(void)
{
#ifdef HALO_WINDOWS
	struct openforge_armor_fx_desc const *spec;
	struct bitmap_data *glow;
	long local0_pi;
	long unit_index;
	long ignore_idx;
	struct player_datum *pd;
	struct unit_datum *ud;
	real_point3d origin;
	real_point3d anchor;
	struct collision_result col;
	real dist;
	short vx0, vy0, vx1, vy1;
	real vw, vh;
	unsigned long now_ms;
	real t_sec;
	int i;
	int pcount = 14;

	openforge_cosmetics_sync();
	if (!s_prof.signed_in || !of_armor_fx_enabled() || s_prof.armor_fx <= 0 || s_prof.armor_fx >= 16)
		return;
	if (!player_data || cinematic_in_progress())
		return;

	local0_pi = local_player_get_player_index(0);
	if (local0_pi == NONE)
		return;
	pd = player_get(local0_pi);
	if (!pd || pd->quit_out_of_game || pd->unit_index == NONE)
		return;
	unit_index = pd->unit_index;
	ud = (struct unit_datum *)object_try_and_get_and_verify_type(unit_index, _object_mask_unit);
	if (!ud || TEST_FLAG(ud->object.damage_flags, _object_dead_bit))
		return;

	spec = of_armor_fx_get(s_prof.armor_fx);
	if (spec->anchor == _of_fx_anchor_none || spec->style == _of_fx_none)
		return;

	object_get_origin(unit_index, &origin);
	anchor = origin;
	if (spec->anchor == _of_fx_anchor_head)
		anchor.z += 0.58f;
	else if (spec->anchor == _of_fx_anchor_aura)
		anchor.z += 0.42f;
	else
		anchor.z += 0.36f;

	dist = distance3d(&render.camera.position, &anchor);
	if (dist < 0.45f || dist > 45.0f)
		return;

	ignore_idx = (ud->object.parent_object_index != NONE) ? ud->object.parent_object_index : unit_index;
	if (collision_test_line(_collision_test_for_line_of_sight_flags, &render.camera.position, &anchor, ignore_idx, &col) &&
		col.t < 0.92f)
	{
		return;
	}

	glow = of_ensure_fx_glow_bitmap();
	if (!glow || !glow->hardware_format)
		return;

	vx0 = render.camera.viewport_bounds.x0;
	vy0 = render.camera.viewport_bounds.y0;
	vx1 = render.camera.viewport_bounds.x1;
	vy1 = render.camera.viewport_bounds.y1;
	vw = (real)(vx1 - vx0);
	vh = (real)(vy1 - vy0);
	if (vw <= 1.0f || vh <= 1.0f)
		return;

	now_ms = system_milliseconds();
	t_sec = (real)(now_ms % 600000UL) * 0.001f;

	for (i = 0; i < pcount; i++)
	{
		real phase = t_sec * 1.65f + (real)i * 0.4487989f;
		real cyc = phase - (real)(int)phase;
		real ang = phase * 2.1f + (real)i * 1.0471975f;
		real_point3d wp = anchor;
		real_point3d vp;
		real_point2d sp;
		real sx, sy, sz_px, half, mix;
		unsigned char r, g, b, a;
		uint32_t col_argb;

		if (spec->style == _of_fx_flame)
		{
			real rad = 0.08f * (1.0f - cyc * 0.55f);
			wp.x += cosine(ang) * rad;
			wp.y += sine(ang) * rad;
			wp.z += cyc * 0.24f - 0.04f;
		}
		else if (spec->style == _of_fx_ring)
		{
			real rad = 0.21f;
			wp.x += cosine(ang) * rad;
			wp.y += sine(ang) * rad;
			wp.z += sine(t_sec * 2.4f + (real)i * 0.4f) * 0.03f;
		}
		else if (spec->style == _of_fx_lightning)
		{
			real rad = 0.16f + 0.08f * sine(phase * 7.3f);
			wp.x += cosine(ang * 2.7f) * rad;
			wp.y += sine(ang * 2.7f) * rad;
			wp.z += (real)((i % 5) - 2) * 0.08f;
		}
		else if (spec->style == _of_fx_confetti)
		{
			real rad = 0.18f * cyc + 0.06f;
			wp.x += cosine(ang) * rad;
			wp.y += sine(ang) * rad;
			wp.z += 0.22f - cyc * 0.36f;
		}
		else if (spec->style == _of_fx_spore)
		{
			real rad = 0.22f + 0.08f * sine(phase);
			wp.x += cosine(ang * 0.7f) * rad;
			wp.y += sine(ang * 0.7f) * rad;
			wp.z += (cyc - 0.5f) * 0.28f;
		}
		else
		{
			real rad = 0.15f + 0.07f * cyc;
			wp.x += cosine(ang) * rad;
			wp.y += sine(ang) * rad;
			wp.z += (cyc - 0.35f) * 0.24f;
		}

		matrix4x3_transform_point(&render.frustum.world_to_view, &wp, &vp);
		if (!render_camera_view_to_screen(&render.camera, &render.frustum, &vp, &sp))
			continue;

		sx = sp.x - (real)vx0;
		sy = sp.y - (real)vy0;

		sz_px = (vh * 0.14f) / (dist > 0.6f ? dist : 0.6f);
		if (spec->style == _of_fx_flame)
			sz_px *= 1.25f;
		else if (spec->style == _of_fx_ring)
			sz_px *= 0.85f;
		if (sz_px < 4.0f)
			sz_px = 4.0f;
		if (sz_px > 42.0f)
			sz_px = 42.0f;
		half = sz_px * 0.5f;

		if (sx + half <= 0.0f || sx - half >= vw || sy + half <= 0.0f || sy - half >= vh)
			continue;

		mix = (i & 1) ? 0.75f : 0.25f;
		if (spec->style == _of_fx_confetti)
		{
			static unsigned char const k_conf[4][3] = {
				{ 244, 114, 182 }, { 253, 224, 71 }, { 56, 189, 248 }, { 52, 211, 153 }
			};
			r = k_conf[i & 3][0];
			g = k_conf[i & 3][1];
			b = k_conf[i & 3][2];
		}
		else
		{
			r = (unsigned char)((real)spec->lo_r + ((real)spec->hi_r - (real)spec->lo_r) * mix);
			g = (unsigned char)((real)spec->lo_g + ((real)spec->hi_g - (real)spec->lo_g) * mix);
			b = (unsigned char)((real)spec->lo_b + ((real)spec->hi_b - (real)spec->lo_b) * mix);
		}
		a = (unsigned char)(140.0f + 90.0f * (1.0f - cyc));
		col_argb = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
		of_draw_bitmap_quad_blend(glow, sx - half, sy - half, sx + half, sy + half, col_argb, 0);
	}
#endif
}

static float of_clamp01(float v)
{
	if (v < 0.0f) return 0.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

void openforge_cosmetics_set_fp_hands_draw(int drawing_hands)
{
	s_fp_hands_draw = drawing_hands ? 1 : 0;
}

void openforge_cosmetics_apply_local_model_skin(
	long unique_identifier,
	int first_person,
	short change_color_source,
	int has_reflection_cube,
	float perp_brightness,
	float par_brightness,
	void *diffuse_change_color_rgb,
	void *self_illumination_rgb,
	void *perpendicular_argb,
	void *parallel_argb)
{
	real_rgb_color *diff = (real_rgb_color *)diffuse_change_color_rgb;
	real_rgb_color *self_illum = (real_rgb_color *)self_illumination_rgb;
	real_argb_color *perp = (real_argb_color *)perpendicular_argb;
	real_argb_color *para = (real_argb_color *)parallel_argb;
	const struct openforge_skin_spec *spec = NULL;
	float hi_r, hi_g, hi_b, lo_r, lo_g, lo_b, sp_r, sp_g, sp_b;
	float w_diff = 0.0f, w_spec = 0.0f, glow = 0.0f;
	int is_visor = 0;
	int is_weapon_target = 0;

	if (!diff || !self_illum || !perp || !para)
		return;

	openforge_cosmetics_sync();
	if (!s_prof.signed_in)
		return;

	if (first_person)
	{
		if (render.local_player_index != 0)
			return;
		if (!s_fp_hands_draw)
		{
			if (s_prof.weapon_skin > 0 && s_prof.weapon_skin < 16 && of_weapon_skins_enabled())
			{
				spec = &k_weapon_skins[s_prof.weapon_skin];
				is_weapon_target = 1;
			}
		}
		else
		{
			if (s_prof.armor_skin > 0 && s_prof.armor_skin < 16 && of_armor_skins_enabled())
				spec = &k_armor_skins[s_prof.armor_skin];
		}
	}
	else if (unique_identifier != NONE && player_data)
	{
		long local0_pi = local_player_get_player_index(0);
		long local_unit = NONE;
		long local_wpn = NONE;

		if (local0_pi != NONE)
		{
			struct player_datum *pd = player_get(local0_pi);
			if (pd && !pd->quit_out_of_game && pd->unit_index != NONE)
			{
				struct unit_datum *ud = (struct unit_datum *)object_try_and_get_and_verify_type(
					pd->unit_index, _object_mask_unit);
				local_unit = pd->unit_index;
				if (ud && ud->unit.current_weapon_index >= 0 &&
					ud->unit.current_weapon_index < MAXIMUM_WEAPONS_PER_UNIT)
				{
					local_wpn = ud->unit.weapon_object_indices[ud->unit.current_weapon_index];
				}
			}
		}

		if (unique_identifier == local_unit && local_unit != NONE)
		{
			if (has_reflection_cube && change_color_source == 0 &&
				perp_brightness > 0.25f && par_brightness > 0.25f)
			{
				if (s_prof.visor_style > 0 && s_prof.visor_style < 16 && of_visors_enabled())
				{
					spec = &k_visor_skin_specs[s_prof.visor_style];
					is_visor = 1;
				}
			}
			else
			{
				if (s_prof.armor_skin > 0 && s_prof.armor_skin < 16 && of_armor_skins_enabled())
					spec = &k_armor_skins[s_prof.armor_skin];
			}
		}
		else if (unique_identifier == local_wpn && local_wpn != NONE)
		{
			if (s_prof.weapon_skin > 0 && s_prof.weapon_skin < 16 && of_weapon_skins_enabled())
			{
				spec = &k_weapon_skins[s_prof.weapon_skin];
				is_weapon_target = 1;
			}
		}
	}

	if (!spec)
		return;

	hi_r = (float)spec->hi_r * (1.0f / 255.0f);
	hi_g = (float)spec->hi_g * (1.0f / 255.0f);
	hi_b = (float)spec->hi_b * (1.0f / 255.0f);
	lo_r = (float)spec->lo_r * (1.0f / 255.0f);
	lo_g = (float)spec->lo_g * (1.0f / 255.0f);
	lo_b = (float)spec->lo_b * (1.0f / 255.0f);
	sp_r = (float)spec->sp_r * (1.0f / 255.0f);
	sp_g = (float)spec->sp_g * (1.0f / 255.0f);
	sp_b = (float)spec->sp_b * (1.0f / 255.0f);

	if (spec->pattern == 7)
	{
		real ph = (real)(system_milliseconds() % 60000UL) * 0.0022f;
		real s_mix = 0.5f + 0.5f * sine(ph);
		hi_r = of_clamp01(hi_r * (1.0f - s_mix) + sp_r * s_mix);
		hi_g = of_clamp01(hi_g * (1.0f - s_mix) + lo_g * s_mix);
		hi_b = of_clamp01(hi_b * (1.0f - s_mix) + lo_b * s_mix);
	}

	if (is_visor)
	{
		w_diff = 0.0f;
		w_spec = 0.85f;
		glow = (spec->pattern >= 6) ? 0.14f : 0.04f;
	}
	else if (spec->pattern == 1)
	{
		w_diff = 0.62f;
		w_spec = 0.30f;
		glow = 0.0f;
	}
	else if (spec->pattern == 3)
	{
		w_diff = 0.52f;
		w_spec = 0.78f;
		glow = 0.02f;
	}
	else if (spec->pattern >= 6)
	{
		real pulse = 0.55f + 0.45f * sine((real)(system_milliseconds() % 60000UL) * 0.0035f);
		w_diff = 0.58f;
		w_spec = 0.82f;
		glow = 0.12f * pulse;
	}
	else
	{
		w_diff = 0.58f;
		w_spec = 0.55f;
		glow = (spec->pattern == 5) ? 0.06f : 0.0f;
	}

	if (w_diff > 0.0f && (change_color_source > 0 || first_person || is_weapon_target))
	{
		float dr = hi_r * 0.72f + lo_r * 0.28f;
		float dg = hi_g * 0.72f + lo_g * 0.28f;
		float db = hi_b * 0.72f + lo_b * 0.28f;
		diff->red   = of_clamp01(diff->red   * (1.0f - w_diff) + dr * w_diff);
		diff->green = of_clamp01(diff->green * (1.0f - w_diff) + dg * w_diff);
		diff->blue  = of_clamp01(diff->blue  * (1.0f - w_diff) + db * w_diff);
	}

	if (has_reflection_cube && w_spec > 0.0f)
	{
		perp->red   = of_clamp01(perp->red   * (1.0f - w_spec) + hi_r * w_spec);
		perp->green = of_clamp01(perp->green * (1.0f - w_spec) + hi_g * w_spec);
		perp->blue  = of_clamp01(perp->blue  * (1.0f - w_spec) + hi_b * w_spec);
		para->red   = of_clamp01(para->red   * (1.0f - w_spec) + sp_r * w_spec);
		para->green = of_clamp01(para->green * (1.0f - w_spec) + sp_g * w_spec);
		para->blue  = of_clamp01(para->blue  * (1.0f - w_spec) + sp_b * w_spec);
		if (spec->pattern == 3 || is_visor)
		{
			perp->alpha = of_clamp01(perp->alpha * 1.15f + 0.08f);
			para->alpha = of_clamp01(para->alpha * 1.15f + 0.08f);
		}
	}

	if (glow > 0.0f)
	{
		self_illum->red   = of_clamp01(self_illum->red   + sp_r * glow);
		self_illum->green = of_clamp01(self_illum->green + sp_g * glow);
		self_illum->blue  = of_clamp01(self_illum->blue  + sp_b * glow);
	}
}
