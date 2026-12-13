"""OpenForge distributed wire structs, packet formatting, Phased sync flags, permissions, and rate limiting."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure


def generated(fault=None):
    nd_h = read("port/linux/game/network_distributed.h")
    fe_h = read("port/openforge/include/openforge_engine.h")
    fn_c = read("port/openforge/src/openforge_network.c")
    oh = read("source/objects/objects.h")
    defs = "\n".join([
        enum_with(nd_h, "_distributed_message_forge_up"),
        enum_with(nd_h, "DISTRIBUTED_FORGE_PAYLOAD_SIZE"),
        enum_with(fe_h, "_forge_physics_phased"),
        enum_with(fe_h, "OF_PERM_FULL"),
        enum_with(oh, "_object_forge_phased_bit"),
        enum_with(fn_c, "FORGE_RATE_TRANSFORM"),
        structure(nd_h, "distributed_forge_message"),
        structure(fe_h, "forge_live_instance"),
        structure(fn_c, "forge_machine_rate_bucket"),
        "#ifndef SET_FLAG",
        "#define SET_FLAG(flags, bit, val) ((val) ? ((flags) |= (1UL << (bit))) : ((flags) &= ~(1UL << (bit))))",
        "#endif",
        "#ifndef TRUE",
        "#define TRUE 1",
        "#define FALSE 0",
        "#endif",
    ])
    code = "\n".join([
        function(fn_c, "forge_catalog_entry_hash"),
        function(fn_c, "forge_net_coords_valid"),
        function(fn_c, "forge_format_props_packet"),
        function(fn_c, "forge_net_apply_linked_physics_flags"),
        function(fn_c, "forge_net_client_edit_allowed"),
        function(fn_c, "forge_net_packet_rate_kind"),
        function(fn_c, "forge_net_rate_limit_allow"),
    ])
    if fault:
        code = mutated(code, *fault)
    return (("defs.inc", defs), ("under_test.inc", code))


@pytest.mark.parametrize("case", [
    "wire", "coords", "props", "hash",
    "phased_sync", "edit_permissions", "rate_limits",
])
def test_case(case):
    status, output = run(build("forge_network", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("fault,case", [
    (('if (!(x == x && y == y && z == z))', 'if (0)'), 'coords'),
    (('x < -50000.0f || x > 50000.0f', 'x < -500000.0f || x > 500000.0f'), 'coords'),
    (('(unsigned int)inst->group_id', '0u'), 'props'),
    (('if (c == \'/\')\n\t\t\t\tc = \'\\\\\';', 'if (0)\n\t\t\t\tc = \'\\\\\';'), 'hash'),
    (('SET_FLAG(*io_flags, _object_forge_phased_bit, is_phased ? TRUE : FALSE);',
      'SET_FLAG(*io_flags, _object_forge_phased_bit, FALSE);'), 'phased_sync'),
    (('if (machine_perm == OF_PERM_VIEW_ONLY)\n\t\treturn 0;',
      'if (machine_perm == OF_PERM_VIEW_ONLY)\n\t\treturn 1;'), 'edit_permissions'),
    (('if (b->has_sync_req && (uint32_t)(now_ms - b->last_sync_req_ms) < 2000u)',
      'if (b->has_sync_req && (uint32_t)(now_ms - b->last_sync_req_ms) < 10u)'), 'rate_limits'),
])
def test_negative_control(fault, case):
    status, output = run(build("forge_network", generated(fault)), case)
    assert status == CHECK_FAILED, output
