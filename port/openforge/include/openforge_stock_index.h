/*
OPENFORGE_STOCK_INDEX.H

Lazy on-demand stock/custom/MCC map tag catalog index for OpenForge.
Reads only map headers and tag-index metadata from sibling maps/, custom_maps/,
and mcc_maps/ directories (zero bulk geometry/bitmap preloading, zero 500 MB packs).
Also provides lazy single-map donor loading (tag_import_pack_*) on demand.
*/

#ifndef OPENFORGE_STOCK_INDEX_H
#define OPENFORGE_STOCK_INDEX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_STOCK_MAX_ENTRIES 16384
#define OPENFORGE_STOCK_MAX_MAPS 256
#define OFSI_ENTRY_FLAG_HAS_MODEL 1u

enum openforge_map_format
{
	_openforge_fmt_unknown = 0,
	_openforge_fmt_xbox_v5 = 5,
	_openforge_fmt_pc_retail = 7,
	_openforge_fmt_mcc_v13 = 13,
	_openforge_fmt_ce_v609 = 609
};

struct openforge_stock_map_info
{
	char map_name[64];
	char file_path[512];
	uint32_t format_version;
	uint32_t tag_count;
	uint32_t tag_data_offset;
	uint32_t tag_data_size;
	uint32_t file_size;
	int is_compressed;
};

struct openforge_stock_entry
{
	uint32_t group_tag;
	char tag_path[256];
	char source_map[64];
	char source_file[512];
	uint32_t source_format;
	uint32_t datum_index;
	uint32_t tag_offset;
	uint32_t flags;
};

struct tag_import_donor;

int openforge_stock_index_load_cached_only(void);
void openforge_stock_index_scan(int force_rescan);
int openforge_stock_index_ready(void);
int openforge_stock_index_map_count(void);
struct openforge_stock_map_info const *openforge_stock_index_map_get(int index);
int openforge_stock_index_count(void);
struct openforge_stock_entry const *openforge_stock_index_get(int index);
int openforge_stock_index_find(uint32_t group_tag, char const *tag_path);
int openforge_stock_index_find_in_map(uint32_t group_tag, char const *tag_path, char const *source_map_or_null);
int openforge_stock_index_run_self_test(char *err, size_t err_cap);

struct tag_import_donor *tag_import_pack_open(char const *pack, char const *map);
void tag_import_pack_close(struct tag_import_donor *donor);
unsigned char *tag_import_pack_tags(struct tag_import_donor *donor, unsigned long *size);
long tag_import_pack_read(struct tag_import_donor *donor, long offset, long size, void *buffer);
long tag_import_tag_count(struct tag_import_donor *donor);
long tag_import_tag_group(struct tag_import_donor *donor, long absolute);
char const *tag_import_tag_name(struct tag_import_donor *donor, long absolute);
void *tag_import_tag_data(struct tag_import_donor *donor, long absolute, unsigned long bytes);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_STOCK_INDEX_H */
