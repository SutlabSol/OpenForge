#ifndef OPENFORGE_COSMETICS_H
#define OPENFORGE_COSMETICS_H

#ifdef __cplusplus
extern "C" {
#endif

void openforge_cosmetics_sync(void);
void openforge_cosmetics_shutdown(void);

int openforge_main_menu_faberlive_pill_visible(void);
void openforge_main_menu_faberlive_clear_hover(void);
void openforge_main_menu_faberlive_draw(short vp_w, short vp_h, long font_index);
int openforge_main_menu_faberlive_handle_pointer(float win_x, float win_y,
	float click_win_x, float click_win_y, int left_clicks);

void openforge_scoreboard_draw_faberlive_card(short panel_x0, short panel_y0, short panel_x1, float alpha);
void openforge_scoreboard_draw_local_row_badge(short row_x0, short row_y0, short row_x1, short row_y1, float alpha);
void openforge_cosmetics_draw_armor_fx(void);
int openforge_cosmetics_force_scoreboard(void);
void openforge_cosmetics_set_fp_hands_draw(int drawing_hands);
void openforge_cosmetics_apply_local_model_skin(
	long unique_identifier,
	int first_person,
	short change_color_source,
	int has_reflection_cube,
	float perp_brightness,
	float par_brightness,
	void *diffuse_change_color_rgb,
	void *self_illumination_rgb,
	void *perpendicular_argb,
	void *parallel_argb);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_COSMETICS_H */
