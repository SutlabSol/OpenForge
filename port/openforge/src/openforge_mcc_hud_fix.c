/*
 * OPENFORGE_MCC_HUD_FIX.C
 *
 * Normalizes MCC 960p HUD definitions (wphi, unhi, grhi, hud#, hudg, bitm)
 * down to Halo CE native 480p coordinates and scales so imported MCC HUDs
 * never appear oversized, shifted off-screen, or double-scaled.
 *
 * Reference math matches port/linux/game/mcc_hud.c & source/interface/hud_draw.c:
 * - Native CE (mcc_cache_tags_loaded() == FALSE) applies placement->offset and
 *   placement->scale directly at 1.0x for bitmaps/crosshairs/meters/overlays.
 * - MCC anchors live on a 960p canvas (2x CE 480p) unless bit 2 (0x04) is set.
 * - MCC HUD bitmaps with flags & (0x10 | 0x80) render at half-HUD scale even on
 *   the 960p canvas, so their combined factor into native CE 480p is 0.25f;
 *   unflagged MCC bitmaps scale by 0.50f.
 * - Fullscreen scope masks (>= 512x512) and zoom-linked statics/numbers stay
 *   untouched so sniper/rocket/pistol scope views align cleanly.
 */

#include "cseries.h"
#include "openforge_mcc_hud_fix.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

#define OF_CE_TAG_BASE 0x40440000UL

static uint16_t mh_r16(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static int16_t mh_rs16(void const *p)
{
	return (int16_t)mh_r16(p);
}

static uint32_t mh_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t mh_rs32(void const *p)
{
	return (int32_t)mh_r32(p);
}

static float mh_rf32(void const *p)
{
	uint32_t u = mh_r32(p);
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void mh_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void mh_ws16(void *p, int16_t v)
{
	mh_w16(p, (uint16_t)v);
}

static void mh_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	{
		uint8_t *b = (uint8_t *)p;
		b[0] = (uint8_t)(u & 0xFFu);
		b[1] = (uint8_t)((u >> 8) & 0xFFu);
		b[2] = (uint8_t)((u >> 16) & 0xFFu);
		b[3] = (uint8_t)((u >> 24) & 0xFFu);
	}
}

static float clamp_hud_scale(float s)
{
	if (!(s == s)) return 0.5f;
	if (s < 0.05f) return 0.05f;
	if (s > 4.0f) return 4.0f;
	return s;
}

static void norm_placement_bytes(uint8_t *pl, int is_number, int half_hud_bitm)
{
	int16_t ox = mh_rs16(pl + 0x00u);
	int16_t oy = mh_rs16(pl + 0x02u);
	float sx = mh_rf32(pl + 0x04u);
	float sy = mh_rf32(pl + 0x08u);
	uint16_t mflags = mh_r16(pl + 0x0Cu);

	if (!(mflags & 4u))
	{
		ox = (int16_t)(ox / 2);
		oy = (int16_t)(oy / 2);
		mh_ws16(pl + 0x00u, ox);
		mh_ws16(pl + 0x02u, oy);
	}
	/* Clear _hud_use_high_resolution_scale_bit so CE never re-halves on future passes */
	mh_w16(pl + 0x0Cu, (uint16_t)(mflags & ~4u));

	if (!is_number)
	{
		float factor = half_hud_bitm ? 0.25f : 0.5f;
		if (sx == 0.0f) sx = 1.0f;
		if (sy == 0.0f) sy = 1.0f;
		sx = clamp_hud_scale(sx * factor);
		sy = clamp_hud_scale(sy * factor);
		mh_wf32(pl + 0x04u, sx);
		mh_wf32(pl + 0x08u, sy);
	}
}

static int rt_lookup_bitm_info(
	struct of_mcc_hud_runtime_lookup const *lookup,
	uint8_t const *tag_ref_ptr,
	int *out_half,
	int *out_fullscreen_scope)
{
	int32_t hdl;
	uint16_t bflags = 0, w = 0, h = 0;

	if (out_half) *out_half = 0;
	if (out_fullscreen_scope) *out_fullscreen_scope = 0;
	if (!lookup || !lookup->get_bitm_base || !tag_ref_ptr)
		return 0;
	hdl = mh_rs32(tag_ref_ptr + 0x0Cu);
	if (hdl == -1)
		return 0;
	if (!lookup->get_bitm_base(lookup->user, hdl, &bflags, &w, &h))
		return 0;
	if (out_half) *out_half = (bflags & (0x10u | 0x80u)) != 0;
	if (out_fullscreen_scope) *out_fullscreen_scope = (w >= 512u && h >= 512u) ? 1 : 0;
	return 1;
}

static int rt_static_follows_zoom(uint8_t const *st_placement)
{
	int32_t ov_cnt = mh_rs32(st_placement + 0x58u);
	uint8_t const *ov_ptr = (uint8_t const *)(uintptr_t)mh_r32(st_placement + 0x5Cu);
	int32_t oi;
	if (ov_cnt <= 0 || ov_cnt > 32 || !ov_ptr)
		return 0;
	for (oi = 0; oi < ov_cnt; oi++)
	{
		uint8_t const *ov = ov_ptr + (size_t)oi * 0x1E0u;
		int32_t fcnt = mh_rs32(ov + 0x154u);
		uint8_t const *fptr = (uint8_t const *)(uintptr_t)mh_r32(ov + 0x158u);
		int32_t fi;
		if (fcnt <= 0 || fcnt > 32 || !fptr) continue;
		for (fi = 0; fi < fcnt; fi++)
		{
			int16_t src = mh_rs16(fptr + (size_t)fi * 0xDCu + 0x44u);
			if (src == 7) /* _hud_multitexture_overlay_effector_source_zoom_level */
				return 1;
		}
	}
	return 0;
}

int of_mcc_hud_normalize_runtime_tag(
	uint32_t group_tag,
	uint8_t *base,
	char const *tag_name_or_null,
	struct of_mcc_hud_runtime_lookup const *lookup)
{
	if (!base)
		return 0;

	if (group_tag == 'bitm')
	{
		uint16_t bflags = mh_r16(base + 0x06u);
		if (bflags & 0x80u)
		{
			/* Map MCC force-highres HUD flag cleanly onto Halo PC's 0x10 bit if hud digit,
			 * and clear MCC bit 0x80 so native CE never misreads it. */
			if (tag_name_or_null &&
				(strstr(tag_name_or_null, "number") != NULL || strstr(tag_name_or_null, "counter") != NULL))
			{
				bflags |= 0x10u;
			}
			bflags &= (uint16_t)~0x80u;
			mh_w16(base + 0x06u, bflags);
			return 1;
		}
		return 0;
	}

	if (group_tag == 'hud#')
	{
		int8_t char_w = (int8_t)base[0x10];
		int8_t scr_w = (int8_t)base[0x11];
		if (tag_name_or_null &&
			(_stricmp(tag_name_or_null, "ui\\hud\\counter") == 0 ||
			 _stricmp(tag_name_or_null, "ui/hud/counter") == 0))
		{
			return 0;
		}
		if (char_w >= 20 || scr_w >= 16)
		{
			int8_t x_off = (int8_t)base[0x12];
			int8_t y_off = (int8_t)base[0x13];
			int8_t dec_w = (int8_t)base[0x14];
			int8_t col_w = (int8_t)base[0x15];
			base[0x10] = (uint8_t)(int8_t)(((int)char_w + 1) / 2);
			base[0x11] = (uint8_t)(int8_t)(((int)scr_w + 1) / 2);
			base[0x12] = (uint8_t)(int8_t)((int)x_off / 2);
			base[0x13] = (uint8_t)(int8_t)((int)y_off / 2);
			base[0x14] = (uint8_t)(int8_t)(((int)dec_w + 1) / 2);
			base[0x15] = (uint8_t)(int8_t)(((int)col_w + 1) / 2);
			return 1;
		}
		return 0;
	}

	if (group_tag == 'hudg')
	{
		int32_t btn_cnt = mh_rs32(base + 0x0A8u), bi;
		uint8_t *btn_elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x0ACu);
		float ms_scale = mh_rf32(base + 0x2D8u);
		norm_placement_bytes(base + 0x024u, 0, 0);
		if (btn_cnt > 0 && btn_cnt <= 64 && btn_elems)
		{
			for (bi = 0; bi < btn_cnt; bi++)
			{
				uint8_t *ic = btn_elems + (size_t)bi * 0x10u;
				mh_ws16(ic + 0x02u, (int16_t)(mh_rs16(ic + 0x02u) / 2));
				mh_ws16(ic + 0x04u, (int16_t)(mh_rs16(ic + 0x04u) / 2));
				mh_ws16(ic + 0x06u, (int16_t)(mh_rs16(ic + 0x06u) / 2));
			}
		}
		mh_wf32(base + 0x120u, mh_rf32(base + 0x120u) * 0.5f);
		mh_wf32(base + 0x124u, mh_rf32(base + 0x124u) * 0.5f);
		mh_wf32(base + 0x128u, mh_rf32(base + 0x128u) * 0.5f);
		mh_wf32(base + 0x12Cu, mh_rf32(base + 0x12Cu) * 0.5f);
		if (ms_scale > 0.6f)
			mh_wf32(base + 0x2D8u, ms_scale * 0.5f);
		mh_ws16(base + 0x310u, (int16_t)(mh_rs16(base + 0x310u) / 2));
		mh_ws16(base + 0x312u, (int16_t)(mh_rs16(base + 0x312u) / 2));
		mh_ws16(base + 0x314u, (int16_t)(mh_rs16(base + 0x314u) / 2));
		mh_ws16(base + 0x316u, (int16_t)(mh_rs16(base + 0x316u) / 2));
		return 1;
	}

	if (group_tag == 'wphi')
	{
		int32_t cnt, k, ii;
		uint8_t *elems;

		/* Statics (+0x60, stride 0xB4) */
		cnt = mh_rs32(base + 0x60u);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x64u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *el = elems + (size_t)k * 0xB4u + 0x24u;
				int half = 0, scope = 0;
				if (rt_static_follows_zoom(el))
					continue;
				rt_lookup_bitm_info(lookup, el + 0x30u, &half, &scope);
				if (!scope)
					norm_placement_bytes(el, 0, half);
			}
		}

		/* Meters (+0x6C, stride 0xB4) */
		cnt = mh_rs32(base + 0x6Cu);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x70u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *el = elems + (size_t)k * 0xB4u + 0x24u;
				int half = 0;
				rt_lookup_bitm_info(lookup, el + 0x30u, &half, NULL);
				norm_placement_bytes(el, 0, half);
				mh_wf32(el + 0x54u, 0.0f); /* meter opacity */
				mh_wf32(el + 0x58u, 0.0f); /* meter fade */
			}
		}

		/* Numbers (+0x78, stride 0xA0) */
		cnt = mh_rs32(base + 0x78u);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x7Cu);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *el = elems + (size_t)k * 0xA0u + 0x24u;
				if (!(el[0x45u] & 2u))
					norm_placement_bytes(el, 1, 0);
			}
		}

		/* Crosshairs (+0x84, stride 0x68, items at +0x34 stride 0x6C) */
		cnt = mh_rs32(base + 0x84u);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x88u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *ch = elems + (size_t)k * 0x68u;
				int32_t icnt = mh_rs32(ch + 0x34u);
				uint8_t *ielems = (uint8_t *)(uintptr_t)mh_r32(ch + 0x38u);
				int half = 0, scope = 0;
				rt_lookup_bitm_info(lookup, ch + 0x24u, &half, &scope);
				if (scope)
					continue;
				if (icnt > 0 && icnt <= 64 && ielems)
				{
					for (ii = 0; ii < icnt; ii++)
						norm_placement_bytes(ielems + (size_t)ii * 0x6Cu, 0, half);
				}
			}
		}

		/* Overlays (+0x90, stride 0x68, items at +0x34 stride 0x88) */
		cnt = mh_rs32(base + 0x90u);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x94u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *ov = elems + (size_t)k * 0x68u;
				int32_t icnt = mh_rs32(ov + 0x34u);
				uint8_t *ielems = (uint8_t *)(uintptr_t)mh_r32(ov + 0x38u);
				int half = 0;
				rt_lookup_bitm_info(lookup, ov + 0x24u, &half, NULL);
				if (icnt > 0 && icnt <= 64 && ielems)
				{
					for (ii = 0; ii < icnt; ii++)
						norm_placement_bytes(ielems + (size_t)ii * 0x88u, 0, half);
				}
			}
		}

		mh_ws16(base + 0x13Cu + 0x02u, (int16_t)(mh_rs16(base + 0x13Cu + 0x02u) / 2));
		mh_ws16(base + 0x13Cu + 0x04u, (int16_t)(mh_rs16(base + 0x13Cu + 0x04u) / 2));
		mh_ws16(base + 0x13Cu + 0x06u, (int16_t)(mh_rs16(base + 0x13Cu + 0x06u) / 2));
		return 1;
	}

	if (group_tag == 'grhi')
	{
		int half = 0;
		int32_t icnt, ii;
		uint8_t *ielems;
		rt_lookup_bitm_info(lookup, base + 0x024u + 0x30u, &half, NULL);
		norm_placement_bytes(base + 0x024u, 0, half);
		rt_lookup_bitm_info(lookup, base + 0x08Cu + 0x30u, &half, NULL);
		norm_placement_bytes(base + 0x08Cu, 0, half);
		norm_placement_bytes(base + 0x0F4u, 1, 0);
		rt_lookup_bitm_info(lookup, base + 0x14Cu, &half, NULL);
		icnt = mh_rs32(base + 0x15Cu);
		ielems = (uint8_t *)(uintptr_t)mh_r32(base + 0x160u);
		if (icnt > 0 && icnt <= 64 && ielems)
		{
			for (ii = 0; ii < icnt; ii++)
				norm_placement_bytes(ielems + (size_t)ii * 0x88u, 0, half);
		}
		return 1;
	}

	if (group_tag == 'unhi')
	{
		static unsigned const s_offsets[] = { 0x024u, 0x08Cu, 0x0F4u, 0x17Cu, 0x1E4u, 0x26Cu, 0x2D4u };
		int n;
		int32_t cnt, k;
		uint8_t *elems;
		for (n = 0; n < (int)(sizeof(s_offsets) / sizeof(s_offsets[0])); n++)
		{
			int half = 0;
			rt_lookup_bitm_info(lookup, base + s_offsets[n] + 0x30u, &half, NULL);
			norm_placement_bytes(base + s_offsets[n], 0, half);
		}
		norm_placement_bytes(base + 0x35Cu, 1, 0);

		cnt = mh_rs32(base + 0x3A4u);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x3A8u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *ax = elems + (size_t)k * 0x84u;
				int half = 0;
				rt_lookup_bitm_info(lookup, ax + 0x30u, &half, NULL);
				norm_placement_bytes(ax, 0, half);
			}
		}

		cnt = mh_rs32(base + 0x3CCu);
		elems = (uint8_t *)(uintptr_t)mh_r32(base + 0x3D0u);
		if (cnt > 0 && cnt <= 64 && elems)
		{
			for (k = 0; k < cnt; k++)
			{
				uint8_t *am = elems + (size_t)k * 0x144u;
				int half_bg = 0, half_m = 0;
				rt_lookup_bitm_info(lookup, am + 0x14u + 0x30u, &half_bg, NULL);
				norm_placement_bytes(am + 0x14u, 0, half_bg);
				rt_lookup_bitm_info(lookup, am + 0x7Cu + 0x30u, &half_m, NULL);
				norm_placement_bytes(am + 0x7Cu, 0, half_m);
			}
		}
		return 1;
	}

	return 0;
}

static uint32_t ce_va_to_foff(uint32_t map_size, uint32_t tag_data_offset, uint32_t va, uint32_t need)
{
	uint32_t foff;
	if (va < OF_CE_TAG_BASE)
		return 0;
	foff = tag_data_offset + (va - OF_CE_TAG_BASE);
	if (foff + need > map_size)
		return 0;
	return foff;
}

static int ce_lookup_bitm_info(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint32_t tag_data_offset,
	uint32_t ref_foff,
	int *out_half,
	int *out_fullscreen_scope)
{
	int32_t ref_handle;
	int32_t tag_count;
	uint16_t abs_idx;
	uint32_t inst_foff, d_va, d_foff;
	uint16_t bflags;

	if (out_half) *out_half = 0;
	if (out_fullscreen_scope) *out_fullscreen_scope = 0;
	if (!map_buf || ref_foff + 16u > map_size || tag_data_offset + 0x28u > map_size)
		return 0;
	ref_handle = mh_rs32(map_buf + ref_foff + 0x0Cu);
	if (ref_handle == -1)
		return 0;
	tag_count = mh_rs32(map_buf + tag_data_offset + 0x0Cu);
	abs_idx = (uint16_t)((uint32_t)ref_handle & 0xFFFFu);
	if ((int32_t)abs_idx >= tag_count)
		return 0;
	inst_foff = tag_data_offset + 0x28u + (uint32_t)abs_idx * 32u;
	if (inst_foff + 32u > map_size || mh_r32(map_buf + inst_foff) != 'bitm')
		return 0;
	d_va = mh_r32(map_buf + inst_foff + 0x14u);
	d_foff = ce_va_to_foff(map_size, tag_data_offset, d_va, 0x6Cu);
	if (!d_foff)
		return 0;
	bflags = mh_r16(map_buf + d_foff + 0x06u);
	if (out_half) *out_half = (bflags & (0x10u | 0x80u)) != 0;
	if (out_fullscreen_scope)
	{
		int32_t bcnt = mh_rs32(map_buf + d_foff + 0x60u);
		uint32_t bva = mh_r32(map_buf + d_foff + 0x64u);
		uint32_t bfoff = (bcnt > 0) ? ce_va_to_foff(map_size, tag_data_offset, bva, 48u) : 0u;
		if (bfoff)
		{
			uint16_t w = mh_r16(map_buf + bfoff + 0x04u);
			uint16_t h = mh_r16(map_buf + bfoff + 0x06u);
			if (w >= 512u && h >= 512u)
				*out_fullscreen_scope = 1;
		}
	}
	return 1;
}

static int ce_static_follows_zoom(
	uint8_t const *map_buf,
	uint32_t map_size,
	uint32_t tag_data_offset,
	uint32_t st_foff)
{
	int32_t ov_cnt = mh_rs32(map_buf + st_foff + 0x58u);
	uint32_t ov_va = mh_r32(map_buf + st_foff + 0x5Cu);
	uint32_t ov_base;
	int32_t oi;
	if (ov_cnt <= 0 || ov_cnt > 32)
		return 0;
	ov_base = ce_va_to_foff(map_size, tag_data_offset, ov_va, (uint32_t)ov_cnt * 0x1E0u);
	if (!ov_base)
		return 0;
	for (oi = 0; oi < ov_cnt; oi++)
	{
		uint32_t ov = ov_base + (uint32_t)oi * 0x1E0u;
		int32_t fcnt = mh_rs32(map_buf + ov + 0x154u);
		uint32_t fva = mh_r32(map_buf + ov + 0x158u);
		uint32_t fbase;
		int32_t fi;
		if (fcnt <= 0 || fcnt > 32) continue;
		fbase = ce_va_to_foff(map_size, tag_data_offset, fva, (uint32_t)fcnt * 0xDCu);
		if (!fbase) continue;
		for (fi = 0; fi < fcnt; fi++)
		{
			if (mh_rs16(map_buf + fbase + (uint32_t)fi * 0xDCu + 0x44u) == 7)
				return 1;
		}
	}
	return 0;
}

int of_mcc_hud_normalize_ce_baked_tag(
	uint8_t *map_buf,
	uint32_t map_size,
	uint32_t tag_data_offset,
	uint32_t group_tag,
	uint32_t def_foff,
	char const *tag_name_or_null)
{
	if (!map_buf || def_foff == 0 || def_foff >= map_size)
		return 0;

	if (group_tag == 'bitm')
	{
		uint16_t bflags = mh_r16(map_buf + def_foff + 0x06u);
		if (bflags & 0x80u)
		{
			if (tag_name_or_null &&
				(strstr(tag_name_or_null, "number") != NULL || strstr(tag_name_or_null, "counter") != NULL))
			{
				bflags |= 0x10u;
			}
			bflags &= (uint16_t)~0x80u;
			mh_w16(map_buf + def_foff + 0x06u, bflags);
			return 1;
		}
		return 0;
	}

	if (group_tag == 'weap' && def_foff + 0x338u <= map_size)
	{
		int f, changed = 0;
		for (f = 0; f < 4; f++)
		{
			int16_t fm = mh_rs16(map_buf + def_foff + 0x330u + (uint32_t)f * 2u);
			if (fm == 17) { mh_ws16(map_buf + def_foff + 0x330u + (uint32_t)f * 2u, 15); changed = 1; }
			else if (fm == 18) { mh_ws16(map_buf + def_foff + 0x330u + (uint32_t)f * 2u, 16); changed = 1; }
		}
		return changed;
	}

	if (group_tag == 'hud#' && def_foff + 0x20u <= map_size)
	{
		int8_t char_w = (int8_t)map_buf[def_foff + 0x10u];
		int8_t scr_w = (int8_t)map_buf[def_foff + 0x11u];
		if (tag_name_or_null &&
			(_stricmp(tag_name_or_null, "ui\\hud\\counter") == 0 ||
			 _stricmp(tag_name_or_null, "ui/hud/counter") == 0))
		{
			return 0;
		}
		if (char_w >= 20 || scr_w >= 16)
		{
			map_buf[def_foff + 0x10u] = (uint8_t)(int8_t)(((int)char_w + 1) / 2);
			map_buf[def_foff + 0x11u] = (uint8_t)(int8_t)(((int)scr_w + 1) / 2);
			map_buf[def_foff + 0x12u] = (uint8_t)(int8_t)((int)(int8_t)map_buf[def_foff + 0x12u] / 2);
			map_buf[def_foff + 0x13u] = (uint8_t)(int8_t)((int)(int8_t)map_buf[def_foff + 0x13u] / 2);
			map_buf[def_foff + 0x14u] = (uint8_t)(int8_t)(((int)(int8_t)map_buf[def_foff + 0x14u] + 1) / 2);
			map_buf[def_foff + 0x15u] = (uint8_t)(int8_t)(((int)(int8_t)map_buf[def_foff + 0x15u] + 1) / 2);
			return 1;
		}
		return 0;
	}

	if (group_tag == 'wphi' && def_foff + 0x148u <= map_size)
	{
		int32_t cnt, k, ii;
		uint32_t arr;

		cnt = mh_rs32(map_buf + def_foff + 0x60u);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x64u), (uint32_t)cnt * 0xB4u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t el = arr + (uint32_t)k * 0xB4u + 0x24u;
			int half = 0, scope = 0;
			if (ce_static_follows_zoom(map_buf, map_size, tag_data_offset, el)) continue;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, el + 0x30u, &half, &scope);
			if (!scope) norm_placement_bytes(map_buf + el, 0, half);
		}

		cnt = mh_rs32(map_buf + def_foff + 0x6Cu);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x70u), (uint32_t)cnt * 0xB4u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t el = arr + (uint32_t)k * 0xB4u + 0x24u;
			int half = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, el + 0x30u, &half, NULL);
			norm_placement_bytes(map_buf + el, 0, half);
			mh_wf32(map_buf + el + 0x54u, 0.0f);
			mh_wf32(map_buf + el + 0x58u, 0.0f);
		}

		cnt = mh_rs32(map_buf + def_foff + 0x78u);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x7Cu), (uint32_t)cnt * 0xA0u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t el = arr + (uint32_t)k * 0xA0u + 0x24u;
			if (!(map_buf[el + 0x45u] & 2u))
				norm_placement_bytes(map_buf + el, 1, 0);
		}

		cnt = mh_rs32(map_buf + def_foff + 0x84u);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x88u), (uint32_t)cnt * 0x68u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t ch = arr + (uint32_t)k * 0x68u;
			int32_t icnt = mh_rs32(map_buf + ch + 0x34u);
			uint32_t iarr = (icnt > 0 && icnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + ch + 0x38u), (uint32_t)icnt * 0x6Cu) : 0u;
			int half = 0, scope = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, ch + 0x24u, &half, &scope);
			if (scope || !iarr) continue;
			for (ii = 0; ii < icnt; ii++)
				norm_placement_bytes(map_buf + iarr + (uint32_t)ii * 0x6Cu, 0, half);
		}

		cnt = mh_rs32(map_buf + def_foff + 0x90u);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x94u), (uint32_t)cnt * 0x68u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t ov = arr + (uint32_t)k * 0x68u;
			int32_t icnt = mh_rs32(map_buf + ov + 0x34u);
			uint32_t iarr = (icnt > 0 && icnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + ov + 0x38u), (uint32_t)icnt * 0x88u) : 0u;
			int half = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, ov + 0x24u, &half, NULL);
			for (ii = 0; iarr && ii < icnt; ii++)
				norm_placement_bytes(map_buf + iarr + (uint32_t)ii * 0x88u, 0, half);
		}
		mh_ws16(map_buf + def_foff + 0x13Cu + 0x02u, (int16_t)(mh_rs16(map_buf + def_foff + 0x13Cu + 0x02u) / 2));
		mh_ws16(map_buf + def_foff + 0x13Cu + 0x04u, (int16_t)(mh_rs16(map_buf + def_foff + 0x13Cu + 0x04u) / 2));
		mh_ws16(map_buf + def_foff + 0x13Cu + 0x06u, (int16_t)(mh_rs16(map_buf + def_foff + 0x13Cu + 0x06u) / 2));
		return 1;
	}

	if (group_tag == 'grhi' && def_foff + 0x168u <= map_size)
	{
		int half = 0;
		int32_t icnt, ii;
		uint32_t iarr;
		ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, def_foff + 0x024u + 0x30u, &half, NULL);
		norm_placement_bytes(map_buf + def_foff + 0x024u, 0, half);
		ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, def_foff + 0x08Cu + 0x30u, &half, NULL);
		norm_placement_bytes(map_buf + def_foff + 0x08Cu, 0, half);
		norm_placement_bytes(map_buf + def_foff + 0x0F4u, 1, 0);
		ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, def_foff + 0x14Cu, &half, NULL);
		icnt = mh_rs32(map_buf + def_foff + 0x15Cu);
		iarr = (icnt > 0 && icnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x160u), (uint32_t)icnt * 0x88u) : 0u;
		for (ii = 0; iarr && ii < icnt; ii++)
			norm_placement_bytes(map_buf + iarr + (uint32_t)ii * 0x88u, 0, half);
		return 1;
	}

	if (group_tag == 'unhi' && def_foff + 0x3D8u <= map_size)
	{
		static unsigned const s_offsets[] = { 0x024u, 0x08Cu, 0x0F4u, 0x17Cu, 0x1E4u, 0x26Cu, 0x2D4u };
		int n;
		int32_t cnt, k;
		uint32_t arr;
		for (n = 0; n < (int)(sizeof(s_offsets) / sizeof(s_offsets[0])); n++)
		{
			int half = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, def_foff + s_offsets[n] + 0x30u, &half, NULL);
			norm_placement_bytes(map_buf + def_foff + s_offsets[n], 0, half);
		}
		norm_placement_bytes(map_buf + def_foff + 0x35Cu, 1, 0);
		cnt = mh_rs32(map_buf + def_foff + 0x3A4u);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x3A8u), (uint32_t)cnt * 0x84u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t ax = arr + (uint32_t)k * 0x84u;
			int half = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, ax + 0x30u, &half, NULL);
			norm_placement_bytes(map_buf + ax, 0, half);
		}
		cnt = mh_rs32(map_buf + def_foff + 0x3CCu);
		arr = (cnt > 0 && cnt <= 64) ? ce_va_to_foff(map_size, tag_data_offset, mh_r32(map_buf + def_foff + 0x3D0u), (uint32_t)cnt * 0x144u) : 0u;
		for (k = 0; arr && k < cnt; k++)
		{
			uint32_t am = arr + (uint32_t)k * 0x144u;
			int half_bg = 0, half_m = 0;
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, am + 0x14u + 0x30u, &half_bg, NULL);
			norm_placement_bytes(map_buf + am + 0x14u, 0, half_bg);
			ce_lookup_bitm_info(map_buf, map_size, tag_data_offset, am + 0x7Cu + 0x30u, &half_m, NULL);
			norm_placement_bytes(map_buf + am + 0x7Cu, 0, half_m);
		}
		return 1;
	}

	return 0;
}

/* ---------- Self-test (--openforge-mcc-hud-test) */

struct synth_bitm_table
{
	uint8_t bitms[3][0x6Cu];
};

static uint8_t const *test_rt_get_bitm(void const *user, int32_t idx, uint16_t *out_flags, uint16_t *out_w, uint16_t *out_h)
{
	struct synth_bitm_table const *t = (struct synth_bitm_table const *)user;
	if (!t || idx < 0 || idx >= 3) return NULL;
	if (out_flags) *out_flags = mh_r16(t->bitms[idx] + 0x06u);
	if (out_w) *out_w = (idx == 2) ? 1024u : 128u;
	if (out_h) *out_h = (idx == 2) ? 1024u : 64u;
	return t->bitms[idx];
}

int openforge_mcc_hud_run_self_test(void)
{
	struct synth_bitm_table bt;
	uint8_t wphi[0x180];
	uint8_t statics[0xB4];
	uint8_t meters[0xB4];
	uint8_t numbers[0xA0];
	uint8_t crosshairs[2 * 0x68];
	uint8_t ch_items_norm[0x6C];
	uint8_t ch_items_scope[0x6C];
	uint8_t hud_num[0x64];
	struct of_mcc_hud_runtime_lookup lk;
	uint8_t *ce_buf;
	uint32_t map_sz = 0x10000u, tag_off = 0x800u;

	memset(&bt, 0, sizeof(bt));
	mh_w16(bt.bitms[0] + 0x06u, 0x0000u); /* normal 960p HUD bitmap -> 0.5x */
	mh_w16(bt.bitms[1] + 0x06u, 0x0080u); /* half-HUD 960p MCC bitmap -> 0.25x */
	mh_w16(bt.bitms[2] + 0x06u, 0x0080u); /* 1024x1024 fullscreen scope mask -> UNTOUCHED */

	memset(wphi, 0, sizeof(wphi));
	memset(statics, 0, sizeof(statics));
	memset(meters, 0, sizeof(meters));
	memset(numbers, 0, sizeof(numbers));
	memset(crosshairs, 0, sizeof(crosshairs));
	memset(ch_items_norm, 0, sizeof(ch_items_norm));
	memset(ch_items_scope, 0, sizeof(ch_items_scope));
	memset(hud_num, 0, sizeof(hud_num));

	/* Static element at (120, 80), scale (1,1), half-HUD bitmap 1 */
	mh_ws16(statics + 0x24u + 0x00u, 120);
	mh_ws16(statics + 0x24u + 0x02u, 80);
	mh_wf32(statics + 0x24u + 0x04u, 1.0f);
	mh_wf32(statics + 0x24u + 0x08u, 1.0f);
	mh_w16(statics + 0x24u + 0x0Cu, 0u);
	*(int32_t *)(statics + 0x24u + 0x30u + 0x0Cu) = 1;

	/* Meter element at (100, 40), scale (2,2), normal bitmap 0, opacity=1, fade=1 */
	mh_ws16(meters + 0x24u + 0x00u, 100);
	mh_ws16(meters + 0x24u + 0x02u, 40);
	mh_wf32(meters + 0x24u + 0x04u, 2.0f);
	mh_wf32(meters + 0x24u + 0x08u, 2.0f);
	mh_wf32(meters + 0x24u + 0x54u, 1.0f);
	mh_wf32(meters + 0x24u + 0x58u, 0.5f);
	*(int32_t *)(meters + 0x24u + 0x30u + 0x0Cu) = 0;

	/* Number element at (90, 30) */
	mh_ws16(numbers + 0x24u + 0x00u, 90);
	mh_ws16(numbers + 0x24u + 0x02u, 30);

	/* Crosshair 0 (normal 128x64, bitm 0) & Crosshair 1 (1024x1024 scope mask, bitm 2) */
	mh_wf32(ch_items_norm + 0x04u, 1.0f);
	mh_wf32(ch_items_norm + 0x08u, 1.0f);
	mh_wf32(ch_items_scope + 0x04u, 1.0f);
	mh_wf32(ch_items_scope + 0x08u, 1.0f);

	*(int32_t *)(crosshairs + 0x00u + 0x24u + 0x0Cu) = 0;
	*(int32_t *)(crosshairs + 0x00u + 0x34u) = 1;
	*(uint32_t *)(crosshairs + 0x00u + 0x38u) = (uint32_t)(uintptr_t)ch_items_norm;

	*(int32_t *)(crosshairs + 0x68u + 0x24u + 0x0Cu) = 2;
	*(int32_t *)(crosshairs + 0x68u + 0x34u) = 1;
	*(uint32_t *)(crosshairs + 0x68u + 0x38u) = (uint32_t)(uintptr_t)ch_items_scope;

	*(int32_t *)(wphi + 0x60u) = 1; *(uint32_t *)(wphi + 0x64u) = (uint32_t)(uintptr_t)statics;
	*(int32_t *)(wphi + 0x6Cu) = 1; *(uint32_t *)(wphi + 0x70u) = (uint32_t)(uintptr_t)meters;
	*(int32_t *)(wphi + 0x78u) = 1; *(uint32_t *)(wphi + 0x7Cu) = (uint32_t)(uintptr_t)numbers;
	*(int32_t *)(wphi + 0x84u) = 2; *(uint32_t *)(wphi + 0x88u) = (uint32_t)(uintptr_t)crosshairs;

	hud_num[0x10] = 36; hud_num[0x11] = 28; hud_num[0x12] = 4; hud_num[0x13] = 2; hud_num[0x14] = 10; hud_num[0x15] = 8;

	lk.user = &bt;
	lk.get_bitm_base = test_rt_get_bitm;
	of_mcc_hud_normalize_runtime_tag('wphi', wphi, "weapons\\br\\br_hud", &lk);
	of_mcc_hud_normalize_runtime_tag('hud#', hud_num, "ui\\hud\\mcc_digits", &lk);

	if (mh_rs16(statics + 0x24u + 0x00u) != 60 || mh_rs16(statics + 0x24u + 0x02u) != 40 ||
		fabsf(mh_rf32(statics + 0x24u + 0x04u) - 0.25f) > 0.001f ||
		mh_rs16(meters + 0x24u + 0x00u) != 50 || fabsf(mh_rf32(meters + 0x24u + 0x04u) - 1.0f) > 0.001f ||
		mh_rf32(meters + 0x24u + 0x54u) != 0.0f || mh_rf32(meters + 0x24u + 0x58u) != 0.0f ||
		mh_rs16(numbers + 0x24u + 0x00u) != 45 ||
		fabsf(mh_rf32(ch_items_norm + 0x04u) - 0.5f) > 0.001f ||
		fabsf(mh_rf32(ch_items_scope + 0x04u) - 1.0f) > 0.001f ||
		hud_num[0x11] != 14)
	{
		fprintf(stderr, "OPENFORGE MCC HUD TEST FAIL (runtime normalization mismatch)\n");
		return 0;
	}

	/* Verify vanilla CE baked tag normalizer + zero double-halving */
	ce_buf = (uint8_t *)calloc(1, map_sz);
	if (!ce_buf) return 0;
	{
		uint32_t inst_off = tag_off + 0x28u;
		uint32_t b0_foff = tag_off + 0x1000u;
		uint32_t b1_foff = tag_off + 0x1200u;
		uint32_t b0_data = tag_off + 0x1400u;
		uint32_t grhi_foff = tag_off + 0x2000u;

		*(int32_t *)(ce_buf + tag_off + 0x0Cu) = 3;
		*(uint32_t *)(ce_buf + inst_off + 0x00u) = 'bitm';
		*(uint32_t *)(ce_buf + inst_off + 0x0Cu) = 0xE1740000u;
		*(uint32_t *)(ce_buf + inst_off + 0x14u) = OF_CE_TAG_BASE + (b0_foff - tag_off);
		mh_w16(ce_buf + b0_foff + 0x06u, 0x0080u);
		*(int32_t *)(ce_buf + b0_foff + 0x60u) = 1;
		*(uint32_t *)(ce_buf + b0_foff + 0x64u) = OF_CE_TAG_BASE + (b0_data - tag_off);
		mh_w16(ce_buf + b0_data + 0x04u, 64u);
		mh_w16(ce_buf + b0_data + 0x06u, 64u);

		*(uint32_t *)(ce_buf + inst_off + 32u + 0x00u) = 'bitm';
		*(uint32_t *)(ce_buf + inst_off + 32u + 0x0Cu) = 0xE1740001u;
		*(uint32_t *)(ce_buf + inst_off + 32u + 0x14u) = OF_CE_TAG_BASE + (b1_foff - tag_off);
		mh_w16(ce_buf + b1_foff + 0x06u, 0x0000u);

		*(uint32_t *)(ce_buf + inst_off + 64u + 0x00u) = 'grhi';
		*(uint32_t *)(ce_buf + inst_off + 64u + 0x0Cu) = 0xE1740002u;
		*(uint32_t *)(ce_buf + inst_off + 64u + 0x14u) = OF_CE_TAG_BASE + (grhi_foff - tag_off);
		mh_ws16(ce_buf + grhi_foff + 0x024u + 0x00u, 80);
		mh_wf32(ce_buf + grhi_foff + 0x024u + 0x04u, 1.0f);
		mh_wf32(ce_buf + grhi_foff + 0x024u + 0x08u, 1.0f);
		*(int32_t *)(ce_buf + grhi_foff + 0x024u + 0x30u + 0x0Cu) = (int32_t)0xE1740000u;
		/* Legacy 480p flag on grenade counter (0x04): offset stays 48 (not halved!), bit 2 cleared */
		mh_ws16(ce_buf + grhi_foff + 0x08Cu + 0x00u, 48);
		mh_w16(ce_buf + grhi_foff + 0x08Cu + 0x0Cu, 4u);
		mh_wf32(ce_buf + grhi_foff + 0x08Cu + 0x04u, 1.0f);
		mh_wf32(ce_buf + grhi_foff + 0x08Cu + 0x08u, 1.0f);
		*(int32_t *)(ce_buf + grhi_foff + 0x08Cu + 0x30u + 0x0Cu) = (int32_t)0xE1740001u;

		of_mcc_hud_normalize_ce_baked_tag(ce_buf, map_sz, tag_off, 'grhi', grhi_foff, "ui\\hud\\grenades");
		of_mcc_hud_normalize_ce_baked_tag(ce_buf, map_sz, tag_off, 'bitm', b0_foff, "ui\\hud\\bitmaps\\combined");

		if (mh_rs16(ce_buf + grhi_foff + 0x024u + 0x00u) != 40 ||
			fabsf(mh_rf32(ce_buf + grhi_foff + 0x024u + 0x04u) - 0.25f) > 0.001f ||
			mh_rs16(ce_buf + grhi_foff + 0x08Cu + 0x00u) != 48 ||
			fabsf(mh_rf32(ce_buf + grhi_foff + 0x08Cu + 0x04u) - 0.5f) > 0.001f ||
			(mh_r16(ce_buf + grhi_foff + 0x08Cu + 0x0Cu) & 4u) != 0 ||
			(mh_r16(ce_buf + b0_foff + 0x06u) & 0x80u) != 0)
		{
			fprintf(stderr, "OPENFORGE MCC HUD TEST FAIL (baked CE normalization mismatch)\n");
			free(ce_buf);
			return 0;
		}
	}
	free(ce_buf);
	printf("OPENFORGE MCC HUD TEST PASS: runtime + baked 960p->480p (0.5x / 0.25x half-HUD / scope mask / flag clear) verified\n");
	return 1;
}
