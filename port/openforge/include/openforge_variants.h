/*
OPENFORGE_VARIANTS.H

Duplicate & Rename Variant cloning system for OpenForge.
Allows creators to duplicate any existing placed object or palette entry into
a custom-named variant with overridden physical/gameplay traits that bake
natively into cloned Halo tags on export.
*/

#ifndef OPENFORGE_VARIANTS_H
#define OPENFORGE_VARIANTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_VARIANTS 128

enum openforge_variant_physics
{
	_openforge_phys_normal = 0,
	_openforge_phys_fixed = 1,
	_openforge_phys_phased = 2
};

struct openforge_variant_entry
{
	int active;
	char name[64];
	uint32_t source_group_tag;
	char source_tag_path[256];
	uint8_t source_cache_id;
	float scale;
	float health_mult;
	float shield_mult;
	float speed_mult;
	float damage_mult;
	int16_t respawn_seconds;
	uint8_t color_perm;
	uint8_t physics_mode;

	/* v1.9.0 Sandbox Weapon / Vehicle / Physics / Biped / Light Tuner Fields */
	char projectile_path[128];
	float fire_rate_mult;
	float mag_mult;
	float ammo_mult;
	float spread_mult;
	int16_t zoom_levels;
	float zoom_min;
	float zoom_max;
	uint8_t pack_a_punch_linked;
	char turret_weapon_path[128];
	float accel_mult;
	float gravity_mult;
	uint8_t seats_mode; /* 0=Normal, 1=Driver Only, 2=Lock Gunner */
	float player_speed_mult;
	float jump_mult;
	float light_intensity_mult;
	float tint_rgb[3];
};

void openforge_variants_clear(void);
int openforge_variants_count(void);
struct openforge_variant_entry const *openforge_variants_get(int index);
struct openforge_variant_entry *openforge_variants_get_mut(int index);
int openforge_variants_find_by_name(char const *name);

int openforge_variants_create_from_source(
	char const *optional_name,
	uint32_t group_tag,
	char const *source_tag_path,
	uint8_t source_cache_id,
	float initial_scale,
	int *out_index);

int openforge_variants_rename(int index, char const *new_name);
void openforge_variants_cycle_trait(int index, int trait_id, int dir);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_VARIANTS_H */
