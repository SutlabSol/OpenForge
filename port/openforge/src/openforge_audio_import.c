/*
 * OPENFORGE_AUDIO_IMPORT.C
 *
 * Phase 4: WAV (8/16/24-bit PCM) & OGG Vorbis -> Xbox IMA ADPCM transcoder,
 * 30 Hz RMS lip-sync envelope generator, SDL3 audition player, and self-contained
 * Custom Edition v609 'snd!' / 'lsnd' tag baker.
 */

#include "cseries.h"
#include "sound/sound_definitions.h"
#include "openforge_audio_import.h"
#include "openforge_stock_index.h"
#include "openforge_engine.h"

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_HEADER_ONLY
#include "../../third_party/stb_vorbis/stb_vorbis.c"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int openforge_host_audio_play(int16_t const *pcm, uint32_t frames, int channels, int rate);
extern void openforge_host_audio_stop(void);

#undef fopen
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef fclose
#undef malloc
#undef calloc
#undef realloc
#undef free

extern uint32_t openforge_cb_active_tag_base(void);
#define OF_CE_TAG_BASE openforge_cb_active_tag_base()
#define ADPCM_BLOCK_SAMPLES 64
#define ADPCM_BLOCK_BYTES 36
#define ADPCM_STEP_INDEX_MAX 88

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* Helpers exposed by openforge_cache_builder.c */
extern int openforge_cb_queue_raw_media(uint32_t field_foff, uint8_t const *bytes, uint32_t byte_count, uint32_t alignment);
extern int32_t openforge_cb_out_find_tag(
	struct forge_byte_buf const *out,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	char const *tag_path);
extern int32_t openforge_cb_alloc_custom_tag(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_off,
	uint32_t g0,
	uint32_t g1,
	uint32_t g2,
	char const *tag_name,
	uint32_t def_foff,
	uint32_t *out_handle,
	uint32_t *out_name_addr);
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern int32_t openforge_cb_import_donor_tag_ex(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	uint32_t group_tag,
	char const *tag_path,
	char const *donor_map_path_or_null,
	uint32_t reserve_flags);
extern int openforge_cb_extract_stock_sound_raw(
	char const *map_file_path,
	uint32_t group_tag,
	char const *tag_path,
	uint8_t **out_encoded_data,
	uint32_t *out_encoded_bytes,
	int *out_compression,
	int *out_rate,
	int *out_channels);

#ifdef _WIN32
#include <xtl.h>
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
#endif

static struct openforge_audio_clip s_clips[OPENFORGE_MAX_AUDIO_CLIPS];

/* ---------- endian helpers */

static uint16_t au_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t au_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void au_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void au_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void au_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	au_w32(p, u);
}

static void au_slugify(char const *in, char *out, size_t out_sz)
{
	size_t w = 0, i;
	if (!out || out_sz == 0)
		return;
	for (i = 0; in && in[i] && w + 1 < out_sz; i++)
	{
		unsigned char c = (unsigned char)in[i];
		if (isalnum(c))
			out[w++] = (char)tolower(c);
		else if (w > 0 && out[w - 1] != '_')
			out[w++] = '_';
	}
	while (w > 0 && out[w - 1] == '_')
		w--;
	out[w] = '\0';
	if (w == 0)
		snprintf(out, out_sz, "clip");
}

/* ---------- Xbox IMA ADPCM encoder (matches port/linux/game/custom_edition_sounds.c) */

static int const s_adpcm_step_table[ADPCM_STEP_INDEX_MAX + 1] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
	50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
	253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
	11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767
};

static int const s_adpcm_index_table[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

struct of_adpcm_state
{
	int predictor;
	int step_index;
};

static uint8_t adpcm_encode_nibble(struct of_adpcm_state *state, int sample)
{
	int step = s_adpcm_step_table[state->step_index];
	int diff = sample - state->predictor;
	int change = step >> 3;
	uint8_t nibble = 0;

	if (diff < 0)
	{
		nibble = 8;
		diff = -diff;
	}
	if (diff >= step)
	{
		nibble |= 4;
		diff -= step;
		change += step;
	}
	if (diff >= (step >> 1))
	{
		nibble |= 2;
		diff -= (step >> 1);
		change += (step >> 1);
	}
	if (diff >= (step >> 2))
	{
		nibble |= 1;
		change += (step >> 2);
	}

	state->predictor += (nibble & 8) ? -change : change;
	if (state->predictor < -32768) state->predictor = -32768;
	if (state->predictor > 32767) state->predictor = 32767;
	state->step_index += s_adpcm_index_table[nibble & 7];
	if (state->step_index < 0) state->step_index = 0;
	if (state->step_index > ADPCM_STEP_INDEX_MAX) state->step_index = ADPCM_STEP_INDEX_MAX;
	return nibble;
}

static uint32_t adpcm_encode_xbox(
	int16_t const *samples,
	int32_t frame_count,
	int channels,
	uint8_t **out_buf)
{
	struct of_adpcm_state states[2] = { { 0, 0 }, { 0, 0 } };
	int32_t block_count;
	uint32_t total_bytes;
	uint8_t *buf;
	int32_t bi;

	*out_buf = NULL;
	if (!samples || frame_count <= 0 || (channels != 1 && channels != 2))
		return 0;

	block_count = (frame_count + ADPCM_BLOCK_SAMPLES - 1) / ADPCM_BLOCK_SAMPLES;
	/* sound_check requires at least SOUND_COMPRESSED_BLOCK_SIZE (64) bytes per channel */
	while ((uint32_t)block_count * ADPCM_BLOCK_BYTES * (uint32_t)channels < (uint32_t)(64 * channels))
		block_count++;
	total_bytes = (uint32_t)block_count * ADPCM_BLOCK_BYTES * (uint32_t)channels;
	if (total_bytes > MAXIMUM_SOUND_DATA_SIZE)
		return 0;

	buf = (uint8_t *)calloc(1, total_bytes);
	if (!buf)
		return 0;

	for (bi = 0; bi < block_count; bi++)
	{
		uint8_t *block = buf + (uint32_t)bi * ADPCM_BLOCK_BYTES * (uint32_t)channels;
		uint8_t *nibbles = block + 4 * channels;
		int ch;

		for (ch = 0; ch < channels; ch++)
		{
			struct of_adpcm_state *st = &states[ch];
			uint8_t *hdr = block + ch * 4;
			int grp;

			hdr[0] = (uint8_t)(st->predictor & 0xFF);
			hdr[1] = (uint8_t)((st->predictor >> 8) & 0xFF);
			hdr[2] = (uint8_t)st->step_index;
			hdr[3] = 0;

			for (grp = 0; grp < 8; grp++)
			{
				uint8_t *gbytes = nibbles + (grp * channels + ch) * 4;
				int by;
				for (by = 0; by < 4; by++)
				{
					int32_t f0 = bi * ADPCM_BLOCK_SAMPLES + grp * 8 + by * 2;
					int32_t f1 = f0 + 1;
					int32_t s0 = (f0 < frame_count) ? (int32_t)samples[f0 * channels + ch] : 0;
					int32_t s1 = (f1 < frame_count) ? (int32_t)samples[f1 * channels + ch] : 0;
					uint8_t lo = adpcm_encode_nibble(st, (int)s0);
					uint8_t hi = adpcm_encode_nibble(st, (int)s1);
					gbytes[by] = (uint8_t)(lo | (hi << 4));
				}
			}
		}
	}

	*out_buf = buf;
	return total_bytes;
}

static int16_t adpcm_decode_nibble(struct of_adpcm_state *state, uint8_t nibble)
{
	int step = s_adpcm_step_table[state->step_index];
	int diff = step >> 3;
	if (nibble & 4) diff += step;
	if (nibble & 2) diff += (step >> 1);
	if (nibble & 1) diff += (step >> 2);
	state->predictor += (nibble & 8) ? -diff : diff;
	if (state->predictor < -32768) state->predictor = -32768;
	if (state->predictor > 32767) state->predictor = 32767;
	state->step_index += s_adpcm_index_table[nibble & 7];
	if (state->step_index < 0) state->step_index = 0;
	if (state->step_index > ADPCM_STEP_INDEX_MAX) state->step_index = ADPCM_STEP_INDEX_MAX;
	return (int16_t)state->predictor;
}

static int adpcm_decode_xbox(
	uint8_t const *src,
	uint32_t src_bytes,
	int channels,
	int16_t **out_pcm,
	int32_t *out_frames)
{
	uint32_t blk_bytes;
	int32_t blk_cnt, frames, bi;
	int16_t *pcm;

	*out_pcm = NULL;
	*out_frames = 0;
	if (!src || (channels != 1 && channels != 2))
		return 0;
	blk_bytes = (uint32_t)ADPCM_BLOCK_BYTES * (uint32_t)channels;
	blk_cnt = (int32_t)(src_bytes / blk_bytes);
	if (blk_cnt <= 0)
		return 0;
	frames = blk_cnt * ADPCM_BLOCK_SAMPLES;
	pcm = (int16_t *)calloc((size_t)frames * (size_t)channels, sizeof(int16_t));
	if (!pcm)
		return 0;

	for (bi = 0; bi < blk_cnt; bi++)
	{
		uint8_t const *block = src + (uint32_t)bi * blk_bytes;
		uint8_t const *nibbles = block + 4 * channels;
		int ch;
		for (ch = 0; ch < channels; ch++)
		{
			struct of_adpcm_state st;
			uint8_t const *hdr = block + ch * 4;
			int grp;
			st.predictor = (int16_t)au_r16(hdr + 0);
			st.step_index = (int)hdr[2];
			if (st.step_index < 0) st.step_index = 0;
			if (st.step_index > ADPCM_STEP_INDEX_MAX) st.step_index = ADPCM_STEP_INDEX_MAX;
			for (grp = 0; grp < 8; grp++)
			{
				uint8_t const *gbytes = nibbles + (grp * channels + ch) * 4;
				int by;
				for (by = 0; by < 4; by++)
				{
					uint8_t b = gbytes[by];
					int32_t f0 = bi * ADPCM_BLOCK_SAMPLES + grp * 8 + by * 2;
					pcm[f0 * channels + ch] = adpcm_decode_nibble(&st, b & 0x0Fu);
					pcm[(f0 + 1) * channels + ch] = adpcm_decode_nibble(&st, (b >> 4) & 0x0Fu);
				}
			}
		}
	}

	*out_pcm = pcm;
	*out_frames = frames;
	return 1;
}

static int resolve_stock_sound_map_file(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_or_null,
	char *out_path,
	size_t out_sz)
{
	int idx;
	struct openforge_stock_entry const *e;
	if (!out_path || out_sz == 0)
		return 0;
	out_path[0] = '\0';
	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
	idx = openforge_stock_index_find_in_map(group_tag, tag_path, source_map_or_null);
	if (idx >= 0)
	{
		e = openforge_stock_index_get(idx);
		if (e && e->source_file[0])
		{
			snprintf(out_path, out_sz, "%s", e->source_file);
			return 1;
		}
	}
	if (source_map_or_null && source_map_or_null[0])
	{
		static char const *const dirs[3] = { "maps", "build/windows/maps", "custom_maps" };
		int d;
		for (d = 0; d < 3; d++)
		{
			FILE *tf;
			snprintf(out_path, out_sz, "%s/%s.map", dirs[d], source_map_or_null);
			tf = fopen(out_path, "rb");
			if (tf) { fclose(tf); return 1; }
		}
	}
	return 0;
}

static int decode_stock_sound_to_pcm(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_or_null,
	int16_t **out_pcm,
	int32_t *out_frames,
	int *out_ch,
	int *out_rate)
{
	char map_file[512];
	uint8_t *raw = NULL;
	uint32_t raw_sz = 0;
	int comp = 0, rate = 22050, ch = 1;
	int ok = 0;

	*out_pcm = NULL;
	*out_frames = 0;
	if (!resolve_stock_sound_map_file(group_tag, tag_path, source_map_or_null, map_file, sizeof(map_file)))
		return 0;
	if (!openforge_cb_extract_stock_sound_raw(map_file, group_tag, tag_path, &raw, &raw_sz, &comp, &rate, &ch))
		return 0;
	if (ch < 1 || ch > 8 || rate < 4000 || rate > 192000)
	{
		free(raw);
		return 0;
	}

	if (comp == 1)
	{
		if (ch <= 2)
			ok = adpcm_decode_xbox(raw, raw_sz, ch, out_pcm, out_frames);
	}
	else if (comp == 0 && raw_sz >= 2u * (uint32_t)ch)
	{
		int32_t frames = (int32_t)(raw_sz / (2u * (uint32_t)ch));
		int16_t *pcm = (int16_t *)malloc((size_t)frames * (size_t)ch * sizeof(int16_t));
		if (pcm)
		{
			memcpy(pcm, raw, (size_t)frames * (size_t)ch * sizeof(int16_t));
			*out_pcm = pcm;
			*out_frames = frames;
			ok = 1;
		}
	}
	else if (comp == 3)
	{
		int ogg_ch = ch, ogg_rate = rate;
		int ogg_frames = stb_vorbis_decode_memory(raw, (int)raw_sz, &ogg_ch, &ogg_rate, out_pcm);
		if (ogg_frames > 0 && *out_pcm && ogg_ch >= 1 && ogg_ch <= 8 && ogg_rate >= 4000 && ogg_rate <= 192000)
		{
			*out_frames = (int32_t)ogg_frames;
			ch = ogg_ch;
			rate = ogg_rate;
			ok = 1;
		}
		else if (*out_pcm)
		{
			free(*out_pcm);
			*out_pcm = NULL;
		}
	}

	free(raw);
	if (ok)
	{
		*out_ch = ch;
		*out_rate = rate;
	}
	return ok;
}

/* ---------- WAV & OGG decoding */

static int decode_wav_bytes(
	uint8_t const *file_data,
	size_t file_size,
	int16_t **out_pcm,
	int32_t *out_frames,
	int *out_channels,
	int *out_rate,
	char *err_buf,
	size_t err_sz)
{
	size_t pos = 12;
	int fmt_found = 0, data_found = 0;
	uint16_t audio_fmt = 0, sub_fmt = 0, eff_fmt = 0, channels = 0, bits = 0;
	uint32_t sample_rate = 0, data_off = 0, data_sz = 0;

	*out_pcm = NULL;
	*out_frames = 0;
	if (!file_data || file_size < 44 ||
		memcmp(file_data, "RIFF", 4) != 0 || memcmp(file_data + 8, "WAVE", 4) != 0)
	{
		snprintf(err_buf, err_sz, "not a RIFF/WAVE file");
		return 0;
	}

	while (pos + 8 <= file_size)
	{
		uint32_t chunk_sz = au_r32(file_data + pos + 4);
		uint64_t avail = (uint64_t)(file_size - (pos + 8));
		uint64_t step;
		if (memcmp(file_data + pos, "fmt ", 4) == 0 && chunk_sz >= 16 && avail >= 16)
		{
			audio_fmt = au_r16(file_data + pos + 8);
			channels = au_r16(file_data + pos + 10);
			sample_rate = au_r32(file_data + pos + 12);
			bits = au_r16(file_data + pos + 22);
			if (chunk_sz >= 40 && avail >= 40)
				sub_fmt = au_r16(file_data + pos + 8 + 24);
			fmt_found = 1;
		}
		else if (memcmp(file_data + pos, "data", 4) == 0)
		{
			data_off = (uint32_t)(pos + 8);
			data_sz = ((uint64_t)chunk_sz > avail) ? (uint32_t)avail : chunk_sz;
			data_found = 1;
		}
		step = 8u + (uint64_t)chunk_sz + (uint64_t)(chunk_sz & 1u);
		if (step > (uint64_t)(file_size - pos))
			break;
		pos += (size_t)step;
	}

	eff_fmt = (audio_fmt == 0xFFFEu && sub_fmt != 0u) ? sub_fmt : audio_fmt;
	if (!fmt_found || !data_found || (channels != 1 && channels != 2) ||
		!((eff_fmt == 1u && (bits == 8 || bits == 16 || bits == 24)) ||
		  (eff_fmt == 3u && bits == 32)) ||
		sample_rate < 4000 || sample_rate > 192000)
	{
		snprintf(err_buf, err_sz, "unsupported WAV format (need PCM 8/16/24-bit or float32 mono/stereo)");
		return 0;
	}

	{
		uint32_t frame_bytes = (uint32_t)channels * (bits / 8u);
		int32_t frames = (int32_t)(data_sz / frame_bytes);
		int16_t *pcm;
		int32_t i;

		if (frames <= 0 || frames > 0x1000000L)
		{
			snprintf(err_buf, err_sz, "invalid WAV frame count");
			return 0;
		}
		pcm = (int16_t *)malloc((size_t)frames * channels * sizeof(int16_t));
		if (!pcm)
			return 0;

		for (i = 0; i < frames; i++)
		{
			int c;
			for (c = 0; c < (int)channels; c++)
			{
				uint8_t const *s = file_data + data_off + (uint32_t)i * frame_bytes + (uint32_t)c * (bits / 8u);
				int16_t sample = 0;
				if (eff_fmt == 3u && bits == 32)
				{
					uint32_t raw_u = au_r32(s);
					float fv;
					int32_t scaled;
					memcpy(&fv, &raw_u, sizeof(fv));
					if (fv < -1.0f) fv = -1.0f;
					else if (fv > 1.0f) fv = 1.0f;
					else if (!(fv >= -1.0f && fv <= 1.0f)) fv = 0.0f;
					scaled = (int32_t)(fv * 32767.0f);
					if (scaled < -32768) scaled = -32768;
					if (scaled > 32767) scaled = 32767;
					sample = (int16_t)scaled;
				}
				else if (bits == 8)
				{
					sample = (int16_t)(((int)s[0] - 128) << 8);
				}
				else if (bits == 16)
				{
					sample = (int16_t)au_r16(s);
				}
				else if (bits == 24)
				{
					int32_t v = (int32_t)s[0] | ((int32_t)s[1] << 8) | ((int32_t)(int8_t)s[2] << 16);
					sample = (int16_t)(v >> 8);
				}
				pcm[i * channels + c] = sample;
			}
		}
		*out_pcm = pcm;
		*out_frames = frames;
		*out_channels = (int)channels;
		*out_rate = (int)sample_rate;
	}
	return 1;
}

static int16_t *resample_linear(
	int16_t const *in_pcm,
	int32_t in_frames,
	int in_ch,
	int in_rate,
	int target_ch,
	int target_rate,
	int32_t *out_frames)
{
	int32_t nframes;
	int16_t *dst;
	int32_t i;
	double ratio;

	*out_frames = 0;
	if (!in_pcm || in_frames <= 0 || in_ch <= 0 || in_ch > 8 ||
		(target_ch != 1 && target_ch != 2) || in_rate <= 0 || target_rate <= 0)
		return NULL;

	ratio = (double)target_rate / (double)in_rate;
	{
		double exact_frames = (double)in_frames * ratio;
		uint64_t est_adpcm;
		if (exact_frames < 64.0) exact_frames = 64.0;
		if (exact_frames > (double)0x400000) return NULL;
		nframes = (int32_t)exact_frames;
		est_adpcm = ((uint64_t)(nframes + 63) / 64u) * 36u * (uint64_t)target_ch;
		if (est_adpcm > (uint64_t)MAXIMUM_SOUND_DATA_SIZE)
			return NULL;
	}

	dst = (int16_t *)calloc((size_t)nframes * (size_t)target_ch, sizeof(int16_t));
	if (!dst)
		return NULL;

	for (i = 0; i < nframes; i++)
	{
		double src_pos = ((double)i * (double)in_rate) / (double)target_rate;
		int32_t i0 = (int32_t)src_pos;
		int32_t i1 = i0 + 1;
		double frac = src_pos - (double)i0;
		if (i0 >= in_frames)
			continue; /* Zero-padded tail beyond source duration */
		if (i1 >= in_frames) i1 = in_frames - 1;

		if (target_ch == 1)
		{
			int c;
			double v0 = 0.0, v1 = 0.0, val;
			for (c = 0; c < in_ch; c++)
			{
				v0 += (double)in_pcm[i0 * in_ch + c];
				v1 += (double)in_pcm[i1 * in_ch + c];
			}
			v0 /= (double)in_ch;
			v1 /= (double)in_ch;
			val = v0 + (v1 - v0) * frac;
			if (val < -32768.0) val = -32768.0;
			if (val > 32767.0) val = 32767.0;
			dst[i] = (int16_t)val;
		}
		else
		{
			int c;
			for (c = 0; c < 2; c++)
			{
				int sc = (in_ch >= 2) ? c : 0;
				double v0 = (double)in_pcm[i0 * in_ch + sc];
				double v1 = (double)in_pcm[i1 * in_ch + sc];
				double val = v0 + (v1 - v0) * frac;
				if (val < -32768.0) val = -32768.0;
				if (val > 32767.0) val = 32767.0;
				dst[i * 2 + c] = (int16_t)val;
			}
		}
	}

	*out_frames = nframes;
	return dst;
}

static uint32_t build_mouth_data_30hz(
	int16_t const *pcm,
	int32_t frames,
	int channels,
	int rate,
	uint8_t **out_mouth)
{
	int samples_per_mouth;
	uint32_t count, i;
	uint8_t *mouth;
	double max_rms = 1.0;
	double *rms_vals;

	*out_mouth = NULL;
	if (!pcm || frames <= 0 || rate <= 0)
		return 0;

	samples_per_mouth = rate / SOUND_MOUTH_SAMPLES_PER_SECOND;
	if (samples_per_mouth < 1)
		samples_per_mouth = 1;
	count = (uint32_t)((frames + samples_per_mouth - 1) / samples_per_mouth);
	if (count > MAXIMUM_SOUND_MOUTH_DATA_SIZE)
		count = MAXIMUM_SOUND_MOUTH_DATA_SIZE;
	if (count == 0)
		count = 1;

	rms_vals = (double *)calloc(count, sizeof(double));
	mouth = (uint8_t *)calloc(count, 1);
	if (!rms_vals || !mouth)
	{
		free(rms_vals);
		free(mouth);
		return 0;
	}

	for (i = 0; i < count; i++)
	{
		int32_t start = (int32_t)i * samples_per_mouth;
		int32_t end = start + samples_per_mouth;
		double sum_sq = 0.0;
		int32_t k, n = 0;
		if (end > frames) end = frames;
		for (k = start; k < end; k++)
		{
			double s = (channels == 2)
				? 0.5 * ((double)pcm[k * 2] + (double)pcm[k * 2 + 1])
				: (double)pcm[k];
			sum_sq += s * s;
			n++;
		}
		rms_vals[i] = (n > 0) ? sqrt(sum_sq / (double)n) : 0.0;
		if (rms_vals[i] > max_rms)
			max_rms = rms_vals[i];
	}

	for (i = 0; i < count; i++)
	{
		int q = (int)((rms_vals[i] / max_rms) * 255.0 + 0.5);
		if (q < 0) q = 0;
		if (q > 255) q = 255;
		mouth[i] = (uint8_t)q;
	}
	free(rms_vals);
	*out_mouth = mouth;
	return count;
}

/* ---------- Clip State API */

static void free_clip_buffers(struct openforge_audio_clip *c)
{
	if (!c) return;
	if (c->adpcm_data) free(c->adpcm_data);
	if (c->mouth_data) free(c->mouth_data);
	if (c->pcm_preview) free(c->pcm_preview);
	c->adpcm_data = NULL;
	c->mouth_data = NULL;
	c->pcm_preview = NULL;
	c->adpcm_bytes = 0;
	c->mouth_bytes = 0;
	c->pcm_frames = 0;
}

void openforge_audio_level_reset(void)
{
	int i;
	openforge_audio_stop_audition();
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		free_clip_buffers(&s_clips[i]);
		memset(&s_clips[i], 0, sizeof(s_clips[i]));
	}
}

int openforge_audio_count(void)
{
	int i, n = 0;
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		if (s_clips[i].active)
			n++;
	}
	return n;
}

struct openforge_audio_clip const *openforge_audio_get(int idx)
{
	if (idx < 0 || idx >= OPENFORGE_MAX_AUDIO_CLIPS || !s_clips[idx].active)
		return NULL;
	return &s_clips[idx];
}

struct openforge_audio_clip *openforge_audio_get_mut(int idx)
{
	if (idx < 0 || idx >= OPENFORGE_MAX_AUDIO_CLIPS || !s_clips[idx].active)
		return NULL;
	return &s_clips[idx];
}

int openforge_audio_find_by_name(char const *name)
{
	int i;
	if (!name || !name[0])
		return -1;
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		if (s_clips[i].active &&
			(_stricmp(s_clips[i].name, name) == 0 || _stricmp(s_clips[i].tag_path, name) == 0))
		{
			return i;
		}
	}
	return -1;
}

int openforge_audio_import_file(
	char const *filepath,
	char const *clip_name_opt,
	int is_looping_music,
	char const *subtitle_opt,
	int *out_idx,
	char *err_buf,
	size_t err_sz)
{
	FILE *f;
	long fsz;
	uint8_t *raw = NULL;
	int16_t *dec_pcm = NULL;
	int32_t dec_frames = 0;
	int dec_ch = 0, dec_rate = 0;
	int16_t *res_pcm = NULL;
	int32_t res_frames = 0;
	int target_ch, target_rate;
	uint8_t *adpcm = NULL, *mouth = NULL;
	uint32_t adpcm_bytes = 0, mouth_bytes = 0;
	int slot = -1, i;
	char base_name[64];
	char slug[64];

	if (out_idx) *out_idx = -1;
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!filepath || !filepath[0])
	{
		if (err_buf) snprintf(err_buf, err_sz, "missing audio file path");
		return 0;
	}

	/* Derive clean clip name */
	{
		char const *s1 = strrchr(filepath, '\\');
		char const *s2 = strrchr(filepath, '/');
		char const *leaf = (s1 && s2) ? ((s1 > s2) ? s1 + 1 : s2 + 1) : (s1 ? s1 + 1 : (s2 ? s2 + 1 : filepath));
		char *dot;
		snprintf(base_name, sizeof(base_name), "%s",
			(clip_name_opt && clip_name_opt[0]) ? clip_name_opt : leaf);
		dot = strrchr(base_name, '.');
		if (!clip_name_opt && dot)
			*dot = '\0';
	}
	au_slugify(base_name, slug, sizeof(slug));

	/* Replace existing clip with same name or find free slot */
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		if (s_clips[i].active && _stricmp(s_clips[i].name, slug) == 0)
		{
			slot = i;
			break;
		}
		if (!s_clips[i].active && slot < 0)
			slot = i;
	}
	if (slot < 0)
	{
		if (err_buf) snprintf(err_buf, err_sz, "maximum %d audio clips reached", OPENFORGE_MAX_AUDIO_CLIPS);
		return 0;
	}

	f = fopen(filepath, "rb");
	if (!f)
	{
		if (err_buf) snprintf(err_buf, err_sz, "cannot open %s", filepath);
		return 0;
	}
	if (fseek(f, 0, SEEK_END) != 0 || (fsz = ftell(f)) <= 0 || fsz > 64L * 1024L * 1024L ||
		fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		if (err_buf) snprintf(err_buf, err_sz, "invalid audio file size");
		return 0;
	}
	raw = (uint8_t *)malloc((size_t)fsz);
	if (!raw || fread(raw, 1, (size_t)fsz, f) != (size_t)fsz)
	{
		free(raw);
		fclose(f);
		if (err_buf) snprintf(err_buf, err_sz, "failed reading %s", filepath);
		return 0;
	}
	fclose(f);

	if ((size_t)fsz >= 4 && memcmp(raw, "OggS", 4) == 0)
	{
		int ogg_frames = stb_vorbis_decode_memory(raw, (int)fsz, &dec_ch, &dec_rate, &dec_pcm);
		if (ogg_frames <= 0 || !dec_pcm)
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "stb_vorbis failed decoding OGG");
			return 0;
		}
		dec_frames = (int32_t)ogg_frames;
	}
	else
	{
		char wav_err[128] = "";
		if (!decode_wav_bytes(raw, (size_t)fsz, &dec_pcm, &dec_frames, &dec_ch, &dec_rate, wav_err, sizeof(wav_err)))
		{
			free(raw);
			if (err_buf) snprintf(err_buf, err_sz, "%s", wav_err);
			return 0;
		}
	}
	free(raw);
	if (dec_ch < 1 || dec_ch > 8 || dec_rate < 4000 || dec_rate > 192000)
	{
		free(dec_pcm);
		if (err_buf) snprintf(err_buf, err_sz, "unsupported audio channels or sample rate (%dch @ %d Hz)", dec_ch, dec_rate);
		return 0;
	}

	target_ch = is_looping_music ? ((dec_ch >= 2) ? 2 : 1) : 1;
	target_rate = (is_looping_music && target_ch == 2 && dec_rate >= 32000) ? 44100 : 22050;
	res_pcm = resample_linear(dec_pcm, dec_frames, dec_ch, dec_rate, target_ch, target_rate, &res_frames);
	free(dec_pcm);
	if (!res_pcm)
	{
		if (err_buf) snprintf(err_buf, err_sz, "audio resample failed");
		return 0;
	}

	adpcm_bytes = adpcm_encode_xbox(res_pcm, res_frames, target_ch, &adpcm);
	if (adpcm_bytes == 0 || !adpcm)
	{
		free(res_pcm);
		if (err_buf) snprintf(err_buf, err_sz, "ADPCM encode failed (exceeds 4 MB sound cap)");
		return 0;
	}

	mouth_bytes = is_looping_music ? 0u : build_mouth_data_30hz(res_pcm, res_frames, target_ch, target_rate, &mouth);

	free_clip_buffers(&s_clips[slot]);
	memset(&s_clips[slot], 0, sizeof(s_clips[slot]));
	s_clips[slot].active = 1;
	snprintf(s_clips[slot].name, sizeof(s_clips[slot].name), "%s", slug);
	snprintf(s_clips[slot].tag_path, sizeof(s_clips[slot].tag_path),
		"openforge\\audio\\%s", slug);
	snprintf(s_clips[slot].source_file, sizeof(s_clips[slot].source_file), "%s", filepath);
	s_clips[slot].is_looping_music = is_looping_music ? 1 : 0;
	s_clips[slot].sample_rate = target_rate;
	s_clips[slot].channels = target_ch;
	s_clips[slot].gain = 1.0f;
	if (subtitle_opt && subtitle_opt[0])
		snprintf(s_clips[slot].subtitle, sizeof(s_clips[slot].subtitle), "%s", subtitle_opt);
	s_clips[slot].duration_ms = (int32_t)(((double)res_frames * 1000.0) / (double)target_rate);
	s_clips[slot].adpcm_bytes = adpcm_bytes;
	s_clips[slot].mouth_bytes = mouth_bytes;
	s_clips[slot].adpcm_data = adpcm;
	s_clips[slot].mouth_data = mouth;
	s_clips[slot].pcm_preview = res_pcm;
	s_clips[slot].pcm_frames = (uint32_t)res_frames;
	s_clips[slot].preview_rate = target_rate;
	s_clips[slot].preview_channels = target_ch;

	if (out_idx) *out_idx = slot;
	return 1;
}

int openforge_audio_add_stock_tag(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_or_null,
	int *out_idx,
	char *err_buf,
	size_t err_sz)
{
	char const *slash;
	char base[64], slug[64];
	int i, slot = -1;
	int16_t *pcm = NULL;
	int32_t frames = 0;
	int ch = 1, rate = 22050;

	if (out_idx) *out_idx = -1;
	if (err_buf && err_sz > 0) err_buf[0] = '\0';
	if (!tag_path || !tag_path[0])
	{
		if (err_buf) snprintf(err_buf, err_sz, "missing stock tag path");
		return 0;
	}
	if (group_tag != 'snd!' && group_tag != 'lsnd')
		group_tag = 'snd!';

	slash = strrchr(tag_path, '\\');
	if (!slash) slash = strrchr(tag_path, '/');
	snprintf(base, sizeof(base), "%s", slash ? slash + 1 : tag_path);
	au_slugify(base, slug, sizeof(slug));

	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		if (s_clips[i].active &&
			(_stricmp(s_clips[i].name, slug) == 0 || _stricmp(s_clips[i].tag_path, tag_path) == 0))
		{
			slot = i;
			break;
		}
		if (!s_clips[i].active && slot < 0)
			slot = i;
	}
	if (slot < 0)
	{
		if (err_buf) snprintf(err_buf, err_sz, "maximum %d audio clips reached", OPENFORGE_MAX_AUDIO_CLIPS);
		return 0;
	}

	decode_stock_sound_to_pcm(group_tag, tag_path, source_map_or_null, &pcm, &frames, &ch, &rate);

	free_clip_buffers(&s_clips[slot]);
	memset(&s_clips[slot], 0, sizeof(s_clips[slot]));
	s_clips[slot].active = 1;
	s_clips[slot].is_stock_tag = 1;
	s_clips[slot].stock_group_tag = group_tag;
	s_clips[slot].is_looping_music = (group_tag == 'lsnd') ? 1 : 0;
	snprintf(s_clips[slot].name, sizeof(s_clips[slot].name), "%s", slug);
	snprintf(s_clips[slot].tag_path, sizeof(s_clips[slot].tag_path), "%s", tag_path);
	if (source_map_or_null && source_map_or_null[0])
		snprintf(s_clips[slot].stock_source_map, sizeof(s_clips[slot].stock_source_map), "%s", source_map_or_null);
	s_clips[slot].sample_rate = rate;
	s_clips[slot].channels = ch;
	s_clips[slot].gain = 1.0f;
	if (pcm && frames > 0)
	{
		s_clips[slot].pcm_preview = pcm;
		s_clips[slot].pcm_frames = (uint32_t)frames;
		s_clips[slot].preview_rate = rate;
		s_clips[slot].preview_channels = ch;
		s_clips[slot].duration_ms = (rate > 0) ? (int32_t)(((double)frames * 1000.0) / (double)rate) : 2000;
	}
	else
	{
		s_clips[slot].duration_ms = 2000;
	}

	if (out_idx) *out_idx = slot;
	return 1;
}

int openforge_audio_audition_stock_tag(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_map_or_null)
{
	int16_t *pcm = NULL;
	int32_t frames = 0;
	int ch = 1, rate = 22050, ok;
	if (!decode_stock_sound_to_pcm(group_tag, tag_path, source_map_or_null, &pcm, &frames, &ch, &rate))
		return 0;
	ok = openforge_host_audio_play(pcm, (uint32_t)frames, ch, rate);
	free(pcm);
	return ok;
}

void openforge_audio_remove(int idx)
{
	if (idx < 0 || idx >= OPENFORGE_MAX_AUDIO_CLIPS)
		return;
	free_clip_buffers(&s_clips[idx]);
	memset(&s_clips[idx], 0, sizeof(s_clips[idx]));
}

int openforge_audio_scan_import_folder(char out_paths[][512], int max_paths)
{
	int count = 0;
#ifdef _WIN32
	static char const *const patterns[2] = {
		"OpenForge\\audio_imports\\*.wav",
		"OpenForge\\audio_imports\\*.ogg"
	};
	int p;
	CreateDirectoryA("OpenForge", NULL);
	CreateDirectoryA("OpenForge\\audio_imports", NULL);
	for (p = 0; p < 2 && count < max_paths; p++)
	{
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA(patterns[p], &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				{
					snprintf(out_paths[count++], 512, "%s/%s",
						OPENFORGE_AUDIO_IMPORT_DIR, fd.cFileName);
				}
			} while (count < max_paths && FindNextFileA(h, &fd));
			FindClose(h);
		}
	}
#else
	(void)out_paths;
	(void)max_paths;
#endif
	return count;
}

/* ---------- SDL3 Audition Playback */

void openforge_audio_stop_audition(void)
{
	openforge_host_audio_stop();
}

int openforge_audio_audition(int idx)
{
	struct openforge_audio_clip *c = openforge_audio_get_mut(idx);
	if (!c)
		return 0;
	if (c->pcm_preview && c->pcm_frames > 0)
		return openforge_host_audio_play(c->pcm_preview, c->pcm_frames, c->preview_channels, c->preview_rate);
	if (c->is_stock_tag)
		return openforge_audio_audition_stock_tag(
			c->stock_group_tag ? c->stock_group_tag : (c->is_looping_music ? 'lsnd' : 'snd!'),
			c->tag_path,
			c->stock_source_map[0] ? c->stock_source_map : NULL);
	return 0;
}

/* ---------- .ofproj persistence */

void openforge_audio_write_ofproj(FILE *f)
{
	int i;
	if (!f) return;
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		struct openforge_audio_clip const *c = &s_clips[i];
		if (!c->active)
			continue;
		if (c->is_stock_tag)
		{
			uint32_t g = c->stock_group_tag ? c->stock_group_tag : (c->is_looping_music ? 'lsnd' : 'snd!');
			fprintf(f, "AUDIO_STOCK|%s|%c%c%c%c|%s|%s|%.3f\n",
				c->name,
				(char)((g >> 24) & 0xFF), (char)((g >> 16) & 0xFF), (char)((g >> 8) & 0xFF), (char)(g & 0xFF),
				c->stock_source_map, c->tag_path, c->gain);
		}
		else
		{
			fprintf(f, "AUDIO_CLIP|%s|%d|%.3f|%s|%s\n",
				c->name, c->is_looping_music, c->gain,
				c->source_file, c->subtitle);
		}
	}
}

int openforge_audio_parse_ofproj_line(char const *line)
{
	char copy[1024];
	char *p1, *p2, *p3, *p4, *p5;
	int is_loop = 0, idx = -1;
	float gain = 1.0f;
	char err[128];

	if (!line)
		return 0;
	if (strncmp(line, "AUDIO_STOCK|", 12) == 0)
	{
		uint32_t grp = 'snd!';
		snprintf(copy, sizeof(copy), "%s", line + 12);
		p1 = copy;
		p2 = strchr(p1, '|'); if (!p2) return 1; *p2++ = '\0';
		p3 = strchr(p2, '|'); if (!p3) return 1; *p3++ = '\0';
		p4 = strchr(p3, '|'); if (!p4) return 1; *p4++ = '\0';
		p5 = strchr(p4, '|'); if (p5) *p5++ = '\0';
		if (strlen(p2) == 4)
			grp = ((uint32_t)(uint8_t)p2[0] << 24) | ((uint32_t)(uint8_t)p2[1] << 16) | ((uint32_t)(uint8_t)p2[2] << 8) | (uint32_t)(uint8_t)p2[3];
		gain = p5 ? (float)atof(p5) : 1.0f;
		if (gain <= 0.0f) gain = 1.0f;
		if (openforge_audio_add_stock_tag(grp, p4, p3[0] ? p3 : NULL, &idx, err, sizeof(err)) && idx >= 0)
		{
			if (p1[0]) snprintf(s_clips[idx].name, sizeof(s_clips[idx].name), "%s", p1);
			s_clips[idx].gain = gain;
		}
		return 1;
	}
	if (strncmp(line, "AUDIO_CLIP|", 11) != 0)
		return 0;
	snprintf(copy, sizeof(copy), "%s", line + 11);
	p1 = copy;
	p2 = strchr(p1, '|'); if (!p2) return 1; *p2++ = '\0';
	p3 = strchr(p2, '|'); if (!p3) return 1; *p3++ = '\0';
	p4 = strchr(p3, '|'); if (!p4) return 1; *p4++ = '\0';
	p5 = strchr(p4, '|'); if (p5) *p5++ = '\0';
	is_loop = atoi(p2);
	gain = (float)atof(p3);
	if (gain <= 0.0f) gain = 1.0f;
	if (openforge_audio_import_file(p4, p1, is_loop, p5 ? p5 : "", &idx, err, sizeof(err)) && idx >= 0)
		s_clips[idx].gain = gain;
	return 1;
}

/* ---------- Vanilla CE v609 'snd!' & 'lsnd' Tag Baker */

int openforge_audio_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char *err_buf,
	size_t err_sz)
{
	uint32_t tag_data_offset;
	int i;
	if (!out || !out->data || !io_tag_data_offset)
		return 0;
	tag_data_offset = *io_tag_data_offset;
	for (i = 0; i < OPENFORGE_MAX_AUDIO_CLIPS; i++)
	{
		struct openforge_audio_clip *c = &s_clips[i];
		uint32_t snd_foff, pr_foff, pm_foff, mouth_foff = 0;
		uint32_t snd_handle = 0xFFFFFFFFu, snd_naddr = 0;
		int32_t snd_idx;

		if (!c->active)
			continue;

		if (c->is_stock_tag)
		{
			uint32_t grp = c->stock_group_tag ? c->stock_group_tag : (c->is_looping_music ? 'lsnd' : 'snd!');
			if (openforge_cb_out_find_tag(out, tag_data_offset, grp, c->tag_path) < 0)
			{
				char map_file[512];
				char const *donor_src = c->stock_source_map[0] ? c->stock_source_map : NULL;
				if (resolve_stock_sound_map_file(grp, c->tag_path, donor_src, map_file, sizeof(map_file)))
					donor_src = map_file;
				openforge_cb_import_donor_tag_ex(
					out, io_tag_data_offset, scnr_off, grp, c->tag_path,
					donor_src, 0u);
				tag_data_offset = *io_tag_data_offset;
			}
			continue;
		}

		/* Lazy reload if buffers were purged (copy strings before re-import frees s_clips[i]) */
		if (!c->adpcm_data && c->source_file[0])
		{
			char src_copy[512];
			char name_copy[64];
			char sub_copy[256];
			float saved_gain = c->gain;
			int saved_loop = c->is_looping_music;
			char tmp_err[128];
			int re_idx = -1;
			snprintf(src_copy, sizeof(src_copy), "%s", c->source_file);
			snprintf(name_copy, sizeof(name_copy), "%s", c->name);
			snprintf(sub_copy, sizeof(sub_copy), "%s", c->subtitle);
			if (openforge_audio_import_file(src_copy, name_copy, saved_loop, sub_copy,
					&re_idx, tmp_err, sizeof(tmp_err)) && re_idx >= 0)
			{
				s_clips[re_idx].gain = saved_gain;
			}
			c = &s_clips[i];
		}
		if (!c->adpcm_data || c->adpcm_bytes == 0)
			continue;

		snd_idx = openforge_cb_out_find_tag(out, tag_data_offset, 'snd!', c->tag_path);
		if (snd_idx >= 0)
			continue;

		snd_foff = openforge_cb_buf_alloc(out, (uint32_t)sizeof(struct sound_definition), 4u);
		pr_foff = openforge_cb_buf_alloc(out, (uint32_t)sizeof(struct sound_pitch_range), 4u);
		pm_foff = openforge_cb_buf_alloc(out, (uint32_t)sizeof(struct sound_permutation), 4u);
		if (c->mouth_data && c->mouth_bytes > 0)
			mouth_foff = openforge_cb_buf_alloc(out, c->mouth_bytes, 4u);

		if (!snd_foff || !pr_foff || !pm_foff || !out->data)
		{
			if (err_buf) snprintf(err_buf, err_sz, "out of space allocating sound tag %s", c->name);
			return 0;
		}

		snd_idx = openforge_cb_alloc_custom_tag(
			out, tag_data_offset, scnr_off,
			'snd!', 0xFFFFFFFFu, 0xFFFFFFFFu,
			c->tag_path, snd_foff, &snd_handle, &snd_naddr);
		if (snd_idx < 0 || snd_handle == 0xFFFFFFFFu)
		{
			if (err_buf) snprintf(err_buf, err_sz, "cannot register tag_instance for %s", c->tag_path);
			return 0;
		}

		/* Populate sound_definition */
		{
			uint8_t *sd = out->data + snd_foff;
			memset(sd, 0, sizeof(struct sound_definition));
			au_w16(sd + offsetof(struct sound_definition, sound_class),
				c->is_looping_music ? 32 : 44); /* music : valid non-looping class */
			au_w16(sd + offsetof(struct sound_definition, sample_rate),
				(c->sample_rate >= 32000) ? 1 : 0);
			au_wf32(sd + offsetof(struct sound_definition, minimum_distance), 2.0f);
			au_wf32(sd + offsetof(struct sound_definition, maximum_distance), 40.0f);
			au_wf32(sd + offsetof(struct sound_definition, random_pitch_bounds), 1.0f);
			au_wf32(sd + offsetof(struct sound_definition, random_pitch_bounds) + 4u, 1.0f);
			au_wf32(sd + offsetof(struct sound_definition, gain_modifier), c->gain > 0.0f ? c->gain : 1.0f);
			au_w16(sd + offsetof(struct sound_definition, encoding),
				(c->channels == 2) ? 1 : 0);
			au_w16(sd + offsetof(struct sound_definition, compression), 1); /* Xbox IMA ADPCM */
			au_w32(sd + offsetof(struct sound_definition, promotion_sound) + 0x00u, 'snd!');
			au_w32(sd + offsetof(struct sound_definition, promotion_sound) + 0x0Cu, 0xFFFFFFFFu);
			au_w32(sd + offsetof(struct sound_definition, longest_permutation_length), (uint32_t)c->duration_ms);
			au_w32(sd + offsetof(struct sound_definition, scripting_time), 0xFFFFFFFFu);
			au_w32(sd + offsetof(struct sound_definition, scripting_sound_index), 0xFFFFFFFFu);
			au_w32(sd + offsetof(struct sound_definition, pitch_ranges) + 0x00u, 1u);
			au_w32(sd + offsetof(struct sound_definition, pitch_ranges) + 0x04u,
				OF_CE_TAG_BASE + (pr_foff - tag_data_offset));
		}

		/* Populate sound_pitch_range */
		{
			uint8_t *pr = out->data + pr_foff;
			memset(pr, 0, sizeof(struct sound_pitch_range));
			snprintf((char *)pr, 32, "default");
			au_wf32(pr + offsetof(struct sound_pitch_range, natural_pitch), 1.0f);
			au_wf32(pr + offsetof(struct sound_pitch_range, bend_bounds), 1.0f);
			au_wf32(pr + offsetof(struct sound_pitch_range, bend_bounds) + 4u, 1.0f);
			au_w16(pr + offsetof(struct sound_pitch_range, actual_permutation_count), 1);
			au_wf32(pr + offsetof(struct sound_pitch_range, playback_rate), 1.0f);
			au_w16(pr + offsetof(struct sound_pitch_range, previous_permutation_index), 0xFFFFu);
			au_w16(pr + offsetof(struct sound_pitch_range, forced_permutation_index), 0xFFFFu);
			au_w32(pr + offsetof(struct sound_pitch_range, permutations) + 0x00u, 1u);
			au_w32(pr + offsetof(struct sound_pitch_range, permutations) + 0x04u,
				OF_CE_TAG_BASE + (pm_foff - tag_data_offset));
		}

		/* Populate sound_permutation (unknown2/unknown3 MUST equal snd_handle for sound_check!) */
		{
			uint8_t *pm = out->data + pm_foff;
			memset(pm, 0, sizeof(struct sound_permutation));
			snprintf((char *)pm, 32, "%s", c->name);
			au_wf32(pm + offsetof(struct sound_permutation, gain), 1.0f);
			au_w16(pm + offsetof(struct sound_permutation, compression), 1); /* Xbox ADPCM */
			au_w16(pm + offsetof(struct sound_permutation, next_permutation_index), 0xFFFFu);
			au_w32(pm + offsetof(struct sound_permutation, unknown0), 0xFFFFFFFFu);
			au_w32(pm + offsetof(struct sound_permutation, unknown1), 0u);
			au_w32(pm + offsetof(struct sound_permutation, unknown2), snd_handle);
			au_w32(pm + offsetof(struct sound_permutation, sample_buffer_size), c->adpcm_bytes);
			au_w32(pm + offsetof(struct sound_permutation, unknown3), snd_handle);

			/* Samples tag_data: internal (flags=0), file_offset patched at bake end */
			au_w32(pm + offsetof(struct sound_permutation, samples) + 0x00u, c->adpcm_bytes);
			au_w32(pm + offsetof(struct sound_permutation, samples) + 0x04u, 0u); /* flags=0 internal! */
			if (!openforge_cb_queue_raw_media(
					pm_foff + (uint32_t)offsetof(struct sound_permutation, samples) + 0x08u,
					c->adpcm_data,
					c->adpcm_bytes,
					32u))
			{
				if (err_buf) snprintf(err_buf, err_sz, "out of media queue space for %s", c->name);
				return 0;
			}

			if (mouth_foff && c->mouth_data && c->mouth_bytes > 0)
			{
				memcpy(out->data + mouth_foff, c->mouth_data, c->mouth_bytes);
				au_w32(pm + offsetof(struct sound_permutation, mouth_data) + 0x00u, c->mouth_bytes);
				au_w32(pm + offsetof(struct sound_permutation, mouth_data) + 0x0Cu,
					OF_CE_TAG_BASE + (mouth_foff - tag_data_offset));
			}
		}

		/* For looping music clips, also create a matching 'lsnd' tag at <tag_path> */
		if (c->is_looping_music)
		{
			uint32_t lsnd_foff = openforge_cb_buf_alloc(out, (uint32_t)sizeof(struct looping_sound_definition), 4u);
			uint32_t trk_foff = openforge_cb_buf_alloc(out, (uint32_t)sizeof(struct looping_sound_track), 4u);
			uint32_t lsnd_handle = 0xFFFFFFFFu, lsnd_naddr = 0;
			int32_t lsnd_idx;
			if (!lsnd_foff || !trk_foff || !out->data)
				return 0;
			lsnd_idx = openforge_cb_alloc_custom_tag(
				out, tag_data_offset, scnr_off,
				'lsnd', 0xFFFFFFFFu, 0xFFFFFFFFu,
				c->tag_path, lsnd_foff, &lsnd_handle, &lsnd_naddr);
			if (lsnd_idx >= 0)
			{
				uint8_t *ld = out->data + lsnd_foff;
				uint8_t *tr = out->data + trk_foff;
				memset(ld, 0, sizeof(struct looping_sound_definition));
				memset(tr, 0, sizeof(struct looping_sound_track));
				au_w32(ld + offsetof(struct looping_sound_definition, runtime_scripting_sound_index), 0xFFFFFFFFu);
				au_wf32(ld + offsetof(struct looping_sound_definition, runtime_maximum_distance), 100.0f);
				au_w32(ld + offsetof(struct looping_sound_definition, continuous_damage_effect) + 0x00u, 'cdmg');
				au_w32(ld + offsetof(struct looping_sound_definition, continuous_damage_effect) + 0x0Cu, 0xFFFFFFFFu);
				au_w32(ld + offsetof(struct looping_sound_definition, tracks) + 0x00u, 1u);
				au_w32(ld + offsetof(struct looping_sound_definition, tracks) + 0x04u,
					OF_CE_TAG_BASE + (trk_foff - tag_data_offset));

				au_wf32(tr + offsetof(struct looping_sound_track, gain), 1.0f);
				au_wf32(tr + offsetof(struct looping_sound_track, fade_in_duration), 0.5f);
				au_wf32(tr + offsetof(struct looping_sound_track, fade_out_duration), 1.0f);
				au_w32(tr + offsetof(struct looping_sound_track, start_sound) + 0x00u, 'snd!');
				au_w32(tr + offsetof(struct looping_sound_track, start_sound) + 0x0Cu, 0xFFFFFFFFu);
				au_w32(tr + offsetof(struct looping_sound_track, loop_sound) + 0x00u, 'snd!');
				au_w32(tr + offsetof(struct looping_sound_track, loop_sound) + 0x04u, snd_naddr);
				au_w32(tr + offsetof(struct looping_sound_track, loop_sound) + 0x0Cu, snd_handle);
				au_w32(tr + offsetof(struct looping_sound_track, stop_sound) + 0x00u, 'snd!');
				au_w32(tr + offsetof(struct looping_sound_track, stop_sound) + 0x0Cu, 0xFFFFFFFFu);
				au_w32(tr + offsetof(struct looping_sound_track, alternate_loop_sound) + 0x00u, 'snd!');
				au_w32(tr + offsetof(struct looping_sound_track, alternate_loop_sound) + 0x0Cu, 0xFFFFFFFFu);
				au_w32(tr + offsetof(struct looping_sound_track, alternate_stop_sound) + 0x00u, 'snd!');
				au_w32(tr + offsetof(struct looping_sound_track, alternate_stop_sound) + 0x0Cu, 0xFFFFFFFFu);
			}
		}
	}
	return 1;
}
