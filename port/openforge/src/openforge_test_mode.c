/*
OPENFORGE_TEST_MODE.C

One-click Vanilla Test Map launcher & [F6] toggle:
Quick-bakes current Forge state cleanly as self-contained CE v609 (or
MCC v13 if editing MCC), toggles network version to vanilla
HALO_PORT_NETWORK_VERSION, and lets creators play/invite vanilla halo.exe
friends or return cleanly to the editor with [F6].
*/

#include "cseries.h"
#include "objects/objects.h"
#include "units/units.h"
#include "scenario/scenario.h"
#include "tag_files/tag_groups.h"
#include "openforge_version.h"
#include "openforge_engine.h"
#include "openforge_cache_builder.h"
#include "openforge_xbox_to_ce.h"
#include "openforge_baker.h"

extern unsigned long tag_get_group_tag(long tag_index);
#include "openforge_debug.h"
#include "openforge_mission.h"
#include "openforge_sections.h"
#include "openforge_map_settings.h"
#include "openforge_volumes.h"
#include "openforge_ai_routes.h"
#include "openforge_tag_browser.h"
#include "openforge_tag_preview.h"
#include "openforge_profiles.h"
#include "openforge_events.h"
#include "openforge_stock_index.h"
#include "openforge_env_studio.h"
#include "openforge_lightmap.h"
#include "openforge_test_mode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef fopen
#undef remove
#undef malloc
#undef calloc
#undef free

extern int g_forge_session_enabled;
extern void openforge_resolve_current_base_map_path(char *out_path, size_t out_sz);
extern void platform_translate_path(char const *xbox_path, char *out_path, unsigned long out_size);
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
extern void forge_ai_preview_update(int32_t live_idx);
extern void forge_place_held_item(void);
extern void forge_init_map_scenario_entities(void);
extern void forge_3d_saved_markers_apply(
	struct scenario *scen,
	struct forge_player_spawn_entry const *spawns,
	int spawn_count,
	int replace_spawns,
	struct forge_netgame_flag_entry const *flags,
	int flag_count,
	int replace_flags);
extern void forge_3d_saved_object_place(long object_index, float x, float y, float z, float yaw, float pitch, float roll);
extern void forge_set_vanilla_test_slayer_variant(void);
extern void forge_restore_forge_slayer_variant(void);

static struct
{
	int from_editor;
	int is_mcc;
	char editor_map[256];
	float cam_x, cam_y, cam_z;
	float cam_yaw, cam_pitch;
	int restore_pending;
	int restore_bsp_issued;
	int prev_f6_down;
	int prev_f8_down;
	struct forge_scenario_edit_state *saved_edits;
	char saved_save_map_name[64];
	int saved_has_saved_map_once;
	int saved_mode;
	int saved_bsp_section;
	char restore_ofproj_path[512];
} s_test_state;

static void clear_saved_editor_snapshot(void)
{
	if (s_test_state.saved_edits)
	{
		free(s_test_state.saved_edits);
		s_test_state.saved_edits = NULL;
	}
	if (s_test_state.restore_ofproj_path[0])
	{
		remove(s_test_state.restore_ofproj_path);
		s_test_state.restore_ofproj_path[0] = '\0';
	}
	s_test_state.saved_save_map_name[0] = '\0';
	s_test_state.saved_has_saved_map_once = 0;
	s_test_state.saved_mode = 0;
	s_test_state.saved_bsp_section = 0;
	s_test_state.restore_bsp_issued = 0;
	openforge_lightmap_clear_test_stash();
}

static void capture_editor_snapshot(char const *src_map_path)
{
	char backups_dir[512];

	clear_saved_editor_snapshot();
	s_test_state.saved_edits = (struct forge_scenario_edit_state *)malloc(sizeof(*s_test_state.saved_edits));
	if (s_test_state.saved_edits)
		memcpy(s_test_state.saved_edits, &g_forge.edit_state, sizeof(*s_test_state.saved_edits));

	snprintf(s_test_state.saved_save_map_name, sizeof(s_test_state.saved_save_map_name), "%s", g_forge.save_map_name);
	s_test_state.saved_has_saved_map_once = g_forge.has_saved_map_once;
	s_test_state.saved_mode = (int)g_forge.mode;
	s_test_state.saved_bsp_section = forge_sections_available() ? forge_sections_loaded() : forge_map_settings_get()->section;

	backups_dir[0] = '\0';
	platform_translate_path("d:\\OpenForge\\backups", backups_dir, sizeof(backups_dir));
	if (!backups_dir[0])
		snprintf(backups_dir, sizeof(backups_dir), "OpenForge\\backups");
	{
		char of_dir[512];
		of_dir[0] = '\0';
		platform_translate_path("d:\\OpenForge", of_dir, sizeof(of_dir));
		CreateDirectoryA(of_dir[0] ? of_dir : "OpenForge", NULL);
	}
	CreateDirectoryA(backups_dir, NULL);
	snprintf(s_test_state.restore_ofproj_path, sizeof(s_test_state.restore_ofproj_path),
		"%s\\_openforge_test_restore.ofproj", backups_dir);
	openforge_baker_write_ofproj_path(
		s_test_state.restore_ofproj_path,
		src_map_path ? src_map_path : "",
		s_test_state.editor_map,
		&g_forge.edit_state);
	openforge_lightmap_stash_for_test_mode();
}

static long find_matching_default_scenario_object(struct forge_default_object_edit const *de)
{
	struct object_iterator iter;
	struct object_datum *obj;
	long found = NONE;
	float best_d2 = 36.0f;

	object_iterator_new(&iter, (unsigned long)-1, 0);
	while ((obj = object_iterator_next(&iter)) != NULL)
	{
		float dx, dy, dz, d2;
		uint32_t grp;
		if (forge_item_is_owned_by_unit(obj))
			continue;
		if (obj->object.type == _object_type_biped &&
			((struct unit_datum *)obj)->unit.player_index != NONE)
			continue;
		if (de->group_tag != 0 && obj->definition_index != NONE)
		{
			grp = (uint32_t)tag_get_group_tag(obj->definition_index);
			if (grp != de->group_tag)
				continue;
		}
		dx = obj->object.position.x - de->orig_x;
		dy = obj->object.position.y - de->orig_y;
		dz = obj->object.position.z - de->orig_z;
		d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			found = iter.index;
		}
	}
	return found;
}

static void restore_editor_snapshot(void)
{
	struct forge_scenario_edit_state const *se = s_test_state.saved_edits;
	int32_t i;

	if (se)
	{
		for (i = 0; i < g_forge.live_instance_count; i++)
		{
			struct forge_live_instance *inst = &g_forge.live_instances[i];
			if (!inst->active || inst->is_default_scenario_object)
				continue;
			if (inst->object_index != NONE &&
				inst->group_tag != FORGE_GROUP_VOLUME &&
				inst->group_tag != FORGE_GROUP_AI_ROUTE)
			{
				object_delete(inst->object_index);
			}
			inst->active = 0;
		}

		forge_3d_saved_markers_apply(
			global_scenario_try_and_get(),
			se->player_spawns, se->player_spawn_count, se->replace_player_spawns,
			se->netgame_flags, se->netgame_flag_count, se->replace_netgame_flags);

		g_forge.live_instance_count = 0;
		memset(&g_forge.edit_state, 0, sizeof(g_forge.edit_state));
		forge_init_map_scenario_entities();
	}

	if (se)
	{
		for (i = 0; i < (int32_t)se->default_edit_count && g_forge.edit_state.default_edit_count < FORGE_MAX_DEFAULT_OBJECT_EDITS; i++)
		{
			struct forge_default_object_edit const *src = &se->default_edits[i];
			struct forge_default_object_edit *dst;
			long oidx;
			if (!src->active)
				continue;
			dst = &g_forge.edit_state.default_edits[g_forge.edit_state.default_edit_count++];
			*dst = *src;
			oidx = find_matching_default_scenario_object(src);
			if (oidx != NONE)
			{
				if (src->deleted)
					object_delete(oidx);
				else
					forge_3d_saved_object_place(oidx, src->new_x, src->new_y, src->new_z,
						src->new_yaw, src->new_pitch, src->new_roll);
			}
		}

		for (i = 0; i < se->placed_object_count; i++)
		{
			struct forge_placed_object_entry const *po = &se->placed_objects[i];
			int32_t li;
			if (!po->active || !po->tag_path[0] || po->x < -90000.0f)
				continue;
			g_forge_next_spawn_always = po->always_spawn;
			g_forge_next_spawn_scale = po->scale;
			li = forge_3d_spawn_object_at(
				po->group_tag,
				po->tag_path,
				po->source_cache_id,
				po->x, po->y, po->z,
				po->yaw, po->pitch, po->roll,
				po->team_index,
				0);
			if (li >= 0)
			{
				int32_t eidx = g_forge.live_instances[li].edit_entry_index;
				g_forge.live_instances[li].gametype_flags = po->gametype_flags;
				if (eidx >= 0 && eidx < g_forge.edit_state.placed_object_count)
				{
					g_forge.edit_state.placed_objects[eidx].gametype_flags = po->gametype_flags;
					g_forge.edit_state.placed_objects[eidx].placement_flags = po->placement_flags;
				}
				if (po->scale > 0.0f)
					forge_3d_scale_apply(li, po->scale);
				forge_3d_no_damage_apply(li, po->no_damage);
				forge_3d_no_collision_apply(li, po->no_collision);
				forge_3d_closed_door_apply(li, po->closed_door);
			}
		}

		for (i = 0; i < se->ai_spawn_count; i++)
		{
			struct forge_ai_spawn_entry const *ai = &se->ai_spawns[i];
			int32_t li;
			if (!ai->active || !ai->actor_variant_path[0])
				continue;
			li = forge_3d_spawn_object_at(
				FORGE_GROUP_AI_SPAWN,
				ai->actor_variant_path,
				1,
				ai->x, ai->y, ai->z,
				ai->yaw, 0.0f, 0.0f,
				(int16_t)ai->team,
				0);
			if (li >= 0)
			{
				int32_t eidx = g_forge.live_instances[li].edit_entry_index;
				if (eidx >= 0 && eidx < g_forge.edit_state.ai_spawn_count)
					g_forge.edit_state.ai_spawns[eidx] = *ai;
				forge_ai_preview_update(li);
			}
		}
		g_forge.edit_state.ai_spawns_edited = se->ai_spawns_edited;
		g_forge.edit_state.replace_ai_spawns = se->replace_ai_spawns;
		g_forge.edit_state.ai_actor_count = se->ai_actor_count;
		memcpy(g_forge.edit_state.ai_actors, se->ai_actors, sizeof(g_forge.edit_state.ai_actors));
	}

	if (s_test_state.restore_ofproj_path[0])
		openforge_baker_load_ofproj_studio_state(s_test_state.restore_ofproj_path);
	{
		struct openforge_env_state const *env = openforge_env_get();
		if (env)
		{
			int lm_restored = openforge_lightmap_restore_from_test_mode(&env->grade, &env->rebake);
			if (!lm_restored && env->rebake.active)
				openforge_lightmap_rebake_begin(&env->rebake, env->lights, OPENFORGE_MAX_BAKE_LIGHTS, &env->grade);
		}
		openforge_env_apply_live();
	}

	snprintf(g_forge.save_map_name, sizeof(g_forge.save_map_name), "%s", s_test_state.saved_save_map_name);
	g_forge.save_map_name_len = (int)strlen(g_forge.save_map_name);
	g_forge.has_saved_map_once = s_test_state.saved_has_saved_map_once;
	g_forge.mode = (enum forge_editor_mode)s_test_state.saved_mode;
	g_forge.monitor_cam_initialized = 1;
	clear_saved_editor_snapshot();
}

int openforge_test_mode_has_pending_restore(void)
{
	return s_test_state.restore_pending ? 1 : 0;
}

int openforge_test_mode_from_editor_active(void)
{
	return s_test_state.from_editor && openforge_test_mode_active();
}

void openforge_test_mode_reset_on_main_menu(void)
{
	if (openforge_events_debug_is_open())
		openforge_events_debug_toggle();
	s_test_state.from_editor = 0;
	s_test_state.is_mcc = 0;
	s_test_state.restore_pending = 0;
	s_test_state.editor_map[0] = '\0';
	clear_saved_editor_snapshot();
}

int openforge_test_mode_enter_from_channel(int channel_id)
{
	char base_path[512];
	char src_dir[512];
	char custom_dir[512];
	char test_map_path[512];
	char err_buf[256];
	char const *cur_map;
	char const *mcc_lvl;
	int base_is_xbox = 0;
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

	forge_place_held_item();
	forge_3d_clear_live_preview();
	forge_ai_saved_tags_collect();
	openforge_autosave_unlock_clean();

	if (mcc_lvl && mcc_lvl[0])
	{
		char mcc_base[128];
		char mcc_out[128];
		int mcc_ok;
		snprintf(s_test_state.editor_map, sizeof(s_test_state.editor_map), "%s", mcc_lvl);
		s_test_state.is_mcc = 1;
		if (!mcc_package_map_path(mcc_lvl, mcc_base) ||
			!mcc_package_map_path("mcc_maps\\_openforge_test\\_openforge_test", mcc_out))
		{
			forge_set_status("TEST BAKE ERROR: Cannot resolve MCC level path");
			s_test_state.from_editor = 0;
			return 0;
		}
		capture_editor_snapshot(mcc_base);
		openforge_mission_get_mut()->test_start_channel = channel_id;
		mcc_ok = forge_export_mcc_scenario_map(mcc_base, mcc_lvl, &g_forge.edit_state, "_openforge_test", mcc_out);
		openforge_mission_get_mut()->test_start_channel = -1;
		if (!mcc_ok)
		{
			forge_set_status("TEST BAKE ERROR: MCC test export failed");
			clear_saved_editor_snapshot();
			s_test_state.from_editor = 0;
			return 0;
		}

		openforge_set_test_mode(1);
		g_forge_session_enabled = 0;
		openforge_tag_browser_close();
		openforge_profiles_exit();
		openforge_tag_preview_clear();
		g_forge.active_modal = _forge_modal_none;
		ui_widgets_close_all();

		dispose_global_network_game_client();
		dispose_global_network_game_server();
		network_game_accept_remote_connections(FALSE);
		mcc_maps_rescan();
		forge_set_vanilla_test_slayer_variant();
		player_ui_set_single_player_local_player_controller(0, 0);
		main_set_map_name("mcc_maps\\_openforge_test\\_openforge_test");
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
		uint8_t hdr8[8];
		char const *slash;
		char const *bslash;
		char const *sep;
		if (!chk)
		{
			forge_set_status("TEST BAKE ERROR: Missing %s", base_path);
			s_test_state.from_editor = 0;
			return 0;
		}
		if (fread(hdr8, 1, sizeof(hdr8), chk) == sizeof(hdr8))
		{
			uint32_t base_ver = (uint32_t)hdr8[4]
				| ((uint32_t)hdr8[5] << 8)
				| ((uint32_t)hdr8[6] << 16)
				| ((uint32_t)hdr8[7] << 24);
			base_is_xbox = (base_ver == 5u) ? 1 : 0;
		}
		fclose(chk);
		src_dir[0] = '\0';
		slash = strrchr(base_path, '/');
		bslash = strrchr(base_path, '\\');
		sep = (slash && bslash) ? ((slash > bslash) ? slash : bslash) : (slash ? slash : bslash);
		if (sep && sep > base_path)
		{
			size_t dlen = (size_t)(sep - base_path);
			if (dlen >= sizeof(src_dir))
				dlen = sizeof(src_dir) - 1u;
			memcpy(src_dir, base_path, dlen);
			src_dir[dlen] = '\0';
		}
	}

	if (!openforge_stock_index_ready())
	{
		if (!openforge_stock_index_load_cached_only())
			openforge_stock_index_scan(0);
	}

	capture_editor_snapshot(base_path);

	custom_dir[0] = '\0';
	test_map_path[0] = '\0';
	platform_translate_path("d:\\custom_maps", custom_dir, sizeof(custom_dir));
	platform_translate_path("d:\\custom_maps\\_openforge_test.map", test_map_path, sizeof(test_map_path));
	CreateDirectoryA(custom_dir[0] ? custom_dir : "custom_maps", NULL);
	if (!test_map_path[0])
		snprintf(test_map_path, sizeof(test_map_path), "custom_maps/_openforge_test.map");

	err_buf[0] = '\0';
	openforge_debug_set_stage("test_mode_bake");
	openforge_debug_log(
		"TEST_MODE",
		"Starting [F6] test bake from base='%s' dst='%s' channel=%d placed=%d default_edits=%d ai=%d spawns=%d flags=%d",
		base_path,
		test_map_path,
		channel_id,
		(int)g_forge.edit_state.placed_object_count,
		(int)g_forge.edit_state.default_edit_count,
		(int)g_forge.edit_state.ai_spawn_count,
		(int)g_forge.edit_state.player_spawn_count,
		(int)g_forge.edit_state.netgame_flag_count);
	openforge_mission_get_mut()->test_start_channel = channel_id;
	bake_ok = openforge_baker_bake_file(
			base_path,
			&g_forge.edit_state,
			"_openforge_test",
			test_map_path,
			0,
			err_buf,
			sizeof(err_buf));
	openforge_mission_get_mut()->test_start_channel = -1;
	if (!bake_ok)
	{
		openforge_debug_log("TEST_MODE", "Bake FAILED: %s", err_buf[0] ? err_buf : "failed");
		openforge_debug_set_stage("idle");
		forge_set_status("TEST BAKE ERROR: %s", err_buf[0] ? err_buf : "failed");
		clear_saved_editor_snapshot();
		s_test_state.from_editor = 0;
		return 0;
	}
	if (!openforge_validate_ce_map_file_ex(
			test_map_path,
			src_dir[0] ? src_dir : NULL,
			base_is_xbox,
			err_buf,
			sizeof(err_buf)))
	{
		openforge_debug_log("TEST_MODE", "Validation FAILED: %s", err_buf[0] ? err_buf : "invalid map");
		openforge_debug_set_stage("idle");
		forge_set_status("TEST VERIFY ERROR: %s", err_buf[0] ? err_buf : "invalid CE map");
		clear_saved_editor_snapshot();
		s_test_state.from_editor = 0;
		return 0;
	}
	openforge_debug_log("TEST_MODE", "Bake verified OK -> switching to custom_maps\\_openforge_test");
	openforge_debug_set_stage("test_mode_running");

	openforge_set_test_mode(1);
	g_forge_session_enabled = 0;
	openforge_tag_browser_close();
	openforge_profiles_exit();
	openforge_tag_preview_clear();
	g_forge.active_modal = _forge_modal_none;
	ui_widgets_close_all();

	dispose_global_network_game_client();
	dispose_global_network_game_server();
	network_game_accept_remote_connections(FALSE);
	custom_edition_maps_look_again();
	forge_set_vanilla_test_slayer_variant();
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
	s_test_state.restore_bsp_issued = 0;
	ui_widgets_close_all();

	dispose_global_network_game_client();
	dispose_global_network_game_server();
	network_game_accept_remote_connections(FALSE);
	if (was_mcc)
		mcc_maps_rescan();
	else
		custom_edition_maps_look_again();
	forge_restore_forge_slayer_variant();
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
	if (s_test_state.restore_pending)
		return 0;
	if (openforge_test_mode_from_editor_active())
		return openforge_test_mode_return_to_editor();
	if (g_forge_session_enabled && !forge_is_main_menu_active())
		return openforge_test_mode_enter_from_editor();
	return 0;
}

void openforge_test_mode_tick(void)
{
	int cur_f6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
	if (s_test_state.restore_pending && g_forge_session_enabled && !forge_is_main_menu_active() &&
		g_forge.initialized && g_forge.monitor_cam_initialized)
	{
		if (s_test_state.saved_bsp_section > 0 && forge_sections_available() &&
			forge_sections_loaded() != s_test_state.saved_bsp_section)
		{
			if (!s_test_state.restore_bsp_issued)
			{
				s_test_state.restore_bsp_issued = 1;
				forge_map_settings_set_section(s_test_state.saved_bsp_section);
			}
			s_test_state.prev_f6_down = cur_f6;
			return;
		}
		if (forge_sections_available() && forge_sections_switching())
		{
			s_test_state.prev_f6_down = cur_f6;
			return;
		}
		restore_editor_snapshot();
		g_forge.cam_x = s_test_state.cam_x;
		g_forge.cam_y = s_test_state.cam_y;
		g_forge.cam_z = s_test_state.cam_z;
		g_forge.cam_yaw = s_test_state.cam_yaw;
		g_forge.cam_pitch = s_test_state.cam_pitch;
		s_test_state.restore_pending = 0;
		forge_set_status("Returned to Editor - all Forge edits restored");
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
	if (openforge_test_mode_from_editor_active())
	{
		int cur_f8 = (GetAsyncKeyState(0x77) & 0x8000) != 0; /* VK_F8 */
		if (cur_f8 && !s_test_state.prev_f8_down)
			openforge_events_debug_toggle();
		s_test_state.prev_f8_down = cur_f8;
	}
	else
	{
		s_test_state.prev_f8_down = 0;
	}
	s_test_state.prev_f6_down = cur_f6;
}
