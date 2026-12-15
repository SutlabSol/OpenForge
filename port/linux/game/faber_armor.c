/*
 * FABER_ARMOR.C
 *
 * Modular Armor Hall + 2-Color Customization + Automatic First-Load Xbox
 * Sangheili Elite extraction (Minor, Major, Commander/Zealot, SpecOps, Custom)
 * with 100% vanilla OpenCE cross-play compatibility.
 */

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#endif

#include "cseries/cseries.h"
#include "math/real_math.h"
#include "game/players.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "memory/data.h"
#include "objects/objects.h"
#include "saved games/player_profile.h"
#include "scenario/scenario.h"
#include "tag_files/tag_groups.h"
#include "units/biped_definitions.h"
#include "units/units.h"
#include "networking/network_game_globals.h"
#include "networking/network_game_manager.h"
#include "networking/network_server_manager_internal.h"
#include "networking/network_client_manager.h"

#include "faber_armor.h"

extern unsigned long system_milliseconds(void);
extern void platform_log(char const *format, ...);

#ifdef OPENFORGE_BUILD
extern unsigned char firefight_active(void);
extern int forge_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz);
extern int forge_extract_tag_from_donor_map_to_ocetags(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name);
extern long forge_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group);
#else
static unsigned char firefight_active(void) { return 0; }
static int forge_get_readable_donor_map_path(char const *map_path, char *out_path, size_t out_sz)
{
	(void)map_path;
	if (out_path && out_sz > 0) out_path[0] = '\0';
	return 0;
}
static int forge_extract_tag_from_donor_map_to_ocetags(
	char const *donor_map_path,
	uint32_t root_group,
	char const *root_tag_path,
	char const *user_custom_name)
{
	(void)donor_map_path;
	(void)root_group;
	(void)root_tag_path;
	(void)user_custom_name;
	return 0;
}
static long forge_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group)
{
	(void)group_tag;
	(void)tag_path;
	if (out_actual_group) *out_actual_group = group_tag;
	return NONE;
}
#endif

#if defined(OPENFORGE_BUILD) && defined(_WIN32)
extern unsigned long openforge_faberlive_cosmetics_generation(void);
extern int openforge_faberlive_get_armor_line(char *out_buf, size_t cap);
extern int openforge_faberlive_set_local_armor(char const *armor_line);
extern int openforge_faberlive_request_lobby_armor(char const *csv_names);
extern int openforge_faberlive_drain_lobby_armor(char *out_buf, size_t cap);
#else
static unsigned long openforge_faberlive_cosmetics_generation(void) { return 0; }
static int openforge_faberlive_get_armor_line(char *out_buf, size_t cap)
{
	if (out_buf && cap > 0) out_buf[0] = '\0';
	return 0;
}
static int openforge_faberlive_set_local_armor(char const *armor_line)
{
	(void)armor_line;
	return 0;
}
static int openforge_faberlive_request_lobby_armor(char const *csv_names)
{
	(void)csv_names;
	return 0;
}
static int openforge_faberlive_drain_lobby_armor(char *out_buf, size_t cap)
{
	if (out_buf && cap > 0) out_buf[0] = '\0';
	return 0;
}
#endif

/* ---------- constants */

#define FABER_ELITE_EXTRACTED_FLAG "OpenForge/cosmetics/elites/extracted_v1.flag"
#define FABER_ELITE_TAG_PATH "characters\\elite\\elite"
#define FABER_ELITE_SPECOPS_TAG_PATH "characters\\elite\\elite special"
#define MAX_PEER_COSMETICS 32

struct faber_peer_cosmetic_entry
{
	boolean valid;
	char key_upper[32];
	char key_norm_upper[32];
	struct faber_armor_loadout loadout;
};

static struct faber_armor_loadout s_profile_loadout;
static boolean s_local_armor_active = FALSE;
static boolean s_armor_initialized = FALSE;
static boolean s_xbox_elites_extracted = FALSE;
static boolean s_xbox_extract_attempted = FALSE;
static char s_xbox_status[96] = "Not yet checked";

static struct faber_peer_cosmetic_entry s_peers[MAX_PEER_COSMETICS];
static short s_peer_next = 0;

/* Per-map cached Elite model resolution & bone-index remapping */
static long s_cached_map_scenario = NONE;
static long s_cached_elite_model = NONE;
static long s_cached_specops_model = NONE;
static boolean s_elite_resolve_attempted[2] = { FALSE, FALSE };
static boolean s_elite_bad_logged[2] = { FALSE, FALSE };
static short s_elite_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];
static short s_specops_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];
static boolean s_bone_map_built[2] = { FALSE, FALSE };

/* Sync tracking (main loop outside render_frame) */
static unsigned long s_last_synced_cos_gen = 0;
static char s_last_synced_armor_line[96] = "";
static char s_last_lobby_csv[512] = "";
static unsigned long s_last_lobby_poll_ms = 0;
static boolean s_lobby_poll_ever_run = FALSE;

/* ---------- presets & metadata tables */

void faber_armor_apply_elite_preset(struct faber_armor_loadout *loadout, short preset)
{
	if (!loadout)
		return;
	loadout->species = _faber_species_elite;
	loadout->elite_preset = (byte)PIN(preset, 0, FABER_ELITE_PRESET_COUNT - 1);
	switch (loadout->elite_preset)
	{
	case _elite_preset_minor:
		/* Verified b40/a30 regions: arms[0]=base00, head[0]=base00, legs[0]=base00, torso[0]=base00 */
		loadout->region_perms[0] = 0;
		loadout->region_perms[1] = 0;
		loadout->region_perms[2] = 0;
		loadout->region_perms[3] = 0;
		loadout->primary_color = 10;   /* Cobalt */
		loadout->secondary_color = 9;  /* Cyan */
		loadout->visor_color = 9;      /* Plasma Cyan */
		break;
	case _elite_preset_major:
		/* Heavy Major arms & double-pointed armored legs */
		loadout->region_perms[0] = 1;  /* blunt_armored_arms */
		loadout->region_perms[1] = 0;  /* base00 head */
		loadout->region_perms[2] = 1;  /* double_pointed_armored_legs */
		loadout->region_perms[3] = 0;
		loadout->primary_color = 2;    /* Crimson Red */
		loadout->secondary_color = 15; /* Gold/Tan */
		loadout->visor_color = 9;
		break;
	case _elite_preset_commander:
		/* Zealot / Field Master: Crescent-masked head + heavy limbs */
		loadout->region_perms[0] = 1;  /* blunt_armored_arms */
		loadout->region_perms[1] = 1;  /* crescent_masked_head */
		loadout->region_perms[2] = 1;  /* double_pointed_armored_legs */
		loadout->region_perms[3] = 0;
		loadout->primary_color = 5;    /* Gold/Yellow */
		loadout->secondary_color = 16; /* Maroon/Bronze */
		loadout->visor_color = 9;
		break;
	case _elite_preset_specops:
		/* Elite Special model + violet stealth palette */
		loadout->region_perms[0] = 0;
		loadout->region_perms[1] = 0;
		loadout->region_perms[2] = 0;
		loadout->region_perms[3] = 0;
		loadout->primary_color = 8;    /* Purple */
		loadout->secondary_color = 1;  /* Black */
		loadout->visor_color = 9;
		break;
	default:
		break;
	}
}

void faber_armor_apply_spartan_preset(struct faber_armor_loadout *loadout, short preset)
{
	if (!loadout)
		return;
	loadout->species = _faber_species_spartan;
	loadout->spartan_preset = (byte)PIN(preset, 0, FABER_SPARTAN_PRESET_COUNT - 1);
	csmemset(loadout->region_perms, 0, sizeof(loadout->region_perms));
	switch (loadout->spartan_preset)
	{
	case _spartan_preset_mk5_standard:
		loadout->primary_color = 10;   /* Cobalt */
		loadout->secondary_color = 5;  /* Solar Gold */
		loadout->visor_color = 5;
		break;
	case _spartan_preset_odst_drop:
		loadout->region_perms[0] = 1;
		loadout->region_perms[1] = 1;
		loadout->primary_color = 4;    /* Steel Gray */
		loadout->secondary_color = 10; /* Cobalt Trim */
		loadout->visor_color = 9;      /* Cyan */
		break;
	case _spartan_preset_cqb_breacher:
		loadout->region_perms[0] = 2;
		loadout->region_perms[2] = 1;
		loadout->region_perms[3] = 1;
		loadout->primary_color = 2;    /* Crimson */
		loadout->secondary_color = 0;  /* White */
		loadout->visor_color = 5;
		break;
	case _spartan_preset_recon_stealth:
		loadout->region_perms[0] = 3;
		loadout->region_perms[4] = 1;
		loadout->primary_color = 13;   /* Sage */
		loadout->secondary_color = 11; /* Orange */
		loadout->visor_color = 9;
		break;
	case _spartan_preset_legendary_cmdr:
		loadout->region_perms[0] = 4;
		loadout->region_perms[1] = 2;
		loadout->region_perms[7] = 1;
		loadout->primary_color = 0;    /* Titanium White */
		loadout->secondary_color = 5;  /* Gold */
		loadout->visor_color = 11;     /* Flame Orange */
		break;
	default:
		break;
	}
}

static void reset_loadout_defaults(struct faber_armor_loadout *lo)
{
	csmemset(lo, 0, sizeof(*lo));
	lo->species = _faber_species_spartan;
	lo->spartan_preset = _spartan_preset_mk5_standard;
	lo->elite_preset = _elite_preset_minor;
	lo->primary_color = 10;
	lo->secondary_color = 5;
	lo->visor_color = 5;
}

static boolean file_exists(char const *p)
{
	FILE *fp;
	if (!p || !p[0])
		return FALSE;
	fp = fopen(p, "rb");
	if (fp)
	{
		fclose(fp);
		return TRUE;
	}
	return FALSE;
}

static void ensure_dirs(void)
{
#ifdef _WIN32
	_mkdir("OpenForge");
	_mkdir("OpenForge/cosmetics");
	_mkdir("OpenForge/cosmetics/elites");
	_mkdir("OpenForge/cosmetics/armor_packs");
	_mkdir("OpenForge/custom_tags");
	_mkdir("OpenForge/cached_tags");
#endif
}

static uint32_t armor_fnv1a_ci(uint32_t grp, char const *s)
{
	uint32_t h = 2166136261u ^ grp;
	if (s)
	{
		while (*s)
		{
			unsigned char c = (unsigned char)*s++;
			if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
			if (c == '/') c = '\\';
			h ^= (uint32_t)c;
			h *= 16777619u;
		}
	}
	return h;
}

static boolean elite_ocetags_reachable(char const *shared_root)
{
	uint32_t h = armor_fnv1a_ci(BIPED_DEFINITION_TAG, FABER_ELITE_TAG_PATH);
	char stem[64];
	char cand[512];

	snprintf(stem, sizeof(stem), "bipd_elite_%08X.ocetags", (unsigned int)h);
	snprintf(cand, sizeof(cand), "OpenForge/custom_tags/%s", stem);
	if (file_exists(cand))
		return TRUE;
	snprintf(cand, sizeof(cand), "OpenForge/cached_tags/%s", stem);
	if (file_exists(cand))
		return TRUE;
	snprintf(cand, sizeof(cand), "OpenForge/cosmetics/elites/%s", stem);
	if (file_exists(cand))
		return TRUE;
	if (shared_root && shared_root[0])
	{
		snprintf(cand, sizeof(cand), "%s/cosmetics/elites/%s", shared_root, stem);
		if (file_exists(cand))
			return TRUE;
		snprintf(cand, sizeof(cand), "%s/custom_tags/%s", shared_root, stem);
		if (file_exists(cand))
			return TRUE;
	}
	return FALSE;
}

/* ---------- Automatic First-Load Xbox Elite Extraction */

boolean faber_armor_xbox_elites_ready(void)
{
	return s_xbox_elites_extracted;
}

char const *faber_armor_xbox_status_text(void)
{
	return s_xbox_status;
}

boolean faber_armor_ensure_xbox_elites_extracted(boolean force_retry)
{
	static char const *const s_donor_candidates[] =
	{
		"b40.map", "a30.map", "a50.map", "a10.map", "b30.map", "c40.map",
		"maps\\b40.map", "maps\\a30.map", "maps\\a50.map", "maps\\a10.map",
		"maps\\b30.map", "maps\\c40.map"
	};
	char resolved[512];
	char used_donor[512];
	char shared_flag[512];
	char const *shared_root = getenv("HALO_FORGE_SHARED_ROOT");
	char const *data_root = getenv("HALO_DATA_ROOT");
	int i;
	int got_std = 0, got_spec = 0;
	FILE *fp;

	ensure_dirs();
	shared_flag[0] = '\0';
	if (shared_root && shared_root[0])
		snprintf(shared_flag, sizeof(shared_flag), "%s/cosmetics/elites/extracted_v1.flag", shared_root);

	if (!force_retry &&
		(file_exists(FABER_ELITE_EXTRACTED_FLAG) || (shared_flag[0] && file_exists(shared_flag))) &&
		elite_ocetags_reachable(shared_root))
	{
		s_xbox_elites_extracted = TRUE;
		snprintf(s_xbox_status, sizeof(s_xbox_status), "Xbox Sangheili Elite Tags Ready (.ocetags cached)");
		return TRUE;
	}
	if (!force_retry && s_xbox_extract_attempted)
		return s_xbox_elites_extracted;

	s_xbox_extract_attempted = TRUE;
	used_donor[0] = '\0';

	for (i = 0; i < (int)NUMBEROF(s_donor_candidates); i++)
	{
		char candidate[512];
		candidate[0] = '\0';
		resolved[0] = '\0';

		if (file_exists(s_donor_candidates[i]))
		{
			snprintf(candidate, sizeof(candidate), "%s", s_donor_candidates[i]);
		}
		else
		{
			char alt[512];
			snprintf(alt, sizeof(alt), "maps\\%s", s_donor_candidates[i]);
			if (strncmp(s_donor_candidates[i], "maps\\", 5) != 0 && file_exists(alt))
			{
				snprintf(candidate, sizeof(candidate), "%s", alt);
			}
			else if (data_root && data_root[0])
			{
				snprintf(alt, sizeof(alt), "%s\\maps\\%s", data_root, s_donor_candidates[i]);
				if (strncmp(s_donor_candidates[i], "maps\\", 5) != 0 && file_exists(alt))
					snprintf(candidate, sizeof(candidate), "%s", alt);
				else
				{
					snprintf(alt, sizeof(alt), "%s\\%s", data_root, s_donor_candidates[i]);
					if (file_exists(alt))
						snprintf(candidate, sizeof(candidate), "%s", alt);
				}
			}
			if (!candidate[0] && shared_root && shared_root[0])
			{
				snprintf(alt, sizeof(alt), "%s\\xbox_cache\\%s", shared_root, s_donor_candidates[i]);
				if (strncmp(s_donor_candidates[i], "maps\\", 5) != 0 && file_exists(alt))
					snprintf(candidate, sizeof(candidate), "%s", alt);
			}
			if (!candidate[0] && strncmp(s_donor_candidates[i], "maps\\", 5) != 0)
			{
				snprintf(alt, sizeof(alt), "OpenForge\\cached_tags\\xbox_cache\\%s", s_donor_candidates[i]);
				if (file_exists(alt))
					snprintf(candidate, sizeof(candidate), "%s", alt);
			}
		}

		if (candidate[0])
		{
			if (!forge_get_readable_donor_map_path(candidate, resolved, sizeof(resolved)))
				snprintf(resolved, sizeof(resolved), "%s", candidate);
		}
		else
		{
			forge_get_readable_donor_map_path(s_donor_candidates[i], resolved, sizeof(resolved));
		}

		if (!resolved[0])
			continue;

		if (!got_std)
		{
			if (forge_extract_tag_from_donor_map_to_ocetags(
					resolved, BIPED_DEFINITION_TAG, FABER_ELITE_TAG_PATH, "Sangheili Elite"))
			{
				got_std = 1;
				snprintf(used_donor, sizeof(used_donor), "%s", s_donor_candidates[i]);
			}
		}
		if (!got_spec)
		{
			if (forge_extract_tag_from_donor_map_to_ocetags(
					resolved, BIPED_DEFINITION_TAG, FABER_ELITE_SPECOPS_TAG_PATH, "Sangheili SpecOps"))
			{
				got_spec = 1;
				if (!used_donor[0])
					snprintf(used_donor, sizeof(used_donor), "%s", s_donor_candidates[i]);
			}
		}
		if (got_std && got_spec)
			break;
	}

	s_xbox_elites_extracted = (got_std || got_spec);
	if (s_xbox_elites_extracted)
	{
		fp = fopen(FABER_ELITE_EXTRACTED_FLAG, "wb");
		if (fp)
		{
			fprintf(fp, "donor=%s std=%d spec=%d\n", used_donor, got_std, got_spec);
			fclose(fp);
		}
		if (shared_root && shared_root[0] && shared_flag[0])
		{
#ifdef _WIN32
			char sdir[512];
			snprintf(sdir, sizeof(sdir), "%s/cosmetics", shared_root);
			_mkdir(sdir);
			snprintf(sdir, sizeof(sdir), "%s/cosmetics/elites", shared_root);
			_mkdir(sdir);
#endif
			fp = fopen(shared_flag, "wb");
			if (fp)
			{
				fprintf(fp, "donor=%s std=%d spec=%d\n", used_donor, got_std, got_spec);
				fclose(fp);
			}
		}
		snprintf(s_xbox_status, sizeof(s_xbox_status),
			"Extracted Xbox Elite tags (%s%s%s)",
			got_std ? "Minor/Major/Zealot" : "",
			(got_std && got_spec) ? " + " : "",
			got_spec ? "SpecOps" : "");
		platform_log("faber_armor: %s from %s", s_xbox_status, used_donor);
	}
	else
	{
		snprintf(s_xbox_status, sizeof(s_xbox_status),
			"Place Xbox b40.map / a30.map in maps/ to extract Elites");
	}
	return s_xbox_elites_extracted;
}

void faber_armor_initialize(void)
{
	if (!s_armor_initialized)
	{
		s_armor_initialized = TRUE;
		reset_loadout_defaults(&s_profile_loadout);
		faber_armor_ensure_xbox_elites_extracted(FALSE);
	}
}

static long resolve_elite_model_outside_render(boolean specops)
{
	short which = specops ? 1 : 0;
	long *cached = specops ? &s_cached_specops_model : &s_cached_elite_model;
	char const *path = specops ? FABER_ELITE_SPECOPS_TAG_PATH : FABER_ELITE_TAG_PATH;

	if (!s_elite_resolve_attempted[which])
	{
		long bipd;

		s_elite_resolve_attempted[which] = TRUE;
		bipd = tag_loaded(BIPED_DEFINITION_TAG, path);
		if (bipd == NONE)
			bipd = forge_resolve_engine_tag(BIPED_DEFINITION_TAG, path, NULL);
		if (bipd != NONE)
		{
			struct biped_definition *bd = (struct biped_definition *)tag_get(BIPED_DEFINITION_TAG, bipd);
			if (bd && bd->object.model.index != NONE)
			{
				if (model_port_ready_for_render(bd->object.model.index))
				{
					*cached = bd->object.model.index;
					platform_log("faber_armor: resolved Elite model (%s) -> tag %ld", path, *cached);
				}
				else if (!s_elite_bad_logged[which])
				{
					s_elite_bad_logged[which] = TRUE;
					platform_log("faber_armor: ignoring incomplete Elite model for %s", path);
				}
			}
		}
	}
	if (*cached != NONE)
		return *cached;
	return specops ? resolve_elite_model_outside_render(FALSE) : NONE;
}

void faber_armor_on_map_load(void)
{
	boolean need_std = FALSE;
	boolean need_spec = FALSE;
	int i;

	faber_armor_initialize();
	s_cached_map_scenario = global_scenario_index;
	s_cached_elite_model = NONE;
	s_cached_specops_model = NONE;
	s_elite_resolve_attempted[0] = FALSE;
	s_elite_resolve_attempted[1] = FALSE;
	s_elite_bad_logged[0] = FALSE;
	s_elite_bad_logged[1] = FALSE;
	s_bone_map_built[0] = FALSE;
	s_bone_map_built[1] = FALSE;
	s_lobby_poll_ever_run = FALSE;
	s_last_lobby_csv[0] = '\0';

	if (game_time_menu_scene())
		return;

	{
		char aline[96];
		if (openforge_faberlive_get_armor_line(aline, sizeof(aline)) && aline[0])
		{
			snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", aline);
			s_last_synced_cos_gen = openforge_faberlive_cosmetics_generation();
			faber_armor_load_profile_line(aline);
		}
	}

	if (s_local_armor_active && s_profile_loadout.species == _faber_species_elite)
	{
		if (s_profile_loadout.elite_preset == _elite_preset_specops)
			need_spec = TRUE;
		else
			need_std = TRUE;
	}
	for (i = 0; i < MAX_PEER_COSMETICS; i++)
	{
		if (s_peers[i].valid && s_peers[i].loadout.species == _faber_species_elite)
		{
			if (s_peers[i].loadout.elite_preset == _elite_preset_specops)
				need_spec = TRUE;
			else
				need_std = TRUE;
		}
	}
	if (need_std)
		resolve_elite_model_outside_render(FALSE);
	if (need_spec)
		resolve_elite_model_outside_render(TRUE);
}

boolean faber_armor_has_active_local_loadout(void)
{
	return s_local_armor_active;
}

void faber_armor_get_loadout(long profile_index, struct faber_armor_loadout *out_loadout)
{
	(void)profile_index;
	faber_armor_initialize();
	if (out_loadout)
		*out_loadout = s_profile_loadout;
}

void faber_armor_set_loadout(long profile_index, struct faber_armor_loadout const *loadout)
{
	char line[96];
	size_t n;

	(void)profile_index;
	faber_armor_initialize();
	if (!loadout)
		return;
	s_profile_loadout = *loadout;
	s_profile_loadout.species = (byte)PIN(s_profile_loadout.species, 0, FABER_SPECIES_COUNT - 1);
	s_profile_loadout.elite_preset = (byte)PIN(s_profile_loadout.elite_preset, 0, FABER_ELITE_PRESET_COUNT - 1);
	s_profile_loadout.spartan_preset = (byte)PIN(s_profile_loadout.spartan_preset, 0, FABER_SPARTAN_PRESET_COUNT - 1);
	s_profile_loadout.primary_color = (byte)PIN(s_profile_loadout.primary_color, 0, 17);
	s_profile_loadout.secondary_color = (byte)PIN(s_profile_loadout.secondary_color, 0, 17);
	s_profile_loadout.visor_color = (byte)PIN(s_profile_loadout.visor_color, 0, 17);
	s_local_armor_active = TRUE;

	if (s_profile_loadout.species == _faber_species_elite)
	{
		faber_armor_ensure_xbox_elites_extracted(FALSE);
		if (game_in_progress() && !game_time_menu_scene())
			resolve_elite_model_outside_render(s_profile_loadout.elite_preset == _elite_preset_specops);
	}

	n = faber_armor_append_profile_line(line, 0, sizeof(line));
	while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
		line[--n] = '\0';
	snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", line);
	openforge_faberlive_set_local_armor(line);
	s_last_synced_cos_gen = openforge_faberlive_cosmetics_generation();
}

boolean faber_armor_spartan_slot_unlocked(long profile_index, short slot_idx, short perm_idx, char *out_req, size_t req_sz)
{
	(void)profile_index;
	(void)slot_idx;
	(void)perm_idx;
	if (out_req && req_sz > 0)
		snprintf(out_req, req_sz, "UNLOCKED");
	return TRUE;
}

boolean faber_armor_elite_preset_unlocked(long profile_index, short preset_idx, char *out_req, size_t req_sz)
{
	(void)profile_index;
	(void)preset_idx;
	if (out_req && req_sz > 0)
		snprintf(out_req, req_sz, "UNLOCKED");
	return TRUE;
}

/* ---------- Serialization */

void faber_armor_reset_profile_state(void)
{
	reset_loadout_defaults(&s_profile_loadout);
	s_local_armor_active = FALSE;
}

static boolean parse_armor_line_to_struct(char const *line, struct faber_armor_loadout *out_lo)
{
	int sp = 0, ep = 0, spp = 0, pc = 10, sc = 5, vc = 5;
	int rp[8];
	int i;

	if (!line || !out_lo || strncmp(line, "ARMOR:", 6) != 0)
		return FALSE;
	memset(rp, 0, sizeof(rp));
	if (sscanf(line + 6, "%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d",
			&sp, &ep, &spp, &pc, &sc, &vc,
			&rp[0], &rp[1], &rp[2], &rp[3], &rp[4], &rp[5], &rp[6], &rp[7]) < 6)
		return FALSE;

	memset(out_lo, 0, sizeof(*out_lo));
	out_lo->species = (byte)PIN(sp, 0, 1);
	out_lo->elite_preset = (byte)PIN(ep, 0, FABER_ELITE_PRESET_COUNT - 1);
	out_lo->spartan_preset = (byte)PIN(spp, 0, FABER_SPARTAN_PRESET_COUNT - 1);
	out_lo->primary_color = (byte)PIN(pc, 0, 17);
	out_lo->secondary_color = (byte)PIN(sc, 0, 17);
	out_lo->visor_color = (byte)PIN(vc, 0, 17);
	for (i = 0; i < FABER_ARMOR_REGION_SLOTS; i++)
		out_lo->region_perms[i] = (byte)PIN(rp[i], 0, 15);
	return TRUE;
}

void faber_armor_load_profile_line(char const *line)
{
	struct faber_armor_loadout parsed;

	if (!line || strncmp(line, "ARMOR:", 6) != 0)
		return;
	if (!s_armor_initialized)
	{
		reset_loadout_defaults(&s_profile_loadout);
		s_armor_initialized = TRUE;
	}
	if (!parse_armor_line_to_struct(line, &parsed))
		return;
	s_profile_loadout = parsed;
	s_local_armor_active = TRUE;
	if (s_profile_loadout.species == _faber_species_elite)
	{
		faber_armor_ensure_xbox_elites_extracted(FALSE);
		if (game_in_progress() && !game_time_menu_scene())
			resolve_elite_model_outside_render(s_profile_loadout.elite_preset == _elite_preset_specops);
	}
}

static size_t append_clamped(size_t pos, size_t cap, int written)
{
	if (written <= 0 || pos >= cap)
		return (pos < cap) ? pos : (cap > 0 ? cap - 1 : 0);
	if ((size_t)written >= cap - pos)
		return cap - 1;
	return pos + (size_t)written;
}

size_t faber_armor_append_profile_line(char *buf, size_t pos, size_t cap)
{
	int n;
	if (!buf || pos >= cap)
		return pos;
	n = snprintf(
		buf + pos,
		cap - pos,
		"ARMOR:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d\n",
		(int)s_profile_loadout.species,
		(int)s_profile_loadout.elite_preset,
		(int)s_profile_loadout.spartan_preset,
		(int)s_profile_loadout.primary_color,
		(int)s_profile_loadout.secondary_color,
		(int)s_profile_loadout.visor_color,
		(int)s_profile_loadout.region_perms[0],
		(int)s_profile_loadout.region_perms[1],
		(int)s_profile_loadout.region_perms[2],
		(int)s_profile_loadout.region_perms[3],
		(int)s_profile_loadout.region_perms[4],
		(int)s_profile_loadout.region_perms[5],
		(int)s_profile_loadout.region_perms[6],
		(int)s_profile_loadout.region_perms[7]);
	return append_clamped(pos, cap, n);
}

size_t faber_armor_append_json(struct faber_armor_loadout const *lo, char *buf, size_t pos, size_t cap)
{
	struct faber_armor_loadout const *a = lo ? lo : &s_profile_loadout;
	int n;
	if (!buf || pos >= cap)
		return pos;
	n = snprintf(
		buf + pos,
		cap - pos,
		"  \"armor_loadout\": {\n"
		"    \"species\": %d,\n"
		"    \"elite_preset\": %d,\n"
		"    \"spartan_preset\": %d,\n"
		"    \"primary_color\": %d,\n"
		"    \"secondary_color\": %d,\n"
		"    \"visor_color\": %d,\n"
		"    \"regions\": [%d,%d,%d,%d,%d,%d,%d,%d]\n"
		"  },\n",
		(int)a->species, (int)a->elite_preset, (int)a->spartan_preset,
		(int)a->primary_color, (int)a->secondary_color, (int)a->visor_color,
		(int)a->region_perms[0], (int)a->region_perms[1],
		(int)a->region_perms[2], (int)a->region_perms[3],
		(int)a->region_perms[4], (int)a->region_perms[5],
		(int)a->region_perms[6], (int)a->region_perms[7]);
	return append_clamped(pos, cap, n);
}

/* ---------- Remote peer cosmetics cache */

static void normalize_peer_key_upper(char const *src, char *out_raw, char *out_norm, size_t cap)
{
	size_t i;
	for (i = 0; src[i] && i < cap - 1; i++)
	{
		unsigned char c = (unsigned char)src[i];
		out_raw[i] = (char)toupper(c);
		out_norm[i] = (isalnum(c) || c == '-' || c == '_') ? (char)toupper(c) : '_';
	}
	out_raw[i] = '\0';
	out_norm[i] = '\0';
}

void faber_armor_set_peer_cosmetics(char const *player_name, struct faber_armor_loadout const *loadout)
{
	char up[32];
	char up_norm[32];
	size_t i;
	int slot = -1;

	if (!player_name || !player_name[0] || !loadout)
		return;
	faber_armor_initialize();
	normalize_peer_key_upper(player_name, up, up_norm, sizeof(up));

	for (i = 0; i < MAX_PEER_COSMETICS; i++)
	{
		if (s_peers[i].valid &&
			(strcmp(s_peers[i].key_upper, up) == 0 || strcmp(s_peers[i].key_norm_upper, up_norm) == 0))
		{
			slot = (int)i;
			break;
		}
	}
	if (slot < 0)
	{
		slot = s_peer_next;
		s_peer_next = (s_peer_next + 1) % MAX_PEER_COSMETICS;
	}
	s_peers[slot].valid = TRUE;
	snprintf(s_peers[slot].key_upper, sizeof(s_peers[slot].key_upper), "%s", up);
	snprintf(s_peers[slot].key_norm_upper, sizeof(s_peers[slot].key_norm_upper), "%s", up_norm);
	s_peers[slot].loadout = *loadout;
	if (loadout->species == _faber_species_elite && game_in_progress() && !game_time_menu_scene())
		resolve_elite_model_outside_render(loadout->elite_preset == _elite_preset_specops);
}

static boolean resolve_unit_loadout(long object_index, struct faber_armor_loadout *out_lo)
{
	struct object_datum *obj = object_try_and_get(object_index);
	struct unit_datum *unit;
	long player_idx;
	long lp0;

	if (!obj)
		return FALSE;
	unit = unit_try_and_get(object_index);
	if (!unit)
		return FALSE;
	player_idx = unit->unit.player_index;
	if (player_idx == NONE)
		return FALSE;

	lp0 = local_player_get_player_index(0);
	if (player_idx == lp0)
	{
		if (!s_local_armor_active)
			return FALSE;
		*out_lo = s_profile_loadout;
		return TRUE;
	}

	{
		struct player_datum *p = player_try_and_get(player_idx);
		char pname[32];
		char pnorm[32];
		size_t i;
		if (p)
		{
			for (i = 0; p->name[i] && i < sizeof(pname) - 1; i++)
			{
				unsigned char c = (unsigned char)(p->name[i] & 0x7F);
				pname[i] = (char)toupper(c);
				pnorm[i] = (isalnum(c) || c == '-' || c == '_') ? (char)toupper(c) : '_';
			}
			pname[i] = '\0';
			pnorm[i] = '\0';
			for (i = 0; i < MAX_PEER_COSMETICS; i++)
			{
				if (s_peers[i].valid &&
					(strcmp(s_peers[i].key_upper, pname) == 0 ||
					 strcmp(s_peers[i].key_norm_upper, pnorm) == 0))
				{
					*out_lo = s_peers[i].loadout;
					return TRUE;
				}
			}
		}
	}
	return FALSE;
}

/* ---------- Biped spawn + OpenCE-safe render-time model & bone-remap substitution */

long faber_armor_resolve_spawn_biped_tag(long player_index, long default_biped_tag)
{
	(void)player_index;
	/* Keep simulation biped stock cyborg for 100% animation/weapon/hitbox/OpenCE parity;
	   Playable Elites & Modular Armor are swapped cleanly at render time via faber_armor_render_override. */
	return default_biped_tag;
}

static long resolve_elite_model_for_current_map(boolean specops, long cyborg_model_idx)
{
	long scen = global_scenario_index;
	long cached;

	if (scen != s_cached_map_scenario)
	{
		s_cached_map_scenario = scen;
		s_cached_elite_model = NONE;
		s_cached_specops_model = NONE;
		s_elite_resolve_attempted[0] = FALSE;
		s_elite_resolve_attempted[1] = FALSE;
		s_elite_bad_logged[0] = FALSE;
		s_elite_bad_logged[1] = FALSE;
		s_bone_map_built[0] = FALSE;
		s_bone_map_built[1] = FALSE;
	}
	(void)cyborg_model_idx;

	/* Never call forge_resolve_engine_tag() mid-render; use pre-resolved cache or native resident tag only. */
	cached = specops ? s_cached_specops_model : s_cached_elite_model;
	if (cached == NONE)
	{
		char const *path = specops ? FABER_ELITE_SPECOPS_TAG_PATH : FABER_ELITE_TAG_PATH;
		long bipd = tag_loaded(BIPED_DEFINITION_TAG, path);
		if (bipd != NONE)
		{
			struct biped_definition *bd = (struct biped_definition *)tag_get(BIPED_DEFINITION_TAG, bipd);
			if (bd && model_port_ready_for_render(bd->object.model.index))
			{
				if (specops)
					s_cached_specops_model = bd->object.model.index;
				else
					s_cached_elite_model = bd->object.model.index;
				cached = bd->object.model.index;
			}
		}
	}
	if (cached != NONE && model_port_ready_for_render(cached))
		return cached;
	return specops ? resolve_elite_model_for_current_map(FALSE, cyborg_model_idx) : NONE;
}

static short find_cyborg_bone_match(struct model const *cyborg_m, char const *elite_bone)
{
	short i;
	struct model_node const *cnodes;
	if (!cyborg_m || !elite_bone)
		return 0;
	cnodes = (struct model_node const *)cyborg_m->nodes.address;
	if (!cnodes)
		return 0;
	for (i = 0; i < (short)cyborg_m->nodes.count; i++)
	{
		if (_stricmp(cnodes[i].name, elite_bone) == 0)
			return i;
	}
	/* Fallback mapping for the 7 extra Elite bones not in 19-bone cyborg */
	if (strstr(elite_bone, "l horselink")) return find_cyborg_bone_match(cyborg_m, "bip01 l calf");
	if (strstr(elite_bone, "r horselink")) return find_cyborg_bone_match(cyborg_m, "bip01 r calf");
	if (strstr(elite_bone, "neck1"))       return find_cyborg_bone_match(cyborg_m, "bip01 neck");
	if (strstr(elite_bone, "mandible"))    return find_cyborg_bone_match(cyborg_m, "bip01 head");
	return 0;
}

static void build_bone_remap_if_needed(short which, long elite_model_idx, long cyborg_model_idx)
{
	struct model const *em, *cm;
	struct model_node const *enodes;
	short i;

	if (s_bone_map_built[which] || elite_model_idx == NONE || cyborg_model_idx == NONE)
		return;
	em = (struct model const *)tag_get(MODELS_GROUP_TAG, elite_model_idx);
	cm = (struct model const *)tag_get(MODELS_GROUP_TAG, cyborg_model_idx);
	if (!em || !cm || em->nodes.count <= 0)
		return;
	enodes = (struct model_node const *)em->nodes.address;
	if (!enodes)
		return;
	{
		short *map_arr = (which == 0) ? s_elite_to_cyborg_bone : s_specops_to_cyborg_bone;
		for (i = 0; i < MAXIMUM_NODES_PER_MODEL; i++)
		{
			map_arr[i] = (i < (short)em->nodes.count) ?
				find_cyborg_bone_match(cm, enodes[i].name) : 0;
		}
		s_bone_map_built[which] = TRUE;
	}
}

void faber_armor_render_override(
	long object_index,
	long *in_out_model_index,
	byte const **in_out_region_perms,
	real_rgb_color const **in_out_colors,
	void const **in_out_node_matrices,
	byte *out_region_scratch,
	real_rgb_color *out_color_scratch,
	void *out_node_scratch)
{
	struct faber_armor_loadout lo;
	long base_model;
	struct model const *m;
	short i;

	if (!in_out_model_index || !in_out_colors || !out_color_scratch || !in_out_region_perms || !out_region_scratch)
		return;

	faber_armor_initialize();
	base_model = *in_out_model_index;
	/* Do not alter non-humanoid bipeds (e.g. Forge 343 Guilty Spark Monitor / Sentinel avatars) */
	if (model_find_node(base_model, "bip01 head") == NONE)
		return;

	if (!resolve_unit_loadout(object_index, &lo))
		return;

	/* Apply 2-Color armor + visor tint; in team modes preserve Red/Blue team primary while allowing custom Slayer colors in FFA */
	{
		boolean team_game = game_engine_has_teams() && !firefight_active();
		if (*in_out_colors)
			csmemcpy(out_color_scratch, *in_out_colors, sizeof(real_rgb_color) * 4);
		else
			csmemset(out_color_scratch, 0, sizeof(real_rgb_color) * 4);

		if (!team_game)
			out_color_scratch[0] = player_profile_get_rgb_color((long)lo.primary_color);
		out_color_scratch[1] = player_profile_get_rgb_color((long)lo.secondary_color);
		out_color_scratch[2] = player_profile_get_rgb_color((long)lo.visor_color);
		*in_out_colors = out_color_scratch;
	}

	/* Optional Sangheili Elite visual model swap with safe 19->26 bone remapping */
	if (lo.species == _faber_species_elite && *in_out_node_matrices && out_node_scratch)
	{
		struct object_datum const *obj = object_try_and_get(object_index);
		long src_node_count = obj ? (obj->object.node_matrices.size / (long)sizeof(real_matrix4x3)) : 0;
		boolean is_spec = (lo.elite_preset == _elite_preset_specops);
		long elite_mod = (src_node_count > 0) ? resolve_elite_model_for_current_map(is_spec, base_model) : NONE;
		if (elite_mod != NONE && model_port_ready_for_render(elite_mod))
		{
			struct model const *em = (struct model const *)tag_get(MODELS_GROUP_TAG, elite_mod);
			if (em && em->nodes.count > 0 && em->nodes.count <= MAXIMUM_NODES_PER_MODEL)
			{
				short which = (elite_mod == s_cached_specops_model) ? 1 : 0;
				short *bone_map = (which == 1) ? s_specops_to_cyborg_bone : s_elite_to_cyborg_bone;
				real_matrix4x3 const *src_mats = (real_matrix4x3 const *)(*in_out_node_matrices);
				real_matrix4x3 *dst_mats = (real_matrix4x3 *)out_node_scratch;
				struct model_node const *enodes = (struct model_node const *)em->nodes.address;
				short max_src_bone = (short)(src_node_count - 1);

				build_bone_remap_if_needed(which, elite_mod, base_model);
				for (i = 0; i < (short)em->nodes.count; i++)
				{
					short cb = (short)PIN(bone_map[i], 0, max_src_bone);
					dst_mats[i] = src_mats[cb];
					if (enodes && strstr(enodes[i].name, "mandible"))
					{
						/* Offset mandibles cleanly slightly forward along head frame */
						real_vector3d const *fwd = &dst_mats[i].forward;
						dst_mats[i].position.x += fwd->i * 0.045f;
						dst_mats[i].position.y += fwd->j * 0.045f;
						dst_mats[i].position.z += fwd->k * 0.045f;
					}
				}
				*in_out_model_index = elite_mod;
				*in_out_node_matrices = dst_mats;
			}
		}
	}

	/* Clamp region_permutations safely against active target model's region count */
	m = (struct model const *)tag_get(MODELS_GROUP_TAG, *in_out_model_index);
	if (*in_out_region_perms)
		csmemcpy(out_region_scratch, *in_out_region_perms, MAXIMUM_REGIONS_PER_OBJECT);
	else
		csmemset(out_region_scratch, 0, MAXIMUM_REGIONS_PER_OBJECT);

	if (m && m->regions.count > 0 && m->regions.address)
	{
		struct model_region const *regs = (struct model_region const *)m->regions.address;
		short rcnt = (short)MIN((long)m->regions.count, (long)MAXIMUM_REGIONS_PER_OBJECT);
		boolean swapped_to_elite = (*in_out_model_index != base_model);
		for (i = 0; i < rcnt; i++)
		{
			short pcnt = (short)regs[i].permutations.count;
			if (pcnt <= 0)
				out_region_scratch[i] = 0;
			else if (swapped_to_elite)
			{
				long want = 0;
				if (_stricmp(regs[i].name, "arms") == 0) want = lo.region_perms[0];
				else if (_stricmp(regs[i].name, "head") == 0) want = lo.region_perms[1];
				else if (_stricmp(regs[i].name, "legs") == 0) want = lo.region_perms[2];
				else if (_stricmp(regs[i].name, "torso") == 0) want = lo.region_perms[3];
				out_region_scratch[i] = (byte)PIN(want, 0L, (long)(pcnt - 1));
			}
			else
				out_region_scratch[i] = (byte)PIN((int)lo.region_perms[i], 0, pcnt - 1);
		}
	}
	*in_out_region_perms = out_region_scratch;
}

/* ---------- Frame-tick synchronization (always runs outside render_frame()) */

static void collect_connected_mp_players_csv(char *out_csv, size_t csv_sz)
{
	struct network_game *ng = NULL;
	struct network_game_server *srv = global_network_game_server_get();
	struct network_game_client *cli = global_network_game_client_get();
	size_t pos = 0;
	char seen[HALO_PORT_MAXIMUM_NETWORK_PLAYERS][32];
	int seen_cnt = 0;
	short i;

	if (!out_csv || csv_sz == 0)
		return;
	out_csv[0] = '\0';

	if (srv)
		ng = network_game_server_get_game(srv);
	else if (cli)
		ng = network_game_client_get_game(cli);

	if (ng)
	{
		for (i = 0; i < (short)NUMBEROF(ng->players) && pos + 36 < csv_sz; i++)
		{
			if (network_player_is_valid(&ng->players[i]))
			{
				char pname[32];
				size_t j = 0;
				int k, dup = 0;
				for (; j < 12 && ng->players[i].name[j] && j + 1 < sizeof(pname); j++)
				{
					unsigned char ch = (unsigned char)(ng->players[i].name[j] & 0x7F);
					pname[j] = (isalnum(ch) || ch == '-' || ch == '_' || ch == ' ') ? (char)ch : '_';
				}
				while (j > 0 && pname[j - 1] == ' ')
					j--;
				pname[j] = '\0';
				if (!pname[0])
					continue;
				for (k = 0; k < seen_cnt; k++)
				{
					if (_stricmp(seen[k], pname) == 0)
					{
						dup = 1;
						break;
					}
				}
				if (!dup && seen_cnt < HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
				{
					snprintf(seen[seen_cnt++], 32, "%s", pname);
					pos += (size_t)snprintf(out_csv + pos, csv_sz - pos, "%s%s", (pos > 0) ? "," : "", pname);
				}
			}
		}
	}

	/* Also scan live simulation players (handles distributed/dedi sessions without lobby struct) */
	if (player_data)
	{
		struct data_iterator iter;
		struct player_datum const *pd;
		data_iterator_new(&iter, player_data);
		while ((pd = (struct player_datum const *)data_iterator_next(&iter)) != NULL && pos + 36 < csv_sz)
		{
			char pname[32];
			size_t j = 0;
			int k, dup = 0;

			for (; j < 12 && pd->name[j] && j + 1 < sizeof(pname); j++)
			{
				unsigned char ch = (unsigned char)(pd->name[j] & 0x7F);
				pname[j] = (isalnum(ch) || ch == '-' || ch == '_' || ch == ' ') ? (char)ch : '_';
			}
			while (j > 0 && pname[j - 1] == ' ')
				j--;
			pname[j] = '\0';
			if (!pname[0])
				continue;
			for (k = 0; k < seen_cnt; k++)
			{
				if (_stricmp(seen[k], pname) == 0)
				{
					dup = 1;
					break;
				}
			}
			if (!dup && seen_cnt < HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
			{
				snprintf(seen[seen_cnt++], 32, "%s", pname);
				pos += (size_t)snprintf(out_csv + pos, csv_sz - pos, "%s%s", (pos > 0) ? "," : "", pname);
			}
		}
	}
}

void faber_armor_tick_sync(void)
{
	unsigned long cos_gen = openforge_faberlive_cosmetics_generation();
	char lobby_resp[4096];

	/* 1. Sync local ARMOR: line whenever FaberLive/cosmetics generation updates */
	if (cos_gen != s_last_synced_cos_gen)
	{
		char aline[96];
		s_last_synced_cos_gen = cos_gen;
		aline[0] = '\0';
		if (openforge_faberlive_get_armor_line(aline, sizeof(aline)) && aline[0])
		{
			if (strcmp(aline, s_last_synced_armor_line) != 0)
			{
				snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", aline);
				faber_armor_load_profile_line(aline);
			}
		}
	}

	/* 2. Drain any completed async peer lobby armor fetch */
	if (openforge_faberlive_drain_lobby_armor(lobby_resp, sizeof(lobby_resp)) && lobby_resp[0])
	{
		char *line = lobby_resp;
		while (line && *line)
		{
			char *nl = strchr(line, '\n');
			char *sep;
			if (nl)
				*nl = '\0';
			sep = strchr(line, '|');
			if (sep)
			{
				char *end_armor;
				struct faber_armor_loadout plo;
				*sep = '\0';
				sep++;
				end_armor = strchr(sep, '|');
				if (end_armor)
					*end_armor = '\0';
				if (line[0] && parse_armor_line_to_struct(sep, &plo))
					faber_armor_set_peer_cosmetics(line, &plo);
			}
			if (!nl)
				break;
			line = nl + 1;
		}
	}

	/* 3. Poll multiplayer peer armor when in a networked MP game or lobby */
	if (game_in_progress() && !game_time_menu_scene() &&
		(global_network_game_server_get() != NULL || global_network_game_client_get() != NULL))
	{
		char csv[512];
		unsigned long now_ms = system_milliseconds();
		collect_connected_mp_players_csv(csv, sizeof(csv));
		if (csv[0] &&
			(!s_lobby_poll_ever_run ||
			 strcmp(csv, s_last_lobby_csv) != 0 ||
			 (unsigned long)(now_ms - s_last_lobby_poll_ms) >= 15000UL))
		{
			snprintf(s_last_lobby_csv, sizeof(s_last_lobby_csv), "%s", csv);
			s_last_lobby_poll_ms = now_ms;
			s_lobby_poll_ever_run = TRUE;
			openforge_faberlive_request_lobby_armor(csv);
		}
	}
}

/* ---------- UI metadata helpers */

char const *faber_armor_slot_name(short species, short slot_idx)
{
	static char const *const s_spartan_slots[FABER_ARMOR_REGION_SLOTS] =
	{
		"01. HELMET", "02. CHEST", "03. L. SHOULDER", "04. R. SHOULDER",
		"05. FOREARMS", "06. LEGS / GREAVES", "07. VISOR / ACCENT", "08. UTILITY / BELT"
	};
	static char const *const s_elite_slots[4] =
	{
		"01. ARMS / GAUNTLETS", "02. HELMET / MANDIBLES", "03. LEGS / GREAVES", "04. CHEST / TORSO"
	};
	if (species == _faber_species_elite)
		return s_elite_slots[PIN(slot_idx, 0, 3)];
	return s_spartan_slots[PIN(slot_idx, 0, FABER_ARMOR_REGION_SLOTS - 1)];
}

short faber_armor_perm_count(short species, short slot_idx)
{
	if (species == _faber_species_elite)
	{
		if (slot_idx == 3) return 1; /* torso has base00 */
		return 2; /* arms, head, legs each have 2 authentic Xbox permutations */
	}
	return 4;
}

char const *faber_armor_perm_name(short species, short slot_idx, short perm_idx)
{
	if (species == _faber_species_elite)
	{
		if (slot_idx == 0) return (perm_idx == 1) ? "Blunt Armored Arms (Major)" : "Standard Sangheili Arms";
		if (slot_idx == 1) return (perm_idx == 1) ? "Crescent Zealot Crest" : "Standard Sangheili Helm";
		if (slot_idx == 2) return (perm_idx == 1) ? "Double-Pointed Greaves" : "Standard Sangheili Legs";
		return "Sangheili Combat Harness";
	}
	else
	{
		static char const *const s_helms[4] = { "Mark V Standard", "ODST Helljumper", "CQB Heavy", "Recon Comm" };
		static char const *const s_chests[4] = { "Mk V Tactical Rig", "ODST Chestplate", "Juggernaut Harness", "Legendary Core" };
		static char const *const s_shld[4] = { "Mk V Pauldron", "CQB Heavy Pauldron", "Security Dome", "Command Trim" };
		static char const *const s_limbs[4] = { "Mk V Standard", "Breacher Reinforced", "EVA Mobility", "Exemplar Plate" };
		short p = (short)PIN(perm_idx, 0, 3);
		if (slot_idx == 0) return s_helms[p];
		if (slot_idx == 1) return s_chests[p];
		if (slot_idx == 2 || slot_idx == 3) return s_shld[p];
		return s_limbs[p];
	}
}

char const *faber_armor_elite_preset_name(short preset_idx)
{
	static char const *const s_names[FABER_ELITE_PRESET_COUNT] =
	{
		"ELITE MINOR", "ELITE MAJOR", "COMMANDER / ZEALOT", "SPEC-OPS STEALTH", "CUSTOM MODULAR"
	};
	return s_names[PIN(preset_idx, 0, FABER_ELITE_PRESET_COUNT - 1)];
}
