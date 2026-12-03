/*
 * OPENFORGE_AUDIO_IMPORT.H
 *
 * Phase 4: WAV (8/16/24-bit PCM) & OGG Vorbis -> Xbox IMA ADPCM importer,
 * 30 Hz lip-sync mouth_data generator, SDL3 live audition, and self-contained
 * CE v609 'snd!' / 'lsnd' tag baker.
 */

#ifndef OPENFORGE_AUDIO_IMPORT_H
#define OPENFORGE_AUDIO_IMPORT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_AUDIO_CLIPS 64
#define OPENFORGE_AUDIO_IMPORT_DIR "OpenForge/audio_imports"

struct openforge_audio_clip
{
	int active;
	char name[64];
	char tag_path[256];
	char source_file[512];
	int is_looping_music;
	int is_stock_tag;         /* 0 = imported WAV/OGG, 1 = stock Xbox/CE/MCC 'snd!' or 'lsnd' */
	uint32_t stock_group_tag; /* 'snd!' or 'lsnd' */
	char stock_source_map[256];
	int sample_rate;
	int channels;
	float gain;
	char subtitle[256];
	int32_t duration_ms;
	uint32_t adpcm_bytes;
	uint32_t mouth_bytes;

	/* Owned runtime buffers (freed on clear / remove) */
	uint8_t *adpcm_data;
	uint8_t *mouth_data;
	int16_t *pcm_preview;
	uint32_t pcm_frames;
	int preview_rate;
	int preview_channels;
};

struct forge_byte_buf;

void openforge_audio_level_reset(void);
int openforge_audio_count(void);
struct openforge_audio_clip const *openforge_audio_get(int idx);
struct openforge_audio_clip *openforge_audio_get_mut(int idx);
int openforge_audio_find_by_name(char const *name);

/* Import from WAV or OGG file on disk, encode Xbox IMA ADPCM + 30 Hz mouth_data */
int openforge_audio_import_file(
	char const *filepath,
	char const *clip_name_opt,
	int is_looping_music,
	char const *subtitle_opt,
	int *out_idx,
	char *err_buf,
	size_t err_sz);

/* Remove clip and stop any active preview */
void openforge_audio_remove(int idx);

/* Scan OpenForge/audio_imports for .wav / .ogg files */
int openforge_audio_scan_import_folder(char out_paths[][512], int max_paths);

/* Add a stock in-game 'snd!' or 'lsnd' tag (dialogue/music/announcer/SFX) into this audio slot */
int openforge_audio_add_stock_tag(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_opt,
	int *out_idx,
	char *err_buf,
	size_t err_sz);

/* Audition a stock 'snd!' or 'lsnd' tag directly via SDL3 audio */
int openforge_audio_audition_stock_tag(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_opt);

/* Audition via SDL3 audio stream (or stop playback) */
int openforge_audio_audition(int idx);
void openforge_audio_stop_audition(void);

/* .ofproj persistence */
void openforge_audio_write_ofproj(FILE *f);
int openforge_audio_parse_ofproj_line(char const *line);

/* Bake all active audio clips into CE v609 'snd!' (and 'lsnd' for music) tags */
int openforge_audio_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char *err_buf,
	size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_AUDIO_IMPORT_H */
