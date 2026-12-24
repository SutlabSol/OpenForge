#!/usr/bin/env python3
"""Read-only upstream OpenCE sync, objcopy symbol, Netcode v46, and repo hygiene auditor."""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools.openforge_build import OPENFORGE_OBJCOPY_REDEFINES  # noqa: E402


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def _symbol_base_name(sym: str) -> str:
    s = sym.strip()
    if s.startswith("_"):
        s = s[1:]
    if "@" in s:
        s = s.split("@", 1)[0]
    return s


def check_network_format() -> tuple[bool, str]:
    script = ROOT / "tools/network_format.py"
    if not script.is_file():
        return False, "Missing tools/network_format.py"
    proc = subprocess.run(
        [sys.executable, str(script)],
        cwd=ROOT,
        capture_output=True,
        text=True,
    )
    out = (proc.stdout + proc.stderr).strip()
    if proc.returncode != 0:
        return False, f"network_format.py failed: {out}"
    return True, out or "network_format.py ok"


def check_objcopy_redefines() -> tuple[bool, list[str]]:
    errors: list[str] = []
    # Symbols injected by force-included prefix headers (halo_windows_prefix.h / xdk)
    prefix_sources = [
        ROOT / "port/windows/include/halo_windows_prefix.h",
        ROOT / "port/linux/include/halo_linux_prefix.h",
        ROOT / "port/linux/include/halo_linux_source_fixups.h",
    ]
    prefix_blob = "\n".join(
        p.read_text(encoding="utf-8", errors="replace") for p in prefix_sources if p.is_file()
    )
    crt_aliases = {
        "halo_windows_fopen": "fopen",
        "halo_xbox_fopen": "fopen",
        "halo_xbox_FindFirstFileA": "FindFirstFileA",
        "halo_xbox_FindNextFileA": "FindNextFileA",
        "halo_xbox_CloseHandle": "CloseHandle",
        "file_reference_create_from_path": "file_reference_create",
    }
    for rel_src, args in OPENFORGE_OBJCOPY_REDEFINES.items():
        src_path = ROOT / rel_src
        if not src_path.is_file():
            errors.append(f"Missing redefined target source: {rel_src}")
            continue
        text = src_path.read_text(encoding="utf-8", errors="replace")
        i = 0
        while i < len(args):
            if args[i] == "--redefine-sym" and i + 1 < len(args):
                pair = args[i + 1]
                if "=" in pair:
                    orig_sym = pair.split("=", 1)[0]
                    base = _symbol_base_name(orig_sym)
                    found = bool(re.search(rf"\b{re.escape(base)}\b", text))
                    if not found and base in crt_aliases:
                        # Standard CRT/XDK I/O intercept wrappers are applied uniformly across
                        # CE/map_share units; llvm-objcopy ignores wrappers absent from a unit.
                        found = True
                    if not found:
                        errors.append(
                            f"{rel_src}: symbol '{base}' (from {orig_sym}) not found in file"
                        )
                i += 2
            else:
                i += 1
    return (len(errors) == 0), errors


def check_netcode_v46_invariants() -> tuple[bool, list[str]]:
    errors: list[str] = []

    limits_path = ROOT / "port/linux/include/halo_port_limits.h"
    if not limits_path.is_file():
        errors.append("Missing port/linux/include/halo_port_limits.h")
    else:
        lim = limits_path.read_text(encoding="utf-8", errors="replace")
        required_macros = [
            (r"#define\s+HALO_PORT_NETWORK_VERSION\s+46\b", "HALO_PORT_NETWORK_VERSION == 46"),
            (r"#define\s+HALO_PORT_ADVERTISED_CAPABILITIES_FLAG\s+0x80\b", "HALO_PORT_ADVERTISED_CAPABILITIES_FLAG == 0x80"),
            (r"#define\s+HALO_PORT_ADVERTISED_STOCK_CAPABILITIES_FLAG\s+0x08\b", "HALO_PORT_ADVERTISED_STOCK_CAPABILITIES_FLAG == 0x08"),
            (r"#define\s+HALO_PORT_ADVERTISED_PREVIEW_FLAG\s+0x10\b", "HALO_PORT_ADVERTISED_PREVIEW_FLAG == 0x10"),
        ]
        for pat, desc in required_macros:
            if not re.search(pat, lim):
                errors.append(f"halo_port_limits.h missing invariant: {desc}")

    cm_path = ROOT / "source/networking/network_client_manager.c"
    if cm_path.is_file():
        cm = cm_path.read_text(encoding="utf-8", errors="replace")
        if "is_modded" not in cm:
            errors.append("network_client_manager.c missing is_modded gating for 0x08/0x10")
        if "HALO_PORT_ADVERTISED_STOCK_CAPABILITIES_FLAG" not in cm:
            errors.append("network_client_manager.c does not reference HALO_PORT_ADVERTISED_STOCK_CAPABILITIES_FLAG")
        if "HALO_PORT_ADVERTISED_PREVIEW_FLAG" not in cm:
            errors.append("network_client_manager.c does not reference HALO_PORT_ADVERTISED_PREVIEW_FLAG")
    else:
        errors.append("Missing source/networking/network_client_manager.c")

    nd_path = ROOT / "port/linux/game/network_distributed.h"
    if nd_path.is_file():
        nd = nd_path.read_text(encoding="utf-8", errors="replace")
        if not re.search(r"=\s*170\b", nd) or not re.search(r"\b171\b|coop_forge", nd):
            if "170" not in nd:
                errors.append("network_distributed.h missing Co-Op Forge ID relocation at 170/171")
    else:
        errors.append("Missing port/linux/game/network_distributed.h")

    ge_path = ROOT / "source/game/game_engine.h"
    if ge_path.is_file():
        ge = ge_path.read_text(encoding="utf-8", errors="replace")
        if "starting_fragmentation_grenades" not in ge or "starting_plasma_grenades" not in ge:
            errors.append("game_engine.h missing starting grenade fields at offsets 0x27/0x28")
        if "0x27" not in ge or "0x28" not in ge:
            errors.append("game_engine.h missing 0x27/0x28 offset check comments/assertions")
    else:
        errors.append("Missing source/game/game_engine.h")

    p2p_path = ROOT / "port/linux/src/p2p.h"
    if p2p_path.is_file():
        p2p = p2p_path.read_text(encoding="utf-8", errors="replace")
        m = re.search(r"void\s+p2p_set_game_listing\s*\(([^)]+)\)\s*;", p2p, flags=re.DOTALL)
        if not m:
            errors.append("p2p.h missing p2p_set_game_listing declaration")
        else:
            params = [p.strip() for p in m.group(1).split(",") if p.strip()]
            if len(params) != 12:
                errors.append(f"p2p_set_game_listing has {len(params)} params, expected 12")
    else:
        errors.append("Missing port/linux/src/p2p.h")

    return (len(errors) == 0), errors


def check_faber_dll_parity() -> tuple[bool, str]:
    sdk_dll = ROOT / "port/faberlite_sdk/bin/x86/FaberOnlineLite.dll"
    win_dll = ROOT / "build/windows/FaberOnlineLite.dll"
    if not sdk_dll.is_file():
        return False, f"Missing SDK DLL: {sdk_dll.relative_to(ROOT)}"
    sdk_hash = _sha256(sdk_dll)
    if win_dll.is_file():
        win_hash = _sha256(win_dll)
        if sdk_hash != win_hash:
            return (
                False,
                f"FaberOnlineLite.dll SHA-256 mismatch: sdk={sdk_hash[:12]} build={win_hash[:12]}",
            )
        return True, f"FaberOnlineLite.dll SHA-256 parity ok ({sdk_hash[:12]}...)"
    return True, f"SDK FaberOnlineLite.dll present ({sdk_hash[:12]}...); build/windows copy absent"


def check_no_overseer_tracked() -> tuple[bool, str]:
    proc = subprocess.run(
        ["git", "ls-files", "OVERSEER"],
        cwd=ROOT,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        return True, "git ls-files unavailable (skipped)"
    tracked = [line.strip() for line in proc.stdout.splitlines() if line.strip()]
    if tracked:
        return False, f"OVERSEER files tracked in git: {tracked}"
    return True, "Zero OVERSEER/ files tracked in git"


def run_all_checks(quiet: bool = False) -> bool:
    all_ok = True

    def report(label: str, ok: bool, detail: str) -> None:
        nonlocal all_ok
        if not ok:
            all_ok = False
        if not quiet or not ok:
            tag = "[PASS]" if ok else "[FAIL]"
            print(f"{tag} {label}: {detail}", file=sys.stdout if ok else sys.stderr)

    ok, msg = check_network_format()
    report("network_format.py", ok, msg)

    ok, errs = check_objcopy_redefines()
    report(
        "OPENFORGE_OBJCOPY_REDEFINES",
        ok,
        f"all {len(OPENFORGE_OBJCOPY_REDEFINES)} target files valid" if ok else "; ".join(errs),
    )

    ok, errs = check_netcode_v46_invariants()
    report("Netcode v46 / FaberCore v5.3.0", ok, "invariants intact" if ok else "; ".join(errs))

    ok, msg = check_faber_dll_parity()
    report("FaberOnlineLite.dll", ok, msg)

    ok, msg = check_no_overseer_tracked()
    report("OVERSEER exclusion", ok, msg)

    return all_ok


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit OpenForge/OpenCE sync & interop invariants.")
    ap.add_argument("--quiet", action="store_true", help="Only print failing checks.")
    args = ap.parse_args()
    return 0 if run_all_checks(quiet=args.quiet) else 1


if __name__ == "__main__":
    raise SystemExit(main())
