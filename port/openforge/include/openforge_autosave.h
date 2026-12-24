/*
 * OPENFORGE_AUTOSAVE.H
 *
 * Rolling configurable .ofproj Autosave (with injected tag manifest metadata)
 * and Halo CE-styled Crash Recovery Modal (OF_PANEL_CENTER_BROWSER).
 */

#ifndef OPENFORGE_AUTOSAVE_H
#define OPENFORGE_AUTOSAVE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_AUTOSAVE_MAX_SLOTS 10

struct of_autosave_snapshot
{
	int valid;
	int slot;
	unsigned long seq;
	long long timestamp_utc;
	int object_count;
	int event_count;
	int injected_tag_count;
	char map_name[128];
	char file_path[560];
	char leaf_name[64];
};

/* Pure C89 helpers (harness-testable) */
void openforge_autosave_sanitize_map_name(char const *in_name, char *out_name, size_t out_cap);
int openforge_autosave_next_slot(int current_slot, int max_slots);
int openforge_autosave_parse_meta_line(char const *line, struct of_autosave_snapshot *out);
void openforge_autosave_format_age(long long snap_utc, long long now_utc, char *out, size_t out_cap);

/* Dirty generation & HUD status */
void openforge_autosave_mark_dirty(void);
uint32_t openforge_autosave_dirty_gen(void);
uint32_t openforge_autosave_saved_gen(void);
void openforge_autosave_hud_label(char *out, size_t out_cap);

/* Runtime tick & recovery modal */
void openforge_autosave_level_reset(void);
int openforge_autosave_tick(float dt);
void openforge_autosave_unlock_clean(void);
int openforge_autosave_check_crash_recovery(void);
void openforge_autosave_modal_input(int up, int down, int enter, int del_key, int back);
void openforge_autosave_modal_draw(short wx0, short wy0, short wx1, short wy1, long font_index);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_AUTOSAVE_H */
