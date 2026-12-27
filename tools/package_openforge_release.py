#!/usr/bin/env python3
"""Packages Windows OpenForge release archives (side-by-side OpenCE add-on and standalone) with strict manifest verification."""

import argparse
import os
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD_WIN = ROOT / "build/windows"
VERSION_H = ROOT / "port/openforge/include/openforge_version.h"

FORBIDDEN_VANILLA_ROOT_FILES = {
    "OpenCE.exe",
    "halo.exe",
    "SDL3.dll",
    "brokers.txt",
    "masters.txt",
    "config.toml",
    "README.md",
    "LICENSE",
    "AUTHORS.md",
    "CREDITS.md",
    "credits.md",
    "openforge_markers.bin",
    "openforge.toml",
    "talking-timer.bin",
    "talking-timer-voice-LICENSE.txt",
}

FORBIDDEN_STANDALONE_ENTRIES = {
    "OpenCE.exe",
    "halo.exe",
    "config.toml",
    "openforge.toml",
    "OpenForge/openforge.toml",
}

FORBIDDEN_USER_PREFIXES = (
    "maps/",
    "custom_maps/",
    "mcc_maps/",
    "OpenForge/projects/",
    "OpenForge/cache/",
    "OpenForge/backups/",
    "OpenForge/exports/",
    "OpenForge/logs/",
    "OpenForge/maps/",
    "OpenForge/audio_imports/",
    "OpenForge/templates/",
)


def read_version() -> str:
    for line in VERSION_H.read_text(encoding="utf-8").splitlines():
        if "#define OPENFORGE_VERSION_STRING" in line:
            return line.split('"')[1]
    return "1.38.11"


def _resolve_core_inputs() -> tuple[Path, Path]:
    exe_path = BUILD_WIN / "OpenForge.exe"
    if not exe_path.is_file():
        raise FileNotFoundError(f"Missing required release binary: {exe_path}")

    markers = BUILD_WIN / "OpenForge/openforge_markers.bin"
    if not markers.is_file():
        markers = ROOT / "port/openforge/assets/openforge_markers.bin"
    if not markers.is_file():
        raise FileNotFoundError(f"Missing required markers binary: {markers}")
    return exe_path, markers


def _build_changelog_text() -> str:
    return (
        "New in v1.38.5:\n"
        "- FaberOnlineLite v5.18.1 Sync: bundled updated FaberOnlineLite.dll v5.18.1 (ABI v1 frozen, 694,272 bytes, SHA-256 e0e09606bd5c9b8a8a7d1428e6084603f20baf52eadd1f87fdfad0f740ddf017) with loader parity and window-state restore support\n\n"
        "New in v1.38.3:\n"
        "- Day/Night Cycle & Lightmaps (v1.38.1-v1.38.3): fixed reversed vertex-uncompress arguments causing sky/bitmap corruption, fixed opaque multi-map sky dome alpha blending (afn=1) and moon UV scaling in Keep-Sky mode, preserved all scnr->sky_references, upgraded fallback bitmap to 8x8 128-byte aligned, and eliminated stale static baked noon shadows in OF_DN_LIGHT_DARK_SUN_MOON across both GPU and offline CE bakes\n"
        "- Custom Edition & MCC Escape Pause Menu: added SAVE MAP.., LIGHTMAP.., and RETURN TO EDITOR entries on both Custom Edition and MCC campaign/MP pause menus, wired directly to forge_trigger_save_map_action(), openforge_pause_open_lightmaps(), and openforge_test_mode_toggle()\n"
        "- Monitor HUD Option B - Soft Visor Veil (v1.38.2): updated Blue & Yellow Monitor HUD overlays to ~72% opacity with smooth full-edge outer fade\n"
        "- Save Modal Chat Input Lock: blocked in-game chat from opening while typing a map name inside the Save Map modal\n"
        "- FaberOnline v5.7.3 Sangheili Elite Sync: upgraded body bone retargeting to hierarchical rest-pose delta matrices, added first-person Elite legs & arms (Option 2 native characters\\elite\\fp\\fp loader + Option 1 retargeted arms fallback), preserved death-cam Elite corpses, kept Monitor bip01 head & s_local_armor_active guards intact, and bundled FaberOnlineLite.dll v5.7.3 (ABI v1, 693,760 bytes, SHA-256 fb8a0271b3e44bddffd34a376094ae0062b5824d93610a7d22e52ef67764d212)\n\n"
        "New in v1.37.0:\n"
        "- Day/Night Dynamic Outdoor Fog & Atmosphere Sync: added openforge_dn_sample_fog() to smoothly match outdoor distance fog color, density, start, and opaque distances across dawn/noon/dusk/midnight for all 5 sky palettes in both Monitor live preview and baked vanilla CE v609 skies (while honoring explicit [F7] > FOG overrides)\n"
        "- Bake Lights Undo/Redo & 3D Axis-Lock Gizmo: wired [F7] Bake Lights (place, drag, move-to-camera, delete) into Ctrl+Z/Ctrl+Y undo history, added ESC drag cancellation, [Del] while holding a light, RGB 3D gizmo rendering, [1/2/3]/[0] axis-locked dragging, and HUD axis badge\n"
        "- Outliner ([O]) Direct Actions: enabled direct [V] edit (opens matching light/event/group member), [Del] undoable delete (including orphaned events & grouped weld-group deletion), and [L] lock/unlock toggles for Weld Groups right inside the Outliner\n"
        "- Event Studio ([V]) 3D Chain Arcs, Warning Beacons & Inline Auto-Import: upgraded event chains & door links to elevated parabolic 3D arrows, added red warning rings/crosses on unlinked door switches and amber diamonds on events with missing tags, and added an inline '! AUTO-IMPORT MISSING TAGS' row directly inside [V]\n"
        "- [F6] Test Mode Seamless Environment & Lightmap Restore: stashed GPU-rebaked lightmap pages in memory across [F6] Test Mode round-trips (falling back cleanly to rebake if geometry changed) and called openforge_env_apply_live() automatically after .ofproj studio loads\n"
        "- faber_social.c Warning Cleanup: removed remaining unused drawer-only symbols (s_online_total, s_online_players, s_online_player_count, s_requests, s_request_count, soc_border_box, red) and braced real_argb_color initializers so faber_social.c builds cleanly under -Wall -Wextra without touching FaberOnline [Alt+F1] overlay behavior\n\n"
        "New in v1.36.5:\n"
        "- Day/Night Live Preview & Lighting Polish: restored sbsp->default_lighting and invalidated cached object render states when switching to SKY ONLY or exiting preview, refreshed scenery lighting live whenever sun/moon intensity shifts (>4%), and anchored preview orbit ray clamping at mid-sky height so dawn/dusk lights sweep widely even under domed skyboxes\n"
        "- Lightmap Grading & Environment Studio Fixes: invalidated cached scenery lighting on all GPU lightmap flushes (including Color Grading/Exposure/Gamma edits without rebaking), fixed spotlight inner-cone wireframe color (red -> blue/cyan), aligned [F7] > LIGHTMAPS reset-to-stock row indices (adding CYCLE orbit azimuth/tilt defaults), fixed a -Wformat-security warning on light color presets, auto-synced base lightmaps when toggling Day/Night LIGHTING STYLE, and marked autosave dirty on Environment Studio edits\n"
        "- Preflight & Cleanup: updated [U] Preflight Day/Night check to report active lighting style and warn when Dark/Twilight base lightmaps have not been rebaked yet; removed dead #if 0 side SOCIAL drawer code from faber_social.c (keeping FaberOnline [Alt+F1] overlay, corner nameplate, chat, and heartbeats untouched)\n\n"
        "New in v1.36.4:\n"
        "- Day/Night Cycle v2.1 Fixes — True Great-Circle Sun/Moon Orbit: fixed the quaternion axis math in openforge_dn_build_orbit_antr_frames() and dn_build_rig_antr_frames() using Halo CE's exact conjugate basis matrix (with frame-to-frame SLERP sign continuity) so the sun rises East, crosses overhead, and sets West instead of circling on one side\n"
        "- Fixed Blank Yellow Sky & Invisible Discs: switched openforge_rt_create_a8r8g8b8_bitmap_tag() to hardware-swizzled POT textures (no _bitmap_linear_bit pixel-UV downscaling) and set schi map1 U-wrap with u_scale=v_scale=0.0 so the sky gradient, stars, clouds, sun, and moon render properly\n"
        "- Fixed Orbit Gizmo Red Circle & Visibility: switched the orbit arc & moon diamond from color_id 1 (red) to color_id 2 (blue/cyan) and gated the gizmo to only show while [F7] > CYCLE is open\n"
        "- Restored Dynamic Sun/Moon Lighting & Scenery Darkness: clamped preview lights and baked sun_rig_mach strictly INSIDE valid BSP clusters so Halo attaches them to real clusters, synced sbsp->default_lighting during live preview, restricted keep_interior_lamps to indoor surfaces only (fixing glowing halos under outdoor scenery), and invalidated cached object render states after lightmap rebakes\n"
        "- Split Sun Orbit Controls & Removed Side Social Tab: split [F7] > CYCLE row 7 into dedicated SUN ORBIT COMPASS (azimuth) and SUN ORBIT TILT rows (14 rows total), and removed the built-in vertical side SOCIAL tab & drawer (leaving FaberOnline's [Alt+F1] overlay, corner nameplate, and heartbeats untouched)\n\n"
        "New in v1.36.3:\n"
        "- Day/Night Cycle v2 — Fixed Transitional Sky & Visible Sun/Moon/Stars/Clouds: replaced the broken soso sky dome with an unlit two_sided V-clamped 'schi' shader (eliminating the blank yellow sky), set two_sided flags and inward winding on all sky layers so the Sun disc, Moon disc, Stars, and Clouds render cleanly, remapped the horizon LUT to v=0.50, and kept vertex UVs in [0,1] for lossless vertex compression\n"
        "- Real Moving Stock Sky Sun & Moon (KEEP MAP SKY + SUN): clones the map's active 'sky ' + 'mod2' + 'antr' to orbit the actual stock sun lens flare via an animated 'sun_orbit_mkr' node (plus an optional cratered Moon billboard on the opposite side) in both Monitor preview and baked CE v609 maps\n"
        "- Dark Base + Far-Reaching Orbiting Sun & Moon Dynamic Lighting: added the [F7] CYCLE 'LIGHTING STYLE' selector (DARK BASE + SUN/MOON, TWILIGHT BALANCED, SKY ONLY), fixed baked 'ligh' gel.yaw/roll/pitch_period divide-by-zero NaNs, upgraded to wide-reach omni Sun (+X) and dimmer Moon (-X) lights (radius 260..820, < 1000 for Modern Shadows), and added synchronized A-out/B-out power cross-fades so neither light bleeds up from underground\n\n"
        "New in v1.36.2:\n"
        "- [F6] Test Mode CE v609 Validation Fix: added openforge_validate_ce_map_file_ex() so launching Test Mode on Custom Edition maps (e.g., custom_maps/bloodgulch.map) validates against sibling resource maps (bitmaps/sounds/loc) instead of failing with 'map still requires external resource maps (0xE)'\n"
        "- Tag Cache Auto-Import for Zombies Survival & Firefight: starter kit placement now automatically loads cached_tags and imports required AI (actv), station (ctrl/mach/scen), and weapon tags live into the session, [F6] Test Mode ensures the Tag Cache is loaded before baking, stale donor paths fall back cleanly to the Tag Cache, and encounter squads fall back to of_bake_find_or_import_tag() so squads never bake with actor_variant = -1\n"
        "- Mission & Zombies Preflight Audit: raised OF_PREFLIGHT_MAX_CHECKS to 32 and extended [U] Preflight to audit active Mission Studio encounters and Zombies stations with 1-click [ENTER] Auto-Import from the Tag Cache\n\n"
        "New in v1.36.1:\n"
        "- FaberOnline v5.4.0 Sync: bundled FaberOnlineLite.dll v5.4.0 (690,688 bytes, SHA-256 032b289b0e50d40f9092d8cb401b9292845e0e8e0def1b795d58d014ab5d20e2; ABI v1 frozen, yields [Alt+F1] cleanly when HALO_FABERONLINE_HOST_OVERLAY=1 is set)\n"
        "- Unified Main-Menu Corner Nameplate: replaced the taller 2-line corner pill with the canonical slim single-line 236x34 horizontal MCC banner shared with FaberCE (6px corner margin, full-bleed nameplate art, readability scrim, 1px accent trim, 24x24 emblem, 20x20 MCC Rank Shield, and centered \"[CLAN] Gamertag\" text)\n"
        "- Faster Full-Length Social Heartbeats: raised faber_social.c jaddr buffer to 240 (e_jaddr 320), added map_name/gametype fields while hosting, and reset s_last_hb_ms on hosting transitions so Co-op Forge sessions appear/clear on halostats.cc within ~1 second\n\n"
        "New in v1.36.0:\n"
        "- 1-Click Dynamic Day/Night Cycle & Moving Sun ([F7] CYCLE tab): vanilla Halo CE v609 / OpenCE compatible self-contained sky dome, orbiting sun/moon rig, 60s–30m cycle lengths, 5 atmosphere palettes, and live Monitor Mode preview\n\n"
        "New in v1.35.3:\n"
        "- Tooling Bug Sweep & Polish: aligned openforge_pack.py inspect-project with real openforge_baker.c .ofproj prefixes (base=, map=, DEFAULT_EDIT|, OF_EVENT|, BAKE_LIGHT| vs global ENV_LIGHT|, TAG_REASSIGN_START|) and added real scnr largest-BSP size accounting + strict tag table bounds checking in validate-map\n"
        "- Missing-Tag Audit & Grab Hygiene: extended Outliner and [U] Preflight missing-tag audits (with 1-click Auto-Import) to cover Item/Vehicle events (item_tag_path / item_group_tag) and cleared any actively held object before opening [V] Properties from the Outliner\n"
        "- Legacy Autosave Recovery Polish: scanned legacy autosave fallback files for object/event/variant counts, clamped recovery scroll on [DEL] purge, and updated empty-backup modal messaging\n\n"
        "New in v1.35.2:\n"
        "- FaberSuite v5.3.2 Creator-Tool Parity: aligned OpenForge Social Drawer Guide shortcut to Profile (instead of Leaderboards) and updated the Remote Profile modal under OPENFORGE_BUILD to display Creator Studio metrics (Workshop, Co-Build Lobbies, .ofpack File Share, Studio Time) instead of competitive XP/medals/ranked wins\n"
        "- Bundled FaberOnlineLite.dll v5.3.2 (681,984 bytes, SHA-256 aa963e33384a5a5f05efc4e83ff2d0f8499156b5264e92ff06b096fd2c5881c3; FABER_LITE_ABI_VERSION remains 1U, no loader changes)\n\n"
        "New in v1.35.1:\n"
        "- Bug Sweep & Polish: fixed Backspace exiting Outliner [F] search and F key leaking into the search box, fixed [V] Properties grab leak & added Light jump-to-Lighting, cleared stale status lines across Outliner/[U] navigation, fixed Preflight cursor clamping & post-import status path overwrite, added full audit detail in the amber status bar\n"
        "- Autosave Hardening: added strict cross-map dirty-lock guard & legacy 3-slot fallback, guarded autosave tick/recovery off in Test Mode, deduplicated restored objects, added level-reset cleanup & scrollbar support for 10-slot recovery at all resolutions, and fixed compiler warnings under -Wall -Wextra\n"
        "- Array Duplicate & UI Clearance: guarded Array Duplicate & preview off on Event markers, marked autosave dirty after Scatter/Array spawns, and expanded UI clearance self-tests covering the 6-tab Outliner, 4-tab Studio modal, and 0-tab Recovery modal across 640x480..3840x2160\n\n"
        "New in v1.35.0:\n"
        "- Object Outliner & Tags [O]: upgraded to a 6-tab left-docked studio panel (ALL, PROPS, EVENTS, LIGHTS, INJECTED, GROUPS) with live [F] substring search, [S] sort (DISTANCE/NAME/SIZE/TYPE), STOCK vs INJECTED tag-size badges, .ofpack provenance, [P] orphan tag GC pruning, [ENTER] camera jump, [V] properties, [L] lock, and [DEL] delete\n"
        "- Self-Contained .map Preflight & 1-Click Auto-Import ([U] Tab 4): scrollable selectable audit rows checking injected packs/variants/lightmap pages, CE v609/MCC budget, dangling event chains, unlinked doors, and missing AI/dropship tags with [ENTER] Auto-Import from Tag Vault or [ENTER] Camera Jump\n"
        "- Precision Placement, Axis Lock Gizmo & Array Duplicate: extracted openforge_gizmo.c (WORLD/LOCAL X/Y/Z axis cycle), added [Shift+N] Surface Normal Align, and added Linear & Radial Ring Array Duplicate with live cyan wireframe ghost previews and single-undo compound spawns ([U] Tab 2 TOOLS)\n"
        "- Rolling 5-Slot .ofproj Autosave & Crash Recovery Modal: extracted openforge_autosave.c with forge.autosave_* config settings, dirty-generation gating, atomic temp-then-rename backups per sanitized map folder, injected tag manifest metadata, and upgraded Recovery modal ([ENTER] restore, [DEL] purge, [ESC] skip)\n"
        "- Developer, CI & Release Tooling: added tools/openforge_bump.py (SemVer sync), tools/openforge_sync_check.py (objcopy/Netcode v46/FaberCore/DLL audit), package_openforge_release.py --verify gate, openforge_pack.py inspect-project & validate-map commands, expanded GitHub Actions CI, and test_openforge_tooling.py harness coverage\n\n"
        "New in v1.34.3:\n"
        "- OpenCE 1.1.0b Post-Merge Polish: extended PC menu glyph focus highlight to Co-Op Forge (`coop_forge_list`) and synced Social nameplate tooltip text\n"
        "- Overlay & Modal Controller Shortcut Isolation: blocked `pc_menu_controller_button` and underlying menu button events while Faber Guide, Faber Social drawer/chat/profile modal, or OpenForge modals are open, routing B/Back cleanly to dismiss Social overlays\n"
        "- AMD Modern Soft Shadows Opt-In Override: added `display.modern_shadows_allow_amd_soft` (`HALO_MODERN_SHADOWS_ALLOW_AMD_SOFT`, default `false`) so AMD users can opt in to Modern Soft shadows without removing upstream's safe RX 7600 fallback\n\n"
        "New in v1.34.2:\n"
        "- Synced Engine Base to OpenCE 1.1.0a / 1.1.0b Hotfixes (`7cacd085`, 33 commits ahead of `f723d523`): controller shortcuts & device-aware menu/postgame prompts (#924, #935), active-camouflage fade for Modern shadows (#923), temporary AMD GPU clamping to Classic & Modern Hard shadows (#934), expanded MCC encounter squad/platoon capacity (#929), MCC BSP tangent frame reconstruction (#930), MCC Settings stale-edit fix (#926), MCC co-op hit-report damage flag 15 / kick-jump fix (#932), Android touch chat clearance & D-pad fixes (#922), and Android musl download mirror verification (#936)\n"
        "- Preserved OpenForge Edit Map tabs, F9/F6 Launchpad gating, Phase A/B/C Script Builder, Netcode v46 / FaberSuite v5.3.0 wire compatibility (0x80/0x08/0x10 !is_modded gating, Forge IDs 170/171, 0x4F460008, 12-arg p2p_set_game_listing, FaberCore extended settings receive), and bundled FaberOnlineLite.dll v5.3.0\n\n"
        "New in v1.34.1:\n"
        "- OpenCE 1.1.0 / FaberSuite v5.3.0 Netcode v46 Sync: advertised both FaberCore (0x80) and stock OpenCE (0x08) capabilities plus preview (0x10) with strict !is_modded gating on 0x08/0x10, updated p2p_set_game_listing to the 12-argument signature, added compile-time starting grenade offset checks (0x27/0x28), and accepted FaberCore v5.3.0 extended network_game settings records on clients\n"
        "- Co-Op Forge Distributed ID Relocation: moved Forge sync packets from 113/114 to 170/171 (outside NUMBER_OF_DISTRIBUTED_MESSAGES and clear of 94..95, 108..114, and 160..163) and bumped isolated Co-Op Forge protocol version to 0x4F460008\n"
        "- Bundled FaberOnlineLite.dll v5.3.0 (ABI v1 unchanged)\n\n"
        "New in v1.34.0:\n"
        "- Audio / Dialogue / FX & Camera Shake Event Type (`AUDIO / FX`): added dedicated guided controls for looping music (`sound_looping_start`/`set_alternate`/`stop`), impulse SFX (`sound_impulse_start`), Light/Medium/Heavy camera shakes (`player_effect_*`), explosive/particle FX bursts (`effect_new`), and scripted AI dialogue (`ai_conversation` with automatic cross-map `'snd!'`/`'lsnd'`/`'effe'` baking)\n"
        "- Multi-Action Fan-Out Chains & Shared Static Helpers: expanded event chaining up to 3 concurrent wake targets (`CHAIN TARGET 1/2/3`), unified mission startup into a single master `of_ev_boot` director, and extracted deduplicated `(script static void of_h_...)` helpers to slash HaloScript node usage\n"
        "- 3D Directional Link Arrows, 1-Click Mission Recipes & `[F8]` Test-Mode Event Debugger: added barbed 3D chain/door/teleport/waypoint arrows in the Forge viewport, 4 one-click multi-event recipes (`PELICAN + WARTHOG`, `HOLDOUT DEFENSE`, `SWITCH BREACH`, `BOSS ARENA`), and a live `[F8]` Test-Mode overlay showing HaloScript thread states, AI living counts, and trigger volume occupancy\n\n"
        "New in v1.33.0:\n"
        "- Campaign Dropship Choreography & Vehicle Drops: added live flight duration checks (`recording_time`), `vehicle_hover`, seat-clear synchronization (`vehicle_test_seat_list`), Pelican & Spirit side-by-side seat unloads (`p-riderl`/`p-riderr`, `cd-passengerl`/`cd-passengerr`), player lockouts (`unit_set_enterable_by_player`), and Pelican `VEHICLE DROP` (`unit_enter_vehicle` + `cargo` unload)\n"
        "- Crewed Vehicle AI & 4-Tier Difficulty Scaling: added `ai_vehicle_encounter` + `vehicle_load_magic` crewed vehicles (Warthog, Ghost, Banshee, Scorpion, Turret, or custom `'vehi'`), and per-difficulty Easy/Normal/Heroic/Legendary squad scaling (`game_difficulty_get_real`) with Major/Commander upgrades\n"
        "- Expanded AI Behaviors, Power-Locked Doors, Co-op Safety, Fades & Chapter Titles: added `ALLY FOLLOW`, `AMBUSH` (`ai_braindead`), `FACTION FIGHT`, `RETREAT`/`MIGRATE NEXT`, and `ERASE AI`; added interactive `'ctrl'` switches & power-locked doors (`device_set_power`, `device_get_position`), `REQUIRE ALL` co-op triggers (`volume_test_objects_all`) & `CO-OP GATHER` (`volume_teleport_players_not_inside`), `fade_out`/`fade_in` + `player_enable_input`, and native `'ustr'` + `cutscene_chapter_titles` cards with inline [V] title editing\n"
        "- Bundled FaberOnlineLite.dll v5.2.6 (ABI v1 unchanged)\n\n"
        "New in v1.32.0:\n"
        "- Script Builder AI & Tag Picker ([V] Event Menu): replaced broken stock actor paths with verified retail Halo 1 paths, added dynamic cross-source resolution ([IN MAP] -> OpenForge/tags -> .ofpack -> installed maps), added a unified small-font [V] Tag Picker with source filters & 1-click Live Session Import, and wired custom AI/dropship/item cross-map baking into .ofproj & vanilla OpenCE scenarios\n"
        "- Bundled FaberOnlineLite.dll v5.2.5 (ABI v1 unchanged)\n\n"
        "New in v1.31.2:\n"
        "- Built-In Overlay Launchpad Gating: when launched by FaberOnline with HALO_EXTERNAL_LAUNCHPAD=1 and HALO_FABERLIVE_OVERLAY unset, F9 now opens the built-in Guide Blade cleanly while F6 on the Main Menu returns to FaberOnline (preserving in-game F6 Test Mode)\n"
        "- Cosmetics File Metadata Sync & FaberOnlineLite v5.2.4: preserved HALO_FABER_COSMETICS_FILE clan tag fallback and country metadata alongside FaberOnlineLite.dll sign-in/cosmetics, and updated bundled FaberOnlineLite.dll to v5.2.4 (ABI v1 unchanged)\n\n"
        "New in v1.31.1:\n"
        "- Bake Light Grab Controls & Scroll Fix: fixed mouse wheel scroll capture while holding a Bake Light, added [Scroll] hold distance, [Shift+Scroll] radius, [Shift+Q/E] intensity without Monitor vertical flight interference, [Ctrl+Scroll] spotlight cone angle, [V] aim direction, and live pill-bar readouts\n"
        "- Live Light Drag Preview: moving or adjusting a held Spotlight or Point Light now triggers throttled silent fast-preview GPU dirty-page lightmap rebakes in real time and commits a final clean dirty-region rebake on placement\n"
        "- Expanded Monitor Visor HUD Overlay: widened the 343 Spark / Sentinel optical visor lens ring radii (0.600..0.650, wash end 0.704) while keeping all HUD corners clear\n\n"
        "New in v1.31.0:\n"
        "- Edit Map Campaign & Multiplayer Tabs: added the XBOX/CE/MCC Campaign & Multiplayer category tab bar directly to Edit Map so solo Forge creators can pick Campaign or Multiplayer maps across all three formats\n"
        "- Upgraded Spotlight & Lightmap Engine ([F7] Environment Studio): added immediate GPU auto-rebake when placing/editing/releasing Bake Lights (including selective dirty-page rebaking), fixed spotlight vector normalization and fallback direction across CPU/GPU/gizmo, exposed per-light Color Presets, Intensity, Radius, Spotlight Cone Angle (`Shift+Scroll` in grab), Soft Shadow/Penumbra Radius, Directional shadows, and Move/Aim to Camera\n"
        "- True 1-Bounce GI, Emissives & Wavelet Denoising: added BVH closest-hit colored 1-bounce Global Illumination, negative-RGB emissive BSP panels, Edge-Avoiding A-Trous Wavelet denoising, windowed inverse-square light falloff with soft-knee highlight compression, exact-barycentric G-buffer priority, and Bayer 4x4 ordered-dithered DXT1 compression\n\n"
        "New in v1.30.0:\n"
        "- Synced Engine Base to Latest OpenCE (f723d523, network v46 / capabilities v45-46): merged 68 upstream commits including lobby status/map voting updates, 4x HUD texture upscaling, mod picture/sound fixes, custom map loading & shader updates, and driver threading improvements\n"
        "- OpenForge Standalone Preservation & Protocol Isolation: kept standalone OpenForge.exe (no legacy halo.exe/OpenCE.exe rename), preserved OpenForge & Social menus cleanly across menus.json and network_chat.c, updated updater paths for OpenForge.exe, and bumped Co-Op Forge isolated protocol version to 0x4F460007 (advertising OpenForge version cleanly while Test Map switches dynamically to OpenCE v44/v46)\n\n"
        "New in v1.29.0:\n"
        "- Guided Event Marker & Auto-Script System: place a single EVENTS marker, pick from 8 guided Event Types (Trigger Zone, AI Encounter, Firefight Wave, Dropship, Door/Switch, Objective/Nav, Cutscene/Flow, Item/Vehicle) in a compact small-font [V] menu with auto-generated editable names, welded marker kits, [C] Copy child auto-inheritance, live HaloScript preview, and vanilla OpenCE v609 compilation across SP/Co-op, Multiplayer (host-guarded AI), and Firefight\n\n"
        "New in v1.28.8:\n"
        "- Linux Map Validator Link Fix: added debug_realloc/debug_malloc/debug_free allocator shims to tools/map_validate.c so build/linux/map_validate links cleanly in Ubuntu Linux CI\n\n"
        "New in v1.28.7:\n"
        "- Linux Map Validator Fix: updated tools/map_validate.c memory_file_read to 64-bit cache_file_read_proc offsets so Ubuntu Linux CI builds and links cleanly end-to-end\n\n"
        "New in v1.28.6:\n"
        "- Linux Build & Cross-Platform Symbol Guard Fixes: moved 64-bit stream seek/tell helpers into ocem_codecs.c to avoid strict-ANSI off_t errors in custom_edition_cache.c and guarded OpenForge-only engine/UI hooks under OPENFORGE_BUILD / faber_game_hooks.h\n\n"
        "New in v1.28.5:\n"
        "- Windows CI LTO Link Fix & CI Hardening: linked COFF weak fallback unit msvc_comdat.c after all COMDAT producers in windows_build.py so -flto=full --pgo=off links cleanly without duplicate _collision_test_line symbols, pinned all GitHub Actions in build.yml to commit SHAs, and added OCEM self-tests, security pytest, and a Linux build job\n"
        "- Fork-Agnostic Faber Game Hooks & Thread Safety: decoupled port/linux/game/faber_*.c from OpenForge internals behind faber_game_hooks.h (ABI v1 with fail-safe defaults) and guarded s_lite_armor_resp async lobby armor transfers with a Win32 critical section and bounded copy\n\n"
        "New in v1.28.4:\n"
        "- Security Hardening & Cross-Platform Build Fixes: rejected cyclic OBVH nodes in ocem_bvh_unpack, capped Chimera Zstd/zlib & Opus audio decompression buffers against wrap/OOM bombs, guarded BC decode dimensions & texture output pointer, failed closed on out-of-range Co-Op Forge machine indices, hardened marker/pack NaN & path checks, enforced HTTPS-only API URLs, removed unqualified DLL search-order fallback in faber_lite_loader, and fixed Linux/Android/Web faberlite_sdk & OpenForge symbol guards\n\n"
        "New in v1.28.3:\n"
        "- Release Hygiene & Test Portability: synced README Co-Op Forge protocol version (0x4F460006), made external .ocemu sample path env-configurable via OPENFORGE_TEST_OCEMU in test_ocem_container.py, and shipped verified --release --portable Windows x86 archives with FaberOnlineLite.dll v5.2.1\n\n"
        "New in v1.28.2:\n"
        "- FaberOnline & HaloStats v5.2.1 Sync: updated bundled FaberOnlineLite.dll runtime & loader initialization cleanup/hub sign-in verification, signed GET /api/social?action=poll and action=profile requests with Content-Type omission & percent-encoded query args, and #Room chat channel (/room <slug>) & UI drawer card clamping\n"
        "- Armor Profile Load & Expat Build Fixes: initialized armor defaults before applying profile lines to prevent later overrides, clamped armor serialization lengths, and defined -DXML_STATIC across Expat/Windows platform objects to eliminate LNK4217 warnings\n\n"
        "New in v1.28.1:\n"
        "- Bug Sweep & Stability Fixes: fixed CE map transcoder/validator upper-bound and 64-bit size checks, .ofproj atomic backup/CRC sequencing, dynamic schema DFS stacks, Tag GC tombstone overlap/pointer checks, MCC HUD meter flag offsets & cloned bitmaps, MCC sound permutation reader, runtime FindClose handle leaks, Main Menu teardown & Test Mode F6 re-entry guard, multi-BSP Environment Studio baseline recapture, Forge history locked-delete & copied-volume resets, social text bounds measurement, and in-place UI text truncation aliasing\n"
        "- Zero Warnings & Code Hygiene: eliminated all compiler warnings across OpenForge C modules, added standalone regression harness tests (test_openforge_bug_sweep.py), and cleaned stale AI milestone/banner comments with verified zero code changes\n\n"
        "New in v1.28.0:\n"
        "- Full OCEM v2 (.ocem / .ocemu) Runtime Parity: ported OBVH 1:1 quantized BVH2 collision (raycasts, pill sweeps, sphere & collision features), OMDL quantized high-poly model geometry, OEXT sidecar extensions (MODEL_RIG extended node palettes & SHADER_PBR materials including Mantle CS Slot 6 Lightmaps across all 3 environment lightmap bind sites), OTEX dynamic texture page streaming & BCn/RGBA decoding, OAUD Opus/PCM audio pages, STOCK_DEDUP BLAKE2b verification, HI_RES_LM_UV OMSH unpacking, and standalone ocem_verify_test validation\n\n"
        "New in v1.27.0:\n"
        "- Uniform FaberOnline v5.1.0+ & FaberCE Parity: integrated the canonical frozen FaberOnlineLite SDK (port/faberlite_sdk/), Hub/Overlay suppression and launchpad exit gates (HALO_FABERLIVE_OVERLAY=1, HALO_EXTERNAL_LAUNCHPAD=1, HALO_UPDATE_AUTO=false, HALO_DISABLE_SELF_UPDATE=1), Settings > Edit Profile > SOCIAL menu tab, and uniform config.toml/environment keys (social.*, stats.*, display.nameplate_*)\n"
        "- In-Game Social Roster, Unified Chat & Service Record Modal: ported the collapsible S O C I A L drawer (Friends/Online/Lobby/Requests, presence heartbeat, invite toasts, remote profile inspect), unified [G]/[C]/[F] channels into HUD chat ([U] outside Monitor Mode, /g /c /f), and synchronized lobby biped/armor cosmetics while preserving OpenForge's F6-F9, U, I, F10 screenshot, F11 fullscreen, and F12 hotkeys\n\n"
        "New in v1.26.1:\n"
        "- Larger Monitor Optical Visor HUD (+20%) & Clean Monitor Corner: enlarged the dual-arc optical lens overlay radii by 20%, hid the stock shield and health bars in Monitor mode while keeping radar visible, and moved the Forge Counter & Map Cache box up into the top-right slot\n"
        "- Vault/Preflight ([U]) & Co-Op Wiring ([I]) Rebinds + Compact Studio Layout: rebound [F10]->[U] (preserving F10 screenshots) and [F11]->[I] (preserving F11 fullscreen) with chat/console typing guards, and gave the Vault, Tools & Preflight Studio the compact [F7] left-docked panel layout with full readable tabs and centered text\n"
        "- [F3] Map Options Alignment, Sentinel Shield & Co-Op Avatar Sync: fixed optical vertical centering and row/arrow spacing across [F3] and Monitor Avatar modals, hid the Sentinel plasma shield cleanly in world and turntable previews, and added 2-player Co-Op Monitor Avatar sync\n\n"
        "New in v1.26.0:\n"
        "- OCEM OMSH GPU Mesh & Stripped BSP Rendering: added quantized 20-byte vertex unpacking, octahedral normal/tangent reconstruction, HWM delta-ULEB128 triangle decoding, resident static chunk GPU rendering via OCEM_STATIC_TRIANGLE_BUFFER_SENTINEL with frustum culling & profile-aware LOD, clean stripped-BSP handling without corrupting vanilla maps, and profile-gated lightmap validation (256 Universal / 512 PC UNLIMITED)\n\n"
        "New in v1.25.0:\n"
        "- OCEM v1/v2 & OCEMU Container Support: added profile-gated .ocem (Universal: 64 MiB tag cache, 768 MiB container, 524k tris) and .ocemu (PC UNLIMITED: 512 MiB tag cache, 1024 MiB local container, 4.19M tris) container probing, 48-byte TOC parsing with Zstd/BLAKE2b-64 verification, virtual TAG_META / stripped BSP_META routing, lazy virtual tag-cache commitment, Chimera Zstd decompression, and OCEMU-only 32,767-node / 1,024-script HaloScript limits while preserving vanilla OpenCE compatibility\n\n"
        "New in v1.24.1:\n"
        "- High-Res Halo-Style Monitor Optical Visor HUD: replaced the low-res pixel fallback with smooth 1920x1080 anti-aliased optical lens PNG overlays (monitor_hud_blue.png & monitor_hud_yellow.png) featuring graduation ticks, inner filament arcs, outer housing brackets, and tighter circular radii that stay completely clear of the radar, health/shield meters, ammo, and Forge cache counter\n"
        "- Consolidated Monitor Avatar & CE Menu Styling: removed the duplicate Sentinel Major variant (keeping 343 Guilty Spark & Forerunner Sentinel) and restyled FORGE MONITOR AVATAR and [F3] FORGE MAP OPTIONS using real Halo CE pause/row assets at the compact Map Cache font scale\n\n"
        "New in v1.24.0:\n"
        "- Synced Engine Base to OpenCE 1.0.9 (eb443518, build-567): added network version 45 feature negotiation (maintaining v43/v44 crossplay), PCSS Modern Soft shadows & faster shadow precache/loading progress, NVIDIA flashlight shadow fix, optional SDR/HDR Bloom, configurable Draw Distance, expanded energy sword glow pools, Enemy Vehicle Entry, LAN Connect via IP, Kill/Killing Spree/Join-Leave chat notices, Restart Game CE gametype fix, and upstream #793 sidecar bugfixes\n"
        "- OpenForge Integration Guards: kept static C89 compatibility in network_client_manager.c under runtime network versioning, protected Co-Op Forge network versions from vanilla join-feature masks, ordered world Bloom cleanly before the optical visor HUD overlay, and preserved all OpenForge v1.23.0 & FaberOnline v5.1.0 features\n\n"
        "New in v1.23.0:\n"
        "- Compact Mission Studio ([F8]): matched the left-docked small-font scale and readable full-word tabs/sub-tabs/rows of [F7], added mouse clicks on all tabs/sub-tabs/rows, direct [1-4] sub-tab keys, and fixed [J] 3D layer cycling while Mission Studio is open\n"
        "- Selectable Monitor Avatars & Stock Sentinel Extraction: added 343 Guilty Spark, Forerunner Sentinel, and Sentinel Major (Gold) avatars extracted from player-owned campaign maps, with a docked 3D preview card in [F3], a dedicated two-column FORGE MONITOR AVATAR gallery, Settings -> Forge Pad controls, and console commands\n"
        "- Monitor Optical Visor HUD Overlay: procedural Halo 3-style dual-arc side optical visor HUD (cyan-blue for 343 Guilty Spark, amber-yellow for Sentinels, or customizable) rendered behind all HUD elements and Forge menus in Monitor mode\n\n"
        "New in v1.22.0:\n"
        "- FaberOnline v5.1.0 Spartan-II & Sangheili Elite Biped Sync: synced frozen FaberOnlineLite ABI v1 SDK, ARMOR: profile/customizer persistence, and client-side render-time Spartan/Elite substitution with 19->26 bone remapping\n"
        "- Automatic Xbox Elite Donor Extraction: extracts Sangheili Elite & SpecOps .ocetags locally from player-owned campaign maps (b40/a30/a50/a10/b30/c40) cleanly across OpenForge and SharedForge\n"
        "- Team vs. FFA Colors & Peer Biped Sync: preserves Red/Blue team colors in team modes while applying full custom primary/secondary/visor colors in FFA/Co-Op/Forge, and syncs multiplayer peers via FaberOnlineLite or halostats.cc\n\n"
        "New in v1.21.4:\n"
        "- Standard FaberOnline Corner Nameplate: replaced the plain main-menu text pill with the full 4:1 corner nameplate card (artwork, emblem, clan/gamertag, visor accent, and click/[Alt+F1] overlay shortcut), honoring NAMEPLATE_CORNER across both standalone and Hub-managed launches\n"
        "- Scoreboard Nameplate Polish: centered the 4:1 card above the scoreboard and removed the floating out-of-bounds row emblem icon\n\n"
        "New in v1.21.3:\n"
        "- Compact Environment Studio ([F7]): matched the Map Cache window's crisp small font scale, anchored the panel neatly on the left side with generous viewport clearance, expanded tab/label/subbar/footer text to full words, and optically centered text inside every button, header, subbar, row, status, and footer box\n\n"
        "New in v1.21.2:\n"
        "- Campaign Forge Crash Fix: resolved a NULL-pointer crash in campaign pause menu box resizing after OpenForge injects pause buttons\n"
        "- External Vehicle Models, Effects & Driving: fixed donor budget saturation across multi-vehicle imports (deduplicating shared dependencies and raising budgets), converted scex->schi shaders, enabled multi-page (>8) particle sprite batches on Xbox base maps, eliminated empty model part / EOF bitmap asserts, fixed baker unit.seats offset (+0x2E4) across all baker paths, and enabled [F6] Test Mode driving/flight for baked Wraiths, Phantoms, Pelicans, and Dropships\n"
        "- Environment Studio Reversible Baselines: seeded sliders from captured stock map baselines, isolated per-sky fog/sun baselines, restored dynamic shadows & weather/wind/rain rates when overrides turn off, added auto-clear when sliders return to stock, and added [Enter] per-slider revert to stock\n"
        "- FaberOnline Nameplate Rendering: fixed vertical aspect squish by preserving 4:1 proportions cleanly above the scoreboard with graduated readability scrim, properly scaled text, and fixed COUNTRY:0 suffix parsing\n\n"
        "New in v1.21.1:\n"
        "- Real Mesh-Triangle Structure Shadows (GPU BVH): upgrades the GPU compute lightmapper BVH to trace exact solid world-space mesh triangles from placed Forge scenery, machines, and controls instead of coarse bounding boxes (filtering stripped/transparent glass & decal shaders, with safe per-object caps and proxy fallback)\n"
        "- Goal 1-5 Lightmapper & UI Polish Fixes: [F7 -> SUN] rebakes now update active sky-radiosity suns, [F7 -> LMAP] preserves manual blend strength, CE .map saves sync sky-switched dynamic normals, multi-entry lightmap pages merge cleanly, GLSL safe_norm avoids NaN normals, Nudge rotations wrap cleanly, and the Escape Pause Menu LIGHTMAP button no longer double-shifts\n\n"
        "New in v1.21.0:\n"
        "- OpenGL 4.5 Compute Lightmapper: replaces slow CPU raycasting with a GPU compute pipeline, cached flat BVH2, persistent per-page UV G-buffers, normal-aware bilateral denoising, and UV gutter dilation (with automatic CPU fallback when compute is unavailable)\n"
        "- Sky-Radiosity Auto-Relightmapping: switching sky tags automatically extracts indoor/outdoor ambient radiosity, directional sky lights, spread angles, and dynamic object radiosity normals so the BSP matches the new sky\n"
        "- Forge Menu Lightmap Buttons: added dedicated LIGHTMAP / REBAKE entries directly inside [MAP SETTINGS], the Escape Pause Menu, and the [F11] Command Wheel\n\n"
        "New in v1.20.0:\n"
        "- Dedicated Forge Network Channel (108/109): moves Co-Op Forge synchronization off text chat onto dedicated reliable stream messages so normal multiplayer chat stays clean and completely decoupled\n"
        "- Live Physics, Weld Group & Respawn Sync (!FXP): broadcasts and restores Phased/Fixed physics, Weld Groups (1..16), gametype filters, and respawn timers across host and peers in real time\n"
        "- Co-Op Rate Limits & Respawned Biped Guard: adds per-peer token-bucket limits on transforms/mutations and prevents reused object datums from overwriting respawned player biped definitions\n"
        "- Asset-Free C Test Harnesses: added `forge_editor`, `forge_network`, and `forge_sidecar` pytest suites with mutation controls covering editor math, 108/109 wire contracts, rate limiting, CRC32 rollback, and `.txt` sidecar playback\n\n"
        "New in v1.19.0:\n"
        "- Atomic Saves & Corruption Recovery: writes `.ofproj`, baked `.map`, and `.txt` sidecar saves safely via `.tmp` + `.prev` backups with `FormatVersion=2` CRC32 verification and automatic rollback to `.prev` if a file is truncated\n"
        "- Vanilla Sidecar Playback (`custom_maps/*.txt`): plays standalone `.txt` sidecars directly from Multiplayer & Forge map lists on Xbox, Custom Edition, and MCC base maps using active map tags\n"
        "- Export Vanilla Sidecar (`.txt`): added `[TAB] EXPORT VANILLA SIDECAR (.TXT)` in the Save modal and `[F3]` Map Options to export lightweight `custom_maps/<name>.txt` sidecars cleanly\n\n"
        "New in v1.18.0:\n"
        "- Phased & Fixed Physics Modes: Phased objects pass cleanly through walls, floors, and players while staying grabbable by the Monitor; Fixed objects stay suspended in place\n"
        "- Precision Nudge Mode ([N]): fine micro-positioning from 0.01u to 0.25u ([TAB/H]), switch World/Camera axes ([V]), toggle 1 deg / 5 deg rotation ([B]), and step with Arrow keys or [Q]/[E] (hold Shift to rotate)\n"
        "- In-Hand Stamp-Place & Held Facing: press [C] while holding an object or weld group to stamp a copy in place while keeping the original in hand; held objects now stay World Locked by default\n"
        "- Weld Groups (1..16): group pieces via Object Properties or [Ctrl+G] / [Ctrl+Shift+G] to move, rotate, copy, and delete welded structures together\n"
        "- Canvas Mode & Map Options ([F3]): configure Hold-to-Delete (0.5s with reticle progress bar), Held Facing, Min/Max Grab Range, Item Unbury for weapons/equipment, and two-step Clear All Stock Objects\n\n"
        "New in v1.17.1:\n"
        "- Editor Input Isolation: suppresses Forge flight, hotkeys, mouse look, and held timers whenever the Pause Menu, In-Game Chat, or Dev Console is active, preventing click-through on close\n"
        "- Engine Cleanup & Cross-Map Fallbacks: cleans up attached lights and effects immediately on object deletion, preserves dropped item ownership, and adds cross-map grip, first-person animation, and melee fallbacks\n"
        "- Donor Tag-Table & Memory Hardening: unifies runtime tag table registration, caches resolved definition indices per live instance, enforces 96 MiB physical / 64 MiB heap donor budgets, frees all donor GPU/audio resources on map unload, and adds safe donor-only flyable Pelican/Spirit/Wraith tuning\n\n"
        "New in v1.17.0:\n"
        "- FaberOnline v4.4.0 & Season 3 (The Silent Foundry) Sync: bundled updated FaberOnlineLite.dll v4.4.0 (ABI v1 unchanged) with WSKIN_ID, ASKIN_ID, WSKIN_ENABLED, and ASKIN_ENABLED support across both Hub-managed and standalone Lite modes\n"
        "- Client-Side Weapon & Armor Skin Shader Pass: applies the 16 canonical Season 3 weapon skins and 16 armor coatings purely visually to local player 0's first-person weapon, first-person hands, third-person Spartan model, and held third-person weapon with zero .map or retail netcode changes\n"
        "- Local Scoreboard Skin Swatches & Opt-Outs: added W/A split swatch badges on the local FaberOnline scoreboard card plus display.weapon_skins (HALO_COSMETICS_WSKINS) and display.armor_skins (HALO_COSMETICS_ASKINS) settings\n\n"
        "New in v1.16.0:\n"
        "- FaberOnline v4.3.0 & FaberOnlineLite.dll v4.3.0 Sync: bundled updated v4.3.0 Lite DLL (ABI v1 unchanged) parsing FX_ID, VISOR_ENABLED, and FX_ENABLED across both Hub-managed and standalone Lite modes\n"
        "- Client-Side Mythic Armor Effects (FX_ID:0..15): renders procedural radial-glow particles anchored to your local Spartan head, spine, or aura in third-person views (line-of-sight occluded via collision_test_line, hidden in first-person <0.45u and cinematics) plus an active FX glow badge on the local scoreboard card\n"
        "- Cosmetic Opt-Out Toggles: added display.custom_visors (HALO_COSMETICS_VISORS) and display.armor_effects (HALO_COSMETICS_ARMOR_FX) alongside FaberOnline's VISOR_ENABLED / FX_ENABLED flags to gate visor shader/card sheen and armor particle rendering locally\n\n"
        "New in v1.15.0:\n"
        "- FaberOnline v4.2.0 & Season 2 Cosmetics Sync: updated FaberOnlineLite.dll v4.2.0 and frozen Lite SDK shim with fl_loader_get_extra_cosmetic() support (ABI v1 unchanged; zero pre-bundled PNGs)\n"
        "- 196 Emblems & Season 2 Nameplates (np_157..np_180): expanded foreground emblem bounds from 164 to 196 across dynamic 1024x832 (16x13) atlases and synced Season 2 nameplates on demand\n"
        "- 16 Custom Visor Styles (VISOR_STYLE:0..15): parses VISOR_STYLE in both Hub-managed and standalone Lite modes, renders local third-person Spartan helmet visor tints, and adds the visor-sheen accent strip to the local scoreboard card and Main Menu [Alt+F1] pill\n\n"
        "New in v1.14.5:\n"
        "- Bug Sweep & UX Polish: guarded HALO_EXTERNAL_LAUNCHPAD F9/F6 exit so it never kills active in-game Forge sessions or Main Menu modals (keeping F6 Test Mode and F9 Tag Browser working normally); fed real clamped delta time into Main Menu modals so Credits auto-scroll & hold-scroll run identically across refresh rates\n"
        "- Modal Input & SharedForge Pack Path Polish: blocked pointer click-through behind Main Menu Asset Packs / Script Profiles / Tag Browser modals, prevented frame-1 held-key misfires on opening modals, dynamically clamped Credits visible rows, routed catalog.json installs through openforge_shared_root()/packs, added gamepad & mouse-wheel support to Asset Packs and Script Profiles, and replaced raw GetAsyncKeyState(VK_MENU) with focus-aware forge_key_state\n\n"
        "New in v1.14.4:\n"
        "- Bug Sweep & Polish: isolated HALO_JOIN_INVITE P2P target matching from unrelated LAN broadcasts and filtered HALO_JOIN_ADDR candidates by target IPv4 with NAT fallback; added a top-left Main Menu connecting banner with [ESC] cancel, cleaned up direct-join/client state on abort and lobby entry, and validated hostnames before blocking DNS resolution\n"
        "- FaberOnline & Cosmetics Polish: closed async cosmetics download race, waited cleanly before unloading FaberOnlineLite.dll at shutdown, retried deferred bitmap-slot registrations automatically, prevented stuck Main Menu pill hover states, and refined pill/badge layout\n\n"
        "New in v1.14.3:\n"
        "- Synced FaberOnlineLite.dll v4.0.0: updated bundled Lite DLL alongside OpenForge.exe with full frozen ABI v1 compatibility\n"
        "- 1-Click Startup Join Support (HALO_JOIN_ADDR / HALO_JOIN_INVITE): automatically discovers direct-IP hosts and joins P2P invite codes/links cleanly when launched from FaberOnline v4.0.0's Lobbies browser or Fireteam launch sync, while leaving normal standalone launches unchanged\n\n"
        "New in v1.14.2:\n"
        "- Main Menu [Alt+F1] FABERONLINE Pill: displays your active gamertag and live emblem when signed into FaberOnlineLite.dll v3.2.0 (or Sign In / Offline when signed out), opens the in-game Lite Overlay on click, and hides completely under HALO_FABERLIVE_OVERLAY=1\n"
        "- Local Scoreboard Nameplate & Emblem Rendering: resolves local player cosmetics non-blockingly from FaberOnlineLite.dll's on-demand cache or HALO_FABER_COSMETICS_DIR/HALO_FABER_COSMETICS_FILE, renders the 64x64 18-color composited emblem and nameplate banner above the scoreboard without modifying retail scoreboard packets, and updates live via on_cosmetics_updated\n"
        "- Updated FaberOnlineLite.dll v3.2.0: bundled updated v3.2.0 Lite DLL in OpenForge-windows-standalone.zip with the in-game overlay and on-demand cosmetic cache\n\n"
        "New in v1.14.1:\n"
        "- Bug Sweep & Polish: protected side-by-side vanilla OpenCE root files during self-updater rollbacks, enforced strict SemVer release/asset validation with OpenForge branding and complete .old cleanup, hardened Directory Auto-Migrator file-vs-directory and internal state handling, released mouse capture cleanly when opening the [F1]/[Alt+F1] FaberOnline Guide, enforced TLS 1.2/1.3 + JSON sanitization in telemetry, trimmed trailing slashes in HALO_DATA_ROOT/HALO_FORGE_SHARED_ROOT, and validated synced FaberOnline gamertags with player_name_valid\n\n"
        "New in v1.14.0:\n"
        "- FaberOnline v3.0.0 Lite SDK Integration (FaberOnlineLite.dll): loads FaberOnlineLite.dll on demand when launched standalone for [F1] Main Menu / [Alt+F1] in-game Guide, Account sync, and telemetry while running 100% cleanly offline when signed out or when the DLL is absent; stays dormant under FaberOnline (HALO_FABERLIVE_OVERLAY=1) and forwards [Alt+F1] overlay events to the host hub\n"
        "- SharedForge Interoperability & Profile/Binary-I/O Fixes: shares SharedForge (packs/, xbox_cache/, stock_index_v1.bin) via HALO_FORGE_SHARED_ROOT when hosted while cleanly falling back to OpenForge/ standalone; enforces strict standalone map-root precedence (HALO_DATA_ROOT -> <exe_dir>\\maps -> GAME MAPS fallback), O_BINARY file flags, synchronous profile writes, and FaberOnline gamertag profile sync\n"
        "- GitHub Self-Updater Targeting SutlabSol/OpenForge: checks SemVer releases with OpenForge-windows-standalone.zip, honors HALO_UPDATE_AUTO=false and HALO_DISABLE_SELF_UPDATE=1, supports nested OpenForge/ updates, and protects sibling vanilla OpenCE files when co-located\n"
        "- Standalone Directory Auto-Migrator: automatically migrates legacy OpenForge_data/ and stray root packs/*.ofpack into OpenForge/ at startup using atomic MoveFileExA (with cross-volume verification), collision backups (*.pre_v2.bak), OpenForge/layout_version.txt, and OpenForge/migration_v2.log while never modifying HALO_DATA_ROOT or existing projects/maps/saves\n\n"
        "New in v1.13.0:\n"
        "- Main Menu Credits & Provenance Viewer: added a Main Menu CREDITS button with category tabs (All Credits, Core & Halo, Libraries, Art & Audio), smooth auto-scroll, and keyboard/gamepad/mouse-wheel scrolling\n"
        "- Traced Author Attribution (CREDITS.md & OpenForge/credits.md): traced OpenForge, OpenCE, GulchCE, bnunu/halo-1, punpckhdq/halo, vendored third-party libraries (zstd, bcdec, stb_vorbis, stb_truetype, zlib, tomlc17, monocypher, SDL3, musl-math, expat, opus, kcp, mbedtls, miniupnpc, jsmn, SMAA, GT7, LZMA, DualSense/TriggerEffectGenerator), community Halo reverse-engineering specs (OpenSauce, Chimera, Invader, Halo PC Restored), artwork, fonts, voice clips, and word lists back to their original authors and exact modules\n\n"
        "New in v1.12.0:\n"
        "- Synced Engine Base to OpenCE main (cda675c8): Modern Shadows with adjustable sun shadow detail range and firing/outline fixes, Custom Edition HD HUD artwork & corrected ammo counter spacing, independent reticle scaling, DualSense adaptive triggers & lightbar, Talking Timer voice cues (talking-timer.bin), compressed map-sharing transfers, and 4K redrawn main menu Halo logo\n"
        "- OpenForge Engine Parity: migrated hashing & compression to upstream unified SHA-256 and prefixed zlib 1.3.2, kept OpenForge's main menu & PC-menu lock aligned with upstream's menu switcher, and updated live texture invalidation for upstream's texture lookup cache\n\n"
        "New in v1.11.1:\n"
        "- Synced Engine Base to OpenCE main (f31a6545): integrated latest upstream updates cleanly\n"
        "- Hardened CE & MCC Map Export, Tag GC & Loose 'blam' Pipeline: fixed atomic Xbox virtual path saves, MCC sound/bitmap/BSP rebasing, external resource-map guards, Tag GC syntax/closure/extent tracking, and pack extract/replace safety\n"
        "- Fixed 3D Forge, Variants, Networking & Test Mode Workflows: fixed Co-Op grab lease routing (!FG:) and hex auth guards (!FA:/!FJ:), MCC .ofproj persistence & 26-char name clamping, Edit Maps discovery for zero-FLG1 CE and MCC maps, Variant Tuner trait indexing, Bake Light HUD hold/cancel, Tool Undo/Redo, and Prefab/Timeline polish\n"
        "- Fixed Studio Modules & Lightmap Baking: fixed Audio float/extensible WAV & resample bounds, HS Compiler argument/stub/safety checks, Mission/Env/Profile persistence & preflight bugs, and MCC external BSP lightmap rebake/normals\n\n"
        "New in v1.11.0:\n"
        "- Vanilla OpenCE Compatibility Overhaul for CE v609 Bakes: fixed tag name relocation, palette strides (ai_actor_palette 16B), zero-initialized tag references, Xbox/CE donor shader types, lightmap bitmap header offsets, unswizzled bitmap flags, netgame flags, and HaloScript node compilation/Remix/named_objects/Pack-a-Punch/loose 'blam' ('mode'->'mod2', shader types, vertex/node clamping) so baked CE maps pass vanilla OpenCE loading and strict schema validation without warnings\n"
        "- Tag GC Vanilla Safety: added tagc/devc schemas, object_names index compaction on object removal, hs_syntax_data dependency scanning & handle remapping, matg critical UI/player root protection, and Tier 3 internal bitmap/sound pool rebasing\n"
        "- Native MCC v13 Baking & Package Export: parameterized the baker for MCC's native header tag_base_addr and 64 MiB window, producing self-contained zero-FLG1 mcc_maps/<name>/<name>.map packages with companion non-_shared resource maps that vanilla OpenCE loads and map-shares natively\n"
        "- Hardened Validation Gate & [F10] Preflight Audit: fixed CE validator resource-map indexing and salted BSP handle checks, added openforge_validate_mcc_map_buffer and --openforge-mcc-bake-test, and updated Preflight for native MCC v13 containers, 4 MiB audio caps, and vanilla map-share safety\n\n"
        "New in v1.10.1:\n"
        "- Fixed Loose 'blam' Media Splicing, Geometry Strips & Cycle Safety: fixed gbxmodel strip headers, 32-byte compressed vertex unpacking with node clamping, little-endian PCM sound baking, CE shader types, mode/mod2 lookup fallback, splice OOM handling, and 32-level recursion guards\n"
        "- Fixed Tag GC Closure, Wildcard Protection & Report Export ([F9]): protected roots stay pinned through batch deletes, slash/glob wildcards work consistently, CSV export escapes quotes cleanly with zero 24-item truncation, and [K] refreshes pending deletes\n"
        "- Polished 3D Gizmo Picking, Snaps, Hotkeys & Panel Layout: added behind-camera/origin deadzone guards, separate hover/lock colors, unified [Shift+R] rotation snapping, fixed [R]/[G]/[V] chord conflicts and local align masking, and eliminated dead single-tab chrome\n"
        "- Hardened Co-Op Grab Leases, NACK Rollbacks & Live Badges ([F11]): fixed Host/Client owner collisions, enforced locks and leases across property/transform/delete packets with !FNACK resync and client rollback, added disconnect/exit/20s TTL cleanup, and added [HELD #N] / [HOST] HUD badges (protocol 0x4F460005)\n"
        "- Fixed Pack-a-Punch Weapon Matrix, Energy/Explosive Upgrades & Zombies Scripts: energy weapons reduce heat per round, multi-trigger and explosive rocket effect damage scale cleanly without breaking shader permutations, Zombies stops emitting duplicate scripts, .ofproj persists PAP_CLEAR cleanly, and [F11] Tab 4 scrolls all 16 slots\n\n"
        "New in v1.10.0:\n"
        "- Full-Tree Loose 'blam' Baking & Stock Deduplication: importing multi-tag loose 'blam' hierarchies now pre-allocates & splices loose sound/bitmap media chunks, expands compressed 32-byte gbxmodel vertices with trailing pointer fixup, guards cycles up to 32 levels deep, and reuses existing stock tags instead of duplicating them\n"
        "- Tag GC Budget Visualizer, Protected Allowlist & Export ([F9]): protect tags or wildcards (`[K]`, persisted in `.ofproj`), view live stacked cache/BSP/reclaimable budget bars, and export dry-run GC dependency & reclaim reports to JSON and CSV (`[X]`)\n"
        "- Interactive 3D Gizmo Ray Picking, Rotation Snaps & Alignment Guides: hover and click RGB gizmo axes directly in the viewport to lock axes, toggle `[Shift+R]` rotation snap presets (`OFF / 15 / 45 / 90`), and snap against live neighbor alignment guide rails\n"
        "- Co-Op Grab-Lease Arbitration & Deterministic Stress Harness ([F11]): active grab ownership leases (`!FG:`) and host conflict rejections (`!FNACK:`) prevent concurrent peer edits on locked or held objects cleanly (protocol `0x4F460004`)\n"
        "- Per-Map Pack-a-Punch Weapon Upgrade Matrix ([F11] -> PAP MATRIX): customize up to 16 weapon upgrade recipes per map with non-destructive cloned weapon/projectile/damage-effect baking and compiled multi-branch HaloScript station triggers\n\n"
        "New in v1.9.0:\n"
        "- Safe Tag Deletion, GC Inspector & Orphan Sweeper ([F9]): deleting any weapon, vehicle, or prop deletes only its exclusive tags while keeping shared models, bitmaps, sounds, and effects safe; press [TAB] to preview shared vs. exclusive dependencies before pruning, [P] to purge unreferenced orphan tags, and [F] to safely swap starting weapons to the Pistol fallback\n"
        "- .ocetags & Loose HEK 'blam' Tag Auto-Import: drop extracted .ocetags folders or HEK tags\\ directories under OpenForge\\tags\\ to browse ([F9] View 4) and inject them live into Forge or bake directly into CE v609 maps; offline pack compiler adds 'openforge_pack.py compile-tags'\n"
        "- Precision Transform, Undo & Outliner: 3D RGB Axis Gizmo ([1-3] X/Y/Z axis lock, [V] World/Local, [Shift+G] Grid Snap 0.1–1.0U), 64-step grouped Undo/Redo including Undo-Delete ([Ctrl+Z]/[Ctrl+Y]), Multi-Select group move/duplicate + cyan AABB ([T]), Prefab Ghost wireframe preview, Camera Bookmarks ([Ctrl+1..9]/[1..9]), Scene Outliner ([O]) with object Locking, and rolling 5-minute Autosave with crash recovery\n"
        "- Sandbox Variant Tuner & 3D Bake Lights: tune weapon fire rate, magazine/ammo size, spread, zoom, projectiles, vehicle speed/accel/seats, physics gravity, biped speed/jump, and light radius/tint in-game ([Alt+V]), and grab/move/aim 3D spotlight cones & point light rings directly in the viewport\n"
        "- Co-Op Forge Permissions, Sync Parity & Mission Wiring ([F11]): host-enforceable per-machine permissions (Full, Build+Move, View-Only), host-only delete/bake guard, live lock (!FL:) & sun/fog (!FEV:) network sync (protocol 0x4F460003), 1-click Switch->Door and Trigger->Squad wiring, and Pack-a-Punch Zombies stations\n\n"
        "New in v1.8.1:\n"
        "- Fixed 3D Forge holstered-weapon pickup assertions, hover preview leaks into main menu / [F6] Test Mode, and camera pitch domain edge cases\n"
        "- Fixed CE v609 baking tag-group mismatches ('mode' -> 'mod2'), baked HUD bitmap/meter normalization, schema fixed-array handling, and atomic scenario file saves\n"
        "- Fixed Lightmap Studio UV dilation & BSP vertex strides, Environment Studio camera/sky/reverb bounds, and Mission Studio script compilation & UI bounds checks\n"
        "- Hardened Co-Op Forge networking against spoofed monitor packets, out-of-range/NaN coordinates, unapproved remote session activation, and flood spam (bumped protocol version to 0x4F460002)\n"
        "- Hardened Asset Pack (.ofpack) path validation, bounds checks, campaign packager header reads, and compiler GUI safety\n\n"
        "New in v1.8.0:\n"
        "- Synced Engine Base to OpenCE main (c6855d9c, build-435): integrated upstream MCC unlightmapped BSP lights & owned-surface rendering (#820), tag_validate CE group-inference UB fix (#817), structure BSP switch rollback & cluster/flare reset fixes (#722/#782), CE player_effect_set_max_vibrate & script suffix preservation (#743), stale static geometry cleanup on map load (#564), audio channel pool & >32-permutation overhaul (#707), IPv6 internet play (#789), public host text chat (#786/#827), Windows fullscreen menu cursor fix (#800), and Custom Edition pause/Choose Team UI support (#681/#825)\n"
        "- Protocol & Audio Parity Alignment: updated openforge_net_override to enforce HALO_PORT_NETWORK_VERSION_PLAYS isolation (keeping Co-Op Forge isolated while matching OpenCE versions 43-44 in [F6] Test Mode) and aligned stb_vorbis with upstream's single shared compilation unit (#806)\n\n"
        "New in v1.7.5:\n"
        "- Weapon Spawn Marker Redesign (Forge Mode): replaced the arrow-topped weapon spawn marker with a compact, low-profile translucent green circular disc at half the height and 80% of the previous diameter\n\n"
        "New in v1.7.4:\n"
        "- Fixed Live Forge Model Visibility for MCC & Custom Assets: MCC/CE runtime donors now register as Xbox 'mode' instead of 'mod2', repack 132-byte parts into 104-byte Xbox geometry parts with sanitized unit tangent bases, and build dynamic 22-node hardware part palettes\n"
        "- Fixed MCC Rigging & Animations in Forge & [F6] Test Mode: fixed '0x6B'/'0x6C' local node counts/indices and preserved local-node palettes for multi-node rigs (e.g. Wraith mortar, Phantom) while clearing the world-relative animation bit on imported 'antr' tags\n"
        "- Fixed Corrupted MCC Bitmaps & Crosshairs/HUD Scaling: added shared BC7->A8R8G8B8, NPOT linear, DXT1 sub-4x4 mip trimming, and Morton swizzle packing across runtime & CE baking; fixed '+0x24u' wphi/grhi/unhi tag refs, crosshair/scope 960p->480p scaling, meter alpha/fading, 'hud#' digit widths, and channel-isolated HUD bitmap specialization\n"
        "- Cross-Group Companion Asset Auto-Pull: importing or pulling multi-part vehicles/assets (e.g. Phantom -> cannons, gun/troop doors, gravlift, AI gunner actors/bipeds) now automatically discovers and pulls related companion tags across all tag groups in Map Inspector, Tag Library, and openforge_pack.py\n\n"
        "New in v1.7.3:\n"
        "- Removed Map Optimizer & Shrinker Studio: dropped the Main Menu MAP OPTIMIZER entry, Lean Bake/resource-linker options from SAVE MAP.., DXT/mip & Ogg Vorbis re-encoding pipelines, NTFS LZX shrinker tab, and bundled libogg/libvorbis/stb_dxt dependencies\n"
        "- Streamlined SAVE MAP.. & Direct Vanilla-Compatible Baking: SAVE MAP.. is restored to a clean name-and-bake dialog outputting full self-contained CE v609 / MCC v13 scenario maps\n\n"
        "New in v1.7.2:\n"
        "- Fixed Campaign Point Inspect: keyboard [X] (in addition to [V]/rebound Object Options key) and controller {X} now cleanly open Mission Studio directly on the hovered/grabbed campaign/mission point (triggers, cutscene flags/cameras, zombies stations, stock map items) without Spawn Palette collision, with dynamic keybind labels on HUD prompts\n"
        "- Instant Single-Player BSP Switching: added [PgUp]/[PgDn] quick BSP section cycling hotkeys in Forge Monitor mode (alongside [F8] -> FLOW/STOCK and Hold [F2] -> LEVEL SECTION) plus a '[PgUp/PgDn]' hint on the Campaign Sandbox banner for multi-BSP levels\n"
        "- Fixed Forge -> [F6] Test Mode Item Persistence (SP & MP): fixed multi-BSP campaign checksum mismatches and disabled unintended default BSP slimming; prevented Test Mode from re-enabling Forge mode via the endless Slayer variant; routed Solo/Campaign weapons & equipment into scenario weapon/equipment blocks instead of MP-only netgame_equipment; stopped [F1] origin resets and proximity matching from corrupting stock MP scenery; and added full editor snapshot/restore across [F6] round-trips\n\n"
        "New in v1.7.1:\n"
        "- Fixed Main Menu Studio Overlay Centering & ASSET PACKS Visibility: un-centered halo_screen_ui_offset around Studio backdrops/modals and restored main-menu render_ui_widgets for Asset Packs & Tag Browser\n\n"
        "New in v1.6.0:\n"
        "- Community Script & Game-Mode Profile Hub (.ofprofile): browse, install & share declarative game-mode templates (Gun Game Classic, ODST Drop Firefight) from OpenCE-Forge/OpenForge-Script-Hub via Main Menu -> SCRIPT PROFILES or [Alt+P] in-game\n"
        "- Active Halo Profile Auto-Authoring & Local Safety Preflight: automatic author attribution from the currently active Halo player profile, SHA-256 + Ed25519 catalog verification, OpenCE allowlist/budget dry-bake preflight, 1-click .ofprofile export & GitHub PR upload link\n"
        "- Dynamic Mission Studio [MOD] Custom Profile Support: per-map typed parameter controls, 1-click Starter Kit spawner, expanded 'hmt ' HUD strings & .ofproj persistence\n"
        "- General Bug & Improvement Sweep: full multi-player co-op Kill Volume sweeps, multi-location SQ_START & ENC_FP .ofproj roundtrips, automatic power-off on Juggernog after purchase, focus-safe Vault keyboard polling, and strict HS AST allowlist/node-cap checks\n\n"
        "New in v1.5.1:\n"
        "- Zombies Survival & Firefight Audit Fixes: auto-enable Juggernog power when no Power Switch is placed on the map, fix atomic mid-wave kill tracking across Wave 3+/6+ reinforcements in of_zombies_waves, and spawn spatially separated hostile Covenant squads (ff_squad_alpha + ff_squad_bravo) in Firefight template\n"
        "- Live Engine & Roundtrip Audit Coverage: added Firefight live wave boot verification, Warthog-GC/Space-Sky swapped map live boot check, stock sound extraction check, and .ofproj roundtrip verification\n\n"
        "New in v1.5.0:\n"
        "- 100% Default Vanilla OpenCE Compatible Zombies Survival & Firefight: per-kill mid-wave point tracking, numbered Wave 01-20 & Firefight banners + live points HUD tiers in vanilla 'hmt ', Boss Horde waves every N waves, Zone 2/3 gating, Archetype selector (Flood Combat / Flood Swarm / Covenant Horde), multi-encounter barricade teardown, Co-Op safe Juggernog vitality buff, active AI player hunting (ai_magically_see_players), and preserved multiplayer map visibility\n"
        "- [F8] Mission Studio UI & Stock Sound Browser Upgrades: live synced Wall Buy weapon / Buy Door zone / Mystery Box / Power Switch / Juggernog selectors in [MOD], Wave Bonus & Archetype rows, row-2 QUICK BUILD: VOL+AI in [TRG], leaf-prioritized stock sound paths (...parent\\leaf), 1024-entry sound index, always-preview highlighted stock audio in [SND], and external CE sounds.map fallback extraction\n"
        "- Lightmap Studio Speed & Visual Tools: early-out UV coverage & dilation optimizations, non-blocking per-frame Lightmap Rebake Progress Bar, instant [Alt+L] Before/After Lightmap preview toggle, synchronized sky sun lens-flare marker & direction rotation in live runtime & vanilla CE bake, distance-culled 3D floating world labels for Trigger Volumes / AI Spawns / Zombie Stations, startup crash-log toast, and live engine OPENFORGE_RUNTIME_VERIFY boot tests\n\n"
        "New in v1.4.0:\n"
        "- Self-Generated Debug Logs & Crash Telemetry (OpenForge/logs/openforge_debug.log + crash_YYYYMMDD_HHMMSS.{txt,dmp}) and live [Ctrl+F8] Debug Telemetry pill\n"
        "- [F7] -> LMAP Lightmap Studio Overhaul: mip_count+1 DXT3/DXT5/A1R5G5B5/A4R4G4B4 encoding, soft multi-ray sun PCF shadows, hemisphere Sky-Visibility AO, interior lamp preservation, bilateral denoise + UV dilation, reversible radiosity normals, and 100% deterministic Environment Reset\n"
        "- [F8] Mission Studio Modes (STANDARD MP | CAMPAIGN | FIREFIGHT | ZOMBIES SURVIVAL) with 1-click Zombie Starter Arena Kit (barricades, buyable doors, wall-buys, Mystery Box, Power Switch, Juggernog, escalating Flood waves & 'hmt ' HUD prompts)\n"
        "- Stock In-Game Sound Line & Music Browser ([F8] -> SND) with category filter, Xbox ADPCM/PCM/OGG decode & SDL3 audition, plus floor-snapped Trigger+AI Quick Build, unified target pickers, and 3D beam-grabbable AI Spawn/Fire markers\n\n"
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


def _write_openforge_runtime_tree(zf: zipfile.ZipFile, markers: Path, ver: str, readme_header: str) -> None:
    zf.write(markers, "OpenForge/openforge_markers.bin")

    # Package ONLY OpenForge's own UI/markers/runtime assets under OpenForge/
    of_assets = ROOT / "port/openforge/assets"
    for f in sorted(of_assets.rglob("*")):
        if not f.is_file():
            continue
        rel = f.relative_to(of_assets).as_posix()
        if rel == "openforge_markers.bin":
            continue
        if rel.startswith(("projects/", "cache/", "backups/", "exports/", "logs/", "maps/", "audio_imports/", "templates/")):
            continue
        zf.write(f, f"OpenForge/{rel}")

    # Bundle standalone Asset Pack & Script Hub tools under OpenForge/tools/
    for tool_name in ("openforge_pack.py", "openforge_pack_gui.py", "openforge_hub_catalog.py"):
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

    credits_md = ROOT / "CREDITS.md"
    if not credits_md.is_file():
        raise FileNotFoundError(f"Missing required provenance credits file: {credits_md}")
    zf.write(credits_md, "OpenForge/credits.md")
    zf.writestr("OpenForge/README_OpenForge.md", readme_header + _build_changelog_text())


def _verify_openforge_runtime_tree(names: set[str]) -> None:
    assert "OpenForge.exe" in names, "Archive missing OpenForge.exe"
    assert "OpenForge/openforge_markers.bin" in names, "Archive missing OpenForge/openforge_markers.bin"
    assert "OpenForge/credits.md" in names, "Archive missing OpenForge/credits.md"
    assert "OpenForge/README_OpenForge.md" in names, "Archive missing OpenForge/README_OpenForge.md"
    assert "OpenForge/ui/openforge_ui.xml" in names, "Archive missing OpenForge/ui/openforge_ui.xml"
    assert "OpenForge/ui/monitor_hud_blue.png" in names, "Archive missing OpenForge/ui/monitor_hud_blue.png"
    assert "OpenForge/ui/monitor_hud_yellow.png" in names, "Archive missing OpenForge/ui/monitor_hud_yellow.png"
    assert "OpenForge/tools/openforge_pack.py" in names, "Archive missing OpenForge/tools/openforge_pack.py"
    assert "OpenForge/tools/openforge_pack_gui.py" in names, "Archive missing OpenForge/tools/openforge_pack_gui.py"
    assert "OpenForge/tools/openforge_hub_catalog.py" in names, "Archive missing OpenForge/tools/openforge_hub_catalog.py"
    assert "OpenForge/tools/Launch_Asset_Pack_Compiler.bat" in names, "Archive missing launcher .bat"
    assert "OpenForge/profiles/profiles_catalog.json" in names, "Archive missing OpenForge/profiles/profiles_catalog.json"
    assert "OpenForge/profiles/profiles_catalog.json.sig" in names, "Archive missing OpenForge/profiles/profiles_catalog.json.sig"
    assert "OpenForge/profiles/gun_game_classic.ofprofile" in names, "Archive missing gun_game_classic.ofprofile"
    assert "OpenForge/profiles/odst_drop_firefight.ofprofile" in names, "Archive missing odst_drop_firefight.ofprofile"
    assert any(n.startswith("OpenForge/cached_tags/markers/") for n in names), "Missing marker .ftag files"


def build_release_zip(out_zip: Path) -> None:
    exe_path, markers = _resolve_core_inputs()
    ver = read_version()
    readme_header = (
        f"# OpenForge v{ver} — Side-by-Side Drop-In Add-On\n\n"
        "Extract the contents of this archive directly into your existing OpenCE folder\n"
        "(alongside halo.exe, SDL3.dll, brokers.txt, masters.txt, and config.toml).\n\n"
        "Zero existing OpenCE files are overwritten.\n"
        "All OpenForge configs, asset packs, tag caches, and UI assets live inside OpenForge/.\n\n"
    )
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(exe_path, "OpenForge.exe")
        _write_openforge_runtime_tree(zf, markers, ver, readme_header)

    with zipfile.ZipFile(out_zip, "r") as zf:
        names = set(zf.namelist())
        _verify_openforge_runtime_tree(names)
        forbidden_present = sorted(names & FORBIDDEN_VANILLA_ROOT_FILES)
        assert not forbidden_present, f"Archive must NOT bundle vanilla root files: {forbidden_present}"
        non_scoped = sorted(n for n in names if n != "OpenForge.exe" and not n.startswith("OpenForge/"))
        assert not non_scoped, f"Archive contains files outside OpenForge/: {non_scoped}"
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"ZIP CRC error on {bad}")
        print(f"Verified side-by-side OpenForge add-on archive ({len(names)} files): {out_zip}")


def _resolve_runtime_file(name: str, fallback: Path) -> Path:
    built = BUILD_WIN / name
    if built.is_file():
        return built
    if fallback.is_file():
        return fallback
    raise FileNotFoundError(f"Missing required standalone runtime file: {built} (or {fallback})")


def _resolve_faber_lite_dll() -> Path:
    candidates = [
        BUILD_WIN / "FaberOnlineLite.dll",
        ROOT / "port/faberlite_sdk/bin/x86/FaberOnlineLite.dll",
    ]
    env_dll = os.environ.get("FABERONLINE_LITE_DLL", "").strip()
    if env_dll:
        candidates.append(Path(env_dll))
    candidates.extend([
        ROOT.parent.parent / "FaberOnline/FaberOnline - Testing/build/windows/FaberOnlineLite.dll",
        ROOT.parent.parent / "FaberOnline/FaberOnline - Main/build/windows/FaberOnlineLite.dll",
        ROOT.parent / "FaberOnline/build/windows/FaberOnlineLite.dll",
        ROOT.parent / "FaberSuite/build/windows/FaberOnlineLite.dll",
    ])
    for cand in candidates:
        if cand.is_file():
            return cand
    raise FileNotFoundError(
        "Missing required FaberOnlineLite.dll (checked build/windows, FABERONLINE_LITE_DLL, FaberOnline sibling, ../FaberSuite/build/windows)"
    )


def build_standalone_zip(out_zip: Path) -> None:
    exe_path, markers = _resolve_core_inputs()
    sdl_dll = BUILD_WIN / "SDL3.dll"
    if not sdl_dll.is_file():
        raise FileNotFoundError(f"Missing required runtime DLL: {sdl_dll}")
    faber_lite_dll = _resolve_faber_lite_dll()
    brokers = _resolve_runtime_file("brokers.txt", ROOT / "port/assets/network/brokers.txt")
    masters = _resolve_runtime_file("masters.txt", ROOT / "port/assets/network/masters.txt")
    talking_timer = BUILD_WIN / "talking-timer.bin"
    if not talking_timer.is_file():
        raise FileNotFoundError(f"Missing required standalone talking timer pack: {talking_timer}")
    talking_timer_license = ROOT / "port/assets/sound/talking_timer/LICENSE"
    if not talking_timer_license.is_file():
        raise FileNotFoundError(f"Missing required talking timer license: {talking_timer_license}")

    root_docs = {}
    for doc_name in ("README.md", "LICENSE", "AUTHORS.md", "CREDITS.md"):
        doc_path = ROOT / doc_name
        if not doc_path.is_file():
            raise FileNotFoundError(f"Missing required repository document: {doc_path}")
        root_docs[doc_name] = doc_path

    ver = read_version()
    readme_header = (
        f"# OpenForge v{ver} — Standalone Windows Package\n\n"
        "Extract this archive into a folder and run OpenForge.exe.\n"
        "You must provide your own Halo: Combat Evolved Xbox disc image (.iso or .xiso),\n"
        "or copy an extracted Xbox maps/ folder next to OpenForge.exe.\n\n"
        "All OpenForge configs, asset packs, tag caches, and UI assets live inside OpenForge/.\n\n"
    )
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(exe_path, "OpenForge.exe")
        zf.write(sdl_dll, "SDL3.dll")
        zf.write(faber_lite_dll, "FaberOnlineLite.dll")
        zf.write(brokers, "brokers.txt")
        zf.write(masters, "masters.txt")
        zf.write(talking_timer, "talking-timer.bin")
        zf.write(talking_timer_license, "talking-timer-voice-LICENSE.txt")
        for doc_name, doc_path in root_docs.items():
            zf.write(doc_path, doc_name)
        _write_openforge_runtime_tree(zf, markers, ver, readme_header)

    with zipfile.ZipFile(out_zip, "r") as zf:
        names = set(zf.namelist())
        _verify_openforge_runtime_tree(names)
        for req in ("SDL3.dll", "FaberOnlineLite.dll", "brokers.txt", "masters.txt", "talking-timer.bin", "talking-timer-voice-LICENSE.txt", "README.md", "LICENSE", "AUTHORS.md", "CREDITS.md"):
            assert req in names, f"Standalone archive missing {req}"
        forbidden_present = sorted(names & FORBIDDEN_STANDALONE_ENTRIES)
        assert not forbidden_present, f"Standalone archive contains forbidden files: {forbidden_present}"
        assert not any("nameplates/" in n.lower() for n in names), "Standalone archive must not bundle nameplates/ PNGs"
        leaked_user = sorted(n for n in names if n.startswith(FORBIDDEN_USER_PREFIXES))
        assert not leaked_user, f"Standalone archive leaked user/map files: {leaked_user}"
        bad = zf.testzip()
        if bad is not None:
            raise RuntimeError(f"ZIP CRC error on {bad}")
        print(f"Verified standalone OpenForge archive ({len(names)} files): {out_zip}")


def verify_release_prereqs(check_exe: bool = True) -> None:
    import hashlib
    import subprocess
    import sys

    ver = read_version()
    for tool_name in ("openforge_bump.py", "openforge_sync_check.py"):
        args = [sys.executable, str(ROOT / "tools" / tool_name)]
        if tool_name == "openforge_bump.py":
            args.append("--check")
        proc = subprocess.run(args, cwd=ROOT, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(f"{tool_name} failed:\n{(proc.stdout + proc.stderr).strip()}")
        if proc.stdout.strip():
            print(proc.stdout.strip())

    if check_exe:
        exe_path, markers = _resolve_core_inputs()
        exe_bytes = exe_path.read_bytes()
        ascii_ver = ver.encode("ascii")
        utf16_ver = ver.encode("utf-16-le")
        if ascii_ver not in exe_bytes and utf16_ver not in exe_bytes:
            raise RuntimeError(f"Release binary {exe_path} does not contain embedded version '{ver}'")
        print(f"[PASS] Embedded version '{ver}' verified inside {exe_path.name}")

        sdl_dll = BUILD_WIN / "SDL3.dll"
        if not sdl_dll.is_file():
            raise FileNotFoundError(f"Missing required runtime DLL: {sdl_dll}")
        faber_lite_dll = _resolve_faber_lite_dll()
        sdk_dll = ROOT / "port/faberlite_sdk/bin/x86/FaberOnlineLite.dll"
        if sdk_dll.is_file() and faber_lite_dll.resolve() != sdk_dll.resolve():
            h1 = hashlib.sha256(faber_lite_dll.read_bytes()).hexdigest().upper()
            h2 = hashlib.sha256(sdk_dll.read_bytes()).hexdigest().upper()
            if h1 != h2:
                raise RuntimeError(f"FaberOnlineLite.dll SHA-256 mismatch: {faber_lite_dll}={h1[:12]} vs {sdk_dll}={h2[:12]}")
        _resolve_runtime_file("brokers.txt", ROOT / "port/assets/network/brokers.txt")
        _resolve_runtime_file("masters.txt", ROOT / "port/assets/network/masters.txt")
        for doc_name in ("README.md", "LICENSE", "AUTHORS.md", "CREDITS.md"):
            doc_path = ROOT / doc_name
            if not doc_path.is_file():
                raise FileNotFoundError(f"Missing required repository document: {doc_path}")
        print(f"[PASS] Release runtime manifest inputs verified (markers={markers.name}, dll={faber_lite_dll.name})")

    ls_proc = subprocess.run(["git", "ls-files", "OVERSEER"], cwd=ROOT, capture_output=True, text=True)
    if ls_proc.returncode == 0 and ls_proc.stdout.strip():
        raise RuntimeError(f"OVERSEER/ files tracked in git: {ls_proc.stdout.strip()}")
    print("[PASS] Pre-release verification passed.")


def write_sha256sums(zip_paths: list[Path], out_path: Path) -> Path:
    import hashlib
    lines: list[str] = []
    for zp in zip_paths:
        if not zp.is_file():
            raise FileNotFoundError(f"Cannot hash missing archive: {zp}")
        digest = hashlib.sha256(zp.read_bytes()).hexdigest().lower()
        lines.append(f"{digest}  {zp.name}")
    out_path.write_text("\n".join(lines) + "\n", encoding="ascii")
    print(f"Wrote SHA256SUMS: {out_path}")
    return out_path


def main() -> None:
    ap = argparse.ArgumentParser(description="Package OpenForge Windows release ZIP archives")
    ap.add_argument("--out", type=Path, default=None)
    ap.add_argument("--verify", action="store_true", help="Run pre-release version/sync/manifest verification gate")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--standalone", action="store_true", help="Build only the standalone Windows ZIP")
    mode.add_argument("--both", action="store_true", help="Build both the side-by-side add-on and standalone Windows ZIPs")
    args = ap.parse_args()
    ver = read_version()

    if args.verify and not (args.both or args.standalone or args.out is not None):
        verify_release_prereqs(check_exe=True)
        return
    if args.verify:
        verify_release_prereqs(check_exe=True)

    if args.both:
        if args.out is not None:
            ap.error("--out cannot be used with --both")
        addon_zip = BUILD_WIN / f"OpenForge-v{ver}-windows-x86.zip"
        build_release_zip(addon_zip)
        standalone_ver = BUILD_WIN / f"OpenForge-v{ver}-windows-x86-standalone.zip"
        standalone_alias = BUILD_WIN / "OpenForge-windows-standalone.zip"
        build_standalone_zip(standalone_ver)
        shutil.copyfile(standalone_ver, standalone_alias)
        print(f"Created stable FaberOnline Downloads alias: {standalone_alias}")
        write_sha256sums([standalone_ver, addon_zip, standalone_alias], BUILD_WIN / "SHA256SUMS")
    elif args.standalone:
        out_zip = args.out or (BUILD_WIN / f"OpenForge-v{ver}-windows-x86-standalone.zip")
        build_standalone_zip(out_zip)
        hashed = [out_zip]
        if args.out is None:
            standalone_alias = BUILD_WIN / "OpenForge-windows-standalone.zip"
            shutil.copyfile(out_zip, standalone_alias)
            print(f"Created stable FaberOnline Downloads alias: {standalone_alias}")
            hashed.append(standalone_alias)
        write_sha256sums(hashed, out_zip.parent / "SHA256SUMS")
    else:
        out_zip = args.out or (BUILD_WIN / f"OpenForge-v{ver}-windows-x86.zip")
        build_release_zip(out_zip)
        write_sha256sums([out_zip], out_zip.parent / "SHA256SUMS")


if __name__ == "__main__":
    main()
