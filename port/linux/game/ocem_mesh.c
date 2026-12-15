/*
OCEM_MESH.C

Pure C89 quantized GPU mesh & delta-varint index codec for OCEM v1/v2 BSP geometry.
Supports up to OCEM_MAX_BSP_TRIANGLES (512k Universal / 4M+ PC UNLIMITED).
*/

#include "../include/ocem_profile.h"
#include "ocem_mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef calloc
#undef realloc
#undef free

/* ---------- 11:11:10 Halo environment vector packing */

uint32_t ocem_pack_vec_11_11_10(float x, float y, float z)
{
	int32_t ix;
	int32_t iy;
	int32_t iz;
	float len_sq;

	len_sq = x * x + y * y + z * z;
	if (len_sq > 0.0f)
	{
		float inv = 1.0f / (float)sqrt((double)len_sq);
		x *= inv;
		y *= inv;
		z *= inv;
	}
	if (x > 1.0f) x = 1.0f; else if (x < -1.0f) x = -1.0f;
	if (y > 1.0f) y = 1.0f; else if (y < -1.0f) y = -1.0f;
	if (z > 1.0f) z = 1.0f; else if (z < -1.0f) z = -1.0f;

	ix = (int32_t)(x * 1023.0f);
	iy = (int32_t)(y * 1023.0f);
	iz = (int32_t)(z * 511.0f);
	return ((uint32_t)(ix & 0x7FF)) |
		(((uint32_t)(iy & 0x7FF)) << 11) |
		(((uint32_t)(iz & 0x3FF)) << 22);
}

void ocem_unpack_vec_11_11_10(uint32_t packed, float *out_x, float *out_y, float *out_z)
{
	int32_t ix;
	int32_t iy;
	int32_t iz;

	ix = (int32_t)(packed & 0x7FFU);
	if (ix & 0x400) ix |= ~0x7FF;
	iy = (int32_t)((packed >> 11) & 0x7FFU);
	if (iy & 0x400) iy |= ~0x7FF;
	iz = (int32_t)((packed >> 22) & 0x3FFU);
	if (iz & 0x200) iz |= ~0x3FF;

	*out_x = (float)ix / 1023.0f;
	*out_y = (float)iy / 1023.0f;
	*out_z = (float)iz / 511.0f;
}

/* ---------- octahedral unit normal encoding */

static float ocem_absf(float v)
{
	return v < 0.0f ? -v : v;
}

void ocem_oct_encode(float x, float y, float z, int16_t *out_ox, int16_t *out_oy)
{
	float l1;
	float nx;
	float ny;
	float rx;
	float ry;
	int32_t qx;
	int32_t qy;

	l1 = ocem_absf(x) + ocem_absf(y) + ocem_absf(z);
	if (l1 <= 1e-8f)
	{
		*out_ox = 0;
		*out_oy = 0;
		return;
	}
	nx = x / l1;
	ny = y / l1;
	if (z < 0.0f)
	{
		rx = (1.0f - ocem_absf(ny)) * (nx >= 0.0f ? 1.0f : -1.0f);
		ry = (1.0f - ocem_absf(nx)) * (ny >= 0.0f ? 1.0f : -1.0f);
	}
	else
	{
		rx = nx;
		ry = ny;
	}
	qx = (int32_t)(rx * 32767.0f + (rx >= 0.0f ? 0.5f : -0.5f));
	qy = (int32_t)(ry * 32767.0f + (ry >= 0.0f ? 0.5f : -0.5f));
	if (qx > 32767) qx = 32767; else if (qx < -32767) qx = -32767;
	if (qy > 32767) qy = 32767; else if (qy < -32767) qy = -32767;
	*out_ox = (int16_t)qx;
	*out_oy = (int16_t)qy;
}

void ocem_oct_decode(int16_t ox, int16_t oy, float *out_x, float *out_y, float *out_z)
{
	float x;
	float y;
	float z;
	float t;
	float len;

	x = (float)ox / 32767.0f;
	y = (float)oy / 32767.0f;
	z = 1.0f - ocem_absf(x) - ocem_absf(y);
	t = z < 0.0f ? -z : 0.0f;
	x += x >= 0.0f ? -t : t;
	y += y >= 0.0f ? -t : t;
	len = (float)sqrt((double)(x * x + y * y + z * z));
	if (len > 1e-8f)
	{
		float inv = 1.0f / len;
		x *= inv;
		y *= inv;
		z *= inv;
	}
	else
	{
		x = 0.0f;
		y = 0.0f;
		z = 1.0f;
	}
	*out_x = x;
	*out_y = y;
	*out_z = z;
}

/* ---------- delta + ULEB128 varint uint16 index stream */

static uint32_t write_varint(uint32_t val, uint8_t *dst, uint32_t cap, uint32_t pos)
{
	while (val >= 0x80U)
	{
		if (pos >= cap)
			return 0xFFFFFFFFUL;
		dst[pos++] = (uint8_t)((val & 0x7FU) | 0x80U);
		val >>= 7;
	}
	if (pos >= cap)
		return 0xFFFFFFFFUL;
	dst[pos++] = (uint8_t)val;
	return pos;
}

static int read_varint(uint8_t const *src, uint32_t len, uint32_t *pos, uint32_t *out_val)
{
	uint32_t shift = 0;
	uint32_t v = 0;
	uint32_t p = *pos;

	while (p < len && shift < 28)
	{
		uint8_t b = src[p++];
		v |= (uint32_t)(b & 0x7FU) << shift;
		if ((b & 0x80U) == 0)
		{
			*pos = p;
			*out_val = v;
			return 1;
		}
		shift += 7;
	}
	return 0;
}

uint32_t ocem_encode_delta_indices(
	uint16_t const *indices,
	uint32_t index_count,
	uint8_t *out_buf,
	uint32_t out_cap)
{
	uint32_t i;
	uint32_t next = 0;
	uint32_t pos = 0;

	if (!out_buf && index_count > 0)
		return 0xFFFFFFFFUL;
	/* Canonical high-water-mark codec:
	   - If idx == next: emit 0, next++
	   - If idx < next: emit (next - idx) * 2 - 1 (always odd >= 1)
	   - If idx > next: emit (idx - next) * 2 (always even >= 2), next = idx + 1 */
	next = 0;
	pos = 0;
	for (i = 0; i < index_count; i++)
	{
		uint32_t v = (uint32_t)indices[i];
		uint32_t code;

		if (v == next)
		{
			code = 0;
			next++;
		}
		else if (v < next)
		{
			code = (next - v) * 2U - 1U;
		}
		else
		{
			code = (v - next) * 2U;
			next = v + 1U;
		}
		pos = write_varint(code, out_buf, out_cap, pos);
		if (pos == 0xFFFFFFFFUL)
			return 0xFFFFFFFFUL;
	}
	return pos;
}

int ocem_decode_delta_indices(
	uint8_t const *src,
	uint32_t src_bytes,
	uint32_t expected_count,
	uint32_t vertex_count,
	uint16_t *out_indices)
{
	uint32_t i;
	uint32_t next = 0;
	uint32_t pos = 0;

	if (expected_count == 0)
		return 1;
	if (!src || !out_indices)
		return 0;

	for (i = 0; i < expected_count; i++)
	{
		uint32_t code = 0;
		uint32_t v;

		if (!read_varint(src, src_bytes, &pos, &code))
			return 0;
		if (code == 0)
		{
			v = next++;
		}
		else if (code & 1U)
		{
			uint32_t d = (code + 1U) >> 1;
			if (d > next)
				return 0;
			v = next - d;
		}
		else
		{
			uint32_t d = code >> 1;
			v = next + d;
			next = v + 1U;
		}
		if (v >= vertex_count || v > 65535U)
			return 0;
		out_indices[i] = (uint16_t)v;
	}
	return 1;
}

/* ---------- cross-product helper */

static void compute_orthogonal_binormal(
	float nx, float ny, float nz,
	float tx, float ty, float tz,
	float *out_bx, float *out_by, float *out_bz)
{
	float bx = ny * tz - nz * ty;
	float by = nz * tx - nx * tz;
	float bz = nx * ty - ny * tx;
	float len = (float)sqrt((double)(bx * bx + by * by + bz * bz));
	if (len > 1e-6f)
	{
		float inv = 1.0f / len;
		*out_bx = bx * inv;
		*out_by = by * inv;
		*out_bz = bz * inv;
	}
	else
	{
		*out_bx = 0.0f;
		*out_by = 1.0f;
		*out_bz = 0.0f;
	}
}

/* ---------- chunk pack / unpack */

int ocem_mesh_unpack_bsp(
	uint8_t const *raw_payload,
	uint32_t raw_bytes,
	struct ocem_bsp_mesh *out_mesh)
{
	uint32_t magic;
	uint32_t version;
	uint32_t chunk_count;
	uint32_t flags;
	uint64_t desc_end;
	uint32_t c;
	uint32_t total_tris_lod0 = 0;
	uint32_t total_verts = 0;
	struct ocem_mesh_chunk_cpu *chunks;

	if (!out_mesh)
		return 0;
	memset(out_mesh, 0, sizeof(*out_mesh));
	if (!raw_payload || raw_bytes < OCEM_MESH_HEADER_BYTES)
		return 0;

	magic = ocem_le32(raw_payload + 0);
	version = ocem_le32(raw_payload + 4);
	chunk_count = ocem_le32(raw_payload + 8);
	flags = ocem_le32(raw_payload + 12);
	(void)flags;

	if (magic != OCEM_MESH_CHUNK_MAGIC || version != 1U)
		return 0;
	if (chunk_count == 0 || chunk_count > OCEM_MAX_MESH_CHUNKS)
		return 0;

	desc_end = (uint64_t)OCEM_MESH_HEADER_BYTES + (uint64_t)chunk_count * (uint64_t)OCEM_MESH_DESC_BYTES;
	if (desc_end > (uint64_t)raw_bytes)
		return 0;

	chunks = (struct ocem_mesh_chunk_cpu *)calloc((size_t)chunk_count, sizeof(*chunks));
	if (!chunks)
		return 0;

	for (c = 0; c < chunk_count; c++)
	{
		uint8_t const *d = raw_payload + OCEM_MESH_HEADER_BYTES + (size_t)c * OCEM_MESH_DESC_BYTES;
		struct ocem_mesh_chunk_cpu *ch = &chunks[c];
		uint32_t vcount;
		uint32_t v_stride;
		int hi_res_lm;
		uint32_t v_off;
		uint32_t v_bytes;
		uint32_t i_off;
		uint32_t i_bytes;
		uint32_t total_idx;
		uint32_t v;
		int l;
		float sx;
		float sy;
		float sz;
		float su;
		float sv;

		ch->min_xyz[0] = ocem_lef32(d + 0);
		ch->min_xyz[1] = ocem_lef32(d + 4);
		ch->min_xyz[2] = ocem_lef32(d + 8);
		ch->max_xyz[0] = ocem_lef32(d + 12);
		ch->max_xyz[1] = ocem_lef32(d + 16);
		ch->max_xyz[2] = ocem_lef32(d + 20);
		ch->uv_min[0] = ocem_lef32(d + 24);
		ch->uv_min[1] = ocem_lef32(d + 28);
		ch->uv_max[0] = ocem_lef32(d + 32);
		ch->uv_max[1] = ocem_lef32(d + 36);
		ch->lightmap_index = ocem_les16(d + 40);
		ch->material_index = ocem_les16(d + 42);
		vcount = ocem_le32(d + 44);
		ch->lod_index_count[0] = ocem_le32(d + 48);
		ch->lod_index_count[1] = ocem_le32(d + 52);
		ch->lod_index_count[2] = ocem_le32(d + 56);
		v_off = ocem_le32(d + 60);
		v_bytes = ocem_le32(d + 64);
		i_off = ocem_le32(d + 68);
		i_bytes = ocem_le32(d + 72);

		if (vcount == 0 || vcount > 65535U)
			goto fail;
		hi_res_lm = ((flags & OCEM_FLAG_HI_RES_LM_UV) != 0U) &&
			((uint64_t)vcount * 24ULL == (uint64_t)v_bytes);
		v_stride = hi_res_lm ? 24U : OCEM_PACKED_VERTEX_BYTES;
		if ((uint64_t)vcount * (uint64_t)v_stride != (uint64_t)v_bytes)
			goto fail;
		if ((uint64_t)v_off + (uint64_t)v_bytes > (uint64_t)raw_bytes)
			goto fail;
		if ((uint64_t)i_off + (uint64_t)i_bytes > (uint64_t)raw_bytes)
			goto fail;

		total_idx = 0;
		for (l = 0; l < 3; l++)
		{
			ch->lod_first_index[l] = total_idx;
			if ((ch->lod_index_count[l] % 3U) != 0)
				goto fail;
			if (total_idx > 0x00FFFFFFU - ch->lod_index_count[l])
				goto fail;
			total_idx += ch->lod_index_count[l];
		}
		if (ch->lod_index_count[0] == 0)
			goto fail;

		total_tris_lod0 += ch->lod_index_count[0] / 3U;
		if (total_tris_lod0 > OCEM_MAX_BSP_TRIANGLES)
			goto fail;
		total_verts += vcount;

		ch->vertex_count = vcount;
		ch->total_index_count = total_idx;
		ch->vertices = (struct ocem_env_vertex_compressed *)calloc((size_t)vcount, sizeof(*ch->vertices));
		ch->lm_vertices = (struct ocem_lm_vertex_compressed *)calloc((size_t)vcount, sizeof(*ch->lm_vertices));
		ch->indices = (uint16_t *)calloc((size_t)total_idx, sizeof(uint16_t));
		if (!ch->vertices || !ch->lm_vertices || !ch->indices)
			goto fail;

		sx = (ch->max_xyz[0] - ch->min_xyz[0]) / 65535.0f;
		sy = (ch->max_xyz[1] - ch->min_xyz[1]) / 65535.0f;
		sz = (ch->max_xyz[2] - ch->min_xyz[2]) / 65535.0f;
		su = (ch->uv_max[0] - ch->uv_min[0]) / 65535.0f;
		sv = (ch->uv_max[1] - ch->uv_min[1]) / 65535.0f;

		for (v = 0; v < vcount; v++)
		{
			uint8_t const *pv = raw_payload + v_off + (size_t)v * v_stride;
			uint16_t qx = ocem_le16(pv + 0);
			uint16_t qy = ocem_le16(pv + 2);
			uint16_t qz = ocem_le16(pv + 4);
			int16_t onx = ocem_les16(pv + 6);
			int16_t ony = ocem_les16(pv + 8);
			int16_t otx = ocem_les16(pv + 10);
			int16_t oty = ocem_les16(pv + 12);
			uint16_t qu = ocem_le16(pv + 14);
			uint16_t qv = ocem_le16(pv + 16);
			float nx, ny, nz;
			float tx, ty, tz;
			float bx, by, bz;

			ch->vertices[v].px = ch->min_xyz[0] + (float)qx * sx;
			ch->vertices[v].py = ch->min_xyz[1] + (float)qy * sy;
			ch->vertices[v].pz = ch->min_xyz[2] + (float)qz * sz;
			ocem_oct_decode(onx, ony, &nx, &ny, &nz);
			ocem_oct_decode(otx, oty, &tx, &ty, &tz);
			compute_orthogonal_binormal(nx, ny, nz, tx, ty, tz, &bx, &by, &bz);
			ch->vertices[v].normal_11_11_10 = ocem_pack_vec_11_11_10(nx, ny, nz);
			ch->vertices[v].binormal_11_11_10 = ocem_pack_vec_11_11_10(bx, by, bz);
			ch->vertices[v].tangent_11_11_10 = ocem_pack_vec_11_11_10(tx, ty, tz);
			ch->vertices[v].u = ch->uv_min[0] + (float)qu * su;
			ch->vertices[v].v = ch->uv_min[1] + (float)qv * sv;

			ch->lm_vertices[v].incident_11_11_10 = ch->vertices[v].normal_11_11_10;
			if (hi_res_lm)
			{
				ch->lm_vertices[v].u = ocem_les16(pv + 18);
				ch->lm_vertices[v].v = ocem_les16(pv + 20);
			}
			else
			{
				uint8_t lmu = pv[18];
				uint8_t lmv = pv[19];
				ch->lm_vertices[v].u = (int16_t)((((int32_t)lmu) * 32767) / 255);
				ch->lm_vertices[v].v = (int16_t)((((int32_t)lmv) * 32767) / 255);
			}
		}

		if (!ocem_decode_delta_indices(raw_payload + i_off, i_bytes, total_idx, vcount, ch->indices))
			goto fail;
	}

	out_mesh->chunk_count = chunk_count;
	out_mesh->total_triangles_lod0 = total_tris_lod0;
	out_mesh->total_vertices = total_verts;
	out_mesh->chunks = chunks;
	return 1;

fail:
	for (c = 0; c < chunk_count; c++)
	{
		free(chunks[c].vertices);
		free(chunks[c].lm_vertices);
		free(chunks[c].indices);
	}
	free(chunks);
	return 0;
}

int ocem_mesh_pack_bsp(
	struct ocem_mesh_chunk_cpu const *chunks,
	uint32_t chunk_count,
	uint8_t **out_buf,
	uint32_t *out_bytes)
{
	uint32_t header_bytes;
	uint32_t est_bytes = 0;
	uint8_t *buf;
	uint32_t data_pos;
	uint32_t c;

	if (!out_buf || !out_bytes || !chunks || chunk_count == 0 || chunk_count > OCEM_MAX_MESH_CHUNKS)
		return 0;
	*out_buf = NULL;
	*out_bytes = 0;

	header_bytes = OCEM_MESH_HEADER_BYTES + chunk_count * OCEM_MESH_DESC_BYTES;
	est_bytes = header_bytes;
	for (c = 0; c < chunk_count; c++)
	{
		uint32_t vb = chunks[c].vertex_count * OCEM_PACKED_VERTEX_BYTES;
		uint32_t ib = chunks[c].total_index_count * 3U + 16U;
		if (chunks[c].vertex_count == 0 || chunks[c].vertex_count > 65535U)
			return 0;
		est_bytes += vb + ib;
	}
	buf = (uint8_t *)calloc(1, (size_t)est_bytes);
	if (!buf)
		return 0;

	ocem_w32(buf + 0, OCEM_MESH_CHUNK_MAGIC);
	ocem_w32(buf + 4, 1U);
	ocem_w32(buf + 8, chunk_count);
	ocem_w32(buf + 12, 0U);
	ocem_w32(buf + 16, 0U);
	ocem_w32(buf + 20, 0U);

	data_pos = header_bytes;
	for (c = 0; c < chunk_count; c++)
	{
		struct ocem_mesh_chunk_cpu const *ch = &chunks[c];
		uint8_t *d = buf + OCEM_MESH_HEADER_BYTES + (size_t)c * OCEM_MESH_DESC_BYTES;
		uint32_t v;
		uint32_t v_off;
		uint32_t v_bytes;
		uint32_t i_off;
		uint32_t i_bytes;
		float dx = ch->max_xyz[0] - ch->min_xyz[0];
		float dy = ch->max_xyz[1] - ch->min_xyz[1];
		float dz = ch->max_xyz[2] - ch->min_xyz[2];
		float du = ch->uv_max[0] - ch->uv_min[0];
		float dv = ch->uv_max[1] - ch->uv_min[1];
		float inv_dx = dx > 1e-8f ? 65535.0f / dx : 0.0f;
		float inv_dy = dy > 1e-8f ? 65535.0f / dy : 0.0f;
		float inv_dz = dz > 1e-8f ? 65535.0f / dz : 0.0f;
		float inv_du = du > 1e-8f ? 65535.0f / du : 0.0f;
		float inv_dv = dv > 1e-8f ? 65535.0f / dv : 0.0f;

		ocem_wf32(d + 0, ch->min_xyz[0]);
		ocem_wf32(d + 4, ch->min_xyz[1]);
		ocem_wf32(d + 8, ch->min_xyz[2]);
		ocem_wf32(d + 12, ch->max_xyz[0]);
		ocem_wf32(d + 16, ch->max_xyz[1]);
		ocem_wf32(d + 20, ch->max_xyz[2]);
		ocem_wf32(d + 24, ch->uv_min[0]);
		ocem_wf32(d + 28, ch->uv_min[1]);
		ocem_wf32(d + 32, ch->uv_max[0]);
		ocem_wf32(d + 36, ch->uv_max[1]);
		ocem_w16(d + 40, (uint16_t)ch->lightmap_index);
		ocem_w16(d + 42, (uint16_t)ch->material_index);
		ocem_w32(d + 44, ch->vertex_count);
		ocem_w32(d + 48, ch->lod_index_count[0]);
		ocem_w32(d + 52, ch->lod_index_count[1]);
		ocem_w32(d + 56, ch->lod_index_count[2]);

		v_off = data_pos;
		v_bytes = ch->vertex_count * OCEM_PACKED_VERTEX_BYTES;
		for (v = 0; v < ch->vertex_count; v++)
		{
			uint8_t *pv = buf + v_off + (size_t)v * OCEM_PACKED_VERTEX_BYTES;
			struct ocem_env_vertex_compressed const *sv = &ch->vertices[v];
			float nx, ny, nz;
			float tx, ty, tz;
			int16_t onx, ony, otx, oty;
			int32_t qx, qy, qz, qu, qv;
			int32_t lmu, lmv;

			qx = (int32_t)((sv->px - ch->min_xyz[0]) * inv_dx + 0.5f);
			qy = (int32_t)((sv->py - ch->min_xyz[1]) * inv_dy + 0.5f);
			qz = (int32_t)((sv->pz - ch->min_xyz[2]) * inv_dz + 0.5f);
			qu = (int32_t)((sv->u - ch->uv_min[0]) * inv_du + 0.5f);
			qv = (int32_t)((sv->v - ch->uv_min[1]) * inv_dv + 0.5f);
			if (qx < 0) qx = 0; else if (qx > 65535) qx = 65535;
			if (qy < 0) qy = 0; else if (qy > 65535) qy = 65535;
			if (qz < 0) qz = 0; else if (qz > 65535) qz = 65535;
			if (qu < 0) qu = 0; else if (qu > 65535) qu = 65535;
			if (qv < 0) qv = 0; else if (qv > 65535) qv = 65535;

			ocem_unpack_vec_11_11_10(sv->normal_11_11_10, &nx, &ny, &nz);
			ocem_unpack_vec_11_11_10(sv->tangent_11_11_10, &tx, &ty, &tz);
			ocem_oct_encode(nx, ny, nz, &onx, &ony);
			ocem_oct_encode(tx, ty, tz, &otx, &oty);

			lmu = ch->lm_vertices ? (((int32_t)ch->lm_vertices[v].u * 255) / 32767) : 0;
			lmv = ch->lm_vertices ? (((int32_t)ch->lm_vertices[v].v * 255) / 32767) : 0;
			if (lmu < 0) lmu = 0; else if (lmu > 255) lmu = 255;
			if (lmv < 0) lmv = 0; else if (lmv > 255) lmv = 255;

			ocem_w16(pv + 0, (uint16_t)qx);
			ocem_w16(pv + 2, (uint16_t)qy);
			ocem_w16(pv + 4, (uint16_t)qz);
			ocem_w16(pv + 6, (uint16_t)onx);
			ocem_w16(pv + 8, (uint16_t)ony);
			ocem_w16(pv + 10, (uint16_t)otx);
			ocem_w16(pv + 12, (uint16_t)oty);
			ocem_w16(pv + 14, (uint16_t)qu);
			ocem_w16(pv + 16, (uint16_t)qv);
			pv[18] = (uint8_t)lmu;
			pv[19] = (uint8_t)lmv;
		}
		data_pos += v_bytes;

		i_off = data_pos;
		i_bytes = ocem_encode_delta_indices(ch->indices, ch->total_index_count, buf + i_off, est_bytes - i_off);
		if (i_bytes == 0xFFFFFFFFUL)
		{
			free(buf);
			return 0;
		}
		data_pos += i_bytes;

		ocem_w32(d + 60, v_off);
		ocem_w32(d + 64, v_bytes);
		ocem_w32(d + 68, i_off);
		ocem_w32(d + 72, i_bytes);
	}

	*out_buf = buf;
	*out_bytes = data_pos;
	return 1;
}

void ocem_bsp_mesh_dispose(struct ocem_bsp_mesh *mesh)
{
	uint32_t c;

	if (!mesh)
		return;
	for (c = 0; c < mesh->chunk_count; c++)
	{
		free(mesh->chunks[c].vertices);
		free(mesh->chunks[c].lm_vertices);
		free(mesh->chunks[c].indices);
	}
	free(mesh->chunks);
	memset(mesh, 0, sizeof(*mesh));
}
