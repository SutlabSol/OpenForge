/*
 * OPENFORGE_REC_ANIM.C
 *
 * Compiles OpenForge Dropship & Vehicle routes directly into Blam! Engine v4
 * recorded_animation event streams matching source/cutscene/recorded_animation_playback.c
 * and tag_schema_scenario.c's recorded_animation_decode() validator.
 */

#include "cseries.h"
#include "openforge_rec_anim.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

#define REC_TICK_HZ 30.0f
#define REC_RAD_PER_UNIT 0.0031415927f

enum
{
	OF_PLAYBACK_END = 1,
	OF_PLAYBACK_CONTROL_FLAGS_SET = 4,
	OF_PLAYBACK_THROTTLE_SET = 6,
	OF_PLAYBACK_VEC_SHORT_ALL = 15 + 7 /* _control_vector_facing|aiming|looking = 22 */
};

struct ra_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t cap;
};

static int ra_push(struct ra_buf *b, void const *bytes, uint32_t n)
{
	if (b->size + n > b->cap)
	{
		uint32_t nc = b->cap ? b->cap * 2u : 1024u;
		uint8_t *nd;
		while (nc < b->size + n) nc *= 2u;
		nd = (uint8_t *)realloc(b->data, nc);
		if (!nd) return 0;
		b->data = nd;
		b->cap = nc;
	}
	memcpy(b->data + b->size, bytes, n);
	b->size += n;
	return 1;
}

static void ra_w16(uint8_t *p, int16_t v)
{
	uint16_t u = (uint16_t)v;
	p[0] = (uint8_t)(u & 0xFFu);
	p[1] = (uint8_t)((u >> 8) & 0xFFu);
}

static void ra_wf32(uint8_t *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	p[0] = (uint8_t)(u & 0xFFu);
	p[1] = (uint8_t)((u >> 8) & 0xFFu);
	p[2] = (uint8_t)((u >> 16) & 0xFFu);
	p[3] = (uint8_t)((u >> 24) & 0xFFu);
}

static int emit_event_header(struct ra_buf *b, uint8_t event_type, uint32_t delta)
{
	uint8_t td;
	uint8_t hdr;
	if (delta == 0) td = 0;
	else if (delta == 1) td = 1;
	else if (delta <= 255u) td = 2;
	else td = 3;

	hdr = (uint8_t)((event_type << 2) | (td & 3u));
	if (!ra_push(b, &hdr, 1)) return 0;
	if (td == 2)
	{
		uint8_t d = (uint8_t)delta;
		return ra_push(b, &d, 1);
	}
	if (td == 3)
	{
		uint8_t d[2];
		ra_w16(d, (int16_t)(delta > 65535u ? 65535u : delta));
		return ra_push(b, d, 2);
	}
	return 1;
}

static short rad_to_ctrl_units(float rad)
{
	long v = (long)lroundf(rad / REC_RAD_PER_UNIT);
	while (v > 1000) v -= 1000;
	while (v < -1000) v += 1000;
	return (short)v;
}

static void dir_from_points(float const a[3], float const b[3], float out_vec[3], float *out_yaw, float *out_pitch)
{
	float dx = b[0] - a[0];
	float dy = b[1] - a[1];
	float dz = b[2] - a[2];
	float d = sqrtf(dx * dx + dy * dy + dz * dz);
	if (d < 1e-4f)
	{
		out_vec[0] = 1.0f; out_vec[1] = 0.0f; out_vec[2] = 0.0f;
		*out_yaw = 0.0f;
		*out_pitch = 0.0f;
		return;
	}
	out_vec[0] = dx / d;
	out_vec[1] = dy / d;
	out_vec[2] = dz / d;
	*out_yaw = atan2f(dy, dx);
	*out_pitch = asinf(fmaxf(-1.0f, fminf(1.0f, out_vec[2])));
}

int32_t openforge_rec_anim_unload_tick(struct openforge_dropship_route const *route)
{
	int w;
	float accum = 0.0f;
	if (!route || route->waypoint_count < 2)
		return 60;
	for (w = 0; w + 1 < route->waypoint_count; w++)
	{
		float dx = route->waypoints[w + 1].pos[0] - route->waypoints[w].pos[0];
		float dy = route->waypoints[w + 1].pos[1] - route->waypoints[w].pos[1];
		float dz = route->waypoints[w + 1].pos[2] - route->waypoints[w].pos[2];
		float dist = sqrtf(dx * dx + dy * dy + dz * dz);
		float spd = route->waypoints[w].speed > 0.5f ? route->waypoints[w].speed : 12.0f;
		accum += dist / spd;
		if (route->waypoints[w + 1].unload_here)
			return (int32_t)(accum * REC_TICK_HZ);
		accum += route->waypoints[w + 1].hover_seconds;
	}
	return (int32_t)((accum * 0.5f) * REC_TICK_HZ);
}

int16_t openforge_rec_anim_compile(
	struct openforge_dropship_route const *route,
	uint8_t **out_stream,
	uint32_t *out_stream_size)
{
	struct ra_buf b = { 0 };
	uint8_t hdr72[72];
	float init_dir[3], init_yaw = 0.0f, init_pitch = 0.0f;
	short cur_yaw_u, cur_pitch_u;
	float prev_throt = 0.0f;
	uint32_t pending_ticks = 0;
	uint32_t total_ticks = 0;
	int w;

	*out_stream = NULL;
	*out_stream_size = 0;
	if (!route || !route->active || route->waypoint_count < 2)
		return 0;

	memset(hdr72, 0, sizeof(hdr72));
	dir_from_points(route->waypoints[0].pos, route->waypoints[1].pos, init_dir, &init_yaw, &init_pitch);
	if (!route->is_flying)
	{
		init_pitch = 0.0f;
		init_dir[0] = cosf(init_yaw);
		init_dir[1] = sinf(init_yaw);
		init_dir[2] = 0.0f;
	}
	cur_yaw_u = rad_to_ctrl_units(init_yaw);
	cur_pitch_u = route->is_flying ? rad_to_ctrl_units(init_pitch) : 0;

	/* 60-byte serialized recorded_unit_control (v0..v3): facing/aiming/looking vectors sit at offsets 16, 28, 40 */
	ra_wf32(hdr72 + 16, init_dir[0]); ra_wf32(hdr72 + 20, init_dir[1]); ra_wf32(hdr72 + 24, init_dir[2]);
	ra_wf32(hdr72 + 28, init_dir[0]); ra_wf32(hdr72 + 32, init_dir[1]); ra_wf32(hdr72 + 36, init_dir[2]);
	ra_wf32(hdr72 + 40, init_dir[0]); ra_wf32(hdr72 + 44, init_dir[1]); ra_wf32(hdr72 + 48, init_dir[2]);

	/* 12-byte animation_playback_controller: facing / aiming / looking (short yaw, short pitch) */
	ra_w16(hdr72 + 60, cur_yaw_u);   ra_w16(hdr72 + 62, cur_pitch_u);
	ra_w16(hdr72 + 64, cur_yaw_u);   ra_w16(hdr72 + 66, cur_pitch_u);
	ra_w16(hdr72 + 68, cur_yaw_u);   ra_w16(hdr72 + 70, cur_pitch_u);

	if (!ra_push(&b, hdr72, sizeof(hdr72)))
		return 0;

	for (w = 0; w + 1 < route->waypoint_count; w++)
	{
		float seg_dir[3], seg_yaw = 0.0f, seg_pitch = 0.0f;
		float dx = route->waypoints[w + 1].pos[0] - route->waypoints[w].pos[0];
		float dy = route->waypoints[w + 1].pos[1] - route->waypoints[w].pos[1];
		float dz = route->waypoints[w + 1].pos[2] - route->waypoints[w].pos[2];
		float dist = sqrtf(dx * dx + dy * dy + dz * dz);
		float spd = route->waypoints[w].speed > 0.5f ? route->waypoints[w].speed : 12.0f;
		uint32_t seg_ticks = (uint32_t)fmaxf(15.0f, (dist / spd) * REC_TICK_HZ);
		short target_yaw_u, target_pitch_u;
		int16_t dyaw, dpitch;
		uint8_t p4[4], p8[8];

		dir_from_points(route->waypoints[w].pos, route->waypoints[w + 1].pos, seg_dir, &seg_yaw, &seg_pitch);
		if (!route->is_flying)
			seg_pitch = 0.0f;
		target_yaw_u = rad_to_ctrl_units(seg_yaw);
		target_pitch_u = route->is_flying ? rad_to_ctrl_units(seg_pitch) : 0;
		dyaw = (int16_t)(target_yaw_u - cur_yaw_u);
		while (dyaw > 1000) dyaw -= 2000;
		while (dyaw < -1000) dyaw += 2000;
		if (!route->is_flying && route->max_turn_rate > 0.1f)
		{
			short max_u = (short)fmaxf(20.0f, (route->max_turn_rate / REC_RAD_PER_UNIT) * ((float)seg_ticks / REC_TICK_HZ));
			if (dyaw > max_u) dyaw = max_u;
			if (dyaw < -max_u) dyaw = -max_u;
		}
		dpitch = route->is_flying ? (int16_t)(target_pitch_u - cur_pitch_u) : (int16_t)(-cur_pitch_u);

		if (dyaw != 0 || dpitch != 0)
		{
			emit_event_header(&b, OF_PLAYBACK_VEC_SHORT_ALL, pending_ticks);
			pending_ticks = 0;
			ra_w16(p4 + 0, dyaw);
			ra_w16(p4 + 2, dpitch);
			ra_push(&b, p4, 4);
			cur_yaw_u += dyaw;
			if (cur_yaw_u > 1000) cur_yaw_u -= 2000;
			else if (cur_yaw_u < -1000) cur_yaw_u += 2000;
			cur_pitch_u += dpitch;
		}

		if (fabsf(prev_throt - 1.0f) > 0.01f)
		{
			emit_event_header(&b, OF_PLAYBACK_THROTTLE_SET, pending_ticks);
			pending_ticks = 0;
			ra_wf32(p8 + 0, 1.0f);
			ra_wf32(p8 + 4, 0.0f);
			ra_push(&b, p8, 8);
			prev_throt = 1.0f;
		}

		pending_ticks += seg_ticks;
		total_ticks += seg_ticks;

		if (route->waypoints[w + 1].hover_seconds > 0.05f)
		{
			uint32_t hov_ticks = (uint32_t)(route->waypoints[w + 1].hover_seconds * REC_TICK_HZ);
			emit_event_header(&b, OF_PLAYBACK_THROTTLE_SET, pending_ticks);
			pending_ticks = 0;
			ra_wf32(p8 + 0, 0.0f);
			ra_wf32(p8 + 4, 0.0f);
			ra_push(&b, p8, 8);
			prev_throt = 0.0f;
			pending_ticks += hov_ticks;
			total_ticks += hov_ticks;
		}
	}

	/* End event terminates recorded animation playback */
	emit_event_header(&b, OF_PLAYBACK_END, pending_ticks);
	if (total_ticks < 1) total_ticks = 1;
	if (total_ticks > 32767) total_ticks = 32767;

	*out_stream = b.data;
	*out_stream_size = b.size;
	return (int16_t)total_ticks;
}
