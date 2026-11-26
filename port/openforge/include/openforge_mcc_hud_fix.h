/*
 * OPENFORGE_MCC_HUD_FIX.H
 *
 * Canonical MCC 960p -> Native Halo CE 480p HUD Normalizer.
 * Used identically for:
 *   1) Runtime MCC v13 donor tag imports onto Xbox v5 / CE v609 maps
 *   2) Vanilla CE v609 map baking (wphi, unhi, grhi, hud#, hudg, bitm)
 */

#ifndef OPENFORGE_MCC_HUD_FIX_H
#define OPENFORGE_MCC_HUD_FIX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct of_mcc_hud_runtime_lookup
{
	void const *user;
	uint8_t const *(*get_bitm_base)(void const *user, int32_t tag_handle_or_idx, uint16_t *out_flags, uint16_t *out_w, uint16_t *out_h);
};

/* Normalize one runtime MCC v13 tag definition in memory (wphi/unhi/grhi/hud#/hudg/bitm). */
int of_mcc_hud_normalize_runtime_tag(
	uint32_t group_tag,
	uint8_t *tag_base,
	char const *tag_name_or_null,
	struct of_mcc_hud_runtime_lookup const *lookup);

/* Normalize one baked CE v609 tag definition inside a map buffer (offsets via CE_TAG_BASE_ADDR). */
int of_mcc_hud_normalize_ce_baked_tag(
	uint8_t *map_buf,
	uint32_t map_size,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	uint32_t def_foff,
	char const *tag_name_or_null);

/* Automated unit test (--openforge-mcc-hud-test) verifying exact 960p->480p math, scope mask & idempotency. */
int openforge_mcc_hud_run_self_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_MCC_HUD_FIX_H */
