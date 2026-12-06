/*
 * OPENFORGE_PROFILES.H
 *
 * Community Script & Game-Mode Profile Hub (.ofprofile):
 * - Declarative TOML manifest + typed parameters + 'hmt ' HUD strings + HaloScript template
 * - Active Halo Player Profile auto-authoring (player_ui_get_active_player_profile)
 * - Ed25519 catalog verification & SHA-256 profile verification
 * - Local Vanilla OpenCE Safety Preflight & One-Click Export / GitHub PR link
 */

#ifndef OPENFORGE_PROFILES_H
#define OPENFORGE_PROFILES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_PROFILE_MAX_INSTALLED 64
#define OF_PROFILE_MAX_CATALOG   64
#define OF_PROFILE_MAX_PARAMS    16
#define OF_PROFILE_MAX_ENUM_OPTS 8
#define OF_PROFILE_MAX_HMT       48
#define OF_PROFILE_MAX_STARTER   16
#define OF_PROFILE_MAX_TAG_HINTS 16
#define OF_PROFILE_SCRIPT_CAP    32768

enum of_profile_param_type
{
	OF_PPARAM_INT = 0,
	OF_PPARAM_FLOAT = 1,
	OF_PPARAM_BOOL = 2,
	OF_PPARAM_ENUM = 3
};

enum of_profile_trust
{
	OF_PTRUST_BUILTIN = 0,
	OF_PTRUST_HUB_VERIFIED = 1,
	OF_PTRUST_LOCAL = 2
};

struct of_profile_param
{
	char key[32];
	char label[48];
	int type;
	int int_def;
	int int_min;
	int int_max;
	int int_step;
	float float_def;
	float float_min;
	float float_max;
	float float_step;
	int bool_def;
	int enum_count;
	char enum_opts[OF_PROFILE_MAX_ENUM_OPTS][32];
	int enum_def;

	/* Mutable per-map active values */
	int cur_int;
	float cur_float;
	int cur_bool;
	int cur_enum;
};

struct of_profile_hmt_msg
{
	char key[32];
	char text[128];
};

struct of_profile_starter_item
{
	char kind[24];
	char name[32];
	float offset[3];
	float extents[3];
	int param_int;
	char tag_path[128];
};

struct of_profile_tag_hint
{
	char group[8];
	char path[160];
	int required;
};

struct openforge_profile
{
	int valid;
	int schema_version;
	int trust;
	char id[64];
	char name[64];
	char author[48];
	char version[24];
	char category[24];
	char min_openforge_version[24];
	int vanilla_opence_safe;
	char description[192];
	char file_path[260];
	char sha256_hex[65];

	int param_count;
	struct of_profile_param params[OF_PROFILE_MAX_PARAMS];

	int hmt_count;
	struct of_profile_hmt_msg hmt_msgs[OF_PROFILE_MAX_HMT];

	int starter_count;
	struct of_profile_starter_item starters[OF_PROFILE_MAX_STARTER];

	int hint_count;
	struct of_profile_tag_hint hints[OF_PROFILE_MAX_TAG_HINTS];

	char script_source[OF_PROFILE_SCRIPT_CAP];
};

struct openforge_profile_catalog_entry
{
	char id[64];
	char name[64];
	char author[48];
	char version[24];
	char category[24];
	char description[192];
	char sha256_hex[65];
	char download_url[320];
	char file_rel[128];
	int verified_vanilla;
	int installed;
	int update_available;
};

struct openforge_profile_preflight
{
	int passed;
	int toml_ok;
	int allowlist_ok;
	int budget_ok;
	int dry_bake_ok;
	int32_t est_nodes;
	int32_t est_scripts;
	int32_t est_globals;
	int hmt_count;
	int tags_ok;
	int tags_total;
	char summary[192];
	char error[256];
};

/* Platform-layer TOML + Crypto + HTTPS helpers (openforge_profiles_io.c) */
int of_prof_io_parse_file(char const *path, struct openforge_profile *out_prof, char *err, size_t err_sz);
int of_prof_io_parse_buf(char const *data, size_t len, struct openforge_profile *out_prof, char *err, size_t err_sz);
void of_prof_io_sha256_hex(void const *data, size_t len, char out_hex[65]);
int of_prof_io_sha256_file_hex(char const *path, char out_hex[65]);
int of_prof_io_ed25519_verify(uint8_t const sig[64], uint8_t const pubkey[32], void const *msg, size_t len);
int of_prof_io_parse_catalog_json(
	char const *json_str,
	struct openforge_profile_catalog_entry *out_entries,
	int max_entries,
	int *out_count,
	char *out_repo,
	size_t repo_sz);
int of_prof_io_https_get_to_file(
	char const *url,
	char const *dst_path,
	uint64_t max_bytes,
	char *err,
	size_t err_sz);

/* Lifecycle & Registry */
void openforge_profiles_init(void);
void openforge_profiles_scan(int force);
int openforge_profiles_count(void);
struct openforge_profile const *openforge_profiles_get(int idx);
struct openforge_profile const *openforge_profiles_find_by_id(char const *id);
int openforge_profiles_catalog_count(void);
struct openforge_profile_catalog_entry const *openforge_profiles_catalog_get(int idx);
int openforge_profiles_catalog_sig_valid(void);
void openforge_profiles_get_active_author(char *out, size_t out_cap);

/* Active Map Profile Binding */
int openforge_profiles_select_for_map(char const *id_or_path, int reset_params);
struct openforge_profile *openforge_profiles_active_for_map_mut(void);
struct openforge_profile const *openforge_profiles_active_for_map(void);
void openforge_profiles_clear_for_map(void);
void openforge_profiles_step_param(int param_idx, int dir);
int openforge_profiles_set_param_str(char const *key, char const *val);
int openforge_profiles_apply_starter_kit(void);
size_t openforge_profiles_expand_script(
	struct openforge_profile const *p,
	char *out_buf,
	size_t out_cap,
	char *err,
	size_t err_sz);
void openforge_profiles_expand_hmt_text(
	struct openforge_profile const *p,
	char const *raw,
	char *out,
	size_t out_cap);
void openforge_profiles_check_tag_hints(
	struct openforge_profile const *p,
	int *out_ok,
	int *out_total);

/* Preflight, Export & Community Hub */
int openforge_profiles_run_preflight_file(
	char const *path,
	char const *base_map_opt,
	struct openforge_profile_preflight *out);
int openforge_profiles_export_current(
	char const *name,
	char const *id,
	char const *category,
	char *out_path,
	size_t out_path_sz,
	char *err,
	size_t err_sz);
int openforge_profiles_refresh_catalog(int allow_network);
int openforge_profiles_download_catalog_entry(int cat_idx, char *err, size_t err_sz);
int openforge_profiles_open_github_pr_link(char const *profile_name, char const *profile_id);

/* Modal HUD (Main Menu & In-Game) */
void openforge_profiles_enter(int in_game);
void openforge_profiles_exit(void);
int openforge_profiles_active(void);
int openforge_profiles_is_in_game(void);
void openforge_profiles_set_tab(int tab);
void openforge_profiles_update(float dt);
void openforge_profiles_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next, int enter, int back,
	int refresh, int del_key);
void openforge_profiles_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

/* Headless CI Validator (--openforge-profile-validate) */
int openforge_profiles_run_validate_cli(
	char const *ofprofile_path,
	char const *src_map_opt,
	char const *dst_map_opt);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_PROFILES_H */
