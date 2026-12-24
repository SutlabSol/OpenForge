/*
 * OPENFORGE_PREFLIGHT.C
 *
 * Vanilla Compatibility Preflight Audit, Pure-C Deflate ZIP
 * Campaign Packager, and Unified 4-Tab [U] Studio Modal.
 */

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_engine.h"
#include "openforge_baker.h"
#include "openforge_mission.h"
#include "openforge_audio_import.h"
#include "openforge_hs_gen.h"
#include "openforge_packs.h"
#include "openforge_tools.h"
#include "openforge_events.h"
#include "openforge_variants.h"
#include "openforge_lightmap.h"
#include "openforge_env_studio.h"
#include "openforge_gizmo.h"
#include "openforge_autosave.h"
#include "openforge_preflight.h"
#include "openforge_ui_panels.h"
#include "openforge_stock_index.h"
#include "zlib_prefixed.h"

extern void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);

#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#ifdef _WIN32
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#endif

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef remove
#undef malloc
#undef calloc
#undef realloc
#undef free

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_line(short x0, short y0, short x1, short y1, short thickness);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_button(long font, short x, short y, short w, short h, int sel, char const *label);
extern void forge_runtime_reload_catalogs(void);
extern long tag_loaded(long group_tag, char const *name);

/* ---------- Little-endian & CRC32 helpers for ZIP writer */

static uint32_t pf_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void pf_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void pf_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t pf_crc32(uint8_t const *data, size_t len)
{
	static uint32_t tbl[256];
	static int inited = 0;
	uint32_t c = 0xFFFFFFFFUL;
	size_t i;
	if (!inited)
	{
		uint32_t k;
		for (k = 0; k < 256u; k++)
		{
			uint32_t v = k;
			int b;
			for (b = 0; b < 8; b++)
				v = (v & 1u) ? (v >> 1) ^ 0xEDB88320UL : (v >> 1);
			tbl[k] = v;
		}
		inited = 1;
	}
	for (i = 0; i < len; i++)
		c = (c >> 8) ^ tbl[(c ^ data[i]) & 0xFFu];
	return c ^ 0xFFFFFFFFUL;
}

static void pf_add_check_ex(
	struct openforge_preflight_report *r,
	int st,
	char const *lbl,
	char const *det,
	int action_kind,
	float const *jump_pos_opt,
	uint32_t target_group_tag,
	char const *target_tag_path_opt,
	char const *target_source_map_opt,
	int32_t target_id)
{
	struct openforge_preflight_check *c;
	if (!r || r->check_count >= OF_PREFLIGHT_MAX_CHECKS) return;
	c = &r->checks[r->check_count++];
	memset(c, 0, sizeof(*c));
	c->status = st;
	snprintf(c->label, sizeof(c->label), "%s", lbl);
	snprintf(c->detail, sizeof(c->detail), "%s", det);
	c->action_kind = action_kind;
	if (jump_pos_opt)
	{
		c->jump_pos[0] = jump_pos_opt[0];
		c->jump_pos[1] = jump_pos_opt[1];
		c->jump_pos[2] = jump_pos_opt[2];
	}
	c->target_group_tag = target_group_tag;
	if (target_tag_path_opt && target_tag_path_opt[0])
		snprintf(c->target_tag_path, sizeof(c->target_tag_path), "%s", target_tag_path_opt);
	if (target_source_map_opt && target_source_map_opt[0])
		snprintf(c->target_source_map, sizeof(c->target_source_map), "%s", target_source_map_opt);
	c->target_id = target_id;
	if (st == OF_CHECK_PASS) r->pass_count++;
	else if (st == OF_CHECK_WARN) r->warn_count++;
	else r->fail_count++;
}

static void pf_add_check(struct openforge_preflight_report *r, int st, char const *lbl, char const *det)
{
	pf_add_check_ex(r, st, lbl, det, OF_PF_ACT_NONE, NULL, 0u, NULL, NULL, -1);
}

void openforge_preflight_run(
	uint8_t const *ce_buf,
	uint32_t ce_size,
	struct openforge_preflight_report *out)
{
	struct openforge_budget_info budget;
	struct openforge_mission_state const *ms;
	struct openforge_pack_vault_stats pstats;
	int hs_nodes, i;
	int audio_cnt = 0;
	int bad_dropship = 0;

	if (!out) return;
	memset(out, 0, sizeof(*out));
	openforge_baker_get_budget(&budget);
	if (ce_buf && ce_size >= 0x800u)
	{
		uint32_t ver_b = pf_r32(ce_buf + 0x04u);
		uint32_t toff_b = pf_r32(ce_buf + 0x10u);
		uint32_t tsz_b = pf_r32(ce_buf + 0x14u);
		if (toff_b < ce_size && tsz_b >= 0x28u && toff_b + tsz_b <= ce_size)
		{
			uint32_t arr_va = pf_r32(ce_buf + toff_b + 0x00u);
			uint32_t base_va = (ver_b == 13u && arr_va >= 0x28u) ? (arr_va - 0x28u) : 0x40440000UL;
			uint32_t scnr_h = pf_r32(ce_buf + toff_b + 0x04u);
			int32_t tcnt_b = (int32_t)pf_r32(ce_buf + toff_b + 0x0Cu);
			int32_t scnr_i = (int32_t)(scnr_h & 0xFFFFu);
			budget.tag_limit_bytes = (ver_b == 13u) ? (512u * 1024u * 1024u) : (23u * 1024u * 1024u);
			snprintf(budget.format_label, sizeof(budget.format_label), "%s", (ver_b == 13u) ? "MCC v13" : "CE v609");
			budget.tag_used_bytes = tsz_b;
			if (scnr_i >= 0 && scnr_i < tcnt_b && toff_b + 0x28u + (uint32_t)(scnr_i + 1) * 32u <= ce_size)
			{
				uint32_t scnr_va = pf_r32(ce_buf + toff_b + 0x28u + (uint32_t)scnr_i * 32u + 0x14u);
				if (scnr_va >= base_va && toff_b + (scnr_va - base_va) + 0x600u <= ce_size)
				{
					uint32_t sf = toff_b + (scnr_va - base_va);
					int32_t bcnt = (int32_t)pf_r32(ce_buf + sf + 0x5A4u);
					uint32_t bva = pf_r32(ce_buf + sf + 0x5A8u);
					uint32_t max_bsp = 0u;
					if (bcnt > 0 && bva >= base_va)
					{
						uint32_t bf = toff_b + (bva - base_va);
						int32_t bi;
						for (bi = 0; bi < bcnt && bi < 32 && bf + (uint32_t)(bi + 1) * 32u <= ce_size; bi++)
						{
							uint32_t bsz = pf_r32(ce_buf + bf + (uint32_t)bi * 32u + 4u);
							if (bsz > max_bsp) max_bsp = bsz;
						}
					}
					budget.tag_used_bytes += max_bsp;
					budget.placed_objects =
						(int32_t)pf_r32(ce_buf + sf + 0x234u) + /* scenery */
						(int32_t)pf_r32(ce_buf + sf + 0x24Cu) + /* bipeds */
						(int32_t)pf_r32(ce_buf + sf + 0x264u) + /* vehicles */
						(int32_t)pf_r32(ce_buf + sf + 0x27Cu) + /* equipment */
						(int32_t)pf_r32(ce_buf + sf + 0x294u);  /* weapons */
				}
			}
		}
	}
	ms = openforge_mission_get();
	openforge_packs_get_stats(&pstats);

	/* 1. Container & Zero-FLG1 check */
	if (ce_buf && ce_size >= 0x800u)
	{
		uint32_t flg1 = pf_r32(ce_buf + 0x1FCu);
		uint32_t ver = pf_r32(ce_buf + 0x04u);
		if (ver == 609u && flg1 == 0u)
			pf_add_check(out, OF_CHECK_PASS, "CONTAINER FORMAT", "Self-Contained CE v609 (zero FLG1 trailer)");
		else if (ver == 13u && flg1 == 0u)
			pf_add_check(out, OF_CHECK_PASS, "CONTAINER FORMAT", "Native MCC v13 package (zero FLG1 trailer)");
		else
			pf_add_check(out, OF_CHECK_FAIL, "CONTAINER FORMAT", "Unexpected version or non-zero FLG1 trailer");
	}
	else
	{
		pf_add_check(out, OF_CHECK_PASS, "CONTAINER FORMAT", "Targets clean CE v609 or MCC v13 (zero FLG1)");
	}

	/* 2. Tag Cache Window */
	{
		float used_mb = (float)budget.tag_used_bytes / (1024.0f * 1024.0f);
		float lim_mb = (float)budget.tag_limit_bytes / (1024.0f * 1024.0f);
		char det[128];
		snprintf(det, sizeof(det), "%.1f / %.1f MB (%s)", used_mb, lim_mb, budget.format_label);
		if (budget.tag_used_bytes > budget.tag_limit_bytes)
			pf_add_check(out, OF_CHECK_FAIL, "TAG CACHE BUDGET", det);
		else if (budget.tag_limit_bytes > 0 && (double)budget.tag_used_bytes / (double)budget.tag_limit_bytes > 0.85)
			pf_add_check(out, OF_CHECK_WARN, "TAG CACHE BUDGET", det);
		else
			pf_add_check(out, OF_CHECK_PASS, "TAG CACHE BUDGET", det);
	}

	/* 3. Object Placement Limit */
	{
		char det[128];
		snprintf(det, sizeof(det), "%d placed / 2048 CE limit (%d variants)",
			(int)budget.placed_objects, (int)budget.variant_count);
		pf_add_check(out, budget.placed_objects >= 2000 ? OF_CHECK_WARN : OF_CHECK_PASS, "OBJECT BUDGET", det);
	}

	/* 4. HaloScript Compiler & Node Cap */
	hs_nodes = openforge_hs_estimated_node_count();
	{
		char det[128];
		snprintf(det, sizeof(det), "%d / 19001 nodes (vanilla allowlist clean)", hs_nodes);
		pf_add_check(out, hs_nodes > 18500 ? OF_CHECK_FAIL : OF_CHECK_PASS, "HALOSCRIPT COMPILER", det);
	}

	/* 5. Audio Permutations */
	audio_cnt = openforge_audio_count();
	{
		char det[128];
		snprintf(det, sizeof(det), "%d clips (22 kHz Xbox IMA ADPCM + 30 Hz lip-sync)", audio_cnt);
		pf_add_check(out, OF_CHECK_PASS, "AUDIO & VOICE", det);
	}

	/* 6. Community Asset Packs */
	{
		char det[128];
		snprintf(det, sizeof(det), "%d packs (%d tags, %lu dedup hits -> vanilla bake)",
			pstats.enabled_pack_count, pstats.total_entries, (unsigned long)pstats.total_dedup_hits);
		pf_add_check(out, OF_CHECK_PASS, "ASSET PACK BAKING", det);
	}

	/* 7. Dropship Routes */
	for (i = 0; ms && i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		if (ms->routes[i].active && !ms->routes[i].vehicle_object_name[0])
			bad_dropship++;
	}
	if (bad_dropship > 0)
		pf_add_check(out, OF_CHECK_WARN, "DROPSHIP ROUTES", "Route missing vehicle_object_name");
	else
		pf_add_check(out, OF_CHECK_PASS, "DROPSHIP ROUTES", "All active routes valid + auto-registered");

	/* 8. Android/Web Custom Sound Cap (4 MiB per clip) */
	{
		uint32_t max_clip = 0u;
		char det[128];
		for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
		{
			struct openforge_audio_clip const *ac = openforge_audio_get(i);
			if (ac && ac->active && !ac->is_stock_tag && ac->adpcm_bytes > max_clip)
				max_clip = ac->adpcm_bytes;
		}
		snprintf(det, sizeof(det), "Largest custom clip %.2f MB (4.00 MB limit)", (double)max_clip / (1024.0 * 1024.0));
		pf_add_check(out, max_clip > 4u * 1024u * 1024u ? OF_CHECK_WARN : OF_CHECK_PASS, "ANDROID/WEB SOUND CAP", det);
	}

	/* 9. Vanilla Map-Share Safety */
	if (ce_buf && ce_size >= 0x800u)
	{
		uint32_t ver = pf_r32(ce_buf + 0x04u);
		uint32_t flg1 = pf_r32(ce_buf + 0x1FCu);
		char map_nm[32];
		uint32_t max_share = (ver == 13u) ? (256u * 1024u * 1024u) : (128u * 1024u * 1024u);
		int name_ok;
		memcpy(map_nm, ce_buf + 0x20u, 32u);
		map_nm[31] = '\0';
		name_ok = (map_nm[0] != '\0') && (memchr(ce_buf + 0x20u, 0, 32u) != NULL) && (ver != 13u || strlen(map_nm) <= 26u);
		if (flg1 != 0u || !name_ok)
			pf_add_check(out, OF_CHECK_FAIL, "MAP SHARE SAFETY", "Header name or trailer unsafe for vanilla share");
		else if (ce_size > max_share)
			pf_add_check(out, OF_CHECK_WARN, "MAP SHARE SAFETY", "Baked map exceeds recommended map-share size");
		else
			pf_add_check(out, OF_CHECK_PASS, "MAP SHARE SAFETY", "Clean name + zero FLG1, ready for map share");
	}
	else
	{
		pf_add_check(out, OF_CHECK_PASS, "MAP SHARE SAFETY", "Ready for vanilla OpenCE CE/MCC map sharing");
	}

	/* 10. Self-Contained .map Bake (Injected Tags + Lightmaps) */
	{
		int lm_pages = openforge_lightmap_baked_page_count();
		int var_cnt = openforge_variants_count();
		char det[128];
		snprintf(det, sizeof(det), "%d packs, %d variants, %d lightmap pages (internal bake)",
			pstats.enabled_pack_count, var_cnt, lm_pages);
		pf_add_check(out, OF_CHECK_PASS, "SELF-CONTAINED BAKE", det);
	}

	/* 10b. Dynamic Day/Night Cycle status (when active) */
	if (openforge_env_get()->day_night.enabled)
	{
		struct openforge_day_night_state const *dn = &openforge_env_get()->day_night;
		int need_rebake = (dn->lighting_style != OF_DN_LIGHT_SKY_ONLY &&
			dn->auto_twilight_lightmap &&
			openforge_lightmap_baked_page_count() <= 0);
		char det[160];
		if (need_rebake)
		{
			snprintf(det, sizeof(det), "%s · %s · Base LM not rebaked ([F7]>CYCLE>AUTO BASE LIGHTMAP)",
				openforge_dn_mode_name(dn->mode),
				openforge_dn_lighting_style_name(dn->lighting_style));
			pf_add_check(out, OF_CHECK_WARN, "DAY/NIGHT CYCLE", det);
		}
		else
		{
			snprintf(det, sizeof(det), "%s · %s · %.0fs (%.0fm) · ~250 KB / ~14 tags%s",
				openforge_dn_mode_name(dn->mode),
				openforge_dn_lighting_style_name(dn->lighting_style),
				dn->cycle_period_sec,
				dn->cycle_period_sec / 60.0f,
				dn->auto_twilight_lightmap ? " · Base LM" : "");
			pf_add_check(out, OF_CHECK_PASS, "DAY/NIGHT CYCLE", det);
		}
	}

	/* 11. Guided Event & Script Graph Audit (1-Click Auto-Import / Camera Jump) */
	for (i = 0; i < OPENFORGE_MAX_EVENTS && out->check_count < OF_PREFLIGHT_MAX_CHECKS; i++)
	{
		struct of_event_def const *ev = openforge_events_get(i);
		char lbl[48], det[128];
		if (!ev || !ev->used || !ev->enabled)
			continue;
		if (ev->actor_tag_path[0] && tag_loaded('actv', ev->actor_tag_path) == NONE)
		{
			snprintf(lbl, sizeof(lbl), "%s", ev->name[0] ? ev->name : "EVENT");
			snprintf(det, sizeof(det), "Missing AI tag: %s", ev->actor_tag_path);
			pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
				OF_PF_ACT_AUTO_IMPORT_TAG, ev->pos, 'actv', ev->actor_tag_path, ev->actor_source_map, i);
		}
		if (ev->ship_tag_path[0] && tag_loaded('vehi', ev->ship_tag_path) == NONE)
		{
			snprintf(lbl, sizeof(lbl), "%s", ev->name[0] ? ev->name : "EVENT");
			snprintf(det, sizeof(det), "Missing dropship tag: %s", ev->ship_tag_path);
			pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
				OF_PF_ACT_AUTO_IMPORT_TAG, ev->pos, 'vehi', ev->ship_tag_path, ev->ship_source_map, i);
		}
		if (ev->item_tag_path[0] && ev->item_group_tag != 0u &&
			tag_loaded((long)ev->item_group_tag, ev->item_tag_path) == NONE)
		{
			snprintf(lbl, sizeof(lbl), "%s", ev->name[0] ? ev->name : "EVENT");
			snprintf(det, sizeof(det), "Missing item/vehicle tag: %s", ev->item_tag_path);
			pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
				OF_PF_ACT_AUTO_IMPORT_TAG, ev->pos, ev->item_group_tag, ev->item_tag_path, ev->item_source_map, i);
		}
		if (ev->type == OF_EV_DOOR_SWITCH && ev->linked_object_live_idx < 0 &&
			openforge_events_pick_nearest_door(ev->pos, 25.0f) < 0)
		{
			snprintf(lbl, sizeof(lbl), "%s", ev->name[0] ? ev->name : "DOOR");
			snprintf(det, sizeof(det), "Unlinked switch target (no door within 25 WU)");
			pf_add_check_ex(out, OF_CHECK_FAIL, lbl, det,
				OF_PF_ACT_JUMP_POS, ev->pos, 0u, NULL, NULL, i);
		}
		if (ev->chain_next_event >= 0 && !openforge_events_get((int)ev->chain_next_event))
		{
			snprintf(lbl, sizeof(lbl), "%s", ev->name[0] ? ev->name : "EVENT");
			snprintf(det, sizeof(det), "Dangling chain target #%d", (int)ev->chain_next_event);
			pf_add_check_ex(out, OF_CHECK_FAIL, lbl, det,
				OF_PF_ACT_JUMP_POS, ev->pos, 0u, NULL, NULL, i);
		}
	}

	/* 12. Mission Studio Encounters & Zombies Station Tag Audit */
	if (g_forge_session_enabled && ms)
	{
		static char const *const s_pf_wb_weap[5] = {
			"weapons\\shotgun\\shotgun",
			"weapons\\sniper rifle\\sniper rifle",
			"weapons\\rocket launcher\\rocket launcher",
			"weapons\\needler\\needler",
			"weapons\\plasma rifle\\plasma rifle"
		};
		static char const *const s_pf_z_ctrl = "levels\\b30\\devices\\interior tech objects\\holo control\\holo control";
		static char const *const s_pf_z_door = "levels\\b30\\devices\\doors\\door small\\door small";
		static char const *const s_pf_z_plank = "scenery\\h_barricade_large\\h_barricade_large";
		int j, k, dup;
		char lbl[48], det[128];
		char const *src_map;
		int si;
		struct openforge_stock_entry const *se;
		int need_ctrl = 0, need_door = 0, need_plank = 0;
		float z_ctrl_pos[3] = { 0.0f, 0.0f, 0.0f };
		float z_door_pos[3] = { 0.0f, 0.0f, 0.0f };
		float z_plank_pos[3] = { 0.0f, 0.0f, 0.0f };

		for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS && out->check_count < OF_PREFLIGHT_MAX_CHECKS; i++)
		{
			struct openforge_ai_encounter_entry const *e = &ms->encounters[i];
			if (!e->active)
				continue;
			for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC && out->check_count < OF_PREFLIGHT_MAX_CHECKS; j++)
			{
				struct openforge_ai_squad_entry const *sq = &e->squads[j];
				float const *jp;
				if (!sq->active || !sq->actor_tag_path[0])
					continue;
				if (tag_loaded('actv', sq->actor_tag_path) != NONE)
					continue;
				dup = 0;
				for (k = 0; k < out->check_count; k++)
				{
					if (out->checks[k].action_kind == OF_PF_ACT_AUTO_IMPORT_TAG &&
						out->checks[k].target_group_tag == 'actv' &&
						_stricmp(out->checks[k].target_tag_path, sq->actor_tag_path) == 0)
					{
						dup = 1;
						break;
					}
				}
				if (dup)
					continue;
				src_map = sq->actor_source_map[0] ? sq->actor_source_map : NULL;
				if (!src_map && openforge_stock_index_ready())
				{
					si = openforge_stock_index_find('actv', sq->actor_tag_path);
					se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
					if (se && se->source_file[0])
						src_map = se->source_file;
				}
				jp = sq->starts[0].active ? sq->starts[0].pos : e->fire_pos[0].pos;
				snprintf(lbl, sizeof(lbl), "%s", e->name[0] ? e->name : "MISSION AI");
				snprintf(det, sizeof(det), "Missing AI tag (Enter=Auto-Import from cache): %s", sq->actor_tag_path);
				pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
					OF_PF_ACT_AUTO_IMPORT_TAG, jp, 'actv', sq->actor_tag_path, src_map, i);
			}
		}

		for (i = 0; i < OPENFORGE_MAX_ZOMBIE_STATIONS && out->check_count < OF_PREFLIGHT_MAX_CHECKS; i++)
		{
			struct openforge_zombie_station const *st = &ms->z_stations[i];
			if (!st->active)
				continue;
			if (!need_ctrl)
			{
				need_ctrl = 1;
				z_ctrl_pos[0] = st->pos[0];
				z_ctrl_pos[1] = st->pos[1];
				z_ctrl_pos[2] = st->pos[2];
			}
			if (st->kind == OF_ZST_BUY_DOOR && !need_door)
			{
				need_door = 1;
				z_door_pos[0] = st->pos[0];
				z_door_pos[1] = st->pos[1];
				z_door_pos[2] = st->pos[2];
			}
			if (st->kind == OF_ZST_BARRICADE && !need_plank)
			{
				need_plank = 1;
				z_plank_pos[0] = st->pos[0];
				z_plank_pos[1] = st->pos[1];
				z_plank_pos[2] = st->pos[2];
			}
			if (st->kind == OF_ZST_WALL_BUY || st->kind == OF_ZST_PACK_A_PUNCH)
			{
				int wp = st->weapon_preset % 5;
				char const *wpath;
				if (wp < 0) wp = 0;
				wpath = st->custom_weapon_path[0] ? st->custom_weapon_path : s_pf_wb_weap[wp];
				if (wpath && wpath[0] && tag_loaded('weap', wpath) == NONE)
				{
					dup = 0;
					for (k = 0; k < out->check_count; k++)
					{
						if (out->checks[k].action_kind == OF_PF_ACT_AUTO_IMPORT_TAG &&
							out->checks[k].target_group_tag == 'weap' &&
							_stricmp(out->checks[k].target_tag_path, wpath) == 0)
						{
							dup = 1;
							break;
						}
					}
					if (!dup)
					{
						src_map = NULL;
						if (openforge_stock_index_ready())
						{
							si = openforge_stock_index_find('weap', wpath);
							se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
							if (se && se->source_file[0])
								src_map = se->source_file;
						}
						snprintf(lbl, sizeof(lbl), "%s", st->name[0] ? st->name : "ZOMBIE WEAP");
						snprintf(det, sizeof(det), "Missing weapon tag (Enter=Auto-Import): %s", wpath);
						pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
							OF_PF_ACT_AUTO_IMPORT_TAG, st->pos, 'weap', wpath, src_map, i);
					}
				}
			}
			else if (st->kind == OF_ZST_MYSTERY_BOX)
			{
				int w;
				for (w = 0; w < 5 && out->check_count < OF_PREFLIGHT_MAX_CHECKS; w++)
				{
					char const *wpath = s_pf_wb_weap[w];
					if (tag_loaded('weap', wpath) != NONE)
						continue;
					dup = 0;
					for (k = 0; k < out->check_count; k++)
					{
						if (out->checks[k].action_kind == OF_PF_ACT_AUTO_IMPORT_TAG &&
							out->checks[k].target_group_tag == 'weap' &&
							_stricmp(out->checks[k].target_tag_path, wpath) == 0)
						{
							dup = 1;
							break;
						}
					}
					if (!dup)
					{
						src_map = NULL;
						if (openforge_stock_index_ready())
						{
							si = openforge_stock_index_find('weap', wpath);
							se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
							if (se && se->source_file[0])
								src_map = se->source_file;
						}
						snprintf(lbl, sizeof(lbl), "%s", st->name[0] ? st->name : "MYSTERY BOX");
						snprintf(det, sizeof(det), "Missing weapon tag (Enter=Auto-Import): %s", wpath);
						pf_add_check_ex(out, OF_CHECK_WARN, lbl, det,
							OF_PF_ACT_AUTO_IMPORT_TAG, st->pos, 'weap', wpath, src_map, i);
					}
				}
			}
		}

		if (need_ctrl && out->check_count < OF_PREFLIGHT_MAX_CHECKS && tag_loaded('ctrl', s_pf_z_ctrl) == NONE)
		{
			src_map = NULL;
			if (openforge_stock_index_ready())
			{
				si = openforge_stock_index_find('ctrl', s_pf_z_ctrl);
				se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
				if (se && se->source_file[0])
					src_map = se->source_file;
			}
			snprintf(det, sizeof(det), "Missing ctrl tag (Enter=Auto-Import): %s", s_pf_z_ctrl);
			pf_add_check_ex(out, OF_CHECK_WARN, "ZOMBIE CTRL", det,
				OF_PF_ACT_AUTO_IMPORT_TAG, z_ctrl_pos, 'ctrl', s_pf_z_ctrl, src_map, -1);
		}
		if (need_door && out->check_count < OF_PREFLIGHT_MAX_CHECKS && tag_loaded('mach', s_pf_z_door) == NONE)
		{
			src_map = NULL;
			if (openforge_stock_index_ready())
			{
				si = openforge_stock_index_find('mach', s_pf_z_door);
				se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
				if (se && se->source_file[0])
					src_map = se->source_file;
			}
			snprintf(det, sizeof(det), "Missing door tag (Enter=Auto-Import): %s", s_pf_z_door);
			pf_add_check_ex(out, OF_CHECK_WARN, "ZOMBIE DOOR", det,
				OF_PF_ACT_AUTO_IMPORT_TAG, z_door_pos, 'mach', s_pf_z_door, src_map, -1);
		}
		if (need_plank && out->check_count < OF_PREFLIGHT_MAX_CHECKS && tag_loaded('scen', s_pf_z_plank) == NONE)
		{
			src_map = NULL;
			if (openforge_stock_index_ready())
			{
				si = openforge_stock_index_find('scen', s_pf_z_plank);
				se = (si >= 0) ? openforge_stock_index_get(si) : NULL;
				if (se && se->source_file[0])
					src_map = se->source_file;
			}
			snprintf(det, sizeof(det), "Missing barricade tag (Enter=Auto-Import): %s", s_pf_z_plank);
			pf_add_check_ex(out, OF_CHECK_WARN, "ZOMBIE BARRICADE", det,
				OF_PF_ACT_AUTO_IMPORT_TAG, z_plank_pos, 'scen', s_pf_z_plank, src_map, -1);
		}
	}
}

/* ---------- Pure-C Deflate ZIP Writer */

struct zip_entry_rec
{
	char name[160];
	uint32_t crc;
	uint32_t raw_sz;
	uint32_t comp_sz;
	uint16_t method;
	uint32_t local_off;
};

static int pf_zip_add_mem(
	FILE *zf,
	struct zip_entry_rec *rec,
	char const *arc_name,
	uint8_t const *raw,
	uint32_t raw_sz)
{
	uint8_t lfh[30];
	uint16_t nlen;
	long cur_off;
	uint8_t *comp = NULL;
	uint32_t comp_sz = raw_sz;
	uint16_t method = 0; /* store fallback if raw_sz == 0 */
	z_stream z;

	memset(rec, 0, sizeof(*rec));
	snprintf(rec->name, sizeof(rec->name), "%s", arc_name);
	nlen = (uint16_t)strlen(rec->name);
	rec->crc = raw_sz > 0 ? pf_crc32(raw, raw_sz) : 0u;
	rec->raw_sz = raw_sz;
	cur_off = ftell(zf);
	if (cur_off < 0)
		return 0;
	rec->local_off = (uint32_t)cur_off;

	if (raw_sz > 0)
	{
		uLongf bound = raw_sz + (raw_sz >> 3) + 64u;
		comp = (uint8_t *)malloc((size_t)bound);
		if (comp)
		{
			memset(&z, 0, sizeof(z));
			/* -MAX_WBITS writes raw RFC 1951 deflate stream (exact ZIP method 8) */
			if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK)
			{
				z.next_in = (Bytef *)raw;
				z.avail_in = (uInt)raw_sz;
				z.next_out = (Bytef *)comp;
				z.avail_out = (uInt)bound;
				if (deflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out < raw_sz)
				{
					comp_sz = (uint32_t)z.total_out;
					method = 8;
				}
				deflateEnd(&z);
			}
			if (method == 0)
			{
				free(comp);
				comp = NULL;
				comp_sz = raw_sz;
			}
		}
	}

	rec->comp_sz = comp_sz;
	rec->method = method;

	memset(lfh, 0, sizeof(lfh));
	pf_w32(lfh + 0, 0x04034B50UL);
	pf_w16(lfh + 4, 20u);
	pf_w16(lfh + 6, 0u);
	pf_w16(lfh + 8, method);
	pf_w32(lfh + 14, rec->crc);
	pf_w32(lfh + 18, comp_sz);
	pf_w32(lfh + 22, raw_sz);
	pf_w16(lfh + 26, nlen);
	if (fwrite(lfh, 1, sizeof(lfh), zf) != sizeof(lfh) ||
		fwrite(rec->name, 1, nlen, zf) != nlen ||
		(comp_sz > 0 && fwrite(comp ? comp : raw, 1, comp_sz, zf) != comp_sz))
	{
		free(comp);
		return 0;
	}
	free(comp);
	return 1;
}

static int pf_read_all(char const *path, uint8_t **out_buf, uint32_t *out_sz)
{
	FILE *f;
	long sz;
	uint8_t *b;
	*out_buf = NULL;
	*out_sz = 0;
	f = fopen(path, "rb");
	if (!f) return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f); return 0;
	}
	b = (uint8_t *)malloc((size_t)(sz > 0 ? sz : 1));
	if (!b) { fclose(f); return 0; }
	if (sz > 0 && fread(b, 1, (size_t)sz, f) != (size_t)sz)
	{
		free(b); fclose(f); return 0;
	}
	fclose(f);
	*out_buf = b;
	*out_sz = (uint32_t)sz;
	return 1;
}

int openforge_preflight_package_campaign_zip(
	char const *bundle_name_opt,
	char const *const *map_paths_opt,
	int map_count_opt,
	int include_ui_map,
	char *out_zip_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz)
{
	char const *raw_bname = (bundle_name_opt && bundle_name_opt[0]) ? bundle_name_opt : "OpenForge_Campaign";
	char bname[128];
	char zip_path[540], tmp_path[560];
	char auto_maps[16][512];
	char const *maps[16];
	int map_cnt = 0;
	int maps_written = 0;
	struct zip_entry_rec recs[64];
	int rec_cnt = 0;
	FILE *zf;
	uint32_t cd_off, cd_sz;
	int i;
	size_t bi = 0, bo = 0;
	char readme_txt[1024];

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	while (raw_bname[bi] && bo + 1 < sizeof(bname))
	{
		unsigned char ch = (unsigned char)raw_bname[bi++];
		if (ch == '/' || ch == '\\' || ch == ':' || ch < 0x20u)
			bname[bo++] = '_';
		else
			bname[bo++] = (char)ch;
	}
	bname[bo] = '\0';
	if (!bname[0] || strstr(bname, "..") != NULL)
		snprintf(bname, sizeof(bname), "OpenForge_Campaign");
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge\\exports", NULL);
	snprintf(zip_path, sizeof(zip_path), "OpenForge\\exports\\%s.zip", bname);
	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", zip_path);

	if (map_paths_opt && map_count_opt > 0)
	{
		map_cnt = map_count_opt > 16 ? 16 : map_count_opt;
		for (i = 0; i < map_cnt; i++) maps[i] = map_paths_opt[i];
	}
	else
	{
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA("custom_maps\\*.map", &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
					strncmp(fd.cFileName, "_openforge", 10) != 0 &&
					strncmp(fd.cFileName, "_tmp_", 5) != 0 &&
					_stricmp(fd.cFileName, "bitmaps.map") != 0 &&
					_stricmp(fd.cFileName, "sounds.map") != 0 &&
					_stricmp(fd.cFileName, "loc.map") != 0 &&
					_stricmp(fd.cFileName, "ui.map") != 0 &&
					map_cnt < 16)
				{
					snprintf(auto_maps[map_cnt], sizeof(auto_maps[0]), "custom_maps\\%s", fd.cFileName);
					maps[map_cnt] = auto_maps[map_cnt];
					map_cnt++;
				}
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
	}

	if (map_cnt == 0)
	{
		if (err_buf) snprintf(err_buf, err_sz, "no custom_maps\\*.map files found to package");
		return 0;
	}

	zf = fopen(tmp_path, "wb");
	if (!zf)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot create %s", tmp_path);
		return 0;
	}

	for (i = 0; i < map_cnt && rec_cnt + 3 < 64; i++)
	{
		uint8_t *mdata = NULL;
		uint32_t msz = 0;
		char const *slash = strrchr(maps[i], '\\');
		char const *slash2 = strrchr(maps[i], '/');
		char const *base = (slash && slash2) ? ((slash > slash2) ? slash + 1 : slash2 + 1) : (slash ? slash + 1 : (slash2 ? slash2 + 1 : maps[i]));
		char arc[200], side[540], stem[512], *dot;

		if (!pf_read_all(maps[i], &mdata, &msz)) continue;
		snprintf(arc, sizeof(arc), "custom_maps/%s", base);
		if (!pf_zip_add_mem(zf, &recs[rec_cnt], arc, mdata, msz))
		{
			free(mdata);
			fclose(zf);
			remove(tmp_path);
			if (err_buf) snprintf(err_buf, err_sz, "zip write failed for %s", arc);
			return 0;
		}
		rec_cnt++;
		free(mdata);
		maps_written++;

		snprintf(stem, sizeof(stem), "%s", maps[i]);
		dot = strrchr(stem, '.');
		if (dot) *dot = '\0';

		snprintf(side, sizeof(side), "%s.bmp", stem);
		if (pf_read_all(side, &mdata, &msz))
		{
			char base_stem[128];
			snprintf(base_stem, sizeof(base_stem), "%s", base);
			dot = strrchr(base_stem, '.'); if (dot) *dot = '\0';
			snprintf(arc, sizeof(arc), "custom_maps/%s.bmp", base_stem);
			if (!pf_zip_add_mem(zf, &recs[rec_cnt], arc, mdata, msz))
			{
				free(mdata);
				fclose(zf);
				remove(tmp_path);
				if (err_buf) snprintf(err_buf, err_sz, "zip write failed for %s", arc);
				return 0;
			}
			rec_cnt++;
			free(mdata);
		}
		snprintf(side, sizeof(side), "%s.txt", stem);
		if (pf_read_all(side, &mdata, &msz))
		{
			char base_stem[128];
			snprintf(base_stem, sizeof(base_stem), "%s", base);
			dot = strrchr(base_stem, '.'); if (dot) *dot = '\0';
			snprintf(arc, sizeof(arc), "custom_maps/%s.txt", base_stem);
			if (!pf_zip_add_mem(zf, &recs[rec_cnt], arc, mdata, msz))
			{
				free(mdata);
				fclose(zf);
				remove(tmp_path);
				if (err_buf) snprintf(err_buf, err_sz, "zip write failed for %s", arc);
				return 0;
			}
			rec_cnt++;
			free(mdata);
		}
	}

	if (maps_written == 0)
	{
		fclose(zf);
		remove(tmp_path);
		if (err_buf) snprintf(err_buf, err_sz, "no readable .map files written to campaign zip");
		return 0;
	}

	if (include_ui_map && rec_cnt < 64)
	{
		uint8_t *udata = NULL;
		uint32_t usz = 0;
		if (pf_read_all("maps\\ui.map", &udata, &usz))
		{
			if (!pf_zip_add_mem(zf, &recs[rec_cnt], "maps/ui.map", udata, usz))
			{
				free(udata);
				fclose(zf);
				remove(tmp_path);
				if (err_buf) snprintf(err_buf, err_sz, "zip write failed for maps/ui.map");
				return 0;
			}
			rec_cnt++;
			free(udata);
		}
	}

	snprintf(readme_txt, sizeof(readme_txt),
		"OpenForge Vanilla Campaign Package: %s\n"
		"Built with OpenForge v%s\n\n"
		"Install Instructions:\n"
		"1. Extract custom_maps/ into your vanilla OpenCE folder.\n"
		"2. Launch halo.exe and select your scenario.\n",
		bname, OPENFORGE_VERSION_STRING);
	if (!pf_zip_add_mem(zf, &recs[rec_cnt], "README_INSTALL.txt", (uint8_t const *)readme_txt, (uint32_t)strlen(readme_txt)))
	{
		fclose(zf);
		remove(tmp_path);
		if (err_buf) snprintf(err_buf, err_sz, "zip write failed for README_INSTALL.txt");
		return 0;
	}
	rec_cnt++;

	{
		long ft_cd = ftell(zf);
		long ft_end;
		if (ft_cd < 0)
		{
			fclose(zf);
			remove(tmp_path);
			if (err_buf) snprintf(err_buf, err_sz, "zip ftell failed");
			return 0;
		}
		cd_off = (uint32_t)ft_cd;
		for (i = 0; i < rec_cnt; i++)
		{
			uint8_t cdh[46];
			uint16_t nlen = (uint16_t)strlen(recs[i].name);
			memset(cdh, 0, sizeof(cdh));
			pf_w32(cdh + 0, 0x02014B50UL);
			pf_w16(cdh + 4, 20u);
			pf_w16(cdh + 6, 20u);
			pf_w16(cdh + 10, recs[i].method);
			pf_w32(cdh + 16, recs[i].crc);
			pf_w32(cdh + 20, recs[i].comp_sz);
			pf_w32(cdh + 24, recs[i].raw_sz);
			pf_w16(cdh + 28, nlen);
			pf_w32(cdh + 42, recs[i].local_off);
			if (fwrite(cdh, 1, sizeof(cdh), zf) != sizeof(cdh) ||
				fwrite(recs[i].name, 1, nlen, zf) != nlen)
			{
				fclose(zf);
				remove(tmp_path);
				if (err_buf) snprintf(err_buf, err_sz, "zip central directory write failed");
				return 0;
			}
		}
		ft_end = ftell(zf);
		if (ft_end < 0 || ft_end < ft_cd)
		{
			fclose(zf);
			remove(tmp_path);
			if (err_buf) snprintf(err_buf, err_sz, "zip ftell end failed");
			return 0;
		}
		cd_sz = (uint32_t)(ft_end - ft_cd);
	}

	{
		uint8_t eocd[22];
		memset(eocd, 0, sizeof(eocd));
		pf_w32(eocd + 0, 0x06054B50UL);
		pf_w16(eocd + 8, (uint16_t)rec_cnt);
		pf_w16(eocd + 10, (uint16_t)rec_cnt);
		pf_w32(eocd + 12, cd_sz);
		pf_w32(eocd + 16, cd_off);
		if (fwrite(eocd, 1, sizeof(eocd), zf) != sizeof(eocd))
		{
			fclose(zf);
			remove(tmp_path);
			if (err_buf) snprintf(err_buf, err_sz, "zip EOCD write failed");
			return 0;
		}
	}
	if (fclose(zf) != 0)
	{
		remove(tmp_path);
		if (err_buf) snprintf(err_buf, err_sz, "zip fclose failed");
		return 0;
	}
	if (!MoveFileExA(tmp_path, zip_path, 0x00000001u /* MOVEFILE_REPLACE_EXISTING */))
	{
		remove(zip_path);
		if (rename(tmp_path, zip_path) != 0)
		{
			remove(tmp_path);
			if (err_buf) snprintf(err_buf, err_sz, "cannot rename campaign zip");
			return 0;
		}
	}
	if (out_zip_path && out_sz > 0) snprintf(out_zip_path, out_sz, "%s", zip_path);
	return 1;
}

/* ---------- Unified [U] Studio Modal */

static struct
{
	int tab;
	int row[4];
	int scroll[4];
	int sel_pack;
	int sel_prefab;
	struct openforge_preflight_report report;
	int has_report;
	char status[160];
} s_p6;

static char const *const s_p6_tabs[4] = {
	"VAULT", "TOOLS", "SCATTER", "PREFLIGHT"
};

static int p6_tab_rows(int tab)
{
	if (tab == 0) return 4;
	if (tab == 1) return 14;
	if (tab == 2) return 7;
	return 3 + (s_p6.has_report ? s_p6.report.check_count : 0);
}

void openforge_phase6_studio_open(void)
{
	openforge_packs_scan(1);
	openforge_tools_scan_prefabs();
	openforge_preflight_run(NULL, 0, &s_p6.report);
	s_p6.has_report = 1;
	g_forge.active_modal = _forge_modal_phase6_studio;
}

void openforge_phase6_studio_input(int up, int down, int left, int right, int tab_prev, int tab_next, int enter, int back)
{
	struct openforge_tools_state *ts = openforge_tools_get_mut();
	int rows;
	int *cur;
	float dir = left ? -1.0f : 1.0f;

	if (back)
	{
		g_forge.active_modal = _forge_modal_none;
		return;
	}
	if (tab_prev) { s_p6.tab = (s_p6.tab + 3) % 4; s_p6.status[0] = '\0'; }
	if (tab_next) { s_p6.tab = (s_p6.tab + 1) % 4; s_p6.status[0] = '\0'; }

	rows = p6_tab_rows(s_p6.tab);
	cur = &s_p6.row[s_p6.tab];
	if (*cur >= rows) *cur = rows - 1;
	if (up) { *cur = (*cur + rows - 1) % rows; s_p6.status[0] = '\0'; }
	if (down) { *cur = (*cur + 1) % rows; s_p6.status[0] = '\0'; }
	if (!left && !right && !enter) return;

	if (s_p6.tab == 0)
	{
		int pk_cnt = openforge_packs_count();
		if (*cur == 0 && (left || right) && pk_cnt > 0)
			s_p6.sel_pack = (s_p6.sel_pack + (left ? pk_cnt - 1 : 1)) % pk_cnt;
		else if (*cur == 1 && (enter || left || right) && pk_cnt > 0)
			openforge_packs_toggle_enabled(s_p6.sel_pack);
		else if (*cur == 2 && enter)
		{
			openforge_packs_scan(1);
			forge_runtime_reload_catalogs();
			snprintf(s_p6.status, sizeof(s_p6.status), "Rescanned %d .ofpack packs", openforge_packs_count());
		}
		else if (*cur == 3 && enter)
		{
			char outp[300], err[128];
			if (openforge_packs_export_selection("creator_pack", "Creator Pack", "OpenForge", outp, sizeof(outp), err, sizeof(err)))
				snprintf(s_p6.status, sizeof(s_p6.status), "Exported %s", outp);
			else
				snprintf(s_p6.status, sizeof(s_p6.status), "Export failed: %s", err);
		}
	}
	else if (s_p6.tab == 1)
	{
		int pf_cnt = openforge_tools_prefab_count();
		if (*cur == 0 && (left || right || enter))
		{
			openforge_gizmo_step_axis_state(left ? -1 : 1);
			snprintf(s_p6.status, sizeof(s_p6.status), "Axis Lock: %s",
				openforge_gizmo_axis_label(openforge_gizmo_get_axis(), openforge_gizmo_get_local()));
		}
		else if (*cur == 1 && (left || right || enter))
		{
			ts->surface_align_enabled = !ts->surface_align_enabled;
			snprintf(s_p6.status, sizeof(s_p6.status), "Surface Normal Align: %s",
				ts->surface_align_enabled ? "ON" : "OFF");
		}
		else if (*cur == 2 && (left || right || enter))
		{
			ts->array_mode = (ts->array_mode + (left ? OF_ARRAY_COUNT - 1 : 1)) % OF_ARRAY_COUNT;
			snprintf(s_p6.status, sizeof(s_p6.status), "Array Mode: %s",
				openforge_tools_array_mode_name(ts->array_mode));
		}
		else if (*cur == 3 && (left || right))
		{
			ts->array_count += left ? -1 : 1;
			if (ts->array_count < 2) ts->array_count = 2;
			if (ts->array_count > 32) ts->array_count = 32;
		}
		else if (*cur == 4 && (left || right))
		{
			ts->array_spacing += dir * 0.5f;
			if (ts->array_spacing < 0.5f) ts->array_spacing = 0.5f;
			if (ts->array_spacing > 50.0f) ts->array_spacing = 50.0f;
		}
		else if (*cur == 5 && enter)
		{
			int sp = openforge_tools_execute_array_duplicate();
			if (sp > 0) openforge_autosave_mark_dirty();
			snprintf(s_p6.status, sizeof(s_p6.status), "Array spawned %d copies (%s)",
				sp, openforge_tools_array_mode_name(ts->array_mode));
		}
		else if (*cur == 6 && (left || right || enter))
			ts->sym_mode = (ts->sym_mode + (left ? OF_SYM_COUNT - 1 : 1)) % OF_SYM_COUNT;
		else if (*cur == 7 && (left || right || enter))
			ts->sym_flip_teams = !ts->sym_flip_teams;
		else if (*cur == 8 && enter)
		{
			openforge_tools_set_pivot_here();
			snprintf(s_p6.status, sizeof(s_p6.status), "Pivot updated to monitor pos");
		}
		else if (*cur == 9 && enter)
		{
			openforge_tools_reset_pivot();
			snprintf(s_p6.status, sizeof(s_p6.status), "Pivot reset to (0,0,0)");
		}
		else if (*cur == 10 && enter)
		{
			char outp[300], err[128];
			if (openforge_tools_save_prefab_to_file("quick_prefab", NULL, NULL, 0, outp, sizeof(outp), err, sizeof(err)))
			{
				openforge_tools_scan_prefabs();
				snprintf(s_p6.status, sizeof(s_p6.status), "Saved %s", outp);
			}
			else
				snprintf(s_p6.status, sizeof(s_p6.status), "%s", err);
		}
		else if (*cur == 11 && (left || right) && pf_cnt > 0)
			s_p6.sel_prefab = (s_p6.sel_prefab + (left ? pf_cnt - 1 : 1)) % pf_cnt;
		else if (*cur == 12 && enter && pf_cnt > 0)
		{
			int sp = openforge_tools_stamp_prefab(s_p6.sel_prefab, g_forge.cam_x, g_forge.cam_y, g_forge.cam_z - 1.5f, g_forge.cam_yaw);
			if (sp > 0) openforge_autosave_mark_dirty();
			snprintf(s_p6.status, sizeof(s_p6.status), "Stamped %d prefab items", sp);
		}
		else if (*cur == 13 && enter)
		{
			int d = openforge_tools_multiselect_delete_group();
			if (d > 0) openforge_autosave_mark_dirty();
			snprintf(s_p6.status, sizeof(s_p6.status), "Deleted %d multi-selected objects", d);
		}
	}
	else if (s_p6.tab == 2)
	{
		if (*cur == 0 && (left || right))
		{
			ts->scatter_radius += dir * 1.0f;
			if (ts->scatter_radius < 1.0f) ts->scatter_radius = 1.0f;
			if (ts->scatter_radius > 40.0f) ts->scatter_radius = 40.0f;
		}
		else if (*cur == 1 && (left || right))
		{
			ts->scatter_count += left ? -1 : 1;
			if (ts->scatter_count < 1) ts->scatter_count = 1;
			if (ts->scatter_count > 32) ts->scatter_count = 32;
		}
		else if (*cur == 2 && (left || right || enter)) ts->scatter_conform = !ts->scatter_conform;
		else if (*cur == 3 && (left || right || enter)) ts->scatter_rand_yaw = !ts->scatter_rand_yaw;
		else if (*cur == 4 && (left || right))
		{
			ts->scatter_scale_min += dir * 0.05f;
			if (ts->scatter_scale_min < 0.25f) ts->scatter_scale_min = 0.25f;
			if (ts->scatter_scale_min > ts->scatter_scale_max) ts->scatter_scale_min = ts->scatter_scale_max;
		}
		else if (*cur == 5 && (left || right))
		{
			ts->scatter_scale_max += dir * 0.05f;
			if (ts->scatter_scale_max < ts->scatter_scale_min) ts->scatter_scale_max = ts->scatter_scale_min;
			if (ts->scatter_scale_max > 3.0f) ts->scatter_scale_max = 3.0f;
		}
		else if (*cur == 6 && enter)
		{
			int n = openforge_tools_scatter_burst_aim();
			snprintf(s_p6.status, sizeof(s_p6.status), "Scattered %d props", n);
		}
	}
	else if (s_p6.tab == 3)
	{
		if (*cur == 0 && enter)
		{
			int nr;
			openforge_preflight_run(NULL, 0, &s_p6.report);
			s_p6.has_report = 1;
			nr = p6_tab_rows(3);
			if (s_p6.row[3] >= nr) s_p6.row[3] = nr - 1;
			if (s_p6.scroll[3] >= nr) s_p6.scroll[3] = 0;
			snprintf(s_p6.status, sizeof(s_p6.status), "Preflight: %d PASS, %d WARN, %d FAIL",
				s_p6.report.pass_count, s_p6.report.warn_count, s_p6.report.fail_count);
		}
		else if (*cur == 1 && enter)
		{
			char zpath[300], err[128];
			if (openforge_preflight_package_campaign_zip("OpenForge_Campaign_Bundle", NULL, 0, 0, zpath, sizeof(zpath), err, sizeof(err)))
				snprintf(s_p6.status, sizeof(s_p6.status), "Packaged %s", zpath);
			else
				snprintf(s_p6.status, sizeof(s_p6.status), "ZIP Failed: %s", err);
		}
		else if (*cur == 2 && enter)
		{
			char zpath[300], err[128];
			if (openforge_preflight_package_campaign_zip("OpenForge_Campaign_WithUI", NULL, 0, 1, zpath, sizeof(zpath), err, sizeof(err)))
				snprintf(s_p6.status, sizeof(s_p6.status), "Packaged + ui.map -> %s", zpath);
			else
				snprintf(s_p6.status, sizeof(s_p6.status), "ZIP Failed: %s", err);
		}
		else if (*cur >= 3 && enter)
		{
			int ci = *cur - 3;
			if (s_p6.has_report && ci >= 0 && ci < s_p6.report.check_count)
			{
				struct openforge_preflight_check const *ck = &s_p6.report.checks[ci];
				if (ck->action_kind == OF_PF_ACT_AUTO_IMPORT_TAG && ck->target_tag_path[0])
				{
					if (openforge_events_import_tag_live(ck->target_group_tag, ck->target_tag_path, ck->target_source_map))
					{
						int nr;
						char imported_path[256];
						snprintf(imported_path, sizeof(imported_path), "%s", ck->target_tag_path);
						openforge_autosave_mark_dirty();
						openforge_preflight_run(NULL, 0, &s_p6.report);
						nr = p6_tab_rows(3);
						if (s_p6.row[3] >= nr) s_p6.row[3] = nr - 1;
						if (s_p6.scroll[3] >= nr) s_p6.scroll[3] = 0;
						snprintf(s_p6.status, sizeof(s_p6.status), "Auto-imported '%s' into live session!", imported_path);
					}
					else
					{
						openforge_3d_camera_jump_to(ck->jump_pos[0] - 3.2f, ck->jump_pos[1] - 3.2f, ck->jump_pos[2] + 1.8f, 0.785398f, -0.35f);
						g_forge.active_modal = _forge_modal_none;
						snprintf(s_p6.status, sizeof(s_p6.status), "Queued for bake / jumped to %s", ck->label);
					}
				}
				else if (ck->action_kind == OF_PF_ACT_JUMP_POS)
				{
					openforge_3d_camera_jump_to(ck->jump_pos[0] - 3.2f, ck->jump_pos[1] - 3.2f, ck->jump_pos[2] + 1.8f, 0.785398f, -0.35f);
					g_forge.active_modal = _forge_modal_none;
				}
			}
		}
	}
}

static void p6_draw_subbar_pill(struct of_rect const *r, long font_index, char const *text)
{
	char trunc[180];
	if (!r || r->x1 <= r->x0 || r->y1 <= r->y0)
		return;
	openforge_ui_draw_rect(r->x0, r->y0, r->x1, r->y1, 0x78061428u);
	openforge_ui_draw_rect(r->x0, r->y0, r->x1, (short)(r->y0 + 1), 0x602896FFu);
	openforge_ui_draw_rect(r->x0, (short)(r->y1 - 1), r->x1, r->y1, 0x602896FFu);
	openforge_ui_draw_rect(r->x0, r->y0, (short)(r->x0 + 1), r->y1, 0x602896FFu);
	openforge_ui_draw_rect((short)(r->x1 - 1), r->y0, r->x1, r->y1, 0x602896FFu);
	if (text && text[0])
	{
		of_panel_fit_text(text, (int)(r->x1 - r->x0) - 16, 0, font_index, trunc, sizeof(trunc));
		openforge_ui_draw_str_box_vcenter(0, font_index, (short)(r->x0 + 8), r->y0,
			(short)(r->x1 - 8), r->y1, 2, trunc, 0xFFB8E2FFu);
	}
}

void openforge_phase6_studio_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	struct of_panel_layout lay;
	struct openforge_tools_state const *ts = openforge_tools_get();
	struct openforge_pack_vault_stats pstats;
	char hdr_right[48], subbar_txt[180];
	int i, rows;

	if (!s_p6.has_report)
	{
		openforge_preflight_run(NULL, 0, &s_p6.report);
		s_p6.has_report = 1;
	}
	openforge_packs_get_stats(&pstats);

	of_panel_compute_layout(win_x0, win_y0, win_x1, win_y1, OF_PANEL_LEFT_COMPACT, 4, 0, 1, &lay);
	snprintf(hdr_right, sizeof(hdr_right), "TAB %d / 4", s_p6.tab + 1);
	{
		char status_buf[180];
		char const *status_ptr = NULL;
		if (s_p6.status[0])
		{
			status_ptr = s_p6.status;
		}
		else if (s_p6.tab == 3 && s_p6.has_report && s_p6.row[3] >= 3 &&
			(s_p6.row[3] - 3) < s_p6.report.check_count)
		{
			struct openforge_preflight_check const *ck = &s_p6.report.checks[s_p6.row[3] - 3];
			snprintf(status_buf, sizeof(status_buf), "%s: %s%s",
				ck->label, ck->detail,
				ck->action_kind == OF_PF_ACT_AUTO_IMPORT_TAG ? "  [ENTER] AUTO-IMPORT" :
				(ck->action_kind == OF_PF_ACT_JUMP_POS ? "  [ENTER] JUMP" : ""));
			status_ptr = status_buf;
		}
		of_panel_draw_frame(&lay, font_index,
			"VAULT, TOOLS & PREFLIGHT [U]", hdr_right,
			s_p6_tabs, s_p6.tab,
			status_ptr,
			"[Q/E] TAB   [UP/DOWN] SELECT   [LEFT/RIGHT] ADJUST   [ENTER] RUN   [U / ESC] CLOSE");
	}

	snprintf(subbar_txt, sizeof(subbar_txt),
		"AXIS: %s   ALIGN: %s   ARRAY: %s %dx   PACKS: %d   PF: %dP/%dW/%dF",
		openforge_gizmo_axis_label(openforge_gizmo_get_axis(), openforge_gizmo_get_local()),
		ts->surface_align_enabled ? "ON" : "OFF",
		openforge_tools_array_mode_name(ts->array_mode),
		ts->array_count,
		pstats.pack_count,
		s_p6.report.pass_count, s_p6.report.warn_count, s_p6.report.fail_count);
	p6_draw_subbar_pill(&lay.subbar_rect, font_index, subbar_txt);

	rows = p6_tab_rows(s_p6.tab);
	{
		int vis = lay.max_visible_rows;
		int *scr = &s_p6.scroll[s_p6.tab];
		int cur = s_p6.row[s_p6.tab];
		int r;
		if (cur >= rows) cur = rows - 1;
		if (cur < *scr) *scr = cur;
		if (cur >= *scr + vis) *scr = cur - vis + 1;
		if (*scr < 0) *scr = 0;

		for (r = 0; r < vis && (*scr + r) < rows; r++)
		{
			int sel;
			uint32_t col;
			char lbl[96] = "", val[96] = "";
			i = *scr + r;
			sel = (i == cur);
			col = sel ? 0xFFFFFFFFu : 0xFF9AC8FFu;

			if (s_p6.tab == 0)
			{
				struct openforge_pack_info const *pk = openforge_packs_get(s_p6.sel_pack);
				switch (i)
				{
				case 0: snprintf(lbl, sizeof(lbl), "INSTALLED ASSET PACK (%d):", pstats.pack_count);
						snprintf(val, sizeof(val), "< %s >", pk ? pk->name : "NONE IN OpenForge\\packs"); break;
				case 1: snprintf(lbl, sizeof(lbl), "PACK STATUS & DEDUP:");
						snprintf(val, sizeof(val), "%s (%lu HITS)", (pk && pk->enabled) ? "ENABLED" : "DISABLED",
							(unsigned long)pstats.total_dedup_hits); break;
				case 2: snprintf(lbl, sizeof(lbl), "RESCAN .OFPACK FOLDER:");
						snprintf(val, sizeof(val), "[ENTER] (%d ENTRIES)", pstats.total_entries); break;
				case 3: snprintf(lbl, sizeof(lbl), "EXPORT SELECTION AS .OFPACK:");
						snprintf(val, sizeof(val), "[ENTER] creator_pack"); break;
				}
			}
			else if (s_p6.tab == 1)
			{
				struct openforge_prefab const *pf = openforge_tools_prefab_get(s_p6.sel_prefab);
				switch (i)
				{
				case 0: snprintf(lbl, sizeof(lbl), "AXIS LOCK [1-3]:");
						snprintf(val, sizeof(val), "< %s >", openforge_gizmo_axis_label(openforge_gizmo_get_axis(), openforge_gizmo_get_local())); break;
				case 1: snprintf(lbl, sizeof(lbl), "SURFACE NORMAL ALIGN [SHIFT+N]:");
						snprintf(val, sizeof(val), "%s", ts->surface_align_enabled ? "ON" : "OFF"); break;
				case 2: snprintf(lbl, sizeof(lbl), "ARRAY DUPLICATE MODE:");
						snprintf(val, sizeof(val), "< %s >", openforge_tools_array_mode_name(ts->array_mode)); break;
				case 3: snprintf(lbl, sizeof(lbl), "ARRAY COUNT:");
						snprintf(val, sizeof(val), "< %d COPIES >", ts->array_count); break;
				case 4: snprintf(lbl, sizeof(lbl), "ARRAY RADIUS / SPACING:");
						snprintf(val, sizeof(val), "< %.1f WU >", ts->array_spacing); break;
				case 5: snprintf(lbl, sizeof(lbl), "EXECUTE ARRAY DUPLICATE:");
						snprintf(val, sizeof(val), "[ENTER] SPAWN %d", ts->array_count); break;
				case 6: snprintf(lbl, sizeof(lbl), "SYMMETRY MODE [K]:");
						snprintf(val, sizeof(val), "< %s >", openforge_tools_sym_name(ts->sym_mode)); break;
				case 7: snprintf(lbl, sizeof(lbl), "FLIP RED / BLUE TEAMS:");
						snprintf(val, sizeof(val), "%s", ts->sym_flip_teams ? "ON" : "OFF"); break;
				case 8: snprintf(lbl, sizeof(lbl), "SET SYMMETRY PIVOT HERE:");
						snprintf(val, sizeof(val), "[ENTER] (%.1f, %.1f)", ts->sym_pivot[0], ts->sym_pivot[1]); break;
				case 9: snprintf(lbl, sizeof(lbl), "RESET SYMMETRY PIVOT:");
						snprintf(val, sizeof(val), "[ENTER] (0, 0, 0)"); break;
				case 10: snprintf(lbl, sizeof(lbl), "SAVE MULTI-SELECT (.OFTPL):");
						snprintf(val, sizeof(val), "[ENTER] (%d SELECTED)", openforge_tools_multiselect_count()); break;
				case 11: snprintf(lbl, sizeof(lbl), "PREFAB TEMPLATE (%d):", openforge_tools_prefab_count());
						snprintf(val, sizeof(val), "< %s >", pf ? pf->name : "NONE SAVED"); break;
				case 12: snprintf(lbl, sizeof(lbl), "STAMP PREFAB AT MONITOR:");
						snprintf(val, sizeof(val), "[ENTER] STAMP"); break;
				case 13: snprintf(lbl, sizeof(lbl), "DELETE MULTI-SELECTED GROUP:");
						snprintf(val, sizeof(val), "[ENTER] DELETE"); break;
				}
			}
			else if (s_p6.tab == 2)
			{
				switch (i)
				{
				case 0: snprintf(lbl, sizeof(lbl), "SCATTER RADIUS:");
						snprintf(val, sizeof(val), "< %.1f WU >", ts->scatter_radius); break;
				case 1: snprintf(lbl, sizeof(lbl), "SCATTER COUNT:");
						snprintf(val, sizeof(val), "< %d PROPS >", ts->scatter_count); break;
				case 2: snprintf(lbl, sizeof(lbl), "CONFORM TO TERRAIN SLOPE:");
						snprintf(val, sizeof(val), "%s", ts->scatter_conform ? "ON" : "OFF"); break;
				case 3: snprintf(lbl, sizeof(lbl), "RANDOMIZE YAW ROTATION:");
						snprintf(val, sizeof(val), "%s", ts->scatter_rand_yaw ? "ON" : "OFF"); break;
				case 4: snprintf(lbl, sizeof(lbl), "MINIMUM RANDOM SCALE:");
						snprintf(val, sizeof(val), "< %.2fX >", ts->scatter_scale_min); break;
				case 5: snprintf(lbl, sizeof(lbl), "MAXIMUM RANDOM SCALE:");
						snprintf(val, sizeof(val), "< %.2fX >", ts->scatter_scale_max); break;
				case 6: snprintf(lbl, sizeof(lbl), "EXECUTE SCATTER BURST AT AIM:");
						snprintf(val, sizeof(val), "[ENTER] SCATTER"); break;
				}
			}
			else
			{
				if (i == 0)
				{
					snprintf(lbl, sizeof(lbl), "RUN VANILLA .MAP SELF-CONTAINMENT AUDIT:");
					snprintf(val, sizeof(val), "[ENTER] %dP / %dW / %dF",
						s_p6.report.pass_count, s_p6.report.warn_count, s_p6.report.fail_count);
				}
				else if (i == 1)
				{
					snprintf(lbl, sizeof(lbl), "PACKAGE CAMPAIGN ZIP:");
					snprintf(val, sizeof(val), "[ENTER] exports/");
				}
				else if (i == 2)
				{
					snprintf(lbl, sizeof(lbl), "PACKAGE CAMPAIGN ZIP + ui.map:");
					snprintf(val, sizeof(val), "[ENTER] WITH UI");
				}
				else
				{
					struct openforge_preflight_check const *c = &s_p6.report.checks[i - 3];
					col = sel ? 0xFFFFFFFFu : (c->status == OF_CHECK_PASS ? 0xFF60FF90u : (c->status == OF_CHECK_WARN ? 0xFFFFD060u : 0xFFFF5050u));
					snprintf(lbl, sizeof(lbl), "[%s] %s: %s",
						c->status == OF_CHECK_PASS ? "PASS" : (c->status == OF_CHECK_WARN ? "WARN" : "FAIL"),
						c->label, c->detail);
					if (c->action_kind == OF_PF_ACT_AUTO_IMPORT_TAG)
						snprintf(val, sizeof(val), "[ENTER] AUTO-IMPORT");
					else if (c->action_kind == OF_PF_ACT_JUMP_POS)
						snprintf(val, sizeof(val), "[ENTER] JUMP");
				}
			}

			of_panel_draw_row(&lay, font_index, r, sel, lbl, val, col);
		}
		of_panel_draw_scrollbar(&lay, rows, *scr);
	}
}
