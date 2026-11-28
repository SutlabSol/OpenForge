#!/usr/bin/env python3
"""Packages a clean side-by-side Windows OpenForge add-on archive with strict manifest verification."""

import argparse
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_WIN = ROOT / "build/windows"
VERSION_H = ROOT / "port/openforge/include/openforge_version.h"

FORBIDDEN_VANILLA_ROOT_FILES = {
    "halo.exe",
    "SDL3.dll",
    "brokers.txt",
    "masters.txt",
    "config.toml",
    "README.md",
    "LICENSE",
    "AUTHORS.md",
    "credits.md",
    "openforge_markers.bin",
    "openforge.toml",
}


def read_version() -> str:
    for line in VERSION_H.read_text(encoding="utf-8").splitlines():
        if "#define OPENFORGE_VERSION_STRING" in line:
            return line.split('"')[1]
    return "1.3.0"


def build_release_zip(out_zip: Path) -> None:
    exe_path = BUILD_WIN / "OpenForge.exe"
    if not exe_path.is_file():
        raise FileNotFoundError(f"Missing required release binary: {exe_path}")

    markers = BUILD_WIN / "OpenForge/openforge_markers.bin"
    if not markers.is_file():
        markers = ROOT / "port/openforge/assets/openforge_markers.bin"
    if not markers.is_file():
        raise FileNotFoundError(f"Missing required markers binary: {markers}")

    ver = read_version()
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(exe_path, "OpenForge.exe")
        zf.write(markers, "OpenForge/openforge_markers.bin")

        # Package ONLY OpenForge's own UI/markers/runtime assets under OpenForge/
        of_assets = ROOT / "port/openforge/assets"
        for f in sorted(of_assets.rglob("*")):
            if not f.is_file():
                continue
            rel = f.relative_to(of_assets).as_posix()
            if rel == "openforge_markers.bin":
                continue
            if rel.startswith(("projects/", "cache/", "backups/", "exports/")):
                continue
            zf.write(f, f"OpenForge/{rel}")

        # Bundle standalone Asset Pack Compiler CLI + Desktop GUI under OpenForge/tools/
        for tool_name in ("openforge_pack.py", "openforge_pack_gui.py"):
            tpath = ROOT / "tools" / tool_name
            if not tpath.is_file():
                raise FileNotFoundError(f"Missing required compiler tool: {tpath}")
            zf.write(tpath, f"OpenForge/tools/{tool_name}")

        bat_text = (
            "@echo off\r\n"
            "py -3 \"%~dp0openforge_pack_gui.py\"\r\n"
            "if errorlevel 1 (\r\n"
            "  python \"%~dp0openforge_pack_gui.py\"\r\n"
            ")\r\n"
        )
        zf.writestr("OpenForge/tools/Launch_Asset_Pack_Compiler.bat", bat_text)

        credits_text = (
            f"# OpenForge v{ver} Credits\n"
            "Built atop OpenCE (GPL-3.0). See your OpenCE folder's LICENSE and AUTHORS.md.\n"
        )
        zf.writestr("OpenForge/credits.md", credits_text)

        readme_text = (
            f"# OpenForge v{ver} — Side-by-Side Drop-In Add-On\n\n"
            "Extract the contents of this archive directly into your existing OpenCE folder\n"
            "(alongside halo.exe, SDL3.dll, brokers.txt, masters.txt, and config.toml).\n\n"
            "Zero existing OpenCE files are overwritten.\n"
            "All OpenForge configs, asset packs, tag caches, and UI assets live inside OpenForge/.\n\n"
            "New in v1.3.0:\n"
            "- Safe Tag Deletion, Replacement/Swapping & Full 3-Tier GC (raw bitm/snd!, 4B tag compaction + 6-site pointer rebasing, and mod2 vertex/index pool repack) for CE v609 & MCC v13 with TagID-preserving 68B 'wind' tombstones\n"
            "- [F9] Tag Manager upgraded with LIVE MAP TAGS view, CE/MCC Tag Budget meter, 3D preview + SAFE DELETE / GC IMPACT breakdown, [DEL] queue delete, and [R] swap picker\n"
            "- [F7] World & Environment Studio overhauled into a clean 7-tab OF_PANEL_LEFT_INSPECTOR (SKY | FOG | SUN | LMAP | SND | WTHR | MATS)\n"
            "- Live Sun Azimuth/Elevation + 3D Sun Gizmo + Synchronized Terrain Lightmap & Dynamic Object Shadows, Cloud Drift/Density, Live Rain+Wind Hot-Reload, BSP 'senv' Material Swaps, Frost Overlay, and 1-click WINTER BLIZZARD preset\n\n"
            "New in v1.2.0:\n"
            "- Deep Stock Campaign Mission Inspector & In-Place Overhaul Editor (triggers, AI encounters/squads/spawns/firing positions, recorded dropship paths, cutscene cameras, and HaloScript AST links/muting)\n"
            "- 3D Forge overlay layer presets ([J]), cross-reference links ([L]), quick-inspect hovered item ([X]), and index-safe mute/unmute ([DEL])\n"
            "- Fixed Campaign Forge Pause Menu item overflow and Map Settings [F10] header overlap\n\n"
            "New in v1.1.4:\n"
            "- Completely removed the UI.Map Scene Builder editor from menus, Forge hotkeys, Map Settings, renderer hooks, and assets\n\n"
            "New in v1.1.3:\n"
            "- Removed 800ms Forge Mode hold-to-delete timer: pressing Delete/Backspace deletes immediately\n\n"
            "New in v1.1.2:\n"
            "- Full multi-region/multi-shader 3D Tag Preview (Warthog hull/tires/turret) + 3D Light/Effect/Sound/Sky visualizers\n"
            "- Multiplayer-first Stock Xbox Tag Cache (bloodgulch & MP maps prioritized, never overwritten by SP maps)\n"
            "- Mission Trigger Zones & markers are now grabbable, movable, resizable ([SHIFT/CTRL+SCROLL]), rotatable & deletable in Forge\n"
            "- Fixed [F8] Campaign/Mission Studio tab switching ([Q]/[E]/[TAB])\n\n"
            "Quick Keys:\n"
            "- [F9] Cross-Map Tag Browser (Xbox cache / [M] Installed Maps / [SPACE] pick)\n"
            "- [F8] Mission Studio  |  [Ctrl+F8] Debug HUD  |  [Alt+B] Cutscene Timeline\n"
            "- [F6] Vanilla Test Mode Toggle  |  [Ctrl+F6] Start from Selected Channel\n"
        )
        zf.writestr("OpenForge/README_OpenForge.md", readme_text)

    with zipfile.ZipFile(out_zip, "r") as zf:
        names = set(zf.namelist())
        assert "OpenForge.exe" in names, "Archive missing OpenForge.exe"
        assert "OpenForge/openforge_markers.bin" in names, "Archive missing OpenForge/openforge_markers.bin"
        assert "OpenForge/credits.md" in names, "Archive missing OpenForge/credits.md"
        assert "OpenForge/README_OpenForge.md" in names, "Archive missing OpenForge/README_OpenForge.md"
        assert "OpenForge/ui/openforge_ui.xml" in names, "Archive missing OpenForge/ui/openforge_ui.xml"
        assert "OpenForge/tools/openforge_pack.py" in names, "Archive missing OpenForge/tools/openforge_pack.py"
        assert "OpenForge/tools/openforge_pack_gui.py" in names, "Archive missing OpenForge/tools/openforge_pack_gui.py"
        assert "OpenForge/tools/Launch_Asset_Pack_Compiler.bat" in names, "Archive missing launcher .bat"
        assert any(n.startswith("OpenForge/cached_tags/markers/") for n in names), "Missing marker .ftag files"
        forbidden_present = sorted(names & FORBIDDEN_VANILLA_ROOT_FILES)
        assert not forbidden_present, f"Archive must NOT bundle vanilla root files: {forbidden_present}"
        non_scoped = sorted(n for n in names if n != "OpenForge.exe" and not n.startswith("OpenForge/"))
        assert not non_scoped, f"Archive contains files outside OpenForge/: {non_scoped}"
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"ZIP CRC error on {bad}")
        print(f"Verified side-by-side OpenForge add-on archive ({len(names)} files): {out_zip}")


def main() -> None:
    ap = argparse.ArgumentParser(description="Package side-by-side OpenForge Windows add-on ZIP")
    ap.add_argument("--out", type=Path, default=None)
    args = ap.parse_args()
    ver = read_version()
    out_zip = args.out or (BUILD_WIN / f"OpenForge-v{ver}-windows-x86.zip")
    build_release_zip(out_zip)


if __name__ == "__main__":
    main()
