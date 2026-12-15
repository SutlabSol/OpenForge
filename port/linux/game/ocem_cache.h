/*
OCEM_CACHE.H

OCEM v1/v2 container reader, chunk Zstd decompressor, BLAKE2b verifier,
stock asset deduplication table, Opus/BCn resource decoders, and
Chimera Zstd transparent .map decompressor.
*/

#ifndef __OCEM_CACHE_H
#define __OCEM_CACHE_H

#include "ocem_format.h"
#include "ocem_codecs.h"
#include "ocem_mesh.h"
#include "ocem_bvh.h"
#include "ocem_model.h"
#include "ocem_tag_ext.h"

struct ocem_container
{
	ocem_file_handle *file;
	uint64_t file_size;
	struct ocem_sub_header sub;
	struct ocem_chunk_descriptor *toc;
	struct ocem_stock_dedup_entry *dedup;
	uint32_t dedup_count;
	struct ocem_model_table model_table;
	int model_table_loaded;
	struct ocem_tag_ext_table tag_ext_table;
	int tag_ext_loaded;
};

/* Parse / serialize 144-byte sub-header (stored at offset 0x070 in header) */
void ocem_sub_header_parse(uint8_t const *buf144, struct ocem_sub_header *out_sub);
void ocem_sub_header_serialize(struct ocem_sub_header const *sub, uint8_t *out_buf144);

/* Probe a 2048-byte map header.
   Returns:
     1  = valid OCEM v1/v2 supported on active profile
     0  = not OCEM (check *out_is_chimera_zstd for Chimera Zstd)
    -1  = malformed OCEM
    -2  = OCEM requires a higher profile or exceeds profile ceiling */
int ocem_probe_header(
	uint8_t const *header2048,
	uint64_t file_size,
	struct ocem_sub_header *out_sub,
	int *out_is_chimera_zstd);

/* Open/close an OCEM v1/v2 container file */
int ocem_container_open(char const *path, struct ocem_container *out_container);
void ocem_container_close(struct ocem_container *container);

/* Find & decompress a chunk (verifies BLAKE2b-64 if non-zero). Caller frees *out_buf via free(). */
struct ocem_chunk_descriptor const *ocem_container_find_chunk(
	struct ocem_container const *container,
	uint32_t chunk_type,
	uint32_t sub_id);

int ocem_container_read_chunk(
	struct ocem_container const *container,
	struct ocem_chunk_descriptor const *desc,
	uint8_t **out_buf,
	uint32_t *out_bytes);

/* Stock deduplication table lookup */
int ocem_container_load_stock_dedup(struct ocem_container *container);
int ocem_stock_dedup_lookup(
	struct ocem_container const *container,
	uint32_t tag_index,
	struct ocem_stock_dedup_entry *out_entry);
int ocem_stock_dedup_lookup_sub(
	struct ocem_container const *container,
	uint32_t tag_index,
	uint16_t resource_type,
	uint16_t sub_index,
	struct ocem_stock_dedup_entry *out_entry);

int ocem_container_load_models(struct ocem_container *container);
int ocem_container_load_tag_ext(struct ocem_container *container, int allow_sim);

/* Decode OCEM audio / texture pages (caller frees *out_pcm / *out_rgba / *out_pixels via ocem_free()) */
int ocem_container_decode_audio_page(
	struct ocem_container const *container,
	uint32_t page_id,
	int16_t **out_pcm,
	uint32_t *out_frames,
	int *out_sample_rate,
	int *out_channels);

int ocem_container_decode_texture_page_ex(
	struct ocem_container const *container,
	uint32_t page_id,
	int swap_red_blue,
	uint8_t **out_pixels,
	uint32_t *out_width,
	uint32_t *out_height);

int ocem_container_decode_texture_page(
	struct ocem_container const *container,
	uint32_t page_id,
	uint8_t **out_rgba,
	uint32_t *out_width,
	uint32_t *out_height);

/* Transparently decompress a Chimera Zstd-compressed Halo CE .map into memory.
   Rewrites header version=609, compressed_file_length=0, file_length=total.
   Caller frees *out_map_bytes via free(). Returns 1 on success. */
int ocem_chimera_decompress_file(
	char const *path,
	uint8_t **out_map_bytes,
	uint32_t *out_map_size);

/* Engine lifecycle hooks */
#ifndef OCEM_STANDALONE_TEST
struct structure_bsp;

int ocem_active_open_for_map(char const *path);
void ocem_active_close(void);
int ocem_active_is_open(void);
uint16_t ocem_active_min_profile(void);
int ocem_active_read_tag_meta(void *tag_cache, uint32_t tag_cache_cap, uint32_t *out_tag_bytes);
int ocem_active_load_bsp(long bsp_index, struct structure_bsp *bsp);
void ocem_active_unload_bsp(void);
int ocem_active_lookup_dedup(uint32_t tag_index, struct ocem_stock_dedup_entry *out_entry);
int ocem_active_lookup_dedup_sub(
	uint32_t tag_index,
	uint16_t resource_type,
	uint16_t sub_index,
	struct ocem_stock_dedup_entry *out_entry);
uint32_t ocem_active_dedup_count(void);
int ocem_active_has_texture_page(uint32_t page_id);
int ocem_active_decode_texture_page_bgra(
	uint32_t page_id,
	uint8_t **out_bgra,
	uint32_t *out_width,
	uint32_t *out_height);
int ocem_active_decode_audio_page(
	uint32_t page_id,
	int16_t **out_pcm,
	uint32_t *out_frames,
	int *out_sample_rate,
	int *out_channels);
int ocem_active_read_audio_page_raw(
	uint32_t page_id,
	uint8_t **out_payload,
	uint32_t *out_bytes,
	int *out_sample_rate,
	int *out_channels,
	uint16_t *out_flags);

/* OCEM v2 active container queries */
uint32_t ocem_active_feature_flags(void);
uint32_t ocem_active_bsp_meta_count(void);
int ocem_active_bsp_meta_get(
	uint32_t bsp_index,
	uint8_t const **out_bytes,
	uint32_t *out_size,
	uint32_t *out_magic_address,
	uint32_t *out_virtual_offset);
int ocem_active_bsp_meta_read(
	uint32_t virtual_offset,
	uint32_t size,
	void *dst);
struct ocem_model_table const *ocem_active_model_table(void);
struct ocem_tag_ext_table const *ocem_active_tag_ext_table(void);
#endif

#endif /* __OCEM_CACHE_H */
