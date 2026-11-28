/*
 * OPENFORGE_HS_GEN.C
 *
 * Phase 4: Visual Mission Logic -> Clean HaloScript (.hsc) Generator &
 * Self-Contained Bytecode Compiler writing native CE v609 hs_syntax_data,
 * hs_scripts, hs_globals, hs_references, and hs_string_constants directly
 * (bypassing hs_compile.c's tag_block_resize which is stubbed in cache mode).
 */

#include "cseries.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "hs/hs.h"
#include "hs/hs_scenario_definitions.h"
#include "scenario/scenario_definitions.h"
#include "memory/data.h"
#include "openforge_hs_gen.h"
#include "openforge_mission.h"
#include "openforge_stock_mission.h"
#include "openforge_audio_import.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef malloc
#undef calloc
#undef realloc
#undef free

#define OF_CE_TAG_BASE 0x40440000UL
#define HS_MAX_NODES   19001
#define HS_MAX_SCRIPTS 512
#define HS_MAX_GLOBALS 581
#define HS_MAX_REFS    256
#define HS_STR_CONSOLE 0x400u

#define HS_FLAG_PRIMITIVE (1u << 0)
#define HS_FLAG_SCRIPT    (1u << 1)
#define HS_FLAG_GLOBAL    (1u << 2)
#define HS_FLAG_PERMANENT (1u << 3)

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers from openforge_cache_builder.c */
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern void openforge_cb_replace_block_array(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t blk_off,
	uint32_t count,
	uint32_t elem_sz,
	uint32_t *out_arr_foff);
extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);

static char s_hs_last_error[512] = "";
static int32_t s_hs_est_nodes = 0;

char const *openforge_hs_last_error(void)
{
	return s_hs_last_error;
}

int32_t openforge_hs_estimated_node_count(void)
{
	return s_hs_est_nodes;
}

/* ---------- little-endian helpers */

static uint16_t hs_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t hs_rs16(void const *p)
{
	return (int16_t)hs_r16(p);
}

static uint32_t hs_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t hs_rs32(void const *p)
{
	return (int32_t)hs_r32(p);
}

static void hs_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void hs_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* ---------- Denylist Matching source/hs/hs.c:12982-13000 */

static char const *const s_denied_funcs[] = {
	"player0_look_invert_pitch",
	"sv_end_game",
	"sv_say",
	NULL
};

static char const *const s_denied_globals[] = {
	"cheat_deathless_player",
	"rider_ejection",
	"stun_enable",
	"rasterizer_near_clip_distance",
	"rasterizer_far_clip_distance",
	"rasterizer_first_person_weapon_near_clip_distance",
	"rasterizer_first_person_weapon_far_clip_distance",
	NULL
};

static int is_denied_name(char const *tok, char const *const *list)
{
	int i;
	for (i = 0; list[i]; i++)
	{
		if (_stricmp(tok, list[i]) == 0)
			return 1;
	}
	return 0;
}

/* ---------- Code Generator Helpers */

struct hs_str_acc
{
	char *buf;
	size_t len;
	size_t cap;
};

static void hsa_printf(struct hs_str_acc *a, char const *fmt, ...)
{
	va_list ap;
	int n;
	if (!a || !a->buf || a->len + 1 >= a->cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(a->buf + a->len, a->cap - a->len, fmt, ap);
	va_end(ap);
	if (n > 0)
	{
		size_t add = (size_t)n;
		if (a->len + add >= a->cap)
			a->len = a->cap - 1;
		else
			a->len += add;
	}
}

static void hsa_emit_quoted(struct hs_str_acc *a, char const *s)
{
	char const *p;
	hsa_printf(a, "\"");
	for (p = s ? s : ""; *p; p++)
	{
		if (*p == '"')
			hsa_printf(a, " ");
		else if (*p == '\r' || *p == '\n')
			hsa_printf(a, " ");
		else
			hsa_printf(a, "%c", *p);
	}
	hsa_printf(a, "\"");
}

static void resolve_audio_tag_or_path(char const *arg, int want_lsnd, char *out, size_t out_sz)
{
	int idx = openforge_audio_find_by_name(arg);
	if (idx >= 0)
	{
		struct openforge_audio_clip const *c = openforge_audio_get(idx);
		if (c)
		{
			(void)want_lsnd;
			snprintf(out, out_sz, "%s", c->tag_path);
			return;
		}
	}
	snprintf(out, out_sz, "%s", (arg && arg[0]) ? arg : "");
}

static void emit_trigger_condition(
	struct hs_str_acc *a,
	struct openforge_mission_state const *ms,
	struct openforge_trigger_entry const *tr)
{
	switch (tr->cond_type)
	{
	case OF_COND_PLAYER_IN_VOLUME:
		hsa_printf(a, "(volume_test_objects \"%s\" (players))",
			tr->target_name[0] ? tr->target_name : "tv_0");
		break;
	case OF_COND_AI_DEAD:
		hsa_printf(a, "(<= (ai_living_count \"%s\") 0)",
			tr->target_name[0] ? tr->target_name : "enc_0");
		break;
	case OF_COND_AI_COUNT_LE:
		hsa_printf(a, "(<= (ai_living_count \"%s\") %d)",
			tr->target_name[0] ? tr->target_name : "enc_0",
			tr->param_int);
		break;
	case OF_COND_TIMER_AFTER_START:
		hsa_printf(a, "true");
		break;
	case OF_COND_TRIGGER_FIRED:
		hsa_printf(a, "of_trig_%02d", tr->param_int >= 0 && tr->param_int < OPENFORGE_MAX_TRIGGERS ? tr->param_int : 0);
		break;
	case OF_COND_OBJECT_DESTROYED:
		hsa_printf(a, "(<= (object_get_health %s) 0.0)",
			tr->target_name[0] ? tr->target_name : "obj_0");
		break;
	case OF_COND_DEVICE_POS_GE:
		hsa_printf(a, "(>= (device_get_position %s) %.3f)",
			tr->target_name[0] ? tr->target_name : "dev_0",
			tr->param_float);
		break;
	case OF_COND_COMPOUND_AND:
		hsa_printf(a, "(and of_trig_%02d of_trig_%02d)",
			(tr->compound_a >= 0 && tr->compound_a < OPENFORGE_MAX_TRIGGERS) ? tr->compound_a : 0,
			(tr->compound_b >= 0 && tr->compound_b < OPENFORGE_MAX_TRIGGERS) ? tr->compound_b : 0);
		break;
	case OF_COND_COMPOUND_OR:
		hsa_printf(a, "(or of_trig_%02d of_trig_%02d)",
			(tr->compound_a >= 0 && tr->compound_a < OPENFORGE_MAX_TRIGGERS) ? tr->compound_a : 0,
			(tr->compound_b >= 0 && tr->compound_b < OPENFORGE_MAX_TRIGGERS) ? tr->compound_b : 0);
		break;
	default:
		(void)ms;
		hsa_printf(a, "true");
		break;
	}
}

static void emit_action(
	struct hs_str_acc *a,
	struct openforge_mission_state const *ms,
	struct openforge_trigger_action const *act)
{
	char tmp[256];
	int32_t ticks = (int32_t)(act->delay_sec * 30.0f);
	if (ticks > 0)
		hsa_printf(a, "  (sleep %d)\n", (int)ticks);

	switch (act->action_type)
	{
	case OF_ACT_AI_PLACE:
	{
		/* Check if target matches an active encounter/squad that has a generated helper */
		int ei, used_helper = 0;
		for (ei = 0; ei < OPENFORGE_MAX_ENCOUNTERS; ei++)
		{
			struct openforge_ai_encounter_entry const *e = &ms->encounters[ei];
			if (!e->active) continue;
			if (_stricmp(e->name, act->arg1) == 0)
			{
				hsa_printf(a, "  (of_spawn_enc_%02d)\n", ei);
				used_helper = 1;
				break;
			}
		}
		if (!used_helper)
			hsa_printf(a, "  (ai_place \"%s\")\n", act->arg1);
		break;
	}
	case OF_ACT_AI_KILL:
		hsa_printf(a, "  (ai_kill \"%s\")\n", act->arg1);
		break;
	case OF_ACT_AI_ERASE:
		hsa_printf(a, "  (ai_erase \"%s\")\n", act->arg1);
		break;
	case OF_ACT_AI_MIGRATE:
		hsa_printf(a, "  (ai_migrate \"%s\" \"%s\")\n", act->arg1, act->arg2);
		break;
	case OF_ACT_AI_FOLLOW_PLAYERS:
		hsa_printf(a, "  (ai_follow_target_players \"%s\")\n", act->arg1);
		break;
	case OF_ACT_AI_COMMAND_LIST:
		hsa_printf(a, "  (ai_command_list \"%s\" \"%s\")\n", act->arg1, act->arg2);
		break;
	case OF_ACT_PLAY_VOICE_LINE:
		resolve_audio_tag_or_path(act->arg1, 0, tmp, sizeof(tmp));
		if (tmp[0])
		{
			hsa_printf(a, "  (sound_impulse_start ");
			hsa_emit_quoted(a, tmp);
			hsa_printf(a, " none %.3f)\n", act->arg_float > 0.05f ? act->arg_float : 1.0f);
		}
		break;
	case OF_ACT_PLAY_MUSIC:
		resolve_audio_tag_or_path(act->arg1, 1, tmp, sizeof(tmp));
		if (tmp[0])
		{
			hsa_printf(a, "  (sound_looping_start ");
			hsa_emit_quoted(a, tmp);
			hsa_printf(a, " none %.3f)\n", act->arg_float > 0.05f ? act->arg_float : 1.0f);
		}
		break;
	case OF_ACT_STOP_MUSIC:
		resolve_audio_tag_or_path(act->arg1, 1, tmp, sizeof(tmp));
		if (tmp[0])
		{
			hsa_printf(a, "  (sound_looping_stop ");
			hsa_emit_quoted(a, tmp);
			hsa_printf(a, ")\n");
		}
		break;
	case OF_ACT_START_CONVERSATION:
		hsa_printf(a, "  (ai_conversation \"%s\")\n", act->arg1);
		break;
	case OF_ACT_PLAY_CUTSCENE:
		hsa_printf(a, "  (wake of_cut_%d)\n", atoi(act->arg1));
		break;
	case OF_ACT_LAUNCH_DROPSHIP:
	{
		int ri = atoi(act->arg1);
		if (ri >= 0 && ri < OPENFORGE_MAX_DROPSHIP_ROUTES && ms->routes[ri].active)
			hsa_printf(a, "  (wake of_drop_%d)\n", ri);
		break;
	}
	case OF_ACT_CHECKPOINT_SAVE:
		hsa_printf(a, "  (game_save_no_timeout)\n");
		break;
	case OF_ACT_SET_OBJECTIVE:
		hsa_printf(a, "  (hud_set_objective_text ");
		hsa_emit_quoted(a, act->arg1);
		hsa_printf(a, ")\n");
		break;
	case OF_ACT_NAV_POINT_FLAG:
		hsa_printf(a, "  (activate_team_nav_point_flag default player \"%s\" %.2f)\n",
			act->arg1, act->arg_float > 0.0f ? act->arg_float : 0.6f);
		break;
	case OF_ACT_CLEAR_NAV_POINT:
		hsa_printf(a, "  (deactivate_team_nav_point_flag player \"%s\")\n", act->arg1);
		break;
	case OF_ACT_DEVICE_SET_POS:
		hsa_printf(a, "  (device_set_position %s %.3f)\n", act->arg1, act->arg_float);
		break;
	case OF_ACT_OBJECT_CREATE:
		hsa_printf(a, "  (object_create_anew %s)\n", act->arg1);
		break;
	case OF_ACT_OBJECT_DESTROY:
		hsa_printf(a, "  (object_destroy %s)\n", act->arg1);
		break;
	case OF_ACT_TELEPORT_PLAYERS:
		hsa_printf(a, "  (object_teleport (unit (list_get (players) 0)) \"%s\")\n", act->arg1);
		break;
	case OF_ACT_SWITCH_BSP:
		hsa_printf(a, "  (switch_bsp %d)\n", atoi(act->arg1));
		break;
	case OF_ACT_GAME_WON:
		hsa_printf(a, "  (game_won)\n");
		break;
	case OF_ACT_NEXT_LEVEL:
		if (act->arg1[0])
		{
			hsa_printf(a, "  (map_name ");
			hsa_emit_quoted(a, act->arg1);
			hsa_printf(a, ")\n");
		}
		else if (ms->next_level_name[0])
		{
			hsa_printf(a, "  (map_name ");
			hsa_emit_quoted(a, ms->next_level_name);
			hsa_printf(a, ")\n");
		}
		break;
	default:
		break;
	}
}

static void hsa_diff_sq_name(char const *base, int diff_idx, char *dst, size_t cap)
{
	static char const s_dc[4] = { 'e', 'n', 'h', 'l' };
	if (diff_idx < 0 || diff_idx > 3) diff_idx = 1;
	snprintf(dst, cap, "%.29s_%c", (base && base[0]) ? base : "sq", s_dc[diff_idx]);
}

static void emit_squad_spawn_branch(
	struct hs_str_acc *a,
	struct openforge_ai_encounter_entry const *e,
	struct openforge_ai_squad_entry const *sq,
	int diff_idx)
{
	char ai_ref[96];
	char sq_nm[36];
	char const *seat = (diff_idx >= 0 && sq->diff[diff_idx].enabled && sq->diff[diff_idx].vehicle_seat[0])
		? sq->diff[diff_idx].vehicle_seat
		: "driver";
	if (diff_idx >= 0 && sq->diff[diff_idx].enabled)
	{
		if (sq->diff[diff_idx].count <= 0)
		{
			hsa_printf(a, "      (sleep 0)\n");
			return;
		}
		hsa_diff_sq_name(sq->name, diff_idx, sq_nm, sizeof(sq_nm));
		snprintf(ai_ref, sizeof(ai_ref), "%s/%s", e->name, sq_nm);
	}
	else
	{
		snprintf(ai_ref, sizeof(ai_ref), "%s/%s", e->name, sq->name);
	}
	if (sq->vehicle_crewed && sq->crew_vehicle_name[0])
	{
		hsa_printf(a, "      (begin\n");
		hsa_printf(a, "        (ai_place "); hsa_emit_quoted(a, ai_ref); hsa_printf(a, ")\n");
		hsa_printf(a, "        (object_create_anew %s)\n", sq->crew_vehicle_name);
		hsa_printf(a, "        (vehicle_load_magic %s ", sq->crew_vehicle_name);
		hsa_emit_quoted(a, seat);
		hsa_printf(a, " (ai_actors "); hsa_emit_quoted(a, ai_ref); hsa_printf(a, "))\n");
		hsa_printf(a, "      )\n");
	}
	else
	{
		hsa_printf(a, "      (ai_place "); hsa_emit_quoted(a, ai_ref); hsa_printf(a, ")\n");
	}
}

size_t openforge_hs_generate_source(
	struct openforge_mission_state const *ms,
	char *out_src,
	size_t out_cap)
{
	struct hs_str_acc a;
	int i, j, d;
	int has_kill_vols = 0;

	if (!ms || !out_src || out_cap < 256)
		return 0;
	out_src[0] = '\0';
	a.buf = out_src;
	a.len = 0;
	a.cap = out_cap;

	hsa_printf(&a, "; Auto-generated by OpenForge Mission Studio\n");

	/* 1. Trigger state globals */
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
	{
		if (ms->triggers[i].active)
			hsa_printf(&a, "(global boolean of_trig_%02d false)\n", i);
	}

	/* 1b. Reinforcement dormant watchers (declared before encounter spawn helpers) */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &ms->encounters[i];
		if (!e->active) continue;
		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[j];
			int ti, woke_any = 0;
			if (!sq->active || sq->reinforce_threshold <= 0 || sq->reinforce_channel < 0) continue;
			hsa_printf(&a, "(script dormant of_reinf_%02d_%d\n", i, j);
			hsa_printf(&a, "  (sleep 15)\n");
			hsa_printf(&a, "  (sleep_until (<= (ai_living_count ");
			hsa_emit_quoted(&a, e->name);
			hsa_printf(&a, ") %d) 15)\n", sq->reinforce_threshold);
			for (ti = 0; ti < OPENFORGE_MAX_TRIGGERS; ti++)
			{
				struct openforge_trigger_entry const *tr = &ms->triggers[ti];
				if (tr->active && tr->enabled && tr->channel_id == sq->reinforce_channel)
				{
					hsa_printf(&a, "  (wake of_tw_%02d)\n", ti);
					woke_any = 1;
				}
			}
			if (!woke_any)
				hsa_printf(&a, "  (sleep 0)\n");
			hsa_printf(&a, ")\n");
		}
	}

	/* 2. Dropship / Ground Vehicle delivery scripts */
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		struct openforge_dropship_route const *r = &ms->routes[i];
		int32_t unload_ticks;
		char const *def_seat;
		if (!r->active || r->waypoint_count < 2)
			continue;
		unload_ticks = openforge_rec_anim_unload_tick(r);
		def_seat = r->seat_name[0] ? r->seat_name : (r->is_flying ? "passenger" : "driver");
		hsa_printf(&a, "(script dormant of_drop_%d\n", i);
		if (r->vehicle_object_name[0])
			hsa_printf(&a, "  (object_create_anew %s)\n", r->vehicle_object_name);
		if (r->cargo_encounter[0])
		{
			char ai_ref[96];
			if (r->cargo_squad[0])
				snprintf(ai_ref, sizeof(ai_ref), "%s/%s", r->cargo_encounter, r->cargo_squad);
			else
				snprintf(ai_ref, sizeof(ai_ref), "%s", r->cargo_encounter);
			hsa_printf(&a, "  (ai_place \"%s\")\n", ai_ref);
			if (r->vehicle_object_name[0])
			{
				hsa_printf(&a, "  (vehicle_load_magic %s ", r->vehicle_object_name);
				hsa_emit_quoted(&a, def_seat);
				hsa_printf(&a, " (ai_actors \"%s\"))\n", ai_ref);
			}
		}
		if (r->vehicle_object_name[0] && r->name[0])
		{
			hsa_printf(&a, "  (%s %s \"%s\")\n",
				r->delete_at_end ? "recording_play_and_delete" : "recording_play",
				r->vehicle_object_name, r->name);
		}
		if (r->vehicle_object_name[0] && r->cargo_encounter[0])
		{
			if (r->unload_mode == 2)
				unload_ticks += 45;
			if (unload_ticks > 1)
				hsa_printf(&a, "  (sleep %d)\n", (int)unload_ticks);
			if (r->unload_mode == 1)
			{
				hsa_printf(&a, "  (vehicle_unload %s \"P-riderL\")\n", r->vehicle_object_name);
				hsa_printf(&a, "  (sleep 20)\n");
				hsa_printf(&a, "  (vehicle_unload %s \"P-riderR\")\n", r->vehicle_object_name);
				hsa_printf(&a, "  (sleep 15)\n");
			}
			hsa_printf(&a, "  (vehicle_unload %s ", r->vehicle_object_name);
			hsa_emit_quoted(&a, def_seat);
			hsa_printf(&a, ")\n");
		}
		hsa_printf(&a, ")\n");
	}

	/* 2b. Encounter spawner helpers (per-difficulty branches, crewed vehicles, ambient battles, reinforcements) */
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		struct openforge_ai_encounter_entry const *e = &ms->encounters[i];
		int emitted_stmt = 0;
		if (!e->active) continue;

		hsa_printf(&a, "(script static void of_spawn_enc_%02d\n", i);
		for (j = 0; j < OPENFORGE_MAX_SQUADS_PER_ENC; j++)
		{
			struct openforge_ai_squad_entry const *sq = &e->squads[j];
			int any_diff = 0;
			if (!sq->active) continue;
			for (d = 0; d < 4; d++)
				if (sq->diff[d].enabled) any_diff = 1;

			if (!any_diff)
			{
				emit_squad_spawn_branch(&a, e, sq, -1);
			}
			else
			{
				hsa_printf(&a, "  (if (= (game_difficulty_get_real) impossible)\n");
				emit_squad_spawn_branch(&a, e, sq, OF_DIFF_LEGENDARY);
				hsa_printf(&a, "    (if (= (game_difficulty_get_real) hard)\n");
				emit_squad_spawn_branch(&a, e, sq, OF_DIFF_HEROIC);
				hsa_printf(&a, "      (if (= (game_difficulty_get_real) normal)\n");
				emit_squad_spawn_branch(&a, e, sq, OF_DIFF_NORMAL);
				emit_squad_spawn_branch(&a, e, sq, OF_DIFF_EASY);
				hsa_printf(&a, ")))\n");
			}
			emitted_stmt = 1;

			if (sq->ambient_target_enc >= 0 &&
				sq->ambient_target_enc < OPENFORGE_MAX_ENCOUNTERS &&
				sq->ambient_target_enc != i &&
				ms->encounters[sq->ambient_target_enc].active)
			{
				char const *tgt_name = ms->encounters[sq->ambient_target_enc].name;
				if (!sq->ambient_sight_disabled)
				{
					hsa_printf(&a, "  (ai_magically_see_encounter ");
					hsa_emit_quoted(&a, e->name);
					hsa_printf(&a, " ");
					hsa_emit_quoted(&a, tgt_name);
					hsa_printf(&a, ")\n");
				}
				hsa_printf(&a, "  (ai_try_to_fight ");
				hsa_emit_quoted(&a, e->name);
				hsa_printf(&a, " ");
				hsa_emit_quoted(&a, tgt_name);
				hsa_printf(&a, ")\n");
				emitted_stmt = 1;
			}
			if (sq->reinforce_threshold > 0 && sq->reinforce_channel >= 0)
			{
				hsa_printf(&a, "  (wake of_reinf_%02d_%d)\n", i, j);
				emitted_stmt = 1;
			}
		}
		if (!emitted_stmt)
			hsa_printf(&a, "  (sleep 0)\n");
		hsa_printf(&a, ")\n");
	}

	/* 3. Cutscene sequence scripts (collect distinct cutscene_ids across active camera points) */
	{
		int done_cut[32] = { 0 };
		for (i = 0; i < OPENFORGE_MAX_CAM_POINTS; i++)
		{
			int cid = ms->cam_points[i].cutscene_id;
			int ci;
			if (!ms->cam_points[i].active)
				continue;
			if (cid < 0 || cid >= 32 || done_cut[cid])
				continue;
			done_cut[cid] = 1;

			hsa_printf(&a, "(script dormant of_cut_%d\n", cid);
			hsa_printf(&a, "  (cinematic_start)\n");
			hsa_printf(&a, "  (cinematic_show_letterbox true)\n");
			hsa_printf(&a, "  (camera_control true)\n");
			for (ci = 0; ci < OPENFORGE_MAX_CAM_POINTS; ci++)
			{
				struct openforge_cam_point_entry const *cp = &ms->cam_points[ci];
				int32_t total_wait;
				if (!cp->active || cp->cutscene_id != cid)
					continue;
				if (cp->audio_clip_idx >= 0)
				{
					struct openforge_audio_clip const *clip = openforge_audio_get(cp->audio_clip_idx);
					if (clip)
					{
						hsa_printf(&a, "  (sound_impulse_start ");
						hsa_emit_quoted(&a, clip->tag_path);
						hsa_printf(&a, " none %.3f)\n", clip->gain > 0.05f ? clip->gain : 1.0f);
					}
				}
				hsa_printf(&a, "  (camera_set \"%s\" %d)\n",
					cp->name, cp->move_ticks > 0 ? cp->move_ticks : 60);
				total_wait = (cp->move_ticks > 0 ? cp->move_ticks : 60) + (cp->linger_ticks > 0 ? cp->linger_ticks : 0);
				if (total_wait > 0)
					hsa_printf(&a, "  (sleep %d)\n", (int)total_wait);
			}
			hsa_printf(&a, "  (camera_control false)\n");
			hsa_printf(&a, "  (cinematic_show_letterbox false)\n");
			hsa_printf(&a, "  (cinematic_stop)\n");
			hsa_printf(&a, ")\n");
		}
	}

	/* 4. Per-trigger dormant watcher scripts + startup launcher */
	for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
	{
		struct openforge_trigger_entry const *tr = &ms->triggers[i];
		int32_t delay_ticks;
		if (!tr->active || !tr->enabled)
			continue;
		hsa_printf(&a, "(script dormant of_tw_%02d\n", i);
		hsa_printf(&a, "  (sleep_until ");
		emit_trigger_condition(&a, ms, tr);
		hsa_printf(&a, " 5)\n");
		delay_ticks = (int32_t)(tr->delay_sec * 30.0f);
		if (tr->cond_type == OF_COND_TIMER_AFTER_START)
			delay_ticks += (int32_t)(tr->param_float * 30.0f);
		if (delay_ticks > 0)
			hsa_printf(&a, "  (sleep %d)\n", (int)delay_ticks);
		hsa_printf(&a, "  (set of_trig_%02d true)\n", i);
		for (j = 0; j < OPENFORGE_MAX_TRIG_ACTIONS; j++)
		{
			if (tr->actions[j].active)
				emit_action(&a, ms, &tr->actions[j]);
		}
		hsa_printf(&a, ")\n");
	}

	/* 5. Kill Volumes continuous monitor if any volume is flagged as kill volume */
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		if (ms->volumes[i].active && ms->volumes[i].is_kill_volume)
		{
			has_kill_vols = 1;
			break;
		}
	}
	if (has_kill_vols)
	{
		hsa_printf(&a, "(script continuous of_kill_vols\n");
		for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
		{
			if (!ms->volumes[i].active || !ms->volumes[i].is_kill_volume)
				continue;
			hsa_printf(&a, "  (if (volume_test_objects \"%s\" (players)) (unit_kill (unit (list_get (players) 0))))\n",
				ms->volumes[i].name);
		}
		hsa_printf(&a, ")\n");
	}

	/* 6. Main startup script waking active triggers (honoring test_start_channel if set) */
	{
		int any_tr = 0;
		for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
		{
			if (ms->triggers[i].active && ms->triggers[i].enabled)
			{
				any_tr = 1;
				break;
			}
		}
		if (any_tr)
		{
			hsa_printf(&a, "(script startup of_mission_main\n");
			for (i = 0; i < OPENFORGE_MAX_TRIGGERS; i++)
			{
				struct openforge_trigger_entry const *tr = &ms->triggers[i];
				int is_reinf_target = 0;
				int ei, si;
				if (!tr->active || !tr->enabled)
					continue;
				for (ei = 0; ei < OPENFORGE_MAX_ENCOUNTERS && !is_reinf_target; ei++)
				{
					if (!ms->encounters[ei].active) continue;
					for (si = 0; si < OPENFORGE_MAX_SQUADS_PER_ENC; si++)
					{
						struct openforge_ai_squad_entry const *sq = &ms->encounters[ei].squads[si];
						if (sq->active && sq->reinforce_threshold > 0 && sq->reinforce_channel == tr->channel_id)
						{
							is_reinf_target = 1;
							break;
						}
					}
				}
				if (ms->test_start_channel >= 0 && tr->channel_id < ms->test_start_channel)
				{
					/* In Test-From-Channel mode, pre-satisfy earlier channels so chains resume at N */
					hsa_printf(&a, "  (set of_trig_%02d true)\n", i);
				}
				else if (is_reinf_target &&
					tr->cond_type == OF_COND_TIMER_AFTER_START &&
					tr->delay_sec <= 0.0f &&
					tr->param_float <= 0.0f &&
					ms->test_start_channel != tr->channel_id)
				{
					/* Triggered on demand by of_reinf_%02d_%d */
					continue;
				}
				else
				{
					hsa_printf(&a, "  (wake of_tw_%02d)\n", i);
				}
			}
			hsa_printf(&a, ")\n");
		}
	}

	/* 7. Optional custom user .hsc snippet append */
	if (ms->append_custom_hsc && ms->custom_hsc_path[0])
	{
		FILE *cf = fopen(ms->custom_hsc_path, "rb");
		if (cf)
		{
			char chunk[2048];
			size_t nr;
			hsa_printf(&a, "\n; Custom User HSC: %s\n", ms->custom_hsc_path);
			while ((nr = fread(chunk, 1, sizeof(chunk) - 1, cf)) > 0)
			{
				chunk[nr] = '\0';
				hsa_printf(&a, "%s", chunk);
			}
			fclose(cf);
		}
	}

	return a.len;
}

/* ---------- Tokenizer & S-expression AST */

enum hs_tok_kind
{
	TOK_EOF = 0,
	TOK_LPAREN,
	TOK_RPAREN,
	TOK_STRING,
	TOK_ATOM
};

struct hs_token
{
	enum hs_tok_kind kind;
	int line;
	char *text;
};

struct hs_sexpr
{
	int is_list;
	int is_string;
	int line;
	char *atom;
	struct hs_sexpr **children;
	int child_count;
	int child_cap;
};

static struct hs_sexpr *sexpr_new(int is_list, int is_string, int line, char const *atom)
{
	struct hs_sexpr *e = (struct hs_sexpr *)calloc(1, sizeof(*e));
	if (!e) return NULL;
	e->is_list = is_list;
	e->is_string = is_string;
	e->line = line;
	if (atom)
		e->atom = _strdup(atom);
	return e;
}

static void sexpr_free(struct hs_sexpr *e)
{
	int i;
	if (!e) return;
	for (i = 0; i < e->child_count; i++)
		sexpr_free(e->children[i]);
	free(e->children);
	free(e->atom);
	free(e);
}

static int sexpr_add_child(struct hs_sexpr *p, struct hs_sexpr *c)
{
	if (!p || !c) return 0;
	if (p->child_count >= p->child_cap)
	{
		int nc = p->child_cap ? p->child_cap * 2 : 8;
		struct hs_sexpr **na = (struct hs_sexpr **)realloc(p->children, (size_t)nc * sizeof(*na));
		if (!na) return 0;
		p->children = na;
		p->child_cap = nc;
	}
	p->children[p->child_count++] = c;
	return 1;
}

static int tokenize_hsc(char const *src, struct hs_token **out_toks, int *out_cnt, char *err_buf, size_t err_sz)
{
	int cap = 256, cnt = 0;
	struct hs_token *toks = (struct hs_token *)calloc((size_t)cap, sizeof(*toks));
	char const *p = src ? src : "";
	int line = 1;

	*out_toks = NULL;
	*out_cnt = 0;
	if (!toks) return 0;

	while (*p)
	{
		if (cnt + 2 >= cap)
		{
			cap *= 2;
			toks = (struct hs_token *)realloc(toks, (size_t)cap * sizeof(*toks));
			if (!toks) return 0;
		}
		if (*p == ' ' || *p == '\t' || *p == '\r')
		{
			p++;
			continue;
		}
		if (*p == '\n')
		{
			line++;
			p++;
			continue;
		}
		if (*p == ';')
		{
			if (p[1] == '*')
			{
				p += 2;
				while (*p && !(p[0] == '*' && p[1] == ';'))
				{
					if (*p == '\n') line++;
					p++;
				}
				if (p[0] == '*' && p[1] == ';')
					p += 2;
			}
			else
			{
				while (*p && *p != '\n') p++;
			}
			continue;
		}
		if (*p == '(' || *p == ')')
		{
			toks[cnt].kind = (*p == '(') ? TOK_LPAREN : TOK_RPAREN;
			toks[cnt].line = line;
			toks[cnt].text = NULL;
			cnt++;
			p++;
			continue;
		}
		if (*p == '"')
		{
			char const *start = ++p;
			size_t len;
			while (*p && *p != '"' && *p != '\n') p++;
			len = (size_t)(p - start);
			toks[cnt].kind = TOK_STRING;
			toks[cnt].line = line;
			toks[cnt].text = (char *)malloc(len + 1);
			if (!toks[cnt].text) return 0;
			memcpy(toks[cnt].text, start, len);
			toks[cnt].text[len] = '\0';
			cnt++;
			if (*p == '"') p++;
			else
			{
				if (err_buf) snprintf(err_buf, err_sz, "line %d: unterminated string", line);
				for (int k = 0; k < cnt; k++) free(toks[k].text);
				free(toks);
				return 0;
			}
			continue;
		}
		{
			char const *start = p;
			size_t len;
			while (*p && !isspace((unsigned char)*p) && *p != '(' && *p != ')' && *p != ';') p++;
			len = (size_t)(p - start);
			toks[cnt].kind = TOK_ATOM;
			toks[cnt].line = line;
			toks[cnt].text = (char *)malloc(len + 1);
			if (!toks[cnt].text) return 0;
			memcpy(toks[cnt].text, start, len);
			toks[cnt].text[len] = '\0';
			cnt++;
		}
	}

	toks[cnt].kind = TOK_EOF;
	toks[cnt].line = line;
	toks[cnt].text = NULL;
	*out_toks = toks;
	*out_cnt = cnt;
	return 1;
}

static struct hs_sexpr *parse_form(struct hs_token const *toks, int cnt, int *pos, char *err_buf, size_t err_sz)
{
	if (*pos >= cnt || toks[*pos].kind == TOK_EOF)
		return NULL;
	if (toks[*pos].kind == TOK_RPAREN)
	{
		if (err_buf) snprintf(err_buf, err_sz, "line %d: unexpected ')'", toks[*pos].line);
		return NULL;
	}
	if (toks[*pos].kind == TOK_STRING)
	{
		struct hs_sexpr *e = sexpr_new(0, 1, toks[*pos].line, toks[*pos].text);
		(*pos)++;
		return e;
	}
	if (toks[*pos].kind == TOK_ATOM)
	{
		struct hs_sexpr *e = sexpr_new(0, 0, toks[*pos].line, toks[*pos].text);
		(*pos)++;
		return e;
	}
	if (toks[*pos].kind == TOK_LPAREN)
	{
		int open_line = toks[*pos].line;
		struct hs_sexpr *list = sexpr_new(1, 0, open_line, NULL);
		(*pos)++;
		while (*pos < cnt && toks[*pos].kind != TOK_RPAREN && toks[*pos].kind != TOK_EOF)
		{
			struct hs_sexpr *ch = parse_form(toks, cnt, pos, err_buf, err_sz);
			if (!ch)
			{
				sexpr_free(list);
				return NULL;
			}
			sexpr_add_child(list, ch);
		}
		if (*pos >= cnt || toks[*pos].kind != TOK_RPAREN)
		{
			if (err_buf) snprintf(err_buf, err_sz, "line %d: missing closing ')'", open_line);
			sexpr_free(list);
			return NULL;
		}
		(*pos)++;
		return list;
	}
	return NULL;
}

static int parse_all_forms(char const *src, struct hs_sexpr ***out_forms, int *out_count, char *err_buf, size_t err_sz)
{
	struct hs_token *toks = NULL;
	int tok_cnt = 0, pos = 0;
	int cap = 32, fcnt = 0;
	struct hs_sexpr **forms;

	*out_forms = NULL;
	*out_count = 0;
	if (!tokenize_hsc(src, &toks, &tok_cnt, err_buf, err_sz))
		return 0;
	forms = (struct hs_sexpr **)calloc((size_t)cap, sizeof(*forms));
	if (!forms)
	{
		for (int i = 0; i < tok_cnt; i++) free(toks[i].text);
		free(toks);
		return 0;
	}
	while (pos < tok_cnt && toks[pos].kind != TOK_EOF)
	{
		struct hs_sexpr *f = parse_form(toks, tok_cnt, &pos, err_buf, err_sz);
		if (!f)
		{
			int k;
			for (k = 0; k < fcnt; k++) sexpr_free(forms[k]);
			free(forms);
			for (k = 0; k < tok_cnt; k++) free(toks[k].text);
			free(toks);
			return 0;
		}
		if (fcnt >= cap)
		{
			cap *= 2;
			forms = (struct hs_sexpr **)realloc(forms, (size_t)cap * sizeof(*forms));
		}
		forms[fcnt++] = f;
	}
	{
		int k;
		for (k = 0; k < tok_cnt; k++) free(toks[k].text);
	}
	free(toks);
	*out_forms = forms;
	*out_count = fcnt;
	return 1;
}

static void count_ast_stats(struct hs_sexpr const *e, int32_t *nodes, int *err_denied, char *err_buf, size_t err_sz)
{
	int i;
	if (!e || *err_denied) return;
	if (e->is_list)
	{
		*nodes += 2; /* call node + function name node */
		for (i = 0; i < e->child_count; i++)
		{
			if (i == 0 && !e->children[0]->is_list && e->children[0]->atom)
			{
				if (is_denied_name(e->children[0]->atom, s_denied_funcs))
				{
					*err_denied = 1;
					if (err_buf)
						snprintf(err_buf, err_sz, "line %d: '%s' is denied in vanilla OpenCE maps",
							e->line, e->children[0]->atom);
					return;
				}
				continue;
			}
			count_ast_stats(e->children[i], nodes, err_denied, err_buf, err_sz);
		}
	}
	else
	{
		*nodes += 1;
		if (e->atom && !e->is_string && is_denied_name(e->atom, s_denied_globals))
		{
			*err_denied = 1;
			if (err_buf)
				snprintf(err_buf, err_sz, "line %d: global '%s' is denied in vanilla OpenCE maps",
					e->line, e->atom);
		}
	}
}

int openforge_hs_validate_source_safety(
	char const *hsc_src,
	int32_t *out_est_nodes,
	int32_t *out_est_scripts,
	int32_t *out_est_globals,
	char *err_buf,
	size_t err_sz)
{
	struct hs_sexpr **forms = NULL;
	int fcnt = 0, i;
	int32_t est_nodes = 0, est_scripts = 0, est_globals = 0;
	int denied = 0;

	s_hs_last_error[0] = '\0';
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!parse_all_forms(hsc_src, &forms, &fcnt, s_hs_last_error, sizeof(s_hs_last_error)))
	{
		if (err_buf) snprintf(err_buf, err_sz, "%s", s_hs_last_error);
		return 0;
	}

	for (i = 0; i < fcnt && !denied; i++)
	{
		struct hs_sexpr const *f = forms[i];
		if (!f->is_list || f->child_count < 2 || !f->children[0]->atom)
			continue;
		if (_stricmp(f->children[0]->atom, "global") == 0)
			est_globals++;
		else if (_stricmp(f->children[0]->atom, "script") == 0)
			est_scripts++;
		count_ast_stats(f, &est_nodes, &denied, s_hs_last_error, sizeof(s_hs_last_error));
	}

	for (i = 0; i < fcnt; i++) sexpr_free(forms[i]);
	free(forms);

	s_hs_est_nodes = est_nodes;
	if (out_est_nodes) *out_est_nodes = est_nodes;
	if (out_est_scripts) *out_est_scripts = est_scripts;
	if (out_est_globals) *out_est_globals = est_globals;

	if (denied)
	{
		if (err_buf) snprintf(err_buf, err_sz, "%s", s_hs_last_error);
		return 0;
	}
	if (est_nodes > HS_MAX_NODES - 16)
	{
		snprintf(s_hs_last_error, sizeof(s_hs_last_error), "HaloScript node count %ld exceeds %d", (long)est_nodes, HS_MAX_NODES);
		if (err_buf) snprintf(err_buf, err_sz, "%s", s_hs_last_error);
		return 0;
	}
	if (est_scripts > HS_MAX_SCRIPTS)
	{
		snprintf(s_hs_last_error, sizeof(s_hs_last_error), "HaloScript count %ld exceeds %d", (long)est_scripts, HS_MAX_SCRIPTS);
		if (err_buf) snprintf(err_buf, err_sz, "%s", s_hs_last_error);
		return 0;
	}
	if (est_globals > HS_MAX_GLOBALS)
	{
		snprintf(s_hs_last_error, sizeof(s_hs_last_error), "HaloScript globals %ld exceeds %d", (long)est_globals, HS_MAX_GLOBALS);
		if (err_buf) snprintf(err_buf, err_sz, "%s", s_hs_last_error);
		return 0;
	}
	return 1;
}

/* ---------- Self-Contained Bytecode Compiler into CE v609 Buffer */

struct hs_comp_ctx
{
	struct forge_byte_buf *out;
	uint32_t tag_data_offset;
	uint32_t scnr_off;
	uint32_t scnr_foff;

	struct hs_syntax_node *nodes;
	int32_t node_count;
	uint16_t next_salt;

	struct hs_script *scripts;
	int32_t script_count;

	struct hs_global *globals;
	int32_t global_count;

	struct hs_reference *refs;
	int32_t ref_count;

	char *strings;
	uint32_t string_len;
	uint32_t string_cap;

	char err[512];
};

static uint32_t hc_intern_str(struct hs_comp_ctx *c, char const *s)
{
	uint32_t off = 0;
	size_t slen = strlen(s ? s : "");
	if (!s) s = "";
	/* Linear dedup search across NUL-terminated string table */
	while (off < c->string_len)
	{
		char const *existing = c->strings + off;
		size_t elen = strlen(existing);
		if (elen == slen && strcmp(existing, s) == 0)
			return off;
		off += (uint32_t)elen + 1u;
	}
	if (c->string_len + (uint32_t)slen + 2u + HS_STR_CONSOLE > c->string_cap)
	{
		uint32_t nc = c->string_cap ? c->string_cap * 2u : 16384u;
		char *ns;
		while (nc < c->string_len + (uint32_t)slen + 2u + HS_STR_CONSOLE) nc *= 2u;
		ns = (char *)realloc(c->strings, nc);
		if (!ns) return 0u;
		c->strings = ns;
		c->string_cap = nc;
	}
	off = c->string_len;
	memcpy(c->strings + off, s, slen + 1u);
	c->string_len += (uint32_t)slen + 1u;
	return off;
}

static int32_t hc_alloc_node(struct hs_comp_ctx *c, struct hs_syntax_node **out_node)
{
	int32_t idx;
	struct hs_syntax_node *n;
	if (c->node_count >= HS_MAX_NODES)
	{
		snprintf(c->err, sizeof(c->err), "exceeded %d HaloScript syntax nodes", HS_MAX_NODES);
		return NONE;
	}
	idx = c->node_count++;
	n = &c->nodes[idx];
	memset(n, 0, sizeof(*n));
	n->datum_header = (short)(c->next_salt++);
	if (c->next_salt == 0 || c->next_salt == (uint16_t)0xFFFFu)
		c->next_salt = 0xB000u;
	n->next_node_index = NONE;
	n->flags = (short)HS_FLAG_PERMANENT;
	if (out_node) *out_node = n;
	return ((int32_t)(uint16_t)n->datum_header << 16) | (idx & 0xFFFF);
}

static struct hs_syntax_node *hc_node_ptr(struct hs_comp_ctx *c, int32_t datum)
{
	int32_t abs_idx = datum & 0xFFFF;
	if (datum == NONE || abs_idx < 0 || abs_idx >= c->node_count)
		return NULL;
	return &c->nodes[abs_idx];
}

static int32_t hc_find_scenario_block_name(
	struct hs_comp_ctx const *c,
	uint32_t blk_off,
	uint32_t elem_sz,
	uint32_t name_off,
	char const *target)
{
	int32_t cnt = hs_rs32(c->out->data + c->scnr_foff + blk_off + 0u);
	uint32_t addr = hs_r32(c->out->data + c->scnr_foff + blk_off + 4u);
	uint32_t arr_foff;
	int32_t i;
	if (cnt <= 0 || addr < OF_CE_TAG_BASE)
		return -1;
	arr_foff = c->tag_data_offset + (addr - OF_CE_TAG_BASE);
	if (arr_foff + (uint32_t)cnt * elem_sz > c->out->size)
		return -1;
	for (i = 0; i < cnt; i++)
	{
		char const *nm = (char const *)(c->out->data + arr_foff + (uint32_t)i * elem_sz + name_off);
		if (_stricmp(nm, target) == 0)
			return i;
	}
	return -1;
}

static int32_t hc_find_ai_ref(struct hs_comp_ctx const *c, char const *ai_str)
{
	char enc_buf[64];
	char const *slash = strchr(ai_str, '/');
	int32_t enc_cnt = hs_rs32(c->out->data + c->scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 0u);
	uint32_t enc_addr = hs_r32(c->out->data + c->scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 4u);
	uint32_t enc_arr;
	int32_t ei;

	if (!ai_str || !ai_str[0] || _stricmp(ai_str, "none") == 0)
		return NONE;
	if (enc_cnt <= 0 || enc_addr < OF_CE_TAG_BASE)
		return NONE;
	enc_arr = c->tag_data_offset + (enc_addr - OF_CE_TAG_BASE);

	if (slash)
	{
		size_t elen = (size_t)(slash - ai_str);
		if (elen >= sizeof(enc_buf)) elen = sizeof(enc_buf) - 1;
		memcpy(enc_buf, ai_str, elen);
		enc_buf[elen] = '\0';
	}
	else
	{
		snprintf(enc_buf, sizeof(enc_buf), "%s", ai_str);
	}

	for (ei = 0; ei < enc_cnt; ei++)
	{
		uint32_t efo = enc_arr + (uint32_t)ei * 0xB0u;
		char const *enm = (char const *)(c->out->data + efo);
		if (_stricmp(enm, enc_buf) != 0)
			continue;
		if (!slash)
			return (int32_t)((0u << 30) | ((uint32_t)ei & 0xFFFFu));
		/* Search squads (reference type 2) then platoons (reference type 1) */
		{
			char const *sq_target = slash + 1;
			int32_t sq_cnt = hs_rs32(c->out->data + efo + 0x80u);
			uint32_t sq_addr = hs_r32(c->out->data + efo + 0x84u);
			if (sq_cnt > 0 && sq_addr >= OF_CE_TAG_BASE)
			{
				uint32_t sq_arr = c->tag_data_offset + (sq_addr - OF_CE_TAG_BASE);
				int32_t si;
				for (si = 0; si < sq_cnt; si++)
				{
					char const *snm = (char const *)(c->out->data + sq_arr + (uint32_t)si * 0xE8u);
					if (_stricmp(snm, sq_target) == 0)
						return (int32_t)((2u << 30) | (((uint32_t)si & 0xFFu) << 16) | ((uint32_t)ei & 0xFFFFu));
				}
			}
			{
				int32_t pl_cnt = hs_rs32(c->out->data + efo + 0x8Cu);
				uint32_t pl_addr = hs_r32(c->out->data + efo + 0x90u);
				if (pl_cnt > 0 && pl_addr >= OF_CE_TAG_BASE)
				{
					uint32_t pl_arr = c->tag_data_offset + (pl_addr - OF_CE_TAG_BASE);
					int32_t pi;
					for (pi = 0; pi < pl_cnt; pi++)
					{
						char const *pnm = (char const *)(c->out->data + pl_arr + (uint32_t)pi * 0xACu);
						if (_stricmp(pnm, sq_target) == 0)
							return (int32_t)((1u << 30) | (((uint32_t)pi & 0xFFu) << 16) | ((uint32_t)ei & 0xFFFFu));
					}
				}
			}
		}
	}
	return NONE;
}

static int32_t hc_resolve_tag_ref(struct hs_comp_ctx *c, short hs_type, char const *path)
{
	uint32_t group = hs_tag_reference_type_group_tags[hs_type - _hs_type_sound];
	int32_t t_idx;
	uint32_t inst_off, handle, naddr;
	int32_t r;

	if (!path || !path[0] || _stricmp(path, "none") == 0)
		return NONE;
	t_idx = openforge_cb_out_find_tag(c->out, c->tag_data_offset, group, path);
	if (t_idx < 0)
		return NONE;
	inst_off = c->tag_data_offset + 0x28u + (uint32_t)t_idx * 32u;
	handle = hs_r32(c->out->data + inst_off + 0x0Cu);
	naddr = hs_r32(c->out->data + inst_off + 0x10u);

	for (r = 0; r < c->ref_count; r++)
	{
		if ((uint32_t)c->refs[r].reference.index == handle)
			return (int32_t)handle;
	}
	if (c->ref_count < HS_MAX_REFS)
	{
		struct hs_reference *hr = &c->refs[c->ref_count++];
		memset(hr, 0, sizeof(*hr));
		hr->reference.group_tag = group;
		hr->reference.name = (char *)(uintptr_t)naddr;
		hr->reference.name_length = (long)strlen(path);
		hr->reference.index = (long)handle;
	}
	return (int32_t)handle;
}

static int16_t hc_find_type_by_name(char const *name)
{
	int t;
	for (t = _hs_type_void; t < NUMBER_OF_HS_TYPES; t++)
	{
		if (hs_type_names[t] && _stricmp(hs_type_names[t], name) == 0)
			return (int16_t)t;
	}
	return NONE;
}

static int16_t hc_find_script_type_by_name(char const *name)
{
	int t;
	for (t = 0; t < NUMBER_OF_HS_SCRIPT_TYPES; t++)
	{
		if (hs_script_type_names[t] && _stricmp(hs_script_type_names[t], name) == 0)
			return (int16_t)t;
	}
	return NONE;
}

static int16_t hc_find_scen_global(struct hs_comp_ctx const *c, char const *name)
{
	int32_t i;
	for (i = 0; i < c->global_count; i++)
	{
		if (_stricmp(c->globals[i].name, name) == 0)
			return (int16_t)i;
	}
	return NONE;
}

static int16_t hc_find_scen_script(struct hs_comp_ctx const *c, char const *name)
{
	int32_t i;
	for (i = 0; i < c->script_count; i++)
	{
		if (_stricmp(c->scripts[i].name, name) == 0)
			return (int16_t)i;
	}
	return NONE;
}

static int32_t hc_compile_expr(struct hs_comp_ctx *c, struct hs_sexpr const *e, short expected_type);

static int32_t hc_compile_atom(struct hs_comp_ctx *c, struct hs_sexpr const *e, short expected_type)
{
	char const *s = e->atom ? e->atom : "";
	struct hs_syntax_node *n = NULL;
	int32_t datum;
	short sg, eg;

	/* 1. Check variables FIRST if not a quoted string */
	if (!e->is_string)
	{
		sg = hc_find_scen_global(c, s);
		if (sg >= 0)
		{
			short vtype = c->globals[sg].type;
			datum = hc_alloc_node(c, &n);
			if (datum == NONE) return NONE;
			n->short_value = sg;
			n->type = (expected_type >= _hs_type_void && hs_can_cast(vtype, expected_type)) ? expected_type : vtype;
			n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_GLOBAL | HS_FLAG_PERMANENT);
			n->string_offset = (long)hc_intern_str(c, c->globals[sg].name);
			return datum;
		}
		eg = hs_find_global_by_name(s);
		if (eg != NONE && (eg & (short)0x8000))
		{
			struct hs_external_global_definition *ext = hs_global_external_get(eg & 0x7FFF);
			short vtype = ext ? ext->type : expected_type;
			if (is_denied_name(s, s_denied_globals))
			{
				snprintf(c->err, sizeof(c->err), "line %d: global '%s' is denied", e->line, s);
				return NONE;
			}
			datum = hc_alloc_node(c, &n);
			if (datum == NONE) return NONE;
			n->short_value = eg;
			n->type = (expected_type >= _hs_type_void && hs_can_cast(vtype, expected_type)) ? expected_type : vtype;
			n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_GLOBAL | HS_FLAG_PERMANENT);
			n->string_offset = (long)hc_intern_str(c, s);
			return datum;
		}
	}

	/* 2. Infer type if expected_type is unparsed/unspecified (e.g. inside set / comparison) */
	if (expected_type <= _hs_type_void)
	{
		if (e->is_string) expected_type = _hs_type_string;
		else if (_stricmp(s, "true") == 0 || _stricmp(s, "false") == 0 || _stricmp(s, "on") == 0 || _stricmp(s, "off") == 0)
			expected_type = _hs_type_boolean;
		else if (strchr(s, '.') != NULL)
			expected_type = _hs_type_real;
		else
			expected_type = _hs_type_short_integer;
	}

	datum = hc_alloc_node(c, &n);
	if (datum == NONE) return NONE;
	n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_PERMANENT);
	n->constant_type = expected_type;
	n->type = expected_type;
	n->string_offset = (long)hc_intern_str(c, s);

	switch (expected_type)
	{
	case _hs_type_boolean:
		n->boolean_value = (_stricmp(s, "true") == 0 || _stricmp(s, "on") == 0 || strcmp(s, "1") == 0) ? TRUE : FALSE;
		break;
	case _hs_type_real:
		n->real_value = (float)atof(s);
		break;
	case _hs_type_short_integer:
		n->short_value = (short)atoi(s);
		break;
	case _hs_type_long_integer:
		n->data = atol(s);
		break;
	case _hs_type_string:
		/* data stores sentinel string_offset marker patched to CE_VA later */
		n->constant_type = _hs_type_string;
		n->data = (long)hc_intern_str(c, s);
		n->string_offset = n->data;
		break;
	case _hs_type_script:
		n->short_value = hc_find_scen_script(c, s);
		break;
	case _hs_type_trigger_volume:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, trigger_volumes), 0x60u, 0x04u, s);
		break;
	case _hs_type_cutscene_flag:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, cutscene_flags), 0x5Cu, 0x04u, s);
		break;
	case _hs_type_cutscene_camera_point:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, cutscene_camera_points), 0x68u, 0x04u, s);
		break;
	case _hs_type_cutscene_title:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, cutscene_chapter_titles), 0x60u, 0x04u, s);
		break;
	case _hs_type_cutscene_recording:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, recorded_animations), 0x40u, 0x00u, s);
		break;
	case _hs_type_device_group:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, device_groups), 0x34u, 0x00u, s);
		break;
	case _hs_type_ai:
		n->data = hc_find_ai_ref(c, s);
		break;
	case _hs_type_ai_command_list:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, ai_command_lists), 0x60u, 0x00u, s);
		break;
	case _hs_type_conversation:
		n->short_value = (short)hc_find_scenario_block_name(
			c, (uint32_t)offsetof(struct scenario, ai_conversations), 0x74u, 0x00u, s);
		break;
	default:
		if (HS_TYPE_IS_ENUM(expected_type))
		{
			struct hs_enum_definition const *ed = &hs_enum_table[expected_type - _hs_type_enum_game_difficulty];
			int ei;
			n->short_value = 0;
			for (ei = 0; ei < ed->count; ei++)
			{
				if (ed->values[ei] && _stricmp(ed->values[ei], s) == 0)
				{
					n->short_value = (short)ei;
					break;
				}
			}
		}
		else if (HS_TYPE_IS_OBJECT(expected_type))
		{
			if (_stricmp(s, "none") == 0)
			{
				n->data = NONE;
				n->constant_type = expected_type;
			}
			else
			{
				n->constant_type = (short)(expected_type + NUMBER_OF_HS_OBJECT_TYPES);
				n->short_value = (short)hc_find_scenario_block_name(
					c, (uint32_t)offsetof(struct scenario, object_names), 0x24u, 0x00u, s);
			}
		}
		else if (HS_TYPE_IS_OBJECT_NAME(expected_type))
		{
			n->constant_type = expected_type;
			n->short_value = (short)hc_find_scenario_block_name(
				c, (uint32_t)offsetof(struct scenario, object_names), 0x24u, 0x00u, s);
		}
		else if (HS_TYPE_IS_TAG_REFERENCE(expected_type))
		{
			n->data = hc_resolve_tag_ref(c, expected_type, s);
		}
		break;
	}
	return datum;
}

static int32_t hc_compile_call_begin(struct hs_comp_ctx *c, struct hs_sexpr const *const *stmts, int count, short return_type, int line)
{
	struct hs_syntax_node *call_n = NULL, *name_n = NULL;
	int32_t call_d = hc_alloc_node(c, &call_n);
	int32_t name_d = hc_alloc_node(c, &name_n);
	int32_t prev_d = name_d;
	short call_type;
	int i;

	(void)line;
	if (call_d == NONE || name_d == NONE) return NONE;
	call_type = (return_type >= _hs_type_void) ? return_type : _hs_type_void;
	call_n->function_index = _hs_function_begin;
	call_n->type = call_type;
	call_n->flags = (short)HS_FLAG_PERMANENT;
	call_n->data = name_d;

	name_n->type = _hs_function_name;
	name_n->function_index = _hs_function_begin;
	name_n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_PERMANENT);
	name_n->string_offset = (long)hc_intern_str(c, "begin");

	for (i = 0; i < count; i++)
	{
		short stmt_type = (i == count - 1) ? call_type : _hs_type_void;
		int32_t ad = hc_compile_expr(c, stmts[i], stmt_type);
		struct hs_syntax_node *pn = hc_node_ptr(c, prev_d);
		if (ad == NONE) return NONE;
		if (pn) pn->next_node_index = ad;
		prev_d = ad;
	}
	return call_d;
}

static int32_t hc_compile_expr(struct hs_comp_ctx *c, struct hs_sexpr const *e, short expected_type)
{
	if (!e) return NONE;
	if (!e->is_list)
		return hc_compile_atom(c, e, expected_type);

	if (e->child_count <= 0 || e->children[0]->is_list || !e->children[0]->atom)
	{
		snprintf(c->err, sizeof(c->err), "line %d: malformed call form", e->line);
		return NONE;
	}

	{
		char const *fn = e->children[0]->atom;
		short fn_idx;
		int is_script = 0;
		struct hs_function_definition *fdef = NULL;
		struct hs_syntax_node *call_n = NULL, *name_n = NULL;
		int32_t call_d, name_d, prev_d;
		short fn_ret;
		short first_arg_type = _hs_unparsed;
		int i;

		if (is_denied_name(fn, s_denied_funcs))
		{
			snprintf(c->err, sizeof(c->err), "line %d: function '%s' is denied", e->line, fn);
			return NONE;
		}

		fn_idx = hs_find_function_by_name(fn);
		if (fn_idx != NONE)
		{
			fdef = hs_function_get(fn_idx);
		}
		else
		{
			fn_idx = hc_find_scen_script(c, fn);
			if (fn_idx == NONE)
			{
				snprintf(c->err, sizeof(c->err), "line %d: unknown HaloScript function/script '%s'", e->line, fn);
				return NONE;
			}
			is_script = 1;
		}

		call_d = hc_alloc_node(c, &call_n);
		name_d = hc_alloc_node(c, &name_n);
		if (call_d == NONE || name_d == NONE) return NONE;

		fn_ret = is_script ? c->scripts[fn_idx].return_type : (fdef ? fdef->return_type : _hs_type_void);
		call_n->function_index = fn_idx;
		if (fn_ret == _hs_passthrough || fn_ret == _hs_unparsed)
			call_n->type = (expected_type >= _hs_type_void) ? expected_type : _hs_unparsed;
		else if (expected_type >= _hs_type_void && hs_can_cast(fn_ret, expected_type))
			call_n->type = expected_type;
		else
			call_n->type = fn_ret;
		call_n->flags = (short)(HS_FLAG_PERMANENT | (is_script ? HS_FLAG_SCRIPT : 0));
		call_n->data = name_d;

		name_n->type = _hs_function_name;
		name_n->function_index = fn_idx;
		name_n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_PERMANENT);
		name_n->string_offset = (long)hc_intern_str(c, fn);

		prev_d = name_d;
		for (i = 1; i < e->child_count; i++)
		{
			short arg_type = _hs_unparsed;
			call_n = hc_node_ptr(c, call_d);
			if (!is_script && fdef)
			{
				if (fn_idx == _hs_function_if)
					arg_type = (i == 1) ? _hs_type_boolean : ((call_n && call_n->type >= _hs_type_void) ? call_n->type : _hs_unparsed);
				else if (fn_idx == _hs_function_set)
					arg_type = (i == 1) ? _hs_unparsed : first_arg_type;
				else if (fn_idx == _hs_function_and || fn_idx == _hs_function_or)
					arg_type = _hs_type_boolean;
				else if (fn_idx == _hs_function_sleep)
					arg_type = (i == 1) ? _hs_type_short_integer : _hs_type_script;
				else if (fn_idx == _hs_function_sleep_until)
					arg_type = (i == 1) ? _hs_type_boolean : _hs_type_short_integer;
				else if (fn_idx == _hs_function_wake)
					arg_type = _hs_type_script;
				else if (fn_idx == _hs_function_begin)
					arg_type = (i == e->child_count - 1) ? ((call_n && call_n->type >= _hs_type_void) ? call_n->type : _hs_unparsed) : _hs_type_void;
				else if (fn_idx == _hs_function_begin_random)
					arg_type = (call_n && call_n->type >= _hs_type_void) ? call_n->type : _hs_unparsed;
				else if (fn_idx >= _hs_function_equal && fn_idx <= _hs_function_lte)
					arg_type = (i == 1) ? _hs_unparsed : first_arg_type;
				else if (fn_idx >= _hs_function_plus && fn_idx <= _hs_function_max)
					arg_type = _hs_type_real;
				else if ((i - 1) < fdef->parameter_count)
					arg_type = fdef->parameter_types[i - 1];
			}

			{
				int32_t ad = hc_compile_expr(c, e->children[i], arg_type);
				struct hs_syntax_node *pn;
				struct hs_syntax_node *an;
				if (ad == NONE) return NONE;
				pn = hc_node_ptr(c, prev_d);
				if (pn) pn->next_node_index = ad;
				prev_d = ad;

				an = hc_node_ptr(c, ad);
				call_n = hc_node_ptr(c, call_d);
				if (!is_script && fn_idx == _hs_function_set && i == 1)
				{
					first_arg_type = (an && an->type >= _hs_type_void) ? an->type : _hs_type_boolean;
					if (call_n && call_n->type < _hs_type_void)
						call_n->type = first_arg_type;
				}
				else if (!is_script && fn_idx >= _hs_function_equal && fn_idx <= _hs_function_lte && i == 1)
				{
					if (an && an->type >= _hs_type_void)
						first_arg_type = an->type;
				}
				else if (!is_script && fn_idx == _hs_function_if && i == 2 && call_n && call_n->type < _hs_type_void)
				{
					call_n->type = (an && an->type >= _hs_type_void) ? an->type : _hs_type_void;
				}
				else if (!is_script &&
					((fn_idx == _hs_function_begin && i == e->child_count - 1) ||
					 (fn_idx == _hs_function_begin_random && i == 1)) &&
					call_n && call_n->type < _hs_type_void)
				{
					call_n->type = (an && an->type >= _hs_type_void) ? an->type : _hs_type_void;
				}
			}
		}
		call_n = hc_node_ptr(c, call_d);
		if (call_n && call_n->type < _hs_type_void)
			call_n->type = _hs_type_void;
		return call_d;
	}
}

int openforge_hs_compile_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct openforge_mission_state const *ms,
	char const *hsc_source,
	char *err_buf,
	size_t err_sz)
{
	struct hs_sexpr **forms = NULL;
	int fcnt = 0, i;
	struct hs_comp_ctx c;
	uint32_t syn_size = (uint32_t)(sizeof(struct data_array) + HS_MAX_NODES * sizeof(struct hs_syntax_node));
	uint32_t syn_foff, str_foff;
	uint32_t scr_arr_foff = 0, glb_arr_foff = 0, ref_arr_foff = 0;
	int32_t preserved_scr_cnt = 0;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!out || !out->data || !hsc_source)
		return 0;
	if (!openforge_hs_validate_source_safety(hsc_source, NULL, NULL, NULL, err_buf, err_sz))
		return 0;

	memset(&c, 0, sizeof(c));
	c.out = out;
	c.tag_data_offset = tag_data_offset;
	c.scnr_off = scnr_off;
	c.scnr_foff = tag_data_offset + scnr_off;
	c.next_salt = 0xBABA;

	c.nodes = (struct hs_syntax_node *)calloc(HS_MAX_NODES, sizeof(struct hs_syntax_node));
	c.scripts = (struct hs_script *)calloc(HS_MAX_SCRIPTS, sizeof(struct hs_script));
	c.globals = (struct hs_global *)calloc(HS_MAX_GLOBALS, sizeof(struct hs_global));
	c.refs = (struct hs_reference *)calloc(HS_MAX_REFS, sizeof(struct hs_reference));
	c.string_cap = 32768u;
	c.strings = (char *)calloc(1, c.string_cap);
	if (!c.nodes || !c.scripts || !c.globals || !c.refs || !c.strings)
	{
		free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
		return 0;
	}
	/* Reserve empty string at offset 0 */
	hc_intern_str(&c, "");

	/* If REMIX mode, preserve existing compiled scripts / globals / refs / strings / nodes first */
	if (ms && ms->script_mode == 1)
	{
		uint32_t ex_syn_sz = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x00u);
		uint32_t ex_syn_addr = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu);
		uint32_t ex_str_sz = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_string_constants) + 0x00u);
		uint32_t ex_str_addr = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_string_constants) + 0x0Cu);
		int32_t ex_scr_cnt = hs_rs32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 0x00u);
		uint32_t ex_scr_addr = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 4u);
		int32_t ex_glb_cnt = hs_rs32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_globals) + 0x00u);
		uint32_t ex_glb_addr = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_globals) + 4u);
		int32_t ex_ref_cnt = hs_rs32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_references) + 0x00u);
		uint32_t ex_ref_addr = hs_r32(out->data + c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_references) + 4u);

		if (ex_str_sz > HS_STR_CONSOLE && ex_str_addr >= OF_CE_TAG_BASE)
		{
			uint32_t sfo = tag_data_offset + (ex_str_addr - OF_CE_TAG_BASE);
			uint32_t copy_len = ex_str_sz - HS_STR_CONSOLE;
			if (sfo + copy_len <= out->size)
			{
				if (copy_len + HS_STR_CONSOLE + 4096u > c.string_cap)
				{
					c.string_cap = copy_len + HS_STR_CONSOLE + 8192u;
					c.strings = (char *)realloc(c.strings, c.string_cap);
				}
				memcpy(c.strings, out->data + sfo, copy_len);
				c.string_len = copy_len;
				c.strings[c.string_len - 1u] = '\0';
			}
		}
		if (ex_syn_sz == syn_size && ex_syn_addr >= OF_CE_TAG_BASE)
		{
			uint32_t da_foff = tag_data_offset + (ex_syn_addr - OF_CE_TAG_BASE);
			if (da_foff + syn_size <= out->size)
			{
				struct data_array const *old_da = (struct data_array const *)(out->data + da_foff);
				int32_t old_cnt = old_da->first_free_absolute_index;
				if (old_cnt > 0 && old_cnt <= HS_MAX_NODES)
				{
					memcpy(c.nodes, out->data + da_foff + sizeof(struct data_array),
						(size_t)old_cnt * sizeof(struct hs_syntax_node));
					c.node_count = old_cnt;
					if (old_da->next_identifier != 0 && (uint16_t)old_da->next_identifier != 0xFFFFu)
						c.next_salt = (uint16_t)old_da->next_identifier;
				}
			}
		}
		if (ex_scr_cnt > 0 && ex_scr_cnt <= HS_MAX_SCRIPTS && ex_scr_addr >= OF_CE_TAG_BASE)
		{
			uint32_t afo = tag_data_offset + (ex_scr_addr - OF_CE_TAG_BASE);
			memcpy(c.scripts, out->data + afo, (size_t)ex_scr_cnt * sizeof(struct hs_script));
			c.script_count = ex_scr_cnt;
			preserved_scr_cnt = ex_scr_cnt;
		}
		if (ex_glb_cnt > 0 && ex_glb_cnt <= HS_MAX_GLOBALS && ex_glb_addr >= OF_CE_TAG_BASE)
		{
			uint32_t afo = tag_data_offset + (ex_glb_addr - OF_CE_TAG_BASE);
			memcpy(c.globals, out->data + afo, (size_t)ex_glb_cnt * sizeof(struct hs_global));
			c.global_count = ex_glb_cnt;
		}
		if (ex_ref_cnt > 0 && ex_ref_cnt <= HS_MAX_REFS && ex_ref_addr >= OF_CE_TAG_BASE)
		{
			uint32_t afo = tag_data_offset + (ex_ref_addr - OF_CE_TAG_BASE);
			memcpy(c.refs, out->data + afo, (size_t)ex_ref_cnt * sizeof(struct hs_reference));
			c.ref_count = ex_ref_cnt;
		}
	}

	if (!parse_all_forms(hsc_source, &forms, &fcnt, c.err, sizeof(c.err)))
	{
		if (err_buf) snprintf(err_buf, err_sz, "%s", c.err);
		free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
		return 0;
	}

	/* First pass: register all global declarations and script headers so forward references resolve */
	for (i = 0; i < fcnt; i++)
	{
		struct hs_sexpr const *f = forms[i];
		if (!f->is_list || f->child_count < 2 || !f->children[0]->atom) continue;
		if (_stricmp(f->children[0]->atom, "global") == 0 && f->child_count >= 4)
		{
			if (c.global_count < HS_MAX_GLOBALS)
			{
				struct hs_global *g = &c.globals[c.global_count++];
				memset(g, 0, sizeof(*g));
				snprintf(g->name, sizeof(g->name), "%s", f->children[2]->atom ? f->children[2]->atom : "g");
				g->type = hc_find_type_by_name(f->children[1]->atom ? f->children[1]->atom : "boolean");
				if (g->type < _hs_type_boolean) g->type = _hs_type_boolean;
				g->initialization_expression_index = NONE;
			}
		}
		else if (_stricmp(f->children[0]->atom, "script") == 0 && f->child_count >= 3)
		{
			if (c.script_count < HS_MAX_SCRIPTS)
			{
				struct hs_script *sc = &c.scripts[c.script_count++];
				short st = hc_find_script_type_by_name(f->children[1]->atom ? f->children[1]->atom : "dormant");
				short rt = _hs_type_void;
				int name_idx = 2;
				memset(sc, 0, sizeof(*sc));
				if (st == _hs_script_static && f->child_count >= 4)
				{
					short maybe_rt = hc_find_type_by_name(f->children[2]->atom ? f->children[2]->atom : "void");
					if (maybe_rt >= _hs_type_void)
					{
						rt = maybe_rt;
						name_idx = 3;
					}
				}
				sc->script_type = (st >= 0) ? st : _hs_script_dormant;
				sc->return_type = rt;
				snprintf(sc->name, sizeof(sc->name), "%s",
					(f->children[name_idx]->atom) ? f->children[name_idx]->atom : "script");
				sc->root_expression_index = NONE;
			}
		}
	}

	/* Second pass: compile global initializers & script bodies */
	{
		int gi = (ms && ms->script_mode == 1) ? 0 : 0;
		int si = 0;
		/* Advance past preserved Remix declarations */
		int g_start = 0, s_start = 0;
		if (ms && ms->script_mode == 1)
		{
			int ng_decl = 0, ns_decl = 0;
			for (i = 0; i < fcnt; i++)
			{
				struct hs_sexpr const *f = forms[i];
				if (!f->is_list || f->child_count < 2 || !f->children[0]->atom) continue;
				if (_stricmp(f->children[0]->atom, "global") == 0 && f->child_count >= 4) ng_decl++;
				else if (_stricmp(f->children[0]->atom, "script") == 0 && f->child_count >= 3) ns_decl++;
			}
			g_start = c.global_count - ng_decl;
			s_start = c.script_count - ns_decl;
		}
		gi = g_start;
		si = s_start;

		for (i = 0; i < fcnt; i++)
		{
			struct hs_sexpr const *f = forms[i];
			if (!f->is_list || f->child_count < 2 || !f->children[0]->atom) continue;
			if (_stricmp(f->children[0]->atom, "global") == 0 && f->child_count >= 4 && gi < c.global_count)
			{
				int32_t root = hc_compile_expr(&c, f->children[3], c.globals[gi].type);
				if (root == NONE)
				{
					if (err_buf) snprintf(err_buf, err_sz, "%s", c.err[0] ? c.err : "global expr compile failed");
					for (int k = 0; k < fcnt; k++) sexpr_free(forms[k]);
					free(forms);
					free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
					return 0;
				}
				c.globals[gi++].initialization_expression_index = root;
			}
			else if (_stricmp(f->children[0]->atom, "script") == 0 && f->child_count >= 3 && si < c.script_count)
			{
				int body_idx = (c.scripts[si].script_type == _hs_script_static &&
					hc_find_type_by_name(f->children[2]->atom ? f->children[2]->atom : "") >= _hs_type_void) ? 4 : 3;
				if (body_idx < f->child_count)
				{
					int32_t root = hc_compile_call_begin(
						&c,
						(struct hs_sexpr const *const *)(f->children + body_idx),
						f->child_count - body_idx,
						c.scripts[si].return_type,
						f->line);
					if (root == NONE)
					{
						if (err_buf) snprintf(err_buf, err_sz, "%s", c.err[0] ? c.err : "script body compile failed");
						for (int k = 0; k < fcnt; k++) sexpr_free(forms[k]);
						free(forms);
						free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
						return 0;
					}
					c.scripts[si].root_expression_index = root;
				}
				si++;
			}
		}
	}

	for (i = 0; i < fcnt; i++) sexpr_free(forms[i]);
	free(forms);

	/* Apply non-destructive vanilla script mutes (dormant + single reusable primitive void no-op node) */
	if (ms && ms->script_mode == 1 && preserved_scr_cnt > 0 && openforge_stock_mission_has_disabled_scripts())
	{
		struct hs_syntax_node *noop_n = NULL;
		int32_t noop_d = hc_alloc_node(&c, &noop_n);
		if (noop_d != NONE && noop_n)
		{
			int si;
			noop_n->constant_type = _hs_type_void;
			noop_n->type = _hs_type_void;
			noop_n->flags = (short)(HS_FLAG_PRIMITIVE | HS_FLAG_PERMANENT);
			noop_n->data = 0;
			noop_n->string_offset = 0;
			for (si = 0; si < preserved_scr_cnt && si < c.script_count; si++)
			{
				if (!openforge_stock_mission_script_disabled(si))
					continue;
				if (c.scripts[si].script_type == _hs_script_static ||
					c.scripts[si].script_type == _hs_script_stub)
					continue;
				c.scripts[si].script_type = _hs_script_dormant;
				c.scripts[si].root_expression_index = noop_d;
			}
		}
	}

	/* Allocate string constants in CE buffer (includes trailing NUL + 0x400 console buffer) */
	{
		uint32_t str_total = c.string_len + 1u + HS_STR_CONSOLE;
		str_foff = openforge_cb_buf_alloc(out, str_total, 4u);
		if (!str_foff || !out->data)
		{
			if (err_buf) snprintf(err_buf, err_sz, "out of tag heap allocating hs_string_constants");
			free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
			return 0;
		}
		memcpy(out->data + str_foff, c.strings, c.string_len);
		/* Ensure empty string byte sits right before console slack */
		out->data[str_foff + c.string_len] = '\0';

		/* Fix up _hs_type_string literal data values -> CE virtual addresses inside string table */
		for (i = 0; i < c.node_count; i++)
		{
			if ((c.nodes[i].flags & HS_FLAG_PRIMITIVE) &&
				!(c.nodes[i].flags & HS_FLAG_GLOBAL) &&
				c.nodes[i].type == _hs_type_string)
			{
				uint32_t off = (uint32_t)c.nodes[i].string_offset;
				c.nodes[i].data = (long)(OF_CE_TAG_BASE + (str_foff - tag_data_offset) + off);
			}
		}

		/* Write scenario->hs_string_constants */
		{
			uint32_t f_off = c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_string_constants);
			hs_w32(out->data + f_off + 0x00u, str_total);
			hs_w32(out->data + f_off + 0x04u, 0u);
			hs_w32(out->data + f_off + 0x08u, 0u);
			hs_w32(out->data + f_off + 0x0Cu, OF_CE_TAG_BASE + (str_foff - tag_data_offset));
		}
	}

	/* Allocate exact 380,076-byte hs_syntax_data (0x38 data_array + 19001 * 20B) */
	syn_foff = openforge_cb_buf_alloc(out, syn_size, 4u);
	if (!syn_foff || !out->data)
	{
		if (err_buf) snprintf(err_buf, err_sz, "out of tag heap allocating 380KB hs_syntax_data");
		free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
		return 0;
	}
	{
		struct data_array *da = (struct data_array *)(out->data + syn_foff);
		memset(da, 0, sizeof(*da));
		snprintf(da->name, sizeof(da->name), "script node");
		da->maximum_count = HS_MAX_NODES;
		da->size = (short)sizeof(struct hs_syntax_node);
		da->valid = TRUE;
		da->identifier_zero_invalid = FALSE;
		da->signature = 'd@t@';
		da->first_free_absolute_index = (short)c.node_count;
		da->count = (short)c.node_count;
		da->actual_count = (short)c.node_count;
		da->next_identifier = (short)c.next_salt;
		da->data = (void *)(uintptr_t)(OF_CE_TAG_BASE + (syn_foff + (uint32_t)sizeof(struct data_array) - tag_data_offset));
		memcpy(out->data + syn_foff + sizeof(struct data_array), c.nodes,
			(size_t)c.node_count * sizeof(struct hs_syntax_node));

		{
			uint32_t f_off = c.scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data);
			hs_w32(out->data + f_off + 0x00u, syn_size);
			hs_w32(out->data + f_off + 0x04u, 0u);
			hs_w32(out->data + f_off + 0x08u, 0u);
			hs_w32(out->data + f_off + 0x0Cu, OF_CE_TAG_BASE + (syn_foff - tag_data_offset));
		}
	}

	/* Write scenario->hs_scripts, hs_globals, hs_references */
	openforge_cb_replace_block_array(out, tag_data_offset, c.scnr_foff,
		(uint32_t)offsetof(struct scenario, hs_scripts), (uint32_t)c.script_count, (uint32_t)sizeof(struct hs_script), &scr_arr_foff);
	if (c.script_count > 0 && scr_arr_foff)
		memcpy(out->data + scr_arr_foff, c.scripts, (size_t)c.script_count * sizeof(struct hs_script));

	openforge_cb_replace_block_array(out, tag_data_offset, c.scnr_foff,
		(uint32_t)offsetof(struct scenario, hs_globals), (uint32_t)c.global_count, (uint32_t)sizeof(struct hs_global), &glb_arr_foff);
	if (c.global_count > 0 && glb_arr_foff)
		memcpy(out->data + glb_arr_foff, c.globals, (size_t)c.global_count * sizeof(struct hs_global));

	openforge_cb_replace_block_array(out, tag_data_offset, c.scnr_foff,
		(uint32_t)offsetof(struct scenario, hs_references), (uint32_t)c.ref_count, (uint32_t)sizeof(struct hs_reference), &ref_arr_foff);
	if (c.ref_count > 0 && ref_arr_foff)
		memcpy(out->data + ref_arr_foff, c.refs, (size_t)c.ref_count * sizeof(struct hs_reference));

	s_hs_est_nodes = c.node_count;
	free(c.nodes); free(c.scripts); free(c.globals); free(c.refs); free(c.strings);
	return 1;
}
