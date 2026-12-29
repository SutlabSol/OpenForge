/*
 * OF_IO_GUARD.H
 * 1:1 mirror of FaberCE's port/shared_forge/sf_io_guard.h.
 * Shared path-traversal, reparse-point, and decompression-bomb guards.
 * Strict C89 (gnu89), -Wall -Wextra clean.
 */

#ifndef OF_IO_GUARD_H
#define OF_IO_GUARD_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_IO_MAX_ENTRY_BYTES   (64u * 1024u * 1024u)
#define OF_IO_MAX_PACK_BYTES    (256u * 1024u * 1024u)
#define OF_IO_MAX_RATIO_DEFAULT 64u
#define OF_IO_MIN_RATIO_FLOOR   (128u * 1024u)

int of_path_is_safe_rel(const char *rel);
int of_path_within_root(const char *root, const char *candidate);
int of_check_decompress_ratio(
	size_t comp_size,
	size_t raw_size,
	size_t max_bytes,
	unsigned max_ratio);
int of_zlib_decompress_bounded(
	const void *src,
	size_t src_size,
	void *dst,
	size_t dst_cap,
	size_t *out_size,
	size_t max_bytes,
	unsigned max_ratio);
int of_zstd_decompress_bounded(
	const void *src,
	size_t src_size,
	void *dst,
	size_t dst_cap,
	size_t *out_size,
	size_t max_bytes,
	unsigned max_ratio);

#ifdef __cplusplus
}
#endif

#endif /* OF_IO_GUARD_H */
