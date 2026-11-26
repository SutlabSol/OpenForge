/*
 * OPENFORGE_UI_BUILDER.C
 *
 * Phase 5: Xbox v5 ui.map Scene & Menu Builder.
 * Note: Uses #include "zlib.h" (source/memory/zlib/zlib.h) for full deflate +
 * inflate support (NOT zlib_prefixed.h which is inflate-only).
 */

#include "cseries.h"
#include "math/real_math.h"
#include "camera/observer.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "sound/sound_definitions.h"
#include "interface/ui_widget.h"
#include "openforge_engine.h"
#include "openforge_ui_builder.h"
#include "zlib.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef remove
#undef rename
#undef malloc
#undef calloc
#undef realloc
#undef free

#define OF_XBOX_TAG_BASE    0x803A6000UL
#define OF_HEADER_BYTES     0x800UL
#define OF_XBOX_TAG_HDR_SZ  0x24UL
#define OF_ALIGN_UP(v, a)   (((uint32_t)(v) + ((uint32_t)(a) - 1u)) & ~((uint32_t)(a) - 1u))

/* UI drawing helpers exported by openforge_3d_mode.c */
extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);
extern void draw_quad(rectangle2d *rect, pixel32 color);
extern int forge_is_main_menu_active(void);
extern void platform_translate_path(char const *xbox_path, char *out_path, unsigned long out_size);

static void ui_draw_box_border(short x0, short y0, short x1, short y1, short thickness, uint32_t color)
{
	rectangle2d r;
	if (thickness < 1) thickness = 1;
	r.x0 = x0; r.y0 = y0; r.x1 = x1; r.y1 = (short)(y0 + thickness); draw_quad(&r, color);
	r.x0 = x0; r.y0 = (short)(y1 - thickness); r.x1 = x1; r.y1 = y1; draw_quad(&r, color);
	r.x0 = x0; r.y0 = y0; r.x1 = (short)(x0 + thickness); r.y1 = y1; draw_quad(&r, color);
	r.x0 = (short)(x1 - thickness); r.y0 = y0; r.x1 = x1; r.y1 = y1; draw_quad(&r, color);
}

static struct openforge_ui_builder_state s_ui;
static int s_ui_init = 0;
static int s_ui_menu_session = 0;
static int s_ui_tab = OF_UI_TAB_SCENE_SKY;
static int s_ui_row[OF_UI_TAB_COUNT];
static int s_ui_synced_from_live = 0;

static char const *const s_ui_tab_names[OF_UI_TAB_COUNT] = {
	"SCENE/SKY", "CAMERA", "SCENERY", "AUDIO", "EXPORT"
};

static char const *const s_preset_names[OF_UI_PRESET_COUNT] = {
	"STOCK RING", "DEEP SPACE", "SUNSET ORBIT", "COVENANT NEBULA", "FLOOD ECLIPSE"
};

static char const *const s_default_cam_names[15] = {
	"uicam", "load_campaign", "settings", "multiplayer", "new_campaign",
	"point_2", "point_3", "point_4", "point_5", "point_6",
	"point_7", "point_8", "point_9", "point_10", "point_11"
};

/* ---------- little-endian helpers */

static uint16_t ui_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t ui_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t ui_rs32(void const *p)
{
	return (int32_t)ui_r32(p);
}

static float ui_rf32(void const *p)
{
	uint32_t u = ui_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void ui_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void ui_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void ui_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	ui_w32(p, u);
}

static float ui_clampf(float v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static uint32_t ui_crc32_update(uint32_t crc, uint8_t const *bytes, uint32_t sz)
{
	static uint32_t tbl[256];
	static int tbl_init = 0;
	uint32_t i;
	if (!tbl_init)
	{
		for (i = 0; i < 256u; i++)
		{
			uint32_t c = i;
			int k;
			for (k = 0; k < 8; k++)
				c = (c & 1u) ? (c >> 1) ^ 0xEDB88320UL : (c >> 1);
			tbl[i] = c;
		}
		tbl_init = 1;
	}
	for (i = 0; i < sz; i++)
		crc = (crc >> 8) ^ tbl[(crc ^ bytes[i]) & 0xFFu];
	return crc;
}

static void ui_ensure_init(void)
{
	int i;
	if (s_ui_init)
		return;
	memset(&s_ui, 0, sizeof(s_ui));
	s_ui.preset = OF_UI_PRESET_STOCK;
	s_ui.fog_color[0] = 0.0f; s_ui.fog_color[1] = 0.0f; s_ui.fog_color[2] = 0.05f;
	s_ui.fog_density = 0.0f;
	s_ui.fog_start = 10.0f;
	s_ui.fog_opaque = 180.0f;
	s_ui.indoor_fog_color[0] = 0.0f; s_ui.indoor_fog_color[1] = 0.0f; s_ui.indoor_fog_color[2] = 0.10f;
	s_ui.indoor_fog_density = 0.0f;

	s_ui.cam_count = 15;
	for (i = 0; i < 15; i++)
	{
		snprintf(s_ui.cams[i].name, sizeof(s_ui.cams[i].name), "%s", s_default_cam_names[i]);
		s_ui.cams[i].fov_deg = 70.0f;
	}
	s_ui.ring_pos[0] = 12.30f; s_ui.ring_pos[1] = -1.80f; s_ui.ring_pos[2] = 15.50f;
	s_ui.ring_rot[0] = -0.42f; s_ui.ring_rot[1] = 0.0f;   s_ui.ring_rot[2] = -0.17f;
	s_ui.music_gain = 1.0f;
	s_ui.cam_preview_loop = 1;
	s_ui.last_inflated_bytes = 33582080u;
	s_ui_init = 1;
}

struct openforge_ui_builder_state *openforge_ui_builder_get_mut(void)
{
	ui_ensure_init();
	return &s_ui;
}

struct openforge_ui_builder_state const *openforge_ui_builder_get(void)
{
	ui_ensure_init();
	return &s_ui;
}

void openforge_ui_builder_reset(void)
{
	s_ui_init = 0;
	s_ui_synced_from_live = 0;
	ui_ensure_init();
}

void openforge_ui_builder_apply_preset(int preset_id)
{
	ui_ensure_init();
	if (preset_id < 0 || preset_id >= OF_UI_PRESET_COUNT)
		preset_id = OF_UI_PRESET_STOCK;
	s_ui.preset = preset_id;
	if (preset_id == OF_UI_PRESET_STOCK)
	{
		s_ui.sky_override = 0;
		s_ui.fog_density = 0.0f;
		s_ui.indoor_fog_density = 0.0f;
	}
	else if (preset_id == OF_UI_PRESET_DEEP_SPACE)
	{
		s_ui.sky_override = 1;
		s_ui.fog_color[0] = 0.04f; s_ui.fog_color[1] = 0.10f; s_ui.fog_color[2] = 0.24f;
		s_ui.fog_density = 0.22f; s_ui.fog_start = 16.0f; s_ui.fog_opaque = 220.0f;
		s_ui.indoor_fog_color[0] = 0.05f; s_ui.indoor_fog_color[1] = 0.12f; s_ui.indoor_fog_color[2] = 0.28f;
		s_ui.indoor_fog_density = 0.20f;
	}
	else if (preset_id == OF_UI_PRESET_SUNSET_ORBIT)
	{
		s_ui.sky_override = 1;
		s_ui.fog_color[0] = 0.58f; s_ui.fog_color[1] = 0.24f; s_ui.fog_color[2] = 0.12f;
		s_ui.fog_density = 0.38f; s_ui.fog_start = 12.0f; s_ui.fog_opaque = 140.0f;
		s_ui.indoor_fog_color[0] = 0.42f; s_ui.indoor_fog_color[1] = 0.16f; s_ui.indoor_fog_color[2] = 0.18f;
		s_ui.indoor_fog_density = 0.32f;
	}
	else if (preset_id == OF_UI_PRESET_COVENANT_NEBULA)
	{
		s_ui.sky_override = 1;
		s_ui.fog_color[0] = 0.36f; s_ui.fog_color[1] = 0.14f; s_ui.fog_color[2] = 0.56f;
		s_ui.fog_density = 0.35f; s_ui.fog_start = 10.0f; s_ui.fog_opaque = 150.0f;
		s_ui.indoor_fog_color[0] = 0.22f; s_ui.indoor_fog_color[1] = 0.08f; s_ui.indoor_fog_color[2] = 0.42f;
		s_ui.indoor_fog_density = 0.30f;
	}
	else if (preset_id == OF_UI_PRESET_FLOOD_ECLIPSE)
	{
		s_ui.sky_override = 1;
		s_ui.fog_color[0] = 0.18f; s_ui.fog_color[1] = 0.28f; s_ui.fog_color[2] = 0.12f;
		s_ui.fog_density = 0.45f; s_ui.fog_start = 8.0f; s_ui.fog_opaque = 120.0f;
		s_ui.indoor_fog_color[0] = 0.14f; s_ui.indoor_fog_color[1] = 0.22f; s_ui.indoor_fog_color[2] = 0.10f;
		s_ui.indoor_fog_density = 0.40f;
	}
}

/* ---------- live sync with loaded ui.map scenario */

static void ui_sync_from_live_scenario(void)
{
	struct scenario *scen;
	int i;
	if (s_ui_synced_from_live || !forge_is_main_menu_active())
		return;
	scen = global_scenario_try_and_get();
	if (!scen || scen->type != _scenario_type_main_menu)
		return;

	if (scen->cutscene_camera_points.count > 0 && scen->cutscene_camera_points.address)
	{
		int cnt = (int)scen->cutscene_camera_points.count;
		if (cnt > OPENFORGE_UIMAP_MAX_CAMS)
			cnt = OPENFORGE_UIMAP_MAX_CAMS;
		s_ui.cam_count = cnt;
		for (i = 0; i < cnt; i++)
		{
			struct scenario_cutscene_camera_point const *cp =
				TAG_BLOCK_GET_ELEMENT(&scen->cutscene_camera_points, i, struct scenario_cutscene_camera_point);
			if (!cp)
				continue;
			snprintf(s_ui.cams[i].name, sizeof(s_ui.cams[i].name), "%s", cp->name);
			s_ui.cams[i].pos[0] = cp->position.x;
			s_ui.cams[i].pos[1] = cp->position.y;
			s_ui.cams[i].pos[2] = cp->position.z;
			s_ui.cams[i].rot[0] = cp->orientation.yaw;
			s_ui.cams[i].rot[1] = cp->orientation.pitch;
			s_ui.cams[i].rot[2] = cp->orientation.roll;
			s_ui.cams[i].fov_deg = (cp->field_of_view > 0.1f) ? (cp->field_of_view * (180.0f / 3.14159265f)) : 70.0f;
		}
	}

	if (scen->scenery.count > 0 && scen->scenery.address)
	{
		struct scenario_object_datum const *so =
			(struct scenario_object_datum const *)scen->scenery.address;
		s_ui.ring_pos[0] = so->position.x;
		s_ui.ring_pos[1] = so->position.y;
		s_ui.ring_pos[2] = so->position.z;
		s_ui.ring_rot[0] = so->rotation.yaw;
		s_ui.ring_rot[1] = so->rotation.pitch;
		s_ui.ring_rot[2] = so->rotation.roll;
	}
	s_ui_synced_from_live = 1;
}

static void ui_apply_live_preview_to_tags(void)
{
	struct scenario *scen;
	if (!forge_is_main_menu_active())
		return;
	scen = global_scenario_try_and_get();
	if (!scen || scen->type != _scenario_type_main_menu)
		return;

	if (s_ui.sky_override && scen->sky_references.count > 0 && scen->sky_references.address)
	{
		struct tag_reference const *sr = (struct tag_reference const *)scen->sky_references.address;
		if (sr->index != NONE)
		{
			struct sky *sk = sky_definition_get(sr->index);
			if (sk)
			{
				sk->outdoor_fog.color.red = s_ui.fog_color[0];
				sk->outdoor_fog.color.green = s_ui.fog_color[1];
				sk->outdoor_fog.color.blue = s_ui.fog_color[2];
				sk->outdoor_fog.maximum_density = s_ui.fog_density;
				sk->outdoor_fog.start_distance = s_ui.fog_start;
				sk->outdoor_fog.opaque_distance = s_ui.fog_opaque;
				sk->indoor_fog.color.red = s_ui.indoor_fog_color[0];
				sk->indoor_fog.color.green = s_ui.indoor_fog_color[1];
				sk->indoor_fog.color.blue = s_ui.indoor_fog_color[2];
				sk->indoor_fog.maximum_density = s_ui.indoor_fog_density;
			}
		}
	}
}

void openforge_ui_builder_enter(void)
{
	ui_ensure_init();
	ui_sync_from_live_scenario();
	s_ui_menu_session = 1;
	ui_widgets_inhibit_processing(TRUE);
	snprintf(s_ui.status, sizeof(s_ui.status), "UI.MAP Scene Builder Ready ([F3] Safe Zones, [F4] Camera)");
}

void openforge_ui_builder_exit(void)
{
	if (s_ui_menu_session)
	{
		s_ui_menu_session = 0;
		ui_widgets_inhibit_processing(FALSE);
	}
	if (g_forge.active_modal == _forge_modal_ui_builder)
		g_forge.active_modal = _forge_modal_none;
}

int openforge_ui_builder_active(void)
{
	return s_ui_menu_session || (g_forge_session_enabled && g_forge.active_modal == _forge_modal_ui_builder);
}

void openforge_ui_builder_toggle_safe_zones(void)
{
	ui_ensure_init();
	s_ui.safe_zones_visible = !s_ui.safe_zones_visible;
	snprintf(s_ui.status, sizeof(s_ui.status), "Menu Safe-Zone Overlay: %s",
		s_ui.safe_zones_visible ? "ON (16:9 + 4:3)" : "OFF");
}

void openforge_ui_builder_toggle_cam_preview(void)
{
	ui_ensure_init();
	s_ui.cam_preview_active = !s_ui.cam_preview_active;
	s_ui.preview_time = 0.0f;
	snprintf(s_ui.status, sizeof(s_ui.status), "UI Camera Preview: %s",
		s_ui.cam_preview_active ? "ACTIVE" : "OFF");
}

/* ---------- UI navigation helpers */

static int ui_tab_row_count(int tab)
{
	switch (tab)
	{
	case OF_UI_TAB_SCENE_SKY: return 8;
	case OF_UI_TAB_CAMERA:    return 10;
	case OF_UI_TAB_SCENERY:   return 8;
	case OF_UI_TAB_AUDIO:     return 3;
	case OF_UI_TAB_EXPORT:    return 5;
	default:                  return 1;
	}
}

static void ui_add_extra_scenery(void)
{
	int i;
	for (i = 0; i < OPENFORGE_UIMAP_MAX_SCENERY; i++)
	{
		if (!s_ui.extra_scenery[i].active)
		{
			s_ui.extra_scenery[i].active = 1;
			s_ui.extra_scenery[i].pos[0] = s_ui.ring_pos[0] + (float)(i + 1) * 4.0f;
			s_ui.extra_scenery[i].pos[1] = s_ui.ring_pos[1];
			s_ui.extra_scenery[i].pos[2] = s_ui.ring_pos[2];
			s_ui.extra_scenery[i].rot[0] = 0.0f;
			s_ui.extra_scenery[i].rot[1] = 0.0f;
			s_ui.extra_scenery[i].rot[2] = 0.0f;
			snprintf(s_ui.status, sizeof(s_ui.status), "Added Extra Halo Scenery #%d", i + 1);
			return;
		}
	}
	snprintf(s_ui.status, sizeof(s_ui.status), "Max %d Extra Scenery Placed", OPENFORGE_UIMAP_MAX_SCENERY);
}

static void ui_remove_extra_scenery(void)
{
	int i;
	for (i = OPENFORGE_UIMAP_MAX_SCENERY - 1; i >= 0; i--)
	{
		if (s_ui.extra_scenery[i].active)
		{
			s_ui.extra_scenery[i].active = 0;
			snprintf(s_ui.status, sizeof(s_ui.status), "Removed Extra Scenery #%d", i + 1);
			return;
		}
	}
}

void openforge_ui_builder_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back)
{
	int rows;
	int *cur;
	float dir;
	struct openforge_ui_cam_edit *cam;

	ui_ensure_init();
	if (back)
	{
		openforge_ui_builder_exit();
		return;
	}
	if (tab_prev) s_ui_tab = (s_ui_tab + OF_UI_TAB_COUNT - 1) % OF_UI_TAB_COUNT;
	if (tab_next) s_ui_tab = (s_ui_tab + 1) % OF_UI_TAB_COUNT;

	rows = ui_tab_row_count(s_ui_tab);
	cur = &s_ui_row[s_ui_tab];
	if (*cur >= rows) *cur = rows - 1;
	if (up) *cur = (*cur + rows - 1) % rows;
	if (down) *cur = (*cur + 1) % rows;

	if (!left && !right && !enter)
		return;
	dir = left ? -1.0f : 1.0f;
	cam = &s_ui.cams[s_ui.selected_cam];

	if (s_ui_tab == OF_UI_TAB_SCENE_SKY)
	{
		if (*cur == 0 && (left || right || enter))
		{
			int next_p = (s_ui.preset + (left ? OF_UI_PRESET_COUNT - 1 : 1)) % OF_UI_PRESET_COUNT;
			openforge_ui_builder_apply_preset(next_p);
			snprintf(s_ui.status, sizeof(s_ui.status), "Preset: %s", s_preset_names[next_p]);
		}
		else if (*cur == 1 && (left || right || enter))
			s_ui.sky_override = !s_ui.sky_override;
		else if (*cur >= 2 && *cur <= 4 && (left || right))
		{
			s_ui.sky_override = 1;
			s_ui.fog_color[*cur - 2] = ui_clampf(s_ui.fog_color[*cur - 2] + dir * 0.04f, 0.0f, 1.0f);
		}
		else if (*cur == 5 && (left || right))
		{
			s_ui.sky_override = 1;
			s_ui.fog_density = ui_clampf(s_ui.fog_density + dir * 0.05f, 0.0f, 1.0f);
		}
		else if (*cur == 6 && (left || right))
		{
			s_ui.sky_override = 1;
			s_ui.fog_opaque = ui_clampf(s_ui.fog_opaque + dir * 10.0f, 10.0f, 500.0f);
		}
		else if (*cur == 7 && enter)
		{
			openforge_ui_builder_toggle_safe_zones();
		}
		ui_apply_live_preview_to_tags();
	}
	else if (s_ui_tab == OF_UI_TAB_CAMERA)
	{
		if (*cur == 0 && (left || right))
		{
			int cnt = s_ui.cam_count > 0 ? s_ui.cam_count : 15;
			s_ui.selected_cam = (s_ui.selected_cam + (left ? cnt - 1 : 1)) % cnt;
		}
		else if (*cur >= 1 && *cur <= 3 && (left || right))
		{
			cam->overridden = 1;
			cam->pos[*cur - 1] += dir * 0.25f;
		}
		else if (*cur >= 4 && *cur <= 6 && (left || right))
		{
			cam->overridden = 1;
			cam->rot[*cur - 4] += dir * 0.05f;
		}
		else if (*cur == 7 && (left || right))
		{
			cam->overridden = 1;
			cam->fov_deg = ui_clampf(cam->fov_deg + dir * 2.0f, 35.0f, 110.0f);
		}
		else if (*cur == 8 && enter)
		{
			openforge_ui_builder_toggle_cam_preview();
		}
		else if (*cur == 9 && (enter || left || right))
		{
			s_ui.cam_preview_loop = !s_ui.cam_preview_loop;
		}
	}
	else if (s_ui_tab == OF_UI_TAB_SCENERY)
	{
		if (*cur >= 0 && *cur <= 2 && (left || right))
		{
			s_ui.ring_override = 1;
			s_ui.ring_pos[*cur] += dir * 0.5f;
		}
		else if (*cur >= 3 && *cur <= 5 && (left || right))
		{
			s_ui.ring_override = 1;
			s_ui.ring_rot[*cur - 3] += dir * 0.05f;
		}
		else if (*cur == 6 && enter)
		{
			ui_add_extra_scenery();
		}
		else if (*cur == 7 && enter)
		{
			ui_remove_extra_scenery();
		}
	}
	else if (s_ui_tab == OF_UI_TAB_AUDIO)
	{
		if (*cur == 0 && (left || right || enter))
		{
			s_ui.music_override = 1;
			s_ui.music_muted = !s_ui.music_muted;
		}
		else if (*cur == 1 && (left || right))
		{
			s_ui.music_override = 1;
			s_ui.music_gain = ui_clampf(s_ui.music_gain + dir * 0.05f, 0.0f, 1.5f);
		}
		else if (*cur == 2 && enter)
		{
			s_ui.music_override = 0;
			s_ui.music_muted = 0;
			s_ui.music_gain = 1.0f;
			snprintf(s_ui.status, sizeof(s_ui.status), "Title Music Reset to Stock Gain (1.00)");
		}
	}
	else if (s_ui_tab == OF_UI_TAB_EXPORT)
	{
		if (*cur == 2 && enter)
		{
			char err[256] = "";
			if (openforge_ui_builder_apply_to_maps_dir(NULL, err, sizeof(err)))
				snprintf(s_ui.status, sizeof(s_ui.status), "Applied Custom Xbox v5 ui.map! (Stock backed up)");
			else
				snprintf(s_ui.status, sizeof(s_ui.status), "Apply Failed: %s", err[0] ? err : "error");
		}
		else if (*cur == 3 && enter)
		{
			char err[256] = "";
			if (openforge_ui_builder_restore_stock(NULL, err, sizeof(err)))
				snprintf(s_ui.status, sizeof(s_ui.status), "Restored Stock ui.map from ui.map.stock.bak!");
			else
				snprintf(s_ui.status, sizeof(s_ui.status), "Restore Failed: %s", err[0] ? err : "error");
		}
		else if (*cur == 4 && enter)
		{
			char err[256] = "";
			if (openforge_ui_builder_export_mod("OpenForge_CustomUI", err, sizeof(err)))
				snprintf(s_ui.status, sizeof(s_ui.status), "Exported mods/OpenForge_CustomUI & OpenForge_data/exports/ui!");
			else
				snprintf(s_ui.status, sizeof(s_ui.status), "Mod Export Failed: %s", err[0] ? err : "error");
		}
	}
}

void openforge_ui_builder_update(float dt)
{
	static int pu, pd, pl, pr, pq, pe, pent, pesc, pf3, pf4;
	int cu, cd, cl, cr, cq, ce, cent, cesc, cf3, cf4;

	ui_ensure_init();
	if (s_ui.cam_preview_active && dt > 0.0f && dt < 0.25f)
		s_ui.preview_time += dt;

	if (!s_ui_menu_session)
		return;

	cu = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
	cd = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
	cl = (GetAsyncKeyState(VK_LEFT) & 0x8000) != 0;
	cr = (GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0;
	cq = (GetAsyncKeyState('Q') & 0x8000) != 0;
	ce = (GetAsyncKeyState('E') & 0x8000) != 0;
	cent = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
	cesc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
	cf3 = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
	cf4 = (GetAsyncKeyState(VK_F4) & 0x8000) != 0;

	if (cf3 && !pf3) openforge_ui_builder_toggle_safe_zones();
	if (cf4 && !pf4) openforge_ui_builder_toggle_cam_preview();

	openforge_ui_builder_input(
		cu && !pu, cd && !pd, cl && !pl, cr && !pr,
		cq && !pq, ce && !pe, cent && !pent, cesc && !pesc);

	pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce; pent = cent; pesc = cesc; pf3 = cf3; pf4 = cf4;
}

int openforge_ui_builder_override_camera(void *out_observer_result)
{
	struct observer_result *obs = (struct observer_result *)out_observer_result;
	struct openforge_ui_cam_edit const *cam;
	float yaw, pitch, pos[3], fov_deg;

	ui_ensure_init();
	if (!openforge_ui_builder_active() || !s_ui.cam_preview_active || !obs)
		return 0;

	if (s_ui.cam_preview_loop && s_ui.cam_count >= 2)
	{
		float total = (float)s_ui.cam_count;
		float fpos = fmodf(s_ui.preview_time * 0.25f, total);
		int i0 = (int)fpos % s_ui.cam_count;
		int i1 = (i0 + 1) % s_ui.cam_count;
		float t = fpos - (float)((int)fpos);
		float s = t * t * (3.0f - 2.0f * t);
		struct openforge_ui_cam_edit const *c0 = &s_ui.cams[i0];
		struct openforge_ui_cam_edit const *c1 = &s_ui.cams[i1];
		pos[0] = c0->pos[0] + (c1->pos[0] - c0->pos[0]) * s;
		pos[1] = c0->pos[1] + (c1->pos[1] - c0->pos[1]) * s;
		pos[2] = c0->pos[2] + (c1->pos[2] - c0->pos[2]) * s;
		yaw = c0->rot[0] + (c1->rot[0] - c0->rot[0]) * s;
		pitch = c0->rot[1] + (c1->rot[1] - c0->rot[1]) * s;
		fov_deg = c0->fov_deg + (c1->fov_deg - c0->fov_deg) * s;
	}
	else
	{
		cam = &s_ui.cams[s_ui.selected_cam];
		pos[0] = cam->pos[0]; pos[1] = cam->pos[1]; pos[2] = cam->pos[2];
		yaw = cam->rot[0]; pitch = cam->rot[1]; fov_deg = cam->fov_deg;
	}

	obs->position.x = pos[0];
	obs->position.y = pos[1];
	obs->position.z = pos[2];
	obs->forward.i = cosf(yaw) * cosf(pitch);
	obs->forward.j = sinf(yaw) * cosf(pitch);
	obs->forward.k = sinf(pitch);
	obs->up.i = -cosf(yaw) * sinf(pitch);
	obs->up.j = -sinf(yaw) * sinf(pitch);
	obs->up.k = cosf(pitch);
	obs->field_of_view = (fov_deg > 10.0f ? fov_deg : 70.0f) * (3.14159265f / 180.0f);
	return 1;
}

/* ---------- Draw Panel & [F3] 16:9 / 4:3 Safe-Zone Overlay */

static void draw_safe_zone_overlay(short wx0, short wy0, short wx1, short wy1, long font_index)
{
	short w = (short)(wx1 - wx0);
	short h = (short)(wy1 - wy0);
	short w43 = (short)((h * 4) / 3);
	short x43_0 = (short)(wx0 + (w - w43) / 2);
	short x43_1 = (short)(x43_0 + w43);
	short scale_w = (w43 > 0) ? w43 : 640;

	/* Outer 16:9 action-safe margin */
	ui_draw_box_border((short)(wx0 + 18), (short)(wy0 + 14), (short)(wx1 - 18), (short)(wy1 - 14), 2, 0x906EC6FFu);
	openforge_ui_draw_str(0, font_index, (short)(wx0 + 24), (short)(wy0 + 18), "16:9 WIDESCREEN ACTION SAFE", 0xB06EC6FFu);

	/* Centered 4:3 OpenCE UI widget coordinate frame (640x480 logical) */
	if (w43 > 0 && x43_0 > wx0 + 8)
	{
		rectangle2d r_left = { wy0, wx0, wy1, x43_0 };
		rectangle2d r_right = { wy0, x43_1, wy1, wx1 };
		draw_quad(&r_left, 0x30000814u);
		draw_quad(&r_right, 0x30000814u);
	}
	ui_draw_box_border(x43_0, (short)(wy0 + 4), x43_1, (short)(wy1 - 4), 2, 0xCCFFB840u);
	openforge_ui_draw_str(0, font_index, (short)(x43_0 + 8), (short)(wy0 + 8), "4:3 MENU SAFE", 0xEEFFB840u);

	/* Halo Title Logo & Main Menu List safe guides inside 4:3 frame */
	{
		short logo_x0 = (short)(x43_0 + (scale_w * 96) / 640);
		short logo_x1 = (short)(x43_0 + (scale_w * 544) / 640);
		short logo_y0 = (short)(wy0 + (h * 48) / 480);
		short logo_y1 = (short)(wy0 + (h * 158) / 480);
		short list_x0 = (short)(x43_0 + (scale_w * 160) / 640);
		short list_x1 = (short)(x43_0 + (scale_w * 480) / 640);
		short list_y0 = (short)(wy0 + (h * 176) / 480);
		short list_y1 = (short)(wy0 + (h * 412) / 480);
		ui_draw_box_border(logo_x0, logo_y0, logo_x1, logo_y1, 1, 0xA038D8FFu);
		openforge_ui_draw_str(0, font_index, (short)(logo_x0 + 6), (short)(logo_y0 + 4), "HALO LOGO ZONE", 0xC038D8FFu);
		ui_draw_box_border(list_x0, list_y0, list_x1, list_y1, 1, 0xA060FF90u);
		openforge_ui_draw_str(0, font_index, (short)(list_x0 + 6), (short)(list_y0 + 4), "MAIN MENU ITEMS", 0xC060FF90u);
	}
}

void openforge_ui_builder_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	short box_w = 520;
	short box_h = 372;
	short px0, py0, px1, py1, tab_w;
	int i, rows, extra_cnt = 0;

	ui_ensure_init();
	if (s_ui.safe_zones_visible)
		draw_safe_zone_overlay(win_x0, win_y0, win_x1, win_y1, font_index);

	/* Dock slightly right if Safe-Zone overlay is visible, else centered */
	px0 = s_ui.safe_zones_visible ? (short)(win_x1 - box_w - 22) : (short)((win_x0 + win_x1 - box_w) / 2);
	py0 = (short)((win_y0 + win_y1 - box_h) / 2);
	if (px0 < win_x0 + 12) px0 = (short)(win_x0 + 12);
	px1 = (short)(px0 + box_w);
	py1 = (short)(py0 + box_h);

	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(1, font_index, (short)(px0 + 16), (short)(py0 + 5),
		"UI.MAP SCENE BUILDER (XBOX V5)", 0xFFFFFFFFu);

	tab_w = (short)((box_w - 28) / OF_UI_TAB_COUNT);
	for (i = 0; i < OF_UI_TAB_COUNT; i++)
	{
		short tx = (short)(px0 + 14 + i * tab_w);
		openforge_ui_draw_button(font_index, tx, (short)(py0 + 30), (short)(tab_w - 3), 22,
			i == s_ui_tab, s_ui_tab_names[i]);
	}
	openforge_ui_draw_line((short)(px0 + 14), (short)(py0 + 56), (short)(px1 - 14), (short)(py0 + 56), 2);

	for (i = 0; i < OPENFORGE_UIMAP_MAX_SCENERY; i++)
		if (s_ui.extra_scenery[i].active) extra_cnt++;

	rows = ui_tab_row_count(s_ui_tab);
	for (i = 0; i < rows; i++)
	{
		short ry = (short)(py0 + 64 + i * 26);
		int sel = (i == s_ui_row[s_ui_tab]);
		uint32_t col = sel ? 0xFFFFFFFFu : 0xFF6EC6FFu;
		char lbl[96] = "", val[96] = "";
		struct openforge_ui_cam_edit const *cam = &s_ui.cams[s_ui.selected_cam];

		if (s_ui_tab == OF_UI_TAB_SCENE_SKY)
		{
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "MOOD PRESET:"); snprintf(val, sizeof(val), "< %s >", s_preset_names[s_ui.preset]); break;
			case 1: snprintf(lbl, sizeof(lbl), "OVERRIDE UI SKY/FOG:"); snprintf(val, sizeof(val), "%s", s_ui.sky_override ? "ON" : "OFF"); break;
			case 2: snprintf(lbl, sizeof(lbl), "FOG RED:"); snprintf(val, sizeof(val), "%.2f", s_ui.fog_color[0]); break;
			case 3: snprintf(lbl, sizeof(lbl), "FOG GREEN:"); snprintf(val, sizeof(val), "%.2f", s_ui.fog_color[1]); break;
			case 4: snprintf(lbl, sizeof(lbl), "FOG BLUE:"); snprintf(val, sizeof(val), "%.2f", s_ui.fog_color[2]); break;
			case 5: snprintf(lbl, sizeof(lbl), "FOG DENSITY:"); snprintf(val, sizeof(val), "%.2f", s_ui.fog_density); break;
			case 6: snprintf(lbl, sizeof(lbl), "FOG OPAQUE DIST:"); snprintf(val, sizeof(val), "%.0f", s_ui.fog_opaque); break;
			case 7: snprintf(lbl, sizeof(lbl), "TOGGLE [F3] SAFE-ZONE OVERLAY"); snprintf(val, sizeof(val), "%s", s_ui.safe_zones_visible ? "ON" : "OFF"); break;
			}
		}
		else if (s_ui_tab == OF_UI_TAB_CAMERA)
		{
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "CAMERA POINT (%d/%d):", s_ui.selected_cam + 1, s_ui.cam_count); snprintf(val, sizeof(val), "< %s >", cam->name); break;
			case 1: snprintf(lbl, sizeof(lbl), "POS X:"); snprintf(val, sizeof(val), "%.2f", cam->pos[0]); break;
			case 2: snprintf(lbl, sizeof(lbl), "POS Y:"); snprintf(val, sizeof(val), "%.2f", cam->pos[1]); break;
			case 3: snprintf(lbl, sizeof(lbl), "POS Z:"); snprintf(val, sizeof(val), "%.2f", cam->pos[2]); break;
			case 4: snprintf(lbl, sizeof(lbl), "YAW (RAD):"); snprintf(val, sizeof(val), "%.2f", cam->rot[0]); break;
			case 5: snprintf(lbl, sizeof(lbl), "PITCH (RAD):"); snprintf(val, sizeof(val), "%.2f", cam->rot[1]); break;
			case 6: snprintf(lbl, sizeof(lbl), "ROLL (RAD):"); snprintf(val, sizeof(val), "%.2f", cam->rot[2]); break;
			case 7: snprintf(lbl, sizeof(lbl), "FIELD OF VIEW:"); snprintf(val, sizeof(val), "%.1f DEG", cam->fov_deg); break;
			case 8: snprintf(lbl, sizeof(lbl), "TOGGLE [F4] LIVE PREVIEW"); snprintf(val, sizeof(val), "%s", s_ui.cam_preview_active ? "ACTIVE" : "OFF"); break;
			case 9: snprintf(lbl, sizeof(lbl), "PREVIEW SPLINE LOOP:"); snprintf(val, sizeof(val), "%s", s_ui.cam_preview_loop ? "RING LOOP" : "SELECTED PT"); break;
			}
		}
		else if (s_ui_tab == OF_UI_TAB_SCENERY)
		{
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "HALO RING POS X:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_pos[0]); break;
			case 1: snprintf(lbl, sizeof(lbl), "HALO RING POS Y:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_pos[1]); break;
			case 2: snprintf(lbl, sizeof(lbl), "HALO RING POS Z:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_pos[2]); break;
			case 3: snprintf(lbl, sizeof(lbl), "HALO RING YAW:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_rot[0]); break;
			case 4: snprintf(lbl, sizeof(lbl), "HALO RING PITCH:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_rot[1]); break;
			case 5: snprintf(lbl, sizeof(lbl), "HALO RING ROLL:"); snprintf(val, sizeof(val), "%.2f", s_ui.ring_rot[2]); break;
			case 6: snprintf(lbl, sizeof(lbl), "ADD EXTRA SCENERY [ENTER]"); snprintf(val, sizeof(val), "%d EXTRA", extra_cnt); break;
			case 7: snprintf(lbl, sizeof(lbl), "REMOVE LAST EXTRA SCENERY"); break;
			}
		}
		else if (s_ui_tab == OF_UI_TAB_AUDIO)
		{
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "MUTE TITLE MUSIC:"); snprintf(val, sizeof(val), "%s", s_ui.music_muted ? "MUTED" : "AUDIBLE"); break;
			case 1: snprintf(lbl, sizeof(lbl), "TITLE MUSIC GAIN:"); snprintf(val, sizeof(val), "%.2fX", s_ui.music_gain); break;
			case 2: snprintf(lbl, sizeof(lbl), "RESET TITLE AUDIO [ENTER]"); break;
			}
		}
		else if (s_ui_tab == OF_UI_TAB_EXPORT)
		{
			int has_bak = openforge_ui_builder_has_stock_backup(NULL);
			uint32_t est_bytes = s_ui.last_inflated_bytes + (uint32_t)extra_cnt * 72u + 512u;
			switch (i)
			{
			case 0: snprintf(lbl, sizeof(lbl), "STOCK BACKUP:"); snprintf(val, sizeof(val), "%s", has_bak ? "ui.map.stock.bak PRESENT" : "WILL CREATE ON APPLY"); break;
			case 1: snprintf(lbl, sizeof(lbl), "INFLATED BUDGET (35MB CAP):"); snprintf(val, sizeof(val), "%.2f / 35.00 MB", (double)est_bytes / (1024.0 * 1024.0)); break;
			case 2: snprintf(lbl, sizeof(lbl), "EXPORT & APPLY TO maps/ui.map [ENTER]"); break;
			case 3: snprintf(lbl, sizeof(lbl), "RESTORE STOCK ui.map [ENTER]"); break;
			case 4: snprintf(lbl, sizeof(lbl), "EXPORT NON-DESTRUCTIVE MOD [ENTER]"); snprintf(val, sizeof(val), "mods/OpenForge_CustomUI"); break;
			}
		}

		openforge_ui_draw_row_bar(sel, (short)(px0 + 16), ry, (short)(px1 - 16), (short)(ry + 24));
		openforge_ui_draw_str_box(1, font_index, (short)(px0 + 24), (short)(ry + 2), (short)(px0 + 310), (short)(ry + 24), 0, lbl, col);
		if (val[0])
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 300), (short)(ry + 3), (short)(px1 - 24), (short)(ry + 24), 1, val, col);
	}

	if (s_ui.status[0])
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py1 - 52), (short)(px1 - 16), (short)(py1 - 32), 0, s_ui.status, 0xFFFFD060u);
	openforge_ui_draw_str_box(0, font_index, (short)(px0 + 16), (short)(py1 - 28), (short)(px1 - 16), (short)(py1 - 8), 2,
		"[Q/E] TABS  [<-/->] EDIT  [F3] SAFE ZONES  [F4] CAM  [ESC] BACK", 0xFFFFFFFFu);
}

/* ---------- Xbox v5 IO, Validation, Rebuild, Backup & Restore */

static int ui_read_file(char const *path, uint8_t **out_data, uint32_t *out_sz)
{
	FILE *f;
	long sz;
	uint8_t *b;
	*out_data = NULL;
	*out_sz = 0;
	if (!path || !path[0]) return 0;
	f = fopen(path, "rb");
	if (!f) return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < (long)OF_HEADER_BYTES || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	b = (uint8_t *)malloc((size_t)sz);
	if (!b) { fclose(f); return 0; }
	if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
	fclose(f);
	*out_data = b;
	*out_sz = (uint32_t)sz;
	return 1;
}

static int ui_write_file_atomic(char const *dst_path, uint8_t const *bytes, uint32_t sz, char *err_buf, size_t err_sz)
{
	char tmp_path[540];
	FILE *f;
	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
	f = fopen(tmp_path, "wb");
	if (!f)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot open %s for writing", tmp_path);
		return 0;
	}
	if (fwrite(bytes, 1, sz, f) != sz || fflush(f) != 0)
	{
		fclose(f);
		remove(tmp_path);
		if (err_buf) snprintf(err_buf, err_sz, "write failed for %s", tmp_path);
		return 0;
	}
	fclose(f);
	remove(dst_path);
	if (rename(tmp_path, dst_path) != 0)
	{
		remove(tmp_path);
		if (err_buf) snprintf(err_buf, err_sz, "atomic rename failed for %s", dst_path);
		return 0;
	}
	return 1;
}

static void ui_resolve_maps_dir(char const *maps_dir_opt, char *out_dir, size_t out_sz)
{
	if (maps_dir_opt && maps_dir_opt[0])
	{
		snprintf(out_dir, out_sz, "%s", maps_dir_opt);
		return;
	}
	platform_translate_path("d:\\maps", out_dir, (unsigned long)out_sz);
	{
		size_t n = strlen(out_dir);
		while (n > 0 && (out_dir[n - 1] == '\\' || out_dir[n - 1] == '/'))
			out_dir[--n] = '\0';
	}
	if (!out_dir[0])
		snprintf(out_dir, out_sz, "maps");
}

static int ui_inflate_xbox_body(uint8_t const *raw, uint32_t raw_sz, uint8_t **out_full, uint32_t *out_full_sz, char *err_buf, size_t err_sz)
{
	uint32_t file_len;
	uint8_t *full;
	z_stream strm;
	int zrc;

	*out_full = NULL;
	*out_full_sz = 0;
	if (!raw || raw_sz <= OF_HEADER_BYTES)
	{
		if (err_buf) snprintf(err_buf, err_sz, "ui.map file too small");
		return 0;
	}
	file_len = ui_r32(raw + 0x08u);
	if (file_len <= OF_HEADER_BYTES || file_len > OPENFORGE_UIMAP_MAX_SIZE_BYTES)
	{
		if (err_buf) snprintf(err_buf, err_sz, "ui.map file_length 0x%lX out of range (max 35 MB)", (unsigned long)file_len);
		return 0;
	}
	full = (uint8_t *)malloc(file_len);
	if (!full)
	{
		if (err_buf) snprintf(err_buf, err_sz, "out of memory inflating ui.map (%lu bytes)", (unsigned long)file_len);
		return 0;
	}
	memcpy(full, raw, OF_HEADER_BYTES);

	/* Check if body is already uncompressed (fallback) or zlib-compressed */
	if (raw_sz == file_len && ui_r32(raw + 0x10u) + ui_r32(raw + 0x14u) <= raw_sz)
	{
		uint32_t toff = ui_r32(raw + 0x10u);
		if (ui_r32(raw + toff + 0x20u) == 'tags')
		{
			memcpy(full + OF_HEADER_BYTES, raw + OF_HEADER_BYTES, file_len - OF_HEADER_BYTES);
			*out_full = full;
			*out_full_sz = file_len;
			return 1;
		}
	}

	memset(&strm, 0, sizeof(strm));
	strm.next_in = (Bytef *)(raw + OF_HEADER_BYTES);
	strm.avail_in = (uInt)(raw_sz - OF_HEADER_BYTES);
	strm.next_out = (Bytef *)(full + OF_HEADER_BYTES);
	strm.avail_out = (uInt)(file_len - OF_HEADER_BYTES);
	if (inflateInit(&strm) != Z_OK)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "zlib inflateInit failed");
		return 0;
	}
	zrc = inflate(&strm, Z_FINISH);
	inflateEnd(&strm);
	if (zrc != Z_STREAM_END || OF_HEADER_BYTES + (uint32_t)strm.total_out != file_len)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "zlib inflate failed (zrc=%d out=%lu expected=%lu)",
			zrc, (unsigned long)(OF_HEADER_BYTES + strm.total_out), (unsigned long)file_len);
		return 0;
	}
	*out_full = full;
	*out_full_sz = file_len;
	return 1;
}

int openforge_ui_builder_validate_xbox_v5(char const *ui_path, char *err_buf, size_t err_sz)
{
	uint8_t *raw = NULL, *full = NULL;
	uint32_t raw_sz = 0, full_sz = 0;
	uint32_t ver, flen, toff, tsz, flg1;
	uint16_t stype;
	uint32_t inst_va, scnr_h, tcnt, inst_off, dva, scnr_off;
	uint16_t scnr_idx;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!ui_read_file(ui_path, &raw, &raw_sz))
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot read %s", ui_path ? ui_path : "(null)");
		return 0;
	}
	if (ui_r32(raw + 0x00u) != 'head' || ui_r32(raw + 0x7FCu) != 'foot')
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "invalid head/foot signature");
		return 0;
	}
	ver = ui_r32(raw + 0x04u);
	flen = ui_r32(raw + 0x08u);
	toff = ui_r32(raw + 0x10u);
	tsz = ui_r32(raw + 0x14u);
	stype = ui_r16(raw + 0x60u);
	flg1 = ui_r32(raw + 0x1FCu);

	if (ver != 5u || stype != 2u || flg1 != 0u)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "invalid Xbox v5 ui.map header (ver=%lu stype=%u flg1=0x%lX)",
			(unsigned long)ver, (unsigned)stype, (unsigned long)flg1);
		return 0;
	}
	if (toff < OF_HEADER_BYTES || tsz < OF_XBOX_TAG_HDR_SZ || (uint64_t)toff + tsz > flen || flen > OPENFORGE_UIMAP_MAX_SIZE_BYTES)
	{
		free(raw);
		if (err_buf) snprintf(err_buf, err_sz, "invalid tag bounds (toff=0x%lX tsz=0x%lX flen=0x%lX)",
			(unsigned long)toff, (unsigned long)tsz, (unsigned long)flen);
		return 0;
	}

	if (!ui_inflate_xbox_body(raw, raw_sz, &full, &full_sz, err_buf, err_sz))
	{
		free(raw);
		return 0;
	}
	free(raw);

	if (ui_r32(full + toff + 0x20u) != 'tags')
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "missing 'tags' signature at tag_data+0x20");
		return 0;
	}
	inst_va = ui_r32(full + toff + 0x00u);
	scnr_h = ui_r32(full + toff + 0x04u);
	tcnt = ui_r32(full + toff + 0x0Cu);
	scnr_idx = (uint16_t)(scnr_h & 0xFFFFu);
	if (inst_va < OF_XBOX_TAG_BASE || tcnt == 0 || scnr_idx >= tcnt)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "invalid Xbox v5 tag header");
		return 0;
	}
	inst_off = toff + (inst_va - OF_XBOX_TAG_BASE);
	if (inst_off + tcnt * 32u > full_sz)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "tag instance table out of bounds");
		return 0;
	}
	dva = ui_r32(full + inst_off + (uint32_t)scnr_idx * 32u + 0x14u);
	if (dva < OF_XBOX_TAG_BASE)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "invalid scenario VA");
		return 0;
	}
	scnr_off = toff + (dva - OF_XBOX_TAG_BASE);
	if (scnr_off + sizeof(struct scenario) > full_sz)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "scenario tag out of bounds");
		return 0;
	}

	free(full);
	return 1;
}

int openforge_ui_builder_export_xbox_v5(char const *src_ui_path, char const *dst_ui_path, char *err_buf, size_t err_sz)
{
	uint8_t *src_raw = NULL, *full = NULL, *work = NULL, *comp = NULL;
	uint32_t src_sz = 0, full_sz = 0;
	uint32_t toff, tsz, work_cap, work_end;
	uint32_t inst_va, scnr_h, tcnt, inst_off, scnr_va, scnr_off;
	uint16_t scnr_idx;
	int i, extra_cnt = 0;
	uint32_t aligned_len, chk, comp_bound;
	z_stream z;
	int zrc, ok;

	ui_ensure_init();
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!src_ui_path || !dst_ui_path)
		return 0;

	if (!ui_read_file(src_ui_path, &src_raw, &src_sz))
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot read source ui.map: %s", src_ui_path);
		return 0;
	}
	if (!ui_inflate_xbox_body(src_raw, src_sz, &full, &full_sz, err_buf, err_sz))
	{
		free(src_raw);
		return 0;
	}
	free(src_raw);

	toff = ui_r32(full + 0x10u);
	tsz = ui_r32(full + 0x14u);
	work_cap = OPENFORGE_UIMAP_MAX_SIZE_BYTES;
	work = (uint8_t *)calloc(1, work_cap);
	if (!work)
	{
		free(full);
		if (err_buf) snprintf(err_buf, err_sz, "out of memory allocating 35 MB ui.map staging buffer");
		return 0;
	}
	memcpy(work, full, full_sz);
	work_end = OF_ALIGN_UP(full_sz, 4u);
	if (work_end < toff + tsz)
		work_end = OF_ALIGN_UP(toff + tsz, 4u);
	free(full);

	inst_va = ui_r32(work + toff + 0x00u);
	scnr_h = ui_r32(work + toff + 0x04u);
	tcnt = ui_r32(work + toff + 0x0Cu);
	scnr_idx = (uint16_t)(scnr_h & 0xFFFFu);
	inst_off = toff + (inst_va - OF_XBOX_TAG_BASE);
	scnr_va = ui_r32(work + inst_off + (uint32_t)scnr_idx * 32u + 0x14u);
	scnr_off = toff + (scnr_va - OF_XBOX_TAG_BASE);

	/* 1. Apply cutscene camera point edits */
	{
		int32_t cam_cnt = ui_rs32(work + scnr_off + (uint32_t)offsetof(struct scenario, cutscene_camera_points) + 0u);
		uint32_t cam_va = ui_r32(work + scnr_off + (uint32_t)offsetof(struct scenario, cutscene_camera_points) + 4u);
		if (cam_cnt > 0 && cam_va >= OF_XBOX_TAG_BASE)
		{
			uint32_t cfo = toff + (cam_va - OF_XBOX_TAG_BASE);
			int32_t ci;
			for (ci = 0; ci < cam_cnt && ci < OPENFORGE_UIMAP_MAX_CAMS; ci++)
			{
				struct openforge_ui_cam_edit const *ce = &s_ui.cams[ci];
				uint32_t co = cfo + (uint32_t)ci * 0x68u;
				if (!ce->overridden || co + 0x68u > work_cap)
					continue;
				ui_wf32(work + co + 0x28u, ce->pos[0]);
				ui_wf32(work + co + 0x2Cu, ce->pos[1]);
				ui_wf32(work + co + 0x30u, ce->pos[2]);
				ui_wf32(work + co + 0x34u, ce->rot[0]);
				ui_wf32(work + co + 0x38u, ce->rot[1]);
				ui_wf32(work + co + 0x3Cu, ce->rot[2]);
				ui_wf32(work + co + 0x40u, (ce->fov_deg > 10.0f ? ce->fov_deg : 70.0f) * (3.14159265f / 180.0f));
			}
		}
	}

	/* 2. Apply Halo Ring scenery transform + optional extra scenery instances (cloned at tag_data end) */
	for (i = 0; i < OPENFORGE_UIMAP_MAX_SCENERY; i++)
		if (s_ui.extra_scenery[i].active) extra_cnt++;
	{
		int32_t sc_cnt = ui_rs32(work + scnr_off + (uint32_t)offsetof(struct scenario, scenery) + 0u);
		uint32_t sc_va = ui_r32(work + scnr_off + (uint32_t)offsetof(struct scenario, scenery) + 4u);
		if (sc_cnt > 0 && sc_va >= OF_XBOX_TAG_BASE)
		{
			uint32_t sfo = toff + (sc_va - OF_XBOX_TAG_BASE);
			if (s_ui.ring_override && sfo + 0x48u <= work_cap)
			{
				ui_wf32(work + sfo + 0x08u, s_ui.ring_pos[0]);
				ui_wf32(work + sfo + 0x0Cu, s_ui.ring_pos[1]);
				ui_wf32(work + sfo + 0x10u, s_ui.ring_pos[2]);
				ui_wf32(work + sfo + 0x14u, s_ui.ring_rot[0]);
				ui_wf32(work + sfo + 0x18u, s_ui.ring_rot[1]);
				ui_wf32(work + sfo + 0x1Cu, s_ui.ring_rot[2]);
			}
			if (extra_cnt > 0)
			{
				uint32_t new_cnt = (uint32_t)sc_cnt + (uint32_t)extra_cnt;
				uint32_t arr_sz = new_cnt * 0x48u;
				if (work_end + arr_sz + 512u <= work_cap)
				{
					uint32_t new_off = work_end;
					int w = 0;
					memcpy(work + new_off, work + sfo, (size_t)sc_cnt * 0x48u);
					for (i = 0; i < OPENFORGE_UIMAP_MAX_SCENERY; i++)
					{
						if (!s_ui.extra_scenery[i].active)
							continue;
						{
							uint32_t eo = new_off + (uint32_t)(sc_cnt + w) * 0x48u;
							memcpy(work + eo, work + sfo, 0x48u);
							ui_w16(work + eo + 0x02u, 0xFFFFu); /* no unique name_index */
							ui_wf32(work + eo + 0x08u, s_ui.extra_scenery[i].pos[0]);
							ui_wf32(work + eo + 0x0Cu, s_ui.extra_scenery[i].pos[1]);
							ui_wf32(work + eo + 0x10u, s_ui.extra_scenery[i].pos[2]);
							ui_wf32(work + eo + 0x14u, s_ui.extra_scenery[i].rot[0]);
							ui_wf32(work + eo + 0x18u, s_ui.extra_scenery[i].rot[1]);
							ui_wf32(work + eo + 0x1Cu, s_ui.extra_scenery[i].rot[2]);
							w++;
						}
					}
					ui_w32(work + scnr_off + (uint32_t)offsetof(struct scenario, scenery) + 0u, new_cnt);
					ui_w32(work + scnr_off + (uint32_t)offsetof(struct scenario, scenery) + 4u, OF_XBOX_TAG_BASE + (new_off - toff));
					work_end = OF_ALIGN_UP(work_end + arr_sz, 4u);
				}
			}
		}
	}

	/* 3. Apply sky fog / atmosphere overrides */
	if (s_ui.sky_override)
	{
		for (i = 0; (uint32_t)i < tcnt; i++)
		{
			uint32_t io = inst_off + (uint32_t)i * 32u;
			if (ui_r32(work + io) == 'sky ')
			{
				uint32_t sva = ui_r32(work + io + 0x14u);
				if (sva >= OF_XBOX_TAG_BASE)
				{
					uint32_t sfo = toff + (sva - OF_XBOX_TAG_BASE);
					if (sfo + sizeof(struct sky) <= work_cap)
					{
						uint32_t out_off = sfo + (uint32_t)offsetof(struct sky, outdoor_fog);
						uint32_t in_off = sfo + (uint32_t)offsetof(struct sky, indoor_fog);
						ui_wf32(work + out_off + 0x00u, s_ui.fog_color[0]);
						ui_wf32(work + out_off + 0x04u, s_ui.fog_color[1]);
						ui_wf32(work + out_off + 0x08u, s_ui.fog_color[2]);
						ui_wf32(work + out_off + 0x14u, s_ui.fog_density);
						ui_wf32(work + out_off + 0x18u, s_ui.fog_start);
						ui_wf32(work + out_off + 0x1Cu, s_ui.fog_opaque);

						ui_wf32(work + in_off + 0x00u, s_ui.indoor_fog_color[0]);
						ui_wf32(work + in_off + 0x04u, s_ui.indoor_fog_color[1]);
						ui_wf32(work + in_off + 0x08u, s_ui.indoor_fog_color[2]);
						ui_wf32(work + in_off + 0x14u, s_ui.indoor_fog_density);
					}
				}
			}
		}
	}

	/* 4. Apply title music lsnd gain / mute override */
	if (s_ui.music_override)
	{
		float eff_gain = s_ui.music_muted ? 0.0f : s_ui.music_gain;
		for (i = 0; (uint32_t)i < tcnt; i++)
		{
			uint32_t io = inst_off + (uint32_t)i * 32u;
			if (ui_r32(work + io) == 'lsnd')
			{
				uint32_t nva = ui_r32(work + io + 0x10u);
				uint32_t lva = ui_r32(work + io + 0x14u);
				if (nva >= OF_XBOX_TAG_BASE && lva >= OF_XBOX_TAG_BASE)
				{
					uint32_t noff = toff + (nva - OF_XBOX_TAG_BASE);
					uint32_t lfo = toff + (lva - OF_XBOX_TAG_BASE);
					if (noff < work_cap && strstr((char const *)(work + noff), "title1") != NULL &&
						lfo + sizeof(struct looping_sound_definition) <= work_cap)
					{
						int32_t tcnt_l = ui_rs32(work + lfo + (uint32_t)offsetof(struct looping_sound_definition, tracks) + 0u);
						uint32_t tva_l = ui_r32(work + lfo + (uint32_t)offsetof(struct looping_sound_definition, tracks) + 4u);
						if (tcnt_l > 0 && tva_l >= OF_XBOX_TAG_BASE)
						{
							uint32_t tfo = toff + (tva_l - OF_XBOX_TAG_BASE);
							if (tfo + sizeof(struct looping_sound_track) <= work_cap)
								ui_wf32(work + tfo + (uint32_t)offsetof(struct looping_sound_track, gain), eff_gain);
						}
					}
				}
			}
		}
	}

	/* Finalize 512-byte sector-aligned inflated size & header (preserving build string & zero FLG1) */
	aligned_len = OF_ALIGN_UP(work_end, 512u);
	if (aligned_len > OPENFORGE_UIMAP_MAX_SIZE_BYTES || aligned_len <= toff)
	{
		free(work);
		if (err_buf) snprintf(err_buf, err_sz, "ui.map inflated size %lu exceeds 35 MB Xbox UI limit",
			(unsigned long)aligned_len);
		return 0;
	}
	s_ui.last_inflated_bytes = aligned_len;
	tsz = aligned_len - toff;

	ui_w32(work + 0x00u, 'head');
	ui_w32(work + 0x04u, 5u);
	ui_w32(work + 0x08u, aligned_len);
	ui_w32(work + 0x10u, toff);
	ui_w32(work + 0x14u, tsz);
	ui_w16(work + 0x60u, 2u); /* _scenario_type_main_menu */
	ui_w32(work + 0x1FCu, 0u); /* zero FLG1 */
	ui_w32(work + 0x7FCu, 'foot');

	chk = 0xFFFFFFFFUL;
	chk = ui_crc32_update(chk, work + toff, tsz);
	ui_w32(work + 0x64u, chk);

	/* Compress inflated body [0x800 .. aligned_len) using source/memory/zlib deflate */
	comp_bound = aligned_len + (aligned_len >> 9) + 256u;
	comp = (uint8_t *)malloc(OF_HEADER_BYTES + comp_bound);
	if (!comp)
	{
		free(work);
		if (err_buf) snprintf(err_buf, err_sz, "out of memory allocating zlib output buffer");
		return 0;
	}
	memcpy(comp, work, OF_HEADER_BYTES);

	memset(&z, 0, sizeof(z));
	if (deflateInit(&z, Z_DEFAULT_COMPRESSION) != Z_OK)
	{
		free(comp); free(work);
		if (err_buf) snprintf(err_buf, err_sz, "zlib deflateInit failed");
		return 0;
	}
	z.next_in = (Bytef *)(work + OF_HEADER_BYTES);
	z.avail_in = (uInt)(aligned_len - OF_HEADER_BYTES);
	z.next_out = (Bytef *)(comp + OF_HEADER_BYTES);
	z.avail_out = (uInt)comp_bound;
	zrc = deflate(&z, Z_FINISH);
	{
		uint32_t total_disk = OF_HEADER_BYTES + (uint32_t)z.total_out;
		deflateEnd(&z);
		free(work);
		if (zrc != Z_STREAM_END)
		{
			free(comp);
			if (err_buf) snprintf(err_buf, err_sz, "zlib deflate failed (zrc=%d)", zrc);
			return 0;
		}
		ok = ui_write_file_atomic(dst_ui_path, comp, total_disk, err_buf, err_sz);
		free(comp);
	}
	if (!ok)
		return 0;
	return openforge_ui_builder_validate_xbox_v5(dst_ui_path, err_buf, err_sz);
}

int openforge_ui_builder_has_stock_backup(char const *maps_dir_opt)
{
	char dir[512], bak_path[540];
	FILE *f;
	ui_resolve_maps_dir(maps_dir_opt, dir, sizeof(dir));
	snprintf(bak_path, sizeof(bak_path), "%s\\ui.map.stock.bak", dir);
	f = fopen(bak_path, "rb");
	if (!f) return 0;
	fclose(f);
	return 1;
}

int openforge_ui_builder_apply_to_maps_dir(char const *maps_dir_opt, char *err_buf, size_t err_sz)
{
	char dir[512], ui_path[540], bak_path[540];
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	ui_resolve_maps_dir(maps_dir_opt, dir, sizeof(dir));
	snprintf(ui_path, sizeof(ui_path), "%s\\ui.map", dir);
	snprintf(bak_path, sizeof(bak_path), "%s\\ui.map.stock.bak", dir);

	/* CRITICAL: Create ui.map.stock.bak ONLY if it does NOT already exist! */
	if (!openforge_ui_builder_has_stock_backup(dir))
	{
		uint8_t *orig_bytes = NULL;
		uint32_t orig_sz = 0;
		if (!openforge_ui_builder_validate_xbox_v5(ui_path, err_buf, err_sz))
			return 0;
		if (!ui_read_file(ui_path, &orig_bytes, &orig_sz))
		{
			if (err_buf) snprintf(err_buf, err_sz, "cannot read %s to create stock backup", ui_path);
			return 0;
		}
		if (!ui_write_file_atomic(bak_path, orig_bytes, orig_sz, err_buf, err_sz))
		{
			free(orig_bytes);
			return 0;
		}
		free(orig_bytes);
	}
	return openforge_ui_builder_export_xbox_v5(bak_path, ui_path, err_buf, err_sz);
}

int openforge_ui_builder_restore_stock(char const *maps_dir_opt, char *err_buf, size_t err_sz)
{
	char dir[512], ui_path[540], bak_path[540];
	uint8_t *bak_bytes = NULL;
	uint32_t bak_sz = 0;
	int ok;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	ui_resolve_maps_dir(maps_dir_opt, dir, sizeof(dir));
	snprintf(ui_path, sizeof(ui_path), "%s\\ui.map", dir);
	snprintf(bak_path, sizeof(bak_path), "%s\\ui.map.stock.bak", dir);

	if (!openforge_ui_builder_validate_xbox_v5(bak_path, err_buf, err_sz))
		return 0;
	if (!ui_read_file(bak_path, &bak_bytes, &bak_sz))
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot read %s", bak_path);
		return 0;
	}
	ok = ui_write_file_atomic(ui_path, bak_bytes, bak_sz, err_buf, err_sz);
	free(bak_bytes);
	return ok;
}

int openforge_ui_builder_export_mod(char const *mod_name_opt, char *err_buf, size_t err_sz)
{
	char const *mod_name = (mod_name_opt && mod_name_opt[0]) ? mod_name_opt : "OpenForge_CustomUI";
	char maps_dir[512], src_ui[540], bak_ui[540];
	char exp_dir[540], exp_ui[540], mod_dir[540], toml_path[540], scene_path[540];
	FILE *f;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	ui_ensure_init();
	ui_resolve_maps_dir(NULL, maps_dir, sizeof(maps_dir));
	snprintf(bak_ui, sizeof(bak_ui), "%s\\ui.map.stock.bak", maps_dir);
	snprintf(src_ui, sizeof(src_ui), "%s\\ui.map", maps_dir);
	if (openforge_ui_builder_has_stock_backup(maps_dir))
		snprintf(src_ui, sizeof(src_ui), "%s", bak_ui);

	CreateDirectoryA("OpenForge_data", NULL);
	CreateDirectoryA("OpenForge_data\\exports", NULL);
	CreateDirectoryA("OpenForge_data\\exports\\ui", NULL);
	snprintf(exp_dir, sizeof(exp_dir), "OpenForge_data\\exports\\ui\\%s", mod_name);
	CreateDirectoryA(exp_dir, NULL);
	snprintf(exp_ui, sizeof(exp_ui), "%s\\ui.map", exp_dir);

	if (!openforge_ui_builder_export_xbox_v5(src_ui, exp_ui, err_buf, err_sz))
		return 0;

	CreateDirectoryA("mods", NULL);
	snprintf(mod_dir, sizeof(mod_dir), "mods\\%s", mod_name);
	CreateDirectoryA(mod_dir, NULL);

	snprintf(toml_path, sizeof(toml_path), "%s\\mod.toml", mod_dir);
	f = fopen(toml_path, "wb");
	if (!f)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot write %s", toml_path);
		return 0;
	}
	fprintf(f,
		"name = \"%s\"\n"
		"author = \"OpenForge Studio\"\n"
		"version = \"%s\"\n"
		"description = \"Non-destructive custom ui.map backdrop (%s)\"\n",
		mod_name, OPENFORGE_VERSION_STRING, s_preset_names[s_ui.preset % OF_UI_PRESET_COUNT]);
	fclose(f);

	snprintf(scene_path, sizeof(scene_path), "%s\\openforge_ui_scene.txt", mod_dir);
	f = fopen(scene_path, "wb");
	if (f)
	{
		fprintf(f, "preset=%s\nsky_override=%d\nfog_rgb=%.3f,%.3f,%.3f\nfog_density=%.3f\nring_pos=%.3f,%.3f,%.3f\nmusic_gain=%.3f\nexported_ui=%s\n",
			s_preset_names[s_ui.preset % OF_UI_PRESET_COUNT],
			s_ui.sky_override,
			s_ui.fog_color[0], s_ui.fog_color[1], s_ui.fog_color[2], s_ui.fog_density,
			s_ui.ring_pos[0], s_ui.ring_pos[1], s_ui.ring_pos[2],
			s_ui.music_muted ? 0.0f : s_ui.music_gain,
			exp_ui);
		fclose(f);
	}
	return 1;
}
