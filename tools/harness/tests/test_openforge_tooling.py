"""Asset-free unit & integration tests for OpenForge tooling (Phases 1-5)."""

from __future__ import annotations

import json
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def _read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8", errors="replace")


def _strip_includes(src: str) -> str:
    return "\n".join(line for line in src.splitlines() if not line.strip().startswith("#include "))


def _extract_c_function(src: str, signature_prefix: str) -> str:
    start = src.find(signature_prefix)
    assert start >= 0, f"Could not find {signature_prefix}"
    brace = src.find("{", start)
    assert brace >= 0
    depth = 0
    for i in range(brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[start : i + 1]
    raise AssertionError(f"Unbalanced braces in {signature_prefix}")


def test_openforge_c_tooling_harness(tmp_path: Path):
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    assert cc is not None, "Need clang/cc/gcc on PATH to run C tooling harness"

    outliner_h = _read("port/openforge/include/openforge_outliner.h")
    outliner_c = _read("port/openforge/src/openforge_outliner.c")
    gizmo_h = _read("port/openforge/include/openforge_gizmo.h")
    gizmo_c = _read("port/openforge/src/openforge_gizmo.c")
    autosave_h = _read("port/openforge/include/openforge_autosave.h")
    autosave_c = _read("port/openforge/src/openforge_autosave.c")
    tools_c = _read("port/openforge/src/openforge_tools.c")
    real_array_fn = _extract_c_function(tools_c, "int openforge_tools_compute_array_transforms(")

    c_src = "\n".join([
        "#define OPENFORGE_OUTLINER_HARNESS 1",
        "#define OPENFORGE_GIZMO_HARNESS 1",
        "#define OPENFORGE_AUTOSAVE_HARNESS 1",
        "#include <assert.h>",
        "#include <ctype.h>",
        "#include <math.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "#include <time.h>",
        "enum openforge_array_mode { OF_ARRAY_OFF = 0, OF_ARRAY_LINEAR, OF_ARRAY_RADIAL_RING, OF_ARRAY_COUNT };",
        "struct openforge_array_transform { float x, y, z, yaw, pitch, roll; };",
        _strip_includes(outliner_h),
        _strip_includes(gizmo_h),
        _strip_includes(autosave_h),
        _strip_includes(outliner_c),
        _strip_includes(gizmo_c),
        _strip_includes(autosave_c),
        real_array_fn,
        """
int main(void) {
    /* 1. Outliner filtering, search, formatting & sort */
    struct of_outliner_entry es[4];
    int idxs[4];
    int cnt;
    char buf[64];
    memset(es, 0, sizeof(es));
    es[0].kind = OF_OL_KIND_INSTANCE; strcpy(es[0].badge, "VEHI"); strcpy(es[0].name, "SCORPION_WINTER");
    es[0].dist = 40.0f; es[0].is_injected = 1; es[0].injected_bytes = 610u * 1024u;
    es[1].kind = OF_OL_KIND_EVENT; strcpy(es[1].badge, "EVNT"); strcpy(es[1].name, "EV_PELICAN_DROP");
    es[1].dist = 12.0f; es[1].is_injected = 1; es[1].injected_bytes = 1200u * 1024u;
    es[2].kind = OF_OL_KIND_LIGHT; strcpy(es[2].badge, "LGHT"); strcpy(es[2].name, "SPOTLIGHT_01");
    es[2].dist = 20.0f; es[2].is_injected = 0; es[2].injected_bytes = 0u;
    es[3].kind = OF_OL_KIND_GROUP; strcpy(es[3].badge, "GRP "); strcpy(es[3].name, "WELD GROUP #2");
    es[3].dist = 5.0f; es[3].group_id = 2;

    assert(openforge_outliner_str_icontains("EV_PELICAN_DROP", "pelican") == 1);
    assert(openforge_outliner_str_icontains("EV_PELICAN_DROP", "ghost") == 0);
    openforge_outliner_format_size(1572864u, buf, sizeof(buf));
    assert(strcmp(buf, "1.5 MB") == 0);
    openforge_outliner_format_size(4096u, buf, sizeof(buf));
    assert(strcmp(buf, "4 KB") == 0);

    cnt = openforge_outliner_filter_and_sort(es, 4, OF_OL_TAB_INJECTED, "", OF_OL_SORT_SIZE, idxs, 4);
    assert(cnt == 2 && idxs[0] == 1 && idxs[1] == 0);
    cnt = openforge_outliner_filter_and_sort(es, 4, OF_OL_TAB_ALL, "spot", OF_OL_SORT_DISTANCE, idxs, 4);
    assert(cnt == 1 && idxs[0] == 2);
    cnt = openforge_outliner_filter_and_sort(es, 4, OF_OL_TAB_GROUPS, "", OF_OL_SORT_DISTANCE, idxs, 4);
    assert(cnt == 1 && idxs[0] == 3);

    /* 2. Gizmo math & axis-lock cycling */
    assert(openforge_gizmo_run_self_test() == 1);
    openforge_gizmo_set_axis(0);
    openforge_gizmo_set_local(0);
    openforge_gizmo_cycle_axis_key(3); /* FREE -> WORLD Z */
    assert(openforge_gizmo_get_axis() == 3 && openforge_gizmo_get_local() == 0);
    assert(strcmp(openforge_gizmo_axis_label(3, 0), "WORLD Z") == 0);
    openforge_gizmo_cycle_axis_key(3); /* WORLD Z -> LOCAL Z */
    assert(openforge_gizmo_get_axis() == 3 && openforge_gizmo_get_local() == 1);
    assert(strcmp(openforge_gizmo_axis_label(3, 1), "LOCAL Z") == 0);
    openforge_gizmo_cycle_axis_key(3); /* LOCAL Z -> FREE */
    assert(openforge_gizmo_get_axis() == 0);

    /* 3. Linear & Radial Array transforms (real openforge_tools.c) */
    {
        struct openforge_array_transform xf[8];
        int n = openforge_tools_compute_array_transforms(OF_ARRAY_LINEAR, 3, 2.0f, 0, 1.0f, 2.0f, 3.0f, 0.0f, 0.0f, 0.0f, xf, 8);
        assert(n == 3);
        assert((float)fabs((double)(xf[0].x - 3.0f)) < 1e-4f);
        assert((float)fabs((double)(xf[2].x - 7.0f)) < 1e-4f);
        n = openforge_tools_compute_array_transforms(OF_ARRAY_RADIAL_RING, 4, 5.0f, 1, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, xf, 8);
        assert(n == 4);
        assert((float)fabs((double)(xf[0].x - 5.0f)) < 1e-4f);
        assert((float)fabs((double)(xf[1].y - 5.0f)) < 1e-4f);
        assert((float)fabs((double)(xf[2].x + 5.0f)) < 1e-4f);
        assert((float)fabs((double)(xf[3].y + 5.0f)) < 1e-4f);
    }

    /* 4. Autosave path sanitization, slot rotation, meta parsing & age formatting */
    openforge_autosave_sanitize_map_name("C:\\\\maps\\\\..\\\\Blood Gulch!!..map", buf, sizeof(buf));
    assert(strstr(buf, "..") == NULL && strchr(buf, '/') == NULL && strchr(buf, '\\\\') == NULL);
    assert(strchr(buf, ':') == NULL);
    openforge_autosave_sanitize_map_name("", buf, sizeof(buf));
    assert(strcmp(buf, "unnamed_map") == 0);
    openforge_autosave_sanitize_map_name("..", buf, sizeof(buf));
    assert(strcmp(buf, "unnamed_map") == 0);
    openforge_autosave_sanitize_map_name("D:\\\\custom_maps\\\\my_map...", buf, sizeof(buf));
    assert(strstr(buf, "..") == NULL && strchr(buf, ':') == NULL && buf[strlen(buf) - 1] != '.');
    assert(openforge_autosave_next_slot(4, 5) == 0);
    assert(openforge_autosave_next_slot(2, 5) == 3);
    assert(openforge_autosave_next_slot(9, 10) == 0);
    {
        struct of_autosave_snapshot sn;
        memset(&sn, 0, sizeof(sn));
        assert(openforge_autosave_parse_meta_line("AUTOSAVE_META|1700000000|48|6|14|sidewinder", &sn) == 1);
        assert(sn.timestamp_utc == 1700000000LL && sn.object_count == 48 && sn.event_count == 6 && sn.injected_tag_count == 14);
        assert(strcmp(sn.map_name, "sidewinder") == 0);
        openforge_autosave_format_age(1700000000LL, 1700000125LL, buf, sizeof(buf));
        assert(strcmp(buf, "2m AGO") == 0);
        openforge_autosave_format_age(1700000000LL, 1700000045LL, buf, sizeof(buf));
        assert(strcmp(buf, "45s AGO") == 0);
    }

    printf("OPENFORGE_TOOLING_HARNESS_PASS\\n");
    return 0;
}
        """,
    ])
    c_file = tmp_path / "openforge_tooling_harness.c"
    exe = tmp_path / ("openforge_tooling_harness.exe" if sys.platform == "win32" else "openforge_tooling_harness")
    c_file.write_text(c_src, encoding="utf-8")
    cmd = [cc, "-std=gnu89", "-O1", "-D_CRT_SECURE_NO_WARNINGS", str(c_file), "-o", str(exe)]
    if sys.platform != "win32":
        cmd.append("-lm")
    comp = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    assert comp.returncode == 0, comp.stdout + comp.stderr
    res = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True)
    assert res.returncode == 0, res.stdout + res.stderr
    assert "OPENFORGE_TOOLING_HARNESS_PASS" in res.stdout


def test_openforge_ui_clearance_new_panels(tmp_path: Path):
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    assert cc is not None, "Need clang/cc/gcc on PATH to run UI clearance test"
    ui_h = _read("port/openforge/include/openforge_ui_panels.h")
    ui_c = _read("port/openforge/src/openforge_ui_panels.c")
    # Compile real layout & verify helpers without runtime drawing hooks
    layout_body = ui_c.split("void of_panel_draw_frame(")[0]
    verify_fn = _extract_c_function(ui_c, "int of_panel_verify_layout(")
    c_src = "\n".join([
        "#include <assert.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "static short openforge_ui_measure_str_px(int large, long font, char const *s) { (void)font; return (short)(strlen(s) * (large ? 8 : 7)); }",
        _strip_includes(ui_h),
        _extract_c_function(ui_c, "static int p_clamp("),
        _extract_c_function(ui_c, "void of_panel_compute_layout("),
        _extract_c_function(ui_c, "static int rect_valid("),
        verify_fn,
        """
int main(void) {
    static short const res[][2] = { {640,480},{1280,720},{1920,1080},{2560,1080},{3840,2160},{1706,1280} };
    static struct { char const *n; enum of_panel_style s; int t, p, sub; } const panels[] = {
        { "Outliner 6-tab", OF_PANEL_LEFT_COMPACT, 6, 0, 1 },
        { "Studio 4-tab", OF_PANEL_LEFT_COMPACT, 4, 0, 1 },
        { "Recovery 0-tab", OF_PANEL_CENTER_BROWSER, 0, 0, 1 }
    };
    int r, i;
    char err[256];
    for (r = 0; r < 6; r++) {
        for (i = 0; i < 3; i++) {
            struct of_panel_layout lay;
            of_panel_compute_layout(0, 0, res[r][0], res[r][1], panels[i].s, panels[i].t, panels[i].p, panels[i].sub, &lay);
            if (!of_panel_verify_layout(&lay, 0, 0, res[r][0], res[r][1], err, sizeof(err))) {
                fprintf(stderr, "FAIL %s @ %dx%d: %s\\n", panels[i].n, res[r][0], res[r][1], err);
                return 1;
            }
        }
    }
    printf("UI_CLEARANCE_NEW_PANELS_PASS\\n");
    return 0;
}
        """,
    ])
    c_file = tmp_path / "ui_clearance_new.c"
    exe = tmp_path / ("ui_clearance_new.exe" if sys.platform == "win32" else "ui_clearance_new")
    c_file.write_text(c_src, encoding="utf-8")
    comp = subprocess.run([cc, "-std=gnu89", "-O1", "-D_CRT_SECURE_NO_WARNINGS", str(c_file), "-o", str(exe)], cwd=ROOT, capture_output=True, text=True)
    assert comp.returncode == 0, comp.stdout + comp.stderr
    res = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True)
    assert res.returncode == 0, res.stdout + res.stderr
    assert "UI_CLEARANCE_NEW_PANELS_PASS" in res.stdout


def test_openforge_bump_and_sync_tools():
    p1 = subprocess.run([sys.executable, str(ROOT / "tools/openforge_bump.py"), "--check"], cwd=ROOT, capture_output=True, text=True)
    assert p1.returncode == 0, p1.stdout + p1.stderr
    p2 = subprocess.run([sys.executable, str(ROOT / "tools/openforge_sync_check.py")], cwd=ROOT, capture_output=True, text=True)
    assert p2.returncode == 0, p2.stdout + p2.stderr


def test_openforge_pack_inspect_project_and_validate_map(tmp_path: Path):
    proj = tmp_path / "test_mod.ofproj"
    proj.write_text(
        "\n".join([
            "AUTOSAVE_META|1700000000|2|1|3|bloodgulch",
            "base=maps\\bloodgulch.map",
            "map=bloodgulch_mod",
            "OBJECT|0x7363656E|scenery\\rock|1|2|3|0|0|0|0",
            "OBJECT|0x76656869|vehicles\\warthog|4|5|6|0|0|0|0",
            "DEFAULT_EDIT|1|0|0|0|0|0|0|0|0|0|0|scenery\\tree",
            "OBJECT_LOCKED|0x7363656E|1|2|3|scenery\\rock",
            "OF_EVENT|0|1|EV_AMBUSH_01",
            "BAKE_LIGHT|1|0|0|0|1|1|1|1|1|1|1|10|0.5|0|0.3",
            "ENV_LIGHT|bsp=0|0|0|0|0|0|0",
            "VARIANT|SUPER_HOG",
            "TAG_REASSIGN_START|0x77656170|a|b",
            "PACK_REF|unsc_airborne.ofpack",
        ]) + "\n",
        encoding="utf-8",
    )
    p = subprocess.run(
        [sys.executable, str(ROOT / "tools/openforge_pack.py"), "inspect-project", str(proj), "--json"],
        cwd=ROOT, capture_output=True, text=True,
    )
    assert p.returncode == 0, p.stderr
    data = json.loads(p.stdout)
    assert data["base_map"] == "maps\\bloodgulch.map"
    assert data["output_map"] == "bloodgulch_mod"
    assert data["placed_objects"] == 2
    assert data["default_edits"] == 1
    assert data["locked_objects"] == 1
    assert data["events"] == 1
    assert data["lights"] == 1
    assert data["variants"] == 1
    assert data["tag_gc_ops"] == 1
    assert data["autosave_meta"]["injected_tag_count"] == 3
    assert data["pack_refs"] == ["unsc_airborne.ofpack"]

    # Build a minimal valid synthetic CE v609 .map buffer (1 tag: scnr)
    tag_name = b"levels\\test\\test\x00"
    table_off = 0x28
    entry_size = 32
    name_off = table_off + entry_size
    data_off = (name_off + len(tag_name) + 3) & ~3
    tag_buf = bytearray(data_off + 64)
    base_va = 0x40440000
    struct.pack_into("<IIII", tag_buf, 0, base_va + table_off, 0xE1740000, 0, 1)
    struct.pack_into(
        "<IIIIIIII", tag_buf, table_off,
        struct.unpack(">I", b"scnr")[0], 0xFFFFFFFF, 0xFFFFFFFF, 0xE1740000,
        base_va + name_off, base_va + data_off, 0, 0,
    )
    tag_buf[name_off : name_off + len(tag_name)] = tag_name
    tag_off = 0x800
    total_size = tag_off + len(tag_buf)
    hdr = bytearray(0x800)
    hdr[0x00:0x04] = b"daeh"
    struct.pack_into("<I", hdr, 0x04, 609)
    struct.pack_into("<I", hdr, 0x08, total_size)
    struct.pack_into("<I", hdr, 0x10, tag_off)
    struct.pack_into("<I", hdr, 0x14, len(tag_buf))
    hdr[0x20 : 0x20 + 4] = b"test"
    struct.pack_into("<I", hdr, 0x64, zlib.crc32(tag_buf) & 0xFFFFFFFF)
    struct.pack_into("<I", hdr, 0x1FC, 0)
    hdr[0x7FC:0x800] = b"toof"

    good_map = tmp_path / "good.map"
    good_map.write_bytes(bytes(hdr) + bytes(tag_buf))
    pv = subprocess.run(
        [sys.executable, str(ROOT / "tools/openforge_pack.py"), "validate-map", str(good_map), "--json"],
        cwd=ROOT, capture_output=True, text=True,
    )
    assert pv.returncode == 0, pv.stdout + pv.stderr
    vdata = json.loads(pv.stdout)
    assert vdata["valid"] is True
    assert vdata["tag_count"] == 1
    assert vdata["external_tag_count"] == 0
    assert vdata["largest_bsp_bytes"] == 0

    # Non-zero FLG1 trailer must fail validation
    bad_hdr = bytearray(hdr)
    struct.pack_into("<I", bad_hdr, 0x1FC, 0x31474C46)
    bad_map = tmp_path / "bad_flg1.map"
    bad_map.write_bytes(bytes(bad_hdr) + bytes(tag_buf))
    pb = subprocess.run(
        [sys.executable, str(ROOT / "tools/openforge_pack.py"), "validate-map", str(bad_map), "--json"],
        cwd=ROOT, capture_output=True, text=True,
    )
    assert pb.returncode == 1
    bdata = json.loads(pb.stdout)
    assert bdata["valid"] is False
