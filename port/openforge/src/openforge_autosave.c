/*
 * OPENFORGE_AUTOSAVE.C
 *
 * Rolling configurable .ofproj Autosave (atomic temp-then-rename, dirty-flag
 * gated, per-map sanitized backup folders + legacy fallback) and Halo CE
 * Crash Recovery Modal.
 */

#include "openforge_autosave.h"

#ifndef OPENFORGE_AUTOSAVE_HARNESS
#include "cseries.h"
#include "openforge_engine.h"
#include "openforge_baker.h"
#include "openforge_debug.h"
#include "openforge_events.h"
#include "openforge_variants.h"
#include "openforge_packs.h"
#include "openforge_ui_panels.h"
#include <direct.h>
#include <xtl.h>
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
#ifdef _WIN32
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
#ifndef MOVEFILE_REPLACE_EXISTING
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#endif
#endif
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------- Pure C89 Helpers (Harness-Testable) */

void openforge_autosave_sanitize_map_name(char const *in_name, char *out_name, size_t out_cap)
{
	char const *p = in_name ? in_name : "";
	char const *sl;
	size_t w = 0, i;
	if (!out_name || out_cap == 0)
		return;
	while ((sl = strpbrk(p, "\\/")) != NULL)
		p = sl + 1;
	for (i = 0; p[i] && w + 1 < out_cap; i++)
	{
		unsigned char c = (unsigned char)p[i];
		if (isalnum(c) || c == '_' || c == '-')
			out_name[w++] = (char)tolower(c);
		else if (c == ' ' || c == '.')
		{
			if (p[i] == '.' && p[i + 1] == '.')
			{
				i++;
				continue;
			}
			out_name[w++] = '_';
		}
	}
	while (w > 0 && (out_name[w - 1] == '_' || out_name[w - 1] == '.'))
		w--;
	out_name[w] = '\0';
	if (w == 0)
		snprintf(out_name, out_cap, "unnamed_map");
}

int openforge_autosave_next_slot(int current_slot, int max_slots)
{
	if (max_slots < 1) max_slots = 1;
	if (max_slots > OF_AUTOSAVE_MAX_SLOTS) max_slots = OF_AUTOSAVE_MAX_SLOTS;
	if (current_slot < 0) return 0;
	return (current_slot + 1) % max_slots;
}

int openforge_autosave_parse_meta_line(char const *line, struct of_autosave_snapshot *out)
{
	long long ts = 0;
	int objs = 0, evs = 0, tags = 0;
	char map_nm[128] = "";
	if (!line || !out || strncmp(line, "AUTOSAVE_META|", 14) != 0)
		return 0;
	if (sscanf(line + 14, "%lld|%d|%d|%d|%127[^\r\n]", &ts, &objs, &evs, &tags, map_nm) >= 4)
	{
		out->timestamp_utc = ts;
		out->object_count = objs;
		out->event_count = evs;
		out->injected_tag_count = tags;
		if (map_nm[0])
			snprintf(out->map_name, sizeof(out->map_name), "%s", map_nm);
		return 1;
	}
	return 0;
}

void openforge_autosave_format_age(long long snap_utc, long long now_utc, char *out, size_t out_cap)
{
	long long delta;
	if (!out || out_cap == 0)
		return;
	if (snap_utc <= 0 || now_utc < snap_utc)
	{
		snprintf(out, out_cap, "RECENT");
		return;
	}
	delta = now_utc - snap_utc;
	if (delta < 60)
		snprintf(out, out_cap, "%llds AGO", delta);
	else if (delta < 3600)
		snprintf(out, out_cap, "%lldm AGO", delta / 60);
	else
		snprintf(out, out_cap, "%lldh AGO", delta / 3600);
}

#ifndef OPENFORGE_AUTOSAVE_HARNESS

/* ---------- Runtime State & Config Helpers */

extern int config_boolean(char const *name);
extern long config_integer(char const *name);
extern int openforge_test_mode_active(void);
struct scenario;
extern struct scenario *global_scenario_try_and_get(void);
extern void platform_translate_path(char const *request, char *buffer, unsigned long size);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void openforge_ui_draw_str_box_vcenter(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern int openforge_baker_write_ofproj_path(
	char const *proj_path,
	char const *src_map_path,
	char const *output_map_name,
	struct forge_scenario_edit_state const *edits);

static float s_as_accum_s = 0.0f;
static int s_as_slot = 0;
static int s_as_lock_set = 0;
static uint32_t s_as_dirty_gen = 0;
static uint32_t s_as_saved_gen = 0;
static uint32_t s_as_seq = 0;
static long long s_as_last_save_utc = 0;

static struct of_autosave_snapshot s_rec_snaps[OF_AUTOSAVE_MAX_SLOTS];
static int s_rec_snap_count = 0;
static int s_rec_cursor = 0;
static int s_rec_scroll = 0;
static char s_rec_folder_display[160] = "OpenForge\\backups\\";

static int as_cfg_enabled(void)
{
	return config_boolean("forge.autosave_enabled") != 0;
}

static int as_cfg_interval_sec(void)
{
	long v = config_integer("forge.autosave_interval_sec");
	if (v < 30) v = 30;
	if (v > 3600) v = 3600;
	return (int)v;
}

static int as_cfg_slots(void)
{
	long v = config_integer("forge.autosave_slots");
	if (v < 1) v = 1;
	if (v > OF_AUTOSAVE_MAX_SLOTS) v = OF_AUTOSAVE_MAX_SLOTS;
	return (int)v;
}

void openforge_autosave_mark_dirty(void)
{
	s_as_dirty_gen++;
}

uint32_t openforge_autosave_dirty_gen(void)
{
	return s_as_dirty_gen;
}

uint32_t openforge_autosave_saved_gen(void)
{
	return s_as_saved_gen;
}

void openforge_autosave_hud_label(char *out, size_t out_cap)
{
	if (!out || out_cap == 0)
		return;
	if (!as_cfg_enabled())
	{
		snprintf(out, out_cap, "AUTOSAVE: OFF");
		return;
	}
	if (s_as_last_save_utc > 0)
	{
		char age[32];
		openforge_autosave_format_age(s_as_last_save_utc, (long long)time(NULL), age, sizeof(age));
		snprintf(out, out_cap, "AUTOSAVE: %s", age);
	}
	else
	{
		snprintf(out, out_cap, "AUTOSAVE: ON (%dm)", (as_cfg_interval_sec() + 59) / 60);
	}
}

static void as_ensure_backup_dir(char const *san_map, char *out_dir, size_t out_dir_cap)
{
	char d1[560], d2[560], d3[560], v3[192];
	platform_translate_path("d:\\OpenForge", d1, (unsigned long)sizeof(d1));
	platform_translate_path("d:\\OpenForge\\backups", d2, (unsigned long)sizeof(d2));
	snprintf(v3, sizeof(v3), "d:\\OpenForge\\backups\\%s", san_map);
	platform_translate_path(v3, d3, (unsigned long)sizeof(d3));
	_mkdir(d1);
	_mkdir(d2);
	_mkdir(d3);
	if (out_dir && out_dir_cap > 0)
		snprintf(out_dir, out_dir_cap, "%s", d3);
}

static int as_count_injected_tags(void)
{
	struct openforge_pack_vault_stats pstats;
	int vcnt = openforge_variants_count();
	openforge_packs_get_stats(&pstats);
	return vcnt + pstats.enabled_pack_count;
}

static int as_write_slot_atomic(int slot, char const *src_map, char const *out_map)
{
	char san[64], dir[560], dst[620], tmp[640], meta[256], body[560];
	FILE *f_body, *f_tmp;
	int ev_cnt = 0, i;
	long long now_utc = (long long)time(NULL);
	int obj_cnt = 0, inj_cnt;

	openforge_autosave_sanitize_map_name(out_map, san, sizeof(san));
	as_ensure_backup_dir(san, dir, sizeof(dir));
	snprintf(dst, sizeof(dst), "%s\\autosave_%02d.ofproj", dir, slot + 1);
	snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
	snprintf(body, sizeof(body), "%s.body.tmp", dst);

	if (!openforge_baker_write_ofproj_path(body, src_map, out_map, &g_forge.edit_state))
		return 0;

	for (i = 0; i < g_forge.live_instance_count; i++)
		if (g_forge.live_instances[i].active) obj_cnt++;
	for (i = 0; i < OPENFORGE_MAX_EVENTS; i++)
	{
		struct of_event_def const *ev = openforge_events_get(i);
		if (ev && ev->used) ev_cnt++;
	}
	inj_cnt = as_count_injected_tags();
	s_as_seq++;

	f_tmp = fopen(tmp, "wb");
	f_body = fopen(body, "rb");
	if (!f_tmp || !f_body)
	{
		if (f_tmp) fclose(f_tmp);
		if (f_body) fclose(f_body);
		remove(tmp);
		remove(body);
		return 0;
	}
	snprintf(meta, sizeof(meta), "AUTOSAVE_META|%lld|%d|%d|%d|%s\r\nAUTOSAVE_SEQ|%lu|%d\r\n",
		now_utc, obj_cnt, ev_cnt, inj_cnt, out_map ? out_map : san, (unsigned long)s_as_seq, slot);
	fwrite(meta, 1, strlen(meta), f_tmp);
	{
		char chunk[4096];
		size_t got;
		while ((got = fread(chunk, 1, sizeof(chunk), f_body)) > 0)
			fwrite(chunk, 1, got, f_tmp);
	}
	fclose(f_body);
	remove(body);
	if (fclose(f_tmp) != 0)
	{
		remove(tmp);
		return 0;
	}
#ifdef _WIN32
	if (!MoveFileExA(tmp, dst, MOVEFILE_REPLACE_EXISTING))
	{
		remove(dst);
		if (rename(tmp, dst) != 0)
		{
			remove(tmp);
			return 0;
		}
	}
#else
	if (rename(tmp, dst) != 0)
	{
		remove(tmp);
		return 0;
	}
#endif
	s_as_last_save_utc = now_utc;
	return 1;
}

static int as_cmp_snap_desc(void const *pa, void const *pb)
{
	struct of_autosave_snapshot const *a = (struct of_autosave_snapshot const *)pa;
	struct of_autosave_snapshot const *b = (struct of_autosave_snapshot const *)pb;
	if (b->timestamp_utc != a->timestamp_utc)
		return (b->timestamp_utc > a->timestamp_utc) ? 1 : -1;
	if (b->seq != a->seq)
		return (b->seq > a->seq) ? 1 : -1;
	return a->slot - b->slot;
}

static int as_scan_snapshots(char const *map_name)
{
	char san[64], dir[560];
	int s, max_s = as_cfg_slots();
	s_rec_snap_count = 0;

	openforge_autosave_sanitize_map_name(map_name, san, sizeof(san));
	snprintf(s_rec_folder_display, sizeof(s_rec_folder_display), "OpenForge\\backups\\%s\\", san);
	as_ensure_backup_dir(san, dir, sizeof(dir));

	for (s = 0; s < OF_AUTOSAVE_MAX_SLOTS; s++)
	{
		char path[620], line[512];
		FILE *f;
		struct of_autosave_snapshot snap;
		if (s >= max_s && s >= 5)
			continue;
		snprintf(path, sizeof(path), "%s\\autosave_%02d.ofproj", dir, s + 1);
		f = fopen(path, "rb");
		if (!f)
			continue;
		memset(&snap, 0, sizeof(snap));
		snap.valid = 1;
		snap.slot = s;
		snprintf(snap.file_path, sizeof(snap.file_path), "%s", path);
		snprintf(snap.leaf_name, sizeof(snap.leaf_name), "autosave_%02d.ofproj", s + 1);
		snprintf(snap.map_name, sizeof(snap.map_name), "%s", san);
		while (fgets(line, sizeof(line), f))
		{
			if (strncmp(line, "AUTOSAVE_META|", 14) == 0)
				openforge_autosave_parse_meta_line(line, &snap);
			else if (strncmp(line, "AUTOSAVE_SEQ|", 13) == 0)
				snap.seq = strtoul(line + 13, NULL, 10);
			else if (strncmp(line, "OBJECT|", 7) == 0 && snap.timestamp_utc == 0)
				snap.object_count++;
		}
		fclose(f);
		if (s_rec_snap_count < OF_AUTOSAVE_MAX_SLOTS)
			s_rec_snaps[s_rec_snap_count++] = snap;
	}
	if (s_rec_snap_count > 1)
		qsort(s_rec_snaps, (size_t)s_rec_snap_count, sizeof(s_rec_snaps[0]), as_cmp_snap_desc);
	return s_rec_snap_count;
}

void openforge_autosave_level_reset(void)
{
	s_as_accum_s = 0.0f;
	s_as_lock_set = 0;
	s_as_dirty_gen = 0;
	s_as_saved_gen = 0;
	s_as_last_save_utc = 0;
	s_rec_snap_count = 0;
	s_rec_cursor = 0;
	s_rec_scroll = 0;
}

void openforge_autosave_unlock_clean(void)
{
	openforge_baker_autosave_set_lock(0, NULL);
	s_as_accum_s = 0.0f;
	s_as_lock_set = 0;
}

int openforge_autosave_tick(float dt)
{
	int interval_s, max_s;
	if (!g_forge_session_enabled || openforge_test_mode_active() ||
		forge_is_main_menu_active() || !global_scenario_try_and_get())
	{
		s_as_lock_set = 0;
		return 0;
	}
	if (!s_as_lock_set && g_forge.active_modal != _forge_modal_autosave_recovery)
	{
		char const *mname = g_forge.has_saved_map_once && g_forge.save_map_name[0]
			? g_forge.save_map_name : forge_get_active_map_name();
		openforge_baker_autosave_set_lock(1, mname);
		s_as_lock_set = 1;
	}
	if (!as_cfg_enabled() || g_forge.active_modal != _forge_modal_none)
		return 0;

	interval_s = as_cfg_interval_sec();
	max_s = as_cfg_slots();
	s_as_accum_s += (dt > 0.0f && dt < 1.0f) ? dt : 0.016f;
	if (s_as_accum_s >= (float)interval_s && s_as_dirty_gen != s_as_saved_gen)
	{
		char const *mname = g_forge.has_saved_map_once && g_forge.save_map_name[0]
			? g_forge.save_map_name : forge_get_active_map_name();
		s_as_accum_s = 0.0f;
		if (as_write_slot_atomic(s_as_slot, forge_get_active_map_name(), mname))
		{
			s_as_saved_gen = s_as_dirty_gen;
			s_as_slot = openforge_autosave_next_slot(s_as_slot, max_s);
			openforge_baker_autosave_set_lock(1, mname);
			return 1;
		}
	}
	return 0;
}

int openforge_autosave_check_crash_recovery(void)
{
	char lock_map[128], crash_rep[260];
	char san_lock[64], san_cur[64];
	char const *cur_map;
	int dirty, crashed;

	if (!g_forge_session_enabled || openforge_test_mode_active() || forge_is_main_menu_active())
		return 0;
	dirty = openforge_baker_autosave_is_dirty_lock(lock_map, sizeof(lock_map));
	crashed = openforge_debug_last_session_crashed(crash_rep, sizeof(crash_rep));
	if (!dirty && !crashed)
		return 0;

	cur_map = (g_forge.has_saved_map_once && g_forge.save_map_name[0])
		? g_forge.save_map_name : forge_get_active_map_name();
	openforge_autosave_sanitize_map_name(cur_map, san_cur, sizeof(san_cur));

	/* Prevent restoring Map A's dirty autosave onto Map B */
	if (dirty && lock_map[0])
	{
		openforge_autosave_sanitize_map_name(lock_map, san_lock, sizeof(san_lock));
		if (strcmp(san_lock, san_cur) != 0)
		{
			openforge_baker_autosave_set_lock(0, NULL);
			return 0;
		}
	}

	if (as_scan_snapshots(san_cur) <= 0)
	{
		/* Legacy fallback: check old 3-slot OpenForge/autosave/ directory if map matches */
		char leg_path[560], leg_map[128], san_leg[64];
		int leg_slot = -1;
		if (openforge_baker_autosave_find_latest(leg_path, sizeof(leg_path), leg_map, sizeof(leg_map), &leg_slot))
		{
			openforge_autosave_sanitize_map_name(leg_map, san_leg, sizeof(san_leg));
			if (strcmp(san_leg, san_cur) == 0)
			{
				struct of_autosave_snapshot *sn = &s_rec_snaps[0];
				FILE *lf;
				char lline[512];
				memset(sn, 0, sizeof(*sn));
				sn->valid = 1;
				sn->slot = leg_slot;
				snprintf(sn->file_path, sizeof(sn->file_path), "%s", leg_path);
				snprintf(sn->leaf_name, sizeof(sn->leaf_name), "autosave_%d.ofproj (legacy)", leg_slot);
				snprintf(sn->map_name, sizeof(sn->map_name), "%s", san_cur);
				lf = fopen(leg_path, "rb");
				if (lf)
				{
					int has_meta = 0;
					while (fgets(lline, sizeof(lline), lf))
					{
						if (strncmp(lline, "AUTOSAVE_META|", 14) == 0)
						{
							if (openforge_autosave_parse_meta_line(lline, sn))
								has_meta = 1;
						}
						else if (!has_meta)
						{
							if (strncmp(lline, "OBJECT|", 7) == 0) sn->object_count++;
							else if (strncmp(lline, "OF_EVENT|", 9) == 0) sn->event_count++;
							else if (strncmp(lline, "VARIANT|", 8) == 0) sn->injected_tag_count++;
						}
					}
					fclose(lf);
				}
				s_rec_snap_count = 1;
			}
		}
	}
	if (s_rec_snap_count <= 0)
	{
		openforge_baker_autosave_set_lock(0, NULL);
		return 0;
	}
	s_rec_cursor = 0;
	s_rec_scroll = 0;
	g_forge.active_modal = _forge_modal_autosave_recovery;
	return 1;
}

static int as_load_snapshot_file(char const *path)
{
	FILE *f;
	char line[512];
	if (!path || !path[0])
		return 0;
	if (!openforge_baker_load_ofproj_studio_state(path))
		return 0;
	f = fopen(path, "rb");
	if (f)
	{
		while (fgets(line, sizeof(line), f))
		{
			char *eol = strpbrk(line, "\r\n");
			if (eol) *eol = '\0';
			if (strncmp(line, "OBJECT|", 7) == 0 && global_scenario_try_and_get())
			{
				unsigned long gt = 0;
				char tp[256] = "";
				float ox = 0.0f, oy = 0.0f, oz = 0.0f, oyaw = 0.0f, opitch = 0.0f, oroll = 0.0f;
				int team = 0;
				if (sscanf(line + 7, "0x%lx|%255[^|]|%f|%f|%f|%f|%f|%f|%d",
						&gt, tp, &ox, &oy, &oz, &oyaw, &opitch, &oroll, &team) >= 6)
				{
					int32_t k;
					int dup = 0;
					for (k = 0; k < g_forge.live_instance_count; k++)
					{
						struct forge_live_instance const *li = &g_forge.live_instances[k];
						float dx, dy, dz;
						if (!li->active || li->group_tag != (uint32_t)gt)
							continue;
						dx = li->x - ox; if (dx < 0.0f) dx = -dx;
						dy = li->y - oy; if (dy < 0.0f) dy = -dy;
						dz = li->z - oz; if (dz < 0.0f) dz = -dz;
						if (dx < 0.05f && dy < 0.05f && dz < 0.05f && strcmp(li->tag_path, tp) == 0)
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
	s_as_saved_gen = s_as_dirty_gen;
	return 1;
}

void openforge_autosave_modal_input(int up, int down, int enter, int del_key, int back)
{
	int total_rows = s_rec_snap_count + 1;
	if (back)
	{
		openforge_autosave_unlock_clean();
		g_forge.active_modal = _forge_modal_none;
		return;
	}
	if (up) s_rec_cursor = (s_rec_cursor + total_rows - 1) % total_rows;
	if (down) s_rec_cursor = (s_rec_cursor + 1) % total_rows;

	if (del_key && s_rec_cursor >= 0 && s_rec_cursor < s_rec_snap_count)
	{
		int k;
		remove(s_rec_snaps[s_rec_cursor].file_path);
		for (k = s_rec_cursor; k + 1 < s_rec_snap_count; k++)
			s_rec_snaps[k] = s_rec_snaps[k + 1];
		s_rec_snap_count--;
		if (s_rec_cursor >= s_rec_snap_count + 1)
			s_rec_cursor = s_rec_snap_count;
		if (s_rec_scroll > s_rec_cursor)
			s_rec_scroll = s_rec_cursor;
		return;
	}

	if (enter)
	{
		if (s_rec_cursor >= 0 && s_rec_cursor < s_rec_snap_count)
		{
			struct of_autosave_snapshot const *sn = &s_rec_snaps[s_rec_cursor];
			if (as_load_snapshot_file(sn->file_path))
				forge_set_status("Restored snapshot %s (%d objs, %d events)", sn->leaf_name, sn->object_count, sn->event_count);
			else
				forge_set_status("Failed to restore %s", sn->leaf_name);
		}
		else
		{
			forge_set_status("Ignored autosaves — loaded clean map");
		}
		openforge_baker_autosave_set_lock(1, forge_get_active_map_name());
		g_forge.active_modal = _forge_modal_none;
	}
}

void openforge_autosave_modal_draw(short wx0, short wy0, short wx1, short wy1, long font_index)
{
	struct of_panel_layout lay;
	char subbar[180], status_line[180], fit[180];
	long long now_utc = (long long)time(NULL);
	int r, total_rows = s_rec_snap_count + 1;

	of_panel_compute_layout(wx0, wy0, wx1, wy1, OF_PANEL_CENTER_BROWSER, 0, 0, 1, &lay);
	snprintf(status_line, sizeof(status_line),
		"BACKUP FOLDER: %s  (%d ROLLING SLOTS + TAG REFS)",
		s_rec_folder_display, as_cfg_slots());

	of_panel_draw_frame(
		&lay, font_index,
		"RECOVER AUTOSAVE SNAPSHOT", "UNCLEAN EXIT DETECTED",
		NULL, 0,
		status_line,
		"[UP/DOWN] SELECT   [ENTER] RESTORE SNAPSHOT   [DEL] PURGE   [ESC] SKIP");

	openforge_ui_draw_rect(lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, lay.subbar_rect.y1, 0x8008182Eu);
	openforge_ui_draw_rect(lay.subbar_rect.x0, lay.subbar_rect.y0, lay.subbar_rect.x1, (short)(lay.subbar_rect.y0 + 1), 0x602896FFu);
	snprintf(subbar, sizeof(subbar), "%s",
		s_rec_snap_count > 0
			? "RESTORES OBJECTS, EVENTS, LIGHTS & INJECTED TAG MANIFEST"
			: "NO BACKUPS REMAINING — PRESS [ENTER] TO LOAD CLEAN MAP");
	of_panel_fit_text(subbar, (int)(lay.subbar_rect.x1 - lay.subbar_rect.x0) - 12, 0, font_index, fit, sizeof(fit));
	openforge_ui_draw_str_box_vcenter(0, font_index,
		(short)(lay.subbar_rect.x0 + 6), lay.subbar_rect.y0,
		(short)(lay.subbar_rect.x1 - 6), lay.subbar_rect.y1, 0, fit, 0xFFB8E2FFu);

	if (s_rec_cursor < s_rec_scroll) s_rec_scroll = s_rec_cursor;
	if (s_rec_cursor >= s_rec_scroll + lay.max_visible_rows) s_rec_scroll = s_rec_cursor - lay.max_visible_rows + 1;
	if (s_rec_scroll < 0) s_rec_scroll = 0;

	for (r = 0; r < lay.max_visible_rows && (s_rec_scroll + r) < total_rows; r++)
	{
		int idx = s_rec_scroll + r;
		int sel = (idx == s_rec_cursor);
		if (idx < s_rec_snap_count)
		{
			struct of_autosave_snapshot const *sn = &s_rec_snaps[idx];
			char left_t[96], right_t[96], age[32];
			openforge_autosave_format_age(sn->timestamp_utc, now_utc, age, sizeof(age));
			snprintf(left_t, sizeof(left_t), "%s%s", sn->leaf_name, idx == 0 ? " (LATEST)" : "");
			snprintf(right_t, sizeof(right_t), "%s | %d OBJS | %d EVNT | %d TAGS",
				age, sn->object_count, sn->event_count, sn->injected_tag_count);
			of_panel_draw_row(&lay, font_index, r, sel, left_t, right_t, sel ? 0xFFFFFFFFu : 0xFF9AC8FFu);
		}
		else
		{
			of_panel_draw_row(&lay, font_index, r, sel,
				"START FRESH (IGNORE AUTOSAVES)", "[ENTER] LOAD CLEAN MAP",
				sel ? 0xFFFFFFFFu : 0xFFFFD060u);
		}
	}
	of_panel_draw_scrollbar(&lay, total_rows, s_rec_scroll);
}

#endif /* !OPENFORGE_AUTOSAVE_HARNESS */
