/*
 * OPENFORGE_GIZMO.C
 *
 * Extracted 3D Transform Axis Lock state, ray-to-axis picking, rotation snap,
 * alignment guide math, and Array Duplicate wireframe ghost preview renderer.
 */

#include "openforge_gizmo.h"
#include "openforge_tools.h"

#include <math.h>

#include <stdio.h>
#include <stdlib.h>

static int s_gz_axis = 0;  /* 0=FREE, 1=X, 2=Y, 3=Z */
static int s_gz_local = 0; /* 0=WORLD, 1=LOCAL */

int openforge_gizmo_get_axis(void)
{
	return s_gz_axis;
}

void openforge_gizmo_set_axis(int axis)
{
	if (axis < 0 || axis > 3)
		axis = 0;
	s_gz_axis = axis;
}

int openforge_gizmo_get_local(void)
{
	return s_gz_local;
}

void openforge_gizmo_set_local(int local)
{
	s_gz_local = local ? 1 : 0;
}

char const *openforge_gizmo_axis_label(int axis, int local)
{
	if (axis == 1) return local ? "LOCAL X" : "WORLD X";
	if (axis == 2) return local ? "LOCAL Y" : "WORLD Y";
	if (axis == 3) return local ? "LOCAL Z" : "WORLD Z";
	return "FREE";
}

void openforge_gizmo_cycle_axis_key(int axis_1_to_3)
{
	if (axis_1_to_3 < 1 || axis_1_to_3 > 3)
	{
		s_gz_axis = 0;
		return;
	}
	if (s_gz_axis != axis_1_to_3)
	{
		s_gz_axis = axis_1_to_3;
		s_gz_local = 0;
	}
	else if (!s_gz_local)
	{
		s_gz_local = 1;
	}
	else
	{
		s_gz_axis = 0;
		s_gz_local = 0;
	}
}

void openforge_gizmo_step_axis_state(int dir)
{
	/* Encode 7 states: 0=FREE, 1=WX, 2=WY, 3=WZ, 4=LX, 5=LY, 6=LZ */
	int st = 0;
	if (s_gz_axis >= 1 && s_gz_axis <= 3)
		st = s_gz_local ? (3 + s_gz_axis) : s_gz_axis;
	st = (st + (dir < 0 ? 6 : 1)) % 7;
	if (st == 0)
	{
		s_gz_axis = 0;
		s_gz_local = 0;
	}
	else if (st <= 3)
	{
		s_gz_axis = st;
		s_gz_local = 0;
	}
	else
	{
		s_gz_axis = st - 3;
		s_gz_local = 1;
	}
}

int openforge_gizmo_pick_axis_math(
	float const cam_pos[3],
	float const cam_fwd[3],
	float const orig[3],
	float const basis[3][3],
	float axis_len,
	float sin_tol)
{
	float fwd[3], flen, best_sin = sin_tol;
	float r[3], c, odist_fwd, ox, oy, oz, origin_sin;
	int a, best = 0;
	if (!cam_pos || !cam_fwd || !orig || !basis || axis_len <= 0.1f || sin_tol <= 0.0f)
		return 0;
	flen = (float)sqrt((double)(cam_fwd[0] * cam_fwd[0] + cam_fwd[1] * cam_fwd[1] + cam_fwd[2] * cam_fwd[2]));
	if (flen < 1e-5f)
		return 0;
	fwd[0] = cam_fwd[0] / flen;
	fwd[1] = cam_fwd[1] / flen;
	fwd[2] = cam_fwd[2] / flen;

	r[0] = cam_pos[0] - orig[0];
	r[1] = cam_pos[1] - orig[1];
	r[2] = cam_pos[2] - orig[2];
	c = fwd[0] * r[0] + fwd[1] * r[1] + fwd[2] * r[2];
	odist_fwd = -c;
	if (odist_fwd > 0.05f)
	{
		ox = r[0] + fwd[0] * odist_fwd;
		oy = r[1] + fwd[1] * odist_fwd;
		oz = r[2] + fwd[2] * odist_fwd;
		origin_sin = (float)sqrt((double)(ox * ox + oy * oy + oz * oz)) / ((odist_fwd > 1.0f) ? odist_fwd : 1.0f);
		if (origin_sin < sin_tol * 1.25f)
			return 0;
	}

	for (a = 0; a < 3; a++)
	{
		float d2[3], b, e, f, denom, t, s_raw, s, c1[3], c2[3], dx, dy, dz, dist, ang_sin;
		d2[0] = basis[a][0]; d2[1] = basis[a][1]; d2[2] = basis[a][2];
		e = d2[0] * d2[0] + d2[1] * d2[1] + d2[2] * d2[2];
		if (e < 1e-6f) continue;
		b = fwd[0] * d2[0] + fwd[1] * d2[1] + fwd[2] * d2[2];
		f = d2[0] * r[0] + d2[1] * r[1] + d2[2] * r[2];
		denom = e - b * b;
		if (denom > 1e-5f)
		{
			t = (b * f - c * e) / denom;
			if (t < 0.05f) continue;
			s_raw = (b * t + f) / e;
			if (s_raw < 0.25f || s_raw > axis_len + 0.18f) continue;
			s = s_raw;
			if (s < 0.28f) s = 0.28f;
			if (s > axis_len) s = axis_len;
			t = b * s - c;
			if (t < 0.05f) continue;
		}
		else
		{
			s = 0.5f * axis_len;
			t = b * s - c;
			if (t < 0.05f) continue;
		}
		c1[0] = cam_pos[0] + fwd[0] * t;
		c1[1] = cam_pos[1] + fwd[1] * t;
		c1[2] = cam_pos[2] + fwd[2] * t;
		c2[0] = orig[0] + d2[0] * s;
		c2[1] = orig[1] + d2[1] * s;
		c2[2] = orig[2] + d2[2] * s;
		dx = c1[0] - c2[0]; dy = c1[1] - c2[1]; dz = c1[2] - c2[2];
		dist = (float)sqrt((double)(dx * dx + dy * dy + dz * dz));
		ang_sin = dist / ((t > 1.0f) ? t : 1.0f);
		if (ang_sin < best_sin)
		{
			best_sin = ang_sin;
			best = a + 1;
		}
	}
	return best;
}

float openforge_gizmo_snap_angle_rad(float rad, float step_deg)
{
	float pi2 = 6.283185307f, step_rad, out;
	if (step_deg <= 0.001f)
		return rad;
	step_rad = step_deg * (3.1415926535f / 180.0f);
	out = (float)floor((double)(rad / step_rad + 0.5f)) * step_rad;
	while (out >= 3.1415926535f) out -= pi2;
	while (out < -3.1415926535f) out += pi2;
	return out;
}

int openforge_gizmo_compute_align_snap(
	float pos[3],
	float const (*neighbors)[3],
	int count,
	float guide_tol,
	float snap_tol,
	int out_hit[3],
	float out_ref[3][3])
{
	int ax, i, total = 0;
	if (!pos || !neighbors || count <= 0)
	{
		if (out_hit) { out_hit[0] = 0; out_hit[1] = 0; out_hit[2] = 0; }
		return 0;
	}
	for (ax = 0; ax < 3; ax++)
	{
		float best_d = guide_tol;
		int best_i = -1;
		if (out_hit) out_hit[ax] = 0;
		for (i = 0; i < count; i++)
		{
			float d = (float)fabs((double)(pos[ax] - neighbors[i][ax]));
			if (d <= best_d)
			{
				best_d = d;
				best_i = i;
			}
		}
		if (best_i >= 0)
		{
			if (best_d <= snap_tol)
				pos[ax] = neighbors[best_i][ax];
			if (out_hit) out_hit[ax] = 1;
			if (out_ref)
			{
				out_ref[ax][0] = neighbors[best_i][0];
				out_ref[ax][1] = neighbors[best_i][1];
				out_ref[ax][2] = neighbors[best_i][2];
			}
			total++;
		}
	}
	return total;
}

int openforge_gizmo_run_self_test(void)
{
	float cam_pos[3] = { 0.0f, -8.0f, 1.0f };
	float orig[3] = { 0.0f, 0.0f, 1.0f };
	float w_basis[3][3] = { {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f} };
	float fwd_x[3] = { 1.0f, 8.0f, 0.0f };
	float fwd_z[3] = { 0.0f, 8.0f, 1.0f };
	float fwd_miss[3] = { 5.0f, 8.0f, 5.0f };
	float l_basis[3][3] = { {0.70710678f, 0.70710678f, 0.0f}, {-0.70710678f, 0.70710678f, 0.0f}, {0.0f, 0.0f, 1.0f} };
	float fwd_lx[3] = { 0.70710678f, 8.70710678f, 0.0f };
	float s1, s2, s3;
	float neigh[2][3] = { { 10.0f, 4.0f, 2.0f }, { 2.0f, 10.04f, 6.0f } };
	float p_snap[3] = { 2.05f, 10.0f, 9.0f };
	float p_guide[3] = { 2.12f, 8.0f, 9.0f };
	int hit[3] = { 0, 0, 0 };
	float ref_pts[3][3];
	int hcnt;
	float fwd_orig[3] = { 0.0f, 8.0f, 0.0f };
	float cpos_near[3] = { 0.0f, -2.0f, 1.0f };
	float cpos_mid[3] = { 0.0f, -4.0f, 1.0f };

	if (openforge_gizmo_pick_axis_math(cam_pos, fwd_x, orig, w_basis, 1.6f, 0.045f) != 1 ||
		openforge_gizmo_pick_axis_math(cam_pos, fwd_z, orig, w_basis, 1.6f, 0.045f) != 3 ||
		openforge_gizmo_pick_axis_math(cam_pos, fwd_miss, orig, w_basis, 1.6f, 0.045f) != 0 ||
		openforge_gizmo_pick_axis_math(cam_pos, fwd_lx, orig, l_basis, 1.6f, 0.045f) != 1 ||
		openforge_gizmo_pick_axis_math(cpos_near, fwd_orig, orig, w_basis, 1.6f, 0.045f) != 0 ||
		openforge_gizmo_pick_axis_math(cpos_mid, fwd_orig, orig, w_basis, 1.6f, 0.045f) != 0 ||
		openforge_gizmo_pick_axis_math(cam_pos, fwd_orig, orig, w_basis, 1.6f, 0.045f) != 0)
	{
		fprintf(stderr, "OPENFORGE GIZMO MATH TEST FAIL: ray-to-axis pick mismatch\n");
		return 0;
	}

	s1 = openforge_gizmo_snap_angle_rad(0.75f, 45.0f);
	s2 = openforge_gizmo_snap_angle_rad(-1.55f, 90.0f);
	s3 = openforge_gizmo_snap_angle_rad(6.30f, 15.0f);
	if ((float)fabs((double)(s1 - 0.785398f)) > 0.002f ||
		(float)fabs((double)(s2 + 1.570796f)) > 0.002f ||
		(float)fabs((double)s3) > 0.002f)
	{
		fprintf(stderr, "OPENFORGE GIZMO MATH TEST FAIL: rot snap mismatch (%.4f, %.4f, %.4f)\n", s1, s2, s3);
		return 0;
	}

	hcnt = openforge_gizmo_compute_align_snap(p_snap, neigh, 2, 0.15f, 0.08f, hit, ref_pts);
	if (hcnt != 2 || !hit[0] || !hit[1] || hit[2] ||
		(float)fabs((double)(p_snap[0] - 2.0f)) > 1e-4f ||
		(float)fabs((double)(p_snap[1] - 10.04f)) > 1e-4f)
	{
		fprintf(stderr, "OPENFORGE GIZMO MATH TEST FAIL: align snap mismatch (cnt=%d x=%.3f y=%.3f)\n",
			hcnt, p_snap[0], p_snap[1]);
		return 0;
	}
	hcnt = openforge_gizmo_compute_align_snap(p_guide, neigh, 2, 0.15f, 0.08f, hit, ref_pts);
	if (hcnt != 1 || !hit[0] || (float)fabs((double)(p_guide[0] - 2.12f)) > 1e-4f)
	{
		fprintf(stderr, "OPENFORGE GIZMO MATH TEST FAIL: guide-only tolerance mismatch\n");
		return 0;
	}

	printf("OPENFORGE GIZMO MATH TEST PASS: ray_pick(WLD+LOC)=4/4 rot_snap(15/45/90)=3/3 align_snap(0.08/0.15)=OK\n");
	return 1;
}

#ifndef OPENFORGE_GIZMO_HARNESS

extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);

static void gz_draw_wire_box(float const center[3], float half, float yaw, int color_id, float thick)
{
	float c = (float)cos((double)yaw);
	float s = (float)sin((double)yaw);
	float lx[4], ly[4];
	float p[8][3];
	int i;
	static int const edges[12][2] = {
		{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
	};
	lx[0] = -half; ly[0] = -half;
	lx[1] =  half; ly[1] = -half;
	lx[2] =  half; ly[2] =  half;
	lx[3] = -half; ly[3] =  half;
	for (i = 0; i < 4; i++)
	{
		float wx = lx[i] * c - ly[i] * s;
		float wy = lx[i] * s + ly[i] * c;
		p[i][0] = center[0] + wx;
		p[i][1] = center[1] + wy;
		p[i][2] = center[2] - half * 0.5f;
		p[i + 4][0] = center[0] + wx;
		p[i + 4][1] = center[1] + wy;
		p[i + 4][2] = center[2] + half;
	}
	for (i = 0; i < 12; i++)
		openforge_draw_world_line(p[edges[i][0]], p[edges[i][1]], color_id, thick);
}

void openforge_gizmo_draw_array_preview(
	float ox, float oy, float oz,
	float oyaw, float opitch, float oroll)
{
	struct openforge_tools_state const *ts = openforge_tools_get();
	struct openforge_array_transform xforms[32];
	int n, i;

	if (!ts || ts->array_mode == OF_ARRAY_OFF)
		return;
	n = openforge_tools_compute_array_transforms(
		ts->array_mode, ts->array_count, ts->array_spacing, ts->array_face_outward,
		ox, oy, oz, oyaw, opitch, oroll, xforms, 32);
	if (n <= 0)
		return;

	/* Draw ring guide for radial arrays */
	if (ts->array_mode == OF_ARRAY_RADIAL_RING)
	{
		int segs = 32;
		float rad = ts->array_spacing;
		for (i = 0; i < segs; i++)
		{
			float a0 = 6.283185307f * (float)i / (float)segs;
			float a1 = 6.283185307f * (float)(i + 1) / (float)segs;
			float p0[3], p1[3];
			p0[0] = ox + (float)cos((double)a0) * rad;
			p0[1] = oy + (float)sin((double)a0) * rad;
			p0[2] = oz;
			p1[0] = ox + (float)cos((double)a1) * rad;
			p1[1] = oy + (float)sin((double)a1) * rad;
			p1[2] = oz;
			openforge_draw_world_line(p0, p1, 6, 1.25f);
		}
	}
	else if (ts->array_mode == OF_ARRAY_LINEAR)
	{
		float p0[3], p1[3];
		p0[0] = ox; p0[1] = oy; p0[2] = oz;
		p1[0] = xforms[n - 1].x; p1[1] = xforms[n - 1].y; p1[2] = xforms[n - 1].z;
		openforge_draw_world_line(p0, p1, 6, 1.25f);
	}

	/* Cyan wireframe ghost preview boxes + orientation arrow ticks */
	for (i = 0; i < n; i++)
	{
		float pt[3], fwd_tip[3];
		pt[0] = xforms[i].x;
		pt[1] = xforms[i].y;
		pt[2] = xforms[i].z;
		gz_draw_wire_box(pt, 0.45f, xforms[i].yaw, 6, 1.5f);
		openforge_draw_world_diamond(pt, 0.16f, 6);
		fwd_tip[0] = pt[0] + (float)cos((double)xforms[i].yaw) * 0.7f;
		fwd_tip[1] = pt[1] + (float)sin((double)xforms[i].yaw) * 0.7f;
		fwd_tip[2] = pt[2];
		openforge_draw_world_line(pt, fwd_tip, 0, 1.4f);
	}
}

#endif /* !OPENFORGE_GIZMO_HARNESS */
