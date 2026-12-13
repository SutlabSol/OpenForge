"""OpenForge 3D editor math, physics flags, nudge deltas, hold-to-delete, and catalog hashing."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run


def generated(fault=None):
    m3d = read("port/openforge/src/openforge_3d_mode.c")
    net = read("port/openforge/src/openforge_network.c")
    rt = read("port/openforge/src/openforge_runtime_tags.c")
    fe = read("port/openforge/include/openforge_engine.h")
    fcb = read("port/openforge/include/openforge_cache_builder.h")
    oh = read("source/objects/objects.h")

    types = "\n".join([
        enum_with(fe, "_forge_physics_phased"),
        enum_with(oh, "_object_forge_phased_bit"),
        "#ifndef NONE",
        "#define NONE (-1)",
        "#endif",
        "#define FORGE_MAX_PLACED_OBJECTS 2048" if "#define FORGE_MAX_PLACED_OBJECTS 2048" in fcb else "#define FORGE_MAX_PLACED_OBJECTS 1024",
        "#define FORGE_MAX_LIVE_INSTANCES 4096" if "#define FORGE_MAX_LIVE_INSTANCES 4096" in fe else "#define FORGE_MAX_LIVE_INSTANCES 2048",
        "#ifndef SET_FLAG",
        "#define SET_FLAG(flags, bit, val) ((val) ? ((flags) |= (1UL << (bit))) : ((flags) &= ~(1UL << (bit))))",
        "#endif",
        "#ifndef TRUE",
        "#define TRUE 1",
        "#define FALSE 0",
        "#endif",
        "struct forge_tag_inst { long group_tag; long parent_group_tags[2]; long tag_index; char *name; void *base_address; unsigned long unused[2]; };",
        "#define forge_cache_file_tag_instance forge_tag_inst",
        "static void *s_test_tag_instances = NULL;",
        "static long s_test_tag_count = 0;",
        "static void *cache_files_tag_instances(long *c) { if (c) *c = s_test_tag_count; return s_test_tag_instances; }",
        "static void cache_files_set_tag_instances(void *p, long c) { s_test_tag_instances = p; s_test_tag_count = c; }",
        "static void *s_test_heap_ptrs[64];",
        "static int s_test_heap_count = 0;",
        "static void *forge_session_calloc(size_t sz) { void *p = calloc(1, sz); if (p && s_test_heap_count < 64) s_test_heap_ptrs[s_test_heap_count++] = p; return p; }",
        "static struct { void *saved_base_instances; long saved_base_count; void *allocated_instances; long allocated_capacity; } s_dyn_tags;",
        "static void forge_runtime_on_map_unload_test_table(void) {",
        "    int i;",
        "    if (s_dyn_tags.saved_base_instances) { cache_files_set_tag_instances(s_dyn_tags.saved_base_instances, s_dyn_tags.saved_base_count); s_dyn_tags.saved_base_instances = NULL; s_dyn_tags.saved_base_count = 0; }",
        "    if (s_dyn_tags.allocated_instances) { free(s_dyn_tags.allocated_instances); s_dyn_tags.allocated_instances = NULL; }",
        "    s_dyn_tags.allocated_capacity = 0;",
        "    for (i = 0; i < s_test_heap_count; i++) free(s_test_heap_ptrs[i]);",
        "    s_test_heap_count = 0;",
        "}",
    ])

    code = "\n".join([
        function(m3d, "euler_to_forward_up"),
        function(m3d, "forward_up_to_euler"),
        function(m3d, "gametype_flags_label"),
        function(m3d, "cycle_gametype_flags"),
        function(m3d, "forge_should_suppress_editor_input"),
        function(m3d, "forge_apply_physics_mode_flags"),
        function(m3d, "forge_clamp_grab_distance"),
        function(m3d, "forge_item_unbury_decide_pass"),
        function(m3d, "forge_compute_nudge_delta"),
        function(m3d, "forge_compute_nudge_angle_step"),
        function(m3d, "forge_vehicle_min_separation"),
        function(m3d, "forge_spheres_overlap_3d"),
        function(m3d, "forge_vehicle_copy_cooldown_ready"),
        function(m3d, "forge_copy_action_mode"),
        function(m3d, "forge_should_follow_camera_yaw"),
        function(m3d, "forge_hold_to_delete_tick"),
        function(net, "forge_catalog_entry_hash"),
        function(rt, "forge_append_runtime_tag_instance"),
    ])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", types + "\n" + code),)


@pytest.mark.parametrize("case", [
    "euler", "gametype", "hash", "input_suppress",
    "phased_flags", "grab_clamp", "item_unbury", "nudge_math", "hold_delete",
    "tag_table_and_limits", "vehicle_copy_cooldown", "copy_stamp_mode", "nudge_rotation_lock",
])
def test_case(case):
    status, output = run(build("forge_editor", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("fault,case", [
    (('up->k = cp * cr;', 'up->k = -cp * cr;'), 'euler'),
    (('cur = (cur + 6 + dir) % 6;', 'cur = (cur + 6) % 6;'), 'gametype'),
    (('if (c == \'/\')\n\t\t\t\tc = \'\\\\\';', 'if (0)\n\t\t\t\tc = \'\\\\\';'), 'hash'),
    (('return ui_active || chat_typing || console_active;', 'return ui_active || console_active;'), 'input_suppress'),
    (('SET_FLAG(*io_flags, _object_forge_phased_bit, is_phased ? TRUE : FALSE);',
      'SET_FLAG(*io_flags, _object_forge_phased_bit, FALSE);'), 'phased_flags'),
    (('if (dist > max_d)\n\t\treturn max_d;', 'if (0)\n\t\treturn max_d;'), 'grab_clamp'),
    (('if (has_front_hit && front_t >= 0.0f && front_t < back_t - 0.0005f)', 'if (0)'), 'item_unbury'),
    (('dx = ((float)axis_y * fy + (float)axis_x * sy) * step_size;',
      'dx = (float)axis_x * step_size;'), 'nudge_math'),
    (('if (*io_timer >= 0.5f)', 'if (*io_timer >= 0.05f)'), 'hold_delete'),
    (('s_dyn_tags.saved_base_instances = instances;', 's_dyn_tags.saved_base_instances = NULL;'), 'tag_table_and_limits'),
    (('((uint32_t)(now_ms - last_ms) >= cooldown_ms) ? 1 : 0;', '1;'), 'vehicle_copy_cooldown'),
    (('return (grabbed_live_idx >= 0) ? 2 : 1;', 'return 1;'), 'copy_stamp_mode'),
    (('return (grabbed_live_idx >= 0 && held_facing_mode != 0 && !nudge_mode_active) ? 1 : 0;',
      'return (grabbed_live_idx >= 0 && held_facing_mode != 0) ? 1 : 0;'), 'nudge_rotation_lock'),
])
def test_negative_control(fault, case):
    status, output = run(build("forge_editor", generated(fault)), case)
    assert status == CHECK_FAILED, output
