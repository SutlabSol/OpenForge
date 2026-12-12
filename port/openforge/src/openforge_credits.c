/*
 * OPENFORGE_CREDITS.C
 *
 * Scrollable Main Menu Credits & Provenance Viewer:
 * - Category tabs: All Credits | Core & Halo | Libraries | Art & Audio
 * - Smooth Auto-Scroll (loops cleanly at end, auto-pauses on manual scroll)
 * - Full keyboard, mouse wheel, and controller navigation
 * - Traces every borrowed library, upstream fork, format reference, font,
 *   voice line, artwork, and word list back to its original author(s)
 */

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_engine.h"
#include "openforge_ui_panels.h"
#include "openforge_credits.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

extern void ui_widgets_inhibit_processing(boolean inhibit);
extern short forge_key_state(int vk);
extern int openforge_hooks_poll_ui_wheel_and_rclick(int *out_wheel, int *out_rclick);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);

#ifndef VK_PRIOR
#define VK_PRIOR 0x21
#endif
#ifndef VK_NEXT
#define VK_NEXT  0x22
#endif
#ifndef VK_END
#define VK_END   0x23
#endif
#ifndef VK_HOME
#define VK_HOME  0x24
#endif
#ifndef VK_SPACE
#define VK_SPACE 0x20
#endif

enum of_credit_cat
{
	OF_CRED_CAT_CORE = 1,
	OF_CRED_CAT_LIBS = 2,
	OF_CRED_CAT_ART  = 3
};

enum of_credit_row_kind
{
	OF_CRED_SECTION = 0,
	OF_CRED_ITEM    = 1,
	OF_CRED_DETAIL  = 2,
	OF_CRED_CHAIN   = 3
};

struct of_credit_entry
{
	int category;
	int kind;
	char const *label;
	char const *value;
	char const *note;
};

#define OF_CRED_AUTO_RATE_ROWS_PER_SEC 0.85f
#define OF_CRED_END_PAUSE_SEC          3.00f
#define OF_CRED_HOLD_SCROLL_SPEED      10.0f
#define OF_CRED_MAX_FILTERED           256

static struct of_credit_entry const s_credits[] = {
	/* ================= CORE & HALO PROVENANCE ================= */
	{ OF_CRED_CAT_CORE, OF_CRED_SECTION,
	  "=== OPENFORGE & HALO ENGINE CHAIN ===", "AGPL-3.0-or-later",
	  "Provenance chain from Bungie's Xbox 2342 build through OpenCE to OpenForge." },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "OpenForge Studio & Map Baker", "Mota-lev (SutlabSol)",
	  "OpenForge v" OPENFORGE_VERSION_STRING " — In-engine 3D Forge, Studios & Bakers (AGPL-3.0-or-later)." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Author of: 3D Forge, Tag Browser/GC, CE & MCC Bakers, Studios, Packs, Co-Op", NULL,
	  "port/openforge/src/*.c & tools/openforge*.py — Mota-lev (SutlabSol)." },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "OpenCE Engine Port", "OpenCommunityEdition",
	  "Cross-platform SDL3/OpenGL port, CE/MCC loaders, P2P & Modern Shadows." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Authors: Jonas Volman (@bnunu), MrBruh, Guven, chester (chestahh) & team", NULL,
	  "Marco Cilloni, lflo5727, PeterRichardsonGolf, trevorm7, biu788 (AGPL-3.0 / CC0)." },
	{ OF_CRED_CAT_CORE, OF_CRED_CHAIN,
	  "  Trace: punpckhdq/halo -> bnunu/halo-1 (CC0) -> OpenCE -> OpenForge", NULL,
	  "https://github.com/OpenCommunityEdition/OpenCE" },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "GulchCE DualSense & Renderer Fixes", "chester (chestahh)",
	  "DualSense trigger routing, feedback fixes & regression tests via OpenCE." },
	{ OF_CRED_CAT_CORE, OF_CRED_CHAIN,
	  "  Trace: chestahh/GulchCE -> OpenCE PRs -> OpenForge engine base", NULL,
	  "https://github.com/chestahh/GulchCE" },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "Xbox Halo Decompilation (bnunu/halo-1)", "Jonas Volman (@bnunu)",
	  "Decompilation fork under CC0-1.0 that OpenCE originally forked from." },
	{ OF_CRED_CAT_CORE, OF_CRED_CHAIN,
	  "  Trace: punpckhdq/halo (Xbox build 2342) -> bnunu/halo-1 -> OpenCE", NULL,
	  "https://github.com/bnunu/halo-1 (CC0-1.0)" },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "Original Xbox 2342 Decompilation", "punpckhdq/halo",
	  "Decompilation of Xbox Halo build 01.01.14.2342 (cachebeta.exe) -> source/." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  License: CC0-1.0 before 17 Oct 2026; AGPL-3.0-or-later from 17 Oct 2026", NULL,
	  "https://github.com/punpckhdq/halo" },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "Halo: Combat Evolved & Cache Formats", "Bungie / Gearbox / 343",
	  "No game data is shipped; trademarks & Halo assets belong to Microsoft Corp." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Xbox Engine: Bungie | PC/CE v609: Gearbox Software | MCC v13: Saber & 343", NULL,
	  "Halo (c) Microsoft Corporation — unofficial community port & modding studio." },

	{ OF_CRED_CAT_CORE, OF_CRED_SECTION,
	  "=== HALO RESEARCH & COMPATIBILITY REFS ===", "Community Specs",
	  "Open-source Halo tools & reverse-engineering specs referenced by the codebase." },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "OpenSauce (CE Cache & Shader Specs)", "Kornner Studios (Kornman00)",
	  "Kornman00 / Sean Cooper & contributors (GPL-3.0) — CE v609 format reference." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Used in: cache_file_formats.c, custom_edition_bitmaps.c & CE v609 baker", NULL,
	  "OpenSauce v4.0.0 cache header, tag index, BSP & shader struct references." },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "Chimera & Invader (HUD & Map Hacks)", "SnowyMouse (Kavawuvi)",
	  "Adapted from Chimera & Invader tag schemas (GPL-3.0-only)." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Used in: custom_edition_behaviours.inc, cache_file_formats.c, CE HUD bake", NULL,
	  "https://github.com/SnowyMouse/chimera — Gearbox HUD scale, digits & map hacks." },

	{ OF_CRED_CAT_CORE, OF_CRED_ITEM,
	  "Halo PC Restored (HD HUD Reference)", "Aerocatia & Jessie",
	  "https://github.com/Aerocatia/halopc-restored — HD HUD restoration research." },
	{ OF_CRED_CAT_CORE, OF_CRED_DETAIL,
	  "  Used in: hud_hires.c, cache_file_formats.c & OpenForge CE HUD baker", NULL,
	  "High-res HUD placement flags & artwork foundation built by Aerocatia & Jessie." },

	/* ================= BORROWED & THIRD-PARTY LIBRARIES ================= */
	{ OF_CRED_CAT_LIBS, OF_CRED_SECTION,
	  "=== OPENFORGE DIRECT CODE LIBRARIES ===", "7 Libraries",
	  "Vendored C libraries compiled directly into OpenForge modules." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Zstandard (zstd 1.5.7)", "Yann Collet / Meta",
	  "BSD 3-Clause — Fast lossless decompression for .ofpack asset vaults." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_zstd.c & openforge_packs.c (.ofpack) + Android host", NULL,
	  "Origin: Yann Collet & Meta Platforms (port/third_party/zstd)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "bcdec (BC1/BC2/BC3/BC7 Block Decoder)", "Sergii Kudlai (iOrange)",
	  "MIT / The Unlicense — Unmodified bcdec.h (rev 80859ed)." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_mcc_bitm.c & OpenCE mcc_bitmaps.c (MCC/CE textures)", NULL,
	  "Origin: https://github.com/iOrange/bcdec (Sergii Kudlai, 2022)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "stb_vorbis v1.22 (Ogg Vorbis)", "Sean Barrett & team",
	  "Public Domain / MIT — Bounds-hardened by OpenCE for untrusted CE maps." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_audio_import.c & OpenCE custom_edition_sounds.c", NULL,
	  "Origin: https://github.com/nothings/stb (Sean Barrett, RAD Game Tools)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "zlib 1.3.2 (Deflate & Inflate)", "Jean-loup Gailly & Mark Adler",
	  "zlib License (RFC 1950/1951) — Prefixed z_ build in port/third_party/zlib." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: baker, slim_map, stock_index, blam/packs, preflight ZIP & PNGs", NULL,
	  "Origin: https://zlib.net/ (Jean-loup Gailly & Mark Adler, 1995-2026)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "tomlc17 (TOML v1.1 Parser)", "CK Tan",
	  "MIT License — Unmodified release R260821 (port/third_party/tomlc17)." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_profiles_io.c (.ofprofile) & OpenCE port_config.c", NULL,
	  "Origin: https://github.com/cktan/tomlc17 (CK Tan, 2024-2026)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Monocypher 4.0.3 (Ed25519 Crypto)", "Loup Vaillant, M. Savage & F. Scotoni",
	  "CC0-1.0 / BSD 2-Clause — Unmodified crypto in port/third_party/monocypher." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_profiles_io.c (Hub sig verify) & OpenCE p2p_crypto.c", NULL,
	  "Origin: https://monocypher.org (Loup Vaillant, Michael Savage, Fabio Scotoni)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "SDL3 3.4.16 (Audio/Window/Input/Gamepad)", "Sam Lantinga & SDL contributors",
	  "zlib License — Live audition audio, URLs, GL window, events & controllers." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_host_sdl.c & OpenCE port/linux/src platform layer", NULL,
	  "Origin: https://github.com/libsdl-org/SDL (release 3.4.16)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_SECTION,
	  "=== ENGINE LIBRARIES & FORMAT TRACES ===", "OpenCE Base",
	  "Additional third-party libraries & hardware specs inside OpenCE's runtime." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "stb_truetype v1.26 (Font Rasterizer)", "Sean Barrett (RAD Game Tools)",
	  "Public Domain / MIT — High-resolution TrueType UI & Forge text rendering." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/text_hires.c (also draws all OpenForge overlays)", NULL,
	  "Origin: https://github.com/nothings/stb (Sean Barrett, 2017)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "musl libc math 1.2.5 (trig/pow/log)", "Rich Felker & musl contributors",
	  "MIT License — Deterministic cross-port math for lockstep simulation." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/include/halo_math.h & Co-Op / multiplayer deterministic ticks", NULL,
	  "Origin: https://musl.libc.org (Rich Felker et al., 2005-2020)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Expat 2.8.5 (XML Menu Parser)", "James Clark, C. Cooper & S. Pipping",
	  "MIT License — Parses Halo CE XML screens & main_menu.openforge.port.xml." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/menu_files.c (all CE & OpenForge main menus)", NULL,
	  "Origin: https://github.com/libexpat/libexpat (release R_2_8_5)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Opus Codec (RFC 6716)", "Xiph.Org, J-M. Valin, Skype & contributors",
	  "BSD 3-Clause — Voice chat compression & Talking Timer Opus clips." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: network voice chat & port/linux/src/talking_timer_audio.c", NULL,
	  "Xiph.Org, Valin, Terriberry, Skype, Octasic, CSIRO, Maxwell, Mozilla, Amazon." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "KCP 2.1.1+ (Reliable ARQ Protocol)", "Lin Wei (skywind3000)",
	  "MIT License — Reliable UDP/WebRTC tunnel stream for internet play." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/p2p.c (shared by P2P Co-Op Forge & Test Mode)", NULL,
	  "Origin: https://github.com/skywind3000/kcp (Lin Wei)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Mbed TLS 3.6.7 (DTLS & HTTPS)", "Mbed TLS contributors",
	  "Apache-2.0 / GPL-2.0-or-later — DTLS 1.2 for WebRTC & HTTPS updater." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/posix_dtls.c & posix_update.c", NULL,
	  "Origin: https://github.com/Mbed-TLS/mbedtls (3.6 LTS)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "MiniUPnPc 2.3.3 (UPnP IGD)", "Thomas Bernard (MiniUPnP)",
	  "BSD 3-Clause — Automatic UDP router port forwarding for P2P hosting." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/windows/src/win32_upnp.c & posix_upnp.c", NULL,
	  "Origin: https://github.com/miniupnp/miniupnp (Thomas Bernard)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "jsmn (Minimal JSON Tokenizer)", "Serge A. Zaitsev",
	  "MIT License — Parses server browser & dedicated server JSON payloads." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/server_json.c & master_list.c", NULL,
	  "Origin: https://github.com/zserge/jsmn (Serge A. Zaitsev)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "SMAA (Subpixel Morphological AA)", "Jorge Jimenez & Iryoku team",
	  "MIT License — Post-process screen-space antialiasing." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/linux/src/xgpu_post.c (display.anti_aliasing = smaa)", NULL,
	  "Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro & Diego Gutierrez." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "GT7 Tone Mapping (SIGGRAPH 2025)", "Yasutomi, Suzuki & Uchimura (PDI)",
	  "MIT License — Polyphony Digital Inc. sample HDR tone mapper." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: display.hdr_tone_mapping = gt7 (port/third_party/gt7_tone_mapping)", NULL,
	  "Kenichiro Yasutomi, Kentaro Suzuki & Hajime Uchimura (Polyphony Digital)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "LZMA SDK (Decompressor)", "Igor Pavlov (7-Zip)",
	  "Public Domain — Unmodified LzmaDec from 7-Zip C SDK." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: port/third_party/lzma (Android Steam depot VZa unpacking)", NULL,
	  "Origin: 7-Zip / Igor Pavlov." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "DualSense Adaptive Trigger Format", "John 'Nielk1' Klein / SDL PS5",
	  "MIT & zlib — Feedback, Weapon & Vibration trigger effect packing + HID." },
	{ OF_CRED_CAT_LIBS, OF_CRED_CHAIN,
	  "  Trace: Nielk1 TriggerEffectGen + SDL -> PeterRichardsonGolf -> chester -> OpenCE", NULL,
	  "dualsense.c & dualsense_rules.c (port/third_party/dualsense)." },

	{ OF_CRED_CAT_LIBS, OF_CRED_ITEM,
	  "Xbox IMA ADPCM Audio Codec", "IMA / Xbox 36-byte block spec",
	  "Shared block encoder/decoder for Xbox 4:1 ADPCM sound permutations." },
	{ OF_CRED_CAT_LIBS, OF_CRED_DETAIL,
	  "  Used in: openforge_audio_import.c & OpenCE xbox_adpcm.h", NULL,
	  "Standard IMA ADPCM 64-sample / 36-byte block quantization." },

	/* ================= ARTWORK, FONTS, AUDIO & WORD LISTS ================= */
	{ OF_CRED_CAT_ART, OF_CRED_SECTION,
	  "=== ARTWORK, FONTS, VOICE & DATA ===", "Assets",
	  "Original artists, voice talent, typographers, icon sets & word datasets." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Game & Window Icon", "ORION",
	  "Launcher, taskbar & OpenForge.exe window icon (port/assets/icon)." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "High-Resolution HUD & Reticle Redraws", "MrBruh (ref: Aerocatia & Jessie)",
	  "Hand-redrawn HD meters, scopes, weapon icons & reticles (port/assets/hud)." },
	{ OF_CRED_CAT_ART, OF_CRED_CHAIN,
	  "  Trace: Aerocatia & Jessie (halopc-restored) + ref photos -> MrBruh -> OpenCE/Forge", NULL,
	  "Also baked directly into Xbox -> CE v609 maps by openforge_xbox_to_ce.c." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Controller A / B / X / Y Button Art", "saulob",
	  "Hand-drawn menu & HUD controller face buttons (port/assets/buttons)." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Menu Mouse Cursor", "pugzysixtyfour",
	  "Blue menu arrow cursor artwork (port/assets/cursor)." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "4K Main Menu Halo Logo", "NinjaMilez",
	  "Vector-redrawn main menu Halo logo (port/assets/menus/svg/.../halo_logo.png)." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Talking Timer Voice Clips", "Rose on Toast",
	  "CC BY 4.0 — 42 timer callouts (NyxFinSharkCat); relayed by Luke Smith." },
	{ OF_CRED_CAT_ART, OF_CRED_DETAIL,
	  "  Used in: talking-timer.bin (packaged with OpenForge Standalone)", NULL,
	  "https://www.instagram.com/NyxFinSharkCat/ — licensed CC BY 4.0." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Overpass Typeface (900 & 750)", "Delve Withrington / Red Hat, Inc.",
	  "SIL OFL 1.1 — Replaces commercial Interstate HUD/UI font cleanly." },
	{ OF_CRED_CAT_ART, OF_CRED_DETAIL,
	  "  Used in: port/assets/fonts/Overpass-*.ttf & text_hires.c UI text", NULL,
	  "Open-source Highway Gothic typeface by Red Hat / Delve Withrington." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Newtown / OpenCE Title & Button Font", "Roger White (1994)",
	  "Public Domain — Respaced as OpenCE-Regular.ttf by OpenCE." },
	{ OF_CRED_CAT_ART, OF_CRED_DETAIL,
	  "  Used in: tools/openforge_menus.py (Main Menu buttons) & port/assets/titles", NULL,
	  "Original public-domain Newtown font by Roger White (1994)." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Lucide Icons 1.53.0", "Lucide Icons and Contributors",
	  "ISC License — volume-2, volume-x, triangle-alert, circle-x UI icons." },
	{ OF_CRED_CAT_ART, OF_CRED_DETAIL,
	  "  Used in: voice chat speaker & Mods menu warning icons (port/assets/icons)", NULL,
	  "https://lucide.dev — Lucide Icons 1.53.0 (c) 2026." },

	{ OF_CRED_CAT_ART, OF_CRED_ITEM,
	  "Streamer Mode Profanity & Word Lists", "Surge AI & dwyl contributors",
	  "MIT (Surge AI 'The Obscenity List') & Unlicense (dwyl/english-words)." },
	{ OF_CRED_CAT_ART, OF_CRED_DETAIL,
	  "  Used in: port/assets/text_filter/ & port/linux/game/text_filter_terms.inc", NULL,
	  "Reviewed profanity filter lists powered by Surge AI & dwyl english-words." }
};

static struct
{
	int initialized;
	int ui_active;
	int prev_inited;
	int visible_rows;
	int tab;
	int auto_scroll;
	float auto_pos;
	float end_pause_timer;
	float hold_pos;
	int scroll;
	int cursor;
	int filtered_idx[OF_CRED_MAX_FILTERED];
	int filtered_count;
} s_cr;

static void cr_rebuild_filter(void)
{
	int i;
	int total = (int)(sizeof(s_credits) / sizeof(s_credits[0]));
	s_cr.filtered_count = 0;
	for (i = 0; i < total && s_cr.filtered_count < OF_CRED_MAX_FILTERED; i++)
	{
		if (s_cr.tab == 0 || s_credits[i].category == s_cr.tab)
			s_cr.filtered_idx[s_cr.filtered_count++] = i;
	}
	if (s_cr.filtered_count <= 0)
	{
		s_cr.scroll = 0;
		s_cr.cursor = 0;
		s_cr.auto_pos = 0.0f;
		s_cr.hold_pos = 0.0f;
		return;
	}
	if (s_cr.cursor >= s_cr.filtered_count)
		s_cr.cursor = s_cr.filtered_count - 1;
	if (s_cr.cursor < 0)
		s_cr.cursor = 0;
}

static int cr_vis_rows(void)
{
	return (s_cr.visible_rows > 0) ? s_cr.visible_rows : OF_PANEL_MAX_VISIBLE_ROWS;
}

static int cr_max_scroll(void)
{
	int max_s = s_cr.filtered_count - cr_vis_rows();
	return max_s > 0 ? max_s : 0;
}

static void cr_clamp_scroll(void)
{
	int vis_rows = cr_vis_rows();
	int max_s = cr_max_scroll();
	if (s_cr.scroll < 0)
		s_cr.scroll = 0;
	if (s_cr.scroll > max_s)
		s_cr.scroll = max_s;
	if (s_cr.cursor < 0)
		s_cr.cursor = 0;
	if (s_cr.cursor >= s_cr.filtered_count)
		s_cr.cursor = s_cr.filtered_count > 0 ? s_cr.filtered_count - 1 : 0;
	if (s_cr.cursor < s_cr.scroll)
		s_cr.cursor = s_cr.scroll;
	if (s_cr.cursor >= s_cr.scroll + vis_rows)
		s_cr.cursor = s_cr.scroll + vis_rows - 1;
	if (s_cr.cursor >= s_cr.filtered_count)
		s_cr.cursor = s_cr.filtered_count > 0 ? s_cr.filtered_count - 1 : 0;
}

static void cr_step_manual(int delta)
{
	int vis_rows = cr_vis_rows();
	int max_s = cr_max_scroll();
	s_cr.auto_scroll = 0;
	s_cr.end_pause_timer = 0.0f;
	s_cr.scroll += delta;
	if (s_cr.scroll < 0)
		s_cr.scroll = 0;
	if (s_cr.scroll > max_s)
		s_cr.scroll = max_s;
	s_cr.cursor += delta;
	if (s_cr.cursor < s_cr.scroll)
		s_cr.cursor = s_cr.scroll;
	if (s_cr.cursor >= s_cr.scroll + vis_rows)
		s_cr.cursor = s_cr.scroll + vis_rows - 1;
	cr_clamp_scroll();
	s_cr.auto_pos = (float)s_cr.scroll;
	s_cr.hold_pos = (float)s_cr.scroll;
}

static void cr_select_tab(int tab)
{
	s_cr.tab = ((tab % 4) + 4) % 4;
	s_cr.scroll = 0;
	s_cr.cursor = 0;
	s_cr.auto_pos = 0.0f;
	s_cr.hold_pos = 0.0f;
	s_cr.end_pause_timer = 0.0f;
	s_cr.auto_scroll = (s_cr.tab == 0) ? 1 : 0;
	cr_rebuild_filter();
}

void openforge_credits_enter(void)
{
	if (!s_cr.initialized)
	{
		memset(&s_cr, 0, sizeof(s_cr));
		s_cr.initialized = 1;
	}
	s_cr.prev_inited = 0;
	if (s_cr.visible_rows <= 0)
		s_cr.visible_rows = OF_PANEL_MAX_VISIBLE_ROWS;
	openforge_hooks_poll_ui_wheel_and_rclick(NULL, NULL);
	cr_select_tab(0);
	s_cr.auto_scroll = 1;
	s_cr.ui_active = 1;
	ui_widgets_inhibit_processing(TRUE);
}

void openforge_credits_exit(void)
{
	if (s_cr.ui_active)
	{
		s_cr.ui_active = 0;
		ui_widgets_inhibit_processing(FALSE);
	}
}

int openforge_credits_active(void)
{
	return s_cr.ui_active;
}

static void cr_advance_auto(float dt)
{
	int max_s;
	if (!s_cr.auto_scroll || dt <= 0.0f)
		return;
	max_s = cr_max_scroll();
	if (max_s <= 0)
		return;

	if (s_cr.scroll >= max_s && s_cr.end_pause_timer < OF_CRED_END_PAUSE_SEC)
	{
		s_cr.end_pause_timer += dt;
		if (s_cr.end_pause_timer >= OF_CRED_END_PAUSE_SEC)
		{
			s_cr.end_pause_timer = 0.0f;
			s_cr.auto_pos = 0.0f;
			s_cr.hold_pos = 0.0f;
			s_cr.scroll = 0;
			s_cr.cursor = 0;
		}
		return;
	}

	s_cr.auto_pos += dt * OF_CRED_AUTO_RATE_ROWS_PER_SEC;
	if ((int)s_cr.auto_pos >= max_s)
	{
		s_cr.auto_pos = (float)max_s;
		s_cr.scroll = max_s;
		s_cr.end_pause_timer = 0.0f;
	}
	else
	{
		s_cr.scroll = (int)s_cr.auto_pos;
	}
	s_cr.hold_pos = (float)s_cr.scroll;
	cr_clamp_scroll();
}

void openforge_credits_update(float dt)
{
	static int pu, pd, pl, pr, pq, pe, ppg_u, ppg_d, phome, pend, psp, pent, pesc;
	int cu, cd, cl, cr, cq, ce, cpg_u, cpg_d, chome, cend, csp, cent, cesc;
	int wheel = 0, rclick = 0;
	int held_dir = 0;

	if (!s_cr.ui_active)
		return;

	if (openforge_hooks_poll_ui_wheel_and_rclick(&wheel, &rclick))
	{
		if (rclick > 0)
		{
			openforge_credits_exit();
			return;
		}
		if (wheel != 0)
			cr_step_manual(-wheel * 2);
	}

	cu = ((forge_key_state(VK_UP) & 0x8000) != 0) || ((forge_key_state('W') & 0x8000) != 0) ||
		forge_gp_button_down(FORGE_GP_DPAD_UP);
	cd = ((forge_key_state(VK_DOWN) & 0x8000) != 0) || ((forge_key_state('S') & 0x8000) != 0) ||
		forge_gp_button_down(FORGE_GP_DPAD_DOWN);
	cl = ((forge_key_state(VK_LEFT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_LEFT);
	cr = ((forge_key_state(VK_RIGHT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_RIGHT);
	cq = ((forge_key_state('Q') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_LB);
	ce = ((forge_key_state('E') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_RB);
	cpg_u = (forge_key_state(VK_PRIOR) & 0x8000) != 0;
	cpg_d = (forge_key_state(VK_NEXT) & 0x8000) != 0;
	chome = (forge_key_state(VK_HOME) & 0x8000) != 0;
	cend = (forge_key_state(VK_END) & 0x8000) != 0;
	csp = (forge_key_state(VK_SPACE) & 0x8000) != 0;
	cent = ((forge_key_state(VK_RETURN) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_A);
	cesc = ((forge_key_state(VK_ESCAPE) & 0x8000) != 0) || ((forge_key_state(VK_BACK) & 0x8000) != 0) ||
		forge_gp_button_down(FORGE_GP_B);

	if (!s_cr.prev_inited)
	{
		pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce;
		ppg_u = cpg_u; ppg_d = cpg_d; phome = chome; pend = cend;
		psp = csp; pent = cent; pesc = cesc;
		s_cr.prev_inited = 1;
		return;
	}

	if (cesc && !pesc)
	{
		openforge_credits_exit();
	}
	else
	{
		if ((cq && !pq) || (cl && !pl))
			cr_select_tab(s_cr.tab - 1);
		if ((ce && !pe) || (cr && !pr))
			cr_select_tab(s_cr.tab + 1);

		if (cu && !pu)
			cr_step_manual(-1);
		if (cd && !pd)
			cr_step_manual(1);
		if (cpg_u && !ppg_u)
			cr_step_manual(-8);
		if (cpg_d && !ppg_d)
			cr_step_manual(8);
		if (chome && !phome)
			cr_step_manual(-s_cr.filtered_count);
		if (cend && !pend)
			cr_step_manual(s_cr.filtered_count);

		if ((csp && !psp) || (cent && !pent))
		{
			if (!s_cr.auto_scroll && s_cr.scroll >= cr_max_scroll())
			{
				s_cr.scroll = 0;
				s_cr.cursor = 0;
				s_cr.auto_pos = 0.0f;
				s_cr.hold_pos = 0.0f;
			}
			s_cr.auto_scroll = !s_cr.auto_scroll;
			s_cr.end_pause_timer = 0.0f;
			s_cr.auto_pos = (float)s_cr.scroll;
		}

		if (cu && !cd && pu)
			held_dir = -1;
		else if (cd && !cu && pd)
			held_dir = 1;

		if (held_dir != 0 && dt > 0.0f)
		{
			int max_s = cr_max_scroll();
			int next_scroll;
			s_cr.auto_scroll = 0;
			s_cr.end_pause_timer = 0.0f;
			s_cr.hold_pos += (float)held_dir * dt * OF_CRED_HOLD_SCROLL_SPEED;
			if (s_cr.hold_pos < 0.0f)
				s_cr.hold_pos = 0.0f;
			if (s_cr.hold_pos > (float)max_s)
				s_cr.hold_pos = (float)max_s;
			next_scroll = (int)(s_cr.hold_pos + 0.5f);
			if (next_scroll != s_cr.scroll)
			{
				int diff = next_scroll - s_cr.scroll;
				s_cr.scroll = next_scroll;
				s_cr.cursor += diff;
				cr_clamp_scroll();
			}
			s_cr.auto_pos = (float)s_cr.scroll;
		}
		else
		{
			cr_advance_auto(dt);
		}
	}

	pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce;
	ppg_u = cpg_u; ppg_d = cpg_d; phome = chome; pend = cend;
	psp = csp; pent = cent; pesc = cesc;
}

void openforge_credits_draw(
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	long font_index)
{
	struct of_panel_layout lay;
	char const *tabs[4] = { "All Credits", "Core & Halo", "Libraries", "Art & Audio" };
	char hdr_right[48], subline[160], status_line[160];
	int vis;
	int first_vis, last_vis;

	if (!s_cr.ui_active)
		return;
	if (!s_cr.initialized)
		openforge_credits_enter();

	of_panel_compute_layout(
		win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_CENTER_BROWSER, 4, 0, 1, &lay);
	s_cr.visible_rows = lay.max_visible_rows;
	cr_clamp_scroll();

	snprintf(hdr_right, sizeof(hdr_right), "v%s | %s",
		OPENFORGE_VERSION_STRING, s_cr.auto_scroll ? "AUTO" : "PAUSE");

	status_line[0] = '\0';
	if (s_cr.filtered_count > 0 && s_cr.cursor >= 0 && s_cr.cursor < s_cr.filtered_count)
	{
		struct of_credit_entry const *cur = &s_credits[s_cr.filtered_idx[s_cr.cursor]];
		if (cur->note && cur->note[0])
			snprintf(status_line, sizeof(status_line), "%s", cur->note);
	}

	of_panel_draw_frame(
		&lay, font_index,
		"OPENFORGE CREDITS & PROVENANCE", hdr_right,
		tabs, s_cr.tab, status_line,
		"[UP/DN/WHL] Scroll  [SPACE] Auto  [Q/E] Tab  [HOME/END] Jump  [ESC] Close");

	first_vis = s_cr.filtered_count > 0 ? (s_cr.scroll + 1) : 0;
	last_vis = s_cr.scroll + lay.max_visible_rows;
	if (last_vis > s_cr.filtered_count)
		last_vis = s_cr.filtered_count;
	snprintf(subline, sizeof(subline),
		"Rows %d-%d of %d  |  Auto-Scroll: %s  |  Original Author -> Upstream -> OpenForge",
		first_vis, last_vis, s_cr.filtered_count,
		s_cr.auto_scroll ? "ON" : "PAUSED");
	of_panel_truncate_text(subline, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, subline, sizeof(subline));
	openforge_ui_draw_str_box(
		0, font_index,
		lay.subbar_rect.x0, lay.subbar_rect.y0,
		lay.subbar_rect.x1, lay.subbar_rect.y1,
		0, subline, 0xFF9CD4FFu);

	for (vis = 0; vis < lay.max_visible_rows; vis++)
	{
		int row = s_cr.scroll + vis;
		struct of_credit_entry const *e;
		uint32_t col;
		int sel;
		if (row >= s_cr.filtered_count)
			break;
		e = &s_credits[s_cr.filtered_idx[row]];
		if (e->kind == OF_CRED_SECTION)
			col = 0xFF6EC6FFu;
		else if (e->kind == OF_CRED_ITEM)
			col = 0xFFFFD873u;
		else if (e->kind == OF_CRED_CHAIN)
			col = 0xFF9AC8F0u;
		else
			col = 0xFFD8EEFFu;
		sel = (row == s_cr.cursor) || (e->kind == OF_CRED_SECTION);
		of_panel_draw_row(&lay, font_index, vis, sel, e->label, e->value, col);
	}

	of_panel_draw_scrollbar(&lay, s_cr.filtered_count, s_cr.scroll);
}

static int cr_contains_text(char const *needle)
{
	int i;
	int total = (int)(sizeof(s_credits) / sizeof(s_credits[0]));
	for (i = 0; i < total; i++)
	{
		if (s_credits[i].label && strstr(s_credits[i].label, needle)) return 1;
		if (s_credits[i].value && strstr(s_credits[i].value, needle)) return 1;
		if (s_credits[i].note  && strstr(s_credits[i].note,  needle)) return 1;
	}
	return 0;
}

int openforge_credits_run_self_test(void)
{
	static char const *const k_required_names[] = {
		"Mota-lev (SutlabSol)",
		"punpckhdq",
		"Jonas Volman",
		"chester",
		"Yann Collet",
		"Sergii Kudlai",
		"Sean Barrett",
		"Jean-loup Gailly",
		"Mark Adler",
		"CK Tan",
		"Loup Vaillant",
		"Sam Lantinga",
		"Rich Felker",
		"James Clark",
		"Lin Wei",
		"Thomas Bernard",
		"Serge A. Zaitsev",
		"Jorge Jimenez",
		"Yasutomi",
		"Igor Pavlov",
		"Nielk1",
		"Kornman00",
		"SnowyMouse",
		"Aerocatia",
		"Jessie",
		"MrBruh",
		"ORION",
		"saulob",
		"pugzysixtyfour",
		"NinjaMilez",
		"Rose on Toast",
		"Delve Withrington",
		"Roger White",
		"Lucide",
		"Surge AI",
		"dwyl"
	};
	static short const k_res[][2] = {
		{ 640, 480 }, { 1280, 720 }, { 1920, 1080 }, { 2560, 1080 }, { 3840, 2160 }
	};
	int tab_counts[4];
	int i, max_s;
	int total = (int)(sizeof(s_credits) / sizeof(s_credits[0]));

	memset(&s_cr, 0, sizeof(s_cr));
	s_cr.initialized = 1;
	for (i = 0; i < 4; i++)
	{
		cr_select_tab(i);
		tab_counts[i] = s_cr.filtered_count;
		if (tab_counts[i] <= 0)
		{
			fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: tab %d empty\n", i);
			return 0;
		}
	}
	if (tab_counts[0] != total || tab_counts[1] + tab_counts[2] + tab_counts[3] != tab_counts[0])
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: tab partition mismatch (%d vs %d+%d+%d)\n",
			tab_counts[0], tab_counts[1], tab_counts[2], tab_counts[3]);
		return 0;
	}

	for (i = 0; i < (int)(sizeof(k_required_names) / sizeof(k_required_names[0])); i++)
	{
		if (!cr_contains_text(k_required_names[i]))
		{
			fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: missing traced credit '%s'\n", k_required_names[i]);
			return 0;
		}
	}

	cr_select_tab(0);
	s_cr.auto_scroll = 1;
	max_s = cr_max_scroll();
	if (max_s <= 0)
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: expected scrollable credits list\n");
		return 0;
	}
	for (i = 0; i < 120; i++)
		cr_advance_auto(1.0f);
	if (s_cr.scroll < 0 || s_cr.scroll > max_s)
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: auto-scroll out of range (%d vs %d)\n", s_cr.scroll, max_s);
		return 0;
	}
	cr_step_manual(5);
	if (s_cr.auto_scroll != 0)
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: manual scroll must pause auto-scroll\n");
		return 0;
	}
	cr_step_manual(10000);
	if (s_cr.scroll != max_s)
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: manual scroll upper clamp failed (%d vs %d)\n", s_cr.scroll, max_s);
		return 0;
	}
	cr_step_manual(-10000);
	if (s_cr.scroll != 0 || s_cr.cursor != 0)
	{
		fprintf(stderr, "OPENFORGE CREDITS TEST FAIL: manual scroll lower clamp failed\n");
		return 0;
	}

	for (i = 0; i < (int)(sizeof(k_res) / sizeof(k_res[0])); i++)
	{
		struct of_panel_layout lay;
		char err[256];
		of_panel_compute_layout(0, 0, k_res[i][0], k_res[i][1], OF_PANEL_CENTER_BROWSER, 4, 0, 1, &lay);
		if (!of_panel_verify_layout(&lay, 0, 0, k_res[i][0], k_res[i][1], err, sizeof(err)))
		{
			fprintf(stderr, "OPENFORGE CREDITS TEST FAIL (%dx%d): %s\n", k_res[i][0], k_res[i][1], err);
			return 0;
		}
	}

	printf("OPENFORGE CREDITS TEST PASS: rows=%d (%d+%d+%d) authors=%d scroll=0..%d layouts=5 OK\n",
		tab_counts[0], tab_counts[1], tab_counts[2], tab_counts[3],
		(int)(sizeof(k_required_names) / sizeof(k_required_names[0])), max_s);
	return 1;
}
