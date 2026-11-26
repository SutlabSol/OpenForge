#!/usr/bin/env python3
"""Packages a complete Windows OpenForge release archive with strict manifest verification."""

import argparse
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_WIN = ROOT / "build/windows"
VERSION_H = ROOT / "port/openforge/include/openforge_version.h"

MANDATORY_ROOT_FILES = [
    (BUILD_WIN / "OpenForge.exe", "OpenForge.exe"),
    (BUILD_WIN / "SDL3.dll", "SDL3.dll"),
    (BUILD_WIN / "brokers.txt", "brokers.txt"),
    (BUILD_WIN / "masters.txt", "masters.txt"),
    (ROOT / "README.md", "README.md"),
    (ROOT / "LICENSE", "LICENSE"),
    (ROOT / "AUTHORS.md", "AUTHORS.md"),
]


def read_version() -> str:
    for line in VERSION_H.read_text(encoding="utf-8").splitlines():
        if "#define OPENFORGE_VERSION_STRING" in line:
            return line.split('"')[1]
    return "1.0.0"


def build_release_zip(out_zip: Path) -> None:
    for src, _ in MANDATORY_ROOT_FILES:
        if not src.is_file():
            raise FileNotFoundError(f"Missing required release file: {src}")

    markers = BUILD_WIN / "openforge_markers.bin"
    if not markers.is_file():
        raise FileNotFoundError(f"Missing required markers binary: {markers}")

    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for src, arc in MANDATORY_ROOT_FILES:
            zf.write(src, arc)
        zf.write(markers, "openforge_markers.bin")

        # Include OpenForge_data UI/assets/markers cleanly (excluding personal caches/saves/packs)
        of_assets = ROOT / "port/openforge/assets"
        for f in sorted(of_assets.rglob("*")):
            if not f.is_file():
                continue
            rel = f.relative_to(of_assets).as_posix()
            if rel.startswith(("projects/", "cache/", "backups/", "exports/")):
                continue
            zf.write(f, f"OpenForge_data/{rel}")

        credits_text = "# OpenForge Credits\nBuilt atop OpenCE (GPL-3.0). See LICENSE and AUTHORS.md.\n"
        zf.writestr("credits.md", credits_text)
        zf.writestr("OpenForge_data/credits.md", credits_text)

    with zipfile.ZipFile(out_zip, "r") as zf:
        names = set(zf.namelist())
        for _, arc in MANDATORY_ROOT_FILES:
            assert arc in names, f"Archive missing {arc}"
        assert "openforge_markers.bin" in names
        assert "credits.md" in names
        assert "OpenForge_data/credits.md" in names
        assert any(n.startswith("OpenForge_data/ui/") for n in names), "Missing OpenForge_data/ui/"
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"ZIP CRC error on {bad}")
        print(f"Verified OpenForge release archive ({len(names)} files): {out_zip}")


def main() -> None:
    ap = argparse.ArgumentParser(description="Package complete OpenForge Windows release ZIP")
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()
    ver = read_version()
    out_zip = args.out or (BUILD_WIN / f"OpenForge-v{ver}-windows-x86.zip")
    build_release_zip(out_zip)


if __name__ == "__main__":
    main()
