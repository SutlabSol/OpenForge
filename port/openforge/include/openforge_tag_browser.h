/*
 * OPENFORGE_TAG_BROWSER.H
 *
 * Cross-Map Tag Browser & 3D Preview UI ([F9] / Main Menu Asset Packs).
 * Browses and pulls tags across maps/ (Xbox v5), custom_maps/ (CE v609 / PC v7),
 * and mcc_maps/ (MCC v13) with automatic MCC 960p->480p HUD Fix.
 */

#ifndef OPENFORGE_TAG_BROWSER_H
#define OPENFORGE_TAG_BROWSER_H

#ifdef __cplusplus
extern "C" {
#endif

void openforge_tag_browser_enter(void);
void openforge_tag_browser_open_modal(void);
void openforge_tag_browser_close(void);
int openforge_tag_browser_active(void);
int openforge_tag_browser_is_main_menu(void);

void openforge_tag_browser_update(float dt);
void openforge_tag_browser_poll_and_dispatch(void);
void openforge_tag_browser_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next, int tab_map,
	int enter, int rescan, int back,
	int key_maps, int key_space, int key_all, int key_index_all);
void openforge_tag_browser_draw(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_TAG_BROWSER_H */
