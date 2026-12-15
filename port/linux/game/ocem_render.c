/*
OCEM_RENDER.C

Static GPU chunk renderer for OCEM v1/v2 extended structure BSPs (C89).
Uploads each spatial chunk into native Direct3D/OpenGL static vertex and index
buffers and culls per frame against render.frustum with profile-aware LOD.
*/

#include "../include/ocem_profile.h"
#include "ocem_codecs.h"
#include "ocem_render.h"

#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "bitmaps/bitmap_group_runtime.h"
#include "physics/breakable_surfaces.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "render/render.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Restore CRT allocator symbols so cseries.h's debug_free never sees CRT calloc blocks */
#undef malloc
#undef calloc
#undef realloc
#undef free

enum
{
	_ocem_structure_material_coplanar_bit = 0,
	_ocem_structure_material_fog_plane_bit
};

struct ocem_render_chunk
{
	float min_xyz[3];
	float max_xyz[3];
	float center_xyz[3];
	float radius;
	int16_t lightmap_index;
	int16_t material_index;
	uint32_t lod_first_tri[3];
	uint32_t lod_tri_count[3];
	/* Contiguous pair: rasterizer_xbox_environment passes &vertex_buffers[0] and reads +1 for lightmap verts */
	struct vertex_buffer vertex_buffers[2];
	struct triangle_buffer index_buffer;
};

static struct
{
	struct structure_bsp const *bsp;
	uint32_t chunk_count;
	struct ocem_render_chunk *chunks;
	struct triangle_buffer const *active_ib;
	struct vertex_buffer const *active_lm_vb;
} ocem_render_globals;

static int aabb_in_frustum(
	float const min_xyz[3],
	float const max_xyz[3],
	struct render_frustum const *frustum)
{
	int p;

	for (p = 0; p < 6; p++)
	{
		real_plane3d const *pl = &frustum->world_planes[p];
		float px = pl->n.i >= 0.0f ? max_xyz[0] : min_xyz[0];
		float py = pl->n.j >= 0.0f ? max_xyz[1] : min_xyz[1];
		float pz = pl->n.k >= 0.0f ? max_xyz[2] : min_xyz[2];

		if (pl->n.i * px + pl->n.j * py + pl->n.k * pz - pl->d < -0.5f)
			return 0;
	}
	return 1;
}

static int select_chunk_lod(
	struct ocem_render_chunk const *ch,
	real_point3d const *cam_pos,
	int lod_bias)
{
	float dx = ch->center_xyz[0] - cam_pos->x;
	float dy = ch->center_xyz[1] - cam_pos->y;
	float dz = ch->center_xyz[2] - cam_pos->z;
	float dist_sq = dx * dx + dy * dy + dz * dz;
	int lod = lod_bias;

	/* Universal automatically sheds distant triangles beyond 35/80 world units;
	   PC UNLIMITED keeps full LOD0 unless user raises ocem.lod_bias */
#if OCEM_BUILD_PROFILE == OCEM_PROFILE_UNIVERSAL
	if (dist_sq > 80.0f * 80.0f && ch->lod_tri_count[2] > 0)
		lod += 2;
	else if (dist_sq > 35.0f * 35.0f && ch->lod_tri_count[1] > 0)
		lod += 1;
#else
	if (dist_sq > 160.0f * 160.0f && lod_bias > 0 && ch->lod_tri_count[2] > 0)
		lod += 1;
#endif
	if (lod > 2) lod = 2;
	if (lod < 0) lod = 0;
	while (lod > 0 && ch->lod_tri_count[lod] == 0)
		lod--;
	return lod;
}

int ocem_render_upload_bsp(
	struct ocem_bsp_mesh const *mesh,
	struct structure_bsp const *bsp)
{
	uint32_t c;
	struct ocem_render_chunk *chunks;

	ocem_render_dispose_bsp();
	if (!mesh || !bsp || mesh->chunk_count == 0 || !mesh->chunks)
		return 0;

	chunks = (struct ocem_render_chunk *)calloc((size_t)mesh->chunk_count, sizeof(*chunks));
	if (!chunks)
		return 0;

	ocem_render_globals.bsp = bsp;
	ocem_render_globals.chunk_count = mesh->chunk_count;
	ocem_render_globals.chunks = chunks;

	for (c = 0; c < mesh->chunk_count; c++)
	{
		struct ocem_mesh_chunk_cpu const *src = &mesh->chunks[c];
		struct ocem_render_chunk *dst = &chunks[c];
		float ex, ey, ez;
		int l;
		long tri_total;

		memcpy(dst->min_xyz, src->min_xyz, sizeof(dst->min_xyz));
		memcpy(dst->max_xyz, src->max_xyz, sizeof(dst->max_xyz));
		dst->center_xyz[0] = 0.5f * (src->min_xyz[0] + src->max_xyz[0]);
		dst->center_xyz[1] = 0.5f * (src->min_xyz[1] + src->max_xyz[1]);
		dst->center_xyz[2] = 0.5f * (src->min_xyz[2] + src->max_xyz[2]);
		ex = src->max_xyz[0] - src->min_xyz[0];
		ey = src->max_xyz[1] - src->min_xyz[1];
		ez = src->max_xyz[2] - src->min_xyz[2];
		dst->radius = 0.5f * (float)sqrt((double)(ex * ex + ey * ey + ez * ez));
		dst->lightmap_index = src->lightmap_index;
		dst->material_index = src->material_index;

		for (l = 0; l < 3; l++)
		{
			dst->lod_first_tri[l] = src->lod_first_index[l] / 3U;
			dst->lod_tri_count[l] = src->lod_index_count[l] / 3U;
		}
		tri_total = (long)(src->total_index_count / 3U);

		if (!rasterizer_vertex_buffer_new(
				&dst->vertex_buffers[0],
				_rasterizer_vertex_type_environment_compressed,
				(long)src->vertex_count,
				src->vertices,
				(long)(src->vertex_count * sizeof(struct ocem_env_vertex_compressed))) ||
			!rasterizer_vertex_buffer_new(
				&dst->vertex_buffers[1],
				_rasterizer_vertex_type_environment_lightmap_compressed,
				(long)src->vertex_count,
				src->lm_vertices,
				(long)(src->vertex_count * sizeof(struct ocem_lm_vertex_compressed))) ||
			!rasterizer_triangle_buffer_new(
				&dst->index_buffer,
				_triangle_buffer_type_triangles,
				tri_total,
				src->indices))
		{
			ocem_render_dispose_bsp();
			return 0;
		}
	}

	error(_error_silent, "ocem: uploaded %lu GPU chunks (%lu LOD0 triangles, profile: %s)",
		(unsigned long)mesh->chunk_count,
		(unsigned long)mesh->total_triangles_lod0,
		OCEM_BUILD_TAG);
	return 1;
}

void ocem_render_dispose_bsp(void)
{
	uint32_t c;

	if (ocem_render_globals.chunks)
	{
		for (c = 0; c < ocem_render_globals.chunk_count; c++)
		{
			struct ocem_render_chunk *ch = &ocem_render_globals.chunks[c];
			rasterizer_vertex_buffer_delete(&ch->vertex_buffers[0]);
			rasterizer_vertex_buffer_delete(&ch->vertex_buffers[1]);
			rasterizer_triangle_buffer_delete(&ch->index_buffer);
		}
		free(ocem_render_globals.chunks);
	}
	memset(&ocem_render_globals, 0, sizeof(ocem_render_globals));
}

unsigned char ocem_render_is_active(struct structure_bsp const *bsp)
{
	return (bsp && bsp == ocem_render_globals.bsp &&
		ocem_render_globals.chunk_count > 0 && ocem_render_globals.chunks &&
		ocem_config_gpu_mesh()) ? 1 : 0;
}

struct triangle_buffer const *ocem_render_current_triangle_buffer(void)
{
	return ocem_render_globals.active_ib;
}

struct triangle_buffer const *ocem_render_triangle_buffer_for_vertex_buffer(
	struct vertex_buffer const *vertex_buffer)
{
	if (vertex_buffer && ocem_render_globals.chunks && ocem_render_globals.chunk_count > 0)
	{
		size_t stride = sizeof(struct ocem_render_chunk);
		uintptr_t base = (uintptr_t)ocem_render_globals.chunks + offsetof(struct ocem_render_chunk, vertex_buffers);
		uintptr_t end = base + (size_t)ocem_render_globals.chunk_count * stride;
		uintptr_t ptr = (uintptr_t)vertex_buffer;

		if (ptr >= base && ptr < end)
		{
			size_t delta = (size_t)(ptr - base);
			if ((delta % stride) == 0)
				return &ocem_render_globals.chunks[delta / stride].index_buffer;
		}
	}
	return ocem_render_globals.active_ib;
}

struct vertex_buffer const *ocem_render_current_lm_vertex_buffer(void)
{
	return ocem_render_globals.active_lm_vb;
}

int ocem_render_prepare_draw(
	long first_triangle_index,
	long *triangle_count,
	struct vertex_buffer const *vb0,
	struct vertex_buffer const *vb1,
	void **out_index_buffer,
	long *out_vertex_size0,
	long *out_vertex_size1)
{
	struct triangle_buffer const *tb;
	long remaining;

	if (!triangle_count || !vb0 || !vb0->hardware_format)
		return 0;
	if (vb1 && !vb1->hardware_format)
		return 0;
	tb = ocem_render_triangle_buffer_for_vertex_buffer(vb0);
	if (!tb || !tb->hardware_format || tb->count <= 0)
		return 0;
	if (first_triangle_index < 0 || first_triangle_index >= tb->count)
		return 0;
	remaining = tb->count - first_triangle_index;
	if (*triangle_count > remaining)
		*triangle_count = remaining;
	if (*triangle_count <= 0)
		return 0;

	*out_index_buffer = tb->hardware_format;
	*out_vertex_size0 = rasterizer_geometry_get_vertex_size(vb0->type);
	if (out_vertex_size1)
		*out_vertex_size1 = vb1 ? rasterizer_geometry_get_vertex_size(vb1->type) : 0;
	return 1;
}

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
		real_point3d const *centroid,
		real_plane3d const *plane,
		real_vector3d const *fog_offset,
		void const *lighting,
		unsigned long geometry_flags),
	real_vector3d const *fog_offset_vector)
{
	long lm_idx;
	int lod_bias;

	if (!ocem_render_is_active(structure_bsp))
		return;
	lod_bias = ocem_config_lod_bias();

	for (lm_idx = 0; lm_idx < structure_bsp->lightmaps.count; lm_idx++)
	{
		struct structure_lightmap *lightmap = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->lightmaps, lm_idx, struct structure_lightmap);
		struct bitmap_data const *lightmap_bitmap = NULL;
		uint32_t c;

		if (structure_bsp->lightmap_group.index != NONE && lightmap->bitmap_index != NONE)
		{
			lightmap_bitmap = bitmap_group_try_and_get_bitmap(
				structure_bsp->lightmap_group.index,
				lightmap->bitmap_index);
		}
		if (begin_lightmap)
			begin_lightmap(lightmap_bitmap);

		for (c = 0; c < ocem_render_globals.chunk_count; c++)
		{
			struct ocem_render_chunk const *ch = &ocem_render_globals.chunks[c];
			struct structure_material *material;
			struct shader *shader;
			int lod;
			uint32_t tri_first;
			uint32_t tri_count;

			if ((long)ch->lightmap_index != lm_idx)
				continue;
			if (ch->material_index < 0 || ch->material_index >= lightmap->materials.count)
				continue;
			if (!aabb_in_frustum(ch->min_xyz, ch->max_xyz, &render.frustum))
				continue;

			material = TAG_BLOCK_GET_ELEMENT(
				&lightmap->materials, ch->material_index, struct structure_material);
			if (!breakable_surface_extant(material->breakable_surface_index))
				continue;
			shader = shader_definition_get(material->shader.index);
			if (!shader)
				continue;

			lod = select_chunk_lod(ch, &render.camera.position, lod_bias);
			tri_first = ch->lod_first_tri[lod];
			tri_count = ch->lod_tri_count[lod];
			if (tri_count == 0)
				continue;

			ocem_render_globals.active_ib = &ch->index_buffer;
			ocem_render_globals.active_lm_vb = &ch->vertex_buffers[1];

			if (!shader_type_is_transparent(shader->base.type))
			{
				if (draw_triangles)
				{
					draw_triangles(
						shader,
						material->permutation_index,
						OCEM_STATIC_TRIANGLE_BUFFER_SENTINEL,
						(long)tri_first,
						(long)tri_count,
						&ch->vertex_buffers[0]);
				}
			}
			else if (draw_transparent_triangles)
			{
				draw_transparent_triangles(
					shader,
					material->permutation_index,
					lightmap_bitmap,
					OCEM_STATIC_TRIANGLE_BUFFER_SENTINEL,
					(long)tri_first,
					(long)tri_count,
					&ch->vertex_buffers[0],
					&material->centroid,
					TEST_FLAG(material->flags, _ocem_structure_material_coplanar_bit)
						? &material->plane : NULL,
					TEST_FLAG(material->flags, _ocem_structure_material_fog_plane_bit)
						? fog_offset_vector : global_zero_vector3d,
					&material->lighting,
					0);
			}
		}

		ocem_render_globals.active_ib = NULL;
		ocem_render_globals.active_lm_vb = NULL;
		if (end_lightmap)
			end_lightmap();
	}
}
