/*
OPENFORGE_VARIANTS.C

In-memory Variant cloning registry and trait mutators for OpenForge.
*/

#include "openforge_variants.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct openforge_variant_entry s_variants[OPENFORGE_MAX_VARIANTS];
static int s_variant_count = 0;

void openforge_variants_clear(void)
{
	memset(s_variants, 0, sizeof(s_variants));
	s_variant_count = 0;
}

int openforge_variants_count(void)
{
	return s_variant_count;
}

struct openforge_variant_entry const *openforge_variants_get(int index)
{
	if (index < 0 || index >= s_variant_count || !s_variants[index].active)
		return NULL;
	return &s_variants[index];
}

struct openforge_variant_entry *openforge_variants_get_mut(int index)
{
	if (index < 0 || index >= s_variant_count || !s_variants[index].active)
		return NULL;
	return &s_variants[index];
}

int openforge_variants_find_by_name(char const *name)
{
	int i;

	if (!name || !name[0])
		return -1;
	for (i = 0; i < s_variant_count; i++)
	{
		if (s_variants[i].active && _stricmp(s_variants[i].name, name) == 0)
			return i;
	}
	return -1;
}

static void build_default_variant_name(char const *tag_path, char *out_name, size_t out_sz)
{
	char const *leaf = tag_path ? strrchr(tag_path, '\\') : NULL;
	char base[48];
	int num = 1;

	if (!leaf)
		leaf = tag_path ? strrchr(tag_path, '/') : NULL;
	leaf = leaf ? (leaf + 1) : (tag_path ? tag_path : "variant");
	snprintf(base, sizeof(base), "%s", leaf);
	for (;;)
	{
		snprintf(out_name, out_sz, "%s Variant %d", base, num);
		if (openforge_variants_find_by_name(out_name) < 0 || num > 999)
			break;
		num++;
	}
}

int openforge_variants_create_from_source(
	char const *optional_name,
	uint32_t group_tag,
	char const *source_tag_path,
	uint8_t source_cache_id,
	float initial_scale,
	int *out_index)
{
	struct openforge_variant_entry *v;
	char name_buf[64];

	if (!source_tag_path || !source_tag_path[0] || s_variant_count >= OPENFORGE_MAX_VARIANTS)
		return 0;
	if (optional_name && optional_name[0])
	{
		int dup = 2;
		snprintf(name_buf, sizeof(name_buf), "%s", optional_name);
		while (openforge_variants_find_by_name(name_buf) >= 0 && dup <= 999)
		{
			snprintf(name_buf, sizeof(name_buf), "%.56s_%d", optional_name, dup++);
		}
	}
	else
		build_default_variant_name(source_tag_path, name_buf, sizeof(name_buf));

	v = &s_variants[s_variant_count];
	memset(v, 0, sizeof(*v));
	v->active = 1;
	snprintf(v->name, sizeof(v->name), "%s", name_buf);
	v->source_group_tag = group_tag;
	snprintf(v->source_tag_path, sizeof(v->source_tag_path), "%s", source_tag_path);
	v->source_cache_id = source_cache_id;
	v->scale = initial_scale > 0.05f ? initial_scale : 1.0f;
	v->health_mult = 1.0f;
	v->shield_mult = 1.0f;
	v->speed_mult = 1.0f;
	v->damage_mult = 1.0f;
	v->respawn_seconds = -1;
	v->color_perm = 0;
	v->physics_mode = _openforge_phys_normal;

	v->projectile_path[0] = '\0';
	v->fire_rate_mult = 1.0f;
	v->mag_mult = 1.0f;
	v->ammo_mult = 1.0f;
	v->spread_mult = 1.0f;
	v->zoom_levels = -1;
	v->zoom_min = 2.0f;
	v->zoom_max = 8.0f;
	v->pack_a_punch_linked = 0;
	v->turret_weapon_path[0] = '\0';
	v->accel_mult = 1.0f;
	v->gravity_mult = 1.0f;
	v->seats_mode = 0;
	v->player_speed_mult = 1.0f;
	v->jump_mult = 1.0f;
	v->light_intensity_mult = 1.0f;
	v->tint_rgb[0] = 1.0f;
	v->tint_rgb[1] = 1.0f;
	v->tint_rgb[2] = 1.0f;

	if (out_index)
		*out_index = s_variant_count;
	s_variant_count++;
	return 1;
}

int openforge_variants_rename(int index, char const *new_name)
{
	struct openforge_variant_entry *v = openforge_variants_get_mut(index);

	if (!v || !new_name || !new_name[0])
		return 0;
	snprintf(v->name, sizeof(v->name), "%s", new_name);
	return 1;
}

static float step_clamped_mult(float val, int dir, float step, float lo, float hi)
{
	val += (float)dir * step;
	if (val < lo) val = hi;
	if (val > hi) val = lo;
	return val;
}

void openforge_variants_cycle_trait(int index, int trait_id, int dir)
{
	struct openforge_variant_entry *v = openforge_variants_get_mut(index);

	if (!v || dir == 0)
		return;
	switch (trait_id)
	{
	case 0: v->scale = step_clamped_mult(v->scale, dir, 0.25f, 0.25f, 4.0f); break;
	case 1: v->health_mult = step_clamped_mult(v->health_mult, dir, 0.5f, 0.5f, 5.0f); break;
	case 2: v->shield_mult = step_clamped_mult(v->shield_mult, dir, 0.5f, 0.5f, 5.0f); break;
	case 3: v->speed_mult = step_clamped_mult(v->speed_mult, dir, 0.25f, 0.5f, 2.5f); break;
	case 4: v->damage_mult = step_clamped_mult(v->damage_mult, dir, 0.25f, 0.5f, 4.0f); break;
	case 5: v->physics_mode = (uint8_t)((v->physics_mode + (dir > 0 ? 1 : 2)) % 3); break;
	case 6: v->fire_rate_mult = step_clamped_mult(v->fire_rate_mult, dir, 0.25f, 0.25f, 5.0f); break;
	case 7: v->mag_mult = step_clamped_mult(v->mag_mult, dir, 0.25f, 0.5f, 5.0f); break;
	case 8: v->ammo_mult = step_clamped_mult(v->ammo_mult, dir, 0.5f, 0.5f, 10.0f); break;
	case 9: v->spread_mult = step_clamped_mult(v->spread_mult, dir, 0.25f, 0.0f, 4.0f); break;
	case 10:
		v->zoom_levels = (int16_t)(v->zoom_levels + dir);
		if (v->zoom_levels < -1) v->zoom_levels = 4;
		if (v->zoom_levels > 4) v->zoom_levels = -1;
		break;
	case 11: v->zoom_min = step_clamped_mult(v->zoom_min, dir, 0.5f, 1.0f, 12.0f); break;
	case 12: v->zoom_max = step_clamped_mult(v->zoom_max, dir, 1.0f, 1.0f, 24.0f); break;
	case 13: v->pack_a_punch_linked = !v->pack_a_punch_linked; break;
	case 14: v->accel_mult = step_clamped_mult(v->accel_mult, dir, 0.25f, 0.25f, 4.0f); break;
	case 15: v->gravity_mult = step_clamped_mult(v->gravity_mult, dir, 0.25f, 0.1f, 3.0f); break;
	case 16: v->seats_mode = (uint8_t)((v->seats_mode + (dir > 0 ? 1 : 2)) % 3); break;
	case 17: v->player_speed_mult = step_clamped_mult(v->player_speed_mult, dir, 0.1f, 0.5f, 2.5f); break;
	case 18: v->jump_mult = step_clamped_mult(v->jump_mult, dir, 0.1f, 0.5f, 3.0f); break;
	case 19: v->light_intensity_mult = step_clamped_mult(v->light_intensity_mult, dir, 0.25f, 0.1f, 4.0f); break;
	case 20:
	{
		static short const s_respawns[10] = { -1, 0, 5, 10, 15, 30, 45, 60, 90, 120 };
		int ri, cur_i = 0;
		for (ri = 0; ri < 10; ri++)
		{
			if (s_respawns[ri] == v->respawn_seconds)
			{
				cur_i = ri;
				break;
			}
		}
		cur_i = (cur_i + (dir > 0 ? 1 : 9)) % 10;
		v->respawn_seconds = s_respawns[cur_i];
		break;
	}
	default: break;
	}
}
