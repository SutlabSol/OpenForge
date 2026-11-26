/*
 * OPENFORGE_ZSTD.C
 *
 * Isolated C11 wrapper around OpenCE's vendored Zstandard decompressor
 * (port/third_party/zstd) for Phase 6 .ofpack deduplicated asset vaults.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE ZSTD_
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

uint64_t openforge_zstd_content_size(void const *src, size_t src_size)
{
	unsigned long long sz;
	if (!src || src_size < 4)
		return 0;
	sz = ZSTD_getFrameContentSize(src, src_size);
	if (sz == ZSTD_CONTENTSIZE_UNKNOWN || sz == ZSTD_CONTENTSIZE_ERROR)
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
	size_t res;
	if (out_size)
		*out_size = 0;
	if (!src || src_size == 0 || !dst || dst_cap == 0)
		return 0;
	res = ZSTD_decompress(dst, dst_cap, src, src_size);
	if (ZSTD_isError(res))
		return 0;
	if (out_size)
		*out_size = res;
	return 1;
}
