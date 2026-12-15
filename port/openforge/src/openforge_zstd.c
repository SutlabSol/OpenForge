/*
 * OPENFORGE_ZSTD.C
 *
 * Thin wrapper delegating to OpenForge's shared OCEM Zstandard decompressor
 * (port/linux/src/ocem_zstd.c) so Phase 6 .ofpack asset vaults and OCEM
 * containers share a single compiled Zstd runtime without symbol clashes.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../linux/game/ocem_codecs.h"

uint64_t openforge_zstd_content_size(void const *src, size_t src_size)
{
	unsigned long long sz;

	if (!src || src_size < 4U)
		return 0;
	sz = ocem_zstd_content_size((const unsigned char *)src, (unsigned long)src_size);
	if (sz == 0xFFFFFFFFFFFFFFFFULL)
		return 0;
	return (uint64_t)sz;
}

int openforge_zstd_decompress(
	void const *src,
	size_t src_size,
	void *dst,
	size_t dst_cap,
	size_t *out_size)
{
	unsigned long res;

	if (out_size)
		*out_size = 0;
	if (!src || src_size == 0 || !dst || dst_cap == 0)
		return 0;
	res = ocem_zstd_decompress_buffer(dst, (unsigned long)dst_cap, src, (unsigned long)src_size);
	if (res == 0xFFFFFFFFUL)
		return 0;
	if (out_size)
		*out_size = (size_t)res;
	return 1;
}
