#!/usr/bin/env python3
"""Generate port/openforge/include/openforge_blam_endian.inl from Halo's real C headers & Clang AST.

Walks port/linux/game/tag_schema_*.c to discover every TAG_SCHEMA_DEFINITION(name, type, fields),
dumps the i686-pc-windows-msvc Clang AST JSON for each schema TU, computes exact byte offsets &
contiguous 16-bit/32-bit swap runs (handling unions without double-swapping and skipping tag_string/
byte padding/pointers), and writes openforge_blam_endian.inl.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_INL = ROOT / "port" / "openforge" / "include" / "openforge_blam_endian.inl"

SCHEMA_FILES = [
    ROOT / "port" / "linux" / "game" / "tag_schema_objects.c",
    ROOT / "port" / "linux" / "game" / "tag_schema_models.c",
    ROOT / "port" / "linux" / "game" / "tag_schema_collision.c",
    ROOT / "port" / "linux" / "game" / "tag_schema_render.c",
    ROOT / "port" / "linux" / "game" / "tag_schema_effects.c",
    ROOT / "port" / "linux" / "game" / "tag_schema_scenario.c",
]

CLANG_BASE_FLAGS = [
    "--target=i686-pc-windows-msvc",
    "-fms-extensions",
    "-fcommon",
    "-std=gnu89",
    "-w",
    "-DDEBUG",
    "-Dxbox",
    "-D_USE_32BIT_TIME_T",
    "-D_CRT_SECURE_NO_WARNINGS",
    "-D_CRT_NONSTDC_NO_WARNINGS",
    "-include",
    "port/windows/include/halo_windows_prefix.h",
    "-Iport/windows/include/crt",
    "-Iport/windows/include",
    "-iquote",
    "port/linux/include",
    "-iquote",
    "port/linux/game",
    "-Isource",
    "-Isource/main",
    "-Isource/cseries",
    "-Isource/sound",
    "-Isource/bink",
    "-Isource/saved films",
    "-Isource/saved games",
    "-Isource/cache",
    "-Isource/units",
    "-Isource/text",
    "-Isource/tag_files",
    "-Isource/structures",
    "-Isource/shell",
    "-Isource/shaders",
    "-Isource/scenario",
    "-Isource/render",
    "-Isource/rasterizer",
    "-Isource/physics",
    "-Isource/objects",
    "-Isource/objects/widgets",
    "-Isource/networking",
    "-Isource/models",
    "-Isource/memory",
    "-Isource/memory/zlib",
    "-Isource/math",
    "-Isource/tool",
    "-Isource/items",
    "-Isource/interface",
    "-Isource/input",
    "-Isource/hs",
    "-Isource/game",
    "-Isource/effects",
    "-Isource/editor",
    "-Isource/dialogs",
    "-Isource/devices",
    "-Isource/cutscene",
    "-Isource/camera",
    "-Isource/bungie_net",
    "-Isource/bitmaps",
    "-Isource/ai",
    "-Iport/include/xdk",
]


def _find_clang() -> str:
    llvm_bin = Path(r"C:\Program Files\LLVM\bin\clang.exe")
    if llvm_bin.exists():
        return str(llvm_bin)
    return "clang"


def _strip_qualifiers(qtype: str) -> str:
    s = qtype.strip()
    for kw in ("const ", "volatile "):
        s = s.replace(kw, "")
    return " ".join(s.split())


def _parse_array_suffix(qtype: str) -> tuple[str, list[int]]:
    dims: list[int] = []
    t = qtype.strip()
    while True:
        m = re.match(r"^(.*)\[(\d+)\]$", t)
        if not m:
            break
        dims.insert(0, int(m.group(2)))
        t = m.group(1).strip()
    return _strip_qualifiers(t), dims


class AstResolver:
    def __init__(self, ast_root: dict):
        self.typedefs: dict[str, str] = {}
        self.records: dict[str, dict] = {}
        self.record_by_id: dict[str, dict] = {}
        self._collect(ast_root)

    def _collect(self, node: dict) -> None:
        kind = node.get("kind")
        if kind == "TypedefDecl":
            nm = node.get("name")
            qt = (node.get("type") or {}).get("qualType")
            if nm and qt:
                self.typedefs[nm] = qt
        elif kind == "RecordDecl" and node.get("completeDefinition"):
            nid = node.get("id")
            if nid:
                self.record_by_id[nid] = node
            tag_used = node.get("tagUsed", "struct")
            nm = node.get("name")
            if nm:
                self.records[f"{tag_used} {nm}"] = node
        for ch in node.get("inner", ()):
            self._collect(ch)

    def resolve_qualtype(self, qt: str) -> tuple[str, list[int]]:
        dims: list[int] = []
        cur = _strip_qualifiers(qt)
        seen = set()
        for _ in range(16):
            base, d = _parse_array_suffix(cur)
            if d:
                dims = dims + d
                cur = base
            if cur in self.typedefs and cur not in seen:
                seen.add(cur)
                cur = _strip_qualifiers(self.typedefs[cur])
                continue
            break
        return cur, dims

    def align_to(self, off: int, al: int) -> int:
        return (off + al - 1) & ~(al - 1) if al > 1 else off

    def layout_type(self, qt: str) -> tuple[int, int, list[tuple[int, int]]]:
        """Returns (size_bytes, align_bytes, list of (rel_offset, swap_width_2_or_4))."""
        base, dims = self.resolve_qualtype(qt)
        count = 1
        for d in dims:
            count *= d

        # Pointers -> 4 bytes on i686, cleared/relocated separately, do not endian-swap
        if "*" in base or "(" in base:
            elem_sz, elem_al, elem_ops = 4, 4, []
        elif base in ("char", "signed char", "unsigned char", "byte", "boolean"):
            elem_sz, elem_al, elem_ops = 1, 1, []
        elif base in ("short", "signed short", "unsigned short", "word"):
            elem_sz, elem_al, elem_ops = 2, 2, [(0, 2)]
        elif base in ("int", "signed int", "unsigned int", "long", "signed long", "unsigned long", "float"):
            elem_sz, elem_al, elem_ops = 4, 4, [(0, 4)]
        elif base == "double":
            elem_sz, elem_al, elem_ops = 8, 8, [(0, 8)]
        elif base == "struct tag_block":
            # { long count; void *address; void *definition; } -> swap count (4B)
            elem_sz, elem_al, elem_ops = 12, 4, [(0, 4)]
        elif base == "struct tag_reference":
            # { unsigned long group_tag; char *name; long name_length; long index; }
            elem_sz, elem_al, elem_ops = 16, 4, [(0, 4), (8, 4)]
        elif base == "struct tag_data":
            # { long size; unsigned long flags; long file_offset; void *address; void *def; }
            elem_sz, elem_al, elem_ops = 20, 4, [(0, 4), (4, 4), (8, 4)]
        elif base in self.records:
            elem_sz, elem_al, elem_ops = self.layout_record(self.records[base])
        else:
            # Unknown enum or record fallback: treat enum as 4B if needed
            elem_sz, elem_al, elem_ops = 4, 4, [(0, 4)]

        if count == 1:
            return elem_sz, elem_al, elem_ops
        total_ops: list[tuple[int, int]] = []
        if elem_ops:
            for i in range(count):
                base_off = i * elem_sz
                for ro, rw in elem_ops:
                    total_ops.append((base_off + ro, rw))
        return count * elem_sz, elem_al, total_ops

    def layout_record(self, rec: dict) -> tuple[int, int, list[tuple[int, int]]]:
        tag_used = rec.get("tagUsed", "struct")
        if tag_used == "union":
            # Walk union children to compute max size & alignment, using FIRST field for swap ops
            max_sz = 0
            max_al = 1
            first_ops: list[tuple[int, int]] = []
            first_taken = False
            inner = rec.get("inner", ())
            i = 0
            while i < len(inner):
                ch = inner[i]
                ck = ch.get("kind")
                if ck == "RecordDecl" and ch.get("completeDefinition") and not ch.get("name"):
                    # Anonymous inline struct inside union, next IndirectFieldDecl/FieldDecl uses it
                    sz, al, ops = self.layout_record(ch)
                    if sz > max_sz:
                        max_sz = sz
                    if al > max_al:
                        max_al = al
                    if not first_taken:
                        first_ops = ops
                        first_taken = True
                elif ck == "FieldDecl":
                    fqt = (ch.get("type") or {}).get("qualType", "")
                    if "(unnamed" in fqt:
                        i += 1
                        continue
                    sz, al, ops = self.layout_type(fqt)
                    if sz > max_sz:
                        max_sz = sz
                    if al > max_al:
                        max_al = al
                    if not first_taken:
                        first_ops = ops
                        first_taken = True
                i += 1
            return self.align_to(max_sz, max_al), max_al, first_ops

        # Struct layout (i686 MSVC standard packing)
        off = 0
        max_al = 1
        all_ops: list[tuple[int, int]] = []
        anon_map: dict[str, dict] = {}
        inner = rec.get("inner", ())
        for ch in inner:
            ck = ch.get("kind")
            if ck == "RecordDecl" and ch.get("completeDefinition"):
                if not ch.get("name") and ch.get("id"):
                    anon_map[ch["id"]] = ch
                elif ch.get("name"):
                    self.records[f"{ch.get('tagUsed', 'struct')} {ch['name']}"] = ch
            elif ck == "FieldDecl":
                if ch.get("isBitfield"):
                    continue
                fqt = (ch.get("type") or {}).get("qualType", "")
                anon_node = None
                owned_rec = (ch.get("ownedTagDecl") or {})
                if owned_rec.get("id") in anon_map:
                    anon_node = anon_map[owned_rec["id"]]
                elif "(unnamed" in fqt or "(anonymous" in fqt:
                    # Find last unnamed RecordDecl matching before this FieldDecl
                    for rev in inner:
                        if rev is ch:
                            break
                        if rev.get("kind") == "RecordDecl" and rev.get("completeDefinition") and not rev.get("name"):
                            anon_node = rev
                if anon_node is not None:
                    sz, al, ops = self.layout_record(anon_node)
                else:
                    sz, al, ops = self.layout_type(fqt)
                off = self.align_to(off, al)
                for ro, rw in ops:
                    all_ops.append((off + ro, rw))
                off += sz
                if al > max_al:
                    max_al = al
        return self.align_to(off, max_al), max_al, all_ops


def _coalesce_ops(raw_ops: list[tuple[int, int]]) -> list[tuple[int, int, int]]:
    """Coalesce consecutive (off, width) entries of matching width -> [(off, count, width)]."""
    if not raw_ops:
        return []
    raw_ops_sorted = sorted(set(raw_ops))
    out: list[tuple[int, int, int]] = []
    cur_off, cur_w = raw_ops_sorted[0]
    cur_cnt = 1
    for ro, rw in raw_ops_sorted[1:]:
        if rw == cur_w and ro == cur_off + cur_cnt * cur_w and cur_cnt < 65530:
            cur_cnt += 1
        else:
            out.append((cur_off, cur_cnt, cur_w))
            cur_off, cur_w, cur_cnt = ro, rw, 1
    out.append((cur_off, cur_cnt, cur_w))
    return out


def main() -> int:
    clang = _find_clang()
    schemas_seen: dict[tuple[str, int], tuple[str, int, list[tuple[int, int, int]]]] = {}

    def_pat = re.compile(
        r'TAG_SCHEMA_DEFINITION\(\s*([A-Za-z0-9_]+)\s*,\s*([^,]+?)\s*,\s*[A-Za-z0-9_]+\s*\)'
    )
    raw_def_pat = re.compile(
        r'static\s+struct\s+tag_schema_definition\s+const\s+[A-Za-z0-9_]+\s*=\s*\{\s*"([^"]+)"\s*,\s*([^,]+?)\s*,',
        re.MULTILINE,
    )

    for src in SCHEMA_FILES:
        src_rel = str(src.relative_to(ROOT)).replace("\\", "/")
        proc = subprocess.run(
            [clang, *CLANG_BASE_FLAGS, "-fsyntax-only", "-Xclang", "-ast-dump=json", src_rel],
            cwd=str(ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        if proc.returncode != 0 or not proc.stdout.strip().startswith("{"):
            print(f"clang AST dump failed on {src_rel}: rc={proc.returncode}\n{proc.stderr[:600]}", file=sys.stderr)
            return 1
        ast = json.loads(proc.stdout)
        resolver = AstResolver(ast)

        text = src.read_text(encoding="utf-8", errors="replace")
        for m in def_pat.finditer(text):
            sname = m.group(1)
            ctype = " ".join(m.group(2).split())
            sz, _al, ops = resolver.layout_type(ctype)
            cops = _coalesce_ops(ops)
            key = (sname, sz)
            if key not in schemas_seen:
                schemas_seen[key] = (sname, sz, cops)

        # Also handle manual explicit-size control_definition schema
        for m in raw_def_pat.finditer(text):
            sname = m.group(1)
            if sname == "control_definition":
                sz, _al, ops = resolver.layout_type("struct control_definition")
                # control_definition ends at control.reserved88; drop ops >= (sz - 40)
                trunc_sz = sz - 40
                cops = _coalesce_ops([(o, w) for (o, w) in ops if o + w <= trunc_sz])
                key = (sname, trunc_sz)
                if key not in schemas_seen:
                    schemas_seen[key] = (sname, trunc_sz, cops)

    # Emit openforge_blam_endian.inl
    lines = [
        "/* AUTO-GENERATED by tools/openforge_blam_schema.py from Halo Clang AST (i686-pc-windows-msvc) */",
        "#ifndef OPENFORGE_BLAM_ENDIAN_INL",
        "#define OPENFORGE_BLAM_ENDIAN_INL",
        "",
        "struct blam_swap_op",
        "{",
        "\tuint16_t off;",
        "\tuint16_t count;",
        "\tuint8_t width;",
        "};",
        "",
        "struct blam_schema_swap_def",
        "{",
        "\tchar const *schema_name;",
        "\tuint32_t struct_size;",
        "\tuint32_t op_start;",
        "\tuint16_t op_count;",
        "};",
        "",
        "static struct blam_swap_op const s_blam_swap_ops[] = {",
    ]

    op_cursor = 0
    def_entries = []
    for key in sorted(schemas_seen.keys()):
        sname, sz, cops = schemas_seen[key]
        start = op_cursor
        for o, cnt, w in cops:
            lines.append(f"\t{{ {o}u, {cnt}u, {w}u }},")
            op_cursor += 1
        def_entries.append((sname, sz, start, len(cops)))

    lines.append("\t{ 0u, 0u, 0u }")
    lines.append("};")
    lines.append("")
    lines.append("static struct blam_schema_swap_def const s_blam_schema_swap_defs[] = {")
    for sname, sz, start, cnt in def_entries:
        lines.append(f'\t{{ "{sname}", {sz}u, {start}u, {cnt}u }},')
    lines.append("\t{ NULL, 0u, 0u, 0u }")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* OPENFORGE_BLAM_ENDIAN_INL */")
    lines.append("")

    OUT_INL.parent.mkdir(parents=True, exist_ok=True)
    OUT_INL.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated {OUT_INL.relative_to(ROOT)}: {len(def_entries)} schemas, {op_cursor} swap ops")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
