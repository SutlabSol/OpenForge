/*
 * FABER_SOCIAL.C
 *
 * Built-in MCC-style collapsible Social Roster ([F10]), Global / Party / Direct
 * Friend Chat ([T] / [U]), live Invite Toasts ([F9]/[F8]), 15s rich presence heartbeat,
 * lobby cosmetic synchronization, and remote Service Record inspection
 * tied 1:1 to https://halostats.cc/api/social.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cseries/cseries.h"
#ifdef _WIN32
#include <xtl.h>
#endif
#include "game/game.h"
#include "game/players.h"
#include "input/input.h"
#include "interface/player_ui.h"
#include "main/console.h"
#include "main/main.h"
#include "networking/network_game_manager.h"
#include "rasterizer/rasterizer.h"
#include "saved games/player_profile.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "text/draw_string.h"
#include "text/font_group.h"

#include "faber_social.h"
#include "faber_guide.h"
#include "faber_armor.h"
#include "faber_lite_loader.h"
#include "faber_game_hooks.h"
#include "network_chat.h"
#include "text_filter.h"
#include "../src/community_net.h"
#include "../src/p2p.h"

struct ui_theme_overlay_override
{
	boolean hidden;
	boolean has_x;
	boolean has_y;
	boolean has_w;
	boolean has_h;
	short x;
	short y;
	short w;
	short h;
	short side;
};

static struct ui_theme_overlay_override const *ui_theme_overlay_get(char const *name)
{
	(void)name;
	return NULL;
}

#define hud_theme_record_rect(name, kind, x0, y0, x1, y1) ((void)0)

unsigned long system_milliseconds(void);
long hud_get_font_index(void);
long ui_theme_font(boolean large);
pixel32 ui_theme_accent_color(void);
long halo_screen_ui_offset_current(void);
void halo_screen_ui_offset(unsigned char centered);
extern char const *cache_file_loaded_map_name(void);
int config_boolean(char const *name);
char const *config_string(char const *name);
int config_write(char const *name, char const *value);
void platform_log(char const *format, ...);
void network_chat_say(short channel, char const *text);
void draw_quad(rectangle2d const *rect, pixel32 color);
void rasterizer_text_set_scale(real scale, real origin_x, real origin_y);
boolean network_chat_typing(void);
struct network_game_server;
void *global_network_game_client_get(void);
struct network_game_server *global_network_game_server_get(void);
struct network_game *network_game_client_get_game(void *client);
struct network_game *network_game_server_get_game(void *server);

/* ---------- constants */

#define SOCIAL_HEARTBEAT_INTERVAL_MS 15000UL
#define SOCIAL_POLL_OPEN_MS          3000UL
#define SOCIAL_POLL_IDLE_MS          12000UL
#define SOCIAL_INVITE_EXPIRE_MS      25000UL
#define SOCIAL_POST_BUF_MAX          4096
#define SOCIAL_ANS_BUF_MAX           32768

/* ---------- state */

static boolean s_initialized = FALSE;
static boolean s_drawer_open = FALSE;
static boolean s_drawer_reopen_after_profile = FALSE;
static real s_drawer_slide = 0.0f;
static unsigned long s_drawer_anim_ms = 0;
static boolean s_chat_open = FALSE;
static boolean s_chat_input_active = FALSE;
static boolean s_add_friend_active = FALSE;
static boolean s_clan_edit_active = FALSE;
static short s_drawer_tab = _social_tab_friends;
static short s_chat_channel = _faber_chat_global;
static unsigned char s_channel_filter_mask = 0x3F;
static char s_active_chat_room[24] = "";

static char const *faber_social_active_game_id(void)
{
	return faber_hook_game_id();
}

static char const *faber_social_current_room(void)
{
	if (!s_active_chat_room[0])
		return faber_social_active_game_id();
	return s_active_chat_room;
}
static boolean s_chat_filter_all = TRUE;
static boolean s_live_feed_enabled = TRUE;
static short s_drawer_scroll = 0;
static short s_chat_scroll = 0;
static long s_last_msg_id = 0;
static long s_unread_dm_count = 0;
static short s_online_total = 0;

static char s_chat_input[FABER_SOCIAL_MAX_CHAT_LEN];
static short s_chat_input_len = 0;
static char s_add_friend_buf[36];
static short s_add_friend_len = 0;
static char s_clan_edit_buf[8];
static short s_clan_edit_len = 0;
static char s_dm_target_id[24] = "";
static unsigned long s_esc_suppress_until_ms = 0;
static char s_dm_target_name[32] = "";
static char s_status_toast[64] = "";
static unsigned long s_status_toast_until_ms = 0;

static struct faber_social_friend s_friends[FABER_SOCIAL_MAX_FRIENDS];
static short s_friend_count = 0;
static struct faber_social_friend s_online_players[FABER_SOCIAL_MAX_ONLINE];
static short s_online_player_count = 0;
static short s_local_status = _social_status_online;
static struct faber_social_request s_requests[FABER_SOCIAL_MAX_REQUESTS];
static short s_request_count = 0;
static struct faber_social_message s_messages[FABER_SOCIAL_MAX_MESSAGES];
static unsigned long s_msg_rx_ms[FABER_SOCIAL_MAX_MESSAGES];
static short s_message_count = 0;
static struct faber_social_invite s_invite;
static struct faber_remote_profile s_remote_profile;
static boolean s_pending_inspect_open = FALSE;

/* Non-blocking request tickets */
static int s_hb_ticket = 0;
static unsigned long s_last_hb_ms = 0;
static int s_poll_ticket = 0;
static unsigned long s_last_poll_ms = 0;
static int s_action_ticket = 0;
static short s_action_kind = 0;
static int s_inspect_ticket = 0;

static boolean s_prev_f10 = FALSE;
static boolean s_prev_f9 = FALSE;
static boolean s_prev_f8 = FALSE;
static boolean s_prev_esc = FALSE;
static boolean s_initial_poll_done = FALSE;
static short s_hover_x = -32000;
static short s_hover_y = -32000;

boolean faber_social_is_enabled(void)
{
	return (config_boolean("social.enabled") != 0) ? TRUE : FALSE;
}

boolean faber_social_chat_available(void)
{
	return (config_boolean("social.enabled") != 0 && config_boolean("social.global_chat") != 0) ? TRUE : FALSE;
}

static boolean faber_social_is_main_menu(void)
{
	struct scenario *scen;
	char const *loaded;
	if (!game_in_progress())
		return TRUE;
	scen = global_scenario_try_and_get();
	if (!scen || scen->type == _scenario_type_main_menu)
		return TRUE;
	loaded = cache_file_loaded_map_name();
	if (loaded && (loaded[0] == '\0' || _stricmp(loaded, "ui") == 0 ||
		_stricmp(loaded, "levels\\ui\\ui") == 0 || _stricmp(loaded, "maps\\ui.map") == 0))
		return TRUE;
	return FALSE;
}

static boolean faber_social_in_match(void)
{
	return !faber_social_is_main_menu();
}

static short faber_social_drawer_top_y(boolean in_main_menu)
{
	if (!in_main_menu)
		return 64;
	{
		boolean np_enabled = (config_boolean("display.nameplate_enabled") != 0) &&
			faber_social_is_enabled() &&
			(config_boolean("social.main_menu_ui") != 0);
		char const *corner = config_string("display.nameplate_corner");
		boolean is_top_right = (!corner || !corner[0] || _stricmp(corner, "top_right") == 0);
		/* Keep cleanly below Nameplate (6..40) + FABER logo (44..62), or logo alone (8..26) */
		return (np_enabled && is_top_right) ? 70 : 34;
	}
}

static boolean faber_social_channel_available(short ch)
{
	if (ch == _faber_chat_ingame || ch == _faber_chat_team)
		return faber_social_in_match();
	return (ch >= 0 && ch < FABER_CHAT_CHANNEL_COUNT);
}

static boolean faber_social_push_message(struct faber_social_message const *msg)
{
	short k;
	if (!msg || !msg->body[0])
		return FALSE;
	for (k = 0; k < s_message_count; k++)
	{
		if (msg->id > 0 && s_messages[k].id == msg->id)
			return FALSE;
	}
	if (s_message_count >= FABER_SOCIAL_MAX_MESSAGES)
	{
		memmove(&s_messages[0], &s_messages[1], sizeof(s_messages[0]) * (FABER_SOCIAL_MAX_MESSAGES - 1));
		memmove(&s_msg_rx_ms[0], &s_msg_rx_ms[1], sizeof(s_msg_rx_ms[0]) * (FABER_SOCIAL_MAX_MESSAGES - 1));
		s_message_count = FABER_SOCIAL_MAX_MESSAGES - 1;
	}
	s_messages[s_message_count] = *msg;
	s_msg_rx_ms[s_message_count] = system_milliseconds();
	s_message_count++;
	return TRUE;
}

/* ---------- small drawing helpers */

static void soc_quad(short x0, short y0, short x1, short y1, pixel32 col)
{
	rectangle2d r;
	if (x1 <= x0 || y1 <= y0)
		return;
	r.x0 = x0; r.y0 = y0; r.x1 = x1; r.y1 = y1;
	draw_quad(&r, col);
}

static void soc_border_box(short x0, short y0, short x1, short y1, pixel32 fill, pixel32 border)
{
	soc_quad(x0, y0, x1, y1, fill);
	soc_quad(x0, y0, x1, (short)(y0 + 1), border);
	soc_quad(x0, (short)(y1 - 1), x1, y1, border);
	soc_quad(x0, y0, (short)(x0 + 1), y1, border);
	soc_quad((short)(x1 - 1), y0, x1, y1, border);
}

static void soc_widen(wchar_t *dst, size_t cap, char const *src)
{
	size_t i = 0;
	if (!dst || cap == 0)
		return;
	if (src)
	{
		for (; src[i] && i + 1 < cap; i++)
			dst[i] = (wchar_t)(unsigned char)src[i];
	}
	dst[i] = 0;
}

static void soc_draw_text(
	short x0, short x1, real mid_y,
	long font_tag, real base_scale,
	short just, real_argb_color const *col,
	char const *ascii)
{
	wchar_t wide[256];
	rectangle2d measure_bounds, text_bounds, cursor_bounds, draw_bounds, clip_rect;
	real scale = base_scale;
	real avail_w = (real)(x1 - x0);
	real raw_w;
	short cap_mid, draw_y, draw_x;
	short screen_w = (short)halo_screen_width();

	if (font_tag == NONE || !ascii || !ascii[0] || x1 <= x0)
		return;
	soc_widen(wide, NUMBEROF(wide), ascii);
	measure_bounds.x0 = 0; measure_bounds.y0 = 0;
	measure_bounds.x1 = 2000; measure_bounds.y1 = 200;
	draw_string_set_draw_mode(font_tag, NONE, 0, 0, col);
	draw_unicode_string_compute_bounds(&measure_bounds, wide, &text_bounds, &cursor_bounds);
	raw_w = (real)(text_bounds.x1 - text_bounds.x0);
	if (raw_w * scale > avail_w && raw_w > 1.0f)
	{
		scale = avail_w / raw_w;
		if (scale < 0.45f)
			scale = 0.45f;
	}
	if (just == 2)
		draw_x = (short)MAX((real)x0, (real)x0 + (avail_w - raw_w * scale) * 0.5f);
	else if (just == 1)
		draw_x = (short)MAX((real)x0, (real)x1 - raw_w * scale);
	else
		draw_x = x0;
	cap_mid = draw_unicode_string_capital_middle(&measure_bounds, wide);
	if (cap_mid <= 0)
		cap_mid = 8;
	draw_y = (short)(mid_y - (real)cap_mid * scale + 0.5f);
	draw_bounds.x0 = (short)MAX(0, (int)draw_x - (text_bounds.x0 > 0 ? text_bounds.x0 : 0));
	draw_bounds.y0 = draw_y;
	draw_bounds.x1 = (short)(draw_bounds.x0 + MAX((short)(raw_w + 32.0f), (short)(avail_w / scale) + 32));
	draw_bounds.y1 = (short)(draw_y + 48);

	clip_rect.x0 = (short)MAX(0, (int)x0 - 2);
	clip_rect.y0 = (short)MAX(0, (int)draw_y - 4);
	clip_rect.x1 = (short)MIN((int)screen_w, (int)x1 + 2);
	clip_rect.y1 = (short)MIN(480, (int)draw_y + 48);
	if (clip_rect.x1 <= clip_rect.x0 || clip_rect.y1 <= clip_rect.y0)
		return;

	rasterizer_text_set_scale(scale, (real)draw_x, (real)draw_y);
	draw_string_set_draw_mode(font_tag, NONE, 0, 0, col);
	rasterizer_draw_unicode_string(&draw_bounds, &clip_rect, NULL, 0, wide);
	rasterizer_text_set_scale(1.0f, 0.0f, 0.0f);
}

static void faber_social_get_drawer_layout(
	boolean is_menu,
	short screen_w,
	short *dx0, short *dy0, short *dx1, short *dy1,
	short *tab_x0, short *tab_y0, short *tab_x1, short *tab_y1)
{
	struct ui_theme_overlay_override const *ov_tab = ui_theme_overlay_get("social_tab");
	struct ui_theme_overlay_override const *ov_drw = ui_theme_overlay_get("social_drawer");
	short drawer_w = (ov_drw && ov_drw->has_w && ov_drw->w > 120) ? ov_drw->w : 248;
	short tab_w = (ov_tab && ov_tab->has_w && ov_tab->w >= 16) ? ov_tab->w : 24;
	short tab_h = (ov_tab && ov_tab->has_h && ov_tab->h >= 40) ? ov_tab->h : 152;
	short top_y = (short)(faber_social_drawer_top_y(is_menu) + ((ov_drw && ov_drw->has_y) ? ov_drw->y : 0));
	short bot_y = (short)(442 + ((ov_drw && ov_drw->has_y) ? ov_drw->y : 0));
	short slide_px = (short)(s_drawer_slide * (real)drawer_w + 0.5f);
	boolean on_left = (ov_tab && ov_tab->side == 1);
	short rx0, rx1, tx0, tx1, ty0, ty1;

	if (on_left)
	{
		rx1 = slide_px;
		rx0 = (short)(rx1 - drawer_w);
		tx0 = (short)(rx1 + ((ov_tab && ov_tab->has_x) ? ov_tab->x : 0));
		tx1 = (short)(tx0 + tab_w);
	}
	else
	{
		rx0 = (short)(screen_w - slide_px + ((ov_drw && ov_drw->has_x) ? ov_drw->x : 0));
		rx1 = (short)(rx0 + drawer_w);
		tx1 = (short)(rx0 + ((ov_tab && ov_tab->has_x) ? ov_tab->x : 0));
		tx0 = (short)(tx1 - tab_w);
	}
	ty0 = (short)(top_y + ((bot_y - top_y) - tab_h) / 2 + ((ov_tab && ov_tab->has_y) ? ov_tab->y : 0));
	ty1 = (short)(ty0 + tab_h);

	if (dx0) *dx0 = rx0;
	if (dy0) *dy0 = top_y;
	if (dx1) *dx1 = rx1;
	if (dy1) *dy1 = bot_y;
	if (tab_x0) *tab_x0 = tx0;
	if (tab_y0) *tab_y0 = ty0;
	if (tab_x1) *tab_x1 = tx1;
	if (tab_y1) *tab_y1 = ty1;
}

static void soc_set_toast(char const *msg)
{
	if (!msg)
		return;
	snprintf(s_status_toast, sizeof(s_status_toast), "%s", msg);
	s_status_toast_until_ms = system_milliseconds() + 4000UL;
}

/* ---------- JSON escape & minimal scanner helpers */

static void json_escape(char const *src, char *dst, size_t cap)
{
	size_t i = 0;
	if (!dst || cap == 0)
		return;
	if (!src) { dst[0] = '\0'; return; }
	while (*src && i + 2 < cap)
	{
		unsigned char c = (unsigned char)*src++;
		if (c == '"' || c == '\\')
		{
			dst[i++] = '\\';
			dst[i++] = (char)c;
		}
		else if (c >= 32 && c < 127)
		{
			dst[i++] = (char)c;
		}
	}
	dst[i] = '\0';
}

static void url_encode_param(char const *src, char *dst, size_t cap)
{
	static char const hex[] = "0123456789ABCDEF";
	size_t i = 0;
	if (!dst || cap == 0)
		return;
	if (!src) { dst[0] = '\0'; return; }
	while (*src)
	{
		unsigned char c = (unsigned char)*src++;
		if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == ',')
		{
			if (i + 1 >= cap) break;
			dst[i++] = (char)c;
		}
		else
		{
			if (i + 3 >= cap) break;
			dst[i++] = '%';
			dst[i++] = hex[(c >> 4) & 0xF];
			dst[i++] = hex[c & 0xF];
		}
	}
	dst[i] = '\0';
}

static char const *find_matching_brace(char const *open_p, char open_ch, char close_ch)
{
	int depth = 0;
	boolean in_str = FALSE;
	char const *p = open_p;
	if (!p || *p != open_ch)
		return NULL;
	while (*p)
	{
		if (*p == '"')
		{
			size_t bs = 0;
			char const *q = p;
			while (q > open_p && q[-1] == '\\')
			{
				bs++;
				q--;
			}
			if ((bs & 1u) == 0u)
				in_str = !in_str;
		}
		else if (!in_str)
		{
			if (*p == open_ch) depth++;
			else if (*p == close_ch)
			{
				depth--;
				if (depth == 0)
					return p;
			}
		}
		p++;
	}
	return NULL;
}

static boolean j_str(char const *obj, char const *end, char const *key, char *out, size_t out_sz)
{
	char pat[48];
	char const *p, *q;
	size_t i = 0;
	if (!obj || !key || !out || out_sz == 0)
		return FALSE;
	out[0] = '\0';
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	p = strstr(obj, pat);
	if (!p || (end && p >= end))
		return FALSE;
	p += strlen(pat);
	while (*p && (unsigned char)*p <= ' ') p++;
	if (*p != ':') return FALSE;
	p++;
	while (*p && (unsigned char)*p <= ' ') p++;
	if (*p != '"') return FALSE;
	p++;
	q = p;
	while (*q && *q != '"' && (!end || q < end))
	{
		if (*q == '\\' && q[1]) q++;
		if (i + 1 < out_sz) out[i++] = *q;
		q++;
	}
	out[i] = '\0';
	return TRUE;
}

static boolean j_long(char const *obj, char const *end, char const *key, long *out_val)
{
	char pat[48];
	char const *p;
	if (!obj || !key || !out_val)
		return FALSE;
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	p = strstr(obj, pat);
	if (!p || (end && p >= end))
		return FALSE;
	p += strlen(pat);
	while (*p && (unsigned char)*p <= ' ') p++;
	if (*p != ':') return FALSE;
	p++;
	while (*p && (unsigned char)*p <= ' ') p++;
	if (*p == 't' && strncmp(p, "true", 4) == 0) { *out_val = 1; return TRUE; }
	if (*p == 'f' && strncmp(p, "false", 5) == 0) { *out_val = 0; return TRUE; }
	if (!isdigit((unsigned char)*p) && *p != '-')
		return FALSE;
	*out_val = strtol(p, NULL, 10);
	return TRUE;
}

static void parse_emblem_obj(char const *obj_s, char const *obj_e, struct firefight_emblem_info *emb)
{
	long v;
	if (!obj_s || !obj_e || !emb)
		return;
	if (j_long(obj_s, obj_e, "fg", &v)) emb->foreground = (short)PIN(v, 0, FIREFIGHT_EMBLEM_FOREGROUND_COUNT - 1);
	if (j_long(obj_s, obj_e, "bg", &v)) emb->background = (short)PIN(v, 0, FIREFIGHT_EMBLEM_BACKGROUND_COUNT - 1);
	if (j_long(obj_s, obj_e, "toggle", &v)) emb->secondary_layer = (v != 0);
	if (j_long(obj_s, obj_e, "c1", &v)) emb->primary_color = (short)PIN(v, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	if (j_long(obj_s, obj_e, "c2", &v)) emb->secondary_color = (short)PIN(v, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	if (j_long(obj_s, obj_e, "c3", &v)) emb->background_color = (short)PIN(v, 0, FIREFIGHT_EMBLEM_COLOR_COUNT - 1);
	if (j_long(obj_s, obj_e, "nameplate", &v)) emb->nameplate = (short)PIN(v, 0, FIREFIGHT_NAMEPLATE_MAX_ID);
}

static void parse_armor_obj(char const *obj_s, char const *obj_e, struct faber_armor_loadout *ar)
{
	long v;
	char const *reg;
	if (!obj_s || !obj_e || !ar)
		return;
	if (j_long(obj_s, obj_e, "species", &v)) ar->species = (byte)PIN(v, 0, 1);
	if (j_long(obj_s, obj_e, "elite_preset", &v)) ar->elite_preset = (byte)PIN(v, 0, FABER_ELITE_PRESET_COUNT - 1);
	if (j_long(obj_s, obj_e, "spartan_preset", &v)) ar->spartan_preset = (byte)PIN(v, 0, FABER_SPARTAN_PRESET_COUNT - 1);
	if (j_long(obj_s, obj_e, "primary_color", &v)) ar->primary_color = (byte)PIN(v, 0, 17);
	if (j_long(obj_s, obj_e, "secondary_color", &v)) ar->secondary_color = (byte)PIN(v, 0, 17);
	if (j_long(obj_s, obj_e, "visor_color", &v)) ar->visor_color = (byte)PIN(v, 0, 17);
	if (j_long(obj_s, obj_e, "visor_style", &v)) ar->visor_style = (byte)PIN(v, 0, FABER_VISOR_STYLE_COUNT - 1);
	if (j_long(obj_s, obj_e, "armor_fx", &v)) ar->armor_fx = (byte)PIN(v, 0, FABER_ARMOR_FX_COUNT - 1);
	reg = strstr(obj_s, "\"regions\"");
	if (reg && reg < obj_e)
	{
		char const *rb = strchr(reg, '[');
		if (rb && rb < obj_e)
		{
			char const *p = rb + 1;
			short k;
			for (k = 0; k < FABER_ARMOR_REGION_SLOTS && *p && *p != ']' && p < obj_e; k++)
			{
				while (*p && !isdigit((unsigned char)*p) && *p != '-' && *p != ']' && p < obj_e) p++;
				if (*p == ']' || p >= obj_e) break;
				ar->region_perms[k] = (byte)PIN(strtol(p, (char **)&p, 10), 0L, 15L);
			}
		}
	}
}

/* ---------- Identity & activity gatherers */

static void get_local_identity(char *out_id, size_t id_sz, char *out_gt, size_t gt_sz, char *out_fc, size_t fc_sz)
{
	char const *env_gt;
	struct player_profile prof;
	long pidx = player_ui_get_active_player_profile_index(0);
	size_t i = 0;

	if (pidx == NONE)
		pidx = player_ui_get_player1_last_used_profile_index();
	firefight_stats_get_player_id(pidx, out_id, id_sz);
	firefight_stats_get_friend_code(pidx, out_fc, fc_sz);

	out_gt[0] = '\0';
	env_gt = getenv("HALO_FABER_GAMERTAG");
	if (env_gt && env_gt[0])
	{
		for (; env_gt[i] && i + 1 < gt_sz; i++)
		{
			unsigned char ch = (unsigned char)env_gt[i];
			out_gt[i] = (ch >= 32 && ch < 127) ? (char)ch : '_';
		}
		out_gt[i] = '\0';
	}
	if (!out_gt[0] && !fl_loader_is_hub_managed() && fl_loader_is_signed_in())
	{
		struct fl_profile_view fv;
		if (fl_loader_get_profile(&fv) && fv.gamertag[0])
			snprintf(out_gt, gt_sz, "%s", fv.gamertag);
		if (fv.player_id[0] && out_id && id_sz > 0)
			snprintf(out_id, id_sz, "%s", fv.player_id);
	}
	if (!out_gt[0] && pidx != NONE && player_profile_get(pidx, &prof))
	{
		for (i = 0; i < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH && prof.player_name[i] && i + 1 < gt_sz; i++)
		{
			wchar_t ch = prof.player_name[i];
			out_gt[i] = (ch >= 32 && ch < 127) ? (char)ch : '_';
		}
		out_gt[i] = '\0';
	}
	if (!out_gt[0])
		snprintf(out_gt, gt_sz, "Spartan");
}

static void build_local_activity(char *out_act, size_t act_sz, short *out_cur, short *out_max, char *out_join, size_t join_sz)
{
	short cur = 1, max_p = 1;
	struct network_game *ng = NULL;
	void *srv = global_network_game_server_get();
	void *cli = global_network_game_client_get();

	out_join[0] = '\0';
	if (srv)
	{
		ng = network_game_server_get_game(srv);
		p2p_invite_link(out_join, (int)join_sz);
	}
	else if (cli)
	{
		ng = network_game_client_get_game(cli);
	}

	if (faber_social_is_main_menu())
	{
		if (ng && ng->player_count > 0)
		{
			cur = ng->player_count;
			max_p = ng->maximum_players > 0 ? ng->maximum_players : 16;
			snprintf(out_act, act_sz, "Multiplayer Lobby (%d/%d)", (int)cur, (int)max_p);
		}
		else
		{
			snprintf(out_act, act_sz, "Main Menu");
		}
		*out_cur = cur;
		*out_max = max_p;
		return;
	}

	{
		char const *raw = (global_scenario_index != NONE) ? tag_get_name(global_scenario_index) : "map";
		char const *slash = strrchr(raw, '\\');
		char const *mname = slash ? (slash + 1) : raw;
		if (faber_hook_monitor_mode_active())
		{
			cur = ng ? MAX(1, ng->player_count) : 1;
			max_p = ng ? MAX(1, (int)ng->maximum_players) : 16;
			snprintf(out_act, act_sz, "Forge Studio - %s (%d/%d)", mname, (int)cur, (int)max_p);
		}
		else if (ng || game_engine_running())
		{
			cur = ng ? MAX(1, ng->player_count) : 1;
			max_p = ng ? MAX(1, (int)ng->maximum_players) : 16;
			snprintf(out_act, act_sz, "Multiplayer - %s (%d/%d)", mname, (int)cur, (int)max_p);
		}
		else
		{
			snprintf(out_act, act_sz, "Campaign - %s", mname);
		}
	}
	*out_cur = cur;
	*out_max = max_p;
}

static void get_lobby_player_csv_ex(char *out_csv, size_t csv_sz, boolean url_encode)
{
	struct network_game *ng = NULL;
	void *srv = global_network_game_server_get();
	void *cli = global_network_game_client_get();
	size_t pos = 0;
	short i;

	if (!out_csv || csv_sz == 0)
		return;
	out_csv[0] = '\0';
	if (srv) ng = network_game_server_get_game(srv);
	else if (cli) ng = network_game_client_get_game(cli);
	if (!ng)
		return;

	for (i = 0; i < (short)NUMBEROF(ng->players) && pos + 40 < csv_sz; i++)
	{
		if (network_player_is_valid(&ng->players[i]))
		{
			char pname[48];
			size_t j = 0, n = 0;
			for (; j < 12 && ng->players[i].name[j] && n + 4 < sizeof(pname); j++)
			{
				unsigned char ch = (unsigned char)(ng->players[i].name[j] & 0x7F);
				if (ch < 32 || ch == ',')
					continue;
				if (!url_encode || isalnum(ch) || ch == '-' || ch == '_' || ch == '.')
				{
					pname[n++] = (char)ch;
				}
				else
				{
					snprintf(pname + n, sizeof(pname) - n, "%%%02X", (unsigned int)ch);
					n += 3;
				}
			}
			pname[n] = '\0';
			if (pname[0] && pos + n + 2 < csv_sz)
				pos += (size_t)snprintf(out_csv + pos, csv_sz - pos, "%s%s", (pos > 0) ? "," : "", pname);
		}
	}
}

static void parse_lite_lobby_armor_lines(char const *buf)
{
	char const *cur;

	if (!buf || !buf[0])
		return;
	cur = buf;
	while (*cur)
	{
		char const *nl = strchr(cur, '\n');
		size_t line_len = nl ? (size_t)(nl - cur) : strlen(cur);
		if (line_len > 0 && line_len < 256)
		{
			char line[256];
			char *sep;
			memcpy(line, cur, line_len);
			line[line_len] = '\0';
			while (line_len > 0 && (line[line_len - 1] == '\r' || line[line_len - 1] == ' '))
				line[--line_len] = '\0';
			sep = strstr(line, "|ARMOR:");
			if (sep && sep > line)
			{
				char gt[32];
				size_t gt_len = (size_t)(sep - line);
				char const *armor_p = sep + 7;
				char const *extra_p = strchr(armor_p, '|');
				int v[14] = { 0 };
				int n;

				if (gt_len >= sizeof(gt)) gt_len = sizeof(gt) - 1;
				memcpy(gt, line, gt_len);
				gt[gt_len] = '\0';
				n = sscanf(armor_p, "%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d:%d",
					&v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
					&v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13]);
				if (gt[0] && n >= 6)
				{
					struct faber_armor_loadout lo;
					int k;
					csmemset(&lo, 0, sizeof(lo));
					lo.species = (byte)PIN(v[0], 0, 1);
					lo.elite_preset = (byte)PIN(v[1], 0, FABER_ELITE_PRESET_COUNT - 1);
					lo.spartan_preset = (byte)PIN(v[2], 0, FABER_SPARTAN_PRESET_COUNT - 1);
					lo.primary_color = (byte)PIN(v[3], 0, 17);
					lo.secondary_color = (byte)PIN(v[4], 0, 17);
					lo.visor_color = (byte)PIN(v[5], 0, 17);
					for (k = 0; k < FABER_ARMOR_REGION_SLOTS; k++)
						lo.region_perms[k] = (byte)PIN((6 + k < n) ? v[6 + k] : 0, 0, 15);
					if (extra_p && extra_p[1])
					{
						int vs = 0, fx = 0;
						if (sscanf(extra_p + 1, "%d:%d", &vs, &fx) >= 1)
						{
							lo.visor_style = (byte)PIN(vs, 0, FABER_VISOR_STYLE_COUNT - 1);
							lo.armor_fx = (byte)PIN(fx, 0, FABER_ARMOR_FX_COUNT - 1);
						}
					}
					faber_armor_set_peer_cosmetics(gt, &lo);
				}
			}
		}
		if (!nl)
			break;
		cur = nl + 1;
	}
}

static void lite_armor_copy_bounded(char *dst, size_t dst_cap, char const *src)
{
	size_t n;

	if (!dst || dst_cap == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	n = strlen(src);
	if (n >= dst_cap)
		n = dst_cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

#ifdef _WIN32
static RTL_CRITICAL_SECTION s_lite_armor_lock;
static int s_lite_armor_lock_init = 0;
static long s_lite_armor_state = 0; /* 0=idle, 1=running, 2=ready */
static char s_lite_armor_req_csv[320];
static char s_lite_armor_resp[8192];
static char s_lite_armor_parse_buf[8192];
static char s_lite_armor_last_csv[320];
static unsigned long s_lite_armor_last_ms = 0;

static void lite_armor_ensure_lock(void)
{
	if (!s_lite_armor_lock_init)
	{
		InitializeCriticalSection(&s_lite_armor_lock);
		s_lite_armor_lock_init = 1;
	}
}

static DWORD WINAPI lite_lobby_armor_thread_proc(LPVOID param)
{
	char req_csv[320];
	char *local_resp;
	int rc = 0;

	(void)param;
	EnterCriticalSection(&s_lite_armor_lock);
	lite_armor_copy_bounded(req_csv, sizeof(req_csv), s_lite_armor_req_csv);
	LeaveCriticalSection(&s_lite_armor_lock);

	local_resp = (char *)malloc(sizeof(s_lite_armor_resp));
	if (local_resp)
	{
		local_resp[0] = '\0';
		rc = fl_loader_fetch_lobby_armor(req_csv, local_resp, sizeof(s_lite_armor_resp));
		local_resp[sizeof(s_lite_armor_resp) - 1] = '\0';
	}

	EnterCriticalSection(&s_lite_armor_lock);
	lite_armor_copy_bounded(
		s_lite_armor_resp,
		sizeof(s_lite_armor_resp),
		(local_resp && rc > 0) ? local_resp : "");
	s_lite_armor_state = 2L;
	LeaveCriticalSection(&s_lite_armor_lock);

	if (local_resp)
		free(local_resp);
	return 0;
}
#endif

void faber_social_poll_lobby_armor(void)
{
#ifdef _WIN32
	long st;
	int have_ready = 0;
	unsigned long now_ms;
	char csv[320];
	boolean roster_changed;
	unsigned long interval;
	HANDLE th;

	lite_armor_ensure_lock();
	EnterCriticalSection(&s_lite_armor_lock);
	st = s_lite_armor_state;
	if (st == 2L)
	{
		lite_armor_copy_bounded(s_lite_armor_parse_buf, sizeof(s_lite_armor_parse_buf), s_lite_armor_resp);
		s_lite_armor_resp[0] = '\0';
		s_lite_armor_state = 0L;
		st = 0L;
		have_ready = 1;
	}
	LeaveCriticalSection(&s_lite_armor_lock);

	if (have_ready)
		parse_lite_lobby_armor_lines(s_lite_armor_parse_buf);
	if (st != 0L)
		return;
	if (!faber_social_is_enabled() || !fl_loader_is_ready())
		return;

	get_lobby_player_csv_ex(csv, sizeof(csv), FALSE);
	if (!csv[0])
	{
		s_lite_armor_last_csv[0] = '\0';
		return;
	}
	now_ms = system_milliseconds();
	roster_changed = (strcmp(csv, s_lite_armor_last_csv) != 0);
	interval = roster_changed ? 2000UL : 30000UL;
	if (s_lite_armor_last_ms != 0 && (now_ms - s_lite_armor_last_ms) < interval)
		return;

	EnterCriticalSection(&s_lite_armor_lock);
	if (s_lite_armor_state != 0L)
	{
		LeaveCriticalSection(&s_lite_armor_lock);
		return;
	}
	lite_armor_copy_bounded(s_lite_armor_last_csv, sizeof(s_lite_armor_last_csv), csv);
	lite_armor_copy_bounded(s_lite_armor_req_csv, sizeof(s_lite_armor_req_csv), csv);
	s_lite_armor_resp[0] = '\0';
	s_lite_armor_last_ms = now_ms ? now_ms : 1UL;
	s_lite_armor_state = 1L;
	LeaveCriticalSection(&s_lite_armor_lock);

	th = CreateThread(NULL, 0, lite_lobby_armor_thread_proc, NULL, 0, NULL);
	if (th)
	{
		CloseHandle(th);
	}
	else
	{
		EnterCriticalSection(&s_lite_armor_lock);
		s_lite_armor_state = 0L;
		LeaveCriticalSection(&s_lite_armor_lock);
	}
#endif
}

/* ---------- Network sync dispatch & parsing */

static void parse_presence_entry(char const *os, char const *oe, struct faber_social_friend *f)
{
	long lv = 0;
	char const *sub;
	char st_str[16] = "";
	csmemset(f, 0, sizeof(*f));
	j_str(os, oe, "player_id", f->player_id, sizeof(f->player_id));
	j_str(os, oe, "gamertag", f->gamertag, sizeof(f->gamertag));
	j_str(os, oe, "friend_code", f->friend_code, sizeof(f->friend_code));
	j_str(os, oe, "activity", f->activity, sizeof(f->activity));
	j_str(os, oe, "join_address", f->join_address, sizeof(f->join_address));
	j_str(os, oe, "clan_tag", f->clan_tag, sizeof(f->clan_tag));
	j_str(os, oe, "status", st_str, sizeof(st_str));
	if (j_long(os, oe, "online", &lv)) f->online = (lv != 0);
	if (j_long(os, oe, "status_code", &lv))
		f->status_code = (short)PIN(lv, 0, 2);
	else if (_stricmp(st_str, "away") == 0)
		f->status_code = _social_status_away;
	else
		f->status_code = f->online ? _social_status_online : _social_status_offline;
	if (f->status_code == _social_status_offline)
		f->online = FALSE;
	else
		f->online = TRUE;
	if (j_long(os, oe, "joinable", &lv)) f->joinable = (lv != 0);
	if (j_long(os, oe, "country_idx", &lv)) f->country_idx = (short)PIN(lv, 0, FIREFIGHT_NAMEPLATE_FLAG_COUNT - 1);
	if (j_long(os, oe, "players_cur", &lv)) f->players_cur = (short)lv;
	if (j_long(os, oe, "players_max", &lv)) f->players_max = (short)lv;
	if ((sub = strstr(os, "\"emblem\"")) != NULL && sub < oe && (sub = strchr(sub, '{')) != NULL && sub < oe)
	{
		char const *se = find_matching_brace(sub, '{', '}');
		if (se && se <= oe)
			parse_emblem_obj(sub, se, &f->emblem);
	}
	if ((sub = strstr(os, "\"armor_loadout\"")) != NULL && sub < oe && (sub = strchr(sub, '{')) != NULL && sub < oe)
	{
		char const *se = find_matching_brace(sub, '{', '}');
		if (se && se <= oe)
			parse_armor_obj(sub, se, &f->armor);
	}
}

static void parse_poll_json(char const *json)
{
	long online_v = 0;
	char const *arr, *cur, *arr_end;

	if (!json || !json[0])
		return;

	if (j_long(json, NULL, "online_count", &online_v))
		s_online_total = (short)MAX(0L, online_v);

	/* 1. friends[] */
	arr = strstr(json, "\"friends\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		short cnt = 0;
		cur = arr + 1;
		while (cur < arr_end && cnt < FABER_SOCIAL_MAX_FRIENDS)
		{
			char const *os = strchr(cur, '{');
			char const *oe;
			if (!os || os >= arr_end) break;
			oe = find_matching_brace(os, '{', '}');
			if (!oe || oe > arr_end) break;
			{
				struct faber_social_friend *f = &s_friends[cnt];
				parse_presence_entry(os, oe, f);
				if (f->player_id[0] || f->gamertag[0])
					cnt++;
			}
			cur = oe + 1;
		}
		s_friend_count = cnt;
	}

	/* 1b. online_players[] */
	arr = strstr(json, "\"online_players\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		short cnt = 0;
		cur = arr + 1;
		while (cur < arr_end && cnt < FABER_SOCIAL_MAX_ONLINE)
		{
			char const *os = strchr(cur, '{');
			char const *oe;
			if (!os || os >= arr_end) break;
			oe = find_matching_brace(os, '{', '}');
			if (!oe || oe > arr_end) break;
			{
				struct faber_social_friend *p = &s_online_players[cnt];
				parse_presence_entry(os, oe, p);
				if (p->player_id[0] || p->gamertag[0])
					cnt++;
			}
			cur = oe + 1;
		}
		s_online_player_count = cnt;
	}

	/* 2. requests[] */
	arr = strstr(json, "\"requests\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		short cnt = 0;
		cur = arr + 1;
		while (cur < arr_end && cnt < FABER_SOCIAL_MAX_REQUESTS)
		{
			char const *os = strchr(cur, '{');
			char const *oe;
			if (!os || os >= arr_end) break;
			oe = find_matching_brace(os, '{', '}');
			if (!oe || oe > arr_end) break;
			{
				struct faber_social_request *rq = &s_requests[cnt];
				long lv = 1;
				csmemset(rq, 0, sizeof(*rq));
				j_str(os, oe, "player_id", rq->player_id, sizeof(rq->player_id));
				j_str(os, oe, "gamertag", rq->gamertag, sizeof(rq->gamertag));
				j_str(os, oe, "friend_code", rq->friend_code, sizeof(rq->friend_code));
				if (j_long(os, oe, "incoming", &lv)) rq->incoming = (lv != 0);
				else rq->incoming = TRUE;
				if (rq->player_id[0]) cnt++;
			}
			cur = oe + 1;
		}
		s_request_count = cnt;
	}

	/* 3. messages[] */
	arr = strstr(json, "\"messages\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		cur = arr + 1;
		while (cur < arr_end)
		{
			char const *os = strchr(cur, '{');
			char const *oe;
			if (!os || os >= arr_end) break;
			oe = find_matching_brace(os, '{', '}');
			if (!oe || oe > arr_end) break;
			{
				struct faber_social_message msg;
				long mid = 0, ch = 0, cidx = 0, ts = 0;
				boolean pushed;
				csmemset(&msg, 0, sizeof(msg));
				j_long(os, oe, "id", &mid);
				j_long(os, oe, "channel", &ch);
				j_long(os, oe, "country_idx", &cidx);
				j_long(os, oe, "ts", &ts);
				j_str(os, oe, "sender_id", msg.sender_id, sizeof(msg.sender_id));
				j_str(os, oe, "sender_name", msg.sender_name, sizeof(msg.sender_name));
				j_str(os, oe, "target_id", msg.target_id, sizeof(msg.target_id));
				j_str(os, oe, "body", msg.body, sizeof(msg.body));
				j_str(os, oe, "join_code", msg.join_code, sizeof(msg.join_code));
				j_str(os, oe, "clan_tag", msg.clan_tag, sizeof(msg.clan_tag));
				j_str(os, oe, "room", msg.room, sizeof(msg.room));
				msg.id = mid;
				/* Map wire channels: 0=Global, 1=Party->InGame, 2=DM->Friends, 3=Clan, 4=Friends, 5=Room */
				if (ch == 5) msg.channel = _faber_chat_room;
				else if (ch == 3) msg.channel = _faber_chat_clan;
				else if (ch == 4) msg.channel = _faber_chat_friends;
				else if (ch == 2) { msg.channel = _faber_chat_friends; msg.is_dm = TRUE; }
				else if (ch == 1) msg.channel = _faber_chat_ingame;
				else msg.channel = _faber_chat_global;
				msg.country_idx = (short)PIN(cidx, 0, FIREFIGHT_NAMEPLATE_FLAG_COUNT - 1);
				msg.timestamp_sec = ts;
				if (mid > s_last_msg_id) s_last_msg_id = mid;
				pushed = faber_social_push_message(&msg);
				if (pushed && faber_social_chat_available())
				{
					if ((msg.is_dm || msg.channel == _faber_chat_friends) && !s_chat_open)
						s_unread_dm_count++;
					if (s_initial_poll_done && !faber_social_is_main_menu() &&
						(msg.channel == _faber_chat_global ||
						 msg.channel == _faber_chat_clan ||
						 msg.channel == _faber_chat_friends))
					{
						short nch = (msg.channel == _faber_chat_clan) ? 1 :
							((msg.channel == _faber_chat_friends) ? 2 : 0);
						char body_clean[FABER_SOCIAL_MAX_CHAT_LEN];
						snprintf(body_clean, sizeof(body_clean), "%s", msg.body);
						if (config_boolean("social.profanity_filter"))
							text_filter_utf8(body_clean);
						network_chat_push_social(nch, msg.sender_name, body_clean);
					}
				}
			}
			cur = oe + 1;
		}
	}
	s_initial_poll_done = TRUE;

	/* 4. invites[] -> show latest active invite toast */
	arr = strstr(json, "\"invites\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		char const *os = strchr(arr + 1, '{');
		char const *oe = (os && os < arr_end) ? find_matching_brace(os, '{', '}') : NULL;
		if (os && oe && oe <= arr_end)
		{
			long iid = 0;
			j_long(os, oe, "id", &iid);
			if (iid != 0 && iid != s_invite.id)
			{
				csmemset(&s_invite, 0, sizeof(s_invite));
				s_invite.id = iid;
				j_str(os, oe, "from_id", s_invite.from_id, sizeof(s_invite.from_id));
				j_str(os, oe, "from_name", s_invite.from_name, sizeof(s_invite.from_name));
				j_str(os, oe, "map_mode", s_invite.map_mode, sizeof(s_invite.map_mode));
				j_str(os, oe, "join_address", s_invite.join_address, sizeof(s_invite.join_address));
				s_invite.received_ms = system_milliseconds();
				s_invite.active = TRUE;
			}
		}
	}

	/* 5. lobby_cosmetics[] -> feed into faber_armor peer cache for live OpenCE-safe rendering */
	arr = strstr(json, "\"lobby_cosmetics\"");
	if (arr && (arr = strchr(arr, '[')) != NULL && (arr_end = find_matching_brace(arr, '[', ']')) != NULL)
	{
		cur = arr + 1;
		while (cur < arr_end)
		{
			char const *os = strchr(cur, '{');
			char const *oe;
			if (!os || os >= arr_end) break;
			oe = find_matching_brace(os, '{', '}');
			if (!oe || oe > arr_end) break;
			{
				char pname[32] = "";
				struct faber_armor_loadout lo;
				char const *sub;
				csmemset(&lo, 0, sizeof(lo));
				j_str(os, oe, "gamertag", pname, sizeof(pname));
				if ((sub = strstr(os, "\"armor_loadout\"")) != NULL && sub < oe && (sub = strchr(sub, '{')) != NULL)
				{
					parse_armor_obj(sub, find_matching_brace(sub, '{', '}'), &lo);
					if (pname[0])
						faber_armor_set_peer_cosmetics(pname, &lo);
				}
			}
			cur = oe + 1;
		}
	}
}

static void parse_remote_profile_json(char const *json)
{
	char const *prof_s, *prof_e, *sub;
	long v;
	if (!json || !json[0])
		return;
	prof_s = strstr(json, "\"profile\"");
	prof_s = prof_s ? strchr(prof_s, '{') : strchr(json, '{');
	prof_e = prof_s ? find_matching_brace(prof_s, '{', '}') : NULL;
	if (!prof_s || !prof_e)
		return;

	s_remote_profile.loading = FALSE;
	s_remote_profile.loaded = TRUE;
	j_str(prof_s, prof_e, "player_id", s_remote_profile.player_id, sizeof(s_remote_profile.player_id));
	j_str(prof_s, prof_e, "gamertag", s_remote_profile.gamertag, sizeof(s_remote_profile.gamertag));
	j_str(prof_s, prof_e, "friend_code", s_remote_profile.friend_code, sizeof(s_remote_profile.friend_code));
	j_str(prof_s, prof_e, "activity", s_remote_profile.activity, sizeof(s_remote_profile.activity));
	if (j_long(prof_s, prof_e, "online", &v)) s_remote_profile.online = (v != 0);
	if (j_long(prof_s, prof_e, "country_idx", &v)) s_remote_profile.country_idx = (short)PIN(v, 0, FIREFIGHT_NAMEPLATE_FLAG_COUNT - 1);
	if (j_long(prof_s, prof_e, "total_kills", &v)) s_remote_profile.total_kills = v;
	if (j_long(prof_s, prof_e, "total_deaths", &v)) s_remote_profile.total_deaths = v;
	if (j_long(prof_s, prof_e, "total_assists", &v)) s_remote_profile.total_assists = v;
	if (j_long(prof_s, prof_e, "total_headshots", &v)) s_remote_profile.total_headshots = v;
	if (j_long(prof_s, prof_e, "total_matches", &v)) s_remote_profile.total_matches = v;
	if (j_long(prof_s, prof_e, "total_seconds", &v)) s_remote_profile.total_seconds = v;
	if (j_long(prof_s, prof_e, "best_spree", &v)) s_remote_profile.best_spree = v;
	if (j_long(prof_s, prof_e, "ranked_wins", &v)) s_remote_profile.ranked_wins = v;
	if (j_long(prof_s, prof_e, "ranked_losses", &v)) s_remote_profile.ranked_losses = v;
	if (j_long(prof_s, prof_e, "achievement_score", &v)) s_remote_profile.achievement_score = (short)v;
	if (j_long(prof_s, prof_e, "achievements_unlocked", &v)) s_remote_profile.achievements_unlocked = (short)v;
	if (j_long(prof_s, prof_e, "total_medals", &v)) s_remote_profile.total_medals = v;
	if (j_long(prof_s, prof_e, "career_xp", &v)) s_remote_profile.mcc_rank.total_xp = v;
	if (j_long(prof_s, prof_e, "mcc_tour", &v)) s_remote_profile.mcc_rank.tour_number = (short)MAX(1L, v);
	if (j_long(prof_s, prof_e, "mcc_rank", &v)) s_remote_profile.mcc_rank.rank_in_tour = (short)MAX(1L, v);
	if (j_long(prof_s, prof_e, "ranked_rank_index", &v)) s_remote_profile.h3_ranked.rank_index = (short)PIN(v, 0L, 41L);
	if (j_long(prof_s, prof_e, "ranked_points", &v)) s_remote_profile.h3_ranked.points = v;

	if ((sub = strstr(prof_s, "\"emblem\"")) != NULL && sub < prof_e && (sub = strchr(sub, '{')) != NULL && sub < prof_e)
	{
		char const *se = find_matching_brace(sub, '{', '}');
		if (se && se <= prof_e)
			parse_emblem_obj(sub, se, &s_remote_profile.emblem);
	}
	if ((sub = strstr(prof_s, "\"armor_loadout\"")) != NULL && sub < prof_e && (sub = strchr(sub, '{')) != NULL && sub < prof_e)
	{
		char const *se = find_matching_brace(sub, '{', '}');
		if (se && se <= prof_e)
			parse_armor_obj(sub, se, &s_remote_profile.armor);
	}

	if ((sub = strstr(prof_s, "\"weapon_kills\"")) != NULL && sub < prof_e)
	{
		char const *rb = strchr(sub, '[');
		if (rb && rb < prof_e)
		{
			char const *p = rb + 1;
			short w;
			for (w = 0; w < FIREFIGHT_MASTERY_WEAPON_COUNT && *p && *p != ']' && p < prof_e; w++)
			{
				while (*p && !isdigit((unsigned char)*p) && *p != ']' && p < prof_e) p++;
				if (*p == ']' || p >= prof_e) break;
				s_remote_profile.weapon_kills[w] = strtol(p, (char **)&p, 10);
			}
		}
	}
}

static short faber_social_parse_status_str(char const *s)
{
	if (!s || !s[0])
		return _social_status_online;
	if (_stricmp(s, "away") == 0 || _stricmp(s, "idle") == 0)
		return _social_status_away;
	if (_stricmp(s, "offline") == 0 || _stricmp(s, "invisible") == 0 || _stricmp(s, "appear_offline") == 0)
		return _social_status_offline;
	return _social_status_online;
}

static char const *faber_social_status_wire_str(short st)
{
	if (st == _social_status_away)
		return "away";
	if (st == _social_status_offline)
		return "offline";
	return "online";
}

static void dispatch_social_post(char const *json_body, short kind)
{
	char api_base[256];
	char url[320];
	char headers[1024];
	if (!json_body || !json_body[0])
		return;
	if (!faber_social_is_enabled())
	{
		soc_set_toast("Online Social is disabled in Settings");
		return;
	}
	firefight_stats_get_api_base_url(api_base, sizeof(api_base));
	snprintf(url, sizeof(url), "%s/api/social", api_base);
	if (!firefight_stats_build_signed_headers("/api/social", json_body, headers, sizeof(headers)))
	{
		soc_set_toast("Profile key not ready");
		platform_log("social: build_signed_headers failed for action kind %d", (int)kind);
		return;
	}
	if (s_action_ticket > 0)
		community_net_forget(s_action_ticket);
	s_action_kind = kind;
	s_action_ticket = community_net_post_url(url, headers, json_body, 8192);
	if (s_action_ticket <= 0)
		soc_set_toast("Social network queue full - try again");
}

static void send_heartbeat_now(void)
{
	char pid[24], gt[32], fc[16], act[80], jaddr[64], ctag[8];
	char e_gt[64], e_act[160], e_jaddr[128], e_clan[16];
	short cur = 1, maxp = 1;
	struct firefight_emblem_info emb;
	struct faber_armor_loadout lo;
	char body[SOCIAL_POST_BUF_MAX];
	char api_base[256], url[320];
	short cidx;
	boolean show_pres = (config_boolean("social.show_presence") != 0);
	char const *st_wire = faber_social_status_wire_str(s_local_status);

	get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
	build_local_activity(act, sizeof(act), &cur, &maxp, jaddr, sizeof(jaddr));
	if (s_local_status == _social_status_offline)
	{
		snprintf(act, sizeof(act), "Offline");
		jaddr[0] = '\0';
	}
	else if (s_local_status == _social_status_away)
	{
		char base_act[64];
		jaddr[0] = '\0';
		if (show_pres && act[0])
		{
			snprintf(base_act, sizeof(base_act), "%s", act);
			snprintf(act, sizeof(act), "Away - %s", base_act);
		}
		else
		{
			snprintf(act, sizeof(act), "Away");
		}
	}
	else if (!show_pres)
	{
		snprintf(act, sizeof(act), "Online");
		jaddr[0] = '\0';
	}
	firefight_stats_get_emblem(NONE, &emb);
	faber_armor_get_loadout(NONE, &lo);
	cidx = firefight_stats_get_country_code_idx(NONE);
	firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));

	json_escape(gt, e_gt, sizeof(e_gt));
	json_escape(act, e_act, sizeof(e_act));
	json_escape(jaddr, e_jaddr, sizeof(e_jaddr));
	json_escape(ctag, e_clan, sizeof(e_clan));

	snprintf(
		body,
		sizeof(body),
		"{\"action\":\"heartbeat\",\"player_id\":\"%s\",\"gamertag\":\"%s\",\"friend_code\":\"%s\","
		"\"status\":\"%s\",\"active_game\":\"%s\",\"activity\":\"%s\",\"players_cur\":%d,\"players_max\":%d,\"join_address\":\"%s\",\"country_idx\":%d,\"clan_tag\":\"%s\","
		"\"emblem\":{\"fg\":%d,\"bg\":%d,\"toggle\":%d,\"c1\":%d,\"c2\":%d,\"c3\":%d,\"nameplate\":%d},"
		"\"armor_loadout\":{\"species\":%d,\"elite_preset\":%d,\"spartan_preset\":%d,"
		"\"primary_color\":%d,\"secondary_color\":%d,\"visor_color\":%d,\"visor_style\":%d,\"armor_fx\":%d,\"regions\":[%d,%d,%d,%d,%d,%d,%d,%d]}}",
		pid, e_gt, fc, st_wire, faber_social_active_game_id(), e_act, (int)cur, (int)maxp, e_jaddr, (int)cidx, e_clan,
		(int)emb.foreground, (int)emb.background, emb.secondary_layer ? 1 : 0,
		(int)emb.primary_color, (int)emb.secondary_color, (int)emb.background_color, (int)emb.nameplate,
		(int)lo.species, (int)lo.elite_preset, (int)lo.spartan_preset,
		(int)lo.primary_color, (int)lo.secondary_color, (int)lo.visor_color, (int)lo.visor_style, (int)lo.armor_fx,
		(int)lo.region_perms[0], (int)lo.region_perms[1], (int)lo.region_perms[2], (int)lo.region_perms[3],
		(int)lo.region_perms[4], (int)lo.region_perms[5], (int)lo.region_perms[6], (int)lo.region_perms[7]);

	{
		char headers[1024];
		firefight_stats_get_api_base_url(api_base, sizeof(api_base));
		snprintf(url, sizeof(url), "%s/api/social", api_base);
		if (firefight_stats_build_signed_headers("/api/social", body, headers, sizeof(headers)))
			s_hb_ticket = community_net_post_url(url, headers, body, 4096);
	}
}

static void send_chat_message(short channel, char const *raw_text)
{
	char pid[24], gt[32], fc[16], ctag[8];
	char clean[FABER_SOCIAL_MAX_CHAT_LEN];
	char e_gt[64], e_body[384], e_tgt[48], e_clan[16];
	char body[1024];
	int wire_ch = 0;

	if (!faber_social_is_enabled() || faber_overlay_host_active())
		return;
	if (!raw_text || !raw_text[0])
		return;
	snprintf(clean, sizeof(clean), "%s", raw_text);

	/* /join <address> command */
	if (strncmp(clean, "/join ", 6) == 0 && clean[6])
	{
		if (p2p_join_invite(clean + 6))
			soc_set_toast("Joining session...");
		else
			soc_set_toast("Failed to join invite address");
		return;
	}

	/* /status <online|away|offline> command */
	if (strncmp(clean, "/status ", 8) == 0 && clean[8])
	{
		short next_st = faber_social_parse_status_str(clean + 8);
		s_local_status = next_st;
		config_write("social.status", faber_social_status_wire_str(next_st));
		s_last_hb_ms = 0;
		s_last_poll_ms = 0;
		soc_set_toast((next_st == _social_status_offline) ? "Status: APPEAR OFFLINE" :
			((next_st == _social_status_away) ? "Status: AWAY" : "Status: ONLINE"));
		return;
	}

	/* /room <slug> command -> switches #Room chat channel */
	if (strncmp(clean, "/room ", 6) == 0 && clean[6])
	{
		char slug[24];
		size_t si = 0, k = 6;
		while (clean[k] && si + 1 < sizeof(slug))
		{
			char ch = (char)tolower((unsigned char)clean[k++]);
			if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')
				slug[si++] = (ch == '-') ? '_' : ch;
		}
		slug[si] = '\0';
		if (slug[0])
		{
			char notice[56];
			snprintf(s_active_chat_room, sizeof(s_active_chat_room), "%s", slug);
			s_chat_channel = _faber_chat_room;
			s_channel_filter_mask |= (1u << _faber_chat_room);
			s_last_poll_ms = 0;
			snprintf(notice, sizeof(notice), "Chat room switched: #%s", s_active_chat_room);
			soc_set_toast(notice);
		}
		return;
	}

	/* /clan <TAG> command */
	if (strncmp(clean, "/clan ", 6) == 0)
	{
		firefight_stats_set_clan_tag(NONE, clean + 6);
		firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));
		if (ctag[0])
		{
			char notice[48];
			snprintf(notice, sizeof(notice), "Clan tag set: [%s]", ctag);
			soc_set_toast(notice);
		}
		else
		{
			soc_set_toast("Clan tag cleared");
		}
		s_last_hb_ms = 0;
		s_last_poll_ms = 0;
		return;
	}

	/* /w <name> <msg> quick whisper -> sent over FRIENDS/DM */
	if (strncmp(clean, "/w ", 3) == 0 && clean[3])
	{
		char *sp = strchr(clean + 3, ' ');
		if (sp && sp[1])
		{
			char target_name[32];
			size_t nlen = (size_t)(sp - (clean + 3));
			short i;
			if (nlen >= sizeof(target_name)) nlen = sizeof(target_name) - 1;
			memcpy(target_name, clean + 3, nlen);
			target_name[nlen] = '\0';
			channel = _faber_chat_friends;
			snprintf(s_dm_target_name, sizeof(s_dm_target_name), "%s", target_name);
			s_dm_target_id[0] = '\0';
			for (i = 0; i < s_friend_count; i++)
			{
				if (_stricmp(s_friends[i].gamertag, target_name) == 0)
				{
					snprintf(s_dm_target_id, sizeof(s_dm_target_id), "%s", s_friends[i].player_id);
					break;
				}
			}
			memmove(clean, sp + 1, strlen(sp + 1) + 1);
			wire_ch = 2;
		}
	}

	/* In-game and Team channels bridge directly to Halo CE match network_chat */
	if (channel == _faber_chat_ingame || channel == _faber_chat_team)
	{
		if (faber_social_is_main_menu())
		{
			soc_set_toast("Join a game first for In-Game/Team chat");
			return;
		}
		network_chat_say((channel == _faber_chat_team) ? 1 : 0, clean);
		return;
	}

	if (!faber_social_chat_available())
	{
		soc_set_toast("Social Chat is disabled in Settings");
		return;
	}

	firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));
	if (channel == _faber_chat_clan)
	{
		if (!ctag[0])
		{
			soc_set_toast("Set a Clan Tag (/clan TAG or Roster) first");
			return;
		}
		wire_ch = 3;
	}
	else if (channel == _faber_chat_friends)
	{
		if (wire_ch != 2)
			wire_ch = (s_dm_target_id[0] || s_dm_target_name[0]) ? 2 : 4;
	}
	else if (channel == _faber_chat_room)
	{
		wire_ch = 5;
	}
	else
	{
		wire_ch = 0;
	}

	get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
	json_escape(gt, e_gt, sizeof(e_gt));
	json_escape(clean, e_body, sizeof(e_body));
	json_escape((wire_ch == 2) ? (s_dm_target_id[0] ? s_dm_target_id : s_dm_target_name) : "", e_tgt, sizeof(e_tgt));
	json_escape(ctag, e_clan, sizeof(e_clan));

	snprintf(
		body,
		sizeof(body),
		"{\"action\":\"chat_send\",\"player_id\":\"%s\",\"gamertag\":\"%s\","
		"\"channel\":%d,\"room\":\"%s\",\"target_id\":\"%s\",\"country_idx\":%d,\"clan_tag\":\"%s\",\"body\":\"%s\"}",
		pid, e_gt, wire_ch, (wire_ch == 5) ? faber_social_current_room() : "", e_tgt, (int)firefight_stats_get_country_code_idx(NONE), e_clan, e_body);
	dispatch_social_post(body, 1);
}

/* ---------- public API */

void faber_social_initialize(void)
{
	if (s_initialized)
		return;
#ifdef _WIN32
	lite_armor_ensure_lock();
#endif
	s_initialized = TRUE;
	s_local_status = faber_social_parse_status_str(config_string("social.status"));
	csmemset(&s_invite, 0, sizeof(s_invite));
	csmemset(&s_remote_profile, 0, sizeof(s_remote_profile));
}

short faber_social_get_status(void)
{
	faber_social_initialize();
	return s_local_status;
}

void faber_social_cycle_status(void)
{
	faber_social_initialize();
	if (s_local_status == _social_status_online)
		s_local_status = _social_status_away;
	else if (s_local_status == _social_status_away)
		s_local_status = _social_status_offline;
	else
		s_local_status = _social_status_online;
	config_write("social.status", faber_social_status_wire_str(s_local_status));
	s_last_hb_ms = 0;
	s_last_poll_ms = 0;
	soc_set_toast((s_local_status == _social_status_offline) ? "Status: APPEAR OFFLINE" :
		((s_local_status == _social_status_away) ? "Status: AWAY" : "Status: ONLINE"));
}

void faber_social_toggle_drawer(void)
{
	if (faber_overlay_host_active())
	{
		faber_overlay_signal_host(0);
		return;
	}
	if (!faber_social_is_enabled())
	{
		s_drawer_open = FALSE;
		s_drawer_reopen_after_profile = FALSE;
		return;
	}
	s_drawer_reopen_after_profile = FALSE;
	s_drawer_open = !s_drawer_open;
	if (!s_drawer_open)
	{
		s_add_friend_active = FALSE;
		s_clan_edit_active = FALSE;
	}
	else
	{
		s_last_poll_ms = 0;
	}
}

boolean faber_social_is_drawer_open(void) { return s_drawer_open; }
boolean faber_social_is_chat_open(void)   { return s_chat_open; }
boolean faber_social_is_typing(void)      { return (s_chat_open && s_chat_input_active) || (s_drawer_open && (s_add_friend_active || s_clan_edit_active)); }

boolean faber_social_recently_closed_esc(void)
{
	return (s_esc_suppress_until_ms != 0 && system_milliseconds() < s_esc_suppress_until_ms) ? TRUE : FALSE;
}

boolean faber_social_has_active_invite(void)
{
	return s_invite.active;
}

boolean faber_social_handle_back(void)
{
	unsigned long now_ms = system_milliseconds();

	if (s_remote_profile.loaded)
	{
		faber_social_close_remote_profile();
		s_esc_suppress_until_ms = now_ms + 260UL;
		return TRUE;
	}
	if (s_chat_open)
	{
		s_chat_input_active = FALSE;
		s_chat_open = FALSE;
		s_esc_suppress_until_ms = now_ms + 260UL;
		return TRUE;
	}
	if (s_add_friend_active || s_clan_edit_active)
	{
		s_add_friend_active = FALSE;
		s_clan_edit_active = FALSE;
		s_esc_suppress_until_ms = now_ms + 260UL;
		return TRUE;
	}
	if (s_drawer_open)
	{
		s_drawer_open = FALSE;
		s_esc_suppress_until_ms = now_ms + 260UL;
		return TRUE;
	}
	return faber_social_recently_closed_esc();
}

void faber_social_open_dm(char const *player_id, char const *gamertag)
{
	if (!faber_social_chat_available())
		return;
	s_drawer_reopen_after_profile = FALSE;
	s_chat_channel = _faber_chat_friends;
	s_unread_dm_count = 0;
	snprintf(s_dm_target_id, sizeof(s_dm_target_id), "%s", player_id ? player_id : "");
	snprintf(s_dm_target_name, sizeof(s_dm_target_name), "%s", gamertag ? gamertag : "Friend");
	if (faber_social_in_match())
	{
		s_chat_open = FALSE;
		s_chat_input_active = FALSE;
		s_drawer_open = FALSE;
		soc_set_toast("DM target set - press [U] -> [F] Friends");
		return;
	}
	s_chat_open = TRUE;
	s_chat_input_active = TRUE;
	s_add_friend_active = FALSE;
	s_clan_edit_active = FALSE;
}

void faber_social_send_from_ingame(short social_channel, char const *text)
{
	short ch;

	if (!faber_social_chat_available() || !text || !text[0])
		return;
	if (social_channel == 1)
	{
		char ctag[8];
		firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));
		if (!ctag[0])
		{
			network_chat_push_social(1, "System", "Set a Clan Tag (/clan TAG or [F10]) first");
			return;
		}
		ch = _faber_chat_clan;
	}
	else if (social_channel == 2)
	{
		ch = _faber_chat_friends;
	}
	else
	{
		ch = _faber_chat_global;
	}
	send_chat_message(ch, text);
}

void faber_social_on_ingame_chat(char const *sender_name, char const *text, boolean is_team)
{
	struct faber_social_message msg;
	if (!faber_social_chat_available() || !text || !text[0])
		return;
	csmemset(&msg, 0, sizeof(msg));
	msg.channel = is_team ? _faber_chat_team : _faber_chat_ingame;
	snprintf(msg.sender_name, sizeof(msg.sender_name), "%s", (sender_name && sender_name[0]) ? sender_name : "Notice");
	snprintf(msg.body, sizeof(msg.body), "%s", text);
	msg.country_idx = 0;
	faber_social_push_message(&msg);
}

void faber_social_request_friend(char const *code_or_name)
{
	char pid[24], gt[32], fc[16], e_gt[64], e_q[64], body[320];
	if (!faber_social_is_enabled() || !code_or_name || !code_or_name[0])
		return;
	get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
	json_escape(gt, e_gt, sizeof(e_gt));
	json_escape(code_or_name, e_q, sizeof(e_q));
	snprintf(body, sizeof(body),
		"{\"action\":\"friend_request\",\"player_id\":\"%s\",\"gamertag\":\"%s\",\"target\":\"%s\"}",
		pid, e_gt, e_q);
	dispatch_social_post(body, 2);
	soc_set_toast("Friend request sent!");
}

void faber_social_send_invite(char const *player_id)
{
	char pid[24], gt[32], fc[16], act[80], jaddr[64];
	char e_gt[64], e_tgt[48], e_act[160], e_j[128], body[512];
	short cur = 1, maxp = 4;

	if (!faber_social_is_enabled() || !player_id || !player_id[0])
		return;
	get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
	build_local_activity(act, sizeof(act), &cur, &maxp, jaddr, sizeof(jaddr));
	json_escape(gt, e_gt, sizeof(e_gt));
	json_escape(player_id, e_tgt, sizeof(e_tgt));
	json_escape(act, e_act, sizeof(e_act));
	json_escape(jaddr, e_j, sizeof(e_j));

	snprintf(body, sizeof(body),
		"{\"action\":\"invite_send\",\"player_id\":\"%s\",\"gamertag\":\"%s\","
		"\"to_id\":\"%s\",\"map_mode\":\"%s\",\"join_address\":\"%s\"}",
		pid, e_gt, e_tgt, e_act, e_j);
	dispatch_social_post(body, 3);
	soc_set_toast("Lobby invite sent!");
}

void faber_social_inspect_profile(char const *player_id, char const *gamertag)
{
	char api_base[256], url[384], e_tgt[96], hdrs[768];
	boolean has_hdrs;
	if ((!player_id || !player_id[0]) && (!gamertag || !gamertag[0]))
		return;
	if (s_drawer_open)
	{
		s_drawer_reopen_after_profile = TRUE;
		s_drawer_open = FALSE;
		s_drawer_slide = 0.0f;
	}
	csmemset(&s_remote_profile, 0, sizeof(s_remote_profile));
	snprintf(s_remote_profile.player_id, sizeof(s_remote_profile.player_id), "%s", player_id ? player_id : "");
	snprintf(s_remote_profile.gamertag, sizeof(s_remote_profile.gamertag), "%s", gamertag ? gamertag : "Spartan");
	s_remote_profile.loading = TRUE;
	s_remote_profile.loaded = TRUE;
	s_pending_inspect_open = TRUE;

	if (!faber_social_is_enabled() || faber_overlay_host_active())
		return;
	firefight_stats_get_api_base_url(api_base, sizeof(api_base));
	url_encode_param((player_id && player_id[0]) ? player_id : gamertag, e_tgt, sizeof(e_tgt));
	snprintf(url, sizeof(url), "%s/api/social?action=profile&target_id=%s", api_base, e_tgt);
	if (s_inspect_ticket > 0)
		community_net_forget(s_inspect_ticket);
	hdrs[0] = '\0';
	has_hdrs = firefight_stats_build_signed_headers_ex("GET", "/api/social", "", hdrs, sizeof(hdrs));
	s_inspect_ticket = community_net_get(url, has_hdrs ? hdrs : NULL, 16384);
}

boolean faber_social_consume_pending_inspect(struct faber_remote_profile *out_prof)
{
	if (!s_pending_inspect_open)
		return FALSE;
	s_pending_inspect_open = FALSE;
	if (out_prof)
		*out_prof = s_remote_profile;
	return TRUE;
}

struct faber_remote_profile const *faber_social_get_cached_profile(void)
{
	return &s_remote_profile;
}

void faber_social_close_remote_profile(void)
{
	s_remote_profile.loaded = FALSE;
	s_remote_profile.loading = FALSE;
	s_pending_inspect_open = FALSE;
	if (s_drawer_reopen_after_profile)
	{
		s_drawer_reopen_after_profile = FALSE;
		if (!s_chat_open)
		{
			s_drawer_open = TRUE;
			s_last_poll_ms = 0;
		}
	}
}

static void handle_typing_keys(void)
{
	struct key_stroke ks;
	int guard = 0;

	if (input_key_is_down(_key_escape) && !s_prev_esc)
	{
		if (s_chat_input_active || s_chat_open)
		{
			s_chat_input_active = FALSE;
			s_chat_open = FALSE;
		}
		s_add_friend_active = FALSE;
		s_clan_edit_active = FALSE;
		s_esc_suppress_until_ms = system_milliseconds() + 260UL;
		while (guard++ < 16 && input_get_key(&ks)) {}
		return;
	}

	while (guard++ < 16 && input_get_key(&ks))
	{
		if (ks.key_code == _key_escape)
		{
			if (s_chat_input_active || s_chat_open)
			{
				s_chat_input_active = FALSE;
				s_chat_open = FALSE;
			}
			s_add_friend_active = FALSE;
			s_clan_edit_active = FALSE;
			s_esc_suppress_until_ms = system_milliseconds() + 260UL;
			break;
		}
		if (ks.key_code == _key_tab && s_chat_input_active)
		{
			short step;
			for (step = 1; step <= FABER_CHAT_CHANNEL_COUNT; step++)
			{
				short cand = (short)((s_chat_channel + step) % FABER_CHAT_CHANNEL_COUNT);
				if (faber_social_channel_available(cand))
				{
					s_chat_channel = cand;
					s_chat_scroll = 0;
					if (cand == _faber_chat_friends) s_unread_dm_count = 0;
					break;
				}
			}
			continue;
		}
		if (ks.key_code == _key_return || ks.key_code == _keypad_enter)
		{
			if (s_add_friend_active)
			{
				if (s_add_friend_len > 0)
					faber_social_request_friend(s_add_friend_buf);
				s_add_friend_len = 0;
				s_add_friend_buf[0] = '\0';
				s_add_friend_active = FALSE;
			}
			else if (s_clan_edit_active)
			{
				firefight_stats_set_clan_tag(NONE, s_clan_edit_buf);
				soc_set_toast(s_clan_edit_buf[0] ? "Clan tag updated!" : "Clan tag cleared");
				s_clan_edit_active = FALSE;
				s_last_hb_ms = 0;
				s_last_poll_ms = 0;
			}
			else if (s_chat_input_active)
			{
				if (s_chat_input_len > 0)
					send_chat_message(s_chat_channel, s_chat_input);
				s_chat_input_len = 0;
				s_chat_input[0] = '\0';
				s_chat_input_active = FALSE;
			}
			break;
		}
		if (ks.key_code == _key_backspace)
		{
			if (s_add_friend_active && s_add_friend_len > 0)
				s_add_friend_buf[--s_add_friend_len] = '\0';
			else if (s_clan_edit_active && s_clan_edit_len > 0)
				s_clan_edit_buf[--s_clan_edit_len] = '\0';
			else if (s_chat_input_active && s_chat_input_len > 0)
				s_chat_input[--s_chat_input_len] = '\0';
			continue;
		}
		if ((unsigned char)ks.ascii_code >= 32 && (unsigned char)ks.ascii_code < 127)
		{
			char ch = ks.ascii_code;
			if (s_add_friend_active && s_add_friend_len + 1 < (short)sizeof(s_add_friend_buf))
			{
				s_add_friend_buf[s_add_friend_len++] = ch;
				s_add_friend_buf[s_add_friend_len] = '\0';
			}
			else if (s_clan_edit_active && s_clan_edit_len < 6)
			{
				unsigned char u = (unsigned char)ch;
				if (u >= 'a' && u <= 'z') u = (unsigned char)(u - 'a' + 'A');
				if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' || u == '-')
				{
					s_clan_edit_buf[s_clan_edit_len++] = (char)u;
					s_clan_edit_buf[s_clan_edit_len] = '\0';
				}
			}
			else if (s_chat_input_active && s_chat_input_len + 1 < (short)sizeof(s_chat_input))
			{
				s_chat_input[s_chat_input_len++] = ch;
				s_chat_input[s_chat_input_len] = '\0';
			}
		}
	}
}

void faber_social_update(void)
{
	unsigned long now_ms;
	boolean blocked_by_engine;
	boolean f10_down, f9_down, f8_down, esc_down;

	faber_social_initialize();
	now_ms = system_milliseconds();

	if (!faber_social_is_enabled())
	{
		s_drawer_open = FALSE;
		s_drawer_reopen_after_profile = FALSE;
		s_drawer_slide = 0.0f;
		s_chat_open = FALSE;
		s_chat_input_active = FALSE;
		s_add_friend_active = FALSE;
		s_clan_edit_active = FALSE;
		s_invite.active = FALSE;
		s_remote_profile.loaded = FALSE;
		s_remote_profile.loading = FALSE;
		s_pending_inspect_open = FALSE;
		s_prev_f10 = input_key_is_down(_key_f10);
		s_prev_f9 = input_key_is_down(_key_f9);
		s_prev_f8 = input_key_is_down(_key_f8);
		s_prev_esc = input_key_is_down(_key_escape);
		return;
	}

	if (!config_boolean("social.global_chat") || faber_social_in_match())
	{
		s_chat_open = FALSE;
		s_chat_input_active = FALSE;
	}

	/* Smooth right-edge drawer slide animation */
	{
		real target = s_drawer_open ? 1.0f : 0.0f;
		if (s_drawer_anim_ms == 0)
		{
			s_drawer_slide = target;
			s_drawer_anim_ms = now_ms ? now_ms : 1UL;
		}
		else
		{
			unsigned long elapsed = now_ms - s_drawer_anim_ms;
			real dt = (elapsed > 50UL) ? 0.05f : ((real)elapsed / 1000.0f);
			real diff = target - s_drawer_slide;
			s_drawer_anim_ms = now_ms ? now_ms : 1UL;
			if (diff > -0.004f && diff < 0.004f)
				s_drawer_slide = target;
			else if (dt > 0.0f)
				s_drawer_slide += diff * MIN(1.0f, dt * 14.0f);
		}
	}

	if (!faber_social_channel_available(s_chat_channel))
		s_chat_channel = _faber_chat_global;

	if (s_invite.active && (now_ms - s_invite.received_ms) > SOCIAL_INVITE_EXPIRE_MS)
		s_invite.active = FALSE;

	/* Poll completed async tickets */
	if (s_hb_ticket > 0)
	{
		static char s_hb_ans[1024];
		int st = 0;
		int rc = community_net_poll(s_hb_ticket, &st, s_hb_ans, sizeof(s_hb_ans));
		if (rc != _community_net_waiting)
		{
			s_hb_ticket = 0;
			if (rc != _community_net_answered || st < 200 || st >= 300)
				platform_log("social: heartbeat failed (rc=%d http=%d): %s", rc, st, s_hb_ans);
		}
	}
	if (s_action_ticket > 0)
	{
		static char s_act_ans[2048];
		int st = 0;
		int rc = community_net_poll(s_action_ticket, &st, s_act_ans, sizeof(s_act_ans));
		if (rc != _community_net_waiting)
		{
			short kind = s_action_kind;
			s_action_ticket = 0;
			s_action_kind = 0;
			if (rc == _community_net_answered && st >= 200 && st < 300)
			{
				s_last_poll_ms = 0;
			}
			else
			{
				char err[96] = "", msg[128] = "";
				j_str(s_act_ans, NULL, "error", err, sizeof(err));
				platform_log("social: post kind=%d failed (rc=%d http=%d): %s", (int)kind, rc, st, s_act_ans);
				if (err[0])
					snprintf(msg, sizeof(msg), "%s: %.48s", (kind == 1) ? "Chat error" : "Social error", err);
				else if (rc != _community_net_answered)
					snprintf(msg, sizeof(msg), "Network error: %.42s", s_act_ans);
				else
					snprintf(msg, sizeof(msg), "Social request failed (HTTP %d)", st);
				soc_set_toast(msg);
			}
		}
	}
	if (s_inspect_ticket > 0)
	{
		static char s_insp_ans[16384];
		int st = 0;
		int rc = community_net_poll(s_inspect_ticket, &st, s_insp_ans, sizeof(s_insp_ans));
		if (rc != _community_net_waiting)
		{
			s_inspect_ticket = 0;
			if (rc == _community_net_answered && st >= 200 && st < 300)
				parse_remote_profile_json(s_insp_ans);
			else
				s_remote_profile.loading = FALSE;
		}
	}
	if (s_poll_ticket > 0)
	{
		static char s_poll_ans[SOCIAL_ANS_BUF_MAX];
		int st = 0;
		int rc = community_net_poll(s_poll_ticket, &st, s_poll_ans, sizeof(s_poll_ans));
		if (rc != _community_net_waiting)
		{
			s_poll_ticket = 0;
			if (rc == _community_net_answered && st >= 200 && st < 300)
				parse_poll_json(s_poll_ans);
		}
	}

	/* Dispatch periodic heartbeat & social poll ONLY when Hub-managed or signed in via FaberOnlineLite */
	if (faber_social_is_enabled() && (fl_loader_is_hub_managed() || fl_loader_is_signed_in()))
	{
		if (s_hb_ticket == 0 && (s_last_hb_ms == 0 || (now_ms - s_last_hb_ms) >= SOCIAL_HEARTBEAT_INTERVAL_MS))
		{
			s_last_hb_ms = now_ms ? now_ms : 1UL;
			send_heartbeat_now();
		}
		{
			static char s_last_poll_lobby_csv[320] = "";
			unsigned long poll_iv = (s_drawer_open || s_chat_open) ? SOCIAL_POLL_OPEN_MS : SOCIAL_POLL_IDLE_MS;
			char lobby_csv[320];
			get_lobby_player_csv_ex(lobby_csv, sizeof(lobby_csv), FALSE);
			if (lobby_csv[0] && strcmp(lobby_csv, s_last_poll_lobby_csv) != 0 && poll_iv > 2000UL)
				poll_iv = 2000UL;
			if (s_poll_ticket == 0 && (s_last_poll_ms == 0 || (now_ms - s_last_poll_ms) >= poll_iv))
			{
				char pid[24], gt[32], fc[16], ctag[8], api_base[256];
				char e_pid[64], e_ctag[24], e_lobby[512], e_room[64];
				char url[1100], hdrs[768];
				boolean has_hdrs;
				s_last_poll_ms = now_ms ? now_ms : 1UL;
				snprintf(s_last_poll_lobby_csv, sizeof(s_last_poll_lobby_csv), "%s", lobby_csv);
				get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
				firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));
				firefight_stats_get_api_base_url(api_base, sizeof(api_base));
				url_encode_param(pid, e_pid, sizeof(e_pid));
				url_encode_param(ctag, e_ctag, sizeof(e_ctag));
				url_encode_param(lobby_csv, e_lobby, sizeof(e_lobby));
				url_encode_param(faber_social_current_room(), e_room, sizeof(e_room));
				snprintf(url, sizeof(url),
					"%s/api/social?action=poll&player_id=%s&since=%ld&clan_tag=%s&lobby_names=%s&room=%s",
					api_base, e_pid, s_last_msg_id, e_ctag, e_lobby, e_room);
				hdrs[0] = '\0';
				has_hdrs = firefight_stats_build_signed_headers_ex("GET", "/api/social", "", hdrs, sizeof(hdrs));
				s_poll_ticket = community_net_get(url, has_hdrs ? hdrs : NULL, SOCIAL_ANS_BUF_MAX);
			}
		}
	}

	if (faber_overlay_host_active())
		return;

	if (console_is_active())
	{
		s_prev_f10 = input_key_is_down(_key_f10);
		s_prev_f9 = input_key_is_down(_key_f9);
		s_prev_f8 = input_key_is_down(_key_f8);
		s_prev_esc = input_key_is_down(_key_escape);
		return;
	}

	if (faber_social_is_typing())
	{
		handle_typing_keys();
		s_prev_f10 = input_key_is_down(_key_f10);
		s_prev_f9 = input_key_is_down(_key_f9);
		s_prev_f8 = input_key_is_down(_key_f8);
		s_prev_esc = input_key_is_down(_key_escape);
		return;
	}

	blocked_by_engine = network_chat_typing();
	if (blocked_by_engine)
	{
		s_prev_f10 = input_key_is_down(_key_f10);
		s_prev_f9 = input_key_is_down(_key_f9);
		s_prev_f8 = input_key_is_down(_key_f8);
		s_prev_esc = input_key_is_down(_key_escape);
		return;
	}

	f10_down = input_key_is_down(_key_f10);
	f9_down  = input_key_is_down(_key_f9);
	f8_down  = input_key_is_down(_key_f8);
	esc_down = input_key_is_down(_key_escape);

	/* F10 is reserved strictly for screenshots; F12 handles mouse release, Alt+F1 handles overlay. */
	(void)f10_down;
	(void)s_prev_f10;
	/* [T] menu shortcut removed; main-menu chat opens by clicking CHAT; in-game [U] routes through native network_chat */
	if (s_invite.active && !faber_hook_monitor_mode_active() && f9_down && !s_prev_f9)
	{
		if (s_invite.join_address[0] && p2p_join_invite(s_invite.join_address))
			soc_set_toast("Accepted invite - connecting...");
		else
			soc_set_toast("Invite accepted (no host IP advertised)");
		s_invite.active = FALSE;
	}
	if (s_invite.active && !faber_hook_monitor_mode_active() && f8_down && !s_prev_f8)
	{
		s_invite.active = FALSE;
	}
	if (esc_down && !s_prev_esc)
	{
		if (s_remote_profile.loaded)
		{
			faber_social_close_remote_profile();
			s_esc_suppress_until_ms = now_ms + 260UL;
		}
		else if (s_chat_open)
		{
			s_chat_input_active = FALSE;
			s_chat_open = FALSE;
			s_esc_suppress_until_ms = now_ms + 260UL;
		}
		else if (s_drawer_open)
		{
			s_drawer_open = FALSE;
			s_esc_suppress_until_ms = now_ms + 260UL;
		}
	}

	s_prev_f10 = f10_down;
	s_prev_f9 = f9_down;
	s_prev_f8 = f8_down;
	s_prev_esc = esc_down;
}

void faber_social_draw(boolean in_main_menu)
{
	struct hud_messaging_parameters_definition;
	extern struct hud_messaging_parameters_definition *hud_msg_def;
	long prev_ui_off;
	short screen_left = 0;
	short screen_right;
	boolean is_menu;
	boolean in_game_now;
	boolean show_menu_ui;
	boolean chat_on;
	long large_font;
	long small_font;
	pixel32 acc_px;
	real_argb_color accent;
	real_argb_color ice_cyan = { 1.0f, 0.72f, 0.90f, 1.0f };
	real_argb_color white = { 1.0f, 1.0f, 1.0f, 1.0f };
	real_argb_color muted = { 1.0f, 0.72f, 0.82f, 0.94f };
	real_argb_color green = { 1.0f, 0.35f, 0.94f, 0.56f };
	real_argb_color gold  = { 1.0f, 1.00f, 0.84f, 0.36f };
	real_argb_color red   = { 1.0f, 1.00f, 0.44f, 0.36f };
	real_argb_color clan_col = { 1.0f, 0.56f, 0.92f, 1.0f };
	real_argb_color team_col = { 1.0f, 0.46f, 0.96f, 0.68f };
	short online_friends = 0, i;
	unsigned long now_ms;

	if (!faber_social_is_enabled() || faber_overlay_host_active() ||
		!hud_msg_def || !global_scenario_try_and_get())
	{
		return;
	}

	prev_ui_off = halo_screen_ui_offset_current();
	screen_right = (short)halo_screen_width();
	is_menu = (in_main_menu || faber_social_is_main_menu());
	in_game_now = !is_menu;
	show_menu_ui = is_menu && (config_boolean("social.main_menu_ui") != 0);
	chat_on = faber_social_chat_available();
	large_font = ui_theme_font(TRUE);
	small_font = ui_theme_font(FALSE);
	acc_px = ui_theme_accent_color();
	accent.alpha = 1.0f;
	accent.red   = (real)((acc_px >> 16) & 0xFFu) / 255.0f;
	accent.green = (real)((acc_px >> 8) & 0xFFu) / 255.0f;
	accent.blue  = (real)(acc_px & 0xFFu) / 255.0f;
	now_ms = system_milliseconds();

	if (in_game_now || !chat_on)
	{
		s_chat_open = FALSE;
		s_chat_input_active = FALSE;
	}

	if (large_font == NONE) large_font = tag_loaded('font', "ui\\large_ui");
	if (large_font == NONE) large_font = hud_get_font_index();
	if (small_font == NONE) small_font = tag_loaded('font', "ui\\small_ui");
	if (small_font == NONE) small_font = large_font;
	if (small_font == NONE) return;
	if (large_font == NONE) large_font = small_font;

	/* Draw in full-screen [0 .. halo_screen_width()] coords so negative-X 16:9 clipping never hides bottom-left text */
	halo_screen_ui_offset(FALSE);

	for (i = 0; i < s_friend_count; i++)
		if (s_friends[i].online) online_friends++;

	/* 1. Main-Menu Bottom-Left Chat Trigger & Live Fading Feed (in-game chat lives inside network_chat.c) */
	if (show_menu_ui && chat_on && !s_chat_open)
	{
		struct ui_theme_overlay_override const *ov_feed = ui_theme_overlay_get("social_feed");
		struct ui_theme_overlay_override const *ov_chat = ui_theme_overlay_get("social_chat");

		if (s_live_feed_enabled && !(ov_feed && ov_feed->hidden))
		{
			short feed_shown = 0;
			short base_y = (short)(424 + (ov_feed && ov_feed->has_y ? ov_feed->y : 0));
			short step_y = -19;
			short feed_x = (short)(screen_left + 8 + (ov_feed && ov_feed->has_x ? ov_feed->x : 0));
			for (i = (short)(s_message_count - 1); i >= 0 && feed_shown < 4; i--)
			{
				struct faber_social_message const *m = &s_messages[i];
				char line[220];
				char body_clean[FABER_SOCIAL_MAX_CHAT_LEN];
				char const *tag_lbl;
				real_argb_color ch_col;
				unsigned long age;
				short ly;
				real feed_a = 0.90f;
				if (!faber_social_channel_available(m->channel))
					continue;
				if (!(s_channel_filter_mask & (1u << m->channel)))
					continue;
				age = now_ms - s_msg_rx_ms[i];
				if (s_msg_rx_ms[i] == 0 || age > 10500UL)
					continue;
				snprintf(body_clean, sizeof(body_clean), "%s", m->body);
				if (config_boolean("social.profanity_filter"))
					text_filter_utf8(body_clean);
				tag_lbl = (m->is_dm) ? "DM" :
					(m->channel == _faber_chat_room) ? (m->room[0] ? m->room : "ROOM") :
					(m->channel == _faber_chat_clan) ? "CLAN" :
					(m->channel == _faber_chat_friends) ? "FRND" : "GLOBAL";
				ch_col = (m->is_dm || m->channel == _faber_chat_friends) ? gold :
					(m->channel == _faber_chat_room) ? ice_cyan :
					(m->channel == _faber_chat_clan) ? clan_col : white;
				if (age > 8500UL)
				{
					real fade = 1.0f - (real)(age - 8500UL) / 2000.0f;
					ch_col.alpha = fade;
					feed_a *= fade;
				}
				snprintf(line, sizeof(line), "[%s] %s: %s", tag_lbl, m->sender_name, body_clean);
				ly = (short)(base_y + feed_shown * step_y);
				firefight_draw_social_pill(feed_x, ly, 316, 17, FALSE, feed_a);
				soc_draw_text((short)(feed_x + 8), (short)(feed_x + 310), (real)(ly + 8), small_font, 0.66f, 0, &ch_col, line);
				hud_theme_record_rect("social_feed", 1, feed_x, ly, (short)(feed_x + 316), (short)(ly + 17));
				feed_shown++;
			}
		}

		if (!(ov_chat && ov_chat->hidden))
		{
			/* Click-only bottom-left CHAT button on Main Menu (no [T] shortcut) */
			short off_x = (ov_chat && ov_chat->has_x) ? ov_chat->x : 0;
			short off_y = (ov_chat && ov_chat->has_y) ? ov_chat->y : 0;
			short bx0 = (short)(screen_left + 8 + off_x), bx1 = (short)(bx0 + 88);
			short py0 = (short)(446 + off_y), py1 = (short)(py0 + 23);
			boolean chat_hov = (s_hover_x >= bx0 && s_hover_x <= bx1 && s_hover_y >= py0 && s_hover_y <= py1);

			firefight_draw_social_button(bx0, py0, (short)(bx1 - bx0), (short)(py1 - py0),
				(chat_hov || s_unread_dm_count > 0), 0.98f);
			soc_draw_text((short)(bx0 + 6), (short)(bx1 - 6), (real)((py0 + py1) * 0.5f), small_font, 0.74f, 2,
				(s_unread_dm_count > 0) ? &gold : (chat_hov ? &white : &ice_cyan),
				(s_unread_dm_count > 0) ? "CHAT *" : "CHAT");
			hud_theme_record_rect("social_chat", 1, bx0, py0, bx1, py1);
		}
	}

	/* 2. Vertical Side S O C I A L Handle & Sliding Drawer */
	if (show_menu_ui || s_drawer_open || s_drawer_slide > 0.01f || s_chat_open)
	{
		static char const *const s_vert[6] = { "S", "O", "C", "I", "A", "L" };
		struct ui_theme_overlay_override const *ov_tab = ui_theme_overlay_get("social_tab");
		short tx0, ty0, tx1, ty1;
		boolean tab_hov;
		short disp_on = MAX(s_online_total, online_friends);
		boolean any_on = (disp_on > 0);
		pixel32 tab_dot_col;
		short k;
		char badge[12];

		if (!(ov_tab && ov_tab->hidden && !s_drawer_open))
		{
			if (s_request_count > 0)
				tab_dot_col = 0xFFFFD040UL;
			else if (s_local_status == _social_status_offline)
				tab_dot_col = 0xFF6B84A0UL;
			else if (s_local_status == _social_status_away)
				tab_dot_col = 0xFFFFC038UL;
			else
				tab_dot_col = any_on ? 0xFF3CE07AUL : 0xFF3CE07AUL;

			faber_social_get_drawer_layout(is_menu, screen_right, NULL, NULL, NULL, NULL, &tx0, &ty0, &tx1, &ty1);
			tab_hov = (s_hover_x >= tx0 && s_hover_x <= tx1 && s_hover_y >= ty0 && s_hover_y <= ty1);
			firefight_draw_social_side_tab(tx0, ty0, (short)(tx1 - tx0), (short)(ty1 - ty0), (s_drawer_open || tab_hov), 0.98f);
			hud_theme_record_rect("social_tab", 1, tx0, ty0, tx1, ty1);

			soc_quad((short)(tx0 + 10), (short)(ty0 + 10), (short)(tx0 + 14), (short)(ty0 + 14), tab_dot_col);
			soc_draw_text((short)(tx0 + 2), (short)(tx1 - 2), (real)(ty0 + 23), small_font, 0.64f, 2,
				(s_drawer_open || tab_hov) ? &white : &ice_cyan, s_drawer_open ? ">" : "<");
			for (k = 0; k < 6; k++)
			{
				soc_draw_text((short)(tx0 + 2), (short)(tx1 - 2), (real)(ty0 + 40 + k * 15),
					small_font, 0.72f, 2, (s_drawer_open || tab_hov) ? &white : &ice_cyan, s_vert[k]);
			}
			if (s_request_count > 0)
				snprintf(badge, sizeof(badge), "+%d", (int)s_request_count);
			else
				snprintf(badge, sizeof(badge), "(%d)", (int)disp_on);
			soc_draw_text((short)(tx0 + 1), (short)(tx1 - 1), (real)(ty1 - 15), small_font, 0.56f, 2,
				(s_request_count > 0) ? &gold : (any_on ? &green : &accent), badge);
		}
	}

	if (s_drawer_slide > 0.01f && !s_remote_profile.loaded && !s_remote_profile.loading && !faber_guide_is_open())
	{
		static char const *const s_tabs[4] = { "FRIENDS", "ONLINE", "LOBBY", "REQ" };
		struct ui_theme_overlay_override const *ov_tab_s = ui_theme_overlay_get("social_tab");
		boolean on_left = (ov_tab_s && ov_tab_s->side == 1);
		short dx0, dy0, dx1, dy1;
		char pid[24], gt[32], fc[16], ctag[8], cl_lbl[40];
		short t;

		faber_social_get_drawer_layout(is_menu, screen_right, &dx0, &dy0, &dx1, &dy1, NULL, NULL, NULL, NULL);
		firefight_draw_edge_gradient_dim(screen_right, 480, on_left ? dx1 : dx0, on_left, s_drawer_slide);
		firefight_draw_social_drawer_right(dx0, dy0, (short)(dx1 - dx0), (short)(dy1 - dy0), 0.98f);

		if ((on_left ? (dx1 > 16) : (dx0 < (short)(screen_right - 16))))
		{
			boolean g_hov = (s_hover_x >= (short)(dx1 - 76) && s_hover_x <= (short)(dx1 - 31) &&
				s_hover_y >= (short)(dy0 + 4) && s_hover_y <= (short)(dy0 + 24));
			boolean x_hov = (s_hover_x >= (short)(dx1 - 28) && s_hover_x <= (short)(dx1 - 8) &&
				s_hover_y >= (short)(dy0 + 4) && s_hover_y <= (short)(dy0 + 24));
			boolean st_hov = (s_hover_x >= (short)(dx0 + 10) && s_hover_x <= (short)(dx0 + 84) &&
				s_hover_y >= (short)(dy0 + 57) && s_hover_y <= (short)(dy0 + 77));
			pixel32 my_dot = (s_local_status == _social_status_offline) ? 0xFF7B8C9EUL :
				((s_local_status == _social_status_away) ? 0xFFFFC038UL : 0xFF3CE07AUL);
			char const *my_st_lbl = (s_local_status == _social_status_offline) ? "OFFLINE" :
				((s_local_status == _social_status_away) ? "AWAY" : "ONLINE");
			real_argb_color const *my_st_col = st_hov ? &white :
				((s_local_status == _social_status_offline) ? &muted :
				((s_local_status == _social_status_away) ? &gold : &green));

			get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
			firefight_stats_get_clan_tag(NONE, ctag, sizeof(ctag));

			soc_draw_text((short)(dx0 + 12), (short)(dx0 + 100), (real)(dy0 + 14), large_font, 0.80f, 0, &white, "SOCIAL");
			soc_draw_text((short)(dx0 + 86), (short)(dx1 - 80), (real)(dy0 + 14), small_font, 0.64f, 1, &ice_cyan, fc);
			firefight_draw_social_button((short)(dx1 - 76), (short)(dy0 + 4), 45, 19, g_hov, 1.0f);
			soc_draw_text((short)(dx1 - 76), (short)(dx1 - 31), (real)(dy0 + 13), small_font, 0.56f, 2, g_hov ? &gold : &ice_cyan, "GUIDE");
			firefight_draw_social_button((short)(dx1 - 27), (short)(dy0 + 4), 19, 19, x_hov, 1.0f);
			soc_draw_text((short)(dx1 - 27), (short)(dx1 - 8), (real)(dy0 + 13), small_font, 0.64f, 2, x_hov ? &white : &ice_cyan, "X");

			/* 4 Forge Rounded Roster Tabs: FRIENDS | ONLINE | LOBBY | REQ */
			for (t = 0; t < 4; t++)
			{
				short tw = (short)((dx1 - dx0 - 20) / 4);
				short tx0 = (short)(dx0 + 10 + t * tw);
				short tx1 = (short)(tx0 + tw - 2);
				short ty0 = (short)(dy0 + 31);
				short ty1 = (short)(dy0 + 50);
				char tlbl[20];
				boolean act = (s_drawer_tab == t);
				boolean hov = (s_hover_x >= tx0 && s_hover_x <= tx1 && s_hover_y >= ty0 && s_hover_y <= ty1);
				if (t == _social_tab_requests && s_request_count > 0)
					snprintf(tlbl, sizeof(tlbl), "REQ(%d)", (int)s_request_count);
				else if (t == _social_tab_online && (s_online_total > 0 || s_online_player_count > 0))
					snprintf(tlbl, sizeof(tlbl), "ONL(%d)", (int)MAX(s_online_total, s_online_player_count));
				else
					snprintf(tlbl, sizeof(tlbl), "%s", s_tabs[t]);
				firefight_draw_social_pill(tx0, ty0, (short)(tx1 - tx0), (short)(ty1 - ty0), (act || hov), 0.96f);
				soc_draw_text((short)(tx0 + 2), (short)(tx1 - 2), (real)(ty0 + 9), small_font, 0.60f, 2,
					act ? &white : ((t == _social_tab_requests && s_request_count > 0) ? &gold : (hov ? &white : &ice_cyan)), tlbl);
			}
			firefight_draw_social_divider((short)(dx0 + 10), (short)(dy0 + 53), (short)(dx1 - 10), 2, 1.0f);

			/* Status Pill (ONLINE/AWAY/OFFLINE) + ADD Friend Bar + CLAN Tag Pill */
			firefight_draw_social_pill((short)(dx0 + 10), (short)(dy0 + 57), 74, 20, st_hov || (s_local_status != _social_status_offline), 0.96f);
			soc_quad((short)(dx0 + 17), (short)(dy0 + 64), (short)(dx0 + 23), (short)(dy0 + 70), my_dot);
			soc_draw_text((short)(dx0 + 26), (short)(dx0 + 82), (real)(dy0 + 67), small_font, 0.56f, 0, my_st_col, my_st_lbl);

			firefight_draw_social_pill((short)(dx0 + 88), (short)(dy0 + 57), 104, 20, s_add_friend_active, 0.96f);
			{
				char af[48];
				if (s_add_friend_active)
					snprintf(af, sizeof(af), "ADD: %s_", s_add_friend_buf);
				else
					snprintf(af, sizeof(af), "+ ADD CODE");
				soc_draw_text((short)(dx0 + 94), (short)(dx0 + 188), (real)(dy0 + 67), small_font, 0.56f, 0,
					s_add_friend_active ? &white : &ice_cyan, af);
			}

			firefight_draw_social_pill((short)(dx0 + 196), (short)(dy0 + 57), (short)(dx1 - dx0 - 206), 20, s_clan_edit_active, 0.96f);
			if (s_clan_edit_active)
				snprintf(cl_lbl, sizeof(cl_lbl), "C:%s_", s_clan_edit_buf);
			else if (ctag[0])
				snprintf(cl_lbl, sizeof(cl_lbl), "[%s]", ctag);
			else
				snprintf(cl_lbl, sizeof(cl_lbl), "CLAN");
			soc_draw_text((short)(dx0 + 198), (short)(dx1 - 12), (real)(dy0 + 67), small_font, 0.56f, 2,
				s_clan_edit_active ? &white : (ctag[0] ? &clan_col : &ice_cyan), cl_lbl);

			/* Roster Cards */
			if (s_drawer_tab == _social_tab_requests)
			{
				if (s_request_count == 0)
				{
					soc_draw_text((short)(dx0 + 14), (short)(dx1 - 14), (real)(dy0 + 120), small_font, 0.72f, 2,
						&ice_cyan, "NO PENDING REQUESTS");
				}
				for (i = 0; i < 6 && (s_drawer_scroll + i) < s_request_count; i++)
				{
					struct faber_social_request const *rq = &s_requests[s_drawer_scroll + i];
					short ry0 = (short)(dy0 + 82 + i * 48);
					short ry1 = (short)(ry0 + 44);
					firefight_draw_social_box((short)(dx0 + 10), ry0, (short)(dx1 - dx0 - 20), (short)(ry1 - ry0), FALSE, 0.92f);
					soc_draw_text((short)(dx0 + 18), (short)(dx1 - 18), (real)(ry0 + 11), small_font, 0.72f, 0,
						&white, rq->gamertag[0] ? rq->gamertag : rq->player_id);
					firefight_draw_social_button((short)(dx0 + 16), (short)(ry0 + 21), 100, 18, TRUE, 1.0f);
					soc_draw_text((short)(dx0 + 16), (short)(dx0 + 116), (real)(ry0 + 30), small_font, 0.62f, 2, &green, "ACCEPT");
					firefight_draw_social_button((short)(dx0 + 124), (short)(ry0 + 21), (short)(dx1 - dx0 - 140), 18, FALSE, 1.0f);
					soc_draw_text((short)(dx0 + 124), (short)(dx1 - 16), (real)(ry0 + 30), small_font, 0.62f, 2, &red, "DECLINE");
				}
			}
			else if (s_drawer_tab == _social_tab_lobby)
			{
				void *srv = global_network_game_server_get();
				void *cli = global_network_game_client_get();
				struct network_game *ng = srv ? network_game_server_get_game(srv) :
					(cli ? network_game_client_get_game(cli) : NULL);
				short shown = 0;
				if (ng)
				{
					for (i = 0; i < (short)NUMBEROF(ng->players) && shown < 6; i++)
					{
						if (network_player_is_valid(&ng->players[i]))
						{
							char pname[28];
							size_t j = 0;
							short ry0 = (short)(dy0 + 82 + shown * 46);
							short ry1 = (short)(ry0 + 42);
							for (; j < 12 && ng->players[i].name[j] && j + 1 < sizeof(pname); j++)
								pname[j] = (char)(ng->players[i].name[j] & 0x7F);
							pname[j] = '\0';
							firefight_draw_social_pill((short)(dx0 + 10), ry0, (short)(dx1 - dx0 - 20), (short)(ry1 - ry0), TRUE, 0.94f);
							soc_quad((short)(dx0 + 18), (short)(ry0 + 10), (short)(dx0 + 24), (short)(ry0 + 16), 0xFFFFD040UL);
							soc_draw_text((short)(dx0 + 30), (short)(dx1 - 18), (real)(ry0 + 13), small_font, 0.72f, 0, &white, pname);
							soc_draw_text((short)(dx0 + 18), (short)(dx1 - 18), (real)(ry0 + 29), small_font, 0.60f, 0, &ice_cyan, "IN CURRENT LOBBY");
							shown++;
						}
					}
				}
				if (shown == 0)
				{
					soc_draw_text((short)(dx0 + 14), (short)(dx1 - 14), (real)(dy0 + 120), small_font, 0.70f, 2,
						&ice_cyan, "NO ACTIVE MP LOBBY");
				}
			}
			else
			{
				boolean is_on_tab = (s_drawer_tab == _social_tab_online);
				struct faber_social_friend const *list = is_on_tab ? s_online_players : s_friends;
				short list_cnt = is_on_tab ? s_online_player_count : s_friend_count;
				short max_cards = (short)((dy1 - dy0 - 102) / 54);
				if (max_cards < 4) max_cards = 4;
				if (list_cnt == 0)
				{
					soc_draw_text((short)(dx0 + 14), (short)(dx1 - 14), (real)(dy0 + 122), small_font, 0.70f, 2,
						&white, is_on_tab ? "NO PLAYERS ONLINE RIGHT NOW" : "NO FRIENDS ADDED YET");
					soc_draw_text((short)(dx0 + 14), (short)(dx1 - 14), (real)(dy0 + 142), small_font, 0.64f, 2,
						&ice_cyan, is_on_tab ? "YOUR HEARTBEAT SYNCS EVERY 15S" : "CHECK ONLINE TAB OR ADD CODE");
				}
				for (i = 0; i < max_cards && (s_drawer_scroll + i) < list_cnt; i++)
				{
					struct faber_social_friend const *f = &list[s_drawer_scroll + i];
					short ry0 = (short)(dy0 + 82 + i * 54);
					short ry1 = (short)(ry0 + 49);
					short card_x0 = (short)(dx0 + 10);
					short card_x1 = (short)MIN((int)(dx1 - 10), (int)screen_right);
					boolean row_hov = (s_hover_x >= card_x0 && s_hover_x <= card_x1 && s_hover_y >= ry0 && s_hover_y <= ry1);
					pixel32 dot_col = (f->status_code == _social_status_away) ? 0xFFFFC038UL :
						(f->online ? 0xFF3CE07AUL : 0xFF667482UL);
					char title_buf[48];
					boolean show_add = FALSE;
					if (ry1 > (short)(dy1 - 24))
						break;
					if (card_x1 <= card_x0 + 8)
						continue;
					if (f->clan_tag[0])
						snprintf(title_buf, sizeof(title_buf), "[%s] %s", f->clan_tag, f->gamertag);
					else
						snprintf(title_buf, sizeof(title_buf), "%s", f->gamertag);
					if (is_on_tab && (!f->joinable || !f->join_address[0]) &&
						_stricmp(f->player_id, pid) != 0)
					{
						short k;
						show_add = TRUE;
						for (k = 0; k < s_friend_count; k++)
						{
							if (_stricmp(s_friends[k].player_id, f->player_id) == 0)
							{
								show_add = FALSE;
								break;
							}
						}
					}
					firefight_draw_mcc_nameplate(card_x0, ry0, card_x1, (short)(ry0 + 25),
						f->emblem.nameplate, 0, f->online ? 0.96f : 0.48f);
					soc_quad(card_x0, (short)(ry0 + 25), card_x1, ry1, 0xCC06162EUL);
					soc_border_box(card_x0, ry0, card_x1, ry1, 0x00000000UL,
						row_hov ? 0xFFFFFFFFUL : (f->online ? 0xFF2896FFUL : 0x773A5470UL));
					firefight_draw_player_emblem((short)(card_x0 + 4), (short)(ry0 + 3), 18, &f->emblem, f->online ? 1.0f : 0.55f);
					soc_quad((short)(card_x0 + 26), (short)(ry0 + 9), (short)(card_x0 + 32), (short)(ry0 + 15), dot_col);
					soc_draw_text((short)(card_x0 + 36), (short)(card_x1 - 4), (real)(ry0 + 12), small_font, 0.70f, 0,
						f->online ? &white : &muted, title_buf);

					soc_draw_text((short)(card_x0 + 4), (short)(card_x1 - 4), (real)(ry0 + 31), small_font, 0.58f, 0,
						(f->status_code == _social_status_away) ? &gold : (f->online ? &ice_cyan : &muted),
						f->online ? (f->activity[0] ? f->activity : ((f->status_code == _social_status_away) ? "Away" : "Online")) : "Offline");

					if (f->joinable && f->join_address[0])
					{
						firefight_draw_social_button((short)(dx0 + 14), (short)(ry1 - 15), 44, 13, TRUE, 1.0f);
						soc_draw_text((short)(dx0 + 14), (short)(dx0 + 58), (real)(ry1 - 8), small_font, 0.52f, 2, &green, "JOIN");
					}
					else if (show_add)
					{
						firefight_draw_social_button((short)(dx0 + 14), (short)(ry1 - 15), 44, 13, TRUE, 1.0f);
						soc_draw_text((short)(dx0 + 14), (short)(dx0 + 58), (real)(ry1 - 8), small_font, 0.52f, 2, &ice_cyan, "+ADD");
					}
					firefight_draw_social_button((short)(dx0 + 62), (short)(ry1 - 15), 44, 13, FALSE, 1.0f);
					soc_draw_text((short)(dx0 + 62), (short)(dx0 + 106), (real)(ry1 - 8), small_font, 0.52f, 2, &ice_cyan, "INV");

					firefight_draw_social_button((short)(dx0 + 110), (short)(ry1 - 15), 44, 13, FALSE, 1.0f);
					soc_draw_text((short)(dx0 + 110), (short)(dx0 + 154), (real)(ry1 - 8), small_font, 0.52f, 2, &white, "MSG");

					firefight_draw_social_button((short)(dx0 + 158), (short)(ry1 - 15), (short)(dx1 - dx0 - 172), 13, FALSE, 1.0f);
					soc_draw_text((short)(dx0 + 158), (short)(dx1 - 14), (real)(ry1 - 8), small_font, 0.52f, 2, &gold, "PROFILE");
				}
			}

			/* Subtle footer divider + hint */
			firefight_draw_social_divider((short)(dx0 + 10), (short)(dy1 - 24), (short)(dx1 - 10), 1, 0.85f);
			soc_draw_text((short)(dx0 + 10), (short)(dx1 - 10), (real)(dy1 - 13), small_font, 0.62f, 2, &ice_cyan,
				(!is_menu && chat_on) ? "[F10] HIDE  |  [U] CHAT" : "[F10] HIDE");
		}
	}

	/* 3. Bottom-Left Docked Halo CE Forge Objectives-Style Multi-Channel Chat ([T]/[U]) */
	if (s_chat_open)
	{
		static char const *const s_ch_names[6] = { "GLOBAL", "CLAN", "FRIENDS", "IN-GAME", "TEAM", "ROOM" };
		static short const s_menu_tabs[4] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends };
		static short const s_game_tabs[6] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends, _faber_chat_ingame, _faber_chat_team };
		short const *tab_ids = in_game_now ? s_game_tabs : s_menu_tabs;
		short cx0 = (short)(screen_left + 8), cy0 = 256, cx1 = (short)(cx0 + 416), cy1 = 468;
		short shown = 0;
		short tab_cnt = in_game_now ? 6 : 4;
		short tw = (tab_cnt == 6) ? 63 : 95;
		short tpitch = (tab_cnt == 6) ? 66 : 99;
		boolean f_hov = (s_hover_x >= (short)(cx1 - 126) && s_hover_x <= (short)(cx1 - 80) &&
			s_hover_y >= (short)(cy0 + 4) && s_hover_y <= (short)(cy0 + 23));
		boolean l_hov = (s_hover_x >= (short)(cx1 - 76) && s_hover_x <= (short)(cx1 - 30) &&
			s_hover_y >= (short)(cy0 + 4) && s_hover_y <= (short)(cy0 + 23));
		boolean x_hov = (s_hover_x >= (short)(cx1 - 26) && s_hover_x <= (short)(cx1 - 6) &&
			s_hover_y >= (short)(cy0 + 4) && s_hover_y <= (short)(cy0 + 23));

		firefight_draw_social_box(cx0, cy0, (short)(cx1 - cx0), (short)(cy1 - cy0), TRUE, 0.98f);

		/* Authentic Forge Objectives Box Header (large_font title + Forge pill toggles + [X]) */
		soc_draw_text((short)(cx0 + 14), (short)(cx0 + 180), (real)(cy0 + 14), large_font, 0.84f, 0, &white, "CHAT");

		firefight_draw_social_pill((short)(cx1 - 126), (short)(cy0 + 4), 46, 19, (s_chat_filter_all || f_hov), 1.0f);
		soc_draw_text((short)(cx1 - 124), (short)(cx1 - 82), (real)(cy0 + 13), small_font, 0.60f, 2,
			(s_chat_filter_all || f_hov) ? &white : &ice_cyan, s_chat_filter_all ? "ALL" : "ONLY");

		firefight_draw_social_pill((short)(cx1 - 76), (short)(cy0 + 4), 46, 19, (s_live_feed_enabled || l_hov), 1.0f);
		soc_draw_text((short)(cx1 - 74), (short)(cx1 - 32), (real)(cy0 + 13), small_font, 0.60f, 2,
			s_live_feed_enabled ? &green : (l_hov ? &white : &muted), "FEED");

		firefight_draw_social_button((short)(cx1 - 26), (short)(cy0 + 4), 20, 19, x_hov, 1.0f);
		soc_draw_text((short)(cx1 - 26), (short)(cx1 - 6), (real)(cy0 + 13), small_font, 0.64f, 2, x_hov ? &white : &ice_cyan, "X");

		/* Forge Rounded Channel Tabs Row (directly below header divider, same layout as Dev/Spawn menus) */
		for (i = 0; i < tab_cnt; i++)
		{
			short ch_id = tab_ids[i];
			short tx0 = (short)(cx0 + 12 + i * tpitch);
			short tx1 = (short)(tx0 + tw);
			short ty0 = (short)(cy0 + 32);
			short ty1 = (short)(cy0 + 52);
			boolean send_act = (s_chat_channel == ch_id);
			boolean f_on = (s_channel_filter_mask & (1u << ch_id)) != 0;
			boolean thov = (s_hover_x >= tx0 && s_hover_x <= tx1 && s_hover_y >= ty0 && s_hover_y <= ty1);
			firefight_draw_social_pill(tx0, ty0, tw, 20, (send_act || thov), 0.98f);
			soc_quad((short)(tx0 + 7), (short)(ty0 + 8), (short)(tx0 + 11), (short)(ty0 + 12),
				f_on ? 0xFF3CE07AUL : 0x66405870UL);
			soc_draw_text((short)(tx0 + 14), (short)(tx1 - 6), (real)(ty0 + 10), small_font, 0.62f, 2,
				send_act ? &white : (f_on ? &ice_cyan : &muted), s_ch_names[ch_id]);
		}
		firefight_draw_social_divider((short)(cx0 + 12), (short)(cy0 + 55), (short)(cx1 - 12), 2, 1.0f);

		/* Clean Message Rows using small_font (0.72f) */
		for (i = (short)(s_message_count - 1 - s_chat_scroll); i >= 0 && shown < 7; i--)
		{
			struct faber_social_message const *m = &s_messages[i];
			char line[256];
			char body_clean[FABER_SOCIAL_MAX_CHAT_LEN];
			char const *ch_tag;
			real_argb_color line_col = white;
			short row_y;
			if (!faber_social_channel_available(m->channel))
				continue;
			if (s_chat_filter_all)
			{
				if (!(s_channel_filter_mask & (1u << m->channel)))
					continue;
			}
			else if (m->channel != s_chat_channel)
			{
				continue;
			}
			snprintf(body_clean, sizeof(body_clean), "%s", m->body);
			if (config_boolean("social.profanity_filter"))
				text_filter_utf8(body_clean);

			if (m->is_dm) { ch_tag = "DM"; line_col = gold; }
			else if (m->channel == _faber_chat_room) { ch_tag = m->room[0] ? m->room : faber_social_current_room(); line_col = ice_cyan; }
			else if (m->channel == _faber_chat_clan) { ch_tag = (m->clan_tag[0] ? m->clan_tag : "CLAN"); line_col = clan_col; }
			else if (m->channel == _faber_chat_friends) { ch_tag = "FRND"; line_col = gold; }
			else if (m->channel == _faber_chat_ingame) { ch_tag = "GAME"; line_col = white; }
			else if (m->channel == _faber_chat_team) { ch_tag = "TEAM"; line_col = team_col; }
			else { ch_tag = firefight_stats_country_code_str(m->country_idx); line_col = white; }

			row_y = (short)(cy1 - 51 - shown * 17);
			if ((shown & 1) != 0)
				soc_quad((short)(cx0 + 10), (short)(row_y + 1), (short)(cx1 - 10), (short)(row_y + 16), 0x1E0A264AUL);
			snprintf(line, sizeof(line), "[%s] %s: %s", ch_tag, m->sender_name, body_clean);
			soc_draw_text((short)(cx0 + 14), (short)(cx1 - 14),
				(real)(row_y + 9), small_font, 0.72f, 0, &line_col, line);
			shown++;
		}
		if (shown == 0)
		{
			char const *empty_msg = "NO MESSAGES YET - PRESS [TAB] TO SWITCH CHANNEL";
			if (s_chat_channel == _faber_chat_clan)
			{
				char ct[8];
				firefight_stats_get_clan_tag(NONE, ct, sizeof(ct));
				if (!ct[0])
					empty_msg = "TYPE /clan TAG OR SET IN ROSTER TO CHAT WITH CLAN";
			}
			soc_draw_text((short)(cx0 + 14), (short)(cx1 - 14), (real)(cy0 + 114), small_font, 0.70f, 2,
				&ice_cyan, empty_msg);
		}

		/* Forge Pill Text Input Bar at Bottom */
		firefight_draw_social_pill((short)(cx0 + 10), (short)(cy1 - 29), (short)(cx1 - cx0 - 20), 22, s_chat_input_active, 1.0f);
		{
			char inp[FABER_SOCIAL_MAX_CHAT_LEN + 48];
			if (s_chat_input_active)
			{
				if (s_chat_channel == _faber_chat_friends && s_dm_target_name[0])
					snprintf(inp, sizeof(inp), "[DM->%s] > %s_", s_dm_target_name, s_chat_input);
				else if (s_chat_channel == _faber_chat_room)
					snprintf(inp, sizeof(inp), "[#%s] > %s_", faber_social_current_room(), s_chat_input);
				else
					snprintf(inp, sizeof(inp), "[%s] > %s_", s_ch_names[PIN(s_chat_channel, 0, 5)], s_chat_input);
			}
			else
			{
				snprintf(inp, sizeof(inp), "Click to type  |  [Tab] Channel  |  [Esc] Close");
			}
			soc_draw_text((short)(cx0 + 20), (short)(cx1 - 18), (real)(cy1 - 18), small_font, 0.72f, 0,
				s_chat_input_active ? &white : &ice_cyan, inp);
		}
	}

	/* 4. Live Invite Toast (Forge Objectives Box) */
	if (s_invite.active)
	{
		short ix0 = (short)(screen_left + 8), iy0 = s_chat_open ? 196 : 388;
		short ix1 = (short)(ix0 + 296), iy1 = (short)(iy0 + 54);
		char title[96];
		firefight_draw_social_box(ix0, iy0, (short)(ix1 - ix0), (short)(iy1 - iy0), TRUE, 0.98f);
		snprintf(title, sizeof(title), "INVITE FROM %s", s_invite.from_name[0] ? s_invite.from_name : "FRIEND");
		soc_draw_text((short)(ix0 + 12), (short)(ix1 - 12), (real)(iy0 + 12), large_font, 0.72f, 0, &gold, title);
		soc_draw_text((short)(ix0 + 12), (short)(ix1 - 12), (real)(iy0 + 30), small_font, 0.64f, 0, &white, s_invite.map_mode);
		soc_draw_text((short)(ix0 + 12), (short)(ix1 - 12), (real)(iy0 + 44), small_font, 0.62f, 0, &green,
			"[F9] ACCEPT   |   [F8] DECLINE");
	}

	/* 5. Transient Status Toast (Forge Pill) */
	if (s_status_toast[0] && system_milliseconds() < s_status_toast_until_ms)
	{
		firefight_draw_social_pill((short)(screen_right - 254), 446, 248, 23, TRUE, 0.96f);
		soc_draw_text((short)(screen_right - 244), (short)(screen_right - 16), 457.5f, small_font, 0.70f, 2,
			&green, s_status_toast);
	}

	if (prev_ui_off != 0)
		halo_screen_ui_offset(TRUE);
}

boolean faber_social_handle_pointer(struct halo_ui_pointer const *pointer)
{
	/* pointer coords from ui_point_from_window() are centered on 640x480; convert once to [0..halo_screen_width()] */
	short half_extra = (short)((halo_screen_width() - 640) / 2);
	short screen_w = (short)halo_screen_width();
	boolean in_main_menu = faber_social_is_main_menu();
	boolean show_menu_ui = in_main_menu && (config_boolean("social.main_menu_ui") != 0);
	boolean chat_on = faber_social_chat_available();
	short mx, my, cx, cy, i;
	short dx0, dy0, dx1, dy1, tab_x0, tab_y0, tab_x1, tab_y1;

	if (!pointer || !faber_social_is_enabled() || faber_overlay_host_active())
		return FALSE;

	mx = (short)(pointer->x + half_extra);
	my = pointer->y;
	s_hover_x = mx;
	s_hover_y = my;

	faber_social_get_drawer_layout(in_main_menu, screen_w,
		&dx0, &dy0, &dx1, &dy1, &tab_x0, &tab_y0, &tab_x1, &tab_y1);

	/* Scroll wheel over open drawer or chat */
	if (pointer->wheel_steps != 0)
	{
		if (s_drawer_open && mx >= dx0 && mx <= dx1 && my >= dy0 && my <= dy1)
		{
			short cnt = (s_drawer_tab == _social_tab_online) ? s_online_player_count :
				((s_drawer_tab == _social_tab_requests) ? s_request_count : s_friend_count);
			s_drawer_scroll = (short)PIN(s_drawer_scroll - pointer->wheel_steps, 0, MAX(0, cnt - 4));
			return TRUE;
		}
		if (s_chat_open && mx <= 424 && my >= 256)
		{
			s_chat_scroll = (short)PIN(s_chat_scroll + pointer->wheel_steps, 0, MAX(0, s_message_count - 6));
			return TRUE;
		}
	}

	/* Right-click on Chat channel tab toggles its filter bit */
	if (pointer->right_clicks > 0 && s_chat_open)
	{
		static short const s_menu_tabs[4] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends };
		static short const s_game_tabs[6] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends, _faber_chat_ingame, _faber_chat_team };
		short const *tab_ids = in_main_menu ? s_menu_tabs : s_game_tabs;
		short cx0 = 8, cy0 = 256, cx1 = (short)(cx0 + 416);
		short tab_cnt = in_main_menu ? 4 : 6;
		short tw = (tab_cnt == 6) ? 63 : 95;
		short tpitch = (tab_cnt == 6) ? 66 : 99;
		if (mx >= cx0 && mx <= cx1 && my >= (short)(cy0 + 30) && my <= (short)(cy0 + 54))
		{
			for (i = 0; i < tab_cnt; i++)
			{
				short ch_id = tab_ids[i];
				short tx0 = (short)(cx0 + 12 + i * tpitch);
				if (mx >= tx0 && mx <= (short)(tx0 + tw))
				{
					s_channel_filter_mask ^= (unsigned char)(1u << ch_id);
					if ((s_channel_filter_mask & 0x3F) == 0)
						s_channel_filter_mask = (unsigned char)(1u << ch_id);
					return TRUE;
				}
			}
		}
	}

	if (pointer->left_clicks == 0)
		return FALSE;

	cx = (short)(pointer->click_x + half_extra);
	cy = pointer->click_y;

	/* Vertical Right-Edge S O C I A L tab click (handle BEFORE outside-chat dismiss!) */
	if ((show_menu_ui || s_drawer_open || s_drawer_slide > 0.01f || s_chat_open) &&
		cx >= tab_x0 && cx <= tab_x1 && cy >= tab_y0 && cy <= tab_y1)
	{
		faber_social_toggle_drawer();
		return TRUE;
	}

	/* Collapsed bottom-left CHAT button (menus only, click-only when visible) */
	if (!s_chat_open && show_menu_ui && chat_on)
	{
		struct ui_theme_overlay_override const *ov_chat = ui_theme_overlay_get("social_chat");
		short off_x = (ov_chat && ov_chat->has_x) ? ov_chat->x : 0;
		short off_y = (ov_chat && ov_chat->has_y) ? ov_chat->y : 0;
		short bx0 = (short)(8 + off_x), bx1 = (short)(bx0 + 88);
		short by0 = (short)(446 + off_y), by1 = (short)(by0 + 23);
		if (!(ov_chat && ov_chat->hidden) && cx >= bx0 && cx <= bx1 && cy >= by0 && cy <= by1)
		{
			struct key_stroke drain_ks;
			int g = 0;
			s_chat_open = TRUE;
			s_chat_input_active = TRUE;
			s_add_friend_active = FALSE;
			s_clan_edit_active = FALSE;
			s_unread_dm_count = 0;
			while (g++ < 16 && input_get_key(&drain_ks)) {}
			return TRUE;
		}
	}

	/* Invite toast click */
	if (s_invite.active)
	{
		short iy0 = s_chat_open ? 196 : 388;
		if (cx >= 8 && cx <= 304 && cy >= iy0 && cy <= (short)(iy0 + 54))
		{
			if (cx < 156)
			{
				if (s_invite.join_address[0]) p2p_join_invite(s_invite.join_address);
				s_invite.active = FALSE;
			}
			else
			{
				s_invite.active = FALSE;
			}
			return TRUE;
		}
	}

	/* Chat panel clicks */
	if (s_chat_open)
	{
		static short const s_menu_tabs[4] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends };
		static short const s_game_tabs[6] = { _faber_chat_global, _faber_chat_room, _faber_chat_clan, _faber_chat_friends, _faber_chat_ingame, _faber_chat_team };
		short const *tab_ids = in_main_menu ? s_menu_tabs : s_game_tabs;
		short cx0 = 8, cy0 = 256, cx1 = (short)(cx0 + 416), cy1 = 468;
		short tab_cnt = in_main_menu ? 4 : 6;
		short tw = (tab_cnt == 6) ? 63 : 95;
		short tpitch = (tab_cnt == 6) ? 66 : 99;
		if (cx >= cx0 && cx <= cx1 && cy >= cy0 && cy <= cy1)
		{
			if (cx >= (short)(cx1 - 28) && cy <= (short)(cy0 + 27))
			{
				s_chat_open = FALSE;
				s_chat_input_active = FALSE;
				return TRUE;
			}
			if (cy >= (short)(cy0 + 2) && cy <= (short)(cy0 + 27))
			{
				if (cx >= (short)(cx1 - 126) && cx <= (short)(cx1 - 80))
				{
					s_chat_filter_all = !s_chat_filter_all;
					s_chat_scroll = 0;
					return TRUE;
				}
				if (cx >= (short)(cx1 - 76) && cx <= (short)(cx1 - 30))
				{
					s_live_feed_enabled = !s_live_feed_enabled;
					return TRUE;
				}
			}
			if (cy >= (short)(cy0 + 30) && cy <= (short)(cy0 + 54))
			{
				for (i = 0; i < tab_cnt; i++)
				{
					short ch_id = tab_ids[i];
					short tx0 = (short)(cx0 + 12 + i * tpitch);
					if (cx >= tx0 && cx <= (short)(tx0 + tw))
					{
						s_chat_channel = ch_id;
						s_channel_filter_mask |= (unsigned char)(1u << ch_id);
						s_chat_scroll = 0;
						if (ch_id == _faber_chat_friends)
						{
							s_unread_dm_count = 0;
							s_dm_target_id[0] = '\0';
							s_dm_target_name[0] = '\0';
						}
						return TRUE;
					}
				}
			}
			if (cy >= (short)(cy1 - 31))
			{
				s_chat_input_active = TRUE;
				s_add_friend_active = FALSE;
				s_clan_edit_active = FALSE;
			}
			return TRUE;
		}
		else if (!s_drawer_open || cx < dx0)
		{
			/* Clicking outside Chat cleanly dismisses it without passing click to background UI */
			s_chat_open = FALSE;
			s_chat_input_active = FALSE;
			return TRUE;
		}
	}

	/* Social Drawer clicks */
	if (s_drawer_open)
	{
		if (cx >= dx0 && cx <= dx1 && cy >= dy0 && cy <= dy1)
		{
			/* Guide Blade shortcut */
			if (cx >= (short)(dx1 - 76) && cx <= (short)(dx1 - 31) && cy <= (short)(dy0 + 27))
			{
				s_drawer_open = FALSE;
				s_add_friend_active = FALSE;
				s_clan_edit_active = FALSE;
				faber_guide_open_tab(_faber_guide_tab_leaderboards);
				return TRUE;
			}
			/* Close X */
			if (cx >= (short)(dx1 - 28) && cy <= (short)(dy0 + 27))
			{
				s_drawer_open = FALSE;
				s_add_friend_active = FALSE;
				s_clan_edit_active = FALSE;
				return TRUE;
			}
			/* Tabs */
			if (cy >= (short)(dy0 + 30) && cy <= (short)(dy0 + 52))
			{
				short tw = (short)((dx1 - dx0 - 20) / 4);
				short t = (short)PIN((cx - (dx0 + 10)) / MAX(1, tw), 0, 3);
				s_drawer_tab = t;
				s_drawer_scroll = 0;
				return TRUE;
			}
			/* Status pill vs Add Friend bar vs Clan Tag bar */
			if (cy >= (short)(dy0 + 56) && cy <= (short)(dy0 + 78))
			{
				if (cx <= (short)(dx0 + 86))
				{
					faber_social_cycle_status();
					s_add_friend_active = FALSE;
					s_clan_edit_active = FALSE;
				}
				else if (cx <= (short)(dx0 + 194))
				{
					s_add_friend_active = TRUE;
					s_clan_edit_active = FALSE;
					s_chat_input_active = FALSE;
				}
				else
				{
					firefight_stats_get_clan_tag(NONE, s_clan_edit_buf, sizeof(s_clan_edit_buf));
					s_clan_edit_len = (short)strlen(s_clan_edit_buf);
					s_clan_edit_active = TRUE;
					s_add_friend_active = FALSE;
					s_chat_input_active = FALSE;
				}
				return TRUE;
			}
			/* Requests buttons */
			if (s_drawer_tab == _social_tab_requests)
			{
				for (i = 0; i < 6 && (s_drawer_scroll + i) < s_request_count; i++)
				{
					short ry0 = (short)(dy0 + 82 + i * 48);
					short ry1 = (short)(ry0 + 44);
					if (cy >= ry0 && cy <= ry1)
					{
						char pid[24], gt[32], fc[16], e_tgt[48], body[256];
						boolean acc = (cx < (short)(dx0 + 120));
						get_local_identity(pid, sizeof(pid), gt, sizeof(gt), fc, sizeof(fc));
						json_escape(s_requests[s_drawer_scroll + i].player_id, e_tgt, sizeof(e_tgt));
						snprintf(body, sizeof(body),
							"{\"action\":\"friend_respond\",\"player_id\":\"%s\",\"from_id\":\"%s\",\"accept\":%s}",
							pid, e_tgt, acc ? "true" : "false");
						dispatch_social_post(body, 2);
						soc_set_toast(acc ? "Friend added!" : "Request declined");
						return TRUE;
					}
				}
			}
			else if (s_drawer_tab == _social_tab_friends || s_drawer_tab == _social_tab_online)
			{
				boolean is_on_tab = (s_drawer_tab == _social_tab_online);
				struct faber_social_friend const *list = is_on_tab ? s_online_players : s_friends;
				short list_cnt = is_on_tab ? s_online_player_count : s_friend_count;
				short max_cards = (short)((dy1 - dy0 - 102) / 54);
				char self_pid[24], self_gt[32], self_fc[16];
				if (max_cards < 4) max_cards = 4;
				get_local_identity(self_pid, sizeof(self_pid), self_gt, sizeof(self_gt), self_fc, sizeof(self_fc));
				for (i = 0; i < max_cards && (s_drawer_scroll + i) < list_cnt; i++)
				{
					short ry0 = (short)(dy0 + 82 + i * 54);
					short ry1 = (short)(ry0 + 49);
					struct faber_social_friend const *f = &list[s_drawer_scroll + i];
					if (ry1 > (short)(dy1 - 24))
						break;
					if (cy >= ry0 && cy <= ry1)
					{
						if (cy >= (short)(ry1 - 16))
						{
							if (cx <= (short)(dx0 + 60))
							{
								if (f->joinable && f->join_address[0])
									p2p_join_invite(f->join_address);
								else if (is_on_tab && _stricmp(f->player_id, self_pid) != 0)
									faber_social_request_friend(f->player_id);
							}
							else if (cx <= (short)(dx0 + 108))
								faber_social_send_invite(f->player_id);
							else if (cx <= (short)(dx0 + 156))
								faber_social_open_dm(f->player_id, f->gamertag);
							else
								faber_social_inspect_profile(f->player_id, f->gamertag);
						}
						else
						{
							faber_social_inspect_profile(f->player_id, f->gamertag);
						}
						return TRUE;
					}
				}
			}
			return TRUE;
		}
		else
		{
			/* Click outside open drawer on the dimmed backdrop closes drawer & locks background clicks */
			s_drawer_open = FALSE;
			s_add_friend_active = FALSE;
			s_clan_edit_active = FALSE;
			return TRUE;
		}
	}

	return FALSE;
}
