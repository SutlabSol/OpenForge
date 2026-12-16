/*
 * OPENFORGE_EVENTS_UI.C
 *
 * Compact Small-Font [V] Properties Menu for Core Event Markers and
 * Welded Child Points (CONTEXT-SPECIFIC OPTIONS, INLINE NAME EDITOR,
 * SUB-PAGES, LIVE HALOSCRIPT PREVIEW, CHILD INHERIT/CUSTOM OVERRIDES).
 */

#include "cseries.h"
#include "openforge_engine.h"
#include "openforge_events.h"
#include "openforge_hs_gen.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_str_box(int large, long font, short x0, short y0, short x1, short y1, int align, char const *ascii, uint32_t argb);
extern void openforge_ui_draw_row_bar(int sel, short x0, short y0, short x1, short y1);
extern void openforge_ui_draw_rect(short x0, short y0, short x1, short y1, uint32_t argb);
extern void forge_set_status(char const *fmt, ...);

enum
{
	EV_PAGE_MAIN = 0,
	EV_PAGE_SQUAD,
	EV_PAGE_WAVES,
	EV_PAGE_ONCOMP,
	EV_PAGE_ADD_CHILD,
	EV_PAGE_PREVIEW
};

enum
{
	ROW_EV_TYPE = 0,
	ROW_EV_NAME,
	ROW_EV_WELDED,
	ROW_EV_ENABLED,
	/* Trigger Zone */
	ROW_EV_TRIG_MODE,
	ROW_EV_TRIG_WHO,
	ROW_EV_TRIG_ACT,
	ROW_EV_TRIG_DELAY,
	/* AI / Waves / Dropship */
	ROW_EV_START_WHEN,
	ROW_EV_FF_PATTERN,
	ROW_EV_SHIP_KIND,
	ROW_EV_SHIP_WAIT,
	ROW_EV_PAGE_SQUAD,
	ROW_EV_PAGE_WAVES,
	ROW_EV_PAGE_ONCOMP,
	/* Door / Switch */
	ROW_EV_DOOR_ACT,
	ROW_EV_DOOR_REQ_CLR,
	ROW_EV_DOOR_LINK,
	/* Objective / Nav */
	ROW_EV_OBJ_KIND,
	ROW_EV_NAV_ICON,
	ROW_EV_OBJ_HUD,
	ROW_EV_OBJ_SLOT,
	/* Cutscene / Flow */
	ROW_EV_FLOW_KIND,
	ROW_EV_FLOW_BSP,
	ROW_EV_FLOW_FADE,
	ROW_EV_FLOW_SKIP,
	/* Item / Vehicle */
	ROW_EV_ITEM_PRESET,
	ROW_EV_ITEM_TRIG,
	ROW_EV_ITEM_RESPAWN,
	/* Shared Footer Actions */
	ROW_EV_REBUILD_KIT,
	ROW_EV_PAGE_ADD_CHILD,
	ROW_EV_PAGE_PREVIEW,
	ROW_EV_DELETE_EVENT,
	/* Subpage: Squad */
	ROW_SQ_PRESET,
	ROW_SQ_B_PRESET,
	ROW_SQ_COUNT,
	ROW_SQ_BEHAVIOR,
	ROW_SQ_TEAM,
	ROW_SQ_BACK,
	/* Subpage: Waves */
	ROW_WV_MAX,
	ROW_WV_DELAY,
	ROW_WV_BACK,
	/* Subpage: On Complete */
	ROW_OC_ACTION,
	ROW_OC_CHAIN,
	ROW_OC_BACK,
	/* Subpage: Add Child */
	ROW_AC_TRIG_BOX,
	ROW_AC_ENEMY,
	ROW_AC_SQUAD_B,
	ROW_AC_FIRE_POS,
	ROW_AC_WAYPOINT,
	ROW_AC_DROP_STOP,
	ROW_AC_CAMERA,
	ROW_AC_NAV,
	ROW_AC_TARGET_OBJ,
	ROW_AC_TELE_DEST,
	ROW_AC_BACK,
	/* Subpage: Preview */
	ROW_PV_SCROLL,
	ROW_PV_CONTEXT,
	ROW_PV_BACK,
	/* Child Main Page */
	ROW_CH_PARENT,
	ROW_CH_OVERRIDE,
	ROW_CH_SQ_PRESET,
	ROW_CH_COUNT,
	ROW_CH_TEAM,
	ROW_CH_BOX_X,
	ROW_CH_BOX_Y,
	ROW_CH_BOX_Z,
	ROW_CH_ORDER,
	ROW_CH_CAM_FOV,
	ROW_CH_CAM_HOLD,
	ROW_CH_ITEM_PRESET,
	ROW_CH_SELECT_PARENT,
	ROW_CH_DELETE_CHILD
};

static struct
{
	int32_t target_live;
	int page;
	int cursor;
	int editing_name;
	char edit_buf[OPENFORGE_EVENT_NAME_MAX];
	int preview_ctx;
	int preview_scroll;
	int preview_nodes;
	char preview_buf[4096];
} s_ev_ui = { -1, EV_PAGE_MAIN, 0, 0, "", OF_EV_CTX_AUTO, 0, 0, "" };

static char const *const s_prefix_table[OF_EV_TYPE_COUNT] = {
	"trig_", "enc_", "wave_", "drop_", "door_", "obj_", "cut_", "item_"
};

static int has_default_type_prefix(char const *name, int type)
{
	if (type < 0 || type >= OF_EV_TYPE_COUNT || !name)
		return 0;
	return _strnicmp(name, s_prefix_table[type], strlen(s_prefix_table[type])) == 0;
}

static void refresh_preview_buffer(int event_idx)
{
	int ctx = (s_ev_ui.preview_ctx == OF_EV_CTX_AUTO)
		? openforge_events_detect_context_mode()
		: s_ev_ui.preview_ctx;
	int32_t n_nodes = 0, n_scr = 0, n_glob = 0;
	char err[128];

	s_ev_ui.preview_buf[0] = '\0';
	s_ev_ui.preview_nodes = 0;
	s_ev_ui.preview_scroll = 0;
	if (!openforge_events_preview_hsc(event_idx, ctx, s_ev_ui.preview_buf, sizeof(s_ev_ui.preview_buf)))
	{
		snprintf(s_ev_ui.preview_buf, sizeof(s_ev_ui.preview_buf),
			"; Blocked in %s mode (SP / Co-op Only)", openforge_events_context_label(ctx));
		return;
	}
	if (openforge_hs_validate_source_safety(s_ev_ui.preview_buf, &n_nodes, &n_scr, &n_glob, err, sizeof(err)))
		s_ev_ui.preview_nodes = (int)n_nodes;
	else
		s_ev_ui.preview_nodes = -1;
}

static int build_core_rows(struct of_event_def const *ev, int *rows, int cap)
{
	int n = 0;
#define ADD_R(x) do { if (n < cap) rows[n++] = (x); } while (0)
	if (s_ev_ui.page == EV_PAGE_SQUAD)
	{
		ADD_R(ROW_SQ_PRESET);
		ADD_R(ROW_SQ_B_PRESET);
		ADD_R(ROW_SQ_COUNT);
		ADD_R(ROW_SQ_BEHAVIOR);
		ADD_R(ROW_SQ_TEAM);
		ADD_R(ROW_SQ_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_WAVES)
	{
		ADD_R(ROW_WV_MAX);
		ADD_R(ROW_WV_DELAY);
		ADD_R(ROW_WV_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_ONCOMP)
	{
		ADD_R(ROW_OC_ACTION);
		ADD_R(ROW_OC_CHAIN);
		ADD_R(ROW_OC_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_ADD_CHILD)
	{
		ADD_R(ROW_AC_TRIG_BOX);
		ADD_R(ROW_AC_ENEMY);
		ADD_R(ROW_AC_SQUAD_B);
		ADD_R(ROW_AC_FIRE_POS);
		ADD_R(ROW_AC_WAYPOINT);
		ADD_R(ROW_AC_DROP_STOP);
		ADD_R(ROW_AC_CAMERA);
		ADD_R(ROW_AC_NAV);
		ADD_R(ROW_AC_TARGET_OBJ);
		ADD_R(ROW_AC_TELE_DEST);
		ADD_R(ROW_AC_BACK);
		return n;
	}
	if (s_ev_ui.page == EV_PAGE_PREVIEW)
	{
		ADD_R(ROW_PV_CONTEXT);
		ADD_R(ROW_PV_SCROLL);
		ADD_R(ROW_PV_BACK);
		return n;
	}

	/* EV_PAGE_MAIN */
	ADD_R(ROW_EV_TYPE);
	ADD_R(ROW_EV_NAME);
	ADD_R(ROW_EV_WELDED);
	ADD_R(ROW_EV_ENABLED);

	switch (ev->type)
	{
	case OF_EV_TRIGGER_ZONE:
		ADD_R(ROW_EV_TRIG_MODE);
		ADD_R(ROW_EV_TRIG_WHO);
		ADD_R(ROW_EV_TRIG_ACT);
		ADD_R(ROW_EV_TRIG_DELAY);
		ADD_R(ROW_OC_CHAIN);
		break;
	case OF_EV_AI_ENCOUNTER:
		ADD_R(ROW_EV_START_WHEN);
		ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_WAVES);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_FIREFIGHT_WAVE:
		ADD_R(ROW_EV_FF_PATTERN);
		ADD_R(ROW_EV_PAGE_WAVES);
		ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_DROPSHIP:
		ADD_R(ROW_EV_SHIP_KIND);
		ADD_R(ROW_EV_START_WHEN);
		ADD_R(ROW_EV_SHIP_WAIT);
		ADD_R(ROW_EV_PAGE_SQUAD);
		ADD_R(ROW_EV_PAGE_ONCOMP);
		break;
	case OF_EV_DOOR_SWITCH:
		ADD_R(ROW_EV_DOOR_ACT);
		ADD_R(ROW_EV_DOOR_REQ_CLR);
		ADD_R(ROW_EV_DOOR_LINK);
		ADD_R(ROW_OC_CHAIN);
		break;
	case OF_EV_OBJECTIVE_NAV:
		ADD_R(ROW_EV_OBJ_KIND);
		ADD_R(ROW_EV_NAV_ICON);
		ADD_R(ROW_EV_OBJ_HUD);
		ADD_R(ROW_EV_OBJ_SLOT);
		break;
	case OF_EV_CUTSCENE_FLOW:
		ADD_R(ROW_EV_FLOW_KIND);
		if (ev->flow_kind == OF_EV_FLOW_BSP_SWITCH)
			ADD_R(ROW_EV_FLOW_BSP);
		ADD_R(ROW_EV_FLOW_FADE);
		ADD_R(ROW_EV_FLOW_SKIP);
		ADD_R(ROW_OC_CHAIN);
		break;
	case OF_EV_ITEM_VEHICLE:
		ADD_R(ROW_EV_ITEM_PRESET);
		ADD_R(ROW_EV_ITEM_TRIG);
		ADD_R(ROW_EV_ITEM_RESPAWN);
		break;
	default:
		break;
	}

	ADD_R(ROW_EV_REBUILD_KIT);
	ADD_R(ROW_EV_PAGE_ADD_CHILD);
	ADD_R(ROW_EV_PAGE_PREVIEW);
	ADD_R(ROW_EV_DELETE_EVENT);
#undef ADD_R
	return n;
}

static int build_child_rows(struct of_event_child const *c, int *rows, int cap)
{
	int n = 0;
#define ADD_R(x) do { if (n < cap) rows[n++] = (x); } while (0)
	ADD_R(ROW_CH_PARENT);
	ADD_R(ROW_CH_OVERRIDE);
	if (c->override_mode)
	{
		if (c->role == OF_EVC_ENEMY_SPAWN || c->role == OF_EVC_SQUAD_B_SPAWN)
		{
			ADD_R(ROW_CH_SQ_PRESET);
			ADD_R(ROW_CH_COUNT);
			ADD_R(ROW_CH_TEAM);
		}
		else if (c->role == OF_EVC_TRIGGER_BOX)
		{
			ADD_R(ROW_CH_BOX_X);
			ADD_R(ROW_CH_BOX_Y);
			ADD_R(ROW_CH_BOX_Z);
		}
		else if (c->role == OF_EVC_CAMERA_POINT)
		{
			ADD_R(ROW_CH_ORDER);
			ADD_R(ROW_CH_CAM_FOV);
			ADD_R(ROW_CH_CAM_HOLD);
		}
		else if (c->role == OF_EVC_PATROL_WAYPOINT || c->role == OF_EVC_DROPSHIP_STOP || c->role == OF_EVC_NAV_FLAG)
		{
			ADD_R(ROW_CH_ORDER);
		}
		else if (c->role == OF_EVC_TARGET_OBJECT)
		{
			ADD_R(ROW_CH_ITEM_PRESET);
		}
	}
	ADD_R(ROW_CH_SELECT_PARENT);
	ADD_R(ROW_CH_DELETE_CHILD);
#undef ADD_R
	return n;
}

/* ---------- Public Hooks */

int openforge_events_is_props_target(int32_t live_idx)
{
	int is_core = 0, idx = -1;
	return openforge_events_find_by_live(live_idx, &is_core, &idx);
}

void openforge_events_props_open(int32_t live_idx)
{
	s_ev_ui.target_live = live_idx;
	s_ev_ui.page = EV_PAGE_MAIN;
	s_ev_ui.cursor = 0;
	s_ev_ui.editing_name = 0;
	s_ev_ui.edit_buf[0] = '\0';
	s_ev_ui.preview_scroll = 0;
	s_ev_ui.preview_buf[0] = '\0';
}

void openforge_events_props_close(void)
{
	s_ev_ui.editing_name = 0;
	s_ev_ui.page = EV_PAGE_MAIN;
	s_ev_ui.cursor = 0;
}

int openforge_events_props_back(void)
{
	if (s_ev_ui.editing_name)
	{
		s_ev_ui.editing_name = 0;
		return 1;
	}
	if (s_ev_ui.page != EV_PAGE_MAIN)
	{
		s_ev_ui.page = EV_PAGE_MAIN;
		s_ev_ui.cursor = 0;
		return 1;
	}
	return 0;
}

int openforge_events_props_is_editing_text(void)
{
	return s_ev_ui.editing_name != 0;
}

int openforge_events_props_handle_char(char ch)
{
	size_t len;
	if (!s_ev_ui.editing_name)
		return 0;
	len = strlen(s_ev_ui.edit_buf);
	if (ch == '\b')
	{
		if (len > 0)
			s_ev_ui.edit_buf[len - 1] = '\0';
		return 1;
	}
	if ((isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == ' ') &&
		len + 1 < sizeof(s_ev_ui.edit_buf))
	{
		char mapped = (ch == '-' || ch == ' ') ? '_' : (char)tolower((unsigned char)ch);
		s_ev_ui.edit_buf[len] = mapped;
		s_ev_ui.edit_buf[len + 1] = '\0';
		return 1;
	}
	return 0;
}

static int wrap_step(int cur, int count, int dir)
{
	if (count <= 0)
		return 0;
	return (cur + count + (dir < 0 ? -1 : 1)) % count;
}

static float clampf_val(float v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

int openforge_events_props_input(
	int32_t live_idx,
	int up_edge, int down_edge,
	int left_edge, int right_edge,
	int left_hold, int right_hold,
	int select_edge, int back_edge, int del_edge)
{
	int is_core = 0, idx = -1;
	int rows[24];
	int row_count, rcode;
	int step_dir = left_edge ? -1 : (right_edge || select_edge ? 1 : 0);
	int hold_dir = left_hold ? -1 : (right_hold ? 1 : 0);

	(void)del_edge;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
		return 0;
	if (s_ev_ui.target_live != live_idx)
		openforge_events_props_open(live_idx);

	/* Inline name text editing */
	if (is_core && s_ev_ui.editing_name)
	{
		struct of_event_def *ev = openforge_events_get_mut(idx);
		if (select_edge && ev)
		{
			char final_name[OPENFORGE_EVENT_NAME_MAX];
			openforge_events_make_unique_name(idx, s_ev_ui.edit_buf, final_name, sizeof(final_name));
			snprintf(ev->name, sizeof(ev->name), "%s", final_name);
			s_ev_ui.editing_name = 0;
			forge_set_status("Event renamed to '%s'", ev->name);
		}
		else if (back_edge)
		{
			s_ev_ui.editing_name = 0;
		}
		return 1;
	}

	if (is_core)
	{
		struct of_event_def *ev = openforge_events_get_mut(idx);
		if (!ev)
			return 0;
		row_count = build_core_rows(ev, rows, 24);
		if (row_count <= 0)
			return 0;
		if (s_ev_ui.cursor >= row_count)
			s_ev_ui.cursor = row_count - 1;
		if (up_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor == 0) ? (row_count - 1) : (s_ev_ui.cursor - 1);
		if (down_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor + 1 >= row_count) ? 0 : (s_ev_ui.cursor + 1);
		if (back_edge)
		{
			if (s_ev_ui.page != EV_PAGE_MAIN)
			{
				s_ev_ui.page = EV_PAGE_MAIN;
				s_ev_ui.cursor = 0;
				return 1;
			}
			return 2; /* Request panel close */
		}

		rcode = rows[s_ev_ui.cursor];
		switch (rcode)
		{
		case ROW_EV_TYPE:
			if (left_edge || right_edge || select_edge)
			{
				int old_type = ev->type;
				int new_type = wrap_step(ev->type, OF_EV_TYPE_COUNT, left_edge ? -1 : 1);
				ev->type = (uint8_t)new_type;
				if (has_default_type_prefix(ev->name, old_type))
				{
					char nb[OPENFORGE_EVENT_NAME_MAX];
					snprintf(nb, sizeof(nb), "%s01", s_prefix_table[new_type]);
					openforge_events_make_unique_name(idx, nb, ev->name, sizeof(ev->name));
				}
				openforge_event_rebuild_default_kit(idx);
				forge_set_status("Event '%s' -> %s kit rebuilt", ev->name, openforge_event_type_name(new_type));
			}
			break;
		case ROW_EV_NAME:
			if (select_edge)
			{
				s_ev_ui.editing_name = 1;
				snprintf(s_ev_ui.edit_buf, sizeof(s_ev_ui.edit_buf), "%s", ev->name);
			}
			break;
		case ROW_EV_WELDED:
			if (step_dir) ev->welded_kit = !ev->welded_kit;
			break;
		case ROW_EV_ENABLED:
			if (step_dir) ev->enabled = !ev->enabled;
			break;
		case ROW_EV_TRIG_MODE:
			if (step_dir) ev->trig_mode = (uint8_t)wrap_step(ev->trig_mode, OF_EV_TRIG_MODE_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_WHO:
			if (step_dir) ev->trig_who = (uint8_t)wrap_step(ev->trig_who, OF_EV_TRIG_WHO_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_ACT:
			if (step_dir) ev->trig_action = (uint8_t)wrap_step(ev->trig_action, OF_EV_ACT_COUNT, step_dir);
			break;
		case ROW_EV_TRIG_DELAY:
			if (step_dir) ev->delay_sec = (uint8_t)wrap_step(ev->delay_sec, 31, step_dir);
			break;
		case ROW_EV_START_WHEN:
			if (step_dir) ev->start_trigger = (uint8_t)wrap_step(ev->start_trigger, 3, step_dir);
			break;
		case ROW_EV_FF_PATTERN:
			if (step_dir) ev->squad_preset = (uint8_t)wrap_step(ev->squad_preset, OF_EV_FF_PATTERN_COUNT, step_dir);
			break;
		case ROW_EV_SHIP_KIND:
			if (step_dir) ev->ship_kind = (uint8_t)wrap_step(ev->ship_kind, OF_EV_SHIP_COUNT, step_dir);
			break;
		case ROW_EV_SHIP_WAIT:
			if (step_dir) ev->ship_unload_wait_sec = (uint8_t)wrap_step(ev->ship_unload_wait_sec, 21, step_dir);
			break;
		case ROW_EV_DOOR_ACT:
			if (step_dir) ev->door_action = (uint8_t)wrap_step(ev->door_action, OF_EV_DOOR_COUNT, step_dir);
			break;
		case ROW_EV_DOOR_REQ_CLR:
			if (step_dir) ev->door_require_clear = !ev->door_require_clear;
			break;
		case ROW_EV_DOOR_LINK:
			if (select_edge || left_edge || right_edge)
			{
				int32_t nearest = openforge_events_pick_nearest_door(ev->pos, 25.0f);
				ev->linked_object_live_idx = nearest;
				forge_set_status(nearest >= 0 ? "Linked Door/Object #%d" : "Auto-nearest Door mode", (int)nearest);
			}
			break;
		case ROW_EV_OBJ_KIND:
			if (step_dir) ev->obj_kind = (uint8_t)wrap_step(ev->obj_kind, OF_EV_OBJ_KIND_COUNT, step_dir);
			break;
		case ROW_EV_NAV_ICON:
			if (step_dir) ev->nav_icon = (uint8_t)wrap_step(ev->nav_icon, OF_EV_NAV_ICON_COUNT, step_dir);
			break;
		case ROW_EV_OBJ_HUD:
			if (step_dir) ev->show_objective_hud = !ev->show_objective_hud;
			break;
		case ROW_EV_OBJ_SLOT:
			if (step_dir) ev->obj_slot = (uint8_t)wrap_step(ev->obj_slot, 8, step_dir);
			break;
		case ROW_EV_FLOW_KIND:
			if (step_dir) ev->flow_kind = (uint8_t)wrap_step(ev->flow_kind, OF_EV_FLOW_COUNT, step_dir);
			break;
		case ROW_EV_FLOW_BSP:
			if (step_dir) ev->bsp_index = (uint8_t)wrap_step(ev->bsp_index, 8, step_dir);
			break;
		case ROW_EV_FLOW_FADE:
			if (step_dir)
			{
				int ft = (int)ev->fade_ticks + step_dir * 15;
				if (ft < 0) ft = 120;
				if (ft > 120) ft = 0;
				ev->fade_ticks = (uint8_t)ft;
			}
			break;
		case ROW_EV_FLOW_SKIP:
			if (step_dir) ev->skippable = !ev->skippable;
			break;
		case ROW_EV_ITEM_PRESET:
			if (step_dir) ev->spawn_preset = (uint8_t)wrap_step(ev->spawn_preset, OF_EV_SPAWN_PRESET_COUNT, step_dir);
			break;
		case ROW_EV_ITEM_TRIG:
			if (step_dir) ev->spawn_trigger = (uint8_t)wrap_step(ev->spawn_trigger, 3, step_dir);
			break;
		case ROW_EV_ITEM_RESPAWN:
			if (step_dir)
			{
				int rs = (int)ev->respawn_sec + step_dir * 15;
				if (rs < 0) rs = 120;
				if (rs > 120) rs = 0;
				ev->respawn_sec = (uint8_t)rs;
			}
			break;
		case ROW_EV_PAGE_SQUAD:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_SQUAD; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_WAVES:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_WAVES; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_ONCOMP:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_ONCOMP; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_ADD_CHILD:
			if (select_edge || right_edge) { s_ev_ui.page = EV_PAGE_ADD_CHILD; s_ev_ui.cursor = 0; }
			break;
		case ROW_EV_PAGE_PREVIEW:
			if (select_edge || right_edge)
			{
				s_ev_ui.page = EV_PAGE_PREVIEW;
				s_ev_ui.cursor = 0;
				refresh_preview_buffer(idx);
			}
			break;
		case ROW_EV_REBUILD_KIT:
			if (select_edge)
			{
				openforge_event_rebuild_default_kit(idx);
				forge_set_status("Rebuilt default kit for '%s'", ev->name);
			}
			break;
		case ROW_EV_DELETE_EVENT:
			if (select_edge)
			{
				forge_3d_delete_instance(live_idx, 1);
				return 2;
			}
			break;
		/* Subpages */
		case ROW_SQ_PRESET:
			if (step_dir) ev->squad_preset = (uint8_t)wrap_step(ev->squad_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
			break;
		case ROW_SQ_B_PRESET:
			if (step_dir) ev->squad_b_preset = (uint8_t)wrap_step(ev->squad_b_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
			break;
		case ROW_SQ_COUNT:
			if (step_dir)
			{
				int c = (int)ev->spawn_count + step_dir;
				if (c < 1) c = 6;
				if (c > 6) c = 1;
				ev->spawn_count = (uint8_t)c;
			}
			break;
		case ROW_SQ_BEHAVIOR:
			if (step_dir) ev->behavior = (uint8_t)wrap_step(ev->behavior, OF_EV_AI_BEHAVIOR_COUNT, step_dir);
			break;
		case ROW_SQ_TEAM:
			if (step_dir) ev->team_mode = !ev->team_mode;
			break;
		case ROW_WV_MAX:
			if (step_dir)
			{
				int mw = (int)ev->max_waves + step_dir;
				if (mw < 1) mw = 10;
				if (mw > 10) mw = 1;
				ev->max_waves = (uint8_t)mw;
			}
			break;
		case ROW_WV_DELAY:
			if (step_dir)
			{
				int wd = (int)ev->wave_delay_sec + step_dir * 2;
				if (wd < 2) wd = 30;
				if (wd > 30) wd = 2;
				ev->wave_delay_sec = (uint8_t)wd;
			}
			break;
		case ROW_OC_ACTION:
			if (step_dir) ev->on_complete = (uint8_t)wrap_step(ev->on_complete, OF_EV_ONCOMP_COUNT, step_dir);
			break;
		case ROW_OC_CHAIN:
			if (step_dir)
			{
				int cand = ev->chain_next_event;
				int tries;
				for (tries = 0; tries <= OPENFORGE_MAX_EVENTS + 1; tries++)
				{
					cand += (step_dir > 0 ? 1 : -1);
					if (cand >= OPENFORGE_MAX_EVENTS) cand = -1;
					if (cand < -1) cand = OPENFORGE_MAX_EVENTS - 1;
					if (cand == -1) { ev->chain_next_event = -1; break; }
					if (cand != idx && openforge_events_get(cand) != NULL)
					{
						ev->chain_next_event = (int16_t)cand;
						break;
					}
				}
			}
			break;
		case ROW_AC_TRIG_BOX:
		case ROW_AC_ENEMY:
		case ROW_AC_SQUAD_B:
		case ROW_AC_FIRE_POS:
		case ROW_AC_WAYPOINT:
		case ROW_AC_DROP_STOP:
		case ROW_AC_CAMERA:
		case ROW_AC_NAV:
		case ROW_AC_TARGET_OBJ:
		case ROW_AC_TELE_DEST:
			if (select_edge)
			{
				int role = rcode - ROW_AC_TRIG_BOX;
				float p[3];
				p[0] = ev->pos[0] + 2.5f;
				p[1] = ev->pos[1];
				p[2] = ev->pos[2] + (role == OF_EVC_CAMERA_POINT || role == OF_EVC_DROPSHIP_STOP ? 2.0f : 0.25f);
				if (openforge_event_add_child(idx, role, p, ev->yaw, NULL, 1) >= 0)
					forge_set_status("Added %s to '%s'", openforge_event_child_role_name(role), ev->name);
			}
			break;
		case ROW_PV_CONTEXT:
			if (step_dir)
			{
				s_ev_ui.preview_ctx = wrap_step(s_ev_ui.preview_ctx, 4, step_dir);
				refresh_preview_buffer(idx);
			}
			break;
		case ROW_PV_SCROLL:
			if (step_dir || hold_dir)
			{
				int d = step_dir ? step_dir : hold_dir;
				s_ev_ui.preview_scroll += d * 3;
				if (s_ev_ui.preview_scroll < 0) s_ev_ui.preview_scroll = 0;
			}
			break;
		case ROW_SQ_BACK:
		case ROW_WV_BACK:
		case ROW_OC_BACK:
		case ROW_AC_BACK:
		case ROW_PV_BACK:
			if (select_edge || left_edge)
			{
				s_ev_ui.page = EV_PAGE_MAIN;
				s_ev_ui.cursor = 0;
			}
			break;
		default:
			break;
		}
		return 1;
	}
	else
	{
		struct of_event_child *c = openforge_events_child_mut(idx);
		struct of_event_def const *parent;
		int dval;
		if (!c)
			return 0;
		parent = openforge_events_get(c->event_idx);
		row_count = build_child_rows(c, rows, 24);
		if (row_count <= 0)
			return 0;
		if (s_ev_ui.cursor >= row_count)
			s_ev_ui.cursor = row_count - 1;
		if (up_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor == 0) ? (row_count - 1) : (s_ev_ui.cursor - 1);
		if (down_edge)
			s_ev_ui.cursor = (s_ev_ui.cursor + 1 >= row_count) ? 0 : (s_ev_ui.cursor + 1);
		if (back_edge)
			return 2;

		rcode = rows[s_ev_ui.cursor];
		dval = step_dir ? step_dir : hold_dir;
		switch (rcode)
		{
		case ROW_CH_OVERRIDE:
			if (step_dir) c->override_mode = !c->override_mode;
			break;
		case ROW_CH_SQ_PRESET:
			if (step_dir) c->custom_squad_preset = (uint8_t)wrap_step(c->custom_squad_preset, OF_EV_AI_SQUAD_COUNT, step_dir);
			break;
		case ROW_CH_COUNT:
			if (step_dir)
			{
				int cc = (int)c->custom_count + step_dir;
				if (cc < 1) cc = 6;
				if (cc > 6) cc = 1;
				c->custom_count = (uint8_t)cc;
			}
			break;
		case ROW_CH_TEAM:
			if (step_dir) c->custom_team = (uint8_t)wrap_step(c->custom_team, 3, step_dir);
			break;
		case ROW_CH_BOX_X:
			if (dval) c->half_extents[0] = clampf_val(c->half_extents[0] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_BOX_Y:
			if (dval) c->half_extents[1] = clampf_val(c->half_extents[1] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_BOX_Z:
			if (dval) c->half_extents[2] = clampf_val(c->half_extents[2] + (float)dval * 0.5f, 0.5f, 40.0f);
			break;
		case ROW_CH_ORDER:
			if (step_dir)
			{
				int oi = (int)c->order_index + step_dir;
				if (oi < 0) oi = 0;
				if (oi > 15) oi = 15;
				c->order_index = (uint16_t)oi;
			}
			break;
		case ROW_CH_CAM_FOV:
			if (dval) c->fov_deg = clampf_val(c->fov_deg + (float)dval * 5.0f, 30.0f, 110.0f);
			break;
		case ROW_CH_CAM_HOLD:
			if (dval)
			{
				int ht = (int)c->hold_ticks + dval * 15;
				if (ht < 30) ht = 30;
				if (ht > 300) ht = 300;
				c->hold_ticks = (uint16_t)ht;
			}
			break;
		case ROW_CH_ITEM_PRESET:
			if (step_dir) c->custom_item_preset = (uint8_t)wrap_step(c->custom_item_preset, OF_EV_SPAWN_PRESET_COUNT, step_dir);
			break;
		case ROW_CH_SELECT_PARENT:
			if (select_edge && parent && parent->core_live_idx >= 0)
			{
				g_forge.grabbed_live_index = parent->core_live_idx;
				g_forge.grabbed_object_index = NONE;
				openforge_events_props_open(parent->core_live_idx);
			}
			break;
		case ROW_CH_DELETE_CHILD:
			if (select_edge)
			{
				forge_3d_delete_instance(live_idx, 1);
				return 2;
			}
			break;
		default:
			break;
		}
		return 1;
	}
}

static void format_row_strings(
	int is_core,
	struct of_event_def const *ev,
	struct of_event_child const *c,
	int rcode,
	char *lbl, size_t lsz,
	char *val, size_t vsz)
{
	static char const *const s_trig_modes[OF_EV_TRIG_MODE_COUNT] = { "ONCE", "REPEAT", "MANUAL" };
	static char const *const s_trig_who[OF_EV_TRIG_WHO_COUNT] = { "ANY PLAYER", "RED TEAM", "BLUE TEAM" };
	static char const *const s_trig_act[OF_EV_ACT_COUNT] = { "SPAWN AI", "MSG + SOUND", "TELEPORT", "CHAIN NEXT", "NONE" };
	static char const *const s_start_when[3] = { "IN ZONE", "ON START", "WAIT CHAIN" };
	static char const *const s_behav[OF_EV_AI_BEHAVIOR_COUNT] = { "ATTACK", "DEFEND", "PATROL", "HUNT" };
	static char const *const s_oncomp[OF_EV_ONCOMP_COUNT] = { "NONE", "CHAIN NEXT", "SHOW NAV", "SET OBJECTIVE", "OPEN DOOR", "CHECKPOINT", "WIN LEVEL" };
	static char const *const s_ship[OF_EV_SHIP_COUNT] = { "PELICAN", "SPIRIT" };
	static char const *const s_door[OF_EV_DOOR_COUNT] = { "OPEN", "CLOSE", "TOGGLE", "LOCK" };
	static char const *const s_objk[OF_EV_OBJ_KIND_COUNT] = { "OBJECTIVE", "NAV MARKER", "CLEAR NAV" };
	static char const *const s_navi[OF_EV_NAV_ICON_COUNT] = { "DEFAULT", "ATTACK", "DEFEND", "MOVE" };
	static char const *const s_flow[OF_EV_FLOW_COUNT] = { "CHECKPOINT", "CAMERA CUT", "TITLE CARD", "BSP SWITCH", "GAME WON" };
	static char const *const s_itm_tr[3] = { "ON EVENT", "IN ZONE", "AFTER CLEAR" };
	static char const *const s_teams[3] = { "ENEMY", "ALLY", "INHERIT" };

	lbl[0] = '\0';
	val[0] = '\0';
	if (is_core && ev)
	{
		switch (rcode)
		{
		case ROW_EV_TYPE: snprintf(lbl, lsz, "EVENT TYPE:"); snprintf(val, vsz, "< %s >", openforge_event_type_name(ev->type)); break;
		case ROW_EV_NAME:
			snprintf(lbl, lsz, "EVENT NAME:");
			if (s_ev_ui.editing_name) snprintf(val, vsz, "%s_", s_ev_ui.edit_buf);
			else snprintf(val, vsz, "%s  [EDIT]", ev->name);
			break;
		case ROW_EV_WELDED: snprintf(lbl, lsz, "WELDED KIT:"); snprintf(val, vsz, "%s", ev->welded_kit ? "ON" : "OFF"); break;
		case ROW_EV_ENABLED: snprintf(lbl, lsz, "ENABLED:"); snprintf(val, vsz, "%s", ev->enabled ? "YES" : "NO"); break;
		case ROW_EV_TRIG_MODE: snprintf(lbl, lsz, "FIRE MODE:"); snprintf(val, vsz, "%s", s_trig_modes[ev->trig_mode % OF_EV_TRIG_MODE_COUNT]); break;
		case ROW_EV_TRIG_WHO: snprintf(lbl, lsz, "WHO TRIGGERS:"); snprintf(val, vsz, "%s", s_trig_who[ev->trig_who % OF_EV_TRIG_WHO_COUNT]); break;
		case ROW_EV_TRIG_ACT: snprintf(lbl, lsz, "ACTION:"); snprintf(val, vsz, "%s", s_trig_act[ev->trig_action % OF_EV_ACT_COUNT]); break;
		case ROW_EV_TRIG_DELAY: snprintf(lbl, lsz, "DELAY (SEC):"); snprintf(val, vsz, "%d s", (int)ev->delay_sec); break;
		case ROW_EV_START_WHEN: snprintf(lbl, lsz, "START WHEN:"); snprintf(val, vsz, "%s", s_start_when[ev->start_trigger % 3]); break;
		case ROW_EV_FF_PATTERN: snprintf(lbl, lsz, "WAVE TYPE:"); snprintf(val, vsz, "%s", openforge_event_ff_pattern_name(ev->squad_preset)); break;
		case ROW_EV_SHIP_KIND: snprintf(lbl, lsz, "DROPSHIP:"); snprintf(val, vsz, "%s", s_ship[ev->ship_kind % OF_EV_SHIP_COUNT]); break;
		case ROW_EV_SHIP_WAIT: snprintf(lbl, lsz, "UNLOAD WAIT:"); snprintf(val, vsz, "%d s", (int)ev->ship_unload_wait_sec); break;
		case ROW_EV_DOOR_ACT: snprintf(lbl, lsz, "DOOR ACTION:"); snprintf(val, vsz, "%s", s_door[ev->door_action % OF_EV_DOOR_COUNT]); break;
		case ROW_EV_DOOR_REQ_CLR: snprintf(lbl, lsz, "WAIT AI CLEAR:"); snprintf(val, vsz, "%s", ev->door_require_clear ? "YES" : "NO"); break;
		case ROW_EV_DOOR_LINK:
			snprintf(lbl, lsz, "TARGET DOOR:");
			if (ev->linked_object_live_idx >= 0) snprintf(val, vsz, "LOCKED #%d", (int)ev->linked_object_live_idx);
			else snprintf(val, vsz, "AUTO NEAREST [SCAN]");
			break;
		case ROW_EV_OBJ_KIND: snprintf(lbl, lsz, "MODE:"); snprintf(val, vsz, "%s", s_objk[ev->obj_kind % OF_EV_OBJ_KIND_COUNT]); break;
		case ROW_EV_NAV_ICON: snprintf(lbl, lsz, "NAV ICON:"); snprintf(val, vsz, "%s", s_navi[ev->nav_icon % OF_EV_NAV_ICON_COUNT]); break;
		case ROW_EV_OBJ_HUD: snprintf(lbl, lsz, "SHOW HUD TEXT:"); snprintf(val, vsz, "%s", ev->show_objective_hud ? "ON" : "OFF"); break;
		case ROW_EV_OBJ_SLOT: snprintf(lbl, lsz, "OBJECTIVE #:"); snprintf(val, vsz, "%d", (int)ev->obj_slot + 1); break;
		case ROW_EV_FLOW_KIND: snprintf(lbl, lsz, "FLOW ACTION:"); snprintf(val, vsz, "%s", s_flow[ev->flow_kind % OF_EV_FLOW_COUNT]); break;
		case ROW_EV_FLOW_BSP: snprintf(lbl, lsz, "TARGET BSP:"); snprintf(val, vsz, "%d", (int)ev->bsp_index); break;
		case ROW_EV_FLOW_FADE: snprintf(lbl, lsz, "FADE / BLEND:"); snprintf(val, vsz, "%d ticks", (int)ev->fade_ticks); break;
		case ROW_EV_FLOW_SKIP: snprintf(lbl, lsz, "SKIPPABLE:"); snprintf(val, vsz, "%s", ev->skippable ? "YES" : "NO"); break;
		case ROW_EV_ITEM_PRESET: snprintf(lbl, lsz, "SPAWN ITEM:"); snprintf(val, vsz, "%s", openforge_event_spawn_preset_name(ev->spawn_preset)); break;
		case ROW_EV_ITEM_TRIG: snprintf(lbl, lsz, "SPAWN WHEN:"); snprintf(val, vsz, "%s", s_itm_tr[ev->spawn_trigger % 3]); break;
		case ROW_EV_ITEM_RESPAWN:
			snprintf(lbl, lsz, "RESPAWN:");
			if (ev->respawn_sec == 0) snprintf(val, vsz, "ONCE");
			else snprintf(val, vsz, "%d s", (int)ev->respawn_sec);
			break;
		case ROW_EV_PAGE_SQUAD: snprintf(lbl, lsz, "SQUAD SETUP >"); snprintf(val, vsz, "%s x%d", openforge_event_squad_preset_name(ev->squad_preset), (int)ev->spawn_count); break;
		case ROW_EV_PAGE_WAVES: snprintf(lbl, lsz, "WAVE RULES >"); snprintf(val, vsz, "%d WAVES / %ds", (int)ev->max_waves, (int)ev->wave_delay_sec); break;
		case ROW_EV_PAGE_ONCOMP: snprintf(lbl, lsz, "ON COMPLETE >"); snprintf(val, vsz, "%s", s_oncomp[ev->on_complete % OF_EV_ONCOMP_COUNT]); break;
		case ROW_EV_REBUILD_KIT: snprintf(lbl, lsz, "REBUILD DEFAULT KIT"); break;
		case ROW_EV_PAGE_ADD_CHILD: snprintf(lbl, lsz, "ADD MARKER POINT >"); break;
		case ROW_EV_PAGE_PREVIEW: snprintf(lbl, lsz, "PREVIEW HALOSCRIPT >"); snprintf(val, vsz, "%s", openforge_events_context_label(openforge_events_detect_context_mode())); break;
		case ROW_EV_DELETE_EVENT: snprintf(lbl, lsz, "DELETE EVENT & KIT"); break;
		case ROW_SQ_PRESET: snprintf(lbl, lsz, "PRIMARY SQUAD:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(ev->squad_preset)); break;
		case ROW_SQ_B_PRESET: snprintf(lbl, lsz, "SQUAD B:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(ev->squad_b_preset)); break;
		case ROW_SQ_COUNT: snprintf(lbl, lsz, "UNITS / SPAWN:"); snprintf(val, vsz, "%d", (int)ev->spawn_count); break;
		case ROW_SQ_BEHAVIOR: snprintf(lbl, lsz, "BEHAVIOR:"); snprintf(val, vsz, "%s", s_behav[ev->behavior % OF_EV_AI_BEHAVIOR_COUNT]); break;
		case ROW_SQ_TEAM: snprintf(lbl, lsz, "ALLEGIANCE:"); snprintf(val, vsz, "%s", ev->team_mode ? "ALLY" : "ENEMY"); break;
		case ROW_WV_MAX: snprintf(lbl, lsz, "MAX WAVES:"); snprintf(val, vsz, "%d", (int)ev->max_waves); break;
		case ROW_WV_DELAY: snprintf(lbl, lsz, "WAVE DELAY:"); snprintf(val, vsz, "%d s", (int)ev->wave_delay_sec); break;
		case ROW_OC_ACTION: snprintf(lbl, lsz, "ON CLEAR:"); snprintf(val, vsz, "%s", s_oncomp[ev->on_complete % OF_EV_ONCOMP_COUNT]); break;
		case ROW_OC_CHAIN:
		{
			struct of_event_def const *nxt = openforge_events_get(ev->chain_next_event);
			snprintf(lbl, lsz, "CHAIN NEXT EV:");
			snprintf(val, vsz, "%s", nxt ? nxt->name : "(NONE)");
			break;
		}
		case ROW_PV_CONTEXT:
			snprintf(lbl, lsz, "TARGET MODE:");
			snprintf(val, vsz, "%s",
				s_ev_ui.preview_ctx == OF_EV_CTX_AUTO ? "AUTO" : openforge_events_context_label(s_ev_ui.preview_ctx));
			break;
		case ROW_PV_SCROLL:
			snprintf(lbl, lsz, "SCROLL CODE:");
			snprintf(val, vsz, "LINE %d   NODES:%d", s_ev_ui.preview_scroll + 1, s_ev_ui.preview_nodes);
			break;
		case ROW_AC_TRIG_BOX: snprintf(lbl, lsz, "+ TRIGGER ZONE"); break;
		case ROW_AC_ENEMY: snprintf(lbl, lsz, "+ ENEMY SPAWN"); break;
		case ROW_AC_SQUAD_B: snprintf(lbl, lsz, "+ SQUAD B SPAWN"); break;
		case ROW_AC_FIRE_POS: snprintf(lbl, lsz, "+ FIRING POS"); break;
		case ROW_AC_WAYPOINT: snprintf(lbl, lsz, "+ WAYPOINT"); break;
		case ROW_AC_DROP_STOP: snprintf(lbl, lsz, "+ DROP / UNLOAD"); break;
		case ROW_AC_CAMERA: snprintf(lbl, lsz, "+ CAMERA POINT"); break;
		case ROW_AC_NAV: snprintf(lbl, lsz, "+ NAV FLAG"); break;
		case ROW_AC_TARGET_OBJ: snprintf(lbl, lsz, "+ TARGET OBJECT"); break;
		case ROW_AC_TELE_DEST: snprintf(lbl, lsz, "+ TELEPORT DEST"); break;
		case ROW_SQ_BACK:
		case ROW_WV_BACK:
		case ROW_OC_BACK:
		case ROW_AC_BACK:
		case ROW_PV_BACK:
			snprintf(lbl, lsz, "< BACK");
			break;
		default:
			break;
		}
	}
	else if (c)
	{
		struct of_event_def const *p = openforge_events_get(c->event_idx);
		switch (rcode)
		{
		case ROW_CH_PARENT: snprintf(lbl, lsz, "PARENT EVENT:"); snprintf(val, vsz, "%s", p ? p->name : "(ORPHAN)"); break;
		case ROW_CH_OVERRIDE: snprintf(lbl, lsz, "SETTINGS:"); snprintf(val, vsz, "%s", c->override_mode ? "CUSTOM OVERRIDE" : "INHERIT PARENT"); break;
		case ROW_CH_SQ_PRESET: snprintf(lbl, lsz, "POINT SQUAD:"); snprintf(val, vsz, "%s", openforge_event_squad_preset_name(c->custom_squad_preset)); break;
		case ROW_CH_COUNT: snprintf(lbl, lsz, "POINT COUNT:"); snprintf(val, vsz, "%d", (int)c->custom_count); break;
		case ROW_CH_TEAM: snprintf(lbl, lsz, "POINT TEAM:"); snprintf(val, vsz, "%s", s_teams[c->custom_team % 3]); break;
		case ROW_CH_BOX_X: snprintf(lbl, lsz, "HALF WIDTH X:"); snprintf(val, vsz, "%.1f", c->half_extents[0]); break;
		case ROW_CH_BOX_Y: snprintf(lbl, lsz, "HALF DEPTH Y:"); snprintf(val, vsz, "%.1f", c->half_extents[1]); break;
		case ROW_CH_BOX_Z: snprintf(lbl, lsz, "HALF HEIGHT Z:"); snprintf(val, vsz, "%.1f", c->half_extents[2]); break;
		case ROW_CH_ORDER: snprintf(lbl, lsz, "ORDER INDEX:"); snprintf(val, vsz, "#%d", (int)c->order_index + 1); break;
		case ROW_CH_CAM_FOV: snprintf(lbl, lsz, "CAMERA FOV:"); snprintf(val, vsz, "%.0f deg", c->fov_deg); break;
		case ROW_CH_CAM_HOLD: snprintf(lbl, lsz, "HOLD DURATION:"); snprintf(val, vsz, "%u ticks", (unsigned)c->hold_ticks); break;
		case ROW_CH_ITEM_PRESET: snprintf(lbl, lsz, "ITEM PRESET:"); snprintf(val, vsz, "%s", openforge_event_spawn_preset_name(c->custom_item_preset)); break;
		case ROW_CH_SELECT_PARENT: snprintf(lbl, lsz, "SELECT PARENT CORE"); break;
		case ROW_CH_DELETE_CHILD: snprintf(lbl, lsz, "DELETE THIS POINT"); break;
		default:
			break;
		}
	}
}

void openforge_events_props_draw(
	int32_t live_idx,
	short win_x0, short win_y0, short win_x1, short win_y1,
	long font_index)
{
	int is_core = 0, idx = -1;
	int rows[24], row_count = 0, r;
	struct of_event_def const *ev = NULL;
	struct of_event_child const *c = NULL;
	short box_w = 376;
	short row_h = 22;
	short px0 = (short)(win_x0 + 16);
	short py0 = (short)(win_y0 + 34);
	short px1 = (short)(px0 + box_w);
	short preview_h = 0;
	short box_h, py1;
	char title[64];

	(void)win_x1;
	(void)win_y1;
	if (!openforge_events_find_by_live(live_idx, &is_core, &idx))
		return;
	if (s_ev_ui.target_live != live_idx)
		openforge_events_props_open(live_idx);

	if (is_core)
	{
		ev = openforge_events_get(idx);
		if (!ev) return;
		row_count = build_core_rows(ev, rows, 24);
		if (s_ev_ui.page == EV_PAGE_PREVIEW)
			preview_h = 152;
		snprintf(title, sizeof(title), "EVENT: %s%s", ev->name,
			ev->type == OF_EV_CUTSCENE_FLOW ? " [SP-ONLY]" : "");
	}
	else
	{
		c = openforge_events_child(idx);
		if (!c) return;
		row_count = build_child_rows(c, rows, 24);
		snprintf(title, sizeof(title), "%s #%d",
			openforge_event_child_role_name(c->role), (int)c->order_index + 1);
	}

	box_h = (short)(30 + row_count * row_h + preview_h + 28);
	py1 = (short)(py0 + box_h);

	openforge_ui_draw_panel_box(px0, py0, box_w, box_h);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 12), (short)(py0 + 6), title, 0xFFFFD860u);

	for (r = 0; r < row_count; r++)
	{
		short ry0 = (short)(py0 + 26 + r * row_h);
		short ry1 = (short)(ry0 + row_h - 2);
		int sel = (r == s_ev_ui.cursor);
		char lbl[48], val[48];
		uint32_t lc = sel ? 0xFFFFFFFFu : 0xFF9AC8EAu;
		uint32_t vc = sel ? 0xFF78FF9Au : 0xFFE2EBF5u;

		format_row_strings(is_core, ev, c, rows[r], lbl, sizeof(lbl), val, sizeof(val));
		openforge_ui_draw_row_bar(sel, (short)(px0 + 8), ry0, (short)(px1 - 8), ry1);
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 14), (short)(ry0 + 2), (short)(px0 + 178), ry1, 0, lbl, lc);
		if (val[0])
			openforge_ui_draw_str_box(0, font_index, (short)(px0 + 174), (short)(ry0 + 2), (short)(px1 - 14), ry1, 1, val, vc);
	}

	if (is_core && s_ev_ui.page == EV_PAGE_PREVIEW)
	{
		short code_y0 = (short)(py0 + 26 + row_count * row_h + 4);
		short code_y1 = (short)(code_y0 + preview_h - 8);
		char const *p = s_ev_ui.preview_buf;
		int line_idx = 0, drawn = 0;
		openforge_ui_draw_rect((short)(px0 + 10), code_y0, (short)(px1 - 10), code_y1, 0xD8060B16u);
		while (p && *p && drawn < 8)
		{
			char const *nl = strchr(p, '\n');
			size_t len = nl ? (size_t)(nl - p) : strlen(p);
			if (line_idx >= s_ev_ui.preview_scroll)
			{
				char line_buf[64];
				size_t copy_n = len < sizeof(line_buf) - 1 ? len : sizeof(line_buf) - 1;
				memcpy(line_buf, p, copy_n);
				line_buf[copy_n] = '\0';
				openforge_ui_draw_str(0, font_index, (short)(px0 + 14), (short)(code_y0 + 4 + drawn * 17),
					line_buf, line_buf[0] == ';' ? 0xFFFFB040u : 0xFF8CE8FFu);
				drawn++;
			}
			line_idx++;
			p = nl ? (nl + 1) : NULL;
		}
	}

	{
		char const *hint = s_ev_ui.editing_name
			? "[TYPE A-Z 0-9 _]  [ENTER] SAVE  [ESC] CANCEL"
			: "[UP/DN] ROW  [L/R/ENTER] CHANGE  [C] COPY PT  [ESC] BACK";
		openforge_ui_draw_str_box(0, font_index, (short)(px0 + 10), (short)(py1 - 22), (short)(px1 - 10), (short)(py1 - 4),
			2, hint, 0xFFAECAE4u);
	}
}
