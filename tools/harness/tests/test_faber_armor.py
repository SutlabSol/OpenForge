"""FaberOnline v5.1.0 ARMOR: parsing, Team vs FFA colors, monitor guard, peer sync & lobby_armor JSON."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402


def _extract_c_fn_quoted_safe(source: str, name: str) -> str:
    m = re.search(r"^(?:static |__inline )?[\w *]+?\b" + re.escape(name) + r"\(\s*[^;{]*\)\s*\{", source, re.M)
    if not m:
        raise LookupError(name)
    i = source.index("{", m.start()) + 1
    depth = 1
    in_sq = False
    in_dq = False
    esc = False
    while depth and i < len(source):
        ch = source[i]
        if esc:
            esc = False
        elif ch == "\\" and (in_sq or in_dq):
            esc = True
        elif ch == "'" and not in_dq:
            in_sq = not in_sq
        elif ch == '"' and not in_sq:
            in_dq = not in_dq
        elif not in_sq and not in_dq:
            if ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
        i += 1
    return source[m.start():i]

CASES = ["armor_roundtrip", "load_before_init_and_clamp", "team_vs_ffa", "monitor_guard", "peer_sync", "lobby_json", "death_cam_corpse"]

NEGATIVE_CONTROLS = {
    "team_overrides_red_blue": (("if (!team_game)\n\t\t\tout_color_scratch[0]", "if (1)\n\t\t\tout_color_scratch[0]"), "team_vs_ffa"),
}


def generated(fault=None):
    hdr = read("port/linux/include/faber_armor.h")
    src = read("port/linux/game/faber_armor.c")
    live = read("port/windows/src/win32_openforge_faberlive.c")

    hdr_inc = "\n".join([
        "#define FABER_ARMOR_REGION_SLOTS 8",
        enum_with(hdr, "_faber_species_spartan"),
        enum_with(hdr, "_elite_preset_minor"),
        enum_with(hdr, "_spartan_preset_mk5_standard"),
        structure(hdr, "faber_armor_loadout"),
        "void faber_armor_initialize(void);",
        "boolean faber_armor_ensure_xbox_elites_extracted(boolean force_retry);",
        "void faber_armor_load_profile_line(char const *line);",
        "size_t faber_armor_append_profile_line(char *buf, size_t pos, size_t cap);",
        "size_t faber_armor_append_json(struct faber_armor_loadout const *lo, char *buf, size_t pos, size_t cap);",
        "void faber_armor_set_peer_cosmetics(char const *player_name, struct faber_armor_loadout const *loadout);",
    ])

    armor_fns = "\n".join([
        "#define FABER_ELITE_EXTRACTED_FLAG \"OpenForge/cosmetics/elites/extracted_v1.flag\"",
        "#define FABER_ELITE_TAG_PATH \"characters\\\\elite\\\\elite\"",
        "#define FABER_ELITE_SPECOPS_TAG_PATH \"characters\\\\elite\\\\elite special\"",
        "#define FABER_ELITE_FP_TAG_PATH \"characters\\\\elite\\\\fp\\\\fp\"",
        "#define MAX_PEER_COSMETICS 32",
        structure(src, "faber_peer_cosmetic_entry"),
        "static struct faber_armor_loadout s_profile_loadout;",
        "static boolean s_local_armor_active = FALSE;",
        "static boolean s_armor_initialized = FALSE;",
        "static struct faber_peer_cosmetic_entry s_peers[MAX_PEER_COSMETICS];",
        "static short s_peer_next = 0;",
        "static long s_cached_map_scenario = NONE;",
        "static long s_cached_elite_model = NONE;",
        "static long s_cached_specops_model = NONE;",
        "static long s_cached_elite_fp_model = NONE;",
        "static boolean s_elite_resolve_attempted[2] = { FALSE, FALSE };",
        "static boolean s_elite_fp_resolve_attempted = FALSE;",
        "static boolean s_elite_bad_logged[2] = { FALSE, FALSE };",
        "static short s_elite_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];",
        "static short s_specops_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];",
        "static real_matrix4x3 s_elite_rel_mat[2][MAXIMUM_NODES_PER_MODEL];",
        "static long s_bone_map_cyborg_model[2] = { NONE, NONE };",
        "static boolean s_bone_map_built[2] = { FALSE, FALSE };",
        function(src, "reset_loadout_defaults"),
        "boolean faber_armor_ensure_xbox_elites_extracted(boolean force_retry) { (void)force_retry; return FALSE; }",
        function(src, "faber_armor_initialize"),
        function(src, "resolve_elite_model_outside_render"),
        function(src, "resolve_elite_fp_model_outside_render"),
        function(src, "faber_armor_has_active_local_loadout"),
        function(src, "faber_armor_get_loadout"),
        function(src, "faber_armor_reset_profile_state"),
        function(src, "parse_armor_line_to_struct"),
        function(src, "faber_armor_load_profile_line"),
        function(src, "append_clamped"),
        function(src, "faber_armor_append_profile_line"),
        function(src, "faber_armor_append_json"),
        function(src, "normalize_peer_key_upper"),
        function(src, "faber_armor_set_peer_cosmetics"),
        function(src, "resolve_unit_loadout"),
        function(src, "resolve_elite_model_for_current_map"),
        function(src, "ci_contains"),
        function(src, "find_cyborg_bone_match"),
        function(src, "find_model_node_ci"),
        function(src, "build_bone_remap_if_needed"),
        function(src, "faber_armor_render_override"),
        function(src, "faber_armor_apply_unit_colors"),
        function(src, "faber_armor_get_custom_fp_hands_model"),
        function(src, "faber_armor_fp_hands_override"),
    ])

    live_fns = "\n".join([
        _extract_c_fn_quoted_safe(live, "of_clamp_int"),
        _extract_c_fn_quoted_safe(live, "of_json_match_brace"),
        _extract_c_fn_quoted_safe(live, "of_json_find_key"),
        _extract_c_fn_quoted_safe(live, "of_json_str"),
        _extract_c_fn_quoted_safe(live, "of_json_int"),
        _extract_c_fn_quoted_safe(live, "of_format_lobby_armor_from_json"),
    ])

    if fault:
        armor_fns = mutated(armor_fns, *fault)

    return (
        ("armor_hdr.inc", hdr_inc + "\n"),
        ("armor_under_test.inc", armor_fns + "\n"),
        ("live_under_test.inc", live_fns + "\n"),
    )


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("faber_armor", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("faber_armor", generated(fault)), case)
    assert status == CHECK_FAILED, f"fault ({control}) passed '{case}'"


def test_elite_cosmetics_sync_invariants():
    live = read("port/windows/src/win32_openforge_faberlive.c")
    src = read("port/linux/game/faber_armor.c")

    # 1. of_query_lite_armor_line accepts bare and prefixed armor_line values
    qfn = _extract_c_fn_quoted_safe(live, "of_query_lite_armor_line")
    assert 'fl_loader_get_extra_cosmetic("armor_line"' in qfn
    assert 'strncmp(buf, "ARMOR:", 6) == 0' in qfn
    assert 'snprintf(out, cap, "ARMOR:%s", buf);' in qfn

    # 2. faber_armor_ensure_xbox_elites_extracted validates bipd_elite_*.ocetags existence
    rfn = _extract_c_fn_quoted_safe(src, "elite_ocetags_reachable")
    assert "bipd_elite_*.ocetags" in src
    assert "%s/cosmetics/elites" in rfn
    assert "%s/cached_tags" in rfn
    assert "shared_root" in rfn
    assert "elite_ocetags_reachable(shared_root)" in _extract_c_fn_quoted_safe(src, "faber_armor_ensure_xbox_elites_extracted")

    # 3. Switching to Elite resets s_elite_resolve_attempted[0..1] when cached model is NONE
    lfn = _extract_c_fn_quoted_safe(src, "faber_armor_load_profile_line")
    assert "s_elite_resolve_attempted[0] = FALSE;" in lfn
    assert "s_elite_resolve_attempted[1] = FALSE;" in lfn
    assert "if (cached == NONE)" in lfn

    # 4. Periodic fallback poll when !s_local_armor_active
    tfn = _extract_c_fn_quoted_safe(src, "faber_armor_tick_sync")
    assert "!s_local_armor_active" in tfn
    assert "faber_hook_get_armor_line" in tfn

    # 5. Death-cam corpse owner preservation, FP legs override & v5.7.3 rest-pose delta retargeting + FP arms
    units_c = read("source/units/units.c")
    render_c = read("source/render/render_objects.c")
    fp_c = read("source/interface/first_person_weapons.c")
    assert "unit->object.owner_player_index = unit->unit.player_index;\n\t\t\tplayer_died(unit->unit.player_index);" in units_c
    assert "if (object->object.type == _object_type_biped && draw_model != NONE)" in render_c
    assert "if (src_mats[cb].scale < 0.05f)" in src
    assert "matrix4x3_transform_point" in src
    assert "faber_armor_fp_hands_override" in src
    assert "faber_armor_get_custom_fp_hands_model" in src
    assert "faber_armor_fp_hands_override" in fp_c
    assert "faber_armor_get_custom_fp_hands_model" in fp_c
    assert 'if (model_find_node(base_model, "bip01 head") == NONE)' in src

