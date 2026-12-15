/*
OCEM_PBR.H

OCEM v2 SHADER_PBR (0x0001) runtime material evaluator and rasterizer shader pass.
Resolves bound SHADER_PBR sidecar records by shader pointer in O(log K) and modulates
model (soso) and environment (senv) shader constants cleanly without mutating tags.
*/

#ifndef __OCEM_PBR_H
#define __OCEM_PBR_H

#include "ocem_tag_ext.h"

#ifndef OCEM_STANDALONE_TEST
#include "math/real_math.h"
#endif

struct ocem_pbr_eval
{
	float roughness;
	float metallic;
	float ao_strength;
	float normal_scale;
	float base_tint[3];
	float emissive[3];
	float f0_perp[3];
	float f0_para[3];
	float perp_alpha;
	float para_alpha;
	float diffuse_energy;
	float spec_brightness;
	uint32_t otex_page_ids[8];
	uint8_t has_otex_slot[8];
	uint32_t pbr_flags;
	int active;
};

/* Evaluate a serialized 108-byte SHADER_PBR record into sanitized, clamped PBR terms. */
void ocem_pbr_evaluate(
	struct ocem_ext_shader_pbr const *pbr,
	struct ocem_pbr_eval *out_eval);

#ifndef OCEM_STANDALONE_TEST
void ocem_pbr_bind_table(
	void const *const *shader_ptrs,
	struct ocem_ext_shader_pbr const *pbrs,
	uint32_t count);

void ocem_pbr_dispose(void);

int ocem_pbr_has_active_shaders(void);

struct ocem_pbr_eval const *ocem_pbr_find_for_shader(void const *shader_ptr);

int ocem_pbr_apply_model_shader(
	void const *shader_ptr,
	boolean has_cubemap,
	real reflection_fraction,
	real_rgb_color *in_out_diffuse,
	real_rgb_color *in_out_self_illum,
	real_argb_color *in_out_perpendicular,
	real_argb_color *in_out_parallel);

int ocem_pbr_apply_environment_lightmap(
	void const *shader_ptr,
	real_rgb_color *in_out_material_color,
	real_rgb_color *in_out_primary_illum);

int ocem_pbr_apply_environment_specular(
	void const *shader_ptr,
	real *in_out_brightness,
	real_rgb_color *in_out_perp_color,
	real_rgb_color *in_out_para_color);

int ocem_pbr_apply_environment_reflection(
	void const *shader_ptr,
	real *in_out_perp_brightness,
	real *in_out_para_brightness,
	real_rgb_color *in_out_perp_color,
	real_rgb_color *in_out_para_color);
int ocem_pbr_override_texture_stage(
	void const *shader_ptr,
	uint32_t pbr_tex_slot,
	unsigned long d3d_stage);
#endif
#endif /* __OCEM_PBR_H */
