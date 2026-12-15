"""Regression tests for Phase 1 OpenForge bug sweep fixes."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = [
    "truncate_aliasing",
    "str_builder_fail",
    "test_mode_guard",
    "mem_read_bounds",
]

NEGATIVE_CONTROLS = {
    "truncate_clears_before_strlen": (
        "slen = strlen(src);",
        "dst[0] = '\\0'; slen = strlen(src);",
        "truncate_aliasing",
    ),
    "str_builder_ignores_oom_latch": (
        "sb->failed = 1;\n\t\t\treturn 0;",
        "return 0;",
        "str_builder_fail",
    ),
    "toggle_skips_restore_pending_guard": (
        "if (s_test_state.restore_pending)\n\t\treturn 0;\n\t",
        "",
        "test_mode_guard",
    ),
    "mem_read_wraps_u32": (
        "if (!m || !m->data || offset > m->size || size > m->size - offset)",
        "if (!m || !m->data || (uint32_t)offset + size > m->size)",
        "mem_read_bounds",
    ),
}


def generated(fault=None):
    ui = read("port/openforge/src/openforge_ui_panels.c")
    rt = read("port/openforge/src/openforge_runtime_tags.c")
    tm = read("port/openforge/src/openforge_test_mode.c")
    x2c = read("port/openforge/src/openforge_xbox_to_ce.c")

    parts = [
        function(ui, "of_panel_truncate_text"),
        function(rt, "fsb_append_bytes"),
        function(rt, "fsb_append_str"),
        function(tm, "openforge_test_mode_toggle"),
        function(x2c, "of_mem_read"),
        function(x2c, "of_mcc_mem_read"),
    ]
    code = "\n".join(parts)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_openforge_bug_sweep(case):
    status, output = run(build("openforge_bug_sweep", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_openforge_bug_sweep_negative_control(control):
    before, after, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("openforge_bug_sweep", generated((before, after))), case)
    assert status == CHECK_FAILED, f"fault ({control}) passed '{case}': {output}"
