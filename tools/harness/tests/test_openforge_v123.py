"""OpenForge v1.23.0 visor HUD theme/RGBA and 9-tab compact Mission Studio clearance tests."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["visor_gating", "visor_rgba", "ui_clearance"]

NEGATIVE_CONTROLS = {
    "auto_flips_blue_yellow": (
        "return (monitor_avatar == 0) ? OF_MON_HUD_THEME_BLUE : OF_MON_HUD_THEME_YELLOW;",
        "return (monitor_avatar != 0) ? OF_MON_HUD_THEME_BLUE : OF_MON_HUD_THEME_YELLOW;",
        "visor_gating",
    ),
}


def generated(fault=None):
    hud = read("port/openforge/src/openforge_monitor_hud.c")
    ui = read("port/openforge/src/openforge_ui_panels.c")

    parts = [
        function(hud, "hud_clamp01"),
        function(hud, "hud_smoothstep"),
        function(hud, "hud_absf"),
        function(hud, "hud_sqrtf"),
        function(hud, "openforge_monitor_hud_resolve_theme"),
        function(hud, "openforge_monitor_hud_generate_rgba"),
        function(ui, "p_clamp"),
        function(ui, "of_panel_compute_layout"),
        function(ui, "rect_valid"),
        function(ui, "of_panel_verify_layout"),
        function(ui, "openforge_ui_clearance_run_self_test"),
    ]
    code = "\n".join(parts)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_openforge_v123(case):
    status, output = run(build("openforge_v123", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_openforge_v123_negative_control(control):
    before, after, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("openforge_v123", generated((before, after))), case)
    assert status == CHECK_FAILED, f"fault ({control}) passed '{case}': {output}"


@pytest.mark.parametrize("fname,blue_dom", [
    ("monitor_hud_blue.png", True),
    ("monitor_hud_yellow.png", False),
])
def test_monitor_hud_png_assets(fname, blue_dom):
    from PIL import Image

    img_path = Path(__file__).resolve().parents[3] / "port/openforge/assets/ui" / fname
    assert img_path.is_file(), f"Missing generated visor PNG: {img_path}"
    with Image.open(img_path) as im:
        assert im.mode == "RGBA"
        w, h = im.size
        assert (w, h) == (1920, 1080)
        assert im.getpixel((w // 2, h // 2))[3] == 0
        # Option B: soft peripheral visor veil extends to screen edges and HUD corners
        edge_a = im.getpixel((0, h // 2))[3]
        assert 0 < edge_a < 45
        assert edge_a < im.getpixel((int(w * 0.13), h // 2))[3]
        assert 0 < im.getpixel((int(w * 0.11), int(h * 0.80)))[3] < 45
        assert 0 < im.getpixel((int(w * 0.86), int(h * 0.11)))[3] < 45
        assert 0 < im.getpixel((int(w * 0.86), int(h * 0.20)))[3] < 45
        assert 0 < im.getpixel((int(w * 0.12), int(h * 0.11)))[3] < 45
        row = [im.getpixel((x, h // 2)) for x in range(w // 2)]
        peak = max(row, key=lambda px: px[3])
        assert 120 < peak[3] < 210
        if blue_dom:
            assert peak[2] > peak[0]
        else:
            assert peak[0] > peak[2]
        for y in (120, 540, 960):
            for x in range(0, w // 2, 24):
                assert im.getpixel((x, y)) == im.getpixel((w - 1 - x, y))
