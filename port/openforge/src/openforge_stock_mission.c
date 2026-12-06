/*
 * OPENFORGE_STOCK_MISSION.C
 *
 * Snapshot, HaloScript AST Cross-Reference Scanner, 3D Layer Inspector,
 * and Index-Preserving In-Place Editor for stock Halo CE scenario mission tags.
 */

#include "cseries.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "ai/ai_scenario_definitions.h"
#include "cutscene/recorded_animation_definitions.h"
#include "hs/hs.h"
#include "hs/hs_scenario_definitions.h"
#include "memory/data.h"
#include "openforge_engine.h"
#include "openforge_sections.h"
#include "openforge_mission.h"
#include "openforge_stock_mission.h"

#include <ctype.h>
#include <math.h>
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

extern uint32_t openforge_cb_active_tag_base(void);
#define OF_CE_TAG_BASE openforge_cb_active_tag_base()
#define HS_MAX_NODES   19001

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers from openforge_cache_builder.c & openforge_mission.c */
extern int32_t openforge_cb_import_donor_tag_ex(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null,
	uint32_t reserve_flags);
extern int16_t openforge_cb_ensure_palette_ex(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	uint32_t pal_off,
	uint32_t elem_size,
	int32_t tag_idx);
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);
extern void forge_set_status(char const *fmt, ...);

static struct of_stock_mission_state s_stock;

/* ---------- Endian & Math Helpers */

static uint16_t sm_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t sm_rs16(void const *p)
{
	return (int16_t)sm_r16(p);
}

static uint32_t sm_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t sm_rs32(void const *p)
{
	return (int32_t)sm_r32(p);
}

static float sm_rf32(void const *p)
{
	uint32_t bits = sm_r32(p);
	float f;
	memcpy(&f, &bits, sizeof(f));
	return f;
}

static void sm_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void sm_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void sm_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	sm_w32(p, u);
}

static float sm_dist2(float const a[3], float const b[3])
{
	float dx = a[0] - b[0];
	float dy = a[1] - b[1];
	float dz = a[2] - b[2];
	return dx * dx + dy * dy + dz * dz;
}

static int sm_ray_point_hit(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	float const pt[3],
	float radius,
	float *out_t)
{
	float vx = pt[0] - ray_org[0];
	float vy = pt[1] - ray_org[1];
	float vz = pt[2] - ray_org[2];
	float proj = vx * ray_dir[0] + vy * ray_dir[1] + vz * ray_dir[2];
	float d2;
	if (proj < 0.35f || proj > max_dist) return 0;
	d2 = (vx * vx + vy * vy + vz * vz) - proj * proj;
	if (d2 > radius * radius) return 0;
	*out_t = proj;
	return 1;
}

static int sm_ray_segment_hit(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	float const p0[3],
	float const p1[3],
	float radius,
	float *out_t,
	float out_hit[3])
{
	float ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
	float wx = ray_org[0] - p0[0], wy = ray_org[1] - p0[1], wz = ray_org[2] - p0[2];
	float b = ray_dir[0] * ux + ray_dir[1] * uy + ray_dir[2] * uz;
	float c = ux * ux + uy * uy + uz * uz;
	float d = ray_dir[0] * wx + ray_dir[1] * wy + ray_dir[2] * wz;
	float e = ux * wx + uy * wy + uz * wz;
	float denom = c - b * b;
	float sN, sD = denom, tN, tD = denom;
	float sc, tc, dx, dy, dz;

	if (denom < 1e-6f)
	{
		sN = 0.0f; sD = 1.0f;
		tN = e; tD = c;
	}
	else
	{
		sN = b * e - c * d;
		tN = e - b * d;
		if (sN < 0.0f) { sN = 0.0f; tN = e; tD = c; }
	}
	if (tN < 0.0f)
	{
		tN = 0.0f;
		if (-d < 0.0f) sN = 0.0f;
		else { sN = -d; sD = 1.0f; }
	}
	else if (tN > tD)
	{
		tN = tD;
		if ((-d + b) < 0.0f) sN = 0.0f;
		else { sN = (-d + b); sD = 1.0f; }
	}
	sc = (fabsf(sN) < 1e-6f) ? 0.0f : (sN / sD);
	tc = (fabsf(tN) < 1e-6f) ? 0.0f : (tN / tD);
	if (sc < 0.35f || sc > max_dist) return 0;
	if (tc < 0.0f) tc = 0.0f;
	if (tc > 1.0f) tc = 1.0f;

	dx = (ray_org[0] + ray_dir[0] * sc) - (p0[0] + ux * tc);
	dy = (ray_org[1] + ray_dir[1] * sc) - (p0[1] + uy * tc);
	dz = (ray_org[2] + ray_dir[2] * sc) - (p0[2] + uz * tc);
	if (dx * dx + dy * dy + dz * dz > radius * radius) return 0;

	*out_t = sc;
	if (out_hit)
	{
		out_hit[0] = p0[0] + ux * tc;
		out_hit[1] = p0[1] + uy * tc;
		out_hit[2] = p0[2] + uz * tc;
	}
	return 1;
}

static void sm_vol_corners(struct of_stock_trig_vol const *v, float c[8][3])
{
	float cy = cosf(v->yaw), sy = sinf(v->yaw);
	int j;
	for (j = 0; j < 8; j++)
	{
		float lx = ((j & 1) ? 0.5f : -0.5f) * v->extents[0];
		float ly = ((j & 2) ? 0.5f : -0.5f) * v->extents[1];
		float lz = ((j & 4) ? 0.5f : -0.5f) * v->extents[2];
		c[j][0] = v->pos[0] + lx * cy - ly * sy;
		c[j][1] = v->pos[1] + lx * sy + ly * cy;
		c[j][2] = v->pos[2] + lz;
	}
}

static void sm_append_ref_name(char *dst, size_t dst_cap, int *count, char const *name)
{
	size_t cur;
	if (!dst || dst_cap == 0 || !name || !name[0])
		return;
	if (strstr(dst, name) != NULL)
		return;
	if (count) (*count)++;
	cur = strlen(dst);
	if (cur == 0)
		snprintf(dst, dst_cap, "%s", name);
	else if (cur + strlen(name) + 3 < dst_cap)
		snprintf(dst + cur, dst_cap - cur, ", %s", name);
}

/* ---------- Lifecycle & Accessors */

struct of_stock_mission_state *openforge_stock_mission_get_mut(void)
{
	return &s_stock;
}

struct of_stock_mission_state const *openforge_stock_mission_get(void)
{
	return &s_stock;
}

void openforge_stock_mission_reset(void)
{
	int i, s;
	if (s_stock.volumes) free(s_stock.volumes);
	if (s_stock.encounters)
	{
		for (i = 0; i < s_stock.enc_count; i++)
		{
			struct of_stock_encounter *e = &s_stock.encounters[i];
			if (e->squads)
			{
				for (s = 0; s < e->squad_count; s++)
				{
					if (e->squads[s].starts)
						free(e->squads[s].starts);
				}
				free(e->squads);
			}
			if (e->fire_pos)
				free(e->fire_pos);
		}
		free(s_stock.encounters);
	}
	if (s_stock.rec_anims) free(s_stock.rec_anims);
	if (s_stock.cam_points) free(s_stock.cam_points);
	if (s_stock.flags) free(s_stock.flags);
	if (s_stock.scripts) free(s_stock.scripts);
	if (s_stock.links) free(s_stock.links);
	memset(&s_stock, 0, sizeof(s_stock));
}

/* ---------- HaloScript AST Cross-Reference Scanner */

struct sm_obj_name_info
{
	char name[32];
	int16_t obj_type;
	int16_t datum_idx;
};

static void sm_add_link(int kind, int src_vol, int dst_idx)
{
	int i;
	struct of_stock_link *grown;
	if (src_vol < 0 || src_vol >= s_stock.vol_count || dst_idx < 0)
		return;
	for (i = 0; i < s_stock.link_count; i++)
	{
		if (s_stock.links[i].kind == kind &&
			s_stock.links[i].src_vol == src_vol &&
			s_stock.links[i].dst_idx == dst_idx)
			return;
	}
	if (s_stock.link_count >= 512)
		return;
	grown = (struct of_stock_link *)realloc(
		s_stock.links, (size_t)(s_stock.link_count + 1) * sizeof(*s_stock.links));
	if (!grown) return;
	s_stock.links = grown;
	s_stock.links[s_stock.link_count].kind = kind;
	s_stock.links[s_stock.link_count].src_vol = src_vol;
	s_stock.links[s_stock.link_count].dst_idx = dst_idx;
	s_stock.link_count++;
}

static void sm_walk_script_ast(
	int script_idx,
	struct hs_syntax_node const *nodes,
	int node_cap,
	struct sm_obj_name_info const *obj_names,
	int obj_name_cnt,
	int vehicle_count,
	float const (*vehicle_pos)[3],
	uint8_t *visited,
	int *script_vols,
	int *script_vol_cnt,
	int max_script_vols)
{
	int32_t stack[256];
	int sp = 0;
	struct of_stock_script *scr;

	if (script_idx < 0 || script_idx >= s_stock.script_count || !nodes || node_cap <= 0)
		return;
	scr = &s_stock.scripts[script_idx];
	if (scr->orig_script_type == _hs_script_stub)
		return;

	{
		int32_t root_d;
		if (visited) memset(visited, 0, (size_t)node_cap);
		(void)script_idx;
		root_d = NONE;
		/* Root expression datum passed by caller? We pass via stack[0] below in outer driver. */
		(void)root_d;
	}
	(void)sp;
	(void)stack;
	(void)obj_names;
	(void)obj_name_cnt;
	(void)vehicle_count;
	(void)vehicle_pos;
	(void)script_vols;
	(void)script_vol_cnt;
	(void)max_script_vols;
}

static void of_stock_scan_hs_xrefs(
	struct hs_syntax_node const *nodes,
	int node_cap,
	int32_t const *script_roots,
	struct sm_obj_name_info const *obj_names,
	int obj_name_cnt,
	int vehicle_count,
	float const (*vehicle_pos)[3])
{
	uint8_t *visited;
	int32_t *stack;
	int si;

	if (!nodes || node_cap <= 0 || !script_roots || s_stock.script_count <= 0)
		return;

	visited = (uint8_t *)calloc((size_t)node_cap, 1);
	stack = (int32_t *)malloc(1024u * sizeof(int32_t));
	if (!visited || !stack)
	{
		if (visited) free(visited);
		if (stack) free(stack);
		return;
	}

	(void)sm_walk_script_ast;

	for (si = 0; si < s_stock.script_count; si++)
	{
		struct of_stock_script *scr = &s_stock.scripts[si];
		int sp = 0;
		int script_vols[16], script_encs[16], script_recs[16];
		int n_sv = 0, n_se = 0, n_sr = 0;
		int k;

		if (scr->orig_script_type == _hs_script_stub || script_roots[si] == NONE)
			continue;

		memset(visited, 0, (size_t)node_cap);
		stack[sp++] = script_roots[si];

		while (sp > 0)
		{
			int32_t d = stack[--sp];
			int idx = (int)(d & 0xFFFF);
			struct hs_syntax_node const *n;
			if (d == NONE || idx < 0 || idx >= node_cap || visited[idx])
				continue;
			visited[idx] = 1;
			n = &nodes[idx];

			if (n->next_node_index != NONE && sp < 1023)
				stack[sp++] = n->next_node_index;

			if (!(n->flags & (1 << 0)) /* !HS_FLAG_PRIMITIVE */)
			{
				if (n->data != NONE && sp < 1023)
					stack[sp++] = n->data;
				continue;
			}

			if (n->flags & (1 << 2) /* HS_FLAG_GLOBAL */)
				continue;

			if (n->type == _hs_type_trigger_volume)
			{
				int vi = (int)n->short_value;
				if (vi >= 0 && vi < s_stock.vol_count)
				{
					scr->trig_refs++;
					sm_append_ref_name(s_stock.volumes[vi].ref_scripts,
						sizeof(s_stock.volumes[vi].ref_scripts),
						&s_stock.volumes[vi].ref_script_count, scr->name);
					if (n_sv < 16) script_vols[n_sv++] = vi;
				}
			}
			else if (n->type == _hs_type_ai)
			{
				int ei = (int)((uint32_t)n->data & 0xFFFFu);
				if ((uint32_t)n->data != 0xFFFFFFFFu && ei >= 0 && ei < s_stock.enc_count)
				{
					scr->enc_refs++;
					sm_append_ref_name(s_stock.encounters[ei].ref_scripts,
						sizeof(s_stock.encounters[ei].ref_scripts),
						&s_stock.encounters[ei].ref_script_count, scr->name);
					if (n_se < 16) script_encs[n_se++] = ei;
				}
			}
			else if (n->type == _hs_type_cutscene_recording)
			{
				int ri = (int)n->short_value;
				if (ri >= 0 && ri < s_stock.rec_count)
				{
					scr->rec_refs++;
					sm_append_ref_name(s_stock.rec_anims[ri].ref_scripts,
						sizeof(s_stock.rec_anims[ri].ref_scripts),
						&s_stock.rec_anims[ri].ref_script_count, scr->name);
					if (n_sr < 16) script_recs[n_sr++] = ri;

					/* Try to pair with vehicle/object_name argument sibling in (recording_play* <unit/veh> <rec>) */
					if (n->next_node_index != NONE)
					{
						int sib_idx = (int)(n->next_node_index & 0xFFFF);
						if (sib_idx >= 0 && sib_idx < node_cap)
						{
							struct hs_syntax_node const *sn = &nodes[sib_idx];
							if ((sn->flags & 1) && !(sn->flags & (1 << 2)) &&
								(sn->constant_type >= _hs_type_object_name && sn->constant_type <= _hs_type_scenery_name))
							{
								int oni = (int)sn->short_value;
								if (oni >= 0 && oni < obj_name_cnt && !s_stock.rec_anims[ri].paired_vehicle_name[0])
								{
									snprintf(s_stock.rec_anims[ri].paired_vehicle_name, 32, "%s", obj_names[oni].name);
									if (obj_names[oni].obj_type == 1 && obj_names[oni].datum_idx >= 0 &&
										obj_names[oni].datum_idx < vehicle_count && vehicle_pos)
									{
										s_stock.rec_anims[ri].has_vehicle_pos = 1;
										memcpy(s_stock.rec_anims[ri].paired_vehicle_pos,
											vehicle_pos[obj_names[oni].datum_idx], sizeof(float) * 3);
									}
								}
							}
						}
					}
					/* In Bungie .hsc, (recording_play <unit/vehicle> <recording>) puts vehicle BEFORE recording;
					   find sibling via linear scan of node list where arg->next_node_index == d */
					if (!s_stock.rec_anims[ri].paired_vehicle_name[0])
					{
						int k_scan;
						for (k_scan = 0; k_scan < node_cap; k_scan++)
						{
							struct hs_syntax_node const *cand = &nodes[k_scan];
							if (cand->datum_header != 0 && cand->next_node_index == d &&
								(cand->flags & 1) && !(cand->flags & (1 << 2)) &&
								(cand->constant_type >= _hs_type_object_name && cand->constant_type <= _hs_type_scenery_name))
							{
								int oni = (int)cand->short_value;
								if (oni >= 0 && oni < obj_name_cnt)
								{
									snprintf(s_stock.rec_anims[ri].paired_vehicle_name, 32, "%s", obj_names[oni].name);
									if (obj_names[oni].obj_type == 1 && obj_names[oni].datum_idx >= 0 &&
										obj_names[oni].datum_idx < vehicle_count && vehicle_pos)
									{
										s_stock.rec_anims[ri].has_vehicle_pos = 1;
										memcpy(s_stock.rec_anims[ri].paired_vehicle_pos,
											vehicle_pos[obj_names[oni].datum_idx], sizeof(float) * 3);
									}
									break;
								}
							}
						}
					}
				}
			}
		}

		for (k = 0; k < n_sv; k++)
		{
			int m;
			for (m = 0; m < n_se; m++)
				sm_add_link(0, script_vols[k], script_encs[m]);
			for (m = 0; m < n_sr; m++)
				sm_add_link(1, script_vols[k], script_recs[m]);
		}

		if (scr->trig_refs || scr->enc_refs || scr->rec_refs)
		{
			snprintf(scr->summary, sizeof(scr->summary), "V:%d  E:%d  D:%d",
				scr->trig_refs, scr->enc_refs, scr->rec_refs);
		}
		else
		{
			snprintf(scr->summary, sizeof(scr->summary), "%s",
				scr->orig_script_type == _hs_script_static ? "helper" : "logic");
		}
	}

	free(visited);
	free(stack);
}

/* ---------- Live Scenario Capture */

int openforge_stock_mission_capture(struct scenario *scen)
{
	struct data_array const *syn_da;
	struct hs_syntax_node const *nodes = NULL;
	int node_cap = 0;
	int32_t *script_roots = NULL;
	struct sm_obj_name_info *obj_names = NULL;
	float (*veh_pos)[3] = NULL;
	int obj_name_cnt = 0, veh_cnt = 0, i, s;

	openforge_stock_mission_reset();
	if (!scen) return 0;

	s_stock.captured = 1;
	s_stock.orig_bsp_count = (int)scen->structure_bsp_references.count;
	if (s_stock.orig_bsp_count <= 0) s_stock.orig_bsp_count = 1;
	s_stock.layer_trig = 1;
	s_stock.layer_ai = 1;
	s_stock.layer_fp = 1;
	s_stock.layer_cam_drop = 1;

	/* 1. Trigger Volumes */
	if (scen->trigger_volumes.count > 0 && scen->trigger_volumes.address)
	{
		s_stock.vol_count = (int)scen->trigger_volumes.count;
		s_stock.volumes = (struct of_stock_trig_vol *)calloc((size_t)s_stock.vol_count, sizeof(*s_stock.volumes));
		if (s_stock.volumes)
		{
			for (i = 0; i < s_stock.vol_count; i++)
			{
				struct scenario_trigger_volume const *tv =
					TAG_BLOCK_GET_ELEMENT(&scen->trigger_volumes, i, struct scenario_trigger_volume);
				struct of_stock_trig_vol *sv = &s_stock.volumes[i];
				sv->orig_index = i;
				snprintf(sv->name, sizeof(sv->name), "%s", tv->name);
				if (tv->type == _scenario_trigger_volume_type_axis_aligned)
				{
					sv->orig_extents[0] = tv->bounds.x1 - tv->bounds.x0;
					sv->orig_extents[1] = tv->bounds.y1 - tv->bounds.y0;
					sv->orig_extents[2] = tv->bounds.z1 - tv->bounds.z0;
					sv->orig_pos[0] = 0.5f * (tv->bounds.x0 + tv->bounds.x1);
					sv->orig_pos[1] = 0.5f * (tv->bounds.y0 + tv->bounds.y1);
					sv->orig_pos[2] = 0.5f * (tv->bounds.z0 + tv->bounds.z1);
					sv->orig_yaw = 0.0f;
				}
				else
				{
					float lx = tv->up.j * tv->forward.k - tv->up.k * tv->forward.j;
					float ly = tv->up.k * tv->forward.i - tv->up.i * tv->forward.k;
					float lz = tv->up.i * tv->forward.j - tv->up.j * tv->forward.i;
					sv->orig_extents[0] = tv->extents.i;
					sv->orig_extents[1] = tv->extents.j;
					sv->orig_extents[2] = tv->extents.k;
					sv->orig_pos[0] = tv->position.x + 0.5f * (tv->forward.i * sv->orig_extents[0] + lx * sv->orig_extents[1] + tv->up.i * sv->orig_extents[2]);
					sv->orig_pos[1] = tv->position.y + 0.5f * (tv->forward.j * sv->orig_extents[0] + ly * sv->orig_extents[1] + tv->up.j * sv->orig_extents[2]);
					sv->orig_pos[2] = tv->position.z + 0.5f * (tv->forward.k * sv->orig_extents[0] + lz * sv->orig_extents[1] + tv->up.k * sv->orig_extents[2]);
					sv->orig_yaw = atan2f(tv->forward.j, tv->forward.i);
				}
				memcpy(sv->pos, sv->orig_pos, sizeof(sv->pos));
				memcpy(sv->extents, sv->orig_extents, sizeof(sv->extents));
				sv->yaw = sv->orig_yaw;
			}
		}
	}

	/* 2. AI Encounters, Squads, Spawns & Firing Positions */
	if (scen->ai_encounters.count > 0 && scen->ai_encounters.address)
	{
		s_stock.enc_count = (int)scen->ai_encounters.count;
		s_stock.encounters = (struct of_stock_encounter *)calloc((size_t)s_stock.enc_count, sizeof(*s_stock.encounters));
		if (s_stock.encounters)
		{
			for (i = 0; i < s_stock.enc_count; i++)
			{
				struct encounter_definition const *ed =
					TAG_BLOCK_GET_ELEMENT(&scen->ai_encounters, i, struct encounter_definition);
				struct of_stock_encounter *se = &s_stock.encounters[i];
				se->orig_index = i;
				snprintf(se->name, sizeof(se->name), "%s", ed->name);
				se->orig_team_index = (int)ed->team_index;
				se->team_index = se->orig_team_index;
				se->bsp_index = (ed->manual_structure_bsp_reference_index >= 0)
					? (int)ed->manual_structure_bsp_reference_index
					: (int)ed->runtime_structure_bsp_reference_index;
				if (se->bsp_index < 0) se->bsp_index = 0;

				if (ed->squads.count > 0 && ed->squads.address)
				{
					se->squad_count = (int)ed->squads.count;
					se->squads = (struct of_stock_squad *)calloc((size_t)se->squad_count, sizeof(*se->squads));
					if (se->squads)
					{
						for (s = 0; s < se->squad_count; s++)
						{
							struct squad_definition const *sq =
								TAG_BLOCK_GET_ELEMENT(&ed->squads, s, struct squad_definition);
							struct of_stock_squad *ss = &se->squads[s];
							ss->orig_index = s;
							snprintf(ss->name, sizeof(ss->name), "%s", sq->name);
							ss->orig_actor_pal_idx = (int)sq->actor_palette_index;
							if (sq->actor_palette_index >= 0 && sq->actor_palette_index < scen->ai_actor_palette.count &&
								scen->ai_actor_palette.address)
							{
								struct tag_reference const *ap =
									TAG_BLOCK_GET_ELEMENT(&scen->ai_actor_palette, sq->actor_palette_index, struct tag_reference);
								if (ap && ap->name)
									snprintf(ss->orig_actor_path, sizeof(ss->orig_actor_path), "%s", ap->name);
							}
							ss->orig_min = (int)sq->min_count;
							ss->orig_max = (int)sq->max_count;
							ss->orig_respawn_total = (int)sq->respawn_total_count;
							ss->min_count = ss->orig_min;
							ss->max_count = ss->orig_max;
							ss->respawn_total = ss->orig_respawn_total;
							ss->initial_state = (int)sq->initial_state;
							ss->default_state = (int)sq->default_state;

							if (sq->starting_locations.count > 0 && sq->starting_locations.address)
							{
								int k;
								ss->start_count = (int)sq->starting_locations.count;
								ss->starts = (struct of_stock_start_loc *)calloc((size_t)ss->start_count, sizeof(*ss->starts));
								if (ss->starts)
								{
									for (k = 0; k < ss->start_count; k++)
									{
										struct actor_starting_location const *sl =
											TAG_BLOCK_GET_ELEMENT(&sq->starting_locations, k, struct actor_starting_location);
										ss->starts[k].orig_pos[0] = sl->position.x;
										ss->starts[k].orig_pos[1] = sl->position.y;
										ss->starts[k].orig_pos[2] = sl->position.z;
										ss->starts[k].orig_facing = sl->facing;
										memcpy(ss->starts[k].pos, ss->starts[k].orig_pos, sizeof(float) * 3);
										ss->starts[k].facing = ss->starts[k].orig_facing;
										ss->starts[k].command_list_index = (int)sl->command_list_index;
									}
								}
							}
						}
					}
				}

				if (ed->firing_positions.count > 0 && ed->firing_positions.address)
				{
					int k;
					se->fire_pos_count = (int)ed->firing_positions.count;
					se->fire_pos = (struct of_stock_fire_pos *)calloc((size_t)se->fire_pos_count, sizeof(*se->fire_pos));
					if (se->fire_pos)
					{
						for (k = 0; k < se->fire_pos_count; k++)
						{
							struct firing_position_definition const *fp =
								TAG_BLOCK_GET_ELEMENT(&ed->firing_positions, k, struct firing_position_definition);
							se->fire_pos[k].orig_pos[0] = fp->position.x;
							se->fire_pos[k].orig_pos[1] = fp->position.y;
							se->fire_pos[k].orig_pos[2] = fp->position.z;
							memcpy(se->fire_pos[k].pos, se->fire_pos[k].orig_pos, sizeof(float) * 3);
							se->fire_pos[k].group_index = (int)fp->group_index;
						}
					}
				}
			}
		}
	}

	/* 3. Recorded Animations (Dropships & scripted vehicles) */
	if (scen->recorded_animations.count > 0 && scen->recorded_animations.address)
	{
		s_stock.rec_count = (int)scen->recorded_animations.count;
		s_stock.rec_anims = (struct of_stock_rec_anim *)calloc((size_t)s_stock.rec_count, sizeof(*s_stock.rec_anims));
		if (s_stock.rec_anims)
		{
			for (i = 0; i < s_stock.rec_count; i++)
			{
				struct recorded_animation_definition const *ra =
					TAG_BLOCK_GET_ELEMENT(&scen->recorded_animations, i, struct recorded_animation_definition);
				struct of_stock_rec_anim *sr = &s_stock.rec_anims[i];
				sr->orig_index = i;
				snprintf(sr->name, sizeof(sr->name), "%s", ra->name);
				sr->version = ra->version;
				sr->length_in_ticks = (int)ra->length_in_ticks;
				sr->stream_size = (uint32_t)ra->event_stream.size;
				sr->replace_route_idx = -1;
			}
		}
	}

	/* 4. Cutscene Camera Points & Flags */
	if (scen->cutscene_camera_points.count > 0 && scen->cutscene_camera_points.address)
	{
		s_stock.cam_count = (int)scen->cutscene_camera_points.count;
		s_stock.cam_points = (struct of_stock_cam_point *)calloc((size_t)s_stock.cam_count, sizeof(*s_stock.cam_points));
		if (s_stock.cam_points)
		{
			for (i = 0; i < s_stock.cam_count; i++)
			{
				struct scenario_cutscene_camera_point const *cp =
					TAG_BLOCK_GET_ELEMENT(&scen->cutscene_camera_points, i, struct scenario_cutscene_camera_point);
				struct of_stock_cam_point *sc = &s_stock.cam_points[i];
				sc->orig_index = i;
				snprintf(sc->name, sizeof(sc->name), "%s", cp->name);
				sc->orig_pos[0] = cp->position.x; sc->orig_pos[1] = cp->position.y; sc->orig_pos[2] = cp->position.z;
				sc->orig_yaw = cp->orientation.yaw;
				sc->orig_pitch = cp->orientation.pitch;
				sc->orig_roll = cp->orientation.roll;
				sc->orig_fov_deg = cp->field_of_view * (180.0f / 3.14159265f);
				if (sc->orig_fov_deg < 10.0f || sc->orig_fov_deg > 160.0f) sc->orig_fov_deg = 70.0f;
				memcpy(sc->pos, sc->orig_pos, sizeof(float) * 3);
				sc->yaw = sc->orig_yaw; sc->pitch = sc->orig_pitch; sc->roll = sc->orig_roll; sc->fov_deg = sc->orig_fov_deg;
			}
		}
	}
	if (scen->cutscene_flags.count > 0 && scen->cutscene_flags.address)
	{
		s_stock.flag_count = (int)scen->cutscene_flags.count;
		s_stock.flags = (struct of_stock_flag *)calloc((size_t)s_stock.flag_count, sizeof(*s_stock.flags));
		if (s_stock.flags)
		{
			for (i = 0; i < s_stock.flag_count; i++)
			{
				struct scenario_cutscene_flag const *fl =
					TAG_BLOCK_GET_ELEMENT(&scen->cutscene_flags, i, struct scenario_cutscene_flag);
				struct of_stock_flag *sf = &s_stock.flags[i];
				sf->orig_index = i;
				snprintf(sf->name, sizeof(sf->name), "%s", fl->name);
				sf->orig_pos[0] = fl->position.x; sf->orig_pos[1] = fl->position.y; sf->orig_pos[2] = fl->position.z;
				sf->orig_yaw = fl->facing.yaw; sf->orig_pitch = fl->facing.pitch;
				memcpy(sf->pos, sf->orig_pos, sizeof(float) * 3);
				sf->yaw = sf->orig_yaw; sf->pitch = sf->orig_pitch;
			}
		}
	}

	/* 5. HaloScript metadata + AST Cross-Reference Scan */
	if (scen->hs_syntax_data.address && scen->hs_syntax_data.size >= (long)sizeof(struct data_array))
	{
		syn_da = (struct data_array const *)scen->hs_syntax_data.address;
		if (syn_da->signature == 'd@t@' && syn_da->maximum_count > 0)
		{
			nodes = (struct hs_syntax_node const *)((uint8_t const *)syn_da + sizeof(struct data_array));
			node_cap = (int)syn_da->maximum_count;
			s_stock.orig_hs_nodes_used = (int)(syn_da->actual_count > 0 ? syn_da->actual_count : syn_da->count);
		}
	}

	if (scen->object_names.count > 0 && scen->object_names.address)
	{
		obj_name_cnt = (int)scen->object_names.count;
		obj_names = (struct sm_obj_name_info *)calloc((size_t)obj_name_cnt, sizeof(*obj_names));
		if (obj_names)
		{
			for (i = 0; i < obj_name_cnt; i++)
			{
				struct scenario_object_name const *on =
					TAG_BLOCK_GET_ELEMENT(&scen->object_names, i, struct scenario_object_name);
				snprintf(obj_names[i].name, 32, "%s", on->name);
				obj_names[i].obj_type = on->runtime_object_type;
				obj_names[i].datum_idx = on->runtime_scenario_datum_index;
			}
		}
	}
	if (scen->vehicles.count > 0 && scen->vehicles.address)
	{
		veh_cnt = (int)scen->vehicles.count;
		veh_pos = (float (*)[3])calloc((size_t)veh_cnt, sizeof(float[3]));
		if (veh_pos)
		{
			uint8_t const *vb = (uint8_t const *)scen->vehicles.address;
			for (i = 0; i < veh_cnt; i++)
			{
				uint8_t const *ve = vb + (size_t)i * 120u;
				veh_pos[i][0] = sm_rf32(ve + 0x08u);
				veh_pos[i][1] = sm_rf32(ve + 0x0Cu);
				veh_pos[i][2] = sm_rf32(ve + 0x10u);
			}
		}
	}

	if (scen->hs_scripts.count > 0 && scen->hs_scripts.address)
	{
		s_stock.script_count = (int)scen->hs_scripts.count;
		s_stock.scripts = (struct of_stock_script *)calloc((size_t)s_stock.script_count, sizeof(*s_stock.scripts));
		script_roots = (int32_t *)calloc((size_t)s_stock.script_count, sizeof(int32_t));
		if (s_stock.scripts && script_roots)
		{
			for (i = 0; i < s_stock.script_count; i++)
			{
				struct hs_script const *hs = TAG_BLOCK_GET_ELEMENT(&scen->hs_scripts, i, struct hs_script);
				s_stock.scripts[i].orig_index = i;
				snprintf(s_stock.scripts[i].name, 32, "%s", hs->name);
				s_stock.scripts[i].orig_script_type = (int)hs->script_type;
				s_stock.scripts[i].return_type = (int)hs->return_type;
				script_roots[i] = (int32_t)hs->root_expression_index;
			}
			of_stock_scan_hs_xrefs(nodes, node_cap, script_roots, obj_names, obj_name_cnt, veh_cnt, veh_pos);
		}
	}

	if (script_roots) free(script_roots);
	if (obj_names) free(obj_names);
	if (veh_pos) free(veh_pos);

	/* Default campaign remixes to REMIX script mode so stock logic runs alongside user edits */
	if (s_stock.orig_hs_nodes_used > 0)
		openforge_mission_get_mut()->script_mode = 1;

	return 1;
}

/* ---------- CE v609 Buffer Capture (Headless Self-Test) */

static uint32_t sm_ce_va_to_foff(uint8_t const *buf, uint32_t size, uint32_t tag_data_offset, uint32_t va)
{
	uint64_t foff;
	if (!buf || va < OF_CE_TAG_BASE) return 0;
	foff = (uint64_t)tag_data_offset + (uint64_t)(va - OF_CE_TAG_BASE);
	if (foff >= (uint64_t)size) return 0;
	return (uint32_t)foff;
}

int openforge_stock_mission_capture_from_ce_buf(
	uint8_t const *buf,
	uint32_t size,
	uint32_t tag_data_offset,
	uint32_t scnr_off)
{
	uint32_t scnr_foff;
	int i, s, k;
	struct hs_syntax_node const *nodes = NULL;
	int node_cap = 0;
	int32_t *script_roots = NULL;
	struct sm_obj_name_info *obj_names = NULL;
	float (*veh_pos)[3] = NULL;
	int obj_name_cnt = 0, veh_cnt = 0;
	uint32_t ap_cnt, ap_va, ap_foff = 0;

	openforge_stock_mission_reset();
	if (!buf || size < tag_data_offset + scnr_off + sizeof(struct scenario))
		return 0;
	scnr_foff = tag_data_offset + scnr_off;

	s_stock.captured = 1;
	s_stock.orig_bsp_count = (int)sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references));
	if (s_stock.orig_bsp_count <= 0) s_stock.orig_bsp_count = 1;
	s_stock.layer_trig = 1;
	s_stock.layer_ai = 1;
	s_stock.layer_fp = 1;
	s_stock.layer_cam_drop = 1;

	/* Trigger volumes */
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes));
		uint32_t va = sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes) + 4u);
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset, va);
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x60u <= size)
		{
			s_stock.vol_count = cnt;
			s_stock.volumes = (struct of_stock_trig_vol *)calloc((size_t)cnt, sizeof(*s_stock.volumes));
			if (s_stock.volumes)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *e = buf + fo + (uint32_t)i * 0x60u;
					struct of_stock_trig_vol *sv = &s_stock.volumes[i];
					int16_t typ = sm_rs16(e + 0x00u);
					sv->orig_index = i;
					snprintf(sv->name, sizeof(sv->name), "%s", (char const *)(e + 0x04u));
					if (typ == 0)
					{
						float x0 = sm_rf32(e + 0x48u), x1 = sm_rf32(e + 0x4Cu);
						float y0 = sm_rf32(e + 0x50u), y1 = sm_rf32(e + 0x54u);
						float z0 = sm_rf32(e + 0x58u), z1 = sm_rf32(e + 0x5Cu);
						sv->orig_extents[0] = x1 - x0; sv->orig_extents[1] = y1 - y0; sv->orig_extents[2] = z1 - z0;
						sv->orig_pos[0] = 0.5f * (x0 + x1); sv->orig_pos[1] = 0.5f * (y0 + y1); sv->orig_pos[2] = 0.5f * (z0 + z1);
					}
					else
					{
						float fi = sm_rf32(e + 0x30u), fj = sm_rf32(e + 0x34u), fk = sm_rf32(e + 0x38u);
						float ui = sm_rf32(e + 0x3Cu), uj = sm_rf32(e + 0x40u), uk = sm_rf32(e + 0x44u);
						float li = uj * fk - uk * fj, lj = uk * fi - ui * fk, lk = ui * fj - uj * fi;
						float px = sm_rf32(e + 0x48u), py = sm_rf32(e + 0x4Cu), pz = sm_rf32(e + 0x50u);
						float ex = sm_rf32(e + 0x54u), ey = sm_rf32(e + 0x58u), ez = sm_rf32(e + 0x5Cu);
						sv->orig_extents[0] = ex; sv->orig_extents[1] = ey; sv->orig_extents[2] = ez;
						sv->orig_pos[0] = px + 0.5f * (fi * ex + li * ey + ui * ez);
						sv->orig_pos[1] = py + 0.5f * (fj * ex + lj * ey + uj * ez);
						sv->orig_pos[2] = pz + 0.5f * (fk * ex + lk * ey + uk * ez);
						sv->orig_yaw = atan2f(fj, fi);
					}
					memcpy(sv->pos, sv->orig_pos, sizeof(sv->pos));
					memcpy(sv->extents, sv->orig_extents, sizeof(sv->extents));
					sv->yaw = sv->orig_yaw;
				}
			}
		}
	}

	ap_cnt = sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, ai_actor_palette));
	ap_va = sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, ai_actor_palette) + 4u);
	ap_foff = sm_ce_va_to_foff(buf, size, tag_data_offset, ap_va);

	/* Encounters */
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters));
		uint32_t va = sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 4u);
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset, va);
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0xB0u <= size)
		{
			s_stock.enc_count = cnt;
			s_stock.encounters = (struct of_stock_encounter *)calloc((size_t)cnt, sizeof(*s_stock.encounters));
			if (s_stock.encounters)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *ed = buf + fo + (uint32_t)i * 0xB0u;
					struct of_stock_encounter *se = &s_stock.encounters[i];
					int sq_cnt = (int)sm_rs32(ed + 0x80u);
					uint32_t sq_fo = sm_ce_va_to_foff(buf, size, tag_data_offset, sm_r32(ed + 0x84u));
					int fp_cnt = (int)sm_rs32(ed + 0x98u);
					uint32_t fp_fo = sm_ce_va_to_foff(buf, size, tag_data_offset, sm_r32(ed + 0x9Cu));
					int mbsp = (int)sm_rs16(ed + 0x2Au);
					int rbsp = (int)sm_rs16(ed + 0x7Eu);
					se->orig_index = i;
					snprintf(se->name, sizeof(se->name), "%s", (char const *)ed);
					se->orig_team_index = (int)sm_rs16(ed + 0x24u);
					se->team_index = se->orig_team_index;
					se->bsp_index = (mbsp >= 0) ? mbsp : (rbsp >= 0 ? rbsp : 0);

					if (sq_cnt > 0 && sq_fo && sq_fo + (uint32_t)sq_cnt * 0xE8u <= size)
					{
						se->squad_count = sq_cnt;
						se->squads = (struct of_stock_squad *)calloc((size_t)sq_cnt, sizeof(*se->squads));
						if (se->squads)
						{
							for (s = 0; s < sq_cnt; s++)
							{
								uint8_t const *sq = buf + sq_fo + (uint32_t)s * 0xE8u;
								struct of_stock_squad *ss = &se->squads[s];
								int pal_i = (int)sm_rs16(sq + 0x20u);
								int st_cnt = (int)sm_rs32(sq + 0xD0u);
								uint32_t st_fo = sm_ce_va_to_foff(buf, size, tag_data_offset, sm_r32(sq + 0xD4u));
								ss->orig_index = s;
								snprintf(ss->name, sizeof(ss->name), "%s", (char const *)sq);
								ss->orig_actor_pal_idx = pal_i;
								if (pal_i >= 0 && (uint32_t)pal_i < ap_cnt && ap_foff)
								{
									uint32_t nva = sm_r32(buf + ap_foff + (uint32_t)pal_i * 16u + 4u);
									uint32_t nfo = sm_ce_va_to_foff(buf, size, tag_data_offset, nva);
									if (nfo)
										snprintf(ss->orig_actor_path, sizeof(ss->orig_actor_path), "%s", (char const *)(buf + nfo));
								}
								ss->orig_min = (int)sm_rs16(sq + 0x7Cu);
								ss->orig_max = (int)sm_rs16(sq + 0x7Eu);
								ss->orig_respawn_total = (int)sm_rs16(sq + 0x88u);
								ss->min_count = ss->orig_min;
								ss->max_count = ss->orig_max;
								ss->respawn_total = ss->orig_respawn_total;
								ss->initial_state = (int)sm_rs16(sq + 0x24u);
								ss->default_state = (int)sm_rs16(sq + 0x26u);
								if (st_cnt > 0 && st_fo && st_fo + (uint32_t)st_cnt * 0x1Cu <= size)
								{
									ss->start_count = st_cnt;
									ss->starts = (struct of_stock_start_loc *)calloc((size_t)st_cnt, sizeof(*ss->starts));
									if (ss->starts)
									{
										for (k = 0; k < st_cnt; k++)
										{
											uint8_t const *sl = buf + st_fo + (uint32_t)k * 0x1Cu;
											ss->starts[k].orig_pos[0] = sm_rf32(sl + 0x00u);
											ss->starts[k].orig_pos[1] = sm_rf32(sl + 0x04u);
											ss->starts[k].orig_pos[2] = sm_rf32(sl + 0x08u);
											ss->starts[k].orig_facing = sm_rf32(sl + 0x0Cu);
											memcpy(ss->starts[k].pos, ss->starts[k].orig_pos, sizeof(float) * 3);
											ss->starts[k].facing = ss->starts[k].orig_facing;
											ss->starts[k].command_list_index = (int)sm_rs16(sl + 0x1Au);
										}
									}
								}
							}
						}
					}

					if (fp_cnt > 0 && fp_fo && fp_fo + (uint32_t)fp_cnt * 0x18u <= size)
					{
						se->fire_pos_count = fp_cnt;
						se->fire_pos = (struct of_stock_fire_pos *)calloc((size_t)fp_cnt, sizeof(*se->fire_pos));
						if (se->fire_pos)
						{
							for (k = 0; k < fp_cnt; k++)
							{
								uint8_t const *fp = buf + fp_fo + (uint32_t)k * 0x18u;
								se->fire_pos[k].orig_pos[0] = sm_rf32(fp + 0x00u);
								se->fire_pos[k].orig_pos[1] = sm_rf32(fp + 0x04u);
								se->fire_pos[k].orig_pos[2] = sm_rf32(fp + 0x08u);
								memcpy(se->fire_pos[k].pos, se->fire_pos[k].orig_pos, sizeof(float) * 3);
								se->fire_pos[k].group_index = (int)sm_rs16(fp + 0x0Cu);
							}
						}
					}
				}
			}
		}
	}

	/* Recorded animations */
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations));
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x40u <= size)
		{
			s_stock.rec_count = cnt;
			s_stock.rec_anims = (struct of_stock_rec_anim *)calloc((size_t)cnt, sizeof(*s_stock.rec_anims));
			if (s_stock.rec_anims)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *ra = buf + fo + (uint32_t)i * 0x40u;
					struct of_stock_rec_anim *sr = &s_stock.rec_anims[i];
					sr->orig_index = i;
					snprintf(sr->name, sizeof(sr->name), "%s", (char const *)ra);
					sr->version = ra[0x20u];
					sr->length_in_ticks = (int)sm_rs16(ra + 0x24u);
					sr->stream_size = sm_r32(ra + 0x2Cu);
					sr->replace_route_idx = -1;
				}
			}
		}
	}

	/* Camera points */
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, cutscene_camera_points));
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, cutscene_camera_points) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x68u <= size)
		{
			s_stock.cam_count = cnt;
			s_stock.cam_points = (struct of_stock_cam_point *)calloc((size_t)cnt, sizeof(*s_stock.cam_points));
			if (s_stock.cam_points)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *cp = buf + fo + (uint32_t)i * 0x68u;
					struct of_stock_cam_point *sc = &s_stock.cam_points[i];
					sc->orig_index = i;
					snprintf(sc->name, sizeof(sc->name), "%s", (char const *)(cp + 0x04u));
					sc->orig_pos[0] = sm_rf32(cp + 0x28u); sc->orig_pos[1] = sm_rf32(cp + 0x2Cu); sc->orig_pos[2] = sm_rf32(cp + 0x30u);
					sc->orig_yaw = sm_rf32(cp + 0x34u); sc->orig_pitch = sm_rf32(cp + 0x38u); sc->orig_roll = sm_rf32(cp + 0x3Cu);
					sc->orig_fov_deg = sm_rf32(cp + 0x40u) * (180.0f / 3.14159265f);
					if (sc->orig_fov_deg < 10.0f || sc->orig_fov_deg > 160.0f) sc->orig_fov_deg = 70.0f;
					memcpy(sc->pos, sc->orig_pos, sizeof(float) * 3);
					sc->yaw = sc->orig_yaw; sc->pitch = sc->orig_pitch; sc->roll = sc->orig_roll; sc->fov_deg = sc->orig_fov_deg;
				}
			}
		}
	}

	/* Object names, Vehicles & Scripts + AST XRefs */
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, object_names));
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, object_names) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x24u <= size)
		{
			obj_name_cnt = cnt;
			obj_names = (struct sm_obj_name_info *)calloc((size_t)cnt, sizeof(*obj_names));
			if (obj_names)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *on = buf + fo + (uint32_t)i * 0x24u;
					snprintf(obj_names[i].name, 32, "%s", (char const *)on);
					obj_names[i].obj_type = sm_rs16(on + 0x20u);
					obj_names[i].datum_idx = sm_rs16(on + 0x22u);
				}
			}
		}
	}
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, vehicles));
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, vehicles) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 120u <= size)
		{
			veh_cnt = cnt;
			veh_pos = (float (*)[3])calloc((size_t)cnt, sizeof(float[3]));
			if (veh_pos)
			{
				for (i = 0; i < cnt; i++)
				{
					uint8_t const *ve = buf + fo + (uint32_t)i * 120u;
					veh_pos[i][0] = sm_rf32(ve + 0x08u);
					veh_pos[i][1] = sm_rf32(ve + 0x0Cu);
					veh_pos[i][2] = sm_rf32(ve + 0x10u);
				}
			}
		}
	}
	{
		uint32_t syn_sz = sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data));
		uint32_t syn_fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, hs_syntax_data) + 0x0Cu));
		if (syn_fo && syn_sz >= (uint32_t)sizeof(struct data_array) && syn_fo + syn_sz <= size)
		{
			struct data_array const *da = (struct data_array const *)(buf + syn_fo);
			if (da->signature == 'd@t@' && da->maximum_count > 0 &&
				syn_sz >= (uint32_t)sizeof(struct data_array) + (uint32_t)da->maximum_count * sizeof(struct hs_syntax_node))
			{
				nodes = (struct hs_syntax_node const *)(buf + syn_fo + sizeof(struct data_array));
				node_cap = (int)da->maximum_count;
				s_stock.orig_hs_nodes_used = (int)(da->actual_count > 0 ? da->actual_count : da->count);
			}
		}
	}
	{
		int cnt = (int)sm_rs32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts));
		uint32_t fo = sm_ce_va_to_foff(buf, size, tag_data_offset,
			sm_r32(buf + scnr_foff + (uint32_t)offsetof(struct scenario, hs_scripts) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * (uint32_t)sizeof(struct hs_script) <= size)
		{
			s_stock.script_count = cnt;
			s_stock.scripts = (struct of_stock_script *)calloc((size_t)cnt, sizeof(*s_stock.scripts));
			script_roots = (int32_t *)calloc((size_t)cnt, sizeof(int32_t));
			if (s_stock.scripts && script_roots)
			{
				for (i = 0; i < cnt; i++)
				{
					struct hs_script const *hs = (struct hs_script const *)(buf + fo + (uint32_t)i * sizeof(struct hs_script));
					s_stock.scripts[i].orig_index = i;
					snprintf(s_stock.scripts[i].name, 32, "%s", hs->name);
					s_stock.scripts[i].orig_script_type = (int)hs->script_type;
					s_stock.scripts[i].return_type = (int)hs->return_type;
					script_roots[i] = (int32_t)hs->root_expression_index;
				}
				of_stock_scan_hs_xrefs(nodes, node_cap, script_roots, obj_names, obj_name_cnt, veh_cnt, veh_pos);
			}
		}
	}

	if (script_roots) free(script_roots);
	if (obj_names) free(obj_names);
	if (veh_pos) free(veh_pos);
	return 1;
}

/* ---------- Layer Controls & Queries */

void openforge_stock_mission_cycle_3d_preset(void)
{
	if (!s_stock.captured)
	{
		forge_set_status("No stock campaign data captured on this map");
		return;
	}
	if (s_stock.layer_trig == 1)
	{
		s_stock.layer_trig = 2; s_stock.layer_ai = 2; s_stock.layer_fp = 1; s_stock.layer_cam_drop = 1;
		forge_set_status("[J] Stock Overlay: ALL BSPs");
	}
	else if (s_stock.layer_trig == 2)
	{
		s_stock.layer_trig = 0; s_stock.layer_ai = 0; s_stock.layer_fp = 0; s_stock.layer_cam_drop = 0;
		forge_set_status("[J] Stock Overlay: OFF");
	}
	else
	{
		s_stock.layer_trig = 1; s_stock.layer_ai = 1; s_stock.layer_fp = 1; s_stock.layer_cam_drop = 1;
		forge_set_status("[J] Stock Overlay: ACTIVE BSP");
	}
}

char const *openforge_stock_mission_layer_label(void)
{
	if (s_stock.layer_trig == 0 && s_stock.layer_ai == 0 && s_stock.layer_cam_drop == 0)
		return "OFF";
	if (s_stock.layer_trig == 2 || s_stock.layer_ai == 2)
		return "ALL";
	return "BSP";
}

int openforge_stock_mission_has_disabled_scripts(void)
{
	int i;
	for (i = 0; i < s_stock.script_count; i++)
		if (s_stock.scripts[i].disabled) return 1;
	return 0;
}

int openforge_stock_mission_script_disabled(int script_idx)
{
	if (script_idx < 0 || script_idx >= s_stock.script_count) return 0;
	return s_stock.scripts[script_idx].disabled;
}

int openforge_stock_mission_route_bound_to_stock(int route_idx)
{
	int i;
	if (route_idx < 0) return 0;
	for (i = 0; i < s_stock.rec_count; i++)
		if (s_stock.rec_anims[i].replace_route_idx == route_idx)
			return 1;
	return 0;
}

int openforge_stock_mission_has_edits(void)
{
	int i, s, k;
	for (i = 0; i < s_stock.vol_count; i++)
		if (s_stock.volumes[i].modified || s_stock.volumes[i].muted) return 1;
	for (i = 0; i < s_stock.enc_count; i++)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[i];
		if (e->modified || e->muted) return 1;
		for (s = 0; s < e->squad_count; s++)
		{
			struct of_stock_squad const *sq = &e->squads[s];
			if (sq->modified || sq->muted || sq->override_actor_path[0]) return 1;
			for (k = 0; k < sq->start_count; k++)
				if (sq->starts[k].modified) return 1;
		}
		for (k = 0; k < e->fire_pos_count; k++)
			if (e->fire_pos[k].modified) return 1;
	}
	for (i = 0; i < s_stock.rec_count; i++)
		if (s_stock.rec_anims[i].modified || s_stock.rec_anims[i].muted || s_stock.rec_anims[i].replace_route_idx >= 0) return 1;
	for (i = 0; i < s_stock.cam_count; i++)
		if (s_stock.cam_points[i].modified) return 1;
	for (i = 0; i < s_stock.flag_count; i++)
		if (s_stock.flags[i].modified) return 1;
	if (openforge_stock_mission_has_disabled_scripts()) return 1;
	return 0;
}

/* ---------- 3D Rendering, Picking & Direct Manipulation */

static int sm_pick_matches(struct of_mission_pick const *a, int kind, int index, int sub)
{
	return a && a->kind == kind && a->index == index && a->sub == sub;
}

void openforge_stock_mission_render_3d(
	int selected_enc,
	int link_mode,
	struct of_mission_pick const *hover,
	struct of_mission_pick const *grab)
{
	int cur_bsp = forge_sections_available() ? forge_sections_loaded() : 0;
	float cam[3] = { g_forge.cam_x, g_forge.cam_y, g_forge.cam_z };
	int i, s, k;

	if (!s_stock.captured) return;

	/* 1. Stock Trigger Volumes */
	if (s_stock.layer_trig > 0)
	{
		for (i = 0; i < s_stock.vol_count; i++)
		{
			struct of_stock_trig_vol const *v = &s_stock.volumes[i];
			float c[8][3];
			int is_hi = sm_pick_matches(hover, OF_MPICK_STOCK_TRIG_VOL, i, 0) ||
						sm_pick_matches(grab, OF_MPICK_STOCK_TRIG_VOL, i, 0);
			int col = is_hi ? 2 : (v->muted ? 0 : (v->modified ? 4 : 1));
			float thick = is_hi ? 1.8f : 0.9f;
			if (!is_hi && s_stock.layer_trig == 1 && sm_dist2(v->pos, cam) > (120.0f * 120.0f))
				continue;
			sm_vol_corners(v, c);
			openforge_draw_world_line(c[0], c[1], col, thick); openforge_draw_world_line(c[1], c[3], col, thick);
			openforge_draw_world_line(c[3], c[2], col, thick); openforge_draw_world_line(c[2], c[0], col, thick);
			openforge_draw_world_line(c[4], c[5], col, thick); openforge_draw_world_line(c[5], c[7], col, thick);
			openforge_draw_world_line(c[7], c[6], col, thick); openforge_draw_world_line(c[6], c[4], col, thick);
			openforge_draw_world_line(c[0], c[4], col, thick); openforge_draw_world_line(c[1], c[5], col, thick);
			openforge_draw_world_line(c[2], c[6], col, thick); openforge_draw_world_line(c[3], c[7], col, thick);
			openforge_draw_world_diamond(v->pos, is_hi ? 0.56f : 0.34f, col);
		}
	}

	/* 2. Stock AI Squad Spawns & Selected Encounter Firing Positions */
	if (s_stock.layer_ai > 0)
	{
		for (i = 0; i < s_stock.enc_count; i++)
		{
			struct of_stock_encounter const *e = &s_stock.encounters[i];
			if (s_stock.layer_ai == 1 && e->bsp_index != cur_bsp && i != selected_enc)
				continue;
			for (s = 0; s < e->squad_count; s++)
			{
				struct of_stock_squad const *sq = &e->squads[s];
				for (k = 0; k < sq->start_count; k++)
				{
					int sub = (s << 16) | (k & 0xFFFF);
					int is_hi = sm_pick_matches(hover, OF_MPICK_STOCK_AI_SPAWN, i, sub) ||
								sm_pick_matches(grab, OF_MPICK_STOCK_AI_SPAWN, i, sub);
					int col = is_hi ? 2 : ((e->muted || sq->muted || sq->max_count <= 0) ? 0 : 3);
					float dir_pt[3];
					openforge_draw_world_diamond(sq->starts[k].pos, is_hi ? 0.50f : 0.32f, col);
					dir_pt[0] = sq->starts[k].pos[0] + cosf(sq->starts[k].facing) * 1.1f;
					dir_pt[1] = sq->starts[k].pos[1] + sinf(sq->starts[k].facing) * 1.1f;
					dir_pt[2] = sq->starts[k].pos[2];
					openforge_draw_world_line(sq->starts[k].pos, dir_pt, col, is_hi ? 2.5f : 1.5f);
				}
			}
		}
	}

	if (s_stock.layer_fp > 0 && selected_enc >= 0 && selected_enc < s_stock.enc_count)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[selected_enc];
		for (k = 0; k < e->fire_pos_count; k++)
		{
			int is_hi = sm_pick_matches(hover, OF_MPICK_STOCK_FIRE_POS, selected_enc, k) ||
						sm_pick_matches(grab, OF_MPICK_STOCK_FIRE_POS, selected_enc, k);
			if (!is_hi && sm_dist2(e->fire_pos[k].pos, cam) > (130.0f * 130.0f))
				continue;
			openforge_draw_world_diamond(e->fire_pos[k].pos, is_hi ? 0.40f : 0.20f, is_hi ? 1 : 3);
		}
	}

	/* 3. Stock Cutscene Cameras & Dropship Vehicle Markers */
	if (s_stock.layer_cam_drop > 0)
	{
		for (i = 0; i < s_stock.cam_count; i++)
		{
			struct of_stock_cam_point const *cp = &s_stock.cam_points[i];
			int is_hi = sm_pick_matches(hover, OF_MPICK_STOCK_CAM_POINT, i, 0) ||
						sm_pick_matches(grab, OF_MPICK_STOCK_CAM_POINT, i, 0);
			float tip[3];
			tip[0] = cp->pos[0] + cosf(cp->yaw) * cosf(cp->pitch) * 1.5f;
			tip[1] = cp->pos[1] + sinf(cp->yaw) * cosf(cp->pitch) * 1.5f;
			tip[2] = cp->pos[2] + sinf(cp->pitch) * 1.5f;
			openforge_draw_world_diamond(cp->pos, is_hi ? 0.50f : 0.30f, is_hi ? 1 : 2);
			openforge_draw_world_line(cp->pos, tip, is_hi ? 1 : 2, is_hi ? 2.6f : 1.6f);
		}
		for (i = 0; i < s_stock.rec_count; i++)
		{
			struct of_stock_rec_anim const *ra = &s_stock.rec_anims[i];
			if (ra->has_vehicle_pos)
				openforge_draw_world_diamond(ra->paired_vehicle_pos, 0.45f, ra->muted ? 0 : 4);
		}
	}

	/* 4. Stock AST Cross-Reference Links ([L] != OFF) */
	if (link_mode != 2)
	{
		for (i = 0; i < s_stock.link_count; i++)
		{
			struct of_stock_link const *lk = &s_stock.links[i];
			float const *p0 = s_stock.volumes[lk->src_vol].pos;
			float const *p1 = NULL;
			if (sm_dist2(p0, cam) > (120.0f * 120.0f))
				continue;
			if (lk->kind == 0 && lk->dst_idx < s_stock.enc_count)
			{
				struct of_stock_encounter const *de = &s_stock.encounters[lk->dst_idx];
				if (de->squad_count > 0 && de->squads[0].start_count > 0)
					p1 = de->squads[0].starts[0].pos;
			}
			else if (lk->kind == 1 && lk->dst_idx < s_stock.rec_count && s_stock.rec_anims[lk->dst_idx].has_vehicle_pos)
			{
				p1 = s_stock.rec_anims[lk->dst_idx].paired_vehicle_pos;
			}
			if (p1)
				openforge_draw_world_line(p0, p1, 2, 1.25f);
		}
	}
}

int openforge_stock_mission_pick_3d(
	float const ray_org[3],
	float const ray_dir[3],
	float max_dist,
	int selected_enc,
	struct of_mission_pick *out_pick,
	float out_hit_pos[3])
{
	static int const k_edges[12][2] = {
		{0,1}, {1,3}, {3,2}, {2,0},
		{4,5}, {5,7}, {7,6}, {6,4},
		{0,4}, {1,5}, {2,6}, {3,7}
	};
	struct of_mission_pick best = { 0, -1, 0 };
	float best_t = max_dist;
	float best_hit[3] = { 0.0f, 0.0f, 0.0f };
	int cur_bsp = forge_sections_available() ? forge_sections_loaded() : 0;
	int i, s, k;

	if (!s_stock.captured || !ray_org || !ray_dir) return 0;

	if (s_stock.layer_trig > 0)
	{
		for (i = 0; i < s_stock.vol_count; i++)
		{
			struct of_stock_trig_vol const *v = &s_stock.volumes[i];
			float c[8][3], t = 0.0f, hp[3];
			int ei;
			if (sm_dist2(v->pos, ray_org) > (90.0f * 90.0f)) continue;
			if (sm_ray_point_hit(ray_org, ray_dir, best_t, v->pos, 0.65f, &t))
			{
				best_t = t; best.kind = OF_MPICK_STOCK_TRIG_VOL; best.index = i; best.sub = 0;
				memcpy(best_hit, v->pos, sizeof(float) * 3);
			}
			sm_vol_corners(v, c);
			for (ei = 0; ei < 12; ei++)
			{
				if (sm_ray_segment_hit(ray_org, ray_dir, best_t, c[k_edges[ei][0]], c[k_edges[ei][1]], 0.42f, &t, hp))
				{
					best_t = t; best.kind = OF_MPICK_STOCK_TRIG_VOL; best.index = i; best.sub = 0;
					memcpy(best_hit, hp, sizeof(float) * 3);
				}
			}
		}
	}

	if (s_stock.layer_ai > 0)
	{
		for (i = 0; i < s_stock.enc_count; i++)
		{
			struct of_stock_encounter const *e = &s_stock.encounters[i];
			if (s_stock.layer_ai == 1 && e->bsp_index != cur_bsp && i != selected_enc)
				continue;
			for (s = 0; s < e->squad_count; s++)
			{
				struct of_stock_squad const *sq = &e->squads[s];
				for (k = 0; k < sq->start_count; k++)
				{
					float t = 0.0f;
					if (sm_ray_point_hit(ray_org, ray_dir, best_t, sq->starts[k].pos, 0.55f, &t))
					{
						best_t = t;
						best.kind = OF_MPICK_STOCK_AI_SPAWN;
						best.index = i;
						best.sub = (s << 16) | (k & 0xFFFF);
						memcpy(best_hit, sq->starts[k].pos, sizeof(float) * 3);
					}
				}
			}
		}
	}

	if (s_stock.layer_fp > 0 && selected_enc >= 0 && selected_enc < s_stock.enc_count)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[selected_enc];
		for (k = 0; k < e->fire_pos_count; k++)
		{
			float t = 0.0f;
			if (sm_ray_point_hit(ray_org, ray_dir, best_t, e->fire_pos[k].pos, 0.45f, &t))
			{
				best_t = t;
				best.kind = OF_MPICK_STOCK_FIRE_POS;
				best.index = selected_enc;
				best.sub = k;
				memcpy(best_hit, e->fire_pos[k].pos, sizeof(float) * 3);
			}
		}
	}

	if (s_stock.layer_cam_drop > 0)
	{
		for (i = 0; i < s_stock.cam_count; i++)
		{
			float t = 0.0f;
			if (sm_ray_point_hit(ray_org, ray_dir, best_t, s_stock.cam_points[i].pos, 0.60f, &t))
			{
				best_t = t;
				best.kind = OF_MPICK_STOCK_CAM_POINT;
				best.index = i;
				best.sub = 0;
				memcpy(best_hit, s_stock.cam_points[i].pos, sizeof(float) * 3);
			}
		}
	}

	if (out_pick) *out_pick = best;
	if (out_hit_pos) memcpy(out_hit_pos, best_hit, sizeof(float) * 3);
	return best.kind != 0;
}

void openforge_stock_mission_describe_pick(struct of_mission_pick const *pick, char *buf, size_t buf_sz)
{
	if (!buf || buf_sz == 0) return;
	buf[0] = '\0';
	if (!pick || !s_stock.captured) return;

	if (pick->kind == OF_MPICK_STOCK_TRIG_VOL && pick->index >= 0 && pick->index < s_stock.vol_count)
	{
		struct of_stock_trig_vol const *v = &s_stock.volumes[pick->index];
		snprintf(buf, buf_sz, "STOCK TRIG %s (%.1fx%.1fx%.1fm)%s",
			v->name, v->extents[0], v->extents[1], v->extents[2], v->muted ? " [MUTED]" : "");
	}
	else if (pick->kind == OF_MPICK_STOCK_AI_SPAWN && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[pick->index];
		int si = (pick->sub >> 16) & 0xFFFF;
		int ki = pick->sub & 0xFFFF;
		if (si >= 0 && si < e->squad_count)
		{
			snprintf(buf, buf_sz, "STOCK AI %s/%s #%d%s",
				e->name, e->squads[si].name, ki + 1,
				(e->muted || e->squads[si].muted) ? " [MUTED]" : "");
		}
	}
	else if (pick->kind == OF_MPICK_STOCK_FIRE_POS && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		snprintf(buf, buf_sz, "STOCK FIRE POS %s #%d", s_stock.encounters[pick->index].name, pick->sub + 1);
	}
	else if (pick->kind == OF_MPICK_STOCK_CAM_POINT && pick->index >= 0 && pick->index < s_stock.cam_count)
	{
		snprintf(buf, buf_sz, "STOCK CAM %s", s_stock.cam_points[pick->index].name);
	}
}

int openforge_stock_mission_get_pick_transform(
	struct of_mission_pick const *pick,
	float out_pos[3],
	float *out_yaw,
	float *out_pitch,
	float out_extents[3])
{
	if (!pick || !s_stock.captured) return 0;
	if (pick->kind == OF_MPICK_STOCK_TRIG_VOL && pick->index >= 0 && pick->index < s_stock.vol_count)
	{
		struct of_stock_trig_vol const *v = &s_stock.volumes[pick->index];
		if (out_pos) memcpy(out_pos, v->pos, sizeof(float) * 3);
		if (out_yaw) *out_yaw = v->yaw;
		if (out_pitch) *out_pitch = 0.0f;
		if (out_extents) memcpy(out_extents, v->extents, sizeof(float) * 3);
		return 1;
	}
	if (pick->kind == OF_MPICK_STOCK_AI_SPAWN && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[pick->index];
		int si = (pick->sub >> 16) & 0xFFFF, ki = pick->sub & 0xFFFF;
		if (si >= 0 && si < e->squad_count && ki >= 0 && ki < e->squads[si].start_count)
		{
			struct of_stock_start_loc const *sl = &e->squads[si].starts[ki];
			if (out_pos) memcpy(out_pos, sl->pos, sizeof(float) * 3);
			if (out_yaw) *out_yaw = sl->facing;
			if (out_pitch) *out_pitch = 0.0f;
			if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
			return 1;
		}
	}
	if (pick->kind == OF_MPICK_STOCK_FIRE_POS && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[pick->index];
		if (pick->sub >= 0 && pick->sub < e->fire_pos_count)
		{
			if (out_pos) memcpy(out_pos, e->fire_pos[pick->sub].pos, sizeof(float) * 3);
			if (out_yaw) *out_yaw = 0.0f;
			if (out_pitch) *out_pitch = 0.0f;
			if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.4f; }
			return 1;
		}
	}
	if (pick->kind == OF_MPICK_STOCK_CAM_POINT && pick->index >= 0 && pick->index < s_stock.cam_count)
	{
		struct of_stock_cam_point const *cp = &s_stock.cam_points[pick->index];
		if (out_pos) memcpy(out_pos, cp->pos, sizeof(float) * 3);
		if (out_yaw) *out_yaw = cp->yaw;
		if (out_pitch) *out_pitch = cp->pitch;
		if (out_extents) { out_extents[0] = out_extents[1] = out_extents[2] = 0.5f; }
		return 1;
	}
	return 0;
}

void openforge_stock_mission_move_pick(struct of_mission_pick const *pick, float const pos[3], float yaw, float pitch)
{
	if (!pick || !pos || !s_stock.captured) return;
	if (pick->kind == OF_MPICK_STOCK_TRIG_VOL && pick->index >= 0 && pick->index < s_stock.vol_count)
	{
		struct of_stock_trig_vol *v = &s_stock.volumes[pick->index];
		memcpy(v->pos, pos, sizeof(float) * 3);
		v->yaw = yaw;
		v->modified = 1;
	}
	else if (pick->kind == OF_MPICK_STOCK_AI_SPAWN && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter *e = &s_stock.encounters[pick->index];
		int si = (pick->sub >> 16) & 0xFFFF, ki = pick->sub & 0xFFFF;
		if (si >= 0 && si < e->squad_count && ki >= 0 && ki < e->squads[si].start_count)
		{
			struct of_stock_start_loc *sl = &e->squads[si].starts[ki];
			memcpy(sl->pos, pos, sizeof(float) * 3);
			sl->facing = yaw;
			sl->modified = 1;
		}
	}
	else if (pick->kind == OF_MPICK_STOCK_FIRE_POS && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter *e = &s_stock.encounters[pick->index];
		if (pick->sub >= 0 && pick->sub < e->fire_pos_count)
		{
			memcpy(e->fire_pos[pick->sub].pos, pos, sizeof(float) * 3);
			e->fire_pos[pick->sub].modified = 1;
		}
	}
	else if (pick->kind == OF_MPICK_STOCK_CAM_POINT && pick->index >= 0 && pick->index < s_stock.cam_count)
	{
		struct of_stock_cam_point *cp = &s_stock.cam_points[pick->index];
		memcpy(cp->pos, pos, sizeof(float) * 3);
		cp->yaw = yaw;
		cp->pitch = pitch;
		cp->modified = 1;
	}
}

void openforge_stock_mission_scale_trig_vol(int vol_idx, float dxy, float dz)
{
	struct of_stock_trig_vol *v;
	if (!s_stock.captured || vol_idx < 0 || vol_idx >= s_stock.vol_count) return;
	v = &s_stock.volumes[vol_idx];
	v->extents[0] += dxy; v->extents[1] += dxy; v->extents[2] += dz;
	if (v->extents[0] < 0.5f) v->extents[0] = 0.5f;
	if (v->extents[1] < 0.5f) v->extents[1] = 0.5f;
	if (v->extents[2] < 0.5f) v->extents[2] = 0.5f;
	if (v->extents[0] > 120.0f) v->extents[0] = 120.0f;
	if (v->extents[1] > 120.0f) v->extents[1] = 120.0f;
	if (v->extents[2] > 80.0f) v->extents[2] = 80.0f;
	v->modified = 1;
}

void openforge_stock_mission_set_trig_vol_extents(int vol_idx, float const ext[3])
{
	if (!s_stock.captured || !ext || vol_idx < 0 || vol_idx >= s_stock.vol_count) return;
	memcpy(s_stock.volumes[vol_idx].extents, ext, sizeof(float) * 3);
	s_stock.volumes[vol_idx].modified = 1;
}

int openforge_stock_mission_toggle_mute_pick(struct of_mission_pick const *pick)
{
	if (!pick || !s_stock.captured) return 0;
	if (pick->kind == OF_MPICK_STOCK_TRIG_VOL && pick->index >= 0 && pick->index < s_stock.vol_count)
	{
		s_stock.volumes[pick->index].muted = !s_stock.volumes[pick->index].muted;
		return 1;
	}
	if (pick->kind == OF_MPICK_STOCK_AI_SPAWN && pick->index >= 0 && pick->index < s_stock.enc_count)
	{
		struct of_stock_encounter *e = &s_stock.encounters[pick->index];
		int si = (pick->sub >> 16) & 0xFFFF;
		if (si >= 0 && si < e->squad_count)
		{
			e->squads[si].muted = !e->squads[si].muted;
			return 1;
		}
	}
	return 0;
}

/* ---------- Resets & Cloning Helpers */

void openforge_stock_mission_reset_vol(int vol_idx)
{
	struct of_stock_trig_vol *v;
	if (vol_idx < 0 || vol_idx >= s_stock.vol_count) return;
	v = &s_stock.volumes[vol_idx];
	memcpy(v->pos, v->orig_pos, sizeof(float) * 3);
	memcpy(v->extents, v->orig_extents, sizeof(float) * 3);
	v->yaw = v->orig_yaw;
	v->muted = 0;
	v->modified = 0;
}

void openforge_stock_mission_reset_cam(int cam_idx)
{
	struct of_stock_cam_point *c;
	if (cam_idx < 0 || cam_idx >= s_stock.cam_count) return;
	c = &s_stock.cam_points[cam_idx];
	memcpy(c->pos, c->orig_pos, sizeof(float) * 3);
	c->yaw = c->orig_yaw; c->pitch = c->orig_pitch; c->roll = c->orig_roll; c->fov_deg = c->orig_fov_deg;
	c->modified = 0;
}

void openforge_stock_mission_reset_squad(int enc_idx, int sq_idx)
{
	struct of_stock_encounter *e;
	struct of_stock_squad *sq;
	int k;
	if (enc_idx < 0 || enc_idx >= s_stock.enc_count) return;
	e = &s_stock.encounters[enc_idx];
	if (sq_idx < 0 || sq_idx >= e->squad_count) return;
	sq = &e->squads[sq_idx];
	sq->override_actor_path[0] = '\0';
	sq->override_actor_source_map[0] = '\0';
	sq->min_count = sq->orig_min;
	sq->max_count = sq->orig_max;
	sq->respawn_total = sq->orig_respawn_total;
	sq->muted = 0;
	sq->modified = 0;
	for (k = 0; k < sq->start_count; k++)
	{
		memcpy(sq->starts[k].pos, sq->starts[k].orig_pos, sizeof(float) * 3);
		sq->starts[k].facing = sq->starts[k].orig_facing;
		sq->starts[k].modified = 0;
	}
}

void openforge_stock_mission_reset_all_edits(void)
{
	int i, s, k;
	for (i = 0; i < s_stock.vol_count; i++) openforge_stock_mission_reset_vol(i);
	for (i = 0; i < s_stock.cam_count; i++) openforge_stock_mission_reset_cam(i);
	for (i = 0; i < s_stock.enc_count; i++)
	{
		s_stock.encounters[i].team_index = s_stock.encounters[i].orig_team_index;
		s_stock.encounters[i].muted = 0;
		s_stock.encounters[i].modified = 0;
		for (s = 0; s < s_stock.encounters[i].squad_count; s++)
			openforge_stock_mission_reset_squad(i, s);
		for (k = 0; k < s_stock.encounters[i].fire_pos_count; k++)
		{
			memcpy(s_stock.encounters[i].fire_pos[k].pos, s_stock.encounters[i].fire_pos[k].orig_pos, sizeof(float) * 3);
			s_stock.encounters[i].fire_pos[k].modified = 0;
		}
	}
	for (i = 0; i < s_stock.rec_count; i++)
	{
		s_stock.rec_anims[i].replace_route_idx = -1;
		s_stock.rec_anims[i].muted = 0;
		s_stock.rec_anims[i].modified = 0;
	}
	for (i = 0; i < s_stock.script_count; i++)
		s_stock.scripts[i].disabled = 0;
}

int openforge_stock_mission_clone_vol_to_custom(int vol_idx)
{
	struct openforge_mission_state *ms = openforge_mission_get_mut();
	struct of_stock_trig_vol const *sv;
	int i;
	if (!s_stock.captured || vol_idx < 0 || vol_idx >= s_stock.vol_count) return -1;
	sv = &s_stock.volumes[vol_idx];
	for (i = 0; i < OPENFORGE_MAX_TRIG_VOLUMES; i++)
	{
		if (!ms->volumes[i].active)
		{
			struct openforge_trigger_volume_entry *dv = &ms->volumes[i];
			memset(dv, 0, sizeof(*dv));
			dv->active = 1;
			snprintf(dv->name, sizeof(dv->name), "c_%.29s", sv->name);
			memcpy(dv->pos, sv->pos, sizeof(float) * 3);
			memcpy(dv->extents, sv->extents, sizeof(float) * 3);
			dv->yaw = sv->yaw;
			return i;
		}
	}
	return -1;
}

int openforge_stock_mission_clone_enc_to_custom(int enc_idx)
{
	struct openforge_mission_state *ms = openforge_mission_get_mut();
	struct of_stock_encounter const *se;
	int i, k;
	if (!s_stock.captured || enc_idx < 0 || enc_idx >= s_stock.enc_count) return -1;
	se = &s_stock.encounters[enc_idx];
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		if (!ms->encounters[i].active)
		{
			struct openforge_ai_encounter_entry *de = &ms->encounters[i];
			memset(de, 0, sizeof(*de));
			de->active = 1;
			snprintf(de->name, sizeof(de->name), "c_%.29s", se->name);
			de->team_index = se->team_index;
			de->bsp_index = se->bsp_index;
			for (k = 0; k < OPENFORGE_MAX_SQUADS_PER_ENC && k < se->squad_count; k++)
			{
				struct of_stock_squad const *ss = &se->squads[k];
				struct openforge_ai_squad_entry *ds = &de->squads[k];
				ds->active = 1;
				snprintf(ds->name, sizeof(ds->name), "%s", ss->name);
				snprintf(ds->actor_tag_path, sizeof(ds->actor_tag_path), "%s",
					ss->override_actor_path[0] ? ss->override_actor_path : ss->orig_actor_path);
				snprintf(ds->actor_source_map, sizeof(ds->actor_source_map), "%s", ss->override_actor_source_map);
				ds->min_count = ss->min_count > 0 ? ss->min_count : 1;
				ds->max_count = ss->max_count > 0 ? ss->max_count : 1;
				ds->initial_state = ss->initial_state;
				ds->default_state = ss->default_state;
				ds->respawn_enabled = ss->respawn_total > 0 ? 1 : 0;
				ds->respawn_total = ss->respawn_total;
				ds->reinforce_channel = -1;
				ds->ambient_target_enc = -1;
				if (ss->start_count > 0)
				{
					int m, sc = ss->start_count > OPENFORGE_MAX_START_LOCS ? OPENFORGE_MAX_START_LOCS : ss->start_count;
					ds->start_count = sc;
					for (m = 0; m < sc; m++)
					{
						ds->starts[m].active = 1;
						memcpy(ds->starts[m].pos, ss->starts[m].pos, sizeof(float) * 3);
						ds->starts[m].facing = ss->starts[m].facing;
						ds->starts[m].command_list_idx = -1;
					}
				}
			}
			for (k = 0; k < OPENFORGE_MAX_FIRE_POS && k < se->fire_pos_count; k++)
			{
				de->fire_pos[k].active = 1;
				memcpy(de->fire_pos[k].pos, se->fire_pos[k].pos, sizeof(float) * 3);
				de->fire_pos[k].group_letter = se->fire_pos[k].group_index % 26;
			}
			return i;
		}
	}
	return -1;
}

int openforge_stock_mission_create_route_for_rec(int rec_idx)
{
	struct openforge_mission_state *ms = openforge_mission_get_mut();
	struct of_stock_rec_anim *ra;
	int i;
	if (!s_stock.captured || rec_idx < 0 || rec_idx >= s_stock.rec_count) return -1;
	ra = &s_stock.rec_anims[rec_idx];
	for (i = 0; i < OPENFORGE_MAX_DROPSHIP_ROUTES; i++)
	{
		if (!ms->routes[i].active)
		{
			struct openforge_dropship_route *r = &ms->routes[i];
			memset(r, 0, sizeof(*r));
			r->active = 1;
			snprintf(r->name, sizeof(r->name), "%s", ra->name);
			snprintf(r->vehicle_object_name, sizeof(r->vehicle_object_name), "%s",
				ra->paired_vehicle_name[0] ? ra->paired_vehicle_name : "dropship_0");
			snprintf(r->seat_name, sizeof(r->seat_name), "passenger");
			r->is_flying = 1;
			r->max_turn_rate = 1.8f;
			r->delete_at_end = 1;
			r->waypoint_count = 1;
			if (ra->has_vehicle_pos)
			{
				memcpy(r->waypoints[0].pos, ra->paired_vehicle_pos, sizeof(float) * 3);
			}
			else
			{
				r->waypoints[0].pos[0] = g_forge.cam_x;
				r->waypoints[0].pos[1] = g_forge.cam_y;
				r->waypoints[0].pos[2] = g_forge.cam_z;
			}
			r->waypoints[0].speed = 12.0f;
			ra->replace_route_idx = i;
			ra->modified = 1;
			return i;
		}
	}
	return -1;
}

/* ---------- .ofproj Persistence */

static int sm_split_pipe(char *buf, char *tok[], int max_tok)
{
	int n = 0;
	char *p = buf;
	while (n < max_tok && p)
	{
		tok[n++] = p;
		p = strchr(p, '|');
		if (p) *p++ = '\0';
	}
	return n;
}

void openforge_stock_mission_write_ofproj(FILE *f)
{
	int i, s, k;
	if (!f || !s_stock.captured) return;

	for (i = 0; i < s_stock.vol_count; i++)
	{
		struct of_stock_trig_vol const *v = &s_stock.volumes[i];
		if (!v->modified && !v->muted) continue;
		fprintf(f, "STOCK_VOL|%d|%d|%.3f|%.3f|%.3f|%.3f|%.3f|%.3f|%.4f\n",
			i, v->muted, v->pos[0], v->pos[1], v->pos[2],
			v->extents[0], v->extents[1], v->extents[2], v->yaw);
	}
	for (i = 0; i < s_stock.enc_count; i++)
	{
		struct of_stock_encounter const *e = &s_stock.encounters[i];
		if (e->modified || e->muted)
			fprintf(f, "STOCK_ENC|%d|%d|%d\n", i, e->team_index, e->muted);
		for (s = 0; s < e->squad_count; s++)
		{
			struct of_stock_squad const *sq = &e->squads[s];
			if (sq->modified || sq->muted || sq->override_actor_path[0])
			{
				fprintf(f, "STOCK_SQ|%d|%d|%d|%d|%d|%d|%s|%s\n",
					i, s, sq->muted, sq->min_count, sq->max_count, sq->respawn_total,
					sq->override_actor_path, sq->override_actor_source_map);
			}
			for (k = 0; k < sq->start_count; k++)
			{
				if (sq->starts[k].modified)
				{
					fprintf(f, "STOCK_SPAWN|%d|%d|%d|%.3f|%.3f|%.3f|%.4f\n",
						i, s, k, sq->starts[k].pos[0], sq->starts[k].pos[1],
						sq->starts[k].pos[2], sq->starts[k].facing);
				}
			}
		}
		for (k = 0; k < e->fire_pos_count; k++)
		{
			if (e->fire_pos[k].modified)
			{
				fprintf(f, "STOCK_FP|%d|%d|%.3f|%.3f|%.3f\n",
					i, k, e->fire_pos[k].pos[0], e->fire_pos[k].pos[1], e->fire_pos[k].pos[2]);
			}
		}
	}
	for (i = 0; i < s_stock.cam_count; i++)
	{
		struct of_stock_cam_point const *c = &s_stock.cam_points[i];
		if (!c->modified) continue;
		fprintf(f, "STOCK_CAM|%d|%.3f|%.3f|%.3f|%.4f|%.4f|%.4f|%.2f\n",
			i, c->pos[0], c->pos[1], c->pos[2], c->yaw, c->pitch, c->roll, c->fov_deg);
	}
	for (i = 0; i < s_stock.rec_count; i++)
	{
		struct of_stock_rec_anim const *r = &s_stock.rec_anims[i];
		if (!r->modified && !r->muted && r->replace_route_idx < 0) continue;
		fprintf(f, "STOCK_REC|%d|%d|%d\n", i, r->muted, r->replace_route_idx);
	}
	for (i = 0; i < s_stock.script_count; i++)
	{
		if (s_stock.scripts[i].disabled)
			fprintf(f, "STOCK_SCR|%d|1\n", i);
	}
}

int openforge_stock_mission_parse_ofproj_line(char const *line)
{
	char copy[1024];
	char *tok[16];
	size_t ln;
	int n;

	if (!line) return 0;
	snprintf(copy, sizeof(copy), "%s", line);
	ln = strlen(copy);
	while (ln > 0 && (copy[ln - 1] == '\r' || copy[ln - 1] == '\n')) copy[--ln] = '\0';

	if (strncmp(copy, "STOCK_VOL|", 10) == 0)
	{
		n = sm_split_pipe(copy + 10, tok, 10);
		if (n >= 9)
		{
			int i = atoi(tok[0]);
			if (i >= 0 && i < s_stock.vol_count)
			{
				struct of_stock_trig_vol *v = &s_stock.volumes[i];
				v->muted = atoi(tok[1]);
				v->pos[0] = (float)atof(tok[2]); v->pos[1] = (float)atof(tok[3]); v->pos[2] = (float)atof(tok[4]);
				v->extents[0] = (float)atof(tok[5]); v->extents[1] = (float)atof(tok[6]); v->extents[2] = (float)atof(tok[7]);
				v->yaw = (float)atof(tok[8]);
				v->modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_ENC|", 10) == 0)
	{
		n = sm_split_pipe(copy + 10, tok, 4);
		if (n >= 3)
		{
			int i = atoi(tok[0]);
			if (i >= 0 && i < s_stock.enc_count)
			{
				s_stock.encounters[i].team_index = atoi(tok[1]);
				s_stock.encounters[i].muted = atoi(tok[2]);
				s_stock.encounters[i].modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_SQ|", 9) == 0)
	{
		n = sm_split_pipe(copy + 9, tok, 10);
		if (n >= 8)
		{
			int ei = atoi(tok[0]), si = atoi(tok[1]);
			if (ei >= 0 && ei < s_stock.enc_count && si >= 0 && si < s_stock.encounters[ei].squad_count)
			{
				struct of_stock_squad *sq = &s_stock.encounters[ei].squads[si];
				sq->muted = atoi(tok[2]);
				sq->min_count = atoi(tok[3]);
				sq->max_count = atoi(tok[4]);
				sq->respawn_total = atoi(tok[5]);
				snprintf(sq->override_actor_path, sizeof(sq->override_actor_path), "%s", tok[6]);
				snprintf(sq->override_actor_source_map, sizeof(sq->override_actor_source_map), "%s", tok[7]);
				sq->modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_SPAWN|", 12) == 0)
	{
		n = sm_split_pipe(copy + 12, tok, 8);
		if (n >= 7)
		{
			int ei = atoi(tok[0]), si = atoi(tok[1]), ki = atoi(tok[2]);
			if (ei >= 0 && ei < s_stock.enc_count && si >= 0 && si < s_stock.encounters[ei].squad_count &&
				ki >= 0 && ki < s_stock.encounters[ei].squads[si].start_count)
			{
				struct of_stock_start_loc *sl = &s_stock.encounters[ei].squads[si].starts[ki];
				sl->pos[0] = (float)atof(tok[3]); sl->pos[1] = (float)atof(tok[4]); sl->pos[2] = (float)atof(tok[5]);
				sl->facing = (float)atof(tok[6]);
				sl->modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_FP|", 9) == 0)
	{
		n = sm_split_pipe(copy + 9, tok, 6);
		if (n >= 5)
		{
			int ei = atoi(tok[0]), ki = atoi(tok[1]);
			if (ei >= 0 && ei < s_stock.enc_count && ki >= 0 && ki < s_stock.encounters[ei].fire_pos_count)
			{
				struct of_stock_fire_pos *fp = &s_stock.encounters[ei].fire_pos[ki];
				fp->pos[0] = (float)atof(tok[2]); fp->pos[1] = (float)atof(tok[3]); fp->pos[2] = (float)atof(tok[4]);
				fp->modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_CAM|", 10) == 0)
	{
		n = sm_split_pipe(copy + 10, tok, 9);
		if (n >= 8)
		{
			int i = atoi(tok[0]);
			if (i >= 0 && i < s_stock.cam_count)
			{
				struct of_stock_cam_point *c = &s_stock.cam_points[i];
				c->pos[0] = (float)atof(tok[1]); c->pos[1] = (float)atof(tok[2]); c->pos[2] = (float)atof(tok[3]);
				c->yaw = (float)atof(tok[4]); c->pitch = (float)atof(tok[5]); c->roll = (float)atof(tok[6]);
				c->fov_deg = (float)atof(tok[7]);
				c->modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_REC|", 10) == 0)
	{
		n = sm_split_pipe(copy + 10, tok, 4);
		if (n >= 3)
		{
			int i = atoi(tok[0]);
			if (i >= 0 && i < s_stock.rec_count)
			{
				s_stock.rec_anims[i].muted = atoi(tok[1]);
				s_stock.rec_anims[i].replace_route_idx = atoi(tok[2]);
				s_stock.rec_anims[i].modified = 1;
			}
		}
		return 1;
	}
	if (strncmp(copy, "STOCK_SCR|", 10) == 0)
	{
		n = sm_split_pipe(copy + 10, tok, 3);
		if (n >= 2)
		{
			int i = atoi(tok[0]);
			if (i >= 0 && i < s_stock.script_count)
				s_stock.scripts[i].disabled = atoi(tok[1]);
		}
		return 1;
	}
	return 0;
}

/* ---------- Index-Preserving In-Place CE v609 Baker */

int openforge_stock_mission_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char *err_buf,
	size_t err_sz)
{
	uint32_t tag_data_offset;
	uint32_t scnr_foff;
	int i, s, k;

	(void)err_buf; (void)err_sz;
	if (!s_stock.captured || !out || !out->data || !io_tag_data_offset)
		return 1;
	tag_data_offset = *io_tag_data_offset;
	scnr_foff = tag_data_offset + scnr_off;

	/* 1. Trigger Volumes (in-place patch preserving slot indices) */
	{
		int cnt = (int)sm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes));
		uint32_t fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset,
			sm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, trigger_volumes) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x60u <= out->size)
		{
			for (i = 0; i < s_stock.vol_count && i < cnt; i++)
			{
				struct of_stock_trig_vol const *sv = &s_stock.volumes[i];
				uint8_t *eo = out->data + fo + (uint32_t)i * 0x60u;
				if (!sv->modified && !sv->muted) continue;
				sm_w16(eo + 0x00u, 1u); /* oriented */
				if (sv->muted)
				{
					sm_wf32(eo + 0x30u, 1.0f); sm_wf32(eo + 0x34u, 0.0f); sm_wf32(eo + 0x38u, 0.0f);
					sm_wf32(eo + 0x3Cu, 0.0f); sm_wf32(eo + 0x40u, 0.0f); sm_wf32(eo + 0x44u, 1.0f);
					sm_wf32(eo + 0x48u, 0.0f); sm_wf32(eo + 0x4Cu, 0.0f); sm_wf32(eo + 0x50u, -9999.0f);
					sm_wf32(eo + 0x54u, 0.0f); sm_wf32(eo + 0x58u, 0.0f); sm_wf32(eo + 0x5Cu, 0.0f);
				}
				else
				{
					float cy = cosf(sv->yaw), sy = sinf(sv->yaw);
					float fx = cy, fy = sy, lx = -sy, ly = cy;
					float hx = sv->extents[0] * 0.5f;
					float hy = sv->extents[1] * 0.5f;
					float hz = sv->extents[2] * 0.5f;
					sm_wf32(eo + 0x30u, fx); sm_wf32(eo + 0x34u, fy); sm_wf32(eo + 0x38u, 0.0f);
					sm_wf32(eo + 0x3Cu, 0.0f); sm_wf32(eo + 0x40u, 0.0f); sm_wf32(eo + 0x44u, 1.0f);
					sm_wf32(eo + 0x48u, sv->pos[0] - fx * hx - lx * hy);
					sm_wf32(eo + 0x4Cu, sv->pos[1] - fy * hx - ly * hy);
					sm_wf32(eo + 0x50u, sv->pos[2] - hz);
					sm_wf32(eo + 0x54u, sv->extents[0]);
					sm_wf32(eo + 0x58u, sv->extents[1]);
					sm_wf32(eo + 0x5Cu, sv->extents[2]);
				}
			}
		}
	}

	/* 2. Encounters / Squads / Donor Actor Swaps / Starting Locations / Firing Positions */
	for (i = 0; i < s_stock.enc_count; i++)
	{
		struct of_stock_encounter const *se = &s_stock.encounters[i];
		int enc_cnt;
		uint32_t enc_fo;
		for (s = 0; s < se->squad_count; s++)
		{
			struct of_stock_squad const *ss = &se->squads[s];
			int16_t new_pal = -1;
			if (ss->override_actor_path[0])
			{
				int32_t actv_idx = openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off,
					'actv', ss->override_actor_path,
					ss->override_actor_source_map[0] ? ss->override_actor_source_map : NULL,
					0u);
				tag_data_offset = *io_tag_data_offset;
				scnr_foff = tag_data_offset + scnr_off;
				if (actv_idx >= 0)
				{
					new_pal = openforge_cb_ensure_palette_ex(
						out, tag_data_offset, scnr_foff,
						(uint32_t)offsetof(struct scenario, ai_actor_palette),
						16u,
						actv_idx);
				}
			}

			scnr_foff = tag_data_offset + scnr_off;
			enc_cnt = (int)sm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters));
			enc_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset,
				sm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 4u));
			if (i >= enc_cnt || !enc_fo || enc_fo + (uint32_t)enc_cnt * 0xB0u > out->size)
				break;

			{
				uint8_t *ed = out->data + enc_fo + (uint32_t)i * 0xB0u;
				int sq_cnt = (int)sm_rs32(ed + 0x80u);
				uint32_t sq_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset, sm_r32(ed + 0x84u));
				if (s < sq_cnt && sq_fo && sq_fo + (uint32_t)sq_cnt * 0xE8u <= out->size)
				{
					uint8_t *sq = out->data + sq_fo + (uint32_t)s * 0xE8u;
					if (new_pal >= 0)
						sm_w16(sq + 0x20u, (uint16_t)new_pal);
					if (se->muted || ss->muted)
					{
						sm_w16(sq + 0x7Cu, 0u);
						sm_w16(sq + 0x7Eu, 0u);
						sm_w16(sq + 0x88u, 0u);
					}
					else if (ss->modified)
					{
						sm_w16(sq + 0x7Cu, (uint16_t)(ss->min_count > 0 ? ss->min_count : 0));
						sm_w16(sq + 0x7Eu, (uint16_t)(ss->max_count > 0 ? ss->max_count : 0));
						sm_w16(sq + 0x88u, (uint16_t)(ss->respawn_total > 0 ? ss->respawn_total : 0));
					}
					{
						int st_cnt = (int)sm_rs32(sq + 0xD0u);
						uint32_t st_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset, sm_r32(sq + 0xD4u));
						if (st_cnt > 0 && st_fo && st_fo + (uint32_t)st_cnt * 0x1Cu <= out->size)
						{
							for (k = 0; k < ss->start_count && k < st_cnt; k++)
							{
								uint8_t *sl = out->data + st_fo + (uint32_t)k * 0x1Cu;
								if (new_pal >= 0)
									sm_w16(sl + 0x18u, (uint16_t)new_pal);
								if (ss->starts[k].modified)
								{
									sm_wf32(sl + 0x00u, ss->starts[k].pos[0]);
									sm_wf32(sl + 0x04u, ss->starts[k].pos[1]);
									sm_wf32(sl + 0x08u, ss->starts[k].pos[2]);
									sm_wf32(sl + 0x0Cu, ss->starts[k].facing);
								}
							}
						}
					}
				}
			}
		}

		scnr_foff = tag_data_offset + scnr_off;
		enc_cnt = (int)sm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters));
		enc_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset,
			sm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, ai_encounters) + 4u));
		if (i < enc_cnt && enc_fo && enc_fo + (uint32_t)enc_cnt * 0xB0u <= out->size)
		{
			uint8_t *ed = out->data + enc_fo + (uint32_t)i * 0xB0u;
			int fp_cnt = (int)sm_rs32(ed + 0x98u);
			uint32_t fp_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset, sm_r32(ed + 0x9Cu));
			if (se->modified)
				sm_w16(ed + 0x24u, (uint16_t)se->team_index);
			if (fp_cnt > 0 && fp_fo && fp_fo + (uint32_t)fp_cnt * 0x18u <= out->size)
			{
				for (k = 0; k < se->fire_pos_count && k < fp_cnt; k++)
				{
					if (se->fire_pos[k].modified)
					{
						uint8_t *fp = out->data + fp_fo + (uint32_t)k * 0x18u;
						sm_wf32(fp + 0x00u, se->fire_pos[k].pos[0]);
						sm_wf32(fp + 0x04u, se->fire_pos[k].pos[1]);
						sm_wf32(fp + 0x08u, se->fire_pos[k].pos[2]);
					}
				}
			}
		}
	}

	/* 3. Cutscene Camera Points */
	scnr_foff = tag_data_offset + scnr_off;
	{
		int cnt = (int)sm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, cutscene_camera_points));
		uint32_t fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset,
			sm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, cutscene_camera_points) + 4u));
		if (cnt > 0 && fo && fo + (uint32_t)cnt * 0x68u <= out->size)
		{
			for (i = 0; i < s_stock.cam_count && i < cnt; i++)
			{
				struct of_stock_cam_point const *sc = &s_stock.cam_points[i];
				uint8_t *cp = out->data + fo + (uint32_t)i * 0x68u;
				if (!sc->modified) continue;
				sm_wf32(cp + 0x28u, sc->pos[0]);
				sm_wf32(cp + 0x2Cu, sc->pos[1]);
				sm_wf32(cp + 0x30u, sc->pos[2]);
				sm_wf32(cp + 0x34u, sc->yaw);
				sm_wf32(cp + 0x38u, sc->pitch);
				sm_wf32(cp + 0x3Cu, sc->roll);
				sm_wf32(cp + 0x40u, sc->fov_deg * (3.14159265f / 180.0f));
			}
		}
	}

	/* 4. In-Place Recorded Animation Slot Overrides / Mutes */
	{
		struct openforge_mission_state const *ms = openforge_mission_get();
		for (i = 0; i < s_stock.rec_count; i++)
		{
			struct of_stock_rec_anim const *sr = &s_stock.rec_anims[i];
			uint8_t *stream = NULL;
			uint32_t s_sz = 0, st_foff;
			int16_t ticks = 0;
			int rec_cnt;
			uint32_t rec_fo;

			if (!sr->muted && sr->replace_route_idx < 0)
				continue;

			if (sr->muted)
			{
				s_sz = 73u;
				stream = (uint8_t *)calloc(1, s_sz);
				if (stream)
				{
					stream[72] = (uint8_t)(1u << 2); /* OF_PLAYBACK_END, delta=0 */
					ticks = 1;
				}
			}
			else if (ms && sr->replace_route_idx >= 0 && sr->replace_route_idx < OPENFORGE_MAX_DROPSHIP_ROUTES)
			{
				struct openforge_dropship_route const *rt = &ms->routes[sr->replace_route_idx];
				if (rt->active && rt->waypoint_count >= 2)
					ticks = openforge_rec_anim_compile(rt, &stream, &s_sz);
			}

			if (!stream || s_sz == 0 || ticks <= 0)
			{
				if (stream) free(stream);
				continue;
			}

			st_foff = openforge_cb_buf_alloc(out, s_sz, 4u);
			if (!st_foff || !out->data)
			{
				free(stream);
				if (err_buf) snprintf(err_buf, err_sz, "out of tag heap allocating recorded animation");
				return 0;
			}
			scnr_foff = tag_data_offset + scnr_off;
			rec_cnt = (int)sm_rs32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations));
			rec_fo = sm_ce_va_to_foff(out->data, out->size, tag_data_offset,
				sm_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, recorded_animations) + 4u));
			if (st_foff && out->data && i < rec_cnt && rec_fo && rec_fo + (uint32_t)rec_cnt * 0x40u <= out->size)
			{
				uint8_t *eo = out->data + rec_fo + (uint32_t)i * 0x40u;
				memcpy(out->data + st_foff, stream, s_sz);
				eo[0x20u] = 4u;
				eo[0x21u] = 0u;
				eo[0x22u] = 4u;
				sm_w16(eo + 0x24u, (uint16_t)ticks);
				sm_w32(eo + 0x2Cu + 0x00u, s_sz);
				sm_w32(eo + 0x2Cu + 0x0Cu, OF_CE_TAG_BASE + (st_foff - tag_data_offset));
			}
			free(stream);
		}
	}

	return 1;
}
