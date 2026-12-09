#ifndef OPENFORGE_CREDITS_H
#define OPENFORGE_CREDITS_H

#ifdef __cplusplus
extern "C" {
#endif

void openforge_credits_enter(void);
void openforge_credits_exit(void);
int openforge_credits_active(void);
void openforge_credits_update(float dt);
void openforge_credits_draw(
	short win_x0,
	short win_y0,
	short win_x1,
	short win_y1,
	long font_index);
int openforge_credits_run_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_CREDITS_H */
