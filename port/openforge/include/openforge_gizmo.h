/*
 * OPENFORGE_GIZMO.H
 *
 * 3D Transform Axis Lock state, ray-to-axis picking, rotation snap,
 * alignment guide math, and Array Duplicate wireframe ghost preview.
 */

#ifndef OPENFORGE_GIZMO_H
#define OPENFORGE_GIZMO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int openforge_gizmo_get_axis(void);
void openforge_gizmo_set_axis(int axis);
int openforge_gizmo_get_local(void);
void openforge_gizmo_set_local(int local);
char const *openforge_gizmo_axis_label(int axis, int local);
/* Cycles FREE -> WORLD <axis> -> LOCAL <axis> -> FREE (axis in 1..3) */
void openforge_gizmo_cycle_axis_key(int axis_1_to_3);
/* Cycles across all 7 states: FREE, WORLD X/Y/Z, LOCAL X/Y/Z */
void openforge_gizmo_step_axis_state(int dir);

int openforge_gizmo_pick_axis_math(
	float const cam_pos[3],
	float const cam_fwd[3],
	float const orig[3],
	float const basis[3][3],
	float axis_len,
	float sin_tol);
float openforge_gizmo_snap_angle_rad(float rad, float step_deg);
int openforge_gizmo_compute_align_snap(
	float pos[3],
	float const (*neighbors)[3],
	int count,
	float guide_tol,
	float snap_tol,
	int out_hit[3],
	float out_ref[3][3]);
int openforge_gizmo_run_self_test(void);

void openforge_gizmo_draw_array_preview(
	float ox, float oy, float oz,
	float oyaw, float opitch, float oroll);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_GIZMO_H */
