/*
 * WIN32_OPENFORGE_FABERLIVE.C
 *
 * FaberOnline v3.0.0 Lite SDK lifecycle bridge + signed asynchronous telemetry
 * uploader for OpenForge (game_id: "openforge").
 * - Standalone: loads FaberOnlineLite.dll on demand via faber_lite_loader.{h,c}
 *   (100% offline-safe when signed out or when FaberOnlineLite.dll is absent).
 * - FaberOnline-managed (HALO_FABERLIVE_OVERLAY=1): keeps Lite DLL dormant,
 *   forwards [Alt+F1] / Guide events to FaberOnline's host overlay event, and
 *   uploads signed telemetry when HALO_FABER_IDENTITY_FILE is provided.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "openforge_faberlive.h"
#include "openforge_version.h"
#include "faber_lite_loader.h"
#include "sha256.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

extern void platform_log(const char *format, ...);
extern void openforge_cosmetics_shutdown(void);
extern void p2p_ed25519_public(const unsigned char seed[32], unsigned char ed25519_public[32], unsigned char x25519_public[32]);
extern void p2p_ed25519_sign(const unsigned char seed[32], const unsigned char public_key[32], const void *message, int length, unsigned char signature[64]);

static int s_fl_initialized = 0;
static volatile LONG s_cosmetics_gen = 1;
static volatile LONG s_sync_running = 0;
static volatile LONG s_sync_requested_np = -1;
static volatile LONG s_shutdown_flag = 0;
static HANDLE s_sync_thread = NULL;
static struct fl_profile_view s_last_fl_prof;
static int s_last_fl_prof_valid = 0;
static int s_last_fl_visor_style = 0;
static int s_last_fl_armor_fx = 0;
static int s_last_fl_visor_enabled = 1;
static int s_last_fl_armor_fx_enabled = 1;
static int s_last_fl_weapon_skin = 0;
static int s_last_fl_armor_skin = 0;
static int s_last_fl_weapon_skins_enabled = 1;
static int s_last_fl_armor_skins_enabled = 1;
static int s_last_fl_np_corner = 0;
static char s_last_fl_armor_line[96] = "";
static ULONGLONG s_last_corner_check_ms = 0;
static FILETIME s_last_hub_cosmetics_mtime;
static int s_last_hub_cosmetics_valid = 0;
static ULONGLONG s_last_hub_check_ms = 0;
static CRITICAL_SECTION s_lobby_armor_cs;
static int s_lobby_cs_init = 0;
static volatile LONG s_lobby_in_flight = 0;
static HANDLE s_lobby_thread = NULL;
static char s_lobby_req_csv[512] = "";
static int s_lobby_resp_ready = 0;
static char s_lobby_resp_buf[4096] = "";

static int of_clamp_int(int v, int lo, int hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static int of_resolve_hub_cosmetics_file(char *out, size_t cap)
{
	char const *mode;
	char const *cf;
	char const *local;
	char buf[MAX_PATH];

	if (!out || cap == 0)
		return 0;
	out[0] = '\0';
	mode = getenv("HALO_SUITE_MODE");
	if (mode && mode[0] &&
		strcmp(mode, "faberce") != 0 &&
		strcmp(mode, "openforge") != 0 &&
		strcmp(mode, "spv3") != 0)
	{
		return 0;
	}
	cf = getenv("HALO_FABER_COSMETICS_FILE");
	if (cf && cf[0])
	{
		snprintf(out, cap, "%s", cf);
		return 1;
	}
	if (s_fl_initialized && !fl_loader_is_hub_managed() && fl_loader_is_ready())
	{
		buf[0] = '\0';
		if (fl_loader_get_extra_cosmetic("cosmetics_file", buf, sizeof(buf)) && buf[0])
		{
			snprintf(out, cap, "%s", buf);
			return 1;
		}
	}
	if (GetFileAttributesA("..\\FaberLive_data") != INVALID_FILE_ATTRIBUTES ||
		GetFileAttributesA("..\\..\\FaberSuite.exe") != INVALID_FILE_ATTRIBUTES)
	{
		snprintf(out, cap, "..\\FaberLive_data\\faberce_cosmetics.txt");
		return 1;
	}
	local = getenv("LOCALAPPDATA");
	if (local && local[0])
	{
		snprintf(out, cap, "%s\\FaberOnline\\cosmetics.txt", local);
		return 1;
	}
	return 0;
}

static void of_ensure_parent_dir(char const *filepath)
{
	char tmp[MAX_PATH];
	size_t i;

	if (!filepath || !filepath[0])
		return;
	snprintf(tmp, sizeof(tmp), "%s", filepath);
	for (i = 0; tmp[i]; i++)
	{
		if ((tmp[i] == '\\' || tmp[i] == '/') && i > 0)
		{
			char saved = tmp[i];
			if (i == 2 && tmp[1] == ':')
				continue;
			tmp[i] = '\0';
			CreateDirectoryA(tmp, NULL);
			tmp[i] = saved;
		}
	}
}

static int of_query_lite_armor_line(char *out, size_t cap)
{
	char buf[96];
	char rbuf[64];
	int has_any = 0;
	int sp = 0, ep = 0, spp = 0, pc = 10, sc = 5, vc = 5;
	int rp[8];
	int i;

	if (!out || cap == 0)
		return 0;
	out[0] = '\0';
	if (!s_fl_initialized || fl_loader_is_hub_managed() || !fl_loader_is_ready())
		return 0;

	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_line", buf, sizeof(buf)) && buf[0])
	{
		size_t blen = strlen(buf);
		while (blen > 0 && (buf[blen - 1] == '\r' || buf[blen - 1] == '\n' || buf[blen - 1] == ' '))
			buf[--blen] = '\0';
		if (blen > 0)
		{
			if (strncmp(buf, "ARMOR:", 6) == 0)
				snprintf(out, cap, "%s", buf);
			else
				snprintf(out, cap, "ARMOR:%s", buf);
			return 1;
		}
	}

	memset(rp, 0, sizeof(rp));
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_species", buf, sizeof(buf)) && buf[0])
	{
		sp = of_clamp_int(atoi(buf), 0, 1);
		has_any = 1;
	}
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("elite_preset", buf, sizeof(buf)) && buf[0])
	{
		ep = of_clamp_int(atoi(buf), 0, 4);
		has_any = 1;
	}
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("spartan_preset", buf, sizeof(buf)) && buf[0])
	{
		spp = of_clamp_int(atoi(buf), 0, 4);
		has_any = 1;
	}
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_primary_color", buf, sizeof(buf)) && buf[0])
	{
		pc = of_clamp_int(atoi(buf), 0, 17);
		has_any = 1;
	}
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_secondary_color", buf, sizeof(buf)) && buf[0])
	{
		sc = of_clamp_int(atoi(buf), 0, 17);
		has_any = 1;
	}
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_visor_color", buf, sizeof(buf)) && buf[0])
	{
		vc = of_clamp_int(atoi(buf), 0, 17);
		has_any = 1;
	}
	rbuf[0] = '\0';
	if (fl_loader_get_extra_cosmetic("armor_regions", rbuf, sizeof(rbuf)) && rbuf[0])
	{
		char *tok;
		i = 0;
		has_any = 1;
		for (tok = rbuf; *tok && i < 8; )
		{
			while (*tok && !isdigit((unsigned char)*tok) && *tok != '-')
				tok++;
			if (!*tok)
				break;
			rp[i++] = of_clamp_int(atoi(tok), 0, 15);
			while (*tok && (isdigit((unsigned char)*tok) || *tok == '-'))
				tok++;
		}
	}
	if (!has_any)
		return 0;
	snprintf(out, cap, "ARMOR:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d",
		sp, ep, spp, pc, sc, vc,
		rp[0], rp[1], rp[2], rp[3], rp[4], rp[5], rp[6], rp[7]);
	return 1;
}

static int of_query_lite_int_cosmetic(const char *key, int def_val, int lo, int hi)
{
	char buf[32];

	if (!key || !key[0] || !s_fl_initialized || fl_loader_is_hub_managed() || !fl_loader_is_ready())
		return def_val;
	buf[0] = '\0';
	if (fl_loader_get_extra_cosmetic(key, buf, sizeof(buf)) && buf[0])
		return of_clamp_int(atoi(buf), lo, hi);
	return def_val;
}

static void of_copy_str(char *dst, size_t cap, char const *src)
{
	if (!dst || cap == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	snprintf(dst, cap, "%s", src);
}

static int of_resolve_cosmetics_dir(char *out, size_t cap)
{
	char const *env_dir;
	char const *local;

	if (!out || cap == 0)
		return 0;
	out[0] = '\0';
	env_dir = getenv("HALO_FABER_COSMETICS_DIR");
	if (env_dir && env_dir[0])
	{
		size_t len;
		snprintf(out, cap, "%s", env_dir);
		len = strlen(out);
		while (len > 0 && (out[len - 1] == '\\' || out[len - 1] == '/'))
			out[--len] = '\0';
		return out[0] != '\0';
	}
	local = getenv("LOCALAPPDATA");
	if (local && local[0])
	{
		snprintf(out, cap, "%s\\FaberOnline\\cosmetics_cache", local);
		return 1;
	}
	return 0;
}

static int of_file_is_valid_png(char const *path)
{
	FILE *f;
	unsigned char sig[8];
	size_t n;
	static const unsigned char k_png[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };

	if (!path || !path[0])
		return 0;
	f = fopen(path, "rb");
	if (!f)
		return 0;
	n = fread(sig, 1, sizeof(sig), f);
	fclose(f);
	return n == sizeof(sig) && memcmp(sig, k_png, sizeof(sig)) == 0;
}

static DWORD WINAPI of_cosmetics_sync_thread(LPVOID unused)
{
	char fg_path[MAX_PATH];
	char bg_path[MAX_PATH];
	char np_path[MAX_PATH];
	LONG np;

	(void)unused;
	for (;;)
	{
		if (!s_shutdown_flag && !fl_loader_is_hub_managed() && fl_loader_is_ready())
		{
			fg_path[0] = '\0';
			bg_path[0] = '\0';
			fl_loader_get_emblem_atlases(fg_path, sizeof(fg_path), bg_path, sizeof(bg_path));
			for (;;)
			{
				if (s_shutdown_flag)
					break;
				np = InterlockedExchange(&s_sync_requested_np, -1);
				if (np < 0)
					break;
				np_path[0] = '\0';
				fl_loader_get_cosmetic_png((int)np, np_path, sizeof(np_path));
			}
			InterlockedIncrement(&s_cosmetics_gen);
		}
		InterlockedExchange(&s_sync_running, 0);
		if (s_shutdown_flag || InterlockedCompareExchange(&s_sync_requested_np, -1, -1) < 0)
			break;
		if (InterlockedCompareExchange(&s_sync_running, 1, 0) != 0)
			break;
	}
	return 0;
}

void openforge_faberlive_request_cosmetics_sync(int nameplate)
{
	HANDLE prev;
	HANDLE th;

	if (!s_fl_initialized || s_shutdown_flag || fl_loader_is_hub_managed() || !fl_loader_is_ready())
		return;
	if (nameplate < 0)
		nameplate = 0;
	InterlockedExchange(&s_sync_requested_np, (LONG)nameplate);
	if (InterlockedCompareExchange(&s_sync_running, 1, 0) != 0)
		return;
	prev = (HANDLE)InterlockedExchangePointer((PVOID *)&s_sync_thread, NULL);
	if (prev)
		CloseHandle(prev);
	th = CreateThread(NULL, 0, of_cosmetics_sync_thread, NULL, 0, NULL);
	if (th)
		InterlockedExchangePointer((PVOID *)&s_sync_thread, th);
	else
		InterlockedExchange(&s_sync_running, 0);
}

static int of_profile_changed(const struct fl_profile_view *a, const struct fl_profile_view *b)
{
	if (a->signed_in != b->signed_in || a->offline != b->offline)
		return 1;
	if (a->nameplate != b->nameplate || a->fg != b->fg || a->bg != b->bg ||
		a->secondary_layer != b->secondary_layer || a->primary_color != b->primary_color ||
		a->secondary_color != b->secondary_color || a->background_color != b->background_color)
		return 1;
	if (strcmp(a->gamertag, b->gamertag) != 0 || strcmp(a->clan_tag, b->clan_tag) != 0)
		return 1;
	return 0;
}

static void of_fl_on_toast(const char *msg)
{
	if (msg && msg[0])
		platform_log("faberonline: %s", msg);
}

static void of_fl_on_cosmetics_updated(void)
{
	InterlockedIncrement(&s_cosmetics_gen);
	platform_log("faberonline: cosmetics cache updated");
}

void openforge_faberlive_init(void)
{
	struct fl_host_callbacks cb;
	struct fl_profile_view prof;

	if (s_fl_initialized)
		return;
	s_shutdown_flag = 0;
	s_fl_initialized = 1;
	s_last_fl_prof_valid = 0;
	s_last_fl_visor_style = 0;
	s_last_fl_armor_fx = 0;
	s_last_fl_visor_enabled = 1;
	s_last_fl_armor_fx_enabled = 1;
	s_last_fl_weapon_skin = 0;
	s_last_fl_armor_skin = 0;
	s_last_fl_weapon_skins_enabled = 1;
	s_last_fl_armor_skins_enabled = 1;
	s_last_fl_np_corner = 0;
	s_last_fl_armor_line[0] = '\0';
	s_last_corner_check_ms = 0;
	s_last_hub_cosmetics_valid = 0;
	if (!s_lobby_cs_init)
	{
		InitializeCriticalSection(&s_lobby_armor_cs);
		s_lobby_cs_init = 1;
	}
	s_lobby_in_flight = 0;
	s_lobby_thread = NULL;
	s_lobby_req_csv[0] = '\0';
	s_lobby_resp_ready = 0;
	s_lobby_resp_buf[0] = '\0';
	memset(&cb, 0, sizeof(cb));
	cb.on_toast = of_fl_on_toast;
	cb.on_cosmetics_updated = of_fl_on_cosmetics_updated;
	if (fl_loader_init(&cb, "openforge", OPENFORGE_VERSION_STRING))
	{
		if (fl_loader_is_hub_managed())
		{
			platform_log("faberonline: hub overlay mode active (HALO_FABERLIVE_OVERLAY=1, Lite DLL dormant)");
		}
		else
		{
			platform_log("faberonline: FaberOnlineLite.dll ready (game_id=openforge, ver=%s)", OPENFORGE_VERSION_STRING);
			s_last_fl_visor_style = of_query_lite_int_cosmetic("visor_style", 0, 0, OPENFORGE_VISOR_STYLE_COUNT - 1);
			s_last_fl_armor_fx = of_query_lite_int_cosmetic("armor_fx", 0, 0, OPENFORGE_ARMOR_FX_COUNT - 1);
			s_last_fl_visor_enabled = of_query_lite_int_cosmetic("visor_enabled", 1, 0, 1);
			s_last_fl_armor_fx_enabled = of_query_lite_int_cosmetic("armor_fx_enabled", 1, 0, 1);
			s_last_fl_weapon_skin = of_query_lite_int_cosmetic("weapon_skin", 0, 0, OPENFORGE_WEAPON_SKIN_COUNT - 1);
			s_last_fl_armor_skin = of_query_lite_int_cosmetic("armor_skin", 0, 0, OPENFORGE_ARMOR_SKIN_COUNT - 1);
			s_last_fl_weapon_skins_enabled = of_query_lite_int_cosmetic("weapon_skins_enabled", 1, 0, 1);
			s_last_fl_armor_skins_enabled = of_query_lite_int_cosmetic("armor_skins_enabled", 1, 0, 1);
			of_query_lite_armor_line(s_last_fl_armor_line, sizeof(s_last_fl_armor_line));
			if (fl_loader_get_profile(&prof))
			{
				s_last_fl_prof = prof;
				s_last_fl_prof_valid = 1;
				if (prof.signed_in && !prof.offline)
					openforge_faberlive_request_cosmetics_sync(prof.nameplate);
			}
		}
	}
	else
	{
		platform_log("faberonline: offline standalone mode (FaberOnlineLite.dll absent or unconfigured)");
	}
	atexit(openforge_faberlive_shutdown);
}

static void of_trim_eol(char *s);

static int of_read_cosmetics_corner(void)
{
	char cf[MAX_PATH];
	FILE *f;
	char line[256];
	int corner = 0;

	if (!of_resolve_hub_cosmetics_file(cf, sizeof(cf)))
		return 0;
	f = fopen(cf, "rb");
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
	{
		of_trim_eol(line);
		if (strncmp(line, "NAMEPLATE_CORNER:", 17) == 0)
		{
			int c = 0;
			if (sscanf(line + 17, "%d", &c) == 1)
				corner = of_clamp_int(c, 0, 3);
			break;
		}
	}
	fclose(f);
	return corner;
}

void openforge_faberlive_poll(void)
{
	struct fl_profile_view prof;

	if (!s_fl_initialized)
		return;
	fl_loader_poll();
	{
		ULONGLONG now_cf = GetTickCount64();
		if (now_cf - s_last_hub_check_ms >= 500)
		{
			char cf[MAX_PATH];
			WIN32_FILE_ATTRIBUTE_DATA fad;

			s_last_hub_check_ms = now_cf;
			if (of_resolve_hub_cosmetics_file(cf, sizeof(cf)) &&
				GetFileAttributesExA(cf, GetFileExInfoStandard, &fad))
			{
				if (!s_last_hub_cosmetics_valid ||
					fad.ftLastWriteTime.dwLowDateTime != s_last_hub_cosmetics_mtime.dwLowDateTime ||
					fad.ftLastWriteTime.dwHighDateTime != s_last_hub_cosmetics_mtime.dwHighDateTime)
				{
					s_last_hub_cosmetics_mtime = fad.ftLastWriteTime;
					s_last_hub_cosmetics_valid = 1;
					InterlockedIncrement(&s_cosmetics_gen);
				}
			}
		}
	}
	if (fl_loader_is_hub_managed())
		return;
	if (fl_loader_is_ready() && fl_loader_get_profile(&prof))
	{
		ULONGLONG now = GetTickCount64();
		int cur_vs = of_query_lite_int_cosmetic("visor_style", 0, 0, OPENFORGE_VISOR_STYLE_COUNT - 1);
		int cur_fx = of_query_lite_int_cosmetic("armor_fx", 0, 0, OPENFORGE_ARMOR_FX_COUNT - 1);
		int cur_ve = of_query_lite_int_cosmetic("visor_enabled", 1, 0, 1);
		int cur_fxe = of_query_lite_int_cosmetic("armor_fx_enabled", 1, 0, 1);
		int cur_ws = of_query_lite_int_cosmetic("weapon_skin", 0, 0, OPENFORGE_WEAPON_SKIN_COUNT - 1);
		int cur_as = of_query_lite_int_cosmetic("armor_skin", 0, 0, OPENFORGE_ARMOR_SKIN_COUNT - 1);
		int cur_wse = of_query_lite_int_cosmetic("weapon_skins_enabled", 1, 0, 1);
		int cur_ase = of_query_lite_int_cosmetic("armor_skins_enabled", 1, 0, 1);
		char cur_armor[96];
		int cur_corner = s_last_fl_np_corner;
		cur_armor[0] = '\0';
		of_query_lite_armor_line(cur_armor, sizeof(cur_armor));
		if (now - s_last_corner_check_ms >= 500)
		{
			s_last_corner_check_ms = now;
			cur_corner = of_read_cosmetics_corner();
		}
		if (!s_last_fl_prof_valid || of_profile_changed(&s_last_fl_prof, &prof) ||
			cur_vs != s_last_fl_visor_style || cur_fx != s_last_fl_armor_fx ||
			cur_ve != s_last_fl_visor_enabled || cur_fxe != s_last_fl_armor_fx_enabled ||
			cur_ws != s_last_fl_weapon_skin || cur_as != s_last_fl_armor_skin ||
			cur_wse != s_last_fl_weapon_skins_enabled || cur_ase != s_last_fl_armor_skins_enabled ||
			cur_corner != s_last_fl_np_corner ||
			strcmp(cur_armor, s_last_fl_armor_line) != 0)
		{
			s_last_fl_prof = prof;
			s_last_fl_prof_valid = 1;
			s_last_fl_visor_style = cur_vs;
			s_last_fl_armor_fx = cur_fx;
			s_last_fl_visor_enabled = cur_ve;
			s_last_fl_armor_fx_enabled = cur_fxe;
			s_last_fl_weapon_skin = cur_ws;
			s_last_fl_armor_skin = cur_as;
			s_last_fl_weapon_skins_enabled = cur_wse;
			s_last_fl_armor_skins_enabled = cur_ase;
			s_last_fl_np_corner = cur_corner;
			of_copy_str(s_last_fl_armor_line, sizeof(s_last_fl_armor_line), cur_armor);
			InterlockedIncrement(&s_cosmetics_gen);
			if (prof.signed_in && !prof.offline)
				openforge_faberlive_request_cosmetics_sync(prof.nameplate);
		}
	}
}

void openforge_faberlive_shutdown(void)
{
	HANDLE th;
	HANDLE lth;
	int safe_to_unload = 1;

	if (!s_fl_initialized)
		return;
	s_shutdown_flag = 1;
	openforge_cosmetics_shutdown();
	th = (HANDLE)InterlockedExchangePointer((PVOID *)&s_sync_thread, NULL);
	if (th)
	{
		DWORD wr = WaitForSingleObject(th, 2500);
		if (wr != WAIT_OBJECT_0)
			safe_to_unload = 0;
		CloseHandle(th);
	}
	lth = (HANDLE)InterlockedExchangePointer((PVOID *)&s_lobby_thread, NULL);
	if (lth)
	{
		DWORD wr = WaitForSingleObject(lth, 2500);
		if (wr != WAIT_OBJECT_0)
			safe_to_unload = 0;
		CloseHandle(lth);
	}
	if (s_lobby_cs_init)
	{
		DeleteCriticalSection(&s_lobby_armor_cs);
		s_lobby_cs_init = 0;
	}
	s_fl_initialized = 0;
	if (safe_to_unload)
		fl_loader_shutdown();
}

int openforge_faberlive_is_ready(void)
{
	return s_fl_initialized && fl_loader_is_ready();
}

int openforge_faberlive_is_hub_managed(void)
{
	return fl_loader_is_hub_managed();
}

unsigned long openforge_faberlive_cosmetics_generation(void)
{
	return (unsigned long)s_cosmetics_gen;
}

static void of_trim_eol(char *s)
{
	size_t n;

	if (!s)
		return;
	n = strlen(s);
	while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
		s[--n] = '\0';
}

static int of_read_hub_cosmetics_file(struct openforge_faberlive_profile *out)
{
	char cf[MAX_PATH];
	FILE *f;
	char line[256];
	int got_cos = 0;

	if (!of_resolve_hub_cosmetics_file(cf, sizeof(cf)))
		return 0;
	f = fopen(cf, "rb");
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
	{
		of_trim_eol(line);
		if (strncmp(line, "EMBLEM:", 7) == 0)
		{
			int fg = 0, bg = 0, sec = 0, c1 = 0, c2 = 0, c3 = 0, np = 0;
			if (sscanf(line + 7, "%d:%d:%d:%d:%d:%d:%d", &fg, &bg, &sec, &c1, &c2, &c3, &np) >= 6)
			{
				out->fg = of_clamp_int(fg, 0, OPENFORGE_EMBLEM_FG_COUNT - 1);
				out->bg = of_clamp_int(bg, 0, 15);
				out->secondary_layer = sec ? 1 : 0;
				out->primary_color = of_clamp_int(c1, 0, 17);
				out->secondary_color = of_clamp_int(c2, 0, 17);
				out->background_color = of_clamp_int(c3, 0, 17);
				out->nameplate = np < 0 ? 0 : np;
				got_cos = 1;
			}
		}
		else if (strncmp(line, "VISOR_STYLE:", 12) == 0)
		{
			int vs = 0;
			if (sscanf(line + 12, "%d", &vs) == 1)
			{
				out->visor_style = of_clamp_int(vs, 0, OPENFORGE_VISOR_STYLE_COUNT - 1);
				got_cos = 1;
			}
		}
		else if (strncmp(line, "FX_ID:", 6) == 0)
		{
			int fx = 0;
			if (sscanf(line + 6, "%d", &fx) == 1)
			{
				out->armor_fx = of_clamp_int(fx, 0, OPENFORGE_ARMOR_FX_COUNT - 1);
				got_cos = 1;
			}
		}
		else if (strncmp(line, "VISOR_ENABLED:", 14) == 0)
		{
			int ve = 1;
			if (sscanf(line + 14, "%d", &ve) == 1)
			{
				out->visor_enabled = (ve != 0) ? 1 : 0;
				got_cos = 1;
			}
		}
		else if (strncmp(line, "FX_ENABLED:", 11) == 0)
		{
			int fxe = 1;
			if (sscanf(line + 11, "%d", &fxe) == 1)
			{
				out->armor_fx_enabled = (fxe != 0) ? 1 : 0;
				got_cos = 1;
			}
		}
		else if (strncmp(line, "WSKIN_ID:", 9) == 0)
		{
			int ws = 0;
			if (sscanf(line + 9, "%d", &ws) == 1)
			{
				out->weapon_skin = of_clamp_int(ws, 0, OPENFORGE_WEAPON_SKIN_COUNT - 1);
				got_cos = 1;
			}
		}
		else if (strncmp(line, "ASKIN_ID:", 9) == 0)
		{
			int as = 0;
			if (sscanf(line + 9, "%d", &as) == 1)
			{
				out->armor_skin = of_clamp_int(as, 0, OPENFORGE_ARMOR_SKIN_COUNT - 1);
				got_cos = 1;
			}
		}
		else if (strncmp(line, "WSKIN_ENABLED:", 14) == 0)
		{
			int wse = 1;
			if (sscanf(line + 14, "%d", &wse) == 1)
			{
				out->weapon_skins_enabled = (wse != 0) ? 1 : 0;
				got_cos = 1;
			}
		}
		else if (strncmp(line, "ASKIN_ENABLED:", 14) == 0)
		{
			int ase = 1;
			if (sscanf(line + 14, "%d", &ase) == 1)
			{
				out->armor_skins_enabled = (ase != 0) ? 1 : 0;
				got_cos = 1;
			}
		}
		else if (strncmp(line, "COUNTRY:", 8) == 0)
		{
			char const *cv = line + 8;
			if (isalpha((unsigned char)cv[0]))
				of_copy_str(out->country, sizeof(out->country), cv);
			else
				out->country[0] = '\0';
		}
		else if (strncmp(line, "CLAN:", 5) == 0)
		{
			of_copy_str(out->clan_tag, sizeof(out->clan_tag), line + 5);
		}
		else if (strncmp(line, "NAMEPLATE_CORNER:", 17) == 0)
		{
			int c = 0;
			if (sscanf(line + 17, "%d", &c) == 1)
			{
				out->nameplate_corner = of_clamp_int(c, 0, 3);
				got_cos = 1;
			}
		}
		else if (strncmp(line, "ARMOR:", 6) == 0)
		{
			of_copy_str(out->armor_line, sizeof(out->armor_line), line);
			out->has_armor = 1;
			got_cos = 1;
		}
	}
	fclose(f);
	return got_cos;
}

int openforge_faberlive_get_profile(struct openforge_faberlive_profile *out)
{
	struct fl_profile_view prof;
	struct openforge_faberlive_profile file_prof;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	out->visor_enabled = 1;
	out->armor_fx_enabled = 1;
	out->weapon_skins_enabled = 1;
	out->armor_skins_enabled = 1;
	out->hub_managed = fl_loader_is_hub_managed() ? 1 : 0;
	out->ready = (s_fl_initialized && fl_loader_is_ready()) ? 1 : 0;

	if (out->hub_managed)
	{
		char const *gt = getenv("HALO_FABER_GAMERTAG");
		char const *pn = getenv("HALO_FABER_PROFILE_NAME");
		int has_cos = of_read_hub_cosmetics_file(out);

		if (gt && gt[0])
			of_copy_str(out->gamertag, sizeof(out->gamertag), gt);
		else if (pn && pn[0])
			of_copy_str(out->gamertag, sizeof(out->gamertag), pn);
		out->signed_in = (has_cos || (gt && gt[0])) ? 1 : 0;
		return out->signed_in;
	}

	memset(&file_prof, 0, sizeof(file_prof));
	file_prof.visor_enabled = 1;
	file_prof.armor_fx_enabled = 1;
	file_prof.weapon_skins_enabled = 1;
	file_prof.armor_skins_enabled = 1;
	of_read_hub_cosmetics_file(&file_prof);

	if (out->ready && fl_loader_get_profile(&prof) && prof.signed_in && !prof.offline && prof.gamertag[0])
	{
		out->signed_in = 1;
		out->nameplate = prof.nameplate < 0 ? 0 : prof.nameplate;
		out->nameplate_corner = of_read_cosmetics_corner();
		out->fg = of_clamp_int(prof.fg, 0, OPENFORGE_EMBLEM_FG_COUNT - 1);
		out->bg = of_clamp_int(prof.bg, 0, 15);
		out->secondary_layer = prof.secondary_layer ? 1 : 0;
		out->primary_color = of_clamp_int(prof.primary_color, 0, 17);
		out->secondary_color = of_clamp_int(prof.secondary_color, 0, 17);
		out->background_color = of_clamp_int(prof.background_color, 0, 17);
		out->visor_style = of_query_lite_int_cosmetic("visor_style", file_prof.visor_style, 0, OPENFORGE_VISOR_STYLE_COUNT - 1);
		out->armor_fx = of_query_lite_int_cosmetic("armor_fx", file_prof.armor_fx, 0, OPENFORGE_ARMOR_FX_COUNT - 1);
		out->visor_enabled = of_query_lite_int_cosmetic("visor_enabled", file_prof.visor_enabled, 0, 1);
		out->armor_fx_enabled = of_query_lite_int_cosmetic("armor_fx_enabled", file_prof.armor_fx_enabled, 0, 1);
		out->weapon_skin = of_query_lite_int_cosmetic("weapon_skin", file_prof.weapon_skin, 0, OPENFORGE_WEAPON_SKIN_COUNT - 1);
		out->armor_skin = of_query_lite_int_cosmetic("armor_skin", file_prof.armor_skin, 0, OPENFORGE_ARMOR_SKIN_COUNT - 1);
		out->weapon_skins_enabled = of_query_lite_int_cosmetic("weapon_skins_enabled", file_prof.weapon_skins_enabled, 0, 1);
		out->armor_skins_enabled = of_query_lite_int_cosmetic("armor_skins_enabled", file_prof.armor_skins_enabled, 0, 1);
		if (of_query_lite_armor_line(out->armor_line, sizeof(out->armor_line)))
		{
			out->has_armor = 1;
		}
		else if (file_prof.has_armor)
		{
			of_copy_str(out->armor_line, sizeof(out->armor_line), file_prof.armor_line);
			out->has_armor = 1;
		}
		of_copy_str(out->gamertag, sizeof(out->gamertag), prof.gamertag);
		of_copy_str(out->clan_tag, sizeof(out->clan_tag), prof.clan_tag);
		if (!out->clan_tag[0] && file_prof.clan_tag[0])
			of_copy_str(out->clan_tag, sizeof(out->clan_tag), file_prof.clan_tag);
		if (file_prof.country[0])
			of_copy_str(out->country, sizeof(out->country), file_prof.country);
		return 1;
	}

	/* Offline / Lite-DLL-absent fallback: preserve local/shared cosmetics.txt ARMOR: */
	if (file_prof.has_armor)
	{
		of_copy_str(out->armor_line, sizeof(out->armor_line), file_prof.armor_line);
		out->has_armor = 1;
	}
	return 0;
}

int openforge_faberlive_get_armor_line(char *out_buf, size_t cap)
{
	struct openforge_faberlive_profile prof;

	if (!out_buf || cap == 0)
		return 0;
	out_buf[0] = '\0';
	openforge_faberlive_get_profile(&prof);
	if (prof.has_armor && prof.armor_line[0])
	{
		snprintf(out_buf, cap, "%s", prof.armor_line);
		return 1;
	}
	return 0;
}

int openforge_faberlive_set_local_armor(char const *armor_line)
{
	char cf[MAX_PATH];
	FILE *rf;
	FILE *wf;
	char *preserved = NULL;
	size_t plen = 0;
	size_t pcap = 0;
	char line[256];
	int wrote = 0;

	if (!armor_line || strncmp(armor_line, "ARMOR:", 6) != 0)
		return 0;

	of_copy_str(s_last_fl_armor_line, sizeof(s_last_fl_armor_line), armor_line);
	if (s_fl_initialized && !fl_loader_is_hub_managed() && fl_loader_is_ready())
		fl_loader_set_local_armor(armor_line);

	if (of_resolve_hub_cosmetics_file(cf, sizeof(cf)))
	{
		int preserve_oom = 0;
		of_ensure_parent_dir(cf);
		rf = fopen(cf, "rb");
		if (rf)
		{
			while (fgets(line, sizeof(line), rf))
			{
				size_t llen;
				if (strncmp(line, "ARMOR:", 6) == 0)
					continue;
				llen = strlen(line);
				if (plen + llen + 2u >= pcap)
				{
					size_t ncap = pcap ? (pcap * 2u) : 1024u;
					char *nb;
					while (ncap <= plen + llen + 2u)
						ncap *= 2u;
					nb = (char *)realloc(preserved, ncap);
					if (!nb)
					{
						preserve_oom = 1;
						break;
					}
					preserved = nb;
					pcap = ncap;
				}
				memcpy(preserved + plen, line, llen);
				plen += llen;
				preserved[plen] = '\0';
			}
			fclose(rf);
		}
		wf = preserve_oom ? NULL : fopen(cf, "wb");
		if (wf)
		{
			if (preserved && plen > 0)
			{
				fwrite(preserved, 1, plen, wf);
				if (preserved[plen - 1] != '\n')
					fputc('\n', wf);
			}
			fprintf(wf, "%s\n", armor_line);
			fclose(wf);
			wrote = 1;
		}
		free(preserved);
	}
	InterlockedIncrement(&s_cosmetics_gen);
	return wrote;
}

static char const *of_json_match_brace(char const *p, char open_c, char close_c)
{
	int depth = 0;
	int in_str = 0;
	char prev = '\0';

	if (!p || *p != open_c)
		return NULL;
	while (*p)
	{
		if (*p == '"' && prev != '\\')
			in_str = !in_str;
		else if (!in_str)
		{
			if (*p == open_c) depth++;
			else if (*p == close_c)
			{
				depth--;
				if (depth == 0)
					return p;
			}
		}
		prev = (*p == '\\' && prev == '\\') ? '\0' : *p;
		p++;
	}
	return NULL;
}

static char const *of_json_find_key(char const *start, char const *end, char const *key)
{
	char pat[64];
	size_t klen;
	char const *p;

	if (!start || !end || !key || end <= start)
		return NULL;
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	klen = strlen(pat);
	for (p = start; p + klen < end; p++)
	{
		if (strncmp(p, pat, klen) == 0)
		{
			char const *q = p + klen;
			while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
				q++;
			if (q < end && *q == ':')
			{
				q++;
				while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n'))
					q++;
				return q;
			}
		}
	}
	return NULL;
}

static int of_json_str(char const *start, char const *end, char const *key, char *out, size_t cap)
{
	char const *v = of_json_find_key(start, end, key);
	size_t n = 0;

	if (out && cap > 0) out[0] = '\0';
	if (!v || v >= end || *v != '"' || !out || cap == 0)
		return 0;
	v++;
	while (v < end && *v != '"' && n + 1 < cap)
	{
		if (*v == '\\' && v + 1 < end)
			v++;
		out[n++] = *v++;
	}
	out[n] = '\0';
	return 1;
}

static int of_json_int(char const *start, char const *end, char const *key, int *out_val)
{
	char const *v = of_json_find_key(start, end, key);
	if (!v || v >= end)
		return 0;
	if (!isdigit((unsigned char)*v) && *v != '-')
		return 0;
	*out_val = atoi(v);
	return 1;
}

static void of_format_lobby_armor_from_json(char const *json, char *out_buf, size_t cap)
{
	char const *arr;
	char const *arr_end;
	char const *cur;
	size_t pos = 0;

	if (!out_buf || cap == 0)
		return;
	out_buf[0] = '\0';
	if (!json || !json[0])
		return;
	arr = strstr(json, "\"lobby_cosmetics\"");
	if (!arr)
		return;
	arr = strchr(arr, '[');
	if (!arr)
		return;
	arr_end = of_json_match_brace(arr, '[', ']');
	if (!arr_end)
		return;

	cur = arr + 1;
	while (cur < arr_end)
	{
		char const *os = strchr(cur, '{');
		char const *oe;
		if (!os || os >= arr_end)
			break;
		oe = of_json_match_brace(os, '{', '}');
		if (!oe || oe > arr_end)
			break;
		{
			char pname[32];
			char aline[96];
			pname[0] = '\0';
			aline[0] = '\0';
			of_json_str(os, oe, "gamertag", pname, sizeof(pname));
			if (pname[0])
			{
				if (of_json_str(os, oe, "armor_line", aline, sizeof(aline)) &&
					strncmp(aline, "ARMOR:", 6) == 0)
				{
					int n = snprintf(out_buf + pos, cap - pos, "%s|%s\n", pname, aline);
					if (n > 0 && pos + (size_t)n < cap)
						pos += (size_t)n;
				}
				else
				{
					char const *sub = of_json_find_key(os, oe, "armor_loadout");
					if (sub && sub < oe && *sub == '{')
					{
						char const *se = of_json_match_brace(sub, '{', '}');
						if (se && se <= oe)
						{
							int sp = 0, ep = 0, spp = 0, pc = 10, sc = 5, vc = 5;
							int rp[8];
							char const *ra;
							int n;
							memset(rp, 0, sizeof(rp));
							of_json_int(sub, se, "species", &sp);
							of_json_int(sub, se, "elite_preset", &ep);
							of_json_int(sub, se, "spartan_preset", &spp);
							of_json_int(sub, se, "primary_color", &pc);
							of_json_int(sub, se, "secondary_color", &sc);
							of_json_int(sub, se, "visor_color", &vc);
							ra = of_json_find_key(sub, se, "regions");
							if (ra && ra < se && *ra == '[')
							{
								char const *re = of_json_match_brace(ra, '[', ']');
								char const *rp_cur = ra + 1;
								int ri = 0;
								while (re && rp_cur < re && ri < 8)
								{
									while (rp_cur < re && !isdigit((unsigned char)*rp_cur) && *rp_cur != '-')
										rp_cur++;
									if (rp_cur >= re)
										break;
									rp[ri++] = of_clamp_int(atoi(rp_cur), 0, 15);
									while (rp_cur < re && (isdigit((unsigned char)*rp_cur) || *rp_cur == '-'))
										rp_cur++;
								}
							}
							n = snprintf(out_buf + pos, cap - pos,
								"%s|ARMOR:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d\n",
								pname,
								of_clamp_int(sp, 0, 1),
								of_clamp_int(ep, 0, 4),
								of_clamp_int(spp, 0, 4),
								of_clamp_int(pc, 0, 17),
								of_clamp_int(sc, 0, 17),
								of_clamp_int(vc, 0, 17),
								rp[0], rp[1], rp[2], rp[3], rp[4], rp[5], rp[6], rp[7]);
							if (n > 0 && pos + (size_t)n < cap)
								pos += (size_t)n;
						}
					}
				}
			}
		}
		cur = oe + 1;
	}
}

static DWORD WINAPI of_lobby_armor_thread(LPVOID unused)
{
	char csv[512];
	char result_buf[4096];
	int got = 0;

	(void)unused;
	csv[0] = '\0';
	result_buf[0] = '\0';
	if (s_lobby_cs_init)
	{
		EnterCriticalSection(&s_lobby_armor_cs);
		snprintf(csv, sizeof(csv), "%s", s_lobby_req_csv);
		LeaveCriticalSection(&s_lobby_armor_cs);
	}

	if (csv[0] && !s_shutdown_flag)
	{
		if (s_fl_initialized && !fl_loader_is_hub_managed() && fl_loader_is_ready())
		{
			int rc = fl_loader_fetch_lobby_armor(csv, result_buf, sizeof(result_buf));
			if (rc > 0 && result_buf[0])
				got = 1;
		}
		if (!got && !s_shutdown_flag)
		{
			char enc[1024];
			char path_a[1152];
			wchar_t path_w[1152];
			wchar_t ua_w[64];
			char ua_a[64];
			HINTERNET hSess, hConn, hReq;
			size_t i, j = 0;

			for (i = 0; csv[i] && j + 4 < sizeof(enc); i++)
			{
				unsigned char c = (unsigned char)csv[i];
				if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
				{
					enc[j++] = (char)c;
				}
				else
				{
					static char const hex[] = "0123456789ABCDEF";
					enc[j++] = '%';
					enc[j++] = hex[(c >> 4) & 0xF];
					enc[j++] = hex[c & 0xF];
				}
			}
			enc[j] = '\0';
			snprintf(path_a, sizeof(path_a), "/api/social?action=lobby_armor&lobby_names=%s", enc);
			for (i = 0; path_a[i] && i + 1 < 1152; i++)
				path_w[i] = (wchar_t)(unsigned char)path_a[i];
			path_w[i] = 0;

			snprintf(ua_a, sizeof(ua_a), "OpenForge/%s", OPENFORGE_VERSION_STRING);
			for (i = 0; ua_a[i] && i + 1 < 64; i++)
				ua_w[i] = (wchar_t)(unsigned char)ua_a[i];
			ua_w[i] = 0;

			hSess = WinHttpOpen(ua_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
			if (hSess)
			{
				DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
				if (!WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
				{
					protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
					WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
				}
				WinHttpSetTimeouts(hSess, 4000, 4000, 4000, 4000);
				hConn = WinHttpConnect(hSess, L"halostats.cc", INTERNET_DEFAULT_HTTPS_PORT, 0);
				if (hConn)
				{
					hReq = WinHttpOpenRequest(hConn, L"GET", path_w, NULL, WINHTTP_NO_REFERER,
						WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
					if (hReq)
					{
						if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) &&
							WinHttpReceiveResponse(hReq, NULL))
						{
							char *jbuf = (char *)malloc(32768u);
							if (jbuf)
							{
								size_t jlen = 0;
								DWORD avail = 0;
								while (!s_shutdown_flag && WinHttpQueryDataAvailable(hReq, &avail) && avail > 0)
								{
									DWORD to_read = avail;
									DWORD did_read = 0;
									if (jlen + (size_t)to_read >= 32767u)
										to_read = (DWORD)(32767u - jlen);
									if (to_read == 0)
										break;
									if (!WinHttpReadData(hReq, jbuf + jlen, to_read, &did_read) || did_read == 0)
										break;
									jlen += (size_t)did_read;
								}
								jbuf[jlen] = '\0';
								if (jlen > 0)
								{
									of_format_lobby_armor_from_json(jbuf, result_buf, sizeof(result_buf));
									if (result_buf[0])
										got = 1;
								}
								free(jbuf);
							}
						}
						WinHttpCloseHandle(hReq);
					}
					WinHttpCloseHandle(hConn);
				}
				WinHttpCloseHandle(hSess);
			}
		}
	}

	if (got && s_lobby_cs_init && !s_shutdown_flag)
	{
		EnterCriticalSection(&s_lobby_armor_cs);
		snprintf(s_lobby_resp_buf, sizeof(s_lobby_resp_buf), "%s", result_buf);
		s_lobby_resp_ready = 1;
		LeaveCriticalSection(&s_lobby_armor_cs);
	}
	InterlockedExchange(&s_lobby_in_flight, 0);
	return 0;
}

int openforge_faberlive_request_lobby_armor(char const *csv_names)
{
	HANDLE prev;
	HANDLE th;

	if (!s_fl_initialized || s_shutdown_flag || !s_lobby_cs_init || !csv_names || !csv_names[0])
		return 0;
	if (InterlockedCompareExchange(&s_lobby_in_flight, 1, 0) != 0)
		return 0;
	EnterCriticalSection(&s_lobby_armor_cs);
	snprintf(s_lobby_req_csv, sizeof(s_lobby_req_csv), "%s", csv_names);
	LeaveCriticalSection(&s_lobby_armor_cs);

	prev = (HANDLE)InterlockedExchangePointer((PVOID *)&s_lobby_thread, NULL);
	if (prev)
		CloseHandle(prev);
	th = CreateThread(NULL, 0, of_lobby_armor_thread, NULL, 0, NULL);
	if (th)
	{
		InterlockedExchangePointer((PVOID *)&s_lobby_thread, th);
		return 1;
	}
	InterlockedExchange(&s_lobby_in_flight, 0);
	return 0;
}

int openforge_faberlive_drain_lobby_armor(char *out_buf, size_t cap)
{
	int got = 0;

	if (!out_buf || cap == 0 || !s_lobby_cs_init)
		return 0;
	out_buf[0] = '\0';
	EnterCriticalSection(&s_lobby_armor_cs);
	if (s_lobby_resp_ready && s_lobby_resp_buf[0])
	{
		snprintf(out_buf, cap, "%s", s_lobby_resp_buf);
		s_lobby_resp_ready = 0;
		s_lobby_resp_buf[0] = '\0';
		got = 1;
	}
	LeaveCriticalSection(&s_lobby_armor_cs);
	return got;
}

int openforge_faberlive_get_cached_cosmetic_paths(int nameplate,
	char *out_np, size_t np_cap,
	char *out_fg, size_t fg_cap,
	char *out_bg, size_t bg_cap)
{
	char dir[MAX_PATH];
	char candidate[MAX_PATH];
	int mask = 0;

	if (out_np && np_cap > 0) out_np[0] = '\0';
	if (out_fg && fg_cap > 0) out_fg[0] = '\0';
	if (out_bg && bg_cap > 0) out_bg[0] = '\0';
	if (!of_resolve_cosmetics_dir(dir, sizeof(dir)))
		return 0;

	if (nameplate >= 0 && out_np && np_cap > 0)
	{
		snprintf(candidate, sizeof(candidate), "%s\\np_%02d.png", dir, nameplate);
		if (of_file_is_valid_png(candidate))
		{
			snprintf(out_np, np_cap, "%s", candidate);
			mask |= 1;
		}
	}
	if (out_fg && fg_cap > 0)
	{
		snprintf(candidate, sizeof(candidate), "%s\\emblems_fg_atlas.png", dir);
		if (of_file_is_valid_png(candidate))
		{
			snprintf(out_fg, fg_cap, "%s", candidate);
			mask |= 2;
		}
	}
	if (out_bg && bg_cap > 0)
	{
		snprintf(candidate, sizeof(candidate), "%s\\emblems_bg_atlas.png", dir);
		if (of_file_is_valid_png(candidate))
		{
			snprintf(out_bg, bg_cap, "%s", candidate);
			mask |= 4;
		}
	}
	return mask;
}

int openforge_faberlive_open_guide(int initial_tab)
{
	if (!s_fl_initialized)
		openforge_faberlive_init();
	return fl_loader_open_guide(initial_tab);
}

int openforge_faberlive_open_auth(void)
{
	if (!s_fl_initialized)
		openforge_faberlive_init();
	return fl_loader_open_auth(0);
}

int openforge_faberlive_get_gamertag(char *out_buf, size_t cap)
{
	struct fl_profile_view prof;

	if (out_buf && cap > 0)
		out_buf[0] = '\0';
	if (!out_buf || cap == 0 || !s_fl_initialized || fl_loader_is_hub_managed() || !fl_loader_is_ready())
		return 0;
	if (fl_loader_get_profile(&prof) && prof.signed_in && !prof.offline && prof.gamertag[0])
	{
		snprintf(out_buf, cap, "%s", prof.gamertag);
		return 1;
	}
	return 0;
}

int openforge_faberlive_generate_device_code(char *out_code, size_t cap)
{
	char err[128];

	if (out_code && cap > 0)
		out_code[0] = '\0';
	if (!s_fl_initialized)
		openforge_faberlive_init();
	if (!fl_loader_is_ready())
		return 0;
	return fl_loader_generate_device_code(out_code, cap, err, sizeof(err));
}

static void of_sha256(const void *data, size_t len, unsigned char out[32])
{
	struct sha256 ctx;
	sha256_begin(&ctx);
	if (data && len > 0)
		sha256_add(&ctx, data, (int)len);
	sha256_end(&ctx, out);
}

static void of_hmac_sha256(const void *key, size_t klen, const void *data, size_t dlen, unsigned char out[32])
{
	unsigned char kp[64], ip[64], op[64], inner[32];
	struct sha256 ctx;
	size_t i;

	memset(kp, 0, sizeof(kp));
	if (key && klen > 64)
		of_sha256(key, klen, kp);
	else if (key && klen > 0)
		memcpy(kp, key, klen);
	for (i = 0; i < 64; i++)
	{
		ip[i] = (unsigned char)(kp[i] ^ 0x36u);
		op[i] = (unsigned char)(kp[i] ^ 0x5cu);
	}
	sha256_begin(&ctx);
	sha256_add(&ctx, ip, 64);
	if (data && dlen > 0)
		sha256_add(&ctx, data, (int)dlen);
	sha256_end(&ctx, inner);

	sha256_begin(&ctx);
	sha256_add(&ctx, op, 64);
	sha256_add(&ctx, inner, 32);
	sha256_end(&ctx, out);
}

static void of_to_hex(const unsigned char *in, size_t n, char *out)
{
	static char const hex[] = "0123456789abcdef";
	size_t i;
	for (i = 0; i < n; i++)
	{
		out[i * 2] = hex[(in[i] >> 4) & 0xF];
		out[i * 2 + 1] = hex[in[i] & 0xF];
	}
	out[n * 2] = '\0';
}

static int of_load_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz)
{
	char path[512];
	char const *env_id = getenv("HALO_FABER_IDENTITY_FILE");
	char raw_id[32] = "", raw_key[64] = "";
	FILE *fp;

	if (!out_id || !out_key || id_sz < 17 || key_sz < 33)
		return 0;
	out_id[0] = '\0';
	out_key[0] = '\0';
	if (env_id && env_id[0])
		snprintf(path, sizeof(path), "%s", env_id);
	else if (GetFileAttributesA("..\\..\\FaberLive_data\\device_identity.txt") != INVALID_FILE_ATTRIBUTES)
		snprintf(path, sizeof(path), "..\\..\\FaberLive_data\\device_identity.txt");
	else
	{
		char const *local_app = getenv("LOCALAPPDATA");
		char hub_id[512] = "";
		if (local_app && local_app[0])
			snprintf(hub_id, sizeof(hub_id), "%s\\FaberOnline\\device_identity.txt", local_app);
		if (hub_id[0] && GetFileAttributesA(hub_id) != INVALID_FILE_ATTRIBUTES)
			snprintf(path, sizeof(path), "%s", hub_id);
		else
			snprintf(path, sizeof(path), "OpenForge\\device_identity.txt");
	}

	fp = fopen(path, "r");
	if (!fp)
		return 0;
	if (fscanf(fp, "%16[^:\r\n]:%32[^\r\n]", raw_id, raw_key) == 2 &&
		strlen(raw_id) >= 8 && strlen(raw_id) < id_sz &&
		strlen(raw_key) >= 16 && strlen(raw_key) < key_sz)
	{
		snprintf(out_id, id_sz, "%s", raw_id);
		snprintf(out_key, key_sz, "%s", raw_key);
		fclose(fp);
		return 1;
	}
	fclose(fp);
	return 0;
}

struct of_tel_job
{
	char body[1024];
	char pid[24];
	char key[40];
};

static DWORD WINAPI of_tel_thread(LPVOID lp)
{
	struct of_tel_job *job = (struct of_tel_job *)lp;
	unsigned char body_hash[32], ed_seed[32], ed_pub[32], x_tmp[32], ed_sig[64], sig_raw[32];
	unsigned char enroll_raw[32];
	char preimage[96], enroll_hex[65], pub_hex[65], body_hex[65], sig_hex[65], ed_sig_hex[129];
	char canonical[512], headers_a[1024];
	wchar_t headers_w[1024], ua_w[64];
	char ua_a[64];
	HINTERNET hSess = NULL, hConn = NULL, hReq = NULL;
	long ts = (long)time(NULL);
	size_t i;

	if (!job)
		return 0;

	snprintf(preimage, sizeof(preimage), "faber_auth_v1:%s", job->key);
	of_sha256(preimage, strlen(preimage), enroll_raw);
	of_to_hex(enroll_raw, 32, enroll_hex);

	snprintf(preimage, sizeof(preimage), "faber_ed25519_v1:%s", job->key);
	of_sha256(preimage, strlen(preimage), ed_seed);
	p2p_ed25519_public(ed_seed, ed_pub, x_tmp);
	memset(x_tmp, 0, sizeof(x_tmp));
	of_to_hex(ed_pub, 32, pub_hex);

	of_sha256(job->body, strlen(job->body), body_hash);
	of_to_hex(body_hash, 32, body_hex);

	snprintf(canonical, sizeof(canonical), "POST\n/api/stats\n%ld\n%s\n%s", ts, job->pid, body_hex);
	of_hmac_sha256(enroll_hex, strlen(enroll_hex), canonical, strlen(canonical), sig_raw);
	of_to_hex(sig_raw, 32, sig_hex);
	p2p_ed25519_sign(ed_seed, ed_pub, canonical, (int)strlen(canonical), ed_sig);
	memset(ed_seed, 0, sizeof(ed_seed));
	of_to_hex(ed_sig, 64, ed_sig_hex);

	snprintf(headers_a, sizeof(headers_a),
		"Content-Type: application/json; charset=utf-8\r\n"
		"X-Faber-Player: %s\r\n"
		"X-Faber-Ts: %ld\r\n"
		"X-Faber-Enroll: %s\r\n"
		"X-Faber-Sig: %s\r\n"
		"X-Faber-PubKey: ed25519:%s\r\n"
		"X-Faber-EdSig: %s\r\n",
		job->pid, ts, enroll_hex, sig_hex, pub_hex, ed_sig_hex);
	for (i = 0; headers_a[i] && i + 1 < 1024; i++)
		headers_w[i] = (wchar_t)(unsigned char)headers_a[i];
	headers_w[i] = 0;

	snprintf(ua_a, sizeof(ua_a), "OpenForge/%s", OPENFORGE_VERSION_STRING);
	for (i = 0; ua_a[i] && i + 1 < 64; i++)
		ua_w[i] = (wchar_t)(unsigned char)ua_a[i];
	ua_w[i] = 0;

	hSess = WinHttpOpen(ua_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (hSess)
	{
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
		if (!WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
		{
			protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
			WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
		}
		WinHttpSetTimeouts(hSess, 4000, 4000, 4000, 4000);
		hConn = WinHttpConnect(hSess, L"halostats.cc", INTERNET_DEFAULT_HTTPS_PORT, 0);
		if (hConn)
		{
			hReq = WinHttpOpenRequest(hConn, L"POST", L"/api/stats", NULL, WINHTTP_NO_REFERER,
				WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
			if (hReq)
			{
				WinHttpSendRequest(hReq, headers_w, (DWORD)-1L,
					(LPVOID)job->body, (DWORD)strlen(job->body), (DWORD)strlen(job->body), 0);
				WinHttpReceiveResponse(hReq, NULL);
				WinHttpCloseHandle(hReq);
			}
			WinHttpCloseHandle(hConn);
		}
		WinHttpCloseHandle(hSess);
	}
	free(job);
	return 0;
}

static void of_sanitize_json_str(char const *src, char const *fallback, char *out, size_t cap)
{
	size_t i, j = 0;

	if (!src || !src[0])
		src = fallback;
	for (i = 0; src[i] && j + 1 < cap; i++)
	{
		unsigned char c = (unsigned char)src[i];
		out[j++] = (c >= 32 && c != '"' && c != '\\') ? (char)c : '_';
	}
	out[j] = '\0';
}

void openforge_faberlive_record_event(char const *event_type, char const *detail, int objects_count)
{
	char pid[24] = "", key[40] = "";
	struct of_tel_job *job;
	char clean_ev[48], clean_det[96];
	HANDLE th;

	of_sanitize_json_str(event_type, "map_saved", clean_ev, sizeof(clean_ev));
	of_sanitize_json_str(detail, "studio", clean_det, sizeof(clean_det));

	/* Standalone Lite DLL mode: delegate directly to FaberOnlineLite.dll when signed in */
	if (s_fl_initialized && fl_loader_is_ready())
	{
		struct fl_profile_view prof;
		char json_buf[512];
		if (fl_loader_get_profile(&prof) && prof.signed_in && !prof.offline && prof.player_id[0])
		{
			snprintf(json_buf, sizeof(json_buf),
				"{\"game_id\":\"openforge\",\"player_id\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\",\"objects_placed\":%d}",
				prof.player_id, clean_ev, clean_det, objects_count);
			fl_loader_submit_stats(json_buf);
		}
		return;
	}

	/* Hub-managed (HALO_FABERLIVE_OVERLAY=1) or standalone identity-file fallback */
	if (!of_load_identity(pid, sizeof(pid), key, sizeof(key)))
		return;

	job = (struct of_tel_job *)calloc(1, sizeof(*job));
	if (!job)
		return;
	snprintf(job->pid, sizeof(job->pid), "%s", pid);
	snprintf(job->key, sizeof(job->key), "%s", key);
	snprintf(job->body, sizeof(job->body),
		"{\"game_id\":\"openforge\",\"player_id\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\",\"objects_placed\":%d}",
		pid, clean_ev, clean_det, objects_count);

	th = CreateThread(NULL, 0, of_tel_thread, job, 0, NULL);
	if (th)
		CloseHandle(th);
	else
		free(job);
}

int openforge_faberlive_get_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz)
{
	return of_load_identity(out_id, id_sz, out_key, key_sz);
}

int openforge_faberlive_build_signed_headers(char const *method, char const *path, char const *body,
	char *out_headers, size_t headers_sz)
{
	char pid[24] = "", key[40] = "";
	unsigned char body_hash[32], ed_seed[32], ed_pub[32], x_tmp[32], ed_sig[64], sig_raw[32];
	unsigned char enroll_raw[32];
	char preimage[96], enroll_hex[65], pub_hex[65], body_hex[65], sig_hex[65], ed_sig_hex[129];
	char canonical[512];
	long ts;
	char const *m = (method && method[0]) ? method : "POST";
	char const *b = body ? body : "";
	char const *p = (path && path[0]) ? path : "/api/stats";
	int include_ct = (strcmp(m, "GET") != 0 && strcmp(m, "HEAD") != 0) ? 1 : 0;

	if (!out_headers || headers_sz < 64)
		return 0;
	out_headers[0] = '\0';
	if (!of_load_identity(pid, sizeof(pid), key, sizeof(key)))
		return 0;

	ts = (long)time(NULL);
	snprintf(preimage, sizeof(preimage), "faber_auth_v1:%s", key);
	of_sha256(preimage, strlen(preimage), enroll_raw);
	of_to_hex(enroll_raw, 32, enroll_hex);

	snprintf(preimage, sizeof(preimage), "faber_ed25519_v1:%s", key);
	of_sha256(preimage, strlen(preimage), ed_seed);
	p2p_ed25519_public(ed_seed, ed_pub, x_tmp);
	memset(x_tmp, 0, sizeof(x_tmp));
	of_to_hex(ed_pub, 32, pub_hex);

	of_sha256(b, strlen(b), body_hash);
	of_to_hex(body_hash, 32, body_hex);

	snprintf(canonical, sizeof(canonical), "%s\n%s\n%ld\n%s\n%s", m, p, ts, pid, body_hex);
	of_hmac_sha256(enroll_hex, strlen(enroll_hex), canonical, strlen(canonical), sig_raw);
	of_to_hex(sig_raw, 32, sig_hex);
	p2p_ed25519_sign(ed_seed, ed_pub, canonical, (int)strlen(canonical), ed_sig);
	memset(ed_seed, 0, sizeof(ed_seed));
	of_to_hex(ed_sig, 64, ed_sig_hex);

	snprintf(out_headers, headers_sz,
		"%s"
		"X-Faber-Player: %s\r\n"
		"X-Faber-Ts: %ld\r\n"
		"X-Faber-Enroll: %s\r\n"
		"X-Faber-Sig: %s\r\n"
		"X-Faber-PubKey: ed25519:%s\r\n"
		"X-Faber-EdSig: %s\r\n",
		include_ct ? "Content-Type: application/json; charset=utf-8\r\n" : "",
		pid, ts, enroll_hex, sig_hex, pub_hex, ed_sig_hex);
	return 1;
}
