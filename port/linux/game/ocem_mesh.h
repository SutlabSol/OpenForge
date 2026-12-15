/*
OCEM_MESH.H

Quantized vertex & delta-varint triangle index codec for OCEM_CHUNK_BSP_GPU_MESH.
Produces Halo environment_compressed vertices (32 bytes) and
environment_lightmap_compressed vertices (8 bytes) plus uint16 chunk index
buffers across LOD0 / LOD1 / LOD2.
*/

#ifndef __OCEM_MESH_H
#define __OCEM_MESH_H

#include "ocem_format.h"
#include <stdint.h>

struct ocem_env_vertex_compressed
{
	float px, py, pz;
	uint32_t normal_11_11_10;
	uint32_t binormal_11_11_10;
	uint32_t tangent_11_11_10;
	float u, v;
};

struct ocem_lm_vertex_compressed
{
	uint32_t incident_11_11_10;
	int16_t u;
	int16_t v;
};

typedef char verify_ocem_env_vert_size[sizeof(struct ocem_env_vertex_compressed) == 32 ? 1 : -1];
typedef char verify_ocem_lm_vert_size[sizeof(struct ocem_lm_vertex_compressed) == 8 ? 1 : -1];

struct ocem_mesh_chunk_cpu
{
	float min_xyz[3];
	float max_xyz[3];
	float uv_min[2];
	float uv_max[2];
	int16_t lightmap_index;
	int16_t material_index;
	uint32_t vertex_count;
	uint32_t total_index_count;
	uint32_t lod_first_index[3];
	uint32_t lod_index_count[3];
	struct ocem_env_vertex_compressed *vertices;
	struct ocem_lm_vertex_compressed *lm_vertices;
	uint16_t *indices;
};

struct ocem_bsp_mesh
{
	uint32_t chunk_count;
	uint32_t total_triangles_lod0;
	uint32_t total_vertices;
	struct ocem_mesh_chunk_cpu *chunks;
};

/* Pack/unpack unit 3D vector as 11:11:10 Halo compressed vector */
uint32_t ocem_pack_vec_11_11_10(float x, float y, float z);
void ocem_unpack_vec_11_11_10(uint32_t packed, float *out_x, float *out_y, float *out_z);

/* Octahedral unit-vector encode/decode */
void ocem_oct_encode(float x, float y, float z, int16_t *out_ox, int16_t *out_oy);
void ocem_oct_decode(int16_t ox, int16_t oy, float *out_x, float *out_y, float *out_z);

/* Delta + high-water-mark ULEB128 varint uint16 index stream codec */
uint32_t ocem_encode_delta_indices(
	uint16_t const *indices,
	uint32_t index_count,
	uint8_t *out_buf,
	uint32_t out_cap);

int ocem_decode_delta_indices(
	uint8_t const *src,
	uint32_t src_bytes,
	uint32_t expected_count,
	uint32_t vertex_count,
	uint16_t *out_indices);

/* Unpack an OCEM_CHUNK_BSP_GPU_MESH raw (decompressed) payload into CPU chunks */
int ocem_mesh_unpack_bsp(
	uint8_t const *raw_payload,
	uint32_t raw_bytes,
	struct ocem_bsp_mesh *out_mesh);

/* Pack CPU chunks into raw OCEM_CHUNK_BSP_GPU_MESH bytes (malloc'd *out_buf) */
int ocem_mesh_pack_bsp(
	struct ocem_mesh_chunk_cpu const *chunks,
	uint32_t chunk_count,
	uint8_t **out_buf,
	uint32_t *out_bytes);

void ocem_bsp_mesh_dispose(struct ocem_bsp_mesh *mesh);

#endif /* __OCEM_MESH_H */
