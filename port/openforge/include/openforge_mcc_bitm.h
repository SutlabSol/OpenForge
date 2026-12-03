/*
 * OPENFORGE_MCC_BITM.H
 *
 * Shared MCC/CE bitmap format normalization, BC7/NPOT/linear decoding via bcdec,
 * incomplete DXT1 mip-tail trimming, channel remapping, and Xbox runtime packing
 * (Morton swizzle, cubemap face reorder, 64B linear pitch, 128B alignment).
 */

#ifndef OPENFORGE_MCC_BITM_H
#define OPENFORGE_MCC_BITM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum of_mcc_bitm_channel_usage
{
	OF_MCC_CH_ORDINARY = 1,
	OF_MCC_CH_MULTIPURPOSE = 2,
	OF_MCC_CH_HUD_METER = 4
};

/* Trims incomplete sub-4x4 DXT1 mip tails when pixels_size matches the packed w*h/2 formula. */
void of_mcc_bitm_trim_dxt1_mips(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	uint16_t flags,
	uint32_t pixels_size,
	int16_t *io_mipmap_count);

/*
 * Normalizes and (when needed) decodes MCC/CE pixel payloads into Halo CE layout
 * (mip-major, unswizzled, valid CE format & flags).
 * Caller must free(*out_pixels) using standard C free().
 * Returns 1 on success, 0 on invalid/truncated input or allocation failure.
 */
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
	int *out_converted_to_argb);

/*
 * Computes the Xbox hardware pixel buffer allocation size (matching mcc_bitmaps.c:
 * max(rasterizer_xbox_bitmap_get_pixel_data_size, src_size) aligned up to 128 bytes).
 */
uint32_t of_mcc_bitm_get_hw_alloc_size(
	int16_t width,
	int16_t height,
	int16_t depth,
	int16_t type,
	int16_t format,
	int16_t mipmap_count,
	uint16_t flags,
	uint32_t ce_src_size);

/*
 * Packs CE mip-major pixels into Xbox hardware layout in dst_hw (dst_size bytes):
 * - Reorders cubemap faces {0, 2, 1, 3, 4, 5}
 * - Morton-swizzles uncompressed nonlinear textures (and sets bit 0x08 in *io_flags)
 * - Pads linear rows to 64-byte pitch and faces to 128-byte boundaries
 * Returns 1 on success, 0 on failure.
 */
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
	uint32_t dst_size);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MCC_BITM_H */
