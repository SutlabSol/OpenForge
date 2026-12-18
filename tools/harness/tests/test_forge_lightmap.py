"""Sky-radiosity extraction and flat BVH2 traversal tests (openforge_lightmap_core.{h,c})."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run


def generated(fault=None):
    hdr = read("port/openforge/include/openforge_lightmap_core.h")
    src = read("port/openforge/src/openforge_lightmap_core.c")
    # Inline the header cleanly before the implementation
    body = src.replace('#include "openforge_lightmap_core.h"', hdr, 1)
    if fault:
        body = mutated(body, *fault)
    return (("lightmap_core.inc", body),)


@pytest.mark.parametrize("case", [
    "bloodgulch_sky",
    "a50_multilight",
    "invalid_sky",
    "bvh_occlusion",
    "tri_strip_decode",
    "bvh_tri_albedo_emissive",
])
def test_case(case):
    status, output = run(build("forge_lightmap", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("case,needle,replacement", [
    (
        "bloodgulch_sky",
        "out->indoor_ambient_power = 1.0f + 0.25f * (raw_in_power - 1.0f) / (1.0f + (raw_in_power - 1.0f));",
        "out->indoor_ambient_power = raw_in_power;",
    ),
    (
        "bvh_occlusion",
        "return (t >= t_min && t <= t_max) ? 1 : 0;",
        "(void)t; return 0;",
    ),
    (
        "tri_strip_decode",
        "if (k & 1)",
        "if (0)",
    ),
])
def test_mutation_fails(case, needle, replacement):
    status, output = run(build("forge_lightmap", generated((needle, replacement))), case)
    assert status == CHECK_FAILED, f"expected check failure under fault injection, got status={status}: {output}"
