/*
 * FABER_ARMOR.H
 *
 * Modular Armor Hall (8 native mod2 region slots + 2-Color Primary/Secondary
 * + Visor/Plasma glow), starter armor presets, open .ocetags community packs,
 * and automatic first-load Xbox Sangheili Elite extraction (Minor, Major,
 * Commander/Zealot, SpecOps, Custom) with 100% vanilla OpenCE cross-play safety.
 */
#ifndef __FABER_ARMOR_H
#define __FABER_ARMOR_H
#pragma once

#include "cseries/cseries.h"
#include "math/real_math.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FABER_ARMOR_REGION_SLOTS 8
#define FABER_VISOR_STYLE_COUNT 16
#define FABER_ARMOR_FX_COUNT 16

enum faber_armor_species
{
	_faber_species_spartan = 0,
	_faber_species_elite = 1,
	FABER_SPECIES_COUNT = 2
};

enum faber_elite_preset
{
	_elite_preset_minor = 0,
	_elite_preset_major = 1,
	_elite_preset_commander = 2,
	_elite_preset_specops = 3,
	_elite_preset_custom = 4,
	FABER_ELITE_PRESET_COUNT = 5
};

enum faber_spartan_preset
{
	_spartan_preset_mk5_standard = 0,
	_spartan_preset_odst_drop = 1,
	_spartan_preset_cqb_breacher = 2,
	_spartan_preset_recon_stealth = 3,
	_spartan_preset_legendary_cmdr = 4,
	FABER_SPARTAN_PRESET_COUNT = 5
};

struct faber_armor_loadout
{
	byte species;                           /* 0=Spartan-II, 1=Sangheili Elite */
	byte elite_preset;                      /* 0=Minor, 1=Major, 2=Commander/Zealot, 3=SpecOps, 4=Custom */
	byte spartan_preset;                    /* 0..4 starter/unlockable Spartan preset */
	byte region_perms[FABER_ARMOR_REGION_SLOTS]; /* 8 mod2 region permutation indices */
	byte primary_color;                     /* 0..17 */
	byte secondary_color;                   /* 0..17 */
	byte visor_color;                       /* 0..17 */
	byte visor_style;                       /* 0..15 FaberOnline Season 2 metallic visor style */
	byte armor_fx;                          /* 0..15 FaberOnline Mythic Armor Effect */
	char custom_pack_id[32];                /* Optional community .ocetags pack ID */
};

void faber_armor_initialize(void);
void faber_armor_on_map_load(void);
void faber_armor_tick_sync(void);
boolean faber_armor_has_active_local_loadout(void);
void faber_armor_get_loadout(long profile_index, struct faber_armor_loadout *out_loadout);
void faber_armor_set_loadout(long profile_index, struct faber_armor_loadout const *loadout);
void faber_armor_apply_elite_preset(struct faber_armor_loadout *loadout, short preset);
void faber_armor_apply_spartan_preset(struct faber_armor_loadout *loadout, short preset);

/* Xbox Elite first-load extraction from stock campaign donor maps (b40/a30/a10/...) */
boolean faber_armor_xbox_elites_ready(void);
boolean faber_armor_ensure_xbox_elites_extracted(boolean force_retry);
char const *faber_armor_xbox_status_text(void);

/* Unlock verification for Spartan presets & Elite ranks */
boolean faber_armor_spartan_slot_unlocked(long profile_index, short slot_idx, short perm_idx, char *out_req, size_t req_sz);
boolean faber_armor_elite_preset_unlocked(long profile_index, short preset_idx, char *out_req, size_t req_sz);

/* Profile serialization helpers */
void faber_armor_load_profile_line(char const *line);
void faber_armor_reset_profile_state(void);
size_t faber_armor_append_profile_line(char *buf, size_t pos, size_t cap);
size_t faber_armor_append_json(struct faber_armor_loadout const *lo, char *buf, size_t pos, size_t cap);

/* Biped spawn & OpenCE-compatible client-side render-time substitution hooks */
long faber_armor_resolve_spawn_biped_tag(long player_index, long default_biped_tag);
void faber_armor_render_override(
	long object_index,
	long *in_out_model_index,
	byte const **in_out_region_perms,
	real_rgb_color const **in_out_colors,
	void const **in_out_node_matrices,
	byte *out_region_scratch,
	real_rgb_color *out_color_scratch,
	void *out_node_scratch);
long faber_armor_get_custom_fp_hands_model(long object_index);
boolean faber_armor_apply_unit_colors(
	long object_index,
	real_rgb_color const *base_colors,
	real_rgb_color *out_color_scratch);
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
	void *out_node_scratch);

/* UI labels for Armor Hall */
char const *faber_armor_slot_name(short species, short slot_idx);
char const *faber_armor_perm_name(short species, short slot_idx, short perm_idx);
char const *faber_armor_elite_preset_name(short preset_idx);
short faber_armor_perm_count(short species, short slot_idx);

/* Remote peer cosmetic cache keyed by uppercase player name / player_id */
void faber_armor_set_peer_cosmetics(char const *player_name, struct faber_armor_loadout const *loadout);

#ifdef __cplusplus
}
#endif

#endif /* __FABER_ARMOR_H */
