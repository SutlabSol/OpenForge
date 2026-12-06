/*
 * OPENFORGE_TAG_PREVIEW.C
 *
 * Spinning 128x128 software 3D model & FX preview rasterizer for Xbox v5, CE v609,
 * PC v7, and MCC v13 donor maps. Renders full multi-region/multi-shader 3D meshes
 * plus animated 3D visualizers for lights, effects, audio, skies, flares & decals.
 */

#include "cseries.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "openforge_tag_preview.h"
#include "openforge_stock_index.h"
#include "mcc_cache.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

#undef malloc
#undef calloc
#undef realloc
#undef free
#undef fopen
#undef fclose
#undef fread
#undef fseek
#undef ftell

extern void openforge_uncompress_xbox_model_vertex(uint8_t const *src32, uint8_t *dst68, int32_t node_limit);

#define OF_PV_MAX_SHADERS 16
#define OF_PV_MAX_GEOMS   64
#define OF_PV_MAX_VERTS   24576
#define OF_PV_MAX_TRIS    32768

enum of_pv_kind
{
	OF_PV_NONE = 0,
	OF_PV_MESH,
	OF_PV_LIGHT,
	OF_PV_EFFECT,
	OF_PV_SOUND,
	OF_PV_SKY,
	OF_PV_LENS,
	OF_PV_WEATHER,
	OF_PV_DECAL,
	OF_PV_FALLBACK_CUBE
};

struct of_pv_tex
{
	uint8_t *pixels;
	int w;
	int h;
	int fmt;
	float tint[3];
};

struct of_pv_mesh
{
	float (*pos)[3];
	float (*nrm)[3];
	float (*uv)[2];
	long vtx_count;
	long (*tris)[3];
	int16_t *tri_shdr;
	long tri_count;
	struct of_pv_tex shaders[OF_PV_MAX_SHADERS];
	int shader_count;
	int is_fallback_cube;
};

static struct bitmap_data *s_pv_bmp = NULL;
static uint32_t s_pv_pixels[OF_TAG_PREVIEW_SIZE * OF_TAG_PREVIEW_SIZE];
static float s_pv_depth[OF_TAG_PREVIEW_SIZE * OF_TAG_PREVIEW_SIZE];
static unsigned long s_pv_last_upload_ms = 0;

static uint32_t s_sel_group = 0;
static char s_sel_path[256] = "";
static char s_sel_file[512] = "";
static uint32_t s_sel_fmt = 0;
static int s_dirty = 0;
static unsigned long s_sel_change_ms = 0;

/* 1-Map LRU donor cache so scrolling within a map does ZERO decompression */
static char s_cache_file[512] = "";
static uint32_t s_cache_fmt = 0;
static struct tag_import_donor *s_cache_donor = NULL;
static uint8_t *s_cache_tbuf = NULL;
static unsigned long s_cache_tsz = 0;
static uint32_t s_cache_tbase = 0;
static int32_t s_cache_tcnt = 0;
static uint32_t s_cache_inst_off = 0;
static uint32_t s_cache_voff = 0;
static uint32_t s_cache_ioff = 0;
static FILE *s_cache_mcc_fp = NULL;
static struct mcc_runtime *s_cache_mcc_rt = NULL;

static struct of_pv_mesh s_mesh;
static enum of_pv_kind s_pv_kind = OF_PV_NONE;
static float s_fx_col[3] = { 0.45f, 0.78f, 1.0f };
static float s_fx_col2[3] = { 0.25f, 0.55f, 0.95f };
static int s_fx_weather_mode = 0; /* 0=rain, 1=fog, 2=wind */
static float s_centre[3] = { 0.0f, 0.0f, 0.0f };
static float s_radius = 1.0f;
static unsigned int s_turn_step = 0;

static uint16_t pv_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t pv_rs16(void const *p) { return (int16_t)pv_r16(p); }

static uint32_t pv_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t pv_rs32(void const *p) { return (int32_t)pv_r32(p); }

static float pv_rf32(void const *p)
{
	uint32_t u = pv_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static int pv_str_has(char const *hay, char const *needle)
{
	size_t nlen;
	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen(needle);
	for (; *hay; hay++)
	{
		if (_strnicmp(hay, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static void free_cached_donor(void)
{
	if (s_cache_mcc_rt)
	{
		mcc_forge_browser_close(s_cache_mcc_rt);
		s_cache_mcc_rt = NULL;
	}
	if (s_cache_mcc_fp)
	{
		fclose(s_cache_mcc_fp);
		s_cache_mcc_fp = NULL;
	}
	if (s_cache_tbuf)
	{
		free(s_cache_tbuf);
		s_cache_tbuf = NULL;
	}
	if (s_cache_donor)
	{
		tag_import_pack_close(s_cache_donor);
		s_cache_donor = NULL;
	}
	s_cache_tsz = 0;
	s_cache_tbase = 0;
	s_cache_tcnt = 0;
	s_cache_inst_off = 0;
	s_cache_voff = 0;
	s_cache_ioff = 0;
	s_cache_fmt = 0;
	s_cache_file[0] = '\0';
}

static void free_pv_mesh(void)
{
	int i;
	free(s_mesh.pos);
	free(s_mesh.nrm);
	free(s_mesh.uv);
	free(s_mesh.tris);
	free(s_mesh.tri_shdr);
	for (i = 0; i < OF_PV_MAX_SHADERS; i++)
		free(s_mesh.shaders[i].pixels);
	memset(&s_mesh, 0, sizeof(s_mesh));
}

static void measure_pv_mesh(void)
{
	float mn[3], mx[3], r2 = 0.0f;
	long i, k;
	if (s_mesh.vtx_count <= 0)
	{
		s_radius = 0.0f;
		return;
	}
	for (k = 0; k < 3; k++)
		mn[k] = mx[k] = s_mesh.pos[0][k];
	for (i = 1; i < s_mesh.vtx_count; i++)
	{
		for (k = 0; k < 3; k++)
		{
			if (s_mesh.pos[i][k] < mn[k]) mn[k] = s_mesh.pos[i][k];
			if (s_mesh.pos[i][k] > mx[k]) mx[k] = s_mesh.pos[i][k];
		}
	}
	for (k = 0; k < 3; k++)
		s_centre[k] = 0.5f * (mn[k] + mx[k]);
	for (i = 0; i < s_mesh.vtx_count; i++)
	{
		float dx = s_mesh.pos[i][0] - s_centre[0];
		float dy = s_mesh.pos[i][1] - s_centre[1];
		float dz = s_mesh.pos[i][2] - s_centre[2];
		float d2 = dx * dx + dy * dy + dz * dz;
		if (d2 > r2) r2 = d2;
	}
	s_radius = sqrtf(r2);
}

static void build_fallback_cube_mesh(void)
{
	static float const s_verts[8][3] = {
		{ -0.55f, -0.55f, -0.55f }, {  0.55f, -0.55f, -0.55f },
		{  0.55f,  0.55f, -0.55f }, { -0.55f,  0.55f, -0.55f },
		{ -0.55f, -0.55f,  0.55f }, {  0.55f, -0.55f,  0.55f },
		{  0.55f,  0.55f,  0.55f }, { -0.55f,  0.55f,  0.55f }
	};
	static int const s_tris[12][3] = {
		{0,2,1}, {0,3,2}, {4,5,6}, {4,6,7},
		{0,1,5}, {0,5,4}, {2,3,7}, {2,7,6},
		{1,2,6}, {1,6,5}, {3,0,4}, {3,4,7}
	};
	int i;
	s_mesh.pos = (float (*)[3])calloc(8, sizeof(float[3]));
	s_mesh.tris = (long (*)[3])calloc(12, sizeof(long[3]));
	s_mesh.tri_shdr = (int16_t *)calloc(12, sizeof(int16_t));
	if (!s_mesh.pos || !s_mesh.tris)
		return;
	for (i = 0; i < 8; i++)
		memcpy(s_mesh.pos[i], s_verts[i], sizeof(float[3]));
	for (i = 0; i < 12; i++)
	{
		s_mesh.tris[i][0] = s_tris[i][0];
		s_mesh.tris[i][1] = s_tris[i][1];
		s_mesh.tris[i][2] = s_tris[i][2];
	}
	s_mesh.vtx_count = 8;
	s_mesh.tri_count = 12;
	s_mesh.is_fallback_cube = 1;
	s_pv_kind = OF_PV_FALLBACK_CUBE;
	measure_pv_mesh();
}

static void unpack_rgb565(unsigned int c, unsigned int out[4])
{
	out[0] = ((c >> 11) & 31u) * 255u / 31u;
	out[1] = ((c >> 5) & 63u) * 255u / 63u;
	out[2] = (c & 31u) * 255u / 31u;
	out[3] = 255u;
}

static void sample_dxt_color(uint8_t const *block, int lx, int ly, unsigned int out[4], unsigned int *out_alpha)
{
	unsigned int c0 = (unsigned int)block[0] | ((unsigned int)block[1] << 8);
	unsigned int c1 = (unsigned int)block[2] | ((unsigned int)block[3] << 8);
	unsigned int p0[4], p1[4];
	unsigned int bits = (unsigned int)block[4 + ly];
	unsigned int code = (bits >> (lx * 2)) & 3u;
	unpack_rgb565(c0, p0);
	unpack_rgb565(c1, p1);
	*out_alpha = 255u;
	if (code == 0u) memcpy(out, p0, 16u);
	else if (code == 1u) memcpy(out, p1, 16u);
	else if (c0 > c1)
	{
		unsigned int w0 = (code == 2u) ? 2u : 1u, w1 = (code == 2u) ? 1u : 2u;
		out[0] = (w0 * p0[0] + w1 * p1[0]) / 3u;
		out[1] = (w0 * p0[1] + w1 * p1[1]) / 3u;
		out[2] = (w0 * p0[2] + w1 * p1[2]) / 3u;
	}
	else if (code == 2u)
	{
		out[0] = (p0[0] + p1[0]) / 2u;
		out[1] = (p0[1] + p1[1]) / 2u;
		out[2] = (p0[2] + p1[2]) / 2u;
	}
	else
	{
		out[0] = out[1] = out[2] = 0u;
		*out_alpha = 0u;
	}
	out[3] = *out_alpha;
}

static void sample_pv_shader_tex(int16_t shdr_idx, float u, float v, unsigned int rgba[4])
{
	struct of_pv_tex const *st;
	int x, y;
	rgba[0] = 150; rgba[1] = 185; rgba[2] = 225; rgba[3] = 255;
	if (shdr_idx < 0 || shdr_idx >= s_mesh.shader_count)
		return;
	st = &s_mesh.shaders[shdr_idx];
	if (!st->pixels || st->w <= 0 || st->h <= 0)
	{
		rgba[0] = (unsigned int)(st->tint[0] * 255.0f);
		rgba[1] = (unsigned int)(st->tint[1] * 255.0f);
		rgba[2] = (unsigned int)(st->tint[2] * 255.0f);
		rgba[3] = 255u;
		return;
	}
	u -= floorf(u);
	v -= floorf(v);
	x = (int)(u * (float)st->w);
	y = (int)(v * (float)st->h);
	if (x < 0) x = 0; if (x >= st->w) x = st->w - 1;
	if (y < 0) y = 0; if (y >= st->h) y = st->h - 1;

	if (st->fmt == 14) /* DXT1 */
	{
		int bw = (st->w + 3) / 4;
		uint8_t const *blk = st->pixels + ((y / 4) * bw + (x / 4)) * 8;
		sample_dxt_color(blk, x & 3, y & 3, rgba, &rgba[3]);
	}
	else if (st->fmt == 15) /* DXT3 */
	{
		int bw = (st->w + 3) / 4;
		uint8_t const *blk = st->pixels + ((y / 4) * bw + (x / 4)) * 16;
		unsigned int unused = 255;
		int bit = ((y & 3) * 4 + (x & 3)) * 4;
		sample_dxt_color(blk + 8, x & 3, y & 3, rgba, &unused);
		rgba[3] = ((blk[bit >> 3] >> (bit & 4)) & 15u) * 17u;
	}
	else if (st->fmt == 16) /* DXT5 */
	{
		int bw = (st->w + 3) / 4;
		uint8_t const *blk = st->pixels + ((y / 4) * bw + (x / 4)) * 16;
		unsigned int unused = 255;
		sample_dxt_color(blk + 8, x & 3, y & 3, rgba, &unused);
		rgba[3] = 255;
	}
	else if (st->fmt == 6) /* R5G6B5 */
	{
		size_t p = (size_t)(y * st->w + x) * 2u;
		unpack_rgb565((unsigned int)st->pixels[p] | ((unsigned int)st->pixels[p + 1] << 8), rgba);
	}
	else if (st->fmt == 10 || st->fmt == 11) /* X8R8G8B8 / A8R8G8B8 */
	{
		size_t p = (size_t)(y * st->w + x) * 4u;
		rgba[2] = st->pixels[p + 0];
		rgba[1] = st->pixels[p + 1];
		rgba[0] = st->pixels[p + 2];
		rgba[3] = (st->fmt == 11) ? st->pixels[p + 3] : 255u;
	}
}

static void pv_load_bitmap_index_into_tex(
	uint8_t const *tag_buf, uint32_t tag_sz, uint32_t tag_base, uint32_t inst_off, int32_t tag_count,
	int32_t bi, struct tag_import_donor *donor, struct mcc_runtime *mcc_rt, struct of_pv_tex *out_tex)
{
	uint8_t const *bmi;
	uint32_t bda, bna, b_addr, po, ps, min_bytes = 0;
	char const *bname;
	int32_t b_cnt;
	uint8_t const *bd;
	int w, h, fmt;
	uint16_t bflg;
	uint8_t *px;
	int ok_t = 0;

	if (bi < 0 || bi >= tag_count || !out_tex)
		return;
	if ((uint64_t)inst_off + (uint64_t)(uint32_t)bi * 32u + 32u > tag_sz)
		return;
	bmi = tag_buf + inst_off + (uint32_t)bi * 32u;
	if (pv_r32(bmi) != 'bitm')
		return;
	bda = pv_r32(bmi + 0x14u);
	bna = pv_r32(bmi + 0x10u);
	bname = (bna >= tag_base && (bna - tag_base) < tag_sz) ? (char const *)(tag_buf + (bna - tag_base)) : "bitm";
	if (bda < tag_base || (bda - tag_base) + 0x6Cu > tag_sz)
		return;
	b_cnt = pv_rs32(tag_buf + (bda - tag_base) + 0x60u);
	b_addr = pv_r32(tag_buf + (bda - tag_base) + 0x64u);
	if (b_cnt <= 0 || b_addr < tag_base || (b_addr - tag_base) + 48u > tag_sz)
		return;
	bd = tag_buf + (b_addr - tag_base);
	w = pv_rs16(bd + 4u);
	h = pv_rs16(bd + 6u);
	fmt = pv_rs16(bd + 12u);
	bflg = pv_r16(bd + 14u);
	po = pv_r32(bd + 24u) & 0x7FFFFFFFu;
	ps = pv_r32(bd + 28u);
	if (w <= 0 || w > 512 || h <= 0 || h > 512 || ps == 0 || ps > 2u * 1024u * 1024u)
		return;
	if (fmt == 14)
		min_bytes = (uint32_t)(((w + 3) / 4) * ((h + 3) / 4) * 8);
	else if (fmt == 15 || fmt == 16)
		min_bytes = (uint32_t)(((w + 3) / 4) * ((h + 3) / 4) * 16);
	else if (fmt == 6)
		min_bytes = (uint32_t)(w * h * 2);
	else if (fmt == 10 || fmt == 11)
		min_bytes = (uint32_t)(w * h * 4);
	else
		return;
	if (ps < min_bytes)
		return;
	px = (uint8_t *)malloc(ps);
	if (!px)
		return;
	if (mcc_rt)
		ok_t = mcc_forge_browser_read_media(mcc_rt, 0, bname, 0u, (bflg & 0x100u) != 0, po, ps, px);
	else if (donor && !(bflg & 0x100u))
		ok_t = (tag_import_pack_read(donor, (long)po, (long)ps, px) == (long)ps);
	if (ok_t)
	{
		out_tex->pixels = px;
		out_tex->w = w;
		out_tex->h = h;
		out_tex->fmt = fmt;
	}
	else
	{
		free(px);
	}
}

static void infer_fx_colors_from_path(char const *path, float c1[3], float c2[3])
{
	if (pv_str_has(path, "plasma") || pv_str_has(path, "shield") || pv_str_has(path, "overcharge") ||
		pv_str_has(path, "bolt") || pv_str_has(path, "holo") || pv_str_has(path, "tele"))
	{
		c1[0] = 0.25f; c1[1] = 0.82f; c1[2] = 1.00f;
		c2[0] = 0.55f; c2[1] = 0.94f; c2[2] = 1.00f;
	}
	else if (pv_str_has(path, "needl") || pv_str_has(path, "covenant") || pv_str_has(path, "beam"))
	{
		c1[0] = 0.82f; c1[1] = 0.34f; c1[2] = 1.00f;
		c2[0] = 1.00f; c2[1] = 0.65f; c2[2] = 1.00f;
	}
	else if (pv_str_has(path, "tail") || pv_str_has(path, "red") || pv_str_has(path, "blood"))
	{
		c1[0] = 1.00f; c1[1] = 0.24f; c1[2] = 0.22f;
		c2[0] = 1.00f; c2[1] = 0.55f; c2[2] = 0.35f;
	}
	else if (pv_str_has(path, "fire") || pv_str_has(path, "explos") || pv_str_has(path, "frag") ||
			 pv_str_has(path, "rocket") || pv_str_has(path, "flame") || pv_str_has(path, "muzzle") ||
			 pv_str_has(path, "spark") || pv_str_has(path, "deton"))
	{
		c1[0] = 1.00f; c1[1] = 0.56f; c1[2] = 0.14f;
		c2[0] = 1.00f; c2[1] = 0.88f; c2[2] = 0.42f;
	}
	else if (pv_str_has(path, "flood") || pv_str_has(path, "green") || pv_str_has(path, "fuel"))
	{
		c1[0] = 0.34f; c1[1] = 0.96f; c1[2] = 0.40f;
		c2[0] = 0.72f; c2[1] = 1.00f; c2[2] = 0.56f;
	}
	else if (pv_str_has(path, "smoke") || pv_str_has(path, "dust") || pv_str_has(path, "fog") || pv_str_has(path, "steam"))
	{
		c1[0] = 0.68f; c1[1] = 0.76f; c1[2] = 0.86f;
		c2[0] = 0.86f; c2[1] = 0.92f; c2[2] = 0.98f;
	}
	else
	{
		c1[0] = 0.95f; c1[1] = 0.86f; c1[2] = 0.55f;
		c2[0] = 0.48f; c2[1] = 0.82f; c2[2] = 1.00f;
	}
}

static int try_setup_non_model_preview(
	uint8_t const *tag_buf,
	uint32_t tag_sz,
	uint32_t tag_base,
	uint32_t inst_off,
	int32_t tag_count,
	uint32_t grp,
	uint32_t daddr,
	char const *target_path,
	struct tag_import_donor *donor,
	struct mcc_runtime *mcc_rt)
{
	uint32_t doff = daddr - tag_base;
	infer_fx_colors_from_path(target_path, s_fx_col, s_fx_col2);

	if (grp == 'ligh')
	{
		if (doff + 0x60u <= tag_sz)
		{
			float r1 = pv_rf32(tag_buf + doff + 0x3Cu);
			float g1 = pv_rf32(tag_buf + doff + 0x40u);
			float b1 = pv_rf32(tag_buf + doff + 0x44u);
			float r2 = pv_rf32(tag_buf + doff + 0x4Cu);
			float g2 = pv_rf32(tag_buf + doff + 0x50u);
			float b2 = pv_rf32(tag_buf + doff + 0x54u);
			float mag1 = r1 + g1 + b1;
			float mag2 = r2 + g2 + b2;
			if (mag2 > 0.08f && r2 <= 2.0f && g2 <= 2.0f && b2 <= 2.0f)
			{
				s_fx_col[0] = fminf(1.0f, fmaxf(0.05f, r2));
				s_fx_col[1] = fminf(1.0f, fmaxf(0.05f, g2));
				s_fx_col[2] = fminf(1.0f, fmaxf(0.05f, b2));
			}
			else if (mag1 > 0.08f && r1 <= 2.0f && g1 <= 2.0f && b1 <= 2.0f)
			{
				s_fx_col[0] = fminf(1.0f, fmaxf(0.05f, r1));
				s_fx_col[1] = fminf(1.0f, fmaxf(0.05f, g1));
				s_fx_col[2] = fminf(1.0f, fmaxf(0.05f, b1));
			}
			s_fx_col2[0] = fminf(1.0f, s_fx_col[0] * 0.5f + 0.5f);
			s_fx_col2[1] = fminf(1.0f, s_fx_col[1] * 0.5f + 0.5f);
			s_fx_col2[2] = fminf(1.0f, s_fx_col[2] * 0.5f + 0.5f);
		}
		s_pv_kind = OF_PV_LIGHT;
		return 1;
	}
	if (grp == 'effe' || grp == 'pctl' || grp == 'cont' || grp == 'mgs2')
	{
		s_pv_kind = OF_PV_EFFECT;
		return 1;
	}
	if (grp == 'lens')
	{
		s_pv_kind = OF_PV_LENS;
		return 1;
	}
	if (grp == 'snd!' || grp == 'lsnd')
	{
		if (grp == 'lsnd')
		{
			s_fx_col[0] = 1.0f; s_fx_col[1] = 0.78f; s_fx_col[2] = 0.25f;
		}
		else
		{
			s_fx_col[0] = 0.25f; s_fx_col[1] = 0.85f; s_fx_col[2] = 1.00f;
		}
		s_pv_kind = OF_PV_SOUND;
		return 1;
	}
	if (grp == 'sky ')
	{
		s_fx_col[0] = 0.16f; s_fx_col[1] = 0.36f; s_fx_col[2] = 0.72f;
		s_fx_col2[0] = 0.55f; s_fx_col2[1] = 0.74f; s_fx_col2[2] = 0.94f;
		if (doff + 0x68u <= tag_sz)
		{
			float fr = pv_rf32(tag_buf + doff + 0x58u);
			float fg = pv_rf32(tag_buf + doff + 0x5Cu);
			float fb = pv_rf32(tag_buf + doff + 0x60u);
			if (fr + fg + fb > 0.05f && fr <= 1.5f && fg <= 1.5f && fb <= 1.5f)
			{
				s_fx_col2[0] = fminf(1.0f, fmaxf(0.10f, fr));
				s_fx_col2[1] = fminf(1.0f, fmaxf(0.10f, fg));
				s_fx_col2[2] = fminf(1.0f, fmaxf(0.15f, fb));
			}
		}
		s_pv_kind = OF_PV_SKY;
		return 1;
	}
	if (grp == 'rain' || grp == 'fog ' || grp == 'wind')
	{
		s_fx_weather_mode = (grp == 'fog ') ? 1 : ((grp == 'wind') ? 2 : 0);
		s_pv_kind = OF_PV_WEATHER;
		return 1;
	}
	if (grp == 'deca')
	{
		/* Decal shader/map bitmap reference lives at offset +0x0C in CE/Xbox decal struct (skip to bitm handle at +0x18 if present) */
		if (doff + 0x40u <= tag_sz)
		{
			int32_t bh = pv_rs32(tag_buf + doff + 0x20u + 12u);
			int32_t bi = (bh != -1) ? (bh & 0xFFFF) : -1;
			if (bi >= 0 && bi < tag_count)
			{
				s_mesh.shader_count = 1;
				pv_load_bitmap_index_into_tex(tag_buf, tag_sz, tag_base, inst_off, tag_count, bi, donor, mcc_rt, &s_mesh.shaders[0]);
			}
		}
		s_pv_kind = OF_PV_DECAL;
		return 1;
	}
	return 0;
}

static int extract_mesh_from_raw_tagbuf(
	uint8_t const *tag_buf,
	uint32_t tag_sz,
	uint32_t tag_base,
	uint32_t inst_off,
	int32_t tag_count,
	uint32_t target_group,
	char const *target_path,
	uint32_t ce_vtx_off,
	uint32_t ce_idx_off,
	struct tag_import_donor *donor,
	struct mcc_runtime *mcc_rt)
{
	int32_t i, root_idx = -1, mod_idx = -1;
	uint8_t const *inst, *mod_def;
	uint32_t grp, daddr, mgrp, mdaddr, geom_addr;
	int32_t node_cnt, geom_cnt, shdr_cnt;
	uint32_t shdr_addr;
	int32_t geom_list[OF_PV_MAX_GEOMS];
	int geom_list_cnt = 0;
	uint8_t *v_raw = NULL;
	uint16_t *i_raw = NULL;
	uint32_t t;
	int is_mode = 0;

	for (i = 0; i < tag_count; i++)
	{
		uint32_t io = inst_off + (uint32_t)i * 32u;
		uint32_t ig, naddr;
		char const *nm;
		if (io + 32u > tag_sz) break;
		ig = pv_r32(tag_buf + io);
		naddr = pv_r32(tag_buf + io + 0x10u);
		if (naddr < tag_base || (naddr - tag_base) >= tag_sz) continue;
		nm = (char const *)(tag_buf + (naddr - tag_base));
		if ((ig == target_group || (target_group == 'mod2' && ig == 'mode')) && _stricmp(nm, target_path) == 0)
		{
			root_idx = i;
			break;
		}
	}
	if (root_idx < 0)
		return 0;

	inst = tag_buf + inst_off + (uint32_t)root_idx * 32u;
	grp = pv_r32(inst);
	daddr = pv_r32(inst + 0x14u);
	if (daddr < tag_base || (daddr - tag_base) + 0x20u > tag_sz)
		return 0;

	/* Check dedicated 3D visualizers for non-model FX, Light, Sound, Sky, Flare, Weather & Decal tags */
	if (try_setup_non_model_preview(tag_buf, tag_sz, tag_base, inst_off, tag_count, grp, daddr, target_path, donor, mcc_rt))
		return 1;

	if ((daddr - tag_base) + 0x40u > tag_sz)
		return 0;

	if (grp == 'mode' || grp == 'mod2')
		mod_idx = root_idx;
	else if (grp == 'actv')
	{
		int32_t unit_h = pv_rs32(tag_buf + (daddr - tag_base) + 0x14u + 12u);
		int32_t ui = (unit_h != -1) ? (unit_h & 0xFFFF) : -1;
		if (ui >= 0 && ui < tag_count && (uint64_t)inst_off + (uint64_t)(uint32_t)ui * 32u + 32u <= tag_sz)
		{
			uint32_t uda = pv_r32(tag_buf + inst_off + (uint32_t)ui * 32u + 0x14u);
			if (uda >= tag_base && (uda - tag_base) + 0x40u <= tag_sz)
				mod_idx = pv_rs32(tag_buf + (uda - tag_base) + 0x34u) & 0xFFFF;
		}
	}
	else if (grp == 'vehi' || grp == 'bipd' || grp == 'weap' || grp == 'scen' ||
			 grp == 'mach' || grp == 'ctrl' || grp == 'lifi' || grp == 'eqip' ||
			 grp == 'proj' || grp == 'garb' || grp == 'bloc' || grp == 'ssce' || grp == 'unit')
	{
		int32_t mh = pv_rs32(tag_buf + (daddr - tag_base) + 0x34u);
		if (mh != -1) mod_idx = mh & 0xFFFF;
	}

	if (mod_idx < 0 || mod_idx >= tag_count || (uint64_t)inst_off + (uint64_t)(uint32_t)mod_idx * 32u + 32u > tag_sz)
		return 0;

	inst = tag_buf + inst_off + (uint32_t)mod_idx * 32u;
	mgrp = pv_r32(inst);
	mdaddr = pv_r32(inst + 0x14u);
	if ((mgrp != 'mode' && mgrp != 'mod2') || mdaddr < tag_base || (mdaddr - tag_base) + 0xE8u > tag_sz)
		return 0;
	is_mode = (mgrp == 'mode');
	mod_def = tag_buf + (mdaddr - tag_base);
	node_cnt = pv_rs32(mod_def + 0xB8u);
	if (node_cnt <= 0) node_cnt = 1;
	geom_cnt = pv_rs32(mod_def + 0xD0u);
	geom_addr = pv_r32(mod_def + 0xD4u);
	if (geom_cnt <= 0 || geom_addr < tag_base || (geom_addr - tag_base) + 48u > tag_sz)
		return 0;

	/* Collect highest-LOD geometry across ALL model regions (skipping hidden '~'/blur permutations) */
	{
		int32_t reg_cnt = pv_rs32(mod_def + 0xC4u);
		uint32_t reg_addr = pv_r32(mod_def + 0xC8u);
		int32_t ri;
		if (reg_cnt > 0 && reg_addr >= tag_base && (reg_addr - tag_base) + 0x4Cu <= tag_sz)
		{
			for (ri = 0; ri < reg_cnt && ri < 32; ri++)
			{
				uint32_t ro = (reg_addr - tag_base) + (uint32_t)ri * 0x4Cu;
				int32_t perm_cnt, pi, chosen_pi = -1;
				uint32_t perm_addr;
				if (ro + 0x4Cu > tag_sz) break;
				perm_cnt = pv_rs32(tag_buf + ro + 0x40u);
				perm_addr = pv_r32(tag_buf + ro + 0x44u);
				if (perm_cnt <= 0 || perm_addr < tag_base || (perm_addr - tag_base) + 0x58u > tag_sz)
					continue;
				for (pi = 0; pi < perm_cnt; pi++)
				{
					uint32_t po = (perm_addr - tag_base) + (uint32_t)pi * 0x58u;
					uint32_t pflags;
					char const *pname;
					if (po + 0x58u > tag_sz) break;
					pname = (char const *)(tag_buf + po);
					pflags = pv_r32(tag_buf + po + 0x20u);
					if (!(pflags & 1u) && pname[0] != '~')
					{
						chosen_pi = pi;
						break;
					}
				}
				if (chosen_pi < 0) chosen_pi = 0;
				{
					uint32_t po = (perm_addr - tag_base) + (uint32_t)chosen_pi * 0x58u;
					int lod;
					if (po + 0x58u <= tag_sz)
					{
						/* geometry_indices[0..4] = super_low .. super_high; pick highest detail (4 -> 0) */
						for (lod = 4; lod >= 0; lod--)
						{
							int16_t gi = pv_rs16(tag_buf + po + 0x40u + (uint32_t)lod * 2u);
							if (gi >= 0 && gi < geom_cnt)
							{
								int dup = 0, k;
								for (k = 0; k < geom_list_cnt; k++)
									if (geom_list[k] == gi) { dup = 1; break; }
								if (!dup && geom_list_cnt < OF_PV_MAX_GEOMS)
									geom_list[geom_list_cnt++] = gi;
								break;
							}
						}
					}
				}
			}
		}
		if (geom_list_cnt == 0)
		{
			int32_t gi;
			for (gi = 0; gi < geom_cnt && geom_list_cnt < OF_PV_MAX_GEOMS; gi++)
				geom_list[geom_list_cnt++] = gi;
		}
	}

	/* Count total vertices & triangles across all collected geometries/parts */
	{
		uint32_t part_stride = is_mode ? 104u : 132u;
		long total_v = 0, total_t = 0;
		int gi_idx;

		for (gi_idx = 0; gi_idx < geom_list_cnt; gi_idx++)
		{
			int32_t g_id = geom_list[gi_idx];
			uint32_t goff = (geom_addr - tag_base) + (uint32_t)g_id * 48u;
			int32_t pcnt, p_idx;
			uint32_t paddr;
			if (goff + 48u > tag_sz) continue;
			pcnt = pv_rs32(tag_buf + goff + 36u);
			paddr = pv_r32(tag_buf + goff + 40u);
			if (pcnt <= 0 || paddr < tag_base || (paddr - tag_base) + part_stride > tag_sz) continue;
			for (p_idx = 0; p_idx < pcnt; p_idx++)
			{
				uint32_t poff = (paddr - tag_base) + (uint32_t)p_idx * part_stride;
				int32_t tc, vc;
				if (poff + part_stride > tag_sz) break;
				tc = pv_rs32(tag_buf + poff + 0x48u);
				vc = pv_rs32(tag_buf + poff + 0x58u);
				if (tc > 0 && tc <= (OF_PV_MAX_TRIS / 2) && vc >= 3 && vc <= OF_PV_MAX_VERTS &&
					total_v + vc <= OF_PV_MAX_VERTS && total_t + tc * 2 <= OF_PV_MAX_TRIS)
				{
					total_v += vc;
					total_t += tc;
				}
			}
		}
		if (total_v < 3 || total_t < 1)
			return 0;

		s_mesh.pos = (float (*)[3])calloc((size_t)total_v, sizeof(float[3]));
		s_mesh.nrm = (float (*)[3])calloc((size_t)total_v, sizeof(float[3]));
		s_mesh.uv = (float (*)[2])calloc((size_t)total_v, sizeof(float[2]));
		s_mesh.tris = (long (*)[3])calloc((size_t)total_t * 2u, sizeof(long[3]));
		s_mesh.tri_shdr = (int16_t *)calloc((size_t)total_t * 2u, sizeof(int16_t));
		if (!s_mesh.pos || !s_mesh.nrm || !s_mesh.uv || !s_mesh.tris || !s_mesh.tri_shdr)
			return 0;

		for (gi_idx = 0; gi_idx < geom_list_cnt; gi_idx++)
		{
			int32_t g_id = geom_list[gi_idx];
			uint32_t goff = (geom_addr - tag_base) + (uint32_t)g_id * 48u;
			int32_t pcnt, p_idx;
			uint32_t paddr;
			if (goff + 48u > tag_sz) continue;
			pcnt = pv_rs32(tag_buf + goff + 36u);
			paddr = pv_r32(tag_buf + goff + 40u);
			if (pcnt <= 0 || paddr < tag_base || (paddr - tag_base) + part_stride > tag_sz) continue;

			for (p_idx = 0; p_idx < pcnt; p_idx++)
			{
				uint8_t const *part0 = tag_buf + (paddr - tag_base) + (uint32_t)p_idx * part_stride;
				int32_t tri_cnt, vtx_cnt;
				int16_t shdr_idx;
				uint32_t ic, vstride;
				int16_t vtype;
				int ok_read = 0;
				if ((size_t)(part0 - tag_buf) + part_stride > tag_sz) break;
				tri_cnt = pv_rs32(part0 + 0x48u);
				vtx_cnt = pv_rs32(part0 + 0x58u);
				shdr_idx = pv_rs16(part0 + 0x04u);
				if (tri_cnt <= 0 || tri_cnt > (OF_PV_MAX_TRIS / 2) || vtx_cnt < 3 || vtx_cnt > OF_PV_MAX_VERTS ||
					s_mesh.vtx_count + vtx_cnt > total_v || s_mesh.tri_count + tri_cnt * 2 > total_t * 2)
					continue;
				ic = (uint32_t)tri_cnt + 2u;
				vtype = pv_rs16(part0 + 0x54u);
				vstride = (is_mode && vtype == 5) ? 32u : 68u;
				v_raw = (uint8_t *)malloc((size_t)vtx_cnt * 68u);
				i_raw = (uint16_t *)malloc((size_t)ic * 2u);
				if (!v_raw || !i_raw)
				{
					free(v_raw); free(i_raw); v_raw = NULL; i_raw = NULL; continue;
				}
				if (is_mode)
				{
					uint32_t tb_hw = pv_r32(part0 + 80u);
					uint32_t vb_hw = pv_r32(part0 + 100u);
					if (tb_hw >= tag_base && vb_hw >= tag_base &&
						(tb_hw - tag_base) + 12u <= tag_sz && (vb_hw - tag_base) + 12u <= tag_sz)
					{
						uint32_t iba = pv_r32(tag_buf + (tb_hw - tag_base) + 4u);
						uint32_t vba = pv_r32(tag_buf + (vb_hw - tag_base) + 4u);
						if (iba >= tag_base && vba >= tag_base &&
							(iba - tag_base) + ic * 2u <= tag_sz &&
							(vba - tag_base) + (uint32_t)vtx_cnt * vstride <= tag_sz)
						{
							if (vstride == 32u)
							{
								int32_t vi;
								for (vi = 0; vi < vtx_cnt; vi++)
									openforge_uncompress_xbox_model_vertex(tag_buf + (vba - tag_base) + (uint32_t)vi * 32u, v_raw + (uint32_t)vi * 68u, node_cnt);
							}
							else
								memcpy(v_raw, tag_buf + (vba - tag_base), (size_t)vtx_cnt * 68u);
							memcpy(i_raw, tag_buf + (iba - tag_base), (size_t)ic * 2u);
							ok_read = 1;
						}
					}
				}
				else
				{
					uint32_t toff = pv_r32(part0 + 0x4Cu);
					uint32_t voff = pv_r32(part0 + 0x64u);
					if (mcc_rt)
					{
						unsigned long mfo = mcc_forge_browser_model_file_offset(mcc_rt);
						unsigned long mvb = mcc_forge_browser_model_vertex_bytes(mcc_rt);
						if (mcc_forge_browser_read_raw(mcc_rt, mfo + voff, (unsigned long)vtx_cnt * 68u, v_raw) &&
							mcc_forge_browser_read_raw(mcc_rt, mfo + mvb + toff, ic * 2u, i_raw))
							ok_read = 1;
					}
					else if (donor)
					{
						if (tag_import_pack_read(donor, (long)(ce_vtx_off + voff), (long)((uint32_t)vtx_cnt * 68u), v_raw) == (long)((uint32_t)vtx_cnt * 68u) &&
							tag_import_pack_read(donor, (long)(ce_idx_off + toff), (long)(ic * 2u), i_raw) == (long)(ic * 2u))
							ok_read = 1;
					}
				}

				if (ok_read)
				{
					long vbase = s_mesh.vtx_count;
					int32_t vi;
					float u_s = pv_rf32(mod_def + 0x30u);
					float v_s = pv_rf32(mod_def + 0x34u);
					if (!(u_s > 0.001f)) u_s = 1.0f;
					if (!(v_s > 0.001f)) v_s = 1.0f;

					for (vi = 0; vi < vtx_cnt; vi++)
					{
						uint8_t const *vp = v_raw + (size_t)vi * 68u;
						s_mesh.pos[vbase + vi][0] = pv_rf32(vp + 0u);
						s_mesh.pos[vbase + vi][1] = pv_rf32(vp + 4u);
						s_mesh.pos[vbase + vi][2] = pv_rf32(vp + 8u);
						s_mesh.nrm[vbase + vi][0] = pv_rf32(vp + 12u);
						s_mesh.nrm[vbase + vi][1] = pv_rf32(vp + 16u);
						s_mesh.nrm[vbase + vi][2] = pv_rf32(vp + 20u);
						s_mesh.uv[vbase + vi][0] = pv_rf32(vp + 48u) * u_s;
						s_mesh.uv[vbase + vi][1] = pv_rf32(vp + 52u) * v_s;
					}
					for (t = 0; t + 2u < ic && s_mesh.tri_count < total_t * 2; t++)
					{
						uint16_t i0 = i_raw[t], i1 = i_raw[t + 1], i2 = i_raw[t + 2];
						if (i0 == i1 || i1 == i2 || i0 == i2) continue;
						if (i0 >= (uint16_t)vtx_cnt || i1 >= (uint16_t)vtx_cnt || i2 >= (uint16_t)vtx_cnt) continue;
						if (t & 1u)
						{
							s_mesh.tris[s_mesh.tri_count][0] = vbase + i0;
							s_mesh.tris[s_mesh.tri_count][1] = vbase + i2;
							s_mesh.tris[s_mesh.tri_count][2] = vbase + i1;
						}
						else
						{
							s_mesh.tris[s_mesh.tri_count][0] = vbase + i0;
							s_mesh.tris[s_mesh.tri_count][1] = vbase + i1;
							s_mesh.tris[s_mesh.tri_count][2] = vbase + i2;
						}
						s_mesh.tri_shdr[s_mesh.tri_count] = shdr_idx;
						s_mesh.tri_count++;
					}
					s_mesh.vtx_count += vtx_cnt;
				}
				free(v_raw); free(i_raw); v_raw = NULL; i_raw = NULL;
			}
		}
	}

	/* Load up to 16 model shaders so Warthog hull, tires, turret, and visor texture independently */
	shdr_cnt = pv_rs32(mod_def + 0xDCu);
	shdr_addr = pv_r32(mod_def + 0xE0u);
	if (shdr_cnt > 0 && shdr_addr >= tag_base)
	{
		int si_loop;
		s_mesh.shader_count = (shdr_cnt < OF_PV_MAX_SHADERS) ? shdr_cnt : OF_PV_MAX_SHADERS;
		for (si_loop = 0; si_loop < s_mesh.shader_count; si_loop++)
		{
			uint32_t sb_off = (shdr_addr - tag_base) + (uint32_t)si_loop * 32u;
			struct of_pv_tex *st = &s_mesh.shaders[si_loop];
			int32_t sh_h, sh_idx;
			st->tint[0] = 0.52f; st->tint[1] = 0.68f; st->tint[2] = 0.85f;
			if (sb_off + 32u > tag_sz) continue;
			sh_h = pv_rs32(tag_buf + sb_off + 12u);
			sh_idx = (sh_h != -1) ? (sh_h & 0xFFFF) : -1;
			if (sh_idx >= 0 && sh_idx < tag_count && (uint64_t)inst_off + (uint64_t)(uint32_t)sh_idx * 32u + 32u <= tag_sz)
			{
				uint8_t const *si = tag_buf + inst_off + (uint32_t)sh_idx * 32u;
				uint32_t sg = pv_r32(si);
				uint32_t sda = pv_r32(si + 0x14u);
				if (sg == 'soso' && sda >= tag_base && (sda - tag_base) + 0xC0u <= tag_sz)
				{
					int32_t bm_h = pv_rs32(tag_buf + (sda - tag_base) + 0xB0u);
					int32_t bi = (bm_h != -1) ? (bm_h & 0xFFFF) : -1;
					pv_load_bitmap_index_into_tex(tag_buf, tag_sz, tag_base, inst_off, tag_count, bi, donor, mcc_rt, st);
				}
				else if (sg == 'senv' && sda >= tag_base && (sda - tag_base) + 0x9Cu <= tag_sz)
				{
					int32_t bm_h = pv_rs32(tag_buf + (sda - tag_base) + 0x88u + 12u);
					int32_t bi = (bm_h != -1) ? (bm_h & 0xFFFF) : -1;
					pv_load_bitmap_index_into_tex(tag_buf, tag_sz, tag_base, inst_off, tag_count, bi, donor, mcc_rt, st);
				}
				else if (sg == 'sgla')
				{
					st->tint[0] = 0.55f; st->tint[1] = 0.82f; st->tint[2] = 0.96f;
				}
				else if (sg == 'smet')
				{
					st->tint[0] = 0.72f; st->tint[1] = 0.78f; st->tint[2] = 0.86f;
				}
			}
		}
	}

	measure_pv_mesh();
	if (s_mesh.vtx_count > 0 && s_mesh.tri_count > 0)
	{
		s_pv_kind = OF_PV_MESH;
		return 1;
	}
	return 0;
}

static int ensure_cached_donor_open(void)
{
	if (!s_sel_file[0])
		return 0;
	if (_stricmp(s_cache_file, s_sel_file) == 0 && s_cache_fmt == s_sel_fmt)
		return 1;

	/* Debounce cross-map loads so fast UP/DOWN scrolling across maps never stalls */
	if ((unsigned long)(GetTickCount() - s_sel_change_ms) < 140u)
		return -1;

	free_cached_donor();
	if (s_sel_fmt == _openforge_fmt_mcc_v13)
	{
		s_cache_mcc_fp = fopen(s_sel_file, "rb");
		if (s_cache_mcc_fp)
		{
			s_cache_mcc_rt = mcc_forge_browser_open(s_cache_mcc_fp, s_sel_file);
			if (s_cache_mcc_rt)
			{
				snprintf(s_cache_file, sizeof(s_cache_file), "%s", s_sel_file);
				s_cache_fmt = s_sel_fmt;
				return 1;
			}
			fclose(s_cache_mcc_fp);
			s_cache_mcc_fp = NULL;
		}
		return 0;
	}

	s_cache_donor = tag_import_pack_open(NULL, s_sel_file);
	if (!s_cache_donor)
		return 0;
	s_cache_tbuf = tag_import_pack_tags(s_cache_donor, &s_cache_tsz);
	if (!s_cache_tbuf || s_cache_tsz < 64u)
	{
		free_cached_donor();
		return 0;
	}
	{
		uint32_t inst_addr = pv_r32(s_cache_tbuf + 0x00u);
		s_cache_tcnt = pv_rs32(s_cache_tbuf + 0x0Cu);
		s_cache_inst_off = (s_sel_fmt == _openforge_fmt_xbox_v5) ? 0x24u : 0x28u;
		s_cache_tbase = (inst_addr >= s_cache_inst_off) ? (inst_addr - s_cache_inst_off) : 0x40440000u;
		s_cache_voff = (s_sel_fmt == _openforge_fmt_xbox_v5) ? 0u : pv_r32(s_cache_tbuf + 0x14u);
		s_cache_ioff = (s_sel_fmt == _openforge_fmt_xbox_v5) ? 0u : (s_cache_voff + pv_r32(s_cache_tbuf + 0x1Cu));
	}
	snprintf(s_cache_file, sizeof(s_cache_file), "%s", s_sel_file);
	s_cache_fmt = s_sel_fmt;
	return 1;
}

static void load_selected_pv_mesh(void)
{
	int ok = 0;
	int cache_rc;
	if (!s_dirty)
		return;
	if (!s_sel_path[0] || !s_sel_file[0])
	{
		s_dirty = 0;
		s_pv_kind = OF_PV_NONE;
		free_pv_mesh();
		return;
	}

	cache_rc = ensure_cached_donor_open();
	if (cache_rc < 0)
		return;

	s_dirty = 0;
	s_pv_kind = OF_PV_NONE;
	free_pv_mesh();
	s_turn_step = 0;

	if (cache_rc > 0)
	{
		if (s_cache_fmt == _openforge_fmt_mcc_v13 && s_cache_mcc_rt)
		{
			ok = extract_mesh_from_raw_tagbuf(
				mcc_forge_browser_raw_tags(s_cache_mcc_rt),
				(uint32_t)mcc_forge_browser_tag_data_size(s_cache_mcc_rt),
				(uint32_t)mcc_forge_browser_tag_base(s_cache_mcc_rt),
				0x28u,
				(int32_t)mcc_forge_browser_tag_count(s_cache_mcc_rt),
				s_sel_group, s_sel_path, 0u, 0u, NULL, s_cache_mcc_rt);
		}
		else if (s_cache_tbuf && s_cache_tsz >= 64u)
		{
			ok = extract_mesh_from_raw_tagbuf(
				s_cache_tbuf, (uint32_t)s_cache_tsz, s_cache_tbase, s_cache_inst_off, s_cache_tcnt,
				s_sel_group, s_sel_path, s_cache_voff, s_cache_ioff, s_cache_donor, NULL);
		}
	}

	if (!ok)
		build_fallback_cube_mesh();
	s_pv_last_upload_ms = 0;
}

/* ---------- Software Rasterizer + Procedural 3D FX/Light/Sound/Sky Visualizers */

static void pv_add_pixel(int x, int y, float add_r, float add_g, float add_b)
{
	uint32_t cur, nr, ng, nb;
	if (x <= 0 || x >= OF_TAG_PREVIEW_SIZE - 1 || y <= 0 || y >= OF_TAG_PREVIEW_SIZE - 1)
		return;
	cur = s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x];
	nr = ((cur >> 16) & 0xFFu) + (uint32_t)(add_r * 255.0f);
	ng = ((cur >> 8) & 0xFFu) + (uint32_t)(add_g * 255.0f);
	nb = (cur & 0xFFu) + (uint32_t)(add_b * 255.0f);
	if (nr > 255u) nr = 255u;
	if (ng > 255u) ng = 255u;
	if (nb > 255u) nb = 255u;
	s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x] = 0xFF000000u | (nr << 16) | (ng << 8) | nb;
}

static void pv_add_glow_disc(float cx, float cy, float rad, float r, float g, float b, float strength)
{
	int x0 = (int)floorf(cx - rad), x1 = (int)ceilf(cx + rad);
	int y0 = (int)floorf(cy - rad), y1 = (int)ceilf(cy + rad);
	float inv_r2 = (rad > 0.25f) ? (1.0f / (rad * rad)) : 1.0f;
	int x, y;
	if (x0 < 1) x0 = 1;
	if (y0 < 1) y0 = 1;
	if (x1 >= OF_TAG_PREVIEW_SIZE - 1) x1 = OF_TAG_PREVIEW_SIZE - 2;
	if (y1 >= OF_TAG_PREVIEW_SIZE - 1) y1 = OF_TAG_PREVIEW_SIZE - 2;
	for (y = y0; y <= y1; y++)
	{
		float dy = ((float)y + 0.5f) - cy;
		for (x = x0; x <= x1; x++)
		{
			float dx = ((float)x + 0.5f) - cx;
			float q = (dx * dx + dy * dy) * inv_r2;
			if (q < 1.0f)
			{
				float w = (1.0f - q);
				w = w * w * strength;
				pv_add_pixel(x, y, r * w, g * w, b * w);
			}
		}
	}
}

static void pv_add_line(float x0, float y0, float x1, float y1, float r, float g, float b, float strength)
{
	float dx = x1 - x0, dy = y1 - y0;
	int steps = (int)ceilf(fmaxf(fabsf(dx), fabsf(dy))) + 1;
	int s;
	if (steps > 256) steps = 256;
	for (s = 0; s <= steps; s++)
	{
		float t = (steps > 0) ? ((float)s / (float)steps) : 0.0f;
		float px = x0 + dx * t;
		float py = y0 + dy * t;
		pv_add_glow_disc(px, py, 1.8f, r, g, b, strength * 0.7f);
	}
}

static void pv_project_pt(float x, float y, float z, float ca, float sa, float ct, float st, float *ox, float *oy)
{
	float rx = x * ca - y * sa;
	float ry = x * sa + y * ca;
	*ox = (OF_TAG_PREVIEW_SIZE * 0.5f) + rx;
	*oy = (OF_TAG_PREVIEW_SIZE * 0.52f) - (ry * st + z * ct);
}

static void render_pv_backdrop(void)
{
	int x, y;
	for (y = 0; y < OF_TAG_PREVIEW_SIZE; y++)
	{
		for (x = 0; x < OF_TAG_PREVIEW_SIZE; x++)
		{
			s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x] = 0xFF07111Eu;
			s_pv_depth[y * OF_TAG_PREVIEW_SIZE + x] = 1e30f;
		}
	}
	for (x = 0; x < OF_TAG_PREVIEW_SIZE; x++)
	{
		s_pv_pixels[x] = 0xFF286098u;
		s_pv_pixels[(OF_TAG_PREVIEW_SIZE - 1) * OF_TAG_PREVIEW_SIZE + x] = 0xFF286098u;
	}
	for (y = 0; y < OF_TAG_PREVIEW_SIZE; y++)
	{
		s_pv_pixels[y * OF_TAG_PREVIEW_SIZE] = 0xFF286098u;
		s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + OF_TAG_PREVIEW_SIZE - 1] = 0xFF286098u;
	}
}

static void render_pv_fx_scene(float angle, float ca, float sa, float ct, float st)
{
	float t = (float)s_turn_step * 0.05f;
	float cx = OF_TAG_PREVIEW_SIZE * 0.5f;
	float cy = OF_TAG_PREVIEW_SIZE * 0.52f;
	float r = s_fx_col[0], g = s_fx_col[1], b = s_fx_col[2];
	float r2 = s_fx_col2[0], g2 = s_fx_col2[1], b2 = s_fx_col2[2];

	if (s_pv_kind == OF_PV_LIGHT)
	{
		int k;
		float pulse = 0.85f + 0.15f * sinf(t * 2.0f);
		/* Volumetric floor cone + soft inverse-square orb + rotating halo rays */
		pv_add_glow_disc(cx, cy + 28.0f, 44.0f, r * 0.35f, g * 0.35f, b * 0.35f, 0.55f);
		pv_add_glow_disc(cx, cy - 6.0f, 46.0f * pulse, r, g, b, 0.72f);
		pv_add_glow_disc(cx, cy - 6.0f, 16.0f * pulse, r2, g2, b2, 0.95f);
		pv_add_glow_disc(cx, cy - 6.0f, 7.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		for (k = 0; k < 8; k++)
		{
			float a = angle + (float)k * (6.2831853f / 8.0f);
			float px, py;
			pv_project_pt(cosf(a) * 34.0f, sinf(a) * 34.0f, -24.0f, ca, sa, ct, st, &px, &py);
			pv_add_line(cx, cy - 6.0f, px, py, r, g, b, 0.45f);
			pv_add_glow_disc(px, py, 4.0f, r2, g2, b2, 0.55f);
		}
		for (k = 0; k < 24; k++)
		{
			float a0 = (float)k * (6.2831853f / 24.0f);
			float a1 = (float)(k + 1) * (6.2831853f / 24.0f);
			float x0, y0, x1, y1;
			pv_project_pt(cosf(a0) * 38.0f, sinf(a0) * 38.0f, -28.0f, ca, sa, ct, st, &x0, &y0);
			pv_project_pt(cosf(a1) * 38.0f, sinf(a1) * 38.0f, -28.0f, ca, sa, ct, st, &x1, &y1);
			pv_add_line(x0, y0, x1, y1, r, g, b, 0.75f);
		}
		return;
	}

	if (s_pv_kind == OF_PV_EFFECT)
	{
		int k;
		float phase = fmodf(t * 0.45f, 1.0f);
		float ring_r = 8.0f + phase * 42.0f;
		float ring_a = 1.0f - phase;
		pv_add_glow_disc(cx, cy, 24.0f * (0.7f + 0.3f * sinf(t * 3.0f)), r, g, b, 0.85f);
		pv_add_glow_disc(cx, cy, 9.0f, r2, g2, b2, 1.0f);
		for (k = 0; k < 28; k++)
		{
			float a0 = (float)k * (6.2831853f / 28.0f);
			float a1 = (float)(k + 1) * (6.2831853f / 28.0f);
			float x0, y0, x1, y1;
			pv_project_pt(cosf(a0) * ring_r, sinf(a0) * ring_r, -6.0f, ca, sa, ct, st, &x0, &y0);
			pv_project_pt(cosf(a1) * ring_r, sinf(a1) * ring_r, -6.0f, ca, sa, ct, st, &x1, &y1);
			pv_add_line(x0, y0, x1, y1, r2, g2, b2, ring_a * 0.9f);
		}
		for (k = 0; k < 24; k++)
		{
			float p = fmodf(phase + (float)k * 0.13f, 1.0f);
			float theta = (float)k * 2.39996f + angle * 0.5f;
			float rr = 6.0f + p * 42.0f;
			float zz = (p - 0.3f) * 38.0f + sinf((float)k * 1.7f) * 12.0f;
			float px, py;
			pv_project_pt(cosf(theta) * rr, sinf(theta) * rr, zz, ca, sa, ct, st, &px, &py);
			pv_add_glow_disc(px, py, 5.0f * (1.1f - p * 0.6f), r2, g2, b2, (1.0f - p) * 0.95f);
		}
		return;
	}

	if (s_pv_kind == OF_PV_SOUND)
	{
		int w, k;
		pv_add_glow_disc(cx, cy, 18.0f, r, g, b, 0.8f);
		pv_add_glow_disc(cx, cy, 7.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		for (w = 0; w < 3; w++)
		{
			float ph = fmodf(t * 0.4f + (float)w / 3.0f, 1.0f);
			float rad = 10.0f + ph * 40.0f;
			float alpha = (1.0f - ph) * 0.95f;
			for (k = 0; k < 28; k++)
			{
				float a0 = (float)k * (6.2831853f / 28.0f);
				float a1 = (float)(k + 1) * (6.2831853f / 28.0f);
				float x0, y0, x1, y1;
				pv_project_pt(cosf(a0) * rad, sinf(a0) * rad, 0.0f, ca, sa, ct, st, &x0, &y0);
				pv_project_pt(cosf(a1) * rad, sinf(a1) * rad, 0.0f, ca, sa, ct, st, &x1, &y1);
				pv_add_line(x0, y0, x1, y1, r, g, b, alpha);
			}
		}
		return;
	}

	if (s_pv_kind == OF_PV_SKY)
	{
		int x, y, k;
		float sx = cx + cosf(angle * 0.5f) * 24.0f;
		float sy = 36.0f + sinf(angle * 0.5f) * 8.0f;
		for (y = 2; y < OF_TAG_PREVIEW_SIZE - 2; y++)
		{
			float fy = (float)y / (float)OF_TAG_PREVIEW_SIZE;
			float mix = fy * fy;
			float sr = r * (1.0f - mix) + r2 * mix;
			float sg = g * (1.0f - mix) + g2 * mix;
			float sb = b * (1.0f - mix) + b2 * mix;
			uint32_t col;
			if (fy > 0.65f) { sr *= 0.45f; sg *= 0.45f; sb *= 0.52f; }
			col = 0xFF000000u |
				((uint32_t)fminf(255.0f, sr * 255.0f) << 16) |
				((uint32_t)fminf(255.0f, sg * 255.0f) << 8) |
				(uint32_t)fminf(255.0f, sb * 255.0f);
			for (x = 2; x < OF_TAG_PREVIEW_SIZE - 2; x++)
				s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x] = col;
		}
		pv_add_glow_disc(sx, sy, 26.0f, 1.0f, 0.92f, 0.72f, 0.75f);
		pv_add_glow_disc(sx, sy, 8.0f, 1.0f, 1.0f, 0.95f, 1.0f);
		for (k = -3; k <= 3; k++)
		{
			float x0, y0, x1, y1;
			pv_project_pt((float)k * 16.0f, -48.0f, -20.0f, ca, sa, ct, st, &x0, &y0);
			pv_project_pt((float)k * 16.0f,  48.0f, -20.0f, ca, sa, ct, st, &x1, &y1);
			pv_add_line(x0, y0, x1, y1, 0.4f, 0.75f, 1.0f, 0.45f);
		}
		return;
	}

	if (s_pv_kind == OF_PV_LENS)
	{
		float sx = cx + sinf(angle * 0.7f) * 14.0f;
		float sy = cy - 4.0f + cosf(angle * 0.7f) * 8.0f;
		int k;
		pv_add_line(14.0f, sy, (float)(OF_TAG_PREVIEW_SIZE - 14), sy, r2, g2, b2, 0.8f);
		pv_add_glow_disc(sx, sy, 30.0f, r, g, b, 0.85f);
		pv_add_glow_disc(sx, sy, 10.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		for (k = 0; k < 6; k++)
		{
			float a = angle + (float)k * 1.0471975f;
			pv_add_line(sx, sy, sx + cosf(a) * 32.0f, sy + sinf(a) * 32.0f, 1.0f, 0.95f, 0.8f, 0.6f);
		}
		pv_add_glow_disc(cx - (sx - cx) * 1.4f, cy - (sy - cy) * 1.4f, 12.0f, r2, g2, b2, 0.55f);
		return;
	}

	if (s_pv_kind == OF_PV_WEATHER)
	{
		int k;
		if (s_fx_weather_mode == 1) /* Fog */
		{
			for (k = 0; k < 10; k++)
			{
				float px, py;
				float a = angle * 0.6f + (float)k * 0.628f;
				pv_project_pt(cosf(a) * 24.0f, sinf(a) * 24.0f, ((k % 3) - 1) * 10.0f, ca, sa, ct, st, &px, &py);
				pv_add_glow_disc(px, py, 24.0f, r2, g2, b2, 0.35f);
			}
		}
		else /* Rain / Wind */
		{
			for (k = 0; k < 28; k++)
			{
				float p = fmodf(t * 0.7f + (float)k * 0.17f, 1.0f);
				float gx = 16.0f + (float)((k * 37) % 96);
				float gy = 14.0f + p * 96.0f;
				float dx = (s_fx_weather_mode == 2) ? 18.0f : -5.0f;
				float dy = (s_fx_weather_mode == 2) ? 4.0f : 16.0f;
				pv_add_line(gx, gy, gx + dx, gy + dy, 0.45f, 0.82f, 1.0f, 0.75f);
			}
		}
		return;
	}

	if (s_pv_kind == OF_PV_DECAL)
	{
		int x, y;
		for (y = 26; y < OF_TAG_PREVIEW_SIZE - 26; y++)
		{
			for (x = 26; x < OF_TAG_PREVIEW_SIZE - 26; x++)
			{
				float u = (float)(x - 26) / (float)(OF_TAG_PREVIEW_SIZE - 52);
				float v = (float)(y - 26) / (float)(OF_TAG_PREVIEW_SIZE - 52);
				if (s_mesh.shader_count > 0 && s_mesh.shaders[0].pixels)
				{
					unsigned int rgba[4];
					sample_pv_shader_tex(0, u, v, rgba);
					s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x] =
						0xFF000000u | (rgba[0] << 16) | (rgba[1] << 8) | rgba[2];
				}
				else
				{
					float du = u - 0.5f, dv = v - 0.5f;
					float dist = sqrtf(du * du + dv * dv);
					if (dist < 0.45f)
					{
						float ring = (fabsf(dist - 0.35f) < 0.04f || dist < 0.14f) ? 1.0f : 0.4f;
						pv_add_pixel(x, y, r * ring, g * ring, b * ring);
					}
				}
			}
		}
		return;
	}
}

static void draw_pv_tri(
	float const a[3], float const b[3], float const c[3],
	float const ua[2], float const ub[2], float const uc[2],
	int16_t shdr_idx, float light, float rim, int textured)
{
	float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
	int x0, y0, x1, y1, x, y;
	float inv_area;
	uint32_t flat_col = 0;

	if (fabsf(area) < 0.001f) return;
	inv_area = 1.0f / area;

	if (!textured)
	{
		unsigned int base_r = s_mesh.is_fallback_cube ? 38u : 56u;
		unsigned int base_g = s_mesh.is_fallback_cube ? 98u : 82u;
		unsigned int base_b = s_mesh.is_fallback_cube ? 148u : 114u;
		unsigned int r = (unsigned int)((float)base_r + 125.0f * light + 55.0f * rim);
		unsigned int g = (unsigned int)((float)base_g + 135.0f * light + 35.0f * rim);
		unsigned int bl = (unsigned int)((float)base_b + 125.0f * light + 15.0f * rim);
		if (r > 255u) r = 255u;
		if (g > 255u) g = 255u;
		if (bl > 255u) bl = 255u;
		flat_col = 0xFF000000u | (r << 16) | (g << 8) | bl;
	}

	x0 = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
	x1 = (int)ceilf(fmaxf(a[0], fmaxf(b[0], c[0])));
	y0 = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
	y1 = (int)ceilf(fmaxf(a[1], fmaxf(b[1], c[1])));
	if (x0 < 1) x0 = 1;
	if (y0 < 1) y0 = 1;
	if (x1 >= OF_TAG_PREVIEW_SIZE - 1) x1 = OF_TAG_PREVIEW_SIZE - 2;
	if (y1 >= OF_TAG_PREVIEW_SIZE - 1) y1 = OF_TAG_PREVIEW_SIZE - 2;

	for (y = y0; y <= y1; y++)
	{
		float py = (float)y + 0.5f;
		for (x = x0; x <= x1; x++)
		{
			float px = (float)x + 0.5f;
			float w0 = ((b[0] - px) * (c[1] - py) - (b[1] - py) * (c[0] - px)) * inv_area;
			float w1 = ((c[0] - px) * (a[1] - py) - (c[1] - py) * (a[0] - px)) * inv_area;
			float w2 = 1.0f - w0 - w1;
			float z;
			int idx;
			if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
			z = w0 * a[2] + w1 * b[2] + w2 * c[2];
			idx = y * OF_TAG_PREVIEW_SIZE + x;
			if (z >= s_pv_depth[idx]) continue;
			s_pv_depth[idx] = z;
			if (textured)
			{
				unsigned int rgba[4];
				float shade = 0.34f + 0.76f * light + 0.16f * rim;
				unsigned int r, g, bl;
				sample_pv_shader_tex(shdr_idx, w0 * ua[0] + w1 * ub[0] + w2 * uc[0], w0 * ua[1] + w1 * ub[1] + w2 * uc[1], rgba);
				r = (unsigned int)((float)rgba[0] * shade);
				g = (unsigned int)((float)rgba[1] * shade);
				bl = (unsigned int)((float)rgba[2] * shade);
				if (r > 255u) r = 255u;
				if (g > 255u) g = 255u;
				if (bl > 255u) bl = 255u;
				s_pv_pixels[idx] = 0xFF000000u | (r << 16) | (g << 8) | bl;
			}
			else
			{
				s_pv_pixels[idx] = flat_col;
			}
		}
	}
}

static void render_pv_frame(void)
{
	long i;
	float angle = (float)s_turn_step * 0.03f;
	float ca = cosf(angle), sa = sinf(angle);
	float tilt = 0.34f, ct = cosf(tilt), st = sinf(tilt);
	float cx = OF_TAG_PREVIEW_SIZE * 0.5f, cy = OF_TAG_PREVIEW_SIZE * 0.52f;
	float fit = OF_TAG_PREVIEW_SIZE * 0.43f;
	float scale = s_radius > 0.0001f ? fit / s_radius : 1.0f;
	int textured = (s_mesh.shader_count > 0 && s_mesh.uv != NULL);

	render_pv_backdrop();

	if (s_pv_kind != OF_PV_MESH && s_pv_kind != OF_PV_FALLBACK_CUBE && s_pv_kind != OF_PV_NONE)
	{
		render_pv_fx_scene(angle, ca, sa, ct, st);
		return;
	}

	if (s_mesh.vtx_count <= 0 || s_mesh.tri_count <= 0)
		return;

	for (i = 0; i < s_mesh.tri_count; i++)
	{
		long i0 = s_mesh.tris[i][0], i1 = s_mesh.tris[i][1], i2 = s_mesh.tris[i][2];
		float const *pts[3] = { s_mesh.pos[i0], s_mesh.pos[i1], s_mesh.pos[i2] };
		float p[3][3];
		float ua[2] = { 0, 0 }, ub[2] = { 0, 0 }, uc[2] = { 0, 0 };
		float ux, uy, uz, vx, vy, vz, nx, ny, nz, len, light, rim;
		int16_t shdr = s_mesh.tri_shdr ? s_mesh.tri_shdr[i] : 0;
		int k;

		for (k = 0; k < 3; k++)
		{
			float px = (pts[k][0] - s_centre[0]) * scale;
			float py = (pts[k][1] - s_centre[1]) * scale;
			float pz = (pts[k][2] - s_centre[2]) * scale;
			float rx = px * ca - py * sa;
			float ry = px * sa + py * ca;
			p[k][0] = cx + rx;
			p[k][1] = cy - (ry * st + pz * ct);
			p[k][2] = ry * ct - pz * st;
		}

		ux = p[1][0] - p[0][0]; uy = p[1][1] - p[0][1]; uz = p[1][2] - p[0][2];
		vx = p[2][0] - p[0][0]; vy = p[2][1] - p[0][1]; vz = p[2][2] - p[0][2];
		nx = uy * vz - uz * vy; ny = uz * vx - ux * vz; nz = ux * vy - uy * vx;
		len = sqrtf(nx * nx + ny * ny + nz * nz);
		if (len <= 0.0001f) continue;
		nx /= len; ny /= len; nz /= len;
		if (nz > 0.0f) { nx = -nx; ny = -ny; nz = -nz; }
		light = fmaxf(0.0f, -0.40f * nx - 0.50f * ny - 0.77f * nz);
		rim = fmaxf(0.0f, 1.0f + nz);
		if (textured)
		{
			ua[0] = s_mesh.uv[i0][0]; ua[1] = s_mesh.uv[i0][1];
			ub[0] = s_mesh.uv[i1][0]; ub[1] = s_mesh.uv[i1][1];
			uc[0] = s_mesh.uv[i2][0]; uc[1] = s_mesh.uv[i2][1];
		}
		draw_pv_tri(p[0], p[1], p[2], ua, ub, uc, shdr, light, rim, textured);
	}
}

void openforge_tag_preview_select(
	uint32_t group_tag,
	char const *tag_path,
	char const *source_file,
	uint32_t source_format)
{
	if (s_sel_group == group_tag &&
		s_sel_fmt == source_format &&
		_stricmp(s_sel_path, tag_path ? tag_path : "") == 0 &&
		_stricmp(s_sel_file, source_file ? source_file : "") == 0)
	{
		return;
	}
	s_sel_group = group_tag;
	s_sel_fmt = source_format;
	snprintf(s_sel_path, sizeof(s_sel_path), "%s", tag_path ? tag_path : "");
	snprintf(s_sel_file, sizeof(s_sel_file), "%s", source_file ? source_file : "");
	s_sel_change_ms = (unsigned long)GetTickCount();
	s_dirty = 1;
}

void openforge_tag_preview_clear(void)
{
	s_sel_group = 0;
	s_sel_path[0] = '\0';
	s_sel_file[0] = '\0';
	s_sel_fmt = 0;
	s_dirty = 0;
	s_pv_kind = OF_PV_NONE;
	s_sel_change_ms = 0;
	s_pv_last_upload_ms = 0;
	free_pv_mesh();
	free_cached_donor();
	if (s_pv_bmp)
	{
		bitmap_delete(s_pv_bmp);
		s_pv_bmp = NULL;
	}
}

static void upload_pv_pixels_to_bitmap(struct bitmap_data *bmp)
{
	uint32_t *mip0;
	short m, pw = OF_TAG_PREVIEW_SIZE, ph = OF_TAG_PREVIEW_SIZE;
	uint32_t const *prev_mip;

	if (!bmp || !bmp->base_address)
		return;
	mip0 = (uint32_t *)bitmap_mipmap_address(bmp, 0);
	if (!mip0)
		return;
	memcpy(mip0, s_pv_pixels, sizeof(s_pv_pixels));
	prev_mip = mip0;

	/* Downsample mips 1..mipmap_count so hardware filtering never reads uninitialized mip memory */
	for (m = 1; m <= (short)bmp->mipmap_count; m++)
	{
		short nw = (pw > 1) ? (short)(pw >> 1) : 1;
		short nh = (ph > 1) ? (short)(ph >> 1) : 1;
		uint32_t *dst = (uint32_t *)bitmap_mipmap_address(bmp, m);
		short x, y;
		if (dst && prev_mip)
		{
			for (y = 0; y < nh; y++)
			{
				short sy = (short)((y * 2 < ph) ? (y * 2) : (ph - 1));
				for (x = 0; x < nw; x++)
				{
					short sx = (short)((x * 2 < pw) ? (x * 2) : (pw - 1));
					dst[y * nw + x] = prev_mip[sy * pw + sx];
				}
			}
			prev_mip = dst;
		}
		pw = nw;
		ph = nh;
	}
	bitmap_rebuild(bmp);
}

struct bitmap_data *openforge_tag_preview_picture(void)
{
	unsigned long now_ms;
	load_selected_pv_mesh();
	if (s_pv_kind == OF_PV_NONE)
		return NULL;
	if (!s_pv_bmp)
	{
		s_pv_bmp = bitmap_2d_new(OF_TAG_PREVIEW_SIZE, OF_TAG_PREVIEW_SIZE, 7, 11);
		if (!s_pv_bmp || !s_pv_bmp->base_address)
		{
			if (s_pv_bmp)
			{
				bitmap_delete(s_pv_bmp);
				s_pv_bmp = NULL;
			}
			return NULL;
		}
		s_pv_last_upload_ms = 0;
	}
	now_ms = (unsigned long)GetTickCount();
	if (s_pv_last_upload_ms == 0 || (now_ms - s_pv_last_upload_ms) >= 33u)
	{
		render_pv_frame();
		upload_pv_pixels_to_bitmap(s_pv_bmp);
		s_turn_step++;
		s_pv_last_upload_ms = now_ms;
	}
	return s_pv_bmp->hardware_format ? s_pv_bmp : NULL;
}

int openforge_tag_preview_has_model(void)
{
	return (s_pv_kind == OF_PV_MESH && s_mesh.vtx_count > 0 && !s_mesh.is_fallback_cube);
}

int openforge_tag_preview_is_loading(void)
{
	return (s_dirty && s_sel_file[0] && _stricmp(s_sel_file, s_cache_file) != 0) ? 1 : 0;
}

char const *openforge_tag_preview_kind_label(void)
{
	switch (s_pv_kind)
	{
	case OF_PV_MESH:    return "3D Mesh Preview";
	case OF_PV_LIGHT:   return "Light Emitter Preview";
	case OF_PV_EFFECT:  return "FX Burst Preview";
	case OF_PV_SOUND:   return "Audio Emitter Preview";
	case OF_PV_SKY:     return "Sky Dome Preview";
	case OF_PV_LENS:    return "Lens Flare Preview";
	case OF_PV_WEATHER: return "Weather FX Preview";
	case OF_PV_DECAL:   return "Decal Surface Preview";
	default:            return "Tag Descriptor";
	}
}
