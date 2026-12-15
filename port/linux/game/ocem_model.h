/*
OCEM_MODEL.H

OCEM v2 quantized gbxmodel geometry codec ("OMDL", OCEM_CHUNK_MODEL_GEO = 8).
Zero engine-header dependencies; safe for inclusion by standalone build/test tools.
*/

#ifndef __OCEM_MODEL_H
#define __OCEM_MODEL_H

#include <stdint.h>

struct ocem_model_part_desc
{
	uint32_t tag_index;
	uint16_t geometry_index;
	uint16_t part_index;
	uint32_t vertex_count;
	uint32_t index_count;
	uint32_t vertex_offset; /* byte offset relative to vertex_data_offset */
	uint32_t index_offset;  /* byte offset relative to index_data_offset */
	uint32_t index_bytes;
	float pos_min[3];
	float pos_scale[3];
	float uv_min[2];
	float uv_scale[2];
	uint32_t flags;
};

struct ocem_model_vertex_input
{
	float position[3];
	float normal[3];
	float binormal[3];
	float tangent[3];
	float texcoord[2];
	uint8_t node0;
	uint8_t node1;
	float node0_weight;
};

struct ocem_decoded_model_vertex
{
	float position[3];
	float normal[3];
	float binormal[3];
	float tangent[3];
	float texcoord[2];
	uint16_t nodes[2];
	float node_weights[2];
};

struct ocem_model_part_build_input
{
	uint32_t tag_index;
	uint16_t geometry_index;
	uint16_t part_index;
	uint32_t flags;
	uint32_t vertex_count;
	struct ocem_model_vertex_input const *vertices;
	uint32_t index_count;
	uint16_t const *indices;
};

struct ocem_model_table
{
	uint16_t flags;
	uint32_t part_count;
	uint32_t total_vertices;
	uint32_t total_indices;
	struct ocem_model_part_desc *parts;
	uint8_t *vertex_data;
	uint32_t vertex_data_bytes;
	uint8_t *index_data;
	uint32_t index_data_bytes;
};

int ocem_model_pack(
	struct ocem_model_part_build_input const *parts,
	uint32_t part_count,
	uint8_t **out_buf,
	uint32_t *out_bytes);

int ocem_model_unpack(
	uint8_t const *buf,
	uint32_t bytes,
	struct ocem_model_table *out);

void ocem_model_free(
	struct ocem_model_table *table);

struct ocem_model_part_desc const *ocem_model_find_part(
	struct ocem_model_table const *table,
	uint32_t tag_index,
	uint16_t geometry_index,
	uint16_t part_index);

int ocem_model_decode_part_vertices(
	struct ocem_model_table const *table,
	struct ocem_model_part_desc const *part,
	struct ocem_decoded_model_vertex *out_vertices);

int ocem_model_decode_part_indices(
	struct ocem_model_table const *table,
	struct ocem_model_part_desc const *part,
	uint16_t *out_indices);

#endif /* __OCEM_MODEL_H */
