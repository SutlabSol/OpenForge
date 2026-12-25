/*
 * OPENFORGE_LIGHTMAP.H
 *
 * Real-time lightmap color grading, DXT1/RGB565/BGRA8 codecs,
 * in-engine collision-raycast radiosity re-baker, and vanilla CE v609
 * lightmap map baker for OpenForge.
 */

#ifndef OPENFORGE_LIGHTMAP_H
#define OPENFORGE_LIGHTMAP_H

#include "openforge_lightmap_core.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_BAKE_LIGHTS 64

enum openforge_bake_light_type
{
	OPENFORGE_LIGHT_POINT = 0,
	OPENFORGE_LIGHT_SPOT = 1,
	OPENFORGE_LIGHT_DIRECTIONAL = 2
};

struct openforge_bake_light
{
	int active;
	int type;
	float pos[3];
	float dir[3];
	float color[3];
	float intensity;
	float radius;
	float cone_cos; /* Inner/outer cosine threshold for spotlight */
	float source_radius; /* Physical emitter radius for soft shadow PCF (0 = hard, default 0.35) */
	int cast_shadows;
	char label[32];
};

struct openforge_lightmap_grade
{
	int enabled;
	float tint[3];      /* 0.1..2.0 per-channel multiplier (1,1,1 = identity) */
	float exposure;     /* 0.1..3.0 (1.0 = identity) */
	float gamma;        /* 0.4..2.4 (1.0 = identity) */
	float contrast;     /* 0.2..2.0 (1.0 = identity) */
	float saturation;   /* 0.0..2.0 (1.0 = identity) */
	float shadow_lift;  /* 0.0..0.35 (0.0 = identity) */
	int target_page;    /* -1 = all lightmap pages */
};

struct openforge_lightmap_rebake_opts
{
	int active;
	float blend;               /* 0..1 mix against original lightmap (1.0 = full rebake) */
	float sky_top[3];
	float sky_ground[3];
	float sun_dir[3];
	float sun_color[3];
	float sun_intensity;
	float bounce_strength;     /* 0..1 */
	int use_collision_rays;    /* 1 = cast shadow rays via collision_test_vector */
	int quality_preset;        /* 0 = FAST PREVIEW (3-ray), 1 = HIGH SOFT SHADOWS (5-ray PCF + 8-ray AO) */
	float sky_ao_strength;     /* 0..1 hemisphere sky-visibility AO (keeps base interiors shaded) */
	float keep_interior_lamps; /* 0..1 preserves stock interior artificial light where sky_vis is low */
	int uv_dilation_px;        /* 0..8 flood-fill UV gutter dilation passes */
	int denoise_passes;        /* 0..2 edge-preserving bilateral denoise passes */
	int use_sky_radiosity;     /* 1 = use extracted sky_rad indoor/outdoor & sky lights */
	int force_cpu;             /* 1 = bypass GPU compute and use CPU fallback */
	int midnight_zero_sun;     /* 1 = force fresh midnight zero-sun base (skip sunlit cache & fill uncovered texels) */
	struct openforge_sky_radiosity sky_rad;
};

struct forge_byte_buf;

void openforge_lightmap_grade_defaults(struct openforge_lightmap_grade *g);
void openforge_lightmap_rebake_defaults(struct openforge_lightmap_rebake_opts *r);
int openforge_lightmap_extract_sky_radiosity_live(long sky_tag_index, struct openforge_sky_radiosity *out);
void openforge_lightmap_apply_sky_radiosity_to_opts(
	struct openforge_sky_radiosity const *sr,
	struct openforge_lightmap_rebake_opts *opts);
int openforge_lightmap_gpu_is_ready(void);
int openforge_lightmap_last_used_gpu(void);
double openforge_lightmap_last_bake_ms(void);
void openforge_lightmap_level_reset(void);
void openforge_lightmap_clear_test_stash(void);
int openforge_lightmap_stash_for_test_mode(void);
int openforge_lightmap_restore_from_test_mode(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts);
int openforge_lightmap_restore_dynamic_normals_live(void);
int openforge_lightmap_reset_live(void);
int openforge_lightmap_baked_page_count(void);
int openforge_lightmap_toggle_before_after(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts);
int openforge_lightmap_is_showing_before(void);

/* Incremental page-by-page live rebake with HUD progress bar */
int openforge_lightmap_rebake_begin(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade);
int openforge_lightmap_rebake_dirty_begin(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade,
	float const *dirty_center,
	float dirty_radius);
int openforge_lightmap_rebake_dirty_begin_ex(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade,
	float const *dirty_center,
	float dirty_radius,
	int silent);
int openforge_lightmap_rebake_step(void);
int openforge_lightmap_rebake_in_progress(void);
void openforge_lightmap_draw_progress_hud(short win_x0, short win_y0, short win_x1, short win_y1, long font_index);

/* Level 1: real-time color grading applied to loaded BSP lightmaps + GPU refresh */
int openforge_lightmap_apply_live(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts);

/* Level 2: on-demand UV triangle rasterization + Halo collision_test_vector shadow baker */
int openforge_lightmap_rebake_live(
	struct openforge_lightmap_rebake_opts const *opts,
	struct openforge_bake_light const *lights,
	int light_count,
	struct openforge_lightmap_grade const *grade);

/* Returns count of currently cached live lightmap pages (0 if untouched/none) */
int openforge_lightmap_has_edits(
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts,
	struct openforge_bake_light const *lights,
	int light_count);

/* Bakes lightmap grading & re-baked illumination into a CE v609 map buffer.
   Reuses cached rebake buffers when matching the current map, OR computes analytic
   grading/rebake offline from the CE BSP + lights (used by CLI tests / headless bake). */
int openforge_lightmap_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	struct openforge_lightmap_grade const *grade,
	struct openforge_lightmap_rebake_opts const *rebake_opts,
	struct openforge_bake_light const *lights,
	int light_count);

/* Sync dynamic object lighting/shadows (sbsp lightmap_vertices radiosity normals
   + default_lighting) with Sun Azimuth/Elevation in live runtime & CE v609 bake.
   sun_dir points TOWARD the sun (normalized). */
int openforge_lightmap_sync_dynamic_normals_live(
	float const sun_dir[3],
	float const sun_color[3],
	float const ambient_color[3],
	float const shadow_color[3],
	float shadow_strength);

int openforge_lightmap_sync_dynamic_normals_ce(
	struct forge_byte_buf *out,
	uint32_t tag_data_offset,
	uint32_t scnr_foff,
	float const sun_dir[3],
	float const sun_color[3],
	float const ambient_color[3],
	float const shadow_color[3],
	float shadow_strength);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_LIGHTMAP_H */
