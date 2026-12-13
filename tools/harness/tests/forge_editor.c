/*
FORGE_EDITOR.C (test)

Tests OpenForge 3D orientation math, gametype filter cycling/labels, canonical
catalog hashing, Phased/no-collision physics flags, grab clamping, item
unbury decision logic, nudge deltas, hold-to-delete, vehicle copy cooldowns,
stamp/copy mode, camera yaw locking, and dynamic runtime tag table cleanup.
*/

#include "harness.h"

#include <math.h>
#include <stdint.h>

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("euler")
	{
		float tests[3][3] = {
			{ 0.5f, 0.25f, -0.4f },
			{ -2.1f, 0.0f, 1.2f },
			{ 1.1f, -0.7f, 0.3f }
		};
		int i;
		for (i = 0; i < 3; i++)
		{
			real_vector3d fwd, up;
			float y = 0.0f, p = 0.0f, r = 0.0f;
			euler_to_forward_up(tests[i][0], tests[i][1], tests[i][2], &fwd, &up);
			forward_up_to_euler(&fwd, &up, &y, &p, &r);
			CHECK(fabsf(up.k) > 0.0f || fabsf(tests[i][2]) > 0.0f, "valid up vector");
			CHECK(fabsf(y - tests[i][0]) < 1e-4f, "yaw round-trip failed");
			CHECK(fabsf(p - tests[i][1]) < 1e-4f, "pitch round-trip failed");
			CHECK(fabsf(r - tests[i][2]) < 1e-4f, "roll round-trip failed");
		}
	}
	else CASE("gametype")
	{
		uint16_t m = 0x0FFFu;
		m = cycle_gametype_flags(m, 1);
		CHECK(m == 0x0001u && strcmp(gametype_flags_label(m), "CTF Only") == 0, "expected CTF Only");
		m = cycle_gametype_flags(m, 1);
		CHECK(m == 0x0002u && strcmp(gametype_flags_label(m), "Slayer Only") == 0, "expected Slayer Only");
		m = cycle_gametype_flags(m, -1);
		CHECK(m == 0x0001u, "expected reverse step to CTF Only");
		CHECK(strcmp(gametype_flags_label(0), "All Modes (Default)") == 0, "0 maps to All Modes");
	}
	else CASE("hash")
	{
		uint32_t h1 = forge_catalog_entry_hash('scen', "scenery\\rocks\\BouldeR");
		uint32_t h2 = forge_catalog_entry_hash('scen', "SCENERY/Rocks/boulder");
		uint32_t h3 = forge_catalog_entry_hash('vehi', "scenery/rocks/boulder");
		CHECK(h1 != 0u && h1 == h2, "hash should normalize case and path separators");
		CHECK(h1 != h3, "hash should incorporate group_tag");
	}
	else CASE("input_suppress")
	{
		CHECK(forge_should_suppress_editor_input(0, 0, 0) == 0, "normal play should allow monitor input");
		CHECK(forge_should_suppress_editor_input(1, 0, 0) == 1, "pause menu must suppress monitor input");
		CHECK(forge_should_suppress_editor_input(0, 1, 0) == 1, "text chat typing must suppress monitor input");
		CHECK(forge_should_suppress_editor_input(0, 0, 1) == 1, "dev console must suppress monitor input");
		CHECK(forge_should_suppress_editor_input(0, 1, 1) == 1, "chat + console must suppress monitor input");
		CHECK(forge_should_suppress_editor_input(1, 1, 1) == 1, "all active must suppress monitor input");
	}
	else CASE("phased_flags")
	{
		unsigned long flags = 0UL;
		forge_apply_physics_mode_flags(&flags, _forge_physics_phased, 0, 0);
		CHECK((flags & (1UL << _object_no_collisions_bit)) != 0UL,
			"Phased released must set _object_no_collisions_bit");
		CHECK((flags & (1UL << _object_forge_phased_bit)) != 0UL,
			"Phased released must set _object_forge_phased_bit");

		forge_apply_physics_mode_flags(&flags, _forge_physics_fixed, 0, 0);
		CHECK((flags & (1UL << _object_no_collisions_bit)) == 0UL,
			"Fixed released must clear _object_no_collisions_bit");
		CHECK((flags & (1UL << _object_forge_phased_bit)) == 0UL,
			"Fixed released must clear _object_forge_phased_bit");

		forge_apply_physics_mode_flags(&flags, _forge_physics_normal, 0, 1);
		CHECK((flags & (1UL << _object_no_collisions_bit)) != 0UL,
			"explicit no_collision must set _object_no_collisions_bit even in Normal mode");
		CHECK((flags & (1UL << _object_forge_phased_bit)) == 0UL,
			"Normal + no_collision must keep phased bit cleared");

		forge_apply_physics_mode_flags(&flags, _forge_physics_normal, 1, 0);
		CHECK((flags & (1UL << _object_no_collisions_bit)) != 0UL,
			"Held Normal object must disable collisions while dragged");
		CHECK((flags & (1UL << _object_forge_phased_bit)) == 0UL,
			"Held Normal object must keep phased bit cleared");
	}
	else CASE("grab_clamp")
	{
		CHECK(fabsf(forge_clamp_grab_distance(0.2f, 1.5f, 25.0f) - 1.5f) < 1e-5f, "clamp min");
		CHECK(fabsf(forge_clamp_grab_distance(40.0f, 1.5f, 25.0f) - 25.0f) < 1e-5f, "clamp max");
		CHECK(fabsf(forge_clamp_grab_distance(7.25f, 1.5f, 25.0f) - 7.25f) < 1e-5f, "mid passthrough");
	}
	else CASE("item_unbury")
	{
		float next_z = 0.0f;
		CHECK(forge_item_unbury_decide_pass(1, 0.25f, 12.0f, 0, 0.0f, &next_z) == 1,
			"inside solid object with only backface hit must lift");
		CHECK(fabsf(next_z - 12.05f) < 1e-4f, "lifted z must be top surface + 0.05");

		next_z = 0.0f;
		CHECK(forge_item_unbury_decide_pass(1, 0.50f, 15.0f, 1, 0.20f, &next_z) == 0,
			"closer front face means under an overhang, must not teleport above ceiling");

		CHECK(forge_item_unbury_decide_pass(0, 0.0f, 0.0f, 0, 0.0f, &next_z) == 0,
			"no backface hit leaves item unchanged");
	}
	else CASE("nudge_math")
	{
		float dx = 0.0f, dy = 0.0f, dz = 0.0f;
		float a1, a5;

		forge_compute_nudge_delta(1, -1, 1, 0.10f, 0, 1.57f, &dx, &dy, &dz);
		CHECK(fabsf(dx - 0.10f) < 1e-5f && fabsf(dy + 0.10f) < 1e-5f && fabsf(dz - 0.10f) < 1e-5f,
			"world axis nudge must ignore camera yaw");

		forge_compute_nudge_delta(0, 1, 0, 0.25f, 1, 0.0f, &dx, &dy, &dz);
		CHECK(fabsf(dx - 0.25f) < 1e-4f && fabsf(dy) < 1e-4f && fabsf(dz) < 1e-5f,
			"camera-aligned forward at yaw=0 must point along +X");

		forge_compute_nudge_delta(0, 1, 0, 0.25f, 1, 1.5707963f, &dx, &dy, &dz);
		CHECK(fabsf(dx) < 1e-4f && fabsf(dy - 0.25f) < 1e-4f && fabsf(dz) < 1e-5f,
			"camera-aligned forward at yaw=+90deg must point along +Y");

		a1 = forge_compute_nudge_angle_step(1, 0);
		a5 = forge_compute_nudge_angle_step(-1, 1);
		CHECK(fabsf(a1 - (3.14159265f / 180.0f)) < 1e-5f, "rot step 0 must be 1 deg");
		CHECK(fabsf(a5 + 5.0f * (3.14159265f / 180.0f)) < 1e-5f, "rot step 1 must be 5 deg");
	}
	else CASE("hold_delete")
	{
		float timer = 0.0f;
		int fired = 0;

		CHECK(forge_hold_to_delete_tick(0, 1, 1, 0.016f, &timer, &fired) == 1,
			"instant mode fires immediately on just_pressed");
		CHECK(forge_hold_to_delete_tick(0, 1, 0, 0.016f, &timer, &fired) == 0,
			"instant mode must not refire while held");

		forge_hold_to_delete_tick(0, 0, 0, 0.016f, &timer, &fired);
		CHECK(forge_hold_to_delete_tick(1, 1, 1, 0.20f, &timer, &fired) == 0,
			"hold mode must not fire at 0.20s");
		CHECK(forge_hold_to_delete_tick(1, 1, 0, 0.20f, &timer, &fired) == 0,
			"hold mode must not fire at 0.40s");
		CHECK(forge_hold_to_delete_tick(1, 0, 0, 0.016f, &timer, &fired) == 0 && timer == 0.0f,
			"releasing early resets hold timer");

		CHECK(forge_hold_to_delete_tick(1, 1, 1, 0.30f, &timer, &fired) == 0, "0.30s < 0.50s");
		CHECK(forge_hold_to_delete_tick(1, 1, 0, 0.25f, &timer, &fired) == 1, "0.55s >= 0.50s fires");
		CHECK(forge_hold_to_delete_tick(1, 1, 0, 0.25f, &timer, &fired) == 0, "latches after firing once");
	}
	else CASE("tag_table_and_limits")
	{
		struct forge_tag_inst base_tags[4];
		void *cur_ptr = NULL;
		long cur_cnt = 0;
		long idx0, idx1;
		int dummy_def = 0x1234;

		CHECK(FORGE_MAX_PLACED_OBJECTS == 2048 && FORGE_MAX_LIVE_INSTANCES >= FORGE_MAX_PLACED_OBJECTS,
			"live_instances capacity must hold all placed objects");

		memset(base_tags, 0, sizeof(base_tags));
		base_tags[0].tag_index = (long)0xE1740000;
		base_tags[1].tag_index = (long)0xE1750001;
		base_tags[2].tag_index = (long)0xE1760002;
		base_tags[3].tag_index = (long)0xE1770003;
		s_test_tag_instances = base_tags;
		s_test_tag_count = 4;

		idx0 = forge_append_runtime_tag_instance('ustr', NONE, NONE, "pc\\pause\\save_forge_button text", &dummy_def);
		idx1 = forge_append_runtime_tag_instance('DeLa', NONE, NONE, "pc\\pause\\save_forge_button", &dummy_def);
		CHECK(idx0 != NONE && idx1 != NONE && s_test_tag_count == 6,
			"unified tag append must grow tag table cleanly");
		CHECK(s_dyn_tags.saved_base_instances == base_tags && s_dyn_tags.saved_base_count == 4,
			"saved_base_instances must preserve original base table");

		cur_ptr = cache_files_tag_instances(&cur_cnt);
		CHECK(cur_ptr != base_tags && cur_cnt == 6, "active table must point to grown allocation before unload");
		forge_runtime_on_map_unload_test_table();
		CHECK(s_test_tag_instances == base_tags && s_test_tag_count == 4,
			"map unload must restore base tag instances without dangling pointers");
		CHECK(s_dyn_tags.allocated_instances == NULL && s_test_heap_count == 0,
			"map unload must free dynamic tag arrays and tracked names");
	}
	else CASE("vehicle_copy_cooldown")
	{
		float min_small = forge_vehicle_min_separation(0.5f);
		float min_hog = forge_vehicle_min_separation(1.8f);
		float min_pelican = forge_vehicle_min_separation(8.0f);

		CHECK(fabsf(min_small - 2.4f) < 1e-4f, "small radius clamps min separation to >= 2.4");
		CHECK(fabsf(min_hog - (1.8f * 1.85f)) < 1e-4f, "warthog radius scales separation");
		CHECK(fabsf(min_pelican - (4.0f * 1.85f)) < 1e-4f, "huge radius clamps at 4.0 * 1.85");
		CHECK(forge_spheres_overlap_3d(1.0f, 2.0f, 3.0f, 2.0f, 2.0f, 3.0f, 3.0f) == 1,
			"spheres within min_dist overlap");
		CHECK(forge_spheres_overlap_3d(1.0f, 2.0f, 3.0f, 5.0f, 2.0f, 3.0f, 3.0f) == 0,
			"spheres outside min_dist are clear");

		CHECK(forge_vehicle_copy_cooldown_ready(0, 100u, 0u, 1000u) == 1,
			"first vehicle copy always allowed even early in session");
		CHECK(forge_vehicle_copy_cooldown_ready(1, 5000u, 5000u, 0u) == 1,
			"zero cooldown disables gating");
		CHECK(forge_vehicle_copy_cooldown_ready(1, 5999u, 5000u, 1000u) == 0,
			"vehicle copy blocked before 1000ms elapses");
		CHECK(forge_vehicle_copy_cooldown_ready(1, 6000u, 5000u, 1000u) == 1,
			"vehicle copy allowed at exact 1000ms boundary");
		CHECK(forge_vehicle_copy_cooldown_ready(1, 0x00000100u, 0xFFFFFE00u, 1000u) == 0,
			"wraparound delta 768ms < 1000ms remains blocked");
		CHECK(forge_vehicle_copy_cooldown_ready(1, 0x00000200u, 0xFFFFFE00u, 1000u) == 1,
			"wraparound delta 1024ms >= 1000ms is allowed");
	}
	else CASE("copy_stamp_mode")
	{
		CHECK(forge_copy_action_mode(-1, 0, 0, 0) == 1, "empty-handed copy uses aimed copy+grab");
		CHECK(forge_copy_action_mode(42, 0, 0, 0) == 2, "holding object copy stamps without releasing");
		CHECK(forge_copy_action_mode(0, 0, 0, 0) == 2, "slot 0 held counts as holding");
		CHECK(forge_copy_action_mode(5, 1, 0, 0) == 0, "modal open disables copy/stamp");
		CHECK(forge_copy_action_mode(5, 0, 1, 0) == 0, "holding rotate disables copy/stamp");
		CHECK(forge_copy_action_mode(5, 0, 0, 1) == 0, "koth group placement disables copy/stamp");
	}
	else CASE("nudge_rotation_lock")
	{
		CHECK(forge_should_follow_camera_yaw(3, 1, 0) == 1, "FOLLOW CAM follows view when not nudging");
		CHECK(forge_should_follow_camera_yaw(3, 0, 0) == 0, "WORLD LOCKED ignores view yaw");
		CHECK(forge_should_follow_camera_yaw(3, 1, 1) == 0, "Nudge mode locks held yaw against camera look");
		CHECK(forge_should_follow_camera_yaw(-1, 1, 0) == 0, "unheld ignores follow cam");
	}
	return 0;
}
