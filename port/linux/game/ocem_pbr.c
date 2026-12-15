/*
OCEM_PBR.C

OCEM v2 SHADER_PBR (0x0001) evaluator & fixed-function/combiner shader pass (strict C89).
*/

#ifdef OCEM_STANDALONE_TEST
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#else
#include "cseries.h"
#include "math/real_math.h"
#include "rasterizer/rasterizer_swizzle.h"
#include <xtl.h>
#include "rasterizer/xbox/rasterizer_xbox.h"
#include "ocem_cache.h"
#include "ocem_codecs.h"
#endif

#include <stdlib.h>
#include "ocem_pbr.h"

#undef malloc
#undef calloc
#undef realloc
#undef free

static float ocem_pbr_sanitize_f(float v, float fallback)
{
	/* NaN check (v != v) and extreme/infinite guard without C99 isfinite() */
	if (v != v || v > 1.0e6f || v < -1.0e6f)
	{
		return fallback;
	}
	return v;
}

static float ocem_pbr_clamp(float v, float lo, float hi)
{
	float s = ocem_pbr_sanitize_f(v, lo);
	if (s < lo) return lo;
	if (s > hi) return hi;
	return s;
}

void ocem_pbr_evaluate(
	struct ocem_ext_shader_pbr const *pbr,
	struct ocem_pbr_eval *out_eval)
{
	float roughness;
	float metallic;
	float ao_strength;
	float normal_scale;
	float base_tint[3];
	float emissive_rgb[3];
	float emissive_int;
	float spec_tint[3];
	float spec_strength;
	float smoothness;
	int has_orm;
	int c;

	if (!out_eval)
	{
		return;
	}
	memset(out_eval, 0, sizeof(*out_eval));
	if (!pbr)
	{
		return;
	}

	out_eval->pbr_flags = pbr->pbr_flags;
	out_eval->active = 1;

	has_orm = ((pbr->pbr_flags & (OCEM_PBR_FLAG_ENABLED | OCEM_PBR_FLAG_HAS_ORM_FACTORS)) != 0UL);
	if (!has_orm && ocem_pbr_sanitize_f(pbr->scalars[OCEM_PBR_SCALAR_ROUGHNESS], 0.0f) == 0.0f)
	{
		roughness = 0.5f;
	}
	else
	{
		roughness = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_ROUGHNESS], 0.04f, 1.0f);
	}
	metallic = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_METALLIC], 0.0f, 1.0f);
	{
		float raw_ao = ocem_pbr_sanitize_f(pbr->scalars[OCEM_PBR_SCALAR_AO_STRENGTH], 1.0f);
		ao_strength = (raw_ao <= 0.0f) ? 1.0f : ocem_pbr_clamp(raw_ao, 0.0f, 1.0f);
	}
	{
		float raw_ns = ocem_pbr_sanitize_f(pbr->scalars[OCEM_PBR_SCALAR_NORMAL_SCALE], 1.0f);
		normal_scale = (raw_ns <= 0.0f) ? 1.0f : ocem_pbr_clamp(raw_ns, 0.0f, 4.0f);
	}

	if ((pbr->pbr_flags & OCEM_PBR_FLAG_HAS_BASE_COLOR) != 0UL)
	{
		base_tint[0] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_BASE_R], 0.0f, 1.0f);
		base_tint[1] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_BASE_G], 0.0f, 1.0f);
		base_tint[2] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_BASE_B], 0.0f, 1.0f);
	}
	else
	{
		base_tint[0] = 1.0f;
		base_tint[1] = 1.0f;
		base_tint[2] = 1.0f;
	}

	if ((pbr->pbr_flags & OCEM_PBR_FLAG_HAS_EMISSIVE) != 0UL)
	{
		float raw_ei = ocem_pbr_sanitize_f(pbr->scalars[OCEM_PBR_SCALAR_EMISSIVE_INT], 1.0f);
		emissive_int = (raw_ei > 0.0f) ? ocem_pbr_clamp(raw_ei, 0.0f, 16.0f) : 1.0f;
		emissive_rgb[0] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_EMISSIVE_R] * emissive_int, 0.0f, 1.0f);
		emissive_rgb[1] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_EMISSIVE_G] * emissive_int, 0.0f, 1.0f);
		emissive_rgb[2] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_EMISSIVE_B] * emissive_int, 0.0f, 1.0f);
	}
	else
	{
		emissive_rgb[0] = 0.0f;
		emissive_rgb[1] = 0.0f;
		emissive_rgb[2] = 0.0f;
	}

	if ((pbr->pbr_flags & OCEM_PBR_FLAG_SPECULAR_COLOR) != 0UL)
	{
		spec_tint[0] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_SPEC_R], 0.0f, 1.0f);
		spec_tint[1] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_SPEC_G], 0.0f, 1.0f);
		spec_tint[2] = ocem_pbr_clamp(pbr->scalars[OCEM_PBR_SCALAR_SPEC_B], 0.0f, 1.0f);
	}
	else
	{
		spec_tint[0] = 1.0f;
		spec_tint[1] = 1.0f;
		spec_tint[2] = 1.0f;
	}

	{
		float raw_ss = ocem_pbr_sanitize_f(pbr->scalars[OCEM_PBR_SCALAR_SPEC_STRENGTH], 1.0f);
		spec_strength = (raw_ss > 0.0f) ? ocem_pbr_clamp(raw_ss, 0.0f, 4.0f) : 1.0f;
	}

	smoothness = 1.0f - roughness;
	for (c = 0; c < 3; c++)
	{
		float f0 = ocem_pbr_clamp((0.04f * spec_tint[c]) * (1.0f - metallic) + base_tint[c] * metallic, 0.0f, 1.0f);
		float grazing = ocem_pbr_clamp(f0 + (1.0f - f0) * (smoothness * smoothness * 0.85f), 0.0f, 1.0f);
		out_eval->base_tint[c] = base_tint[c];
		out_eval->emissive[c] = emissive_rgb[c];
		out_eval->f0_perp[c] = f0;
		out_eval->f0_para[c] = grazing;
	}

	out_eval->roughness = roughness;
	out_eval->metallic = metallic;
	out_eval->ao_strength = ao_strength;
	out_eval->normal_scale = normal_scale;
	out_eval->perp_alpha = ocem_pbr_clamp((0.04f + 0.96f * metallic) * (0.15f + 0.85f * smoothness) * spec_strength, 0.0f, 1.0f);
	out_eval->para_alpha = ocem_pbr_clamp((0.20f + 0.80f * smoothness) * (0.25f + 0.75f * smoothness) * spec_strength, 0.0f, 1.0f);
	out_eval->diffuse_energy = ocem_pbr_clamp((1.0f - 0.85f * metallic) * ao_strength, 0.05f, 1.0f);
	out_eval->spec_brightness = ocem_pbr_clamp((smoothness * smoothness) * (0.35f + 0.65f * metallic) * spec_strength, 0.0f, 1.0f);
	for (c = 0; c < 8; c++)
	{
		uint32_t pid = pbr->otex_page_ids[c];
		out_eval->otex_page_ids[c] = pid;
		out_eval->has_otex_slot[c] = (pid != 0U && pid != 0xFFFFFFFFUL) ? 1U : 0U;
	}
}

#ifndef OCEM_STANDALONE_TEST

struct ocem_pbr_binding
{
	uintptr_t shader_addr;
	struct ocem_pbr_eval eval;
};

struct ocem_pbr_tex_cache_entry
{
	uint32_t page_id;
	IDirect3DTexture8 *tex;
	int failed;
};

static struct ocem_pbr_binding *s_pbr_bindings = NULL;
static uint32_t s_pbr_count = 0U;
static struct ocem_pbr_tex_cache_entry *s_pbr_textures = NULL;
static uint32_t s_pbr_tex_count = 0U;
static uint32_t s_pbr_tex_cap = 0U;

static int ocem_pbr_cmp_binding(void const *a, void const *b)
{
	struct ocem_pbr_binding const *ba = (struct ocem_pbr_binding const *)a;
	struct ocem_pbr_binding const *bb = (struct ocem_pbr_binding const *)b;
	if (ba->shader_addr < bb->shader_addr) return -1;
	if (ba->shader_addr > bb->shader_addr) return 1;
	return 0;
}

void ocem_pbr_dispose(void)
{
	uint32_t i;
	if (s_pbr_textures)
	{
		for (i = 0U; i < s_pbr_tex_count; i++)
		{
			if (s_pbr_textures[i].tex)
			{
				IDirect3DTexture8_Release(s_pbr_textures[i].tex);
				s_pbr_textures[i].tex = NULL;
			}
		}
		free(s_pbr_textures);
		s_pbr_textures = NULL;
	}
	s_pbr_tex_count = 0U;
	s_pbr_tex_cap = 0U;
	if (s_pbr_bindings)
	{
		free(s_pbr_bindings);
		s_pbr_bindings = NULL;
	}
	s_pbr_count = 0U;
}

void ocem_pbr_bind_table(
	void const *const *shader_ptrs,
	struct ocem_ext_shader_pbr const *pbrs,
	uint32_t count)
{
	uint32_t i;
	uint32_t valid = 0U;
	struct ocem_pbr_binding *table;

	ocem_pbr_dispose();
	if (!shader_ptrs || !pbrs || count == 0U)
	{
		return;
	}

	table = (struct ocem_pbr_binding *)calloc((size_t)count, sizeof(*table));
	if (!table)
	{
		return;
	}

	for (i = 0U; i < count; i++)
	{
		if (!shader_ptrs[i])
		{
			continue;
		}
		table[valid].shader_addr = (uintptr_t)shader_ptrs[i];
		ocem_pbr_evaluate(&pbrs[i], &table[valid].eval);
		if (table[valid].eval.active)
		{
			valid++;
		}
	}

	if (valid == 0U)
	{
		free(table);
		return;
	}

	qsort(table, (size_t)valid, sizeof(*table), ocem_pbr_cmp_binding);
	s_pbr_bindings = table;
	s_pbr_count = valid;
}

int ocem_pbr_has_active_shaders(void)
{
	return (s_pbr_count > 0U && s_pbr_bindings != NULL) ? 1 : 0;
}

struct ocem_pbr_eval const *ocem_pbr_find_for_shader(void const *shader_ptr)
{
	uint32_t lo;
	uint32_t hi;
	uintptr_t key;

	if (!shader_ptr || !s_pbr_bindings || s_pbr_count == 0U)
	{
		return NULL;
	}

	key = (uintptr_t)shader_ptr;
	lo = 0U;
	hi = s_pbr_count;
	while (lo < hi)
	{
		uint32_t mid = lo + (hi - lo) / 2U;
		uintptr_t cur = s_pbr_bindings[mid].shader_addr;
		if (cur < key)
		{
			lo = mid + 1U;
		}
		else if (cur > key)
		{
			hi = mid;
		}
		else
		{
			return &s_pbr_bindings[mid].eval;
		}
	}
	return NULL;
}

int ocem_pbr_apply_model_shader(
	void const *shader_ptr,
	boolean has_cubemap,
	real reflection_fraction,
	real_rgb_color *in_out_diffuse,
	real_rgb_color *in_out_self_illum,
	real_argb_color *in_out_perpendicular,
	real_argb_color *in_out_parallel)
{
	struct ocem_pbr_eval const *ev = ocem_pbr_find_for_shader(shader_ptr);
	real rf;

	if (!ev)
	{
		return 0;
	}

	if (in_out_diffuse)
	{
		in_out_diffuse->red = ocem_pbr_clamp(in_out_diffuse->red * ev->base_tint[0] * ev->diffuse_energy, 0.0f, 1.0f);
		in_out_diffuse->green = ocem_pbr_clamp(in_out_diffuse->green * ev->base_tint[1] * ev->diffuse_energy, 0.0f, 1.0f);
		in_out_diffuse->blue = ocem_pbr_clamp(in_out_diffuse->blue * ev->base_tint[2] * ev->diffuse_energy, 0.0f, 1.0f);
	}

	if (in_out_self_illum && (ev->pbr_flags & OCEM_PBR_FLAG_HAS_EMISSIVE) != 0UL)
	{
		in_out_self_illum->red = ocem_pbr_clamp(in_out_self_illum->red + ev->emissive[0], 0.0f, 1.0f);
		in_out_self_illum->green = ocem_pbr_clamp(in_out_self_illum->green + ev->emissive[1], 0.0f, 1.0f);
		in_out_self_illum->blue = ocem_pbr_clamp(in_out_self_illum->blue + ev->emissive[2], 0.0f, 1.0f);
	}

	rf = has_cubemap ? ocem_pbr_clamp(reflection_fraction, 0.0f, 1.0f) : 0.0f;
	if (in_out_perpendicular)
	{
		in_out_perpendicular->red = ocem_pbr_clamp(ev->f0_perp[0], 0.0f, 1.0f);
		in_out_perpendicular->green = ocem_pbr_clamp(ev->f0_perp[1], 0.0f, 1.0f);
		in_out_perpendicular->blue = ocem_pbr_clamp(ev->f0_perp[2], 0.0f, 1.0f);
		in_out_perpendicular->alpha = ocem_pbr_clamp(ev->perp_alpha * rf, 0.0f, 1.0f);
	}
	if (in_out_parallel)
	{
		in_out_parallel->red = ocem_pbr_clamp(ev->f0_para[0], 0.0f, 1.0f);
		in_out_parallel->green = ocem_pbr_clamp(ev->f0_para[1], 0.0f, 1.0f);
		in_out_parallel->blue = ocem_pbr_clamp(ev->f0_para[2], 0.0f, 1.0f);
		in_out_parallel->alpha = ocem_pbr_clamp(ev->para_alpha * rf, 0.0f, 1.0f);
	}

	return 1;
}

int ocem_pbr_apply_environment_lightmap(
	void const *shader_ptr,
	real_rgb_color *in_out_material_color,
	real_rgb_color *in_out_primary_illum)
{
	struct ocem_pbr_eval const *ev = ocem_pbr_find_for_shader(shader_ptr);
	real ao_scale;
	real normal_relief;
	real energy;

	if (!ev)
	{
		return 0;
	}

	ao_scale = ocem_pbr_clamp(ev->ao_strength, 0.05f, 1.0f);
	normal_relief = ocem_pbr_clamp(
		0.85f + 0.15f * ocem_pbr_clamp(ev->normal_scale, 0.0f, 4.0f),
		0.85f,
		1.15f);
	energy = ocem_pbr_clamp((1.0f - 0.85f * ev->metallic) * ao_scale * normal_relief, 0.05f, 1.0f);

	if (in_out_material_color)
	{
		in_out_material_color->red = ocem_pbr_clamp(in_out_material_color->red * ev->base_tint[0] * energy, 0.0f, 1.0f);
		in_out_material_color->green = ocem_pbr_clamp(in_out_material_color->green * ev->base_tint[1] * energy, 0.0f, 1.0f);
		in_out_material_color->blue = ocem_pbr_clamp(in_out_material_color->blue * ev->base_tint[2] * energy, 0.0f, 1.0f);
	}
	if (in_out_primary_illum && (ev->pbr_flags & OCEM_PBR_FLAG_HAS_EMISSIVE) != 0UL)
	{
		in_out_primary_illum->red = ocem_pbr_clamp(in_out_primary_illum->red + ev->emissive[0], 0.0f, 1.0f);
		in_out_primary_illum->green = ocem_pbr_clamp(in_out_primary_illum->green + ev->emissive[1], 0.0f, 1.0f);
		in_out_primary_illum->blue = ocem_pbr_clamp(in_out_primary_illum->blue + ev->emissive[2], 0.0f, 1.0f);
	}
	return 1;
}

int ocem_pbr_apply_environment_specular(
	void const *shader_ptr,
	real *in_out_brightness,
	real_rgb_color *in_out_perp_color,
	real_rgb_color *in_out_para_color)
{
	struct ocem_pbr_eval const *ev = ocem_pbr_find_for_shader(shader_ptr);

	if (!ev)
	{
		return 0;
	}

	if (in_out_brightness)
	{
		real base_b = (*in_out_brightness > 0.0f) ? *in_out_brightness : 1.0f;
		*in_out_brightness = ocem_pbr_clamp(base_b * ev->spec_brightness, 0.0f, 1.0f);
	}
	if (in_out_perp_color)
	{
		in_out_perp_color->red = ocem_pbr_clamp(ev->f0_perp[0], 0.0f, 1.0f);
		in_out_perp_color->green = ocem_pbr_clamp(ev->f0_perp[1], 0.0f, 1.0f);
		in_out_perp_color->blue = ocem_pbr_clamp(ev->f0_perp[2], 0.0f, 1.0f);
	}
	if (in_out_para_color)
	{
		in_out_para_color->red = ocem_pbr_clamp(ev->f0_para[0], 0.0f, 1.0f);
		in_out_para_color->green = ocem_pbr_clamp(ev->f0_para[1], 0.0f, 1.0f);
		in_out_para_color->blue = ocem_pbr_clamp(ev->f0_para[2], 0.0f, 1.0f);
	}
	return 1;
}

int ocem_pbr_apply_environment_reflection(
	void const *shader_ptr,
	real *in_out_perp_brightness,
	real *in_out_para_brightness,
	real_rgb_color *in_out_perp_color,
	real_rgb_color *in_out_para_color)
{
	struct ocem_pbr_eval const *ev = ocem_pbr_find_for_shader(shader_ptr);

	if (!ev)
	{
		return 0;
	}

	if (in_out_perp_brightness)
	{
		*in_out_perp_brightness = ocem_pbr_clamp(ev->perp_alpha, 0.0f, 1.0f);
	}
	if (in_out_para_brightness)
	{
		*in_out_para_brightness = ocem_pbr_clamp(ev->para_alpha, 0.0f, 1.0f);
	}
	if (in_out_perp_color)
	{
		in_out_perp_color->red = ocem_pbr_clamp(ev->f0_perp[0], 0.0f, 1.0f);
		in_out_perp_color->green = ocem_pbr_clamp(ev->f0_perp[1], 0.0f, 1.0f);
		in_out_perp_color->blue = ocem_pbr_clamp(ev->f0_perp[2], 0.0f, 1.0f);
	}
	if (in_out_para_color)
	{
		in_out_para_color->red = ocem_pbr_clamp(ev->f0_para[0], 0.0f, 1.0f);
		in_out_para_color->green = ocem_pbr_clamp(ev->f0_para[1], 0.0f, 1.0f);
		in_out_para_color->blue = ocem_pbr_clamp(ev->f0_para[2], 0.0f, 1.0f);
	}
	return 1;
}

static uint32_t ocem_pbr_floor_pow2(uint32_t v)
{
	uint32_t p = 1U;
	if (v == 0U)
		return 1U;
	while ((p << 1) != 0U && (p << 1) <= v)
		p <<= 1;
	return p;
}

static uint8_t *ocem_pbr_resample_bgra(
	uint8_t const *src,
	uint32_t sw,
	uint32_t sh,
	uint32_t dw,
	uint32_t dh)
{
	uint8_t *dst;
	uint32_t x, y;

	dst = (uint8_t *)malloc((size_t)dw * (size_t)dh * 4U);
	if (!dst)
		return NULL;
	for (y = 0U; y < dh; y++)
	{
		uint32_t sy = (uint32_t)(((uint64_t)y * (uint64_t)sh) / (uint64_t)dh);
		for (x = 0U; x < dw; x++)
		{
			uint32_t sx = (uint32_t)(((uint64_t)x * (uint64_t)sw) / (uint64_t)dw);
			uint8_t const *sp = src + ((size_t)sy * (size_t)sw + (size_t)sx) * 4U;
			uint8_t *dp = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4U;
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			dp[3] = sp[3];
		}
	}
	return dst;
}

static IDirect3DTexture8 *ocem_pbr_get_or_create_texture(uint32_t page_id)
{
	uint32_t i;
	struct ocem_pbr_tex_cache_entry *entry = NULL;
	uint8_t *bgra = NULL;
	uint32_t src_w = 0U, src_h = 0U;
	uint32_t dst_w = 0U, dst_h = 0U;
	int max_tex;
	uint8_t *upload_buf = NULL;
	int free_upload_via_ocem = 0;
	IDirect3DTexture8 *tex = NULL;
	D3DLOCKED_RECT locked_rect;

	if (!global_d3d_device || !ocem_active_has_texture_page(page_id))
		return NULL;

	for (i = 0U; i < s_pbr_tex_count; i++)
	{
		if (s_pbr_textures[i].page_id == page_id)
			return s_pbr_textures[i].failed ? NULL : s_pbr_textures[i].tex;
	}

	if (s_pbr_tex_count == s_pbr_tex_cap)
	{
		uint32_t new_cap = s_pbr_tex_cap ? s_pbr_tex_cap * 2U : 32U;
		struct ocem_pbr_tex_cache_entry *grown = (struct ocem_pbr_tex_cache_entry *)realloc(
			s_pbr_textures, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return NULL;
		s_pbr_textures = grown;
		s_pbr_tex_cap = new_cap;
	}
	entry = &s_pbr_textures[s_pbr_tex_count++];
	entry->page_id = page_id;
	entry->tex = NULL;
	entry->failed = 1;

	if (!ocem_active_decode_texture_page_bgra(page_id, &bgra, &src_w, &src_h) || !bgra || src_w == 0U || src_h == 0U)
	{
		if (bgra) ocem_free(bgra);
		return NULL;
	}

	dst_w = ocem_pbr_floor_pow2(src_w);
	dst_h = ocem_pbr_floor_pow2(src_h);
	max_tex = ocem_config_max_texture_size();
	if (max_tex > 0)
	{
		while ((dst_w > (uint32_t)max_tex || dst_h > (uint32_t)max_tex) && dst_w >= 8U && dst_h >= 8U)
		{
			dst_w >>= 1;
			dst_h >>= 1;
		}
	}

	if (dst_w == src_w && dst_h == src_h)
	{
		upload_buf = bgra;
		free_upload_via_ocem = 1;
	}
	else
	{
		upload_buf = ocem_pbr_resample_bgra(bgra, src_w, src_h, dst_w, dst_h);
		ocem_free(bgra);
		if (!upload_buf)
			return NULL;
	}

	if (IDirect3DDevice8_CreateTexture(
			global_d3d_device, (UINT)dst_w, (UINT)dst_h, 1, 0,
			D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex) >= 0 && tex)
	{
		memset(&locked_rect, 0, sizeof(locked_rect));
		if (IDirect3DTexture8_LockRect(tex, 0, &locked_rect, NULL, 0) >= 0 && locked_rect.pBits)
		{
			rasterizer_xbox_bitmap_swizzle2d_long(locked_rect.pBits, upload_buf, (long)dst_w, (long)dst_h);
			IDirect3DTexture8_UnlockRect(tex, 0);
			entry->tex = tex;
			entry->failed = 0;
		}
		else
		{
			IDirect3DTexture8_Release(tex);
			tex = NULL;
		}
	}

	if (free_upload_via_ocem)
		ocem_free(upload_buf);
	else
		free(upload_buf);

	return entry->tex;
}

int ocem_pbr_override_texture_stage(
	void const *shader_ptr,
	uint32_t pbr_tex_slot,
	unsigned long d3d_stage)
{
	struct ocem_pbr_eval const *ev;
	IDirect3DTexture8 *tex;

	if (!global_d3d_device || pbr_tex_slot >= 8U)
		return 0;
	ev = ocem_pbr_find_for_shader(shader_ptr);
	if (!ev || !ev->has_otex_slot[pbr_tex_slot])
		return 0;
	tex = ocem_pbr_get_or_create_texture(ev->otex_page_ids[pbr_tex_slot]);
	if (!tex)
		return 0;
	IDirect3DDevice8_SetTexture(global_d3d_device, d3d_stage, (IDirect3DBaseTexture8 *)tex);
	return 1;
}

#endif /* OCEM_STANDALONE_TEST */
