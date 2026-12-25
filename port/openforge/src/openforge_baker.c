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
#include "devices/device_definitions.h"
#include "game/game_globals.h"
#include "objects/damage_resistances.h"
#include "objects/damage_effect_definitions.h"
#include "physics/collision_model_definitions.h"
#include "scenario/scenario_definitions.h"
#include "hs/hs_scenario_definitions.h"
#include "scenario/scenario.h"
#include "structures/structure_bsp_definitions.h"
#include "sound/sound_definitions.h"
#include "bitmaps/bitmap_group.h"
#include "items/weapon_definitions.h"
#include "units/unit_definitions.h"
#include "units/biped_definitions.h"
#include "physics/physics_definitions.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "cache/cache_files.h"
#include "cache_file_formats.h"
#include "mcc_cache_format.h"
#include "custom_edition_cache.h"
#include "openforge_version.h"
#include "openforge_variants.h"
#include "openforge_cache_builder.h"
#include "openforge_xbox_to_ce.h"
#include "openforge_baker.h"
#include "openforge_env_studio.h"
#include "openforge_mission.h"
#include "openforge_events.h"
#include "openforge_stock_mission.h"
#include "openforge_hs_gen.h"
#include "openforge_audio_import.h"
#include "openforge_packs.h"
#include "openforge_tools.h"
#include "openforge_preflight.h"
#include "openforge_engine.h"

extern void *cache_files_tag_instances(long *count);
extern void platform_translate_path(char const *request, char *buffer, unsigned long size);
#include "openforge_ui_panels.h"
#include "openforge_mcc_hud_fix.h"
#include "openforge_mcc_bitm.h"
#include "openforge_stock_index.h"
#include "openforge_tag_gc.h"
#include "openforge_debug.h"
#include "openforge_lightmap.h"
#include "openforge_profiles.h"
#include "openforge_credits.h"
#include "openforge_migrator.h"
#include "openforge_blam_loader.h"

#include <math.h>

#include <ctype.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#ifdef _WIN32
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#ifndef MOVEFILE_WRITE_THROUGH
#define MOVEFILE_WRITE_THROUGH 0x00000008u
#endif
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
#endif

#undef fopen
#undef fread
#undef fwrite
#undef fflush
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

extern uint32_t openforge_cb_active_tag_base(void);
#define OF_CE_TAG_BASE openforge_cb_active_tag_base()

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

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
extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);

extern char const *mcc_cache_level_name(void);
extern char const *openforge_host_command_line(void);
extern int g_forge_session_enabled;
extern int forge_map_settings_save_lines(char *text, unsigned long text_size);
extern int forge_volumes_save_lines(char *text, unsigned long text_size);
extern int forge_ai_routes_save_lines(char *text, unsigned long text_size);
extern int forge_sections_count(void);
extern int forge_sections_available(void);
extern int forge_sections_loaded(void);
extern void forge_map_settings_level_loading(char const *saved_state_text);
extern void forge_volumes_load_line(char const *line);
extern void forge_ai_routes_load_line(char const *line);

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

static int of_is_reserved_resource_map_path(char const *path)
{
	char const *leaf;
	char const *s1;
	char const *s2;
	if (!path || !path[0])
		return 0;
	if (strstr(path, "..") != NULL)
		return 1;
	s1 = strrchr(path, '\\');
	s2 = strrchr(path, '/');
	leaf = (s1 && s2) ? ((s1 > s2) ? (s1 + 1) : (s2 + 1)) : (s1 ? (s1 + 1) : (s2 ? (s2 + 1) : path));
	if (_stricmp(leaf, "bitmaps.map") == 0 ||
		_stricmp(leaf, "sounds.map") == 0 ||
		_stricmp(leaf, "loc.map") == 0 ||
		_stricmp(leaf, "ui.map") == 0 ||
		_stricmp(leaf, "bitmaps") == 0 ||
		_stricmp(leaf, "sounds") == 0 ||
		_stricmp(leaf, "loc") == 0 ||
		_stricmp(leaf, "ui") == 0)
		return 1;
	return 0;
}

static int of_move_replace_atomic(char const *src_path, char const *dst_path, int write_through)
{
#ifdef _WIN32
	DWORD flags = MOVEFILE_REPLACE_EXISTING | (write_through ? MOVEFILE_WRITE_THROUGH : 0u);
	return MoveFileExA(src_path, dst_path, flags) != 0;
#else
	(void)write_through;
	return rename(src_path, dst_path) == 0;
#endif
}

static void of_rotate_backups(char const *dst_path)
{
	char b1[560], b2[560], b3[560];
	snprintf(b1, sizeof(b1), "%s.bak1", dst_path);
	snprintf(b2, sizeof(b2), "%s.bak2", dst_path);
	snprintf(b3, sizeof(b3), "%s.bak3", dst_path);
	(void)of_move_replace_atomic(b2, b3, 0);
	(void)of_move_replace_atomic(b1, b2, 0);
	(void)of_move_replace_atomic(dst_path, b1, 0);
}

static int of_atomic_write_with_backups(char const *dst_path, uint8_t const *data, uint32_t size)
{
	char tmp_path[560];
	char b1[560];
	FILE *f;
	int write_ok;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
	snprintf(b1, sizeof(b1), "%s.bak1", dst_path);
	f = fopen(tmp_path, "wb");
	if (!f)
		return 0;
	write_ok = (fwrite(data, 1, size, f) == size);
	if (fflush(f) != 0)
		write_ok = 0;
	if (fclose(f) != 0)
		write_ok = 0;
	if (!write_ok)
	{
		remove(tmp_path);
		return 0;
	}

	of_rotate_backups(dst_path);
	if (!of_move_replace_atomic(tmp_path, dst_path, 1))
	{
		(void)of_move_replace_atomic(b1, dst_path, 0);
		remove(tmp_path);
		return 0;
	}
	return 1;
}

static int of_atomic_write_with_prev(
	char const *dst_path,
	char const *hdr,
	size_t hdr_len,
	char const *body,
	size_t body_len)
{
	char tmp_path[560];
	char prev_path[560];
	FILE *f;
	int write_ok;
	int has_existing = 0;

	if (!dst_path || !dst_path[0] || !hdr || !body)
		return 0;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
	snprintf(prev_path, sizeof(prev_path), "%s.prev", dst_path);
	f = fopen(tmp_path, "wb");
	if (!f)
		return 0;
	write_ok = (fwrite(hdr, 1, hdr_len, f) == hdr_len) && (fwrite(body, 1, body_len, f) == body_len);
	if (fflush(f) != 0)
		write_ok = 0;
	if (fclose(f) != 0)
		write_ok = 0;
	if (!write_ok)
	{
		remove(tmp_path);
		return 0;
	}

	f = fopen(dst_path, "rb");
	if (f)
	{
		has_existing = 1;
		fclose(f);
	}
	if (has_existing)
	{
		if (!of_move_replace_atomic(dst_path, prev_path, 0))
		{
			remove(tmp_path);
			return 0;
		}
	}
	if (!of_move_replace_atomic(tmp_path, dst_path, 1))
	{
		if (has_existing)
			(void)of_move_replace_atomic(prev_path, dst_path, 0);
		remove(tmp_path);
		return 0;
	}
	return 1;
}

static uint32_t of_crc32_skip_cr(void const *data, size_t len)
{
	unsigned char const *bytes = (unsigned char const *)data;
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;

	if (!bytes || len == 0)
		return 0u;
	for (i = 0; i < len; i++)
	{
		unsigned char ch = bytes[i];
		int bit;
		if (ch == '\r')
			continue;
		crc ^= (uint32_t)ch;
		for (bit = 0; bit < 8; bit++)
		{
			if (crc & 1u)
				crc = (crc >> 1) ^ 0xEDB88320u;
			else
				crc >>= 1;
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

static int of_parse_hex_u32_exact8(char const *str, uint32_t *out_val)
{
	uint32_t v = 0;
	int i;

	if (!str || !out_val)
		return 0;
	while (*str == ' ' || *str == '\t')
		str++;
	for (i = 0; i < 8; i++)
	{
		unsigned char c = (unsigned char)str[i];
		uint32_t nib;
		if (c >= '0' && c <= '9')
			nib = (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			nib = (uint32_t)(10 + (c - 'a'));
		else if (c >= 'A' && c <= 'F')
			nib = (uint32_t)(10 + (c - 'A'));
		else
			return 0;
		v = (v << 4) | nib;
	}
	if (str[8] != '\0' && str[8] != ' ' && str[8] != '\t')
		return 0;
	*out_val = v;
	return 1;
}

static int of_ofproj_verify_checksum(char const *text, size_t len)
{
	char const *cur = text;
	char const *end = text + len;
	char const *state_start = NULL;
	int has_checksum = 0;
	uint32_t expected_crc = 0;

	if (!text || len == 0)
		return 0;
	while (cur < end)
	{
		char const *line_start = cur;
		size_t llen = 0;
		char line[256];

		while (cur + llen < end && cur[llen] != '\r' && cur[llen] != '\n')
			llen++;
		cur += llen;
		while (cur < end && (*cur == '\r' || *cur == '\n'))
			cur++;

		if (llen >= sizeof(line))
			llen = sizeof(line) - 1u;
		memcpy(line, line_start, llen);
		line[llen] = '\0';

		if (strcmp(line, "[ProjectState]") == 0)
		{
			state_start = line_start;
			break;
		}
		if (strncmp(line, "Checksum=", 9) == 0)
		{
			if (!of_parse_hex_u32_exact8(line + 9, &expected_crc))
				return 0;
			has_checksum = 1;
		}
	}
	if (!has_checksum)
		return 1;
	if (!state_start)
		return 0;
	return of_crc32_skip_cr(state_start, (size_t)(end - state_start)) == expected_crc;
}

static int of_baker_write_ofproj_ex(
	char const *proj_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits,
	char const *extra_body_line)
{
	char body_tmp[560];
	char header_buf[1024];
	FILE *f;
	long body_sz = 0;
	char *body_mem = NULL;
	uint32_t body_crc;
	int hlen;
	int ok = 0;
	int32_t i;

	if (!proj_path || !proj_path[0])
		return 0;
	snprintf(body_tmp, sizeof(body_tmp), "%s.body.tmp", proj_path);
	f = fopen(body_tmp, "wb");
	if (!f)
		return 0;
	fprintf(f, "[ProjectState]\r\n");
	if (edits)
	{
		if (edits->clear_stock_objects)
			fprintf(f, "ClearStockObjects=1\r\n");
		for (i = 0; i < edits->default_edit_count; i++)
		{
			struct forge_default_object_edit const *de = &edits->default_edits[i];
			if (!de->active)
				continue;
			fprintf(f, "DEFAULT_EDIT|%u|%d|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%s\r\n",
				(unsigned)de->group_tag, (int)de->deleted,
				de->orig_x, de->orig_y, de->orig_z,
				de->new_x, de->new_y, de->new_z,
				de->new_yaw, de->new_pitch, de->new_roll,
				de->tag_path);
			if (de->scenario_category >= 0 && de->scenario_block_index >= 0)
				fprintf(f, "DEFAULT_INDEX|%d|%d|%d\r\n", (int)i, (int)de->scenario_category, (int)de->scenario_block_index);
			if (!de->deleted && (de->physics_mode != 0 || de->respawn_timer_sec > 0 || de->group_id != 0))
				fprintf(f, "DEFAULT_PROPS|%d|%u|%d|%u\r\n", (int)i, (unsigned)de->physics_mode, (int)de->respawn_timer_sec, (unsigned)de->group_id);
		}
		for (i = 0; i < edits->placed_object_count; i++)
		{
			struct forge_placed_object_entry const *po = &edits->placed_objects[i];
			if (!po->active && !po->tag_path[0])
				continue;
			fprintf(f, "OBJECT|0x%08lX|%s|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d\r\n",
				(unsigned long)po->group_tag, po->tag_path,
				po->x, po->y, po->z, po->yaw, po->pitch, po->roll, (int)po->team_index);
			if (po->physics_mode != 0 || po->respawn_timer_sec > 0 || po->group_id != 0)
				fprintf(f, "OBJECT_PROPS|%u|%d|%u\r\n", (unsigned)po->physics_mode, (int)po->respawn_timer_sec, (unsigned)po->group_id);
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
		fprintf(f,
			"VARIANT_EX|%s|%.3f|%.3f|%.3f|%.3f|%d|%.2f|%.2f|%u|%.3f|%.3f|%u|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%s|%s\r\n",
			v->name, v->fire_rate_mult, v->mag_mult, v->ammo_mult, v->spread_mult,
			(int)v->zoom_levels, v->zoom_min, v->zoom_max, (unsigned)v->pack_a_punch_linked,
			v->accel_mult, v->gravity_mult, (unsigned)v->seats_mode,
			v->player_speed_mult, v->jump_mult, v->light_intensity_mult,
			v->tint_rgb[0], v->tint_rgb[1], v->tint_rgb[2],
			v->projectile_path[0] ? v->projectile_path : "-",
			v->turret_weapon_path[0] ? v->turret_weapon_path : "-");
	}
	openforge_env_write_ofproj(f);
	openforge_tag_gc_write_ofproj(f);
	openforge_mission_write_ofproj(f);
	openforge_events_write_ofproj(f);
	openforge_3d_bookmarks_write_ofproj(f);
	openforge_3d_locked_write_ofproj(f);
	if (extra_body_line && extra_body_line[0])
		fprintf(f, "%s", extra_body_line);
	if (fflush(f) != 0 || ferror(f))
	{
		fclose(f);
		remove(body_tmp);
		return 0;
	}
	fclose(f);

	f = fopen(body_tmp, "rb");
	if (!f)
	{
		remove(body_tmp);
		return 0;
	}
	if (fseek(f, 0, SEEK_END) != 0 || (body_sz = ftell(f)) <= 0 || body_sz >= 8L * 1024L * 1024L || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		remove(body_tmp);
		return 0;
	}
	body_mem = (char *)malloc((size_t)body_sz + 1u);
	if (!body_mem || fread(body_mem, 1, (size_t)body_sz, f) != (size_t)body_sz)
	{
		free(body_mem);
		fclose(f);
		remove(body_tmp);
		return 0;
	}
	fclose(f);
	remove(body_tmp);

	body_crc = of_crc32_skip_cr(body_mem, (size_t)body_sz);
	hlen = snprintf(header_buf, sizeof(header_buf),
		"[OpenForge Project]\r\n"
		"FormatVersion=2\r\n"
		"Checksum=%08x\r\n"
		"version=%s\r\n"
		"map=%s\r\n"
		"base=%s\r\n"
		"placed=%d\r\n"
		"variants=%d\r\n",
		(unsigned)body_crc,
		OPENFORGE_VERSION_STRING,
		output_map_name ? output_map_name : "",
		src_map_path ? src_map_path : "",
		edits ? (int)edits->placed_object_count : 0,
		openforge_variants_count());
	if (hlen > 0 && (size_t)hlen < sizeof(header_buf))
		ok = of_atomic_write_with_prev(proj_path, header_buf, (size_t)hlen, body_mem, (size_t)body_sz);
	free(body_mem);
	return ok;
}

int openforge_baker_write_ofproj_path(
	char const *proj_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits)
{
	return of_baker_write_ofproj_ex(proj_path, src_map_path, output_map_name, edits, NULL);
}

static void of_write_ofproj(
	char const *dst_map_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits)
{
	char proj_path[560];
	char *dot;

	snprintf(proj_path, sizeof(proj_path), "%s", dst_map_path);
	dot = strrchr(proj_path, '.');
	if (dot)
		snprintf(dot, sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
	else
		strncat(proj_path, ".ofproj", sizeof(proj_path) - strlen(proj_path) - 1);

	openforge_baker_write_ofproj_path(proj_path, src_map_path, output_map_name, edits);
}

int openforge_baker_load_ofproj_studio_state(char const *proj_path)
{
	char prev_path[560];
	FILE *f = NULL;
	long sz = 0;
	char *txt = NULL;
	char *cur;
	int attempt;

	if (!proj_path || !proj_path[0])
		return 0;
	snprintf(prev_path, sizeof(prev_path), "%s.prev", proj_path);
	for (attempt = 0; attempt < 2; attempt++)
	{
		char const *cand = (attempt == 0) ? proj_path : prev_path;
		f = fopen(cand, "rb");
		if (!f)
			continue;
		if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || sz >= 8L * 1024L * 1024L || fseek(f, 0, SEEK_SET) != 0)
		{
			fclose(f);
			continue;
		}
		txt = (char *)malloc((size_t)sz + 1u);
		if (!txt)
		{
			fclose(f);
			return 0;
		}
		if (fread(txt, 1, (size_t)sz, f) != (size_t)sz)
		{
			free(txt);
			txt = NULL;
			fclose(f);
			continue;
		}
		txt[sz] = '\0';
		fclose(f);
		if (of_ofproj_verify_checksum(txt, (size_t)sz))
		{
			if (attempt == 1)
				platform_log("Forge: '%s' failed checksum/read; recovered '%s'", proj_path, prev_path);
			break;
		}
		platform_log("Forge: '%s' failed FormatVersion=2 CRC32 check", cand);
		free(txt);
		txt = NULL;
	}
	if (!txt)
		return 0;

	forge_map_settings_level_loading(txt);
	openforge_variants_clear();
	openforge_tag_gc_reset();
	openforge_env_level_reset();
	openforge_mission_level_reset();
	openforge_events_reset();
	openforge_audio_level_reset();
	openforge_stock_mission_reset();

	cur = txt;
	while (*cur)
	{
		char *eol = strpbrk(cur, "\r\n");
		if (eol) *eol = '\0';
		if (cur[0])
		{
			if (strncmp(cur, "VARIANT|", 8) == 0)
			{
				char vname[64] = "", vpath[256] = "";
				unsigned long vgrp = 0;
				float vscale = 1.0f, vhp = 1.0f, vsh = 1.0f, vsp = 1.0f, vdmg = 1.0f;
				int vresp = 0;
				unsigned int vcol = 0, vphys = 0;
				if (sscanf(cur + 8, "%63[^|]|0x%lx|%255[^|]|%f|%f|%f|%f|%f|%d|%u|%u",
						vname, &vgrp, vpath, &vscale, &vhp, &vsh, &vsp, &vdmg, &vresp, &vcol, &vphys) == 11)
				{
					int vidx = -1;
					if (openforge_variants_create_from_source(vname, (uint32_t)vgrp, vpath, 0, vscale, &vidx) && vidx >= 0)
					{
						struct openforge_variant_entry *ve = openforge_variants_get_mut(vidx);
						if (ve)
						{
							ve->scale = vscale;
							ve->health_mult = vhp;
							ve->shield_mult = vsh;
							ve->speed_mult = vsp;
							ve->damage_mult = vdmg;
							ve->respawn_seconds = (int16_t)vresp;
							ve->color_perm = (uint8_t)vcol;
							ve->physics_mode = (uint8_t)vphys;
						}
					}
				}
			}
			else if (strncmp(cur, "VARIANT_EX|", 11) == 0)
			{
				char vname[64] = "", proj[128] = "", turr[128] = "";
				float rof = 1.0f, mag = 1.0f, ammo = 1.0f, spr = 1.0f, zmin = 2.0f, zmax = 8.0f;
				float acc = 1.0f, grav = 1.0f, pspd = 1.0f, jmp = 1.0f, lint = 1.0f, tr = 1.0f, tg = 1.0f, tb = 1.0f;
				int zlvl = -1;
				unsigned int pap = 0, seats = 0;
				if (sscanf(cur + 11, "%63[^|]|%f|%f|%f|%f|%d|%f|%f|%u|%f|%f|%u|%f|%f|%f|%f|%f|%f|%127[^|]|%127[^\r\n]",
						vname, &rof, &mag, &ammo, &spr, &zlvl, &zmin, &zmax, &pap,
						&acc, &grav, &seats, &pspd, &jmp, &lint, &tr, &tg, &tb, proj, turr) >= 18)
				{
					int vidx = openforge_variants_find_by_name(vname);
					struct openforge_variant_entry *ve = (vidx >= 0) ? openforge_variants_get_mut(vidx) : NULL;
					if (ve)
					{
						ve->fire_rate_mult = rof; ve->mag_mult = mag; ve->ammo_mult = ammo; ve->spread_mult = spr;
						ve->zoom_levels = (int16_t)zlvl; ve->zoom_min = zmin; ve->zoom_max = zmax;
						ve->pack_a_punch_linked = (uint8_t)pap;
						ve->accel_mult = acc; ve->gravity_mult = grav; ve->seats_mode = (uint8_t)seats;
						ve->player_speed_mult = pspd; ve->jump_mult = jmp; ve->light_intensity_mult = lint;
						ve->tint_rgb[0] = tr; ve->tint_rgb[1] = tg; ve->tint_rgb[2] = tb;
						if (proj[0] && strcmp(proj, "-") != 0) snprintf(ve->projectile_path, sizeof(ve->projectile_path), "%s", proj);
						if (turr[0] && strcmp(turr, "-") != 0) snprintf(ve->turret_weapon_path, sizeof(ve->turret_weapon_path), "%s", turr);
					}
				}
			}
			else if (strncmp(cur, "VOLUME|", 7) == 0)
			{
				forge_volumes_load_line(cur);
			}
			else if (strncmp(cur, "AI_ROUTE|", 9) == 0)
			{
				forge_ai_routes_load_line(cur);
			}
			else if (!openforge_tag_gc_parse_ofproj_line(cur) &&
					 !openforge_env_parse_ofproj_line(cur) &&
					 !openforge_3d_bookmarks_parse_ofproj(cur) &&
					 !openforge_3d_locked_parse_ofproj(cur) &&
					 !openforge_events_parse_ofproj_line(cur))
			{
				openforge_mission_parse_ofproj_line(cur);
			}
		}
		if (!eol) break;
		cur = eol + 1;
		while (*cur == '\r' || *cur == '\n') cur++;
	}

	free(txt);
	openforge_events_rebind_live_after_load();
	openforge_3d_apply_pending_locks();
	openforge_env_apply_live();
	return 1;
}

static void of_ensure_autosave_dir(void)
{
	char d1[560], d2[560];
	platform_translate_path("d:\\OpenForge", d1, (unsigned long)sizeof(d1));
	platform_translate_path("d:\\OpenForge\\autosave", d2, (unsigned long)sizeof(d2));
	_mkdir(d1);
	_mkdir(d2);
}

static uint32_t s_autosave_seq = 0;

int openforge_baker_write_autosave_slot(
	int slot,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits)
{
	char vpath[128], path[560], seq_line[64];

	if (slot < 0 || slot > 2)
		slot = 0;
	of_ensure_autosave_dir();
	snprintf(vpath, sizeof(vpath), "d:\\OpenForge\\autosave\\autosave_%d.ofproj", slot);
	platform_translate_path(vpath, path, (unsigned long)sizeof(path));
	s_autosave_seq++;
	snprintf(seq_line, sizeof(seq_line), "AUTOSAVE_SEQ|%lu|%d\r\n", (unsigned long)s_autosave_seq, slot);
	return of_baker_write_ofproj_ex(path, src_map_path, output_map_name, edits, seq_line);
}

int openforge_baker_autosave_find_latest(char *out_path, size_t out_sz, char *out_map, size_t out_map_sz, int *out_slot)
{
	int s, best_slot = -1;
	unsigned long best_seq = 0;
	char best_map[128], best_path[560];

	best_map[0] = '\0';
	best_path[0] = '\0';
	for (s = 0; s < 3; s++)
	{
		char vpath[128], cand[560];
		FILE *f;
		char line[512];
		unsigned long seq = (unsigned long)(s + 1);
		char map_name[128];

		map_name[0] = '\0';
		snprintf(vpath, sizeof(vpath), "d:\\OpenForge\\autosave\\autosave_%d.ofproj", s);
		platform_translate_path(vpath, cand, (unsigned long)sizeof(cand));
		f = fopen(cand, "rb");
		if (!f) continue;
		while (fgets(line, sizeof(line), f))
		{
			char *eol = strpbrk(line, "\r\n");
			if (eol) *eol = '\0';
			if (strncmp(line, "map=", 4) == 0 && !map_name[0])
				snprintf(map_name, sizeof(map_name), "%s", line + 4);
			else if (strncmp(line, "base=", 5) == 0 && !map_name[0])
				snprintf(map_name, sizeof(map_name), "%s", line + 5);
			else if (strncmp(line, "AUTOSAVE_SEQ|", 13) == 0)
				seq = strtoul(line + 13, NULL, 10) + 100u;
		}
		fclose(f);
		if (best_slot < 0 || seq > best_seq)
		{
			best_seq = seq;
			best_slot = s;
			snprintf(best_map, sizeof(best_map), "%s", map_name);
			snprintf(best_path, sizeof(best_path), "%s", cand);
		}
	}
	if (best_slot < 0)
		return 0;
	if (out_slot) *out_slot = best_slot;
	if (out_map && out_map_sz > 0) snprintf(out_map, out_map_sz, "%s", best_map);
	if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", best_path);
	return 1;
}

int openforge_baker_load_autosave_slot(int slot, char *out_map_buf, size_t out_map_sz)
{
	char vpath[128], path[560];
	FILE *f;
	char line[512];
	char map_name[128];

	if (slot < 0 || slot > 2)
		return 0;
	snprintf(vpath, sizeof(vpath), "d:\\OpenForge\\autosave\\autosave_%d.ofproj", slot);
	platform_translate_path(vpath, path, (unsigned long)sizeof(path));
	if (!openforge_baker_load_ofproj_studio_state(path))
		return 0;

	map_name[0] = '\0';
	f = fopen(path, "rb");
	if (f)
	{
		while (fgets(line, sizeof(line), f))
		{
			char *eol = strpbrk(line, "\r\n");
			if (eol) *eol = '\0';
			if (strncmp(line, "map=", 4) == 0 && line[4])
				snprintf(map_name, sizeof(map_name), "%s", line + 4);
			else if (strncmp(line, "OBJECT|", 7) == 0 && global_scenario_try_and_get())
			{
				unsigned long gt = 0;
				char tp[256] = "";
				float ox = 0.0f, oy = 0.0f, oz = 0.0f, oyaw = 0.0f, opitch = 0.0f, oroll = 0.0f;
				int team = 0;
				if (sscanf(line + 7, "0x%lx|%255[^|]|%f|%f|%f|%f|%f|%f|%d",
						&gt, tp, &ox, &oy, &oz, &oyaw, &opitch, &oroll, &team) >= 6)
				{
					int32_t k, dup = 0;
					for (k = 0; k < g_forge.live_instance_count; k++)
					{
						struct forge_live_instance const *li = &g_forge.live_instances[k];
						if (!li->active || li->group_tag != (uint32_t)gt) continue;
						if (fabsf(li->x - ox) < 0.05f && fabsf(li->y - oy) < 0.05f && fabsf(li->z - oz) < 0.05f &&
							strcmp(li->tag_path, tp) == 0)
						{
							dup = 1;
							break;
						}
					}
					if (!dup)
						forge_3d_spawn_object_at((uint32_t)gt, tp, 1, ox, oy, oz, oyaw, opitch, oroll, (int16_t)team, 1);
				}
			}
		}
		fclose(f);
	}
	openforge_3d_apply_pending_locks();
	if (out_map_buf && out_map_sz > 0)
		snprintf(out_map_buf, out_map_sz, "%s", map_name);
	return 1;
}

void openforge_baker_autosave_set_lock(int active, char const *map_name)
{
	char lock_path[560];
	platform_translate_path("d:\\OpenForge\\autosave\\session_active.lock", lock_path, (unsigned long)sizeof(lock_path));
	if (!active)
	{
		remove(lock_path);
		return;
	}
	of_ensure_autosave_dir();
	{
		FILE *f = fopen(lock_path, "wb");
		if (f)
		{
			fprintf(f, "map=%s\r\nactive=1\r\n", map_name ? map_name : "");
			fclose(f);
		}
	}
}

int openforge_baker_autosave_is_dirty_lock(char *out_map, size_t out_map_sz)
{
	char lock_path[560];
	FILE *f;
	char line[256];
	platform_translate_path("d:\\OpenForge\\autosave\\session_active.lock", lock_path, (unsigned long)sizeof(lock_path));
	f = fopen(lock_path, "rb");
	if (out_map && out_map_sz > 0) out_map[0] = '\0';
	if (!f) return 0;
	while (fgets(line, sizeof(line), f))
	{
		if (strncmp(line, "map=", 4) == 0 && out_map && out_map_sz > 0)
		{
			char *eol = strpbrk(line + 4, "\r\n");
			if (eol) *eol = '\0';
			snprintf(out_map, out_map_sz, "%s", line + 4);
		}
	}
	fclose(f);
	return 1;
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
		int is_obj_group = (v->source_group_tag == 'bipd' || v->source_group_tag == 'vehi' ||
			v->source_group_tag == 'weap' || v->source_group_tag == 'eqip' ||
			v->source_group_tag == 'garb' || v->source_group_tag == 'proj' ||
			v->source_group_tag == 'scen' || v->source_group_tag == 'mach' ||
			v->source_group_tag == 'ctrl' || v->source_group_tag == 'lifi' ||
			v->source_group_tag == 'plac' || v->source_group_tag == 'ssce');

		if (!v || !v->active || !v->source_tag_path[0])
			continue;

		of_slugify(v->name, slug, sizeof(slug));
		snprintf(var_tag_name, sizeof(var_tag_name), "openforge\\variants\\%s", slug);

		var_idx = openforge_cb_clone_tag(
			io_ce_buf, io_ce_size, tag_data_offset, scnr_off,
			v->source_group_tag, v->source_tag_path, var_tag_name,
			&var_foff, &var_handle, &var_name_addr);
		if (var_idx < 0 || !var_foff)
			continue;

		if (is_obj_group)
		{
			if (var_foff + sizeof(struct _object_definition) > *io_ce_size)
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
				uint32_t coll_handle = b_r32(*io_ce_buf + coll_ref_off + 0x0Cu);
				uint32_t coll_naddr = 0u;
				if (coll_handle != 0xFFFFFFFFu && tag_data_offset + 0x10u <= *io_ce_size)
				{
					int32_t tc = b_rs32(*io_ce_buf + tag_data_offset + 0x0Cu);
					int32_t ti = (int32_t)(coll_handle & 0xFFFFu);
					if (ti >= 0 && ti < tc && tag_data_offset + 0x28u + (uint64_t)(uint32_t)(ti + 1) * 32u <= *io_ce_size)
						coll_naddr = b_r32(*io_ce_buf + tag_data_offset + 0x28u + (uint32_t)ti * 32u + 0x10u);
				}
				if (coll_naddr < OF_CE_TAG_BASE)
					coll_naddr = b_r32(*io_ce_buf + coll_ref_off + 0x04u);
				if (coll_naddr >= OF_CE_TAG_BASE)
				{
					uint64_t coll_nfoff64 = (uint64_t)tag_data_offset + (uint64_t)(coll_naddr - OF_CE_TAG_BASE);
					if (coll_nfoff64 < *io_ce_size)
					{
						uint32_t coll_nfoff = (uint32_t)coll_nfoff64;
						char const *coll_src_name = (char const *)(*io_ce_buf + coll_nfoff);
						size_t rem_bytes = (size_t)(*io_ce_size - coll_nfoff);
						char const *nul = (char const *)memchr(coll_src_name, '\0', rem_bytes);
						if (nul)
						{
							char coll_src_copy[256];
							uint32_t c_foff = 0, c_handle = 0xFFFFFFFFu, c_naddr = 0;
							int32_t c_idx;
							snprintf(coll_src_copy, sizeof(coll_src_copy), "%.255s", coll_src_name);
							snprintf(coll_tag_name, sizeof(coll_tag_name), "openforge\\variants\\%s_coll", slug);
							c_idx = openforge_cb_clone_tag(
								io_ce_buf, io_ce_size, tag_data_offset, scnr_off,
								'coll', coll_src_copy, coll_tag_name,
								&c_foff, &c_handle, &c_naddr);
							if (c_idx >= 0 && c_foff && (uint64_t)c_foff + sizeof(struct collision_model) <= *io_ce_size)
							{
								uint32_t hp_off = c_foff + (uint32_t)offsetof(struct collision_model, resistance.maximum_body_vitality);
								uint32_t sp_off = c_foff + (uint32_t)offsetof(struct collision_model, resistance.maximum_shield_vitality);
								b_wf32(*io_ce_buf + hp_off, b_rf32(*io_ce_buf + hp_off) * v->health_mult);
								b_wf32(*io_ce_buf + sp_off, b_rf32(*io_ce_buf + sp_off) * v->shield_mult);
								b_w32(*io_ce_buf + coll_ref_off + 0x04u, c_naddr);
								b_w32(*io_ce_buf + coll_ref_off + 0x0Cu, c_handle);
							}
						}
					}
				}
			}
		}
		else if (v->source_group_tag == 'ligh')
		{
			if ((uint64_t)var_foff + 0x160u > *io_ce_size)
				continue;
		}

		/* Apply vehicle speed/accel/turret/seat overrides natively */
		if (v->source_group_tag == 'vehi' && var_foff + 0x310u <= *io_ce_size)
		{
			if (v->speed_mult != 1.0f)
			{
				b_wf32(*io_ce_buf + var_foff + 0x2F8u, b_rf32(*io_ce_buf + var_foff + 0x2F8u) * v->speed_mult);
				b_wf32(*io_ce_buf + var_foff + 0x2FCu, b_rf32(*io_ce_buf + var_foff + 0x2FCu) * v->speed_mult);
			}
			if (v->accel_mult != 1.0f)
			{
				b_wf32(*io_ce_buf + var_foff + 0x300u, b_rf32(*io_ce_buf + var_foff + 0x300u) * v->accel_mult);
				b_wf32(*io_ce_buf + var_foff + 0x304u, b_rf32(*io_ce_buf + var_foff + 0x304u) * v->accel_mult);
			}
			if (v->turret_weapon_path[0])
			{
				struct forge_byte_buf view;
				int32_t tw_idx;
				view.data = *io_ce_buf; view.size = *io_ce_size; view.capacity = *io_ce_size;
				tw_idx = openforge_cb_out_find_tag(&view, tag_data_offset, 'weap', v->turret_weapon_path);
				if (tw_idx >= 0)
				{
					uint32_t iw_off = var_foff + (uint32_t)offsetof(struct unit_definition, unit.initial_weapons);
					int32_t iw_cnt = b_rs32(*io_ce_buf + iw_off);
					uint32_t iw_addr = b_r32(*io_ce_buf + iw_off + 0x04u);
					uint32_t tio = tag_data_offset + 0x28u + (uint32_t)tw_idx * 32u;
					if (iw_cnt > 0 && iw_addr >= OF_CE_TAG_BASE && tio + 32u <= *io_ce_size)
					{
						uint32_t iw_arr = tag_data_offset + (iw_addr - OF_CE_TAG_BASE);
						if (iw_arr + 16u <= *io_ce_size)
						{
							b_w32(*io_ce_buf + iw_arr + 0x04u, b_r32(*io_ce_buf + tio + 0x10u));
							b_w32(*io_ce_buf + iw_arr + 0x0Cu, b_r32(*io_ce_buf + tio + 0x0Cu));
						}
					}
				}
			}
			if (v->seats_mode != 0)
			{
				uint32_t st_off = var_foff + (uint32_t)offsetof(struct unit_definition, unit.seats);
				int32_t st_cnt = b_rs32(*io_ce_buf + st_off);
				uint32_t st_addr = b_r32(*io_ce_buf + st_off + 0x04u);
				if (st_cnt > 0 && st_addr >= OF_CE_TAG_BASE)
				{
					uint32_t st_arr = tag_data_offset + (st_addr - OF_CE_TAG_BASE);
					int32_t si;
					for (si = 0; si < st_cnt && st_arr + (uint32_t)(si + 1) * (uint32_t)sizeof(struct unit_seat) <= *io_ce_size; si++)
					{
						uint32_t fl_off = st_arr + (uint32_t)si * (uint32_t)sizeof(struct unit_seat);
						uint32_t fl = b_r32(*io_ce_buf + fl_off);
						if (v->seats_mode == 1 && (fl & (1u << 2)) == 0u) /* Driver Only: hide non-driver seats */
							b_w32(*io_ce_buf + fl_off, fl | 1u);
						else if (v->seats_mode == 2 && (fl & (1u << 3)) != 0u) /* Lock Gunner */
							b_w32(*io_ce_buf + fl_off, fl | 1u);
					}
				}
			}
		}

		/* Apply weapon ROF / magazine / ammo / spread / zoom / projectile overrides natively */
		if (v->source_group_tag == 'weap' && var_foff + sizeof(struct weapon_definition) <= *io_ce_size)
		{
			if (v->zoom_levels >= 0)
			{
				b_w16(*io_ce_buf + var_foff + (uint32_t)offsetof(struct weapon_definition, weapon.zoom_level_count), (uint16_t)v->zoom_levels);
				b_wf32(*io_ce_buf + var_foff + (uint32_t)offsetof(struct weapon_definition, weapon.zoom_magnification_minimum), v->zoom_min);
				b_wf32(*io_ce_buf + var_foff + (uint32_t)offsetof(struct weapon_definition, weapon.zoom_magnification_maximum), v->zoom_max);
			}
			if (v->mag_mult != 1.0f || v->ammo_mult != 1.0f)
			{
				uint32_t mg_off = var_foff + (uint32_t)offsetof(struct weapon_definition, weapon.magazines);
				int32_t mg_cnt = b_rs32(*io_ce_buf + mg_off);
				uint32_t mg_addr = b_r32(*io_ce_buf + mg_off + 0x04u);
				if (mg_cnt > 0 && mg_addr >= OF_CE_TAG_BASE)
				{
					uint32_t mg_arr = tag_data_offset + (mg_addr - OF_CE_TAG_BASE);
					int32_t mi;
					for (mi = 0; mi < mg_cnt && mg_arr + (uint32_t)(mi + 1) * (uint32_t)sizeof(struct weapon_magazine_definition) <= *io_ce_size; mi++)
					{
						uint32_t base_m = mg_arr + (uint32_t)mi * (uint32_t)sizeof(struct weapon_magazine_definition);
						uint32_t o_ri = base_m + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_total_initial);
						uint32_t o_rm = base_m + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_total_maximum);
						uint32_t o_rl = base_m + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_loaded_maximum);
						uint32_t o_rr = base_m + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_reloaded);
						int ri = (int)((float)(int16_t)b_r16(*io_ce_buf + o_ri) * v->ammo_mult + 0.5f);
						int rm = (int)((float)(int16_t)b_r16(*io_ce_buf + o_rm) * v->ammo_mult + 0.5f);
						int rl = (int)((float)(int16_t)b_r16(*io_ce_buf + o_rl) * v->mag_mult + 0.5f);
						int rr = (int)((float)(int16_t)b_r16(*io_ce_buf + o_rr) * v->mag_mult + 0.5f);
						if (ri > 0) b_w16(*io_ce_buf + o_ri, (uint16_t)(ri > 32000 ? 32000 : ri));
						if (rm > 0) b_w16(*io_ce_buf + o_rm, (uint16_t)(rm > 32000 ? 32000 : rm));
						if (rl > 0) b_w16(*io_ce_buf + o_rl, (uint16_t)(rl > 32000 ? 32000 : rl));
						if (rr > 0) b_w16(*io_ce_buf + o_rr, (uint16_t)(rr > 32000 ? 32000 : rr));
					}
				}
			}
			if (v->fire_rate_mult != 1.0f || v->spread_mult != 1.0f || v->projectile_path[0])
			{
				uint32_t tr_off = var_foff + (uint32_t)offsetof(struct weapon_definition, weapon.triggers);
				int32_t tr_cnt = b_rs32(*io_ce_buf + tr_off);
				uint32_t tr_addr = b_r32(*io_ce_buf + tr_off + 0x04u);
				int32_t pj_idx = -1;
				if (v->projectile_path[0])
				{
					struct forge_byte_buf view;
					view.data = *io_ce_buf; view.size = *io_ce_size; view.capacity = *io_ce_size;
					pj_idx = openforge_cb_out_find_tag(&view, tag_data_offset, 'proj', v->projectile_path);
				}
				if (tr_cnt > 0 && tr_addr >= OF_CE_TAG_BASE)
				{
					uint32_t tr_arr = tag_data_offset + (tr_addr - OF_CE_TAG_BASE);
					int32_t ti;
					for (ti = 0; ti < tr_cnt && tr_arr + (uint32_t)(ti + 1) * (uint32_t)sizeof(struct weapon_trigger_definition) <= *io_ce_size; ti++)
					{
						uint32_t base_t = tr_arr + (uint32_t)ti * (uint32_t)sizeof(struct weapon_trigger_definition);
						if (v->fire_rate_mult != 1.0f)
						{
							uint32_t o_ir = base_t + (uint32_t)offsetof(struct weapon_trigger_definition, initial_rate_of_fire);
							uint32_t o_fr = base_t + (uint32_t)offsetof(struct weapon_trigger_definition, final_rate_of_fire);
							b_wf32(*io_ce_buf + o_ir, b_rf32(*io_ce_buf + o_ir) * v->fire_rate_mult);
							b_wf32(*io_ce_buf + o_fr, b_rf32(*io_ce_buf + o_fr) * v->fire_rate_mult);
						}
						if (v->spread_mult != 1.0f)
						{
							uint32_t o_ie = base_t + (uint32_t)offsetof(struct weapon_trigger_definition, initial_error);
							uint32_t o_fe = base_t + (uint32_t)offsetof(struct weapon_trigger_definition, final_error);
							b_wf32(*io_ce_buf + o_ie, b_rf32(*io_ce_buf + o_ie) * v->spread_mult);
							b_wf32(*io_ce_buf + o_fe, b_rf32(*io_ce_buf + o_fe) * v->spread_mult);
						}
						if (pj_idx >= 0)
						{
							uint32_t pio = tag_data_offset + 0x28u + (uint32_t)pj_idx * 32u;
							if (pio + 32u <= *io_ce_size)
							{
								uint32_t o_pj = base_t + (uint32_t)offsetof(struct weapon_trigger_definition, projectile);
								b_w32(*io_ce_buf + o_pj + 0x04u, b_r32(*io_ce_buf + pio + 0x10u));
								b_w32(*io_ce_buf + o_pj + 0x0Cu, b_r32(*io_ce_buf + pio + 0x0Cu));
							}
						}
					}
				}
			}
		}

		/* Apply physics gravity override natively by cloning referenced 'phys' tag */
		if (v->gravity_mult != 1.0f)
		{
			uint32_t phys_ref_off = var_foff + (uint32_t)offsetof(struct _object_definition, physics);
			uint32_t phys_handle = b_r32(*io_ce_buf + phys_ref_off + 0x0Cu);
			uint32_t phys_naddr = 0u;
			if (phys_handle != 0xFFFFFFFFu && tag_data_offset + 0x10u <= *io_ce_size)
			{
				int32_t tc = b_rs32(*io_ce_buf + tag_data_offset + 0x0Cu);
				int32_t ti = (int32_t)(phys_handle & 0xFFFFu);
				if (ti >= 0 && ti < tc && tag_data_offset + 0x28u + (uint32_t)(ti + 1) * 32u <= *io_ce_size)
					phys_naddr = b_r32(*io_ce_buf + tag_data_offset + 0x28u + (uint32_t)ti * 32u + 0x10u);
			}
			if (phys_naddr < OF_CE_TAG_BASE)
				phys_naddr = b_r32(*io_ce_buf + phys_ref_off + 0x04u);
			if (phys_naddr >= OF_CE_TAG_BASE)
			{
				uint32_t phys_nfoff = tag_data_offset + (phys_naddr - OF_CE_TAG_BASE);
				if (phys_nfoff < *io_ce_size)
				{
					char phys_src[256], phys_dst[256];
					uint32_t p_foff = 0, p_handle = 0xFFFFFFFFu, p_naddr = 0;
					snprintf(phys_src, sizeof(phys_src), "%s", (char const *)(*io_ce_buf + phys_nfoff));
					snprintf(phys_dst, sizeof(phys_dst), "openforge\\variants\\%s_phys", slug);
					if (openforge_cb_clone_tag(io_ce_buf, io_ce_size, tag_data_offset, scnr_off,
							'phys', phys_src, phys_dst, &p_foff, &p_handle, &p_naddr) >= 0 &&
						p_foff && p_foff + sizeof(struct physics_definition) <= *io_ce_size)
					{
						uint32_t gs_off = p_foff + (uint32_t)offsetof(struct physics_definition, gravity_scale);
						b_wf32(*io_ce_buf + gs_off, b_rf32(*io_ce_buf + gs_off) * v->gravity_mult);
						b_w32(*io_ce_buf + phys_ref_off + 0x04u, p_naddr);
						b_w32(*io_ce_buf + phys_ref_off + 0x0Cu, p_handle);
					}
				}
			}
		}

		/* Apply biped player speed / jump multipliers */
		if (v->source_group_tag == 'bipd' && var_foff + sizeof(struct biped_definition) <= *io_ce_size)
		{
			if (v->jump_mult != 1.0f)
			{
				uint32_t j_off = var_foff + (uint32_t)offsetof(struct biped_definition, biped.jump_velocity);
				b_wf32(*io_ce_buf + j_off, b_rf32(*io_ce_buf + j_off) * v->jump_mult);
			}
			if (v->player_speed_mult != 1.0f)
			{
				uint32_t d_off = var_foff + (uint32_t)offsetof(struct biped_definition, biped.downhill_velocity_scale);
				uint32_t u_off = var_foff + (uint32_t)offsetof(struct biped_definition, biped.uphill_velocity_scale);
				b_wf32(*io_ce_buf + d_off, b_rf32(*io_ce_buf + d_off) * v->player_speed_mult);
				b_wf32(*io_ce_buf + u_off, b_rf32(*io_ce_buf + u_off) * v->player_speed_mult);
			}
		}

		/* Apply point_light_definition intensity/tint overrides when tuning 'ligh' tags */
		if (v->source_group_tag == 'ligh' && var_foff + 0x58u <= *io_ce_size)
		{
			if (v->light_intensity_mult != 1.0f)
				b_wf32(*io_ce_buf + var_foff + 0x04u, b_rf32(*io_ce_buf + var_foff + 0x04u) * v->light_intensity_mult);
			b_wf32(*io_ce_buf + var_foff + 0x3Cu, b_rf32(*io_ce_buf + var_foff + 0x3Cu) * v->tint_rgb[0]);
			b_wf32(*io_ce_buf + var_foff + 0x40u, b_rf32(*io_ce_buf + var_foff + 0x40u) * v->tint_rgb[1]);
			b_wf32(*io_ce_buf + var_foff + 0x44u, b_rf32(*io_ce_buf + var_foff + 0x44u) * v->tint_rgb[2]);
			b_wf32(*io_ce_buf + var_foff + 0x4Cu, b_rf32(*io_ce_buf + var_foff + 0x4Cu) * v->tint_rgb[0]);
			b_wf32(*io_ce_buf + var_foff + 0x50u, b_rf32(*io_ce_buf + var_foff + 0x50u) * v->tint_rgb[1]);
			b_wf32(*io_ce_buf + var_foff + 0x54u, b_rf32(*io_ce_buf + var_foff + 0x54u) * v->tint_rgb[2]);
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

	(void)cache_files_tag_instances(&count);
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
	if (!src_map_path || !dst_map_path || !output_map_name ||
		of_is_reserved_resource_map_path(dst_map_path) ||
		of_is_reserved_resource_map_path(output_map_name))
	{
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "invalid or reserved baker arguments");
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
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
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	if (b_r32(src_bytes + 0x00u) != 0x68656164UL || b_r32(src_bytes + 0x7FCu) != 0x666F6F74UL)
	{
		free(src_bytes);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "invalid cache header/footer in %s", src_map_path);
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	version = b_rs32(src_bytes + 0x04u);

	if (version == 13)
	{
		/* Preserve MCC v13 format (never down-convert MCC to CE v609) */
		char const *lvl = mcc_cache_level_name();
		free(src_bytes);
		if (write_ofproj)
			openforge_mission_get_mut()->test_start_channel = -1;
		openforge_packs_register_placed_variants(edits);
		if (!forge_export_mcc_scenario_map(
				src_map_path,
				(lvl && lvl[0]) ? lvl : output_map_name,
				edits,
				output_map_name,
				dst_map_path))
		{
			snprintf(s_baker_last_error, sizeof(s_baker_last_error), "MCC v13 bake failed");
			if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
			return 0;
		}
		openforge_tag_gc_invalidate_live_cache();
		if (write_ofproj)
			of_write_ofproj(dst_map_path, src_map_path, output_map_name, edits);
		return 1;
	}

	if (version == CACHE_FILE_VERSION_XBOX)
	{
		if (!openforge_transcode_xbox_v5_to_ce_v609(
				src_bytes, src_size, &ce_base, &ce_base_size, s_baker_last_error, sizeof(s_baker_last_error)))
		{
			free(src_bytes);
			if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
			return 0;
		}
		free(src_bytes);
		src_bytes = NULL;
		free_ce_base = 1;
	}
	else if (version == CACHE_FILE_VERSION_CUSTOM_EDITION)
	{
		/* Preserve any FLG1 trailer so openforge_ce_bake_from_buffer can run FLG1 undo before baking */
		ce_base = src_bytes;
		ce_base_size = src_size;
		free_ce_base = 1;
		src_bytes = NULL;
	}
	else
	{
		free(src_bytes);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "unsupported source cache version %ld", (long)version);
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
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
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	require_self_contained = (version == CACHE_FILE_VERSION_XBOX) ? 1 : 0;

	if (!openforge_validate_ce_map_buffer_ex(
			baked_buf, baked_size, output_map_name,
			src_dir,
			require_self_contained,
			s_baker_last_error, sizeof(s_baker_last_error)))
	{
		free(baked_buf);
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}

	if (!of_atomic_write_with_backups(dst_map_path, baked_buf, baked_size))
	{
		free(baked_buf);
		snprintf(s_baker_last_error, sizeof(s_baker_last_error), "atomic write failed for %s", dst_map_path);
		if (err_buf && err_buf_sz > 0) snprintf(err_buf, err_buf_sz, "%s", s_baker_last_error);
		return 0;
	}
	free(baked_buf);

	openforge_tag_gc_invalidate_live_cache();

	if (write_ofproj)
		of_write_ofproj(dst_map_path, src_map_path, output_map_name, edits);
	return 1;
}

/* ---------- CLI self-test: --openforge-mcc-asset-test ---------- */

static int openforge_mcc_asset_run_self_test(char *err, size_t err_cap)
{
	static char const *const k_b30_path =
		"C:\\Program Files (x86)\\Steam\\steamapps\\workshop\\content\\976730\\2945040447\\maps\\b30_evolved.map";
	static char const *const k_bg_path = "maps\\bloodgulch.map";
	int has_b30 = 0, has_bg = 0;

	/* Part A: Synthetic bitmap decode, NPOT, DXT1 trim & Xbox HW pack checks */
	{
		static uint8_t const k_bc7_block[16] = {
			0x40u, 0x00u, 0x00u, 0x00u, 0x00u, 0xFFu, 0xFFu, 0xFFu,
			0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
		};
		int16_t out_fmt = 0, out_mips = 0;
		uint16_t out_flags = 0;
		uint8_t *out_px = NULL;
		uint32_t out_sz = 0;
		int to_argb = 0;
		uint8_t npot_src[144];
		int16_t dxt_mips = 4;
		uint32_t hw_sz = 0;
		uint8_t *hw_px = NULL;
		uint16_t hw_flags = 0;

		if (!of_mcc_bitm_convert_to_ce(
				4, 4, 1, 0, 18, 0, 0x00u,
				k_bc7_block, sizeof(k_bc7_block),
				OF_MCC_CH_ORDINARY, 0,
				&out_fmt, &out_flags, &out_mips, &out_px, &out_sz, &to_argb) ||
			!out_px || out_fmt != 11 || !(out_flags & 0x80u) || (out_flags & 0x08u) || out_sz != 64u)
		{
			free(out_px);
			snprintf(err, err_cap, "Part A BC7 convert check failed (fmt=%d flags=0x%X sz=%lu)",
				(int)out_fmt, (unsigned)out_flags, (unsigned long)out_sz);
			return 0;
		}

		hw_flags = (uint16_t)(out_flags & ~0x80u);
		hw_sz = of_mcc_bitm_get_hw_alloc_size(4, 4, 1, 0, out_fmt, out_mips, hw_flags, out_sz);
		hw_px = (uint8_t *)malloc(hw_sz ? hw_sz : 128u);
		if (!hw_px || hw_sz < 64u ||
			!of_mcc_bitm_pack_for_xbox_hw(4, 4, 1, 0, out_fmt, out_mips, &hw_flags, out_px, out_sz, hw_px, hw_sz) ||
			!(hw_flags & 0x08u) || (hw_flags & 0x80u))
		{
			free(hw_px);
			free(out_px);
			snprintf(err, err_cap, "Part A Xbox HW pack check failed (hw_sz=%lu hw_flags=0x%X)",
				(unsigned long)hw_sz, (unsigned)hw_flags);
			return 0;
		}
		free(hw_px);
		free(out_px);
		out_px = NULL;

		memset(npot_src, 0x7Fu, sizeof(npot_src));
		if (!of_mcc_bitm_convert_to_ce(
				6, 6, 1, 0, 11, 0, 0x08u,
				npot_src, sizeof(npot_src),
				OF_MCC_CH_ORDINARY, 0,
				&out_fmt, &out_flags, &out_mips, &out_px, &out_sz, &to_argb) ||
			!out_px || (out_flags & 0x08u) || out_sz != 144u)
		{
			free(out_px);
			snprintf(err, err_cap, "Part A NPOT convert check failed (flags=0x%X sz=%lu)",
				(unsigned)out_flags, (unsigned long)out_sz);
			return 0;
		}
		free(out_px);
		out_px = NULL;

		of_mcc_bitm_trim_dxt1_mips(16, 16, 1, 0, 14, 0x00u, 170u, &dxt_mips);
		if (dxt_mips != 2)
		{
			snprintf(err, err_cap, "Part A DXT1 mip trim check failed (got %d, expected 2)", (int)dxt_mips);
			return 0;
		}
	}

	{
		FILE *f_b30 = fopen(k_b30_path, "rb");
		FILE *f_bg = fopen(k_bg_path, "rb");
		if (f_b30) { has_b30 = 1; fclose(f_b30); }
		if (f_bg) { has_bg = 1; fclose(f_bg); }
	}

	/* Part B: Real MCC companion auto-discovery on b30_evolved phantom */
	if (has_b30)
	{
		int cnt, i, phantom_idx = -1, comp_cnt = 0;
		int *comps = (int *)malloc(128u * sizeof(int));
		int has_gun_door = 0, has_troop_door = 0, has_gravlift = 0, has_cannon = 0;
		int seen_vehi = 0, seen_actv_bipd = 0;

		if (!comps || !openforge_map_inspect_open(k_b30_path, "b30_evolved.map"))
		{
			free(comps);
			snprintf(err, err_cap, "Part B failed to inspect b30_evolved.map");
			return 0;
		}
		cnt = openforge_map_inspect_count();
		for (i = 0; i < cnt; i++)
		{
			struct openforge_stock_entry const *e = openforge_map_inspect_get(i);
			if (e && e->group_tag == 'vehi' &&
				_stricmp(e->tag_path, "cmt\\vehicles\\evolved\\phantom\\vehicles\\phantom") == 0)
			{
				phantom_idx = i;
				break;
			}
		}
		if (phantom_idx < 0)
		{
			openforge_map_inspect_close();
			free(comps);
			snprintf(err, err_cap, "Part B phantom vehicle not found in b30_evolved.map");
			return 0;
		}
		comp_cnt = openforge_map_inspect_expand_related(&phantom_idx, 1, comps, 128);
		for (i = 0; i < comp_cnt; i++)
		{
			struct openforge_stock_entry const *ce = openforge_map_inspect_get(comps[i]);
			if (!ce) continue;
			if (ce->group_tag == 'vehi') seen_vehi = 1;
			if (ce->group_tag == 'actv' || ce->group_tag == 'bipd' || ce->group_tag == 'weap') seen_actv_bipd = 1;
			if (strstr(ce->tag_path, "phantom_gun_door")) has_gun_door = 1;
			if (strstr(ce->tag_path, "phantom_troop_door_lite")) has_troop_door = 1;
			if (strstr(ce->tag_path, "phantom_gravlift")) has_gravlift = 1;
			if (strstr(ce->tag_path, "cannon_head") || strstr(ce->tag_path, "phantom_cannon")) has_cannon = 1;
		}
		openforge_map_inspect_close();
		free(comps);
		if (comp_cnt < 6 || !seen_vehi || !seen_actv_bipd ||
			!has_gun_door || !has_troop_door || !has_gravlift || !has_cannon)
		{
			snprintf(err, err_cap,
				"Part B phantom companion check failed (cnt=%d vehi=%d actv_bipd=%d gd=%d td=%d gl=%d can=%d)",
				comp_cnt, seen_vehi, seen_actv_bipd, has_gun_door, has_troop_door, has_gravlift, has_cannon);
			return 0;
		}
	}

	/* Part C: Real MCC-into-Bloodgulch CE bake & strict OpenCE validator */
	if (has_b30 && has_bg)
	{
		char const *tmp_map = "_tmp_mcc_asset.map";
		char const *tmp_proj = "_tmp_mcc_asset.ofproj";
		char const *tmp_txt = "_tmp_mcc_asset.txt";
		char const *tmp_bmp = "_tmp_mcc_asset.bmp";
		struct forge_scenario_edit_state *edits;
		char bake_err[512] = "";
		uint8_t *out_bytes = NULL;
		uint32_t out_size = 0;
		uint32_t toff, tcnt, i;
		int bc7_found = 0, swizzled_found = 0;
		int found_wraith_mod2 = 0, wraith_local_ok = 0;
		int found_cmt_antr = 0, bad_antr_flags = 0;
		int found_hud_spec = 0;

		remove(tmp_map); remove(tmp_proj); remove(tmp_txt); remove(tmp_bmp);
		openforge_stock_index_scan(0);
		openforge_stock_index_register_temp_entry('vehi', "cmt\\vehicles\\evolved\\wraith\\vehicles\\wraith_mortar", "b30_evolved", k_b30_path, _openforge_fmt_mcc_v13);
		openforge_stock_index_register_temp_entry('weap', "cmt\\weapons\\evolved\\carbine\\carbine", "b30_evolved", k_b30_path, _openforge_fmt_mcc_v13);
		openforge_stock_index_register_temp_entry('vehi', "cmt\\vehicles\\evolved\\phantom\\vehicles\\phantom", "b30_evolved", k_b30_path, _openforge_fmt_mcc_v13);

		edits = (struct forge_scenario_edit_state *)calloc(1, sizeof(*edits));
		if (!edits)
		{
			snprintf(err, err_cap, "Part C OOM allocating edit state");
			return 0;
		}
		openforge_variants_clear();
		openforge_env_level_reset();
		openforge_tag_gc_reset();
		openforge_mission_level_reset();
		openforge_stock_mission_reset();
		openforge_audio_level_reset();

		edits->placed_object_count = 3;
		edits->placed_objects[0].active = 1;
		edits->placed_objects[0].category = _forge_object_vehicle;
		edits->placed_objects[0].group_tag = 'vehi';
		snprintf(edits->placed_objects[0].tag_path, FORGE_TAG_PATH_MAX, "cmt\\vehicles\\evolved\\wraith\\vehicles\\wraith_mortar");
		edits->placed_objects[0].x = 40.0f; edits->placed_objects[0].y = -80.0f; edits->placed_objects[0].z = 2.0f;
		edits->placed_objects[0].scale = 1.0f;

		edits->placed_objects[1].active = 1;
		edits->placed_objects[1].category = _forge_object_weapon;
		edits->placed_objects[1].group_tag = 'weap';
		snprintf(edits->placed_objects[1].tag_path, FORGE_TAG_PATH_MAX, "cmt\\weapons\\evolved\\carbine\\carbine");
		edits->placed_objects[1].x = 44.0f; edits->placed_objects[1].y = -82.0f; edits->placed_objects[1].z = 2.0f;
		edits->placed_objects[1].scale = 1.0f;

		edits->placed_objects[2].active = 1;
		edits->placed_objects[2].category = _forge_object_vehicle;
		edits->placed_objects[2].group_tag = 'vehi';
		snprintf(edits->placed_objects[2].tag_path, FORGE_TAG_PATH_MAX, "cmt\\vehicles\\evolved\\phantom\\vehicles\\phantom");
		edits->placed_objects[2].x = 48.0f; edits->placed_objects[2].y = -86.0f; edits->placed_objects[2].z = 4.0f;
		edits->placed_objects[2].scale = 1.0f;

		if (!openforge_baker_bake_file(k_bg_path, edits, "_tmp_mcc_asset", tmp_map, 0, bake_err, sizeof(bake_err)))
		{
			free(edits);
			remove(tmp_map); remove(tmp_proj); remove(tmp_txt); remove(tmp_bmp);
			snprintf(err, err_cap, "Part C bake failed: %s", bake_err[0] ? bake_err : "(unknown)");
			return 0;
		}
		free(edits);

		if (!openforge_validate_ce_map_file(tmp_map, bake_err, sizeof(bake_err)) ||
			!of_read_entire_file(tmp_map, &out_bytes, &out_size))
		{
			free(out_bytes);
			remove(tmp_map); remove(tmp_proj); remove(tmp_txt); remove(tmp_bmp);
			snprintf(err, err_cap, "Part C CE validator failed: %s", bake_err[0] ? bake_err : "(unknown)");
			return 0;
		}

		toff = b_r32(out_bytes + 0x10u);
		tcnt = (toff + 0x28u <= out_size) ? b_r32(out_bytes + toff + 0x0Cu) : 0u;
		for (i = 0; i < tcnt && toff + 0x28u + (i + 1u) * 32u <= out_size; i++)
		{
			uint32_t io = toff + 0x28u + i * 32u;
			uint32_t grp = b_r32(out_bytes + io + 0x00u);
			uint32_t naddr = b_r32(out_bytes + io + 0x10u);
			uint32_t daddr = b_r32(out_bytes + io + 0x14u);
			uint32_t ext = b_r32(out_bytes + io + 0x18u);
			char const *tname = (naddr >= OF_CE_TAG_BASE && toff + (naddr - OF_CE_TAG_BASE) < out_size)
				? (char const *)(out_bytes + toff + (naddr - OF_CE_TAG_BASE))
				: "";
			uint32_t tfoff = (daddr >= OF_CE_TAG_BASE) ? (toff + (daddr - OF_CE_TAG_BASE)) : out_size;

			if (ext != 0u || tfoff >= out_size)
				continue;

			if (grp == 'bitm' && tfoff + 0x6Cu <= out_size)
			{
				int32_t bd_cnt = b_rs32(out_bytes + tfoff + 0x60u);
				uint32_t bd_addr = b_r32(out_bytes + tfoff + 0x64u);
				if (strstr(tname, "__mcc_meter") || strstr(tname, "__mcc_multi") || strstr(tname, "__mcc_ch_guard"))
					found_hud_spec = 1;
				if (bd_cnt > 0 && bd_addr >= OF_CE_TAG_BASE)
				{
					uint32_t bd_arr = toff + (bd_addr - OF_CE_TAG_BASE);
					int32_t bi;
					for (bi = 0; bi < bd_cnt && bd_arr + (uint32_t)(bi + 1) * 48u <= out_size; bi++)
					{
						uint32_t bfoff = bd_arr + (uint32_t)bi * 48u;
						uint16_t bfmt = b_r16(out_bytes + bfoff + 0x0Cu);
						uint16_t bflg = b_r16(out_bytes + bfoff + 0x0Eu);
						if (bfmt == 18u) bc7_found++;
						if (bflg & 0x08u) swizzled_found++;
					}
				}
			}
			else if (grp == 'soso' && strstr(tname, "__mcc_ch_guard"))
			{
				found_hud_spec = 1;
			}
			else if (grp == 'mod2' && strstr(tname, "wraith_mortar") != NULL && tfoff + 0xDCu <= out_size)
			{
				uint32_t mflags = b_r32(out_bytes + tfoff + 0x00u);
				int32_t gcnt = b_rs32(out_bytes + tfoff + 0xD0u);
				uint32_t gaddr = b_r32(out_bytes + tfoff + 0xD4u);
				found_wraith_mod2 = 1;
				if ((mflags & 0x02u) != 0u && gcnt > 0 && gaddr >= OF_CE_TAG_BASE)
				{
					uint32_t garr = toff + (gaddr - OF_CE_TAG_BASE);
					int32_t gi;
					wraith_local_ok = 1;
					for (gi = 0; gi < gcnt && garr + (uint32_t)(gi + 1) * 48u <= out_size; gi++)
					{
						uint32_t gfoff = garr + (uint32_t)gi * 48u;
						int32_t pcnt = b_rs32(out_bytes + gfoff + 0x24u);
						uint32_t paddr = b_r32(out_bytes + gfoff + 0x28u);
						if (pcnt > 0 && paddr >= OF_CE_TAG_BASE)
						{
							uint32_t parr = toff + (paddr - OF_CE_TAG_BASE);
							int32_t pi;
							for (pi = 0; pi < pcnt && parr + (uint32_t)(pi + 1) * 132u <= out_size; pi++)
							{
								if (out_bytes[parr + (uint32_t)pi * 132u + 0x6Bu] > 22u)
									wraith_local_ok = 0;
							}
						}
					}
				}
			}
			else if (grp == 'antr' && strstr(tname, "cmt\\") != NULL && tfoff + 0x80u <= out_size)
			{
				int32_t acnt = b_rs32(out_bytes + tfoff + 0x74u);
				uint32_t aaddr = b_r32(out_bytes + tfoff + 0x78u);
				found_cmt_antr++;
				if (acnt > 0 && aaddr >= OF_CE_TAG_BASE)
				{
					uint32_t abase = toff + (aaddr - OF_CE_TAG_BASE);
					int32_t ai;
					for (ai = 0; ai < acnt && abase + (uint32_t)(ai + 1) * 180u <= out_size; ai++)
					{
						if (b_r16(out_bytes + abase + (uint32_t)ai * 180u + 0x3Au) & 0x0002u)
							bad_antr_flags++;
					}
				}
			}
		}

		free(out_bytes);
		remove(tmp_map); remove(tmp_proj); remove(tmp_txt); remove(tmp_bmp);

		if (bc7_found > 0 || swizzled_found > 0 || !found_wraith_mod2 || !wraith_local_ok ||
			found_cmt_antr == 0 || bad_antr_flags > 0 || !found_hud_spec)
		{
			snprintf(err, err_cap,
				"Part C invariant fail (bc7=%d swz=%d wraith=%d/%d antr=%d bad_antr=%d hud_spec=%d)",
				bc7_found, swizzled_found, found_wraith_mod2, wraith_local_ok,
				found_cmt_antr, bad_antr_flags, found_hud_spec);
			return 0;
		}
	}

	snprintf(err, err_cap, "Part A synthetic bitm OK; b30=%d bg=%d", has_b30, has_bg);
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
	int stock_muted_script_idx2 = -1;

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
			if (strcmp(argv[i], "--openforge-credits-test") == 0)
			{
				int pass = openforge_credits_run_self_test();
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE CREDITS TEST FAIL\n");
					exit(1);
				}
				exit(0);
			}
			if (strcmp(argv[i], "--openforge-migrate-test") == 0)
			{
				int pass = openforge_migrator_run_self_test();
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE MIGRATE TEST FAIL\n");
					exit(1);
				}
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
			if (strcmp(argv[i], "--openforge-mcc-asset-test") == 0)
			{
				char asset_err[512] = "";
				int pass = openforge_mcc_asset_run_self_test(asset_err, sizeof(asset_err));
				free(copy);
				if (!pass)
				{
					fprintf(stderr, "OPENFORGE MCC ASSET TEST FAIL: %s\n", asset_err[0] ? asset_err : "(unknown)");
					exit(1);
				}
				printf("OPENFORGE MCC ASSET TEST PASS: %s\n", asset_err);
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
			if (strcmp(argv[i], "--openforge-v140-debug-test") == 0)
			{
				int ok_dbg = openforge_debug_run_self_test();
				free(copy);
				exit(ok_dbg ? 0 : 1);
			}
			if (strcmp(argv[i], "--openforge-gizmo-math-test") == 0)
			{
				int ok_gz = openforge_gizmo_run_self_test();
				free(copy);
				exit(ok_gz ? 0 : 1);
			}
			if (strcmp(argv[i], "--openforge-coop-sync-test") == 0)
			{
				char n_err[256] = "";
				int ok_net = openforge_network_run_coop_sync_self_test(n_err, sizeof(n_err));
				free(copy);
				if (!ok_net)
				{
					fprintf(stderr, "OPENFORGE COOP SYNC TEST FAIL: %s\n", n_err[0] ? n_err : "(unknown)");
					exit(1);
				}
				exit(0);
			}
			if (strcmp(argv[i], "--openforge-profile-validate") == 0 && i + 1 < argc)
			{
				char const *p_path = argv[i + 1];
				char const *p_src = (i + 2 < argc && argv[i + 2][0] != '-') ? argv[i + 2] : NULL;
				char const *p_dst = (p_src && i + 3 < argc && argv[i + 3][0] != '-') ? argv[i + 3] : NULL;
				int ok_val = openforge_profiles_run_validate_cli(p_path, p_src, p_dst);
				free(copy);
				exit(ok_val ? 0 : 1);
			}
			if (strcmp(argv[i], "--openforge-mcc-bake-test") == 0 && i + 1 < argc)
			{
				char const *out_mcc = argv[i + 1];
				char const *opt_src = (i + 2 < argc && argv[i + 2][0] != '-') ? argv[i + 2] : NULL;
				char syn_base[512];
				int created_syn = 0;
				struct forge_scenario_edit_state *mcc_edits;
				struct openforge_mission_state *ms;
				uint8_t *baked_b = NULL;
				uint32_t baked_sz = 0;
				struct mcc_cache_report mcc_rep;
				char mcc_err[256] = "";
				int export_ok;

				syn_base[0] = '\0';
				if (!opt_src)
				{
					/* Synthesize a valid MCC v13 base cache modelled on tools/test_mcc_cache_format.py */
					uint32_t const base_va = 0x50000000u;
					uint32_t const toff = 0xB00u;
					uint32_t const tsize = 0xB00u;
					uint32_t const total = toff + tsize;
					uint32_t const bsp_va = base_va + 0x04000000u - 0x300u;
					uint8_t *mb = (uint8_t *)calloc(1, total);
					FILE *sf;
					static uint8_t const n_scnr[] = "levels\\mcc_test\\mcc_test";
					static uint8_t const n_bsp[]  = "levels\\mcc_test\\bsp";
					static uint8_t const n_scen[] = "scenery\\mcc_test_crate\\mcc_test_crate";
					float rad1 = 1.0f;

					if (!mb) { free(copy); exit(1); }
					/* Header */
					mb[0]=0x64; mb[1]=0x61; mb[2]=0x65; mb[3]=0x68; /* 'head' LE -> 0x68656164 */
					mb[4]=13;
					mb[8]=(uint8_t)total; mb[9]=(uint8_t)(total>>8); mb[10]=(uint8_t)(total>>16); mb[11]=(uint8_t)(total>>24);
					mb[16]=(uint8_t)toff; mb[17]=(uint8_t)(toff>>8); mb[18]=(uint8_t)(toff>>16); mb[19]=(uint8_t)(toff>>24);
					mb[20]=(uint8_t)tsize; mb[21]=(uint8_t)(tsize>>8); mb[22]=(uint8_t)(tsize>>16); mb[23]=(uint8_t)(tsize>>24);
					memcpy(mb + 0x20u, "mcc_fixture", 12u);
					memcpy(mb + 0x40u, "testing", 8u);
					mb[0x60u] = 1u; /* multiplayer */
					mb[0x68u] = 7u; /* flags */
					mb[0x7FC]=0x74; mb[0x7FD]=0x6F; mb[0x7FE]=0x6F; mb[0x7FF]=0x66; /* 'foot' */
					/* BSP @ 0x800 (size 0x300) */
					{
						uint32_t st_va = bsp_va + 24u;
						mb[0x800]=(uint8_t)st_va; mb[0x801]=(uint8_t)(st_va>>8); mb[0x802]=(uint8_t)(st_va>>16); mb[0x803]=(uint8_t)(st_va>>24);
						mb[0x814]='p'; mb[0x815]='s'; mb[0x816]='b'; mb[0x817]='s';
					}
					/* Tag index header @ toff */
					{
						uint32_t ia = base_va + 0x28u;
						mb[toff+0]=(uint8_t)ia; mb[toff+1]=(uint8_t)(ia>>8); mb[toff+2]=(uint8_t)(ia>>16); mb[toff+3]=(uint8_t)(ia>>24);
					}
					mb[toff+4]=0x00; mb[toff+5]=0x00; mb[toff+6]=0x74; mb[toff+7]=0xE1; /* 0xE1740000 */
					mb[toff+12]=3; /* tag_count */
					mb[toff+36]='s'; mb[toff+37]='g'; mb[toff+38]='a'; mb[toff+39]='t'; /* 'tags' */
					/* Names at tag+0x88, 0xA8, 0xC0 */
					memcpy(mb + toff + 0x88u, n_scnr, sizeof(n_scnr));
					memcpy(mb + toff + 0xA8u, n_bsp, sizeof(n_bsp));
					memcpy(mb + toff + 0xC0u, n_scen, sizeof(n_scen));
					/* Instances @ toff+0x28 */
					{
						uint32_t g0='scnr', h0=0xE1740000u, nm0=base_va+0x88u, ad0=base_va+0x100u;
						uint32_t g1='sbsp', h1=0xE1750001u, nm1=base_va+0xA8u, ad1=0u;
						uint32_t g2='scen', h2=0xE1760002u, nm2=base_va+0xC0u, ad2=base_va+0x700u;
						uint32_t none=0xFFFFFFFFu;
						memcpy(mb+toff+0x28u, &g0, 4); memcpy(mb+toff+0x2Cu, &none, 4); memcpy(mb+toff+0x30u, &none, 4); memcpy(mb+toff+0x34u, &h0, 4); memcpy(mb+toff+0x38u, &nm0, 4); memcpy(mb+toff+0x3Cu, &ad0, 4);
						memcpy(mb+toff+0x48u, &g1, 4); memcpy(mb+toff+0x4Cu, &none, 4); memcpy(mb+toff+0x50u, &none, 4); memcpy(mb+toff+0x54u, &h1, 4); memcpy(mb+toff+0x58u, &nm1, 4); memcpy(mb+toff+0x5Cu, &ad1, 4);
						memcpy(mb+toff+0x68u, &g2, 4); memcpy(mb+toff+0x6Cu, &none, 4); memcpy(mb+toff+0x70u, &none, 4); memcpy(mb+toff+0x74u, &h2, 4); memcpy(mb+toff+0x78u, &nm2, 4); memcpy(mb+toff+0x7Cu, &ad2, 4);
					}
					/* scnr @ +0x100 */
					mb[toff + 0x100u + 0x3Cu] = 1u; /* multiplayer */
					{
						uint32_t bcnt=1u, bref_va=base_va+0x900u, bsz=0x300u, bfoff=0x800u, bg='sbsp', bnm=base_va+0xA8u, bh=0xE1750001u;
						memcpy(mb + toff + 0x100u + 0x5A4u, &bcnt, 4);
						memcpy(mb + toff + 0x100u + 0x5A8u, &bref_va, 4);
						memcpy(mb + toff + 0x900u + 0x00u, &bfoff, 4);
						memcpy(mb + toff + 0x900u + 0x04u, &bsz, 4);
						memcpy(mb + toff + 0x900u + 0x08u, &bsp_va, 4);
						memcpy(mb + toff + 0x900u + 0x10u, &bg, 4);
						memcpy(mb + toff + 0x900u + 0x14u, &bnm, 4);
						memcpy(mb + toff + 0x900u + 0x1Cu, &bh, 4);
					}
					/* scen @ +0x700 */
					mb[toff + 0x700u] = 6u; /* _object_type_scenery */
					memcpy(mb + toff + 0x704u, &rad1, 4);

					snprintf(syn_base, sizeof(syn_base), "%s.base.map", out_mcc);
					sf = fopen(syn_base, "wb");
					if (!sf || fwrite(mb, 1, total, sf) != total)
					{
						if (sf) fclose(sf);
						free(mb); free(copy); exit(1);
					}
					fclose(sf);
					free(mb);
					opt_src = syn_base;
					created_syn = 1;
				}

				mcc_edits = (struct forge_scenario_edit_state *)calloc(1, sizeof(*mcc_edits));
				if (!mcc_edits) { if (created_syn) remove(syn_base); free(copy); exit(1); }
				openforge_variants_clear();
				openforge_env_level_reset();
				openforge_tag_gc_reset();
				openforge_mission_level_reset();
				openforge_stock_mission_reset();
				openforge_audio_level_reset();

				mcc_edits->placed_objects[0].group_tag = 'scen';
				snprintf(mcc_edits->placed_objects[0].tag_path, 256, "scenery\\mcc_test_crate\\mcc_test_crate");
				mcc_edits->placed_objects[0].x = 1.0f; mcc_edits->placed_objects[0].y = 2.0f; mcc_edits->placed_objects[0].z = 0.0f;
				mcc_edits->placed_object_count = 1;

				ms = openforge_mission_get_mut();
				ms->volumes[0].active = 1;
				snprintf(ms->volumes[0].name, sizeof(ms->volumes[0].name), "mcc_tv_0");
				ms->volumes[0].extents[0] = 4.0f; ms->volumes[0].extents[1] = 4.0f; ms->volumes[0].extents[2] = 4.0f;
				ms->triggers[0].active = 1; ms->triggers[0].enabled = 1; ms->triggers[0].one_shot = 1;
				snprintf(ms->triggers[0].name, sizeof(ms->triggers[0].name), "mcc_trig_0");
				ms->triggers[0].cond_type = OF_COND_TIMER_AFTER_START;
				ms->triggers[0].param_float = 5.0f;
				ms->triggers[0].actions[0].active = 1;
				ms->triggers[0].actions[0].action_type = OF_ACT_CHECKPOINT_SAVE;

				export_ok = forge_export_mcc_scenario_map(opt_src, "mcc_maps\\mcc_bake\\mcc_bake", mcc_edits, "mcc_bake", out_mcc);
				free(mcc_edits);
				if (created_syn) remove(syn_base);
				if (!export_ok || !of_read_entire_file(out_mcc, &baked_b, &baked_sz) || baked_sz < 0x800u)
				{
					fprintf(stderr, "OPENFORGE MCC BAKE TEST FAIL: export or read failed\n");
					free(baked_b); free(copy); exit(1);
				}
				if (!openforge_validate_mcc_map_buffer(baked_b, baked_sz, out_mcc, &mcc_rep, mcc_err, sizeof(mcc_err)) ||
					b_r32(baked_b + 0x1FCu) != 0u ||
					mcc_rep.identity.flags != 7u ||
					strcmp(mcc_rep.identity.build, "testing") != 0 ||
					mcc_rep.tag_base != 0x50000000u ||
					mcc_rep.bsp_count < 1u ||
					mcc_rep.script_count < 1u)
				{
					fprintf(stderr, "OPENFORGE MCC BAKE TEST VERIFY FAIL: %s (flg1=0x%08lX flags=%u build=%s base=0x%08lX bsps=%u scripts=%u)\n",
						mcc_err, (unsigned long)b_r32(baked_b + 0x1FCu), (unsigned)mcc_rep.identity.flags,
						mcc_rep.identity.build, (unsigned long)mcc_rep.tag_base,
						(unsigned)mcc_rep.bsp_count, (unsigned)mcc_rep.script_count);
					free(baked_b); free(copy); exit(1);
				}
				printf("OPENFORGE MCC BAKE TEST PASS: name=%s ver=13 flg1=0 flags=%u base=0x%08lX tags=%u bsps=%u scripts=%u (%s)\n",
					mcc_rep.identity.name, (unsigned)mcc_rep.identity.flags, (unsigned long)mcc_rep.tag_base,
					(unsigned)mcc_rep.tag_count, (unsigned)mcc_rep.bsp_count, (unsigned)mcc_rep.script_count, out_mcc);
				free(baked_b);
				free(copy);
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
			if (strcmp(argv[i], "--openforge-blam-import-test") == 0 && i + 2 < argc)
			{
				char const *bg_src = argv[i + 1];
				char const *out_p = argv[i + 2];
				char tmp_root[512], tmp_sub[512], tmp_scen_dir[512], tmp_snd_sub[512], tmp_snd_dir[512];
				char blam_file[512], mod_file[512], soso_file[512], bitm_file[512], snd_file[512], oce_file[512];
				char stock_bitm[256] = "";
				FILE *bf, *of, *mf;
				long msz;
				uint8_t *raw = NULL, *ce_b = NULL;
				uint32_t ce_sz = 0, toff = 0, scnr_off = 0, crc;
				struct forge_byte_buf wrap;
				int32_t baked_idx, snd_idx;
				char err_b[256] = "";
				struct openforge_blam_parsed parsed;
				struct openforge_blam_bake_stats const *st_b;
				float dec_r = 0.0f;

				snprintf(tmp_root, sizeof(tmp_root), "%s.blamtmp", out_p);
				snprintf(tmp_sub, sizeof(tmp_sub), "%s/scenery", tmp_root);
				snprintf(tmp_scen_dir, sizeof(tmp_scen_dir), "%s/openforge_blam_test", tmp_sub);
				snprintf(tmp_snd_sub, sizeof(tmp_snd_sub), "%s/sound", tmp_root);
				snprintf(tmp_snd_dir, sizeof(tmp_snd_dir), "%s/openforge_blam_test", tmp_snd_sub);
				_mkdir(tmp_root);
				_mkdir(tmp_sub);
				_mkdir(tmp_scen_dir);
				_mkdir(tmp_snd_sub);
				_mkdir(tmp_snd_dir);

				mf = fopen(bg_src, "rb");
				if (!mf)
				{
					fprintf(stderr, "OPENFORGE BLAM TEST: cannot open %s\n", bg_src);
					free(copy);
					exit(1);
				}
				if (fseek(mf, 0, SEEK_END) != 0 || (msz = ftell(mf)) < 0x800L || fseek(mf, 0, SEEK_SET) != 0)
				{
					fclose(mf);
					free(copy);
					exit(1);
				}
				raw = (uint8_t *)malloc((size_t)msz);
				if (!raw || fread(raw, 1, (size_t)msz, mf) != (size_t)msz)
				{
					free(raw);
					fclose(mf);
					free(copy);
					exit(1);
				}
				fclose(mf);
				if (b_rs32(raw + 4u) == 5)
				{
					if (!openforge_transcode_xbox_v5_to_ce_v609(raw, (uint32_t)msz, &ce_b, &ce_sz, err_b, sizeof(err_b)))
					{
						free(raw);
						free(copy);
						exit(1);
					}
					free(raw);
				}
				else
				{
					ce_b = raw;
					ce_sz = (uint32_t)msz;
				}
				toff = b_r32(ce_b + 0x10u);
				scnr_off = (b_r32(ce_b + toff + 0x28u + (b_r32(ce_b + toff + 0x04u) & 0xFFFFu) * 32u + 0x14u) - OF_CE_TAG_BASE);

				/* Locate an existing stock 'bitm' inside CE bloodgulch to test stock dependency dedup */
				{
					uint32_t tc = b_r32(ce_b + toff + 0x0Cu), ti;
					for (ti = 0; ti < tc; ti++)
					{
						uint32_t eo = toff + 0x28u + ti * 32u;
						if (b_r32(ce_b + eo + 0x00u) == 'bitm')
						{
							uint32_t nva = b_r32(ce_b + eo + 0x10u);
							uint32_t noff = toff + (nva - OF_CE_TAG_BASE);
							if (nva >= OF_CE_TAG_BASE && noff < ce_sz)
							{
								snprintf(stock_bitm, sizeof(stock_bitm), "%s", (char const *)(ce_b + noff));
								break;
							}
						}
					}
				}

				/* 1. crate_albedo.bitmap (64B pixel_data + 1 bitmap_data) */
				snprintf(bitm_file, sizeof(bitm_file), "%s/crate_albedo.bitmap", tmp_scen_dir);
				bf = fopen(bitm_file, "wb");
				if (bf)
				{
					uint8_t bbuf[64 + 108 + 64 + 48];
					uint32_t px_off = (uint32_t)offsetof(struct bitmap_group, pixel_data);
					uint8_t *bd;
					memset(bbuf, 0, sizeof(bbuf));
					bbuf[0x24] = 'b'; bbuf[0x25] = 'i'; bbuf[0x26] = 't'; bbuf[0x27] = 'm';
					bbuf[0x2F] = 64u; bbuf[0x35] = 1u;
					bbuf[0x3C] = 'b'; bbuf[0x3D] = 'l'; bbuf[0x3E] = 'a'; bbuf[0x3F] = 'm';
					bbuf[64 + px_off + 3] = 64u; /* pixel_data.size = 64 BE */
					bbuf[64 + 0x60 + 3] = 1u;    /* bitmaps.count = 1 BE */
					memset(bbuf + 64 + 108, 0x7Fu, 64u);
					bd = bbuf + 64 + 108 + 64;
					bd[0] = 'b'; bd[1] = 'i'; bd[2] = 't'; bd[3] = 'm';
					bd[4] = 0; bd[5] = 4; /* width = 4 */
					bd[6] = 0; bd[7] = 4; /* height = 4 */
					bd[8] = 0; bd[9] = 1; /* depth = 1 */
					bd[12] = 0; bd[13] = 11; /* A8R8G8B8 */
					bd[0x1F] = 64u; /* pixel_data_size = 64 BE */
					fwrite(bbuf, 1, sizeof(bbuf), bf);
					fclose(bf);
				}

				/* 2. crate_mat.shader_model (base_map=loose crate_albedo, detail_map=stock bloodgulch bitm) */
				snprintf(soso_file, sizeof(soso_file), "%s/crate_mat.shader_model", tmp_scen_dir);
				bf = fopen(soso_file, "wb");
				if (bf)
				{
					char const *lb = "scenery\\openforge_blam_test\\crate_albedo";
					uint32_t lb_len = (uint32_t)strlen(lb);
					uint32_t sb_len = (uint32_t)strlen(stock_bitm);
					uint8_t sbuf[64 + 440];
					memset(sbuf, 0, sizeof(sbuf));
					sbuf[0x24] = 's'; sbuf[0x25] = 'o'; sbuf[0x26] = 's'; sbuf[0x27] = 'o';
					sbuf[0x2F] = 64u; sbuf[0x35] = 1u;
					sbuf[0x3C] = 'b'; sbuf[0x3D] = 'l'; sbuf[0x3E] = 'a'; sbuf[0x3F] = 'm';
					/* base_map @ +0xA4 */
					sbuf[64 + 0xA4] = 'b'; sbuf[64 + 0xA5] = 'i'; sbuf[64 + 0xA6] = 't'; sbuf[64 + 0xA7] = 'm';
					sbuf[64 + 0xAC + 3] = (uint8_t)lb_len;
					/* detail_map @ +0xDC */
					if (sb_len > 0u)
					{
						sbuf[64 + 0xDC] = 'b'; sbuf[64 + 0xDD] = 'i'; sbuf[64 + 0xDE] = 't'; sbuf[64 + 0xDF] = 'm';
						sbuf[64 + 0xE4 + 2] = (uint8_t)(sb_len >> 8);
						sbuf[64 + 0xE4 + 3] = (uint8_t)sb_len;
					}
					fwrite(sbuf, 1, sizeof(sbuf), bf);
					fwrite(lb, 1, lb_len + 1u, bf);
					if (sb_len > 0u)
						fwrite(stock_bitm, 1, sb_len + 1u, bf);
					fclose(bf);
				}

				/* 3. test_crate.gbxmodel (1 geom -> 1 part -> 1 tri + 3 uncompressed verts + 1 shader ref) */
				snprintf(mod_file, sizeof(mod_file), "%s/test_crate.gbxmodel", tmp_scen_dir);
				bf = fopen(mod_file, "wb");
				if (bf)
				{
					char const *sh = "scenery\\openforge_blam_test\\crate_mat";
					uint32_t sh_len = (uint32_t)strlen(sh);
					uint8_t mhdr[64 + 232];
					uint8_t geom[48];
					uint8_t part[132];
					uint8_t tri[6];
					uint8_t verts[3 * 68];
					uint8_t sref[32];
					memset(mhdr, 0, sizeof(mhdr));
					memset(geom, 0, sizeof(geom));
					memset(part, 0, sizeof(part));
					memset(tri, 0, sizeof(tri));
					memset(verts, 0, sizeof(verts));
					memset(sref, 0, sizeof(sref));
					mhdr[0x24] = 'm'; mhdr[0x25] = 'o'; mhdr[0x26] = 'd'; mhdr[0x27] = '2';
					mhdr[0x2F] = 64u; mhdr[0x35] = 1u;
					mhdr[0x3C] = 'b'; mhdr[0x3D] = 'l'; mhdr[0x3E] = 'a'; mhdr[0x3F] = 'm';
					mhdr[64 + 0xD0 + 3] = 1u; /* geometries.count = 1 */
					mhdr[64 + 0xDC + 3] = 1u; /* shaders.count = 1 */
					geom[36 + 3] = 1u; /* parts.count = 1 */
					part[32 + 3] = 3u; /* uncompressed_vertices.count = 3 (+32) */
					part[56 + 3] = 1u; /* triangles.count = 1 (+56) */
					/* tri indices 0, 1, 2 BE */
					tri[0] = 0; tri[1] = 0; tri[2] = 0; tri[3] = 1; tri[4] = 0; tri[5] = 2;
					sref[0] = 's'; sref[1] = 'o'; sref[2] = 's'; sref[3] = 'o';
					sref[8 + 3] = (uint8_t)sh_len;
					fwrite(mhdr, 1, sizeof(mhdr), bf);
					fwrite(geom, 1, sizeof(geom), bf);
					fwrite(part, 1, sizeof(part), bf);
					fwrite(verts, 1, sizeof(verts), bf);
					fwrite(tri, 1, sizeof(tri), bf);
					fwrite(sref, 1, sizeof(sref), bf);
					fwrite(sh, 1, sh_len + 1u, bf);
					fclose(bf);
				}

				/* 4. crate_hum.sound (1 pitch_range -> 1 permutation -> 256B PCM samples) */
				snprintf(snd_file, sizeof(snd_file), "%s/crate_hum.sound", tmp_snd_dir);
				bf = fopen(snd_file, "wb");
				if (bf)
				{
					uint8_t hdr64[64];
					uint8_t sdef[sizeof(struct sound_definition)];
					uint8_t prng[sizeof(struct sound_pitch_range)];
					uint8_t perm[sizeof(struct sound_permutation)];
					uint8_t pcm[256];
					uint32_t pr_off = (uint32_t)offsetof(struct sound_definition, pitch_ranges);
					uint32_t pm_off = (uint32_t)offsetof(struct sound_pitch_range, permutations);
					uint32_t sa_off = (uint32_t)offsetof(struct sound_permutation, samples);
					memset(hdr64, 0, sizeof(hdr64));
					memset(sdef, 0, sizeof(sdef));
					memset(prng, 0, sizeof(prng));
					memset(perm, 0, sizeof(perm));
					memset(pcm, 0x22, sizeof(pcm));
					hdr64[0x24] = 's'; hdr64[0x25] = 'n'; hdr64[0x26] = 'd'; hdr64[0x27] = '!';
					hdr64[0x2F] = 64u; hdr64[0x35] = 1u;
					hdr64[0x3C] = 'b'; hdr64[0x3D] = 'l'; hdr64[0x3E] = 'a'; hdr64[0x3F] = 'm';
					sdef[pr_off + 3] = 1u;
					prng[pm_off + 3] = 1u;
					snprintf((char *)perm, 32, "hum0");
					perm[sa_off + 2] = 1u; perm[sa_off + 3] = 0u; /* 256 BE */
					fwrite(hdr64, 1, sizeof(hdr64), bf);
					fwrite(sdef, 1, sizeof(sdef), bf);
					fwrite(prng, 1, sizeof(prng), bf);
					fwrite(perm, 1, sizeof(perm), bf);
					fwrite(pcm, 1, sizeof(pcm), bf);
					fclose(bf);
				}

				/* 5. test_crate.scenery referencing test_crate.gbxmodel */
				snprintf(blam_file, sizeof(blam_file), "%s/test_crate.scenery", tmp_scen_dir);
				bf = fopen(blam_file, "wb");
				if (bf)
				{
					char const *mp = "scenery\\openforge_blam_test\\test_crate";
					uint32_t mp_len = (uint32_t)strlen(mp);
					uint8_t buf[64 + 380];
					uint32_t rad_be = 0x3FA00000u; /* 1.25f IEEE-754 big-endian */
					memset(buf, 0, sizeof(buf));
					buf[0x24] = 's'; buf[0x25] = 'c'; buf[0x26] = 'e'; buf[0x27] = 'n';
					buf[0x2F] = 64u;
					buf[0x35] = 1u;
					buf[0x3C] = 'b'; buf[0x3D] = 'l'; buf[0x3E] = 'a'; buf[0x3F] = 'm';
					buf[64 + 4] = (uint8_t)(rad_be >> 24);
					buf[64 + 5] = (uint8_t)(rad_be >> 16);
					buf[64 + 6] = (uint8_t)(rad_be >> 8);
					buf[64 + 7] = (uint8_t)rad_be;
					/* object_definition::model @ +0x28 */
					buf[64 + 0x28] = 'm'; buf[64 + 0x29] = 'o'; buf[64 + 0x2A] = 'd'; buf[64 + 0x2B] = '2';
					buf[64 + 0x30 + 3] = (uint8_t)mp_len;
					fwrite(buf, 1, sizeof(buf), bf);
					fwrite(mp, 1, mp_len + 1u, bf);
					fclose(bf);
				}

				snprintf(oce_file, sizeof(oce_file), "%s/sample.ocetags", tmp_root);
				of = fopen(oce_file, "wb");
				if (of)
				{
					fprintf(of, "{\"formatVersion\":1,\"tags\":[{\"group\":\"scen\",\"path\":\"scenery\\\\openforge_blam_test\\\\oce_crate\"}]}");
					fclose(of);
				}

				openforge_blam_set_extra_dir(tmp_root);
				if (openforge_blam_scan_folders() < 5 ||
					!openforge_blam_find('scen', "scenery\\openforge_blam_test\\test_crate") ||
					!openforge_blam_find('snd!', "sound\\openforge_blam_test\\crate_hum") ||
					!openforge_blam_parse_file(blam_file, &parsed, err_b, sizeof(err_b)))
				{
					fprintf(stderr, "OPENFORGE BLAM PARSE FAIL: %s\n", err_b);
					free(ce_b);
					openforge_blam_set_extra_dir(NULL);
					free(copy);
					exit(1);
				}
				memcpy(&dec_r, parsed.linear_buf + 4, 4);
				openforge_blam_parsed_free(&parsed);
				if (dec_r < 1.24f || dec_r > 1.26f)
				{
					fprintf(stderr, "OPENFORGE BLAM ENDIAN FAIL: got %.4f\n", dec_r);
					free(ce_b);
					openforge_blam_set_extra_dir(NULL);
					free(copy);
					exit(1);
				}

				wrap.data = ce_b; wrap.size = ce_sz; wrap.capacity = ce_sz;
				openforge_blam_reset_bake_stats();
				baked_idx = openforge_blam_bake_into_ce(&wrap, &toff, scnr_off, 'scen', "scenery\\openforge_blam_test\\test_crate");
				snd_idx = openforge_blam_bake_into_ce(&wrap, &toff, scnr_off, 'snd!', "sound\\openforge_blam_test\\crate_hum");
				ce_b = wrap.data; ce_sz = wrap.size;
				st_b = openforge_blam_get_bake_stats();
				if (baked_idx < 0 || snd_idx < 0 || st_b->blam_baked_new < 5 ||
					st_b->bitm_spliced < 1 || st_b->mod2_spliced < 1 || st_b->snd_spliced < 1 ||
					(stock_bitm[0] && st_b->stock_dedup_hits < 1))
				{
					fprintf(stderr, "OPENFORGE BLAM BAKE FAIL: baked=%ld snd=%ld new=%d dedup=%d bitm=%d mod2=%d snd_sp=%d\n",
						(long)baked_idx, (long)snd_idx, st_b->blam_baked_new, st_b->stock_dedup_hits,
						st_b->bitm_spliced, st_b->mod2_spliced, st_b->snd_spliced);
					free(ce_b);
					openforge_blam_set_extra_dir(NULL);
					free(copy);
					exit(1);
				}
				b_w32(ce_b + 0x08u, ce_sz);
				b_w32(ce_b + 0x10u, toff);
				b_w32(ce_b + 0x14u, ce_sz - toff);
				crc = 0xFFFFFFFFu;
				/* Compute exact tag_gc CRC & verify all 10 invariants */
				{
					uint32_t tag_cnt_v = b_r32(ce_b + toff + 0x0Cu);
					uint32_t bsp_off = b_r32(ce_b + toff + 0x28u + (b_r32(ce_b + toff + 0x04u) & 0xFFFFu) * 32u + 0x14u) - OF_CE_TAG_BASE;
					int32_t bc = b_rs32(ce_b + toff + bsp_off + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 0u);
					uint32_t bva = b_r32(ce_b + toff + bsp_off + (uint32_t)offsetof(struct scenario, structure_bsp_references) + 4u);
					uint32_t barr = (bc > 0) ? (toff + (bva - OF_CE_TAG_BASE)) : 0u;
					int32_t bi;
					uint32_t m_off = b_r32(ce_b + toff + 0x14u);
					uint32_t m_sz = b_r32(ce_b + toff + 0x20u);
					uint32_t b_end = 0x800u;
					static uint32_t ct[256];
					static int ct_init = 0;
					uint32_t k, j;
					if (!ct_init)
					{
						for (k = 0; k < 256u; k++)
						{
							uint32_t c = k;
							for (j = 0; j < 8u; j++)
								c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
							ct[k] = c;
						}
						ct_init = 1;
					}
					for (bi = 0; bi < bc && barr; bi++)
					{
						uint32_t st = b_r32(ce_b + barr + (uint32_t)bi * 32u + 0u);
						uint32_t sz = b_r32(ce_b + barr + (uint32_t)bi * 32u + 4u);
						for (k = 0; k < sz && st + k < ce_sz; k++)
							crc = ct[(crc ^ ce_b[st + k]) & 0xFFu] ^ (crc >> 8);
						if (st + sz > b_end) b_end = st + sz;
					}
					for (k = 0; k < m_sz && m_off + k < ce_sz; k++)
						crc = ct[(crc ^ ce_b[m_off + k]) & 0xFFu] ^ (crc >> 8);
					for (k = toff; k < ce_sz; k++)
						crc = ct[(crc ^ ce_b[k]) & 0xFFu] ^ (crc >> 8);
					b_w32(ce_b + 0x64u, crc);
					(void)tag_cnt_v;
					(void)b_end;
				}
				if (!openforge_tag_gc_verify_invariants(ce_b, ce_sz, b_r32(ce_b + toff + 0x0Cu), NULL, 0, err_b, sizeof(err_b)))
				{
					fprintf(stderr, "OPENFORGE BLAM INVARIANT FAIL: %s\n", err_b);
					free(ce_b);
					openforge_blam_set_extra_dir(NULL);
					free(copy);
					exit(1);
				}
				/* Verify CE gbxmodel part strip_type/count and shader.type == 4 ('soso') */
				{
					int32_t mod_idx = openforge_cb_out_find_tag(&wrap, toff, 'mod2', "scenery\\openforge_blam_test\\test_crate");
					int32_t sh_idx = openforge_cb_out_find_tag(&wrap, toff, 'soso', "scenery\\openforge_blam_test\\crate_mat");
					int16_t st_v = 0, sh_tp = 0;
					int32_t tri_c = 0;
					if (mod_idx >= 0)
					{
						uint32_t m_foff = toff + (b_r32(ce_b + toff + 0x28u + (uint32_t)mod_idx * 32u + 0x14u) - OF_CE_TAG_BASE);
						uint32_t gva = b_r32(ce_b + m_foff + 0xD4u);
						uint32_t g_foff = toff + (gva - OF_CE_TAG_BASE);
						uint32_t pva = b_r32(ce_b + g_foff + 40u);
						uint32_t p_foff = toff + (pva - OF_CE_TAG_BASE);
						memcpy(&st_v, ce_b + p_foff + 68u, 2);
						memcpy(&tri_c, ce_b + p_foff + 72u, 4);
					}
					if (sh_idx >= 0)
					{
						uint32_t s_foff = toff + (b_r32(ce_b + toff + 0x28u + (uint32_t)sh_idx * 32u + 0x14u) - OF_CE_TAG_BASE);
						memcpy(&sh_tp, ce_b + s_foff + 0x24u, 2);
					}
					if (st_v != 1 || tri_c != 1 || sh_tp != 4)
					{
						fprintf(stderr, "OPENFORGE BLAM CE FIELDS FAIL: strip_type=%d tri_cnt=%ld shader_type=%d\n",
							(int)st_v, (long)tri_c, (int)sh_tp);
						free(ce_b);
						openforge_blam_set_extra_dir(NULL);
						free(copy);
						exit(1);
					}
				}
				of = fopen(out_p, "wb");
				if (of) { fwrite(ce_b, 1, ce_sz, of); fclose(of); }
				free(ce_b);
				openforge_blam_set_extra_dir(NULL);
				remove(blam_file);
				remove(mod_file);
				remove(soso_file);
				remove(bitm_file);
				remove(snd_file);
				remove(oce_file);
				_rmdir(tmp_scen_dir);
				_rmdir(tmp_sub);
				_rmdir(tmp_snd_dir);
				_rmdir(tmp_snd_sub);
				_rmdir(tmp_root);
				printf("OPENFORGE BLAM IMPORT TEST PASS: baked_idx=%ld new=%d dedup=%d bitm=%d mod2=%d snd=%d media=%luB dec_r=%.2f 10/10 (%s)\n",
					(long)baked_idx, st_b->blam_baked_new, st_b->stock_dedup_hits,
					st_b->bitm_spliced, st_b->mod2_spliced, st_b->snd_spliced,
					(unsigned long)st_b->media_bytes_spliced, dec_r, out_p);
				free(copy);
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
			if (strcmp(argv[i], "--openforge-v140-trig-ai-test") == 0 && i + 2 < argc)
			{
				mode = 7;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-v140-zombies-test") == 0 && i + 2 < argc)
			{
				mode = 8;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-v140-env-reset-test") == 0 && i + 2 < argc)
			{
				mode = 9;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-v150-rtv-trig-map") == 0 && i + 2 < argc)
			{
				mode = 10;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-v151-audit-test") == 0 && i + 2 < argc)
			{
				mode = 11;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-v160-profiles-test") == 0 && i + 2 < argc)
			{
				mode = 12;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
			if (strcmp(argv[i], "--openforge-day-night-test") == 0 && i + 2 < argc)
			{
				mode = 13;
				src_path = argv[i + 1];
				dst_path = argv[i + 2];
				break;
			}
		}
		if (!mode || !src_path || !dst_path)
		{
			for (i = 1; i < argc; i++)
			{
				if (strncmp(argv[i], "--openforge-", 12) == 0)
				{
					fprintf(stderr, "OPENFORGE CLI ERROR: unrecognized or missing arguments for %s\n", argv[i]);
					free(copy);
					exit(2);
				}
			}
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

		/* Add Pack-a-Punch station + test per-map weapon upgrade matrix (AR, Plasma, Rocket, Pistol->Rocket swap + PAP_CLEAR) */
		{
			static float const tint_p[3] = { 0.8f, 0.2f, 1.0f };
			static float const tint_c[3] = { 1.0f, 0.7f, 0.1f };
			char pap_line[] = "PAP_RECIPE|4|weapons\\shotgun\\shotgun|auto:|4000|2.500|1.500|1.250|1.00,0.40,0.20|Hellfire TEST";
			memset(ms->z_stations, 0, sizeof(ms->z_stations));
			ms->z_stations[0].active = 1;
			ms->z_stations[0].kind = OF_ZST_PACK_A_PUNCH;
			snprintf(ms->z_stations[0].name, sizeof(ms->z_stations[0].name), "pap_hub_0");
			ms->z_stations[0].pos[0] = 38.0f; ms->z_stations[0].pos[1] = -95.0f; ms->z_stations[0].pos[2] = 2.0f;
			ms->z_stations[0].cost = 5000;
			memset(ms->pap_recipes, 0, sizeof(ms->pap_recipes));
			openforge_mission_pap_add("weapons\\assault rifle\\assault rifle", "auto:", 5000, 2.0f, 2.0f, 1.25f, tint_p, "Stale");
			if (!openforge_mission_parse_ofproj_line("PAP_CLEAR") || openforge_mission_pap_count() != 0)
			{
				fprintf(stderr, "OPENFORGE MISSION TEST FAIL: PAP_CLEAR failed to clear stale recipes\n");
				free(edits);
				exit(1);
			}
			openforge_mission_pap_add("weapons\\assault rifle\\assault rifle", "auto:", 5000, 2.0f, 2.0f, 1.25f, tint_p, "MA5B Overclocked");
			openforge_mission_pap_add("weapons\\plasma rifle\\plasma rifle", "auto:", 5000, 2.0f, 2.0f, 1.25f, tint_p, "Plasma Overdrive");
			openforge_mission_pap_add("weapons\\rocket launcher\\rocket launcher", "auto:", 5000, 2.0f, 2.0f, 1.25f, tint_p, "SPNKr Hydra");
			openforge_mission_pap_add("weapons\\pistol\\pistol", "weapons\\rocket launcher\\rocket launcher", 3500, 1.0f, 1.0f, 1.0f, tint_c, "M6D Rocket Swap");
			if (!openforge_mission_parse_ofproj_line(pap_line) || openforge_mission_pap_count() != 5)
			{
				fprintf(stderr, "OPENFORGE MISSION TEST FAIL: PAP_RECIPE .ofproj round-trip failed\n");
				free(edits);
				exit(1);
			}
		}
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
		es->day_night.enabled = 1;
		es->day_night.mode = OF_DN_MODE_FULL_CYCLE;
		es->day_night.palette = OF_DN_PALETTE_HALO_RING;
		es->day_night.cycle_period_sec = 1800.0f; /* 30-min max cycle */
		es->day_night.start_time_hours = 6.5f;

		/* Verify full .ofproj write -> reset -> parse round-trip */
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
			!es->frost_override || fabsf(es->frost_strength - 0.38f) > 0.05f || !es->lights[0].active ||
			!es->day_night.enabled || fabsf(es->day_night.cycle_period_sec - 1800.0f) > 0.5f)
		{
			fprintf(stderr, "OPENFORGE ENV TEST .OFPROJ ROUND-TRIP FAIL\n");
			free(edits);
			exit(1);
		}
		printf("  env_ofproj_roundtrip: sky=%d sun=%.0f cloud=%d rain=%d wind=%d mats=%d frost=%d dn=%d/%.0fs PASS\n",
			es->sky_override, es->sun_azimuth_deg, es->cloud_override,
			es->weather_override, es->wind_override, es->mat_swaps_enabled, es->frost_override,
			es->day_night.enabled, es->day_night.cycle_period_sec);
		/* Leave day_night disabled for winter_blizzard_bake below unless explicitly tested */
		es->day_night.enabled = 0;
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
				if (stock_muted_script_idx < 0)
					stock_muted_script_idx = i;
				else
				{
					stock_muted_script_idx2 = i;
					break;
				}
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
	else if (mode == 7)
	{
		struct openforge_mission_state *ms = openforge_mission_get_mut();
		ms->volumes[0].active = 1;
		snprintf(ms->volumes[0].name, sizeof(ms->volumes[0].name), "tv_rot_45");
		ms->volumes[0].pos[0] = 10.0f; ms->volumes[0].pos[1] = 20.0f; ms->volumes[0].pos[2] = 5.0f;
		ms->volumes[0].extents[0] = 6.0f; ms->volumes[0].extents[1] = 4.0f; ms->volumes[0].extents[2] = 4.0f;
		ms->volumes[0].yaw = 0.78539816f; /* 45 deg */

		ms->encounters[0].active = 1;
		snprintf(ms->encounters[0].name, sizeof(ms->encounters[0].name), "enc_v140");
		ms->encounters[0].team_index = 2;
		ms->encounters[0].squads[0].active = 1;
		snprintf(ms->encounters[0].squads[0].name, sizeof(ms->encounters[0].squads[0].name), "sq_alpha");
		snprintf(ms->encounters[0].squads[0].actor_tag_path, 256, "characters\\grunt\\grunt minor plasma pistol");
		ms->encounters[0].squads[0].min_count = 2;
		ms->encounters[0].squads[0].max_count = 3;
		ms->encounters[0].squads[0].start_count = 1;
		ms->encounters[0].squads[0].starts[0].active = 1;
		ms->encounters[0].squads[0].starts[0].pos[0] = 15.0f;
		ms->encounters[0].squads[0].starts[0].pos[1] = 22.0f;
		ms->encounters[0].squads[0].starts[0].pos[2] = 5.0f;

		ms->triggers[0].active = 1; ms->triggers[0].enabled = 1; ms->triggers[0].one_shot = 1; ms->triggers[0].channel_id = 0;
		snprintf(ms->triggers[0].name, sizeof(ms->triggers[0].name), "trig_rot_ai");
		ms->triggers[0].cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(ms->triggers[0].target_name, sizeof(ms->triggers[0].target_name), "tv_rot_45");
		ms->triggers[0].actions[0].active = 1;
		ms->triggers[0].actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(ms->triggers[0].actions[0].arg1, sizeof(ms->triggers[0].actions[0].arg1), "enc_v140");
	}
	else if (mode == 8)
	{
		g_forge.cam_x = 40.0f;
		g_forge.cam_y = -95.0f;
		g_forge.cam_z = 2.0f;
		g_forge.cam_yaw = 0.0f;
		openforge_mission_apply_mode_template(OF_MODE_ZOMBIES, 1);
		openforge_mission_add_zombie_station_here(OF_ZST_PACK_A_PUNCH, 5000, 1, 0);
	}
	else if (mode == 9)
	{
		struct openforge_env_state *es = openforge_env_get_mut();
		openforge_env_apply_winter_blizzard_preset();
		es->rebake.active = 1;
		es->rebake.quality_preset = 1;
		es->rebake.sky_ao_strength = 0.7f;
		es->rebake.keep_interior_lamps = 0.8f;
		es->rebake.uv_dilation_px = 2;
		es->rebake.denoise_passes = 1;
		if (!es->sky_override || !es->weather_override || !es->mat_swaps_enabled || !es->rebake.active)
		{
			fprintf(stderr, "OPENFORGE V140 ENV RESET TEST PRE-BAKE SETUP FAIL\n");
			free(edits);
			exit(1);
		}
	}
	else if (mode == 10)
	{
		struct openforge_mission_state *ms = openforge_mission_get_mut();
		ms->volumes[0].active = 1;
		snprintf(ms->volumes[0].name, sizeof(ms->volumes[0].name), "tv_rtv_all");
		ms->volumes[0].pos[0] = 65.0f; ms->volumes[0].pos[1] = -120.0f; ms->volumes[0].pos[2] = 5.0f;
		ms->volumes[0].extents[0] = 400.0f; ms->volumes[0].extents[1] = 400.0f; ms->volumes[0].extents[2] = 200.0f;
		ms->volumes[0].yaw = 0.0f;

		ms->encounters[0].active = 1;
		snprintf(ms->encounters[0].name, sizeof(ms->encounters[0].name), "enc_rtv_00");
		ms->encounters[0].team_index = 2;
		ms->encounters[0].squads[0].active = 1;
		snprintf(ms->encounters[0].squads[0].name, sizeof(ms->encounters[0].squads[0].name), "sq_rtv");
		snprintf(ms->encounters[0].squads[0].actor_tag_path, 256, "characters\\grunt\\grunt minor plasma pistol");
		ms->encounters[0].squads[0].min_count = 2;
		ms->encounters[0].squads[0].max_count = 2;
		ms->encounters[0].squads[0].start_count = 2;
		ms->encounters[0].squads[0].starts[0].active = 1;
		ms->encounters[0].squads[0].starts[0].pos[0] = 42.0f;
		ms->encounters[0].squads[0].starts[0].pos[1] = -95.0f;
		ms->encounters[0].squads[0].starts[0].pos[2] = 2.0f;
		ms->encounters[0].squads[0].starts[1].active = 1;
		ms->encounters[0].squads[0].starts[1].pos[0] = 45.0f;
		ms->encounters[0].squads[0].starts[1].pos[1] = -98.0f;
		ms->encounters[0].squads[0].starts[1].pos[2] = 2.0f;

		ms->triggers[0].active = 1;
		ms->triggers[0].enabled = 1;
		ms->triggers[0].one_shot = 1;
		ms->triggers[0].channel_id = 0;
		snprintf(ms->triggers[0].name, sizeof(ms->triggers[0].name), "trig_rtv");
		ms->triggers[0].cond_type = OF_COND_PLAYER_IN_VOLUME;
		snprintf(ms->triggers[0].target_name, sizeof(ms->triggers[0].target_name), "tv_rtv_all");
		ms->triggers[0].actions[0].active = 1;
		ms->triggers[0].actions[0].action_type = OF_ACT_AI_PLACE;
		snprintf(ms->triggers[0].actions[0].arg1, sizeof(ms->triggers[0].actions[0].arg1), "enc_rtv_00");
	}
	else if (mode == 11)
	{
		extern int openforge_cb_extract_stock_sound_raw(
			char const *map_file_path, uint32_t group_tag, char const *tag_path,
			uint8_t **out_encoded_data, uint32_t *out_encoded_bytes,
			int *out_compression, int *out_rate, int *out_channels);
		int32_t total, si;
		int snd_added = 0;
		uint32_t ext_bytes = 0;
		g_forge.cam_x = 40.0f;
		g_forge.cam_y = -95.0f;
		g_forge.cam_z = 2.0f;
		g_forge.cam_yaw = 0.0f;
		openforge_mission_apply_mode_template(OF_MODE_FIREFIGHT, 1);
		if (!openforge_stock_index_ready())
			openforge_stock_index_scan(0);
		total = openforge_stock_index_count();
		for (si = 0; si < total; si++)
		{
			struct openforge_stock_entry const *se = openforge_stock_index_get(si);
			if (se && se->group_tag == 'snd!' && se->tag_path[0])
			{
				uint8_t *sraw = NULL;
				int scomp = 0, srate = 0, sch = 0;
				if (openforge_cb_extract_stock_sound_raw(
						se->source_file[0] ? se->source_file : src_path,
						'snd!', se->tag_path, &sraw, &ext_bytes, &scomp, &srate, &sch) &&
					sraw && ext_bytes > 0)
				{
					char aerr[128] = "";
					int aidx = -1;
					free(sraw);
					if (openforge_audio_add_stock_tag('snd!', se->tag_path, se->source_file[0] ? se->source_file : NULL, &aidx, aerr, sizeof(aerr)) && aidx >= 0)
						snd_added = 1;
					break;
				}
				free(sraw);
			}
		}
		if (!snd_added || ext_bytes == 0)
		{
			fprintf(stderr, "OPENFORGE V151 AUDIT TEST PRE-BAKE STOCK SND FAIL (snd_added=%d ext=%lu)\n",
				snd_added, (unsigned long)ext_bytes);
			free(edits);
			exit(1);
		}
	}
	else if (mode == 12)
	{
		static uint8_t const k_pub[32] = {
			0x26u, 0xA7u, 0x66u, 0xFBu, 0xE7u, 0x7Du, 0x3Cu, 0x60u,
			0x1Du, 0x03u, 0x14u, 0x21u, 0xC0u, 0x7Bu, 0xDBu, 0x3Bu,
			0x27u, 0x95u, 0xC2u, 0x89u, 0xDEu, 0x65u, 0x29u, 0x40u,
			0xDBu, 0x63u, 0xD5u, 0xA8u, 0x87u, 0x58u, 0x57u, 0x98u
		};
		char author[48] = "", hs_err[256] = "";
		int32_t hn = 0, hs = 0, hg = 0;
		uint8_t *cat_raw = NULL, *sig_raw = NULL;
		uint32_t cat_sz = 0, sig_sz = 0;
		char h0[65], h1[65];
		struct openforge_mission_state *ms;
		char *src_chk;

		openforge_profiles_get_active_author(author, sizeof(author));
		if (strcmp(author, "OpenForge") != 0)
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: expected fallback author 'OpenForge', got '%s'\n", author);
			free(edits);
			exit(1);
		}
		openforge_profiles_scan(1);
		if (openforge_profiles_count() < 2 || !openforge_profiles_catalog_sig_valid())
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: profiles=%d sig_valid=%d\n",
				openforge_profiles_count(), openforge_profiles_catalog_sig_valid());
			free(edits);
			exit(1);
		}
		{
			FILE *cf = fopen("OpenForge\\profiles\\profiles_catalog.json", "rb");
			FILE *sf = fopen("OpenForge\\profiles\\profiles_catalog.json.sig", "rb");
			long csz = 0, ssz = 0;
			if (cf && fseek(cf, 0, SEEK_END) == 0 && (csz = ftell(cf)) > 0 && fseek(cf, 0, SEEK_SET) == 0)
			{
				cat_raw = (uint8_t *)malloc((size_t)csz);
				if (cat_raw && fread(cat_raw, 1, (size_t)csz, cf) == (size_t)csz) cat_sz = (uint32_t)csz;
			}
			if (sf && fseek(sf, 0, SEEK_END) == 0 && (ssz = ftell(sf)) == 64L && fseek(sf, 0, SEEK_SET) == 0)
			{
				sig_raw = (uint8_t *)malloc(64u);
				if (sig_raw && fread(sig_raw, 1, 64u, sf) == 64u) sig_sz = 64u;
			}
			if (cf) fclose(cf);
			if (sf) fclose(sf);
		}
		if (!cat_raw || !cat_sz || sig_sz != 64u || !of_prof_io_ed25519_verify(sig_raw, k_pub, cat_raw, cat_sz))
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: Ed25519 valid catalog check failed\n");
			free(cat_raw); free(sig_raw); free(edits); exit(1);
		}
		of_prof_io_sha256_hex(cat_raw, cat_sz, h0);
		cat_raw[0] ^= 0x01u;
		of_prof_io_sha256_hex(cat_raw, cat_sz, h1);
		if (strcmp(h0, h1) == 0 || of_prof_io_ed25519_verify(sig_raw, k_pub, cat_raw, cat_sz))
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: tampered catalog/SHA256 was not rejected\n");
			free(cat_raw); free(sig_raw); free(edits); exit(1);
		}
		free(cat_raw);
		free(sig_raw);

		if (openforge_hs_validate_source_safety("(script startup bad (sv_end_game))", &hn, &hs, &hg, hs_err, sizeof(hs_err)) ||
			openforge_hs_validate_source_safety("(script startup bad (cheat_deathless_player true))", &hn, &hs, &hg, hs_err, sizeof(hs_err)))
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: denied HS functions accepted\n");
			free(edits); exit(1);
		}

		if (!openforge_profiles_select_for_map("gun_game_classic", 1) ||
			!openforge_profiles_set_param_str("start_tier", "3"))
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: cannot select gun_game_classic or set start_tier=3\n");
			free(edits); exit(1);
		}
		ms = openforge_mission_get_mut();
		ms->volumes[0].active = 1;
		snprintf(ms->volumes[0].name, sizeof(ms->volumes[0].name), "tv_kv_00");
		ms->volumes[0].pos[0] = 40.0f; ms->volumes[0].pos[1] = -95.0f; ms->volumes[0].pos[2] = 2.0f;
		ms->volumes[0].extents[0] = 4.0f; ms->volumes[0].extents[1] = 4.0f; ms->volumes[0].extents[2] = 4.0f;
		ms->volumes[0].is_kill_volume = 1;

		ms->encounters[0].active = 1;
		snprintf(ms->encounters[0].name, sizeof(ms->encounters[0].name), "enc_rt_00");
		ms->encounters[0].team_index = 2;
		ms->encounters[0].squads[0].active = 1;
		snprintf(ms->encounters[0].squads[0].name, sizeof(ms->encounters[0].squads[0].name), "sq_rt");
		snprintf(ms->encounters[0].squads[0].actor_tag_path, 256, "characters\\grunt\\grunt minor plasma pistol");
		ms->encounters[0].squads[0].min_count = 2; ms->encounters[0].squads[0].max_count = 3;
		ms->encounters[0].squads[0].start_count = 2;
		ms->encounters[0].squads[0].starts[0].active = 1;
		ms->encounters[0].squads[0].starts[0].pos[0] = 42.0f; ms->encounters[0].squads[0].starts[0].pos[1] = -92.0f; ms->encounters[0].squads[0].starts[0].pos[2] = 2.0f;
		ms->encounters[0].squads[0].starts[1].active = 1;
		ms->encounters[0].squads[0].starts[1].pos[0] = 46.0f; ms->encounters[0].squads[0].starts[1].pos[1] = -94.0f; ms->encounters[0].squads[0].starts[1].pos[2] = 2.0f;
		ms->encounters[0].fire_pos[0].active = 1; ms->encounters[0].fire_pos[0].pos[0] = 41.0f; ms->encounters[0].fire_pos[0].pos[1] = -90.0f; ms->encounters[0].fire_pos[0].pos[2] = 2.0f;
		ms->encounters[0].fire_pos[1].active = 1; ms->encounters[0].fire_pos[1].pos[0] = 47.0f; ms->encounters[0].fire_pos[1].pos[1] = -91.0f; ms->encounters[0].fire_pos[1].pos[2] = 2.0f;

		src_chk = (char *)calloc(1, 65536u);
		if (!src_chk || !openforge_hs_generate_source(ms, src_chk, 65536u) ||
			strstr(src_chk, "(list_get (players) 1)") == NULL)
		{
			fprintf(stderr, "OPENFORGE V160 TEST FAIL: kill volume multi-player check missing in generated HS\n");
			free(src_chk); free(edits); exit(1);
		}
		free(src_chk);
	}
	else if (mode == 13)
	{
		struct openforge_env_state *es = openforge_env_get_mut();
		char tmp_proj[560];
		FILE *tf;
		openforge_env_reset();
		es = openforge_env_get_mut();
		es->day_night.enabled = 1;
		es->day_night.mode = OF_DN_MODE_FULL_CYCLE;
		es->day_night.palette = OF_DN_PALETTE_HALO_RING;
		es->day_night.cycle_period_sec = 1800.0f;
		es->day_night.start_time_hours = 6.5f;

		snprintf(tmp_proj, sizeof(tmp_proj), "%s.dn_rt.ofproj", dst_path);
		tf = fopen(tmp_proj, "wb");
		if (!tf)
		{
			fprintf(stderr, "OPENFORGE DAY/NIGHT TEST FAIL: cannot open temp .ofproj %s\n", tmp_proj);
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
		if (!es->day_night.enabled || fabsf(es->day_night.cycle_period_sec - 1800.0f) > 0.5f)
		{
			fprintf(stderr, "OPENFORGE DAY/NIGHT TEST FAIL: .ofproj round-trip en=%d period=%.1f\n",
				es->day_night.enabled, es->day_night.cycle_period_sec);
			free(edits);
			exit(1);
		}

		es->day_night.enabled = 1;
		es->day_night.mode = OF_DN_MODE_FULL_CYCLE;
		es->day_night.palette = OF_DN_PALETTE_HALO_RING;
		es->day_night.cycle_period_sec = 300.0f;
		es->day_night.start_time_hours = 6.5f;
		es->day_night.dynamic_sun_light = 1;
		es->day_night.screen_mood_tint = OF_DN_MOOD_SUBTLE;
		es->day_night.sky_extras = OF_DN_EXTRAS_ALL;
		es->day_night.auto_twilight_lightmap = 0; /* headless CLI bake has no live BSP */
		printf("  dn_ofproj_roundtrip: en=1 period=1800.0s PASS\n");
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
	{
		int src_is_xbox = 1;
		uint8_t *shdr = NULL;
		uint32_t ssz = 0u;
		char sdir[512];
		char *sc1, *sc2, *scut;
		if (of_read_entire_file(src_path, &shdr, &ssz))
		{
			if (ssz >= 0x800u && b_rs32(shdr + 0x04u) != CACHE_FILE_VERSION_XBOX)
				src_is_xbox = 0;
			free(shdr);
		}
		snprintf(sdir, sizeof(sdir), "%s", src_path);
		sc1 = strrchr(sdir, '\\');
		sc2 = strrchr(sdir, '/');
		scut = (sc1 && sc2) ? ((sc1 > sc2) ? sc1 : sc2) : (sc1 ? sc1 : sc2);
		if (scut) *scut = '\0'; else sdir[0] = '\0';
		if (!of_read_entire_file(dst_path, &out_bytes, &out_size) ||
			!openforge_validate_ce_map_buffer_ex(
				out_bytes, out_size, dst_path, sdir[0] ? sdir : NULL,
				src_is_xbox, err_buf, sizeof(err_buf)))
		{
			if (out_bytes) free(out_bytes);
			fprintf(stderr, "OPENFORGE BAKE TEST VALIDATION FAIL: %s\n", err_buf[0] ? err_buf : "cannot read output");
			exit(1);
		}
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
				if (noff < out_size &&
					(_stricmp((char const *)(out_bytes + noff), "openforge\\variants\\heavy_warthog") == 0 ||
					 _stricmp((char const *)(out_bytes + noff), "openforge\\variants\\heavy_warthog_coll") == 0))
					found_variant_tag = 1;
			}
		}
		printf("OPENFORGE %s PASS:\n",
			mode == 13 ? "DAY/NIGHT TEST" :
			(mode == 12 ? "V160 PROFILE TEST" :
			(mode == 11 ? "V151 AUDIT TEST" :
			(mode == 10 ? "V150 RTV TRIG MAP" :
			(mode == 9 ? "V140 ENV RESET TEST" :
			(mode == 8 ? "V140 ZOMBIES TEST" :
			(mode == 7 ? "V140 TRIG AI TEST" :
			(mode == 6 ? "STOCK MISSION TEST" :
			(mode == 5 ? "PHASE6 TEST" :
			(mode == 3 ? "MISSION TEST" : (mode == 2 ? "ENV TEST" : "BAKE TEST")))))))))));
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
				mode == 13 ? "DAY/NIGHT TEST" :
				(mode == 12 ? "V160 PROFILE TEST" :
				(mode == 11 ? "V151 AUDIT TEST" :
				(mode == 10 ? "V150 RTV TRIG MAP" :
				(mode == 9 ? "V140 ENV RESET TEST" :
				(mode == 8 ? "V140 ZOMBIES TEST" :
				(mode == 7 ? "V140 TRIG AI TEST" :
				(mode == 6 ? "STOCK MISSION TEST" :
				(mode == 5 ? "PHASE6 TEST" :
				(mode == 3 ? "MISSION TEST" : (mode == 2 ? "ENV TEST" : "BAKE TEST")))))))))));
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
				/* Verify Pack-a-Punch cloned AR weapon doubles magazine non-destructively while stock AR stays intact */
				{
					int found_pap_ar = 0, pap_mag = 0, stock_mag = 0;
					float stock_heat = 0.0f, pap_heat = 0.0f, stock_rl_dmg = 0.0f, pap_rl_dmg = 0.0f;
					for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
					{
						uint32_t inst = toff + 0x28u + (uint32_t)i * 32u;
						uint32_t grp = b_r32(out_bytes + inst + 0x00u);
						uint32_t naddr = b_r32(out_bytes + inst + 0x10u);
						uint32_t daddr = b_r32(out_bytes + inst + 0x14u);
						if (grp == 'weap' && naddr >= OF_CE_TAG_BASE && daddr >= OF_CE_TAG_BASE)
						{
							uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
							uint32_t wd = toff + (daddr - OF_CE_TAG_BASE);
							char const *wn = (noff < out_size) ? (char const *)(out_bytes + noff) : "";
							uint32_t mva = (wd + sizeof(struct weapon_definition) <= out_size)
								? b_r32(out_bytes + wd + (uint32_t)offsetof(struct weapon_definition, weapon.magazines) + 4u) : 0u;
							uint32_t mfo = (mva >= OF_CE_TAG_BASE) ? (toff + (mva - OF_CE_TAG_BASE)) : 0u;
							int16_t loaded_m = (mfo && mfo + sizeof(struct weapon_magazine_definition) <= out_size)
								? (int16_t)b_r16(out_bytes + mfo + (uint32_t)offsetof(struct weapon_magazine_definition, rounds_loaded_maximum)) : 0;
							uint32_t trva = (wd + sizeof(struct weapon_definition) <= out_size)
								? b_r32(out_bytes + wd + (uint32_t)offsetof(struct weapon_definition, weapon.triggers) + 4u) : 0u;
							uint32_t trfo = (trva >= OF_CE_TAG_BASE) ? (toff + (trva - OF_CE_TAG_BASE)) : 0u;
							float trig_heat = (trfo && trfo + sizeof(struct weapon_trigger_definition) <= out_size)
								? *(float const *)(out_bytes + trfo + (uint32_t)offsetof(struct weapon_trigger_definition, heat_generated_per_round)) : 0.0f;
							if (_stricmp(wn, "openforge\\pap\\assault_rifle_pap") == 0)
							{
								found_pap_ar = 1;
								pap_mag = (int)loaded_m;
							}
							else if (_stricmp(wn, "weapons\\assault rifle\\assault rifle") == 0)
							{
								stock_mag = (int)loaded_m;
							}
							else if (_stricmp(wn, "openforge\\pap\\plasma_rifle_pap") == 0)
							{
								pap_heat = trig_heat;
							}
							else if (_stricmp(wn, "weapons\\plasma rifle\\plasma rifle") == 0)
							{
								stock_heat = trig_heat;
							}
						}
						else if (grp == 'jpt!' && naddr >= OF_CE_TAG_BASE && daddr >= OF_CE_TAG_BASE)
						{
							uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
							uint32_t jd = toff + (daddr - OF_CE_TAG_BASE);
							char const *jn = (noff < out_size) ? (char const *)(out_bytes + noff) : "";
							if (jd + sizeof(struct damage_effect_definition) <= out_size)
							{
								float dhi = *(float const *)(out_bytes + jd + (uint32_t)offsetof(struct damage_effect_definition, damage.damage_upper_bound));
								if (_stricmp(jn, "weapons\\rocket launcher\\explosion") == 0)
									stock_rl_dmg = dhi;
								else if (_strnicmp(jn, "openforge\\pap\\rocket_launcher_pap_ej", 36) == 0 && dhi > pap_rl_dmg)
									pap_rl_dmg = dhi;
							}
						}
					}
					printf("  pap_matrix: pap_ar=%d (mag %d->%d) heat=%.4f->%.4f rl_dmg=%.1f->%.1f hs_refs=%ld\n",
						found_pap_ar, stock_mag, pap_mag, stock_heat, pap_heat, stock_rl_dmg, pap_rl_dmg,
						(long)b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_references) + 0x00u));
					if (!found_pap_ar || stock_mag <= 0 || pap_mag != stock_mag * 2 ||
						stock_heat <= 0.0f || pap_heat <= 0.0f || pap_heat > stock_heat * 0.55f ||
						stock_rl_dmg <= 0.0f || pap_rl_dmg < stock_rl_dmg * 1.9f)
					{
						fprintf(stderr, "OPENFORGE MISSION TEST PAP MATRIX FAIL: found=%d mag=%d->%d heat=%.4f->%.4f rl=%.1f->%.1f\n",
							found_pap_ar, stock_mag, pap_mag, stock_heat, pap_heat, stock_rl_dmg, pap_rl_dmg);
						free(out_bytes);
						exit(1);
					}
				}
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
			if (zpath[0]) remove(zpath);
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
				if (stock_muted_script_idx2 >= 0 && stock_muted_script_idx2 < scr_cnt)
				{
					uint16_t stype2 = b_r16(out_bytes + scr_foff + (uint32_t)stock_muted_script_idx2 * 92u + 32u);
					uint32_t re1 = b_r32(out_bytes + scr_foff + (uint32_t)stock_muted_script_idx * 92u + (uint32_t)offsetof(struct hs_script, root_expression_index));
					uint32_t re2 = b_r32(out_bytes + scr_foff + (uint32_t)stock_muted_script_idx2 * 92u + (uint32_t)offsetof(struct hs_script, root_expression_index));
					if (stype2 != 1u || re1 == re2)
						muted_type_ok = 0;
				}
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
		if (mode == 7 || mode == 8 || mode == 10 || mode == 11 || mode == 12)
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
			uint32_t tv_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes) + 0x04u);
			int32_t enc_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0x00u);
			int32_t scr_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 0x00u);
			int32_t onm_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x00u);
			uint32_t onm_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 0x04u);
			uint32_t hb;
			int header_nonzero = 0;
			for (hb = 0x68u; hb < 0x7FCu; hb++)
			{
				if (out_bytes[hb] != 0) { header_nonzero = 1; break; }
			}
			if (mode == 7)
			{
				int found_rot_ok = 0;
				uint32_t tv_arr = (tv_va >= OF_CE_TAG_BASE) ? (toff + (tv_va - OF_CE_TAG_BASE)) : 0u;
				float exp_x = 10.0f - 3.0f * cosf(0.78539816f) + 2.0f * sinf(0.78539816f);
				float exp_y = 20.0f - 3.0f * sinf(0.78539816f) - 2.0f * cosf(0.78539816f);
				float exp_z = 3.0f;
				int32_t vi;
				for (vi = 0; vi < tv_cnt && tv_arr && tv_arr + (uint32_t)(vi + 1) * 0x60u <= out_size; vi++)
				{
					uint32_t vo = tv_arr + (uint32_t)vi * 0x60u;
					if (_stricmp((char const *)(out_bytes + vo + 0x04u), "tv_rot_45") == 0)
					{
						float ox = b_rf32(out_bytes + vo + 0x48u);
						float oy = b_rf32(out_bytes + vo + 0x4Cu);
						float oz = b_rf32(out_bytes + vo + 0x50u);
						if (fabsf(ox - exp_x) < 0.02f && fabsf(oy - exp_y) < 0.02f && fabsf(oz - exp_z) < 0.02f)
							found_rot_ok = 1;
					}
				}
				printf("  v140_trig_ai: rot_ok=%d enc=%ld scripts=%ld syn=%lu/0x%08lX hdr_clean=%d\n",
					found_rot_ok, (long)enc_cnt, (long)scr_cnt, (unsigned long)syn_sz, (unsigned long)da_sig, header_nonzero ? 0 : 1);
				if (!found_rot_ok || enc_cnt < 1 || scr_cnt < 2 || syn_sz != 380076u || da_sig != 'd@t@' || header_nonzero)
				{
					fprintf(stderr, "OPENFORGE V140 TRIG AI TEST FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}
			else if (mode == 11)
			{
				uint32_t hmt_h = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x0Cu);
				int32_t hmt_msg_cnt = 0;
				char proj_path[560];
				char *dot;
				FILE *pf;
				int rt_ok = 0;
				if (hmt_h != 0xFFFFFFFFu && (hmt_h & 0xFFFFu) < (uint32_t)tcnt)
				{
					uint32_t hva = b_r32(out_bytes + toff + 0x28u + (hmt_h & 0xFFFFu) * 32u + 0x14u);
					uint32_t hfoff = (hva >= OF_CE_TAG_BASE) ? (toff + (hva - OF_CE_TAG_BASE)) : 0u;
					if (hfoff && hfoff + 0x2Cu <= out_size)
						hmt_msg_cnt = b_rs32(out_bytes + hfoff + 0x20u);
				}
				openforge_mission_level_reset();
				openforge_audio_level_reset();
				snprintf(proj_path, sizeof(proj_path), "%s", dst_path);
				dot = strrchr(proj_path, '.');
				if (dot) snprintf(proj_path + (dot - proj_path), sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
				pf = fopen(proj_path, "rb");
				if (pf)
				{
					char line[1024];
					while (fgets(line, sizeof(line), pf))
					{
						if (!openforge_mission_parse_ofproj_line(line))
							openforge_env_parse_ofproj_line(line);
					}
					fclose(pf);
					{
						struct openforge_mission_state const *ms_rt = openforge_mission_get();
						rt_ok = (ms_rt &&
							ms_rt->map_mode == OF_MODE_FIREFIGHT &&
							ms_rt->wave_count == 5 &&
							ms_rt->encounters[0].active &&
							ms_rt->encounters[1].active &&
							openforge_audio_count() >= 1);
					}
				}
				printf("  v151_audit: hmt_msgs=%ld enc=%ld scripts=%ld syn=%lu/0x%08lX hdr_clean=%d rt_ok=%d\n",
					(long)hmt_msg_cnt, (long)enc_cnt, (long)scr_cnt,
					(unsigned long)syn_sz, (unsigned long)da_sig, header_nonzero ? 0 : 1, rt_ok);
				if (hmt_msg_cnt < 40 || enc_cnt < 2 || scr_cnt < 4 || syn_sz != 380076u || da_sig != 'd@t@' || header_nonzero || !rt_ok)
				{
					fprintf(stderr, "OPENFORGE V151 AUDIT TEST FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}
			else if (mode == 10)
			{
				printf("  v150_rtv_trig: tv=%ld enc=%ld scripts=%ld syn=%lu/0x%08lX hdr_clean=%d\n",
					(long)tv_cnt, (long)enc_cnt, (long)scr_cnt, (unsigned long)syn_sz, (unsigned long)da_sig, header_nonzero ? 0 : 1);
				if (tv_cnt < 1 || enc_cnt < 1 || scr_cnt < 2 || syn_sz != 380076u || da_sig != 'd@t@' || header_nonzero)
				{
					fprintf(stderr, "OPENFORGE V150 RTV TRIG MAP FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}
			else if (mode == 12)
			{
				uint32_t hmt_h = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x0Cu);
				int32_t hmt_msg_cnt = 0;
				char proj_path[560], exp_path[260] = "", exp_err[192] = "";
				char *dot;
				FILE *pf;
				int has_prof = 0, has_param = 0, sq_starts = 0, enc_fps = 0, rt_ok = 0, exp_ok = 0, has_auth = 0;
				if (hmt_h != 0xFFFFFFFFu && (hmt_h & 0xFFFFu) < (uint32_t)tcnt)
				{
					uint32_t hva = b_r32(out_bytes + toff + 0x28u + (hmt_h & 0xFFFFu) * 32u + 0x14u);
					uint32_t hfoff = (hva >= OF_CE_TAG_BASE) ? (toff + (hva - OF_CE_TAG_BASE)) : 0u;
					if (hfoff && hfoff + 0x2Cu <= out_size)
						hmt_msg_cnt = b_rs32(out_bytes + hfoff + 0x20u);
				}
				snprintf(proj_path, sizeof(proj_path), "%s", dst_path);
				dot = strrchr(proj_path, '.');
				if (dot) snprintf(proj_path + (dot - proj_path), sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
				pf = fopen(proj_path, "rb");
				if (pf)
				{
					char line[1024];
					openforge_mission_level_reset();
					while (fgets(line, sizeof(line), pf))
					{
						if (strstr(line, "SCRIPT_PROFILE|gun_game_classic|")) has_prof = 1;
						if (strstr(line, "PROFILE_PARAM|start_tier|3")) has_param = 1;
						if (strncmp(line, "SQ_START|", 9) == 0) sq_starts++;
						if (strncmp(line, "ENC_FP|", 7) == 0) enc_fps++;
						if (!openforge_mission_parse_ofproj_line(line))
							openforge_env_parse_ofproj_line(line);
					}
					fclose(pf);
					{
						struct openforge_mission_state const *ms_rt = openforge_mission_get();
						struct openforge_profile const *ap_rt = openforge_profiles_active_for_map();
						rt_ok = (ms_rt &&
							ms_rt->map_mode == OF_MODE_CUSTOM_PROFILE &&
							ms_rt->encounters[0].squads[0].start_count == 2 &&
							ms_rt->encounters[0].fire_pos[0].active &&
							ms_rt->encounters[0].fire_pos[1].active &&
							ap_rt && ap_rt->params[0].cur_int == 3);
					}
				}
				exp_ok = openforge_profiles_export_current("V160 Roundtrip Test", "_tmp_v160_export", "arcade", exp_path, sizeof(exp_path), exp_err, sizeof(exp_err));
				if (exp_ok && exp_path[0])
				{
					FILE *ef = fopen(exp_path, "rb");
					if (ef)
					{
						char eb[4096];
						size_t nr = fread(eb, 1, sizeof(eb) - 1, ef);
						eb[nr] = '\0';
						if (strstr(eb, "author = \"OpenForge\"") != NULL) has_auth = 1;
						fclose(ef);
					}
					remove(exp_path);
				}
				printf("  v160_profiles: hmt_msgs=%ld scr=%ld syn=%lu/0x%08lX prof=%d param=%d sq_starts=%d enc_fps=%d rt_ok=%d exp=%d auth=%d hdr_clean=%d\n",
					(long)hmt_msg_cnt, (long)scr_cnt, (unsigned long)syn_sz, (unsigned long)da_sig,
					has_prof, has_param, sq_starts, enc_fps, rt_ok, exp_ok, has_auth, header_nonzero ? 0 : 1);
				if (hmt_msg_cnt < 45 || scr_cnt < 2 || syn_sz != 380076u || da_sig != 'd@t@' ||
					!has_prof || !has_param || sq_starts < 2 || enc_fps < 2 || !rt_ok || !exp_ok || !has_auth || header_nonzero)
				{
					fprintf(stderr, "OPENFORGE V160 PROFILES TEST FAIL (%s)\n", exp_err);
					free(out_bytes);
					exit(1);
				}
			}
			else
			{
				uint32_t hmt_h = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hud_messages) + 0x0Cu);
				int32_t hmt_msg_cnt = 0;
				int has_bar_tv = 0, has_ctrl = 0, has_door = 0, has_wb = 0, has_mbox = 0, has_pwr = 0, has_perk = 0, has_ofp = 0;
				uint32_t tv_arr = (tv_va >= OF_CE_TAG_BASE) ? (toff + (tv_va - OF_CE_TAG_BASE)) : 0u;
				uint32_t onm_arr = (onm_va >= OF_CE_TAG_BASE) ? (toff + (onm_va - OF_CE_TAG_BASE)) : 0u;
				int32_t k;
				if (hmt_h != 0xFFFFFFFFu && (hmt_h & 0xFFFFu) < (uint32_t)tcnt)
				{
					uint32_t hva = b_r32(out_bytes + toff + 0x28u + (hmt_h & 0xFFFFu) * 32u + 0x14u);
					uint32_t hfoff = (hva >= OF_CE_TAG_BASE) ? (toff + (hva - OF_CE_TAG_BASE)) : 0u;
					if (hfoff && hfoff + 0x2Cu <= out_size)
						hmt_msg_cnt = b_rs32(out_bytes + hfoff + 0x20u);
				}
				for (k = 0; k < tv_cnt && tv_arr && tv_arr + (uint32_t)(k + 1) * 0x60u <= out_size; k++)
					if (_stricmp((char const *)(out_bytes + tv_arr + (uint32_t)k * 0x60u + 0x04u), "z_bar0_tv") == 0) has_bar_tv = 1;
				for (k = 0; k < onm_cnt && onm_arr && onm_arr + (uint32_t)(k + 1) * 0x24u <= out_size; k++)
				{
					char const *nm = (char const *)(out_bytes + onm_arr + (uint32_t)k * 0x24u);
					if (_stricmp(nm, "z_bar0_ctrl") == 0) has_ctrl = 1;
					if (_stricmp(nm, "z_door2_mach") == 0) has_door = 1;
					if (_stricmp(nm, "z_wb3_weap") == 0) has_wb = 1;
					if (_stricmp(nm, "z_mbox4_w1") == 0) has_mbox = 1;
					if (_stricmp(nm, "z_pwr5_ctrl") == 0) has_pwr = 1;
					if (_stricmp(nm, "z_perk6_ctrl") == 0) has_perk = 1;
				}
				{
					char proj_path[560]; char *dot; FILE *pf;
					snprintf(proj_path, sizeof(proj_path), "%s", dst_path);
					dot = strrchr(proj_path, '.');
					if (dot) snprintf(proj_path + (dot - proj_path), sizeof(proj_path) - (size_t)(dot - proj_path), ".ofproj");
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
								has_ofp = (strstr(pstr, "MAP_MODE|3|") != NULL && strstr(pstr, "Z_STATION|0|") != NULL);
								free(pstr);
							}
						}
						fclose(pf);
					}
				}
				{
					char *z_hsc = (char *)calloc(1, 65536u);
					int zpts_cnt = 0, zpap_cnt = 0;
					if (z_hsc && openforge_hs_generate_source(openforge_mission_get(), z_hsc, 65536u) > 0)
					{
						char const *p = z_hsc;
						while ((p = strstr(p, "(global real z_points")) != NULL) { zpts_cnt++; p += 20; }
						p = z_hsc;
						while ((p = strstr(p, "(script continuous z_pap_")) != NULL) { zpap_cnt++; p += 20; }
					}
					free(z_hsc);
					printf("  v140_zombies: hmt_msgs=%ld bar_tv=%d ctrl=%d door=%d wb=%d mbox=%d pwr=%d perk=%d enc=%ld scripts=%ld zpts=%d zpap=%d syn=%lu/0x%08lX ofproj=%d\n",
						(long)hmt_msg_cnt, has_bar_tv, has_ctrl, has_door, has_wb, has_mbox, has_pwr, has_perk,
						(long)enc_cnt, (long)scr_cnt, zpts_cnt, zpap_cnt, (unsigned long)syn_sz, (unsigned long)da_sig, has_ofp);
					if (hmt_msg_cnt < 40 || !has_bar_tv || !has_ctrl || !has_door || !has_wb || !has_mbox || !has_pwr || !has_perk ||
						enc_cnt < 2 || scr_cnt < 6 || zpts_cnt != 1 || zpap_cnt != 1 || syn_sz != 380076u || da_sig != 'd@t@' || !has_ofp || header_nonzero)
					{
						fprintf(stderr, "OPENFORGE V140 ZOMBIES TEST FAIL\n");
						free(out_bytes);
						exit(1);
					}
					/* Verify the exact [F6] Test Mode validation path on dst_path */
					{
						char val_err[256];
						char val_src_dir[512];
						char const *slash = strrchr(src_path, '/');
						char const *bslash = strrchr(src_path, '\\');
						char const *sep = (slash && bslash) ? ((slash > bslash) ? slash : bslash) : (slash ? slash : bslash);
						int val_src_is_xbox = 0;
						FILE *sf = fopen(src_path, "rb");
						val_err[0] = '\0';
						val_src_dir[0] = '\0';
						if (sf)
						{
							uint8_t h8[8];
							if (fread(h8, 1, sizeof(h8), sf) == sizeof(h8))
								val_src_is_xbox = (b_r32(h8 + 4u) == CACHE_FILE_VERSION_XBOX) ? 1 : 0;
							fclose(sf);
						}
						if (sep && sep > src_path)
						{
							size_t dl = (size_t)(sep - src_path);
							if (dl >= sizeof(val_src_dir)) dl = sizeof(val_src_dir) - 1u;
							memcpy(val_src_dir, src_path, dl);
							val_src_dir[dl] = '\0';
						}
						if (!openforge_validate_ce_map_file_ex(
								dst_path,
								val_src_dir[0] ? val_src_dir : NULL,
								val_src_is_xbox,
								val_err,
								sizeof(val_err)))
						{
							fprintf(stderr, "OPENFORGE V140 ZOMBIES TEST_MODE VALIDATE FAIL: %s\n", val_err);
							free(out_bytes);
							exit(1);
						}
						printf("  v140_zombies_test_mode_validate: src_is_xbox=%d src_dir='%s' PASS\n",
							val_src_is_xbox, val_src_dir);
					}
				}
			}
		}
		if (mode == 9)
		{
			struct openforge_env_state const *es;
			int clean_ok;
			openforge_env_reset();
			es = openforge_env_get();
			clean_ok = (!es->sky_override && !es->cloud_override && !es->sun_override &&
				!es->outdoor_override && !es->indoor_override && !es->planar_override &&
				!es->bsp_light_override && !es->bg_sound_override && !es->snde_override &&
				!es->weather_override && !es->wind_override && !es->mat_swaps_enabled &&
				!es->frost_override && !es->day_night.enabled && !es->rebake.active && openforge_lightmap_baked_page_count() == 0 &&
				fabsf(es->sun_azimuth_deg - 45.0f) < 0.01f);
			printf("  v140_env_reset: clean_ok=%d lm_pages=%d az=%.1f\n",
				clean_ok, openforge_lightmap_baked_page_count(), es->sun_azimuth_deg);
			if (!clean_ok)
			{
				fprintf(stderr, "OPENFORGE V140 ENV RESET TEST FAIL\n");
				free(out_bytes);
				exit(1);
			}
		}
		if (mode == 13)
		{
			static char const *const k_req_tags[12] = {
				"openforge\\day_night\\sky_cycle",
				"openforge\\day_night\\sky_cycle_mod2",
				"openforge\\day_night\\sky_orbit",
				"openforge\\day_night\\sky_lut",
				"openforge\\day_night\\sky_gradient",
				"openforge\\day_night\\sky_stars",
				"openforge\\day_night\\sky_clouds",
				"openforge\\day_night\\sun_rig_mod2",
				"openforge\\day_night\\sun_rig_antr",
				"openforge\\day_night\\sun_rig_mach",
				"openforge\\day_night\\sun_light",
				"openforge\\day_night\\moon_light"
			};
			char gc_err[256] = "";
			int found[12];
			int32_t tag_ids[12];
			int k, all_found = 1;
			uint32_t scnr_handle = b_r32(out_bytes + toff + 0x04u);
			uint16_t scnr_idx = (uint16_t)(scnr_handle & 0xFFFFu);
			uint32_t scnr_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)scnr_idx * 32u + 0x14u);
			uint32_t scnr_foff = toff + (scnr_va - OF_CE_TAG_BASE);
			int32_t sref_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
			uint32_t sref_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
			uint32_t sref0_idx = 0xFFFFFFFFu;
			int32_t hs_scripts_cnt = b_rs32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts));
			uint32_t syn_va = b_r32(out_bytes + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
			uint32_t syn_foff = (syn_va >= OF_CE_TAG_BASE) ? (toff + (syn_va - OF_CE_TAG_BASE)) : 0u;
			uint32_t da_sig = (syn_foff && syn_foff + sizeof(struct data_array) <= out_size)
				? b_r32(out_bytes + syn_foff + (uint32_t)offsetof(struct data_array, signature))
				: 0u;
			int mach_ok = 0, schi_ok = 0, light_ok = 0, bitm_ok = 0;

			memset(found, 0, sizeof(found));
			for (k = 0; k < 12; k++) tag_ids[k] = -1;

			if (!openforge_tag_gc_verify_invariants(out_bytes, out_size, (uint32_t)tcnt, NULL, 0, gc_err, sizeof(gc_err)))
			{
				fprintf(stderr, "OPENFORGE DAY/NIGHT FULL_CYCLE INVARIANT FAIL: %s\n", gc_err);
				free(out_bytes);
				exit(1);
			}
			for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
			{
				uint32_t naddr = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x10u);
				if (naddr >= OF_CE_TAG_BASE)
				{
					uint32_t noff = toff + (naddr - OF_CE_TAG_BASE);
					if (noff < out_size)
					{
						char const *nm = (char const *)(out_bytes + noff);
						for (k = 0; k < 12; k++)
						{
							if (_stricmp(nm, k_req_tags[k]) == 0)
							{
								found[k] = 1;
								tag_ids[k] = i;
							}
						}
					}
				}
			}
			for (k = 0; k < 12; k++)
			{
				if (!found[k])
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT TEST MISSING TAG: %s\n", k_req_tags[k]);
					all_found = 0;
				}
			}
			if (sref_cnt > 0 && sref_va >= OF_CE_TAG_BASE)
			{
				uint32_t r0 = toff + (sref_va - OF_CE_TAG_BASE);
				if (r0 + 16u <= out_size)
					sref0_idx = b_r32(out_bytes + r0 + 0x0Cu) & 0xFFFFu;
			}
			if (tag_ids[9] >= 0 && tag_ids[7] >= 0 && tag_ids[8] >= 0 && tag_ids[1] >= 0)
			{
				uint32_t m_va = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[9] * 32u + 0x14u);
				uint32_t mf = (m_va >= OF_CE_TAG_BASE) ? (toff + (m_va - OF_CE_TAG_BASE)) : 0u;
				if (mf && mf + sizeof(struct machine_definition) <= out_size)
				{
					uint32_t m_mod = b_r32(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, object.model) + 0x0Cu) & 0xFFFFu;
					uint32_t m_antr = b_r32(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, object.animation_graph) + 0x0Cu) & 0xFFFFu;
					uint16_t m_type = b_r16(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, machine.type));
					uint32_t att_cnt = b_r32(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, object.attachments));
					uint32_t fn_cnt = b_r32(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, object.functions));
					uint16_t fmode0 = b_r16(out_bytes + mf + (uint32_t)offsetof(struct machine_definition, device.function_modes));
					float m_vel = 0.0f;
					memcpy(&m_vel, out_bytes + mf + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_powered_position_velocity), 4u);
					mach_ok = ((int32_t)m_mod == tag_ids[7] && (int32_t)m_mod != tag_ids[1] &&
						(int32_t)m_antr == tag_ids[8] && m_type == 2u && m_vel > 0.0f &&
						att_cnt == 3u && fn_cnt == 2u && fmode0 == 1u);
				}
			}
			if (tag_ids[4] >= 0 && tag_ids[5] >= 0 && tag_ids[6] >= 0)
			{
				int s4_ok = 0, s5_ok = 0, s6_ok = 0;
				uint32_t grp4 = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[4] * 32u + 0x00u);
				uint32_t va4 = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[4] * 32u + 0x14u);
				uint32_t va5 = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[5] * 32u + 0x14u);
				uint32_t va6 = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[6] * 32u + 0x14u);
				uint32_t f4 = (va4 >= OF_CE_TAG_BASE) ? (toff + (va4 - OF_CE_TAG_BASE)) : 0u;
				uint32_t f5 = (va5 >= OF_CE_TAG_BASE) ? (toff + (va5 - OF_CE_TAG_BASE)) : 0u;
				uint32_t f6 = (va6 >= OF_CE_TAG_BASE) ? (toff + (va6 - OF_CE_TAG_BASE)) : 0u;
				if (grp4 == 'schi' && f4 && f4 + 0x6Cu <= out_size)
				{
					uint32_t mc = b_r32(out_bytes + f4 + 0x54u);
					uint32_t mv = b_r32(out_bytes + f4 + 0x58u);
					uint32_t mf = (mv >= OF_CE_TAG_BASE) ? (toff + (mv - OF_CE_TAG_BASE)) : 0u;
					if (mc == 1u && (out_bytes[f4 + 0x29u] & 0x04u) && mf && mf + 0xDCu <= out_size &&
						(b_r16(out_bytes + mf + 0x00u) & 0x08u))
						s4_ok = 1;
				}
				if (f5 && f5 + 0x6Cu <= out_size)
				{
					uint32_t mc = b_r32(out_bytes + f5 + 0x54u);
					uint32_t mv = b_r32(out_bytes + f5 + 0x58u);
					uint32_t mf = (mv >= OF_CE_TAG_BASE) ? (toff + (mv - OF_CE_TAG_BASE)) : 0u;
					float u1s = -1.0f, v1s = -1.0f;
					if (mc == 2u && mf && mf + 0x1DCu <= out_size)
					{
						memcpy(&u1s, out_bytes + mf + 0xDCu + 0x54u, 4u);
						memcpy(&v1s, out_bytes + mf + 0xDCu + 0x58u, 4u);
					}
					if (mc == 2u && (out_bytes[f5 + 0x29u] & 0x04u) && mf && mf + 0x1DCu <= out_size &&
						b_r16(out_bytes + mf + 0x2Cu) == 2u && b_r16(out_bytes + mf + 0x2Eu) == 2u &&
						u1s == 0.0f && v1s == 0.0f && (b_r16(out_bytes + mf + 0xDCu + 0x00u) & 0x000Cu) == 0x0008u)
						s5_ok = 1;
				}
				if (f6 && f6 + 0x6Cu <= out_size)
				{
					uint32_t mc = b_r32(out_bytes + f6 + 0x54u);
					uint32_t mv = b_r32(out_bytes + f6 + 0x58u);
					uint32_t mf = (mv >= OF_CE_TAG_BASE) ? (toff + (mv - OF_CE_TAG_BASE)) : 0u;
					float u1s = -1.0f, v1s = -1.0f;
					if (mc == 2u && mf && mf + 0x1DCu <= out_size)
					{
						memcpy(&u1s, out_bytes + mf + 0xDCu + 0x54u, 4u);
						memcpy(&v1s, out_bytes + mf + 0xDCu + 0x58u, 4u);
					}
					if (mc == 2u && (out_bytes[f6 + 0x29u] & 0x04u) && mf && mf + 0x1DCu <= out_size &&
						b_r16(out_bytes + mf + 0x2Cu) == 2u && b_r16(out_bytes + mf + 0x2Eu) == 2u &&
						u1s == 0.0f && v1s == 0.0f && (b_r16(out_bytes + mf + 0xDCu + 0x00u) & 0x000Cu) == 0x0008u)
						s6_ok = 1;
				}
				schi_ok = (s4_ok && s5_ok && s6_ok);
			}
			if (tag_ids[10] >= 0 && tag_ids[11] >= 0)
			{
				int li, lok = 1;
				int boost_ok = 0, sky_rad_off_ok = 0;
				for (li = 10; li <= 11; li++)
				{
					uint32_t lva = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[li] * 32u + 0x14u);
					uint32_t lf = (lva >= OF_CE_TAG_BASE) ? (toff + (lva - OF_CE_TAG_BASE)) : 0u;
					float lr = 0.0f, gy = 0.0f, gr = 0.0f, gp = 0.0f;
					if (!lf || lf + 0x160u > out_size) { lok = 0; break; }
					memcpy(&lr, out_bytes + lf + 0x04u, 4u);
					memcpy(&gy, out_bytes + lf + 0x90u, 4u);
					memcpy(&gr, out_bytes + lf + 0x98u, 4u);
					memcpy(&gp, out_bytes + lf + 0xA0u, 4u);
					if (!(lr >= 380.0f && lr < 1000.0f && gy == 1.0f && gr == 1.0f && gp == 1.0f))
						lok = 0;
				}
				/* Verify sun_light_boost (dynamic | no_specular, 380 <= r < 1000) and sky_cycle lights[0].radiosity_flags == 0 */
				for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
				{
					uint32_t naddr = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x10u);
					uint32_t dva = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x14u);
					if (naddr < OF_CE_TAG_BASE || dva < OF_CE_TAG_BASE)
						continue;
					if (toff + (naddr - OF_CE_TAG_BASE) >= out_size)
						continue;
					{
						char const *nm = (char const *)(out_bytes + toff + (naddr - OF_CE_TAG_BASE));
						uint32_t fo = toff + (dva - OF_CE_TAG_BASE);
						if (_stricmp(nm, "openforge\\day_night\\sun_light_boost") == 0 && fo + 0x160u <= out_size)
						{
							uint32_t lfl = b_r32(out_bytes + fo + 0x00u);
							float lr = 0.0f;
							memcpy(&lr, out_bytes + fo + 0x04u, 4u);
							if ((lfl & 0x0003u) == 0x0003u && lr >= 380.0f && lr < 1000.0f)
								boost_ok = 1;
						}
					}
				}
				if (tag_ids[0] >= 0)
				{
					uint32_t sva = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[0] * 32u + 0x14u);
					uint32_t sf = (sva >= OF_CE_TAG_BASE) ? (toff + (sva - OF_CE_TAG_BASE)) : 0u;
					if (sf && sf + 0xD0u <= out_size)
					{
						uint32_t slc = b_r32(out_bytes + sf + 0xC4u);
						uint32_t slva = b_r32(out_bytes + sf + 0xC8u);
						uint32_t slf = (slva >= OF_CE_TAG_BASE) ? (toff + (slva - OF_CE_TAG_BASE)) : 0u;
						if (slc > 0u && slf && slf + 0x74u <= out_size && b_r32(out_bytes + slf + 0x4Cu) == 0u)
							sky_rad_off_ok = 1;
					}
				}
				light_ok = (lok && boost_ok && sky_rad_off_ok);
			}
			/* Verify all 6 procedural day/night bitm tags have _bitmap_has_power_of_two_dimensions_bit | _bitmap_cached_bit (0x0081)
			   and valid pixel ranges inside out_size, and verify sun/moon disc shaders clamp both U and V (0x000C). */
			{
				static char const *const k_dn_bitms[6] = {
					"openforge\\day_night\\sky_lut",
					"openforge\\day_night\\tod_mask",
					"openforge\\day_night\\clouds",
					"openforge\\day_night\\stars",
					"openforge\\day_night\\sun_disc",
					"openforge\\day_night\\moon_disc"
				};
				static char const *const k_disc_shdrs[2] = {
					"openforge\\day_night\\sun_disc_shdr",
					"openforge\\day_night\\moon_disc_shdr"
				};
				int bfound = 0, bok = 1;
				int sfound = 0, sok = 1;
				for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out_size; i++)
				{
					uint32_t grp = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x00u);
					uint32_t naddr = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x10u);
					uint32_t dva = b_r32(out_bytes + toff + 0x28u + (uint32_t)i * 32u + 0x14u);
					if (naddr < OF_CE_TAG_BASE || dva < OF_CE_TAG_BASE)
						continue;
					if (toff + (naddr - OF_CE_TAG_BASE) >= out_size)
						continue;
					{
						char const *nm = (char const *)(out_bytes + toff + (naddr - OF_CE_TAG_BASE));
						uint32_t fo = toff + (dva - OF_CE_TAG_BASE);
						if (grp == 'bitm' && fo + 0x6Cu <= out_size)
						{
							int bi;
							for (bi = 0; bi < 6; bi++)
							{
								if (_stricmp(nm, k_dn_bitms[bi]) == 0)
								{
									uint32_t bc = b_r32(out_bytes + fo + 0x60u);
									uint32_t ba = b_r32(out_bytes + fo + 0x64u);
									uint32_t bo = (ba >= OF_CE_TAG_BASE) ? (toff + (ba - OF_CE_TAG_BASE)) : 0u;
									bfound++;
									if (bc != 1u || !bo || bo + 0x30u > out_size)
									{
										bok = 0;
									}
									else
									{
										uint16_t bfl = b_r16(out_bytes + bo + 0x0Eu);
										uint32_t pxoff = b_r32(out_bytes + bo + 0x18u);
										uint32_t pxsz = b_r32(out_bytes + bo + 0x1Cu);
										if ((bfl & 0x0081u) != 0x0081u || pxsz == 0u || (uint64_t)pxoff + (uint64_t)pxsz > (uint64_t)out_size)
										{
											fprintf(stderr, "OPENFORGE DAY/NIGHT TEST BAD BITM: %s flags=0x%04X pxoff=0x%lX pxsz=%lu\n",
												nm, (unsigned)bfl, (unsigned long)pxoff, (unsigned long)pxsz);
											bok = 0;
										}
									}
								}
							}
						}
						else if (grp == 'schi' && fo + 0x6Cu <= out_size)
						{
							int si;
							for (si = 0; si < 2; si++)
							{
								if (_stricmp(nm, k_disc_shdrs[si]) == 0)
								{
									uint32_t mc = b_r32(out_bytes + fo + 0x54u);
									uint32_t mv = b_r32(out_bytes + fo + 0x58u);
									uint32_t mf = (mv >= OF_CE_TAG_BASE) ? (toff + (mv - OF_CE_TAG_BASE)) : 0u;
									sfound++;
									if (mc != 1u || !mf || mf + 0xDCu > out_size || (b_r16(out_bytes + mf + 0x00u) & 0x000Cu) != 0x000Cu)
									{
										fprintf(stderr, "OPENFORGE DAY/NIGHT TEST BAD DISC SCHI: %s\n", nm);
										sok = 0;
									}
								}
							}
						}
					}
				}
				bitm_ok = (bfound == 6 && bok);
				if (sfound != 2 || !sok)
					schi_ok = 0;
			}
			{
				/* Verify baked sun_rig_mach Z lies strictly inside BSP [min_z, max_z] and orbit antr crosses overhead */
				int rig_z_ok = 0, orbit_ok = 0;
				uint32_t bsp_blk = scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references);
				int32_t bsp_cnt = (bsp_blk + 8u <= out_size) ? b_rs32(out_bytes + bsp_blk) : 0;
				uint32_t bsp_va = (bsp_blk + 8u <= out_size) ? b_r32(out_bytes + bsp_blk + 4u) : 0u;
				float bsp_z0 = -9999.0f, bsp_z1 = 9999.0f;
				if (bsp_cnt > 0 && bsp_va >= OF_CE_TAG_BASE)
				{
					uint32_t beo = toff + (bsp_va - OF_CE_TAG_BASE);
					if (beo + 12u <= out_size)
					{
						uint32_t bf = b_r32(out_bytes + beo + 0x00u);
						uint32_t bs = b_r32(out_bytes + beo + 0x04u);
						uint32_t bva = b_r32(out_bytes + beo + 0x08u);
						if (bf + 4u <= out_size && bs >= sizeof(struct structure_bsp))
						{
							uint32_t rva = b_r32(out_bytes + bf);
							if (rva >= bva && bf + (rva - bva) + sizeof(struct structure_bsp) <= out_size)
							{
								uint32_t wb = bf + (rva - bva) + (uint32_t)offsetof(struct structure_bsp, world_bounds);
								memcpy(&bsp_z0, out_bytes + wb + 0x10u, 4u);
								memcpy(&bsp_z1, out_bytes + wb + 0x14u, 4u);
							}
						}
					}
				}
				{
					uint32_t m_blk = scnr_foff + (uint32_t)offsetof(struct scenario, machines);
					int32_t mc = (m_blk + 8u <= out_size) ? b_rs32(out_bytes + m_blk) : 0;
					uint32_t mva = (m_blk + 8u <= out_size) ? b_r32(out_bytes + m_blk + 4u) : 0u;
					if (mc > 0 && mva >= OF_CE_TAG_BASE)
					{
						uint32_t mp = toff + (mva - OF_CE_TAG_BASE) + (uint32_t)(mc - 1) * 64u;
						float rz = 0.0f;
						if (mp + 64u <= out_size)
						{
							memcpy(&rz, out_bytes + mp + 0x10u, 4u);
							if (rz >= bsp_z0 && rz <= bsp_z1)
								rig_z_ok = 1;
						}
					}
				}
				if (tag_ids[2] >= 0)
				{
					uint32_t ava = b_r32(out_bytes + toff + 0x28u + (uint32_t)tag_ids[2] * 32u + 0x14u);
					uint32_t af = (ava >= OF_CE_TAG_BASE) ? (toff + (ava - OF_CE_TAG_BASE)) : 0u;
					if (af && af + 0x80u <= out_size)
					{
						uint32_t anim_va = b_r32(out_bytes + af + 0x78u);
						uint32_t anim_f = (anim_va >= OF_CE_TAG_BASE) ? (toff + (anim_va - OF_CE_TAG_BASE)) : 0u;
						if (anim_f && anim_f + 0xB4u <= out_size)
						{
							uint32_t fd_va = b_r32(out_bytes + anim_f + 0xACu);
							uint32_t fd_f = (fd_va >= OF_CE_TAG_BASE) ? (toff + (fd_va - OF_CE_TAG_BASE)) : 0u;
							if (fd_f && fd_f + 64u * OF_DN_ANIM_FRAME_SIZE <= out_size)
							{
								/* Frame 15 ~= 6.5 + 15/64*24 = 12.125h (near noon) */
								uint8_t const *qp = out_bytes + fd_f + 15u * OF_DN_ANIM_FRAME_SIZE;
								float qx = (float)(int16_t)b_r16(qp + 0u) / 32767.0f;
								float qy = (float)(int16_t)b_r16(qp + 2u) / 32767.0f;
								float qz = (float)(int16_t)b_r16(qp + 4u) / 32767.0f;
								float qw = (float)(int16_t)b_r16(qp + 6u) / 32767.0f;
								float sc = 2.0f / (qx*qx + qy*qy + qz*qz + qw*qw);
								float fz = qx * (sc * qz) + qw * (sc * qy);
								/* Frame 47 ~= 00.125h (near midnight) */
								uint8_t const *qp2 = out_bytes + fd_f + 47u * OF_DN_ANIM_FRAME_SIZE;
								float qx2 = (float)(int16_t)b_r16(qp2 + 0u) / 32767.0f;
								float qy2 = (float)(int16_t)b_r16(qp2 + 2u) / 32767.0f;
								float qz2 = (float)(int16_t)b_r16(qp2 + 4u) / 32767.0f;
								float qw2 = (float)(int16_t)b_r16(qp2 + 6u) / 32767.0f;
								float sc2 = 2.0f / (qx2*qx2 + qy2*qy2 + qz2*qz2 + qw2*qw2);
								float fz2 = qx2 * (sc2 * qz2) + qw2 * (sc2 * qy2);
								if (fz > 0.80f && fz2 < -0.80f)
									orbit_ok = 1;
							}
						}
					}
				}
				printf("  dn_full_cycle: tags=12/%d sky_ref_ok=%d mach_ok=%d bitm_ok=%d schi_ok=%d light_ok=%d rig_z_ok=%d orbit_ok=%d scripts=%ld syn=0x%08lX invariants=10/10\n",
					all_found ? 12 : 0, (int32_t)sref0_idx == tag_ids[0] ? 1 : 0,
					mach_ok, bitm_ok, schi_ok, light_ok, rig_z_ok, orbit_ok, (long)hs_scripts_cnt, (unsigned long)da_sig);
				if (!all_found || (int32_t)sref0_idx != tag_ids[0] || !mach_ok || !bitm_ok || !schi_ok || !light_ok ||
					!rig_z_ok || !orbit_ok || hs_scripts_cnt < 2 || da_sig != 'd@t@')
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT FULL_CYCLE CHECK FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}

			/* Second in-process bake: OF_DN_MODE_MOVING_SUN_KEEP_SKY */
			{
				uint8_t *base_b = NULL, *ks_b = NULL;
				uint32_t base_sz = 0u, ks_sz = 0u;
				char orig_sky_name[256] = "";
				char ks_dst[560], ks_proj[560], ks_err[256] = "", ks_gc[256] = "";
				struct forge_scenario_edit_state *edits2;
				struct openforge_env_state *es2;
				int ks_has_sky_cycle = 0, ks_has_rig_mod = 0, ks_has_rig_antr = 0, ks_has_rig_mach = 0, ks_has_rig_light = 0;
				char ks_sky_name[256] = "";
				int32_t ks_tcnt = 0;
				uint32_t ks_toff = 0u;

				if (of_read_entire_file(src_path, &base_b, &base_sz) && base_sz >= 0x800u)
				{
					uint32_t bt = b_r32(base_b + 0x10u);
					uint32_t bh = (bt + 0x28u <= base_sz) ? b_r32(base_b + bt + 0x04u) : 0xFFFFFFFFu;
					uint32_t bi = bt + 0x28u + (bh & 0xFFFFu) * 32u;
					uint32_t bsv = (bi + 32u <= base_sz) ? b_r32(base_b + bi + 0x14u) : 0u;
					if (bsv >= OF_CE_TAG_BASE)
					{
						uint32_t bf = bt + (bsv - OF_CE_TAG_BASE);
						int32_t bc = (bf + sizeof(struct scenario) <= base_sz) ? b_rs32(base_b + bf + (uint32_t)offsetof(struct scenario, sky_references)) : 0;
						uint32_t brv = (bf + sizeof(struct scenario) <= base_sz) ? b_r32(base_b + bf + (uint32_t)offsetof(struct scenario, sky_references) + 4u) : 0u;
						if (bc > 0 && brv >= OF_CE_TAG_BASE)
						{
							uint32_t sh = b_r32(base_b + bt + (brv - OF_CE_TAG_BASE) + 0x0Cu);
							uint32_t snv = b_r32(base_b + bt + 0x28u + (sh & 0xFFFFu) * 32u + 0x10u);
							if (snv >= OF_CE_TAG_BASE)
								snprintf(orig_sky_name, sizeof(orig_sky_name), "%s", (char const *)(base_b + bt + (snv - OF_CE_TAG_BASE)));
						}
					}
					free(base_b);
				}

				snprintf(ks_dst, sizeof(ks_dst), "%s.keepsky.map", dst_path);
				snprintf(ks_proj, sizeof(ks_proj), "%s.keepsky.ofproj", dst_path);
				openforge_env_reset();
				es2 = openforge_env_get_mut();
				es2->day_night.enabled = 1;
				es2->day_night.mode = OF_DN_MODE_MOVING_SUN_KEEP_SKY;
				es2->day_night.palette = OF_DN_PALETTE_HALO_RING;
				es2->day_night.cycle_period_sec = 300.0f;
				es2->day_night.start_time_hours = 6.5f;
				es2->day_night.dynamic_sun_light = 1;
				edits2 = (struct forge_scenario_edit_state *)calloc(1, sizeof(*edits2));
				if (!edits2 || !openforge_baker_bake_file(src_path, edits2, "dn_ks", ks_dst, 1, ks_err, sizeof(ks_err)))
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT KEEP_SKY BAKE FAIL: %s\n", ks_err);
					free(edits2);
					remove(ks_dst);
					remove(ks_proj);
					free(out_bytes);
					exit(1);
				}
				free(edits2);
				if (!of_read_entire_file(ks_dst, &ks_b, &ks_sz) || ks_sz < 0x800u)
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT KEEP_SKY READ FAIL\n");
					free(ks_b);
					remove(ks_dst);
					remove(ks_proj);
					free(out_bytes);
					exit(1);
				}
				ks_toff = b_r32(ks_b + 0x10u);
				ks_tcnt = (ks_toff + 0x28u <= ks_sz) ? b_rs32(ks_b + ks_toff + 0x0Cu) : 0;
				if (!openforge_tag_gc_verify_invariants(ks_b, ks_sz, (uint32_t)ks_tcnt, NULL, 0, ks_gc, sizeof(ks_gc)))
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT KEEP_SKY INVARIANT FAIL: %s\n", ks_gc);
					free(ks_b);
					remove(ks_dst);
					remove(ks_proj);
					free(out_bytes);
					exit(1);
				}
				for (i = 0; i < ks_tcnt && ks_toff + 0x28u + (uint32_t)(i + 1) * 32u <= ks_sz; i++)
				{
					uint32_t naddr = b_r32(ks_b + ks_toff + 0x28u + (uint32_t)i * 32u + 0x10u);
					if (naddr >= OF_CE_TAG_BASE)
					{
						char const *nm = (char const *)(ks_b + ks_toff + (naddr - OF_CE_TAG_BASE));
						if (_stricmp(nm, "openforge\\day_night\\sky_cycle") == 0) ks_has_sky_cycle = 1;
						if (_stricmp(nm, "openforge\\day_night\\sky_keep_mod2") == 0) ks_has_rig_mod = 1;
						if (_stricmp(nm, "openforge\\day_night\\sky_keep_antr") == 0) ks_has_rig_antr = 1;
						if (_stricmp(nm, "openforge\\day_night\\sun_rig_mach") == 0) ks_has_rig_mach = 1;
						if (_stricmp(nm, "openforge\\day_night\\moon_light") == 0) ks_has_rig_light = 1;
					}
				}
				{
					uint32_t kh = b_r32(ks_b + ks_toff + 0x04u);
					uint32_t ksv = b_r32(ks_b + ks_toff + 0x28u + (kh & 0xFFFFu) * 32u + 0x14u);
					int ks_mkr_ok = 0;
					if (ksv >= OF_CE_TAG_BASE)
					{
						uint32_t kf = ks_toff + (ksv - OF_CE_TAG_BASE);
						int32_t kc = b_rs32(ks_b + kf + (uint32_t)offsetof(struct scenario, sky_references));
						uint32_t krv = b_r32(ks_b + kf + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
						if (kc > 0 && krv >= OF_CE_TAG_BASE)
						{
							uint32_t sh = b_r32(ks_b + ks_toff + (krv - OF_CE_TAG_BASE) + 0x0Cu);
							uint32_t sio = ks_toff + 0x28u + (sh & 0xFFFFu) * 32u;
							uint32_t snv = b_r32(ks_b + sio + 0x10u);
							uint32_t sdv = b_r32(ks_b + sio + 0x14u);
							if (snv >= OF_CE_TAG_BASE)
								snprintf(ks_sky_name, sizeof(ks_sky_name), "%s", (char const *)(ks_b + ks_toff + (snv - OF_CE_TAG_BASE)));
							if (sdv >= OF_CE_TAG_BASE)
							{
								uint32_t sdf = ks_toff + (sdv - OF_CE_TAG_BASE);
								int32_t slc = b_rs32(ks_b + sdf + 0xC4u);
								uint32_t slv = b_r32(ks_b + sdf + 0xC8u);
								if (slc > 0 && slv >= OF_CE_TAG_BASE)
								{
									char const *mn = (char const *)(ks_b + ks_toff + (slv - OF_CE_TAG_BASE) + 0x10u);
									if (_stricmp(mn, "sun_orbit_mkr") == 0) ks_mkr_ok = 1;
								}
							}
						}
					}
					free(ks_b);
					remove(ks_dst);
					remove(ks_proj);
					printf("  dn_keep_sky: no_sky_cycle=%d sky_cloned=%d mkr_ok=%d rig=%d%d%d%d invariants=10/10\n",
						ks_has_sky_cycle ? 0 : 1,
						(_stricmp(ks_sky_name, "openforge\\day_night\\sky_keep_orbit") == 0) ? 1 : 0,
						ks_mkr_ok,
						ks_has_rig_mod, ks_has_rig_antr, ks_has_rig_mach, ks_has_rig_light);
					if (ks_has_sky_cycle || _stricmp(ks_sky_name, "openforge\\day_night\\sky_keep_orbit") != 0 || !ks_mkr_ok ||
						!ks_has_rig_mod || !ks_has_rig_antr || !ks_has_rig_mach || !ks_has_rig_light)
					{
						fprintf(stderr, "OPENFORGE DAY/NIGHT KEEP_SKY CHECK FAIL (orig='%s' got='%s' mkr=%d)\n",
							orig_sky_name, ks_sky_name, ks_mkr_ok);
						free(out_bytes);
						exit(1);
					}
				}
			}

			/* Third in-process bake: OF_DN_MODE_DUAL_SKY_BLEND (with rotation + spin + midnight base) */
			{
				uint8_t *ds_b = NULL;
				uint32_t ds_sz = 0u, ds_toff = 0u;
				int32_t ds_tcnt = 0;
				char ds_dst[560], ds_proj[560], ds_err[256] = "", ds_gc[256] = "";
				struct forge_scenario_edit_state *edits3;
				struct openforge_env_state *es3;
				int ds_sky_idx = -1, ds_mod_idx = -1, ds_antr_idx = -1, ds_mask_idx = -1;
				int ds_mach_ok = 0, ds_boost_ok = 0, ds_mod_ok = 0, ds_antr_ok = 0, ds_mask_ok = 0, ds_rad_off = 0, ds_shdr_ok = 0;
				int ds_wrapped_shdrs = 0;

				snprintf(ds_dst, sizeof(ds_dst), "%s.dualsky.map", dst_path);
				snprintf(ds_proj, sizeof(ds_proj), "%s.dualsky.ofproj", dst_path);
				openforge_env_reset();
				es3 = openforge_env_get_mut();
				es3->day_night.enabled = 1;
				es3->day_night.mode = OF_DN_MODE_DUAL_SKY_BLEND;
				es3->day_night.palette = OF_DN_PALETTE_HALO_RING;
				es3->day_night.cycle_period_sec = 300.0f;
				es3->day_night.start_time_hours = 6.5f;
				es3->day_night.dynamic_sun_light = 1;
				es3->day_night.lighting_style = OF_DN_LIGHT_DARK_SUN_MOON;
				es3->day_night.auto_twilight_lightmap = 0; /* headless CLI bake has no live BSP */
				es3->day_night.day_sky_yaw_deg = 45.0f;
				es3->day_night.night_sky_yaw_deg = -120.0f;
				es3->day_night.night_sky_pitch_deg = 15.0f;
				es3->day_night.night_sky_spin = 1;
				edits3 = (struct forge_scenario_edit_state *)calloc(1, sizeof(*edits3));
				if (!edits3 || !openforge_baker_bake_file(src_path, edits3, "dn_ds", ds_dst, 1, ds_err, sizeof(ds_err)))
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_SKY BAKE FAIL: %s\n", ds_err);
					free(edits3);
					remove(ds_dst);
					remove(ds_proj);
					free(out_bytes);
					exit(1);
				}
				free(edits3);
				if (!of_read_entire_file(ds_dst, &ds_b, &ds_sz) || ds_sz < 0x800u)
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_SKY READ FAIL\n");
					free(ds_b);
					remove(ds_dst);
					remove(ds_proj);
					free(out_bytes);
					exit(1);
				}
				ds_toff = b_r32(ds_b + 0x10u);
				ds_tcnt = (ds_toff + 0x28u <= ds_sz) ? b_rs32(ds_b + ds_toff + 0x0Cu) : 0;
				if (!openforge_tag_gc_verify_invariants(ds_b, ds_sz, (uint32_t)ds_tcnt, NULL, 0, ds_gc, sizeof(ds_gc)))
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_SKY INVARIANT FAIL: %s\n", ds_gc);
					free(ds_b);
					remove(ds_dst);
					remove(ds_proj);
					free(out_bytes);
					exit(1);
				}
				for (i = 0; i < ds_tcnt && ds_toff + 0x28u + (uint32_t)(i + 1) * 32u <= ds_sz; i++)
				{
					uint32_t naddr = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)i * 32u + 0x10u);
					uint32_t dva = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)i * 32u + 0x14u);
					if (naddr < OF_CE_TAG_BASE || dva < OF_CE_TAG_BASE) continue;
					if (ds_toff + (naddr - OF_CE_TAG_BASE) >= ds_sz) continue;
					{
						char const *nm = (char const *)(ds_b + ds_toff + (naddr - OF_CE_TAG_BASE));
						uint32_t fo = ds_toff + (dva - OF_CE_TAG_BASE);
						if (_stricmp(nm, "openforge\\day_night\\sky_dual") == 0) ds_sky_idx = i;
						else if (_stricmp(nm, "openforge\\day_night\\sky_dual_mod2") == 0) ds_mod_idx = i;
						else if (_stricmp(nm, "openforge\\day_night\\sky_dual_antr") == 0) ds_antr_idx = i;
						else if (_stricmp(nm, "openforge\\day_night\\tod_mask") == 0) ds_mask_idx = i;
						else if (_stricmp(nm, "openforge\\day_night\\sun_rig_mach") == 0 && fo + sizeof(struct machine_definition) <= ds_sz)
						{
							ds_mach_ok = (b_r32(ds_b + fo + (uint32_t)offsetof(struct machine_definition, object.attachments)) == 3u) ? 1 : 0;
						}
						else if (_stricmp(nm, "openforge\\day_night\\sun_light_boost") == 0 && fo + 0x160u <= ds_sz)
						{
							ds_boost_ok = ((b_r32(ds_b + fo) & 0x0003u) == 0x0003u) ? 1 : 0;
						}
						else if (strncmp(nm, "openforge\\day_night\\dual_shdr_", 29) == 0 && fo + 0x6Cu <= ds_sz)
						{
							uint32_t mc = b_r32(ds_b + fo + 0x54u);
							uint32_t mv = b_r32(ds_b + fo + 0x58u);
							uint32_t mf = (mv >= OF_CE_TAG_BASE) ? (ds_toff + (mv - OF_CE_TAG_BASE)) : 0u;
							if (mc >= 2u && mf && mf + mc * 0xDCu <= ds_sz)
							{
								uint32_t prev_m = mf + (mc - 2u) * 0xDCu;
								uint32_t last_m = mf + (mc - 1u) * 0xDCu;
								float u1s = -1.0f, v1s = -1.0f;
								memcpy(&u1s, ds_b + last_m + 0x54u, 4u);
								memcpy(&v1s, ds_b + last_m + 0x58u, 4u);
								if (b_r16(ds_b + prev_m + 0x2Cu) == 2u && b_r16(ds_b + prev_m + 0x2Eu) == 2u &&
									u1s == 0.0f && v1s == 0.0f)
								{
									ds_wrapped_shdrs++;
								}
							}
						}
					}
				}
				if (ds_mask_idx >= 0)
				{
					uint32_t bva = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)ds_mask_idx * 32u + 0x14u);
					uint32_t bfo = (bva >= OF_CE_TAG_BASE) ? (ds_toff + (bva - OF_CE_TAG_BASE)) : 0u;
					if (bfo && bfo + 0x6Cu <= ds_sz)
					{
						uint32_t bda = b_r32(ds_b + bfo + 0x64u);
						uint32_t bdo = (bda >= OF_CE_TAG_BASE) ? (ds_toff + (bda - OF_CE_TAG_BASE)) : 0u;
						if (bdo && bdo + 0x30u <= ds_sz)
							ds_mask_ok = (b_r16(ds_b + bdo + 0x04u) == OF_DN_MASK_W &&
								b_r16(ds_b + bdo + 0x06u) == OF_DN_MASK_H &&
								(b_r16(ds_b + bdo + 0x0Eu) & 0x0081u) == 0x0081u) ? 1 : 0;
					}
				}
				if (ds_mod_idx >= 0)
				{
					uint32_t mva = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)ds_mod_idx * 32u + 0x14u);
					uint32_t mfo = (mva >= OF_CE_TAG_BASE) ? (ds_toff + (mva - OF_CE_TAG_BASE)) : 0u;
					if (mfo && mfo + 0xE8u <= ds_sz)
					{
						uint32_t nc = b_r32(ds_b + mfo + 0xB8u);
						uint32_t nva = b_r32(ds_b + mfo + 0xBCu);
						uint32_t nfo = (nva >= OF_CE_TAG_BASE) ? (ds_toff + (nva - OF_CE_TAG_BASE)) : 0u;
						if (nc == 4u && nfo && nfo + 4u * 0x9Cu <= ds_sz)
						{
							float qw1 = 0.0f, qw2 = 0.0f;
							memcpy(&qw1, ds_b + nfo + 1u * 0x9Cu + 0x40u, 4u);
							memcpy(&qw2, ds_b + nfo + 2u * 0x9Cu + 0x40u, 4u);
							ds_mod_ok = (qw1 < 0.99f && qw2 < 0.99f) ? 1 : 0;
						}
					}
				}
				if (ds_antr_idx >= 0)
				{
					uint32_t ava = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)ds_antr_idx * 32u + 0x14u);
					uint32_t afo = (ava >= OF_CE_TAG_BASE) ? (ds_toff + (ava - OF_CE_TAG_BASE)) : 0u;
					if (afo && afo + 0x80u <= ds_sz)
					{
						uint32_t anva = b_r32(ds_b + afo + 0x78u);
						uint32_t anfo = (anva >= OF_CE_TAG_BASE) ? (ds_toff + (anva - OF_CE_TAG_BASE)) : 0u;
						if (anfo && anfo + 0xB4u <= ds_sz)
						{
							ds_antr_ok = (b_r16(ds_b + anfo + 0x24u) == 16u &&
								b_r16(ds_b + anfo + 0x2Cu) == 4u &&
								b_r32(ds_b + anfo + 0x6Cu) == 0x0Au) ? 1 : 0;
						}
					}
				}
				if (ds_sky_idx >= 0)
				{
					uint32_t sva = b_r32(ds_b + ds_toff + 0x28u + (uint32_t)ds_sky_idx * 32u + 0x14u);
					uint32_t sfo = (sva >= OF_CE_TAG_BASE) ? (ds_toff + (sva - OF_CE_TAG_BASE)) : 0u;
					if (sfo && sfo + 0xD0u <= ds_sz)
					{
						uint32_t slc = b_r32(ds_b + sfo + 0xC4u);
						uint32_t slva = b_r32(ds_b + sfo + 0xC8u);
						uint32_t slfo = (slva >= OF_CE_TAG_BASE) ? (ds_toff + (slva - OF_CE_TAG_BASE)) : 0u;
						if (slc > 0u && slfo && slfo + 0x74u <= ds_sz && b_r32(ds_b + slfo + 0x4Cu) == 0u)
							ds_rad_off = 1;
					}
				}
				ds_shdr_ok = (ds_wrapped_shdrs > 0) ? 1 : 0;
				free(ds_b);
				remove(ds_dst);
				remove(ds_proj);
				printf("  dn_dual_sky: sky=%d mod_ok=%d antr_ok=%d mask_ok=%d mach_ok=%d boost_ok=%d rad_off=%d wrapped_shdrs=%d invariants=10/10\n",
					ds_sky_idx >= 0 ? 1 : 0, ds_mod_ok, ds_antr_ok, ds_mask_ok, ds_mach_ok, ds_boost_ok, ds_rad_off, ds_wrapped_shdrs);
				if (ds_sky_idx < 0 || !ds_mod_ok || !ds_antr_ok || !ds_mask_ok || !ds_mach_ok || !ds_boost_ok || !ds_rad_off || !ds_shdr_ok)
				{
					fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_SKY CHECK FAIL\n");
					free(out_bytes);
					exit(1);
				}
			}

			/* Fourth in-process bake: real cross-map Xbox a10.map Space Night Sky + bloodgulch Day Sky */
			{
				char const *a10_cand[2] = { "build/windows/maps/a10.map", "maps/a10.map" };
				char const *a10_path = NULL;
				int ci;
				for (ci = 0; ci < 2; ci++)
				{
					FILE *fa = fopen(a10_cand[ci], "rb");
					if (fa) { fclose(fa); a10_path = a10_cand[ci]; break; }
				}
				if (a10_path)
				{
					uint8_t *a10_b = NULL;
					uint32_t a10_sz = 0u, a10_toff = 0u;
					int32_t a10_tcnt = 0;
					char a10_dst[560], a10_proj[560], a10_err[256] = "", a10_gc[256] = "", a10_val[512] = "";
					struct forge_scenario_edit_state *edits4;
					struct openforge_env_state *es4;
					int a10_mod_idx = -1, a10_antr_idx = -1;
					int a10_parts = 0, a10_shdrs = 0, a10_sotr = 0, a10_nodes = 0, a10_fsz = 0;
					int a10_ce_valid = 0;

					snprintf(a10_dst, sizeof(a10_dst), "%s.duala10.map", dst_path);
					snprintf(a10_proj, sizeof(a10_proj), "%s.duala10.ofproj", dst_path);
					openforge_env_reset();
					es4 = openforge_env_get_mut();
					es4->day_night.enabled = 1;
					es4->day_night.mode = OF_DN_MODE_DUAL_SKY_BLEND;
					es4->day_night.palette = OF_DN_PALETTE_HALO_RING;
					snprintf(es4->day_night.night_sky_tag_path, sizeof(es4->day_night.night_sky_tag_path), "sky\\space\\space");
					snprintf(es4->day_night.night_sky_source_map, sizeof(es4->day_night.night_sky_source_map), "%s", a10_path);
					es4->day_night.cycle_period_sec = 300.0f;
					es4->day_night.start_time_hours = 6.5f;
					es4->day_night.dynamic_sun_light = 1;
					es4->day_night.lighting_style = OF_DN_LIGHT_DARK_SUN_MOON;
					es4->day_night.auto_twilight_lightmap = 0;
					es4->day_night.night_sky_yaw_deg = 30.0f;
					es4->day_night.day_sky_yaw_deg = -15.0f;
					es4->day_night.night_sky_spin = 1;
					edits4 = (struct forge_scenario_edit_state *)calloc(1, sizeof(*edits4));
					if (!edits4 || !openforge_baker_bake_file(src_path, edits4, "dn_a10", a10_dst, 1, a10_err, sizeof(a10_err)))
					{
						fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_A10 BAKE FAIL: %s\n", a10_err);
						free(edits4);
						remove(a10_dst);
						remove(a10_proj);
						free(out_bytes);
						exit(1);
					}
					free(edits4);
					{
						char src_dir[512];
						char *sl;
						snprintf(src_dir, sizeof(src_dir), "%s", src_path);
						sl = strrchr(src_dir, '\\');
						if (!sl || (strrchr(src_dir, '/') && strrchr(src_dir, '/') > sl))
							sl = strrchr(src_dir, '/');
						if (sl) *sl = '\0';
						else snprintf(src_dir, sizeof(src_dir), ".");
						if (!openforge_validate_ce_map_file_ex(a10_dst, src_dir, 0, a10_val, sizeof(a10_val)))
						{
							fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_A10 CE VALIDATE FAIL: %s\n", a10_val);
							remove(a10_dst);
							remove(a10_proj);
							free(out_bytes);
							exit(1);
						}
					}
					a10_ce_valid = 1;
					if (!of_read_entire_file(a10_dst, &a10_b, &a10_sz) || a10_sz < 0x800u)
					{
						fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_A10 READ FAIL\n");
						free(a10_b);
						remove(a10_dst);
						remove(a10_proj);
						free(out_bytes);
						exit(1);
					}
					a10_toff = b_r32(a10_b + 0x10u);
					a10_tcnt = (a10_toff + 0x28u <= a10_sz) ? b_rs32(a10_b + a10_toff + 0x0Cu) : 0;
					if (!openforge_tag_gc_verify_invariants(a10_b, a10_sz, (uint32_t)a10_tcnt, NULL, 0, a10_gc, sizeof(a10_gc)))
					{
						fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_A10 INVARIANT FAIL: %s\n", a10_gc);
						free(a10_b);
						remove(a10_dst);
						remove(a10_proj);
						free(out_bytes);
						exit(1);
					}
					for (i = 0; i < a10_tcnt && a10_toff + 0x28u + (uint32_t)(i + 1) * 32u <= a10_sz; i++)
					{
						uint32_t naddr = b_r32(a10_b + a10_toff + 0x28u + (uint32_t)i * 32u + 0x10u);
						if (naddr < OF_CE_TAG_BASE || a10_toff + (naddr - OF_CE_TAG_BASE) >= a10_sz) continue;
						{
							char const *nm = (char const *)(a10_b + a10_toff + (naddr - OF_CE_TAG_BASE));
							if (_stricmp(nm, "openforge\\day_night\\sky_dual_mod2") == 0) a10_mod_idx = i;
							else if (_stricmp(nm, "openforge\\day_night\\sky_dual_antr") == 0) a10_antr_idx = i;
						}
					}
					if (a10_mod_idx >= 0)
					{
						uint32_t mva = b_r32(a10_b + a10_toff + 0x28u + (uint32_t)a10_mod_idx * 32u + 0x14u);
						uint32_t mfo = (mva >= OF_CE_TAG_BASE) ? (a10_toff + (mva - OF_CE_TAG_BASE)) : 0u;
						if (mfo && mfo + 0xE8u <= a10_sz)
						{
							uint32_t gva = b_r32(a10_b + mfo + 0xD4u);
							uint32_t gfo = (gva >= OF_CE_TAG_BASE) ? (a10_toff + (gva - OF_CE_TAG_BASE)) : 0u;
							uint32_t sva = b_r32(a10_b + mfo + 0xE0u);
							uint32_t sfo = (sva >= OF_CE_TAG_BASE) ? (a10_toff + (sva - OF_CE_TAG_BASE)) : 0u;
							int si;
							a10_nodes = (int)b_r32(a10_b + mfo + 0xB8u);
							a10_shdrs = (int)b_r32(a10_b + mfo + 0xDCu);
							if (gfo && gfo + 0x30u <= a10_sz)
								a10_parts = (int)b_r32(a10_b + gfo + 0x24u);
							if (sfo)
							{
								for (si = 0; si < a10_shdrs && sfo + (uint32_t)(si + 1) * 0x20u <= a10_sz; si++)
								{
									if (b_r32(a10_b + sfo + (uint32_t)si * 0x20u) == 'sotr')
										a10_sotr++;
								}
							}
						}
					}
					if (a10_antr_idx >= 0)
					{
						uint32_t ava = b_r32(a10_b + a10_toff + 0x28u + (uint32_t)a10_antr_idx * 32u + 0x14u);
						uint32_t afo = (ava >= OF_CE_TAG_BASE) ? (a10_toff + (ava - OF_CE_TAG_BASE)) : 0u;
						if (afo && afo + 0x80u <= a10_sz)
						{
							uint32_t anva = b_r32(a10_b + afo + 0x78u);
							uint32_t anfo = (anva >= OF_CE_TAG_BASE) ? (a10_toff + (anva - OF_CE_TAG_BASE)) : 0u;
							if (anfo && anfo + 0xB4u <= a10_sz)
								a10_fsz = (int)b_r16(a10_b + anfo + 0x24u);
						}
					}
					free(a10_b);
					remove(a10_dst);
					remove(a10_proj);
					printf("  dn_dual_a10: parts=%d shdrs=%d sotr=%d nodes=%d fsz=%d ce_valid=%d invariants=10/10\n",
						a10_parts, a10_shdrs, a10_sotr, a10_nodes, a10_fsz, a10_ce_valid);
					if (a10_parts < 10 || a10_sotr != 0 || a10_nodes != 4 || a10_fsz != 16 || !a10_ce_valid)
					{
						fprintf(stderr, "OPENFORGE DAY/NIGHT DUAL_A10 CHECK FAIL (parts=%d sotr=%d nodes=%d fsz=%d)\n",
							a10_parts, a10_sotr, a10_nodes, a10_fsz);
						free(out_bytes);
						exit(1);
					}
				}
			}
		}
	}
	free(out_bytes);
	exit(0);
	return 1;
}
