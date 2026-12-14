/*
 * OPENFORGE_MONITOR_HUD.H
 *
 * Procedural Halo 3-style Monitor / Sentinel curved optical visor HUD overlay.
 * Drawn in render.c after scene AA and strictly BEFORE interface_draw_screen()
 * so it frames gameplay behind all native HUD elements and Forge menus.
 */

#ifndef OPENFORGE_MONITOR_HUD_H
#define OPENFORGE_MONITOR_HUD_H

#ifdef __cplusplus
extern "C" {
#endif

enum openforge_monitor_hud_theme
{
	OF_MON_HUD_THEME_OFF = 0,
	OF_MON_HUD_THEME_BLUE = 1,
	OF_MON_HUD_THEME_YELLOW = 2
};

int openforge_monitor_hud_resolve_theme(
	int session_enabled,
	int editor_mode,
	int main_menu_active,
	int ui_widgets_active_flag,
	int monitor_avatar,
	int hud_mode);

void openforge_monitor_hud_generate_rgba(
	unsigned char *rgba_out,
	int width,
	int height,
	int theme);

void openforge_monitor_hud_render(short width, short height);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MONITOR_HUD_H */
