/*
OCEM_CODECS.C

Platform-layer (-std=gnu11) codec & 64-bit I/O bridge for OCEM v1/v2 containers:
- BLAKE2b hashing using vendored Monocypher (port/third_party/monocypher)
- Opus decoding using vendored libopus (port/third_party/opus)
- BC1-BC7 texture decoding using vendored bcdec (port/third_party/bcdec)
- 64-bit file I/O (Windows _fseeki64 / POSIX fseeko)
- config.toml accessors for ocem.* settings
*/

#include "ocem_profile.h"
#include "port_config.h"
#include "../game/ocem_codecs.h"

#include "../../third_party/monocypher/monocypher.h"
#include "../../third_party/opus/include/opus.h"

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#include "../../third_party/bcdec/bcdec.h"

#include "../../third_party/zlib/zlib_prefixed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OCEM_STANDALONE_TEST
extern void platform_translate_path(const char *xbox_path, char *host_path, unsigned long host_path_size);
extern void platform_log(const char *format, ...);
#endif

/* ---------- CRT allocation helpers */

void *ocem_alloc(size_t size)
{
	return malloc(size ? size : 1U);
}

void ocem_free(void *ptr)
{
	free(ptr);
}

void ocem_log_line(const char *msg)
{
	if (!msg)
		return;
#ifndef OCEM_STANDALONE_TEST
	platform_log("%s", msg);
#endif
	fprintf(stdout, "%s\n", msg);
	fflush(stdout);
}

/* ---------- BLAKE2b */

void ocem_blake2b_256(const void *data, size_t size, uint8_t out_hash[32])
{
	if (!out_hash)
		return;
	if (!data && size > 0)
	{
		memset(out_hash, 0, 32);
		return;
	}
	crypto_blake2b(out_hash, 32, (const uint8_t *)(data ? data : ""), size);
}

uint64_t ocem_blake2b_64(const void *data, size_t size)
{
	uint8_t digest[32];
	uint64_t v = 0;
	int i;

	ocem_blake2b_256(data, size, digest);
	for (i = 0; i < 8; i++)
		v |= ((uint64_t)digest[i]) << (i * 8);
	return v;
}

struct ocem_blake2b_stream
{
	crypto_blake2b_ctx ctx;
};

ocem_blake2b_stream *ocem_blake2b_stream_new(void)
{
	ocem_blake2b_stream *st = (ocem_blake2b_stream *)malloc(sizeof(*st));
	if (!st)
		return NULL;
	crypto_blake2b_init(&st->ctx, 32);
	return st;
}

void ocem_blake2b_stream_update(ocem_blake2b_stream *st, const void *data, size_t size)
{
	if (!st || !data || size == 0U)
		return;
	crypto_blake2b_update(&st->ctx, (const uint8_t *)data, size);
}

void ocem_blake2b_stream_final(ocem_blake2b_stream *st, uint8_t out_hash[32])
{
	if (!st)
	{
		if (out_hash)
			memset(out_hash, 0, 32);
		return;
	}
	if (out_hash)
		crypto_blake2b_final(&st->ctx, out_hash);
	free(st);
}

/* ---------- Opus audio stream decode */

int ocem_opus_decode_stream(
	const uint8_t *opus_stream,
	uint32_t stream_bytes,
	int sample_rate,
	int channels,
	int16_t **out_pcm,
	uint32_t *out_frame_count)
{
	int err = 0;
	OpusDecoder *dec;
	uint32_t pos = 0;
	uint32_t total_frames = 0;
	uint32_t cap_frames = 0;
	int16_t *pcm = NULL;
	int16_t packet_pcm[5760 * 2];

	if (out_pcm)
		*out_pcm = NULL;
	if (out_frame_count)
		*out_frame_count = 0;
	if (!opus_stream || stream_bytes < 2 || !out_pcm || !out_frame_count)
		return 0;
	if (channels != 1 && channels != 2)
		return 0;
	if (sample_rate != 8000 && sample_rate != 12000 && sample_rate != 16000 &&
		sample_rate != 24000 && sample_rate != 48000)
		return 0;

	dec = opus_decoder_create((opus_int32)sample_rate, channels, &err);
	if (!dec || err != OPUS_OK)
		return 0;

	while (pos + 2 <= stream_bytes)
	{
		uint16_t pkt_len = (uint16_t)opus_stream[pos] | ((uint16_t)opus_stream[pos + 1] << 8);
		int decoded;

		pos += 2;
		if (pkt_len == 0)
			break;
		if ((uint32_t)pkt_len > stream_bytes - pos)
		{
			opus_decoder_destroy(dec);
			free(pcm);
			return 0;
		}
		decoded = opus_decode(dec, opus_stream + pos, (opus_int32)pkt_len, packet_pcm, 5760, 0);
		pos += pkt_len;
		if (decoded < 0)
		{
			opus_decoder_destroy(dec);
			free(pcm);
			return 0;
		}
		if (decoded > 0)
		{
			const uint32_t max_frames = 0x01000000u; /* ~5.8 min @ 48 kHz (64 MiB max stereo PCM) */

			if ((uint32_t)decoded > max_frames || total_frames > max_frames - (uint32_t)decoded)
			{
				opus_decoder_destroy(dec);
				free(pcm);
				return 0;
			}
			if (total_frames + (uint32_t)decoded > cap_frames)
			{
				uint32_t new_cap = cap_frames ? cap_frames * 2u : 16384u;
				int16_t *grown;

				while (new_cap < total_frames + (uint32_t)decoded)
				{
					if (new_cap >= max_frames / 2u)
					{
						new_cap = max_frames;
						break;
					}
					new_cap *= 2u;
				}
				grown = (int16_t *)realloc(pcm, (size_t)new_cap * (size_t)channels * sizeof(int16_t));
				if (!grown)
				{
					opus_decoder_destroy(dec);
					free(pcm);
					return 0;
				}
				pcm = grown;
				cap_frames = new_cap;
			}
			memcpy(pcm + (size_t)total_frames * (size_t)channels,
				packet_pcm,
				(size_t)decoded * (size_t)channels * sizeof(int16_t));
			total_frames += (uint32_t)decoded;
		}
	}

	opus_decoder_destroy(dec);
	*out_pcm = pcm;
	*out_frame_count = total_frames;
	return total_frames > 0 ? 1 : 0;
}

/* ---------- BC1-BC7 decode */

int ocem_bc_decode_surface(
	int format,
	uint32_t width,
	uint32_t height,
	const uint8_t *src_blocks,
	uint32_t src_bytes,
	uint8_t *out_rgba,
	int swap_red_blue)
{
	uint32_t blocks_x, blocks_y, bx, by, block_size;
	const uint8_t *src = src_blocks;

	if (!width || !height || width > 16384u || height > 16384u || !src_blocks || !out_rgba)
		return 0;
	if (format == _ocem_bc_format_rgba)
	{
		uint64_t total_pixels = (uint64_t)width * (uint64_t)height;
		uint64_t total_bytes = total_pixels * 4ULL;
		uint64_t p;

		if (total_bytes > (uint64_t)src_bytes)
			return 0;
		if (!swap_red_blue)
		{
			memcpy(out_rgba, src_blocks, (size_t)total_bytes);
		}
		else
		{
			for (p = 0; p < total_pixels; p++)
			{
				const uint8_t *sp = src_blocks + (size_t)(p * 4ULL);
				uint8_t *dp = out_rgba + (size_t)(p * 4ULL);
				dp[0] = sp[2];
				dp[1] = sp[1];
				dp[2] = sp[0];
				dp[3] = sp[3];
			}
		}
		return 1;
	}
	blocks_x = (width + 3u) >> 2;
	blocks_y = (height + 3u) >> 2;
	switch (format)
	{
	case _ocem_bc_format_bc1:
	case _ocem_bc_format_bc4:
		block_size = 8;
		break;
	case _ocem_bc_format_bc2:
	case _ocem_bc_format_bc3:
	case _ocem_bc_format_bc5:
	case _ocem_bc_format_bc7:
		block_size = 16;
		break;
	default:
		return 0;
	}
	if ((uint64_t)blocks_x * (uint64_t)blocks_y * (uint64_t)block_size > (uint64_t)src_bytes)
		return 0;

	for (by = 0; by < blocks_y; by++)
	{
		for (bx = 0; bx < blocks_x; bx++)
		{
			uint8_t tile[4 * 4 * 4];
			uint32_t ty, tx;

			memset(tile, 0, sizeof(tile));
			switch (format)
			{
			case _ocem_bc_format_bc1:
				bcdec_bc1(src, tile, 16);
				break;
			case _ocem_bc_format_bc2:
				bcdec_bc2(src, tile, 16);
				break;
			case _ocem_bc_format_bc3:
				bcdec_bc3(src, tile, 16);
				break;
			case _ocem_bc_format_bc4:
			{
				uint8_t rtile[16];
				int k;
				bcdec_bc4(src, rtile, 4);
				for (k = 0; k < 16; k++)
				{
					tile[k * 4 + 0] = rtile[k];
					tile[k * 4 + 1] = rtile[k];
					tile[k * 4 + 2] = rtile[k];
					tile[k * 4 + 3] = 255;
				}
				break;
			}
			case _ocem_bc_format_bc5:
			{
				uint8_t rg[32];
				int k;
				bcdec_bc5(src, rg, 8);
				for (k = 0; k < 16; k++)
				{
					tile[k * 4 + 0] = rg[k * 2 + 0];
					tile[k * 4 + 1] = rg[k * 2 + 1];
					tile[k * 4 + 2] = 255;
					tile[k * 4 + 3] = 255;
				}
				break;
			}
			case _ocem_bc_format_bc7:
				bcdec_bc7(src, tile, 16);
				break;
			}
			src += block_size;

			for (ty = 0; ty < 4; ty++)
			{
				uint32_t py = by * 4u + ty;
				if (py >= height)
					break;
				for (tx = 0; tx < 4; tx++)
				{
					uint32_t px = bx * 4u + tx;
					const uint8_t *sp = &tile[(ty * 4u + tx) * 4u];
					uint8_t *dp;

					if (px >= width)
						break;
					dp = out_rgba + ((size_t)py * (size_t)width + (size_t)px) * 4u;
					if (swap_red_blue)
					{
						dp[0] = sp[2];
						dp[1] = sp[1];
						dp[2] = sp[0];
						dp[3] = sp[3];
					}
					else
					{
						dp[0] = sp[0];
						dp[1] = sp[1];
						dp[2] = sp[2];
						dp[3] = sp[3];
					}
				}
			}
		}
	}
	return 1;
}

/* ---------- 64-bit portable file I/O */

struct ocem_file_handle
{
	FILE *stream;
	uint64_t size;
};

ocem_file_handle *ocem_file_open(const char *path)
{
	FILE *f;
	ocem_file_handle *fh;
#ifdef _WIN32
	__int64 end_pos;
#else
	off_t end_pos;
#endif

	if (!path || !*path)
		return NULL;
#ifndef OCEM_STANDALONE_TEST
	{
		char host_path[1024];
		platform_translate_path(path, host_path, (unsigned long)sizeof(host_path));
		f = fopen(host_path, "rb");
		if (!f)
			f = fopen(path, "rb");
	}
#else
	f = fopen(path, "rb");
#endif
	if (!f)
		return NULL;
#ifdef _WIN32
	if (_fseeki64(f, 0, SEEK_END) != 0 || (end_pos = _ftelli64(f)) < 0)
	{
		fclose(f);
		return NULL;
	}
#else
	if (fseeko(f, 0, SEEK_END) != 0 || (end_pos = ftello(f)) < 0)
	{
		fclose(f);
		return NULL;
	}
#endif
	fh = (ocem_file_handle *)calloc(1, sizeof(*fh));
	if (!fh)
	{
		fclose(f);
		return NULL;
	}
	fh->stream = f;
	fh->size = (uint64_t)end_pos;
	return fh;
}

void ocem_file_close(ocem_file_handle *fh)
{
	if (!fh)
		return;
	if (fh->stream)
		fclose(fh->stream);
	free(fh);
}

uint64_t ocem_file_size64(ocem_file_handle *fh)
{
	return fh ? fh->size : 0ULL;
}

int ocem_file_read64(ocem_file_handle *fh, uint64_t offset, uint32_t size, void *buffer)
{
	if (!fh || !fh->stream || !buffer)
		return 0;
	if (size == 0)
		return 1;
	if (offset > fh->size || (uint64_t)size > fh->size - offset)
		return 0;
#ifdef _WIN32
	if (_fseeki64(fh->stream, (__int64)offset, SEEK_SET) != 0)
		return 0;
#else
	if (fseeko(fh->stream, (off_t)offset, SEEK_SET) != 0)
		return 0;
#endif
	return fread(buffer, 1, (size_t)size, fh->stream) == (size_t)size ? 1 : 0;
}

int ocem_stream_seek64(void *stream, int64_t offset, int whence)
{
	FILE *f = (FILE *)stream;
	if (!f)
		return -1;
#ifdef _WIN32
	return _fseeki64(f, (__int64)offset, whence);
#else
	return fseeko(f, (off_t)offset, whence);
#endif
}

int64_t ocem_stream_tell64(void *stream)
{
	FILE *f = (FILE *)stream;
	if (!f)
		return -1;
#ifdef _WIN32
	return (int64_t)_ftelli64(f);
#else
	return (int64_t)ftello(f);
#endif
}

/* ---------- ocem.* settings */

int ocem_config_enabled(void)
{
	return config_boolean("ocem.enabled") != 0;
}

int ocem_config_lod_bias(void)
{
	long v = config_integer("ocem.lod_bias");
	if (v < 0)
		return OCEM_DEFAULT_LOD_BIAS;
	if (v > 2)
		return 2;
	return (int)v;
}

int ocem_config_max_texture_size(void)
{
	long v = config_integer("ocem.max_texture_size");
	if (v <= 0)
		return OCEM_DEFAULT_MAX_TEXTURE_SIZE;
	if (v < 256)
		return 256;
	if (v > 4096)
		return 4096;
	return (int)v;
}

int ocem_config_bvh_collision(void)
{
	return config_boolean("ocem.bvh_collision") != 0;
}

int ocem_config_gpu_mesh(void)
{
	return config_boolean("ocem.gpu_mesh") != 0;
}

/* ---------- Zlib inflate stream bridge (Invader / SAPP compressed CE caches) */

int ocem_zlib_is_stream(const unsigned char *src, unsigned long src_size)
{
	unsigned int cmf;
	unsigned int flg;

	if (!src || src_size < 2UL)
		return 0;
	cmf = (unsigned int)src[0];
	flg = (unsigned int)src[1];
	if ((cmf & 0x0FU) != 8U || (cmf >> 4) > 7U)
		return 0;
	return (((cmf << 8) | flg) % 31U) == 0U ? 1 : 0;
}

static int ocem_zlib_inflate_internal(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx,
	int window_bits)
{
	enum { ZLIB_CHUNK = 65536 };
	unsigned char *in_buf;
	unsigned char *out_buf;
	z_stream strm;
	int ret;
	int ok = 0;

	if (!read_cb || !write_cb)
		return 0;

	in_buf = (unsigned char *)malloc(ZLIB_CHUNK);
	out_buf = (unsigned char *)malloc(ZLIB_CHUNK);
	if (!in_buf || !out_buf)
	{
		free(in_buf);
		free(out_buf);
		return 0;
	}

	memset(&strm, 0, sizeof(strm));
	ret = window_bits == 0 ? inflateInit(&strm) : inflateInit2(&strm, window_bits);
	if (ret != Z_OK)
	{
		free(in_buf);
		free(out_buf);
		return 0;
	}

	ret = Z_OK;
	while (ret != Z_STREAM_END)
	{
		unsigned long got = 0;
		if (!read_cb(ctx, in_buf, ZLIB_CHUNK, &got))
			goto done;
		if (got == 0)
			break;
		strm.avail_in = (uInt)got;
		strm.next_in = in_buf;

		do
		{
			unsigned long have;
			strm.avail_out = ZLIB_CHUNK;
			strm.next_out = out_buf;
			ret = inflate(&strm, Z_NO_FLUSH);
			if (ret == Z_STREAM_ERROR || ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR)
				goto done;
			have = (unsigned long)(ZLIB_CHUNK - strm.avail_out);
			if (have > 0 && !write_cb(ctx, out_buf, have))
				goto done;
		}
		while (strm.avail_out == 0 && ret != Z_STREAM_END);
	}

	if (ret == Z_STREAM_END)
		ok = 1;

done:
	inflateEnd(&strm);
	free(in_buf);
	free(out_buf);
	return ok;
}

int ocem_zlib_inflate_stream_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx)
{
	return ocem_zlib_inflate_internal(read_cb, write_cb, ctx, 0);
}

int ocem_zlib_inflate_raw_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx)
{
	return ocem_zlib_inflate_internal(read_cb, write_cb, ctx, -15);
}

uint32_t ocem_crc32_update(uint32_t crc, const void *buf, uint32_t len)
{
	if (!buf && len == 0U)
		return (uint32_t)crc32(0L, Z_NULL, 0);
	return (uint32_t)crc32((uLong)crc, (const Bytef *)buf, (uInt)len);
}
