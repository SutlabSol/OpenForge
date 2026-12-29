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


def test_openforge_io_guard_c89():
    import os
    import subprocess
    import tempfile

    root = Path(__file__).resolve().parents[3]
    clang = r"C:\Program Files\LLVM\bin\clang.exe"
    if not Path(clang).is_file():
        clang = "clang"
    zlib_dir = root / "port" / "third_party" / "zlib"
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        harness = tmp_path / "of_guard_test.c"
        exe = tmp_path / ("of_guard_test.exe" if os.name == "nt" else "of_guard_test")
        safe_root = tmp_path / "root"
        safe_root.mkdir()
        inside = safe_root / "maps" / "ok.map"
        inside.parent.mkdir()
        inside.write_bytes(b"ok")
        outside = tmp_path / "bad.map"
        outside.write_bytes(b"bad")
        root_esc = str(safe_root).replace("\\", "\\\\")
        inside_esc = str(inside).replace("\\", "\\\\")
        outside_esc = str(outside).replace("\\", "\\\\")
        harness.write_text(
            f"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "of_io_guard.h"
#include "zlib_prefixed.h"

static int test_deflate(unsigned char *dst, size_t *dst_len, const unsigned char *src, size_t src_len, int level)
{{
    z_stream s;
    int rc;
    memset(&s, 0, sizeof(s));
    s.next_in = (Bytef *)src;
    s.avail_in = (uInt)src_len;
    s.next_out = (Bytef *)dst;
    s.avail_out = (uInt)*dst_len;
    if (z_deflateInit(&s, level) != Z_OK) return 0;
    rc = z_deflate(&s, Z_FINISH);
    *dst_len = (size_t)s.total_out;
    z_deflateEnd(&s);
    return rc == Z_STREAM_END;
}}

int main(void)
{{
    unsigned char zeros[256 * 1024];
    unsigned char zbuf[65536];
    unsigned char outbuf[300 * 1024];
    size_t zlen = sizeof(zbuf);
    size_t got = 0;
    int i;

    assert(of_path_is_safe_rel("maps/bloodgulch.map") == 1);
    assert(of_path_is_safe_rel("../evil.map") == 0);
    assert(of_path_is_safe_rel("a\\\\..\\\\evil.map") == 0);
    assert(of_path_is_safe_rel("/etc/passwd") == 0);
    assert(of_path_is_safe_rel("C:\\\\foo") == 0);
    assert(of_path_is_safe_rel("foo:bar") == 0);
    assert(of_path_is_safe_rel("maps/CON.txt") == 0);
    assert(of_path_is_safe_rel("NUL") == 0);
    assert(of_path_is_safe_rel("com1.map") == 0);
    assert(of_path_is_safe_rel("LPT9") == 0);
    assert(of_path_is_safe_rel("bad\\x7fname") == 0);
    assert(of_path_within_root("{root_esc}", "{inside_esc}") == 1);
    assert(of_path_within_root("{root_esc}", "{outside_esc}") == 0);

    memset(zeros, 0, sizeof(zeros));
    assert(test_deflate(zbuf, &zlen, zeros, sizeof(zeros), Z_BEST_COMPRESSION) == 1);
    assert(of_zlib_decompress_bounded(zbuf, zlen, outbuf, sizeof(outbuf), &got, sizeof(outbuf), 64u) == 0);

    for (i = 0; i < 4096; i++) zeros[i] = (unsigned char)((i * 37 + 11) & 0xFF);
    zlen = sizeof(zbuf);
    assert(test_deflate(zbuf, &zlen, zeros, 4096, Z_DEFAULT_COMPRESSION) == 1);
    assert(of_zlib_decompress_bounded(zbuf, zlen, outbuf, 4096, &got, 4096, 64u) == 1);
    assert(got == 4096 && memcmp(outbuf, zeros, 4096) == 0);

    printf("OF_IO_GUARD_OK\\n");
    return 0;
}}
""",
            encoding="utf-8",
        )
        zlib_srcs = [
            str(zlib_dir / name)
            for name in ("adler32.c", "crc32.c", "deflate.c", "inffast.c", "inflate.c", "inftrees.c", "trees.c", "uncompr.c", "zutil.c")
        ]
        env = os.environ.copy()
        if os.name == "nt":
            env["PATH"] = r"C:\Program Files\LLVM\bin;" + env.get("PATH", "")
        cmd = [
            clang, "-std=gnu89", "-Wall", "-Wextra", "-DZ_PREFIX", "-DOF_IO_GUARD_NO_ZSTD",
            f"-I{root / 'port' / 'openforge' / 'include'}", f"-I{zlib_dir}",
            str(harness), str(root / "port" / "openforge" / "src" / "of_io_guard.c"),
            *zlib_srcs, "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, env=env)
        assert res.returncode == 0, f"compile failed:\n{res.stdout}\n{res.stderr}"
        run_res = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
        assert run_res.returncode == 0, f"run failed:\n{run_res.stdout}\n{run_res.stderr}"
        assert "OF_IO_GUARD_OK" in run_res.stdout
