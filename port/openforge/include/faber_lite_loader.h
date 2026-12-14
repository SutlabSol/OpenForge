/*
 * FABER_LITE_LOADER.H
 *
 * Frozen v1 C ABI & lightweight header/shim for standalone branch-offs
 * (FaberCE, OpenForge, future forks). Owned by FaberOnline.
 *
 * When HALO_FABERLIVE_OVERLAY=1 (launched from FaberOnline.exe), Lite UI stays
 * dormant and guide/overlay actions signal the FaberOnline host window instead.
 */

#ifndef FABER_LITE_LOADER_H
#define FABER_LITE_LOADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FABER_LITE_ABI_VERSION 1U

struct fl_host_callbacks
{
	void (*on_toast)(const char *msg);
	void (*on_cosmetics_updated)(void);
};

struct fl_profile_view
{
	int signed_in;
	int offline;
	char player_id[24];
	char username[40];
	char gamertag[40];
	char active_code[12];
	int fg;
	int bg;
	int secondary_layer;
	int primary_color;
	int secondary_color;
	int background_color;
	int nameplate;
	int country_idx;
	char clan_tag[8];
};

struct fl_api_v1
{
	unsigned int abi_version;
	const char *runtime_version;
	int (*init)(const struct fl_host_callbacks *cb, const char *game_id, const char *app_ver);
	void (*shutdown)(void);
	int (*is_signed_in)(void);
	int (*open_guide)(int tab_index);
	int (*open_auth)(int mode); /* 0=sign_in, 1=register, 2=device_code */
	int (*get_profile)(struct fl_profile_view *out_view);
	int (*get_cosmetic_png)(int np_id, char *out_path, size_t cap);
	int (*get_emblem_atlases)(char *out_fg_path, size_t fg_cap, char *out_bg_path, size_t bg_cap);
	int (*submit_stats)(const char *json_body);
	int (*generate_device_code)(char *out_code, size_t cap, char *out_err, size_t err_cap);
	void (*poll)(void);
};

typedef const struct fl_api_v1 * (__cdecl *fl_query_api_fn)(unsigned int abi_version);
typedef int (__cdecl *fl_get_extra_cosmetic_fn)(const char *key, char *out_val, size_t cap);
typedef int (__cdecl *fl_fetch_lobby_armor_fn)(const char *gamertags_csv, char *out_buf, size_t cap);
typedef int (__cdecl *fl_set_local_armor_fn)(const char *armor_line);

int fl_loader_init(const struct fl_host_callbacks *cb, const char *game_id, const char *app_ver);
void fl_loader_shutdown(void);
int fl_loader_is_hub_managed(void);
int fl_loader_is_ready(void);
int fl_loader_is_signed_in(void);
int fl_loader_open_guide(int tab_index);
int fl_loader_open_auth(int mode);
int fl_loader_get_profile(struct fl_profile_view *out_view);
int fl_loader_get_cosmetic_png(int np_id, char *out_path, size_t cap);
int fl_loader_get_emblem_atlases(char *out_fg_path, size_t fg_cap, char *out_bg_path, size_t bg_cap);
int fl_loader_submit_stats(const char *json_body);
int fl_loader_generate_device_code(char *out_code, size_t cap, char *out_err, size_t err_cap);
int fl_loader_get_extra_cosmetic(const char *key, char *out_val, size_t cap);
int fl_loader_fetch_lobby_armor(const char *gamertags_csv, char *out_buf, size_t cap);
int fl_loader_set_local_armor(const char *armor_line);
void fl_loader_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* FABER_LITE_LOADER_H */
