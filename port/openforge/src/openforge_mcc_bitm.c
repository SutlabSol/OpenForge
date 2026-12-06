/*
 * OPENFORGE_MCC_BITM.C
 *
 * Shared MCC/CE bitmap format normalization, BC7/NPOT/linear decoding via bcdec,
 * incomplete DXT1 mip-tail trimming, channel remapping, and Xbox runtime packing.
 * Parity reference: port/linux/game/mcc_bitmaps.c.
 */

#include "cseries/cseries.h"
#include "math/integer_math.h"
#include "bitmaps/bitmaps.h"
#include "bitmaps/bitmap_group.h"
#include "rasterizer/rasterizer_swizzle.h"
#include "openforge_mcc_bitm.h"

#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "../../third_party/bcdec/bcdec.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#define OF_MCC_BITM_MAX_ALLOC (128u * 1024u * 1024u)

static unsigned of_bitm_bytes_per_pixel(int16_t format)
{
	switch (format)
	{
	case 0: case 1: case 2: case 17: return 1u;
	case 3: case 6: case 8: case 9:  return 2u;
	case 10: case 11:                return 4u;
	default:                         return 0u;
	}
}

static int of_bitm_is_valid_ce_format(int16_t format)
{
	switch (format)
	{
	case 0: case 1: case 2: case 3:
	case 6: case 8: case 9: case 10: case 11:
	case 14: case 15: case 16: case 17:
		return 1;
	default:
		return 0;
	}
}

static uint32_t of_mcc_pixel_to_bgra(uint8_t const *src, int16_t format)
{
	uint32_t v = src[0];
	uint32_t a = 255u, r = v, g = v, b = v;

	if (format == 0)
	{
		a = v;
		r = g = b = 255u;
	}
	else if (format == 2)
	{
		a = v;
	}
	else if (format == 3)
	{
		a = src[1];
	}
	else if (format == 6 || format == 8 || format == 9)
	{
		v |= (uint32_t)src[1] << 8;
		if (format == 6)
		{
			r = (v >> 11) * 255u / 31u;
			g = ((v >> 5) & 63u) * 255u / 63u;
			b = (v & 31u) * 255u / 31u;
		}
		else if (format == 8)
		{
			a = (v & 0x8000u) ? 255u : 0u;
			r = ((v >> 10) & 31u) * 255u / 31u;
			g = ((v >> 5) & 31u) * 255u / 31u;
			b = (v & 31u) * 255u / 31u;
		}
		else
		{
			a = (v >> 12) * 17u;
			r = ((v >> 8) & 15u) * 17u;
			g = ((v >> 4) & 15u) * 17u;
			b = (v & 15u) * 17u;
		}
	}
	else if (format == 10 || format == 11)
	{
		b = src[0];
		g = src[1];
		r = src[2];
		a = (format == 10) ? 255u : src[3];
	}
	else if (format == 17)
	{
		return (uint32_t)global_vector_palette[v];
	}

	return b | (g << 8) | (r << 16) | (a << 24);
}

static uint32_t of_mcc_remap_channels(uint32_t color, unsigned usage)
{
	uint32_t b = color & 255u;
	uint32_t g = (color >> 8) & 255u;
	uint32_t r = (color >> 16) & 255u;
	uint32_t a = color >> 24;

	if (usage == OF_MCC_CH_MULTIPURPOSE)
		return a | (g << 8) | (b << 16) | (r << 24);
	if (usage == OF_MCC_CH_HUD_METER)
		return a | (r << 8) | (a << 16) | (r << 24);
	return color;
}

static void of_mcc_decode_slice(
	uint8_t const *input,
	uint32_t *output,
	unsigned width,
	unsigned height,
	int16_t format,
	unsigned usage)
{
	unsigned x, y;

	if (format >= 14 && format != 17)
	{
		unsigned step = (format == 14) ? 8u : 16u;
		for (y = 0; y < height; y += 4u)
		{
			for (x = 0; x < width; x += 4u)
			{
				uint8_t rgba[64];
				unsigned dx, dy;
				if (format == 14)      bcdec_bc1(input, rgba, 16);
				else if (format == 15) bcdec_bc2(input, rgba, 16);
				else if (format == 16) bcdec_bc3(input, rgba, 16);
				else                   bcdec_bc7(input, rgba, 16);
				input += step;
				for (dy = 0; dy < 4u && y + dy < height; dy++)
				{
					for (dx = 0; dx < 4u && x + dx < width; dx++)
					{
						uint8_t const *p = rgba + (dy * 4u + dx) * 4u;
						uint32_t color = (uint32_t)p[2] | ((uint32_t)p[1] << 8) |
							((uint32_t)p[0] << 16) | ((uint32_t)p[3] << 24);
						output[(y + dy) * width + x + dx] = of_mcc_remap_channels(color, usage);
					}
				}
			}
		}
	}
	else
	{
		unsigned step = of_bitm_bytes_per_pixel(format);
		unsigned count = width * height;
		for (x = 0; x < count; x++)
			output[x] = of_mcc_remap_channels(of_mcc_pixel_to_bgra(input + x * step, format), usage);
	}
}

void of_mcc_bitm_trim_dxt1_mips(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	uint16_t flags,
	uint32_t pixels_size,
	int16_t *io_mipmap_count)
{
	uint64_t packed = 0;
	unsigned level, maximum, complete = 0;
	(void)flags;

	if (!io_mipmap_count || type != 0 || format != 14 || depth != 1 ||
		width < 4 || height < 4 ||
		((uint32_t)width & ((uint32_t)width - 1u)) != 0u ||
		((uint32_t)height & ((uint32_t)height - 1u)) != 0u)
	{
		return;
	}
	maximum = (unsigned)floor_log2((unsigned long)MAX(width, height));
	if (*io_mipmap_count != (int16_t)maximum)
		return;
	for (level = 0; level <= maximum; level++)
	{
		unsigned w = MAX((unsigned)width >> level, 1u);
		unsigned h = MAX((unsigned)height >> level, 1u);
		packed += (uint64_t)w * h / 2u;
		if (w >= 4u && h >= 4u)
			complete = level;
	}
	if (packed == (uint64_t)pixels_size)
		*io_mipmap_count = (int16_t)complete;
}

int of_mcc_bitm_convert_to_ce(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t in_format,
	int16_t in_mipmap_count,
	uint16_t in_flags,
	uint8_t const *src_pixels,
	uint32_t src_size,
	unsigned channel_usage,
	int force_decode_for_channels,
	int16_t *out_format,
	uint16_t *out_flags,
	int16_t *out_mipmap_count,
	uint8_t **out_pixels,
	uint32_t *out_size,
	int *out_converted_to_argb)
{
	unsigned usage = channel_usage ? channel_usage : OF_MCC_CH_ORDINARY;
	unsigned bpp;
	unsigned faces;
	int non_power_two;
	int need_decode;
	int16_t mips;
	int16_t norm_fmt;
	uint16_t norm_flags;
	uint64_t raw_size = 0;
	uint64_t decoded_size = 0;
	unsigned level;
	uint8_t *dst = NULL;

	if (out_pixels) *out_pixels = NULL;
	if (out_size) *out_size = 0;
	if (out_converted_to_argb) *out_converted_to_argb = 0;
	if (!src_pixels || src_size == 0)
		return 0;
	if (width <= 0 || height <= 0 || depth <= 0 ||
		width > 16384 || height > 16384 || depth > 512)
		return 0;
	if (type < 0 || type > 2)
		return 0;
	if (type != 1 && depth != 1)
		return 0;
	if (in_mipmap_count < 0 || in_mipmap_count > 13)
		return 0;
	bpp = of_bitm_bytes_per_pixel(in_format);
	if (bpp == 0u && (in_format < 14 || in_format > 18))
		return 0;

	mips = in_mipmap_count;
	of_mcc_bitm_trim_dxt1_mips(width, height, depth, type, in_format, in_flags, src_size, &mips);

	non_power_two = (type == 0) &&
		((((uint32_t)width & ((uint32_t)width - 1u)) != 0u) ||
		 (((uint32_t)height & ((uint32_t)height - 1u)) != 0u));
	need_decode = (in_format == 18) ||
		non_power_two ||
		(((in_flags & 16u) != 0u) && in_format >= 14 && in_format <= 17) ||
		(force_decode_for_channels && (usage == OF_MCC_CH_MULTIPURPOSE || usage == OF_MCC_CH_HUD_METER));

	faces = (type == 2) ? 6u : 1u;
	for (level = 0; level <= (unsigned)mips; level++)
	{
		unsigned w = MAX((unsigned)width >> level, 1u);
		unsigned h = MAX((unsigned)height >> level, 1u);
		unsigned d = MAX((unsigned)depth >> level, 1u);
		uint64_t slice = bpp ? ((uint64_t)w * h * bpp) :
			((uint64_t)((w + 3u) / 4u) * ((h + 3u) / 4u) * (in_format == 14 ? 8u : 16u));
		raw_size += slice * d * faces;
		decoded_size += (uint64_t)w * h * d * faces * 4u;
	}

	if (raw_size == 0u || raw_size > (uint64_t)src_size || raw_size > OF_MCC_BITM_MAX_ALLOC)
		return 0;

	norm_flags = in_flags;
	norm_fmt = in_format;

	if (need_decode)
	{
		if (non_power_two)
		{
			decoded_size = (uint64_t)(unsigned)width * (unsigned)height * 4u;
			if (decoded_size > OF_MCC_BITM_MAX_ALLOC)
				return 0;
			norm_flags = (uint16_t)((norm_flags & ~1u) | 16u);
			mips = 0;
		}
		else if (decoded_size > OF_MCC_BITM_MAX_ALLOC)
		{
			return 0;
		}
		norm_fmt = 11; /* A8R8G8B8 */
		norm_flags &= (uint16_t)~(2u | 4u | 8u | 32u | 0x0040u | 0x0100u | 0x0200u | 0x1000u);
		norm_flags |= 0x0080u; /* cached */
		if (!non_power_two &&
			(((uint32_t)width & ((uint32_t)width - 1u)) == 0u) &&
			(((uint32_t)height & ((uint32_t)height - 1u)) == 0u) &&
			(((uint32_t)depth & ((uint32_t)depth - 1u)) == 0u))
		{
			norm_flags |= 0x0001u; /* power_of_two */
		}

		dst = (uint8_t *)malloc((size_t)decoded_size);
		if (!dst)
			return 0;
		memset(dst, 0, (size_t)decoded_size);

		{
			uint32_t in_off = 0, out_off = 0;
			for (level = 0; level <= (unsigned)mips; level++)
			{
				unsigned w = MAX((unsigned)width >> level, 1u);
				unsigned h = MAX((unsigned)height >> level, 1u);
				unsigned d = MAX((unsigned)depth >> level, 1u);
				unsigned src_slice = bpp ? (w * h * bpp) :
					(((w + 3u) / 4u) * ((h + 3u) / 4u) * (in_format == 14 ? 8u : 16u));
				unsigned slice, total_slices = faces * d;
				for (slice = 0; slice < total_slices; slice++)
				{
					of_mcc_decode_slice(src_pixels + in_off, (uint32_t *)(dst + out_off), w, h, in_format, usage);
					in_off += src_slice;
					out_off += w * h * 4u;
				}
			}
		}

		if (out_converted_to_argb) *out_converted_to_argb = 1;
		if (out_size) *out_size = (uint32_t)decoded_size;
	}
	else
	{
		if (!of_bitm_is_valid_ce_format(norm_fmt))
			return 0;
		norm_flags &= (uint16_t)~(8u | 0x0040u | 0x0100u | 0x0200u | 0x1000u);
		norm_flags |= 0x0080u; /* cached */
		norm_flags &= (uint16_t)~(2u | 4u);
		if (norm_fmt >= 14 && norm_fmt <= 16)
			norm_flags |= 2u;
		else if (norm_fmt == 17)
			norm_flags |= 4u;

		dst = (uint8_t *)malloc((size_t)raw_size);
		if (!dst)
			return 0;
		memcpy(dst, src_pixels, (size_t)raw_size);

		if (out_converted_to_argb) *out_converted_to_argb = 0;
		if (out_size) *out_size = (uint32_t)raw_size;
	}

	if (out_format) *out_format = norm_fmt;
	if (out_flags) *out_flags = norm_flags;
	if (out_mipmap_count) *out_mipmap_count = mips;
	if (out_pixels) *out_pixels = dst;
	else free(dst);
	return 1;
}

static void of_fill_bitmap_desc(
	struct bitmap_data *bd,
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	int16_t mipmap_count,
	uint16_t flags)
{
	memset(bd, 0, sizeof(*bd));
	bd->signature = BITMAP_GROUP_TAG;
	bd->width = width;
	bd->height = height;
	bd->depth = depth;
	bd->type = type;
	bd->format = format;
	bd->mipmap_count = mipmap_count;
	bd->flags = (uint16_t)(flags & 0x01FFu);
}

uint32_t of_mcc_bitm_get_hw_alloc_size(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	int16_t mipmap_count,
	uint16_t flags,
	uint32_t ce_src_size)
{
	struct bitmap_data bd;
	long hw_sz;
	uint32_t m;

	of_fill_bitmap_desc(&bd, width, height, depth, type, format, mipmap_count, flags);
	if (!bitmap_verify(&bd, FALSE))
		return 0u;
	hw_sz = rasterizer_xbox_bitmap_get_pixel_data_size(&bd);
	if (hw_sz <= 0)
		return 0u;
	m = ((uint32_t)hw_sz > ce_src_size) ? (uint32_t)hw_sz : ce_src_size;
	return (m + 127u) & ~127u;
}

static uint32_t of_morton_axis(unsigned value, unsigned width, unsigned height, unsigned depth, unsigned axis)
{
	unsigned dims[3] = { width, height, depth };
	unsigned bit, position = 0, n;
	uint32_t addr = 0;

	for (bit = 1; bit < width || bit < height || bit < depth; bit <<= 1)
	{
		for (n = 0; n < 3; n++)
		{
			if (bit < dims[n])
			{
				if (n == axis && (value & bit))
					addr |= 1u << position;
				position++;
			}
		}
	}
	return addr;
}

int of_mcc_bitm_pack_for_xbox_hw(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	int16_t mipmap_count,
	uint16_t *io_flags,
	uint8_t const *ce_src_pixels,
	uint32_t ce_src_size,
	uint8_t *dst_hw,
	uint32_t dst_size)
{
	static unsigned const cube_face[6] = { 0, 2, 1, 3, 4, 5 };
	struct bitmap_data bd;
	uint16_t flg = io_flags ? *io_flags : 0u;
	unsigned face, faces = (type == 2) ? 6u : 1u;
	unsigned maximum, bpp;
	uint32_t target_size, out = 0;
	uint32_t *x_addr = NULL, *y_addr = NULL, *z_addr = NULL;
	int ok = 0;

	if (!ce_src_pixels || !dst_hw || dst_size == 0)
		return 0;

	of_fill_bitmap_desc(&bd, width, height, depth, type, format, mipmap_count, flg);
	if (!bitmap_verify(&bd, FALSE))
		return 0;

	target_size = (uint32_t)rasterizer_xbox_bitmap_get_pixel_data_size(&bd);
	if (target_size == 0u)
		return 0;
	if (type == 0 && (flg & 2u))
	{
		maximum = (unsigned)mipmap_count;
		target_size = dst_size;
	}
	else
	{
		maximum = (unsigned)rasterizer_xbox_bitmap_get_max_mipmap_count(&bd);
	}
	if (target_size > dst_size)
		return 0;

	bpp = of_bitm_bytes_per_pixel(format);
	if (bpp != 0u && !(flg & (2u | 16u)))
	{
		x_addr = (uint32_t *)malloc((size_t)width * sizeof(uint32_t));
		y_addr = (uint32_t *)malloc((size_t)height * sizeof(uint32_t));
		z_addr = (uint32_t *)malloc((size_t)depth * sizeof(uint32_t));
		if (!x_addr || !y_addr || !z_addr)
			goto cleanup;
	}

	memset(dst_hw, 0, dst_size);
	for (face = 0; face < faces; face++)
	{
		unsigned level;
		uint32_t input = 0;
		for (level = 0; level <= maximum; level++)
		{
			unsigned w = MAX((unsigned)width >> level, 1u);
			unsigned h = MAX((unsigned)height >> level, 1u);
			unsigned d = MAX((unsigned)depth >> level, 1u);
			uint32_t size = bpp ? (w * h * d * bpp) :
				(((w + 3u) / 4u) * ((h + 3u) / 4u) * d * (format == 14 ? 8u : 16u));
			uint32_t at = input + ((faces == 6u) ? cube_face[face] : 0u) * size;
			unsigned x, y, z;

			if (at > ce_src_size || size > ce_src_size - at || out > target_size)
				goto cleanup;

			if (flg & 16u)
			{
				unsigned pitch = (w * bpp + 63u) & ~63u;
				if (bpp == 0u || (uint64_t)pitch * h > (uint64_t)(target_size - out))
					goto cleanup;
				for (y = 0; y < h; y++)
					memcpy(dst_hw + out + y * pitch, ce_src_pixels + at + y * w * bpp, w * bpp);
				out += pitch * h;
			}
			else
			{
				if (size > target_size - out)
					goto cleanup;
				if (bpp == 0u)
				{
					memcpy(dst_hw + out, ce_src_pixels + at, size);
				}
				else
				{
					for (x = 0; x < w; x++) x_addr[x] = of_morton_axis(x, w, h, d, 0u);
					for (y = 0; y < h; y++) y_addr[y] = of_morton_axis(y, w, h, d, 1u);
					for (z = 0; z < d; z++) z_addr[z] = of_morton_axis(z, w, h, d, 2u);
					for (z = 0; z < d; z++)
					{
						for (y = 0; y < h; y++)
						{
							for (x = 0; x < w; x++)
							{
								uint32_t addr = x_addr[x] | y_addr[y] | z_addr[z];
								memcpy(dst_hw + out + addr * bpp,
									ce_src_pixels + at + ((z * h + y) * w + x) * bpp, bpp);
							}
						}
					}
				}
				out += size;
			}
			input += size * faces;
		}
		out = (out + 127u) & ~127u;
	}

	if (!(flg & (2u | 16u)) && io_flags)
		*io_flags = (uint16_t)(flg | 8u);
	ok = (out == target_size);

cleanup:
	free(x_addr);
	free(y_addr);
	free(z_addr);
	return ok;
}
