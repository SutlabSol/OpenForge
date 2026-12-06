#!/usr/bin/env python3
"""Packages validated CE v609 custom campaign maps (and optional ui.map) into a vanilla OpenCE .zip."""

import argparse
import struct
import zipfile
from pathlib import Path


def validate_ce_map(path: Path) -> str:
    with path.open("rb") as f:
        data = f.read(0x800)
    if len(data) < 0x800 or data[:4] != b"daeh" or data[0x7FC:0x800] != b"toof":
        raise ValueError(f"{path}: invalid cache header/footer")
    ver = struct.unpack_from("<I", data, 4)[0]
    if ver != 609:
        raise ValueError(f"{path}: expected CE v609, got {ver}")
    flg1 = struct.unpack_from("<I", data, 0x1FC)[0]
    if flg1 == 0x464C4731:
        raise ValueError(f"{path}: contains non-vanilla FLG1 trailer")
    name = data[0x20:0x40].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    return name


def main() -> None:
    ap = argparse.ArgumentParser(description="Package vanilla OpenCE custom campaign ZIP")
    ap.add_argument("out_zip", type=Path)
    ap.add_argument("maps", nargs="+", type=Path)
    ap.add_argument("--ui-map", type=Path, default=None)
    args = ap.parse_args()

    args.out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        names = []
        for mp in args.maps:
            scen_name = validate_ce_map(mp)
            names.append(scen_name)
            zf.write(mp, f"custom_maps/{mp.name}")
            for ext in (".bmp", ".txt"):
                side = mp.with_suffix(ext)
                if side.is_file():
                    zf.write(side, f"custom_maps/{side.name}")
        if args.ui_map is not None:
            if not args.ui_map.is_file():
                raise FileNotFoundError(f"Missing --ui-map file: {args.ui_map}")
            zf.write(args.ui_map, "maps/ui.map")
        zf.writestr(
            "README_INSTALL.txt",
            "OpenForge Campaign Package\n"
            f"Maps: {', '.join(names)}\n"
            "Extract custom_maps/ (and optional maps/) into your vanilla OpenCE folder and launch halo.exe.\n",
        )
    print(f"Packaged campaign ZIP {args.out_zip} with {len(names)} maps: {names}")


if __name__ == "__main__":
    main()
