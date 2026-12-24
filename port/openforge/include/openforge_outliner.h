/*
 * OPENFORGE_OUTLINER.H
 *
 * [O] Object Outliner & Tags panel (OF_PANEL_LEFT_COMPACT):
 *   - 6 tabs: ALL, PROPS, EVENTS, LIGHTS, INJECTED, GROUPS
 *   - Live [F] substring search, [S] sort (DISTANCE/NAME/SIZE/TYPE)
 *   - Shows STOCK vs INJECTED (<size>) origin badges & .ofpack provenance
 *   - [P] orphan injected-tag pruning via 3-Tier Tag GC
 *   - [ENTER] camera jump + select, [V] open Properties, [L] lock, [DEL] delete
 */

#ifndef OPENFORGE_OUTLINER_H
#define OPENFORGE_OUTLINER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_OUTLINER_MAX_ENTRIES 1024

enum of_outliner_tab
{
	OF_OL_TAB_ALL = 0,
	OF_OL_TAB_PROPS,
	OF_OL_TAB_EVENTS,
	OF_OL_TAB_LIGHTS,
	OF_OL_TAB_INJECTED,
	OF_OL_TAB_GROUPS,
	OF_OL_TAB_COUNT
};

enum of_outliner_sort
{
	OF_OL_SORT_DISTANCE = 0,
	OF_OL_SORT_NAME,
	OF_OL_SORT_SIZE,
	OF_OL_SORT_TYPE,
	OF_OL_SORT_COUNT
};

enum of_outliner_kind
{
	OF_OL_KIND_INSTANCE = 0,
	OF_OL_KIND_EVENT,
	OF_OL_KIND_LIGHT,
	OF_OL_KIND_VARIANT,
	OF_OL_KIND_GROUP
};

struct of_outliner_entry
{
	int kind;
	int32_t target_id;     /* live_idx, event_idx, light_idx, variant_idx, or group_id */
	uint32_t group_tag;
	char badge[8];         /* EVNT, LGHT, AI, VEHI, SCEN, WEAP, TRIG, GRP */
	char name[64];
	char tag_path[256];
	char pack_name[64];
	char detail[48];
	float pos[3];
	float dist;
	uint32_t injected_bytes;
	uint8_t is_injected;
	uint8_t is_missing;
	uint8_t is_locked;
	uint8_t is_warn;
	uint8_t is_stock_default;
	uint8_t group_id;
};

/* Pure C89 helper functions (harness-testable) */
int openforge_outliner_str_icontains(char const *haystack, char const *needle);
void openforge_outliner_format_size(uint32_t bytes, char *out, size_t out_cap);
int openforge_outliner_entry_matches_tab(struct of_outliner_entry const *e, int tab);
int openforge_outliner_filter_and_sort(
	struct of_outliner_entry const *in_entries,
	int in_count,
	int tab,
	char const *search,
	int sort_mode,
	int *out_indices,
	int max_out);
char const *openforge_outliner_sort_name(int sort_mode);

/* Modal lifecycle & UI */
void openforge_outliner_reset(void);
void openforge_outliner_open(void);
int openforge_outliner_is_searching(void);
int openforge_outliner_handle_char(char ch);
void openforge_outliner_input(
	int up, int down, int left, int right,
	int tab_prev, int tab_next,
	int enter, int back,
	int del_key, int v_key, int f_key, int s_key, int p_key, int l_key);
void openforge_outliner_draw(short wx0, short wy0, short wx1, short wy1, long font_index);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_OUTLINER_H */
