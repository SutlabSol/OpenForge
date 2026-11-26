#!/usr/bin/env python3
"""OpenForge Community Asset Pack (.ofpack) CLI Tool.

Supports packing `pack.toml` bundles into Zstd-compressed, SHA-256 verified,
FNV1a-64 + CRC-32 deduplicated `.ofpack` archives matching `openforge_packs.c`,
validating/inspecting existing `.ofpack` archives, and generating `catalog.json`.
"""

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
    _zstd = None

OF_PACK_MAGIC = b"OFPK"
OF_PACK_VERSION = 1
OF_PACK_HEADER_BYTES = 96
OF_PACK_CHUNK_DESC_BYTES = 40
OF_PACK_ENTRY_DESC_BYTES = 688
CODEC_RAW = 0
CODEC_ZSTD = 1
CODEC_ZLIB = 2


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def crc32_u32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def compress_chunk(raw: bytes, codec_pref: str = "zstd"):
    if not raw:
        return CODEC_RAW, b""
    if codec_pref == "zstd" and _zstd is not None:
        return CODEC_ZSTD, _zstd.compress(raw)
    if codec_pref in ("zlib", "zstd"):
        return CODEC_ZLIB, zlib.compress(raw, 9)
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


def pack_fixed_cstr(text: str, size: int) -> bytes:
    b = text.encode("utf-8", errors="ignore")[: size - 1]
    return b + b"\x00" * (size - len(b))


def build_ofpack(pack_toml: Path, out_path: Path, codec_pref: str = "zstd") -> dict:
    cfg = tomllib.loads(pack_toml.read_text(encoding="utf-8"))
    pack_dir = pack_toml.parent
    pid = cfg.get("id", pack_dir.name)
    name = cfg.get("name", pid)
    version = cfg.get("version", "1.0.0")
    author = cfg.get("author", "OpenForge Community")
    license_str = cfg.get("license", "MIT")
    category = cfg.get("category", "Scenery")
    desc = cfg.get("description", "")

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

    for item in cfg.get("entry", []):
        pfile = item.get("payload_file")
        if pfile:
            raw = (pack_dir / pfile).read_bytes()
        else:
            raw = f"{item.get('group', 'scen')}|{item.get('tag_path', '')}".encode("utf-8")

        key = (len(raw), fnv1a_64(raw), crc32_u32(raw))
        total_raw += len(raw)
        if key in chunk_key_to_idx:
            chk_idx = chunk_key_to_idx[key]
            internal_dedup_hits += 1
        else:
            codec, comp = compress_chunk(raw, codec_pref)
            chk_idx = len(raw_chunks)
            chunk_key_to_idx[key] = chk_idx
            total_stored += len(comp)
            raw_chunks.append((key[1], key[2], len(raw), len(comp), codec, comp))

        ed = bytearray(OF_PACK_ENTRY_DESC_BYTES)
        struct.pack_into("<II", ed, 0x00, fourcc_u32(item.get("group", "scen")), 3)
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


def validate_ofpack(path: Path) -> dict:
    data = path.read_bytes()
    if len(data) < OF_PACK_HEADER_BYTES or data[:4] != OF_PACK_MAGIC:
        raise ValueError(f"Invalid OFPK magic in {path}")
    ver, _, man_off, man_sz, chk_off, chk_cnt, ent_off, ent_cnt = struct.unpack_from("<IIIIIIII", data, 4)
    if ver != OF_PACK_VERSION:
        raise ValueError(f"Unsupported version {ver}")
    actual_sha = hashlib.sha256(data[OF_PACK_HEADER_BYTES:]).digest()
    if actual_sha != data[64:96]:
        raise ValueError(f"SHA-256 mismatch in {path}")

    manifest = {}
    for line in data[man_off : man_off + man_sz].decode("utf-8").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            manifest[k] = v

    for i in range(chk_cnt):
        fnv, crc, rsz, csz, codec, doff, _ = struct.unpack_from("<QIIIIQQ", data, chk_off + i * OF_PACK_CHUNK_DESC_BYTES)
        raw = decompress_chunk(codec, rsz, data[doff : doff + csz])
        if len(raw) != rsz or fnv1a_64(raw) != fnv or crc32_u32(raw) != crc:
            raise ValueError(f"Chunk #{i} integrity mismatch in {path}")

    return {"manifest": manifest, "chunks": chk_cnt, "entries": ent_cnt, "sha256": actual_sha.hex()}


def main() -> None:
    ap = argparse.ArgumentParser(description="OpenForge .ofpack Asset Pack Builder & Validator")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Build .ofpack from pack.toml")
    p_pack.add_argument("pack_toml", type=Path)
    p_pack.add_argument("out_ofpack", type=Path)
    p_pack.add_argument("--codec", choices=["zstd", "zlib", "raw"], default="zstd")

    p_val = sub.add_parser("validate", help="Validate .ofpack SHA-256 and chunks")
    p_val.add_argument("ofpack", type=Path)

    p_cat = sub.add_parser("catalog", help="Build all packs in directory and write catalog.json")
    p_cat.add_argument("packs_root", type=Path)
    p_cat.add_argument("out_dir", type=Path)
    p_cat.add_argument("--catalog-json", type=Path, required=True)

    args = ap.parse_args()
    if args.cmd == "pack":
        meta = build_ofpack(args.pack_toml, args.out_ofpack, args.codec)
        print(f"Packed {args.out_ofpack}: entries={meta['entry_count']} chunks={meta['chunk_count']} "
              f"raw={meta['total_raw_bytes']} stored={meta['total_stored_bytes']} sha256={meta['sha256'][:12]}...")
    elif args.cmd == "validate":
        res = validate_ofpack(args.ofpack)
        print(f"Validated {args.ofpack}: {res['manifest'].get('id')} v{res['manifest'].get('version')} "
              f"chunks={res['chunks']} entries={res['entries']} sha256={res['sha256'][:12]}...")
    elif args.cmd == "catalog":
        args.out_dir.mkdir(parents=True, exist_ok=True)
        catalog = {"schema": 1, "packs": []}
        for toml in sorted(args.packs_root.glob("*/pack.toml")):
            cfg = tomllib.loads(toml.read_text(encoding="utf-8"))
            pid = cfg.get("id", toml.parent.name)
            ver = cfg.get("version", "1.0.0")
            out_file = args.out_dir / f"{pid}-v{ver}.ofpack"
            meta = build_ofpack(toml, out_file, "zstd")
            validate_ofpack(out_file)
            catalog["packs"].append(meta)
        args.catalog_json.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")
        print(f"Built {len(catalog['packs'])} packs and wrote {args.catalog_json}")


if __name__ == "__main__":
    main()
