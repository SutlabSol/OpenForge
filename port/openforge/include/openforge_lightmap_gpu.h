/*
 * OPENFORGE_LIGHTMAP_GPU.H
 *
 * OpenGL 4.5 Compute Shader lightmapper interface. Compiles without GL/XDK
 * dependencies so the game-side lightmap coordinator can drive GPU BVH
 * raytracing, G-buffer caching, bilateral denoise, and gutter dilation cleanly.
 */

#ifndef OPENFORGE_LIGHTMAP_GPU_H
#define OPENFORGE_LIGHTMAP_GPU_H

#include "openforge_lightmap_core.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_GPU_LM_MAX_PAGES 256
#define OF_GPU_LM_MAX_SKY_LIGHTS 8
#define OF_GPU_LM_MAX_BAKE_LIGHTS 64

struct of_gpu_sky_light
{
	float dir_angrad[4];   /* xyz = dir toward light, w = angular_radius */
	float color_power[4];  /* rgb = radiosity color, w = power */
	float flags_dist[4];   /* x = flags (1=ext, 2=int, 3=both), y = test_distance */
};

struct of_gpu_bake_light
{
	float pos_radius[4];      /* xyz = world pos, w = radius */
	float dir_cone[4];        /* xyz = normalized spot/dir vector, w = cone_cos */
	float color_intensity[4]; /* rgb = color, w = intensity */
	float meta[4];            /* x = type (0=point, 1=spot, 2=dir), y = cast_shadows, z = inner_cone_cos, w = source_radius */
};

/* All-vec4 std430 parameter block matching GPU uniform/storage buffer 1:1 */
struct of_gpu_bake_params
{
	float indoor_ambient[4];   /* rgb + power */
	float outdoor_ambient[4];  /* rgb + power */
	float sky_top[4];          /* rgb + pad */
	float sky_ground[4];       /* rgb + pad */
	float sun_dir_int[4];      /* xyz + sun_intensity */
	float sun_color_blend[4];  /* rgb + blend */
	float scalars0[4];         /* x=bounce, y=sky_ao, z=keep_lamps, w=use_sky_rad */
	float counts0[4];          /* x=quality, y=use_rays, z=sky_light_count, w=bake_light_count */
	float post0[4];            /* x=denoise_passes, y=uv_dilation_px, z=width, w=height */
	struct of_gpu_sky_light sky_lights[OF_GPU_LM_MAX_SKY_LIGHTS];
	struct of_gpu_bake_light bake_lights[OF_GPU_LM_MAX_BAKE_LIGHTS];
};

int openforge_lightmap_gpu_available(void);
double openforge_lightmap_gpu_now_ms(void);

int openforge_lightmap_gpu_has_scene(uint64_t geom_hash);
int openforge_lightmap_gpu_upload_scene(
	uint64_t geom_hash,
	struct of_bvh_tri const *tris,
	int tri_count,
	struct of_bvh_node const *nodes,
	int node_count);

int openforge_lightmap_gpu_has_page_gbuffer(long bsp_tag_index, int page_idx, int w, int h);
int openforge_lightmap_gpu_upload_page_gbuffer(
	long bsp_tag_index,
	int page_idx,
	int w,
	int h,
	float const *pos_cov,
	float const *nrm_pad,
	float const *orig_rgb);

int openforge_lightmap_gpu_rebake_page(
	int page_idx,
	struct of_gpu_bake_params const *params,
	uint8_t *out_rgba);

void openforge_lightmap_gpu_level_reset(void);
void openforge_lightmap_gpu_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_LIGHTMAP_GPU_H */
