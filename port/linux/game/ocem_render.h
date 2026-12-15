/*
OCEM_RENDER.H

Static GPU chunk renderer for OCEM_CHUNK_BSP_GPU_MESH.
Bypasses per-frame dynamic triangle ring limits by keeping quantized-unpacked
vertex buffers and delta-decoded uint16 index buffers resident per spatial chunk
and driving Halo's native lightmap/shader/fog/dynamic-light passes through
OCEM_STATIC_TRIANGLE_BUFFER_SENTINEL.
*/

#ifndef __OCEM_RENDER_H
#define __OCEM_RENDER_H

#include "ocem_mesh.h"

#define OCEM_STATIC_TRIANGLE_BUFFER_SENTINEL (-2L)

struct structure_bsp;
struct bitmap_data;
struct shader;
struct vertex_buffer;
struct triangle_buffer;
struct render_lighting;
struct render_fog;
union real_point3d;
union real_vector3d;
struct real_plane3d;

int ocem_render_upload_bsp(
	struct ocem_bsp_mesh const *mesh,
	struct structure_bsp const *bsp);

void ocem_render_dispose_bsp(void);

unsigned char ocem_render_is_active(struct structure_bsp const *bsp);

struct triangle_buffer const *ocem_render_current_triangle_buffer(void);
struct triangle_buffer const *ocem_render_triangle_buffer_for_vertex_buffer(
	struct vertex_buffer const *vertex_buffer);
struct vertex_buffer const *ocem_render_current_lm_vertex_buffer(void);
int ocem_render_prepare_draw(
	long first_triangle_index,
	long *triangle_count,
	struct vertex_buffer const *vb0,
	struct vertex_buffer const *vb1,
	void **out_index_buffer,
	long *out_vertex_size0,
	long *out_vertex_size1);

void ocem_render_pass(
	struct structure_bsp *structure_bsp,
	void (*begin_lightmap)(struct bitmap_data const *lightmap_bitmap),
	void (*draw_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffer),
	void (*end_lightmap)(void),
	void (*draw_transparent_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		struct bitmap_data const *lightmap,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffers,
		union real_point3d const *centroid,
		struct real_plane3d const *plane,
		union real_vector3d const *fog_offset,
		void const *lighting,
		unsigned long geometry_flags),
	union real_vector3d const *fog_offset_vector);

#endif /* __OCEM_RENDER_H */
