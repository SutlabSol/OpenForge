"""OpenForge Guided Event Marker, Auto-Naming, Welded Kits, [C] Copy, Serialization & Vanilla CE Compiler."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run


def _strip_includes(src: str) -> str:
    lines = []
    for line in src.splitlines():
        if line.strip().startswith("#include "):
            continue
        lines.append(line)
    return "\n".join(lines)


def _extract_hs_functions() -> str:
    hs_src = read("source/hs/hs.c")
    names = set(re.findall(r'^\s*"([a-z0-9_<>+*/=!.-]+)",\s*(?:/\*.*\*/)?\s*$', hs_src, re.M))
    names.update([
        "begin", "if", "cond", "set", "and", "or", "not",
        "sleep", "sleep_until", "wake", "print",
        "+", "-", "*", "/", "=", "!=", "<", "<=", ">", ">=",
    ])
    entries = ", ".join(f'"{n}"' for n in sorted(names))
    return (
        f"static char const *const s_hs_known_names[] = {{ {entries}, NULL }};\n"
        "static int hs_find_function_by_name(char const *name) {\n"
        "    int i;\n"
        "    if (!name) return NONE;\n"
        "    for (i = 0; s_hs_known_names[i]; i++) {\n"
        "        if (_stricmp(s_hs_known_names[i], name) == 0) return i;\n"
        "    }\n"
        "    return NONE;\n"
        "}\n"
    )


def generated(fault=None):
    ev_h = read("port/openforge/include/openforge_events.h")
    ms_h = read("port/openforge/include/openforge_mission.h")
    ra_h = read("port/openforge/include/openforge_rec_anim.h")
    au_h = read("port/openforge/include/openforge_audio_import.h")
    hs_c = read("port/openforge/src/openforge_hs_gen.c")
    ev_c = read("port/openforge/src/openforge_events.c")
    ev_cmp_c = read("port/openforge/src/openforge_events_compile.c")

    types = "\n".join([
        "#define FORGE_MAX_LIVE_INSTANCES 4096",
        "#define FORGE_TAG_PATH_MAX 128",
        "#define FORGE_HEAP_STATIC(type, name) static type name##_storage;",
        "#define FORGE_HEAP(name) (name##_storage)",
        "struct forge_live_instance {",
        "    uint8_t active;",
        "    int32_t object_index;",
        "    int32_t edit_entry_index;",
        "    uint32_t group_tag;",
        "    int16_t team_designator;",
        "    float x, y, z;",
        "    float yaw, pitch, roll;",
        "    char tag_path[FORGE_TAG_PATH_MAX];",
        "};",
        "struct forge_runtime_state {",
        "    struct forge_live_instance live_instances[FORGE_MAX_LIVE_INSTANCES];",
        "    int32_t live_instance_count;",
        "    int32_t hovered_live_index;",
        "    int32_t grabbed_live_index;",
        "};",
        "extern struct forge_runtime_state *g_forge_state;",
        "struct forge_runtime_state *forge_runtime_state_get(void);",
        "#define g_forge (*(g_forge_state ? g_forge_state : forge_runtime_state_get()))",
        "extern int g_forge_session_enabled;",
        "int forge_is_multiplayer_session(void);",
        "void forge_set_status(char const *fmt, ...);",
        "int32_t forge_3d_spawn_object_at(uint32_t group_tag, char const *tag_path, uint8_t source_cache_id,",
        "    float x, float y, float z, float yaw, float pitch, float roll, int16_t team_designator, int broadcast_net);",
        "void forge_3d_delete_instance(int32_t live_idx, int broadcast_net);",
        "enum { _hs_type_void = 0, _hs_type_boolean = 1, _hs_type_real = 2, _hs_type_short = 3, _hs_type_long = 4, _hs_type_string = 5 };",
        "#define HS_MAX_NODES 19001",
        "#define HS_MAX_SCRIPTS 512",
        "#define HS_MAX_GLOBALS 581",
        "static char s_hs_last_error[512] = \"\";",
        "static int32_t s_hs_est_nodes = 0;",
        "static int16_t hc_find_type_by_name(char const *name) {",
        "    if (!name) return -1;",
        "    if (_stricmp(name, \"void\") == 0) return _hs_type_void;",
        "    if (_stricmp(name, \"boolean\") == 0) return _hs_type_boolean;",
        "    if (_stricmp(name, \"real\") == 0) return _hs_type_real;",
        "    if (_stricmp(name, \"short\") == 0) return _hs_type_short;",
        "    if (_stricmp(name, \"long\") == 0) return _hs_type_long;",
        "    if (_stricmp(name, \"string\") == 0) return _hs_type_string;",
        "    return -1;",
        "}",
        _extract_hs_functions(),
    ])

    m_start = hs_c.index("static char const *const s_denied_funcs[]")
    m_end = hs_c.index("/* ---------- Code Generator Helpers */")
    hs_tables = hs_c[m_start:m_end].replace("static int16_t hc_find_type_by_name(char const *name);\n", "")

    m_tok_start = hs_c.index("enum hs_tok_kind")
    m_tok_end = hs_c.index("/* ---------- Self-Contained Bytecode Compiler")
    hs_validator = hs_c[m_tok_start:m_tok_end]

    headers = "\n".join([
        _strip_includes(au_h),
        _strip_includes(ra_h),
        _strip_includes(ms_h),
        _strip_includes(ev_h),
    ])

    code = "\n".join([
        headers,
        hs_tables,
        hs_validator,
        _strip_includes(ev_c),
        _strip_includes(ev_cmp_c),
    ])

    if fault:
        code = mutated(code, *fault)

    return (("events_under_test.inc", types + "\n" + code),)


@pytest.mark.parametrize("case", [
    "auto_naming",
    "default_kits_all_8_types",
    "welded_drag_and_unweld",
    "copy_child_mesh_and_override",
    "ofproj_and_txt_roundtrip",
    "compile_all_8_sp_and_ff",
    "compile_mp_guards_and_cutscene_block",
    "stock_actor_paths_and_resolver",
    "custom_tags_copy_and_roundtrip",
    "phase_b_dropship_and_crew",
    "phase_b_behaviors_and_difficulty",
    "phase_b_doors_coop_fades_and_titles",
    "phase_c_audio_fx_and_helpers",
    "phase_c_multi_chain_and_roundtrip",
    "phase_c_mission_recipes",
])
def test_case(case):
    status, output = run(build("forge_events", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("fault,case", [
    (("\tif (!ev->welded_kit)\n\t\treturn;", "\tif (ev->welded_kit)\n\t\treturn;"), "welded_drag_and_unweld"),
    (("half_ext[0] * 2.0f", "half_ext[0]"), "compile_all_8_sp_and_ff"),
    (("ev->type == OF_EV_CUTSCENE_FLOW && ctx == OF_EV_CTX_MP", "0 && ev->type == OF_EV_CUTSCENE_FLOW && ctx == OF_EV_CTX_MP"), "compile_mp_guards_and_cutscene_block"),
    (("/* Guard MP clients (whose ai_living_count is always 0) so only Host waits & fires clear action */\n\t\tev_hsc_printf(a, \"  (if (> (ai_living_count \\\"%s\\\") 0)\\n\", enc_name);",
      "/* Guard broken */\n\t\tev_hsc_printf(a, \"  (if (>= (ai_living_count \\\"%s\\\") 0)\\n\", enc_name);"),
     "compile_mp_guards_and_cutscene_block"),
    (("snprintf(sq->actor_source_map, sizeof(sq->actor_source_map), \"%s\", actor_source_map ? actor_source_map : \"\");",
      "snprintf(sq->actor_source_map, sizeof(sq->actor_source_map), \"%s\", \"\");"),
     "stock_actor_paths_and_resolver"),
    (("ev_hsc_printf(a, \"  (vehicle_hover %s true)\\n\", ship_name);\n\t\t\tif (ev->ship_seat_mode == OF_EV_SHIP_SEAT_PELICAN_SIDES)",
      "ev_hsc_printf(a, \"  (sleep 1)\\n\");\n\t\t\tif (ev->ship_seat_mode == OF_EV_SHIP_SEAT_PELICAN_SIDES)"),
     "phase_b_dropship_and_crew"),
    (("sq->diff[si].enabled = (diff_scaling != 0);",
      "sq->diff[si].enabled = 0;"),
     "phase_b_behaviors_and_difficulty"),
    (("cc->use_shake[sp] = 1;",
      "cc->use_shake[sp] = 0;"),
     "phase_c_audio_fx_and_helpers"),
    (("targets[1] = ev->chain_extra[0];",
      "targets[1] = -1;"),
     "phase_c_multi_chain_and_roundtrip"),
])
def test_negative_control(fault, case):
    status, _ = run(build("forge_events", generated(fault)), case)
    assert status == CHECK_FAILED
