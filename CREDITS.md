# OpenForge Credits & Provenance

OpenForge (`v1.14.2`) is an in-engine 3D Forge studio, map baker, Campaign/Mission Studio, Environment & Lightmap Studio, Cross-Map Tag Browser & GC, Asset Pack manager, and Script Profile Hub for *Halo: Combat Evolved*, released under **AGPL-3.0-or-later** (`LICENSE`).

This document traces OpenForge's codebase, engine foundation, borrowed third-party libraries, community reverse-engineering references, fonts, artwork, voice audio, and word lists back to their original authors and upstreams, and identifies the exact modules that use each piece.

---

## 1. OpenForge & Core Engine Provenance Chain

*Halo: Combat Evolved* engine source and OpenCE platform layers flow through the following chain (from oldest upstream to OpenForge):

1. **Halo: Combat Evolved (Original Game & Cache Formats)**
   - **Bungie Studios** — Original Xbox *Halo: Combat Evolved* engine and Xbox build `01.01.14.2342` (`cachebeta.exe`).
   - **Gearbox Software** — Halo PC & Custom Edition (`v609`) Windows port and PC cache/shader extensions.
   - **Saber Interactive, 343 Industries & Halo Studios** — *Halo: The Master Chief Collection* (`v13`) cache format, compressed resource containers, and `BC7` textures.
   - *Disclaimer:* Halo and Halo: Combat Evolved are trademarks of Microsoft Corporation. No Microsoft, Bungie, Gearbox, Saber, or 343 game data is shipped with OpenForge.

2. **`punpckhdq/halo`** (`https://github.com/punpckhdq/halo`)
   - **Upstream Xbox Decompilation Authors (`punpckhdq/halo`)** — Original decompilation of Xbox build `01.01.14.2342` (`source/`, released under `CC0-1.0` before 17 October 2026 and `AGPL-3.0-or-later` from 17 October 2026 onward).

3. **`bnunu/halo-1`** (`https://github.com/bnunu/halo-1`)
   - **Jonas Volman (`@bnunu`)** — Decompilation fork (`CC0-1.0`) from `punpckhdq/halo` that OpenCE forked from.

4. **OpenCE (`OpenCommunityEdition/OpenCE`)** (`https://github.com/OpenCommunityEdition/OpenCE`)
   - **Jonas Volman (`@bnunu`)**, **MrBruh (`@cybersecurity`)**, **Guven**, **chester (`chestahh`)**, **Marco Cilloni (`mcilloni`)**, **lflo5727**, **PeterRichardsonGolf**, **trevorm7**, **SutlabSol**, **biu788**, and OpenCE contributors (`AGPL-3.0-or-later`; pre-relicensing commits `CC0-1.0`).
   - **Provides:** SDL3/OpenGL platform layer (`port/linux/src/`, `port/windows/`), clean-room Xbox SDK declarations (`port/include/xdk/`), distributed netcode, P2P internet play, dedicated server, Custom Edition (`v609`) & MCC (`v13`) loaders (`cache_file_formats.c`, `mcc_cache*.c`), schema tag validator (`tag_validate.c`), PC menu engine (`menu_tags.c`, `menu_functions.c`, `menu_switch.c`), Modern Shadows, High-Res HUD/Text, DualSense triggers, Talking Timer, map sharing, mods, and voice chat.

5. **GulchCE (`chestahh/GulchCE`)** (`https://github.com/chestahh/GulchCE`)
   - **chester (`chestahh`)** (`AGPL-3.0-or-later`).
   - **Provides (merged via OpenCE):** DualSense physical trigger routing, feedback cleanup & regression tests (`port/linux/src/dualsense*.c`), Modern Shadows detail/outline fixes, CE ammo spacing fixes, and MCC improvements.

6. **OpenForge (`SutlabSol/OpenForge`)**
   - **Mota-lev (SutlabSol)** & contributors (`AGPL-3.0-or-later`).
   - **Author of:** Standalone in-engine 3D Forge studio (`openforge_3d_mode.c`), runtime/donor tag engine & cross-map Tag Browser (`openforge_runtime_tags.c`, `openforge_stock_index.c`, `openforge_tag_browser.c`, `openforge_tag_preview.c`), 3-tier Tag Garbage Collector (`openforge_tag_gc.c`), Xbox v5 → CE v609 & native MCC v13 map baker (`openforge_baker.c`, `openforge_cache_builder.c`, `openforge_xbox_to_ce.c`, `openforge_slim_map.c`), HEK loose `blam` tag loader (`openforge_blam_loader.c`), Environment & Lightmap Studio (`openforge_env_studio.c`, `openforge_lightmap.c`), Mission Studio, AI placement & HaloScript compiler (`openforge_mission.c`, `openforge_stock_mission.c`, `openforge_ai.c`, `openforge_ai_routes.c`, `openforge_hs_gen.c`, `openforge_volumes.c`, `openforge_rec_anim.c`), Audio Importer (`openforge_audio_import.c`), `.ofpack` vault/compiler (`openforge_packs.c`, `tools/openforge_pack*.py`), `.ofprofile` Script Hub (`openforge_profiles*.c`), Preflight & Campaign packager (`openforge_preflight.c`), Co-Op Forge grab-lease networking (`openforge_network.c`), Test Map mode (`openforge_test_mode.c`), Variants (`openforge_variants.c`), Main Menu & Credits UI (`openforge_credits.c`, `openforge_ui_panels.c`, `openforge_hooks.c`, `tools/openforge_menus.py`), standalone directory auto-migrator (`openforge_migrator.c`), FaberOnline Lite loader bridge (`faber_lite_loader.{h,c}`, `win32_openforge_faberlive.c`, `FaberOnlineLite.dll` runtime), and custom Forge marker/UI assets (`port/openforge/assets/`).

---

## 2. Borrowed & Vendored Libraries Used Directly by OpenForge

Every third-party library linked into `port/openforge/` is traced to its original authors and upstream repository:

| Library & Version | Original Author(s) & Origin | License | Exact OpenForge & Engine Modules |
| --- | --- | --- | --- |
| **Zstandard (`zstd` `1.5.7`)** | **Yann Collet** & **Meta Platforms, Inc.** (`https://github.com/facebook/zstd`, single-file decompressor layout; bundled in OpenCE `port/third_party/zstd`) | BSD 3-Clause | `port/openforge/src/openforge_zstd.c`, `openforge_packs.c` (`.ofpack` Zstd-19 compressed asset vault decompression; also used by OpenCE Android Steam depot unpacker `steam_unpack.c`). |
| **`bcdec`** (rev `80859ed`) | **Sergii Kudlai (`iOrange`)** (`https://github.com/iOrange/bcdec`; unmodified `port/third_party/bcdec/bcdec.h`) | MIT / The Unlicense | `port/openforge/src/openforge_mcc_bitm.c` (`bcdec_bc1/bc2/bc3/bc7` block decoding for MCC & CE bitmap baking and runtime injection; also used by OpenCE `mcc_bitmaps.c`). |
| **`stb_vorbis` `v1.22`** | **Sean Barrett** (`nothings`) & contributors (`https://github.com/nothings/stb`; bounds-hardened by OpenCE in `port/third_party/stb_vorbis/stb_vorbis.c`) | Public Domain / MIT | `port/openforge/src/openforge_audio_import.c` (Ogg Vorbis decode for audio audition & Xbox IMA ADPCM transcoding; also used by OpenCE `custom_edition_sounds.c`). |
| **`zlib` `1.3.2`** | **Jean-loup Gailly & Mark Adler** (`https://zlib.net/`, RFC 1950/1951; `port/third_party/zlib`) | zlib License | `port/openforge/src/openforge_cache_builder.c`, `openforge_xbox_to_ce.c`, `openforge_runtime_tags.c`, `openforge_stock_index.c`, `openforge_slim_map.c`, `openforge_packs.c`, `openforge_preflight.c` (Xbox v5 map inflate/deflate, `.ocetags`/`.fxtg`/stock index compression, `.ofpack` deflate, campaign ZIP deflate; also OpenCE map sharing, PNG decode & updater). |
| **`tomlc17` (`R260821`)** | **CK Tan** (`https://github.com/cktan/tomlc17`; unmodified in `port/third_party/tomlc17`) | MIT | `port/openforge/src/openforge_profiles_io.c` (`.ofprofile` TOML manifest parsing; also OpenCE `port_config.c` for `openforge.toml` / `config.toml`). |
| **Monocypher `4.0.3`** | **Loup Vaillant**, **Michael Savage** & **Fabio Scotoni** (`https://monocypher.org`, `port/third_party/monocypher`) | CC0-1.0 / BSD 2-Clause | `port/openforge/src/openforge_profiles_io.c` (Ed25519 signature verification of Script Hub catalogs; also OpenCE `p2p_crypto.c` server listing signatures). |
| **SDL3 (`3.4.16`)** | **Sam Lantinga** & **SDL contributors** (`https://github.com/libsdl-org/SDL`, `SDL3.dll`) | zlib License | `port/openforge/src/openforge_host_sdl.c` (live audio audition streams & HTTPS PR browser launch; also OpenCE windowing, OpenGL context, audio, input & gamepads). |

---

## 3. Additional Third-Party Code & Format References in the OpenCE Engine

OpenForge executes atop and compiles with the OpenCE platform and game layers, which also incorporate:

| Component | Original Author(s) & Provenance Trace | License | Engine Module |
| --- | --- | --- | --- |
| **`stb_truetype` `v1.26`** | **Sean Barrett (RAD Game Tools)** (`https://github.com/nothings/stb`) | Public Domain / MIT | `port/linux/src/text_hires.c` (high-resolution TrueType UI/HUD text rasterization). |
| **musl libc math (`1.2.5`)** | **Rich Felker** & **musl contributors** (`https://musl.libc.org`) | MIT | `port/include/halo_math.h`, `port/third_party/musl-math` (deterministic cross-platform `sin`/`cos`/`pow`/`log` for lockstep netcode & Co-Op Forge). |
| **Expat (`2.8.5`)** | **James Clark**, **Clark Cooper**, **Sebastian Pipping** & **Expat maintainers** (`https://github.com/libexpat/libexpat`) | MIT | `port/linux/src/menu_files.c` (XML parser for Halo CE & OpenForge menu definitions). |
| **Opus (`RFC 6716`)** | **Xiph.Org Foundation, Jean-Marc Valin, Timothy B. Terriberry, Skype Limited, Octasic, CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla & Amazon** | BSD 3-Clause | `port/third_party/opus`, `port/linux/src/talking_timer_audio.c`, voice chat codec. |
| **KCP (`2.1.1+`)** | **Lin Wei (`skywind3000`)** (`https://github.com/skywind3000/kcp`) | MIT | `port/linux/src/p2p.c` (reliable ARQ protocol over UDP/WebRTC for internet play & Co-Op Forge). |
| **Mbed TLS (`3.6.7`)** | **Mbed TLS contributors** (`https://github.com/Mbed-TLS/mbedtls`) | Apache-2.0 / GPL-2.0-or-later | `port/linux/src/posix_dtls.c`, `posix_update.c` (WebRTC DTLS 1.2 & HTTPS). |
| **MiniUPnPc (`2.3.3`)** | **Thomas Bernard (MiniUPnP project)** (`https://github.com/miniupnp/miniupnp`) | BSD 3-Clause | `port/windows/src/win32_upnp.c` (UPnP IGD router port forwarding). |
| **`jsmn`** | **Serge A. Zaitsev** (`https://github.com/zserge/jsmn`) | MIT | `port/linux/src/server_json.c` (server browser & dedicated server JSON tokenizer). |
| **SMAA** | **Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro & Diego Gutierrez** (`https://github.com/iryoku/smaa`) | MIT | `port/linux/src/xgpu_post.c` (Subpixel Morphological Antialiasing & lookup textures). |
| **GT7 Tone Mapping (`SIGGRAPH 2025`)** | **Kenichiro Yasutomi, Kentaro Suzuki & Hajime Uchimura (Polyphony Digital Inc.)** (`https://blog.selfshadow.com/publications/s2025-shading-course/`) | MIT | `port/third_party/gt7_tone_mapping`, HDR display tone-mapping operator. |
| **LZMA SDK** | **Igor Pavlov (7-Zip)** | Public Domain | `port/third_party/lzma` (Android Steam depot unpacking). |
| **DualSense Trigger Effects & PS5 HID Format** | **John "Nielk1" Klein** (`TriggerEffectGenerator.cs` rev 6, MIT) + **Sam Lantinga & SDL contributors** (`SDL_hidapi_ps5.c` in SDL `3.4.16`, zlib) → **PeterRichardsonGolf** (OpenCE PR #549) → **chester (`chestahh`)** (GulchCE `7d162125c`) | MIT / zlib / AGPL-3.0-or-later | `port/linux/src/dualsense.c`, `port/linux/src/dualsense_rules.c` (10-zone Feedback/Weapon/Vibration trigger packing & lightbar palette). |
| **Xbox IMA ADPCM** | **Interactive Multimedia Association (IMA)** / Xbox 36-byte block IMA ADPCM format | Public Spec | `port/linux/src/xbox_adpcm.h`, `port/openforge/src/openforge_audio_import.c`. |

---

## 4. Community Reverse-Engineering & Halo Format Research

- **OpenSauce (`v4.0.0`, `GPL-3.0`) — Kornner Studios (`Kornman00` / Sean Cooper & contributors)**
  - Referenced for Custom Edition cache header layout (`CACHE_HEADER_OPENSAUCE_OFFSET` / `yelo` detection), tag index structures, `structure_bsp` headers, lightmaps, and PC shader definitions (`port/linux/game/cache_file_formats.c`, `custom_edition_bitmaps.c`, and OpenForge's CE `v609` baker/validator).
- **Chimera & Invader (`GPL-3.0-only`) — SnowyMouse (`Kavawuvi`)** (`https://github.com/SnowyMouse/chimera`, `Invader`)
  - Adapted in OpenCE (`cache_file_formats.c`, `custom_edition_behaviours.inc`) for Halo PC/CE HUD placement high-res scaling rules, `hud_number_scale` digit halving, weapon firing/bitmap scale flags, and the per-map Gearbox compatibility table; also informs Halo PC/CE tag structure metadata used when baking vanilla CE maps.
- **Halo PC Restored (`Aerocatia/halopc-restored`) — Aerocatia & Jessie**
  - High-resolution Halo PC HUD restoration and bitmap flag research that OpenCE's High-Res HUD (`hud_hires.c`, `cache_file_formats.c`) and OpenForge's CE HUD baking path build on.

---

## 5. Artwork, Fonts, Voice Audio & Word Lists

| Asset | Original Creator / Upstream | License | Location / Usage |
| --- | --- | --- | --- |
| **Game & Window Icon** | **ORION** | Project License | `port/assets/icon/` (`opence-icon.ico`) |
| **High-Res HUD & Reticle Redraws** | **MrBruh**, from reference photos by **Aerocatia** (built on **Aerocatia & Jessie**'s *Halo PC Restored*) | Project License | `port/assets/hud/`, `port/linux/src/hud_hires.c`, baked by `openforge_xbox_to_ce.c` |
| **Controller Face Buttons (`A`/`B`/`X`/`Y`)** | **saulob** | Project License | `port/assets/buttons/` |
| **Menu Mouse Cursor** | **pugzysixtyfour** | Project License | `port/assets/cursor/` |
| **4K Main Menu Halo Logo** | **NinjaMilez** | Project License | `port/assets/menus/svg/shell/main_menu/halo_logo.png` |
| **Talking Timer Voice (`talking-timer.bin`)** | **Rose on Toast** (`https://www.instagram.com/NyxFinSharkCat/`), relayed by **Luke Smith** (filtered & Opus-encoded by OpenCE) | **CC BY 4.0** | `port/assets/sound/talking_timer/`, `talking-timer.bin`, `talking-timer-voice-LICENSE.txt` |
| **Overpass Fonts (`Overpass-750/900.ttf`)** | **Delve Withrington / Red Hat, Inc.** | **SIL OFL 1.1** | `port/assets/fonts/Overpass-*.ttf`, `port/linux/src/text_hires.c` |
| **Newtown → OpenCE Font (`OpenCE-Regular.ttf`)** | **Roger White** (Newtown, 1994; respaced as `OpenCE-Regular.ttf` by OpenCE) | **Public Domain** | `port/assets/fonts/`, `tools/openforge_menus.py` (OpenForge & OpenCE menu titles/buttons) |
| **UI & Voice Chat Icons (`Lucide 1.53.0`)** | **Lucide Icons and Contributors** (`https://lucide.dev`: `volume-2`, `volume-x`, `triangle-alert`, `circle-x`) | **ISC License** | `port/assets/icons/lucide/` |
| **Streamer Mode Profanity Word List** | **Surge AI** ("The Obscenity List") | **MIT** | `port/assets/text_filter/`, `port/linux/game/text_filter_terms.inc` |
| **English Word List (`words_alpha.txt`)** | **dwyl and contributors** (`https://github.com/dwyl/english-words`) | **The Unlicense** | `port/third_party/english-words/`, `tools/text_filter_terms.py` |
