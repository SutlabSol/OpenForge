/*
OCEM_TAG_EXT.C

OCEM v2 sidecar tag extension table ("OEXT") reader/writer.
Strictly C89 / -std=gnu89 compatible.
*/

#include "ocem_tag_ext.h"
#include "ocem_format.h"

#include <stdlib.h>
#include <string.h>

struct oext_sort_item
{
	struct ocem_tag_ext_build_record const *rec;
	uint32_t orig_index;
};

static int oext_cmp_sort_item(void const *a, void const *b)
{
	struct oext_sort_item const *sa = (struct oext_sort_item const *)a;
	struct oext_sort_item const *sb = (struct oext_sort_item const *)b;
	uint32_t ta = sa->rec->tag_index & 0xFFFFU;
	uint32_t tb = sb->rec->tag_index & 0xFFFFU;

	if (ta < tb) return -1;
	if (ta > tb) return 1;
	if (sa->rec->ext_type < sb->rec->ext_type) return -1;
	if (sa->rec->ext_type > sb->rec->ext_type) return 1;
	if (sa->orig_index < sb->orig_index) return -1;
	if (sa->orig_index > sb->orig_index) return 1;
	return 0;
}

static int oext_cmp_view(
	struct ocem_tag_ext_record_view const *view,
	uint32_t tag_index,
	uint16_t ext_type)
{
	uint32_t vt = view->tag_index & 0xFFFFU;
	uint32_t qt = tag_index & 0xFFFFU;

	if (vt < qt) return -1;
	if (vt > qt) return 1;
	if (view->ext_type < ext_type) return -1;
	if (view->ext_type > ext_type) return 1;
	return 0;
}

int ocem_tag_ext_pack(
	struct ocem_tag_ext_build_record const *records,
	uint32_t record_count,
	uint8_t **out_buf,
	uint32_t *out_bytes)
{
	struct oext_sort_item *sorted = NULL;
	uint64_t heap_offset;
	uint64_t total_payload = 0;
	uint64_t total_bytes;
	uint16_t hdr_flags = 0U;
	uint8_t *buf;
	uint32_t cur_off;
	uint32_t i;

	if (!out_buf || !out_bytes)
		return 0;
	*out_buf = NULL;
	*out_bytes = 0;
	if (record_count > 0 && !records)
		return 0;

	if (record_count == 0)
	{
		buf = (uint8_t *)malloc(OCEM_OEXT_HDR_BYTES);
		if (!buf)
			return 0;
		memset(buf, 0, OCEM_OEXT_HDR_BYTES);
		ocem_w32(buf + 0x00, OCEM_OEXT_MAGIC);
		ocem_w16(buf + 0x04, OCEM_OEXT_VERSION);
		ocem_w16(buf + 0x06, 0U);
		ocem_w32(buf + 0x08, 0U);
		ocem_w32(buf + 0x0C, 0U);
		*out_buf = buf;
		*out_bytes = OCEM_OEXT_HDR_BYTES;
		return 1;
	}

	sorted = (struct oext_sort_item *)malloc((size_t)record_count * sizeof(*sorted));
	if (!sorted)
		return 0;

	for (i = 0; i < record_count; i++)
	{
		sorted[i].rec = &records[i];
		sorted[i].orig_index = i;
		if (records[i].payload_size > 0 && !records[i].payload)
		{
			free(sorted);
			return 0;
		}
		if (records[i].compat_class == OCEM_EXT_COMPAT_GAMEPLAY_SIM)
			hdr_flags |= OCEM_OEXT_HDR_FLAG_HAS_SIM;
		total_payload += records[i].payload_size;
	}
	qsort(sorted, (size_t)record_count, sizeof(*sorted), oext_cmp_sort_item);

	heap_offset = (uint64_t)OCEM_OEXT_HDR_BYTES + (uint64_t)record_count * OCEM_OEXT_DIR_BYTES;
	total_bytes = heap_offset + total_payload;
	if (total_bytes > 0xFFFFFFFFULL)
	{
		free(sorted);
		return 0;
	}

	buf = (uint8_t *)malloc((size_t)total_bytes);
	if (!buf)
	{
		free(sorted);
		return 0;
	}
	memset(buf, 0, (size_t)total_bytes);

	ocem_w32(buf + 0x00, OCEM_OEXT_MAGIC);
	ocem_w16(buf + 0x04, OCEM_OEXT_VERSION);
	ocem_w16(buf + 0x06, hdr_flags);
	ocem_w32(buf + 0x08, record_count);
	ocem_w32(buf + 0x0C, 0U);

	cur_off = (uint32_t)heap_offset;
	for (i = 0; i < record_count; i++)
	{
		struct ocem_tag_ext_build_record const *r = sorted[i].rec;
		uint8_t *de = buf + OCEM_OEXT_HDR_BYTES + (size_t)i * OCEM_OEXT_DIR_BYTES;

		ocem_w32(de + 0x00, r->tag_index);
		ocem_w32(de + 0x04, r->group_fourcc);
		ocem_w16(de + 0x08, r->ext_type);
		de[0x0A] = r->compat_class;
		de[0x0B] = r->ext_version;
		ocem_w32(de + 0x0C, cur_off);
		ocem_w32(de + 0x10, r->payload_size);
		ocem_w32(de + 0x14, 0U);
		if (r->payload_size > 0 && r->payload)
		{
			memcpy(buf + cur_off, r->payload, r->payload_size);
			cur_off += r->payload_size;
		}
	}

	free(sorted);
	*out_buf = buf;
	*out_bytes = (uint32_t)total_bytes;
	return 1;
}

int ocem_tag_ext_unpack(
	uint8_t const *buf,
	uint32_t bytes,
	int allow_sim,
	struct ocem_tag_ext_table *out)
{
	uint32_t magic;
	uint16_t version;
	uint16_t flags;
	uint32_t count;
	uint32_t dir_end;
	uint32_t i;

	if (!out)
		return 0;
	memset(out, 0, sizeof(*out));
	if (!buf || bytes < OCEM_OEXT_HDR_BYTES)
		return 0;

	magic = ocem_le32(buf + 0x00);
	version = ocem_le16(buf + 0x04);
	if (magic != OCEM_OEXT_MAGIC || version != OCEM_OEXT_VERSION)
		return 0;

	flags = ocem_le16(buf + 0x06);
	count = ocem_le32(buf + 0x08);
	if ((uint64_t)count > ((uint64_t)bytes - OCEM_OEXT_HDR_BYTES) / OCEM_OEXT_DIR_BYTES)
		return 0;
	dir_end = OCEM_OEXT_HDR_BYTES + count * OCEM_OEXT_DIR_BYTES;

	if (!allow_sim && (flags & OCEM_OEXT_HDR_FLAG_HAS_SIM) != 0U)
		return -2;

	out->flags = flags;
	out->record_count = count;
	if (count > 0)
	{
		out->records = (struct ocem_tag_ext_record_view *)calloc((size_t)count, sizeof(*out->records));
		if (!out->records)
		{
			ocem_tag_ext_free(out);
			return 0;
		}
		for (i = 0; i < count; i++)
		{
			uint8_t const *de = buf + OCEM_OEXT_HDR_BYTES + (size_t)i * OCEM_OEXT_DIR_BYTES;
			struct ocem_tag_ext_record_view *rec = &out->records[i];

			rec->tag_index = ocem_le32(de + 0x00);
			rec->group_fourcc = ocem_le32(de + 0x04);
			rec->ext_type = ocem_le16(de + 0x08);
			rec->compat_class = de[0x0A];
			rec->ext_version = de[0x0B];
			rec->payload_offset = ocem_le32(de + 0x0C);
			rec->payload_size = ocem_le32(de + 0x10);

			if (!allow_sim && rec->compat_class == OCEM_EXT_COMPAT_GAMEPLAY_SIM)
			{
				ocem_tag_ext_free(out);
				return -2;
			}
			if (rec->payload_offset < dir_end ||
				rec->payload_offset > bytes ||
				rec->payload_size > bytes - rec->payload_offset)
			{
				ocem_tag_ext_free(out);
				return 0;
			}
		}
	}

	out->blob = (uint8_t *)malloc((size_t)bytes);
	if (!out->blob)
	{
		ocem_tag_ext_free(out);
		return 0;
	}
	memcpy(out->blob, buf, (size_t)bytes);
	out->blob_bytes = bytes;
	return 1;
}

void ocem_tag_ext_free(struct ocem_tag_ext_table *table)
{
	if (!table)
		return;
	free(table->records);
	free(table->blob);
	memset(table, 0, sizeof(*table));
}

struct ocem_tag_ext_record_view const *ocem_tag_ext_find(
	struct ocem_tag_ext_table const *table,
	uint32_t tag_index,
	uint16_t ext_type)
{
	uint32_t lo;
	uint32_t hi;
	uint32_t i;

	if (!table || !table->records || table->record_count == 0)
		return NULL;

	lo = 0;
	hi = table->record_count;
	while (lo < hi)
	{
		uint32_t mid = lo + ((hi - lo) >> 1);
		int cmp = oext_cmp_view(&table->records[mid], tag_index, ext_type);
		if (cmp < 0)
			lo = mid + 1U;
		else if (cmp > 0)
			hi = mid;
		else
			return &table->records[mid];
	}

	for (i = 0; i < table->record_count; i++)
	{
		if (oext_cmp_view(&table->records[i], tag_index, ext_type) == 0)
			return &table->records[i];
	}
	return NULL;
}

int ocem_tag_ext_write_shader_pbr(
	struct ocem_ext_shader_pbr const *pbr,
	uint8_t out_payload[108])
{
	int i;

	if (!pbr || !out_payload)
		return 0;
	ocem_w32(out_payload + 0x00, pbr->pbr_flags);
	out_payload[0x04] = pbr->channel_layout;
	out_payload[0x05] = pbr->pad[0];
	out_payload[0x06] = pbr->pad[1];
	out_payload[0x07] = pbr->pad[2];
	for (i = 0; i < 8; i++)
		ocem_w32(out_payload + 0x08 + (size_t)i * 4U, pbr->otex_page_ids[i]);
	for (i = 0; i < 17; i++)
		ocem_wf32(out_payload + 0x28 + (size_t)i * 4U, pbr->scalars[i]);
	return 1;
}

int ocem_tag_ext_read_shader_pbr(
	struct ocem_tag_ext_table const *table,
	struct ocem_tag_ext_record_view const *rec,
	struct ocem_ext_shader_pbr *out_pbr)
{
	uint8_t const *p;
	int i;

	if (!table || !table->blob || !rec || !out_pbr)
		return 0;
	if (rec->ext_type != OCEM_EXT_TYPE_SHADER_PBR ||
		rec->payload_size != OCEM_EXT_SHADER_PBR_BYTES ||
		rec->payload_offset > table->blob_bytes ||
		rec->payload_size > table->blob_bytes - rec->payload_offset)
	{
		return 0;
	}
	p = table->blob + rec->payload_offset;
	out_pbr->pbr_flags = ocem_le32(p + 0x00);
	out_pbr->channel_layout = p[0x04];
	out_pbr->pad[0] = p[0x05];
	out_pbr->pad[1] = p[0x06];
	out_pbr->pad[2] = p[0x07];
	for (i = 0; i < 8; i++)
		out_pbr->otex_page_ids[i] = ocem_le32(p + 0x08 + (size_t)i * 4U);
	for (i = 0; i < 17; i++)
		out_pbr->scalars[i] = ocem_lef32(p + 0x28 + (size_t)i * 4U);
	return 1;
}

int ocem_tag_ext_read_model_rig_header(
	struct ocem_tag_ext_table const *table,
	struct ocem_tag_ext_record_view const *rec,
	struct ocem_ext_model_rig_header *out_hdr)
{
	uint8_t const *p;

	if (!table || !table->blob || !rec || !out_hdr)
		return 0;
	if (rec->ext_type != OCEM_EXT_TYPE_MODEL_RIG ||
		rec->payload_size < OCEM_EXT_MODEL_RIG_HDR_BYTES ||
		rec->payload_offset > table->blob_bytes ||
		rec->payload_size > table->blob_bytes - rec->payload_offset)
	{
		return 0;
	}
	p = table->blob + rec->payload_offset;
	out_hdr->rig_flags = ocem_le32(p + 0x00);
	out_hdr->total_node_count = ocem_le16(p + 0x04);
	out_hdr->max_nodes_per_part = ocem_le16(p + 0x06);
	out_hdr->palette_entry_count = ocem_le32(p + 0x08);
	out_hdr->model_scale = ocem_lef32(p + 0x0C);
	out_hdr->bounds_min[0] = ocem_lef32(p + 0x10);
	out_hdr->bounds_min[1] = ocem_lef32(p + 0x14);
	out_hdr->bounds_min[2] = ocem_lef32(p + 0x18);
	out_hdr->bounds_max[0] = ocem_lef32(p + 0x1C);
	out_hdr->bounds_max[1] = ocem_lef32(p + 0x20);
	out_hdr->bounds_max[2] = ocem_lef32(p + 0x24);
	return 1;
}

int ocem_tag_ext_find_model_rig_palette(
	struct ocem_tag_ext_table const *table,
	struct ocem_tag_ext_record_view const *rec,
	uint16_t geometry_index,
	uint16_t part_index,
	uint16_t *out_nodes,
	uint16_t max_nodes,
	uint16_t *out_node_count)
{
	struct ocem_ext_model_rig_header hdr;
	uint8_t const *p;
	uint32_t pos = OCEM_EXT_MODEL_RIG_HDR_BYTES;
	uint32_t i;

	if (out_node_count)
		*out_node_count = 0;
	if (!ocem_tag_ext_read_model_rig_header(table, rec, &hdr))
		return 0;
	p = table->blob + rec->payload_offset;
	for (i = 0; i < hdr.palette_entry_count; i++)
	{
		uint16_t gi;
		uint16_t pi;
		uint16_t nc;
		uint32_t nbytes;

		if (pos > rec->payload_size || rec->payload_size - pos < 8U)
			return 0;
		gi = ocem_le16(p + pos + 0U);
		pi = ocem_le16(p + pos + 2U);
		nc = ocem_le16(p + pos + 4U);
		pos += 8U;
		nbytes = (uint32_t)nc * 2U;
		if (nbytes > rec->payload_size - pos)
			return 0;
		if (gi == geometry_index && pi == part_index)
		{
			uint16_t copy_n = nc < max_nodes ? nc : max_nodes;
			uint16_t k;
			for (k = 0; k < copy_n && out_nodes; k++)
				out_nodes[k] = ocem_le16(p + pos + (size_t)k * 2U);
			if (out_node_count)
				*out_node_count = nc;
			return 1;
		}
		pos += nbytes;
	}
	return 0;
}
