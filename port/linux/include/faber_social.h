/*
 * FABER_SOCIAL.H
 *
 * Built-in MCC-style collapsible Social Roster ([F10]), Global / Party / Direct
 * Friend Chat ([T]), live Invite Toasts ([F9]/[F8]), 15s rich presence heartbeat,
 * and remote Profile Inspection tied 1:1 to https://halostats.cc/api/social.
 */
#ifndef __FABER_SOCIAL_H
#define __FABER_SOCIAL_H
#pragma once

#include "cseries/cseries.h"
#include "math/integer_math.h"
#include "halo_ui_pointer.h"
#include "faber_armor.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FIREFIGHT_EMBLEM_FOREGROUND_COUNT
#define FIREFIGHT_EMBLEM_FOREGROUND_COUNT 196
#endif
#ifndef FIREFIGHT_EMBLEM_HALO3_COUNT
#define FIREFIGHT_EMBLEM_HALO3_COUNT 47
#endif
#ifndef FIREFIGHT_EMBLEM_HALO4_START
#define FIREFIGHT_EMBLEM_HALO4_START 47
#endif
#ifndef FIREFIGHT_EMBLEM_S2_START
#define FIREFIGHT_EMBLEM_S2_START 164
#endif
#ifndef FIREFIGHT_EMBLEM_BACKGROUND_COUNT
#define FIREFIGHT_EMBLEM_BACKGROUND_COUNT 16
#endif
#ifndef FIREFIGHT_EMBLEM_COLOR_COUNT
#define FIREFIGHT_EMBLEM_COLOR_COUNT 18
#endif
#ifndef FIREFIGHT_NAMEPLATE_MAX_ID
#define FIREFIGHT_NAMEPLATE_MAX_ID 511
#endif
#ifndef FIREFIGHT_NAMEPLATE_FLAG_COUNT
#define FIREFIGHT_NAMEPLATE_FLAG_COUNT 24
#endif
#ifndef FIREFIGHT_MASTERY_WEAPON_COUNT
#define FIREFIGHT_MASTERY_WEAPON_COUNT 10
#endif

struct firefight_emblem_info
{
	short foreground;
	short background;
	boolean secondary_layer;
	short primary_color;
	short secondary_color;
	short background_color;
	short nameplate;
};

struct firefight_mcc_rank_info
{
	short tour_number;
	char const *tour_name;
	short rank_in_tour;
	char const *rank_name;
	long total_xp;
	long xp_in_rank;
	long xp_for_next_rank;
};

struct firefight_h3_ranked_info
{
	short rank_index;
	char const *rank_name;
	long points;
	long next_rank_points;
	long wins;
	long losses;
	long draws;
};

#define FABER_SOCIAL_MAX_FRIENDS 48
#define FABER_SOCIAL_MAX_ONLINE 48
#define FABER_SOCIAL_MAX_REQUESTS 16
#define FABER_SOCIAL_MAX_MESSAGES 48
#define FABER_SOCIAL_MAX_CHAT_LEN 180

enum faber_social_status
{
	_social_status_offline = 0,
	_social_status_online = 1,
	_social_status_away = 2
};

enum faber_social_drawer_tab
{
	_social_tab_friends = 0,
	_social_tab_online = 1,
	_social_tab_lobby = 2,
	_social_tab_requests = 3,
	FABER_SOCIAL_TAB_COUNT = 4
};

enum faber_social_chat_channel
{
	_faber_chat_global = 0,
	_faber_chat_clan = 1,
	_faber_chat_friends = 2,
	_faber_chat_ingame = 3,
	_faber_chat_team = 4,
	_faber_chat_room = 5,
	FABER_CHAT_CHANNEL_COUNT = 6
};

struct faber_social_friend
{
	char player_id[24];
	char gamertag[32];
	char friend_code[16];
	char activity[80];
	short players_cur;
	short players_max;
	char join_address[64];
	char clan_tag[8];
	short status_code;
	boolean online;
	boolean joinable;
	short country_idx;
	struct firefight_emblem_info emblem;
	struct faber_armor_loadout armor;
	long last_seen_sec;
};

struct faber_social_request
{
	char player_id[24];
	char gamertag[32];
	char friend_code[16];
	boolean incoming;
};

struct faber_social_message
{
	long id;
	short channel;
	char sender_id[24];
	char sender_name[32];
	char target_id[24];
	char body[FABER_SOCIAL_MAX_CHAT_LEN];
	char join_code[64];
	char clan_tag[8];
	char room[24];
	long timestamp_sec;
	short country_idx;
	boolean is_dm;
};

struct faber_social_invite
{
	long id;
	char from_id[24];
	char from_name[32];
	char map_mode[80];
	char join_address[64];
	unsigned long received_ms;
	boolean active;
};

struct faber_remote_profile
{
	boolean loaded;
	boolean loading;
	char player_id[24];
	char gamertag[32];
	char friend_code[16];
	char activity[80];
	boolean online;
	short country_idx;
	struct firefight_emblem_info emblem;
	struct faber_armor_loadout armor;
	struct firefight_mcc_rank_info mcc_rank;
	struct firefight_h3_ranked_info h3_ranked;
	long total_kills;
	long total_deaths;
	long total_assists;
	long total_headshots;
	long total_matches;
	long total_seconds;
	long best_spree;
	long ranked_wins;
	long ranked_losses;
	short achievement_score;
	short achievements_unlocked;
	long total_medals;
	long weapon_kills[FIREFIGHT_MASTERY_WEAPON_COUNT];
	long top_medal_counts[6];
};

void faber_social_initialize(void);
void faber_social_update(void);
void faber_social_poll_lobby_armor(void);
void faber_social_draw(boolean in_main_menu);
boolean faber_social_is_enabled(void);
boolean faber_social_chat_available(void);
void faber_social_send_from_ingame(short social_channel, char const *text);
void faber_social_on_ingame_chat(char const *sender_name, char const *text, boolean is_team);
boolean faber_social_handle_pointer(struct halo_ui_pointer const *pointer);
boolean faber_social_is_drawer_open(void);
boolean faber_social_is_chat_open(void);
boolean faber_social_is_typing(void);
boolean faber_social_recently_closed_esc(void);
boolean faber_social_has_active_invite(void);
boolean faber_social_handle_back(void);
void faber_social_toggle_drawer(void);
short faber_social_get_status(void);
void faber_social_cycle_status(void);
void faber_social_open_dm(char const *player_id, char const *gamertag);
void faber_social_send_invite(char const *player_id);
void faber_social_request_friend(char const *code_or_name);
void faber_social_inspect_profile(char const *player_id, char const *gamertag);
boolean faber_social_consume_pending_inspect(struct faber_remote_profile *out_prof);
struct faber_remote_profile const *faber_social_get_cached_profile(void);
void faber_social_close_remote_profile(void);

/* Bridge / rendering & stats helpers (port/linux/game/faber_social_bridge.c) */
void firefight_draw_social_panel(short x, short y, short w, short h, real alpha);
void firefight_draw_social_box(short x, short y, short w, short h, boolean with_header, real alpha);
void firefight_draw_social_drawer_right(short x, short y, short w, short h, real alpha);
void firefight_draw_social_side_tab(short x, short y, short w, short h, boolean active, real alpha);
void firefight_draw_social_pill(short x, short y, short w, short h, boolean active, real alpha);
void firefight_draw_social_button(short x, short y, short w, short h, boolean focused, real alpha);
void firefight_draw_social_divider(short x0, short y0, short x1, short height, real alpha);
void firefight_draw_social_header(short x, short y, short w, short h, boolean gold_accent, real alpha);
void firefight_draw_social_icon(short icon_index, short x, short y, short size, pixel32 tint_argb);
void firefight_draw_edge_gradient_dim(short screen_w, short screen_h, short blade_edge_x, boolean from_left, real progress);
void firefight_draw_mcc_nameplate(short x0, short y0, short x1, short y1, short nameplate_id, pixel32 armor_accent, real alpha);
void firefight_draw_player_emblem(short x0, short y0, short size, struct firefight_emblem_info const *emblem, real alpha);
void firefight_draw_mcc_rank_shield(short x0, short y0, short size, pixel32 accent, real alpha);
void firefight_stats_get_player_id(long profile_index, char *out_id, size_t id_size);
void firefight_stats_get_friend_code(long profile_index, char *out_code, size_t code_sz);
void firefight_stats_get_api_base_url(char *out_base, size_t base_sz);
boolean firefight_stats_build_signed_headers_ex(char const *method, char const *api_path, char const *body, char *out_headers, size_t out_size);
boolean firefight_stats_build_signed_headers(char const *path, char const *body, char *out_headers, size_t headers_sz);
void firefight_stats_get_emblem(long profile_index, struct firefight_emblem_info *out_emblem);
short firefight_stats_get_country_code_idx(long profile_index);
char const *firefight_stats_country_code_str(short country_idx);
void firefight_stats_get_clan_tag(long profile_index, char *out_tag, size_t tag_sz);
void firefight_stats_set_clan_tag(long profile_index, char const *tag);
void faber_social_draw_remote_profile_modal(void);
boolean faber_social_handle_remote_profile_pointer(struct halo_ui_pointer const *pointer);

#ifdef __cplusplus
}
#endif

#endif /* __FABER_SOCIAL_H */
