/*
 * OPENFORGE_COSMETICS_IO.C
 *
 * Platform-layer PNG decoder and 64x64 Halo emblem atlas compositor for OpenForge.
 * Compiled with platform_cflags so standard C/PNG headers work cleanly without
 * mixing XDK/game definitions.
 */

#include "png_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OF_COS_MAX_PNG_BYTES (8u * 1024u * 1024u)
#define OF_COS_MAX_DIM       4096u
#define OF_COS_MAX_RGBA      (16u * 1024u * 1024u)

static const unsigned char k_halo_colors[18][3] = {
	{ 236, 236, 236 }, /*  0 White   */
	{  38,  38,  42 }, /*  1 Black   */
	{ 214,  43,  43 }, /*  2 Red     */
	{  36,  94, 224 }, /*  3 Blue    */
	{ 126, 132, 140 }, /*  4 Gray    */
	{ 240, 200,  41 }, /*  5 Yellow  */
	{  51, 166,  60 }, /*  6 Green   */
	{ 242, 120, 176 }, /*  7 Pink    */
	{ 133,  60, 196 }, /*  8 Purple  */
	{  41, 212, 230 }, /*  9 Cyan    */
	{  31,  66, 166 }, /* 10 Cobalt  */
	{ 240, 128,  31 }, /* 11 Orange  */
	{  31, 150, 140 }, /* 12 Teal    */
	{  94, 128,  73 }, /* 13 Sage    */
	{ 117,  78,  48 }, /* 14 Brown   */
	{ 199, 176, 128 }, /* 15 Tan     */
	{ 130,  28,  38 }, /* 16 Maroon  */
	{ 240, 115, 107 }  /* 17 Salmon  */
};

static unsigned char *of_read_file_bytes(char const *path, unsigned long max_bytes, unsigned long *out_size)
{
	FILE *f;
	long sz;
	unsigned char *buf;
	size_t n;

	if (out_size)
		*out_size = 0;
	if (!path || !path[0])
		return NULL;
	f = fopen(path, "rb");
	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0)
	{
		fclose(f);
		return NULL;
	}
	sz = ftell(f);
	if (sz <= 0 || (unsigned long)sz > max_bytes || fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return NULL;
	}
	buf = (unsigned char *)malloc((size_t)sz);
	if (!buf)
	{
		fclose(f);
		return NULL;
	}
	n = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	if (n != (size_t)sz)
	{
		free(buf);
		return NULL;
	}
	if (out_size)
		*out_size = (unsigned long)sz;
	return buf;
}

unsigned char *openforge_cosmetics_decode_png_file(char const *path, unsigned long *out_w, unsigned long *out_h)
{
	unsigned long sz = 0;
	unsigned char *raw;
	unsigned char *rgba;

	if (out_w) *out_w = 0;
	if (out_h) *out_h = 0;
	raw = of_read_file_bytes(path, OF_COS_MAX_PNG_BYTES, &sz);
	if (!raw)
		return NULL;
	rgba = png_decode_rgba(raw, sz, OF_COS_MAX_PNG_BYTES, OF_COS_MAX_DIM, OF_COS_MAX_RGBA, out_w, out_h);
	free(raw);
	return rgba;
}

static void of_blend_over(float *dr, float *dg, float *db, float *da,
	float sr, float sg, float sb, float sa)
{
	float inv;

	if (sa <= 0.0f)
		return;
	if (sa > 1.0f)
		sa = 1.0f;
	inv = 1.0f - sa;
	/* Accumulate premultiplied RGB + alpha in normalized 0..1 */
	*dr = sr * sa + (*dr) * inv;
	*dg = sg * sa + (*dg) * inv;
	*db = sb * sa + (*db) * inv;
	*da = sa + (*da) * inv;
}

static unsigned char of_float_to_u8(float v)
{
	int iv;
	if (v <= 0.0f)
		return 0;
	if (v >= 1.0f)
		return 255;
	iv = (int)(v * 255.0f + 0.5f);
	return (unsigned char)(iv > 255 ? 255 : (iv < 0 ? 0 : iv));
}

unsigned char *openforge_cosmetics_compose_emblem_64(
	char const *fg_atlas_path,
	char const *bg_atlas_path,
	int fg,
	int bg,
	int secondary_layer,
	int c1,
	int c2,
	int c3,
	int *out_atlas_too_small)
{
	unsigned long fg_w = 0, fg_h = 0, bg_w = 0, bg_h = 0;
	unsigned char *fg_px = NULL;
	unsigned char *bg_px = NULL;
	unsigned char *out = NULL;
	unsigned long fg_tx, fg_ty, bg_tx = 0, bg_ty = 0;
	int use_bg = 0;
	int px, py;
	int idx1, idx2, idx3;

	if (out_atlas_too_small)
		*out_atlas_too_small = 0;
	if (!fg_atlas_path || !fg_atlas_path[0])
		return NULL;
	fg_px = openforge_cosmetics_decode_png_file(fg_atlas_path, &fg_w, &fg_h);
	if (!fg_px || fg_w < 64 || fg_h < 64)
	{
		free(fg_px);
		return NULL;
	}
	if (fg < 0)
		fg = 0;
	if (fg >= 196)
		fg = 195;
	fg_tx = (unsigned long)(fg % 16) * 64u;
	fg_ty = (unsigned long)(fg / 16) * 64u;
	if (fg_tx + 64u > fg_w || fg_ty + 64u > fg_h)
	{
		if (out_atlas_too_small)
			*out_atlas_too_small = 1;
		fg_tx = 0;
		fg_ty = 0;
	}

	if (bg > 0 && bg_atlas_path && bg_atlas_path[0])
	{
		bg_px = openforge_cosmetics_decode_png_file(bg_atlas_path, &bg_w, &bg_h);
		if (bg_px && bg_w >= 64 && bg_h >= 64)
		{
			bg_tx = (unsigned long)(bg % 4) * 64u;
			bg_ty = (unsigned long)(bg / 4) * 64u;
			if (bg_tx + 64u <= bg_w && bg_ty + 64u <= bg_h)
				use_bg = 1;
		}
	}

	idx1 = (c1 >= 0 && c1 < 18) ? c1 : 0;
	idx2 = (c2 >= 0 && c2 < 18) ? c2 : 0;
	idx3 = (c3 >= 0 && c3 < 18) ? c3 : 0;

	out = (unsigned char *)calloc(64u * 64u * 4u, 1);
	if (!out)
	{
		free(fg_px);
		free(bg_px);
		return NULL;
	}

	for (py = 0; py < 64; py++)
	{
		for (px = 0; px < 64; px++)
		{
			float dr = 0.0f, dg = 0.0f, db = 0.0f, da = 0.0f;
			const unsigned char *p;
			unsigned char *dst;

			if (use_bg)
			{
				const unsigned char *bp = bg_px + (((bg_ty + (unsigned long)py) * bg_w + (bg_tx + (unsigned long)px)) * 4u);
				unsigned char ba = bp[0];
				unsigned char blum = bp[1];
				if (ba > 0)
				{
					float bg_r = (float)k_halo_colors[idx3][0] / 255.0f;
					float bg_g = (float)k_halo_colors[idx3][1] / 255.0f;
					float bg_b = (float)k_halo_colors[idx3][2] / 255.0f;
					float sr, sg, sb;
					if (blum <= 24)
					{
						sr = 6.0f / 255.0f;
						sg = 10.0f / 255.0f;
						sb = 18.0f / 255.0f;
					}
					else if (blum <= 165)
					{
						float sh = (float)blum / 148.0f;
						sr = bg_r * sh;
						sg = bg_g * sh;
						sb = bg_b * sh;
					}
					else
					{
						float st = (float)(blum - 165) / 90.0f;
						float br = bg_r * 1.12f;
						float bgc = bg_g * 1.12f;
						float bb = bg_b * 1.12f;
						if (br > 1.0f) br = 1.0f;
						if (bgc > 1.0f) bgc = 1.0f;
						if (bb > 1.0f) bb = 1.0f;
						sr = br + (1.0f - br) * st * 0.85f;
						sg = bgc + (1.0f - bgc) * st * 0.85f;
						sb = bb + (1.0f - bb) * st * 0.85f;
					}
					if (sr > 1.0f) sr = 1.0f;
					if (sg > 1.0f) sg = 1.0f;
					if (sb > 1.0f) sb = 1.0f;
					of_blend_over(&dr, &dg, &db, &da, sr, sg, sb, (float)ba / 255.0f);
				}
			}

			/* Subtle drop shadow at (px - 1, py - 2) matching FaberSuite fs_cosmetics */
			if (px >= 1 && py >= 2)
			{
				const unsigned char *sp = fg_px + (((fg_ty + (unsigned long)(py - 2)) * fg_w + (fg_tx + (unsigned long)(px - 1))) * 4u);
				unsigned char sb0 = sp[0];
				unsigned char scls = (unsigned char)(sb0 >> 6);
				unsigned char sa6 = (unsigned char)(sb0 & 63u);
				if (scls != 0u && sa6 > 0u && !(scls == 2u && !secondary_layer))
				{
					float sh_a = ((float)sa6 / 63.0f) * 0.55f;
					of_blend_over(&dr, &dg, &db, &da, 4.0f / 255.0f, 8.0f / 255.0f, 16.0f / 255.0f, sh_a);
				}
			}

			p = fg_px + (((fg_ty + (unsigned long)py) * fg_w + (fg_tx + (unsigned long)px)) * 4u);
			{
				unsigned char b0 = p[0];
				unsigned char lum = p[1];
				unsigned char cls = (unsigned char)(b0 >> 6);
				unsigned char a6 = (unsigned char)(b0 & 63u);
				if (cls != 0u && a6 > 0u && !(cls == 2u && !secondary_layer))
				{
					float sa = (float)a6 / 63.0f;
					float flum = (float)lum / 255.0f;
					float sr, sg, sb;
					if (cls == 3u)
					{
						sr = 8.0f / 255.0f;
						sg = 12.0f / 255.0f;
						sb = 20.0f / 255.0f;
					}
					else if (cls == 2u)
					{
						float sh = 0.28f + 0.72f * flum;
						float sp = (flum > 0.88f) ? (flum - 0.88f) * 1.4f : 0.0f;
						sr = ((float)k_halo_colors[idx2][0] / 255.0f) * sh + sp;
						sg = ((float)k_halo_colors[idx2][1] / 255.0f) * sh + sp;
						sb = ((float)k_halo_colors[idx2][2] / 255.0f) * sh + sp;
					}
					else
					{
						float sh = 0.22f + 0.78f * flum;
						float sp = (flum > 0.90f) ? (flum - 0.90f) * 1.6f : 0.0f;
						sr = ((float)k_halo_colors[idx1][0] / 255.0f) * sh + sp;
						sg = ((float)k_halo_colors[idx1][1] / 255.0f) * sh + sp;
						sb = ((float)k_halo_colors[idx1][2] / 255.0f) * sh + sp;
					}
					if (sr > 1.0f) sr = 1.0f;
					if (sg > 1.0f) sg = 1.0f;
					if (sb > 1.0f) sb = 1.0f;
					of_blend_over(&dr, &dg, &db, &da, sr, sg, sb, sa);
				}
			}

			dst = out + ((size_t)py * 64u + (size_t)px) * 4u;
			if (da > 0.001f)
			{
				/* Un-premultiply back to straight RGBA8 for standard GL SRC_ALPHA blending */
				dst[0] = of_float_to_u8(dr / da);
				dst[1] = of_float_to_u8(dg / da);
				dst[2] = of_float_to_u8(db / da);
				dst[3] = of_float_to_u8(da);
			}
		}
	}

	free(fg_px);
	free(bg_px);
	return out;
}

void openforge_cosmetics_free(void *ptr)
{
	free(ptr);
}
