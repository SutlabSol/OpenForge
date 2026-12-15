/*
OCEM_CACHE.C

OCEM v1/v2 container reader, seekable Zstd chunk loader, BLAKE2b integrity check,
Opus audio page decoder, BC1-BC7 texture page decoder, Chimera Zstd .map
transparent decompressor, and active-map lifecycle hooks (strict C89).
*/

#include "../include/ocem_profile.h"
#include "ocem_cache.h"

#ifndef OCEM_STANDALONE_TEST
#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "structures/structure_bsp_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "ocem_mesh.h"
#include "ocem_render.h"
#include "ocem_pbr.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

#define CACHE_HDR_HEAD_SIG         0x68656164UL /* 'head' */
#define CACHE_HDR_FOOT_SIG         0x666F6F74UL /* 'foot' */
#define CACHE_HDR_VERSION_OFF      0x004U
#define CACHE_HDR_FILE_LEN_OFF     0x008U
#define CACHE_HDR_COMP_LEN_OFF     0x00CU
#define CACHE_HDR_TAG_OFF_OFF      0x010U
#define CACHE_HDR_TAG_SIZE_OFF     0x014U
#define CACHE_HDR_FOOT_OFF         0x7FCU

void ocem_sub_header_parse(uint8_t const *buf144, struct ocem_sub_header *out_sub)
{
	out_sub->magic = ocem_le32(buf144 + 0);
	out_sub->format_version = ocem_le16(buf144 + 4);
	out_sub->min_profile = ocem_le16(buf144 + 6);
	out_sub->feature_flags = ocem_le32(buf144 + 8);
	out_sub->toc_entry_count = ocem_le32(buf144 + 12);
	out_sub->toc_offset = ocem_le64(buf144 + 16);
	out_sub->toc_bytes = ocem_le64(buf144 + 24);
	out_sub->total_file_bytes = ocem_le64(buf144 + 32);
	out_sub->tag_cache_bytes = ocem_le32(buf144 + 40);
	out_sub->bsp_count = ocem_le32(buf144 + 44);
	out_sub->max_bsp_tris = ocem_le32(buf144 + 48);
	out_sub->max_bvh_tris = ocem_le32(buf144 + 52);
	memcpy(out_sub->content_blake2b, buf144 + 56, 32);
	out_sub->header_crc32 = ocem_le32(buf144 + 88);
}

void ocem_sub_header_serialize(struct ocem_sub_header const *sub, uint8_t *out_buf144)
{
	memset(out_buf144, 0, OCEM_SUBHEADER_BYTES);
	ocem_w32(out_buf144 + 0, sub->magic);
	ocem_w16(out_buf144 + 4, sub->format_version);
	ocem_w16(out_buf144 + 6, sub->min_profile);
	ocem_w32(out_buf144 + 8, sub->feature_flags);
	ocem_w32(out_buf144 + 12, sub->toc_entry_count);
	ocem_w64(out_buf144 + 16, sub->toc_offset);
	ocem_w64(out_buf144 + 24, sub->toc_bytes);
	ocem_w64(out_buf144 + 32, sub->total_file_bytes);
	ocem_w32(out_buf144 + 40, sub->tag_cache_bytes);
	ocem_w32(out_buf144 + 44, sub->bsp_count);
	ocem_w32(out_buf144 + 48, sub->max_bsp_tris);
	ocem_w32(out_buf144 + 52, sub->max_bvh_tris);
	memcpy(out_buf144 + 56, sub->content_blake2b, 32);
	ocem_w32(out_buf144 + 88, sub->header_crc32);
}

int ocem_probe_header(
	uint8_t const *header2048,
	uint64_t file_size,
	struct ocem_sub_header *out_sub,
	int *out_is_chimera_zstd)
{
	uint32_t head_sig;
	uint32_t foot_sig;
	uint32_t ver;
	uint32_t comp_len;
	uint32_t file_len;
	uint32_t tag_off;
	uint32_t tag_sz;
	uint32_t max_tag_cache;
	uint64_t max_file_bytes;
	uint32_t max_bsp_tris;
	uint32_t max_bvh_tris;
	struct ocem_sub_header sub;

	if (out_is_chimera_zstd)
		*out_is_chimera_zstd = 0;
	if (!header2048 || file_size < 0x800ULL)
		return 0;

	head_sig = ocem_le32(header2048 + 0);
	foot_sig = ocem_le32(header2048 + CACHE_HDR_FOOT_OFF);
	if (head_sig != CACHE_HDR_HEAD_SIG || foot_sig != CACHE_HDR_FOOT_SIG)
		return 0;

	ver = ocem_le32(header2048 + CACHE_HDR_VERSION_OFF);
	comp_len = ocem_le32(header2048 + CACHE_HDR_COMP_LEN_OFF);

	if (ver == (uint32_t)CHIMERA_ZSTD_CACHE_VERSION || (ver == 609U && comp_len != 0))
	{
		if (out_is_chimera_zstd)
			*out_is_chimera_zstd = 1;
		return 0;
	}

	if (ver != (uint32_t)OCEM_CACHE_VERSION)
		return 0;

	if (comp_len != 0U)
		return -1;

	ocem_sub_header_parse(header2048 + OCEM_SUBHEADER_OFFSET, &sub);
	if (sub.magic != OCEM_MAGIC || sub.format_version == 0U || sub.format_version > OCEM_FORMAT_VERSION_MAX)
		return -1;
	if (sub.min_profile > OCEM_FILE_PROFILE_PC_UNLIMITED)
		return -2;

	if (sub.toc_entry_count == 0 || sub.toc_entry_count > 65536U)
		return -1;
	if ((uint64_t)sub.toc_entry_count * OCEM_TOC_ENTRY_BYTES != sub.toc_bytes)
		return -1;
	if (sub.toc_offset < 0x800ULL || sub.toc_offset > file_size || sub.toc_bytes > file_size - sub.toc_offset)
		return -1;
	if (sub.total_file_bytes != 0ULL && sub.total_file_bytes != file_size)
		return -1;
	if (sub.header_crc32 != 0U)
	{
		uint32_t computed_crc = ocem_crc32_update(ocem_crc32_update(0U, NULL, 0U),
			header2048 + OCEM_SUBHEADER_OFFSET, 0x58U);
		if (computed_crc != sub.header_crc32)
			return -1;
	}

	if (sub.min_profile > (uint16_t)OCEM_BUILD_PROFILE)
		return -2;
	if ((sub.feature_flags & OCEM_FLAG_TAG_EXT_SIM) != 0UL && !OCEM_ALLOW_TAG_EXT_SIM)
		return -2;

	if (sub.min_profile == OCEM_FILE_PROFILE_UNIVERSAL)
	{
		max_tag_cache = OCEM_UNIVERSAL_TAG_CACHE_BYTES;
		max_file_bytes = OCEM_UNIVERSAL_FILE_MAX_BYTES;
		max_bsp_tris = OCEM_UNIVERSAL_MAX_BSP_TRIANGLES;
		max_bvh_tris = OCEM_UNIVERSAL_MAX_BVH_TRIANGLES;
	}
	else
	{
		max_tag_cache = OCEM_TAG_CACHE_BYTES;
		max_file_bytes = OCEM_CACHE_FILE_MAX_BYTES;
		max_bsp_tris = OCEM_MAX_BSP_TRIANGLES;
		max_bvh_tris = OCEM_MAX_BVH_TRIANGLES;
	}

	if (file_size > max_file_bytes ||
		sub.tag_cache_bytes > max_tag_cache ||
		sub.max_bsp_tris > max_bsp_tris ||
		sub.max_bvh_tris > max_bvh_tris)
	{
		return -2;
	}

	file_len = ocem_le32(header2048 + CACHE_HDR_FILE_LEN_OFF);
	tag_off = ocem_le32(header2048 + CACHE_HDR_TAG_OFF_OFF);
	tag_sz = ocem_le32(header2048 + CACHE_HDR_TAG_SIZE_OFF);
	if (file_len != 0U || tag_off != 0U || tag_sz != 0U)
	{
		if (tag_off < 0x800U || tag_sz < 0x28U || tag_sz > max_tag_cache)
			return -1;
		if ((sub.feature_flags & OCEM_FLAG_ZSTD_CHUNKS) == 0UL && (uint64_t)file_len > file_size)
			return -1;
		if (file_len != 0U && (tag_off > file_len || tag_sz > file_len - tag_off))
			return -1;
	}

	if (out_sub)
		*out_sub = sub;
	return 1;
}

int ocem_container_open(char const *path, struct ocem_container *out_container)
{
	uint8_t header[0x800];
	ocem_file_handle *fh;
	uint64_t fsz;
	int probe;
	uint8_t *toc_raw = NULL;
	uint32_t i;

	if (!out_container)
		return 0;
	memset(out_container, 0, sizeof(*out_container));

	fh = ocem_file_open(path);
	if (!fh)
		return 0;
	fsz = ocem_file_size64(fh);
	if (!ocem_file_read64(fh, 0ULL, 0x800U, header))
		goto fail;

	probe = ocem_probe_header(header, fsz, &out_container->sub, NULL);
	if (probe <= 0)
		goto fail;

	if (out_container->sub.toc_bytes > 16U * 1024U * 1024U)
		goto fail;
	toc_raw = (uint8_t *)malloc((size_t)out_container->sub.toc_bytes);
	if (!toc_raw)
		goto fail;
	if (!ocem_file_read64(fh, out_container->sub.toc_offset, (uint32_t)out_container->sub.toc_bytes, toc_raw))
		goto fail;

	out_container->toc = (struct ocem_chunk_descriptor *)calloc(
		(size_t)out_container->sub.toc_entry_count,
		sizeof(*out_container->toc));
	if (!out_container->toc)
		goto fail;

	for (i = 0; i < out_container->sub.toc_entry_count; i++)
	{
		uint8_t const *e = toc_raw + (size_t)i * OCEM_TOC_ENTRY_BYTES;
		struct ocem_chunk_descriptor *d = &out_container->toc[i];

		d->chunk_type = ocem_le32(e + 0);
		d->sub_id = ocem_le32(e + 4);
		d->file_offset = ocem_le64(e + 8);
		d->compressed_bytes = ocem_le64(e + 16);
		d->raw_bytes = ocem_le64(e + 24);
		d->blake2b_64 = ocem_le64(e + 32);
		d->codec = ocem_le16(e + 40);
		d->flags = ocem_le16(e + 42);
		d->reserved = ocem_le32(e + 44);

		if (d->file_offset < 0x800ULL || d->file_offset > fsz || d->compressed_bytes > fsz - d->file_offset)
			goto fail;
		if (d->compressed_bytes > 0x3FFFFFFFULL || d->raw_bytes > 0x3FFFFFFFULL)
			goto fail;
	}

	free(toc_raw);
	out_container->file = fh;
	out_container->file_size = fsz;
	return 1;

fail:
	free(toc_raw);
	free(out_container->toc);
	ocem_file_close(fh);
	memset(out_container, 0, sizeof(*out_container));
	return 0;
}

void ocem_container_close(struct ocem_container *container)
{
	if (!container)
		return;
	if (container->model_table_loaded)
		ocem_model_free(&container->model_table);
	if (container->tag_ext_loaded)
		ocem_tag_ext_free(&container->tag_ext_table);
	free(container->toc);
	free(container->dedup);
	if (container->file)
		ocem_file_close(container->file);
	memset(container, 0, sizeof(*container));
}

struct ocem_chunk_descriptor const *ocem_container_find_chunk(
	struct ocem_container const *container,
	uint32_t chunk_type,
	uint32_t sub_id)
{
	uint32_t i;

	if (!container || !container->toc)
		return NULL;
	for (i = 0; i < container->sub.toc_entry_count; i++)
	{
		if (container->toc[i].chunk_type == chunk_type && container->toc[i].sub_id == sub_id)
			return &container->toc[i];
	}
	return NULL;
}

int ocem_container_read_chunk(
	struct ocem_container const *container,
	struct ocem_chunk_descriptor const *desc,
	uint8_t **out_buf,
	uint32_t *out_bytes)
{
	uint8_t *comp = NULL;
	uint8_t *raw = NULL;
	uint32_t comp_sz;
	uint32_t raw_sz;

	if (out_buf) *out_buf = NULL;
	if (out_bytes) *out_bytes = 0;
	if (!container || !container->file || !desc || !out_buf || !out_bytes)
		return 0;

	comp_sz = (uint32_t)desc->compressed_bytes;
	raw_sz = (uint32_t)desc->raw_bytes;
	if (comp_sz == 0)
		return 0;

	if (desc->codec == _ocem_codec_raw || desc->codec == _ocem_codec_opus)
	{
		raw = (uint8_t *)malloc((size_t)comp_sz);
		if (!raw)
			return 0;
		if (!ocem_file_read64(container->file, desc->file_offset, comp_sz, raw))
		{
			free(raw);
			return 0;
		}
		if (desc->blake2b_64 != 0 && ocem_blake2b_64(raw, comp_sz) != desc->blake2b_64)
		{
			free(raw);
			return 0;
		}
		*out_buf = raw;
		*out_bytes = comp_sz;
		return 1;
	}

	/* Zstd compressed payload */
	if (raw_sz == 0 || raw_sz > 0x3FFFFFFFUL)
		return 0;
	comp = (uint8_t *)malloc((size_t)comp_sz);
	raw = (uint8_t *)malloc((size_t)raw_sz);
	if (!comp || !raw)
	{
		free(comp);
		free(raw);
		return 0;
	}
	if (!ocem_file_read64(container->file, desc->file_offset, comp_sz, comp))
	{
		free(comp);
		free(raw);
		return 0;
	}
	if (ocem_zstd_is_frame(comp, comp_sz))
	{
		unsigned long dec = ocem_zstd_decompress_buffer(raw, raw_sz, comp, comp_sz);
		free(comp);
		comp = NULL;
		if (dec != raw_sz)
		{
			free(raw);
			return 0;
		}
	}
	else
	{
		if (comp_sz != raw_sz)
		{
			free(comp);
			free(raw);
			return 0;
		}
		memcpy(raw, comp, raw_sz);
		free(comp);
		comp = NULL;
	}

	if (desc->blake2b_64 != 0 && ocem_blake2b_64(raw, raw_sz) != desc->blake2b_64)
	{
		free(raw);
		return 0;
	}

	*out_buf = raw;
	*out_bytes = raw_sz;
	return 1;
}

int ocem_container_load_stock_dedup(struct ocem_container *container)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;
	uint32_t count;
	uint32_t i;
	struct ocem_stock_dedup_entry *entries;

	if (!container)
		return 0;
	free(container->dedup);
	container->dedup = NULL;
	container->dedup_count = 0;

	desc = ocem_container_find_chunk(container, OCEM_CHUNK_STOCK_DEDUP, 0);
	if (!desc)
		return 1;
	if (!ocem_container_read_chunk(container, desc, &raw, &raw_bytes))
		return 0;
	if ((raw_bytes % OCEM_DEDUP_ENTRY_BYTES) != 0)
	{
		free(raw);
		return 0;
	}
	count = raw_bytes / OCEM_DEDUP_ENTRY_BYTES;
	if (count == 0)
	{
		free(raw);
		return 1;
	}
	entries = (struct ocem_stock_dedup_entry *)calloc((size_t)count, sizeof(*entries));
	if (!entries)
	{
		free(raw);
		return 0;
	}
	for (i = 0; i < count; i++)
	{
		uint8_t const *p = raw + (size_t)i * OCEM_DEDUP_ENTRY_BYTES;
		entries[i].tag_index = ocem_le32(p + 0);
		entries[i].resource_type = ocem_le16(p + 4);
		entries[i].flags = ocem_le16(p + 6);
		entries[i].stock_offset = ocem_le32(p + 8);
		entries[i].stock_size = ocem_le32(p + 12);
		memcpy(entries[i].blake2b_24, p + 16, 24);
	}
	free(raw);
	container->dedup = entries;
	container->dedup_count = count;
	return 1;
}

int ocem_stock_dedup_lookup(
	struct ocem_container const *container,
	uint32_t tag_index,
	struct ocem_stock_dedup_entry *out_entry)
{
	uint32_t i;

	if (!container || !container->dedup || !out_entry)
		return 0;
	for (i = 0; i < container->dedup_count; i++)
	{
		if (container->dedup[i].tag_index == tag_index)
		{
			*out_entry = container->dedup[i];
			return 1;
		}
	}
	return 0;
}

int ocem_stock_dedup_lookup_sub(
	struct ocem_container const *container,
	uint32_t tag_index,
	uint16_t resource_type,
	uint16_t sub_index,
	struct ocem_stock_dedup_entry *out_entry)
{
	uint32_t i;

	if (!container || !container->dedup || !out_entry)
		return 0;
	for (i = 0; i < container->dedup_count; i++)
	{
		if (container->dedup[i].tag_index == tag_index &&
			container->dedup[i].resource_type == resource_type &&
			container->dedup[i].flags == sub_index)
		{
			*out_entry = container->dedup[i];
			return 1;
		}
	}
	return 0;
}

int ocem_container_load_models(struct ocem_container *container)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;

	if (!container)
		return 0;
	if (container->model_table_loaded)
	{
		ocem_model_free(&container->model_table);
		container->model_table_loaded = 0;
	}
	desc = ocem_container_find_chunk(container, OCEM_CHUNK_MODEL_GEO, 0U);
	if (!desc || !ocem_container_read_chunk(container, desc, &raw, &raw_bytes))
		return 0;

	if (!ocem_model_unpack(raw, raw_bytes, &container->model_table))
	{
		free(raw);
		return 0;
	}
	free(raw);
	container->model_table_loaded = 1;
	return 1;
}

int ocem_container_load_tag_ext(struct ocem_container *container, int allow_sim)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;
	int rc;

	if (!container)
		return 0;
	if (!allow_sim && (container->sub.feature_flags & OCEM_FLAG_TAG_EXT_SIM) != 0UL)
		return -2;
	if (container->tag_ext_loaded)
	{
		ocem_tag_ext_free(&container->tag_ext_table);
		container->tag_ext_loaded = 0;
	}
	desc = ocem_container_find_chunk(container, OCEM_CHUNK_TAG_EXT, 0U);
	if (!desc)
		return 0;
	if (!ocem_container_read_chunk(container, desc, &raw, &raw_bytes))
		return 0;

	rc = ocem_tag_ext_unpack(raw, raw_bytes, allow_sim, &container->tag_ext_table);
	free(raw);
	if (rc <= 0)
		return rc;
	container->tag_ext_loaded = 1;
	return 1;
}

int ocem_container_decode_audio_page(
	struct ocem_container const *container,
	uint32_t page_id,
	int16_t **out_pcm,
	uint32_t *out_frames,
	int *out_sample_rate,
	int *out_channels)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;
	uint32_t magic;
	uint32_t rate;
	uint16_t ch;
	uint16_t flags;
	uint32_t stream_bytes;
	int ok;

	if (out_pcm) *out_pcm = NULL;
	if (out_frames) *out_frames = 0;
	if (out_sample_rate) *out_sample_rate = 0;
	if (out_channels) *out_channels = 0;

	desc = ocem_container_find_chunk(container, OCEM_CHUNK_AUDIO_PAGE, page_id);
	if (!desc || !ocem_container_read_chunk(container, desc, &raw, &raw_bytes))
		return 0;
	if (raw_bytes < 16U)
	{
		free(raw);
		return 0;
	}
	/* Audio page mini-header (16B): 'OAUD', u32 sample_rate, u16 channels, u16 flags, u32 payload_bytes */
	magic = ocem_le32(raw + 0);
	rate = ocem_le32(raw + 4);
	ch = ocem_le16(raw + 8);
	flags = ocem_le16(raw + 10);
	stream_bytes = ocem_le32(raw + 12);
	if (magic != 0x4455414FUL || stream_bytes > raw_bytes - 16U)
	{
		free(raw);
		return 0;
	}
	if ((flags & 1U) != 0U)
	{
		int16_t *pcm;

		if ((ch != 1U && ch != 2U) || stream_bytes == 0U || (stream_bytes % (ch * 2U)) != 0U)
		{
			free(raw);
			return 0;
		}
		pcm = (int16_t *)ocem_alloc((size_t)stream_bytes);
		if (!pcm)
		{
			free(raw);
			return 0;
		}
		memcpy(pcm, raw + 16U, (size_t)stream_bytes);
		free(raw);
		if (out_pcm)
			*out_pcm = pcm;
		else
			ocem_free(pcm);
		if (out_frames) *out_frames = stream_bytes / (ch * 2U);
		if (out_sample_rate) *out_sample_rate = (int)rate;
		if (out_channels) *out_channels = (int)ch;
		return 1;
	}

	ok = ocem_opus_decode_stream(raw + 16U, stream_bytes, (int)rate, (int)ch, out_pcm, out_frames);
	free(raw);
	if (ok)
	{
		if (out_sample_rate) *out_sample_rate = (int)rate;
		if (out_channels) *out_channels = (int)ch;
	}
	return ok;
}

int ocem_container_decode_texture_page_ex(
	struct ocem_container const *container,
	uint32_t page_id,
	int swap_red_blue,
	uint8_t **out_pixels,
	uint32_t *out_width,
	uint32_t *out_height)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;
	uint32_t magic;
	uint32_t width;
	uint32_t height;
	uint16_t bc_fmt;
	uint32_t payload_bytes;
	uint8_t *pixels;

	if (out_pixels) *out_pixels = NULL;
	if (out_width) *out_width = 0;
	if (out_height) *out_height = 0;
	if (!out_pixels)
		return 0;

	desc = ocem_container_find_chunk(container, OCEM_CHUNK_TEXTURE_PAGE, page_id);
	if (!desc || !ocem_container_read_chunk(container, desc, &raw, &raw_bytes))
		return 0;
	if (raw_bytes < 20U)
	{
		free(raw);
		return 0;
	}
	/* Texture page mini-header (20B): 'OTEX', u32 width, u32 height, u16 bc_fmt, u16 flags, u32 payload_bytes */
	magic = ocem_le32(raw + 0);
	width = ocem_le32(raw + 4);
	height = ocem_le32(raw + 8);
	bc_fmt = ocem_le16(raw + 12);
	payload_bytes = ocem_le32(raw + 16);
	if (magic != 0x5845544FUL || width == 0 || height == 0 ||
		width > 8192U || height > 8192U || payload_bytes > raw_bytes - 20U)
	{
		free(raw);
		return 0;
	}

	pixels = (uint8_t *)ocem_alloc((size_t)width * (size_t)height * 4U);
	if (!pixels)
	{
		free(raw);
		return 0;
	}
	if (!ocem_bc_decode_surface((int)bc_fmt, width, height, raw + 20U, payload_bytes, pixels, swap_red_blue))
	{
		ocem_free(pixels);
		free(raw);
		return 0;
	}
	free(raw);
	*out_pixels = pixels;
	if (out_width) *out_width = width;
	if (out_height) *out_height = height;
	return 1;
}

int ocem_container_decode_texture_page(
	struct ocem_container const *container,
	uint32_t page_id,
	uint8_t **out_rgba,
	uint32_t *out_width,
	uint32_t *out_height)
{
	return ocem_container_decode_texture_page_ex(container, page_id, 0, out_rgba, out_width, out_height);
}

/* ---------- Chimera Zstd .map transparent decompressor */

struct chimera_stream_ctx
{
	ocem_file_handle *fh;
	uint64_t read_off;
	uint64_t read_end;
	uint8_t *out_buf;
	uint32_t out_used;
	uint32_t out_cap;
};

static int chimera_read_cb(void *vctx, void *buf, unsigned long cap, unsigned long *out_read)
{
	struct chimera_stream_ctx *ctx = (struct chimera_stream_ctx *)vctx;
	uint64_t rem = ctx->read_end - ctx->read_off;
	uint32_t want = rem < (uint64_t)cap ? (uint32_t)rem : (uint32_t)cap;

	if (want == 0)
	{
		*out_read = 0;
		return 1;
	}
	if (!ocem_file_read64(ctx->fh, ctx->read_off, want, buf))
		return 0;
	ctx->read_off += want;
	*out_read = want;
	return 1;
}

static int chimera_write_cb(void *vctx, const void *buf, unsigned long len)
{
	struct chimera_stream_ctx *ctx = (struct chimera_stream_ctx *)vctx;
	uint32_t max_bytes = (OCEM_CACHE_FILE_MAX_BYTES > 0x40000000ULL)
		? 0x40000000U
		: (uint32_t)OCEM_CACHE_FILE_MAX_BYTES;
	uint32_t needed;

	if (!ctx || (!buf && len > 0UL))
		return 0;
	if (len > (unsigned long)max_bytes || ctx->out_used > max_bytes - (uint32_t)len)
		return 0;
	needed = ctx->out_used + (uint32_t)len;
	if (needed > ctx->out_cap)
	{
		uint32_t new_cap = ctx->out_cap ? ctx->out_cap : (16U * 1024U * 1024U);
		uint8_t *grown;
		while (new_cap < needed)
		{
			if (new_cap >= max_bytes / 2U)
			{
				new_cap = max_bytes;
				break;
			}
			new_cap *= 2U;
		}
		grown = (uint8_t *)realloc(ctx->out_buf, (size_t)new_cap);
		if (!grown)
			return 0;
		ctx->out_buf = grown;
		ctx->out_cap = new_cap;
	}
	if (len > 0UL)
		memcpy(ctx->out_buf + ctx->out_used, buf, (size_t)len);
	ctx->out_used = needed;
	return 1;
}

int ocem_chimera_decompress_file(
	char const *path,
	uint8_t **out_map_bytes,
	uint32_t *out_map_size)
{
	uint8_t header[0x800];
	uint8_t probe4[4];
	ocem_file_handle *fh;
	uint64_t fsz;
	int is_chimera = 0;
	int is_zstd = 0;
	int is_zlib = 0;
	struct chimera_stream_ctx ctx;

	if (out_map_bytes) *out_map_bytes = NULL;
	if (out_map_size) *out_map_size = 0;
	if (!out_map_bytes || !out_map_size)
		return 0;

	fh = ocem_file_open(path);
	if (!fh)
		return 0;
	fsz = ocem_file_size64(fh);
	if (fsz <= 0x804ULL || !ocem_file_read64(fh, 0ULL, 0x800U, header))
	{
		ocem_file_close(fh);
		return 0;
	}
	ocem_probe_header(header, fsz, NULL, &is_chimera);
	if (!is_chimera || !ocem_file_read64(fh, 0x800ULL, 4U, probe4))
	{
		ocem_file_close(fh);
		return 0;
	}
	is_zstd = ocem_zstd_is_frame(probe4, 4U);
	is_zlib = !is_zstd && ocem_zlib_is_stream(probe4, 4U);
#if OCEM_BUILD_PROFILE == OCEM_PROFILE_UNIVERSAL
	/* Universal profile supports Chimera Zstd only; zlib is PC UNLIMITED only */
	if (!is_zstd)
	{
		ocem_file_close(fh);
		return 0;
	}
#else
	if (!is_zstd && !is_zlib)
	{
		ocem_file_close(fh);
		return 0;
	}
#endif

	memset(&ctx, 0, sizeof(ctx));
	ctx.fh = fh;
	ctx.read_off = 0x800ULL;
	ctx.read_end = fsz;
	ctx.out_cap = 32U * 1024U * 1024U;
	ctx.out_buf = (uint8_t *)malloc((size_t)ctx.out_cap);
	if (!ctx.out_buf)
	{
		ocem_file_close(fh);
		return 0;
	}
	memcpy(ctx.out_buf, header, 0x800U);
	ctx.out_used = 0x800U;

	if (!(is_zstd
		? ocem_zstd_decompress_stream_cb(chimera_read_cb, chimera_write_cb, &ctx)
		: ocem_zlib_inflate_stream_cb(chimera_read_cb, chimera_write_cb, &ctx)))
	{
		free(ctx.out_buf);
		ocem_file_close(fh);
		return 0;
	}
	ocem_file_close(fh);

	/* Normalize header to uncompressed Custom Edition (version=609, comp_len=0) */
	ocem_w32(ctx.out_buf + CACHE_HDR_VERSION_OFF, 609U);
	ocem_w32(ctx.out_buf + CACHE_HDR_FILE_LEN_OFF, ctx.out_used);
	ocem_w32(ctx.out_buf + CACHE_HDR_COMP_LEN_OFF, 0U);

	*out_map_bytes = ctx.out_buf;
	*out_map_size = ctx.out_used;
	return 1;
}

/* ---------- engine active map hooks */

#ifndef OCEM_STANDALONE_TEST

#define OCEM_MAX_ACTIVE_BSP_META 32U

struct ocem_active_bsp_meta_slot
{
	uint32_t bsp_index;
	uint32_t virtual_offset;
	uint32_t size;
	uint8_t *bytes;
};

static struct
{
	int open;
	struct ocem_container container;
	struct ocem_bvh active_bvh;
	int bvh_loaded;
	int models_loaded;
	int tag_ext_loaded;
	struct ocem_active_bsp_meta_slot bsp_meta[OCEM_MAX_ACTIVE_BSP_META];
	uint32_t bsp_meta_count;
} ocem_active_state;

int ocem_active_open_for_map(char const *path)
{
	uint32_t i;
	uint32_t next_voff = COMBINED_OCEM_BSP_BASE;
	uint32_t feature_flags;

	ocem_active_close();
	if (!ocem_config_enabled())
	{
		error(_error_silent, "ocem: disabled by configuration (ocem.enabled=false) for '%s'", path);
		return 0;
	}
	if (!ocem_container_open(path, &ocem_active_state.container))
	{
		error(_error_silent, "ocem: failed to open container or validate header/TOC for '%s'", path);
		return 0;
	}
	ocem_active_state.open = 1;
	ocem_container_load_stock_dedup(&ocem_active_state.container);

	feature_flags = ocem_active_state.container.sub.feature_flags;
	if ((feature_flags & OCEM_FLAG_MODEL_GEO) != 0UL ||
		ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_MODEL_GEO, 0U) != NULL)
	{
		if (!ocem_container_load_models(&ocem_active_state.container))
		{
			error(_error_silent, "ocem: failed to load OMDL model geometry chunk for '%s'", path);
			ocem_active_close();
			return 0;
		}
		ocem_active_state.models_loaded = 1;
	}

	if ((feature_flags & (OCEM_FLAG_TAG_EXT | OCEM_FLAG_TAG_EXT_SIM)) != 0UL ||
		ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_TAG_EXT, 0U) != NULL)
	{
		int ext_rc = ocem_container_load_tag_ext(&ocem_active_state.container, OCEM_ALLOW_TAG_EXT_SIM);
		if (ext_rc <= 0)
		{
			error(_error_silent, "ocem: OEXT tag extension chunk rejected (rc=%d, profile=%s) for '%s'",
				ext_rc, OCEM_BUILD_TAG, path);
			ocem_active_close();
			return 0;
		}
		ocem_active_state.tag_ext_loaded = 1;
	}

	for (i = 0U; i < OCEM_MAX_ACTIVE_BSP_META; i++)
	{
		struct ocem_chunk_descriptor const *desc =
			ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_BSP_META, i);
		uint8_t *raw = NULL;
		uint32_t raw_bytes = 0U;
		uint32_t aligned;

		if (!desc)
			continue;
		if (!ocem_container_read_chunk(&ocem_active_state.container, desc, &raw, &raw_bytes) ||
			raw_bytes == 0U ||
			raw_bytes > 0x80000000UL - next_voff)
		{
			free(raw);
			ocem_active_close();
			return 0;
		}
		ocem_active_state.bsp_meta[ocem_active_state.bsp_meta_count].bsp_index = i;
		ocem_active_state.bsp_meta[ocem_active_state.bsp_meta_count].virtual_offset = next_voff;
		ocem_active_state.bsp_meta[ocem_active_state.bsp_meta_count].size = raw_bytes;
		ocem_active_state.bsp_meta[ocem_active_state.bsp_meta_count].bytes = raw;
		ocem_active_state.bsp_meta_count++;

		aligned = (raw_bytes + 3U) & ~3U;
		if (aligned > 0x80000000UL - next_voff)
			next_voff = 0x80000000UL;
		else
			next_voff += aligned;
	}

	error(_error_silent, "ocem: opened '%s' (v%u, chunks=%lu, bsp_meta=%lu, dedup=%lu, min_profile=%u, host=%s)",
		path,
		(unsigned)ocem_active_state.container.sub.format_version,
		(unsigned long)ocem_active_state.container.sub.toc_entry_count,
		(unsigned long)ocem_active_state.bsp_meta_count,
		(unsigned long)ocem_active_state.container.dedup_count,
		(unsigned)ocem_active_state.container.sub.min_profile,
		OCEM_BUILD_TAG);
	return 1;
}

void ocem_active_close(void)
{
	uint32_t i;

	ocem_pbr_dispose();
	ocem_active_unload_bsp();
	for (i = 0U; i < ocem_active_state.bsp_meta_count; i++)
		free(ocem_active_state.bsp_meta[i].bytes);
	if (ocem_active_state.open)
		ocem_container_close(&ocem_active_state.container);
	memset(&ocem_active_state, 0, sizeof(ocem_active_state));
}

int ocem_active_is_open(void)
{
	return ocem_active_state.open;
}

uint16_t ocem_active_min_profile(void)
{
	return ocem_active_state.open ? ocem_active_state.container.sub.min_profile : 0U;
}

uint32_t ocem_active_feature_flags(void)
{
	return ocem_active_state.open ? ocem_active_state.container.sub.feature_flags : 0UL;
}

uint32_t ocem_active_bsp_meta_count(void)
{
	return ocem_active_state.open ? ocem_active_state.bsp_meta_count : 0U;
}

int ocem_active_bsp_meta_get(
	uint32_t bsp_index,
	uint8_t const **out_bytes,
	uint32_t *out_size,
	uint32_t *out_magic_address,
	uint32_t *out_virtual_offset)
{
	uint32_t i;

	if (out_bytes) *out_bytes = NULL;
	if (out_size) *out_size = 0U;
	if (out_magic_address) *out_magic_address = 0U;
	if (out_virtual_offset) *out_virtual_offset = 0U;
	if (!ocem_active_state.open)
		return 0;
	for (i = 0U; i < ocem_active_state.bsp_meta_count; i++)
	{
		if (ocem_active_state.bsp_meta[i].bsp_index == bsp_index)
		{
			struct ocem_active_bsp_meta_slot const *s = &ocem_active_state.bsp_meta[i];
			if (out_bytes) *out_bytes = s->bytes;
			if (out_size) *out_size = s->size;
			if (out_magic_address)
				*out_magic_address = (s->bytes && s->size >= 4U) ? ocem_le32(s->bytes) : 0U;
			if (out_virtual_offset) *out_virtual_offset = s->virtual_offset;
			return 1;
		}
	}
	return 0;
}

int ocem_active_bsp_meta_read(
	uint32_t virtual_offset,
	uint32_t size,
	void *out_buf)
{
	uint32_t i;

	if (!ocem_active_state.open || !out_buf || virtual_offset < COMBINED_OCEM_BSP_BASE)
		return 0;
	if (size == 0U)
		return 1;
	for (i = 0U; i < ocem_active_state.bsp_meta_count; i++)
	{
		struct ocem_active_bsp_meta_slot const *s = &ocem_active_state.bsp_meta[i];
		uint32_t rel;

		if (virtual_offset < s->virtual_offset)
			continue;
		rel = virtual_offset - s->virtual_offset;
		if (rel < s->size && size <= s->size - rel)
		{
			memcpy(out_buf, s->bytes + rel, (size_t)size);
			return 1;
		}
	}
	return 0;
}

struct ocem_model_table const *ocem_active_model_table(void)
{
	if (!ocem_active_state.open || !ocem_active_state.models_loaded || !ocem_active_state.container.model_table_loaded)
		return NULL;
	return &ocem_active_state.container.model_table;
}

struct ocem_tag_ext_table const *ocem_active_tag_ext_table(void)
{
	if (!ocem_active_state.open || !ocem_active_state.tag_ext_loaded || !ocem_active_state.container.tag_ext_loaded)
		return NULL;
	return &ocem_active_state.container.tag_ext_table;
}

int ocem_active_read_tag_meta(void *tag_cache, uint32_t tag_cache_cap, uint32_t *out_tag_bytes)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *buf = NULL;
	uint32_t sz = 0;

	if (out_tag_bytes) *out_tag_bytes = 0;
	if (!ocem_active_state.open || !tag_cache)
		return 0;
	desc = ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_TAG_META, 0);
	if (!desc || desc->raw_bytes > (uint64_t)tag_cache_cap)
		return 0;
	if (!ocem_container_read_chunk(&ocem_active_state.container, desc, &buf, &sz))
		return 0;
	memcpy(tag_cache, buf, (size_t)sz);
	free(buf);
	if (out_tag_bytes) *out_tag_bytes = sz;
	return 1;
}

int ocem_active_load_bsp(long bsp_index, struct structure_bsp *bsp)
{
	struct ocem_chunk_descriptor const *mesh_desc;
	struct ocem_chunk_descriptor const *bvh_desc;
	uint32_t gpu_chunks = 0;
	uint32_t gpu_tris = 0;
	uint32_t bvh_tris = 0;

	ocem_active_unload_bsp();
	if (!ocem_active_state.open || !bsp || bsp_index < 0)
		return 0;

	/* Upload GPU mesh chunks if present */
	mesh_desc = ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_BSP_GPU_MESH, (uint32_t)bsp_index);
	if (mesh_desc && ocem_config_gpu_mesh())
	{
		uint8_t *raw = NULL;
		uint32_t raw_bytes = 0U;
		struct ocem_bsp_mesh mesh;

		if (!ocem_container_read_chunk(&ocem_active_state.container, mesh_desc, &raw, &raw_bytes))
		{
			error(_error_silent, "ocem: failed to read OMSH GPU mesh chunk for bsp %ld", bsp_index);
		}
		else
		{
			if (!ocem_mesh_unpack_bsp(raw, raw_bytes, &mesh))
			{
				error(_error_silent, "ocem: failed to unpack OMSH GPU mesh chunk for bsp %ld", bsp_index);
			}
			else
			{
				if (ocem_render_upload_bsp(&mesh, bsp))
				{
					gpu_chunks = mesh.chunk_count;
					gpu_tris = mesh.total_triangles_lod0;
				}
				else
				{
					error(_error_silent, "ocem: failed to upload OMSH GPU mesh chunk for bsp %ld", bsp_index);
				}
				ocem_bsp_mesh_dispose(&mesh);
			}
			free(raw);
		}
	}

	/* Unpack and bind 1:1 Quantized BVH2 collision if present (including fully stripped BSPs) */
	bvh_desc = ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_BSP_COLL_BVH, (uint32_t)bsp_index);
	if (bvh_desc && ocem_config_bvh_collision())
	{
		uint8_t *raw = NULL;
		uint32_t raw_bytes = 0U;

		if (ocem_container_read_chunk(&ocem_active_state.container, bvh_desc, &raw, &raw_bytes))
		{
			if (ocem_bvh_unpack(raw, raw_bytes, &ocem_active_state.active_bvh))
			{
				struct collision_bsp const *cbsp = (bsp->collision_bsp.count > 0)
					? TAG_BLOCK_GET_ELEMENT(&bsp->collision_bsp, 0, struct collision_bsp)
					: NULL;
				ocem_active_state.bvh_loaded = 1;
				ocem_bvh_bind_active(cbsp, &ocem_active_state.active_bvh);
				bvh_tris = ocem_active_state.active_bvh.tri_count;
				error(_error_silent, "ocem: bound 1:1 Quantized BVH2 (%lu triangles, %lu nodes)",
					(unsigned long)ocem_active_state.active_bvh.tri_count,
					(unsigned long)ocem_active_state.active_bvh.node_count);
			}
			free(raw);
		}
	}

	{
		char ready_msg[256];
		snprintf(ready_msg, sizeof(ready_msg),
			"ocem: uploaded %lu GPU chunks (%lu LOD0 triangles, %lu BVH triangles, profile: %s)",
			(unsigned long)gpu_chunks,
			(unsigned long)gpu_tris,
			(unsigned long)bvh_tris,
			OCEM_BUILD_TAG);
		error(_error_silent, "%s", ready_msg);
		ocem_log_line(ready_msg);
	}

	return (gpu_chunks > 0U || bvh_tris > 0U) ? 1 : 0;
}

void ocem_active_unload_bsp(void)
{
	ocem_render_dispose_bsp();
	ocem_bvh_clear_active();
	if (ocem_active_state.bvh_loaded)
	{
		ocem_bvh_dispose(&ocem_active_state.active_bvh);
		ocem_active_state.bvh_loaded = 0;
	}
}

int ocem_active_lookup_dedup(uint32_t tag_index, struct ocem_stock_dedup_entry *out_entry)
{
	if (!ocem_active_state.open)
		return 0;
	return ocem_stock_dedup_lookup(&ocem_active_state.container, tag_index, out_entry);
}

int ocem_active_lookup_dedup_sub(
	uint32_t tag_index,
	uint16_t resource_type,
	uint16_t sub_index,
	struct ocem_stock_dedup_entry *out_entry)
{
	if (!ocem_active_state.open)
		return 0;
	return ocem_stock_dedup_lookup_sub(&ocem_active_state.container, tag_index, resource_type, sub_index, out_entry);
}

uint32_t ocem_active_dedup_count(void)
{
	return ocem_active_state.open ? ocem_active_state.container.dedup_count : 0U;
}

int ocem_active_has_texture_page(uint32_t page_id)
{
	if (!ocem_active_state.open)
		return 0;
	return ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_TEXTURE_PAGE, page_id) != NULL ? 1 : 0;
}

int ocem_active_decode_texture_page_bgra(
	uint32_t page_id,
	uint8_t **out_bgra,
	uint32_t *out_width,
	uint32_t *out_height)
{
	if (!ocem_active_state.open)
		return 0;
	return ocem_container_decode_texture_page_ex(
		&ocem_active_state.container, page_id, 1, out_bgra, out_width, out_height);
}

int ocem_active_decode_audio_page(
	uint32_t page_id,
	int16_t **out_pcm,
	uint32_t *out_frames,
	int *out_sample_rate,
	int *out_channels)
{
	if (!ocem_active_state.open)
		return 0;
	return ocem_container_decode_audio_page(
		&ocem_active_state.container, page_id, out_pcm, out_frames, out_sample_rate, out_channels);
}

int ocem_active_read_audio_page_raw(
	uint32_t page_id,
	uint8_t **out_payload,
	uint32_t *out_bytes,
	int *out_sample_rate,
	int *out_channels,
	uint16_t *out_flags)
{
	struct ocem_chunk_descriptor const *desc;
	uint8_t *raw = NULL;
	uint32_t raw_bytes = 0;
	uint32_t magic;
	uint32_t rate;
	uint16_t ch;
	uint16_t flags;
	uint32_t stream_bytes;
	uint8_t *payload;

	if (out_payload) *out_payload = NULL;
	if (out_bytes) *out_bytes = 0;
	if (out_sample_rate) *out_sample_rate = 0;
	if (out_channels) *out_channels = 0;
	if (out_flags) *out_flags = 0;
	if (!ocem_active_state.open)
		return 0;
	desc = ocem_container_find_chunk(&ocem_active_state.container, OCEM_CHUNK_AUDIO_PAGE, page_id);
	if (!desc || !ocem_container_read_chunk(&ocem_active_state.container, desc, &raw, &raw_bytes))
		return 0;
	if (raw_bytes < 16U)
	{
		free(raw);
		return 0;
	}
	magic = ocem_le32(raw + 0);
	rate = ocem_le32(raw + 4);
	ch = ocem_le16(raw + 8);
	flags = ocem_le16(raw + 10);
	stream_bytes = ocem_le32(raw + 12);
	if (magic != 0x4455414FUL || stream_bytes == 0U || stream_bytes > raw_bytes - 16U)
	{
		free(raw);
		return 0;
	}
	payload = (uint8_t *)ocem_alloc((size_t)stream_bytes);
	if (!payload)
	{
		free(raw);
		return 0;
	}
	memcpy(payload, raw + 16U, (size_t)stream_bytes);
	free(raw);
	if (out_payload)
		*out_payload = payload;
	else
		ocem_free(payload);
	if (out_bytes) *out_bytes = stream_bytes;
	if (out_sample_rate) *out_sample_rate = (int)rate;
	if (out_channels) *out_channels = (int)ch;
	if (out_flags) *out_flags = flags;
	return 1;
}

#endif /* OCEM_STANDALONE_TEST */
