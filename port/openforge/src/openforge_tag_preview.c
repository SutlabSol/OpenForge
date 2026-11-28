/*
 * OPENFORGE_TAG_PREVIEW.C
 *
 * Spinning 128x128 software 3D model preview rasterizer for Xbox v5, CE v609,
 * PC v7, and MCC v13 donor maps. Adapts CPU Z-buffer & DXT/ARGB sampling into
 * an a8r8g8b8 bitmap uploaded via bitmap_rebuild().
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

struct of_pv_mesh
{
	float (*pos)[3];
	float (*nrm)[3];
	float (*uv)[2];
	long vtx_count;
	long (*tris)[3];
	long tri_count;
	uint8_t *tex_pixels;
	int tex_w;
	int tex_h;
	int tex_fmt;
	int tex_is_xbox_swiz;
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
	free(s_mesh.pos);
	free(s_mesh.nrm);
	free(s_mesh.uv);
	free(s_mesh.tris);
	free(s_mesh.tex_pixels);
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

static void sample_pv_tex(float u, float v, unsigned int rgba[4])
{
	int x, y;
	rgba[0] = 150; rgba[1] = 185; rgba[2] = 225; rgba[3] = 255;
	if (!s_mesh.tex_pixels || s_mesh.tex_w <= 0 || s_mesh.tex_h <= 0)
		return;
	u -= floorf(u);
	v -= floorf(v);
	x = (int)(u * (float)s_mesh.tex_w);
	y = (int)(v * (float)s_mesh.tex_h);
	if (x < 0) x = 0; if (x >= s_mesh.tex_w) x = s_mesh.tex_w - 1;
	if (y < 0) y = 0; if (y >= s_mesh.tex_h) y = s_mesh.tex_h - 1;

	if (s_mesh.tex_fmt == 14) /* DXT1 */
	{
		int bw = (s_mesh.tex_w + 3) / 4;
		uint8_t const *blk = s_mesh.tex_pixels + ((y / 4) * bw + (x / 4)) * 8;
		sample_dxt_color(blk, x & 3, y & 3, rgba, &rgba[3]);
	}
	else if (s_mesh.tex_fmt == 15) /* DXT3 */
	{
		int bw = (s_mesh.tex_w + 3) / 4;
		uint8_t const *blk = s_mesh.tex_pixels + ((y / 4) * bw + (x / 4)) * 16;
		unsigned int unused = 255;
		int bit = ((y & 3) * 4 + (x & 3)) * 4;
		sample_dxt_color(blk + 8, x & 3, y & 3, rgba, &unused);
		rgba[3] = ((blk[bit >> 3] >> (bit & 4)) & 15u) * 17u;
	}
	else if (s_mesh.tex_fmt == 16) /* DXT5 */
	{
		int bw = (s_mesh.tex_w + 3) / 4;
		uint8_t const *blk = s_mesh.tex_pixels + ((y / 4) * bw + (x / 4)) * 16;
		unsigned int unused = 255;
		sample_dxt_color(blk + 8, x & 3, y & 3, rgba, &unused);
		rgba[3] = 255;
	}
	else if (s_mesh.tex_fmt == 6) /* R5G6B5 */
	{
		size_t p = (size_t)(y * s_mesh.tex_w + x) * 2u;
		unpack_rgb565((unsigned int)s_mesh.tex_pixels[p] | ((unsigned int)s_mesh.tex_pixels[p + 1] << 8), rgba);
	}
	else if (s_mesh.tex_fmt == 10 || s_mesh.tex_fmt == 11) /* A8R8G8B8 / X8R8G8B8 */
	{
		size_t p = (size_t)(y * s_mesh.tex_w + x) * 4u;
		rgba[2] = s_mesh.tex_pixels[p + 0];
		rgba[1] = s_mesh.tex_pixels[p + 1];
		rgba[0] = s_mesh.tex_pixels[p + 2];
		rgba[3] = (s_mesh.tex_fmt == 11) ? s_mesh.tex_pixels[p + 3] : 255u;
	}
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
	int32_t node_cnt, geom_cnt;
	int32_t part_cnt;
	uint32_t geom_off, part_addr, part_stride;
	uint8_t const *part0;
	int32_t tri_cnt, vtx_cnt;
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
	if (daddr < tag_base || (daddr - tag_base) + 0x40u > tag_sz)
		return 0;

	if (grp == 'mode' || grp == 'mod2')
		mod_idx = root_idx;
	else if (grp == 'actv')
	{
		int32_t unit_h = pv_rs32(tag_buf + (daddr - tag_base) + 0x14u + 12u);
		int32_t ui = (unit_h != -1) ? (unit_h & 0xFFFF) : -1;
		if (ui >= 0 && ui < tag_count)
		{
			uint32_t uda = pv_r32(tag_buf + inst_off + (uint32_t)ui * 32u + 0x14u);
			if (uda >= tag_base && (uda - tag_base) + 0x40u <= tag_sz)
				mod_idx = pv_rs32(tag_buf + (uda - tag_base) + 0x34u) & 0xFFFF;
		}
	}
	else
	{
		int32_t mh = pv_rs32(tag_buf + (daddr - tag_base) + 0x34u);
		if (mh != -1) mod_idx = mh & 0xFFFF;
	}

	if (mod_idx < 0 || mod_idx >= tag_count)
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

	/* Prefer highest LOD geometry referenced by regions[0].permutations[0].super_high (+0x40), else first valid geometry */
	{
		int32_t target_geom = 0;
		int32_t reg_cnt = pv_rs32(mod_def + 0xC4u);
		uint32_t reg_addr = pv_r32(mod_def + 0xC8u);
		if (reg_cnt > 0 && reg_addr >= tag_base && (reg_addr - tag_base) + 72u <= tag_sz)
		{
			uint8_t const *reg0 = tag_buf + (reg_addr - tag_base);
			int32_t perm_cnt = pv_rs32(reg0 + 64u);
			uint32_t perm_addr = pv_r32(reg0 + 68u);
			if (perm_cnt > 0 && perm_addr >= tag_base && (perm_addr - tag_base) + 88u <= tag_sz)
			{
				int16_t hi = pv_rs16(tag_buf + (perm_addr - tag_base) + 0x40u);
				if (hi >= 0 && hi < geom_cnt)
					target_geom = hi;
			}
		}

		part_stride = is_mode ? 104u : 132u;
		part_cnt = 0;
		part_addr = 0;
		if (target_geom >= 0 && target_geom < geom_cnt &&
			(geom_addr - tag_base) + (uint32_t)(target_geom + 1) * 48u <= tag_sz)
		{
			geom_off = (geom_addr - tag_base) + (uint32_t)target_geom * 48u;
			part_cnt = pv_rs32(tag_buf + geom_off + 36u);
			part_addr = pv_r32(tag_buf + geom_off + 40u);
		}
		if (part_cnt <= 0 || part_addr < tag_base || (part_addr - tag_base) + part_stride > tag_sz)
		{
			int32_t gi;
			part_cnt = 0;
			part_addr = 0;
			for (gi = geom_cnt - 1; gi >= 0; gi--)
			{
				if ((geom_addr - tag_base) + (uint32_t)(gi + 1) * 48u > tag_sz)
					continue;
				geom_off = (geom_addr - tag_base) + (uint32_t)gi * 48u;
				int32_t pc = pv_rs32(tag_buf + geom_off + 36u);
				uint32_t pa = pv_r32(tag_buf + geom_off + 40u);
				if (pc > 0 && pa >= tag_base && (pa - tag_base) + part_stride <= tag_sz)
				{
					part_cnt = pc;
					part_addr = pa;
					break;
				}
			}
		}
		if (part_cnt <= 0 || part_addr < tag_base || (part_addr - tag_base) + part_stride > tag_sz)
			return 0;
	}

	/* Merge all parts in LOD 0 up to 4096 vertices */
	{
		long total_v = 0, total_t = 0;
		int p_idx;
		uint32_t p_base = part_addr - tag_base;

		for (p_idx = 0; p_idx < part_cnt && p_idx < 16; p_idx++)
		{
			part0 = tag_buf + p_base + (uint32_t)p_idx * part_stride;
			tri_cnt = pv_rs32(part0 + 0x48u);
			vtx_cnt = pv_rs32(part0 + 0x58u);
			if (tri_cnt > 0 && vtx_cnt >= 3 && total_v + vtx_cnt <= 8192)
			{
				total_v += vtx_cnt;
				total_t += tri_cnt;
			}
		}
		if (total_v < 3 || total_t < 1)
			return 0;

		s_mesh.pos = (float (*)[3])calloc((size_t)total_v, sizeof(float[3]));
		s_mesh.nrm = (float (*)[3])calloc((size_t)total_v, sizeof(float[3]));
		s_mesh.uv = (float (*)[2])calloc((size_t)total_v, sizeof(float[2]));
		s_mesh.tris = (long (*)[3])calloc((size_t)total_t * 2u, sizeof(long[3]));
		if (!s_mesh.pos || !s_mesh.nrm || !s_mesh.uv || !s_mesh.tris)
			return 0;

		for (p_idx = 0; p_idx < part_cnt && p_idx < 16; p_idx++)
		{
			part0 = tag_buf + p_base + (uint32_t)p_idx * part_stride;
			tri_cnt = pv_rs32(part0 + 0x48u);
			vtx_cnt = pv_rs32(part0 + 0x58u);
			if (tri_cnt <= 0 || vtx_cnt < 3 || s_mesh.vtx_count + vtx_cnt > total_v)
				continue;
			uint32_t ic = (uint32_t)tri_cnt + 2u;
			int ok_read = 0;
			int16_t vtype = pv_rs16(part0 + 0x54u);
			uint32_t vstride = (is_mode && vtype == 5) ? 32u : 68u;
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
				for (t = 0; t + 2u < ic; t++)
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
					s_mesh.tri_count++;
				}
				s_mesh.vtx_count += vtx_cnt;
			}
			free(v_raw); free(i_raw); v_raw = NULL; i_raw = NULL;
		}
	}

	/* Try loading shader 0 base diffuse texture */
	{
		int32_t shdr_cnt = pv_rs32(mod_def + 0xDCu);
		uint32_t shdr_addr = pv_r32(mod_def + 0xE0u);
		if (shdr_cnt > 0 && shdr_addr >= tag_base && (shdr_addr - tag_base) + 32u <= tag_sz)
		{
			int32_t sh_h = pv_rs32(tag_buf + (shdr_addr - tag_base) + 12u);
			int32_t sh_idx = (sh_h != -1) ? (sh_h & 0xFFFF) : -1;
			if (sh_idx >= 0 && sh_idx < tag_count)
			{
				uint8_t const *si = tag_buf + inst_off + (uint32_t)sh_idx * 32u;
				uint32_t sg = pv_r32(si);
				uint32_t sda = pv_r32(si + 0x14u);
				if (sg == 'soso' && sda >= tag_base && (sda - tag_base) + 0xC0u <= tag_sz)
				{
					int32_t bm_h = pv_rs32(tag_buf + (sda - tag_base) + 0xB0u);
					int32_t bi = (bm_h != -1) ? (bm_h & 0xFFFF) : -1;
					if (bi >= 0 && bi < tag_count)
					{
						uint8_t const *bmi = tag_buf + inst_off + (uint32_t)bi * 32u;
						uint32_t bda = pv_r32(bmi + 0x14u);
						uint32_t bna = pv_r32(bmi + 0x10u);
						char const *bname = (bna >= tag_base && (bna - tag_base) < tag_sz)
							? (char const *)(tag_buf + (bna - tag_base)) : "bitm";
						if (bda >= tag_base && (bda - tag_base) + 0x6Cu <= tag_sz)
						{
							int32_t b_cnt = pv_rs32(tag_buf + (bda - tag_base) + 0x60u);
							uint32_t b_addr = pv_r32(tag_buf + (bda - tag_base) + 0x64u);
							if (b_cnt > 0 && b_addr >= tag_base && (b_addr - tag_base) + 48u <= tag_sz)
							{
								uint8_t const *bd = tag_buf + (b_addr - tag_base);
								int w = pv_rs16(bd + 4u);
								int h = pv_rs16(bd + 6u);
								int fmt = pv_rs16(bd + 12u);
								uint16_t bflg = pv_r16(bd + 14u);
								uint32_t po = pv_r32(bd + 24u) & 0x7FFFFFFFu;
								uint32_t ps = pv_r32(bd + 28u);
								if (w > 0 && w <= 512 && h > 0 && h <= 512 && ps > 0 && ps <= 2u * 1024u * 1024u &&
									(fmt == 14 || fmt == 15 || fmt == 16 || fmt == 10 || fmt == 11 || fmt == 6))
								{
									uint8_t *px = (uint8_t *)malloc(ps);
									int ok_t = 0;
									if (px)
									{
										if (mcc_rt)
											ok_t = mcc_forge_browser_read_media(mcc_rt, 0, bname, 0u, (bflg & 0x100u) != 0, po, ps, px);
										else if (donor && !(bflg & 0x100u))
											ok_t = (tag_import_pack_read(donor, (long)po, (long)ps, px) == (long)ps);
									}
									if (ok_t)
									{
										s_mesh.tex_pixels = px;
										s_mesh.tex_w = w;
										s_mesh.tex_h = h;
										s_mesh.tex_fmt = fmt;
									}
									else
										free(px);
								}
							}
						}
					}
				}
			}
		}
	}

	measure_pv_mesh();
	return (s_mesh.vtx_count > 0 && s_mesh.tri_count > 0);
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
		free_pv_mesh();
		return;
	}

	cache_rc = ensure_cached_donor_open();
	if (cache_rc < 0)
	{
		/* Still within 140ms cross-map debounce: show previous/waiting smoothly without blocking */
		return;
	}

	s_dirty = 0;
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

static void draw_pv_tri(
	float const a[3], float const b[3], float const c[3],
	float const ua[2], float const ub[2], float const uc[2],
	float light, float rim, int textured)
{
	float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
	int x0, y0, x1, y1, x, y;
	float inv_area;
	uint32_t flat_col = 0;

	if (fabsf(area) < 0.001f) return;
	inv_area = 1.0f / area;

	if (!textured)
	{
		unsigned int base_r = s_mesh.is_fallback_cube ? 38u : 46u;
		unsigned int base_g = s_mesh.is_fallback_cube ? 98u : 72u;
		unsigned int base_b = s_mesh.is_fallback_cube ? 148u : 104u;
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
				float shade = 0.30f + 0.78f * light + 0.16f * rim;
				unsigned int r, g, bl;
				sample_pv_tex(w0 * ua[0] + w1 * ub[0] + w2 * uc[0], w0 * ua[1] + w1 * ub[1] + w2 * uc[1], rgba);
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
	int x, y;
	long i;
	float angle = (float)s_turn_step * 0.03f;
	float ca = cosf(angle), sa = sinf(angle);
	float tilt = 0.34f, ct = cosf(tilt), st = sinf(tilt);
	float cx = OF_TAG_PREVIEW_SIZE * 0.5f, cy = OF_TAG_PREVIEW_SIZE * 0.52f;
	float fit = OF_TAG_PREVIEW_SIZE * 0.43f;
	float scale = s_radius > 0.0001f ? fit / s_radius : 1.0f;
	int textured = (s_mesh.tex_pixels != NULL && s_mesh.uv != NULL);

	for (y = 0; y < OF_TAG_PREVIEW_SIZE; y++)
	{
		for (x = 0; x < OF_TAG_PREVIEW_SIZE; x++)
		{
			s_pv_pixels[y * OF_TAG_PREVIEW_SIZE + x] = 0xE007111Eu;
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

	if (s_mesh.vtx_count <= 0 || s_mesh.tri_count <= 0)
		return;

	for (i = 0; i < s_mesh.tri_count; i++)
	{
		long i0 = s_mesh.tris[i][0], i1 = s_mesh.tris[i][1], i2 = s_mesh.tris[i][2];
		float const *pts[3] = { s_mesh.pos[i0], s_mesh.pos[i1], s_mesh.pos[i2] };
		float p[3][3];
		float ua[2] = { 0, 0 }, ub[2] = { 0, 0 }, uc[2] = { 0, 0 };
		float ux, uy, uz, vx, vy, vz, nx, ny, nz, len, light, rim;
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
		draw_pv_tri(p[0], p[1], p[2], ua, ub, uc, light, rim, textured);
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
	if (s_mesh.vtx_count <= 0 || s_mesh.tri_count <= 0)
		return NULL;
	if (!s_pv_bmp)
	{
		s_pv_bmp = bitmap_2d_new(OF_TAG_PREVIEW_SIZE, OF_TAG_PREVIEW_SIZE, 7, 11);
		if (!s_pv_bmp || !s_pv_bmp->base_address)
			return NULL;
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
	return (s_mesh.vtx_count > 0 && !s_mesh.is_fallback_cube);
}

int openforge_tag_preview_is_loading(void)
{
	return (s_dirty && s_sel_file[0] && _stricmp(s_sel_file, s_cache_file) != 0) ? 1 : 0;
}
