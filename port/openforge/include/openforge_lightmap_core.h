/*
 * OPENFORGE_LIGHTMAP_CORE.H
 *
 * Pure C89 sky-radiosity tag parser and flat BVH2 builder/raytracer shared by
 * the OpenGL 4.5 compute lightmapper, CPU fallback baker, and unit test harness.
 */

#ifndef OPENFORGE_LIGHTMAP_CORE_H
#define OPENFORGE_LIGHTMAP_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENFORGE_MAX_SKY_LIGHTS 8

enum openforge_sky_light_flags
{
	OPENFORGE_SKY_LIGHT_AFFECTS_EXTERIORS = (1u << 0),
	OPENFORGE_SKY_LIGHT_AFFECTS_INTERIORS = (1u << 1)
};

struct openforge_sky_light_desc
{
	int active;
	uint32_t radiosity_flags; /* bit0=affects_exteriors, bit1=affects_interiors */
	float dir[3];             /* normalized direction pointing TOWARD the light */
	float color[3];           /* RGB color */
	float power;
	float test_distance;      /* shadow ray reach in world units */
	float angular_radius;     /* half-cone spread in radians from diameter */
};

struct openforge_sky_radiosity
{
	int valid;
	float indoor_ambient_color[3];
	float indoor_ambient_power;
	float outdoor_ambient_color[3];
	float outdoor_ambient_power;
	int light_count;
	struct openforge_sky_light_desc lights[OPENFORGE_MAX_SKY_LIGHTS];
	float primary_dir[3];
	float primary_color[3];
	float primary_power;
	float primary_azimuth_deg;
	float primary_elevation_deg;
};

/* std430-aligned 48-byte triangle for both GPU SSBO and CPU BVH traversal */
struct of_bvh_tri
{
	float v0[4]; /* xyz + pad */
	float e1[4]; /* v1 - v0 + pad */
	float e2[4]; /* v2 - v0 + pad */
};

/* std430-aligned 32-byte flat BVH2 node:
   count == 0 => internal node; children are left_or_first and left_or_first + 1
   count > 0  => leaf node starting at tris[left_or_first] with count triangles */
struct of_bvh_node
{
	float bmin[3];
	int32_t left_or_first;
	float bmax[3];
	int32_t count;
};

/* Extracts indoor/outdoor ambient radiosity and up to OPENFORGE_MAX_SKY_LIGHTS
   directional lights from a raw Halo 1 'sky ' tag body (0xD0 bytes) and its
   lights block array (0x74 bytes per entry). */
int openforge_lightmap_parse_sky_radiosity_raw(
	uint8_t const *sky_bytes,
	size_t sky_size,
	uint8_t const *lights_bytes,
	int light_count,
	struct openforge_sky_radiosity *out);

/* Builds a flat BVH2 in-place by reordering tris[0..tri_count-1].
   Allocates *out_nodes with malloc(); caller frees with free().
   Returns 1 on success (tri_count > 0), 0 on invalid/empty input. */
int of_bvh_build(
	struct of_bvh_tri *tris,
	int tri_count,
	struct of_bvh_node **out_nodes,
	int *out_node_count);

/* Exact iterative ray-occlusion check matching the GLSL compute traversal.
   dir must be non-zero (need not be unit if t_max scales accordingly, though
   normalized dir is expected). Returns 1 if any triangle hits in [t_min, t_max]. */
int of_bvh_occluded(
	struct of_bvh_tri const *tris,
	struct of_bvh_node const *nodes,
	int node_count,
	float const orig[3],
	float const dir[3],
	float t_min,
	float t_max);

typedef int (*of_tri_emit_fn)(int i0, int i1, int i2, void *user);

/* Decodes a Halo model triangle list (is_strip == 0) or precompiled strip
   (is_strip != 0) into validated, non-degenerate vertex index triples.
   Skips 0xFFFF restart/padding sentinels, degenerate triples, and indices
   >= vertex_count. Stops early if emit_fn returns 0 or max_tris is reached.
   Returns the number of triangles emitted. */
int of_decode_tri_indices(
	uint16_t const *indices,
	int index_count,
	int is_strip,
	int vertex_count,
	int max_tris,
	of_tri_emit_fn emit_fn,
	void *user);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_LIGHTMAP_CORE_H */
