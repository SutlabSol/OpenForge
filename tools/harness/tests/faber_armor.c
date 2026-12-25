/*
FABER_ARMOR.C (test)

Tests ARMOR: parsing/serialization, Team vs. FFA color preservation,
non-humanoid biped guard, peer cosmetic lookup, and halostats.cc lobby_armor
JSON formatting using real functions extracted from port/linux/game/faber_armor.c
and port/windows/src/win32_openforge_faberlive.c.
*/

#include "harness.h"
#include <ctype.h>
#include <stdint.h>
#include <wchar.h>

#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#endif

#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define NUMBEROF(a) (sizeof(a) / sizeof((a)[0]))
#define csmemset memset
#define csmemcpy memcpy

enum
{
	MAXIMUM_NODES_PER_MODEL = 64,
	MAXIMUM_REGIONS_PER_OBJECT = 8,
	HALO_PORT_MAXIMUM_NETWORK_PLAYERS = 128,
	MODELS_GROUP_TAG = 'mode',
	BIPED_DEFINITION_TAG = 'bipd'
};

typedef struct { real red, green, blue; } real_rgb_color;
typedef struct { real scale; real_vector3d forward, left, up; real_point3d position; } real_matrix4x3;

static void matrix4x3_identity(real_matrix4x3 *out)
{
	memset(out, 0, sizeof(*out));
	out->scale = 1.0f;
	out->forward.i = 1.0f;
	out->left.j = 1.0f;
	out->up.k = 1.0f;
}

static void matrix4x3_transform_point(real_matrix4x3 const *m, real_point3d const *p, real_point3d *out)
{
	real x = p->x, y = p->y, z = p->z, s = m->scale;
	out->x = m->position.x + s * (m->forward.i * x + m->left.i * y + m->up.i * z);
	out->y = m->position.y + s * (m->forward.j * x + m->left.j * y + m->up.j * z);
	out->z = m->position.z + s * (m->forward.k * x + m->left.k * y + m->up.k * z);
}

static void matrix4x3_multiply(real_matrix4x3 const *a, real_matrix4x3 const *b, real_matrix4x3 *out)
{
	real_matrix4x3 r;
	r.scale = a->scale * b->scale;
	r.forward.i = a->forward.i * b->forward.i + a->left.i * b->forward.j + a->up.i * b->forward.k;
	r.forward.j = a->forward.j * b->forward.i + a->left.j * b->forward.j + a->up.j * b->forward.k;
	r.forward.k = a->forward.k * b->forward.i + a->left.k * b->forward.j + a->up.k * b->forward.k;
	r.left.i = a->forward.i * b->left.i + a->left.i * b->left.j + a->up.i * b->left.k;
	r.left.j = a->forward.j * b->left.i + a->left.j * b->left.j + a->up.j * b->left.k;
	r.left.k = a->forward.k * b->left.i + a->left.k * b->left.j + a->up.k * b->left.k;
	r.up.i = a->forward.i * b->up.i + a->left.i * b->up.j + a->up.i * b->up.k;
	r.up.j = a->forward.j * b->up.i + a->left.j * b->up.j + a->up.j * b->up.k;
	r.up.k = a->forward.k * b->up.i + a->left.k * b->up.j + a->up.k * b->up.k;
	matrix4x3_transform_point(a, &b->position, &r.position);
	*out = r;
}

static void matrix4x3_inverse(real_matrix4x3 const *m, real_matrix4x3 *out)
{
	real_matrix4x3 r;
	real inv_s = (m->scale > 0.0001f) ? (1.0f / m->scale) : 1.0f;
	r.scale = inv_s;
	r.forward.i = m->forward.i; r.forward.j = m->left.i; r.forward.k = m->up.i;
	r.left.i = m->forward.j;    r.left.j = m->left.j;    r.left.k = m->up.j;
	r.up.i = m->forward.k;      r.up.j = m->left.k;      r.up.k = m->up.k;
	r.position.x = -inv_s * (m->forward.i * m->position.x + m->forward.j * m->position.y + m->forward.k * m->position.z);
	r.position.y = -inv_s * (m->left.i * m->position.x + m->left.j * m->position.y + m->left.k * m->position.z);
	r.position.z = -inv_s * (m->up.i * m->position.x + m->up.j * m->position.y + m->up.k * m->position.z);
	*out = r;
}

struct tag_block { long count; void *address; long definition; };
struct model_node { char name[32]; short parent_node_index; real_point3d default_translation; real_matrix4x3 runtime_default_inverse_matrix; };
struct model_region { char name[32]; long unused[8]; struct tag_block permutations; };
struct model { long flags; struct tag_block nodes; struct tag_block regions; };
struct object_datum { struct { struct { long size; } node_matrices; long owner_player_index; } object; };
struct unit_datum { struct { long player_index; } unit; };
struct player_datum { wchar_t name[12]; long dead_unit_index; };
struct biped_definition { struct { struct { long index; } model; } object; };
struct network_player { wchar_t name[12]; };
struct network_game { struct network_player players[16]; };

static boolean s_test_has_teams = FALSE;
static unsigned char s_test_firefight = 0;
static long s_test_local_player = 0;
static long s_test_unit_player_idx = 0;
static boolean s_test_humanoid = TRUE;
static struct player_datum s_test_players[4];
static struct model_node s_test_cyborg_nodes[2] = {
	{ "bip01 pelvis", NONE, { 0, 0, 0 }, { 1.0f, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } } },
	{ "bip01 head",   0,    { 0, 0, 0 }, { 1.0f, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } } }
};
static struct model_region s_test_regions[2] = { { "arms", {0}, { 4, (void *)1, 0 } }, { "head", {0}, { 4, (void *)1, 0 } } };
static struct model s_test_cyborg_model = { 0, { 2, s_test_cyborg_nodes, 0 }, { 2, s_test_regions, 0 } };
static struct model s_test_monitor_model = { 0, { 0, NULL, 0 }, { 1, s_test_regions, 0 } };
static struct object_datum s_test_obj = { { { (long)sizeof(real_matrix4x3) * 2 }, NONE } };
static struct unit_datum s_test_unit = { { 0 } };
static long global_scenario_index = 1;
static void *player_data = NULL;

static long data_next_index(void *d, long idx)
{
	if (!d)
		return NONE;
	idx++;
	return (idx >= 0 && idx < 4) ? idx : NONE;
}

static boolean game_engine_has_teams(void) { return s_test_has_teams; }
static unsigned char faber_hook_firefight_active(void) { return s_test_firefight; }
static char const *faber_hook_data_dir(void) { return "OpenForge"; }
static boolean game_in_progress(void) { return FALSE; }
static boolean game_time_menu_scene(void) { return TRUE; }
static unsigned long system_milliseconds(void) { return 1000UL; }
static void platform_log(char const *format, ...) { (void)format; }
static long local_player_get_player_index(short n) { return (n == 0) ? s_test_local_player : NONE; }
static struct object_datum *object_try_and_get(long idx) { (void)idx; return &s_test_obj; }
static struct unit_datum *unit_try_and_get(long idx) { s_test_unit.unit.player_index = s_test_unit_player_idx; (void)idx; return &s_test_unit; }
static struct player_datum *player_try_and_get(long idx) { return (idx >= 0 && idx < 4) ? &s_test_players[idx] : NULL; }
static long tag_loaded(long grp, char const *path) { (void)grp; (void)path; return NONE; }
static void *tag_get(long grp, long idx) { (void)grp; return (idx == 99) ? &s_test_monitor_model : &s_test_cyborg_model; }
static boolean model_port_ready_for_render(long idx) { (void)idx; return TRUE; }
static short model_find_node(long model_idx, char const *name)
{
	(void)model_idx;
	if (!s_test_humanoid && strcmp(name, "bip01 head") == 0)
		return NONE;
	return 1;
}
static real_rgb_color player_profile_get_rgb_color(long color_idx)
{
	real_rgb_color c;
	c.red = (real)(color_idx + 1) * 0.05f;
	c.green = (real)(color_idx + 2) * 0.04f;
	c.blue = (real)(color_idx + 3) * 0.03f;
	return c;
}
static int faber_hook_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz)
{
	(void)map_path;
	if (out_path && out_sz > 0) out_path[0] = '\0';
	return 0;
}
static int faber_hook_extract_tag_from_donor_map(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name)
{
	(void)donor_map_path; (void)root_group; (void)root_tag_path; (void)user_custom_name;
	return 0;
}
static long faber_hook_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group)
{
	(void)group_tag; (void)tag_path;
	if (out_actual_group) *out_actual_group = group_tag;
	return NONE;
}
static unsigned long faber_hook_cosmetics_generation(void) { return 1UL; }
static int faber_hook_get_armor_line(char *out_buf, size_t cap) { if (out_buf && cap > 0) out_buf[0] = '\0'; return 0; }
static int faber_hook_set_local_armor(char const *armor_line) { (void)armor_line; return 1; }
static int faber_hook_request_lobby_armor(char const *csv_names) { (void)csv_names; return 0; }
static int faber_hook_drain_lobby_armor(char *out_buf, size_t cap) { if (out_buf && cap > 0) out_buf[0] = '\0'; return 0; }

#include "armor_hdr.inc"
#include "armor_under_test.inc"
#include "live_under_test.inc"

static void set_wstr(wchar_t *dst, char const *src)
{
	size_t i = 0;
	while (src[i] && i < 11)
	{
		dst[i] = (wchar_t)(unsigned char)src[i];
		i++;
	}
	dst[i] = 0;
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;

	if (strcmp(argv[1], "armor_roundtrip") == 0)
	{
		struct faber_armor_loadout lo;
		char buf[128];
		faber_armor_reset_profile_state();
		CHECK(!faber_armor_has_active_local_loadout(), "inactive before line");
		faber_armor_load_profile_line("ARMOR:1:2:4:99:16:9:3:1:2:0:0:0:0:0");
		CHECK(faber_armor_has_active_local_loadout(), "active after line");
		faber_armor_get_loadout(0, &lo);
		CHECK(lo.species == 1, "species");
		CHECK(lo.elite_preset == 2, "elite preset");
		CHECK(lo.primary_color == 17, "clamped primary color");
		CHECK(lo.secondary_color == 16, "secondary color");
		CHECK(lo.visor_color == 9, "visor color");
		CHECK(lo.region_perms[0] == 3 && lo.region_perms[2] == 2, "regions");
		faber_armor_append_profile_line(buf, 0, sizeof(buf));
		CHECK(strcmp(buf, "ARMOR:1:2:4:17:16:9:3:1:2:0:0:0:0:0\n") == 0, "got %s", buf);
		return 0;
	}

	if (strcmp(argv[1], "team_vs_ffa") == 0)
	{
		long model_idx = 10;
		byte const *reg_ptr = NULL;
		real_rgb_color base_colors[4] = { { 0.8f, 0.1f, 0.1f }, { 0.2f, 0.2f, 0.2f }, { 0.3f, 0.3f, 0.3f }, { 0, 0, 0 } };
		real_rgb_color const *colors_ptr = base_colors;
		real_matrix4x3 src_nodes[2];
		void const *node_ptr = src_nodes;
		byte reg_scratch[MAXIMUM_REGIONS_PER_OBJECT];
		real_rgb_color color_scratch[4];
		real_matrix4x3 node_scratch[MAXIMUM_NODES_PER_MODEL];
		real_rgb_color want_p5 = player_profile_get_rgb_color(5);
		real_rgb_color want_s16 = player_profile_get_rgb_color(16);
		real_rgb_color want_v9 = player_profile_get_rgb_color(9);

		memset(src_nodes, 0, sizeof(src_nodes));
		faber_armor_reset_profile_state();
		faber_armor_load_profile_line("ARMOR:0:0:1:5:16:9:1:2:0:0:0:0:0:0");
		s_test_humanoid = TRUE;
		s_test_local_player = 0;
		s_test_unit_player_idx = 0;

		/* Team game: preserve team red primary [0], apply custom secondary [1] & visor [2] */
		s_test_has_teams = TRUE;
		s_test_firefight = 0;
		colors_ptr = base_colors;
		faber_armor_render_override(1, &model_idx, &reg_ptr, &colors_ptr, &node_ptr, reg_scratch, color_scratch, node_scratch);
		CHECK(colors_ptr == color_scratch, "team uses scratch");
		CHECK(color_scratch[0].red == 0.8f && color_scratch[0].green == 0.1f, "team color preserved, got %.3f", color_scratch[0].red);
		CHECK(color_scratch[1].red == want_s16.red, "team secondary applied");
		CHECK(color_scratch[2].blue == want_v9.blue, "team visor applied");

		/* FFA game (or Firefight): custom primary [0] overrides team color */
		s_test_has_teams = FALSE;
		colors_ptr = base_colors;
		faber_armor_render_override(1, &model_idx, &reg_ptr, &colors_ptr, &node_ptr, reg_scratch, color_scratch, node_scratch);
		CHECK(color_scratch[0].red == want_p5.red && color_scratch[0].blue == want_p5.blue, "ffa primary applied");
		return 0;
	}

	if (strcmp(argv[1], "monitor_guard") == 0)
	{
		long model_idx = 99;
		byte const *reg_ptr = NULL;
		real_rgb_color base_colors[4] = { { 0.4f, 0.5f, 0.6f }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
		real_rgb_color const *colors_ptr = base_colors;
		real_matrix4x3 src_nodes[2];
		void const *node_ptr = src_nodes;
		byte reg_scratch[MAXIMUM_REGIONS_PER_OBJECT];
		real_rgb_color color_scratch[4];
		real_matrix4x3 node_scratch[MAXIMUM_NODES_PER_MODEL];

		memset(src_nodes, 0, sizeof(src_nodes));
		faber_armor_load_profile_line("ARMOR:1:2:0:5:16:9:1:1:1:0:0:0:0:0");
		s_test_humanoid = FALSE;
		faber_armor_render_override(1, &model_idx, &reg_ptr, &colors_ptr, &node_ptr, reg_scratch, color_scratch, node_scratch);
		CHECK(colors_ptr == base_colors && model_idx == 99, "monitor left untouched");
		return 0;
	}

	if (strcmp(argv[1], "peer_sync") == 0)
	{
		struct faber_armor_loadout peer_lo;
		long model_idx = 10;
		byte const *reg_ptr = NULL;
		real_rgb_color base_colors[4] = { { 0.1f, 0.1f, 0.1f }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
		real_rgb_color const *colors_ptr = base_colors;
		real_matrix4x3 src_nodes[2];
		void const *node_ptr = src_nodes;
		byte reg_scratch[MAXIMUM_REGIONS_PER_OBJECT];
		real_rgb_color color_scratch[4];
		real_matrix4x3 node_scratch[MAXIMUM_NODES_PER_MODEL];
		real_rgb_color want_p12 = player_profile_get_rgb_color(12);

		memset(src_nodes, 0, sizeof(src_nodes));
		faber_armor_reset_profile_state();
		memset(&peer_lo, 0, sizeof(peer_lo));
		peer_lo.species = _faber_species_spartan;
		peer_lo.primary_color = 12;
		peer_lo.secondary_color = 3;
		peer_lo.visor_color = 7;
		faber_armor_set_peer_cosmetics("ZealotPeer", &peer_lo);

		set_wstr(s_test_players[2].name, "zealotpeer");
		s_test_local_player = 0;
		s_test_unit_player_idx = 2;
		s_test_humanoid = TRUE;
		s_test_has_teams = FALSE;
		faber_armor_render_override(1, &model_idx, &reg_ptr, &colors_ptr, &node_ptr, reg_scratch, color_scratch, node_scratch);
		CHECK(colors_ptr == color_scratch, "peer matched case-insensitively");
		CHECK(color_scratch[0].red == want_p12.red, "peer color applied");
		return 0;
	}

	if (strcmp(argv[1], "lobby_json") == 0)
	{
		char out[1024];
		char const *json =
			"{\"ok\":true,\"lobby_cosmetics\":["
			"{\"gamertag\":\"Alpha\",\"armor_line\":\"ARMOR:1:2:0:5:16:9:1:1:1:0:0:0:0:0\"},"
			"{\"gamertag\":\"Bravo\",\"armor_loadout\":{\"species\":0,\"elite_preset\":0,\"spartan_preset\":3,"
			"\"primary_color\":13,\"secondary_color\":11,\"visor_color\":9,\"regions\":[3,0,0,0,1,0,0,0]}}"
			"]}";
		of_format_lobby_armor_from_json(json, out, sizeof(out));
		CHECK(strstr(out, "Alpha|ARMOR:1:2:0:5:16:9:1:1:1:0:0:0:0:0\n") != NULL, "missing Alpha: %s", out);
		CHECK(strstr(out, "Bravo|ARMOR:0:0:3:13:11:9:3:0:0:0:1:0:0:0\n") != NULL, "missing Bravo: %s", out);
		return 0;
	}

	if (strcmp(argv[1], "load_before_init_and_clamp") == 0)
	{
		struct faber_armor_loadout lo;
		char small_line[12];
		char small_json[16];
		size_t next_pos;

		s_armor_initialized = FALSE;
		faber_armor_reset_profile_state();
		faber_armor_load_profile_line("ARMOR:1:3:2:14:8:4:1:2:3:4:0:0:0:0");
		CHECK(s_armor_initialized, "load_profile_line marks s_armor_initialized");
		faber_armor_initialize();
		faber_armor_get_loadout(0, &lo);
		CHECK(lo.species == 1 && lo.elite_preset == 3 && lo.primary_color == 14,
			"load_profile_line survives later faber_armor_initialize");

		memset(small_line, 0, sizeof(small_line));
		next_pos = faber_armor_append_profile_line(small_line, 2, sizeof(small_line));
		CHECK(next_pos == sizeof(small_line) - 1, "clamped line len=%lu", (unsigned long)next_pos);

		memset(small_json, 0, sizeof(small_json));
		next_pos = faber_armor_append_json(&lo, small_json, 3, sizeof(small_json));
		CHECK(next_pos == sizeof(small_json) - 1, "clamped json len=%lu", (unsigned long)next_pos);
		return 0;
	}

	if (strcmp(argv[1], "death_cam_corpse") == 0)
	{
		struct faber_armor_loadout lo;
		struct faber_armor_loadout peer_lo;
		int k;

		for (k = 0; k < 4; k++)
			s_test_players[k].dead_unit_index = NONE;
		faber_armor_reset_profile_state();
		faber_armor_load_profile_line("ARMOR:1:2:0:11:16:9:1:1:1:0:0:0:0:0");
		memset(&peer_lo, 0, sizeof(peer_lo));
		peer_lo.species = _faber_species_spartan;
		peer_lo.primary_color = 14;
		set_wstr(s_test_players[2].name, "CorpsePeer");
		faber_armor_set_peer_cosmetics("CorpsePeer", &peer_lo);

		s_test_local_player = 0;
		s_test_unit_player_idx = NONE;

		/* 1. Fallback via owner_player_index */
		s_test_obj.object.owner_player_index = 0;
		player_data = NULL;
		memset(&lo, 0, sizeof(lo));
		CHECK(resolve_unit_loadout(42, &lo), "owner_player_index fallback");
		CHECK(lo.species == _faber_species_elite && lo.primary_color == 11, "local owner loadout");

		/* 2. Fallback via local player dead_unit_index */
		s_test_obj.object.owner_player_index = NONE;
		s_test_players[0].dead_unit_index = 42;
		memset(&lo, 0, sizeof(lo));
		CHECK(resolve_unit_loadout(42, &lo), "local dead_unit_index fallback");
		CHECK(lo.species == _faber_species_elite && lo.primary_color == 11, "local dead_unit loadout");

		/* 3. Fallback via player_data scan for peer dead_unit_index */
		s_test_players[0].dead_unit_index = NONE;
		s_test_players[2].dead_unit_index = 77;
		player_data = (void *)1;
		memset(&lo, 0, sizeof(lo));
		CHECK(resolve_unit_loadout(77, &lo), "peer dead_unit_index fallback");
		CHECK(lo.species == _faber_species_spartan && lo.primary_color == 14, "peer dead_unit loadout");

		/* 4. Unmatched corpse returns FALSE */
		CHECK(!resolve_unit_loadout(999, &lo), "unmatched corpse returns FALSE");
		return 0;
	}

	return 2;
}
