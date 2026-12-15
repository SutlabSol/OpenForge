/*
OCEM_MODEL.C

OCEM v2 quantized gbxmodel geometry codec ("OMDL").
24-byte quantized skinned vertices + delta-ULEB128 triangle/strip indices.
Strictly C89 / -std=gnu89 compatible.
*/

#include "ocem_model.h"
#include "ocem_format.h"
#include "ocem_mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void omdl_normalize3(float const in_v[3], float out_v[3])
{
	double len = sqrt((double)in_v[0] * (double)in_v[0] +
		(double)in_v[1] * (double)in_v[1] +
		(double)in_v[2] * (double)in_v[2]);

	if (len > 1e-8)
	{
		out_v[0] = (float)((double)in_v[0] / len);
		out_v[1] = (float)((double)in_v[1] / len);
		out_v[2] = (float)((double)in_v[2] / len);
	}
	else
	{
		out_v[0] = 0.0f;
		out_v[1] = 0.0f;
		out_v[2] = 1.0f;
	}
}

static void omdl_cross3(float const a[3], float const b[3], float out_c[3])
{
	out_c[0] = a[1] * b[2] - a[2] * b[1];
	out_c[1] = a[2] * b[0] - a[0] * b[2];
	out_c[2] = a[0] * b[1] - a[1] * b[0];
}

struct omdl_sort_item
{
	struct ocem_model_part_build_input const *input;
	uint32_t orig_index;
};

static int omdl_cmp_sort_item(void const *a, void const *b)
{
	struct omdl_sort_item const *sa = (struct omdl_sort_item const *)a;
	struct omdl_sort_item const *sb = (struct omdl_sort_item const *)b;
	uint32_t ta = sa->input->tag_index & 0xFFFFU;
	uint32_t tb = sb->input->tag_index & 0xFFFFU;

	if (ta < tb) return -1;
	if (ta > tb) return 1;
	if (sa->input->geometry_index < sb->input->geometry_index) return -1;
	if (sa->input->geometry_index > sb->input->geometry_index) return 1;
	if (sa->input->part_index < sb->input->part_index) return -1;
	if (sa->input->part_index > sb->input->part_index) return 1;
	if (sa->orig_index < sb->orig_index) return -1;
	if (sa->orig_index > sb->orig_index) return 1;
	return 0;
}

static int omdl_cmp_desc(
	struct ocem_model_part_desc const *desc,
	uint32_t tag_index,
	uint16_t geometry_index,
	uint16_t part_index)
{
	uint32_t dt = desc->tag_index & 0xFFFFU;
	uint32_t qt = tag_index & 0xFFFFU;

	if (dt < qt) return -1;
	if (dt > qt) return 1;
	if (desc->geometry_index < geometry_index) return -1;
	if (desc->geometry_index > geometry_index) return 1;
	if (desc->part_index < part_index) return -1;
	if (desc->part_index > part_index) return 1;
	return 0;
}

int ocem_model_pack(
	struct ocem_model_part_build_input const *parts,
	uint32_t part_count,
	uint8_t **out_buf,
	uint32_t *out_bytes)
{
	struct omdl_sort_item *sorted = NULL;
	uint32_t *index_byte_counts = NULL;
	uint8_t **encoded_indices = NULL;
	uint64_t total_verts = 0;
	uint64_t total_inds = 0;
	uint64_t total_ind_bytes = 0;
	uint32_t part_table_offset;
	uint32_t vertex_data_offset;
	uint32_t index_data_offset;
	uint64_t total_bytes;
	uint8_t *buf;
	uint32_t i;
	uint32_t cur_v_off = 0;
	uint32_t cur_i_off = 0;

	if (!out_buf || !out_bytes)
		return 0;
	*out_buf = NULL;
	*out_bytes = 0;
	if (part_count > 0 && !parts)
		return 0;

	if (part_count == 0)
	{
		buf = (uint8_t *)malloc(OCEM_OMDL_HDR_BYTES);
		if (!buf)
			return 0;
		memset(buf, 0, OCEM_OMDL_HDR_BYTES);
		ocem_w32(buf + 0x00, OCEM_OMDL_MAGIC);
		ocem_w16(buf + 0x04, OCEM_OMDL_VERSION);
		ocem_w16(buf + 0x06, 0U);
		ocem_w32(buf + 0x08, 0U);
		ocem_w32(buf + 0x0C, 0U);
		ocem_w32(buf + 0x10, 0U);
		ocem_w32(buf + 0x14, OCEM_OMDL_HDR_BYTES);
		ocem_w32(buf + 0x18, OCEM_OMDL_HDR_BYTES);
		ocem_w32(buf + 0x1C, OCEM_OMDL_HDR_BYTES);
		*out_buf = buf;
		*out_bytes = OCEM_OMDL_HDR_BYTES;
		return 1;
	}

	sorted = (struct omdl_sort_item *)malloc((size_t)part_count * sizeof(*sorted));
	index_byte_counts = (uint32_t *)calloc((size_t)part_count, sizeof(*index_byte_counts));
	encoded_indices = (uint8_t **)calloc((size_t)part_count, sizeof(*encoded_indices));
	if (!sorted || !index_byte_counts || !encoded_indices)
		goto fail;

	for (i = 0; i < part_count; i++)
	{
		sorted[i].input = &parts[i];
		sorted[i].orig_index = i;
	}
	qsort(sorted, (size_t)part_count, sizeof(*sorted), omdl_cmp_sort_item);

	for (i = 0; i < part_count; i++)
	{
		struct ocem_model_part_build_input const *p = sorted[i].input;
		uint32_t max_ib;

		if (p->vertex_count > 65535U || (p->vertex_count > 0 && !p->vertices) || (p->index_count > 0 && !p->indices))
			goto fail;
		if (total_verts + (uint64_t)p->vertex_count > 0xFFFFFFFFULL ||
			total_inds + (uint64_t)p->index_count > 0xFFFFFFFFULL)
			goto fail;
		total_verts += p->vertex_count;
		total_inds += p->index_count;

		if (p->index_count > 0)
		{
			uint32_t j;
			for (j = 0; j < p->index_count; j++)
			{
				if ((uint32_t)p->indices[j] >= p->vertex_count)
					goto fail;
			}
			max_ib = p->index_count * 4U + 16U;
			encoded_indices[i] = (uint8_t *)malloc((size_t)max_ib);
			if (!encoded_indices[i])
				goto fail;
			index_byte_counts[i] = ocem_encode_delta_indices(p->indices, p->index_count, encoded_indices[i], max_ib);
			if (index_byte_counts[i] == 0U)
				goto fail;
			total_ind_bytes += index_byte_counts[i];
		}
	}

	part_table_offset = OCEM_OMDL_HDR_BYTES;
	if ((uint64_t)part_count > (0xFFFFFFFFULL - (uint64_t)part_table_offset) / OCEM_OMDL_PART_BYTES)
		goto fail;
	vertex_data_offset = part_table_offset + part_count * OCEM_OMDL_PART_BYTES;
	if (total_verts > (0xFFFFFFFFULL - (uint64_t)vertex_data_offset) / OCEM_OMDL_VERTEX_BYTES)
		goto fail;
	index_data_offset = vertex_data_offset + (uint32_t)total_verts * OCEM_OMDL_VERTEX_BYTES;
	total_bytes = (uint64_t)index_data_offset + total_ind_bytes;
	if (total_bytes > 0xFFFFFFFFULL)
		goto fail;

	buf = (uint8_t *)malloc((size_t)total_bytes);
	if (!buf)
		goto fail;
	memset(buf, 0, (size_t)total_bytes);

	ocem_w32(buf + 0x00, OCEM_OMDL_MAGIC);
	ocem_w16(buf + 0x04, OCEM_OMDL_VERSION);
	ocem_w16(buf + 0x06, 0U);
	ocem_w32(buf + 0x08, part_count);
	ocem_w32(buf + 0x0C, (uint32_t)total_verts);
	ocem_w32(buf + 0x10, (uint32_t)total_inds);
	ocem_w32(buf + 0x14, part_table_offset);
	ocem_w32(buf + 0x18, vertex_data_offset);
	ocem_w32(buf + 0x1C, index_data_offset);

	for (i = 0; i < part_count; i++)
	{
		struct ocem_model_part_build_input const *p = sorted[i].input;
		uint8_t *pd = buf + part_table_offset + (size_t)i * OCEM_OMDL_PART_BYTES;
		float pos_min[3] = { 0.0f, 0.0f, 0.0f };
		float pos_max[3] = { 0.0f, 0.0f, 0.0f };
		float pos_scale[3] = { 0.0f, 0.0f, 0.0f };
		float uv_min[2] = { 0.0f, 0.0f };
		float uv_max[2] = { 0.0f, 0.0f };
		float uv_scale[2] = { 0.0f, 0.0f };
		uint32_t v;

		if (p->vertex_count > 0)
		{
			int c;
			for (c = 0; c < 3; c++)
				pos_min[c] = pos_max[c] = p->vertices[0].position[c];
			for (c = 0; c < 2; c++)
				uv_min[c] = uv_max[c] = p->vertices[0].texcoord[c];
			for (v = 1; v < p->vertex_count; v++)
			{
				for (c = 0; c < 3; c++)
				{
					float val = p->vertices[v].position[c];
					if (val < pos_min[c]) pos_min[c] = val;
					if (val > pos_max[c]) pos_max[c] = val;
				}
				for (c = 0; c < 2; c++)
				{
					float val = p->vertices[v].texcoord[c];
					if (val < uv_min[c]) uv_min[c] = val;
					if (val > uv_max[c]) uv_max[c] = val;
				}
			}
			for (c = 0; c < 3; c++)
				pos_scale[c] = (pos_max[c] > pos_min[c]) ? (pos_max[c] - pos_min[c]) : 1.0f;
			for (c = 0; c < 2; c++)
				uv_scale[c] = (uv_max[c] > uv_min[c]) ? (uv_max[c] - uv_min[c]) : 1.0f;
		}

		ocem_w32(pd + 0x00, p->tag_index);
		ocem_w16(pd + 0x04, p->geometry_index);
		ocem_w16(pd + 0x06, p->part_index);
		ocem_w32(pd + 0x08, p->vertex_count);
		ocem_w32(pd + 0x0C, p->index_count);
		ocem_w32(pd + 0x10, cur_v_off);
		ocem_w32(pd + 0x14, cur_i_off);
		ocem_w32(pd + 0x18, index_byte_counts[i]);
		ocem_wf32(pd + 0x1C, pos_min[0]);
		ocem_wf32(pd + 0x20, pos_min[1]);
		ocem_wf32(pd + 0x24, pos_min[2]);
		ocem_wf32(pd + 0x28, pos_scale[0]);
		ocem_wf32(pd + 0x2C, pos_scale[1]);
		ocem_wf32(pd + 0x30, pos_scale[2]);
		ocem_wf32(pd + 0x34, uv_min[0]);
		ocem_wf32(pd + 0x38, uv_min[1]);
		ocem_wf32(pd + 0x3C, uv_scale[0]);
		ocem_wf32(pd + 0x40, uv_scale[1]);
		ocem_w32(pd + 0x44, p->flags);

		for (v = 0; v < p->vertex_count; v++)
		{
			struct ocem_model_vertex_input const *src = &p->vertices[v];
			uint8_t *vd = buf + vertex_data_offset + cur_v_off + (size_t)v * OCEM_OMDL_VERTEX_BYTES;
			float nrm[3], tan[3], cross_nt[3];
			int16_t nox = 0, noy = 0, tox = 0, toy = 0;
			int c;
			double dot_b;
			uint8_t sign_bit;
			float w0 = src->node0_weight;
			uint16_t wq;

			for (c = 0; c < 3; c++)
			{
				double t = pos_scale[c] > 0.0f ? ((double)(src->position[c] - pos_min[c]) / (double)pos_scale[c]) : 0.0;
				long q;
				if (t < 0.0) t = 0.0;
				if (t > 1.0) t = 1.0;
				q = (long)(t * 65535.0 + 0.5);
				if (q < 0) q = 0;
				if (q > 65535) q = 65535;
				ocem_w16(vd + (size_t)c * 2U, (uint16_t)q);
			}
			omdl_normalize3(src->normal, nrm);
			omdl_normalize3(src->tangent, tan);
			ocem_oct_encode(nrm[0], nrm[1], nrm[2], &nox, &noy);
			ocem_oct_encode(tan[0], tan[1], tan[2], &tox, &toy);
			ocem_w16(vd + 0x06, (uint16_t)nox);
			ocem_w16(vd + 0x08, (uint16_t)noy);
			ocem_w16(vd + 0x0A, (uint16_t)tox);
			ocem_w16(vd + 0x0C, (uint16_t)toy);

			for (c = 0; c < 2; c++)
			{
				double t = uv_scale[c] > 0.0f ? ((double)(src->texcoord[c] - uv_min[c]) / (double)uv_scale[c]) : 0.0;
				long q;
				if (t < 0.0) t = 0.0;
				if (t > 1.0) t = 1.0;
				q = (long)(t * 65535.0 + 0.5);
				if (q < 0) q = 0;
				if (q > 65535) q = 65535;
				ocem_w16(vd + 0x0E + (size_t)c * 2U, (uint16_t)q);
			}

			vd[0x12] = src->node0;
			vd[0x13] = src->node1;
			if (w0 < 0.0f) w0 = 0.0f;
			if (w0 > 1.0f) w0 = 1.0f;
			wq = (uint16_t)(w0 * 32767.0f + 0.5f);
			if (wq > 32767U) wq = 32767U;
			ocem_w16(vd + 0x14, wq);

			omdl_cross3(nrm, tan, cross_nt);
			dot_b = (double)src->binormal[0] * (double)cross_nt[0] +
				(double)src->binormal[1] * (double)cross_nt[1] +
				(double)src->binormal[2] * (double)cross_nt[2];
			sign_bit = dot_b < 0.0 ? 1U : 0U;
			vd[0x16] = sign_bit;
			vd[0x17] = 0U;
		}
		if (index_byte_counts[i] > 0U && encoded_indices[i])
		{
			memcpy(buf + index_data_offset + cur_i_off, encoded_indices[i], index_byte_counts[i]);
		}
		cur_v_off += p->vertex_count * OCEM_OMDL_VERTEX_BYTES;
		cur_i_off += index_byte_counts[i];
	}

	for (i = 0; i < part_count; i++)
		free(encoded_indices[i]);
	free(encoded_indices);
	free(index_byte_counts);
	free(sorted);
	*out_buf = buf;
	*out_bytes = (uint32_t)total_bytes;
	return 1;

fail:
	if (encoded_indices)
	{
		for (i = 0; i < part_count; i++)
			free(encoded_indices[i]);
		free(encoded_indices);
	}
	free(index_byte_counts);
	free(sorted);
	return 0;
}

int ocem_model_unpack(
	uint8_t const *buf,
	uint32_t bytes,
	struct ocem_model_table *out)
{
	uint32_t magic;
	uint16_t version;
	uint32_t part_table_off;
	uint32_t vertex_data_off;
	uint32_t index_data_off;
	uint64_t vertex_section_bytes;
	uint64_t index_section_bytes;
	uint32_t i;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!buf || bytes < OCEM_OMDL_HDR_BYTES)
		return 0;

	magic = ocem_le32(buf + 0x00);
	version = ocem_le16(buf + 0x04);
	if (magic != OCEM_OMDL_MAGIC || version != OCEM_OMDL_VERSION)
		return 0;

	out->flags = ocem_le16(buf + 0x06);
	out->part_count = ocem_le32(buf + 0x08);
	out->total_vertices = ocem_le32(buf + 0x0C);
	out->total_indices = ocem_le32(buf + 0x10);
	part_table_off = ocem_le32(buf + 0x14);
	vertex_data_off = ocem_le32(buf + 0x18);
	index_data_off = ocem_le32(buf + 0x1C);

	if (part_table_off < OCEM_OMDL_HDR_BYTES ||
		part_table_off > bytes ||
		(uint64_t)out->part_count > ((uint64_t)bytes - (uint64_t)part_table_off) / OCEM_OMDL_PART_BYTES ||
		vertex_data_off < part_table_off + out->part_count * OCEM_OMDL_PART_BYTES ||
		vertex_data_off > bytes ||
		index_data_off < vertex_data_off ||
		index_data_off > bytes)
	{
		return 0;
	}

	vertex_section_bytes = (uint64_t)index_data_off - (uint64_t)vertex_data_off;
	index_section_bytes = (uint64_t)bytes - (uint64_t)index_data_off;
	out->vertex_data_bytes = (uint32_t)vertex_section_bytes;
	out->index_data_bytes = (uint32_t)index_section_bytes;

	if (out->part_count > 0)
	{
		out->parts = (struct ocem_model_part_desc *)calloc((size_t)out->part_count, sizeof(*out->parts));
		if (!out->parts)
		{
			ocem_model_free(out);
			return 0;
		}
		for (i = 0; i < out->part_count; i++)
		{
			uint8_t const *pd = buf + part_table_off + (size_t)i * OCEM_OMDL_PART_BYTES;
			struct ocem_model_part_desc *dst = &out->parts[i];
			uint64_t v_bytes;

			dst->tag_index = ocem_le32(pd + 0x00);
			dst->geometry_index = ocem_le16(pd + 0x04);
			dst->part_index = ocem_le16(pd + 0x06);
			dst->vertex_count = ocem_le32(pd + 0x08);
			dst->index_count = ocem_le32(pd + 0x0C);
			dst->vertex_offset = ocem_le32(pd + 0x10);
			dst->index_offset = ocem_le32(pd + 0x14);
			dst->index_bytes = ocem_le32(pd + 0x18);
			dst->pos_min[0] = ocem_lef32(pd + 0x1C);
			dst->pos_min[1] = ocem_lef32(pd + 0x20);
			dst->pos_min[2] = ocem_lef32(pd + 0x24);
			dst->pos_scale[0] = ocem_lef32(pd + 0x28);
			dst->pos_scale[1] = ocem_lef32(pd + 0x2C);
			dst->pos_scale[2] = ocem_lef32(pd + 0x30);
			dst->uv_min[0] = ocem_lef32(pd + 0x34);
			dst->uv_min[1] = ocem_lef32(pd + 0x38);
			dst->uv_scale[0] = ocem_lef32(pd + 0x3C);
			dst->uv_scale[1] = ocem_lef32(pd + 0x40);
			dst->flags = ocem_le32(pd + 0x44);

			if (dst->vertex_count > 65535U)
			{
				ocem_model_free(out);
				return 0;
			}
			v_bytes = (uint64_t)dst->vertex_count * OCEM_OMDL_VERTEX_BYTES;
			if ((uint64_t)dst->vertex_offset > vertex_section_bytes ||
				v_bytes > vertex_section_bytes - (uint64_t)dst->vertex_offset ||
				(uint64_t)dst->index_offset > index_section_bytes ||
				(uint64_t)dst->index_bytes > index_section_bytes - (uint64_t)dst->index_offset)
			{
				ocem_model_free(out);
				return 0;
			}
		}
	}

	if (out->vertex_data_bytes > 0)
	{
		out->vertex_data = (uint8_t *)malloc((size_t)out->vertex_data_bytes);
		if (!out->vertex_data)
		{
			ocem_model_free(out);
			return 0;
		}
		memcpy(out->vertex_data, buf + vertex_data_off, (size_t)out->vertex_data_bytes);
	}
	if (out->index_data_bytes > 0)
	{
		out->index_data = (uint8_t *)malloc((size_t)out->index_data_bytes);
		if (!out->index_data)
		{
			ocem_model_free(out);
			return 0;
		}
		memcpy(out->index_data, buf + index_data_off, (size_t)out->index_data_bytes);
	}

	return 1;
}

void ocem_model_free(struct ocem_model_table *table)
{
	if (!table)
		return;
	free(table->parts);
	free(table->vertex_data);
	free(table->index_data);
	memset(table, 0, sizeof(*table));
}

struct ocem_model_part_desc const *ocem_model_find_part(
	struct ocem_model_table const *table,
	uint32_t tag_index,
	uint16_t geometry_index,
	uint16_t part_index)
{
	uint32_t lo;
	uint32_t hi;
	uint32_t i;

	if (!table || !table->parts || table->part_count == 0)
		return NULL;

	/* Binary search if sorted; linear fallback guarantees exact find even on unsorted inputs */
	lo = 0;
	hi = table->part_count;
	while (lo < hi)
	{
		uint32_t mid = lo + ((hi - lo) >> 1);
		int cmp = omdl_cmp_desc(&table->parts[mid], tag_index, geometry_index, part_index);
		if (cmp < 0)
			lo = mid + 1U;
		else if (cmp > 0)
			hi = mid;
		else
			return &table->parts[mid];
	}

	for (i = 0; i < table->part_count; i++)
	{
		if (omdl_cmp_desc(&table->parts[i], tag_index, geometry_index, part_index) == 0)
			return &table->parts[i];
	}
	return NULL;
}

int ocem_model_decode_part_vertices(
	struct ocem_model_table const *table,
	struct ocem_model_part_desc const *part,
	struct ocem_decoded_model_vertex *out_vertices)
{
	uint32_t v;
	uint64_t v_bytes;

	if (!table || !part || (part->vertex_count > 0 && !out_vertices))
		return 0;
	if (part->vertex_count == 0)
		return 1;
	v_bytes = (uint64_t)part->vertex_count * OCEM_OMDL_VERTEX_BYTES;
	if (!table->vertex_data ||
		(uint64_t)part->vertex_offset > (uint64_t)table->vertex_data_bytes ||
		v_bytes > (uint64_t)table->vertex_data_bytes - (uint64_t)part->vertex_offset)
	{
		return 0;
	}

	for (v = 0; v < part->vertex_count; v++)
	{
		uint8_t const *vd = table->vertex_data + part->vertex_offset + (size_t)v * OCEM_OMDL_VERTEX_BYTES;
		struct ocem_decoded_model_vertex *dst = &out_vertices[v];
		int16_t nox = ocem_les16(vd + 0x06);
		int16_t noy = ocem_les16(vd + 0x08);
		int16_t tox = ocem_les16(vd + 0x0A);
		int16_t toy = ocem_les16(vd + 0x0C);
		float cross_nt[3];
		float raw_binorm[3];
		float sign = (vd[0x16] & 1U) ? -1.0f : 1.0f;
		uint16_t wq = ocem_le16(vd + 0x14);
		float w0;
		int c;

		for (c = 0; c < 3; c++)
		{
			uint16_t q = ocem_le16(vd + (size_t)c * 2U);
			dst->position[c] = part->pos_min[c] + ((float)q / 65535.0f) * part->pos_scale[c];
		}
		ocem_oct_decode(nox, noy, &dst->normal[0], &dst->normal[1], &dst->normal[2]);
		ocem_oct_decode(tox, toy, &dst->tangent[0], &dst->tangent[1], &dst->tangent[2]);
		omdl_normalize3(dst->normal, dst->normal);
		omdl_normalize3(dst->tangent, dst->tangent);
		omdl_cross3(dst->normal, dst->tangent, cross_nt);
		raw_binorm[0] = cross_nt[0] * sign;
		raw_binorm[1] = cross_nt[1] * sign;
		raw_binorm[2] = cross_nt[2] * sign;
		omdl_normalize3(raw_binorm, dst->binormal);

		for (c = 0; c < 2; c++)
		{
			uint16_t q = ocem_le16(vd + 0x0E + (size_t)c * 2U);
			dst->texcoord[c] = part->uv_min[c] + ((float)q / 65535.0f) * part->uv_scale[c];
		}

		dst->nodes[0] = vd[0x12];
		dst->nodes[1] = vd[0x13];
		if (wq > 32767U) wq = 32767U;
		w0 = (float)wq / 32767.0f;
		dst->node_weights[0] = w0;
		dst->node_weights[1] = 1.0f - w0;
	}

	return 1;
}

int ocem_model_decode_part_indices(
	struct ocem_model_table const *table,
	struct ocem_model_part_desc const *part,
	uint16_t *out_indices)
{
	if (!table || !part || (part->index_count > 0 && !out_indices))
		return 0;
	if (part->index_count == 0)
		return 1;
	if (!table->index_data ||
		(uint64_t)part->index_offset > (uint64_t)table->index_data_bytes ||
		(uint64_t)part->index_bytes > (uint64_t)table->index_data_bytes - (uint64_t)part->index_offset)
	{
		return 0;
	}
	return ocem_decode_delta_indices(
		table->index_data + part->index_offset,
		part->index_bytes,
		part->index_count,
		part->vertex_count,
		out_indices);
}
