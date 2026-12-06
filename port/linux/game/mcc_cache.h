#ifndef MCC_CACHE_H
#define MCC_CACHE_H

struct cache_file_tag_header;
struct scenario_structure_bsp_reference;
struct bitmap_data;

/* Path ownership is decided before stripping a filename. MCC never searches
 * maps/, custom_maps/ or the optional Custom Edition installation. */
boolean mcc_level_name(char const *name);
void mcc_cache_validation_clear(void);
boolean mcc_cache_available(char const *name);
boolean mcc_cache_present(char const *name, unsigned long checksum,
    char *message, long message_size);
boolean mcc_cache_require(char const *name, unsigned long checksum);
boolean mcc_cache_precache_ready(char const *name);
void mcc_cache_precache_clear(void);
unsigned long mcc_cache_checksum(char const *name);
struct cache_file_tag_header *mcc_cache_tags_load(char const *name, void *header);
boolean mcc_cache_tags_loaded(void);
short mcc_cache_scenario_type(void);
void mcc_cache_tags_unload(void);
boolean mcc_cache_contains(void const *address, long bytes);
boolean mcc_cache_read(long tag, long offset, long bytes, void *out);
boolean mcc_cache_bsp_load(struct scenario_structure_bsp_reference const *reference,
    void **header, void **structure);
void mcc_cache_bsp_unload(void);
short mcc_cache_part_palette(void const *buffer, byte const **nodes);
boolean mcc_cache_bitmap_valid(struct bitmap_data *bitmap);
void const *mcc_cache_bitmap_pixels(struct bitmap_data const *bitmap, unsigned long *bytes, int *coverage);

#ifdef OPENFORGE_BUILD
#include <stdio.h>
struct mcc_runtime;
struct mcc_runtime *mcc_forge_browser_open(FILE *fp, char const *map_path);
struct mcc_runtime *mcc_forge_browser_open_index_only(FILE *fp, char const *map_path);
void mcc_forge_browser_close(struct mcc_runtime *rt);
unsigned long mcc_forge_browser_tag_count(struct mcc_runtime const *rt);
unsigned long mcc_forge_browser_tag_group(struct mcc_runtime const *rt, unsigned long index);
char const *mcc_forge_browser_tag_name(struct mcc_runtime const *rt, unsigned long index);
unsigned long mcc_forge_browser_tag_handle(struct mcc_runtime const *rt, unsigned long index);
void *mcc_forge_browser_tag_data(struct mcc_runtime const *rt, unsigned long index, unsigned long min_bytes);
void *mcc_forge_browser_ptr(struct mcc_runtime const *rt, unsigned long address, unsigned long bytes);
unsigned long mcc_forge_browser_tag_base(struct mcc_runtime const *rt);
unsigned long mcc_forge_browser_tag_data_size(struct mcc_runtime const *rt);
unsigned char const *mcc_forge_browser_raw_tags(struct mcc_runtime const *rt);
unsigned long mcc_forge_browser_model_file_offset(struct mcc_runtime const *rt);
unsigned long mcc_forge_browser_model_vertex_bytes(struct mcc_runtime const *rt);
unsigned long mcc_forge_browser_model_bytes(struct mcc_runtime const *rt);
int mcc_forge_browser_read_media(struct mcc_runtime *rt, int is_sound, char const *tag_name, unsigned long item_index, int is_external, unsigned long offset, unsigned long bytes, void *out);
int mcc_forge_browser_read_sound_media(struct mcc_runtime *rt, char const *tag_name, unsigned long pitch_range_index, unsigned long perm_index, int is_external, unsigned long offset, unsigned long bytes, void *out);
void const *mcc_forge_browser_bitmap_pixels(struct mcc_runtime *rt, struct bitmap_data const *bitmap, unsigned long *bytes, int *coverage);
int mcc_forge_browser_read_raw(struct mcc_runtime *rt, unsigned long offset, unsigned long bytes, void *out);
#endif

#endif
