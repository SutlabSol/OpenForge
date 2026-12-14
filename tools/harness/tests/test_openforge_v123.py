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
