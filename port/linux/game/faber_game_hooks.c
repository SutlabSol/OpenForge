/*
 * FABER_GAME_HOOKS.C
 *
 * Host callback registration and fail-safe defaults for shared
 * port/linux/game/faber_*.c modules.
 */

#include <string.h>

#include "faber_game_hooks.h"

static struct faber_game_hooks s_faber_hooks;
static int s_faber_hooks_registered = 0;

int faber_game_hooks_register(struct faber_game_hooks const *hooks)
{
	if (!hooks || hooks->abi_version != FABER_GAME_HOOKS_VERSION)
		return 0;

	memcpy(&s_faber_hooks, hooks, sizeof(s_faber_hooks));
	s_faber_hooks_registered = 1;
	return 1;
}

void faber_game_hooks_reset(void)
{
	memset(&s_faber_hooks, 0, sizeof(s_faber_hooks));
	s_faber_hooks_registered = 0;
}

char const *faber_hook_game_id(void)
{
	if (s_faber_hooks_registered && s_faber_hooks.game_id && s_faber_hooks.game_id[0])
		return s_faber_hooks.game_id;
	return "opence";
}

char const *faber_hook_data_dir(void)
{
	if (s_faber_hooks_registered && s_faber_hooks.data_dir && s_faber_hooks.data_dir[0])
		return s_faber_hooks.data_dir;
	return ".";
}

int faber_hook_monitor_mode_active(void)
{
	if (s_faber_hooks_registered && s_faber_hooks.monitor_mode_active)
		return s_faber_hooks.monitor_mode_active();
	return 0;
}

unsigned long faber_hook_cosmetics_generation(void)
{
	if (s_faber_hooks_registered && s_faber_hooks.cosmetics_generation)
		return s_faber_hooks.cosmetics_generation();
	return 0UL;
}

int faber_hook_get_profile(struct faber_game_profile *out)
{
	if (out)
		memset(out, 0, sizeof(*out));
	if (s_faber_hooks_registered && s_faber_hooks.get_profile && out)
		return s_faber_hooks.get_profile(out);
	return 0;
}

int faber_hook_get_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz)
{
	if (out_id && id_sz > 0)
		out_id[0] = '\0';
	if (out_key && key_sz > 0)
		out_key[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.get_identity)
		return s_faber_hooks.get_identity(out_id, id_sz, out_key, key_sz);
	return 0;
}

int faber_hook_build_signed_headers(
	char const *method,
	char const *path,
	char const *body,
	char *out_headers,
	size_t headers_sz)
{
	if (out_headers && headers_sz > 0)
		out_headers[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.build_signed_headers)
		return s_faber_hooks.build_signed_headers(method, path, body, out_headers, headers_sz);
	return 0;
}

int faber_hook_get_cached_cosmetic_paths(
	int nameplate,
	char *out_np, size_t np_cap,
	char *out_fg, size_t fg_cap,
	char *out_bg, size_t bg_cap)
{
	if (out_np && np_cap > 0)
		out_np[0] = '\0';
	if (out_fg && fg_cap > 0)
		out_fg[0] = '\0';
	if (out_bg && bg_cap > 0)
		out_bg[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.get_cached_cosmetic_paths)
	{
		return s_faber_hooks.get_cached_cosmetic_paths(
			nameplate, out_np, np_cap, out_fg, fg_cap, out_bg, bg_cap);
	}
	return 0;
}

void faber_hook_request_cosmetics_sync(int nameplate)
{
	if (s_faber_hooks_registered && s_faber_hooks.request_cosmetics_sync)
		s_faber_hooks.request_cosmetics_sync(nameplate);
}

int faber_hook_get_armor_line(char *out_buf, size_t cap)
{
	if (out_buf && cap > 0)
		out_buf[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.get_armor_line)
		return s_faber_hooks.get_armor_line(out_buf, cap);
	return 0;
}

int faber_hook_set_local_armor(char const *armor_line)
{
	if (s_faber_hooks_registered && s_faber_hooks.set_local_armor)
		return s_faber_hooks.set_local_armor(armor_line);
	return 0;
}

int faber_hook_request_lobby_armor(char const *csv_names)
{
	if (s_faber_hooks_registered && s_faber_hooks.request_lobby_armor)
		return s_faber_hooks.request_lobby_armor(csv_names);
	return 0;
}

int faber_hook_drain_lobby_armor(char *out_buf, size_t cap)
{
	if (out_buf && cap > 0)
		out_buf[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.drain_lobby_armor)
		return s_faber_hooks.drain_lobby_armor(out_buf, cap);
	return 0;
}

unsigned char *faber_hook_decode_png_file(char const *path, unsigned long *out_w, unsigned long *out_h)
{
	if (out_w)
		*out_w = 0UL;
	if (out_h)
		*out_h = 0UL;
	if (s_faber_hooks_registered && s_faber_hooks.decode_png_file)
		return s_faber_hooks.decode_png_file(path, out_w, out_h);
	return NULL;
}

unsigned char *faber_hook_compose_emblem_64(
	char const *fg_atlas_path,
	char const *bg_atlas_path,
	int fg,
	int bg,
	int secondary_layer,
	int c1,
	int c2,
	int c3,
	int *out_atlas_too_small)
{
	if (out_atlas_too_small)
		*out_atlas_too_small = 0;
	if (s_faber_hooks_registered && s_faber_hooks.compose_emblem_64)
	{
		return s_faber_hooks.compose_emblem_64(
			fg_atlas_path, bg_atlas_path, fg, bg, secondary_layer, c1, c2, c3, out_atlas_too_small);
	}
	return NULL;
}

void faber_hook_free_image(void *ptr)
{
	if (s_faber_hooks_registered && s_faber_hooks.free_image)
		s_faber_hooks.free_image(ptr);
}

unsigned char faber_hook_firefight_active(void)
{
	if (s_faber_hooks_registered && s_faber_hooks.firefight_active)
		return s_faber_hooks.firefight_active();
	return 0;
}

int faber_hook_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz)
{
	if (out_path && out_sz > 0)
		out_path[0] = '\0';
	if (s_faber_hooks_registered && s_faber_hooks.get_readable_donor_map_path)
		return s_faber_hooks.get_readable_donor_map_path(map_path, out_path, out_sz);
	return 0;
}

int faber_hook_extract_tag_from_donor_map(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name)
{
	if (s_faber_hooks_registered && s_faber_hooks.extract_tag_from_donor_map)
		return s_faber_hooks.extract_tag_from_donor_map(donor_map_path, root_group, root_tag_path, user_custom_name);
	return 0;
}

long faber_hook_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group)
{
	if (out_actual_group)
		*out_actual_group = group_tag;
	if (s_faber_hooks_registered && s_faber_hooks.resolve_engine_tag)
		return s_faber_hooks.resolve_engine_tag(group_tag, tag_path, out_actual_group);
	return -1L;
}
