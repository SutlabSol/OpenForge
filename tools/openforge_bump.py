#!/usr/bin/env python3
"""Synchronize or verify OpenForge SemVer strings across headers, generators, and release scripts."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION_H = ROOT / "port/openforge/include/openforge_version.h"
MENUS_PY = ROOT / "tools/openforge_menus.py"
PKG_PY = ROOT / "tools/package_openforge_release.py"
MENUS_XML = ROOT / "port/assets/menus/ce/main_menu.openforge.port.xml"
README_MD = ROOT / "README.md"

SEMVER_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")


def parse_version_h(text: str) -> tuple[int, int, int, str]:
    maj = re.search(r"#define\s+OPENFORGE_VERSION_MAJOR\s+(\d+)", text)
    mnr = re.search(r"#define\s+OPENFORGE_VERSION_MINOR\s+(\d+)", text)
    pat = re.search(r"#define\s+OPENFORGE_VERSION_PATCH\s+(\d+)", text)
    sval = re.search(r'#define\s+OPENFORGE_VERSION_STRING\s+"([^"]+)"', text)
    if not (maj and mnr and pat and sval):
        raise ValueError(f"Could not parse all version macros in {VERSION_H}")
    return int(maj.group(1)), int(mnr.group(1)), int(pat.group(1)), sval.group(1)


def parse_py_fallback(path: Path) -> str:
    text = path.read_text(encoding="utf-8")
    m = re.search(r'def read_version\(\).*?return\s+"([^"]+)"', text, flags=re.DOTALL)
    if not m:
        raise ValueError(f"Could not find read_version() fallback return in {path}")
    return m.group(1)


def check_sync(quiet: bool = False) -> tuple[bool, list[str], str]:
    errors: list[str] = []
    vh_text = VERSION_H.read_text(encoding="utf-8")
    maj, mnr, pat, sver = parse_version_h(vh_text)
    expected = f"{maj}.{mnr}.{pat}"
    if sver != expected:
        errors.append(
            f"{VERSION_H}: OPENFORGE_VERSION_STRING '{sver}' != macros '{expected}'"
        )

    for py_path in (MENUS_PY, PKG_PY):
        fb = parse_py_fallback(py_path)
        if fb != expected:
            errors.append(
                f"{py_path.relative_to(ROOT)}: fallback version '{fb}' != '{expected}'"
            )

    if MENUS_XML.is_file():
        xml_text = MENUS_XML.read_text(encoding="utf-8", errors="replace")
        if f"v{expected}" not in xml_text and expected not in xml_text:
            errors.append(
                f"{MENUS_XML.relative_to(ROOT)}: does not contain version '{expected}' "
                "(run `python tools/openforge_menus.py`)"
            )
    else:
        errors.append(f"Missing generated menu XML: {MENUS_XML.relative_to(ROOT)}")

    if README_MD.is_file():
        rd_text = README_MD.read_text(encoding="utf-8", errors="replace")
        for needle in (
            f"OpenForge-v{expected}-windows-x86.zip",
            f"OpenForge-v{expected}-windows-x86-standalone.zip",
        ):
            if needle not in rd_text:
                errors.append(f"README.md: missing '{needle}'")

    if not quiet:
        if errors:
            for e in errors:
                print(f"[FAIL] {e}", file=sys.stderr)
        else:
            print(f"[PASS] OpenForge version {expected} synchronized across headers, tools, and menu XML.")
    return (len(errors) == 0), errors, expected


def write_version(maj: int, mnr: int, pat: int, run_menus: bool = True) -> str:
    new_ver = f"{maj}.{mnr}.{pat}"
    vh_text = VERSION_H.read_text(encoding="utf-8")
    vh_text = re.sub(
        r"(#define\s+OPENFORGE_VERSION_MAJOR\s+)\d+", rf"\g<1>{maj}", vh_text
    )
    vh_text = re.sub(
        r"(#define\s+OPENFORGE_VERSION_MINOR\s+)\d+", rf"\g<1>{mnr}", vh_text
    )
    vh_text = re.sub(
        r"(#define\s+OPENFORGE_VERSION_PATCH\s+)\d+", rf"\g<1>{pat}", vh_text
    )
    vh_text = re.sub(
        r'(#define\s+OPENFORGE_VERSION_STRING\s+)"[^"]+"',
        rf'\g<1>"{new_ver}"',
        vh_text,
    )
    VERSION_H.write_text(vh_text, encoding="utf-8")

    for py_path in (MENUS_PY, PKG_PY):
        text = py_path.read_text(encoding="utf-8")
        new_text, count = re.subn(
            r'(def read_version\(\).*?return\s+)"[^"]+"',
            rf'\g<1>"{new_ver}"',
            text,
            count=1,
            flags=re.DOTALL,
        )
        if count != 1:
            raise RuntimeError(f"Failed to update fallback version in {py_path}")
        py_path.write_text(new_text, encoding="utf-8")

    if run_menus:
        proc = subprocess.run([sys.executable, str(MENUS_PY)], cwd=ROOT)
        if proc.returncode != 0:
            raise RuntimeError(f"{MENUS_PY} exited with code {proc.returncode}")

    if README_MD.is_file():
        rd_text = README_MD.read_text(encoding="utf-8")
        rd_new = re.sub(r"OpenForge-v\d+\.\d+\.\d+-windows-x86", f"OpenForge-v{new_ver}-windows-x86", rd_text)
        if rd_new != rd_text:
            README_MD.write_text(rd_new, encoding="utf-8")

    return new_ver


def main() -> int:
    ap = argparse.ArgumentParser(description="Bump or verify OpenForge SemVer version.")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true", help="Verify all version strings and menu XML match.")
    g.add_argument("--patch", action="store_true", help="Increment PATCH (X.Y.Z -> X.Y.(Z+1)).")
    g.add_argument("--minor", action="store_true", help="Increment MINOR (X.Y.Z -> X.(Y+1).0).")
    g.add_argument("--major", action="store_true", help="Increment MAJOR (X.Y.Z -> (X+1).0.0).")
    g.add_argument("--set", dest="set_ver", metavar="X.Y.Z", help="Set exact SemVer version.")
    ap.add_argument("--no-menus", action="store_true", help="Skip regenerating OpenForge menu XML/PNGs.")
    args = ap.parse_args()

    if args.check:
        ok, _, _ = check_sync()
        return 0 if ok else 1

    maj, mnr, pat, cur = parse_version_h(VERSION_H.read_text(encoding="utf-8"))
    if args.patch:
        new_m, new_n, new_p = maj, mnr, pat + 1
    elif args.minor:
        new_m, new_n, new_p = maj, mnr + 1, 0
    elif args.major:
        new_m, new_n, new_p = maj + 1, 0, 0
    else:
        m = SEMVER_RE.match(args.set_ver.strip())
        if not m:
            print(f"[FAIL] Invalid SemVer string: '{args.set_ver}' (expected MAJOR.MINOR.PATCH)", file=sys.stderr)
            return 2
        new_m, new_n, new_p = int(m.group(1)), int(m.group(2)), int(m.group(3))

    new_ver = write_version(new_m, new_n, new_p, run_menus=not args.no_menus)
    print(f"Bumped OpenForge version: {cur} -> {new_ver}")
    ok, _, _ = check_sync()
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
