/*
 * FABER_LITE_LOADER.C
 *
 * Frozen C89 shim compiled into standalone FaberCE / OpenForge executables.
 * Zero WinHTTP/WebView2 dependencies of its own: either yields to FaberOnline's
 * [Alt+F1] Full Overlay (HALO_FABERLIVE_OVERLAY=1) or dynamically loads
 * FaberOnlineLite.dll from %LOCALAPPDATA%\FaberOnline\runtime\ or <exe_dir>\.
 */

#include "faber_lite_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static HMODULE s_dll = NULL;
static const struct fl_api_v1 *s_api = NULL;
static fl_get_extra_cosmetic_fn s_get_extra_fn = NULL;
static fl_fetch_lobby_armor_fn s_fetch_lobby_armor_fn = NULL;
static fl_set_local_armor_fn s_set_local_armor_fn = NULL;
static int s_hub_managed = 0;

static int fl_env_is_one(const char *name)
{
	const char *v = getenv(name);
	return (v && strcmp(v, "1") == 0) ? 1 : 0;
}

static int fl_pid_is_digits(const char *pid)
{
	size_t i = 0;

	if (!pid || !pid[0])
		return 0;
	for (; pid[i]; i++)
	{
		if (pid[i] < '0' || pid[i] > '9' || i >= 16)
			return 0;
	}
	return 1;
}

static int fl_signal_hub_overlay(int open_guide)
{
	const char *pid = getenv("HALO_FABERLIVE_OVERLAY_PID");
	char ev_name[96];
	HANDLE ev;
	BOOL ok = FALSE;
	int pass;

	if (!fl_pid_is_digits(pid))
		return 0;
	for (pass = 0; pass < 2; pass++)
	{
		if (pass == 0)
			snprintf(ev_name, sizeof(ev_name),
				open_guide ? "Local\\FaberOnline_OverlayGuide_%s" : "Local\\FaberOnline_OverlayToggle_%s", pid);
		else
			snprintf(ev_name, sizeof(ev_name),
				open_guide ? "Local\\FaberSuite_OverlayGuide_%s" : "Local\\FaberSuite_OverlayToggle_%s", pid);
		ev = OpenEventA(EVENT_MODIFY_STATE, FALSE, ev_name);
		if (ev)
		{
			ok = SetEvent(ev);
			CloseHandle(ev);
			if (ok)
				return 1;
		}
	}
	return 0;
}

static void fl_load_runtime_dll(void)
{
	char local_app[MAX_PATH], runtime_dll[MAX_PATH], exe_path[MAX_PATH], local_dll[MAX_PATH];
	DWORD len;
	HMODULE mod = NULL;

	if (GetEnvironmentVariableA("LOCALAPPDATA", local_app, sizeof(local_app)) > 0)
	{
		snprintf(runtime_dll, sizeof(runtime_dll), "%s\\FaberOnline\\runtime\\FaberOnlineLite.dll", local_app);
		if (GetFileAttributesA(runtime_dll) != INVALID_FILE_ATTRIBUTES)
			mod = LoadLibraryExA(runtime_dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
	}
	if (!mod)
	{
		len = GetModuleFileNameA(NULL, exe_path, sizeof(exe_path));
		if (len > 0 && len < sizeof(exe_path))
		{
			char *sl = strrchr(exe_path, '\\');
			if (sl)
			{
				*sl = '\0';
				snprintf(local_dll, sizeof(local_dll), "%s\\FaberOnlineLite.dll", exe_path);
				if (GetFileAttributesA(local_dll) != INVALID_FILE_ATTRIBUTES)
					mod = LoadLibraryExA(local_dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
			}
		}
	}
	if (mod)
	{
		fl_query_api_fn q = (fl_query_api_fn)(void *)GetProcAddress(mod, "faber_lite_query_api");
		const struct fl_api_v1 *api = q ? q(FABER_LITE_ABI_VERSION) : NULL;
		if (api && api->abi_version == FABER_LITE_ABI_VERSION)
		{
			s_dll = mod;
			s_api = api;
			s_get_extra_fn = (fl_get_extra_cosmetic_fn)(void *)GetProcAddress(mod, "faber_lite_get_extra_cosmetic");
			s_fetch_lobby_armor_fn = (fl_fetch_lobby_armor_fn)(void *)GetProcAddress(mod, "faber_lite_fetch_lobby_armor");
			s_set_local_armor_fn = (fl_set_local_armor_fn)(void *)GetProcAddress(mod, "faber_lite_set_local_armor");
			return;
		}
		FreeLibrary(mod);
	}
}
#endif

int fl_loader_init(const struct fl_host_callbacks *cb, const char *game_id, const char *app_ver)
{
#ifdef _WIN32
	s_hub_managed = fl_env_is_one("HALO_FABERLIVE_OVERLAY");
	if (s_hub_managed)
	{
		char local_app[MAX_PATH], sess_path[MAX_PATH], line[256];
		const char *env_signed = getenv("HALO_FABERLIVE_SIGNED_IN");
		FILE *fp;
		if (env_signed && env_signed[0])
			return (strcmp(env_signed, "1") == 0 || _stricmp(env_signed, "true") == 0) ? 1 : 0;
		if (GetEnvironmentVariableA("LOCALAPPDATA", local_app, sizeof(local_app)) > 0)
		{
			int has_tok = 0;
			snprintf(sess_path, sizeof(sess_path), "%s\\FaberOnline\\account_session.txt", local_app);
			fp = fopen(sess_path, "r");
			if (fp)
			{
				while (fgets(line, sizeof(line), fp))
				{
					if (strncmp(line, "token=", 6) == 0 && line[6] != '\0' && line[6] != '\r' && line[6] != '\n')
					{
						has_tok = 1;
						break;
					}
				}
				fclose(fp);
			}
			return has_tok;
		}
		return 0;
	}
	if (!s_api)
		fl_load_runtime_dll();
	if (s_api && s_api->init)
	{
		if (s_api->init(cb, game_id, app_ver))
			return 1;
		s_api = NULL;
		s_get_extra_fn = NULL;
		s_fetch_lobby_armor_fn = NULL;
		s_set_local_armor_fn = NULL;
		if (s_dll)
		{
			FreeLibrary(s_dll);
			s_dll = NULL;
		}
		return 0;
	}
#else
	(void)cb; (void)game_id; (void)app_ver;
#endif
	return 0;
}

void fl_loader_shutdown(void)
{
#ifdef _WIN32
	if (s_api && s_api->shutdown)
		s_api->shutdown();
	s_api = NULL;
	s_get_extra_fn = NULL;
	s_fetch_lobby_armor_fn = NULL;
	s_set_local_armor_fn = NULL;
	if (s_dll)
	{
		FreeLibrary(s_dll);
		s_dll = NULL;
	}
	s_hub_managed = 0;
#endif
}

int fl_loader_is_hub_managed(void)
{
#ifdef _WIN32
	return s_hub_managed;
#else
	return 0;
#endif
}

int fl_loader_is_ready(void)
{
#ifdef _WIN32
	return (!s_hub_managed && s_api != NULL) ? 1 : 0;
#else
	return 0;
#endif
}

int fl_loader_is_signed_in(void)
{
#ifdef _WIN32
	if (s_hub_managed)
	{
		char local_app[MAX_PATH], sess_path[MAX_PATH], line[256];
		const char *env_signed = getenv("HALO_FABERLIVE_SIGNED_IN");
		FILE *fp;
		if (env_signed && env_signed[0])
			return (strcmp(env_signed, "1") == 0 || _stricmp(env_signed, "true") == 0) ? 1 : 0;
		if (GetEnvironmentVariableA("LOCALAPPDATA", local_app, sizeof(local_app)) > 0)
		{
			int has_tok = 0;
			snprintf(sess_path, sizeof(sess_path), "%s\\FaberOnline\\account_session.txt", local_app);
			fp = fopen(sess_path, "r");
			if (fp)
			{
				while (fgets(line, sizeof(line), fp))
				{
					if (strncmp(line, "token=", 6) == 0 && line[6] != '\0' && line[6] != '\r' && line[6] != '\n')
					{
						has_tok = 1;
						break;
					}
				}
				fclose(fp);
			}
			return has_tok;
		}
		return 0;
	}
	if (s_api && s_api->is_signed_in)
		return s_api->is_signed_in();
#endif
	return 0;
}

int fl_loader_open_guide(int tab_index)
{
#ifdef _WIN32
	if (s_hub_managed)
		return fl_signal_hub_overlay(1);
	if (s_api && s_api->open_guide)
		return s_api->open_guide(tab_index);
#else
	(void)tab_index;
#endif
	return 0;
}

int fl_loader_open_auth(int mode)
{
#ifdef _WIN32
	if (s_hub_managed)
		return fl_signal_hub_overlay(0);
	if (s_api && s_api->open_auth)
		return s_api->open_auth(mode);
#else
	(void)mode;
#endif
	return 0;
}

int fl_loader_get_profile(struct fl_profile_view *out_view)
{
	if (!out_view)
		return 0;
	memset(out_view, 0, sizeof(*out_view));
	out_view->offline = 1;
#ifdef _WIN32
	if (!s_hub_managed && s_api && s_api->get_profile)
		return s_api->get_profile(out_view);
#endif
	return 0;
}

int fl_loader_get_cosmetic_png(int np_id, char *out_path, size_t cap)
{
	if (out_path && cap > 0)
		out_path[0] = '\0';
#ifdef _WIN32
	if (s_api && s_api->get_cosmetic_png)
		return s_api->get_cosmetic_png(np_id, out_path, cap);
#else
	(void)np_id;
#endif
	return 0;
}

int fl_loader_get_emblem_atlases(char *out_fg_path, size_t fg_cap, char *out_bg_path, size_t bg_cap)
{
	if (out_fg_path && fg_cap > 0) out_fg_path[0] = '\0';
	if (out_bg_path && bg_cap > 0) out_bg_path[0] = '\0';
#ifdef _WIN32
	if (s_api && s_api->get_emblem_atlases)
		return s_api->get_emblem_atlases(out_fg_path, fg_cap, out_bg_path, bg_cap);
#endif
	return 0;
}

int fl_loader_submit_stats(const char *json_body)
{
#ifdef _WIN32
	if (s_api && s_api->submit_stats)
		return s_api->submit_stats(json_body);
#else
	(void)json_body;
#endif
	return 0;
}

int fl_loader_generate_device_code(char *out_code, size_t cap, char *out_err, size_t err_cap)
{
	if (out_code && cap > 0) out_code[0] = '\0';
	if (out_err && err_cap > 0) out_err[0] = '\0';
#ifdef _WIN32
	if (s_api && s_api->generate_device_code)
		return s_api->generate_device_code(out_code, cap, out_err, err_cap);
#endif
	if (out_err && err_cap > 0)
		snprintf(out_err, err_cap, "FaberOnlineLite.dll not loaded.");
	return 0;
}

void fl_loader_poll(void)
{
#ifdef _WIN32
	if (!s_hub_managed && s_api && s_api->poll)
		s_api->poll();
#endif
}

int fl_loader_get_extra_cosmetic(const char *key, char *out_val, size_t cap)
{
	if (out_val && cap > 0)
		out_val[0] = '\0';
#ifdef _WIN32
	if (!s_hub_managed && s_get_extra_fn && key && key[0])
		return s_get_extra_fn(key, out_val, cap);
#else
	(void)key;
#endif
	return 0;
}

int fl_loader_fetch_lobby_armor(const char *gamertags_csv, char *out_buf, size_t cap)
{
	if (out_buf && cap > 0)
		out_buf[0] = '\0';
#ifdef _WIN32
	if (s_fetch_lobby_armor_fn && gamertags_csv && gamertags_csv[0] && out_buf && cap > 0)
		return s_fetch_lobby_armor_fn(gamertags_csv, out_buf, cap);
#else
	(void)gamertags_csv;
#endif
	return 0;
}

int fl_loader_set_local_armor(const char *armor_line)
{
#ifdef _WIN32
	if (!s_hub_managed && s_set_local_armor_fn && armor_line && armor_line[0])
		return s_set_local_armor_fn(armor_line);
#else
	(void)armor_line;
#endif
	return 0;
}
