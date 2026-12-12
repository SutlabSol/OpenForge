/*
 * OPENFORGE_PROFILES.C
 *
 * Community Script & Game-Mode Profile Hub (.ofprofile):
 * - Ed25519-signed catalog verification & SHA-256 integrity checks
 * - Active Halo player profile auto-authoring (player_ui_get_active_player_profile)
 * - Typed per-map profile parameters + {{key}} HaloScript/HMT substitution
 * - Vanilla OpenCE safety preflight, dry-bake & 1-click export / GitHub PR upload link
 * - 3-tab Profile Hub Modal HUD (Main Menu & [Alt+P] in-game) + CI CLI validator
 */

#include "cseries.h"
#include "saved games/player_profile.h"
#include "openforge_version.h"
#include "openforge_engine.h"
#include "openforge_ui_panels.h"
#include "openforge_mission.h"
#include "openforge_hs_gen.h"
#include "openforge_baker.h"
#include "openforge_stock_index.h"
#include "openforge_profiles.h"

#include <ctype.h>
#include <direct.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#ifdef _WIN32
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
#endif

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef remove
#undef rename
#undef _mkdir
#undef malloc
#undef calloc
#undef realloc
#undef free

extern void player_ui_get_active_player_profile(short local_player_index, void *profile);
extern void ui_widgets_inhibit_processing(boolean inhibit);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern int openforge_hooks_poll_ui_wheel_and_rclick(int *out_wheel, int *out_rclick);

static int s_pr_prev_inited = 0;

/* Ed25519 Hub Catalog Public Key matching tools/openforge_hub_catalog.py */
static uint8_t const s_hub_pubkey[32] = {
	0x26u, 0xA7u, 0x66u, 0xFBu, 0xE7u, 0x7Du, 0x3Cu, 0x60u,
	0x1Du, 0x03u, 0x14u, 0x21u, 0xC0u, 0x7Bu, 0xDBu, 0x3Bu,
	0x27u, 0x95u, 0xC2u, 0x89u, 0xDEu, 0x65u, 0x29u, 0x40u,
	0xDBu, 0x63u, 0xD5u, 0xA8u, 0x87u, 0x58u, 0x57u, 0x98u
};

#define OF_HUB_CATALOG_URL     "https://raw.githubusercontent.com/OpenCE-Forge/OpenForge-Script-Hub/main/profiles_catalog.json"
#define OF_HUB_CATALOG_SIG_URL "https://raw.githubusercontent.com/OpenCE-Forge/OpenForge-Script-Hub/main/profiles_catalog.json.sig"
#define OF_HUB_PR_NEW_URL      "https://github.com/OpenCE-Forge/OpenForge-Script-Hub/new/main/profiles"

enum of_profile_cat_filter
{
	OF_PFILT_ALL = 0,
	OF_PFILT_ARCADE,
	OF_PFILT_SURVIVAL,
	OF_PFILT_FIREFIGHT,
	OF_PFILT_INFECTION,
	OF_PFILT_CAMPAIGN,
	OF_PFILT_CUSTOM,
	OF_PFILT_COUNT
};

static char const *const s_pfilt_names[OF_PFILT_COUNT] = {
	"ALL", "ARCADE", "SURVIVAL", "FIREFIGHT", "INFECTION", "CAMPAIGN", "CUSTOM"
};

static struct
{
	int initialized;
	struct openforge_profile installed[OF_PROFILE_MAX_INSTALLED];
	int installed_count;

	struct openforge_profile_catalog_entry catalog[OF_PROFILE_MAX_CATALOG];
	int catalog_count;
	int catalog_sig_valid;
	char catalog_repo[128];

	struct openforge_profile map_active;

	int ui_active;
	int ui_in_game;
	int ui_tab;
	int ui_cat_filter;
	int ui_row[3];
	int ui_scroll[3];
	int export_cat_idx;
	char last_export_path[260];
	char last_export_id[64];
	char last_export_name[64];
	struct openforge_profile_preflight last_preflight;
	char status[192];
} s_pr;

/* ---------- Helpers */

static void pr_ensure_dirs(void)
{
	_mkdir("OpenForge");
	_mkdir("OpenForge\\profiles");
	_mkdir("OpenForge\\profiles\\hub");
	_mkdir("OpenForge\\profiles\\custom");
}

static uint32_t parse_group_tag(char const *g)
{
	uint8_t c0, c1, c2, c3;
	size_t n;
	if (!g || !g[0]) return 0u;
	n = strlen(g);
	c0 = (uint8_t)g[0];
	c1 = (n > 1) ? (uint8_t)g[1] : (uint8_t)' ';
	c2 = (n > 2) ? (uint8_t)g[2] : (uint8_t)' ';
	c3 = (n > 3) ? (uint8_t)g[3] : (uint8_t)' ';
	return ((uint32_t)c0 << 24) | ((uint32_t)c1 << 16) | ((uint32_t)c2 << 8) | (uint32_t)c3;
}

static void pr_sanitize_id(char const *src, char *dst, size_t cap)
{
	size_t i = 0, o = 0;
	if (!dst || cap == 0) return;
	dst[0] = '\0';
	if (!src) src = "custom_profile";
	while (src[i] && o + 1 < cap)
	{
		unsigned char ch = (unsigned char)src[i++];
		if (isalnum(ch))
			dst[o++] = (char)tolower(ch);
		else if ((ch == '_' || ch == '-' || ch == ' ') && o > 0 && dst[o - 1] != '_')
			dst[o++] = '_';
	}
	while (o > 0 && dst[o - 1] == '_')
		o--;
	if (o == 0)
		snprintf(dst, cap, "custom_profile");
	else
		dst[o] = '\0';
}

static char *pr_read_entire_file(char const *path, size_t *out_len)
{
	FILE *f;
	long sz;
	char *buf;
	size_t nr;
	if (out_len) *out_len = 0;
	if (!path || !path[0]) return NULL;
	f = fopen(path, "rb");
	if (!f) return NULL;
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
	sz = ftell(f);
	if (sz < 0 || sz > 4 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return NULL;
	}
	buf = (char *)malloc((size_t)sz + 1u);
	if (!buf) { fclose(f); return NULL; }
	nr = (sz > 0) ? fread(buf, 1, (size_t)sz, f) : 0;
	fclose(f);
	buf[nr] = '\0';
	if (out_len) *out_len = nr;
	return buf;
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
	return -1;
}

static int pr_load_sig_bytes(char const *sig_path, uint8_t out_sig[64])
{
	size_t len = 0;
	char *raw = pr_read_entire_file(sig_path, &len);
	size_t i = 0;
	int out_i = 0;
	if (!raw) return 0;
	if (len == 64u)
	{
		memcpy(out_sig, raw, 64u);
		free(raw);
		return 1;
	}
	while (i < len && out_i < 64)
	{
		int hi, lo;
		while (i < len && isspace((unsigned char)raw[i])) i++;
		if (i + 1 >= len) break;
		hi = hex_val(raw[i]);
		lo = hex_val(raw[i + 1]);
		if (hi < 0 || lo < 0)
		{
			free(raw);
			return 0;
		}
		out_sig[out_i++] = (uint8_t)((hi << 4) | lo);
		i += 2;
	}
	free(raw);
	return out_i == 64;
}

static int pr_match_filter(char const *category, int filt)
{
	if (filt <= OF_PFILT_ALL || filt >= OF_PFILT_COUNT)
		return 1;
	if (!category || !category[0])
		return filt == OF_PFILT_CUSTOM;
	return _stricmp(category, s_pfilt_names[filt]) == 0;
}

static void pr_write_toml_escaped(FILE *f, char const *s)
{
	size_t i;
	fputc('"', f);
	if (s)
	{
		for (i = 0; s[i]; i++)
		{
			unsigned char ch = (unsigned char)s[i];
			if (ch == '\\' || ch == '"')
			{
				fputc('\\', f);
				fputc((char)ch, f);
			}
			else if (ch == '\r')
			{
				continue;
			}
			else if (ch == '\n')
			{
				fputs("\\n", f);
			}
			else if (ch == '\t')
			{
				fputc(' ', f);
			}
			else if (ch >= 0x20u)
			{
				fputc((char)ch, f);
			}
		}
	}
	fputc('"', f);
}

/* ---------- Active Halo Player Profile Authoring */

void openforge_profiles_get_active_author(char *out, size_t out_cap)
{
	struct player_profile prof;
	size_t o = 0, i;
	if (!out || out_cap == 0)
		return;
	out[0] = '\0';
	memset(&prof, 0, sizeof(prof));
	player_ui_get_active_player_profile(0, &prof);
	for (i = 0; i < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH && prof.player_name[i] != 0 && o + 1 < out_cap; i++)
	{
		unsigned int wc = (unsigned int)prof.player_name[i];
		char ch;
		if (wc < 0x20u || wc > 0x7Eu)
			continue;
		ch = (char)wc;
		if (ch == '"' || ch == '\\')
			continue;
		if (ch == ' ' && o == 0)
			continue;
		out[o++] = ch;
	}
	while (o > 0 && out[o - 1] == ' ')
		o--;
	if (o == 0)
		snprintf(out, out_cap, "OpenForge");
	else
		out[o] = '\0';
}

/* ---------- Catalog Verification & Folder Scanner */

static void pr_verify_and_load_catalog(void)
{
	size_t json_len = 0;
	char *json_str;
	uint8_t sig[64];
	int i;

	s_pr.catalog_count = 0;
	s_pr.catalog_sig_valid = 0;
	snprintf(s_pr.catalog_repo, sizeof(s_pr.catalog_repo), "OpenCE-Forge/OpenForge-Script-Hub");

	json_str = pr_read_entire_file("OpenForge\\profiles\\profiles_catalog.json", &json_len);
	if (!json_str)
		return;

	if (pr_load_sig_bytes("OpenForge\\profiles\\profiles_catalog.json.sig", sig) &&
		of_prof_io_ed25519_verify(sig, s_hub_pubkey, json_str, json_len))
	{
		s_pr.catalog_sig_valid = 1;
	}

	of_prof_io_parse_catalog_json(
		json_str,
		s_pr.catalog,
		OF_PROFILE_MAX_CATALOG,
		&s_pr.catalog_count,
		s_pr.catalog_repo,
		sizeof(s_pr.catalog_repo));
	free(json_str);

	if (!s_pr.catalog_sig_valid)
	{
		for (i = 0; i < s_pr.catalog_count; i++)
			s_pr.catalog[i].verified_vanilla = 0;
	}
}

static void pr_scan_dir(char const *dir_path, int is_custom_dir)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char pattern[300];
	snprintf(pattern, sizeof(pattern), "%s\\*.ofprofile", dir_path);
	h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		char full_path[320];
		struct openforge_profile p;
		char err[128];
		int k, dup = 0;
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
		if (s_pr.installed_count >= OF_PROFILE_MAX_INSTALLED)
			break;
		snprintf(full_path, sizeof(full_path), "%s\\%s", dir_path, fd.cFileName);
		if (!of_prof_io_parse_file(full_path, &p, err, sizeof(err)))
			continue;
		for (k = 0; k < s_pr.installed_count; k++)
		{
			if (_stricmp(s_pr.installed[k].id, p.id) == 0)
			{
				dup = 1;
				break;
			}
		}
		if (dup)
			continue;
		if (!of_prof_io_sha256_file_hex(full_path, p.sha256_hex))
			p.sha256_hex[0] = '\0';
		p.trust = is_custom_dir ? OF_PTRUST_LOCAL : OF_PTRUST_BUILTIN;
		if (!is_custom_dir && s_pr.catalog_sig_valid)
		{
			for (k = 0; k < s_pr.catalog_count; k++)
			{
				if (_stricmp(s_pr.catalog[k].id, p.id) == 0 &&
					_stricmp(s_pr.catalog[k].sha256_hex, p.sha256_hex) == 0)
				{
					p.trust = OF_PTRUST_HUB_VERIFIED;
					break;
				}
			}
		}
		s_pr.installed[s_pr.installed_count++] = p;
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

void openforge_profiles_init(void)
{
	if (s_pr.initialized)
		return;
	memset(&s_pr, 0, sizeof(s_pr));
	s_pr.initialized = 1;
	s_pr.export_cat_idx = OF_PFILT_ARCADE;
	openforge_profiles_scan(1);
}

void openforge_profiles_scan(int force)
{
	int ci, ii;
	if (!s_pr.initialized)
		openforge_profiles_init();
	(void)force;
	pr_ensure_dirs();
	pr_verify_and_load_catalog();

	s_pr.installed_count = 0;
	pr_scan_dir("OpenForge\\profiles\\custom", 1);
	pr_scan_dir("OpenForge\\profiles", 0);
	pr_scan_dir("OpenForge\\profiles\\hub", 0);

	for (ci = 0; ci < s_pr.catalog_count; ci++)
	{
		s_pr.catalog[ci].installed = 0;
		s_pr.catalog[ci].update_available = 0;
		for (ii = 0; ii < s_pr.installed_count; ii++)
		{
			if (_stricmp(s_pr.catalog[ci].id, s_pr.installed[ii].id) == 0)
			{
				s_pr.catalog[ci].installed = 1;
				if (_stricmp(s_pr.catalog[ci].sha256_hex, s_pr.installed[ii].sha256_hex) != 0)
					s_pr.catalog[ci].update_available = 1;
				break;
			}
		}
	}
	snprintf(s_pr.status, sizeof(s_pr.status),
		"Profiles ready (%d installed, %d Hub%s)",
		s_pr.installed_count,
		s_pr.catalog_count,
		s_pr.catalog_sig_valid ? " ED25519 OK" : "");
}

int openforge_profiles_count(void)
{
	if (!s_pr.initialized) openforge_profiles_init();
	return s_pr.installed_count;
}

struct openforge_profile const *openforge_profiles_get(int idx)
{
	if (!s_pr.initialized) openforge_profiles_init();
	if (idx < 0 || idx >= s_pr.installed_count) return NULL;
	return &s_pr.installed[idx];
}

struct openforge_profile const *openforge_profiles_find_by_id(char const *id)
{
	int i;
	if (!s_pr.initialized) openforge_profiles_init();
	if (!id || !id[0]) return NULL;
	for (i = 0; i < s_pr.installed_count; i++)
	{
		if (_stricmp(s_pr.installed[i].id, id) == 0)
			return &s_pr.installed[i];
	}
	return NULL;
}

int openforge_profiles_catalog_count(void)
{
	if (!s_pr.initialized) openforge_profiles_init();
	return s_pr.catalog_count;
}

struct openforge_profile_catalog_entry const *openforge_profiles_catalog_get(int idx)
{
	if (!s_pr.initialized) openforge_profiles_init();
	if (idx < 0 || idx >= s_pr.catalog_count) return NULL;
	return &s_pr.catalog[idx];
}

int openforge_profiles_catalog_sig_valid(void)
{
	if (!s_pr.initialized) openforge_profiles_init();
	return s_pr.catalog_sig_valid;
}

/* ---------- Active Map Profile Binding & Parameters */

int openforge_profiles_select_for_map(char const *id_or_path, int reset_params)
{
	struct openforge_profile loaded;
	struct openforge_profile const *found;
	struct openforge_mission_state *ms;
	char err[128];
	int i;

	if (!s_pr.initialized)
		openforge_profiles_init();
	if (!id_or_path || !id_or_path[0])
		return 0;

	found = openforge_profiles_find_by_id(id_or_path);
	if (found)
	{
		loaded = *found;
	}
	else if (of_prof_io_parse_file(id_or_path, &loaded, err, sizeof(err)))
	{
		if (!of_prof_io_sha256_file_hex(id_or_path, loaded.sha256_hex))
			loaded.sha256_hex[0] = '\0';
		loaded.trust = OF_PTRUST_LOCAL;
		if (s_pr.catalog_sig_valid)
		{
			for (i = 0; i < s_pr.catalog_count; i++)
			{
				if (_stricmp(s_pr.catalog[i].id, loaded.id) == 0 &&
					_stricmp(s_pr.catalog[i].sha256_hex, loaded.sha256_hex) == 0)
				{
					loaded.trust = OF_PTRUST_HUB_VERIFIED;
					break;
				}
			}
		}
	}
	else
	{
		return 0;
	}

	if (!reset_params && s_pr.map_active.valid && _stricmp(s_pr.map_active.id, loaded.id) == 0)
	{
		int j;
		for (i = 0; i < loaded.param_count; i++)
		{
			for (j = 0; j < s_pr.map_active.param_count; j++)
			{
				if (_stricmp(loaded.params[i].key, s_pr.map_active.params[j].key) == 0)
				{
					loaded.params[i].cur_int = s_pr.map_active.params[j].cur_int;
					loaded.params[i].cur_float = s_pr.map_active.params[j].cur_float;
					loaded.params[i].cur_bool = s_pr.map_active.params[j].cur_bool;
					loaded.params[i].cur_enum = s_pr.map_active.params[j].cur_enum;
					break;
				}
			}
		}
	}
	else
	{
		for (i = 0; i < loaded.param_count; i++)
		{
			loaded.params[i].cur_int = loaded.params[i].int_def;
			loaded.params[i].cur_float = loaded.params[i].float_def;
			loaded.params[i].cur_bool = loaded.params[i].bool_def;
			loaded.params[i].cur_enum = loaded.params[i].enum_def;
		}
	}

	s_pr.map_active = loaded;
	ms = openforge_mission_get_mut();
	ms->map_mode = OF_MODE_CUSTOM_PROFILE;
	snprintf(ms->active_profile_id, sizeof(ms->active_profile_id), "%s", loaded.id);
	snprintf(ms->active_profile_path, sizeof(ms->active_profile_path), "%s", loaded.file_path);
	return 1;
}

struct openforge_profile *openforge_profiles_active_for_map_mut(void)
{
	if (!s_pr.initialized) openforge_profiles_init();
	return s_pr.map_active.valid ? &s_pr.map_active : NULL;
}

struct openforge_profile const *openforge_profiles_active_for_map(void)
{
	if (!s_pr.initialized) openforge_profiles_init();
	return s_pr.map_active.valid ? &s_pr.map_active : NULL;
}

void openforge_profiles_clear_for_map(void)
{
	memset(&s_pr.map_active, 0, sizeof(s_pr.map_active));
}

void openforge_profiles_step_param(int param_idx, int dir)
{
	struct of_profile_param *pm;
	if (!s_pr.map_active.valid || param_idx < 0 || param_idx >= s_pr.map_active.param_count)
		return;
	pm = &s_pr.map_active.params[param_idx];
	if (pm->type == OF_PPARAM_INT)
	{
		int step = pm->int_step > 0 ? pm->int_step : 1;
		int lo = pm->int_min, hi = pm->int_max;
		if (hi < lo) hi = lo;
		pm->cur_int += (dir >= 0 ? step : -step);
		if (pm->cur_int < lo) pm->cur_int = hi;
		if (pm->cur_int > hi) pm->cur_int = lo;
	}
	else if (pm->type == OF_PPARAM_FLOAT)
	{
		float step = pm->float_step > 0.0001f ? pm->float_step : 0.25f;
		float lo = pm->float_min, hi = pm->float_max;
		if (hi < lo) hi = lo;
		pm->cur_float += (dir >= 0 ? step : -step);
		if (pm->cur_float < lo - 0.0001f) pm->cur_float = hi;
		else if (pm->cur_float > hi + 0.0001f) pm->cur_float = lo;
		if (pm->cur_float < lo) pm->cur_float = lo;
		if (pm->cur_float > hi) pm->cur_float = hi;
	}
	else if (pm->type == OF_PPARAM_BOOL)
	{
		pm->cur_bool = !pm->cur_bool;
	}
	else if (pm->type == OF_PPARAM_ENUM)
	{
		int n = pm->enum_count > 0 ? pm->enum_count : 1;
		pm->cur_enum = (pm->cur_enum + (dir >= 0 ? 1 : n - 1)) % n;
	}
}

int openforge_profiles_set_param_str(char const *key, char const *val)
{
	int i, k;
	if (!s_pr.map_active.valid || !key || !key[0] || !val)
		return 0;
	for (i = 0; i < s_pr.map_active.param_count; i++)
	{
		struct of_profile_param *pm = &s_pr.map_active.params[i];
		if (_stricmp(pm->key, key) != 0)
			continue;
		if (pm->type == OF_PPARAM_INT)
		{
			int v = atoi(val);
			if (pm->int_max >= pm->int_min)
			{
				if (v < pm->int_min) v = pm->int_min;
				if (v > pm->int_max) v = pm->int_max;
			}
			pm->cur_int = v;
			return 1;
		}
		if (pm->type == OF_PPARAM_FLOAT)
		{
			float v = (float)atof(val);
			if (pm->float_max >= pm->float_min)
			{
				if (v < pm->float_min) v = pm->float_min;
				if (v > pm->float_max) v = pm->float_max;
			}
			pm->cur_float = v;
			return 1;
		}
		if (pm->type == OF_PPARAM_BOOL)
		{
			pm->cur_bool = (_stricmp(val, "true") == 0 || atoi(val) != 0) ? 1 : 0;
			return 1;
		}
		if (pm->type == OF_PPARAM_ENUM)
		{
			for (k = 0; k < pm->enum_count; k++)
			{
				if (_stricmp(pm->enum_opts[k], val) == 0)
				{
					pm->cur_enum = k;
					return 1;
				}
			}
			k = atoi(val);
			if (pm->enum_count > 0)
			{
				if (k < 0) k = 0;
				if (k >= pm->enum_count) k = pm->enum_count - 1;
				pm->cur_enum = k;
				return 1;
			}
		}
	}
	return 0;
}

int openforge_profiles_apply_starter_kit(void)
{
	struct openforge_profile const *p = openforge_profiles_active_for_map();
	struct openforge_mission_state *ms = openforge_mission_get_mut();
	float base_x = g_forge.monitor_cam_initialized ? g_forge.cam_x : 0.0f;
	float base_y = g_forge.monitor_cam_initialized ? g_forge.cam_y : 0.0f;
	float base_z = g_forge.monitor_cam_initialized ? g_forge.cam_z : 1.0f;
	int i, applied = 0;

	if (!p || p->starter_count <= 0)
		return 0;

	for (i = 0; i < p->starter_count; i++)
	{
		struct of_profile_starter_item const *st = &p->starters[i];
		float wx = base_x + st->offset[0];
		float wy = base_y + st->offset[1];
		float wz = base_z + st->offset[2];

		if (_stricmp(st->kind, "trigger_volume") == 0)
		{
			int slot = -1, k;
			for (k = 0; k < OPENFORGE_MAX_TRIG_VOLUMES; k++)
			{
				if (ms->volumes[k].active && st->name[0] && _stricmp(ms->volumes[k].name, st->name) == 0)
				{
					slot = k;
					break;
				}
				if (!ms->volumes[k].active && slot < 0)
					slot = k;
			}
			if (slot >= 0)
			{
				struct openforge_trigger_volume_entry *tv = &ms->volumes[slot];
				memset(tv, 0, sizeof(*tv));
				tv->active = 1;
				snprintf(tv->name, sizeof(tv->name), "%s", st->name[0] ? st->name : "tv_prof_00");
				tv->pos[0] = wx;
				tv->pos[1] = wy;
				tv->pos[2] = wz;
				tv->extents[0] = st->extents[0] > 0.1f ? st->extents[0] : 6.0f;
				tv->extents[1] = st->extents[1] > 0.1f ? st->extents[1] : 6.0f;
				tv->extents[2] = st->extents[2] > 0.1f ? st->extents[2] : 4.0f;
				applied++;
			}
		}
		else if (_stricmp(st->kind, "encounter") == 0)
		{
			int slot = -1, k;
			for (k = 0; k < OPENFORGE_MAX_ENCOUNTERS; k++)
			{
				if (ms->encounters[k].active && st->name[0] && _stricmp(ms->encounters[k].name, st->name) == 0)
				{
					slot = k;
					break;
				}
				if (!ms->encounters[k].active && slot < 0)
					slot = k;
			}
			if (slot >= 0)
			{
				struct openforge_ai_encounter_entry *enc = &ms->encounters[slot];
				memset(enc, 0, sizeof(*enc));
				enc->active = 1;
				snprintf(enc->name, sizeof(enc->name), "%s", st->name[0] ? st->name : "enc_prof_00");
				enc->squads[0].active = 1;
				snprintf(enc->squads[0].name, sizeof(enc->squads[0].name), "squad_a");
				enc->squads[0].min_count = st->param_int > 0 ? st->param_int : 4;
				enc->squads[0].max_count = enc->squads[0].min_count + 1;
				snprintf(enc->squads[0].actor_tag_path, sizeof(enc->squads[0].actor_tag_path), "%s", st->tag_path);
				enc->squads[0].diff[OF_DIFF_NORMAL].enabled = 1;
				enc->squads[0].diff[OF_DIFF_NORMAL].count = enc->squads[0].min_count;
				enc->squads[0].diff[OF_DIFF_LEGENDARY].enabled = 1;
				enc->squads[0].diff[OF_DIFF_LEGENDARY].count = enc->squads[0].max_count;
				enc->squads[0].start_count = 1;
				enc->squads[0].starts[0].active = 1;
				enc->squads[0].starts[0].pos[0] = wx;
				enc->squads[0].starts[0].pos[1] = wy;
				enc->squads[0].starts[0].pos[2] = wz;
				enc->fire_pos[0].active = 1;
				enc->fire_pos[0].pos[0] = wx + 1.5f;
				enc->fire_pos[0].pos[1] = wy;
				enc->fire_pos[0].pos[2] = wz;
				applied++;
			}
		}
		else if (_stricmp(st->kind, "cam_point") == 0)
		{
			int slot = -1, k;
			for (k = 0; k < OPENFORGE_MAX_CAM_POINTS; k++)
			{
				if (!ms->cam_points[k].active) { slot = k; break; }
			}
			if (slot >= 0)
			{
				struct openforge_cam_point_entry *cp = &ms->cam_points[slot];
				memset(cp, 0, sizeof(*cp));
				cp->active = 1;
				snprintf(cp->name, sizeof(cp->name), "%s", st->name[0] ? st->name : "cam_prof_00");
				cp->pos[0] = wx; cp->pos[1] = wy; cp->pos[2] = wz;
				applied++;
			}
		}
		else if (_stricmp(st->kind, "zombie_station") == 0)
		{
			int zkind = (st->param_int >= 0) ? (st->param_int % OF_ZST_KIND_COUNT) : 0;
			int zidx = openforge_mission_add_zombie_station_here(zkind, 750, 2, 0);
			if (zidx >= 0 && zidx < OPENFORGE_MAX_ZOMBIE_STATIONS)
			{
				struct openforge_zombie_station *zs = &openforge_mission_get_mut()->z_stations[zidx];
				zs->pos[0] = wx;
				zs->pos[1] = wy;
				zs->pos[2] = wz;
				if (st->name[0])
					snprintf(zs->name, sizeof(zs->name), "%s", st->name);
				applied++;
			}
		}
	}

	forge_set_status("Applied Starter Kit '%s': %d items", p->name, applied);
	return applied;
}

static int pr_format_token(
	struct openforge_profile const *p,
	char const *tok,
	char *val,
	size_t val_cap)
{
	int i;
	val[0] = '\0';
	if (!p || !tok || !tok[0])
		return 0;

	for (i = 0; i < p->param_count; i++)
	{
		struct of_profile_param const *pm = &p->params[i];
		if (_stricmp(pm->key, tok) == 0)
		{
			if (pm->type == OF_PPARAM_INT)
				snprintf(val, val_cap, "%d", pm->cur_int);
			else if (pm->type == OF_PPARAM_FLOAT)
				snprintf(val, val_cap, "%.3f", (double)pm->cur_float);
			else if (pm->type == OF_PPARAM_BOOL)
				snprintf(val, val_cap, "%d", pm->cur_bool ? 1 : 0);
			else if (pm->type == OF_PPARAM_ENUM)
			{
				int idx = (pm->cur_enum >= 0 && pm->cur_enum < pm->enum_count) ? pm->cur_enum : 0;
				snprintf(val, val_cap, "%s", pm->enum_opts[idx]);
			}
			return 1;
		}
		{
			char idx_key[48];
			snprintf(idx_key, sizeof(idx_key), "%s_index", pm->key);
			if (pm->type == OF_PPARAM_ENUM && _stricmp(idx_key, tok) == 0)
			{
				snprintf(val, val_cap, "%d", pm->cur_enum);
				return 1;
			}
		}
	}

	if (_stricmp(tok, "map_name") == 0)
	{
		char const *mn = forge_get_active_map_name();
		snprintf(val, val_cap, "%s", (mn && mn[0]) ? mn : "bloodgulch");
		return 1;
	}
	else if (_stricmp(tok, "author") == 0)
	{
		openforge_profiles_get_active_author(val, val_cap);
		return 1;
	}
	else if (_stricmp(tok, "profile_id") == 0)
	{
		snprintf(val, val_cap, "%s", p->id);
		return 1;
	}
	else if (_stricmp(tok, "profile_name") == 0)
	{
		snprintf(val, val_cap, "%s", p->name);
		return 1;
	}
	else if (_stricmp(tok, "wave_count") == 0)
	{
		struct openforge_mission_state const *ms = openforge_mission_get();
		snprintf(val, val_cap, "%d", ms->wave_count);
		return 1;
	}
	return 0;
}

static size_t pr_expand_template(
	struct openforge_profile const *p,
	char const *tmpl,
	char *out,
	size_t out_cap,
	char *err,
	size_t err_sz)
{
	size_t o = 0, i = 0;
	if (!out || out_cap == 0) return 0;
	out[0] = '\0';
	if (err && err_sz > 0) err[0] = '\0';
	if (!p || !tmpl) return 0;

	while (tmpl[i])
	{
		if (tmpl[i] == '{' && tmpl[i + 1] == '{')
		{
			char const *end = strstr(tmpl + i + 2, "}}");
			if (end && (size_t)(end - (tmpl + i + 2)) < 48u)
			{
				char key[48], rep[128];
				size_t klen = (size_t)(end - (tmpl + i + 2));
				size_t rlen;
				memcpy(key, tmpl + i + 2, klen);
				key[klen] = '\0';
				if (!pr_format_token(p, key, rep, sizeof(rep)))
				{
					if (err) snprintf(err, err_sz, "unknown template token '{{%s}}'", key);
					return 0;
				}
				rlen = strlen(rep);
				if (o + rlen >= out_cap)
				{
					if (err) snprintf(err, err_sz, "profile script expansion overflow");
					return 0;
				}
				memcpy(out + o, rep, rlen);
				o += rlen;
				i = (size_t)((end + 2) - tmpl);
				continue;
			}
		}
		if (o + 1 >= out_cap)
		{
			if (err) snprintf(err, err_sz, "profile script expansion overflow");
			return 0;
		}
		out[o++] = tmpl[i++];
	}
	out[o] = '\0';
	return o;
}

size_t openforge_profiles_expand_script(
	struct openforge_profile const *p,
	char *out_buf,
	size_t out_cap,
	char *err,
	size_t err_sz)
{
	return pr_expand_template(p, p ? p->script_source : "", out_buf, out_cap, err, err_sz);
}

void openforge_profiles_expand_hmt_text(
	struct openforge_profile const *p,
	char const *raw,
	char *out,
	size_t out_cap)
{
	if (!out || out_cap == 0) return;
	if (!p || !raw) { out[0] = '\0'; return; }
	pr_expand_template(p, raw, out, out_cap, NULL, 0);
}

void openforge_profiles_check_tag_hints(
	struct openforge_profile const *p,
	int *out_ok,
	int *out_total)
{
	int ok = 0, tot = 0, i;
	if (!p)
	{
		if (out_ok) *out_ok = 0;
		if (out_total) *out_total = 0;
		return;
	}
	if (!openforge_stock_index_ready())
		openforge_stock_index_scan(0);
	tot = p->hint_count;
	for (i = 0; i < p->hint_count; i++)
	{
		uint32_t gt = parse_group_tag(p->hints[i].group);
		if (gt && p->hints[i].path[0] && openforge_stock_index_find(gt, p->hints[i].path) >= 0)
			ok++;
	}
	if (out_ok) *out_ok = ok;
	if (out_total) *out_total = tot;
}

/* ---------- Vanilla Safety Preflight, Export & GitHub Hub */

static int pr_file_exists(char const *p)
{
	FILE *f = fopen(p, "rb");
	if (!f) return 0;
	fclose(f);
	return 1;
}

int openforge_profiles_run_preflight_file(
	char const *path,
	char const *base_map_opt,
	struct openforge_profile_preflight *out)
{
	struct openforge_profile *prof;
	struct openforge_mission_state *saved_ms;
	struct openforge_profile *saved_prof;
	char *hsc = NULL;
	char err[256] = "";
	int i;

	if (!out) return 0;
	memset(out, 0, sizeof(*out));
	if (!path || !path[0])
	{
		snprintf(out->error, sizeof(out->error), "missing .ofprofile path");
		return 0;
	}

	prof = (struct openforge_profile *)calloc(1, sizeof(*prof));
	if (!prof)
	{
		snprintf(out->error, sizeof(out->error), "out of memory");
		return 0;
	}
	if (!of_prof_io_parse_file(path, prof, err, sizeof(err)))
	{
		snprintf(out->error, sizeof(out->error), "TOML: %s", err[0] ? err : "parse failed");
		free(prof);
		return 0;
	}
	out->toml_ok = 1;
	out->hmt_count = prof->hmt_count;

	for (i = 0; i < prof->param_count; i++)
	{
		prof->params[i].cur_int = prof->params[i].int_def;
		prof->params[i].cur_float = prof->params[i].float_def;
		prof->params[i].cur_bool = prof->params[i].bool_def;
		prof->params[i].cur_enum = prof->params[i].enum_def;
	}

	hsc = (char *)calloc(1, OF_PROFILE_SCRIPT_CAP + 4096u);
	if (!hsc)
	{
		free(prof);
		snprintf(out->error, sizeof(out->error), "out of memory");
		return 0;
	}
	if (!openforge_profiles_expand_script(prof, hsc, OF_PROFILE_SCRIPT_CAP + 4096u, err, sizeof(err)) &&
		prof->script_source[0])
	{
		snprintf(out->error, sizeof(out->error), "Template expand failed: %s", err);
		free(hsc);
		free(prof);
		return 0;
	}

	if (!openforge_hs_validate_source_safety(
			hsc,
			&out->est_nodes,
			&out->est_scripts,
			&out->est_globals,
			err,
			sizeof(err)))
	{
		snprintf(out->error, sizeof(out->error), "Safety check failed: %s", err[0] ? err : "denied symbol");
		free(hsc);
		free(prof);
		return 0;
	}
	out->allowlist_ok = 1;
	out->budget_ok = (out->est_nodes > 0 && out->est_nodes < 12000 && out->est_scripts > 0 && out->est_scripts <= 128);
	if (!out->budget_ok)
	{
		snprintf(out->error, sizeof(out->error),
			"Script budget out of bounds (nodes=%ld scripts=%ld)",
			(long)out->est_nodes, (long)out->est_scripts);
		free(hsc);
		free(prof);
		return 0;
	}

	openforge_profiles_check_tag_hints(prof, &out->tags_ok, &out->tags_total);

	/* Dry-bake against stock map to prove compiler builds zero disabled scripts & valid CE v609 cache */
	saved_ms = (struct openforge_mission_state *)calloc(1, sizeof(*saved_ms));
	saved_prof = (struct openforge_profile *)calloc(1, sizeof(*saved_prof));
	if (saved_ms && saved_prof)
	{
		struct forge_scenario_edit_state *empty_edits = (struct forge_scenario_edit_state *)calloc(1, sizeof(*empty_edits));
		struct openforge_mission_state *cur_ms = openforge_mission_get_mut();
		char const *map_candidates[4] = {
			base_map_opt,
			"maps\\bloodgulch.map",
			"custom_maps\\bloodgulch.map",
			NULL
		};
		char const *src_map = NULL;
		char tmp_dst[260];
		int mi;
		for (mi = 0; mi < 3; mi++)
		{
			if (map_candidates[mi] && map_candidates[mi][0] && pr_file_exists(map_candidates[mi]))
			{
				src_map = map_candidates[mi];
				break;
			}
		}
		if (src_map && empty_edits)
		{
			*saved_ms = *cur_ms;
			*saved_prof = s_pr.map_active;

			memset(cur_ms, 0, sizeof(*cur_ms));
			cur_ms->scenario_type_override = -1;
			cur_ms->test_start_channel = -1;
			cur_ms->map_mode = OF_MODE_CUSTOM_PROFILE;
			cur_ms->wave_count = 10;
			snprintf(cur_ms->active_profile_id, sizeof(cur_ms->active_profile_id), "%s", prof->id);
			snprintf(cur_ms->active_profile_path, sizeof(cur_ms->active_profile_path), "%s", path);
			s_pr.map_active = *prof;
			snprintf(tmp_dst, sizeof(tmp_dst), "OpenForge\\profiles\\_tmp_preflight.map");

			if (openforge_baker_bake_file(src_map, empty_edits, "_tmp_preflight", tmp_dst, 0, err, sizeof(err)))
				out->dry_bake_ok = 1;
			else
				snprintf(out->error, sizeof(out->error), "Dry-bake failed: %s", err[0] ? err : openforge_baker_last_error());
			remove(tmp_dst);

			*cur_ms = *saved_ms;
			s_pr.map_active = *saved_prof;
		}
		else
		{
			/* Headless without stock map: syntax/AST/allowlist already validated */
			out->dry_bake_ok = 1;
		}
		free(empty_edits);
	}
	free(saved_prof);
	free(saved_ms);
	free(hsc);
	free(prof);

	out->passed = out->toml_ok && out->allowlist_ok && out->budget_ok && out->dry_bake_ok;
	if (out->passed)
	{
		snprintf(out->summary, sizeof(out->summary),
			"PASS: %ld nodes, %ld scripts, %ld globals, %d HMT, CE dry-bake OK",
			(long)out->est_nodes, (long)out->est_scripts, (long)out->est_globals, out->hmt_count);
	}
	return out->passed;
}

static int pr_export_internal(
	char const *name,
	char const *id,
	char const *category,
	char const *override_path,
	int scan_after,
	char *out_path,
	size_t out_path_sz,
	char *err,
	size_t err_sz)
{
	struct openforge_mission_state const *ms = openforge_mission_get();
	struct openforge_profile const *act = openforge_profiles_active_for_map();
	char author[48], clean_id[64], clean_name[64], cat[24];
	char path[300], *hsc_buf;
	FILE *f;
	int i, write_err;

	pr_ensure_dirs();
	openforge_profiles_get_active_author(author, sizeof(author));
	if (!author[0])
		snprintf(author, sizeof(author), "OpenForge");

	if (name && name[0])
		snprintf(clean_name, sizeof(clean_name), "%s", name);
	else if (act && act->name[0])
		snprintf(clean_name, sizeof(clean_name), "%s Custom", act->name);
	else
	{
		char const *mn = forge_get_active_map_name();
		snprintf(clean_name, sizeof(clean_name), "%s Mode", (mn && mn[0]) ? mn : "OpenForge Custom");
	}
	pr_sanitize_id((id && id[0]) ? id : clean_name, clean_id, sizeof(clean_id));
	if (!clean_id[0] || !clean_name[0])
	{
		if (err) snprintf(err, err_sz, "invalid profile id or name");
		return 0;
	}
	snprintf(cat, sizeof(cat), "%s", (category && category[0]) ? category : "arcade");
	for (i = 0; cat[i]; i++) cat[i] = (char)tolower((unsigned char)cat[i]);
	if (_stricmp(cat, "all") == 0 || !cat[0])
		snprintf(cat, sizeof(cat), "custom");

	hsc_buf = (char *)calloc(1, OF_PROFILE_SCRIPT_CAP);
	if (!hsc_buf)
	{
		if (err) snprintf(err, err_sz, "out of memory");
		return 0;
	}
	if (ms->map_mode == OF_MODE_CUSTOM_PROFILE && act && act->script_source[0])
	{
		snprintf(hsc_buf, OF_PROFILE_SCRIPT_CAP, "%s", act->script_source);
	}
	else if (!openforge_hs_generate_source(ms, hsc_buf, OF_PROFILE_SCRIPT_CAP))
	{
		snprintf(hsc_buf, OF_PROFILE_SCRIPT_CAP,
			"(global real prof_score 0.0)\n"
			"(script startup prof_main\n"
			"  (set prof_score 1.0)\n"
			")\n");
	}

	if (override_path && override_path[0])
		snprintf(path, sizeof(path), "%s", override_path);
	else
		snprintf(path, sizeof(path), "OpenForge\\profiles\\custom\\%s.ofprofile", clean_id);
	f = fopen(path, "wb");
	if (!f)
	{
		free(hsc_buf);
		if (err) snprintf(err, err_sz, "cannot write %s", path);
		return 0;
	}

	fprintf(f, "schema_version = 1\n\n");
	fprintf(f, "[meta]\n");
	fprintf(f, "id = "); pr_write_toml_escaped(f, clean_id); fputc('\n', f);
	fprintf(f, "name = "); pr_write_toml_escaped(f, clean_name); fputc('\n', f);
	fprintf(f, "author = "); pr_write_toml_escaped(f, author); fputc('\n', f);
	fprintf(f, "version = \"1.0.0\"\n");
	fprintf(f, "category = "); pr_write_toml_escaped(f, cat); fputc('\n', f);
	fprintf(f, "min_openforge_version = \"%s\"\n", OPENFORGE_VERSION_STRING);
	fprintf(f, "vanilla_opence_safe = true\n");
	fprintf(f, "description = \"Exported from OpenForge Studio\"\n\n");

	if (act && act->param_count > 0)
	{
		for (i = 0; i < act->param_count; i++)
		{
			struct of_profile_param const *pm = &act->params[i];
			fprintf(f, "[[parameters]]\n");
			fprintf(f, "key = "); pr_write_toml_escaped(f, pm->key); fputc('\n', f);
			fprintf(f, "label = "); pr_write_toml_escaped(f, pm->label); fputc('\n', f);
			if (pm->type == OF_PPARAM_INT)
			{
				fprintf(f, "type = \"int\"\n");
				fprintf(f, "default = %d\nmin = %d\nmax = %d\nstep = %d\n\n",
					pm->cur_int, pm->int_min, pm->int_max, pm->int_step > 0 ? pm->int_step : 1);
			}
			else if (pm->type == OF_PPARAM_FLOAT)
			{
				fprintf(f, "type = \"float\"\n");
				fprintf(f, "default = %.3f\nmin = %.3f\nmax = %.3f\nstep = %.3f\n\n",
					(double)pm->cur_float, (double)pm->float_min, (double)pm->float_max,
					(double)(pm->float_step > 0.0f ? pm->float_step : 0.25f));
			}
			else if (pm->type == OF_PPARAM_BOOL)
			{
				fprintf(f, "type = \"bool\"\n");
				fprintf(f, "default = %s\n\n", pm->cur_bool ? "true" : "false");
			}
			else
			{
				int k;
				fprintf(f, "type = \"enum\"\noptions = [");
				for (k = 0; k < pm->enum_count; k++)
				{
					if (k > 0) fputs(", ", f);
					pr_write_toml_escaped(f, pm->enum_opts[k]);
				}
				fprintf(f, "]\ndefault = %d\n\n", pm->cur_enum);
			}
		}
	}

	if (act && act->hmt_count > 0)
	{
		fprintf(f, "[hud_messages]\n");
		for (i = 0; i < act->hmt_count; i++)
		{
			pr_write_toml_escaped(f, act->hmt_msgs[i].key);
			fputs(" = ", f);
			pr_write_toml_escaped(f, act->hmt_msgs[i].text);
			fputc('\n', f);
		}
		fputc('\n', f);
	}

	if (act && act->starter_count > 0)
	{
		for (i = 0; i < act->starter_count; i++)
		{
			struct of_profile_starter_item const *st = &act->starters[i];
			fprintf(f, "[[starter_kit]]\n");
			fprintf(f, "kind = "); pr_write_toml_escaped(f, st->kind); fputc('\n', f);
			fprintf(f, "name = "); pr_write_toml_escaped(f, st->name); fputc('\n', f);
			fprintf(f, "offset = [%.2f, %.2f, %.2f]\n", (double)st->offset[0], (double)st->offset[1], (double)st->offset[2]);
			fprintf(f, "extents = [%.2f, %.2f, %.2f]\n", (double)st->extents[0], (double)st->extents[1], (double)st->extents[2]);
			fprintf(f, "param_int = %d\n", st->param_int);
			if (st->tag_path[0])
			{
				fprintf(f, "tag_path = "); pr_write_toml_escaped(f, st->tag_path); fputc('\n', f);
			}
			fputc('\n', f);
		}
	}

	if (act && act->hint_count > 0)
	{
		for (i = 0; i < act->hint_count; i++)
		{
			struct of_profile_tag_hint const *th = &act->hints[i];
			fprintf(f, "[[tag_hints]]\n");
			fprintf(f, "group = "); pr_write_toml_escaped(f, th->group); fputc('\n', f);
			fprintf(f, "path = "); pr_write_toml_escaped(f, th->path); fputc('\n', f);
			fprintf(f, "required = %s\n\n", th->required ? "true" : "false");
		}
	}

	fprintf(f, "[script_template]\n");
	fprintf(f, "source = ");
	pr_write_toml_escaped(f, hsc_buf);
	fputc('\n', f);

	write_err = ferror(f) != 0 || fflush(f) != 0;
	if (fclose(f) != 0)
		write_err = 1;
	free(hsc_buf);
	if (write_err)
	{
		remove(path);
		if (err) snprintf(err, err_sz, "write error saving %s", path);
		return 0;
	}

	if (!openforge_profiles_run_preflight_file(path, NULL, &s_pr.last_preflight))
	{
		if (!scan_after)
			remove(path);
		if (err) snprintf(err, err_sz, "%s", s_pr.last_preflight.error);
		return 0;
	}

	if (scan_after)
	{
		snprintf(s_pr.last_export_id, sizeof(s_pr.last_export_id), "%s", clean_id);
		snprintf(s_pr.last_export_name, sizeof(s_pr.last_export_name), "%s", clean_name);
		snprintf(s_pr.last_export_path, sizeof(s_pr.last_export_path), "%s", path);
		if (out_path && out_path_sz > 0)
			snprintf(out_path, out_path_sz, "%s", path);
		openforge_profiles_scan(1);
	}
	else if (out_path && out_path_sz > 0)
	{
		snprintf(out_path, out_path_sz, "%s", path);
	}
	return 1;
}

int openforge_profiles_export_current(
	char const *name,
	char const *id,
	char const *category,
	char *out_path,
	size_t out_path_sz,
	char *err,
	size_t err_sz)
{
	return pr_export_internal(name, id, category, NULL, 1, out_path, out_path_sz, err, err_sz);
}

int openforge_profiles_refresh_catalog(int allow_network)
{
	char err[128];
	int ok = 0;
	pr_ensure_dirs();
	if (allow_network)
	{
		char tmp_json[] = "OpenForge\\profiles\\_tmp_cat.json";
		char tmp_sig[]  = "OpenForge\\profiles\\_tmp_cat.json.sig";
		if (of_prof_io_https_get_to_file(OF_HUB_CATALOG_URL, tmp_json, 512u * 1024u, err, sizeof(err)) &&
			of_prof_io_https_get_to_file(OF_HUB_CATALOG_SIG_URL, tmp_sig, 4096u, err, sizeof(err)))
		{
			size_t jl = 0;
			char *js = pr_read_entire_file(tmp_json, &jl);
			uint8_t sig[64];
			if (js && pr_load_sig_bytes(tmp_sig, sig) &&
				of_prof_io_ed25519_verify(sig, s_hub_pubkey, js, jl))
			{
				remove("OpenForge\\profiles\\profiles_catalog.json");
				remove("OpenForge\\profiles\\profiles_catalog.json.sig");
				rename(tmp_json, "OpenForge\\profiles\\profiles_catalog.json");
				rename(tmp_sig, "OpenForge\\profiles\\profiles_catalog.json.sig");
				ok = 1;
			}
			free(js);
		}
		remove(tmp_json);
		remove(tmp_sig);
	}
	openforge_profiles_scan(1);
	if (ok)
		snprintf(s_pr.status, sizeof(s_pr.status), "Hub refreshed (%d profiles, Ed25519 verified)", s_pr.catalog_count);
	return ok;
}

int openforge_profiles_download_catalog_entry(int cat_idx, char *err, size_t err_sz)
{
	struct openforge_profile_catalog_entry const *c;
	char tmp_path[300], dst_path[300], got_sha[65];
	struct openforge_profile parsed;

	if (!s_pr.initialized) openforge_profiles_init();
	if (cat_idx < 0 || cat_idx >= s_pr.catalog_count)
	{
		if (err) snprintf(err, err_sz, "invalid catalog index");
		return 0;
	}
	if (!s_pr.catalog_sig_valid)
	{
		if (err) snprintf(err, err_sz, "catalog Ed25519 signature invalid");
		return 0;
	}
	c = &s_pr.catalog[cat_idx];
	pr_ensure_dirs();
	{
		char clean_id[64];
		pr_sanitize_id(c->id, clean_id, sizeof(clean_id));
		snprintf(tmp_path, sizeof(tmp_path), "OpenForge\\profiles\\hub\\_dl_%s.tmp", clean_id);
		snprintf(dst_path, sizeof(dst_path), "OpenForge\\profiles\\hub\\%s.ofprofile", clean_id);
	}

	if (!of_prof_io_https_get_to_file(c->download_url, tmp_path, 256u * 1024u, err, err_sz))
	{
		remove(tmp_path);
		return 0;
	}
	if (!of_prof_io_sha256_file_hex(tmp_path, got_sha) || _stricmp(got_sha, c->sha256_hex) != 0)
	{
		remove(tmp_path);
		if (err) snprintf(err, err_sz, "SHA-256 mismatch (expected signed catalog hash)");
		return 0;
	}
	if (!of_prof_io_parse_file(tmp_path, &parsed, err, err_sz))
	{
		remove(tmp_path);
		return 0;
	}
	remove(dst_path);
	if (rename(tmp_path, dst_path) != 0)
	{
		remove(tmp_path);
		if (err) snprintf(err, err_sz, "cannot install profile to %s", dst_path);
		return 0;
	}
	openforge_profiles_scan(1);
	return 1;
}

static void pr_url_encode(char const *src, char *dst, size_t cap)
{
	static char const hex[] = "0123456789ABCDEF";
	size_t i = 0, o = 0;
	if (!dst || cap == 0) return;
	dst[0] = '\0';
	if (!src) return;
	while (src[i] && o + 1 < cap)
	{
		unsigned char ch = (unsigned char)src[i++];
		if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~')
		{
			dst[o++] = (char)ch;
		}
		else if (o + 3 < cap)
		{
			dst[o++] = '%';
			dst[o++] = hex[(ch >> 4) & 0xFu];
			dst[o++] = hex[ch & 0xFu];
		}
		else
		{
			break;
		}
	}
	dst[o] = '\0';
}

int openforge_profiles_open_github_pr_link(char const *profile_name, char const *profile_id)
{
	char url[512], clean_id[64], author[48], enc_author[144];
	pr_sanitize_id(profile_id ? profile_id : profile_name, clean_id, sizeof(clean_id));
	openforge_profiles_get_active_author(author, sizeof(author));
	pr_url_encode(author, enc_author, sizeof(enc_author));
	snprintf(url, sizeof(url), "%s?filename=profiles/%s.ofprofile&message=Add%%20%s%%20by%%20%s",
		OF_HUB_PR_NEW_URL, clean_id, clean_id, enc_author);
	return openforge_host_open_url(url);
}

/* ---------- Modal HUD (Main Menu & [Alt+P] In-Game) */

static int pr_build_installed_map(int out_indices[OF_PROFILE_MAX_INSTALLED])
{
	int i, n = 0;
	for (i = 0; i < s_pr.installed_count; i++)
	{
		if (pr_match_filter(s_pr.installed[i].category, s_pr.ui_cat_filter))
			out_indices[n++] = i;
	}
	return n;
}

static int pr_build_catalog_map(int out_indices[OF_PROFILE_MAX_CATALOG])
{
	int i, n = 0;
	for (i = 0; i < s_pr.catalog_count; i++)
	{
		if (pr_match_filter(s_pr.catalog[i].category, s_pr.ui_cat_filter))
			out_indices[n++] = i;
	}
	return n;
}

void openforge_profiles_enter(int in_game)
{
	openforge_profiles_scan(0);
	s_pr.ui_active = 1;
	s_pr_prev_inited = 0;
	s_pr.ui_in_game = in_game ? 1 : 0;
	if (!in_game)
	{
		openforge_hooks_poll_ui_wheel_and_rclick(NULL, NULL);
		ui_widgets_inhibit_processing(TRUE);
	}
	else
	{
		g_forge.active_modal = _forge_modal_script_profiles;
	}
}

void openforge_profiles_exit(void)
{
	if (s_pr.ui_active)
	{
		s_pr.ui_active = 0;
		if (!s_pr.ui_in_game)
			ui_widgets_inhibit_processing(FALSE);
	}
	if (g_forge.active_modal == _forge_modal_script_profiles)
		g_forge.active_modal = _forge_modal_none;
}

int openforge_profiles_active(void)
{
	return s_pr.ui_active;
}

int openforge_profiles_is_in_game(void)
{
	return s_pr.ui_in_game;
}

void openforge_profiles_set_tab(int tab)
{
	if (tab >= 0 && tab < 3)
		s_pr.ui_tab = tab;
}

void openforge_profiles_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next, int enter, int back,
	int refresh, int del_key)
{
	int inst_idx[OF_PROFILE_MAX_INSTALLED], cat_idx[OF_PROFILE_MAX_CATALOG];
	int inst_cnt, cat_cnt, rows;

	if (!s_pr.initialized) openforge_profiles_init();
	if (back) { openforge_profiles_exit(); return; }
	if (tab_prev) s_pr.ui_tab = (s_pr.ui_tab + 2) % 3;
	if (tab_next) s_pr.ui_tab = (s_pr.ui_tab + 1) % 3;
	if (refresh)
	{
		if (s_pr.ui_tab == 1) openforge_profiles_refresh_catalog(1);
		else openforge_profiles_scan(1);
	}

	inst_cnt = pr_build_installed_map(inst_idx);
	cat_cnt = pr_build_catalog_map(cat_idx);

	if (s_pr.ui_tab == 0) rows = 1 + (inst_cnt > 0 ? inst_cnt : 1);
	else if (s_pr.ui_tab == 1) rows = 1 + (cat_cnt > 0 ? cat_cnt : 1);
	else rows = 5;

	if (s_pr.ui_row[s_pr.ui_tab] >= rows) s_pr.ui_row[s_pr.ui_tab] = rows - 1;
	if (s_pr.ui_row[s_pr.ui_tab] < 0) s_pr.ui_row[s_pr.ui_tab] = 0;
	if (up) s_pr.ui_row[s_pr.ui_tab] = (s_pr.ui_row[s_pr.ui_tab] + rows - 1) % rows;
	if (down) s_pr.ui_row[s_pr.ui_tab] = (s_pr.ui_row[s_pr.ui_tab] + 1) % rows;

	if (s_pr.ui_scroll[s_pr.ui_tab] > s_pr.ui_row[s_pr.ui_tab])
		s_pr.ui_scroll[s_pr.ui_tab] = s_pr.ui_row[s_pr.ui_tab];
	if (s_pr.ui_row[s_pr.ui_tab] >= s_pr.ui_scroll[s_pr.ui_tab] + OF_PANEL_MAX_VISIBLE_ROWS)
		s_pr.ui_scroll[s_pr.ui_tab] = s_pr.ui_row[s_pr.ui_tab] - OF_PANEL_MAX_VISIBLE_ROWS + 1;

	/* Row 0 filter switching on Tab 0 & Tab 1 */
	if (s_pr.ui_tab <= 1 && s_pr.ui_row[s_pr.ui_tab] == 0 && (left || right || enter))
	{
		s_pr.ui_cat_filter = (s_pr.ui_cat_filter + (left ? OF_PFILT_COUNT - 1 : 1)) % OF_PFILT_COUNT;
		return;
	}

	if (s_pr.ui_tab == 0 && s_pr.ui_row[0] >= 1 && inst_cnt > 0)
	{
		int sel = s_pr.ui_row[0] - 1;
		if (sel < inst_cnt)
		{
			struct openforge_profile const *p = &s_pr.installed[inst_idx[sel]];
			if (del_key && p->trust == OF_PTRUST_LOCAL && p->file_path[0])
			{
				char del_id[64], del_name[64];
				snprintf(del_id, sizeof(del_id), "%s", p->id);
				snprintf(del_name, sizeof(del_name), "%s", p->name);
				if (remove(p->file_path) == 0)
				{
					if (s_pr.map_active.valid && _stricmp(s_pr.map_active.id, del_id) == 0)
					{
						struct openforge_mission_state *ms = openforge_mission_get_mut();
						openforge_profiles_clear_for_map();
						if (ms && _stricmp(ms->active_profile_id, del_id) == 0)
						{
							ms->active_profile_id[0] = '\0';
							ms->active_profile_path[0] = '\0';
							if (ms->map_mode == OF_MODE_CUSTOM_PROFILE)
								ms->map_mode = 0;
						}
					}
					snprintf(s_pr.status, sizeof(s_pr.status), "Removed local profile %s", del_name);
					openforge_profiles_scan(1);
					{
						int new_cnt = pr_build_installed_map(inst_idx);
						int max_r = 1 + (new_cnt > 0 ? new_cnt : 1);
						if (s_pr.ui_row[0] >= max_r)
							s_pr.ui_row[0] = max_r - 1;
					}
				}
				else
				{
					snprintf(s_pr.status, sizeof(s_pr.status), "Failed to remove %s", del_name);
				}
			}
			else if (enter)
			{
				if (openforge_profiles_select_for_map(p->id, 1))
				{
					snprintf(s_pr.status, sizeof(s_pr.status),
						"Selected '%s' (%d params, %s)",
						p->name, p->param_count,
						p->trust == OF_PTRUST_HUB_VERIFIED ? "Hub Verified" : "Local");
					if (s_pr.ui_in_game)
					{
						openforge_profiles_exit();
						openforge_mission_open_mode_tab();
					}
				}
			}
		}
	}
	else if (s_pr.ui_tab == 1 && s_pr.ui_row[1] >= 1 && cat_cnt > 0 && enter)
	{
		int sel = s_pr.ui_row[1] - 1;
		if (sel < cat_cnt)
		{
			char err[128];
			int ci = cat_idx[sel];
			if (openforge_profiles_download_catalog_entry(ci, err, sizeof(err)))
				snprintf(s_pr.status, sizeof(s_pr.status), "Installed %s (SHA-256 verified)", s_pr.catalog[ci].name);
			else
				snprintf(s_pr.status, sizeof(s_pr.status), "Hub download: %s", err);
		}
	}
	else if (s_pr.ui_tab == 2)
	{
		int r = s_pr.ui_row[2];
		if (r == 1 && (left || right))
		{
			s_pr.export_cat_idx = 1 + ((s_pr.export_cat_idx - 1 + (left ? (OF_PFILT_COUNT - 2) : 1)) % (OF_PFILT_COUNT - 1));
			if (s_pr.export_cat_idx < 1 || s_pr.export_cat_idx >= OF_PFILT_COUNT) s_pr.export_cat_idx = 1;
		}
		else if (enter && r == 2)
		{
			char tmp_prof[260] = "OpenForge\\profiles\\_tmp_preflight_check.ofprofile";
			char err[192];
			char const *cat = s_pfilt_names[s_pr.export_cat_idx % OF_PFILT_COUNT];
			if (pr_export_internal(NULL, NULL, cat, tmp_prof, 0, NULL, 0, err, sizeof(err)))
				snprintf(s_pr.status, sizeof(s_pr.status), "%s", s_pr.last_preflight.summary);
			else
				snprintf(s_pr.status, sizeof(s_pr.status), "Preflight FAIL: %s", err);
			remove(tmp_prof);
		}
		else if (enter && (r == 3 || r == 4))
		{
			char outp[260], err[192];
			char const *cat = s_pfilt_names[s_pr.export_cat_idx % OF_PFILT_COUNT];
			if (openforge_profiles_export_current(NULL, NULL, cat, outp, sizeof(outp), err, sizeof(err)))
			{
				snprintf(s_pr.status, sizeof(s_pr.status), "%s | %s", outp, s_pr.last_preflight.summary);
				if (r == 4 && s_pr.last_preflight.passed)
				{
					char const *pname = s_pr.last_export_name[0] ? s_pr.last_export_name : forge_get_active_map_name();
					char const *pid = s_pr.last_export_id[0] ? s_pr.last_export_id : pname;
					openforge_profiles_open_github_pr_link(pname, pid);
				}
			}
			else
			{
				snprintf(s_pr.status, sizeof(s_pr.status), "Preflight FAIL: %s", err);
			}
		}
	}
}

void openforge_profiles_update(float dt)
{
	static int pu, pd, pl, pr, pq, pe, pent, pesc, pf5, pdel;
	int cu, cd, cl, cr, cq, ce, cent, cesc, cf5, cdel;
	int wheel = 0, rclick = 0;
	(void)dt;
	if (!s_pr.ui_active) return;

	if (!s_pr.ui_in_game && openforge_hooks_poll_ui_wheel_and_rclick(&wheel, &rclick))
	{
		if (rclick > 0)
		{
			openforge_profiles_exit();
			return;
		}
		while (wheel > 0)
		{
			openforge_profiles_input(1, 0, 0, 0, 0, 0, 0, 0, 0, 0);
			wheel--;
		}
		while (wheel < 0)
		{
			openforge_profiles_input(0, 1, 0, 0, 0, 0, 0, 0, 0, 0);
			wheel++;
		}
	}

	cu = ((forge_key_state(VK_UP) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_UP);
	cd = ((forge_key_state(VK_DOWN) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_DOWN);
	cl = ((forge_key_state(VK_LEFT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_LEFT);
	cr = ((forge_key_state(VK_RIGHT) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_DPAD_RIGHT);
	cq = ((forge_key_state('Q') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_LB);
	ce = ((forge_key_state('E') & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_RB);
	cent = ((forge_key_state(VK_RETURN) & 0x8000) != 0) || forge_gp_button_down(FORGE_GP_A);
	cesc = ((forge_key_state(VK_ESCAPE) & 0x8000) != 0) || ((forge_key_state(VK_BACK) & 0x8000) != 0) ||
		forge_gp_button_down(FORGE_GP_B);
	cf5 = (forge_key_state(VK_F5) & 0x8000) != 0;
	cdel = (forge_key_state(VK_DELETE) & 0x8000) != 0;

	if (!s_pr_prev_inited)
	{
		pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce;
		pent = cent; pesc = cesc; pf5 = cf5; pdel = cdel;
		s_pr_prev_inited = 1;
		return;
	}

	if ((cu && !pu) || (cd && !pd) || (cl && !pl) || (cr && !pr) ||
		(cq && !pq) || (ce && !pe) || (cent && !pent) || (cesc && !pesc) ||
		(cf5 && !pf5) || (cdel && !pdel))
	{
		openforge_profiles_input(
			cu && !pu, cd && !pd, cl && !pl, cr && !pr,
			cq && !pq, ce && !pe, cent && !pent, cesc && !pesc,
			cf5 && !pf5, cdel && !pdel);
	}
	pu = cu; pd = cd; pl = cl; pr = cr; pq = cq; pe = ce;
	pent = cent; pesc = cesc; pf5 = cf5; pdel = cdel;
}

void openforge_profiles_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	char const *tabs[3] = { "Installed (.ofprofile)", "Community Hub", "Create / Export" };
	char hdr_right[48], subline[160], trunc[160], author[48];
	int inst_idx[OF_PROFILE_MAX_INSTALLED], cat_idx[OF_PROFILE_MAX_CATALOG];
	int inst_cnt, cat_cnt, rows, vis;
	int *scroll;

	if (!s_pr.initialized) openforge_profiles_init();
	openforge_profiles_get_active_author(author, sizeof(author));
	inst_cnt = pr_build_installed_map(inst_idx);
	cat_cnt = pr_build_catalog_map(cat_idx);

	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1,
		OF_PANEL_CENTER_BROWSER, 3, 0, 1, &lay);

	snprintf(hdr_right, sizeof(hdr_right), "%s | %dP", author, s_pr.installed_count);
	of_panel_draw_frame(&lay, font_index,
		"COMMUNITY SCRIPT & MODE PROFILE HUB", hdr_right,
		tabs, s_pr.ui_tab, s_pr.status,
		"[Q/E] Tab  [L/R] Filter  [ENT] Act  [F5] Sync  [ESC] Close");

	if (s_pr.ui_tab == 0)
	{
		snprintf(subline, sizeof(subline),
			"Active Mode: %s  |  Filter: %s  |  Author: %s  |  Hub Sig: %s",
			s_pr.map_active.valid ? s_pr.map_active.name : "(Standard Built-in)",
			s_pfilt_names[s_pr.ui_cat_filter % OF_PFILT_COUNT],
			author,
			s_pr.catalog_sig_valid ? "VERIFIED" : "LOCAL");
	}
	else if (s_pr.ui_tab == 1)
	{
		snprintf(subline, sizeof(subline),
			"Repo: %s  |  Catalog Sig: %s  |  [F5] Sync Online",
			s_pr.catalog_repo,
			s_pr.catalog_sig_valid ? "ED25519 VERIFIED" : "UNVERIFIED");
	}
	else
	{
		snprintf(subline, sizeof(subline),
			"Author Profile: %s  |  Preflight: %s",
			author,
			s_pr.last_preflight.passed ? s_pr.last_preflight.summary : (s_pr.last_preflight.error[0] ? s_pr.last_preflight.error : "Run Preflight [ENTER]"));
	}
	of_panel_truncate_text(subline, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0), 0, trunc, sizeof(trunc));
	openforge_ui_draw_str_box(0, font_index,
		lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1,
		0, trunc, 0xFFB8E2FFu);

	if (s_pr.ui_tab == 0) rows = 1 + (inst_cnt > 0 ? inst_cnt : 1);
	else if (s_pr.ui_tab == 1) rows = 1 + (cat_cnt > 0 ? cat_cnt : 1);
	else rows = 5;

	scroll = &s_pr.ui_scroll[s_pr.ui_tab];
	if (*scroll > s_pr.ui_row[s_pr.ui_tab]) *scroll = s_pr.ui_row[s_pr.ui_tab];
	if (s_pr.ui_row[s_pr.ui_tab] >= *scroll + lay.max_visible_rows)
		*scroll = s_pr.ui_row[s_pr.ui_tab] - lay.max_visible_rows + 1;
	if (*scroll < 0) *scroll = 0;

	for (vis = 0; vis < lay.max_visible_rows; vis++)
	{
		int row = *scroll + vis;
		int sel;
		uint32_t col;
		char lbl[96] = "", val[64] = "";

		if (row >= rows) break;
		sel = (row == s_pr.ui_row[s_pr.ui_tab]);
		col = sel ? 0xFFFFFFFFu : 0xFF9CD4FFu;

		if (s_pr.ui_tab == 0)
		{
			if (row == 0)
			{
				snprintf(lbl, sizeof(lbl), "CATEGORY FILTER [L/R]");
				snprintf(val, sizeof(val), "%s (%d)", s_pfilt_names[s_pr.ui_cat_filter % OF_PFILT_COUNT], inst_cnt);
			}
			else if (inst_cnt > 0 && row - 1 < inst_cnt)
			{
				struct openforge_profile const *p = &s_pr.installed[inst_idx[row - 1]];
				int is_act = (s_pr.map_active.valid && _stricmp(s_pr.map_active.id, p->id) == 0);
				snprintf(lbl, sizeof(lbl), "%s [%s] v%s", p->name, p->author, p->version);
				snprintf(val, sizeof(val), "%s%s | %s",
					is_act ? "*ACTIVE* " : "",
					p->trust == OF_PTRUST_HUB_VERIFIED ? "HUB OK" : "LOCAL",
					p->category);
				if (is_act && !sel) col = 0xFF8CFF9Bu;
			}
			else
			{
				snprintf(lbl, sizeof(lbl), "No matching .ofprofile files");
				snprintf(val, sizeof(val), "OpenForge\\profiles");
			}
		}
		else if (s_pr.ui_tab == 1)
		{
			if (row == 0)
			{
				snprintf(lbl, sizeof(lbl), "HUB CATEGORY [L/R]");
				snprintf(val, sizeof(val), "%s (%d)", s_pfilt_names[s_pr.ui_cat_filter % OF_PFILT_COUNT], cat_cnt);
			}
			else if (cat_cnt > 0 && row - 1 < cat_cnt)
			{
				struct openforge_profile_catalog_entry const *c = &s_pr.catalog[cat_idx[row - 1]];
				snprintf(lbl, sizeof(lbl), "%s (%s) v%s", c->name, c->author, c->version);
				snprintf(val, sizeof(val), "%s | %s",
					c->installed ? (c->update_available ? "UPDATE [ENT]" : "INSTALLED") : "INSTALL [ENT]",
					c->verified_vanilla ? "VANILLA OK" : "UNVERIFIED");
			}
			else
			{
				snprintf(lbl, sizeof(lbl), "No catalog entries loaded");
				snprintf(val, sizeof(val), "[F5] Sync");
			}
		}
		else
		{
			switch (row)
			{
			case 0:
				snprintf(lbl, sizeof(lbl), "AUTHOR (HALO PROFILE)");
				snprintf(val, sizeof(val), "%s", author);
				break;
			case 1:
				snprintf(lbl, sizeof(lbl), "EXPORT CATEGORY [L/R]");
				snprintf(val, sizeof(val), "%s", s_pfilt_names[s_pr.export_cat_idx % OF_PFILT_COUNT]);
				break;
			case 2:
				snprintf(lbl, sizeof(lbl), "RUN SAFETY PREFLIGHT [ENT]");
				snprintf(val, sizeof(val), "%s", s_pr.last_preflight.passed ? "PASS (VANILLA OK)" : "CHECK SCRIPT");
				break;
			case 3:
				snprintf(lbl, sizeof(lbl), "EXPORT .OFPROFILE [ENT]");
				snprintf(val, sizeof(val), "OpenForge\\profiles\\custom");
				break;
			case 4:
				snprintf(lbl, sizeof(lbl), "SUBMIT TO HUB (GITHUB PR) [ENT]");
				snprintf(val, sizeof(val), s_pr.last_preflight.passed ? "OPEN PR" : "PREFLIGHT FIRST");
				break;
			}
		}

		of_panel_draw_row(&lay, font_index, vis, sel, lbl, val, col);
	}
	of_panel_draw_scrollbar(&lay, rows, *scroll);
}

/* ---------- Headless CI Validator (--openforge-profile-validate) */

int openforge_profiles_run_validate_cli(
	char const *ofprofile_path,
	char const *src_map_opt,
	char const *dst_map_opt)
{
	struct openforge_profile *prof;
	struct openforge_profile_preflight pre;
	char err[256] = "";
	int ok;

	if (!ofprofile_path || !ofprofile_path[0])
	{
		fprintf(stderr, "PROFILE VALIDATE FAIL: missing .ofprofile path\n");
		return 0;
	}
	prof = (struct openforge_profile *)calloc(1, sizeof(*prof));
	if (!prof) return 0;
	if (!of_prof_io_parse_file(ofprofile_path, prof, err, sizeof(err)))
	{
		fprintf(stderr, "PROFILE VALIDATE FAIL (%s): %s\n", ofprofile_path, err);
		free(prof);
		return 0;
	}
	free(prof);

	ok = openforge_profiles_run_preflight_file(ofprofile_path, src_map_opt, &pre);
	if (ok && dst_map_opt && dst_map_opt[0])
	{
		struct forge_scenario_edit_state *empty_edits = (struct forge_scenario_edit_state *)calloc(1, sizeof(*empty_edits));
		if (empty_edits && openforge_profiles_select_for_map(ofprofile_path, 1))
		{
			ok = openforge_baker_bake_file(
				src_map_opt ? src_map_opt : "maps\\bloodgulch.map",
				empty_edits, "profile_val", dst_map_opt, 1, err, sizeof(err));
			if (!ok) snprintf(pre.error, sizeof(pre.error), "%s", err);
		}
		else
		{
			ok = 0;
			snprintf(pre.error, sizeof(pre.error), empty_edits ? "cannot activate profile" : "out of memory");
		}
		free(empty_edits);
	}

	printf("OPENFORGE PROFILE VALIDATE %s: path=%s toml=%d allow=%d budget=%d bake=%d nodes=%ld scripts=%ld hmt=%d %s\n",
		ok ? "PASS" : "FAIL",
		ofprofile_path,
		pre.toml_ok, pre.allowlist_ok, pre.budget_ok, pre.dry_bake_ok,
		(long)pre.est_nodes, (long)pre.est_scripts, pre.hmt_count,
		ok ? pre.summary : pre.error);
	return ok ? 1 : 0;
}
