#!/usr/bin/env python3
"""OpenForge Community Asset Pack (.ofpack) CLI Compiler, Map Extractor & Validator.

Supports:
  - `inspect-map`:  Inspect Xbox v5, Custom CE v609, PC v7, or MCC v13 .map files.
  - `compile-map`:  Extract selected or all tags (+ dependency closure), strip shared
                    Stock Xbox dependencies, deduplicate chunks (FNV1a-64 + CRC-32),
                    and compress with Zstd level 19 into a SHA-256 verified `.ofpack`.
  - `pack`:         Build `.ofpack` from a `pack.toml` bundle.
  - `validate`:     Verify `.ofpack` SHA-256 digest and decompress/verify every chunk.
  - `catalog`:      Generate `catalog.json` from `pack.toml` folders or `.ofpack` files.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import tomllib
import zlib
from pathlib import Path

try:
    from compression import zstd as _zstd
except ImportError:
    try:
        import zstandard as _zstandard

        class _ZstdCompat:
            @staticmethod
            def compress(data: bytes, level: int = 19) -> bytes:
                return _zstandard.ZstdCompressor(level=level).compress(data)

            @staticmethod
            def decompress(data: bytes) -> bytes:
                return _zstandard.ZstdDecompressor().decompress(data)

        _zstd = _ZstdCompat()
    except ImportError:
        _zstd = None

OF_PACK_MAGIC = b"OFPK"
OF_PACK_VERSION = 1
OF_PACK_HEADER_BYTES = 96
OF_PACK_CHUNK_DESC_BYTES = 40
OF_PACK_ENTRY_DESC_BYTES = 688
CODEC_RAW = 0
CODEC_ZSTD = 1
CODEC_ZLIB = 2

ENTRY_FLAG_PLACEABLE = 1
ENTRY_FLAG_VALIDATED = 2
ENTRY_FLAG_SHARED_DEP = 4

INDEXABLE_GROUPS = {
    "scen", "vehi", "weap", "eqip", "bipd", "mach", "ctrl", "lifi",
    "sky ", "snd!", "lsnd", "deca", "effe", "actv", "proj", "ligh", "ant!",
}

COMPANION_GROUPS = {
    "vehi", "weap", "actv", "bipd", "scen", "mach", "ctrl", "lifi", "eqip",
}

_GROUP_SUBDIRS = {
    "vehicles", "weapons", "bipeds", "scenery", "actors", "characters",
    "devices", "machines", "controls", "equipment", "ai", "turrets",
    "_shared", "shared", "tags",
}

_GENERIC_FAMILY_SEGMENTS = _GROUP_SUBDIRS | {
    "vehicle", "weapon", "biped", "actor", "character", "projectiles",
    "effects", "models", "animations", "collision", "physics", "shaders",
    "bitmaps", "sounds", "ui", "hud", "objects", "props", "evolved", "cmt",
    "halo", "halo2", "halo3", "halo_reach", "reach", "custom", "h1", "h2",
    "h3", "levels", "globals", "test", "misc", "base", "main", "common",
    "default", "door", "doors", "rock", "rocks", "tree", "trees", "wall",
    "walls", "item", "items", "ammo", "unit", "units", "gun", "guns",
}

_WRECK_MARKERS = (
    "_wreck", "wreckage", "_debris", "debris", "_destroyed", "_husk", "_dead", "_trash"
)

KNOWN_HALO_GROUPS = INDEXABLE_GROUPS | {
    "actr", "antr", "bitm", "boom", "cdmg", "coll", "colo", "cont", "devc",
    "dobc", "elec", "flag", "fog ", "font", "foot", "garb", "glw!", "grhi",
    "hmt ", "hud#", "hudg", "item", "jpt!", "lens", "ligh", "mgs2", "mod2",
    "mode", "mply", "ngpr", "obje", "part", "pctl", "phys", "plac", "pphy",
    "rain", "sbsp", "scex", "schi", "scnr", "senv", "sgla", "shdr", "smet",
    "soso", "sotr", "Soul", "spla", "ssce", "str#", "swat", "tagc", "trak",
    "udlg", "unhi", "unit", "ustr", "vcky", "weap", "wind", "wphi",
}

SKIP_MAP_FILENAMES = {
    "ui.map", "bitmaps.map", "sounds.map", "loc.map", "_openforge_test.map"
}

SKIP_MAP_NAMES = {"ui", "bitmaps", "sounds", "loc", "_openforge_test"}


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def crc32_u32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def compress_chunk(raw: bytes, codec_pref: str = "zstd", level: int = 19):
    if not raw:
        return CODEC_RAW, b""
    lvl = max(1, min(22, int(level)))
    if codec_pref == "zstd" and _zstd is not None:
        try:
            comp = _zstd.compress(raw, level=lvl)
        except TypeError:
            comp = _zstd.compress(raw)
        if len(comp) < len(raw):
            return CODEC_ZSTD, comp
        return CODEC_RAW, raw
    if codec_pref in ("zlib", "zstd"):
        comp = zlib.compress(raw, min(9, max(1, lvl)))
        if len(comp) < len(raw):
            return CODEC_ZLIB, comp
        return CODEC_RAW, raw
    return CODEC_RAW, raw


def decompress_chunk(codec: int, raw_size: int, comp: bytes) -> bytes:
    if raw_size == 0:
        return b""
    if codec == CODEC_RAW:
        return comp
    if codec == CODEC_ZSTD:
        if _zstd is None:
            raise RuntimeError("Python zstd module unavailable")
        return _zstd.decompress(comp)
    if codec == CODEC_ZLIB:
        return zlib.decompress(comp)
    raise ValueError(f"Unknown chunk codec {codec}")


def fourcc_u32(s: str) -> int:
    b = (s + "    ")[:4].encode("ascii", errors="replace")
    return struct.unpack(">I", b)[0]


def u32_to_fourcc(val: int) -> str:
    return struct.pack(">I", val & 0xFFFFFFFF).decode("ascii", errors="replace")


def norm_group(g: str) -> str:
    if g == "mod2":
        return "mode"
    if g == "scex":
        return "schi"
    return g


def pack_fixed_cstr(text: str, size: int) -> bytes:
    b = text.encode("utf-8", errors="ignore")[: size - 1]
    return b + b"\x00" * (size - len(b))


def _inflate_stream_prefix(fp, target_end: int) -> bytes:
    """Decompress only from offset 2048 up to target_end bytes of a zlib Halo map."""
    fp.seek(2048)
    decomp = zlib.decompressobj()
    out = bytearray()
    while len(out) + 2048 < target_end:
        chunk = fp.read(65536)
        if not chunk:
            break
        need = target_end - 2048 - len(out)
        piece = decomp.decompress(chunk, max_length=need)
        out += piece
        if decomp.eof:
            break
    return bytes(out)


class HaloMapReader:
    """Reads Xbox v5, PC Retail v7, Custom Edition v609, and MCC v13 .map files."""

    def __init__(self, map_path: Path):
        self.path = Path(map_path)
        self.file_size = self.path.stat().st_size
        if self.file_size < 2048:
            raise ValueError(f"Map file too small: {self.path}")

        with self.path.open("rb") as fp:
            hdr = fp.read(2048)
            sig, ver, decomp_size, _, tag_off, tag_sz = struct.unpack_from("<IIIIII", hdr, 0)
            if sig != fourcc_u32("head"):
                raise ValueError(f"Invalid map header signature in {self.path}")
            if ver not in (5, 7, 13, 609):
                raise ValueError(f"Unsupported map version {ver} in {self.path}")

            raw_name = hdr[32:64].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            self.map_name = raw_name or self.path.stem
            self.version = ver
            self.decomp_size = decomp_size
            self.tag_off = tag_off
            self.tag_sz = tag_sz
            self.is_compressed = False

            if ver in (5, 609) and tag_off + tag_sz > self.file_size:
                fp.seek(2048)
                peek = fp.read(2)
                if len(peek) == 2 and peek[0] == 0x78:
                    self.is_compressed = True

            if self.is_compressed:
                unpacked = _inflate_stream_prefix(fp, tag_off + tag_sz)
                off_in_unpacked = tag_off - 2048
                if off_in_unpacked < 0 or off_in_unpacked + 40 > len(unpacked):
                    raise ValueError(f"Truncated compressed tag buffer in {self.path}")
                self.tag_buf = unpacked[off_in_unpacked : off_in_unpacked + tag_sz]
            else:
                if tag_off + 40 > self.file_size:
                    raise ValueError(f"Tag data offset out of range in {self.path}")
                fp.seek(tag_off)
                self.tag_buf = fp.read(tag_sz)

        self.tags_va, _, _, self.tag_count = struct.unpack_from("<IIII", self.tag_buf, 0)
        if self.tag_count == 0 or self.tag_count > 65535:
            raise ValueError(f"Invalid tag count {self.tag_count} in {self.path}")

        if ver == 5:
            self.magic_base = 0x803A6000
            if self.tags_va >= 0x24:
                self.magic_base = self.tags_va - 0x24
        else:
            self.magic_base = 0x40440000
            if self.tags_va >= 0x28:
                self.magic_base = self.tags_va - 0x28

        self.table_off = self.tags_va - self.magic_base
        if self.table_off < 0 or self.table_off + self.tag_count * 32 > len(self.tag_buf):
            raise ValueError(f"Tag table bounds invalid in {self.path}")

        self.tags = []
        self.datum_to_idx = {}
        for i in range(self.tag_count):
            eo = self.table_off + i * 32
            grp_u32, p1_u32, p2_u32, datum, name_va, data_va, ext, _ = struct.unpack_from("<IIIIIIII", self.tag_buf, eo)
            grp = u32_to_fourcc(grp_u32)
            name = ""
            if name_va >= self.magic_base:
                noff = name_va - self.magic_base
                if noff < len(self.tag_buf):
                    end = self.tag_buf.find(b"\x00", noff, min(len(self.tag_buf), noff + 256))
                    if end < 0:
                        end = min(len(self.tag_buf), noff + 255)
                    name = self.tag_buf[noff:end].decode("ascii", errors="replace")
            has_model = False
            if grp in {"scen", "vehi", "weap", "eqip", "bipd", "mach", "ctrl", "lifi"} and data_va >= self.magic_base:
                doff = data_va - self.magic_base
                if doff + 0x38 <= len(self.tag_buf):
                    mod_idx = struct.unpack_from("<i", self.tag_buf, doff + 0x34)[0]
                    if mod_idx != -1 and (mod_idx & 0xFFFF) < self.tag_count:
                        has_model = True
            self.tags.append({
                "index": i,
                "group": grp,
                "group_u32": grp_u32,
                "parent1": u32_to_fourcc(p1_u32) if p1_u32 and p1_u32 != 0xFFFFFFFF else "",
                "parent2": u32_to_fourcc(p2_u32) if p2_u32 and p2_u32 != 0xFFFFFFFF else "",
                "datum": datum,
                "name_va": name_va,
                "data_va": data_va,
                "external": ext,
                "tag_path": name,
                "has_model": has_model,
            })
            self.datum_to_idx[datum] = i

        # Compute approximate contiguous tag data ranges sorted by data_va for canonical extraction
        valid_offsets = sorted(
            (t["data_va"] - self.magic_base, t["index"])
            for t in self.tags
            if t["data_va"] >= self.magic_base and (t["data_va"] - self.magic_base) < len(self.tag_buf)
        )
        self.tag_slice_bounds = {}
        for pos, (start_off, tidx) in enumerate(valid_offsets):
            end_off = valid_offsets[pos + 1][0] if pos + 1 < len(valid_offsets) else len(self.tag_buf)
            # Clamp cleanly to <= 512 KB per tag slice
            end_off = min(end_off, start_off + 524288)
            self.tag_slice_bounds[tidx] = (start_off, max(start_off, end_off))

    def format_badge(self) -> str:
        if self.version == 5:
            return "XBOX"
        if self.version == 13:
            return "MCC"
        return "CE"

    def indexable_tags(self) -> list[dict]:
        return [t for t in self.tags if t["group"] in INDEXABLE_GROUPS and t["tag_path"]]

    def find_referenced_tag_indices(self, tag_idx: int) -> list[int]:
        """Scan aligned 16-byte Halo tag_reference descriptors in tag's data slice."""
        bounds = self.tag_slice_bounds.get(tag_idx)
        if not bounds:
            return []
        start_off, end_off = bounds
        if end_off - start_off < 16:
            return []
        refs = []
        seen = set()
        tb = self.tag_buf
        # Halo tag_reference is 16 bytes aligned on 4 bytes: (group_u32, name_va, name_len, datum_u32)
        for off in range(start_off, end_off - 16 + 1, 4):
            grp_u32, _, _, datum = struct.unpack_from("<IIII", tb, off)
            if datum in (0, 0xFFFFFFFF):
                continue
            ref_idx = self.datum_to_idx.get(datum)
            if ref_idx is None or ref_idx == tag_idx or ref_idx in seen:
                continue
            grp_str = u32_to_fourcc(grp_u32)
            if grp_str not in KNOWN_HALO_GROUPS:
                continue
            target = self.tags[ref_idx]
            if norm_group(target["group"]) == norm_group(grp_str) or grp_str in (target["parent1"], target["parent2"]):
                seen.add(ref_idx)
                refs.append(ref_idx)
        return refs

    def find_related_companion_indices(
        self,
        seed_indices: list[int],
        stock_set: set[tuple[str, str]] | None = None,
    ) -> list[int]:
        """Discover cross-group companion tags via transitive refs and asset-family folders."""
        seed_set = set(seed_indices)
        visited: set[int] = set(seed_indices)
        queue: list[int] = list(seed_indices)
        qpos = 0
        direct_hits: list[int] = []

        # Pass 1: Transitive reference closure across all groups (excluding scnr/sbsp)
        while qpos < len(queue) and len(visited) < 2048:
            tidx = queue[qpos]
            qpos += 1
            for dep_idx in self.find_referenced_tag_indices(tidx):
                dep_grp = self.tags[dep_idx]["group"]
                if dep_grp in ("scnr", "sbsp"):
                    continue
                if dep_idx not in visited:
                    visited.add(dep_idx)
                    queue.append(dep_idx)
                    if dep_idx not in seed_set and dep_grp in COMPANION_GROUPS:
                        direct_hits.append(dep_idx)

        companions: list[int] = []
        emitted: set[int] = set(seed_set)
        for tidx in sorted(direct_hits):
            t = self.tags[tidx]
            if self.version != 5 and stock_set and (norm_group(t["group"]), t["tag_path"].lower()) in stock_set:
                continue
            emitted.add(tidx)
            companions.append(tidx)

        # Pass 2: Asset-family folder & _shared/<token> sibling rules
        for sidx in seed_indices:
            sp = self.tags[sidx]["tag_path"].replace("/", "\\").lower().strip("\\")
            if not sp:
                continue
            parts = sp.split("\\")
            seed_leaf = parts[-1]
            seed_is_wreck = any(m in seed_leaf for m in _WRECK_MARKERS)
            dir_parts = parts[:-1]
            stripped_parts = list(dir_parts)
            strips = 0
            while strips < 2 and len(stripped_parts) >= 2 and stripped_parts[-1] in _GROUP_SUBDIRS:
                stripped_parts.pop()
                strips += 1

            is_asset_folder = False
            family_root = ""
            family_token = seed_leaf
            if len(stripped_parts) >= 2:
                last_seg = stripped_parts[-1]
                if last_seg not in _GENERIC_FAMILY_SEGMENTS and (last_seg in seed_leaf or seed_leaf == last_seg):
                    is_asset_folder = True
                    family_root = "\\".join(stripped_parts) + "\\"
                    family_token = last_seg
            if not is_asset_folder and dir_parts:
                family_root = "\\".join(dir_parts) + "\\"

            added_for_seed = 0
            for t in self.tags:
                if added_for_seed >= 32:
                    break
                cidx = t["index"]
                if cidx in emitted or t["group"] not in COMPANION_GROUPS:
                    continue
                nm = t["tag_path"].replace("/", "\\").lower()
                if not nm:
                    continue
                c_parts = nm.split("\\")
                c_leaf = c_parts[-1]
                if not seed_is_wreck and any(m in c_leaf for m in _WRECK_MARKERS):
                    continue

                matched = False
                if is_asset_folder and family_root and nm.startswith(family_root):
                    matched = True
                elif (
                    not is_asset_folder
                    and family_root
                    and nm.startswith(family_root)
                    and len(family_token) >= 4
                    and (c_leaf == family_token or c_leaf.startswith(family_token + "_") or c_leaf.startswith(family_token + "-"))
                ):
                    matched = True
                elif (
                    len(family_token) >= 4
                    and family_token not in _GENERIC_FAMILY_SEGMENTS
                    and family_token in c_parts[:-1]
                    and (
                        c_leaf == family_token
                        or c_leaf.startswith(family_token + "_")
                        or c_leaf.startswith(family_token + "-")
                        or "_shared" in c_parts[:-1]
                    )
                ):
                    matched = True

                if matched:
                    emitted.add(cidx)
                    companions.append(cidx)
                    added_for_seed += 1

        return companions

    def canonical_tag_payload(self, tag_idx: int) -> bytes:
        """Build normalized content-addressable tag bytes (zeroing runtime virtual pointers)."""
        t = self.tags[tag_idx]
        hdr = fourcc_u32(t["group"]).to_bytes(4, "little") + t["tag_path"].lower().encode("utf-8") + b"\x00"
        bounds = self.tag_slice_bounds.get(tag_idx)
        if not bounds:
            return hdr
        start_off, end_off = bounds
        slice_bytes = bytearray(self.tag_buf[start_off:end_off])
        # Zero map-specific VA words inside tag_block pointers / string VAs so identical tags dedup cross-map
        for off in range(0, len(slice_bytes) - 3, 4):
            w = struct.unpack_from("<I", slice_bytes, off)[0]
            if self.magic_base <= w < self.magic_base + len(self.tag_buf):
                struct.pack_into("<I", slice_bytes, off, 0)
        return hdr + bytes(slice_bytes)


def scan_stock_xbox_dir(stock_dir: Path | None) -> set[tuple[str, str]]:
    """Build normalized (norm_group, tag_path_lower) set from Stock Xbox .map files."""
    stock_set: set[tuple[str, str]] = set()
    if not stock_dir or not stock_dir.is_dir():
        return stock_set
    for mf in sorted(stock_dir.glob("*.map")):
        if mf.name.lower() in SKIP_MAP_FILENAMES:
            continue
        try:
            reader = HaloMapReader(mf)
        except Exception:
            continue
        if reader.version != 5 or reader.map_name.lower() in SKIP_MAP_NAMES:
            continue
        for t in reader.tags:
            if t["tag_path"]:
                stock_set.add((norm_group(t["group"]), t["tag_path"].lower()))
    return stock_set


def _write_ofpack_archive(
    out_path: Path,
    meta: dict,
    items: list[dict],
    codec_pref: str = "zstd",
    level: int = 19,
) -> dict:
    """Write content-addressed .ofpack from resolved item dicts {group, flags, tag_path, display_name, source_map, source_tag_path, raw_bytes, ...}."""
    def _clean_line_val(v: object) -> str:
        return str(v).replace("\r", " ").replace("\n", " ").strip()

    pid = _clean_line_val(meta.get("id", out_path.stem))
    name = _clean_line_val(meta.get("name", pid))
    version = _clean_line_val(meta.get("version", "1.0.0"))
    author = _clean_line_val(meta.get("author", "OpenForge Community"))
    license_str = _clean_line_val(meta.get("license", "MIT"))
    category = _clean_line_val(meta.get("category", "Scenery"))
    desc = _clean_line_val(meta.get("description", ""))

    manifest_bytes = (
        f"id={pid}\nname={name}\nversion={version}\nauthor={author}\n"
        f"license={license_str}\ncategory={category}\ndescription={desc}\n"
    ).encode("utf-8")

    raw_chunks = []
    chunk_key_to_idx = {}
    entries_desc = []
    total_raw = 0
    total_stored = 0
    internal_dedup_hits = 0

    for item in items:
        raw = item["raw_bytes"]
        key = (len(raw), fnv1a_64(raw), crc32_u32(raw))
        total_raw += len(raw)
        if key in chunk_key_to_idx:
            chk_idx = chunk_key_to_idx[key]
            internal_dedup_hits += 1
        else:
            codec, comp = compress_chunk(raw, codec_pref, level=level)
            chk_idx = len(raw_chunks)
            chunk_key_to_idx[key] = chk_idx
            total_stored += len(comp)
            raw_chunks.append((key[1], key[2], len(raw), len(comp), codec, comp))

        ed = bytearray(OF_PACK_ENTRY_DESC_BYTES)
        struct.pack_into("<II", ed, 0x00, fourcc_u32(item.get("group", "scen")), int(item.get("flags", 3)))
        ed[0x08:0x108] = pack_fixed_cstr(item["tag_path"], 256)
        ed[0x108:0x148] = pack_fixed_cstr(item.get("display_name", item["tag_path"]), 64)
        ed[0x148:0x188] = pack_fixed_cstr(item.get("source_map", ""), 64)
        ed[0x188:0x288] = pack_fixed_cstr(item.get("source_tag_path", ""), 256)
        struct.pack_into(
            "<IfHHfff",
            ed,
            0x288,
            chk_idx,
            float(item.get("scale", 1.0)),
            int(item.get("color_perm", 0)),
            int(item.get("physics_mode", 0)),
            float(item.get("health_mult", 1.0)),
            float(item.get("shield_mult", 1.0)),
            float(item.get("speed_mult", 1.0)),
        )
        entries_desc.append(bytes(ed))

    man_pad = (4 - (len(manifest_bytes) % 4)) % 4
    chk_off = OF_PACK_HEADER_BYTES + len(manifest_bytes) + man_pad
    ent_off = chk_off + len(raw_chunks) * OF_PACK_CHUNK_DESC_BYTES
    blob_off = ent_off + len(entries_desc) * OF_PACK_ENTRY_DESC_BYTES

    body = bytearray()
    body += manifest_bytes + (b"\x00" * man_pad)

    cur_off = blob_off
    blobs = bytearray()
    for fnv, crc, rsz, csz, codec, comp in raw_chunks:
        body += struct.pack("<QIIIIQQ", fnv, crc, rsz, csz, codec, cur_off, 0)
        blobs += comp
        cur_off += csz

    for ed in entries_desc:
        body += ed
    body += blobs

    sha256_bytes = hashlib.sha256(body).digest()
    hdr = bytearray(OF_PACK_HEADER_BYTES)
    struct.pack_into(
        "<4sIIIIIIII",
        hdr,
        0,
        OF_PACK_MAGIC,
        OF_PACK_VERSION,
        0,
        OF_PACK_HEADER_BYTES,
        len(manifest_bytes),
        chk_off,
        len(raw_chunks),
        ent_off,
        len(entries_desc),
    )
    struct.pack_into("<QQ", hdr, 36, total_raw, total_stored)
    hdr[64:96] = sha256_bytes

    out_path.parent.mkdir(parents=True, exist_ok=True)
    full = bytes(hdr) + bytes(body)
    out_path.write_bytes(full)
    return {
        "id": pid,
        "name": name,
        "version": version,
        "author": author,
        "license": license_str,
        "category": category,
        "file": out_path.name,
        "sha256": sha256_bytes.hex(),
        "size_bytes": len(full),
        "entry_count": len(entries_desc),
        "chunk_count": len(raw_chunks),
        "total_raw_bytes": total_raw,
        "total_stored_bytes": total_stored,
        "internal_dedup_hits": internal_dedup_hits,
    }


def compile_map_to_ofpack(
    map_path: Path,
    out_path: Path,
    selected_tags: list[tuple[str, str]] | None = None,
    include_all: bool = False,
    stock_maps_dir: Path | None = None,
    meta: dict | None = None,
    codec_pref: str = "zstd",
    level: int = 19,
    progress_cb=None,
    expand_related_tags: bool = True,
) -> dict:
    """Compile tags + dependency closure from a .map directly into a Zstd-19 .ofpack."""
    reader = HaloMapReader(map_path)
    stock_set = scan_stock_xbox_dir(stock_maps_dir)

    root_indices = []
    if selected_tags:
        want = {(norm_group(g), p.lower()) for g, p in selected_tags}
        for t in reader.tags:
            if (norm_group(t["group"]), t["tag_path"].lower()) in want:
                root_indices.append(t["index"])
    elif include_all:
        root_indices = [t["index"] for t in reader.indexable_tags()]
    else:
        # Default: first up to 16 object tags
        root_indices = [t["index"] for t in reader.indexable_tags()[:16]]

    if not root_indices:
        raise ValueError(f"No matching tags found to compile in {map_path}")

    companion_indices: list[int] = []
    if expand_related_tags and not include_all:
        companion_indices = reader.find_related_companion_indices(root_indices, stock_set=stock_set)
        root_indices = root_indices + companion_indices

    # Dependency closure BFS
    visited: dict[int, int] = {}
    queue: list[tuple[int, int]] = []
    for ridx in root_indices:
        if ridx not in visited:
            visited[ridx] = 0
            queue.append((ridx, 0))

    items = []
    stock_stripped = 0
    stock_stripped_bytes = 0
    pid_clean = (meta or {}).get("id") or f"{reader.map_name}_pack"
    used_root_paths = set()
    qpos = 0
    while qpos < len(queue):
        tidx, depth = queue[qpos]
        qpos += 1
        t = reader.tags[tidx]
        if progress_cb and (qpos % 10 == 0):
            progress_cb(f"Walking dependencies ({qpos}/{len(queue)}): {t['tag_path']}")

        if depth > 0 and (norm_group(t["group"]), t["tag_path"].lower()) in stock_set:
            stock_stripped += 1
            stock_stripped_bytes += len(reader.canonical_tag_payload(tidx))
            continue

        raw_bytes = reader.canonical_tag_payload(tidx)
        norm_path = t["tag_path"].replace("/", "\\")
        leaf = norm_path.rsplit("\\", 1)[-1]
        is_root = depth == 0
        if is_root:
            ng = norm_group(t["group"])
            out_tag_path = f"openforge\\packs\\{pid_clean}\\{leaf}"
            suffix_n = 2
            while (ng, out_tag_path.lower()) in used_root_paths:
                out_tag_path = f"openforge\\packs\\{pid_clean}\\{leaf}_{suffix_n}"
                suffix_n += 1
            used_root_paths.add((ng, out_tag_path.lower()))
        else:
            out_tag_path = norm_path
        items.append({
            "group": t["group"],
            "flags": (ENTRY_FLAG_PLACEABLE | ENTRY_FLAG_VALIDATED) if is_root else ENTRY_FLAG_SHARED_DEP,
            "tag_path": out_tag_path,
            "display_name": leaf[:63],
            "source_map": reader.map_name[:63],
            "source_tag_path": t["tag_path"] if is_root else "",
            "raw_bytes": raw_bytes,
        })

        for dep_idx in reader.find_referenced_tag_indices(tidx):
            if dep_idx not in visited:
                visited[dep_idx] = depth + 1
                queue.append((dep_idx, depth + 1))

    if not items:
        raise ValueError("All selected items were stripped or empty.")

    pack_meta = {
        "id": (meta or {}).get("id") or f"{reader.map_name}_pack",
        "name": (meta or {}).get("name") or f"{reader.map_name} Asset Pack",
        "version": (meta or {}).get("version") or "1.0.0",
        "author": (meta or {}).get("author") or "OpenForge Creator",
        "license": (meta or {}).get("license") or "MIT",
        "category": (meta or {}).get("category") or "Map Pack",
        "description": (meta or {}).get("description") or f"Compiled from {map_path.name} ({reader.format_badge()})",
    }

    if progress_cb:
        progress_cb(f"Compressing {len(items)} items with {codec_pref} level {level}...")
    res = _write_ofpack_archive(out_path, pack_meta, items, codec_pref=codec_pref, level=level)
    res["root_count"] = len(root_indices)
    res["companion_count"] = len(companion_indices)
    res["stock_stripped_count"] = stock_stripped
    res["stock_stripped_bytes"] = stock_stripped_bytes
    res["source_format"] = reader.format_badge()
    return res


def build_ofpack(pack_toml: Path, out_path: Path, codec_pref: str = "zstd", level: int = 19) -> dict:
    cfg = tomllib.loads(pack_toml.read_text(encoding="utf-8"))
    pack_dir = pack_toml.parent.resolve()
    items = []
    for item in cfg.get("entry", []):
        pfile = item.get("payload_file")
        if pfile:
            resolved = (pack_dir / pfile).resolve()
            if not resolved.is_relative_to(pack_dir):
                raise ValueError(f"Unsafe payload_file path escaping pack dir: {pfile}")
            raw = resolved.read_bytes()
        else:
            raw = f"{item.get('group', 'scen')}|{item.get('tag_path', '')}".encode("utf-8")
        items.append({
            "group": item.get("group", "scen"),
            "flags": 3,
            "tag_path": item["tag_path"],
            "display_name": item.get("display_name", item["tag_path"]),
            "source_map": item.get("source_map", ""),
            "source_tag_path": item.get("source_tag_path", ""),
            "scale": float(item.get("scale", 1.0)),
            "color_perm": int(item.get("color_perm", 0)),
            "physics_mode": int(item.get("physics_mode", 0)),
            "health_mult": float(item.get("health_mult", 1.0)),
            "shield_mult": float(item.get("shield_mult", 1.0)),
            "speed_mult": float(item.get("speed_mult", 1.0)),
            "raw_bytes": raw,
        })
    meta = {
        "id": cfg.get("id", pack_dir.name),
        "name": cfg.get("name", cfg.get("id", pack_dir.name)),
        "version": cfg.get("version", "1.0.0"),
        "author": cfg.get("author", "OpenForge Community"),
        "license": cfg.get("license", "MIT"),
        "category": cfg.get("category", "Scenery"),
        "description": cfg.get("description", ""),
    }
    return _write_ofpack_archive(out_path, meta, items, codec_pref=codec_pref, level=level)


def compile_tags_dir_to_ofpack(
    tags_dir: Path,
    out_path: Path,
    meta: dict | None = None,
    codec_pref: str = "zstd",
    level: int = 19,
) -> dict:
    ext_to_group = {
        ".scenery": "scen",
        ".vehicle": "vehi",
        ".weapon": "weap",
        ".equipment": "eqip",
        ".biped": "bipd",
        ".device_machine": "mach",
        ".device_control": "ctrl",
        ".device_light_fixture": "lifi",
        ".effect": "effe",
        ".decal": "deca",
        ".actor_variant": "actv",
        ".sound_scenery": "ssce",
        ".projectile": "proj",
        ".gbxmodel": "mod2",
        ".model": "mode",
        ".model_collision_geometry": "coll",
        ".physics": "phys",
        ".model_animations": "antr",
        ".bitmap": "bitm",
        ".sound": "snd!",
        ".sound_looping": "lsnd",
        ".damage_effect": "jpt!",
        ".shader_environment": "senv",
        ".shader_model": "soso",
        ".shader_transparent_chicago": "schi",
        ".shader_transparent_chicago_extended": "scex",
        ".shader_transparent_glass": "sgla",
        ".shader_transparent_meter": "smet",
        ".shader_transparent_generic": "sotr",
        ".shader_transparent_plasma": "spla",
        ".shader_transparent_water": "swat",
        ".light": "ligh",
        ".lens_flare": "lens",
        ".particle": "part",
        ".particle_system": "pctl",
        ".contrail": "cont",
        ".actor": "actr",
        ".item_collection": "itmc",
        ".sky": "sky ",
    }
    root = tags_dir.resolve()
    items = []
    for fp in sorted(root.rglob("*")):
        if not fp.is_file():
            continue
        grp = ext_to_group.get(fp.suffix.lower())
        if not grp:
            continue
        raw = fp.read_bytes()
        if len(raw) < 64 or raw[60:64] != b"blam":
            continue
        rel = fp.relative_to(root).with_suffix("")
        tag_path = "\\".join(rel.parts).lower()
        leaf = rel.name
        placeable = grp in INDEXABLE_GROUPS
        items.append({
            "group": grp,
            "flags": (ENTRY_FLAG_PLACEABLE | ENTRY_FLAG_VALIDATED) if placeable else ENTRY_FLAG_SHARED_DEP,
            "tag_path": tag_path,
            "display_name": leaf[:63],
            "source_map": "blam",
            "source_tag_path": tag_path,
            "raw_bytes": raw,
        })
    if not items:
        raise ValueError(f"No valid loose 'blam' tags found under {tags_dir}")
    pack_meta = {
        "id": (meta or {}).get("id") or root.name,
        "name": (meta or {}).get("name") or f"{root.name} Blam Tag Pack",
        "version": (meta or {}).get("version") or "1.0.0",
        "author": (meta or {}).get("author") or "OpenForge Creator",
        "license": (meta or {}).get("license") or "MIT",
        "category": (meta or {}).get("category") or "Blam Tags",
        "description": (meta or {}).get("description") or f"Compiled from loose blam tags in {root.name}",
    }
    res = _write_ofpack_archive(out_path, pack_meta, items, codec_pref=codec_pref, level=level)
    return res


def validate_ofpack(path: Path) -> dict:
    data = path.read_bytes()
    file_len = len(data)
    if file_len < OF_PACK_HEADER_BYTES or data[:4] != OF_PACK_MAGIC:
        raise ValueError(f"Invalid OFPK magic in {path}")
    ver, _, man_off, man_sz, chk_off, chk_cnt, ent_off, ent_cnt = struct.unpack_from("<IIIIIIII", data, 4)
    if ver != OF_PACK_VERSION:
        raise ValueError(f"Unsupported version {ver}")
    if man_off < OF_PACK_HEADER_BYTES or man_off + man_sz > file_len:
        raise ValueError(f"Manifest bounds invalid in {path}")
    if chk_off < OF_PACK_HEADER_BYTES or chk_off + chk_cnt * OF_PACK_CHUNK_DESC_BYTES > file_len:
        raise ValueError(f"Chunk table bounds invalid in {path}")
    if ent_off < OF_PACK_HEADER_BYTES or ent_off + ent_cnt * OF_PACK_ENTRY_DESC_BYTES > file_len:
        raise ValueError(f"Entry table bounds invalid in {path}")
    actual_sha = hashlib.sha256(data[OF_PACK_HEADER_BYTES:]).digest()
    if actual_sha != data[64:96]:
        raise ValueError(f"SHA-256 mismatch in {path}")
    total_raw, total_stored = struct.unpack_from("<QQ", data, 36)

    manifest = {}
    for line in data[man_off : man_off + man_sz].decode("utf-8", errors="replace").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            manifest[k] = v

    for i in range(chk_cnt):
        fnv, crc, rsz, csz, codec, doff, _ = struct.unpack_from("<QIIIIQQ", data, chk_off + i * OF_PACK_CHUNK_DESC_BYTES)
        if doff < OF_PACK_HEADER_BYTES or doff + csz > file_len:
            raise ValueError(f"Chunk #{i} data bounds out of range in {path}")
        raw = decompress_chunk(codec, rsz, data[doff : doff + csz])
        if len(raw) != rsz or fnv1a_64(raw) != fnv or crc32_u32(raw) != crc:
            raise ValueError(f"Chunk #{i} integrity mismatch in {path}")

    for i in range(ent_cnt):
        chk_idx = struct.unpack_from("<I", data, ent_off + i * OF_PACK_ENTRY_DESC_BYTES + 0x288)[0]
        if chk_idx >= chk_cnt:
            raise ValueError(f"Entry #{i} references out-of-range chunk {chk_idx} >= {chk_cnt} in {path}")

    return {
        "manifest": manifest,
        "chunks": chk_cnt,
        "entries": ent_cnt,
        "sha256": actual_sha.hex(),
        "size_bytes": len(data),
        "total_raw_bytes": total_raw,
        "total_stored_bytes": total_stored,
    }


def generate_catalog_from_ofpacks(ofpacks_dir: Path, out_catalog_json: Path) -> dict:
    catalog = {"schema": 1, "packs": []}
    for fp in sorted(ofpacks_dir.glob("*.ofpack")):
        info = validate_ofpack(fp)
        m = info["manifest"]
        catalog["packs"].append({
            "id": m.get("id", fp.stem),
            "name": m.get("name", fp.stem),
            "version": m.get("version", "1.0.0"),
            "author": m.get("author", "OpenForge Community"),
            "license": m.get("license", "MIT"),
            "category": m.get("category", "Custom"),
            "file": fp.name,
            "sha256": info["sha256"],
            "size_bytes": info["size_bytes"],
            "entry_count": info["entries"],
            "chunk_count": info["chunks"],
            "total_raw_bytes": info["total_raw_bytes"],
            "total_stored_bytes": info["total_stored_bytes"],
        })
    out_catalog_json.parent.mkdir(parents=True, exist_ok=True)
    out_catalog_json.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")
    return catalog


def inspect_ofproj_file(proj_path: Path, packs_dir: Path | None = None) -> dict:
    """Parse an OpenForge .ofproj file and summarize objects, events, lights, variants, tags & GC ops."""
    if not proj_path.is_file():
        raise FileNotFoundError(f"Missing .ofproj file: {proj_path}")
    raw = proj_path.read_text(encoding="utf-8", errors="replace")
    summary: dict = {
        "file": str(proj_path),
        "base_map": "",
        "output_map": "",
        "autosave_meta": None,
        "placed_objects": 0,
        "default_edits": 0,
        "locked_objects": 0,
        "events": 0,
        "lights": 0,
        "variants": 0,
        "ai_spawns": 0,
        "ai_actors": 0,
        "day_night_cycle": False,
        "day_night_period_sec": 0.0,
        "tag_gc_ops": 0,
        "tag_protects": 0,
        "bookmarks": 0,
        "pack_refs": [],
        "missing_refs": [],
    }
    pack_refs: set[str] = set()
    for line in raw.splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        if s.startswith("AUTOSAVE_META|"):
            parts = s.split("|")
            if len(parts) >= 6:
                try:
                    summary["autosave_meta"] = {
                        "timestamp_utc": int(parts[1]),
                        "object_count": int(parts[2]),
                        "event_count": int(parts[3]),
                        "injected_tag_count": int(parts[4]),
                        "map_name": parts[5],
                    }
                except ValueError:
                    pass
        elif s.startswith("BASE_MAP|") or s.startswith("BASE_MAP="):
            summary["base_map"] = s[9:].strip()
        elif s.startswith("base="):
            summary["base_map"] = s[5:].strip()
        elif s.startswith("OUTPUT_MAP|") or s.startswith("OUTPUT_MAP="):
            summary["output_map"] = s[11:].strip()
        elif s.startswith("map="):
            summary["output_map"] = s[4:].strip()
        elif s.startswith("OBJECT|"):
            summary["placed_objects"] += 1
        elif s.startswith("DEFAULT_EDIT|"):
            summary["default_edits"] += 1
        elif s.startswith("OBJECT_LOCKED|"):
            summary["locked_objects"] += 1
        elif s.startswith("EVENT|") or s.startswith("OF_EVENT|") or s.startswith("MISSION_EVENT|"):
            summary["events"] += 1
        elif s.startswith("BAKE_LIGHT|") or s.startswith("LIGHT|"):
            summary["lights"] += 1
        elif s.startswith("VARIANT|"):
            summary["variants"] += 1
        elif s.startswith("AI_SPAWN|"):
            summary["ai_spawns"] += 1
        elif s.startswith("AI_ACTOR|"):
            summary["ai_actors"] += 1
        elif s.startswith("ENV_DAYNIGHT|"):
            parts = s.split("|")
            if len(parts) >= 5:
                try:
                    summary["day_night_cycle"] = int(parts[1]) != 0
                    summary["day_night_period_sec"] = float(parts[4])
                except ValueError:
                    pass
        elif (
            s.startswith("TAG_GC|")
            or s.startswith("TAG_OP|")
            or s.startswith("TAG_DELETE|")
            or s.startswith("TAG_SWAP|")
            or s.startswith("TAG_REASSIGN_START|")
        ):
            summary["tag_gc_ops"] += 1
        elif s.startswith("TAG_PROTECT|"):
            summary["tag_protects"] += 1
        elif s.startswith("CAM_BOOKMARK|"):
            summary["bookmarks"] += 1
        elif s.startswith("PACK_REF|") or s.startswith("OFPACK|"):
            ref = s.split("|", 1)[1].strip()
            if ref:
                pack_refs.add(ref)

    summary["pack_refs"] = sorted(pack_refs)
    if packs_dir is not None and pack_refs:
        for ref in summary["pack_refs"]:
            if not (packs_dir / ref).is_file() and not Path(ref).is_file():
                summary["missing_refs"].append(ref)
    return summary


def validate_map_self_contained(map_path: Path) -> dict:
    """Validate a Halo 1 .map file (Xbox v5, CE v609, PC v7, MCC v13) for vanilla OpenCE self-containment."""
    checks: list[dict] = []
    if not map_path.is_file():
        raise FileNotFoundError(f"Missing .map file: {map_path}")

    file_size = map_path.stat().st_size
    if file_size < 0x800:
        return {
            "file": str(map_path),
            "valid": False,
            "file_size": file_size,
            "checks": [{"status": "FAIL", "label": "HEADER", "detail": f"File too small ({file_size} bytes < 2048)"}],
            "largest_tags": [],
        }

    with map_path.open("rb") as fp:
        hdr = fp.read(0x800)

    head_magic = hdr[0x00:0x04]
    ver = struct.unpack_from("<I", hdr, 0x04)[0]
    hdr_size = struct.unpack_from("<I", hdr, 0x08)[0]
    tag_off = struct.unpack_from("<I", hdr, 0x10)[0]
    tag_sz = struct.unpack_from("<I", hdr, 0x14)[0]
    raw_name = hdr[0x20:0x40]
    map_name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="replace")
    hdr_crc = struct.unpack_from("<I", hdr, 0x64)[0]
    flg1 = struct.unpack_from("<I", hdr, 0x1FC)[0]
    foot_magic = hdr[0x7FC:0x800]

    def add_check(status: str, label: str, detail: str) -> None:
        checks.append({"status": status, "label": label, "detail": detail})

    if head_magic != b"daeh" or foot_magic != b"toof":
        add_check("FAIL", "MAGIC", f"Invalid header/footer magic ({head_magic!r}/{foot_magic!r})")
    else:
        add_check("PASS", "MAGIC", f"Valid daeh/toof header (v{ver}, '{map_name}')")

    if ver not in (5, 7, 13, 609):
        add_check("WARN", "VERSION", f"Unexpected cache version {ver}")

    if flg1 != 0:
        add_check("FAIL", "FLG1 TRAILER", f"Non-zero FLG1 trailer (0x{flg1:08X}) — not vanilla OpenCE clean")
    else:
        add_check("PASS", "FLG1 TRAILER", "Zero FLG1 trailer (vanilla OpenCE compatible)")

    if hdr_size != file_size:
        add_check("WARN", "FILE SIZE", f"Header size {hdr_size} != disk size {file_size}")
    else:
        add_check("PASS", "FILE SIZE", f"Exact match ({file_size} bytes)")

    tag_budget_limit = 64 * 1024 * 1024 if ver == 13 else 23 * 1024 * 1024
    largest_tags: list[dict] = []
    ext_count = 0
    tag_count = 0
    max_bsp = 0

    try:
        r = HaloMapReader(map_path)
        tag_count = r.tag_count
        ext_count = sum(1 for t in r.tags if t["external"] != 0)
        if ext_count > 0 and ver == 609:
            add_check("WARN", "EXTERNAL REFS", f"{ext_count} tag(s) flagged external (resource map dependent)")
        else:
            add_check("PASS", "EXTERNAL REFS", f"{ext_count} external-flagged tags")

        if not r.is_compressed and (tag_off + tag_sz > file_size or tag_sz > len(r.tag_buf)):
            add_check("FAIL", "TAG TABLE", "Tag table exceeds file bounds")
        else:
            add_check("PASS", "TAG TABLE", f"{tag_count} tags, {tag_sz} B tag data")

        # Compute largest BSP size from scnr block (+0x5A4 count, +0x5A8 VA, 32-byte entries, size at +4)
        scnr_tag = next((t for t in r.tags if t["group"] == "scnr" and t["data_va"] >= r.magic_base), None)
        if scnr_tag is not None:
            sf = scnr_tag["data_va"] - r.magic_base
            if sf + 0x5AC <= len(r.tag_buf):
                bsp_cnt, bsp_va = struct.unpack_from("<II", r.tag_buf, sf + 0x5A4)
                if 0 < bsp_cnt <= 32 and bsp_va >= r.magic_base:
                    bf = bsp_va - r.magic_base
                    for bi in range(bsp_cnt):
                        eo = bf + bi * 32
                        if eo + 8 <= len(r.tag_buf):
                            bsp_sz = struct.unpack_from("<I", r.tag_buf, eo + 4)[0]
                            if bsp_sz > max_bsp:
                                max_bsp = bsp_sz

        sized = []
        for t in r.tags:
            bounds = r.tag_slice_bounds.get(t["index"])
            sz = (bounds[1] - bounds[0]) if bounds else 0
            sized.append((sz, t["group"], t["tag_path"], t["external"]))
        sized.sort(reverse=True)
        for sz, grp, path, ext in sized[:10]:
            largest_tags.append({"group": grp, "tag_path": path, "bytes": sz, "external": ext})

        total_used = tag_sz + max_bsp
        if total_used > tag_budget_limit:
            add_check("FAIL", "CACHE BUDGET", f"{total_used / (1024 * 1024):.2f} MB > {tag_budget_limit / (1024 * 1024):.1f} MB limit")
        elif total_used > tag_budget_limit * 0.85:
            add_check("WARN", "CACHE BUDGET", f"{total_used / (1024 * 1024):.2f} / {tag_budget_limit / (1024 * 1024):.1f} MB (>85%)")
        else:
            add_check("PASS", "CACHE BUDGET", f"{total_used / (1024 * 1024):.2f} / {tag_budget_limit / (1024 * 1024):.1f} MB")
    except Exception as exc:
        add_check("FAIL", "TAG PARSE", str(exc))

    # Optional quick CRC check on uncompressed CE v609 maps <= 128 MB
    if ver == 609 and file_size <= 128 * 1024 * 1024 and hdr_crc != 0 and tag_off < file_size and tag_off + tag_sz <= file_size:
        with map_path.open("rb") as fp:
            fp.seek(tag_off)
            calc_crc = zlib.crc32(fp.read(tag_sz)) & 0xFFFFFFFF
        if calc_crc == hdr_crc:
            add_check("PASS", "CRC32", f"0x{hdr_crc:08X} (tag data CRC match)")
        else:
            add_check("WARN", "CRC32", f"header=0x{hdr_crc:08X} tag_data_crc=0x{calc_crc:08X}")

    valid = all(c["status"] != "FAIL" for c in checks)
    return {
        "file": str(map_path),
        "map_name": map_name,
        "version": ver,
        "file_size": file_size,
        "tag_count": tag_count,
        "external_tag_count": ext_count,
        "largest_bsp_bytes": max_bsp,
        "flg1_trailer": flg1,
        "valid": valid,
        "checks": checks,
        "largest_tags": largest_tags,
    }


def main() -> None:
    ap = argparse.ArgumentParser(description="OpenForge .ofpack Asset Pack Compiler, Map Extractor & Validator")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_insp = sub.add_parser("inspect-map", help="Inspect tags inside an Xbox, CE, PC, or MCC .map file")
    p_insp.add_argument("map_file", type=Path)
    p_insp.add_argument("--json", action="store_true")

    p_iproj = sub.add_parser("inspect-project", help="Inspect an OpenForge .ofproj project or autosave snapshot")
    p_iproj.add_argument("proj_file", type=Path)
    p_iproj.add_argument("--packs-dir", type=Path, default=None)
    p_iproj.add_argument("--json", action="store_true")

    p_vmap = sub.add_parser("validate-map", help="Validate a .map for vanilla OpenCE self-containment & budget")
    p_vmap.add_argument("map_file", type=Path)
    p_vmap.add_argument("--json", action="store_true")

    p_comp = sub.add_parser("compile-map", help="Compile selected/all tags from a .map into Zstd-19 .ofpack")
    p_comp.add_argument("map_file", type=Path)
    p_comp.add_argument("out_ofpack", type=Path)
    p_comp.add_argument("--id", default="")
    p_comp.add_argument("--name", default="")
    p_comp.add_argument("--version", default="1.0.0")
    p_comp.add_argument("--author", default="OpenForge Creator")
    p_comp.add_argument("--category", default="Map Pack")
    p_comp.add_argument("--description", default="")
    p_comp.add_argument("--tags", nargs="*", default=[], help="Tags as group:tag_path (e.g. scen:levels\\rock)")
    p_comp.add_argument("--all", action="store_true", help="Compile all indexable tags in map")
    p_comp.add_argument("--no-companions", action="store_true", help="Disable automatic cross-group companion tag discovery")
    p_comp.add_argument("--stock-maps-dir", type=Path, default=None, help="Stock Xbox maps/ directory to strip shared deps")
    p_comp.add_argument("--codec", choices=["zstd", "zlib", "raw"], default="zstd")
    p_comp.add_argument("--level", type=int, default=19)

    p_pack = sub.add_parser("pack", help="Build .ofpack from pack.toml")
    p_pack.add_argument("pack_toml", type=Path)
    p_pack.add_argument("out_ofpack", type=Path)
    p_pack.add_argument("--codec", choices=["zstd", "zlib", "raw"], default="zstd")
    p_pack.add_argument("--level", type=int, default=19)

    p_ctags = sub.add_parser("compile-tags", help="Compile loose HEK 'blam' tags/ directory into Zstd-19 .ofpack")
    p_ctags.add_argument("tags_dir", type=Path)
    p_ctags.add_argument("out_ofpack", type=Path)
    p_ctags.add_argument("--id", default="")
    p_ctags.add_argument("--name", default="")
    p_ctags.add_argument("--version", default="1.0.0")
    p_ctags.add_argument("--author", default="OpenForge Creator")
    p_ctags.add_argument("--codec", choices=["zstd", "zlib", "raw"], default="zstd")
    p_ctags.add_argument("--level", type=int, default=19)

    p_val = sub.add_parser("validate", help="Validate .ofpack SHA-256 and chunks")
    p_val.add_argument("ofpack", type=Path)

    p_cat = sub.add_parser("catalog", help="Build catalog.json from pack.toml dirs or existing .ofpack files")
    p_cat.add_argument("packs_root", type=Path)
    p_cat.add_argument("out_dir", type=Path, nargs="?", default=None)
    p_cat.add_argument("--catalog-json", type=Path, required=True)
    p_cat.add_argument("--scan-ofpacks", action="store_true")

    args = ap.parse_args()
    if args.cmd == "inspect-map":
        r = HaloMapReader(args.map_file)
        idx = r.indexable_tags()
        if args.json:
            print(json.dumps({
                "map_name": r.map_name,
                "version": r.version,
                "format": r.format_badge(),
                "is_compressed": r.is_compressed,
                "total_tags": r.tag_count,
                "indexable_count": len(idx),
                "tags": idx,
            }, indent=2))
        else:
            print(f"Map: {r.map_name} [{r.format_badge()} v{r.version}] compressed={r.is_compressed} "
                  f"total_tags={r.tag_count} indexable={len(idx)}")
            for t in idx[:40]:
                print(f"  [{t['group']}] {t['tag_path']}")
            if len(idx) > 40:
                print(f"  ... ({len(idx) - 40} more)")
    elif args.cmd == "inspect-project":
        res = inspect_ofproj_file(args.proj_file, packs_dir=args.packs_dir)
        if args.json:
            print(json.dumps(res, indent=2))
        else:
            print(f"Project: {res['file']}")
            print(f"  base={res['base_map'] or '(none)'} output={res['output_map'] or '(none)'}")
            print(f"  objects={res['placed_objects']} locked={res['locked_objects']} events={res['events']} "
                  f"lights={res['lights']} variants={res['variants']} ai_spawns={res['ai_spawns']} ai_actors={res['ai_actors']}")
            print(f"  tag_gc_ops={res['tag_gc_ops']} tag_protects={res['tag_protects']} "
                  f"pack_refs={len(res['pack_refs'])} missing_refs={len(res['missing_refs'])}")
            if res["autosave_meta"]:
                m = res["autosave_meta"]
                print(f"  autosave_meta: ts={m['timestamp_utc']} objs={m['object_count']} "
                      f"events={m['event_count']} injected={m['injected_tag_count']} map={m['map_name']}")
            for miss in res["missing_refs"]:
                print(f"  [MISSING] {miss}")
    elif args.cmd == "validate-map":
        res = validate_map_self_contained(args.map_file)
        if args.json:
            print(json.dumps(res, indent=2))
        else:
            print(f"Map Validation: {res['file']} [{'VALID' if res['valid'] else 'INVALID'}]")
            for c in res["checks"]:
                print(f"  [{c['status']}] {c['label']}: {c['detail']}")
            if res["largest_tags"]:
                print("  Top largest tags:")
                for t in res["largest_tags"][:5]:
                    ext_s = " [EXT]" if t["external"] else ""
                    print(f"    {t['bytes']:>8} B  [{t['group']}] {t['tag_path']}{ext_s}")
        if not res["valid"]:
            raise SystemExit(1)
    elif args.cmd == "compile-map":
        sel = []
        for spec in args.tags:
            if ":" in spec:
                g, p = spec.split(":", 1)
                sel.append((g, p))
            else:
                sel.append(("scen", spec))
        meta = {k: v for k, v in {
            "id": args.id, "name": args.name, "version": args.version,
            "author": args.author, "category": args.category, "description": args.description,
        }.items() if v}
        res = compile_map_to_ofpack(
            args.map_file, args.out_ofpack,
            selected_tags=sel or None,
            include_all=args.all,
            stock_maps_dir=args.stock_maps_dir,
            meta=meta,
            codec_pref=args.codec,
            level=args.level,
            expand_related_tags=not args.no_companions,
        )
        print(f"Compiled {args.out_ofpack} [{res['source_format']}]: roots={res['root_count']} "
              f"(companions={res['companion_count']}) "
              f"entries={res['entry_count']} chunks={res['chunk_count']} "
              f"raw={res['total_raw_bytes']} stored={res['total_stored_bytes']} "
              f"dedup_hits={res['internal_dedup_hits']} stock_stripped={res['stock_stripped_count']} "
              f"({res['stock_stripped_bytes']} B) sha256={res['sha256'][:12]}...")
    elif args.cmd == "pack":
        meta = build_ofpack(args.pack_toml, args.out_ofpack, args.codec, args.level)
        print(f"Packed {args.out_ofpack}: entries={meta['entry_count']} chunks={meta['chunk_count']} "
              f"raw={meta['total_raw_bytes']} stored={meta['total_stored_bytes']} sha256={meta['sha256'][:12]}...")
    elif args.cmd == "compile-tags":
        meta = {k: v for k, v in {
            "id": args.id, "name": args.name, "version": args.version, "author": args.author
        }.items() if v}
        res = compile_tags_dir_to_ofpack(args.tags_dir, args.out_ofpack, meta=meta, codec_pref=args.codec, level=args.level)
        print(f"Compiled blam tags {args.out_ofpack}: entries={res['entry_count']} chunks={res['chunk_count']} "
              f"raw={res['total_raw_bytes']} stored={res['total_stored_bytes']} sha256={res['sha256'][:12]}...")
    elif args.cmd == "validate":
        res = validate_ofpack(args.ofpack)
        print(f"Validated {args.ofpack}: {res['manifest'].get('id')} v{res['manifest'].get('version')} "
              f"chunks={res['chunks']} entries={res['entries']} sha256={res['sha256'][:12]}...")
    elif args.cmd == "catalog":
        if args.scan_ofpacks or args.out_dir is None:
            cat = generate_catalog_from_ofpacks(args.packs_root, args.catalog_json)
            print(f"Indexed {len(cat['packs'])} .ofpack archives into {args.catalog_json}")
        else:
            args.out_dir.mkdir(parents=True, exist_ok=True)
            catalog = {"schema": 1, "packs": []}
            for toml in sorted(args.packs_root.glob("*/pack.toml")):
                cfg = tomllib.loads(toml.read_text(encoding="utf-8"))
                pid = cfg.get("id", toml.parent.name)
                ver = cfg.get("version", "1.0.0")
                out_file = args.out_dir / f"{pid}-v{ver}.ofpack"
                meta = build_ofpack(toml, out_file, "zstd", 19)
                validate_ofpack(out_file)
                catalog["packs"].append(meta)
            args.catalog_json.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")
            print(f"Built {len(catalog['packs'])} packs and wrote {args.catalog_json}")


if __name__ == "__main__":
    main()
