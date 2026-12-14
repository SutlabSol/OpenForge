# OpenForge — Map & Scenario Studio for Halo: Combat Evolved

<p align="center">
  <img src="port/assets/icon/opence-icon.png" alt="OpenForge" width="128">
</p>

<p align="center">
  <a href="https://github.com/SutlabSol/OpenForge/releases/latest"><img src="https://img.shields.io/github/v/release/SutlabSol/OpenForge?label=Download&style=for-the-badge" alt="Download"></a>
  <img src="https://img.shields.io/badge/Platform-Windows%20x86-blue?style=for-the-badge" alt="Platform: Windows x86">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0--or--later-orange?style=for-the-badge" alt="License: AGPL-3.0-or-later"></a>
</p>

**OpenForge** is an in-game 3D Forge editor, Campaign/Mission Studio, World/Environment & Lightmap Studio, Cross-Map Tag Browser & GC, Asset Pack manager, and map baker for **Halo: Combat Evolved**, built on [OpenCE](https://github.com/OpenCommunityEdition/OpenCE) (synced to OpenCE 1.0.9 `main` `eb443518`).

Instead of editing offline and restarting for every tweak, OpenForge runs directly inside the engine. You can fly around Xbox, Custom Edition, and MCC maps, place and snap objects, pull tags from other maps, author encounters and HaloScript modes, rebake lightmaps, test live in vanilla networking, and bake self-contained **Halo Custom Edition (`v609`)** or **MCC (`v13`)** `.map` files playable in vanilla OpenCE (`halo.exe`).

---

## Game Data Required

OpenForge does not include any Halo game data. You **must provide your own Xbox disc image** (`.iso` or `.xiso`) of Halo: Combat Evolved, or an already extracted Xbox `maps/` folder:

1. Start `OpenForge.exe`.
2. On first launch, select your `.iso`/`.xiso` in the file picker (or place it next to `OpenForge.exe`), or place an extracted Xbox `maps/` folder next to `OpenForge.exe`.
3. Optional folders next to `OpenForge.exe`:
   - `custom_maps/` — Halo Custom Edition maps with `bitmaps.map`, `sounds.map`, and `loc.map`
   - `mcc_maps/` — Halo 1 MCC Workshop/campaign packages (Steam MCC discovery is also supported)

---

## Download & Installation (Windows)

Get the latest release from the [Releases page](https://github.com/SutlabSol/OpenForge/releases/latest). Two Windows x86 packages are published for each release:

| Archive | Use When | Contents |
| --- | --- | --- |
| `OpenForge-v1.24.0-windows-x86.zip` | **Side-by-Side OpenCE Add-On** — you already have an OpenCE folder (`halo.exe`, `SDL3.dll`, `maps/`) | `OpenForge.exe` and `OpenForge/` (UI, markers, profiles, Asset Pack tools, `credits.md`). Overwrites zero existing OpenCE files. |
| `OpenForge-v1.24.0-windows-x86-standalone.zip` (`OpenForge-windows-standalone.zip`) | **Standalone Package** — fresh install in its own folder & `FaberOnline` Downloads alias | `OpenForge.exe`, `SDL3.dll`, `FaberOnlineLite.dll`, `brokers.txt`, `masters.txt`, `talking-timer.bin`, documentation (`CREDITS.md`), and `OpenForge/`. |

All OpenForge settings (`OpenForge/openforge.toml`), asset packs (`OpenForge/packs/`), cached tags, backups, projects, and logs stay isolated inside `OpenForge/`. On first launch in a shared OpenCE folder, OpenForge seeds `OpenForge/openforge.toml` from `config.toml` if present without modifying OpenCE's settings.

### Verify Release Checksums

Each release includes `SHA256SUMS`:

```powershell
# PowerShell
Get-FileHash OpenForge-v1.24.0-windows-x86*.zip,OpenForge-windows-standalone.zip -Algorithm SHA256
Get-Content SHA256SUMS
```

```sh
# sha256sum
sha256sum -c --ignore-missing SHA256SUMS
```

---

## Main Menu & Workflows

- **Edit Map** — Opens the map selector for Xbox (`maps/`), Custom Edition (`custom_maps/`), and MCC (`mcc_maps/`) maps in 3D Forge mode.
- **Co-Op Forge** — Hosts or joins multiplayer Forge sessions over an isolated protocol (`0x4F460005`) so Forge editing rooms never mix with vanilla OpenCE lobbies.
- **Test Map** — Launches a baked map in Solo, Co-Op, or Multiplayer (matching the in-game `[F6]` Test Mode toggle). Test Mode dynamically switches to vanilla OpenCE network versions (`43–45`) so players running stock `halo.exe` can join.
- **Asset Packs** — Opens the Cross-Map Tag Browser, rebuilds the stock Xbox tag cache, opens `OpenForge/packs/`, and rescans installed `.ofpack` packs.
- **Script Profiles** — Opens the `.ofprofile` Community Script & Game-Mode Profile Hub to browse, install, configure, or export declarative game-mode templates.
- **Credits** — Opens a scrollable in-game Credits & Provenance viewer tracing OpenForge, OpenCE, borrowed libraries, format references, artwork, fonts, and audio back to their original authors.

---

## Features

### 3D Forge Editor & Direct Map Baking
- Toggle between Monitor editing mode (`[F1]`) and Player mode, or preview in Third-Person (`[F4]`).
- Place objects from the Spawn Palette (`[F2]`), duplicate (`[C]`), delete immediately (`[Delete]`), snap to floor (`[Z]`) or surface (`[F]`), toggle rotation snap (`[G]`), rotate while holding `[Left Alt]`, and inspect/adjust object properties (`[V]`).
- Cycle single-player BSP sections directly in Forge Monitor mode with `[PgUp]` / `[PgDn]`.
- Bake self-contained Custom Edition (`v609`) or MCC (`v13`) `.map` files via Quick Save (`[F5]`) or `Esc -> SAVE MAP..`.

### Mission & Campaign Studio (`[F8]`)
- 9-tab studio (`MODE | MAP | TRG | AI | CAM | DRP | SND | BSP | HSC`) covering **Standard MP**, **Campaign**, **Firefight**, and **Zombies Survival** modes.
- Generates vanilla OpenCE-compatible HaloScript and `hmt ` HUD strings for Firefight waves, Zombies Survival stations (barricades, buyable doors, wall-buys, Mystery Box, Power Switch, Juggernog, Pack-a-Punch), and custom `.ofprofile` modes.
- Includes the Stock Campaign Mission Inspector (AI encounters, squads, spawns, firing positions, trigger volumes, HaloScript AST inspection/muting), Cutscene Visual Timeline (`[Alt+B]`), recorded dropship paths, and Stock Sound Browser (`SND`).

### World, Environment & Lightmap Studio (`[F7]`)
- 7-tab inspector (`SKY | FOG | SUN | LMAP | SND | WTHR | MATS`).
- Adjust sky, fog, sun azimuth/elevation with a live 3D sun gizmo, cloud drift/density, live rain and wind, BSP `senv` material swaps, and frost presets.
- Rebake terrain lightmaps with the OpenGL 4.5 GPU compute lightmapper (with CPU fallback), persistent BVH2 visibility, sky-tag indoor/outdoor radiosity matching on sky switches, soft multi-ray sun PCF shadows, hemisphere sky-visibility AO, interior lamp preservation, bilateral denoise, UV dilation, and `[Alt+L]` Before/After preview toggling, accessible directly from `[MAP SETTINGS]`, Escape Pause (`LIGHTMAP..`), Command Wheel, or `[F7]`.

### Cross-Map Tag Browser, Loose Tag Importers & Safe Tag GC (`[F9]`)
- Browse and import tags across `maps/`, `custom_maps/`, `mcc_maps/`, and loose `.ocetags` / HEK `tags/` folders (`OpenForge/tags/`, View 4) with full-tree media baking, stock deduplication, and automatic companion tag discovery for multi-part vehicles, weapons, and characters.
- Preview models (including multi-region/multi-shader vehicles), lights, effects, sounds, and skies in 3D before importing.
- Inspect live map tags against the CE/MCC tag budget bar, protect tags (`[K]`), inspect dependency closures (`[TAB]`) to delete items safely without breaking shared assets, export JSON/CSV GC reports (`[X]`), purge orphaned tags (`[P]`), replace/swap tags (`[R]`), and run 3-tier Garbage Collection with TagID-preserving `wind` tombstones.

### Precision Transform, Outliner, Variant Tuner & Co-Op Wiring
- **Transform & Group (`[T]`):** 3D RGB Axis Gizmo with viewport hover/click axis picking (`[1-3]` X/Y/Z lock, `[V]` World/Local, `[Shift+G]` Grid Snap, `[Shift+R]` Rotation Snap, live neighbor alignment guides), 64-step Undo/Redo including Undo-Delete (`[Ctrl+Z]` / `[Ctrl+Y]`), Multi-Select Group Move/Duplicate (`[M]`), Prefab Ghost preview, Camera Bookmarks (`[Ctrl+1..9]` / `[1..9]`), and rolling 5-minute Autosave with crash recovery.
- **Scene Outliner (`[O]`):** Filter scene objects (`ALL | PLACED | STOCK | LOCKED | VARIANTS`), jump to objects, toggle protective Locks, or delete unlocked objects.
- **Sandbox Variant Tuner (`[Alt+V]`):** Tune weapon fire rate, magazine/ammo capacity, spread, zoom, projectiles, vehicle speed/acceleration/seats, gravity, biped speed/jump, and light radius/tint.
- **Co-Op Permissions & Mission Wiring (`[F11]`):** Configure per-peer permissions (`Full / Build+Move / View-Only`), grab-lease conflict arbitration, host-only delete/bake protection, live environment sync, 1-click Switch-to-Door and Trigger-to-Squad wiring, and a per-map Pack-a-Punch Weapon Upgrade Matrix (`PAP MATRIX`).

### Vault, Tools & Preflight (`[F10]`)
- Manage `.ofpack` packs, symmetry (`[K]`) and multi-select (`[M]`) helpers, and run local preflight checks and campaign ZIP packaging before sharing a map.

### Asset Packs (`.ofpack`) & Script Profiles (`.ofprofile`)
- **Offline Asset Pack Compiler:** Run `OpenForge/tools/Launch_Asset_Pack_Compiler.bat` (or `openforge_pack_gui.py` / `openforge_pack.py`) to inspect Xbox/CE/PC/MCC `.map` files, extract tag dependency closures, strip stock Xbox base dependencies, deduplicate chunks, and produce Zstd-compressed `.ofpack` bundles.
- **Script Profiles (`[Alt+P]`):** Browse and install community templates from `OpenCE-Forge/OpenForge-Script-Hub` with SHA-256 and Ed25519 catalog verification, automatic Halo player profile author attribution, and `.ofprofile` export.

### Diagnostics & Crash Telemetry
- Writes rolling session logs to `OpenForge/logs/openforge_debug.log` and crash diagnostics/minidumps to `OpenForge/logs/crash_YYYYMMDD_HHMMSS.{txt,dmp}`, plus an in-game `[Ctrl+F8]` Debug HUD overlay.

---

## Controls & Hotkeys (Default Keyboard)

| Key | Action |
| --- | --- |
| `F1` | Toggle Forge Monitor / Player mode |
| `F2` | Open Object Spawn Palette |
| `F4` | Toggle Third-Person camera |
| `F5` | Quick Save / Bake map |
| `F6` | Toggle Vanilla Test Mode (`Ctrl+F6`: start from selected channel) |
| `F7` | Open World & Environment Studio (`Alt+L`: Before/After lightmap preview) |
| `F8` | Open Mission Studio (`Ctrl+F8`: Debug Telemetry HUD) |
| `F9` | Open Cross-Map Tag Browser & Live Tag Manager |
| `F10` | Open Vault, Tools & Preflight Studio |
| `F11` | Open Co-Op Permissions & Mission Wiring |
| `T` / `O` | Open Transform & Group / Scene Outliner |
| `Alt+V` | Open Sandbox Variant Tuner |
| `Alt+B` | Toggle Cutscene Visual Timeline |
| `Alt+P` | Open Community Script & Game-Mode Profile Hub |
| `Left Alt` (hold) | Rotate held object |
| `Z` | Snap held object to floor |
| `F` | Snap held object to surface |
| `G` | Toggle rotation snap |
| `V` | Object Options / Look Settings |
| `X` | Inspect hovered or grabbed campaign/mission point |
| `C` | Copy / duplicate object |
| `Delete` | Delete object immediately |
| `PgUp` / `PgDn` | Cycle single-player BSP section (in Forge Monitor mode) |
| `J` / `L` | Cycle 3D overlay layer presets / cross-reference link filters |
| `K` / `M` | Cycle symmetry / toggle multi-select on target object |

Bindings can be customized in-game and are stored in `OpenForge/openforge_controls.ini`.

---

## Building from Source (Windows)

OpenForge builds as a 32-bit x86 Windows binary (`i686-pc-windows-msvc`) using Clang/LLVM against the MSVC libraries and Windows SDK. You do not need the Xbox SDK.

### Prerequisites
- Visual Studio or Visual Studio Build Tools with the C++ workload (32-bit x86 MSVC libraries and Windows 10/11 SDK)
- LLVM (`clang`, `lld`, `llvm-objcopy`, `llvm-rc`) on `PATH`
- Python 3 and [Ninja](https://ninja-build.org/) on `PATH`
- Network connection on first configure to fetch SDL 3.4.16 into `build/windows/third_party`

### Build & Package Commands

```powershell
python configure.py --release --portable
ninja windows
python tools/package_openforge_release.py --both
```

- Outputs `build\windows\OpenForge.exe`, `build\windows\SDL3.dll`, `build\windows\OpenForge\`, and verified release ZIPs under `build\windows\`.
- `--release` disables debug assertions and builds a GUI subsystem executable (without `--release`, a debug console executable is built).
- `--portable` targets baseline x86-64/SSE2 instructions so the binary runs on any x86-64 PC (without `--portable`, `-march=native` targets only the build machine's CPU).

---

## Credits

See [CREDITS.md](CREDITS.md) (also available in-game from **Main Menu -> CREDITS** and shipped as `OpenForge/credits.md`) for full traced-to-origin provenance covering **Mota-lev (SutlabSol)** (OpenForge), **OpenCE**, **GulchCE**, **bnunu/halo-1**, **punpckhdq/halo**, all borrowed libraries under `port/third_party/`, community Halo specs (OpenSauce, Chimera, Invader, Halo PC Restored), artwork ([AUTHORS.md](AUTHORS.md)), fonts, voice audio, and word lists.

## Licence

OpenForge is free software licensed under the **GNU Affero General Public License v3.0 or later** (`AGPL-3.0-or-later`). See [LICENSE](LICENSE) for the full text.

- Earlier upstream commits and releases prior to OpenCE's AGPL transition remain under [CC0 1.0](LICENSES/CC0-1.0.txt) as documented in `LICENSES/`.
- Third-party libraries, fonts, and icons retain their own licenses in `port/third_party/`, `port/assets/fonts/`, `port/assets/icons/`, and `port/assets/text_filter/`.

## Disclaimer

OpenForge is an unofficial fan project. It is not endorsed by or affiliated with Microsoft, Xbox Game Studios, Halo Studios, Activision, or Bungie. Halo and Halo: Combat Evolved are trademarks of Microsoft Corporation; Halo © Microsoft Corporation. No game data is included; you must provide your own copy of the game.
