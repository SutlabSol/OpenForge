/*
OCEM_CODECS.H

C89-safe declarations for the portable OCEM codec & 64-bit I/O bridge:
- Zstandard frame/stream decompression (port/linux/src/ocem_zstd.c)
- BLAKE2b hashing (monocypher)
- Opus audio decoding (opus)
- BC1-BC7 software block decoding (bcdec)
- 64-bit portable file reader & ocem.* config accessors (port/linux/src/ocem_codecs.c)
*/

#ifndef __OCEM_CODECS_H
#define __OCEM_CODECS_H

#include <stddef.h>
#include <stdint.h>

/* ---------- CRT allocation helpers for cross-allocator boundaries */

void *ocem_alloc(size_t size);
void ocem_free(void *ptr);
void ocem_log_line(const char *msg);

/* ---------- Zstandard (ocem_zstd.c) */

int ocem_zstd_is_frame(const unsigned char *src, unsigned long src_size);
unsigned long long ocem_zstd_content_size(const unsigned char *src, unsigned long src_size);
unsigned long ocem_zstd_decompress_buffer(void *dst, unsigned long dst_cap, const void *src, unsigned long src_size);
int ocem_zstd_decompress_stream_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx);

int ocem_zlib_is_stream(const unsigned char *src, unsigned long src_size);
int ocem_zlib_inflate_stream_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx);
int ocem_zlib_inflate_raw_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx);
uint32_t ocem_crc32_update(uint32_t crc, const void *buf, uint32_t len);

/* ---------- BLAKE2b & hashing (ocem_codecs.c / monocypher) */

void ocem_blake2b_256(const void *data, size_t size, uint8_t out_hash[32]);
uint64_t ocem_blake2b_64(const void *data, size_t size);

typedef struct ocem_blake2b_stream ocem_blake2b_stream;
ocem_blake2b_stream *ocem_blake2b_stream_new(void);
void ocem_blake2b_stream_update(ocem_blake2b_stream *st, const void *data, size_t size);
void ocem_blake2b_stream_final(ocem_blake2b_stream *st, uint8_t out_hash[32]);

/* ---------- Opus audio page decode (ocem_codecs.c / opus) */

/* Decodes a length-prefixed Opus stream (u16 packet_len, payload[packet_len]...)
   at sample_rate (e.g. 48000, 24000, 16000, 12000, 8000) and channels (1 or 2).
   Caller frees *out_pcm via ocem_free(). Returns 1 on success, 0 on error. */
int ocem_opus_decode_stream(
	const uint8_t *opus_stream,
	uint32_t stream_bytes,
	int sample_rate,
	int channels,
	int16_t **out_pcm,
	uint32_t *out_frame_count);

/* ---------- BC1-BC7 block decode (ocem_codecs.c / bcdec) */

enum ocem_bc_format
{
	_ocem_bc_format_rgba = 0,
	_ocem_bc_format_bc1 = 1,
	_ocem_bc_format_bc2 = 2,
	_ocem_bc_format_bc3 = 3,
	_ocem_bc_format_bc4 = 4,
	_ocem_bc_format_bc5 = 5,
	_ocem_bc_format_bc7 = 7,
};

/* Decodes BCn blocks (width x height, pixels in BGRA/RGBA) into out_rgba
   (width * height * 4 bytes). Returns 1 on success, 0 on unsupported/bad args. */
int ocem_bc_decode_surface(
	int format,
	uint32_t width,
	uint32_t height,
	const uint8_t *src_blocks,
	uint32_t src_bytes,
	uint8_t *out_rgba,
	int swap_red_blue);

/* ---------- 64-bit portable file reader (ocem_codecs.c) */

typedef struct ocem_file_handle ocem_file_handle;

ocem_file_handle *ocem_file_open(const char *path);
void ocem_file_close(ocem_file_handle *fh);
uint64_t ocem_file_size64(ocem_file_handle *fh);
int ocem_file_read64(ocem_file_handle *fh, uint64_t offset, uint32_t size, void *buffer);
int ocem_stream_seek64(void *stream, int64_t offset, int whence);
int64_t ocem_stream_tell64(void *stream);

/* ---------- ocem.* runtime configuration (ocem_codecs.c / port_config.c) */

int ocem_config_enabled(void);
int ocem_config_lod_bias(void);
int ocem_config_max_texture_size(void);
int ocem_config_bvh_collision(void);
int ocem_config_gpu_mesh(void);

#endif /* __OCEM_CODECS_H */
