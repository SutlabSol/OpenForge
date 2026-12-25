/*
 * OpenForge Standalone Studio ("OpenForge.exe")
 * Runtime Tag Catalog, Cached Tag Folder System (OpenForge/cached_tags/),
 * Dynamic Runtime Tag Table Expansion, Multiplayer Asset Guard, Custom Tag Extraction,
 * Standalone Map Baking, Dynamic Network Version & 343 Guilty Spark Hardware Model Renderer.
 * Strictly modular inside FORGE CODE/ with zero modifications to source/ or port/.
 */

#include "cseries.h"
#include "cseries/errors.h"
#include "halo_port_limits.h" /* HALO_PORT_NETWORK_VERSION: OpenCE's protocol for standard sessions */
#include "game/game.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "units/units.h"
#include "units/unit_definitions.h"
#include "units/vehicle_datum.h"
#include "physics/collisions.h"
#include "models/models.h"
#include "models/model_definitions.h"
#include "models/model_animation_definitions.h"
#include "effects/effect_definitions.h"
#include "physics/physics_definitions.h"
#include "items/weapon_definitions.h"
#include "items/projectile_definitions.h"
#include "math/real_math.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "game/players.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "rasterizer/rasterizer_models.h"
#include "rasterizer/rasterizer_swizzle.h"
#include "render/render.h"
#include "render/render_cameras_internal.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "sound/sound_definitions.h"
#include "tag_files/tag_groups.h"
#include "tag_files/tag_files.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "cache/cache_files.h"
#include "custom_edition_cache.h"
#include "mcc_cache.h"
#include "mcc_maps.h"
#include "mcc_package.h"
#include "tag_schema.h"

extern char const *mcc_cache_level_name(void);
extern void custom_edition_injected_models_dispose(void);
/* openforge: social creator removed */
#include <xtl.h>
#include "rasterizer/xbox/rasterizer_xbox.h"
#include "rasterizer/xbox/rasterizer_xbox_pixel_shader.h"
#include "zlib_prefixed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "openforge_engine.h"
#include "openforge_map_settings.h"
#include "openforge_volumes.h"
#include "openforge_sections.h"
#include "openforge_env_studio.h"
#include "openforge_mission.h"
#include "openforge_ai_routes.h"
#include "openforge_events.h"
#include "openforge_faberlive.h"
#include "openforge_packs.h"
#include "openforge_mcc_hud_fix.h"
#include "openforge_mcc_bitm.h"
#include "openforge_blam_loader.h"
#include "openforge_baker.h"
#include "openforge_tag_gc.h"
#include <math.h>

#undef fopen
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef remove
#undef malloc
#undef calloc
#undef free
#undef realloc

#ifdef _WIN32
__declspec(dllimport) BOOL __stdcall FindClose(HANDLE);
#endif
extern unsigned long system_milliseconds(void);
extern void rasterizer_set_frustum_z(real z_near, real z_far);
extern void WINAPI D3DDevice_GetViewport(D3DVIEWPORT8 *viewport);
extern void *cache_files_tag_instances(long *count);
extern void cache_files_set_tag_instances(void *instances, long count);
extern void progress_bar_begin(boolean skip_frame_capture);
extern void progress_bar_display(real progress);
extern void progress_bar_end(void);
extern void progress_bar_eachframe(void);
extern void shell_idle(void);
extern void sound_render(void);
extern void main_present_frame(void);
extern long halo_screen_width(void);
extern void platform_translate_path(const char *xbox_path, char *host_path, unsigned long host_path_size);
extern char *main_get_multiplayer_map_name(void);

void *forge_host_fopen(char const *path, char const *mode)
{
	char norm[1024];
	char host_path[1024];
	char d_xbox[1024];
	size_t i;
	FILE *f;

	if (!path || !path[0] || !mode)
		return NULL;

	for (i = 0; path[i] && i + 1 < sizeof(norm); i++)
		norm[i] = (path[i] == '\\') ? '/' : path[i];
	norm[i] = '\0';

	if ((norm[0] == 'd' || norm[0] == 'D' ||
		 norm[0] == 'h' || norm[0] == 'H' ||
		 norm[0] == 'z' || norm[0] == 'Z' ||
		 norm[0] == 't' || norm[0] == 'T' ||
		 norm[0] == 'u' || norm[0] == 'U') &&
		norm[1] == ':' && norm[2] == '/')
	{
		platform_translate_path(path, host_path, sizeof(host_path));
		return fopen(host_path, mode);
	}

	if (norm[0] == '/' ||
		(((norm[0] >= 'A' && norm[0] <= 'Z') || (norm[0] >= 'a' && norm[0] <= 'z')) && norm[1] == ':'))
	{
		return fopen(norm, mode);
	}

	snprintf(d_xbox, sizeof(d_xbox), "d:\\%s", norm);
	platform_translate_path(d_xbox, host_path, sizeof(host_path));
	f = fopen(host_path, mode);
	if (f)
		return f;

	f = fopen(norm, mode);
	if (f)
		return f;

	/* Backwards-compatible fallback to legacy OpenForge_data/ folder when reading */
	if (mode[0] == 'r' && strncmp(norm, "OpenForge/", 10) == 0)
	{
		snprintf(d_xbox, sizeof(d_xbox), "d:\\OpenForge_data\\%s", norm + 10);
		platform_translate_path(d_xbox, host_path, sizeof(host_path));
		f = fopen(host_path, mode);
		if (f)
			return f;
		snprintf(d_xbox, sizeof(d_xbox), "OpenForge_data/%s", norm + 10);
		return fopen(d_xbox, mode);
	}
	return NULL;
}

int forge_host_remove(char const *path)
{
	char norm[1024];
	char host_path[1024];
	char d_xbox[1024];
	size_t i;

	if (!path || !path[0])
		return -1;

	for (i = 0; path[i] && i + 1 < sizeof(norm); i++)
		norm[i] = (path[i] == '\\') ? '/' : path[i];
	norm[i] = '\0';

	if ((norm[0] == 'd' || norm[0] == 'D' ||
		 norm[0] == 'h' || norm[0] == 'H' ||
		 norm[0] == 'z' || norm[0] == 'Z' ||
		 norm[0] == 't' || norm[0] == 'T' ||
		 norm[0] == 'u' || norm[0] == 'U') &&
		norm[1] == ':' && norm[2] == '/')
	{
		platform_translate_path(path, host_path, sizeof(host_path));
		return remove(host_path);
	}

	if (norm[0] == '/' ||
		(((norm[0] >= 'A' && norm[0] <= 'Z') || (norm[0] >= 'a' && norm[0] <= 'z')) && norm[1] == ':'))
	{
		return remove(norm);
	}

	snprintf(d_xbox, sizeof(d_xbox), "d:\\%s", norm);
	platform_translate_path(d_xbox, host_path, sizeof(host_path));
	if (remove(host_path) == 0)
		return 0;

	return remove(norm);
}

char const *forge_get_active_map_name(void)
{
	static char s_active_map[256];
	struct scenario *scen = global_scenario_try_and_get();
	char const *ce_loaded;
	char const *loaded_leaf;
	char const *mp_map;
	char const *sp_map;

	if (!scen || scen->type == 2 /* _scenario_type_main_menu */)
		return "levels\\ui\\ui";

	ce_loaded = custom_edition_cache_loaded_path();
	if (ce_loaded && ce_loaded[0])
	{
		char const *slash = strrchr(ce_loaded, '\\');
		char const *slash2 = strrchr(ce_loaded, '/');
		char const *stem;
		char clean_stem[128];
		char *dot;
		if (slash2 && (!slash || slash2 > slash))
			slash = slash2;
		stem = slash ? (slash + 1) : ce_loaded;
		snprintf(clean_stem, sizeof(clean_stem), "%s", stem);
		dot = strrchr(clean_stem, '.');
		if (dot && _stricmp(dot, ".map") == 0)
			*dot = '\0';
		if (clean_stem[0])
		{
			snprintf(s_active_map, sizeof(s_active_map), "custom_maps\\%s", clean_stem);
			return s_active_map;
		}
	}

	/* (an MCC map's level: its own name, mcc_maps\<package>\<name>) */
	if (mcc_cache_level_name())
	{
		snprintf(s_active_map, sizeof(s_active_map), "%s", mcc_cache_level_name());
		return s_active_map;
	}

	loaded_leaf = cache_file_loaded_map_name();
	mp_map = main_get_multiplayer_map_name();
	sp_map = main_get_map_name();

	if (loaded_leaf && loaded_leaf[0] && _stricmp(loaded_leaf, "ui") != 0)
	{
		if (mp_map && mp_map[0])
		{
			char const *ms = strrchr(mp_map, '\\');
			char const *ms2 = strrchr(mp_map, '/');
			char const *mleaf;
			if (ms2 && (!ms || ms2 > ms))
				ms = ms2;
			mleaf = ms ? (ms + 1) : mp_map;
			if (_stricmp(mleaf, loaded_leaf) == 0)
				return mp_map;
		}
		if (sp_map && sp_map[0])
		{
			char const *ss = strrchr(sp_map, '\\');
			char const *ss2 = strrchr(sp_map, '/');
			char const *sleaf;
			if (ss2 && (!ss || ss2 > ss))
				ss = ss2;
			sleaf = ss ? (ss + 1) : sp_map;
			if (_stricmp(sleaf, loaded_leaf) == 0)
				return sp_map;
		}
		return loaded_leaf;
	}

	if (scen->type == 1 /* _scenario_type_multiplayer */ && mp_map && mp_map[0])
		return mp_map;

	return (sp_map && sp_map[0]) ? sp_map : "levels\\ui\\ui";
}

#define fopen(p, m) ((FILE *)forge_host_fopen((p), (m)))
#define remove(p) forge_host_remove((p))
extern long bitmap_format_to_d3d_format(short format, word flags);
extern long bitmap_format_to_d3d_linear_format(short format, word flags);
extern void models_fix_transparent_part_links(void);
extern boolean custom_edition_cache_tags_loaded(void);
/* the default palette's tags: a tag pack (port/assets/tag_packs), read a tag
at a time (tag_import.h) */
#define FORGE_PACK "openforge_stock"
struct tag_import_donor;
extern struct tag_import_donor *tag_import_pack_open(char const *pack, char const *map);
extern void tag_import_pack_close(struct tag_import_donor *donor);
extern unsigned char *tag_import_pack_tags(struct tag_import_donor *donor, unsigned long *size);
extern long tag_import_pack_read(struct tag_import_donor *donor, long offset, long size, void *buffer);
extern long tag_import_tag_count(struct tag_import_donor *donor);
extern long tag_import_tag_group(struct tag_import_donor *donor, long absolute);
extern char const *tag_import_tag_name(struct tag_import_donor *donor, long absolute);
extern void *tag_import_tag_data(struct tag_import_donor *donor, long absolute, unsigned long bytes);
extern int tag_pack_ready(char const *name);
extern void tag_pack_request(char const *name);
extern unsigned long tag_pack_content(char const *name);
extern long port_tag_packs_find(const char *name);
extern long port_tag_packs_map_count(long pack);
extern const char *port_tag_packs_map(long pack, long index);
static struct tag_import_donor *s_forge_pack_donor;
static int s_forge_pack_donor_map = -1;
static struct tag_import_donor *s_stock_idx_donor;
static char s_stock_idx_donor_path[512];

static void forge_pack_donor_close(void)
{
	if (s_forge_pack_donor)
		tag_import_pack_close(s_forge_pack_donor);
	s_forge_pack_donor = NULL;
	s_forge_pack_donor_map = -1;
	if (s_stock_idx_donor)
		tag_import_pack_close(s_stock_idx_donor);
	s_stock_idx_donor = NULL;
	s_stock_idx_donor_path[0] = '\0';
}

extern long port_tag_profiles_baked_build(const long *profiles, const long *tags, long count, const char *archive);
extern long port_tag_profiles_baked_build_local(const long *profiles, const long *tags, long count, const char *archive);
extern int port_tag_profiles_tag_mcc_own(long profile, long tag);
extern const char *port_tag_profiles_folder(long profile);
extern unsigned long port_tag_profiles_tag_size(long profile, long tag);
extern unsigned long port_tag_profiles_tag_signature(long profile, long tag);
extern int port_tag_profiles_baked_unpack(const char *archive, const char *id);
extern int port_tag_profiles_baked_present(const char *id);
extern long port_tag_profiles_baked_open(const char *id);
extern void port_tag_profiles_baked_scratch_path(char *path, unsigned long size);
extern long port_tag_profiles_tag_find(long profile, unsigned long group, const char *name);
extern long port_tag_profiles_scan(void);
extern long port_tag_profiles_count(void);
extern long port_tag_profiles_find(const char *folder);
extern long port_tag_profiles_tag_count(long profile);
extern unsigned long port_tag_profiles_tag_group(long profile, long tag);
extern const char *port_tag_profiles_tag_name(long profile, long tag);
extern int port_tag_profiles_tag_enabled(long profile, long tag);
extern const char *port_tag_profiles_tag_option(long profile, long tag, const char *key);
extern void halo_custom_edition_texels_channels(void const *address, unsigned char order);
extern boolean orig_mod_sounds_read(struct sound_permutation const *permutation, void *buffer);
extern void orig_render_model(
	long model_index,
	real level_of_detail_pixels,
	struct real_matrix4x3 const *node_matrices,
	char const *region_permutation_indices,
	union real_rgb_color const *change_colors,
	real const *function_values,
	struct render_lighting const *lighting,
	union real_point3d const *centroid,
	real radius,
	struct render_model_effect const *model_effect,
	long unique_identifier,
	short forced_shader_permutation_index,
	unsigned long flags);

struct forge_progress_bar_mode_mirror
{
	long state;
	boolean capture_frame;
	unsigned char padding0[3];
	IDirect3DTexture8 *texture0;
	IDirect3DTexture8 *texture1;
	boolean active;
	unsigned char padding1[3];
};
extern struct forge_progress_bar_mode_mirror progress_bar_mode;
extern real last_t;
extern int config_boolean(char const *name);
extern boolean progress_bar_is_active(void);

static int s_forge_loading_active = 0;
static float s_forge_loading_map_base = 0.0f;
static float s_forge_loading_map_span = 0.0f;
static unsigned long s_forge_loading_last_ms = 0;

static int s_of_loading_active = 0;
static int s_of_loading_drawing = 0;
static unsigned long s_of_loading_last_ms = 0;
static char s_of_loading_status[160] = "";

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);

void openforge_loading_screen_update_status(float progress, char const *status_text)
{
	unsigned long now_ms;
	struct rasterizer_frame_begin_parameters frame_parameters;
	struct rasterizer_window_begin_parameters window_parameters;
	int pct;

	if (!s_of_loading_active || s_of_loading_drawing || !global_d3d_device)
		return;
	if (progress < 0.001f)
		progress = 0.001f;
	if (progress > 1.0f)
		progress = 1.0f;

	if (status_text)
		snprintf(s_of_loading_status, sizeof(s_of_loading_status), "%s", status_text);

	now_ms = system_milliseconds();
	if (s_of_loading_last_ms != 0 && (now_ms - s_of_loading_last_ms) < 40u && progress < 0.999f)
		return;

	s_of_loading_drawing = 1;
	shell_idle();
	sound_render();

	memset(&frame_parameters, 0, sizeof(frame_parameters));
	rasterizer_frame_begin(&frame_parameters);
	rasterizer_windows_begin();

	memset(&window_parameters, 0, sizeof(window_parameters));
	window_parameters.camera.position.x = 0.0f;
	window_parameters.camera.position.y = 0.0f;
	window_parameters.camera.position.z = 0.0f;
	window_parameters.camera.forward.i = 0.0f;
	window_parameters.camera.forward.j = 0.0f;
	window_parameters.camera.forward.k = 1.0f;
	window_parameters.camera.up.i = 0.0f;
	window_parameters.camera.up.j = 1.0f;
	window_parameters.camera.up.k = 0.0f;
	window_parameters.camera.mirrored = FALSE;
	window_parameters.camera.vertical_field_of_view = 1.1f;
	window_parameters.camera.viewport_bounds.x0 = 0;
	window_parameters.camera.viewport_bounds.y0 = 0;
	window_parameters.camera.viewport_bounds.x1 = (short)halo_screen_width();
	window_parameters.camera.viewport_bounds.y1 = 480;
	window_parameters.camera.window_bounds = window_parameters.camera.viewport_bounds;
	window_parameters.camera.z_near = 0.01f;
	window_parameters.camera.z_far = 1.0f;
	render_camera_build_frustum(&window_parameters.camera, NULL, &window_parameters.frustum, TRUE);
	window_parameters.rasterizer_target = 0;

	rasterizer_window_begin(&window_parameters);
	progress_bar_display(progress);

	/* Crisp bottom-center OpenForge % progress bar overlay so imports never look frozen */
	pct = (int)(progress * 100.0f + 0.5f);
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	{
		short sw = (short)halo_screen_width();
		short bw = 400;
		short bx0 = (short)((sw - bw) / 2);
		short by0 = 388;
		short bh = 62;
		short bar_x0 = (short)(bx0 + 18);
		short bar_x1 = (short)(bx0 + bw - 18);
		short bar_y0 = (short)(by0 + 34);
		short bar_y1 = (short)(by0 + 48);
		short fill_w = (short)(((int)(bar_x1 - bar_x0) * pct) / 100);
		char label[192];

		if (s_of_loading_status[0])
			snprintf(label, sizeof(label), "%s  (%d%%)", s_of_loading_status, pct);
		else
			snprintf(label, sizeof(label), "LOADING...  %d%%", pct);

		openforge_ui_draw_panel_box(bx0, by0, bw, bh);
		openforge_ui_draw_str_box(0, NONE, (short)(bx0 + 12), (short)(by0 + 10),
			(short)(bx0 + bw - 12), (short)(by0 + 30), 2, label, 0xFFE6F4FFu);
		openforge_ui_draw_rect(bar_x0, bar_y0, bar_x1, bar_y1, 0xC008182Eu);
		if (fill_w > 0)
			openforge_ui_draw_rect(bar_x0, bar_y0, (short)(bar_x0 + fill_w), bar_y1, 0xFF2896FFu);
	}

	rasterizer_window_end();
	rasterizer_windows_end();
	rasterizer_frame_end();
	main_present_frame();

	s_of_loading_last_ms = system_milliseconds();
	s_of_loading_drawing = 0;
}

void openforge_loading_screen_update(float progress)
{
	openforge_loading_screen_update_status(progress, NULL);
}

void openforge_loading_screen_begin(void)
{
	if (!global_d3d_device || config_boolean("debug.null_renderer") ||
		progress_bar_is_active() || s_of_loading_active)
		return;

	s_of_loading_active = 1;
	s_of_loading_drawing = 0;
	s_of_loading_last_ms = 0;
	s_of_loading_status[0] = '\0';
	progress_bar_eachframe();
	progress_bar_begin(FALSE);
	openforge_loading_screen_update_status(0.001f, NULL);
}

void openforge_loading_screen_end(void)
{
	if (!s_of_loading_active)
		return;

	s_of_loading_last_ms = 0;
	openforge_loading_screen_update_status(1.0f, NULL);
	s_of_loading_status[0] = '\0';
	progress_bar_end();
	progress_bar_eachframe();
	s_of_loading_active = 0;
	s_of_loading_drawing = 0;
}

static void forge_xbox_loading_screen_render_frame(float progress)
{
	struct rasterizer_frame_begin_parameters frame_parameters;
	struct rasterizer_window_begin_parameters window_parameters;

	if (!global_d3d_device)
		return;
	if (progress < 0.001f)
		progress = 0.001f;
	if (progress > 1.0f)
		progress = 1.0f;

	shell_idle();
	sound_render();

	memset(&frame_parameters, 0, sizeof(frame_parameters));
	rasterizer_frame_begin(&frame_parameters);
	rasterizer_windows_begin();

	memset(&window_parameters, 0, sizeof(window_parameters));
	window_parameters.camera.position.x = 0.0f;
	window_parameters.camera.position.y = 0.0f;
	window_parameters.camera.position.z = 0.0f;
	window_parameters.camera.forward.i = 0.0f;
	window_parameters.camera.forward.j = 0.0f;
	window_parameters.camera.forward.k = 1.0f;
	window_parameters.camera.up.i = 0.0f;
	window_parameters.camera.up.j = 1.0f;
	window_parameters.camera.up.k = 0.0f;
	window_parameters.camera.mirrored = FALSE;
	window_parameters.camera.vertical_field_of_view = 1.1f;
	window_parameters.camera.viewport_bounds.x0 = 0;
	window_parameters.camera.viewport_bounds.y0 = 0;
	window_parameters.camera.viewport_bounds.x1 = (short)halo_screen_width();
	window_parameters.camera.viewport_bounds.y1 = 480;
	window_parameters.camera.window_bounds = window_parameters.camera.viewport_bounds;
	window_parameters.camera.z_near = 0.01f;
	window_parameters.camera.z_far = 1.0f;
	render_camera_build_frustum(&window_parameters.camera, NULL, &window_parameters.frustum, TRUE);
	window_parameters.rasterizer_target = 0;

	rasterizer_window_begin(&window_parameters);
	progress_bar_display(progress);
	rasterizer_window_end();
	rasterizer_windows_end();
	rasterizer_frame_end();
	main_present_frame();
	s_forge_loading_last_ms = system_milliseconds();
}

struct forge_cache_file_tag_instance
{
	long group_tag;
	long parent_group_tags[2];
	long tag_index;
	char *name;
	void *base_address;
	unsigned long unused[2];
};

struct forge_runtime_state *g_forge_state;

struct forge_runtime_state *forge_runtime_state_get(void)
{
	if (!g_forge_state)
	{
		g_forge_state = (struct forge_runtime_state *)calloc(1, sizeof(*g_forge_state));
		if (!g_forge_state)
		{
			platform_log("Forge: out of memory for its state (%lu bytes)", (unsigned long)sizeof(*g_forge_state));
			abort();
		}
	}
	return g_forge_state;
}
int g_forge_session_enabled = 0;

long forge_get_network_version(void)
{
	return (long)openforge_get_network_version();
}

void forge_set_status(char const *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(g_forge.status_message, sizeof(g_forge.status_message), fmt, ap);
	va_end(ap);
	g_forge.status_message_until_ms = (uint32_t)system_milliseconds() + 6000u;
}

void forge_draw_screen_rect(short x0, short y0, short x1, short y1, uint32_t argb)
{
	if (!global_d3d_device || x1 <= x0 || y1 <= y0)
		return;

	_rasterizer_debug_immediate_begin_screenspace();
	IDirect3DDevice8_SetRenderState(global_d3d_device, D3DRS_ALPHABLENDENABLE, TRUE);
	IDirect3DDevice8_SetRenderState(global_d3d_device, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	IDirect3DDevice8_SetRenderState(global_d3d_device, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
	IDirect3DDevice8_SetRenderState(global_d3d_device, D3DRS_BLENDOP, D3DBLENDOP_ADD);
	pixel_shader.final_combiner_inputs_efg = 0x1400;
	rasterizer_set_pixel_shader(&pixel_shader);

	IDirect3DDevice8_Begin(global_d3d_device, D3DPT_TRIANGLEFAN);
	IDirect3DDevice8_SetVertexDataColor(global_d3d_device, 9, argb);
	IDirect3DDevice8_SetVertexData2s(global_d3d_device, 0, x0, y0);
	IDirect3DDevice8_SetVertexData2s(global_d3d_device, 0, x1, y0);
	IDirect3DDevice8_SetVertexData2s(global_d3d_device, 0, x1, y1);
	IDirect3DDevice8_SetVertexData2s(global_d3d_device, 0, x0, y1);
	IDirect3DDevice8_End(global_d3d_device);
	_rasterizer_debug_immediate_end_screenspace();
}

int forge_is_multiplayer_session(void)
{
	short conn = game_connection();
	return (conn == _game_connection_network_client || conn == _game_connection_network_server) ? 1 : 0;
}

static int is_allowed_forge_light_or_device_tag(uint32_t grp, char const *tag_path)
{
	static struct
	{
		uint32_t grp;
		char const *path;
	} const s_allowed[] = {
		/* Functioning Beam Emitters ('mach', animated emitter + beam effect + hum sound + light) */
		{ 'mach', "levels\\a30\\devices\\beam emitter\\beam emitter" },
		{ 'mach', "levels\\a30\\devices\\beam emitter\\beam emitter red" },
		/* 12 Light Fixtures ('lifi') with 3D fixture models, lens flares, and dynamic illumination */
		{ 'lifi', "levels\\a50\\devices\\light_ceiling\\bright_light_ceiling" },
		{ 'lifi', "levels\\a50\\devices\\light_ceiling\\light_ceiling" },
		{ 'lifi', "levels\\a50\\devices\\light_ceiling_large\\light_ceiling_large" },
		{ 'lifi', "levels\\a50\\devices\\light_ground\\light_ground" },
		{ 'lifi', "levels\\b30\\devices\\light fixtures\\light fixture ceiling1\\light fixture ceiling1" },
		{ 'lifi', "levels\\b30\\devices\\light fixtures\\light fixture floor1\\light fixture floor1" },
		{ 'lifi', "levels\\b30\\devices\\light fixtures\\light fixture wall1\\light fixture wall1" },
		{ 'lifi', "levels\\b40\\devices\\b40_spotlight\\b40_spotlight" },
		{ 'lifi', "levels\\c10\\devices\\ground_bright\\ground_bright" },
		{ 'lifi', "levels\\test\\carousel\\devices\\car_spotlight\\car_spotlight" },
		{ 'lifi', "levels\\test\\damnation\\devices\\dam_spotlight\\dam_spotlight" },
		{ 'lifi', "levels\\test\\damnation\\devices\\light_ceiling\\mp bright_light_ceiling" },
		/* 5 Dynamic Point Light Scenery tags ('scen') with 3D meshes and colored dynamic lights */
		{ 'scen', "levels\\c10\\scenery\\cyan point light\\light cyan dynamic" },
		{ 'scen', "levels\\c10\\scenery\\green point light\\light green dynamic" },
		{ 'scen', "levels\\c10\\scenery\\orange point light\\light orange dynamic" },
		{ 'scen', "levels\\c10\\scenery\\red point light\\light red dynamic" },
		{ 'scen', "levels\\b40\\scenery\\b40_ctorch\\ctorch" }
	};
	size_t i;

	if (!tag_path || !tag_path[0])
		return 0;
	if ((grp == 0 || grp == 'mach') &&
		(strstr(tag_path, "door") != NULL || strstr(tag_path, "Door") != NULL || strstr(tag_path, "DOOR") != NULL))
	{
		if (strstr(tag_path, "doorblinker") == NULL && strstr(tag_path, "door_blast_collision") == NULL)
			return 1;
	}
	for (i = 0; i < sizeof(s_allowed) / sizeof(s_allowed[0]); i++)
	{
		if ((grp == 0 || grp == s_allowed[i].grp) &&
			_stricmp(tag_path, s_allowed[i].path) == 0)
		{
			return 1;
		}
	}
	return 0;
}

static int is_forge_door_tag(uint32_t grp, char const *tag_path)
{
	if (!tag_path || !tag_path[0])
		return 0;
	if ((grp == 0 || grp == 'mach') &&
		(strstr(tag_path, "door") != NULL || strstr(tag_path, "Door") != NULL || strstr(tag_path, "DOOR") != NULL))
	{
		if (strstr(tag_path, "doorblinker") == NULL && strstr(tag_path, "door_blast_collision") == NULL)
			return 1;
	}
	return 0;
}

static int is_forge_light_beacon_emitter_tag(uint32_t grp, char const *tag_path)
{
	char lower_buf[260];
	size_t i;

	if (!tag_path || !tag_path[0])
		return 0;
	if (is_forge_door_tag(grp, tag_path))
		return 0;
	if (grp == 'lifi')
		return 1;
	if (grp != 0 && grp != 'scen' && grp != 'mach')
		return 0;

	for (i = 0; tag_path[i] && i + 1 < sizeof(lower_buf); i++)
	{
		char ch = tag_path[i];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		lower_buf[i] = ch;
	}
	lower_buf[i] = '\0';

	if (strstr(lower_buf, "light") != NULL ||
		strstr(lower_buf, "spotlight") != NULL ||
		strstr(lower_buf, "beacon") != NULL ||
		strstr(lower_buf, "emitter") != NULL ||
		strstr(lower_buf, "ctorch") != NULL ||
		strstr(lower_buf, "torch") != NULL)
	{
		return 1;
	}
	return 0;
}

/* a scenery that is a teleporter's: one placed sends or receives (openforge_3d_mode.c's forge_tele_*).
The stock one is scenery\teleporter_base\teleporter_base; its shield is an effect, left out */
int forge_teleporter_scenery_tag(uint32_t group_tag, char const *tag_path)
{
	char lower_buf[260];
	size_t i;

	if ((group_tag != 'scen' && group_tag != 'mach') || !tag_path || !tag_path[0])
		return 0;
	for (i = 0; tag_path[i] && i + 1 < sizeof(lower_buf); i++)
	{
		char ch = tag_path[i];

		lower_buf[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
	}
	lower_buf[i] = '\0';
	return strstr(lower_buf, "teleporter") != NULL && strstr(lower_buf, "shield") == NULL;
}

static void forge_lowercase(char const *in, char *out, size_t size)
{
	size_t i;

	for (i = 0; in && in[i] && i + 1 < size; i++)
		out[i] = (in[i] >= 'A' && in[i] <= 'Z') ? (char)(in[i] - 'A' + 'a') : in[i];
	out[size ? i : 0] = '\0';
}

/* a particle emitter: a scenery whose attachments make fire, sparks, steam
and the like (the EFFECTS tab), which the scenery list leaves out */
static int is_forge_particle_emitter_tag(uint32_t grp, char const *tag_path)
{
	static char const *const s_emitters[] = {
		"scenery\\emitters\\",
		"_emitter",
		"\\grav_lift_particles\\",
		"rocks_smoldering",
		"scenery\\tubewire\\",
	};
	char lower_buf[260];
	size_t k;

	if (grp != 'scen' || !tag_path || !tag_path[0])
		return 0;
	forge_lowercase(tag_path, lower_buf, sizeof(lower_buf));
	for (k = 0; k < sizeof(s_emitters) / sizeof(s_emitters[0]); k++)
	{
		if (strstr(lower_buf, s_emitters[k]) != NULL)
			return 1;
	}
	return 0;
}

/* an effect placed as itself (an effect spot: Forge plays it again and again
where it's put, openforge_3d_mode.c's forge_effect_spots_update): the blood and
the Flood's gore, which no emitter scenery makes */
int is_forge_effect_spot_tag(uint32_t grp, char const *tag_path)
{
	/* (those that show something played as they are: particles, or the bits
	they throw. The blood collisions, flood bit death and the infection
	form's deaths are a decal, a sound or damage alone: DECALS has those) */
	static char const *const s_spots[] = {
		"effects\\blood aoe elite",
		"effects\\blood aoe flood",
		"effects\\blood aoe human",
		"effects\\blood aoe hunter",
		"effects\\flood bit skin explode",
		"effects\\flood bit limb explode",
		"effects\\flood bit h-head explode",
		"effects\\debris floodcombat scabs",
		"characters\\floodcarrier\\effects\\body destroyed",
		"characters\\flood_infection\\body depleted",
		"characters\\flood_captain\\punchspray",
	};
	char lower_buf[260];
	size_t k;

	if (grp != 'effe' || !tag_path || !tag_path[0])
		return 0;
	forge_lowercase(tag_path, lower_buf, sizeof(lower_buf));
	for (k = 0; k < sizeof(s_spots) / sizeof(s_spots[0]); k++)
	{
		if (!strcmp(lower_buf, s_spots[k]))
			return 1;
	}
	return 0;
}

/* ---------- The palette's origins and keyword folders

SCENERY, VEHICLES, WEAPONS, EQUIPMENT and EFFECTS show a folder of each origin
the tab has tags of, and in each the tags that share a keyword (two at least)
in a folder of their own */

int forge_catalog_category_split(int category)
{
	return category == _forge_cat_scenery || category == _forge_cat_vehicles ||
		category == _forge_cat_weapons || category == _forge_cat_equipment ||
		category == _forge_cat_effects || category == _forge_cat_decals;
}

char const *forge_catalog_origin_name(int origin)
{
	switch (origin)
	{
	case _forge_origin_custom:   return "CUSTOM";
	case _forge_origin_campaign: return "CAMPAIGN";
	case _forge_origin_map:      return "MAP";
	case _forge_origin_profile:  return "TAG PROFILE";
	default:                     return "FORGE";
	}
}

/* (a tab's keywords, the first a tag's path has deciding its folder) */
static struct
{
	uint8_t category;
	char const *word;
	char const *folder;
} const s_catalog_keywords[] = {
	{ _forge_cat_scenery, "tree", "TREES" },
	{ _forge_cat_scenery, "boulder", "ROCKS" },
	{ _forge_cat_scenery, "rock", "ROCKS" },
	{ _forge_cat_scenery, "shrub", "PLANTS" },
	{ _forge_cat_scenery, "bush", "PLANTS" },
	{ _forge_cat_scenery, "plant", "PLANTS" },
	{ _forge_cat_scenery, "fern", "PLANTS" },
	{ _forge_cat_scenery, "vine", "PLANTS" },
	{ _forge_cat_scenery, "lilypad", "PLANTS" },
	{ _forge_cat_scenery, "crashed", "WRECKS" },
	{ _forge_cat_scenery, "scenery\\vehicles\\", "WRECKS" },
	{ _forge_cat_scenery, "vehicles\\", "VEHICLE PROPS" },
	{ _forge_cat_scenery, "barricade", "BARRICADES" },
	{ _forge_cat_scenery, "beacon", "BEACONS" },
	{ _forge_cat_scenery, "scenery\\c_", "COVENANT PROPS" },
	{ _forge_cat_scenery, "metal", "COVENANT PROPS" },
	{ _forge_cat_scenery, "scenery\\h_", "HUMAN PROPS" },
	{ _forge_cat_vehicles, "warthog", "WARTHOGS" },
	{ _forge_cat_vehicles, "ghost", "GHOSTS" },
	{ _forge_cat_vehicles, "banshee", "BANSHEES" },
	{ _forge_cat_vehicles, "scorpion", "SCORPIONS" },
	{ _forge_cat_vehicles, "pelican", "PELICANS" },
	{ _forge_cat_vehicles, "dropship", "SPIRITS" },
	{ _forge_cat_vehicles, "lifepod", "LIFEPODS" },
	{ _forge_cat_vehicles, "turret", "TURRETS" },
	{ _forge_cat_vehicles, "wraith", "WRAITHS" },
	{ _forge_cat_weapons, "plasma", "COVENANT" },
	{ _forge_cat_weapons, "needler", "COVENANT" },
	{ _forge_cat_weapons, "energy sword", "COVENANT" },
	{ _forge_cat_weapons, "fuel rod", "COVENANT" },
	{ _forge_cat_equipment, "grenade", "GRENADES" },
	{ _forge_cat_equipment, "ammo", "AMMO" },
	{ _forge_cat_equipment, "powerups\\", "POWERUPS" },
	{ _forge_cat_effects, "glowingdrip", "FLOOD" },
	{ _forge_cat_effects, "blood", "BLOOD" },
	{ _forge_cat_effects, "flood", "FLOOD" },
	{ _forge_cat_effects, "fire", "FIRE" },
	{ _forge_cat_effects, "flame", "FIRE" },
	{ _forge_cat_effects, "smolder", "FIRE" },
	{ _forge_cat_effects, "spark", "SPARKS" },
	{ _forge_cat_effects, "steam", "SMOKE & STEAM" },
	{ _forge_cat_effects, "smoke", "SMOKE & STEAM" },
	{ _forge_cat_effects, "condensation", "SMOKE & STEAM" },
	{ _forge_cat_effects, "dust", "SMOKE & STEAM" },
	{ _forge_cat_effects, "tubewire", "SMOKE & STEAM" },
	{ _forge_cat_effects, "water", "WATER" },
	{ _forge_cat_effects, "spray", "WATER" },
	{ _forge_cat_effects, "drip", "WATER" },
	{ _forge_cat_effects, "bubble", "WATER" },
	{ _forge_cat_decals, "blood", "BLOOD" },
	{ _forge_cat_decals, "glowingdrip", "BLOOD" },
	{ _forge_cat_decals, "burn", "BURNS & SCORCHES" },
	{ _forge_cat_decals, "char", "BURNS & SCORCHES" },
	{ _forge_cat_decals, "glow", "BURNS & SCORCHES" },
	{ _forge_cat_decals, "bullet holes", "BULLET HOLES" },
	{ _forge_cat_decals, "treadmark", "TRACKS" },
	{ _forge_cat_decals, "decals-environment", "SIGNS & SYMBOLS" },
};

/* (keywords are numbered from 1 by their folder's first row) */
char const *forge_catalog_keyword_name(int keyword)
{
	return keyword > 0 && keyword <= (int)(sizeof(s_catalog_keywords) / sizeof(s_catalog_keywords[0])) ?
		s_catalog_keywords[keyword - 1].folder : "";
}

static uint8_t forge_catalog_keyword_of(int category, char const *tag_path)
{
	char lower_buf[260];
	size_t k;

	if (!forge_catalog_category_split(category))
		return 0;
	forge_lowercase(tag_path, lower_buf, sizeof(lower_buf));
	for (k = 0; k < sizeof(s_catalog_keywords) / sizeof(s_catalog_keywords[0]); k++)
	{
		if (s_catalog_keywords[k].category == category && strstr(lower_buf, s_catalog_keywords[k].word) != NULL)
		{
			size_t first = 0;

			/* (a folder's number is its first row's) */
			while (s_catalog_keywords[first].category != s_catalog_keywords[k].category ||
				strcmp(s_catalog_keywords[first].folder, s_catalog_keywords[k].folder))
			{
				first++;
			}
			return (uint8_t)(first + 1);
		}
	}
	return 0;
}

static int is_excluded_scenery_or_effect_tag(char const *tag_path)
{
	static char const *const s_excluded_substrings[] = {
		"emitter",
		"particle",
		"effect",
		"explosion",
		"exhaust",
		"lightning",
		"point light",
		"lens flare",
		"dynamic light",
		"nomodel",
		"hologram",
		"holo control",
		"doorblinker",
		"nutblocker",
		"door_blast_collision",
		"countdown timer",
		"temp critical",
		"teleporter_shield",
		"smoke",
		"spark",
		"steam",
		"flame",
		"flare",
		"blood_pool",
		"floor_arrow",
		"cutscene_",
		"lifepod_atmosphere_entry",
		"\\devices\\",
		"scenery\\cortana_chip\\cortana_chip",
		"scenery\\baton\\baton",
		"scenery\\tubewire\\tubewire",
		"scenery\\debris\\rocks_smoldering\\rocks_smoldering",
		"levels\\b40\\scenery\\b40_cpanel\\b40_cpanel",
		"scenery\\helmet_chip\\helmet_chip",
		"scenery\\lockpick\\lockpick",
		"levels\\c10\\scenery\\c10_smallplant\\c10_smallplant",
		"levels\\c10\\scenery\\c10_lilypad\\c10_lilypad",
		"levels\\c10\\scenery\\c10_lilypadbunch\\c10_lilypadbunch",
		"levels\\c10\\scenery\\c10_lilypadcluster\\c10_lilypadcluster",
		"levels\\c10\\scenery\\c10_plantclump\\c10_plantclump",
		"levels\\c10\\scenery\\c10_lilypadbunchb\\c10_lilypadbunchb",
		"levels\\c10\\scenery\\c10_lilypadclusterb\\c10_lilypadclusterb",
		"scenery\\baton\\baton dynamic",
		"scenery\\index\\index",
		"scenery\\index_hold\\index_hold",
		"levels\\c40\\scenery\\c40_snowbushsmall_dark\\c40_snowbushsmall_dark",
		"scenery\\hilltop\\hilltop",
		"scenery\\captain_implant\\captain_implant"
	};
	char lower_buf[260];
	size_t i, k;

	if (!tag_path || !tag_path[0])
		return 1;
	if (is_allowed_forge_light_or_device_tag(0, tag_path))
		return 0;
	if (_strnicmp(tag_path, "cinematics\\", 11) == 0)
		return 1;

	for (i = 0; tag_path[i] && i + 1 < sizeof(lower_buf); i++)
	{
		char ch = tag_path[i];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		lower_buf[i] = ch;
	}
	lower_buf[i] = '\0';

	for (k = 0; k < sizeof(s_excluded_substrings) / sizeof(s_excluded_substrings[0]); k++)
	{
		if (strstr(lower_buf, s_excluded_substrings[k]) != NULL)
			return 1;
	}
	return 0;
}

static int is_excluded_weapon_or_equipment_tag(char const *tag_path)
{
	static char const *const s_excluded_weap_eqip[] = {
		"gravity rifle",
		"gravity_rifle",
		"full-spectrum",
		"full spectrum",
		"full_spectrum",
		"plasma_cannon",
		"plasma cannon",
		"fuel rod",
		"fuel_rod",
		"double speed",
		"double_speed",
		"target_laser",
		"target laser",
		"energy sword",
		"energy_sword",
		"\\flag",
		"flag\\",
		"\\ball",
		"ball\\"
	};
	char lower_buf[260];
	size_t i, k;

	if (!tag_path || !tag_path[0])
		return 1;

	for (i = 0; tag_path[i] && i + 1 < sizeof(lower_buf); i++)
	{
		char ch = tag_path[i];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		lower_buf[i] = ch;
	}
	lower_buf[i] = '\0';

	for (k = 0; k < sizeof(s_excluded_weap_eqip) / sizeof(s_excluded_weap_eqip[0]); k++)
	{
		if (strstr(lower_buf, s_excluded_weap_eqip[k]) != NULL)
			return 1;
	}
	return 0;
}

int forge_catalog_entry_allowed(struct forge_catalog_entry const *entry)
{
	if (!entry)
		return 0;
	/* (the Actors tab decides its own, a Tag Injector actor's among them) */
	if (entry->category == _forge_cat_ai_squads)
		return forge_ai_palette_entry_allowed(entry);
	/* (a folder's row: forge_catalog_folders_rebuild made it of tags allowed) */
	if (entry->group_tag == FORGE_GROUP_FOLDER)
		return 1;
	/* (VOLUMES: Forge's own shapes; FIREFIGHT's spawns' row and its kinds; EVENTS: script marker) */
	if (entry->category == _forge_cat_volumes)
		return entry->group_tag == FORGE_GROUP_VOLUME;
	if (entry->category == _forge_cat_events)
		return entry->group_tag == FORGE_GROUP_EVENT;
	if (entry->group_tag == FORGE_GROUP_FF_MENU || entry->group_tag == 'ffsp')
		return 1;
	/* (EFFECTS: the particle emitters, which the scenery's rules leave out) */
	if (entry->category == _forge_cat_effects)
		return entry->source_cache_id == 2 || is_forge_particle_emitter_tag(entry->group_tag, entry->tag_path) ||
			is_forge_effect_spot_tag(entry->group_tag, entry->tag_path);
	/* (DECALS: any decal) */
	if (entry->category == _forge_cat_decals)
		return entry->group_tag == 'deca';
	if (entry->source_cache_id == 2)
		return 1;
	/* Allow map-local tags (source_cache_id == 0) populated by forge_SyncScenarioTagsWithLoadedMap() */
	if (entry->source_cache_id == 0)
	{
		if (entry->group_tag == 'scen' || entry->group_tag == 'vehi' ||
		    entry->group_tag == 'weap' || entry->group_tag == 'eqip' ||
		    entry->group_tag == 'garb' || entry->group_tag == 'mach' ||
		    entry->group_tag == 'ctrl' || entry->group_tag == 'lifi' ||
		    entry->group_tag == FORGE_GROUP_AI_SPAWN)
		{
			return 1;
		}
	}
	/* Disable default stock bipeds, AI characters, and control devices */
	if (entry->category == _forge_cat_bipeds ||
	    entry->category == _forge_cat_ai_squads ||
	    entry->group_tag == 'bipd' ||
	    entry->group_tag == 'actv' ||
	    entry->group_tag == 'ctrl')
	{
		return 0;
	}
	/* Doors have their own dedicated DOORS category (_forge_cat_barriers_devices) */
	if (entry->category == _forge_cat_barriers_devices)
	{
		return is_forge_door_tag(entry->group_tag, entry->tag_path);
	}
	if (is_forge_door_tag(entry->group_tag, entry->tag_path))
	{
		return (entry->category == _forge_cat_barriers_devices) ? 1 : 0;
	}
	/* Lights, beacons, and emitters have their own dedicated LIGHTS category (_forge_cat_lights) */
	if (entry->category == _forge_cat_lights)
	{
		if (!is_forge_light_beacon_emitter_tag(entry->group_tag, entry->tag_path))
			return 0;
	}
	else if (is_forge_light_beacon_emitter_tag(entry->group_tag, entry->tag_path))
	{
		return 0;
	}
	if (entry->group_tag == 'mach' || entry->group_tag == 'lifi')
	{
		if (entry->source_cache_id == 2)
			return 1;
		return is_allowed_forge_light_or_device_tag(entry->group_tag, entry->tag_path);
	}
	/* Exclude gravity rifle, full spectrum vision, fuel rod (plasma_cannon), and double speed */
	if ((entry->group_tag == 'weap' || entry->group_tag == 'eqip' ||
	     entry->category == _forge_cat_weapons || entry->category == _forge_cat_equipment) &&
	    is_excluded_weapon_or_equipment_tag(entry->tag_path))
	{
		return 0;
	}
	/* Exclude all emitters, particle effects, point lights, lens flares, and device scenery props */
	if (entry->group_tag == 'scen' && is_excluded_scenery_or_effect_tag(entry->tag_path))
	{
		return 0;
	}
	/* Allow standard vehicles and Pelican in the vehicle spawn list */
	if (entry->group_tag == 'vehi' || entry->category == _forge_cat_vehicles)
	{
		static char const *const s_allowed_vehicles[] = {
			"vehicles\\warthog\\warthog",
			"vehicles\\warthog\\mp_warthog",
			"vehicles\\rwarthog\\rwarthog",
			"vehicles\\ghost\\ghost",
			"vehicles\\banshee\\banshee",
			"vehicles\\banshee\\banshee_mp",
			"vehicles\\scorpion\\scorpion",
			"vehicles\\pelican\\pelican",
			"vehicles\\c_gun_turret\\c_gun_turret",
			"vehicles\\c_gun_turret\\c_gun_turret_mp",
			"vehicles\\c gun turret\\c gun turret",
			"vehicles\\c gun turret\\c gun turret_mp"
		};
		int v, allowed = 0;
		for (v = 0; v < (int)(sizeof(s_allowed_vehicles) / sizeof(s_allowed_vehicles[0])); v++)
		{
			if (_stricmp(entry->tag_path, s_allowed_vehicles[v]) == 0)
			{
				allowed = 1;
				break;
			}
		}
		if (!allowed)
			return 0;
	}
	return 1;
}

static void make_short_display_name(char const *tag_path, char const *prefix, char *out, size_t out_sz)
{
	char const *leaf = tag_path;
	char const *p;
	for (p = tag_path; *p; p++)
	{
		if (*p == '\\' || *p == '/')
			leaf = p + 1;
	}
	/* (object_port_wreck_look: not the vehicles of those names) */
	if (_stricmp(tag_path, "scenery\\vehicles\\ghost\\ghost") == 0)
		leaf = "ghost wreck";
	else if (_stricmp(tag_path, "scenery\\vehicles\\wraith\\wraith") == 0)
		leaf = "wraith wreck";
	if (prefix && (_stricmp(prefix, "[c]") == 0))
		snprintf(out, out_sz, "[C] %s", leaf);
	else if (prefix && (_strnicmp(prefix, "[c] ", 4) == 0))
		snprintf(out, out_sz, "[C] %s", prefix + 4);
	else if (prefix && (_stricmp(prefix, "[map]") == 0))
		snprintf(out, out_sz, "[MAP] %s", leaf);
	else if (prefix && (_strnicmp(prefix, "[map] ", 6) == 0))
		snprintf(out, out_sz, "[MAP] %s", prefix + 6);
	else if (prefix && prefix[0] == '[')
		snprintf(out, out_sz, "%s", prefix);
	else if (prefix && prefix[0])
		snprintf(out, out_sz, "%s %s", prefix, leaf);
	else
		snprintf(out, out_sz, "%s", leaf);
}

static void add_catalog_entry(
	uint32_t group_tag,
	uint8_t category,
	uint8_t source_cache_id,
	char const *tag_path,
	char const *display_prefix);

/* the origin the entries now added are of (enum forge_catalog_origin) */
static uint8_t s_catalog_origin = _forge_origin_builtin;

/* a rank's name, its group's row if it is the first, and RANDOM once the group
has a choice */
static int s_catalog_row_replaced = -1;

static void add_ai_group_rows(struct forge_catalog_entry *rank, int kind)
{
	int group = forge_ai_kind_group(kind);
	int ranks = 0, has_group = 0, i;
	uint8_t category = rank->category;
	char path[64];

	if (kind >= 0)
		snprintf(rank->display_name, sizeof(rank->display_name), "%s", forge_ai_kind_name(kind));
	for (i = 0; i < g_forge.catalog_count; i++)
	{
		struct forge_catalog_entry const *row = &g_forge.catalog[i];

		if (row->group_tag == FORGE_GROUP_AI_MENU && forge_ai_row_group(row) == group)
			has_group = 1;
		else if (row->group_tag == FORGE_GROUP_AI_SPAWN && !forge_ai_row_is_random(row) && forge_ai_row_group(row) == group)
			ranks++;
	}
	/* (source 1, as the spawns' rows: 0 is a map's own, which each map's load
	strips, and they stand for no tag of any map) */
	if (!has_group)
	{
		int before = g_forge.catalog_count;

		snprintf(path, sizeof(path), "%s%d", FORGE_AI_GROUP_PATH, group);
		add_catalog_entry(FORGE_GROUP_AI_MENU, category, 1, path, NULL);
		if (g_forge.catalog_count > before)
		{
			snprintf(g_forge.catalog[before].display_name, sizeof(g_forge.catalog[before].display_name), "%s",
				forge_ai_group_name(group));
		}
	}
	if (ranks >= 2 && kind >= 0)
	{
		int before = g_forge.catalog_count;

		snprintf(path, sizeof(path), "%s%d", FORGE_AI_RANDOM_PATH, group);
		add_catalog_entry(FORGE_GROUP_AI_SPAWN, category, 1, path, NULL);
		if (g_forge.catalog_count > before)
		{
			snprintf(g_forge.catalog[before].display_name, sizeof(g_forge.catalog[before].display_name), "RANDOM");
		}
	}
}

static void add_catalog_entry(
	uint32_t group_tag,
	uint8_t category,
	uint8_t source_cache_id,
	char const *tag_path,
	char const *display_prefix)
{
	int i;
	int ai_kind = FORGE_AI_KIND_HIDDEN;
	struct forge_catalog_entry *e;

	if (!tag_path || !tag_path[0] || g_forge.catalog_count >= FORGE_MAX_CATALOG_ENTRIES)
		return;
	/* (a teleporter's scenery, wherever it is found, in TELEPORTERS: placed, it is one) */
	if (category == _forge_cat_scenery && forge_teleporter_scenery_tag(group_tag, tag_path))
		category = _forge_cat_teleporters;

	/* (an actor's rank once, whatever its weapon: openforge_ai.c's kinds) */
	if (group_tag == FORGE_GROUP_AI_SPAWN && strncmp(tag_path, FORGE_AI_RANDOM_PATH, strlen(FORGE_AI_RANDOM_PATH)))
	{
		ai_kind = forge_ai_kind_of(tag_path);
		if (ai_kind == FORGE_AI_KIND_HIDDEN)
			return;
		if (ai_kind >= 0)
		{
			for (i = 0; i < g_forge.catalog_count; i++)
			{
				if (g_forge.catalog[i].group_tag == group_tag &&
					forge_ai_kind_of(g_forge.catalog[i].tag_path) == ai_kind)
				{
					/* (armed if one of the rank's tags is) */
					if (forge_ai_tag_is_poor(g_forge.catalog[i].tag_path) && !forge_ai_tag_is_poor(tag_path))
					{
						snprintf(g_forge.catalog[i].tag_path, sizeof(g_forge.catalog[i].tag_path), "%s", tag_path);
						s_catalog_row_replaced = i;
					}
					return;
				}
			}
		}
	}

	for (i = 0; i < g_forge.catalog_count; i++)
	{
		if (g_forge.catalog[i].group_tag == group_tag &&
		    g_forge.catalog[i].category == category &&
		    _stricmp(g_forge.catalog[i].tag_path, tag_path) == 0 &&
		    /* (a split tab has it once in each origin's folder) */
		    (!forge_catalog_category_split(category) || g_forge.catalog[i].origin == s_catalog_origin ||
		     /* (the props' and a profile's are one tag of the level) */
		     (s_catalog_origin != _forge_origin_campaign && s_catalog_origin != _forge_origin_map &&
		      g_forge.catalog[i].origin != _forge_origin_campaign && g_forge.catalog[i].origin != _forge_origin_map)))
		{
			if (source_cache_id == 2 && g_forge.catalog[i].source_cache_id != 2)
			{
				g_forge.catalog[i].source_cache_id = 2;
				make_short_display_name(tag_path, display_prefix, g_forge.catalog[i].display_name, sizeof(g_forge.catalog[i].display_name));
			}
			return;
		}
	}

	e = &g_forge.catalog[g_forge.catalog_count++];
	e->group_tag = group_tag;
	e->category = category;
	e->source_cache_id = source_cache_id;
	e->pad = 0;
	e->origin = s_catalog_origin;
	e->keyword = forge_catalog_keyword_of(category, tag_path);
	e->preset = 0;
	snprintf(e->tag_path, sizeof(e->tag_path), "%s", tag_path);
	make_short_display_name(tag_path, display_prefix, e->display_name, sizeof(e->display_name));
	if (ai_kind != FORGE_AI_KIND_HIDDEN)
		add_ai_group_rows(e, ai_kind);
}

static uint16_t forge_pack_map_mark(char const *name);

static void scan_cached_tags_manifest(char const *manifest_path)
{
	FILE *f = fopen(manifest_path, "r");
	char line[512];
	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
	{
		char grp_str[16];
		int cat_id = 0;
		int src_id = 0;
		char tag_path[256];
		char custom_label[128];
		char prefix_buf[140];
		uint32_t grp = 0;
		char *nl;
		char *bar;

		nl = strchr(line, '\r');
		if (nl) *nl = '\0';
		nl = strchr(line, '\n');
		if (nl) *nl = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;

		custom_label[0] = '\0';
		if (sscanf(line, "%4s|%d|%d|%255[^\n]", grp_str, &cat_id, &src_id, tag_path) == 4)
		{
			bar = strchr(tag_path, '|');
			if (bar)
			{
				*bar = '\0';
				snprintf(custom_label, sizeof(custom_label), "%s", bar + 1);
			}
			if (strlen(grp_str) == 4 && tag_path[0] != '\0')
			{
				grp = ((uint32_t)(uint8_t)grp_str[0] << 24) |
				      ((uint32_t)(uint8_t)grp_str[1] << 16) |
				      ((uint32_t)(uint8_t)grp_str[2] << 8) |
				      ((uint32_t)(uint8_t)grp_str[3]);
				if (grp == 'ctrl' && src_id != 2)
					continue;
				if ((grp == 'mach' || grp == 'lifi') &&
					src_id != 2 && src_id != 1 &&
					!is_allowed_forge_light_or_device_tag(grp, tag_path))
				{
					continue;
				}
				if (src_id != 2 && grp == 'scen' && is_excluded_scenery_or_effect_tag(tag_path) &&
					!is_forge_particle_emitter_tag(grp, tag_path))
				{
					continue;
				}
				if (src_id != 2 && grp == 'vehi' && _stricmp(tag_path, "vehicles\\wraith\\wraith") == 0)
					continue;
				if (src_id != 2 && (grp == 'weap' || grp == 'eqip') && is_excluded_weapon_or_equipment_tag(tag_path))
					continue;

				/* Map group tag directly to the separated WEAPONS vs EQUIPMENT vs VEHICLES vs SCENERY vs DOORS vs LIGHTS tabs */
				if (grp == 'effe')
				{
					if (!is_forge_effect_spot_tag(grp, tag_path))
						continue;
					cat_id = _forge_cat_effects;
				}
				else if (grp == 'deca')
					cat_id = _forge_cat_decals;
				else if (grp == 'weap')
					cat_id = _forge_cat_weapons;
				else if (grp == 'eqip' || grp == 'garb')
					cat_id = _forge_cat_equipment;
				else if (grp == 'vehi')
					cat_id = _forge_cat_vehicles;
				else if (is_forge_door_tag(grp, tag_path) || grp == 'ctrl')
					cat_id = _forge_cat_barriers_devices;
				else if (is_forge_particle_emitter_tag(grp, tag_path))
					cat_id = _forge_cat_effects;
				else if (is_forge_light_beacon_emitter_tag(grp, tag_path))
					cat_id = _forge_cat_lights;
				else if (grp == 'scen' || grp == 'mach' || grp == 'lifi')
					cat_id = _forge_cat_scenery;
				else if (grp == 'bipd')
					cat_id = _forge_cat_bipeds;
				else if (grp == 'actv' || grp == FORGE_GROUP_AI_SPAWN)
					cat_id = _forge_cat_ai_squads;
				else
					continue;

				if (src_id == 2)
				{
					if (custom_label[0])
					{
						if (_strnicmp(custom_label, "[c] ", 4) == 0)
							snprintf(prefix_buf, sizeof(prefix_buf), "[C] %s", custom_label + 4);
						else if (_strnicmp(custom_label, "[c]", 3) == 0)
							snprintf(prefix_buf, sizeof(prefix_buf), "[C] %s", custom_label + 3);
						else
							snprintf(prefix_buf, sizeof(prefix_buf), "[C] %s", custom_label);
					}
					else
					{
						snprintf(prefix_buf, sizeof(prefix_buf), "[C]");
					}
					add_catalog_entry(grp, (uint8_t)cat_id, 2, tag_path, prefix_buf);
				}
				else
				{
					int before = g_forge.catalog_count;

					add_catalog_entry(
						grp,
						(uint8_t)cat_id,
						src_id ? (uint8_t)src_id : 1u,
						tag_path,
						src_id ? (grp == 'actv' ? "[CUSTOM AI]" : "[CUSTOM]") : (grp == 'actv' ? "[AI]" : ""));
					/* (the pack's map it is first in) */
					if (g_forge.catalog_count > before)
						g_forge.catalog[before].pad = forge_pack_map_mark(custom_label);
					else if (s_catalog_row_replaced >= 0)
						g_forge.catalog[s_catalog_row_replaced].pad = forge_pack_map_mark(custom_label);
					s_catalog_row_replaced = -1;
				}
			}
		}
	}
	fclose(f);
}

/* the palette of the pack: the tags of its maps a Forge map may place, each
with the map it is first in. Built in milliseconds directly from the
OpenForge stock index (zero second full-map decompression pass) and cached
in PALETTE_FILE. */
#define FORGE_PACK_PALETTE_FILE "OpenForge/cached_tags/pack_palette.txt"

extern int forge_campaign_actor_wanted(char const *name);

/* PALETTE_FILE made, or kept when it is of this index snapshot */
static int forge_pack_palette_ready(void)
{
	unsigned long content;
	char first[64];
	char want[64];
	FILE *f;
	int i, total;

	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
	total = openforge_stock_index_count();
	if (total <= 0)
	{
		/* Fall back to any previously written palette file without stalling on disk scan */
		f = fopen(FORGE_PACK_PALETTE_FILE, "r");
		if (f)
		{
			fclose(f);
			return 1;
		}
		return 0;
	}
	content = ((unsigned long)openforge_stock_index_map_count() << 16) ^ (unsigned long)total;
	snprintf(want, sizeof(want), "# forge palette %08lx v6\n", content);
	f = fopen(FORGE_PACK_PALETTE_FILE, "r");
	if (f)
	{
		int same = fgets(first, sizeof(first), f) && !strcmp(first, want);

		fclose(f);
		if (same)
			return 1;
	}
#if FORGE_HOST_FILES
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif
	f = fopen(FORGE_PACK_PALETTE_FILE, "w");
	if (!f)
	{
		platform_log("Forge: could not write %s", FORGE_PACK_PALETTE_FILE);
		return 0;
	}
	fputs(want, f);
	for (i = 0; i < total; i++)
	{
		struct openforge_stock_entry const *e = openforge_stock_index_get(i);
		uint32_t grp;
		char const *tname;
		char const *map;
		char grp_str[5];
		int cat_id = -1;

		if (!e || !e->tag_path[0])
			continue;
		/* Classic Forge palette populates Stock Xbox / Custom CE donor tags cleanly */
		if (e->source_format == _openforge_fmt_mcc_v13)
			continue;
		grp = e->group_tag;
		tname = e->tag_path;
		map = e->source_map[0] ? e->source_map : "unknown";

		if (grp == 'effe' || grp == 'deca')
		{
			if (grp == 'deca' || is_forge_effect_spot_tag(grp, tname))
				fprintf(f, "%s|%d|0|%s|%s\n", grp == 'deca' ? "deca" : "effe",
					grp == 'deca' ? (int)_forge_cat_decals : (int)_forge_cat_effects, tname, map);
			continue;
		}
		if (is_excluded_scenery_or_effect_tag(tname) && !is_forge_particle_emitter_tag(grp, tname))
			continue;
		if (grp == 'actv')
		{
			if (forge_campaign_actor_wanted(tname))
				fprintf(f, "aisp|%d|0|%s|%s\n", (int)_forge_cat_ai_squads, tname, map);
			continue;
		}
		if (grp == 'weap')
		{
			if (!is_excluded_weapon_or_equipment_tag(tname))
				cat_id = _forge_cat_weapons;
		}
		else if (grp == 'eqip')
		{
			if (!is_excluded_weapon_or_equipment_tag(tname))
				cat_id = _forge_cat_equipment;
		}
		else if (grp == 'vehi')
		{
			if (_stricmp(tname, "vehicles\\wraith\\wraith") != 0)
				cat_id = _forge_cat_vehicles;
		}
		else if (is_forge_door_tag(grp, tname))
			cat_id = _forge_cat_barriers_devices;
		else if (is_forge_particle_emitter_tag(grp, tname))
			cat_id = _forge_cat_effects;
		else if (is_forge_light_beacon_emitter_tag(grp, tname) &&
				 (grp == 'scen' || is_allowed_forge_light_or_device_tag(grp, tname)))
			cat_id = _forge_cat_lights;
		else if (grp == 'scen')
			cat_id = _forge_cat_scenery;
		else if ((grp == 'mach' || grp == 'lifi') && is_allowed_forge_light_or_device_tag(grp, tname))
			cat_id = _forge_cat_scenery;
		if (cat_id < 0)
			continue;

		if (!is_allowed_forge_light_or_device_tag(grp, tname) && !(e->flags & OFSI_ENTRY_FLAG_HAS_MODEL))
			continue;

		grp_str[0] = (char)((grp >> 24) & 0xFF);
		grp_str[1] = (char)((grp >> 16) & 0xFF);
		grp_str[2] = (char)((grp >> 8) & 0xFF);
		grp_str[3] = (char)(grp & 0xFF);
		grp_str[4] = '\0';
		fprintf(f, "%s|%d|0|%s|%s\n", grp_str, cat_id, tname, map);
		if (grp == 'mach' && _stricmp(tname, "levels\\a30\\devices\\beam emitter\\beam emitter") == 0)
			fprintf(f, "mach|%d|0|%s red|%s\n", cat_id, tname, map);
	}
	fclose(f);
	return 1;
}

/* the map index of the pack a palette line names, plus one (the catalog
entry's pad), 0 when the line has none */
static uint16_t forge_pack_map_mark(char const *name)
{
	long pack = port_tag_packs_find(FORGE_PACK);
	long map;

	for (map = 0; name && name[0] && pack >= 0 && map < port_tag_packs_map_count(pack); map++)
	{
		if (!_stricmp(port_tag_packs_map(pack, map), name))
			return (uint16_t)(map + 1);
	}
	return 0;
}

/* forge_runtime_tags: whether the pack is wanted at start-up
(tag_pack_conditions.c): once the Forge menu has been opened here, its
palette or a Forge save says so */
int forge_pack_wanted(void)
{
	FILE *f = fopen(FORGE_PACK_PALETTE_FILE, "r");

	if (f)
		fclose(f);
	return f != NULL || (g_forge_state && g_forge.initialized);
}

/* the profile the player chose for this Forge session (its folder: the TAG
PROFILE screen after the map; "" for none), which the level plays; and once a
level has loaded, what it does play, on every machine: a client's the host's
share, and a saved map's bake */
extern long tag_injector_level_profile(void);
extern long tag_injector_level_baked_profile(void);
/* (the game's own props, which every Forge level plays: tools/prop_assets.py) */
extern long tag_injector_level_props_profile(void);
extern void tag_injector_tag_level_name(long profile, long tag, char *name, long name_size);
static char s_forge_profile_folder[128];

void forge_tag_profile_set(char const *folder)
{
	snprintf(s_forge_profile_folder, sizeof(s_forge_profile_folder), "%s", folder ? folder : "");
}

char const *forge_tag_profile_folder(void)
{
	return s_forge_profile_folder;
}

static long forge_chosen_profile(void)
{
	long playing = tag_injector_level_profile();

	if (playing != NONE)
		return playing;
	return s_forge_profile_folder[0] ? port_tag_profiles_find(s_forge_profile_folder) : NONE;
}

static long forge_baked_profile(void)
{
	return tag_injector_level_baked_profile();
}

/* the chosen profile's tags, in the palette as [C] tags */
static void forge_profile_catalog_add(long profile)
{
	long t;
	long count = profile == NONE ? 0 : port_tag_profiles_tag_count(profile);

	for (t = 0; t < count; t++)
	{
		uint32_t grp = (uint32_t)port_tag_profiles_tag_group(profile, t);
		char const *tag_path = port_tag_profiles_tag_name(profile, t);
		char const *custom_name;
		char prefix_buf[140];
		/* (the name the level has it by: "path#map" beside the level's tag of
		its path, which keeps that name, tag_injector.c) */
		char level_name[320];
		uint8_t cat_id;

		if (!port_tag_profiles_tag_enabled(profile, t) || !tag_path || !tag_path[0])
			continue;
		/* (the game's props' Firefight copies: a drop area, a resupply rack) */
		if (_strnicmp(tag_path, "firefight\\", 10) == 0)
			cat_id = _forge_cat_firefight;
		else if (grp == 'weap')
			cat_id = _forge_cat_weapons;
		else if (grp == 'eqip')
			cat_id = _forge_cat_equipment;
		else if (grp == 'vehi')
			cat_id = _forge_cat_vehicles;
		else if (grp == 'bipd')
			cat_id = _forge_cat_bipeds;
		else if (grp == 'actv')
			cat_id = _forge_cat_ai_squads;
		else if (grp == 'lifi')
			cat_id = _forge_cat_lights;
		else if (grp == 'mach' || grp == 'ctrl')
			cat_id = is_forge_light_beacon_emitter_tag(grp, tag_path) ? _forge_cat_lights : _forge_cat_barriers_devices;
		else if (grp == 'scen')
			cat_id = is_forge_particle_emitter_tag(grp, tag_path) ? _forge_cat_effects :
				is_forge_light_beacon_emitter_tag(grp, tag_path) ? _forge_cat_lights : _forge_cat_scenery;
		/* (a map's effects and decals the Tag Injector took out: placed as the
		pack's are, an effect spot and a decal with no object) */
		else if (grp == 'effe')
			cat_id = _forge_cat_effects;
		else if (grp == 'deca')
			cat_id = _forge_cat_decals;
		else
			continue;
		custom_name = port_tag_profiles_tag_option(profile, t, "name");
		if (cat_id == _forge_cat_firefight && custom_name && custom_name[0])
			snprintf(prefix_buf, sizeof(prefix_buf), "[FF] %s", custom_name);
		else if (custom_name && custom_name[0])
			snprintf(prefix_buf, sizeof(prefix_buf), "[C] %s",
				_strnicmp(custom_name, "[c] ", 4) == 0 ? custom_name + 4 :
				_strnicmp(custom_name, "[c]", 3) == 0 ? custom_name + 3 : custom_name);
		else
			snprintf(prefix_buf, sizeof(prefix_buf), "[C]");
		tag_injector_tag_level_name(profile, t, level_name, sizeof(level_name));
		add_catalog_entry(grp, cat_id, 2, level_name, prefix_buf);
	}
}

/* the folder rows of the split tabs (FORGE_GROUP_FOLDER), made again from the
tags there are: an origin's that has any tag of the tab, and a keyword's that
two or more of an origin's tags share. Their path names their tab, origin and
keyword; they go after the tags, so the rows' order is the tags' */
static void forge_catalog_folders_rebuild(void)
{
	int r, w = 0;
	int category;

	for (r = 0; r < g_forge.catalog_count; r++)
	{
		if (g_forge.catalog[r].group_tag != FORGE_GROUP_FOLDER)
		{
			if (w != r)
				g_forge.catalog[w] = g_forge.catalog[r];
			w++;
		}
	}
	g_forge.catalog_count = w;

	for (category = 0; category < NUMBER_OF_FORGE_PALETTE_CATEGORIES; category++)
	{
		int origin;

		if (!forge_catalog_category_split(category))
			continue;
		for (origin = _forge_origin_custom; origin < NUMBER_OF_FORGE_CATALOG_ORIGINS; origin++)
		{
			int keyword_counts[256];
			int any = 0;
			int k;

			memset(keyword_counts, 0, sizeof(keyword_counts));
			for (r = 0; r < w; r++)
			{
				struct forge_catalog_entry const *e = &g_forge.catalog[r];

				if (e->category != category || e->origin != origin || !forge_catalog_entry_allowed(e))
					continue;
				any = 1;
				keyword_counts[e->keyword]++;
			}
			if (!any || g_forge.catalog_count >= FORGE_MAX_CATALOG_ENTRIES)
				continue;
			for (k = 0; k < 256 && g_forge.catalog_count < FORGE_MAX_CATALOG_ENTRIES; k++)
			{
				struct forge_catalog_entry *e;

				/* (the origin's own row first, then its keywords' of two or more) */
				if (k != 0 && keyword_counts[k] < 2)
					continue;
				e = &g_forge.catalog[g_forge.catalog_count++];
				memset(e, 0, sizeof(*e));
				e->group_tag = FORGE_GROUP_FOLDER;
				e->category = (uint8_t)category;
				e->source_cache_id = 1;
				e->origin = (uint8_t)origin;
				e->keyword = (uint8_t)k;
				snprintf(e->tag_path, sizeof(e->tag_path), FORGE_FOLDER_PATH "%d\\%d\\%d", category, origin, k);
				snprintf(e->display_name, sizeof(e->display_name), "%s",
					k ? forge_catalog_keyword_name(k) : forge_catalog_origin_name(origin));
			}
		}
	}
}

/* a FIREFIGHT SPAWNS row: a Firefight marker placed with `usage` */
static void add_ff_preset(char const *name, char const *display_name, int usage)
{
	char path[FORGE_TAG_PATH_MAX];
	int before = g_forge.catalog_count;

	snprintf(path, sizeof(path), "%s%s", FORGE_FF_PRESET_PATH, name);
	add_catalog_entry('ffsp', _forge_cat_firefight, 1, path, display_name);
	if (g_forge.catalog_count > before)
		g_forge.catalog[before].preset = (uint16_t)usage;
}

int forge_runtime_is_particle_emitter(uint32_t group_tag, char const *tag_path)
{
	return is_forge_particle_emitter_tag(group_tag, tag_path);
}

static void forge_scan_ocetags_folders_into_catalog(void);

void forge_runtime_reload_catalogs(void)
{
	g_forge.catalog_count = 0;

	/* Built-in Spawns & Teleporters (source_cache_id = 1; 0 is reserved for transient [MAP] local tags) */
	add_catalog_entry('spwn', _forge_cat_spawns, 1, "spawn\\player_red", "[SPAWN] Red Team Spawn");
	add_catalog_entry('spwn', _forge_cat_spawns, 1, "spawn\\player_blue", "[SPAWN] Blue Team Spawn");
	add_catalog_entry('spwn', _forge_cat_spawns, 1, "spawn\\player_ffa", "[SPAWN] FFA / Neutral Spawn");
	/* (FIREFIGHT SPAWNS opens its kinds of marker, each placing its usage) */
	add_catalog_entry(FORGE_GROUP_FF_MENU, _forge_cat_firefight, 1, FORGE_FF_MENU_PATH, "[FF] Firefight Spawns");
	add_ff_preset("player_spawn", "[FF] Player Spawn", FORGE_FF_PACK_USAGE(_forge_ff_spawn_player_spawn, 0, 0));
	add_ff_preset("player_vehicle", "[FF] Player Vehicle", FORGE_FF_PACK_USAGE(_forge_ff_spawn_player_vehicle, 0, 0));
	add_ff_preset("infantry_ai", "[FF] Infantry AI", FORGE_FF_PACK_USAGE(_forge_ff_spawn_ai_infantry_only, 0, 0));
	add_ff_preset("vehicle_ai", "[FF] Vehicle AI", FORGE_FF_PACK_USAGE(_forge_ff_spawn_enemy_ghost_only, 0, 0));
	add_ff_preset("enemy_drop", "[FF] Enemy Drop", FORGE_FF_PACK_USAGE(FF_DROP_SPAWN_TYPE_ANY, 0, 0));
	/* (the AI's routes, in the Actors tab: forge_ai_routes.c) */
	add_catalog_entry(FORGE_GROUP_AI_ROUTE, _forge_cat_ai_squads, 1, FORGE_AI_ROUTE_PATH, "[AI] AI Route");
	/* (damage and kill volumes: openforge_volumes.c) */
	add_catalog_entry(FORGE_GROUP_VOLUME, _forge_cat_volumes, 1, FORGE_VOLUME_BOX_PATH, "[VOLUME] Box Volume");
	add_catalog_entry(FORGE_GROUP_VOLUME, _forge_cat_volumes, 1, FORGE_VOLUME_CYLINDER_PATH, "[VOLUME] Cylinder Volume");
	add_catalog_entry(FORGE_GROUP_VOLUME, _forge_cat_volumes, 1, FORGE_VOLUME_SPHERE_PATH, "[VOLUME] Sphere Volume");
	/* (guided event & auto-script markers: openforge_events.c) */
	add_catalog_entry(FORGE_GROUP_EVENT, _forge_cat_events, 1, FORGE_EVENT_MARKER_PATH, "[EVENT] Script Event Marker");
	/* (the teleporter scenery joins these: add_catalog_entry) */
	add_catalog_entry('tele', _forge_cat_teleporters, 1, "teleporter\\origin", "[NODE] Sender");
	add_catalog_entry('tele', _forge_cat_teleporters, 1, "teleporter\\destination", "[NODE] Receiver");

	/* Built-in Netgame Objectives */
	add_catalog_entry('flag', _forge_cat_objectives, 1, "objective\\ctf_flag_red", "[CTF] Red Flag Base");
	add_catalog_entry('flag', _forge_cat_objectives, 1, "objective\\ctf_flag_blue", "[CTF] Blue Flag Base");
	add_catalog_entry('flag', _forge_cat_objectives, 1, "objective\\oddball_spawn", "[ODDBALL] Ball Spawn Marker");
	add_catalog_entry('flag', _forge_cat_objectives, 1, "objective\\koth_hill", "[KOTH] Hill Marker");
	add_catalog_entry('flag', _forge_cat_firefight, 1, "objective\\firefight_generator", "[FF] Generator");
	add_catalog_entry('flag', _forge_cat_objectives, 1, "objective\\race_track", "[RACE] Race Marker / Checkpoint");

	/* 1. The tags of the map's bake, the game's props and the chosen Tag Injector profile (at the top of each
	category), then the pack's */
	s_catalog_origin = _forge_origin_custom;
	forge_profile_catalog_add(tag_injector_level_props_profile());
	s_catalog_origin = _forge_origin_profile;
	forge_profile_catalog_add(forge_baked_profile());
	forge_profile_catalog_add(forge_chosen_profile());
	s_catalog_origin = _forge_origin_campaign;
	if (forge_pack_palette_ready())
		scan_cached_tags_manifest(FORGE_PACK_PALETTE_FILE);

	/* Community .ofpack Asset Packs ([PACK] entries) */
	s_catalog_origin = _forge_origin_custom;
	{
		int pe_cnt = openforge_packs_entry_count();
		int pi;
		for (pi = 0; pi < pe_cnt; pi++)
		{
			struct openforge_pack_entry const *pe = openforge_packs_entry_get(pi);
			struct openforge_pack_info const *pk;
			uint8_t cat = _forge_cat_scenery;
			char lbl[96];
			if (!pe || !pe->active || !(pe->flags & 1u)) continue;
			pk = openforge_packs_get(pe->pack_index);
			if (!pk || !pk->enabled) continue;
			if (pe->group_tag == 'weap') cat = _forge_cat_weapons;
			else if (pe->group_tag == 'eqip') cat = _forge_cat_equipment;
			else if (pe->group_tag == 'vehi') cat = _forge_cat_vehicles;
			else if (pe->group_tag == 'bipd') cat = _forge_cat_bipeds;
			else if (pe->group_tag == 'actv') cat = _forge_cat_ai_squads;
			else if (pe->group_tag == 'lifi') cat = _forge_cat_lights;
			else if (pe->group_tag == 'mach' || pe->group_tag == 'ctrl') cat = _forge_cat_barriers_devices;
			else if (pe->group_tag == 'effe') cat = _forge_cat_effects;
			else if (pe->group_tag == 'deca') cat = _forge_cat_decals;
			snprintf(lbl, sizeof(lbl), "[PACK] %s", pe->display_name[0] ? pe->display_name : pe->tag_path);
			add_catalog_entry(pe->group_tag, cat, 2, pe->tag_path, lbl);
		}
	}

	/* Imported cross-map tags pinned via [F9] Tag Browser */
	s_catalog_origin = _forge_origin_custom;
	{
		FILE *imp_f = fopen("OpenForge/cached_tags/imported_tags.txt", "r");
		if (imp_f)
		{
			char line[1024];
			while (fgets(line, sizeof(line), imp_f))
			{
				uint32_t grp = 0, src_fmt = 0;
				int cat_id = 0;
				char tpath[256] = "", smap[64] = "", sfile[512] = "";
				size_t ll = strlen(line);
				while (ll > 0 && (line[ll - 1] == '\r' || line[ll - 1] == '\n'))
					line[--ll] = '\0';
				if (line[0] == '#' || !line[0])
					continue;
				if (sscanf(line, "%x|%d|%255[^|]|%63[^|]|%511[^|]|%u",
						&grp, &cat_id, tpath, smap, sfile, &src_fmt) >= 3 && tpath[0])
				{
					char lbl[128];
					char const *tag_leaf = strrchr(tpath, '\\');
					tag_leaf = tag_leaf ? (tag_leaf + 1) : tpath;
					if (src_fmt == _openforge_fmt_mcc_v13)
						snprintf(lbl, sizeof(lbl), "[MCC] %s", tag_leaf);
					else if (src_fmt == _openforge_fmt_ce_v609 || src_fmt == _openforge_fmt_pc_retail)
						snprintf(lbl, sizeof(lbl), "[CE] %s", tag_leaf);
					else
						snprintf(lbl, sizeof(lbl), "[IMPORT] %s", tag_leaf);
					add_catalog_entry(grp, (uint8_t)cat_id, 2, tpath, lbl);
				}
			}
			fclose(imp_f);
		}
	}
	/* Dropped .ocetags packages & Loose HEK 'blam' tags folder auto-import */
	s_catalog_origin = _forge_origin_custom;
	forge_scan_ocetags_folders_into_catalog();
	{
		int blam_cnt = openforge_blam_scan_folders();
		int bi;
		for (bi = 0; bi < blam_cnt; bi++)
		{
			struct openforge_blam_entry const *be = openforge_blam_entry_get(bi);
			char lbl[128];
			char const *leaf;
			if (!be || !openforge_blam_is_placeable_group(be->group_tag))
				continue;
			leaf = strrchr(be->tag_path, '\\');
			leaf = leaf ? (leaf + 1) : be->tag_path;
			snprintf(lbl, sizeof(lbl), "[BLAM] %s", leaf);
			add_catalog_entry(
				be->group_tag,
				openforge_blam_category_for_group(be->group_tag),
				2,
				be->tag_path,
				lbl);
		}
	}

	s_catalog_origin = _forge_origin_builtin;

	/* 2. Stable-sort custom entries (source_cache_id == 2) to the front of g_forge.catalog */
	if (g_forge.catalog_count > 10)
	{
		struct forge_catalog_entry *sorted =
			(struct forge_catalog_entry *)malloc((size_t)g_forge.catalog_count * sizeof(struct forge_catalog_entry));
		if (sorted)
		{
			int i, out_n = 0;
			for (i = 0; i < g_forge.catalog_count; i++)
			{
				if (g_forge.catalog[i].source_cache_id == 2)
					sorted[out_n++] = g_forge.catalog[i];
			}
			for (i = 0; i < g_forge.catalog_count; i++)
			{
				if (g_forge.catalog[i].source_cache_id == 1)
					sorted[out_n++] = g_forge.catalog[i];
			}
			for (i = 0; i < g_forge.catalog_count; i++)
			{
				if (g_forge.catalog[i].source_cache_id != 2 && g_forge.catalog[i].source_cache_id != 1)
					sorted[out_n++] = g_forge.catalog[i];
			}
			memcpy(g_forge.catalog, sorted, (size_t)out_n * sizeof(struct forge_catalog_entry));
			free(sorted);
		}
	}
	forge_catalog_folders_rebuild();
}

static uint8_t forge_import_cat_for_group(uint32_t group_tag)
{
	if (group_tag == 'weap') return _forge_cat_weapons;
	if (group_tag == 'eqip') return _forge_cat_equipment;
	if (group_tag == 'vehi') return _forge_cat_vehicles;
	if (group_tag == 'bipd') return _forge_cat_bipeds;
	if (group_tag == 'actv') return _forge_cat_ai_squads;
	if (group_tag == 'lifi') return _forge_cat_lights;
	if (group_tag == 'mach' || group_tag == 'ctrl') return _forge_cat_barriers_devices;
	if (group_tag == 'effe') return _forge_cat_effects;
	if (group_tag == 'deca') return _forge_cat_decals;
	return _forge_cat_scenery;
}

int forge_import_tags_batch_to_palette(
	uint32_t const *group_tags,
	char const *const *tag_paths,
	char const *source_map,
	char const *source_file,
	uint32_t source_format,
	int count)
{
	enum { MAX_IMPORT_ROWS = 512, LINE_CAP = 1024 };
	FILE *f;
	char *existing;
	int ex_cnt = 0, i, k, added = 0;

	if (!group_tags || !tag_paths || count <= 0)
		return 0;

	existing = (char *)malloc((size_t)MAX_IMPORT_ROWS * (size_t)LINE_CAP);
	if (!existing)
		return 0;
	memset(existing, 0, (size_t)MAX_IMPORT_ROWS * (size_t)LINE_CAP);

#ifdef _WIN32
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif

	f = fopen("OpenForge/cached_tags/imported_tags.txt", "r");
	if (f)
	{
		while (ex_cnt < MAX_IMPORT_ROWS && fgets(existing + (size_t)ex_cnt * LINE_CAP, LINE_CAP, f))
		{
			char *row = existing + (size_t)ex_cnt * LINE_CAP;
			size_t ll = strlen(row);
			while (ll > 0 && (row[ll - 1] == '\r' || row[ll - 1] == '\n'))
				row[--ll] = '\0';
			if (row[0] == '#' || !row[0])
				continue;
			ex_cnt++;
		}
		fclose(f);
	}

	for (k = 0; k < count && ex_cnt < MAX_IMPORT_ROWS; k++)
	{
		uint32_t g = group_tags[k];
		char const *tp = tag_paths[k];
		int found = 0;
		if (!tp || !tp[0])
			continue;
		for (i = 0; i < ex_cnt; i++)
		{
			uint32_t eg = 0;
			char ep[256] = "";
			if (sscanf(existing + (size_t)i * LINE_CAP, "%x|%*d|%255[^|]", &eg, ep) == 2 &&
				eg == g && _stricmp(ep, tp) == 0)
			{
				found = 1;
				break;
			}
		}
		if (!found)
		{
			uint8_t cat = forge_import_cat_for_group(g);
			snprintf(existing + (size_t)ex_cnt * LINE_CAP, LINE_CAP, "%08x|%d|%s|%s|%s|%u",
				g, (int)cat, tp,
				(source_map && source_map[0]) ? source_map : "stock",
				(source_file && source_file[0]) ? source_file : "maps",
				source_format);
			ex_cnt++;
			added++;
		}
	}

	if (added > 0)
	{
		f = fopen("OpenForge/cached_tags/imported_tags.txt", "w");
		if (f)
		{
			fprintf(f, "# OpenForge cross-map imported palette tags\n");
			for (i = 0; i < ex_cnt; i++)
				fprintf(f, "%s\n", existing + (size_t)i * LINE_CAP);
			fclose(f);
		}
		forge_runtime_reload_catalogs();
	}

	free(existing);
	return 1;
}

int forge_import_tag_to_palette(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map,
	char const *source_file,
	uint32_t source_format)
{
	if (!tag_path || !tag_path[0])
		return 0;
	return forge_import_tags_batch_to_palette(&group_tag, &tag_path, source_map, source_file, source_format, 1);
}

#ifdef _WIN32
int __stdcall CreateDirectoryA(char const *lpPathName, void *lpSecurityAttributes);
#endif

static int is_xbox_version5_map_file(char const *map_path)
{
	FILE *fp = fopen(map_path, "rb");
	uint32_t hdr[2];
	if (!fp)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr))
	{
		fclose(fp);
		return 0;
	}
	fclose(fp);
	return (hdr[0] == 0x68656164u /* 'head' */ && hdr[1] == 5u) ? 1 : 0;
}

static int ensure_xbox_map_decompressed_cache(
	char const *map_path,
	char *out_cache_path,
	size_t out_cache_sz);

int forge_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz)
{
	if (!map_path || !map_path[0] || !out_path || out_sz == 0)
		return 0;
	if (is_xbox_version5_map_file(map_path))
		return ensure_xbox_map_decompressed_cache(map_path, out_path, out_sz);
	snprintf(out_path, out_sz, "%s", map_path);
	return 1;
}

/*
 * Checks if a pre-existing decompressed Xbox cache file already exists for `map_path`
 * in OpenCE's Xbox hard-drive cache (z:\cache000.map..z:\cache005.map or z:\cache_donor.map)
 * or if `map_path` itself is already uncompressed on disk.
 * If not, decompresses the Xbox v5 map payload using zlib into OpenCE's z:\cache_donor.map.
 */
static int ensure_xbox_map_decompressed_cache(
	char const *map_path,
	char *out_cache_path,
	size_t out_cache_sz)
{
	FILE *in_fp;
	uint8_t hdr[2048];
	uint32_t head_magic, map_version, decomp_len, tag_off, tag_sz;
	char map_internal_name[36];
	int slot;

	if (!map_path || !map_path[0] || !out_cache_path || out_cache_sz == 0)
		return 0;
	out_cache_path[0] = 0;

	in_fp = fopen(map_path, "rb");
	if (!in_fp)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), in_fp) != sizeof(hdr))
	{
		fclose(in_fp);
		return 0;
	}

	head_magic = *(uint32_t const *)(hdr + 0x00);
	map_version = *(uint32_t const *)(hdr + 0x04);
	decomp_len = *(uint32_t const *)(hdr + 0x08);
	tag_off = *(uint32_t const *)(hdr + 0x10);
	tag_sz = *(uint32_t const *)(hdr + 0x14);
	memset(map_internal_name, 0, sizeof(map_internal_name));
	memcpy(map_internal_name, hdr + 0x20, 31);

	if (head_magic != 0x68656164u || map_version != 5u ||
		tag_off < 2048u || tag_sz < 64u || tag_sz > 64u * 1024u * 1024u)
	{
		fclose(in_fp);
		return 0;
	}

	/* 1. Check SharedForge/xbox_cache/<map>.map (or local OpenForge/cached_tags/xbox_cache/<map>.map)
	 * or OpenCE's Xbox hard-drive cache (z:\cache000.map .. z:\cache005.map or z:\cache_donor.map)
	 * to reuse existing decompressed Xbox maps without duplicating! */
	for (slot = -1; slot <= 6; slot++)
	{
		char z_xbox[64];
		char z_path[512];
		FILE *zf;
		if (slot == -1)
		{
			char const *sr = openforge_shared_root();
			if (!map_internal_name[0])
				continue;
			if (_stricmp(sr, "OpenForge") == 0)
				snprintf(z_path, sizeof(z_path), "OpenForge/cached_tags/xbox_cache/%s.map", map_internal_name);
			else
				snprintf(z_path, sizeof(z_path), "%s/xbox_cache/%s.map", sr, map_internal_name);
		}
		else
		{
			if (slot < 6)
				snprintf(z_xbox, sizeof(z_xbox), "z:\\cache00%d.map", slot);
			else
				snprintf(z_xbox, sizeof(z_xbox), "z:\\cache_donor.map");
			platform_translate_path(z_xbox, z_path, sizeof(z_path));
		}
		zf = fopen(z_path, "rb");
		if (zf)
		{
			uint8_t zhdr[2048];
			long zsz = 0;
			fseek(zf, 0, SEEK_END);
			zsz = ftell(zf);
			fseek(zf, 0, SEEK_SET);
			if (zsz >= (long)(tag_off + tag_sz) && fread(zhdr, 1, sizeof(zhdr), zf) == sizeof(zhdr))
			{
				if (*(uint32_t const *)(zhdr + 0x00) == 0x68656164u &&
					*(uint32_t const *)(zhdr + 0x04) == 5u &&
					*(uint32_t const *)(zhdr + 0x10) == tag_off &&
					*(uint32_t const *)(zhdr + 0x14) == tag_sz &&
					_strnicmp((char const *)(zhdr + 0x20), map_internal_name, 31) == 0)
				{
					fclose(zf);
					fclose(in_fp);
					snprintf(out_cache_path, out_cache_sz, "%s", z_path);
					return 1;
				}
			}
			fclose(zf);
		}
	}

	/* 2. Check if map_path itself is already uncompressed on disk; if so, read it directly in-place! */
	{
		long in_sz = 0;
		fseek(in_fp, 0, SEEK_END);
		in_sz = ftell(in_fp);
		if (decomp_len >= tag_off + tag_sz && in_sz >= (long)decomp_len)
		{
			uint32_t tag_sig = 0;
			if (fseek(in_fp, (long)(tag_off + 0x20u), SEEK_SET) == 0 &&
				fread(&tag_sig, 4, 1, in_fp) == 1 &&
				tag_sig == 0x626C616Du /* 'blam' */)
			{
				fclose(in_fp);
				snprintf(out_cache_path, out_cache_sz, "%s", map_path);
				return 1;
			}
		}
		fseek(in_fp, 2048L, SEEK_SET);
	}

	/* 3. Stream-decompress the Xbox v5 map into SharedForge/xbox_cache/<stem>.map (or OpenForge/cached_tags/xbox_cache/<stem>.map when standalone) */
	if (map_internal_name[0])
	{
		char const *sr = openforge_shared_root();
		char xc_dir[512];
		if (_stricmp(sr, "OpenForge") == 0)
		{
			CreateDirectoryA("OpenForge", NULL);
			CreateDirectoryA("OpenForge/cached_tags", NULL);
			snprintf(xc_dir, sizeof(xc_dir), "OpenForge/cached_tags/xbox_cache");
		}
		else
		{
			CreateDirectoryA(sr, NULL);
			snprintf(xc_dir, sizeof(xc_dir), "%s/xbox_cache", sr);
		}
		CreateDirectoryA(xc_dir, NULL);
		snprintf(out_cache_path, out_cache_sz, "%s/%s.map", xc_dir, map_internal_name);
	}
	else
	{
		platform_translate_path("z:\\cache_donor.map", out_cache_path, out_cache_sz);
	}
	{
		FILE *tmp_out = fopen(out_cache_path, "wb");
		z_stream strm;
		uint8_t *in_chunk;
		uint8_t *out_chunk;
		size_t const chunk_sz = 262144u;
		int zret = Z_OK;
		int decomp_ok = 0;

		if (!tmp_out)
		{
			fclose(in_fp);
			return 0;
		}
		fwrite(hdr, 1, sizeof(hdr), tmp_out);

		in_chunk = (uint8_t *)malloc(chunk_sz);
		out_chunk = (uint8_t *)malloc(chunk_sz);
		memset(&strm, 0, sizeof(strm));
		if (in_chunk && out_chunk && inflateInit(&strm) == Z_OK)
		{
			decomp_ok = 1;
			do
			{
				strm.avail_in = (uInt)fread(in_chunk, 1, chunk_sz, in_fp);
				if (ferror(in_fp))
				{
					decomp_ok = 0;
					break;
				}
				if (strm.avail_in == 0)
					break;
				strm.next_in = in_chunk;
				do
				{
					size_t have;
					strm.avail_out = (uInt)chunk_sz;
					strm.next_out = out_chunk;
					zret = inflate(&strm, Z_NO_FLUSH);
					if (zret == Z_NEED_DICT || zret == Z_DATA_ERROR || zret == Z_MEM_ERROR)
					{
						decomp_ok = 0;
						break;
					}
					have = chunk_sz - (size_t)strm.avail_out;
					if (have > 0 && fwrite(out_chunk, 1, have, tmp_out) != have)
					{
						decomp_ok = 0;
						break;
					}
					if (s_forge_loading_active && s_forge_loading_map_span > 0.0f)
					{
						unsigned long now_ms = system_milliseconds();
						if (now_ms - s_forge_loading_last_ms >= 15u)
						{
							float map_frac = (decomp_len > 2048u)
								? ((float)strm.total_out / (float)(decomp_len - 2048u))
								: 0.5f;
							if (map_frac < 0.0f) map_frac = 0.0f;
							if (map_frac > 0.99f) map_frac = 0.99f;
							forge_xbox_loading_screen_render_frame(
								s_forge_loading_map_base + map_frac * s_forge_loading_map_span);
						}
					}
				} while (strm.avail_out == 0);
			} while (decomp_ok && zret != Z_STREAM_END);
			inflateEnd(&strm);
		}
		free(in_chunk);
		free(out_chunk);
		fclose(tmp_out);
		fclose(in_fp);

		if (!decomp_ok)
		{
			remove(out_cache_path);
			out_cache_path[0] = 0;
			return 0;
		}
	}
	return 1;
}

extern void openforge_debug_init(void);
extern void openforge_debug_shutdown(void);
static int forge_ensure_sentinel_ocetags_extracted(void);

void forge_runtime_init(void)
{
	static int s_debug_hooked = 0;
	if (!s_debug_hooked)
	{
		s_debug_hooked = 1;
		openforge_debug_init();
		atexit(openforge_debug_shutdown);
	}
	if (g_forge.initialized)
		return;
	memset(&g_forge, 0, sizeof(g_forge));
	g_forge.route_follow_live_index = -1;
	g_forge.initialized = 1;
	g_forge.mode = _forge_mode_play;
	g_forge.active_modal = _forge_modal_none;
	g_forge.current_category = _forge_cat_vehicles;
	g_forge.snap_mode = _forge_snap_15_deg;
	g_forge.ai_team_mode = _forge_ai_team_enemy_covenant;
	g_forge.cam_speed = 12.0f;
	g_forge.grabbed_object_index = NONE;
	g_forge.grabbed_live_index = -1;
	g_forge.hovered_object_index = NONE;
	g_forge.hovered_live_index = -1;
	g_forge.grab_distance = 5.0f;
	snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "forge_custom_arena");
	g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);

#if FORGE_HOST_FILES
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/custom_tags", NULL);
#endif
	forge_controls_load();
	forge_ensure_sentinel_ocetags_extracted();
	tag_pack_request(FORGE_PACK);
	forge_runtime_reload_catalogs();
	forge_snap_points_load_all();
}

/*
 * NATIVE XBOX MAP TAG LOADER & .OCETAGS CUSTOM TAG LOADER
 * Default tags are loaded natively from Xbox maps (using OpenCE's exact tag
 * schema & hardware vertex/triangle/texture registration).
 * Extra custom tags are loaded natively from .ocetags in custom_tags/.
*/

#define FORGE_MAX_HW_PARTS       48
#define FORGE_MAX_DYNAMIC_TAGS   256
#define FORGE_MAX_DYN_SOUND_PERMS 4096
#define FORGE_MAX_DONOR_PHYS_BYTES (256u * 1024u * 1024u)
#define FORGE_MAX_DONOR_HEAP_BYTES (192u * 1024u * 1024u)

struct forge_hw_part
{
	struct vertex_buffer vertex_buffer;
	struct triangle_buffer triangle_buffer;
	char shader_hint[128];
	float u_scale;
	float v_scale;
	/* (the marker meshes': what the buffers above were copied from) */
	void *source_vertices;
	void *source_triangles;
};

struct forge_dynamic_tag_entry
{
	uint32_t group_tag;
	char tag_path[256];
	long definition_index;
	float bounding_radius;
	int part_count;
	struct forge_hw_part parts[FORGE_MAX_HW_PARTS];
};

static int forge_float_is_finite(float x)
{
	return (x == x && x > -3.4e38f && x < 3.4e38f) ? 1 : 0;
}

static int forge_donor_budget_try_reserve(size_t *io_used, size_t limit, size_t req_bytes)
{
	if (!io_used)
		return 0;
	if (req_bytes > limit || *io_used > limit - req_bytes)
		return 0;
	*io_used += req_bytes;
	return 1;
}

struct forge_dyn_tags_state
{
	void *saved_base_instances;
	long saved_base_count;
	void *allocated_instances;
	long allocated_capacity;
	int count;
	struct forge_dynamic_tag_entry entries[FORGE_MAX_DYNAMIC_TAGS];
};
FORGE_HEAP_STATIC(struct forge_dyn_tags_state, s_dyn_tags)
#define s_dyn_tags FORGE_HEAP(s_dyn_tags)

static struct
{
	int count;
	int cap;
	void **ptrs;
	size_t total_bytes;
} s_forge_phys_allocs;

static struct
{
	int count;
	struct sound_permutation const *perms[FORGE_MAX_DYN_SOUND_PERMS];
} s_dyn_sound_perms;

static struct
{
	int count;
	int capacity;
	void **ptrs;
	size_t total_bytes;
} s_forge_heap_allocs;

static struct
{
	int count;
	int cap;
	D3DBaseTexture **ptrs;
} s_forge_d3d_textures;

static struct
{
	int count;
	int cap;
	struct vertex_buffer **ptrs;
} s_forge_vb_list;

static struct
{
	int count;
	int cap;
	struct triangle_buffer **ptrs;
} s_forge_tb_list;

static void forge_track_ptr(void ***io_ptrs, int *io_count, int *io_cap, void *ptr)
{
	int i;
	if (!ptr)
		return;
	for (i = 0; i < *io_count; i++)
	{
		if ((*io_ptrs)[i] == ptr)
			return;
	}
	if (*io_count >= *io_cap)
	{
		int new_cap = (*io_cap > 0) ? (*io_cap * 2) : 256;
		void **grown = (void **)realloc(*io_ptrs, (size_t)new_cap * sizeof(void *));
		if (!grown)
			return;
		*io_ptrs = grown;
		*io_cap = new_cap;
	}
	(*io_ptrs)[(*io_count)++] = ptr;
}

static void forge_track_d3d_texture(D3DBaseTexture *tex)
{
	forge_track_ptr((void ***)&s_forge_d3d_textures.ptrs, &s_forge_d3d_textures.count, &s_forge_d3d_textures.cap, tex);
}

static void forge_track_vb(struct vertex_buffer *vb)
{
	forge_track_ptr((void ***)&s_forge_vb_list.ptrs, &s_forge_vb_list.count, &s_forge_vb_list.cap, vb);
}

static void forge_track_tb(struct triangle_buffer *tb)
{
	forge_track_ptr((void ***)&s_forge_tb_list.ptrs, &s_forge_tb_list.count, &s_forge_tb_list.cap, tb);
}

static void *forge_rt_track_alloc(void *p)
{
	if (!p)
		return NULL;
	if (s_forge_heap_allocs.count >= s_forge_heap_allocs.capacity)
	{
		int new_cap = s_forge_heap_allocs.capacity ? (s_forge_heap_allocs.capacity * 2) : 256;
		void **grown = (void **)realloc(s_forge_heap_allocs.ptrs, (size_t)new_cap * sizeof(void *));
		if (!grown)
			return p;
		s_forge_heap_allocs.ptrs = grown;
		s_forge_heap_allocs.capacity = new_cap;
	}
	s_forge_heap_allocs.ptrs[s_forge_heap_allocs.count++] = p;
	return p;
}

static void *forge_session_calloc(size_t bytes)
{
	size_t alloc_sz = (bytes > 0u) ? bytes : 1u;
	void *p;
	if (!forge_donor_budget_try_reserve(&s_forge_heap_allocs.total_bytes, FORGE_MAX_DONOR_HEAP_BYTES, alloc_sz))
	{
		forge_set_status("Forge donor memory budget reached");
		return NULL;
	}
	p = calloc(1, alloc_sz);
	if (!p)
	{
		s_forge_heap_allocs.total_bytes -= alloc_sz;
		return NULL;
	}
	if (s_forge_heap_allocs.count >= s_forge_heap_allocs.capacity)
	{
		int new_cap = (s_forge_heap_allocs.capacity > 0) ? (s_forge_heap_allocs.capacity * 2) : 512;
		void **grown = (void **)realloc(s_forge_heap_allocs.ptrs, (size_t)new_cap * sizeof(void *));
		if (grown)
		{
			s_forge_heap_allocs.ptrs = grown;
			s_forge_heap_allocs.capacity = new_cap;
		}
	}
	if (s_forge_heap_allocs.count < s_forge_heap_allocs.capacity)
	{
		s_forge_heap_allocs.ptrs[s_forge_heap_allocs.count++] = p;
		return p;
	}
	free(p);
	s_forge_heap_allocs.total_bytes -= alloc_sz;
	return NULL;
}

static void forge_rt_untrack_and_free(void *p)
{
	int i;
	if (!p)
		return;
	for (i = s_forge_heap_allocs.count - 1; i >= 0; i--)
	{
		if (s_forge_heap_allocs.ptrs[i] == p)
		{
			s_forge_heap_allocs.ptrs[i] = s_forge_heap_allocs.ptrs[--s_forge_heap_allocs.count];
			break;
		}
	}
	free(p);
}

static void forge_rt_free_tracked_allocs(void)
{
	int i;
	for (i = 0; i < s_forge_heap_allocs.count; i++)
	{
		if (s_forge_heap_allocs.ptrs[i])
			free(s_forge_heap_allocs.ptrs[i]);
	}
	free(s_forge_heap_allocs.ptrs);
	s_forge_heap_allocs.ptrs = NULL;
	s_forge_heap_allocs.count = 0;
	s_forge_heap_allocs.capacity = 0;
	s_forge_heap_allocs.total_bytes = 0;
}

static void *forge_phys_alloc(size_t bytes)
{
	void *p;
	size_t alloc_sz = (bytes > 64u) ? bytes : 64u;
	if (forge_donor_budget_try_reserve(&s_forge_phys_allocs.total_bytes, FORGE_MAX_DONOR_PHYS_BYTES, alloc_sz))
	{
		p = XPhysicalAlloc((unsigned long)alloc_sz, (unsigned long)-1, 0, PAGE_READWRITE);
		if (p)
		{
			memset(p, 0, alloc_sz);
			if (s_forge_phys_allocs.count >= s_forge_phys_allocs.cap)
			{
				int new_cap = (s_forge_phys_allocs.cap > 0) ? (s_forge_phys_allocs.cap * 2) : 512;
				void **grown = (void **)realloc(s_forge_phys_allocs.ptrs, (size_t)new_cap * sizeof(void *));
				if (grown)
				{
					s_forge_phys_allocs.ptrs = grown;
					s_forge_phys_allocs.cap = new_cap;
				}
			}
			if (s_forge_phys_allocs.count < s_forge_phys_allocs.cap)
			{
				s_forge_phys_allocs.ptrs[s_forge_phys_allocs.count++] = p;
				return p;
			}
			XPhysicalFree(p);
		}
		s_forge_phys_allocs.total_bytes -= alloc_sz;
	}
	return forge_session_calloc(alloc_sz);
}

struct forge_donor_import_cache_entry
{
	uint64_t map_hash;
	int32_t src_abs_idx;
	long reg_grp;
	long runtime_handle;
	unsigned usage;
};

static struct
{
	int count;
	int cap;
	struct forge_donor_import_cache_entry *entries;
} s_donor_import_cache;

static uint64_t forge_donor_map_path_hash(char const *map_path)
{
	uint64_t h = 14695981039346656037ULL;
	unsigned char c;
	if (!map_path)
		return h;
	while ((c = (unsigned char)*map_path++) != 0)
	{
		if (c == '\\')
			c = '/';
		else if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c + ('a' - 'A'));
		h ^= (uint64_t)c;
		h *= 1099511628211ULL;
	}
	return h;
}

static long forge_donor_import_cache_find(uint64_t map_hash, int32_t src_abs_idx, long reg_grp, unsigned *out_usage)
{
	int i;
	for (i = 0; i < s_donor_import_cache.count; i++)
	{
		struct forge_donor_import_cache_entry const *e = &s_donor_import_cache.entries[i];
		if (e->map_hash == map_hash && e->src_abs_idx == src_abs_idx && e->reg_grp == reg_grp &&
			e->runtime_handle != NONE && (long)tag_get_group_tag(e->runtime_handle) == reg_grp)
		{
			if (out_usage)
				*out_usage = e->usage;
			return e->runtime_handle;
		}
	}
	return NONE;
}

static void forge_donor_import_cache_add(uint64_t map_hash, int32_t src_abs_idx, long reg_grp, long runtime_handle, unsigned usage)
{
	int i;
	if (runtime_handle == NONE)
		return;
	for (i = 0; i < s_donor_import_cache.count; i++)
	{
		struct forge_donor_import_cache_entry *e = &s_donor_import_cache.entries[i];
		if (e->map_hash == map_hash && e->src_abs_idx == src_abs_idx && e->reg_grp == reg_grp)
		{
			e->runtime_handle = runtime_handle;
			e->usage = usage;
			return;
		}
	}
	if (s_donor_import_cache.count >= s_donor_import_cache.cap)
	{
		int new_cap = (s_donor_import_cache.cap > 0) ? (s_donor_import_cache.cap * 2) : 256;
		struct forge_donor_import_cache_entry *grown = (struct forge_donor_import_cache_entry *)realloc(
			s_donor_import_cache.entries, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return;
		s_donor_import_cache.entries = grown;
		s_donor_import_cache.cap = new_cap;
	}
	s_donor_import_cache.entries[s_donor_import_cache.count].map_hash = map_hash;
	s_donor_import_cache.entries[s_donor_import_cache.count].src_abs_idx = src_abs_idx;
	s_donor_import_cache.entries[s_donor_import_cache.count].reg_grp = reg_grp;
	s_donor_import_cache.entries[s_donor_import_cache.count].runtime_handle = runtime_handle;
	s_donor_import_cache.entries[s_donor_import_cache.count].usage = usage;
	s_donor_import_cache.count++;
}

int openforge_has_dynamic_donor_tags(void)
{
	return (s_dyn_tags.count > 0) ? 1 : 0;
}

static void forge_register_dyn_sound_perm(struct sound_permutation const *perm)
{
	int i;
	if (!perm || !perm->samples.address || perm->samples.size <= 0)
		return;
	for (i = 0; i < s_dyn_sound_perms.count; i++)
	{
		if (s_dyn_sound_perms.perms[i] == perm)
			return;
	}
	if (s_dyn_sound_perms.count < FORGE_MAX_DYN_SOUND_PERMS)
		s_dyn_sound_perms.perms[s_dyn_sound_perms.count++] = perm;
}

boolean mod_sounds_read(
	struct sound_permutation const *permutation,
	void *buffer)
{
	int i;
	if (permutation && buffer)
	{
		for (i = 0; i < s_dyn_sound_perms.count; i++)
		{
			if (s_dyn_sound_perms.perms[i] == permutation &&
				permutation->samples.address &&
				permutation->samples.size > 0)
			{
				memcpy(buffer, permutation->samples.address, (size_t)permutation->samples.size);
				return TRUE;
			}
		}
	}
	return orig_mod_sounds_read(permutation, buffer);
}

extern short orig_custom_edition_part_palette(struct vertex_buffer const *vertex_buffer, byte const **nodes);

struct forge_dyn_part_palette
{
	struct vertex_buffer const *vertex_buffer;
	uint8_t node_count;
	uint8_t nodes[MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART];
};
static struct forge_dyn_part_palette s_dyn_part_palettes[2048];
static int s_dyn_part_palette_count = 0;

static void forge_register_dyn_part_palette(
	struct vertex_buffer const *vb,
	uint8_t node_count,
	uint8_t const *nodes)
{
	int i;
	if (!vb || !nodes || node_count == 0 || node_count > MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
		return;
	for (i = 0; i < s_dyn_part_palette_count; i++)
	{
		if (s_dyn_part_palettes[i].vertex_buffer == vb)
		{
			s_dyn_part_palettes[i].node_count = node_count;
			memcpy(s_dyn_part_palettes[i].nodes, nodes, node_count);
			return;
		}
	}
	if (s_dyn_part_palette_count < (int)(sizeof(s_dyn_part_palettes) / sizeof(s_dyn_part_palettes[0])))
	{
		struct forge_dyn_part_palette *p = &s_dyn_part_palettes[s_dyn_part_palette_count++];
		p->vertex_buffer = vb;
		p->node_count = node_count;
		memcpy(p->nodes, nodes, node_count);
	}
}

short custom_edition_part_palette(
	struct vertex_buffer const *vertex_buffer,
	byte const **nodes)
{
	int i;
	short n = orig_custom_edition_part_palette(vertex_buffer, nodes);
	if (n > 0)
		return n;
	if (!vertex_buffer || !nodes)
		return 0;
	for (i = 0; i < s_dyn_part_palette_count; i++)
	{
		if (s_dyn_part_palettes[i].vertex_buffer == vertex_buffer)
		{
			*nodes = s_dyn_part_palettes[i].nodes;
			return (short)s_dyn_part_palettes[i].node_count;
		}
	}
	return 0;
}

static void marker_meshes_dispose(void);

static int s_marker_meshes_loaded_flag = 0;
static long s_avatar_bipd_handle[2] = { NONE, NONE };
static int s_avatar_resolved[2] = { 0, 0 };
static char s_avatar_donor_name[2][32] = { "BASE MAP", "CAMPAIGN CACHE" };
static int s_sentinel_boot_checked = 0;
static int s_sentinel_avail_cached = -1;
static int s_local_monitor_drawn_this_frame = 0;
static int s_mcc_hud_active = 0;

static void forge_reset_flyable_donors(void);

void forge_runtime_on_map_unload(void)
{
	int i;
	s_mcc_hud_active = 0;
	forge_reset_flyable_donors();
	/* Dispose converted D3D8 vertex/index buffers and marker meshes BEFORE freeing tag/physical buffers */
	custom_edition_injected_models_dispose();
	marker_meshes_dispose();
	s_marker_meshes_loaded_flag = 0;

	/* Release tracked GPU/D3D wrappers BEFORE freeing underlying physical/heap backing memory. */
	for (i = 0; i < s_forge_d3d_textures.count; i++)
	{
		D3DBaseTexture *tex = s_forge_d3d_textures.ptrs[i];
		if (tex)
		{
			D3DResource_BlockUntilNotBusy((D3DResource *)tex);
			IDirect3DBaseTexture8_Release(tex);
		}
	}
	free(s_forge_d3d_textures.ptrs);
	s_forge_d3d_textures.ptrs = NULL;
	s_forge_d3d_textures.count = 0;
	s_forge_d3d_textures.cap = 0;

	for (i = 0; i < s_forge_vb_list.count; i++)
	{
		if (s_forge_vb_list.ptrs[i])
			rasterizer_vertex_buffer_delete(s_forge_vb_list.ptrs[i]);
	}
	free(s_forge_vb_list.ptrs);
	s_forge_vb_list.ptrs = NULL;
	s_forge_vb_list.count = 0;
	s_forge_vb_list.cap = 0;

	for (i = 0; i < s_forge_tb_list.count; i++)
	{
		if (s_forge_tb_list.ptrs[i])
			rasterizer_triangle_buffer_delete(s_forge_tb_list.ptrs[i]);
	}
	free(s_forge_tb_list.ptrs);
	s_forge_tb_list.ptrs = NULL;
	s_forge_tb_list.count = 0;
	s_forge_tb_list.cap = 0;

	for (i = 0; i < s_forge_phys_allocs.count; i++)
	{
		if (s_forge_phys_allocs.ptrs[i])
			XPhysicalFree(s_forge_phys_allocs.ptrs[i]);
	}
	free(s_forge_phys_allocs.ptrs);
	s_forge_phys_allocs.ptrs = NULL;
	s_forge_phys_allocs.count = 0;
	s_forge_phys_allocs.cap = 0;
	s_forge_phys_allocs.total_bytes = 0;
	s_dyn_sound_perms.count = 0;
	s_dyn_part_palette_count = 0;
	s_avatar_bipd_handle[0] = NONE;
	s_avatar_bipd_handle[1] = NONE;
	s_avatar_resolved[0] = 0;
	s_avatar_resolved[1] = 0;
	s_sentinel_avail_cached = -1;
	s_local_monitor_drawn_this_frame = 0;

	if (s_dyn_tags.saved_base_instances)
	{
		cache_files_set_tag_instances(s_dyn_tags.saved_base_instances, s_dyn_tags.saved_base_count);
		s_dyn_tags.saved_base_instances = NULL;
		s_dyn_tags.saved_base_count = 0;
	}
	if (s_dyn_tags.allocated_instances)
	{
		free(s_dyn_tags.allocated_instances);
		s_dyn_tags.allocated_instances = NULL;
	}
	s_dyn_tags.allocated_capacity = 0;
	s_dyn_tags.count = 0;
	free(s_donor_import_cache.entries);
	s_donor_import_cache.entries = NULL;
	s_donor_import_cache.count = 0;
	s_donor_import_cache.cap = 0;
	openforge_blam_reset_runtime_cache();
	forge_rt_free_tracked_allocs();
	forge_pack_donor_close();
	{
		char donor_cache[512];
		platform_translate_path("z:\\cache_donor.map", donor_cache, sizeof(donor_cache));
		remove(donor_cache);
	}
}

static void build_hw_part_from_arrays(
	struct forge_hw_part *dst_part,
	uint8_t *uncomp_verts,
	int32_t vtx_count,
	uint8_t const *idx_bytes,
	int32_t tri_count,
	char const *shader_hint,
	float scale_factor,
	float z_offset)
{
	uint32_t uncomp_sz;
	uint32_t comp_sz;
	uint32_t idx_sz;
	void *hw_verts;
	void *hw_tris;
	int v, c;

	/* Strip trailing 0xFFFF padding indices (from .gbxmodel 3-index model_triangle blocks) */
	if (idx_bytes && vtx_count >= 3)
	{
		uint16_t const *raw_idx = (uint16_t const *)idx_bytes;
		while (tri_count > 1 && raw_idx[tri_count + 1] >= (uint16_t)vtx_count)
			tri_count--;
	}
	if (vtx_count < 3 || tri_count < 1)
		return;

	uncomp_sz = (uint32_t)vtx_count * 68u;
	comp_sz = (uint32_t)vtx_count * 32u;
	idx_sz = ((uint32_t)tri_count + 2u) * 2u;

	for (v = 0; v < vtx_count; v++)
	{
		uint8_t *vp = uncomp_verts + (uint32_t)v * 68u;
		if (scale_factor != 1.0f || z_offset != 0.0f)
		{
			*(float *)(vp + 0) *= scale_factor;
			*(float *)(vp + 4) *= scale_factor;
			*(float *)(vp + 8) = (*(float *)(vp + 8) * scale_factor) + z_offset;
		}
		for (c = 0; c < 9; c++)
		{
			float val = *(float *)(vp + 12 + c * 4);
			if (!(val >= -1.0f && val <= 1.0f))
				*(float *)(vp + 12 + c * 4) = (c % 3 == 0) ? 1.0f : 0.0f;
		}
		*(int16_t *)(vp + 56) = 0;
		*(int16_t *)(vp + 58) = 0;
		*(float *)(vp + 60) = 1.0f;
		*(float *)(vp + 64) = 0.0f;
	}

	/* (in the heap: the buffers below copy them into contiguous memory) */
	hw_verts = malloc(comp_sz);
	hw_tris = malloc(idx_sz);
	if (!hw_verts || !hw_tris)
	{
		free(hw_verts);
		free(hw_tris);
		return;
	}

	memset(dst_part, 0, sizeof(*dst_part));
	dst_part->source_vertices = hw_verts;
	dst_part->source_triangles = hw_tris;
	dst_part->u_scale = 1.0f;
	dst_part->v_scale = 1.0f;
	if (shader_hint && shader_hint[0])
	{
		char const *bar1 = strchr(shader_hint, '|');
		char const *bar2 = bar1 ? strchr(bar1 + 1, '|') : NULL;
		if (bar2)
		{
			float us = 1.0f, vs = 1.0f;
			size_t copy_len = (size_t)(bar2 - shader_hint);
			if (copy_len >= sizeof(dst_part->shader_hint))
				copy_len = sizeof(dst_part->shader_hint) - 1;
			memcpy(dst_part->shader_hint, shader_hint, copy_len);
			dst_part->shader_hint[copy_len] = '\0';
			if (sscanf(bar2 + 1, "%f,%f", &us, &vs) == 2)
			{
				if (us > 0.0001f && us < 10000.0f)
					dst_part->u_scale = us;
				if (vs > 0.0001f && vs < 10000.0f)
					dst_part->v_scale = vs;
			}
		}
		else
		{
			snprintf(dst_part->shader_hint, sizeof(dst_part->shader_hint), "%s", shader_hint);
		}
	}

	rasterizer_geometry_compress_vertices(
		_rasterizer_vertex_type_model_uncompressed,
		vtx_count,
		hw_verts,
		(long)comp_sz,
		uncomp_verts,
		(long)uncomp_sz);
	memcpy(hw_tris, idx_bytes, idx_sz);
	{
		uint16_t *tris_u16 = (uint16_t *)hw_tris;
		int32_t total_idx = tri_count + 2;
		int32_t k;
		for (k = 0; k < total_idx; k++)
		{
			if (tris_u16[k] >= (uint16_t)vtx_count)
				tris_u16[k] = (k > 0 && tris_u16[k - 1] < (uint16_t)vtx_count) ? tris_u16[k - 1] : 0u;
		}
	}

	rasterizer_vertex_buffer_new(
		&dst_part->vertex_buffer,
		_rasterizer_vertex_type_model_compressed,
		vtx_count,
		hw_verts,
		(long)comp_sz);

	rasterizer_triangle_buffer_new(
		&dst_part->triangle_buffer,
		_triangle_buffer_type_precompiled_strip,
		tri_count,
		hw_tris);
}

static int load_hw_parts_from_ftag_file(
	char const *ftag_path,
	struct forge_hw_part *out_parts,
	int max_parts,
	int *out_part_count,
	float *out_radius,
	float scale_factor,
	float z_offset)
{
	FILE *f = fopen(ftag_path, "rb");
	char magic[4];
	uint32_t version = 0, grp = 0, part_count = 0, p;
	float radius = 1.5f;
	char tag_name[256];

	if (!f)
		return 0;
	if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "FTAG", 4) != 0)
	{
		fclose(f);
		return 0;
	}
	if (fread(&version, 4, 1, f) != 1 || version != 1 ||
		fread(&grp, 4, 1, f) != 1 ||
		fread(&radius, 4, 1, f) != 1 ||
		fread(tag_name, 1, 256, f) != 256 ||
		fread(&part_count, 4, 1, f) != 1)
	{
		fclose(f);
		return 0;
	}

	*out_part_count = 0;
	if (out_radius)
		*out_radius = (radius > 0.1f && radius < 100.0f) ? radius : 1.5f;

	for (p = 0; p < part_count && *out_part_count < max_parts; p++)
	{
		int32_t vtx_count = 0, tri_count = 0;
		char shader_hint[128];
		uint32_t uncomp_sz, idx_sz;
		uint8_t *uncomp_verts;
		uint8_t *idx_bytes;

		if (fread(&vtx_count, 4, 1, f) != 1 ||
			fread(&tri_count, 4, 1, f) != 1 ||
			fread(shader_hint, 1, 128, f) != 128)
		{
			break;
		}
		if (vtx_count <= 0 || tri_count <= 0 || vtx_count > 32768 || tri_count > 32768)
			break;

		uncomp_sz = (uint32_t)vtx_count * 68u;
		idx_sz = ((uint32_t)tri_count + 2u) * 2u;
		uncomp_verts = (uint8_t *)malloc(uncomp_sz);
		idx_bytes = (uint8_t *)malloc(idx_sz);
		if (!uncomp_verts || !idx_bytes)
		{
			free(uncomp_verts);
			free(idx_bytes);
			break;
		}
		if (fread(uncomp_verts, 1, uncomp_sz, f) != uncomp_sz ||
			fread(idx_bytes, 1, idx_sz, f) != idx_sz)
		{
			free(uncomp_verts);
			free(idx_bytes);
			break;
		}

		build_hw_part_from_arrays(
			&out_parts[(*out_part_count)++],
			uncomp_verts,
			vtx_count,
			idx_bytes,
			tri_count,
			shader_hint,
			scale_factor,
			z_offset);

		free(uncomp_verts);
		free(idx_bytes);
	}

	fclose(f);
	return (*out_part_count > 0) ? 1 : 0;
}

long forge_append_runtime_tag_instance(
	long group_tag,
	long parent0,
	long parent1,
	char const *tag_path,
	void *base_address)
{
	long existing_count = 0;
	struct forge_cache_file_tag_instance *instances;
	struct forge_cache_file_tag_instance *buf;
	long max_salt = 0xE174;
	long i, new_abs_idx, new_tag_index;
	char *name_copy;

	instances = (struct forge_cache_file_tag_instance *)cache_files_tag_instances(&existing_count);
	if (!instances || existing_count <= 0 || existing_count >= 65000)
		return NONE;

	if (!s_dyn_tags.saved_base_instances)
	{
		s_dyn_tags.saved_base_instances = instances;
		s_dyn_tags.saved_base_count = existing_count;
	}

	name_copy = (char *)forge_session_calloc(strlen(tag_path) + 1u);
	if (!name_copy)
		return NONE;
	strcpy(name_copy, tag_path);

	buf = (struct forge_cache_file_tag_instance *)s_dyn_tags.allocated_instances;
	if (!buf || existing_count >= s_dyn_tags.allocated_capacity)
	{
		long new_cap = (s_dyn_tags.allocated_capacity > 0) ? (s_dyn_tags.allocated_capacity * 2) : (existing_count + 256);
		struct forge_cache_file_tag_instance *grown;
		if (new_cap <= existing_count)
			new_cap = existing_count + 256;
		if (new_cap > 65000)
			new_cap = 65000;
		grown = (struct forge_cache_file_tag_instance *)realloc(buf, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return NONE;
		if (!buf)
			memcpy(grown, instances, (size_t)existing_count * sizeof(*grown));
		buf = grown;
		s_dyn_tags.allocated_instances = buf;
		s_dyn_tags.allocated_capacity = new_cap;
	}

	for (i = 0; i < existing_count; i++)
	{
		if (buf[i].tag_index != NONE)
		{
			long s = (long)(((unsigned long)buf[i].tag_index >> 16) & 0x7FFFu);
			if (s > max_salt)
				max_salt = s;
		}
	}

	new_abs_idx = existing_count;
	new_tag_index = ((max_salt + 1) << 16) | (new_abs_idx & 0xFFFF);

	if (parent0 == NONE)
	{
		switch (group_tag)
		{
			case 'vehi':
			case 'bipd':
				parent0 = 'unit';
				parent1 = 'obje';
				break;
			case 'weap':
			case 'eqip':
			case 'garb':
				parent0 = 'item';
				parent1 = 'obje';
				break;
			case 'mach':
			case 'ctrl':
			case 'lifi':
				parent0 = 'devi';
				parent1 = 'obje';
				break;
			case 'scen':
			case 'proj':
			case 'ssce':
			case 'plac':
				parent0 = 'obje';
				parent1 = NONE;
				break;
			case 'soso':
			case 'senv':
			case 'schi':
			case 'scex':
			case 'sotr':
			case 'sgla':
			case 'smet':
			case 'swat':
			case 'spla':
				parent0 = 'shdr';
				parent1 = (long)NONE;
				break;
			default:
				break;
		}
	}

	memset(&buf[new_abs_idx], 0, sizeof(buf[new_abs_idx]));
	buf[new_abs_idx].group_tag = group_tag;
	buf[new_abs_idx].parent_group_tags[0] = parent0;
	buf[new_abs_idx].parent_group_tags[1] = parent1;
	buf[new_abs_idx].tag_index = new_tag_index;
	buf[new_abs_idx].name = name_copy;
	buf[new_abs_idx].base_address = base_address;

	cache_files_set_tag_instances(buf, existing_count + 1);
	return new_tag_index;
}

static long append_runtime_tag_instance(
	long group_tag,
	long parent0,
	long parent1,
	char const *tag_path,
	void *base_address)
{
	return forge_append_runtime_tag_instance(group_tag, parent0, parent1, tag_path, base_address);
}

long forge_runtime_register_tag_instance(
	long group_tag,
	long parent0,
	long parent1,
	char const *tag_path,
	void *base_address)
{
	return forge_append_runtime_tag_instance(group_tag, parent0, parent1, tag_path, base_address);
}

uint32_t forge_get_base_map_tag_count(void)
{
	long existing_count = 0;
	if (s_dyn_tags.saved_base_count > 0)
		return (uint32_t)s_dyn_tags.saved_base_count;
	if (cache_files_tag_instances(&existing_count) && existing_count > 0)
		return (uint32_t)existing_count;
	return 0;
}

static int forge_donor_inst_entry_offset(
	uint32_t inst_off,
	int32_t abs_idx,
	uint32_t tag_sz,
	uint32_t *out_off)
{
	uint64_t io;
	if (abs_idx < 0)
		return 0;
	io = (uint64_t)inst_off + (uint64_t)(uint32_t)abs_idx * 32ull;
	if (io + 32ull > (uint64_t)tag_sz)
		return 0;
	if (out_off)
		*out_off = (uint32_t)io;
	return 1;
}

static int forge_is_dynamic_donor_tag_index(
	int32_t tag_index,
	uint32_t base_count,
	int has_saved_base)
{
	uint32_t abs_idx;
	if (tag_index == NONE || !has_saved_base || base_count == 0u)
		return 0;
	abs_idx = (uint32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index);
	return (abs_idx >= base_count) ? 1 : 0;
}

int forge_validate_safe_object_tag(int32_t tag_index)
{
	long tag_count = 0;
	struct forge_cache_file_tag_instance const *instances;
	int32_t abs_idx;
	uint32_t grp;
	short expected_type = -1;
	struct _object_definition const *odef;

	if (tag_index == NONE)
		return 0;

	instances = (struct forge_cache_file_tag_instance const *)cache_files_tag_instances(&tag_count);
	if (!instances || tag_count <= 0)
		return 0;

	abs_idx = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index);
	if (abs_idx < 0 || abs_idx >= (int32_t)tag_count)
		return 0;
	if (instances[abs_idx].tag_index != tag_index || !instances[abs_idx].base_address)
		return 0;

	grp = (uint32_t)instances[abs_idx].group_tag;

	if (grp == 'bipd') expected_type = _object_type_biped;
	else if (grp == 'vehi') expected_type = _object_type_vehicle;
	else if (grp == 'weap') expected_type = _object_type_weapon;
	else if (grp == 'eqip') expected_type = _object_type_equipment;
	else if (grp == 'scen') expected_type = _object_type_scenery;
	else if (grp == 'mach') expected_type = _object_type_machine;
	else if (grp == 'ctrl') expected_type = _object_type_control;
	else if (grp == 'lifi') expected_type = _object_type_light_fixture;
	else return 0;

	odef = (struct _object_definition const *)instances[abs_idx].base_address;
	if (odef->type != expected_type)
		return 0;

	if (!forge_float_is_finite(odef->bounding_radius) ||
		!forge_float_is_finite(odef->render_bounding_radius) ||
		!forge_float_is_finite(odef->bounding_offset.x) ||
		!forge_float_is_finite(odef->bounding_offset.y) ||
		!forge_float_is_finite(odef->bounding_offset.z) ||
		!forge_float_is_finite(odef->origin_offset.x) ||
		!forge_float_is_finite(odef->origin_offset.y) ||
		!forge_float_is_finite(odef->origin_offset.z))
	{
		return 0;
	}
	if (odef->bounding_radius < 0.0f || odef->bounding_radius > 500.0f ||
		odef->render_bounding_radius < 0.0f || odef->render_bounding_radius > 2000.0f)
	{
		return 0;
	}
	if (odef->attachments.count < 0 || odef->attachments.count > 64 ||
		odef->widgets.count < 0 || odef->widgets.count > 64)
	{
		return 0;
	}
	if ((odef->attachments.count > 0 && !odef->attachments.address) ||
		(odef->widgets.count > 0 && !odef->widgets.address))
	{
		return 0;
	}

	if (odef->model.index != NONE)
	{
		int32_t m_abs = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(odef->model.index);
		uint32_t m_grp;
		struct model const *mod;
		if (m_abs < 0 || m_abs >= (int32_t)tag_count ||
			instances[m_abs].tag_index != odef->model.index ||
			!instances[m_abs].base_address)
		{
			return 0;
		}
		m_grp = (uint32_t)instances[m_abs].group_tag;
		if (m_grp != 'mode' && m_grp != 'mod2')
			return 0;
		mod = (struct model const *)instances[m_abs].base_address;
		if (mod->nodes.count < 0 || mod->nodes.count > MAXIMUM_NODES_PER_MODEL ||
			mod->geometries.count < 0 || mod->geometries.count > MAXIMUM_GEOMETRIES_PER_MODEL ||
			mod->regions.count < 0 || mod->regions.count > MAXIMUM_REGIONS_PER_MODEL)
		{
			return 0;
		}
	}

	if (odef->animation_graph.index != NONE)
	{
		int32_t a_abs = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(odef->animation_graph.index);
		struct animation_graph const *ag;
		if (a_abs < 0 || a_abs >= (int32_t)tag_count ||
			instances[a_abs].tag_index != odef->animation_graph.index ||
			(uint32_t)instances[a_abs].group_tag != 'antr' ||
			!instances[a_abs].base_address)
		{
			return 0;
		}
		ag = (struct animation_graph const *)instances[a_abs].base_address;
		if (ag->nodes.count < 0 || ag->nodes.count > MAXIMUM_NODES_PER_MODEL)
			return 0;
	}

	if (odef->creation_effect.index != NONE)
	{
		int32_t e_abs = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(odef->creation_effect.index);
		if (e_abs < 0 || e_abs >= (int32_t)tag_count ||
			instances[e_abs].tag_index != odef->creation_effect.index ||
			!instances[e_abs].base_address)
		{
			return 0;
		}
		if ((uint32_t)instances[e_abs].group_tag == 'effe')
		{
			struct effect_definition const *effe =
				(struct effect_definition const *)instances[e_abs].base_address;
			long ev_i;
			if (effe->events.count < 0 || effe->events.count > 256 ||
				(effe->events.count > 0 && !effe->events.address))
			{
				return 0;
			}
			for (ev_i = 0; ev_i < effe->events.count; ev_i++)
			{
				struct effect_event_definition const *ev =
					&((struct effect_event_definition const *)effe->events.address)[ev_i];
				long pt_i;
				if (ev->parts.count < 0 || ev->parts.count > 256 ||
					(ev->parts.count > 0 && !ev->parts.address))
				{
					return 0;
				}
				for (pt_i = 0; pt_i < ev->parts.count; pt_i++)
				{
					struct effect_part_definition const *pt =
						&((struct effect_part_definition const *)ev->parts.address)[pt_i];
					uint32_t pt_grp = (uint32_t)pt->reference.group_tag;
					if (pt_grp == 'scnr' || pt_grp == 'sbsp' || pt_grp == 'matg' ||
						pt_grp == 'actr' || pt_grp == 'actv' || pt_grp == 'bipd' ||
						pt_grp == 'udlg')
					{
						return 0;
					}
					if (pt->reference.index != NONE)
					{
						int32_t p_abs = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(pt->reference.index);
						if (p_abs < 0 || p_abs >= (int32_t)tag_count ||
							instances[p_abs].tag_index != pt->reference.index ||
							!instances[p_abs].base_address)
						{
							return 0;
						}
					}
				}
			}
		}
	}

	return 1;
}

static int forge_validate_donor_object_tag_ext(int32_t tag_index)
{
	long tag_count = 0;
	struct forge_cache_file_tag_instance const *instances;
	int32_t abs_idx;
	uint32_t grp;
	struct _object_definition const *odef;

	if (!forge_validate_safe_object_tag(tag_index))
		return 0;

	instances = (struct forge_cache_file_tag_instance const *)cache_files_tag_instances(&tag_count);
	if (!instances || tag_count <= 0)
		return 0;

	abs_idx = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index);
	grp = (uint32_t)instances[abs_idx].group_tag;
	odef = (struct _object_definition const *)instances[abs_idx].base_address;

	if (odef->collision_model.index != NONE)
	{
		int32_t c_abs = (int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(odef->collision_model.index);
		if (c_abs < 0 || c_abs >= (int32_t)tag_count ||
			instances[c_abs].tag_index != odef->collision_model.index ||
			(uint32_t)instances[c_abs].group_tag != 'coll' ||
			!instances[c_abs].base_address)
		{
			return 0;
		}
	}

	if (grp == 'vehi' || grp == 'bipd')
	{
		struct unit_definition const *ud = (struct unit_definition const *)instances[abs_idx].base_address;
		if (ud->unit.seats.count < 0 || ud->unit.seats.count > 32 ||
			(ud->unit.seats.count > 0 && !ud->unit.seats.address))
		{
			return 0;
		}
	}

	return 1;
}

static float forge_flyable_lift_compute(
	int is_registered_flyer,
	float seat_power,
	unsigned long veh_flags,
	float stock_factor)
{
	if (!is_registered_flyer || seat_power <= 0.01f)
		return stock_factor;
	if (TEST_FLAG(veh_flags, 2))
		return 0.25f;
	if (TEST_FLAG(veh_flags, 3))
		return 1.15f;
	return 0.77f;
}

#define FORGE_MAX_FLYABLE_DONORS 32

static struct
{
	long def_idx;
	float cam_scale;
	float sweep_radius;
} s_flyable_donor_defs[FORGE_MAX_FLYABLE_DONORS];

static int s_flyable_donor_count = 0;

static void forge_reset_flyable_donors(void)
{
	memset(s_flyable_donor_defs, 0, sizeof(s_flyable_donor_defs));
	s_flyable_donor_count = 0;
}

static void forge_register_flyable_donor(long def_idx, float cam_scale, float sweep_radius)
{
	int i;
	if (def_idx == NONE)
		return;
	for (i = 0; i < s_flyable_donor_count; i++)
	{
		if (s_flyable_donor_defs[i].def_idx == def_idx)
		{
			s_flyable_donor_defs[i].cam_scale = cam_scale;
			s_flyable_donor_defs[i].sweep_radius = sweep_radius;
			return;
		}
	}
	if (s_flyable_donor_count < FORGE_MAX_FLYABLE_DONORS)
	{
		s_flyable_donor_defs[s_flyable_donor_count].def_idx = def_idx;
		s_flyable_donor_defs[s_flyable_donor_count].cam_scale = cam_scale;
		s_flyable_donor_defs[s_flyable_donor_count].sweep_radius = sweep_radius;
		s_flyable_donor_count++;
	}
}

static int forge_find_flyable_donor_index(long def_idx)
{
	int i;
	if (def_idx == NONE)
		return -1;
	for (i = 0; i < s_flyable_donor_count; i++)
	{
		if (s_flyable_donor_defs[i].def_idx == def_idx)
			return i;
	}
	return -1;
}

float forge_flyable_camera_scale(long unit_index)
{
	struct object_datum *u;
	struct object_datum *v = NULL;
	int idx;

	if (s_flyable_donor_count == 0 || unit_index == NONE)
		return 1.0f;

	u = (struct object_datum *)object_try_and_get_and_verify_type(unit_index, _object_mask_unit);
	if (!u)
		return 1.0f;
	if (u->object.type == _object_type_vehicle)
		v = u;
	else if (u->object.parent_object_index != NONE)
		v = (struct object_datum *)object_try_and_get_and_verify_type(u->object.parent_object_index, _object_mask_vehicle);
	if (!v)
		return 1.0f;

	idx = forge_find_flyable_donor_index(v->definition_index);
	return (idx >= 0) ? s_flyable_donor_defs[idx].cam_scale : 1.0f;
}

float forge_flyable_lift(long vehicle_index, float stock_factor)
{
	struct vehicle_datum *veh;
	int idx;

	if (s_flyable_donor_count == 0 || vehicle_index == NONE)
		return stock_factor;

	veh = vehicle_datum_try_and_get(vehicle_index);
	if (!veh)
		return stock_factor;

	idx = forge_find_flyable_donor_index(veh->definition_index);
	return forge_flyable_lift_compute(idx >= 0 ? 1 : 0, veh->unit.seat_power[0], veh->vehicle.flags, stock_factor);
}

void forge_flyable_sweep(long vehicle_index)
{
	struct vehicle_datum *veh;
	int idx;
	float vx, vy, vz, spd, sweep_r, len;
	real_point3d orig;
	real_vector3d vec;
	struct collision_result coll;

	if (s_flyable_donor_count == 0 || vehicle_index == NONE)
		return;

	veh = vehicle_datum_try_and_get(vehicle_index);
	if (!veh || TEST_FLAG(veh->object.flags, _object_no_collisions_bit))
		return;

	idx = forge_find_flyable_donor_index(veh->definition_index);
	if (idx < 0)
		return;

	vx = veh->object.translational_velocity.i;
	vy = veh->object.translational_velocity.j;
	vz = veh->object.translational_velocity.k;
	spd = square_root(vx * vx + vy * vy + vz * vz);
	if (spd <= 0.002f)
		return;

	sweep_r = s_flyable_donor_defs[idx].sweep_radius;
	len = spd + sweep_r;
	orig = veh->object.position;
	vec.i = (vx / spd) * len;
	vec.j = (vy / spd) * len;
	vec.k = (vz / spd) * len;
	memset(&coll, 0, sizeof(coll));
	if (collision_test_vector(
			FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
			&orig, &vec, vehicle_index, &coll))
	{
		float vn = vx * coll.plane.n.i + vy * coll.plane.n.j + vz * coll.plane.n.k;
		if (vn < 0.0f)
		{
			veh->object.translational_velocity.i = vx - vn * coll.plane.n.i;
			veh->object.translational_velocity.j = vy - vn * coll.plane.n.j;
			veh->object.translational_velocity.k = vz - vn * coll.plane.n.k;
		}
	}
}

static int is_valid_cyborg_driver_seat_label(char const *label)
{
	if (!label || !label[0])
		return 0;
	if (_stricmp(label, "W-driver") == 0 ||
		_stricmp(label, "G-driver") == 0 ||
		_stricmp(label, "B-driver") == 0 ||
		_stricmp(label, "S-driver") == 0 ||
		_stricmp(label, "R-driver") == 0 ||
		_stricmp(label, "scorpion-driver") == 0 ||
		_stricmp(label, "CT-driver") == 0)
		return 1;
	return 0;
}

static void patch_vehicle_tag_for_player_driving(long vehi_tag_idx, char const *tag_path)
{
	struct unit_definition *ud;
	int is_wraith = 0;
	int is_pelican = 0;
	int is_dropship = 0;
	int is_phantom = 0;
	int pilot_idx = 0;
	long s_i;
	int is_dyn = forge_is_dynamic_donor_tag_index(vehi_tag_idx, forge_get_base_map_tag_count(), s_dyn_tags.saved_base_instances != NULL);
	int is_baked_forge = (tag_path && (_strnicmp(tag_path, "forge\\vehicles\\", 15) == 0 || _strnicmp(tag_path, "forge/vehicles/", 15) == 0));

	/* Never mutate active stock map tags by name or path; only patch dynamic donor tags or baked forge vehicles. */
	if (!is_dyn && !is_baked_forge)
		return;
	if (forge_find_flyable_donor_index(vehi_tag_idx) >= 0)
		return;

	ud = (struct unit_definition *)tag_get('vehi', vehi_tag_idx);
	if (!ud)
		return;

	if ((tag_path && (strstr(tag_path, "phantom") || strstr(tag_path, "Phantom"))) ||
		(ud->object.collision_model.name && (strstr(ud->object.collision_model.name, "phantom") || strstr(ud->object.collision_model.name, "Phantom"))))
	{
		is_phantom = 1;
	}
	else if ((tag_path && (strstr(tag_path, "pelican") || strstr(tag_path, "Pelican"))) ||
		(ud->object.collision_model.name && (strstr(ud->object.collision_model.name, "pelican") || strstr(ud->object.collision_model.name, "Pelican"))))
	{
		is_pelican = 1;
	}
	else if ((tag_path && (strstr(tag_path, "dropship") || strstr(tag_path, "Dropship"))) ||
		(ud->object.collision_model.name && (strstr(ud->object.collision_model.name, "dropship") || strstr(ud->object.collision_model.name, "Dropship"))))
	{
		is_dropship = 1;
	}

	if (ud->unit.seats.count > 0 && ud->unit.seats.address)
	{
		struct unit_seat *seats = (struct unit_seat *)ud->unit.seats.address;
		for (s_i = 0; s_i < ud->unit.seats.count && s_i < 32; s_i++)
		{
			seats[s_i].built_in_actor_reference.index = NONE;
			if (_stricmp(seats[s_i].label, "P-driver") == 0)
			{
				is_pelican = 1;
				pilot_idx = (int)s_i;
			}
			else if (_stricmp(seats[s_i].label, "c_dropship driver") == 0)
			{
				is_dropship = 1;
				pilot_idx = (int)s_i;
			}
		}
	}

	if (!is_pelican && !is_dropship && !is_phantom && is_baked_forge &&
		*(int16_t const *)((uint8_t const *)ud + 0x2F4u) == 3)
	{
		int is_banshee = ((tag_path && (strstr(tag_path, "banshee") || strstr(tag_path, "Banshee"))) ||
			(ud->object.collision_model.name && (strstr(ud->object.collision_model.name, "banshee") || strstr(ud->object.collision_model.name, "Banshee"))));
		if (ud->unit.seats.count > 0 && ud->unit.seats.address &&
			_stricmp(((struct unit_seat *)ud->unit.seats.address)[0].label, "B-driver") == 0)
			is_banshee = 1;
		if (!is_banshee)
			is_phantom = 1;
	}

	if (is_pelican || is_dropship || is_phantom)
	{
		struct unit_seat *seats = (struct unit_seat *)ud->unit.seats.address;
		struct unit_seat *pilot = seats ? &seats[pilot_idx] : NULL;
		uint8_t *vbytes = (uint8_t *)ud;

		ud->unit.flags &= ~FLAG(_unit_has_no_aiming_bit);
		ud->unit.flags |= FLAG(_unit_has_entrance_points_inside_bounding_sphere_bit);
		if (seats)
		{
			for (s_i = 0; s_i < ud->unit.seats.count && s_i < 32; s_i++)
				seats[s_i].flags &= ~(FLAG(_unit_seat_invisible_bit) | FLAG(1) | FLAG(11));
		}

		if (pilot)
		{
			snprintf(pilot->label, sizeof(pilot->label), "W-driver");
			if (is_pelican && !pilot->marker_name[0])
				snprintf(pilot->marker_name, sizeof(pilot->marker_name), "driver enter");
			else if (is_dropship)
				snprintf(pilot->marker_name, sizeof(pilot->marker_name), "cd-passengerl01");
			else if (is_phantom && !pilot->marker_name[0])
				snprintf(pilot->marker_name, sizeof(pilot->marker_name), "driver");

			pilot->flags &= ~(FLAG(_unit_seat_invisible_bit) | FLAG(1) | FLAG(11));
			pilot->flags |= FLAG(_unit_seat_driver_bit) |
				FLAG(_unit_seat_third_person_camera_bit) |
				FLAG(_unit_seat_third_person_on_enter_bit);

			if (pilot->yaw_rate < 1.5f)
				pilot->yaw_rate = 1.5f;
			if (pilot->pitch_rate < 1.5f)
				pilot->pitch_rate = 1.5f;
			if (pilot->camera.pitch_minimum > -0.7854f)
				pilot->camera.pitch_minimum = -0.7854f;
			if (pilot->camera.pitch_maximum < 0.7854f)
				pilot->camera.pitch_maximum = 0.7854f;
		}
		if (ud->unit.camera.pitch_minimum > -0.7854f)
			ud->unit.camera.pitch_minimum = -0.7854f;
		if (ud->unit.camera.pitch_maximum < 0.7854f)
			ud->unit.camera.pitch_maximum = 0.7854f;

		*(int16_t *)(vbytes + 0x2F4u) = 3; /* _vehicle_type_human_plane */
		*(float *)(vbytes + 0x2F8u) = is_pelican ? 0.55f : 0.45f;
		*(float *)(vbytes + 0x300u) = is_pelican ? 0.03f : 0.025f;
		forge_register_flyable_donor(
			vehi_tag_idx,
			is_pelican ? 1.3f : 2.6f,
			is_pelican ? 3.5f : 4.5f);
		return;
	}

	if ((tag_path && (strstr(tag_path, "wraith") || strstr(tag_path, "Wraith"))) ||
		(ud->object.collision_model.name && strstr(ud->object.collision_model.name, "wraith")))
	{
		is_wraith = 1;
	}
	ud->unit.flags |= FLAG(_unit_has_entrance_points_inside_bounding_sphere_bit);
	if (ud->unit.seats.count > 0 && ud->unit.seats.address)
	{
		struct unit_seat *seat0 = (struct unit_seat *)ud->unit.seats.address;
		seat0->flags &= ~(FLAG(_unit_seat_invisible_bit) | FLAG(1) | FLAG(11));
		seat0->flags |= FLAG(_unit_seat_driver_bit) |
			FLAG(_unit_seat_third_person_camera_bit) |
			FLAG(_unit_seat_third_person_on_enter_bit);
		if (is_wraith)
			seat0->flags |= FLAG(_unit_seat_gunner_bit);
		if (!is_valid_cyborg_driver_seat_label(seat0->label))
			snprintf(seat0->label, sizeof(seat0->label), "W-driver");
	}
	if (is_wraith && ud->object.collision_model.index != NONE)
	{
		uint8_t *cb = (uint8_t *)tag_get('coll', ud->object.collision_model.index);
		if (cb)
		{
			int32_t m_cnt = *(int32_t const *)(cb + 0x220u);
			uint8_t *m_ptr = *(uint8_t **)(cb + 0x224u);
			int32_t r_cnt = *(int32_t const *)(cb + 0x22Cu);
			uint8_t *r_ptr = *(uint8_t **)(cb + 0x230u);
			int32_t k;

			*(float *)(cb + 0x04u) = 0.0f;
			*(float *)(cb + 0x08u) = 0.0f;
			*(float *)(cb + 0x4Cu) = 0.0f;
			*(int32_t *)(cb + 0x60u) = NONE;
			*(float *)(cb + 0x64u) = 0.0f;
			*(int32_t *)(cb + 0x74u) = NONE;
			*(float *)(cb + 0x78u) = 0.0f;

			if (m_ptr && m_cnt > 0 && m_cnt <= 64)
			{
				for (k = 0; k < m_cnt; k++)
				{
					uint8_t *mp = m_ptr + (uint32_t)k * 0x48u;
					*(float *)(mp + 0x2Cu) = 0.0f;
					*(float *)(mp + 0x3Cu) = 0.0f;
				}
			}
			if (r_ptr && r_cnt > 0 && r_cnt <= 64)
			{
				for (k = 0; k < r_cnt; k++)
				{
					uint8_t *rp = r_ptr + (uint32_t)k * 0x54u;
					*(float *)(rp + 0x10u) = 0.0f;
					*(float *)(rp + 0x18u) = 0.0f;
					*(float *)(rp + 0x1Cu) = 0.0f;
				}
			}
		}
	}
}

static void patch_light_definition_buffer(uint8_t *lbuf)
{
	if (!lbuf)
		return;
	/* Bit 0 (_light_definition_dynamic_bit = 1) must be set and radius_modifier_upper_bound > 0
	 * for Halo's object_lights.c to illuminate surrounding world geometry and objects! */
	*(uint32_t *)(lbuf + 0x00) |= 1u;
	if (*(float const *)(lbuf + 0x04) < 3.5f)
		*(float *)(lbuf + 0x04) = 4.5f;
	if (*(float const *)(lbuf + 0x08) == 0.0f && *(float const *)(lbuf + 0x0C) == 0.0f)
	{
		*(float *)(lbuf + 0x08) = 1.0f;
		*(float *)(lbuf + 0x0C) = 1.0f;
	}
	if (*(float const *)(lbuf + 0x4C) == 0.0f &&
		*(float const *)(lbuf + 0x50) == 0.0f &&
		*(float const *)(lbuf + 0x54) == 0.0f)
	{
		*(float *)(lbuf + 0x38) = 1.0f;
		*(float *)(lbuf + 0x3C) = 1.0f;
		*(float *)(lbuf + 0x40) = 1.0f;
		*(float *)(lbuf + 0x44) = 1.0f;
		*(float *)(lbuf + 0x48) = 1.0f;
		*(float *)(lbuf + 0x4C) = 1.0f;
		*(float *)(lbuf + 0x50) = 1.0f;
		*(float *)(lbuf + 0x54) = 1.0f;
	}
}

static void patch_forge_device_and_light_tag_runtime(long tag_idx, uint32_t grp, char const *tag_path)
{
	uint8_t *obuf;
	int32_t att_cnt, a, model_idx;
	uint8_t *att_base;

	(void)tag_path;
	if (tag_idx == NONE)
		return;
	if (grp != 'scen' && grp != 'mach' && grp != 'lifi' && grp != 'ctrl')
		return;

	obuf = (uint8_t *)tag_get((long)grp, tag_idx);
	if (!obuf)
		return;

	/* Ensure scenery, devices, and light fixtures have generous bounding and render radii so Forge raycasting
	 * and long-distance frustum/LOD visibility never cull custom scenery early */
	if (*(float const *)(obuf + 0x04u) < 1.5f)
		*(float *)(obuf + 0x04u) = 1.5f;
	if (*(float const *)(obuf + 0x104u) < 8.0f)
		*(float *)(obuf + 0x104u) = 8.0f;
	if (*(float const *)(obuf + 0x104u) < *(float const *)(obuf + 0x04u) * 2.0f)
		*(float *)(obuf + 0x104u) = *(float const *)(obuf + 0x04u) * 2.0f;

	/* Patch the object's model ('mode'/'mod2') LOD cutoffs and permutation geometry_indices[0..4]
	 * so custom scenery items with missing low-LOD geometries or positive super_low pixel cutoffs
	 * render across the entire map just like base-game scenery! */
	model_idx = *(int32_t const *)(obuf + 0x34u);
	if (model_idx != NONE)
	{
		uint8_t *mbuf = (uint8_t *)tag_get('mode', model_idx);
		if (!mbuf)
			mbuf = (uint8_t *)tag_get('mod2', model_idx);
		if (mbuf)
		{
			float *cutoffs = (float *)(mbuf + 0x08u);
			int32_t reg_cnt = *(int32_t const *)(mbuf + 0xC4u);
			uint8_t *reg_base = *(uint8_t *const *)(mbuf + 0xC8u);
			int32_t geom_cnt = *(int32_t const *)(mbuf + 0xD0u);
			uint8_t *geom_base = *(uint8_t *const *)(mbuf + 0xD4u);
			int32_t r, p, lv;

			if (cutoffs[0] > cutoffs[4] && cutoffs[4] >= 0.0f)
			{
				float t0 = cutoffs[0], t1 = cutoffs[1];
				cutoffs[0] = cutoffs[4];
				cutoffs[1] = cutoffs[3];
				cutoffs[3] = t1;
				cutoffs[4] = t0;
			}
			cutoffs[0] = 0.0f; /* Never cull at super_low distance (models.c:1000) */

			if (reg_cnt > 0 && reg_cnt <= 32 && reg_base && geom_cnt > 0 && geom_base)
			{
				for (r = 0; r < reg_cnt; r++)
				{
					uint8_t *reg = reg_base + (size_t)r * 76u;
					int32_t perm_cnt = *(int32_t const *)(reg + 0x40u);
					uint8_t *perm_base = *(uint8_t *const *)(reg + 0x44u);
					if (perm_cnt <= 0 || perm_cnt > 32 || !perm_base)
						continue;
					for (p = 0; p < perm_cnt; p++)
					{
						uint8_t *perm = perm_base + (size_t)p * 88u;
						int16_t *g_indices = (int16_t *)(perm + 0x40u);
						int16_t best_g = -1;
						for (lv = 4; lv >= 0; lv--)
						{
							int16_t gi = g_indices[lv];
							if (gi >= 0 && gi < (int16_t)geom_cnt)
							{
								int32_t part_cnt = *(int32_t const *)(geom_base + (size_t)gi * 48u + 36u);
								if (part_cnt > 0)
								{
									best_g = gi;
									break;
								}
							}
						}
						if (best_g >= 0)
						{
							for (lv = 0; lv < 5; lv++)
							{
								int16_t gi = g_indices[lv];
								if (gi < 0 || gi >= (int16_t)geom_cnt ||
									*(int32_t const *)(geom_base + (size_t)gi * 48u + 36u) <= 0)
								{
									g_indices[lv] = best_g;
								}
							}
						}
					}
				}
			}
		}
	}

	if (grp == 'mach' && tag_path &&
		(_stricmp(tag_path, "levels\\a30\\devices\\beam emitter\\beam emitter") == 0 ||
		 _stricmp(tag_path, "levels\\a30\\devices\\beam emitter\\beam emitter red") == 0))
	{
		*(float *)(obuf + 0x04u) = 65.0f;  /* bounding_radius */
		*(float *)(obuf + 0x10u) = 0.0f;   /* bounding_offset.z */
		*(float *)(obuf + 0x104u) = 65.0f; /* render_bounding_radius */
	}

	/* Patch attached 'ligh' tags so placed lights, spotlights, and point lights cast dynamic illumination */
	att_cnt = *(int32_t const *)(obuf + 0x138u);
	att_base = *(uint8_t *const *)(obuf + 0x13Cu);
	for (a = 0; a < att_cnt && att_base; a++)
	{
		uint8_t *att = att_base + (size_t)a * 72u;
		uint32_t agrp = *(uint32_t const *)(att + 0x00u);
		int32_t aidx = *(int32_t const *)(att + 0x0Cu);
		if (agrp == 'ligh' && aidx != NONE)
		{
			uint8_t *lbuf = (uint8_t *)tag_get('ligh', aidx);
			if (lbuf)
				patch_light_definition_buffer(lbuf);
		}
	}

	/* Configure 'mach' doors to open/close automatically when players or vehicles approach.
	   Only in a Forge session: this runs on every map, and a campaign's "door" machines are
	   not all doors (a10's airlock_1_door_3 starts open and changes only once, so as an
	   automatic door it shut for good after 3 seconds, and the level could not be finished) */
	if (grp == 'mach' && g_forge_session_enabled)
	{
		int16_t mtype = *(int16_t const *)(obuf + 0x290u);
		if (mtype == 0 /* _machine_type_door */ ||
			(tag_path && (strstr(tag_path, "door") != NULL || strstr(tag_path, "Door") != NULL || strstr(tag_path, "DOOR") != NULL)))
		{
			*(int16_t *)(obuf + 0x290u) = 0;    /* _machine_type_door */
			*(float *)(obuf + 0x21Cu) = 2.5f;   /* device.automatic_activation_radius */
			*(uint16_t *)(obuf + 0x292u) |= 0x0003u; /* _machine_is_pathfinding_obstacle_bit | _machine_is_not_pathfinding_obstacle_when_open_bit */
			*(float *)(obuf + 0x294u) = 3.0f;   /* machine.door_open_time */
			*(int32_t *)(obuf + 0x320u) = 90;   /* machine.runtime_door_open_ticks (3.0f * 30) */
		}
	}
}

static long find_native_or_mp_variant_tag(uint32_t group_tag, char const *tag_path)
{
	long idx;
	long i;

	idx = tag_loaded((long)group_tag, tag_path);
	if (idx != NONE)
	{
		if (group_tag == 'vehi')
			patch_vehicle_tag_for_player_driving(idx, tag_path);
		else if (group_tag == 'scen' || group_tag == 'mach' || group_tag == 'lifi' || group_tag == 'ctrl')
			patch_forge_device_and_light_tag_runtime(idx, group_tag, tag_path);
		return idx;
	}

	/* Map between SP and MP vehicle/weapon names natively present in MP maps */
	if (group_tag == 'vehi')
	{
		static struct { char const *a; char const *b; } const vehi_pairs[] = {
			{ "vehicles\\warthog\\warthog", "vehicles\\warthog\\mp_warthog" },
			{ "vehicles\\ghost\\ghost", "vehicles\\ghost\\ghost_mp" },
			{ "vehicles\\scorpion\\scorpion", "vehicles\\scorpion\\scorpion_mp" },
			{ "vehicles\\banshee\\banshee", "vehicles\\banshee\\banshee_mp" },
			{ "vehicles\\c_gun_turret\\c_gun_turret", "vehicles\\c_gun_turret\\c_gun_turret_mp" },
			{ "vehicles\\c gun turret\\c gun turret", "vehicles\\c gun turret\\c gun turret_mp" },
			{ "vehicles\\c_gun_turret\\c_gun_turret", "vehicles\\c gun turret\\c gun turret_mp" },
			{ "vehicles\\c gun turret\\c gun turret", "vehicles\\c_gun_turret\\c_gun_turret_mp" }
		};
		for (i = 0; i < (long)(sizeof(vehi_pairs) / sizeof(vehi_pairs[0])); i++)
		{
			if (_stricmp(tag_path, vehi_pairs[i].a) == 0)
			{
				idx = tag_loaded('vehi', vehi_pairs[i].b);
				if (idx != NONE) return idx;
			}
			else if (_stricmp(tag_path, vehi_pairs[i].b) == 0)
			{
				idx = tag_loaded('vehi', vehi_pairs[i].a);
				if (idx != NONE) return idx;
			}
		}
	}
	return NONE;
}

static struct tag_schema_group const *forge_runtime_schema_group_get(uint32_t group_tag)
{
	struct tag_schema_group const *const *list;
	struct tag_schema_group const *group;

	if (group_tag == 'mod2')
	{
		for (group = tag_schema_custom_edition_groups; group->group_tag != 0; group++)
		{
			if (group->group_tag == 'mod2')
				return group;
		}
	}

	for (list = tag_schema_group_lists; *list != NULL; list++)
	{
		for (group = *list; group->group_tag != 0; group++)
		{
			if (group->group_tag == (unsigned long)group_tag)
				return group;
		}
	}
	return NULL;
}

static long load_native_ocetags_package_runtime(uint32_t req_group, char const *req_path, uint32_t *out_actual_group);

struct xbox_runtime_closure
{
	uint8_t const *tag_buf;
	uint32_t tag_sz;
	uint32_t tag_base;
	uint32_t inst_off;
	int32_t tag_count;
	uint8_t *visited;
	int32_t *order;
	int32_t order_count;
	long *runtime_handles;
	uint8_t **cloned_roots;
	int is_red_beam_variant;
	int keep_mcc_unique;
};

static void xbox_collect_schema_dependencies(
	struct xbox_runtime_closure *cl,
	struct tag_schema_definition const *def,
	uint32_t base_off,
	int32_t elem_count,
	int depth);

static void xbox_visit_tag_index(struct xbox_runtime_closure *cl, int32_t abs_idx)
{
	uint32_t io, grp, name_addr, data_addr;
	char const *tname;
	struct tag_schema_group const *schema;

	if (abs_idx < 0 || abs_idx >= cl->tag_count)
		return;
	if (cl->visited[abs_idx])
		return;
	cl->visited[abs_idx] = 1;

	if (!forge_donor_inst_entry_offset(cl->inst_off, abs_idx, cl->tag_sz, &io))
		return;
	grp = *(uint32_t const *)(cl->tag_buf + io + 0x00);
	name_addr = *(uint32_t const *)(cl->tag_buf + io + 0x10);
	data_addr = *(uint32_t const *)(cl->tag_buf + io + 0x14);
	if (name_addr < cl->tag_base || (name_addr - cl->tag_base) >= cl->tag_sz)
		return;
	tname = (char const *)(cl->tag_buf + (name_addr - cl->tag_base));

	if (grp == 'udlg' || grp == 'sbsp' || grp == 'scnr')
	{
		cl->runtime_handles[abs_idx] = NONE;
		return;
	}

	/* Strictly keep Xbox tags using Xbox bitmaps, shaders, models, and sounds from their source Xbox .map!
	 * Only reuse non-visual/non-audio shared dependencies if we are on a stock Xbox map (never on a CE map). */
	if (cl->order_count > 0 && !custom_edition_cache_tags_loaded() && !cl->is_red_beam_variant && !cl->keep_mcc_unique &&
		grp != 'bitm' && grp != 'mode' && grp != 'mod2' && grp != 'snd!' && grp != 'lsnd' &&
		grp != 'shdr' && grp != 'senv' && grp != 'soso' && grp != 'sotr' &&
		grp != 'schi' && grp != 'scex' && grp != 'swat' && grp != 'sgla' &&
		grp != 'smet' && grp != 'spla' &&
		grp != 'wphi' && grp != 'unhi' && grp != 'grhi' && grp != 'hud#' && grp != 'hudg')
	{
		long ex = tag_loaded((long)grp, tname);
		if (ex != NONE)
		{
			cl->runtime_handles[abs_idx] = ex;
			return;
		}
	}

	if (data_addr < cl->tag_base || (data_addr - cl->tag_base) >= cl->tag_sz)
		return;

	schema = forge_runtime_schema_group_get(grp);
	if (!schema || !schema->definition || schema->definition->size <= 0)
		return;
	if ((data_addr - cl->tag_base) + (uint32_t)schema->definition->size > cl->tag_sz)
		return;

	cl->order[cl->order_count++] = abs_idx;
	xbox_collect_schema_dependencies(cl, schema->definition, data_addr - cl->tag_base, 1, 1);
}

static void xbox_collect_schema_dependencies(
	struct xbox_runtime_closure *cl,
	struct tag_schema_definition const *def,
	uint32_t base_off,
	int32_t elem_count,
	int depth)
{
	int32_t elem_idx;
	struct tag_schema_field const *field;
	uint32_t elem_size;

	if (!def || !def->fields || elem_count <= 0 || def->size <= 0 || depth > 10)
		return;
	elem_size = (uint32_t)def->size;
	if ((uint64_t)base_off + (uint64_t)elem_count * elem_size > cl->tag_sz)
		return;

	for (elem_idx = 0; elem_idx < elem_count; elem_idx++)
	{
		uint32_t elem_off = base_off + (uint32_t)elem_idx * elem_size;
		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_off = elem_off + (uint32_t)field->offset + (uint32_t)k * fstride;
				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_off + (uint32_t)sub_def->size <= elem_off + elem_size)
						xbox_collect_schema_dependencies(cl, sub_def, f_off, 1, depth + 1);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_off + 12u <= elem_off + elem_size)
					{
						int32_t cnt = *(int32_t const *)(cl->tag_buf + f_off + 0u);
						uint32_t addr = *(uint32_t const *)(cl->tag_buf + f_off + 4u);
						int32_t max_cnt = (field->maximum > 0) ? (int32_t)field->maximum : 32768;
						if (cnt > 0 && cnt <= max_cnt && addr >= cl->tag_base &&
							(uint64_t)(addr - cl->tag_base) + (uint64_t)cnt * (uint32_t)child_def->size <= cl->tag_sz)
						{
							xbox_collect_schema_dependencies(cl, child_def, addr - cl->tag_base, cnt, depth + 1);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_off + 16u <= elem_off + elem_size)
					{
						int32_t ref_idx = *(int32_t const *)(cl->tag_buf + f_off + 12u);
						if (ref_idx != -1 && (ref_idx & 0xFFFF) < cl->tag_count)
							xbox_visit_tag_index(cl, ref_idx & 0xFFFF);
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_off + 4u <= elem_off + elem_size)
					{
						int32_t ref_idx = *(int32_t const *)(cl->tag_buf + f_off);
						if (ref_idx != -1 && (ref_idx & 0xFFFF) < cl->tag_count)
							xbox_visit_tag_index(cl, ref_idx & 0xFFFF);
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

static void xbox_relocate_schema_elements(
	struct xbox_runtime_closure *cl,
	struct tag_schema_definition const *def,
	uint8_t *dst_base,
	uint32_t src_base_off,
	int32_t elem_count,
	int depth)
{
	int32_t elem_idx;
	struct tag_schema_field const *field;
	uint32_t elem_size;

	if (!def || !def->fields || !dst_base || elem_count <= 0 || def->size <= 0 || depth > 10)
		return;
	elem_size = (uint32_t)def->size;

	for (elem_idx = 0; elem_idx < elem_count; elem_idx++)
	{
		uint8_t *elem_ptr = dst_base + (size_t)elem_idx * elem_size;
		uint32_t src_elem_off = src_base_off + (uint32_t)elem_idx * elem_size;

		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = field->count > 0 ? field->count : 1;
			uint32_t fstride = field->size > 0 ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_rel = (uint32_t)field->offset + (uint32_t)k * fstride;
				uint32_t src_f_off = src_elem_off + f_rel;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_rel + (uint32_t)sub_def->size <= elem_size)
					{
						xbox_relocate_schema_elements(
							cl, sub_def, elem_ptr + f_rel, src_f_off, 1, depth + 1);
					}
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_rel + 12u <= elem_size)
					{
						struct tag_block *blk = (struct tag_block *)(elem_ptr + f_rel);
						int32_t cnt = *(int32_t const *)(cl->tag_buf + src_f_off + 0u);
						uint32_t addr = *(uint32_t const *)(cl->tag_buf + src_f_off + 4u);
						uint32_t sub_elem_sz = (uint32_t)child_def->size;
						int32_t max_cnt = (field->maximum > 0) ? (int32_t)field->maximum : 32768;

						blk->definition = NULL;
						if (cnt > 0 && cnt <= max_cnt && addr >= cl->tag_base &&
							(uint64_t)(addr - cl->tag_base) + (uint64_t)cnt * sub_elem_sz <= cl->tag_sz)
						{
							size_t copy_bytes = (size_t)cnt * sub_elem_sz;
							uint8_t *new_sub = (uint8_t *)forge_rt_track_alloc(calloc(1, copy_bytes));
							if (new_sub)
							{
								memcpy(new_sub, cl->tag_buf + (addr - cl->tag_base), copy_bytes);
								blk->count = cnt;
								blk->address = new_sub;
								xbox_relocate_schema_elements(
									cl, child_def, new_sub, addr - cl->tag_base, cnt, depth + 1);
							}
							else
							{
								blk->count = 0;
								blk->address = NULL;
							}
						}
						else
						{
							blk->count = 0;
							blk->address = NULL;
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_rel + 20u <= elem_size)
					{
						struct tag_data *td = (struct tag_data *)(elem_ptr + f_rel);
						int32_t sz = *(int32_t const *)(cl->tag_buf + src_f_off + 0u);
						uint32_t addr = *(uint32_t const *)(cl->tag_buf + src_f_off + 12u);
						int32_t max_sz = (field->maximum > 0) ? (int32_t)field->maximum : (16 * 1024 * 1024);

						td->definition = NULL;
						if (sz > 0 && sz <= max_sz && addr >= cl->tag_base &&
							(uint64_t)(addr - cl->tag_base) + (uint32_t)sz <= cl->tag_sz)
						{
							void *new_td = forge_rt_track_alloc(malloc((size_t)sz));
							if (new_td)
							{
								memcpy(new_td, cl->tag_buf + (addr - cl->tag_base), (size_t)sz);
								td->size = sz;
								td->address = new_td;
							}
							else
							{
								td->size = 0;
								td->address = NULL;
							}
						}
						else
						{
							td->size = 0;
							td->address = NULL;
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_rel + 16u <= elem_size)
					{
						struct tag_reference *ref = (struct tag_reference *)(elem_ptr + f_rel);
						uint32_t name_addr = *(uint32_t const *)(cl->tag_buf + src_f_off + 4u);
						int32_t ref_idx = *(int32_t const *)(cl->tag_buf + src_f_off + 12u);

						ref->name = NULL;
						ref->name_length = 0;
						if (name_addr >= cl->tag_base && (name_addr - cl->tag_base) < cl->tag_sz)
						{
							size_t name_off = (size_t)(name_addr - cl->tag_base);
							size_t max_rem = (size_t)cl->tag_sz - name_off;
							char const *rname = (char const *)(cl->tag_buf + name_off);
							void const *nul = memchr(rname, 0, max_rem);
							if (nul)
							{
								size_t rlen = (size_t)((char const *)nul - rname);
								char *ncopy = (char *)forge_rt_track_alloc(malloc(rlen + 1u));
								if (ncopy)
								{
									memcpy(ncopy, rname, rlen + 1u);
									ref->name = ncopy;
								}
							}
						}
						if (ref_idx != -1 && (ref_idx & 0xFFFF) < cl->tag_count &&
							cl->runtime_handles[ref_idx & 0xFFFF] != NONE)
						{
							long hdl = cl->runtime_handles[ref_idx & 0xFFFF];
							char const *reg_nm = tag_get_name(hdl);
							ref->index = hdl;
							ref->group_tag = tag_get_group_tag(hdl);
							if (reg_nm && reg_nm[0])
								ref->name = (char *)reg_nm;
						}
						else
						{
							ref->index = NONE;
						}
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_rel + 4u <= elem_size)
					{
						int32_t ref_idx = *(int32_t const *)(cl->tag_buf + src_f_off);
						if (ref_idx != -1 && (ref_idx & 0xFFFF) < cl->tag_count &&
							cl->runtime_handles[ref_idx & 0xFFFF] != NONE)
						{
							*(int32_t *)(elem_ptr + f_rel) = cl->runtime_handles[ref_idx & 0xFFFF];
						}
						else
						{
							*(int32_t *)(elem_ptr + f_rel) = NONE;
						}
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

static void runtime_tint_dxt1_blue_to_red(uint8_t *pix, uint32_t byte_count)
{
	uint32_t off;
	if (!pix)
		return;
	for (off = 0; off + 8u <= byte_count; off += 8u)
	{
		uint16_t c0 = *(uint16_t const *)(pix + off + 0u);
		uint16_t c1 = *(uint16_t const *)(pix + off + 2u);
		uint32_t lut = *(uint32_t const *)(pix + off + 4u);
		uint16_t r0 = (uint16_t)((c0 >> 11) & 0x1Fu);
		uint16_t g0 = (uint16_t)((c0 >> 5) & 0x3Fu);
		uint16_t b0 = (uint16_t)(c0 & 0x1Fu);
		uint16_t r1 = (uint16_t)((c1 >> 11) & 0x1Fu);
		uint16_t g1 = (uint16_t)((c1 >> 5) & 0x3Fu);
		uint16_t b1 = (uint16_t)(c1 & 0x1Fu);
		uint16_t nr0 = (b0 > r0) ? b0 : r0;
		uint16_t nb0 = (r0 < b0) ? (uint16_t)(r0 >> 1) : (uint16_t)(b0 >> 1);
		uint16_t ng0 = (uint16_t)(g0 >> 2);
		uint16_t nr1 = (b1 > r1) ? b1 : r1;
		uint16_t nb1 = (r1 < b1) ? (uint16_t)(r1 >> 1) : (uint16_t)(b1 >> 1);
		uint16_t ng1 = (uint16_t)(g1 >> 2);
		uint16_t nc0 = (uint16_t)((nr0 << 11) | (ng0 << 5) | nb0);
		uint16_t nc1 = (uint16_t)((nr1 << 11) | (ng1 << 5) | nb1);

		if (c0 > c1)
		{
			if (nc0 < nc1)
			{
				uint16_t tmp = nc0;
				nc0 = nc1;
				nc1 = tmp;
				lut ^= 0x55555555u;
			}
			else if (nc0 == nc1)
			{
				if (nc0 < 0xFFFFu) nc0++;
				else nc1--;
			}
		}
		else
		{
			if (nc0 > nc1)
			{
				uint16_t tmp = nc0;
				uint32_t new_lut = 0;
				int p;
				nc0 = nc1;
				nc1 = tmp;
				for (p = 0; p < 16; p++)
				{
					uint32_t idx = (lut >> (p * 2)) & 3u;
					if (idx == 0u) idx = 1u;
					else if (idx == 1u) idx = 0u;
					new_lut |= (idx << (p * 2));
				}
				lut = new_lut;
			}
		}
		*(uint16_t *)(pix + off + 0u) = nc0;
		*(uint16_t *)(pix + off + 2u) = nc1;
		*(uint32_t *)(pix + off + 4u) = lut;
	}
}

static long load_native_xbox_tag_from_pack(
	struct tag_import_donor *donor,
	uint32_t req_group,
	char const *req_path,
	uint32_t *out_actual_group)
{
	unsigned long pack_tag_sz = 0;
	uint32_t tag_sz, inst_addr;
	int32_t tag_count, i, root_abs_idx = -1;
	uint8_t *tag_buf;
	struct xbox_runtime_closure cl;
	long root_handle = NONE;
	int is_red_beam_variant = (req_group == 'mach' &&
		_stricmp(req_path, "levels\\a30\\devices\\beam emitter\\beam emitter red") == 0) ? 1 : 0;
	char const *lookup_path = is_red_beam_variant
		? "levels\\a30\\devices\\beam emitter\\beam emitter"
		: req_path;

	tag_buf = tag_import_pack_tags(donor, &pack_tag_sz);
	tag_sz = (uint32_t)pack_tag_sz;
	if (!tag_buf || tag_sz < 64u)
	{
		free(tag_buf);
		return NONE;
	}

	inst_addr = *(uint32_t const *)(tag_buf + 0x00);
	tag_count = *(int32_t const *)(tag_buf + 0x0C);
	memset(&cl, 0, sizeof(cl));
	cl.tag_buf = tag_buf;
	cl.tag_sz = tag_sz;
	cl.tag_base = inst_addr - 0x24u;
	cl.inst_off = 0x24u;
	cl.tag_count = tag_count;
	cl.is_red_beam_variant = is_red_beam_variant;

	if (tag_count <= 0 || tag_count > 16384 || cl.inst_off + (uint32_t)tag_count * 32u > tag_sz)
	{
		free(tag_buf);
		return NONE;
	}

	/* Locate the requested tag in this Xbox map's tag table */
	for (i = 0; i < tag_count; i++)
	{
		uint32_t io = cl.inst_off + (uint32_t)i * 32u;
		uint32_t grp = *(uint32_t const *)(tag_buf + io + 0x00);
		uint32_t name_addr = *(uint32_t const *)(tag_buf + io + 0x10);
		char const *tname;
		size_t name_off;
		if (name_addr < cl.tag_base || (name_addr - cl.tag_base) >= tag_sz)
			continue;
		name_off = (size_t)(name_addr - cl.tag_base);
		tname = (char const *)(tag_buf + name_off);
		if (!memchr(tname, 0, (size_t)tag_sz - name_off))
			continue;
		if ((grp == req_group || (req_group == 'mod2' && grp == 'mode')) &&
			_stricmp(tname, lookup_path) == 0)
		{
			root_abs_idx = i;
			break;
		}
	}

	if (root_abs_idx < 0)
	{
		free(tag_buf);
		return NONE;
	}

	cl.visited = (uint8_t *)calloc((size_t)tag_count, sizeof(uint8_t));
	cl.order = (int32_t *)calloc((size_t)tag_count, sizeof(int32_t));
	cl.runtime_handles = (long *)malloc((size_t)tag_count * sizeof(long));
	cl.cloned_roots = (uint8_t **)calloc((size_t)tag_count, sizeof(uint8_t *));
	if (!cl.visited || !cl.order || !cl.runtime_handles || !cl.cloned_roots)
	{
		free(cl.visited);
		free(cl.order);
		free(cl.runtime_handles);
		free(cl.cloned_roots);
		free(tag_buf);
		return NONE;
	}
	for (i = 0; i < tag_count; i++)
		cl.runtime_handles[i] = NONE;

	/* 1. Collect transitive tag dependency closure via OpenCE's tag_schema_group_lists */
	xbox_visit_tag_index(&cl, root_abs_idx);

	/* 2. Allocate root tag definitions and register them in global_tag_instances */
	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, p0, p1, name_addr, data_addr;
		char const *tname;
		char reg_name[256];
		struct tag_schema_group const *schema;
		size_t root_sz;
		uint8_t *root_buf;

		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00);
		p0 = *(uint32_t const *)(tag_buf + io + 0x04);
		p1 = *(uint32_t const *)(tag_buf + io + 0x08);
		name_addr = *(uint32_t const *)(tag_buf + io + 0x10);
		data_addr = *(uint32_t const *)(tag_buf + io + 0x14);
		tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
		schema = forge_runtime_schema_group_get(grp);

		if (!schema || !schema->definition || schema->definition->size <= 0)
			continue;
		root_sz = (size_t)schema->definition->size;
		root_buf = (uint8_t *)forge_rt_track_alloc(calloc(1, root_sz < 64u ? 64u : root_sz));
		if (!root_buf)
			continue;
		memcpy(root_buf, tag_buf + (data_addr - cl.tag_base), root_sz);
		cl.cloned_roots[abs_idx] = root_buf;
		if (is_red_beam_variant)
		{
			if (abs_idx == root_abs_idx)
				snprintf(reg_name, sizeof(reg_name), "%s", req_path);
			else
				snprintf(reg_name, sizeof(reg_name), "%s__red", tname);
		}
		else if (abs_idx != root_abs_idx && tag_loaded((long)grp, tname) != NONE)
		{
			snprintf(reg_name, sizeof(reg_name), "%s__f%d", tname, s_dyn_tags.count);
		}
		else
		{
			snprintf(reg_name, sizeof(reg_name), "%s", tname);
		}
		cl.runtime_handles[abs_idx] = append_runtime_tag_instance(
			(long)grp,
			schema->parent_group_tags[0] ? (long)schema->parent_group_tags[0] : (long)p0,
			schema->parent_group_tags[1] ? (long)schema->parent_group_tags[1] : (long)p1,
			reg_name,
			root_buf);
	}

	/* 3. Relocate all nested tag_blocks, tag_data, and tag_references */
	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, data_addr;
		struct tag_schema_group const *schema;
		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00);
		data_addr = *(uint32_t const *)(tag_buf + io + 0x14);
		schema = forge_runtime_schema_group_get(grp);
		if (cl.cloned_roots[abs_idx] && schema && schema->definition)
		{
			xbox_relocate_schema_elements(
				&cl,
				schema->definition,
				cl.cloned_roots[abs_idx],
				data_addr - cl.tag_base,
				1,
				1);
		}
	}

	/* 4. Initialize Xbox 'bitm' hardware textures and 'mode' hardware vertex/triangle buffers using OpenCE's native API */
	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, data_addr;
		uint8_t *root_buf;

		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00);
		data_addr = *(uint32_t const *)(tag_buf + io + 0x14);
		root_buf = cl.cloned_roots[abs_idx];

		if (!root_buf || cl.runtime_handles[abs_idx] == NONE)
			continue;

		if (grp == 'bitm')
		{
			struct bitmap_group *bgrp = (struct bitmap_group *)root_buf;
			int b_idx;
			for (b_idx = 0; b_idx < bgrp->bitmaps.count && bgrp->bitmaps.address; b_idx++)
			{
				struct bitmap_data *bmp = (struct bitmap_data *)((uint8_t *)bgrp->bitmaps.address + (size_t)b_idx * 48u);
				long src_off = bmp->pixels_offset;
				long src_sz = bmp->pixels_size;
				long req_bytes;
				uint32_t read_bytes, alloc_bytes;
				uint8_t *pix_mem;
				D3DBaseTexture *tex;

				/* Clear cache/external bits & offsets before any early continue so _texture_cache_bitmap_get_hardware_format never reads from the active map */
				bmp->flags &= (uint16_t)~(0x0080u | 0x0100u | 0x0200u);
				bmp->pixels_offset = 0;
				bmp->pixels_size = 0;
				bmp->tag_index = cl.runtime_handles[abs_idx];
				bmp->cache_block_index = NONE;
				bmp->base_address = NULL;
				bmp->hardware_format = NULL;

				if (bmp->width <= 0 || bmp->height <= 0 || bmp->depth <= 0 || src_off < 2048)
					continue;
				req_bytes = rasterizer_xbox_bitmap_get_pixel_data_size(bmp);
				if (req_bytes <= 0)
					continue;
				read_bytes = (src_sz > 0 && src_sz < req_bytes) ? (uint32_t)src_sz : (uint32_t)req_bytes;
				alloc_bytes = (uint32_t)req_bytes;
				if ((uint32_t)src_sz > alloc_bytes && src_sz <= 16 * 1024 * 1024)
					alloc_bytes = (uint32_t)src_sz;

				pix_mem = (uint8_t *)forge_phys_alloc(alloc_bytes);
				if (!pix_mem)
					continue;
				tex = (D3DBaseTexture *)forge_session_calloc(sizeof(D3DBaseTexture));
				if (!tex)
					continue;
				if (tag_import_pack_read(donor, src_off, (long)read_bytes, pix_mem) != (long)read_bytes)
					continue;
				if (is_red_beam_variant && bmp->format == 14)
				{
					uint32_t name_addr = *(uint32_t const *)(tag_buf + io + 0x10);
					char const *btname = (name_addr >= cl.tag_base && (name_addr - cl.tag_base) < tag_sz)
						? (char const *)(tag_buf + (name_addr - cl.tag_base))
						: "";
					if (strstr(btname, "jackal shield") != NULL || strstr(btname, "static blue") != NULL)
						runtime_tint_dxt1_blue_to_red(pix_mem, read_bytes);
				}
				bmp->base_address = pix_mem;
				halo_custom_edition_texels_channels(bmp->base_address, 0 /* _custom_edition_channels_xbox */);

				/* Exact OpenCE texture_cache_initialize_hardware_format (source/cache/xbox_texture_cache.c:613-647) */
				tex->Data = 0;
				tex->Lock = 0;
				tex->Common = D3DCOMMON_TYPE_TEXTURE | 1;
				if (TEST_FLAG(bmp->flags, 4 /* _bitmap_linear_bit */))
				{
					tex->Format =
						(bitmap_format_to_d3d_linear_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
						(1 << D3DFORMAT_MIPMAP_SHIFT) |
						(2 << D3DFORMAT_DIMENSION_SHIFT) |
						D3DFORMAT_BORDERSOURCE_COLOR |
						D3DFORMAT_DMACHANNEL_A;
					tex->Size =
						(((bitmap_mipmap_get_row_pitch(bmp, 0) + D3DTEXTURE_PITCH_ALIGNMENT - 1) / D3DTEXTURE_PITCH_ALIGNMENT - 1)
							<< D3DSIZE_PITCH_SHIFT) |
						((bmp->height - 1) << D3DSIZE_HEIGHT_SHIFT) |
						(bmp->width - 1);
				}
				else
				{
					tex->Format =
						(floor_log2(bmp->depth) << D3DFORMAT_PSIZE_SHIFT) |
						(floor_log2(bmp->height) << D3DFORMAT_VSIZE_SHIFT) |
						(floor_log2(bmp->width) << D3DFORMAT_USIZE_SHIFT) |
						(bitmap_format_to_d3d_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
						((bmp->type == 1 /* _bitmap_type_3d */ ? 3 : 2) << D3DFORMAT_DIMENSION_SHIFT) |
						((rasterizer_xbox_bitmap_get_max_mipmap_count(bmp) + 1) << D3DFORMAT_MIPMAP_SHIFT) |
						(bmp->type == 2 /* _bitmap_type_cube_map */ ? D3DFORMAT_CUBEMAP : 0) |
						D3DFORMAT_BORDERSOURCE_COLOR |
						D3DFORMAT_DMACHANNEL_A;
					tex->Size = 0;
				}
				IDirect3DBaseTexture8_Register(tex, bmp->base_address);
				forge_track_d3d_texture(tex);
				bmp->hardware_format = tex;
			}
		}
		else if (grp == 'senv' || grp == 'soso' || grp == 'sotr' || grp == 'schi' ||
				 grp == 'scex' || grp == 'swat' || grp == 'sgla' || grp == 'smet' || grp == 'spla')
		{
			int16_t stype = 4;
			if (grp == 'senv') stype = 3;
			else if (grp == 'soso') stype = 4;
			else if (grp == 'sotr') stype = 5;
			else if (grp == 'schi' || grp == 'scex') stype = 6;
			else if (grp == 'swat') stype = 7;
			else if (grp == 'sgla') stype = 8;
			else if (grp == 'smet') stype = 9;
			else if (grp == 'spla') stype = 10;
			*(int16_t *)(root_buf + 0x24u) = stype;
		}
		else if (grp == 'snd!')
		{
			struct sound_definition *sdef = (struct sound_definition *)root_buf;
			int pr_i, pm_i;
			sdef->promotion_sound.index = NONE;
			sdef->promotion_count = 0;
			for (pr_i = 0; pr_i < sdef->pitch_ranges.count && sdef->pitch_ranges.address; pr_i++)
			{
				struct sound_pitch_range *pr = (struct sound_pitch_range *)((uint8_t *)sdef->pitch_ranges.address + (size_t)pr_i * sizeof(struct sound_pitch_range));
				pr->played_permutation_mask = 0xFFFFFFFFu;
				pr->previous_permutation_index = NONE;
				pr->forced_permutation_index = NONE;
				for (pm_i = 0; pm_i < pr->permutations.count && pr->permutations.address; pm_i++)
				{
					struct sound_permutation *perm = (struct sound_permutation *)((uint8_t *)pr->permutations.address + (size_t)pm_i * sizeof(struct sound_permutation));
					perm->unknown0 = NONE;
					perm->unknown1 = 0;
					perm->unknown2 = (unsigned long)cl.runtime_handles[abs_idx];
					perm->unknown3 = (unsigned long)cl.runtime_handles[abs_idx];
					perm->samples.address = NULL;
					if (perm->samples.size > 0 && perm->samples.size <= MAXIMUM_SOUND_DATA_SIZE &&
						perm->samples.file_offset >= 2048)
					{
						void *sbuf = malloc((size_t)perm->samples.size);
						if (sbuf && tag_import_pack_read(donor, (long)perm->samples.file_offset,
								(long)perm->samples.size, sbuf) == (long)perm->samples.size)
						{
							forge_rt_track_alloc(sbuf);
							perm->samples.address = sbuf;
							perm->samples.file_offset = 0;
							forge_register_dyn_sound_perm(perm);
						}
						else
						{
							free(sbuf);
							perm->samples.size = 0;
						}
					}
					else
					{
						perm->samples.size = 0;
					}
				}
			}
		}
		else if (grp == 'mode')
		{
			uint32_t mod_off = data_addr - cl.tag_base;
			int32_t geom_cnt = *(int32_t const *)(root_buf + 0xD0u);
			uint8_t *geom_base = *(uint8_t **)(root_buf + 0xD4u);
			int32_t shdr_cnt = *(int32_t const *)(root_buf + 0xDCu);
			uint8_t *shdr_base = *(uint8_t **)(root_buf + 0xE0u);
			uint32_t src_geom_addr = *(uint32_t const *)(tag_buf + mod_off + 0xD4u);
			int g_idx, s_idx;

			if (!(*(float const *)(root_buf + 0x30u) > 0.0001f && *(float const *)(root_buf + 0x30u) < 10000.0f))
				*(float *)(root_buf + 0x30u) = 1.0f;
			if (!(*(float const *)(root_buf + 0x34u) > 0.0001f && *(float const *)(root_buf + 0x34u) < 10000.0f))
				*(float *)(root_buf + 0x34u) = 1.0f;

			/* Shift beam emitter root node down by 6.5 world units (~10m in Forge HUD) so its flare collar sits at the placement origin */
			if (is_red_beam_variant || _stricmp(req_path, "levels\\a30\\devices\\beam emitter\\beam emitter") == 0)
			{
				int32_t node_cnt = *(int32_t const *)(root_buf + 0xB8u);
				uint8_t *node_base = *(uint8_t **)(root_buf + 0xBCu);
				if (node_cnt > 0 && node_base)
					*(float *)(node_base + 48u) = -6.5f;
			}

			for (s_idx = 0; s_idx < shdr_cnt && shdr_base; s_idx++)
			{
				int16_t *perm_idx_ptr = (int16_t *)(shdr_base + (size_t)s_idx * 32u + 16u);
				if (*perm_idx_ptr < 0)
					*perm_idx_ptr = 0;
			}

			if (geom_cnt > 0 && geom_base && src_geom_addr >= cl.tag_base &&
				(uint64_t)(src_geom_addr - cl.tag_base) + (uint64_t)geom_cnt * 48u <= tag_sz)
			{
				for (g_idx = 0; g_idx < geom_cnt; g_idx++)
				{
					uint8_t *dst_geom = geom_base + (size_t)g_idx * 48u;
					uint32_t src_g_off = (src_geom_addr - cl.tag_base) + (uint32_t)g_idx * 48u;
					int32_t part_cnt = *(int32_t const *)(dst_geom + 36u);
					uint8_t *dst_parts = *(uint8_t **)(dst_geom + 40u);
					uint32_t src_part_addr = *(uint32_t const *)(tag_buf + src_g_off + 40u);
					int p_idx;

					if (part_cnt <= 0 || !dst_parts || src_part_addr < cl.tag_base ||
						(uint64_t)(src_part_addr - cl.tag_base) + (uint64_t)part_cnt * 104u > tag_sz)
						continue;

					for (p_idx = 0; p_idx < part_cnt; p_idx++)
					{
						uint8_t *dst_part = dst_parts + (size_t)p_idx * 104u;
						uint32_t p_off = (src_part_addr - cl.tag_base) + (uint32_t)p_idx * 104u;
						int16_t tri_type = *(int16_t const *)(tag_buf + p_off + 68u);
						int32_t tri_count = *(int32_t const *)(tag_buf + p_off + 72u);
						uint32_t tb_hw_addr = *(uint32_t const *)(tag_buf + p_off + 80u);
						int16_t vtx_type = *(int16_t const *)(tag_buf + p_off + 84u);
						int32_t vtx_count = *(int32_t const *)(tag_buf + p_off + 88u);
						uint32_t vb_hw_addr = *(uint32_t const *)(tag_buf + p_off + 100u);

						memset(dst_part + 68u, 0, 36u);
						((struct vertex_buffer *)(dst_part + 84u))->type = _rasterizer_vertex_type_model_compressed;
						if (tri_count > 0 && vtx_count > 0 &&
							tb_hw_addr >= cl.tag_base && (tb_hw_addr - cl.tag_base) + 12u <= tag_sz &&
							vb_hw_addr >= cl.tag_base && (vb_hw_addr - cl.tag_base) + 12u <= tag_sz)
						{
							uint32_t ib_data_addr = *(uint32_t const *)(tag_buf + (tb_hw_addr - cl.tag_base) + 4u);
							uint32_t vb_data_addr = *(uint32_t const *)(tag_buf + (vb_hw_addr - cl.tag_base) + 4u);
							uint32_t comp_sz = (uint32_t)vtx_count * 32u;
							uint32_t idx_sz = (tri_type == _triangle_buffer_type_precompiled_strip)
								? ((uint32_t)tri_count + 2u) * 2u
								: (uint32_t)tri_count * 6u;

							if (ib_data_addr >= cl.tag_base && (ib_data_addr - cl.tag_base) + idx_sz <= tag_sz &&
								vb_data_addr >= cl.tag_base && (vb_data_addr - cl.tag_base) + comp_sz <= tag_sz)
							{
								void *hw_verts = forge_phys_alloc(comp_sz);
								void *hw_tris = forge_phys_alloc(idx_sz);
								if (hw_verts && hw_tris)
								{
									memcpy(hw_verts, tag_buf + (vb_data_addr - cl.tag_base), comp_sz);
									memcpy(hw_tris, tag_buf + (ib_data_addr - cl.tag_base), idx_sz);
									rasterizer_vertex_buffer_new(
										(struct vertex_buffer *)(dst_part + 84u),
										vtx_type ? vtx_type : _rasterizer_vertex_type_model_compressed,
										vtx_count,
										hw_verts,
										(long)comp_sz);
									rasterizer_triangle_buffer_new(
										(struct triangle_buffer *)(dst_part + 68u),
										tri_type,
										tri_count,
										hw_tris);
									forge_track_vb((struct vertex_buffer *)(dst_part + 84u));
									forge_track_tb((struct triangle_buffer *)(dst_part + 68u));
								}
							}
						}
					}
				}
			}
			models_fix_transparent_part_links();
		}
		else if (grp == 'vehi')
		{
			struct unit_definition *ud = (struct unit_definition *)root_buf;
			ud->unit.flags |= FLAG(_unit_has_entrance_points_inside_bounding_sphere_bit);
		}
		else if (grp == 'antr')
		{
			/* Clear _animation_world_relative_bit (0x0002) on scenery/character animations (e.g. flood_captain in d20)
			 * so placed objects render at their placed world position rather than teleporting to campaign cutscene coordinates. */
			int32_t anim_cnt = *(int32_t const *)(root_buf + 0x74u);
			uint8_t *anim_base = *(uint8_t **)(root_buf + 0x78u);
			float n0_tx = 0.0f, n0_ty = 0.0f, n0_tz = 0.0f;
			int m_k, a_idx;

			for (m_k = 0; m_k < cl.order_count; m_k++)
			{
				int m_abs = cl.order[m_k];
				uint32_t m_io = 0;
				if (!forge_donor_inst_entry_offset(cl.inst_off, m_abs, cl.tag_sz, &m_io))
					continue;
				if (*(uint32_t const *)(tag_buf + m_io + 0x00) == 'mode' && cl.cloned_roots[m_abs])
				{
					uint8_t const *mod_buf = cl.cloned_roots[m_abs];
					int32_t n_cnt = *(int32_t const *)(mod_buf + 0xB8u);
					uint8_t const *n_base = *(uint8_t *const *)(mod_buf + 0xBCu);
					if (n_cnt > 0 && n_base)
					{
						float tx = *(float const *)(n_base + 40u);
						float ty = *(float const *)(n_base + 44u);
						float tz = *(float const *)(n_base + 48u);
						if (tx > -10.0f && tx < 10.0f && ty > -10.0f && ty < 10.0f && tz > -10.0f && tz < 10.0f)
						{
							n0_tx = tx;
							n0_ty = ty;
							n0_tz = tz;
						}
					}
					break;
				}
			}

			for (a_idx = 0; a_idx < anim_cnt && anim_base; a_idx++)
			{
				uint8_t *anim = anim_base + (size_t)a_idx * 180u;
				uint16_t aflags = *(uint16_t const *)(anim + 0x3Au);
				if (aflags & 0x0002u)
				{
					*(uint16_t *)(anim + 0x3Au) = (uint16_t)(aflags & ~0x0002u);
					if (!(aflags & 0x0001u))
					{
						uint32_t trans_flags0 = *(uint32_t const *)(anim + 0x5Cu);
						uint32_t rot_flags0 = *(uint32_t const *)(anim + 0x64u);
						uint32_t n0_trans_off = (rot_flags0 & 1u) ? 0u : 8u;
						if (!(trans_flags0 & 1u))
						{
							int32_t def_sz = *(int32_t const *)(anim + 0x80u);
							uint8_t *def_ptr = *(uint8_t **)(anim + 0x88u);
							if (def_ptr && def_sz >= (int32_t)(n0_trans_off + 12u))
							{
								*(float *)(def_ptr + n0_trans_off + 0u) = n0_tx;
								*(float *)(def_ptr + n0_trans_off + 4u) = n0_ty;
								*(float *)(def_ptr + n0_trans_off + 8u) = n0_tz;
							}
						}
						else
						{
							int16_t frame_cnt = *(int16_t const *)(anim + 0x24u);
							int16_t frame_sz = *(int16_t const *)(anim + 0x26u);
							int32_t fdata_sz = *(int32_t const *)(anim + 0x94u);
							uint8_t *fdata_ptr = *(uint8_t **)(anim + 0x9Cu);
							int f_i;
							for (f_i = 0; f_i < frame_cnt && frame_sz >= (int16_t)(n0_trans_off + 12u) && fdata_ptr; f_i++)
							{
								uint32_t f_off = (uint32_t)f_i * (uint32_t)frame_sz + n0_trans_off;
								if (f_off + 12u <= (uint32_t)fdata_sz)
								{
									*(float *)(fdata_ptr + f_off + 0u) = n0_tx;
									*(float *)(fdata_ptr + f_off + 4u) = n0_ty;
									*(float *)(fdata_ptr + f_off + 8u) = n0_tz;
								}
							}
						}
					}
				}
			}
		}
		else if (grp == 'ligh')
		{
			patch_light_definition_buffer(root_buf);
			if (is_red_beam_variant)
			{
				*(float *)(root_buf + 0x38u) = 1.0f;
				*(float *)(root_buf + 0x3Cu) = 1.0f;
				*(float *)(root_buf + 0x40u) = 0.12f;
				*(float *)(root_buf + 0x44u) = 0.08f;
				*(float *)(root_buf + 0x48u) = 1.0f;
				*(float *)(root_buf + 0x4Cu) = 1.0f;
				*(float *)(root_buf + 0x50u) = 0.18f;
				*(float *)(root_buf + 0x54u) = 0.10f;
			}
		}
		else if (grp == 'lens' && is_red_beam_variant)
		{
			int32_t refl_cnt = *(int32_t const *)(root_buf + 0xC4u);
			uint8_t *refl_base = *(uint8_t *const *)(root_buf + 0xC8u);
			int r_idx;
			for (r_idx = 0; r_idx < refl_cnt && refl_base; r_idx++)
			{
				uint8_t *rf = refl_base + (size_t)r_idx * 128u;
				*(float *)(rf + 0x40u) = 1.0f;
				*(float *)(rf + 0x44u) = 1.0f;
				*(float *)(rf + 0x48u) = 0.12f;
				*(float *)(rf + 0x4Cu) = 0.08f;
				*(float *)(rf + 0x50u) = 1.0f;
				*(float *)(rf + 0x54u) = 1.0f;
				*(float *)(rf + 0x58u) = 0.18f;
				*(float *)(rf + 0x5Cu) = 0.10f;
				*(float *)(rf + 0x60u) = 1.0f;
				*(float *)(rf + 0x64u) = 1.0f;
				*(float *)(rf + 0x68u) = 0.12f;
				*(float *)(rf + 0x6Cu) = 0.08f;
			}
		}
	}

	root_handle = cl.runtime_handles[root_abs_idx];
	if (root_handle != NONE &&
		(req_group == 'bipd' || req_group == 'vehi' || req_group == 'weap' ||
		 req_group == 'eqip' || req_group == 'scen' || req_group == 'mach' ||
		 req_group == 'ctrl' || req_group == 'lifi') &&
		!forge_validate_donor_object_tag_ext((int32_t)root_handle))
	{
		forge_set_status("Rejected invalid donor object tag");
		root_handle = NONE;
	}
	if (root_handle != NONE)
	{
		if (req_group == 'vehi')
			patch_vehicle_tag_for_player_driving(root_handle, req_path);
		else if (req_group == 'scen' || req_group == 'mach' || req_group == 'lifi' || req_group == 'ctrl')
			patch_forge_device_and_light_tag_runtime(root_handle, req_group, req_path);
		if (s_dyn_tags.count < FORGE_MAX_DYNAMIC_TAGS)
		{
			struct forge_dynamic_tag_entry *entry = &s_dyn_tags.entries[s_dyn_tags.count++];
			memset(entry, 0, sizeof(*entry));
			entry->group_tag = req_group;
			snprintf(entry->tag_path, sizeof(entry->tag_path), "%s", req_path);
			entry->definition_index = root_handle;
			entry->part_count = 0; /* 0 = rendered natively by Halo's render_model! */
			entry->bounding_radius = cl.cloned_roots[root_abs_idx]
				? *(float const *)(cl.cloned_roots[root_abs_idx] + 0x04u)
				: 1.5f;
			if (!(entry->bounding_radius > 0.1f && entry->bounding_radius < 100.0f))
				entry->bounding_radius = 1.5f;
		}
		if (out_actual_group)
			*out_actual_group = (uint32_t)tag_get_group_tag(root_handle);
	}

	free(cl.visited);
	free(cl.order);
	free(cl.runtime_handles);
	free(cl.cloned_roots);
	free(tag_buf);
	return root_handle;
}

static struct tag_import_donor *forge_stock_donor_of(char const *file_path)
{
	if (!file_path || !file_path[0])
		return NULL;
	if (s_stock_idx_donor && _stricmp(s_stock_idx_donor_path, file_path) == 0)
		return s_stock_idx_donor;
	if (s_stock_idx_donor)
	{
		tag_import_pack_close(s_stock_idx_donor);
		s_stock_idx_donor = NULL;
		s_stock_idx_donor_path[0] = '\0';
	}
	s_stock_idx_donor = tag_import_pack_open(NULL, file_path);
	if (s_stock_idx_donor)
		snprintf(s_stock_idx_donor_path, sizeof(s_stock_idx_donor_path), "%s", file_path);
	return s_stock_idx_donor;
}

/* the pack's map open now: it is kept, a level's objects mostly coming from
the same one, and let go with the level */
static struct tag_import_donor *forge_pack_donor_of(int map_index)
{
	long pack = port_tag_packs_find(FORGE_PACK);

	if (pack < 0 || map_index < 0 || map_index >= (int)port_tag_packs_map_count(pack))
		return NULL;
	if (s_forge_pack_donor && s_forge_pack_donor_map == map_index)
		return s_forge_pack_donor;
	forge_pack_donor_close();
	s_forge_pack_donor = tag_import_pack_open(FORGE_PACK, port_tag_packs_map(pack, map_index));
	s_forge_pack_donor_map = s_forge_pack_donor ? map_index : -1;
	return s_forge_pack_donor;
}

/* a default tag: from the map of the pack the palette found it in, or any
map of the pack that has it (an old saved map's, off the palette) */
static long load_native_xbox_tag_runtime(
	uint32_t req_group,
	char const *req_path,
	uint32_t *out_actual_group)
{
	long pack = port_tag_packs_find(FORGE_PACK);
	int count = pack < 0 ? 0 : (int)port_tag_packs_map_count(pack);
	int known = -1;
	int i;

	if (!req_path || !req_path[0] || !tag_pack_ready(FORGE_PACK))
		return NONE;
	for (i = 0; i < g_forge.catalog_count; i++)
	{
		if ((g_forge.catalog[i].group_tag == req_group ||
			 (req_group == 'actv' && g_forge.catalog[i].group_tag == FORGE_GROUP_AI_SPAWN)) &&
			g_forge.catalog[i].pad && _stricmp(g_forge.catalog[i].tag_path, req_path) == 0)
		{
			known = (int)g_forge.catalog[i].pad - 1;
			break;
		}
	}
	if (known >= 0)
	{
		struct tag_import_donor *donor = forge_pack_donor_of(known);
		long handle = donor ? load_native_xbox_tag_from_pack(donor, req_group, req_path, out_actual_group) : NONE;

		if (handle != NONE)
			return handle;
	}
	else if (s_forge_pack_donor && s_forge_pack_donor_map >= 0)
	{
		long handle = load_native_xbox_tag_from_pack(s_forge_pack_donor, req_group, req_path, out_actual_group);
		if (handle != NONE)
			return handle;
	}
	for (i = 0; i < count; i++)
	{
		struct tag_import_donor *donor;
		long handle;

		if (i == known || (known < 0 && i == s_forge_pack_donor_map))
			continue;
		donor = forge_pack_donor_of(i);
		handle = donor ? load_native_xbox_tag_from_pack(donor, req_group, req_path, out_actual_group) : NONE;
		if (handle != NONE)
			return handle;
	}
	return NONE;
}

static FILE *open_sibling_resource_map(char const *map_path, char const *leaf_map)
{
	char cand[512];
	FILE *fp;
	if (map_path && map_path[0])
	{
		char dir[512];
		char *s1, *s2, *cut;
		snprintf(dir, sizeof(dir), "%s", map_path);
		s1 = strrchr(dir, '\\');
		s2 = strrchr(dir, '/');
		cut = (s1 && s2) ? ((s1 > s2) ? s1 : s2) : (s1 ? s1 : s2);
		if (cut)
		{
			*cut = '\0';
			snprintf(cand, sizeof(cand), "%s/%s", dir, leaf_map);
			fp = fopen(cand, "rb");
			if (fp) return fp;
		}
	}
	{
		char xbox_p[512];
		snprintf(xbox_p, sizeof(xbox_p), "d:\\custom_maps\\%s", leaf_map);
		platform_translate_path(xbox_p, cand, sizeof(cand));
		fp = fopen(cand, "rb");
		if (fp) return fp;
		snprintf(xbox_p, sizeof(xbox_p), "d:\\maps\\%s", leaf_map);
		platform_translate_path(xbox_p, cand, sizeof(cand));
		fp = fopen(cand, "rb");
		if (fp) return fp;
	}
	snprintf(cand, sizeof(cand), "custom_maps/%s", leaf_map);
	fp = fopen(cand, "rb");
	if (fp) return fp;
	snprintf(cand, sizeof(cand), "maps/%s", leaf_map);
	fp = fopen(cand, "rb");
	if (fp) return fp;
	snprintf(cand, sizeof(cand), "assets/maps/%s", leaf_map);
	return fopen(cand, "rb");
}

static uint8_t const *rt_mcc_hud_bitm_cb(
	void const *user,
	int32_t tag_handle_or_idx,
	uint16_t *out_flags,
	uint16_t *out_w,
	uint16_t *out_h)
{
	struct bitmap_group const *bgrp;
	long tag_cnt = 0;
	uint32_t slot;
	(void)user;
	if (tag_handle_or_idx == NONE)
		return NULL;
	if (!cache_files_tag_instances(&tag_cnt) || tag_cnt <= 0)
		return NULL;
	slot = (uint32_t)tag_handle_or_idx & 0xFFFFu;
	if ((long)slot >= tag_cnt || tag_get_group_tag(tag_handle_or_idx) != 'bitm')
		return NULL;
	bgrp = (struct bitmap_group const *)tag_get('bitm', tag_handle_or_idx);
	if (!bgrp)
		return NULL;
	if (out_flags) *out_flags = (uint16_t)bgrp->flags;
	if (bgrp->bitmaps.count > 0 && bgrp->bitmaps.address)
	{
		struct bitmap_data const *b0 = (struct bitmap_data const *)bgrp->bitmaps.address;
		if (out_w) *out_w = (uint16_t)b0->width;
		if (out_h) *out_h = (uint16_t)b0->height;
	}
	else
	{
		if (out_w) *out_w = 0u;
		if (out_h) *out_h = 0u;
	}
	return (uint8_t const *)bgrp;
}

static void rt_sanitize_unit_vec3(float *v, float dx, float dy, float dz)
{
	float x = v[0], y = v[1], z = v[2];
	if (!(x == x && y == y && z == z) ||
		fabsf(x) > 100.0f || fabsf(y) > 100.0f || fabsf(z) > 100.0f)
	{
		v[0] = dx; v[1] = dy; v[2] = dz;
		return;
	}
	if (fabsf(x) > 1.0f || fabsf(y) > 1.0f || fabsf(z) > 1.0f)
	{
		float len = sqrtf(x * x + y * y + z * z);
		if (len > 1e-6f)
		{
			v[0] = x / len;
			v[1] = y / len;
			v[2] = z / len;
		}
		else
		{
			v[0] = dx; v[1] = dy; v[2] = dz;
		}
	}
}

struct rt_bitm_job
{
	int32_t src_abs_idx;
	struct bitmap_group *bgrp;
	long runtime_handle;
	char src_tag_name[256];
	unsigned usage; /* OF_MCC_CH_ORDINARY / MULTIPURPOSE / HUD_METER */
	int already_loaded;
};

static long rt_find_bitm_job_by_handle(
	struct rt_bitm_job const *jobs,
	int job_count,
	long hdl)
{
	int i;
	if (hdl == NONE)
		return -1;
	for (i = 0; i < job_count; i++)
	{
		if (jobs[i].runtime_handle == hdl)
			return (long)i;
	}
	return -1;
}

static struct bitmap_group *rt_clone_runtime_bitmap_group(
	struct bitmap_group const *src,
	char const *clone_name,
	long *out_handle)
{
	struct bitmap_group *copy;
	long hdl;
	int i;

	if (out_handle) *out_handle = NONE;
	if (!src || !clone_name || !clone_name[0])
		return NULL;
	copy = (struct bitmap_group *)calloc(1, sizeof(*copy));
	if (!copy)
		return NULL;
	*copy = *src;
	memset(&copy->import_bitmap, 0, sizeof(copy->import_bitmap));
	memset(&copy->pixel_data, 0, sizeof(copy->pixel_data));

	if (src->sequences.count > 0 && src->sequences.address)
	{
		size_t ssz = (size_t)src->sequences.count * sizeof(struct bitmap_group_sequence);
		struct bitmap_group_sequence *seqs = (struct bitmap_group_sequence *)malloc(ssz);
		if (!seqs) { free(copy); return NULL; }
		memcpy(seqs, src->sequences.address, ssz);
		copy->sequences.address = seqs;
		for (i = 0; i < copy->sequences.count; i++)
		{
			if (seqs[i].sprites.count > 0 && seqs[i].sprites.address)
			{
				size_t p_sz = (size_t)seqs[i].sprites.count * sizeof(struct bitmap_group_sprite);
				void *sp = malloc(p_sz);
				if (sp) memcpy(sp, seqs[i].sprites.address, p_sz);
				else seqs[i].sprites.count = 0;
				seqs[i].sprites.address = sp;
			}
			else
			{
				seqs[i].sprites.address = NULL;
			}
		}
	}
	else
	{
		copy->sequences.count = 0;
		copy->sequences.address = NULL;
	}

	if (src->bitmaps.count > 0 && src->bitmaps.address)
	{
		size_t bsz = (size_t)src->bitmaps.count * sizeof(struct bitmap_data);
		void *bmps = malloc(bsz);
		if (!bmps)
		{
			if (copy->sequences.address)
			{
				struct bitmap_group_sequence *seqs = (struct bitmap_group_sequence *)copy->sequences.address;
				for (i = 0; i < copy->sequences.count; i++)
					free(seqs[i].sprites.address);
				free(seqs);
			}
			free(copy);
			return NULL;
		}
		memcpy(bmps, src->bitmaps.address, bsz);
		copy->bitmaps.address = bmps;
	}
	else
	{
		copy->bitmaps.count = 0;
		copy->bitmaps.address = NULL;
	}

	hdl = append_runtime_tag_instance('bitm', NONE, NONE, clone_name, copy);
	if (hdl == NONE)
	{
		free(copy->bitmaps.address);
		if (copy->sequences.address)
		{
			struct bitmap_group_sequence *seqs = (struct bitmap_group_sequence *)copy->sequences.address;
			for (i = 0; i < copy->sequences.count; i++)
				free(seqs[i].sprites.address);
			free(seqs);
		}
		free(copy);
		return NULL;
	}
	forge_rt_track_alloc(copy);
	if (copy->sequences.address)
	{
		struct bitmap_group_sequence *seqs = (struct bitmap_group_sequence *)copy->sequences.address;
		forge_rt_track_alloc(seqs);
		for (i = 0; i < copy->sequences.count; i++)
			forge_rt_track_alloc(seqs[i].sprites.address);
	}
	forge_rt_track_alloc(copy->bitmaps.address);
	if (out_handle) *out_handle = hdl;
	return copy;
}

static void rt_mark_or_specialize_bitm_ref(
	uint8_t *tag_ref_bytes,
	unsigned wanted_usage,
	struct rt_bitm_job *jobs,
	int *io_job_count,
	int max_jobs,
	uint32_t source_format)
{
	long hdl;
	long j_idx;
	int k;

	if (!tag_ref_bytes || source_format == _openforge_fmt_xbox_v5)
		return;
	hdl = *(long const *)(tag_ref_bytes + 0x0Cu);
	if (hdl == NONE)
		return;
	j_idx = rt_find_bitm_job_by_handle(jobs, *io_job_count, hdl);
	if (j_idx < 0)
		return;

	if (jobs[j_idx].usage == 0u || jobs[j_idx].usage == wanted_usage)
	{
		jobs[j_idx].usage = wanted_usage;
		return;
	}

	/* Check if an existing clone already handles this (src_abs_idx, wanted_usage) */
	for (k = 0; k < *io_job_count; k++)
	{
		if (jobs[k].src_abs_idx == jobs[j_idx].src_abs_idx && jobs[k].usage == wanted_usage)
		{
			char const *reg_nm = tag_get_name(jobs[k].runtime_handle);
			*(long *)(tag_ref_bytes + 0x0Cu) = jobs[k].runtime_handle;
			if (reg_nm && reg_nm[0])
				*(char const **)(tag_ref_bytes + 0x04u) = reg_nm;
			return;
		}
	}

	if (jobs[j_idx].already_loaded)
		return;

	if (*io_job_count < max_jobs)
	{
		char cname[256];
		long clone_hdl = NONE;
		struct bitmap_group *clone_bgrp;
		snprintf(cname, sizeof(cname), "%s__rt_%u_%d",
			jobs[j_idx].src_tag_name, wanted_usage, s_dyn_tags.count);
		clone_bgrp = rt_clone_runtime_bitmap_group(jobs[j_idx].bgrp, cname, &clone_hdl);
		if (clone_bgrp && clone_hdl != NONE)
		{
			char const *reg_nm = tag_get_name(clone_hdl);
			struct rt_bitm_job *nj = &jobs[(*io_job_count)++];
			memset(nj, 0, sizeof(*nj));
			nj->src_abs_idx = jobs[j_idx].src_abs_idx;
			nj->bgrp = clone_bgrp;
			nj->runtime_handle = clone_hdl;
			snprintf(nj->src_tag_name, sizeof(nj->src_tag_name), "%s", jobs[j_idx].src_tag_name);
			nj->usage = wanted_usage;
			nj->already_loaded = 0;
			*(long *)(tag_ref_bytes + 0x0Cu) = clone_hdl;
			if (reg_nm && reg_nm[0])
				*(char const **)(tag_ref_bytes + 0x04u) = reg_nm;
		}
	}
}

static void rt_register_bitmap_hw_texture(
	struct bitmap_data *bmp,
	uint8_t *pix_mem,
	uint8_t texel_order)
{
	D3DBaseTexture *tex = (D3DBaseTexture *)forge_rt_track_alloc(calloc(1, sizeof(D3DBaseTexture)));
	if (!tex)
		return;
	bmp->base_address = pix_mem;
	halo_custom_edition_texels_channels(bmp->base_address, texel_order);

	tex->Data = 0;
	tex->Lock = 0;
	tex->Common = D3DCOMMON_TYPE_TEXTURE | 1;
	if (TEST_FLAG(bmp->flags, 4))
	{
		tex->Format =
			(bitmap_format_to_d3d_linear_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
			(1 << D3DFORMAT_MIPMAP_SHIFT) | (2 << D3DFORMAT_DIMENSION_SHIFT) |
			D3DFORMAT_BORDERSOURCE_COLOR | D3DFORMAT_DMACHANNEL_A;
		tex->Size =
			(((bitmap_mipmap_get_row_pitch(bmp, 0) + D3DTEXTURE_PITCH_ALIGNMENT - 1) / D3DTEXTURE_PITCH_ALIGNMENT - 1)
				<< D3DSIZE_PITCH_SHIFT) |
			((bmp->height - 1) << D3DSIZE_HEIGHT_SHIFT) | (bmp->width - 1);
	}
	else
	{
		tex->Format =
			(floor_log2(bmp->depth) << D3DFORMAT_PSIZE_SHIFT) |
			(floor_log2(bmp->height) << D3DFORMAT_VSIZE_SHIFT) |
			(floor_log2(bmp->width) << D3DFORMAT_USIZE_SHIFT) |
			(bitmap_format_to_d3d_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
			((bmp->type == 1 ? 3 : 2) << D3DFORMAT_DIMENSION_SHIFT) |
			((rasterizer_xbox_bitmap_get_max_mipmap_count(bmp) + 1) << D3DFORMAT_MIPMAP_SHIFT) |
			(bmp->type == 2 ? D3DFORMAT_CUBEMAP : 0) |
			D3DFORMAT_BORDERSOURCE_COLOR | D3DFORMAT_DMACHANNEL_A;
		tex->Size = 0;
	}
	IDirect3DBaseTexture8_Register(tex, bmp->base_address);
	forge_track_d3d_texture(tex);
	bmp->hardware_format = tex;
}

static long load_native_ce_or_mcc_tag_from_file(
	char const *map_path,
	uint32_t source_format,
	uint32_t req_group,
	char const *req_path,
	uint32_t *out_actual_group)
{
	struct tag_import_donor *ce_donor = NULL;
	struct mcc_runtime *mcc_rt = NULL;
	FILE *mcc_fp = NULL;
	FILE *bitm_ext_fp = NULL;
	FILE *snd_ext_fp = NULL;
	uint8_t *tag_buf_owned = NULL;
	uint8_t const *tag_buf = NULL;
	uint32_t tag_sz = 0, inst_addr = 0;
	uint32_t ce_vtx_file_off = 0, ce_idx_file_off = 0;
	int32_t tag_count = 0, i, root_abs_idx = -1;
	uint64_t map_hash;
	struct xbox_runtime_closure cl;
	struct rt_bitm_job *bitm_jobs = NULL;
	int bitm_job_count = 0;
	int bitm_job_cap = 0;
	long root_handle = NONE;

	if (!map_path || !map_path[0] || !req_path || !req_path[0])
		return NONE;

	memset(&cl, 0, sizeof(cl));
	map_hash = forge_donor_map_path_hash(map_path);
	if (source_format == _openforge_fmt_mcc_v13)
	{
		mcc_fp = fopen(map_path, "rb");
		if (!mcc_fp)
			return NONE;
		mcc_rt = mcc_forge_browser_open(mcc_fp, map_path);
		if (!mcc_rt)
		{
			fclose(mcc_fp);
			return NONE;
		}
		tag_buf = mcc_forge_browser_raw_tags(mcc_rt);
		tag_sz = (uint32_t)mcc_forge_browser_tag_data_size(mcc_rt);
		cl.tag_base = (uint32_t)mcc_forge_browser_tag_base(mcc_rt);
		cl.inst_off = 0x28u;
		tag_count = (int32_t)mcc_forge_browser_tag_count(mcc_rt);
		cl.keep_mcc_unique = 1;
	}
	else
	{
		unsigned long pack_tag_sz = 0;
		ce_donor = tag_import_pack_open(NULL, map_path);
		if (!ce_donor)
			return NONE;
		tag_buf_owned = tag_import_pack_tags(ce_donor, &pack_tag_sz);
		tag_buf = tag_buf_owned;
		tag_sz = (uint32_t)pack_tag_sz;
		if (!tag_buf || tag_sz < 64u)
		{
			free(tag_buf_owned);
			tag_import_pack_close(ce_donor);
			return NONE;
		}
		inst_addr = *(uint32_t const *)(tag_buf + 0x00u);
		tag_count = *(int32_t const *)(tag_buf + 0x0Cu);
		cl.inst_off = (source_format == _openforge_fmt_xbox_v5) ? 0x24u : 0x28u;
		cl.tag_base = (inst_addr >= cl.inst_off) ? (inst_addr - cl.inst_off) : 0x40440000u;
		if (source_format != _openforge_fmt_xbox_v5)
		{
			ce_vtx_file_off = *(uint32_t const *)(tag_buf + 0x14u);
			ce_idx_file_off = ce_vtx_file_off + *(uint32_t const *)(tag_buf + 0x1Cu);
		}
	}

	if (!tag_buf || tag_sz < 64u || tag_count <= 0 || tag_count > 16384 ||
		cl.inst_off + (uint32_t)tag_count * 32u > tag_sz)
	{
		free(tag_buf_owned);
		if (ce_donor) tag_import_pack_close(ce_donor);
		if (mcc_rt) mcc_forge_browser_close(mcc_rt);
		if (mcc_fp) fclose(mcc_fp);
		return NONE;
	}

	cl.tag_buf = tag_buf;
	cl.tag_sz = tag_sz;
	cl.tag_count = tag_count;

	for (i = 0; i < tag_count; i++)
	{
		uint32_t io = cl.inst_off + (uint32_t)i * 32u;
		uint32_t grp = *(uint32_t const *)(tag_buf + io + 0x00u);
		uint32_t name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
		char const *tname;
		size_t name_off;
		if (name_addr < cl.tag_base || (name_addr - cl.tag_base) >= tag_sz)
			continue;
		name_off = (size_t)(name_addr - cl.tag_base);
		tname = (char const *)(tag_buf + name_off);
		if (!memchr(tname, 0, (size_t)tag_sz - name_off))
			continue;
		if ((grp == req_group || (req_group == 'mod2' && grp == 'mode') || (req_group == 'mode' && grp == 'mod2')) &&
			_stricmp(tname, req_path) == 0)
		{
			root_abs_idx = i;
			break;
		}
	}

	if (root_abs_idx < 0)
	{
		free(tag_buf_owned);
		if (ce_donor) tag_import_pack_close(ce_donor);
		if (mcc_rt) mcc_forge_browser_close(mcc_rt);
		if (mcc_fp) fclose(mcc_fp);
		return NONE;
	}

	cl.visited = (uint8_t *)calloc((size_t)tag_count, sizeof(uint8_t));
	cl.order = (int32_t *)calloc((size_t)tag_count, sizeof(int32_t));
	cl.runtime_handles = (long *)malloc((size_t)tag_count * sizeof(long));
	cl.cloned_roots = (uint8_t **)calloc((size_t)tag_count, sizeof(uint8_t *));
	if (!cl.visited || !cl.order || !cl.runtime_handles || !cl.cloned_roots)
	{
		free(cl.visited); free(cl.order); free(cl.runtime_handles); free(cl.cloned_roots);
		free(tag_buf_owned);
		if (ce_donor) tag_import_pack_close(ce_donor);
		if (mcc_rt) mcc_forge_browser_close(mcc_rt);
		if (mcc_fp) fclose(mcc_fp);
		return NONE;
	}
	for (i = 0; i < tag_count; i++)
		cl.runtime_handles[i] = NONE;

	xbox_visit_tag_index(&cl, root_abs_idx);

	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, p0, p1, name_addr, data_addr;
		char const *tname;
		char reg_name[256];
		long reg_grp;
		long reg_p0, reg_p1;
		struct tag_schema_group const *schema;
		size_t root_sz;
		uint8_t *root_buf;

		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00u);
		p0 = *(uint32_t const *)(tag_buf + io + 0x04u);
		p1 = *(uint32_t const *)(tag_buf + io + 0x08u);
		name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
		data_addr = *(uint32_t const *)(tag_buf + io + 0x14u);
		tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
		reg_grp = (grp == 'mod2') ? (long)'mode' : (grp == 'scex') ? (long)'schi' : (long)grp;
		schema = forge_runtime_schema_group_get(grp);

		if (abs_idx != root_abs_idx)
		{
			long cached_hdl = forge_donor_import_cache_find(map_hash, abs_idx, reg_grp, NULL);
			if (cached_hdl != NONE)
			{
				cl.runtime_handles[abs_idx] = cached_hdl;
				cl.cloned_roots[abs_idx] = NULL;
				continue;
			}
		}

		if (!schema || !schema->definition || schema->definition->size <= 0)
			continue;
		root_sz = (size_t)schema->definition->size;
		root_buf = (uint8_t *)forge_rt_track_alloc(calloc(1, root_sz < 64u ? 64u : root_sz));
		if (!root_buf)
			continue;
		memcpy(root_buf, tag_buf + (data_addr - cl.tag_base), root_sz);
		cl.cloned_roots[abs_idx] = root_buf;
		if (abs_idx != root_abs_idx && tag_loaded(reg_grp, tname) != NONE)
			snprintf(reg_name, sizeof(reg_name), "%s__%s%d", tname,
				source_format == _openforge_fmt_mcc_v13 ? "mcc" : "f", s_dyn_tags.count);
		else
			snprintf(reg_name, sizeof(reg_name), "%s", tname);

		if (reg_grp == 'mode')
		{
			reg_p0 = NONE;
			reg_p1 = NONE;
		}
		else if (reg_grp == 'schi')
		{
			reg_p0 = 'shdr';
			reg_p1 = NONE;
		}
		else
		{
			reg_p0 = schema->parent_group_tags[0] ? (long)schema->parent_group_tags[0] : (long)p0;
			reg_p1 = schema->parent_group_tags[1] ? (long)schema->parent_group_tags[1] : (long)p1;
		}

		cl.runtime_handles[abs_idx] = append_runtime_tag_instance(
			reg_grp,
			reg_p0,
			reg_p1,
			reg_name,
			root_buf);
	}

	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, data_addr;
		struct tag_schema_group const *schema;
		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00u);
		data_addr = *(uint32_t const *)(tag_buf + io + 0x14u);
		schema = forge_runtime_schema_group_get(grp);
		if (cl.cloned_roots[abs_idx] && schema && schema->definition)
		{
			xbox_relocate_schema_elements(
				&cl, schema->definition, cl.cloned_roots[abs_idx], data_addr - cl.tag_base, 1, 1);
		}
	}

	/* Collect all bitm tags & determine per-reference channel usages (repurposing Gearbox vs Xbox-order) */
	bitm_job_cap = (cl.order_count > 0) ? (cl.order_count * 3 + 16) : 32;
	bitm_jobs = (struct rt_bitm_job *)calloc((size_t)bitm_job_cap, sizeof(struct rt_bitm_job));
	if (bitm_jobs)
	{
		for (i = 0; i < cl.order_count && bitm_job_count < bitm_job_cap; i++)
		{
			int32_t abs_idx = cl.order[i];
			uint32_t io = 0;
			uint32_t grp, name_addr;
			char const *tname;
			if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
				continue;
			grp = *(uint32_t const *)(tag_buf + io + 0x00u);
			name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
			tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
			if (grp == 'bitm' && cl.cloned_roots[abs_idx] && cl.runtime_handles[abs_idx] != NONE)
			{
				struct rt_bitm_job *jb = &bitm_jobs[bitm_job_count++];
				jb->src_abs_idx = abs_idx;
				jb->bgrp = (struct bitmap_group *)cl.cloned_roots[abs_idx];
				jb->runtime_handle = cl.runtime_handles[abs_idx];
				snprintf(jb->src_tag_name, sizeof(jb->src_tag_name), "%s", tname ? tname : "");
				jb->usage = 0u;
			}
		}
		if (source_format != _openforge_fmt_xbox_v5)
		{
			for (i = 0; i < cl.order_count; i++)
			{
				int32_t abs_idx = cl.order[i];
				uint32_t io = 0;
				uint32_t grp;
				uint8_t *rb;
				if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
					continue;
				grp = *(uint32_t const *)(tag_buf + io + 0x00u);
				rb = cl.cloned_roots[abs_idx];
				if (!rb || cl.runtime_handles[abs_idx] == NONE)
					continue;
				if (grp == 'soso')
				{
					uint16_t sflags = *(uint16_t const *)(rb + 0x28u);
					unsigned multi_use = (source_format == _openforge_fmt_mcc_v13 && (sflags & 0x40u))
						? OF_MCC_CH_ORDINARY
						: OF_MCC_CH_MULTIPURPOSE;
					rt_mark_or_specialize_bitm_ref(rb + 0xA4u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					rt_mark_or_specialize_bitm_ref(rb + 0xBCu, multi_use, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					rt_mark_or_specialize_bitm_ref(rb + 0xDCu, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					rt_mark_or_specialize_bitm_ref(rb + 0x164u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
				}
				else if (grp == 'wphi')
				{
					int32_t cnt, k;
					uint8_t *elems;
					cnt = *(int32_t const *)(rb + 0x60u);
					elems = *(uint8_t **)(rb + 0x64u);
					for (k = 0; k < cnt && elems; k++)
						rt_mark_or_specialize_bitm_ref(elems + (size_t)k * 0xB4u + 0x24u + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					cnt = *(int32_t const *)(rb + 0x6Cu);
					elems = *(uint8_t **)(rb + 0x70u);
					for (k = 0; k < cnt && elems; k++)
					{
						uint8_t *el = elems + (size_t)k * 0xB4u + 0x24u;
						uint8_t mflags = el[0x44u];
						unsigned m_use = (source_format == _openforge_fmt_mcc_v13 && (mflags & 0x20u))
							? OF_MCC_CH_ORDINARY
							: OF_MCC_CH_HUD_METER;
						rt_mark_or_specialize_bitm_ref(el + 0x24u, m_use, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					}
					cnt = *(int32_t const *)(rb + 0x84u);
					elems = *(uint8_t **)(rb + 0x88u);
					for (k = 0; k < cnt && elems; k++)
						rt_mark_or_specialize_bitm_ref(elems + (size_t)k * 0x68u + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					cnt = *(int32_t const *)(rb + 0x90u);
					elems = *(uint8_t **)(rb + 0x94u);
					for (k = 0; k < cnt && elems; k++)
						rt_mark_or_specialize_bitm_ref(elems + (size_t)k * 0x68u + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
				}
				else if (grp == 'unhi')
				{
					static unsigned const s_stat_offs[] = { 0x024u, 0x08Cu, 0x17Cu, 0x26Cu, 0x2D4u };
					static unsigned const s_met_offs[] = { 0x0F4u, 0x1E4u };
					int n;
					int32_t cnt, k;
					uint8_t *elems;
					for (n = 0; n < (int)(sizeof(s_stat_offs) / sizeof(s_stat_offs[0])); n++)
						rt_mark_or_specialize_bitm_ref(rb + s_stat_offs[n] + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					for (n = 0; n < (int)(sizeof(s_met_offs) / sizeof(s_met_offs[0])); n++)
					{
						uint8_t *el = rb + s_met_offs[n];
						uint8_t mflags = el[0x44u];
						unsigned m_use = (source_format == _openforge_fmt_mcc_v13 && (mflags & 0x20u))
							? OF_MCC_CH_ORDINARY
							: OF_MCC_CH_HUD_METER;
						rt_mark_or_specialize_bitm_ref(el + 0x24u, m_use, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					}
					cnt = *(int32_t const *)(rb + 0x3A4u);
					elems = *(uint8_t **)(rb + 0x3A8u);
					for (k = 0; k < cnt && elems; k++)
						rt_mark_or_specialize_bitm_ref(elems + (size_t)k * 0x84u + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					cnt = *(int32_t const *)(rb + 0x3CCu);
					elems = *(uint8_t **)(rb + 0x3D0u);
					for (k = 0; k < cnt && elems; k++)
					{
						uint8_t *am = elems + (size_t)k * 0x144u;
						uint8_t mflags = am[0x7Cu + 0x44u];
						unsigned m_use = (source_format == _openforge_fmt_mcc_v13 && (mflags & 0x20u))
							? OF_MCC_CH_ORDINARY
							: OF_MCC_CH_HUD_METER;
						rt_mark_or_specialize_bitm_ref(am + 0x14u + 0x24u, OF_MCC_CH_ORDINARY, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
						rt_mark_or_specialize_bitm_ref(am + 0x7Cu + 0x24u, m_use, bitm_jobs, &bitm_job_count, bitm_job_cap, source_format);
					}
				}
			}
		}

		/* Load and pack all bitmaps (originals + any channel-specialized clones) */
		for (i = 0; i < bitm_job_count; i++)
		{
			struct rt_bitm_job const *jb = &bitm_jobs[i];
			struct bitmap_group *bgrp = jb->bgrp;
			unsigned usage = jb->usage ? jb->usage : OF_MCC_CH_ORDINARY;
			int b_idx;

			for (b_idx = 0; b_idx < bgrp->bitmaps.count && bgrp->bitmaps.address; b_idx++)
			{
				struct bitmap_data *bmp = (struct bitmap_data *)((uint8_t *)bgrp->bitmaps.address + (size_t)b_idx * 48u);
				int is_ext = (bmp->flags & 0x100u) != 0;
				uint32_t read_bytes = (bmp->pixels_size > 0) ? (uint32_t)bmp->pixels_size : 0u;
				uint32_t src_off = (uint32_t)bmp->pixels_offset;
				uint8_t *raw_in = NULL;
				int read_ok = 0;

				/* Clear cache/external flags & offsets before any early continue so _texture_cache_bitmap_get_hardware_format never reads from the active map */
				bmp->flags &= (uint16_t)~(0x0080u | 0x0100u | 0x0200u);
				bmp->pixels_offset = 0;
				bmp->pixels_size = 0;
				bmp->tag_index = jb->runtime_handle;
				bmp->cache_block_index = NONE;
				bmp->base_address = NULL;
				bmp->hardware_format = NULL;

				if (bmp->width <= 0 || bmp->height <= 0 || bmp->depth <= 0)
					continue;
				if (read_bytes == 0u || read_bytes > 64u * 1024u * 1024u)
				{
					long est = (bmp->format != 18) ? rasterizer_xbox_bitmap_get_pixel_data_size(bmp) : 0;
					if (est <= 0 || (uint32_t)est > 64u * 1024u * 1024u)
						continue;
					read_bytes = (uint32_t)est;
				}
				raw_in = (uint8_t *)malloc(read_bytes);
				if (!raw_in)
					continue;
				if (source_format == _openforge_fmt_mcc_v13)
				{
					read_ok = mcc_forge_browser_read_media(mcc_rt, 0, jb->src_tag_name, (unsigned long)b_idx, is_ext,
						(unsigned long)src_off, read_bytes, raw_in);
				}
				else if (is_ext)
				{
					if (!bitm_ext_fp) bitm_ext_fp = open_sibling_resource_map(map_path, "bitmaps.map");
					if (bitm_ext_fp && fseek(bitm_ext_fp, (long)src_off, SEEK_SET) == 0 &&
						fread(raw_in, 1, read_bytes, bitm_ext_fp) == read_bytes)
						read_ok = 1;
				}
				else if (ce_donor && tag_import_pack_read(ce_donor, (long)src_off, (long)read_bytes, raw_in) == (long)read_bytes)
				{
					read_ok = 1;
				}

				if (!read_ok)
				{
					free(raw_in);
					continue;
				}

				if (source_format == _openforge_fmt_xbox_v5)
				{
					long req_bytes;
					uint32_t alloc_bytes;
					uint8_t *pix_mem;
					bmp->flags &= (uint16_t)~(0x0080u | 0x0100u | 0x0200u);
					req_bytes = rasterizer_xbox_bitmap_get_pixel_data_size(bmp);
					if (req_bytes <= 0) { free(raw_in); continue; }
					alloc_bytes = (read_bytes > (uint32_t)req_bytes) ? read_bytes : (uint32_t)req_bytes;
					pix_mem = (uint8_t *)forge_phys_alloc(alloc_bytes);
					if (pix_mem)
					{
						memcpy(pix_mem, raw_in, read_bytes);
						rt_register_bitmap_hw_texture(bmp, pix_mem, 0u);
					}
					free(raw_in);
				}
				else
				{
					int16_t norm_fmt = bmp->format, norm_mips = bmp->mipmap_count;
					uint16_t norm_flags = (uint16_t)(bmp->flags & ~0x0080u);
					uint8_t *ce_pix = NULL;
					uint32_t ce_sz = 0;
					int converted_to_argb = 0;
					int force_sw = (source_format == _openforge_fmt_mcc_v13 && usage != OF_MCC_CH_ORDINARY);

					if (!of_mcc_bitm_convert_to_ce(
							bmp->width, bmp->height, bmp->depth, bmp->type,
							bmp->format, bmp->mipmap_count, norm_flags,
							raw_in, read_bytes, usage, force_sw,
							&norm_fmt, &norm_flags, &norm_mips,
							&ce_pix, &ce_sz, &converted_to_argb))
					{
						free(raw_in);
						continue;
					}
					free(raw_in);

					{
						uint32_t alloc_bytes = of_mcc_bitm_get_hw_alloc_size(
							bmp->width, bmp->height, bmp->depth, bmp->type,
							norm_fmt, norm_mips, norm_flags, ce_sz);
						uint8_t *pix_mem = alloc_bytes ? (uint8_t *)forge_phys_alloc(alloc_bytes) : NULL;
						if (pix_mem && of_mcc_bitm_pack_for_xbox_hw(
								bmp->width, bmp->height, bmp->depth, bmp->type,
								norm_fmt, norm_mips, &norm_flags,
								ce_pix, ce_sz, pix_mem, alloc_bytes))
						{
							uint8_t texel_order = 0u;
							if (!converted_to_argb)
							{
								if (usage == OF_MCC_CH_MULTIPURPOSE) texel_order = 1u;
								else if (usage == OF_MCC_CH_HUD_METER) texel_order = 2u;
							}
							/* Clear _bitmap_cached_bit (0x80) so runtime uses bmp->hardware_format directly */
							bmp->format = norm_fmt;
							bmp->mipmap_count = norm_mips;
							bmp->flags = (uint16_t)(norm_flags & ~0x0080u);
							bmp->pixels_size = (long)alloc_bytes;
							rt_register_bitmap_hw_texture(bmp, pix_mem, texel_order);
						}
						free(ce_pix);
					}
				}
			}
		}
	}

	for (i = 0; i < cl.order_count; i++)
	{
		int32_t abs_idx = cl.order[i];
		uint32_t io = 0;
		uint32_t grp, name_addr;
		char const *tname;
		uint8_t *root_buf;

		if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
			continue;
		grp = *(uint32_t const *)(tag_buf + io + 0x00u);
		name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
		tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
		root_buf = cl.cloned_roots[abs_idx];

		if (!root_buf || cl.runtime_handles[abs_idx] == NONE || grp == 'bitm')
			continue;

		if (grp == 'snd!')
		{
			struct sound_definition *sdef = (struct sound_definition *)root_buf;
			int pr_i, pm_i;
			sdef->promotion_sound.index = NONE;
			sdef->promotion_count = 0;
			for (pr_i = 0; pr_i < sdef->pitch_ranges.count && sdef->pitch_ranges.address; pr_i++)
			{
				struct sound_pitch_range *pr = (struct sound_pitch_range *)((uint8_t *)sdef->pitch_ranges.address + (size_t)pr_i * sizeof(struct sound_pitch_range));
				pr->played_permutation_mask = 0xFFFFFFFFu;
				pr->previous_permutation_index = NONE;
				pr->forced_permutation_index = NONE;
				for (pm_i = 0; pm_i < pr->permutations.count && pr->permutations.address; pm_i++)
				{
					struct sound_permutation *perm = (struct sound_permutation *)((uint8_t *)pr->permutations.address + (size_t)pm_i * sizeof(struct sound_permutation));
					int is_ext = (perm->samples.pad & 1) != 0;
					perm->unknown0 = NONE;
					perm->unknown1 = 0;
					perm->unknown2 = (unsigned long)cl.runtime_handles[abs_idx];
					perm->unknown3 = (unsigned long)cl.runtime_handles[abs_idx];
					perm->samples.address = NULL;
					if (perm->samples.size > 0 && perm->samples.size <= MAXIMUM_SOUND_DATA_SIZE)
					{
						void *sbuf = malloc((size_t)perm->samples.size);
						int read_ok = 0;
						if (sbuf)
						{
							if (source_format == _openforge_fmt_mcc_v13)
								read_ok = mcc_forge_browser_read_sound_media(mcc_rt, tname, (unsigned long)pr_i, (unsigned long)pm_i, is_ext,
									(unsigned long)perm->samples.file_offset, (unsigned long)perm->samples.size, sbuf);
							else if (is_ext)
							{
								if (!snd_ext_fp) snd_ext_fp = open_sibling_resource_map(map_path, "sounds.map");
								if (snd_ext_fp && fseek(snd_ext_fp, (long)perm->samples.file_offset, SEEK_SET) == 0 &&
									fread(sbuf, 1, (size_t)perm->samples.size, snd_ext_fp) == (size_t)perm->samples.size)
									read_ok = 1;
							}
							else if (ce_donor && tag_import_pack_read(ce_donor, (long)perm->samples.file_offset, (long)perm->samples.size, sbuf) == (long)perm->samples.size)
							{
								read_ok = 1;
							}
						}
						if (read_ok)
						{
							forge_rt_track_alloc(sbuf);
							perm->samples.address = sbuf;
							perm->samples.file_offset = 0;
							perm->samples.pad &= ~1;
							forge_register_dyn_sound_perm(perm);
						}
						else
						{
							free(sbuf);
							perm->samples.size = 0;
						}
					}
					else
					{
						perm->samples.size = 0;
					}
				}
			}
		}
		else if (grp == 'mod2')
		{
			uint32_t mflags = *(uint32_t const *)(root_buf + 0x00u);
			int has_local = (mflags & 2u) != 0;
			int32_t node_cnt = *(int32_t const *)(root_buf + 0xB8u);
			int many_nodes = (node_cnt >= RASTERIZER_MAXIMUM_NODES_PER_MODEL);
			int32_t geom_cnt = *(int32_t const *)(root_buf + 0xD0u);
			uint8_t *geom_base = *(uint8_t **)(root_buf + 0xD4u);
			int32_t shdr_cnt = *(int32_t const *)(root_buf + 0xDCu);
			uint8_t *shdr_base = *(uint8_t **)(root_buf + 0xE0u);
			int g_idx, s_idx;

			if (!(*(float const *)(root_buf + 0x30u) > 0.0001f)) *(float *)(root_buf + 0x30u) = 1.0f;
			if (!(*(float const *)(root_buf + 0x34u) > 0.0001f)) *(float *)(root_buf + 0x34u) = 1.0f;
			for (s_idx = 0; s_idx < shdr_cnt && shdr_base; s_idx++)
			{
				int16_t *p = (int16_t *)(shdr_base + (size_t)s_idx * 32u + 16u);
				if (*p < 0) *p = 0;
			}
			for (g_idx = 0; g_idx < geom_cnt && geom_base; g_idx++)
			{
				uint8_t *gptr = geom_base + (size_t)g_idx * 48u;
				int32_t part_cnt = *(int32_t const *)(gptr + 36u);
				uint8_t *old_parts = *(uint8_t **)(gptr + 40u);
				uint8_t *new_parts;
				int32_t out_pi = 0;
				int p_idx;

				if (part_cnt <= 0 || !old_parts)
					continue;
				new_parts = (uint8_t *)forge_rt_track_alloc(calloc((size_t)part_cnt, 104u));
				if (!new_parts)
				{
					*(int32_t *)(gptr + 36u) = 0;
					*(void **)(gptr + 40u) = NULL;
					continue;
				}

				for (p_idx = 0; p_idx < part_cnt; p_idx++)
				{
					uint8_t const *pt = old_parts + (size_t)p_idx * 132u;
					uint8_t *dst = new_parts + (size_t)out_pi * 104u;
					int32_t tri_cnt = *(int32_t const *)(pt + 0x48u);
					uint32_t tri_off = *(uint32_t const *)(pt + 0x4Cu);
					int32_t vtx_cnt = *(int32_t const *)(pt + 0x58u);
					uint32_t vtx_off = *(uint32_t const *)(pt + 0x64u);
					uint8_t lnc = pt[0x6Bu];
					uint8_t const *lnodes = pt + 0x6Cu;
					uint8_t pal_nodes[MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART];
					uint8_t pal_cnt = 0;
					uint8_t *v_raw, *i_raw;
					uint32_t raw_sz, comp_sz, idx_sz, ic;
					void *hw_verts, *hw_tris;
					uint16_t *tris_u16;
					int32_t vi, ki;
					int16_t s_idx_p, c0, c1;

					memset(dst, 0, 104u);
					/* Copy 32-byte Xbox part header prefix (flags..centroid); zero tag_blocks & buffers */
					memcpy(dst, pt, 32u);
					*(uint32_t *)(dst + 0x00u) &= ~2u;
					s_idx_p = *(int16_t const *)(dst + 0x04u);
					if (s_idx_p < 0 || s_idx_p >= shdr_cnt)
						*(int16_t *)(dst + 0x04u) = (shdr_cnt > 0) ? 0 : -1;
					dst[0x06u] = 0xFFu;
					dst[0x07u] = 0xFFu;
					c0 = *(int16_t const *)(dst + 0x08u);
					c1 = *(int16_t const *)(dst + 0x0Au);
					if (has_local && lnc > 0 && lnc <= MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
					{
						c0 = (c0 >= 0 && c0 < (int16_t)lnc) ? (int16_t)lnodes[c0] : 0;
						c1 = (c1 >= 0 && c1 < (int16_t)lnc) ? (int16_t)lnodes[c1] : 0;
					}
					if (node_cnt > 0)
					{
						if (c0 < 0 || c0 >= node_cnt) c0 = 0;
						if (c1 < 0 || c1 >= node_cnt) c1 = 0;
					}
					else { c0 = 0; c1 = 0; }
					*(int16_t *)(dst + 0x08u) = c0;
					*(int16_t *)(dst + 0x0Au) = c1;

					if (tri_cnt <= 0 || vtx_cnt < 3 || tri_cnt > 524288 || vtx_cnt > 65535)
					{
						memset(dst, 0, 104u);
						continue;
					}
					ic = (uint32_t)tri_cnt + 2u;
					raw_sz = (uint32_t)vtx_cnt * 68u;
					comp_sz = (uint32_t)vtx_cnt * 32u;
					idx_sz = (ic + 2u) * 2u;
					v_raw = (uint8_t *)malloc(raw_sz);
					i_raw = (uint8_t *)malloc(idx_sz);
					if (!v_raw || !i_raw)
					{
						free(v_raw); free(i_raw); memset(dst, 0, 104u); continue;
					}
					{
						int ok_geo = 0;
						if (source_format == _openforge_fmt_mcc_v13)
						{
							unsigned long mfo = mcc_forge_browser_model_file_offset(mcc_rt);
							unsigned long mvb = mcc_forge_browser_model_vertex_bytes(mcc_rt);
							ok_geo = mcc_forge_browser_read_raw(mcc_rt, mfo + vtx_off, raw_sz, v_raw) &&
								mcc_forge_browser_read_raw(mcc_rt, mfo + mvb + tri_off, ic * 2u, i_raw);
						}
						else if (ce_donor)
						{
							ok_geo = (tag_import_pack_read(ce_donor, (long)(ce_vtx_file_off + vtx_off), (long)raw_sz, v_raw) == (long)raw_sz &&
								tag_import_pack_read(ce_donor, (long)(ce_idx_file_off + tri_off), (long)(ic * 2u), i_raw) == (long)(ic * 2u));
						}
						if (!ok_geo)
						{
							free(v_raw); free(i_raw); memset(dst, 0, 104u); continue;
						}
					}

					memset(pal_nodes, 0, sizeof(pal_nodes));
					if (many_nodes && has_local && lnc > 0 && lnc <= MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
					{
						uint8_t pi;
						pal_cnt = lnc;
						for (pi = 0; pi < pal_cnt; pi++)
							pal_nodes[pi] = (lnodes[pi] < (uint32_t)node_cnt) ? lnodes[pi] : 0u;
					}

					for (vi = 0; vi < vtx_cnt; vi++)
					{
						uint8_t *vp = v_raw + (size_t)vi * 68u;
						int16_t n0 = *(int16_t const *)(vp + 56u);
						int16_t n1 = *(int16_t const *)(vp + 58u);
						rt_sanitize_unit_vec3((float *)(vp + 12u), 0.0f, 0.0f, 1.0f);
						rt_sanitize_unit_vec3((float *)(vp + 24u), 0.0f, 1.0f, 0.0f);
						rt_sanitize_unit_vec3((float *)(vp + 36u), 1.0f, 0.0f, 0.0f);

						if (many_nodes)
						{
							if (has_local && lnc > 0 && lnc <= MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
							{
								if (n0 < 0 || n0 >= (int16_t)lnc) n0 = 0;
								if (n1 < 0 || n1 >= (int16_t)lnc) n1 = 0;
							}
							else
							{
								int16_t *np[2] = { &n0, &n1 };
								int ni;
								for (ni = 0; ni < 2; ni++)
								{
									uint8_t gnode = (*np[ni] >= 0 && *np[ni] < node_cnt) ? (uint8_t)*np[ni] : 0u;
									uint8_t slot = 0, found = 0;
									for (slot = 0; slot < pal_cnt; slot++)
									{
										if (pal_nodes[slot] == gnode) { found = 1; break; }
									}
									if (!found)
									{
										if (pal_cnt < MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
										{
											slot = pal_cnt;
											pal_nodes[pal_cnt++] = gnode;
										}
										else
										{
											slot = 0;
										}
									}
									*np[ni] = (int16_t)slot;
								}
							}
						}
						else
						{
							if (has_local && lnc > 0 && lnc <= MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
							{
								n0 = (n0 >= 0 && n0 < (int16_t)lnc) ? (int16_t)lnodes[n0] : 0;
								n1 = (n1 >= 0 && n1 < (int16_t)lnc) ? (int16_t)lnodes[n1] : 0;
							}
							if (node_cnt > 0)
							{
								if (n0 < 0 || n0 >= node_cnt) n0 = 0;
								if (n1 < 0 || n1 >= node_cnt) n1 = 0;
							}
							else { n0 = 0; n1 = 0; }
						}
						*(int16_t *)(vp + 56u) = n0;
						*(int16_t *)(vp + 58u) = n1;
					}

					{
						uint16_t *raw_i = (uint16_t *)i_raw;
						while (ic > 3u && raw_i[ic - 1u] >= (uint16_t)vtx_cnt)
							ic--;
						tri_cnt = (int32_t)(ic - 2u);
						idx_sz = (ic + 2u) * 2u;
					}

					hw_verts = forge_phys_alloc(comp_sz);
					hw_tris = forge_phys_alloc(idx_sz);
					if (hw_verts && hw_tris)
					{
						rasterizer_geometry_compress_vertices(
							_rasterizer_vertex_type_model_uncompressed, vtx_cnt, hw_verts, (long)comp_sz, v_raw, (long)raw_sz);
						memcpy(hw_tris, i_raw, ic * 2u);
						tris_u16 = (uint16_t *)hw_tris;
						for (ki = 0; ki < (int32_t)ic; ki++)
						{
							if (tris_u16[ki] >= (uint16_t)vtx_cnt)
								tris_u16[ki] = (ki > 0 && tris_u16[ki - 1] < (uint16_t)vtx_cnt) ? tris_u16[ki - 1] : 0u;
						}
						tris_u16[ic] = 0xFFFFu;
						tris_u16[ic + 1u] = 0xFFFFu;
						rasterizer_vertex_buffer_new((struct vertex_buffer *)(dst + 84u),
							_rasterizer_vertex_type_model_compressed, vtx_cnt, hw_verts, (long)comp_sz);
						rasterizer_triangle_buffer_new((struct triangle_buffer *)(dst + 68u),
							_triangle_buffer_type_precompiled_strip, tri_cnt, hw_tris);
						forge_track_vb((struct vertex_buffer *)(dst + 84u));
						forge_track_tb((struct triangle_buffer *)(dst + 68u));
						if (many_nodes && pal_cnt > 0)
							forge_register_dyn_part_palette((struct vertex_buffer const *)(dst + 84u), pal_cnt, pal_nodes);
						out_pi++;
					}
					else
					{
						memset(dst, 0, 104u);
					}
					free(v_raw);
					free(i_raw);
				}
				*(int32_t *)(gptr + 36u) = out_pi;
				*(uint8_t **)(gptr + 40u) = new_parts;
				forge_rt_untrack_and_free(old_parts);
			}
			*(uint32_t *)(root_buf + 0x00u) = mflags & ~(1u << 1);
			models_fix_transparent_part_links();
		}
		else if (grp == 'senv' || grp == 'soso' || grp == 'sotr' || grp == 'schi' ||
				 grp == 'scex' || grp == 'swat' || grp == 'sgla' || grp == 'smet' || grp == 'spla')
		{
			int16_t stype = 4;
			if (grp == 'senv') stype = 3;
			else if (grp == 'sotr') stype = 5;
			else if (grp == 'schi' || grp == 'scex') stype = 6;
			else if (grp == 'swat') stype = 7;
			else if (grp == 'sgla') stype = 8;
			else if (grp == 'smet') stype = 9;
			else if (grp == 'spla') stype = 10;
			*(int16_t *)(root_buf + 0x24u) = stype;
			if (grp == 'scex')
			{
				uint32_t extra_flags = *(uint32_t const *)(root_buf + 0x6Cu);
				if (*(int32_t const *)(root_buf + 0x54u) == 0 && *(int32_t const *)(root_buf + 0x60u) > 0)
					memcpy(root_buf + 0x54u, root_buf + 0x60u, 12u);
				memset(root_buf + 0x60u, 0, 12u);
				*(uint32_t *)(root_buf + 0x60u) = extra_flags;
			}
		}
		else if (grp == 'unhi' || grp == 'wphi' || grp == 'grhi')
		{
			int16_t anchor = *(int16_t const *)(root_buf + 0x00u);
			if (anchor < 0 || anchor >= 5)
				*(int16_t *)(root_buf + 0x00u) = 0;
		}
		else if (grp == 'vehi')
		{
			struct unit_definition *ud = (struct unit_definition *)root_buf;
			ud->unit.flags |= FLAG(_unit_has_entrance_points_inside_bounding_sphere_bit);
		}
		else if (grp == 'antr')
		{
			int32_t anim_cnt = *(int32_t const *)(root_buf + 0x74u);
			uint8_t *anim_base = *(uint8_t **)(root_buf + 0x78u);
			int32_t a_idx;
			for (a_idx = 0; a_idx < anim_cnt && anim_base; a_idx++)
			{
				uint8_t *anim = anim_base + (size_t)a_idx * 180u;
				uint16_t aflags = *(uint16_t const *)(anim + 0x3Au);
				if (aflags & 0x0002u)
					*(uint16_t *)(anim + 0x3Au) = (uint16_t)(aflags & ~0x0002u);
			}
		}
		else if (grp == 'ligh')
		{
			patch_light_definition_buffer(root_buf);
		}
	}

	/* MCC 960p -> CE 480p HUD Fix on imported MCC closures onto non-MCC base maps (strict ordering: HUD first, bitm second) */
	if (source_format == _openforge_fmt_mcc_v13 && !mcc_cache_tags_loaded() && !forge_is_mcc_hud_active())
	{
		struct of_mcc_hud_runtime_lookup lk;
		lk.user = NULL;
		lk.get_bitm_base = rt_mcc_hud_bitm_cb;

		for (i = 0; i < cl.order_count; i++)
		{
			int32_t abs_idx = cl.order[i];
			uint32_t io = 0;
			uint32_t grp, name_addr;
			char const *tname;
			if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
				continue;
			grp = *(uint32_t const *)(tag_buf + io + 0x00u);
			name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
			tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
			if (cl.cloned_roots[abs_idx] &&
				(grp == 'wphi' || grp == 'unhi' || grp == 'grhi' || grp == 'hud#' || grp == 'hudg' || grp == 'weap'))
			{
				of_mcc_hud_normalize_runtime_tag(grp, cl.cloned_roots[abs_idx], tname, &lk);
			}
		}
		for (i = 0; i < cl.order_count; i++)
		{
			int32_t abs_idx = cl.order[i];
			uint32_t io = 0;
			uint32_t grp, name_addr;
			char const *tname;
			if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
				continue;
			grp = *(uint32_t const *)(tag_buf + io + 0x00u);
			name_addr = *(uint32_t const *)(tag_buf + io + 0x10u);
			tname = (char const *)(tag_buf + (name_addr - cl.tag_base));
			if (cl.cloned_roots[abs_idx] && grp == 'bitm')
				of_mcc_hud_normalize_runtime_tag('bitm', cl.cloned_roots[abs_idx], tname, &lk);
		}
		if (bitm_jobs)
		{
			for (i = 0; i < bitm_job_count; i++)
			{
				struct rt_bitm_job const *jb = &bitm_jobs[i];
				if (jb->bgrp && jb->usage != 0u)
					of_mcc_hud_normalize_runtime_tag('bitm', (uint8_t *)jb->bgrp, jb->src_tag_name, &lk);
			}
		}
	}
	free(bitm_jobs);

	root_handle = cl.runtime_handles[root_abs_idx];
	if (root_handle != NONE &&
		(req_group == 'bipd' || req_group == 'vehi' || req_group == 'weap' ||
		 req_group == 'eqip' || req_group == 'scen' || req_group == 'mach' ||
		 req_group == 'ctrl' || req_group == 'lifi') &&
		!forge_validate_donor_object_tag_ext((int32_t)root_handle))
	{
		forge_set_status("Rejected invalid donor object tag");
		root_handle = NONE;
	}
	if (root_handle != NONE)
	{
		for (i = 0; i < cl.order_count; i++)
		{
			int32_t abs_idx = cl.order[i];
			uint32_t io = 0;
			uint32_t grp;
			long rgrp;
			if (!cl.cloned_roots[abs_idx] || cl.runtime_handles[abs_idx] == NONE)
				continue;
			if (!forge_donor_inst_entry_offset(cl.inst_off, abs_idx, cl.tag_sz, &io))
				continue;
			grp = *(uint32_t const *)(tag_buf + io + 0x00u);
			rgrp = (grp == 'mod2') ? (long)'mode' : (grp == 'scex') ? (long)'schi' : (long)grp;
			forge_donor_import_cache_add(map_hash, abs_idx, rgrp, cl.runtime_handles[abs_idx], 0u);
		}
		if (req_group == 'vehi')
			patch_vehicle_tag_for_player_driving(root_handle, req_path);
		else if (req_group == 'scen' || req_group == 'mach' || req_group == 'lifi' || req_group == 'ctrl')
			patch_forge_device_and_light_tag_runtime(root_handle, req_group, req_path);
		if (s_dyn_tags.count < FORGE_MAX_DYNAMIC_TAGS)
		{
			struct forge_dynamic_tag_entry *entry = &s_dyn_tags.entries[s_dyn_tags.count++];
			memset(entry, 0, sizeof(*entry));
			entry->group_tag = req_group;
			snprintf(entry->tag_path, sizeof(entry->tag_path), "%s", req_path);
			entry->definition_index = root_handle;
			entry->bounding_radius = cl.cloned_roots[root_abs_idx]
				? *(float const *)(cl.cloned_roots[root_abs_idx] + 0x04u)
				: 1.5f;
			if (!(entry->bounding_radius > 0.1f && entry->bounding_radius < 100.0f))
				entry->bounding_radius = 1.5f;
		}
		if (out_actual_group)
			*out_actual_group = (uint32_t)tag_get_group_tag(root_handle);
	}

	free(cl.visited); free(cl.order); free(cl.runtime_handles); free(cl.cloned_roots);
	free(tag_buf_owned);
	if (bitm_ext_fp) fclose(bitm_ext_fp);
	if (snd_ext_fp) fclose(snd_ext_fp);
	if (ce_donor) tag_import_pack_close(ce_donor);
	if (mcc_rt) mcc_forge_browser_close(mcc_rt);
	if (mcc_fp) fclose(mcc_fp);
	return root_handle;
}

static long register_dynamic_cached_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group)
{
	int i;
	long native_idx;

	/* Check if already registered (or negative-cached) for the current map */
	for (i = 0; i < s_dyn_tags.count; i++)
	{
		if (s_dyn_tags.entries[i].group_tag == group_tag &&
			_stricmp(s_dyn_tags.entries[i].tag_path, tag_path) == 0)
		{
			if (s_dyn_tags.entries[i].definition_index == NONE)
				return NONE;
			if (out_actual_group)
				*out_actual_group = (uint32_t)tag_get_group_tag(s_dyn_tags.entries[i].definition_index);
			return s_dyn_tags.entries[i].definition_index;
		}
	}

	if (s_dyn_tags.count >= FORGE_MAX_DYNAMIC_TAGS)
		return NONE;

	/* 1. Check if an exact .ocetags package exists in custom_tags/ and load its complete tag tree natively! */
	native_idx = load_native_ocetags_package_runtime(group_tag, tag_path, out_actual_group);
	if (native_idx != NONE)
		return native_idx;

	/* 1b. Check loose HEK 'blam' tag tree in OpenForge/tags/ or tags/ */
	native_idx = openforge_blam_load_runtime_tag(group_tag, tag_path, out_actual_group);
	if (native_idx != NONE)
		return native_idx;

	/* 2a. Fast-path hit against currently open stock index Xbox donor map (zero map re-opens) */
	if (s_stock_idx_donor)
	{
		native_idx = load_native_xbox_tag_from_pack(s_stock_idx_donor, group_tag, tag_path, out_actual_group);
		if (native_idx != NONE)
			return native_idx;
	}

	/* 2b. O(1) Cross-map lookup via openforge_stock_index BEFORE scanning all Xbox pack maps */
	{
		int si;
		if (!openforge_stock_index_ready())
			openforge_stock_index_scan(0);
		si = openforge_stock_index_find(group_tag, tag_path);
		if (si >= 0)
		{
			struct openforge_stock_entry const *se = openforge_stock_index_get(si);
			if (se && se->source_file[0])
			{
				if (se->source_format == _openforge_fmt_xbox_v5)
				{
					struct tag_import_donor *xd = forge_stock_donor_of(se->source_file);
					if (xd)
					{
						native_idx = load_native_xbox_tag_from_pack(xd, group_tag, tag_path, out_actual_group);
						if (native_idx != NONE)
							return native_idx;
					}
				}
				else
				{
					native_idx = load_native_ce_or_mcc_tag_from_file(
						se->source_file, se->source_format, group_tag, tag_path, out_actual_group);
					if (native_idx != NONE)
						return native_idx;
				}
			}
		}
	}

	/* 2c. Fallback: scan openforge_stock pack maps when not resolved via stock index */
	native_idx = load_native_xbox_tag_runtime(group_tag, tag_path, out_actual_group);
	if (native_idx != NONE)
		return native_idx;

	/* 3. Negative-cache missing tag so subsequent frames do not re-scan disk */
	if (s_dyn_tags.count < FORGE_MAX_DYNAMIC_TAGS)
	{
		struct forge_dynamic_tag_entry *neg = &s_dyn_tags.entries[s_dyn_tags.count++];
		memset(neg, 0, sizeof(*neg));
		neg->group_tag = group_tag;
		snprintf(neg->tag_path, sizeof(neg->tag_path), "%s", tag_path);
		neg->definition_index = NONE;
	}

	return NONE;
}

long forge_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group)
{
	long idx;
	int i;

	if (out_actual_group)
		*out_actual_group = group_tag;
	if (!tag_path || !tag_path[0])
		return NONE;

	/* 0. If already dynamically registered (or negative-cached) for this map, return it directly */
	for (i = 0; i < s_dyn_tags.count; i++)
	{
		if (s_dyn_tags.entries[i].group_tag == group_tag &&
			_stricmp(s_dyn_tags.entries[i].tag_path, tag_path) == 0)
		{
			if (s_dyn_tags.entries[i].definition_index == NONE)
				return NONE;
			if (out_actual_group)
				*out_actual_group = (uint32_t)tag_get_group_tag(s_dyn_tags.entries[i].definition_index);
			return s_dyn_tags.entries[i].definition_index;
		}
	}

	/* 1. Check if the exact tag (or its native _mp / SP counterpart) is already in the map */
	idx = find_native_or_mp_variant_tag(group_tag, tag_path);
	if (idx != NONE)
	{
		if (group_tag == 'vehi')
			patch_vehicle_tag_for_player_driving(idx, tag_path);
		return idx;
	}

	/* 1b. Community .ofpack entry alias -> resolve underlying source tag */
	{
		struct openforge_pack_entry const *pe = openforge_packs_find_entry(group_tag, tag_path);
		if (pe && pe->source_tag_path[0])
		{
			idx = find_native_or_mp_variant_tag(pe->group_tag, pe->source_tag_path);
			if (idx == NONE)
				idx = register_dynamic_cached_tag(pe->group_tag, pe->source_tag_path, out_actual_group);
			if (idx != NONE)
			{
				if (out_actual_group)
					*out_actual_group = (uint32_t)tag_get_group_tag(idx);
				return idx;
			}
		}
	}

	/* 2. Dynamically load from custom_tags\*.ocetags or Xbox map cache into global_tag_instances! */
	idx = register_dynamic_cached_tag(group_tag, tag_path, out_actual_group);
	if (idx != NONE)
		return idx;

	return NONE;
}

static int ocetags_json_find_key_range(char const *buf, size_t start, size_t end, char const *key, size_t *out_val_pos)
{
	char pat[128];
	size_t pat_len;
	size_t p;

	snprintf(pat, sizeof(pat), "\"%s\"", key);
	pat_len = strlen(pat);
	if (end <= start || end - start < pat_len)
		return 0;
	for (p = start; p + pat_len <= end; p++)
	{
		if (memcmp(buf + p, pat, pat_len) == 0)
		{
			size_t q = p + pat_len;
			while (q < end && (buf[q] == ' ' || buf[q] == '\t' || buf[q] == '\r' || buf[q] == '\n'))
				q++;
			if (q < end && buf[q] == ':')
			{
				q++;
				while (q < end && (buf[q] == ' ' || buf[q] == '\t' || buf[q] == '\r' || buf[q] == '\n'))
					q++;
				*out_val_pos = q;
				return 1;
			}
		}
	}
	return 0;
}

static int ocetags_json_get_str(char const *buf, size_t start, size_t end, char const *key, char *out, size_t out_sz)
{
	size_t vpos = 0;
	size_t i = 0;

	if (!out || out_sz == 0)
		return 0;
	out[0] = 0;
	if (!ocetags_json_find_key_range(buf, start, end, key, &vpos))
		return 0;
	if (vpos >= end || buf[vpos] != '"')
		return 0;
	vpos++;
	while (vpos < end && buf[vpos] != '"' && i + 1 < out_sz)
	{
		if (buf[vpos] == '\\' && vpos + 1 < end)
		{
			vpos++;
			if (buf[vpos] == '\\' || buf[vpos] == '"' || buf[vpos] == '/')
				out[i++] = buf[vpos];
			else if (buf[vpos] == 'n')
				out[i++] = '\n';
			else
				out[i++] = buf[vpos];
		}
		else
		{
			out[i++] = buf[vpos];
		}
		vpos++;
	}
	out[i] = 0;
	return 1;
}

static int ocetags_json_get_u32(char const *buf, size_t start, size_t end, char const *key, uint32_t *out_val)
{
	size_t vpos = 0;
	if (!ocetags_json_find_key_range(buf, start, end, key, &vpos))
		return 0;
	if (vpos >= end)
		return 0;
	*out_val = (uint32_t)strtoul(buf + vpos, NULL, 10);
	return 1;
}

static int ocetags_find_matching_brace(char const *buf, size_t open_pos, size_t limit, char open_ch, char close_ch, size_t *out_close)
{
	int depth = 0;
	int in_str = 0;
	size_t p;

	for (p = open_pos; p < limit; p++)
	{
		char c = buf[p];
		if (in_str)
		{
			if (c == '\\' && p + 1 < limit)
				p++;
			else if (c == '"')
				in_str = 0;
		}
		else
		{
			if (c == '"')
				in_str = 1;
			else if (c == open_ch)
				depth++;
			else if (c == close_ch)
			{
				depth--;
				if (depth == 0)
				{
					*out_close = p;
					return 1;
				}
			}
		}
	}
	return 0;
}

static int ocetags_json_skip_value(char const *buf, size_t pos, size_t end, size_t *out_next)
{
	size_t close_pos = 0;
	while (pos < end && (buf[pos] == ' ' || buf[pos] == '\t' || buf[pos] == '\r' || buf[pos] == '\n'))
		pos++;
	if (pos >= end)
		return 0;
	if (buf[pos] == '{')
	{
		if (!ocetags_find_matching_brace(buf, pos, end, '{', '}', &close_pos))
			return 0;
		if (out_next)
			*out_next = close_pos + 1;
		return 1;
	}
	if (buf[pos] == '[')
	{
		if (!ocetags_find_matching_brace(buf, pos, end, '[', ']', &close_pos))
			return 0;
		if (out_next)
			*out_next = close_pos + 1;
		return 1;
	}
	if (buf[pos] == '"')
	{
		pos++;
		while (pos < end)
		{
			if (buf[pos] == '\\' && pos + 1 < end)
				pos += 2;
			else if (buf[pos] == '"')
			{
				pos++;
				break;
			}
			else
				pos++;
		}
		if (out_next)
			*out_next = pos;
		return 1;
	}
	while (pos < end && buf[pos] != ',' && buf[pos] != '}' && buf[pos] != ']' &&
		   buf[pos] != ' ' && buf[pos] != '\t' && buf[pos] != '\r' && buf[pos] != '\n')
		pos++;
	if (out_next)
		*out_next = pos;
	return 1;
}

struct ocetags_chunk_entry
{
	char id[64];
	char group[8];
	char path[256];
	char kind[48];
	uint32_t offset;
	uint32_t size;
	uint32_t vertex_count;
	uint32_t index_count;
	uint32_t width;
	uint32_t height;
	uint32_t format_code;
};

#define OCETAGS_MAX_CHUNKS 256

static uint32_t ocetags_group_str_to_fourcc(char const *grp)
{
	static struct { char const *name; uint32_t fourcc; } const s_map[] = {
		{ "actor", 'actr' },
		{ "actor_variant", 'actv' },
		{ "antenna", 'ant!' },
		{ "model_animations", 'antr' },
		{ "biped", 'bipd' },
		{ "bitmap", 'bitm' },
		{ "continuous_damage_effect", 'cdmg' },
		{ "model_collision_geometry", 'coll' },
		{ "color_table", 'colo' },
		{ "contrail", 'cont' },
		{ "device_control", 'ctrl' },
		{ "decal", 'deca' },
		{ "ui_widget_definition", 'DeLa' },
		{ "input_device_defaults", 'devc' },
		{ "device", 'devi' },
		{ "detail_object_collection", 'dobc' },
		{ "effect", 'effe' },
		{ "equipment", 'eqip' },
		{ "flag", 'flag' },
		{ "fog", 'fog ' },
		{ "font", 'font' },
		{ "material_effects", 'foot' },
		{ "garbage", 'garb' },
		{ "glow", 'glw!' },
		{ "grenade_hud_interface", 'grhi' },
		{ "hud_message_text", 'hmt ' },
		{ "hud_number", 'hud#' },
		{ "hud_globals", 'hudg' },
		{ "item", 'item' },
		{ "item_collection", 'itmc' },
		{ "damage_effect", 'jpt!' },
		{ "lens_flare", 'lens' },
		{ "lightning", 'elec' },
		{ "device_light_fixture", 'lifi' },
		{ "light", 'ligh' },
		{ "sound_looping", 'lsnd' },
		{ "device_machine", 'mach' },
		{ "globals", 'matg' },
		{ "meter", 'metr' },
		{ "light_volume", 'mgs2' },
		{ "gbxmodel", 'mod2' },
		{ "model", 'mode' },
		{ "multiplayer_scenario_description", 'mply' },
		{ "preferences_network_game", 'ngpr' },
		{ "object", 'obje' },
		{ "particle", 'part' },
		{ "particle_system", 'pctl' },
		{ "physics", 'phys' },
		{ "placeholder", 'plac' },
		{ "point_physics", 'pphy' },
		{ "projectile", 'proj' },
		{ "weather_particle_system", 'rain' },
		{ "scenario_structure_bsp", 'sbsp' },
		{ "scenery", 'scen' },
		{ "shader_transparent_chicago_extended", 'scex' },
		{ "shader_transparent_chicago", 'schi' },
		{ "scenario", 'scnr' },
		{ "shader_environment", 'senv' },
		{ "shader_transparent_glass", 'sgla' },
		{ "shader", 'shdr' },
		{ "sky", 'sky ' },
		{ "shader_transparent_meter", 'smet' },
		{ "sound", 'snd!' },
		{ "sound_environment", 'snde' },
		{ "shader_model", 'soso' },
		{ "shader_transparent_generic", 'sotr' },
		{ "ui_widget_collection", 'Soul' },
		{ "shader_transparent_plasma", 'spla' },
		{ "sound_scenery", 'ssce' },
		{ "string_list", 'str#' },
		{ "shader_transparent_water", 'swat' },
		{ "tag_collection", 'tagc' },
		{ "camera_track", 'trak' },
		{ "dialogue", 'udlg' },
		{ "unit_hud_interface", 'unhi' },
		{ "unit", 'unit' },
		{ "unicode_string_list", 'ustr' },
		{ "virtual_keyboard", 'vcky' },
		{ "vehicle", 'vehi' },
		{ "weapon", 'weap' },
		{ "wind", 'wind' },
		{ "weapon_hud_interface", 'wphi' }
	};
	size_t i;

	if (!grp || !grp[0])
		return 0;
	for (i = 0; i < sizeof(s_map) / sizeof(s_map[0]); i++)
	{
		if (_stricmp(grp, s_map[i].name) == 0)
			return s_map[i].fourcc;
	}
	if (strlen(grp) == 4)
	{
		return ((uint32_t)(uint8_t)grp[0] << 24) |
		       ((uint32_t)(uint8_t)grp[1] << 16) |
		       ((uint32_t)(uint8_t)grp[2] << 8) |
		       (uint32_t)(uint8_t)grp[3];
	}
	return 0;
}

static int ocetags_is_shader_fourcc(uint32_t fourcc)
{
	return (fourcc == 'soso' || fourcc == 'senv' || fourcc == 'schi' || fourcc == 'scex' ||
	        fourcc == 'sgla' || fourcc == 'smet' || fourcc == 'spla' || fourcc == 'swat' ||
	        fourcc == 'shdr');
}

static uint8_t *ocetags_json_decode_base64_key(
	char const *buf,
	size_t start,
	size_t end,
	char const *key,
	size_t *out_len)
{
	size_t vpos = 0;
	size_t b64_start, b64_len, cap;
	uint8_t *out;
	size_t o = 0;
	uint32_t val = 0;
	int valb = -8;
	size_t p;

	if (out_len)
		*out_len = 0;
	if (!ocetags_json_find_key_range(buf, start, end, key, &vpos))
		return NULL;
	if (vpos >= end || buf[vpos] != '"')
		return NULL;
	vpos++;
	b64_start = vpos;
	while (vpos < end && buf[vpos] != '"')
	{
		if (buf[vpos] == '\\' && vpos + 1 < end)
			vpos += 2;
		else
			vpos++;
	}
	b64_len = vpos - b64_start;
	cap = (b64_len * 3u) / 4u + 16u;
	out = (uint8_t *)malloc(cap);
	if (!out)
		return NULL;

	for (p = b64_start; p < vpos; p++)
	{
		unsigned char c = (unsigned char)buf[p];
		int d = -1;
		if (c >= 'A' && c <= 'Z') d = c - 'A';
		else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
		else if (c >= '0' && c <= '9') d = c - '0' + 52;
		else if (c == '+') d = 62;
		else if (c == '/') d = 63;
		else if (c == '=') break;
		else continue;

		val = (val << 6) | (uint32_t)d;
		valb += 6;
		if (valb >= 0)
		{
			if (o < cap)
				out[o++] = (uint8_t)((val >> valb) & 0xFFu);
			valb -= 8;
		}
	}
	if (out_len)
		*out_len = o;
	return out;
}

struct ocetags_v5_tag_span
{
	uint32_t fourcc;
	char group[32];
	char path[256];
	size_t obj_start;
	size_t obj_end;
	int is_2d_bitmap;
};

#define OCETAGS_V5_MAX_TAGS 512

struct ocetags_runtime_pkg_tag
{
	uint32_t fourcc;
	uint32_t actual_group;
	uint32_t orig_index;
	uint16_t orig_low;
	char path[256];
	size_t obj_start;
	size_t obj_end;
	uint8_t *tag_buf;
	size_t raw_len;
	long runtime_handle;
	int is_reused_existing;
};

static void ocetags_runtime_rebase_and_link_schema(
	struct tag_schema_definition const *def,
	uint8_t *elem_base,
	int32_t elem_count,
	uint8_t *tag_buf,
	size_t raw_len,
	uint32_t root_size,
	struct ocetags_runtime_pkg_tag const *pkg_tags,
	int pkg_tag_count,
	int depth)
{
	int32_t e;
	struct tag_schema_field const *field;
	uint32_t elem_size;

	if (!def || !def->fields || !elem_base || elem_count <= 0 || def->size <= 0 || depth > 10)
		return;

	elem_size = (uint32_t)def->size;
	for (e = 0; e < elem_count; e++)
	{
		uint8_t *elem_ptr = elem_base + (size_t)e * elem_size;
		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;

			for (k = 0; k < fcount; k++)
			{
				uint32_t f_off = (uint32_t)field->offset + (uint32_t)k * fstride;
				uint8_t *f_ptr = elem_ptr + f_off;

				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_off + (uint32_t)sub_def->size <= elem_size)
					{
						ocetags_runtime_rebase_and_link_schema(
							sub_def, f_ptr, 1, tag_buf, raw_len, root_size,
							pkg_tags, pkg_tag_count, depth + 1);
					}
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_off + 12u <= elem_size)
					{
						int32_t cnt = *(int32_t const *)(f_ptr + 0);
						uint32_t rel = *(uint32_t const *)(f_ptr + 4);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (cnt > 0 && cnt <= 65536 &&
							rel >= root_size &&
							(uint64_t)rel + (uint64_t)cnt * child_sz <= (uint64_t)raw_len)
						{
							uint8_t *child_base = tag_buf + rel;
							*(int32_t *)(f_ptr + 0) = cnt;
							*(void **)(f_ptr + 4) = child_base;
							*(void **)(f_ptr + 8) = NULL;
							ocetags_runtime_rebase_and_link_schema(
								child_def, child_base, cnt, tag_buf, raw_len, root_size,
								pkg_tags, pkg_tag_count, depth + 1);
						}
						else
						{
							memset(f_ptr, 0, 12);
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_off + 20u <= elem_size)
					{
						int32_t sz = *(int32_t const *)(f_ptr + 0);
						uint32_t rel = *(uint32_t const *)(f_ptr + 12);
						if (sz > 0 && sz <= 16 * 1024 * 1024 &&
							rel >= root_size &&
							(uint64_t)rel + (uint64_t)sz <= (uint64_t)raw_len)
						{
							*(int32_t *)(f_ptr + 0) = sz;
							*(uint32_t *)(f_ptr + 4) = 0;
							*(uint32_t *)(f_ptr + 8) = 0;
							*(void **)(f_ptr + 12) = tag_buf + rel;
							*(void **)(f_ptr + 16) = NULL;
						}
						else
						{
							memset(f_ptr, 0, 20);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_off + 16u <= elem_size)
					{
						int32_t ref_idx = *(int32_t const *)(f_ptr + 12);
						long resolved_handle = NONE;
						uint32_t resolved_grp = *(uint32_t const *)(f_ptr + 0);
						if (ref_idx != -1 && ref_idx != 0)
						{
							uint16_t orig_low = (uint16_t)((uint32_t)ref_idx & 0xFFFFu);
							int m;
							for (m = 0; m < pkg_tag_count; m++)
							{
								if ((uint32_t)ref_idx == pkg_tags[m].orig_index || orig_low == pkg_tags[m].orig_low)
								{
									resolved_handle = pkg_tags[m].runtime_handle;
									resolved_grp = pkg_tags[m].actual_group;
									break;
								}
							}
						}
						if (resolved_grp == 'mod2') resolved_grp = 'mode';
						else if (resolved_grp == 'scex') resolved_grp = 'schi';
						*(uint32_t *)(f_ptr + 0) = (resolved_handle != NONE) ? resolved_grp : 0u;
						*(char const **)(f_ptr + 4) = NULL;
						*(int32_t *)(f_ptr + 8) = 0;
						*(int32_t *)(f_ptr + 12) = (int32_t)resolved_handle;
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_off + 4u <= elem_size)
					{
						int32_t ref_idx = *(int32_t const *)f_ptr;
						long resolved_handle = NONE;
						if (ref_idx != -1 && ref_idx != 0)
						{
							uint16_t orig_low = (uint16_t)((uint32_t)ref_idx & 0xFFFFu);
							int m;
							for (m = 0; m < pkg_tag_count; m++)
							{
								if ((uint32_t)ref_idx == pkg_tags[m].orig_index || orig_low == pkg_tags[m].orig_low)
								{
									resolved_handle = pkg_tags[m].runtime_handle;
									break;
								}
							}
						}
						*(int32_t *)f_ptr = (int32_t)resolved_handle;
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

static long load_native_ocetags_package_from_json(
	char const *json,
	size_t json_len,
	uint32_t req_group,
	char const *req_path,
	uint32_t *out_actual_group)
{
	size_t fmt_pos = 0, tags_pos = 0, tags_end = 0;
	struct ocetags_runtime_pkg_tag *pkg_tags = NULL;
	int pkg_tag_count = 0;
	int i;
	uint8_t **raw_assets = NULL;
	size_t *raw_asset_lens = NULL;
	int raw_asset_count = 0;
	long root_handle = NONE;

	if (!json || json_len < 32 || !req_path || !req_path[0])
		return NONE;
	if (!ocetags_json_find_key_range(json, 0, json_len, "formatVersion", &fmt_pos))
		return NONE;
	if (!ocetags_json_find_key_range(json, 0, json_len, "tags", &tags_pos) ||
		!ocetags_json_skip_value(json, tags_pos, json_len, &tags_end))
		return NONE;

	pkg_tags = (struct ocetags_runtime_pkg_tag *)calloc(OCETAGS_V5_MAX_TAGS, sizeof(*pkg_tags));
	if (!pkg_tags)
		return NONE;

	/* 1. Scan tags[] array and check if tags[0] matches (req_group, req_path) */
	{
		size_t p = tags_pos + 1;
		while (p < tags_end && pkg_tag_count < OCETAGS_V5_MAX_TAGS)
		{
			size_t obj_start, obj_end;
			while (p < tags_end && json[p] != '{' && json[p] != ']')
				p++;
			if (p >= tags_end || json[p] != '{')
				break;
			obj_start = p;
			if (!ocetags_json_skip_value(json, obj_start, tags_end, &obj_end))
				break;
			{
				struct ocetags_runtime_pkg_tag *pt = &pkg_tags[pkg_tag_count];
				char gstr[64];
				gstr[0] = 0;
				ocetags_json_get_str(json, obj_start, obj_end, "group", gstr, sizeof(gstr));
				ocetags_json_get_str(json, obj_start, obj_end, "path", pt->path, sizeof(pt->path));
				ocetags_json_get_u32(json, obj_start, obj_end, "originalIndex", &pt->orig_index);
				pt->orig_low = (uint16_t)(pt->orig_index & 0xFFFFu);
				pt->fourcc = ocetags_group_str_to_fourcc(gstr);
				pt->actual_group = (pt->fourcc == 'mod2') ? 'mode' : ((pt->fourcc == 'scex') ? 'schi' : pt->fourcc);
				pt->obj_start = obj_start;
				pt->obj_end = obj_end;
				pt->runtime_handle = NONE;
				if (pkg_tag_count == 0)
				{
					/* Match root tag! */
					if (pt->fourcc != req_group || _stricmp(pt->path, req_path) != 0)
					{
						free(pkg_tags);
						return NONE;
					}
				}
				pkg_tag_count++;
			}
			p = obj_end;
		}
	}

	if (pkg_tag_count <= 0)
	{
		free(pkg_tags);
		return NONE;
	}

	/* 2. Decode each tag's raw binary data and register in global_tag_instances.
	 * Strictly keep Custom Edition .ocetags packages using their own Custom Edition bitmaps,
	 * shaders, models, and sounds from the .ocetags package! */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct ocetags_runtime_pkg_tag *pt = &pkg_tags[i];
		struct tag_schema_group const *schema_grp = forge_runtime_schema_group_get(pt->fourcc);
		long p0 = schema_grp ? schema_grp->parent_group_tags[0] : NONE;
		long p1 = schema_grp ? schema_grp->parent_group_tags[1] : NONE;
		uint8_t *decoded = NULL;
		size_t decoded_len = 0;
		size_t alloc_sz;

		if (pt->fourcc == 'scex')
		{
			p0 = 'shdr';
			p1 = NONE;
		}

		decoded = ocetags_json_decode_base64_key(json, pt->obj_start, pt->obj_end, "data", &decoded_len);
		if (!decoded || decoded_len == 0)
		{
			free(decoded);
			/* Only reuse an existing map tag if the .ocetags entry has no embedded raw data AND we are on a CE map */
			if (i > 0 && custom_edition_cache_tags_loaded())
			{
				long ex = tag_loaded((long)pt->actual_group, pt->path);
				if (ex != NONE)
				{
					pt->runtime_handle = ex;
					pt->is_reused_existing = 1;
				}
			}
			continue;
		}

		alloc_sz = (decoded_len > 4096u) ? (decoded_len + 256u) : 4096u;
		pt->tag_buf = (uint8_t *)forge_rt_track_alloc(calloc(1, alloc_sz));
		if (!pt->tag_buf)
		{
			free(decoded);
			continue;
		}
		memcpy(pt->tag_buf, decoded, decoded_len);
		pt->raw_len = decoded_len;
		free(decoded);

		{
			char reg_name[256];
			if (i > 0 && tag_loaded((long)pt->actual_group, pt->path) != NONE)
				snprintf(reg_name, sizeof(reg_name), "%s__f%d", pt->path, s_dyn_tags.count);
			else
				snprintf(reg_name, sizeof(reg_name), "%s", pt->path);
			pt->runtime_handle = append_runtime_tag_instance(
				(long)pt->actual_group, p0, p1, reg_name, pt->tag_buf);
		}
	}

	/* 4. Rebase internal tag_blocks/tag_data and link all tag_references across the package */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct ocetags_runtime_pkg_tag *pt = &pkg_tags[i];
		struct tag_schema_group const *schema_grp;
		uint32_t root_sz;

		if (!pt->tag_buf || pt->is_reused_existing || pt->runtime_handle == NONE)
			continue;
		schema_grp = forge_runtime_schema_group_get(pt->fourcc);
		if (!schema_grp || !schema_grp->definition || schema_grp->definition->size <= 0)
			continue;
		root_sz = (uint32_t)schema_grp->definition->size;
		if (pt->raw_len < root_sz)
			continue;

		ocetags_runtime_rebase_and_link_schema(
			schema_grp->definition,
			pt->tag_buf,
			1,
			pt->tag_buf,
			pt->raw_len,
			root_sz,
			pkg_tags,
			pkg_tag_count,
			0);
	}

	/* 5. Decode per-tag embeddedRawDataAssets & embeddedRawDataPatches for Custom Edition 'bitm' and 'snd!' tags */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct ocetags_runtime_pkg_tag *pt = &pkg_tags[i];
		if (!pt->tag_buf || pt->is_reused_existing || pt->runtime_handle == NONE)
			continue;

		if (pt->fourcc == 'bitm' && pt->raw_len >= 0x6Cu)
		{
			struct bitmap_group *bgrp = (struct bitmap_group *)pt->tag_buf;
			uint8_t **tag_assets = NULL;
			size_t *tag_asset_lens = NULL;
			int tag_asset_count = 0;
			size_t assets_pos = 0, assets_end = 0;
			size_t patches_pos = 0, patches_end = 0;
			size_t xbox_pos = 0;
			int tag_source_is_xbox = 0;
			unsigned char chan_order = 0;
			int k, bi, ai;

			if (ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "sourceIsXbox", &xbox_pos) &&
				xbox_pos < pt->obj_end && (json[xbox_pos] == 't' || json[xbox_pos] == '1'))
			{
				tag_source_is_xbox = 1;
			}

			memset(pt->tag_buf + 0x30u, 0, 20u); /* clear bitmap_group.pixel_data (tag_data) */

			/* Check if any shader_model ('soso') uses this bitmap as multipurpose_map (+0xBC + 12 = +0xC8)
			 * without also using it as base_map (+0xB0), detail_map (+0xE8), or reflection_cube_map (+0x170) */
			{
				int used_mp = 0, used_rgba = 0;
				for (k = 0; k < pkg_tag_count; k++)
				{
					struct ocetags_runtime_pkg_tag *st = &pkg_tags[k];
					if (!st->tag_buf || st->fourcc != 'soso' || st->raw_len < 0x178u)
						continue;
					if (*(int32_t const *)(st->tag_buf + 0xC8u) == (int32_t)pt->runtime_handle)
						used_mp = 1;
					if (*(int32_t const *)(st->tag_buf + 0xB0u) == (int32_t)pt->runtime_handle ||
						*(int32_t const *)(st->tag_buf + 0xE8u) == (int32_t)pt->runtime_handle ||
						*(int32_t const *)(st->tag_buf + 0x170u) == (int32_t)pt->runtime_handle)
						used_rgba = 1;
				}
				if (used_mp && !used_rgba)
					chan_order = 1; /* _custom_edition_channels_multipurpose */
			}

			/* Decode per-tag embeddedRawDataAssets[] inside pt->obj_start .. pt->obj_end */
			if (ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "embeddedRawDataAssets", &assets_pos) &&
				ocetags_json_skip_value(json, assets_pos, pt->obj_end, &assets_end))
			{
				size_t p = assets_pos + 1;
				tag_assets = (uint8_t **)calloc(64, sizeof(uint8_t *));
				tag_asset_lens = (size_t *)calloc(64, sizeof(size_t));
				while (tag_assets && tag_asset_lens && p < assets_end && tag_asset_count < 64)
				{
					size_t a_start, a_end;
					while (p < assets_end && json[p] != '{' && json[p] != ']')
						p++;
					if (p >= assets_end || json[p] != '{')
						break;
					a_start = p;
					if (!ocetags_json_skip_value(json, a_start, assets_end, &a_end))
						break;
					tag_assets[tag_asset_count] = ocetags_json_decode_base64_key(
						json, a_start, a_end, "data", &tag_asset_lens[tag_asset_count]);
					tag_asset_count++;
					p = a_end;
				}
			}

			for (bi = 0; bi < bgrp->bitmaps.count && bgrp->bitmaps.address; bi++)
			{
				struct bitmap_data *bmp = (struct bitmap_data *)((uint8_t *)bgrp->bitmaps.address + (size_t)bi * sizeof(struct bitmap_data));
				bmp->base_address = NULL;
				bmp->hardware_format = NULL;
				bmp->cache_block_index = NONE;
				bmp->tag_index = pt->runtime_handle;
			}

			/* Apply per-tag embeddedRawDataPatches[] (supports both patchOffset and offsetFieldOffset) */
			if (tag_asset_count > 0 &&
				ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "embeddedRawDataPatches", &patches_pos) &&
				ocetags_json_skip_value(json, patches_pos, pt->obj_end, &patches_end))
			{
				size_t p = patches_pos + 1;
				while (p < patches_end)
				{
					size_t p_start, p_end;
					uint32_t a_idx = 0xFFFFFFFFu, patch_off = 0xFFFFFFFFu;
					while (p < patches_end && json[p] != '{' && json[p] != ']')
						p++;
					if (p >= patches_end || json[p] != '{')
						break;
					p_start = p;
					if (!ocetags_json_skip_value(json, p_start, patches_end, &p_end))
						break;
					if (ocetags_json_get_u32(json, p_start, p_end, "assetIndex", &a_idx) &&
						(ocetags_json_get_u32(json, p_start, p_end, "patchOffset", &patch_off) ||
						 ocetags_json_get_u32(json, p_start, p_end, "offsetFieldOffset", &patch_off)) &&
						a_idx < (uint32_t)tag_asset_count &&
						tag_assets[a_idx] && tag_asset_lens[a_idx] > 0 &&
						patch_off >= 24u && patch_off + 24u <= pt->raw_len)
					{
						struct bitmap_data *bmp = (struct bitmap_data *)(pt->tag_buf + (patch_off - 24u));
						bmp->base_address = tag_assets[a_idx];
						bmp->pixels_size = (long)tag_asset_lens[a_idx];
					}
					p = p_end;
				}
			}

			/* Finalize each bitmap_data entry: allocate in Xbox contiguous memory via forge_phys_alloc,
			 * convert Custom Edition texel layout via rasterizer_xbox_bitmap_rebuild_hardware_format,
			 * and initialize D3DBaseTexture hardware_format! */
			for (bi = 0; bi < bgrp->bitmaps.count && bgrp->bitmaps.address; bi++)
			{
				struct bitmap_data *bmp = (struct bitmap_data *)((uint8_t *)bgrp->bitmaps.address + (size_t)bi * sizeof(struct bitmap_data));
				uint8_t const *src_pixels = (uint8_t const *)bmp->base_address;
				size_t src_len = (bmp->pixels_size > 0) ? (size_t)bmp->pixels_size : 0u;
				short max_mips;
				long req_bytes;
				size_t alloc_bytes;
				void *pix_copy;
				D3DBaseTexture *tex;

				if ((!src_pixels || src_len == 0) && bi < tag_asset_count && tag_assets[bi] && tag_asset_lens[bi] > 0)
				{
					src_pixels = tag_assets[bi];
					src_len = tag_asset_lens[bi];
				}
				bmp->base_address = NULL;
				bmp->hardware_format = NULL;

				bmp->signature = 'bitm';
				bmp->flags &= (unsigned short)~(0x80u | 0x08u | 0x10u | 0x100u);
				if (bmp->width > 0 && (bmp->width & (bmp->width - 1)) == 0 &&
					bmp->height > 0 && (bmp->height & (bmp->height - 1)) == 0)
					bmp->flags |= 0x01u; /* _bitmap_power_of_two_dimensions_bit */
				if (bmp->format >= 14 && bmp->format <= 16)
					bmp->flags |= 0x02u; /* _bitmap_compressed_bit */
				else
					bmp->flags &= (unsigned short)~0x02u;
				if (bmp->format == 17)
					bmp->flags |= 0x04u; /* _bitmap_palettized_bit */

				if (!src_pixels || src_len == 0 || bmp->width <= 0 || bmp->height <= 0 || bmp->depth <= 0)
					continue;

				max_mips = rasterizer_xbox_bitmap_get_max_mipmap_count(bmp);
				if (bmp->mipmap_count < 0)
					bmp->mipmap_count = 0;
				if (bmp->mipmap_count > max_mips)
					bmp->mipmap_count = max_mips;
				while (bmp->mipmap_count > 0 &&
					   (size_t)bitmap_get_pixel_data_size(bmp) > src_len)
				{
					bmp->mipmap_count--;
				}
				req_bytes = rasterizer_xbox_bitmap_get_pixel_data_size(bmp);
				if (req_bytes <= 0)
					continue;
				alloc_bytes = ((size_t)req_bytes > src_len) ? (size_t)req_bytes : src_len;
				pix_copy = forge_phys_alloc(alloc_bytes);
				if (!pix_copy)
					continue;
				tex = (D3DBaseTexture *)forge_session_calloc(sizeof(D3DBaseTexture));
				if (!tex)
					continue;
				memcpy(pix_copy, src_pixels, src_len);
				bmp->base_address = pix_copy;
				bmp->pixels_offset = 0;
				bmp->pixels_size = (long)alloc_bytes;
				bmp->tag_index = pt->runtime_handle;
				bmp->cache_block_index = NONE;

				if (tag_source_is_xbox)
				{
					halo_custom_edition_texels_channels(bmp->base_address, 0 /* _custom_edition_channels_xbox */);
				}
				else
				{
					halo_custom_edition_texels_channels(bmp->base_address, chan_order);
					rasterizer_xbox_bitmap_rebuild_hardware_format(bmp);
				}

				tex->Data = 0;
				tex->Lock = 0;
				tex->Common = D3DCOMMON_TYPE_TEXTURE | 1;
				if (TEST_FLAG(bmp->flags, 4 /* _bitmap_linear_bit */))
				{
					tex->Format =
						(bitmap_format_to_d3d_linear_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
						(1 << D3DFORMAT_MIPMAP_SHIFT) |
						(2 << D3DFORMAT_DIMENSION_SHIFT) |
						D3DFORMAT_BORDERSOURCE_COLOR |
						D3DFORMAT_DMACHANNEL_A;
					tex->Size =
						(((bitmap_mipmap_get_row_pitch(bmp, 0) + D3DTEXTURE_PITCH_ALIGNMENT - 1) / D3DTEXTURE_PITCH_ALIGNMENT - 1)
							<< D3DSIZE_PITCH_SHIFT) |
						((bmp->height - 1) << D3DSIZE_HEIGHT_SHIFT) |
						(bmp->width - 1);
				}
				else
				{
					tex->Format =
						(floor_log2(bmp->depth) << D3DFORMAT_PSIZE_SHIFT) |
						(floor_log2(bmp->height) << D3DFORMAT_VSIZE_SHIFT) |
						(floor_log2(bmp->width) << D3DFORMAT_USIZE_SHIFT) |
						(bitmap_format_to_d3d_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
						((bmp->type == 1 /* _bitmap_type_3d */ ? 3 : 2) << D3DFORMAT_DIMENSION_SHIFT) |
						((rasterizer_xbox_bitmap_get_max_mipmap_count(bmp) + 1) << D3DFORMAT_MIPMAP_SHIFT) |
						(bmp->type == 2 /* _bitmap_type_cube_map */ ? D3DFORMAT_CUBEMAP : 0) |
						D3DFORMAT_BORDERSOURCE_COLOR |
						D3DFORMAT_DMACHANNEL_A;
					tex->Size = 0;
				}
				IDirect3DBaseTexture8_Register(tex, bmp->base_address);
				forge_track_d3d_texture(tex);
				bmp->hardware_format = tex;
			}

			if (tag_assets)
			{
				for (ai = 0; ai < tag_asset_count; ai++)
					free(tag_assets[ai]);
				free(tag_assets);
			}
			free(tag_asset_lens);
		}
		else if (pt->fourcc == 'snd!' && pt->raw_len >= 0xA4u)
		{
			struct sound_definition *sdef = (struct sound_definition *)pt->tag_buf;
			uint8_t **tag_assets = NULL;
			size_t *tag_asset_lens = NULL;
			int tag_asset_count = 0;
			size_t assets_pos = 0, assets_end = 0;
			size_t patches_pos = 0, patches_end = 0;
			long channels = (sdef->encoding == 1) ? 2 : 1;
			long rate = (sdef->sample_rate == 1) ? 44100 : 22050;
			long encoded_rate = (channels == 1) ? 22050 : rate;
			int pr_i, pm_i, ai, flat_perm_idx = 0, valid_perms = 0;

			/* Decode per-tag embeddedRawDataAssets[] inside pt->obj_start .. pt->obj_end */
			if (ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "embeddedRawDataAssets", &assets_pos) &&
				ocetags_json_skip_value(json, assets_pos, pt->obj_end, &assets_end))
			{
				size_t p = assets_pos + 1;
				tag_assets = (uint8_t **)calloc(128, sizeof(uint8_t *));
				tag_asset_lens = (size_t *)calloc(128, sizeof(size_t));
				while (tag_assets && tag_asset_lens && p < assets_end && tag_asset_count < 128)
				{
					size_t a_start, a_end;
					while (p < assets_end && json[p] != '{' && json[p] != ']')
						p++;
					if (p >= assets_end || json[p] != '{')
						break;
					a_start = p;
					if (!ocetags_json_skip_value(json, a_start, assets_end, &a_end))
						break;
					tag_assets[tag_asset_count] = ocetags_json_decode_base64_key(
						json, a_start, a_end, "data", &tag_asset_lens[tag_asset_count]);
					tag_asset_count++;
					p = a_end;
				}
			}

			sdef->promotion_sound.index = NONE;
			sdef->promotion_count = 0;
			if (channels == 1 && sdef->sample_rate == 1)
				sdef->sample_rate = 0; /* Xbox plays mono sounds at 22 kHz */
			if (sdef->minimum_distance <= 0.0f) sdef->minimum_distance = 1.0f;
			if (sdef->maximum_distance <= 0.0f) sdef->maximum_distance = 30.0f;
			if (sdef->random_pitch_bounds.lower <= 0.0f) sdef->random_pitch_bounds.lower = 1.0f;
			if (sdef->random_pitch_bounds.upper <= 0.0f) sdef->random_pitch_bounds.upper = 1.0f;
			if (sdef->zero_skip_fraction_modifier == 0.0f && sdef->one_skip_fraction_modifier == 0.0f)
			{
				sdef->zero_skip_fraction_modifier = 1.0f;
				sdef->one_skip_fraction_modifier = 1.0f;
			}
			if (sdef->zero_gain_modifier == 0.0f && sdef->one_gain_modifier == 0.0f)
			{
				sdef->zero_gain_modifier = 1.0f;
				sdef->one_gain_modifier = 1.0f;
			}
			if (sdef->zero_pitch_modifier == 0.0f && sdef->one_pitch_modifier == 0.0f)
			{
				sdef->zero_pitch_modifier = 1.0f;
				sdef->one_pitch_modifier = 1.0f;
			}

			/* Match embeddedRawDataPatches to permutations */
			if (tag_asset_count > 0 &&
				ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "embeddedRawDataPatches", &patches_pos) &&
				ocetags_json_skip_value(json, patches_pos, pt->obj_end, &patches_end))
			{
				size_t p = patches_pos + 1;
				while (p < patches_end)
				{
					size_t p_start, p_end;
					uint32_t a_idx = 0xFFFFFFFFu, patch_off = 0xFFFFFFFFu;
					while (p < patches_end && json[p] != '{' && json[p] != ']')
						p++;
					if (p >= patches_end || json[p] != '{')
						break;
					p_start = p;
					if (!ocetags_json_skip_value(json, p_start, patches_end, &p_end))
						break;
					if (ocetags_json_get_u32(json, p_start, p_end, "assetIndex", &a_idx) &&
						(ocetags_json_get_u32(json, p_start, p_end, "patchOffset", &patch_off) ||
						 ocetags_json_get_u32(json, p_start, p_end, "offsetFieldOffset", &patch_off)) &&
						a_idx < (uint32_t)tag_asset_count &&
						tag_assets[a_idx] && tag_asset_lens[a_idx] > 0)
					{
						for (pr_i = 0; pr_i < sdef->pitch_ranges.count && sdef->pitch_ranges.address; pr_i++)
						{
							struct sound_pitch_range *pr = (struct sound_pitch_range *)((uint8_t *)sdef->pitch_ranges.address + (size_t)pr_i * sizeof(struct sound_pitch_range));
							for (pm_i = 0; pm_i < pr->permutations.count && pr->permutations.address; pm_i++)
							{
								struct sound_permutation *perm = (struct sound_permutation *)((uint8_t *)pr->permutations.address + (size_t)pm_i * sizeof(struct sound_permutation));
								uint32_t perm_off = (uint32_t)((uint8_t *)perm - pt->tag_buf);
								if (patch_off >= perm_off + 0x40u && patch_off < perm_off + 0x54u)
								{
									perm->samples.address = tag_assets[a_idx];
									perm->samples.size = (long)tag_asset_lens[a_idx];
								}
							}
						}
					}
					p = p_end;
				}
			}

			for (pr_i = 0; pr_i < sdef->pitch_ranges.count && sdef->pitch_ranges.address; pr_i++)
			{
				struct sound_pitch_range *pr = (struct sound_pitch_range *)((uint8_t *)sdef->pitch_ranges.address + (size_t)pr_i * sizeof(struct sound_pitch_range));
				if (pr->natural_pitch <= 0.0f) pr->natural_pitch = 1.0f;
				pr->playback_rate = 1.0f / pr->natural_pitch;
				pr->played_permutation_mask = 0xFFFFFFFFu;
				pr->previous_permutation_index = NONE;
				pr->forced_permutation_index = NONE;
				if (pr->actual_permutation_count <= 0 || pr->actual_permutation_count > pr->permutations.count)
					pr->actual_permutation_count = (short)pr->permutations.count;

				for (pm_i = 0; pm_i < pr->permutations.count && pr->permutations.address; pm_i++, flat_perm_idx++)
				{
					struct sound_permutation *perm = (struct sound_permutation *)((uint8_t *)pr->permutations.address + (size_t)pm_i * sizeof(struct sound_permutation));
					uint8_t const *src_snd = (uint8_t const *)perm->samples.address;
					size_t src_snd_len = (perm->samples.size > 0) ? (size_t)perm->samples.size : 0u;
					unsigned long encoded_bytes = 0;
					void *encoded_buf = NULL;

					if ((!src_snd || src_snd_len == 0) && flat_perm_idx < tag_asset_count &&
						tag_assets[flat_perm_idx] && tag_asset_lens[flat_perm_idx] > 0)
					{
						src_snd = tag_assets[flat_perm_idx];
						src_snd_len = tag_asset_lens[flat_perm_idx];
					}
					perm->samples.address = NULL;
					perm->samples.size = 0;
					perm->samples.file_offset = 0;
					perm->unknown0 = NONE;
					perm->unknown1 = 0;
					perm->unknown2 = (unsigned long)pt->runtime_handle;
					perm->unknown3 = (unsigned long)pt->runtime_handle;
					if (perm->gain <= 0.0f)
						perm->gain = 1.0f;

					if (src_snd && src_snd_len > 0)
					{
						if (perm->compression == 1 /* Xbox ADPCM */ && rate == encoded_rate)
						{
							encoded_buf = malloc(src_snd_len);
							if (encoded_buf)
							{
								memcpy(encoded_buf, src_snd, src_snd_len);
								encoded_bytes = (unsigned long)src_snd_len;
							}
						}
						else
						{
							encoded_buf = custom_edition_sounds_encode(
								src_snd,
								(long)src_snd_len,
								perm->compression,
								FALSE /* .ocetags raw data is little-endian */,
								channels,
								rate,
								encoded_rate,
								&encoded_bytes);
						}
						if (encoded_buf && encoded_bytes > 0 && encoded_bytes <= MAXIMUM_SOUND_DATA_SIZE)
						{
							forge_rt_track_alloc(encoded_buf);
							perm->samples.address = encoded_buf;
							perm->samples.size = (long)encoded_bytes;
							perm->compression = 1; /* SOUND_COMPRESSION_XBOX_ADPCM */
							perm->sample_buffer_size = 0;
							forge_register_dyn_sound_perm(perm);
							valid_perms++;
						}
						else
						{
							free(encoded_buf);
						}
					}
				}
			}
			sdef->compression = 1;
			if (valid_perms == 0)
			{
				sdef->pitch_ranges.count = 0;
				sdef->pitch_ranges.address = NULL;
			}

			if (tag_assets)
			{
				for (ai = 0; ai < tag_asset_count; ai++)
					free(tag_assets[ai]);
				free(tag_assets);
			}
			free(tag_asset_lens);
		}
	}

	/* 6. Perform OpenCE runtime conversions on models ('mod2'->'mode'), shaders, animations, weapons, HUD, collision, and vehicles */
	for (i = 0; i < pkg_tag_count; i++)
	{
		struct ocetags_runtime_pkg_tag *pt = &pkg_tags[i];
		if (!pt->tag_buf || pt->is_reused_existing || pt->runtime_handle == NONE)
			continue;

		/* Shader runtime type and scex->schi conversion */
		if (ocetags_is_shader_fourcc(pt->fourcc) && pt->raw_len >= 0x28u)
		{
			int16_t stype = 4;
			if (pt->fourcc == 'senv') stype = 3;
			else if (pt->fourcc == 'soso') stype = 4;
			else if (pt->fourcc == 'sotr') stype = 5;
			else if (pt->fourcc == 'schi' || pt->fourcc == 'scex') stype = 6;
			else if (pt->fourcc == 'swat') stype = 7;
			else if (pt->fourcc == 'sgla') stype = 8;
			else if (pt->fourcc == 'smet') stype = 9;
			else if (pt->fourcc == 'spla') stype = 10;
			*(int16_t *)(pt->tag_buf + 0x24u) = stype;

			if (pt->fourcc == 'scex' && pt->raw_len >= 0x78u)
			{
				if (*(int32_t const *)(pt->tag_buf + 0x54u) == 0 && *(int32_t const *)(pt->tag_buf + 0x60u) > 0)
				{
					memcpy(pt->tag_buf + 0x54u, pt->tag_buf + 0x60u, 12);
					*(uint32_t *)(pt->tag_buf + 0x60u) = *(uint32_t const *)(pt->tag_buf + 0x6Cu);
					memset(pt->tag_buf + 0x64u, 0, 8);
				}
			}
		}
		else if (pt->fourcc == 'mod2' && pt->raw_len >= 0xE8u)
		{
			uint8_t *mbuf = pt->tag_buf;
			uint32_t mflags = *(uint32_t const *)(mbuf + 0x00u);
			int has_local_nodes = ((mflags >> 1) & 1u) != 0;
			int32_t node_cnt = *(int32_t const *)(mbuf + 0xB8u);
			uint8_t *node_base = *(uint8_t **)(mbuf + 0xBCu);
			int32_t geom_cnt = *(int32_t const *)(mbuf + 0xD0u);
			uint8_t *geom_base = *(uint8_t **)(mbuf + 0xD4u);
			int32_t shdr_cnt = *(int32_t const *)(mbuf + 0xDCu);
			uint8_t *shdr_base = *(uint8_t **)(mbuf + 0xE0u);
			int n, s_idx;

			if (!(*(float const *)(mbuf + 0x30u) > 0.0001f && *(float const *)(mbuf + 0x30u) < 10000.0f))
				*(float *)(mbuf + 0x30u) = 1.0f;
			if (!(*(float const *)(mbuf + 0x34u) > 0.0001f && *(float const *)(mbuf + 0x34u) < 10000.0f))
				*(float *)(mbuf + 0x34u) = 1.0f;

			for (s_idx = 0; s_idx < shdr_cnt && shdr_base; s_idx++)
			{
				int16_t *perm_idx_ptr = (int16_t *)(shdr_base + (size_t)s_idx * 32u + 16u);
				if (*perm_idx_ptr < 0)
					*perm_idx_ptr = 0;
			}

			/* Ensure model nodes have valid quaternions and runtime_default_inverse_matrix */
			if (node_cnt > 0 && node_base)
			{
				struct real_matrix4x3 default_node_mats[64];
				int need_inv_calc = 0;

				for (n = 0; n < node_cnt; n++)
				{
					uint8_t *mn = node_base + (size_t)n * 156u;
					float qi = *(float const *)(mn + 0x34u);
					float qj = *(float const *)(mn + 0x38u);
					float qk = *(float const *)(mn + 0x3Cu);
					float qw = *(float const *)(mn + 0x40u);
					float mscale = *(float const *)(mn + 0x68u);
					if (qi == 0.0f && qj == 0.0f && qk == 0.0f && qw == 0.0f)
						*(float *)(mn + 0x40u) = 1.0f;
					if (!(mscale > 0.0001f && mscale < 1000.0f))
						need_inv_calc = 1;
				}
				if (need_inv_calc)
				{
					memset(default_node_mats, 0, sizeof(default_node_mats));
					model_get_node_matrices((struct model const *)mbuf, default_node_mats, NULL, NULL, NULL);
					for (n = 0; n < node_cnt && n < 64; n++)
					{
						uint8_t *mn = node_base + (size_t)n * 156u;
						float mscale = *(float const *)(mn + 0x68u);
						if (!(mscale > 0.0001f && mscale < 1000.0f))
						{
							if (default_node_mats[n].scale > 0.0001f)
							{
								matrix4x3_inverse(
									&default_node_mats[n],
									(struct real_matrix4x3 *)(mn + 0x68u));
							}
							else
							{
								memset(mn + 0x68u, 0, 52);
								*(float *)(mn + 0x68u) = 1.0f;
								*(float *)(mn + 0x6Cu) = 1.0f;
								*(float *)(mn + 0x7Cu) = 1.0f;
								*(float *)(mn + 0x8Cu) = 1.0f;
							}
						}
					}
				}
				for (n = 0; n < 5; n++)
				{
					int16_t *cutoff = (int16_t *)(mbuf + 0x1Cu + (size_t)n * 2u);
					if (*cutoff <= 0 || *cutoff > node_cnt)
						*cutoff = (int16_t)(node_cnt - 1);
				}
			}

			/* Convert 132-byte custom_edition_model_part elements in-place to 104-byte model_geometry_part
			 * and build hardware vertex/triangle buffers from gbxmodelGeometryParts[] */
			{
				size_t gparts_arr = 0, gparts_end = 0;
				int has_gparts = (ocetags_json_find_key_range(json, pt->obj_start, pt->obj_end, "gbxmodelGeometryParts", &gparts_arr) &&
								  ocetags_json_skip_value(json, gparts_arr, pt->obj_end, &gparts_end));
				int g_idx;

				for (g_idx = 0; g_idx < geom_cnt && geom_base; g_idx++)
				{
					uint8_t *geom = geom_base + (size_t)g_idx * 48u;
					int32_t part_cnt = *(int32_t const *)(geom + 36u);
					uint8_t *parts_base = *(uint8_t **)(geom + 40u);
					int p_idx;

					if (!parts_base || part_cnt <= 0)
						continue;

					for (p_idx = 0; p_idx < part_cnt; p_idx++)
					{
						uint8_t ce_part[132];
						uint8_t xbox_part[104];
						uint8_t *verts_raw = NULL;
						size_t verts_bytes = 0;
						uint8_t *tris_raw = NULL;
						size_t tris_bytes = 0;

						memcpy(ce_part, parts_base + (size_t)p_idx * 132u, 132u);
						memset(xbox_part, 0, sizeof(xbox_part));
						memcpy(xbox_part, ce_part, 32u);
						*(uint32_t *)(xbox_part + 0u) &= ~0x02u; /* clear _model_geometry_part_local_nodes_bit */
						xbox_part[6] = 0xFFu; /* previous_part_index = -1 */
						xbox_part[7] = 0xFFu; /* next_part_index = -1 */
						if (has_local_nodes)
						{
							int16_t lnc = (int16_t)ce_part[107u];
							uint8_t const *ln = ce_part + 108u;
							int16_t c0 = *(int16_t const *)(xbox_part + 8u);
							int16_t c1 = *(int16_t const *)(xbox_part + 10u);
							if (lnc > 0 && lnc <= 22)
							{
								if (c0 >= 0 && c0 < lnc) *(int16_t *)(xbox_part + 8u) = (int16_t)ln[c0];
								if (c1 >= 0 && c1 < lnc) *(int16_t *)(xbox_part + 10u) = (int16_t)ln[c1];
							}
						}
						((struct vertex_buffer *)(xbox_part + 84u))->type = _rasterizer_vertex_type_model_compressed;

						/* Find matching entry in gbxmodelGeometryParts[] */
						if (has_gparts)
						{
							size_t gp = gparts_arr + 1;
							while (gp < gparts_end)
							{
								size_t gp_start, gp_end;
								uint32_t j_geom = 0xFFFFFFFFu, j_part = 0xFFFFFFFFu;
								while (gp < gparts_end && json[gp] != '{' && json[gp] != ']')
									gp++;
								if (gp >= gparts_end || json[gp] != '{')
									break;
								gp_start = gp;
								if (!ocetags_json_skip_value(json, gp_start, gparts_end, &gp_end))
									break;
								if (ocetags_json_get_u32(json, gp_start, gp_end, "geometryIndex", &j_geom) &&
									ocetags_json_get_u32(json, gp_start, gp_end, "partIndex", &j_part) &&
									j_geom == (uint32_t)g_idx && j_part == (uint32_t)p_idx)
								{
									verts_raw = ocetags_json_decode_base64_key(json, gp_start, gp_end, "vertexData", &verts_bytes);
									if (!verts_raw)
										verts_raw = ocetags_json_decode_base64_key(json, gp_start, gp_end, "vertices", &verts_bytes);
									tris_raw = ocetags_json_decode_base64_key(json, gp_start, gp_end, "triangleData", &tris_bytes);
									if (!tris_raw)
										tris_raw = ocetags_json_decode_base64_key(json, gp_start, gp_end, "triangles", &tris_bytes);
									break;
								}
								gp = gp_end;
							}
						}

						if (verts_raw && tris_raw && verts_bytes >= 3u * 68u && tris_bytes >= 6u)
						{
							int32_t vtx_count = (int32_t)(verts_bytes / 68u);
							int32_t idx_count = (int32_t)(tris_bytes / 2u);
							uint16_t const *raw_ibuf = (uint16_t const *)tris_raw;
							int16_t local_node_count = (int16_t)ce_part[107u];
							uint8_t const *local_nodes = ce_part + 108u;
							int v, c;

							while (idx_count > 3 && raw_ibuf[idx_count - 1] >= (uint16_t)vtx_count)
								idx_count--;

							for (v = 0; v < vtx_count; v++)
							{
								uint8_t *vp = verts_raw + (size_t)v * 68u;
								int16_t n0 = *(int16_t const *)(vp + 56u);
								int16_t n1 = *(int16_t const *)(vp + 58u);
								float w0 = *(float const *)(vp + 60u);
								float w1 = *(float const *)(vp + 64u);

								for (c = 0; c < 9; c++)
								{
									float val = *(float const *)(vp + 12u + (size_t)c * 4u);
									if (!(val >= -1.0f && val <= 1.0f))
										*(float *)(vp + 12u + (size_t)c * 4u) = (c % 3 == 0) ? 1.0f : 0.0f;
								}

								if (has_local_nodes && local_node_count > 0 && local_node_count <= 22)
								{
									n0 = (n0 >= 0 && n0 < local_node_count) ? (int16_t)local_nodes[n0] : 0;
									n1 = (n1 >= 0 && n1 < local_node_count) ? (int16_t)local_nodes[n1] : 0;
								}
								if (node_cnt > 0)
								{
									if (n0 < 0 || n0 >= node_cnt) n0 = 0;
									if (n1 < 0 || n1 >= node_cnt) n1 = 0;
								}
								else
								{
									n0 = 0;
									n1 = 0;
								}
								if (!(w0 >= 0.0f && w0 <= 1.0f) || !(w1 >= 0.0f && w1 <= 1.0f))
								{
									w0 = 1.0f;
									w1 = 0.0f;
								}
								*(int16_t *)(vp + 56u) = n0;
								*(int16_t *)(vp + 58u) = n1;
								*(float *)(vp + 60u) = w0;
								*(float *)(vp + 64u) = w1;
							}

							if (vtx_count >= 3 && idx_count >= 3)
							{
								uint32_t uncomp_sz = (uint32_t)vtx_count * 68u;
								uint32_t comp_sz = (uint32_t)vtx_count * 32u;
								uint32_t idx_sz = (uint32_t)idx_count * 2u;
								void *hw_verts = forge_phys_alloc(comp_sz);
								void *hw_tris = forge_phys_alloc(idx_sz);
								if (hw_verts && hw_tris)
								{
									uint16_t *tris_u16 = (uint16_t *)hw_tris;
									int32_t k;
									rasterizer_geometry_compress_vertices(
										_rasterizer_vertex_type_model_uncompressed,
										vtx_count,
										hw_verts,
										(long)comp_sz,
										verts_raw,
										(long)uncomp_sz);
									memcpy(hw_tris, tris_raw, idx_sz);
									for (k = 0; k < idx_count; k++)
									{
										if (tris_u16[k] >= (uint16_t)vtx_count)
											tris_u16[k] = (k > 0 && tris_u16[k - 1] < (uint16_t)vtx_count) ? tris_u16[k - 1] : 0u;
									}
									rasterizer_vertex_buffer_new(
										(struct vertex_buffer *)(xbox_part + 84u),
										_rasterizer_vertex_type_model_compressed,
										vtx_count,
										hw_verts,
										(long)comp_sz);
									rasterizer_triangle_buffer_new(
										(struct triangle_buffer *)(xbox_part + 68u),
										_triangle_buffer_type_precompiled_strip,
										idx_count - 2,
										hw_tris);
								}
							}
						}

						free(verts_raw);
						free(tris_raw);
						memcpy(parts_base + (size_t)p_idx * 104u, xbox_part, 104u);
						if (((struct vertex_buffer *)(parts_base + (size_t)p_idx * 104u + 84u))->count > 0)
							forge_track_vb((struct vertex_buffer *)(parts_base + (size_t)p_idx * 104u + 84u));
						if (((struct triangle_buffer *)(parts_base + (size_t)p_idx * 104u + 68u))->count > 0)
							forge_track_tb((struct triangle_buffer *)(parts_base + (size_t)p_idx * 104u + 68u));
					}
				}
			}

			/* Clear _gbxmodel_parts_have_local_nodes_bit (bit 1) now that local nodes are resolved */
			*(uint32_t *)(mbuf + 0x00u) = mflags & ~(1u << 1);
			models_fix_transparent_part_links();
		}
		else if (pt->fourcc == 'antr' && pt->raw_len >= 0x80u)
		{
			/* Sanitize animation_graph object_overlays (+0x00, stride 20) and clamp animations node_count */
			int32_t ov_cnt = *(int32_t const *)(pt->tag_buf + 0x00u);
			uint8_t *ov_base = *(uint8_t **)(pt->tag_buf + 0x04u);
			int32_t anim_cnt = *(int32_t const *)(pt->tag_buf + 0x74u);
			uint8_t *anim_base = *(uint8_t **)(pt->tag_buf + 0x78u);
			int32_t node_cnt = *(int32_t const *)(pt->tag_buf + 0x5Cu);
			int a;

			if (ov_cnt > 0 && ov_base)
			{
				for (a = 0; a < ov_cnt; a++)
				{
					uint8_t *ov = ov_base + (size_t)a * 20u;
					int16_t fn_ctrl = *(int16_t const *)(ov + 0x04u);
					int16_t fn_idx = *(int16_t const *)(ov + 0x06u);
					if (fn_ctrl < 0 || fn_ctrl > 3 || fn_idx < 0 || fn_idx >= 4)
					{
						*(int16_t *)(ov + 0x02u) = -1;
						*(int16_t *)(ov + 0x04u) = 0;
						*(int16_t *)(ov + 0x06u) = 0;
					}
				}
			}
			if (anim_cnt > 0 && anim_base)
			{
				for (a = 0; a < anim_cnt; a++)
				{
					uint8_t *an = anim_base + (size_t)a * 180u;
					int16_t nc = *(int16_t const *)(an + 0x2Cu);
					if (nc < 0 || nc > 64 || (node_cnt > 0 && nc > node_cnt))
						*(int16_t *)(an + 0x2Cu) = (int16_t)((node_cnt > 0 && node_cnt <= 64) ? node_cnt : 1);
				}
			}
		}
		else if (pt->fourcc == 'weap' && pt->raw_len >= 0x508u)
		{
			/* Convert Custom Edition weapon exported function modes at +0x330 (17->15, 18->16) */
			int f;
			for (f = 0; f < 4; f++)
			{
				int16_t *fn_mode = (int16_t *)(pt->tag_buf + 0x330u + (size_t)f * 2u);
				if (*fn_mode == 17) *fn_mode = 15;
				else if (*fn_mode == 18) *fn_mode = 16;
			}
		}
		else if (pt->fourcc == 'coll' && pt->raw_len >= 0x298u)
		{
			/* Sanitize collision pathfinding box and Mantle 0x0BDEA5CE vertex offsets */
			int pf_i, n;
			int32_t reg_cnt = *(int32_t const *)(pt->tag_buf + 0x240u);
			int32_t cn_cnt = *(int32_t const *)(pt->tag_buf + 0x28Cu);
			uint8_t *cn_base = *(uint8_t **)(pt->tag_buf + 0x290u);

			for (pf_i = 0; pf_i < 6; pf_i++)
			{
				float pfv = *(float const *)(pt->tag_buf + 0x268u + (size_t)pf_i * 4u);
				if (!(pfv >= -500.0f && pfv <= 500.0f))
					*(float *)(pt->tag_buf + 0x268u + (size_t)pf_i * 4u) = (pf_i & 1) ? 2.5f : -2.5f;
			}
			if (cn_cnt > 0 && cn_base)
			{
				for (n = 0; n < cn_cnt; n++)
				{
					uint8_t *cn = cn_base + (size_t)n * 64u;
					int16_t r_idx = *(int16_t const *)(cn + 0x20u);
					int32_t bsp_cnt = *(int32_t const *)(cn + 0x34u);
					uint8_t *bsp_base = *(uint8_t **)(cn + 0x38u);
					int b;

					if (r_idx != -1 && (r_idx < 0 || r_idx >= reg_cnt))
						*(int16_t *)(cn + 0x20u) = (reg_cnt > 0) ? 0 : -1;
					for (b = 0; b < bsp_cnt && bsp_base; b++)
					{
						uint8_t *bsp = bsp_base + (size_t)b * 96u;
						int32_t v_cnt = *(int32_t const *)(bsp + 7u * 12u + 0u);
						uint8_t *v_base = *(uint8_t **)(bsp + 7u * 12u + 4u);
						int v_i, c_i;
						for (v_i = 0; v_i < v_cnt && v_base; v_i++)
						{
							uint8_t *cv = v_base + (size_t)v_i * 16u;
							for (c_i = 0; c_i < 3; c_i++)
							{
								float val = *(float const *)(cv + (size_t)c_i * 4u);
								if (!(val >= -500.0f && val <= 500.0f))
								{
									uint32_t raw_bits = *(uint32_t const *)(cv + (size_t)c_i * 4u);
									uint32_t fixed_bits = raw_bits - 0x0BDEA5CEu;
									float fixed_val = 0.0f;
									if (fixed_bits >= 0x40440000u && fixed_bits <= 0x41B40000u)
										memcpy(&fixed_val, &fixed_bits, 4);
									*(float *)(cv + (size_t)c_i * 4u) = fixed_val;
								}
							}
						}
					}
				}
			}
		}
		else if (pt->fourcc == 'vehi' && pt->raw_len >= 0x3F0u)
		{
			patch_vehicle_tag_for_player_driving(pt->runtime_handle, pt->path);
		}
	}

	root_handle = pkg_tags[0].runtime_handle;
	if (root_handle != NONE && s_dyn_tags.count < FORGE_MAX_DYNAMIC_TAGS)
	{
		struct forge_dynamic_tag_entry *entry = &s_dyn_tags.entries[s_dyn_tags.count++];
		memset(entry, 0, sizeof(*entry));
		entry->group_tag = req_group;
		snprintf(entry->tag_path, sizeof(entry->tag_path), "%s", req_path);
		entry->definition_index = root_handle;
		entry->part_count = 0; /* 0 = let Halo's native render_model render the exact gbxmodel with all nodes/regions/shaders! */
		entry->bounding_radius = (pkg_tags[0].raw_len >= 0x08u) ? *(float const *)(pkg_tags[0].tag_buf + 0x04u) : 1.5f;
		if (!(entry->bounding_radius > 0.1f && entry->bounding_radius < 100.0f))
			entry->bounding_radius = 1.5f;
	}

	if (out_actual_group && root_handle != NONE)
		*out_actual_group = pkg_tags[0].actual_group;

	if (raw_assets)
	{
		for (i = 0; i < raw_asset_count; i++)
			free(raw_assets[i]);
		free(raw_assets);
	}
	free(raw_asset_lens);
	free(pkg_tags);
	return root_handle;
}

void forge_runtime_postprocess_blam_tag(
	uint32_t group_tag,
	long runtime_handle,
	void *tag_buf,
	size_t buf_size)
{
	if (!tag_buf || runtime_handle == NONE)
		return;
	if (ocetags_is_shader_fourcc(group_tag) && buf_size >= 0x28u)
	{
		int16_t stype = 4;
		if (group_tag == 'senv') stype = 3;
		else if (group_tag == 'soso') stype = 4;
		else if (group_tag == 'sotr') stype = 5;
		else if (group_tag == 'schi' || group_tag == 'scex') stype = 6;
		else if (group_tag == 'swat') stype = 7;
		else if (group_tag == 'sgla') stype = 8;
		else if (group_tag == 'smet') stype = 9;
		else if (group_tag == 'spla') stype = 10;
		*(int16_t *)((uint8_t *)tag_buf + 0x24u) = stype;
	}
	else if (group_tag == 'bitm' && buf_size >= 0x6Cu)
	{
		struct bitmap_group *bgrp = (struct bitmap_group *)tag_buf;
		int bi;
		uint8_t const *px_base = (uint8_t const *)bgrp->pixel_data.address;
		size_t px_total = (bgrp->pixel_data.size > 0) ? (size_t)bgrp->pixel_data.size : 0u;
		for (bi = 0; bi < bgrp->bitmaps.count && bgrp->bitmaps.address; bi++)
		{
			struct bitmap_data *bmp = (struct bitmap_data *)((uint8_t *)bgrp->bitmaps.address + (size_t)bi * sizeof(struct bitmap_data));
			size_t rel = (size_t)(uint32_t)bmp->pixels_offset;
			uint8_t const *src_px = (px_base && rel < px_total) ? (px_base + rel) : NULL;
			size_t src_len = (src_px && bmp->pixels_size > 0 && rel + (size_t)bmp->pixels_size <= px_total)
				? (size_t)bmp->pixels_size : 0u;
			bmp->base_address = NULL;
			bmp->hardware_format = NULL;
			bmp->signature = 'bitm';
			bmp->flags &= (unsigned short)~(0x80u | 0x08u | 0x10u | 0x100u);
			if (bmp->width > 0 && (bmp->width & (bmp->width - 1)) == 0 &&
				bmp->height > 0 && (bmp->height & (bmp->height - 1)) == 0)
				bmp->flags |= 0x01u;
			if (bmp->format >= 14 && bmp->format <= 16)
				bmp->flags |= 0x02u;
			else
				bmp->flags &= (unsigned short)~0x02u;
			if (bmp->width > 0 && bmp->height > 0 && bmp->depth > 0 && src_px && src_len > 0)
			{
				long req_bytes;
				size_t alloc_bytes;
				void *pix_copy;
				D3DBaseTexture *tex;
				short max_mips = rasterizer_xbox_bitmap_get_max_mipmap_count(bmp);
				if (bmp->mipmap_count < 0) bmp->mipmap_count = 0;
				if (bmp->mipmap_count > max_mips) bmp->mipmap_count = max_mips;
				while (bmp->mipmap_count > 0 && (size_t)bitmap_get_pixel_data_size(bmp) > src_len)
					bmp->mipmap_count--;
				req_bytes = rasterizer_xbox_bitmap_get_pixel_data_size(bmp);
				if (req_bytes <= 0) continue;
				alloc_bytes = ((size_t)req_bytes > src_len) ? (size_t)req_bytes : src_len;
				pix_copy = forge_phys_alloc(alloc_bytes);
				if (!pix_copy) continue;
				tex = (D3DBaseTexture *)forge_session_calloc(sizeof(D3DBaseTexture));
				if (!tex) continue;
				memcpy(pix_copy, src_px, src_len);
				bmp->base_address = pix_copy;
				bmp->pixels_offset = 0;
				bmp->pixels_size = (long)alloc_bytes;
				bmp->tag_index = runtime_handle;
				bmp->cache_block_index = NONE;
				halo_custom_edition_texels_channels(bmp->base_address, 0);
				rasterizer_xbox_bitmap_rebuild_hardware_format(bmp);
				tex->Data = 0;
				tex->Lock = 0;
				tex->Common = D3DCOMMON_TYPE_TEXTURE | 1;
				tex->Format =
					(floor_log2(bmp->depth) << D3DFORMAT_PSIZE_SHIFT) |
					(floor_log2(bmp->height) << D3DFORMAT_VSIZE_SHIFT) |
					(floor_log2(bmp->width) << D3DFORMAT_USIZE_SHIFT) |
					(bitmap_format_to_d3d_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
					((bmp->type == 1 ? 3 : 2) << D3DFORMAT_DIMENSION_SHIFT) |
					((rasterizer_xbox_bitmap_get_max_mipmap_count(bmp) + 1) << D3DFORMAT_MIPMAP_SHIFT) |
					D3DFORMAT_BORDERSOURCE_COLOR | D3DFORMAT_DMACHANNEL_A;
				tex->Size = 0;
				IDirect3DBaseTexture8_Register(tex, bmp->base_address);
				forge_track_d3d_texture(tex);
				bmp->hardware_format = tex;
			}
		}
	}
	else if ((group_tag == 'mod2' || group_tag == 'mode') && buf_size >= 0xE8u)
	{
		uint8_t *mbuf = (uint8_t *)tag_buf;
		uint32_t pstride = (group_tag == 'mod2') ? 132u : 104u;
		int32_t gcnt = *(int32_t const *)(mbuf + 0xD0u), gi;
		uint8_t *gbase = *(uint8_t **)(mbuf + 0xD4u);
		if (gbase && gcnt > 0 && gcnt < 64)
		{
			for (gi = 0; gi < gcnt; gi++)
			{
				uint8_t *gptr = gbase + (size_t)gi * 48u;
				int32_t pcnt = *(int32_t const *)(gptr + 36u), pi;
				uint8_t *pbase = *(uint8_t **)(gptr + 40u);
				uint8_t *new_parts = (pbase && pcnt > 0 && pcnt < 128) ? (uint8_t *)calloc((size_t)pcnt, 104u) : NULL;
				if (!new_parts) continue;
				for (pi = 0; pi < pcnt; pi++)
				{
					uint8_t const *src_p = pbase + (size_t)pi * pstride;
					uint8_t *dst_p = new_parts + (size_t)pi * 104u;
					int32_t ucnt = *(int32_t const *)(src_p + 32u);
					uint8_t const *uv_raw = *(uint8_t const **)(src_p + 36u);
					int32_t tcnt = *(int32_t const *)(src_p + 56u);
					uint16_t const *t_raw = *(uint16_t const **)(src_p + 60u);
					memcpy(dst_p, src_p, 104u);
					memset(dst_p + 32u, 0, 36u);
					if (ucnt > 0 && uv_raw && tcnt > 0 && t_raw)
					{
						int32_t ic = tcnt * 3, ki;
						uint32_t comp_sz, idx_sz;
						void *hw_verts, *hw_tris;
						while (ic > 3 && t_raw[ic - 1] >= (uint16_t)ucnt)
							ic--;
						comp_sz = (uint32_t)ucnt * 32u;
						idx_sz = (uint32_t)(ic + 2) * 2u;
						hw_verts = forge_phys_alloc(comp_sz);
						hw_tris = forge_phys_alloc(idx_sz);
						if (hw_verts && hw_tris)
						{
							uint16_t *tris_u16 = (uint16_t *)hw_tris;
							rasterizer_geometry_compress_vertices(
								_rasterizer_vertex_type_model_uncompressed,
								ucnt, hw_verts, (long)comp_sz, (void *)uv_raw, (long)((uint32_t)ucnt * 68u));
							memcpy(hw_tris, t_raw, (size_t)ic * 2u);
							for (ki = 0; ki < ic; ki++)
								if (tris_u16[ki] >= (uint16_t)ucnt) tris_u16[ki] = 0u;
							tris_u16[ic] = 0xFFFFu;
							tris_u16[ic + 1] = 0xFFFFu;
							rasterizer_vertex_buffer_new((struct vertex_buffer *)(dst_p + 84u),
								_rasterizer_vertex_type_model_compressed, ucnt, hw_verts, (long)comp_sz);
							rasterizer_triangle_buffer_new((struct triangle_buffer *)(dst_p + 68u),
								_triangle_buffer_type_precompiled_strip, ic - 2, hw_tris);
							forge_track_vb((struct vertex_buffer *)(dst_p + 84u));
							forge_track_tb((struct triangle_buffer *)(dst_p + 68u));
						}
					}
				}
				*(uint8_t **)(gptr + 40u) = new_parts;
				forge_rt_track_alloc(new_parts);
			}
		}
		if (group_tag == 'mod2')
		{
			long existing_count = 0;
			struct forge_cache_file_tag_instance *instances =
				(struct forge_cache_file_tag_instance *)cache_files_tag_instances(&existing_count);
			uint32_t abs_idx = (uint32_t)runtime_handle & 0xFFFFu;
			if (instances && abs_idx < (uint32_t)existing_count)
				instances[abs_idx].group_tag = 'mode';
		}
		models_fix_transparent_part_links();
	}
	else if (group_tag == 'vehi' && buf_size >= 0x3F0u)
	{
		patch_vehicle_tag_for_player_driving(runtime_handle, "");
	}
}

static uint8_t *forge_read_and_decompress_ocetags_file(char const *path, size_t *out_len, int *out_was_compressed);

static void forge_scan_ocetags_folders_into_catalog(void)
{
#if FORGE_HOST_FILES
	static char const *const s_dirs[] = {
		"OpenForge/custom_tags",
		"OpenForge/ocetags",
		"custom_tags"
	};
	int d;
	for (d = 0; d < (int)(sizeof(s_dirs) / sizeof(s_dirs[0])); d++)
	{
		char pattern[512];
		WIN32_FIND_DATAA fd;
		HANDLE h;
		snprintf(pattern, sizeof(pattern), "%s/*.ocetags", s_dirs[d]);
		h = FindFirstFileA(pattern, &fd);
		if (h == INVALID_HANDLE_VALUE)
			continue;
		do
		{
			if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			{
				char full_path[512];
				size_t jlen = 0;
				int was_c = 0;
				uint8_t *jbuf;
				snprintf(full_path, sizeof(full_path), "%s/%s", s_dirs[d], fd.cFileName);
				jbuf = forge_read_and_decompress_ocetags_file(full_path, &jlen, &was_c);
				if (jbuf && jlen > 32u)
				{
					size_t t_pos = 0, t_end = 0;
					if (ocetags_json_find_key_range((char const *)jbuf, 0, jlen, "tags", &t_pos) &&
						ocetags_json_skip_value((char const *)jbuf, t_pos, jlen, &t_end))
					{
						size_t p = t_pos + 1;
						while (p < t_end && jbuf[p] != '{') p++;
						if (p < t_end && jbuf[p] == '{')
						{
							size_t obj_end = 0;
							if (ocetags_json_skip_value((char const *)jbuf, p, t_end, &obj_end))
							{
								char gstr[64] = "", pstr[256] = "";
								uint32_t fg;
								ocetags_json_get_str((char const *)jbuf, p, obj_end, "group", gstr, sizeof(gstr));
								ocetags_json_get_str((char const *)jbuf, p, obj_end, "path", pstr, sizeof(pstr));
								fg = ocetags_group_str_to_fourcc(gstr);
								if (fg != 0u && pstr[0] && openforge_blam_is_placeable_group(fg))
								{
									char lbl[128];
									char const *leaf = strrchr(pstr, '\\');
									leaf = leaf ? (leaf + 1) : pstr;
									snprintf(lbl, sizeof(lbl), "[c] %s", leaf);
									add_catalog_entry(
										fg,
										openforge_blam_category_for_group(fg),
										2,
										pstr,
										lbl);
								}
							}
						}
					}
				}
				free(jbuf);
			}
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
#endif
}

static void forge_make_safe_ocetags_stem(uint32_t grp, char const *tag_path, char *out_stem, size_t out_sz);
static uint8_t *forge_read_and_decompress_ocetags_file(char const *path, size_t *out_len, int *out_was_compressed);

static long load_native_ocetags_package_runtime(
	uint32_t req_group,
	char const *req_path,
	uint32_t *out_actual_group)
{
#if FORGE_HOST_FILES
	static char const *const s_ocetags_dirs[] = {
		"OpenForge/custom_tags",
		"OpenForge/cached_tags",
		"OpenForge/cosmetics/elites",
		"custom_tags",
		"OpenForge/ocetags",
		"OpenForge",
		"ocetags",
		"custom_maps",
		"maps",
		"mods"
	};
	char const *shared_root;
	char safe_stem[128];
	int d;

	if (!req_path || !req_path[0])
		return NONE;

	/* Fast O(1) direct lookup by <safe_stem>.ocetags first */
	forge_make_safe_ocetags_stem(req_group, req_path, safe_stem, sizeof(safe_stem));
	for (d = 0; d < (int)(sizeof(s_ocetags_dirs) / sizeof(s_ocetags_dirs[0])); d++)
	{
		char direct_path[512];
		size_t ulen = 0;
		int was_c = 0;
		uint8_t *ubuf;
		snprintf(direct_path, sizeof(direct_path), "%s/%s.ocetags", s_ocetags_dirs[d], safe_stem);
		ubuf = forge_read_and_decompress_ocetags_file(direct_path, &ulen, &was_c);
		if (ubuf && ulen > 32u)
		{
			long hdl = load_native_ocetags_package_from_json(
				(char const *)ubuf, ulen, req_group, req_path, out_actual_group);
			free(ubuf);
			if (hdl != NONE)
				return hdl;
		}
		else
		{
			free(ubuf);
		}
	}

	/* Check SharedForge directories (FaberOnline / FaberCE / OpenForge interop) */
	shared_root = openforge_shared_root();
	if (shared_root && shared_root[0] && _stricmp(shared_root, "OpenForge") != 0)
	{
		static char const *const s_shared_subdirs[] = {
			"cosmetics/elites",
			"custom_tags",
			"cached_tags"
		};
		int sd;
		for (sd = 0; sd < 3; sd++)
		{
			char direct_path[512];
			size_t ulen = 0;
			int was_c = 0;
			uint8_t *ubuf;
			snprintf(direct_path, sizeof(direct_path), "%s/%s/%s.ocetags", shared_root, s_shared_subdirs[sd], safe_stem);
			ubuf = forge_read_and_decompress_ocetags_file(direct_path, &ulen, &was_c);
			if (ubuf && ulen > 32u)
			{
				long hdl = load_native_ocetags_package_from_json(
					(char const *)ubuf, ulen, req_group, req_path, out_actual_group);
				free(ubuf);
				if (hdl != NONE)
					return hdl;
			}
			else
			{
				free(ubuf);
			}
		}
	}

	for (d = 0; d < (int)(sizeof(s_ocetags_dirs) / sizeof(s_ocetags_dirs[0])); d++)
	{
		char pattern[512];
		WIN32_FIND_DATAA fd;
		HANDLE h;
		snprintf(pattern, sizeof(pattern), "%s/*.ocetags", s_ocetags_dirs[d]);
		h = FindFirstFileA(pattern, &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				{
					char full_path[512];
					FILE *fp;
					snprintf(full_path, sizeof(full_path), "%s/%s", s_ocetags_dirs[d], fd.cFileName);
					fp = fopen(full_path, "rb");
					if (fp)
					{
						long fsz;
						fseek(fp, 0, SEEK_END);
						fsz = ftell(fp);
						fseek(fp, 0, SEEK_SET);
						if (fsz > 16 && fsz <= 128 * 1024 * 1024)
						{
							uint8_t magic_hdr[8];
							size_t mn = fread(magic_hdr, 1, 8, fp);
							fseek(fp, 0, SEEK_SET);
							if (mn == 8 && *(uint32_t const *)magic_hdr == 0x5A45434Fu)
							{
								uint32_t uncomp_sz = *(uint32_t const *)(magic_hdr + 4);
								if (uncomp_sz > 32u && uncomp_sz <= 256u * 1024u * 1024u)
								{
									uint8_t *comp_buf = (uint8_t *)malloc((size_t)fsz);
									char *json_buf = (char *)malloc((size_t)uncomp_sz + 1u);
									if (comp_buf && json_buf && fread(comp_buf, 1, (size_t)fsz, fp) == (size_t)fsz)
									{
										uLongf dst_len = (uLongf)uncomp_sz;
										if (uncompress((Bytef *)json_buf, &dst_len, (Bytef const *)(comp_buf + 8), (uLong)((size_t)fsz - 8u)) == Z_OK)
										{
											json_buf[dst_len] = 0;
											if (strstr(json_buf, "\"formatVersion\"") != NULL)
											{
												long hdl = load_native_ocetags_package_from_json(
													json_buf, (size_t)dst_len, req_group, req_path, out_actual_group);
												if (hdl != NONE)
												{
													free(comp_buf);
													free(json_buf);
													fclose(fp);
													FindClose(h);
													return hdl;
												}
											}
										}
									}
									free(comp_buf);
									free(json_buf);
								}
							}
							else if (fsz > 32)
							{
								/* Read a 2048-byte prefix first to quickly check if tags[0].path matches req_path */
								char hdr_peek[2049];
								size_t peek_n = fread(hdr_peek, 1, 2048, fp);
								hdr_peek[peek_n] = 0;
								if (strstr(hdr_peek, "\"formatVersion\"") != NULL)
								{
									char *json_buf;
									fseek(fp, 0, SEEK_SET);
									json_buf = (char *)malloc((size_t)fsz + 1u);
									if (json_buf)
									{
										if (fread(json_buf, 1, (size_t)fsz, fp) == (size_t)fsz)
										{
											long hdl;
											json_buf[fsz] = 0;
											hdl = load_native_ocetags_package_from_json(
												json_buf, (size_t)fsz, req_group, req_path, out_actual_group);
											if (hdl != NONE)
											{
												free(json_buf);
												fclose(fp);
												FindClose(h);
												return hdl;
											}
										}
										free(json_buf);
									}
								}
							}
						}
						fclose(fp);
					}
				}
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
	}
#else
	(void)req_group;
	(void)req_path;
	(void)out_actual_group;
#endif
	return NONE;
}

#define OCETAGS_COMPRESSED_MAGIC 0x5A45434Fu /* 'OCEZ' */

static uint8_t *forge_read_and_decompress_ocetags_file(char const *path, size_t *out_len, int *out_was_compressed)
{
	FILE *fp;
	size_t fsz;
	uint8_t *fbuf;

	if (out_len) *out_len = 0;
	if (out_was_compressed) *out_was_compressed = 0;
	if (!path || !path[0])
		return NULL;
	fp = fopen(path, "rb");
	if (!fp)
		return NULL;
	fseek(fp, 0, SEEK_END);
	fsz = (size_t)ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (fsz < 12u || fsz > 128u * 1024u * 1024u)
	{
		fclose(fp);
		return NULL;
	}
	fbuf = (uint8_t *)malloc(fsz + 1u);
	if (!fbuf)
	{
		fclose(fp);
		return NULL;
	}
	if (fread(fbuf, 1, fsz, fp) != fsz)
	{
		free(fbuf);
		fclose(fp);
		return NULL;
	}
	fclose(fp);
	fbuf[fsz] = 0;

	if (*(uint32_t const *)fbuf == OCETAGS_COMPRESSED_MAGIC)
	{
		uint32_t uncomp_sz = *(uint32_t const *)(fbuf + 4);
		uint8_t *ubuf;
		uLongf dst_len;
		if (out_was_compressed) *out_was_compressed = 1;
		if (uncomp_sz < 16u || uncomp_sz > 256u * 1024u * 1024u)
		{
			free(fbuf);
			return NULL;
		}
		ubuf = (uint8_t *)malloc((size_t)uncomp_sz + 1u);
		if (!ubuf)
		{
			free(fbuf);
			return NULL;
		}
		dst_len = (uLongf)uncomp_sz;
		if (uncompress((Bytef *)ubuf, &dst_len, (Bytef const *)(fbuf + 8), (uLong)(fsz - 8u)) != Z_OK)
		{
			free(ubuf);
			free(fbuf);
			return NULL;
		}
		free(fbuf);
		ubuf[dst_len] = 0;
		if (out_len) *out_len = (size_t)dst_len;
		return ubuf;
	}
	if (out_len) *out_len = fsz;
	return fbuf;
}

static int is_ce_v609_map_file(char const *path)
{
	FILE *f = fopen(path, "rb");
	uint32_t hdr[2];
	if (!f)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
	{
		fclose(f);
		return 0;
	}
	fclose(f);
	return (hdr[0] == 0x68656164u && hdr[1] == 609u) ? 1 : 0;
}

static int extract_embedded_forge_base_map_stem(char const *map_path, char *out_stem, size_t out_sz)
{
	FILE *f;
	uint8_t hdr[0x200];
	uint32_t state_off = 0, state_sz = 0, sig = 0;

	if (!map_path || !out_stem || out_sz == 0)
		return 0;
	out_stem[0] = 0;
	f = fopen(map_path, "rb");
	if (!f)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
	{
		fclose(f);
		return 0;
	}
	memcpy(&state_off, hdr + 0x1E4u, 4);
	memcpy(&state_sz, hdr + 0x1E8u, 4);
	memcpy(&sig, hdr + 0x1FCu, 4);
	if (sig == 0x464C4731u && state_off >= 0x800u && state_sz > 0 && state_sz < 4u * 1024u * 1024u)
	{
		uint32_t read_sz = (state_sz < 1024u) ? state_sz : 1024u;
		char buf[1025];
		if (fseek(f, (long)state_off, SEEK_SET) == 0 && fread(buf, 1, read_sz, f) == read_sz)
		{
			char const *p;
			buf[read_sz] = 0;
			p = strstr(buf, "Base Map: ");
			if (p)
			{
				size_t i = 0;
				p += 10;
				while (p[i] && p[i] != '\r' && p[i] != '\n' && i + 1 < out_sz)
				{
					out_stem[i] = p[i];
					i++;
				}
				out_stem[i] = 0;
			}
		}
	}
	fclose(f);
	return out_stem[0] ? 1 : 0;
}

static int map_file_has_equal_tag_count(char const *path_a, char const *path_b)
{
	FILE *fa;
	FILE *fb;
	unsigned char hdr_a[0x40];
	unsigned char hdr_b[0x40];
	unsigned char idx_a[0x28];
	unsigned char idx_b[0x28];
	unsigned long off_a, off_b;
	long cnt_a = -1, cnt_b = -2;

	fa = fopen(path_a, "rb");
	if (!fa)
		return 0;
	fb = fopen(path_b, "rb");
	if (!fb)
	{
		fclose(fa);
		return 0;
	}
	if (fread(hdr_a, 1, sizeof(hdr_a), fa) == sizeof(hdr_a) &&
		fread(hdr_b, 1, sizeof(hdr_b), fb) == sizeof(hdr_b))
	{
		off_a = *(unsigned long const *)(hdr_a + 0x10);
		off_b = *(unsigned long const *)(hdr_b + 0x10);
		if (fseek(fa, (long)off_a, SEEK_SET) == 0 &&
			fseek(fb, (long)off_b, SEEK_SET) == 0 &&
			fread(idx_a, 1, sizeof(idx_a), fa) == sizeof(idx_a) &&
			fread(idx_b, 1, sizeof(idx_b), fb) == sizeof(idx_b))
		{
			cnt_a = *(long const *)(idx_a + 0x0C);
			cnt_b = *(long const *)(idx_b + 0x0C);
		}
	}
	fclose(fa);
	fclose(fb);
	return (cnt_a > 0 && cnt_a == cnt_b) ? 1 : 0;
}

static int try_resolve_clean_ce_map_by_stem(char const *stem, char *out_path, size_t out_sz)
{
	char candidate[512];
	char h_xbox[128];
	char dummy_stem[64];
	if (!stem || !stem[0])
		return 0;

	snprintf(h_xbox, sizeof(h_xbox), "h:\\maps\\%s.map", stem);
	platform_translate_path(h_xbox, candidate, sizeof(candidate));
	if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
	{
		snprintf(out_path, out_sz, "%s", candidate);
		return 1;
	}

	snprintf(candidate, sizeof(candidate), "C:/Program Files (x86)/Microsoft Games/Halo Custom Edition/maps/%s.map", stem);
	if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
	{
		snprintf(out_path, out_sz, "%s", candidate);
		return 1;
	}

	snprintf(candidate, sizeof(candidate), "C:/Program Files/Microsoft Games/Halo Custom Edition/maps/%s.map", stem);
	if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
	{
		snprintf(out_path, out_sz, "%s", candidate);
		return 1;
	}

	{
		char d_cand[256];
		snprintf(d_cand, sizeof(d_cand), "d:\\custom_maps\\%s.map", stem);
		platform_translate_path(d_cand, candidate, sizeof(candidate));
		if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
		{
			snprintf(out_path, out_sz, "%s", candidate);
			return 1;
		}
		snprintf(d_cand, sizeof(d_cand), "d:\\maps\\%s.map", stem);
		platform_translate_path(d_cand, candidate, sizeof(candidate));
		if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
		{
			snprintf(out_path, out_sz, "%s", candidate);
			return 1;
		}
	}

	snprintf(candidate, sizeof(candidate), "custom_maps/%s.map", stem);
	if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
	{
		snprintf(out_path, out_sz, "%s", candidate);
		return 1;
	}

	snprintf(candidate, sizeof(candidate), "maps/%s.map", stem);
	if (is_ce_v609_map_file(candidate) && !extract_embedded_forge_base_map_stem(candidate, dummy_stem, sizeof(dummy_stem)))
	{
		snprintf(out_path, out_sz, "%s", candidate);
		return 1;
	}

	return 0;
}

static void resolve_current_base_map_path(char *out_path, size_t out_sz);
void openforge_resolve_current_base_map_path(char *out_path, size_t out_sz)
{
	if (out_path && out_sz > 0)
		out_path[0] = '\0';
	resolve_current_base_map_path(out_path, out_sz);
}

static void resolve_current_base_map_path(char *out_path, size_t out_sz)
{
	char const *mcc_lvl = mcc_cache_level_name();
	char const *ce_loaded = custom_edition_cache_loaded_path();
	char const *map_leaf;
	char base_stem[64];
	char clean_candidate[512];
	FILE *f;

	if (mcc_lvl && mcc_lvl[0])
	{
		char mcc_path[256];
		char host_path[512];
		if (mcc_package_map_path(mcc_lvl, mcc_path))
		{
			platform_translate_path(mcc_path, host_path, sizeof(host_path));
			if ((f = fopen(host_path, "rb")) != NULL)
			{
				fclose(f);
				snprintf(out_path, out_sz, "%s", host_path);
				return;
			}
			snprintf(out_path, out_sz, "%s", mcc_path);
			return;
		}
		out_path[0] = '\0';
		return;
	}

	if (ce_loaded && ce_loaded[0])
	{
		char host_ce[512];
		char const *rel_ce = ce_loaded;
		platform_translate_path(ce_loaded, host_ce, sizeof(host_ce));
		if (is_ce_v609_map_file(host_ce))
		{
			if (extract_embedded_forge_base_map_stem(host_ce, base_stem, sizeof(base_stem)) &&
				_stricmp(base_stem, host_ce) != 0 &&
				try_resolve_clean_ce_map_by_stem(base_stem, clean_candidate, sizeof(clean_candidate)) &&
				map_file_has_equal_tag_count(host_ce, clean_candidate))
			{
				snprintf(out_path, out_sz, "%s", clean_candidate);
				return;
			}
			snprintf(out_path, out_sz, "%s", host_ce);
			return;
		}
		if ((rel_ce[0] == 'd' || rel_ce[0] == 'D') && rel_ce[1] == ':' && (rel_ce[2] == '\\' || rel_ce[2] == '/'))
			rel_ce += 3;
		if (is_ce_v609_map_file(rel_ce))
		{
			if (extract_embedded_forge_base_map_stem(rel_ce, base_stem, sizeof(base_stem)) &&
				_stricmp(base_stem, rel_ce) != 0 &&
				try_resolve_clean_ce_map_by_stem(base_stem, clean_candidate, sizeof(clean_candidate)) &&
				map_file_has_equal_tag_count(rel_ce, clean_candidate))
			{
				snprintf(out_path, out_sz, "%s", clean_candidate);
				return;
			}
			snprintf(out_path, out_sz, "%s", rel_ce);
			return;
		}
	}

	map_leaf = forge_get_active_map_name();
	if (map_leaf && map_leaf[0])
	{
		char const *slash = strrchr(map_leaf, '\\');
		char const *slash2 = strrchr(map_leaf, '/');
		char candidate[512];
		if (slash2 && (!slash || slash2 > slash))
			slash = slash2;
		if (slash)
			map_leaf = slash + 1;

		{
			char d_cand[256];
			snprintf(d_cand, sizeof(d_cand), "d:\\maps\\%s.map", map_leaf);
			platform_translate_path(d_cand, candidate, sizeof(candidate));
			if ((f = fopen(candidate, "rb")) != NULL)
			{
				fclose(f);
				snprintf(out_path, out_sz, "%s", candidate);
				return;
			}
		}
		snprintf(candidate, sizeof(candidate), "maps/%s.map", map_leaf);
		if ((f = fopen(candidate, "rb")) != NULL)
		{
			fclose(f);
			snprintf(out_path, out_sz, "%s", candidate);
			return;
		}
		snprintf(candidate, sizeof(candidate), "custom_maps/%s.map", map_leaf);
		if (is_ce_v609_map_file(candidate))
		{
			if (extract_embedded_forge_base_map_stem(candidate, base_stem, sizeof(base_stem)) &&
				_stricmp(base_stem, map_leaf) != 0 &&
				try_resolve_clean_ce_map_by_stem(base_stem, clean_candidate, sizeof(clean_candidate)) &&
				map_file_has_equal_tag_count(candidate, clean_candidate))
			{
				snprintf(out_path, out_sz, "%s", clean_candidate);
				return;
			}
			snprintf(out_path, out_sz, "%s", candidate);
			return;
		}
		if (try_resolve_clean_ce_map_by_stem(map_leaf, out_path, out_sz))
			return;

		if ((f = fopen(candidate, "rb")) != NULL)
		{
			fclose(f);
			snprintf(out_path, out_sz, "%s", candidate);
			return;
		}
	}

	if (try_resolve_clean_ce_map_by_stem("bloodgulch", out_path, out_sz))
		return;
	{
		char bg_host[512];
		platform_translate_path("d:\\maps\\bloodgulch.map", bg_host, sizeof(bg_host));
		if ((f = fopen(bg_host, "rb")) != NULL)
		{
			fclose(f);
			snprintf(out_path, out_sz, "%s", bg_host);
			return;
		}
	}
	if ((f = fopen("maps/bloodgulch.map", "rb")) != NULL)
	{
		fclose(f);
		snprintf(out_path, out_sz, "maps/bloodgulch.map");
		return;
	}
	snprintf(out_path, out_sz, "maps/bloodgulch.map");
}

	/* (an MCC map made on one of MCC's own levels: saved as an MCC map in
	mcc_maps\<name>\<name>.map paired with <name>.ofproj via mcc_package_forge_base) */
static int forge_ui_save_mcc(char const *name, int was_already_saved)
{
	char const *base_level = mcc_cache_level_name();
	char clean_name[27];
	char level[64];
	char base_path[128];
	char out_path[128];
	char base_host[512];
	char proj_host[512];
	char *dot;
	FILE *existing;
	int is_new_map;
	int export_ok;

	/* mcc_maps\<name>\<name> must stay <= 63 chars for mcc_package_name() (9 + 2*26 + 1 = 62) */
	snprintf(clean_name, sizeof(clean_name), "%s", name);
	snprintf(level, sizeof(level), "%s%s\\%s", MCC_MAPS_LEVEL_PREFIX, clean_name, clean_name);
	if (!base_level || !mcc_package_map_path(base_level, base_path) || !mcc_package_map_path(level, out_path))
	{
		forge_set_status("ERROR: '%s' can't name an MCC map", clean_name);
		return 0;
	}
	existing = fopen(out_path, "rb");
	is_new_map = existing == NULL;
	if (existing)
		fclose(existing);

	forge_ai_saved_tags_collect();
	openforge_mission_get_mut()->test_start_channel = -1;
	openforge_packs_register_placed_variants(&g_forge.edit_state);
	export_ok = forge_export_mcc_scenario_map(base_path, base_level, &g_forge.edit_state, clean_name, out_path);
	if (!export_ok)
	{
		forge_set_status("ERROR: Failed to export mcc_maps/%s/%s.map", clean_name, clean_name);
		return 0;
	}
	platform_translate_path(base_path, base_host, (unsigned long)sizeof(base_host));
	platform_translate_path(out_path, proj_host, (unsigned long)sizeof(proj_host));
	dot = strrchr(proj_host, '.');
	if (dot)
		snprintf(dot, sizeof(proj_host) - (size_t)(dot - proj_host), ".ofproj");
	openforge_baker_write_ofproj_path(proj_host, base_host, clean_name, &g_forge.edit_state);
	openforge_tag_gc_invalidate_live_cache();
	(void)is_new_map;
	platform_log("Forge: saved %s on the MCC map %s with %d campaign tags for its AI, %d AI spawns", level, base_level,
		(int)g_forge.edit_state.ai_actor_count, (int)g_forge.edit_state.ai_spawn_count);
	mcc_maps_rescan();
	snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", clean_name);
	g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
	g_forge.has_saved_map_once = 1;
	openforge_autosave_unlock_clean();
	openforge_faberlive_record_event("map_saved", clean_name, (int)g_forge.edit_state.placed_object_count);
	if (was_already_saved)
	{
		forge_set_status("Updated saved map 'mcc_maps/%s/%s.map' (%d placed, %d default edits)!", clean_name,
			clean_name, (int)g_forge.edit_state.placed_object_count, (int)g_forge.edit_state.default_edit_count);
	}
	else
		forge_set_status("Initial save complete: 'mcc_maps/%s/%s.map'", clean_name, clean_name);
	return 1;
}

int forge_ui_save_copy_as(char const *new_map_name)
{
	char base_map_path[512];
	char clean_name[64];
	int was_already_saved = g_forge.has_saved_map_once;
	int is_new_map = 0;
	int ok;

	if (!new_map_name || !new_map_name[0])
	{
		char const *cur = forge_get_active_map_name();
		char const *slash = cur ? strrchr(cur, '\\') : NULL;
		char const *slash2 = cur ? strrchr(cur, '/') : NULL;
		if (slash2 && (!slash || slash2 > slash))
			slash = slash2;
		snprintf(clean_name, sizeof(clean_name), "%s_forge", slash ? (slash + 1) : ((cur && cur[0]) ? cur : "bloodgulch"));
	}
	else
	{
		snprintf(clean_name, sizeof(clean_name), "%s", new_map_name);
	}

	if (mcc_cache_level_name())
		return forge_ui_save_mcc(clean_name, was_already_saved);

	resolve_current_base_map_path(base_map_path, sizeof(base_map_path));

#if FORGE_HOST_FILES
	CreateDirectoryA("d:\\custom_maps", NULL);
	CreateDirectoryA("custom_maps", NULL);
#endif

	/* (a name no map had: a map made, for the player card's CREATOR PROFILE) */
	{
		char existing_path[512];
		FILE *existing;

		snprintf(existing_path, sizeof(existing_path), "custom_maps/%s.map", clean_name);
		existing = (FILE *)forge_host_fopen(existing_path, "rb");
		is_new_map = existing == NULL;
		if (existing)
			fclose(existing);
	}

	forge_ai_saved_tags_collect();
	ok = forge_export_scenario_map(
		base_map_path,
		&g_forge.edit_state,
		clean_name);

	if (ok)
	{
		extern void custom_edition_maps_look_again(void);
		(void)is_new_map;
		platform_log("Forge: saved %s with %d campaign tags for its AI, %d AI spawns", clean_name,
			(int)g_forge.edit_state.ai_actor_count, (int)g_forge.edit_state.ai_spawn_count);
		custom_edition_maps_look_again();
		snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", clean_name);
		g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
		g_forge.has_saved_map_once = 1;
		openforge_autosave_unlock_clean();
		openforge_faberlive_record_event("map_saved", clean_name, (int)g_forge.edit_state.placed_object_count);

		if (was_already_saved)
		{
			forge_set_status("Updated saved map 'custom_maps/%s.map' (%d placed, %d default edits)!",
				clean_name,
				(int)g_forge.edit_state.placed_object_count,
				(int)g_forge.edit_state.default_edit_count);
		}
		else
		{
			forge_set_status("Initial save complete: 'custom_maps/%s.map'",
				clean_name);
		}
		return 1;
	}
	{
		extern char const *openforge_baker_last_error(void);
		char const *berr = openforge_baker_last_error();
		platform_log("Forge: save error exporting custom_maps/%s.map: %s", clean_name, (berr && berr[0]) ? berr : "unknown");
		forge_set_status("ERROR: %s", (berr && berr[0]) ? berr : "Failed to export map");
	}
	return 0;
}

void forge_trigger_save_map_action(void)
{
	/* If an initial save has already been done in this session (or loaded from Edit Maps), quick-update immediately! */
	if (g_forge.has_saved_map_once && g_forge.save_map_name[0])
	{
		g_forge.active_modal = _forge_modal_none;
		forge_ui_save_copy_as(g_forge.save_map_name);
		return;
	}

	/* Otherwise, open the initial save prompt so the user can name their custom map */
	if (!g_forge.save_map_name[0])
	{
		char const *cur = forge_get_active_map_name();
		char const *slash = cur ? strrchr(cur, '\\') : NULL;
		char const *raw;
		if (!slash && cur)
			slash = strrchr(cur, '/');
		raw = slash ? (slash + 1) : ((cur && cur[0]) ? cur : "custom");
		if (mcc_cache_level_name() != NULL)
			snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%.20s_forge", raw);
		else
			snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s_forge", raw);
		g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
	}
	g_forge.active_modal = _forge_modal_save_copy_as;
}

extern int halo_server_mode(void);
static char s_pending_sidecar_leaf[128] = "";
static char s_active_sidecar_base_map[256] = "";

struct forge_str_buf
{
	char *data;
	size_t len;
	size_t cap;
	int failed;
};

static void forge_sbuf_appendf(struct forge_str_buf *sb, char const *fmt, ...)
{
	char stack_buf[1024];
	va_list ap;
	int n;

	if (!sb || sb->failed)
		return;
	va_start(ap, fmt);
	n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= sizeof(stack_buf))
	{
		sb->failed = 1;
		return;
	}
	if (sb->len + (size_t)n + 1u > sb->cap)
	{
		size_t new_cap = sb->cap ? sb->cap * 2u : 8192u;
		char *nb;
		while (new_cap < sb->len + (size_t)n + 1u)
			new_cap *= 2u;
		nb = (char *)realloc(sb->data, new_cap);
		if (!nb)
		{
			sb->failed = 1;
			return;
		}
		sb->data = nb;
		sb->cap = new_cap;
	}
	memcpy(sb->data + sb->len, stack_buf, (size_t)n);
	sb->len += (size_t)n;
	sb->data[sb->len] = '\0';
}

static int forge_is_finite_float(float v)
{
	uint32_t bits = 0;
	memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7F800000u) != 0x7F800000u;
}

static int forge_valid_coord(float v)
{
	return forge_is_finite_float(v) && v >= -50000.0f && v <= 50000.0f;
}

static int forge_valid_angle(float v)
{
	return forge_is_finite_float(v);
}

static int forge_clamp_int(int v, int lo, int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static uint32_t forge_crc32_skip_cr(void const *data, size_t len)
{
	unsigned char const *bytes = (unsigned char const *)data;
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;

	if (!bytes || len == 0)
		return 0u;
	for (i = 0; i < len; i++)
	{
		unsigned char ch = bytes[i];
		int bit;
		if (ch == '\r')
			continue;
		crc ^= (uint32_t)ch;
		for (bit = 0; bit < 8; bit++)
		{
			if (crc & 1u)
				crc = (crc >> 1) ^ 0xEDB88320u;
			else
				crc >>= 1;
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

#ifdef _WIN32
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#ifndef MOVEFILE_WRITE_THROUGH
#define MOVEFILE_WRITE_THROUGH 0x00000008u
#endif
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
#endif

static int forge_host_move_replace_atomic(char const *src_path, char const *dst_path, int write_through)
{
#ifdef _WIN32
	DWORD flags = MOVEFILE_REPLACE_EXISTING | (write_through ? MOVEFILE_WRITE_THROUGH : 0u);
	return MoveFileExA(src_path, dst_path, flags) != 0 ? 0 : -1;
#else
	(void)write_through;
	return rename(src_path, dst_path);
#endif
}

static void forge_resolve_atomic_host_path(char const *path, char *out, size_t out_size)
{
	char norm[512];
	char d_xbox[512];
	size_t i;

	if (!path || !out || out_size == 0)
		return;
	for (i = 0; path[i] && i + 1 < sizeof(norm); i++)
		norm[i] = (path[i] == '\\') ? '/' : path[i];
	norm[i] = '\0';

	if ((norm[0] == 'd' || norm[0] == 'D' ||
		 norm[0] == 'h' || norm[0] == 'H' ||
		 norm[0] == 'z' || norm[0] == 'Z' ||
		 norm[0] == 't' || norm[0] == 'T' ||
		 norm[0] == 'u' || norm[0] == 'U') &&
		norm[1] == ':' && norm[2] == '/')
	{
		platform_translate_path(path, out, (unsigned long)out_size);
		return;
	}
	if (norm[0] == '/' ||
		(((norm[0] >= 'A' && norm[0] <= 'Z') || (norm[0] >= 'a' && norm[0] <= 'z')) && norm[1] == ':'))
	{
		snprintf(out, out_size, "%s", norm);
		return;
	}
	snprintf(d_xbox, sizeof(d_xbox), "d:\\%s", norm);
	platform_translate_path(d_xbox, out, (unsigned long)out_size);
}

static int forge_atomic_write_txt_with_prev(
	char const *txt_path,
	char const *header,
	size_t header_len,
	char const *body,
	size_t body_len)
{
	char host_txt[520];
	char tmp_path[528];
	char prev_path[528];
	FILE *f;
	size_t w1, w2;
	int has_existing = 0;

	if (!txt_path || !txt_path[0] || !header || !body)
		return 0;
	forge_resolve_atomic_host_path(txt_path, host_txt, sizeof(host_txt));
	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", host_txt);
	snprintf(prev_path, sizeof(prev_path), "%s.prev", host_txt);

	f = fopen(tmp_path, "wb");
	if (!f)
		return 0;
	w1 = fwrite(header, 1, header_len, f);
	w2 = fwrite(body, 1, body_len, f);
	if (w1 != header_len || w2 != body_len || ferror(f) || fflush(f) != 0)
	{
		fclose(f);
		remove(tmp_path);
		return 0;
	}
	if (fclose(f) != 0)
	{
		remove(tmp_path);
		return 0;
	}

	f = fopen(host_txt, "rb");
	if (f)
	{
		has_existing = 1;
		fclose(f);
	}
	if (has_existing)
	{
		if (forge_host_move_replace_atomic(host_txt, prev_path, 0) != 0)
		{
			remove(tmp_path);
			return 0;
		}
	}
	if (forge_host_move_replace_atomic(tmp_path, host_txt, 1) != 0)
	{
		if (has_existing)
			(void)forge_host_move_replace_atomic(prev_path, host_txt, 0);
		remove(tmp_path);
		return 0;
	}
	return 1;
}

void forge_set_pending_sidecar_leaf(char const *leaf)
{
	if (!leaf || !leaf[0] || !forge_validate_map_leaf(leaf))
	{
		s_pending_sidecar_leaf[0] = '\0';
		s_active_sidecar_base_map[0] = '\0';
		return;
	}
	snprintf(s_pending_sidecar_leaf, sizeof(s_pending_sidecar_leaf), "%s", leaf);
	s_active_sidecar_base_map[0] = '\0';
}

char const *forge_get_pending_sidecar_leaf(void)
{
	return s_pending_sidecar_leaf;
}

struct forge_prespawn_delete_rec
{
	int16_t scenario_category;
	int16_t scenario_block_index;
	float orig_x;
	float orig_y;
	float orig_z;
	char tag_path[FORGE_TAG_PATH_MAX];
};

static int s_prespawn_active = 0;
static int s_prespawn_clear_stock = 0;
static struct forge_prespawn_delete_rec s_prespawn_deletes[FORGE_MAX_DEFAULT_OBJECT_EDITS];
static int s_prespawn_delete_count = 0;

static char *forge_read_sidecar_file_buf(char const *leaf, char const *suffix, size_t *out_sz)
{
	char d_txt[180], txt_path[512];
	FILE *f;
	long sz;
	char *buf;
	size_t rd;

	if (!forge_validate_map_leaf(leaf))
		return NULL;
	snprintf(d_txt, sizeof(d_txt), "d:\\custom_maps\\%s%s", leaf, suffix);
	txt_path[0] = '\0';
	platform_translate_path(d_txt, txt_path, sizeof(txt_path));
	f = txt_path[0] ? fopen(txt_path, "rb") : NULL;
	if (!f)
	{
		snprintf(txt_path, sizeof(txt_path), "custom_maps/%s%s", leaf, suffix);
		f = fopen(txt_path, "rb");
	}
	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0)
	{
		fclose(f);
		return NULL;
	}
	sz = ftell(f);
	if (sz <= 0 || sz >= 4 * 1024 * 1024)
	{
		fclose(f);
		return NULL;
	}
	fseek(f, 0, SEEK_SET);
	buf = (char *)malloc((size_t)sz + 1u);
	if (!buf)
	{
		fclose(f);
		return NULL;
	}
	rd = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	buf[rd] = '\0';
	if (out_sz)
		*out_sz = rd;
	return buf;
}

static char *forge_load_verified_sidecar_with_fallback(
	char const *leaf,
	size_t *out_sz,
	int *out_used_prev)
{
	size_t sz = 0;
	char *buf;

	if (out_sz)
		*out_sz = 0;
	if (out_used_prev)
		*out_used_prev = 0;
	if (!forge_validate_map_leaf(leaf))
		return NULL;

	buf = forge_read_sidecar_file_buf(leaf, ".txt", &sz);
	if (buf)
	{
		if (strstr(buf, "[ForgeState]") != NULL && forge_sidecar_verify_checksum(buf, sz))
		{
			if (out_sz)
				*out_sz = sz;
			return buf;
		}
		free(buf);

		buf = forge_read_sidecar_file_buf(leaf, ".txt.prev", &sz);
		if (buf)
		{
			if (strstr(buf, "[ForgeState]") != NULL && forge_sidecar_verify_checksum(buf, sz))
			{
				if (out_sz)
					*out_sz = sz;
				if (out_used_prev)
					*out_used_prev = 1;
				return buf;
			}
			free(buf);
		}
		return NULL;
	}
	return NULL;
}

static void forge_prespawn_parse_buffer(char const *text_buf)
{
	static struct
	{
		int deleted;
		int16_t scen_cat;
		int16_t scen_bidx;
		float ox, oy, oz;
		char tag_path[FORGE_TAG_PATH_MAX];
	} s_recs[FORGE_MAX_DEFAULT_OBJECT_EDITS];
	int rec_cnt = 0;
	int clear_stock = 0;
	int in_forge_state = 0;
	char const *cur = text_buf;
	char line[1024];
	int i;

	if (!text_buf)
		return;
	while (*cur)
	{
		size_t len = 0;
		while (cur[len] && cur[len] != '\r' && cur[len] != '\n')
			len++;
		if (len >= sizeof(line))
			len = sizeof(line) - 1u;
		memcpy(line, cur, len);
		line[len] = '\0';
		cur += len;
		while (*cur == '\r' || *cur == '\n')
			cur++;

		if (_strnicmp(line, "Base Map:", 9) == 0 && s_active_sidecar_base_map[0] == '\0')
		{
			char const *bm = line + 9;
			while (*bm == ' ' || *bm == '\t')
				bm++;
			snprintf(s_active_sidecar_base_map, sizeof(s_active_sidecar_base_map), "%s", bm);
		}
		else if (strcmp(line, "[ForgeState]") == 0)
		{
			in_forge_state = 1;
		}
		else if (strcmp(line, "ClearStockObjects=1") == 0)
		{
			clear_stock = 1;
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_EDIT|", 13) == 0)
		{
			unsigned int grp = 0;
			int deleted = 0;
			float ox = 0.0f, oy = 0.0f, oz = 0.0f;
			float nx = 0.0f, ny = 0.0f, nz = 0.0f;
			float nyaw = 0.0f, npitch = 0.0f, nroll = 0.0f;
			char tpath[FORGE_TAG_PATH_MAX];
			tpath[0] = '\0';
			if (rec_cnt < FORGE_MAX_DEFAULT_OBJECT_EDITS &&
				sscanf(line + 13, "%u|%d|%f|%f|%f|%f|%f|%f|%f|%f|%f|%255[^\r\n]",
					&grp, &deleted, &ox, &oy, &oz, &nx, &ny, &nz, &nyaw, &npitch, &nroll, tpath) == 12 &&
				forge_valid_coord(ox) && forge_valid_coord(oy) && forge_valid_coord(oz) &&
				forge_valid_coord(nx) && forge_valid_coord(ny) && forge_valid_coord(nz) &&
				forge_valid_angle(nyaw) && forge_valid_angle(npitch) && forge_valid_angle(nroll))
			{
				s_recs[rec_cnt].deleted = deleted ? 1 : 0;
				s_recs[rec_cnt].scen_cat = FORGE_SCEN_CAT_NONE;
				s_recs[rec_cnt].scen_bidx = -1;
				s_recs[rec_cnt].ox = ox;
				s_recs[rec_cnt].oy = oy;
				s_recs[rec_cnt].oz = oz;
				snprintf(s_recs[rec_cnt].tag_path, sizeof(s_recs[rec_cnt].tag_path), "%s", tpath);
				rec_cnt++;
			}
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_INDEX|", 14) == 0)
		{
			int didx = -1, cat = -1, bidx = -1;
			if (sscanf(line + 14, "%d|%d|%d", &didx, &cat, &bidx) == 3 &&
				didx >= 0 && didx < rec_cnt &&
				cat >= 0 && cat <= FORGE_SCEN_CAT_LIGHT_FIXTURE &&
				bidx >= 0 && bidx < 4096)
			{
				s_recs[didx].scen_cat = (int16_t)cat;
				s_recs[didx].scen_bidx = (int16_t)bidx;
			}
		}
	}

	s_prespawn_active = 1;
	s_prespawn_clear_stock = clear_stock;
	s_prespawn_delete_count = 0;
	for (i = 0; i < rec_cnt && s_prespawn_delete_count < FORGE_MAX_DEFAULT_OBJECT_EDITS; i++)
	{
		if (!s_recs[i].deleted)
			continue;
		s_prespawn_deletes[s_prespawn_delete_count].scenario_category = s_recs[i].scen_cat;
		s_prespawn_deletes[s_prespawn_delete_count].scenario_block_index = s_recs[i].scen_bidx;
		s_prespawn_deletes[s_prespawn_delete_count].orig_x = s_recs[i].ox;
		s_prespawn_deletes[s_prespawn_delete_count].orig_y = s_recs[i].oy;
		s_prespawn_deletes[s_prespawn_delete_count].orig_z = s_recs[i].oz;
		snprintf(s_prespawn_deletes[s_prespawn_delete_count].tag_path,
			sizeof(s_prespawn_deletes[s_prespawn_delete_count].tag_path),
			"%s", s_recs[i].tag_path);
		s_prespawn_delete_count++;
	}
}

void forge_prespawn_load_for_map(char const *map_name)
{
	char const *slash;
	char leaf[64];
	int has_pending;
	size_t sz = 0;
	int used_prev = 0;
	char *buf;

	s_prespawn_active = 0;
	s_prespawn_clear_stock = 0;
	s_prespawn_delete_count = 0;
	if (!map_name || !map_name[0] || game_connection() == _game_connection_network_client)
		return;

	slash = strrchr(map_name, '\\');
	if (!slash)
		slash = strrchr(map_name, '/');
	if (_stricmp(slash ? (slash + 1) : map_name, "ui") == 0)
		return;

	has_pending = (s_pending_sidecar_leaf[0] != '\0');
	if (!has_pending && !halo_server_mode())
		return;

	snprintf(leaf, sizeof(leaf), "%s", has_pending ? s_pending_sidecar_leaf : (slash ? (slash + 1) : map_name));
	if (!forge_validate_map_leaf(leaf))
		return;

	buf = forge_load_verified_sidecar_with_fallback(leaf, &sz, &used_prev);
	(void)used_prev;
	if (!buf)
		return;
	forge_prespawn_parse_buffer(buf);
	free(buf);
}

int forge_runtime_owns_sidecar(void)
{
	return (g_forge_session_enabled || forge_is_multiplayer_session() || halo_server_mode() ||
		s_pending_sidecar_leaf[0] != '\0' || s_prespawn_active) ? 1 : 0;
}

int forge_runtime_uses_team_starts(void)
{
	if (!forge_runtime_owns_sidecar())
		return 0;
	return (g_forge.edit_state.player_spawn_count > 0 || s_prespawn_active) ? 1 : 0;
}

int forge_should_skip_scenario_object(
	struct scenario_object_datum const *scenario_object,
	struct tag_block const *palette)
{
	static struct
	{
		short object_type;
		int16_t scen_cat;
	} const cat_map[5] = {
		{ _object_type_scenery, FORGE_SCEN_CAT_SCENERY },
		{ _object_type_vehicle, FORGE_SCEN_CAT_VEHICLE },
		{ _object_type_machine, FORGE_SCEN_CAT_MACHINE },
		{ _object_type_control, FORGE_SCEN_CAT_CONTROL },
		{ _object_type_light_fixture, FORGE_SCEN_CAT_LIGHT_FIXTURE }
	};
	struct scenario *scen;
	int16_t scen_cat = FORGE_SCEN_CAT_NONE;
	int16_t block_idx = -1;
	long def_idx = NONE;
	char const *tag_path = NULL;
	int m_i;
	int i;

	if (!forge_runtime_owns_sidecar() || !s_prespawn_active || !scenario_object || !palette)
		return 0;
	scen = global_scenario_try_and_get();
	if (!scen)
		return 0;

	for (m_i = 0; m_i < 5; m_i++)
	{
		long elem_size = 0;
		struct tag_block *datums = scenario_get_object_type_scenario_datums(scen, cat_map[m_i].object_type, &elem_size);
		struct tag_block *scen_pal = scenario_get_object_type_scenario_palette(scen, cat_map[m_i].object_type);
		if (scen_pal == palette && datums && datums->address && elem_size > 0)
		{
			uintptr_t base = (uintptr_t)datums->address;
			uintptr_t ptr = (uintptr_t)scenario_object;
			if (ptr >= base)
			{
				uintptr_t off = ptr - base;
				uintptr_t idx = off / (uintptr_t)elem_size;
				if ((off % (uintptr_t)elem_size) == 0 && idx < (uintptr_t)datums->count)
				{
					scen_cat = cat_map[m_i].scen_cat;
					block_idx = (int16_t)idx;
				}
			}
			break;
		}
	}

	if (scen_cat == FORGE_SCEN_CAT_NONE || block_idx < 0)
		return 0;
	if (s_prespawn_clear_stock)
		return 1;

	if (VALID_INDEX(scenario_object->palette_entry_index, palette->count))
	{
		def_idx = TAG_BLOCK_GET_ELEMENT(
			palette, scenario_object->palette_entry_index, struct scenario_object_palette_entry)->reference.index;
		if (def_idx != NONE)
			tag_path = tag_get_name(def_idx);
	}

	for (i = 0; i < s_prespawn_delete_count; i++)
	{
		struct forge_prespawn_delete_rec const *d = &s_prespawn_deletes[i];
		if (d->scenario_category >= 0 && d->scenario_block_index >= 0)
		{
			if (d->scenario_category == scen_cat && d->scenario_block_index == block_idx)
				return 1;
		}
		else
		{
			float dx = scenario_object->position.x - d->orig_x;
			float dy = scenario_object->position.y - d->orig_y;
			float dz = scenario_object->position.z - d->orig_z;
			if (tag_path && d->tag_path[0] && _stricmp(tag_path, d->tag_path) != 0)
				continue;
			if (dx * dx + dy * dy <= 36.0f && (float)fabs((double)dz) <= 12.0f)
				return 1;
		}
	}
	return 0;
}

int forge_prespawn_should_skip_netgame_equipment_index(long equipment_block_index)
{
	struct scenario *scen;
	real_point3d const *pos = NULL;
	int i;

	if (!forge_runtime_owns_sidecar() || !s_prespawn_active)
		return 0;
	if (s_prespawn_clear_stock)
		return 1;
	scen = global_scenario_try_and_get();
	if (scen && equipment_block_index >= 0 && equipment_block_index < scen->netgame_equipment.count)
	{
		struct scenario_netgame_equipment const *eq = TAG_BLOCK_GET_ELEMENT(
			&scen->netgame_equipment, equipment_block_index, struct scenario_netgame_equipment);
		pos = &eq->position;
	}
	for (i = 0; i < s_prespawn_delete_count; i++)
	{
		struct forge_prespawn_delete_rec const *d = &s_prespawn_deletes[i];
		if (d->scenario_category == FORGE_SCEN_CAT_NETGAME_EQUIPMENT && d->scenario_block_index >= 0)
		{
			if ((long)d->scenario_block_index == equipment_block_index)
				return 1;
		}
		else if (pos && d->scenario_category == FORGE_SCEN_CAT_NONE)
		{
			float dx = pos->x - d->orig_x;
			float dy = pos->y - d->orig_y;
			float dz = pos->z - d->orig_z;
			if (dx * dx + dy * dy < 2.25f && dz * dz < 4.0f)
				return 1;
		}
	}
	return 0;
}

int forge_ui_export_vanilla_sidecar(char const *map_name)
{
	extern void custom_edition_maps_look_again(void);
	char clean_name[64];
	char base_map_str[256];
	char txt_path[512];
	char header_buf[1024];
	struct forge_str_buf body;
	uint32_t body_crc;
	int h_len;
	int32_t i;
	int def_emit_idx = 0;
	int placed_emit_idx = 0;
	int donor_skipped = 0;
	int ok = 0;

	if (!map_name || !map_name[0])
	{
		char const *cur = forge_get_active_map_name();
		char const *slash = cur ? strrchr(cur, '\\') : NULL;
		char const *slash2 = cur ? strrchr(cur, '/') : NULL;
		if (slash2 && (!slash || slash2 > slash))
			slash = slash2;
		snprintf(clean_name, sizeof(clean_name), "%s_forge", slash ? (slash + 1) : ((cur && cur[0]) ? cur : "bloodgulch"));
	}
	else
	{
		snprintf(clean_name, sizeof(clean_name), "%s", map_name);
	}

	if (!forge_validate_map_leaf(clean_name))
	{
		forge_set_status("ERROR: Invalid sidecar map name '%s'", clean_name);
		return 0;
	}

#ifdef _WIN32
	{
		char d_dir[512];
		d_dir[0] = '\0';
		platform_translate_path("d:\\custom_maps", d_dir, sizeof(d_dir));
		if (d_dir[0])
			CreateDirectoryA(d_dir, NULL);
		CreateDirectoryA("custom_maps", NULL);
	}
#endif

	{
		char d_txt[160];
		snprintf(d_txt, sizeof(d_txt), "d:\\custom_maps\\%s.txt", clean_name);
		txt_path[0] = '\0';
		platform_translate_path(d_txt, txt_path, sizeof(txt_path));
		if (!txt_path[0])
			snprintf(txt_path, sizeof(txt_path), "custom_maps/%s.txt", clean_name);
	}

	if (s_active_sidecar_base_map[0] != '\0')
		snprintf(base_map_str, sizeof(base_map_str), "%s", s_active_sidecar_base_map);
	else if (mcc_cache_level_name())
		snprintf(base_map_str, sizeof(base_map_str), "%s", mcc_cache_level_name());
	else
		snprintf(base_map_str, sizeof(base_map_str), "%s", forge_get_active_map_name());

	/* Ensure live placed instances are synced into edit_state.placed_objects cleanly. */
	{
		int32_t li_idx;
		static uint8_t used_po[FORGE_MAX_PLACED_OBJECTS];
		memset(used_po, 0, sizeof(used_po));
		for (li_idx = 0; li_idx < g_forge.live_instance_count; ++li_idx)
		{
			struct forge_live_instance *inst = &g_forge.live_instances[li_idx];
			if (!inst->active || inst->is_default_scenario_object || inst->is_ai_unit ||
				!inst->tag_path[0] || inst->x < -90000.0f)
			{
				continue;
			}
			if (inst->group_tag != 'spwn' && inst->group_tag != 'tele' && inst->group_tag != 'flag' &&
				inst->group_tag != 'ffsp' && inst->group_tag != FORGE_GROUP_VOLUME &&
				inst->group_tag != FORGE_GROUP_AI_SPAWN &&
				inst->group_tag != FORGE_GROUP_EVENT && inst->group_tag != FORGE_GROUP_EVENT_CHILD)
			{
				int32_t po_idx = inst->edit_entry_index;
				if (po_idx < 0 || po_idx >= g_forge.edit_state.placed_object_count || used_po[po_idx])
				{
					if (g_forge.edit_state.placed_object_count < FORGE_MAX_PLACED_OBJECTS)
					{
						po_idx = g_forge.edit_state.placed_object_count++;
						inst->edit_entry_index = po_idx;
					}
					else
					{
						po_idx = -1;
					}
				}
				if (po_idx >= 0 && po_idx < FORGE_MAX_PLACED_OBJECTS)
				{
					struct forge_placed_object_entry *po = &g_forge.edit_state.placed_objects[po_idx];
					used_po[po_idx] = 1u;
					po->active = 1;
					po->source_cache_id = inst->source_cache_id;
					po->group_tag = inst->group_tag;
					po->gametype_flags = inst->gametype_flags;
					po->physics_mode = inst->physics_mode;
					po->group_id = inst->group_id;
					snprintf(po->tag_path, sizeof(po->tag_path), "%s", inst->tag_path);
					po->x = inst->x;
					po->y = inst->y;
					po->z = inst->z;
					po->yaw = inst->yaw;
					po->pitch = inst->pitch;
					po->roll = inst->roll;
					po->team_index = inst->team_designator;
				}
			}
		}
	}

	memset(&body, 0, sizeof(body));
	forge_sbuf_appendf(&body, "[ForgeState]\r\n");
	if (g_forge.edit_state.clear_stock_objects)
		forge_sbuf_appendf(&body, "ClearStockObjects=1\r\n");

	for (i = 0; i < g_forge.edit_state.default_edit_count; i++)
	{
		struct forge_default_object_edit const *de = &g_forge.edit_state.default_edits[i];
		if (!de->active)
			continue;
		forge_sbuf_appendf(&body,
			"DEFAULT_EDIT|%u|%d|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%s\r\n",
			(unsigned)de->group_tag, (int)de->deleted,
			de->orig_x, de->orig_y, de->orig_z,
			de->new_x, de->new_y, de->new_z,
			de->new_yaw, de->new_pitch, de->new_roll,
			de->tag_path);
		if (de->scenario_category >= 0 && de->scenario_block_index >= 0)
		{
			forge_sbuf_appendf(&body, "DEFAULT_INDEX|%d|%d|%d\r\n",
				def_emit_idx, (int)de->scenario_category, (int)de->scenario_block_index);
		}
		if (!de->deleted && de->gametype_flags != 0 && de->gametype_flags != 0x0FFFu)
			forge_sbuf_appendf(&body, "DEFAULT_GAMETYPE|%d|%u\r\n", def_emit_idx, (unsigned)de->gametype_flags);
		if (!de->deleted && (de->physics_mode != 0 || de->respawn_timer_sec > 0 || de->group_id != 0))
		{
			forge_sbuf_appendf(&body, "DEFAULT_PROPS|%d|%u|%d|%u\r\n",
				def_emit_idx, (unsigned)de->physics_mode, (int)de->respawn_timer_sec, (unsigned)de->group_id);
		}
		def_emit_idx++;
	}
	for (i = 0; i < g_forge.edit_state.placed_object_count; i++)
	{
		struct forge_placed_object_entry const *po = &g_forge.edit_state.placed_objects[i];
		if (!po->active || !po->tag_path[0] || po->x < -90000.0f)
			continue;
		if (po->source_cache_id != 0)
			donor_skipped++;
		forge_sbuf_appendf(&body,
			"OBJECT|%u|%d|0|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d|%s\r\n",
			(unsigned)po->group_tag,
			(int)po->source_cache_id,
			po->x, po->y, po->z,
			po->yaw, po->pitch, po->roll,
			(int)po->team_index,
			po->tag_path);
		if (po->gametype_flags != 0 && po->gametype_flags != 0x0FFFu)
			forge_sbuf_appendf(&body, "OBJECT_GAMETYPE|%u\r\n", (unsigned)po->gametype_flags);
		if (po->physics_mode != 0 || po->respawn_timer_sec > 0 || po->group_id != 0)
		{
			forge_sbuf_appendf(&body, "OBJECT_PROPS|%d|%u|%d|%u\r\n",
				placed_emit_idx, (unsigned)po->physics_mode, (int)po->respawn_timer_sec, (unsigned)po->group_id);
		}
		placed_emit_idx++;
	}
	if (g_forge.edit_state.replace_player_spawns)
	{
		for (i = 0; i < g_forge.edit_state.player_spawn_count; i++)
		{
			struct forge_player_spawn_entry const *sp = &g_forge.edit_state.player_spawns[i];
			int steam = (sp->type0 == 13) ? 2 : (int)sp->team_index;
			int smode = (sp->type0 == 13) ? (int)sp->type1 : (int)sp->type0;
			unsigned int sgflags = (smode == 1) ? 0x0001u : (smode == 2) ? 0x0002u :
				(smode == 3) ? 0x0004u : (smode == 4) ? 0x0008u :
				(smode == 5) ? 0x0010u : 0u;
			forge_sbuf_appendf(&body, "SPAWN|%.4f|%.4f|%.4f|%.4f|%d|%u\r\n",
				sp->x, sp->y, sp->z, sp->yaw, steam, sgflags);
		}
	}
	if (g_forge.edit_state.replace_netgame_flags)
	{
		for (i = 0; i < g_forge.edit_state.netgame_flag_count; i++)
		{
			struct forge_netgame_flag_entry const *nf = &g_forge.edit_state.netgame_flags[i];
			if (nf->type == 15) continue;
			forge_sbuf_appendf(&body, "NETGAME_FLAG|%.4f|%.4f|%.4f|%.4f|%d|%d\r\n",
				nf->x, nf->y, nf->z, nf->yaw, (int)nf->type, (int)nf->usage_id);
		}
	}

	if (body.failed || !body.data)
	{
		free(body.data);
		forge_set_status("ERROR: Failed to build Vanilla sidecar");
		return 0;
	}

	body_crc = forge_crc32_skip_cr(body.data, body.len);
	h_len = snprintf(header_buf, sizeof(header_buf),
		"[OpenCE Forge Map]\r\n"
		"ForgeSource=UserCreated\r\n"
		"Map Name: %s\r\n"
		"Base Map: %s\r\n"
		"Author: OpenCE : Forge Creator\r\n"
		"Objects Placed: %d\r\n"
		"FormatVersion=2\r\n"
		"%s"
		"Checksum=%08x\r\n",
		clean_name,
		base_map_str,
		placed_emit_idx,
		g_forge.edit_state.clear_stock_objects ? "ClearStockObjects=1\r\n" : "",
		(unsigned)body_crc);
	if (h_len > 0 && (size_t)h_len < sizeof(header_buf))
	{
		ok = forge_atomic_write_txt_with_prev(txt_path, header_buf, (size_t)h_len, body.data, body.len);
		if (!ok)
		{
			snprintf(txt_path, sizeof(txt_path), "custom_maps/%s.txt", clean_name);
			ok = forge_atomic_write_txt_with_prev(txt_path, header_buf, (size_t)h_len, body.data, body.len);
		}
	}
	free(body.data);
	if (ok)
	{
		custom_edition_maps_look_again();
		snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", clean_name);
		g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
		g_forge.has_saved_map_once = 1;
		openforge_autosave_unlock_clean();
		if (donor_skipped > 0)
			forge_set_status("Exported sidecar 'custom_maps/%s.txt' (%d objs; %d donor tags require .map bake)",
				clean_name, placed_emit_idx, donor_skipped);
		else
			forge_set_status("Exported Vanilla sidecar 'custom_maps/%s.txt' (%d objects)", clean_name, placed_emit_idx);
		return 1;
	}
	forge_set_status("ERROR: Failed to write custom_maps/%s.txt", clean_name);
	return 0;
}

extern void forge_3d_saved_object_place(long object_index, float x, float y, float z, float yaw, float pitch, float roll);
extern void forge_3d_saved_markers_apply(
	struct scenario *scen,
	struct forge_player_spawn_entry const *spawns,
	int spawn_count,
	int replace_spawns,
	struct forge_netgame_flag_entry const *flags,
	int flag_count,
	int replace_flags);

/* the scenario of the level loading (its tags are there; the game's global
scenario is not set yet) */
static struct scenario *forge_loading_scenario(void)
{
	long count = 0;
	struct forge_cache_file_tag_instance *instances =
		(struct forge_cache_file_tag_instance *)cache_files_tag_instances(&count);
	long i;

	for (i = 0; instances && i < count; i++)
	{
		if (instances[i].group_tag == 'scnr' && instances[i].base_address)
			return (struct scenario *)instances[i].base_address;
	}
	return NULL;
}

/* the saved map's DEFAULT_EDIT lines that were made in the level loading's
scenario (forge_saved_default_edits_apply), by their order: the live pass
(parse_forge_state_text_buffer) leaves those alone */
static uint8_t s_default_edit_in_scenario[FORGE_MAX_DEFAULT_OBJECT_EDITS];
static int s_default_edit_in_scenario_count;

static void parse_forge_state_text_buffer(char const *text_buf, char const *leaf)
{
	static int32_t s_object_live_by_seq[FORGE_MAX_PLACED_OBJECTS];
	static int32_t s_default_edit_by_seq[FORGE_MAX_DEFAULT_OBJECT_EDITS];
	static long s_default_oidx_by_seq[FORGE_MAX_DEFAULT_OBJECT_EDITS];
	int object_seq_count = 0;
	int default_seq_count = 0;
	char const *cur = text_buf;
	char line[1024];
	int in_forge_state = 0;
	/* (the next OBJECT line's vehicle is set to ALWAYS SPAWN; its scenery's
	SCALE, 0 for none) */
	int always_spawn = 0;
	int no_damage = 0;
	int no_collision = 0;
	int closed_door = 0;
	float scale = 0.0f;
	/* (the DEFAULT_EDIT lines read: by their order, those the level's
	scenario has already, forge_saved_default_edits_apply) */
	int default_edit_line = 0;
	int events_reset_for_txt = 0;

	if (!cur)
		return;
	memset(s_object_live_by_seq, -1, sizeof(s_object_live_by_seq));
	memset(s_default_edit_by_seq, -1, sizeof(s_default_edit_by_seq));
	for (default_seq_count = 0; default_seq_count < FORGE_MAX_DEFAULT_OBJECT_EDITS; default_seq_count++)
		s_default_oidx_by_seq[default_seq_count] = NONE;
	default_seq_count = 0;

	while (*cur)
	{
		size_t len = 0;
		while (cur[len] && cur[len] != '\r' && cur[len] != '\n')
			len++;
		if (len >= sizeof(line))
			len = sizeof(line) - 1;
		memcpy(line, cur, len);
		line[len] = 0;
		cur += len;
		while (*cur == '\r' || *cur == '\n')
			cur++;

		if (strcmp(line, "[OpenForge Map]") == 0 || strcmp(line, "[OpenCE Forge Map]") == 0)
		{
			/* This map is already a saved Forge map: enable quick-update on F5! */
			snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", leaf);
			g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
			g_forge.has_saved_map_once = 1;
			openforge_autosave_unlock_clean();
		}
		else if (_strnicmp(line, "Base Map:", 9) == 0 && s_active_sidecar_base_map[0] == '\0')
		{
			char const *bm = line + 9;
			while (*bm == ' ' || *bm == '\t')
				bm++;
			snprintf(s_active_sidecar_base_map, sizeof(s_active_sidecar_base_map), "%s", bm);
		}
		else if (strcmp(line, "[ForgeState]") == 0)
		{
			in_forge_state = 1;
		}
		else if (in_forge_state && strcmp(line, "ClearStockObjects=1") == 0)
		{
			g_forge.edit_state.clear_stock_objects = 1;
		}
		else if (in_forge_state && strcmp(line, "OBJECT_ALWAYS_SPAWN") == 0)
		{
			always_spawn = 1;
		}
		/* (an emitter's DEAL DAMAGE off, before its OBJECT line) */
		else if (in_forge_state && strcmp(line, "OBJECT_NO_DAMAGE") == 0)
		{
			no_damage = 1;
		}
		/* (a scenery's COLLISION off, the same way) */
		else if (in_forge_state && strcmp(line, "OBJECT_NO_COLLISION") == 0)
		{
			no_collision = 1;
		}
		/* (a door's OPENS CLOSED ONLY, the same way) */
		else if (in_forge_state && strcmp(line, "OBJECT_CLOSED_DOOR") == 0)
		{
			closed_door = 1;
		}
		/* (a damage or kill volume: openforge_volumes.c) */
		else if (in_forge_state && strncmp(line, "VOLUME|", 7) == 0)
		{
			forge_volumes_load_line(line);
		}
		/* (an AI route's point: forge_ai_routes.c) */
		else if (in_forge_state && strncmp(line, "AI_ROUTE|", 9) == 0)
		{
			forge_ai_routes_load_line(line);
		}
		else if (in_forge_state &&
			(strncmp(line, "EVENT|", 6) == 0 || strncmp(line, "EVCH|", 5) == 0 ||
			 strncmp(line, "EVB|", 4) == 0 ||
			 strncmp(line, "EVTAG|", 6) == 0 || strncmp(line, "EVCHTAG|", 8) == 0))
		{
			if (!events_reset_for_txt)
			{
				openforge_events_reset();
				events_reset_for_txt = 1;
			}
			openforge_events_load_line(line);
		}
		else if (in_forge_state && strncmp(line, "OBJECT_SCALE|", 13) == 0)
		{
			scale = (float)atof(line + 13);
		}
		else if (in_forge_state && strncmp(line, "OBJECT|", 7) == 0)
		{
			unsigned int grp = 0;
			int src_cache = 0, baked = 0, team = 0;
			float x = 0, y = 0, z = 0, yaw = 0, pitch = 0, roll = 0;
			char tpath[256];
			int object_always_spawn = always_spawn;
			int object_no_damage = no_damage;
			int object_no_collision = no_collision;
			int object_closed_door = closed_door;
			float object_scale = scale;
			int32_t made_idx = -1;
			int32_t seq_live_idx = -1;

			always_spawn = 0;
			no_damage = 0;
			no_collision = 0;
			closed_door = 0;
			scale = 0.0f;
			tpath[0] = 0;
			if (sscanf(line + 7, "%u|%d|%d|%f|%f|%f|%f|%f|%f|%d|%255[^\r\n]",
					&grp, &src_cache, &baked, &x, &y, &z, &yaw, &pitch, &roll, &team, tpath) == 11 &&
				tpath[0] &&
				forge_valid_coord(x) && forge_valid_coord(y) && forge_valid_coord(z) &&
				forge_valid_angle(yaw) && forge_valid_angle(pitch) && forge_valid_angle(roll))
			{
				team = forge_clamp_int(team, -1, 15);
				if (!baked)
				{
					/* Cached tag object not baked into base_map: spawn live now! */
					g_forge_next_spawn_always = object_always_spawn;
					g_forge_next_spawn_scale = object_scale;
					made_idx = forge_3d_spawn_object_at((uint32_t)grp, tpath, (uint8_t)src_cache, x, y, z, yaw, pitch, roll,
						(int16_t)team, 0);
					forge_3d_no_damage_apply(made_idx, object_no_damage);
					forge_3d_no_collision_apply(made_idx, object_no_collision);
					forge_3d_closed_door_apply(made_idx, object_closed_door);
					seq_live_idx = made_idx;
				}
				else
				{
					struct object_iterator iter;
					struct object_datum *obj;
					long found_oidx = NONE;
					float best_d2 = 36.0f;

					object_iterator_new(&iter, (unsigned long)-1, 0);
					while ((obj = object_iterator_next(&iter)) != NULL)
					{
						int li, already_claimed = 0;
						float dx, dy, dz, d2;
						char const *oname = NULL;
						if (obj->object.parent_object_index != NONE)
							continue;
						if (obj->object.type == _object_type_biped &&
							((struct unit_datum *)obj)->unit.player_index != NONE)
							continue;
						for (li = 0; li < g_forge.live_instance_count; li++)
						{
							if (g_forge.live_instances[li].active &&
								g_forge.live_instances[li].object_index == iter.index)
							{
								already_claimed = 1;
								break;
							}
						}
						if (already_claimed)
							continue;
						if (obj->definition_index != NONE)
							oname = tag_get_name(obj->definition_index);
						if (oname && oname[0])
						{
							size_t tlen = strlen(tpath);
							if (_stricmp(oname, tpath) != 0 &&
								_strnicmp(oname, tpath, tlen) != 0 &&
								!((uint32_t)grp == 'vehi' && _strnicmp(oname, "forge\\vehicles\\placed_unit_", 27) == 0))
								continue;
						}
						dx = obj->object.position.x - x;
						dy = obj->object.position.y - y;
						dz = obj->object.position.z - z;
						/* Physics objects (vehicles/weapons) spawn with +bounding_sphere_radius*0.5f on Z */
						if (dx * dx + dy * dy > 9.0f || (float)fabs((double)dz) > 6.0f)
							continue;
						d2 = dx * dx + dy * dy + dz * dz * 0.25f;
						if (d2 < best_d2)
						{
							best_d2 = d2;
							found_oidx = iter.index;
						}
					}

					if (found_oidx == NONE)
					{
						/* Not yet spawned by scenario: spawn live and record in placed_objects */
						g_forge_next_spawn_always = object_always_spawn;
						g_forge_next_spawn_scale = object_scale;
						made_idx = forge_3d_spawn_object_at((uint32_t)grp, tpath, (uint8_t)src_cache, x, y, z, yaw, pitch, roll,
							(int16_t)team, 0);
						forge_3d_no_damage_apply(made_idx, object_no_damage);
						forge_3d_no_collision_apply(made_idx, object_no_collision);
						forge_3d_closed_door_apply(made_idx, object_closed_door);
						seq_live_idx = made_idx;
					}
					else if (g_forge.edit_state.placed_object_count < FORGE_MAX_PLACED_OBJECTS)
					{
						/* Record baked object in edit_state and link to its live instance */
						int32_t po_idx = g_forge.edit_state.placed_object_count++;
						struct forge_placed_object_entry *po = &g_forge.edit_state.placed_objects[po_idx];
						struct object_datum *fobj = (struct object_datum *)object_try_and_get_and_verify_type(found_oidx, (unsigned long)-1);

						memset(po, 0, sizeof(*po));
						po->active = 1;
						po->group_tag = (uint32_t)grp;
						po->source_cache_id = (uint8_t)src_cache;
						po->category = (grp == 'vehi') ? _forge_object_vehicle :
							(grp == 'weap') ? _forge_object_weapon :
							(grp == 'bipd') ? _forge_object_biped :
							(grp == 'eqip') ? _forge_object_equipment : _forge_object_scenery;
						snprintf(po->tag_path, sizeof(po->tag_path), "%s", tpath);
						po->x = x; po->y = y; po->z = z;
						po->yaw = yaw; po->pitch = pitch; po->roll = roll;
						po->team_index = (int16_t)team;
						po->always_spawn = (uint8_t)(object_always_spawn && (uint32_t)grp == 'vehi');

						if (fobj && fobj->definition_index != NONE)
						{
							if ((uint32_t)grp == 'vehi')
								patch_vehicle_tag_for_player_driving(fobj->definition_index, tpath);
							else
								patch_forge_device_and_light_tag_runtime(fobj->definition_index, (uint32_t)grp, tpath);
						}

						if (g_forge.live_instance_count < FORGE_MAX_LIVE_INSTANCES)
						{
							int32_t li_idx = g_forge.live_instance_count++;
							struct forge_live_instance *inst = &g_forge.live_instances[li_idx];
							memset(inst, 0, sizeof(*inst));
							inst->active = 1;
							inst->object_index = found_oidx;
							inst->actor_index = NONE;
							inst->edit_entry_index = po_idx;
							inst->group_tag = (uint32_t)grp;
							inst->source_cache_id = (uint8_t)src_cache;
							inst->is_default_scenario_object = 0;
							inst->team_designator = (int16_t)team;
							inst->always_spawn = po->always_spawn;
							inst->x = x; inst->y = y; inst->z = z;
							inst->yaw = yaw; inst->pitch = pitch; inst->roll = roll;
							snprintf(inst->tag_path, sizeof(inst->tag_path), "%s", tpath);
							forge_3d_move_instance(li_idx, x, y, z, yaw, pitch, roll, 0);
							{
								extern void forge_scenery_hold_still_if_strayed(long object_index);

								forge_scenery_hold_still_if_strayed(found_oidx);
							}
							/* (the baked scenery the scenario made, at its size) */
							if (object_scale > 0.0f)
								forge_3d_scale_apply(li_idx, object_scale);
							forge_3d_no_damage_apply(li_idx, object_no_damage);
							forge_3d_no_collision_apply(li_idx, object_no_collision);
							forge_3d_closed_door_apply(li_idx, object_closed_door);
							seq_live_idx = li_idx;
						}
					}
				}
				if (object_seq_count < FORGE_MAX_PLACED_OBJECTS)
					s_object_live_by_seq[object_seq_count++] = seq_live_idx;
			}
		}
		else if (in_forge_state && strncmp(line, "OBJECT_GAMETYPE|", 16) == 0)
		{
			unsigned int gflags = 0;
			if (sscanf(line + 16, "%u", &gflags) == 1 && object_seq_count > 0)
			{
				int32_t li = s_object_live_by_seq[object_seq_count - 1];
				if (li >= 0 && li < g_forge.live_instance_count && g_forge.live_instances[li].active)
				{
					struct forge_live_instance *inst = &g_forge.live_instances[li];
					inst->gametype_flags = (uint16_t)gflags;
					if (!inst->is_default_scenario_object && inst->edit_entry_index >= 0 &&
						inst->edit_entry_index < g_forge.edit_state.placed_object_count)
					{
						g_forge.edit_state.placed_objects[inst->edit_entry_index].gametype_flags = inst->gametype_flags;
					}
				}
			}
		}
		else if (in_forge_state && strncmp(line, "OBJECT_PROPS|", 13) == 0)
		{
			int pidx = -1;
			unsigned int pmode = 0, rsec = 0, gid = 0;
			int32_t li = -1;
			if (sscanf(line + 13, "%d|%u|%u|%u", &pidx, &pmode, &rsec, &gid) >= 2 &&
				pidx >= 0 && pidx < object_seq_count)
			{
				li = s_object_live_by_seq[pidx];
			}
			else if (sscanf(line + 13, "%u|%u|%u", &pmode, &rsec, &gid) >= 1 && object_seq_count > 0)
			{
				li = s_object_live_by_seq[object_seq_count - 1];
			}
			(void)rsec;
			if (pmode >= NUMBER_OF_FORGE_PHYSICS_MODES)
				pmode = 0;
			if (gid > FORGE_MAX_WELD_GROUPS)
				gid = 0;
			if (li >= 0)
			{
				forge_3d_physics_mode_apply(li, (uint8_t)pmode);
				forge_3d_weld_group_apply(li, (uint8_t)gid);
			}
		}
		else if (in_forge_state && strncmp(line, "FF_SPAWN|", 9) == 0)
		{
			float x = 0, y = 0, z = 0, yaw = 0;
			int usage_id = 0;
			if (sscanf(line + 9, "%f|%f|%f|%f|%d", &x, &y, &z, &yaw, &usage_id) == 5)
			{
				int li, already_exists = 0;
				for (li = 0; li < g_forge.live_instance_count; li++)
				{
					if (g_forge.live_instances[li].active &&
						g_forge.live_instances[li].group_tag == 'ffsp')
					{
						float dx = g_forge.live_instances[li].x - x;
						float dy = g_forge.live_instances[li].y - y;
						float dz = g_forge.live_instances[li].z - z;
						if (dx * dx + dy * dy + dz * dz < 0.25f)
						{
							already_exists = 1;
							break;
						}
					}
				}
				if (!already_exists)
				{
					forge_3d_spawn_object_at('ffsp', "spawn\\firefight_spawn", 1, x, y, z, yaw, 0.0f, 0.0f, (int16_t)usage_id, 0);
				}
			}
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_EDIT|", 13) == 0)
		{
			/* (made in the level's scenario as its tags loaded: in its place
			already, or none) */
			int in_scenario = default_edit_line < s_default_edit_in_scenario_count &&
				s_default_edit_in_scenario[default_edit_line];
			unsigned int grp = 0;
			int deleted = 0;
			float ox = 0, oy = 0, oz = 0, nx = 0, ny = 0, nz = 0, nyaw = 0, npitch = 0, nroll = 0;
			char tpath[256];
			default_edit_line++;
			tpath[0] = 0;
			if (sscanf(line + 13, "%u|%d|%f|%f|%f|%f|%f|%f|%f|%f|%f|%255[^\r\n]",
					&grp, &deleted, &ox, &oy, &oz, &nx, &ny, &nz, &nyaw, &npitch, &nroll, tpath) == 12 &&
				forge_valid_coord(ox) && forge_valid_coord(oy) && forge_valid_coord(oz) &&
				forge_valid_coord(nx) && forge_valid_coord(ny) && forge_valid_coord(nz) &&
				forge_valid_angle(nyaw) && forge_valid_angle(npitch) && forge_valid_angle(nroll) &&
				g_forge.edit_state.default_edit_count < FORGE_MAX_DEFAULT_OBJECT_EDITS)
			{
				int32_t de_idx = g_forge.edit_state.default_edit_count++;
				struct forge_default_object_edit *de = &g_forge.edit_state.default_edits[de_idx];
				struct object_iterator iter;
				struct object_datum *obj;
				long found_oidx = NONE;
				float best_d2 = 9.0f;

				memset(de, 0, sizeof(*de));
				de->active = 1;
				de->group_tag = (uint32_t)grp;
				de->deleted = (uint8_t)deleted;
				de->orig_x = ox; de->orig_y = oy; de->orig_z = oz;
				de->new_x = nx; de->new_y = ny; de->new_z = nz;
				de->new_yaw = nyaw; de->new_pitch = npitch; de->new_roll = nroll;
				snprintf(de->tag_path, sizeof(de->tag_path), "%s", tpath);

				/* Apply default edit live if the scenario object is still at its unedited origin (e.g. Xbox v5 FLG1 container)
				(not one the level's scenario has made already: what is near its old place is something else) */
				object_iterator_new(&iter, (unsigned long)-1, 0);
				while (!in_scenario && (obj = object_iterator_next(&iter)) != NULL)
				{
					float dx = obj->object.position.x - ox;
					float dy = obj->object.position.y - oy;
					float dz = obj->object.position.z - oz;
					float d2 = dx * dx + dy * dy + dz * dz * 0.25f;
					if (forge_item_is_owned_by_unit(obj))
						continue;
					if (de->group_tag && (obj->definition_index == NONE || (uint32_t)tag_get_group_tag(obj->definition_index) != de->group_tag))
						continue;
					if (obj->object.type == _object_type_biped &&
						((struct unit_datum *)obj)->unit.player_index != NONE)
						continue;
					if (d2 < best_d2)
					{
						best_d2 = d2;
						found_oidx = iter.index;
					}
				}
				if (found_oidx != NONE)
				{
					if (deleted)
					{
						object_delete(found_oidx);
						found_oidx = NONE;
					}
					else
					{
						forge_3d_saved_object_place(found_oidx, nx, ny, nz, nyaw, npitch, nroll);
					}
				}
				if (default_seq_count < FORGE_MAX_DEFAULT_OBJECT_EDITS)
				{
					s_default_edit_by_seq[default_seq_count] = de_idx;
					s_default_oidx_by_seq[default_seq_count] = found_oidx;
					default_seq_count++;
				}
			}
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_INDEX|", 14) == 0)
		{
			int didx_seq = -1, cat = -1, bidx = -1;
			if (sscanf(line + 14, "%d|%d|%d", &didx_seq, &cat, &bidx) == 3 &&
				didx_seq >= 0 && didx_seq < default_seq_count &&
				cat >= 0 && cat <= FORGE_SCEN_CAT_LIGHT_FIXTURE &&
				bidx >= 0 && bidx < 4096)
			{
				int32_t de_idx = s_default_edit_by_seq[didx_seq];
				if (de_idx >= 0 && de_idx < g_forge.edit_state.default_edit_count)
				{
					g_forge.edit_state.default_edits[de_idx].scenario_category = (int16_t)cat;
					g_forge.edit_state.default_edits[de_idx].scenario_block_index = (int16_t)bidx;
				}
			}
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_GAMETYPE|", 17) == 0)
		{
			int didx_seq = -1;
			unsigned int gflags = 0;
			int nr = sscanf(line + 17, "%d|%u", &didx_seq, &gflags);
			if (nr == 2 && didx_seq >= 0 && didx_seq < default_seq_count)
			{
				int32_t de_idx = s_default_edit_by_seq[didx_seq];
				if (de_idx >= 0 && de_idx < g_forge.edit_state.default_edit_count)
					g_forge.edit_state.default_edits[de_idx].gametype_flags = (uint16_t)gflags;
			}
		}
		else if (in_forge_state && strncmp(line, "DEFAULT_PROPS|", 14) == 0)
		{
			int didx_seq = -1;
			unsigned int pmode = 0, rsec = 0, gid = 0;
			if (sscanf(line + 14, "%d|%u|%u|%u", &didx_seq, &pmode, &rsec, &gid) >= 2 &&
				didx_seq >= 0 && didx_seq < default_seq_count)
			{
				int32_t de_idx = s_default_edit_by_seq[didx_seq];
				long oidx = s_default_oidx_by_seq[didx_seq];
				(void)rsec;
				if (pmode >= NUMBER_OF_FORGE_PHYSICS_MODES)
					pmode = 0;
				if (gid > FORGE_MAX_WELD_GROUPS)
					gid = 0;
				if (de_idx >= 0 && de_idx < g_forge.edit_state.default_edit_count)
				{
					struct forge_default_object_edit *de = &g_forge.edit_state.default_edits[de_idx];
					de->physics_mode = (uint8_t)pmode;
					de->respawn_timer_sec = (int16_t)forge_clamp_int((int)rsec, 0, 600);
					de->group_id = (uint8_t)gid;
					if (!de->deleted && (pmode != 0 || gid != 0))
					{
						int32_t li = -1;
						int i;
						if (oidx == NONE)
						{
							struct object_iterator iter;
							struct object_datum *obj;
							float best_d2 = 9.0f;
							object_iterator_new(&iter, (unsigned long)-1, 0);
							while ((obj = object_iterator_next(&iter)) != NULL)
							{
								int claimed = 0;
								float dx = obj->object.position.x - de->new_x;
								float dy = obj->object.position.y - de->new_y;
								float dz = obj->object.position.z - de->new_z;
								float d2 = dx * dx + dy * dy + dz * dz * 0.25f;
								if (forge_item_is_owned_by_unit(obj))
									continue;
								if (de->group_tag && (obj->definition_index == NONE || (uint32_t)tag_get_group_tag(obj->definition_index) != de->group_tag))
									continue;
								if (obj->object.type == _object_type_biped &&
									((struct unit_datum *)obj)->unit.player_index != NONE)
									continue;
								for (i = 0; i < g_forge.live_instance_count; i++)
								{
									if (g_forge.live_instances[i].active && g_forge.live_instances[i].object_index == iter.index)
									{
										claimed = 1;
										break;
									}
								}
								if (!claimed && d2 < best_d2)
								{
									best_d2 = d2;
									oidx = iter.index;
								}
							}
						}
						if (oidx != NONE)
						{
							for (i = 0; i < g_forge.live_instance_count; i++)
							{
								if (g_forge.live_instances[i].active && g_forge.live_instances[i].object_index == oidx)
								{
									li = i;
									break;
								}
							}
							if (li < 0 && g_forge.live_instance_count < FORGE_MAX_LIVE_INSTANCES)
							{
								int32_t li_idx = g_forge.live_instance_count++;
								struct forge_live_instance *inst = &g_forge.live_instances[li_idx];
								memset(inst, 0, sizeof(*inst));
								inst->active = 1;
								inst->object_index = oidx;
								inst->actor_index = NONE;
								inst->edit_entry_index = de_idx;
								inst->group_tag = de->group_tag;
								inst->is_default_scenario_object = 1;
								inst->gametype_flags = de->gametype_flags;
								inst->x = de->new_x;
								inst->y = de->new_y;
								inst->z = de->new_z;
								inst->yaw = de->new_yaw;
								inst->pitch = de->new_pitch;
								inst->roll = de->new_roll;
								snprintf(inst->tag_path, sizeof(inst->tag_path), "%s", de->tag_path);
								li = li_idx;
							}
							if (li >= 0)
							{
								forge_3d_physics_mode_apply(li, (uint8_t)pmode);
								forge_3d_weld_group_apply(li, (uint8_t)gid);
							}
						}
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

/* a saved Forge map: its file, as the game finds it on this machine (a
network game's its host's version) */
static FILE *forge_saved_map_open(char const *scenario_name)
{
	char const *leaf = scenario_name ? scenario_name : "";
	char const *slash;
	char path[256];
	char host[1024];

	/* (an MCC map's level, mcc_maps\<package>\<name>: its file, Forge's own
	in mcc_maps\forge among them) */
	if (scenario_name && mcc_level_name(scenario_name))
	{
		char mcc_path[128];

		if (!mcc_package_map_path(scenario_name, mcc_path))
			return NULL;
		platform_translate_path(mcc_path, host, sizeof(host));
		return fopen(host, "rb");
	}
	while ((slash = strpbrk(leaf, "\\/")) != NULL)
		leaf = slash + 1;
	if (!leaf[0] || !custom_edition_map_file_path(leaf, path))
		return NULL;
	platform_translate_path(path, host, sizeof(host));
	return fopen(host, "rb");
}

/* a saved map's state, its trailer's text: NULL when it is no saved map */
static char *forge_saved_map_state(FILE *f)
{
	uint8_t hdr[0x200];
	uint32_t state_off = 0, state_sz = 0, sig = 0;
	char *text;

	if (fseek(f, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
		return NULL;
	memcpy(&state_off, hdr + 0x1E4u, 4);
	memcpy(&state_sz, hdr + 0x1E8u, 4);
	memcpy(&sig, hdr + 0x1FCu, 4);
	if (sig != 0x464C4731u || state_off < 0x800u || !state_sz || state_sz >= 4u * 1024u * 1024u)
		return NULL;
	text = (char *)malloc(state_sz + 1u);
	if (!text)
		return NULL;
	if (fseek(f, (long)state_off, SEEK_SET) != 0 || fread(text, 1, state_sz, f) != state_sz)
	{
		free(text);
		return NULL;
	}
	text[state_sz] = 0;
	return text;
}

int forge_saved_map(char const *scenario_name)
{
	FILE *f = forge_saved_map_open(scenario_name);
	uint8_t hdr[0x200];
	uint32_t sig = 0;

	if (!f)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr))
		memcpy(&sig, hdr + 0x1FCu, 4);
	fclose(f);
	return sig == 0x464C4731u;
}

/* the part of a map's file at `offset`, `size` bytes of it, copied to `path` */
static int forge_file_part_copy(FILE *f, uint32_t offset, uint32_t size, char const *path)
{
	FILE *out = fopen(path, "wb");
	uint8_t *chunk = (uint8_t *)malloc(0x40000u);
	int copied = out && chunk && fseek(f, (long)offset, SEEK_SET) == 0;

	while (copied && size)
	{
		size_t part = size < 0x40000u ? (size_t)size : 0x40000u;

		copied = fread(chunk, 1, part, f) == part && fwrite(chunk, 1, part, out) == part;
		size -= (uint32_t)part;
	}
	free(chunk);
	if (out)
		copied = fclose(out) == 0 && copied;
	return copied;
}

/* a saved map's tags, unpacked once and opened for the level (and its spawns
and flags, which the level then plays): the profile, NONE for none */
static void forge_saved_markers_apply(char const *text);

/* ---------- a saved map's tags its bake could not hold

MCC's own content never leaves the machine it was taken on (its EULA), so a
map's bake leaves out any placed object or AI spawn's actor or weapon taken
out of an MCC map (port_tag_profiles_baked_build). The save names each
instead (LOCAL_TAG|group|profile folder|path), and a level of the map reads
them from this machine's own profiles: the map's bake and these, copied
together once into a bake of this machine's alone (.baked/l<id>), never
sent anywhere. A machine without them plays the map without them */
#define FORGE_MAX_LOCAL_TAGS 256

struct forge_local_tag
{
	uint32_t group_tag;
	char folder[64];
	char path[256];
};

/* (the level's, as its save named them: a profile folder for a tag a later
save finds in the level's own bake) */
static struct forge_local_tag s_level_local_tags[FORGE_MAX_LOCAL_TAGS];
static int s_level_local_tag_count;

static int forge_local_tags_parse(char const *text, struct forge_local_tag *tags, int capacity)
{
	char const *cur = text;
	int count = 0;

	while ((cur = strstr(cur, "LOCAL_TAG|")) != NULL && count < capacity)
	{
		unsigned int group = 0;
		struct forge_local_tag *tag = &tags[count];
		char const *folder;
		char const *path;
		size_t length;

		cur += 10;
		memset(tag, 0, sizeof(*tag));
		folder = strchr(cur, '|');
		path = folder ? strchr(folder + 1, '|') : NULL;
		if (!path || sscanf(cur, "%x", &group) != 1)
			continue;
		/* (an empty folder: any of this machine's profiles) */
		length = (size_t)(path - folder - 1);
		snprintf(tag->folder, sizeof(tag->folder), "%.*s", (int)(length < sizeof(tag->folder) ? length : 0), folder + 1);
		if (sscanf(path + 1, "%255[^\r\n]", tag->path) == 1)
		{
			tag->group_tag = (uint32_t)group;
			count++;
		}
	}
	return count;
}

/* this machine's profile and tag of a local tag, by its folder first: 0 when
none has it */
static int forge_local_tag_find(struct forge_local_tag const *local, long *profile, long *tag)
{
	long count = port_tag_profiles_count();
	long index;

	*profile = local->folder[0] ? port_tag_profiles_find(local->folder) : NONE;
	*tag = *profile >= 0 ? port_tag_profiles_tag_find(*profile, local->group_tag, local->path) : NONE;
	for (index = 0; *tag < 0 && index < count; index++)
	{
		*profile = index;
		*tag = port_tag_profiles_tag_find(index, local->group_tag, local->path);
	}
	return *tag >= 0;
}

/* the level's bake: `baked` (the map's, NONE for none) with the map's local
tags this machine has added, made once. The profile, `baked` when there are
none */
static long forge_level_local_tags_add(char const *text, long baked, char const *baked_id)
{
	struct forge_local_tag *locals = s_level_local_tags;
	long *profiles = NULL;
	long *tags = NULL;
	long baked_count = baked != NONE ? port_tag_profiles_tag_count(baked) : 0;
	int local_count;
	int found = 0;
	int i;
	uint32_t low = 0x811C9DC5u, high = 0x9E3779B9u;
	char id[40];
	long local = NONE;

	s_level_local_tag_count = local_count = forge_local_tags_parse(text, locals, FORGE_MAX_LOCAL_TAGS);
	if (!local_count)
		return baked;
	profiles = (long *)malloc((size_t)(baked_count + local_count) * sizeof(*profiles));
	tags = (long *)malloc((size_t)(baked_count + local_count) * sizeof(*tags));
	if (!profiles || !tags)
	{
		free(profiles);
		free(tags);
		return baked;
	}
	for (i = 0; i < baked_count; i++)
	{
		profiles[i] = baked;
		tags[i] = i;
	}
	/* (the profiles this machine has now: the level's bake keeps its slot) */
	port_tag_profiles_scan();
	for (i = 0; baked_id && baked_id[i]; i++)
		low = (low ^ (uint8_t)baked_id[i]) * 16777619u;
	for (i = 0; i < local_count; i++)
	{
		long profile, tag;
		char const *c;
		unsigned long size;
		unsigned long signature;

		if (baked != NONE && port_tag_profiles_tag_find(baked, locals[i].group_tag, locals[i].path) >= 0)
			continue;
		if (!forge_local_tag_find(&locals[i], &profile, &tag))
		{
			error(_error_silent, "forge: the map's %s is not in any of this machine's Tag Injector profiles: it is "
				"played without it", locals[i].path);
			continue;
		}
		profiles[baked_count + found] = profile;
		tags[baked_count + found] = tag;
		found++;
		size = port_tag_profiles_tag_size(profile, tag);
		signature = port_tag_profiles_tag_signature(profile, tag);
		for (c = locals[i].path; *c; c++)
			low = (low ^ (uint8_t)*c) * 16777619u;
		low = (low ^ locals[i].group_tag) * 16777619u;
		high = (high + (uint32_t)size) * 2654435761u;
		high = (high + (uint32_t)signature) * 2654435761u;
	}
	if (found)
	{
		snprintf(id, sizeof(id), "l%08x%08x", (unsigned int)high, (unsigned int)low);
		if (!port_tag_profiles_baked_present(id))
		{
			char scratch[1024];

			port_tag_profiles_baked_scratch_path(scratch, sizeof(scratch));
			if (!port_tag_profiles_baked_build_local(profiles, tags, baked_count + found, scratch) ||
				!port_tag_profiles_baked_unpack(scratch, id))
			{
				error(_error_silent, "forge: the map's tags from this machine's profiles cannot be copied");
			}
			remove(scratch);
		}
		/* (the map's own bake closed, as this one opens) */
		if (port_tag_profiles_baked_present(id))
			local = port_tag_profiles_baked_open(id);
		if (local == NONE || local < 0)
		{
			local = NONE;
			if (baked_id && baked_id[0])
				baked = port_tag_profiles_baked_open(baked_id);
		}
		else
			error(_error_silent, "forge: %d of the map's %d tags from this machine's profiles added (%s)", found,
				local_count, id);
	}
	free(profiles);
	free(tags);
	return local != NONE ? local : baked;
}

/* a level that is no saved map: none named */
void forge_level_local_tags_clear(void)
{
	s_level_local_tag_count = 0;
}

/* the profile folder the level's save named for a local tag, "" for none */
static char const *forge_local_tag_folder(uint32_t group_tag, char const *path)
{
	int i;

	for (i = 0; i < s_level_local_tag_count; i++)
	{
		if (s_level_local_tags[i].group_tag == group_tag && !_stricmp(s_level_local_tags[i].path, path))
			return s_level_local_tags[i].folder;
	}
	return "";
}

static char *forge_read_sidecar_ofproj_text(char const *scenario_name, char *out_path, size_t out_path_sz)
{
	char map_path[512], proj_path[560];
	char const *slash;
	char leaf[64];
	char *dot;
	FILE *f = NULL;
	long sz;
	char *buf;

	if (out_path && out_path_sz > 0)
		out_path[0] = '\0';
	if (!scenario_name || !scenario_name[0])
		return NULL;

	if (mcc_level_name(scenario_name))
	{
		char mcc_path[128];
		if (!mcc_package_map_path(scenario_name, mcc_path))
			return NULL;
		platform_translate_path(mcc_path, map_path, sizeof(map_path));
	}
	else
	{
		char rel[256];
		slash = strrchr(scenario_name, '\\');
		if (!slash) slash = strrchr(scenario_name, '/');
		snprintf(leaf, sizeof(leaf), "%s", slash ? (slash + 1) : scenario_name);
		if (!leaf[0])
			return NULL;
		if (custom_edition_map_file_path(leaf, rel))
			platform_translate_path(rel, map_path, sizeof(map_path));
		else
			snprintf(map_path, sizeof(map_path), "custom_maps/%s.map", leaf);
	}

	snprintf(proj_path, sizeof(proj_path), "%s", map_path);
	dot = strrchr(proj_path, '.');
	if (dot)
		snprintf(dot, sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
	else
		strncat(proj_path, ".ofproj", sizeof(proj_path) - strlen(proj_path) - 1);

	f = fopen(proj_path, "rb");
	if (!f && !mcc_level_name(scenario_name))
	{
		snprintf(proj_path, sizeof(proj_path), "custom_maps/%s.ofproj", leaf);
		f = fopen(proj_path, "rb");
	}
	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || sz >= 4 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return NULL;
	}
	buf = (char *)malloc((size_t)sz + 1u);
	if (!buf)
	{
		fclose(f);
		return NULL;
	}
	{
		size_t rd = fread(buf, 1, (size_t)sz, f);
		buf[rd] = '\0';
	}
	fclose(f);
	if (out_path && out_path_sz > 0)
		snprintf(out_path, out_path_sz, "%s", proj_path);
	return buf;
}

long forge_level_baked_open(char const *scenario_name)
{
	FILE *f = NULL;
	char *text = NULL;
	char const *line;
	unsigned int offset = 0, size = 0;
	char id[40];
	long profile = NONE;

	id[0] = 0;
	if (s_pending_sidecar_leaf[0] && forge_validate_map_leaf(s_pending_sidecar_leaf))
		text = forge_load_verified_sidecar_with_fallback(s_pending_sidecar_leaf, NULL, NULL);
	if (!text)
	{
		f = forge_saved_map_open(scenario_name);
		text = f ? forge_saved_map_state(f) : NULL;
	}
	if (!text)
		text = forge_read_sidecar_ofproj_text(scenario_name, NULL, 0);
	line = text ? strstr(text, "BAKED_TAGS|") : NULL;
	if (text)
		forge_saved_markers_apply(text);
	/* (its name, sky, bipeds, hands and atmosphere: openforge_map_settings.c) */
	forge_map_settings_level_loading(text);
	if (line && sscanf(line + 11, "%x|%u|%39[^\r\n]", &offset, &size, id) == 3 && id[0] && offset >= 0x800u)
	{
		if (!port_tag_profiles_baked_present(id))
		{
			char scratch[1024];

			port_tag_profiles_baked_scratch_path(scratch, sizeof(scratch));
			if (!f || !forge_file_part_copy(f, offset, size, scratch) || !port_tag_profiles_baked_unpack(scratch, id))
				platform_log("Forge: the tags saved in %s cannot be read", scenario_name);
			remove(scratch);
		}
		profile = port_tag_profiles_baked_open(id);
		if (profile == NONE || profile < 0)
		{
			platform_log("Forge: the tags saved in %s are not there", scenario_name);
			profile = NONE;
		}
	}
	s_level_local_tag_count = 0;
	if (text)
		profile = forge_level_local_tags_add(text, profile, profile != NONE ? id : NULL);
	free(text);
	if (f)
		fclose(f);
	return profile;
}

/* the LOCAL_TAG lines of a save (forge_level_local_tags_add): what is placed
and the AI spawns use that the bake leaves out as MCC's own content, each
once, into `text`; and those a level of the map named but this machine has
not got, kept for the machines that have. Its length */
int forge_baked_local_lines(struct forge_scenario_edit_state const *edits, char *text, unsigned long text_size)
{
	long baked = tag_injector_level_baked_profile();
	long playing = tag_injector_level_profile();
	/* (and the map settings' sky, bipeds and hands: forge_map_settings_tags) */
	uint32_t settings_groups[8];
	char const *settings_paths[8];
	int settings_count = forge_map_settings_tags(settings_groups, settings_paths, 8);
	int object_capacity = edits ? edits->placed_object_count + edits->ai_spawn_count * 2 : 0;
	int capacity = edits ? object_capacity + settings_count : 0;
	unsigned long length = 0;
	int i;

	if (!text || !text_size)
		return 0;
	text[0] = 0;
	for (i = 0; i < capacity; i++)
	{
		int is_setting = i >= object_capacity;
		int is_ai = !is_setting && i >= edits->placed_object_count;
		int ai_index = (i - edits->placed_object_count) / 2;
		int is_ai_weapon = is_ai && ((i - edits->placed_object_count) & 1);
		uint32_t group = is_setting ? settings_groups[i - object_capacity] :
			is_ai_weapon ? 'weap' : is_ai ? 'actv' : edits->placed_objects[i].group_tag;
		char const *name = is_setting ? settings_paths[i - object_capacity] :
			is_ai_weapon ? edits->ai_spawns[ai_index].weapon_path :
			is_ai ? edits->ai_spawns[ai_index].actor_variant_path :
			edits->placed_objects[i].tag_path;
		char const *folder = NULL;
		long profile = baked;
		long tag = NONE;
		char line[400];
		int line_length;

		if (!name[0] || (!is_ai && !is_setting && edits->placed_objects[i].x < -90000.0f) ||
			(is_ai && !edits->ai_spawns[ai_index].active))
			continue;
		if (baked != NONE)
			tag = is_setting ? forge_map_settings_profile_tag(baked, group, name) :
				port_tag_profiles_tag_find(baked, group, name);
		if (tag == NONE && playing != NONE)
		{
			profile = playing;
			tag = is_setting ? forge_map_settings_profile_tag(playing, group, name) :
				port_tag_profiles_tag_find(playing, group, name);
		}
		if (tag != NONE && port_tag_profiles_tag_mcc_own(profile, tag))
		{
			folder = forge_local_tag_folder(group, name);
			/* (a regular profile's folder: a level's bake or a share is no
			profile of anyone's) */
			if (!folder[0] && profile == playing && port_tag_profiles_folder(profile)[0] != '.')
				folder = port_tag_profiles_folder(profile);
		}
		else if (tag == NONE)
		{
			int known;

			for (known = 0; known < s_level_local_tag_count &&
				!(s_level_local_tags[known].group_tag == group && !_stricmp(s_level_local_tags[known].path, name));
				known++)
			{
			}
			if (known < s_level_local_tag_count)
				folder = s_level_local_tags[known].folder;
		}
		if (!folder)
			continue;
		line_length = snprintf(line, sizeof(line), "LOCAL_TAG|%08x|%s|%s\r\n", (unsigned int)group, folder, name);
		if (line_length <= 0 || (unsigned long)line_length >= sizeof(line) || strstr(text, line) ||
			length + (unsigned long)line_length >= text_size)
		{
			continue;
		}
		memcpy(text + length, line, (size_t)line_length + 1);
		length += (unsigned long)line_length;
	}
	return (int)length;
}

/* the tags of what is placed that are not the game's, into an archive to
save with the map: from the level's bake, else its profile, a tag no object
uses left out. 0 when there are none; else their count, the archive's path,
size and an id made of its bytes */
int forge_baked_archive_make(
	struct forge_scenario_edit_state const *edits,
	char *path,
	unsigned long path_size,
	char *id,
	unsigned long id_size,
	uint32_t *size)
{
	long baked = tag_injector_level_baked_profile();
	long playing = tag_injector_level_profile();
	/* (and after them, the tags the map's general settings name: its sky,
	the players' bipeds and hands, forge_map_settings_tags) */
	uint32_t settings_groups[8];
	char const *settings_paths[8];
	int settings_count = forge_map_settings_tags(settings_groups, settings_paths, 8);
	int object_capacity = edits ? edits->placed_object_count + edits->ai_spawn_count * 2 : 0;
	int capacity = object_capacity + settings_count;
	long *profiles;
	long *tags;
	int count = 0;
	int i;
	long made = 0;

	*size = 0;
	if (!edits || capacity <= 0 || (baked == NONE && playing == NONE))
		return 0;
	profiles = (long *)malloc((size_t)capacity * sizeof(*profiles));
	tags = (long *)malloc((size_t)capacity * sizeof(*tags));
	if (!profiles || !tags)
	{
		free(profiles);
		free(tags);
		return 0;
	}
	for (i = 0; i < capacity; i++)
	{
		int is_setting = i >= object_capacity;
		int is_ai = !is_setting && i >= edits->placed_object_count;
		/* (an AI spawn's actor, then its weapon) */
		int ai_index = (i - edits->placed_object_count) / 2;
		int is_ai_weapon = is_ai && ((i - edits->placed_object_count) & 1);
		uint32_t group = is_setting ? settings_groups[i - object_capacity] :
			is_ai_weapon ? 'weap' : is_ai ? 'actv' : edits->placed_objects[i].group_tag;
		char const *name = is_setting ? settings_paths[i - object_capacity] :
			is_ai_weapon ? edits->ai_spawns[ai_index].weapon_path :
			is_ai ? edits->ai_spawns[ai_index].actor_variant_path :
			edits->placed_objects[i].tag_path;
		long profile = baked;
		long tag = NONE;
		int other;

		if (!name[0] || (!is_ai && !is_setting && edits->placed_objects[i].x < -90000.0f))
			continue;
		if (baked != NONE)
			tag = is_setting ? forge_map_settings_profile_tag(baked, group, name) :
				port_tag_profiles_tag_find(baked, group, name);
		if (tag == NONE && playing != NONE)
		{
			profile = playing;
			tag = is_setting ? forge_map_settings_profile_tag(playing, group, name) :
				port_tag_profiles_tag_find(playing, group, name);
		}
		if (tag == NONE)
			continue;
		for (other = 0; other < count && !(profiles[other] == profile && tags[other] == tag); other++)
		{
		}
		if (other == count)
		{
			profiles[count] = profile;
			tags[count] = tag;
			count++;
		}
	}
	if (count)
	{
		port_tag_profiles_baked_scratch_path(path, path_size);
		made = port_tag_profiles_baked_build(profiles, tags, count, path);
	}
	free(profiles);
	free(tags);
	if (made)
	{
		FILE *f = fopen(path, "rb");
		uint32_t low = 0x811C9DC5u, high = 0x9E3779B9u;
		uint8_t *chunk = (uint8_t *)malloc(0x40000u);
		size_t part;

		if (!f || !chunk)
			made = 0;
		while (f && chunk && (part = fread(chunk, 1, 0x40000u, f)) > 0)
		{
			size_t b;

			for (b = 0; b < part; b++)
			{
				low = (low ^ chunk[b]) * 16777619u;
				high = (high + chunk[b]) * 2654435761u;
			}
			*size += (uint32_t)part;
		}
		free(chunk);
		if (f)
			fclose(f);
		snprintf(id, id_size, "%08x%08x", (unsigned int)high, (unsigned int)low);
	}
	return (int)made;
}

/* a saved map's moves and deletes of the level's own objects, made in the
level loading's scenario, as a Custom Edition base's are in its file
(openforge_cache_builder.c's inplace_apply_default_object_edit): its placements
themselves, so a reset of the map (a match's start, a new round) places them
where the map has them, or not at all. Deleting the object once it was
placed did not last past the next reset */
static void forge_saved_default_edits_apply(struct scenario *scen, char const *text)
{
	static struct
	{
		size_t block;
		uint32_t size;
		uint32_t group;
	} const blocks[8] = {
		{ offsetof(struct scenario, scenery), 72u, 'scen' },
		{ offsetof(struct scenario, bipeds), 120u, 'bipd' },
		{ offsetof(struct scenario, vehicles), 120u, 'vehi' },
		{ offsetof(struct scenario, equipment), 40u, 'eqip' },
		{ offsetof(struct scenario, weapons), 92u, 'weap' },
		{ offsetof(struct scenario, machines), 64u, 'mach' },
		{ offsetof(struct scenario, controls), 64u, 'ctrl' },
		{ offsetof(struct scenario, light_fixtures), 88u, 'lifi' }
	};
	char const *cur = text;
	int line_index = 0, made = 0;

	memset(s_default_edit_in_scenario, 0, sizeof(s_default_edit_in_scenario));
	s_default_edit_in_scenario_count = 0;
	if (!scen || !text)
		return;
	while (cur && *cur && line_index < FORGE_MAX_DEFAULT_OBJECT_EDITS)
	{
		unsigned int grp = 0;
		int deleted = 0;
		float ox = 0.0f, oy = 0.0f, oz = 0.0f;
		float nx = 0.0f, ny = 0.0f, nz = 0.0f;
		float nyaw = 0.0f, npitch = 0.0f, nroll = 0.0f;

		if (!strncmp(cur, "DEFAULT_EDIT|", 13))
		{
			if (sscanf(cur + 13, "%u|%d|%f|%f|%f|%f|%f|%f|%f|%f|%f", &grp, &deleted, &ox, &oy, &oz, &nx, &ny, &nz, &nyaw,
					&npitch, &nroll) == 11)
			{
				uint8_t *best = NULL;
				int best_netgame = 0;
				float best_d2 = 36.0f;
				size_t b;
				long i;

				for (b = 0; b < sizeof(blocks) / sizeof(blocks[0]); b++)
				{
					struct tag_block const *block = (struct tag_block const *)((uint8_t const *)scen + blocks[b].block);

					if (grp != 0u && grp != blocks[b].group)
						continue;
					for (i = 0; block->address && i < block->count; i++)
					{
						uint8_t *element = (uint8_t *)block->address + (size_t)i * blocks[b].size;
						struct scenario_object_datum const *placement = (struct scenario_object_datum const *)element;
						float dx = placement->position.x - ox, dy = placement->position.y - oy, dz = placement->position.z - oz;
						float d2 = dx * dx + dy * dy + dz * dz;

						if (placement->palette_entry_index >= 0 && d2 < best_d2)
						{
							best_d2 = d2;
							best = element;
							best_netgame = 0;
						}
					}
				}
				if (grp == 0u || grp == 'eqip' || grp == 'itmc')
				{
					for (i = 0; scen->netgame_equipment.address && i < scen->netgame_equipment.count; i++)
					{
						struct scenario_netgame_equipment *equipment =
							(struct scenario_netgame_equipment *)scen->netgame_equipment.address + i;
						float dx = equipment->position.x - ox, dy = equipment->position.y - oy, dz = equipment->position.z - oz;
						float d2 = dx * dx + dy * dy + dz * dz;

						if (equipment->item_collection.index != NONE && d2 <= best_d2)
						{
							best_d2 = d2;
							best = (uint8_t *)equipment;
							best_netgame = 1;
						}
					}
				}
				if (best && !best_netgame)
				{
					struct scenario_object_datum *placement = (struct scenario_object_datum *)best;

					if (deleted)
						placement->palette_entry_index = NONE;
					else
					{
						placement->position.x = nx;
						placement->position.y = ny;
						placement->position.z = nz;
						placement->rotation.yaw = nyaw;
						placement->rotation.pitch = npitch;
						placement->rotation.roll = nroll;
					}
				}
				else if (best)
				{
					struct scenario_netgame_equipment *equipment = (struct scenario_netgame_equipment *)best;

					if (deleted)
					{
						memset(equipment->game_type, 0, sizeof(equipment->game_type));
						equipment->item_collection.index = NONE;
					}
					else
					{
						equipment->position.x = nx;
						equipment->position.y = ny;
						equipment->position.z = nz;
						equipment->facing = nyaw;
					}
				}
				if (best)
				{
					s_default_edit_in_scenario[line_index] = 1;
					made++;
				}
			}
			line_index++;
		}
		cur = strchr(cur, '\n');
		if (cur)
			cur++;
	}
	s_default_edit_in_scenario_count = line_index;
	if (made)
		error(_error_silent, "forge: %d of the saved map's %d edits of the level's own objects made in its scenario", made,
			line_index);
}

/* a saved map's spawns and flags, replacing the map's own in the level
loading's scenario (forge_3d_saved_markers_apply). A map saved before them
keeps the originals */
static void forge_saved_markers_apply(char const *text)
{
	struct forge_player_spawn_entry *spawns;
	struct forge_netgame_flag_entry *flags;
	int spawn_count = 0, flag_count = 0;
	int replace_spawns = (strstr(text, "PLAYER_SPAWNS_SAVED") != NULL) || (strstr(text, "\nSPAWN|") != NULL);
	int replace_flags = (strstr(text, "NETGAME_FLAGS_SAVED") != NULL) || (strstr(text, "\nNETGAME_FLAG|") != NULL);
	char const *cur = text;

	{
		extern void forge_3d_saved_markers_clear(void);

		forge_3d_saved_markers_clear();
	}
	/* (its seals its own volumes: forge_sections.c) */
	forge_sections_seals_saved(strstr(text, "SEALS_SAVED") != NULL);
	/* (its moves and deletes of the level's own objects) */
	forge_saved_default_edits_apply(forge_loading_scenario(), text);
	forge_ai_saved_parse(text);
	if (!replace_spawns && !replace_flags)
		return;
	spawns = (struct forge_player_spawn_entry *)calloc(FORGE_MAX_PLAYER_SPAWNS, sizeof(*spawns));
	flags = (struct forge_netgame_flag_entry *)calloc(FORGE_MAX_NETGAME_FLAGS, sizeof(*flags));
	while (spawns && flags && cur && *cur)
	{
		if (replace_spawns && !strncmp(cur, "PLAYER_SPAWN|", 13) && spawn_count < FORGE_MAX_PLAYER_SPAWNS)
		{
			struct forge_player_spawn_entry *sp = &spawns[spawn_count];
			int team = 0, bsp = 0, t0 = 0, t1 = 0, t2 = 0, t3 = 0;

			if (sscanf(cur + 13, "%f|%f|%f|%f|%d|%d|%d|%d|%d|%d", &sp->x, &sp->y, &sp->z, &sp->yaw, &team, &bsp,
					&t0, &t1, &t2, &t3) == 10 &&
				forge_valid_coord(sp->x) && forge_valid_coord(sp->y) && forge_valid_coord(sp->z) &&
				forge_valid_angle(sp->yaw))
			{
				sp->team_index = (int16_t)team;
				sp->bsp_index = (int16_t)bsp;
				sp->type0 = (int16_t)t0;
				sp->type1 = (int16_t)t1;
				sp->type2 = (int16_t)t2;
				sp->type3 = (int16_t)t3;
				spawn_count++;
			}
		}
		else if (replace_spawns && !strncmp(cur, "SPAWN|", 6) && spawn_count < FORGE_MAX_PLAYER_SPAWNS)
		{
			struct forge_player_spawn_entry *sp = &spawns[spawn_count];
			int steam = -1;
			unsigned int sgflags = 0;

			memset(sp, 0, sizeof(*sp));
			if (sscanf(cur + 6, "%f|%f|%f|%f|%d|%u", &sp->x, &sp->y, &sp->z, &sp->yaw, &steam, &sgflags) >= 5 &&
				forge_valid_coord(sp->x) && forge_valid_coord(sp->y) && forge_valid_coord(sp->z) &&
				forge_valid_angle(sp->yaw))
			{
				int smode = (sgflags & 1u) ? 1 : (sgflags & 2u) ? 2 : (sgflags & 4u) ? 3 :
					(sgflags & 8u) ? 4 : (sgflags & 16u) ? 5 : 12;
				if (steam == 2)
				{
					sp->team_index = 2;
					sp->type0 = 13;
					sp->type1 = (int16_t)smode;
				}
				else
				{
					sp->team_index = (int16_t)forge_clamp_int(steam, -1, 15);
					sp->type0 = (int16_t)smode;
				}
				spawn_count++;
			}
		}
		else if (replace_flags && !strncmp(cur, "NETGAME_FLAG|", 13) && flag_count < FORGE_MAX_NETGAME_FLAGS)
		{
			struct forge_netgame_flag_entry *nf = &flags[flag_count];
			int type = 0, usage = 0;

			if (sscanf(cur + 13, "%f|%f|%f|%f|%d|%d|%255[^\r\n]", &nf->x, &nf->y, &nf->z, &nf->yaw, &type, &usage,
					nf->weapon_group_path) >= 6 &&
				forge_valid_coord(nf->x) && forge_valid_coord(nf->y) && forge_valid_coord(nf->z) &&
				forge_valid_angle(nf->yaw))
			{
				nf->type = (int16_t)type;
				nf->usage_id = (int16_t)usage;
				flag_count++;
			}
		}
		/* (Firefight's flags are saved on lines of their own) */
		else if (replace_flags && !strncmp(cur, "FF_SPAWN|", 9) && flag_count < FORGE_MAX_NETGAME_FLAGS)
		{
			struct forge_netgame_flag_entry *nf = &flags[flag_count];
			int usage = 0;

			if (sscanf(cur + 9, "%f|%f|%f|%f|%d", &nf->x, &nf->y, &nf->z, &nf->yaw, &usage) == 5)
			{
				nf->type = FORGE_NETGAME_FLAG_FIREFIGHT_SPAWN;
				nf->usage_id = (int16_t)usage;
				flag_count++;
			}
		}
		cur = strchr(cur, '\n');
		if (cur)
			cur++;
	}
	if (spawns && flags)
		forge_3d_saved_markers_apply(forge_loading_scenario(), spawns, spawn_count, replace_spawns, flags, flag_count,
			replace_flags);
	free(spawns);
	free(flags);
}

/* the map of Forge's pack a tag is read from, as its palette has it */
int forge_campaign_tag_map(uint32_t group_tag, char const *path, char *map, size_t map_size)
{
	long pack = port_tag_packs_find(FORGE_PACK);
	uint32_t palette_group = group_tag == 'actv' ? FORGE_GROUP_AI_SPAWN : group_tag;
	int i;

	for (i = 0; pack >= 0 && i < g_forge.catalog_count; i++)
	{
		struct forge_catalog_entry const *entry = &g_forge.catalog[i];

		if (entry->group_tag == palette_group && entry->pad && !_stricmp(entry->tag_path, path))
		{
			snprintf(map, map_size, "%s", port_tag_packs_map(pack, (long)entry->pad - 1));
			return 1;
		}
	}
	return 0;
}

/* the scenario of the level loading, for what runs as its tags load
(openforge_hooks.c's forge_campaign_level_strip) */
struct scenario *forge_level_loading_scenario(void)
{
	return forge_loading_scenario();
}

/* the level loading is a multiplayer map's (the game's global scenario is not
set yet) */
int forge_level_loading_multiplayer(void)
{
	struct scenario *scen = forge_loading_scenario();

	return scen && scen->type == _scenario_type_multiplayer;
}

static void forge_SyncScenarioTagsWithLoadedMap(void)
{
	int r, w = 0;
	long total = 0, i;
	int ai_map = forge_ai_map_editable();
	struct forge_cache_file_tag_instance *instances;

	/* 1. Strip any transient map-local entries (source_cache_id == 0) from previous map loads */
	for (r = 0; r < g_forge.catalog_count; r++)
	{
		if (g_forge.catalog[r].source_cache_id != 0)
		{
			if (w != r)
				g_forge.catalog[w] = g_forge.catalog[r];
			w++;
		}
	}
	g_forge.catalog_count = w;

	/* 2. Scan the loaded map's tag instances and append uncached object tags with source_cache_id = 0 ("[MAP] ...") */
	instances = (struct forge_cache_file_tag_instance *)cache_files_tag_instances(&total);
	if (!instances || total <= 0)
		return;

	for (i = 0; i < total; i++)
	{
		uint32_t grp = instances[i].group_tag;
		char const *tpath = instances[i].name;
		uint8_t cat_id;
		int k, exists = 0;

		if (!tpath || !tpath[0] || !instances[i].base_address)
			continue;
		if (_strnicmp(tpath, "forge\\markers\\", 14) == 0 ||
		    _strnicmp(tpath, "forge/markers/", 14) == 0)
		{
			continue;
		}

		if (grp == 'effe')
		{
			if (!is_forge_effect_spot_tag(grp, tpath))
				continue;
			cat_id = _forge_cat_effects;
		}
		else if (grp == 'deca')
		{
			cat_id = _forge_cat_decals;
		}
		else if (grp == 'weap')
		{
			if (is_excluded_weapon_or_equipment_tag(tpath))
				continue;
			cat_id = _forge_cat_weapons;
		}
		else if (grp == 'eqip' || grp == 'garb')
		{
			if (is_excluded_weapon_or_equipment_tag(tpath))
				continue;
			cat_id = _forge_cat_equipment;
		}
		else if (grp == 'vehi')
		{
			cat_id = _forge_cat_vehicles;
		}
		else if (grp == 'lifi')
		{
			cat_id = _forge_cat_lights;
		}
		else if (grp == 'actv')
		{
			/* (placed as a spawn: a vehicle's gunner is not one to place) */
			if (!ai_map || !strncmp(tpath, "vehicles\\", 9))
				continue;
			grp = FORGE_GROUP_AI_SPAWN;
			cat_id = _forge_cat_ai_squads;
		}
		else if (grp == 'mach' || grp == 'ctrl')
		{
			cat_id = is_forge_light_beacon_emitter_tag(grp, tpath)
				? _forge_cat_lights
				: _forge_cat_barriers_devices;
		}
		else if (grp == 'scen')
		{
			if (is_forge_particle_emitter_tag(grp, tpath))
				cat_id = _forge_cat_effects;
			else if (is_excluded_scenery_or_effect_tag(tpath))
				continue;
			else
				cat_id = is_forge_light_beacon_emitter_tag(grp, tpath)
					? _forge_cat_lights
					: _forge_cat_scenery;
		}
		else
		{
			continue;
		}

		if ((instances[i].group_tag == 'bipd' || instances[i].group_tag == 'vehi' ||
			 instances[i].group_tag == 'weap' || instances[i].group_tag == 'eqip' ||
			 instances[i].group_tag == 'scen' || instances[i].group_tag == 'mach' ||
			 instances[i].group_tag == 'ctrl' || instances[i].group_tag == 'lifi') &&
			!forge_validate_safe_object_tag((int32_t)instances[i].tag_index))
		{
			continue;
		}

		/* (a split tab's MAP folder has all of the map's own, the pack's
		too, but not those the props or a profile copied in; any other tab
		a tag once) */
		for (k = 0; k < g_forge.catalog_count; k++)
		{
			if (g_forge.catalog[k].group_tag == grp &&
			    _stricmp(g_forge.catalog[k].tag_path, tpath) == 0 &&
			    (!forge_catalog_category_split(cat_id) ||
			     (g_forge.catalog[k].origin != _forge_origin_campaign && g_forge.catalog[k].origin != _forge_origin_map)))
			{
				exists = 1;
				break;
			}
		}
		if (!exists && g_forge.catalog_count < FORGE_MAX_CATALOG_ENTRIES)
		{
			s_catalog_origin = _forge_origin_map;
			add_catalog_entry(grp, cat_id, 0, tpath,
				grp == FORGE_GROUP_AI_SPAWN || forge_catalog_category_split(cat_id) ? "" : "[MAP]");
		}
	}
	/* Dropped .ocetags packages & Loose HEK 'blam' tags folder auto-import */
	s_catalog_origin = _forge_origin_custom;
	forge_scan_ocetags_folders_into_catalog();
	{
		int blam_cnt = openforge_blam_scan_folders();
		int bi;
		for (bi = 0; bi < blam_cnt; bi++)
		{
			struct openforge_blam_entry const *be = openforge_blam_entry_get(bi);
			char lbl[128];
			char const *leaf;
			if (!be || !openforge_blam_is_placeable_group(be->group_tag))
				continue;
			leaf = strrchr(be->tag_path, '\\');
			leaf = leaf ? (leaf + 1) : be->tag_path;
			snprintf(lbl, sizeof(lbl), "[BLAM] %s", leaf);
			add_catalog_entry(
				be->group_tag,
				openforge_blam_category_for_group(be->group_tag),
				2,
				be->tag_path,
				lbl);
		}
	}

	s_catalog_origin = _forge_origin_builtin;
	forge_catalog_folders_rebuild();
}

static void normalize_hud_placement_at(uint8_t *placement, int halve_offset, int halve_scale)
{
	if (!placement)
		return;
	if (halve_offset)
	{
		int16_t ox = *(int16_t *)(placement + 0x00);
		int16_t oy = *(int16_t *)(placement + 0x02);
		*(int16_t *)(placement + 0x00) = (int16_t)(ox / 2);
		*(int16_t *)(placement + 0x02) = (int16_t)(oy / 2);
	}
	if (halve_scale)
	{
		float sx = *(float *)(placement + 0x04);
		float sy = *(float *)(placement + 0x08);
		if (sx == 0.0f)
			sx = 0.5f;
		else if (sx > 0.6f)
			sx *= 0.5f;
		if (sy == 0.0f)
			sy = 0.5f;
		else if (sy > 0.6f)
			sy *= 0.5f;
		*(float *)(placement + 0x04) = sx;
		*(float *)(placement + 0x08) = sy;
		/* Clear _hud_use_high_resolution_scale_bit (bit 2) so placement is not halved twice */
		*(uint16_t *)(placement + 0x0C) &= (uint16_t)~(1u << 2);
	}
}

static int static_hud_element_follows_zoom(uint8_t const *static_elem)
{
	int32_t ov_count;
	uint8_t const *ov_elems;
	int32_t oi;

	if (!static_elem)
		return 0;
	/* multitexture_overlays tag_block is at +0x58 inside static_hud_element_definition (stride 0x1E0) */
	ov_count = *(int32_t const *)(static_elem + 0x58);
	ov_elems = (uint8_t const *)(uintptr_t)(*(uint32_t const *)(static_elem + 0x5C));
	if (ov_count <= 0 || ov_count > 32 || !ov_elems)
		return 0;
	for (oi = 0; oi < ov_count; oi++)
	{
		uint8_t const *ov = ov_elems + (uint32_t)oi * 0x1E0u;
		int32_t fn_count = *(int32_t const *)(ov + 0x154u);
		uint8_t const *fn_elems = (uint8_t const *)(uintptr_t)(*(uint32_t const *)(ov + 0x158u));
		int32_t fi;
		if (fn_count <= 0 || fn_count > 32 || !fn_elems)
			continue;
		for (fi = 0; fi < fn_count; fi++)
		{
			uint8_t const *eff = fn_elems + (uint32_t)fi * 0xDCu;
			int16_t source = *(int16_t const *)(eff + 0x44u);
			if (source == 7 /* _hud_multitexture_overlay_effector_source_zoom_level */)
				return 1;
		}
	}
	return 0;
}

static int hud_tag_ref_is_fullscreen_scope_mask(
	struct forge_cache_file_tag_instance const *instances,
	long total,
	uint8_t const *tag_ref_ptr)
{
	int32_t ref_idx;
	uint32_t abs_idx;
	uint8_t const *bitm_base;
	int32_t b_cnt;
	uint8_t const *b_elems;

	if (!instances || !tag_ref_ptr)
		return 0;
	ref_idx = *(int32_t const *)(tag_ref_ptr + 0x0C);
	if (ref_idx == NONE)
		return 0;
	abs_idx = (uint32_t)ref_idx & 0xFFFFu;
	if ((long)abs_idx >= total || instances[abs_idx].group_tag != 'bitm' || !instances[abs_idx].base_address)
		return 0;
	bitm_base = (uint8_t const *)instances[abs_idx].base_address;
	b_cnt = *(int32_t const *)(bitm_base + 0x60u);
	b_elems = (uint8_t const *)(uintptr_t)(*(uint32_t const *)(bitm_base + 0x64u));
	if (b_cnt > 0 && b_cnt <= 64 && b_elems)
	{
		uint16_t w = *(uint16_t const *)(b_elems + 0x04u);
		uint16_t h = *(uint16_t const *)(b_elems + 0x06u);
		if (w >= 512u && h >= 512u)
			return 1;
	}
	return 0;
}

int forge_is_mcc_hud_active(void)
{
	return s_mcc_hud_active;
}

void forge_normalize_mcc_hud_tags(void)
{
	long total = 0, i;
	struct forge_cache_file_tag_instance *instances;
	int mcc_detected = 0;

	s_mcc_hud_active = 0;
	instances = (struct forge_cache_file_tag_instance *)cache_files_tag_instances(&total);
	if (!instances || total <= 0)
		return;

	/* 1. Detect MCC 2x HUD on hud# tags EXCLUDING ui\hud\counter (which is 24/18 on all stock maps) */
	for (i = 0; i < total; i++)
	{
		if (instances[i].group_tag == 'hud#' && instances[i].base_address && instances[i].name)
		{
			uint8_t const *p;
			int8_t char_w, scr_w;
			if (_stricmp(instances[i].name, "ui\\hud\\counter") == 0 ||
			    _stricmp(instances[i].name, "ui/hud/counter") == 0)
			{
				continue;
			}
			p = (uint8_t const *)instances[i].base_address;
			char_w = *(int8_t const *)(p + 0x10);
			scr_w  = *(int8_t const *)(p + 0x11);
			if (char_w >= 20 || scr_w >= 16)
			{
				mcc_detected = 1;
				break;
			}
		}
	}

	if (!mcc_detected)
		return;

	s_mcc_hud_active = 1;

	/* 2. Normalize non-counter hud#, hudg, wphi, grhi, and unhi tags */
	for (i = 0; i < total; i++)
	{
		uint32_t grp = instances[i].group_tag;
		uint8_t *base = (uint8_t *)instances[i].base_address;
		if (!base)
			continue;

		if (grp == 'hud#')
		{
			int8_t char_w, scr_w, x_off, y_off, dec_w, col_w;
			if (instances[i].name &&
			    (_stricmp(instances[i].name, "ui\\hud\\counter") == 0 ||
			     _stricmp(instances[i].name, "ui/hud/counter") == 0))
			{
				continue;
			}
			char_w = *(int8_t *)(base + 0x10);
			scr_w  = *(int8_t *)(base + 0x11);
			if (char_w >= 20 || scr_w >= 16)
			{
				x_off = *(int8_t *)(base + 0x12);
				y_off = *(int8_t *)(base + 0x13);
				dec_w = *(int8_t *)(base + 0x14);
				col_w = *(int8_t *)(base + 0x15);
				*(int8_t *)(base + 0x10) = (int8_t)(((int)char_w + 1) / 2);
				*(int8_t *)(base + 0x11) = (int8_t)(((int)scr_w + 1) / 2);
				*(int8_t *)(base + 0x12) = (int8_t)((int)x_off / 2);
				*(int8_t *)(base + 0x13) = (int8_t)((int)y_off / 2);
				*(int8_t *)(base + 0x14) = (int8_t)(((int)dec_w + 1) / 2);
				*(int8_t *)(base + 0x15) = (int8_t)(((int)col_w + 1) / 2);
			}
		}
		else if (grp == 'hudg')
		{
			int32_t btn_cnt, bi;
			uint8_t *btn_elems;
			float ms_scale;

			/* messaging.placement (+0x024) */
			normalize_hud_placement_at(base + 0x024, 1, 1);
			/* messaging.button_icons (+0x0A8, stride 0x10) */
			btn_cnt = *(int32_t *)(base + 0x0A8);
			btn_elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x0AC));
			if (btn_cnt > 0 && btn_cnt <= 64 && btn_elems)
			{
				for (bi = 0; bi < btn_cnt; bi++)
				{
					uint8_t *ic = btn_elems + (uint32_t)bi * 0x10u;
					*(int16_t *)(ic + 0x02) = (int16_t)(*(int16_t *)(ic + 0x02) / 2);
					*(int16_t *)(ic + 0x04) = (int16_t)(*(int16_t *)(ic + 0x04) / 2);
					*(int16_t *)(ic + 0x06) = (int16_t)(*(int16_t *)(ic + 0x06) / 2);
				}
			}
			/* waypoint offsets (+0x120..+0x12C) */
			*(float *)(base + 0x120) *= 0.5f;
			*(float *)(base + 0x124) *= 0.5f;
			*(float *)(base + 0x128) *= 0.5f;
			*(float *)(base + 0x12C) *= 0.5f;
			/* defaults.motion_sensor_scale (+0x2D8) */
			ms_scale = *(float *)(base + 0x2D8);
			if (ms_scale > 0.6f)
				*(float *)(base + 0x2D8) = ms_scale * 0.5f;
			/* damage_indicators offsets (+0x310..+0x316) */
			*(int16_t *)(base + 0x310) = (int16_t)(*(int16_t *)(base + 0x310) / 2);
			*(int16_t *)(base + 0x312) = (int16_t)(*(int16_t *)(base + 0x312) / 2);
			*(int16_t *)(base + 0x314) = (int16_t)(*(int16_t *)(base + 0x314) / 2);
			*(int16_t *)(base + 0x316) = (int16_t)(*(int16_t *)(base + 0x316) / 2);
		}
		else if (grp == 'wphi')
		{
			int32_t cnt, k;
			uint8_t *elems;

			/* statics (+0x60, stride 0xB4, static_element at +0x24) */
			cnt = *(int32_t *)(base + 0x60);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x64));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
				{
					uint8_t *st = elems + (uint32_t)k * 0xB4u + 0x24u;
					if (!static_hud_element_follows_zoom(st))
						normalize_hud_placement_at(st, 1, 1);
				}
			}
			/* meters (+0x6C, stride 0xB4, meter_element at +0x24) */
			cnt = *(int32_t *)(base + 0x6C);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x70));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
					normalize_hud_placement_at(elems + (uint32_t)k * 0xB4u + 0x24u, 1, 1);
			}
			/* numbers (+0x78, stride 0xA0, number_element at +0x24) */
			cnt = *(int32_t *)(base + 0x78);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x7C));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
				{
					uint8_t *num_el = elems + (uint32_t)k * 0xA0u + 0x24u;
					uint8_t num_flags = *(uint8_t *)(num_el + 0x45u);
					if (!(num_flags & (1u << 1))) /* skip _hud_number_show_only_when_zoomed_bit */
						normalize_hud_placement_at(num_el, 1, 0);
				}
			}
			/* crosshairs (+0x84, stride 0x68; bitmap at +0x24, items at +0x34 stride 0x6C) */
			cnt = *(int32_t *)(base + 0x84);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x88));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
				{
					uint8_t *ch = elems + (uint32_t)k * 0x68u;
					int32_t icnt = *(int32_t *)(ch + 0x34u);
					uint8_t *ielems = (uint8_t *)(uintptr_t)(*(uint32_t *)(ch + 0x38u));
					int32_t ii;
					if (hud_tag_ref_is_fullscreen_scope_mask(instances, total, ch + 0x24u))
						continue;
					if (icnt > 0 && icnt <= 64 && ielems)
					{
						for (ii = 0; ii < icnt; ii++)
							normalize_hud_placement_at(ielems + (uint32_t)ii * 0x6Cu, 1, 1);
					}
				}
			}
			/* overlays (+0x90, stride 0x68; items at +0x34 stride 0x88) */
			cnt = *(int32_t *)(base + 0x90);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x94));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
				{
					uint8_t *ov = elems + (uint32_t)k * 0x68u;
					int32_t icnt = *(int32_t *)(ov + 0x34u);
					uint8_t *ielems = (uint8_t *)(uintptr_t)(*(uint32_t *)(ov + 0x38u));
					int32_t ii;
					if (icnt > 0 && icnt <= 64 && ielems)
					{
						for (ii = 0; ii < icnt; ii++)
							normalize_hud_placement_at(ielems + (uint32_t)ii * 0x88u, 1, 1);
					}
				}
			}
			/* messaging_icon (+0x13C) */
			*(int16_t *)(base + 0x13C + 0x02) = (int16_t)(*(int16_t *)(base + 0x13C + 0x02) / 2);
			*(int16_t *)(base + 0x13C + 0x04) = (int16_t)(*(int16_t *)(base + 0x13C + 0x04) / 2);
			*(int16_t *)(base + 0x13C + 0x06) = (int16_t)(*(int16_t *)(base + 0x13C + 0x06) / 2);
		}
		else if (grp == 'grhi')
		{
			int32_t icnt, ii;
			uint8_t *ielems;

			/* background.placement (+0x024) */
			normalize_hud_placement_at(base + 0x024, 1, 1);
			/* grenade_count_panel.background.placement (+0x08C) */
			normalize_hud_placement_at(base + 0x08C, 1, 1);
			/* grenade_count_panel.numbers.placement (+0x0F4) */
			normalize_hud_placement_at(base + 0x0F4, 1, 0);
			/* overlays.items (+0x15C, stride 0x88) */
			icnt = *(int32_t *)(base + 0x15C);
			ielems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x160));
			if (icnt > 0 && icnt <= 64 && ielems)
			{
				for (ii = 0; ii < icnt; ii++)
					normalize_hud_placement_at(ielems + (uint32_t)ii * 0x88u, 1, 1);
			}
		}
		else if (grp == 'unhi')
		{
			int32_t cnt, k;
			uint8_t *elems;

			/* Exact struct unit_hud_interface_definition offsets (from unit_hud_interface_definition.h): */
			normalize_hud_placement_at(base + 0x024, 1, 1); /* background.placement */
			normalize_hud_placement_at(base + 0x08C, 1, 1); /* shield_meter.background.placement */
			normalize_hud_placement_at(base + 0x0F4, 1, 1); /* shield_meter.meter.placement */
			normalize_hud_placement_at(base + 0x17C, 1, 1); /* health_meter.background.placement */
			normalize_hud_placement_at(base + 0x1E4, 1, 1); /* health_meter.meter.placement */
			normalize_hud_placement_at(base + 0x26C, 1, 1); /* motion_sensor.background.placement */
			normalize_hud_placement_at(base + 0x2D4, 1, 1); /* motion_sensor.foreground.placement */
			normalize_hud_placement_at(base + 0x35C, 1, 1); /* blip_placement */

			/* auxilary_panel.auxilary_overlays (tag_block at +0x3A4, stride 0x84, placement at +0x00) */
			cnt = *(int32_t *)(base + 0x3A4);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x3A8));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
					normalize_hud_placement_at(elems + (uint32_t)k * 0x84u, 1, 1);
			}

			/* auxilary_meters (tag_block at +0x3CC, stride 0x144, panel.background at +0x14, panel.meter at +0x7C) */
			cnt = *(int32_t *)(base + 0x3CC);
			elems = (uint8_t *)(uintptr_t)(*(uint32_t *)(base + 0x3D0));
			if (cnt > 0 && cnt <= 64 && elems)
			{
				for (k = 0; k < cnt; k++)
				{
					uint8_t *am = elems + (uint32_t)k * 0x144u;
					normalize_hud_placement_at(am + 0x14u, 1, 1);
					normalize_hud_placement_at(am + 0x7Cu, 1, 1);
				}
			}
		}
	}
}

void forge_load_saved_map_state_if_present(char const *map_name)
{
	char const *slash;
	char leaf[64];
	char map_path[512];
	char txt_path[512];
	FILE *f;

	{
		char const *active_map = forge_get_active_map_name();
		if (active_map && active_map[0])
			map_name = active_map;
	}
	if (!map_name || !map_name[0])
		return;

	/* Auto-populate uncached local map tags ([MAP]) into the Forge palette and normalize MCC 2x HUD tags */
	forge_runtime_init();
	forge_SyncScenarioTagsWithLoadedMap();
	forge_normalize_mcc_hud_tags();

	/* Patch any baked vehicles and custom scenery/devices/lights in the loaded map so vehicle seats and long-distance LOD rendering work.
	 * Never a campaign level's: Forge plays only multiplayer maps, and this runs for every level that loads. On a
	 * campaign level it renamed seat 0 of every vehicle to "W-driver" - b30_evolved's insertion Pelican's
	 * "P-riderLF", so (unit_enter_vehicle (player0) insertion_pelican_1 "p-riderlf") found no seat and the
	 * player was left on the beach - and changed its lights and scenery too */
	if (!global_scenario_try_and_get() || global_scenario_try_and_get()->type != 0 /* _scenario_type_solo */)
	{
		long tag_cnt = 0, ti;
		struct forge_cache_file_tag_instance *instances =
			(struct forge_cache_file_tag_instance *)cache_files_tag_instances(&tag_cnt);
		if (instances && tag_cnt > 0)
		{
			for (ti = 0; ti < tag_cnt; ti++)
			{
				uint32_t g = (uint32_t)instances[ti].group_tag;
				if (!instances[ti].base_address)
					continue;
				if (g == 'vehi')
					patch_vehicle_tag_for_player_driving(instances[ti].tag_index, instances[ti].name);
				else if (g == 'scen' || g == 'mach' || g == 'lifi' || g == 'ctrl')
					patch_forge_device_and_light_tag_runtime(instances[ti].tag_index, g, instances[ti].name);
			}
		}
		if (object_header_data)
		{
			unsigned long scen_mask =
				_object_mask_scenery |
				_object_mask_machine |
				_object_mask_control |
				_object_mask_light_fixture;
			long o_idx;
			for (o_idx = data_next_index(object_header_data, NONE);
				 o_idx != NONE;
				 o_idx = data_next_index(object_header_data, o_idx))
			{
				struct object_datum *obj = (struct object_datum *)object_try_and_get_and_verify_type(o_idx, scen_mask);
				if (obj && obj->definition_index != NONE)
				{
					uint8_t const *obuf = (uint8_t const *)object_definition_get(obj->definition_index);
					if (obuf)
					{
						float def_br = *(float const *)(obuf + 0x04u);
						if (obj->object.bounding_sphere_radius < def_br)
							obj->object.bounding_sphere_radius = def_br;
					}
				}
			}
		}
	}

	/* Clients receive the live Forge object state from the Host via !FH: / !FM: / !FD: packets */
	if (game_connection() == _game_connection_network_client)
		return;

	{
		extern char const *forge_sidecar_get_selected_leaf(void);
		if (!forge_runtime_owns_sidecar() && forge_sidecar_get_selected_leaf()[0] != '\0')
			return;
	}

	slash = strrchr(map_name, '\\');
	if (!slash)
		slash = strrchr(map_name, '/');
	snprintf(leaf, sizeof(leaf), "%s", slash ? (slash + 1) : map_name);

	/* 0. Pending PR #793 .txt sidecar selected from Edit Maps or dedicated server */
	if ((s_pending_sidecar_leaf[0] != '\0' || halo_server_mode()) &&
		forge_validate_map_leaf(s_pending_sidecar_leaf[0] ? s_pending_sidecar_leaf : leaf))
	{
		char const *sc_leaf = s_pending_sidecar_leaf[0] ? s_pending_sidecar_leaf : leaf;
		size_t ssz = 0;
		int used_prev = 0;
		char *sbuf = forge_load_verified_sidecar_with_fallback(sc_leaf, &ssz, &used_prev);
		if (sbuf)
		{
			forge_runtime_init();
			snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", sc_leaf);
			g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
			g_forge.has_saved_map_once = 1;
			openforge_autosave_unlock_clean();
			parse_forge_state_text_buffer(sbuf, sc_leaf);
			free(sbuf);
			s_pending_sidecar_leaf[0] = '\0';
			if (used_prev)
				forge_set_status("Warning: '%s.txt' failed checksum; loaded '.prev' backup!", g_forge.save_map_name);
			return;
		}
		if (s_pending_sidecar_leaf[0])
		{
			forge_set_status("Warning: Sidecar '%s.txt' failed checksum or could not load", sc_leaf);
			s_pending_sidecar_leaf[0] = '\0';
		}
	}

	/* 1. Read embedded [OpenForge Map] / [ForgeState] directly from .map header (0x1E4 / 0x1E8)
	(the map's file as the game finds it, as forge_saved_map and the bake do:
	in a Map Manager folder of custom_maps too, whose maps were played with
	none of their objects. An MCC map's level, Forge's own in mcc_maps\forge:
	its file, and nothing beside) */
	f = forge_saved_map_open(map_name);
	if (!f && !mcc_level_name(map_name))
	{
		snprintf(map_path, sizeof(map_path), "custom_maps/%s.map", leaf);
		f = fopen(map_path, "rb");
	}
	if (!f && !mcc_level_name(map_name))
	{
		static char const *const state_map_cands[] = {
			"OpenForge/maps/%s.map",
			"OpenForge/maps/%s/%s.map",
			"forge_maps/%s.map",
			"forge_maps/%s/%s.map"
		};
		int ci;
		for (ci = 0; ci < 4 && !f; ci++)
		{
			if (strstr(state_map_cands[ci], "%s/%s"))
				snprintf(map_path, sizeof(map_path), state_map_cands[ci], leaf, leaf);
			else
				snprintf(map_path, sizeof(map_path), state_map_cands[ci], leaf);
			f = fopen(map_path, "rb");
		}
	}
	if (f)
	{
		uint8_t hdr[0x200];
		if (fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr))
		{
			uint32_t state_off = 0, state_sz = 0, sig = 0;
			memcpy(&state_off, hdr + 0x1E4u, 4);
			memcpy(&state_sz, hdr + 0x1E8u, 4);
			memcpy(&sig, hdr + 0x1FCu, 4);
			if (sig == 0x464C4731u)
			{
				forge_runtime_init();
				snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", leaf);
				g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
				g_forge.has_saved_map_once = 1;
				openforge_autosave_unlock_clean();
				if (state_off >= 0x800u && state_sz > 0 && state_sz < 4u * 1024u * 1024u)
				{
					char *buf = (char *)malloc(state_sz + 1u);
					if (buf)
					{
						if (fseek(f, (long)state_off, SEEK_SET) == 0 && fread(buf, 1, state_sz, f) == state_sz)
						{
							buf[state_sz] = 0;
							if (forge_sidecar_verify_checksum(buf, state_sz))
								parse_forge_state_text_buffer(buf, leaf);
							else
								forge_set_status("Warning: Embedded map state CRC32 mismatch");
							free(buf);
							fclose(f);
							return;
						}
						free(buf);
					}
				}
			}
		}
		fclose(f);
	}

	/* Load full Studio state (Tag GC, Env Studio, Mission Studio, Variants, Volumes, AI Routes, Map Settings, Bookmarks, Locks) from companion .ofproj */
	{
		char proj_path[560];
		char *proj_txt = forge_read_sidecar_ofproj_text(map_name, proj_path, sizeof(proj_path));
		if (proj_txt)
		{
			free(proj_txt);
			forge_runtime_init();
			snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", leaf);
			g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
			g_forge.has_saved_map_once = 1;
			openforge_autosave_unlock_clean();
			openforge_baker_load_ofproj_studio_state(proj_path);
		}
	}

	/* 2. Legacy / sidecar fallback for maps saved as .txt (including .prev recovery on bad CRC) */
	if (mcc_level_name(map_name))
		return;
	snprintf(txt_path, sizeof(txt_path), "OpenForge/maps/%s/%s.txt", leaf, leaf);
	f = fopen(txt_path, "rb");
	if (!f)
	{
		snprintf(txt_path, sizeof(txt_path), "forge_maps/%s/%s.txt", leaf, leaf);
		f = fopen(txt_path, "rb");
	}
	if (!f)
	{
		snprintf(txt_path, sizeof(txt_path), "custom_maps/%s.txt", leaf);
		f = fopen(txt_path, "rb");
	}
	if (f)
	{
		long sz;
		int loaded_ok = 0;
		fseek(f, 0, SEEK_END);
		sz = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (sz > 0 && sz < 4 * 1024 * 1024)
		{
			char *buf = (char *)malloc((size_t)sz + 1u);
			if (buf)
			{
				size_t rd = fread(buf, 1, (size_t)sz, f);
				buf[rd] = 0;
				if (forge_sidecar_verify_checksum(buf, rd))
				{
					parse_forge_state_text_buffer(buf, leaf);
					loaded_ok = 1;
				}
				free(buf);
			}
		}
		fclose(f);
		if (!loaded_ok && forge_validate_map_leaf(leaf))
		{
			size_t psz = 0;
			int used_prev = 0;
			char *pbuf = forge_load_verified_sidecar_with_fallback(leaf, &psz, &used_prev);
			if (pbuf)
			{
				parse_forge_state_text_buffer(pbuf, leaf);
				free(pbuf);
				if (used_prev)
					forge_set_status("Warning: '%s.txt' failed checksum; loaded '.prev' backup!", leaf);
			}
		}
	}
}

/*
 * MONITOR ("characters\monitor\monitor") & NATIVE MODEL RENDERER
 * - Renders 343 Guilty Spark ("characters\monitor\monitor") and 3D Spawn Menu
 *   previews directly through OpenCE's native orig_render_model!
*/

/* the next draw_native_object_model_at's colors and armor, as the tag's (not a
real object's, which has its own): set by forge_model_look_use, gone once drawn */
static struct
{
	int active;
	float colors[4][3];
	int colored[4];
	short forced_shader;
	int hide_plasma_shield;
} s_model_look;

static void forge_model_look_use(long object_definition, char const *actor_path)
{
	forge_model_look_get(object_definition, actor_path, s_model_look.colors, s_model_look.colored,
		&s_model_look.forced_shader);
	s_model_look.active = 1;
}

static int draw_native_object_model_at(
	long obj_def_idx,
	long unique_id,
	void const *lighting_ptr,
	union real_point3d const *pos,
	union real_vector3d const *forward,
	union real_vector3d const *up,
	int is_monitor,
	int is_preview,
	unsigned long flags)
{
	uint8_t const *obj_def;
	float radius;
	long model_idx;
	struct model const *mdef;
	struct real_matrix4x3 node_matrices[64];
	static struct render_lighting studio_lighting;
	struct render_lighting const *use_lighting;
	static union real_rgb_color change_colors_mon[4];
	static union real_rgb_color change_colors_std[4];
	static real function_values[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	union real_rgb_color *change_colors = is_monitor ? change_colors_mon : change_colors_std;
	union real_point3d draw_centroid = *pos;
	int node_count, n;

	if (obj_def_idx == NONE)
		return 0;
	obj_def = (uint8_t const *)tag_get(tag_get_group_tag(obj_def_idx), obj_def_idx);
	if (!obj_def)
		return 0;

	radius = *(float const *)(obj_def + 0x04u);
	if (!(radius > 0.1f && radius < 100.0f))
		radius = 1.5f;

	model_idx = *(int32_t const *)(obj_def + 0x34u);
	if (model_idx == NONE)
		return 0;
	mdef = (struct model const *)tag_get('mode', model_idx);
	if (!mdef)
		return 0;

	node_count = (int)mdef->nodes.count;
	if (node_count <= 0)
		return 0;
	if (node_count > 64)
		node_count = 64;

	memset(node_matrices, 0, sizeof(node_matrices));
	if (is_preview)
	{
		float preview_scale = 0.52f / ((radius > 0.15f) ? radius : 0.52f);
		struct real_matrix4x3 scale_pos_mat;
		if (preview_scale < 0.035f) preview_scale = 0.035f;
		if (preview_scale > 1.35f) preview_scale = 1.35f;

		model_get_node_matrices(mdef, node_matrices, global_origin3d, forward, up);
		matrix4x3_from_point_and_vectors(&scale_pos_mat, pos, global_forward3d, global_up3d);
		scale_pos_mat.scale = preview_scale;
		for (n = 0; n < node_count; n++)
		{
			struct real_matrix4x3 tmp = node_matrices[n];
			matrix4x3_multiply(&scale_pos_mat, &tmp, &node_matrices[n]);
		}
		radius *= preview_scale;
	}
	else if (is_monitor)
	{
		union real_point3d mpos = *pos;
		struct real_matrix4x3 scale_pos_mat;
		float mon_scale = (is_monitor >= 2) ? 0.90f : 1.35f;
		mpos.z += 0.55f;
		draw_centroid = mpos;
		model_get_node_matrices(mdef, node_matrices, global_origin3d, forward, up);
		matrix4x3_from_point_and_vectors(&scale_pos_mat, &mpos, global_forward3d, global_up3d);
		scale_pos_mat.scale = mon_scale;
		for (n = 0; n < node_count; n++)
		{
			struct real_matrix4x3 tmp = node_matrices[n];
			matrix4x3_multiply(&scale_pos_mat, &tmp, &node_matrices[n]);
		}
		radius *= mon_scale;
	}
	else
	{
		model_get_node_matrices(mdef, node_matrices, pos, forward, up);
	}

	if (is_monitor == 1)
	{
		change_colors[0].red = 0.28f;
		change_colors[0].green = 0.72f;
		change_colors[0].blue = 1.0f;
		change_colors[1].red = 0.65f;
		change_colors[1].green = 0.90f;
		change_colors[1].blue = 1.0f;
	}
	else if (is_monitor == 2)
	{
		change_colors[0].red = 0.78f;
		change_colors[0].green = 0.80f;
		change_colors[0].blue = 0.84f;
		change_colors[1].red = 0.95f;
		change_colors[1].green = 0.80f;
		change_colors[1].blue = 0.30f;
	}
	else if (is_monitor >= 3)
	{
		change_colors[0].red = 1.0f;
		change_colors[0].green = 0.76f;
		change_colors[0].blue = 0.16f;
		change_colors[1].red = 1.0f;
		change_colors[1].green = 0.90f;
		change_colors[1].blue = 0.40f;
	}
	else
	{
		change_colors[0].red = 0.85f;
		change_colors[0].green = 0.85f;
		change_colors[0].blue = 0.85f;
		change_colors[1].red = 0.75f;
		change_colors[1].green = 0.75f;
		change_colors[1].blue = 0.75f;
	}
	change_colors[2] = change_colors[0];
	change_colors[3] = change_colors[1];
	if (s_model_look.active)
	{
		for (n = 0; n < 4; n++)
		{
			if (s_model_look.colored[n])
			{
				change_colors[n].red = s_model_look.colors[n][0];
				change_colors[n].green = s_model_look.colors[n][1];
				change_colors[n].blue = s_model_look.colors[n][2];
			}
		}
	}

	/* Hide Sentinel energy shield (spla intensity_exponent_source = function_values[0]) without touching tags */
	function_values[0] = (is_monitor >= 2 || (s_model_look.active && s_model_look.hide_plasma_shield)) ? 0.0f : 1.0f;
	function_values[1] = 1.0f;
	function_values[2] = 1.0f;
	function_values[3] = 1.0f;

	if (lighting_ptr)
	{
		use_lighting = (struct render_lighting const *)lighting_ptr;
	}
	else
	{
		memset(&studio_lighting, 0, sizeof(studio_lighting));
		studio_lighting.ambient_color.red = 0.72f;
		studio_lighting.ambient_color.green = 0.74f;
		studio_lighting.ambient_color.blue = 0.78f;
		studio_lighting.distant_light_count = 1;
		studio_lighting.distant_lights[0].color.red = 0.95f;
		studio_lighting.distant_lights[0].color.green = 0.95f;
		studio_lighting.distant_lights[0].color.blue = 0.92f;
		studio_lighting.distant_lights[0].direction.i = -0.577f;
		studio_lighting.distant_lights[0].direction.j = -0.577f;
		studio_lighting.distant_lights[0].direction.k = -0.577f;
		use_lighting = &studio_lighting;
	}

	orig_render_model(
		model_idx,
		10000.0f,
		node_matrices,
		NULL,
		change_colors,
		function_values,
		use_lighting,
		&draw_centroid,
		radius,
		NULL,
		(is_monitor || is_preview) ? NONE : unique_id,
		s_model_look.active ? s_model_look.forced_shader : 0,
		is_preview ? (flags | (1u << 3)) /* _render_model_first_person_bit */ : flags);
	s_model_look.active = 0;
	s_model_look.hide_plasma_shield = 0;
	return 1;
}

enum forge_marker_color_preset
{
	_marker_color_ffa_yellow = 0,
	_marker_color_red_team,
	_marker_color_blue_team,
	_marker_color_tele_green,
	_marker_color_race_orange,
	_marker_color_oddball_purple,
	_marker_color_koth_gold,
	NUMBER_OF_MARKER_COLOR_PRESETS
};

enum forge_marker_mesh_kind
{
	_marker_mesh_player_spawn = 0,
	_marker_mesh_tele_origin,
	_marker_mesh_tele_dest,
	_marker_mesh_race,
	_marker_mesh_oddball,
	_marker_mesh_ctf_flag,
	_marker_mesh_koth,
	_marker_mesh_koth_beam,
	_marker_mesh_firefight_spawn,
	_marker_mesh_weapon_spawn,
	NUMBER_OF_MARKER_MESH_KINDS
};

static struct
{
	int loaded;
	struct
	{
		int valid;
		int part_count;
		float radius;
		struct forge_hw_part parts[FORGE_MAX_HW_PARTS];
	} meshes[NUMBER_OF_MARKER_MESH_KINDS];
} s_marker_meshes = { 0 };

static long get_or_create_translucent_marker_shader(int color_preset, int is_highlighted, int is_z_prime)
{
	static uint32_t const s_preset_rgb[NUMBER_OF_MARKER_COLOR_PRESETS] = {
		0x00FFE618u, /* FFA Player Spawn     - Translucent Yellow */
		0x00FF2424u, /* Red Team Spawn/Flag  - Translucent Red    */
		0x002488FFu, /* Blue Team Spawn/Flag - Translucent Blue   */
		0x0024FF54u, /* Teleporter In/Out    - Translucent Green  */
		0x00FF8C14u, /* Race Marker          - Translucent Orange */
		0x00BC38FFu, /* Oddball Marker       - Translucent Purple */
		0x00FFC824u  /* KOTH Hill Marker     - Translucent Gold   */
	};
	char shdr_name[96];
	char bitm_name[96];
	long shdr_idx, tmpl_soso_idx, bitm_idx;
	struct tag_iterator iter;
	void *tmpl_ptr;
	struct bitmap_data *bmp;
	struct bitmap_group *bgrp;
	uint8_t *soso_def;
	uint32_t rgb, alpha_byte, argb;
	uint32_t *pix;
	float r_f, g_f, b_f;
	int i;

	if (color_preset < 0 || color_preset >= NUMBER_OF_MARKER_COLOR_PRESETS)
		color_preset = _marker_color_ffa_yellow;

	/* (is_highlighted 2 and 3: a faint tint, a volume's faces, and the one
	pointed at a little less faint) */
	if (is_highlighted < 0 || is_highlighted > 3)
		is_highlighted = 1;
	snprintf(shdr_name, sizeof(shdr_name), "forge\\markers\\shdr_%d_%d_%d",
		color_preset, is_highlighted, is_z_prime ? 1 : 0);
	shdr_idx = tag_loaded('soso', shdr_name);
	if (shdr_idx != NONE)
		return shdr_idx;

	rgb = s_preset_rgb[color_preset];
	alpha_byte = is_z_prime ? 0xFFu : is_highlighted == 3 ? 0x40u : is_highlighted == 2 ? 0x24u :
		(is_highlighted ? 0xB8u : 0x8Cu);
	argb = (alpha_byte << 24) | rgb;
	r_f = (float)((rgb >> 16) & 0xFFu) / 255.0f;
	g_f = (float)((rgb >> 8) & 0xFFu) / 255.0f;
	b_f = (float)(rgb & 0xFFu) / 255.0f;

	snprintf(bitm_name, sizeof(bitm_name), "forge\\markers\\bitm_%d_%d_%d",
		color_preset, is_highlighted, is_z_prime ? 1 : 0);
	bitm_idx = tag_loaded('bitm', bitm_name);
	if (bitm_idx == NONE)
	{
		/* Format 11 = _bitmap_format_a8r8g8b8 (32-bit ARGB) */
		bmp = bitmap_2d_new(16, 16, 0, 11);
		if (!bmp || !bmp->base_address)
			return NONE;
		pix = (uint32_t *)bmp->base_address;
		for (i = 0; i < 16 * 16; i++)
			pix[i] = argb;
		bitmap_rebuild(bmp);

		bgrp = (struct bitmap_group *)forge_rt_track_alloc(calloc(1, sizeof(struct bitmap_group)));
		if (!bgrp)
			return NONE;
		bgrp->bitmaps.count = 1;
		bgrp->bitmaps.address = bmp;
		bitm_idx = append_runtime_tag_instance('bitm', NONE, NONE, bitm_name, bgrp);
		if (bitm_idx == NONE)
			return NONE;
	}

	tag_iterator_new(&iter, 'soso');
	tmpl_soso_idx = tag_iterator_next(&iter);
	if (tmpl_soso_idx == NONE)
		return NONE;
	tmpl_ptr = shader_definition_get(tmpl_soso_idx);
	if (!tmpl_ptr)
		return NONE;

	soso_def = (uint8_t *)forge_rt_track_alloc(calloc(1, 512));
	if (!soso_def)
		return NONE;
	memcpy(soso_def, tmpl_ptr, 440);

	*(int16_t *)(soso_def + 0x24) = 4; /* _shader_type_model */
	/* Bit 1 = _shader_model_two_sided_bit, Bit 2 = _shader_model_not_alpha_tested_bit, Bit 3 = _shader_model_alpha_blended_decal_bit */
	*(uint16_t *)(soso_def + 0x28) = is_z_prime ? ((1u << 1) | (1u << 2)) : ((1u << 1) | (1u << 2) | (1u << 3));
	*(float *)(soso_def + 0x38) = is_highlighted == 3 ? 0.26f : is_highlighted == 2 ? 0.16f :
		is_highlighted ? 0.72f : 0.55f;
	*(int16_t *)(soso_def + 0x4C) = 0;
	*(uint16_t *)(soso_def + 0x6C) = 1u; /* _shader_model_self_illumination_no_random_phase_bit */
	*(int16_t *)(soso_def + 0x70) = 0;
	*(int16_t *)(soso_def + 0x72) = 0;
	*(float *)(soso_def + 0x74) = 1.0f;
	{
		float glow = is_highlighted >= 2 ? 0.2f : 0.34f;

		*(float *)(soso_def + 0x78) = r_f * glow;
		*(float *)(soso_def + 0x7C) = g_f * glow;
		*(float *)(soso_def + 0x80) = b_f * glow;
		*(float *)(soso_def + 0x84) = r_f * glow;
		*(float *)(soso_def + 0x88) = g_f * glow;
		*(float *)(soso_def + 0x8C) = b_f * glow;
	}
	*(float *)(soso_def + 0x9C) = 1.0f;
	*(float *)(soso_def + 0xA0) = 1.0f;
	*(int32_t *)(soso_def + 0xA4) = 'bitm';
	*(int32_t *)(soso_def + 0xA8) = 0;
	*(int32_t *)(soso_def + 0xAC) = 0;
	*(int32_t *)(soso_def + 0xB0) = bitm_idx;
	*(int32_t *)(soso_def + 0xC8) = NONE;
	*(int16_t *)(soso_def + 0xD4) = 0;
	*(int16_t *)(soso_def + 0xD6) = 0;
	*(float *)(soso_def + 0xD8) = 1.0f;
	*(int32_t *)(soso_def + 0xE8) = NONE;
	*(float *)(soso_def + 0xEC) = 1.0f;
	*(float *)(soso_def + 0x144) = 0.0f;
	*(float *)(soso_def + 0x154) = 0.0f;
	*(int32_t *)(soso_def + 0x170) = NONE;

	return append_runtime_tag_instance('soso', 'shdr', NONE, shdr_name, soso_def);
}

/* the objective markers' meshes (.ftag), zlib-compressed: openforge_markers.bin
(port/assets/forge/openforge_markers.bin, beside config.toml, where every build
puts it: tools/linux_build.py's GAME_DATA_FILES), read when they are first
wanted and written out to OpenForge/cached_tags/markers for the loader. Its
layout, little-endian: "FGMK", 32-bit version (1) and count; each marker its
name and its alias (a byte's length, then the name), its size, its packed
size and its packed bytes */
#define FORGE_MARKERS_FILE "openforge_markers.bin"
void config_folder(char *path, size_t size);
char *config_file_read(const char *path, size_t *size);
void platform_log(char const *format, ...);

static uint32_t forge_markers_u32(unsigned char const *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* writes out each marker of openforge_markers.bin that markers_dir has not */
static void forge_markers_write_missing(char const *markers_dir)
{
	char cfg_dir[1024];
	char path[1024];
	char const *candidates[4];
	char cand0[1024], cand1[1024], cand2[1024], cand3[1024];
	size_t size = 0, offset;
	unsigned char *file = NULL;
	uint32_t count, index;
	int c;

	cfg_dir[0] = '\0';
	config_folder(cfg_dir, sizeof(cfg_dir));
	snprintf(cand0, sizeof(cand0), "%sOpenForge/%s", cfg_dir, FORGE_MARKERS_FILE);
	snprintf(cand1, sizeof(cand1), "OpenForge/%s", FORGE_MARKERS_FILE);
	snprintf(cand2, sizeof(cand2), "%sOpenForge_data/%s", cfg_dir, FORGE_MARKERS_FILE);
	snprintf(cand3, sizeof(cand3), "%s%s", cfg_dir, FORGE_MARKERS_FILE);
	candidates[0] = cand0;
	candidates[1] = cand1;
	candidates[2] = cand2;
	candidates[3] = cand3;
	snprintf(path, sizeof(path), "%s", cand0);
	for (c = 0; c < 4; c++)
	{
		size = 0;
		file = (unsigned char *)config_file_read(candidates[c], &size);
		if (file && size >= 12 && !memcmp(file, "FGMK", 4) && forge_markers_u32(file + 4) == 1)
		{
			snprintf(path, sizeof(path), "%s", candidates[c]);
			break;
		}
		free(file);
		file = NULL;
	}
	if (!file)
	{
		platform_log("Forge: the markers' file %s %s, so objectives have no meshes", path,
			"cannot be read");
		return;
	}
	count = forge_markers_u32(file + 8);
	offset = 12;
	for (index = 0; index < count; index++)
	{
		char name[256], mpath[512];
		size_t length;
		uint32_t unpacked_size, packed_size;
		FILE *chk;

		if (offset + 1 > size || offset + 1 + file[offset] + 1 > size)
			break;
		length = file[offset];
		memcpy(name, file + offset + 1, length);
		name[length] = 0;
		offset += 1 + length;
		offset += 1 + file[offset];
		if (offset + 8 > size)
			break;
		unpacked_size = forge_markers_u32(file + offset);
		packed_size = forge_markers_u32(file + offset + 4);
		offset += 8;
		if (offset + packed_size > size)
			break;
		if (name[0] && unpacked_size > 0u && unpacked_size <= 16u * 1024u * 1024u &&
			strstr(name, "..") == NULL && strchr(name, '/') == NULL &&
			strchr(name, '\\') == NULL && strchr(name, ':') == NULL)
		{
			snprintf(mpath, sizeof(mpath), "%s/%s", markers_dir, name);
			chk = fopen(mpath, "rb");
			if (chk)
				fclose(chk);
			else
			{
				uLongf out_len = (uLongf)unpacked_size;
				uint8_t *raw = (uint8_t *)malloc(out_len);

				if (raw)
				{
					if (uncompress(raw, &out_len, file + offset, (uLong)packed_size) == Z_OK &&
						out_len == (uLongf)unpacked_size)
					{
						FILE *wf = fopen(mpath, "wb");
						if (wf)
						{
							fwrite(raw, 1, (size_t)out_len, wf);
							fclose(wf);
						}
					}
					free(raw);
				}
			}
		}
		offset += packed_size;
	}
	free(file);
}

static void of_set_uncomp_vtx(
	uint8_t *verts,
	int index,
	float x, float y, float z,
	float nx, float ny, float nz,
	float bx, float by, float bz,
	float tx, float ty, float tz,
	float u, float v)
{
	uint8_t *vp = verts + (uint32_t)index * 68u;
	*(float *)(vp + 0) = x;
	*(float *)(vp + 4) = y;
	*(float *)(vp + 8) = z;
	*(float *)(vp + 12) = nx;
	*(float *)(vp + 16) = ny;
	*(float *)(vp + 20) = nz;
	*(float *)(vp + 24) = bx;
	*(float *)(vp + 28) = by;
	*(float *)(vp + 32) = bz;
	*(float *)(vp + 36) = tx;
	*(float *)(vp + 40) = ty;
	*(float *)(vp + 44) = tz;
	*(float *)(vp + 48) = u;
	*(float *)(vp + 52) = v;
}

static int build_weapon_circle_marker_mesh(
	struct forge_hw_part *out_parts,
	int max_parts,
	int *out_part_count,
	float *out_radius)
{
	enum { SEGS = 32 };
	/* 80% of player_spawn.ftag circle diameter (R = 0.8 * 0.1640) and 50% height (0.0234 vs 0.0468) */
	float const radius_xy = 0.1312f;
	float const z0 = 0.0120f;
	float const z1 = 0.0354f;
	float const two_pi = 6.28318530718f;
	int const rim_vtx = (SEGS + 1) * 2;
	int const rim_tri = SEGS * 2;
	int const cap_vtx = SEGS;
	int const cap_tri = SEGS - 2;
	uint8_t *verts = (uint8_t *)calloc((size_t)rim_vtx, 68u);
	uint16_t *indices = (uint16_t *)malloc((size_t)(rim_tri + 2) * sizeof(uint16_t));
	int k;

	if (!out_parts || max_parts < 3 || !out_part_count || !verts || !indices)
	{
		free(verts);
		free(indices);
		return 0;
	}
	*out_part_count = 0;
	if (out_radius)
		*out_radius = 0.36f;

	/* Part 0: Outer circular rim */
	for (k = 0; k <= SEGS; k++)
	{
		float ang = two_pi * (float)k / (float)SEGS;
		float cx = (float)cosine(ang);
		float sy = (float)sine(ang);
		float u = (float)k / (float)SEGS;
		of_set_uncomp_vtx(verts, k * 2, radius_xy * cx, radius_xy * sy, z0,
			cx, sy, 0.0f, -sy, cx, 0.0f, 0.0f, 0.0f, 1.0f, u, 0.0f);
		of_set_uncomp_vtx(verts, k * 2 + 1, radius_xy * cx, radius_xy * sy, z1,
			cx, sy, 0.0f, -sy, cx, 0.0f, 0.0f, 0.0f, 1.0f, u, 1.0f);
	}
	for (k = 0; k < rim_tri + 2; k++)
		indices[k] = (uint16_t)k;
	build_hw_part_from_arrays(&out_parts[0], verts, rim_vtx, (uint8_t const *)indices, rim_tri, NULL, 1.0f, 0.0f);

	/* Zigzag strip indices shared by top and bottom circular caps */
	{
		int a = 1, b = SEGS - 1, p = 1;
		indices[0] = 0;
		while (p < SEGS)
		{
			indices[p++] = (uint16_t)a++;
			if (p < SEGS)
				indices[p++] = (uint16_t)b--;
		}
	}

	/* Part 1: Top circular cap */
	for (k = 0; k < SEGS; k++)
	{
		float ang = two_pi * (float)k / (float)SEGS;
		float cx = (float)cosine(ang);
		float sy = (float)sine(ang);
		of_set_uncomp_vtx(verts, k, radius_xy * cx, radius_xy * sy, z1,
			0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f,
			0.5f + 0.5f * cx, 0.5f + 0.5f * sy);
	}
	build_hw_part_from_arrays(&out_parts[1], verts, cap_vtx, (uint8_t const *)indices, cap_tri, NULL, 1.0f, 0.0f);

	/* Part 2: Bottom circular cap */
	for (k = 0; k < SEGS; k++)
	{
		float ang = two_pi * (float)k / (float)SEGS;
		float cx = (float)cosine(ang);
		float sy = (float)sine(ang);
		of_set_uncomp_vtx(verts, k, radius_xy * cx, radius_xy * sy, z0,
			0.0f, 0.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f,
			0.5f + 0.5f * cx, 0.5f + 0.5f * sy);
	}
	build_hw_part_from_arrays(&out_parts[2], verts, cap_vtx, (uint8_t const *)indices, cap_tri, NULL, 1.0f, 0.0f);

	free(verts);
	free(indices);
	*out_part_count = 3;
	return 1;
}

static void ensure_objective_marker_meshes_loaded(void)
{
	static char const *const s_files[NUMBER_OF_MARKER_MESH_KINDS] = {
		"OpenForge/cached_tags/markers/player_spawn.ftag",
		"OpenForge/cached_tags/markers/teleporter_origin.ftag",
		"OpenForge/cached_tags/markers/teleporter_destination.ftag",
		"OpenForge/cached_tags/markers/race_marker.ftag",
		"OpenForge/cached_tags/markers/oddball_marker.ftag",
		"OpenForge/cached_tags/markers/ctf_flag_marker.ftag",
		"OpenForge/cached_tags/markers/koth_marker.ftag",
		"OpenForge/cached_tags/markers/koth_beam.ftag",
		"OpenForge/cached_tags/markers/firefight_spawn.ftag",
		NULL
	};
	int k;

	if (s_marker_meshes.loaded && s_marker_meshes_loaded_flag)
		return;
	s_marker_meshes.loaded = 1;
	s_marker_meshes_loaded_flag = 1;

#if FORGE_HOST_FILES
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
	CreateDirectoryA("OpenForge/cached_tags/markers", NULL);
#endif
	forge_markers_write_missing("OpenForge/cached_tags/markers");

	for (k = 0; k < NUMBER_OF_MARKER_MESH_KINDS; k++)
	{
		s_marker_meshes.meshes[k].valid = 0;
		s_marker_meshes.meshes[k].part_count = 0;
		s_marker_meshes.meshes[k].radius = 0.45f;
		if (k == _marker_mesh_weapon_spawn)
		{
			if (build_weapon_circle_marker_mesh(
					s_marker_meshes.meshes[k].parts,
					FORGE_MAX_HW_PARTS,
					&s_marker_meshes.meshes[k].part_count,
					&s_marker_meshes.meshes[k].radius))
			{
				s_marker_meshes.meshes[k].valid = (s_marker_meshes.meshes[k].part_count > 0) ? 1 : 0;
			}
		}
		else if (s_files[k] && load_hw_parts_from_ftag_file(
				s_files[k],
				s_marker_meshes.meshes[k].parts,
				FORGE_MAX_HW_PARTS,
				&s_marker_meshes.meshes[k].part_count,
				&s_marker_meshes.meshes[k].radius,
				1.0f,
				0.0f))
		{
			s_marker_meshes.meshes[k].valid = (s_marker_meshes.meshes[k].part_count > 0) ? 1 : 0;
		}
		else if (k == _marker_mesh_firefight_spawn &&
			load_hw_parts_from_ftag_file(
				"OpenForge/cached_tags/markers/player_spawn.ftag",
				s_marker_meshes.meshes[k].parts,
				FORGE_MAX_HW_PARTS,
				&s_marker_meshes.meshes[k].part_count,
				&s_marker_meshes.meshes[k].radius,
				1.0f,
				0.0f))
		{
			s_marker_meshes.meshes[k].valid = (s_marker_meshes.meshes[k].part_count > 0) ? 1 : 0;
		}
	}
}

/* as a Forge level loads, while the room kept from its tags is still there
(level_contiguous_reserve_release): at the first draw it could be gone */
void forge_runtime_markers_preload(void)
{
	ensure_objective_marker_meshes_loaded();
}

static void marker_meshes_dispose(void)
{
	int k, p;

	for (k = 0; k < NUMBER_OF_MARKER_MESH_KINDS; k++)
	{
		for (p = 0; p < s_marker_meshes.meshes[k].part_count; p++)
		{
			struct forge_hw_part *part = &s_marker_meshes.meshes[k].parts[p];

			rasterizer_triangle_buffer_delete(&part->triangle_buffer);
			rasterizer_vertex_buffer_delete(&part->vertex_buffer);
			free(part->source_vertices);
			free(part->source_triangles);
			memset(part, 0, sizeof(*part));
		}
		s_marker_meshes.meshes[k].part_count = 0;
		s_marker_meshes.meshes[k].valid = 0;
	}
	s_marker_meshes.loaded = 0;
}

static void draw_translucent_marker_hw_parts(
	union real_point3d const *pos,
	union real_vector3d const *forward,
	union real_vector3d const *up,
	float radius,
	float scale,
	struct forge_hw_part *parts,
	int part_count,
	int color_preset,
	int is_highlighted,
	int is_preview)
{
	struct rasterizer_model_begin_parameters model_parameters;
	static union real_rgb_color change_colors[4];
	static real function_values[4];
	struct real_matrix4x3 node_matrix;
	long col_shdr_idx;
	struct shader *col_shdr_def;
	int p;

	if (!parts || part_count <= 0)
		return;

	(void)get_or_create_translucent_marker_shader(color_preset, is_highlighted, 1);
	col_shdr_idx = get_or_create_translucent_marker_shader(color_preset, is_highlighted, 0);
	if (col_shdr_idx == NONE)
		return;
	col_shdr_def = shader_definition_get(col_shdr_idx);
	if (!col_shdr_def)
		return;

	matrix4x3_from_point_and_vectors(&node_matrix, pos, forward, up);
	if (scale > 0.001f && scale != 1.0f)
		node_matrix.scale = scale;

	change_colors[0].red = 1.0f;
	change_colors[0].green = 1.0f;
	change_colors[0].blue = 1.0f;
	change_colors[1] = change_colors[0];
	change_colors[2] = change_colors[0];
	change_colors[3] = change_colors[0];

	function_values[0] = 1.0f;
	function_values[1] = 1.0f;
	function_values[2] = 1.0f;
	function_values[3] = 1.0f;

	memset(&model_parameters, 0, sizeof(model_parameters));
	model_parameters.unique_identifier = NONE;
	model_parameters.lighting.ambient_color.red = is_highlighted ? 0.88f : 0.72f;
	model_parameters.lighting.ambient_color.green = is_highlighted ? 0.88f : 0.72f;
	model_parameters.lighting.ambient_color.blue = is_highlighted ? 0.88f : 0.72f;
	model_parameters.lighting.distant_light_count = 1;
	model_parameters.lighting.distant_lights[0].color.red = 0.95f;
	model_parameters.lighting.distant_lights[0].color.green = 0.95f;
	model_parameters.lighting.distant_lights[0].color.blue = 0.95f;
	model_parameters.lighting.distant_lights[0].direction.i = -0.45f;
	model_parameters.lighting.distant_lights[0].direction.j = -0.45f;
	model_parameters.lighting.distant_lights[0].direction.k = -0.77f;
	model_parameters.centroid = *pos;
	model_parameters.radius = (radius > 0.1f) ? (radius * ((scale > 0.001f) ? scale : 1.0f)) : 0.6f;
	model_parameters.animation.colors = change_colors;
	model_parameters.animation.values = function_values;
	model_parameters.skinning.node_matrices = &node_matrix;
	model_parameters.skinning.node_matrix_count = 1;
	model_parameters.geometry_flags = (1u << 2) | (is_preview ? (1u << 4) : 0u); /* _rasterizer_geometry_no_fog_bit */
	model_parameters.base_map_scale.i = 1.0f;
	model_parameters.base_map_scale.j = 1.0f;

	rasterizer_model_begin(&model_parameters, FALSE);

	for (p = 0; p < part_count; p++)
	{
		rasterizer_model_draw(
			col_shdr_def,
			0,
			&parts[p].triangle_buffer,
			NONE,
			parts[p].triangle_buffer.count,
			&parts[p].vertex_buffer,
			NONE);
	}
	rasterizer_model_end();
	if (is_preview)
	{
		rasterizer_set_stencil_mode(0);
		rasterizer_set_frustum_z(0.0f, 0.0f);
	}
}

static int resolve_marker_kind_and_color(
	uint32_t group_tag,
	char const *tag_path,
	int16_t netgame_flag_type,
	int16_t team_designator,
	int *out_mesh_kind,
	int *out_color_preset)
{
	if (group_tag == 'weap')
	{
		*out_mesh_kind = _marker_mesh_weapon_spawn;
		*out_color_preset = _marker_color_tele_green;
		return 1;
	}
	/* (where a vehicle or powerup goes back to: forge_origins_reset) */
	if (group_tag == 'vehi' || group_tag == 'eqip')
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = (group_tag == 'vehi') ? _marker_color_blue_team : _marker_color_tele_green;
		return 1;
	}
	/* (an effect spot, a decal, an emitter: where it is, to grab it; Forge's
	mode alone, as the Firefight mesh is) */
	if (group_tag == 'effe' || group_tag == 'deca' || is_forge_particle_emitter_tag(group_tag, tag_path))
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = group_tag == 'effe' ? _marker_color_red_team :
			group_tag == 'deca' ? _marker_color_oddball_purple : _marker_color_race_orange;
		return 1;
	}
	/* (a volume's middle, to grab it by: its edges are drawn too) */
	if (group_tag == FORGE_GROUP_VOLUME)
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = _marker_color_oddball_purple;
		return 1;
	}
	if (group_tag == FORGE_GROUP_EVENT)
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = _marker_color_koth_gold;
		return 1;
	}
	if (group_tag == FORGE_GROUP_EVENT_CHILD)
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = _marker_color_blue_team;
		return 1;
	}
	/* (an AI route's point: its start green, the rest blue) */
	if (group_tag == FORGE_GROUP_AI_ROUTE)
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		*out_color_preset = FORGE_AI_ROUTE_ORDER(team_designator) == 0 ? _marker_color_tele_green :
			_marker_color_blue_team;
		return 1;
	}
	if (group_tag == FORGE_GROUP_AI_SPAWN)
	{
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		/* (the players' teams: ALL PLAYERS green as PLAYER is, RED and BLUE
		their own, FORGE_AI_TEAM_* of openforge_engine.h) */
		*out_color_preset = team_designator == 1 || team_designator == 2 ||
			team_designator == FORGE_AI_TEAM_ALL_PLAYERS ? _marker_color_tele_green :
			team_designator == FORGE_AI_TEAM_BLUE ? _marker_color_blue_team :
			team_designator == 3 || team_designator == FORGE_AI_TEAM_RED ? _marker_color_red_team :
			team_designator == 4 ? _marker_color_race_orange : _marker_color_koth_gold;
		return 1;
	}
	if (group_tag == 'ffsp' ||
		netgame_flag_type == FORGE_NETGAME_FLAG_FIREFIGHT_SPAWN ||
		(tag_path && _stricmp(tag_path, "spawn\\firefight_spawn") == 0))
	{
		int ff_type = (team_designator >= 0) ? FORGE_FF_UNPACK_TYPE(team_designator) : 0;
		*out_mesh_kind = _marker_mesh_firefight_spawn;
		if (ff_type == _forge_ff_spawn_player_vehicle)
			*out_color_preset = _marker_color_tele_green;
		else if (ff_type == _forge_ff_spawn_player_spawn)
			*out_color_preset = _marker_color_blue_team;
		else if (ff_drop_point_kinds(ff_type) != 0 || ff_type == FF_ROUTE_SPAWN_TYPE)
			*out_color_preset = _marker_color_koth_gold;
		else if (ff_type >= _forge_ff_spawn_ai_and_vehicles && ff_type <= _forge_ff_spawn_enemy_heavy_veh)
			*out_color_preset = _marker_color_race_orange;
		else
			*out_color_preset = _marker_color_red_team;
		return 1;
	}
	if (group_tag == 'spwn' || (tag_path && strncmp(tag_path, "spawn\\", 6) == 0))
	{
		*out_mesh_kind = _marker_mesh_player_spawn;
		if (team_designator == 1 || (tag_path && strstr(tag_path, "blue")))
			*out_color_preset = _marker_color_blue_team;
		else if (team_designator == 2 || (tag_path && strstr(tag_path, "ffa")))
			*out_color_preset = _marker_color_ffa_yellow;
		else
			*out_color_preset = _marker_color_red_team;
		return 1;
	}
	if (group_tag == 'tele' || (tag_path && strncmp(tag_path, "teleporter\\", 11) == 0))
	{
		int is_sender = (netgame_flag_type == 6 /* _netgame_flag_teleporter_source */ ||
			(tag_path && (strstr(tag_path, "origin") || strstr(tag_path, "sender"))));
		*out_mesh_kind = is_sender ? _marker_mesh_tele_origin : _marker_mesh_tele_dest;
		*out_color_preset = _marker_color_tele_green;
		return 1;
	}
	if (group_tag == 'flag' || (tag_path && strncmp(tag_path, "objective\\", 10) == 0))
	{
		if (netgame_flag_type == FORGE_NETGAME_FLAG_FIREFIGHT_GENERATOR ||
			(tag_path && strstr(tag_path, "firefight_generator")))
		{
			*out_mesh_kind = _marker_mesh_firefight_spawn;
			*out_color_preset = _marker_color_blue_team;
			return 1;
		}
		if (netgame_flag_type == 2 /* _netgame_flag_oddball_ball_spawn */ ||
			(tag_path && strstr(tag_path, "oddball")))
		{
			*out_mesh_kind = _marker_mesh_oddball;
			*out_color_preset = _marker_color_oddball_purple;
			return 1;
		}
		if (netgame_flag_type == 3 /* _netgame_flag_race_track */ ||
			netgame_flag_type == 4 /* _netgame_flag_race_vehicle */ ||
			(tag_path && strstr(tag_path, "race")))
		{
			*out_mesh_kind = _marker_mesh_race;
			*out_color_preset = _marker_color_race_orange;
			return 1;
		}
		if (netgame_flag_type == 0 /* _netgame_flag_ctf_flag */ ||
			netgame_flag_type == 1 /* _netgame_flag_ctf_vehicle */ ||
			(tag_path && strstr(tag_path, "ctf")))
		{
			*out_mesh_kind = _marker_mesh_ctf_flag;
			*out_color_preset = (team_designator == 1 || (tag_path && strstr(tag_path, "blue")))
				? _marker_color_blue_team
				: _marker_color_red_team;
			return 1;
		}
		*out_mesh_kind = _marker_mesh_koth;
		*out_color_preset = _marker_color_koth_gold;
		return 1;
	}
	return 0;
}

static void draw_translucent_beam_3d(
	union real_point3d const *p0,
	union real_point3d const *p1,
	int color_preset,
	float thickness)
{
	struct rasterizer_model_begin_parameters model_parameters;
	union real_rgb_color change_colors[4];
	real function_values[4];
	struct real_matrix4x3 node_matrix;
	long col_shdr_idx;
	struct shader *col_shdr_def;
	float dx, dy, dz, len_xy, len_3d;
	int p;

	if (!s_marker_meshes.meshes[_marker_mesh_koth_beam].valid ||
		s_marker_meshes.meshes[_marker_mesh_koth_beam].part_count <= 0)
		return;

	dx = p1->x - p0->x;
	dy = p1->y - p0->y;
	dz = p1->z - p0->z;
	len_xy = square_root(dx * dx + dy * dy);
	len_3d = square_root(dx * dx + dy * dy + dz * dz);
	if (len_3d < 0.01f)
		return;

	col_shdr_idx = get_or_create_translucent_marker_shader(color_preset, 1, 0);
	if (col_shdr_idx == NONE)
		return;
	col_shdr_def = shader_definition_get(col_shdr_idx);
	if (!col_shdr_def)
		return;

	/*
	 * Stretch the unit 3D beam (x in [0..1], y in [-0.015..+0.015], z in [0.025..0.055])
	 * along forward = (p1 - p0) while keeping left and up unit-length so cross-section
	 * thickness stays constant regardless of segment length!
	 */
	memset(&node_matrix, 0, sizeof(node_matrix));
	node_matrix.scale = 1.0f;
	node_matrix.position = *p0;
	node_matrix.forward.i = dx;
	node_matrix.forward.j = dy;
	node_matrix.forward.k = dz;
	if (len_xy > 0.001f)
	{
		node_matrix.left.i = -dy / len_xy;
		node_matrix.left.j = dx / len_xy;
		node_matrix.left.k = 0.0f;
	}
	else
	{
		node_matrix.left.i = 0.0f;
		node_matrix.left.j = 1.0f;
		node_matrix.left.k = 0.0f;
	}
	node_matrix.up.i = 0.0f;
	node_matrix.up.j = 0.0f;
	node_matrix.up.k = thickness;
	/* (a vertical beam: its up across it, else it is drawn edge-on) */
	if (len_xy <= 0.001f)
	{
		node_matrix.up.i = thickness;
		node_matrix.up.k = 0.0f;
	}
	node_matrix.left.i *= thickness;
	node_matrix.left.j *= thickness;

	change_colors[0].red = 1.0f;
	change_colors[0].green = 1.0f;
	change_colors[0].blue = 1.0f;
	change_colors[1] = change_colors[0];
	change_colors[2] = change_colors[0];
	change_colors[3] = change_colors[0];

	function_values[0] = 1.0f;
	function_values[1] = 1.0f;
	function_values[2] = 1.0f;
	function_values[3] = 1.0f;

	memset(&model_parameters, 0, sizeof(model_parameters));
	model_parameters.unique_identifier = NONE;
	model_parameters.lighting.ambient_color.red = 0.90f;
	model_parameters.lighting.ambient_color.green = 0.90f;
	model_parameters.lighting.ambient_color.blue = 0.90f;
	model_parameters.lighting.distant_light_count = 1;
	model_parameters.lighting.distant_lights[0].color.red = 0.95f;
	model_parameters.lighting.distant_lights[0].color.green = 0.95f;
	model_parameters.lighting.distant_lights[0].color.blue = 0.95f;
	model_parameters.lighting.distant_lights[0].direction.i = -0.45f;
	model_parameters.lighting.distant_lights[0].direction.j = -0.45f;
	model_parameters.lighting.distant_lights[0].direction.k = -0.77f;
	model_parameters.centroid.x = 0.5f * (p0->x + p1->x);
	model_parameters.centroid.y = 0.5f * (p0->y + p1->y);
	model_parameters.centroid.z = 0.5f * (p0->z + p1->z);
	model_parameters.radius = 0.5f * len_3d + 0.5f;
	model_parameters.animation.colors = change_colors;
	model_parameters.animation.values = function_values;
	model_parameters.skinning.node_matrices = &node_matrix;
	model_parameters.skinning.node_matrix_count = 1;
	model_parameters.geometry_flags = (1u << 2); /* _rasterizer_geometry_no_fog_bit */
	model_parameters.base_map_scale.i = 1.0f;
	model_parameters.base_map_scale.j = 1.0f;

	rasterizer_model_begin(&model_parameters, FALSE);
	for (p = 0; p < s_marker_meshes.meshes[_marker_mesh_koth_beam].part_count; p++)
	{
		rasterizer_model_draw(
			col_shdr_def,
			0,
			&s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].triangle_buffer,
			NONE,
			s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].triangle_buffer.count,
			&s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].vertex_buffer,
			NONE);
	}
	rasterizer_model_end();
}

/* a parallelogram (a corner and its two sides) faintly tinted: the beam's
box flattened onto it. Its x (0 to 1) along side_a, its y (-0.015 to 0.015)
across side_b, its z (0.025 to 0.055) a sliver through it */
static void draw_translucent_face_3d(float const *corner, float const *side_a, float const *side_b, int color_preset,
	int highlighted)
{
	struct rasterizer_model_begin_parameters model_parameters;
	union real_rgb_color change_colors[4];
	real function_values[4];
	struct real_matrix4x3 node_matrix;
	long shader_index;
	struct shader *shader;
	float normal[3], length, sliver;
	float la, lb;
	int p;

	if (!s_marker_meshes.meshes[_marker_mesh_koth_beam].valid ||
		s_marker_meshes.meshes[_marker_mesh_koth_beam].part_count <= 0)
		return;
	normal[0] = side_a[1] * side_b[2] - side_a[2] * side_b[1];
	normal[1] = side_a[2] * side_b[0] - side_a[0] * side_b[2];
	normal[2] = side_a[0] * side_b[1] - side_a[1] * side_b[0];
	length = (float)sqrt((double)(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]));
	if (length < 0.000001f)
		return;
	shader_index = get_or_create_translucent_marker_shader(color_preset, highlighted ? 3 : 2, 0);
	shader = shader_index != NONE ? shader_definition_get(shader_index) : NULL;
	if (!shader)
		return;

	/* (a sliver 0.004 thick: up spans 0.03 of the mesh's z) */
	sliver = 0.004f / 0.03f / length;
	memset(&node_matrix, 0, sizeof(node_matrix));
	node_matrix.scale = 1.0f;
	node_matrix.forward.i = side_a[0];
	node_matrix.forward.j = side_a[1];
	node_matrix.forward.k = side_a[2];
	node_matrix.left.i = side_b[0] / 0.03f;
	node_matrix.left.j = side_b[1] / 0.03f;
	node_matrix.left.k = side_b[2] / 0.03f;
	node_matrix.up.i = normal[0] * sliver;
	node_matrix.up.j = normal[1] * sliver;
	node_matrix.up.k = normal[2] * sliver;
	node_matrix.position.x = corner[0] + side_b[0] * 0.5f - node_matrix.up.i * 0.04f;
	node_matrix.position.y = corner[1] + side_b[1] * 0.5f - node_matrix.up.j * 0.04f;
	node_matrix.position.z = corner[2] + side_b[2] * 0.5f - node_matrix.up.k * 0.04f;

	change_colors[0].red = change_colors[0].green = change_colors[0].blue = 1.0f;
	change_colors[1] = change_colors[2] = change_colors[3] = change_colors[0];
	function_values[0] = function_values[1] = function_values[2] = function_values[3] = 1.0f;

	la = (float)sqrt((double)(side_a[0] * side_a[0] + side_a[1] * side_a[1] + side_a[2] * side_a[2]));
	lb = (float)sqrt((double)(side_b[0] * side_b[0] + side_b[1] * side_b[1] + side_b[2] * side_b[2]));
	memset(&model_parameters, 0, sizeof(model_parameters));
	model_parameters.unique_identifier = NONE;
	model_parameters.lighting.ambient_color.red = 0.90f;
	model_parameters.lighting.ambient_color.green = 0.90f;
	model_parameters.lighting.ambient_color.blue = 0.90f;
	model_parameters.centroid.x = corner[0] + (side_a[0] + side_b[0]) * 0.5f;
	model_parameters.centroid.y = corner[1] + (side_a[1] + side_b[1]) * 0.5f;
	model_parameters.centroid.z = corner[2] + (side_a[2] + side_b[2]) * 0.5f;
	model_parameters.radius = 0.5f * (la + lb) + 0.5f;
	if (!render_frustum_sphere_visible(&render.frustum, (union real_point3d const *)&model_parameters.centroid,
			model_parameters.radius))
	{
		return;
	}
	model_parameters.animation.colors = change_colors;
	model_parameters.animation.values = function_values;
	model_parameters.skinning.node_matrices = &node_matrix;
	model_parameters.skinning.node_matrix_count = 1;
	model_parameters.geometry_flags = (1u << 2); /* _rasterizer_geometry_no_fog_bit */
	model_parameters.base_map_scale.i = 1.0f;
	model_parameters.base_map_scale.j = 1.0f;

	rasterizer_model_begin(&model_parameters, FALSE);
	for (p = 0; p < s_marker_meshes.meshes[_marker_mesh_koth_beam].part_count; p++)
	{
		rasterizer_model_draw(
			shader,
			0,
			&s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].triangle_buffer,
			NONE,
			s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].triangle_buffer.count,
			&s_marker_meshes.meshes[_marker_mesh_koth_beam].parts[p].vertex_buffer,
			NONE);
	}
	rasterizer_model_end();
}

static void draw_dropship_route_piece(float const *from, float const *to, int kind)
{
	static int const colors[] = {
		_marker_color_koth_gold,  /* approach */
		_marker_color_blue_team,  /* departure */
		_marker_color_red_team,   /* blocked */
		_marker_color_tele_green  /* tail */
	};
	union real_point3d p0, p1;

	p0.x = from[0];
	p0.y = from[1];
	p0.z = from[2];
	p1.x = to[0];
	p1.y = to[1];
	p1.z = to[2];
	/* (a piece out of view: the sphere around it, and the beam's width) */
	{
		union real_point3d middle;
		float dx = p1.x - p0.x, dy = p1.y - p0.y, dz = p1.z - p0.z;

		middle.x = (p0.x + p1.x) * 0.5f;
		middle.y = (p0.y + p1.y) * 0.5f;
		middle.z = (p0.z + p1.z) * 0.5f;
		if (!render_frustum_sphere_visible(&render.frustum, &middle,
				(float)sqrt((double)(dx * dx + dy * dy + dz * dz)) * 0.5f + 3.0f))
		{
			return;
		}
	}
	draw_translucent_beam_3d(&p0, &p1, colors[kind], 3.0f);
}

/* a volume's edge (forge_volumes_render): red where it kills, gold where it
hurts (and ONE WAY), grey-blue where it does nothing, purple where it pulls
(GRAVITY, and its arrow), green round an AI PATROL, and thin blue round its
PURSUIT RANGE; thicker for the one held or pointed at */
static int const s_volume_line_colors[] = { _marker_color_koth_gold, _marker_color_red_team, _marker_color_blue_team,
	_marker_color_oddball_purple, _marker_color_koth_gold, _marker_color_tele_green, _marker_color_blue_team,
	_marker_color_race_orange };
#define VOLUME_LINE_COLOR_PURSUIT 6

static void draw_volume_line(float const *from, float const *to, int color, int highlighted)
{
	int const count = (int)(sizeof(s_volume_line_colors) / sizeof(s_volume_line_colors[0]));
	union real_point3d p0, p1, middle;
	float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];

	p0.x = from[0];
	p0.y = from[1];
	p0.z = from[2];
	p1.x = to[0];
	p1.y = to[1];
	p1.z = to[2];
	middle.x = (p0.x + p1.x) * 0.5f;
	middle.y = (p0.y + p1.y) * 0.5f;
	middle.z = (p0.z + p1.z) * 0.5f;
	if (!render_frustum_sphere_visible(&render.frustum, &middle,
			(float)sqrt((double)(dx * dx + dy * dy + dz * dz)) * 0.5f + 1.0f))
	{
		return;
	}
	draw_translucent_beam_3d(&p0, &p1, s_volume_line_colors[color >= 0 && color < count ? color : 0],
		color == VOLUME_LINE_COLOR_PURSUIT ? 0.75f : highlighted ? 2.5f : 1.25f);
}

void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness)
{
	union real_point3d p0, p1;
	p0.x = from[0]; p0.y = from[1]; p0.z = from[2];
	p1.x = to[0]; p1.y = to[1]; p1.z = to[2];
	draw_translucent_beam_3d(&p0, &p1, s_volume_line_colors[color_id >= 0 && color_id < 8 ? color_id : 0], thickness > 0.1f ? thickness : 1.25f);
}

void openforge_draw_world_diamond(float const center[3], float radius, int color_id)
{
	float r = radius > 0.05f ? radius : 0.3f;
	float top[3] = { center[0], center[1], center[2] + r };
	float bot[3] = { center[0], center[1], center[2] - r };
	float e[4][3] = {
		{ center[0] + r, center[1], center[2] },
		{ center[0], center[1] + r, center[2] },
		{ center[0] - r, center[1], center[2] },
		{ center[0], center[1] - r, center[2] }
	};
	int k;
	for (k = 0; k < 4; k++)
	{
		openforge_draw_world_line(top, e[k], color_id, 1.5f);
		openforge_draw_world_line(bot, e[k], color_id, 1.5f);
		openforge_draw_world_line(e[k], e[(k + 1) & 3], color_id, 1.5f);
	}
}

/* a volume's face, faintly tinted in its edges' color */
static void draw_volume_face(float const *corner, float const *side_a, float const *side_b, int color, int highlighted)
{
	int const count = (int)(sizeof(s_volume_line_colors) / sizeof(s_volume_line_colors[0]));

	draw_translucent_face_3d(corner, side_a, side_b, s_volume_line_colors[color >= 0 && color < count ? color : 0],
		highlighted);
}

/* an AI route's piece (forge_ai_routes_render): green on its way, blue on a
LOOP's way back; thicker for the route held or pointed at */
static void draw_ai_route_line(float const *from, float const *to, int color, int highlighted)
{
	union real_point3d p0, p1, middle;
	float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];

	p0.x = from[0];
	p0.y = from[1];
	p0.z = from[2];
	p1.x = to[0];
	p1.y = to[1];
	p1.z = to[2];
	middle.x = (p0.x + p1.x) * 0.5f;
	middle.y = (p0.y + p1.y) * 0.5f;
	middle.z = (p0.z + p1.z) * 0.5f;
	if (!render_frustum_sphere_visible(&render.frustum, &middle,
			(float)sqrt((double)(dx * dx + dy * dy + dz * dz)) * 0.5f + 1.0f))
	{
		return;
	}
	draw_translucent_beam_3d(&p0, &p1, color == 1 ? _marker_color_blue_team : _marker_color_tele_green,
		highlighted ? 2.5f : 1.5f);
}

/* an AI spawn's line to its goal (forge_ai_goal_links_render): gold */
static void draw_ai_goal_link(float const *from, float const *to)
{
	union real_point3d p0, p1;

	p0.x = from[0];
	p0.y = from[1];
	p0.z = from[2];
	p1.x = to[0];
	p1.y = to[1];
	p1.z = to[2];
	draw_translucent_beam_3d(&p0, &p1, _marker_color_koth_gold, 2.0f);
}

/* the model of a Firefight generator, as a match shows it
(firefight_generators.c's find_generator_scenery_tag): the map's, or read from
Forge's pack, as it is not a multiplayer map's. NONE: the marker's mesh shows */
static long forge_generator_model_tag(void)
{
	return forge_resolve_engine_tag('scen', "scenery\\c_uplink\\c_uplink", NULL);
}

static void render_world_objective_and_spawn_markers(void)
{
	int i, hill_id;

	ensure_objective_marker_meshes_loaded();

	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		int mesh_kind = 0, color_preset = 0;
		int is_hi;
		float dx, dy, dz, d2;
		union real_point3d pos;
		union real_vector3d fwd, up;

		if (!inst->active)
			continue;
		if (inst->group_tag != 'spwn' && inst->group_tag != 'tele' && inst->group_tag != 'flag' && inst->group_tag != 'ffsp' &&
			inst->group_tag != FORGE_GROUP_AI_SPAWN && inst->group_tag != FORGE_GROUP_VOLUME &&
			inst->group_tag != FORGE_GROUP_AI_ROUTE &&
			inst->group_tag != FORGE_GROUP_EVENT && inst->group_tag != FORGE_GROUP_EVENT_CHILD &&
			inst->group_tag != 'vehi' && inst->group_tag != 'weap' &&
			inst->group_tag != 'eqip' && inst->group_tag != 'effe' && inst->group_tag != 'deca' &&
			!is_forge_particle_emitter_tag(inst->group_tag, inst->tag_path))
			continue;
		if (!resolve_marker_kind_and_color(
				inst->group_tag,
				inst->tag_path,
				inst->netgame_flag_type,
				inst->team_designator,
				&mesh_kind,
				&color_preset))
			continue;
		if (mesh_kind < 0 || mesh_kind >= NUMBER_OF_MARKER_MESH_KINDS ||
			!s_marker_meshes.meshes[mesh_kind].valid)
			continue;

		/* Player spawns, Firefight spawns, weapon markers, KOTH, Oddball, and Race markers are only visible while Forge Mode is active */
		if (g_forge.mode != _forge_mode_3d_monitor &&
			(mesh_kind == _marker_mesh_player_spawn ||
			 mesh_kind == _marker_mesh_firefight_spawn ||
			 mesh_kind == _marker_mesh_weapon_spawn ||
			 mesh_kind == _marker_mesh_koth ||
			 mesh_kind == _marker_mesh_oddball ||
			 mesh_kind == _marker_mesh_race))
		{
			continue;
		}

		if (mesh_kind == _marker_mesh_koth)
		{
			/* KOTH markers only highlight when actively clicked/grabbed (or during 10-node placement), never on hover/proximity */
			is_hi = (i == g_forge.grabbed_live_index) ||
					(g_forge.koth_group_placing && inst->team_designator == g_forge.koth_group_hill_id);
		}
		else
		{
			is_hi = (i == g_forge.grabbed_live_index || i == g_forge.hovered_live_index);
		}

		dx = inst->x - render.camera.position.x;
		dy = inst->y - render.camera.position.y;
		dz = inst->z - render.camera.position.z;
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 > 300.0f * 300.0f && !is_hi)
			continue;

		pos.x = inst->x;
		pos.y = inst->y;
		pos.z = inst->z;
		/* (only what this view shows: the engine culls its objects, but these
		are drawn here, up to 70000 triangles each. The radius is the mesh's
		about its middle, and pos may be its foot, so a margin) */
		if (!is_hi)
		{
			float cull_radius = s_marker_meshes.meshes[mesh_kind].radius * 1.5f +
				(inst->netgame_flag_type == FORGE_NETGAME_FLAG_FIREFIGHT_GENERATOR ? 2.5f : 0.5f);

			if (!render_frustum_sphere_visible(&render.frustum, &pos, cull_radius) ||
				render_frustum_sphere_diameter_in_pixels(&render.frustum, &pos, cull_radius) < 2.0f)
			{
				continue;
			}
		}
		fwd.i = (float)cosine(inst->yaw);
		fwd.j = (float)sine(inst->yaw);
		fwd.k = 0.0f;
		up.i = 0.0f;
		up.j = 0.0f;
		up.k = 1.0f;

		/* (a generator as it will stand, its marker over it alone while it is
		pointed at or held) */
		if (inst->netgame_flag_type == FORGE_NETGAME_FLAG_FIREFIGHT_GENERATOR)
		{
			long generator_model = forge_generator_model_tag();

			if (generator_model != NONE)
			{
				forge_model_look_use(generator_model, NULL);
				draw_native_object_model_at(generator_model, NONE, NULL, &pos, &fwd, &up, 0, 0, 0);
				if (!is_hi)
					continue;
			}
		}

		draw_translucent_marker_hw_parts(
			&pos,
			&fwd,
			&up,
			s_marker_meshes.meshes[mesh_kind].radius,
			1.0f,
			s_marker_meshes.meshes[mesh_kind].parts,
			s_marker_meshes.meshes[mesh_kind].part_count,
			color_preset,
			is_hi,
			0);
	}

	/* Render 3D translucent KOTH boundary beams ONLY in Forge mode when a node of that hill is actually clicked/grabbed
	 * (or actively being placed as a 10-point hill), connecting the exact 3D marker positions. */
	if (g_forge.mode != _forge_mode_3d_monitor)
		return;

	forge_3d_dropship_routes_render(draw_dropship_route_piece);
	forge_volumes_render(draw_volume_line, draw_volume_face);
	forge_ai_routes_render(draw_ai_route_line);
	forge_ai_goal_links_render(draw_ai_goal_link);
	openforge_env_render_3d();
	openforge_mission_render_3d();
	openforge_events_render_3d();
	openforge_3d_render_world_overlay();

	/* An AI spawn's other units, where they will start: models, not objects, so
	nothing can pick them up and they cost none of the level's objects */
	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		struct forge_live_instance const *inst = &g_forge.live_instances[i];
		int units, unit;
		long unit_definition;
		union real_vector3d fwd, up;

		union real_point3d hover;
		int hovers;

		if (!inst->active || inst->group_tag != FORGE_GROUP_AI_SPAWN)
			continue;
		units = forge_ai_spawn_grid_count(i);
		/* (a flyer with a HEIGHT: every unit where it will fly, the first
		too, whose model stands on the marker) */
		hovers = forge_ai_spawn_hover_point(i, 0, &hover);
		if (units < 2 && !hovers)
			continue;
		unit_definition = forge_ai_actor_unit_definition(inst->tag_path);
		if (unit_definition == NONE)
			continue;
		fwd.i = (float)cosine(inst->yaw);
		fwd.j = (float)sine(inst->yaw);
		fwd.k = 0.0f;
		up.i = 0.0f;
		up.j = 0.0f;
		up.k = 1.0f;
		for (unit = hovers ? 0 : 1; unit < (units > 1 ? units : 1); unit++)
		{
			union real_point3d point, start;

			if (unit == 0)
			{
				start.x = inst->x;
				start.y = inst->y;
				start.z = inst->z;
			}
			else if (!forge_ai_spawn_grid_point(i, unit, &start))
				continue;
			point = start;
			if (hovers && forge_ai_spawn_hover_point(i, unit, &point))
			{
				float from[3], to[3];

				/* (the line from where it stands up to its height, gold) */
				from[0] = start.x;
				from[1] = start.y;
				from[2] = start.z + 0.1f;
				to[0] = point.x;
				to[1] = point.y;
				to[2] = point.z;
				draw_volume_line(from, to, 0, i == g_forge.grabbed_live_index);
			}
			if (render_frustum_sphere_visible(&render.frustum, &point, 2.0f))
			{
				forge_model_look_use(unit_definition, inst->tag_path);
				draw_native_object_model_at(unit_definition, NONE, NULL, &point, &fwd, &up, 0, 0, 0);
			}
		}
	}

	for (hill_id = 0; hill_id < 16; hill_id++)
	{
		int node_indices[32];
		float node_angles[32];
		int ncount = 0;
		int hill_grabbed = (g_forge.koth_group_placing && g_forge.koth_group_hill_id == hill_id) ? 1 : 0;
		float cx_h = 0.0f, cy_h = 0.0f;
		int a, b;

		for (i = 0; i < g_forge.live_instance_count && ncount < 32; i++)
		{
			struct forge_live_instance const *inst = &g_forge.live_instances[i];
			if (!inst->active || inst->group_tag != 'flag')
				continue;
			if (inst->netgame_flag_type != 8 /* _netgame_flag_hill */ && strstr(inst->tag_path, "koth") == NULL)
				continue;
			if (inst->team_designator != hill_id)
				continue;
			node_indices[ncount++] = i;
			cx_h += inst->x;
			cy_h += inst->y;
			if (i == g_forge.grabbed_live_index)
				hill_grabbed = 1;
		}

		if (ncount >= 2 && hill_grabbed)
		{
			cx_h /= (float)ncount;
			cy_h /= (float)ncount;

			for (a = 0; a < ncount; a++)
			{
				struct forge_live_instance const *na = &g_forge.live_instances[node_indices[a]];
				node_angles[a] = (float)atan2((double)(na->y - cy_h), (double)(na->x - cx_h));
			}
			for (a = 0; a < ncount - 1; a++)
			{
				for (b = a + 1; b < ncount; b++)
				{
					if (node_angles[b] < node_angles[a])
					{
						float ta = node_angles[a];
						int ti = node_indices[a];
						node_angles[a] = node_angles[b];
						node_indices[a] = node_indices[b];
						node_angles[b] = ta;
						node_indices[b] = ti;
					}
				}
			}

			for (a = 0; a < ncount; a++)
			{
				int nb = (a + 1) % ncount;
				struct forge_live_instance const *inst0 = &g_forge.live_instances[node_indices[a]];
				struct forge_live_instance const *inst1 = &g_forge.live_instances[node_indices[nb]];
				union real_point3d p0, p1;
				p0.x = inst0->x;
				p0.y = inst0->y;
				p0.z = inst0->z;
				p1.x = inst1->x;
				p1.y = inst1->y;
				p1.z = inst1->z;
				draw_translucent_beam_3d(&p0, &p1, _marker_color_koth_gold, 1.0f);
			}
		}
	}
}

/* how long RANDOM's preview shows each rank */
#define FORGE_RANDOM_PREVIEW_MILLISECONDS 1200u

static void render_spawn_palette_3d_preview(long object_index, void const *lighting_ptr)
{
	int i, match_count = 0, chosen_idx = -1;
	struct forge_catalog_entry const *entry;
	union real_point3d preview_pos;
	union real_vector3d preview_fwd, preview_up, cam_right;
	float dist, angle;
	int marker_kind = -1, marker_color = 0;
	uint32_t actual_grp = 0;
	uint32_t load_group;
	long obj_def_idx;
	int generator;

	if (g_forge.active_modal != _forge_modal_spawn_palette || g_forge.h3_menu_stage != 1)
		return;

	{
		extern int forge_palette_filtered_indices(int *out_indices, int max_out);
		int filtered[512];
		int count = forge_palette_filtered_indices(filtered, 512);

		if (g_forge.palette_cursor >= 0 && g_forge.palette_cursor < count)
			chosen_idx = filtered[g_forge.palette_cursor];
		(void)match_count;
		/* (a group's row is no tag to read) */
		if (chosen_idx >= 0 && (g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_AI_MENU ||
			g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_FOLDER ||
			g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_FF_MENU ||
			g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_VOLUME ||
			g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_AI_ROUTE ||
			g_forge.catalog[chosen_idx].group_tag == FORGE_GROUP_EVENT))
		{
			chosen_idx = -1;
		}
		/* (RANDOM shows each of its group's ranks in turn) */
		if (chosen_idx >= 0 && forge_ai_row_is_random(&g_forge.catalog[chosen_idx]))
		{
			int group = forge_ai_row_group(&g_forge.catalog[chosen_idx]);
			int ranks[32];
			int rank_count = 0;

			for (i = 0; i < g_forge.catalog_count && rank_count < (int)NUMBEROF(ranks); i++)
			{
				struct forge_catalog_entry const *row = &g_forge.catalog[i];

				if (row->group_tag == FORGE_GROUP_AI_SPAWN && !forge_ai_row_is_random(row) &&
					forge_ai_row_group(row) == group && forge_catalog_entry_allowed(row))
				{
					ranks[rank_count++] = i;
				}
			}
			chosen_idx = rank_count > 0 ?
				ranks[(system_milliseconds() / FORGE_RANDOM_PREVIEW_MILLISECONDS) % (unsigned long)rank_count] : -1;
		}
	}
	if (chosen_idx < 0)
		return;

	entry = &g_forge.catalog[chosen_idx];
	/* (an effect, an emitter, a decal: openforge_3d_mode.c's live preview shows
	the real one in the world) */
	if (entry->category == _forge_cat_effects || entry->category == _forge_cat_decals)
		return;

	/* An actor shows as the unit it is, read as any other palette tag is */
	load_group = entry->group_tag == FORGE_GROUP_AI_SPAWN ? 'actv' : entry->group_tag;
	/* (and a generator as its model: forge_generator_model_tag) */
	generator = strstr(entry->tag_path, "firefight_generator") != NULL;

	/* Check if this catalog entry is one of our 3D Translucent Spawn/Teleporter/Objective Markers!
	(A vehicle's, a weapon's or a powerup's marker is where it goes back to in
	the world: here it is shown as itself) */
	if (load_group != 'actv' && load_group != 'vehi' && load_group != 'weap' && load_group != 'eqip' && !generator &&
		resolve_marker_kind_and_color(entry->group_tag, entry->tag_path, -1, -1, &marker_kind, &marker_color))
	{
		ensure_objective_marker_meshes_loaded();
		if (marker_kind >= 0 && marker_kind < NUMBER_OF_MARKER_MESH_KINDS &&
			s_marker_meshes.meshes[marker_kind].valid)
		{
			dist = 1.45f;
			cross_product3d(&render.camera.forward, &render.camera.up, &cam_right);
			preview_pos.x = render.camera.position.x + render.camera.forward.i * dist + cam_right.i * 0.42f - render.camera.up.i * 0.18f;
			preview_pos.y = render.camera.position.y + render.camera.forward.j * dist + cam_right.j * 0.42f - render.camera.up.j * 0.18f;
			preview_pos.z = render.camera.position.z + render.camera.forward.k * dist + cam_right.k * 0.42f - render.camera.up.k * 0.18f;

			angle = (float)(system_milliseconds() % 6000u) * (6.2831853f / 6000.0f);
			preview_fwd.i = (float)cosine(angle);
			preview_fwd.j = (float)sine(angle);
			preview_fwd.k = 0.0f;
			preview_up.i = 0.0f;
			preview_up.j = 0.0f;
			preview_up.k = 1.0f;

			draw_translucent_marker_hw_parts(
				&preview_pos,
				&preview_fwd,
				&preview_up,
				s_marker_meshes.meshes[marker_kind].radius,
				1.15f,
				s_marker_meshes.meshes[marker_kind].parts,
				s_marker_meshes.meshes[marker_kind].part_count,
				marker_color,
				1,
				1);
			return;
		}
	}

	/* Debounce disk-backed runtime tag loading by 200 ms so rapid scrolling in the Spawn Palette never freezes */
	{
		static uint32_t s_preview_debounce_group = 0;
		static char s_preview_debounce_path[256] = "";
		static unsigned long s_preview_debounce_ms = 0;
		int already_in_ram = 0;
		int di;

		for (di = 0; di < s_dyn_tags.count; di++)
		{
			if (s_dyn_tags.entries[di].group_tag == load_group &&
				_stricmp(s_dyn_tags.entries[di].tag_path, entry->tag_path) == 0)
			{
				already_in_ram = 1;
				break;
			}
		}
		if (!already_in_ram && find_native_or_mp_variant_tag(load_group, entry->tag_path) != NONE)
			already_in_ram = 1;

		if (!already_in_ram)
		{
			unsigned long now_ms = system_milliseconds();
			if (s_preview_debounce_group != load_group ||
				_stricmp(s_preview_debounce_path, entry->tag_path) != 0)
			{
				s_preview_debounce_group = load_group;
				snprintf(s_preview_debounce_path, sizeof(s_preview_debounce_path), "%s", entry->tag_path);
				s_preview_debounce_ms = now_ms;
				return;
			}
			if (now_ms - s_preview_debounce_ms < 200u)
				return;
		}
	}

	obj_def_idx = generator ? forge_generator_model_tag() :
		load_group == 'actv' ? forge_ai_actor_unit_definition(entry->tag_path) :
		forge_resolve_engine_tag(entry->group_tag, entry->tag_path, &actual_grp);
	if (obj_def_idx == NONE)
		return;

	dist = 1.55f;
	cross_product3d(&render.camera.forward, &render.camera.up, &cam_right);
	preview_pos.x = render.camera.position.x + render.camera.forward.i * dist + cam_right.i * 0.42f - render.camera.up.i * 0.14f;
	preview_pos.y = render.camera.position.y + render.camera.forward.j * dist + cam_right.j * 0.42f - render.camera.up.j * 0.14f;
	preview_pos.z = render.camera.position.z + render.camera.forward.k * dist + cam_right.k * 0.42f - render.camera.up.k * 0.14f;

	angle = (float)(system_milliseconds() % 6000u) * (6.2831853f / 6000.0f);
	preview_fwd.i = (float)cosine(angle);
	preview_fwd.j = (float)sine(angle);
	preview_fwd.k = 0.0f;
	preview_up.i = 0.0f;
	preview_up.j = 0.0f;
	preview_up.k = 1.0f;
	/* (a drop area stands, as it is placed and as its pods land: its model's
	x down, turning about its length; and lower, as it stands up from its
	base) */
	if (entry->group_tag == 'scen' && _stricmp(entry->tag_path, "firefight\\props\\drop_area_pod") == 0)
	{
		preview_up = preview_fwd;
		preview_fwd.i = 0.0f;
		preview_fwd.j = 0.0f;
		preview_fwd.k = -1.0f;
		preview_pos.z -= 0.25f;
	}

	forge_model_look_use(obj_def_idx, load_group == 'actv' ? entry->tag_path : NULL);
	draw_native_object_model_at(
		obj_def_idx,
		object_index,
		lighting_ptr,
		&preview_pos,
		&preview_fwd,
		&preview_up,
		0,
		1,
		0);
}

static void forge_clear_negative_dyn_tag(uint32_t group_tag, char const *tag_path)
{
	int i;
	if (!tag_path || !tag_path[0])
		return;
	for (i = 0; i < s_dyn_tags.count; i++)
	{
		if (s_dyn_tags.entries[i].group_tag == group_tag &&
			s_dyn_tags.entries[i].definition_index == NONE &&
			_stricmp(s_dyn_tags.entries[i].tag_path, tag_path) == 0)
		{
			if (i + 1 < s_dyn_tags.count)
			{
				memmove(&s_dyn_tags.entries[i], &s_dyn_tags.entries[i + 1],
					(size_t)(s_dyn_tags.count - i - 1) * sizeof(s_dyn_tags.entries[0]));
			}
			s_dyn_tags.count--;
			i--;
		}
	}
}

static int forge_sentinel_file_exists(char const *path)
{
	FILE *fp;
	if (!path || !path[0])
		return 0;
	fp = fopen(path, "rb");
	if (fp)
	{
		fclose(fp);
		return 1;
	}
	return 0;
}

static int forge_sentinel_ocetags_reachable(void)
{
	char safe_stem[128];
	char cand[512];
	char const *shared_root;
	static char const *const s_dirs[] = {
		"OpenForge/custom_tags",
		"OpenForge/cached_tags",
		"OpenForge/cosmetics/elites"
	};
	int i;

	if (find_native_or_mp_variant_tag('bipd', "characters\\sentinel\\sentinel") != NONE)
		return 1;

	forge_make_safe_ocetags_stem('bipd', "characters\\sentinel\\sentinel", safe_stem, sizeof(safe_stem));
	for (i = 0; i < 3; i++)
	{
		snprintf(cand, sizeof(cand), "%s/%s.ocetags", s_dirs[i], safe_stem);
		if (forge_sentinel_file_exists(cand))
			return 1;
	}
	shared_root = openforge_shared_root();
	if (shared_root && shared_root[0])
	{
		snprintf(cand, sizeof(cand), "%s/cosmetics/elites/%s.ocetags", shared_root, safe_stem);
		if (forge_sentinel_file_exists(cand))
			return 1;
		snprintf(cand, sizeof(cand), "%s/custom_tags/%s.ocetags", shared_root, safe_stem);
		if (forge_sentinel_file_exists(cand))
			return 1;
	}
	return 0;
}

static int forge_ensure_sentinel_ocetags_extracted(void)
{
	static char const *const s_donor_maps[] = {
		"c20.map", "c40.map", "d40.map", "c10.map"
	};
	char const *data_root;
	char const *shared_root;
	int i;

	if (forge_sentinel_ocetags_reachable())
		return 1;
	if (s_sentinel_boot_checked)
		return 0;
	s_sentinel_boot_checked = 1;

	data_root = getenv("HALO_DATA_ROOT");
	shared_root = openforge_shared_root();

	for (i = 0; i < (int)(sizeof(s_donor_maps) / sizeof(s_donor_maps[0])); i++)
	{
		char const *mname = s_donor_maps[i];
		char cand[512];
		char resolved[512];
		char alt[512];

		cand[0] = '\0';
		resolved[0] = '\0';

		if (forge_sentinel_file_exists(mname))
		{
			snprintf(cand, sizeof(cand), "%s", mname);
		}
		else
		{
			snprintf(alt, sizeof(alt), "maps\\%s", mname);
			if (forge_sentinel_file_exists(alt))
				snprintf(cand, sizeof(cand), "%s", alt);
			else
			{
				snprintf(alt, sizeof(alt), "GAME MAPS\\%s", mname);
				if (forge_sentinel_file_exists(alt))
					snprintf(cand, sizeof(cand), "%s", alt);
				else
				{
					snprintf(alt, sizeof(alt), "assets\\maps\\%s", mname);
					if (forge_sentinel_file_exists(alt))
						snprintf(cand, sizeof(cand), "%s", alt);
				}
			}
		}

		if (!cand[0] && data_root && data_root[0])
		{
			snprintf(alt, sizeof(alt), "%s\\maps\\%s", data_root, mname);
			if (forge_sentinel_file_exists(alt))
				snprintf(cand, sizeof(cand), "%s", alt);
			else
			{
				snprintf(alt, sizeof(alt), "%s\\%s", data_root, mname);
				if (forge_sentinel_file_exists(alt))
					snprintf(cand, sizeof(cand), "%s", alt);
			}
		}

		if (!cand[0] && shared_root && shared_root[0])
		{
			snprintf(alt, sizeof(alt), "%s\\xbox_cache\\%s", shared_root, mname);
			if (forge_sentinel_file_exists(alt))
				snprintf(cand, sizeof(cand), "%s", alt);
		}

		if (!cand[0])
		{
			snprintf(alt, sizeof(alt), "OpenForge\\cached_tags\\xbox_cache\\%s", mname);
			if (forge_sentinel_file_exists(alt))
				snprintf(cand, sizeof(cand), "%s", alt);
		}

		if (!cand[0])
			continue;

		if (!forge_get_readable_donor_map_path(cand, resolved, sizeof(resolved)))
			snprintf(resolved, sizeof(resolved), "%s", cand);

		if (forge_extract_tag_from_donor_map_to_ocetags(
				resolved, 'bipd', "characters\\sentinel\\sentinel", "Forerunner Sentinel"))
		{
			snprintf(s_avatar_donor_name[1], sizeof(s_avatar_donor_name[1]), "%s (CACHED)", mname);
			forge_clear_negative_dyn_tag('bipd', "characters\\sentinel\\sentinel");
			s_avatar_resolved[1] = 0;
			s_avatar_bipd_handle[1] = NONE;
			s_sentinel_avail_cached = 1;
			platform_log("Forge: extracted Sentinel biped from %s", mname);
			return 1;
		}
	}

	return 0;
}

static long forge_resolve_avatar_bipd(int avatar_id, int *out_effective_avatar)
{
	int want_sentinel = (avatar_id == _forge_avatar_sentinel) ? 1 : 0;
	uint32_t actual_grp = 'bipd';

	if (want_sentinel)
	{
		if (!s_avatar_resolved[1] || s_avatar_bipd_handle[1] == NONE)
		{
			forge_ensure_sentinel_ocetags_extracted();
			s_avatar_resolved[1] = 1;
			s_avatar_bipd_handle[1] = forge_resolve_engine_tag('bipd', "characters\\sentinel\\sentinel", &actual_grp);
		}
		if (s_avatar_bipd_handle[1] != NONE)
		{
			if (out_effective_avatar)
				*out_effective_avatar = avatar_id;
			return s_avatar_bipd_handle[1];
		}
	}

	if (!s_avatar_resolved[0] || s_avatar_bipd_handle[0] == NONE)
	{
		s_avatar_resolved[0] = 1;
		s_avatar_bipd_handle[0] = forge_resolve_engine_tag('bipd', "characters\\monitor\\monitor", &actual_grp);
	}
	if (out_effective_avatar)
		*out_effective_avatar = _forge_avatar_guilty_spark;
	return s_avatar_bipd_handle[0];
}

char const *forge_monitor_avatar_name(int avatar_id)
{
	switch (avatar_id)
	{
	case _forge_avatar_sentinel:       return "FORERUNNER SENTINEL";
	case _forge_avatar_guilty_spark:
	default:                           return "343 GUILTY SPARK";
	}
}

char const *forge_monitor_hud_mode_name(int hud_mode)
{
	switch (hud_mode)
	{
	case _forge_monitor_hud_blue:   return "BLUE";
	case _forge_monitor_hud_yellow: return "YELLOW";
	case _forge_monitor_hud_off:    return "OFF";
	case _forge_monitor_hud_auto:
	default:                        return "AUTO (BLUE/YELLOW)";
	}
}

int forge_monitor_avatar_is_available(int avatar_id)
{
	if (avatar_id == _forge_avatar_sentinel)
	{
		if (s_sentinel_avail_cached >= 0)
			return s_sentinel_avail_cached;
		if (forge_sentinel_ocetags_reachable() || forge_ensure_sentinel_ocetags_extracted())
			s_sentinel_avail_cached = 1;
		else
			s_sentinel_avail_cached = 0;
		return s_sentinel_avail_cached;
	}
	return 1;
}

char const *forge_monitor_avatar_donor_label(int avatar_id)
{
	if (avatar_id == _forge_avatar_sentinel)
	{
		int i;
		int is_dyn = 0;

		if (!forge_monitor_avatar_is_available(avatar_id))
			return "FALLBACK: 343 SPARK";
		for (i = 0; i < s_dyn_tags.count; i++)
		{
			if (s_dyn_tags.entries[i].group_tag == 'bipd' &&
				s_dyn_tags.entries[i].definition_index != NONE &&
				_stricmp(s_dyn_tags.entries[i].tag_path, "characters\\sentinel\\sentinel") == 0)
			{
				is_dyn = 1;
				break;
			}
		}
		if (!is_dyn && find_native_or_mp_variant_tag('bipd', "characters\\sentinel\\sentinel") != NONE)
			return "CURRENT MAP";
		return s_avatar_donor_name[1];
	}
	return s_avatar_donor_name[0];
}

void forge_monitor_avatar_invalidate_cache(void)
{
	s_avatar_resolved[0] = 0;
	s_avatar_resolved[1] = 0;
	s_avatar_bipd_handle[0] = NONE;
	s_avatar_bipd_handle[1] = NONE;
	s_sentinel_avail_cached = -1;
}

static void forge_set_monitor_look_colors(int effective_avatar)
{
	memset(&s_model_look, 0, sizeof(s_model_look));
	s_model_look.active = 1;
	s_model_look.hide_plasma_shield = (effective_avatar == _forge_avatar_sentinel) ? 1 : 0;
	s_model_look.colored[0] = 1;
	s_model_look.colored[1] = 1;
	s_model_look.colored[2] = 1;
	s_model_look.colored[3] = 1;
	if (effective_avatar == _forge_avatar_sentinel)
	{
		s_model_look.colors[0][0] = 0.78f; s_model_look.colors[0][1] = 0.80f; s_model_look.colors[0][2] = 0.84f;
		s_model_look.colors[1][0] = 0.95f; s_model_look.colors[1][1] = 0.80f; s_model_look.colors[1][2] = 0.30f;
	}
	else
	{
		s_model_look.colors[0][0] = 0.28f; s_model_look.colors[0][1] = 0.72f; s_model_look.colors[0][2] = 1.0f;
		s_model_look.colors[1][0] = 0.65f; s_model_look.colors[1][1] = 0.90f; s_model_look.colors[1][2] = 1.0f;
	}
	memcpy(s_model_look.colors[2], s_model_look.colors[0], sizeof(s_model_look.colors[2]));
	memcpy(s_model_look.colors[3], s_model_look.colors[1], sizeof(s_model_look.colors[3]));
}

static void render_monitor_avatar_3d_preview(D3DVIEWPORT8 const *base_vp, D3DVIEWPORT8 const *front_vp)
{
	int target_avatar;
	int eff_avatar = _forge_avatar_guilty_spark;
	long obj_def_idx;
	uint8_t const *obj_def;
	float rad, center_z, preview_scale;
	short wx0, wy0, wx1, wy1;
	short rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
	union real_point3d p0, p1, p2, preview_pos;
	real_point2d s0, s1, s2;
	union real_vector3d cam_right, preview_fwd, preview_up;
	float box_h, base_dist, dist, dx_per_right, dy_per_up, target_cx, target_cy, off_r, off_u, angle;

	target_avatar = (g_forge.active_modal == _forge_modal_monitor_avatar &&
		g_forge.avatar_modal_cursor >= 0 && g_forge.avatar_modal_cursor < NUMBER_OF_FORGE_MONITOR_AVATARS)
		? g_forge.avatar_modal_cursor
		: g_forge.monitor_avatar;

	obj_def_idx = forge_resolve_avatar_bipd(target_avatar, &eff_avatar);
	if (obj_def_idx == NONE)
		return;
	obj_def = (uint8_t const *)tag_get(tag_get_group_tag(obj_def_idx), obj_def_idx);
	if (!obj_def)
		return;

	wx0 = (short)(render.camera.window_bounds.x0 - render.camera.viewport_bounds.x0);
	wy0 = (short)(render.camera.window_bounds.y0 - render.camera.viewport_bounds.y0);
	wx1 = (short)(render.camera.window_bounds.x1 - render.camera.viewport_bounds.x0);
	wy1 = (short)(render.camera.window_bounds.y1 - render.camera.viewport_bounds.y0);
	forge_avatar_preview_get_screen_rect(wx0, wy0, wx1, wy1, (int)g_forge.active_modal, &rx0, &ry0, &rx1, &ry1);
	if (rx1 <= rx0 || ry1 <= ry0)
		return;

	if (base_vp && base_vp->Width > 0 && base_vp->Height > 0)
	{
		long bx0 = (long)base_vp->X + (long)rx0;
		long by0 = (long)base_vp->Y + (long)ry0;
		long bx1 = (long)base_vp->X + (long)rx1;
		long by1 = (long)base_vp->Y + (long)ry1;
		long vp_x1 = (long)base_vp->X + (long)base_vp->Width;
		long vp_y1 = (long)base_vp->Y + (long)base_vp->Height;
		if (bx0 < (long)base_vp->X) bx0 = (long)base_vp->X;
		if (by0 < (long)base_vp->Y) by0 = (long)base_vp->Y;
		if (bx1 > vp_x1) bx1 = vp_x1;
		if (by1 > vp_y1) by1 = vp_y1;
		if (bx1 > bx0 && by1 > by0)
		{
			D3DVIEWPORT8 box_vp = *base_vp;
			box_vp.X = (DWORD)bx0;
			box_vp.Y = (DWORD)by0;
			box_vp.Width = (DWORD)(bx1 - bx0);
			box_vp.Height = (DWORD)(by1 - by0);
			D3DDevice_SetViewport(&box_vp);
			D3DDevice_Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF061224u, 1.0f, 0);
		}
	}
	if (front_vp)
		D3DDevice_SetViewport((D3DVIEWPORT8 *)front_vp);

	box_h = (float)(ry1 - ry0);
	base_dist = (eff_avatar == _forge_avatar_guilty_spark) ? 1.55f : 2.10f;
	dist = base_dist * (140.0f / (box_h > 48.0f ? box_h : 48.0f));
	cross_product3d(&render.camera.forward, &render.camera.up, &cam_right);
	{
		float len = (float)sqrt((double)(cam_right.i * cam_right.i + cam_right.j * cam_right.j + cam_right.k * cam_right.k));
		if (len > 0.0001f)
		{
			cam_right.i /= len;
			cam_right.j /= len;
			cam_right.k /= len;
		}
	}

	p0.x = render.camera.position.x + render.camera.forward.i * dist;
	p0.y = render.camera.position.y + render.camera.forward.j * dist;
	p0.z = render.camera.position.z + render.camera.forward.k * dist;
	p1.x = p0.x + cam_right.i * 0.25f;
	p1.y = p0.y + cam_right.j * 0.25f;
	p1.z = p0.z + cam_right.k * 0.25f;
	p2.x = p0.x + render.camera.up.i * 0.25f;
	p2.y = p0.y + render.camera.up.j * 0.25f;
	p2.z = p0.z + render.camera.up.k * 0.25f;

	if (!render_camera_world_to_screen(&render.camera, &render.frustum, &p0, &s0) ||
		!render_camera_world_to_screen(&render.camera, &render.frustum, &p1, &s1) ||
		!render_camera_world_to_screen(&render.camera, &render.frustum, &p2, &s2))
	{
		return;
	}

	dx_per_right = (s1.x - s0.x) / 0.25f;
	dy_per_up = (s2.y - s0.y) / 0.25f;
	if (fabs((double)dx_per_right) < 1.0 || fabs((double)dy_per_up) < 1.0)
		return;

	target_cx = (float)(rx0 + rx1) * 0.5f + (float)render.camera.viewport_bounds.x0;
	target_cy = (float)(ry0 + ry1) * 0.5f + (float)render.camera.viewport_bounds.y0;
	off_r = (target_cx - s0.x) / dx_per_right;
	off_u = (target_cy - s0.y) / dy_per_up;

	preview_pos.x = p0.x + cam_right.i * off_r + render.camera.up.i * off_u;
	preview_pos.y = p0.y + cam_right.j * off_r + render.camera.up.j * off_u;
	preview_pos.z = p0.z + cam_right.k * off_r + render.camera.up.k * off_u;

	rad = *(float const *)(obj_def + 0x04u);
	if (!(rad > 0.1f && rad < 100.0f))
		rad = 1.5f;
	preview_scale = 0.52f / ((rad > 0.15f) ? rad : 0.52f);
	if (preview_scale < 0.035f) preview_scale = 0.035f;
	if (preview_scale > 1.35f) preview_scale = 1.35f;
	center_z = *(float const *)(obj_def + 0x10u);
	if (center_z > -2.0f && center_z < 4.0f)
		preview_pos.z -= center_z * preview_scale;

	angle = (float)(system_milliseconds() % 7000u) * (6.2831853f / 7000.0f);
	preview_fwd.i = (float)cosine(angle);
	preview_fwd.j = (float)sine(angle);
	preview_fwd.k = 0.0f;
	preview_up.i = 0.0f;
	preview_up.j = 0.0f;
	preview_up.k = 1.0f;

	forge_set_monitor_look_colors(eff_avatar);
	draw_native_object_model_at(
		obj_def_idx,
		NONE,
		NULL,
		&preview_pos,
		&preview_fwd,
		&preview_up,
		0,
		1,
		0);
}

void forge_render_world_3d_overlays(void const *lighting_ptr)
{
	if (!g_forge_session_enabled || !g_forge.initialized)
		return;
	if (g_forge.mode == _forge_mode_3d_monitor && g_forge.third_person_view && !s_local_monitor_drawn_this_frame)
	{
		long local_unit = player_control_get_unit_index(0);
		if (local_unit != NONE)
			forge_monitor_render_player_unit(local_unit, lighting_ptr, 0);
	}
	s_local_monitor_drawn_this_frame = 0;
	render_world_objective_and_spawn_markers();
	/* (the palette's model on top of everything: drawn in the front sliver of
	the depth range, so nothing of the level is nearer, its own parts still in
	order. The first-person flag does not do it: the weapon is drawn before the
	level, which a stencil keeps off it, and this after) */
	if (g_forge.active_modal == _forge_modal_spawn_palette ||
		g_forge.active_modal == _forge_modal_monitor_avatar ||
		(g_forge.active_modal == _forge_modal_map_options &&
		 (g_forge.map_options_cursor == 4 || g_forge.map_options_cursor == 5)))
	{
		D3DVIEWPORT8 viewport, front;

		D3DDevice_GetViewport(&viewport);
		front = viewport;
		front.MinZ = 0.0f;
		front.MaxZ = 0.01f;
		if (g_forge.active_modal == _forge_modal_spawn_palette)
		{
			D3DDevice_SetViewport(&front);
			render_spawn_palette_3d_preview(NONE, lighting_ptr);
		}
		else
		{
			render_monitor_avatar_3d_preview(&viewport, &front);
		}
		D3DDevice_SetViewport(&viewport);
	}
}

int forge_monitor_render_player_unit(long object_index, void const *lighting_ptr, unsigned long flags)
{
	struct unit_datum *unit;
	int req_avatar = _forge_avatar_guilty_spark;
	int eff_avatar = _forge_avatar_guilty_spark;
	long avatar_handle;

	if (!g_forge_session_enabled || object_index == NONE)
		return 0;

	/* Check if this object is a player biped in Forge Monitor mode (per-player in MP!) */
	unit = (struct unit_datum *)object_try_and_get_and_verify_type(object_index, _object_mask_biped);
	if (!unit || unit->object.type != _object_type_biped || unit->unit.player_index == NONE)
		return 0;

	if (!forge_is_unit_in_monitor_mode(object_index))
		return 0;

	if (flags & (1u << 1)) /* Skip shadow pass for Monitor */
		return 1;

	if (object_index == player_control_get_unit_index(0))
	{
		req_avatar = g_forge.monitor_avatar;
	}
	else
	{
		int p_abs = (int)((uint32_t)unit->unit.player_index & 0xFFFFu);
		req_avatar = (p_abs >= 0 && p_abs < 128)
			? (int)g_forge.player_monitor_avatar[p_abs]
			: _forge_avatar_guilty_spark;
	}
	avatar_handle = forge_resolve_avatar_bipd(req_avatar, &eff_avatar);
	if (avatar_handle == NONE)
		return 0;

	if (object_index == player_control_get_unit_index(0))
	{
		union real_point3d pos;
		union real_vector3d fwd, up;
		float cy, sy, cp, sp;

		if (!g_forge.third_person_view)
			return 1;
		s_local_monitor_drawn_this_frame = 1;

		/* Place local Monitor at exact live camera anchor (draw_native_object_model_at adds +0.55f to Z) */
		pos.x = g_forge.cam_x;
		pos.y = g_forge.cam_y;
		pos.z = g_forge.cam_z - 0.55f;

		cy = (float)cosine(g_forge.cam_yaw);
		sy = (float)sine(g_forge.cam_yaw);
		cp = (float)cosine(g_forge.cam_pitch);
		sp = (float)sine(g_forge.cam_pitch);
		fwd.i = cy * cp;
		fwd.j = sy * cp;
		fwd.k = sp;
		up.i = -cy * sp;
		up.j = -sy * sp;
		up.k = cp;

		return draw_native_object_model_at(
			avatar_handle,
			NONE,
			lighting_ptr,
			&pos,
			&fwd,
			&up,
			eff_avatar + 1,
			0,
			flags);
	}

	{
		union real_point3d pos = unit->object.position;
		union real_vector3d fwd = unit->object.forward;
		union real_vector3d up = unit->object.up;
		int p_abs = (int)((uint32_t)unit->unit.player_index & 0xFFFFu);

		if (p_abs >= 0 && p_abs < 128 && g_forge.player_has_monitor_pos[p_abs])
		{
			float rx = g_forge.player_has_render_pos[p_abs]
				? g_forge.player_monitor_render_pos[p_abs][0]
				: g_forge.player_monitor_pos[p_abs][0];
			float ry = g_forge.player_has_render_pos[p_abs]
				? g_forge.player_monitor_render_pos[p_abs][1]
				: g_forge.player_monitor_pos[p_abs][1];
			float rz = g_forge.player_has_render_pos[p_abs]
				? g_forge.player_monitor_render_pos[p_abs][2]
				: g_forge.player_monitor_pos[p_abs][2];
			float ryaw = g_forge.player_has_render_pos[p_abs]
				? g_forge.player_monitor_render_yaw[p_abs]
				: g_forge.player_monitor_yaw[p_abs];
			float rpitch = g_forge.player_has_render_pos[p_abs]
				? g_forge.player_monitor_render_pitch[p_abs]
				: g_forge.player_monitor_pitch[p_abs];
			float cy = (float)cosine(ryaw);
			float sy = (float)sine(ryaw);
			float cp = (float)cosine(rpitch);
			float sp = (float)sine(rpitch);

			pos.x = rx;
			pos.y = ry;
			pos.z = rz - 0.55f;
			fwd.i = cy * cp;
			fwd.j = sy * cp;
			fwd.k = sp;
			up.i = -cy * sp;
			up.j = -sy * sp;
			up.k = cp;
		}

		return draw_native_object_model_at(
			avatar_handle,
			NONE,
			lighting_ptr,
			&pos,
			&fwd,
			&up,
			eff_avatar + 1,
			0,
			flags);
	}
}

/* MANIFEST.BIN AND THE DONOR MAP .OCETAGS EXTRACTOR */

#define FORGE_MANIFEST_MAGIC 0x464E4D4Fu /* 'OMNF' */

struct forge_manifest_bin_record
{
	uint32_t group_tag;
	uint32_t path_hash;
	uint32_t compressed_size;
	uint8_t is_custom;
	uint8_t category;
	uint16_t pad;
	char tag_path[256];
	char custom_name[64];
	char file_name[128];
};

static uint32_t forge_fnv1a_hash_ci(uint32_t grp, char const *s)
{
	uint32_t h = 2166136261u ^ grp;
	if (s)
	{
		while (*s)
		{
			unsigned char c = (unsigned char)*s++;
			if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
			if (c == '/') c = '\\';
			h ^= (uint32_t)c;
			h *= 16777619u;
		}
	}
	return h;
}

static void forge_make_safe_ocetags_stem(uint32_t grp, char const *tag_path, char *out_stem, size_t out_sz)
{
	char const *leaf = tag_path;
	char const *p;
	char clean[64];
	size_t ci = 0;
	uint32_t h;
	char gstr[5];

	if (!tag_path) tag_path = "tag";
	for (p = tag_path; *p; p++)
	{
		if (*p == '\\' || *p == '/')
			leaf = p + 1;
	}
	for (p = leaf; *p && ci + 1 < sizeof(clean); p++)
	{
		char c = *p;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
			clean[ci++] = c;
		else if (c == ' ')
			clean[ci++] = '_';
	}
	if (ci == 0)
	{
		clean[0] = 't'; clean[1] = 'a'; clean[2] = 'g'; ci = 3;
	}
	clean[ci] = '\0';
	gstr[0] = (char)((grp >> 24) & 0xFF);
	gstr[1] = (char)((grp >> 16) & 0xFF);
	gstr[2] = (char)((grp >> 8) & 0xFF);
	gstr[3] = (char)(grp & 0xFF);
	gstr[4] = '\0';
	for (ci = 0; ci < 4; ci++)
	{
		if (!((gstr[ci] >= 'a' && gstr[ci] <= 'z') || (gstr[ci] >= 'A' && gstr[ci] <= 'Z') || (gstr[ci] >= '0' && gstr[ci] <= '9')))
			gstr[ci] = '_';
	}
	h = forge_fnv1a_hash_ci(grp, tag_path);
	snprintf(out_stem, out_sz, "%s_%s_%08X", gstr, clean, (unsigned int)h);
}

struct forge_str_builder
{
	char *buf;
	size_t len;
	size_t cap;
	int failed;
};

static int fsb_append_bytes(struct forge_str_builder *sb, char const *s, size_t slen)
{
	if (!sb || !s || slen == 0)
		return 1;
	if (sb->failed)
		return 0;
	if (sb->len + slen + 1u > sb->cap)
	{
		size_t ncap = sb->cap ? sb->cap * 2u : 8192u;
		char *nb;
		while (ncap <= sb->len + slen + 1u)
			ncap *= 2u;
		nb = (char *)realloc(sb->buf, ncap);
		if (!nb)
		{
			sb->failed = 1;
			return 0;
		}
		sb->buf = nb;
		sb->cap = ncap;
	}
	memcpy(sb->buf + sb->len, s, slen);
	sb->len += slen;
	sb->buf[sb->len] = '\0';
	return 1;
}

static int fsb_append_str(struct forge_str_builder *sb, char const *s)
{
	return s ? fsb_append_bytes(sb, s, strlen(s)) : 1;
}

static void fsb_append_json_escaped(struct forge_str_builder *sb, char const *s)
{
	char const *p;
	fsb_append_str(sb, "\"");
	if (s)
	{
		for (p = s; *p; p++)
		{
			if (*p == '\\') fsb_append_str(sb, "\\\\");
			else if (*p == '"') fsb_append_str(sb, "\\\"");
			else if (*p == '\n') fsb_append_str(sb, "\\n");
			else if (*p == '\r') fsb_append_str(sb, "\\r");
			else if (*p == '\t') fsb_append_str(sb, "\\t");
			else fsb_append_bytes(sb, p, 1);
		}
	}
	fsb_append_str(sb, "\"");
}

static char *forge_base64_encode_alloc(uint8_t const *in, size_t len, size_t *out_len)
{
	static char const b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t olen = ((len + 2u) / 3u) * 4u;
	char *out = (char *)malloc(olen + 1u);
	size_t i, j = 0;

	if (!out)
		return NULL;
	for (i = 0; i < len; i += 3u)
	{
		uint32_t v = ((uint32_t)in[i]) << 16;
		if (i + 1u < len) v |= ((uint32_t)in[i + 1u]) << 8;
		if (i + 2u < len) v |= (uint32_t)in[i + 2u];
		out[j++] = b64[(v >> 18) & 0x3Fu];
		out[j++] = b64[(v >> 12) & 0x3Fu];
		out[j++] = (i + 1u < len) ? b64[(v >> 6) & 0x3Fu] : '=';
		out[j++] = (i + 2u < len) ? b64[v & 0x3Fu] : '=';
	}
	out[j] = '\0';
	if (out_len)
		*out_len = j;
	return out;
}

static int forge_compress_ocetags_buffer_to_file(char const *out_path, uint8_t const *buf, size_t len)
{
	uLongf cbound;
	uint8_t *cbuf;
	FILE *fp;
	uint32_t magic = 0x5A45434Fu;
	uint32_t ulen = (uint32_t)len;
	z_stream z;
	int zrc;

	if (!out_path || !out_path[0] || !buf || len == 0)
		return 0;
	cbound = (uLongf)(len + (len >> 8) + 64u);
	cbuf = (uint8_t *)malloc((size_t)cbound);
	if (cbuf)
	{
		memset(&z, 0, sizeof(z));
		if (deflateInit(&z, 6) == Z_OK)
		{
			z.next_in = (Bytef *)buf;
			z.avail_in = (uInt)len;
			z.next_out = (Bytef *)cbuf;
			z.avail_out = (uInt)cbound;
			zrc = deflate(&z, Z_FINISH);
			deflateEnd(&z);
			if (zrc == Z_STREAM_END && z.total_out > 0u)
			{
				fp = fopen(out_path, "wb");
				if (fp)
				{
					fwrite(&magic, 4, 1, fp);
					fwrite(&ulen, 4, 1, fp);
					fwrite(cbuf, 1, (size_t)z.total_out, fp);
					fclose(fp);
					free(cbuf);
					return 1;
				}
			}
		}
		free(cbuf);
	}
	fp = fopen(out_path, "wb");
	if (!fp)
		return 0;
	fwrite(buf, 1, len, fp);
	fclose(fp);
	return 1;
}

static uint8_t *forge_donor_read_ext_bitmap_tag(FILE *bitmaps_fp, uint32_t loc_off, uint32_t *out_sz)
{
	uint8_t loc_hdr[16];
	uint32_t name_off, count, off_pos, i;
	long fsz;

	if (out_sz) *out_sz = 0;
	if (!bitmaps_fp)
		return NULL;
	fseek(bitmaps_fp, 0, SEEK_END);
	fsz = ftell(bitmaps_fp);
	if (fsz < 16 || fseek(bitmaps_fp, 0, SEEK_SET) != 0 || fread(loc_hdr, 1, 16, bitmaps_fp) != 16)
		return NULL;
	if (*(uint32_t const *)(loc_hdr + 0) != 1u)
		return NULL;
	name_off = *(uint32_t const *)(loc_hdr + 4);
	off_pos = *(uint32_t const *)(loc_hdr + 8);
	count = *(uint32_t const *)(loc_hdr + 12);
	if (count == 0 || (uint64_t)off_pos + (uint64_t)count * 12u > (uint64_t)fsz)
		return NULL;
	for (i = 0; i < count; i++)
	{
		uint32_t rec[3];
		if (fseek(bitmaps_fp, (long)(off_pos + i * 12u), SEEK_SET) != 0 || fread(rec, 4, 3, bitmaps_fp) != 3)
			break;
		if (rec[2] == loc_off && rec[1] >= 0x6Cu && rec[1] <= 4u * 1024u * 1024u &&
			(uint64_t)rec[2] + (uint64_t)rec[1] <= (uint64_t)fsz)
		{
			uint8_t *buf = (uint8_t *)malloc((size_t)rec[1]);
			if (!buf)
				return NULL;
			if (fseek(bitmaps_fp, (long)rec[2], SEEK_SET) != 0 || fread(buf, 1, (size_t)rec[1], bitmaps_fp) != (size_t)rec[1])
			{
				free(buf);
				return NULL;
			}
			(void)name_off;
			if (out_sz) *out_sz = rec[1];
			return buf;
		}
	}
	return NULL;
}

struct forge_donor_map_ctx
{
	FILE *map_fp;
	FILE *bitmaps_fp;
	FILE *sounds_fp;
	int is_xbox_v5;
	uint32_t tag_off;
	uint32_t tag_sz;
	uint32_t tag_base;
	uint32_t inst_off;
	int32_t tag_count;
	uint32_t vtx_file_off;
	uint32_t idx_file_off;
	uint8_t *tag_buf;
};

static void forge_donor_map_close(struct forge_donor_map_ctx *ctx)
{
	if (!ctx) return;
	if (ctx->map_fp) fclose(ctx->map_fp);
	if (ctx->bitmaps_fp) fclose(ctx->bitmaps_fp);
	if (ctx->sounds_fp) fclose(ctx->sounds_fp);
	free(ctx->tag_buf);
	memset(ctx, 0, sizeof(*ctx));
}

static FILE *forge_open_companion_map(char const *donor_map_path, char const *companion_name)
{
	char path[512];
	char const *slash = strrchr(donor_map_path, '\\');
	FILE *fp;
	if (!slash) slash = strrchr(donor_map_path, '/');
	if (slash)
	{
		size_t dlen = (size_t)(slash - donor_map_path);
		if (dlen < sizeof(path) - 32u)
		{
			memcpy(path, donor_map_path, dlen);
			snprintf(path + dlen, sizeof(path) - dlen, "/%s", companion_name);
			fp = fopen(path, "rb");
			if (fp) return fp;
		}
	}
	snprintf(path, sizeof(path), "maps/%s", companion_name);
	fp = fopen(path, "rb");
	if (fp) return fp;
	snprintf(path, sizeof(path), "custom_maps/%s", companion_name);
	fp = fopen(path, "rb");
	if (fp) return fp;
	snprintf(path, sizeof(path), "C:/Program Files (x86)/Microsoft Games/Halo Custom Edition/maps/%s", companion_name);
	fp = fopen(path, "rb");
	if (fp) return fp;
	snprintf(path, sizeof(path), "C:/Program Files/Microsoft Games/Halo Custom Edition/maps/%s", companion_name);
	return fopen(path, "rb");
}

static int forge_donor_map_open(char const *donor_map_path, struct forge_donor_map_ctx *ctx)
{
	char open_path[512];
	uint8_t hdr[2048];
	uint32_t head_magic, map_ver, inst_addr;

	memset(ctx, 0, sizeof(*ctx));
	if (!donor_map_path || !donor_map_path[0])
		return 0;

	if (is_xbox_version5_map_file(donor_map_path))
	{
		if (!ensure_xbox_map_decompressed_cache(donor_map_path, open_path, sizeof(open_path)))
			return 0;
		ctx->is_xbox_v5 = 1;
	}
	else
	{
		snprintf(open_path, sizeof(open_path), "%s", donor_map_path);
		ctx->is_xbox_v5 = 0;
	}

	ctx->map_fp = fopen(open_path, "rb");
	if (!ctx->map_fp)
		return 0;
	if (fread(hdr, 1, sizeof(hdr), ctx->map_fp) != sizeof(hdr))
	{
		forge_donor_map_close(ctx);
		return 0;
	}
	head_magic = *(uint32_t const *)(hdr + 0x00);
	map_ver = *(uint32_t const *)(hdr + 0x04);
	if (head_magic != 0x68656164u)
	{
		forge_donor_map_close(ctx);
		return 0;
	}
	if (map_ver == 5u)
		ctx->is_xbox_v5 = 1;

	ctx->tag_off = *(uint32_t const *)(hdr + 0x10);
	ctx->tag_sz = *(uint32_t const *)(hdr + 0x14);
	if (ctx->tag_off < 2048u || ctx->tag_sz < 64u || ctx->tag_sz > 128u * 1024u * 1024u)
	{
		forge_donor_map_close(ctx);
		return 0;
	}
	ctx->tag_buf = (uint8_t *)malloc(ctx->tag_sz);
	if (!ctx->tag_buf ||
		fseek(ctx->map_fp, (long)ctx->tag_off, SEEK_SET) != 0 ||
		fread(ctx->tag_buf, 1, ctx->tag_sz, ctx->map_fp) != ctx->tag_sz)
	{
		forge_donor_map_close(ctx);
		return 0;
	}

	inst_addr = *(uint32_t const *)(ctx->tag_buf + 0x00);
	ctx->tag_count = *(int32_t const *)(ctx->tag_buf + 0x0C);
	ctx->inst_off = ctx->is_xbox_v5 ? 0x24u : 0x28u;
	ctx->tag_base = inst_addr - ctx->inst_off;
	if (ctx->tag_count <= 0 || ctx->tag_count > 32768 ||
		ctx->inst_off + (uint32_t)ctx->tag_count * 32u > ctx->tag_sz)
	{
		forge_donor_map_close(ctx);
		return 0;
	}

	if (!ctx->is_xbox_v5)
	{
		uint32_t vtx_off = *(uint32_t const *)(ctx->tag_buf + 0x14);
		uint32_t idx_delta = *(uint32_t const *)(ctx->tag_buf + 0x1C);
		ctx->vtx_file_off = vtx_off;
		ctx->idx_file_off = vtx_off + idx_delta;
		ctx->bitmaps_fp = forge_open_companion_map(donor_map_path, "bitmaps.map");
		ctx->sounds_fp = forge_open_companion_map(donor_map_path, "sounds.map");
	}
	return 1;
}

static int forge_donor_find_tag_index(struct forge_donor_map_ctx const *ctx, uint32_t grp, char const *tag_path)
{
	char const *lookup_path = tag_path;
	int32_t i;
	int pass;

	if (!ctx || !tag_path || !tag_path[0])
		return -1;
	if (_stricmp(tag_path, "levels\\a30\\devices\\beam emitter\\beam emitter red") == 0)
		lookup_path = "levels\\a30\\devices\\beam emitter\\beam emitter";

	/* Pass 0: exact group match (with mode/mod2 equivalence).
	 * Pass 1: fallback match across placeable object groups (scen/mach/lifi/ctrl/vehi/weap/eqip/bipd)
	 * in case a stock catalog entry's group_tag differs from the map's primary group_tag. */
	for (pass = 0; pass < 2; pass++)
	{
		for (i = 0; i < ctx->tag_count; i++)
		{
			uint32_t io = ctx->inst_off + (uint32_t)i * 32u;
			uint32_t t_grp = *(uint32_t const *)(ctx->tag_buf + io + 0x00);
			uint32_t name_addr = *(uint32_t const *)(ctx->tag_buf + io + 0x10);
			char const *tname;
			if (pass == 0)
			{
				if (t_grp != grp)
				{
					if (!((grp == 'mode' && t_grp == 'mod2') || (grp == 'mod2' && t_grp == 'mode')))
						continue;
				}
			}
			else
			{
				if (t_grp != 'scen' && t_grp != 'mach' && t_grp != 'lifi' && t_grp != 'ctrl' &&
					t_grp != 'vehi' && t_grp != 'weap' && t_grp != 'eqip' && t_grp != 'bipd' &&
					t_grp != 'actv' && t_grp != 'mod2' && t_grp != 'mode')
					continue;
			}
			if (name_addr < ctx->tag_base || (name_addr - ctx->tag_base) >= ctx->tag_sz)
				continue;
			tname = (char const *)(ctx->tag_buf + (name_addr - ctx->tag_base));
			if (_stricmp(tname, lookup_path) == 0 || (lookup_path != tag_path && _stricmp(tname, tag_path) == 0))
				return (int)i;
		}
	}
	return -1;
}

struct forge_ext_closure_list
{
	int32_t tag_indices[512];
	int count;
};

static void forge_donor_collect_schema_refs(
	struct forge_donor_map_ctx const *ctx,
	struct tag_schema_definition const *def,
	uint32_t elem_off,
	int32_t elem_count,
	struct forge_ext_closure_list *list,
	int depth);

static void forge_donor_add_tag_closure(
	struct forge_donor_map_ctx const *ctx,
	int32_t tag_idx,
	struct forge_ext_closure_list *list,
	int depth)
{
	uint32_t io, grp, data_addr, ext_flag;
	struct tag_schema_group const *schema_grp;
	int i;

	if (tag_idx < 0 || tag_idx >= ctx->tag_count || list->count >= 512 || depth > 24)
		return;
	for (i = 0; i < list->count; i++)
	{
		if (list->tag_indices[i] == tag_idx)
			return;
	}
	io = ctx->inst_off + (uint32_t)tag_idx * 32u;
	grp = *(uint32_t const *)(ctx->tag_buf + io + 0x00);
	data_addr = *(uint32_t const *)(ctx->tag_buf + io + 0x14);
	ext_flag = *(uint32_t const *)(ctx->tag_buf + io + 0x18);
	if (grp == 'scnr' || grp == 'sbsp' || grp == 'matg' || grp == 'ui  ')
		return;
	if (!ctx->is_xbox_v5 && ext_flag != 0)
	{
		/* Include external 'bitm' tags indexed in bitmaps.map so .ocetags bundles have diffuse textures */
		if (grp == 'bitm' && ctx->bitmaps_fp != NULL)
			list->tag_indices[list->count++] = tag_idx;
		return;
	}
	if (data_addr < ctx->tag_base || (data_addr - ctx->tag_base) >= ctx->tag_sz)
		return;

	schema_grp = forge_runtime_schema_group_get(grp);
	if (!schema_grp || !schema_grp->definition || schema_grp->definition->size <= 0)
		return;
	if ((data_addr - ctx->tag_base) + (uint32_t)schema_grp->definition->size > ctx->tag_sz)
		return;

	list->tag_indices[list->count++] = tag_idx;
	forge_donor_collect_schema_refs(
		ctx,
		schema_grp->definition,
		data_addr - ctx->tag_base,
		1,
		list,
		depth + 1);
}

static void forge_donor_collect_schema_refs(
	struct forge_donor_map_ctx const *ctx,
	struct tag_schema_definition const *def,
	uint32_t elem_off,
	int32_t elem_count,
	struct forge_ext_closure_list *list,
	int depth)
{
	int32_t e;
	uint32_t elem_size;
	struct tag_schema_field const *field;

	if (!def || !def->fields || elem_count <= 0 || def->size <= 0 || depth > 24)
		return;
	elem_size = (uint32_t)def->size;
	if ((uint64_t)elem_off + (uint64_t)elem_count * elem_size > (uint64_t)ctx->tag_sz)
		return;

	for (e = 0; e < elem_count; e++)
	{
		uint32_t base_off = elem_off + (uint32_t)e * elem_size;
		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;
			for (k = 0; k < fcount; k++)
			{
				uint32_t f_off = base_off + (uint32_t)field->offset + (uint32_t)k * fstride;
				uint8_t const *f_ptr = ctx->tag_buf + f_off;
				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_off + (uint32_t)sub_def->size <= base_off + elem_size)
						forge_donor_collect_schema_refs(ctx, sub_def, f_off, 1, list, depth + 1);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_off + 12u <= base_off + elem_size)
					{
						int32_t cnt = *(int32_t const *)(f_ptr + 0);
						uint32_t addr = *(uint32_t const *)(f_ptr + 4);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (ctx->is_xbox_v5 && child_def->size == 132)
							child_sz = 104u;
						if (cnt > 0 && cnt <= 65536 && addr >= ctx->tag_base &&
							(uint64_t)(addr - ctx->tag_base) + (uint64_t)cnt * child_sz <= (uint64_t)ctx->tag_sz)
						{
							if (!(ctx->is_xbox_v5 && child_def->size == 132))
								forge_donor_collect_schema_refs(ctx, child_def, addr - ctx->tag_base, cnt, list, depth + 1);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_off + 16u <= base_off + elem_size)
					{
						int32_t ref_handle = *(int32_t const *)(f_ptr + 12);
						if (ref_handle != -1 && ref_handle != 0)
						{
							int32_t ref_low = (int32_t)((uint32_t)ref_handle & 0xFFFFu);
							if (ref_low >= 0 && ref_low < ctx->tag_count)
								forge_donor_add_tag_closure(ctx, ref_low, list, depth + 1);
						}
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_off + 4u <= base_off + elem_size)
					{
						int32_t ref_handle = *(int32_t const *)f_ptr;
						if (ref_handle != -1 && ref_handle != 0)
						{
							int32_t ref_low = (int32_t)((uint32_t)ref_handle & 0xFFFFu);
							if (ref_low >= 0 && ref_low < ctx->tag_count)
								forge_donor_add_tag_closure(ctx, ref_low, list, depth + 1);
						}
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

struct forge_flat_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t cap;
};

static uint32_t ffb_alloc(struct forge_flat_buf *fb, uint32_t bytes)
{
	uint32_t aligned_sz = (fb->size + 3u) & ~3u;
	uint32_t need = aligned_sz + bytes;
	if (need > fb->cap)
	{
		uint32_t ncap = (fb->cap > 0) ? fb->cap : 16384u;
		uint8_t *ndata;
		while (ncap < need)
			ncap *= 2u;
		ndata = (uint8_t *)realloc(fb->data, ncap);
		if (!ndata)
			return 0xFFFFFFFFu;
		memset(ndata + fb->cap, 0, ncap - fb->cap);
		fb->data = ndata;
		fb->cap = ncap;
	}
	if (aligned_sz > fb->size)
		memset(fb->data + fb->size, 0, aligned_sz - fb->size);
	fb->size = need;
	return aligned_sz;
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((unused))
#endif
static void forge_donor_flatten_schema(
	struct forge_donor_map_ctx const *ctx,
	struct tag_schema_definition const *def,
	uint32_t src_elem_off,
	uint32_t dst_elem_off,
	int32_t elem_count,
	struct forge_flat_buf *fb,
	int depth)
{
	int32_t e;
	uint32_t elem_size;
	struct tag_schema_field const *field;

	if (!def || !def->fields || elem_count <= 0 || def->size <= 0 || depth > 24)
		return;
	elem_size = (uint32_t)def->size;

	for (e = 0; e < elem_count; e++)
	{
		uint32_t s_base = src_elem_off + (uint32_t)e * elem_size;
		uint32_t d_base = dst_elem_off + (uint32_t)e * elem_size;
		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;
			for (k = 0; k < fcount; k++)
			{
				uint32_t f_rel = (uint32_t)field->offset + (uint32_t)k * fstride;
				uint32_t s_foff = s_base + f_rel;
				uint32_t d_foff = d_base + f_rel;
				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_rel + (uint32_t)sub_def->size <= elem_size)
						forge_donor_flatten_schema(ctx, sub_def, s_foff, d_foff, 1, fb, depth + 1);
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_rel + 12u <= elem_size)
					{
						int32_t cnt = *(int32_t const *)(ctx->tag_buf + s_foff + 0);
						uint32_t addr = *(uint32_t const *)(ctx->tag_buf + s_foff + 4);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (ctx->is_xbox_v5 && child_sz == 132u)
						{
							/* Convert Xbox 104-byte model_geometry_part array to 132-byte custom_edition_model_part array */
							if (cnt > 0 && cnt <= 1024 && addr >= ctx->tag_base &&
								(uint64_t)(addr - ctx->tag_base) + (uint64_t)cnt * 104u <= (uint64_t)ctx->tag_sz)
							{
								uint32_t c_dst = ffb_alloc(fb, (uint32_t)cnt * 132u);
								if (c_dst != 0xFFFFFFFFu)
								{
									int32_t pi;
									for (pi = 0; pi < cnt; pi++)
									{
										uint8_t const *xp = ctx->tag_buf + (addr - ctx->tag_base) + (uint32_t)pi * 104u;
										uint8_t *cp = fb->data + c_dst + (uint32_t)pi * 132u;
										memset(cp, 0, 132u);
										memcpy(cp, xp, 32u);
									}
									*(int32_t *)(fb->data + d_foff + 0) = cnt;
									*(uint32_t *)(fb->data + d_foff + 4) = c_dst;
									*(uint32_t *)(fb->data + d_foff + 8) = 0;
								}
								else
								{
									memset(fb->data + d_foff, 0, 12);
								}
							}
							else
							{
								memset(fb->data + d_foff, 0, 12);
							}
						}
						else if (cnt > 0 && cnt <= 65536 && addr >= ctx->tag_base &&
							(uint64_t)(addr - ctx->tag_base) + (uint64_t)cnt * child_sz <= (uint64_t)ctx->tag_sz)
						{
							uint32_t c_src = addr - ctx->tag_base;
							uint32_t c_dst = ffb_alloc(fb, (uint32_t)cnt * child_sz);
							if (c_dst != 0xFFFFFFFFu)
							{
								memcpy(fb->data + c_dst, ctx->tag_buf + c_src, (size_t)cnt * child_sz);
								*(int32_t *)(fb->data + d_foff + 0) = cnt;
								*(uint32_t *)(fb->data + d_foff + 4) = c_dst;
								*(uint32_t *)(fb->data + d_foff + 8) = 0;
								forge_donor_flatten_schema(ctx, child_def, c_src, c_dst, cnt, fb, depth + 1);
							}
							else
							{
								memset(fb->data + d_foff, 0, 12);
							}
						}
						else
						{
							memset(fb->data + d_foff, 0, 12);
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_rel + 20u <= elem_size)
					{
						int32_t sz = *(int32_t const *)(ctx->tag_buf + s_foff + 0);
						uint32_t ext_flags = *(uint32_t const *)(ctx->tag_buf + s_foff + 4);
						uint32_t addr = *(uint32_t const *)(ctx->tag_buf + s_foff + 12);
						if ((ext_flags & 1u) == 0 && sz > 0 && sz <= 16 * 1024 * 1024 &&
							addr >= ctx->tag_base &&
							(uint64_t)(addr - ctx->tag_base) + (uint64_t)sz <= (uint64_t)ctx->tag_sz)
						{
							uint32_t d_dst = ffb_alloc(fb, (uint32_t)sz);
							if (d_dst != 0xFFFFFFFFu)
							{
								memcpy(fb->data + d_dst, ctx->tag_buf + (addr - ctx->tag_base), (size_t)sz);
								*(int32_t *)(fb->data + d_foff + 0) = sz;
								*(uint32_t *)(fb->data + d_foff + 4) = 0;
								*(uint32_t *)(fb->data + d_foff + 8) = 0;
								*(uint32_t *)(fb->data + d_foff + 12) = d_dst;
								*(uint32_t *)(fb->data + d_foff + 16) = 0;
							}
							else
							{
								memset(fb->data + d_foff, 0, 20);
							}
						}
						else
						{
							memset(fb->data + d_foff, 0, 20);
						}
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

static void forge_decompress_xbox_vertex_to_68b(uint8_t const *cv, uint8_t *uv)
{
	uint32_t c_norm, c_binorm, c_tan;
	int16_t u_s, v_s, n0_b, n1_b;
	uint16_t w0_u;
	float nx, ny, nz;

	memset(uv, 0, 68u);
	memcpy(uv + 0u, cv + 0u, 12u); /* x, y, z */

	/* Decode 11-11-10 normal */
	c_norm = *(uint32_t const *)(cv + 12u);
	nx = (float)((int32_t)(c_norm << 21) >> 21) / 1023.0f;
	ny = (float)((int32_t)(c_norm << 10) >> 21) / 1023.0f;
	nz = (float)((int32_t)c_norm >> 22) / 511.0f;
	*(float *)(uv + 12u) = nx;
	*(float *)(uv + 16u) = ny;
	*(float *)(uv + 20u) = nz;

	c_binorm = *(uint32_t const *)(cv + 16u);
	*(float *)(uv + 24u) = (float)((int32_t)(c_binorm << 21) >> 21) / 1023.0f;
	*(float *)(uv + 28u) = (float)((int32_t)(c_binorm << 10) >> 21) / 1023.0f;
	*(float *)(uv + 32u) = (float)((int32_t)c_binorm >> 22) / 511.0f;

	c_tan = *(uint32_t const *)(cv + 20u);
	*(float *)(uv + 36u) = (float)((int32_t)(c_tan << 21) >> 21) / 1023.0f;
	*(float *)(uv + 40u) = (float)((int32_t)(c_tan << 10) >> 21) / 1023.0f;
	*(float *)(uv + 44u) = (float)((int32_t)c_tan >> 22) / 511.0f;

	u_s = *(int16_t const *)(cv + 24u);
	v_s = *(int16_t const *)(cv + 26u);
	*(float *)(uv + 48u) = (float)u_s / 32767.0f;
	*(float *)(uv + 52u) = (float)v_s / 32767.0f;

	n0_b = (int16_t)((uint8_t)cv[28] / 3u);
	n1_b = (int16_t)((uint8_t)cv[29] / 3u);
	w0_u = *(uint16_t const *)(cv + 30u);
	*(int16_t *)(uv + 56u) = n0_b;
	*(int16_t *)(uv + 58u) = n1_b;
	{
		int16_t w0_s = (int16_t)w0_u;
		float w0_f = (float)w0_s / 32767.0f;
		if (w0_f < 0.0f) w0_f = 0.0f;
		if (w0_f > 1.0f) w0_f = 1.0f;
		*(float *)(uv + 60u) = w0_f;
		*(float *)(uv + 64u) = 1.0f - w0_f;
	}
}

int forge_extract_tag_from_donor_map_to_ocetags(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name)
{
	struct forge_donor_map_ctx ctx;
	struct forge_ext_closure_list *closure = NULL;
	struct forge_str_builder sb;
	int root_idx;
	int ci;
	char clean_custom_name[64];
	char safe_stem[128];
	char out_path[512];
	char const *shared_root;
	int ok_any = 0;

	if (!donor_map_path || !donor_map_path[0] || !root_tag_path || !root_tag_path[0])
		return 0;

	clean_custom_name[0] = '\0';
	if (user_custom_name && user_custom_name[0])
	{
		char const *p = user_custom_name;
		while (*p == ' ' || *p == '\t') p++;
		if (_strnicmp(p, "[c] ", 4) == 0) p += 4;
		else if (_strnicmp(p, "[c]", 3) == 0) p += 3;
		while (*p == ' ' || *p == '\t') p++;
		snprintf(clean_custom_name, sizeof(clean_custom_name), "%s", p);
	}
	if (!clean_custom_name[0])
	{
		char const *leaf = root_tag_path;
		char const *p;
		for (p = root_tag_path; *p; p++)
		{
			if (*p == '\\' || *p == '/')
				leaf = p + 1;
		}
		snprintf(clean_custom_name, sizeof(clean_custom_name), "%s", leaf);
	}

	if (!forge_donor_map_open(donor_map_path, &ctx))
		return 0;

	root_idx = forge_donor_find_tag_index(&ctx, root_group, root_tag_path);
	if (root_idx < 0)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}

	closure = (struct forge_ext_closure_list *)calloc(1, sizeof(*closure));
	if (!closure)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}
	forge_donor_add_tag_closure(&ctx, root_idx, closure, 0);
	if (closure->count <= 0)
	{
		free(closure);
		forge_donor_map_close(&ctx);
		return 0;
	}

	memset(&sb, 0, sizeof(sb));
	fsb_append_str(&sb, "{\n  \"formatVersion\": 5,\n  \"itemName\": ");
	fsb_append_json_escaped(&sb, clean_custom_name);
	fsb_append_str(&sb, ",\n  \"tags\": [\n");

	{
		int emitted_tags = 0;
		for (ci = 0; ci < closure->count; ci++)
		{
			int32_t tidx = closure->tag_indices[ci];
			uint32_t io = ctx.inst_off + (uint32_t)tidx * 32u;
			uint32_t grp = *(uint32_t const *)(ctx.tag_buf + io + 0x00);
			uint32_t orig_handle = *(uint32_t const *)(ctx.tag_buf + io + 0x0C);
			uint32_t name_addr = *(uint32_t const *)(ctx.tag_buf + io + 0x10);
			uint32_t data_addr = *(uint32_t const *)(ctx.tag_buf + io + 0x14);
			uint32_t ext_flag = *(uint32_t const *)(ctx.tag_buf + io + 0x18);
			char const *tname = (char const *)(ctx.tag_buf + (name_addr - ctx.tag_base));
			uint32_t out_grp = (grp == 'mode') ? 'mod2' : grp;
			struct tag_schema_group const *schema_grp = forge_runtime_schema_group_get(out_grp);
			struct forge_flat_buf fb;
			uint32_t root_sz;
			char *b64_data;
			char t_gstr[5];
			char num_buf[64];

			if (!schema_grp || !schema_grp->definition || schema_grp->definition->size <= 0)
				continue;
			root_sz = (uint32_t)schema_grp->definition->size;

			memset(&fb, 0, sizeof(fb));
			if (!ctx.is_xbox_v5 && ext_flag != 0)
			{
				uint32_t ext_sz = 0;
				uint8_t *ext_buf = (grp == 'bitm') ? forge_donor_read_ext_bitmap_tag(ctx.bitmaps_fp, data_addr, &ext_sz) : NULL;
				if (!ext_buf || ext_sz < root_sz)
				{
					free(ext_buf);
					continue;
				}
				if (ffb_alloc(&fb, ext_sz) == 0xFFFFFFFFu)
				{
					free(ext_buf);
					continue;
				}
				memcpy(fb.data, ext_buf, ext_sz);
				free(ext_buf);
			}
			else
			{
				if (ffb_alloc(&fb, root_sz) == 0xFFFFFFFFu)
					continue;
				memcpy(fb.data, ctx.tag_buf + (data_addr - ctx.tag_base), root_sz);
				forge_donor_flatten_schema(&ctx, schema_grp->definition, data_addr - ctx.tag_base, 0, 1, &fb, 0);
			}

			t_gstr[0] = (char)((out_grp >> 24) & 0xFF);
			t_gstr[1] = (char)((out_grp >> 16) & 0xFF);
			t_gstr[2] = (char)((out_grp >> 8) & 0xFF);
			t_gstr[3] = (char)(out_grp & 0xFF);
			t_gstr[4] = '\0';

			if (emitted_tags++ > 0)
				fsb_append_str(&sb, ",\n");
			fsb_append_str(&sb, "    {\n      \"group\": ");
			fsb_append_json_escaped(&sb, t_gstr);
			fsb_append_str(&sb, ",\n      \"path\": ");
			fsb_append_json_escaped(&sb, tname);
			if (ctx.is_xbox_v5)
				fsb_append_str(&sb, ",\n      \"sourceIsXbox\": true");
			snprintf(num_buf, sizeof(num_buf), ",\n      \"originalIndex\": %u,\n      \"data\": \"", (unsigned int)orig_handle);
			fsb_append_str(&sb, num_buf);

			b64_data = forge_base64_encode_alloc(fb.data, fb.size, NULL);
			if (b64_data)
			{
				fsb_append_str(&sb, b64_data);
				free(b64_data);
			}
			fsb_append_str(&sb, "\"");

			if ((grp == 'mod2' || grp == 'mode') && fb.size >= 0xE8u)
			{
				uint32_t src_mod_off = data_addr - ctx.tag_base;
				int32_t geom_cnt = *(int32_t const *)(ctx.tag_buf + src_mod_off + 0xD0u);
				uint32_t geom_addr = *(uint32_t const *)(ctx.tag_buf + src_mod_off + 0xD4u);
				if (geom_cnt > 0 && geom_cnt <= 256 && geom_addr >= ctx.tag_base &&
					(uint64_t)(geom_addr - ctx.tag_base) + (uint64_t)geom_cnt * 48u <= (uint64_t)ctx.tag_sz)
				{
					int g_idx, first_gp = 1;
					fsb_append_str(&sb, ",\n      \"gbxmodelGeometryParts\": [\n");
					for (g_idx = 0; g_idx < geom_cnt; g_idx++)
					{
						uint32_t g_off = (geom_addr - ctx.tag_base) + (uint32_t)g_idx * 48u;
						int32_t part_cnt = *(int32_t const *)(ctx.tag_buf + g_off + 36u);
						uint32_t parts_addr = *(uint32_t const *)(ctx.tag_buf + g_off + 40u);
						uint32_t part_stride = ctx.is_xbox_v5 ? 104u : 132u;
						int p_idx;

						if (part_cnt <= 0 || part_cnt > 512 || parts_addr < ctx.tag_base ||
							(uint64_t)(parts_addr - ctx.tag_base) + (uint64_t)part_cnt * part_stride > (uint64_t)ctx.tag_sz)
							continue;

						for (p_idx = 0; p_idx < part_cnt; p_idx++)
						{
							uint8_t const *sp = ctx.tag_buf + (parts_addr - ctx.tag_base) + (uint32_t)p_idx * part_stride;
							uint8_t *vbuf_68 = NULL;
							size_t vbuf_bytes = 0;
							uint8_t *ibuf_16 = NULL;
							size_t ibuf_bytes = 0;

							if (!ctx.is_xbox_v5)
							{
								int32_t tri_cnt = *(int32_t const *)(sp + 0x48u);
								uint32_t idx_off = *(uint32_t const *)(sp + 0x4Cu);
								int32_t vtx_cnt = *(int32_t const *)(sp + 0x58u);
								uint32_t vtx_off = *(uint32_t const *)(sp + 0x64u);
								if (vtx_cnt > 0 && vtx_cnt <= 65536 && tri_cnt > 0 && tri_cnt <= 65536)
								{
									vbuf_bytes = (size_t)vtx_cnt * 68u;
									ibuf_bytes = (size_t)(tri_cnt + 2) * 2u;
									vbuf_68 = (uint8_t *)malloc(vbuf_bytes);
									ibuf_16 = (uint8_t *)malloc(ibuf_bytes);
									if (!vbuf_68 || !ibuf_16 ||
										fseek(ctx.map_fp, (long)(ctx.vtx_file_off + vtx_off), SEEK_SET) != 0 ||
										fread(vbuf_68, 1, vbuf_bytes, ctx.map_fp) != vbuf_bytes ||
										fseek(ctx.map_fp, (long)(ctx.idx_file_off + idx_off), SEEK_SET) != 0 ||
										fread(ibuf_16, 1, ibuf_bytes, ctx.map_fp) != ibuf_bytes)
									{
										free(vbuf_68); vbuf_68 = NULL;
										free(ibuf_16); ibuf_16 = NULL;
									}
								}
							}
							else
							{
								int32_t tri_cnt = *(int32_t const *)(sp + 68u + 4u);
								uint32_t tri_addr = *(uint32_t const *)(sp + 68u + 8u);
								uint32_t tb_hw_addr = *(uint32_t const *)(sp + 68u + 12u);
								int16_t vtx_type = *(int16_t const *)(sp + 84u + 0u);
								int32_t vtx_cnt = *(int32_t const *)(sp + 84u + 4u);
								uint32_t vtx_addr = *(uint32_t const *)(sp + 84u + 12u);
								uint32_t vb_hw_addr = *(uint32_t const *)(sp + 84u + 16u);
								uint32_t v_stride = (vtx_type == _rasterizer_vertex_type_model_uncompressed) ? 68u : 32u;

								if ((tri_addr < ctx.tag_base || (tri_addr - ctx.tag_base) >= ctx.tag_sz) &&
									tb_hw_addr >= ctx.tag_base && (tb_hw_addr - ctx.tag_base) + 12u <= ctx.tag_sz)
								{
									tri_addr = *(uint32_t const *)(ctx.tag_buf + (tb_hw_addr - ctx.tag_base) + 4u);
								}
								if ((vtx_addr < ctx.tag_base || (vtx_addr - ctx.tag_base) >= ctx.tag_sz) &&
									vb_hw_addr >= ctx.tag_base && (vb_hw_addr - ctx.tag_base) + 12u <= ctx.tag_sz)
								{
									vtx_addr = *(uint32_t const *)(ctx.tag_buf + (vb_hw_addr - ctx.tag_base) + 4u);
								}

								if (vtx_cnt > 0 && vtx_cnt <= 65536 && tri_cnt > 0 && tri_cnt <= 65536 &&
									tri_addr >= ctx.tag_base && (tri_addr - ctx.tag_base) + (uint32_t)(tri_cnt + 2) * 2u <= ctx.tag_sz &&
									vtx_addr >= ctx.tag_base && (vtx_addr - ctx.tag_base) + (uint32_t)vtx_cnt * v_stride <= ctx.tag_sz)
								{
									vbuf_bytes = (size_t)vtx_cnt * 68u;
									ibuf_bytes = (size_t)(tri_cnt + 2) * 2u;
									vbuf_68 = (uint8_t *)malloc(vbuf_bytes);
									ibuf_16 = (uint8_t *)malloc(ibuf_bytes);
									if (vbuf_68 && ibuf_16)
									{
										int32_t vi;
										memcpy(ibuf_16, ctx.tag_buf + (tri_addr - ctx.tag_base), ibuf_bytes);
										if (v_stride == 68u)
										{
											memcpy(vbuf_68, ctx.tag_buf + (vtx_addr - ctx.tag_base), vbuf_bytes);
										}
										else
										{
											for (vi = 0; vi < vtx_cnt; vi++)
											{
												forge_decompress_xbox_vertex_to_68b(
													ctx.tag_buf + (vtx_addr - ctx.tag_base) + (uint32_t)vi * 32u,
													vbuf_68 + (size_t)vi * 68u);
											}
										}
									}
									else
									{
										free(vbuf_68); vbuf_68 = NULL;
										free(ibuf_16); ibuf_16 = NULL;
									}
								}
							}

							if (vbuf_68 && ibuf_16)
							{
								char *vb64 = forge_base64_encode_alloc(vbuf_68, vbuf_bytes, NULL);
								char *ib64 = forge_base64_encode_alloc(ibuf_16, ibuf_bytes, NULL);
								if (vb64 && ib64)
								{
									if (!first_gp)
										fsb_append_str(&sb, ",\n");
									first_gp = 0;
									snprintf(num_buf, sizeof(num_buf),
										"        {\"geometryIndex\": %d, \"partIndex\": %d, \"vertexData\": \"",
										g_idx, p_idx);
									fsb_append_str(&sb, num_buf);
									fsb_append_str(&sb, vb64);
									fsb_append_str(&sb, "\", \"triangleData\": \"");
									fsb_append_str(&sb, ib64);
									fsb_append_str(&sb, "\"}");
								}
								free(vb64);
								free(ib64);
							}
							free(vbuf_68);
							free(ibuf_16);
						}
					}
					fsb_append_str(&sb, "\n      ]");
				}
			}
			else if (grp == 'bitm' && fb.size >= 0x6Cu)
			{
				int32_t b_cnt = *(int32_t const *)(fb.data + 0x60u);
				uint32_t b_rel = *(uint32_t const *)(fb.data + 0x64u);
				if (b_cnt > 0 && b_cnt <= 64 && b_rel >= 0x6Cu && b_rel + (uint32_t)b_cnt * 48u <= fb.size)
				{
					struct forge_str_builder patches_sb;
					int bi, asset_idx = 0;
					memset(&patches_sb, 0, sizeof(patches_sb));
					fsb_append_str(&sb, ",\n      \"embeddedRawDataAssets\": [\n");
					for (bi = 0; bi < b_cnt; bi++)
					{
						uint32_t bmp_rel = b_rel + (uint32_t)bi * 48u;
						uint16_t b_flags = *(uint16_t const *)(fb.data + bmp_rel + 0x0Eu);
						uint32_t pix_off = *(uint32_t const *)(fb.data + bmp_rel + 0x18u);
						int32_t pix_sz = *(int32_t const *)(fb.data + bmp_rel + 0x1Cu);
						FILE *src_fp = (((b_flags & 0x100u) != 0 || ext_flag != 0) && !ctx.is_xbox_v5) ? ctx.bitmaps_fp : ctx.map_fp;
						if (src_fp && pix_sz > 0 && pix_sz <= 16 * 1024 * 1024)
						{
							uint8_t *pbuf = (uint8_t *)malloc((size_t)pix_sz);
							if (pbuf && fseek(src_fp, (long)pix_off, SEEK_SET) == 0 &&
								fread(pbuf, 1, (size_t)pix_sz, src_fp) == (size_t)pix_sz)
							{
								char *pb64 = forge_base64_encode_alloc(pbuf, (size_t)pix_sz, NULL);
								if (pb64)
								{
									char p_entry[128];
									if (asset_idx > 0)
									{
										fsb_append_str(&sb, ",\n");
										fsb_append_str(&patches_sb, ",\n");
									}
									fsb_append_str(&sb, "        {\"data\": \"");
									fsb_append_str(&sb, pb64);
									fsb_append_str(&sb, "\"}");
									snprintf(p_entry, sizeof(p_entry),
										"        {\"assetIndex\": %d, \"patchOffset\": %u}",
										asset_idx, (unsigned int)(bmp_rel + 24u));
									fsb_append_str(&patches_sb, p_entry);
									asset_idx++;
									free(pb64);
								}
							}
							free(pbuf);
						}
					}
					fsb_append_str(&sb, "\n      ],\n      \"embeddedRawDataPatches\": [\n");
					if (patches_sb.buf)
						fsb_append_str(&sb, patches_sb.buf);
					fsb_append_str(&sb, "\n      ]");
					free(patches_sb.buf);
				}
			}

			fsb_append_str(&sb, "\n    }");
			free(fb.data);
		}
	}

	fsb_append_str(&sb, "\n  ]\n}\n");
	free(closure);
	forge_donor_map_close(&ctx);

	if (sb.failed || !sb.buf || sb.len < 32u)
	{
		free(sb.buf);
		return 0;
	}

	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/custom_tags", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
	CreateDirectoryA("OpenForge/cosmetics", NULL);
	CreateDirectoryA("OpenForge/cosmetics/elites", NULL);

	forge_make_safe_ocetags_stem(root_group, root_tag_path, safe_stem, sizeof(safe_stem));
	{
		static char const *const s_target_dirs[] = {
			"OpenForge/custom_tags",
			"OpenForge/cached_tags",
			"OpenForge/cosmetics/elites"
		};
		int td;
		for (td = 0; td < 3; td++)
		{
			FILE *tf;
			snprintf(out_path, sizeof(out_path), "%s/%s.ocetags", s_target_dirs[td], safe_stem);
			if (forge_compress_ocetags_buffer_to_file(out_path, (uint8_t const *)sb.buf, sb.len))
				ok_any = 1;
			snprintf(out_path, sizeof(out_path), "%s/%s.txt", s_target_dirs[td], safe_stem);
			tf = fopen(out_path, "wb");
			if (tf)
			{
				fprintf(tf, "%s\n", clean_custom_name);
				fclose(tf);
			}
		}
	}

	shared_root = openforge_shared_root();
	if (shared_root && shared_root[0] && _stricmp(shared_root, "OpenForge") != 0)
	{
		char sdir[512];
		FILE *tf;
		CreateDirectoryA(shared_root, NULL);
		snprintf(sdir, sizeof(sdir), "%s/cosmetics", shared_root);
		CreateDirectoryA(sdir, NULL);
		snprintf(sdir, sizeof(sdir), "%s/cosmetics/elites", shared_root);
		CreateDirectoryA(sdir, NULL);
		snprintf(out_path, sizeof(out_path), "%s/cosmetics/elites/%s.ocetags", shared_root, safe_stem);
		if (forge_compress_ocetags_buffer_to_file(out_path, (uint8_t const *)sb.buf, sb.len))
			ok_any = 1;
		snprintf(out_path, sizeof(out_path), "%s/cosmetics/elites/%s.txt", shared_root, safe_stem);
		tf = fopen(out_path, "wb");
		if (tf)
		{
			fprintf(tf, "%s\n", clean_custom_name);
			fclose(tf);
		}
	}
	free(sb.buf);
	return ok_any;
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((unused))
#endif
static void forge_fabb_rebase_schema(
	struct tag_schema_definition const *def,
	uint8_t *slice,
	size_t slice_len,
	uint32_t root_off,
	uint32_t elem_rel,
	int32_t elem_count,
	int32_t bundle_tag_count,
	int depth)
{
	int32_t e;
	uint32_t elem_size;
	struct tag_schema_field const *field;

	if (!def || !def->fields || elem_count <= 0 || def->size <= 0 || depth > 24)
		return;
	elem_size = (uint32_t)def->size;
	if ((uint64_t)elem_rel + (uint64_t)elem_count * elem_size > (uint64_t)slice_len)
		return;

	for (e = 0; e < elem_count; e++)
	{
		uint32_t base_rel = elem_rel + (uint32_t)e * elem_size;
		for (field = def->fields; field->type != _tag_schema_terminator; field++)
		{
			int16_t k;
			int16_t fcount = (field->count > 0) ? field->count : 1;
			uint32_t fstride = (field->size > 0) ? (uint32_t)field->size : 0;
			for (k = 0; k < fcount; k++)
			{
				uint32_t f_rel = base_rel + (uint32_t)field->offset + (uint32_t)k * fstride;
				uint8_t *f_ptr = slice + f_rel;
				if (field->type == _tag_schema_struct)
				{
					struct tag_schema_definition const *sub_def =
						(struct tag_schema_definition const *)field->definition;
					if (sub_def && f_rel + (uint32_t)sub_def->size <= base_rel + elem_size)
					{
						forge_fabb_rebase_schema(
							sub_def, slice, slice_len, root_off, f_rel, 1, bundle_tag_count, depth + 1);
					}
				}
				else if (field->type == _tag_schema_block)
				{
					struct tag_schema_definition const *child_def =
						(struct tag_schema_definition const *)field->definition;
					if (child_def && child_def->size > 0 && f_rel + 12u <= base_rel + elem_size)
					{
						int32_t cnt = *(int32_t const *)(f_ptr + 0);
						uint32_t addr = *(uint32_t const *)(f_ptr + 4);
						uint32_t child_sz = (uint32_t)child_def->size;
						if (cnt > 0 && cnt <= 65536 && addr >= root_off &&
							(uint64_t)(addr - root_off) + (uint64_t)cnt * child_sz <= (uint64_t)slice_len)
						{
							uint32_t c_rel = addr - root_off;
							*(uint32_t *)(f_ptr + 4) = c_rel;
							*(uint32_t *)(f_ptr + 8) = 0;
							forge_fabb_rebase_schema(
								child_def, slice, slice_len, root_off, c_rel, cnt, bundle_tag_count, depth + 1);
						}
						else
						{
							memset(f_ptr, 0, 12);
						}
					}
				}
				else if (field->type == _tag_schema_data)
				{
					if (f_rel + 20u <= base_rel + elem_size)
					{
						int32_t sz = *(int32_t const *)(f_ptr + 0);
						uint32_t addr = *(uint32_t const *)(f_ptr + 12);
						if (sz > 0 && sz <= 16 * 1024 * 1024 && addr >= root_off &&
							(uint64_t)(addr - root_off) + (uint64_t)sz <= (uint64_t)slice_len)
						{
							*(uint32_t *)(f_ptr + 4) = 0;
							*(uint32_t *)(f_ptr + 8) = 0;
							*(uint32_t *)(f_ptr + 12) = addr - root_off;
							*(uint32_t *)(f_ptr + 16) = 0;
						}
						else
						{
							memset(f_ptr, 0, 20);
						}
					}
				}
				else if (field->type == _tag_schema_reference)
				{
					if (f_rel + 16u <= base_rel + elem_size)
					{
						int32_t ref_idx = *(int32_t const *)(f_ptr + 12);
						if (ref_idx >= 0 && ref_idx < bundle_tag_count)
							*(int32_t *)(f_ptr + 12) = ref_idx + 1;
						else
							*(int32_t *)(f_ptr + 12) = -1;
					}
				}
				else if (field->type == _tag_schema_tag_index)
				{
					if (f_rel + 4u <= base_rel + elem_size)
					{
						int32_t ref_idx = *(int32_t const *)f_ptr;
						if (ref_idx >= 0 && ref_idx < bundle_tag_count)
							*(int32_t *)f_ptr = ref_idx + 1;
						else
							*(int32_t *)f_ptr = -1;
					}
				}
			}
		}
	}
	openforge_events_rebind_live_after_load();
}

/* SNAP POINTS: PER TAG, AND THE BOX OF THE TAG'S MODEL THEIR PRESETS MEASURE */

/* the box of the model of the tag being given snap points: the Tag Injector's
preview's (forge_snap_points_bounds_set) or a stock tag's, read from its map
(forge_snap_points_read_stock_bounds) */
static float s_snap_bounds_min[3] = { -0.5f, -0.5f, -0.5f };
static float s_snap_bounds_max[3] = { 0.5f, 0.5f, 0.5f };

struct forge_snap_db_state
{
	int loaded;
	int count;
	struct forge_tag_snap_config configs[FORGE_MAX_SNAP_TAG_CONFIGS];
};
FORGE_HEAP_STATIC(struct forge_snap_db_state, s_snap_db)
#define s_snap_db FORGE_HEAP(s_snap_db)

void forge_snap_points_fill_normal_from_dir(struct forge_snap_point *pt, int normal_dir)
{
	if (!pt)
		return;
	if (normal_dir < 0 || normal_dir >= NUMBER_OF_FORGE_SNAP_DIRS)
		normal_dir = _forge_snap_dir_front;
	pt->normal_dir = (uint8_t)normal_dir;
	pt->nx = 0.0f;
	pt->ny = 0.0f;
	pt->nz = 0.0f;
	switch (normal_dir)
	{
	case _forge_snap_dir_front: pt->nx =  1.0f; break;
	case _forge_snap_dir_right: pt->ny = -1.0f; break;
	case _forge_snap_dir_back:  pt->nx = -1.0f; break;
	case _forge_snap_dir_left:  pt->ny =  1.0f; break;
	case _forge_snap_dir_up:    pt->nz =  1.0f; break;
	case _forge_snap_dir_down:  pt->nz = -1.0f; break;
	default:                    pt->nx =  1.0f; break;
	}
}

void forge_snap_points_load_all(void)
{
	static char const *const s_paths[] = {
		"OpenForge/cached_tags/snap_points.txt",
		"OpenForge/custom_tags/snap_points.txt"
	};
	FILE *fp = NULL;
	char line[512];
	int p;

	memset(&s_snap_db, 0, sizeof(s_snap_db));
	s_snap_db.loaded = 1;

	for (p = 0; p < 2; p++)
	{
		fp = fopen(s_paths[p], "r");
		if (fp)
			break;
	}
	if (!fp)
		return;

	while (fgets(line, sizeof(line), fp))
	{
		char *nl;
		unsigned int grp_u = 0;
		char tpath[256];
		float x = 0.0f, y = 0.0f, z = 0.0f;
		float nx = 1.0f, ny = 0.0f, nz = 0.0f;
		int ndir = 0, preset = 0;
		struct forge_tag_snap_config *cfg;
		struct forge_snap_point *pt;

		nl = strchr(line, '\r'); if (nl) *nl = '\0';
		nl = strchr(line, '\n'); if (nl) *nl = '\0';
		if (line[0] == '\0' || line[0] == '#')
			continue;

		tpath[0] = '\0';
		if (sscanf(line, "%x|%255[^|]|%f|%f|%f|%f|%f|%f|%d|%d",
				&grp_u, tpath, &x, &y, &z, &nx, &ny, &nz, &ndir, &preset) < 8)
		{
			continue;
		}
		if (!tpath[0])
			continue;

		cfg = forge_snap_points_get_for_tag((uint32_t)grp_u, tpath, 1);
		if (!cfg || cfg->point_count >= FORGE_MAX_SNAP_POINTS_PER_TAG)
			continue;

		pt = &cfg->points[cfg->point_count++];
		memset(pt, 0, sizeof(*pt));
		pt->x = x;
		pt->y = y;
		pt->z = z;
		pt->nx = nx;
		pt->ny = ny;
		pt->nz = nz;
		pt->normal_dir = (uint8_t)((ndir >= 0 && ndir < NUMBER_OF_FORGE_SNAP_DIRS) ? ndir : 0);
		pt->preset_id = (uint8_t)((preset >= 0 && preset < NUMBER_OF_FORGE_SNAP_PRESETS) ? preset : 0);
	}
	fclose(fp);
}

int forge_snap_points_save_all(void)
{
	FILE *fp;
	int i, p;

#if FORGE_HOST_FILES
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge/cached_tags", NULL);
#endif
	fp = fopen("OpenForge/cached_tags/snap_points.txt", "wb");
	if (!fp)
		return 0;

	fprintf(fp, "# OpenForge - 3D Tag Snap Points Configuration\n");
	fprintf(fp, "# Format: group_hex|tag_path|x|y|z|nx|ny|nz|normal_dir|preset_id\n");
	for (i = 0; i < s_snap_db.count; i++)
	{
		struct forge_tag_snap_config const *cfg = &s_snap_db.configs[i];
		if (!cfg->tag_path[0] || cfg->point_count <= 0)
			continue;
		for (p = 0; p < cfg->point_count && p < FORGE_MAX_SNAP_POINTS_PER_TAG; p++)
		{
			struct forge_snap_point const *pt = &cfg->points[p];
			fprintf(fp, "%08X|%s|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d|%d\n",
				(unsigned int)cfg->group_tag,
				cfg->tag_path,
				(double)pt->x, (double)pt->y, (double)pt->z,
				(double)pt->nx, (double)pt->ny, (double)pt->nz,
				(int)pt->normal_dir,
				(int)pt->preset_id);
		}
	}
	fclose(fp);
	return 1;
}

struct forge_tag_snap_config *forge_snap_points_get_for_tag(uint32_t group_tag, char const *tag_path, int create_if_missing)
{
	int i;
	if (!tag_path || !tag_path[0])
		return NULL;
	if (!s_snap_db.loaded)
		forge_snap_points_load_all();

	for (i = 0; i < s_snap_db.count; i++)
	{
		if (s_snap_db.configs[i].group_tag == group_tag &&
			_stricmp(s_snap_db.configs[i].tag_path, tag_path) == 0)
		{
			return &s_snap_db.configs[i];
		}
	}
	/* Fallback match by tag_path if group_tag differs between scen/mach/lifi */
	for (i = 0; i < s_snap_db.count; i++)
	{
		if (_stricmp(s_snap_db.configs[i].tag_path, tag_path) == 0)
			return &s_snap_db.configs[i];
	}
	if (!create_if_missing || s_snap_db.count >= FORGE_MAX_SNAP_TAG_CONFIGS)
		return NULL;

	i = s_snap_db.count++;
	memset(&s_snap_db.configs[i], 0, sizeof(s_snap_db.configs[i]));
	s_snap_db.configs[i].group_tag = group_tag;
	snprintf(s_snap_db.configs[i].tag_path, sizeof(s_snap_db.configs[i].tag_path), "%s", tag_path);
	return &s_snap_db.configs[i];
}

int forge_snap_points_count_for_tag(uint32_t group_tag, char const *tag_path)
{
	struct forge_tag_snap_config const *cfg = forge_snap_points_get_for_tag(group_tag, tag_path, 0);
	return cfg ? cfg->point_count : 0;
}

void forge_snap_points_apply_preset_to_point(struct forge_snap_point *pt, int preset_id, int normal_dir)
{
	float min_x = s_snap_bounds_min[0], max_x = s_snap_bounds_max[0];
	float min_y = s_snap_bounds_min[1], max_y = s_snap_bounds_max[1];
	float min_z = s_snap_bounds_min[2], max_z = s_snap_bounds_max[2];
	float cx = 0.5f * (min_x + max_x);
	float cy = 0.5f * (min_y + max_y);
	float cz = 0.5f * (min_z + max_z);
	int auto_dir = _forge_snap_dir_front;

	if (!pt)
		return;
	if (preset_id < 0 || preset_id >= NUMBER_OF_FORGE_SNAP_PRESETS)
		preset_id = _forge_snap_preset_front_center;

	pt->preset_id = (uint8_t)preset_id;
	switch (preset_id)
	{
	case _forge_snap_preset_front_center:
		pt->x = max_x; pt->y = cy; pt->z = cz;
		auto_dir = _forge_snap_dir_front;
		break;
	case _forge_snap_preset_back_center:
		pt->x = min_x; pt->y = cy; pt->z = cz;
		auto_dir = _forge_snap_dir_back;
		break;
	case _forge_snap_preset_left_center:
		pt->x = cx; pt->y = max_y; pt->z = cz;
		auto_dir = _forge_snap_dir_left;
		break;
	case _forge_snap_preset_right_center:
		pt->x = cx; pt->y = min_y; pt->z = cz;
		auto_dir = _forge_snap_dir_right;
		break;
	case _forge_snap_preset_top_center:
		pt->x = cx; pt->y = cy; pt->z = max_z;
		auto_dir = _forge_snap_dir_up;
		break;
	case _forge_snap_preset_bot_center:
		pt->x = cx; pt->y = cy; pt->z = min_z;
		auto_dir = _forge_snap_dir_down;
		break;
	case _forge_snap_preset_front_base:
		pt->x = max_x; pt->y = cy; pt->z = min_z;
		auto_dir = _forge_snap_dir_front;
		break;
	case _forge_snap_preset_back_base:
		pt->x = min_x; pt->y = cy; pt->z = min_z;
		auto_dir = _forge_snap_dir_back;
		break;
	case _forge_snap_preset_left_base:
		pt->x = cx; pt->y = max_y; pt->z = min_z;
		auto_dir = _forge_snap_dir_left;
		break;
	case _forge_snap_preset_right_base:
		pt->x = cx; pt->y = min_y; pt->z = min_z;
		auto_dir = _forge_snap_dir_right;
		break;
	default:
		auto_dir = (int)pt->normal_dir;
		break;
	}
	forge_snap_points_fill_normal_from_dir(pt, (normal_dir >= 0) ? normal_dir : auto_dir);
}

void forge_snap_points_auto_generate(uint32_t group_tag, char const *tag_path, int mode)
{
	struct forge_tag_snap_config *cfg = forge_snap_points_get_for_tag(group_tag, tag_path, 1);
	if (!cfg)
		return;

	cfg->point_count = 0;
	if (mode == 0) /* 4-SIDE BOX (Front, Back, Left, Right face centers) */
	{
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_front_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_back_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_left_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_right_center, -1);
	}
	else if (mode == 1) /* 2-END BRIDGE / WALL (Opposite ends along longest horizontal axis) */
	{
		float dx = s_snap_bounds_max[0] - s_snap_bounds_min[0];
		float dy = s_snap_bounds_max[1] - s_snap_bounds_min[1];
		if (dy > 1.25f * dx)
		{
			forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_left_center, -1);
			forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_right_center, -1);
		}
		else
		{
			forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_front_center, -1);
			forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_back_center, -1);
		}
	}
	else if (mode == 2) /* 6-FACE CUBE (All 6 bounding box faces) */
	{
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_front_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_back_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_left_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_right_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_top_center, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_bot_center, -1);
	}
	else if (mode == 3) /* 4 BASE EDGES (Floor-aligned Front, Back, Left, Right base midpoints) */
	{
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_front_base, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_back_base, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_left_base, -1);
		forge_snap_points_apply_preset_to_point(&cfg->points[cfg->point_count++], _forge_snap_preset_right_base, -1);
	}
	forge_snap_points_save_all();
}

void forge_snap_points_bounds_set(float const bounds_min[3], float const bounds_max[3])
{
	memcpy(s_snap_bounds_min, bounds_min, sizeof(s_snap_bounds_min));
	memcpy(s_snap_bounds_max, bounds_max, sizeof(s_snap_bounds_max));
}

static int s_stock_bounds_found;
static float s_stock_bounds_min[3];
static float s_stock_bounds_max[3];

/* a part's vertices (68 bytes each), posed by the model's nodes, into the box */
static void forge_stock_bounds_add_part_68b(
	uint8_t const *verts_68,
	int32_t vtx_cnt,
	struct real_matrix4x3 const *node_mats,
	int32_t node_cnt,
	uint8_t const *local_nodes,
	int32_t local_node_cnt)
{
	int32_t vi;

	for (vi = 0; vi < vtx_cnt; vi++)
	{
		uint8_t const *vp = verts_68 + (size_t)vi * 68u;
		float position[3];
		float px = *(float const *)(vp + 0u);
		float py = *(float const *)(vp + 4u);
		float pz = *(float const *)(vp + 8u);
		int16_t n0 = *(int16_t const *)(vp + 56u);
		int16_t n1 = *(int16_t const *)(vp + 58u);
		float w0 = *(float const *)(vp + 60u);
		float w1 = *(float const *)(vp + 64u);
		int axis;

		if (!(px > -10000.0f && px < 10000.0f)) px = 0.0f;
		if (!(py > -10000.0f && py < 10000.0f)) py = 0.0f;
		if (!(pz > -10000.0f && pz < 10000.0f)) pz = 0.0f;
		if (!(w0 >= 0.0f && w0 <= 1.0f)) w0 = 1.0f;
		if (!(w1 >= 0.0f && w1 <= 1.0f)) w1 = 0.0f;
		if (w0 + w1 <= 0.001f) { w0 = 1.0f; w1 = 0.0f; }

		if (local_nodes && local_node_cnt > 0)
		{
			if (n0 >= 0 && n0 < local_node_cnt && n0 < 22)
				n0 = (int16_t)local_nodes[n0];
			if (n1 >= 0 && n1 < local_node_cnt && n1 < 22)
				n1 = (int16_t)local_nodes[n1];
		}

		if (node_mats && node_cnt > 0)
		{
			if (n0 >= 0 && n0 < node_cnt && n1 >= 0 && n1 < node_cnt && n1 != n0 && w1 > 0.001f)
			{
				struct real_matrix4x3 const *m0 = &node_mats[n0];
				struct real_matrix4x3 const *m1 = &node_mats[n1];
				float tx0 = m0->scale * (m0->forward.i * px + m0->left.i * py + m0->up.i * pz) + m0->position.x;
				float ty0 = m0->scale * (m0->forward.j * px + m0->left.j * py + m0->up.j * pz) + m0->position.y;
				float tz0 = m0->scale * (m0->forward.k * px + m0->left.k * py + m0->up.k * pz) + m0->position.z;
				float tx1 = m1->scale * (m1->forward.i * px + m1->left.i * py + m1->up.i * pz) + m1->position.x;
				float ty1 = m1->scale * (m1->forward.j * px + m1->left.j * py + m1->up.j * pz) + m1->position.y;
				float tz1 = m1->scale * (m1->forward.k * px + m1->left.k * py + m1->up.k * pz) + m1->position.z;
				px = w0 * tx0 + w1 * tx1;
				py = w0 * ty0 + w1 * ty1;
				pz = w0 * tz0 + w1 * tz1;
			}
			else if (n0 >= 0 && n0 < node_cnt)
			{
				struct real_matrix4x3 const *m = &node_mats[n0];
				float tx = m->scale * (m->forward.i * px + m->left.i * py + m->up.i * pz) + m->position.x;
				float ty = m->scale * (m->forward.j * px + m->left.j * py + m->up.j * pz) + m->position.y;
				float tz = m->scale * (m->forward.k * px + m->left.k * py + m->up.k * pz) + m->position.z;
				px = tx; py = ty; pz = tz;
			}
		}
		position[0] = px;
		position[1] = py;
		position[2] = pz;
		for (axis = 0; axis < 3; axis++)
		{
			if (!s_stock_bounds_found || position[axis] < s_stock_bounds_min[axis])
				s_stock_bounds_min[axis] = position[axis];
			if (!s_stock_bounds_found || position[axis] > s_stock_bounds_max[axis])
				s_stock_bounds_max[axis] = position[axis];
		}
		s_stock_bounds_found = 1;
	}
}

static void forge_preview_compute_node_mats(
	uint8_t const *node_base,
	int32_t node_cnt,
	struct real_matrix4x3 *out_mats)
{
	int32_t n;
	int pass;
	int computed[64];

	memset(computed, 0, sizeof(computed));
	if (node_cnt > 64) node_cnt = 64;
	for (n = 0; n < node_cnt; n++)
	{
		out_mats[n].scale = 1.0f;
		out_mats[n].forward.i = 1.0f; out_mats[n].forward.j = 0.0f; out_mats[n].forward.k = 0.0f;
		out_mats[n].left.i = 0.0f;    out_mats[n].left.j = 1.0f;    out_mats[n].left.k = 0.0f;
		out_mats[n].up.i = 0.0f;      out_mats[n].up.j = 0.0f;      out_mats[n].up.k = 1.0f;
		out_mats[n].position.x = 0.0f; out_mats[n].position.y = 0.0f; out_mats[n].position.z = 0.0f;
	}
	for (pass = 0; pass < node_cnt; pass++)
	{
		for (n = 0; n < node_cnt; n++)
		{
			uint8_t const *mn = node_base + (size_t)n * 156u;
			int16_t parent_idx = -1;
			int32_t m;
			struct real_matrix4x3 loc;
			struct real_quaternion rot;
			union real_point3d trans;

			if (computed[n])
				continue;
			/* Find parent by scanning first_child_node_index (+36) and next_sibling_node_index (+34) */
			for (m = 0; m < node_cnt; m++)
			{
				uint8_t const *pmn = node_base + (size_t)m * 156u;
				int16_t fc = *(int16_t const *)(pmn + 36u);
				int guard = 0;
				while (fc >= 0 && fc < node_cnt && guard++ < 64)
				{
					if (fc == n) { parent_idx = (int16_t)m; break; }
					fc = *(int16_t const *)(node_base + (size_t)fc * 156u + 34u);
				}
				if (parent_idx >= 0) break;
			}
			if (parent_idx >= 0 && !computed[parent_idx])
				continue;

			trans.x = *(float const *)(mn + 0x28u);
			trans.y = *(float const *)(mn + 0x2Cu);
			trans.z = *(float const *)(mn + 0x30u);
			rot.v.i = *(float const *)(mn + 0x34u);
			rot.v.j = *(float const *)(mn + 0x38u);
			rot.v.k = *(float const *)(mn + 0x3Cu);
			rot.w   = *(float const *)(mn + 0x40u);
			if (rot.v.i == 0.0f && rot.v.j == 0.0f && rot.v.k == 0.0f && rot.w == 0.0f)
				rot.w = 1.0f;
			matrix4x3_from_point_and_quaternion(&loc, &trans, &rot);
			if (parent_idx >= 0)
				matrix4x3_multiply(&out_mats[parent_idx], &loc, &out_mats[n]);
			else
				out_mats[n] = loc;
			computed[n] = 1;
		}
	}
}

static int forge_stock_bounds_from_donor_map(char const *map_path, uint32_t group_tag, char const *tag_path)
{
	struct forge_donor_map_ctx ctx;
	struct forge_ext_closure_list *closure;
	int root_idx;
	uint32_t obj_io, obj_data_addr, obj_off;
	int32_t mod_handle, mod_idx;
	uint32_t mod_io, mod_data_addr, mod_off;
	int32_t node_cnt, reg_cnt, geom_cnt, r_i;
	uint32_t node_addr, reg_addr, geom_addr;
	struct real_matrix4x3 node_mats[64];

	if (!forge_donor_map_open(map_path, &ctx))
		return 0;

	root_idx = forge_donor_find_tag_index(&ctx, group_tag, tag_path);
	if (root_idx < 0)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}

	/* The closure, for a child mod2 to fall back on */
	closure = (struct forge_ext_closure_list *)calloc(1, sizeof(*closure));
	if (closure)
		forge_donor_add_tag_closure(&ctx, root_idx, closure, 0);

	mod_idx = -1;
	obj_io = ctx.inst_off + (uint32_t)root_idx * 32u;
	obj_data_addr = *(uint32_t const *)(ctx.tag_buf + obj_io + 0x14);
	if (group_tag == 'actv' && obj_data_addr >= ctx.tag_base && (obj_data_addr - ctx.tag_base) + 0x24u <= ctx.tag_sz)
	{
		uint32_t actv_off = obj_data_addr - ctx.tag_base;
		uint32_t unit_grp = *(uint32_t const *)(ctx.tag_buf + actv_off + 0x14u);
		int32_t unit_handle = *(int32_t const *)(ctx.tag_buf + actv_off + 0x20u);
		if ((unit_grp == 'bipd' || unit_grp == 'unit' || unit_grp == 'vehi') && unit_handle != -1 && unit_handle != 0)
		{
			int32_t unit_idx = (int32_t)((uint32_t)unit_handle & 0xFFFFu);
			if (unit_idx >= 0 && unit_idx < ctx.tag_count)
			{
				uint32_t u_io = ctx.inst_off + (uint32_t)unit_idx * 32u;
				uint32_t u_addr = *(uint32_t const *)(ctx.tag_buf + u_io + 0x14u);
				if (u_addr >= ctx.tag_base && (u_addr - ctx.tag_base) + 0x38u <= ctx.tag_sz)
				{
					uint32_t u_off = u_addr - ctx.tag_base;
					uint32_t mod_ref_grp = *(uint32_t const *)(ctx.tag_buf + u_off + 0x28u);
					int32_t u_mod_handle = *(int32_t const *)(ctx.tag_buf + u_off + 0x34u);
					if ((mod_ref_grp == 'mod2' || mod_ref_grp == 'mode') && u_mod_handle != -1 && u_mod_handle != 0)
					{
						int32_t cand_idx = (int32_t)((uint32_t)u_mod_handle & 0xFFFFu);
						if (cand_idx >= 0 && cand_idx < ctx.tag_count)
							mod_idx = cand_idx;
					}
				}
			}
		}
	}
	else if (group_tag != 'actv' && obj_data_addr >= ctx.tag_base && (obj_data_addr - ctx.tag_base) + 0x38u <= ctx.tag_sz)
	{
		uint32_t mod_ref_grp;
		obj_off = obj_data_addr - ctx.tag_base;
		mod_ref_grp = *(uint32_t const *)(ctx.tag_buf + obj_off + 0x28u);
		mod_handle = *(int32_t const *)(ctx.tag_buf + obj_off + 0x34u);
		if ((mod_ref_grp == 'mod2' || mod_ref_grp == 'mode') && mod_handle != -1 && mod_handle != 0)
		{
			int32_t cand_idx = (int32_t)((uint32_t)mod_handle & 0xFFFFu);
			if (cand_idx >= 0 && cand_idx < ctx.tag_count)
				mod_idx = cand_idx;
		}
	}
	/* Fallback for 'actv' or composite objects whose model is in a child tag of the closure */
	if (mod_idx < 0 && closure)
	{
		int ci;
		for (ci = 0; ci < closure->count; ci++)
		{
			int32_t ti = closure->tag_indices[ci];
			uint32_t tio = ctx.inst_off + (uint32_t)ti * 32u;
			uint32_t tgrp = *(uint32_t const *)(ctx.tag_buf + tio + 0x00);
			if (tgrp == 'mod2' || tgrp == 'mode')
			{
				mod_idx = ti;
				break;
			}
		}
	}
	free(closure);
	if (mod_idx < 0 || mod_idx >= ctx.tag_count)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}

	mod_io = ctx.inst_off + (uint32_t)mod_idx * 32u;
	mod_data_addr = *(uint32_t const *)(ctx.tag_buf + mod_io + 0x14);
	if (mod_data_addr < ctx.tag_base || (mod_data_addr - ctx.tag_base) + 0xE8u > ctx.tag_sz)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}
	mod_off = mod_data_addr - ctx.tag_base;

	node_cnt = *(int32_t const *)(ctx.tag_buf + mod_off + 0xB8u);
	node_addr = *(uint32_t const *)(ctx.tag_buf + mod_off + 0xBCu);
	if (node_cnt > 0 && node_cnt <= 64 && node_addr >= ctx.tag_base &&
		(node_addr - ctx.tag_base) + (uint32_t)node_cnt * 156u <= ctx.tag_sz)
	{
		forge_preview_compute_node_mats(ctx.tag_buf + (node_addr - ctx.tag_base), node_cnt, node_mats);
	}
	else
	{
		node_cnt = 0;
	}

	reg_cnt = *(int32_t const *)(ctx.tag_buf + mod_off + 0xC4u);
	reg_addr = *(uint32_t const *)(ctx.tag_buf + mod_off + 0xC8u);
	geom_cnt = *(int32_t const *)(ctx.tag_buf + mod_off + 0xD0u);
	geom_addr = *(uint32_t const *)(ctx.tag_buf + mod_off + 0xD4u);

	if (geom_cnt <= 0 || geom_cnt > 256 || geom_addr < ctx.tag_base ||
		(uint64_t)(geom_addr - ctx.tag_base) + (uint64_t)geom_cnt * 48u > (uint64_t)ctx.tag_sz)
	{
		forge_donor_map_close(&ctx);
		return 0;
	}

	/* Load highest LOD geometry of each region (or geometry 0 if no regions) */
	{
	for (r_i = 0; r_i < ((reg_cnt > 0 && reg_cnt <= 32) ? reg_cnt : 1); r_i++)
	{
		int32_t g_idx = 0;
		uint32_t g_off;
		int32_t part_cnt, p_idx;
		uint32_t parts_addr;
		uint32_t part_stride = ctx.is_xbox_v5 ? 104u : 132u;

		if (reg_cnt > 0 && reg_addr >= ctx.tag_base &&
			(uint64_t)(reg_addr - ctx.tag_base) + (uint64_t)reg_cnt * 76u <= (uint64_t)ctx.tag_sz)
		{
			uint32_t r_off = (reg_addr - ctx.tag_base) + (uint32_t)r_i * 76u;
			int32_t perm_cnt = *(int32_t const *)(ctx.tag_buf + r_off + 64u);
			uint32_t perm_addr = *(uint32_t const *)(ctx.tag_buf + r_off + 68u);
			if (perm_cnt > 0 && perm_addr >= ctx.tag_base &&
				(perm_addr - ctx.tag_base) + 88u <= ctx.tag_sz)
			{
				int lod_i;
				for (lod_i = 4; lod_i >= 0; lod_i--)
				{
					int16_t cand_g = *(int16_t const *)(ctx.tag_buf + (perm_addr - ctx.tag_base) + 64u + (uint32_t)lod_i * 2u);
					if (cand_g >= 0 && cand_g < geom_cnt)
					{
						g_idx = cand_g;
						break;
					}
				}
			}
		}

		g_off = (geom_addr - ctx.tag_base) + (uint32_t)g_idx * 48u;
		part_cnt = *(int32_t const *)(ctx.tag_buf + g_off + 36u);
		parts_addr = *(uint32_t const *)(ctx.tag_buf + g_off + 40u);
		if (part_cnt <= 0 || part_cnt > 256 || parts_addr < ctx.tag_base ||
			(uint64_t)(parts_addr - ctx.tag_base) + (uint64_t)part_cnt * part_stride > (uint64_t)ctx.tag_sz)
			continue;

		for (p_idx = 0; p_idx < part_cnt; p_idx++)
		{
			uint8_t const *sp = ctx.tag_buf + (parts_addr - ctx.tag_base) + (uint32_t)p_idx * part_stride;

			if (!ctx.is_xbox_v5)
			{
				int32_t tri_cnt = *(int32_t const *)(sp + 0x48u);
				uint32_t idx_off = *(uint32_t const *)(sp + 0x4Cu);
				int32_t vtx_cnt = *(int32_t const *)(sp + 0x58u);
				uint32_t vtx_off = *(uint32_t const *)(sp + 0x64u);
				if (vtx_cnt > 0 && vtx_cnt <= 32768 && tri_cnt > 0 && tri_cnt <= 32768)
				{
					size_t v_bytes = (size_t)vtx_cnt * 68u;
					size_t i_bytes = (size_t)(tri_cnt + 2) * 2u;
					uint8_t *v_buf = (uint8_t *)malloc(v_bytes);
					uint16_t *i_buf = (uint16_t *)malloc(i_bytes);
					if (v_buf && i_buf &&
						fseek(ctx.map_fp, (long)(ctx.vtx_file_off + vtx_off), SEEK_SET) == 0 &&
						fread(v_buf, 1, v_bytes, ctx.map_fp) == v_bytes &&
						fseek(ctx.map_fp, (long)(ctx.idx_file_off + idx_off), SEEK_SET) == 0 &&
						fread(i_buf, 1, i_bytes, ctx.map_fp) == i_bytes)
					{
						{
							int has_local_nodes = ((*(uint32_t const *)(ctx.tag_buf + mod_off + 0x00) & 2u) != 0);
							forge_stock_bounds_add_part_68b(
								v_buf, vtx_cnt,
								(node_cnt > 0) ? node_mats : NULL, node_cnt,
								has_local_nodes ? (sp + 108u) : NULL,
								has_local_nodes ? (int32_t)sp[107u] : 0);
						}
					}
					free(v_buf);
					free(i_buf);
				}
			}
			else
			{
				/* Xbox 104-byte model_geometry_part:
				 * triangle_buffer at +68 (count at +72, base_address at +76, hardware_format D3DIndexBuffer* at +80)
				 * vertex_buffer at +84 (type at +84, count at +88, offset at +92, base_address at +96, hardware_format D3DVertexBuffer* at +100)
				 * In Xbox v5 cache files, base_address (+76 / +96) is 0 on disk; hardware_format (+80 / +100) points
				 * to a 12-byte D3D header in the tag cache whose +4u field holds the actual data address. */
				int32_t tri_cnt = *(int32_t const *)(sp + 68u + 4u);
				uint32_t tri_addr = *(uint32_t const *)(sp + 68u + 8u);
				uint32_t tb_hw_addr = *(uint32_t const *)(sp + 68u + 12u);
				int16_t vtx_type = *(int16_t const *)(sp + 84u + 0u);
				int32_t vtx_cnt = *(int32_t const *)(sp + 84u + 4u);
				uint32_t vtx_addr = *(uint32_t const *)(sp + 84u + 12u);
				uint32_t vb_hw_addr = *(uint32_t const *)(sp + 84u + 16u);
				uint32_t v_stride = (vtx_type == _rasterizer_vertex_type_model_uncompressed) ? 68u : 32u;

				if ((tri_addr < ctx.tag_base || (tri_addr - ctx.tag_base) >= ctx.tag_sz) &&
					tb_hw_addr >= ctx.tag_base && (tb_hw_addr - ctx.tag_base) + 12u <= ctx.tag_sz)
				{
					tri_addr = *(uint32_t const *)(ctx.tag_buf + (tb_hw_addr - ctx.tag_base) + 4u);
				}
				if ((vtx_addr < ctx.tag_base || (vtx_addr - ctx.tag_base) >= ctx.tag_sz) &&
					vb_hw_addr >= ctx.tag_base && (vb_hw_addr - ctx.tag_base) + 12u <= ctx.tag_sz)
				{
					vtx_addr = *(uint32_t const *)(ctx.tag_buf + (vb_hw_addr - ctx.tag_base) + 4u);
				}

				if (vtx_cnt > 0 && vtx_cnt <= 32768 && tri_cnt > 0 && tri_cnt <= 32768 &&
					tri_addr >= ctx.tag_base && (tri_addr - ctx.tag_base) + (uint32_t)(tri_cnt + 2) * 2u <= ctx.tag_sz &&
					vtx_addr >= ctx.tag_base && (vtx_addr - ctx.tag_base) + (uint32_t)vtx_cnt * v_stride <= ctx.tag_sz)
				{
					uint8_t *v_buf = (uint8_t *)malloc((size_t)vtx_cnt * 68u);
					if (v_buf)
					{
						int32_t vi;
						if (v_stride == 68u)
						{
							memcpy(v_buf, ctx.tag_buf + (vtx_addr - ctx.tag_base), (size_t)vtx_cnt * 68u);
						}
						else
						{
							for (vi = 0; vi < vtx_cnt; vi++)
							{
								forge_decompress_xbox_vertex_to_68b(
									ctx.tag_buf + (vtx_addr - ctx.tag_base) + (uint32_t)vi * 32u,
									v_buf + (size_t)vi * 68u);
							}
						}
						forge_stock_bounds_add_part_68b(
							v_buf, vtx_cnt,
							(node_cnt > 0) ? node_mats : NULL, node_cnt,
							NULL, 0);
						free(v_buf);
					}
				}
			}
		}
	}
	}

	forge_donor_map_close(&ctx);
	return s_stock_bounds_found;
}

/* whether a tag is one of the default palette's, the path of the map of the
pack it was found in into `map_path` (which may be NULL) */
int forge_snap_points_stock_tag(uint32_t group_tag, char const *tag_path, char *map_path, size_t map_path_size)
{
	long pack = port_tag_packs_find(FORGE_PACK);
	int ci;

	if (pack < 0 || !tag_path || !tag_path[0])
		return 0;
	for (ci = 0; ci < g_forge.catalog_count; ci++)
	{
		if (g_forge.catalog[ci].pad && g_forge.catalog[ci].group_tag == group_tag &&
			_stricmp(g_forge.catalog[ci].tag_path, tag_path) == 0)
		{
			if (map_path)
				snprintf(map_path, map_path_size, "maps/%s.map", port_tag_packs_map(pack, g_forge.catalog[ci].pad - 1));
			return 1;
		}
	}
	return 0;
}

int forge_snap_points_read_stock_bounds(uint32_t group_tag, char const *tag_path)
{
	char map_path[512];

	if (!forge_snap_points_stock_tag(group_tag, tag_path, map_path, sizeof(map_path)))
		return 0;
	s_stock_bounds_found = 0;
	if (!forge_stock_bounds_from_donor_map(map_path, group_tag, tag_path))
		return 0;
	forge_snap_points_bounds_set(s_stock_bounds_min, s_stock_bounds_max);
	return 1;
}

/* ---------- openforge runtime helpers for procedural tags (openforge_day_night.c) */

extern void xgpu_texture_cache_invalidate_address(void const *address);

void *openforge_rt_session_calloc(size_t size)
{
	return forge_session_calloc(size);
}

void *openforge_rt_phys_alloc(size_t size)
{
	return forge_phys_alloc(size);
}

long openforge_rt_create_a8r8g8b8_bitmap_tag(
	char const *tag_path,
	int width,
	int height,
	uint32_t const *argb_pixels,
	struct bitmap_data **out_bmp)
{
	struct bitmap_group *bgrp;
	struct bitmap_group_sequence *seq;
	struct bitmap_data *bmp;
	uint32_t pixel_bytes;
	uint8_t *pix_mem;
	D3DBaseTexture *tex;
	long handle;
	int is_pot;

	if (out_bmp)
		*out_bmp = NULL;
	if (!tag_path || !tag_path[0] || width <= 0 || height <= 0 || !argb_pixels)
		return NONE;

	bgrp = (struct bitmap_group *)forge_session_calloc(sizeof(struct bitmap_group));
	seq = (struct bitmap_group_sequence *)forge_session_calloc(sizeof(struct bitmap_group_sequence));
	bmp = (struct bitmap_data *)forge_session_calloc(sizeof(struct bitmap_data));
	if (!bgrp || !seq || !bmp)
		return NONE;

	is_pot = ((width & (width - 1)) == 0 && (height & (height - 1)) == 0) ? 1 : 0;
	pixel_bytes = (uint32_t)(width * height * 4);
	pix_mem = (uint8_t *)forge_phys_alloc(pixel_bytes);
	tex = (D3DBaseTexture *)forge_session_calloc(sizeof(D3DBaseTexture));
	if (!pix_mem || !tex)
		return NONE;
	{
		extern BOOL platform_is_contiguous(const void *address);
		if (!platform_is_contiguous(pix_mem))
		{
			fprintf(stderr, "openforge_rt_create_a8r8g8b8_bitmap_tag: WARNING non-contiguous memory for '%s' (%u bytes)\n",
				tag_path, (unsigned)pixel_bytes);
		}
	}
	if (is_pot)
		rasterizer_xbox_bitmap_swizzle2d_long(pix_mem, argb_pixels, (short)width, (short)height);
	else
		memcpy(pix_mem, argb_pixels, pixel_bytes);

	bgrp->type = 0; /* _bitmap_type_2d */
	bgrp->format = 0; /* 32-bit color */
	bgrp->usage = 0;
	bgrp->import_width = (short)width;
	bgrp->import_height = (short)height;
	bgrp->sequences.count = 1;
	bgrp->sequences.address = seq;
	bgrp->bitmaps.count = 1;
	bgrp->bitmaps.address = bmp;

	snprintf(seq->name, sizeof(seq->name), "default");
	seq->first_bitmap_index = 0;
	seq->bitmap_count = 1;

	bmp->signature = 'bitm';
	bmp->width = (short)width;
	bmp->height = (short)height;
	bmp->depth = 1;
	bmp->type = 0; /* _bitmap_type_2d */
	bmp->format = 11; /* _bitmap_format_a8r8g8b8 */
	bmp->flags = is_pot ? 0x0001u : 0x0010u; /* swizzled POT vs linear fallback */
	bmp->mipmap_count = 0;
	bmp->pixels_offset = 0;
	bmp->pixels_size = (long)pixel_bytes;
	bmp->cache_block_index = NONE;
	bmp->base_address = pix_mem;

	tex->Data = 0;
	tex->Lock = 0;
	tex->Common = D3DCOMMON_TYPE_TEXTURE | 1;
	if (is_pot)
	{
		tex->Format =
			(floor_log2(bmp->height) << D3DFORMAT_VSIZE_SHIFT) |
			(floor_log2(bmp->width) << D3DFORMAT_USIZE_SHIFT) |
			(bitmap_format_to_d3d_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
			(2 << D3DFORMAT_DIMENSION_SHIFT) |
			(1 << D3DFORMAT_MIPMAP_SHIFT) |
			D3DFORMAT_BORDERSOURCE_COLOR |
			D3DFORMAT_DMACHANNEL_A;
		tex->Size = 0;
	}
	else
	{
		tex->Format =
			(bitmap_format_to_d3d_linear_format(bmp->format, bmp->flags) << D3DFORMAT_FORMAT_SHIFT) |
			(1 << D3DFORMAT_MIPMAP_SHIFT) |
			(2 << D3DFORMAT_DIMENSION_SHIFT) |
			D3DFORMAT_BORDERSOURCE_COLOR |
			D3DFORMAT_DMACHANNEL_A;
		tex->Size =
			(((bitmap_mipmap_get_row_pitch(bmp, 0) + D3DTEXTURE_PITCH_ALIGNMENT - 1) / D3DTEXTURE_PITCH_ALIGNMENT - 1)
				<< D3DSIZE_PITCH_SHIFT) |
			((bmp->height - 1) << D3DSIZE_HEIGHT_SHIFT) |
			(bmp->width - 1);
	}
	IDirect3DBaseTexture8_Register(tex, bmp->base_address);
	forge_track_d3d_texture(tex);
	bmp->hardware_format = tex;

	handle = forge_append_runtime_tag_instance('bitm', NONE, NONE, tag_path, bgrp);
	bmp->tag_index = handle;
	if (out_bmp)
		*out_bmp = bmp;
	return handle;
}

void openforge_rt_update_bitmap_pixels(
	struct bitmap_data *bmp,
	uint32_t const *argb_pixels,
	int width,
	int height)
{
	uint32_t pixel_bytes;
	if (!bmp || !bmp->base_address || !argb_pixels)
		return;
	if (bmp->width != (short)width || bmp->height != (short)height)
		return;
	pixel_bytes = (uint32_t)(width * height * 4);
	if (!(bmp->flags & 0x0010u))
		rasterizer_xbox_bitmap_swizzle2d_long(bmp->base_address, argb_pixels, (short)width, (short)height);
	else
		memcpy(bmp->base_address, argb_pixels, pixel_bytes);
	xgpu_texture_cache_invalidate_address(bmp->base_address);
}


