/*
OPENFORGE_BAKER.C

Format-preserving vanilla map baker, variant tag cloner, live budget
telemetry, atomic .tmp -> .bak1..3 swap, companion .ofproj writer, and CLI
--openforge-bake-test verifier.
*/

#include "cseries.h"
#include "errors.h"
#include "tag_files/tag_groups.h"
#include "objects/object_definitions.h"
#include "objects/damage_resistances.h"
#include "physics/collision_model_definitions.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "sound/sound_definitions.h"
#include "memory/data.h"
#include "cache/cache_files.h"
#include "cache_file_formats.h"
#include "custom_edition_cache.h"
#include "openforge_version.h"
#include "openforge_variants.h"
#include "openforge_cache_builder.h"
#include "openforge_xbox_to_ce.h"
#include "openforge_baker.h"
#include "openforge_env_studio.h"
#include "openforge_mission.h"
#include "openforge_stock_mission.h"
#include "openforge_hs_gen.h"
#include "openforge_audio_import.h"
#include "openforge_packs.h"
#include "openforge_tools.h"
#include "openforge_preflight.h"
#include "openforge_engine.h"
#include "openforge_ui_panels.h"
#include "openforge_mcc_hud_fix.h"
#include "openforge_stock_index.h"
#include "openforge_tag_gc.h"

#include <math.h>

#include <ctype.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef remove
#undef rename
#undef _mkdir
#undef _rmdir
#undef malloc
#undef calloc
#undef realloc
#undef free

#define OF_CE_TAG_BASE 0x40440000UL

/* Exported by openforge_cache_builder.c */
extern int32_t openforge_cb_clone_tag(
	uint8_t **io_buf,
	uint32_t *io_size,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *source_tag_path,
	char const *new_tag_name,
	uint32_t *out_def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr);

extern char const *mcc_cache_level_name(void);
extern char const *openforge_host_command_line(void);
extern int g_forge_session_enabled;
extern int forge_map_settings_save_lines(char *text, unsigned long text_size);
extern int forge_volumes_save_lines(char *text, unsigned long text_size);
extern int forge_ai_routes_save_lines(char *text, unsigned long text_size);
extern int forge_sections_count(void);

static char s_baker_last_error[512];

char const *openforge_baker_last_error(void)
{
	return s_baker_last_error;
}

/* ---------- little-endian helpers */

static uint16_t b_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t b_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t b_rs32(void const *p)
{
	return (int32_t)b_r32(p);
}

static float b_rf32(void const *p)
{
	uint32_t u = b_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void b_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void b_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void b_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	b_w32(p, u);
}

/* ---------- file utilities */

static int of_read_entire_file(char const *path, uint8_t **out_data, uint32_t *out_size)
{
	FILE *f;
	long sz;
	uint8_t *buf;

	*out_data = NULL;
	*out_size = 0;
	if (!path || !path[0])
		return 0;
	f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0x800L || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	buf = (uint8_t *)malloc((size_t)sz);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
	{
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);
	*out_data = buf;
	*out_size = (uint32_t)sz;
	return 1;
}

static void of_rotate_backups(char const *dst_path)
{
	char b1[560], b2[560], b3[560];
	snprintf(b1, sizeof(b1), "%s.bak1", dst_path);
	snprintf(b2, sizeof(b2), "%s.bak2", dst_path);
	snprintf(b3, sizeof(b3), "%s.bak3", dst_path);
	remove(b3);
	rename(b2, b3);
	rename(b1, b2);
	rename(dst_path, b1);
}

static int of_atomic_write_with_backups(char const *dst_path, uint8_t const *data, uint32_t size)
{
	char tmp_path[560];
	FILE *f;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
	f = fopen(tmp_path, "wb");
	if (!f)
		return 0;
	if (fwrite(data, 1, size, f) != size)
	{
		fclose(f);
		remove(tmp_path);
		return 0;
	}
	fclose(f);

	of_rotate_backups(dst_path);
	if (rename(tmp_path, dst_path) != 0)
	{
		remove(tmp_path);
		return 0;
	}
	return 1;
}

static void of_write_ofproj(
	char const *dst_map_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits)
{
	char proj_path[560];
	char *dot;
	FILE *f;
	int32_t i;

	snprintf(proj_path, sizeof(proj_path), "%s", dst_map_path);
	dot = strrchr(proj_path, '.');
	if (dot)
		snprintf(dot, sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
	else
		strncat(proj_path, ".ofproj", sizeof(proj_path) - strlen(proj_path) - 1);

	f = fopen(proj_path, "wb");
	if (!f)
		return;
	fprintf(f, "[OpenForge Project]\r\nversion=%s\r\nmap=%s\r\nbase=%s\r\nplaced=%d\r\nvariants=%d\r\n",
		OPENFORGE_VERSION_STRING,
		output_map_name ? output_map_name : "",
		src_map_path ? src_map_path : "",
		edits ? (int)edits->placed_object_count : 0,
		openforge_variants_count());
	if (edits)
	{
		for (i = 0; i < edits->placed_object_count; i++)
		{
			struct forge_placed_object_entry const *po = &edits->placed_objects[i];
			if (!po->active && !po->tag_path[0])
				continue;
			fprintf(f, "OBJECT|0x%08lX|%s|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d\r\n",
				(unsigned long)po->group_tag, po->tag_path,
				po->x, po->y, po->z, po->yaw, po->pitch, po->roll, (int)po->team_index);
		}
		for (i = 0; i < edits->ai_actor_count; i++)
		{
			fprintf(f, "%s|%s|%s\r\n",
				edits->ai_actors[i].group_tag == 'weap' ? "AI_WEAPON" : "AI_ACTOR",
				edits->ai_actors[i].map, edits->ai_actors[i].path);
		}
		if (edits->ai_spawns_edited || edits->ai_spawn_count > 0)
		{
			fprintf(f, "AI_SPAWNS_SAVED|%d\r\n", (int)edits->replace_ai_spawns);
			for (i = 0; i < edits->ai_spawn_count; i++)
			{
				struct forge_ai_spawn_entry const *ai = &edits->ai_spawns[i];
				if (!ai->active || !ai->actor_variant_path[0])
					continue;
				fprintf(f,
					"AI_SPAWN|%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%d|%d|%u|%d|%d|%d|%d|%s|%s|fx=%d|ck=%d|ht=%d|gl=%d|gn=%d|gw=%d|gs=%d|gf=%d|ga=%d\r\n",
					ai->x, ai->y, ai->z, ai->yaw,
					(int)ai->team, (int)ai->unit_count,
					(int)ai->respawn_alive, (int)ai->respawn_delay_seconds, (int)ai->respawn_total,
					(unsigned)ai->gametype_flags,
					(int)ai->encounter_index, (int)ai->squad_index, (int)ai->location_index, (int)ai->detached,
					ai->actor_variant_path, ai->weapon_path, (int)ai->spawn_effect, (int)ai->cloaked,
					(int)ai->hover_height, (int)ai->goal, (int)ai->goal_link, (int)ai->goal_who, (int)ai->goal_start,
					(int)ai->goal_follow, (int)ai->goal_alert);
			}
		}
		if (edits->replace_player_spawns)
		{
			fprintf(f, "PLAYER_SPAWNS_SAVED\r\n");
			for (i = 0; i < edits->player_spawn_count; i++)
			{
				struct forge_player_spawn_entry const *sp = &edits->player_spawns[i];
				fprintf(f, "PLAYER_SPAWN|%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%d|%d|%d\r\n",
					sp->x, sp->y, sp->z, sp->yaw,
					(int)sp->team_index, (int)sp->bsp_index,
					(int)sp->type0, (int)sp->type1, (int)sp->type2, (int)sp->type3);
			}
		}
		if (edits->replace_netgame_flags)
		{
			fprintf(f, "NETGAME_FLAGS_SAVED\r\n");
			for (i = 0; i < edits->netgame_flag_count; i++)
			{
				struct forge_netgame_flag_entry const *nf = &edits->netgame_flags[i];
				if (nf->type == 15) continue;
				fprintf(f, "NETGAME_FLAG|%.4f|%.4f|%.4f|%.4f|%d|%d|%s\r\n",
					nf->x, nf->y, nf->z, nf->yaw,
					(int)nf->type, (int)nf->usage_id, nf->weapon_group_path);
			}
		}
		if (forge_sections_count() > 0)
			fprintf(f, "SEALS_SAVED\r\n");
		{
			char settings_lines[4096];
			int sl = forge_map_settings_save_lines(settings_lines, sizeof(settings_lines));
			if (sl > 0) fwrite(settings_lines, 1, (size_t)sl, f);
		}
		{
			char *vol_lines = (char *)malloc(0x20000u);
			int vl = vol_lines ? forge_volumes_save_lines(vol_lines, 0x20000u) : 0;
			if (vl > 0) fwrite(vol_lines, 1, (size_t)vl, f);
			free(vol_lines);
		}
		{
			char *rt_lines = (char *)malloc(0x10000u);
			int rl = rt_lines ? forge_ai_routes_save_lines(rt_lines, 0x10000u) : 0;
			if (rl > 0) fwrite(rt_lines, 1, (size_t)rl, f);
			free(rt_lines);
		}
	}
	for (i = 0; i < openforge_variants_count(); i++)
	{
		struct openforge_variant_entry const *v = openforge_variants_get((int)i);
		if (!v || !v->active)
			continue;
		fprintf(f, "VARIANT|%s|0x%08lX|%s|%.3f|%.3f|%.3f|%.3f|%.3f|%d|%u|%u\r\n",
			v->name, (unsigned long)v->source_group_tag, v->source_tag_path,
			v->scale, v->health_mult, v->shield_mult, v->speed_mult, v->damage_mult,
			(int)v->respawn_seconds, (unsigned)v->color_perm, (unsigned)v->physics_mode);
	}
	openforge_env_write_ofproj(f);
	openforge_tag_gc_write_ofproj(f);
	openforge_mission_write_ofproj(f);
	fclose(f);
}

/* ---------- slug helper & variant cloning */

static void of_slugify(char const *in, char *out, size_t out_sz)
{
	size_t w = 0;
	size_t i;
	if (!out || out_sz == 0)
		return;
	for (i = 0; in && in[i] && w + 1 < out_sz; i++)
	{
		unsigned char c = (unsigned char)in[i];
		if (isalnum(c))
			out[w++] = (char)tolower(c);
		else if (w > 0 && out[w - 1] != '_')
			out[w++] = '_';
	}
	while (w > 0 && out[w - 1] == '_')
		w--;
	out[w] = '\0';
	if (w == 0)
		snprintf(out, out_sz, "variant");
}

int openforge_baker_apply_variants_to_ce(
	uint8_t **io_ce_buf,
	uint32_t *io_ce_size,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct forge_scenario_edit_state *io_edits_copy,
	int32_t *out_variants_baked)
{
	int count = openforge_variants_count();
	int i;
	int32_t baked = 0;

	if (out_variants_baked)
		*out_variants_baked = 0;
	if (!io_ce_buf || !*io_ce_buf || !io_ce_size || count <= 0)
		return 1;

	for (i = 0; i < count; i++)
	{
		struct openforge_variant_entry const *v = openforge_variants_get(i);
		char slug[64];
		char var_tag_name[256];
		char coll_tag_name[256];
		uint32_t var_foff = 0, var_handle = 0xFFFFFFFFu, var_name_addr = 0;
		int32_t var_idx;
		int32_t k;

		if (!v || !v->active || !v->source_tag_path[0])
			continue;

		of_slugify(v->name, slug, sizeof(slug));
		snprintf(var_tag_name, sizeof(var_tag_name), "openforge\\variants\\%s", slug);

		var_idx = openforge_cb_clone_tag(
			io_ce_buf, io_ce_size, tag_data_offset, scnr_off,
			v->source_group_tag, v->source_tag_path, var_tag_name,
			&var_foff, &var_handle, &var_name_addr);
		if (var_idx < 0 || !var_foff || var_foff + sizeof(struct _object_definition) > *io_ce_size)
			continue;

		/* Scale bounding radii & shader permutation */
		if (v->scale > 0.05f && v->scale != 1.0f)
		{
			uint32_t br_off = var_foff + (uint32_t)offsetof(struct _object_definition, bounding_radius);
			uint32_t rbr_off = var_foff + (uint32_t)offsetof(struct _object_definition, render_bounding_radius);
			b_wf32(*io_ce_buf + br_off, b_rf32(*io_ce_buf + br_off) * v->scale);
			b_wf32(*io_ce_buf + rbr_off, b_rf32(*io_ce_buf + rbr_off) * v->scale);
		}
		if (v->color_perm != 0)
		{
			uint32_t fp_off = var_foff + (uint32_t)offsetof(struct _object_definition, forced_shader_permutation_index);
			b_w16(*io_ce_buf + fp_off, (uint16_t)(int16_t)v->color_perm);
		}

		/* Clone collision_model & apply health/shield multipliers */
		if (v->health_mult != 1.0f || v->shield_mult != 1.0f)
		{
			uint32_t coll_ref_off = var_foff + (uint32_t)offsetof(struct _object_definition, collision_model);
			uint32_t coll_naddr = b_r32(*io_ce_buf + coll_ref_off + 0x04u);
			if (coll_naddr >= OF_CE_TAG_BASE)
			{
				uint32_t coll_nfoff = tag_data_offset + (coll_naddr - OF_CE_TAG_BASE);
				if (coll_nfoff < *io_ce_size)
				{
					char const *coll_src_name = (char const *)(*io_ce_buf + coll_nfoff);
					char coll_src_copy[256];
					uint32_t c_foff = 0, c_handle = 0xFFFFFFFFu, c_naddr = 0;
					int32_t c_idx;
					snprintf(coll_src_copy, sizeof(coll_src_copy), "%s", coll_src_name);
					snprintf(coll_tag_name, sizeof(coll_tag_name), "openforge\\variants\\%s_coll", slug);
					c_idx = openforge_cb_clone_tag(
						io_ce_buf, io_ce_size, tag_data_offset, scnr_off,
						'coll', coll_src_copy, coll_tag_name,
						&c_foff, &c_handle, &c_naddr);
					if (c_idx >= 0 && c_foff && c_foff + sizeof(struct collision_model) <= *io_ce_size)
					{
						uint32_t hp_off = c_foff + (uint32_t)offsetof(struct collision_model, resistance.maximum_body_vitality);
						uint32_t sp_off = c_foff + (uint32_t)offsetof(struct collision_model, resistance.maximum_shield_vitality);
						b_wf32(*io_ce_buf + hp_off, b_rf32(*io_ce_buf + hp_off) * v->health_mult);
						b_wf32(*io_ce_buf + sp_off, b_rf32(*io_ce_buf + sp_off) * v->shield_mult);
						/* Re-read coll_ref_off safely after potential realloc inside io_ce_buf */
						b_w32(*io_ce_buf + coll_ref_off + 0x04u, c_naddr);
						b_w32(*io_ce_buf + coll_ref_off + 0x0Cu, c_handle);
					}
				}
			}
		}

		/* Apply vehicle speed multiplier natively to vehicle_definition floats (+0x2F8..+0x304) */
		if (v->source_group_tag == 'vehi' && v->speed_mult != 1.0f && var_foff + 0x308u <= *io_ce_size)
		{
			uint32_t s_off;
			for (s_off = 0x2F8u; s_off <= 0x304u; s_off += 4u)
				b_wf32(*io_ce_buf + var_foff + s_off, b_rf32(*io_ce_buf + var_foff + s_off) * v->speed_mult);
		}

		/* Remap any placed objects referencing the variant display name or tag path */
		if (io_edits_copy)
		{
			for (k = 0; k < io_edits_copy->placed_object_count; k++)
			{
				struct forge_placed_object_entry *po = &io_edits_copy->placed_objects[k];
				if (_stricmp(po->tag_path, v->name) == 0 ||
					_stricmp(po->tag_path, var_tag_name) == 0)
				{
					snprintf(po->tag_path, sizeof(po->tag_path), "%s", var_tag_name);
				}
			}
		}
		baked++;
	}

	if (out_variants_baked)
		*out_variants_baked = baked;
	return 1;
}

/* ---------- live budget telemetry */

void openforge_baker_get_budget(struct openforge_budget_info *out)
{
	long count = 0;
	void const *instances;
	char const *ce_path;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (mcc_cache_level_name())
	{
		out->is_mcc = 1;
		out->tag_limit_bytes = OPENFORGE_MCC_TAG_BUDGET_BYTES;
		snprintf(out->format_label, sizeof(out->format_label), "MCC v13");
	}
	else
	{
		out->is_mcc = 0;
		out->tag_limit_bytes = OPENFORGE_CE_TAG_BUDGET_BYTES;
		ce_path = custom_edition_cache_loaded_path();
		snprintf(out->format_label, sizeof(out->format_label),
			(ce_path && ce_path[0]) ? "CE v609" : "Xbox->CE");
	}

	instances = cache_files_tag_instances(&count);
	/* Approximate live tag heap usage + cloned variants */
	out->tag_used_bytes = (uint32_t)(count > 0 ? (uint32_t)count * 2048u : 0u) +
		(uint32_t)openforge_variants_count() * 8192u;
	if (out->tag_used_bytes > out->tag_limit_bytes)
		out->tag_used_bytes = out->tag_limit_bytes;
	out->placed_objects = g_forge.edit_state.placed_object_count;
	out->variant_count = (int32_t)openforge_variants_count();
	out->hs_nodes = openforge_hs_estimated_node_count();
}

/* ---------- format-preserving bake driver */

int openforge_baker_bake_file(
	char const *src_map_path,
	struct forge_scenario_edit_state const *edits,
	char const *output_map_name,
	char const *dst_map_path,
	int write_ofproj,
	char *err_buf,
	size_t err_buf_sz)
{
	uint8_t *src_bytes = NULL;
	uint32_t src_size = 0;
	int32_t version;
	uint8_t *ce_base = NULL;
	uint32_t ce_base_size = 0;
	int free_ce_base = 0;
	uint8_t *baked_buf = NULL;
	uint32_t baked_size = 0;
	char src_dir[512];
	int require_self_contained = 0;
	int ok = 0;

	s_baker_last_error[0] = '\0';
	if (err_buf && err_buf_sz > 0)
		err_buf[0] = '\0';
	if (!src_map_path || !dst_map_path || !output_map_name)
	{
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "invalid baker arguments");
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	snprintf(src_dir, sizeof(src_dir), "%s", src_map_path);
	{
		char *s1 = strrchr(src_dir, '\\');
		char *s2 = strrchr(src_dir, '/');
		char *cut = (s1 && s2) ? ((s1 > s2) ? s1 : s2) : (s1 ? s1 : s2);
		if (cut)
			*cut = '\0';
		else
			src_dir[0] = '\0';
	}

	if (!of_read_entire_file(src_map_path, &src_bytes, &src_size))
	{
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "cannot read source map %s", src_map_path);
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	if (b_r32(src_bytes + 0x00u) != 0x68656164UL || b_r32(src_bytes + 0x7FCu) != 0x666F6F74UL)
	{
		free(src_bytes);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "invalid cache header/footer in %s", src_map_path);
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	version = b_rs32(src_bytes + 0x04u);

	if (version == 13)
	{
		/* Preserve MCC v13 format (never down-convert MCC to CE v609) */
		char const *lvl = mcc_cache_level_name();
		free(src_bytes);
		if (!forge_export_mcc_scenario_map(
				src_map_path,
				(lvl && lvl[0]) ? lvl : output_map_name,
				edits,
				output_map_name,
				dst_map_path))
		{
			snprintf(s_baker_last_error, sizeof(s_baker_last_error), "MCC v13 bake failed");
			snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
			return 0;
		}
		if (write_ofproj)
			of_write_ofproj(dst_map_path, src_map_path, output_map_name, edits);
		return 1;
	}

	if (version == CACHE_FILE_VERSION_XBOX)
	{
		require_self_contained = 1;
		if (!openforge_transcode_xbox_v5_to_ce_v609(
				src_bytes, src_size, &ce_base, &ce_base_size, s_baker_last_error, sizeof(s_baker_last_error)))
		{
			free(src_bytes);
			snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
			return 0;
		}
		free(src_bytes);
		src_bytes = NULL;
		free_ce_base = 1;
	}
	else if (version == CACHE_FILE_VERSION_CUSTOM_EDITION)
	{
		/* Strip any legacy FLG1 trailer from re-edited CE maps */
		if (src_size >= 0x800u && b_r32(src_bytes + 0x1FCu) == 0x464C4731u)
		{
			uint32_t prev_st = b_r32(src_bytes + 0x1E4u);
			uint32_t tag_end = b_r32(src_bytes + 0x10u) + b_r32(src_bytes + 0x14u);
			if (prev_st >= tag_end && prev_st < src_size)
				src_size = prev_st;
		}
		ce_base = src_bytes;
		ce_base_size = src_size;
		free_ce_base = 1;
		src_bytes = NULL;
	}
	else
	{
		free(src_bytes);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "unsupported source cache version %ld", (long)version);
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	/* Guarantee real user bakes never emit transient F6 test-jump startup script */
	if (write_ofproj)
		openforge_mission_get_mut()->test_start_channel = -1;

	openforge_packs_register_placed_variants(edits);

	ok = openforge_ce_bake_from_buffer(
		ce_base,
		ce_base_size,
		src_map_path,
		edits,
		output_map_name,
		0 /* ZERO FLG1 trailer for pure vanilla OpenCE compatibility */,
		&baked_buf,
		&baked_size);
	if (free_ce_base && ce_base)
		free(ce_base);
	if (!ok || !baked_buf)
	{
		if (!s_baker_last_error[0])
			snprintf(s_baker_last_error, sizeof(s_baker_last_error), "CE scenario bake failed");
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	if (!openforge_validate_ce_map_buffer_ex(
			baked_buf, baked_size, output_map_name, src_dir, require_self_contained,
			s_baker_last_error, sizeof(s_baker_last_error)))
	{
		free(baked_buf);
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	if (!of_atomic_write_with_backups(dst_map_path, baked_buf, baked_size))
	{
		free(baked_buf);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "atomic write failed for %s", dst_map_path);
		snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	free(baked_buf);

	if (write_ofproj)
		of_write_ofproj(dst_map_path, src_map_path, output_map_name, edits);
	return 1;
}

/* ---------- CLI self-test: --openforge-bake-test <src_map> <dst_map> */

int openforge_baker_cli_maybe_run(void)
{
	int argc = 0;
	char **argv = NULL;
	char const *src_path = NULL;
	char const *dst_path = NULL;
	char const *pack_a = NULL;
	char const *pack_b = NULL;
	struct forge_scenario_edit_state *edits;
	char err_buf[512];
	char out_stem[64];
	char const *slash;
	int i, ok;
	uint8_t *out_bytes = NULL;
	uint32_t out_size = 0;
	int v_idx = -1;
	int stock_muted_script_idx = -1;

	/* Parse Windows command line safely with CommandLineToArgvA fallback */
	int mode = 0; /* 1=bake-test, 2=env-test, 3=mission-test, 5=phase6-test */
	char test_clip_tag[256] = "";
	{
		char const *cmd = openforge_host_command_line();
		char *copy = _strdup(cmd ? cmd : "");
		char *p = copy;
		static char *arg_ptrs[64];
		while (p && *p && argc < 64)
		{
			while (*p == ' ' || *p == '\t') p++;
			if (!*p) break;
			if (*p == '"')
			{
				p++;
				arg_ptrs[argc++] = p;
				while (*p && *p != '"') p++;
				if (*p == '"') *p++ = '\0';
			}
			else
			{
				arg_ptrs[argc++] = p;
				while (*p && *p != ' ' && *p != '\t') p++;
				if (*p) *p++ = '\0';
			}
		}
		argv = arg_ptrs;
		for (i = 1; i < argc; i++)
		{
			if (strcmp(argv[i], "--openforge-ui-clearance-test") == 0)
			{
				int pass = openforge_ui_clearance_run_self_test();
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE UI CLEARANCE TEST FAIL\n");
					exit(1);
				}
				printf("OPENFORGE UI CLEARANCE TEST PASS\n");
				exit(0);
			}
			if (strcmp(argv[i], "--openforge-mcc-hud-test") == 0)
			{
				int pass = openforge_mcc_hud_run_self_test();
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE MCC HUD TEST FAIL\n");
					exit(1);
				}
				printf("OPENFORGE MCC HUD TEST PASS\n");
				exit(0);
			}
			if (strcmp(argv[i], "--openforge-stock-index-test") == 0)
			{
				char idx_err[256] = "";
				int pass = openforge_stock_index_run_self_test(idx_err, sizeof(idx_err));
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE STOCK INDEX TEST FAIL: %s\n", idx_err);
					exit(1);
				}
				printf("OPENFORGE STOCK INDEX TEST PASS: %s\n", idx_err);
				exit(0);
			}
		}
		for (i = 1; i + 2 < argc; i++)
		{
			if (strcmp(argv[i], "--openforge-bake-test") == 0)
			{
				mode = 1;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-env-test") == 0)
			{
				mode = 2;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-mission-test") == 0)
			{
				mode = 3;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-stock-mission-test") == 0)
			{
				mode = 6;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-tag-gc-test") == 0 && i + 3 < argc)
			{
				char gc_err[256] = "";
				int gc_ok = openforge_tag_gc_run_self_test(
					argv[i + 1], argv[i + 2], argv[i + 3], gc_err, sizeof(gc_err));
				free(copy);
				if (!gc_ok)
				{
					fprintf(stderr, "OPENFORGE TAG GC TEST FAIL: %s\n", gc_err[0] ? gc_err : "(unknown)");
					exit(1);
				}
				exit(0);
			}
			if (strcmp(argv[i], "--openforge-phase6-test") == 0 && i + 4 < argc)
			{
				mode = 5;
				src_path = argv[i + 1];
				pack_a = argv[i + 2];
				pack_b = argv[i + 3];
				dst_path = argv[i + 4];
				break;
			}
		}
		if (!mode || !src_path || !dst_path)
		{
			free(copy);
			return 0;
		}
	}

	slash = strrchr(dst_path, '\\');
	if (!slash || (strrchr(dst_path, '/') && strrchr(dst_path, '/') > slash))
		slash = strrchr(dst_path, '/');
	snprintf(out_stem, sizeof(out_stem), "%s", slash ? slash + 1 : dst_path);
	{
		char *dot = strrchr(out_stem, '.');
		if (dot) *dot = '\0';
	}
	if (!out_stem[0])
		snprintf(out_stem, sizeof(out_stem), "of_test_map");

	edits = (struct forge_scenario_edit_state *)calloc(1, sizeof(*edits));
	if (!edits)
	{
		fprintf(stderr, "OPENFORGE BAKE TEST FAIL: out of memory\n");
		exit(2);
	}

	/* Populate deterministic edit state */
	openforge_variants_clear();
	openforge_env_level_reset();
	openforge_tag_gc_reset();
	openforge_mission_level_reset();
	openforge_stock_mission_reset();
	openforge_audio_level_reset();
	if (mode == 5)
	{
		char const *tmp_cache = "_tmp_p6_cache";
		char const *tmp_tpl = "_tmp_p6_test.oftpl";
		char p_ofti[128], p_oftp[128], err2[256] = "";
		struct openforge_pack_vault_stats st;
		struct openforge_sym_transform mir;
		float piv[3] = { 0.0f, 0.0f, 0.0f };
		struct openforge_prefab_item pit[2];
		struct openforge_prefab loaded_pf;
		struct openforge_pack_entry const *pe0;

		if (!openforge_packs_install_file(pack_a, tmp_cache, err2, sizeof(err2)) ||
			!openforge_packs_install_file(pack_b, tmp_cache, err2, sizeof(err2)))
		{
			fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: pack install: %s\n", err2);
			free(edits);
			exit(1);
		}
		openforge_packs_get_stats(&st);
		if (st.pack_count < 2 || st.total_dedup_hits < 1 || st.total_dedup_bytes_saved == 0)
		{
			fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: expected dedup hits >= 1 (got packs=%d hits=%lu saved=%llu)\n",
				st.pack_count, (unsigned long)st.total_dedup_hits, (unsigned long long)st.total_dedup_bytes_saved);
			free(edits);
			exit(1);
		}

		openforge_tools_compute_mirror(OF_SYM_MIRROR_X, piv, 1, 12.0f, -5.0f, 3.0f, 0.0f, 0.0f, 0.0f, 0, &mir);
		if (mir.x > -11.9f || mir.x < -12.1f || mir.team != 1)
		{
			fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: symmetry mirror check failed\n");
			free(edits);
			exit(1);
		}

		memset(pit, 0, sizeof(pit));
		pit[0].group_tag = 'scen'; snprintf(pit[0].tag_path, sizeof(pit[0].tag_path), "scenery\\rocks\\boulder_crouch\\boulder_crouch"); pit[0].dx = -1.5f; pit[0].scale = 1.0f;
		pit[1].group_tag = 'scen'; snprintf(pit[1].tag_path, sizeof(pit[1].tag_path), "scenery\\rocks\\boulder\\boulder"); pit[1].dx = 1.5f; pit[1].scale = 1.25f;
		if (!openforge_tools_save_prefab_to_file("test_bunker", tmp_tpl, pit, 2, NULL, 0, err2, sizeof(err2)) ||
			!openforge_tools_load_prefab_file(tmp_tpl, &loaded_pf, err2, sizeof(err2)) ||
			loaded_pf.item_count != 2)
		{
			fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: prefab round-trip failed: %s\n", err2);
			free(edits);
			exit(1);
		}
		remove(tmp_tpl);

		pe0 = openforge_packs_entry_get(0);
		if (!pe0)
		{
			fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: missing pack entry 0\n");
			free(edits);
			exit(1);
		}
		edits->placed_object_count = 1;
		edits->placed_objects[0].group_tag = pe0->group_tag;
		edits->placed_objects[0].category = _forge_object_scenery;
		snprintf(edits->placed_objects[0].tag_path, sizeof(edits->placed_objects[0].tag_path), "%s", pe0->tag_path);
		edits->placed_objects[0].x = 40.0f;
		edits->placed_objects[0].y = -85.0f;
		edits->placed_objects[0].z = 1.5f;

		snprintf(p_ofti, sizeof(p_ofti), "%s\\shared.ofti", tmp_cache);
		snprintf(p_oftp, sizeof(p_oftp), "%s\\shared.oftp", tmp_cache);
		remove(p_ofti);
		remove(p_oftp);
		_rmdir(tmp_cache);

		printf("  phase6 vault: packs=%d entries=%d unique_chunks=%lu dedup_hits=%lu saved=%lluB prefab_items=%d mir=(%.1f,team=%d)\n",
			st.pack_count, st.total_entries, (unsigned long)st.unique_cache_chunks,
			(unsigned long)st.total_dedup_hits, (unsigned long long)st.total_dedup_bytes_saved,
			loaded_pf.item_count, mir.x, (int)mir.team);
	}
	else if (mode == 3)
	{
		/* Synthesize a 1.0s 22,050 Hz 16-bit mono PCM sine-wave WAV file */
		FILE *wf = fopen("_of_test_voice.wav", "wb");
		uint32_t sr = 22050u, nframes = 22050u, data_sz = nframes * 2u;
		uint32_t riff_sz = 36u + data_sz;
		uint8_t hdr[44];
		uint32_t s;
		int clip_idx = -1;
		struct openforge_mission_state *ms = openforge_mission_get_mut();
		struct openforge_audio_clip const *ac;

		if (!wf)
		{
			fprintf(stderr, "OPENFORGE MISSION TEST FAIL: cannot write _of_test_voice.wav\n");
			free(edits);
			exit(1);
		}
		memset(hdr, 0, sizeof(hdr));
		memcpy(hdr + 0, "RIFF", 4); b_w32(hdr + 4, riff_sz); memcpy(hdr + 8, "WAVE", 4);
		memcpy(hdr + 12, "fmt ", 4); b_w32(hdr + 16, 16u);
		b_w16(hdr + 20, 1u); /* PCM */
		b_w16(hdr + 22, 1u); /* mono */
		b_w32(hdr + 24, sr);
		b_w32(hdr + 28, sr * 2u);
		b_w16(hdr + 32, 2u);
		b_w16(hdr + 34, 16u);
		memcpy(hdr + 36, "data", 4); b_w32(hdr + 40, data_sz);
		fwrite(hdr, 1, sizeof(hdr), wf);
		for (s = 0; s < nframes; s++)
		{
			double t = (double)s / (double)sr;
			int16_t sample = (int16_t)(16000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 * t));
			uint8_t sb[2];
			b_w16(sb, (uint16_t)sample);
			fwrite(sb, 1, 2, wf);
		}
		fclose(wf);

		if (!openforge_audio_import_file(
			"_of_test_voice.wav", "mission_briefing", 0, "Hold the canyon!",
			&clip_idx, err_buf, sizeof(err_buf)) || clip_idx < 0)
		{
			remove("_of_test_voice.wav");
			fprintf(stderr, "OPENFORGE MISSION TEST FAIL: audio import failed: %s\n", err_buf);
			free(edits);
			exit(1);
		}
		ac = openforge_audio_get(clip_idx);
		if (ac)
			snprintf(test_clip_tag, sizeof(test_clip_tag), "%s", ac->tag_path);

		ms->volumes[0].active = 1;
		snprintf(ms->volumes[0].name, sizeof(ms->volumes[0].name), "tv_ambush");
		ms->volumes[0].pos[0] = 40.0f; ms->volumes[0].pos[1] = -95.0f; ms->volumes[0].pos[2] = 2.0f;
		ms->volumes[0].extents[0] = 6.0f; ms->volumes[0].extents[1] = 6.0f; ms->volumes[0].extents[2] = 4.0f;

		ms->encounters[0].active = 1;
		snprintf(ms->encounters[0].name, sizeof(ms->encounters[0].name), "cov_ambush");
		ms->encounters[0].team_index = 2;
		ms->encounters[0].bsp_index = 0;
		ms->encounters[0].squads[0].active = 1;
		snprintf(ms->encounters[0].squads[0].name, sizeof(ms->encounters[0].squads[0].name), "sq_grunts");
		ms->encounters[0].squads[0].min_count = 2;
		ms->encounters[0].squads[0].max_count = 3;
		if (strstr(src_path, "a10") || strstr(src_path, "A10"))
		{
			snprintf(ms->encounters[0].squads[0].actor_tag_path,
				sizeof(ms->encounters[0].squads[0].actor_tag_path),
				"characters\\grunt\\grunt_minor");
		}
		ms->encounters[0].squads[0].starts[0].active = 1;
		ms->encounters[0].squads[0].starts[0].pos[0] = 48.0f;
		ms->encounters[0].squads[0].starts[0].pos[1] = -90.0f;
		ms->encounters[0].squads[0].starts[0].pos[2] = 2.0f;
		ms->encounters[0].squads[0].starts[0].command_list_idx = -1;
		ms->encounters[0].squads[0].diff[OF_DIFF_EASY].enabled = 1;
		ms->encounters[0].squads[0].diff[OF_DIFF_EASY].count = 1;
		ms->encounters[0].squads[0].diff[OF_DIFF_LEGENDARY].enabled = 1;
		ms->encounters[0].squads[0].diff[OF_DIFF_LEGENDARY].count = 4;
		ms->encounters[0].squads[0].reinforce_threshold = 1;
		ms->encounters[0].squads[0].reinforce_channel = 1;
		ms->encounters[0].squads[0].ambient_target_enc = 1;
		ms->encounters[0].squads[0].vehicle_crewed = 1;
		snprintf(ms->encounters[0].squads[0].crew_vehicle_name, sizeof(ms->encounters[0].squads[0].crew_vehicle_name), "hog_crew");
		ms->encounters[0].fire_pos[0].active = 1;
		ms->encounters[0].fire_pos[0].pos[0] = 46.0f;
		ms->encounters[0].fire_pos[0].pos[1] = -92.0f;
		ms->encounters[0].fire_pos[0].pos[2] = 2.0f;

		ms->encounters[1].active = 1;
		snprintf(ms->encounters[1].name, sizeof(ms->encounters[1].name), "unsc_defenders");
		ms->encounters[1].team_index = 1;
		ms->encounters[1].squads[0].active = 1;
		snprintf(ms->encounters[1].squads[0].name, sizeof(ms->encounters[1].squads[0].name), "sq_def");
		ms->encounters[1].squads[0].min_count = 2;
		ms->encounters[1].squads[0].max_count = 2;
		ms->encounters[1].squads[0].reinforce_channel = -1;
		ms->encounters[1].squads[0].ambient_target_enc = -1;
		ms->encounters[1].squads[0].starts[0].active = 1;
		ms->encounters[1].squads[0].starts[0].pos[0] = 54.0f;
		ms->encounters[1].squads[0].starts[0].pos[1] = -90.0f;
		ms->encounters[1].squads[0].starts[0].pos[2] = 2.0f;
		ms->encounters[1].squads[0].starts[0].command_list_idx = -1;

		ms->cam_points[0].active = 1;
		snprintf(ms->cam_points[0].name, sizeof(ms->cam_points[0].name), "cam_intro_0");
		ms->cam_points[0].pos[0] = 35.0f; ms->cam_points[0].pos[1] = -98.0f; ms->cam_points[0].pos[2] = 8.0f;
		ms->cam_points[0].fov = 70.0f; ms->cam_points[0].move_ticks = 60; ms->cam_points[0].linger_ticks = 30;
		ms->cam_points[0].cutscene_id = 0; ms->cam_points[0].audio_clip_idx = -1;

		ms->cam_points[1].active = 1;
		snprintf(ms->cam_points[1].name, sizeof(ms->cam_points[1].name), "cam_intro_1");
		ms->cam_points[1].pos[0] = 42.0f; ms->cam_points[1].pos[1] = -92.0f; ms->cam_points[1].pos[2] = 6.0f;
		ms->cam_points[1].fov = 70.0f; ms->cam_points[1].move_ticks = 60; ms->cam_points[1].linger_ticks = 30;
		ms->cam_points[1].cutscene_id = 0; ms->cam_points[1].audio_clip_idx = -1;

		ms->routes[0].active = 1;
		snprintf(ms->routes[0].name, sizeof(ms->routes[0].name), "drop_alpha");
		snprintf(ms->routes[0].vehicle_object_name, sizeof(ms->routes[0].vehicle_object_name), "drop_veh");
		ms->routes[0].is_flying = 1;
		ms->routes[0].delete_at_end = 1;
		ms->routes[0].waypoint_count = 3;
		ms->routes[0].waypoints[0].pos[0] = 10.0f; ms->routes[0].waypoints[0].pos[1] = -90.0f; ms->routes[0].waypoints[0].pos[2] = 25.0f;
		ms->routes[0].waypoints[0].speed = 12.0f;
		ms->routes[0].waypoints[1].pos[0] = 45.0f; ms->routes[0].waypoints[1].pos[1] = -90.0f; ms->routes[0].waypoints[1].pos[2] = 8.0f;
		ms->routes[0].waypoints[1].speed = 10.0f; ms->routes[0].waypoints[1].hover_seconds = 3.0f; ms->routes[0].waypoints[1].unload_here = 1;
		ms->routes[0].waypoints[2].pos[0] = 90.0f; ms->routes[0].waypoints[2].pos[1] = -90.0f; ms->routes[0].waypoints[2].pos[2] = 35.0f;
		ms->routes[0].waypoints[2].speed = 14.0f;

		ms->routes[1].active = 1;
		snprintf(ms->routes[1].name, sizeof(ms->routes[1].name), "ground_convoy");
		snprintf(ms->routes[1].vehicle_object_name, sizeof(ms->routes[1].vehicle_object_name), "hog_crew");
		snprintf(ms->routes[1].seat_name, sizeof(ms->routes[1].seat_name), "passenger");
		ms->routes[1].is_flying = 0;
		ms->routes[1].unload_mode = 1;
		ms->routes[1].max_turn_rate = 1.6f;
		ms->routes[1].delete_at_end = 0;
		ms->routes[1].waypoint_count = 3;
		ms->routes[1].waypoints[0].pos[0] = 30.0f; ms->routes[1].waypoints[0].pos[1] = -88.0f; ms->routes[1].waypoints[0].pos[2] = 2.0f;
		ms->routes[1].waypoints[0].speed = 8.0f;
		ms->routes[1].waypoints[1].pos[0] = 44.0f; ms->routes[1].waypoints[1].pos[1] = -88.0f; ms->routes[1].waypoints[1].pos[2] = 2.0f;
		ms->routes[1].waypoints[1].speed = 8.0f; ms->routes[1].waypoints[1].hover_seconds = 2.0f; ms->routes[1].waypoints[1].unload_here = 1;
		ms->routes[1].waypoints[2].pos[0] = 56.0f; ms->routes[1].waypoints[2].pos[1] = -84.0f; ms->routes[1].waypoints[2].pos[2] = 2.0f;
		ms->routes[1].waypoints[2].speed = 10.0f;

		ms->triggers[0].active = 1;
		ms->triggers[0].enabled = 1;
		ms->triggers[0].one_shot = 1;
		ms->triggers[0].channel_id = 0;
		snprintf(ms->triggers[0].name, sizeof(ms->triggers[0].name), "trig_ambush");
		ms->triggers[0].cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(ms->triggers[0].target_name, sizeof(ms->triggers[0].target_name), "tv_ambush");

		ms->triggers[0].actions[0].active = 1;
		ms->triggers[0].actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(ms->triggers[0].actions[0].arg1, sizeof(ms->triggers[0].actions[0].arg1), "cov_ambush");

		ms->triggers[0].actions[1].active = 1;
		ms->triggers[0].actions[1].action_type = OF_ACT_PLAY_VOICE_LINE;
		snprintf(ms->triggers[0].actions[1].arg1, sizeof(ms->triggers[0].actions[1].arg1), "%s", test_clip_tag);

		ms->triggers[0].actions[2].active = 1;
		ms->triggers[0].actions[2].action_type = OF_ACT_CHECKPOINT_SAVE;

		ms->triggers[0].actions[3].active = 1;
		ms->triggers[0].actions[3].action_type = OF_ACT_PLAY_CUTSCENE;
		snprintf(ms->triggers[0].actions[3].arg1, sizeof(ms->triggers[0].actions[3].arg1), "0");

		ms->triggers[1].active = 1;
		ms->triggers[1].enabled = 1;
		ms->triggers[1].one_shot = 1;
		ms->triggers[1].channel_id = 1;
		snprintf(ms->triggers[1].name, sizeof(ms->triggers[1].name), "trig_reinf");
		ms->triggers[1].cond_type = OF_COND_TIMER_AFTER_START;
		ms->triggers[1].actions[0].active = 1;
		ms->triggers[1].actions[0].action_type = OF_ACT_LAUNCH_DROPSHIP;
		snprintf(ms->triggers[1].actions[0].arg1, sizeof(ms->triggers[1].actions[0].arg1), "1");
	}
	else if (mode == 2)
	{
		struct openforge_env_state *es = openforge_env_get_mut();
		char tmp_proj[560];
		FILE *tf;
		openforge_env_apply_winter_blizzard_preset();
		es->rebake.active = 1;
		es->rebake.blend = 0.55f;
		es->lights[0].active = 1;
		es->lights[0].type = OPENFORGE_LIGHT_POINT;
		es->lights[0].pos[0] = 40.0f; es->lights[0].pos[1] = -95.0f; es->lights[0].pos[2] = 6.0f;
		es->lights[0].color[0] = 0.70f; es->lights[0].color[1] = 0.85f; es->lights[0].color[2] = 1.00f;
		es->lights[0].intensity = 1.35f;
		es->lights[0].radius = 28.0f;
		es->lights[0].cast_shadows = 1;

		/* Verify full v1.3.0 .ofproj write -> reset -> parse round-trip */
		snprintf(tmp_proj, sizeof(tmp_proj), "%s.rt_test.ofproj", dst_path);
		tf = fopen(tmp_proj, "wb");
		if (!tf)
		{
			fprintf(stderr, "OPENFORGE ENV TEST FAIL: cannot open temp .ofproj %s\n", tmp_proj);
			free(edits);
			exit(1);
		}
		openforge_env_write_ofproj(tf);
		fclose(tf);

		openforge_env_reset();
		tf = fopen(tmp_proj, "rb");
		if (tf)
		{
			char lbuf[1024];
			while (fgets(lbuf, sizeof(lbuf), tf))
				openforge_env_parse_ofproj_line(lbuf);
			fclose(tf);
		}
		remove(tmp_proj);

		es = openforge_env_get_mut();
		if (!es->sky_override || _stricmp(es->sky_tag_path, "levels\\b40\\b40 snowy sky") != 0 ||
			!es->sun_override || fabsf(es->sun_azimuth_deg - 225.0f) > 0.5f ||
			!es->cloud_override || !es->weather_override || _stricmp(es->weather_tag_path, "levels\\b40\\snow") != 0 ||
			!es->wind_override || !es->mat_swaps_enabled || !es->mat_swaps[0].active ||
			!es->frost_override || fabsf(es->frost_strength - 0.38f) > 0.05f || !es->lights[0].active)
		{
			fprintf(stderr, "OPENFORGE ENV TEST .OFPROJ ROUND-TRIP FAIL\n");
			free(edits);
			exit(1);
		}
		printf("  env_ofproj_roundtrip: sky=%d sun=%.0f cloud=%d rain=%d wind=%d mats=%d frost=%d PASS\n",
			es->sky_override, es->sun_azimuth_deg, es->cloud_override,
			es->weather_override, es->wind_override, es->mat_swaps_enabled, es->frost_override);
	}
	else if (mode == 6)
	{
		uint8_t *src_b = NULL, *ce_b = NULL;
		uint32_t src_sz = 0, ce_sz = 0;
		struct of_stock_mission_state *sm_mut;
		struct openforge_mission_state *ms;
		int orig_vols = 0, orig_encs = 0, orig_recs = 0, orig_scripts = 0;
		int32_t s_ver;

		if (!of_read_entire_file(src_path, &src_b, &src_sz) || src_sz < 0x800u)
		{
			fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: cannot read %s\n", src_path);
			free(edits);
			exit(1);
		}
		s_ver = b_rs32(src_b + 0x04u);
		if (s_ver == CACHE_FILE_VERSION_XBOX)
		{
			err_buf[0] = '\0';
			if (!openforge_transcode_xbox_v5_to_ce_v609(src_b, src_sz, &ce_b, &ce_sz, err_buf, sizeof(err_buf)))
			{
				fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: transcode failed: %s\n", err_buf);
				free(src_b);
				free(edits);
				exit(1);
			}
			free(src_b);
			src_b = NULL;
		}
		else if (s_ver == CACHE_FILE_VERSION_CUSTOM_EDITION)
		{
			ce_b = src_b;
			ce_sz = src_sz;
			src_b = NULL;
		}
		else
		{
			fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: unsupported map version %ld\n", (long)s_ver);
			free(src_b);
			free(edits);
			exit(1);
		}
		{
			uint32_t s_toff = b_r32(ce_b + 0x10u);
			uint32_t s_scnr_handle = (s_toff + 0x28u <= ce_sz) ? b_r32(ce_b + s_toff + 0x04u) : 0u;
			uint16_t s_scnr_idx = (uint16_t)(s_scnr_handle & 0xFFFFu);
			uint32_t inst_off = s_toff + 0x28u + (uint32_t)s_scnr_idx * 32u;
			uint32_t s_scnr_va = (inst_off + 32u <= ce_sz) ? b_r32(ce_b + inst_off + 0x14u) : 0u;
			uint32_t s_scnr_off = (s_scnr_va >= OF_CE_TAG_BASE) ? (s_scnr_va - OF_CE_TAG_BASE) : 0u;
			if (s_scnr_va < OF_CE_TAG_BASE ||
				!openforge_stock_mission_capture_from_ce_buf(ce_b, ce_sz, s_toff, s_scnr_off))
			{
				fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: stock capture failed\n");
				free(ce_b);
				free(edits);
				exit(1);
			}
			free(ce_b);
		}
		sm_mut = openforge_stock_mission_get_mut();
		if (!sm_mut->captured || sm_mut->vol_count < 10 || sm_mut->enc_count < 5 ||
			sm_mut->rec_count < 5 || sm_mut->script_count < 10 || sm_mut->link_count < 1)
		{
			fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: captured=%d v=%d e=%d r=%d s=%d links=%d\n",
				sm_mut->captured, sm_mut->vol_count, sm_mut->enc_count,
				sm_mut->rec_count, sm_mut->script_count, sm_mut->link_count);
			free(edits);
			exit(1);
		}
		orig_vols = sm_mut->vol_count;
		orig_encs = sm_mut->enc_count;
		orig_recs = sm_mut->rec_count;
		orig_scripts = sm_mut->script_count;

		/* Apply in-place stock edits: move/scale vol 0, mute vol 1, edit squad 0, replace rec 0, mute 1 script */
		sm_mut->volumes[0].pos[2] += 1.5f;
		sm_mut->volumes[0].extents[0] += 2.0f;
		sm_mut->volumes[0].modified = 1;
		sm_mut->volumes[1].muted = 1;
		sm_mut->volumes[1].modified = 1;
		if (sm_mut->encounters[0].squad_count > 0)
		{
			struct of_stock_squad *sq0 = &sm_mut->encounters[0].squads[0];
			sq0->max_count = 6;
			sq0->min_count = 4;
			sq0->modified = 1;
			if (sq0->start_count > 0)
			{
				sq0->starts[0].pos[2] += 0.5f;
				sq0->starts[0].modified = 1;
			}
			snprintf(sq0->override_actor_path, sizeof(sq0->override_actor_path), "characters\\grunt\\grunt minor");
		}
		ms = openforge_mission_get_mut();
		{
			int ri = openforge_stock_mission_create_route_for_rec(0);
			if (ri < 0)
			{
				fprintf(stderr, "OPENFORGE STOCK MISSION TEST FAIL: could not create dropship route override\n");
				free(edits);
				exit(1);
			}
			ms->routes[ri].waypoint_count = 2;
			ms->routes[ri].waypoints[1].pos[0] = ms->routes[ri].waypoints[0].pos[0] + 15.0f;
			ms->routes[ri].waypoints[1].pos[1] = ms->routes[ri].waypoints[0].pos[1];
			ms->routes[ri].waypoints[1].pos[2] = ms->routes[ri].waypoints[0].pos[2] + 6.0f;
			ms->routes[ri].waypoints[1].speed = 12.0f;
		}
		for (i = 0; i < sm_mut->script_count; i++)
		{
			if (sm_mut->scripts[i].orig_script_type == 0 ||
				sm_mut->scripts[i].orig_script_type == 1 ||
				sm_mut->scripts[i].orig_script_type == 2)
			{
				sm_mut->scripts[i].disabled = 1;
				stock_muted_script_idx = i;
				break;
			}
		}
		ms->script_mode = 1; /* REMIX */
		ms->triggers[0].active = 1;
		ms->triggers[0].enabled = 1;
		ms->triggers[0].one_shot = 1;
		ms->triggers[0].channel_id = 0;
		snprintf(ms->triggers[0].name, sizeof(ms->triggers[0].name), "stock_remix_trig");
		ms->triggers[0].cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(ms->triggers[0].target_name, sizeof(ms->triggers[0].target_name), "%s", sm_mut->volumes[0].name);
		ms->triggers[0].actions[0].active = 1;
		ms->triggers[0].actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(ms->triggers[0].actions[0].arg1, sizeof(ms->triggers[0].actions[0].arg1), "%s", sm_mut->encounters[0].name);
		printf("  captured stock mission: %dV %dE %dR %dC %dS %d links (muted script #%d=%s)\n",
			orig_vols, orig_encs, orig_recs, sm_mut->cam_count, orig_scripts, sm_mut->link_count,
			stock_muted_script_idx, stock_muted_script_idx >= 0 ? sm_mut->scripts[stock_muted_script_idx].name : "-");
	}
	else
	{
		char const *src_vehi = "vehicles\\warthog\\warthog";
		char const *src_scen = "scenery\\rocks\\boulder\\boulder";
		uint8_t *hdr_probe = NULL;
		uint32_t hdr_sz = 0;
		if (of_read_entire_file(src_path, &hdr_probe, &hdr_sz))
		{
			if (b_rs32(hdr_probe + 0x04u) == CACHE_FILE_VERSION_CUSTOM_EDITION)
			{
				src_vehi = "vehicles\\warthog\\mp_warthog";
				src_scen = "scenery\\rocks\\boulder_red\\boulder_red";
			}
			free(hdr_probe);
		}

		openforge_variants_create_from_source(
			"Heavy Warthog", 'vehi', src_vehi, 0, 1.15f, &v_idx);
		if (v_idx >= 0)
		{
			struct openforge_variant_entry *ve = openforge_variants_get_mut(v_idx);
			if (ve)
			{
				ve->health_mult = 2.0f;
				ve->shield_mult = 1.5f;
				ve->speed_mult = 1.25f;
			}
		}

		edits->placed_object_count = 2;
		edits->placed_objects[0].active = 1;
		edits->placed_objects[0].category = _forge_object_scenery;
		edits->placed_objects[0].group_tag = 'scen';
		snprintf(edits->placed_objects[0].tag_path, FORGE_TAG_PATH_MAX, "%s", src_scen);
		edits->placed_objects[0].x = 40.0f;
		edits->placed_objects[0].y = -95.0f;
		edits->placed_objects[0].z = 2.0f;
		edits->placed_objects[0].scale = 1.0f;

		edits->placed_objects[1].active = 1;
		edits->placed_objects[1].category = _forge_object_vehicle;
		edits->placed_objects[1].group_tag = 'vehi';
		snprintf(edits->placed_objects[1].tag_path, FORGE_TAG_PATH_MAX, "Heavy Warthog");
		edits->placed_objects[1].x = 44.0f;
		edits->placed_objects[1].y = -92.0f;
		edits->placed_objects[1].z = 2.2f;
		edits->placed_objects[1].scale = 1.15f;
	}
	if (mode == 1)
	{
		edits->ai_spawns_edited = 1;
		edits->replace_ai_spawns = 1;
		edits->ai_spawn_count = 1;
		edits->ai_spawns[0].active = 1;
		edits->ai_spawns[0].team = 3;
		edits->ai_spawns[0].unit_count = 2;
		edits->ai_spawns[0].x = 42.0f;
		edits->ai_spawns[0].y = -88.0f;
		edits->ai_spawns[0].z = 2.0f;
		snprintf(edits->ai_spawns[0].actor_variant_path, FORGE_TAG_PATH_MAX, "characters\\grunt\\grunt minor plasma pistol");
	}

	err_buf[0] = '\0';
	ok = openforge_baker_bake_file(src_path, edits, out_stem, dst_path, 1, err_buf, sizeof(err_buf));
	if (mode == 3)
		remove("_of_test_voice.wav");
	free(edits);
	if (!ok)
	{
		fprintf(stderr, "OPENFORGE BAKE TEST FAIL: %s\n", err_buf[0] ? err_buf : "bake returned 0");
		exit(1);
	}

	/* Read back from disk and run full strict validator + metadata printout */
	if (!openforge_validate_ce_map_file(dst_path, err_buf, sizeof(err_buf)) ||
		!of_read_entire_file(dst_path, &out_bytes, &out_size))
	{
		fprintf(stderr, "OPENFORGE BAKE TEST VALIDATION FAIL: %s\n", err_buf);
		exit(1);
	}
	{
		int32_t ver = b_rs32(out_bytes + 0x04u);
		uint32_t flen = b_r32(out_bytes + 0x08u);
		uint32_t toff = b_r32(out_bytes + 0x10u);
		uint32_t tsz = b_r32(out_bytes + 0x14u);
		uint32_t chk = b_r32(out_bytes + 0x64u);
		uint32_t flg1 = b_r32(out_bytes + 0x1FCu);
		int32_t tcnt = (toff + 0x28u <= out_size) ? b_rs32(out_bytes + toff + 0x0Cu) : 0;
		int found_variant_tag = 0;
		for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
		{
			uint32_t naddr = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x10u);
			if (naddr >= OF_CE_TAG_BASE)
			{
				uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
				if (noff < out_size && _stricmp((char const *)(out_bytes + noff), "openforge\\variants\\heavy_warthog") == 0)
					found_variant_tag = 1;
			}
		}
		printf("OPENFORGE %s PASS:\n",
			mode == 6 ? "STOCK MISSION TEST" :
			(mode == 5 ? "PHASE6 TEST" :
			(mode == 3 ? "MISSION TEST" : (mode == 2 ? "ENV TEST" : "BAKE TEST"))));
		printf("  src=%s\n", src_path);
		printf("  dst=%s\n", dst_path);
		printf("  version=%ld file_length=%lu tag_off=0x%lX tag_size=%lu (%.2f MB) tag_count=%ld\n",
			(long)ver, (unsigned long)flen, (unsigned long)toff, (unsigned long)tsz,
			(double)tsz / (1024.0 * 1024.0), (long)tcnt);
		printf("  checksum=0x%08lX flg1_sig=0x%08lX (expected 0) variant_tag=%d\n",
			(unsigned long)chk, (unsigned long)flg1, found_variant_tag);
		if (flg1 == 0x464C4731u || ver != 609 || tsz > OPENFORGE_CE_TAG_BUDGET_BYTES ||
			(mode == 1 && !found_variant_tag))
		{
			fprintf(stderr, "OPENFORGE %s CONTRACT VIOLATION\n",
				mode == 6 ? "STOCK MISSION TEST" :
				(mode == 5 ? "PHASE6 TEST" :
				(mode == 3 ? "MISSION TEST" : (mode == 2 ? "ENV TEST" : "BAKE TEST"))));
			free(out_bytes);
			exit(1);
		}
		if (mode == 1)
		{
			uint32_t scnr_handle = b_r32(out_bytes + toff + 0x04u);
			uint16_t scnr_idx = (uint16_t)(scnr_handle & 0xFFFFu);
			uint32_t scnr_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)scnr_idx * 32u + 0x14u);
			uint32_t scnr_foff = toff + (scnr_va - OF_CE_TAG_BASE);
			int32_t enc_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x00u);
			int32_t pal_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, ai_actor_palette) + 0x00u);
			char proj_path[560];
			char *dot;
			FILE *pf;
			int has_ai_saved = 0;
			snprintf(proj_path, sizeof(proj_path), "%s", dst_path);
			dot = strrchr(proj_path, '.');
			if (dot) snprintf(dot, sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
			pf = fopen(proj_path, "rb");
			if (pf)
			{
				long psz = 0;
				if (fseek(pf, 0, SEEK_END) == 0 && (psz = ftell(pf)) > 0 && fseek(pf, 0, SEEK_SET) == 0)
				{
					char *pstr = (char *)malloc((size_t)psz + 1u);
					if (pstr)
					{
						size_t nr = fread(pstr, 1, (size_t)psz, pf);
						pstr[nr] = '\0';
						has_ai_saved = (strstr(pstr, "AI_SPAWNS_SAVED|") != NULL && strstr(pstr, "AI_SPAWN|") != NULL);
						free(pstr);
					}
				}
				fclose(pf);
			}
			printf("  ai_persist: ai_encounters=%ld ai_actor_palette=%ld ofproj_ai=%d\n",
				(long)enc_cnt, (long)pal_cnt, has_ai_saved);
			if (enc_cnt <= 0 || pal_cnt <= 0 || !has_ai_saved)
			{
				fprintf(stderr, "OPENFORGE BAKE TEST AI PERSISTENCE CHECK FAIL\n");
				free(out_bytes);
				exit(1);
			}
		}
		if (mode == 2)
		{
			char gc_err[256] = "";
			int has_snow_sky = 0, has_snow_rain = 0, has_snow_senv = 0;
			int32_t wp_cnt = 0;
			int wp_has_rain = 0, bound_clusters = 0;
			for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
			{
				uint32_t naddr = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x10u);
				if (naddr >= OF_CE_TAG_BASE)
				{
					uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
					if (noff < out_size)
					{
						char const *nm = (char const *)(out_bytes + noff);
						if (_stricmp(nm, "levels\\b40\\b40 snowy sky") == 0) has_snow_sky = 1;
						if (_stricmp(nm, "levels\\b40\\snow") == 0) has_snow_rain = 1;
						if (_stricmp(nm, "levels\\b40\\shaders\\b40_cliff_snow") == 0) has_snow_senv = 1;
					}
				}
			}
			{
				uint32_t scnr_handle = b_r32(out_bytes + toff + 0x04u);
				uint16_t scnr_idx = (uint16_t)(scnr_handle & 0xFFFFu);
				uint32_t scnr_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)scnr_idx * 32u + 0x14u);
				uint32_t scnr_foff = toff + (scnr_va - OF_CE_TAG_BASE);
				int32_t bsp_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
				uint32_t bsp_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
				if (bsp_cnt > 0 && bsp_va >= OF_CE_TAG_BASE)
				{
					uint32_t beo = toff + (bsp_va - OF_CE_TAG_BASE);
					uint32_t bf = b_r32(out_bytes + beo + 0x00u);
					uint32_t bs = b_r32(out_bytes + beo + 0x04u);
					uint32_t bva = b_r32(out_bytes + beo + 0x08u);
					uint32_t rva = (bf + 4u <= out_size) ? b_r32(out_bytes + bf) : 0u;
					if (rva >= bva && rva - bva + sizeof(struct structure_bsp) <= bs)
					{
						uint32_t rf = bf + (rva - bva);
						uint32_t wp_va = b_r32(out_bytes + rf + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 4u);
						int32_t cl_cnt = b_rs32(out_bytes + rf + (uint32_t)offsetof(struct structure_bsp, clusters) + 0u);
						uint32_t cl_va = b_r32(out_bytes + rf + (uint32_t)offsetof(struct structure_bsp, clusters) + 4u);
						wp_cnt = b_rs32(out_bytes + rf + (uint32_t)offsetof(struct structure_bsp, weather_palette) + 0u);
						if (wp_cnt > 0 && wp_va >= bva)
						{
							uint32_t wp0 = bf + (wp_va - bva);
							if (wp0 + 0xF0u <= bf + bs && b_r32(out_bytes + wp0 + 0x2Cu) != 0xFFFFFFFFu)
								wp_has_rain = 1;
						}
						if (cl_cnt > 0 && cl_va >= bva)
						{
							uint32_t cl_arr = bf + (cl_va - bva);
							int32_t ci;
							for (ci = 0; ci < cl_cnt && cl_arr + (uint32_t)(ci + 1) * sizeof(struct structure_cluster) <= bf + bs; ci++)
							{
								if ((int16_t)b_r16(out_bytes + cl_arr + (uint32_t)ci * sizeof(struct structure_cluster) + 8u) == 0)
									bound_clusters++;
							}
						}
					}
				}
			}
			if (!openforge_tag_gc_verify_invariants(out_bytes, out_size, (uint32_t)tcnt, NULL, 0, gc_err, sizeof(gc_err)))
			{
				fprintf(stderr, "OPENFORGE ENV TEST INVARIANT FAIL: %s\n", gc_err);
				free(out_bytes);
				exit(1);
			}
			printf("  winter_blizzard_bake: snow_sky=%d snow_rain=%d snow_senv=%d wp_cnt=%ld wp_rain=%d bound_clusters=%d invariants=10/10\n",
				has_snow_sky, has_snow_rain, has_snow_senv, (long)wp_cnt, wp_has_rain, bound_clusters);
			if (!has_snow_sky || !has_snow_rain || !has_snow_senv || wp_cnt < 1 || !wp_has_rain || bound_clusters == 0)
			{
				fprintf(stderr, "OPENFORGE ENV TEST MISSING WINTER DONOR/BSP WEATHER DATA\n");
				free(out_bytes);
				exit(1);
			}
		}
		if (mode == 3)
		{
			uint32_t scnr_handle = b_r32(out_bytes + toff + 0x04u);
			uint16_t scnr_idx = (uint16_t)(scnr_handle & 0xFFFFu);
			uint32_t scnr_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)scnr_idx * 32u + 0x14u);
			uint32_t scnr_foff = toff + (scnr_va - OF_CE_TAG_BASE);
			uint32_t syn_sz = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x00u);
			uint32_t syn_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
			uint32_t syn_foff = toff + (syn_va - OF_CE_TAG_BASE);
			uint32_t da_sig = (syn_foff + sizeof(struct data_array) <= out_size)
				? b_r32(out_bytes + syn_foff + (uint32_t)offsetof(struct data_array, signature))
				: 0u;
			int32_t hs_scripts_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 0x00u);
			int32_t tv_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes) + 0x00u);
			int32_t cam_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, cutscene_camera_points) + 0x00u);
			int32_t rec_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations) + 0x00u);
			int32_t enc_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x00u);
			int found_snd = 0, snd_ok = 0;
			for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
			{
				uint32_t inst = toff + 0x28u + (uint32_t)i * 32u;
				uint32_t grp = b_r32(out_bytes + inst + 0x00u);
				uint32_t naddr = b_r32(out_bytes + inst + 0x10u);
				uint32_t daddr = b_r32(out_bytes + inst + 0x14u);
				if (grp == 'snd!' && naddr >= OF_CE_TAG_BASE && daddr >= OF_CE_TAG_BASE)
				{
					uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
					if (noff < out_size && _stricmp((char const *)(out_bytes + noff), test_clip_tag) == 0)
					{
						uint32_t sd = toff + (daddr - OF_CE_TAG_BASE);
						int32_t pr_cnt = b_rs32(out_bytes + sd + (uint32_t)offsetof(struct sound_definition, pitch_ranges) + 0x00u);
						uint32_t pr_va = b_r32(out_bytes + sd + (uint32_t)offsetof(struct sound_definition, pitch_ranges) + 0x04u);
						found_snd = 1;
						if (pr_cnt > 0 && pr_va >= OF_CE_TAG_BASE)
						{
							uint32_t pr = toff + (pr_va - OF_CE_TAG_BASE);
							int32_t pm_cnt = b_rs32(out_bytes + pr + (uint32_t)offsetof(struct sound_pitch_range, permutations) + 0x00u);
							uint32_t pm_va = b_r32(out_bytes + pr + (uint32_t)offsetof(struct sound_pitch_range, permutations) + 0x04u);
							if (pm_cnt > 0 && pm_va >= OF_CE_TAG_BASE)
							{
								uint32_t pm = toff + (pm_va - OF_CE_TAG_BASE);
								uint16_t comp = b_r16(out_bytes + pm + (uint32_t)offsetof(struct sound_permutation, compression));
								uint32_t smp_sz = b_r32(out_bytes + pm + (uint32_t)offsetof(struct sound_permutation, samples) + 0x00u);
								uint32_t smp_fl = b_r32(out_bytes + pm + (uint32_t)offsetof(struct sound_permutation, samples) + 0x04u);
								uint32_t mth_sz = b_r32(out_bytes + pm + (uint32_t)offsetof(struct sound_permutation, mouth_data) + 0x00u);
								if (comp == 1 && smp_fl == 0 && smp_sz > 0 && mth_sz > 0)
									snd_ok = 1;
								printf("  snd! '%s' comp=%u ext=%lu samples=%lu mouth=%lu\n",
									test_clip_tag, (unsigned)comp, (unsigned long)smp_fl,
									(unsigned long)smp_sz, (unsigned long)mth_sz);
							}
						}
						break;
					}
				}
			}
			{
				uint32_t hb;
				int header_nonzero = 0;
				for (hb = 0x68u; hb < 0x7FCu; hb++)
				{
					if (out_bytes[hb] != 0)
					{
						header_nonzero = 1;
						break;
					}
				}
				printf("  mission: hs_syntax=%lu (sig=0x%08lX) scripts=%ld trig_vols=%ld cams=%ld rec_anims=%ld encs=%ld snd_ok=%d hdr_clean=%d\n",
					(unsigned long)syn_sz, (unsigned long)da_sig, (long)hs_scripts_cnt,
					(long)tv_cnt, (long)cam_cnt, (long)rec_cnt, (long)enc_cnt, snd_ok, header_nonzero ? 0 : 1);
				if (syn_sz != 380076u || da_sig != 'd@t@' || hs_scripts_cnt < 4 ||
					tv_cnt <= 0 || cam_cnt < 2 || rec_cnt < 2 || enc_cnt < 2 || !found_snd || !snd_ok || header_nonzero)
				{
					fprintf(stderr, "OPENFORGE MISSION TEST STRUCTURAL CHECK FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}
		}
		if (mode == 5)
		{
			struct openforge_preflight_report rep;
			char zpath[300] = "", zerr[128] = "";
			int pack_variant_found = 0;
			for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
			{
				uint32_t inst = toff + 0x28u + (uint32_t)i * 32u;
				uint32_t naddr = b_r32(out_bytes + inst + 0x10u);
				if (naddr >= OF_CE_TAG_BASE)
				{
					uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
					if (noff < out_size && strstr((char const *)(out_bytes + noff), "openforge\\variants\\openforge_packs_"))
						pack_variant_found = 1;
				}
			}
			openforge_preflight_run(out_bytes, out_size, &rep);
			if (!openforge_preflight_package_campaign_zip("_tmp_p6_camp", &dst_path, 1, 0, zpath, sizeof(zpath), zerr, sizeof(zerr)))
			{
				fprintf(stderr, "OPENFORGE PHASE6 TEST FAIL: campaign zip: %s\n", zerr);
				free(out_bytes);
				exit(1);
			}
			printf("  phase6 bake+preflight+zip: pack_variant=%d preflight=%d/%d fail=%d zip=%s\n",
				pack_variant_found, rep.pass_count, rep.check_count, rep.fail_count, zpath);
			if (!pack_variant_found || rep.fail_count > 0)
			{
				fprintf(stderr, "OPENFORGE PHASE6 TEST CONTRACT VIOLATION\n");
				free(out_bytes);
				exit(1);
			}
		}
		if (mode == 6)
		{
			uint32_t scnr_handle = b_r32(out_bytes + toff + 0x04u);
			uint16_t scnr_idx = (uint16_t)(scnr_handle & 0xFFFFu);
			uint32_t scnr_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)scnr_idx * 32u + 0x14u);
			uint32_t scnr_foff = toff + (scnr_va - OF_CE_TAG_BASE);
			uint32_t syn_sz = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x00u);
			uint32_t syn_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
			uint32_t syn_foff = toff + (syn_va - OF_CE_TAG_BASE);
			uint32_t da_sig = (syn_foff + sizeof(struct data_array) <= out_size)
				? b_r32(out_bytes + syn_foff + (uint32_t)offsetof(struct data_array, signature))
				: 0u;
			int32_t tv_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes) + 0x00u);
			int32_t enc_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x00u);
			int32_t rec_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations) + 0x00u);
			int32_t scr_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 0x00u);
			uint32_t scr_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 0x04u);
			uint32_t scr_foff = (scr_va >= OF_CE_TAG_BASE) ? (toff + (scr_va - OF_CE_TAG_BASE)) : 0u;
			int muted_type_ok = 1;
			struct of_stock_mission_state const *sm_chk = openforge_stock_mission_get();
			char proj_path[560];
			char *dot;
			FILE *pf;
			int has_stock_ofproj = 0;

			if (stock_muted_script_idx >= 0 && stock_muted_script_idx < scr_cnt &&
				scr_foff && scr_foff + (uint32_t)scr_cnt * 92u <= out_size)
			{
				uint16_t stype = b_r16(out_bytes + scr_foff + (uint32_t)stock_muted_script_idx * 92u + 32u);
				muted_type_ok = (stype == 1u); /* _hs_script_dormant */
			}
			snprintf(proj_path, sizeof(proj_path), "%s", dst_path);
			dot = strrchr(proj_path, '.');
			if (dot) snprintf(dot, sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
			pf = fopen(proj_path, "rb");
			if (pf)
			{
				long psz = 0;
				if (fseek(pf, 0, SEEK_END) == 0 && (psz = ftell(pf)) > 0 && fseek(pf, 0, SEEK_SET) == 0)
				{
					char *pstr = (char *)malloc((size_t)psz + 1u);
					if (pstr)
					{
						size_t nr = fread(pstr, 1, (size_t)psz, pf);
						pstr[nr] = '\0';
						has_stock_ofproj = (strstr(pstr, "STOCK_VOL|") != NULL &&
							strstr(pstr, "STOCK_SQ|") != NULL &&
							strstr(pstr, "STOCK_REC|") != NULL &&
							strstr(pstr, "STOCK_SCR|") != NULL);
						free(pstr);
					}
				}
				fclose(pf);
			}
			printf("  stock_bake: tv=%ld/%d enc=%ld/%d rec=%ld/%d scripts=%ld/%d syn=%lu/0x%08lX muted_ok=%d ofproj=%d\n",
				(long)tv_cnt, sm_chk->vol_count,
				(long)enc_cnt, sm_chk->enc_count,
				(long)rec_cnt, sm_chk->rec_count,
				(long)scr_cnt, sm_chk->script_count,
				(unsigned long)syn_sz, (unsigned long)da_sig,
				muted_type_ok, has_stock_ofproj);
			if (tv_cnt < sm_chk->vol_count || enc_cnt < sm_chk->enc_count ||
				rec_cnt < sm_chk->rec_count || scr_cnt <= sm_chk->script_count ||
				syn_sz != 380076u || da_sig != 'd@t@' || !muted_type_ok || !has_stock_ofproj)
			{
				fprintf(stderr, "OPENFORGE STOCK MISSION TEST BAKE CHECK FAIL\n");
				free(out_bytes);
				exit(1);
			}
		}
	}
	free(out_bytes);
	exit(0);
	return 1;
}
