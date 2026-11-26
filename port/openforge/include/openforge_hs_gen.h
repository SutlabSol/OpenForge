/*
 * OPENFORGE_HS_GEN.H
 *
 * Phase 4: Visual Mission Logic -> Clean HaloScript (.hsc) Generator &
 * Self-Contained CE v609 Syntax-Tree Bytecode Compiler (writes hs_syntax_data,
 * hs_scripts, hs_globals, hs_references, and hs_string_constants directly).
 */

#ifndef OPENFORGE_HS_GEN_H
#define OPENFORGE_HS_GEN_H

#include "openforge_mission.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct forge_byte_buf;

/* Generates vanilla HaloScript source from the active mission state.
 * Returns number of bytes written (excluding NUL), or 0 on error. */
size_t openforge_hs_generate_source(
	struct openforge_mission_state const *ms,
	char *out_src,
	size_t out_cap);

/* Checks generated / custom HaloScript against OpenCE denied functions/globals
 * and scenario syntax/script limits. Returns 1 if safe & valid, 0 on error. */
int openforge_hs_validate_source_safety(
	char const *hsc_src,
	int32_t *out_est_nodes,
	int32_t *out_est_scripts,
	int32_t *out_est_globals,
	char *err_buf,
	size_t err_sz);

/* Live syntax node estimate for top-right OpenForge budget HUD */
int32_t openforge_hs_estimated_node_count(void);
char const *openforge_hs_last_error(void);

/* Compile & write hs_syntax_data / hs_scripts / hs_globals / hs_references /
 * hs_string_constants directly into a CE v609 cache buffer. */
int openforge_hs_compile_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	struct openforge_mission_state const *ms,
	char const *hsc_source,
	char *err_buf,
	size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_HS_GEN_H */
