/*
OCEM_ZSTD.C

Single-translation-unit pure-C Zstandard decompressor for OCEM v1/v2 chunks
and Chimera Zstd-compressed Halo Custom Edition caches, compiled out of
port/third_party/zstd without changing upstream vendor sources.
*/

#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE OCEM_ZSTD_
#undef XXH_PRIVATE_API
#define XXH_PRIVATE_API
#undef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#define ZSTD_LEGACY_SUPPORT 0
#define ZSTD_STRIP_ERROR_STRINGS
#define ZSTD_TRACE 0
#define ZSTD_DISABLE_ASM 1
#define ZSTD_DEPS_NEED_MALLOC
#define ZSTD_NO_INTRINSICS

#include "../../third_party/zstd/lib/common/zstd_deps.h"
#include "../../third_party/zstd/lib/common/debug.c"
#include "../../third_party/zstd/lib/common/entropy_common.c"
#include "../../third_party/zstd/lib/common/error_private.c"
#include "../../third_party/zstd/lib/common/fse_decompress.c"
#include "../../third_party/zstd/lib/common/zstd_common.c"
#include "../../third_party/zstd/lib/decompress/huf_decompress.c"
#include "../../third_party/zstd/lib/decompress/zstd_ddict.c"
#include "../../third_party/zstd/lib/decompress/zstd_decompress.c"
#include "../../third_party/zstd/lib/decompress/zstd_decompress_block.c"

#include <stdint.h>
#include <stdlib.h>

int ocem_zstd_is_frame(const unsigned char *src, unsigned long src_size)
{
	uint32_t magic;

	if (!src || src_size < 4)
		return 0;
	magic = (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
		((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
	return magic == ZSTD_MAGICNUMBER;
}

unsigned long long ocem_zstd_content_size(const unsigned char *src, unsigned long src_size)
{
	unsigned long long sz;

	if (!src || src_size < 4)
		return 0xFFFFFFFFFFFFFFFFULL;
	sz = ZSTD_getFrameContentSize(src, (size_t)src_size);
	if (sz == ZSTD_CONTENTSIZE_UNKNOWN || sz == ZSTD_CONTENTSIZE_ERROR)
		return 0xFFFFFFFFFFFFFFFFULL;
	return sz;
}

unsigned long ocem_zstd_decompress_buffer(
	void *dst,
	unsigned long dst_cap,
	const void *src,
	unsigned long src_size)
{
	unsigned long long fcs;
	size_t result;

	if (!dst || !src || !dst_cap || !src_size)
		return 0xFFFFFFFFUL;
	fcs = ZSTD_getFrameContentSize(src, (size_t)src_size);
	if (fcs != ZSTD_CONTENTSIZE_UNKNOWN && fcs != ZSTD_CONTENTSIZE_ERROR && fcs > (unsigned long long)dst_cap)
		return 0xFFFFFFFFUL;
	result = ZSTD_decompress(dst, (size_t)dst_cap, src, (size_t)src_size);
	if (ZSTD_isError(result) || result > 0xFFFFFFFEUL)
		return 0xFFFFFFFFUL;
	return (unsigned long)result;
}

int ocem_zstd_decompress_stream_cb(
	int (*read_cb)(void *ctx, void *buf, unsigned long cap, unsigned long *out_read),
	int (*write_cb)(void *ctx, const void *buf, unsigned long len),
	void *ctx)
{
	size_t in_cap = ZSTD_DStreamInSize();
	size_t out_cap = ZSTD_DStreamOutSize();
	unsigned char *in_buf;
	unsigned char *out_buf;
	ZSTD_DStream *dstream;
	size_t ret = 0;
	int eof = 0;
	int ok = 1;

	if (!read_cb || !write_cb)
		return 0;
	in_buf = (unsigned char *)malloc(in_cap);
	out_buf = (unsigned char *)malloc(out_cap);
	dstream = ZSTD_createDStream();
	if (!in_buf || !out_buf || !dstream)
	{
		free(in_buf);
		free(out_buf);
		if (dstream)
			ZSTD_freeDStream(dstream);
		return 0;
	}
	ZSTD_initDStream(dstream);

	for (;;)
	{
		unsigned long read_bytes = 0;
		ZSTD_inBuffer input;

		if (!eof && !read_cb(ctx, in_buf, (unsigned long)in_cap, &read_bytes))
		{
			ok = 0;
			break;
		}
		if (read_bytes == 0)
		{
			eof = 1;
			break;
		}
		input.src = in_buf;
		input.size = (size_t)read_bytes;
		input.pos = 0;

		while (input.pos < input.size)
		{
			ZSTD_outBuffer output;

			output.dst = out_buf;
			output.size = out_cap;
			output.pos = 0;
			ret = ZSTD_decompressStream(dstream, &output, &input);
			if (ZSTD_isError(ret))
			{
				ok = 0;
				break;
			}
			if (output.pos > 0 && !write_cb(ctx, out_buf, (unsigned long)output.pos))
			{
				ok = 0;
				break;
			}
			if (ret == 0 && input.pos == input.size)
				break;
		}
		if (!ok)
			break;
	}

	if (ok && ret != 0)
		ok = 0;

	ZSTD_freeDStream(dstream);
	free(out_buf);
	free(in_buf);
	return ok;
}
