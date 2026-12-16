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
	static int const expected_total[OF_EV_TYPE_COUNT] = { 2, 3, 4, 4, 2, 2, 3, 2 };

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
	else
	{
		fprintf(stderr, "Unknown case: %s\n", c);
		return 2;
	}
	return 0;
}
