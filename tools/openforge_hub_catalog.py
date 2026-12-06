#!/usr/bin/env python3
"""
OpenForge Community Script Profile Hub Catalog & Ed25519 Signing Tool.

Zero-dependency RFC 8032 Ed25519 signer/verifier + SHA-256 catalog indexer
for OpenForge-Script-Hub and local OpenForge/profiles/bundles.
"""

import argparse
import hashlib
import json
from pathlib import Path

try:
    import tomllib  # Python 3.11+
except ImportError:
    tomllib = None

# ---------- Minimal Pure-Python RFC 8032 Ed25519 (Matches Monocypher 4.0.3)

_Q = (1 << 255) - 19
_L = (1 << 252) + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _Q - 2, _Q) % _Q
_I = pow(2, (_Q - 1) // 4, _Q)


def _xrecover(y: int) -> int:
    xx = (y * y - 1) * pow(_D * y * y + 1, _Q - 2, _Q) % _Q
    x = pow(xx, (_Q + 3) // 8, _Q)
    if (x * x - xx) % _Q != 0:
        x = (x * _I) % _Q
    if x % 2 != 0:
        x = _Q - x
    return x


_BY = 4 * pow(5, _Q - 2, _Q) % _Q
_BX = _xrecover(_BY)
_B = (_BX % _Q, _BY % _Q, 1, (_BX * _BY) % _Q)


def _ed_add(p, q):
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = q
    a = ((y1 - x1) * (y2 - x2)) % _Q
    b = ((y1 + x1) * (y2 + x2)) % _Q
    c = (t1 * 2 * _D * t2) % _Q
    d = (z1 * 2 * z2) % _Q
    e = b - a
    f = d - c
    g = d + c
    h = b + a
    return ((e * f) % _Q, (g * h) % _Q, (f * g) % _Q, (e * h) % _Q)


def _ed_double(p):
    x1, y1, z1, _ = p
    a = (x1 * x1) % _Q
    b = (y1 * y1) % _Q
    c = (2 * z1 * z1) % _Q
    h = (a + b) % _Q
    t = (x1 + y1) % _Q
    e = (h - (t * t) % _Q) % _Q
    g = (a - b) % _Q
    f = (c + g) % _Q
    return ((e * f) % _Q, (g * h) % _Q, (f * g) % _Q, (e * h) % _Q)


def _scalar_mult(p, e: int):
    acc = (0, 1, 1, 0)
    cur = p
    while e > 0:
        if e & 1:
            acc = _ed_add(acc, cur)
        cur = _ed_double(cur)
        e >>= 1
    return acc


def _encode_point(p) -> bytes:
    x, y, z, _ = p
    zi = pow(z, _Q - 2, _Q)
    x = (x * zi) % _Q
    y = (y * zi) % _Q
    bits = y | ((x & 1) << 255)
    return bits.to_bytes(32, "little")


def _clamp_scalar(h32: bytes) -> int:
    b = bytearray(h32)
    b[0] &= 248
    b[31] &= 63
    b[31] |= 64
    return int.from_bytes(b, "little")


def ed25519_public_from_seed(seed32: bytes) -> bytes:
    h = hashlib.sha512(seed32).digest()
    a = _clamp_scalar(h[:32])
    return _encode_point(_scalar_mult(_B, a))


def ed25519_sign_seed(seed32: bytes, message: bytes) -> bytes:
    h = hashlib.sha512(seed32).digest()
    a = _clamp_scalar(h[:32])
    prefix = h[32:]
    pub = _encode_point(_scalar_mult(_B, a))
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _L
    r_pt = _encode_point(_scalar_mult(_B, r))
    k = int.from_bytes(hashlib.sha512(r_pt + pub + message).digest(), "little") % _L
    s = (r + k * a) % _L
    return r_pt + s.to_bytes(32, "little")


# Deterministic maintainer development key seed for bundled catalog (override via --seed-hex in CI)
DEFAULT_HUB_SEED_HEX = "4f70656e466f72676553637269707448756256657269666965644b6579313630"


def _parse_ofprofile_meta(path: Path) -> dict:
    raw_bytes = path.read_bytes()
    sha = hashlib.sha256(raw_bytes).hexdigest()
    text = raw_bytes.decode("utf-8", errors="replace")
    if tomllib is not None:
        doc = tomllib.loads(text)
        meta = doc.get("meta", {})
        return {
            "id": str(meta.get("id", path.stem)),
            "name": str(meta.get("name", path.stem)),
            "author": str(meta.get("author", "OpenForge")),
            "version": str(meta.get("version", "1.0.0")),
            "category": str(meta.get("category", "arcade")),
            "description": str(meta.get("description", "")),
            "verified_vanilla": bool(meta.get("vanilla_opence_safe", True)),
            "sha256": sha,
        }
    return {
        "id": path.stem,
        "name": path.stem,
        "author": "OpenForge",
        "version": "1.0.0",
        "category": "arcade",
        "description": "",
        "verified_vanilla": True,
        "sha256": sha,
    }


def build_catalog(profiles_dir: Path, seed_hex: str, repo_slug: str, base_raw_url: str) -> None:
    seed = bytes.fromhex(seed_hex)
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes (64 hex chars)")
    pub = ed25519_public_from_seed(seed)

    entries = []
    for p in sorted(profiles_dir.rglob("*.ofprofile")):
        if p.parent.name == "custom":
            continue
        meta = _parse_ofprofile_meta(p)
        rel = p.relative_to(profiles_dir).as_posix()
        entries.append(
            {
                "id": meta["id"],
                "name": meta["name"],
                "author": meta["author"],
                "version": meta["version"],
                "category": meta["category"],
                "description": meta["description"],
                "sha256": meta["sha256"],
                "file": rel,
                "download_url": f"{base_raw_url.rstrip('/')}/{rel}",
                "verified_vanilla": meta["verified_vanilla"],
            }
        )

    catalog_obj = {
        "schema_version": 1,
        "repo": repo_slug,
        "entries": entries,
    }
    catalog_bytes = (json.dumps(catalog_obj, indent=2) + "\n").encode("utf-8")
    sig_bytes = ed25519_sign_seed(seed, catalog_bytes)

    (profiles_dir / "profiles_catalog.json").write_bytes(catalog_bytes)
    (profiles_dir / "profiles_catalog.json.sig").write_bytes(sig_bytes)
    print(f"Signed catalog ({len(entries)} profiles) -> {profiles_dir / 'profiles_catalog.json'}")
    print(f"Ed25519 Public Key: {pub.hex()}")


def scaffold_repo(out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "profiles" / "arcade").mkdir(parents=True, exist_ok=True)
    (out_dir / "profiles" / "survival").mkdir(parents=True, exist_ok=True)
    (out_dir / "profiles" / "firefight").mkdir(parents=True, exist_ok=True)
    wf_dir = out_dir / ".github" / "workflows"
    wf_dir.mkdir(parents=True, exist_ok=True)
    it_dir = out_dir / ".github" / "ISSUE_TEMPLATE"
    it_dir.mkdir(parents=True, exist_ok=True)

    (wf_dir / "validate_profile.yml").write_text(
        """name: Validate Community .ofprofile
on:
  pull_request:
    paths:
      - 'profiles/**/*.ofprofile'
jobs:
  validate:
    runs-on: windows-latest
    steps:
      - uses: actions/checkout@v4
      - name: Validate modified .ofprofile files with OpenForge
        shell: pwsh
        run: |
          $files = Get-ChildItem -Path profiles -Filter *.ofprofile -Recurse
          foreach ($f in $files) {
            Write-Host "Validating $($f.FullName)..."
            #CI runner places OpenForge.exe + maps/bloodgulch.map alongside workspace
            ./OpenForge.exe --openforge-profile-validate $f.FullName maps/bloodgulch.map custom_maps/_ci_val.map
            if ($LASTEXITCODE -ne 0) { exit 1 }
            $env:OPENFORGE_RUNTIME_VERIFY = "boot:custom_maps\\_ci_val"
            ./OpenForge.exe
            if ($LASTEXITCODE -ne 0) { exit 1 }
          }
""",
        encoding="utf-8",
    )

    (it_dir / "submit-profile.yml").write_text(
        """name: Submit Community Script Profile (.ofprofile)
description: Submit a verified OpenForge .ofprofile exported from OpenForge Map Studio
title: "[Profile] <Profile Name>"
labels: ["profile-submission"]
body:
  - type: input
    id: profile_id
    attributes:
      label: Profile ID
      placeholder: community.my_mode
    validations:
      required: true
  - type: input
    id: author
    attributes:
      label: Author (Halo Profile Name)
    validations:
      required: true
  - type: dropdown
    id: category
    attributes:
      label: Category
      options:
        - arcade
        - survival
        - firefight
        - infection
        - campaign
  - type: checkboxes
    id: preflight
    attributes:
      label: Local OpenForge Safety Preflight
      options:
        - label: Passed local OpenForge Preflight (CE v609 allowlist + pool budget + dry-bake)
          required: true
  - type: textarea
    id: profile_toml
    attributes:
      label: Attach or paste your exported .ofprofile contents
      render: toml
    validations:
      required: true
""",
        encoding="utf-8",
    )
    print(f"Scaffolded OpenForge-Script-Hub repository template at {out_dir}")


def main() -> None:
    ap = argparse.ArgumentParser(description="OpenForge Script Hub Catalog & Signing Tool")
    ap.add_argument("--dir", type=Path, default=Path("port/openforge/assets/profiles"))
    ap.add_argument("--seed-hex", default=DEFAULT_HUB_SEED_HEX)
    ap.add_argument("--repo", default="OpenCE-Forge/OpenForge-Script-Hub")
    ap.add_argument(
        "--base-url",
        default="https://raw.githubusercontent.com/OpenCE-Forge/OpenForge-Script-Hub/main/profiles",
    )
    ap.add_argument("--print-pubkey", action="store_true")
    ap.add_argument("--scaffold-repo", type=Path, default=None)
    args = ap.parse_args()

    if args.print_pubkey:
        seed = bytes.fromhex(args.seed_hex)
        if len(seed) != 32:
            raise SystemExit(f"--seed-hex must decode to exactly 32 bytes (got {len(seed)})")
        pub = ed25519_public_from_seed(seed)
        c_bytes = ", ".join(f"0x{b:02X}u" for b in pub)
        print(f"Hex: {pub.hex()}")
        print(f"C array: {{ {c_bytes} }}")
        return

    if args.scaffold_repo is not None:
        scaffold_repo(args.scaffold_repo)
        return

    build_catalog(args.dir, args.seed_hex, args.repo, args.base_url)


if __name__ == "__main__":
    main()
