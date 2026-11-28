/*
 * OPENFORGE_TAG_PREVIEW.H
 *
 * Software 3D model & FX preview rasterizer for the Cross-Map Tag Browser ([F9]).
 * Supports Xbox v5 ('mode'), Custom Edition / Halo PC ('mod2'), MCC v13 ('mod2'),
 * plus animated 3D visualizers for lights, effects, audio, skies, flares & decals.
 */

#ifndef OPENFORGE_TAG_PREVIEW_H
#define OPENFORGE_TAG_PREVIEW_H

#include <stdint.h>
#include "bitmaps/bitmaps.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OF_TAG_PREVIEW_SIZE 128

void openforge_tag_preview_select(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_file,
	uint32_t source_format);

void openforge_tag_preview_clear(void);
struct bitmap_data *openforge_tag_preview_picture(void);
int openforge_tag_preview_has_model(void);
int openforge_tag_preview_is_loading(void);
char const *openforge_tag_preview_kind_label(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_TAG_PREVIEW_H */
