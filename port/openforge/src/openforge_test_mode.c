/*
OPENFORGE_TEST_MODE.C

One-click Vanilla Test Map launcher & [F6] toggle:
Quick-bakes current Forge state cleanly as self-contained CE v609 (or
MCC v13 if editing MCC), toggles network version to vanilla
HALO_PORT_NETWORK_VERSION, and lets creators play/invite vanilla halo.exe
friends or return cleanly to the editor with [F6].
*/

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_engine.h"
#include "openforge_cache_builder.h"
#include "openforge_baker.h"
#include "openforge_mission.h"
#include "openforge_test_mode.h"

#include <stdio.h>
#include <string.h>
#include <xtl.h>

extern int g_forge_session_enabled;
extern void openforge_resolve_current_base_map_path(char *out_path, size_t out_sz);
extern void custom_edition_maps_look_again(void);
extern void dispose_global_network_game_client(void);
extern void dispose_global_network_game_server(void);
extern void network_game_accept_remote_connections(boolean accept);
extern void player_ui_set_single_player_local_player_controller(long player, long controller);
extern void main_set_map_name(char const *map_name);
extern void main_disallow_persistent_storage(void);
extern void main_set_difficulty(short difficulty);
extern void game_connection_set(short connection);
extern void main_menu_switch_to_single_player(void);
extern void player_ui_remember_player1_profile(boolean remember);
extern void ui_play_audio_feedback_sound(short index);
extern void ui_widgets_close_all(void);
extern char const *mcc_cache_level_name(void);
extern int mcc_package_map_path(char const *level, char *path);
extern void mcc_maps_rescan(void);
extern int forge_export_mcc_scenario_map(
	char const *base_map_path,
	char const *base_level,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	char const *output_map_path);
extern void forge_ai_saved_tags_collect(void);

static struct
{
	int from_editor;
	int is_mcc;
	char editor_map[256];
	float cam_x, cam_y, cam_z;
	float cam_yaw, cam_pitch;
	int restore_pending;
	int prev_f6_down;
} s_test_state;

int openforge_test_mode_from_editor_active(void)
{
	return s_test_state.from_editor && openforge_test_mode_active();
}

void openforge_test_mode_reset_on_main_menu(void)
{
	s_test_state.from_editor = 0;
	s_test_state.is_mcc = 0;
	s_test_state.restore_pending = 0;
	s_test_state.editor_map[0] = '\0';
}

int openforge_test_mode_enter_from_channel(int channel_id)
{
	char base_path[512];
	char err_buf[256];
	char const *cur_map;
	char const *mcc_lvl;
	int bake_ok = 0;

	if (forge_is_main_menu_active())
		return 0;

	mcc_lvl = mcc_cache_level_name();
	cur_map = forge_get_active_map_name();
	s_test_state.cam_x = g_forge.cam_x;
	s_test_state.cam_y = g_forge.cam_y;
	s_test_state.cam_z = g_forge.cam_z;
	s_test_state.cam_yaw = g_forge.cam_yaw;
	s_test_state.cam_pitch = g_forge.cam_pitch;
	s_test_state.from_editor = 1;

	forge_ai_saved_tags_collect();

	if (mcc_lvl && mcc_lvl[0])
	{
		char mcc_base[128];
		char mcc_out[128];
		snprintf(s_test_state.editor_map, sizeof(s_test_state.editor_map), "%s", mcc_lvl);
		s_test_state.is_mcc = 1;
		if (!mcc_package_map_path(mcc_lvl, mcc_base) ||
			!mcc_package_map_path("mcc_maps\\forge\\_openforge_test", mcc_out))
		{
			forge_set_status("TEST BAKE ERROR: Cannot resolve MCC level path");
			s_test_state.from_editor = 0;
			return 0;
		}
		if (!forge_export_mcc_scenario_map(mcc_base, mcc_lvl, &g_forge.edit_state, "_openforge_test", mcc_out))
		{
			forge_set_status("TEST BAKE ERROR: MCC test export failed");
			s_test_state.from_editor = 0;
			return 0;
		}

		openforge_set_test_mode(1);
		g_forge_session_enabled = 0;
		g_forge.active_modal = _forge_modal_none;
		ui_widgets_close_all();

		dispose_global_network_game_client();
		dispose_global_network_game_server();
		network_game_accept_remote_connections(FALSE);
		mcc_maps_rescan();
		player_ui_set_single_player_local_player_controller(0, 0);
		main_set_map_name("mcc_maps\\forge\\_openforge_test");
		main_disallow_persistent_storage();
		main_set_difficulty(1);
		game_connection_set(0);
		main_menu_switch_to_single_player();
		player_ui_remember_player1_profile(TRUE);
		ui_play_audio_feedback_sound(2);
		return 1;
	}

	s_test_state.is_mcc = 0;
	snprintf(s_test_state.editor_map, sizeof(s_test_state.editor_map), "%s",
		(cur_map && cur_map[0]) ? cur_map : "bloodgulch");

	base_path[0] = '\0';
	openforge_resolve_current_base_map_path(base_path, sizeof(base_path));
	if (!base_path[0])
	{
		forge_set_status("TEST BAKE ERROR: Base map not found on disk");
		s_test_state.from_editor = 0;
		return 0;
	}
	{
		FILE *chk = fopen(base_path, "rb");
		if (!chk)
		{
			forge_set_status("TEST BAKE ERROR: Missing %s", base_path);
			s_test_state.from_editor = 0;
			return 0;
		}
		fclose(chk);
	}

	CreateDirectoryA("custom_maps", NULL);
	err_buf[0] = '\0';
	openforge_mission_get_mut()->test_start_channel = channel_id;
	bake_ok = openforge_baker_bake_file(
			base_path,
			&g_forge.edit_state,
			"_openforge_test",
			"custom_maps/_openforge_test.map",
			0,
			err_buf,
			sizeof(err_buf));
	openforge_mission_get_mut()->test_start_channel = -1;
	if (!bake_ok)
	{
		forge_set_status("TEST BAKE ERROR: %s", err_buf[0] ? err_buf : "failed");
		s_test_state.from_editor = 0;
		return 0;
	}

	openforge_set_test_mode(1);
	g_forge_session_enabled = 0;
	g_forge.active_modal = _forge_modal_none;
	ui_widgets_close_all();

	dispose_global_network_game_client();
	dispose_global_network_game_server();
	network_game_accept_remote_connections(FALSE);
	custom_edition_maps_look_again();
	player_ui_set_single_player_local_player_controller(0, 0);
	main_set_map_name("custom_maps\\_openforge_test");
	main_disallow_persistent_storage();
	main_set_difficulty(1);
	game_connection_set(0);
	main_menu_switch_to_single_player();
	player_ui_remember_player1_profile(TRUE);
	ui_play_audio_feedback_sound(2);
	return 1;
}

int openforge_test_mode_enter_from_editor(void)
{
	return openforge_test_mode_enter_from_channel(-1);
}

int openforge_test_mode_return_to_editor(void)
{
	int was_mcc;
	if (!s_test_state.from_editor)
		return 0;

	was_mcc = s_test_state.is_mcc;
	openforge_set_test_mode(0);
	g_forge_session_enabled = 1;
	s_test_state.from_editor = 0;
	s_test_state.is_mcc = 0;
	s_test_state.restore_pending = 1;
	ui_widgets_close_all();

	dispose_global_network_game_client();
	dispose_global_network_game_server();
	network_game_accept_remote_connections(FALSE);
	if (was_mcc)
		mcc_maps_rescan();
	else
		custom_edition_maps_look_again();
	player_ui_set_single_player_local_player_controller(0, 0);
	main_set_map_name(s_test_state.editor_map[0] ? s_test_state.editor_map : "bloodgulch");
	main_disallow_persistent_storage();
	main_set_difficulty(1);
	game_connection_set(0);
	main_menu_switch_to_single_player();
	player_ui_remember_player1_profile(TRUE);
	ui_play_audio_feedback_sound(2);
	return 1;
}

int openforge_test_mode_toggle(void)
{
	if (openforge_test_mode_from_editor_active())
		return openforge_test_mode_return_to_editor();
	if (g_forge_session_enabled && !forge_is_main_menu_active())
		return openforge_test_mode_enter_from_editor();
	return 0;
}

void openforge_test_mode_tick(void)
{
	int cur_f6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
	if (s_test_state.restore_pending && g_forge_session_enabled && !forge_is_main_menu_active() && g_forge.initialized)
	{
		g_forge.cam_x = s_test_state.cam_x;
		g_forge.cam_y = s_test_state.cam_y;
		g_forge.cam_z = s_test_state.cam_z;
		g_forge.cam_yaw = s_test_state.cam_yaw;
		g_forge.cam_pitch = s_test_state.cam_pitch;
		s_test_state.restore_pending = 0;
	}
	if (cur_f6 && !s_test_state.prev_f6_down && !forge_is_main_menu_active())
	{
		if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
			g_forge_session_enabled &&
			!openforge_test_mode_from_editor_active())
		{
			openforge_test_mode_enter_from_channel(openforge_mission_selected_channel());
		}
		else if (openforge_test_mode_from_editor_active() ||
			(g_forge_session_enabled && g_forge.active_modal == _forge_modal_none))
		{
			openforge_test_mode_toggle();
		}
	}
	s_test_state.prev_f6_down = cur_f6;
}
