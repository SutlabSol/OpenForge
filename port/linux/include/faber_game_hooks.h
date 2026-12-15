/*
 * FABER_GAME_HOOKS.H
 *
 * Narrow fork-agnostic callback table decoupling shared FaberOnline / armor /
 * social modules (port/linux/game/faber_*.c) from host-specific Forge or
 * OpenCE implementations. Safe default fallbacks apply when unregistered.
 */

#ifndef FABER_GAME_HOOKS_H
#define FABER_GAME_HOOKS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FABER_GAME_HOOKS_VERSION 1U

struct faber_game_profile
{
	int signed_in;
	int hub_managed;
	int ready;
	int nameplate;
	int nameplate_corner; /* 0=top_right, 1=top_left, 2=bottom_left, 3=bottom_right */
	int fg;
	int bg;
	int secondary_layer;
	int primary_color;
	int secondary_color;
	int background_color;
	char gamertag[32];
	char clan_tag[16];
	char country[16];
};

struct faber_game_hooks
{
	unsigned int abi_version;
	char const *game_id;
	char const *data_dir;

	int (*monitor_mode_active)(void);
	unsigned long (*cosmetics_generation)(void);
	int (*get_profile)(struct faber_game_profile *out);
	int (*get_identity)(char *out_id, size_t id_sz, char *out_key, size_t key_sz);
	int (*build_signed_headers)(
		char const *method,
		char const *path,
		char const *body,
		char *out_headers,
		size_t headers_sz);
	int (*get_cached_cosmetic_paths)(
		int nameplate,
		char *out_np, size_t np_cap,
		char *out_fg, size_t fg_cap,
		char *out_bg, size_t bg_cap);
	void (*request_cosmetics_sync)(int nameplate);
	int (*get_armor_line)(char *out_buf, size_t cap);
	int (*set_local_armor)(char const *armor_line);
	int (*request_lobby_armor)(char const *csv_names);
	int (*drain_lobby_armor)(char *out_buf, size_t cap);
	unsigned char *(*decode_png_file)(char const *path, unsigned long *out_w, unsigned long *out_h);
	unsigned char *(*compose_emblem_64)(
		char const *fg_atlas_path,
		char const *bg_atlas_path,
		int fg,
		int bg,
		int secondary_layer,
		int c1,
		int c2,
		int c3,
		int *out_atlas_too_small);
	void (*free_image)(void *ptr);
	unsigned char (*firefight_active)(void);
	int (*get_readable_donor_map_path)(char const *map_path, char *out_path, size_t out_sz);
	int (*extract_tag_from_donor_map)(
		char const *donor_map_path,
		uint32_t root_group,
		char const *root_tag_path,
		char const *user_custom_name);
	long (*resolve_engine_tag)(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group);
};

int faber_game_hooks_register(struct faber_game_hooks const *hooks);
void faber_game_hooks_reset(void);

char const *faber_hook_game_id(void);
char const *faber_hook_data_dir(void);
int faber_hook_monitor_mode_active(void);
unsigned long faber_hook_cosmetics_generation(void);
int faber_hook_get_profile(struct faber_game_profile *out);
int faber_hook_get_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz);
int faber_hook_build_signed_headers(
	char const *method,
	char const *path,
	char const *body,
	char *out_headers,
	size_t headers_sz);
int faber_hook_get_cached_cosmetic_paths(
	int nameplate,
	char *out_np, size_t np_cap,
	char *out_fg, size_t fg_cap,
	char *out_bg, size_t bg_cap);
void faber_hook_request_cosmetics_sync(int nameplate);
int faber_hook_get_armor_line(char *out_buf, size_t cap);
int faber_hook_set_local_armor(char const *armor_line);
int faber_hook_request_lobby_armor(char const *csv_names);
int faber_hook_drain_lobby_armor(char *out_buf, size_t cap);
unsigned char *faber_hook_decode_png_file(char const *path, unsigned long *out_w, unsigned long *out_h);
unsigned char *faber_hook_compose_emblem_64(
	char const *fg_atlas_path,
	char const *bg_atlas_path,
	int fg,
	int bg,
	int secondary_layer,
	int c1,
	int c2,
	int c3,
	int *out_atlas_too_small);
void faber_hook_free_image(void *ptr);
unsigned char faber_hook_firefight_active(void);
int faber_hook_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz);
int faber_hook_extract_tag_from_donor_map(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name);
long faber_hook_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group);

#ifdef __cplusplus
}
#endif

#endif /* FABER_GAME_HOOKS_H */
