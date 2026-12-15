/*
 * FABER_GUIDE.C
 *
 * Thin Faber Guide delegator backed by FaberOnlineLite.dll (faber_lite_loader)
 * when standalone, or FaberOnline's host overlay event bridge when launched
 * with HALO_FABERLIVE_OVERLAY=1. Zero internal WebView2 dependencies.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cseries/cseries.h"
#include "main/console.h"
#include "faber_guide.h"
#include "faber_social.h"
#include "faber_lite_loader.h"

#define PLATFORM_UI_ED_KEY_SHIFT  (1u << 3)
#define PLATFORM_UI_ED_KEY_F9     (1u << 13)
#define PLATFORM_UI_ED_KEY_TAB    (1u << 15)
#define PLATFORM_UI_ED_KEY_ALT_F1 (1u << 17)

extern unsigned int platform_guide_poll_keys(unsigned int *pressed_out);
extern int platform_overlay_host_active(void);
extern int platform_overlay_signal_host(int open_guide);
#ifdef OPENFORGE_BUILD
extern int openforge_monitor_mode_active(void);
#else
static int openforge_monitor_mode_active(void) { return 0; }
#endif

extern void platform_log(char const *format, ...);
extern int platform_open_web_overlay(char const *url);
extern boolean network_chat_typing(void);

static int s_guide_tab = _faber_guide_tab_profile;

int faber_overlay_host_active(void)
{
	return fl_loader_is_hub_managed() || platform_overlay_host_active();
}

int faber_overlay_signal_host(int open_guide)
{
	return platform_overlay_signal_host(open_guide);
}

void faber_guide_open_url(char const *url, int tab_index)
{
	if (tab_index >= 0 && tab_index < FABER_GUIDE_TAB_COUNT)
		s_guide_tab = tab_index;

	if (faber_overlay_host_active())
	{
		fl_loader_open_guide(s_guide_tab);
		return;
	}
	if (fl_loader_is_ready())
	{
		if (fl_loader_is_signed_in())
			fl_loader_open_guide(s_guide_tab);
		else
			fl_loader_open_auth(0);
		return;
	}
	/* Offline / Lite DLL absent: open explicit external URL only when non-empty and user clicked directly. */
	if (url && url[0])
		platform_open_web_overlay(url);
}

void faber_guide_open_tab(int tab_index)
{
	if (tab_index < 0 || tab_index >= FABER_GUIDE_TAB_COUNT)
		tab_index = _faber_guide_tab_profile;
	s_guide_tab = tab_index;

	if (faber_overlay_host_active())
	{
		fl_loader_open_guide(tab_index);
		return;
	}
	if (fl_loader_is_ready())
	{
		if (fl_loader_is_signed_in())
			fl_loader_open_guide(tab_index);
		else
			fl_loader_open_auth(0);
		return;
	}
	platform_log("guide: offline mode (FaberOnlineLite.dll unavailable or signed out)");
}

void faber_guide_open_profile(char const *gamertag, char const *player_id)
{
	(void)gamertag;
	(void)player_id;
	faber_guide_open_tab(_faber_guide_tab_profile);
}

void faber_guide_toggle(void)
{
	faber_guide_open_tab(s_guide_tab);
}

void faber_guide_close(void)
{
	/* Lite / Hub windows are external native overlays; nothing embedded to tear down here. */
}

int faber_guide_is_open(void)
{
	return 0;
}

void faber_guide_update(void)
{
	unsigned int pressed = 0;
	unsigned int held = platform_guide_poll_keys(&pressed);
	boolean text_locked = (console_is_active() || network_chat_typing()) ? TRUE : FALSE;

	if (text_locked)
		return;

	if (pressed & PLATFORM_UI_ED_KEY_ALT_F1)
	{
		faber_guide_toggle();
		return;
	}

	if (!faber_overlay_host_active())
	{
		if ((pressed & PLATFORM_UI_ED_KEY_F9) && !faber_social_has_active_invite() && !openforge_monitor_mode_active())
		{
			faber_guide_open_tab(s_guide_tab);
		}
		else if ((held & PLATFORM_UI_ED_KEY_SHIFT) && (pressed & PLATFORM_UI_ED_KEY_TAB))
		{
			faber_guide_open_tab(s_guide_tab);
		}
	}
}

void faber_guide_draw(boolean in_main_menu)
{
	(void)in_main_menu;
}

boolean faber_guide_handle_pointer(struct halo_ui_pointer const *pointer)
{
	(void)pointer;
	return FALSE;
}
