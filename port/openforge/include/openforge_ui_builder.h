/*
 * OPENFORGE_UI_BUILDER.H
 *
 * Phase 5: Xbox v5 ui.map Scene & Menu Builder.
 * Edits the 3D main menu backdrop scene (sky mood, fog, directional lighting,
 * 15 cutscene camera spline points uicam..point_11, Halo ring & extra scenery,
 * title music track gain), renders 16:9 / 4:3 OpenCE Menu Safe-Zone overlays [F3]
 * and smooth camera preview [F4], exports strict zlib-packed Xbox v5 ui.map
 * (<= 35 MB, zero FLG1), and protects stock ui.map with ui.map.stock.bak.
 */

#ifndef OPENFORGE_UI_BUILDER_H
#define OPENFORGE_UI_BUILDER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_UIMAP_MAX_SIZE_BYTES 0x02300000UL /* 35 MB MAIN_MENU_CACHE_FILE_MAXIMUM_SIZE */
#define OPENFORGE_UIMAP_MAX_CAMS       16
#define OPENFORGE_UIMAP_MAX_SCENERY    8

enum openforge_ui_preset
{
	OF_UI_PRESET_STOCK = 0,
	OF_UI_PRESET_DEEP_SPACE,
	OF_UI_PRESET_SUNSET_ORBIT,
	OF_UI_PRESET_COVENANT_NEBULA,
	OF_UI_PRESET_FLOOD_ECLIPSE,
	OF_UI_PRESET_COUNT
};

enum openforge_ui_tab
{
	OF_UI_TAB_SCENE_SKY = 0,
	OF_UI_TAB_CAMERA,
	OF_UI_TAB_SCENERY,
	OF_UI_TAB_AUDIO,
	OF_UI_TAB_EXPORT,
	OF_UI_TAB_COUNT
};

struct openforge_ui_cam_edit
{
	int overridden;
	char name[32];
	float pos[3];
	float rot[3];   /* yaw, pitch, roll (radians) */
	float fov_deg;  /* degrees */
};

struct openforge_ui_extra_scen
{
	int active;
	float pos[3];
	float rot[3];
};

struct openforge_ui_builder_state
{
	int preset;
	int sky_override;
	float fog_color[3];
	float fog_density;
	float fog_start;
	float fog_opaque;
	float indoor_fog_color[3];
	float indoor_fog_density;

	int cam_count;
	int selected_cam;
	struct openforge_ui_cam_edit cams[OPENFORGE_UIMAP_MAX_CAMS];

	int ring_override;
	float ring_pos[3];
	float ring_rot[3];
	struct openforge_ui_extra_scen extra_scenery[OPENFORGE_UIMAP_MAX_SCENERY];

	int music_override;
	float music_gain; /* 0.0 = muted .. 1.5 */
	int music_muted;

	int safe_zones_visible;
	int cam_preview_active;
	int cam_preview_loop;
	float preview_time;

	char status[160];
	uint32_t last_inflated_bytes;
};

struct openforge_ui_builder_state *openforge_ui_builder_get_mut(void);
struct openforge_ui_builder_state const *openforge_ui_builder_get(void);

void openforge_ui_builder_reset(void);
void openforge_ui_builder_apply_preset(int preset_id);

/* Live editor lifecycle (Main Menu launch or [F9] in-game modal) */
void openforge_ui_builder_enter(void);
void openforge_ui_builder_exit(void);
int openforge_ui_builder_active(void);
int openforge_ui_builder_wants_clear_backdrop(void);

void openforge_ui_builder_toggle_safe_zones(void);
void openforge_ui_builder_toggle_cam_preview(void);
void openforge_ui_builder_update(float dt);
void openforge_ui_builder_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back);
void openforge_ui_builder_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);
int openforge_ui_builder_override_camera(void *out_observer_result);

/* Xbox v5 Validator, Exporter & Non-Destructive Backup/Apply/Restore */
int openforge_ui_builder_validate_xbox_v5(char const *ui_path, char *err_buf, size_t err_sz);
int openforge_ui_builder_export_xbox_v5(char const *src_ui_path, char const *dst_ui_path, char *err_buf, size_t err_sz);
int openforge_ui_builder_export_mod(char const *mod_name_opt, char *err_buf, size_t err_sz);
int openforge_ui_builder_apply_to_maps_dir(char const *maps_dir_opt, char *err_buf, size_t err_sz);
int openforge_ui_builder_restore_stock(char const *maps_dir_opt, char *err_buf, size_t err_sz);
int openforge_ui_builder_has_stock_backup(char const *maps_dir_opt);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_UI_BUILDER_H */
