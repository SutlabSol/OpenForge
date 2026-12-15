"""Regression tests for Turn #3 High-severity security hardening fixes."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = [
    "bvh_cycle",
    "chimera_bomb",
    "bc_dims",
    "net_perm_fail_closed",
    "https_only",
    "faber_hooks_contract",
    "lite_armor_bounded_copy",
]

NEGATIVE_CONTROLS = {
    "bvh_allows_back_edge": (
        "if (i + 1U >= node_count || right <= i + 1U || right >= node_count)",
        "if (i + 1U >= node_count || right >= node_count)",
        "bvh_cycle",
    ),
    "chimera_allows_overflow": (
        "if (len > (unsigned long)max_bytes || ctx->out_used > max_bytes - (uint32_t)len)\n\t\treturn 0;",
        "if (ctx->out_used + len > 0x40000000U)\n\t\treturn 0;",
        "chimera_bomb",
    ),
    "bc_allows_wrapping_width": (
        "if (!width || !height || width > 16384u || height > 16384u || !src_blocks || !out_rgba)",
        "if (!width || !height || !src_blocks || !out_rgba)",
        "bc_dims",
    ),
    "net_perm_fails_open": (
        "if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)\n\t\treturn OF_PERM_VIEW_ONLY;",
        "if (machine_index < 0 || machine_index >= FORGE_MAX_CLIENT_MACHINES)\n\t\treturn OF_PERM_FULL;",
        "net_perm_fail_closed",
    ),
    "stats_allows_http_downgrade": (
        'if (!cfg || !cfg[0] || strncmp(cfg, "https://", 8) != 0 || cfg[8] == \'\\0\')',
        'if (!cfg || !cfg[0])',
        "https_only",
    ),
    "hooks_accepts_bad_abi": (
        "if (!hooks || hooks->abi_version != FABER_GAME_HOOKS_VERSION)",
        "if (!hooks)",
        "faber_hooks_contract",
    ),
    "lite_armor_allows_trunc_overflow": (
        "if (n >= dst_cap)\n\t\tn = dst_cap - 1;",
        "if (n > dst_cap)\n\t\tn = dst_cap;",
        "lite_armor_bounded_copy",
    ),
}


def generated(fault=None):
    bvh_h = read("port/linux/game/ocem_bvh.h")
    bvh_c = read("port/linux/game/ocem_bvh.c")
    cache_c = read("port/linux/game/ocem_cache.c")
    codecs_h = read("port/linux/game/ocem_codecs.h")
    codecs_c = read("port/linux/src/ocem_codecs.c")
    net_c = read("port/openforge/src/openforge_network.c")
    bridge_c = read("port/linux/game/faber_social_bridge.c")
    hooks_h = read("port/linux/include/faber_game_hooks.h")
    hooks_c = read("port/linux/game/faber_game_hooks.c")
    social_c = read("port/linux/game/faber_social.c")

    defs = "\n".join([
        structure(bvh_h, "ocem_bvh_vec3"),
        structure(bvh_h, "ocem_bvh_plane"),
        structure(bvh_h, "ocem_bvh_node"),
        structure(bvh_h, "ocem_bvh_tri"),
        structure(bvh_h, "ocem_bvh"),
        enum_with(codecs_h, "_ocem_bc_format_rgba"),
        structure(hooks_h, "faber_game_profile"),
        structure(hooks_h, "faber_game_hooks"),
    ])

    parts = [
        function(bvh_c, "bvh_dot3"),
        function(bvh_c, "bvh_compute_plane"),
        function(bvh_c, "ocem_bvh_unpack"),
        function(bvh_c, "ocem_bvh_dispose"),
        function(cache_c, "chimera_write_cb"),
        function(codecs_c, "ocem_bc_decode_surface"),
        function(net_c, "openforge_net_get_machine_perm"),
        function(bridge_c, "firefight_stats_get_api_base_url"),
        "static struct faber_game_hooks s_faber_hooks;",
        "static int s_faber_hooks_registered = 0;",
        function(hooks_c, "faber_game_hooks_register"),
        function(hooks_c, "faber_game_hooks_reset"),
        function(hooks_c, "faber_hook_game_id"),
        function(hooks_c, "faber_hook_data_dir"),
        function(hooks_c, "faber_hook_monitor_mode_active"),
        function(hooks_c, "faber_hook_get_profile"),
        function(hooks_c, "faber_hook_resolve_engine_tag"),
        function(social_c, "lite_armor_copy_bounded"),
    ]
    code = "\n".join(parts)
    if fault:
        code = mutated(code, *fault)
    return (("defs.inc", defs + "\n"), ("under_test.inc", code + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_openforge_security(case):
    status, output = run(build("openforge_security", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_openforge_security_negative_control(control):
    before, after, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("openforge_security", generated((before, after))), case)
    assert status == CHECK_FAILED, f"fault ({control}) passed '{case}': {output}"
