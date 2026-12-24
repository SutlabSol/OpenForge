/*
OPENFORGE_XBOX_TO_CE.H

Self-contained Xbox v5 (build 2276) -> Halo Custom Edition v609 transcoder
and strict vanilla OpenCE validator (cache_file_identify, custom_edition_cache_load,
custom_edition_cache_convert, tag_validate_custom_edition_tags, tag_validate_structure_bsp).
Zero external bitmaps.map/sounds.map/loc.map or FLG1 trailer dependencies.
*/

#ifndef OPENFORGE_XBOX_TO_CE_H
#define OPENFORGE_XBOX_TO_CE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct mcc_cache_report;

/* Shared Xbox geometry/texture unpackers implemented in openforge_cache_builder.c */
void openforge_uncompress_xbox_model_vertex(
	uint8_t const *src32,
	uint8_t *dst68,
	int32_t node_limit);

uint8_t *openforge_unpack_xbox_bitmap_to_ce(
	uint8_t const *xbox_pixels,
	uint32_t xbox_pixel_bytes,
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	uint16_t flags,
	int16_t mipmap_count,
	uint32_t *out_ce_size);

/* Transcodes an entire Xbox v5 map (compressed or decompressed) into a fresh,
   self-contained Custom Edition v609 map buffer allocated on the heap (*out_ce_buf).
   Returns 1 on success, 0 on failure (writing human diagnostic into err_buf). */
int openforge_transcode_xbox_v5_to_ce_v609(
	uint8_t const *xbox_raw,
	uint32_t xbox_raw_size,
	uint8_t **out_ce_buf,
	uint32_t *out_ce_size,
	char *err_buf,
	size_t err_buf_sz);

/* Validates an in-memory or on-disk Custom Edition v609 map using vanilla OpenCE's
   full pipeline (cache_file_identify, cache_file_resource_maps_needed == 0,
   custom_edition_cache_load, custom_edition_cache_convert, and when 0x40440000
   is mapped or map-free, tag_validate_custom_edition_tags + tag_validate_structure_bsp).
   Returns 1 on pass, 0 on fail. */
int openforge_validate_ce_map_buffer_ex(
	uint8_t const *ce_buf,
	uint32_t ce_size,
	char const *label,
	char const *source_dir,
	int require_self_contained,
	char *err_buf,
	size_t err_buf_sz);

int openforge_validate_ce_map_buffer(
	uint8_t const *ce_buf,
	uint32_t ce_size,
	char const *label,
	char *err_buf,
	size_t err_buf_sz);

int openforge_validate_ce_map_file_ex(
	char const *map_path,
	char const *source_dir,
	int require_self_contained,
	char *err_buf,
	size_t err_buf_sz);

int openforge_validate_ce_map_file(
	char const *map_path,
	char *err_buf,
	size_t err_buf_sz);

/* Validates an in-memory MCC v13 map buffer using vanilla OpenCE's mcc_cache_inspect()
   and enforces zero FLG1 trailer / zero external tag flags. Returns 1 on pass, 0 on fail. */
int openforge_validate_mcc_map_buffer(
	uint8_t const *mcc_buf,
	uint32_t mcc_size,
	char const *label,
	struct mcc_cache_report *out_report,
	char *err_buf,
	size_t err_buf_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_XBOX_TO_CE_H */
