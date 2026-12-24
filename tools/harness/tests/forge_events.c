#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "harness.h"

typedef struct {
	real x, y;
} real_point2d;

struct render_camera { real_point3d position; };
struct render_frustum { int unused; };
static struct { struct render_camera camera; struct render_frustum frustum; } render;

struct scenario { int16_t type; };
static struct scenario s_fake_scen;
static struct scenario *global_scenario_try_and_get(void) { return &s_fake_scen; }
static long tag_loaded(unsigned long group_tag, char const *name) { (void)group_tag; (void)name; return NONE; }

static double cosine(double x) { return cos(x); }
static double sine(double x) { return sin(x); }

/* Forward include generated mission + events structs & real implementation */
#include "events_under_test.inc"

/* Fake Forge Runtime World */
int g_forge_session_enabled = 1;
static struct forge_runtime_state s_fake_forge_state;
struct forge_runtime_state *g_forge_state = &s_fake_forge_state;
struct forge_runtime_state *forge_runtime_state_get(void) { return &s_fake_forge_state; }

static struct openforge_mission_state s_fake_mission;
struct openforge_mission_state const *openforge_mission_get(void) { return &s_fake_mission; }

static int s_fake_mp_session = 0;
int forge_is_multiplayer_session(void) { return s_fake_mp_session; }

void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness)
{ (void)from; (void)to; (void)color_id; (void)thickness; }
void openforge_draw_world_diamond(float const center[3], float radius, int color_id)
{ (void)center; (void)radius; (void)color_id; }
void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb)
{ (void)x0; (void)y0; (void)x1; (void)y1; (void)argb; }
void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb)
{ (void)large; (void)font; (void)x0; (void)y0; (void)x1; (void)y1; (void)align; (void)ascii; (void)argb; }
boolean render_camera_world_to_screen(const struct render_camera *c, const struct render_frustum *fr, const real_point3d *wp, real_point2d *sp)
{ (void)c; (void)fr; (void)wp; (void)sp; return 0; }
void platform_log(char const *format, ...) { (void)format; }
void forge_set_status(char const *fmt, ...) { (void)fmt; }

int32_t forge_3d_spawn_object_at(
	uint32_t group_tag, char const *tag_path, uint8_t source_cache_id,
	float x, float y, float z, float yaw, float pitch, float roll,
	int16_t team_designator, int broadcast_net)
{
	int32_t slot = -1, i;
	struct forge_live_instance *inst;
	(void)source_cache_id; (void)broadcast_net;
	for (i = 0; i < g_forge.live_instance_count; i++)
	{
		if (!g_forge.live_instances[i].active) { slot = i; break; }
	}
	if (slot < 0)
	{
		if (g_forge.live_instance_count >= FORGE_MAX_LIVE_INSTANCES)
			return -1;
		slot = g_forge.live_instance_count++;
	}
	inst = &g_forge.live_instances[slot];
	memset(inst, 0, sizeof(*inst));
	inst->active = 1;
	inst->object_index = NONE;
	inst->edit_entry_index = -1;
	inst->group_tag = group_tag;
	inst->team_designator = team_designator;
	inst->x = x; inst->y = y; inst->z = z;
	inst->yaw = yaw; inst->pitch = pitch; inst->roll = roll;
	snprintf(inst->tag_path, sizeof(inst->tag_path), "%s", tag_path ? tag_path : "");
	if (group_tag == FORGE_GROUP_EVENT || group_tag == FORGE_GROUP_EVENT_CHILD)
		openforge_event_spawned(slot, inst->tag_path);
	return slot;
}

void forge_3d_delete_instance(int32_t live_idx, int broadcast_net)
{
	struct forge_live_instance *inst;
	(void)broadcast_net;
	if (live_idx < 0 || live_idx >= g_forge.live_instance_count)
		return;
	inst = &g_forge.live_instances[live_idx];
	if (!inst->active)
		return;
	inst->active = 0;
	if (inst->group_tag == FORGE_GROUP_EVENT || inst->group_tag == FORGE_GROUP_EVENT_CHILD)
		openforge_event_deleted(live_idx);
}

static void reset_test_world(void)
{
	memset(&s_fake_forge_state, 0, sizeof(s_fake_forge_state));
	memset(&s_fake_mission, 0, sizeof(s_fake_mission));
	memset(&s_fake_scen, 0, sizeof(s_fake_scen));
	s_fake_mp_session = 0;
	g_forge.grabbed_live_index = -1;
	g_forge.hovered_live_index = -1;
	openforge_events_reset();
}

/* ---------- Test Cases */

static void case_auto_naming(void)
{
	char out[OPENFORGE_EVENT_NAME_MAX];
	int32_t l0, l1, l2;
	int ev0, ev1;

	reset_test_world();
	openforge_events_sanitize_name("Bridge Fight #1!", out, sizeof(out));
	CHECK(strcmp(out, "bridge_fight_1") == 0, "sanitized name '%s'", out);
	openforge_events_sanitize_name("99_waves", out, sizeof(out));
	CHECK(strncmp(out, "ev_99_waves", 11) == 0, "digit prefix '%s'", out);

	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 10, 0, 0, 0, 0, 0, 0, 0);
	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	CHECK(l0 >= 0 && l1 >= 0 && l2 >= 0, "spawned 3 events");

	ev0 = openforge_events_find_by_name("enc_01");
	ev1 = openforge_events_find_by_name("enc_02");
	CHECK(ev0 >= 0 && ev1 >= 0, "enc_01 and enc_02 present");
	CHECK(openforge_events_find_by_name("enc_03") >= 0, "enc_03 present");

	/* Verbatim custom name + duplicate collision suffixing */
	openforge_events_make_unique_name(ev0, "alpha_ambush", out, sizeof(out));
	CHECK(strcmp(out, "alpha_ambush") == 0, "custom name kept verbatim: %s", out);
	snprintf(openforge_events_get_mut(ev0)->name, OPENFORGE_EVENT_NAME_MAX, "%s", out);

	openforge_events_make_unique_name(ev1, "alpha_ambush", out, sizeof(out));
	CHECK(strcmp(out, "alpha_ambush_02") == 0, "duplicate suffixed _02: %s", out);
}

static void case_default_kits_all_8_types(void)
{
	int32_t le;
	int ev_idx, t;
	static int const expected_total[OF_EV_TYPE_COUNT] = { 2, 3, 4, 4, 2, 2, 3, 2, 2 };

	reset_test_world();
	le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 5.0f, 6.0f, 1.0f, 0.0f, 0, 0, 0, 0);
	CHECK(le >= 0, "spawn core");
	ev_idx = g_forge.live_instances[le].edit_entry_index;
	CHECK(ev_idx >= 0, "valid ev_idx");

	for (t = 0; t < OF_EV_TYPE_COUNT; t++)
	{
		struct of_event_def *ev = openforge_events_get_mut(ev_idx);
		ev->type = (uint8_t)t;
		openforge_event_rebuild_default_kit(ev_idx);
		CHECK(openforge_events_child_count() == expected_total[t], "type %d child_count %d", t, openforge_events_child_count());
		CHECK(openforge_events_count_children(ev_idx, -1) == expected_total[t], "type %d owned count", t);
	}

	/* Cutscene kit has box + 2 cameras */
	openforge_events_get_mut(ev_idx)->type = OF_EV_CUTSCENE_FLOW;
	openforge_event_rebuild_default_kit(ev_idx);
	CHECK(openforge_events_count_children(ev_idx, OF_EVC_TRIGGER_BOX) == 1, "cutscene 1 box");
	CHECK(openforge_events_count_children(ev_idx, OF_EVC_CAMERA_POINT) == 2, "cutscene 2 cams");

	/* Delete core event -> deletes all children too */
	forge_3d_delete_instance(le, 0);
	CHECK(openforge_events_count() == 0, "zero events after delete");
	CHECK(openforge_events_child_count() == 0, "zero children after delete");
}

static void case_welded_drag_and_unweld(void)
{
	int32_t le;
	int ev_idx, i;
	float old_child_x = 0.0f, new_child_x = 0.0f;
	struct of_event_def *ev;

	reset_test_world();
	le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 10.0f, 20.0f, 2.0f, 0.0f, 0, 0, 0, 0);
	ev_idx = g_forge.live_instances[le].edit_entry_index;
	ev = openforge_events_get_mut(ev_idx);
	CHECK(ev && ev->welded_kit == 1, "welded_kit default on");

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && c->role == OF_EVC_ENEMY_SPAWN)
		{
			old_child_x = c->pos[0];
			break;
		}
	}

	g_forge.live_instances[le].x += 12.0f;
	g_forge.live_instances[le].y -= 4.0f;
	g_forge.live_instances[le].z += 1.5f;
	openforge_event_core_moved(le);

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && c->role == OF_EVC_ENEMY_SPAWN)
		{
			new_child_x = c->pos[0];
			CHECK(fabsf(new_child_x - (old_child_x + 12.0f)) < 0.001f, "child translated %.2f vs %.2f", new_child_x, old_child_x + 12.0f);
			CHECK(fabsf(g_forge.live_instances[c->live_idx].x - new_child_x) < 0.001f, "live instance synced");
			break;
		}
	}

	/* Unweld and move Core -> children stay fixed */
	ev->welded_kit = 0;
	g_forge.live_instances[le].x += 5.0f;
	openforge_event_core_moved(le);
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && c->role == OF_EVC_ENEMY_SPAWN)
		{
			CHECK(fabsf(c->pos[0] - new_child_x) < 0.001f, "unwelded child stationary");
			break;
		}
	}
}

static void case_copy_child_mesh_and_override(void)
{
	int32_t le, src_live = -1, dup_live;
	int ev_idx, i, new_ci;
	struct of_event_child *dup_c;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];

	reset_test_world();
	le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	ev_idx = g_forge.live_instances[le].edit_entry_index;

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == ev_idx && c->role == OF_EVC_ENEMY_SPAWN)
		{
			src_live = c->live_idx;
			break;
		}
	}
	CHECK(src_live >= 0, "found enemy spawn child");

	/* Simulate [C] Copy spawning duplicate live instance and cloning child */
	dup_live = forge_3d_spawn_object_at(
		FORGE_GROUP_EVENT_CHILD, "events\\child_enemy_spawn", 1,
		8.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f, (int16_t)ev_idx, 0);
	CHECK(dup_live >= 0, "dup live spawned");
	new_ci = openforge_event_child_copied(src_live, dup_live);
	CHECK(new_ci >= 0, "child copied");
	CHECK(openforge_events_count_children(ev_idx, OF_EVC_ENEMY_SPAWN) == 2, "2 enemy spawns");

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc compile buffers");

	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "compile SP: %s", err);
	CHECK(ms->encounters[0].active == 1, "encounter active");
	CHECK(ms->encounters[0].squads[0].start_count == 2, "2 starts meshed into squad");

	/* Customize the copied spawn to Hunters -> spawns dedicated squad slot */
	dup_c = openforge_events_child_mut(new_ci);
	CHECK(dup_c != NULL, "dup_c valid");
	dup_c->override_mode = 1;
	dup_c->custom_squad_preset = OF_EV_AI_SQUAD_HUNTERS;
	dup_c->custom_count = 2;

	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "compile custom SP: %s", err);
	CHECK(ms->encounters[0].squads[0].start_count == 1, "1 default start");
	CHECK(ms->encounters[0].squads[2].active == 1, "custom squad slot active");
	CHECK(strstr(ms->encounters[0].squads[2].actor_tag_path, "hunter") != NULL, "hunter preset");

	free(ms);
	free(hsc);
}

static void case_ofproj_and_txt_roundtrip(void)
{
	int32_t l0, l1;
	int e0, e1, i;
	FILE *fp;
	char *txt;
	char line[512];

	reset_test_world();
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 1.0f, 2.0f, 3.0f, 0.5f, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 15.0f, 2.0f, 3.0f, 0.0f, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;

	snprintf(openforge_events_get_mut(e0)->name, OPENFORGE_EVENT_NAME_MAX, "bridge_ambush");
	openforge_events_get_mut(e0)->type = OF_EV_ITEM_VEHICLE;
	openforge_event_rebuild_default_kit(e0);
	openforge_events_get_mut(e0)->spawn_preset = OF_EV_SPAWN_BANSHEE;
	openforge_events_get_mut(e0)->respawn_sec = 45;
	openforge_events_get_mut(e0)->chain_next_event = (int16_t)e1;

	openforge_events_get_mut(e1)->type = OF_EV_CUTSCENE_FLOW;
	openforge_event_rebuild_default_kit(e1);
	openforge_events_get_mut(e1)->skippable = 0;

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child *c = openforge_events_child_mut(i);
		if (c && c->event_idx == e0 && c->role == OF_EVC_TRIGGER_BOX)
		{
			c->override_mode = 1;
			c->half_extents[0] = 6.5f;
			c->half_extents[1] = 4.0f;
			c->half_extents[2] = 3.0f;
		}
	}

	/* .ofproj round-trip */
	fp = tmpfile();
	CHECK(fp != NULL, "tmpfile");
	CHECK(openforge_events_write_ofproj(fp) == 2, "wrote 2 events");
	rewind(fp);

	reset_test_world();
	while (fgets(line, sizeof(line), fp) != NULL)
		openforge_events_parse_ofproj_line(line);
	fclose(fp);
	openforge_events_rebind_live_after_load();

	CHECK(openforge_events_count() == 2, "reloaded 2 events");
	e0 = openforge_events_find_by_name("bridge_ambush");
	CHECK(e0 >= 0, "found bridge_ambush");
	CHECK(openforge_events_get(e0)->spawn_preset == OF_EV_SPAWN_BANSHEE, "banshee preserved");
	CHECK(openforge_events_get(e0)->respawn_sec == 45, "respawn preserved");
	CHECK(openforge_events_get(e0)->core_live_idx >= 0, "live rebound");

	/* .txt sidecar round-trip */
	txt = (char *)calloc(1, 32768u);
	CHECK(txt != NULL, "alloc txt");
	CHECK(openforge_events_save_lines(txt, 32768u) > 0, "save lines");

	reset_test_world();
	{
		char *p = txt;
		while (p && *p)
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			if (*p) openforge_events_load_line(p);
			p = nl ? nl + 1 : NULL;
		}
	}
	free(txt);
	openforge_events_rebind_live_after_load();

	e0 = openforge_events_find_by_name("bridge_ambush");
	CHECK(e0 >= 0, "found bridge_ambush after txt");
	CHECK(openforge_events_get(e0)->spawn_preset == OF_EV_SPAWN_BANSHEE, "txt banshee preserved");
	CHECK(openforge_events_get(e0)->respawn_sec == 45, "txt respawn preserved");
	CHECK(openforge_events_get(e0 + 1)->skippable == 0, "txt skippable preserved");
	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child const *c = openforge_events_child(i);
		if (c && c->event_idx == e0 && c->role == OF_EVC_TRIGGER_BOX)
			CHECK(fabsf(c->half_extents[0] - 6.5f) < 0.01f, "txt half_extents preserved");
	}
}

static void case_compile_all_8_sp_and_ff(void)
{
	int t;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];
	int32_t nodes = 0, scripts = 0, globals = 0;

	reset_test_world();
	for (t = 0; t < OF_EV_TYPE_COUNT; t++)
	{
		int32_t le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1,
			(float)t * 10.0f, 0, 0, 0, 0, 0, 0, 0);
		int ev_idx = g_forge.live_instances[le].edit_entry_index;
		openforge_events_get_mut(ev_idx)->type = (uint8_t)t;
		openforge_event_rebuild_default_kit(ev_idx);
	}

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc compile buffers");

	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "SP all 8 compile: %s", err);
	CHECK(openforge_hs_validate_source_safety(hsc, &nodes, &scripts, &globals, err, sizeof(err)) == 1, "SP HS validate: %s", err);
	CHECK(scripts >= 8 && nodes > 20, "scripts %ld nodes %ld", (long)scripts, (long)nodes);
	/* Verify full extents conversion (AI Encounter box half 5.0 -> extent 10.0) */
	CHECK(ms->volumes[1].active && fabsf(ms->volumes[1].extents[0] - 10.0f) < 0.01f, "full extent 2x: %.2f", ms->volumes[1].extents[0]);

	/* Verify Firefight compile cleanly */
	reset_test_world();
	{
		int32_t lf = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
		int eidx = g_forge.live_instances[lf].edit_entry_index;
		openforge_events_get_mut(eidx)->type = OF_EV_FIREFIGHT_WAVE;
		openforge_event_rebuild_default_kit(eidx);
	}
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_FF, err, sizeof(err)) == 1, "FF compile: %s", err);
	CHECK(openforge_hs_validate_source_safety(hsc, &nodes, &scripts, &globals, err, sizeof(err)) == 1, "FF validate: %s", err);

	free(ms);
	free(hsc);
}

static void case_compile_mp_guards_and_cutscene_block(void)
{
	int32_t le, lc;
	int e0, e1;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];

	reset_test_world();
	le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[le].edit_entry_index;
	openforge_events_get_mut(e0)->on_complete = OF_EV_ONCOMP_DOOR_OPEN;

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc buffers");

	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_MP, err, sizeof(err)) == 1, "MP AI compile: %s", err);
	CHECK(strstr(hsc, "(if (> (ai_living_count") != NULL, "MP host guard missing");
	CHECK(openforge_hs_validate_source_safety(hsc, NULL, NULL, NULL, err, sizeof(err)) == 1, "MP validate: %s", err);

	/* Enable a Cutscene/Flow event -> MP compile MUST reject it clearly */
	lc = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 10, 0, 0, 0, 0, 0, 0, 0);
	e1 = g_forge.live_instances[lc].edit_entry_index;
	openforge_events_get_mut(e1)->type = OF_EV_CUTSCENE_FLOW;
	openforge_event_rebuild_default_kit(e1);

	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_MP, err, sizeof(err)) == 0, "MP cutscene should fail");
	CHECK(strstr(err, "SP / Co-op only") != NULL, "expected SP-only err, got: %s", err);

	free(ms);
	free(hsc);
}

static int s_mock_resolver_mode = 0;

static int mock_tag_resolver(
	uint32_t group_tag,
	char const *const *candidates,
	int candidate_count,
	char const *const *keywords,
	int keyword_count,
	char *out_tag_path,
	size_t out_tag_sz,
	char *out_source_map,
	size_t out_map_sz,
	int *out_source_kind)
{
	(void)keywords;
	(void)keyword_count;
	if (!s_mock_resolver_mode || !candidates || candidate_count <= 0 || !candidates[0])
		return 0;
	if (group_tag == 'actv' && strstr(candidates[0], "elite") != NULL)
	{
		snprintf(out_tag_path, out_tag_sz, "%s", candidates[0]);
		if (out_map_sz > 0) out_source_map[0] = '\0';
		*out_source_kind = OF_EV_TAG_SRC_IN_MAP;
		return 1;
	}
	if (group_tag == 'actv' && strstr(candidates[0], "hunter") != NULL)
	{
		snprintf(out_tag_path, out_tag_sz, "%s", "characters\\hunter\\hunter major");
		snprintf(out_source_map, out_map_sz, "%s", "maps/b40.map");
		*out_source_kind = OF_EV_TAG_SRC_STOCK_MAP;
		return 1;
	}
	return 0;
}

static void case_stock_actor_paths_and_resolver(void)
{
	int32_t le;
	int ev_idx, p;
	char path[256], smap[256];
	int src_kind = OF_EV_TAG_SRC_NONE;
	struct of_event_def *ev;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);
	le = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	ev_idx = g_forge.live_instances[le].edit_entry_index;
	ev = openforge_events_get_mut(ev_idx);
	CHECK(ev != NULL, "event created");

	for (p = 0; p < OF_EV_AI_SQUAD_COUNT; p++)
	{
		ev->squad_preset = (uint8_t)p;
		openforge_events_resolve_event_actor(ev, 0, path, sizeof(path), smap, sizeof(smap), &src_kind);
		CHECK(path[0] != '\0', "preset %d non-empty", p);
		CHECK(strstr(path, "elite_combat_rifle") == NULL, "old elite_combat_rifle gone: %s", path);
		CHECK(strstr(path, "grunt_minor") == NULL, "old grunt_minor gone: %s", path);
		CHECK(strstr(path, "jackal_minor") == NULL, "old jackal_minor gone: %s", path);
		CHECK(strstr(path, "marine\\marine_armored") == NULL, "old marine_armored gone: %s", path);
		CHECK(strcmp(path, "characters\\floodcombat_human\\floodcombat_human") != 0, "old floodcombat_human gone");
	}

	s_mock_resolver_mode = 1;
	openforge_events_set_tag_resolver(mock_tag_resolver);

	ev->squad_preset = OF_EV_AI_SQUAD_COVN_ELITE;
	openforge_events_resolve_event_actor(ev, 0, path, sizeof(path), smap, sizeof(smap), &src_kind);
	CHECK(src_kind == OF_EV_TAG_SRC_IN_MAP && smap[0] == '\0', "elite resolves IN_MAP without source map");

	ev->squad_preset = OF_EV_AI_SQUAD_HUNTERS;
	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc buffers");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "compile hunter resolver: %s", err);
	CHECK(strcmp(ms->encounters[0].squads[0].actor_tag_path, "characters\\hunter\\hunter major") == 0,
		"hunter tag mismatch: %s", ms->encounters[0].squads[0].actor_tag_path);
	CHECK(strcmp(ms->encounters[0].squads[0].actor_source_map, "maps/b40.map") == 0,
		"hunter source_map mismatch: %s", ms->encounters[0].squads[0].actor_source_map);
	CHECK(strcmp(ms->encounters[0].squads[0].diff[0].actor_source_map, "maps/b40.map") == 0,
		"diff[0] source_map mismatch");

	openforge_events_set_tag_resolver(NULL);
	s_mock_resolver_mode = 0;
	free(ms);
	free(hsc);
}

static void case_custom_tags_copy_and_roundtrip(void)
{
	int32_t l0, l1, l2, sp_live = -1, fp_live = -1, dup_live;
	int e0, e1, e2, i, new_ci;
	struct of_event_def *ev0, *ev1, *ev2;
	struct of_event_child *sc;
	FILE *fp;
	char *txt;
	char line[768];
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];
	int found_banshee_no = 0;

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);

	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 40, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;
	e2 = g_forge.live_instances[l2].edit_entry_index;

	ev0 = openforge_events_get_mut(e0);
	snprintf(ev0->actor_tag_path, sizeof(ev0->actor_tag_path), "%s", "characters\\elite\\elite commander\\elite commander energy sword");
	snprintf(ev0->actor_source_map, sizeof(ev0->actor_source_map), "%s", "maps/a50.map");
	snprintf(ev0->actor_b_tag_path, sizeof(ev0->actor_b_tag_path), "%s", "characters\\hunter\\hunter");
	snprintf(ev0->actor_b_source_map, sizeof(ev0->actor_b_source_map), "%s", "maps/b30.map");

	for (i = 0; i < OPENFORGE_MAX_EVENT_CHILDREN; i++)
	{
		struct of_event_child *c = openforge_events_child_mut(i);
		if (c && c->event_idx == e0 && c->role == OF_EVC_ENEMY_SPAWN && sp_live < 0)
		{
			c->override_mode = 1;
			snprintf(c->custom_actor_path, sizeof(c->custom_actor_path), "%s", "characters\\grunt\\grunt major needler");
			snprintf(c->custom_actor_source_map, sizeof(c->custom_actor_source_map), "%s", "maps/a30.map");
			sp_live = c->live_idx;
		}
		else if (c && c->event_idx == e0 && c->role == OF_EVC_FIRING_POS && fp_live < 0)
		{
			fp_live = c->live_idx;
		}
	}
	CHECK(sp_live >= 0 && fp_live >= 0, "found enemy spawn & firing pos");

	/* Delete firing pos to create a hole in children[] before [C] copy & serialization */
	forge_3d_delete_instance(fp_live, 0);

	dup_live = forge_3d_spawn_object_at(
		FORGE_GROUP_EVENT_CHILD, "events\\child_enemy_spawn", 1,
		7.0f, 3.0f, 0.0f, 0.0f, 0.0f, 0.0f, (int16_t)e0, 0);
	new_ci = openforge_event_child_copied(sp_live, dup_live);
	CHECK(new_ci >= 0, "child copied");
	sc = openforge_events_child_mut(new_ci);
	CHECK(sc && strcmp(sc->custom_actor_path, "characters\\grunt\\grunt major needler") == 0, "copied custom actor path");
	CHECK(strcmp(sc->custom_actor_source_map, "maps/a30.map") == 0, "copied custom source map");

	ev1 = openforge_events_get_mut(e1);
	ev1->type = OF_EV_DROPSHIP;
	openforge_event_rebuild_default_kit(e1);
	snprintf(ev1->ship_tag_path, sizeof(ev1->ship_tag_path), "%s", "vehicles\\c_dropship\\c_dropship");
	snprintf(ev1->ship_source_map, sizeof(ev1->ship_source_map), "%s", "maps/a30.map");

	ev2 = openforge_events_get_mut(e2);
	ev2->type = OF_EV_ITEM_VEHICLE;
	openforge_event_rebuild_default_kit(e2);
	snprintf(ev2->item_tag_path, sizeof(ev2->item_tag_path), "%s", "vehicles\\banshee\\banshee");
	snprintf(ev2->item_source_map, sizeof(ev2->item_source_map), "%s", "maps/b40.map");
	ev2->item_group_tag = 'vehi';

	/* .ofproj roundtrip */
	fp = tmpfile();
	CHECK(fp != NULL, "tmpfile");
	CHECK(openforge_events_write_ofproj(fp) == 3, "wrote 3 events");
	rewind(fp);
	reset_test_world();
	while (fgets(line, sizeof(line), fp) != NULL)
		openforge_events_parse_ofproj_line(line);
	fclose(fp);

	CHECK(openforge_events_count() == 3, "reloaded 3 events");
	CHECK(strcmp(openforge_events_get(0)->actor_tag_path, "characters\\elite\\elite commander\\elite commander energy sword") == 0, "ofproj actor_tag_path");
	CHECK(strcmp(openforge_events_get(0)->actor_source_map, "maps/a50.map") == 0, "ofproj actor_source_map");
	CHECK(strcmp(openforge_events_get(1)->ship_tag_path, "vehicles\\c_dropship\\c_dropship") == 0, "ofproj ship_tag_path");
	CHECK(strcmp(openforge_events_get(2)->item_tag_path, "vehicles\\banshee\\banshee") == 0, "ofproj item_tag_path");
	CHECK(openforge_events_get(2)->item_group_tag == 'vehi', "ofproj item_group_tag");

	/* .txt sidecar roundtrip */
	txt = (char *)calloc(1, 32768u);
	CHECK(txt != NULL, "alloc txt");
	CHECK(openforge_events_save_lines(txt, 32768u) > 0, "save lines");
	reset_test_world();
	{
		char *p = txt;
		while (p && *p)
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			if (*p) openforge_events_load_line(p);
			p = nl ? nl + 1 : NULL;
		}
	}
	free(txt);

	CHECK(openforge_events_count() == 3, "txt reloaded 3 events");
	CHECK(strcmp(openforge_events_get(0)->actor_b_source_map, "maps/b30.map") == 0, "txt actor_b_source_map");

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc compile");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "compile custom tags: %s", err);
	CHECK(ms->encounters[0].squads[2].active == 1 && ms->encounters[0].squads[2].start_count == 2,
		"2 copied custom spawns meshed into sq_c2 (got %d)", ms->encounters[0].squads[2].start_count);
	CHECK(strcmp(ms->encounters[0].squads[2].actor_tag_path, "characters\\grunt\\grunt major needler") == 0, "sq_c2 custom actor");
	CHECK(strcmp(ms->encounters[0].squads[2].actor_source_map, "maps/a30.map") == 0, "sq_c2 custom source map");
	CHECK(ms->routes[0].active && strcmp(ms->routes[0].vehicle_source_map, "maps/a30.map") == 0, "dropship source map");
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		if (ms->named_objects[i].active && ms->named_objects[i].spawn_group_tag == 'vehi' &&
			strcmp(ms->named_objects[i].spawn_tag_path, "vehicles\\banshee\\banshee") == 0 &&
			strcmp(ms->named_objects[i].spawn_source_map, "maps/b40.map") == 0)
			found_banshee_no = 1;
	}
	CHECK(found_banshee_no == 1, "item named_object baked custom banshee + source map");

	free(ms);
	free(hsc);
}

static void case_phase_b_dropship_and_crew(void)
{
	int32_t l0, l1;
	int e0, e1, i, found_crg = 0, found_veh = 0;
	struct of_event_def *ev0, *ev1;
	struct openforge_mission_state *ms;
	char *hsc, *txt;
	char err[256];

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 30, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;
	ev0 = openforge_events_get_mut(e0);
	ev1 = openforge_events_get_mut(e1);
	CHECK(ev0 && ev1, "created events");

	ev0->type = OF_EV_DROPSHIP;
	ev0->ship_kind = OF_EV_SHIP_PELICAN;
	ev0->ship_seat_mode = OF_EV_SHIP_SEAT_PELICAN_SIDES;
	openforge_event_rebuild_default_kit(e0);

	ev1->enabled = 0;

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "pelican compile: %s", err);
	CHECK(strstr(hsc, "recording_time") != NULL, "pelican recording_time");
	CHECK(strstr(hsc, "(vehicle_hover ") != NULL &&
		strstr(hsc, " true)\n  (vehicle_unload ") != NULL, "pelican vehicle_hover true");
	CHECK(strstr(hsc, "(unit_set_enterable_by_player ") != NULL, "pelican lockout");
	CHECK(strstr(hsc, "(vehicle_load_magic ") != NULL && strstr(hsc, "\"p-rider\"") != NULL, "pelican load p-rider");
	CHECK(strstr(hsc, "\"p-riderl\"") != NULL && strstr(hsc, "\"p-riderr\"") != NULL, "pelican side unloads");
	CHECK(strstr(hsc, "(vehicle_test_seat_list ") != NULL && strstr(hsc, "\"p-riderlf\"") != NULL, "pelican seat check");

	ev0->ship_kind = OF_EV_SHIP_SPIRIT;
	ev0->ship_seat_mode = OF_EV_SHIP_SEAT_SPIRIT_SIDES;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "spirit compile: %s", err);
	CHECK(strstr(hsc, "\"cd-passenger\"") != NULL && strstr(hsc, "\"cd-passengerl\"") != NULL &&
		strstr(hsc, "\"cd-passengerr\"") != NULL && strstr(hsc, "\"cd-passengerl01\"") != NULL, "spirit side unloads & seat check");

	ev0->ship_kind = OF_EV_SHIP_PELICAN;
	ev0->ship_seat_mode = OF_EV_SHIP_SEAT_VEHICLE_DROP;
	snprintf(ev0->item_tag_path, sizeof(ev0->item_tag_path), "%s", "vehicles\\warthog\\mp_warthog");
	ev0->item_group_tag = 'vehi';
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "vehicle drop compile: %s", err);
	CHECK(strstr(hsc, "(unit_enter_vehicle ") != NULL && strstr(hsc, "(vehicle_unload ") != NULL &&
		strstr(hsc, "\"cargo\"") != NULL, "vehicle drop HS");
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		if (ms->named_objects[i].active && ms->named_objects[i].spawn_group_tag == 'vehi' &&
			strstr(ms->named_objects[i].name, "_crg") != NULL)
			found_crg = 1;
	}
	CHECK(found_crg == 1, "cargo vehicle named_object baked");

	ev1->enabled = 1;
	ev1->crew_mode = OF_EV_CREW_GHOST;
	ev1->item_tag_path[0] = '\0';
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "crew ghost compile: %s", err);
	CHECK(strstr(hsc, "(ai_vehicle_encounter ") != NULL && strstr(hsc, "\"g-driver\"") != NULL, "crew ghost HS");
	for (i = 0; i < OPENFORGE_MAX_ENCOUNTERS; i++)
	{
		if (ms->encounters[i].active && ms->encounters[i].squads[0].vehicle_crewed &&
			ms->encounters[i].squads[0].crew_vehicle_name[0] &&
			ms->encounters[i].squads[0].diff[0].vehicle_tag_path[0])
			found_veh = 1;
	}
	CHECK(found_veh == 1, "crewed vehicle squad baked");

	/* EVB| roundtrip preserves Phase B fields */
	txt = (char *)calloc(1, 32768u);
	CHECK(txt != NULL, "alloc txt");
	openforge_events_save_lines(txt, 32768u);
	CHECK(strstr(txt, "EVB|") != NULL, "txt contains EVB|");
	openforge_events_reset();
	{
		char *p = txt;
		while (p && *p)
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			if (*p) openforge_events_load_line(p);
			p = nl ? nl + 1 : NULL;
		}
	}
	CHECK(openforge_events_count() == 2, "txt roundtrip count 2");
	CHECK(openforge_events_get(0)->ship_seat_mode == OF_EV_SHIP_SEAT_VEHICLE_DROP, "roundtrip ship_seat_mode");
	CHECK(openforge_events_get(1)->crew_mode == OF_EV_CREW_GHOST, "roundtrip crew_mode");

	free(txt);
	free(ms);
	free(hsc);
}

static void case_phase_b_behaviors_and_difficulty(void)
{
	int32_t l0, l1, l2;
	int e0, e1, e2;
	struct of_event_def *ev0, *ev1, *ev2;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 40, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;
	e2 = g_forge.live_instances[l2].edit_entry_index;
	ev0 = openforge_events_get_mut(e0);
	ev1 = openforge_events_get_mut(e1);
	ev2 = openforge_events_get_mut(e2);
	CHECK(ev0 && ev1 && ev2, "events created");

	ev0->squad_preset = OF_EV_AI_SQUAD_COVN_ELITE;
	ev0->spawn_count = 3;
	ev0->diff_scaling = 1;
	ev0->behavior = OF_EV_AI_BEHAVIOR_AMBUSH;
	ev0->start_trigger = 0;

	ev1->enabled = 1;
	ev2->type = OF_EV_TRIGGER_ZONE;
	ev2->trig_action = OF_EV_ACT_ERASE_AI;
	ev2->chain_next_event = (int16_t)e1;

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "diff+ambush compile: %s", err);
	CHECK(strstr(hsc, "(game_difficulty_get_real)") != NULL, "diff check emitted");
	CHECK(strstr(hsc, "impossible") != NULL && strstr(hsc, "hard") != NULL && strstr(hsc, "normal") != NULL, "all 4 difficulties");
	CHECK(strstr(hsc, "_l\"") != NULL && strstr(hsc, "_h\"") != NULL && strstr(hsc, "_n\"") != NULL && strstr(hsc, "_e\"") != NULL, "diff squad suffixes");
	CHECK(strstr(hsc, "(ai_braindead ") != NULL && strstr(hsc, " true)") != NULL && strstr(hsc, " false)") != NULL, "ambush braindead toggle");
	CHECK(strstr(hsc, "(ai_erase ") != NULL, "trigger erase_ai");
	CHECK(ms->encounters[0].squads[0].diff[0].enabled == 1 && ms->encounters[0].squads[0].diff[3].enabled == 1, "diff[0..3] enabled");
	CHECK(ms->encounters[0].squads[0].diff[0].count < ms->encounters[0].squads[0].diff[3].count, "legendary count > easy count");
	CHECK(strcmp(ms->encounters[0].squads[0].diff[0].actor_tag_path, ms->encounters[0].squads[0].diff[2].actor_tag_path) != 0,
		"heroic/legendary major actor upgrade");

	ev0->behavior = OF_EV_AI_BEHAVIOR_ALLY_FOLLOW;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "ally compile: %s", err);
	CHECK(strstr(hsc, "(ai_follow_target_players ") != NULL, "ally follow HS");
	CHECK(ms->encounters[0].team_index == 1, "ally team_index 1");

	ev0->behavior = OF_EV_AI_BEHAVIOR_FACTION_FIGHT;
	ev0->chain_next_event = (int16_t)e1;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "faction fight compile: %s", err);
	CHECK(strstr(hsc, "(ai_magically_see_encounter ") != NULL && strstr(hsc, "(ai_try_to_fight ") != NULL, "faction fight HS");

	ev0->behavior = OF_EV_AI_BEHAVIOR_RETREAT;
	ev0->chain_next_event = -1;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "retreat compile: %s", err);
	CHECK(strstr(hsc, "(ai_retreat ") != NULL, "retreat HS");

	ev0->chain_next_event = (int16_t)e1;
	ev0->on_complete = OF_EV_ONCOMP_MIGRATE_NEXT;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "migrate compile: %s", err);
	CHECK(strstr(hsc, "(ai_migrate ") != NULL, "migrate HS");

	free(ms);
	free(hsc);
}

static void case_phase_b_doors_coop_fades_and_titles(void)
{
	int32_t l0, l1, l2;
	int e0, e1, e2, i, found_ctrl = 0;
	struct of_event_def *ev0, *ev1, *ev2;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 40, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;
	e2 = g_forge.live_instances[l2].edit_entry_index;
	ev0 = openforge_events_get_mut(e0);
	ev1 = openforge_events_get_mut(e1);
	ev2 = openforge_events_get_mut(e2);
	CHECK(ev0 && ev1 && ev2, "events created");

	ev0->type = OF_EV_DOOR_SWITCH;
	ev0->door_action = OF_EV_DOOR_UNLOCK_POWER;
	ev0->door_trigger_mode = OF_EV_DOOR_TRIG_SWITCH;
	openforge_event_rebuild_default_kit(e0);

	ev1->type = OF_EV_TRIGGER_ZONE;
	ev1->trig_require_all = 1;
	ev1->trig_action = OF_EV_ACT_COOP_GATHER;
	openforge_event_rebuild_default_kit(e1);

	ev2->type = OF_EV_CUTSCENE_FLOW;
	ev2->flow_kind = OF_EV_FLOW_CUTSCENE;
	ev2->fade_ticks = 30;
	openforge_event_rebuild_default_kit(e2);

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "doors+fades compile: %s", err);
	CHECK(strstr(hsc, "(device_set_power ") != NULL && strstr(hsc, "(device_get_position ") != NULL, "power door + switch HS");
	for (i = 0; i < OPENFORGE_MAX_NAMED_OBJS; i++)
	{
		if (ms->named_objects[i].active && ms->named_objects[i].spawn_group_tag == 'ctrl' &&
			ms->named_objects[i].device_group_name[0])
			found_ctrl = 1;
	}
	CHECK(found_ctrl == 1, "ctrl switch named_object + device_group");
	CHECK(strstr(hsc, "(volume_test_objects_all ") != NULL && strstr(hsc, "(volume_teleport_players_not_inside ") != NULL, "coop gather HS");
	CHECK(strstr(hsc, "(fade_out 0.00 0.00 0.00 30)") != NULL && strstr(hsc, "(fade_in 0.00 0.00 0.00 30)") != NULL &&
		strstr(hsc, "(player_enable_input false)") != NULL && strstr(hsc, "(player_enable_input true)") != NULL, "cutscene fade + input");

	ev0->door_action = OF_EV_DOOR_POWER_OFF;
	ev2->flow_kind = OF_EV_FLOW_BSP_SWITCH;
	ev2->bsp_index = 1;
	ev2->fade_ticks = 15;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "bsp+power_off compile: %s", err);
	CHECK(strstr(hsc, "(fade_out 0.00 0.00 0.00 15)") != NULL && strstr(hsc, "(switch_bsp 1)") != NULL &&
		strstr(hsc, "(fade_in 0.00 0.00 0.00 15)") != NULL, "bsp switch fade");

	ev2->flow_kind = OF_EV_FLOW_TITLE_CARD;
	snprintf(ev2->message, sizeof(ev2->message), "%s", "The Silent Cartographer");
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "title card compile: %s", err);
	CHECK(strstr(hsc, "(cinematic_set_title ") != NULL, "cinematic_set_title HS");
	CHECK(ms->titles[0].active == 1 && strcmp(ms->titles[0].text, "The Silent Cartographer") == 0, "baked chapter title text");

	free(ms);
	free(hsc);
}

static void case_phase_c_audio_fx_and_helpers(void)
{
	int32_t l0, l1, l2;
	int e0, e1, e2, i, found_lsnd = 0, found_effe = 0;
	struct of_event_def *ev0, *ev1, *ev2;
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];
	int32_t nodes_one = 0, nodes_two = 0;

	reset_test_world();
	openforge_events_set_tag_resolver(NULL);
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	ev0 = openforge_events_get_mut(e0);
	CHECK(ev0 != NULL, "created ev0");
	ev0->type = OF_EV_AUDIO_FX;
	ev0->audio_fx_kind = OF_EV_AFX_MUSIC_START;
	openforge_event_rebuild_default_kit(e0);

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");

	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "music start compile: %s", err);
	CHECK(strstr(hsc, "(sound_looping_start ") != NULL, "sound_looping_start emitted");
	CHECK(strstr(hsc, "(script startup of_ev_boot") != NULL && strstr(hsc, "_boot ") == NULL, "single master of_ev_boot");
	for (i = 0; i < OPENFORGE_MAX_SCRIPT_TAG_IMPORTS; i++)
	{
		if (ms->script_tag_imports[i].active && ms->script_tag_imports[i].group_tag == 'lsnd')
			found_lsnd = 1;
	}
	CHECK(found_lsnd == 1, "music lsnd queued for import");

	ev0->audio_fx_kind = OF_EV_AFX_MUSIC_ALT;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "music alt: %s", err);
	CHECK(strstr(hsc, "(sound_looping_set_alternate ") != NULL, "sound_looping_set_alternate emitted");

	ev0->audio_fx_kind = OF_EV_AFX_MUSIC_STOP;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "music stop: %s", err);
	CHECK(strstr(hsc, "(sound_looping_stop ") != NULL, "sound_looping_stop emitted");

	ev0->audio_fx_kind = OF_EV_AFX_SOUND_SFX;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "sound sfx: %s", err);
	CHECK(strstr(hsc, "(sound_impulse_start ") != NULL, "sound_impulse_start emitted");

	ev0->audio_fx_kind = OF_EV_AFX_CAMERA_SHAKE;
	ev0->shake_preset = OF_EV_SHAKE_MEDIUM;
	ev0->afx_repeat = 1;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "camera shake: %s", err);
	CHECK(strstr(hsc, "(script static void of_h_shake_md") != NULL, "shared shake helper emitted");
	CHECK(strstr(hsc, "(of_h_shake_md)") != NULL, "shared shake call emitted");
	CHECK(strstr(hsc, "(script continuous ") != NULL, "repeat continuous script");

	ev0->afx_repeat = 0;
	ev0->audio_fx_kind = OF_EV_AFX_EFFECT_BURST;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "effect burst: %s", err);
	CHECK(strstr(hsc, "(effect_new ") != NULL && ms->flags[0].active, "effect_new + flag emitted");
	for (i = 0; i < OPENFORGE_MAX_SCRIPT_TAG_IMPORTS; i++)
	{
		if (ms->script_tag_imports[i].active && ms->script_tag_imports[i].group_tag == 'effe')
			found_effe = 1;
	}
	CHECK(found_effe == 1, "effe tag queued for import");

	ev0->audio_fx_kind = OF_EV_AFX_AI_DIALOGUE;
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "ai dialogue: %s", err);
	CHECK(strstr(hsc, "(ai_conversation ") != NULL, "ai_conversation emitted");
	CHECK(ms->conversations[0].active == 1 && ms->conversations[0].lines[0].sound_tag_path[0] != '\0',
		"dialogue conversation + sound_tag_path baked");

	/* Shared static helpers reduce node count across 2 cutscenes */
	reset_test_world();
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	e1 = g_forge.live_instances[l1].edit_entry_index;
	ev1 = openforge_events_get_mut(e1);
	ev1->type = OF_EV_CUTSCENE_FLOW;
	ev1->flow_kind = OF_EV_FLOW_CUTSCENE;
	ev1->fade_ticks = 30;
	openforge_event_rebuild_default_kit(e1);
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "cutscene 1 compile: %s", err);
	CHECK(strstr(hsc, "(script static void of_h_cine_in") != NULL, "cine helper emitted");
	CHECK(openforge_hs_validate_source_safety(hsc, &nodes_one, NULL, NULL, err, sizeof(err)) == 1, "validate cut1");

	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	e2 = g_forge.live_instances[l2].edit_entry_index;
	ev2 = openforge_events_get_mut(e2);
	ev2->type = OF_EV_CUTSCENE_FLOW;
	ev2->flow_kind = OF_EV_FLOW_CUTSCENE;
	ev2->fade_ticks = 30;
	openforge_event_rebuild_default_kit(e2);
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "cutscene 2 compile: %s", err);
	CHECK(openforge_hs_validate_source_safety(hsc, &nodes_two, NULL, NULL, err, sizeof(err)) == 1, "validate cut2");
	CHECK(nodes_two < nodes_one * 2, "shared static helpers saved nodes (%ld vs 2*%ld)", (long)nodes_two, (long)nodes_one);

	free(ms);
	free(hsc);
}

static void case_phase_c_multi_chain_and_roundtrip(void)
{
	int32_t l0, l1, l2, l3;
	int e0, e1, e2, e3;
	struct of_event_def *ev0, *ev1, *ev2, *ev3;
	struct openforge_mission_state *ms;
	char *hsc, *txt;
	char line[768], err[256];
	FILE *fp;

	reset_test_world();
	l0 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 0, 0, 0, 0, 0, 0, 0, 0);
	l1 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 10, 0, 0, 0, 0, 0, 0, 0);
	l2 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 20, 0, 0, 0, 0, 0, 0, 0);
	l3 = forge_3d_spawn_object_at(FORGE_GROUP_EVENT, FORGE_EVENT_MARKER_PATH, 1, 30, 0, 0, 0, 0, 0, 0, 0);
	e0 = g_forge.live_instances[l0].edit_entry_index;
	e1 = g_forge.live_instances[l1].edit_entry_index;
	e2 = g_forge.live_instances[l2].edit_entry_index;
	e3 = g_forge.live_instances[l3].edit_entry_index;
	ev0 = openforge_events_get_mut(e0);
	ev1 = openforge_events_get_mut(e1);
	ev2 = openforge_events_get_mut(e2);
	ev3 = openforge_events_get_mut(e3);
	CHECK(ev0 && ev1 && ev2 && ev3, "created 4 events");

	ev0->type = OF_EV_TRIGGER_ZONE;
	ev0->trig_action = OF_EV_ACT_NEXT_EV;
	ev0->chain_next_event = (int16_t)e1;
	ev0->chain_extra[0] = (int16_t)e2;
	ev0->chain_extra[1] = (int16_t)e3;
	openforge_event_rebuild_default_kit(e0);

	snprintf(ev0->name, sizeof(ev0->name), "%s", "fan_trig");
	snprintf(ev1->name, sizeof(ev1->name), "%s", "fan_ai");
	ev1->start_trigger = 2;
	snprintf(ev2->name, sizeof(ev2->name), "%s", "fan_fx");
	ev2->type = OF_EV_AUDIO_FX;
	ev2->audio_fx_kind = OF_EV_AFX_MUSIC_ALT;
	ev2->shake_preset = OF_EV_SHAKE_HEAVY;
	ev2->afx_repeat = 1;
	ev2->start_trigger = 2;
	snprintf(ev2->item_tag_path, sizeof(ev2->item_tag_path), "%s", "levels\\b30\\music\\b30_01");
	snprintf(ev2->item_source_map, sizeof(ev2->item_source_map), "%s", "maps/b30.map");
	ev2->item_group_tag = 'lsnd';
	snprintf(ev3->name, sizeof(ev3->name), "%s", "fan_door");
	ev3->type = OF_EV_DOOR_SWITCH;
	ev3->door_action = OF_EV_DOOR_OPEN;

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1, "multi-chain compile: %s", err);
	CHECK(strstr(hsc, "(wake fan_ai_run)") != NULL, "wake primary chain");
	CHECK(strstr(hsc, "(wake fan_fx_run)") != NULL, "wake chain_extra[0]");
	CHECK(strstr(hsc, "(wake fan_door_run)") != NULL, "wake chain_extra[1]");

	/* .ofproj roundtrip preserves Phase C fields */
	fp = tmpfile();
	CHECK(fp != NULL, "tmpfile");
	CHECK(openforge_events_write_ofproj(fp) == 4, "wrote 4 events");
	rewind(fp);
	reset_test_world();
	while (fgets(line, sizeof(line), fp) != NULL)
		openforge_events_parse_ofproj_line(line);
	fclose(fp);
	CHECK(openforge_events_count() == 4, "ofproj reloaded 4");
	CHECK(openforge_events_get(0)->chain_extra[0] == 2 && openforge_events_get(0)->chain_extra[1] == 3, "ofproj chain_extra");
	CHECK(openforge_events_get(2)->audio_fx_kind == OF_EV_AFX_MUSIC_ALT &&
		openforge_events_get(2)->shake_preset == OF_EV_SHAKE_HEAVY &&
		openforge_events_get(2)->afx_repeat == 1, "ofproj afx fields");
	CHECK(strcmp(openforge_events_get(2)->item_tag_path, "levels\\b30\\music\\b30_01") == 0, "ofproj custom lsnd");

	/* .txt roundtrip + deleting chained event clears chain_extra */
	txt = (char *)calloc(1, 32768u);
	CHECK(txt != NULL, "alloc txt");
	openforge_events_save_lines(txt, 32768u);
	CHECK(strstr(txt, "EVB|") != NULL, "txt contains EVB|");
	reset_test_world();
	{
		char *p = txt;
		while (p && *p)
		{
			char *nl = strpbrk(p, "\r\n");
			if (nl) *nl = '\0';
			if (*p) openforge_events_load_line(p);
			p = nl ? nl + 1 : NULL;
		}
	}
	free(txt);
	openforge_events_rebind_live_after_load();
	CHECK(openforge_events_get(0)->chain_extra[0] == 2 && openforge_events_get(0)->chain_extra[1] == 3, "txt chain_extra");
	CHECK(openforge_events_get(2)->afx_repeat == 1 && openforge_events_get(2)->shake_preset == OF_EV_SHAKE_HEAVY, "txt afx");

	forge_3d_delete_instance(openforge_events_get(2)->core_live_idx, 0);
	CHECK(openforge_events_get(0)->chain_extra[0] == -1, "deleted target clears chain_extra[0]");

	free(ms);
	free(hsc);
}

static void case_phase_c_mission_recipes(void)
{
	float orig[3] = { 10.0f, 20.0f, 1.0f };
	struct openforge_mission_state *ms;
	char *hsc;
	char err[256];
	int r, spawned;
	static int const expected_sp[OF_EV_RECIPE_COUNT] = { 3, 5, 3, 5 };

	ms = (struct openforge_mission_state *)calloc(1, sizeof(*ms));
	hsc = (char *)calloc(1, 32768u);
	CHECK(ms && hsc, "alloc");

	for (r = 0; r < OF_EV_RECIPE_COUNT; r++)
	{
		reset_test_world();
		spawned = openforge_events_spawn_recipe(r, orig, 0.0f, OF_EV_CTX_SP);
		CHECK(spawned == expected_sp[r], "recipe %d spawned %d vs %d", r, spawned, expected_sp[r]);
		CHECK(openforge_events_count() == expected_sp[r], "recipe %d count %d", r, openforge_events_count());
		memset(ms, 0, sizeof(*ms));
		CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_SP, err, sizeof(err)) == 1,
			"recipe %d SP compile: %s", r, err);
		CHECK(openforge_hs_validate_source_safety(hsc, NULL, NULL, NULL, err, sizeof(err)) == 1,
			"recipe %d HS validate: %s", r, err);
	}

	/* Holdout Defense in MP mode skips SP-only checkpoint and compiles cleanly */
	reset_test_world();
	spawned = openforge_events_spawn_recipe(OF_EV_RECIPE_HOLDOUT_DEFENSE, orig, 0.5f, OF_EV_CTX_MP);
	CHECK(spawned == 4, "MP holdout spawned 4 events (got %d)", spawned);
	memset(ms, 0, sizeof(*ms));
	CHECK(openforge_events_compile_all(ms, hsc, 32768u, OF_EV_CTX_MP, err, sizeof(err)) == 1,
		"MP holdout compile: %s", err);

	free(ms);
	free(hsc);
}

int main(int argc, char **argv)
{
	char const *c = (argc > 1) ? argv[1] : "";
	if (strcmp(c, "auto_naming") == 0) case_auto_naming();
	else if (strcmp(c, "default_kits_all_8_types") == 0) case_default_kits_all_8_types();
	else if (strcmp(c, "welded_drag_and_unweld") == 0) case_welded_drag_and_unweld();
	else if (strcmp(c, "copy_child_mesh_and_override") == 0) case_copy_child_mesh_and_override();
	else if (strcmp(c, "ofproj_and_txt_roundtrip") == 0) case_ofproj_and_txt_roundtrip();
	else if (strcmp(c, "compile_all_8_sp_and_ff") == 0) case_compile_all_8_sp_and_ff();
	else if (strcmp(c, "compile_mp_guards_and_cutscene_block") == 0) case_compile_mp_guards_and_cutscene_block();
	else if (strcmp(c, "stock_actor_paths_and_resolver") == 0) case_stock_actor_paths_and_resolver();
	else if (strcmp(c, "custom_tags_copy_and_roundtrip") == 0) case_custom_tags_copy_and_roundtrip();
	else if (strcmp(c, "phase_b_dropship_and_crew") == 0) case_phase_b_dropship_and_crew();
	else if (strcmp(c, "phase_b_behaviors_and_difficulty") == 0) case_phase_b_behaviors_and_difficulty();
	else if (strcmp(c, "phase_b_doors_coop_fades_and_titles") == 0) case_phase_b_doors_coop_fades_and_titles();
	else if (strcmp(c, "phase_c_audio_fx_and_helpers") == 0) case_phase_c_audio_fx_and_helpers();
	else if (strcmp(c, "phase_c_multi_chain_and_roundtrip") == 0) case_phase_c_multi_chain_and_roundtrip();
	else if (strcmp(c, "phase_c_mission_recipes") == 0) case_phase_c_mission_recipes();
	else
	{
		fprintf(stderr, "Unknown case: %s\n", c);
		return 2;
	}
	return 0;
}
