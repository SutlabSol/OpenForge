/*
 * OPENFORGE_TOOLS.C
 *
 * Symmetry Mode, Multi-Select & .oftpl Prefabs, and
 * Terrain-Conform Procedural Scatter Brush.
 */

#include "cseries.h"
#include "math/real_math.h"
#include "physics/collisions.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_autosave.h"
#include "openforge_tools.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>
__declspec(dllimport) BOOL __stdcall FindClose(HANDLE);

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

extern void platform_translate_path(char const *request, char *buffer, unsigned long size);
extern void openforge_3d_history_note_placed(int32_t live_idx);

static struct openforge_tools_state s_tools;
static int s_tools_init = 0;
static int s_mirror_spawning = 0;
static struct openforge_prefab s_prefabs[OF_TOOLS_MAX_PREFABS];
static int s_prefab_count = 0;
static int s_ghost_prefab_idx = -1;
static float s_ghost_yaw = 0.0f;

static char const *const s_sym_names[OF_SYM_COUNT] = {
	"OFF", "MIRROR X", "MIRROR Y", "RADIAL 180"
};

static void tools_ensure_init(void)
{
	if (s_tools_init) return;
	memset(&s_tools, 0, sizeof(s_tools));
	s_tools.sym_mode = OF_SYM_OFF;
	s_tools.sym_flip_teams = 1;
	s_tools.surface_align_enabled = 0;
	s_tools.array_mode = OF_ARRAY_OFF;
	s_tools.array_count = 6;
	s_tools.array_spacing = 6.0f;
	s_tools.array_face_outward = 1;
	s_tools.scatter_conform = 1;
	s_tools.scatter_rand_yaw = 1;
	s_tools.scatter_radius = 8.0f;
	s_tools.scatter_count = 6;
	s_tools.scatter_scale_min = 0.85f;
	s_tools.scatter_scale_max = 1.25f;
	s_tools.scatter_seed = 0x517CC1B7u;
	s_tools_init = 1;
}

struct openforge_tools_state *openforge_tools_get_mut(void)
{
	tools_ensure_init();
	return &s_tools;
}

struct openforge_tools_state const *openforge_tools_get(void)
{
	tools_ensure_init();
	return &s_tools;
}

void openforge_tools_reset(void)
{
	s_tools_init = 0;
	s_ghost_prefab_idx = -1;
	s_ghost_yaw = 0.0f;
	tools_ensure_init();
}

char const *openforge_tools_sym_name(int mode)
{
	if (mode < 0 || mode >= OF_SYM_COUNT) return "OFF";
	return s_sym_names[mode];
}

int openforge_tools_cycle_symmetry(void)
{
	tools_ensure_init();
	s_tools.sym_mode = (s_tools.sym_mode + 1) % OF_SYM_COUNT;
	forge_set_status("Symmetry: %s", s_sym_names[s_tools.sym_mode]);
	return s_tools.sym_mode;
}

void openforge_tools_set_pivot_here(void)
{
	tools_ensure_init();
	s_tools.sym_pivot[0] = g_forge.cam_x;
	s_tools.sym_pivot[1] = g_forge.cam_y;
	s_tools.sym_pivot[2] = g_forge.cam_z;
	forge_set_status("Symmetry Pivot: (%.1f, %.1f, %.1f)",
		s_tools.sym_pivot[0], s_tools.sym_pivot[1], s_tools.sym_pivot[2]);
}

void openforge_tools_reset_pivot(void)
{
	tools_ensure_init();
	s_tools.sym_pivot[0] = 0.0f;
	s_tools.sym_pivot[1] = 0.0f;
	s_tools.sym_pivot[2] = 0.0f;
	forge_set_status("Symmetry Pivot Reset (0, 0, 0)");
}

void openforge_tools_compute_mirror(
	int sym_mode,
	float const pivot[3],
	int flip_teams,
	float x, float y, float z,
	float yaw, float pitch, float roll,
	int16_t team,
	struct openforge_sym_transform *out)
{
	float px = pivot ? pivot[0] : 0.0f;
	float py = pivot ? pivot[1] : 0.0f;
	float pi = 3.14159265f;

	if (!out) return;
	out->x = x; out->y = y; out->z = z;
	out->yaw = yaw; out->pitch = pitch; out->roll = roll;
	out->team = team;

	if (sym_mode == OF_SYM_MIRROR_X)
	{
		out->x = 2.0f * px - x;
		out->yaw = pi - yaw;
		out->roll = -roll;
	}
	else if (sym_mode == OF_SYM_MIRROR_Y)
	{
		out->y = 2.0f * py - y;
		out->yaw = -yaw;
		out->roll = -roll;
	}
	else if (sym_mode == OF_SYM_RADIAL_180)
	{
		out->x = 2.0f * px - x;
		out->y = 2.0f * py - y;
		out->yaw = yaw + pi;
	}

	while (out->yaw > pi) out->yaw -= 2.0f * pi;
	while (out->yaw < -pi) out->yaw += 2.0f * pi;

	if (flip_teams && sym_mode != OF_SYM_OFF)
	{
		if (team == 0) out->team = 1;
		else if (team == 1) out->team = 0;
	}
}

void openforge_tools_on_object_placed(int32_t live_idx)
{
	struct forge_live_instance const *inst;
	struct openforge_sym_transform mir;
	int32_t spawned;

	tools_ensure_init();
	if (s_tools.sym_mode == OF_SYM_OFF || s_mirror_spawning)
		return;
	if (live_idx < 0 || live_idx >= g_forge.live_instance_count)
		return;
	inst = &g_forge.live_instances[live_idx];
	if (!inst->active || !inst->tag_path[0])
		return;

	openforge_tools_compute_mirror(
		s_tools.sym_mode,
		s_tools.sym_pivot,
		s_tools.sym_flip_teams,
		inst->x, inst->y, inst->z,
		inst->yaw, inst->pitch, inst->roll,
		inst->team_designator,
		&mir);

	s_mirror_spawning = 1;
	g_forge_next_spawn_scale = inst->scale;
	g_forge_next_spawn_always = inst->always_spawn;
	spawned = forge_3d_spawn_object_at(
		inst->group_tag,
		inst->tag_path,
		inst->source_cache_id,
		mir.x, mir.y, mir.z,
		mir.yaw, mir.pitch, mir.roll,
		mir.team,
		1);
	g_forge_next_spawn_scale = 0.0f;
	g_forge_next_spawn_always = 0;
	s_mirror_spawning = 0;

	if (spawned >= 0)
	{
		openforge_3d_history_note_placed(spawned);
		s_tools.mirror_count_session++;
	}
}

/* ---------- Multi-select group */

void openforge_tools_multiselect_clear(void)
{
	tools_ensure_init();
	s_tools.selected_count = 0;
}

int openforge_tools_multiselect_contains(int32_t live_idx)
{
	int i;
	tools_ensure_init();
	for (i = 0; i < s_tools.selected_count; i++)
		if (s_tools.selected[i] == live_idx) return 1;
	return 0;
}

int openforge_tools_multiselect_toggle(int32_t live_idx)
{
	int i;
	tools_ensure_init();
	if (live_idx < 0 || live_idx >= g_forge.live_instance_count || !g_forge.live_instances[live_idx].active)
		return 0;
	for (i = 0; i < s_tools.selected_count; i++)
	{
		if (s_tools.selected[i] == live_idx)
		{
			int j;
			for (j = i + 1; j < s_tools.selected_count; j++)
				s_tools.selected[j - 1] = s_tools.selected[j];
			s_tools.selected_count--;
			forge_set_status("Multi-Select: %d objects", s_tools.selected_count);
			return 0;
		}
	}
	if (s_tools.selected_count >= OF_TOOLS_MAX_MULTISELECT)
		return 0;
	s_tools.selected[s_tools.selected_count++] = live_idx;
	forge_set_status("Multi-Select: %d objects", s_tools.selected_count);
	return 1;
}

int openforge_tools_multiselect_count(void)
{
	int i, valid = 0;
	tools_ensure_init();
	for (i = 0; i < s_tools.selected_count; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count && g_forge.live_instances[idx].active)
			valid++;
	}
	return valid;
}

int openforge_tools_multiselect_move_group(float dx, float dy, float dz, float dyaw)
{
	int i, moved = 0;
	float cx = 0.0f, cy = 0.0f;
	float c = cosf(dyaw), s = sinf(dyaw);
	tools_ensure_init();

	for (i = 0; i < s_tools.selected_count; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count &&
			g_forge.live_instances[idx].active && !g_forge.live_instances[idx].locked)
		{
			cx += g_forge.live_instances[idx].x;
			cy += g_forge.live_instances[idx].y;
			moved++;
		}
	}
	if (moved == 0) return 0;
	cx /= (float)moved;
	cy /= (float)moved;

	openforge_3d_history_begin_group();
	for (i = 0; i < s_tools.selected_count; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count &&
			g_forge.live_instances[idx].active && !g_forge.live_instances[idx].locked)
		{
			struct forge_live_instance const *inst = &g_forge.live_instances[idx];
			float rx = inst->x - cx;
			float ry = inst->y - cy;
			float nx = cx + (rx * c - ry * s) + dx;
			float ny = cy + (rx * s + ry * c) + dy;
			float nz = inst->z + dz;
			openforge_3d_move_instance_undoable(idx, nx, ny, nz, inst->yaw + dyaw, inst->pitch, inst->roll);
		}
	}
	openforge_3d_history_end_group();
	return moved;
}

int openforge_tools_multiselect_delete_group(void)
{
	int i, deleted = 0;
	tools_ensure_init();
	openforge_3d_history_begin_group();
	for (i = 0; i < s_tools.selected_count; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count &&
			g_forge.live_instances[idx].active && !g_forge.live_instances[idx].locked)
		{
			forge_3d_delete_instance(idx, 1);
			deleted++;
		}
	}
	openforge_3d_history_end_group();
	s_tools.selected_count = 0;
	return deleted;
}

int openforge_tools_multiselect_bounds(float out_min[3], float out_max[3], float out_center[3])
{
	int i, count = 0;
	float bmin[3], bmax[3];
	tools_ensure_init();
	bmin[0] = bmin[1] = bmin[2] = 0.0f;
	bmax[0] = bmax[1] = bmax[2] = 0.0f;
	for (i = 0; i < s_tools.selected_count; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count && g_forge.live_instances[idx].active)
		{
			struct forge_live_instance const *inst = &g_forge.live_instances[idx];
			if (count == 0)
			{
				bmin[0] = bmax[0] = inst->x;
				bmin[1] = bmax[1] = inst->y;
				bmin[2] = bmax[2] = inst->z;
			}
			else
			{
				if (inst->x < bmin[0]) bmin[0] = inst->x;
				if (inst->y < bmin[1]) bmin[1] = inst->y;
				if (inst->z < bmin[2]) bmin[2] = inst->z;
				if (inst->x > bmax[0]) bmax[0] = inst->x;
				if (inst->y > bmax[1]) bmax[1] = inst->y;
				if (inst->z > bmax[2]) bmax[2] = inst->z;
			}
			count++;
		}
	}
	if (count == 0)
		return 0;
	if (out_min) { out_min[0] = bmin[0]; out_min[1] = bmin[1]; out_min[2] = bmin[2]; }
	if (out_max) { out_max[0] = bmax[0]; out_max[1] = bmax[1]; out_max[2] = bmax[2]; }
	if (out_center)
	{
		out_center[0] = (bmin[0] + bmax[0]) * 0.5f;
		out_center[1] = (bmin[1] + bmax[1]) * 0.5f;
		out_center[2] = (bmin[2] + bmax[2]) * 0.5f;
	}
	return count;
}

int openforge_tools_multiselect_duplicate_group(float dx, float dy, float dz)
{
	int32_t new_sel[OF_TOOLS_MAX_MULTISELECT];
	int new_cnt = 0;
	int i;
	tools_ensure_init();
	if (s_tools.selected_count <= 0)
		return 0;
	openforge_3d_history_begin_group();
	for (i = 0; i < s_tools.selected_count && new_cnt < OF_TOOLS_MAX_MULTISELECT; i++)
	{
		int32_t idx = s_tools.selected[i];
		if (idx >= 0 && idx < g_forge.live_instance_count && g_forge.live_instances[idx].active)
		{
			struct forge_live_instance const *inst = &g_forge.live_instances[idx];
			int32_t ni;
			g_forge_next_spawn_scale = inst->scale;
			s_mirror_spawning = 1;
			ni = forge_3d_spawn_object_at(
				inst->group_tag, inst->tag_path, inst->source_cache_id,
				inst->x + dx, inst->y + dy, inst->z + dz,
				inst->yaw, inst->pitch, inst->roll, inst->team_designator, 1);
			s_mirror_spawning = 0;
			g_forge_next_spawn_scale = 0.0f;
			if (ni >= 0)
			{
				openforge_3d_history_note_placed(ni);
				new_sel[new_cnt++] = ni;
			}
		}
	}
	openforge_3d_history_end_group();
	if (new_cnt > 0)
	{
		memcpy(s_tools.selected, new_sel, (size_t)new_cnt * sizeof(new_sel[0]));
		s_tools.selected_count = new_cnt;
		forge_set_status("Duplicated %d selected objects", new_cnt);
	}
	return new_cnt;
}

void openforge_tools_prefab_ghost_set(int prefab_index)
{
	tools_ensure_init();
	if (prefab_index < 0 || prefab_index >= s_prefab_count || !s_prefabs[prefab_index].active)
		s_ghost_prefab_idx = -1;
	else
		s_ghost_prefab_idx = prefab_index;
}

int openforge_tools_prefab_ghost_index(void)
{
	if (s_ghost_prefab_idx < 0 || s_ghost_prefab_idx >= s_prefab_count || !s_prefabs[s_ghost_prefab_idx].active)
		return -1;
	return s_ghost_prefab_idx;
}

void openforge_tools_prefab_ghost_set_yaw(float yaw)
{
	s_ghost_yaw = yaw;
}

float openforge_tools_prefab_ghost_yaw(void)
{
	return s_ghost_yaw;
}

int openforge_tools_prefab_ghost_stamp_at(float ox, float oy, float oz)
{
	int idx = openforge_tools_prefab_ghost_index();
	if (idx < 0)
		return 0;
	return openforge_tools_stamp_prefab(idx, ox, oy, oz, s_ghost_yaw);
}

/* ---------- Prefabs (.oftpl) */

static void tools_fourcc_str(uint32_t g, char out[5])
{
	out[0] = (char)((g >> 24) & 0xFFu);
	out[1] = (char)((g >> 16) & 0xFFu);
	out[2] = (char)((g >> 8) & 0xFFu);
	out[3] = (char)(g & 0xFFu);
	out[4] = '\0';
}

static uint32_t tools_str_fourcc(char const *s)
{
	if (!s || strlen(s) < 4) return 'scen';
	return ((uint32_t)(unsigned char)s[0] << 24) |
		   ((uint32_t)(unsigned char)s[1] << 16) |
		   ((uint32_t)(unsigned char)s[2] << 8) |
		   (uint32_t)(unsigned char)s[3];
}

int openforge_tools_save_prefab_to_file(
	char const *prefab_name,
	char const *dst_file_opt,
	struct openforge_prefab_item const *items_opt,
	int item_count_opt,
	char *out_path,
	size_t out_sz,
	char *err_buf,
	size_t err_sz)
{
	char const *pname = (prefab_name && prefab_name[0]) ? prefab_name : "prefab_group";
	char slug[48];
	char full_path[540];
	struct openforge_prefab_item local_items[OF_TOOLS_MAX_PREFAB_ITEMS];
	int cnt = 0;
	int i;
	FILE *f;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	tools_ensure_init();

	if (items_opt && item_count_opt > 0)
	{
		cnt = item_count_opt > OF_TOOLS_MAX_PREFAB_ITEMS ? OF_TOOLS_MAX_PREFAB_ITEMS : item_count_opt;
		memcpy(local_items, items_opt, (size_t)cnt * sizeof(local_items[0]));
	}
	else
	{
		float cx = 0.0f, cy = 0.0f, cz = 0.0f;
		int src_cnt = s_tools.selected_count;
		int32_t fallback_arr[1];
		int32_t const *src_idx = s_tools.selected;

		if (src_cnt == 0 && g_forge.grabbed_live_index >= 0)
		{
			fallback_arr[0] = g_forge.grabbed_live_index;
			src_idx = fallback_arr;
			src_cnt = 1;
		}
		if (src_cnt == 0)
		{
			if (err_buf) snprintf(err_buf, err_sz, "no objects selected ([M] or grab an item)");
			return 0;
		}
		for (i = 0; i < src_cnt; i++)
		{
			int32_t idx = src_idx[i];
			if (idx >= 0 && idx < g_forge.live_instance_count && g_forge.live_instances[idx].active)
			{
				cx += g_forge.live_instances[idx].x;
				cy += g_forge.live_instances[idx].y;
				cz += g_forge.live_instances[idx].z;
				cnt++;
			}
		}
		if (cnt == 0) return 0;
		cx /= (float)cnt; cy /= (float)cnt; cz /= (float)cnt;

		cnt = 0;
		for (i = 0; i < src_cnt && cnt < OF_TOOLS_MAX_PREFAB_ITEMS; i++)
		{
			int32_t idx = src_idx[i];
			struct forge_live_instance const *inst;
			if (idx < 0 || idx >= g_forge.live_instance_count || !g_forge.live_instances[idx].active)
				continue;
			inst = &g_forge.live_instances[idx];
			memset(&local_items[cnt], 0, sizeof(local_items[cnt]));
			local_items[cnt].group_tag = inst->group_tag;
			snprintf(local_items[cnt].tag_path, sizeof(local_items[cnt].tag_path), "%s", inst->tag_path);
			local_items[cnt].dx = inst->x - cx;
			local_items[cnt].dy = inst->y - cy;
			local_items[cnt].dz = inst->z - cz;
			local_items[cnt].yaw = inst->yaw;
			local_items[cnt].pitch = inst->pitch;
			local_items[cnt].roll = inst->roll;
			local_items[cnt].scale = inst->scale > 0.0f ? inst->scale : 1.0f;
			local_items[cnt].team = inst->team_designator;
			cnt++;
		}
	}

	for (i = 0; pname[i] && i < 40; i++)
		slug[i] = isalnum((unsigned char)pname[i]) ? (char)tolower((unsigned char)pname[i]) : '_';
	slug[i] = '\0';

	if (dst_file_opt && dst_file_opt[0])
	{
		snprintf(full_path, sizeof(full_path), "%s", dst_file_opt);
	}
	else
	{
		char base_dir[512], tmpl_dir[512];
		platform_translate_path("d:\\OpenForge", base_dir, (unsigned long)sizeof(base_dir));
		platform_translate_path("d:\\OpenForge\\templates", tmpl_dir, (unsigned long)sizeof(tmpl_dir));
		CreateDirectoryA(base_dir, NULL);
		CreateDirectoryA(tmpl_dir, NULL);
		snprintf(full_path, sizeof(full_path), "%s\\%s.oftpl", tmpl_dir, slug);
	}

	f = fopen(full_path, "wb");
	if (!f)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot write %s", full_path);
		return 0;
	}
	fprintf(f, "OFTPL 1 %s %d\n", pname, cnt);
	for (i = 0; i < cnt; i++)
	{
		char fc[5];
		tools_fourcc_str(local_items[i].group_tag, fc);
		fprintf(f, "ITEM|%s|%s|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%d\n",
			fc,
			local_items[i].tag_path,
			local_items[i].dx, local_items[i].dy, local_items[i].dz,
			local_items[i].yaw, local_items[i].pitch, local_items[i].roll,
			local_items[i].scale > 0.0f ? local_items[i].scale : 1.0f,
			(int)local_items[i].team);
	}
	fclose(f);
	if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", full_path);
	return 1;
}

int openforge_tools_load_prefab_file(char const *file_path, struct openforge_prefab *out, char *err_buf, size_t err_sz)
{
	FILE *f;
	char line[512];
	int declared = 0;

	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!file_path || !out) return 0;
	memset(out, 0, sizeof(*out));
	snprintf(out->file_path, sizeof(out->file_path), "%s", file_path);

	f = fopen(file_path, "rb");
	if (!f)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot open %s", file_path);
		return 0;
	}
	if (!fgets(line, sizeof(line), f) || strncmp(line, "OFTPL ", 6) != 0)
	{
		fclose(f);
		if (err_buf) snprintf(err_buf, err_sz, "invalid OFTPL header");
		return 0;
	}
	if (sscanf(line + 6, "%*d %63s %d", out->name, &declared) < 1)
		snprintf(out->name, sizeof(out->name), "Prefab");

	while (fgets(line, sizeof(line), f) && out->item_count < OF_TOOLS_MAX_PREFAB_ITEMS)
	{
		char fc[8] = "";
		char tpath[256] = "";
		float dx = 0, dy = 0, dz = 0, y = 0, p = 0, r = 0, sc = 1.0f;
		int tm = 0;
		if (strncmp(line, "ITEM|", 5) != 0) continue;
		if (sscanf(line + 5, "%7[^|]|%255[^|]|%f|%f|%f|%f|%f|%f|%f|%d",
				fc, tpath, &dx, &dy, &dz, &y, &p, &r, &sc, &tm) >= 9)
		{
			struct openforge_prefab_item *it = &out->items[out->item_count++];
			it->group_tag = tools_str_fourcc(fc);
			snprintf(it->tag_path, sizeof(it->tag_path), "%s", tpath);
			it->dx = dx; it->dy = dy; it->dz = dz;
			it->yaw = y; it->pitch = p; it->roll = r;
			it->scale = (sc >= 0.05f && sc <= 10.0f) ? sc : 1.0f;
			it->team = (int16_t)tm;
		}
	}
	fclose(f);
	out->active = (out->item_count > 0);
	return out->active;
}

void openforge_tools_scan_prefabs(void)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char base_dir[512], tmpl_dir[512], pat[540];
	s_prefab_count = 0;
	platform_translate_path("d:\\OpenForge", base_dir, (unsigned long)sizeof(base_dir));
	platform_translate_path("d:\\OpenForge\\templates", tmpl_dir, (unsigned long)sizeof(tmpl_dir));
	CreateDirectoryA(base_dir, NULL);
	CreateDirectoryA(tmpl_dir, NULL);
	snprintf(pat, sizeof(pat), "%s\\*.oftpl", tmpl_dir);
	h = FindFirstFileA(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && s_prefab_count < OF_TOOLS_MAX_PREFABS)
		{
			char full[560], err[64];
			snprintf(full, sizeof(full), "%s\\%s", tmpl_dir, fd.cFileName);
			if (openforge_tools_load_prefab_file(full, &s_prefabs[s_prefab_count], err, sizeof(err)))
				s_prefab_count++;
		}
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

int openforge_tools_prefab_count(void) { return s_prefab_count; }

struct openforge_prefab const *openforge_tools_prefab_get(int index)
{
	if (index < 0 || index >= s_prefab_count) return NULL;
	return &s_prefabs[index];
}

int openforge_tools_stamp_prefab(int prefab_index, float ox, float oy, float oz, float base_yaw)
{
	struct openforge_prefab const *pf = openforge_tools_prefab_get(prefab_index);
	float c = cosf(base_yaw), s = sinf(base_yaw);
	int i, spawned = 0;
	if (!pf || !pf->active) return 0;

	openforge_tools_multiselect_clear();
	openforge_3d_history_begin_group();
	for (i = 0; i < pf->item_count; i++)
	{
		struct openforge_prefab_item const *it = &pf->items[i];
		float wx = ox + (it->dx * c - it->dy * s);
		float wy = oy + (it->dx * s + it->dy * c);
		float wz = oz + it->dz;
		int32_t live_idx;
		g_forge_next_spawn_scale = it->scale;
		live_idx = forge_3d_spawn_object_at(
			it->group_tag, it->tag_path, 1,
			wx, wy, wz, it->yaw + base_yaw, it->pitch, it->roll, it->team, 1);
		g_forge_next_spawn_scale = 0.0f;
		if (live_idx >= 0)
		{
			openforge_3d_history_note_placed(live_idx);
			openforge_tools_multiselect_toggle(live_idx);
			spawned++;
		}
	}
	openforge_3d_history_end_group();
	forge_set_status("Stamped Prefab '%s' (%d items)", pf->name, spawned);
	return spawned;
}

/* ---------- Terrain-Conform & Procedural Scatter Brush */

int openforge_tools_conform_to_terrain(float x, float y, float z, float yaw, float *out_z, float *out_pitch, float *out_roll)
{
	real_point3d orig;
	real_vector3d dir;
	struct collision_result cr;
	unsigned long flags = FLAG(_collision_test_front_facing_surfaces_bit) | FLAG(_collision_test_structure_bit);
	float fx, fy, nx, ny, p_val, r_val;

	if (out_z) *out_z = z;
	if (out_pitch) *out_pitch = 0.0f;
	if (out_roll) *out_roll = 0.0f;

	orig.x = x; orig.y = y; orig.z = z + 8.0f;
	dir.i = 0.0f; dir.j = 0.0f; dir.k = -48.0f;
	if (!collision_test_vector(flags, &orig, &dir, NONE, &cr))
		return 0;

	if (out_z) *out_z = cr.point.z;
	nx = cr.plane.n.i; ny = cr.plane.n.j;
	fx = cosf(yaw); fy = sinf(yaw);
	p_val = fx * nx + fy * ny;
	r_val = -fy * nx + fx * ny;
	if (p_val > 0.75f) p_val = 0.75f;
	if (p_val < -0.75f) p_val = -0.75f;
	if (r_val > 0.75f) r_val = 0.75f;
	if (r_val < -0.75f) r_val = -0.75f;
	if (out_pitch) *out_pitch = -asinf(p_val);
	if (out_roll) *out_roll = asinf(r_val);
	return 1;
}

static float tools_rand01(uint32_t *state)
{
	*state = (*state * 1664525u) + 1013904223u;
	return (float)((*state >> 8) & 0xFFFFu) / 65535.0f;
}

int openforge_tools_scatter_burst_aim(void)
{
	uint32_t group_tag = 'scen';
	char tag_path[256] = "";
	uint8_t scid = 1;
	float cx, cy, cz;
	int i, placed = 0;

	tools_ensure_init();
	if (g_forge.live_instance_count + s_tools.scatter_count >= FORGE_MAX_LIVE_INSTANCES - 16)
	{
		forge_set_status("Scatter aborted: near 2048/4096 object budget limit");
		return 0;
	}

	/* Source tag from grabbed object, hovered object, or current palette cursor */
	if (g_forge.grabbed_live_index >= 0 && g_forge.grabbed_live_index < g_forge.live_instance_count)
	{
		struct forge_live_instance const *li = &g_forge.live_instances[g_forge.grabbed_live_index];
		group_tag = li->group_tag;
		snprintf(tag_path, sizeof(tag_path), "%s", li->tag_path);
		scid = li->source_cache_id;
	}
	else if (g_forge.hovered_live_index >= 0 && g_forge.hovered_live_index < g_forge.live_instance_count)
	{
		struct forge_live_instance const *li = &g_forge.live_instances[g_forge.hovered_live_index];
		group_tag = li->group_tag;
		snprintf(tag_path, sizeof(tag_path), "%s", li->tag_path);
		scid = li->source_cache_id;
	}
	else
	{
		for (i = 0; i < g_forge.catalog_count; i++)
		{
			if (g_forge.catalog[i].group_tag == 'scen' && g_forge.catalog[i].tag_path[0])
			{
				group_tag = g_forge.catalog[i].group_tag;
				snprintf(tag_path, sizeof(tag_path), "%s", g_forge.catalog[i].tag_path);
				scid = g_forge.catalog[i].source_cache_id;
				break;
			}
		}
	}
	if (!tag_path[0])
	{
		forge_set_status("Scatter: point at or hold a scenery/prop first");
		return 0;
	}

	if (g_forge.ray_hit_valid)
	{
		cx = g_forge.ray_hit_x; cy = g_forge.ray_hit_y; cz = g_forge.ray_hit_z;
	}
	else
	{
		cx = g_forge.cam_x + cosf(g_forge.cam_yaw) * 6.0f;
		cy = g_forge.cam_y + sinf(g_forge.cam_yaw) * 6.0f;
		cz = g_forge.cam_z;
	}

	openforge_3d_history_begin_group();
	for (i = 0; i < s_tools.scatter_count; i++)
	{
		float ang = tools_rand01(&s_tools.scatter_seed) * 6.2831853f;
		float rad = sqrtf(tools_rand01(&s_tools.scatter_seed)) * s_tools.scatter_radius;
		float wx = cx + cosf(ang) * rad;
		float wy = cy + sinf(ang) * rad;
		float wz = cz, pitch = 0.0f, roll = 0.0f;
		float yaw = s_tools.scatter_rand_yaw ? (tools_rand01(&s_tools.scatter_seed) * 6.2831853f) : 0.0f;
		float sc = s_tools.scatter_scale_min +
			tools_rand01(&s_tools.scatter_seed) * (s_tools.scatter_scale_max - s_tools.scatter_scale_min);
		int32_t live_idx;

		if (s_tools.scatter_conform)
			openforge_tools_conform_to_terrain(wx, wy, cz, yaw, &wz, &pitch, &roll);

		g_forge_next_spawn_scale = sc;
		s_mirror_spawning = 1;
		live_idx = forge_3d_spawn_object_at(group_tag, tag_path, scid, wx, wy, wz, yaw, pitch, roll, 0, 1);
		s_mirror_spawning = 0;
		g_forge_next_spawn_scale = 0.0f;
		if (live_idx >= 0)
		{
			openforge_3d_history_note_placed(live_idx);
			placed++;
		}
	}
	openforge_3d_history_end_group();
	if (placed > 0)
		openforge_autosave_mark_dirty();
	forge_set_status("Scattered %d x '%s' (r=%.1f)", placed, tag_path, s_tools.scatter_radius);
	return placed;
}

/* ---------- Array Duplicate (Linear & Radial Ring) */

static char const *const s_array_mode_names[OF_ARRAY_COUNT] = {
	"OFF", "LINEAR", "RADIAL RING"
};

char const *openforge_tools_array_mode_name(int mode)
{
	if (mode < 0 || mode >= OF_ARRAY_COUNT)
		return "OFF";
	return s_array_mode_names[mode];
}

int openforge_tools_compute_array_transforms(
	int mode,
	int count,
	float spacing_or_radius,
	int face_outward,
	float ox, float oy, float oz,
	float oyaw, float opitch, float oroll,
	struct openforge_array_transform *out,
	int max_out)
{
	int i, n;
	float pi2 = 6.283185307f;
	if (!out || max_out <= 0 || mode == OF_ARRAY_OFF)
		return 0;
	if (count < 1) count = 1;
	if (count > 32) count = 32;
	if (spacing_or_radius < 0.25f) spacing_or_radius = 0.25f;
	n = (count < max_out) ? count : max_out;

	if (mode == OF_ARRAY_LINEAR)
	{
		float fx = cosf(oyaw);
		float fy = sinf(oyaw);
		for (i = 0; i < n; i++)
		{
			float dist = spacing_or_radius * (float)(i + 1);
			out[i].x = ox + fx * dist;
			out[i].y = oy + fy * dist;
			out[i].z = oz;
			out[i].yaw = oyaw;
			out[i].pitch = opitch;
			out[i].roll = oroll;
		}
		return n;
	}
	else if (mode == OF_ARRAY_RADIAL_RING)
	{
		for (i = 0; i < n; i++)
		{
			float theta = oyaw + pi2 * ((float)i / (float)n);
			out[i].x = ox + cosf(theta) * spacing_or_radius;
			out[i].y = oy + sinf(theta) * spacing_or_radius;
			out[i].z = oz;
			out[i].yaw = face_outward ? theta : oyaw;
			out[i].pitch = opitch;
			out[i].roll = oroll;
		}
		return n;
	}
	return 0;
}

int openforge_tools_execute_array_duplicate(void)
{
	int32_t src_idx;
	struct forge_live_instance const *src;
	struct openforge_array_transform xforms[32];
	int n, i, spawned = 0;
	uint32_t group_tag;
	char tag_path[256];
	uint8_t scid;
	int16_t team;
	float scale;

	tools_ensure_init();
	if (s_tools.array_mode == OF_ARRAY_OFF)
	{
		forge_set_status("Array Duplicate is OFF — pick LINEAR or RADIAL RING");
		return 0;
	}
	src_idx = (g_forge.grabbed_live_index >= 0) ? g_forge.grabbed_live_index : g_forge.hovered_live_index;
	if (src_idx < 0 || src_idx >= g_forge.live_instance_count || !g_forge.live_instances[src_idx].active)
	{
		forge_set_status("Array Duplicate: point at or hold an object first");
		return 0;
	}
	src = &g_forge.live_instances[src_idx];
	if (src->group_tag == FORGE_GROUP_EVENT || src->group_tag == FORGE_GROUP_EVENT_CHILD)
	{
		forge_set_status("Array Duplicate: use [C] Copy for Event markers");
		return 0;
	}
	n = openforge_tools_compute_array_transforms(
		s_tools.array_mode, s_tools.array_count, s_tools.array_spacing, s_tools.array_face_outward,
		src->x, src->y, src->z, src->yaw, src->pitch, src->roll, xforms, 32);
	if (n <= 0)
		return 0;
	if (g_forge.live_instance_count + n >= FORGE_MAX_LIVE_INSTANCES - 16)
	{
		forge_set_status("Array aborted: near object budget limit");
		return 0;
	}

	group_tag = src->group_tag;
	snprintf(tag_path, sizeof(tag_path), "%s", src->tag_path);
	scid = src->source_cache_id;
	team = src->team_designator;
	scale = src->scale;

	openforge_3d_history_begin_group();
	for (i = 0; i < n; i++)
	{
		float wx = xforms[i].x;
		float wy = xforms[i].y;
		float wz = xforms[i].z;
		float wp = xforms[i].pitch;
		float wr = xforms[i].roll;
		int32_t ni;
		if (s_tools.surface_align_enabled)
			openforge_tools_conform_to_terrain(wx, wy, wz, xforms[i].yaw, &wz, &wp, &wr);
		g_forge_next_spawn_scale = scale;
		s_mirror_spawning = 1;
		ni = forge_3d_spawn_object_at(group_tag, tag_path, scid, wx, wy, wz, xforms[i].yaw, wp, wr, team, 1);
		s_mirror_spawning = 0;
		g_forge_next_spawn_scale = 0.0f;
		if (ni >= 0)
		{
			openforge_3d_history_note_placed(ni);
			spawned++;
		}
	}
	openforge_3d_history_end_group();
	if (spawned > 0)
		openforge_autosave_mark_dirty();
	forge_set_status("Array spawned %d x %s (%s)", spawned, tag_path, openforge_tools_array_mode_name(s_tools.array_mode));
	return spawned;
}
