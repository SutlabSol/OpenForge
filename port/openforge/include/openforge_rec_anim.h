/*
 * OPENFORGE_REC_ANIM.H
 *
 * Phase 4: Dropship & Ground Vehicle Route -> Native Halo v4 recorded_animation_definition
 * compiler (event stream compatible with source/cutscene/recorded_animation_playback.c
 * and port/linux/game/tag_schema_scenario.c).
 */

#ifndef OPENFORGE_REC_ANIM_H
#define OPENFORGE_REC_ANIM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_DROPSHIP_ROUTES 16
#define OPENFORGE_MAX_ROUTE_WAYPOINTS 24

struct openforge_route_waypoint
{
	float pos[3];
	float speed;          /* world units / sec (default 12.0f) */
	float hover_seconds;  /* dwell duration at waypoint (for unload) */
	int unload_here;      /* emits vehicle_unload in generated HaloScript */
};

struct openforge_dropship_route
{
	int active;
	char name[32];               /* scenario recorded_animations name */
	char vehicle_object_name[32];/* scenario object_names name */
	char vehicle_tag_path[256];  /* donor 'vehi' tag (e.g. vehicles\c_dropship\c_dropship) */
	char vehicle_source_map[256];
	char seat_name[32];          /* seat to load/unload cargo AI (e.g. "passenger" / "CD-passengerL") */
	char cargo_encounter[32];    /* encounter[/squad] to load */
	char cargo_squad[32];
	int is_flying;               /* 1 = flying dropship (pelican/spirit), 0 = guided ground vehicle */
	int delete_at_end;           /* 1 = recording_play_and_delete */
	int unload_mode;             /* 0 = all_at_once, 1 = seat_by_seat, 2 = hover_drop */
	float max_turn_rate;         /* rad/sec for guided ground route yaw clamping (0 = unlimited) */
	int waypoint_count;
	struct openforge_route_waypoint waypoints[OPENFORGE_MAX_ROUTE_WAYPOINTS];
};

/* Compiles a route into a heap-allocated v4 recorded_animation event_stream buffer.
 * Caller frees *out_stream. Returns total tick count (> 0) on success, 0 on failure. */
int16_t openforge_rec_anim_compile(
	struct openforge_dropship_route const *route,
	uint8_t **out_stream,
	uint32_t *out_stream_size);

/* Compute approximate unload time (in ticks after start) for first unload waypoint */
int32_t openforge_rec_anim_unload_tick(struct openforge_dropship_route const *route);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_REC_ANIM_H */
