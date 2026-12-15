/*
 * FABER_GUIDE.H
 *
 * Xbox 360 Guide-style Halo CE in-game blade delegating to FaberOnlineLite.dll
 * or external FaberOnline overlay host (zero internal WebView2).
 * with directional edge-to-transparent background gradient dimming.
 */
#ifndef __FABER_GUIDE_H
#define __FABER_GUIDE_H
#pragma once

#include "cseries/cseries.h"
#include "halo_ui_pointer.h"

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	_faber_guide_tab_profile = 0,
	_faber_guide_tab_leaderboards = 1,
	_faber_guide_tab_challenges = 2,
	_faber_guide_tab_events = 3,
	_faber_guide_tab_comms = 4,
	FABER_GUIDE_TAB_COUNT = 5
};

void faber_guide_open_url(char const *url, int tab_index);
void faber_guide_open_tab(int tab_index);
void faber_guide_open_profile(char const *gamertag, char const *player_id);
void faber_guide_toggle(void);
void faber_guide_close(void);
int faber_guide_is_open(void);
void faber_guide_update(void);
void faber_guide_draw(boolean in_main_menu);
boolean faber_guide_handle_pointer(struct halo_ui_pointer const *pointer);
int faber_overlay_host_active(void);
int faber_overlay_signal_host(int open_guide);

#ifdef __cplusplus
}
#endif

#endif /* __FABER_GUIDE_H */
