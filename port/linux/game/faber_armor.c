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
#include <io.h>
#else
#include <dirent.h>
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
#include "faber_game_hooks.h"

extern unsigned long system_milliseconds(void);
extern void platform_log(char const *format, ...);

/* ---------- constants */

#define FABER_ELITE_TAG_PATH "characters\\elite\\elite"
#define FABER_ELITE_SPECOPS_TAG_PATH "characters\\elite\\elite special"
#define FABER_ELITE_FP_TAG_PATH "characters\\elite\\fp\\fp"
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
static long s_cached_elite_fp_model = NONE;
static boolean s_elite_resolve_attempted[2] = { FALSE, FALSE };
static boolean s_elite_fp_resolve_attempted = FALSE;
static boolean s_elite_bad_logged[2] = { FALSE, FALSE };
static short s_elite_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];
static short s_specops_to_cyborg_bone[MAXIMUM_NODES_PER_MODEL];
static real_matrix4x3 s_elite_rel_mat[2][MAXIMUM_NODES_PER_MODEL];
static long s_bone_map_cyborg_model[2] = { NONE, NONE };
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
	char const *dir = faber_hook_data_dir();
	char sub[512];

	if (strcmp(dir, ".") != 0)
		_mkdir(dir);
	snprintf(sub, sizeof(sub), "%s/cosmetics", dir);
	_mkdir(sub);
	snprintf(sub, sizeof(sub), "%s/cosmetics/elites", dir);
	_mkdir(sub);
	snprintf(sub, sizeof(sub), "%s/cosmetics/armor_packs", dir);
	_mkdir(sub);
	snprintf(sub, sizeof(sub), "%s/custom_tags", dir);
	_mkdir(sub);
	snprintf(sub, sizeof(sub), "%s/cached_tags", dir);
	_mkdir(sub);
#endif
}

static boolean dir_has_elite_ocetags(char const *dirpath)
{
	if (!dirpath || !dirpath[0])
		return FALSE;
#ifdef _WIN32
	{
		char pattern[512];
		struct _finddata_t fd;
		intptr_t fh;
		snprintf(pattern, sizeof(pattern), "%s/bipd_elite_*.ocetags", dirpath);
		fh = _findfirst(pattern, &fd);
		if (fh != -1)
		{
			_findclose(fh);
			return TRUE;
		}
		return FALSE;
	}
#else
	{
		DIR *d = opendir(dirpath);
		struct dirent *ent;
		if (!d)
			return FALSE;
		while ((ent = readdir(d)) != NULL)
		{
			size_t len = strlen(ent->d_name);
			if (len > 19 &&
				strncmp(ent->d_name, "bipd_elite_", 11) == 0 &&
				strcmp(ent->d_name + len - 8, ".ocetags") == 0)
			{
				closedir(d);
				return TRUE;
			}
		}
		closedir(d);
		return FALSE;
	}
#endif
}

static boolean elite_ocetags_reachable(char const *shared_root)
{
	char cand[512];
	char const *dir = faber_hook_data_dir();

	snprintf(cand, sizeof(cand), "%s/cosmetics/elites", dir);
	if (dir_has_elite_ocetags(cand))
		return TRUE;
	snprintf(cand, sizeof(cand), "%s/cached_tags", dir);
	if (dir_has_elite_ocetags(cand))
		return TRUE;
	snprintf(cand, sizeof(cand), "%s/custom_tags", dir);
	if (dir_has_elite_ocetags(cand))
		return TRUE;
	if (shared_root && shared_root[0])
	{
		snprintf(cand, sizeof(cand), "%s/cosmetics/elites", shared_root);
		if (dir_has_elite_ocetags(cand))
			return TRUE;
		snprintf(cand, sizeof(cand), "%s/cached_tags", shared_root);
		if (dir_has_elite_ocetags(cand))
			return TRUE;
		snprintf(cand, sizeof(cand), "%s/custom_tags", shared_root);
		if (dir_has_elite_ocetags(cand))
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
	char local_flag[512];
	char shared_flag[512];
	char const *dir = faber_hook_data_dir();
	char const *shared_root = getenv("HALO_FORGE_SHARED_ROOT");
	char const *data_root = getenv("HALO_DATA_ROOT");
	int i;
	int got_std = 0, got_spec = 0;
	FILE *fp;

	ensure_dirs();
	snprintf(local_flag, sizeof(local_flag), "%s/cosmetics/elites/extracted_v1.flag", dir);
	shared_flag[0] = '\0';
	if (shared_root && shared_root[0])
		snprintf(shared_flag, sizeof(shared_flag), "%s/cosmetics/elites/extracted_v1.flag", shared_root);

	if (!force_retry &&
		(file_exists(local_flag) || (shared_flag[0] && file_exists(shared_flag))) &&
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
				snprintf(alt, sizeof(alt), "%s\\cached_tags\\xbox_cache\\%s", dir, s_donor_candidates[i]);
				if (file_exists(alt))
					snprintf(candidate, sizeof(candidate), "%s", alt);
			}
		}

		if (candidate[0])
		{
			if (!faber_hook_get_readable_donor_map_path(candidate, resolved, sizeof(resolved)))
				snprintf(resolved, sizeof(resolved), "%s", candidate);
		}
		else
		{
			faber_hook_get_readable_donor_map_path(s_donor_candidates[i], resolved, sizeof(resolved));
		}

		if (!resolved[0])
			continue;

		if (!got_std)
		{
			if (faber_hook_extract_tag_from_donor_map(
					resolved, BIPED_DEFINITION_TAG, FABER_ELITE_TAG_PATH, "Sangheili Elite"))
			{
				got_std = 1;
				snprintf(used_donor, sizeof(used_donor), "%s", s_donor_candidates[i]);
			}
		}
		if (!got_spec)
		{
			if (faber_hook_extract_tag_from_donor_map(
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
		fp = fopen(local_flag, "wb");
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
			bipd = faber_hook_resolve_engine_tag(BIPED_DEFINITION_TAG, path, NULL);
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

static long resolve_elite_fp_model_outside_render(void)
{
	if (!s_elite_fp_resolve_attempted)
	{
		long mod;

		s_elite_fp_resolve_attempted = TRUE;
		mod = tag_loaded(MODELS_GROUP_TAG, FABER_ELITE_FP_TAG_PATH);
		if (mod == NONE)
			mod = faber_hook_resolve_engine_tag((uint32_t)MODELS_GROUP_TAG, FABER_ELITE_FP_TAG_PATH, NULL);
		if (mod != NONE && model_port_ready_for_render(mod))
			s_cached_elite_fp_model = mod;
	}
	return s_cached_elite_fp_model;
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
	s_cached_elite_fp_model = NONE;
	s_elite_resolve_attempted[0] = FALSE;
	s_elite_resolve_attempted[1] = FALSE;
	s_elite_fp_resolve_attempted = FALSE;
	s_elite_bad_logged[0] = FALSE;
	s_elite_bad_logged[1] = FALSE;
	s_bone_map_cyborg_model[0] = NONE;
	s_bone_map_cyborg_model[1] = NONE;
	s_bone_map_built[0] = FALSE;
	s_bone_map_built[1] = FALSE;
	s_lobby_poll_ever_run = FALSE;
	s_last_lobby_csv[0] = '\0';

	if (game_time_menu_scene())
		return;

	{
		char aline[96];
		if (faber_hook_get_armor_line(aline, sizeof(aline)) && aline[0])
		{
			snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", aline);
			s_last_synced_cos_gen = faber_hook_cosmetics_generation();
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
	if (need_std || need_spec)
		resolve_elite_fp_model_outside_render();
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
		boolean want_specops = (s_profile_loadout.elite_preset == _elite_preset_specops);
		long cached = want_specops ? s_cached_specops_model : s_cached_elite_model;
		faber_armor_ensure_xbox_elites_extracted(FALSE);
		if (cached == NONE)
		{
			s_elite_resolve_attempted[0] = FALSE;
			s_elite_resolve_attempted[1] = FALSE;
		}
		if (s_cached_elite_fp_model == NONE)
			s_elite_fp_resolve_attempted = FALSE;
		if (game_in_progress() && !game_time_menu_scene())
		{
			resolve_elite_model_outside_render(want_specops);
			resolve_elite_fp_model_outside_render();
		}
	}

	n = faber_armor_append_profile_line(line, 0, sizeof(line));
	while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
		line[--n] = '\0';
	snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", line);
	faber_hook_set_local_armor(line);
	s_last_synced_cos_gen = faber_hook_cosmetics_generation();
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
		boolean want_specops = (s_profile_loadout.elite_preset == _elite_preset_specops);
		long cached = want_specops ? s_cached_specops_model : s_cached_elite_model;
		faber_armor_ensure_xbox_elites_extracted(FALSE);
		if (cached == NONE)
		{
			s_elite_resolve_attempted[0] = FALSE;
			s_elite_resolve_attempted[1] = FALSE;
		}
		if (s_cached_elite_fp_model == NONE)
			s_elite_fp_resolve_attempted = FALSE;
		if (game_in_progress() && !game_time_menu_scene())
		{
			resolve_elite_model_outside_render(want_specops);
			resolve_elite_fp_model_outside_render();
		}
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
	lp0 = local_player_get_player_index(0);
	if (player_idx == NONE)
	{
		player_idx = obj->object.owner_player_index;
		if (player_idx == NONE && lp0 != NONE)
		{
			struct player_datum *lp = player_try_and_get(lp0);
			if (lp && lp->dead_unit_index == object_index)
				player_idx = lp0;
		}
		if (player_idx == NONE && player_data != NULL)
		{
			long cand_idx;
			for (cand_idx = data_next_index(player_data, NONE);
				cand_idx != NONE;
				cand_idx = data_next_index(player_data, cand_idx))
			{
				struct player_datum *cand = player_try_and_get(cand_idx);
				if (cand && cand->dead_unit_index == object_index)
				{
					player_idx = cand_idx;
					break;
				}
			}
		}
		if (player_idx == NONE)
			return FALSE;
	}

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
		s_cached_elite_fp_model = NONE;
		s_elite_resolve_attempted[0] = FALSE;
		s_elite_resolve_attempted[1] = FALSE;
		s_elite_fp_resolve_attempted = FALSE;
		s_elite_bad_logged[0] = FALSE;
		s_elite_bad_logged[1] = FALSE;
		s_bone_map_cyborg_model[0] = NONE;
		s_bone_map_cyborg_model[1] = NONE;
		s_bone_map_built[0] = FALSE;
		s_bone_map_built[1] = FALSE;
	}
	(void)cyborg_model_idx;

	/* Never call faber_hook_resolve_engine_tag() mid-render; use pre-resolved cache or native resident tag only. */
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

static boolean ci_contains(char const *haystack, char const *needle)
{
	size_t nlen, i;

	if (!haystack || !needle || !needle[0])
		return FALSE;
	nlen = strlen(needle);
	for (; *haystack; haystack++)
	{
		for (i = 0; i < nlen && haystack[i]; i++)
		{
			if (tolower((unsigned char)haystack[i]) != tolower((unsigned char)needle[i]))
				break;
		}
		if (i == nlen)
			return TRUE;
	}
	return FALSE;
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
	if (ci_contains(elite_bone, "l horselink")) return find_cyborg_bone_match(cyborg_m, "bip01 l calf");
	if (ci_contains(elite_bone, "r horselink")) return find_cyborg_bone_match(cyborg_m, "bip01 r calf");
	if (ci_contains(elite_bone, "neck1"))       return find_cyborg_bone_match(cyborg_m, "bip01 neck");
	if (ci_contains(elite_bone, "mandible"))    return find_cyborg_bone_match(cyborg_m, "bip01 head");
	return 0;
}

static short find_model_node_ci(struct model const *m, char const *name)
{
	struct model_node const *nodes;
	short i;

	if (!m || !name || m->nodes.count <= 0)
		return NONE;
	nodes = (struct model_node const *)m->nodes.address;
	if (!nodes)
		return NONE;
	for (i = 0; i < (short)m->nodes.count; i++)
	{
		if (_stricmp(nodes[i].name, name) == 0)
			return i;
	}
	return NONE;
}

static void build_bone_remap_if_needed(short which, long elite_model_idx, long cyborg_model_idx)
{
	struct model const *em, *cm;
	struct model_node const *enodes;
	struct model_node const *cnodes;
	short *map_arr;
	short i;

	if ((s_bone_map_built[which] && s_bone_map_cyborg_model[which] == cyborg_model_idx) ||
		elite_model_idx == NONE || cyborg_model_idx == NONE)
		return;
	em = (struct model const *)tag_get(MODELS_GROUP_TAG, elite_model_idx);
	cm = (struct model const *)tag_get(MODELS_GROUP_TAG, cyborg_model_idx);
	if (!em || !cm || em->nodes.count <= 0 || cm->nodes.count <= 0)
		return;
	enodes = (struct model_node const *)em->nodes.address;
	cnodes = (struct model_node const *)cm->nodes.address;
	if (!enodes || !cnodes)
		return;
	map_arr = (which == 0) ? s_elite_to_cyborg_bone : s_specops_to_cyborg_bone;
	for (i = 0; i < MAXIMUM_NODES_PER_MODEL; i++)
	{
		if (i < (short)em->nodes.count)
		{
			short cb = find_cyborg_bone_match(cm, enodes[i].name);
			cb = (short)PIN(cb, 0, (short)(cm->nodes.count - 1));
			map_arr[i] = cb;
			if (enodes[i].runtime_default_inverse_matrix.scale > 0.0001f &&
				cnodes[cb].runtime_default_inverse_matrix.scale > 0.0001f)
			{
				real_matrix4x3 elite_rest;
				matrix4x3_inverse(&enodes[i].runtime_default_inverse_matrix, &elite_rest);
				matrix4x3_multiply(&cnodes[cb].runtime_default_inverse_matrix, &elite_rest, &s_elite_rel_mat[which][i]);
			}
			else
			{
				matrix4x3_identity(&s_elite_rel_mat[which][i]);
			}
		}
		else
		{
			map_arr[i] = 0;
			matrix4x3_identity(&s_elite_rel_mat[which][i]);
		}
	}
	s_bone_map_built[which] = TRUE;
	s_bone_map_cyborg_model[which] = cyborg_model_idx;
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
		boolean team_game = game_engine_has_teams() && !faber_hook_firefight_active();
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
					short parent = enodes ? enodes[i].parent_node_index : NONE;
					if (src_mats[cb].scale < 0.05f)
					{
						/* First-person folded upper-body bone: keep collapsed at waist fold point */
						dst_mats[i] = src_mats[cb];
					}
					else
					{
						real_matrix4x3 tmp;
						matrix4x3_multiply(&src_mats[cb], &s_elite_rel_mat[which][i], &tmp);
						dst_mats[i] = tmp;
						if (parent >= 0 && parent < i && enodes && dst_mats[parent].scale >= 0.05f)
						{
							matrix4x3_transform_point(
								&dst_mats[parent],
								&enodes[i].default_translation,
								&dst_mats[i].position);
						}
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

boolean faber_armor_apply_unit_colors(
	long object_index,
	real_rgb_color const *base_colors,
	real_rgb_color *out_color_scratch)
{
	struct faber_armor_loadout lo;
	boolean team_game;

	if (!out_color_scratch)
		return FALSE;
	faber_armor_initialize();
	if (!resolve_unit_loadout(object_index, &lo))
		return FALSE;

	team_game = game_engine_has_teams() && !faber_hook_firefight_active();
	if (base_colors)
		csmemcpy(out_color_scratch, base_colors, sizeof(real_rgb_color) * 4);
	else
		csmemset(out_color_scratch, 0, sizeof(real_rgb_color) * 4);
	if (!team_game)
		out_color_scratch[0] = player_profile_get_rgb_color((long)lo.primary_color);
	out_color_scratch[1] = player_profile_get_rgb_color((long)lo.secondary_color);
	out_color_scratch[2] = player_profile_get_rgb_color((long)lo.visor_color);
	return TRUE;
}

long faber_armor_get_custom_fp_hands_model(long object_index)
{
	struct faber_armor_loadout lo;

	faber_armor_initialize();
	if (!resolve_unit_loadout(object_index, &lo) || lo.species != _faber_species_elite)
		return NONE;
	if (s_cached_map_scenario != global_scenario_index)
	{
		s_cached_map_scenario = global_scenario_index;
		s_cached_elite_model = NONE;
		s_cached_specops_model = NONE;
		s_cached_elite_fp_model = NONE;
		s_elite_resolve_attempted[0] = FALSE;
		s_elite_resolve_attempted[1] = FALSE;
		s_elite_fp_resolve_attempted = FALSE;
		s_elite_bad_logged[0] = FALSE;
		s_elite_bad_logged[1] = FALSE;
		s_bone_map_cyborg_model[0] = NONE;
		s_bone_map_cyborg_model[1] = NONE;
		s_bone_map_built[0] = FALSE;
		s_bone_map_built[1] = FALSE;
	}
	if (s_cached_elite_fp_model == NONE)
	{
		long mod = tag_loaded(MODELS_GROUP_TAG, FABER_ELITE_FP_TAG_PATH);
		if (mod != NONE && model_port_ready_for_render(mod))
			s_cached_elite_fp_model = mod;
	}
	return (s_cached_elite_fp_model != NONE && model_port_ready_for_render(s_cached_elite_fp_model)) ?
		s_cached_elite_fp_model : NONE;
}

boolean faber_armor_fp_hands_override(
	long object_index,
	long base_hands_model,
	void const *base_hands_nodes,
	long *in_out_model_index,
	real *in_out_lod_pixels,
	char const **in_out_region_perms,
	real_rgb_color const **in_out_colors,
	void const **in_out_node_matrices,
	char *out_region_scratch,
	real_rgb_color *out_color_scratch,
	void *out_node_scratch)
{
	struct faber_armor_loadout lo;
	long elite_mod;
	struct model const *em;
	struct model const *hm;
	struct model_node const *enodes;
	real_matrix4x3 const *fp_mats;
	real_matrix4x3 *dst_mats;
	real_matrix4x3 R_x90;
	real_matrix4x3 R_x180;
	real_matrix4x3 R_id;
	real_matrix4x3 tucked;
	short fp_root, fp_l_up, fp_r_up, fp_l_fore, fp_r_fore, fp_l_wrist, fp_r_wrist;
	short i;

	if (!base_hands_nodes || !in_out_model_index || !in_out_lod_pixels ||
		!in_out_region_perms || !in_out_colors || !in_out_node_matrices ||
		!out_region_scratch || !out_color_scratch || !out_node_scratch)
		return FALSE;
	faber_armor_initialize();
	if (!resolve_unit_loadout(object_index, &lo) || lo.species != _faber_species_elite)
		return FALSE;

	elite_mod = resolve_elite_model_for_current_map(lo.elite_preset == _elite_preset_specops, NONE);
	if (elite_mod == NONE || !model_port_ready_for_render(elite_mod) || base_hands_model == NONE)
		return FALSE;

	em = (struct model const *)tag_get(MODELS_GROUP_TAG, elite_mod);
	hm = (struct model const *)tag_get(MODELS_GROUP_TAG, base_hands_model);
	if (!em || !hm || em->nodes.count <= 0 || em->nodes.count > MAXIMUM_NODES_PER_MODEL)
		return FALSE;
	enodes = (struct model_node const *)em->nodes.address;
	if (!enodes)
		return FALSE;

	fp_root = find_model_node_ci(hm, "frame bone24");
	if (fp_root == NONE)
		fp_root = 0;
	fp_l_up = find_model_node_ci(hm, "frame l upperarm");
	fp_r_up = find_model_node_ci(hm, "frame r upperarm");
	fp_l_fore = find_model_node_ci(hm, "frame l forearm");
	fp_r_fore = find_model_node_ci(hm, "frame r forearm");
	fp_l_wrist = find_model_node_ci(hm, "frame l wriste");
	if (fp_l_wrist == NONE)
		fp_l_wrist = find_model_node_ci(hm, "frame l wrist");
	fp_r_wrist = find_model_node_ci(hm, "frame r wriste");
	if (fp_r_wrist == NONE)
		fp_r_wrist = find_model_node_ci(hm, "frame r wrist");
	if (fp_l_fore == NONE || fp_r_fore == NONE || fp_l_wrist == NONE || fp_r_wrist == NONE)
		return FALSE;

	fp_mats = (real_matrix4x3 const *)base_hands_nodes;
	dst_mats = (real_matrix4x3 *)out_node_scratch;

	csmemset(&R_x90, 0, sizeof(R_x90));
	R_x90.scale = 1.0f;
	R_x90.forward.i = 1.0f;
	R_x90.left.k = -1.0f;
	R_x90.up.j = 1.0f;

	csmemset(&R_x180, 0, sizeof(R_x180));
	R_x180.scale = 1.0f;
	R_x180.forward.i = 1.0f;
	R_x180.left.j = -1.0f;
	R_x180.up.k = -1.0f;

	matrix4x3_identity(&R_id);

	tucked = fp_mats[fp_root];
	tucked.position.x -= fp_mats[fp_root].forward.i * 0.14f;
	tucked.position.y -= fp_mats[fp_root].forward.j * 0.14f;
	tucked.position.z -= fp_mats[fp_root].forward.k * 0.14f;
	tucked.scale = 0.001f;

	for (i = 0; i < (short)em->nodes.count; i++)
	{
		dst_mats[i] = tucked;
		if (fp_l_up != NONE && _stricmp(enodes[i].name, "bip01 l upperarm") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_l_up], &R_x90, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_l_up].scale * 0.77f;
		}
		else if (fp_r_up != NONE && _stricmp(enodes[i].name, "bip01 r upperarm") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_r_up], &R_x90, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_r_up].scale * 0.77f;
		}
		else if (_stricmp(enodes[i].name, "bip01 l forearm") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_l_fore], &R_x90, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_l_fore].scale * 0.77f;
		}
		else if (_stricmp(enodes[i].name, "bip01 r forearm") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_r_fore], &R_x90, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_r_fore].scale * 0.77f;
		}
		else if (_stricmp(enodes[i].name, "bip01 l hand") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_l_wrist], &R_x180, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_l_wrist].scale * 0.77f;
		}
		else if (_stricmp(enodes[i].name, "bip01 r hand") == 0)
		{
			matrix4x3_multiply(&fp_mats[fp_r_wrist], &R_id, &dst_mats[i]);
			dst_mats[i].scale = fp_mats[fp_r_wrist].scale * 0.77f;
		}
	}

	csmemset(out_region_scratch, (char)NONE, MAXIMUM_REGIONS_PER_OBJECT);
	if (em->regions.count > 0 && em->regions.address)
	{
		struct model_region const *regs = (struct model_region const *)em->regions.address;
		short rcnt = (short)MIN((long)em->regions.count, (long)MAXIMUM_REGIONS_PER_OBJECT);
		for (i = 0; i < rcnt; i++)
		{
			if (_stricmp(regs[i].name, "arms") == 0 && regs[i].permutations.count > 0)
				out_region_scratch[i] = (char)PIN((int)lo.region_perms[0], 0, (int)regs[i].permutations.count - 1);
		}
	}

	faber_armor_apply_unit_colors(object_index, *in_out_colors, out_color_scratch);
	*in_out_colors = out_color_scratch;
	*in_out_model_index = elite_mod;
	*in_out_lod_pixels = 1000.0f;
	*in_out_region_perms = out_region_scratch;
	*in_out_node_matrices = dst_mats;
	return TRUE;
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
	static unsigned long s_last_local_poll_ms = 0;
	unsigned long cos_gen = faber_hook_cosmetics_generation();
	unsigned long now_ms = system_milliseconds();
	char lobby_resp[4096];

	/* 1. Sync local ARMOR: line whenever FaberLive/cosmetics generation updates,
	   or poll periodically if local armor hasn't activated yet (late cosmetics.txt / Lite DLL) */
	if (cos_gen != s_last_synced_cos_gen ||
		(!s_local_armor_active && (s_last_local_poll_ms == 0 || (now_ms - s_last_local_poll_ms) >= 500u)))
	{
		char aline[96];
		s_last_synced_cos_gen = cos_gen;
		s_last_local_poll_ms = now_ms ? now_ms : 1u;
		aline[0] = '\0';
		if (faber_hook_get_armor_line(aline, sizeof(aline)) && aline[0])
		{
			if (strcmp(aline, s_last_synced_armor_line) != 0 || !s_local_armor_active)
			{
				snprintf(s_last_synced_armor_line, sizeof(s_last_synced_armor_line), "%s", aline);
				faber_armor_load_profile_line(aline);
			}
		}
	}

	/* 2. Drain any completed async peer lobby armor fetch */
	if (faber_hook_drain_lobby_armor(lobby_resp, sizeof(lobby_resp)) && lobby_resp[0])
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
			faber_hook_request_lobby_armor(csv);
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
