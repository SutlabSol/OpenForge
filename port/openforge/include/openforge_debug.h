/*
 * OPENFORGE_DEBUG.H
 *
 * Self-generated OpenForge runtime session logging (OpenForge/logs/openforge_debug.log)
 * and rich local crash telemetry (OpenForge/logs/crash_YYYYMMDD_HHMMSS.txt + .dmp).
 */

#ifndef OPENFORGE_DEBUG_H
#define OPENFORGE_DEBUG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void openforge_debug_init(void);
void openforge_debug_shutdown(void);

void openforge_debug_log(char const *category, char const *fmt, ...);
void openforge_debug_set_context(char const *map_name, int forge_mode, int active_modal, int test_mode);
void openforge_debug_set_stage(char const *stage);
void openforge_debug_set_scenario_stats(
	int trig_vols,
	int triggers,
	int encounters,
	int zombie_stations,
	int audio_clips,
	int lightmap_pages,
	int map_mode,
	uint32_t est_hs_nodes);

/* Called directly by win32_crash.c unhandled exception filter (or synthetic self-test).
   Pass EXCEPTION_POINTERS* cast to void* on Windows, or NULL for software self-test.
   If reason_or_null != NULL, writes a diagnostic report and returns path in out_path_opt. */
int openforge_debug_write_crash_report_ex(
	void *exception_pointers_or_null,
	char const *reason_or_null,
	char *out_path_opt,
	size_t out_path_cap);

void openforge_debug_write_crash_report(void *exception_pointers_or_null, char const *reason_or_null);

/* Returns 1 if the previous session exited uncleanly and populates out_path with latest crash report. */
int openforge_debug_last_session_crashed(char *out_path, size_t out_sz);

/* Optional compact debug telemetry HUD pill drawn alongside Mission Debug ([Ctrl+F8]). */
void openforge_debug_draw_hud_pill(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

/* CLI self-test: verifies rolling log and local crash report creation in OpenForge/logs/. */
int openforge_debug_run_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_DEBUG_H */
